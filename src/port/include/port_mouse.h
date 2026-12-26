// SlyCooperDefinitive — o mouse no jogo (src/port/input_host.cpp; trocas no jogo em MOUSE_EDITS, tools/port/patches.py).
//
// O movimento gira a câmera e as miras direto, na proporção do deslocamento, sem passar pelo analógico (que tem zona
// morta e aceleração). Os botões viram botões do DualShock 2. Nos menus o cursor aparece: apontar escolhe, clicar confirma.
#ifndef PORT_MOUSE_H
#define PORT_MOUSE_H

#ifdef __cplusplus
extern "C" {
#endif
enum PortMouseMenu { PORT_MOUSE_PLAY = 0, PORT_MOUSE_MENU = 1, PORT_MOUSE_CHOICE = 2 /* escolha de lado, no esconderijo */ };
void PortMouseTick(int menu);           // uma vez por quadro do jogo: o deslocamento desde o anterior passa a valer
float PortMouseTurn(void);              // giro deste quadro em radianos, positivo para a direita
float PortMouseTilt(void);              // positivo para cima, já com a inversão escolhida
// Binocucom: o giro amaciado, sem perder movimento; e a velocidade do zoom pela roda (fração por segundo), para o jogo mover o zoom e
// tocar o som dele como no analógico. limit é a velocidade do analógico no fim do curso. Enquanto é lida, a roda não aperta botões.
float PortMouseLookTurn(void);
float PortMouseLookTilt(void);
// A inclinação da mira do Binocucom por esse giro, de -1 a 1 (direita e cima positivos), como a do analógico; devolve 1 se está girando.
int PortMouseLookLean(float* x, float* y);
float PortMouseZoomSpeed(float fraction, float limit, float dt);
// Andar devagar pelo teclado: por quanto multiplicar o analógico esquerdo (1 = normal).
float PortWalkScale(void);
void PortWalkSet(int on);
int PortMouseAiming(void);              // o mouse mexeu há pouco
// Veículos de dois analógicos: com o botão esquerdo apertado, o analógico direito aponta para onde o mouse foi.
void PortMouseAimStick(float* x, float* y, float* magnitude);
// Conversa no Binocucom: o mouse move a cabeça da direita, como o analógico direito; parado, ela volta ao centro. De -1 a 1.
void PortMouseHead(float* x, float* y);
int PortMousePointer(float* x, float* y);  // o cursor na imagem, de 0 a 1; devolve 1 se mexeu neste quadro
void PortMouseSetClickable(int on);     // o cursor está sobre algo do menu
#ifdef __cplusplus
}

bool PortMouseWantsCapture();           // para a janela: prender o cursor (jogando, com o mouse ligado)
#endif

#endif
