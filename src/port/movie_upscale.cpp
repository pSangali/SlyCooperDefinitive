// SlyCooperDefinitive — faz os vídeos em HD no computador de quem joga: lê os do disco (mpeg2_movie.cpp), amplia cada quadro 3x com
// o Real-ESRGAN (ferramentas/, programa à parte, de licença livre) e grava em H.264 com o Media Foundation do Windows.
//
// Em lotes de kBatch quadros: enquanto a placa amplia um, o anterior é gravado. Um vídeo só vai para a pasta depois de inteiro;
// interrompido, recomeça ele, e os prontos ficam. Os tempos não importam: movies.cpp conta os quadros.
#include "port_movie_upscale.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>
#include <type_traits>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIW_WINDOWS_UTF8
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "libs/stb_image.h"
#include "libs/stb_image_write.h"
#pragma clang diagnostic pop

#include "port_mpeg2.h"
#include "port_process.h"

namespace fs = std::filesystem;

namespace {
// Onde cada vídeo está no disco SCUS-97198: setor, bytes e quadros. Os números são os do jogo (g_movieKeys); -1 é a abertura.
struct Movie { int id; uint32_t sector, bytes; int frames; };
constexpr Movie kMovies[kPortMovieCount] = {
    {-1, 1010196, 11223044, 409},   {0, 20479, 89325572, 3259},   {4, 424945, 50872324, 1856},  {5, 892652, 37715972, 1376}, {6, 498143, 74596356, 2721},
    {7, 379532, 38502404, 1405},    {8, 986988, 46710788, 1703},  {9, 205873, 25214980, 920},   {10, 956659, 62111748, 2266}, {11, 1051794, 42270724, 1546},
    {12, 875389, 29868036, 1089},   {13, 1299497, 88932356, 3243}, {14, 399344, 39878660, 1455}};
constexpr int kZoom = 3, kBatch = 150;
constexpr UINT32 kBitrate = 16000000;

std::wstring NameOf(int id)
{
    wchar_t name[16];
    if (id < 0) return L"logo.mp4";
    std::swprintf(name, 16, L"%02d.mp4", id);
    return name;
}
std::wstring FrameName(int i) { wchar_t n[16]; std::swprintf(n, 16, L"%05d.png", i); return n; }

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    T** Out() { return &p; }
};

// Carregado em tempo de execução, como em movies.cpp: há edições do Windows sem ele.
struct Foundation {
    decltype(&MFStartup) startup = nullptr;
    decltype(&MFShutdown) shutdown = nullptr;
    decltype(&MFCreateMediaType) mediaType = nullptr;
    decltype(&MFCreateAttributes) attributes = nullptr;
    decltype(&MFCreateSample) sample = nullptr;
    decltype(&MFCreateMemoryBuffer) buffer = nullptr;
    decltype(&MFCreateSinkWriterFromURL) writer = nullptr;
    HRESULT(WINAPI* coInit)(LPVOID, DWORD) = nullptr;
    void(WINAPI* coDone)() = nullptr;
    bool ok = false, com = false;

    Foundation()
    {
        const HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll"), ole = LoadLibraryW(L"ole32.dll");
        auto get = [](HMODULE dll, const char* name, auto* to) {
            if (dll) *to = reinterpret_cast<std::remove_pointer_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
            return *to != nullptr;
        };
        if (!(get(plat, "MFStartup", &startup) && get(plat, "MFShutdown", &shutdown) && get(plat, "MFCreateMediaType", &mediaType) &&
              get(plat, "MFCreateAttributes", &attributes) && get(plat, "MFCreateSample", &sample) && get(plat, "MFCreateMemoryBuffer", &buffer) &&
              get(rw, "MFCreateSinkWriterFromURL", &writer) && get(ole, "CoInitializeEx", &coInit) && get(ole, "CoUninitialize", &coDone)))
            return;
        com = SUCCEEDED(coInit(nullptr, COINIT_MULTITHREADED));
        ok = SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
    }
    ~Foundation()
    {
        if (ok) shutdown();
        if (com) coDone();
    }
};

