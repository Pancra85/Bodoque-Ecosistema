#include "formant.h"
#include <math.h>

namespace
{
constexpr float PI_F = 3.14159265f;
constexpr float Q28 = 268435456.0f;

// Rangos de la aspereza (roughness = 1).
constexpr float JITTER_MAX = 0.04f;  // ±4 % de variación del período, ciclo a ciclo
constexpr float SHIMMER_MAX = 0.35f; // ±35 % (~±3 dB) de variación de amplitud, ciclo a ciclo

// Irregularidad del vibrato (irregularity = 1).
constexpr float VIB_IRREG_RATE = 0.4f;  // ±40 % de la velocidad
constexpr float VIB_IRREG_DEPTH = 0.6f; // ±60 % de la profundidad
constexpr int VIB_VARIATION_BLOCKS = 100;
constexpr float VIB_VARIATION_GLIDE_MS = 120.0f;

// Cuarto formante fijo: no cambia mucho entre vocales pero suma naturalidad.
constexpr float F4_HZ = 3300.0f;
constexpr float B4_HZ = 250.0f;

// Ganancia de salida (Q16: 65536 = ×1). Ajustada con tools/voz_sim.py.
constexpr int32_t VOICE_GAIN = 17000;

// Nasalidad (calibrada con tools/voz_sim.py). AN (0..1) lleva:
//  - el par nasal: resonancia en FNP_HZ y anti-resonancia que va de FNP_HZ
//    (AN = 0, se anulan) a FNZ_ON_HZ (AN = 1): murmullo grave de la nariz.
//  - la muesca de lugar: anti-resonancia + resonancia en FNotch; el ancho
//    de la anti-resonancia va de NOTCH_BW_OFF (AN = 0, se anulan) a NOTCH_BW_ON.
constexpr float FNP_HZ = 270.0f, BNP_HZ = 200.0f;
constexpr float FNZ_ON_HZ = 450.0f, BNZ_HZ = 100.0f;
constexpr float NOTCH_BW_ON = 100.0f, NOTCH_BW_OFF = 500.0f;

// El tono se suaviza siempre igual (evita saltos al mover la perilla).
constexpr float PITCH_GLIDE_MS = 15.0f;
// Volumen y tamaño del tracto también se suavizan (vienen de perillas).
constexpr float KNOB_GLIDE_MS = 20.0f;

// Compensación de volumen para vocales cerradas: con F1 bajo casi toda la
// energía queda en graves que un parlante chico no reproduce. Se sube la
// ganancia de la voz de forma lineal en dB entre estos dos valores de F1.
constexpr float COMP_F1_LOW = 300.0f;  // F1 en el que se aplica toda la compensación
constexpr float COMP_F1_HIGH = 700.0f; // F1 desde el que ya no se compensa
constexpr float COMP_MAX_DB = 5.0f;    // intermedio: ni muy natural ni muy forzado

float glideCoef(float ms)
{
    if (ms <= 0.0f)
        return 1.0f;
    return 1.0f - expf(-VOICE_BLOCK_MS / ms);
}

int32_t toQ15(float v)
{
    if (v < 0.0f)
        v = 0.0f;
    if (v > 1.0f)
        v = 1.0f;
    return (int32_t)(v * 32767.0f);
}

// Refuerzo general de volumen (sobre las ganancias de arriba). Los picos que
// se pasan del máximo los aplasta la saturación suave de la mezcla (synth.cpp).
constexpr float OUTPUT_BOOST = 2.5f; // ~+8 dB

// ---------------------------------------------------------------------
// TABLAS PRECALCULADAS (reemplazan sinf/cosf/expf en el cálculo por bloque)
// Se llenan una sola vez al arrancar y se leen interpolando linealmente.
// ---------------------------------------------------------------------
// Seno de una vuelta completa: 1024 puntos (+1 para interpolar el último).
// Error máximo ~5·10⁻⁶: corre un formante ~1 Hz como mucho (en los más
// graves), muy por debajo de lo que se nota (3-5 %).
constexpr int SIN_N = 1024;
float sinTable[SIN_N + 1];

// exp(-x) para x entre 0 y 0,5 (cubre anchos de banda hasta ~7000 Hz).
// Error relativo ~5·10⁻⁷.
constexpr int EXP_N = 256;
constexpr float EXP_MAX = 0.5f;
float expTable[EXP_N + 1];

bool tablesReady = false;

void buildTables()
{
    if (tablesReady)
        return;
    for (int i = 0; i <= SIN_N; i++)
        sinTable[i] = sinf(2.0f * PI_F * i / SIN_N);
    for (int i = 0; i <= EXP_N; i++)
        expTable[i] = expf(-EXP_MAX * i / EXP_N);
    tablesReady = true;
}

// Seno de t vueltas (t = 1 equivale a 2·pi).
inline float sinTurn(float t)
{
    t -= (int)t;
    if (t < 0.0f)
        t += 1.0f;
    float x = t * SIN_N;
    int i = (int)x;
    float fr = x - i;
    return sinTable[i] + (sinTable[i + 1] - sinTable[i]) * fr;
}

inline float cosTurn(float t) { return sinTurn(t + 0.25f); }

// exp(-x) para x >= 0.
inline float expNeg(float x)
{
    if (x >= EXP_MAX)
        return expf(-x); // fuera de la tabla (no pasa con los valores usados)
    float p = x * (EXP_N / EXP_MAX);
    int i = (int)p;
    float fr = p - i;
    return expTable[i] + (expTable[i + 1] - expTable[i]) * fr;
}

// 2^x para |x| chico (el vibrato llega a ~±0,2): serie de Taylor de e^(x·ln2).
// Error < 0,1 cents.
inline float exp2Small(float x)
{
    float y = x * 0.69314718f;
    return 1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6.0f)));
}
} // namespace

