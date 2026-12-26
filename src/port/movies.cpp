// SlyCooperDefinitive — vídeos da história em alta definição: arquivos H.264 feitos do disco do usuário
// (pelo launcher: movie_upscale.cpp), tocados no lugar da imagem original. O jogo continua decodificando o vídeo do disco, que
// dá o som e o tempo; aqui só se troca o que aparece. Sem o arquivo, o quadro do disco é ampliado na hora (Enhance); sem decodificador no Windows ou com "Vídeos HD"
// desligado no launcher, fica o original.
#include "port_movies.h"
#include "port_movie_view.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

#include "port_captions.h"
#include "port_movie_enhance.h"
#include "port_video.h"
#include "port_window.h"

namespace {

// O desenho é 16:9 no meio do quadro 4:3 (linhas 60 a 419 de 480), menos na cena do título, que o ocupa inteiro. Cada uma começa
// num trecho preto e vai até o fim do vídeo.
struct Title { int movie, from; };
constexpr Title kTitles[] = {{4, 1400}, {6, 2365}, {8, 1370}, {10, 1705}, {12, 735}};

struct Frame { int index = 0; std::shared_ptr<std::vector<uint8_t>> data; };
constexpr size_t kAhead = 4;
constexpr int kNone = -2;  // -1 é o vídeo de abertura (logo.mp4)

std::mutex g_lock;
std::condition_variable g_change;
std::thread& g_thread = *new std::thread;  // nunca destruída: o jogo pode fechar no meio de um vídeo
bool g_stop = false, g_done = false;  // g_done: o arquivo acabou ou não abriu
std::deque<Frame> g_queue;
int g_wanted = 0;                     // o quadro que o jogo já mostrou
uint32_t g_w = 0, g_h = 0;            // do vídeo aberto
int g_movie = kNone, g_next = 0;
Frame g_shown;                        // o que está na tela (g_shownW x g_shownH)
uint32_t g_shownW = 0, g_shownH = 0;
int g_shownMovie = kNone;
bool g_ended = false;
int g_sinceEnd = 0;
uint32_t g_endBase = 0;
std::vector<uint8_t> g_thumb;         // SLY_MOVIE_LOG: o quadro do disco em 40x30, para conferir a sincronia

bool Log()
{
    static const bool on = std::getenv("SLY_MOVIE_LOG") != nullptr;
    return on;
}

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    T** Out() { return &p; }
};

// O Media Foundation é carregado em tempo de execução: há edições do Windows sem ele.
struct Foundation {
    decltype(&MFStartup) startup = nullptr;
    decltype(&MFShutdown) shutdown = nullptr;
    decltype(&MFCreateMediaType) mediaType = nullptr;
    decltype(&MFCreateSourceReaderFromURL) reader = nullptr;
    HRESULT(WINAPI* coInit)(LPVOID, DWORD) = nullptr;
    void(WINAPI* coDone)() = nullptr;
    bool ok = false;
};
const Foundation& Mf()
{
    static const Foundation f = [] {
        Foundation m;
        HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll"), ole = LoadLibraryW(L"ole32.dll");
        auto get = [](HMODULE dll, const char* name, auto* to) {
            if (dll) *to = reinterpret_cast<std::remove_pointer_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
            return *to != nullptr;
        };
        m.ok = get(plat, "MFStartup", &m.startup) && get(plat, "MFShutdown", &m.shutdown) && get(plat, "MFCreateMediaType", &m.mediaType) &&
               get(rw, "MFCreateSourceReaderFromURL", &m.reader) && get(ole, "CoInitializeEx", &m.coInit) && get(ole, "CoUninitialize", &m.coDone);
        return m;
    }();
    return f;
}

bool CopyFrame(IMFSample* sample, uint32_t w, uint32_t h, std::vector<uint8_t>* out)
{
    Com<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.Out()))) return false;
    out->resize(size_t(w) * h * 3 / 2);
    auto copy = [&](const BYTE* from, LONG pitch) {
        for (uint32_t y = 0; y < h * 3 / 2; y++) std::copy_n(from + size_t(y) * pitch, w, out->data() + size_t(y) * w);
    };
    Com<IMF2DBuffer> flat;
    BYTE* data = nullptr;
    LONG pitch = 0;
    if (SUCCEEDED(buffer->QueryInterface(IID_IMF2DBuffer, reinterpret_cast<void**>(flat.Out()))) && SUCCEEDED(flat->Lock2D(&data, &pitch))) {
        const bool good = pitch >= LONG(w);
        if (good) copy(data, pitch);
        flat->Unlock2D();
        return good;
    }
    DWORD size = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &size))) return false;
    const bool good = size >= out->size();
    if (good) copy(data, LONG(w));
    buffer->Unlock();
    return good;
}

