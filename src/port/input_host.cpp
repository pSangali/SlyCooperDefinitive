// SlyCooperDefinitive — entrada do PC para o controle do jogo (src/port/include/port_input.h).
//
// Mapeamento puro (PortInputMap, testado sem hardware) e o backend XInput, carregado em tempo de
// execução (xinput1_4.dll, ou xinput9_1_0.dll no Windows antigo): sem dependência de link.
#include "port_input.h"
#include "port_input_menu.h"
#include "port_mouse.h"
#include "port_text.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>

namespace {

// Os 16 botões do DualShock 2 na ordem dos bits PadButton do jogo (pad_record.h) e o índice da
// pressão de cada um (PadPressure, -1: sem pressão).
struct Ds2Button {
    const char* name;
    int pressure;
};
constexpr Ds2Button kDs2[16] = {
    {"L2", 10}, {"R2", 11}, {"L1", 8}, {"R1", 9}, {"TRIANGLE", 4}, {"CIRCLE", 5}, {"CROSS", 6}, {"SQUARE", 7},
    {"SELECT", -1}, {"L3", -1}, {"R3", -1}, {"START", -1}, {"UP", 2}, {"RIGHT", 0}, {"DOWN", 3}, {"LEFT", 1},
};

struct HostName {
    const char* name;
    uint32_t bit;
};
constexpr HostName kHost[] = {
    {"A", HOST_A}, {"B", HOST_B}, {"X", HOST_X}, {"Y", HOST_Y}, {"LB", HOST_LB}, {"RB", HOST_RB},
    {"LT", HOST_LT}, {"RT", HOST_RT}, {"BACK", HOST_BACK}, {"START", HOST_START}, {"LS", HOST_LS},
    {"RS", HOST_RS}, {"DPAD_UP", HOST_DPAD_UP}, {"DPAD_DOWN", HOST_DPAD_DOWN}, {"DPAD_LEFT", HOST_DPAD_LEFT},
    {"DPAD_RIGHT", HOST_DPAD_RIGHT}, {"NONE", 0},
};

// Os alvos do teclado depois dos 16 botões, na ordem de PortInputBindings::key.
constexpr const char* kStickNames[8] = {"LEFT_STICK_LEFT", "LEFT_STICK_RIGHT", "LEFT_STICK_UP", "LEFT_STICK_DOWN",
                                        "RIGHT_STICK_LEFT", "RIGHT_STICK_RIGHT", "RIGHT_STICK_UP", "RIGHT_STICK_DOWN"};
constexpr const char* kMouseNames[PORT_MOUSE_SOURCES] = {"MOUSE_LEFT", "MOUSE_RIGHT", "MOUSE_MIDDLE", "MOUSE_WHEEL_UP", "MOUSE_WHEEL_DOWN", "MOUSE_SIDE_1", "MOUSE_SIDE_2"};
std::string KeyTargetName(int i) { return std::string("KEY_") + (i < 16 ? kDs2[i].name : i == PORT_KEY_WALK ? "WALK" : kStickNames[i - 16]); }

// O nome da tecla no arquivo: o do SDL (pela posição, não muda com o idioma do teclado) ou "SCANCODE n" quando
// não há nome ou ele confunde a leitura ('#' começa comentário).
std::string KeyFileName(int key)
{
    if (key <= 0) return "NONE";
    const std::string name = SDL_GetScancodeName(SDL_Scancode(key));
    if (!name.empty() && name.find('#') == std::string::npos && SDL_GetScancodeFromName(name.c_str()) == SDL_Scancode(key)) return name;
    return "SCANCODE " + std::to_string(key);
}

int KeyFromFileName(const std::string& name)  // -1: desconhecida
{
    if (name == "NONE") return 0;
    int n = 0;
    if (std::sscanf(name.c_str(), "SCANCODE %d", &n) == 1) return n > 0 && n < 512 ? n : -1;
    const int key = SDL_GetScancodeFromName(name.c_str());
    return key > 0 ? key : -1;
}

std::string Trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(" \t\r");
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(" \t\r") - a + 1);
}

// Eixo do PC (-32768..32767) para o byte do DualShock 2 (0..255, 128 centro), com zona morta.
uint8_t AxisByte(int v, int deadzone, bool invert)
{
    if (invert) v = -v - 1;
    if (v > -deadzone && v < deadzone) return 0x80;
    const int b = (v + 32768) >> 8;
    return uint8_t(b < 0 ? 0 : b > 255 ? 255 : b);
}

}  // namespace

PortInputBindings PortInputDefaultBindings()
{
    PortInputBindings b{};
    const uint32_t defaults[16] = {
        HOST_LT, HOST_RT, HOST_LB, HOST_RB, HOST_Y, HOST_B, HOST_A, HOST_X,
        HOST_BACK, HOST_LS, HOST_RS, HOST_START, HOST_DPAD_UP, HOST_DPAD_RIGHT, HOST_DPAD_DOWN, HOST_DPAD_LEFT,
    };
    std::memcpy(b.source, defaults, sizeof defaults);
    const int keys[PORT_KEY_TARGETS] = {
        SDL_SCANCODE_1, SDL_SCANCODE_3, SDL_SCANCODE_Q, SDL_SCANCODE_E, SDL_SCANCODE_P, SDL_SCANCODE_O, SDL_SCANCODE_SPACE, SDL_SCANCODE_U,
        SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_Z, SDL_SCANCODE_C, SDL_SCANCODE_RETURN, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT,
        SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_I, SDL_SCANCODE_K,
        SDL_SCANCODE_LSHIFT,
    };
    std::memcpy(b.key, keys, sizeof keys);
    const int mouse[PORT_MOUSE_SOURCES] = {7, 5, 4, 0, 1, 2, 10};  // SQUARE, CIRCLE, TRIANGLE, L2, R2, L1, R3
    std::memcpy(b.mouseButton, mouse, sizeof mouse);
    return b;
}