class Encoder {
public:
    explicit Encoder(const Foundation& mf) : mf_(mf) {}
    // O codificador da placa de vídeo, se houver; senão, o do Windows.
    bool Open(const fs::path& file, uint32_t w, uint32_t h) { return Try(file, w, h, true) || Try(file, w, h, false); }
    bool Write(const std::vector<uint8_t>& nv12)
    {
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        BYTE* to = nullptr;
        if (FAILED(mf_.buffer(DWORD(nv12.size()), buffer.Out())) || FAILED(buffer->Lock(&to, nullptr, nullptr))) return false;
        std::memcpy(to, nv12.data(), nv12.size());
        buffer->Unlock();
        buffer->SetCurrentLength(DWORD(nv12.size()));
        if (FAILED(mf_.sample(sample.Out())) || FAILED(sample->AddBuffer(buffer.p))) return false;
        const LONGLONG at = LONGLONG(count_) * 10000000 * 1001 / 30000, next = LONGLONG(count_ + 1) * 10000000 * 1001 / 30000;
        sample->SetSampleTime(at);
        sample->SetSampleDuration(next - at);
        count_++;
        return SUCCEEDED(writer_->WriteSample(stream_, sample.p));
    }
    bool Close()
    {
        const bool ok = writer_ && SUCCEEDED(writer_->Finalize());
        Drop();
        return ok;
    }
    void Drop() { if (writer_) writer_->Release(); writer_ = nullptr; }
    ~Encoder() { Drop(); }

private:
    bool Type(IMFMediaType* t, const GUID& format, uint32_t w, uint32_t h)
    {
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, format);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        t->SetUINT64(MF_MT_FRAME_SIZE, UINT64(w) << 32 | h);
        t->SetUINT64(MF_MT_FRAME_RATE, UINT64(30000) << 32 | 1001);
        t->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, UINT64(1) << 32 | 1);
        t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        return true;
    }
    bool Try(const fs::path& file, uint32_t w, uint32_t h, bool hardware)
    {
        Drop();
        count_ = 0;
        Com<IMFAttributes> options;
        Com<IMFMediaType> out, in;
        HRESULT r = mf_.attributes(options.Out(), 2);
        if (SUCCEEDED(r)) {
            options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware);
            options->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
            r = mf_.writer(file.c_str(), nullptr, options.p, &writer_);
        }
        if (SUCCEEDED(r)) r = mf_.mediaType(out.Out());
        if (SUCCEEDED(r)) {
            Type(out.p, MFVideoFormat_H264, w, h);
            out->SetUINT32(MF_MT_AVG_BITRATE, kBitrate);
            out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
            r = writer_->AddStream(out.p, &stream_);
        }
        if (SUCCEEDED(r)) r = mf_.mediaType(in.Out());
        if (SUCCEEDED(r)) {
            Type(in.p, MFVideoFormat_NV12, w, h);
            r = writer_->SetInputMediaType(stream_, in.p, nullptr);
        }
        if (SUCCEEDED(r)) r = writer_->BeginWriting();
        if (FAILED(r)) std::fprintf(stderr, "[vídeos] codificador %s: 0x%08lX\n", hardware ? "da placa" : "do Windows", (unsigned long)r);
        return SUCCEEDED(r);
    }

    const Foundation& mf_;
    IMFSinkWriter* writer_ = nullptr;
    DWORD stream_ = 0;
    int count_ = 0;
};

uint8_t Byte(int v) { return uint8_t(std::clamp(v, 0, 255)); }

// YCbCr do vídeo (BT.601, 16 a 235) para RGB, com a cor interpolada: na horizontal ela fica sobre a coluna par; na vertical, entre linhas.
void ToRgb(const Mpeg2Movie::Picture& p, int w, int h, std::vector<uint8_t>* rgb)
{
    rgb->resize(size_t(w) * h * 3);
    const int cw = w / 2, ch = h / 2;
    for (int y = 0; y < h; y++) {
        const int row0 = y / 2, row1 = std::clamp(y & 1 ? row0 + 1 : row0 - 1, 0, ch - 1);
        for (int x = 0; x < w; x++) {
            const int a = x / 2, b = std::min(a + (x & 1), cw - 1);
            auto chroma = [&](const std::vector<uint8_t>& c) {
                return (3 * (c[size_t(row0) * cw + a] + c[size_t(row0) * cw + b]) + c[size_t(row1) * cw + a] + c[size_t(row1) * cw + b] - 1024);  // 8x
            };
            const int l = (p.y[size_t(y) * w + x] - 16) * 76309, u = chroma(p.u), v = chroma(p.v);
            uint8_t* o = &(*rgb)[(size_t(y) * w + x) * 3];
            o[0] = Byte((l + v * 13075 + 32768) >> 16);
            o[1] = Byte((l - u * 3209 - v * 6660 + 32768) >> 16);
            o[2] = Byte((l + u * 16525 + 32768) >> 16);
        }
    }
}