// ---------------------------------------------------------------------
// Resonador
// ---------------------------------------------------------------------
void Resonator::set(float freq, float bw)
{
    float r = expNeg(PI_F * bw / VOICE_FS);
    float C = -r * r;
    float B = 2.0f * r * cosTurn(freq / VOICE_FS);
    float A = 1.0f - B - C;
    a = (int32_t)(A * Q28);
    b = (int32_t)(B * Q28);
    c = (int32_t)(C * Q28);
}

void Resonator::setPeak(float freq, float bw)
{
    float r = expNeg(PI_F * bw / VOICE_FS);
    float C = -r * r;
    float t = freq / VOICE_FS; // frecuencia en vueltas por muestra (w = 2·pi·t)
    float cw = cosTurn(t), c2w = cosTurn(2.0f * t);
    float sw = sinTurn(t), s2w = sinTurn(2.0f * t);
    float B = 2.0f * r * cw;
    // |1 - B·e^-jw - C·e^-2jw| en la frecuencia central
    float re = 1.0f - B * cw - C * c2w;
    float im = B * sw + C * s2w;
    float A = sqrtf(re * re + im * im);
    a = (int32_t)(A * Q28);
    b = (int32_t)(B * Q28);
    c = (int32_t)(C * Q28);
}

void AntiResonator::set(float freq, float bw)
{
    float r = expNeg(PI_F * bw / VOICE_FS);
    float C = -r * r;
    float B = 2.0f * r * cosTurn(freq / VOICE_FS);
    float A = 1.0f - B - C;
    a = (int32_t)(65536.0f / A);
    b = (int32_t)(-B / A * 65536.0f);
    c = (int32_t)(-C / A * 65536.0f);
}

// Cambios por debajo de esto no se escuchan: ~0,2 % de frecuencia (~3,5 cents)
// y medio Hz de ancho de banda.
static inline bool resonatorChanged(float f, float bw, float lastF, float lastBw)
{
    return fabsf(f - lastF) > 0.002f * f + 0.1f || fabsf(bw - lastBw) > 0.5f;
}

