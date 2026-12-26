// SlyCooperDefinitive — avisos por cima do jogo e as fotos (port_overlay.h). O texto é desenhado pelo Windows, como no launcher;
// quem põe a imagem no quadro é gs_vulkan.cpp (gs_overlay.comp).
#include "port_overlay.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#include "libs/stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "libs/stb_image_write.h"
#pragma clang diagnostic pop

#include "port_input.h"
#include "port_stats.h"
#include "port_text.h"
#include "port_video.h"

namespace fs = std::filesystem;

namespace {
using Clock = std::chrono::steady_clock;
constexpr uint32_t kBox = 0xD8240F08, kGold = 0xFF2CB2FF, kWhite = 0xFFFFFFFF;  // ABGR
constexpr float kToastSeconds = 5, kFade = 0.25f, kMargin = 36;

struct Toast { std::shared_ptr<const PortOverlayImage> image; };
std::mutex& g_lock = *new std::mutex;
std::deque<Toast>& g_toasts = *new std::deque<Toast>;
Clock::time_point g_toastStart;
bool g_toastOn = false;
std::shared_ptr<const PortOverlayImage>& g_help = *new std::shared_ptr<const PortOverlayImage>;
std::vector<std::wstring>& g_helpLines = *new std::vector<std::wstring>;
fs::path& g_folder = *new fs::path;
std::atomic<bool> g_photo{false}, g_modeKey{false};

const wchar_t* Say(const wchar_t* pt, const wchar_t* en) { return PortTextLanguage() ? pt : en; }

void Blend(uint32_t& to, uint32_t color, uint32_t alpha)  // alpha de 0 a 255, por cima de um fundo que pode ser transparente
{
    if (!alpha) return;
    const uint32_t under = (to >> 24) * (255 - alpha) / 255, sum = alpha + under;
    uint32_t out = sum << 24;
    for (int k = 0; k < 24; k += 8) out |= (((color >> k & 255) * alpha + (to >> k & 255) * under) / sum) << k;
    to = out;
}

int TextWidth(const std::wstring& text, int px);
struct Font {
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font;
    HGDIOBJ old;
    explicit Font(int px)
    {
        font = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Bahnschrift SemiCondensed");
        old = SelectObject(dc, font);
    }
    ~Font() { SelectObject(dc, old); DeleteObject(font); DeleteDC(dc); }
    SIZE Size(const std::wstring& t) { SIZE s = {}; GetTextExtentPoint32W(dc, t.c_str(), int(t.size()), &s); return s; }
};
int TextWidth(const std::wstring& text, int px) { return Font(px).Size(text).cx; }

void Text(PortOverlayImage& im, const std::wstring& text, int x, int y, int px, uint32_t color)
{
    if (text.empty()) return;
    Font f(px);
    const SIZE size = f.Size(text);
    BITMAPINFO info = {};
    info.bmiHeader = {sizeof info.bmiHeader, size.cx, -size.cy, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(f.dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) return;
    const HGDIOBJ old = SelectObject(f.dc, bitmap);
    SetTextColor(f.dc, RGB(255, 255, 255));
    SetBkMode(f.dc, TRANSPARENT);
    TextOutW(f.dc, 0, 0, text.c_str(), int(text.size()));
    GdiFlush();
    for (int j = 0; j < size.cy; j++)
        for (int i = 0; i < size.cx; i++) {
            const int px_ = x + i, py = y + j;
            if (px_ >= 0 && py >= 0 && px_ < im.w && py < im.h) Blend(im.rgba[size_t(py) * im.w + px_], color, static_cast<uint32_t*>(bits)[size_t(j) * size.cx + i] & 255);
        }
    SelectObject(f.dc, old);
    DeleteObject(bitmap);
}

std::shared_ptr<PortOverlayImage> Box(int w, int h)  // de cantos redondos
{
    auto im = std::make_shared<PortOverlayImage>();
    im->w = std::min(w, 1600);
    im->h = std::min(h, kPortOverlayMaxPixels / im->w);
    im->rgba.assign(size_t(im->w) * im->h, 0);
    constexpr float r = 18;
    for (int y = 0; y < im->h; y++)
        for (int x = 0; x < im->w; x++) {
            const float dx = std::max({r - (x + 0.5f), x + 0.5f - (im->w - r), 0.0f}), dy = std::max({r - (y + 0.5f), y + 0.5f - (im->h - r), 0.0f});
            const float cover = std::clamp(r + 0.5f - std::hypot(dx, dy), 0.0f, 1.0f);
            im->rgba[size_t(y) * im->w + x] = (kBox & 0xFFFFFF) | uint32_t(float(kBox >> 24) * cover) << 24;
        }
    return im;
}

void SavePhoto(std::vector<uint32_t> px, uint32_t w, uint32_t h, float aspect)
{
    // Os pontos do quadro não são quadrados: estica o lado que falta, sem encolher o outro (Catmull-Rom).
    const bool across = float(w) < float(h) * aspect;
    const uint32_t outW = across ? uint32_t(float(h) * aspect + 0.5f) : w, outH = across ? h : uint32_t(float(w) / aspect + 0.5f);
    std::vector<uint8_t> out(size_t(outW) * outH * 3);
    const uint32_t from = across ? w : h, to = across ? outW : outH;
    for (uint32_t a = 0; a < to; a++) {
        const float at = (float(a) + 0.5f) * float(from) / float(to) - 0.5f, f = at - std::floor(at);
        const int i = int(std::floor(at));
        const float k[4] = {f * (-0.5f + f * (1 - 0.5f * f)), 1 + f * f * (-2.5f + 1.5f * f), f * (0.5f + f * (2 - 1.5f * f)), f * f * (-0.5f + 0.5f * f)};
        for (uint32_t b = 0; b < (across ? outH : outW); b++) {
            float sum[3] = {};
            for (int n = 0; n < 4; n++) {
                const uint32_t s = uint32_t(std::clamp(i - 1 + n, 0, int(from) - 1));
                const uint32_t p = across ? px[size_t(b) * w + s] : px[size_t(s) * w + b];
                for (int c = 0; c < 3; c++) sum[c] += k[n] * float(p >> (8 * c) & 255);
            }
            uint8_t* d = &out[(across ? size_t(b) * outW + a : size_t(a) * outW + b) * 3];
            for (int c = 0; c < 3; c++) d[c] = uint8_t(std::clamp(sum[c] + 0.5f, 0.0f, 255.0f));
        }
    }
    std::error_code ec;
    fs::create_directories(g_folder, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[80];
    std::swprintf(name, 80, L"Sly Cooper %04d-%02d-%02d %02d-%02d-%02d-%03d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    const fs::path path = g_folder / name;
    FILE* f = _wfopen(path.c_str(), L"wb");
    bool ok = f != nullptr;
    if (f) {
        ok = stbi_write_png_to_func([](void* to_, void* data, int size) { std::fwrite(data, 1, size_t(size), static_cast<FILE*>(to_)); }, f, int(outW), int(outH), 3, out.data(), int(outW) * 3) != 0;
        ok = !std::ferror(f) && ok;
        ok = std::fclose(f) == 0 && ok;
        if (!ok) fs::remove(path, ec);
    }
    std::fprintf(stderr, ok ? "[foto] %ux%u guardada\n" : "[foto] %ux%u: não deu para gravar\n", outW, outH);
    if (ok) PortStatEvent(PORT_STAT_PHOTOS);
    PortToast(PORT_ICON_CAMERA, ok ? Say(L"Foto guardada", L"Picture Saved") : Say(L"Não deu para guardar a foto", L"Could Not Save the Picture"),
              ok ? Say(L"Na pasta fotos, ao lado do jogo", L"In the fotos folder, next to the game") : Say(L"Confira o espaço no disco", L"Check the disk space"));
}

std::wstring Cap(int key)  // o nome curto da tecla
{
    std::wstring out;
    for (unsigned char ch : PortInputKeyCap(key)) out += ch == 1 ? L'↑' : ch == 2 ? L'↓' : ch == 3 ? L'←' : ch == 4 ? L'→' : ch == 5 ? L'⌫' : wchar_t(ch);
    return out;
}
}  // namespace

std::vector<uint8_t> PortIconAtlas(int* w, int* h)
{
    *w = *h = 0;
    const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(103), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!found) return {};
    int channels;
    stbi_uc* p = stbi_load_from_memory(static_cast<const stbi_uc*>(LockResource(LoadResource(nullptr, found))), int(SizeofResource(nullptr, found)), w, h, &channels, 4);
    if (!p) return {};
    std::vector<uint8_t> out(p, p + size_t(*w) * *h * 4);
    stbi_image_free(p);
    return out;
}

void PortToast(int icon, const std::wstring& title, const std::wstring& text)
{
    const int width = std::max(TextWidth(title, 34), TextWidth(text, 28));
    const auto im = Box(kPortToastIcon + 24 * 2 + 20 + width + 8, 132);
    Text(*im, title, kPortToastIcon + 44, 22, 34, kGold);
    Text(*im, text, kPortToastIcon + 44, 70, 28, kWhite);
    static int atlasW = 0, atlasH = 0;
    static const std::vector<uint8_t> atlas = PortIconAtlas(&atlasW, &atlasH);
    if (atlasH == kPortIconSide && (icon + 1) * kPortIconSide <= atlasW)
        for (int y = 0; y < kPortToastIcon; y++)
            for (int x = 0; x < kPortToastIcon; x++) {  // a metade do tamanho: a média de 2x2, com o alfa
                uint32_t sum[4] = {};
                for (int k = 0; k < 4; k++) {
                    const uint8_t* p = &atlas[(size_t(y * 2 + (k >> 1)) * atlasW + icon * kPortIconSide + x * 2 + (k & 1)) * 4];
                    for (int c = 0; c < 3; c++) sum[c] += uint32_t(p[c]) * p[3];
                    sum[3] += p[3];
                }
                if (sum[3]) Blend(im->rgba[size_t(y + 18) * im->w + x + 24], sum[0] / sum[3] | sum[1] / sum[3] << 8 | sum[2] / sum[3] << 16, sum[3] / 4);
            }
    std::lock_guard<std::mutex> l(g_lock);
    if (g_toasts.size() < 8) g_toasts.push_back({im});
}

void PortOverlayHelp(const std::vector<std::wstring>& lines)
{
    std::lock_guard<std::mutex> l(g_lock);
    if (lines == g_helpLines) return;
    g_helpLines = lines;
    g_help = nullptr;
    if (lines.empty()) return;
    int width = 0;
    for (const std::wstring& s : lines) width = std::max(width, TextWidth(s, 28));
    const auto im = Box(width + 56, int(lines.size()) * 40 + 28);
    for (size_t i = 0; i < lines.size(); i++) Text(*im, lines[i], (im->w - TextWidth(lines[i], 28)) / 2, 14 + int(i) * 40, 28, i ? kWhite : kGold);
    g_help = im;
}

int PortOverlayLayers(float aspect, PortOverlayLayer out[2])
{
    std::lock_guard<std::mutex> l(g_lock);
    const float width = float(kPortOverlayHeight) * aspect;
    int n = 0;
    if (g_help) out[n++] = {g_help, (width - float(g_help->w)) / 2, float(kPortOverlayHeight) - kMargin - float(g_help->h), 1};
    if (!g_toasts.empty()) {
        const Clock::time_point now = Clock::now();
        if (!g_toastOn) { g_toastOn = true; g_toastStart = now; }
        const float t = std::chrono::duration<float>(now - g_toastStart).count();
        if (t >= kToastSeconds) {
            g_toasts.pop_front();
            g_toastOn = false;
        } else {
            const float in = std::min(t / kFade, 1.0f), show = std::min(in, (kToastSeconds - t) / kFade);
            const PortOverlayImage& im = *g_toasts.front().image;
            out[n++] = {g_toasts.front().image, width - kMargin - float(im.w) + (1 - in) * (1 - in) * 60, kMargin, std::clamp(show, 0.0f, 1.0f)};
        }
    }
    return n;
}

void PortPhotoFolder(const fs::path& folder) { g_folder = folder; }
fs::path PortPhotoFolder() { return g_folder; }
void PortPhotoTake() { g_photo = true; }
bool PortPhotoWanted() { return !g_folder.empty() && g_photo.exchange(false); }
void PortPhotoSave(std::vector<uint32_t> rgba, uint32_t w, uint32_t h, float aspect)
{
    std::thread(SavePhoto, std::move(rgba), w, h, aspect).detach();
}

void PortPhotoModeKey() { g_modeKey = true; }
int PortPhotoModeAsked() { return g_modeKey.exchange(false); }

void PortPhotoModeShow(int active, int item, const int look[3], int help)
{
    if (!active) {
        PortVideoPhotoLook(0, 0, 0);
        PortOverlayHelp({});
        return;
    }
    PortVideoPhotoLook(float(look[0]) / 10, float(look[1]) / 10, float(look[2]) / 10);
    if (!help) return PortOverlayHelp({});
    const wchar_t* const names[3] = {Say(L"Brilho", L"Brightness"), Say(L"Contraste", L"Contrast"), Say(L"Cores", L"Colours")};
    std::wstring first = Say(L"Modo Foto", L"Photo Mode"), move, act;
    first += L"        ";
    for (int i = 0; i < 3; i++) {
        const std::wstring value = std::wstring(names[i]) + (look[i] > 0 ? L" +" : L" ") + std::to_wstring(look[i]);
        first += i == item ? L"‹ " + value + L" ›" : L"  " + value + L"  ";
        first += L"   ";
    }
    const PortInputHints hints = PortInputHintState();
    if (hints.keys) {
        const int* k = hints.bindings->key;
        const auto both = [&](int a, int b) { return Cap(k[a]) + L"/" + Cap(k[b]); };  // na ordem dos bits do controle
        move = Cap(k[18]) + Cap(k[16]) + Cap(k[19]) + Cap(k[17]) + Say(L": mover    Mouse: olhar    ", L": move    Mouse: look    ") + both(3, 2) + Say(L": subir e descer    ", L": up and down    ") + both(1, 0) + Say(L": zoom    ", L": zoom    ") +
               Cap(k[12]) + Cap(k[14]) + Cap(k[15]) + Cap(k[13]) + Say(L": ajustes", L": adjust");
        act = Cap(k[6]) + Say(L": tirar foto    ", L": take picture    ") + Cap(k[7]) + Say(L": voltar ao começo    ", L": reset    ") + Cap(k[4]) + Say(L": esconder isto    ", L": hide this    ") + L"F10" + Say(L": sair", L": exit");
    } else {
        move = Say(L"Analógicos: mover e olhar    R1/L1: subir e descer    R2/L2: zoom    Direcional: ajustes", L"Sticks: move and look    R1/L1: up and down    R2/L2: zoom    D-pad: adjust");
        act = Say(L"X (A): tirar foto    Quadrado (X): voltar ao começo    Triângulo (Y): esconder isto    Círculo (B): sair",
                  L"Cross (A): take picture    Square (X): reset    Triangle (Y): hide this    Circle (B): exit");
    }
    PortOverlayHelp({first, move, act});
}

void PortPhotoAngles(const float f[3], float* yaw, float* pitch)
{
    *yaw = std::atan2(f[1], f[0]);
    *pitch = std::atan2(f[2], std::hypot(f[0], f[1]));
}

void PortPhotoAxes(float yaw, float pitch, float forward[3], float left[3], float up[3])
{
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const float f[3] = {cp * cy, cp * sy, sp}, l[3] = {-sy, cy, 0}, u[3] = {-sp * cy, -sp * sy, cp};
    std::copy_n(f, 3, forward);
    std::copy_n(l, 3, left);
    std::copy_n(u, 3, up);
}