// RGB para NV12 em BT.709, 16 a 235.
void ToNv12(const uint8_t* rgb, int w, int h, std::vector<uint8_t>* out)
{
    out->resize(size_t(w) * h * 3 / 2);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = rgb + (size_t(y) * w + x) * 3;
            (*out)[size_t(y) * w + x] = uint8_t((11966 * p[0] + 40254 * p[1] + 4064 * p[2] + (16 << 16) + 32768) >> 16);
        }
    uint8_t* c = out->data() + size_t(w) * h;
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2, c += 2) {
            int s[3] = {};
            for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) s[k] += rgb[(size_t(y + i / 2) * w + x + i % 2) * 3 + k];
            c[0] = uint8_t((-6596 * s[0] - 22189 * s[1] + 28784 * s[2] + (128 << 18) + 131072) >> 18);
            c[1] = uint8_t((28784 * s[0] - 26145 * s[1] - 2639 * s[2] + (128 << 18) + 131072) >> 18);
        }
}

std::vector<uint8_t> ReadAll(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::vector<uint8_t> d(size_t(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
    return f ? d : std::vector<uint8_t>{};
}

bool WritePng(const fs::path& path, const std::vector<uint8_t>& rgb, int w, int h)
{
    std::ofstream f(path, std::ios::binary);
    stbi_write_png_to_func([](void* to, void* data, int size) { static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), size); }, &f, w, h, 3, rgb.data(), w * 3);
    f.close();
    return bool(f);
}

// Lê os quadros ampliados (3 por vez, em threads) e os grava em ordem. false se falta algum.
bool EncodeBatch(const fs::path& folder, int count, int w, int h, Encoder& encoder, const std::atomic<bool>& stop)
{
    constexpr int kThreads = 3;
    for (int i = 0; i < count; i += kThreads) {
        if (stop) return false;
        std::vector<uint8_t> frames[kThreads];
        std::thread threads[kThreads];
        const int n = std::min(kThreads, count - i);
        for (int k = 0; k < n; k++)
            threads[k] = std::thread([&, k] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                const std::vector<uint8_t> file = ReadAll(folder / FrameName(i + k));
                int iw = 0, ih = 0, comp = 0;
                stbi_uc* p = file.empty() ? nullptr : stbi_load_from_memory(file.data(), int(file.size()), &iw, &ih, &comp, 3);
                if (p && iw == w && ih == h) ToNv12(p, w, h, &frames[k]);
                stbi_image_free(p);
            });
        for (int k = 0; k < n; k++) threads[k].join();
        for (int k = 0; k < n; k++) if (frames[k].empty() || !encoder.Write(frames[k])) return false;
    }
    return true;
}