void Decode(const std::wstring& path)
{
    const Foundation& mf = Mf();
    Com<IMFSourceReader> reader;
    Com<IMFMediaType> want, have;
    const DWORD stream = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    UINT64 size = 0;
    HRESULT r = mf.reader(path.c_str(), nullptr, reader.Out());
    if (SUCCEEDED(r)) r = mf.mediaType(want.Out());
    if (SUCCEEDED(r)) r = want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(r)) r = want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(r)) r = reader->SetCurrentMediaType(stream, nullptr, want.p);
    if (SUCCEEDED(r)) r = reader->GetCurrentMediaType(stream, have.Out());
    if (SUCCEEDED(r)) r = have->GetUINT64(MF_MT_FRAME_SIZE, &size);
    const uint32_t w = uint32_t(size >> 32), h = uint32_t(size);
    // Altura múltipla de 16: a do decodificador, com a cor logo depois do brilho.
    if (FAILED(r) || !w || !h || w % 4 || h % 16 || w > 4096 || h > 4096) {
        std::fprintf(stderr, "[vídeo HD] não abriu (0x%08lX, %ux%u): fica o original\n", (unsigned long)r, w, h);
        return;
    }
    { std::lock_guard<std::mutex> l(g_lock); g_w = w; g_h = h; }
    for (int index = 0;;) {
        {
            std::unique_lock<std::mutex> l(g_lock);
            g_change.wait(l, [] { return g_stop || g_queue.size() < kAhead; });
            if (g_stop) return;
        }
        DWORD flags = 0;
        Com<IMFSample> sample;
        r = reader->ReadSample(stream, 0, nullptr, &flags, nullptr, sample.Out());
        if (FAILED(r) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) return;
        if (!sample.p) continue;
        Frame f;
        f.index = index++;
        f.data = std::make_shared<std::vector<uint8_t>>();
        if (!CopyFrame(sample.p, w, h, f.data.get())) return;
        std::lock_guard<std::mutex> l(g_lock);
        g_queue.push_back(std::move(f));
        while (g_queue.size() > 1 && g_queue[1].index <= g_wanted) g_queue.pop_front();  // atrasado: só o mais novo interessa
        g_change.notify_all();
    }
}

void Run(std::wstring path)
{
    const Foundation& mf = Mf();
    const bool com = SUCCEEDED(mf.coInit(nullptr, COINIT_MULTITHREADED));
    if (SUCCEEDED(mf.startup(MF_VERSION, MFSTARTUP_LITE))) {
        Decode(path);
        mf.shutdown();
    }
    if (com) mf.coDone();
    std::lock_guard<std::mutex> l(g_lock);
    g_done = true;
    g_change.notify_all();
}

void StopThread()
{
    if (!g_thread.joinable()) return;
    { std::lock_guard<std::mutex> l(g_lock); g_stop = true; g_change.notify_all(); }
    g_thread.join();
}

bool TitleScene(int movie, int index)
{
    for (const Title& t : kTitles)
        if (t.movie == movie) return index >= t.from;
    return false;
}

// A parte desenhada do quadro, em linhas de 480.
void Region(int movie, int index, float* top, float* bottom)
{
    *top = 60;
    *bottom = 420;
    if (TitleScene(movie, index)) { *top = 0; *bottom = 480; }
    else if (movie == 0) { *top = 64; *bottom = 401; }  // o primeiro é mais baixo e fora do centro
}

// O maior quadro na proporção da tela que mostra a parte desenhada inteira.
void FitView(int movie, int index, uint32_t w, uint32_t h, PortMovieView* v)
{
    const float aspect = 4.0f / 3.0f * g_portWideScale;
    float top, bottom;
    Region(movie, index, &top, &bottom);
    const float regionH = (bottom - top) * h / 480;
    v->outH = aspect > 1.34f ? 1080 : 1440;
    v->outW = uint32_t(v->outH * aspect + 0.5f) & ~1u;
    v->step = std::max(float(w) / v->outW, regionH / v->outH);
    v->x0 = (w - v->outW * v->step) / 2;
    v->y0 = ((top + bottom) * h / 480 - v->outH * v->step) / 2;
}

// ---- sem o arquivo: o quadro do disco, ampliado na hora
bool g_live = false;       // o vídeo aberto é ampliado aqui
bool g_tooSlow = false;    // este PC não dá conta: fica o original até fechar o jogo
int g_liveFrames = 0;
double g_liveMs = 0;

const int16_t* Filters()
{
    static const int16_t* table = [] {
        const HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(102), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
        return r && SizeofResource(nullptr, r) == kEnhanceTable * 2 ? static_cast<const int16_t*>(LockResource(LoadResource(nullptr, r))) : nullptr;
    }();
    return table;
}

