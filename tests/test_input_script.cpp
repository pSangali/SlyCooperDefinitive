// Teste do roteiro de entradas: leitura, botões e pressões, eixos, sobreposição e erros.
#include <cstdio>
#include <string>

#include "port_input_script.h"

static int Check(bool ok, const char* what)
{
    if (!ok) std::fprintf(stderr, "falhou: %s\n", what);
    return ok ? 0 : 1;
}

int main()
{
    int fails = 0;
    std::string err;
    const char* text =
        "# comentário\n"
        "10 5 START\n"
        "12 2 CROSS lx=0   # sobrepõe o anterior\n"
        "\n"
        "30 1 UP ry=255\n";
    fails += Check(PortInputScriptParse(text, &err), "roteiro válido");
    PortPadState s = PortInputScriptStateAt(9);
    fails += Check(s.buttons == 0 && s.axes[2] == 0x80, "repouso antes do primeiro trecho");
    s = PortInputScriptStateAt(10);
    fails += Check(s.buttons == 0x0800, "START no quadro 10 (PadButton do jogo)");
    s = PortInputScriptStateAt(13);
    fails += Check(s.buttons == (0x0800 | 0x0040) && s.axes[2] == 0, "START + CROSS e lx=0 no quadro 13");
    fails += Check(s.pressure[6] == 0xFF && s.pressure[0] == 0, "pressão do CROSS");
    s = PortInputScriptStateAt(15);
    fails += Check(s.buttons == 0, "trecho de 5 quadros termina no 15");
    s = PortInputScriptStateAt(30);
    fails += Check(s.buttons == 0x1000 && s.axes[1] == 255 && s.pressure[2] == 0xFF, "UP com ry=255");
    fails += Check(PortInputScriptEnd() == 31, "fim do roteiro");
    fails += Check(!PortInputScriptParse("5 1 JUMP\n", &err) && err.find("linha 1") != std::string::npos,
                   "botão desconhecido é erro com a linha");
    fails += Check(!PortInputScriptParse("1 0 START\n", &err), "duração 0 é erro");
    fails += Check(!PortInputScriptParse("1 1 lx=300\n", &err), "eixo fora de 0..255 é erro");
    if (!fails) std::puts("input_script: ok");
    return fails ? 1 : 0;
}
