// SlyCooperDefinitive — janela do jogo, teclado e controles pelo SDL3 (third_party/SDL3, licença zlib).
//
// O SDL roda numa thread própria, dona da janela: lê os eventos, monta o controle do PC a partir do
// teclado e do primeiro controle que o SDL reconhece (Xbox, DualShock, DualSense, Switch e outros),
// manda a vibração e mostra o último quadro com proporção 4:3 (ou SLY_ASPECT), no ritmo do monitor. A cada VBLANK
// a thread do jogo (PortWindowFrame) só pede o quadro exibido (com o GS na GPU, GsDisplaySubmit compõe lá
// sem esperar e esta thread manda o mais novo direto para a tela, GsVkPresent, ou, sem isso, o traz pela CPU, GsDisplayFetch; na CPU, copia o de GsReadDisplay) e entrega ao
// jogo o último controle lido, pelo mapa de input.ini (PortInputSubmit): apresentar na thread do jogo
// segurava o laço (de ~31 para ~14 quadros/s).
//
// Teclado: o mapa está em input.ini e no menu Options > Controls (PortInputBindings::key); aqui só se anota o que está
// apertado. Fixas: F10 Modo Foto, F11 tela cheia, F12 foto e Esc, sempre START. Padrão: WASD anda, IJKL câmera, setas direcional, Espaço X,
// U quadrado, O círculo, P triângulo, Q/E L1/R1, 1/3 L2/R2, Z/C L3/R3, Enter START, Backspace SELECT.
#include "port_window.h"
#include "port_launcher.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "port_gs_raster.h"
#include "port_gs_vulkan.h"
#include "port_input.h"
#include "port_mouse.h"
#include "port_overlay.h"
#include "port_stats.h"
#include "port_pad.h"
#include "port_video.h"

namespace {

SDL_Window* g_window = nullptr;
SDL_Renderer* g_renderer = nullptr;
SDL_Texture* g_texture = nullptr;
int g_texW = 0, g_texH = 0;
SDL_Gamepad* g_gamepad = nullptr;
std::vector<uint32_t> g_pixels(1024 * 1024);      // da thread da janela
// Trocados entre as threads sob g_lock.
std::mutex g_lock;
std::vector<uint32_t> g_shared(1024 * 1024);
uint32_t g_sharedW = 0, g_sharedH = 0;
bool g_sharedNew = false;
PortHostPad g_sharedPad;
uint8_t g_sharedTaps = 0;  // botões do mouse apertados desde a última leitura do jogo
uint8_t g_sharedMotor[2] = {0, 0};
std::vector<uint32_t> g_gameSide(1024 * 1024);    // da thread do jogo
std::atomic<int> g_state{0};                       // 0 abrindo, 1 aberta, -1 falhou
uint8_t g_lastMotor[2] = {0xFF, 0xFF};
bool g_fullscreen = false;                         // da thread da janela; o pedido é PortVideoFullscreen()
std::atomic<bool> g_fitAspect{false};
std::atomic<bool> g_gpuFrames{false};              // o quadro vem da GPU (GsDisplayFetch)
uint32_t g_gpuW = 0, g_gpuH = 0;                   // da thread da janela
bool g_direct = false, g_directTried = false;      // GsVkPresent: o quadro vai da placa para a tela sem passar pela CPU

void OpenFirstGamepad()
{
    if (g_gamepad) return;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids && count > 0) {
        g_gamepad = SDL_OpenGamepad(ids[0]);
        if (g_gamepad) {
            std::fprintf(stderr, "[janela] controle: %s\n", SDL_GetGamepadName(g_gamepad));
            switch (SDL_GetGamepadType(g_gamepad)) {
            case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: PortInputSetPadStyle(PORT_PAD_PLAYSTATION); break;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: PortInputSetPadStyle(PORT_PAD_NINTENDO); break;
            default: PortInputSetPadStyle(PORT_PAD_XBOX); break;
            }
        }
    }
    SDL_free(ids);
}

// O mouse, da thread da janela. Os cliques curtos ficam em g_mouseTaps até o jogo ler.
float g_mouseX = 0, g_mouseY = 0, g_wheel = 0;
uint8_t g_mouseTaps = 0;

