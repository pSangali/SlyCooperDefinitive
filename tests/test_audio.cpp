// Teste do áudio (src/port/audio.cpp) contra a ISO americana do usuário (SLY_ISO): bancos de efeitos
// e de música da fase 1, a fala de abertura em fluxo. Sem dispositivo: a mistura é lida direto.
// SLY_AUDIO_TEST_WAV=<prefixo> grava cada trecho em <prefixo>_<nome>.wav para ouvir.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "port_audio.h"
#include "port_cdvd.h"

namespace {

struct Stats { double rms = 0; int peak = 0; int clipped = 0; int maxVoices = 0; double stereo = 0; };

Stats RenderSeconds(double seconds, const char* name)
{
    const int frames = int(seconds * 48000);
    std::vector<int16_t> pcm(size_t(frames) * 2);
    Stats st;
    double sum = 0, diff = 0;
    for (int done = 0; done < frames; done += 480) {
        const int n = std::min(480, frames - done);
        SndRender(pcm.data() + size_t(done) * 2, n);
        st.maxVoices = std::max(st.maxVoices, SndActiveVoices());
    }
    for (int i = 0; i < frames; i++) {
        const int l = pcm[2 * i], r = pcm[2 * i + 1];
        sum += double(l) * l + double(r) * r;
        diff += std::abs(l - r);
        st.peak = std::max({st.peak, std::abs(l), std::abs(r)});
        st.clipped += (std::abs(l) >= 32767) + (std::abs(r) >= 32767);
    }
    st.rms = std::sqrt(sum / (2.0 * frames));
    st.stereo = diff / frames;
    if (const char* prefix = std::getenv("SLY_AUDIO_TEST_WAV")) {
        const std::string path = std::string(prefix) + "_" + name + ".wav";
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            const uint32_t bytes = uint32_t(frames) * 4;
            const uint32_t hdr[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16, 0x00020001, 48000, 192000, 0x00100004, 0x61746164, bytes};
            std::fwrite(hdr, 4, 11, f);
            std::fwrite(pcm.data(), 4, size_t(frames), f);
            std::fclose(f);
        }
    }
    std::printf("%-8s rms %6.0f pico %5d saturadas %d vozes até %d diferença L-R %.1f\n", name, st.rms, st.peak, st.clipped, st.maxVoices, st.stereo);
    return st;
}

}  // namespace

