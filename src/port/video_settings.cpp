// SlyCooperDefinitive — configurações de vídeo do PC: resolução interna, formato da tela, texturas HD e tela
// cheia. Mudam com o jogo aberto (página "Video" do menu Options) e ficam em video.ini, ao lado do executável.
//
// Ordem: variável de ambiente (SLY_SCALE, SLY_ASPECT), depois o arquivo, depois o padrão (1280x896, 16:9,
// texturas ligadas, janela). Os roteiros de teste (SLY_INPUT, SLY_LEVEL) não leem nem gravam o arquivo, e neles
// a tela é 4:3, para as imagens não dependerem do que o jogador escolheu. SLY_VIDEO_INI=<arquivo> usa outro.
#include "port_video.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "port_audio.h"
#include "port_gs_raster.h"
#include "port_gs_textures.h"
#include "port_gs_vulkan.h"
#include "port_text.h"
#include "port_window.h"

float g_portWideScale = 1.0f;

namespace {

struct Scale { int x, y; };
constexpr Scale kScales[] = {{1, 1}, {1, 2}, {2, 4}, {3, 5}, {4, 4}};
const char* g_scaleLabels[] = {"Resolution: 640x224", "Resolution: 640x448", "Resolution: 1280x896", "Resolution: 1920x1120", "Resolution: 2560x896"};

struct Aspect { const char* text; float w, h; };
constexpr Aspect kAspects[] = {{"4:3", 4, 3}, {"16:10", 16, 10}, {"16:9", 16, 9}, {"21:9", 21, 9}, {"32:9", 32, 9}};
const char* g_aspectLabels[] = {"Screen: 4:3", "Screen: 16:10", "Screen: 16:9", "Screen: 21:9", "Screen: 32:9"};

const char* g_textureLabels[] = {"4K Textures: On", "4K Textures: Off", "4K Textures: Not Found"};
const char* g_smoothLabels[] = {"Smooth Edges: On", "Smooth Edges: Off"};
const char* g_languageLabels[] = {"Language: English", "Idioma: Portugu\xEAs"};
const char* g_fullscreenLabels[] = {"Full Screen: On", "Full Screen: Off"};

const char* g_trailLabels[] = {"Motion Trail: On", "Motion Trail: Off"};
const char* g_fpsLabels[] = {"Show FPS: On", "Show FPS: Off"};
// De 0 a 10. No brilho, 5 é a imagem do jogo; nos volumes, 10 é o do jogo.
constexpr int kLevels = 11;
const char* g_brightnessLabels[] = {"Brightness: 0", "Brightness: 1", "Brightness: 2", "Brightness: 3", "Brightness: 4", "Brightness: 5", "Brightness: 6", "Brightness: 7", "Brightness: 8", "Brightness: 9", "Brightness: 10"};
const char* g_volumeLabels[PORT_VOLUME_COUNT][kLevels] = {
    {"Music Volume: 0", "Music Volume: 1", "Music Volume: 2", "Music Volume: 3", "Music Volume: 4", "Music Volume: 5", "Music Volume: 6", "Music Volume: 7", "Music Volume: 8", "Music Volume: 9", "Music Volume: 10"},
    {"Effects Volume: 0", "Effects Volume: 1", "Effects Volume: 2", "Effects Volume: 3", "Effects Volume: 4", "Effects Volume: 5", "Effects Volume: 6", "Effects Volume: 7", "Effects Volume: 8", "Effects Volume: 9", "Effects Volume: 10"},
    {"Voice Volume: 0", "Voice Volume: 1", "Voice Volume: 2", "Voice Volume: 3", "Voice Volume: 4", "Voice Volume: 5", "Voice Volume: 6", "Voice Volume: 7", "Voice Volume: 8", "Voice Volume: 9", "Voice Volume: 10"}};
const char* g_sharpLabels[] = {"Sharpness: 0", "Sharpness: 1", "Sharpness: 2", "Sharpness: 3", "Sharpness: 4", "Sharpness: 5", "Sharpness: 6", "Sharpness: 7", "Sharpness: 8", "Sharpness: 9", "Sharpness: 10"};
const char* g_crtLabels[] = {"CRT Filter: On", "CRT Filter: Off"};
const char* g_clearLabels[] = {"Clear Sound: On", "Clear Sound: Off"};
bool g_clear = false;
std::atomic<bool> g_trail{true}, g_showFps{false}, g_crt{false};
std::atomic<int> g_brightness{5}, g_sharpness{0}, g_monitor{0};
std::atomic<float> g_look[3];
int g_volume[PORT_VOLUME_COUNT] = {10, 10, 10};
std::atomic<uint32_t> g_framesDrawn{0};

void SetVolume(int kind, int level)
{
    g_volume[kind] = std::clamp(level, 0, kLevels - 1);
    const float v = float(g_volume[kind]) / float(kLevels - 1);
    SndSetUserVolume(kind, v * v);  // o ouvido não é linear
}

void SetClear(bool on)
{
    g_clear = on;
    SndSetClear(on);
}

struct Preset { Scale scale; bool textures, movies, smooth; };
constexpr Preset kPresets[] = {{{1, 2}, false, false, false}, {{2, 4}, true, true, true}, {{3, 5}, true, true, true}, {{1, 2}, false, false, false}};
constexpr int kPs2Preset = 3;  // a do PC fraco em 4:3, com o rastro e sem retoque nenhum; o filtro CRT fica à escolha

std::string g_file;  // vazio: não lê nem grava
std::mutex g_fileLock;
std::atomic<bool> g_fullscreen{false};
bool g_firstTime = false, g_goldMoon = true;
bool g_launcher = true;     // abrir pelo launcher
std::atomic<bool> g_movies{true};
bool g_beforeGame = false;  // no launcher: ainda não se sabe o que a placa aceita, e tudo pode ser escolhido

bool CanScale() { return g_beforeGame || GsRasterOnGpu(); }
bool HaveTextures()
{
    if (!g_beforeGame) return GsVkTexturesReady();
    const char* v = std::getenv("SLY_TEXTURES");  // launch.cpp já procurou a pasta
    return v && *v;
}

float WideOf(float w, float h) { return std::clamp(w / h * 3.0f / 4.0f, 1.0f, 32.0f / 9.0f * 3.0f / 4.0f); }

// A opção mais próxima do valor de agora (uma variável de ambiente pode pedir um que não está na lista).
int AspectIndex()
{
    int best = 0;
    for (int i = 1; i < int(std::size(kAspects)); i++)
        if (std::abs(WideOf(kAspects[i].w, kAspects[i].h) - g_portWideScale) < std::abs(WideOf(kAspects[best].w, kAspects[best].h) - g_portWideScale)) best = i;
    return best;
}

int ScaleIndex()
{
    if (!CanScale()) return 0;
    int x = 1, y = 1, best = 0;
    GsVkWantedScale(&x, &y);
    for (int i = 0; i < int(std::size(kScales)); i++)
        if (kScales[i].x <= x && kScales[i].y <= y) best = i;
    return best;
}

bool ParseAspect(const char* text)
{
    float w = 0, h = 0;
    if (std::sscanf(text, "%f:%f", &w, &h) != 2 || !(w > 0) || !(h > 0)) return false;
    g_portWideScale = WideOf(w, h);
    return true;
}

void Load()
{
    FILE* f = std::fopen(g_file.c_str(), "r");
    g_firstTime = !f;
    if (!f) return;
    char line[128];
    while (std::fgets(line, sizeof line, f)) {
        char value[64];
        int x = 0, y = 0;
        if (std::sscanf(line, "scale=%dx%d", &x, &y) == 2) GsVkRequestScale(x, y);
        else if (std::sscanf(line, "aspect=%63s", value) == 1) ParseAspect(value);
        else if (std::sscanf(line, "hd_textures=%d", &x) == 1) GsTexturesShow(x != 0);
        else if (std::sscanf(line, "fullscreen=%d", &x) == 1) g_fullscreen = x != 0;
        else if (std::sscanf(line, "hd_videos=%d", &x) == 1) g_movies = x != 0;
        else if (std::sscanf(line, "first_time=%d", &x) == 1) g_firstTime = x != 0;
        else if (std::sscanf(line, "gold_moon=%d", &x) == 1) g_goldMoon = x != 0;
        else if (std::sscanf(line, "launcher=%d", &x) == 1) g_launcher = x != 0;
        else if (std::sscanf(line, "smooth_edges=%d", &x) == 1) GsVkSetSmooth(x != 0);
        else if (std::sscanf(line, "motion_trail=%d", &x) == 1) g_trail = x != 0;
        else if (std::sscanf(line, "brightness=%d", &x) == 1) g_brightness = std::clamp(x, 0, kLevels - 1);
        else if (std::sscanf(line, "sharpness=%d", &x) == 1) g_sharpness = std::clamp(x, 0, kLevels - 1);
        else if (std::sscanf(line, "crt_filter=%d", &x) == 1) g_crt = x != 0;
        else if (std::sscanf(line, "monitor=%d", &x) == 1) g_monitor = std::max(x, 0);
        else if (std::sscanf(line, "show_fps=%d", &x) == 1) g_showFps = x != 0;
        else if (std::sscanf(line, "music_volume=%d", &x) == 1) SetVolume(PORT_VOLUME_MUSIC, x);
        else if (std::sscanf(line, "effects_volume=%d", &x) == 1) SetVolume(PORT_VOLUME_EFFECTS, x);
        else if (std::sscanf(line, "voice_volume=%d", &x) == 1) SetVolume(PORT_VOLUME_VOICES, x);
        else if (std::sscanf(line, "clear_sound=%d", &x) == 1) SetClear(x != 0);
        else if (std::sscanf(line, "language=%63s", value) == 1) PortTextSetLanguage(!std::strcmp(value, "pt") ? 1 : 0);
    }
    std::fclose(f);
}

void Save()
{
    if (g_file.empty()) return;
    std::lock_guard<std::mutex> l(g_fileLock);
    FILE* f = std::fopen(g_file.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "[video] não gravou %s\n", g_file.c_str());
        return;
    }
    int x = 0, y = 0;
    GsVkWantedScale(&x, &y);
    std::fprintf(f, "# SlyCooperDefinitive: escolhas do menu Options > Video\nscale=%dx%d\naspect=%s\nhd_textures=%d\nfullscreen=%d\nsmooth_edges=%d\nlanguage=%s\nlauncher=%d\nhd_videos=%d\n", x, y,
                 kAspects[AspectIndex()].text, GsTexturesShown() ? 1 : 0, g_fullscreen ? 1 : 0, GsVkSmooth() ? 1 : 0, PortTextLanguage() ? "pt" : "en", g_launcher ? 1 : 0, g_movies ? 1 : 0);
    std::fprintf(f, "motion_trail=%d\nbrightness=%d\nshow_fps=%d\nmusic_volume=%d\neffects_volume=%d\nvoice_volume=%d\n", g_trail ? 1 : 0, g_brightness.load(), g_showFps ? 1 : 0,
                 g_volume[PORT_VOLUME_MUSIC], g_volume[PORT_VOLUME_EFFECTS], g_volume[PORT_VOLUME_VOICES]);
    std::fprintf(f, "sharpness=%d\ncrt_filter=%d\nmonitor=%d\ngold_moon=%d\nfirst_time=%d\nclear_sound=%d\n", g_sharpness.load(), g_crt ? 1 : 0, g_monitor.load(), g_goldMoon ? 1 : 0, g_firstTime ? 1 : 0, g_clear ? 1 : 0);
    std::fclose(f);
}

}  // namespace