bool PortInputParseBindings(const std::string& text, PortInputBindings* out, std::string* error)
{
    PortInputBindings b = *out;
    bool walkGiven = false;
    std::istringstream in(text);
    std::string line;
    int number = 0;
    while (std::getline(in, line)) {
        number++;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        line = Trim(line);
        if (line.empty()) continue;
        const size_t eq = line.find('=');
        auto fail = [&](const std::string& why) {
            if (error) *error = "linha " + std::to_string(number) + ": " + why;
            return false;
        };
        if (eq == std::string::npos) return fail("falta '='");
        const std::string key = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
        if (key == "TRIGGER_THRESHOLD" || key == "DEADZONE") {
            char* end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10);
            if (value.empty() || *end) return fail("número inválido: " + value);
            if (key == "TRIGGER_THRESHOLD") {
                if (v < 0 || v > 255) return fail("TRIGGER_THRESHOLD fora de 0..255");
                b.triggerThreshold = uint8_t(v);
            } else {
                if (v < 0 || v > 32767) return fail("DEADZONE fora de 0..32767");
                b.deadzone = int(v);
            }
            continue;
        }
        if (key == "VIBRATION" || key == "INVERT_CAMERA_X" || key == "INVERT_CAMERA_Y") {
            char* end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10), most = key == "VIBRATION" ? 10 : 1;
            if (value.empty() || *end || v < 0 || v > most) return fail(key + " fora de 0.." + std::to_string(most));
            if (key == "VIBRATION") b.vibration = int(v);
            else (key == "INVERT_CAMERA_X" ? b.invertCameraX : b.invertCameraY) = v != 0;
            continue;
        }
        if (key == "MOUSE" || key == "MOUSE_INVERT_Y" || key == "MOUSE_SENSITIVITY") {
            char* end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10);
            const bool level = key == "MOUSE_SENSITIVITY";
            if (value.empty() || *end || v < (level ? 1 : 0) || v > (level ? 10 : 1)) return fail(key + " fora de " + (level ? "1..10" : "0..1"));
            if (level) b.mouseSensitivity = int(v);
            else (key == "MOUSE" ? b.mouse : b.mouseInvertY) = v != 0;
            continue;
        }
        if (key.compare(0, 6, "MOUSE_") == 0) {
            int source = -1, button = value == "NONE" ? -1 : -2;
            for (int i = 0; i < PORT_MOUSE_SOURCES; i++) if (key == kMouseNames[i]) source = i;
            for (int i = 0; i < 16; i++) if (value == kDs2[i].name) button = i;
            if (source < 0) return fail("botão do mouse desconhecido: " + key);
            if (button == -2) return fail("botão do DualShock 2 desconhecido: " + value);
            b.mouseButton[source] = button;
            continue;
        }
        if (key.compare(0, 4, "KEY_") == 0) {
            int target = -1;
            for (int i = 0; i < PORT_KEY_TARGETS; i++)
                if (key == KeyTargetName(i)) target = i;
            if (target < 0) return fail("comando do teclado desconhecido: " + key);
            const int k = KeyFromFileName(value);
            if (k < 0) return fail("tecla desconhecida: " + value);
            b.key[target] = k;
            walkGiven = walkGiven || target == PORT_KEY_WALK;
            continue;
        }
        int index = -1;
        for (int i = 0; i < 16; i++)
            if (key == kDs2[i].name) index = i;
        if (index < 0) return fail("botão do DualShock 2 desconhecido: " + key);
        bool found = false;
        for (const HostName& h : kHost) {
            if (value == h.name) {
                b.source[index] = h.bit;
                found = true;
            }
        }
        if (!found) return fail("fonte do controle do PC desconhecida: " + value);
    }
    // Arquivo de antes desta tecla: se o Shift já tem outra função, ela fica e andar devagar espera a escolha no menu.
    for (int i = 0; i < PORT_KEY_WALK && !walkGiven; i++) if (b.key[i] == b.key[PORT_KEY_WALK]) b.key[PORT_KEY_WALK] = 0;
    *out = b;
    return true;
}

std::string PortInputFormatBindings(const PortInputBindings& b)
{
    std::string s =
        "# SlyCooperDefinitive: mapa do controle do PC para o DualShock 2.\n"
        "# <botão do DualShock 2> = <fonte>. Fontes: A B X Y LB RB LT RT BACK START LS RS\n"
        "# DPAD_UP DPAD_DOWN DPAD_LEFT DPAD_RIGHT NONE. Os analógicos do PC são os do DualShock 2.\n";
    for (int i = 0; i < 16; i++) {
        const char* src = "NONE";
        for (const HostName& h : kHost)
            if (h.bit == b.source[i] && h.bit != 0) src = h.name;
        s += std::string(kDs2[i].name) + " = " + src + "\n";
    }
    s += "TRIGGER_THRESHOLD = " + std::to_string(b.triggerThreshold) + "\n";
    s += "DEADZONE = " + std::to_string(b.deadzone) + "\n";
    s += "INVERT_CAMERA_X = " + std::to_string(int(b.invertCameraX)) + "\nINVERT_CAMERA_Y = " + std::to_string(int(b.invertCameraY)) +
         "\nVIBRATION = " + std::to_string(b.vibration) + "\n";
    s += "# Teclado: KEY_<botão do DualShock 2> = <tecla>, com o nome em inglês da posição da tecla. Esc é sempre START.\n";
    for (int i = 0; i < PORT_KEY_TARGETS; i++) s += KeyTargetName(i) + " = " + KeyFileName(b.key[i]) + "\n";
    s += "# Mouse: 1 liga; sensibilidade de 1 a 10; MOUSE_<botão do mouse> = <botão do DualShock 2> ou NONE.\n";
    s += "MOUSE = " + std::to_string(int(b.mouse)) + "\nMOUSE_SENSITIVITY = " + std::to_string(b.mouseSensitivity) +
         "\nMOUSE_INVERT_Y = " + std::to_string(int(b.mouseInvertY)) + "\n";
    for (int i = 0; i < PORT_MOUSE_SOURCES; i++) s += std::string(kMouseNames[i]) + " = " + (b.mouseButton[i] < 0 ? "NONE" : kDs2[b.mouseButton[i]].name) + "\n";
    return s;
}

PortPadState PortInputMap(const PortHostPad& pad, const PortInputBindings& b)
{
    PortPadState st{};
    std::memset(st.axes, 0x80, sizeof st.axes);
    if (!pad.connected) return st;
    uint32_t held = pad.buttons & ~(HOST_LT | HOST_RT);
    if (pad.leftTrigger > b.triggerThreshold) held |= HOST_LT;
    if (pad.rightTrigger > b.triggerThreshold) held |= HOST_RT;
    for (int i = 0; i < 16; i++) {
        const uint32_t src = b.source[i];
        const bool key = PortKeyHeld(pad, b.key[i]) || (i == 11 && PortKeyHeld(pad, SDL_SCANCODE_ESCAPE));
        if (!key && !(held & src)) continue;
        st.buttons |= uint16_t(1u << i);
        if (kDs2[i].pressure < 0) continue;
        if (key) {
            st.pressure[kDs2[i].pressure] = 0xFF;
            continue;
        }
        // Pressão: o valor do gatilho quando a fonte é um gatilho, senão cheia.
        uint8_t p = 0xFF;
        if (src == HOST_LT) p = pad.leftTrigger;
        if (src == HOST_RT) p = pad.rightTrigger;
        st.pressure[kDs2[i].pressure] = p;
    }
    // Ordem de PortPadState::axes: direito X, direito Y, esquerdo X, esquerdo Y. No DualShock 2 o Y
    // cresce para baixo; no XInput, para cima.
    // O teclado tem a vez sobre o analógico quando usado.
    auto axis = [&](int16_t v, int minus, int plus) {
        const int k = (PortKeyHeld(pad, b.key[plus]) ? 32767 : 0) - (PortKeyHeld(pad, b.key[minus]) ? 32767 : 0);
        return k ? k : int(v);
    };
    const auto turned = [](int16_t v, bool invert) { return int16_t(!invert ? v : v == -32768 ? 32767 : -v); };
    st.axes[0] = AxisByte(axis(turned(pad.rightX, b.invertCameraX), 20, 21), b.deadzone, false);
    st.axes[1] = AxisByte(axis(turned(pad.rightY, b.invertCameraY), 23, 22), b.deadzone, true);
    st.axes[2] = AxisByte(axis(pad.leftX, 16, 17), b.deadzone, false);
    st.axes[3] = AxisByte(axis(pad.leftY, 19, 18), b.deadzone, true);
    return st;
}

