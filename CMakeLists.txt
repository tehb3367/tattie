cmake_minimum_required(VERSION 3.24)

project(tattie
  VERSION 0.1.0
  DESCRIPTION "Code-first, agent-first 3D game engine in C11 on WebGPU"
  LANGUAGES C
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

add_executable(tattie
  src/main.c
  src/cli.c
)

target_include_directories(tattie PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(tattie PRIVATE
  TATTIE_VERSION="${PROJECT_VERSION}"
  TATTIE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

if(EMSCRIPTEN)
  target_compile_definitions(tattie PRIVATE TATTIE_PLATFORM_WEB=1)
  set_target_properties(tattie PROPERTIES SUFFIX ".html")
endif()

if(MSVC)
  target_compile_options(tattie PRIVATE /W4)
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
