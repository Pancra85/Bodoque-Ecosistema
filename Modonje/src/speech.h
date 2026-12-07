#pragma once
#include "formant.h"

// Sílabas que se pueden disparar. La vocal la ponen las perillas.
enum Syllable : uint8_t
{
    SYL_VOWEL, // solo la vocal
    SYL_P,
    SYL_T,
    SYL_K,
    SYL_S,
    SYL_M,
    SYL_L,
    SYL_N,
    SYL_R,
    SYL_B,
    SYL_D,
    SYL_G,
    SYL_F,
    SYL_SH,
    SYL_Z,
    SYL_H,
    SYL_W,
    NUM_SYLLABLES
};

// Un tramo de una consonante: valores objetivo, cuánto dura y qué tan
// rápido se llega a ellos. Un formante < 0 significa "usar el de la vocal".
struct Segment
{
    float F1, F2, F3;
    float bwScale;     // multiplica los anchos de banda de F2 y F3 (1 = normal)
    float AV, AH, AF;  // voz, aspiración, fricación
    // Forma del ruido de fricación (0..1 cada una): banda grave (centrada en
    // el F2 de este tramo), media (~2,7 kHz), aguda (~5,5 kHz) y sin filtrar.
    float ALo, AMid, AHi, ABy;
    uint16_t durMs;
    uint16_t freqGlideMs, ampGlideMs;
    // Nasales: centro del "hueco" de la nariz en Hz (0 = no es nasal).
    float FNotch;
};

class Speech
{
public:
    void init();
    void setPitch(float hz);
    void setVowel(float open, float front); // 0..1: cerrada→abierta, posterior→anterior
    void setBreath(float b) { breath = b; } // aspiración mezclada en la vocal (0..1): voz soplada
    void start(Syllable s);                 // empieza una sílaba (botón apretado)
    void release();                         // botón soltado
    bool sounding() const { return state == CONSONANT || state == VOWEL; }
    bool idle() const { return state == OFF; } // ya terminó de apagarse: no hace falta calcularla

    // Llamar una vez por bloque, antes de FormantSynth::renderBlock().
    void update(FormantSynth &synth);

    // Formantes de la vocal actual (para mostrar o depurar).
    float vowelF1() const { return vF1; }
    float vowelF2() const { return vF2; }

private:
    enum State
    {
        OFF,
        CONSONANT,
        VOWEL,
        FADING
    };
    State state = OFF;
    bool released = false;
    bool snap = false; // saltar directo a los formantes nuevos (venía de silencio)

    Syllable current = SYL_VOWEL;
    uint8_t segIdx = 0;
    float segElapsedMs = 0;
    float vowelElapsedMs = 0;
    float fadeElapsedMs = 0;

    float pitch = 120.0f;
    float breath = 0.0f;
    float vF1 = 700, vF2 = 1300, vF3 = 2500;
};
