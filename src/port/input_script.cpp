// SlyCooperDefinitive — roteiro de entradas do controle (src/port/include/port_input_script.h).
#include "port_input_script.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace {

// Bits dos botões no estado do controle (bit ligado = apertado) na ordem do enum PadButton do jogo
// (pad_record.h): o primeiro byte de botões do relatório na parte alta. E o índice da pressão de cada
// um nos 12 bytes do relatório (PadPressure; -1: sem pressão).
struct Button {
    const char* name;
    uint16_t bit;
    int pressure;
};

constexpr Button kButtons[] = {
    {"L2", 0x0001, 10},      {"R2", 0x0002, 11},     {"L1", 0x0004, 8},      {"R1", 0x0008, 9},
    {"TRIANGLE", 0x0010, 4}, {"CIRCLE", 0x0020, 5},  {"CROSS", 0x0040, 6},   {"SQUARE", 0x0080, 7},
    {"SELECT", 0x0100, -1},  {"L3", 0x0200, -1},     {"R3", 0x0400, -1},     {"START", 0x0800, -1},
    {"UP", 0x1000, 2},       {"RIGHT", 0x2000, 0},   {"DOWN", 0x4000, 3},    {"LEFT", 0x8000, 1},
};

struct Span {
    int start = 0, frames = 0;
    uint16_t buttons = 0;
    int axes[4] = {-1, -1, -1, -1};  // rx, ry, lx, ly (a ordem de PortPadState::axes); -1 = não muda
    int mouseX = 0, mouseY = 0, wheel = 0;
    uint8_t mouseButtons = 0;
    bool walk = false;
};

std::vector<Span> g_spans;

bool ParseInt(const std::string& s, int* out)
{
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 0);
    if (s.empty() || *end) return false;
    *out = int(v);
    return true;
}

}  // namespace

bool PortInputScriptParse(const std::string& text, std::string* error)
{
    std::vector<Span> spans;
    std::istringstream in(text);
    std::string line;
    int number = 0;
    auto fail = [&](const std::string& why) {
        if (error) *error = "linha " + std::to_string(number) + ": " + why;
        return false;
    };
    while (std::getline(in, line)) {
        number++;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        std::istringstream words(line);
        std::string word;
        std::vector<std::string> tokens;
        while (words >> word) tokens.push_back(word);
        if (tokens.empty()) continue;
        if (tokens.size() < 2) return fail("faltam <quadro> e <duração>");
        Span s;
        if (!ParseInt(tokens[0], &s.start) || s.start < 0) return fail("quadro inválido: " + tokens[0]);
        if (!ParseInt(tokens[1], &s.frames) || s.frames <= 0) return fail("duração inválida: " + tokens[1]);
        for (size_t i = 2; i < tokens.size(); i++) {
            const std::string& t = tokens[i];
            const size_t eq = t.find('=');
            if (eq != std::string::npos) {
                const std::string axis = t.substr(0, eq);
                int value;
                if (axis == "mx" || axis == "my" || axis == "mw") {
                    if (!ParseInt(t.substr(eq + 1), &value)) return fail("número inválido: " + t);
                    (axis == "mx" ? s.mouseX : axis == "my" ? s.mouseY : s.wheel) = value;
                    continue;
                }
                if (!ParseInt(t.substr(eq + 1), &value) || value < 0 || value > 255)
                    return fail("valor de eixo fora de 0..255: " + t);
                const int index = axis == "rx" ? 0 : axis == "ry" ? 1 : axis == "lx" ? 2 : axis == "ly" ? 3 : -1;
                if (index < 0) return fail("eixo desconhecido: " + axis);
                s.axes[index] = value;
                continue;
            }
            if (t.size() == 2 && t[0] == 'M' && t[1] >= '1' && t[1] <= '5') {
                s.mouseButtons |= uint8_t(1u << (t[1] - '1'));
                continue;
            }
            if (t == "WALK") {
                s.walk = true;
                continue;
            }
            bool found = false;
            for (const Button& b : kButtons) {
                if (t == b.name) {
                    s.buttons |= b.bit;
                    found = true;
                }
            }
            if (!found) return fail("botão desconhecido: " + t);
        }
        spans.push_back(s);
    }
    g_spans = spans;
    return true;
}

bool PortInputScriptLoad(const char* path, std::string* error)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = std::string("não abriu ") + path;
        return false;
    }
    std::ostringstream all;
    all << f.rdbuf();
    return PortInputScriptParse(all.str(), error);
}

PortPadState PortInputScriptStateAt(int frame)
{
    PortPadState st{};
    std::memset(st.axes, 0x80, sizeof st.axes);
    for (const Span& s : g_spans) {
        if (frame < s.start || frame >= s.start + s.frames) continue;
        st.buttons |= s.buttons;
        for (int a = 0; a < 4; a++)
            if (s.axes[a] >= 0) st.axes[a] = uint8_t(s.axes[a]);
    }
    for (const Button& b : kButtons)
        if (b.pressure >= 0 && (st.buttons & b.bit)) st.pressure[b.pressure] = 0xFF;
    return st;
}

PortHostPad PortInputScriptMouseAt(int frame)
{
    PortHostPad p;
    for (const Span& s : g_spans) {
        if (frame < s.start || frame >= s.start + s.frames) continue;
        p.mouseX += float(s.mouseX);
        p.mouseY += float(s.mouseY);
        if (frame == s.start) p.wheel += float(s.wheel);
        p.mouseButtons |= s.mouseButtons;
    }
    return p;
}

bool PortInputScriptWalkAt(int frame)
{
    for (const Span& s : g_spans)
        if (s.walk && frame >= s.start && frame < s.start + s.frames) return true;
    return false;
}

int PortInputScriptEnd()
{
    int end = 0;
    for (const Span& s : g_spans) end = s.start + s.frames > end ? s.start + s.frames : end;
    return end;
}