void Resonator::update(float freq, float bw)
{
    if (!resonatorChanged(freq, bw, lastF, lastBw))
        return;
    set(freq, bw);
    lastF = freq;
    lastBw = bw;
}

void Resonator::updatePeak(float freq, float bw)
{
    if (!resonatorChanged(freq, bw, lastF, lastBw))
        return;
    setPeak(freq, bw);
    lastF = freq;
    lastBw = bw;
}

// ---------------------------------------------------------------------
// Sintetizador
// ---------------------------------------------------------------------
void FormantSynth::init(uint32_t seed)
{
    buildTables(); // solo la primera vez
    rng = seed ? seed : 2463534242u; // cada voz con su propio ruido
    coefTick = seed & 1;             // voces con semillas pares e impares se alternan
    cur = {120, 700, 1300, 2500, 80, 90, 150, 0, 0, 1000};
    tgt = cur;
    r4.set(F4_HZ, B4_HZ);
    rNP.set(FNP_HZ, BNP_HZ);
    voiceGainQ = (int32_t)(VOICE_GAIN * OUTPUT_BOOST);
}

int32_t FormantSynth::randQ15()
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return ((int32_t)rng) >> 16;
}

void FormantSynth::setGlottis(float openQuotient, float brightness, float roughness)
{
    if (openQuotient < 0.2f)
        openQuotient = 0.2f;
    if (openQuotient > 0.95f)
        openQuotient = 0.95f;
    invOqQ8 = (uint32_t)(256.0f / openQuotient);
    // brillo 0..1 -> coeficiente del pasabajos 0,1..0,9 (0,5 = el valor original)
    tiltK = (int32_t)((0.1f + 0.8f * brightness) * 32768.0f);
    jitterAmtQ = (int32_t)(roughness * JITTER_MAX * 65536.0f);
    shimmerAmtQ = (int32_t)(roughness * SHIMMER_MAX * 32768.0f);
}

// Los campos de VoiceParams que van con rampa lineal.
static float VoiceParams::*const RAMP_FIELDS[7] = {
    &VoiceParams::F1, &VoiceParams::F2, &VoiceParams::F3,
    &VoiceParams::B1, &VoiceParams::B2, &VoiceParams::B3,
    &VoiceParams::AN};

void FormantSynth::setTarget(const VoiceParams &p, float freqGlideMs, float ampGlideMs)
{
    tgt = p;

    // Formantes: rampa lineal. Si el objetivo cambió, se calcula el paso para
    // llegar en freqGlideMs. Si es un retoque de la misma rampa (por ejemplo
    // la perilla moviéndose un poco), se mantiene el momento de llegada.
    bool changed = false;
    for (int k = 0; k < NUM_RAMP; k++)
        if (fabsf(p.*RAMP_FIELDS[k] - rampTgt[k]) > 0.5f)
            changed = true;
    if (changed)
    {
        int n;
        if (rampLeft > 0 && freqGlideMs == rampMs)
            n = rampLeft;
        else
        {
            n = (int)lroundf(freqGlideMs / VOICE_BLOCK_MS);
            if (n < 1)
                n = 1;
            // Cambio chico (vocal en onda, perilla moviéndose): se sigue casi
            // enseguida; la rampa larga queda para los saltos (consonante -> vocal).
            bool small = true;
            for (int k = 0; k < NUM_RAMP; k++)
            {
                float c = cur.*RAMP_FIELDS[k];
                if (fabsf(p.*RAMP_FIELDS[k] - c) > 0.05f * fabsf(c) + 0.05f)
                    small = false;
            }
            if (small && n > 2)
                n = 2;
        }
        rampMs = freqGlideMs;
        for (int k = 0; k < NUM_RAMP; k++)
        {
            rampTgt[k] = p.*RAMP_FIELDS[k];
            rampStep[k] = (rampTgt[k] - cur.*RAMP_FIELDS[k]) / n;
        }
        rampLeft = n;
    }

    // glideCoef usa expf: solo se recalcula si cambió el tiempo pedido.
    if (ampGlideMs != lastAmpGlideMs)
    {
        kAmp = glideCoef(ampGlideMs);
        lastAmpGlideMs = ampGlideMs;
    }
}

