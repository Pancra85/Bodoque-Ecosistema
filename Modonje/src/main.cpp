#include <Arduino.h>
#include <math.h>

#include "hardwarePins.h"
#include "controls.h"
#include "synth.h"
#include "oledInfo.h"
#include "leds.h"

// 1 = al arrancar suena el autotest (pitido, vocales y sílabas).
#define RUN_SELFTEST 0
// 1 = el core 1 imprime por el puerto serie el estado de perillas, botones y carga.
#define DEBUG_SERIAL 1

// =====================================================================
// MODOS DE PERILLAS (botón C, LEDs junto a los botones I a IV)
//   0 voz:      transposición, apertura de la vocal, posición adelante/atrás
//   1 vibrato:  profundidad, velocidad, irregularidad
//   2 ritmo:    tempo, largo del compás, probabilidad
//   3 timbre:   volumen, soplo + aspereza, tamaño del tracto vocal
// =====================================================================
constexpr uint8_t NUM_KNOB_MODES = 4;
enum KnobMode : uint8_t
{
    KNOBS_VOICE,
    KNOBS_VIBRATO,
    KNOBS_RHYTHM,
    KNOBS_TIMBRE
};
volatile uint8_t knobMode = KNOBS_VOICE;

constexpr int TRANSPOSE_RANGE = 12;   // semitonos hacia arriba y hacia abajo
constexpr float VIB_DEPTH_MAX = 1.5f; // semitonos (hacia arriba y hacia abajo)
constexpr float VIB_RATE_MIN = 2.0f;  // Hz
constexpr float VIB_RATE_MAX = 9.0f;  // Hz
constexpr float BPM_MIN = 60.0f;
constexpr float BPM_MAX = 180.0f;
// Largo del compás en semicorcheas, de a corcheas (2 pasos):
// 8 (2/4), 10 (5/8), 12 (3/4), 14 (7/8), 16 (4/4), 18 (9/8) ... 30 (15/8), 32 (8/4).
constexpr int SEQ_LEN_MIN = 8;
constexpr int SEQ_LEN_DEFAULT = 16;
constexpr int SEQ_STEPS = 32;   // máximo de pasos (y tamaño de la memoria)
constexpr int SEQ_LEN_CHOICES = (SEQ_STEPS - SEQ_LEN_MIN) / 2; // posiciones de la perilla - 1
constexpr float BREATH_MAX = 0.4f;
constexpr float SCALE_MIN = 0.8f;  // tamaño al mínimo: voz "grande"
constexpr float SCALE_MAX = 1.25f; // tamaño al máximo: voz "chica" (al medio = 1,0)

// La glotis ya no tiene modo propio: tensión y brillo quedan en el valor original.
constexpr float GLOTTIS_OQ = 0.6f;
constexpr float GLOTTIS_BRIGHTNESS = 0.5f;

// Valor guardado de cada perilla en cada modo [modo][perilla].
// Al cambiar de modo, cada valor queda congelado hasta que esa perilla se
// mueve; en ese momento salta directo a la posición de la perilla.
float knobValue[NUM_KNOB_MODES][TOTAL_POTS] = {
    {0.5f, 1.0f, 0.5f},            // voz: sin transponer, vocal abierta, al medio
    {0.6f / VIB_DEPTH_MAX,                                  // vibrato: 0,6 st,
     (4.0f - VIB_RATE_MIN) / (VIB_RATE_MAX - VIB_RATE_MIN), // 4 Hz,
     0.0f},                                                 // regular
    {(100.0f - BPM_MIN) / (BPM_MAX - BPM_MIN),  // ritmo: 100 BPM,
     (float)(SEQ_LEN_DEFAULT - SEQ_LEN_MIN) / 2 / SEQ_LEN_CHOICES, // 4/4,
     1.0f},                                     // 100 %
    {1.0f, 0.0f, 0.5f},            // timbre: volumen máximo, limpia, tamaño normal
};
bool knobFollowing[TOTAL_POTS] = {true, true, true};
float knobStart[TOTAL_POTS] = {}; // posición de la perilla al cambiar de modo

// Cuánto hay que girar la perilla para que tome el control (más que el ruido del ADC).
constexpr float KNOB_MOVE_THRESHOLD = 0.03f;

// ---------------------------------------------------------------------
// VOCAL (botón B): manual (perillas Ω y λ) -> al azar -> onda -> manual...
// En "onda" la apertura y la lengua oscilan cada una con una senoidal, y en
// la página VOZ las perillas Ω y λ pasan a ser sus frecuencias. Esas
// frecuencias se guardan aparte de la vocal manual.
// ---------------------------------------------------------------------
enum VowelMode : uint8_t
{
    VOWEL_MANUAL,
    VOWEL_RANDOM,
    VOWEL_WAVE,
    NUM_VOWEL_MODES
};
volatile uint8_t vowelMode = VOWEL_MANUAL;
volatile bool randomFormants = false; // = (vowelMode == VOWEL_RANDOM)

constexpr float WAVE_HZ_MIN = 0.05f; // una vuelta cada 20 s
constexpr float WAVE_HZ_MAX = 8.0f;
// Valores de perilla iniciales: 0,5 Hz las dos, con 90° de desfase la vocal
// da vueltas en círculo (a -> e -> i -> u -> o). 0,4537 = ln(0,5/0,05)/ln(8/0,05).
float waveValue[2] = {0.4537f, 0.4537f}; // Ω (apertura), λ (lengua)
float wavePhase[2] = {0, 0};             // en vueltas
volatile bool waveBlink = false;         // para la luz estrella: sigue a la apertura

float waveHz(float v) { return WAVE_HZ_MIN * powf(WAVE_HZ_MAX / WAVE_HZ_MIN, v); }

