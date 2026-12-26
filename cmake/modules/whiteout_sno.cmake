# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
#
# whiteout_sno: the SNO container and the Diablo III/IV definition tables (the
# Diablo III model reader, sno/d3/native, is whiteout_models'). Built when CASC
# or the Diablo IV .tex reader (WHITEOUT_TEXTURES_D4) needs it.

if(NOT (WHITEOUT_ENABLE_CASC OR (WHITEOUT_ENABLE_TEXTURES AND WHITEOUT_TEXTURES_D4)))
    return()
endif()

set(_whiteout_sno_sources
    src/whiteout/sno/core_toc.cpp

    src/whiteout/sno/d3/sno_defs.cpp

    src/whiteout/sno/d4/binary_types.cpp
    src/whiteout/sno/d4/game.cpp
    src/whiteout/sno/d4/sno_defs.cpp
    src/whiteout/sno/d4/type_layouts.cpp
    src/whiteout/sno/d4/views/actor.cpp
    src/whiteout/sno/d4/views/anim_codec.cpp
    src/whiteout/sno/d4/views/animation.cpp
    src/whiteout/sno/d4/views/appearance.cpp
    src/whiteout/sno/d4/views/effect.cpp
    src/whiteout/sno/d4/views/interface.cpp
    src/whiteout/sno/d4/views/interp_path.cpp
    src/whiteout/sno/d4/views/material.cpp
    src/whiteout/sno/d4/views/particle.cpp
    src/whiteout/sno/d4/views/physics.cpp
    src/whiteout/sno/d4/views/player.cpp
    src/whiteout/sno/d4/views/shader.cpp
    src/whiteout/sno/d4/views/trigger.cpp
    src/whiteout/sno/d4/views/vertex_decode.cpp
    src/whiteout/sno/d4/views/view_util.cpp
    src/whiteout/sno/d4/views/weather.cpp

    src/whiteout/sno/sno_reader.cpp
    src/whiteout/sno/sno_types.cpp
    src/whiteout/sno/sno_value.cpp
)

whiteout_add_module(whiteout_sno
    SOURCES ${_whiteout_sno_sources}
    PUBLIC_LINK whiteout_core
    DEFINE WHITEOUT_HAS_SNO=1)

# The D4 animation sampler matches Diablo IV.exe bit for bit: a fused
# multiply-add would round once where the game rounds twice.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT MSVC)
    foreach(_source IN LISTS _whiteout_sno_sources)
        if(_source MATCHES "/d4/views/anim_codec\\.cpp$")
            set_source_files_properties(${_source} PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
        endif()
    endforeach()
endif()
