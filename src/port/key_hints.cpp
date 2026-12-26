// SlyCooperDefinitive — os desenhos das teclas e do mouse nas dicas (src/port/include/port_key_hints.h).
//
// No estilo dos L1 e R1 do jogo: caixa escura com brilho em cima e letra azul-clara. São só retângulos e letras da fonte de
// texto, nítidos em qualquer resolução. Tudo na thread do jogo.
#include "port_key_hints.h"
#include "port_input.h"
#include "port_mouse.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

struct Color { int r, g, b; };
constexpr Color kEdge{10, 10, 12}, kLight{150, 152, 156}, kTop{104, 106, 110}, kBottom{22, 22, 26}, kInk{165, 208, 245}, kInkLow{112, 168, 220};
constexpr float kRow = 0.025f;
// Na célula de 41 linhas da fonte de texto, as maiúsculas vão da 7 à 34.
constexpr float kCapsMiddle = 20.5f, kCapsRows = 27;

std::vector<PortKeyRect> g_rects;
std::vector<PortKeyLetter> g_letters;
PortKeyDrawing g_drawing;

Color Mix(Color a, Color b, float t) { return {int(a.r + (b.r - a.r) * t), int(a.g + (b.g - a.g) * t), int(a.b + (b.b - a.b) * t)}; }

void Rect(float x0, float y0, float x1, float y1, Color c)
{
    if (x1 > x0 && y1 > y0) g_rects.push_back({x0, y0, x1, y1, uint8_t(c.r), uint8_t(c.g), uint8_t(c.b)});
}

// Uma forma em faixas: span(y, &x0, &x1) dá os lados na altura y.
template <class Span> void Fill(float y0, float y1, Color top, Color bottom, Span span)
{
    const int rows = std::max(1, int(std::ceil((y1 - y0) / kRow)));
    for (int i = 0; i < rows; i++) {
        const float a = y0 + (y1 - y0) * i / rows, b = y0 + (y1 - y0) * (i + 1) / rows;
        float x0, x1;
        span((a + b) / 2, &x0, &x1);
        Rect(x0, a, x1, b, Mix(top, bottom, (i + 0.5f) / rows));
    }
}

void RoundRect(float x0, float y0, float x1, float y1, float r, Color top, Color bottom)
{
    Fill(y0, y1, top, bottom, [=](float y, float* a, float* b) {
        const float in = std::max({y0 + r - y, y - (y1 - r), 0.0f});
        const float side = r - std::sqrt(std::max(0.0f, r * r - in * in));
        *a = x0 + side;
        *b = x1 - side;
    });
}

enum Arrow { ARROW_UP = 1, ARROW_DOWN, ARROW_LEFT, ARROW_RIGHT, ARROW_BACKSPACE };
void Triangle(int arrow, float cx, float cy, float s, Color c)  // s: metade do tamanho
{
    Fill(cy - s, cy + s, c, c, [=](float y, float* a, float* b) {
        const float t = (y - (cy - s)) / (2 * s);  // 0 em cima, 1 embaixo
        if (arrow == ARROW_UP || arrow == ARROW_DOWN) {
            const float w = s * (arrow == ARROW_UP ? t : 1 - t);
            *a = cx - w;
            *b = cx + w;
        } else {
            const float w = 2 * s * (1 - std::fabs(2 * t - 1));
            *a = arrow == ARROW_RIGHT ? cx - s : cx + s - w;
            *b = arrow == ARROW_RIGHT ? cx - s + w : cx + s;
        }
    });
}

bool IsArrow(const std::string& s) { return s.size() == 1 && s[0] >= ARROW_UP && s[0] <= ARROW_RIGHT; }
bool IsBackspace(const std::string& s) { return s.size() == 1 && s[0] == ARROW_BACKSPACE; }

// Uma tecla com o canto em (x, y) e altura h; devolve a largura.
float Cap(const std::string& name, float x, float y, float h, float (*advance)(int))
{
    const float scale = h * 0.60f / kCapsRows, pad = h * 0.20f;
    float text = 0;
    const bool backspace = IsBackspace(name);
    if (!IsArrow(name) && !backspace) for (char c : name) text += advance(uint8_t(c)) * scale;
    const float w = backspace ? h * 1.7f : std::max(h, text + 2 * pad), edge = h * 0.055f, r = h * 0.20f;
    RoundRect(x, y, x + w, y + h, r, kEdge, kEdge);
    RoundRect(x + edge, y + edge, x + w - edge, y + h - edge, r - edge, kLight, kBottom);
    RoundRect(x + edge * 2, y + edge * 2, x + w - edge * 2, y + h - edge * 2, r - edge * 2, kTop, kEdge);
    if (IsArrow(name)) {
        Triangle(name[0], x + w / 2, y + h / 2, h * 0.21f, kInk);
        return w;
    }
    if (backspace) {  // tecla larga e seta com haste, como no teclado: a seta esquerda é só o triângulo
        const float cx = x + w / 2, cy = y + h / 2;
        Triangle(ARROW_LEFT, cx - h * 0.26f, cy, h * 0.21f, kInk);
        Rect(cx - h * 0.06f, cy - h * 0.065f, cx + h * 0.47f, cy + h * 0.065f, kInk);
        return w;
    }
    float at = x + (w - text) / 2 + scale / 2;  // o avanço inclui um ponto vazio depois da letra
    for (char c : name) {
        g_letters.push_back({at, y + h / 2 - kCapsMiddle * scale, scale, uint8_t(c)});
        at += advance(uint8_t(c)) * scale;
    }
    return w;
}

