// SlyCooperDefinitive — configurações de vídeo do PC (src/port/video_settings.cpp): a página "Video" do menu
// Options (tools/port/patches.py) e o arquivo video.ini ao lado do executável.
#ifndef PORT_VIDEO_H
#define PORT_VIDEO_H

#ifdef __cplusplus
extern "C" {
#endif
enum PortVideoItem { PORT_VIDEO_RESOLUTION = 0, PORT_VIDEO_SCREEN = 1, PORT_VIDEO_TEXTURES = 2, PORT_VIDEO_SMOOTH = 3, PORT_VIDEO_FULLSCREEN = 4,
                     PORT_VIDEO_LANGUAGE = 5 /* no menu Options, fora da página */, PORT_VIDEO_TRAIL = 6, PORT_VIDEO_BRIGHTNESS = 7, PORT_VIDEO_FPS = 8,
                     PORT_VIDEO_MUSIC = 9, PORT_VIDEO_EFFECTS = 10, PORT_VIDEO_VOICES = 11 /* os três da página "Volume" */, PORT_VIDEO_SHARPNESS = 12, PORT_VIDEO_CRT = 13, PORT_VIDEO_CLEAR_SOUND = 14 /* na página "Volume" */, PORT_VIDEO_COUNT = 15 };
// Todos os textos possíveis do item (para medir a caixa do menu) e o de agora.
const char** PortVideoLabels(int item, int* count);
const char* PortVideoLabel(int item);
// Passa à opção seguinte (step 1) ou à anterior (-1), aplica e grava. 0 se o item não pode mudar neste PC.
int PortVideoStep(int item, int step);
// BlendPreviousFrame (render_frame.cpp), uma vez por quadro do jogo: conta o quadro e devolve o peso do anterior, 0x30 ou 0 (sem rastro).
int PortVideoFrameBlend(void);
// Modo Foto (photo_mode.cpp): brilho, contraste e cores, de -1 a 1; 0 nos três é a imagem do jogo.
void PortVideoPhotoLook(float brightness, float contrast, float saturation);
#ifdef __cplusplus
}

// Antes de tudo: lê o arquivo e as variáveis SLY_SCALE, SLY_ASPECT (que têm a vez sobre o arquivo).
void PortVideoInit(const char* exeDir);
bool PortVideoFullscreen();
void PortVideoNoteFullscreen(bool on);  // F11
// O launcher (launcher.cpp) muda as opções antes de a placa de vídeo estar aberta.
void PortVideoBeforeGame(bool on);
bool PortVideoLauncher();  // abrir pelo launcher (padrão) ou direto no jogo
void PortVideoSetLauncher(bool on);
bool PortVideoFirstTime();  // ninguém passou ainda pelos primeiros passos do launcher (sem video.ini)
void PortVideoFirstTimeDone();
bool PortVideoGoldMoon();   // o fundo do launcher de quem tem a platina (padrão: sim)
void PortVideoSetGoldMoon(bool on);
bool PortVideoMovies();  // vídeos HD, se houver (padrão), ou os do disco
void PortVideoSetMovies(bool on);
float PortVideoPower();  // expoente do brilho; 1: como o jogo desenhou
int PortVideoFps();      // quadros do jogo por segundo, ou 0: não mostrar
// O acabamento do quadro (gs_finish.comp), por cima de tudo o que o jogo desenhou.
struct PortFinish { float sharpness = 0, brightness = 0, contrast = 0, saturation = 0, crt = 0; bool Any() const { return sharpness != 0 || brightness != 0 || contrast != 0 || saturation != 0 || crt != 0; } };
PortFinish PortVideoFinish();
int PortVideoMonitor();  // 0: o principal; senão, o de número n na lista do Windows
void PortVideoSetMonitor(int monitor);
void PortVideoRestoreAll();
// Predefinições do launcher: 0 PC fraco, 1 recomendado, 2 máximo, 3 original do PS2; -1: nenhuma delas.
int PortVideoPreset();
void PortVideoSetPreset(int preset);
#endif

#endif
