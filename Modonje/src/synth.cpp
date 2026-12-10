#include <Arduino.h>
#include <I2S.h>
#include <math.h>

#include "synth.h"
#include "hardwarePins.h"

// SALIDA DE AUDIO: PT8211 por I2S (LRCLK = BCLK + 1)
I2S myI2S(OUTPUT, I2S_BCLK, I2S_DATA);

FormantSynth formant[MAX_VOICES];
Speech speech[MAX_VOICES];

volatile uint32_t audioBlockCount = 0;
volatile uint32_t audioLoadPct = 0;
volatile uint32_t audioLoadMaxPct = 0;
volatile uint8_t activeVoices = 0;

namespace
{
constexpr uint32_t BLOCK_PERIOD_US = (uint32_t)(VOICE_BLOCK_MS * 1000.0f);
uint32_t loadAccum = 0;
uint32_t loadCount = 0;

// Pasaaltos de 1 polo en la mezcla (~200 Hz): no gasta margen en graves que
// el parlante no reproduce. Q15: exp(-2·pi·200/44100) ≈ 0,9719.
constexpr int32_t HP_A = 31847;
int32_t hpX1 = 0, hpY1 = 0;

// Saturación suave: hasta SOFT_KNEE la señal pasa igual; por encima se
// comprime cada vez más y se acerca a 32767 sin llegar a cortarse en seco.
constexpr int32_t SOFT_KNEE = 22000;
constexpr int32_t SOFT_RANGE = 32767 - SOFT_KNEE;

inline int16_t softClip16(int32_t v)
{
    int32_t a = v < 0 ? -v : v;
    if (a <= SOFT_KNEE)
        return (int16_t)v;
    int64_t d = a - SOFT_KNEE;
    int32_t y = SOFT_KNEE + (int32_t)((d * SOFT_RANGE) / (d + SOFT_RANGE));
    return (int16_t)(v < 0 ? -y : y);
}

// Ganancia de la mezcla: con varias voces se baja como 1/√N para que un
// acorde no sature tanto. Se desliza (~30 ms) para que no haya saltos.
float mixGain = 1.0f;
int32_t mixGainQ = 32768; // Q15, valor del bloque anterior
const float MIX_GAIN_K = 1.0f - expf(-VOICE_BLOCK_MS / 30.0f);

// Manda un bloque mono a UN SOLO CANAL!.
void writeBlock(const int16_t *buf)
{
    for (int i = 0; i < VOICE_BLOCK; i++)
    {
        myI2S.write((int8_t)0); // L
        myI2S.write(buf[i]); // R
    }
}

// Genera un bloque con todas las voces que suenan, las mezcla y mide cuánto tardó.
void renderVoiceBlock(int16_t *buf)
{
    uint32_t t0 = micros();

    int32_t mix[VOICE_BLOCK] = {};
    int n = 0;
    for (int v = 0; v < MAX_VOICES; v++)
    {
        if (speech[v].idle())
            continue; // en silencio: no se calcula
        speech[v].update(formant[v]);
        formant[v].renderBlock(mix);
        n++;
    }
    activeVoices = n;

    float target = (n > 1) ? 1.0f / sqrtf((float)n) : 1.0f;
    mixGain += (target - mixGain) * MIX_GAIN_K;
    int32_t g1 = (int32_t)(mixGain * 32768.0f);
    int32_t gStep = (g1 - mixGainQ) / VOICE_BLOCK;
    int32_t g = mixGainQ;
    for (int i = 0; i < VOICE_BLOCK; i++)
    {
        g += gStep;
        int32_t s = (int32_t)(((int64_t)mix[i] * g) >> 15);
        // Pasaaltos: y[n] = x[n] - x[n-1] + a·y[n-1]
        int32_t hp = s - hpX1 + (int32_t)(((int64_t)hpY1 * HP_A) >> 15);
        hpX1 = s;
        hpY1 = hp;
        buf[i] = softClip16(hp);
    }
    mixGainQ = g1;

    uint32_t pct = (micros() - t0) * 100 / BLOCK_PERIOD_US;

    if (pct > audioLoadMaxPct)
        audioLoadMaxPct = pct;
    loadAccum += pct;
    if (++loadCount >= 64)
    {
        audioLoadPct = loadAccum / loadCount;
        loadAccum = 0;
        loadCount = 0;
    }
    audioBlockCount++;
}

void renderMs(float ms)
{
    int16_t buf[VOICE_BLOCK];
    int blocks = (int)lroundf(ms / VOICE_BLOCK_MS);
    for (int i = 0; i < blocks; i++)
    {
        renderVoiceBlock(buf);
        writeBlock(buf);
    }
}

// Sílaba del autotest: misma secuencia que autotest_sequence() en voz_sim.py
void testSyllable(Syllable s, float open, float front, float holdMs, float gapMs)
{
    speech[0].setPitch(120);
    speech[0].setVowel(open, front);
    speech[0].start(s);
    renderMs(holdMs);
    speech[0].release();
    renderMs(gapMs);
}
} // namespace