// Dónde va el valor de la perilla k en la página m (en VOZ con onda, Ω y λ
// van a las frecuencias de la onda, sin tocar la vocal manual).
float &knobSlot(int m, int k)
{
    if (m == KNOBS_VOICE && k >= 1 && vowelMode == VOWEL_WAVE)
        return waveValue[k - 1];
    return knobValue[m][k];
}

void updateKnobs()
{
    int m = knobMode;
    for (int k = 0; k < TOTAL_POTS; k++)
    {
        float p = getPot(k);
        if (!knobFollowing[k] && fabsf(p - knobStart[k]) > KNOB_MOVE_THRESHOLD)
            knobFollowing[k] = true; // la perilla se movió: toma el control
        if (knobFollowing[k])
            knobSlot(m, k) = p;
    }
}

// Congela la perilla k hasta que se mueva (cuando cambia lo que controla).
void freezeKnob(int k)
{
    knobFollowing[k] = false;
    knobStart[k] = getPot(k);
}

void switchKnobMode()
{
    knobMode = (knobMode + 1) % NUM_KNOB_MODES;
    for (int k = 0; k < TOTAL_POTS; k++)
        freezeKnob(k);
}


// =====================================================================
// CORE 0: audio
// =====================================================================
uint8_t lastButtons = 0;

// ---------------------------------------------------------------------
// MODOS DE EJECUCIÓN (A + B a la vez pasan de uno al otro)
//
// SECUENCIADOR (al arrancar): lo que se toca queda grabado en un compás que
// se repite. Cada nota guarda su sílaba, su vocal (si era al azar), su
// duración y si se sumaba a las anteriores (acorde). Si mientras se mantiene
// un botón llega un paso donde empezaban notas grabadas, esas notas se borran.
//
// MELÓDICO: igual, pero sin grabar.
//
// AZAR: el aparato genera solo un compás que se repite y va mutando (2 pasos
// cambian en cada vuelta). Las notas aparecen más en los tiempos fuertes, y
// ahí tienden (con probabilidad, nunca obligatorio) a ser más largas, más
// graves y a formar acordes. La perilla de probabilidad (RITMO) es la
// densidad. Los botones 1 a 4 tocan encima sin grabar.
//   Botón B mantenido ~0,8 s = genera un compás nuevo.
//
// En los tres:
//   Botones I a IV: cada uno es una nota (4 notas al azar de una escala al
//                   azar) y dice una sílaba al azar. Una nota nueva corta a
//                   las que estaban sonando...
//   ...salvo que A esté apretado: entonces se SUMA a ellas (acorde).
//   Botón A: tocado solo (sin apretar notas), sortea otras cuatro notas.
//   Botón B: toque corto = formantes al azar sí/no (LED estrella).
//            Mantenido ~0,8 s en el secuenciador = borra la secuencia.
//   Botón C: siguiente modo de perillas.
// ---------------------------------------------------------------------
enum PlayMode : uint8_t
{
    PLAY_SEQ,
    PLAY_MELODY,
    PLAY_GEN,
    NUM_PLAY_MODES
};
const char *PLAY_MODE_NAMES[NUM_PLAY_MODES] = {"secuenciador", "melodico", "azar"};

// Los lee el core 1 para los LEDs.
volatile uint8_t playMode = PLAY_SEQ;
volatile uint8_t seqStepShown = 0;
volatile uint8_t seqLenShown = SEQ_LEN_DEFAULT;

struct Scale
{
    const char *name;
    uint8_t len;
    uint8_t steps[7]; // semitonos desde la tónica
};
const Scale SCALES[] = {
    {"mayor", 7, {0, 2, 4, 5, 7, 9, 11}},
    {"menor", 7, {0, 2, 3, 5, 7, 8, 10}},
    {"dorica", 7, {0, 2, 3, 5, 7, 9, 10}},
    {"menor armonica", 7, {0, 2, 3, 5, 7, 8, 11}},
    {"pentatonica mayor", 5, {0, 2, 4, 7, 9}},
    {"pentatonica menor", 5, {0, 3, 5, 7, 10}},
    {"tonos enteros", 6, {0, 2, 4, 6, 8, 10}},
};
constexpr int NUM_SCALES = sizeof(SCALES) / sizeof(SCALES[0]);
constexpr int ROOT_NOTE_MIN = 45; // La2 (110 Hz)
constexpr int ROOT_NOTE_MAX = 57; // La3 (220 Hz); las notas llegan hasta 2 octavas arriba

// Nombres cortos para la pantalla (máx. 7 letras).
const char *SCALE_SHORT[] = {"mayor", "menor", "dorica", "m.armon", "penta M", "penta m", "t.enter"};

bool comboHeld = false; // A y B se apretaron juntos y todavía no se soltaron los dos
bool aUsedForChord = false; // A se usó para sumar notas: al soltarlo no sortea notas
float melodyFreq[NUM_NOTE_BUTTONS];

// Para la pantalla (los escribe el core 0, los lee el core 1).
volatile uint8_t scaleIdx = 0;
volatile int8_t rootNote = 45;
volatile int8_t melodyNote[NUM_NOTE_BUTTONS] = {45, 47, 48, 50}; // notas MIDI sin transponer
volatile uint8_t soundingMask = 0; // botones cuya nota está sonando (en vivo o del secuenciador)

const char *NOTE_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

// --- Voces ---
// Qué está haciendo cada una de las voces del sintetizador.
struct VoiceSlot
{
    int8_t button = -1;    // botón I a IV que la mantiene en vivo (-1 = ninguno)
    bool seqOwned = false; // la está reproduciendo el secuenciador
    int remaining = 0;     // pasos que le faltan (secuenciador)
    float freq = 220.0f;   // sin transponer
    uint8_t vowelSrc = VOWEL_MANUAL; // de dónde sale su vocal (VowelMode)
    float open = 0.5f, front = 0.5f; // su propia vocal (si vowelSrc es VOWEL_RANDOM)
    uint32_t order = 0;    // orden de inicio (para reutilizar la más vieja)
    int8_t noteButton = -1; // de qué botón es la nota (para la pantalla)
    bool fixedPitch = false; // no se transpone (la nota de arranque)
    // Grabación de la nota en vivo
    Syllable syl = SYL_VOWEL;
    bool stack = false;       // se tocó con A apretado (se suma a las otras)
    float liveStartPos = 0;   // en pasos
    float liveHoldSteps = 0;  // cuánto se mantuvo, en pasos
};
VoiceSlot slot[MAX_VOICES];
uint32_t voiceOrder = 0;

