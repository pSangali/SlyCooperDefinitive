# Build do código do jogo (caminho A, i686). Configure com:
#   cmake -S game -B build/game32 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/i686-mingw.cmake
cmake_minimum_required(VERSION 3.25)
project(SlyGame32 LANGUAGES C CXX ASM)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(DECOMP "${ROOT}/build/decomp")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
# Regenera a árvore preparada a cada configuração (third_party nunca é alterado).
execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${ROOT}/tools/port/prepare_decomp.py"
                RESULT_VARIABLE prep_rc)
if(NOT prep_rc EQUAL 0)
  message(FATAL_ERROR "prepare_decomp.py falhou")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${ROOT}/tools/port/prepare_decomp.py" "${ROOT}/tools/port/patches.py")

# Código do jogo: todo src/game.
file(GLOB GAME_SOURCES CONFIGURE_DEPENDS "${DECOMP}/src/game/*.cpp")
# libm do PS2 inteira: preserva os resultados numéricos do jogo.
file(GLOB LIBM_SOURCES CONFIGURE_DEPENDS "${DECOMP}/src/libm/*.c")
# SDK: só as unidades de computação pura (classificação em docs/TECHNICAL_ARCHITECTURE.md).
# As demais (hardware, IOP, runtime C++ antigo) são substituídas por src/port.
set(SDK_PORTABLE
  soft_float.c soft_float_single.c s64_to_float.c s64_to_double.c double_to_u64.c
  divide.c divide_unsigned.c remainder.c remainder_unsigned.c multiply.c
  sort.cpp substring.cpp random.cpp char_class_table.c errno.c library_state.c
  signal.c signal_calls.c abort.c abstract_call.c new_handler.cpp formatted_output.cpp
  mpeg_bit_reader.cpp mpeg_macroblock.cpp mpeg_demultiplexer.cpp mpeg_decoder.cpp
  mpeg_ipu_decode.cpp ipu_transfer.cpp ipu_reset.cpp)
list(TRANSFORM SDK_PORTABLE PREPEND "${DECOMP}/src/sdk/")
# graph.c: biblioteca do GS (só monta pacotes e usa registradores pelo mapa de E/S);
# clear_packet.c: FillClearSpritePacket extraído de src/asm/graph.c por prepare_decomp.py.
list(APPEND SDK_PORTABLE "${DECOMP}/src/sdk/graph.c" "${DECOMP}/src/port_gen/clear_packet.c")
# Compensação de movimento do MPEG: o C do decomp com as instruções MMI de port_mmi.h.
list(APPEND SDK_PORTABLE "${DECOMP}/src/asm/mpeg_motion_compensation.c")
set_source_files_properties("${DECOMP}/src/asm/mpeg_motion_compensation.c" PROPERTIES INCLUDE_DIRECTORIES "${ROOT}/src/port/include")
# vu_section.s: blocos de upload dos microprogramas da VU, gerados de tools/vu.py por prepare_decomp.py.
list(APPEND SDK_PORTABLE "${DECOMP}/src/port_gen/vu_section.s")

set(PORT_SOURCES
  "${ROOT}/src/port/varargs.cpp" "${ROOT}/src/port/layout_checks.cpp" "${ROOT}/src/port/unimplemented.cpp" "${ROOT}/src/port/vu0_micro.cpp" "${ROOT}/src/port/contiguous_globals.s"
  "${ROOT}/src/port/asm_replacements.c" "${ROOT}/src/port/photo_mode.cpp")

add_library(sly_game STATIC ${GAME_SOURCES} ${LIBM_SOURCES} ${SDK_PORTABLE} ${PORT_SOURCES})

# O new do jogo vai ao alocador do jogo, como link/aliases.ld faz no PS2 (__builtin_new e
# __builtin_vec_new -> AllocateObjectMemory, memória zerada da frente do heap): o código conta com
# objetos zerados (Font não tem construtor). A troca é só nos objetos desta biblioteca; o new do
# port (std::vector, filesystem) continua no malloc, fora do heap que o jogo reinicia por fase.
get_filename_component(_sly_cc_dir "${CMAKE_C_COMPILER}" DIRECTORY)
find_program(SLY_OBJCOPY NAMES llvm-objcopy HINTS "${_sly_cc_dir}" REQUIRED)
add_custom_command(TARGET sly_game POST_BUILD
  COMMAND "${SLY_OBJCOPY}" --redefine-sym=__Znwj=__Z20AllocateObjectMemoryj
                           --redefine-sym=__Znaj=__Z20AllocateObjectMemoryj
                           "$<TARGET_FILE:sly_game>"
  COMMENT "sly_game: new -> AllocateObjectMemory")
