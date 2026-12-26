// SlyCooperDefinitive — textos em português e as letras acentuadas que faltam na fonte do jogo.
//
// O jogo (versão americana) só tem os textos em inglês: os do código e os que cada fase traz do disco. Todo texto passa por
// PortText (tools/port/patches.py), que procura a impressão digital do original em translation_pt.inc.
#include "port_text.h"
#include "port_input.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct Pair { uint64_t key; const char* text; };
const Pair kPortuguese[] = {
#include "translation_pt.inc"
};

struct Entry { std::string original; char* shown; };  // shown: a cópia que o jogo recebe e quebra em linhas
std::atomic<int> g_language{0};
std::mutex& g_lock = *new std::mutex;
std::vector<Entry*>& g_made = *new std::vector<Entry*>;  // as falas de KeyText

// Quebras de linha e '_' contam como espaço: o jogo troca uns pelos outros no próprio texto. O ícone animado do aviso de
// salvamento ("^15&2a") também muda no texto: conta como o 'a' original.
uint64_t Fingerprint(const char* s)
{
    uint64_t h = 0xcbf29ce484222325ull;
    const char* icon = std::strstr(s, "^15&2");
    if (icon) icon += 5;
    for (; *s; s++) h = (h ^ uint8_t(s == icon ? 'a' : *s == '\n' || *s == '\t' || *s == '_' ? ' ' : *s)) * 0x100000001b3ull;
    return h;
}

std::string Latin1(const char* utf8)
{
    std::string out;
    for (; *utf8; utf8++) {
        const uint8_t b = uint8_t(*utf8);
        if (b >= 0xC2 && b <= 0xC3 && utf8[1]) out += char((b << 6) | (uint8_t(*++utf8) & 0x3F));
        else out += char(b);
    }
    return out;
}

std::unordered_map<uint64_t, Entry>& Table()
{
    static auto& table = *[] {
        auto* t = new std::unordered_map<uint64_t, Entry>;
        for (const Pair& p : kPortuguese) {
            Entry e{Latin1(p.text), nullptr};
            e.shown = new char[e.original.size() + 2]();  // o jogo pode pôr uma quebra no fim
            std::memcpy(e.shown, e.original.c_str(), e.original.size() + 1);
            t->emplace(p.key, std::move(e));
        }
        return t;
    }();
    return table;
}

// As falas que explicam o controle com palavras ("o analógico esquerdo", "aperte-o"): para quem joga no teclado, o trecho
// muda. As letras depois de &2 estão em port_key_hints.h.
struct KeyEdit { uint64_t key; const char *from[2], *to[2]; };  // inglês, português
const KeyEdit kKeyEdits[] = {
#include "key_texts.inc"
};

// O texto de `base` com o trecho trocado, ou nullptr. As quebras de linha do jogo contam como espaço.
char* KeyText(uint64_t key, const char* base)
{
    static auto* made = new std::unordered_map<uint64_t, Entry>[2];
    const int lang = g_language;
    auto it = made[lang].find(key);
    if (it == made[lang].end()) {
        const KeyEdit* edit = nullptr;
        for (const KeyEdit& e : kKeyEdits) if (e.key == key) edit = &e;
        if (!edit) return nullptr;
        std::string flat = base;
        for (char& c : flat) if (c == '\n' || c == '\t' || c == '_') c = ' ';
        const std::string from = Latin1(edit->from[lang]);
        const size_t at = flat.find(from);
        if (at == std::string::npos) return nullptr;
        Entry e{flat.replace(at, from.size(), Latin1(edit->to[lang])), nullptr};
        e.shown = new char[e.original.size() + 2]();
        std::memcpy(e.shown, e.original.c_str(), e.original.size() + 1);
        it = made[lang].emplace(key, std::move(e)).first;
        g_made.push_back(&it->second);
    }
    Entry& e = it->second;
    if (std::strlen(e.shown) != e.original.size()) std::memcpy(e.shown, e.original.c_str(), e.original.size() + 1);
    return e.shown;
}