void PortVideoInit(const char* exeDir)
{
    auto set = [](const char* name) { const char* v = std::getenv(name); return v && *v; };
    if (set("SLY_VIDEO_INI")) g_file = std::getenv("SLY_VIDEO_INI");
    else if (!set("SLY_INPUT") && !set("SLY_LEVEL")) g_file = std::string(exeDir) + "/video.ini";
    if (!g_file.empty()) {
        g_portWideScale = WideOf(16, 9);
        PortTextSetLanguage(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE);  // até o jogador escolher
        SetClear(true);
        Load();
    }
    if (const char* v = std::getenv("SLY_SCALE"); v && *v) {
        int x = 0, y = 0;
        if (std::sscanf(v, "%dx%d", &x, &y) != 2 || !GsVkRequestScale(x, y))
            std::fprintf(stderr, "[vulkan] SLY_SCALE=%s ignorado (use LxA, de 1 a 5 cada e até 16 no produto; ex.: 2x4)\n", v);
    }
    if (const char* v = std::getenv("SLY_LANG"); v && *v) PortTextSetLanguage(!std::strcmp(v, "pt"));
    if (const char* v = std::getenv("SLY_SMOOTH"); v && *v) GsVkSetSmooth(*v != '0');
    // SLY_ASPECT=16:9 (ou outra proporção, de 4:3 a 32:9): mais cenário dos lados, sem esticar.
    if (const char* v = std::getenv("SLY_ASPECT"); v && *v && !ParseAspect(v))
        std::fprintf(stderr, "SLY_ASPECT: use largura:altura, por exemplo 16:9 (recebi \"%s\")\n", v);
}

