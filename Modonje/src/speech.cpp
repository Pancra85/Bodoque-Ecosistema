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

// ---------------------------------------------------------------------
// CONSONANTES (calibradas con tools/voz_sim.py). Cada una es una lista de
// tramos; después del último tramo viene la vocal. Columnas:
//   F1   F2   F3  bwScale  AV   AH   AF  | ALo AMid AHi ABy | dur fGlide aGlide
//
// - Oclusivas (p t k / b d g): primero la oclusión, con los formantes en el
//   "locus" del punto de articulación; después la explosión y (en las
//   sordas) una aspiración breve. Al arrancar la vocal los formantes viajan
//   en línea recta desde el locus: esa transición es la que hace escuchar
//   p, t o k.
// - La forma del ruido (columnas ALo..ABy) distingue el punto de articulación:
//   p grave y difusa, t aguda, k compacta en el F2 de la vocal; s aguda,
//   sh media, f pareja y suave.
// - En las sonoras (b d g z) el ruido sale a pulsos con la voz (formant.cpp).
// ---------------------------------------------------------------------
const Segment SEG_P[] = {
    {250, 800, 2200, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6},           // oclusión (labios cerrados)
    {250, 800, 2200, 1, 0, 0, 1.0f, 1.4f, 0, 0, 0.35f, 10, 8, 1}, // explosión grave y difusa
    {250, 800, 2200, 1, 0, 0.35f, 0, 0, 0, 0, 0, 15, 8, 3},       // aspiración breve
};
const Segment SEG_T[] = {
    {300, 1750, 2650, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6},
    {300, 1750, 2650, 1, 0, 0, 1.0f, 0, 0.4f, 1.0f, 0.3f, 12, 8, 1}, // explosión aguda
    {300, 1750, 2650, 1, 0, 0.35f, 0, 0, 0, 0, 0, 15, 8, 3},
};
const Segment SEG_K[] = {
    {280, -1, -1, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6},             // locus pegado al F2 de la vocal
    {280, -1, -1, 1, 0, 0, 1.0f, 1.0f, 0.3f, 0, 0, 18, 8, 1},    // explosión compacta en F2
    {280, -1, -1, 1, 0, 0.4f, 0, 0, 0, 0, 0, 20, 8, 3},
};
const Segment SEG_S[] = {
    {300, 1700, 2600, 1, 0, 0, 1.0f, 0, 0.1f, 1.0f, 0, 130, 10, 15}, // ruido agudo
};
const Segment SEG_SH[] = {
    {300, 1900, 2400, 1, 0, 0, 1.0f, 0, 1.0f, 0.4f, 0, 140, 10, 15}, // ruido medio
};
const Segment SEG_F[] = {
    {300, 900, 2200, 1, 0, 0, 0.5f, 0, 0, 0.2f, 1.0f, 120, 10, 15}, // ruido parejo y suave
};
const Segment SEG_H[] = {
    {-1, -1, -1, 1, 0, 0.6f, 0, 0, 0, 0, 0, 90, 10, 15}, // aspiración filtrada por la vocal
};
const Segment SEG_B[] = {
    {200, 700, 2200, 1, 0.25f, 0, 0, 0, 0, 0, 0, 60, 8, 6},            // oclusión sonora (barra de voz)
    {250, 700, 2200, 1, 0.25f, 0, 1.0f, 1.0f, 0, 0, 0.8f, 10, 8, 1},   // explosión grave
};
const Segment SEG_D[] = {
    {200, 1750, 2650, 1, 0.25f, 0, 0, 0, 0, 0, 0, 60, 8, 6},
    {300, 1750, 2650, 1, 0.25f, 0, 1.0f, 0, 0.4f, 1.0f, 0.3f, 10, 8, 1}, // explosión aguda
};
const Segment SEG_G[] = {
    {200, -1, -1, 1, 0.25f, 0, 0, 0, 0, 0, 0, 60, 8, 6},
    {280, -1, -1, 1, 0.25f, 0, 0.8f, 1.0f, 0.3f, 0, 0, 12, 8, 1},     // explosión compacta en F2
};
const Segment SEG_Z[] = {
    {300, 1700, 2600, 1, 0.5f, 0, 0.8f, 0, 0.1f, 1.0f, 0, 110, 10, 15}, // s con voz (ruido a pulsos)
};
// Nasales: murmullo con la resonancia de la nariz y un "hueco" (última
// columna, Hz) que depende de dónde se cierra la boca: labios (m) o lengua (n).
const Segment SEG_M[] = {
    {450, 1000, 2200, 1.5f, 0.65f, 0, 0, 0, 0, 0, 0, 80, 10, 10, 1000},
};
const Segment SEG_N[] = {
    {450, 1700, 2650, 1.5f, 0.65f, 0, 0, 0, 0, 0, 0, 70, 10, 10, 2000},
};
const Segment SEG_L[] = {
    {360, 1500, 2800, 1.5f, 0.6f, 0, 0, 0, 0, 0, 0, 70, 15, 10},
};
const Segment SEG_R[] = {
    {450, 1400, 1800, 1, 0.7f, 0, 0, 0, 0, 0, 0, 30, 15, 8}, // vocal breve, F3 bajo
    {350, 1500, 1700, 1, 0.08f, 0, 0, 0, 0, 0, 0, 22, 6, 3}, // golpe de la lengua: la voz casi se corta
};
const Segment SEG_W[] = {
    {300, 610, 2200, 1, 0.6f, 0, 0, 0, 0, 0, 0, 70, 15, 10}, // deslizamiento desde una u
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
    SYL(SEG_P, 45, 6),
    SYL(SEG_T, 45, 6),
    SYL(SEG_K, 50, 6),
    SYL(SEG_S, 40, 8),
    SYL(SEG_M, 15, 6),  // nasales: el paso a la vocal es brusco
    SYL(SEG_L, 30, 10),
    SYL(SEG_N, 15, 6),
    SYL(SEG_R, 25, 4),
    SYL(SEG_B, 45, 6),
    SYL(SEG_D, 45, 6),
    SYL(SEG_G, 50, 6),
    SYL(SEG_F, 40, 8),
    SYL(SEG_SH, 40, 8),
    SYL(SEG_Z, 40, 8),
    SYL(SEG_H, 25, 10),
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
    VoiceParams p = {pitch, vF1, vF2, vF3, B1_HZ, B2_HZ, B3_HZ, 0, 0, 0, 0, 0, 0, 0, 0, 1000};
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
        p.AH = sg.AH;
        p.AF = sg.AF;
        p.ALo = sg.ALo;
        p.AMid = sg.AMid;
        p.AHi = sg.AHi;
        p.ABy = sg.ABy;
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
        p.AH = breath;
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