float midiNoteToFreq(float note)
{
    return 440.0f * powf(2.0f, (note - 69.0f) / 12.0f); // A4 = nota 69 = 440Hz
}

float freqFromSemitones(float rootFreq, float semitones)
{
    return rootFreq * powf(2.0f, semitones / 12.0f);
}

void audioInit()
{
    myI2S.setBitsPerSample(16);
    myI2S.setFrequency((int)VOICE_FS);
    myI2S.setLSBJFormat();

    if (!myI2S.begin())
    {
        Serial.println("Fallo al iniciar el I2S");
        while (1)
            ;
    }

    for (int v = 0; v < MAX_VOICES; v++)
    {
        formant[v].init(2463534242u + 7919u * v);
        speech[v].init();
    }
}

void updateAudioOutput()
{
    int16_t buf[VOICE_BLOCK];
    renderVoiceBlock(buf);
    writeBlock(buf);
}

void runSelfTest()
{
    // 1) Pitido de 440 Hz, medio segundo. Prueba el I2S y el DAC sin el motor de voz.
    //    Si esto no suena, el problema es de conexión o de configuración del I2S.
    Serial.println("[autotest] pitido 440 Hz");
    static int16_t sineTable[256];
    for (int i = 0; i < 256; i++)
        sineTable[i] = (int16_t)(8000.0f * sinf(2.0f * 3.14159265f * i / 256.0f));

    uint32_t phase = 0;
    const uint32_t inc = (uint32_t)(440.0f * 4294967296.0f / VOICE_FS);
    int16_t buf[VOICE_BLOCK];
    int blocks = (int)(500.0f / VOICE_BLOCK_MS);
    for (int b = 0; b < blocks; b++)
    {
        for (int i = 0; i < VOICE_BLOCK; i++)
        {
            phase += inc;
            buf[i] = sineTable[phase >> 24];
        }
        writeBlock(buf);
    }
    renderMs(300); // silencio

    // 2) Las cinco vocales.
    Serial.println("[autotest] vocales: a e i o u");
    const float vowels[5][2] = {{1, 0.5f}, {0.5f, 1}, {0, 1}, {0.5f, 0}, {0, 0}};
    for (auto &v : vowels)
        testSyllable(SYL_VOWEL, v[0], v[1], 300, 200);

    // 3) Sílabas con consonantes sonoras.
    Serial.println("[autotest] silabas: ma la na ra wa");
    const Syllable syllables[] = {SYL_M, SYL_L, SYL_N, SYL_R, SYL_W};
    for (Syllable s : syllables)
        testSyllable(s, 1, 0.5f, 220, 200);

    Serial.printf("[autotest] fin. Carga del procesador: promedio %lu%%, pico %lu%%\n",
                  audioLoadPct, audioLoadMaxPct);
    audioLoadMaxPct = 0;
}
