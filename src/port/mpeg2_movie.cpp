// SlyCooperDefinitive — leitor dos vídeos do disco. O jogo tem o dele (a biblioteca do PS2, sobre ipu.cpp), preso ao tempo e à
// memória do console; este serve ao launcher, antes de o jogo abrir. Referência: ISO/IEC 13818-2.
#include "port_mpeg2.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "port_mpeg_tables.h"

namespace {
constexpr uint8_t kIntra[64] = {8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
                                22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};

void Idct(const int* in, int* out)
{
    static const auto cosines = [] {
        std::array<std::array<float, 8>, 8> c{};
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++) c[x][u] = float((u ? 0.5 : std::sqrt(0.125)) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16));
        return c;
    }();
    float t[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) s += cosines[x][u] * float(in[y * 8 + u]);
            t[y * 8 + x] = s;
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int v = 0; v < 8; v++) s += cosines[y][v] * t[v * 8 + x];
            out[y * 8 + x] = int(std::floor(s + 0.5f));
        }
}
}  // namespace

uint32_t Mpeg2Movie::Peek(int n) const  // até 25 bits
{
    const size_t at = bit_ >> 3;
    uint32_t v = 0;
    for (size_t i = 0; i < 4; i++) v = v << 8 | (at + i < es_.size() ? es_[at + i] : 0);
    return n ? (v << (bit_ & 7)) >> (32 - n) : 0;
}

bool Mpeg2Movie::Open(const std::vector<uint8_t>& d)
{
    *this = Mpeg2Movie{};
    es_.reserve(d.size());
    for (size_t p = 0; p + 14 <= d.size();) {  // fluxo de programa: só os pacotes de vídeo (E0)
        if (d[p] || d[p + 1] || d[p + 2] != 1) { p++; continue; }
        const uint8_t id = d[p + 3];
        if (id == 0xB9) break;
        if (id == 0xBA) { p += 14 + (d[p + 13] & 7); continue; }
        if (id < 0xBB) { p += 4; continue; }
        const size_t end = std::min(p + 6 + (size_t(d[p + 4]) << 8 | d[p + 5]), d.size()), from = p + 9 + d[p + 8];
        if (id == 0xE0 && from < end) es_.insert(es_.end(), d.begin() + from, d.begin() + end);
        p = end;
    }
    if (es_.size() < 12 || es_[2] != 1 || es_[3] != 0xB3) return false;
    w_ = es_[4] << 4 | es_[5] >> 4;
    h_ = (es_[5] & 15) << 8 | es_[6];
    if (w_ % 16 || h_ % 16 || !w_ || !h_ || h_ > 2800 || (es_[11] & 3)) return false;  // com matrizes próprias, não
    for (size_t i = 0; i + 4 <= es_.size(); i++) count_ += !es_[i] && !es_[i + 1] && es_[i + 2] == 1 && !es_[i + 3];
    for (Picture* p : {&past_, &next_, &current_}) {
        p->y.assign(size_t(w_) * h_, 16);
        p->u.assign(size_t(w_) * h_ / 4, 128);
        p->v = p->u;
    }
    return true;
}

bool Mpeg2Movie::Next(Picture* out)
{
    while (!broken_ && !ended_) {
        if (!Decode()) {
            ended_ = true;
            break;
        }
        if (type_ == 3) { *out = current_; return true; }
        // I ou P: a referência anterior sai agora; esta, só depois dos B que a usam.
        std::swap(past_, next_);
        std::swap(next_, current_);
        const bool ready = haveNext_;
        haveNext_ = true;
        if (ready) { *out = past_; return true; }
    }
    if (!broken_ && haveNext_) { haveNext_ = false; *out = next_; return true; }
    return false;
}