uint8_t MouseBit(int button)  // PortHostPad::mouseButtons
{
    switch (button) {
    case SDL_BUTTON_LEFT: return 1;
    case SDL_BUTTON_RIGHT: return 2;
    case SDL_BUTTON_MIDDLE: return 4;
    case SDL_BUTTON_X1: return 8;
    case SDL_BUTTON_X2: return 16;
    default: return 0;
    }
}

// Prende o cursor enquanto se joga com a janela em foco; nos menus ele volta.
void StepMouse(PortHostPad* p)
{
    const bool capture = PortMouseWantsCapture() && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS);
    if (capture != SDL_GetWindowRelativeMouseMode(g_window)) SDL_SetWindowRelativeMouseMode(g_window, capture);
    float x = 0, y = 0;
    const SDL_MouseButtonFlags held = SDL_GetMouseState(&x, &y);
    for (int b = 1; b <= 5; b++)
        if (held & SDL_BUTTON_MASK(b)) p->mouseButtons |= MouseBit(b);
    int ww = 0, wh = 0;
    if (capture || !SDL_GetWindowSize(g_window, &ww, &wh) || ww <= 0 || wh <= 0) return;
    // O lugar na imagem, que fica no centro da janela com a proporção da tela (Present).
    const float aspect = 4.0f / 3.0f * g_portWideScale;
    float dw = float(ww), dh = float(ww) / aspect;
    if (dh > float(wh)) { dh = float(wh); dw = float(wh) * aspect; }
    p->cursorX = (x - (float(ww) - dw) / 2) / dw;
    p->cursorY = (y - (float(wh) - dh) / 2) / dh;
}

PortHostPad ReadPad()
{
    PortHostPad p;
    p.connected = true;  // com a janela aberta o teclado é sempre um controle
    int count = 0;
    const bool* k = SDL_GetKeyboardState(&count);
    for (int i = 1; i < std::min(count, 512); i++)
        if (k[i]) p.keys[i >> 5] |= 1u << (i & 31);

    StepMouse(&p);

    if (g_gamepad) {
        p.gamepad = true;
        const struct { SDL_GamepadButton b; uint32_t h; } map[] = {
            {SDL_GAMEPAD_BUTTON_SOUTH, HOST_A}, {SDL_GAMEPAD_BUTTON_EAST, HOST_B},
            {SDL_GAMEPAD_BUTTON_WEST, HOST_X}, {SDL_GAMEPAD_BUTTON_NORTH, HOST_Y},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, HOST_LB}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, HOST_RB},
            {SDL_GAMEPAD_BUTTON_BACK, HOST_BACK}, {SDL_GAMEPAD_BUTTON_START, HOST_START},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, HOST_LS}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, HOST_RS},
            {SDL_GAMEPAD_BUTTON_DPAD_UP, HOST_DPAD_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, HOST_DPAD_DOWN},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, HOST_DPAD_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, HOST_DPAD_RIGHT},
        };
        for (const auto& m : map)
            if (SDL_GetGamepadButton(g_gamepad, m.b)) p.buttons |= m.h;
        auto trig = [](int16_t v) { return uint8_t(std::clamp(int(v) * 255 / 32767, 0, 255)); };
        p.leftTrigger = trig(SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        p.rightTrigger = trig(SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        // O SDL dá Y positivo para baixo; o PortHostPad usa para cima.
        auto flip = [](int16_t v) { return int16_t(v == -32768 ? 32767 : -v); };
        p.leftX = SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_LEFTX);
        p.leftY = flip(SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_LEFTY));
        p.rightX = SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_RIGHTX);
        p.rightY = flip(SDL_GetGamepadAxis(g_gamepad, SDL_GAMEPAD_AXIS_RIGHTY));

        // Vibração (mesma leitura dos atuadores do backend XInput: 0 = motor pequeno, 1 = grande).
        uint8_t act[2];
        {
            std::lock_guard<std::mutex> l(g_lock);
            act[0] = g_sharedMotor[0];
            act[1] = g_sharedMotor[1];
        }
        if (act[0] != g_lastMotor[0] || act[1] != g_lastMotor[1]) {
            g_lastMotor[0] = act[0];
            g_lastMotor[1] = act[1];
            const int force = PortInputOptionValue(PORT_OPTION_VIBRATION);
            SDL_RumbleGamepad(g_gamepad, uint16_t(act[1] * 257 * force / 10), uint16_t(act[0] ? 0xFFFF * force / 10 : 0), 0);
        }
    }
    return p;
}