void PortInputBindSource(PortInputBindings* b, int button, uint32_t source)
{
    const uint32_t old = b->source[button];
    for (uint32_t& s : b->source) if (s == source) s = old;
    b->source[button] = source;
}

void PortInputBindKey(PortInputBindings* b, int target, int key)
{
    const int old = b->key[target];
    for (int& k : b->key) if (k == key) k = old;
    b->key[target] = key;
}

// --- Backend XInput -------------------------------------------------------------------------------
namespace {

typedef DWORD(WINAPI* GetStateFn)(DWORD, XINPUT_STATE*);
typedef DWORD(WINAPI* SetStateFn)(DWORD, XINPUT_VIBRATION*);

GetStateFn g_getState = nullptr;
SetStateFn g_setState = nullptr;
PortInputBindings g_bindings = PortInputDefaultBindings();
std::string g_bindingsPath;  // vazio: não grava (roteiros de teste)
int g_user = -1;           // o controle em uso (0..3), -1 = nenhum
DWORD g_nextScan = 0;      // GetTickCount do próximo procurar por controles
uint8_t g_lastMotor[2] = {0xFF, 0xFF};

PortHostPad FromXInput(const XINPUT_GAMEPAD& g)
{
    PortHostPad p;
    p.connected = p.gamepad = true;
    const struct { WORD x; uint32_t h; } map[] = {
        {XINPUT_GAMEPAD_A, HOST_A}, {XINPUT_GAMEPAD_B, HOST_B}, {XINPUT_GAMEPAD_X, HOST_X},
        {XINPUT_GAMEPAD_Y, HOST_Y}, {XINPUT_GAMEPAD_LEFT_SHOULDER, HOST_LB},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, HOST_RB}, {XINPUT_GAMEPAD_BACK, HOST_BACK},
        {XINPUT_GAMEPAD_START, HOST_START}, {XINPUT_GAMEPAD_LEFT_THUMB, HOST_LS},
        {XINPUT_GAMEPAD_RIGHT_THUMB, HOST_RS}, {XINPUT_GAMEPAD_DPAD_UP, HOST_DPAD_UP},
        {XINPUT_GAMEPAD_DPAD_DOWN, HOST_DPAD_DOWN}, {XINPUT_GAMEPAD_DPAD_LEFT, HOST_DPAD_LEFT},
        {XINPUT_GAMEPAD_DPAD_RIGHT, HOST_DPAD_RIGHT},
    };
    for (const auto& m : map)
        if (g.wButtons & m.x) p.buttons |= m.h;
    p.leftTrigger = g.bLeftTrigger;
    p.rightTrigger = g.bRightTrigger;
    p.leftX = g.sThumbLX;
    p.leftY = g.sThumbLY;
    p.rightX = g.sThumbRX;
    p.rightY = g.sThumbRY;
    return p;
}

}  // namespace

