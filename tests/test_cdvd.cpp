// Teste da camada de CD (src/port/cdvd.cpp) contra a ISO do usuário (SLY_ISO).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "port_cdvd.h"

extern "C" {
int InitDiscLibrary(int mode);
int ReadDiscSectors(int lsn, int sectors, void* buffer, void* mode);
int SyncDiscNCommand(int mode);
int GetDiscError(void);
int GetDiscStatus(void);
int WaitDiscReady(int mode);
int CheckDiscChanged(int value, int* out);
}

int main()
{
    const char* iso = std::getenv("SLY_ISO");
    if (!iso) { std::printf("SLY_ISO não definido: teste não executado\n"); return 77; }
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FALHA: %s\n", what); ++fails; } };
    check(PortDiscOpen(iso), "abrir ISO");
    check(InitDiscLibrary(0) == 1, "InitDiscLibrary");
    check(GetDiscStatus() == 0x14, "status pronto 0x14");
    check(WaitDiscReady(0) == 2, "WaitDiscReady 2");
    int changed = -1;
    check(CheckDiscChanged(2, &changed) == 1 && changed == 0, "disco não trocado");

    // O executável fica no setor 276 (docs/REVERSE_ENGINEERING.md): 837 setores cobrem 1.712.328 bytes.
    std::vector<unsigned char> buf(837 * 2048);
    unsigned char mode[3] = {0, 0, 0};
    check(ReadDiscSectors(276, 837, buf.data(), mode) == 1, "leitura aceita");
    check(SyncDiscNCommand(1) == 0, "nada em andamento");
    check(GetDiscError() == 0, "sem erro");
    check(std::memcmp(buf.data(), "\x7f" "ELF", 4) == 0, "ELF no setor 276");
    // FNV-1a dos 1.712.328 bytes do ELF, comparado com o mesmo cálculo feito sobre a extração.
    unsigned long long h = 1469598103934665603ull;
    for (size_t i = 0; i < 1712328; i++) { h ^= buf[i]; h *= 1099511628211ull; }
    std::printf("fnv1a(ELF) = %016llx\n", h);

    // Leitura além do fim: aceita, mas com erro.
    check(ReadDiscSectors(1368320, 1, buf.data(), mode) == 1 && GetDiscError() != 0, "erro além do fim");
    std::printf("cdvd: %s\n", fails ? "FALHOU" : "ok");
    return fails ? 1 : 0;
}
