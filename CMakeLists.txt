cmake_minimum_required(VERSION 3.20)
project(Spatia VERSION 1.0.0 LANGUAGES CXX C)
set(SPATIA_VERSION_LABEL "${PROJECT_VERSION}-beta")   # (what the game says it is: 1.0.0-beta)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)

# ---- where it is built (build.sh): build/<os>_<arch>/, the objects under .cmake/, what runs (the game, the server,
# the assets beside them) in portable/, as Strata's ----
string(TOLOWER "${CMAKE_SYSTEM_NAME}" SPATIA_OS)
set(SPATIA_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
if(SPATIA_ARCH MATCHES "^(AMD64|amd64|x64)$")
  set(SPATIA_ARCH x86_64)
elseif(SPATIA_ARCH MATCHES "^(arm64|ARM64)$")
  set(SPATIA_ARCH aarch64)
endif()
set(SPATIA_RUN_DIR "${CMAKE_SOURCE_DIR}/build/${SPATIA_OS}_${SPATIA_ARCH}/portable" CACHE PATH "where the programs go, ready to run")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${SPATIA_RUN_DIR})

# Windows: cross-built with MinGW-w64 (./build.sh windows; cmake/mingw-w64.cmake), everything linked in, so that
# spatia.exe needs nothing beside it but its assets
if(WIN32)
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static -static-libgcc -static-libstdc++")
endif()

find_package(Threads REQUIRED)
option(SPATIA_CLIENT "build the game (not only the server)" ON)

