#pragma once
#include <stdint.h>
#include "formant.h"
#include "speech.h"

// Cantidad de voces que pueden sonar a la vez (acordes). Cada voz es un
// sintetizador de formantes completo con su propia sílaba. Las voces que
// están en silencio no se calculan, así que la carga depende de cuántas suenan.
constexpr int MAX_VOICES = 3; // con 4 el RP2040 no llega a tiempo y el audio se corta

extern FormantSynth formant[MAX_VOICES];
extern Speech speech[MAX_VOICES];

// Estadísticas del audio (las lee el core 1 para mostrar).
extern volatile uint32_t audioBlockCount; // bloques generados desde el arranque
extern volatile uint32_t audioLoadPct;    // % del tiempo disponible que usa el cálculo (promedio)
extern volatile uint32_t audioLoadMaxPct; // peor caso desde la última lectura
extern volatile uint8_t activeVoices;     // voces que se calcularon en el último bloque

void audioInit();
void updateAudioOutput(); // genera y envía un bloque; se bloquea hasta que el I2S tiene lugar
void runSelfTest();       // pitido + vocales + sílabas, para verificar el aparato

float midiNoteToFreq(float note);
float freqFromSemitones(float rootFreq, float semitones);
