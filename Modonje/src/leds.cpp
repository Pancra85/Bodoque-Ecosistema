#include <Arduino.h>

#include "hardwarePins.h"
#include "controls.h"
#include "leds.h"

void initLeds()
{
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
    {
        pinMode(LED_BUTTON_PIN[i], OUTPUT);
        digitalWrite(LED_BUTTON_PIN[i], LOW);
    }
    for (int i = 0; i < NUM_X_LEDS; i++)
    {
        pinMode(LED_X_PIN[i], OUTPUT);
        digitalWrite(LED_X_PIN[i], LOW);
    }
    pinMode(LED_ESTRELLA_PIN, OUTPUT);
    digitalWrite(LED_ESTRELLA_PIN, LOW);
}

void updateLeds(uint8_t buttons, uint8_t knobMode, uint8_t playMode, bool star,
                uint8_t seqStep, uint8_t seqLen)
{
    // LED X: según el modo de ejecución.
    int seqLed;   // qué LED toca en este paso
    bool seqFlash; // si en este paso está encendido
    if (seqLen % 4 == 0)
    {
        // Compás de cuartos: un LED por negra, encendido 3 de sus 4 pasos.
        seqLed = (seqStep / 4) % NUM_X_LEDS;
        seqFlash = (seqStep % 4) < 3;
    }
    else
    {
        // Compás de octavos: dos corcheas por LED, un destello por corchea.
        seqLed = (seqStep / 4) % NUM_X_LEDS;
        seqFlash = (seqStep % 2) == 0;
    }

    for (int i = 0; i < NUM_X_LEDS; i++)
    {
        bool on;
        if (playMode != 1) // secuenciador o azar: marcan el compás
            on = (i == seqLed) && seqFlash;
        else // melódico: apagados
            on = false;
        digitalWrite(LED_X_PIN[i], on);
    }

    // Modo de perillas (botón C): encendido el LED junto al botón del modo actual.
    for (int i = 0; i < NUM_NOTE_BUTTONS; i++)
        digitalWrite(LED_BUTTON_PIN[i], i == knobMode);

    // Estrella: estado de la vocal (botón B).
    digitalWrite(LED_ESTRELLA_PIN, star);
}
