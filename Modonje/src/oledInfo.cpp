#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include "hardwarePins.h"
#include "oledInfo.h"
#include "splash.h"

// ==========================================
// CONFIGURACIÓN OLED
// ==========================================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define SCREEN_ADDRESS 0x3C

// 400 kHz durante y después de cada envío (por defecto la librería vuelve a
// 100 kHz al terminar, y el cuadro tardaría 4 veces más).
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET, 400000UL, 400000UL);

// ==========================================
// DISPOSICIÓN (igual que el aparato)
//
//  ┌──────────────┬──────┬──────┐
//  │▓ SECUENCIA ▓ │  C   │ P0   │   el cuadrado de la derecha es el de
//  │ D dorica     │ modo │      │   las perillas: C arriba a la izquierda,
//  │ 100    7/8   │ ■□□□ │      │   P0 arriba a la derecha, P2 abajo a la
//  │ [▮-------]   ├──────┼──────┤   izquierda y P1 abajo a la derecha
//  │ A notas      │ P2   │ P1   │
//  │ B azar  SI   │      │      │   A y B a la izquierda, sobre los botones
//  ├──────┬───────┼──────┼──────┤
//  │ D3   │  F3   │  A3  │  C4  │   botones 1 a 4
//  └──────┴───────┴──────┴──────┘
// ==========================================
namespace
{
constexpr int LEFT_W = 62;  // ancho del panel izquierdo
constexpr int GRID_X = 64;  // comienzo del cuadrado de perillas
constexpr int CELL_W = 32;
constexpr int CELL_H = 27;
constexpr int BOTTOM_Y = 55; // línea sobre las notas
constexpr int CHAR_W = 6;

void printCentered(const char *t, int x, int y, int w)
{
    int len = (int)strlen(t) * CHAR_W - 1;
    display.setCursor(x + (w - len) / 2, y);
    display.print(t);
}

// Una perilla: nombre, valor y barra. Si todavía no tomó el control (después
// de cambiar de modo con C), la barra se dibuja hueca con una marca en el valor.
void drawKnob(int x, int y, const char *label, const char *text, float v, bool following)
{
    printCentered(label, x, y + 2, CELL_W);
    printCentered(text, x, y + 11, CELL_W);
    int bx = x + 3, by = y + 20, bw = CELL_W - 6, bh = 4;
    display.drawRect(bx, by, bw, bh, SSD1306_WHITE);
    int fill = (int)(v * (bw - 2) + 0.5f);
    if (following)
        display.fillRect(bx + 1, by + 1, fill, bh - 2, SSD1306_WHITE);
    else
        display.drawFastVLine(bx + 1 + fill, by - 1, bh + 2, SSD1306_WHITE);
}

void drawModeCell(int x, int y, const UiState &ui)
{
    printCentered("C", x, y + 2, CELL_W);
    printCentered(ui.knobModeName, x, y + 11, CELL_W);
    // Cuatro cuadraditos: el modo actual, relleno.
    for (int i = 0; i < 4; i++)
    {
        int sx = x + 5 + i * 6;
        if (i == ui.knobMode)
            display.fillRect(sx, y + 20, 4, 4, SSD1306_WHITE);
        else
            display.drawRect(sx, y + 20, 4, 4, SSD1306_WHITE);
    }
}

void drawLeftPanel(const UiState &ui)
{
    // Título invertido: modo de ejecución.
    display.fillRect(0, 0, LEFT_W, 9, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
    static const char *TITLES[3] = {"SECUENCIA", "MELODIA", "AZAR"};
    printCentered(TITLES[ui.playMode < 3 ? ui.playMode : 0], 0, 1, LEFT_W);
    display.setTextColor(SSD1306_WHITE);

    display.setCursor(0, 12);
    display.print(ui.scaleText);

    if (ui.playMode != 1) // secuenciador y azar: tempo, compás y avance
    {
        // Tempo y compás.
        display.setCursor(0, 22);
        display.print(ui.bpm);
        display.setCursor(LEFT_W - (int)strlen(ui.meterText) * CHAR_W, 22);
        display.print(ui.meterText);

        // Avance del compás: una marca por tiempo y el paso actual relleno.
        int bx = 0, by = 31, bw = LEFT_W, bh = 5;
        display.drawRect(bx, by, bw, bh, SSD1306_WHITE);
        int len = ui.seqLen > 0 ? ui.seqLen : 16;
        for (int s = 4; s < len; s += 4) // tiempos (negras)
            display.drawPixel(bx + 1 + s * (bw - 2) / len, by + bh, SSD1306_WHITE);
        int x0 = bx + 1 + ui.seqStep * (bw - 2) / len;
        int x1 = bx + 1 + (ui.seqStep + 1) * (bw - 2) / len;
        display.fillRect(x0, by + 1, x1 - x0 > 1 ? x1 - x0 : 1, bh - 2, SSD1306_WHITE);
    }
    else
    {
        display.setCursor(0, 22);
        display.print("en vivo");
    }

    // Botones A y B (están a la izquierda, sobre los botones de nota).
    display.setCursor(0, 38);
    display.print("A notas");
    // B: estado de la vocal.
    static const char *VOWEL_NAMES[3] = {"B voc man", "B voc azar", "B voc onda"};
    display.setCursor(0, 47);
    display.print(VOWEL_NAMES[ui.vowelMode < 3 ? ui.vowelMode : 0]);
}

void drawNotes(const UiState &ui)
{
    display.drawFastHLine(0, BOTTOM_Y, SCREEN_WIDTH, SSD1306_WHITE);
    for (int i = 0; i < 4; i++)
    {
        int x = i * 32;
        bool on = ui.activeMask & (1 << i);
        if (on)
        {
            display.fillRect(x + 1, BOTTOM_Y + 1, 30, SCREEN_HEIGHT - BOTTOM_Y - 1, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK);
        }
        printCentered(ui.noteText[i], x, BOTTOM_Y + 1, 32);
        display.setTextColor(SSD1306_WHITE);
    }
}
} // namespace

// ==========================================
// FUNCIONES DEL OLED
// ==========================================

bool initOLED()
{
    Wire.setSDA(OLED_SDA);
    Wire.setSCL(OLED_SCL);
    Wire.begin();

    if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS))
    {
        // Si falla, el programa sigue pero sin pantalla
        return false;
    }

    display.setRotation(2);
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextWrap(false);
    display.setTextColor(SSD1306_WHITE);
    display.display();
    return true;
}