float SingleCap(int key, float x, float (*advance)(int)) { return Cap(PortInputKeyCap(key), x, 0.09f, 0.82f, advance); }

// As quatro direções: as setas no lugar que têm no teclado; letras numa tecla larga (WASD), maiores e mais fáceis de ler.
float Directions(const int* key, float (*advance)(int))  // esquerda, direita, cima, baixo
{
    std::string n[4];
    bool arrows = true, letters = true;
    for (int i = 0; i < 4; i++) {
        n[i] = PortInputKeyCap(key[i]);
        arrows = arrows && IsArrow(n[i]);
        letters = letters && n[i].size() == 1 && !IsArrow(n[i]) && !IsBackspace(n[i]);
    }
    if (letters) return Cap(n[2] + n[0] + n[3] + n[1], 0, 0.09f, 0.82f, advance);
    if (!arrows) {  // misturadas: uma tecla cada
        float x = 0;
        for (int i : {2, 0, 3, 1}) x += Cap(n[i], x, 0.15f, 0.70f, advance) + 0.05f;
        return x - 0.05f;
    }
    constexpr float h = 0.50f, step = 0.52f, top = -0.02f;
    Cap(n[2], step, top, h, advance);
    int at = 0;
    for (int i : {0, 3, 1}) Cap(n[i], step * at++, top + step, h, advance);
    return step * 2 + h;
}

enum MousePart { MOUSE_NONE = -1, MOUSE_LEFT, MOUSE_RIGHT, MOUSE_MIDDLE, MOUSE_WHEEL_UP, MOUSE_WHEEL_DOWN, MOUSE_WHEEL };

// O mouse visto de cima, com o botão aceso; centro em (cx, cy) e altura h.
void MouseBody(int lit, float cx, float cy, float h)
{
    const float half = h * 0.35f, edge = h * 0.045f, line = h * 0.022f, top = cy - h / 2, split = top + h * 0.44f;
    auto body = [=](float inset) {
        return [=](float y, float* a, float* b) {
            const float t = (y - cy) / (h / 2 - inset), p = t < 0 ? 2.6f : 2.2f;
            const float w = (half - inset) * std::pow(std::max(0.0f, 1 - std::pow(std::fabs(t), p)), 1 / p);
            *a = cx - w;
            *b = cx + w;
        };
    };
    Fill(top, top + h, kEdge, kEdge, body(0));
    Fill(split + line, top + h - edge, kTop, kBottom, body(edge));
    for (int side = 0; side < 2; side++) {
        const bool on = lit == side;
        Fill(top + edge, split - line, on ? kInk : kLight, on ? kInkLow : kTop, [=](float y, float* a, float* b) {
            body(edge)(y, a, b);
            if (side == 0) *b = cx - line; else *a = cx + line;
        });
    }
    const bool wheel = lit >= MOUSE_MIDDLE;
    const float ww = h * (wheel ? 0.085f : 0.06f), wy = top + h * 0.24f, wh = h * (wheel ? 0.15f : 0.11f);
    RoundRect(cx - ww - line * 1.5f, wy - wh - line * 1.5f, cx + ww + line * 1.5f, wy + wh + line * 1.5f, ww + line * 1.5f, kEdge, kEdge);
    RoundRect(cx - ww, wy - wh, cx + ww, wy + wh, ww, wheel ? kInk : kTop, wheel ? kInkLow : kBottom);
}

void OutlinedTriangle(int arrow, float cx, float cy, float s)
{
    Triangle(arrow, cx, cy, s * 1.55f, kEdge);
    Triangle(arrow, cx, cy, s, kInk);
}