target_include_directories(sly_game PUBLIC "${DECOMP}/include" "${DECOMP}/src")
# O código do jogo não usa a biblioteca padrão do host: -nostdinc evita choques de nomes.
target_compile_options(sly_game PRIVATE -mno-ms-bitfields -nostdinc -Wno-everything -Werror=return-type -fno-omit-frame-pointer -fmax-type-align=4
  $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++20 -include port_prelude.h -Wno-register -Wno-c++11-narrowing
                            -fno-exceptions -fno-rtti>
  $<$<COMPILE_LANGUAGE:C>:-std=gnu99>)
set_target_properties(sly_game PROPERTIES CXX_STANDARD 20 CXX_EXTENSIONS ON)

# Sonda de link: mostra o que ainda falta implementar (TEMPORÁRIO, até existir o executável real).
# O jogo. Sem --large-address-aware (padrão do lld em i686): o bit 31 de um endereço DMA marca o
# scratchpad (dma.cpp), então nenhum ponteiro do processo pode passar de 2 GB.
set(SDL3_DIR "${ROOT}/third_party/SDL3/i686-w64-mingw32")  # SDL3: pacote oficial MinGW
enable_language(RC)  # o ícone do programa
add_executable(sly_game_exe "${ROOT}/src/port/main.cpp" "${ROOT}/src/port/level_harness.cpp" "${ROOT}/src/port/app.rc")
set_source_files_properties("${ROOT}/src/port/app.rc" PROPERTIES OBJECT_DEPENDS "${ROOT}/src/port/app.ico;${ROOT}/src/port/app.manifest;${ROOT}/src/port/launcher/fundo_livre.jpg;${ROOT}/src/port/launcher/logo.png;${ROOT}/src/port/launcher/conquistas.png;${ROOT}/src/port/movie_filter.bin")
add_custom_command(TARGET sly_game_exe POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
  "${SDL3_DIR}/bin/SDL3.dll" "$<TARGET_FILE_DIR:sly_game_exe>")
# As DLLs do compilador ao lado do executável (abre sem o PATH do run_game.bat) e a pasta de jogar atualizada.
get_filename_component(SLY_RUNTIME "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(SLY_RUNTIME "${SLY_RUNTIME}/../i686-w64-mingw32/bin")
add_custom_command(TARGET sly_game_exe POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SLY_RUNTIME}/libc++.dll" "${SLY_RUNTIME}/libunwind.dll" "$<TARGET_FILE_DIR:sly_game_exe>"
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DEXE=$<TARGET_FILE:sly_game_exe>" -P "${ROOT}/cmake/game_folder.cmake"
  VERBATIM)
set_target_properties(sly_game_exe PROPERTIES OUTPUT_NAME sly_game)
target_link_libraries(sly_game_exe PRIVATE sly_game sly_port)
target_link_options(sly_game_exe PRIVATE -Wl,--error-limit=0 -mwindows)  # sem console: launch.cpp