# ---- what everything uses ----
FetchContent_Declare(stb URL https://github.com/nothings/stb/archive/2c980bb59875b0d32144a71867fbdebb2f77cd20.tar.gz)
FetchContent_MakeAvailable(stb)
# Monocypher: the characters' signatures (Ed25519) and SHA-256, everywhere (no OpenSSL needed)
FetchContent_Declare(monocypher URL https://github.com/LoupVaillant/Monocypher/archive/refs/tags/4.0.2.tar.gz)
FetchContent_MakeAvailable(monocypher)
add_library(monocypher STATIC ${monocypher_SOURCE_DIR}/src/monocypher.c ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_include_directories(monocypher PUBLIC ${monocypher_SOURCE_DIR}/src ${monocypher_SOURCE_DIR}/src/optional)
find_package(nlohmann_json 3 QUIET)
if(NOT nlohmann_json_FOUND)
  FetchContent_Declare(json URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
  FetchContent_MakeAvailable(json)
endif()
# earcut: Forma's faces (with holes) into triangles
FetchContent_Declare(earcut URL https://github.com/mapbox/earcut.hpp/archive/refs/tags/v2.2.4.tar.gz SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(earcut)

# ufbx: FBX and OBJ (skins, blend shapes, materials); cgltf: glTF and GLB. Players bring models in any of them.
FetchContent_Declare(ufbx URL https://github.com/ufbx/ufbx/archive/refs/tags/v0.20.0.tar.gz SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(ufbx)
add_library(ufbx STATIC ${ufbx_SOURCE_DIR}/ufbx.c)
target_include_directories(ufbx SYSTEM PUBLIC ${ufbx_SOURCE_DIR})
set_target_properties(ufbx PROPERTIES POSITION_INDEPENDENT_CODE ON)
FetchContent_Declare(cgltf URL https://github.com/jkuhlmann/cgltf/archive/refs/tags/v1.14.tar.gz SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(cgltf)
file(WRITE ${CMAKE_BINARY_DIR}/cgltf_impl.c "#define CGLTF_IMPLEMENTATION\n#include <cgltf.h>\n")
add_library(cgltf STATIC ${CMAKE_BINARY_DIR}/cgltf_impl.c)
target_include_directories(cgltf SYSTEM PUBLIC ${cgltf_SOURCE_DIR})

# QuickJS (quickjs-ng): avatars' own scripts (client/avatar_script.cpp), the engine alone (no libc: no files, no OS,
# no network for a script to reach), as Strata's content packs
FetchContent_Declare(quickjs URL https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.10.1.tar.gz
                     URL_HASH SHA256=4e917eea3bb6051a0551fdd3aac45199ff705fa08920c15b824a08c5fbb032e4
                     SOURCE_SUBDIR _no_cmake_)
FetchContent_MakeAvailable(quickjs)
add_library(quickjs STATIC ${quickjs_SOURCE_DIR}/cutils.c ${quickjs_SOURCE_DIR}/libregexp.c ${quickjs_SOURCE_DIR}/libunicode.c
                           ${quickjs_SOURCE_DIR}/quickjs.c ${quickjs_SOURCE_DIR}/xsum.c)
target_include_directories(quickjs SYSTEM PUBLIC ${quickjs_SOURCE_DIR})
target_compile_definitions(quickjs PRIVATE _GNU_SOURCE)
set_target_properties(quickjs PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
target_compile_options(quickjs PRIVATE -w)
target_link_libraries(quickjs PUBLIC m)

# SpeexDSP: the microphone's echo cancellation and noise suppression
FetchContent_Declare(speexdsp URL https://github.com/xiph/speexdsp/archive/refs/tags/SpeexDSP-1.2.1.tar.gz
                     URL_HASH SHA256=d17ca363654556a4ff1d02cc13d9eb1fc5a8642c90b40bd54ce266c3807b91a7 SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(speexdsp)
file(WRITE ${CMAKE_BINARY_DIR}/speexdsp_gen/speexdsp_config_types.h
     "#pragma once\n#include <stdint.h>\ntypedef int16_t spx_int16_t;\ntypedef uint16_t spx_uint16_t;\ntypedef int32_t spx_int32_t;\ntypedef uint32_t spx_uint32_t;\n")
add_library(speexdsp STATIC ${speexdsp_SOURCE_DIR}/libspeexdsp/preprocess.c ${speexdsp_SOURCE_DIR}/libspeexdsp/mdf.c
            ${speexdsp_SOURCE_DIR}/libspeexdsp/filterbank.c ${speexdsp_SOURCE_DIR}/libspeexdsp/fftwrap.c
            ${speexdsp_SOURCE_DIR}/libspeexdsp/kiss_fft.c ${speexdsp_SOURCE_DIR}/libspeexdsp/kiss_fftr.c)
target_include_directories(speexdsp SYSTEM PUBLIC ${speexdsp_SOURCE_DIR}/include ${CMAKE_BINARY_DIR}/speexdsp_gen ${speexdsp_SOURCE_DIR}/include/speex)
target_compile_definitions(speexdsp PRIVATE FLOATING_POINT USE_KISS_FFT EXPORT= HAVE_STDINT_H)
set_target_properties(speexdsp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(speexdsp PRIVATE -w)

# miniz: .avatar and .world are zip archives (read by the game and the host, written by spatia-pack)
FetchContent_Declare(miniz URL https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(miniz)
add_library(miniz STATIC ${miniz_SOURCE_DIR}/miniz.c)
target_include_directories(miniz SYSTEM PUBLIC ${miniz_SOURCE_DIR})
set_target_properties(miniz PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(miniz PRIVATE -w)

# Animus: the engine Spatia shares with Forma (Forma's geometry kernel, no Qt: a world's entities move as Forma's Game
# Mode moves them, their scripts run on its prelude; and the physics, on Jolt Physics: Jorrit Rouwe and contributors,
# MIT licence, github.com/jrouwe/JoltPhysics). From beside us (../Animus), or else fetched.
set(ANIMUS_DIR "${CMAKE_SOURCE_DIR}/../Animus" CACHE PATH "Animus' source tree")
set(ANIMUS_SHARED OFF CACHE BOOL "" FORCE)
set(ANIMUS_TESTS OFF CACHE BOOL "" FORCE)
# (its renderer draws the level on Vulkan, on our device: src/engine/vk compiles the memory allocator it shares)
set(ANIMUS_VMA_IMPLEMENTATION OFF CACHE BOOL "" FORCE)
if(EXISTS "${ANIMUS_DIR}/CMakeLists.txt")
  add_subdirectory("${ANIMUS_DIR}" "${CMAKE_BINARY_DIR}/animus" EXCLUDE_FROM_ALL)
else()
  FetchContent_Declare(Animus GIT_REPOSITORY https://github.com/Dev1lroot/Animus.git GIT_TAG main GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Animus)
endif()
target_compile_options(animus PRIVATE -w)
# (Jolt's licence goes with what is built: the MIT licence asks that its notice go with every copy)
animus_copy_licenses("${SPATIA_RUN_DIR}/licenses")

add_library(spatia_common STATIC
  src/common/net.cpp
  src/common/stream_relay.cpp
  src/common/world_extras.cpp
  src/common/types.cpp
  src/common/forma_model.cpp
  src/common/model_lod.cpp
  src/common/model_import.cpp
  src/common/store.cpp
  src/engine/identity.cpp
  src/engine/identity_mono.cpp
  src/engine/threads.cpp
  src/server/host.cpp
  src/server/keep.cpp
  src/server/physics.cpp
  src/common/level_shape.cpp
  src/client/session.cpp
  src/client/lipsync.cpp
  src/client/avatar_script.cpp
  src/common/archive.cpp
  src/common/forma_state.cpp
  src/common/world_scripts.cpp
  src/common/pack_check.cpp src/common/pack_sign.cpp src/common/avatar_seal.cpp src/common/avatar_stream.cpp src/common/creator_project.cpp src/common/prop.cpp src/common/ground.cpp src/common/library.cpp src/common/api_server.cpp src/common/hand_joints.cpp src/common/ray_pick.cpp src/common/edit_snap.cpp src/common/edit_shape.cpp src/common/game_rules.cpp src/common/xr_runtimes.cpp src/common/ease.cpp src/common/poses.cpp src/common/forma_pack.cpp src/common/osc.cpp src/common/model_history.cpp src/common/primitives.cpp
  src/engine/image.cpp
)
target_include_directories(spatia_common PUBLIC src)
target_include_directories(spatia_common SYSTEM PUBLIC ${earcut_SOURCE_DIR}/include)
target_compile_definitions(spatia_common PUBLIC SPATIA_MONOCYPHER SPATIA_VERSION="${SPATIA_VERSION_LABEL}"
                           SPATIA_SOURCE_ASSETS="${CMAKE_SOURCE_DIR}/assets")
target_link_libraries(spatia_common PUBLIC nlohmann_json::nlohmann_json Threads::Threads monocypher ufbx cgltf quickjs miniz animus)
target_include_directories(spatia_common PRIVATE ${stb_SOURCE_DIR})
target_compile_definitions(spatia_common PUBLIC SPATIA_STB_IMAGE)
if(WIN32)
  target_compile_definitions(spatia_common PUBLIC _WIN32_WINNT=0x0600 NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(spatia_common PUBLIC ws2_32 bcrypt)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(spatia_common PRIVATE -Wall -Wextra)
endif()

# ---- the dedicated host ----
add_executable(spatia-server src/server/main.cpp)
target_link_libraries(spatia-server PRIVATE spatia_common)

# ---- tests ----
enable_testing()
add_executable(spatia_tests tests/test_main.cpp)
target_link_libraries(spatia_tests PRIVATE spatia_common)

# ---- the packing tool: .avatar and .world, checked as they are made ----
add_executable(spatia-pack src/tools/pack.cpp)
target_link_libraries(spatia-pack PRIVATE spatia_common)
set_target_properties(spatia_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# (each test in a program of its own, by its name in test_main.cpp's list, so that ctest -j runs them side by side)
file(STRINGS ${CMAKE_SOURCE_DIR}/tests/test_main.cpp SPATIA_TESTS REGEX "^        T\\(test[A-Za-z0-9]+\\),$")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/test_main.cpp)
foreach(line ${SPATIA_TESTS})
  string(REGEX REPLACE ".*T\\((test[A-Za-z0-9]+)\\).*" "\\1" name ${line})
  add_test(NAME ${name} COMMAND spatia_tests ${name} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endforeach()

if(NOT SPATIA_CLIENT)
  return()
endif()

# ---- the game ----
# GLFW: the system's if it has one, else built from source (with X11: OpenXR's OpenGL binding goes through GLX;
# Windows: always from source, linked in)
if(NOT WIN32)
  find_package(glfw3 3.3 QUIET)
endif()
if(NOT glfw3_FOUND)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glfw URL https://github.com/glfw/glfw/archive/refs/tags/3.4.tar.gz)
  FetchContent_MakeAvailable(glfw)
endif()
if(WIN32)
  set(SPATIA_GL_LIB opengl32)
else()
  find_package(OpenGL REQUIRED COMPONENTS OpenGL)
  set(SPATIA_GL_LIB OpenGL::OpenGL)
endif()
# voice: miniaudio (the sound devices) and Opus, built in
FetchContent_Declare(miniaudio URL https://github.com/mackron/miniaudio/archive/refs/tags/0.11.22.tar.gz SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(miniaudio)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)   # (Opus builds its own tests when anything turned this on)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(opus URL https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz)
FetchContent_MakeAvailable(opus)

add_executable(spatia
  src/client/main.cpp
  src/client/browser.cpp
  src/client/app.cpp
  src/client/screens.cpp
  src/client/file_dialog.cpp
  src/client/binds.cpp
  src/client/api.cpp
  src/client/recorder.cpp
  src/client/previews.cpp
  src/client/world.cpp
  src/client/level_renderer.cpp
  src/client/pen.cpp
  src/client/avatar_streams.cpp
  src/client/editor.cpp
  src/client/wand.cpp src/client/magnet.cpp src/client/mop.cpp src/client/aura.cpp
  src/client/loading.cpp
  src/client/avatar.cpp
  src/client/render.cpp
  src/client/postfx.cpp
  src/client/ui.cpp
  src/client/intro.cpp
  src/engine/gl.cpp
  src/engine/vr.cpp
  src/engine/vr_targets.cpp
  src/engine/voice.cpp
  src/engine/miniaudio.cpp
)
target_include_directories(spatia PRIVATE ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR})
target_compile_definitions(spatia PRIVATE GLFW_INCLUDE_NONE SPATIA_STB_IMAGE)
target_link_libraries(spatia PRIVATE spatia_common glfw ${SPATIA_GL_LIB} opus speexdsp ${CMAKE_DL_LIBS})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(spatia PRIVATE -Wall -Wextra)
endif()

# Raccoon, the other browser the browser screens may use (Settings > Browser): a program beside the game, in Rust, from
# Raccoon's sources beside us. Without them, or without cargo, the game has Firefox alone (and says so).
set(RACCOON_DIR "${CMAKE_SOURCE_DIR}/../Raccoon")
find_program(SPATIA_CARGO cargo HINTS $ENV{HOME}/.cargo/bin NO_CMAKE_FIND_ROOT_PATH)
option(SPATIA_RACCOON "build Raccoon's program for the browser screens, where cargo and ../Raccoon are" ON)
if(SPATIA_RACCOON AND SPATIA_CARGO AND EXISTS ${RACCOON_DIR}/app/Cargo.toml)
  set(raccoon_out ${CMAKE_BINARY_DIR}/raccoon-screen)
  set(raccoon_env CARGO_TARGET_DIR=${raccoon_out})
  set(raccoon_args build --release --quiet)
  if(WIN32 AND CMAKE_CROSSCOMPILING)
    set(raccoon_triple x86_64-pc-windows-gnu)
    list(APPEND raccoon_args --target ${raccoon_triple})
    list(APPEND raccoon_env CC_x86_64_pc_windows_gnu=${CMAKE_C_COMPILER} CXX_x86_64_pc_windows_gnu=${CMAKE_CXX_COMPILER}
         CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER=${CMAKE_C_COMPILER})
    set(raccoon_exe ${raccoon_out}/${raccoon_triple}/release/spatia-raccoon.exe)
  else()
    set(raccoon_exe ${raccoon_out}/release/spatia-raccoon${CMAKE_EXECUTABLE_SUFFIX})
  endif()
  # (cargo itself knows what has changed: asked each time, at once done when nothing has. Raccoon failing to build
  # doesn't stop the game's: it goes on with Firefox)
  add_custom_target(spatia-raccoon ALL
    COMMAND ${CMAKE_COMMAND} -E env ${raccoon_env} ${SPATIA_CARGO} ${raccoon_args} && ${CMAKE_COMMAND} -E copy_if_different ${raccoon_exe} ${SPATIA_RUN_DIR}/ || ${CMAKE_COMMAND} -E echo "Raccoon didn't build: the browser screens have Firefox alone"
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tools/raccoon-screen
    COMMENT "Raccoon for the browser screens" VERBATIM)
endif()

if(WIN32)
  target_link_libraries(spatia PRIVATE gdi32 comdlg32 shell32 ole32)
  target_link_options(spatia PRIVATE -Wl,--subsystem,windows)   # (no console window behind the game; main() stays)
endif()

# VR (src/engine/vr.cpp, Strata's): OpenXR through GLX, so GLFW must open an X11 window (on Wayland: XWayland).
# Windows: through WGL, with OpenXR's loader built from source and linked in (it finds SteamVR, the Oculus/Meta
# runtime, WMR ... from the registry, as every OpenXR game does)
if(WIN32)
  set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
  set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
  set(BUILD_WITH_SYSTEM_JSONCPP OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(openxr URL https://github.com/KhronosGroup/OpenXR-SDK/archive/refs/tags/release-1.1.49.tar.gz)
  FetchContent_MakeAvailable(openxr)
  target_compile_definitions(spatia PRIVATE SPATIA_VR)
  set_source_files_properties(src/engine/vr.cpp PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers")
  target_include_directories(spatia PRIVATE ${openxr_SOURCE_DIR}/include)
  target_link_libraries(spatia PRIVATE openxr_loader advapi32 cfgmgr32 pathcch)
  message(STATUS "VR: OpenXR (linked in; start the game with --vr)")
endif()
if(UNIX AND NOT APPLE)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(OPENXR QUIET openxr)
  endif()
  find_package(OpenGL QUIET COMPONENTS GLX)
  find_package(X11 QUIET)
  if(OPENXR_FOUND AND TARGET OpenGL::GLX AND X11_FOUND)
    target_compile_definitions(spatia PRIVATE SPATIA_VR)
    # (vr.cpp calls OpenGL itself, through GLX: VR draws with OpenGL, never through the Vulkan layer)
    set_source_files_properties(src/engine/vr.cpp PROPERTIES COMPILE_DEFINITIONS GL_GLEXT_PROTOTYPES
                                COMPILE_OPTIONS "-Wno-missing-field-initializers")
    target_include_directories(spatia PRIVATE ${OPENXR_INCLUDE_DIRS})
    target_link_libraries(spatia PRIVATE ${OPENXR_LINK_LIBRARIES} OpenGL::GLX X11::X11)
    message(STATUS "VR: OpenXR ${OPENXR_VERSION} (start the game with --vr)")
  else()
    message(STATUS "VR: off (needs OpenXR, GLX and X11: libopenxr-dev libx11-dev)")
  endif()
endif()

# Vulkan (src/engine/vk/, Strata's): the game's drawing goes through Vulkan underneath its OpenGL calls (each one a
# pointer: gl_functions.hpp); --opengl, or VR (OpenXR is handed OpenGL's images), draws with OpenGL itself
option(SPATIA_VULKAN "the game renders through Vulkan (--opengl: OpenGL)" ON)
if(WIN32)   # (Windows draws with OpenGL, as VR does everywhere: MinGW has no Vulkan loader to link to)
  set(SPATIA_VULKAN OFF)
endif()
if(SPATIA_VULKAN)
  find_package(Vulkan QUIET)
  if(NOT Vulkan_FOUND)
    message(STATUS "Vulkan: off (no Vulkan headers and loader: libvulkan-dev); the game draws with OpenGL")
    set(SPATIA_VULKAN OFF)
  endif()
endif()
target_sources(spatia PRIVATE src/engine/gl_functions.cpp)
target_compile_definitions(spatia PRIVATE SPATIA_GL_LOADER)
if(SPATIA_VULKAN)
  set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
  set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
  set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
  set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
  set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
  set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glslang URL https://github.com/KhronosGroup/glslang/archive/refs/tags/15.1.0.tar.gz)
  FetchContent_MakeAvailable(glslang)
  FetchContent_Declare(vma URL https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.1.0.tar.gz)
  FetchContent_MakeAvailable(vma)
  target_sources(spatia PRIVATE src/engine/vk/vkgl.cpp src/engine/vk/vkshader.cpp)
  set_source_files_properties(src/engine/vk/vkgl.cpp PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers")   # (Strata's style)
  target_compile_definitions(spatia PRIVATE SPATIA_VULKAN)
  target_include_directories(spatia PRIVATE ${vma_SOURCE_DIR}/include)
  target_link_libraries(spatia PRIVATE Vulkan::Vulkan glslang glslang-default-resource-limits)
  message(STATUS "Vulkan: on (the default; --opengl for OpenGL)")
endif()

# ---- DLSS (NVIDIA's, through NGX: src/engine/vk/vkgl.cpp, Strata's), on Vulkan. The SDK (github.com/NVIDIA/DLSS: its
# headers and Linux libraries only) fetched into the build tree, never kept in the repository; its DLSS library
# (libnvidia-ngx-dlss.so) goes beside the game, where NGX looks for it. The SDK's licence: <the build
# tree>/_deps/dlss-sdk/LICENSE.txt. As Strata's CMakeLists does it ----
option(SPATIA_DLSS "DLSS through NVIDIA's NGX (Linux, Vulkan)" ON)
if(SPATIA_VULKAN AND SPATIA_DLSS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  set(SPATIA_DLSS_VERSION 310.9.16)
  set(SPATIA_DLSS_SDK ${CMAKE_BINARY_DIR}/_deps/dlss-sdk)
  if(NOT EXISTS ${SPATIA_DLSS_SDK}/include/nvsdk_ngx_vk.h)
    find_package(Git QUIET)
    if(GIT_FOUND)
      message(STATUS "DLSS: fetching the SDK (v${SPATIA_DLSS_VERSION})")
      set(clone_rc 0)
      if(NOT EXISTS ${SPATIA_DLSS_SDK}/.git)   # (else begun before and cut short: only its files are to come)
        execute_process(COMMAND ${GIT_EXECUTABLE} clone -q --depth 1 --branch v${SPATIA_DLSS_VERSION} --filter=blob:none --sparse
                                https://github.com/NVIDIA/DLSS.git ${SPATIA_DLSS_SDK} RESULT_VARIABLE clone_rc)
      endif()
      if(clone_rc EQUAL 0)
        execute_process(COMMAND ${GIT_EXECUTABLE} -C ${SPATIA_DLSS_SDK} sparse-checkout set include lib/Linux_x86_64/rel)   # (and the files beside rel: libnvsdk_ngx.a)
      endif()
    endif()
  endif()
  set(SPATIA_DLSS_LIB ${SPATIA_DLSS_SDK}/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.${SPATIA_DLSS_VERSION})
  if(EXISTS ${SPATIA_DLSS_SDK}/include/nvsdk_ngx_vk.h AND EXISTS ${SPATIA_DLSS_LIB})
    target_compile_definitions(spatia PRIVATE SPATIA_DLSS)
    target_include_directories(spatia SYSTEM PRIVATE ${SPATIA_DLSS_SDK}/include)
    target_link_libraries(spatia PRIVATE ${SPATIA_DLSS_SDK}/lib/Linux_x86_64/libnvsdk_ngx.a ${CMAKE_DL_LIBS})
    add_custom_command(TARGET spatia POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SPATIA_DLSS_LIB} ${SPATIA_RUN_DIR}/)
    message(STATUS "DLSS: on (SDK ${SPATIA_DLSS_VERSION}; needs an RTX GPU at run time)")
  else()
    message(WARNING "DLSS: off (no SDK: git, and github.com/NVIDIA/DLSS reachable, fetch it)")
  endif()
endif()

# ---- Spatia Creator Companion: packages made, opened, signed and tried out (src/creator) ----
# (OpenGL alone: no VR, no Vulkan; the game's own drawing, avatars, UI and lipsync)
add_executable(spatia-creator
  src/creator/main.cpp
  src/creator/creator.cpp
  src/client/file_dialog.cpp
  src/client/world.cpp
  src/client/avatar.cpp
  src/client/render.cpp
  src/client/ui.cpp
  src/engine/gl.cpp
  src/engine/gl_functions.cpp
  src/engine/voice.cpp
  src/engine/miniaudio.cpp
)
target_include_directories(spatia-creator PRIVATE ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR})
target_compile_definitions(spatia-creator PRIVATE GLFW_INCLUDE_NONE SPATIA_STB_IMAGE SPATIA_GL_LOADER)
target_link_libraries(spatia-creator PRIVATE spatia_common glfw ${SPATIA_GL_LIB} opus speexdsp ${CMAKE_DL_LIBS})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(spatia-creator PRIVATE -Wall -Wextra)
endif()
if(WIN32)
  target_link_libraries(spatia-creator PRIVATE gdi32 comdlg32 shell32 ole32)
  target_link_options(spatia-creator PRIVATE -Wl,--subsystem,windows)
endif()
add_dependencies(spatia-creator spatia)   # (beside the game, with its assets)

# the assets beside the programs
add_custom_command(TARGET spatia POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets ${SPATIA_RUN_DIR}/assets)

# the avatars, the world and the prop shipped with the game: made (and checked) by spatia-pack from their folders in
# assets/. Every folder in assets/avatars with an avatar.json is packed (yours too, kept there unpublished: see .gitignore)
file(GLOB_RECURSE SPATIA_BUTTONBOX_FILES ${CMAKE_SOURCE_DIR}/assets/props/buttonbox/*)
add_custom_command(OUTPUT ${SPATIA_RUN_DIR}/assets/props/buttonbox.prop
                   COMMAND ${CMAKE_COMMAND} -E make_directory ${SPATIA_RUN_DIR}/assets/props
                   COMMAND spatia-pack prop ${CMAKE_SOURCE_DIR}/assets/props/buttonbox -o ${SPATIA_RUN_DIR}/assets/props/buttonbox.prop
                   DEPENDS spatia-pack ${SPATIA_BUTTONBOX_FILES} COMMENT "Packing buttonbox.prop")
set(SPATIA_AVATAR_PACKAGES)
file(GLOB SPATIA_AVATAR_DIRS LIST_DIRECTORIES true ${CMAKE_SOURCE_DIR}/assets/avatars/*)
foreach(dir ${SPATIA_AVATAR_DIRS})
  if(IS_DIRECTORY ${dir} AND EXISTS ${dir}/avatar.json)
    get_filename_component(name ${dir} NAME)
    file(GLOB_RECURSE files ${dir}/*)
    add_custom_command(OUTPUT ${SPATIA_RUN_DIR}/assets/avatars/${name}.avatar
                       COMMAND ${CMAKE_COMMAND} -E make_directory ${SPATIA_RUN_DIR}/assets/avatars
                       COMMAND spatia-pack avatar ${dir} -o ${SPATIA_RUN_DIR}/assets/avatars/${name}.avatar
                       DEPENDS spatia-pack ${files} COMMENT "Packing ${name}.avatar")
    list(APPEND SPATIA_AVATAR_PACKAGES ${SPATIA_RUN_DIR}/assets/avatars/${name}.avatar)
  endif()
endforeach()
set(SPATIA_WORLD_PACKAGES)   # (every folder in assets/worlds with a world.json)
file(GLOB SPATIA_WORLD_DIRS LIST_DIRECTORIES true ${CMAKE_SOURCE_DIR}/assets/worlds/*)
foreach(dir ${SPATIA_WORLD_DIRS})
  if(IS_DIRECTORY ${dir} AND EXISTS ${dir}/world.json)
    get_filename_component(name ${dir} NAME)
    file(GLOB_RECURSE files ${dir}/*)
    add_custom_command(OUTPUT ${SPATIA_RUN_DIR}/assets/worlds/${name}.world
                       COMMAND ${CMAKE_COMMAND} -E make_directory ${SPATIA_RUN_DIR}/assets/worlds
                       COMMAND spatia-pack world ${dir} -o ${SPATIA_RUN_DIR}/assets/worlds/${name}.world
                       DEPENDS spatia-pack ${files} COMMENT "Packing ${name}.world")
    list(APPEND SPATIA_WORLD_PACKAGES ${SPATIA_RUN_DIR}/assets/worlds/${name}.world)
  endif()
endforeach()
add_custom_target(packages ALL DEPENDS ${SPATIA_AVATAR_PACKAGES} ${SPATIA_WORLD_PACKAGES}
                  ${SPATIA_RUN_DIR}/assets/props/buttonbox.prop)
if(TARGET spatia)
  add_dependencies(packages spatia)   # (after the assets are copied beside it)
endif()
