#include <Arduino.h>

#include "hardwarePins.h"
#include "controls.h"

// Estas variables las escribe el core 0 (una vez por bloque de audio) y las
// lee también el core 1 (LEDs y pantalla). Son de 32 bits o menos, así que
// cada lectura/escritura es atómica.
namespace
{
constexpr float POT_SMOOTHING_ALPHA = 0.08f;
constexpr uint8_t DEBOUNCE_READS = 5; // lecturas iguales seguidas para aceptar un cambio

volatile float potValue[TOTAL_POTS] = {};
volatile uint8_t buttonMask = 0;

uint8_t rawCount[NUM_BUTTONS] = {};
bool potsStarted = false;

short buttonPin(int i)
{
    if (i < NUM_NOTE_BUTTONS)
        return BUTTON_PIN[i];
    if (i == BTN_A)
        return BUTTON_A_PIN;
    if (i == BTN_B)
        return BUTTON_B_PIN;
    return BUTTON_C_PIN;
}
} // namespace

void initControls()
{
    analogReadResolution(12);
    for (int i = 0; i < TOTAL_POTS; i++)
        pinMode(POT_PIN[i], INPUT);
    for (int i = 0; i < NUM_BUTTONS; i++)
        pinMode(buttonPin(i), INPUT_PULLUP);
}

void updateControls()
{
    for (int i = 0; i < TOTAL_POTS; i++)
    {
        float v = analogRead(POT_PIN[i]) / 4095.0f;
        float prev = potsStarted ? potValue[i] : v;
        potValue[i] = prev + (v - prev) * POT_SMOOTHING_ALPHA;
    }
    potsStarted = true;

    // Antirrebote: un botón cambia de estado solo si se lee distinto
    // DEBOUNCE_READS veces seguidas.
    uint8_t mask = buttonMask;
    for (int i = 0; i < NUM_BUTTONS; i++)
    {
        bool pressed = digitalRead(buttonPin(i)) == LOW; // INPUT_PULLUP: apretado = LOW
        bool current = mask & (1 << i);
        if (pressed != current)
        {
            if (++rawCount[i] >= DEBOUNCE_READS)
            {
                mask ^= (1 << i);
                rawCount[i] = 0;
            }
        }
        else
        {
            rawCount[i] = 0;
        }
    }
    buttonMask = mask;
}

// Zona muerta en los extremos: los potenciómetros no llegan del todo a 0 ni
// a 1 (ruido del conversor, tope mecánico). Así el mínimo y el máximo de cada
// perilla se alcanzan siempre (por ejemplo, tempo 60 y no 61).
constexpr float POT_END_ZONE = 0.015f;

float getPot(int i)
{
    float v = (potValue[i] - POT_END_ZONE) / (1.0f - 2.0f * POT_END_ZONE);
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
uint8_t getButtons() { return buttonMask; }