float MouseButton(int part, float x)
{
    if (part < MOUSE_WHEEL_UP) {
        MouseBody(part, x + 0.36f, 0.5f, 0.98f);
        return 0.72f;
    }
    MouseBody(part, x + 0.36f, 0.5f, 0.98f);
    if (part != MOUSE_WHEEL_DOWN) OutlinedTriangle(ARROW_UP, x + 0.86f, part == MOUSE_WHEEL ? 0.30f : 0.5f, 0.11f);
    if (part != MOUSE_WHEEL_UP) OutlinedTriangle(ARROW_DOWN, x + 0.86f, part == MOUSE_WHEEL ? 0.70f : 0.5f, 0.11f);
    return 1.04f;
}

float MouseMove(float x)
{
    const float cx = x + 0.55f;
    MouseBody(MOUSE_NONE, cx, 0.5f, 0.62f);
    OutlinedTriangle(ARROW_UP, cx, 0.06f, 0.075f);
    OutlinedTriangle(ARROW_DOWN, cx, 0.94f, 0.075f);
    OutlinedTriangle(ARROW_LEFT, cx - 0.40f, 0.5f, 0.09f);
    OutlinedTriangle(ARROW_RIGHT, cx + 0.40f, 0.5f, 0.09f);
    return 1.10f;
}

// O botão do DualShock 2 (bit de PadButton) de cada letra da fonte de ícones.
int ButtonOf(int key)
{
    switch (key) {
    case 'l': return 0;
    case 'r': return 1;
    case 'L': return 2;
    case 'R': return 3;
    case 'T': return 4;
    case 'O': return 5;
    case 'X': return 6;
    case 'S': return 7;
    case 'e': return 8;
    case 'h': return 10;
    case 's': return 11;
    case '^': return 12;
    case '>': return 13;
    case 'v': return 14;
    case '<': return 15;
    default: return -1;
    }
}

float Draw(int key, float (*advance)(int))
{
    const PortInputHints hints = PortInputHintState();
    const PortInputBindings& b = *hints.bindings;
    if (!hints.keys) {  // no controle, só o que a fonte do jogo não tem
        if (key == 's') return Cap("START", 0, 0.14f, 0.72f, advance);
        if (key == 'e') return Cap("SELECT", 0, 0.14f, 0.72f, advance);
        return 0;
    }
    switch (key) {
    case '(': return Directions(b.key + 16, advance);
    case ')': return b.mouse ? MouseMove(0) : Directions(b.key + 20, advance);
    case '+': {
        const int pad[4] = {b.key[15], b.key[13], b.key[12], b.key[14]};
        return Directions(pad, advance);
    }
    case 'm': return b.mouse ? MouseMove(0) : Directions(b.key + 16, advance);
    case 'w': return b.mouse ? MouseButton(MOUSE_WHEEL, 0) : Directions(b.key + 20, advance);
    case 'M': {
        if (!b.mouse) return Directions(b.key + 20, advance);
        const float w = MouseButton(MOUSE_LEFT, 0);
        for (const auto& [grow, color] : {std::pair{0.035f, kEdge}, std::pair{0.0f, kInk}}) {
            Rect(w + 0.05f - grow, 0.46f - grow, w + 0.25f + grow, 0.54f + grow, color);
            Rect(w + 0.11f - grow, 0.40f - grow, w + 0.19f + grow, 0.60f + grow, color);
        }
        return w + 0.30f + MouseMove(w + 0.30f);
    }
    }
    const int button = ButtonOf(key);
    if (button < 0) return 0;
    // Jogando, o botão do mouse que faz o mesmo, se houver (os laterais não: nem todo mouse tem). Nos menus o mouse aponta
    // e clica, e a dica fala da tecla.
    if (b.mouse && !hints.menu)
        for (int i = MOUSE_LEFT; i <= MOUSE_WHEEL_DOWN; i++)
            if (b.mouseButton[i] == button) return MouseButton(i, 0);
    return SingleCap(b.key[button], 0, advance);
}

}  // namespace

const PortKeyDrawing* PortKeyGlyph(int key, float (*advance)(int))
{
    if (key <= 0 || key > 0x7F) return nullptr;
    g_rects.clear();
    g_letters.clear();
    const float width = Draw(key, advance);
    if (width <= 0) return nullptr;
    g_drawing = {width + 0.04f, int(g_rects.size()), int(g_letters.size()), g_rects.data(), g_letters.data()};
    return &g_drawing;
}

int PortKeyPlainGlyph(int key)
{
    key &= 0x7F;
    return key == 'm' ? '(' : key == 'w' || key == 'M' || key == 'h' ? ')' : key;
}

int PortKeyBinocucomGlyph(int key)
{
    const PortInputHints hints = PortInputHintState();
    return !hints.keys || !hints.bindings->mouse ? key : key == '(' ? 'm' : 'w';
}