// --- Secuenciador ---
constexpr float CLEAR_HOLD_MS = 800.0f;
constexpr int NOTES_PER_STEP = MAX_VOICES; // un acorde entero puede empezar en el mismo paso

struct SeqNote
{
    int8_t button; // -1 = lugar vacío
    uint8_t len;   // duración en pasos
    Syllable syl;
    // De dónde sale su vocal, según el modo de B al grabarla: manual (sigue
    // la vocal manual), azar (la suya, open/front) u onda (sigue la onda).
    uint8_t vowelSrc;
    bool stack;    // se suma a lo que suena (si no, lo corta)
    float open, front;
};
SeqNote seq[SEQ_STEPS][NOTES_PER_STEP];

// La posición se lleva en pasos (no en ms) para que cambiar el tempo no la haga saltar.
float seqPos = 0;         // posición dentro del compás, en pasos (con decimales)
int seqStep = -1;         // paso actual
int seqLen = SEQ_LEN_DEFAULT;
int seqSkipStep = -1;     // paso que no se reproduce una vez (recién grabado "hacia adelante")

float bHoldMs = 0;
bool bLongDone = false;

void clearStep(int step)
{
    for (auto &e : seq[step])
        e.button = -1;
}

void clearSequence()
{
    for (int s = 0; s < SEQ_STEPS; s++)
        clearStep(s);
}

// Elige una escala y una tónica al azar, y cuatro notas distintas de esa
// escala (en dos octavas), ordenadas de grave a aguda para los botones I a IV.
void pickMelodyNotes()
{
    int sIdx = random(NUM_SCALES);
    const Scale &sc = SCALES[sIdx];
    int root = random(ROOT_NOTE_MIN, ROOT_NOTE_MAX + 1);
    scaleIdx = sIdx;
    rootNote = root;

    int pool[14];
    int n = sc.len * 2;
    for (int i = 0; i < n; i++)
        pool[i] = i;
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++) // Fisher-Yates parcial
    {
        int j = random(i, n);
        int tmp = pool[i];
        pool[i] = pool[j];
        pool[j] = tmp;
    }
    int notes[NUM_NOTE_BUTTONS];
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
        notes[i] = root + 12 * (pool[i] / sc.len) + sc.steps[pool[i] % sc.len];
    for (int i = 1; i < NUM_NOTE_BUTTONS; i++) // ordenar (son solo 4)
        for (int j = i; j > 0 && notes[j] < notes[j - 1]; j--)
        {
            int tmp = notes[j];
            notes[j] = notes[j - 1];
            notes[j - 1] = tmp;
        }

    Serial.printf("[notas] %s %s:", NOTE_NAMES[root % 12], sc.name);
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
    {
        melodyFreq[i] = midiNoteToFreq(notes[i]);
        melodyNote[i] = notes[i];
        Serial.printf(" %s%d", NOTE_NAMES[notes[i] % 12], notes[i] / 12 - 1);
    }
    Serial.println();
}

// ---------------------------------------------------------------------
// Manejo de voces
// ---------------------------------------------------------------------
void releaseVoice(int v)
{
    speech[v].release();
    slot[v].button = -1;
    slot[v].seqOwned = false;
    slot[v].remaining = 0;
}

void releaseAllVoices()
{
    for (int v = 0; v < MAX_VOICES; v++)
        releaseVoice(v);
}

// Elige una voz para una nota nueva: primero una en silencio; si no hay,
// la más vieja que ya se esté apagando; si no, la más vieja de todas.
int allocVoice()
{
    for (int v = 0; v < MAX_VOICES; v++)
        if (speech[v].idle() && slot[v].button < 0 && !slot[v].seqOwned)
            return v;

    int best = -1;
    for (int v = 0; v < MAX_VOICES; v++)
        if (slot[v].button < 0 && !slot[v].seqOwned && (best < 0 || slot[v].order < slot[best].order))
            best = v;
    if (best >= 0)
        return best;

    for (int v = 0; v < MAX_VOICES; v++)
        if (best < 0 || slot[v].order < slot[best].order)
            best = v;
    return best;
}

void startVoice(int v, float freq, Syllable syl, uint8_t vowelSrc, float open, float front)
{
    VoiceSlot &s = slot[v];
    s.freq = freq;
    s.syl = syl;
    s.vowelSrc = vowelSrc;
    s.open = open;
    s.front = front;
    s.order = ++voiceOrder;
    s.fixedPitch = false;
    s.button = -1;
    s.seqOwned = false;
    s.remaining = 0;
    speech[v].start(syl);
}

// ---------------------------------------------------------------------
// Grabación y reproducción
// ---------------------------------------------------------------------

// Al soltar una nota en vivo, se graba en el paso más cercano a donde
// empezó, con su duración redondeada a pasos.
void recordLiveNote(int v)
{
    const VoiceSlot &s = slot[v];
    int start = (int)lroundf(s.liveStartPos) % seqLen;
    int len = (int)lroundf(s.liveHoldSteps);
    if (len < 1)
        len = 1;
    if (len > SEQ_STEPS)
        len = SEQ_STEPS;
    SeqNote note = {s.button, (uint8_t)len, s.syl, s.vowelSrc, s.stack, s.open, s.front};

    // Lugar en ese paso: el de la misma nota si ya estaba, o uno vacío, o el último.
    SeqNote *dst = nullptr;
    for (auto &e : seq[start])
        if (e.button == s.button)
            dst = &e;
    for (auto &e : seq[start])
        if (!dst && e.button < 0)
            dst = &e;
    if (!dst)
        dst = &seq[start][NOTES_PER_STEP - 1];
    *dst = note;

    // Si se redondeó hacia el paso siguiente y ese paso todavía no llegó
    // (nota muy corta), que no vuelva a sonar enseguida en este mismo compás.
    int pressStep = (int)s.liveStartPos;
    if (start != pressStep && pressStep == seqStep)
        seqSkipStep = start;
}

