// SlyCooperDefinitive — launcher: a tela que abre antes do jogo, com Jogar, a escolha do disco e as configurações de
// vídeo (as mesmas de Options > Video, em video.ini). Mouse, teclado e controle.
//
// Usa o desenho 2D do SDL numa janela própria, fechada antes de o jogo abrir a dele (a do jogo é do Vulkan). Os textos são
// desenhados pelo Windows (GDI). As medidas são de uma tela de 1600x900, ampliadas conforme a janela.
//
// SLY_LAUNCHER_KEYS=<letras> (teste): u d l r = setas, e = Enter, b = Esc, 0 a 9 = clique na linha, w = espera 1 s, f = espera a instalação; uma por quadro, e fecha no fim, sem mostrar a janela. Com
// SLY_LAUNCHER_PAD=1, há um controle de mentira: x = aperta alguns botões, y = segura o de sair. SLY_LAUNCHER_SHOTS=<pasta>, grava cada tela; SLY_LAUNCHER_FILE=<arquivo> responde às caixas de exportar e importar.
#include "port_launcher.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <dxgi.h>
#include <shellapi.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <map>
#include <thread>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_MAX_DIMENSIONS 16384
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "libs/stb_image.h"
#pragma clang diagnostic pop

#include "port_file_check.h"
#include "port_input.h"
#include "port_overlay.h"
#include "port_pack.h"
#include "port_saves.h"
#include "port_stats.h"
#include "port_text.h"
#include "port_version.h"
#include "port_video.h"

namespace {

constexpr SDL_Color kWhite{255, 255, 255, 255}, kSoft{176, 188, 214, 255}, kGold{255, 178, 44, 255}, kGreen{142, 226, 120, 255}, kRed{255, 140, 120, 255};

enum Id { ID_PLAY, ID_DISC, ID_SETTINGS, ID_QUIT, ID_PACK, ID_MOVIES, ID_LAUNCHER, ID_PRESET, ID_BACK, ID_IMAGE, ID_SCREEN, ID_SOUND, ID_CONTROLS, ID_FILES, ID_RESET,
          ID_MONITOR, ID_CHECK, ID_PHOTOS, ID_AWARDS, ID_SAVES, ID_SAVES_FOLDER, ID_LEVELS, ID_COPIES, ID_EXPORT, ID_IMPORT, ID_INFO,
          ID_CONTINUE, ID_PLAY_SLOT, ID_GALLERY, ID_DELETE, ID_CREDITS, ID_PAD, ID_MOON, ID_NEXT, ID_NOW,
          ID_TONGUE = 60 /* + 0 inglês, 1 português */, ID_QUALITY = 70 /* + a predefinição */,
                   ID_SLOT = 50 /* + 0 a 2 */, ID_VIDEO = 100 /* + PortVideoItem */, ID_INPUT = 200 /* + PortInputOption */, ID_LIST = 1000 /* + o lugar na lista */ };
// Plain: um botão, ou "nome ‹ valor ›". Info: o valor é só para ler, e Enter confirma a linha.
enum class Kind { Plain, Info, Level, Award, Photo };
struct Row { int id; std::wstring name, value, help; Kind kind = Kind::Plain; };
enum class Page { Main, Settings, Image, Screen, Sound, Controls, Files, Saves, Slot, Levels, Copies, Awards, Photos, Photo, Pad, Credits, Welcome };

const wchar_t* Say(const wchar_t* pt, const wchar_t* en) { return PortTextLanguage() ? pt : en; }

std::wstring Wide(const std::string& utf8)
{
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), w.data(), int(w.size()));
    return w;
}
std::wstring Game(const char* english)  // um texto do jogo, no idioma escolhido: em Latin-1
{
    std::wstring text;
    for (const char* p = PortText(english); *p; p++) text += wchar_t(static_cast<unsigned char>(*p));
    std::replace(text.begin(), text.end(), L'\n', L' ');
    return text;
}
std::wstring Hours(double seconds)
{
    const int minutes = int(seconds / 60);
    if (minutes < 1) return seconds > 0 ? Say(L"menos de 1 min", L"under 1 min") : L"0 min";
    return (minutes >= 60 ? std::to_wstring(minutes / 60) + L" h " : L"") + std::to_wstring(minutes % 60) + L" min";
}
std::wstring Clock(double seconds)
{
    wchar_t s[32];
    const int n = int(seconds);
    if (n >= 3600) std::swprintf(s, std::size(s), L"%d:%02d:%02d", n / 3600, n / 60 % 60, n % 60);
    else std::swprintf(s, std::size(s), L"%d:%02d", n / 60, n % 60);
    return s;
}
std::wstring Date(std::time_t t)
{
    wchar_t s[40] = L"";
    if (const std::tm* local = t ? std::localtime(&t) : nullptr) std::wcsftime(s, std::size(s), Say(L"%d/%m/%Y %H:%M", L"%Y-%m-%d %H:%M"), local);
    return s;
}
std::string Utf8(const std::wstring& w)
{
    std::string s(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}

// A placa de vídeo com mais memória, para sugerir uma predefinição a quem abre pela primeira vez.
struct Card { std::wstring name; size_t megabytes = 0; };
Card BestCard()
{
    Card best;
    const HMODULE lib = LoadLibraryW(L"dxgi.dll");
    if (!lib) return best;
    using Create = HRESULT(WINAPI*)(REFIID, void**);
    const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(lib, "CreateDXGIFactory1")));
    IDXGIFactory1* factory = nullptr;
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &a) == S_OK; i++) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && (best.name.empty() || d.DedicatedVideoMemory >> 20 > best.megabytes)) best = {d.Description, d.DedicatedVideoMemory >> 20};
            a->Release();
        }
        factory->Release();
    }
    FreeLibrary(lib);
    return best;
}
// Num programa de 32 bits o Windows conta no máximo de 3 a 4 GB, mesmo que a placa tenha mais.
int SuggestedPreset(const Card& c) { return c.megabytes >= 2900 ? 2 : c.megabytes >= 1900 ? 1 : 0; }

struct Picture { std::vector<uint8_t> rgba; int w = 0, h = 0; };
Picture ReadPicture(const std::filesystem::path& file)
{
    Picture p;
    FILE* f = _wfopen(file.c_str(), L"rb");
    if (!f) return p;
    int channels;
    if (stbi_uc* px = stbi_load_from_file(f, &p.w, &p.h, &channels, 4)) {
        p.rgba.assign(px, px + size_t(p.w) * p.h * 4);
        stbi_image_free(px);
    }
    std::fclose(f);
    return p;
}
Picture Shrink(const Picture& p, int widest)  // cada ponto novo é a média dos que ele cobre
{
    const int k = (p.w + widest - 1) / widest;
    if (k <= 1) return p;
    Picture out;
    out.w = p.w / k;
    out.h = std::max(1, p.h / k);
    out.rgba.resize(size_t(out.w) * out.h * 4);
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++) {
            uint32_t sum[4] = {}, n = 0;
            for (int j = y * k; j < std::min((y + 1) * k, p.h); j++)
                for (int i = x * k; i < (x + 1) * k; i++, n++)
                    for (int c = 0; c < 4; c++) sum[c] += p.rgba[(size_t(j) * p.w + i) * 4 + c];
            for (int c = 0; c < 4; c++) out.rgba[(size_t(y) * out.w + x) * 4 + c] = uint8_t(n ? sum[c] / n : 0);
        }
    return out;
}
struct Photo { std::filesystem::path file; std::time_t when; };
std::vector<Photo> PhotoList()  // da mais nova para a mais antiga
{
    std::vector<Photo> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(PortPhotoFolder(), ec), end; !ec && it != end; it.increment(ec)) {
        struct _stat64 s;
        if (_wcsicmp(it->path().extension().c_str(), L".png") == 0 && !_wstat64(it->path().c_str(), &s)) out.push_back({it->path(), std::time_t(s.st_mtime)});
    }
    std::sort(out.begin(), out.end(), [](const Photo& a, const Photo& b) { return a.when != b.when ? a.when > b.when : a.file > b.file; });
    return out;
}

class Launcher {
public:
    Launcher(std::string* disc, bool (*rightDisc)(const std::string&)) : disc_(*disc), rightDisc_(rightDisc) {}

    PortLauncherResult Run()
    {
        if (!Open()) { Close(); return PortLauncherResult::Unavailable; }
        const char* keys = std::getenv("SLY_LAUNCHER_KEYS");
        while (!done_) {
            Rebuild();
            Draw();
            if (keys) {
                if (!*keys) break;
                Key(*keys++);
                SDL_Event e;
                while (SDL_PollEvent(&e)) if (fakePad_) Event(e);
                continue;
            }
            SDL_Event e;
            // Nada se move na tela: espera um evento (ou a hora de repetir a direção do controle) sem ocupar o PC.
            if (SDL_WaitEventTimeout(&e, 50)) do Event(e); while (!done_ && SDL_PollEvent(&e));
            Repeat();
        }
        PortFileCheckStop();
        PortPackStop();  // o que já veio fica guardado, e continua daí na próxima vez
        Close();
        return result_;
    }

private:
    struct Texture { SDL_Texture* t = nullptr; int w = 0, h = 0; };