# Camada do port com acesso ao sistema (Windows): kernel do EE, depois CD, pad, saves, gráficos.
add_library(sly_port STATIC "${ROOT}/src/port/kernel.cpp" "${ROOT}/src/port/host_win32.cpp" "${ROOT}/src/port/launch.cpp" "${ROOT}/src/port/launcher.cpp" "${ROOT}/src/port/hd_setup.cpp" "${ROOT}/src/port/texture_recolor.cpp" "${ROOT}/src/port/disc_textures.cpp" "${ROOT}/src/port/texture_make.cpp" "${ROOT}/src/port/texture_retouch.cpp" "${ROOT}/src/port/process.cpp"
            "${ROOT}/src/port/mpeg2_movie.cpp" "${ROOT}/src/port/movie_upscale.cpp" "${ROOT}/src/port/movie_enhance.cpp"
  "${ROOT}/src/port/cdvd.cpp" "${ROOT}/src/port/iop.cpp" "${ROOT}/src/port/audio.cpp" "${ROOT}/src/port/ipu.cpp" "${ROOT}/src/port/memcard.cpp" "${ROOT}/src/port/saves.cpp" "${ROOT}/src/port/stats.cpp" "${ROOT}/src/port/overlay.cpp" "${ROOT}/src/port/file_check.cpp" "${ROOT}/src/port/pad.cpp" "${ROOT}/src/port/system_services.cpp" "${ROOT}/src/port/io.cpp" "${ROOT}/src/port/dma.cpp" "${ROOT}/src/port/gs_paths.cpp" "${ROOT}/src/port/gs.cpp" "${ROOT}/src/port/gs_dump.cpp" "${ROOT}/src/port/gs_memory.cpp" "${ROOT}/src/port/gs_raster.cpp" "${ROOT}/src/port/gs_display.cpp" "${ROOT}/src/port/gs_thread.cpp" "${ROOT}/src/port/gs_vulkan.cpp" "${ROOT}/src/port/gs_textures.cpp" "${ROOT}/src/port/profiler.cpp" "${ROOT}/src/port/vif.cpp" "${ROOT}/src/port/vu1.cpp" "${ROOT}/src/port/input_script.cpp" "${ROOT}/src/port/input_host.cpp" "${ROOT}/src/port/key_hints.cpp" "${ROOT}/src/port/ui_frame.cpp" "${ROOT}/src/port/host_window.cpp" "${ROOT}/src/port/video_settings.cpp" "${ROOT}/src/port/translation.cpp" "${ROOT}/src/port/captions.cpp" "${ROOT}/src/port/movies.cpp" "${ROOT}/src/port/memory_image.cpp" "${ROOT}/src/ps2/disc/disc_image.cpp" "${ROOT}/src/ps2/disc/disc_index.cpp" "${ROOT}/src/ps2/disc/lzss.cpp")
target_include_directories(sly_port PUBLIC "${ROOT}/src/port/include" "${ROOT}/src")
# Vulkan: só os cabeçalhos do SDK (vulkan-1.dll é carregada em tempo de execução) e o glslc, que
# compila os shaders do GS em SPIR-V embutido no executável (build/.../shaders/*.comp.inc).
file(GLOB VULKAN_SDKS "C:/VulkanSDK/*")
list(SORT VULKAN_SDKS)
list(GET VULKAN_SDKS -1 VULKAN_SDK_DIR)
find_program(GLSLC glslc HINTS "${VULKAN_SDK_DIR}/Bin" REQUIRED)
set(GS_SHADER_DIR "${ROOT}/src/port/shaders")
set(GS_SHADER_OUT "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${GS_SHADER_OUT}")
set(GS_SHADER_INCS "")
file(GLOB GS_SHADER_HEADERS "${GS_SHADER_DIR}/*.glsl")
foreach(shader gs_draw.comp gs_draw_hd.comp gs_upload.comp gs_copy.comp gs_clut.comp gs_display.comp gs_smooth.comp gs_finish.comp gs_overlay.comp gs_movie.comp
               gs_fill.vert gs_fill.frag gs_fill_hd.frag gs_import.vert gs_import.frag gs_export.comp)
  set(source ${shader})
  set(defines "")
  if(shader MATCHES "_hd")  # o mesmo fonte, com texturas HD
    string(REPLACE "_hd" "" source ${shader})
    set(defines -DHD_TEXTURES)
  endif()
  add_custom_command(OUTPUT "${GS_SHADER_OUT}/${shader}.inc"
    COMMAND "${GLSLC}" --target-env=vulkan1.2 -O -mfmt=c -I "${GS_SHADER_DIR}"
            ${defines} -o "${GS_SHADER_OUT}/${shader}.inc" "${GS_SHADER_DIR}/${source}"
    DEPENDS "${GS_SHADER_DIR}/${source}" ${GS_SHADER_HEADERS}
    COMMENT "glslc ${shader}")
  list(APPEND GS_SHADER_INCS "${GS_SHADER_OUT}/${shader}.inc")
