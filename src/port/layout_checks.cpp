// SlyCooperDefinitive — confere, na compilação, os deslocamentos que os apelidos de
// link/aliases.ld supõem (tools/port/patches.py os troca pelos próprios campos).


#include "common.h"
#include "game_clock.h"
#include "memory_card.h"
#include "pad_record.h"

static_assert(__builtin_offsetof(GameClock, time) == 0x04, "g_gameTime = g_gameClock + 0x4");
static_assert(__builtin_offsetof(PadRecord, connectionMode) == 0x14, "g_padConnectionMode = g_padRecord + 0x14");
static_assert(__builtin_offsetof(MemoryCard, newestSlot) == 0x4F48, "g_memoryCardNewestSlot = g_memoryCard + 0x4F48");
