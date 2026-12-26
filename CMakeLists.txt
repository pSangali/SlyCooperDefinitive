cmake_minimum_required(VERSION 3.25)
project(SlyCooperDefinitive LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8)
else()
  add_compile_options(-Wall -Wextra)
endif()

# Leitura do disco do usuário: ISO, índice do executável, LZSS das fases.
add_library(sly_disc STATIC
  src/ps2/disc/disc_image.cpp
  src/ps2/disc/disc_index.cpp
  src/ps2/disc/lzss.cpp)
target_include_directories(sly_disc PUBLIC src)

add_executable(sly_extract tools/sly_extract/main.cpp)
target_link_libraries(sly_extract PRIVATE sly_disc)

enable_testing()
add_executable(test_disc tests/test_disc.cpp)
target_link_libraries(test_disc PRIVATE sly_disc)
target_compile_definitions(test_disc PRIVATE _CRT_SECURE_NO_WARNINGS)
# Precisa da ISO: SLY_ISO=<caminho> e, para comparar com a extração Python, SLY_REF=<work/extracted>.
add_test(NAME disc COMMAND test_disc)
