// Teste do mapeamento do controle do PC para o DualShock 2 (sem hardware): mapa padrão, gatilhos com
// pressão, analógicos (eixo Y invertido, zona morta), remapeamento por texto e ida e volta do arquivo.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "port_input.h"
#include "port_input_menu.h"
#include "port_key_hints.h"
#include "port_mouse.h"
#include "port_text.h"

#include <SDL3/SDL_scancode.h>
#include <cstring>

static int Check(bool ok, const char* what)
{
    if (!ok) std::fprintf(stderr, "falhou: %s\n", what);
    return ok ? 0 : 1;
}

int main()
{
    int fails = 0;
    const PortInputBindings def = PortInputDefaultBindings();
    PortHostPad pad;
    fails += Check(PortInputMap(pad, def).buttons == 0, "desconectado: repouso");
    pad.connected = true;
    pad.buttons = HOST_A | HOST_START | HOST_DPAD_UP;
    PortPadState s = PortInputMap(pad, def);
    fails += Check(s.buttons == (0x0040 | 0x0800 | 0x1000), "A=CROSS, START=START, cima=UP (bits PadButton)");
    fails += Check(s.pressure[6] == 0xFF && s.pressure[2] == 0xFF, "pressão cheia em CROSS e UP");
    pad.buttons = 0;
    pad.leftTrigger = 200;
    pad.rightTrigger = 10;
    s = PortInputMap(pad, def);
    fails += Check(s.buttons == 0x0001 && s.pressure[10] == 200, "LT acima do limiar = L2 com a pressão do gatilho");
    pad.leftTrigger = 0;
    pad.rightTrigger = 0;
    pad.leftX = 32767;
    pad.leftY = 32767;
    pad.rightX = 1000;  // dentro da zona morta
    s = PortInputMap(pad, def);
    fails += Check(s.axes[2] == 255 && s.axes[3] == 0, "esquerdo para direita e para cima: X=255, Y=0");
    fails += Check(s.axes[0] == 0x80 && s.axes[1] == 0x80, "direito na zona morta: centro");
    PortInputBindings b = def;
    std::string err;
    fails += Check(PortInputParseBindings("CROSS = B\nCIRCLE = A # trocados\nTRIGGER_THRESHOLD = 100\n", &b, &err),
                   "mapa por texto");
    pad = PortHostPad{};
    pad.connected = true;
    pad.buttons = HOST_B;
    pad.leftTrigger = 90;
    s = PortInputMap(pad, b);
    fails += Check(s.buttons == 0x0040, "B remapeado para CROSS; LT 90 abaixo do novo limiar");
    PortInputBindings round = PortInputDefaultBindings();
    fails += Check(PortInputParseBindings(PortInputFormatBindings(b), &round, &err) &&
                       round.source[6] == HOST_B && round.source[5] == HOST_A && round.triggerThreshold == 100,
                   "o arquivo gerado é lido de volta igual");
    fails += Check(!PortInputParseBindings("JUMP = A\n", &b, &err) && err.find("linha 1") != std::string::npos,
                   "botão desconhecido é erro com a linha");
    fails += Check(!PortInputParseBindings("CROSS = Z\n", &b, &err), "fonte desconhecida é erro");
    // Teclado: mapa próprio, que o do controle não muda.
    auto keys = [](std::initializer_list<int> list) {
        PortHostPad p;
        p.connected = true;
        for (int k : list) p.keys[k >> 5] |= 1u << (k & 31);
        return p;
    };
    s = PortInputMap(keys({SDL_SCANCODE_SPACE, SDL_SCANCODE_W, SDL_SCANCODE_1}), b);
    fails += Check(s.buttons == (0x0040 | 0x0001) && s.pressure[6] == 0xFF && s.pressure[10] == 0xFF, "Espaço = CROSS e 1 = L2, com pressão");
    fails += Check(s.axes[3] == 0 && s.axes[2] == 0x80, "W = analógico esquerdo para cima");
    fails += Check(PortInputMap(keys({SDL_SCANCODE_A, SDL_SCANCODE_D}), b).axes[2] == 0x80, "A e D juntos se anulam");
    PortInputBindings k = def;
    PortInputBindKey(&k, 6, SDL_SCANCODE_W);
    fails += Check(k.key[6] == SDL_SCANCODE_W && k.key[18] == SDL_SCANCODE_SPACE, "tecla já usada: troca");
    PortInputBindKey(&k, 11, SDL_SCANCODE_NONUSHASH);
    PortInputBindKey(&k, 5, SDL_SCANCODE_EQUALS);
    PortInputBindKey(&k, 4, SDL_SCANCODE_INTERNATIONAL1);
    fails += Check(PortInputMap(keys({SDL_SCANCODE_ESCAPE}), k).buttons == 0x0800, "Esc é sempre START");
    round = def;
    fails += Check(PortInputParseBindings(PortInputFormatBindings(k), &round, &err) && !std::memcmp(round.key, k.key, sizeof k.key), "teclas: ida e volta do arquivo");
    for (int i = 1; i < 232; i++) {
        PortInputBindings one = def, back = def;
        one.key[0] = i;
        if (!PortInputParseBindings(PortInputFormatBindings(one), &back, &err) || back.key[0] != i) fails += Check(false, ("tecla " + std::to_string(i)).c_str());
    }
    fails += Check(!PortInputParseBindings("KEY_CROSS = Banana\n", &round, &err), "tecla desconhecida é erro");

    // A espera do menu: o botão novo só vale depois de soltar tudo, e o jogo fica em repouso até o fim.
    auto label = [](int item, const char* want) { return std::string(PortInputItemLabel(item)) == want; };
    const int jump = PORT_INPUT_KEYS;
    fails += Check(!PortInputItemActivate(jump), "sem entrada do PC não espera");
    PortInputSubmit(keys({SDL_SCANCODE_SPACE}));
    fails += Check(!PortInputItemActivate(PORT_INPUT_PAD), "sem controle ligado não espera botão");
    fails += Check(PortInputItemActivate(jump) == 1 && label(jump, "Jump: Press a Key"), "espera a tecla");
    PortInputMenuChanged();  // o primeiro uso do teclado trocou os rótulos
    PortInputSubmit(keys({SDL_SCANCODE_SPACE}));
    fails += Check(!PortInputMenuChanged(), "o Espaço ainda apertado não conta");
    PortInputSubmit(keys({}));
    PortInputSubmit(keys({SDL_SCANCODE_F11}));
    fails += Check(!PortInputMenuChanged(), "F11 não pode ser usada");
    PortInputSubmit(keys({SDL_SCANCODE_LSHIFT}));
    fails += Check(PortInputMenuChanged() == 1 && PortInputMenuChanged() == 0, "mudou, avisado uma vez");
    fails += Check(PortInputItemActivate(jump) == 0, "ainda apertada: não recomeça");
    PortInputSubmit(keys({}));
    PortTextSetLanguage(1);
    fails += Check(label(jump, "Pular: Shift Esquerdo"), "em português");
    PortTextSetLanguage(0);
    PortInputItemActivate(jump);
    PortInputSubmit(keys({}));
    PortInputSubmit(keys({SDL_SCANCODE_ESCAPE}));
    PortInputSubmit(keys({}));
    fails += Check(label(jump, "Jump: Left Shift"), "Esc desiste");
    PortInputItemActivate(jump);
    for (int i = 0; i < 400; i++) PortInputSubmit(keys({}));
    fails += Check(PortInputMenuChanged() == 1 && label(jump, "Jump: Left Shift"), "sem tecla, desiste sozinho");
    PortHostPad gp;
    gp.connected = gp.gamepad = true;
    PortInputSubmit(gp);
    fails += Check(PortInputItemActivate(PORT_INPUT_PAD) == 1, "com controle, espera botão");
    PortInputSubmit(gp);
    gp.buttons = HOST_DPAD_UP;
    PortInputSubmit(gp);
    gp.buttons = 0;
    gp.rightTrigger = 200;
    PortInputSubmit(gp);
    gp.rightTrigger = 0;
    PortInputSubmit(gp);
    fails += Check(label(PORT_INPUT_PAD, "&2\xD8&. Jump: RT") && label(PORT_INPUT_PAD + 7, "R2 Next Gadget: A"), "gatilho no pulo; R2 fica com o A");
    PortInputItemActivate(PORT_INPUT_RESTORE_PAD);
    PortInputItemActivate(PORT_INPUT_RESTORE_KEYS);
    fails += Check(label(PORT_INPUT_PAD, "&2\xD8&. Jump: A") && label(jump, "&2\xD8&. Jump: Space"), "restaurar o padrão");
    // Mouse: arquivo, botões, roda, menu e movimento.
    PortInputBindings mb = def;
    mb.mouse = false; mb.mouseSensitivity = 9; mb.mouseInvertY = true; mb.mouseButton[2] = -1; mb.mouseButton[6] = 6;
    round = def;
    fails += Check(PortInputParseBindings(PortInputFormatBindings(mb), &round, &err) && !round.mouse && round.mouseSensitivity == 9 && round.mouseInvertY &&
                       !std::memcmp(round.mouseButton, mb.mouseButton, sizeof mb.mouseButton), "mouse: ida e volta do arquivo");
    fails += Check(!PortInputParseBindings("MOUSE_SENSITIVITY = 11\n", &round, &err) && !PortInputParseBindings("MOUSE_LEFT = PULO\n", &round, &err), "mouse: valores errados");
    auto step = [](uint8_t buttons, float x, float y, float wheel) {
        PortHostPad p;
        p.mouseButtons = buttons; p.mouseX = x; p.mouseY = y; p.wheel = wheel;
        PortPadState st{};
        PortMouseStep(p, &st);
        return st.buttons;
    };
    PortMouseTick(PORT_MOUSE_PLAY);
    fails += Check(step(1, 0, 0, 0) == 0x0080 && step(3, 0, 0, 0) == (0x0080 | 0x0020), "esquerdo = SQUARE, direito = CIRCLE");
    PortMouseTick(PORT_MOUSE_MENU);
    fails += Check(step(1, 0, 0, 0) == 0x0080, "o clique guarda o botão até soltar");
    step(0, 0, 0, 0);
    fails += Check(step(1, 0, 0, 0) == 0x0040, "no menu, esquerdo = CROSS");
    step(0, 0, 0, 0);
    PortMouseSetClickable(0);
    fails += Check(step(1, 0, 0, 0) == 0, "fora dos itens o clique não vale");
    PortMouseSetClickable(1);
    step(0, 0, 0, 0);
    PortMouseTick(PORT_MOUSE_PLAY);
    int presses = 0;
    for (int i = 0, last = 0; i < 40; i++) {
        const int now = step(0, 0, 0, i == 0 ? 2.0f : 0.0f) & 1;
        presses += now && !last;
        last = now;
    }
    fails += Check(presses == 2, "dois dentes da roda = dois apertos de L2");
    PortMouseTick(PORT_MOUSE_PLAY);
    step(0, 100, 50, 0);
    step(0, 100, 50, 0);
    PortMouseTick(PORT_MOUSE_PLAY);
    fails += Check(PortMouseTurn() > 0.43f && PortMouseTurn() < 0.45f && PortMouseTilt() > 0.21f, "o quadro recebe a soma do movimento");
    PortMouseTick(PORT_MOUSE_PLAY);
    fails += Check(PortMouseTurn() == 0, "e uma vez só");
    float sx = 0, sy = 0, sm = 0;
    PortMouseAimStick(&sx, &sy, &sm);
    fails += Check(sm == 0, "sem o botão não atira");
    step(1, 0, 0, 0);
    PortMouseAimStick(&sx, &sy, &sm);
    fails += Check(sm == 1 && sx > 0.89f && sy > 0.44f, "com o botão, atira para onde o mouse foi");
    // Conversa no Binocucom: a cabeça vai com o mouse, para na borda e volta ao centro com ele parado.
    float hx = 0, hy = 0;
    for (int i = 0; i < 100; i++) { step(0, 0, 0, 0); PortMouseTick(PORT_MOUSE_PLAY); }
    PortMouseHead(&hx, &hy);
    fails += Check(hx > -0.01f && hx < 0.01f && hy > -0.01f && hy < 0.01f, "mouse parado: cabeça no centro");
    step(0, 60, -30, 0);
    PortMouseTick(PORT_MOUSE_PLAY);
    PortMouseHead(&hx, &hy);
    fails += Check(hx > 0.2f && hx < 0.9f && hy < -0.1f && hy > -0.5f, "a cabeça segue o mouse");
    for (int i = 0; i < 20; i++) { step(0, 60, 0, 0); PortMouseTick(PORT_MOUSE_PLAY); }
    PortMouseHead(&hx, &hy);
    fails += Check(hx > 0.9f && hx < 1.001f, "e para no fim do curso");
    step(0, 0, 0, 0);
    fails += Check(label(PORT_INPUT_MOUSE + 3, "Left Button: &2\xD3&. Cane") && PortInputItemStep(PORT_INPUT_MOUSE + 3, -1) && label(PORT_INPUT_MOUSE + 3, "Left Button: &2\xD8&. Jump"), "troca do botão pelo menu");
    PortInputItemActivate(PORT_INPUT_MOUSE);
    fails += Check(label(PORT_INPUT_MOUSE, "Mouse: Off") && step(1, 0, 0, 0) == 0, "desligado");
    PortMouseTick(PORT_MOUSE_MENU);
    PortMouseSetClickable(1);
    step(0, 0, 0, 0);
    fails += Check(step(1, 0, 0, 0) == 0x0040, "desligado, o menu ainda aceita cliques");
    step(0, 0, 0, 0);
    PortInputItemActivate(PORT_INPUT_RESTORE_MOUSE);
    fails += Check(label(PORT_INPUT_MOUSE, "Mouse: On") && label(PORT_INPUT_MOUSE + 3, "Left Button: &2\xD3&. Cane"), "restaurar o mouse");
    // Binocucom: o giro começa e termina macio, sem voltar para trás, e a mira se inclina junto e volta ao centro.
    {
        for (int i = 0; i < 60; i++) { step(0, 0, 0, 0); PortMouseTick(PORT_MOUSE_PLAY); }
        float last = 0, jump = 0, least = 0, most = 0, sum = 0, leanX = 0, leanY = 0, leanMost = 0;
        for (int i = 0; i < 120; i++) {
            step(0, i < 30 ? 20.0f : 0.0f, 0, 0);
            PortMouseTick(PORT_MOUSE_PLAY);
            const float turn = PortMouseLookTurn();
            jump = std::max(jump, std::fabs(turn - last));
            least = std::min(least, turn);
            most = std::max(most, turn);
            sum += turn;
            last = turn;
            PortMouseLookLean(&leanX, &leanY);
            leanMost = std::max(leanMost, leanX);
        }
        const float whole = 20 * 0.0022f;
        fails += Check(jump < whole * 0.2f && least >= 0 && most < whole * 1.01f && std::fabs(sum - 30 * whole) < 0.001f, "o giro do Binocucom é macio e completo");
        fails += Check(leanMost > 0.9f && leanX == 0 && leanY == 0, "a mira se inclina com o giro e volta");
    }
    // Binocucom: a roda move o zoom aos poucos (é a velocidade que toca o som) e para no lugar certo; o giro não perde movimento.
    constexpr float dt = 1.0f / 60;
    float zoom = 0, fastest = 0, turned = 0;
    int zooming = 0;
    PortMouseTick(PORT_MOUSE_PLAY);
    PortMouseZoomSpeed(zoom, 2, dt);
    for (int i = 0; i < 90; i++) {
        step(0, i == 0 ? 100.0f : 0.0f, 0, i == 0 ? 2.0f : 0.0f);
        PortMouseTick(PORT_MOUSE_PLAY);
        const float speed = PortMouseZoomSpeed(zoom, 2, dt);
        zoom += speed * dt;
        turned += PortMouseLookTurn();
        fastest = speed > fastest ? speed : fastest;
        zooming += speed != 0;
    }
    fails += Check(zoom > 0.199f && zoom < 0.201f && zooming > 15 && zooming < 45 && fastest < 2.001f, "dois dentes: zoom de 0,2, suave, e para");
    fails += Check(turned > 0.219f && turned < 0.221f, "o giro amaciado soma o mesmo");
    zoom = 0.95f;
    for (int i = 0; i < 90; i++) {
        step(0, 0, 0, i == 0 ? 4.0f : 0.0f);
        PortMouseTick(PORT_MOUSE_PLAY);
        zoom += PortMouseZoomSpeed(zoom, 1, dt) * dt;
    }
    fails += Check(zoom > 0.999f && zoom < 1.001f && PortMouseZoomSpeed(zoom, 1, dt) == 0, "no fim do curso para, e o som também");
    // Andar devagar: só com a tecla e uma direção do teclado, e nunca nos menus.
    PortInputSubmit(keys({SDL_SCANCODE_LSHIFT, SDL_SCANCODE_W}));
    fails += Check(PortWalkScale() < 0.5f, "Shift e W: devagar");
    PortMouseTick(PORT_MOUSE_MENU);
    fails += Check(PortWalkScale() == 1, "no menu, normal");
    PortMouseTick(PORT_MOUSE_PLAY);
    PortInputSubmit(keys({SDL_SCANCODE_W}));
    fails += Check(PortWalkScale() == 1, "sem o Shift, normal");
    PortInputSubmit(keys({}));
    round = def;
    fails += Check(PortInputParseBindings("KEY_CROSS = Left Shift\n", &round, &err) && round.key[6] == SDL_SCANCODE_LSHIFT && round.key[PORT_KEY_WALK] == 0,
                   "arquivo antigo com o Shift no pulo: fica no pulo");
    fails += Check(label(PORT_INPUT_WALK, "Sneak (hold): Left Shift"), "a linha do menu");
    PortInputItemActivate(PORT_INPUT_WALK);
    PortInputSubmit(keys({}));
    PortInputSubmit(keys({SDL_SCANCODE_LCTRL}));
    PortInputSubmit(keys({}));
    fails += Check(label(PORT_INPUT_WALK, "Sneak (hold): Left Ctrl"), "troca da tecla");
    PortInputItemActivate(PORT_INPUT_RESTORE_KEYS);
    // Dicas: o símbolo segue o último aparelho usado e o mapa.
    auto advance = [](int) { return 17.0f; };
    auto drawn = [&](int key) { const PortKeyDrawing* d = PortKeyGlyph(key, advance); return d ? d->letterCount : -1; };
    PortHostPad still;
    still.connected = still.gamepad = true;
    PortMouseTick(PORT_MOUSE_PLAY);
    PortHostPad used = still;
    used.buttons = HOST_A;
    PortInputSubmit(used);
    fails += Check(!PortInputHintState().keys && drawn('X') == -1 && drawn('s') == 5, "no controle, os botões do jogo");
    fails += Check(PortKeyPlainGlyph('X' | 0x80) == 'X' && PortKeyPlainGlyph('M') == ')', "letras que a fonte do jogo tem");
    used = still;
    used.mouseX = 20;
    PortInputSubmit(used);
    fails += Check(!PortInputHintState().keys, "um esbarrão no mouse não troca");
    PortInputSubmit(used); PortInputSubmit(used); PortInputSubmit(used);
    fails += Check(PortInputHintState().keys, "mexer o mouse troca");
    fails += Check(drawn('X') == 5 && drawn('S') == 0 && drawn('L') == 1 && drawn('(') == 4 && drawn(')') == 0 && drawn('X' | 0x80) == -1 && drawn('a') == -1,
                   "Espaço, botão do mouse, Q, WASD, mouse; o botão pedido do PS2 e o ícone de salvamento ficam");
    PortMouseTick(PORT_MOUSE_MENU);
    fails += Check(drawn('S') == 1, "nos menus, a tecla");
    PortMouseTick(PORT_MOUSE_PLAY);
    PortInputItemActivate(PORT_INPUT_MOUSE);
    fails += Check(drawn('S') == 1 && drawn(')') == 4 && PortKeyBinocucomGlyph('(') == '(', "sem o mouse, as teclas");
    PortInputItemActivate(PORT_INPUT_MOUSE);
    fails += Check(PortKeyBinocucomGlyph('(') == 'm' && PortKeyBinocucomGlyph(')') == 'w', "Binocucom");
    fails += Check(std::string(PortText("Press START button for New Game")) == "Press &2s&. for New Game", "fala trocada em inglês");
    PortTextSetLanguage(1);
    fails += Check(std::string(PortText("Press SELECT button for Menu")) == "Aperte &2e&. para o Menu" && drawn('X') == 6, "e em português");
    used = still;
    used.leftY = 32767;
    PortInputSubmit(used);
    fails += Check(!PortInputHintState().keys && std::string(PortText("Press SELECT button for Menu")) == "Aperte SELECT para o Menu", "o analógico volta aos botões");
    PortTextSetLanguage(0);
    if (!fails) std::puts("input_host: ok");
    return fails ? 1 : 0;
}