int main()
{
    const char* iso = std::getenv("SLY_ISO");
    if (!iso) { std::printf("SLY_ISO não definido: teste não executado\n"); return 77; }
    _putenv_s("SLY_AUDIO", "0");  // sem dispositivo
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FALHA: %s\n", what); ++fails; } };
    check(PortDiscOpen(iso), "abrir ISO");

    // Bancos da fase 1 (setores da versão americana, docs/DISC.md do decomp: g_soundBankKeys).
    const int32_t fx1 = SndLoadBank(776611), fx2 = SndLoadBank(871394), music = SndLoadBank(822798);
    check(fx1 && fx2 && music, "carregar os três bancos");
    check(SndLoadBank(12345) == 0, "setor sem banco recusado");

    // Efeito: o som 0 do banco 1 (um tom de 11 025 Hz) toca e termina sozinho.
    const int32_t v = SndPlay(fx1, 0, 1024, 0, 0, 0);
    check(v != 0 && SndBusy(v), "efeito começa");
    const Stats sfx = RenderSeconds(3.0, "efeito");
    check(sfx.rms > 50 && sfx.clipped == 0, "efeito audível, sem saturar");
    check(!SndLoops(fx1, 0) && !SndBusy(v), "efeito sem repetição termina");

    // Tom (0x1C/0x1E): o próprio do som é a nota 60; pedi-lo de volta não muda nada, uma oitava acima
    // faz o mesmo efeito acabar na metade do tempo.
    check(SndBasePitch(fx1, 0) == 7680, "tom próprio do som é a nota 60");
    auto length = [&](int pitch) {
        const int32_t t = SndPlay(fx1, 0, 1024, 0, 0, 0);
        if (pitch) SndSetPitch(t, pitch);
        int blocks = 0;
        int16_t pcm[2 * 240];
        for (; SndBusy(t) && blocks < 2000; blocks++) SndRender(pcm, 240);
        return blocks;
    };
    const int normal = length(0), same = length(7680), octave = length(7680 + 12 * 128);
    std::printf("duração: normal %d, nota 60 %d, oitava acima %d (blocos de 5 ms)\n", normal, same, octave);
    check(std::abs(same - normal) <= 1, "nota 60 é o tom normal");
    check(std::abs(octave * 2 - normal) <= normal / 10 + 2, "oitava acima dura a metade");

    // Som nítido: o mesmo efeito (11 025 Hz) dura o mesmo, perde as cópias acima de 5,5 kHz e guarda o que está abaixo.
    auto bands = [&](bool clear, double* low, double* high) {
        SndSetClear(clear);
        SndPlay(fx1, 0, 1024, 0, 0, 0);
        std::vector<int16_t> pcm(2 * 24000);
        SndRender(pcm.data(), 24000);
        SndStopAll();
        *low = *high = 0;
        for (int hz = 200; hz < 20000; hz += 100) {
            double re = 0, im = 0;
            for (int i = 0; i < 24000; i++) {
                const double a = 6.283185307179586 * hz * i / 48000;
                re += pcm[2 * i] * std::cos(a);
                im += pcm[2 * i] * std::sin(a);
            }
            (hz < 5000 ? *low : *high) += hz < 5000 || hz > 6000 ? re * re + im * im : 0;
        }
    };
    double low[2], high[2];
    bands(false, &low[0], &high[0]);
    bands(true, &low[1], &high[1]);
    const int clearLength = length(0);
    SndSetClear(false);
    std::printf("som nítido: graves %.2f vezes, cópias %.4f vezes, duração %d\n", low[1] / low[0], high[1] / high[0], clearLength);
    check(low[1] > low[0] * 0.98 && high[1] < high[0] * 0.2, "som nítido: guarda a gravação e tira as cópias");
    check(std::abs(clearLength - normal) <= 1, "som nítido: mesma duração");

    // Pan: na frente os lados têm a mesma fase, atrás têm fases opostas.
    auto panProduct = [&](int pan) {
        const int32_t t = SndPlay(fx1, 0, 1024, pan, 0, 0);
        std::vector<int16_t> pcm(2 * 9600);
        SndRender(pcm.data(), 9600);
        SndStopAll();
        double sum = 0;
        for (size_t i = 0; i < pcm.size(); i += 2) sum += double(pcm[i]) * pcm[i + 1];
        check(t != 0, "efeito com pan");
        std::vector<int16_t> rest(2 * 48000);
        SndRender(rest.data(), 48000);
        return sum;
    };
    check(panProduct(20) > 0, "pan na frente: mesma fase");
    check(panProduct(180) < 0, "pan atrás: fase invertida");

    // Volumes: metade no grupo dá um quarto (curva quadrática), metade no master dá metade.
    auto level = [&](int group, int volume) {
        for (int g = 0; g < 7; g++) SndSetGroupVolume(g, group);
        SndSetGroupVolume(8, volume);
        SndPlay(fx1, 0, 1024, 0, 0, 0);
        const double rms = RenderSeconds(0.2, "volume").rms;
        SndStopAll();
        RenderSeconds(1.0, "resto");
        return rms;
    };
    const double full = level(1024, 1024), halfGroup = level(512, 1024), halfMaster = level(1024, 512);
    level(1024, 1024);
    check(std::abs(halfGroup / full - 0.25) < 0.02, "grupo pela metade: um quarto");
    check(std::abs(halfMaster / full - 0.5) < 0.02, "master pela metade: metade");

    // Reverb (0x0E/0x0F): presets do disco. Só os tons marcados para ele deixam cauda.
    auto tail = [&](int32_t bank, int sound, int type) {
        SndSetReverb(type);
        SndSetReverbDepth(10000, 10000);
        RenderSeconds(0.1, "rev_pre");
        SndPlay(bank, sound, 1024, 0, 0, 0);
        RenderSeconds(0.5, "rev_som");
        SndStopAll();
        RenderSeconds(0.05, "rev_gap");  // a soltura da voz
        const double rms = RenderSeconds(0.3, "cauda").rms;
        SndSetReverb(0);
        RenderSeconds(2.0, "rev_fim");
        return rms;
    };
    int wetSounds = 0, drySounds = 0;
    for (int32_t bank : {fx1, fx2})
        for (int n = 0; n < 40; n++) {
            const double dry = tail(bank, n, 0), wet = tail(bank, n, 4);
            (wet > dry * 4 + 2 ? wetSounds : drySounds)++;
        }
    std::printf("reverb: %d sons com cauda, %d sem\n", wetSounds, drySounds);
    // Todos os tipos do disco morrem sozinhos, sem saturar, com vários sons de uma vez.
    for (int type = 1; type <= 9; type++) {
        SndSetReverb(type);
        SndSetReverbDepth(10000, 10000);
        for (int n = 0; n < 12; n++) SndPlay(fx1, n, 1024, 0, 0, 0);
        RenderSeconds(1.0, "rev_som");
        SndStopAll();
        RenderSeconds(0.1, "rev_gap");
        const Stats first = RenderSeconds(0.5, "tipo_ini");
        if (type != 7 && type != 8) RenderSeconds(8.0, "tipo");  // eco e atraso (que o jogo não usa) repetem
        const Stats last = RenderSeconds(0.5, "tipo_fim");
        std::printf("reverb tipo %d: cauda %.0f -> %.0f\n", type, first.rms, last.rms);
        check(first.clipped == 0 && (type == 7 || type == 8 || last.rms < 3), "reverb estável");
    }
    SndSetReverb(0);
    check(wetSounds > 0, "reverb deixa cauda");
    check(drySounds > 0, "som sem a flag fica seco");

    // Música (AME): segmentos tocam, notas soltam (poucas vozes), nada satura.
    const int32_t m = SndPlay(music, 0, 1024, -1, 0, 0);
    check(m != 0, "música começa");
    const Stats mus = RenderSeconds(20.0, "musica");
    check(mus.rms > 200 && mus.clipped == 0, "música audível, sem saturar");
    check(mus.maxVoices <= 24, "notas da música soltam (até 24 vozes)");
    check(SndBusy(m), "música continua");
    SndSetParam(m, 3, 7);
    check(SndGetParam(m, 3) == 7, "registrador do AME");
    SndStop(m);
    check(!SndBusy(m), "música para");

    // Fala de abertura (VAGp mono, 44,1 kHz) no canal 2.
    const int32_t s = SndPlayStream(1044588, 1024, 0, 2);
    check(s != 0, "fluxo começa");
    const Stats str = RenderSeconds(5.0, "fala");
    check(str.rms > 200 && str.clipped == 0, "fala audível, sem saturar");
    SndStopAll();
    check(!SndBusy(s), "parar tudo");

    std::printf(fails ? "%d falha(s)\n" : "áudio OK\n", fails);
    return fails ? 1 : 0;
}