// `picture`: blocos de 16x16 RGBA, coluna por coluna, 640x480.
std::shared_ptr<std::vector<uint8_t>> Enhance(const unsigned char* picture, int movie, int index)
{
    constexpr int w = 640, h = 480, bw = w * kEnhanceZoom, bh = h * kEnhanceZoom, kThreads = 3;
    static std::vector<uint8_t> luma(w * h);
    static std::vector<int16_t> chroma(size_t(w) * h * 2);
    static EnhancePlane plane;
    float top, bottom;
    Region(movie, index, &top, &bottom);
    const int from = std::max(int(top) - 2, 0) & ~1, to = std::min((int(bottom) + 3) & ~1, h);  // fora do desenho é preto
    auto run = [&](auto part) {
        std::thread others[kThreads - 1];
        for (int k = 1; k < kThreads; k++) others[k - 1] = std::thread(part, from + (to - from) * k / kThreads, from + (to - from) * (k + 1) / kThreads);
        part(from, from + (to - from) / kThreads);
        for (std::thread& t : others) t.join();
    };
    std::fill(luma.begin(), luma.end(), uint8_t(16));
    std::fill(chroma.begin(), chroma.end(), int16_t(128));
    run([&](int a, int b) {
        for (int y = a; y < b; y++)
            for (int x = 0; x < w; x++) {
                const unsigned char* p = picture + ((size_t(x >> 4) * (h / 16) + (y >> 4)) * 256 + (y & 15) * 16 + (x & 15)) * 4;
                const size_t at = size_t(y) * w + x;
                luma[at] = uint8_t((11966 * p[0] + 40254 * p[1] + 4064 * p[2] + (16 << 16) + 32768) >> 16);
                chroma[at * 2] = int16_t((-6596 * p[0] - 22189 * p[1] + 28784 * p[2] + (128 << 16) + 32768) >> 16);
                chroma[at * 2 + 1] = int16_t((28784 * p[0] - 26145 * p[1] - 2639 * p[2] + (128 << 16) + 32768) >> 16);
            }
    });
    plane.Set(luma.data(), w, h);
    auto out = std::make_shared<std::vector<uint8_t>>(size_t(bw) * bh * 3 / 2, uint8_t(16));
    std::fill(out->begin() + bw * bh, out->end(), uint8_t(128));
    run([&](int a, int b) {
        EnhanceRows(plane, a, b, Filters(), out->data());
        // A cor não tem linhas finas: basta interpolar. Lugar da amostra (i, j) no quadro do disco: (2i - 1) / 3 e (4j - 1) / 6.
        for (int j = (a * 3 + 1) / 2; j < (b * 3 + 1) / 2; j++) {
            const int sy = std::max(4 * j - 1, 0), y0 = std::min(sy / 6, h - 1), y1 = std::min(y0 + 1, h - 1), fy = sy % 6;
            uint8_t* o = out->data() + size_t(bw) * (bh + j);
            for (int i = 0; i < bw / 2; i++) {
                const int sx = std::max(2 * i - 1, 0), x0 = sx / 3, x1 = std::min(x0 + 1, w - 1), fx = sx % 3;
                for (int k = 0; k < 2; k++) {
                    auto c = [&](int y, int x) { return int(chroma[(size_t(y) * w + x) * 2 + k]); };
                    *o++ = uint8_t(((c(y0, x0) * (3 - fx) + c(y0, x1) * fx) * (6 - fy) + (c(y1, x0) * (3 - fx) + c(y1, x1) * fx) * fy + 9) / 18);
                }
            }
        }
    });
    return out;
}

}  // namespace

void PortMovieBegin(int movie)
{
    StopThread();
    const char* dir = std::getenv("SLY_VIDEOS");
    char name[16];
    if (movie < 0) std::snprintf(name, sizeof name, "logo.mp4");
    else std::snprintf(name, sizeof name, "%02d.mp4", movie);
    std::error_code ec;
    std::filesystem::path path;
    if (dir && *dir) path = std::filesystem::absolute(std::filesystem::u8path(dir) / name, ec);
    const bool open = PortVideoMovies() && !path.empty() && std::filesystem::exists(path, ec) && Mf().ok;
    std::unique_lock<std::mutex> l(g_lock);
    g_queue.clear();
    g_stop = false;
    g_done = !open;
    g_wanted = g_next = 0;
    g_movie = open ? movie : kNone;
    g_w = g_h = 0;
    g_live = !open && PortVideoMovies() && !g_tooSlow && Filters();
    if (g_live) {
        g_movie = movie;
        g_w = 640 * kEnhanceZoom;
        g_h = 480 * kEnhanceZoom;
        g_liveFrames = 0;
        g_liveMs = 0;
        std::fprintf(stderr, "[vídeo HD] %s: do disco, ampliado na hora\n", name);
    }
    if (!open) return;
    g_thread = std::thread(Run, path.wstring());
    g_change.wait_for(l, std::chrono::milliseconds(1500), [] { return g_done || !g_queue.empty(); });
    std::fprintf(stderr, "[vídeo HD] %s: %ux%u\n", name, g_w, g_h);
}