void PortVideoBeforeGame(bool on) { g_beforeGame = on; }
bool PortVideoMovies() { return g_movies; }
void PortVideoSetMovies(bool on)
{
    g_movies = on;
    Save();
}
bool PortVideoLauncher() { return g_launcher; }
void PortVideoSetLauncher(bool on)
{
    g_launcher = on;
    Save();
}

bool PortVideoFirstTime() { return g_firstTime; }
void PortVideoFirstTimeDone() { g_firstTime = false; Save(); }
bool PortVideoGoldMoon() { return g_goldMoon; }
void PortVideoSetGoldMoon(bool on) { g_goldMoon = on; Save(); }

int PortVideoFrameBlend(void)
{
    g_framesDrawn++;
    return g_trail ? 0x30 : 0;
}

float PortVideoPower() { return std::exp2(float(5 - g_brightness) * 0.14f); }

int PortVideoFps()  // de uma thread só, a que envia o quadro
{
    using Clock = std::chrono::steady_clock;
    static Clock::time_point since = Clock::now();
    static uint32_t before = 0;
    static int fps = 0;
    const auto now = Clock::now();
    const double seconds = std::chrono::duration<double>(now - since).count();
    if (seconds >= 0.5) {
        const uint32_t drawn = g_framesDrawn;
        fps = int(double(drawn - before) / seconds + 0.5);
        before = drawn;
        since = now;
    }
    return g_showFps ? fps : 0;
}