endforeach()
add_custom_target(gs_shaders DEPENDS ${GS_SHADER_INCS})
add_dependencies(sly_port gs_shaders)
# Estruturas do Vulkan iniciadas só com sType: o resto zerado é o pretendido.
set_source_files_properties("${ROOT}/src/port/gs_vulkan.cpp" "${ROOT}/src/port/gs_textures.cpp" PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers")
# floor/ceil/round como instrução (ROUNDSS) no caminho quente do GS; resultado idêntico ao da biblioteca.
set_source_files_properties("${ROOT}/src/port/gs_raster.cpp" "${ROOT}/src/port/gs_memory.cpp" PROPERTIES COMPILE_OPTIONS "-msse4.1")
target_include_directories(sly_port PUBLIC "${VULKAN_SDK_DIR}/Include" "${GS_SHADER_OUT}" "${ROOT}/src/port")
# SDL3 (third_party/SDL3, pacote oficial MinGW, i686): janela, teclado e controles.
target_include_directories(sly_port PUBLIC "${SDL3_DIR}/include")
target_link_libraries(sly_port PUBLIC "${SDL3_DIR}/lib/libSDL3.dll.a" winmm mfuuid bcrypt)
target_compile_options(sly_port PRIVATE -mno-ms-bitfields -Wall -Wextra -std=gnu++20 -fno-omit-frame-pointer)

enable_testing()
add_executable(test_kernel "${ROOT}/tests/test_kernel.cpp")
target_link_libraries(test_kernel PRIVATE sly_port)
add_test(NAME kernel COMMAND test_kernel)

add_executable(test_cdvd "${ROOT}/tests/test_cdvd.cpp")
target_link_libraries(test_cdvd PRIVATE sly_port)
add_test(NAME cdvd COMMAND test_cdvd)
set_tests_properties(cdvd PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_iop "${ROOT}/tests/test_iop.cpp")
target_link_libraries(test_iop PRIVATE sly_port)
add_test(NAME iop COMMAND test_iop)

add_executable(test_memcard "${ROOT}/tests/test_memcard.cpp")
target_link_libraries(test_memcard PRIVATE sly_port)
add_test(NAME memcard COMMAND test_memcard "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_saves "${ROOT}/tests/test_saves.cpp")
target_link_libraries(test_saves PRIVATE sly_port)
add_test(NAME saves COMMAND test_saves "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_dma "${ROOT}/tests/test_dma.cpp")
target_link_libraries(test_dma PRIVATE sly_port)
add_test(NAME dma COMMAND test_dma)
add_executable(test_gs "${ROOT}/tests/test_gs.cpp")
target_link_libraries(test_gs PRIVATE sly_port)
add_test(NAME gs COMMAND test_gs)
add_executable(test_gs_raster "${ROOT}/tests/test_gs_raster.cpp")
target_link_libraries(test_gs_raster PRIVATE sly_port)
add_test(NAME gs_raster COMMAND test_gs_raster)
set_tests_properties(gs_raster PROPERTIES ENVIRONMENT "SLY_GS=cpu")
# Mesmo teste com o GS na GPU conferido contra a CPU (sem Vulkan cai na CPU e passa igual).
add_test(NAME gs_raster_vulkan COMMAND test_gs_raster)
set_tests_properties(gs_raster_vulkan PROPERTIES ENVIRONMENT "SLY_GS=verify;SLY_GS_VERIFY_STRICT=1")
add_executable(test_vif "${ROOT}/tests/test_vif.cpp")
target_link_libraries(test_vif PRIVATE sly_port)
add_test(NAME vif COMMAND test_vif)
add_executable(test_input_script "${ROOT}/tests/test_input_script.cpp")
target_link_libraries(test_input_script PRIVATE sly_port)
add_test(NAME input_script COMMAND test_input_script)
add_executable(test_input_host "${ROOT}/tests/test_input_host.cpp")
target_link_libraries(test_input_host PRIVATE sly_port)
add_test(NAME input_host COMMAND test_input_host)

# Diagnóstico: -DSLY_ASAN=ON compila jogo e port com o AddressSanitizer (build separado).
option(SLY_ASAN "AddressSanitizer no jogo e no port" OFF)
if(SLY_ASAN)
  foreach(t sly_game sly_port sly_game_exe)
    target_compile_options(${t} PRIVATE -fsanitize=address)
    target_link_options(${t} PRIVATE -fsanitize=address)
  endforeach()
endif()
add_executable(test_vu1 "${ROOT}/tests/test_vu1.cpp")
target_link_libraries(test_vu1 PRIVATE sly_port)
add_test(NAME vu1 COMMAND test_vu1)

add_executable(test_audio "${ROOT}/tests/test_audio.cpp")
target_link_libraries(test_audio PRIVATE sly_port)
add_test(NAME audio COMMAND test_audio)
set_tests_properties(audio PROPERTIES SKIP_RETURN_CODE 77)