// Termina una nota en vivo (y en el secuenciador la graba).
void endLiveNote(int v)
{
    if (playMode == PLAY_SEQ)
        recordLiveNote(v);
    releaseVoice(v);
}

// Empieza una nota tocada en vivo con el botón 'button'.
// stack = true: se suma a lo que suena; false: corta todo lo que suena.
void startLiveNote(int button, bool stack)
{
    if (!stack)
    {
        // Una nota nueva sin A reemplaza lo que había grabado en su paso.
        if (playMode == PLAY_SEQ)
            clearStep((int)lroundf(seqPos) % seqLen);
        // En el modo azar lo tocado en vivo va encima: no corta lo generado.
        for (int v = 0; v < MAX_VOICES; v++)
        {
            if (slot[v].button >= 0)
                endLiveNote(v);
            else if (slot[v].seqOwned && playMode == PLAY_SEQ)
                releaseVoice(v);
        }
    }

    int v = allocVoice();
    if (slot[v].button >= 0) // se reutiliza una voz que se estaba tocando: se graba antes
        endLiveNote(v);

    float open = 0.5f, front = 0.5f;
    if (randomFormants)
    {
        open = random(1001) / 1000.0f;
        front = random(1001) / 1000.0f;
    }
    startVoice(v, melodyFreq[button], (Syllable)random(NUM_SYLLABLES), vowelMode, open, front);
    slot[v].button = button;
    slot[v].noteButton = button;
    slot[v].stack = stack;
    slot[v].liveStartPos = seqPos;
    slot[v].liveHoldSteps = 0;
}

// ¿Se está manteniendo alguna nota tocada SIN A? Esas reemplazan lo grabado.
// Las tocadas con A se suman: no borran ni callan lo que trae el ciclo.
bool replacingNoteHeld()
{
    for (auto &s : slot)
        if (s.button >= 0 && !s.stack)
            return true;
    return false;
}

// Suelta las notas del ciclo que cumplieron su duración (al entrar en cada paso).
void advanceCycleNotes()
{
    for (int v = 0; v < MAX_VOICES; v++)
        if (slot[v].seqOwned && slot[v].remaining > 0 && --slot[v].remaining == 0)
            releaseVoice(v);
}

// Hace sonar una nota del ciclo (secuenciador o azar).
void playCycleNote(const SeqNote &e)
{
    // Nota "sola" (sin A): corta las otras notas solas del ciclo (la melodía
    // no se superpone). Las que se suman (acordes) siguen hasta completar su
    // duración.
    if (!e.stack)
        for (int v = 0; v < MAX_VOICES; v++)
            if (slot[v].seqOwned && !slot[v].stack)
                releaseVoice(v);
    int v = allocVoice();
    if (slot[v].button >= 0)
        return; // todas las voces están ocupadas tocando en vivo
    startVoice(v, melodyFreq[e.button], e.syl, e.vowelSrc, e.open, e.front);
    slot[v].noteButton = e.button;
    slot[v].seqOwned = true;
    slot[v].stack = e.stack;
    slot[v].remaining = e.len;
}

// Secuenciador: se llama al entrar en cada paso del compás.
void onSeqStep(int step, float probability)
{
    seqStepShown = step;
    advanceCycleNotes();

    if (replacingNoteHeld())
    {
        clearStep(step); // se está tocando (sin A): lo que empezaba acá se borra
        return;
    }

    if (step == seqSkipStep)
    {
        seqSkipStep = -1;
        return;
    }

    for (const SeqNote &e : seq[step])
        if (e.button >= 0 && random(1000) < (long)(probability * 1000.0f))
            playCycleNote(e);
}

// ---------------------------------------------------------------------
// MODO AZAR
// Cada paso guarda una "candidata" (nota, duración, sílaba y, a veces, un
// acorde) y un número al azar fijo r. Suena si r < densidad × peso del paso:
// al mover la densidad se encienden o apagan siempre las mismas candidatas,
// así el patrón cambia de cantidad de notas sin dejar de ser reconocible.
// ---------------------------------------------------------------------
constexpr int GEN_MUTATIONS_PER_BAR = 2; // pasos que se vuelven a sortear en cada vuelta

struct GenStep
{
    float r;                     // 0..1, fijo hasta que el paso muta
    uint8_t count;               // notas de la candidata (1 = sola, 2-3 = acorde)
    SeqNote note[MAX_VOICES];
};
GenStep gen[SEQ_STEPS];

// Peso métrico de cada paso (0,15 a 1): primer tiempo 1; tiempos 0,6;
// corcheas 0,35; semicorcheas 0,15. En compases de octavos impares los
// tiempos van agrupados de a 2 corcheas y el último grupo de 3 (7/8 = 2+2+3).
float stepWeight(int step, int len)
{
    if (step == 0)
        return 1.0f;
    if (len % 4 == 0)
    {
        if (step % 4 == 0)
            return 0.6f;
    }
    else
    {
        int eighth = step / 2, eighths = len / 2;
        if (step % 2 == 0 && eighth % 2 == 0 && eighth <= eighths - 3)
            return 0.6f;
    }
    return (step % 2 == 0) ? 0.35f : 0.15f;
}

