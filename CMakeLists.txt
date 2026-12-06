cmake_minimum_required(VERSION 3.24)

project(tattie
  VERSION 0.1.0
  DESCRIPTION "Code-first, agent-first 3D game engine in C11 on WebGPU"
  LANGUAGES C CXX
)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TATTIE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(TATTIE_SANITIZERS "Enable ASan and UBSan in Debug builds (Clang/GCC)" ON)
option(TATTIE_WEB "Require Emscripten toolchain for web builds" OFF)

if(TATTIE_WEB AND NOT EMSCRIPTEN)
  message(FATAL_ERROR "Web builds require Emscripten (run with: emcmake cmake --preset web)")
endif()

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/dawn.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdl3.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/cglm.cmake)

tattie_use_cglm(TATTIE_CGLM_TARGET)

if(EMSCRIPTEN)
  tattie_use_emdawnwebgpu(TATTIE_EMDAWNWEBGPU_PORT)
else()
  tattie_use_prebuilt_dawn()
  tattie_use_sdl3(TATTIE_SDL3_TARGET)
endif()

add_executable(tattie
  src/main.c
  src/jsonc.c
  src/ecs.c
  src/components.c
  src/json_out.c
  src/diag.c
  src/cli_util.c
  src/fs.c
  src/schema.c
  src/scene.c
  src/scene_file.c
  src/style.c
  src/detmath.c
  src/headless.c
  src/world_state.c
  src/rng.c
  src/sim.c
  src/strbuf.c
  src/json_tree.c
  src/platform.c
  src/gpu.c
  src/gpu_surface.c
  src/gpu_surface_sdl.c
  src/app.c
  src/render_scene.c
  src/render_toon.c
  src/mesh.c
  src/world_noise.c
  src/world_mesh.c
  src/world_file.c
  src/world_gen.c
  src/ipc.c
  src/file_stamp.c
  src/viewer.c
  src/viewer_ctl.c
  src/agent_util.c
)

if(EMSCRIPTEN)
  target_sources(tattie PRIVATE src/app_driver_web.c)
else()
  set(TATTIE_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
  set(TATTIE_SKILL_TEMPLATE ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/SKILL.md.in)
  set(TATTIE_SKILL_LINES ${TATTIE_GENERATED_DIR}/agent_skill_lines.inc)
  set(TATTIE_EMBED_SKILL ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_skill.cmake)

  add_custom_command(
    OUTPUT ${TATTIE_SKILL_LINES}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${TATTIE_GENERATED_DIR}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${TATTIE_SKILL_TEMPLATE} -DOUTPUT=${TATTIE_SKILL_LINES} -P ${TATTIE_EMBED_SKILL}
    DEPENDS ${TATTIE_SKILL_TEMPLATE} ${TATTIE_EMBED_SKILL}
    COMMENT "Embedding src/agent/SKILL.md.in"
    VERBATIM
  )

  target_sources(tattie PRIVATE
    src/cli.c
    src/cmd_build.c
    src/cmd_check.c
    src/cmd_inspect.c
    src/cmd_run.c
    src/cmd_test.c
    src/test_file.c
    src/cmd_agent.c
    src/agent_skill.c
    src/agent_hooks.c
    src/gpu_info.c
    src/render_triangle.c
    src/cmd_gpu_info.c
    src/cmd_triangle.c
    src/cmd_serve.c
    src/offscreen.c
    src/png.c
    src/image_diff.c
    src/cmd_shot.c
    src/cmd_view.c
    src/cmd_ctl.c
    src/cmd_world.c
    src/app_driver_native.c
    ${TATTIE_SKILL_LINES}
  )

  target_include_directories(tattie PRIVATE ${TATTIE_GENERATED_DIR})
endif()

target_include_directories(tattie PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_include_directories(tattie SYSTEM PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf
)

target_link_libraries(tattie PRIVATE ${TATTIE_CGLM_TARGET})

target_compile_definitions(tattie PRIVATE
  TATTIE_VERSION="${PROJECT_VERSION}"
  TATTIE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
  target_link_libraries(tattie PRIVATE m)
endif()

if(WIN32)
  target_link_libraries(tattie PRIVATE ws2_32)
endif()

if(EMSCRIPTEN)
  target_compile_definitions(tattie PRIVATE TATTIE_PLATFORM_WEB=1)
  set(TATTIE_WEB_SHELL ${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html)
  file(GLOB TATTIE_WEB_SCENES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/scenes/*.jsonc)
  file(GLOB_RECURSE TATTIE_WEB_ASSETS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/*)
  file(GLOB TATTIE_WEB_STYLES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/styles/*.style.jsonc)
  file(GLOB TATTIE_WEB_WORLDS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/worlds/*.jsonc)
  set_target_properties(tattie PROPERTIES
    SUFFIX ".html"
    LINKER_LANGUAGE CXX
    LINK_DEPENDS "${TATTIE_WEB_SHELL};${TATTIE_WEB_SCENES};${TATTIE_WEB_ASSETS};${TATTIE_WEB_STYLES};${TATTIE_WEB_WORLDS}"
  )
  target_compile_options(tattie PRIVATE
    -Oz
    -flto
    "--use-port=${TATTIE_EMDAWNWEBGPU_PORT}"
    "--use-port=sdl3"
  )
  target_link_options(tattie PRIVATE
    -Oz
    -flto
    "--use-port=${TATTIE_EMDAWNWEBGPU_PORT}"
    "--use-port=sdl3"
    "--shell-file=${TATTIE_WEB_SHELL}"
    "-sENVIRONMENT=web"
    "-sALLOW_MEMORY_GROWTH=1"
    "-sMALLOC=emmalloc"
    "-sASSERTIONS=0"
    "-sNO_EXIT_RUNTIME=1"
    "-sSUPPORT_LONGJMP=0"
    "-sMIN_CHROME_VERSION=113000"
    "-sMIN_SAFARI_VERSION=170000"
    "-sMIN_FIREFOX_VERSION=120000"
    "-sINCOMING_MODULE_JS_API=canvas,print,printErr,onAbort,noInitialRun,arguments"
    "SHELL:--closure 1"
    "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/scenes@/scenes"
    "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/assets@/assets"
    "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/styles@/styles"
    "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/worlds@/worlds"
  )
else()
  target_link_libraries(tattie PRIVATE dawn::webgpu_dawn ${TATTIE_SDL3_TARGET})
endif()

if(MSVC)
  target_compile_options(tattie PRIVATE /W4 /fp:precise)
  target_compile_definitions(tattie PRIVATE _CRT_SECURE_NO_WARNINGS)
  if(TATTIE_WARNINGS_AS_ERRORS)
    target_compile_options(tattie PRIVATE /WX)
  endif()
else()
  target_compile_options(tattie PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -ffp-contract=off
  )
  if(TATTIE_WARNINGS_AS_ERRORS)
    target_compile_options(tattie PRIVATE -Werror)
  endif()
endif()

if(TATTIE_SANITIZERS AND NOT EMSCRIPTEN AND NOT MSVC AND NOT MINGW)
  if(NOT (WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "GNU"))
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address,undefined")
    check_c_source_compiles("int main(void) { return 0; }" TATTIE_HAS_ASAN_UBSAN)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)

    if(TATTIE_HAS_ASAN_UBSAN)
      target_compile_options(tattie PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
      )
      target_link_options(tattie PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
      )
    endif()
  endif()
endif()