void showSplash(bool mouthOpen)
{
    display.clearDisplay();
    display.drawBitmap(0, 0, mouthOpen ? SPLASH_OPEN : SPLASH_CLOSED, SPLASH_W, SPLASH_H, SSD1306_WHITE);
    display.display();
}

void updateOLED(const UiState &ui)
{
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);

    drawLeftPanel(ui);

    // Cuadrado de perillas (como en el aparato).
    display.drawFastVLine(GRID_X - 1, 0, BOTTOM_Y, SSD1306_WHITE);
    display.drawFastVLine(GRID_X + CELL_W - 1, 0, BOTTOM_Y, SSD1306_WHITE);
    display.drawFastHLine(GRID_X, CELL_H, SCREEN_WIDTH - GRID_X, SSD1306_WHITE);
    drawModeCell(GRID_X, 0, ui);                                                                      // C
    drawKnob(GRID_X + CELL_W, 0, ui.knobLabel[0], ui.knobText[0], ui.knob[0], ui.knobFollowing[0]);           // P0
    drawKnob(GRID_X + CELL_W, CELL_H + 1, ui.knobLabel[1], ui.knobText[1], ui.knob[1], ui.knobFollowing[1]);  // P1
    drawKnob(GRID_X, CELL_H + 1, ui.knobLabel[2], ui.knobText[2], ui.knob[2], ui.knobFollowing[2]);           // P2

    drawNotes(ui);
    display.display();
}