// Elige un índice al azar según los pesos.
int weightedPick(const float *w, int n)
{
    float total = 0;
    for (int i = 0; i < n; i++)
        total += w[i];
    float x = random(100000) / 100000.0f * total;
    for (int i = 0; i < n; i++)
    {
        if (x < w[i])
            return i;
        x -= w[i];
    }
    return n - 1;
}

SeqNote makeGenNote(int button, int len, bool stack)
{
    SeqNote e;
    e.button = button;
    e.len = len;
    e.syl = (Syllable)random(NUM_SYLLABLES);
    e.vowelSrc = vowelMode; // la vocal sigue el modo de B que había al generarla
    e.open = random(1001) / 1000.0f;
    e.front = random(1001) / 1000.0f;
    e.stack = stack;
    return e;
}

// Sortea la candidata del paso 'step'. prev = botón de la nota anterior (-1 = ninguna).
void genCandidate(int step, int prev)
{
    float w = stepWeight(step, seqLen); // "fuerza" del paso
    GenStep &g = gen[step];
    g.r = random(100000) / 100000.0f;

    // Nota: preferencia por moverse poco desde la anterior; la más grave
    // gana peso en los tiempos fuertes (×3 en el primero, casi nada en semicorcheas).
    static const float PROX[4] = {0.6f, 1.0f, 0.55f, 0.3f}; // misma, vecina, a 2, a 3
    float nw[NUM_NOTE_BUTTONS];
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
        nw[i] = PROX[prev < 0 ? 1 : abs(i - prev)];
    nw[0] *= 1.0f + 2.0f * w;
    int button = weightedPick(nw, NUM_NOTE_BUTTONS);

    // Duración 1 a 4 pasos: base 4:3:2:1 (cortas más probables); en los
    // tiempos fuertes las largas ganan peso.
    float lw[4];
    for (int l = 0; l < 4; l++)
        lw[l] = (4 - l) * (1.0f + 1.5f * w * l);
    int len = weightedPick(lw, 4) + 1;

    // Todas las notas del azar se suman (stack): una nota nueva no corta a la
    // anterior; cada una dura lo suyo y se superponen.
    g.note[0] = makeGenNote(button, len, true);
    g.count = 1;

    // Acorde: chance que crece con la fuerza del paso (casi solo en tiempos).
    float chord = 0.5f * w * w;
    for (int k = 1; k < MAX_VOICES && random(1000) < (long)(chord * 1000.0f); k++)
    {
        int other;
        bool used;
        do
        {
            other = random(NUM_NOTE_BUTTONS);
            used = false;
            for (int j = 0; j < g.count; j++)
                if (g.note[j].button == other)
                    used = true;
        } while (used);
        g.note[g.count++] = makeGenNote(other, len, true);
        chord *= 0.5f; // la tercera nota, menos probable
    }
}

// Botón de la nota principal del paso anterior (para que la melodía camine).
int prevGenButton(int step)
{
    return step > 0 ? gen[step - 1].note[0].button : -1;
}

void generatePattern()
{
    for (int s = 0; s < SEQ_STEPS; s++)
        genCandidate(s, prevGenButton(s));
    Serial.println("[azar] compas nuevo");
}

// Azar: se llama al entrar en cada paso del compás.
void onGenStep(int step, float density)
{
    seqStepShown = step;
    advanceCycleNotes();

    // Mutación: al comenzar cada vuelta se vuelven a sortear algunos pasos.
    if (step == 0)
        for (int m = 0; m < GEN_MUTATIONS_PER_BAR; m++)
        {
            int s = random(seqLen);
            genCandidate(s, prevGenButton(s));
        }

    // Probabilidad de sonar: densidad × peso del paso. Con densidad 1 el primer
    // tiempo y los tiempos casi siempre suenan, las semicorcheas ~40 %.
    const GenStep &g = gen[step];
    float p = density * (0.2f + 1.3f * stepWeight(step, seqLen));
    if (g.r >= p)
        return;
    for (int k = 0; k < g.count; k++)
    {
        // Las notas extra del acorde piden más densidad.
        if (k > 0 && g.r >= p * 0.5f)
            break;
        playCycleNote(g.note[k]);
    }
}

void nextPlayMode()
{
    playMode = (playMode + 1) % NUM_PLAY_MODES;
    releaseAllVoices();
    if (playMode == PLAY_GEN)
        generatePattern();
    // El secuenciador sigue donde estaba; la memoria no se borra al cambiar de modo.
    Serial.printf("[modo] %s\n", PLAY_MODE_NAMES[playMode]);
}

// --- Secuencia de arranque ---
// Fases (las marca este núcleo, con el reloj del audio; la pantalla las sigue):
//   0 BOOT_PRE:  imagen boca cerrada, en silencio
//   1 BOOT_SING: imagen boca abierta + C2 con el vibrato inicial
//   2 BOOT_POST: imagen boca cerrada, en silencio
//   3 BOOT_DONE: interfaz normal
enum BootPhase : uint8_t
{
    BOOT_PRE,
    BOOT_SING,
    BOOT_POST,
    BOOT_DONE
};
constexpr int BOOT_NOTE = 36;              // C2 (nota MIDI)
constexpr float BOOT_PRE_MS = 500.0f;
constexpr float BOOT_NOTE_MS = 1500.0f;
constexpr float BOOT_POST_MS = 500.0f;
volatile uint8_t bootPhase = BOOT_PRE;    // la lee el core 1 (pantalla)
int bootBlocks = (int)(BOOT_PRE_MS / VOICE_BLOCK_MS); // bloques que quedan de la fase
int bootNoteVoice = -1;

void startBootNote()
{
    int v = allocVoice();
    startVoice(v, midiNoteToFreq(BOOT_NOTE), SYL_VOWEL, VOWEL_MANUAL, 0.5f, 0.5f);
    slot[v].fixedPitch = true; // C2 siempre, sin importar la transposición
    bootNoteVoice = v;
}