// SLY_SHOWN_FRAMES=<pasta>: grava os quadros que a janela mostra, pelo mesmo caminho do jogador (sem
// esperar a GPU, ao contrário de SLY_FRAMES). SLY_SHOWN_FROM=n pula os primeiros n, SLY_SHOWN_EVERY=n grava um a cada n; RGBA cru, L x A no nome.
void DumpShown(uint32_t w, uint32_t h)
{
    static const char* dir = std::getenv("SLY_SHOWN_FRAMES");
    if (!dir) return;
    static const int from = [] { const char* v = std::getenv("SLY_SHOWN_FROM"); return v ? std::atoi(v) : 0; }();
    static int n = 0;
    static const int every = [] { const char* v = std::getenv("SLY_SHOWN_EVERY"); return v ? std::max(1, std::atoi(v)) : 1; }();
    if (n++ < from || n % every) return;
    char path[512];
    std::snprintf(path, sizeof path, "%s/s%06d_%ux%u.raw", dir, n, w, h);
    if (FILE* f = std::fopen(path, "wb")) {
        std::fwrite(g_pixels.data(), 4, size_t(w) * h, f);
        std::fclose(f);
    }
}

// O SDL só desenha quando a apresentação direta não serve: dois donos na mesma janela não convivem.
bool OpenRenderer()
{
    if (g_renderer) return true;
    g_renderer = SDL_CreateRenderer(g_window, nullptr);
    if (!g_renderer) {
        static bool told = false;
        if (!told) std::fprintf(stderr, "[janela] sem renderizador: %s\n", SDL_GetError());
        told = true;
        return false;
    }
    if (!SDL_SetRenderVSync(g_renderer, 1))  // a imagem entra inteira no monitor; o jogo segue o próprio VBLANK
        std::fprintf(stderr, "[janela] sem VSync: %s\n", SDL_GetError());
    std::fprintf(stderr, "[janela] quadros pelo SDL (%s)\n", SDL_GetRendererName(g_renderer));
    return true;
}