bool MakeOne(const Movie& movie, const fs::path& iso, const fs::path& tools, const fs::path& work, const fs::path& to, const Foundation& mf,
             const std::atomic<bool>& stop, const std::function<void(int)>& progress)
{
    std::error_code ec;
    Mpeg2Movie video;
    {
        std::ifstream f(iso, std::ios::binary);
        std::vector<uint8_t> data(movie.bytes);
        f.seekg(std::streamoff(movie.sector) * 2048);
        if (!f.read(reinterpret_cast<char*>(data.data()), movie.bytes) || !video.Open(data) || video.Count() != movie.frames) return false;
    }
    const int w = video.Width(), h = video.Height(), bigW = w * kZoom, bigH = h * kZoom;
    const fs::path file = work / NameOf(movie.id);
    fs::remove(file, ec);
    Encoder encoder(mf);
    if (!encoder.Open(file, uint32_t(bigW), uint32_t(bigH))) return false;

    std::thread writer;
    bool written = true, ok = true;
    int done = 0;
    for (int batch = 0; ok && !stop && done < movie.frames; batch++) {
        // Duas pastas de cada, em revezamento: uma sendo ampliada, a outra sendo gravada.
        const std::wstring side = batch % 2 ? L"b" : L"a";
        const fs::path small = work / (L"p" + side), big = work / (L"g" + side);
        for (const fs::path& d : {small, big}) { fs::remove_all(d, ec); fs::create_directories(d, ec); }
        Mpeg2Movie::Picture picture;
        std::vector<uint8_t> rgb;
        int n = 0;
        for (; n < kBatch && !stop && video.Next(&picture); n++) {
            ToRgb(picture, w, h, &rgb);
            if (!WritePng(small / FrameName(n), rgb, w, h)) { ok = false; break; }
        }
        if (!n || stop || !ok) break;
        const int base = done;
        const int code = PortRunHidden(tools / L"realesrgan-ncnn-vulkan.exe",
                                       L"-i p" + side + L" -o g" + side + L" -n realesr-animevideov3 -s 3 -m models -j 1:2:2", work, stop, [&] {
                                           int ready = 0;
                                           for (fs::directory_iterator it(big, ec), end; !ec && it != end; it.increment(ec)) ready++;
                                           progress(base + std::min(ready, n));
                                       });
        if (writer.joinable()) writer.join();
        if (code != 0 || !written) { if (!stop) std::fprintf(stderr, "[vídeos] ampliador: código %d\n", code); ok = false; break; }
        writer = std::thread([&, n, big] { written = EncodeBatch(big, n, bigW, bigH, encoder, stop); });
        done += n;
    }
    if (writer.joinable()) writer.join();
    if (stop || !ok || !written || video.Broken() || done != movie.frames || !encoder.Close()) {
        encoder.Drop();
        fs::remove(file, ec);
        return false;
    }
    fs::rename(file, to / NameOf(movie.id), ec);
    return !ec;
}
}  // namespace

fs::path PortMovieTools(const fs::path& exeDir)
{
    std::error_code ec;
    const fs::path dir = exeDir / L"ferramentas";
    return fs::exists(dir / L"realesrgan-ncnn-vulkan.exe", ec) && fs::exists(dir / L"models" / L"realesr-animevideov3-x3.bin", ec) ? dir : fs::path{};
}

int PortMoviesReady(const fs::path& folder)
{
    std::error_code ec;
    int n = 0;
    for (const Movie& m : kMovies) n += fs::exists(folder / NameOf(m.id), ec);
    return n;
}

PortMovieResult PortMoviesMake(const fs::path& iso, const fs::path& tools, const fs::path& folder, const std::atomic<bool>& stop,
                               const std::function<void(int, int)>& progress)
{
    std::error_code ec;
    const fs::path work = folder / L"_fazendo";
    fs::remove_all(work, ec);  // sobras de uma vez interrompida
    fs::create_directories(work, ec);
    const fs::space_info space = fs::space(work, ec);
    if (ec || space.available < 5ull << 30) return PortMovieResult::NoSpace;
    fs::copy(tools / L"models", work / L"models", ec);  // caminho relativo, sem acentos; o ampliador exige o nome "models"

    int all = 0, done = 0;
    for (const Movie& m : kMovies) all += m.frames;
    bool ok = !ec;
    {
        const Foundation mf;
        ok = ok && mf.ok;
        const char* only = std::getenv("SLY_MOVIES_ONLY");  // teste: um só, pelo número
        for (const Movie& m : kMovies) {
            if (!ok || stop) break;
            if (!fs::exists(folder / NameOf(m.id), ec) && !(only && std::atoi(only) != m.id)) {
                const ULONGLONG t = GetTickCount64();
                ok = MakeOne(m, iso, tools, work, folder, mf, stop, [&](int n) { progress(done + n, all); });
                if (ok) std::fprintf(stderr, "[vídeos] %ls: %d quadros em %llu s\n", NameOf(m.id).c_str(), m.frames, (GetTickCount64() - t) / 1000);
                else if (!stop) std::fprintf(stderr, "[vídeos] %ls não saiu\n", NameOf(m.id).c_str());
            }
            done += m.frames;
            progress(done, all);
        }
    }
    fs::remove_all(work, ec);
    return stop ? PortMovieResult::Stopped : ok ? PortMovieResult::Done : PortMovieResult::Failed;
}