void updateBootSequence()
{
    if (bootPhase == BOOT_DONE || --bootBlocks > 0)
        return;
    if (bootPhase == BOOT_PRE)
    {
        startBootNote();
        bootPhase = BOOT_SING;
        bootBlocks = (int)(BOOT_NOTE_MS / VOICE_BLOCK_MS);
    }
    else if (bootPhase == BOOT_SING)
    {
        // (si su voz no fue reutilizada por otra nota)
        if (slot[bootNoteVoice].fixedPitch)
            releaseVoice(bootNoteVoice);
        bootPhase = BOOT_POST;
        bootBlocks = (int)(BOOT_POST_MS / VOICE_BLOCK_MS);
    }
    else
        bootPhase = BOOT_DONE;
}

void handleInput()
{
    uint8_t buttons = getButtons();
    uint8_t pressed = buttons & ~lastButtons;
    uint8_t releasedBtns = lastButtons & ~buttons;
    lastButtons = buttons;

    updateBootSequence();

    // A + B juntos: cambia de modo de ejecución. Mientras estén apretados
    // (hasta soltar los dos) A y B no hacen su función normal.
    const uint8_t AB = (1 << BTN_A) | (1 << BTN_B);
    if ((buttons & AB) == AB && !comboHeld)
    {
        comboHeld = true;
        nextPlayMode();
    }
    bool abFree = !comboHeld;
    if ((buttons & AB) == 0)
        comboHeld = false;

    // Botón C: pasa al siguiente modo de perillas.
    if (pressed & (1 << BTN_C))
        switchKnobMode();
    updateKnobs();

    // --- Perillas (se aplican todos los modos; los inactivos quedan congelados) ---
    const float *voice = knobValue[KNOBS_VOICE];
    const float *vib = knobValue[KNOBS_VIBRATO];
    const float *rhythm = knobValue[KNOBS_RHYTHM];
    const float *timbre = knobValue[KNOBS_TIMBRE];

    int transpose = (int)lroundf(voice[0] * 2 * TRANSPOSE_RANGE) - TRANSPOSE_RANGE;
    float transposeK = powf(2.0f, transpose / 12.0f);
    float vibDepth = vib[0] * VIB_DEPTH_MAX;
    float vibRate = VIB_RATE_MIN + vib[1] * (VIB_RATE_MAX - VIB_RATE_MIN);
    float formantScale = SCALE_MIN * powf(SCALE_MAX / SCALE_MIN, timbre[2]);

    // Vocal en onda: dos senoidales (apertura y lengua) comunes a todas las
    // voces. La lengua va 90° adelantada: con frecuencias iguales, círculo.
    // Oscila siempre (aunque B no esté en onda) para las notas grabadas en onda,
    // con las últimas frecuencias que se fijaron.
    for (int i = 0; i < 2; i++)
    {
        wavePhase[i] += waveHz(waveValue[i]) * (VOICE_BLOCK_MS / 1000.0f);
        if (wavePhase[i] >= 1.0f)
            wavePhase[i] -= 1.0f;
    }
    float so = sinf(2.0f * PI * wavePhase[0]);
    float waveOpen = 0.5f + 0.5f * so;
    float waveFront = 0.5f + 0.5f * cosf(2.0f * PI * wavePhase[1]);
    waveBlink = so > 0.0f;

    for (int v = 0; v < MAX_VOICES; v++)
    {
        const VoiceSlot &s = slot[v];
        speech[v].setPitch(s.fixedPitch ? s.freq : s.freq * transposeK);
        // Cada nota usa la vocal del modo con que se tocó o grabó; así en un
        // mismo compás conviven notas manuales, al azar y en onda.
        if (s.vowelSrc == VOWEL_RANDOM) // su propia vocal sorteada
            speech[v].setVowel(s.open, s.front);
        else if (s.vowelSrc == VOWEL_WAVE) // la onda común
            speech[v].setVowel(waveOpen, waveFront);
        else // la vocal manual (última fijada con Ω y λ)
            speech[v].setVowel(voice[1], voice[2]);
        speech[v].setBreath(timbre[1] * BREATH_MAX);
        formant[v].setVibrato(vibDepth, vibRate, vib[2]);
        formant[v].setVolume(timbre[0]);
        formant[v].setGlottis(GLOTTIS_OQ, GLOTTIS_BRIGHTNESS, timbre[1]);
        formant[v].setFormantScale(formantScale);
    }

    float bpm = BPM_MIN + rhythm[0] * (BPM_MAX - BPM_MIN);
    float stepMs = 60000.0f / bpm / 4.0f; // semicorcheas
    float probability = rhythm[2];

    // Largo del compás: de a corcheas, con histéresis para que el ruido de
    // la perilla no lo haga saltar entre dos valores vecinos.
    static int lenIdx = (SEQ_LEN_DEFAULT - SEQ_LEN_MIN) / 2;
    float idxRaw = rhythm[1] * SEQ_LEN_CHOICES;
    if (fabsf(idxRaw - lenIdx) > 0.7f)
    {
        lenIdx = (int)lroundf(idxRaw);
        int len = SEQ_LEN_MIN + 2 * lenIdx;
        if (len % 4 == 0)
            Serial.printf("[compas] %d/4\n", len / 4);
        else
            Serial.printf("[compas] %d/8\n", len / 2);
    }
    seqLen = SEQ_LEN_MIN + 2 * lenIdx;
    seqLenShown = seqLen;

    // --- Reloj del compás (secuenciador y azar): avanza un bloque de audio por llamada ---
    if (playMode != PLAY_MELODY)
    {
        float dSteps = VOICE_BLOCK_MS / stepMs;
        for (auto &s : slot)
            if (s.button >= 0)
                s.liveHoldSteps += dSteps;
        seqPos += dSteps;
        while (seqPos >= seqLen)
            seqPos -= seqLen;
        int step = (int)seqPos;
        if (step != seqStep)
        {
            seqStep = step;
            if (playMode == PLAY_SEQ)
                onSeqStep(step, probability);
            else
                onGenStep(step, probability); // en azar, la probabilidad es la densidad
        }
    }

    // --- Botones ---
    bool aHeld = (buttons & (1 << BTN_A)) && abFree;

    // I a IV: la nota del botón con una sílaba al azar. Con A apretado se suma.
    // En los modos melódico y azar también se suma si ya hay otro botón de
    // nota apretado: así se arman acordes apretando varios botones juntos.
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
    {
        if (pressed & (1 << i))
        {
            bool liveHeld = false;
            for (auto &s : slot)
                if (s.button >= 0)
                    liveHeld = true;
            bool stack = aHeld || (playMode != PLAY_SEQ && liveHeld);
            if (aHeld)
                aUsedForChord = true;
            startLiveNote(i, stack);
        }
    }

    // Soltar un botón termina su nota (y en el secuenciador la graba).
    for (int v = 0; v < MAX_VOICES; v++)
        if (slot[v].button >= 0 && (releasedBtns & (1 << slot[v].button)))
            endLiveNote(v);

    // A (al soltarlo): otras cuatro notas, salvo que se haya usado para un acorde
    // o para A + B.
    if (releasedBtns & (1 << BTN_A))
    {
        if (abFree && !aUsedForChord)
        {
            randomSeed(random(0x7FFFFFFF) ^ micros()); // suma el azar del momento en que se tocó
            pickMelodyNotes();
        }
        aUsedForChord = false;
    }

    // B: toque corto = formantes al azar sí/no. Mantenido ~0,8 s: en el
    // secuenciador borra la secuencia; en azar genera un compás nuevo (y al
    // soltarlo no cambia nada más).
    if ((buttons & (1 << BTN_B)) && abFree)
    {
        bHoldMs += VOICE_BLOCK_MS;
        if (playMode != PLAY_MELODY && !bLongDone && bHoldMs >= CLEAR_HOLD_MS)
        {
            bLongDone = true;
            if (playMode == PLAY_SEQ)
            {
                clearSequence();
                Serial.println("[secuenciador] borrado");
            }
            else
                generatePattern();
            for (int v = 0; v < MAX_VOICES; v++)
                if (slot[v].seqOwned)
                    releaseVoice(v);
        }
    }
    if ((releasedBtns & (1 << BTN_B)) && abFree && !bLongDone)
    {
        // Vocal: manual -> azar -> onda -> manual. Al entrar o salir de "onda",
        // Ω y λ cambian lo que controlan en la página VOZ: quedan congeladas
        // hasta que se muevan (así no pisan la vocal manual ni las frecuencias).
        bool wasWave = (vowelMode == VOWEL_WAVE);
        vowelMode = (vowelMode + 1) % NUM_VOWEL_MODES;
        randomFormants = (vowelMode == VOWEL_RANDOM);
        if (wasWave != (vowelMode == VOWEL_WAVE))
        {
            freezeKnob(1);
            freezeKnob(2);
        }
        // (la onda no se reinicia: oscila siempre, así las notas onda que ya
        // suenan no saltan)
        static const char *NAMES[NUM_VOWEL_MODES] = {"manual", "azar", "onda"};
        Serial.printf("[vocal] %s\n", NAMES[vowelMode]);
    }
    if (!(buttons & (1 << BTN_B)))
    {
        bHoldMs = 0;
        bLongDone = false;
    }

    // Qué notas están sonando (para la pantalla).
    uint8_t mask = 0;
    for (int v = 0; v < MAX_VOICES; v++)
        if ((slot[v].button >= 0 || slot[v].seqOwned) && slot[v].noteButton >= 0)
            mask |= 1 << slot[v].noteButton;
    soundingMask = mask;
}


