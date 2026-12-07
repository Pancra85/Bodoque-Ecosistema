#pragma once
#include <stdint.h>

// =====================================================================
// MOTOR DE SÍNTESIS POR FORMANTES (estilo Klatt, en punto fijo)
// =====================================================================
//
//   pulso glotal (tono f0) ─┐
//                           ├─> F1 -> F2 -> F3 -> F4 ───────────┐  (voz y aspiración)
//   ruido (aspiración AH) ──┘                                   │
//                                  ┌─> banda grave (en F2) ─┐   ├─> salida
//   ruido (fricación AF) ──────────┼─> banda media (~2,7 k) ┼───┘  (s, sh, f,
//                                  ├─> banda aguda (~5,5 k) ┤      explosiones)
//                                  └─> sin filtrar ─────────┘
//
// Con voz, el ruido sale "a pulsos": baja mientras la glotis está cerrada.
//
// El RP2040 no tiene unidad de punto flotante, así que el cálculo de
// cada muestra se hace con enteros. Los coeficientes de los filtros se
// calculan con float una sola vez por bloque, que es barato.

constexpr float VOICE_FS = 44100.0f; // tiene que coincidir con el I2S
constexpr int VOICE_BLOCK = 64;      // muestras por bloque (~1,45 ms)
constexpr float VOICE_BLOCK_MS = VOICE_BLOCK * 1000.0f / VOICE_FS;

// Todo lo que define el sonido en un instante.
struct VoiceParams
{
    float f0;         // tono (Hz)
    float F1, F2, F3; // formantes (Hz)
    float B1, B2, B3; // anchos de banda de los formantes (Hz)
    float AV;         // amplitud de la voz (0..1)
    float AH;         // aspiración: ruido que entra por la fuente (0..1)
    float AF;         // fricación: ruido filtrado en paralelo (0..1)
    // Forma del ruido de fricación: cuánto de cada banda (0..1, normalizadas
    // para dar el mismo nivel). La banda grave se centra en F2.
    float ALo, AMid, AHi, ABy;
    // Nasalidad (m, n): AN = cantidad (0..1, se desliza como los formantes);
    // FNotch = centro del "hueco" de la nariz (~1000 Hz m, ~2000 Hz n).
    float AN, FNotch;
};

// Resonador de 2 polos: y[n] = A·x[n] + B·y[n-1] + C·y[n-2]
// Coeficientes en Q28 (entero = valor real × 2^28).
struct Resonator
{
    int32_t a = 0, b = 0, c = 0;
    int32_t y1 = 0, y2 = 0;

    void set(float freq, float bw);     // ganancia 1 en 0 Hz (como Klatt)
    void setPeak(float freq, float bw); // ganancia 1 en la frecuencia central

    // Igual que set/setPeak, pero solo recalcula si la frecuencia o el ancho
    // de banda cambiaron de forma audible (ahorra cálculo con decimales).
    void update(float freq, float bw);
    void updatePeak(float freq, float bw);
    float lastF = -1.0f, lastBw = -1.0f;

    inline int32_t tick(int32_t x)
    {
        int64_t acc = (int64_t)a * x + (int64_t)b * y1 + (int64_t)c * y2;
        int32_t y = (int32_t)(acc >> 28);
        y2 = y1;
        y1 = y;
        return y;
    }
};

// Anti-resonador: el inverso de Resonator::set (ganancia 1 en 0 Hz y un
// "hueco" en la frecuencia central). y[n] = A'·x[n] + B'·x[n-1] + C'·x[n-2]
// Coeficientes en Q16: pueden valer cientos (no entran en Q28).
struct AntiResonator
{
    int32_t a = 65536, b = 0, c = 0;
    int32_t x1 = 0, x2 = 0;

    void set(float freq, float bw);

    inline int32_t tick(int32_t x)
    {
        int64_t acc = (int64_t)a * x + (int64_t)b * x1 + (int64_t)c * x2;
        x2 = x1;
        x1 = x;
        return (int32_t)(acc >> 16);
    }
};

class FormantSynth
{
public:
    void init(uint32_t seed); // seed: semilla del ruido (distinta en cada voz)

    // Hacia dónde tienen que ir los parámetros y en cuánto tiempo.
    // freqGlideMs: velocidad de los formantes (las transiciones de las consonantes).
    // ampGlideMs:  velocidad de las amplitudes (ataques y cortes).
    void setTarget(const VoiceParams &p, float freqGlideMs, float ampGlideMs);

