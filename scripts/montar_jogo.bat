@echo off
rem Cria (na primeira vez) e atualiza a pasta jogo\ com o que foi compilado em build\game32. Feche o jogo antes.
setlocal
for %%R in ("%~dp0..") do set ROOT=%%~fR
set CMAKE=cmake
where cmake >nul 2>nul || for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Kitware.CMake_*") do for /d %%E in ("%%D\cmake-*") do set CMAKE=%%E\bin\cmake.exe
"%CMAKE%" "-DROOT=%ROOT:\=/%" "-DEXE=%ROOT:\=/%/build/game32/sly_game.exe" -DCREATE=ON -P "%ROOT%\cmake\game_folder.cmake"
