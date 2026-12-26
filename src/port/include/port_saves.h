// SlyCooperDefinitive — os saves do jogo lidos por fora dele (saves.cpp): o launcher mostra, restaura, exporta e importa, e as
// conquistas (stats.cpp) acompanham o progresso. O formato é o de include/game_progress.h da decompilação.
#ifndef PORT_SAVES_H
#define PORT_SAVES_H

// "Continuar", do launcher: o save que o jogo abre sozinho ao chegar à tela de título, sem os vídeos da abertura (element_stack.cpp).
extern "C" int PortContinueSlot(void);   // 0 a 2; -1: nenhum pedido
extern "C" void PortContinueDone(void);
void PortContinueSet(int slot);

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <vector>

constexpr int kPortSaveSlots = 3;
constexpr size_t kPortSaveBytes = 0x1A00;

// O que uma fase tem, e o que já foi feito nela: os mesmos bits do jogo.
enum { PORT_LEVEL_VISITED = 1, PORT_LEVEL_KEY = 2, PORT_LEVEL_VAULT = 4, PORT_LEVEL_SPRINT = 8 };
struct PortLevel { int id; const char* name; int has; };  // id: episódio << 8 | fase; o nome é o do jogo, em inglês (PortText traduz)
extern const PortLevel kPortLevels[];
extern const int kPortLevelCount;

struct PortLevelProgress { int done = 0, bottles = 0; float seconds = 0, sprintLeft = 0; };  // sprintLeft: o recorde é o maior tempo que sobrou
struct PortSave {
    bool valid = false;   // um save do jogo, inteiro
    bool empty = true;    // sem partida
    float seconds = 0;
    int percent = 0, level = 0, lives = 0, coins = 0, charms = 0;
    int keys = 0, vaults = 0, sprints = 0, bottles = 0, bosses = 0 /* um bit por episódio, de 1 a 5 */;
    std::vector<PortLevelProgress> levels;  // na ordem de kPortLevels
    std::time_t when = 0;  // a hora do arquivo
};
int PortSaveGoals(int what);  // quantas fases têm chave, cofre ou corrida

PortSave PortSaveParse(const uint8_t* data, size_t size, bool checkSum);
PortSave PortSaveRead(const std::filesystem::path& file);

std::filesystem::path PortSaveFile(int slot);  // 0 a 2
struct PortSaveCopy { std::filesystem::path file; PortSave save; };
std::vector<PortSaveCopy> PortSaveCopies(int slot);  // da mais nova para a mais antiga

enum class PortSaveResult { Done, NotASave, NoCard /* o jogo ainda não criou a pasta dos saves */, Failed };
PortSaveResult PortSaveReplace(int slot, const std::filesystem::path& from);  // guarda o save atual antes
bool PortSaveExport(int slot, const std::filesystem::path& to);

#endif
