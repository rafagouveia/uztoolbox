# UzCatalog: the native results viewer. A project of its own, so building it never reconfigures the UzAsset3D build trees
# that other work uses; it shares the pinned cgltf and nlohmann/json of third_party. From the repository root:
#   cmake -S catalog -B out/catalog
#   cmake --build out/catalog --config Release --parallel 4
#   ctest --test-dir out/catalog -C Release --output-on-failure
cmake_minimum_required(VERSION 3.24)
project(UzCatalog VERSION 1.0.0 LANGUAGES C CXX)
if(NOT MSVC)
    message(FATAL_ERROR "UzCatalog requires the MSVC toolchain.")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# A Release has its symbols beside it (UzCatalog.pdb), so that the log of a fall names functions and lines; the code is the same as without them.
add_compile_options("$<$<CONFIG:Release>:/Zi>")
add_link_options("$<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF;/INCREMENTAL:NO>")

# Shaders become headers at build time: nothing to compile, or to miss, when the program starts.
file(TO_CMAKE_PATH "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin" KITS)
find_program(FXC fxc REQUIRED HINTS "${KITS}/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64" "${KITS}/10.0.26100.0/x64" "${KITS}/10.0.22621.0/x64")
find_program(DXC dxc REQUIRED HINTS "${KITS}/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64" "${KITS}/10.0.26100.0/x64" "${KITS}/10.0.22621.0/x64" NO_DEFAULT_PATH)   # the one of the Windows SDK, that signs what it makes
set(SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
file(MAKE_DIRECTORY "${SHADER_DIR}")
set(SHADER_HEADERS)
# Every entry of a file twice: Shader Model 5.0 for Direct3D 11, and 6.6 for Direct3D 12, the one UzEngine compiles for (bindless.hlsli). <Entry>.hpp has both, as shader_<Entry>.
function(shaders file)
    cmake_parse_arguments(PARSE_ARGV 1 S "" "" "READS;ENTRIES")
    foreach(entry ${S_ENTRIES})
        string(SUBSTRING ${entry} 0 1 stage)
        string(TOLOWER ${stage} stage)
        set(out "${SHADER_DIR}/${entry}")
        set(wx /WX)
        if(file STREQUAL "fsr.hlsl")
            set(wx)
        endif()
        add_custom_command(OUTPUT "${out}.h"
            COMMAND "${FXC}" /nologo ${wx} /O3 /T ${stage}s_5_0 /E ${entry} /Vn g_${entry} /Fh "${out}.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}"
            DEPENDS src/${file} src/bindless.hlsli ${S_READS} VERBATIM)
        add_custom_command(OUTPUT "${out}_6.h"
            COMMAND "${DXC}" -nologo ${wx} -O3 -HV 2018 -D UZ_BINDLESS -Qstrip_debug -T ${stage}s_6_6 -E ${entry} -Vn g6_${entry} -Fh "${out}_6.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}"
            DEPENDS src/${file} src/bindless.hlsli ${S_READS} VERBATIM)
        file(CONFIGURE OUTPUT "${out}.hpp" CONTENT "#pragma once\n#include \"gpu.hpp\"\nusing BYTE = unsigned char;\n#include \"@entry@.h\"\n#include \"@entry@_6.h\"\ninline constexpr catalog::gpu::Code shader_@entry@{g_@entry@, sizeof g_@entry@, g6_@entry@, sizeof g6_@entry@};\n" @ONLY)
        list(APPEND SHADER_HEADERS "${out}.h" "${out}_6.h")
    endforeach()
    set(SHADER_HEADERS ${SHADER_HEADERS} PARENT_SCOPE)
endfunction()
shaders(shaders.hlsl READS src/tiling.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES VSLit VSDepth VSScreen VSFloor VSLine VSUv VSPicture
    PSLit PSCloth PSCutout PSContact PSMomentsV PSMomentsH PSBlur PSFloor PSLine PSPicture PSPictureUi PSDepth PSUnder PSSpread PSStudio PSPortrait PSPortraitShares PSFade)
shaders(many.hlsl READS src/shaders.hlsl src/tiling.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES PSMany PSManyCloth PSManyUnder PSManyTorn PSManyCut)
shaders(stage.hlsl ENTRIES VSSet PSSet PSSetCut VSWhole PSLens PSBright PSHalve PSDouble PSFinish VSCast VSCastCut PSCastCut PSOpen CSGather CSBounce CSForget CSSoak PSRound PSSmaller PSRough PSPick PSAir)
shaders(render.hlsl READS src/shaders.hlsl src/tiling.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli src/leaf.hlsli
    ENTRIES VSDay VSGround VSGrass VSSky PSDayCut PSDay PSGround PSGrass PSSky PSAverage PSGlare PSGlareWide PSDevelop)
shaders(arena.hlsl READS src/skin.hlsli ENTRIES VSWorld VSWorldShadow VSBody VSBodyShadow VSAll PSWorld PSBody PSBehind PSNear PSShow VSFigureShadow PSFigureShadow PSFigure)
shaders(photo.hlsl READS src/shaders.hlsl src/tiling.hlsli src/skin.hlsli src/eye.hlsli src/hair.hlsli ENTRIES VSPlant VSEarth VSBehind HSEarth DSEarth PSCut PSCutOne PSLeaf PSHard PSEarth PSClouds PSPanorama
    PSSides PSBeams PSCount PSGather PSBloom PSBloomWide PSFilm CSMatter CSShine CSFollow)
shaders(fsr.hlsl READS third_party/fsr1/ffx_a.h third_party/fsr1/ffx_fsr1.h ENTRIES PSEasu PSRcas)
shaders(ui.hlsl ENTRIES VSUi PSUi PSSmallerLevel)
shaders(vfx.hlsl ENTRIES VSVfx PSVfxDepth PSVfxPicture)

set(IMGUI third_party/imgui)
add_library(catalog_imgui STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/imgui_impl_win32.cpp)
target_include_directories(catalog_imgui SYSTEM PUBLIC ${IMGUI})
target_compile_definitions(catalog_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS "ImDrawIdx=unsigned int")
target_compile_options(catalog_imgui PRIVATE /W0)

# Lua as C++: its errors are exceptions then, and pass through our functions without leaving anything behind.
file(GLOB LUA third_party/lua/*.c)
set_source_files_properties(${LUA} PROPERTIES LANGUAGE CXX)
add_library(catalog_lua STATIC ${LUA})
target_include_directories(catalog_lua SYSTEM PUBLIC third_party/lua)
target_compile_options(catalog_lua PRIVATE /W0 /TP)

set(MESHOPT ../third_party/meshoptimizer)
add_custom_target(catalog_version COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" -P "${CMAKE_CURRENT_SOURCE_DIR}/version.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" VERBATIM)
add_library(catalog_core STATIC src/rhi/dx11/device.cpp src/rhi/dx12/device.cpp src/gpu.cpp src/fall.cpp src/library.cpp src/now.cpp src/model.cpp src/cloth.cpp src/picture.cpp src/renderer.cpp src/renderer_day.cpp src/renderer_studio.cpp src/renderer_photo.cpp src/sound.cpp src/stage.cpp src/live.cpp src/stage_light.cpp
    src/recorder.cpp src/vfx.cpp src/arena.cpp src/bench.cpp src/blockout.cpp src/figure.cpp src/rein.cpp src/hang.cpp src/motion.cpp src/play.cpp
    ${MESHOPT}/allocator.cpp ${MESHOPT}/simplifier.cpp ${SHADER_HEADERS})
target_include_directories(catalog_core PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(catalog_core SYSTEM PUBLIC ../third_party PRIVATE ${MESHOPT})
target_link_libraries(catalog_core PUBLIC d3d11 d3d12 dxgi windowscodecs ole32 shell32 xaudio2 mfplat mfreadwrite mfuuid dbghelp delayimp PRIVATE catalog_lua)
target_link_options(catalog_core INTERFACE /DELAYLOAD:dbghelp.dll)   # only the process that reads a fall needs it
add_dependencies(catalog_core catalog_version)

# A creature with its originals in one file. Apart from the rest, so that the program without a window and the tests need no graphics.
set(ZSTD ../third_party/zstd/lib)
file(GLOB ZSTD_SOURCES CONFIGURE_DEPENDS ${ZSTD}/common/*.c ${ZSTD}/compress/*.c ${ZSTD}/decompress/*.c)
add_library(catalog_zstd STATIC ${ZSTD_SOURCES})
target_include_directories(catalog_zstd SYSTEM PUBLIC ${ZSTD})
target_compile_definitions(catalog_zstd PRIVATE ZSTD_DISABLE_ASM)
target_compile_options(catalog_zstd PRIVATE /W0)
add_library(catalog_package STATIC src/package.cpp)
target_include_directories(catalog_package PUBLIC src)
target_include_directories(catalog_package SYSTEM PUBLIC ../third_party)
target_link_libraries(catalog_package PUBLIC catalog_zstd bcrypt user32)
add_executable(uzpack src/uzpack.cpp)
target_link_libraries(uzpack PRIVATE catalog_package shell32)

add_library(catalog_app STATIC src/ui_draw.cpp src/icons.cpp src/app.cpp src/app_ui.cpp src/app_frame.cpp src/app_activity.cpp src/app_stage.cpp src/app_edit.cpp src/app_render.cpp src/app_vfx.cpp src/app_pieces.cpp src/pieces.cpp src/app_record.cpp src/app_package.cpp src/package_desk.cpp src/background.cpp src/mounts.cpp src/moves_room.cpp src/restless.cpp)
target_include_directories(catalog_app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(catalog_app PUBLIC catalog_core catalog_imgui catalog_package ole32 dwmapi user32 shell32 xinput)

add_executable(UzCatalog WIN32 src/main.cpp src/UzCatalog.rc src/UzCatalog.manifest)
target_link_libraries(UzCatalog PRIVATE catalog_app shell32)
# Linked aside and swapped in at the end: the program can be in use, by a window or by a script, while it is built.
set_target_properties(UzCatalog PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/linked/$<CONFIG>")
add_custom_command(TARGET UzCatalog POST_BUILD VERBATIM COMMAND "${CMAKE_COMMAND}" "-DFROM=$<TARGET_FILE:UzCatalog>"
    "-DTO=${CMAKE_BINARY_DIR}/$<CONFIG>/UzCatalog.exe" -P "${CMAKE_CURRENT_SOURCE_DIR}/swap.cmake")

foreach(t catalog_core catalog_package uzpack catalog_app UzCatalog)
    target_compile_options(${t} PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(${t} PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(catalog_tests tests/catalog_tests.cpp)
    target_link_libraries(catalog_tests PRIVATE catalog_app)
    target_compile_options(catalog_tests PRIVATE /W4 /permissive- /utf-8)
    add_executable(rein_probe EXCLUDE_FROM_ALL tests/rein_probe.cpp)   # the riding ground without a window, for whoever changes a rein or the clips
    target_link_libraries(rein_probe PRIVATE catalog_core)
    target_compile_options(rein_probe PRIVATE /W4 /permissive- /utf-8)
    add_executable(rein_tests tests/rein_tests.cpp)
    target_link_libraries(rein_tests PRIVATE catalog_core)
    target_compile_options(rein_tests PRIVATE /W4 /permissive- /utf-8)
    add_test(NAME rein_tests COMMAND rein_tests "${CMAKE_CURRENT_SOURCE_DIR}/../../Races/Animations/Play/horse.glb")
    set_tests_properties(rein_tests PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(package_tests tests/package_tests.cpp)
    target_link_libraries(package_tests PRIVATE catalog_package)
    target_compile_options(package_tests PRIVATE /W4 /permissive- /utf-8)
    add_test(NAME package_tests COMMAND package_tests "${CMAKE_CURRENT_BINARY_DIR}/test-work")
    add_executable(package_window_tests tests/package_window_tests.cpp)
    target_link_libraries(package_window_tests PRIVATE catalog_app)
    target_compile_options(package_window_tests PRIVATE /W4 /permissive- /utf-8)
    add_test(NAME package_window_tests COMMAND package_window_tests "${CMAKE_CURRENT_BINARY_DIR}/window-work")
    # A machine without a graphics card, such as a hosted runner: the software renderer draws, and what needs a card is left out by name.
    option(CATALOG_TESTS_SOFTWARE "Run the tests of the catalogue on the software renderer" OFF)
    set(CATALOG_TESTS_WITHOUT "" CACHE STRING "Tests of the catalogue that are left out, with commas")
    set(CATALOG_TESTS_SECONDS 240 CACHE STRING "Time limit of the tests of the catalogue on one backend")
    set(more "")
    if(CATALOG_TESTS_SOFTWARE)
        list(APPEND more --software)
    endif()
    if(CATALOG_TESTS_WITHOUT)
        list(APPEND more --without ${CATALOG_TESTS_WITHOUT})
    endif()
    foreach(backend d3d11 d3d12)
        add_test(NAME catalog_tests_${backend} COMMAND catalog_tests "${CMAKE_CURRENT_BINARY_DIR}/test-work-${backend}" --backend ${backend} ${more})
    endforeach()
    set_tests_properties(catalog_tests_d3d11 catalog_tests_d3d12 PROPERTIES TIMEOUT ${CATALOG_TESTS_SECONDS} RUN_SERIAL TRUE FAIL_REGULAR_EXPRESSION "Direct3D 1[12] (error|warning) [0-9]+")   # what the debug layer says counts too
endif()
