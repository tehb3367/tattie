include_guard(GLOBAL)

set(TATTIE_CGLM_VERSION "0.9.7")
set(TATTIE_CGLM_URL "https://github.com/recp/cglm/archive/refs/tags/v${TATTIE_CGLM_VERSION}.tar.gz")
set(TATTIE_CGLM_SHA256 "cc0862eee2885d2a2b4870eb29b97c6e9b9ebc7c66e8854e1fa8f3d18d9d8475")

function(tattie_use_cglm out_target)
  if(NOT TARGET tattie::cglm)
    include(FetchContent)
    FetchContent_Declare(tattie_cglm
      URL "${TATTIE_CGLM_URL}"
      URL_HASH SHA256=${TATTIE_CGLM_SHA256}
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
      SOURCE_SUBDIR tattie-header-only
    )
    FetchContent_MakeAvailable(tattie_cglm)
    if(NOT EXISTS "${tattie_cglm_SOURCE_DIR}/include/cglm/cglm.h")
      message(FATAL_ERROR "cglm ${TATTIE_CGLM_VERSION} download did not contain include/cglm/cglm.h")
    endif()
    add_library(tattie::cglm INTERFACE IMPORTED GLOBAL)
    set_target_properties(tattie::cglm PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${tattie_cglm_SOURCE_DIR}/include"
      INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${tattie_cglm_SOURCE_DIR}/include"
    )
    message(STATUS "cglm ${TATTIE_CGLM_VERSION}: header-only (${tattie_cglm_SOURCE_DIR}/include)")
  endif()
  set(${out_target} tattie::cglm PARENT_SCOPE)
endfunction()
