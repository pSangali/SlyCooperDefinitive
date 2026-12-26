// SlyCooperDefinitive — áudio (src/port/audio.cpp): substituto do driver de som do IOP (989snd) e da
// SPU2. O lado do IOP (iop.cpp) traduz os comandos do jogo nestas chamadas; os sons vêm dos bancos
// lidos da ISO do usuário.
#ifndef PORT_AUDIO_H
#define PORT_AUDIO_H

#include <cstdint>

// Bancos (SBlk: efeitos; SBv2: música). Devolve o handle, 0 se o banco não pôde ser lido.
int32_t SndLoadBank(int32_t sector);
void SndUnloadBank(int32_t bank);

// Sons: volume em 1/1024, pan em graus (-1: o do som), modulação de tom em 1/128 de semitom,
// pitch bend -0x8000..0x7FFF. Devolve o handle da voz, 0 se não tocou.
int32_t SndPlay(int32_t bank, int32_t sound, int32_t volume, int32_t pan, int32_t pitchMod, int32_t pitchBend);
int32_t SndPlayStream(int32_t sector, int32_t volume, int32_t pan, int32_t group);
// A fala em curso: setor no disco e segundos já tocados (a pausa conta). false se não há nenhuma.
bool SndStreamPosition(int32_t* sector, double* seconds);
void SndStop(int32_t voice);
void SndStopAll();
void SndPause(int32_t voice, bool paused);
bool SndBusy(int32_t voice);
bool SndLoops(int32_t bank, int32_t sound);
void SndSetVolPan(int32_t voice, int32_t volume, int32_t pan);
int32_t SndBasePitch(int32_t bank, int32_t sound);   // tom próprio do som: nota * 128
void SndSetPitch(int32_t voice, int32_t pitch);      // tom absoluto: nota * 128 + fração
void SndFadeOut(int32_t voice, int32_t ticks);  // tiques de 240 Hz
void SndSetParam(int32_t voice, int32_t index, int32_t value);
int32_t SndGetParam(int32_t voice, int32_t index);

// Canais de volume (grupos do 989snd), em 1/1024; o 8 é o master na versão americana.
void SndSetGroupVolume(int32_t group, int32_t volume);
// O volume que o jogador escolheu (video_settings.cpp), por cima do que o jogo faz. gain: 0 a 1.
enum PortVolume { PORT_VOLUME_MUSIC, PORT_VOLUME_EFFECTS, PORT_VOLUME_VOICES, PORT_VOLUME_COUNT };
void SndSetUserVolume(int kind, float gain);
// Som nítido (video_settings.cpp) ou o filtro da SPU2, mais abafado, como no console. SLY_AUDIO_INTERP=gauss, cubic ou sinc tem a vez.
void SndSetClear(bool on);
void SndSetExcite(int32_t value);  // nível de "excitação" da música interativa (AME)
void SndSetMono(bool mono);

// Reverb (comandos 0x0E/0x0F do 989snd): tipo da SPU2 (0 desligado .. 9 cano) e profundidade 0..0x7FFF.
void SndSetReverb(int32_t type);
void SndSetReverbDepth(int32_t left, int32_t right);

// Som dos vídeos: anel na memória do IOP com PCM de 16 bits a 48 kHz, `interleave` bytes por canal a
// cada grupo. A posição é o deslocamento no anel do grupo em leitura.
void SndMovieStart(const uint8_t* ring, uint32_t capacity, uint32_t interleave, uint32_t channels);
void SndMovieStop();
uint32_t SndMoviePosition();
double SndMovieSeconds();  // som do vídeo já tocado

// Testes: mistura sem dispositivo (48 kHz, estéreo intercalado) e vozes da SPU em uso.
void SndRender(int16_t* out, int frames);
int SndActiveVoices();

#endif
