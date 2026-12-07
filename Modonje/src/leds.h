#pragma once
#include <stdint.h>

void initLeds();
// buttons: máscara de controls.h.
// knobMode: modo del botón C (0..3), se muestra en los LED junto a los botones.
// playMode: 0 = secuenciador, 1 = melódico, 2 = azar.
//   secuenciador y azar: LED X marcan el compás, recorriendo 1-2-3-4-1-2...
//                 compás de cuartos (n/4): un destello largo por negra
//                 compás de octavos impares (n/8): un destello corto por
//                 corchea, dos por LED (el último LED, uno solo)
//   melódico:     LED X todos encendidos
// star: estado de la estrella (vocal al azar encendida, onda parpadeando; lo decide main).
void updateLeds(uint8_t buttons, uint8_t knobMode, uint8_t playMode, bool star,
                uint8_t seqStep, uint8_t seqLen);