// ---------------------------------------------------------------------
// PANTALLA: arma la foto del estado que dibuja oledInfo.cpp (core 1).
// ---------------------------------------------------------------------
const char *KNOB_MODE_NAMES[NUM_KNOB_MODES] = {"VOZ", "VIBR", "RITMO", "TIMBR"};
const char *KNOB_LABELS[NUM_KNOB_MODES][TOTAL_POTS] = {
    {"Trans", "Abre", "Pos"},
    {"Prof", "Veloc", "Irreg"},
    {"Tempo", "Comp", "Prob"},
    {"Vol", "Soplo", "Tam"},
};

int transposeSemis()
{
    return (int)lroundf(knobValue[KNOBS_VOICE][0] * 2 * TRANSPOSE_RANGE) - TRANSPOSE_RANGE;
}

void formatMeter(char *buf, size_t n, int len)
{
    if (len % 4 == 0)
        snprintf(buf, n, "%d/4", len / 4);
    else
        snprintf(buf, n, "%d/8", len / 2);
}

// Texto del valor de la perilla k en el modo m (con las mismas cuentas que handleInput).
void formatKnob(char *buf, size_t n, int m, int k, float v)
{
    int pct = (int)lroundf(v * 100);
    switch (m)
    {
    case KNOBS_VOICE:
        if (k == 0)
            snprintf(buf, n, "%+dst", transposeSemis());
        else
            snprintf(buf, n, "%d%%", pct);
        break;
    case KNOBS_VIBRATO:
        if (k == 0)
        {
            int d = (int)lroundf(v * VIB_DEPTH_MAX * 10); // décimas de semitono
            snprintf(buf, n, "%d.%dst", d / 10, d % 10);
        }
        else if (k == 1)
        {
            int r = (int)lroundf((VIB_RATE_MIN + v * (VIB_RATE_MAX - VIB_RATE_MIN)) * 10);
            snprintf(buf, n, "%d.%dHz", r / 10, r % 10);
        }
        else
            snprintf(buf, n, "%d%%", pct);
        break;
    case KNOBS_RHYTHM:
        if (k == 0)
            snprintf(buf, n, "%d", (int)lroundf(BPM_MIN + v * (BPM_MAX - BPM_MIN)));
        else if (k == 1)
            formatMeter(buf, n, seqLen);
        else
            snprintf(buf, n, "%d%%", pct);
        break;
    default: // KNOBS_TIMBRE
        if (k == 2)
        {
            int s = (int)lroundf(SCALE_MIN * powf(SCALE_MAX / SCALE_MIN, v) * 100);
            snprintf(buf, n, "x%d.%02d", s / 100, s % 100);
        }
        else
            snprintf(buf, n, "%d%%", pct);
        break;
    }
}