// O próximo quadro do arquivo em current_. false no fim, ou num erro (broken_).
bool Mpeg2Movie::Decode()
{
    size_t p = (bit_ + 7) >> 3;
    bool open = false;
    for (;; p++) {
        while (p + 4 <= es_.size() && (es_[p] || es_[p + 1] || es_[p + 2] != 1)) p++;
        if (p + 8 > es_.size()) break;
        const uint8_t id = es_[p + 3];
        if (open && (id == 0 || id == 0xB3 || id == 0xB7 || id == 0xB8)) break;
        bit_ = (p + 4) * 8;
        if (id == 0) {
            Read(10);
            type_ = int(Read(3));
            if (type_ < 1 || type_ > 3) { broken_ = true; return false; }
            open = true;
        } else if (id == 0xB5 && Peek(4) == 8) {
            Read(4);
            for (auto& direction : fcode_) for (int& f : direction) f = int(Read(4));
            dcShift_ = 3 - int(Read(2));
            const uint32_t structure = Read(2);
            Read(1);
            const bool simple = Read(1), concealment = Read(1);
            nonLinear_ = Read(1);
            intraVlc_ = Read(1);
            alternate_ = Read(1);
            if (structure != 3 || !simple || concealment) { broken_ = true; return false; }
        } else if (id >= 1 && id <= 0xAF && open) {
            if (id > h_ / 16 || !Slice(id - 1)) { broken_ = true; return false; }
        }
    }
    bit_ = p * 8;
    return open;
}

bool Mpeg2Movie::Slice(int row)
{
    const Tables& t = T();
    auto code = [&](const Vlc& table) -> const Vlc::Entry& { const Vlc::Entry& e = table.lut[Peek(16)]; bit_ += e.len; return e; };
    auto quant = [&] { const int q = int(Read(5)); return nonLinear_ ? int(kNonLinearScale[q]) : q * 2; };
    auto resetDc = [&] { for (int& d : dc_) d = 1 << (10 - dcShift_); };
    int scale = quant(), x = -1, before = 0;
    Vector last[2];
    while (Read(1)) Read(8);
    resetDc();
    pmv_[0] = pmv_[1] = {};
    bool first = true;
    do {
        int step = 0;
        for (;;) {
            const Vlc::Entry& e = code(t.mbai);
            if (!e.len) return false;
            if (e.a == 0x22) continue;
            if (e.a == 0x23) { step += 33; continue; }
            step += e.a;
            break;
        }
        if (!first && step > 1) {  // pulados: em P, parados; em B, como o anterior
            resetDc();
            if (type_ == 1) return false;
            if (type_ == 2) { pmv_[0] = {}; last[0] = {}; before = 8; }
            for (; step > 1; step--) {
                if (++x >= w_ / 16) return false;
                Predict(x, row, before & 12, last);
            }
        }
        x += step;
        first = false;
        if (x >= w_ / 16) return false;
        const Vlc::Entry& kind = code(t.mbtype[type_]);
        if (!kind.len) return false;
        const int flags = kind.a;
        const bool intra = flags & 1;
        if (flags & 0x10) scale = quant();
        if ((flags & 8) && !Motion(0)) return false;
        if ((flags & 4) && !Motion(1)) return false;
        int coded = intra ? 63 : 0;
        if (intra) pmv_[0] = pmv_[1] = {};
        else {
            resetDc();
            if (type_ == 2 && !(flags & 8)) pmv_[0] = {};
            last[0] = pmv_[0];
            last[1] = pmv_[1];
            before = type_ == 2 ? 8 : flags & 12;
            Predict(x, row, before, last);
        }
        if (flags & 2) {
            const Vlc::Entry& e = code(t.cbp);
            if (!e.len) return false;
            coded = e.a;
        }
        for (int b = 0; b < 6; b++) {
            if (!(coded & (32 >> b))) continue;
            int coef[64], pixels[64];
            if (!Block(b, intra, scale, coef)) return false;
            Idct(coef, pixels);
            Add(x, row, b, pixels, intra);
        }
        if ((bit_ >> 3) >= es_.size()) return false;
    } while (Peek(23));
    return true;
}

bool Mpeg2Movie::Motion(int direction)
{
    for (int axis = 0; axis < 2; axis++) {
        const Vlc::Entry& e = T().motion.lut[Peek(16)];
        if (!e.len) return false;
        bit_ += e.len;
        const int size = fcode_[direction][axis] - 1, range = 16 << size;
        if (size < 0 || size > 8) return false;
        int delta = e.a;
        if (delta && size) {
            const int rest = int(Read(size));
            delta = ((std::abs(delta) - 1) << size) + rest + 1;
            if (e.a < 0) delta = -delta;
        }
        int& v = axis ? pmv_[direction].y : pmv_[direction].x;
        v += delta;
        if (v < -range) v += 2 * range;
        else if (v >= range) v -= 2 * range;
    }
    return true;
}