void Restore()
{
    for (auto& [key, e] : Table()) std::memcpy(e.shown, e.original.c_str(), e.original.size() + 1);
    for (Entry* e : g_made) std::memcpy(e->shown, e->original.c_str(), e->original.size() + 1);
}

}  // namespace

char* PortText(const char* text)
{
    if (!text || !*text) return const_cast<char*>(text);
    const bool keys = PortInputHintState().keys;
    if (g_language == 0 && !keys) return const_cast<char*>(text);
    std::lock_guard<std::mutex> l(g_lock);
    const uint64_t key = Fingerprint(text);
    if (g_language == 0) {
        char* other = KeyText(key, text);
        return other ? other : const_cast<char*>(text);
    }
    auto it = Table().find(key);
    if (it == Table().end()) return const_cast<char*>(text);
    Entry& e = it->second;
    if (keys) if (char* other = KeyText(key, e.original.c_str())) return other;
    if (std::strlen(e.shown) != e.original.size()) std::memcpy(e.shown, e.original.c_str(), e.original.size() + 1);  // alguém o cortou
    return e.shown;
}

int PortTextLanguage() { return g_language; }
void PortTextSetLanguage(int language)
{
    std::lock_guard<std::mutex> l(g_lock);
    Restore();
    g_language = language == 1 ? 1 : 0;
}
void PortTextRefresh(void)
{
    std::lock_guard<std::mutex> l(g_lock);
    Restore();
}

// ---------------------------------------------------------------- fonte
namespace {

struct Glyph { uint16_t key, u, v, w; };  // FontGlyph (include/font.h)
struct Place { int u, v, w; };

constexpr int kHeight = 41, kSide = 512;
constexpr int kFreeV = 211;       // daqui para cima (a imagem é de baixo para cima) a imagem está vazia
constexpr int kLowerTop = 10;     // primeira linha das minúsculas; a das maiúsculas é kLowerTop - 3

// Os acentos soltos da fonte: lugar, e primeira e última linha usadas.
struct Mark { Place at; int first, last; };
constexpr Mark kAcute{{445, 127, 13}, 0, 5}, kGrave{{260, 169, 13}, 0, 5}, kHat{{318, 169, 18}, 0, 5}, kTilde{{144, 127, 17}, 0, 5},
    kDots{{297, 127, 17}, 0, 2}, kComma{{138, 85, 8}, 29, 34};

struct Made { uint8_t key; char base; const Mark* mark; };
constexpr Made kMade[PORT_FONT_EXTRA] = {
    {0xC0, 'A', &kGrave}, {0xC1, 'A', &kAcute}, {0xC2, 'A', &kHat}, {0xC3, 'A', &kTilde}, {0xC7, 'C', &kComma}, {0xC9, 'E', &kAcute},
    {0xCA, 'E', &kHat}, {0xCD, 'I', &kAcute}, {0xD3, 'O', &kAcute}, {0xD4, 'O', &kHat}, {0xD5, 'O', &kTilde},
    {0xE0, 'a', &kGrave}, {0xE1, 'a', &kAcute}, {0xE2, 'a', &kHat}, {0xE3, 'a', &kTilde}, {0xE7, 'c', &kComma}, {0xE9, 'e', &kAcute},
    {0xEA, 'e', &kHat}, {0xED, 'i', &kAcute}, {0xF3, 'o', &kAcute}, {0xF4, 'o', &kHat}, {0xF5, 'o', &kTilde}, {0xFA, 'u', &kAcute},
    {0xFC, 'u', &kDots}, {0xD1, 'N', &kTilde},
};

struct Base { char key; Place at; };
constexpr Base kBases[] = {{'A', {18, 43, 16}}, {'C', {52, 43, 16}}, {'E', {86, 43, 16}}, {'I', {154, 43, 7}}, {'N', {239, 43, 16}}, {'O', {256, 43, 16}},
                           {'a', {1, 1, 16}}, {'c', {35, 1, 16}}, {'e', {69, 1, 16}}, {'i', {138, 1, 7}}, {'o', {222, 1, 16}}, {'u', {324, 1, 16}}};
const Place& BaseOf(char key)
{
    for (const Base& b : kBases) if (b.key == key) return b.at;
    return kBases[0].at;
}

bool Wide(const Made& m) { return m.base == 'i' || m.base == 'I'; }  // o acento é mais largo que a letra
int WidthOf(const Made& m) { return Wide(m) ? 11 : BaseOf(m.base).w; }
Place PlaceOf(int i) { return {1 + (i % 25) * 18, kFreeV + (i / 25) * (kHeight + 1), WidthOf(kMade[i])}; }

const Glyph* Find(const Glyph* g, int n, int key)
{
    for (int i = 0; i < n; i++) if (g[i].key == key) return g + i;
    return nullptr;
}

bool Expected(int height, int w, int h, int psm) { return height == kHeight && w == kSide && h == kSide && psm == 0x14; }

}  // namespace