// --- As páginas do menu e a espera pelo botão novo ------------------------------------------------
// Tudo na thread do jogo (o VBLANK entrega o controle, o menu lê), menos o estilo do controle.
namespace {

std::atomic<int> g_padStyle{PORT_PAD_XBOX};
bool g_submitted = false, g_hasGamepad = false;
bool g_menuChanged = false;

// Espera: soltar tudo (o X que escolheu o item), apertar o novo, soltar de novo. O jogo vê o controle em repouso
// até o fim, para o botão escolhido não mexer no menu.
enum Wait { WAIT_NONE, WAIT_RELEASE, WAIT_PRESS, WAIT_DONE };
Wait g_wait = WAIT_NONE;
int g_waitItem = 0, g_waitFrames = 0;
constexpr int kWaitLimit = 6 * 60, kDoneLimit = 2 * 60;  // VBLANKs

// Linha da página para o índice de PadButton (ou o alvo do teclado).
constexpr int kButtonRows[12] = {6, 7, 5, 4, 2, 3, 0, 1, 9, 10, 11, 8};  // X, quadrado, círculo, triângulo, L1, R1, L2, R2, L3, R3, START, SELECT
constexpr int kMoveRows[12] = {18, 19, 16, 17, 22, 23, 20, 21, 12, 14, 15, 13};

struct Words { const char *en, *pt; };  // pt em Latin-1, como a fonte
constexpr Words kButtonWords[12] = {
    {"&2X&. Jump", "&2X&. Pular"}, {"&2S&. Cane", "&2S&. Bengala"}, {"&2O&. Thief Move", "&2O&. Movimento de Ladr\xE3o"},
    {"&2T&. Gadget", "&2T&. Poder"}, {"L1 Binocucom", "L1 Binocucom"}, {"R1 Binocucom", "R1 Binocucom"},
    {"L2 Previous Gadget", "L2 Poder Anterior"}, {"R2 Next Gadget", "R2 Pr\xF3ximo Poder"},
    {"L3 (press &2(&.)", "L3 (apertar &2(&.)"}, {"R3 Camera Behind Sly", "R3 C\xE2mera Atr\xE1s do Sly"}, {"Start", "Start"}, {"Select", "Select"},
};
constexpr Words kMoveWords[12] = {
    {"Move Up", "Andar para Cima"}, {"Move Down", "Andar para Baixo"}, {"Move Left", "Andar para a Esquerda"}, {"Move Right", "Andar para a Direita"},
    {"Camera Up", "C\xE2mera para Cima"}, {"Camera Down", "C\xE2mera para Baixo"}, {"Camera Left", "C\xE2mera para a Esquerda"}, {"Camera Right", "C\xE2mera para a Direita"},
    {"&2+&. Up", "&2+&. Cima"}, {"&2+&. Down", "&2+&. Baixo"}, {"&2+&. Left", "&2+&. Esquerda"}, {"&2+&. Right", "&2+&. Direita"},
};
constexpr Words kWalkWords = {"Sneak (hold)", "Andar Devagar (segurar)"};
constexpr Words kMouseWords[PORT_MOUSE_SOURCES] = {
    {"Left Button", "Bot\xE3o Esquerdo"}, {"Right Button", "Bot\xE3o Direito"}, {"Middle Button", "Bot\xE3o do Meio"}, {"Wheel Up", "Roda para Cima"},
    {"Wheel Down", "Roda para Baixo"}, {"Side Button 1", "Bot\xE3o Lateral 1"}, {"Side Button 2", "Bot\xE3o Lateral 2"},
};
constexpr Words kOtherWords[2 + PORT_INPUT_PAGE_COUNT] = {
    {"Restore Defaults", "Restaurar o Padr\xE3o"}, {"Restore Defaults", "Restaurar o Padr\xE3o"},
    {"Gamepad Buttons...", "Bot\xF5" "es do Controle..."}, {"Keyboard: Buttons...", "Teclado: Bot\xF5" "es..."}, {"Keyboard: Movement...", "Teclado: Movimento..."},
    {"Mouse...", "Mouse..."},
};
const char* Pick(const Words& w) { return PortTextLanguage() ? w.pt : w.en; }

std::string SourceLabel(uint32_t source)
{
    struct Name { uint32_t bit; const char* style[3]; };  // Xbox, PlayStation, Nintendo (pela posição)
    constexpr Name names[] = {
        {HOST_A, {"A", "&2X&.", "B"}}, {HOST_B, {"B", "&2O&.", "A"}}, {HOST_X, {"X", "&2S&.", "Y"}}, {HOST_Y, {"Y", "&2T&.", "X"}},
        {HOST_LB, {"LB", "L1", "L"}}, {HOST_RB, {"RB", "R1", "R"}}, {HOST_LT, {"LT", "L2", "ZL"}}, {HOST_RT, {"RT", "R2", "ZR"}},
        {HOST_LS, {"LS", "L3", "LS"}}, {HOST_RS, {"RS", "R3", "RS"}}, {HOST_BACK, {"View", "Create", "-"}}, {HOST_START, {"Menu", "Options", "+"}},
    };
    for (const Name& n : names) if (n.bit == source) return n.style[g_padStyle];
    for (const HostName& h : kHost) if (h.bit == source) return h.name;
    return "-";
}

std::string KeyLabel(int key)
{
    if (key <= 0) return "-";
    if (PortTextLanguage()) {
        constexpr struct { int key; const char* name; } pt[] = {
            {SDL_SCANCODE_SPACE, "Espa\xE7o"}, {SDL_SCANCODE_UP, "Seta para Cima"}, {SDL_SCANCODE_DOWN, "Seta para Baixo"},
            {SDL_SCANCODE_LEFT, "Seta para a Esquerda"}, {SDL_SCANCODE_RIGHT, "Seta para a Direita"}, {SDL_SCANCODE_RETURN, "Enter"},
            {SDL_SCANCODE_LSHIFT, "Shift Esquerdo"}, {SDL_SCANCODE_RSHIFT, "Shift Direito"}, {SDL_SCANCODE_LCTRL, "Ctrl Esquerdo"},
            {SDL_SCANCODE_RCTRL, "Ctrl Direito"}, {SDL_SCANCODE_LALT, "Alt Esquerdo"}, {SDL_SCANCODE_RALT, "Alt Direito"},
        };
        for (const auto& p : pt) if (p.key == key) return p.name;
    } else if (key == SDL_SCANCODE_RETURN) {
        return "Enter";
    }
    // O nome no teclado de agora (um ABNT tem outras teclas), se a fonte do jogo tiver as letras.
    std::string out;
    for (const char* s = SDL_GetKeyName(SDL_GetKeyFromScancode(SDL_Scancode(key), SDL_KMOD_NONE, false)); *s; s++) {
        const uint8_t c = uint8_t(*s);
        if (c == 0xC3 && uint8_t(s[1]) == 0x87) { out += "\xC7"; s++; continue; }  // Ç
        if (c < 0x20 || c > 0x7E) { out.clear(); break; }
        out += char(c);
        if (c == '&' || c == '~' || c == '^') out += char(c);  // códigos do texto do jogo: dobrados saem como a letra
        if (c == '_') out.back() = ' ';
    }
    return out.empty() ? (PortTextLanguage() ? "Tecla " : "Key ") + std::to_string(key) : out;
}

// Aparelho em uso, para as dicas: o último mexido. O mouse só conta depois de andar um pouco (um esbarrão não troca).
bool g_usingKeys = false;
float g_mouseTravel = 0;
constexpr float kMouseTravel = 60;

void StepDevice(const PortHostPad& pad, bool newGamepad)
{
    const auto pushed = [](int v) { return std::abs(v) > g_bindings.deadzone; };
    bool keys = pad.mouseButtons != 0 || pad.wheel != 0;
    for (uint32_t k : pad.keys) keys = keys || k != 0;
    const bool padUsed = pad.gamepad && ((pad.buttons & ~(HOST_LT | HOST_RT)) || pad.leftTrigger > g_bindings.triggerThreshold ||
                                         pad.rightTrigger > g_bindings.triggerThreshold || pushed(pad.leftX) || pushed(pad.leftY) || pushed(pad.rightX) || pushed(pad.rightY));
    g_mouseTravel = padUsed ? 0 : g_mouseTravel + std::hypot(pad.mouseX, pad.mouseY);
    bool now = g_usingKeys;
    if (!pad.gamepad || keys || (g_bindings.mouse && g_mouseTravel > kMouseTravel)) now = true;
    else if (padUsed || newGamepad) now = false;
    if (now == g_usingKeys) return;
    g_usingKeys = now;
    g_mouseTravel = 0;
    g_menuChanged = true;
    PortTextRefresh();
}

// O ícone do PS2 nos rótulos do menu Controls: sempre o do PS2 (bit 7, port_key_hints.h); para quem está no teclado, nas
// páginas do teclado e do mouse, o nome do comando basta.
std::string MenuIcons(std::string s, bool drop)
{
    for (size_t at = 0; (at = s.find("&2", at)) != std::string::npos && at + 5 <= s.size();) {
        if (drop && s.compare(at + 3, 3, "&. ") == 0) { s.erase(at, 6); continue; }
        s[at + 2] = char(uint8_t(s[at + 2]) | 0x80);
        at += 5;
    }
    return s;
}

void SaveBindings()
{
    if (g_bindingsPath.empty()) return;
    std::ofstream out(g_bindingsPath, std::ios::binary);
    if (out) out << PortInputFormatBindings(g_bindings);
    if (!out) std::fprintf(stderr, "[entrada] não gravou %s\n", g_bindingsPath.c_str());
}

void EndWait(Wait next)
{
    g_wait = next;
    g_waitFrames = 0;
    g_menuChanged = true;
}

int DeadzonePercent() { return (g_bindings.deadzone * 100 + 16383) / 32767; }

uint32_t PadSources(const PortHostPad& pad)
{
    uint32_t held = pad.buttons;
    if (pad.leftTrigger > g_bindings.triggerThreshold) held |= HOST_LT;
    if (pad.rightTrigger > g_bindings.triggerThreshold) held |= HOST_RT;
    return held;
}

void StepWait(const PortHostPad& pad)
{
    const uint32_t held = PadSources(pad);
    bool anyKey = false;
    for (uint32_t k : pad.keys) anyKey = anyKey || k != 0;
    g_waitFrames++;
    switch (g_wait) {
    case WAIT_RELEASE:
        if (!held && !anyKey) { g_wait = WAIT_PRESS; g_waitFrames = 0; }
        else if (g_waitFrames > kWaitLimit) EndWait(WAIT_NONE);
        break;
    case WAIT_PRESS:
        if (PortKeyHeld(pad, SDL_SCANCODE_ESCAPE) || g_waitFrames > kWaitLimit) {
            EndWait(WAIT_DONE);
        } else if (g_waitItem < PORT_INPUT_KEYS) {
            // Os direcionais ficam de fora: não têm linha nesta página para desfazer a troca.
            const uint32_t sources = held & ~(HOST_DPAD_UP | HOST_DPAD_DOWN | HOST_DPAD_LEFT | HOST_DPAD_RIGHT);
            if (!sources) break;
            PortInputBindSource(&g_bindings, kButtonRows[g_waitItem], sources & (0u - sources));
            SaveBindings();
            EndWait(WAIT_DONE);
        } else {
            for (int key = 1; key < 512; key++) {
                if (!PortKeyHeld(pad, key)) continue;
                // Do sistema ou da janela: F11 é a tela cheia.
                if (key == SDL_SCANCODE_F11 || key == SDL_SCANCODE_LGUI || key == SDL_SCANCODE_RGUI || key == SDL_SCANCODE_PRINTSCREEN) continue;
                const int target = g_waitItem == PORT_INPUT_WALK ? PORT_KEY_WALK : g_waitItem < PORT_INPUT_MOVES ? kButtonRows[g_waitItem - PORT_INPUT_KEYS] : kMoveRows[g_waitItem - PORT_INPUT_MOVES];
                PortInputBindKey(&g_bindings, target, key);
                SaveBindings();
                EndWait(WAIT_DONE);
                break;
            }
        }
        break;
    case WAIT_DONE:
        if ((!held && !anyKey) || g_waitFrames > kDoneLimit) g_wait = WAIT_NONE;
        break;
    default:
        break;
    }
}

}  // namespace

