// SlyCooperDefinitive — Modo Foto: o jogo para, a câmera fica livre e o que é da tela some (F10, ou os dois analógicos apertados).
// Compilado com o jogo; os textos, as cores e o arquivo da foto são de overlay.cpp. Os ganchos estão em PHOTO_EDITS (patches.py).
#define PORT_GAME_SIDE
#include "common.h"
#include "asm_functions.h"
#include "shapes.h"
#include "collider.h"
#include "world.h"
#include "camera.h"
#include "pad_record.h"
#include "game_clock.h"
#include "globals.h"
#include "element_stack.h"
#include "screen_element.h"
#include "screen_fade.h"
#include "world_load_request.h"
#include "functions/pad_input.h"
#include "functions/sound_system.h"
#include "port_mouse.h"
#include "port_overlay.h"

void SnapCameraFieldOfView(void* self, f32 fieldOfView);
void SetCameraPlacement(Camera* self, const Vec4* position, const Mat3* orientation);
void SetGameClockScale(f32 scale);
s32 AreMenusAndFadeClear(void);  // element_stack.cpp: nem menu, nem Binocucom, nem cena com legenda
extern PadRecord g_padRecord;
extern f32 g_timeScale;

static const f32 kReach = 3000.0f;  // até onde a câmera se afasta de onde estava
static const u32 kBothSticks = PAD_BUTTON_L3 | PAD_BUTTON_R3;

static struct {
    s32 active, item, help, voice;
    s32 look[3];
    f32 yaw, pitch, fov, repeat;
    f32 at[4];
    f32 firstYaw, firstPitch;
    Vec4 position, row0, row1, row2;  // a câmera do jogo
    f32 oldFov, oldGoal, oldSpeed, oldScale;
    World* world;
} g_photo __attribute__((aligned(16)));

extern "C" s32 PortPhotoModeActive(void) { return g_photo.active; }

static void Reset()
{
    for (s32 i = 0; i < 4; i++) g_photo.at[i] = ((const f32*)&g_photo.position)[i];
    g_photo.yaw = g_photo.firstYaw;
    g_photo.pitch = g_photo.firstPitch;
    g_photo.fov = g_photo.oldFov;
    g_photo.look[0] = g_photo.look[1] = g_photo.look[2] = 0;
}

static void Enter()
{
    Camera* cam = g_camera;
    g_photo.active = 1;
    g_photo.help = 1;
    g_photo.item = 0;
    g_photo.repeat = 0.0f;
    g_photo.world = g_currentWorld;
    g_photo.position = cam->position;
    g_photo.row0 = cam->rotation;
    g_photo.row1 = cam->rotationRow1;
    g_photo.row2 = cam->rotationRow2;
    g_photo.oldFov = cam->fieldOfView;
    g_photo.oldGoal = cam->fieldOfViewGoal;
    g_photo.oldSpeed = cam->fieldOfViewSpeed;
    g_photo.oldScale = g_timeScale;
    PortPhotoAngles((const f32*)&g_photo.row0, &g_photo.firstYaw, &g_photo.firstPitch);
    Reset();
    g_photo.voice = IsStreamVoiceLocked();
    if (g_photo.voice) PauseStreamVoice();
    SetGameClockScale(0.0f);
}

static void Leave()
{
    g_photo.active = 0;
    PortPhotoModeShow(0, 0, g_photo.look, 0);
    if (g_photo.voice) ResumeStreamVoice();
    if (g_photo.world != g_currentWorld) return;  // outra fase entrou: a câmera e o relógio já são dela
    Camera* cam = g_camera;
    cam->position = g_photo.position;
    cam->rotation = g_photo.row0;
    cam->rotationRow1 = g_photo.row1;
    cam->rotationRow2 = g_photo.row2;
    SnapCameraFieldOfView(cam, g_photo.oldFov);
    cam->fieldOfViewGoal = g_photo.oldGoal;
    cam->fieldOfViewSpeed = g_photo.oldSpeed;
    SetCameraPlacement(cam, &g_photo.position, NULL);
    SetGameClockScale(g_photo.oldScale);
}

static f32 Limit(f32 v, f32 low, f32 high) { return v < low ? low : v > high ? high : v; }