int PortFontGlyphs(void* glyphs, int count, int height, int imageWidth, int imageHeight, int psm)
{
    Glyph* g = static_cast<Glyph*>(glyphs);
    if (!Expected(height, imageWidth, imageHeight, psm)) return count;
    for (const Base& b : kBases) {
        const Glyph* f = Find(g, count, b.key);
        if (!f || f->u != b.at.u || f->v != b.at.v || f->w != b.at.w) return count;
    }
    for (int i = 0; i < PORT_FONT_EXTRA; i++) {
        if (Find(g, count, kMade[i].key)) continue;
        int at = count++;
        for (; at > 0 && g[at - 1].key > kMade[i].key; at--) g[at] = g[at - 1];  // a tabela é ordenada (FindFontGlyph)
        const Place p = PlaceOf(i);
        g[at] = {kMade[i].key, uint16_t(p.u), uint16_t(p.v), uint16_t(p.w)};
    }
    return count;
}

void PortFontDraw(unsigned char* pixels, int bytes, int imageWidth, int imageHeight, int psm, int height)
{
    if (!pixels || !Expected(height, imageWidth, imageHeight, psm) || bytes < kSide * kSide / 2) return;
    // Linha 0 = topo da letra.
    auto offset = [](int v, int row, int x) { return size_t(kSide - 1 - v - row) * kSide + size_t(x); };
    auto get = [&](const Place& p, int row, int x) {
        const size_t o = offset(p.v, row, p.u + x);
        return (pixels[o >> 1] >> ((o & 1) * 4)) & 15;
    };
    auto put = [&](const Place& p, int row, int x, int value) {
        const size_t o = offset(p.v, row, p.u + x);
        pixels[o >> 1] = uint8_t((pixels[o >> 1] & (15 << ((o & 1) ? 0 : 4))) | (value << ((o & 1) * 4)));
    };
    const int empty = pixels[0] & 15;
    for (int i = 0; i < PORT_FONT_EXTRA; i++) {
        const Made& m = kMade[i];
        const Place to = PlaceOf(i), from = BaseOf(m.base);
        const bool lower = m.base >= 'a', below = m.mark == &kComma;
        const int shift = (to.w - from.w) / 2, top = lower ? kLowerTop : kLowerTop - 3;
        for (int row = 0; row < kHeight; row++)
            for (int x = 0; x < to.w; x++) {
                const bool inside = x >= shift && x < shift + from.w && (below || row >= top);  // sem o pingo do i
                put(to, row, x, inside ? get(from, row, x - shift) : empty);
            }
        // O acento, encostado na letra com uma linha de folga; o da vírgula fecha a cedilha embaixo.
        const Mark& k = *m.mark;
        const int rows = k.last - k.first + 1, first = below ? 33 : top - 1 - rows, w = Wide(m) ? to.w : k.at.w;
        for (int row = 0; row < rows; row++)
            for (int x = 0; x < w; x++) {
                const int at = (to.w - w) / 2 + x, y = first + row;
                if (at < 0 || at >= to.w || y < 0 || y >= kHeight) continue;
                const int value = get(k.at, k.first + row, w == k.at.w ? x : x * k.at.w / w);
                if (value != empty) put(to, y, at, value);
            }
    }
}