int PortInputOptionValue(int option)
{
    switch (option) {
    case PORT_OPTION_MOUSE_SENSITIVITY: return g_bindings.mouseSensitivity;
    case PORT_OPTION_MOUSE_INVERT: return g_bindings.mouseInvertY;
    case PORT_OPTION_DEADZONE: return DeadzonePercent();
    case PORT_OPTION_CAMERA_X: return g_bindings.invertCameraX;
    case PORT_OPTION_CAMERA_Y: return g_bindings.invertCameraY;
    case PORT_OPTION_VIBRATION: return g_bindings.vibration;
    default: return 0;
    }
}

void PortInputOptionStep(int option, int step)
{
    PortInputBindings& b = g_bindings;
    switch (option) {
    case PORT_OPTION_MOUSE_SENSITIVITY: b.mouseSensitivity = std::clamp(b.mouseSensitivity + step, 1, 10); break;
    case PORT_OPTION_MOUSE_INVERT: b.mouseInvertY = !b.mouseInvertY; break;
    case PORT_OPTION_DEADZONE: {  // de 5 em 5%; o padrão (24%) cai no múltiplo vizinho
        const int now = DeadzonePercent(), next = step > 0 ? now / 5 * 5 + 5 : (now + 4) / 5 * 5 - 5;
        b.deadzone = std::clamp(next, 5, 60) * 32767 / 100;
        break;
    }
    case PORT_OPTION_CAMERA_X: b.invertCameraX = !b.invertCameraX; break;
    case PORT_OPTION_CAMERA_Y: b.invertCameraY = !b.invertCameraY; break;
    case PORT_OPTION_VIBRATION: b.vibration = std::clamp(b.vibration + step, 0, 10); break;
    default: return;
    }
    SaveBindings();
}

void PortInputRestoreAll()
{
    g_bindings = PortInputDefaultBindings();
    SaveBindings();
}

void PortInputSetPadStyle(PortPadStyle style) { g_padStyle = style; }

std::string PortInputKeyCap(int key)
{
    const bool pt = PortTextLanguage() != 0;
    switch (key) {
    case 0: return "?";
    case SDL_SCANCODE_UP: return "\1";
    case SDL_SCANCODE_DOWN: return "\2";
    case SDL_SCANCODE_LEFT: return "\3";
    case SDL_SCANCODE_RIGHT: return "\4";
    case SDL_SCANCODE_BACKSPACE: return "\5";
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return "Shift";
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return "Ctrl";
    case SDL_SCANCODE_LALT: return "Alt";
    case SDL_SCANCODE_RALT: return pt ? "Alt Gr" : "Alt";
    default: break;
    }
    std::string name = KeyLabel(key), out;
    for (size_t i = 0; i < name.size(); i++) {
        out += name[i];
        if ((name[i] == '&' || name[i] == '~' || name[i] == '^') && i + 1 < name.size() && name[i + 1] == name[i]) i++;  // KeyLabel os dobra
    }
    return out;
}