void PortVideoPhotoLook(float brightness, float contrast, float saturation)
{
    g_look[0] = brightness;
    g_look[1] = contrast;
    g_look[2] = saturation;
}

PortFinish PortVideoFinish()
{
    PortFinish f;
    f.sharpness = float(g_sharpness) / float(kLevels - 1);
    f.brightness = g_look[0];
    f.contrast = g_look[1];
    f.saturation = g_look[2];
    f.crt = g_crt ? 1.0f : 0.0f;
    return f;
}

int PortVideoMonitor() { return g_monitor; }
void PortVideoSetMonitor(int monitor)
{
    g_monitor = std::max(monitor, 0);
    Save();
}

void PortVideoRestoreAll()
{
    GsVkRequestScale(2, 4);
    GsTexturesShow(true);
    GsVkSetSmooth(true);
    g_portWideScale = WideOf(16, 9);
    g_movies = g_trail = g_launcher = g_goldMoon = true;
    g_fullscreen = g_showFps = g_crt = false;
    g_brightness = 5;
    g_sharpness = g_monitor = 0;
    for (int kind = 0; kind < PORT_VOLUME_COUNT; kind++) SetVolume(kind, kLevels - 1);
    SetClear(true);
    Save();  // o idioma fica: quem o trocou não quer ler o menu em outro
}