void PortMoviePicture(const unsigned char* picture, int width, int height, int index)
{
    if (g_live && width == 640 && height == 480) {  // g_live só muda nesta thread, a do jogo
        const auto t0 = std::chrono::steady_clock::now();
        Frame f;
        f.index = index;
        f.data = Enhance(picture, g_movie, index);
        g_liveMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard<std::mutex> l(g_lock);
        g_queue.push_back(std::move(f));
        if (++g_liveFrames % 60 == 0) {
            if (Log()) std::fprintf(stderr, "[vídeo HD] ampliar: %.1f ms por quadro\n", g_liveMs / 60);
            if (g_liveMs / 60 > 14) {  // o jogo ainda precisa decodificar, em 33 ms por quadro
                std::fprintf(stderr, "[vídeo HD] ampliar leva %.0f ms por quadro neste PC: fica o original\n", g_liveMs / 60);
                g_tooSlow = true;
                g_live = false;
                g_queue.clear();
                g_movie = kNone;
            }
            g_liveMs = 0;
        }
    }
    std::lock_guard<std::mutex> l(g_lock);
    g_next = index;
    if (!Log() || g_movie == kNone || width < 640 || height < 480) return;
    g_thumb.resize(40 * 30);
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 40; x++) {
            // blocos de 16x16 RGBA, coluna por coluna; a média de cada um
            const unsigned char* p = picture + (size_t(x) * (height / 16) + y) * 1024;
            unsigned sum = 0;
            for (int i = 0; i < 256; i++) sum += p[i * 4] * 54 + p[i * 4 + 1] * 183 + p[i * 4 + 2] * 19;
            g_thumb[size_t(y) * 40 + x] = uint8_t(sum / 65536);
        }
}

void PortMovieShown(void)
{
    std::lock_guard<std::mutex> l(g_lock);
    if (g_movie == kNone) {
        g_shown = Frame{};
        return;
    }
    g_wanted = g_next;
    while (g_queue.size() > 1 && g_queue[1].index <= g_wanted) g_queue.pop_front();
    if (!g_queue.empty() && g_queue.front().index <= g_wanted) {
        Frame f = std::move(g_queue.front());
        g_queue.pop_front();
        PortMovieView v;
        FitView(g_movie, f.index, g_w, g_h, &v);
        if (Log() && f.index % 60 == 0 && f.index == g_wanted && g_thumb.size() == 1200) {
            double diff = 0;
            for (uint32_t i = 0; i < 1200; i++) {
                const uint32_t bw = g_w / 40, bh = g_h / 30;
                double sum = 0;
                for (uint32_t y = 2; y < bh; y += 4)
                    for (uint32_t x = 2; x < bw; x += 4) sum += (*f.data)[size_t(i / 40 * bh + y) * g_w + i % 40 * bw + x];
                diff += std::abs((sum / (bw / 4) / (bh / 4) - 16) * 255 / 219 - g_thumb[i]);
            }
            std::fprintf(stderr, "[vídeo HD] quadro %d: diferença média para o do disco %.2f de 255\n", f.index, diff / 1200);
        }
        // A legenda dentro do desenho; na tela 4:3, na faixa preta de baixo, como no original.
        float top, bottom;
        Region(g_movie, f.index, &top, &bottom);
        const float end = v.y0 + v.outH * v.step, edge = bottom * g_h / 480;
        PortCaptionMovieHd(f.data->data(), int(g_w), int(g_h), int(end >= g_h ? float(g_h) : std::min(end, edge)), f.index, g_movie);
        g_shown = std::move(f);
        g_shownW = g_w;
        g_shownH = g_h;
        g_shownMovie = g_movie;
    } else if (Log()) {
        std::fprintf(stderr, "[vídeo HD] quadro %d atrasado\n", g_wanted);
    }
    g_ended = false;
    g_change.notify_all();
}

void PortMovieEnd(void)
{
    StopThread();
    std::lock_guard<std::mutex> l(g_lock);
    g_queue.clear();
    g_live = false;
    g_movie = kNone;
    g_ended = true;
    g_sinceEnd = 0;
}

bool PortMovieCurrent(uint32_t shownBase, PortMovieView* view)
{
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_shown.data) return false;
    if (g_ended) {
        if (++g_sinceEnd <= 3) g_endBase = shownBase;  // a última troca de quadro do próprio vídeo
        else if (shownBase != g_endBase) { g_shown = Frame{}; return false; }
    }
    if (!PortVideoMovies()) return false;
    view->nv12 = g_shown.data;
    view->w = g_shownW;
    view->h = g_shownH;
    FitView(g_shownMovie, g_shown.index, g_shownW, g_shownH, view);
    return true;
}