const char* PortInputItemLabel(int item)
{
    static std::string labels[PORT_INPUT_ITEM_COUNT];
    if (item < 0 || item >= PORT_INPUT_ITEM_COUNT) return "";
    std::string& s = labels[item];
    if (item == PORT_INPUT_RESTORE_MOUSE) return (s = Pick(kOtherWords[0])).c_str();
    if (item >= PORT_INPUT_MOUSE && item != PORT_INPUT_WALK) {
        const Words on{"On", "Ligado"}, off{"Off", "Desligado"}, yes{"Yes", "Sim"}, no{"No", "N\xE3o"};
        switch (item - PORT_INPUT_MOUSE) {
        case 0: s = std::string("Mouse: ") + Pick(g_bindings.mouse ? on : off); break;
        case 1: s = std::string(Pick({"Sensitivity: ", "Sensibilidade: "})) + std::to_string(g_bindings.mouseSensitivity); break;
        case 2: s = std::string(Pick({"Invert Up and Down: ", "Inverter Cima e Baixo: "})) + Pick(g_bindings.mouseInvertY ? yes : no); break;
        default: {
            const int source = item - PORT_INPUT_MOUSE - 3, button = g_bindings.mouseButton[source];
            s = std::string(Pick(kMouseWords[source])) + ": ";
            int row = -1;
            for (int i = 0; i < 12; i++) if (kButtonRows[i] == button) row = i;
            s += row >= 0 ? Pick(kButtonWords[row]) : button >= 0 ? kDs2[button].name : Pick({"Nothing", "Nada"});
        }
        }
        return (s = MenuIcons(s, g_usingKeys)).c_str();
    }
    if (item >= PORT_INPUT_RESTORE_PAD && item != PORT_INPUT_WALK) return (s = Pick(kOtherWords[item - PORT_INPUT_RESTORE_PAD])).c_str();
    const bool pad = item < PORT_INPUT_KEYS, move = item >= PORT_INPUT_MOVES;
    s = Pick(item == PORT_INPUT_WALK ? kWalkWords : move ? kMoveWords[item - PORT_INPUT_MOVES] : kButtonWords[item % 12]);
    s += ": ";
    if ((g_wait == WAIT_RELEASE || g_wait == WAIT_PRESS) && g_waitItem == item) {
        s += pad ? Pick({"Press a Button", "Aperte um Bot\xE3o"}) : Pick({"Press a Key", "Aperte uma Tecla"});
    } else {
        s += pad ? SourceLabel(g_bindings.source[kButtonRows[item]]) : KeyLabel(g_bindings.key[item == PORT_INPUT_WALK ? PORT_KEY_WALK : move ? kMoveRows[item - PORT_INPUT_MOVES] : kButtonRows[item - PORT_INPUT_KEYS]]);
    }
    return (s = MenuIcons(s, g_usingKeys && !pad)).c_str();
}

const char* PortInputPageTitle(int page)
{
    constexpr Words titles[PORT_INPUT_PAGE_COUNT] = {{"Gamepad", "Controle"}, {"Keyboard: Buttons", "Teclado: Bot\xF5" "es"}, {"Keyboard: Movement", "Teclado: Movimento"}, {"Mouse", "Mouse"}};
    return Pick(titles[page]);
}

int PortInputItemStep(int item, int step)
{
    if (item < PORT_INPUT_MOUSE || item >= PORT_INPUT_RESTORE_MOUSE) return 0;
    PortInputBindings& b = g_bindings;
    switch (item - PORT_INPUT_MOUSE) {
    case 0: b.mouse = !b.mouse; break;
    case 1: b.mouseSensitivity = (b.mouseSensitivity - 1 + step + 10) % 10 + 1; break;
    case 2: b.mouseInvertY = !b.mouseInvertY; break;
    default: {
        // Na ordem das páginas de botões, com "nada" no fim.
        int& button = b.mouseButton[item - PORT_INPUT_MOUSE - 3];
        int row = 12;
        for (int i = 0; i < 12; i++) if (kButtonRows[i] == button) row = i;
        row = (row + step + 13) % 13;
        button = row < 12 ? kButtonRows[row] : -1;
    }
    }
    SaveBindings();
    return 1;
}

int PortInputItemActivate(int item)
{
    if (item == PORT_INPUT_RESTORE_MOUSE) {
        const PortInputBindings def = PortInputDefaultBindings();
        g_bindings.mouse = def.mouse;
        g_bindings.mouseSensitivity = def.mouseSensitivity;
        g_bindings.mouseInvertY = def.mouseInvertY;
        std::memcpy(g_bindings.mouseButton, def.mouseButton, sizeof def.mouseButton);
        SaveBindings();
        return 1;
    }
    if (item >= PORT_INPUT_MOUSE && item != PORT_INPUT_WALK) return PortInputItemStep(item, 1);
    if (item == PORT_INPUT_RESTORE_PAD || item == PORT_INPUT_RESTORE_KEYS) {
        const PortInputBindings def = PortInputDefaultBindings();
        if (item == PORT_INPUT_RESTORE_PAD) std::memcpy(g_bindings.source, def.source, sizeof def.source);
        else std::memcpy(g_bindings.key, def.key, sizeof def.key);
        SaveBindings();
        return 1;
    }
    // Sem a entrada do PC (roteiros) a espera nunca terminaria.
    if (item < 0 || (item >= PORT_INPUT_RESTORE_PAD && item != PORT_INPUT_WALK) || !g_submitted || g_wait != WAIT_NONE) return 0;
    if (item < PORT_INPUT_KEYS && !g_hasGamepad) return 0;
    g_wait = WAIT_RELEASE;
    g_waitItem = item;
    g_waitFrames = 0;
    return 1;
}

int PortInputMenuChanged(void)
{
    const bool changed = g_menuChanged;
    g_menuChanged = false;
    return changed;
}

// --- Mouse ------------------------------------------------------------------------------------------
// O VBLANK acumula, o quadro do jogo consome; na thread do jogo, menos g_mouseCapture.
namespace {

std::atomic<bool> g_mouseCapture{false};
bool g_walk = false;
constexpr float kWalkScale = 0.36f;  // o jogo mistura o passo furtivo (0) com a corrida (1); canos e cordas só andam acima de 0,35 (PATH_STICK_ENGAGE)
struct Mouse {
    float pendingX = 0, pendingY = 0, pendingWheel = 0;  // desde o último quadro do jogo
    float x = 0, y = 0, wheel = 0;                        // deste quadro
    float aimX = 0, aimY = 0;                             // para onde o mouse foi, para os veículos
    float lookX = 0, lookY = 0;                           // no Binocucom, o que ainda falta girar,
    float lookSpeedX = 0, lookSpeedY = 0;                 // a velocidade do giro (passos por segundo)
    float lookStepX = 0, lookStepY = 0;                   // e o giro deste quadro
    float zoomLeft = 0;                                   // e o que falta de zoom
    float headX = 0, headY = 0;                           // a cabeça da direita nas conversas
    float cursorX = -1, cursorY = -1;
    bool cursorMoved = false, pendingCursor = false;
    bool leftHeld = false;
    int menu = PORT_MOUSE_PLAY;
    bool clickable = true;
    int sinceTick = 1000, sinceMove = 1000, sinceZoom = 1000;  // VBLANKs
    int latched[5] = {-1, -1, -1, -1, -1};                 // o botão que cada clique aperta, do começo ao fim
    uint8_t held = 0;
    int notches = 0, pulse = 0, pulseButton = -1;           // roda: um aperto curto por dente
} g_mouse;
constexpr float kRadiansPerCount = 0.0022f / 5;             // vezes a sensibilidade: na 5, uma volta a cada ~2850 passos
constexpr float kLookEase = 20;                             // por segundo: menor = mais macio e mais atrasado (atraso médio 2 / kLookEase)
constexpr float kLeanTurn = 1.17f, kLeanTilt = 1.04f;       // rad/s: o giro mais rápido do analógico sem zoom, em que a mira se inclina toda
constexpr float kZoomPerNotch = 0.1f;
constexpr float kZoomEase = 7, kZoomSlowest = 0.2f;         // por segundo
constexpr float kAimReach = 80;
constexpr float kHeadPerRadian = 2;                         // na sensibilidade 5, do centro ao fim em ~230 passos
constexpr int kHeadRest = 30;                               // VBLANKs parado até a cabeça voltar
constexpr int kPulseHeld = 3, kPulseRest = 3, kMostNotches = 4;

void Press(PortPadState* st, int button)
{
    if (button < 0) return;
    st->buttons |= uint16_t(1u << button);
    if (kDs2[button].pressure >= 0) st->pressure[kDs2[button].pressure] = 0xFF;
}

int MouseTarget(int source)
{
    Mouse& m = g_mouse;
    if (m.menu == PORT_MOUSE_PLAY) return g_bindings.mouseButton[source];
    switch (source) {
    case 0: return m.clickable ? 6 : -1;                        // CROSS
    case 1: case 5: return 4;                                   // TRIANGLE volta
    case 3: return m.menu == PORT_MOUSE_CHOICE ? 15 : 12;       // LEFT ou UP
    case 4: return m.menu == PORT_MOUSE_CHOICE ? 13 : 14;       // RIGHT ou DOWN
    default: return -1;
    }
}

// Mola sem balanço: o giro ganha e perde velocidade aos poucos, como no analógico, e no fim soma exatamente o que o mouse andou.
float EaseLook(float* left, float* speed, float added, float dt)
{
    *left += added;
    const float before = *left, push = (kLookEase * before - *speed) * dt, fade = std::exp(-kLookEase * dt);
    *left = (before + push) * fade;
    *speed = (*speed + kLookEase * push) * fade;
    if (std::fabs(*left) < 0.01f && std::fabs(*speed) < 0.5f) *left = *speed = 0;  // o resto sai neste quadro
    return before - *left;
}

float Radians() { return kRadiansPerCount * float(g_bindings.mouseSensitivity); }

}  // namespace