static bool Ps2Look() { return AspectIndex() == 0 && g_trail && g_brightness == 5 && g_sharpness == 0 && !g_clear; }

int PortVideoPreset()
{
    int x = 0, y = 0;
    GsVkWantedScale(&x, &y);
    if (Ps2Look() && x == 1 && y == 2 && !GsTexturesShown() && !g_movies && !GsVkSmooth()) return kPs2Preset;
    for (int i = 0; i < int(std::size(kPresets)); i++) {
        const Preset& p = kPresets[i];
        if (p.scale.x == x && p.scale.y == y && p.textures == GsTexturesShown() && p.movies == g_movies && p.smooth == GsVkSmooth()) return i;
    }
    return -1;
}
void PortVideoSetPreset(int preset)
{
    const Preset& p = kPresets[std::clamp(preset, 0, int(std::size(kPresets)) - 1)];
    if (preset == kPs2Preset) {
        g_portWideScale = WideOf(4, 3);
        g_trail = true;
        g_brightness = 5;
        g_sharpness = 0;
        SetClear(false);
    } else if (PortVideoPreset() == kPs2Preset) {
        g_portWideScale = WideOf(16, 9);
        g_crt = false;
        SetClear(true);
    }
    GsVkRequestScale(p.scale.x, p.scale.y);
    GsTexturesShow(p.textures);
    GsVkSetSmooth(p.smooth);
    g_movies = p.movies;
    Save();
}

bool PortVideoFullscreen() { return g_fullscreen; }

void PortVideoNoteFullscreen(bool on)
{
    g_fullscreen = on;
    Save();
}

const char** PortVideoLabels(int item, int* count)
{
    switch (item) {
    case PORT_VIDEO_RESOLUTION: *count = int(std::size(g_scaleLabels)); return g_scaleLabels;
    case PORT_VIDEO_SCREEN: *count = int(std::size(g_aspectLabels)); return g_aspectLabels;
    case PORT_VIDEO_TEXTURES: *count = int(std::size(g_textureLabels)); return g_textureLabels;
    case PORT_VIDEO_SMOOTH: *count = int(std::size(g_smoothLabels)); return g_smoothLabels;
    case PORT_VIDEO_LANGUAGE: *count = int(std::size(g_languageLabels)); return g_languageLabels;
    case PORT_VIDEO_TRAIL: *count = int(std::size(g_trailLabels)); return g_trailLabels;
    case PORT_VIDEO_BRIGHTNESS: *count = kLevels; return g_brightnessLabels;
    case PORT_VIDEO_SHARPNESS: *count = kLevels; return g_sharpLabels;
    case PORT_VIDEO_CRT: *count = int(std::size(g_crtLabels)); return g_crtLabels;
    case PORT_VIDEO_CLEAR_SOUND: *count = int(std::size(g_clearLabels)); return g_clearLabels;
    case PORT_VIDEO_FPS: *count = int(std::size(g_fpsLabels)); return g_fpsLabels;
    case PORT_VIDEO_MUSIC: case PORT_VIDEO_EFFECTS: case PORT_VIDEO_VOICES: *count = kLevels; return g_volumeLabels[item - PORT_VIDEO_MUSIC];
    default: *count = int(std::size(g_fullscreenLabels)); return g_fullscreenLabels;
    }
}

