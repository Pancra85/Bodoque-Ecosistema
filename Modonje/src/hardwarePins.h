#pragma once
#include <Arduino.h>

#define TOTAL_POTS 3
#define NUM_X_LEDS 4
#define NUM_NOTE_BUTTONS 4

// Audio: DAC PT8211 por I2S (formato LSBJ)
#define I2S_BCLK 20
#define I2S_LRCLK 21 // no se configura: la librería I2S lo pone siempre en BCLK + 1
#define I2S_DATA 22

// Pantalla OLED (I2C)
#define OLED_SDA 12
#define OLED_SCL 13

// Perillas
const short POT_PIN[TOTAL_POTS] = {A0, A1, A3};

// Botones de notas
const short BUTTON_PIN[NUM_NOTE_BUTTONS] = {2, 4, 5, 7};

const short BUTTON_A_PIN = 0;
const short BUTTON_B_PIN = 24;
const short BUTTON_C_PIN = 25;

// LEDs
const short LED_BUTTON_PIN[NUM_NOTE_BUTTONS] = {11, 10, 9, 15}; // junto a los botones de notas
const short LED_X_PIN[NUM_X_LEDS] = {1, 3, 6, 8};
const short LED_ESTRELLA_PIN = 19;