void PortMouseStep(const PortHostPad& pad, PortPadState* st)
{
    Mouse& m = g_mouse;
    if (!g_bindings.mouse && m.menu == PORT_MOUSE_PLAY) {  // desligado: só nos menus, para poder religar
        m = Mouse{};
        g_mouseCapture = false;
        return;
    }
    if (++m.sinceTick > 10) m.pendingX = m.pendingY = m.pendingWheel = 0;  // carga ou vídeo: não guarda o que passou
    m.sinceMove++;
    m.sinceZoom++;
    m.pendingX += pad.mouseX;
    m.pendingY += pad.mouseY;
    m.pendingWheel += pad.wheel;
    if (pad.mouseX != 0 || pad.mouseY != 0) m.sinceMove = 0;
    if (pad.cursorX != m.cursorX || pad.cursorY != m.cursorY) m.pendingCursor = true;
    m.cursorX = pad.cursorX;
    m.cursorY = pad.cursorY;

    const bool waiting = g_wait != WAIT_NONE;  // o menu espera uma tecla: o mouse não aperta nada
    constexpr int sources[5] = {0, 1, 2, 5, 6};
    for (int i = 0; i < 5; i++) {
        const bool now = pad.mouseButtons >> i & 1, before = m.held >> i & 1;
        if (now && !before) m.latched[i] = waiting ? -1 : MouseTarget(sources[i]);
        if (!now || waiting) m.latched[i] = -1;
        Press(st, m.latched[i]);
    }
    m.leftHeld = (pad.mouseButtons & 1) && m.menu == PORT_MOUSE_PLAY;
    m.held = pad.mouseButtons;

    if (m.sinceZoom < 10 || waiting) {
        m.notches = 0;
    } else {
        const int turn = int(std::lround(pad.wheel));
        if ((turn > 0 && m.notches < 0) || (turn < 0 && m.notches > 0)) m.notches = 0;
        m.notches = std::clamp(m.notches + turn, -kMostNotches, kMostNotches);
    }
    if (m.pulse > 0) m.pulse--;
    if (m.pulse == 0 && m.notches != 0) {
        m.pulseButton = MouseTarget(m.notches > 0 ? 3 : 4);
        m.notches += m.notches > 0 ? -1 : 1;
        m.pulse = kPulseHeld + kPulseRest;
    }
    if (m.pulse > kPulseRest) Press(st, m.pulseButton);
}

void PortMouseTick(int menu)
{
    Mouse& m = g_mouse;
    const float dt = float(std::clamp(m.sinceTick, 1, 4)) / 60;  // VBLANKs desde o quadro anterior
    m.sinceTick = 0;
    m.menu = menu;
    if (menu == PORT_MOUSE_PLAY) {
        m.x = m.pendingX;
        m.y = m.pendingY;
        m.wheel = m.pendingWheel;
        m.lookStepX = EaseLook(&m.lookX, &m.lookSpeedX, m.x, dt);
        m.lookStepY = EaseLook(&m.lookY, &m.lookSpeedY, m.y, dt);
        m.aimX += m.x;
        m.aimY += m.y;
        const float reach = std::hypot(m.aimX, m.aimY);
        if (reach > kAimReach) {
            m.aimX *= kAimReach / reach;
            m.aimY *= kAimReach / reach;
        }
        if (m.sinceMove > kHeadRest) {
            m.headX *= 0.88f;
            m.headY *= 0.88f;
        }
        m.headX += m.x * Radians() * kHeadPerRadian;
        m.headY += m.y * Radians() * kHeadPerRadian;
        const float turned = std::hypot(m.headX, m.headY);
        if (turned > 1) {
            m.headX /= turned;
            m.headY /= turned;
        }
    } else {
        m.x = m.y = m.wheel = m.lookX = m.lookY = m.lookSpeedX = m.lookSpeedY = m.lookStepX = m.lookStepY = 0;
    }
    m.cursorMoved = m.pendingCursor;
    m.pendingX = m.pendingY = m.pendingWheel = 0;
    m.pendingCursor = false;
    g_mouseCapture = g_bindings.mouse && menu == PORT_MOUSE_PLAY;
}

float PortMouseTurn(void) { return g_mouse.x * Radians(); }
float PortMouseTilt(void) { return g_mouse.y * Radians() * (g_bindings.mouseInvertY ? -1.0f : 1.0f); }
float PortMouseLookTurn(void) { return g_mouse.lookStepX * Radians(); }
float PortMouseLookTilt(void) { return g_mouse.lookStepY * Radians() * (g_bindings.mouseInvertY ? -1.0f : 1.0f); }
int PortMouseLookLean(float* x, float* y)
{
    *x = std::clamp(g_mouse.lookSpeedX * Radians() / kLeanTurn, -1.0f, 1.0f);
    *y = std::clamp(g_mouse.lookSpeedY * Radians() / kLeanTilt * (g_bindings.mouseInvertY ? -1.0f : 1.0f), -1.0f, 1.0f);
    return std::hypot(*x, *y) > 0.02f;
}

