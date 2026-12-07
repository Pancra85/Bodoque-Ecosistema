#pragma once

#include <Arduino.h>

// Todo lo que muestra la pantalla, ya convertido a texto. Lo arma main.cpp
// (buildUiState) y lo dibuja updateOLED, los dos en el core 1.
struct UiState
{
    uint8_t playMode;          // 0 = secuenciador, 1 = melódico, 2 = azar
    uint8_t knobMode;          // 0..3 (botón C)
    const char *knobModeName;  // "VOZ", "VIBR", ...
    float knob[3];             // valor 0..1 de cada perilla en el modo actual
    bool knobFollowing[3];     // false = la perilla todavía no tomó el control
    const char *knobLabel[3];  // máx. 5 letras
    char knobText[3][8];       // valor ya formateado, máx. 5 letras
    char scaleText[12];        // "D# dorica"
    char noteText[4][5];       // nota de cada botón 1..4, "C#4"
    uint8_t activeMask;        // botones 1..4 que suenan o están apretados
    uint8_t vowelMode;         // botón B: 0 = manual, 1 = azar, 2 = onda
    uint16_t bpm;
    char meterText[6];         // "7/8"
    uint8_t seqStep, seqLen;
};

bool initOLED();                    // false si la pantalla no responde
void showSplash(bool mouthOpen);    // imagen de bienvenida (splash.h): boca abierta o cerrada
void updateOLED(const UiState &ui); // dibuja y envía un cuadro (~25 ms)