// SLY_PRESENT=sdl desliga a direta; gravar ou conferir quadros precisa deles na CPU.
void TryDirect()
{
    g_directTried = true;
    const char* v = std::getenv("SLY_PRESENT");
    if ((v && std::string(v) == "sdl") || std::getenv("SLY_SHOWN_FRAMES") || std::getenv("SLY_DISPLAY_VERIFY")) return;
    g_direct = GsVkPresentOpen(SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (g_direct) std::fprintf(stderr, "[janela] quadros direto da placa (Vulkan)\n");
}

// Mostra o quadro mais novo. Sem quadro novo (nem `redraw`: janela mudou) não desenha nada e devolve false:
// nem sempre o VSync segura a apresentação, e repetir a mesma imagem sem limite ocupava a GPU à toa.
bool Present(bool redraw)
{
    if (g_gpuFrames && !g_directTried && !g_renderer) TryDirect();
    if (g_direct) {
        const int r = GsVkPresent(4.0f / 3.0f * g_portWideScale, redraw);
        if (r >= 0) return r > 0;
        g_direct = false;
    }
    uint32_t w = 0, h = 0;
    bool shown;
    bool fresh = false;
    if (g_gpuFrames) {
        uint32_t fw = 0, fh = 0;
        if (g_pixels.size() < GsDisplayMaxPixels()) g_pixels.resize(GsDisplayMaxPixels());
        if (GsDisplayFetch(g_pixels.data(), uint32_t(g_pixels.size()), &fw, &fh)) { g_gpuW = fw; g_gpuH = fh; fresh = true; DumpShown(fw, fh); }
        w = g_gpuW;
        h = g_gpuH;
        shown = w != 0;
    } else {
        std::lock_guard<std::mutex> l(g_lock);
        shown = g_sharedW != 0;
        fresh = g_sharedNew;
        if (shown && g_sharedNew) std::copy_n(g_shared.begin(), size_t(g_sharedW) * g_sharedH, g_pixels.begin());
        g_sharedNew = false;
        w = g_sharedW;
        h = g_sharedH;
    }
    if ((!fresh && !redraw) || !shown || !OpenRenderer()) return false;
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    SDL_RenderClear(g_renderer);
    if (shown) {
        if (int(w) != g_texW || int(h) != g_texH) {
            if (g_texture) SDL_DestroyTexture(g_texture);
            // RGBA8 em memória (R no byte 0) = ABGR8888 no SDL em máquina little-endian.
            g_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, int(w), int(h));
            // O renderizador por software do SDL lê fora da imagem ao reduzir com filtro linear (cai com 1280x896).
            const char* name = SDL_GetRendererName(g_renderer);
            const bool software = name && std::string(name) == "software";
            SDL_SetTextureScaleMode(g_texture, software ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
            g_texW = int(w);
            g_texH = int(h);
        }
        if (fresh) SDL_UpdateTexture(g_texture, nullptr, g_pixels.data(), int(w * 4));
        int ww = 0, wh = 0;
        SDL_GetRenderOutputSize(g_renderer, &ww, &wh);
        // 4:3 (ou a proporção de SLY_ASPECT) qualquer que seja a resolução do quadro (640x224 por campo, por exemplo).
        const float aspect = 4.0f / 3.0f * g_portWideScale;
        float dw = float(ww), dh = float(ww) / aspect;
        if (dh > float(wh)) { dh = float(wh); dw = float(wh) * aspect; }
        const SDL_FRect dst{(float(ww) - dw) / 2, (float(wh) - dh) / 2, dw, dh};
        SDL_RenderTexture(g_renderer, g_texture, nullptr, &dst);
    }
    SDL_RenderPresent(g_renderer);
    return true;
}

}  // namespace

namespace {

void WindowThread(std::string title, int scale)
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "[janela] SDL_Init falhou: %s\n", SDL_GetError());
        g_state = -1;
        return;
    }
    g_window = SDL_CreateWindow(title.c_str(), int(640 * scale * g_portWideScale), 480 * scale, SDL_WINDOW_RESIZABLE);
    if (!g_window) {
        std::fprintf(stderr, "[janela] não abriu: %s\n", SDL_GetError());
        g_state = -1;
        return;
    }
    if (int count = 0; const int wanted = PortVideoMonitor()) {
        if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
            if (wanted <= count) SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(displays[wanted - 1]), SDL_WINDOWPOS_CENTERED_DISPLAY(displays[wanted - 1]));
            SDL_free(displays);
        }
    }
    if (PortLauncherPlayed()) {
        // Entre uma janela e a outra o Windows passa a vez a outro programa, e só a devolve a quem recebeu a última tecla;
        // quem apertou Jogar no controle ficaria com o jogo atrás.
        SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
        SDL_RaiseWindow(g_window);
        SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "0");
    }
    std::fprintf(stderr, "[janela] aberta (%s)\n", SDL_GetCurrentVideoDriver());
    OpenFirstGamepad();
    g_state = 1;
    for (;;) {
        SDL_Event e;
        bool redraw = false;
        while (SDL_PollEvent(&e)) {
            if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) redraw = true;
            switch (e.type) {
            case SDL_EVENT_QUIT:
                std::fprintf(stderr, "[janela] fechada\n");
                PortStatsSave();
                std::_Exit(0);
            case SDL_EVENT_GAMEPAD_ADDED:
                OpenFirstGamepad();
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (g_gamepad && SDL_GetGamepadID(g_gamepad) == e.gdevice.which) {
                    SDL_CloseGamepad(g_gamepad);
                    g_gamepad = nullptr;
                    std::fprintf(stderr, "[janela] controle desconectado\n");
                    OpenFirstGamepad();
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
                    PortVideoNoteFullscreen(!PortVideoFullscreen());
                }
                if (e.key.scancode == SDL_SCANCODE_F12 && !e.key.repeat) PortPhotoTake();
                if (e.key.scancode == SDL_SCANCODE_F10 && !e.key.repeat) PortPhotoModeKey();
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (SDL_GetWindowRelativeMouseMode(g_window)) {
                    g_mouseX += e.motion.xrel;
                    g_mouseY -= e.motion.yrel;
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                g_wheel += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                g_mouseTaps |= MouseBit(e.button.button);
                break;
            default:
                break;
            }
        }
        if (g_fullscreen != PortVideoFullscreen()) {
            g_fullscreen = !g_fullscreen;
            SDL_SetWindowFullscreen(g_window, g_fullscreen);
        }
        if (g_fitAspect.exchange(false)) {
            redraw = true;
            int ww = 0, wh = 0;
            if (!(SDL_GetWindowFlags(g_window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) && SDL_GetWindowSize(g_window, &ww, &wh)) {
                // Mesma altura, sem passar da largura do monitor.
                SDL_Rect area;
                int width = int(float(wh) * 4.0f / 3.0f * g_portWideScale);
                if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(g_window), &area)) width = std::min(width, area.w);
                SDL_SetWindowSize(g_window, width, wh);
            }
        }
        PortHostPad pad = ReadPad();
        {
            std::lock_guard<std::mutex> l(g_lock);
            // Do mouse, soma o que o jogo ainda não leu.
            pad.mouseX = g_sharedPad.mouseX + g_mouseX;
            pad.mouseY = g_sharedPad.mouseY + g_mouseY;
            pad.wheel = g_sharedPad.wheel + g_wheel;
            g_sharedTaps |= g_mouseTaps;
            g_sharedPad = pad;
        }
        g_mouseX = g_mouseY = g_wheel = 0;
        g_mouseTaps = 0;
        if (!Present(redraw)) SDL_Delay(1);  // lê o controle a cada ~1 ms enquanto espera o próximo quadro
    }
}

}  // namespace