void FormantSynth::renderBlock(int32_t *mix)
{
    // 1) Acercar los parámetros actuales al objetivo.
    static const float kPitch = glideCoef(PITCH_GLIDE_MS);
    cur.f0 += (tgt.f0 - cur.f0) * kPitch;

    // Formantes: un paso de la rampa lineal.
    if (rampLeft > 0)
    {
        rampLeft--;
        for (int k = 0; k < NUM_RAMP; k++)
            cur.*RAMP_FIELDS[k] = (rampLeft == 0) ? rampTgt[k] : cur.*RAMP_FIELDS[k] + rampStep[k];
    }

    // Amplitudes: suavizado exponencial.
    cur.AV += (tgt.AV - cur.AV) * kAmp;
    // Nasalidad: el centro de la muesca solo cambia mientras se pide nasal
    // (al salir hacia la vocal se mantiene, mientras AN baja a 0).
    if (tgt.AN > 0.0f)
        notchF = tgt.FNotch;
    bool nasalWasOn = nasalOn;
    nasalOn = cur.AN > 0.001f;
    if (nasalOn && !nasalWasOn)
    {
        rNP.y1 = rNP.y2 = rNotchP.y1 = rNotchP.y2 = 0;
        rNZ.x1 = rNZ.x2 = rNotchZ.x1 = rNotchZ.x2 = 0;
    }

    static const float kKnob = glideCoef(KNOB_GLIDE_MS);
    volume += (volumeTgt - volume) * kKnob;
    scale += (scaleTgt - scale) * kKnob;

    // 2) Recalcular coeficientes (los formantes escalados por el tamaño del tracto).
    //    Solo un bloque sí y otro no (~345 veces por segundo sobra para que
    //    las transiciones suenen suaves), y solo los que cambiaron.
    float F1s = cur.F1 * scale;
    bool coefTurn = (++coefTick & 1) == 0;
    // Filtros nasales: siguen a AN (que se desliza); al encenderse se
    // calculan enseguida aunque no sea su turno.
    if (nasalOn && (coefTurn || !nasalWasOn))
    {
        // Con AN = 0 la anti-resonancia es idéntica a la resonancia (se anulan).
        rNZ.set(FNP_HZ + cur.AN * (FNZ_ON_HZ - FNP_HZ), BNP_HZ + cur.AN * (BNZ_HZ - BNP_HZ));
        rNotchP.update(notchF, NOTCH_BW_OFF);
        rNotchZ.set(notchF, NOTCH_BW_OFF + cur.AN * (NOTCH_BW_ON - NOTCH_BW_OFF));
    }
    if (coefTurn)
    {
        r1.update(F1s, cur.B1);
        r2.update(cur.F2 * scale, cur.B2);
        r3.update(cur.F3 * scale, cur.B3);
        r4.update(F4_HZ * scale, B4_HZ);
        // Compensación por F1 bajo (powf): solo si F1 cambió.
        if (fabsf(F1s - compF1) > 2.0f)
        {
            compF1 = F1s;
            float t = (COMP_F1_HIGH - F1s) / (COMP_F1_HIGH - COMP_F1_LOW);
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            compGain = powf(10.0f, COMP_MAX_DB * t / 20.0f);
        }
    }

    // Ganancias de salida: compensación por F1 bajo (solo en la voz) y volumen.
    float vol = volume * volume; // curva cuadrática: más natural al oído
    int32_t vg1 = (int32_t)(VOICE_GAIN * OUTPUT_BOOST * compGain * vol);
    int32_t vgStep = (vg1 - voiceGainQ) / VOICE_BLOCK;
    int32_t vg = voiceGainQ;

    // Vibrato: se actualiza una vez por bloque (~690 veces por segundo, sobra para 2-9 Hz).
    vibDepth += (vibDepthTgt - vibDepth) * kKnob;

    // Variación lenta aleatoria de velocidad y profundidad del vibrato.
    static const float kVibVariation = glideCoef(VIB_VARIATION_GLIDE_MS);
    if (--vibVariationTimer <= 0)
    {
        vibVariationTimer = VIB_VARIATION_BLOCKS;
        vibTargetRate = randQ15() / 32768.0f;
        vibTargetDepth = randQ15() / 32768.0f;
    }
    vibVariationRate += (vibTargetRate - vibVariationRate) * kVibVariation;
    vibVariationDepth += (vibTargetDepth - vibVariationDepth) * kVibVariation;
    float rate = vibRate * (1.0f + VIB_IRREG_RATE * vibIrreg * vibVariationRate);
    float depth = vibDepth * (1.0f + VIB_IRREG_DEPTH * vibIrreg * vibVariationDepth);

    vibPhase += rate * (VOICE_BLOCK / VOICE_FS);
    if (vibPhase >= 1.0f)
        vibPhase -= 1.0f;
    float f0 = cur.f0;
    if (depth > 0.001f) // sin vibrato no hace falta calcular sinf ni powf
    {
        float vibSemis = depth * sinTurn(vibPhase);
        f0 *= exp2Small(vibSemis / 12.0f);
    }

    uint32_t phaseInc = (uint32_t)(f0 * (4294967296.0f / VOICE_FS));
    // Incremento del período actual (con su desvío de jitter).
    uint32_t periodInc = (uint32_t)(((uint64_t)phaseInc * (uint32_t)jitterQ16) >> 16);

    // Las amplitudes se interpolan muestra a muestra dentro del bloque
    // para que no haya "escalones" audibles.
    int32_t av1 = toQ15(cur.AV);
    int32_t avStep = (av1 - avQ) / VOICE_BLOCK;
    int32_t av = avQ;

    // 3) Generar las muestras.
    for (int n = 0; n < VOICE_BLOCK; n++)
    {
        av += avStep;

        // Pulso glotal: derivada de un pulso polinómico (2t - 3t²) durante
        // la fase abierta, cero durante la fase cerrada.
        uint32_t prevPhase = phase;
        phase += periodInc;
        if (phase < prevPhase)
        {
            // Empieza un período glotal nuevo: se sortea su desvío de
            // duración (jitter) y de amplitud (shimmer).
            jitterQ16 = 65536 + ((randQ15() * jitterAmtQ) >> 15);
            shimmerQ15 = 32768 + ((randQ15() * shimmerAmtQ) >> 15);
            periodInc = (uint32_t)(((uint64_t)phaseInc * (uint32_t)jitterQ16) >> 16);
        }
        uint32_t t = ((phase >> 16) * invOqQ8) >> 8; // Q16, 65536 = fin de la fase abierta
        int32_t g = 0;
        if (t < 65536)
        {
            int32_t t14 = (int32_t)(t >> 2);
            g = (2 * t14 * 16384 - 3 * t14 * t14) >> 13; // Q15
            g = (g * shimmerQ15) >> 15;
        }
        tilt += (int32_t)(((int64_t)(g - tilt) * tiltK) >> 15);

        // Fuente glotal -> resonancias nasales y cascada de formantes.
        int32_t src = (tilt * av) >> 15;
        if (nasalOn) // la nariz, antes de la boca
            src = rNotchZ.tick(rNotchP.tick(rNZ.tick(rNP.tick(src))));
        int32_t v = r4.tick(r3.tick(r2.tick(r1.tick(src))));

        vg += vgStep;
        int32_t s = (int32_t)(((int64_t)v * vg) >> 16);
        mix[n] += s; // se suma a la mezcla (el pasaaltos y la saturación van en la mezcla)
    }

    voiceGainQ = vg1;
    avQ = av1;
}
