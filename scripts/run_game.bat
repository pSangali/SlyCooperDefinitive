@echo off
rem SlyCooperDefinitive: abre o jogo na janela (SDL3). Uso: run_game.bat [caminho da ISO]
rem Teclado: WASD anda, IJKL camera, setas direcional, Espaco = X do PS2, U = quadrado, O = circulo,
rem P = triangulo, Q/E = L1/R1, 1/3 = L2/R2, Enter ou Esc = START, Backspace = SELECT, F11 = tela cheia.
rem Resolucao, formato da tela (16:9, 4:3...), texturas HD e tela cheia: no jogo, Options, Video. Ficam em jogo\video.ini.
rem Controles Xbox, PlayStation e Switch funcionam pelo SDL3.
rem Mouse: gira a camera e as miras; esquerdo = bengala, direito = movimento de ladrao, meio = poder,
rem roda = troca de poder (no Binocucom, zoom), laterais = Binocucom e camera atras do Sly. Nos menus, apontar e clicar.
rem Botoes, teclas e mouse mudam no jogo: Options, Controls (ficam em jogo\input.ini). Acima, as teclas padrao.
rem As dicas do jogo mostram as teclas e o mouse, ou os botoes do PS2, conforme o ultimo aparelho usado.
rem Videos: na primeira vez, START pula; os ja vistos, qualquer botao de acao. SLY_SKIP_MOVIES=1 desliga todos.
rem Saves: jogo\saves; as versoes anteriores ficam em saves\_copias.
rem O jogo acha sozinho a ISO, textures\SCUS-97198 (pacote do PCSX2) e videos\SCUS-97198 (NN.mp4): src\port\launch.cpp.
setlocal
for %%R in ("%~dp0..") do set ROOT=%%~fR
if not exist "%ROOT%\jogo\Sly Cooper.exe" call "%~dp0montar_jogo.bat"
start "" "%ROOT%\jogo\Sly Cooper.exe" %1
