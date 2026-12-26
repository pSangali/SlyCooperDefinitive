// SlyCooperDefinitive — estatísticas e conquistas (stats.cpp), num arquivo à parte dos saves: estatisticas.ini, na pasta do jogo.
// O que o save já guarda (chaves, cofres, corridas, chefes, tempo por fase) é lido dele; aqui só se conta o que ele não guarda.
#ifndef PORT_STATS_H
#define PORT_STATS_H

enum PortStat { PORT_STAT_DEATHS, PORT_STAT_ENEMIES, PORT_STAT_COINS, PORT_STAT_PHOTOS, PORT_STAT_COUNT };
#ifdef __cplusplus
extern "C" {
#endif
void PortStatEvent(int stat);
#ifdef __cplusplus
}

#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "port_saves.h"

struct PortStats {
    int counts[PORT_STAT_COUNT] = {};
    int sessions = 0;
    double seconds = 0, lastSeconds = 0;  // de jogo aberto: ao todo e na última vez
    std::time_t last = 0;                 // quando a última começou
};

void PortStatsOpen(const std::filesystem::path& file);  // vazio: não guarda nada (testes)
void PortStatsStart();                                   // o jogo abriu: mais uma sessão
void PortStatsTick(const uint8_t* save, bool playing);   // na thread do jogo, uma vez por quadro
void PortStatsSave();                                    // grava o que mudou
PortStats PortStatsGet();

enum class PortAchievementKind { Keys, Vaults, Sprints, Level, Bottles, Boss1, Boss2, Boss3, Boss4, Boss5, Percent, Lives, Charms, Coins, Enemies, Photos, Platinum };
// O lugar na lista é também o da medalha (port_overlay.h). A última é a platina: todas as outras.
struct PortAchievement { const char* id; PortAchievementKind kind; int goal; const wchar_t *pt, *en, *ptHow, *enHow; };
extern const PortAchievement kPortAchievements[];
extern const int kPortAchievementCount;
int PortAchievementGoal(int index);
int PortAchievementValue(int index, const PortSave& save, const PortStats& stats);  // até onde foi, de 0 a goal
std::time_t PortAchievementWhen(int index);                                         // 0: ainda não
#endif

#endif
