include_guard(GLOBAL)

set(TATTIE_DAWN_TAG "v20261202.174758")
set(TATTIE_DAWN_COMMIT "2ec3ed59233cc649f6efafeda966d2215ed59e2c")
set(TATTIE_DAWN_RELEASE_URL "https://github.com/google/dawn/releases/download/${TATTIE_DAWN_TAG}")

set(TATTIE_DAWN_SHA256_macos-latest-Release "23940d65e6971c326a9c094125d255ea8a6633fc3aa202d8d2336e3d1dae6de0")
set(TATTIE_DAWN_SHA256_macos-15-intel-Release "dae2c57d109b170ade77d30ab256a4ae98cea238256626810669523b391adf38")
set(TATTIE_DAWN_SHA256_windows-latest-Release "d32ffa194d4ff55149434fd793c6060845c7450171011a7ebb6480f97ed6f56f")
set(TATTIE_DAWN_SHA256_ubuntu-latest-Release "09339c86ca908f374bd83772d77d641af5f603f47b8419fc308f24ca2dfd7597")

set(TATTIE_EMDAWNWEBGPU_ASSET "emdawnwebgpu_pkg-${TATTIE_DAWN_TAG}.zip")
set(TATTIE_EMDAWNWEBGPU_SHA256 "1541c7249b8e5a7957e88f7459e554272d832e809ae75195582d65204dfaa416")

set(TATTIE_DAWN_CACHE_DIR "${CMAKE_SOURCE_DIR}/third_party/dawn" CACHE PATH
    "Directory where pinned Dawn release archives are downloaded and extracted")

function(tattie_fetch_archive url sha256 archive_name extract_root out_dir)
  set(stamp "${out_dir}/.tattie-sha256")
  if(EXISTS "${stamp}")
    file(READ "${stamp}" existing)
    string(STRIP "${existing}" existing)
    if(existing STREQUAL sha256)
      return()
    endif()
  endif()

  set(download_dir "${TATTIE_DAWN_CACHE_DIR}/downloads")
  set(archive "${download_dir}/${archive_name}")
  file(MAKE_DIRECTORY "${download_dir}")

  set(need_download TRUE)
  if(EXISTS "${archive}")
    file(SHA256 "${archive}" archive_hash)
    if(archive_hash STREQUAL sha256)
      set(need_download FALSE)
    endif()
  endif()

  if(need_download)
    message(STATUS "Downloading ${url}")
    file(DOWNLOAD "${url}" "${archive}.part"
      EXPECTED_HASH SHA256=${sha256}
      TLS_VERIFY ON
      STATUS download_status
    )
    list(GET download_status 0 download_code)
    if(NOT download_code EQUAL 0)
      list(GET download_status 1 download_message)
      file(REMOVE "${archive}.part")
      message(FATAL_ERROR "Failed to download ${url}: ${download_message}")
    endif()
    file(RENAME "${archive}.part" "${archive}")
  endif()

  file(REMOVE_RECURSE "${out_dir}")
  set(staging "${download_dir}/extract-${sha256}")
  file(REMOVE_RECURSE "${staging}")
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${staging}")
  if(NOT IS_DIRECTORY "${staging}/${extract_root}")
    message(FATAL_ERROR "${archive_name} did not contain ${extract_root}/")
  endif()
  get_filename_component(out_parent "${out_dir}" DIRECTORY)
  file(MAKE_DIRECTORY "${out_parent}")
  file(RENAME "${staging}/${extract_root}" "${out_dir}")
  file(REMOVE_RECURSE "${staging}")
  file(REMOVE "${archive}")
  file(WRITE "${stamp}" "${sha256}\n")
endfunction()

function(tattie_dawn_platform out_var)
  if(CMAKE_OSX_ARCHITECTURES)
    set(arch "${CMAKE_OSX_ARCHITECTURES}")
  elseif(CMAKE_C_COMPILER_ARCHITECTURE_ID)
    set(arch "${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
  else()
    set(arch "${CMAKE_SYSTEM_PROCESSOR}")
  endif()
  string(TOLOWER "${arch}" arch)

  if(APPLE)
    if(arch MATCHES ";")
      message(FATAL_ERROR "Universal macOS builds are not supported by the prebuilt Dawn; set CMAKE_OSX_ARCHITECTURES to arm64 or x86_64")
    elseif(arch MATCHES "^(arm64|aarch64)$")
      set(platform "macos-latest-Release")
    elseif(arch MATCHES "^(x86_64|amd64)$")
      set(platform "macos-15-intel-Release")
    endif()
  elseif(WIN32)
    if(arch MATCHES "^(x64|amd64|x86_64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
      set(platform "windows-latest-Release")
    endif()
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(arch MATCHES "^(x86_64|amd64)$")
      set(platform "ubuntu-latest-Release")
    endif()
  endif()

  if(NOT platform)
    message(FATAL_ERROR "No prebuilt Dawn ${TATTIE_DAWN_TAG} for ${CMAKE_SYSTEM_NAME}/${arch}; set TATTIE_DAWN_ROOT to a local Dawn install")
  endif()
  set(${out_var} "${platform}" PARENT_SCOPE)
endfunction()

function(tattie_use_prebuilt_dawn)
  set(TATTIE_DAWN_ROOT "" CACHE PATH "Use this Dawn install (containing lib/cmake/Dawn) instead of downloading")
  if(TATTIE_DAWN_ROOT)
    set(dawn_root "${TATTIE_DAWN_ROOT}")
  else()
    tattie_dawn_platform(platform)
    set(name "Dawn-${TATTIE_DAWN_COMMIT}-${platform}")
    set(sha256 "${TATTIE_DAWN_SHA256_${platform}}")
    set(dawn_root "${TATTIE_DAWN_CACHE_DIR}/${name}")
    tattie_fetch_archive("${TATTIE_DAWN_RELEASE_URL}/${name}.tar.gz" "${sha256}" "${name}.tar.gz"
                         "${name}" "${dawn_root}")
  endif()

  find_package(Threads REQUIRED)
  find_package(Dawn CONFIG REQUIRED PATHS "${dawn_root}" NO_DEFAULT_PATH)
  set_target_properties(dawn::webgpu_dawn PROPERTIES
    MAP_IMPORTED_CONFIG_DEBUG Release
    MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
    MAP_IMPORTED_CONFIG_MINSIZEREL Release
  )
  message(STATUS "Dawn ${TATTIE_DAWN_TAG}: ${dawn_root}")
endfunction()

function(tattie_use_emdawnwebgpu out_port_file)
  set(name "emdawnwebgpu_pkg-${TATTIE_DAWN_TAG}")
  set(pkg_dir "${TATTIE_DAWN_CACHE_DIR}/${name}")
  tattie_fetch_archive("${TATTIE_DAWN_RELEASE_URL}/${TATTIE_EMDAWNWEBGPU_ASSET}"
                       "${TATTIE_EMDAWNWEBGPU_SHA256}" "${TATTIE_EMDAWNWEBGPU_ASSET}"
                       "emdawnwebgpu_pkg" "${pkg_dir}")
  set(${out_port_file} "${pkg_dir}/emdawnwebgpu.port.py" PARENT_SCOPE)
endfunction()
