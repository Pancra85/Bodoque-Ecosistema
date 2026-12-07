#pragma once
#include <stdint.h>

// Orden de los bits en la máscara de botones.
enum ButtonId : uint8_t
{
    BTN_NOTE0,
    BTN_NOTE1,
    BTN_NOTE2,
    BTN_NOTE3,
    BTN_A,
    BTN_B,
    BTN_C,
    NUM_BUTTONS
};

void initControls();
void updateControls(); // llamarla seguido (cada ~1,5 ms) desde el core 0

float getPot(int i);   // 0..1, suavizado
uint8_t getButtons();  // bit en 1 = botón apretado (ya sin rebote)