bool PortWindowOpen(const char* title, int scale)
{
    std::thread(WindowThread, std::string(title), std::max(1, scale)).detach();
    while (g_state == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return g_state == 1;
}

void PortWindowFrame(bool input)
{
    if (g_state != 1) return;
    uint32_t w = 0, h = 0;
    bool shown = false;
    if (GsRasterOnGpu()) {
        g_gpuFrames = true;
        GsDisplaySubmit();  // a thread da janela pega quando a GPU terminar
    } else {
        shown = GsReadDisplay(g_gameSide.data(), uint32_t(g_gameSide.size()), &w, &h);
        if (shown && PortPhotoWanted())
            PortPhotoSave(std::vector<uint32_t>(g_gameSide.begin(), g_gameSide.begin() + ptrdiff_t(size_t(w) * h)), w, h, 4.0f / 3.0f * g_portWideScale);
        if (const float power = PortVideoPower(); shown && power != 1.0f) {  // na GPU, gs_show.glsl
            uint32_t curve[256];
            for (int i = 0; i < 256; i++) curve[i] = uint32_t(std::pow(float(i) / 255.0f, power) * 255.0f + 0.5f);
            for (size_t i = 0; i < size_t(w) * h; i++) {
                const uint32_t p = g_gameSide[i];
                g_gameSide[i] = curve[p & 255] | curve[(p >> 8) & 255] << 8 | curve[(p >> 16) & 255] << 16 | 0xFF000000u;
            }
        }
    }
    uint8_t act[6];
    PortPadGetActuators(act);
    PortHostPad pad;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (shown) {
            std::copy_n(g_gameSide.begin(), size_t(w) * h, g_shared.begin());
            g_sharedW = w;
            g_sharedH = h;
            g_sharedNew = true;
        }
        g_sharedMotor[0] = act[0];
        g_sharedMotor[1] = act[1];
        pad = g_sharedPad;
        pad.mouseButtons |= g_sharedTaps;
        g_sharedPad.mouseX = g_sharedPad.mouseY = g_sharedPad.wheel = 0;
        g_sharedTaps = 0;
    }
    if (input) PortInputSubmit(pad);
}

bool PortWindowIsOpen() { return g_state == 1; }
void PortWindowFitAspect() { g_fitAspect = true; }