    // Genera VOICE_BLOCK muestras y las SUMA a mix (sin recortar).
    void renderBlock(int32_t *mix);

    // Volumen general (0..1). Se suaviza solo.
    void setVolume(float v) { volumeTgt = v < 0 ? 0 : (v > 1 ? 1 : v); }
    // Tamaño del tracto vocal: multiplica todos los formantes (F1..F4).
    // < 1 = tracto más largo (voz más grande), > 1 = más corto (voz más chica).
    void setFormantScale(float s) { scaleTgt = s; }
    // Vibrato: oscilación senoidal del tono. depth en semitonos, rate en Hz.
    // irregularity (0..1): variación aleatoria lenta de la velocidad y la profundidad.
    void setVibrato(float depthSemitones, float rateHz, float irregularity)
    {
        vibDepthTgt = depthSemitones;
        vibRate = rateHz;
        vibIrreg = irregularity;
    }

    // Glotis (cómo vibran las cuerdas vocales):
    //   openQuotient: fracción del período con la glotis abierta (0,4 tensa .. 0,8 relajada)
    //   brightness:   0..1, cuánto se suavizan los agudos de la fuente (0 = oscura)
    //   roughness:    0..1, irregularidad ciclo a ciclo del tono y la amplitud (ronquera)
    void setGlottis(float openQuotient, float brightness, float roughness);

    const VoiceParams &current() const { return cur; }

private:
    VoiceParams cur{}, tgt{};
    float kAmp = 1.0f;

    // Los formantes (F1..F3, B1..B3) van al objetivo en línea recta y en el
    // tiempo pedido (no exponencial): las transiciones de las consonantes
    // quedan más definidas.
    static constexpr int NUM_RAMP = 7; // F1 F2 F3 B1 B2 B3 AN
    int rampLeft = 0;            // bloques que faltan para llegar
    float rampStep[NUM_RAMP] = {};
    float rampTgt[NUM_RAMP] = {};
    float rampMs = -1.0f;

    float volumeTgt = 1.0f, volume = 1.0f;
    float scaleTgt = 1.0f, scale = 1.0f;
    // Ahorro de cálculo: los coeficientes se recalculan un bloque sí y otro no
    // (cada voz en bloques alternados para repartir la carga), y algunas
    // cuentas se guardan para no repetirlas si no cambió lo que las define.
    uint8_t coefTick = 0;
    float lastAmpGlideMs = -1.0f;
    float compF1 = -1.0f, compGain = 1.0f;

    float vibDepthTgt = 0.0f, vibDepth = 0.0f, vibRate = 5.0f;
    float vibPhase = 0.0f; // 0..1, una vuelta = un ciclo de vibrato
    float vibIrreg = 0.0f;
    float vibNoiseRate = 0, vibNoiseDepth = 0;   // ruido lento actual (-1..1)
    float vibTargetRate = 0, vibTargetDepth = 0; // hacia dónde va el ruido lento
    int vibNoiseTimer = 0;                       // bloques hasta el próximo objetivo

    // Glotis
    uint32_t invOqQ8 = (uint32_t)(256.0f / 0.6f); // 1 / cociente de apertura, Q8
    int32_t tiltK = 16384;                        // pasabajos de la fuente, Q15
    int32_t jitterAmtQ = 0;                       // máxima variación del período, Q16
    int32_t shimmerAmtQ = 0;                      // máxima variación de amplitud, Q15
    int32_t jitterQ16 = 65536;                    // factor del período actual
    int32_t shimmerQ15 = 32768;                   // factor de amplitud del período actual

    int32_t randQ15(); // número aleatorio en ±32768
    int32_t voiceGainQ = 0, fricGainQ = 0; // ganancias del bloque anterior (Q16)

    Resonator r1, r2, r3, r4;
    Resonator rLo, rMid, rHi; // banco de filtros del ruido de fricación

    // Nasalidad: par nasal (resonancia + anti-resonancia, murmullo grave) y
    // muesca de lugar (anti-resonancia angosta + resonancia ancha). Con AN = 0
    // se anulan y no se calculan.
    Resonator rNP, rNotchP;
    AntiResonator rNZ, rNotchZ;
    float notchF = 1000.0f;
    bool nasalOn = false;

    uint32_t phase = 0;     // fase del pulso glotal (una vuelta = un período)
    int32_t tilt = 0;       // estado del pasabajos de la fuente
    uint32_t rng = 2463534242u;

    int32_t avQ = 0, ahQ = 0, afQ = 0; // amplitudes al final del bloque anterior (Q15)
};