// Copia o macrobloco das referências: frente (8), trás (4) ou a média das duas, com meio pixel.
void Mpeg2Movie::Predict(int mbx, int mby, int flags, const Vector* v)
{
    bool average = false;
    for (int d = 0; d < 2; d++) {
        if (!(flags & (d ? 4 : 8))) continue;
        // Em P, a referência é a mais nova; em B, a anterior e a seguinte.
        const Picture& ref = type_ == 2 || d ? next_ : past_;
        for (int plane = 0; plane < 3; plane++) {
            const int size = plane ? 8 : 16, w = plane ? w_ / 2 : w_, h = plane ? h_ / 2 : h_;
            const int vx = plane ? v[d].x / 2 : v[d].x, vy = plane ? v[d].y / 2 : v[d].y;
            const int hx = vx & 1, hy = vy & 1;
            const int x0 = std::clamp(mbx * size + (vx >> 1), 0, w - size - hx), y0 = std::clamp(mby * size + (vy >> 1), 0, h - size - hy);
            const uint8_t* s = (plane == 0 ? ref.y : plane == 1 ? ref.u : ref.v).data() + size_t(y0) * w + x0;
            uint8_t* o = (plane == 0 ? current_.y : plane == 1 ? current_.u : current_.v).data() + size_t(mby * size) * w + mbx * size;
            const int down = hy ? w : 0;
            for (int y = 0; y < size; y++, s += w, o += w)
                for (int x = 0; x < size; x++) {
                    const int p = hx && hy ? (s[x] + s[x + 1] + s[x + down] + s[x + down + 1] + 2) >> 2 : (s[x] + s[x + hx + down] + 1) >> 1;
                    o[x] = uint8_t(average ? (o[x] + p + 1) >> 1 : p);
                }
        }
        average = true;
    }
}

bool Mpeg2Movie::Block(int index, bool intra, int scale, int* coef)
{
    std::fill(coef, coef + 64, 0);
    const Tables& t = T();
    const uint8_t* scan = alternate_ ? kAlternate : kZigzag;
    int i = 0, sum = 0;
    if (intra) {
        const int plane = index < 4 ? 0 : index - 3;
        const Vlc::Entry& e = (plane ? t.dcChroma : t.dcLuma).lut[Peek(16)];
        if (!e.len) return false;
        bit_ += e.len;
        if (e.a) {
            const int v = int(Read(e.a));
            dc_[plane] += v & (1 << (e.a - 1)) ? v : v - (1 << e.a) + 1;
        }
        sum = coef[0] = dc_[plane] << dcShift_;
        i = 1;
    }
    const Vlc& table = intra && intraVlc_ ? t.dct1 : t.dct0;
    for (bool first = !intra;; first = false) {
        int level;
        if (first && Peek(1)) {
            Read(1);
            level = Read(1) ? -1 : 1;
        } else {
            const Vlc::Entry& e = table.lut[Peek(16)];
            if (!e.len) return false;
            bit_ += e.len;
            if (e.a == kEob) break;
            if (e.a == kEscape) {
                i += int(Read(6));
                level = int(Read(12));
                if (level & 0x800) level -= 0x1000;
            } else {
                i += e.a;
                level = Read(1) ? -e.b : e.b;
            }
        }
        if (i > 63) return false;
        const int pos = scan[i++];
        const int v = std::clamp(intra ? 2 * level * scale * kIntra[pos] / 32 : (2 * level + (level > 0 ? 1 : -1)) * scale * 16 / 32, -2048, 2047);
        coef[pos] = v;
        sum += v;
    }
    if (!(sum & 1)) coef[63] ^= 1;
    return true;
}

void Mpeg2Movie::Add(int mbx, int mby, int index, const int* pixels, bool intra)
{
    const bool luma = index < 4;
    const int w = luma ? w_ : w_ / 2, x0 = luma ? mbx * 16 + (index & 1) * 8 : mbx * 8, y0 = luma ? mby * 16 + (index >> 1) * 8 : mby * 8;
    uint8_t* o = (luma ? current_.y : index == 4 ? current_.u : current_.v).data() + size_t(y0) * w + x0;
    for (int y = 0; y < 8; y++, o += w)
        for (int x = 0; x < 8; x++) o[x] = uint8_t(std::clamp(pixels[y * 8 + x] + (intra ? 0 : o[x]), 0, 255));
}