const char* PortVideoLabel(int item)
{
    switch (item) {
    case PORT_VIDEO_RESOLUTION: return g_scaleLabels[ScaleIndex()];
    case PORT_VIDEO_SCREEN: return g_aspectLabels[AspectIndex()];
    case PORT_VIDEO_TEXTURES: return g_textureLabels[!HaveTextures() ? 2 : GsTexturesShown() ? 0 : 1];
    case PORT_VIDEO_SMOOTH: return g_smoothLabels[GsVkSmooth() ? 0 : 1];
    case PORT_VIDEO_LANGUAGE: return g_languageLabels[PortTextLanguage()];
    case PORT_VIDEO_TRAIL: return g_trailLabels[g_trail ? 0 : 1];
    case PORT_VIDEO_BRIGHTNESS: return g_brightnessLabels[g_brightness];
    case PORT_VIDEO_SHARPNESS: return g_sharpLabels[g_sharpness];
    case PORT_VIDEO_CRT: return g_crtLabels[g_crt ? 0 : 1];
    case PORT_VIDEO_CLEAR_SOUND: return g_clearLabels[g_clear ? 0 : 1];
    case PORT_VIDEO_FPS: return g_fpsLabels[g_showFps ? 0 : 1];
    case PORT_VIDEO_MUSIC: case PORT_VIDEO_EFFECTS: case PORT_VIDEO_VOICES: return g_volumeLabels[item - PORT_VIDEO_MUSIC][g_volume[item - PORT_VIDEO_MUSIC]];
    default: return g_fullscreenLabels[g_fullscreen ? 0 : 1];
    }
}

int PortVideoStep(int item, int step)
{
    auto next = [step](int i, int n) { return (i + step + n) % n; };
    switch (item) {
    case PORT_VIDEO_RESOLUTION: {
        if (!CanScale()) return 0;
        const Scale s = kScales[next(ScaleIndex(), int(std::size(kScales)))];
        GsVkRequestScale(s.x, s.y);  // a thread do GS troca no próximo quadro
        break;
    }
    case PORT_VIDEO_SCREEN: {
        const Aspect& a = kAspects[next(AspectIndex(), int(std::size(kAspects)))];
        g_portWideScale = WideOf(a.w, a.h);  // quem chama refaz a câmera e os lugares do HUD
        PortWindowFitAspect();
        break;
    }
    case PORT_VIDEO_TEXTURES:
        if (!HaveTextures()) return 0;
        GsTexturesShow(!GsTexturesShown());
        break;
    case PORT_VIDEO_SMOOTH:
        if (!CanScale()) return 0;
        GsVkSetSmooth(!GsVkSmooth());
        break;
    case PORT_VIDEO_LANGUAGE:
        PortTextSetLanguage(PortTextLanguage() ? 0 : 1);
        break;
    case PORT_VIDEO_TRAIL:
        g_trail = !g_trail;
        break;
    case PORT_VIDEO_BRIGHTNESS:
        g_brightness = next(g_brightness, kLevels);
        break;
    case PORT_VIDEO_SHARPNESS:
        if (!CanScale()) return 0;
        g_sharpness = next(g_sharpness, kLevels);
        break;
    case PORT_VIDEO_CRT:
        if (!CanScale()) return 0;
        g_crt = !g_crt;
        break;
    case PORT_VIDEO_CLEAR_SOUND:
        SetClear(!g_clear);
        break;
    case PORT_VIDEO_FPS:
        g_showFps = !g_showFps;
        break;
    case PORT_VIDEO_MUSIC: case PORT_VIDEO_EFFECTS: case PORT_VIDEO_VOICES:
        SetVolume(item - PORT_VIDEO_MUSIC, next(g_volume[item - PORT_VIDEO_MUSIC], kLevels));
        break;
    case PORT_VIDEO_FULLSCREEN:
        g_fullscreen = !g_fullscreen;  // a thread da janela acompanha
        break;
    default:
        return 0;
    }
    Save();
    return 1;
}