void buildUiState(UiState &ui)
{
    int m = knobMode;
    ui.playMode = playMode;
    ui.knobMode = m;
    ui.knobModeName = KNOB_MODE_NAMES[m];
    for (int k = 0; k < TOTAL_POTS; k++)
    {
        float v = knobSlot(m, k);
        ui.knob[k] = v;
        ui.knobFollowing[k] = knobFollowing[k];
        if (m == KNOBS_VOICE && k >= 1 && vowelMode == VOWEL_WAVE)
        {
            // Vocal en onda: Ω y λ son frecuencias (Hz).
            ui.knobLabel[k] = (k == 1) ? "~Abre" : "~Pos";
            int c = (int)lroundf(waveHz(v) * 100); // centésimas de Hz
            if (c < 100)
                snprintf(ui.knobText[k], sizeof(ui.knobText[k]), ".%02dHz", c);
            else
                snprintf(ui.knobText[k], sizeof(ui.knobText[k]), "%d.%dHz", c / 100, (c % 100) / 10);
        }
        else
        {
            ui.knobLabel[k] = KNOB_LABELS[m][k];
            formatKnob(ui.knobText[k], sizeof(ui.knobText[k]), m, k, v);
        }
    }

    int t = transposeSemis();
    int root = rootNote + t;
    snprintf(ui.scaleText, sizeof(ui.scaleText), "%s %s", NOTE_NAMES[((root % 12) + 12) % 12],
             SCALE_SHORT[scaleIdx]);
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
    {
        int note = melodyNote[i] + t;
        snprintf(ui.noteText[i], sizeof(ui.noteText[i]), "%s%d", NOTE_NAMES[note % 12], note / 12 - 1);
    }

    ui.activeMask = soundingMask | (getButtons() & 0x0F);
    ui.vowelMode = vowelMode;
    ui.bpm = (uint16_t)lroundf(BPM_MIN + knobValue[KNOBS_RHYTHM][0] * (BPM_MAX - BPM_MIN));
    formatMeter(ui.meterText, sizeof(ui.meterText), seqLenShown);
    ui.seqStep = seqStepShown;
    ui.seqLen = seqLenShown;
}

void setup()
{
    Serial.begin(115200);
    // Botones y perillas se leen en este núcleo (el del audio), una vez por
    // bloque: así la pantalla, que tarda en dibujarse, no los demora.
    initControls();
    audioInit();

    // Semilla del azar: ruido de los conversores analógicos y el reloj.
    uint32_t seed = micros();
    for (int i = 0; i < TOTAL_POTS; i++)
        seed = seed * 31 + analogRead(POT_PIN[i]);
    randomSeed(seed);

    clearSequence();
    pickMelodyNotes();
#if RUN_SELFTEST
    delay(300); // tiempo para abrir el monitor serie
    runSelfTest();
#endif
    // La secuencia de arranque (imágenes + C2) la avanza handleInput().
}

void loop()
{
    updateControls(); // ~cada 1,45 ms (un bloque de audio)
    handleInput();
    updateAudioOutput(); // se bloquea hasta que el I2S tiene lugar: marca el ritmo del loop
}

// =====================================================================
// CORE 1: LEDs y pantalla
// =====================================================================
constexpr uint32_t OLED_PERIOD_MS = 50;  // ~20 cuadros por segundo
bool oledOk = false;

void setup1()
{
    initLeds();
    oledOk = initOLED();
    if (oledOk)
        showSplash(false); // boca cerrada
}

void loop1()
{
    uint32_t now = millis();
    // Estrella: encendida con vocal al azar; en onda, parpadea al ritmo de la apertura.
    bool star = (vowelMode == VOWEL_RANDOM) || (vowelMode == VOWEL_WAVE && waveBlink);
    updateLeds(getButtons(), knobMode, playMode, star, seqStepShown, seqLenShown);

    // Secuencia de arranque: la imagen sigue la fase que marca el core 0
    // (boca abierta solo mientras suena el C2). Mientras tanto el audio, los
    // botones y los LEDs ya funcionan.
    static uint8_t shownPhase = BOOT_PRE;
    uint8_t phase = bootPhase;
    if (oledOk && phase != shownPhase && phase != BOOT_DONE)
        showSplash(phase == BOOT_SING);
    shownPhase = phase;

    static uint32_t lastOled = 0;
    if (oledOk && phase == BOOT_DONE && now - lastOled >= OLED_PERIOD_MS)
    {
        lastOled = now;
        static UiState ui;
        buildUiState(ui);
        updateOLED(ui); // ~25 ms por I2C: por eso va en este núcleo
    }

#if DEBUG_SERIAL
    static uint32_t lastPrint = 0;
    if (now - lastPrint >= 1000)
    {
        lastPrint = now;
        Serial.printf("perillas %.2f %.2f %.2f | botones ", getPot(0), getPot(1), getPot(2));
        for (int i = 0; i < NUM_BUTTONS; i++)
            Serial.print((getButtons() >> i) & 1);
        Serial.printf(" | voces %u | carga %lu%% (pico %lu%%)\n",
                      activeVoices, audioLoadPct, audioLoadMaxPct);
        audioLoadMaxPct = 0;
    }
#endif

    delay(1);
}