// Uma vez por quadro, no lugar de UpdateElementStack enquanto devolver 1.
extern "C" s32 PortPhotoModeStep(void)
{
    PadRecord* pad = &g_padRecord;
    const s32 key = PortPhotoModeAsked();
    const s32 both = (pad->buttons & kBothSticks) == kBothSticks && (pad->pressed & kBothSticks);
    if (!g_photo.active) {
        if (!key && !both) return 0;
        if (g_currentWorld == NULL || g_camera == NULL || g_elementStack.state != ELEMENT_STACK_PLAY || g_elementStack.count != 1 ||
            !AreMenusAndFadeClear() || g_screenFade.mode != 0 || g_gameClock.time < 0.5f || g_timeScale <= 0.0f) return 0;
        Enter();
        ClearPadPressedBits(pad, 0xFFFF);
    } else if (key || both || (pad->pressed & (PAD_BUTTON_CIRCLE | PAD_BUTTON_START)) || g_photo.world != g_currentWorld || g_worldLoadRequest.state != 0) {
        Leave();
        ClearPadPressedBits(pad, 0xFFFF);  // o Sly não ataca nem pula com o botão que fechou
        return 0;
    }
    PortMouseTick(PORT_MOUSE_PLAY);
    const f32 dt = g_gameClock.step;
    if (pad->pressed & PAD_BUTTON_CROSS) PortPhotoTake();
    if (pad->pressed & PAD_BUTTON_TRIANGLE) g_photo.help = !g_photo.help;
    if (pad->pressed & PAD_BUTTON_SQUARE) Reset();
    if (pad->pressed & PAD_BUTTON_UP) g_photo.item = (g_photo.item + 2) % 3;
    if (pad->pressed & PAD_BUTTON_DOWN) g_photo.item = (g_photo.item + 1) % 3;
    const s32 side = (pad->buttons & PAD_BUTTON_RIGHT ? 1 : 0) - (pad->buttons & PAD_BUTTON_LEFT ? 1 : 0);
    if (side == 0) g_photo.repeat = 0.0f;
    else if (g_photo.repeat <= 0.0f || (g_photo.repeat += dt) > 0.4f) {
        s32* value = &g_photo.look[g_photo.item];
        *value = *value + side > 10 ? 10 : *value + side < -10 ? -10 : *value + side;
        g_photo.repeat = g_photo.repeat <= 0.0f ? 0.001f : 0.32f;
    }

    // O zoom deixa o olhar mais lento, para enquadrar de perto.
    const f32 closer = g_photo.fov / 1.0f;
    g_photo.yaw -= pad->secondStickX * 1.8f * closer * dt + PortMouseTurn() * closer;
    g_photo.pitch = Limit(g_photo.pitch + pad->secondStickY * 1.4f * closer * dt + PortMouseTilt() * closer, -1.45f, 1.45f);
    const f32 zoom = (pad->buttons & PAD_BUTTON_L2 ? 1.0f : 0.0f) - (pad->buttons & PAD_BUTTON_R2 ? 1.0f : 0.0f);
    g_photo.fov = Limit(g_photo.fov * (1.0f + zoom * 0.9f * dt), 0.15f, 1.6f);
    union { Mat3 m; f32 f[3][4]; } axes __attribute__((aligned(16)));
    axes.f[0][3] = axes.f[1][3] = axes.f[2][3] = 0.0f;
    PortPhotoAxes(g_photo.yaw, g_photo.pitch, axes.f[0], axes.f[1], axes.f[2]);
    const f32 rise = (pad->buttons & PAD_BUTTON_R1 ? 1.0f : 0.0f) - (pad->buttons & PAD_BUTTON_L1 ? 1.0f : 0.0f);
    const f32* start = (const f32*)&g_photo.position;
    f32 away = 0.0f;
    for (s32 i = 0; i < 3; i++) {
        g_photo.at[i] += (axes.f[0][i] * pad->stickY - axes.f[1][i] * pad->stickX + (i == 2 ? rise : 0.0f)) * 500.0f * dt;
        away += (g_photo.at[i] - start[i]) * (g_photo.at[i] - start[i]);
    }
    if (away > kReach * kReach) {
        const f32 back = kReach / __builtin_sqrtf(away);
        for (s32 i = 0; i < 3; i++) g_photo.at[i] = start[i] + (g_photo.at[i] - start[i]) * back;
    }
    SnapCameraFieldOfView(g_camera, g_photo.fov);
    SetCameraPlacement(g_camera, (const Vec4*)g_photo.at, &axes.m);
    ClearPadPressedBits(pad, 0xFFFF);
    PortPhotoModeShow(1, g_photo.item, g_photo.look, g_photo.help);
    return 1;
}