float PortMouseZoomSpeed(float fraction, float limit, float dt)
{
    Mouse& m = g_mouse;
    if (m.sinceZoom > 10) m.zoomLeft = 0;  // acabou de abrir
    m.sinceZoom = 0;
    if (m.wheel * m.zoomLeft < 0) m.zoomLeft = 0;  // mudou de lado: responde na hora
    m.zoomLeft = std::clamp(m.zoomLeft + m.wheel * kZoomPerNotch, -fraction, 1 - fraction);
    const float left = std::fabs(m.zoomLeft);
    if (left < 1e-5f || dt <= 0) {
        m.zoomLeft = 0;
        return 0;
    }
    const float speed = std::copysign(std::min(std::clamp(left * kZoomEase, kZoomSlowest, std::max(limit, kZoomSlowest)), left / dt), m.zoomLeft);
    m.zoomLeft -= speed * dt;
    return speed;
}

// Num menu o teclado escolhe com a força toda. A mudança vale para o que o jogo lê do analógico (PollPadInput, em MOUSE_EDITS).
float PortWalkScale(void) { return g_walk && g_mouse.menu == PORT_MOUSE_PLAY ? kWalkScale : 1.0f; }
void PortWalkSet(int on) { g_walk = on != 0; }
int PortMouseAiming(void) { return g_mouse.sinceMove < 60; }

void PortMouseAimStick(float* x, float* y, float* magnitude)
{
    const float reach = std::hypot(g_mouse.aimX, g_mouse.aimY);
    if (!g_mouse.leftHeld || reach < 1) return;
    *x = g_mouse.aimX / reach;
    *y = g_mouse.aimY / reach;
    *magnitude = 1;
}

void PortMouseHead(float* x, float* y)
{
    *x = g_mouse.headX;
    *y = g_mouse.headY;
}

int PortMousePointer(float* x, float* y)
{
    *x = g_mouse.cursorX;
    *y = g_mouse.cursorY;
    return g_mouse.cursorMoved;
}
void PortMouseSetClickable(int on) { g_mouse.clickable = on != 0; }
bool PortMouseWantsCapture() { return g_mouseCapture; }

PortInputHints PortInputHintState()
{
    static const int forced = [] { const char* v = std::getenv("SLY_HINTS"); return !v || !*v ? -1 : int(!std::strcmp(v, "keys")); }();  // testes: keys ou pad
    return {forced < 0 ? g_usingKeys : forced != 0, g_mouse.menu != PORT_MOUSE_PLAY, &g_bindings};
}

bool PortInputLoadBindings(const char* bindingsPath)
{
    g_bindingsPath = bindingsPath;
    std::ifstream f(bindingsPath, std::ios::binary);
    if (f) {
        std::ostringstream all;
        all << f.rdbuf();
        std::string err;
        PortInputBindings b = PortInputDefaultBindings();
        if (PortInputParseBindings(all.str(), &b, &err)) {
            g_bindings = b;
        } else {
            std::fprintf(stderr, "[entrada] %s: %s; usando o mapa padrão\n", bindingsPath, err.c_str());
        }
    } else {
        std::ofstream out(bindingsPath, std::ios::binary);
        if (out) out << PortInputFormatBindings(g_bindings);
    }
    return true;
}

void PortInputSubmit(const PortHostPad& pad)
{
    StepDevice(pad, pad.gamepad && !g_hasGamepad);
    g_submitted = true;
    g_hasGamepad = pad.gamepad;
    const bool waiting = g_wait != WAIT_NONE;
    if (waiting) StepWait(pad);
    PortHostPad rest;
    rest.connected = pad.connected;
    PortPadState st = PortInputMap(waiting ? rest : pad, g_bindings);
    bool moving = false;  // só o andar do teclado: o analógico do controle já tem a sua força
    for (int i = 12; i < 20; i++) moving = moving || PortKeyHeld(pad, g_bindings.key[i]);
    PortWalkSet(!waiting && moving && PortKeyHeld(pad, g_bindings.key[PORT_KEY_WALK]));
    PortMouseStep(pad, &st);
    PortPadSetState(&st);
}

bool PortInputOpen(const char* bindingsPath)
{
    PortInputLoadBindings(bindingsPath);
    HMODULE dll = LoadLibraryA("xinput1_4.dll");
    if (!dll) dll = LoadLibraryA("xinput9_1_0.dll");
    if (!dll) {
        std::fprintf(stderr, "[entrada] XInput não disponível: controle em repouso\n");
        return false;
    }
    g_getState = reinterpret_cast<GetStateFn>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputGetState")));
    g_setState = reinterpret_cast<SetStateFn>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputSetState")));
    return g_getState != nullptr;
}

void PortInputPoll()
{
    if (!g_getState) return;
    // Procura um controle a cada segundo enquanto não há (ler um slot vazio custa caro no XInput).
    if (g_user < 0) {
        const DWORD now = GetTickCount();
        if (int32_t(now - g_nextScan) < 0) return;
        g_nextScan = now + 1000;
        for (DWORD i = 0; i < 4; i++) {
            XINPUT_STATE s;
            if (g_getState(i, &s) == ERROR_SUCCESS) {
                g_user = int(i);
                std::fprintf(stderr, "[entrada] controle XInput %lu conectado\n", static_cast<unsigned long>(i));
                break;
            }
        }
        if (g_user < 0) return;
    }
    XINPUT_STATE s;
    if (g_getState(DWORD(g_user), &s) != ERROR_SUCCESS) {
        std::fprintf(stderr, "[entrada] controle XInput %d desconectado\n", g_user);
        g_user = -1;
        PortInputSubmit(PortHostPad{});
        return;
    }
    PortInputSubmit(FromXInput(s.Gamepad));
    // Vibração: o jogo liga os atuadores com os bytes {1,2,0} e {1,1,1} (pad.cpp): o 0 é o motor
    // pequeno (liga/desliga), o 1 o grande (0..255). TEMPORÁRIO: ordem a conferir num controle real.
    if (g_setState) {
        uint8_t act[6];
        PortPadGetActuators(act);
        if (act[0] != g_lastMotor[0] || act[1] != g_lastMotor[1]) {
            g_lastMotor[0] = act[0];
            g_lastMotor[1] = act[1];
            XINPUT_VIBRATION v;
            v.wLeftMotorSpeed = WORD(act[1] * 257 * g_bindings.vibration / 10);
            v.wRightMotorSpeed = WORD(act[0] ? 0xFFFF * g_bindings.vibration / 10 : 0);
            g_setState(DWORD(g_user), &v);
        }
    }
}

bool PortInputConnected() { return g_user >= 0; }
