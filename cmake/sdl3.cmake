include_guard(GLOBAL)

set(TATTIE_SDL3_VERSION "3.4.22")
set(TATTIE_SDL3_URL "https://github.com/libsdl-org/SDL/releases/download/release-${TATTIE_SDL3_VERSION}/SDL3-${TATTIE_SDL3_VERSION}.tar.gz")
set(TATTIE_SDL3_SHA256 "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427")

option(TATTIE_SDL3_FETCH "Always build the pinned SDL3 release from source instead of using an installed SDL3" OFF)

function(tattie_use_sdl3 out_target)
  if(NOT TATTIE_SDL3_FETCH)
    find_package(SDL3 CONFIG QUIET)
  endif()

  if(SDL3_FOUND AND TARGET SDL3::SDL3)
    message(STATUS "SDL3 ${SDL3_VERSION}: installed package (${SDL3_DIR})")
    set(${out_target} SDL3::SDL3 PARENT_SCOPE)
    return()
  endif()

  include(FetchContent)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    URL "${TATTIE_SDL3_URL}"
    URL_HASH SHA256=${TATTIE_SDL3_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    EXCLUDE_FROM_ALL
  )
  FetchContent_MakeAvailable(SDL3)

  if(TARGET SDL3::SDL3-static)
    set(target SDL3::SDL3-static)
  elseif(TARGET SDL3::SDL3)
    set(target SDL3::SDL3)
  else()
    message(FATAL_ERROR "SDL3 ${TATTIE_SDL3_VERSION} did not define an SDL3 target")
  endif()
  message(STATUS "SDL3 ${TATTIE_SDL3_VERSION}: built from source (static)")
  set(${out_target} ${target} PARENT_SCOPE)
endfunction()