    bool Open()
    {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return Failed();
        inited_ = true;
        window_ = SDL_CreateWindow("Sly Cooper", 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (std::getenv("SLY_LAUNCHER_KEYS") ? SDL_WINDOW_HIDDEN : 0));
        if (!window_) return Failed();
        int displays = 0;
        if (SDL_DisplayID* ids = SDL_GetDisplays(&displays)) {
            for (int i = 0; i < displays; i++) { const char* n = SDL_GetDisplayName(ids[i]); monitors_.push_back(Wide(n ? n : "")); }
            if (const int m = PortVideoMonitor(); m && m <= displays) SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED_DISPLAY(ids[m - 1]), SDL_WINDOWPOS_CENTERED_DISPLAY(ids[m - 1]));
            SDL_free(ids);
        }
        SDL_SetWindowMinimumSize(window_, 640, 360);
        renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (!renderer_) return Failed();
        SDL_SetRenderVSync(renderer_, 1);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        Background();
        logo_ = Image(101);
        icons_ = Image(103);
        ReadSaves();
        if (PortVideoFirstTime()) {
            card_ = BestCard();
            std::fprintf(stderr, "[launcher] primeira vez; placa com %u MB\n", unsigned(card_.megabytes));
            Welcome(0);
        }
        if (std::getenv("SLY_LAUNCHER_KEYS") && std::getenv("SLY_LAUNCHER_PAD")) FakePad();
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            for (int i = 0; i < n; i++) SDL_OpenGamepad(ids[i]);
            SDL_free(ids);
        }
        std::fprintf(stderr, "[launcher] aberto (%s)\n", SDL_GetRendererName(renderer_));
        return true;
    }
    bool Failed() { std::fprintf(stderr, "[launcher] não abriu: %s\n", SDL_GetError()); return false; }
    void Close()
    {
        if (renderer_) SDL_DestroyRenderer(renderer_);  // e as texturas
        if (window_) SDL_DestroyWindow(window_);
        if (inited_) SDL_Quit();
    }

    static bool Platinum() { return PortAchievementWhen(kPortAchievementCount - 1) != 0; }
    void ReadSaves() { for (int i = 0; i < kPortSaveSlots; i++) saves_[i] = PortSaveRead(PortSaveFile(i)); }
    int Newest()  // o save mexido por último; -1: nenhum
    {
        int best = -1;
        for (int i = 0; i < kPortSaveSlots; i++) if (saves_[i].valid && !saves_[i].empty && (best < 0 || saves_[i].when > saves_[best].when)) best = i;
        return best;
    }
    // O prêmio da platina: a mesma cena sob uma lua de ouro.
    void Background()
    {
        if (background_.t) SDL_DestroyTexture(background_.t);
        background_ = Image(100, Platinum() && PortVideoGoldMoon());
    }
    static void Gild(uint8_t* p, size_t pixels)
    {
        constexpr float stops[5][3] = {{8, 5, 18}, {64, 26, 46}, {176, 92, 34}, {252, 190, 84}, {255, 248, 220}};
        for (size_t i = 0; i < pixels; i++, p += 4) {
            const float light = std::pow((p[0] * 0.3f + p[1] * 0.59f + p[2] * 0.11f) / 255, 0.8f) * 4;
            const int k = std::min(int(light), 3);
            for (int c = 0; c < 3; c++) p[c] = uint8_t((stops[k][c] + (stops[k + 1][c] - stops[k][c]) * (light - float(k))) * 0.85f + p[c] * 0.15f);
        }
    }

    Texture Image(int resource, bool gold = false)
    {
        Texture r;
        const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
        if (!found) return r;
        const HGLOBAL data = LoadResource(nullptr, found);
        int channels;
        stbi_uc* p = stbi_load_from_memory(static_cast<const stbi_uc*>(LockResource(data)), int(SizeofResource(nullptr, found)), &r.w, &r.h, &channels, 4);
        if (!p) return r;
        if (gold) Gild(p, size_t(r.w) * r.h);
        r.t = Upload(p, r.w, r.h);
        stbi_image_free(p);
        return r;
    }
    SDL_Texture* Upload(const void* rgba, int w, int h)
    {
        SDL_Texture* t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
        if (!t) return nullptr;
        SDL_UpdateTexture(t, nullptr, rgba, w * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        // O renderizador por software do SDL lê fora da imagem ao reduzir com filtro linear (ver host_window.cpp).
        if (!std::strcmp(SDL_GetRendererName(renderer_), "software")) SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
        return t;
    }

    // O texto pronto, em branco (a cor entra ao desenhar). Guardado: o mesmo texto volta a cada quadro.
    const Texture& Text(const std::wstring& text, int px)
    {
        Texture& r = texts_[{text, px}];
        if (r.t || text.empty()) return r;
        const HDC dc = CreateCompatibleDC(nullptr);
        const HFONT font = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Bahnschrift SemiCondensed");
        const HGDIOBJ oldFont = SelectObject(dc, font);
        SIZE size = {};
        GetTextExtentPoint32W(dc, text.c_str(), int(text.size()), &size);
        const int w = size.cx + 4, h = size.cy;
        BITMAPINFO info = {};
        info.bmiHeader = {sizeof info.bmiHeader, w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        void* bits = nullptr;
        if (const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
            const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
            SetTextColor(dc, RGB(255, 255, 255));
            SetBkMode(dc, TRANSPARENT);
            TextOutW(dc, 2, 0, text.c_str(), int(text.size()));
            GdiFlush();
            std::vector<uint32_t> out(size_t(w) * h);
            for (size_t i = 0; i < out.size(); i++) out[i] = (static_cast<uint32_t*>(bits)[i] & 0xFF) << 24 | 0xFFFFFF;
            r = {Upload(out.data(), w, h), w, h};
            SelectObject(dc, oldBitmap);
            DeleteObject(bitmap);
        }
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
        return r;
    }

    void Blit(const Texture& t, float x, float y, float w, float h)
    {
        const SDL_FRect d{x, y, w, h};
        if (t.t) SDL_RenderTexture(renderer_, t.t, nullptr, &d);
    }
    // align: 0 esquerda, 1 meio, 2 direita. x, y e size em medidas de 1600x900. Devolve a largura.
    float Write(const std::wstring& text, float x, float y, float size, SDL_Color c, int align = 0)
    {
        const Texture& t = Text(text, std::max(8, int(size * s_ + 0.5f)));
        if (!t.t) return 0;
        const float left = std::round(x * s_ - float(t.w) * float(align) / 2), top = std::round(y * s_);
        SDL_SetTextureColorMod(t.t, 0, 0, 0);
        SDL_SetTextureAlphaMod(t.t, 170);
        Blit(t, left + std::max(1.0f, 2 * s_), top + std::max(1.0f, 2 * s_), float(t.w), float(t.h));
        SDL_SetTextureColorMod(t.t, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(t.t, c.a);
        Blit(t, left, top, float(t.w), float(t.h));
        return float(t.w) / s_;
    }
    // Retângulo em pixels que passa de uma cor (esquerda) a outra (direita).
    void Gradient(float x, float y, float w, float h, SDL_FColor a, SDL_FColor b)
    {
        const SDL_Vertex v[4] = {{{x, y}, a, {}}, {{x + w, y}, b, {}}, {{x + w, y + h}, b, {}}, {{x, y + h}, a, {}}};
        const int order[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(renderer_, nullptr, v, 4, order, 6);
    }

    void Add(int id, const wchar_t* pt, const wchar_t* en, const std::wstring& value = L"", const wchar_t* helpPt = L"", const wchar_t* helpEn = L"", Kind kind = Kind::Plain)
    {
        rows_.push_back({id, Say(pt, en), value, Say(helpPt, helpEn), kind});
    }
    void Video(int item, const wchar_t* pt, const wchar_t* en)
    {
        const std::wstring text = Game(PortVideoLabel(item));  // "Nome: valor", o mesmo texto do menu do jogo
        const size_t colon = text.find(L": ");
        rows_.push_back({ID_VIDEO + item, text.substr(0, colon), colon == std::wstring::npos ? L"" : text.substr(colon + 2), Say(pt, en)});
    }
    const wchar_t* YesNo(bool yes) { return yes ? Say(L"Sim", L"Yes") : Say(L"Não", L"No"); }
    std::wstring Summary(const PortSave& s)
    {
        if (!s.valid) return s.when ? Say(L"Danificado", L"Damaged") : Say(L"Vazio", L"Empty");
        if (s.empty) return Say(L"Vazio", L"Empty");
        return std::to_wstring(s.percent) + L"%      " + Hours(s.seconds) + L"      " + Date(s.when);
    }

    void Rebuild()
    {
        rows_.clear();
        switch (page_) {
        case Page::Main: {
            // Sem disco, a primeira escolha é ele; com disco, Jogar.
            if (!disc_.empty() && Newest() >= 0) Add(ID_CONTINUE, L"Continuar", L"Continue");
            if (!disc_.empty()) Add(ID_PLAY, L"Jogar", L"Play");
            else Add(ID_DISC, L"Escolher o disco (ISO)", L"Select Disc (ISO)");
            Add(ID_SAVES, L"Saves", L"Saves");
            Add(ID_AWARDS, L"Conquistas", L"Achievements");
            Add(ID_GALLERY, L"Fotos", L"Pictures");
            Add(ID_SETTINGS, L"Configurações", L"Settings");
            const PortPackNeed need = PortPackNeeds();
            if (PortPackBusy()) Add(ID_PACK, L"Parar a instalação HD", L"Stop HD Setup");
            else if (need == PortPackNeed::Textures && !disc_.empty()) {
                if (PortPackStarted()) Add(ID_PACK, L"Continuar a instalação HD", L"Resume HD Setup");
                else Add(ID_PACK, L"Instalar tudo em HD", L"Install Everything in HD");
            } else if (need == PortPackNeed::Movies && !disc_.empty()) Add(ID_PACK, L"Fazer os vídeos em HD", L"Make the HD Videos");
            Add(ID_QUIT, L"Sair", L"Quit");
            break;
        }
        case Page::Settings: {
            const int preset = PortVideoPreset();
            Add(ID_PRESET, L"Predefinição", L"Preset",
                preset == 0 ? Say(L"PC Fraco", L"Slow PC") : preset == 1 ? Say(L"Recomendada", L"Recommended") : preset == 2 ? Say(L"Máxima", L"Maximum") : preset == 3 ? Say(L"Original do PS2", L"Original PS2") : Say(L"Personalizada", L"Custom"),
                preset == 3 ? L"Em 4:3 e na resolução do PS2, sem nenhuma melhoria. O filtro CRT, em Imagem, é à parte." : L"Ajusta de uma vez a resolução, as texturas, os vídeos e as bordas.",
                preset == 3 ? L"4:3 at the PS2's resolution, with no enhancements. The CRT filter, under Picture, is separate." : L"Sets resolution, textures, videos and edges at once.");
            Add(ID_IMAGE, L"Imagem...", L"Picture...", L"", L"Resolução, texturas, nitidez, brilho e filtro CRT.", L"Resolution, textures, sharpness, brightness and CRT filter.");
            Add(ID_SCREEN, L"Tela...", L"Screen...", L"", L"Formato, monitor e tela cheia.", L"Shape, monitor and full screen.");
            Add(ID_SOUND, L"Som e idioma...", L"Sound and Language...", L"", L"Volumes e idioma.", L"Volumes and language.");
            Add(ID_CONTROLS, L"Controles...", L"Controls...", L"", L"Mouse, analógicos e vibração.", L"Mouse, sticks and vibration.");
            Add(ID_FILES, L"Jogo e arquivos...", L"Game and Files...", L"", L"Versão, tempo jogado, o disco e a conferência dos arquivos.", L"Version, time played, the disc and the file check.");
            if (Platinum()) Add(ID_MOON, L"Lua de ouro", L"Golden Moon", YesNo(PortVideoGoldMoon()), L"O fundo de quem conseguiu a platina.", L"The background of those who earned the platinum.");
            Add(ID_CREDITS, L"Créditos...", L"Credits...", L"", L"Quem fez o jogo e esta versão.", L"Who made the game and this version.");
            if (armed_ == ID_RESET) Add(ID_RESET, L"Confirmar: restaurar tudo", L"Confirm: Restore Everything", L"", L"Enter de novo restaura. Os botões e as teclas também voltam ao padrão.", L"Press Enter again to restore. Buttons and keys go back too.");
            else Add(ID_RESET, L"Restaurar o padrão", L"Restore Defaults", L"", L"Volta as configurações e os controles ao começo. Os saves não mudam.", L"Puts settings and controls back to the start. Saves are not changed.");
            break;
        }
        case Page::Image:
            Video(PORT_VIDEO_RESOLUTION, L"Maior: imagem mais nítida, e mais trabalho para a placa de vídeo.", L"Higher is sharper, and more work for the graphics card.");
            Video(PORT_VIDEO_TEXTURES, L"Depois de instaladas, liga e desliga também durante o jogo.", L"Once installed, they can also be switched during the game.");
            Add(ID_MOVIES, L"Vídeos HD", L"HD Videos", PortVideoMovies() ? Say(L"Ligados", L"On") : Say(L"Desligados", L"Off"),
                L"Em HD, se já foram feitos, ou melhorados na hora. Desligados: como no PS2.", L"In HD if they were made, or improved on the fly. Off: as on the PS2.");
            Video(PORT_VIDEO_SMOOTH, L"Tira os serrilhados das bordas.", L"Removes jagged edges.");
            Video(PORT_VIDEO_SHARPNESS, L"Realça os detalhes. 0 é a imagem do jogo.", L"Brings out detail. 0 is the game's own picture.");
            Video(PORT_VIDEO_TRAIL, L"Mistura cada imagem com a anterior, como no PS2. Desligado: mais nítido em movimento.", L"Blends each picture with the last, as on the PS2. Off: sharper in motion.");
            Video(PORT_VIDEO_BRIGHTNESS, L"5 é a imagem do jogo. Mais que isso clareia as cenas escuras.", L"5 is the game's own picture. Higher brightens dark scenes.");
            Video(PORT_VIDEO_CRT, L"As linhas e o brilho de uma TV de tubo. Combina com a predefinição Original do PS2.", L"The lines and glow of a tube TV. Goes well with the Original PS2 preset.");
            break;
        case Page::Screen: {
            Video(PORT_VIDEO_SCREEN, L"O formato do seu monitor. Telas largas mostram mais cenário dos lados.", L"The shape of your monitor. Wide screens show more of the scene.");
            const int m = PortVideoMonitor();
            Add(ID_MONITOR, L"Monitor", L"Monitor", !m ? Say(L"Automático", L"Automatic") : std::to_wstring(m) + (m <= int(monitors_.size()) ? L": " + monitors_[m - 1] : std::wstring(Say(L" (desligado)", L" (not connected)"))),
                L"Onde o jogo abre, na próxima vez.", L"Where the game opens, from the next time.");
            Video(PORT_VIDEO_FULLSCREEN, L"A tecla F11 também muda, a qualquer hora.", L"F11 also changes it, at any time.");
            Video(PORT_VIDEO_FPS, L"Quantas imagens por segundo o jogo desenha, no canto da tela. O normal é 60.", L"How many pictures per second the game draws, in the corner. 60 is normal.");
            break;
        }
        case Page::Sound:
            Video(PORT_VIDEO_MUSIC, L"10 é o volume do jogo. Também muda durante a partida.", L"10 is the game's own volume. It can also be changed while playing.");
            Video(PORT_VIDEO_EFFECTS, L"Passos, golpes, portas, alarmes.", L"Steps, hits, doors, alarms.");
            Video(PORT_VIDEO_VOICES, L"As falas, e também o som dos vídeos da história.", L"The voices, and also the sound of the story videos.");
            Video(PORT_VIDEO_CLEAR_SOUND, L"Música, falas e efeitos com mais agudos e menos chiado. Desligado: o som abafado do PS2.", L"Music, voices and effects with more treble and less hiss. Off: the muffled sound of the PS2.");
            Video(PORT_VIDEO_LANGUAGE, L"O idioma dos textos e das legendas.", L"The language of texts and captions.");
            break;
        case Page::Controls: {
            const auto option = [&](int o) { return PortInputOptionValue(o); };
            const wchar_t *buttonsPt = L"Os botões e as teclas se trocam no jogo, em Options > Controls.", *buttonsEn = L"Buttons and keys are changed in the game, under Options > Controls.";
            Add(int(ID_INPUT) + PORT_OPTION_MOUSE_SENSITIVITY, L"Sensibilidade do mouse", L"Mouse Sensitivity", std::to_wstring(option(PORT_OPTION_MOUSE_SENSITIVITY)), buttonsPt, buttonsEn);
            Add(int(ID_INPUT) + PORT_OPTION_MOUSE_INVERT, L"Inverter o mouse", L"Invert Mouse", YesNo(option(PORT_OPTION_MOUSE_INVERT)), L"Mover para cima olha para baixo.", L"Moving up looks down.");
            Add(int(ID_INPUT) + PORT_OPTION_CAMERA_X, L"Inverter a câmera: lados", L"Invert Camera: Sides", YesNo(option(PORT_OPTION_CAMERA_X)), L"O analógico direito do controle.", L"The gamepad's right stick.");
            Add(int(ID_INPUT) + PORT_OPTION_CAMERA_Y, L"Inverter a câmera: altura", L"Invert Camera: Height", YesNo(option(PORT_OPTION_CAMERA_Y)), L"O analógico direito do controle.", L"The gamepad's right stick.");
            Add(int(ID_INPUT) + PORT_OPTION_DEADZONE, L"Zona morta", L"Dead Zone", std::to_wstring(option(PORT_OPTION_DEADZONE)) + L"%", L"Aumente se o Sly anda sozinho; diminua para o controle responder antes.", L"Raise it if Sly moves on his own; lower it for a quicker response.");
            Add(int(ID_INPUT) + PORT_OPTION_VIBRATION, L"Vibração", L"Vibration", std::to_wstring(option(PORT_OPTION_VIBRATION)), L"10 é a força do jogo; 0 desliga.", L"10 is the game's own strength; 0 is off.");
            Add(ID_PAD, L"Testar o controle...", L"Test the Gamepad...", L"", L"Mostra cada botão apertado, os analógicos e a vibração.", L"Shows each button pressed, the sticks and the vibration.");
            break;
        }
        case Page::Files: {
            const PortStats st = PortStatsGet();
            Add(ID_INFO, L"Versão", L"Version", Wide(PORT_VERSION), L"", L"", Kind::Info);
            Add(ID_INFO, L"Tempo jogado", L"Time Played", Hours(st.seconds), L"Com o jogo aberto, contado a partir desta versão.", L"With the game open, counted from this version on.", Kind::Info);
            Add(ID_INFO, L"Última partida", L"Last Session", st.last ? Date(st.last) + L"      " + Hours(st.lastSeconds) : L"-", L"", L"", Kind::Info);
            Add(ID_DISC, disc_.empty() ? L"Escolher o disco (ISO)" : L"Trocar o disco (ISO)", disc_.empty() ? L"Select Disc (ISO)" : L"Change Disc (ISO)", L"",
                L"Precisa ser a versão americana, SCUS-97198.", L"It must be the US version, SCUS-97198.");
            Add(ID_LAUNCHER, L"Abrir por esta tela", L"Show This Screen", YesNo(PortVideoLauncher()), L"Em \"Não\", o jogo abre direto. Para voltar aqui, segure Shift ao abrir.", L"With \"No\", the game starts at once. Hold Shift while opening to come back.");
            if (PortFileCheckGet().running) Add(ID_CHECK, L"Parar a conferência", L"Stop Checking");
            else Add(ID_CHECK, L"Conferir os arquivos", L"Check the Files", L"", L"Lê o disco inteiro, as texturas e os vídeos, e diz se há algum estragado. Não muda nada.", L"Reads the whole disc, the textures and the videos, and tells if any is damaged. Changes nothing.");
            break;
        }
        case Page::Saves:
            for (int i = 0; i < kPortSaveSlots; i++)
                rows_.push_back({ID_SLOT + i, L"Save " + std::to_wstring(i + 1), Summary(saves_[i]), Say(L"Enter: progresso, cópias, exportar e importar.", L"Enter: progress, copies, export and import."), Kind::Info});
            Add(ID_SAVES_FOLDER, L"Abrir a pasta dos saves", L"Open the Saves Folder");
            break;
        case Page::Slot: {
            const PortSave& s = saves_[slot_];
            if (s.valid && !s.empty && !disc_.empty()) Add(ID_PLAY_SLOT, L"Jogar este save", L"Play This Save", L"", L"Abre o jogo direto nele.", L"Opens the game straight into it.");
            if (s.valid && !s.empty) Add(ID_LEVELS, L"Fases...", L"Levels...", L"", L"O que falta em cada fase, o tempo e os recordes.", L"What is left in each level, times and records.");
            Add(ID_COPIES, L"Restaurar uma cópia...", L"Restore a Copy...", L"", L"O jogo guarda uma cópia a cada vez que grava. A versão de agora também é guardada antes.", L"The game keeps a copy every time it saves. The current version is kept too.");
            if (s.valid && !s.empty) Add(ID_EXPORT, L"Exportar...", L"Export...", L"", L"Grava este save num arquivo, para levar a outro PC.", L"Writes this save to a file, to take to another PC.");
            Add(ID_IMPORT, L"Importar...", L"Import...", L"", L"Põe um save exportado neste lugar. O de agora é guardado nas cópias antes.", L"Puts an exported save here. The current one is kept among the copies first.");
            break;
        }
        case Page::Levels:
            for (int i = 0; i < kPortLevelCount; i++)
                if (kPortLevels[i].id >= 0x100) rows_.push_back({ID_LIST + i, Game(kPortLevels[i].name), L"", L"", Kind::Level});
            break;
        case Page::Copies:
            for (int i = 0; i < int(copies_.size()); i++) {
                const PortSave& s = copies_[i].save;
                const bool armed = armed_ == ID_LIST + i;
                rows_.push_back({ID_LIST + i, armed ? Say(L"Restaurar esta?", L"Restore this?") : Date(s.when), std::to_wstring(s.percent) + L"%      " + Hours(s.seconds),
                                 armed ? Say(L"Enter de novo restaura. O save de agora vai para as cópias.", L"Press Enter again to restore. The current save goes to the copies.")
                                       : Say(L"Enter: restaurar esta cópia.", L"Enter: restore this copy."), Kind::Info});
            }
            break;
        case Page::Awards:
            for (int i = 0; i < kPortAchievementCount; i++) rows_.push_back({ID_LIST + i, Say(kPortAchievements[i].pt, kPortAchievements[i].en), L"", L"", Kind::Award});
            break;
        case Page::Photos:
            for (int i = 0; i < int(photos_.size()); i++) rows_.push_back({ID_LIST + i, L"", L"", L"", Kind::Photo});
            Add(ID_PHOTOS, L"Abrir a pasta", L"Open the Folder");
            break;
        case Page::Photo:
            if (armed_ == ID_DELETE) Add(ID_DELETE, L"Confirmar", L"Confirm");
            else Add(ID_DELETE, L"Apagar", L"Delete");
            break;
        case Page::Pad: case Page::Credits: break;
        case Page::Welcome:
            if (step_ == 0) {
                Add(ID_TONGUE + 1, L"Português", L"Português");
                Add(ID_TONGUE, L"English", L"English");
            } else if (step_ == 1) {
                if (!disc_.empty()) Add(ID_NEXT, L"Usar este disco", L"Use This Disc");
                Add(ID_DISC, disc_.empty() ? L"Escolher o disco (ISO)" : L"Escolher outro", disc_.empty() ? L"Select Disc (ISO)" : L"Choose Another");
                if (disc_.empty()) Add(ID_NEXT, L"Escolher depois", L"Choose Later");
            } else if (step_ == 2) {
                const wchar_t* tip = Say(L"sugerida", L"suggested");
                const int best = SuggestedPreset(card_);
                Add(ID_QUALITY + 2, L"Máxima", L"Maximum", best == 2 ? tip : L"", L"1920x1120, com tudo ligado. Para uma placa de vídeo de jogos.", L"1920x1120 with everything on. For a gaming graphics card.", Kind::Info);
                Add(ID_QUALITY + 1, L"Recomendada", L"Recommended", best == 1 ? tip : L"", L"1280x896, com texturas 4K e bordas lisas.", L"1280x896 with 4K textures and smooth edges.", Kind::Info);
                Add(ID_QUALITY, L"PC Fraco", L"Slow PC", best == 0 ? tip : L"", L"640x448, sem as melhorias pesadas.", L"640x448 without the heavy enhancements.", Kind::Info);
            } else {
                Add(ID_NOW, L"Fazer agora", L"Make Them Now");
                Add(ID_NEXT, L"Deixar para depois", L"Leave for Later");
            }
            break;
        }
        if (page_ == Page::Welcome && step_ == 0) Add(ID_BACK, L"Pular", L"Skip");
        else if (page_ != Page::Main) Add(ID_BACK, L"Voltar", L"Back");
        // O pacote ficou pronto: a linha dele some, e a escolha não pode cair em Sair.
        const bool packDone = PortPackGet().phase == PortPackPhase::Done;
        if (packDone && !packDone_ && page_ == Page::Main) Select(ID_PLAY);
        packDone_ = packDone;
        chosen_ = std::clamp(chosen_, 0, int(rows_.size()) - 1);
    }

    std::wstring Title()
    {
        switch (page_) {
        case Page::Main: return L"";
        case Page::Settings: return Say(L"Configurações", L"Settings");
        case Page::Image: return Say(L"Imagem", L"Picture");
        case Page::Screen: return Say(L"Tela", L"Screen");
        case Page::Sound: return Say(L"Som e idioma", L"Sound and Language");
        case Page::Controls: return Say(L"Controles", L"Controls");
        case Page::Files: return Say(L"Jogo e arquivos", L"Game and Files");
        case Page::Saves: return L"Saves";
        case Page::Slot: return L"Save " + std::to_wstring(slot_ + 1);
        case Page::Levels: return L"Save " + std::to_wstring(slot_ + 1) + Say(L": fases", L": Levels");
        case Page::Copies: return L"Save " + std::to_wstring(slot_ + 1) + Say(L": cópias", L": Copies");
        case Page::Awards: return Say(L"Conquistas", L"Achievements");
        case Page::Photos: return Say(L"Fotos", L"Pictures");
        case Page::Photo: return L"";
        case Page::Pad: return Say(L"Testar o controle", L"Test the Gamepad");
        case Page::Credits: return Say(L"Créditos", L"Credits");
        case Page::Welcome: return step_ == 0 ? L"Bem-vindo  /  Welcome" : step_ == 1 ? Say(L"O disco do jogo", L"The Game Disc") : step_ == 2 ? Say(L"A imagem", L"The Picture") : Say(L"Tudo em HD", L"Everything in HD");
        }
        return L"";
    }

    void Icon(int icon, float x, float y, float side, bool bright)
    {
        if (!icons_.t || (icon + 1) * kPortIconSide > icons_.w) return;
        const SDL_FRect from{float(icon * kPortIconSide), 0, float(kPortIconSide), float(kPortIconSide)}, to{x * s_, y * s_, side * s_, side * s_};
        SDL_SetTextureAlphaMod(icons_.t, bright ? 255 : 75);
        SDL_RenderTexture(renderer_, icons_.t, &from, &to);
    }

    // O maior progresso entre os três saves: a conquista não depende de qual foi o último.
    int AwardValue(int i)
    {
        if (kPortAchievements[i].kind == PortAchievementKind::Platinum && !PortAchievementWhen(i)) {  // quantas das outras já foram
            int others = 0;
            for (int k = 0; k < kPortAchievementCount - 1; k++) others += AwardValue(k) >= PortAchievementGoal(k);
            return others;
        }
        const PortStats st = PortStatsGet();
        int best = PortAchievementWhen(i) ? PortAchievementGoal(i) : 0;
        for (const PortSave& s : saves_) best = std::max(best, PortAchievementValue(i, s, st));
        return best;
    }

    void DrawRow(const Row& row, float y, float size, bool on)
    {
        if (row.kind == Kind::Award) {
            const int i = row.id - ID_LIST, goal = PortAchievementGoal(i), value = AwardValue(i);
            const bool done = value >= goal;
            Icon(i, 86, y - 4, 64, done);
            const bool platinum = kPortAchievements[i].kind == PortAchievementKind::Platinum;
            Write(row.name, 166, y - 2, 30, platinum ? SDL_Color{178, 226, 250, 255} : done ? kGold : kWhite);
            Write(Say(kPortAchievements[i].ptHow, kPortAchievements[i].enHow), 166, y + 31, 21, kSoft);
            const std::time_t when = PortAchievementWhen(i);
            if (done) Write(when ? Date(when) : std::wstring(Say(L"Feita", L"Done")), 1080, y + 12, 24, kGreen, 2);
            else {
                Write(std::to_wstring(value) + L" / " + std::to_wstring(goal), 1080, y - 2, 24, kSoft, 2);
                Gradient(900 * s_, (y + 36) * s_, 180 * s_, 8 * s_, {1, 1, 1, 0.2f}, {1, 1, 1, 0.2f});
                Gradient(900 * s_, (y + 36) * s_, 180 * s_ * float(value) / float(goal), 8 * s_, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
            }
            return;
        }
        if (row.kind == Kind::Level) {
            const int i = row.id - ID_LIST;
            const PortSave& s = saves_[slot_];
            const PortLevelProgress p = i < int(s.levels.size()) ? s.levels[i] : PortLevelProgress{};
            const bool seen = p.done & PORT_LEVEL_VISITED;
            Write(row.name, 90, y, size, on ? kGold : seen ? kWhite : SDL_Color{120, 130, 155, 255});
            const int bits[3] = {PORT_LEVEL_KEY, PORT_LEVEL_VAULT, PORT_LEVEL_SPRINT}, icons[3] = {PORT_ICON_KEY, PORT_ICON_VAULT, PORT_ICON_CLOCK};
            for (int k = 0; k < 3; k++) if (kPortLevels[i].has & bits[k]) Icon(icons[k], 560 + 48 * float(k), y - 1, 38, p.done & bits[k]);
            if (seen) Write(Clock(p.seconds), 860, y + 2, 26, kSoft, 2);
            if (kPortLevels[i].has & PORT_LEVEL_VAULT && seen) Write(std::to_wstring(p.bottles), 960, y + 2, 26, kSoft, 2);
            if (p.done & PORT_LEVEL_SPRINT) Write(Clock(p.sprintLeft), 1080, y + 2, 26, kSoft, 2);
            return;
        }
        Write(row.name, 90, y, size, on ? kGold : kWhite);
        if (row.value.empty()) return;
        if (row.kind == Kind::Info) { Write(row.value, 420, y, size, kSoft); return; }
        Write(row.value, 720, y, size, on ? kWhite : kSoft, 1);
        if (on) { Write(L"‹", 540, y - 3, size, kGold, 1); Write(L"›", 900, y - 3, size, kGold, 1); }
    }

    void Round(float x, float y, float r, SDL_FColor c)  // um círculo cheio, em medidas de 1600x900
    {
        constexpr int n = 40;
        SDL_Vertex v[n + 1];
        int order[n * 3];
        v[n] = {{x * s_, y * s_}, c, {}};
        for (int i = 0; i < n; i++) {
            const float a = float(i) * 2 * 3.14159265f / n;
            v[i] = {{(x + r * std::cos(a)) * s_, (y + r * std::sin(a)) * s_}, c, {}};
            order[i * 3] = n; order[i * 3 + 1] = i; order[i * 3 + 2] = (i + 1) % n;
        }
        SDL_RenderGeometry(renderer_, nullptr, v, n + 1, order, n * 3);
    }
    void Box(float x, float y, float w, float h, SDL_FColor c) { Gradient(x * s_, y * s_, w * s_, h * s_, c, c); }
    void Sparkle(float x, float y, float r, float light)  // uma estrela de quatro pontas
    {
        SDL_Vertex v[8];
        int order[18];
        for (int i = 0; i < 8; i++) {
            const float a = float(i) * 3.14159265f / 4, d = i % 2 ? r * 0.14f : r;
            v[i] = {{(x + d * std::sin(a)) * s_, (y - d * std::cos(a)) * s_}, {1, 0.97f, 0.86f, light}, {}};
        }
        for (int i = 0; i < 6; i++) { order[i * 3] = 1; order[i * 3 + 1] = (i + 2) % 8; order[i * 3 + 2] = (i + 3) % 8; }
        SDL_RenderGeometry(renderer_, nullptr, v, 8, order, 18);
    }

    // --- Fotos -------------------------------------------------------------------------------------------------------------
    static constexpr int kAcross = 4, kDown = 3;
    void DropPhotos()
    {
        for (auto& [file, t] : thumbs_) if (t.t) SDL_DestroyTexture(t.t);
        thumbs_.clear();
        if (photo_.t) SDL_DestroyTexture(photo_.t);
        photo_ = {};
        photoOf_.clear();
    }
    void Fit(const Texture& t, SDL_FRect in)  // inteira, no meio do lugar (em pixels)
    {
        if (!t.t) return;
        const float k = std::min(in.w / float(t.w), in.h / float(t.h));
        Blit(t, in.x + (in.w - t.w * k) / 2, in.y + (in.h - t.h * k) / 2, t.w * k, t.h * k);
    }
    void Button(int i, float x, float y, float w)
    {
        const SDL_FRect spot{(x - 20) * s_, (y - 4) * s_, w * s_, 44 * s_};
        spots_[i] = spot;
        const bool on = i == chosen_;
        if (on) {
            Gradient(spot.x, spot.y, spot.w, spot.h, {0.10f, 0.30f, 0.85f, 0.85f}, {0.10f, 0.30f, 0.85f, 0.0f});
            Gradient(spot.x, spot.y, 6 * s_, spot.h, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
        }
        Write(rows_[i].name, x, y, 32, on ? kGold : kWhite);
    }
    void DrawPhotos()
    {
        const int n = int(photos_.size()), lines = (n + kAcross - 1) / kAcross;
        if (chosen_ < n) first_ = std::clamp(first_, std::max(0, chosen_ / kAcross - kDown + 1), chosen_ / kAcross);
        first_ = std::clamp(first_, 0, std::max(0, lines - kDown));
        Write(n ? std::to_wstring(n) + (n == 1 ? Say(L" foto", L" picture") : Say(L" fotos", L" pictures")) : std::wstring(Say(L"Ainda não há fotos.", L"There are no pictures yet.")), 90, 128, 24, kSoft);
        if (!n) {
            Write(Say(L"No jogo, F12 tira uma foto.", L"In the game, F12 takes a picture."), 90, 220, 32, kWhite);
            Write(Say(L"F10 abre o Modo Foto. No controle, aperte os dois analógicos juntos.", L"F10 opens Photo Mode. On a gamepad, press both sticks together."), 90, 270, 28, kSoft);
        }
        if (thumbs_.size() > 60) { for (auto& [file, t] : thumbs_) if (t.t) SDL_DestroyTexture(t.t); thumbs_.clear(); }
        bool read = false;  // uma miniatura por vez, para a tela não travar
        for (int i = first_ * kAcross; i < std::min(n, (first_ + kDown) * kAcross); i++) {
            const float x = 90 + 334 * float(i % kAcross), y = 172 + 194 * float(i / kAcross - first_);
            const bool on = i == chosen_;
            if (on) Box(x - 5, y - 5, 324, 187, {1.0f, 0.70f, 0.17f, 1});
            Box(x, y, 314, 177, {0.02f, 0.03f, 0.08f, 1});
            auto it = thumbs_.find(photos_[i].file.wstring());
            if (it == thumbs_.end() && (!read || std::getenv("SLY_LAUNCHER_KEYS"))) {
                read = true;
                const Picture p = Shrink(ReadPicture(photos_[i].file), 640);
                it = thumbs_.emplace(photos_[i].file.wstring(), Texture{p.w ? Upload(p.rgba.data(), p.w, p.h) : nullptr, p.w, p.h}).first;
            }
            const SDL_FRect in{x * s_, y * s_, 314 * s_, 177 * s_};
            if (it != thumbs_.end()) {
                Fit(it->second, in);
                if (!it->second.t) Write(Say(L"Não abre", L"Cannot open"), x + 157, y + 72, 24, kRed, 1);
            }
            spots_[i] = in;
        }
        if (lines > kDown) {
            Box(1430, 172, 6, 565, {1, 1, 1, 0.15f});
            Box(1430, 172 + 565 * float(first_) / float(lines), 6, 565 * float(kDown) / float(lines), {1.0f, 0.70f, 0.17f, 1});
        }
        if (chosen_ < n) Write(Date(photos_[chosen_].when), 1404, 128, 24, kSoft, 2);
        Button(n, 90, 762, 360);
        Button(n + 1, 90, 808, 360);
    }
    void DrawPhoto(float w, float h)
    {
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        const Photo& p = photos_[shown_];
        if (photoOf_ != p.file.wstring()) {
            if (photo_.t) SDL_DestroyTexture(photo_.t);
            const Picture im = ReadPicture(p.file);
            photo_ = {im.w ? Upload(im.rgba.data(), im.w, im.h) : nullptr, im.w, im.h};
            photoOf_ = p.file.wstring();
        }
        const float bottom = h / s_, wide = w / s_;
        Fit(photo_, {0, 0, w, h - 76 * s_});
        if (!photo_.t) Write(Say(L"Não deu para abrir esta foto", L"Could not open this picture"), wide / 2, bottom / 2, 32, kRed, 1);
        if (photos_.size() > 1) {
            Write(L"‹", 40, bottom / 2 - 70, 80, kGold, 1);
            Write(L"›", wide - 40, bottom / 2 - 70, 80, kGold, 1);
        }
        Button(0, 60, bottom - 56, 210);
        Button(1, 280, bottom - 56, 190);
        const std::wstring text = !message_.empty() ? message_ : armed_ == ID_DELETE ? std::wstring(Say(L"Enter de novo manda a foto para a Lixeira.", L"Press Enter again to send the picture to the Recycle Bin."))
                                                                                     : std::to_wstring(shown_ + 1) + Say(L" de ", L" of ") + std::to_wstring(photos_.size()) + L"      " + Date(p.when);
        Write(text, wide - 60, bottom - 52, 26, !message_.empty() ? kRed : kSoft, 2);
    }
    void Show(int i)
    {
        shown_ = (i + int(photos_.size())) % int(photos_.size());
        armed_ = -1;
        message_.clear();
    }
    void DeletePhoto()
    {
        std::wstring from = std::filesystem::absolute(photos_[shown_].file).wstring();
        std::replace(from.begin(), from.end(), L'/', L'\\');
        from += L'\0';
        SHFILEOPSTRUCTW op = {};
        op.hwnd = Owner();
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI;  // para a Lixeira; sem ela, o Windows pergunta
        const bool ok = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
        const int at = shown_;
        photos_ = PhotoList();
        if (photos_.empty()) { Go(Page::Photos); return; }
        Show(std::min(at, int(photos_.size()) - 1));
        if (!ok) Tell(false, Say(L"A foto não foi apagada", L"The picture was not deleted"));
    }

    // --- Teste do controle -------------------------------------------------------------------------------------------------
    void DrawPad()
    {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(padId_);
        if (!pad) {
            int n = 0;
            if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
                for (int i = 0; i < n && !pad; i++) if ((pad = SDL_GetGamepadFromID(ids[i]))) padId_ = ids[i];
                SDL_free(ids);
            }
        }
        Button(0, 90, 160, 860);
        if (!pad) {
            Write(Say(L"Nenhum controle ligado. Conecte um, e ele aparece aqui.", L"No gamepad connected. Plug one in and it will show up here."), 90, 230, 28, kSoft);
            return;
        }
        const char* name = SDL_GetGamepadName(pad);
        Write(Wide(name ? name : "?"), 90, 226, 28, kGreen);
        const SDL_GamepadType type = SDL_GetGamepadType(pad);
        const bool ps = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
        const bool nintendo = type >= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO && type <= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
        const auto down = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(pad, b); };
        const auto axis = [&](SDL_GamepadAxis a) { return std::clamp(float(SDL_GetGamepadAxis(pad, a)) / 32767, -1.0f, 1.0f); };
        constexpr SDL_FColor off{0.12f, 0.16f, 0.30f, 0.95f}, lit{1.0f, 0.70f, 0.17f, 1};
        constexpr SDL_Color ink{20, 16, 30, 255};
        const auto key = [&](SDL_GamepadButton b, float x, float y, float r, const wchar_t* text, float size) {
            const bool on = down(b);
            Round(x, y, r, on ? lit : off);
            Write(text, x, y - size * 0.62f, size, on ? ink : kSoft, 1);
        };
        const auto bar = [&](SDL_GamepadButton b, float x, float y, float w, const wchar_t* text) {
            const bool on = down(b);
            Box(x, y, w, 40, on ? lit : off);
            Write(text, x + w / 2, y + 5, 24, on ? ink : kSoft, 1);
        };
        const auto face = [&](SDL_GamepadButton b) {
            switch (SDL_GetGamepadButtonLabel(pad, b)) {
            case SDL_GAMEPAD_BUTTON_LABEL_A: return L"A";
            case SDL_GAMEPAD_BUTTON_LABEL_B: return L"B";
            case SDL_GAMEPAD_BUTTON_LABEL_X: return L"X";
            case SDL_GAMEPAD_BUTTON_LABEL_Y: return L"Y";
            case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return L"✕";
            case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return L"○";
            case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return L"□";
            case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return L"△";
            default: return L"";
            }
        };
        const float pull[2] = {std::max(0.0f, axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER)), std::max(0.0f, axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))};
        const wchar_t* deep[2] = {ps ? L"L2" : nintendo ? L"ZL" : L"LT", ps ? L"R2" : nintendo ? L"ZR" : L"RT"};
        for (int i = 0; i < 2; i++) {
            const float x = i ? 830 : 170;
            Box(x, 300, 240, 40, off);
            Box(x, 300, 240 * pull[i], 40, lit);
            Write(std::wstring(deep[i]) + L"   " + std::to_wstring(int(pull[i] * 100 + 0.5f)) + L"%", x + 120, 305, 24, pull[i] > 0.6f ? ink : kWhite, 1);
        }
        bar(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 170, 352, 240, ps ? L"L1" : nintendo ? L"L" : L"LB");
        bar(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 830, 352, 240, ps ? L"R1" : nintendo ? L"R" : L"RB");
        bar(SDL_GAMEPAD_BUTTON_BACK, 470, 440, 130, ps ? (type == SDL_GAMEPAD_TYPE_PS5 ? L"Create" : type == SDL_GAMEPAD_TYPE_PS4 ? L"Share" : L"Select") : nintendo ? L"−" : L"Back");
        bar(SDL_GAMEPAD_BUTTON_START, 640, 440, 130, ps ? (type == SDL_GAMEPAD_TYPE_PS3 ? L"Start" : L"Options") : nintendo ? L"+" : L"Start");
        if (ps && type != SDL_GAMEPAD_TYPE_PS3) bar(SDL_GAMEPAD_BUTTON_TOUCHPAD, 470, 352, 300, L"Touchpad");
        key(SDL_GAMEPAD_BUTTON_DPAD_UP, 290, 440, 30, L"↑", 28);
        key(SDL_GAMEPAD_BUTTON_DPAD_DOWN, 290, 560, 30, L"↓", 28);
        key(SDL_GAMEPAD_BUTTON_DPAD_LEFT, 230, 500, 30, L"←", 28);
        key(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 350, 500, 30, L"→", 28);
        key(SDL_GAMEPAD_BUTTON_NORTH, 950, 440, 32, face(SDL_GAMEPAD_BUTTON_NORTH), 30);
        key(SDL_GAMEPAD_BUTTON_SOUTH, 950, 564, 32, face(SDL_GAMEPAD_BUTTON_SOUTH), 30);
        key(SDL_GAMEPAD_BUTTON_WEST, 888, 502, 32, face(SDL_GAMEPAD_BUTTON_WEST), 30);
        key(SDL_GAMEPAD_BUTTON_EAST, 1012, 502, 32, face(SDL_GAMEPAD_BUTTON_EAST), 30);
        const float dead = float(PortInputOptionValue(PORT_OPTION_DEADZONE)) / 100;
        for (int i = 0; i < 2; i++) {
            const float x = i ? 730 : 510, y = 610, ax = axis(i ? SDL_GAMEPAD_AXIS_RIGHTX : SDL_GAMEPAD_AXIS_LEFTX), ay = axis(i ? SDL_GAMEPAD_AXIS_RIGHTY : SDL_GAMEPAD_AXIS_LEFTY);
            Round(x, y, 84, down(i ? SDL_GAMEPAD_BUTTON_RIGHT_STICK : SDL_GAMEPAD_BUTTON_LEFT_STICK) ? SDL_FColor{0.5f, 0.36f, 0.12f, 1} : off);
            Round(x, y, 84 * dead, {0.25f, 0.32f, 0.55f, 1});
            const float far_ = std::max(1.0f, std::hypot(ax, ay));
            Round(x + 70 * ax / far_, y + 70 * ay / far_, 14, std::hypot(ax, ay) > dead ? lit : SDL_FColor{0.7f, 0.76f, 0.9f, 1});
        }
        Write(Say(L"O círculo claro dos analógicos é a zona morta: ali dentro o jogo não reage.", L"The lighter circle in the sticks is the dead zone: the game ignores it."), 90, 716, 24, kSoft);
        Write(std::wstring(deep[0]) + Say(L" e ", L" and ") + deep[1] + Say(L" fazem o controle vibrar, conforme a força. Para sair pelo controle, segure ", L" make it vibrate, as hard as you press. To leave with the gamepad, hold ") +
                  face(SDL_GAMEPAD_BUTTON_EAST) + L".", 90, 750, 24, kSoft);
        const float strength = float(PortInputOptionValue(PORT_OPTION_VIBRATION)) / 10;
        const Uint16 low = Uint16(pull[0] * strength * 65535), high = Uint16(pull[1] * strength * 65535);
        if (low || high || rumbled_) SDL_RumbleGamepad(pad, low, high, 200);
        rumbled_ = low || high;
        // Os botões aqui não navegam: só o de voltar, segurado.
        if (!down(SDL_GAMEPAD_BUTTON_EAST)) held_ = 0;
        else if (!held_) held_ = SDL_GetTicks();
        else if (SDL_GetTicks() - held_ > 1000) leave_ = true;
    }
    void FakePad()
    {
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");  // a janela do teste está escondida
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;
        d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        d.name = "Controle de teste";
        d.Rumble = [](void*, Uint16 low, Uint16 high) { std::fprintf(stderr, "[launcher] vibração %u %u\n", low, high); return true; };
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
        if (SDL_Gamepad* g = SDL_OpenGamepad(id)) fakePad_ = SDL_GetGamepadJoystick(g);
        else std::fprintf(stderr, "[launcher] sem controle de teste: %s\n", SDL_GetError());
    }

    void DrawCredits()
    {
        Button(0, 90, 160, 860);
        Write(L"Sly Cooper and the Thievius Raccoonus", 90, 250, 36, kGold);
        Write(Say(L"Criado pela Sucker Punch Productions e publicado pela Sony, em 2002.", L"Created by Sucker Punch Productions and published by Sony in 2002."), 90, 298, 28, kWhite);
        Write(L"Definitive Edition", 90, 380, 36, kGold);
        Write(Say(L"Desenvolvida por pSangali.", L"Developed by pSangali."), 90, 428, 28, kWhite);
        Write(Say(L"Este é um projeto de fã, sem fins lucrativos e sem ligação com a Sony ou a Sucker Punch.", L"This is a non-profit fan project, not affiliated with Sony or Sucker Punch."), 90, 510, 26, kSoft);
        Write(Say(L"Sly Cooper é marca da Sony Interactive Entertainment.", L"Sly Cooper is a trademark of Sony Interactive Entertainment."), 90, 546, 26, kSoft);
    }

    // O que a página mostra além das linhas; y é onde elas acabam.
    void Extra(float y)
    {
        if (page_ == Page::Welcome) {
            y += 70;
            if (step_ == 0) {
                Write(L"Três escolhas rápidas, e o jogo está pronto. Tudo pode ser mudado depois.", 90, y, 26, kWhite);
                Write(L"Three quick choices and the game is ready. Everything can be changed later.", 90, y + 38, 26, kSoft);
            } else if (step_ == 1) {
                if (disc_.empty()) {
                    Write(Say(L"O jogo não vem junto: ele é lido de uma cópia (.iso) do seu disco.", L"The game is not included: it is read from a copy (.iso) of your disc."), 90, y, 26, kWhite);
                    Write(Say(L"Precisa ser a versão americana, SCUS-97198.", L"It must be the US version, SCUS-97198."), 90, y + 38, 26, kSoft);
                } else {
                    Write(Say(L"Achei este disco:", L"This disc was found:"), 90, y, 26, kWhite);
                    Write(std::filesystem::path(Wide(disc_)).filename().wstring(), 90, y + 38, 26, kGreen);
                }
            } else if (step_ == 2) {
                if (!card_.name.empty()) Write(std::wstring(Say(L"Placa de vídeo: ", L"Graphics card: ")) + card_.name, 90, y, 26, kWhite);
                Write(Say(L"Se o jogo ficar lento, escolha uma mais leve em Configurações.", L"If the game runs slowly, pick a lighter one under Settings."), 90, y + 38, 26, kSoft);
            } else {
                Write(Say(L"Faz as texturas em 4K e os vídeos em HD a partir do seu disco, sem internet.", L"Makes the 4K textures and the HD videos from your disc, with no internet."), 90, y, 26, kWhite);
                Write(Say(L"Usa bastante a placa de vídeo e pode demorar. O jogo também funciona sem isso.", L"Works the graphics card hard and may take long. The game also runs without them."), 90, y + 38, 26, kSoft);
            }
        } else if (page_ == Page::Awards) {
            int done = 0;
            for (int i = 0; i < kPortAchievementCount; i++) done += AwardValue(i) >= PortAchievementGoal(i);
            const PortStats st = PortStatsGet();
            const auto count = [&](const wchar_t* name, int n) { return L"      " + std::wstring(name) + L": " + std::to_wstring(n); };
            Write(std::to_wstring(done) + Say(L" de ", L" of ") + std::to_wstring(kPortAchievementCount) + count(Say(L"Inimigos derrotados", L"Enemies defeated"), st.counts[PORT_STAT_ENEMIES]) +
                      count(Say(L"Mortes", L"Deaths"), st.counts[PORT_STAT_DEATHS]) + count(Say(L"Moedas", L"Coins"), st.counts[PORT_STAT_COINS]), 90, 134, 24, kSoft);
        } else if (page_ == Page::Levels) {
            Write(Say(L"Tempo", L"Time"), 860, 134, 22, kSoft, 2);
            Write(Say(L"Garrafas", L"Bottles"), 960, 134, 22, kSoft, 2);
            Write(Say(L"Recorde", L"Record"), 1080, 134, 22, kSoft, 2);
            if (rows_[chosen_].kind == Kind::Level) Write(Say(L"O recorde é o tempo que sobrou na Corrida do Mestre Ladrão.", L"The record is the time left in the Master Thief Sprint."), 90, y + 14, 24, kSoft);
        } else if (page_ == Page::Slot) {
            const PortSave& s = saves_[slot_];
            y += 64;
            if (!s.valid || s.empty) { Write(Summary(s), 90, y, 30, s.valid || !s.when ? kSoft : kRed); return; }
            Write(std::to_wstring(s.percent) + L"%", 90, y, 60, kGold);
            Write(Hours(s.seconds), 260, y + 4, 28, kWhite);
            Write(Date(s.when), 260, y + 38, 22, kSoft);
            const struct { int icon, have, of; } marks[] = {{PORT_ICON_KEY, s.keys, PortSaveGoals(PORT_LEVEL_KEY)}, {PORT_ICON_VAULT, s.vaults, PortSaveGoals(PORT_LEVEL_VAULT)},
                {PORT_ICON_CLOCK, s.sprints, PortSaveGoals(PORT_LEVEL_SPRINT)}, {PORT_ICON_BOTTLE, s.bottles, 0}, {PORT_ICON_COIN, s.coins, 0}, {PORT_ICON_HEART, s.lives, 0}};
            for (int i = 0; i < 6; i++) {
                const float x = 90 + 190 * float(i % 3), at = y + 92 + 62 * float(i / 3);
                Icon(marks[i].icon, x, at, 48, true);
                Write(std::to_wstring(marks[i].have) + (marks[i].of ? L" / " + std::to_wstring(marks[i].of) : L""), x + 60, at + 8, 28, kWhite);
            }
            for (int i = 0; i < kPortLevelCount; i++)
                if (kPortLevels[i].id == s.level) Write(std::wstring(Say(L"Parou em: ", L"Last level: ")) + Game(kPortLevels[i].name), 90, y + 226, 26, kSoft);
        } else if (page_ == Page::Copies && copies_.empty()) Write(Say(L"Ainda não há cópias deste save.", L"There are no copies of this save yet."), 90, y + 60, 28, kSoft);
        else if (page_ == Page::Files) {
            const PortFileCheck c = PortFileCheckGet();
            if (!c.running && !c.finished) return;
            y += 60;
            if (c.running) {
                Write(std::wstring(Say(L"Conferindo: ", L"Checking: ")) + std::to_wstring(int(c.fraction * 100)) + L"%", 90, y, 28, kWhite);
                Gradient(90 * s_, (y + 44) * s_, 560 * s_, 8 * s_, {1, 1, 1, 0.2f}, {1, 1, 1, 0.2f});
                Gradient(90 * s_, (y + 44) * s_, float(560 * c.fraction) * s_, 8 * s_, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
                return;
            }
            const auto line = [&](PortCheckState s, const std::wstring& good, const std::wstring& bad, const std::wstring& none) {
                Write(s == PortCheckState::Good ? good : s == PortCheckState::Missing ? none : bad, 90, y, 26, s == PortCheckState::Good ? kGreen : s == PortCheckState::Missing ? kSoft : kRed);
                y += 40;
            };
            line(c.disc, Say(L"Disco: igual ao original", L"Disc: identical to the original"),
                 c.disc == PortCheckState::Unreadable ? Say(L"Disco: não deu para ler até o fim", L"Disc: could not be read to the end") : Say(L"Disco: diferente do original; pode estar alterado ou incompleto", L"Disc: differs from the original; it may be changed or incomplete"),
                 Say(L"Disco: nenhum escolhido", L"Disc: none selected"));
            line(c.textures, std::wstring(Say(L"Texturas 4K: ", L"4K textures: ")) + std::to_wstring(c.textureCount) + Say(L", todas inteiras", L", all intact"),
                 std::wstring(Say(L"Texturas 4K com problema: ", L"4K textures with problems: ")) + std::to_wstring(c.textureBad) + Say(L" de ", L" of ") + std::to_wstring(c.textureCount),
                 Say(L"Texturas 4K: não instaladas", L"4K textures: not installed"));
            line(c.movies, std::wstring(Say(L"Vídeos HD: ", L"HD videos: ")) + std::to_wstring(c.movieCount) + Say(L", todos prontos", L", all ready"),
                 std::wstring(Say(L"Vídeos HD: prontos ", L"HD videos: ready ")) + std::to_wstring(c.movieCount) + Say(L" de 13", L" of 13"), Say(L"Vídeos HD: não instalados", L"HD videos: not installed"));
        }
    }

    void Draw()
    {
        if (fullscreen_ != PortVideoFullscreen()) SDL_SetWindowFullscreen(window_, fullscreen_ = !fullscreen_);
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(renderer_, &w, &h);
        const float s = std::min(float(w) / 1600, float(h) / 900);
        if (s != s_) {
            for (auto& [key, t] : texts_) if (t.t) SDL_DestroyTexture(t.t);
            texts_.clear();
            s_ = s;
        }
        SDL_SetRenderDrawColor(renderer_, 8, 10, 26, 255);
        SDL_RenderClear(renderer_);
        if (background_.t) {  // cobre a janela, preso à direita (a lua)
            const float k = std::max(float(w) / float(background_.w), float(h) / float(background_.h));
            Blit(background_, float(w) - background_.w * k, (float(h) - background_.h * k) / 2, background_.w * k, background_.h * k);
        }
        spots_.assign(rows_.size(), SDL_FRect{0, 0, 0, 0});
        if (page_ == Page::Photo) {
            DrawPhoto(float(w), float(h));
            Shot();
            SDL_RenderPresent(renderer_);
            return;
        }
        const bool main = page_ == Page::Main, awards = page_ == Page::Awards;
        if (!main) Gradient(0, 0, float(w), float(h), {0.01f, 0.015f, 0.06f, 0.6f}, {0.01f, 0.015f, 0.06f, 0.35f});  // os valores ficam sobre a lua
        Gradient(0, 0, (main ? 1000 : 1400) * s, float(h), {0.01f, 0.015f, 0.06f, 0.96f}, {0.01f, 0.015f, 0.06f, 0.0f});

        const float bottom = float(h) / s;
        const bool many = rows_.size() > 6, packed = rows_.size() > 7;  // na tela principal
        const float size = !main ? 32 : packed ? 33 : many ? 36 : 40, step = awards ? 74 : !main ? 47 : packed ? 48 : many ? 54 : 62, wide = awards || page_ == Page::Levels ? 1040 : main ? 620 : 860;
        float y = awards ? 186 : page_ == Page::Levels ? 172 : !main ? 160 : 392;
        if (!main) Write(Title(), 90, 58, 60, kWhite);
        else {
            if (logo_.t) Blit(logo_, 70 * s, 50 * s, 640 * s, 320 * s);
            if (Platinum()) {  // a taça, com um brilho que vai e vem
                Icon(kPortAchievementCount - 1, 636, 222, 150, true);
                const struct { float x, y, r; } stars[] = {{652, 240, 17}, {774, 258, 13}, {760, 354, 15}, {660, 358, 10}, {712, 218, 11}};
                const float t = float(SDL_GetTicks() % 60000) / 1000;
                for (int i = 0; i < 5; i++) if (const float light = std::sin(t * 1.5707963f + float(i) * 1.3f); light > 0) Sparkle(stars[i].x, stars[i].y, stars[i].r * (0.5f + 0.5f * light), light);
            }
        }
        const bool own = page_ == Page::Photos || page_ == Page::Pad || page_ == Page::Credits;  // desenham as próprias linhas
        if (page_ == Page::Photos) DrawPhotos();
        else if (page_ == Page::Pad) DrawPad();
        else if (page_ == Page::Credits) DrawCredits();
        // Uma lista comprida rola; "Voltar", a última linha, fica sempre à vista.
        const int all = int(rows_.size()), fit = awards ? 7 : 11, shown = main ? all : std::min(all - 1, fit);
        if (own) {}
        else if (main || all - 1 <= fit) first_ = 0;
        else if (chosen_ < all - 1) first_ = std::clamp(first_, std::max(0, chosen_ - fit + 1), std::min(chosen_, all - 1 - fit));
        else first_ = std::clamp(first_, 0, all - 1 - fit);
        if (!main && !own && all - 1 > fit) {
            const float top = y - 4, length = step * float(fit);
            Gradient(1124 * s, top * s, 6 * s, length * s, {1, 1, 1, 0.15f}, {1, 1, 1, 0.15f});
            Gradient(1124 * s, (top + length * float(first_) / float(all - 1)) * s, 6 * s, length * float(fit) / float(all - 1) * s, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
        }
        const auto line = [&](int i, float high) {
            const SDL_FRect spot{60 * s, (y - (main ? 8 : 4)) * s, wide * s, (high - (main ? 6 : 3)) * s};
            spots_[i] = spot;
            const bool on = i == chosen_;
            if (on) {
                Gradient(spot.x, spot.y, spot.w, spot.h, {0.10f, 0.30f, 0.85f, 0.85f}, {0.10f, 0.30f, 0.85f, 0.0f});
                Gradient(spot.x, spot.y, 6 * s, spot.h, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
            }
            DrawRow(rows_[i], y, size, on);
            y += high;
        };
        if (!own) for (int i = first_; i < first_ + shown; i++) line(i, step);
        if (own) {
            if (!message_.empty()) Write(message_, 90, bottom - 40, 24, good_ ? kGreen : kRed);
        } else if (!main) {
            line(all - 1, 47);
            Write(rows_[chosen_].help, 90, y + 14, 26, kSoft);
            Extra(y);
            if (!message_.empty()) Write(message_, 90, bottom - 100, 26, good_ ? kGreen : kRed);
        } else if (rows_[chosen_].id == ID_CONTINUE && message_.empty() && !PortPackBusy()) {  // onde o jogo parou
            const int slot = Newest();
            const PortSave& save = saves_[slot];
            std::wstring where;
            for (int i = 0; i < kPortLevelCount; i++) if (kPortLevels[i].id == save.level) where = Game(kPortLevels[i].name) + L"      ";
            Write(where + std::to_wstring(save.percent) + L"%      " + Hours(save.seconds), 90, bottom - 112, 28, kGold);
            Write(L"Save " + std::to_wstring(slot + 1) + L",  " + Date(save.when), 90, bottom - 74, 22, kSoft);
        } else if (!PackLine(bottom)) {
            const bool ready = disc_.size() != 0;
            const std::wstring state = !message_.empty() ? message_ : ready ? Say(L"Disco pronto", L"Disc ready") : Say(L"Nenhum disco encontrado", L"No disc found");
            Write(state, 90, bottom - 112, 28, !message_.empty() || !ready ? kRed : kGreen);
            Write(ready ? std::filesystem::path(Wide(disc_)).filename().wstring() : Say(L"Precisa ser a versão americana, SCUS-97198", L"It must be the US version, SCUS-97198"), 90, bottom - 74, 22, kSoft);
        }
        Write(Say(L"Setas ou mouse: escolher     Enter: confirmar     Esc: voltar", L"Arrows or mouse: choose     Enter: confirm     Esc: back"), float(w) / s - 50, bottom - 56, 20, kSoft, 2);
        Shot();
        SDL_RenderPresent(renderer_);
        if (leave_) { leave_ = false; Back(); }
    }

    // O andamento do pacote, no lugar da linha do disco. false: nada a dizer.
    bool PackLine(float bottom)
    {
        const PortPackStatus p = PortPackGet();
        std::wstring text, more;
        SDL_Color color = kWhite;
        wchar_t part[96];
        switch (p.phase) {
        case PortPackPhase::Idle:
            if (rows_[chosen_].id != ID_PACK) return false;
            if (PortPackNeeds() == PortPackNeed::Textures) {
                text = Say(L"Faz as texturas em 4K e os vídeos em HD, a partir do seu disco", L"Makes the 4K textures and the HD videos from your disc");
                more = Say(L"Sem internet. Usa bastante a placa de vídeo e pode demorar. Se parar, continua depois.", L"No internet needed. Works the graphics card hard and may take long. If it stops, it can be resumed.");
            } else {
                text = Say(L"Amplia os vídeos da história, a partir do seu disco", L"Upscales the story videos from your disc");
                more = Say(L"Usa bastante a placa de vídeo e pode demorar. Se parar, continua depois.", L"Works the graphics card hard and may take long. If it stops, it can be resumed.");
            }
            break;
        case PortPackPhase::Making:
            text = Say(L"Fazendo as texturas em 4K", L"Making the 4K textures");
            more = Say(L"Pode demorar. Se você jogar agora, continua na próxima vez.", L"This may take long. If you play now, it resumes next time.");
            break;
        case PortPackPhase::Movies:
            text = Say(L"Fazendo os vídeos em HD", L"Making the HD videos");
            more = Say(L"Pode demorar. Se você jogar agora, continua na próxima vez.", L"This may take long. If you play now, it resumes next time.");
            break;
        case PortPackPhase::MoviesFailed: text = Say(L"Não deu para fazer os vídeos em HD", L"Could not make the HD videos"); more = Say(L"O jogo usa os do disco. Os detalhes estão em jogo.log.", L"The game uses the ones on the disc. Details are in jogo.log."); color = kRed; break;
        case PortPackPhase::Done: text = Say(L"Tudo em HD instalado", L"Everything in HD is installed"); color = kGreen; break;
        case PortPackPhase::NoSpace: text = Say(L"Falta espaço no disco: libere 10 GB", L"Not enough disk space: free up 10 GB"); color = kRed; break;
        case PortPackPhase::Failed: text = Say(L"Não deu para fazer as texturas em 4K", L"Could not make the 4K textures"); more = Say(L"Tente de novo. Os detalhes estão em jogo.log.", L"Try again. Details are in jogo.log."); color = kRed; break;
        }
        if (PortPackBusy()) {
            std::swprintf(part, std::size(part), L": %d%%", int(p.fraction * 100));
            text += part;
            Gradient(90 * s_, (bottom - 126) * s_, 560 * s_, 8 * s_, {1, 1, 1, 0.2f}, {1, 1, 1, 0.2f});
            Gradient(90 * s_, (bottom - 126) * s_, float(560 * p.fraction) * s_, 8 * s_, {1.0f, 0.70f, 0.17f, 1}, {1.0f, 0.70f, 0.17f, 1});
        }
        Write(text, 90, bottom - 112, 28, color);
        Write(more, 90, bottom - 74, 22, kSoft);
        return true;
    }

    void Move(int step) { chosen_ = (chosen_ + step + int(rows_.size())) % int(rows_.size()); armed_ = -1; }
    void Go(Page page)
    {
        page_ = page;
        chosen_ = first_ = 0;
        armed_ = -1;
        message_.clear();
        if (page == Page::Main || page == Page::Saves || page == Page::Slot || page == Page::Awards) ReadSaves();
        if (page == Page::Photos) photos_ = PhotoList();
        else if (page != Page::Photo) DropPhotos();
        held_ = 0;
        if (page == Page::Copies) copies_ = PortSaveCopies(slot_);
        Rebuild();
    }
    void Welcome(int step)
    {
        if (step == 3 && (disc_.empty() || PortPackNeeds() != PortPackNeed::Textures)) step = 4;
        if (step > 3) {
            PortVideoFirstTimeDone();
            Go(Page::Main);
            return;
        }
        step_ = step;
        Go(Page::Welcome);
        if (step == 0) Select(ID_TONGUE + (PortTextLanguage() ? 1 : 0));
        else if (step == 2) Select(ID_QUALITY + SuggestedPreset(card_));
    }
    void Play(int slot)
    {
        PortContinueSet(slot);
        End(PortLauncherResult::Play);
    }
    void Select(int id) { for (int i = 0; i < int(rows_.size()); i++) if (rows_[i].id == id) chosen_ = i; }
    void End(PortLauncherResult r) { result_ = r; done_ = true; }
    void Tell(bool good, const std::wstring& text) { good_ = good; message_ = text; }

    void Change(int step)
    {
        const int id = rows_[chosen_].id;
        if (rows_[chosen_].value.empty() || rows_[chosen_].kind != Kind::Plain) return;
        if (id == ID_PRESET) {
            const int now = PortVideoPreset();
            PortVideoSetPreset(now < 0 ? 1 : (now + step + 4) % 4);
        } else if (id == ID_MOVIES) PortVideoSetMovies(!PortVideoMovies());
        else if (id == ID_LAUNCHER) PortVideoSetLauncher(!PortVideoLauncher());
        else if (id == ID_MOON) { PortVideoSetGoldMoon(!PortVideoGoldMoon()); Background(); }
        else if (id == ID_MONITOR) {
            const int n = int(monitors_.size()) + 1;
            PortVideoSetMonitor((std::min(PortVideoMonitor(), n - 1) + step + n) % n);
        } else if (id >= ID_INPUT) PortInputOptionStep(id - ID_INPUT, step);
        else if (id >= ID_VIDEO) PortVideoStep(id - ID_VIDEO, step);
    }
    void Confirm()
    {
        const int id = rows_[chosen_].id;
        switch (id) {
        case ID_PLAY: Play(-1); return;
        case ID_CONTINUE: Play(Newest()); return;
        case ID_PLAY_SLOT: Play(slot_); return;
        case ID_GALLERY: Go(Page::Photos); return;
        case ID_CREDITS: Go(Page::Credits); return;
        case ID_PAD: Go(Page::Pad); return;
        case ID_DELETE: if (Armed(id)) DeletePhoto(); return;
        case ID_NEXT: Welcome(step_ + 1); return;
        case ID_NOW: Welcome(4); PortPackStart(disc_); return;
        case ID_TONGUE: case ID_TONGUE + 1:
            if ((PortTextLanguage() != 0) != (id == ID_TONGUE + 1)) PortVideoStep(PORT_VIDEO_LANGUAGE, 1);
            Welcome(1);
            return;
        case ID_QUALITY: case ID_QUALITY + 1: case ID_QUALITY + 2: PortVideoSetPreset(id - ID_QUALITY); Welcome(3); return;
        case ID_DISC: AskDisc(); return;
        case ID_PACK: if (PortPackBusy()) PortPackStop(); else PortPackStart(disc_); return;
        case ID_QUIT: End(PortLauncherResult::Quit); return;
        case ID_SETTINGS: Go(Page::Settings); return;
        case ID_IMAGE: Go(Page::Image); return;
        case ID_SCREEN: Go(Page::Screen); return;
        case ID_SOUND: Go(Page::Sound); return;
        case ID_CONTROLS: Go(Page::Controls); return;
        case ID_FILES: Go(Page::Files); return;
        case ID_SAVES: Go(Page::Saves); return;
        case ID_AWARDS: Go(Page::Awards); return;
        case ID_LEVELS: Go(Page::Levels); return;
        case ID_COPIES: Go(Page::Copies); return;
        case ID_BACK: Back(); return;
        case ID_INFO: return;
        case ID_SLOT: case ID_SLOT + 1: case ID_SLOT + 2: slot_ = id - ID_SLOT; Go(Page::Slot); return;
        case ID_RESET:
            if (!Armed(id)) return;
            PortVideoRestoreAll();
            PortInputRestoreAll();
            Background();
            Tell(true, Say(L"Tudo de volta ao padrão", L"Everything is back to the defaults"));
            return;
        case ID_CHECK: if (PortFileCheckGet().running) PortFileCheckStop(); else PortFileCheckStart(disc_); return;
        case ID_PHOTOS: OpenFolder(PortPhotoFolder()); return;
        case ID_SAVES_FOLDER: OpenFolder(PortSaveFile(0).parent_path()); return;
        case ID_EXPORT: Export(); return;
        case ID_IMPORT: Import(); return;
        default: break;
        }
        if (page_ == Page::Photos && id >= ID_LIST) {
            Go(Page::Photo);
            Show(id - ID_LIST);
        } else if (page_ == Page::Copies && id >= ID_LIST) {
            if (Armed(id)) Replaced(PortSaveReplace(slot_, copies_[id - ID_LIST].file));
        } else if (id < ID_LIST) Change(1);
    }
    // O que não dá para desfazer com uma seta pede Enter duas vezes.
    bool Armed(int id)
    {
        if (armed_ == id) { armed_ = -1; return true; }
        armed_ = id;
        message_.clear();
        return false;
    }
    void Back()
    {
        const auto to = [&](Page page, int id) { Go(page); Select(id); };
        switch (page_) {
        case Page::Main: Select(ID_QUIT); break;
        case Page::Settings: to(Page::Main, ID_SETTINGS); break;
        case Page::Image: to(Page::Settings, ID_IMAGE); break;
        case Page::Screen: to(Page::Settings, ID_SCREEN); break;
        case Page::Sound: to(Page::Settings, ID_SOUND); break;
        case Page::Controls: to(Page::Settings, ID_CONTROLS); break;
        case Page::Files: to(Page::Settings, ID_FILES); break;
        case Page::Saves: to(Page::Main, ID_SAVES); break;
        case Page::Awards: to(Page::Main, ID_AWARDS); break;
        case Page::Photos: to(Page::Main, ID_GALLERY); break;
        case Page::Photo: { const int at = shown_; Go(Page::Photos); chosen_ = std::min(at, int(rows_.size()) - 1); break; }
        case Page::Pad: to(Page::Controls, ID_PAD); break;
        case Page::Credits: to(Page::Settings, ID_CREDITS); break;
        case Page::Welcome: Welcome(step_ == 0 ? 4 : step_ - 1); break;
        case Page::Slot: to(Page::Saves, ID_SLOT + slot_); break;
        case Page::Levels: to(Page::Slot, ID_LEVELS); break;
        case Page::Copies: to(Page::Slot, ID_COPIES); break;
        }
    }

    HWND Owner() { return static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)); }
    void OpenFolder(const std::filesystem::path& folder)
    {
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (std::getenv("SLY_LAUNCHER_KEYS")) return;  // teste
        ShellExecuteW(Owner(), L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    void Replaced(PortSaveResult r)
    {
        Go(Page::Slot);
        if (r == PortSaveResult::Done) Tell(true, Say(L"Pronto. O save anterior está nas cópias.", L"Done. The previous save is among the copies."));
        else if (r == PortSaveResult::NotASave) Tell(false, Say(L"Este arquivo não é um save do jogo, ou está danificado. Nada mudou.", L"This file is not a save from this game, or it is damaged. Nothing changed."));
        else if (r == PortSaveResult::NoCard) Tell(false, Say(L"Abra o jogo uma vez antes, para ele criar os saves.", L"Open the game once first, so that it creates the saves."));
        else Tell(false, Say(L"Não deu para gravar. O save de antes continua lá.", L"Could not write. The save is as it was."));
    }
    void Export()
    {
        wchar_t file[2048] = L"";
        const std::time_t now = std::time(nullptr);
        std::wcsftime(file, 200, (L"Sly Cooper save " + std::to_wstring(slot_ + 1) + L" %Y-%m-%d.slysave").c_str(), std::localtime(&now));
        OPENFILENAMEW o = {};
        o.lStructSize = sizeof o;
        o.hwndOwner = Owner();
        o.lpstrFilter = L"Sly Cooper (*.slysave)\0*.slysave\0";
        o.lpstrDefExt = L"slysave";
        o.lpstrFile = file;
        o.nMaxFile = DWORD(std::size(file));
        o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_HIDEREADONLY | OFN_PATHMUSTEXIST;
        if (const wchar_t* t = _wgetenv(L"SLY_LAUNCHER_FILE")) std::wcsncpy(file, t, std::size(file) - 1);  // teste: sem a caixa do Windows
        else if (!GetSaveFileNameW(&o)) return;
        if (PortSaveExport(slot_, file)) Tell(true, std::wstring(Say(L"Exportado: ", L"Exported: ")) + std::filesystem::path(file).filename().wstring());
        else Tell(false, Say(L"Não deu para exportar", L"Could not export"));
    }
    void Import()
    {
        wchar_t file[2048] = L"";
        OPENFILENAMEW o = {};
        o.lStructSize = sizeof o;
        o.hwndOwner = Owner();
        o.lpstrFilter = L"Sly Cooper (*.slysave)\0*.slysave\0*.*\0*.*\0";
        o.lpstrFile = file;
        o.nMaxFile = DWORD(std::size(file));
        o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (const wchar_t* t = _wgetenv(L"SLY_LAUNCHER_FILE")) std::wcsncpy(file, t, std::size(file) - 1);
        else if (!GetOpenFileNameW(&o)) return;
        Replaced(PortSaveReplace(slot_, file));
        Select(ID_IMPORT);
    }

    void Key(char k)
    {
        Rebuild();
        if (page_ == Page::Photo && (k == 'l' || k == 'r')) { Show(shown_ + (k == 'r' ? 1 : -1)); return; }
        if (page_ == Page::Photos) {  // uma grade: as setas andam em quatro direções
            const int n = int(photos_.size());
            if (k == 'l' || k == 'r') { if (chosen_ < n) chosen_ = std::clamp(chosen_ + (k == 'r' ? 1 : -1), 0, n - 1); return; }
            if (k == 'd' && chosen_ < n) { chosen_ = chosen_ / kAcross == (n - 1) / kAcross ? n : std::min(chosen_ + kAcross, n - 1); return; }
            if (k == 'u' && chosen_ < n) { chosen_ = chosen_ < kAcross ? n + 1 : chosen_ - kAcross; return; }
        }
        switch (k) {
        case 'x': case 'y':  // teste
            if (!fakePad_) break;
            SDL_SetJoystickVirtualButton(fakePad_, SDL_GAMEPAD_BUTTON_SOUTH, k == 'x');
            SDL_SetJoystickVirtualButton(fakePad_, SDL_GAMEPAD_BUTTON_DPAD_LEFT, k == 'x');
            SDL_SetJoystickVirtualButton(fakePad_, SDL_GAMEPAD_BUTTON_EAST, k == 'y');
            SDL_SetJoystickVirtualAxis(fakePad_, SDL_GAMEPAD_AXIS_LEFTX, k == 'x' ? 26000 : 0);
            SDL_SetJoystickVirtualAxis(fakePad_, SDL_GAMEPAD_AXIS_LEFTY, k == 'x' ? -20000 : 0);
            SDL_SetJoystickVirtualAxis(fakePad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, k == 'x' ? 32767 : -32768);
            SDL_SetJoystickVirtualAxis(fakePad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, k == 'x' ? 0 : -32768);
            break;
        case 'u': Move(-1); break;
        case 'd': Move(1); break;
        case 'l': Change(-1); break;
        case 'r': Change(1); break;
        case 'e': Confirm(); break;
        case 'b': Back(); break;
        case 'w': SDL_Delay(1000); break;
        case 'f': while (PortPackBusy()) SDL_Delay(100); break;
        default:
            if (k >= '0' && k <= '9' && k - '0' < int(spots_.size())) {  // teste: o mouse no começo da linha k, e o clique
                const float d = SDL_GetWindowPixelDensity(window_);
                SDL_Event e = {};
                e.type = SDL_EVENT_MOUSE_MOTION;
                e.motion.x = (spots_[k - '0'].x + 40 * s_) / d;
                e.motion.y = (spots_[k - '0'].y + 20 * s_) / d;
                const float x = e.motion.x, y = e.motion.y;
                Event(e);
                e = {};
                e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                e.button.button = SDL_BUTTON_LEFT;
                e.button.x = x;
                e.button.y = y;
                Event(e);
            }
        }
    }

    void TakeDisc(const std::string& file)
    {
        if (rightDisc_(file)) {
            disc_ = file;
            message_.clear();
            Rebuild();
            Select(page_ == Page::Welcome ? ID_NEXT : ID_PLAY);
            if (page_ == Page::Files) Tell(true, std::wstring(Say(L"Disco: ", L"Disc: ")) + std::filesystem::path(Wide(file)).filename().wstring());
        } else Tell(false, Say(L"Este arquivo não é o disco certo", L"This is not the right disc"));
    }
    void AskDisc()
    {
        wchar_t file[2048] = L"";
        OPENFILENAMEW o = {};
        o.lStructSize = sizeof o;
        o.hwndOwner = Owner();
        o.lpstrFilter = L"ISO\0*.iso\0";
        o.lpstrFile = file;
        o.nMaxFile = DWORD(std::size(file));
        o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (GetOpenFileNameW(&o)) TakeDisc(Utf8(file));
    }

    int SpotAt(float x, float y)
    {
        const float density = SDL_GetWindowPixelDensity(window_);
        const SDL_FPoint p{x * density, y * density};
        for (int i = 0; i < int(spots_.size()); i++) if (SDL_PointInRectFloat(&p, &spots_[i])) return i;
        return -1;
    }

    void Event(const SDL_Event& e)
    {
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) padId_ = e.gbutton.which;
            if (page_ == Page::Pad) return;  // o controle está em teste
        }
        switch (e.type) {
        case SDL_EVENT_QUIT: End(PortLauncherResult::Quit); break;
        case SDL_EVENT_DROP_FILE: if ((page_ == Page::Main || page_ == Page::Files || (page_ == Page::Welcome && step_ == 1)) && e.drop.data) TakeDisc(e.drop.data); break;
        case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
        case SDL_EVENT_MOUSE_MOTION: if (const int i = SpotAt(e.motion.x, e.motion.y); i >= 0 && i < int(rows_.size()) && i != chosen_) { chosen_ = i; armed_ = -1; } break;
        case SDL_EVENT_MOUSE_WHEEL: {
            const int step = (e.wheel.y < 0 ? 1 : -1) * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1), to = chosen_ + step;
            if (e.wheel.y != 0 && page_ == Page::Photo) { Key(step > 0 ? 'r' : 'l'); break; }
            if (e.wheel.y != 0 && page_ == Page::Photos) { if (chosen_ + step * kAcross >= 0 && chosen_ < int(photos_.size())) Key(step > 0 ? 'd' : 'u'); else if (step < 0) Key('u'); break; }
            if (e.wheel.y != 0 && to >= 0 && to < int(rows_.size())) Move(step);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (const int i = SpotAt(e.button.x, e.button.y); i >= 0 && i < int(rows_.size())) {
                chosen_ = i;
                // Numa opção, o lado esquerdo do valor (ou o botão direito) volta uma.
                const bool left = e.button.x * SDL_GetWindowPixelDensity(window_) / s_ < 640 && e.button.x * SDL_GetWindowPixelDensity(window_) / s_ > 500;
                if (!rows_[i].value.empty() && rows_[i].kind == Kind::Plain) Change(left || e.button.button == SDL_BUTTON_RIGHT ? -1 : 1);
                else if (e.button.button == SDL_BUTTON_LEFT) Confirm();
            } else if (page_ == Page::Photo && e.button.button == SDL_BUTTON_LEFT) {  // um lado da foto passa à outra
                int w = 0, h = 0;
                SDL_GetWindowSize(window_, &w, &h);
                Key(e.button.x < float(w) / 2 ? 'l' : 'r');
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            switch (e.key.scancode) {
            case SDL_SCANCODE_UP: case SDL_SCANCODE_W: Key('u'); break;
            case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: Key('d'); break;
            case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: Key('l'); break;
            case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: Key('r'); break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
                if (!e.key.repeat && !(e.key.mod & SDL_KMOD_ALT)) Key('e');
                break;
            case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE: if (!e.key.repeat) Key('b'); break;
            case SDL_SCANCODE_DELETE: if (!e.key.repeat && page_ == Page::Photo) { Rebuild(); chosen_ = 0; Confirm(); } break;
            case SDL_SCANCODE_F11: if (!e.key.repeat) PortVideoNoteFullscreen(!PortVideoFullscreen()); break;
            default: break;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: Key('u'); break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: Key('d'); break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: Key('l'); break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: Key('r'); break;
            case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: Key('e'); break;
            case SDL_GAMEPAD_BUTTON_EAST: Key('b'); break;
            default: break;
            }
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            if (e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) break;
            const bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            const char k = e.gaxis.value > 18000 ? (x ? 'r' : 'd') : e.gaxis.value < -18000 ? (x ? 'l' : 'u') : 0;
            char& held = stick_[x ? 0 : 1];
            if (k && k != held) { Key(k); next_ = SDL_GetTicks() + 400; }
            if (k || std::abs(e.gaxis.value) < 12000) held = k;
            break;
        }
        default: break;
        }
    }
    // A alavanca segurada repete, como a tecla.
    void Repeat()
    {
        if (!stick_[1] || SDL_GetTicks() < next_) return;
        Key(stick_[1]);
        next_ = SDL_GetTicks() + 150;
    }

    void Shot()
    {
        const char* dir = std::getenv("SLY_LAUNCHER_SHOTS");
        if (!dir) return;
        if (SDL_Surface* image = SDL_RenderReadPixels(renderer_, nullptr)) {
            char path[1024];
            std::snprintf(path, sizeof path, "%s/tela%02d.bmp", dir, shots_++);
            SDL_SaveBMP(image, path);
            SDL_DestroySurface(image);
        }
    }

    std::string& disc_;
    bool (*rightDisc_)(const std::string&);
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    Texture background_, logo_, icons_;
    std::map<std::pair<std::wstring, int>, Texture> texts_;
    std::vector<Row> rows_;
    std::vector<SDL_FRect> spots_;  // onde cada linha está, em pixels, para o mouse
    std::wstring message_;
    bool good_ = false;  // a mensagem é boa notícia
    std::vector<std::wstring> monitors_;
    Page page_ = Page::Main;
    int slot_ = 0, first_ = 0, armed_ = -1;  // armed_: a linha que espera o segundo Enter
    PortSave saves_[kPortSaveSlots];
    std::vector<PortSaveCopy> copies_;
    std::vector<Photo> photos_;
    std::map<std::wstring, Texture> thumbs_;
    Texture photo_;              // a foto aberta
    std::wstring photoOf_;
    int shown_ = 0, step_ = 0;   // a foto aberta; o passo da primeira vez
    Card card_;
    SDL_JoystickID padId_ = 0;   // o último controle usado
    SDL_Joystick* fakePad_ = nullptr;
    Uint64 held_ = 0;            // desde quando o botão de sair do teste está apertado
    bool rumbled_ = false, leave_ = false;
    float s_ = 1;
    int chosen_ = 0, shots_ = 0;
    bool packDone_ = false, inited_ = false, done_ = false, fullscreen_ = false;
    char stick_[2] = {};
    Uint64 next_ = 0;
    PortLauncherResult result_ = PortLauncherResult::Quit;
};

bool g_played = false;
}  // namespace

bool PortLauncherPlayed() { return g_played; }

PortLauncherResult PortLauncherRun(std::string* disc, bool (*rightDisc)(const std::string&))
{
    // Numa thread só dela: o SDL prende a janela a quem o iniciou, e a do jogo é de outra (host_window.cpp).
    PortLauncherResult result = PortLauncherResult::Unavailable;
    PortVideoBeforeGame(true);
    std::thread([&] { result = Launcher(disc, rightDisc).Run(); }).join();
    PortVideoBeforeGame(false);
    g_played = result == PortLauncherResult::Play;
    return result;
}
