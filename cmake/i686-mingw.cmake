# Toolchain do código do jogo: Clang (llvm-mingw) para i686-w64-windows-gnu.
# O alvo GNU com -mno-ms-bitfields é o que dá às structs o layout do GCC do PS2
# (docs/TECHNICAL_ARCHITECTURE.md).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR i686)

cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH SLY_ROOT)
file(GLOB SLY_LLVM_MINGW LIST_DIRECTORIES true "${SLY_ROOT}/toolchain/llvm-mingw-*")
if(NOT SLY_LLVM_MINGW)
  message(FATAL_ERROR "llvm-mingw não encontrado em ${SLY_ROOT}/toolchain")
endif()
list(GET SLY_LLVM_MINGW 0 SLY_LLVM_MINGW)
if(NOT EXISTS "${SLY_LLVM_MINGW}/bin/i686-w64-mingw32-clang.exe")
  message(FATAL_ERROR "llvm-mingw não encontrado em toolchain/ (ver docs/TECHNICAL_ARCHITECTURE.md)")
endif()

set(CMAKE_C_COMPILER "${SLY_LLVM_MINGW}/bin/i686-w64-mingw32-clang.exe")
set(CMAKE_CXX_COMPILER "${SLY_LLVM_MINGW}/bin/i686-w64-mingw32-clang++.exe")
set(CMAKE_RC_COMPILER "${SLY_LLVM_MINGW}/bin/i686-w64-mingw32-windres.exe")
set(CMAKE_FIND_ROOT_PATH "${SLY_LLVM_MINGW}/i686-w64-mingw32")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
