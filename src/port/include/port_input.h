// SlyCooperDefinitive — entrada do PC para o controle do jogo (src/port/input_host.cpp).
//
// Cada botão do DualShock 2 vem de uma fonte do controle do PC; o mapa é editável num arquivo de texto
// (input.ini ao lado do executável, criado com o padrão na primeira execução):
//     CROSS = A
//     L2 = LT
// Fontes: A B X Y LB RB LT RT BACK START LS RS (cliques dos analógicos) DPAD_UP DPAD_DOWN DPAD_LEFT
// DPAD_RIGHT, ou NONE. Os analógicos esquerdo e direito do PC são os do DualShock 2. O teclado tem o próprio
// mapa, direto para o DualShock 2 (KEY_CROSS = Space, KEY_LEFT_STICK_UP = W...). Os dois também mudam no jogo:
// Options > Controls (src/port/include/port_input_menu.h).
#ifndef PORT_INPUT_H
#define PORT_INPUT_H

#include <cstdint>
#include <string>

#include "port_pad.h"

// Retrato de um controle do PC, já independente do backend.
struct PortHostPad {
    bool connected = false;
    uint32_t buttons = 0;          // bits PortHostButton
    uint8_t leftTrigger = 0;       // 0..255
    uint8_t rightTrigger = 0;
    int16_t leftX = 0, leftY = 0;  // -32768..32767, Y positivo para cima (como o XInput)
    int16_t rightX = 0, rightY = 0;
    bool gamepad = false;          // há um controle de verdade (connected também vale só com o teclado)
    uint32_t keys[16] = {};        // teclas apertadas, um bit por SDL_Scancode
    // Mouse: deslocamento e roda desde a leitura anterior (Y para cima), botões (bits: esquerdo, direito, meio, lateral 1 e 2),
    // e o cursor na imagem (0 a 1) quando ele está solto.
    float mouseX = 0, mouseY = 0, wheel = 0;
    uint8_t mouseButtons = 0;
    float cursorX = -1, cursorY = -1;
};

inline bool PortKeyHeld(const PortHostPad& p, int key) { return key > 0 && key < 512 && (p.keys[key >> 5] >> (key & 31) & 1); }

enum PortHostButton : uint32_t {
    HOST_A = 1u << 0, HOST_B = 1u << 1, HOST_X = 1u << 2, HOST_Y = 1u << 3,
    HOST_LB = 1u << 4, HOST_RB = 1u << 5, HOST_BACK = 1u << 6, HOST_START = 1u << 7,
    HOST_LS = 1u << 8, HOST_RS = 1u << 9,
    HOST_DPAD_UP = 1u << 10, HOST_DPAD_DOWN = 1u << 11, HOST_DPAD_LEFT = 1u << 12, HOST_DPAD_RIGHT = 1u << 13,
    HOST_LT = 1u << 14, HOST_RT = 1u << 15,  // gatilhos como botões (para o mapa); a pressão vem do valor
};

constexpr int PORT_KEY_TARGETS = 25;
constexpr int PORT_KEY_WALK = 24;      // segurada, o Sly anda devagar no teclado
constexpr int PORT_MOUSE_SOURCES = 7;  // esquerdo, direito, meio, roda para cima, para baixo, lateral 1 e 2

// Mapa: para cada um dos 16 botões do DualShock 2 (na ordem dos bits PadButton do jogo, bit 0..15), a
// fonte do PC (um bit PortHostButton, 0 = nenhuma).
struct PortInputBindings {
    uint32_t source[16];
    uint8_t triggerThreshold = 30;  // gatilho conta como apertado acima disto
    int deadzone = 7849;            // zona morta dos analógicos (a recomendada pelo XInput)
    // Teclas (SDL_Scancode, 0 = nenhuma): os 16 botões e depois os analógicos: esquerdo para esquerda, direita, cima
    // e baixo, e o direito igual; por último, andar devagar. Esc é sempre também START.
    int key[PORT_KEY_TARGETS];
    bool mouse = true;
    int mouseSensitivity = 5;       // 1 a 10
    bool mouseInvertY = false;
    bool invertCameraX = false, invertCameraY = false;  // o analógico direito do controle
    int vibration = 10;             // força, de 0 a 10 (o jogo ainda a liga e desliga)
    int mouseButton[PORT_MOUSE_SOURCES];  // o botão do DualShock 2 de cada fonte (0..15), -1 = nenhum
};

PortInputBindings PortInputDefaultBindings();
// Lê o texto do mapa sobre o padrão. Em erro devolve false com a linha e o motivo.
bool PortInputParseBindings(const std::string& text, PortInputBindings* out, std::string* error);
std::string PortInputFormatBindings(const PortInputBindings& b);
// O estado do DualShock 2 para um retrato do controle do PC (função pura, testada).
PortPadState PortInputMap(const PortHostPad& pad, const PortInputBindings& b);

// Troca a fonte de um botão (ou a tecla de um alvo). Quem usava a nova fica com a antiga: nada fica sem comando.
void PortInputBindSource(PortInputBindings* b, int button, uint32_t source);
void PortInputBindKey(PortInputBindings* b, int target, int key);
enum PortPadStyle { PORT_PAD_XBOX, PORT_PAD_PLAYSTATION, PORT_PAD_NINTENDO };
void PortInputSetPadStyle(PortPadStyle style);  // só os nomes no menu

// Lê o mapa (cria com o padrão se não existir); usado também pela janela SDL3 (host_window.cpp).
bool PortInputLoadBindings(const char* bindingsPath);
// As opções que o launcher mostra, com o valor de agora e o passo seguinte (grava em input.ini).
enum PortInputOption { PORT_OPTION_MOUSE_SENSITIVITY, PORT_OPTION_MOUSE_INVERT, PORT_OPTION_DEADZONE /* em % */, PORT_OPTION_CAMERA_X, PORT_OPTION_CAMERA_Y, PORT_OPTION_VIBRATION };
int PortInputOptionValue(int option);
void PortInputOptionStep(int option, int step);
void PortInputRestoreAll();
// Entrega ao jogo o estado de um controle do PC já montado por outro backend, pelo mapa carregado.
void PortInputSubmit(const PortHostPad& pad);

// Para as dicas na tela (key_hints.cpp): o último aparelho usado foi o teclado ou o mouse; há um menu aberto.
struct PortInputHints { bool keys, menu; const PortInputBindings* bindings; };
PortInputHints PortInputHintState();
std::string PortInputKeyCap(int key);  // o nome curto da tecla, em Latin-1; as setas são os códigos 1 a 4 (cima, baixo, esquerda, direita)
                                       // e o Backspace é o 5 (seta comprida para a esquerda)

// Os botões do mouse no estado do controle, e o movimento guardado para o jogo (PortInputSubmit e os roteiros de teste).
void PortMouseStep(const PortHostPad& pad, PortPadState* state);

// Backend: abre o XInput e o arquivo do mapa (cria com o padrão se não existir). Devolve false se o
// XInput não está disponível (o jogo segue com o controle em repouso).
bool PortInputOpen(const char* bindingsPath);
// Lê o controle do PC e entrega ao jogo (PortPadSetState); manda a vibração do jogo ao controle.
void PortInputPoll();
bool PortInputConnected();

#endif
