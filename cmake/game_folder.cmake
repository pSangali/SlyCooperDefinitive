# Pasta de jogar (jogo/): só o executável, as DLLs e o guia. Texturas e vídeos ficam em textures/ e videos/, uma pasta
# acima, e o jogo os acha. Roda sozinho depois de cada compilação, se a pasta já existir; scripts/montar_jogo.bat a cria.
#   cmake -DROOT=... -DEXE=... [-DCREATE=ON] -P cmake/game_folder.cmake
if(DEFINED ENV{SLY_NO_DEPLOY})  # compilações de teste: a pasta de jogar fica como está
  return()
endif()
set(OUT "${ROOT}/jogo")
if(NOT EXISTS "${OUT}")
  if(NOT CREATE)
    return()
  endif()
  # Na criação, leva os saves e as opções de quem jogava em build/game32 (lá ficam como cópia).
  get_filename_component(OLD "${EXE}" DIRECTORY)
  file(MAKE_DIRECTORY "${OUT}")
  foreach(item saves input.ini video.ini)
    if(EXISTS "${OLD}/${item}")
      file(COPY "${OLD}/${item}" DESTINATION "${OUT}")
    endif()
  endforeach()
endif()
file(COPY_FILE "${EXE}" "${OUT}/Sly Cooper.exe" ONLY_IF_DIFFERENT RESULT copied)
if(NOT copied EQUAL 0)
  message(WARNING "jogo/ não foi atualizada (o jogo está aberto?): ${copied}. Feche o jogo e rode scripts/montar_jogo.bat")
  return()
endif()
get_filename_component(BIN "${EXE}" DIRECTORY)
# O ampliador dos vídeos (movie_upscale.cpp) e das texturas (texture_make.cpp), de licença livre; sem ele, o launcher não oferece
# nenhum dos dois.
if(EXISTS "${ROOT}/third_party/realesrgan")
  file(COPY "${ROOT}/third_party/realesrgan/" DESTINATION "${OUT}/ferramentas")
endif()
foreach(dll SDL3.dll libc++.dll libunwind.dll)
  file(COPY "${BIN}/${dll}" DESTINATION "${OUT}")
endforeach()
configure_file("${ROOT}/docs/LEIA-ME.txt" "${OUT}/LEIA-ME.txt" COPYONLY)
