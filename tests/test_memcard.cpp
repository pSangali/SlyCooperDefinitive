// Teste do memory card em arquivos (src/port/memcard.cpp), na sequência que memory_card.cpp usa.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "port_memcard.h"

extern "C" int GetCardInfo(int port, int slot, int* outType, int* outFreeBlocks, int* outFormatted);
int OpenCardFile(int port, int slot, const char* path, int openFlags);
int MakeCardDirectory(int port, int slot, const char* path);
int CloseCardFile(int fd);
int ReadCardFile(int fd, void* buf, int size);
int WriteCardFile(int fd, const void* src, int size);
int ReadCardDirectory(int port, int slot, const char* name, int continueListing, int entryCount, void* entries);
int SyncCardRequest(int noWait, int* outRequest, int* outResult);

static int Sync(int expectOp)
{
    int op = -1, result = -999;
    if (SyncCardRequest(0, &op, &result) != 1 || op != expectOp) return -9999;
    return result;
}

int main(int argc, char** argv)
{
    const std::filesystem::path root = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_memcard_root";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    PortCardSetRoot(root.string().c_str());
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FALHA: %s\n", what); ++fails; } };

    int type = 0, freeBlocks = 0, formatted = 0;
    check(GetCardInfo(0, 0, &type, &freeBlocks, &formatted) == 0 && Sync(1) == -1, "primeira consulta: cartão novo (-1)");
    check(type == 2 && freeBlocks > 0 && formatted == 1, "tipo PS2, formatado");
    check(GetCardInfo(0, 0, &type, &freeBlocks, &formatted) == 0 && Sync(1) == 0, "segunda consulta: 0");
    check(GetCardInfo(1, 0, nullptr, nullptr, nullptr) == 0 && Sync(1) == -5, "porta 1 sem cartão");
    check(SyncCardRequest(0, nullptr, nullptr) == -1, "sync sem pedido: -1");

    check(ReadCardDirectory(0, 0, "/SAVEDIR", 0, -1, nullptr) == 0 && Sync(13) == 0, "diretório ainda não existe");
    check(MakeCardDirectory(0, 0, "/SAVEDIR") == 0 && Sync(11) == 0, "cria diretório");
    check(MakeCardDirectory(0, 0, "/SAVEDIR") == 0 && Sync(11) == -4, "diretório já existe: -4");
    check(ReadCardDirectory(0, 0, "/SAVEDIR", 0, -1, nullptr) == 0 && Sync(13) == 1, "diretório existe: 1 entrada");

    check(OpenCardFile(0, 0, "/SAVEDIR/SLOT0", 0x1) == 0 && Sync(2) == -4, "abrir inexistente: -4");
    check(OpenCardFile(0, 0, "/SAVEDIR/SLOT0", 0x202) == 0, "criar arquivo");
    const int fd = Sync(2);
    check(fd >= 0, "descritor válido");
    unsigned char data[0x1A00];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (unsigned char)(i * 7);
    check(WriteCardFile(fd, data, sizeof data) == 0, "envia a escrita");
    check(OpenCardFile(0, 0, "/SAVEDIR/X", 0x1) == -200, "outro pedido com a escrita pendente: ocupado");
    check(Sync(6) == (int)sizeof data, "escreve 0x1A00 bytes");
    check(CloseCardFile(fd) == 0 && Sync(3) == 0, "fecha");

    check(OpenCardFile(0, 0, "/SAVEDIR/SLOT0", 0x1) == 0, "reabre para leitura");
    const int fd2 = Sync(2);
    unsigned char back[0x1A00] = {};
    check(ReadCardFile(fd2, back, sizeof back) == 0 && Sync(5) == (int)sizeof back, "lê 0x1A00 bytes");
    check(std::memcmp(back, data, sizeof data) == 0, "conteúdo igual");
    check(CloseCardFile(fd2) == 0 && Sync(3) == 0, "fecha de novo");

    unsigned char entries[0x40 * 0x12] = {};
    check(ReadCardDirectory(0, 0, "/SAVEDIR/*", 0, 0x12, entries) == 0 && Sync(13) == 3, "lista: . .. SLOT0");
    const unsigned char* slot = entries + 2 * 0x40;
    int size; unsigned short attr;
    std::memcpy(&size, slot + 0x10, 4); std::memcpy(&attr, slot + 0x14, 2);
    check(std::strcmp((const char*)slot + 0x20, "SLOT0") == 0 && size == 0x1A00 && (attr & 0x4) && !(attr & 0x20), "entrada do arquivo");
    check(OpenCardFile(0, 0, "/../fora", 0x202) == 0 && Sync(2) == -4, "recusa sair da pasta do cartão");

    // Proteção dos saves: a troca só ao fechar, a versão anterior em _copias, e o jogo não vê essa pasta.
    const auto backups = root / "_copias" / "SAVEDIR";
    auto contents = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    auto copies = [&] {
        int n = 0;
        for (const auto& item : std::filesystem::directory_iterator(backups, ec))
            n += item.path().filename().string().rfind("SLOT0_", 0) == 0;
        return n;
    };
    const std::string first((const char*)data, sizeof data);
    auto save = [&](const std::string& what) {
        check(OpenCardFile(0, 0, "/SAVEDIR/SLOT0", 0x202) == 0, "regrava");
        const int f = Sync(2);
        check(WriteCardFile(f, what.data(), (int)what.size()) == 0 && Sync(6) == (int)what.size(), "escreve de novo");
        check(contents(root / "SAVEDIR/SLOT0") != what || what == first, "antes de fechar, o save antigo está inteiro");
        check(CloseCardFile(f) == 0 && Sync(3) == 0, "fecha a regravação");
        check(contents(root / "SAVEDIR/SLOT0") == what, "o save novo no lugar");
    };
    save(first);
    check(copies() == 0, "conteúdo igual não gera cópia");
    save("segundo");
    check(copies() == 1, "a versão anterior foi guardada");
    for (const auto& item : std::filesystem::directory_iterator(backups, ec))
        check(contents(item.path()) == first, "a cópia é o save anterior");
    save("terceiro");
    check(copies() == 2, "dois saves no mesmo segundo: duas cópias");
    // Um save interrompido (aberto, escrito em parte, nunca fechado) não toca no anterior.
    check(OpenCardFile(0, 0, "/SAVEDIR/SLOT0", 0x202) == 0, "abre o save interrompido");
    const int cut = Sync(2);
    check(WriteCardFile(cut, "xx", 2) == 0 && Sync(6) == 2, "escreve uma parte");
    check(contents(root / "SAVEDIR/SLOT0") == "terceiro", "interrompido: o anterior continua");
    check(CloseCardFile(cut) == 0 && Sync(3) == 0, "fecha o interrompido");
    // Limite: 250 cópias antigas viram 200, e um arquivo do jogador fica.
    for (int i = 0; i < 250; i++) {
        char name[64];
        std::snprintf(name, sizeof name, "SLOT0_2001-01-01_00-%02d-%02d", i / 60, i % 60);
        std::ofstream(backups / name) << i;
    }
    std::ofstream(backups / "SLOT0_meu") << "meu";
    save("quarto");
    check(copies() == 201 && std::filesystem::exists(backups / "SLOT0_meu"), "guarda 200 cópias e não toca no resto");
    check(!std::filesystem::exists(backups / "SLOT0_2001-01-01_00-00-00"), "as mais antigas saem primeiro");
    check(ReadCardDirectory(0, 0, "/*", 0, -1, nullptr) == 0 && Sync(13) == 1, "a raiz lista só SAVEDIR");
    check(OpenCardFile(0, 0, "/_copias/SAVEDIR/SLOT0_meu", 0x1) == 0 && Sync(2) == -4, "_copias não abre pelo jogo");

    std::filesystem::remove_all(root, ec);
    std::printf("memcard: %s\n", fails ? "FALHOU" : "ok");
    return fails ? 1 : 0;
}
