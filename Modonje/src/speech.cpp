#include "speech.h"

namespace
{
// Anchos de banda normales de F1, F2, F3 (Hz).
constexpr float B1_HZ = 80.0f;
constexpr float B2_HZ = 90.0f;
constexpr float B3_HZ = 150.0f;

// Tiempo mínimo de vocal aunque se suelte el botón enseguida.
constexpr float MIN_VOWEL_MS = 80.0f;
// Tiempo de apagado al soltar el botón.
constexpr float RELEASE_MS = 40.0f;

// ---------------------------------------------------------------------
// VOCALES: cuatro esquinas del espacio vocálico. Las perillas interpolan
// entre ellas. Las vocales del castellano caen así:
//   i = cerrada anterior     u = cerrada posterior
//   e = media anterior       o = media posterior
//   a = abierta (cualquier lado)
// ---------------------------------------------------------------------
struct Formants
{
    float F1, F2, F3;
};
constexpr Formants CLOSED_FRONT = {280, 2250, 2900}; // i
constexpr Formants CLOSED_BACK = {310, 800, 2300};   // u
constexpr Formants OPEN_FRONT = {750, 1550, 2600};   // a (adelantada)
constexpr Formants OPEN_BACK = {700, 1100, 2500};    // a (atrasada)

// Consonantes sonoras sin aspiración ni fricación. Cada una es una lista de
// tramos; después del último tramo viene la vocal.
// En m y n, FNotch define el "hueco" nasal según el punto de cierre.
const Segment SEG_M[] = {
    {450, 1000, 2200, 1.5f, 0.65f, 80, 10, 10, 1000},
};
const Segment SEG_N[] = {
    {450, 1700, 2650, 1.5f, 0.65f, 70, 10, 10, 2000},
};
const Segment SEG_L[] = {
    {360, 1500, 2800, 1.5f, 0.6f, 70, 15, 10},
};
const Segment SEG_R[] = {
    {450, 1400, 1800, 1, 0.7f, 30, 15, 8}, // vocal breve, F3 bajo
    {350, 1500, 1700, 1, 0.08f, 22, 6, 3}, // golpe de la lengua: la voz casi se corta
};
const Segment SEG_W[] = {
    {300, 610, 2200, 1, 0.6f, 70, 15, 10}, // deslizamiento desde una u
};

struct SyllableDef
{
    const Segment *segs;
    uint8_t count;
    uint16_t vowelFreqGlideMs; // duración de la transición hacia la vocal
    uint16_t vowelAmpGlideMs;  // ataque de la vocal
};

#define SYL(arr, fg, ag) {arr, sizeof(arr) / sizeof(arr[0]), fg, ag}
const SyllableDef SYLLABLES[NUM_SYLLABLES] = {
    // (transición de formantes hacia la vocal en ms, ataque de la vocal en ms)
    {nullptr, 0, 20, 25}, // SYL_VOWEL
    SYL(SEG_M, 15, 6),  // nasales: el paso a la vocal es brusco
    SYL(SEG_L, 30, 10),
    SYL(SEG_N, 15, 6),
    SYL(SEG_R, 25, 4),
    SYL(SEG_W, 50, 10),
};

float lerp(float a, float b, float t) { return a + (b - a) * t; }
float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
} // namespace

void Speech::init()
{
    state = OFF;
    setVowel(1.0f, 0.5f);
}

void Speech::setPitch(float hz) { pitch = hz; }

void Speech::setVowel(float open, float front)
{
    open = clamp01(open);
    front = clamp01(front);
    // Interpolación bilineal entre las cuatro esquinas.
    float closedF1 = lerp(CLOSED_BACK.F1, CLOSED_FRONT.F1, front);
    float closedF2 = lerp(CLOSED_BACK.F2, CLOSED_FRONT.F2, front);
    float closedF3 = lerp(CLOSED_BACK.F3, CLOSED_FRONT.F3, front);
    float openF1 = lerp(OPEN_BACK.F1, OPEN_FRONT.F1, front);
    float openF2 = lerp(OPEN_BACK.F2, OPEN_FRONT.F2, front);
    float openF3 = lerp(OPEN_BACK.F3, OPEN_FRONT.F3, front);
    vF1 = lerp(closedF1, openF1, open);
    vF2 = lerp(closedF2, openF2, open);
    vF3 = lerp(closedF3, openF3, open);
}

void Speech::start(Syllable s)
{
    // Si estaba en silencio, no tiene sentido deslizar desde la vocal anterior.
    // (Si todavía suena la cola del apagado, se desliza para no hacer un clic.)
    snap = (state == OFF);
    current = s;
    released = false;
    segIdx = 0;
    segElapsedMs = 0;
    vowelElapsedMs = 0;
    state = (SYLLABLES[s].count > 0) ? CONSONANT : VOWEL;
}

void Speech::release() { released = true; }

void Speech::update(FormantSynth &synth)
{
    const SyllableDef &def = SYLLABLES[current];

    // Por defecto: la vocal actual, sin sonido.
    VoiceParams p = {pitch, vF1, vF2, vF3, B1_HZ, B2_HZ, B3_HZ, 0, 0, 1000};
    float freqGlide = 20.0f;
    float ampGlide = RELEASE_MS;

    if (state == CONSONANT)
    {
        const Segment &sg = def.segs[segIdx];
        p.F1 = sg.F1 < 0 ? vF1 : sg.F1;
        p.F2 = sg.F2 < 0 ? vF2 : sg.F2;
        p.F3 = sg.F3 < 0 ? vF3 : sg.F3;
        p.B2 = B2_HZ * sg.bwScale;
        p.B3 = B3_HZ * sg.bwScale;
        p.AV = sg.AV;
        if (sg.FNotch > 0)
        {
            p.AN = 1.0f;
            p.FNotch = sg.FNotch;
        }
        freqGlide = sg.freqGlideMs;
        ampGlide = sg.ampGlideMs;

        segElapsedMs += VOICE_BLOCK_MS;
        if (segElapsedMs >= sg.durMs)
        {
            segElapsedMs = 0;
            if (++segIdx >= def.count)
                state = VOWEL;
        }
    }
    else if (state == VOWEL)
    {
        p.AV = 1.0f;
        freqGlide = def.vowelFreqGlideMs;
        ampGlide = def.vowelAmpGlideMs;

        vowelElapsedMs += VOICE_BLOCK_MS;
        if (released && vowelElapsedMs >= MIN_VOWEL_MS)
        {
            state = FADING;
            fadeElapsedMs = 0;
        }
    }
    else if (state == FADING)
    {
        // Mantiene los valores por defecto (AV = 0) hasta que se apaga.
        fadeElapsedMs += VOICE_BLOCK_MS;
        if (fadeElapsedMs > 4 * RELEASE_MS) // ya quedó por debajo del 2 %
            state = OFF;
    }

    if (snap)
    {
        freqGlide = 0;
        snap = false;
    }
    synth.setTarget(p, freqGlide, ampGlide);
}
