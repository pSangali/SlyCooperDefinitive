// SlyCooperDefinitive — as páginas de botões e teclas do menu Options > Controls (src/port/input_host.cpp), usadas
// pelo menu do jogo (INPUT_MENU em tools/port/patches.py).
#ifndef PORT_INPUT_MENU_H
#define PORT_INPUT_MENU_H

#ifdef __cplusplus
extern "C" {
#endif
// Itens: 12 botões do controle, 12 botões no teclado, 12 direções no teclado, restaurar (controle, teclado), as quatro
// entradas da página Controls e as linhas do mouse (ligado, sensibilidade, inverter, sete botões, restaurar); por último, a tecla de andar devagar,
// que fica na página das direções.
enum PortInputItem { PORT_INPUT_PAD = 0, PORT_INPUT_KEYS = 12, PORT_INPUT_MOVES = 24, PORT_INPUT_RESTORE_PAD = 36, PORT_INPUT_RESTORE_KEYS = 37,
                     PORT_INPUT_PAGES = 38, PORT_INPUT_PAGE_COUNT = 4, PORT_INPUT_MOUSE = 42, PORT_INPUT_RESTORE_MOUSE = 52, PORT_INPUT_WALK = 53, PORT_INPUT_ITEM_COUNT = 54 };
const char* PortInputItemLabel(int item);   // no idioma de agora; vale até a próxima chamada para o mesmo item
const char* PortInputPageTitle(int page);   // 0 controle, 1 teclado (botões), 2 teclado (direções), 3 mouse
// X no item: começa a esperar o botão ou a tecla nova, ou restaura o padrão. 0 se não dá (sem controle ligado).
int PortInputItemActivate(int item);
int PortInputItemStep(int item, int step);  // esquerda (-1) e direita (1) nas linhas do mouse; 0 se a linha não muda assim
int PortInputMenuChanged(void);             // 1 uma vez a cada mudança dos textos (a espera terminou)
#ifdef __cplusplus
}
#endif

#endif
