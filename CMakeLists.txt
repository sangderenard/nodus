cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# vcpkg bootstrap
#
# This repo relies on vcpkg (manifest mode) for core dependencies (e.g. SDL3).
# If you configure with plain `cmake -S . -B build` and delete the build
# directory, any previously-cached toolchain path is lost. Auto-detect vcpkg
# via environment variables so a clean build directory still configures.
# ---------------------------------------------------------------------------
set(_NODUS_NEEDS_TOOLCHAIN FALSE)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(_NODUS_NEEDS_TOOLCHAIN TRUE)
elseif(CMAKE_TOOLCHAIN_FILE STREQUAL "")
  set(_NODUS_NEEDS_TOOLCHAIN TRUE)
elseif(NOT EXISTS "${CMAKE_TOOLCHAIN_FILE}")
  set(_NODUS_NEEDS_TOOLCHAIN TRUE)
endif()

if(_NODUS_NEEDS_TOOLCHAIN)
  if(DEFINED ENV{VCPKG_ROOT} AND EXISTS "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain file" FORCE)
  elseif(DEFINED ENV{VCPKG_INSTALLATION_ROOT} AND EXISTS "$ENV{VCPKG_INSTALLATION_ROOT}/scripts/buildsystems/vcpkg.cmake")
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_INSTALLATION_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain file" FORCE)
  else()
    # Try PATH: if vcpkg is on PATH we can infer its root from the executable location.
    find_program(_NODUS_VCPKG_EXE NAMES vcpkg vcpkg.exe)
    if(_NODUS_VCPKG_EXE)
      get_filename_component(_NODUS_VCPKG_ROOT "${_NODUS_VCPKG_EXE}" DIRECTORY)
      if(EXISTS "${_NODUS_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
        set(CMAKE_TOOLCHAIN_FILE "${_NODUS_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain file" FORCE)
      endif()
    endif()

    # Common locations (best-effort; only applied if found).
    if(_NODUS_NEEDS_TOOLCHAIN AND (NOT DEFINED CMAKE_TOOLCHAIN_FILE OR CMAKE_TOOLCHAIN_FILE STREQUAL "" OR NOT EXISTS "${CMAKE_TOOLCHAIN_FILE}"))
      foreach(_NODUS_VCPKG_GUESS IN ITEMS
        "${CMAKE_SOURCE_DIR}/vcpkg"
        "${CMAKE_SOURCE_DIR}/../vcpkg"
        "C:/vcpkg"
        "C:/src/vcpkg"
      )
        if(EXISTS "${_NODUS_VCPKG_GUESS}/scripts/buildsystems/vcpkg.cmake")
          set(CMAKE_TOOLCHAIN_FILE "${_NODUS_VCPKG_GUESS}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "vcpkg toolchain file" FORCE)
          break()
        endif()
      endforeach()
    endif()
  endif()
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/vcpkg.json" AND (NOT DEFINED CMAKE_TOOLCHAIN_FILE OR CMAKE_TOOLCHAIN_FILE STREQUAL "" OR NOT EXISTS "${CMAKE_TOOLCHAIN_FILE}"))
  message(FATAL_ERROR
    "vcpkg manifest detected (vcpkg.json) but vcpkg toolchain was not found.\n"
    "Set VCPKG_ROOT (or VCPKG_INSTALLATION_ROOT) to your vcpkg install, or add vcpkg to PATH, then re-run:\n"
    "  cmake -S . -B build\n"
    "Or configure with an explicit toolchain:\n"
    "  cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake\n"
  )
endif()

if(NOT DEFINED ENV{VCPKG_FEATURE_FLAGS})
  # Helps older vcpkg builds default to manifest behavior.
  set(ENV{VCPKG_FEATURE_FLAGS} "manifests")
endif()

project(canvas_tables LANGUAGES C CXX)

# Default to modern C++ for all targets unless a specific target overrides it.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static libraries here (canvas_tables_static) are linked into shared ones (nodus_headless): on ELF platforms that needs
# position-independent code. MSVC has no such requirement, so Windows builds are unchanged.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Platform libraries (owner, 2026-11-19: Windows work is regionalized; Nodus ships for Linux too). NODUS_NET_LIBS: sockets;
# NODUS_LINK_LIBS: the Nodus link (nodus_link.h crypto, nodus_link_wss.h TLS WebSocket, nodus_link_udp.h AES-GCM).
# The pinned OpenSSL (scripts/build_openssl.cmake: release tarball, SHA-256 checked, static) when it has been built.
set(NODUS_OPENSSL_ROOT "${CMAKE_SOURCE_DIR}/dev_bundle/deps/openssl-4.0.3" CACHE PATH "Pinned OpenSSL install")
set(_nodus_openssl_pinned OFF)
if(EXISTS "${NODUS_OPENSSL_ROOT}/.nodus-pin")
  # A build directory configured before the pin existed has other paths cached: drop those.
  foreach(_var OPENSSL_INCLUDE_DIR OPENSSL_CRYPTO_LIBRARY OPENSSL_SSL_LIBRARY LIB_EAY SSL_EAY)
    if(DEFINED CACHE{${_var}} AND NOT "$CACHE{${_var}}" MATCHES "^${NODUS_OPENSSL_ROOT}/")
      unset(${_var} CACHE)
    endif()
  endforeach()
  set(OPENSSL_ROOT_DIR "${NODUS_OPENSSL_ROOT}")
  set(OPENSSL_USE_STATIC_LIBS ON)
  find_package(OpenSSL 4.0.3 EXACT REQUIRED)
  set(_nodus_openssl_pinned ON)
endif()
if(WIN32)
  set(NODUS_NET_LIBS ws2_32)
  set(NODUS_LINK_LIBS ws2_32 bcrypt winhttp crypt32)
else()
  find_package(Threads REQUIRED)
  if(NOT _nodus_openssl_pinned)
    message(STATUS "Pinned OpenSSL not built (cmake -P scripts/build_openssl.cmake); using the system's")
    find_package(OpenSSL REQUIRED)
  endif()
  set(NODUS_NET_LIBS Threads::Threads)
  set(NODUS_LINK_LIBS OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
endif()
# Mesh crypto (src/headless/nodus_mesh_crypto.cpp) needs ML-KEM and ML-DSA: OpenSSL 3.5 or later, the pin. Without it
# the mesh rows are built but refuse (nodus_mesh_available() is 0).
set(NODUS_MESH_CRYPTO OFF)
set(NODUS_MESH_CRYPTO_LIBS "")
if(OPENSSL_FOUND AND OPENSSL_VERSION VERSION_GREATER_EQUAL 3.5)
  set(NODUS_MESH_CRYPTO ON)
  if(WIN32)
    set(NODUS_MESH_CRYPTO_LIBS OpenSSL::Crypto ws2_32 crypt32 advapi32 user32)   # a static libcrypto's system imports
  else()
    set(NODUS_MESH_CRYPTO_LIBS OpenSSL::Crypto)
  endif()
endif()
message(STATUS "OpenSSL ${OPENSSL_VERSION}: ${OPENSSL_CRYPTO_LIBRARY}; mesh crypto ${NODUS_MESH_CRYPTO}")

## Dependencies are built in isolation under dev_bundle/deps/*
## The main project only consumes already-installed packages.

# ---------------------------------------------------------------------------
# Project options
# ---------------------------------------------------------------------------
option(NODUS_ENABLE_TORCH "Enable Torch/LibTorch build and Torch-dependent targets" ON)
option(NODUS_DEPS_ONLY "Fetch/populate dependencies/dev_bundle and skip nodus targets" OFF)
option(NODUS_NO_DEPS "Do not fetch external dependencies; require preinstalled packages" OFF)
option(NODUS_DEBUG_PLUGIN_DEPLOY "Enable verbose plugin deployment logging" OFF)
option(NODUS_DEBUG_MOUSE_LISTENER "Enable verbose mouse listener logging" OFF)
option(NODUS_DEBUG_SERIALIZE "Enable verbose serialize/deserialize logging" OFF)

if(NODUS_NO_DEPS)
  message(STATUS "NODUS_NO_DEPS=ON: main project will not fetch/build any dependencies.")
endif()

if(NODUS_DEPS_ONLY AND NODUS_NO_DEPS)
  message(FATAL_ERROR "NODUS_DEPS_ONLY and NODUS_NO_DEPS are mutually exclusive.")
endif()

# ---------------------------------------------------------------------------
# Dependency pins (reasonable defaults; override via -D...)
# ---------------------------------------------------------------------------
set(NODUS_SDL3_GIT_TAG "release-3.2.4" CACHE STRING "SDL3 git tag")
set(NODUS_SDLTTF_GIT_TAG "release-3.2.2" CACHE STRING "SDL_ttf git tag")
set(NODUS_FREETYPE_GIT_TAG "VER-2-13-2" CACHE STRING "FreeType git tag")

# Python/torch probe removed - prefer explicit repo venv or user-specified python.
set(NODUS_PYTHON_EXECUTABLE "C:/Users/alber/AppData/Local/Programs/Python/Python311/python.exe" CACHE FILEPATH "Explicit python executable to use for repo tasks (optional)")
set(NODUS_TORCH_ROOT "C:/Users/alber/AppData/Local/Programs/Python/Python311/Lib/site-packages/torch" CACHE PATH "Root of a Torch install (e.g. Python site-packages/torch or a libtorch unpack)")
set(NODUS_TORCH_PYTHON_INCLUDE_DIRS
  ""
  CACHE STRING
  "Torch include dirs from python site-packages (semicolon-separated); leave empty to auto-derive from NODUS_TORCH_ROOT if possible"
)
set(NODUS_TORCH_VERSION "v2.9.1" CACHE STRING "Torch version to fetch (tag or branch, e.g. v2.4.1 or main)")
# The CUDA toolkit only matters for a CUDA-enabled Torch build; its default is the Windows install, and other platforms
# name it themselves (it stays empty there, so nothing is checked).
if(WIN32)
  set(NODUS_CUDA_TOOLKIT_ROOT "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.4" CACHE PATH "CUDA toolkit root (set when using CUDA-enabled Torch)")
else()
  set(NODUS_CUDA_TOOLKIT_ROOT "" CACHE PATH "CUDA toolkit root (set when using CUDA-enabled Torch)")
endif()
set(NODUS_CUDA_BIN_DIR "" CACHE PATH "CUDA bin dir override (optional; defaults to <root>/bin)")
set(NODUS_CUDA_LIB_DIR "" CACHE PATH "CUDA lib dir override (optional; defaults to <root>/lib/x64 on Windows)")
set(NODUS_CUDA_INCLUDE_DIR "" CACHE PATH "CUDA include dir override (optional; defaults to <root>/include)")

# ---------------------------------------------------------------------------
# Developer bundle paths
# ---------------------------------------------------------------------------
set(DEV_BUNDLE_DIR "${CMAKE_SOURCE_DIR}/dev_bundle")
set(DEV_BUNDLE_BIN "${DEV_BUNDLE_DIR}/bin")
set(DEV_BUNDLE_INCLUDE "${DEV_BUNDLE_DIR}/include")
set(DEV_BUNDLE_LIB "${DEV_BUNDLE_DIR}/lib")

# ---------------------------------------------------------------------------
# Dependency consumption
# ---------------------------------------------------------------------------

# NVTX / nvToolsExt (prebuilt in dev_bundle/nvtoolsext)
if(WIN32)
  set(_NVTX_PERSISTENT_ROOT "${CMAKE_SOURCE_DIR}/dev_bundle/nvtoolsext")
  set(_NVTX_PERSISTENT_INCLUDE "${_NVTX_PERSISTENT_ROOT}/include")
  set(_NVTX_PERSISTENT_LIB_X64 "${_NVTX_PERSISTENT_ROOT}/lib/x64")

  set(NVTOOLSEXT_INCLUDE_DIR "${_NVTX_PERSISTENT_INCLUDE}" CACHE PATH "NVTX include dir" FORCE)
  set(NVTOOLSEXT_LIBRARY     "${_NVTX_PERSISTENT_LIB_X64}/nvToolsExt64_1.lib" CACHE FILEPATH "NVTX import library" FORCE)
  set(NVTOOLSEXT_PATH        "${_NVTX_PERSISTENT_ROOT}" CACHE PATH "NVTX prefix (has include/)" FORCE)
  set(ENV{NVTOOLSEXT_PATH} "${_NVTX_PERSISTENT_ROOT}")

  if(NOT TARGET CUDA::nvToolsExt)
    add_library(CUDA::nvToolsExt UNKNOWN IMPORTED)
    set_target_properties(CUDA::nvToolsExt PROPERTIES
      IMPORTED_LOCATION "${NVTOOLSEXT_LIBRARY}"
      IMPORTED_LOCATION_RELEASE "${NVTOOLSEXT_LIBRARY}"
      IMPORTED_LOCATION_DEBUG "${NVTOOLSEXT_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${NVTOOLSEXT_INCLUDE_DIR}"
    )
  endif()
endif()

# SDL3 (vcpkg)
find_package(SDL3 CONFIG REQUIRED)

## SDL3_ttf removed (custom font renderer in progress)

# OpenMP
if(MSVC)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/openmp>)
endif()
find_package(OpenMP QUIET)

# Torch
if(NODUS_ENABLE_TORCH)
  # If the cache was left empty, reset CUDA root to the default path (quoted) so CMake sees it.
  if(NODUS_CUDA_TOOLKIT_ROOT STREQUAL "")
    set(NODUS_CUDA_TOOLKIT_ROOT "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.4" CACHE PATH "CUDA toolkit root (set when using CUDA-enabled Torch)" FORCE)
  endif()

  # Surface CUDA toolkit root for CUDA-enabled Torch wheels (fixed default path unless user overrides).
  if(EXISTS "${NODUS_CUDA_TOOLKIT_ROOT}")
    # Modern CMake prefers CUDAToolkit_ROOT; older configs look at CUDA_TOOLKIT_ROOT_DIR / CUDA_PATH / CUDA_NVCC_EXECUTABLE.
    set(CUDAToolkit_ROOT "${NODUS_CUDA_TOOLKIT_ROOT}" CACHE PATH "" FORCE)
    set(CUDA_TOOLKIT_ROOT_DIR "${NODUS_CUDA_TOOLKIT_ROOT}" CACHE PATH "" FORCE)
    set(ENV{CUDA_PATH} "${NODUS_CUDA_TOOLKIT_ROOT}")
    if(EXISTS "${NODUS_CUDA_TOOLKIT_ROOT}/bin/nvcc.exe")
      set(CMAKE_CUDA_COMPILER "${NODUS_CUDA_TOOLKIT_ROOT}/bin/nvcc.exe" CACHE FILEPATH "" FORCE)
      set(CUDA_NVCC_EXECUTABLE "${NODUS_CUDA_TOOLKIT_ROOT}/bin/nvcc.exe" CACHE FILEPATH "" FORCE)
    endif()
    message(STATUS "CUDA toolkit root: ${NODUS_CUDA_TOOLKIT_ROOT}")
  else()
    message(STATUS "CUDA toolkit not found at ${NODUS_CUDA_TOOLKIT_ROOT}; if your Torch wheel is CUDA-enabled, install CUDA there or override NODUS_CUDA_TOOLKIT_ROOT.")
  endif()

  # Prefer a user-specified Torch root (Python wheel or libtorch); fall back to dev_bundle.
  set(_NODUS_TORCH_SEARCH_DIRS "")
  if(NOT NODUS_TORCH_ROOT STREQUAL "")
    list(APPEND _NODUS_TORCH_SEARCH_DIRS
      "${NODUS_TORCH_ROOT}/share/cmake/Torch"
      "${NODUS_TORCH_ROOT}/cmake"
    )
  endif()

  set(_NODUS_TORCH_CONFIG "")
  foreach(_NODUS_TORCH_PACKAGE_DIR IN LISTS _NODUS_TORCH_SEARCH_DIRS)
    if(EXISTS "${_NODUS_TORCH_PACKAGE_DIR}/TorchConfig.cmake")
      set(_NODUS_TORCH_CONFIG "${_NODUS_TORCH_PACKAGE_DIR}/TorchConfig.cmake")
      break()
    endif()
  endforeach()

  set(_NODUS_TORCH_FOUND FALSE)
  if(_NODUS_TORCH_CONFIG)
    get_filename_component(_NODUS_TORCH_PACKAGE_DIR "${_NODUS_TORCH_CONFIG}" DIRECTORY)
    find_package(Torch REQUIRED PATHS "${_NODUS_TORCH_PACKAGE_DIR}" NO_DEFAULT_PATH)
    set(_NODUS_TORCH_FOUND TRUE)
  else()
    find_package(Torch QUIET)
    if(Torch_FOUND)
      set(_NODUS_TORCH_FOUND TRUE)
    endif()
  endif()

  if(NOT _NODUS_TORCH_FOUND)
    message(FATAL_ERROR
      "Torch requested (NODUS_ENABLE_TORCH=ON) but TorchConfig.cmake was not found.\n"
      "Hint: set -DNODUS_TORCH_ROOT=<python site-packages>/torch or point at a libtorch unpack.\n"
      "Searched: ${_NODUS_TORCH_SEARCH_DIRS} and CMake defaults (Torch_DIR/CMAKE_PREFIX_PATH)."
    )
  endif()

  if(Torch_FOUND AND NOT TARGET Torch::Torch)
    if(TARGET torch)
      add_library(Torch::Torch ALIAS torch)
    elseif(DEFINED TORCH_LIBRARIES)
      add_library(Torch::Torch INTERFACE IMPORTED)
      set_target_properties(Torch::Torch PROPERTIES INTERFACE_LINK_LIBRARIES "${TORCH_LIBRARIES}")
      if(DEFINED TORCH_INCLUDE_DIRS)
        set_target_properties(Torch::Torch PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${TORCH_INCLUDE_DIRS}")
      endif()
    endif()
  endif()
endif()

# Optional torch headers from python site-packages (no linking).
if(NODUS_TORCH_PYTHON_INCLUDE_DIRS STREQUAL "" AND NOT NODUS_TORCH_ROOT STREQUAL "")
  set(_NODUS_TORCH_PYTHON_INCLUDE_DIRS_GUESS
    "${NODUS_TORCH_ROOT}/include;${NODUS_TORCH_ROOT}/include/torch/csrc/api/include;${NODUS_TORCH_ROOT}/include/TH;${NODUS_TORCH_ROOT}/include/THC"
  )
  set(NODUS_TORCH_PYTHON_INCLUDE_DIRS "${_NODUS_TORCH_PYTHON_INCLUDE_DIRS_GUESS}" CACHE STRING
    "Torch include dirs from python site-packages (semicolon-separated); auto-derived from NODUS_TORCH_ROOT when unset"
    FORCE)
endif()

set(_NODUS_TORCH_INCLUDE_DIRS "")
foreach(_NODUS_TORCH_INC_DIR IN LISTS NODUS_TORCH_PYTHON_INCLUDE_DIRS)
  if(EXISTS "${_NODUS_TORCH_INC_DIR}")
    list(APPEND _NODUS_TORCH_INCLUDE_DIRS "${_NODUS_TORCH_INC_DIR}")
  endif()
endforeach()
if(_NODUS_TORCH_INCLUDE_DIRS)
  add_library(nodus_torch_includes INTERFACE)
  target_include_directories(nodus_torch_includes INTERFACE ${_NODUS_TORCH_INCLUDE_DIRS})
endif()

# Optional CUDA toolkit verification (for CUDA-enabled Torch). Only runs when a CUDA path is supplied.
set(_NODUS_CUDA_WANTS_CHECK FALSE)
if(NODUS_ENABLE_TORCH AND NOT NODUS_CUDA_TOOLKIT_ROOT STREQUAL "")   # only CUDA-enabled Torch needs it
  set(_NODUS_CUDA_WANTS_CHECK TRUE)
endif()
if(NOT NODUS_CUDA_BIN_DIR STREQUAL "")
  set(_NODUS_CUDA_WANTS_CHECK TRUE)
endif()
if(NOT NODUS_CUDA_LIB_DIR STREQUAL "")
  set(_NODUS_CUDA_WANTS_CHECK TRUE)
endif()
if(NOT NODUS_CUDA_INCLUDE_DIR STREQUAL "")
  set(_NODUS_CUDA_WANTS_CHECK TRUE)
endif()

if(_NODUS_CUDA_WANTS_CHECK)
  set(_NODUS_CUDA_ROOT "${NODUS_CUDA_TOOLKIT_ROOT}")
  if(_NODUS_CUDA_ROOT STREQUAL "" AND NOT NODUS_CUDA_BIN_DIR STREQUAL "")
    get_filename_component(_NODUS_CUDA_ROOT "${NODUS_CUDA_BIN_DIR}/.." ABSOLUTE)
  endif()
  if(_NODUS_CUDA_ROOT STREQUAL "" AND NOT NODUS_CUDA_LIB_DIR STREQUAL "")
    get_filename_component(_NODUS_CUDA_ROOT "${NODUS_CUDA_LIB_DIR}/.." ABSOLUTE)
  endif()
  if(_NODUS_CUDA_ROOT STREQUAL "" AND NOT NODUS_CUDA_INCLUDE_DIR STREQUAL "")
    get_filename_component(_NODUS_CUDA_ROOT "${NODUS_CUDA_INCLUDE_DIR}/.." ABSOLUTE)
  endif()

  if(_NODUS_CUDA_ROOT STREQUAL "")
    message(FATAL_ERROR "CUDA check requested but no CUDA root could be inferred. Set -DNODUS_CUDA_TOOLKIT_ROOT=<path>.")
  endif()

  set(_NODUS_CUDA_BIN "${NODUS_CUDA_BIN_DIR}")
  if(_NODUS_CUDA_BIN STREQUAL "")
    set(_NODUS_CUDA_BIN "${_NODUS_CUDA_ROOT}/bin")
  endif()

  set(_NODUS_CUDA_LIB "${NODUS_CUDA_LIB_DIR}")
  if(_NODUS_CUDA_LIB STREQUAL "")
    if(WIN32)
      set(_NODUS_CUDA_LIB "${_NODUS_CUDA_ROOT}/lib/x64")
    else()
      set(_NODUS_CUDA_LIB "${_NODUS_CUDA_ROOT}/lib64")
    endif()
  endif()

  set(_NODUS_CUDA_INCLUDE "${NODUS_CUDA_INCLUDE_DIR}")
  if(_NODUS_CUDA_INCLUDE STREQUAL "")
    set(_NODUS_CUDA_INCLUDE "${_NODUS_CUDA_ROOT}/include")
  endif()

  if(NOT EXISTS "${_NODUS_CUDA_INCLUDE}/cuda.h")
    message(FATAL_ERROR "cuda.h not found at ${_NODUS_CUDA_INCLUDE}/cuda.h. Check NODUS_CUDA_TOOLKIT_ROOT or NODUS_CUDA_INCLUDE_DIR.")
  endif()

  find_library(_NODUS_CUDA_CUDART_LIBRARY
    NAMES cudart cudart_static cudart64_12 cudart64_11 cudart64_10
    PATHS "${_NODUS_CUDA_LIB}"
    NO_DEFAULT_PATH
  )
  if(NOT _NODUS_CUDA_CUDART_LIBRARY)
    message(FATAL_ERROR "cudart library not found in ${_NODUS_CUDA_LIB}. Set NODUS_CUDA_LIB_DIR or NODUS_CUDA_TOOLKIT_ROOT.")
  endif()

  if(NOT EXISTS "${_NODUS_CUDA_BIN}")
    message(FATAL_ERROR "CUDA bin dir not found: ${_NODUS_CUDA_BIN}.")
  endif()

  message(STATUS "CUDA toolkit check: root=${_NODUS_CUDA_ROOT} bin=${_NODUS_CUDA_BIN} lib=${_NODUS_CUDA_LIB} include=${_NODUS_CUDA_INCLUDE} cudart=${_NODUS_CUDA_CUDART_LIBRARY}")
endif()

add_custom_target(prepare_dev_bundle
  COMMENT "Prepare developer bundle (copies built DLLs and headers into ${DEV_BUNDLE_DIR})"
)

add_custom_command(TARGET prepare_dev_bundle PRE_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${DEV_BUNDLE_BIN}"
)
# ---------------------------------------------------------------------------
# Windows DLL exports convenience
# ---------------------------------------------------------------------------
if(WIN32)
  set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
if(NODUS_DEPS_ONLY)
  message(STATUS "NODUS_DEPS_ONLY=ON: skipping nodus targets; use prepare_dev_bundle to stage fetched sources/binaries.")
  return()
endif()

# nodus_tensor_core: the single, process-wide-shared home for the tensor
# subsystem's stateful singletons (backend registry, the InMemoryBackend
# instance, the default tensor pool, GP_MemBackend handle maps). Deliberately
# a standalone SHARED library, built and linked before canvas_tables/
# canvas_tables_static, so that the DLL, any canvas_tables_static-linked
# host, and any plugin DLL that also links it all resolve to the SAME loaded
# nodus_tensor_core.dll -- one instance of each singleton process-wide,
# regardless of how many places link it. This is what makes a tensor handle
# created in one module valid when read back in another (see
# research/12_substrate_blocker.md). Torch-free by design (kept that way
# deliberately -- do not add a Torch dependency here without re-checking
# that constraint) so it carries no extra build/runtime weight.
add_library(nodus_tensor_core SHARED
  src/common/tensors/abstraction/tensor_registry.cpp
  src/common/tensors/abstraction/in_memory_backend.cpp
  src/common/tensors/abstraction/tensor_abi.cpp
  src/common/tensors/abstraction/abstract_tensor.cpp
  src/common/tensors/abstraction/abstract_tensor_pool.cpp
  src/common/tensors/abstraction/tensor_math.cpp
  src/common/tensors/abstraction/tensor_calculator_bridge.cpp
  src/common/thread_pool.cpp
  src/mem_backend_host.cpp
  src/mem_backend_opengl.cpp
  src/spirv_translation.cpp
  src/kernels/kernel_spirv.cpp
  src/kernels/kernel_ir_text.cpp
  # Device execution for assembled modules -- lives beside the assembler so a
  # host that can produce a kernel can also run it.
  src/kernels/kernel_vulkan.cpp
  # Borrowed-current-context GL packaging used inside native GPU tool rows.
  src/kernels/kernel_opengl.cpp
  # CPU execution of the same KernelIR -- the reference the device result is
  # checked against, and the only numeric check available without a device.
  src/kernels/kernel_eigen.cpp
  # vocabulary_actualizer: canonical catalog -> per-op, backend-grouped tool
  # sources (the vocabulary side of the module-library reduction pipeline).
  # Lives here, not in canvas_tables, because generated tool DLLs and their
  # hosts link nodus_tensor_core for shared arena identity, and the
  # actualizer entry point rides the same export-all surface.
  src/vocabulary_actualizer.cpp
  # artifact_importer: ingests turing-compiled artifacts (dll + api.yaml
  # calling contract) and generates the ITool wrapper + NODUSPKG manifest --
  # the programmatic-import seam. Same placement rationale as above.
  src/artifact_importer.cpp
  # generic_object: one C++ shell type any foreign class becomes, filled from
  # a transportable schema -- no per-class codegen, no SSA class table.
  src/generic_object.cpp
  src/text_adventure.cpp
  # table_object: a stateful table's object (one per table, shared by its rows), the storage generic_object's fields
  # take. One copy, here, for the canvas and the generic object alike.
  src/table_object.cpp
  # The tool registry: one per process, like the tensor singletons above. A host that links canvas_tables_static and
  # a nodus_headless.dll it loads (a canvas row's nested canvas) must find the same plugin rows; with a copy in each
  # image, rows registered on one side were unknown to the other.
  src/tool_registry.cpp
)
target_include_directories(nodus_tensor_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
# Vulkan compute execution: lets nodus RUN the SPIR-V it assembles, so a
# kernel's correctness becomes a measured result rather than spirv-val's
# structural verdict alone. Optional -- without the SDK the runner reports
# unavailability and dependent tests skip.
find_package(Vulkan QUIET)
if(Vulkan_FOUND)
  target_link_libraries(nodus_tensor_core PUBLIC Vulkan::Vulkan)
  target_compile_definitions(nodus_tensor_core PUBLIC NODUS_HAVE_VULKAN=1)
  message(STATUS "nodus: Vulkan found -- KernelIR modules are dispatchable")
else()
  message(STATUS "nodus: Vulkan not found -- SPIR-V kernels assemble but do not run")
endif()
# The Eigen lane's kernels (TensorMathEngine::Eigen). A library of its own, because the core exports every symbol of
# its own sources, and this one has some four thousand of Eigen's.
find_package(Eigen3 REQUIRED)
add_library(nodus_tensor_eigen STATIC src/common/tensors/abstraction/tensor_math_eigen.cpp)
target_include_directories(nodus_tensor_eigen PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(nodus_tensor_eigen PRIVATE Eigen3::Eigen)
target_compile_features(nodus_tensor_eigen PRIVATE cxx_std_20)
set_target_properties(nodus_tensor_eigen PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Which processor these kernels are built for. "native" is the one doing the build. On a processor with less than that
# the core uses its built-in math instead; for a package made to run elsewhere, name what every one of them has.
set(NODUS_TENSOR_CPU "native" CACHE STRING "Processor of the tensor kernels: native, AVX512, AVX2 or baseline")
set_property(CACHE NODUS_TENSOR_CPU PROPERTY STRINGS native AVX512 AVX2 baseline)
set(_nodus_tensor_cpu "${NODUS_TENSOR_CPU}")
if(_nodus_tensor_cpu STREQUAL "native" AND CMAKE_CROSSCOMPILING)
  set(_nodus_tensor_cpu "baseline")
endif()
if(NOT _nodus_tensor_cpu MATCHES "^(native|AVX512|AVX2|baseline)$")
  message(FATAL_ERROR "NODUS_TENSOR_CPU is native, AVX512, AVX2 or baseline, not '${NODUS_TENSOR_CPU}'")
endif()
if(MSVC)
  # MSVC has no "this machine" setting, so ask the processor. Asked again when the build tree meets another one.
  if(_nodus_tensor_cpu STREQUAL "native")
    cmake_host_system_information(RESULT _nodus_cpu_name QUERY PROCESSOR_DESCRIPTION)
    if(NOT "${NODUS_TENSOR_CPU_ASKED}" STREQUAL "${_nodus_cpu_name}")
      unset(NODUS_TENSOR_CPU_RAN CACHE)
      unset(NODUS_TENSOR_CPU_BUILT CACHE)
      try_run(NODUS_TENSOR_CPU_RAN NODUS_TENSOR_CPU_BUILT "${CMAKE_BINARY_DIR}/cpu_vector_level"
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cpu_vector_level.cpp"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${CMAKE_CURRENT_SOURCE_DIR}/include"
        RUN_OUTPUT_VARIABLE _nodus_cpu_level)
      if(NOT NODUS_TENSOR_CPU_BUILT OR NOT "${NODUS_TENSOR_CPU_RAN}" STREQUAL "0")
        message(FATAL_ERROR "Could not ask this processor for its vector width; set NODUS_TENSOR_CPU to AVX512, AVX2 or baseline")
      endif()
      set(NODUS_TENSOR_CPU_LEVEL "${_nodus_cpu_level}" CACHE INTERNAL "Vector bits of the building processor")
      set(NODUS_TENSOR_CPU_ASKED "${_nodus_cpu_name}" CACHE INTERNAL "The processor that was asked")
    endif()
    if(NODUS_TENSOR_CPU_LEVEL EQUAL 512)
      set(_nodus_tensor_cpu "AVX512")
    elseif(NODUS_TENSOR_CPU_LEVEL EQUAL 256)
      set(_nodus_tensor_cpu "AVX2")
    else()
      set(_nodus_tensor_cpu "baseline")
    endif()
  endif()
  if(NOT _nodus_tensor_cpu STREQUAL "baseline")
    target_compile_options(nodus_tensor_eigen PRIVATE /arch:${_nodus_tensor_cpu})
  endif()
else()
  if(_nodus_tensor_cpu STREQUAL "native")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
      target_compile_options(nodus_tensor_eigen PRIVATE -mcpu=native)
    else()
      target_compile_options(nodus_tensor_eigen PRIVATE -march=native)
    endif()
  elseif(_nodus_tensor_cpu STREQUAL "AVX512")
    target_compile_options(nodus_tensor_eigen PRIVATE -mavx2 -mfma -mavx512f -mavx512dq -mavx512bw -mavx512vl)
  elseif(_nodus_tensor_cpu STREQUAL "AVX2")
    target_compile_options(nodus_tensor_eigen PRIVATE -mavx2 -mfma)
  endif()
  # a - q * b is two operations unless a kernel asks for one.
  target_compile_options(nodus_tensor_eigen PRIVATE -ffp-contract=off)
endif()
message(STATUS "nodus: tensor kernels built for ${_nodus_tensor_cpu} (NODUS_TENSOR_CPU=${NODUS_TENSOR_CPU})")
target_link_libraries(nodus_tensor_core PRIVATE nodus_tensor_eigen)
set_target_properties(nodus_tensor_core PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_compile_features(nodus_tensor_core PUBLIC cxx_std_20)

add_library(canvas_tables SHARED
  # sources are now gathered from src/ via cmake/auto_sources.cmake
  # placeholder to keep CMake syntax valid; real sources appended by include(cmake/auto_sources.cmake)
)
target_link_libraries(canvas_tables PUBLIC nodus_tensor_core)
if(CMAKE_DL_LIBS)
  target_link_libraries(canvas_tables PRIVATE ${CMAKE_DL_LIBS})
endif()

add_library(canvas_tables_static STATIC)
target_link_libraries(canvas_tables_static PUBLIC nodus_tensor_core)
if(CMAKE_DL_LIBS)
  target_link_libraries(canvas_tables_static PUBLIC ${CMAKE_DL_LIBS})
endif()

add_executable(edge_reader_registry_test
  tests/edge_reader_registry_test.cpp
)
target_include_directories(edge_reader_registry_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
add_test(NAME edge_reader_registry_test COMMAND edge_reader_registry_test)

# Canonical operation table (include/canonical_ops.h, generated from ops/canonical_ops.json).
# Links nothing on purpose: the generated header is dependency-free and kernel_isa.h is
# structs only, so this runs even while the canvas_tables amalgam is mid-refactor.
add_executable(canonical_ops_test
  tests/canonical_ops_test.cpp
)
target_include_directories(canonical_ops_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(canonical_ops_test PRIVATE cxx_std_20)
add_test(NAME canonical_ops_test COMMAND canonical_ops_test)

add_executable(bitops_lowering_test
  tests/test_bitops_lowering.cpp
)
target_include_directories(bitops_lowering_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_features(bitops_lowering_test PRIVATE cxx_std_20)
add_test(NAME bitops_lowering_test COMMAND bitops_lowering_test)

# Direct KernelIR -> SPIR-V assembly (src/kernels/kernel_spirv.cpp). Compiles
# the assembler into the test directly so, like bitops_lowering_test, it runs
# even while the canvas_tables amalgam is mid-refactor.
add_executable(spirv_assembler_test
  tests/test_spirv_assembler.cpp
  src/kernels/kernel_spirv.cpp
  src/kernels/kernel_ir_text.cpp
)
target_include_directories(spirv_assembler_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_features(spirv_assembler_test PRIVATE cxx_std_20)
add_test(NAME spirv_assembler_test COMMAND spirv_assembler_test)

# The membrane crossing as a command: KIRTEXT (from turing's
# kernel_ir_lowering.serialize_kernel_ir) -> direct SPIR-V binary.
add_executable(kir_to_spirv
  tools/kir_to_spirv_main.cpp
  src/kernels/kernel_ir_text.cpp
  src/kernels/kernel_spirv.cpp
)
target_include_directories(kir_to_spirv PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_features(kir_to_spirv PRIVATE cxx_std_20)

# Guard against hand-edited generated output, and against canonical_ops.json drifting from
# turing's CTensorOp (whose ordinals it vendors). Both are opt-in on Python being present.
if(EXISTS "${NODUS_PYTHON_EXECUTABLE}")
  add_test(NAME canonical_ops_generated_fresh
    COMMAND "${NODUS_PYTHON_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/ops/generate_canonical_ops.py" --check)
  # Skips itself (exit 2) when the sibling turing checkout is absent.
  add_test(NAME canonical_ops_agrees_with_turing
    COMMAND "${NODUS_PYTHON_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/ops/verify_canonical_ops.py")
  set_tests_properties(canonical_ops_agrees_with_turing PROPERTIES SKIP_RETURN_CODE 2)
endif()

# Every elementwise operation and the matrix product, the Eigen lane against the built-in math.
add_executable(tensor_engine_compare_test tests/tensor_engine_compare_test.cpp)
target_link_libraries(tensor_engine_compare_test PRIVATE nodus_tensor_core)
add_test(NAME tensor_engine_compare_test COMMAND tensor_engine_compare_test)

# A whole picture's screen bytes through the shared math, against the curve for one value.
add_executable(display_curve_test tests/display_curve_test.cpp)
target_include_directories(display_curve_test PRIVATE include module_library/source/tools module_library/source/tools/house)
target_link_libraries(display_curve_test PRIVATE nodus_tensor_core)
add_test(NAME display_curve_test COMMAND display_curve_test)

add_executable(tensor_calculator_bridge_test
  tests/tensor_calculator_bridge_test.cpp
)
target_link_libraries(tensor_calculator_bridge_test PRIVATE nodus_tensor_core)
add_test(NAME tensor_calculator_bridge_test COMMAND tensor_calculator_bridge_test)

add_executable(nodus_precomposed_calculator_benchmark
  tools/nodus_precomposed_calculator_benchmark.cpp
)
target_link_libraries(
  nodus_precomposed_calculator_benchmark PRIVATE nodus_tensor_core)
target_compile_features(
  nodus_precomposed_calculator_benchmark PRIVATE cxx_std_20)
add_test(
  NAME nodus_precomposed_calculator_benchmark_smoke
  COMMAND nodus_precomposed_calculator_benchmark
          --program ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/sigmoid.fused
          --elements 32 --warmup 0 --repeats 2)

add_library(tensor_calculator_bridge_compile_check OBJECT
  src/common/tensors/abstraction/tensor_calculator_bridge.cpp
)
target_include_directories(tensor_calculator_bridge_compile_check PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(
  tensor_calculator_bridge_compile_check PRIVATE nodus_tensor_core)
target_compile_features(
  tensor_calculator_bridge_compile_check PRIVATE cxx_std_20)

add_library(edge_tensor_fifo_compile_check OBJECT
  tests/edge_tensor_fifo_compile_check.cpp
)
target_include_directories(edge_tensor_fifo_compile_check PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

add_library(nodus_runtime SHARED
  src/runtime/edge_runtime_abi.cpp
)
target_link_libraries(nodus_runtime PUBLIC nodus_tensor_core)
target_compile_definitions(nodus_runtime PRIVATE NODUS_RUNTIME_BUILD=1)
target_include_directories(nodus_runtime PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

add_executable(edge_runtime_abi_test
  tests/edge_runtime_abi_test.cpp
)
target_link_libraries(edge_runtime_abi_test PRIVATE nodus_runtime)
add_test(NAME edge_runtime_abi_test COMMAND edge_runtime_abi_test)

# Headless (no window/renderer) graph runtime ABI: loads/builds a nodus tool
# graph, drives ThreadManager's real scheduler to quiescence, and exchanges
# data at named external ports. Links canvas_tables_static (not just the
# lean nodus_runtime sources) because it needs gp_canvas_*/gp_table_edge_*/
# ThreadManager, but exports only its own narrow nodus_headless_* surface.
# The same sources are compiled into the native host's image too (frontend_shell, NODUS_HEADLESS_STATIC), so it has
# the whole headless file path, contract ports, cron, compile host and links on one copy of the engine.
set(NODUS_HEADLESS_SOURCES
  src/headless/nodus_headless_abi.cpp
  src/headless/radio_rows.cpp
  src/headless/pcm_playback.cpp
  src/headless/nodus_mesh_crypto.cpp
)
add_library(nodus_headless SHARED ${NODUS_HEADLESS_SOURCES})
set(NODUS_TURING_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../turing" CACHE PATH
    "Turing checkout supplying the vendored PCRE2 implementation for re")
set(NODUS_REGEX_DIR "${NODUS_TURING_ROOT}/src/compiler/native_regex")
if(EXISTS "${NODUS_REGEX_DIR}/CMakeLists.txt")
  add_subdirectory("${NODUS_REGEX_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/native_regex" EXCLUDE_FROM_ALL)
  function(nodus_link_regex target)
    target_sources(${target} PRIVATE src/headless/regex_request.cpp)
    target_include_directories(${target} PRIVATE "${NODUS_REGEX_DIR}")
    target_link_libraries(${target} PRIVATE pcre2-8-static)
  endfunction()
  nodus_link_regex(nodus_headless)
else()
  message(STATUS "re row disabled. Set NODUS_TURING_ROOT to a Turing checkout with native_regex.")
endif()
target_compile_definitions(nodus_headless PRIVATE NODUS_HEADLESS_BUILD=1)
if(NODUS_MESH_CRYPTO)
  target_compile_definitions(nodus_headless PRIVATE NODUS_MESH_CRYPTO=1)
  target_link_libraries(nodus_headless PRIVATE ${NODUS_MESH_CRYPTO_LIBS})
endif()
# The mesh key operators (keygen, root-keygen, rotate, force, accept) on the same crypto.
add_executable(nodus_mesh_keys tools/mesh_keys/mesh_keys.cpp)
target_link_libraries(nodus_mesh_keys PRIVATE nodus_headless)
target_include_directories(nodus_headless PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
# contract ports hold a ContractNegotiator, whose standalone FIFO is the
# nodus_edge_runtime ABI exported by nodus_runtime.
target_link_libraries(nodus_headless PRIVATE canvas_tables_static nodus_runtime)
# contract ports and the link rows: sockets, crypto, TLS (NODUS_LINK_LIBS is the platform's set)
target_link_libraries(nodus_headless PRIVATE ${NODUS_LINK_LIBS} SDL3::SDL3)
# The host-declared exec rows register themselves at image load (src/tools/exec_row_registered.cpp). Nothing
# refers to that object, so from the static library the linker would leave it out; this keeps it in.
if(WIN32)
  target_link_options(nodus_headless PRIVATE "/INCLUDE:nodus_exec_row_source")
elseif(APPLE)
  target_link_options(nodus_headless PRIVATE "LINKER:-u,_nodus_exec_row_source")
else()
  target_link_options(nodus_headless PRIVATE "LINKER:--undefined=nodus_exec_row_source")
endif()
target_compile_features(nodus_headless PUBLIC cxx_std_20)

# Small helper executable to run the module actualizer from the built project
add_executable(modlib_actualize tools/modlib_actualize_main.cpp)
target_include_directories(modlib_actualize PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(modlib_actualize PRIVATE canvas_tables)
target_compile_features(modlib_actualize PUBLIC cxx_std_17)

# Row tools: every row tool's source is module_library/source/tools/<id>.cpp (case 74fd8157), the place the
# canvas compiler (module_library_actualizer) and the Menu (canvas_refresh_plugin_tools) read. Each source builds
# as a plugin DLL named by its id into module_library/bin/<config>, where the Menu finds the compiled artifact and
# PluginLoader records the source. Generated sources (*_ver_*.cpp) are the actualizer's own output, not rows here.
set(NODUS_ROW_TOOL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools")
set(NODUS_ROW_TOOL_BIN "${CMAKE_CURRENT_SOURCE_DIR}/module_library/bin")
file(GLOB NODUS_ROW_TOOL_SOURCES CONFIGURE_DEPENDS "${NODUS_ROW_TOOL_DIR}/*.cpp")
list(FILTER NODUS_ROW_TOOL_SOURCES EXCLUDE REGEX "_ver_[^/]*\.cpp$")
# Adopter-generated wrappers for Turing-compiled rows are built by the adopter itself (src/artifact_importer.cpp).
list(FILTER NODUS_ROW_TOOL_SOURCES EXCLUDE REGEX "/imported_[^/]*\.cpp$")
list(FILTER NODUS_ROW_TOOL_SOURCES EXCLUDE REGEX "/compiled_table_[^/]*\.cpp$")
set(NODUS_ROW_TOOL_TARGETS)
foreach(row_source IN LISTS NODUS_ROW_TOOL_SOURCES)
  get_filename_component(row_id "${row_source}" NAME_WE)
  if(row_id STREQUAL "re" AND NOT TARGET pcre2-8-static)
    continue()
  endif()
  add_library(${row_id} SHARED "${row_source}")
  target_include_directories(${row_id} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include" "${NODUS_ROW_TOOL_DIR}")
  # canvas_tables exports only its C ABI (cmake/canvas_tables.def); a row uses Nodus's C++ classes, so it links the
  # static canvas. The tensor singletons are in the shared nodus_tensor_core, so tensor handles cross into the host.
  target_link_libraries(${row_id} PRIVATE canvas_tables_static)
  # Rows that publish onto declared ports (Radio) call the headless ABI; the PCM playback row opens SDL audio.
  if(TARGET nodus_headless)
    target_link_libraries(${row_id} PRIVATE nodus_headless)
  endif()
  if(TARGET SDL3::SDL3)
    target_link_libraries(${row_id} PRIVATE SDL3::SDL3)
  endif()
  target_compile_definitions(${row_id} PRIVATE NOMINMAX)
  set_target_properties(${row_id} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${NODUS_ROW_TOOL_BIN}/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${NODUS_ROW_TOOL_BIN}/$<CONFIG>")
  list(APPEND NODUS_ROW_TOOL_TARGETS ${row_id})
endforeach()

# (sdlttf_demo removed)

# sdlttf_demo has been removed; use `frontend_shell` and `canvas_tables` for runtime.



# Small helper to build/load modules at runtime for development
add_executable(modloader tools/modloader_main.cpp)
target_include_directories(modloader PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(modloader PRIVATE canvas_tables)
target_compile_features(modloader PUBLIC cxx_std_17)

# Developer helper: interrogate shaping and outline metadata without running the full canvas.
add_executable(kpath_shaper_tool tools/kpath_shaper_tool.cpp)
target_include_directories(kpath_shaper_tool PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kpath_shaper_tool PRIVATE canvas_tables_static)
target_compile_features(kpath_shaper_tool PUBLIC cxx_std_20)

# Demo: build a small tool graph and run it to quiescence with no window/renderer,
# proving nodus_headless end-to-end in pure C++.
add_executable(nodus_headless_demo tools/nodus_headless_demo.cpp)
target_include_directories(nodus_headless_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nodus_headless_demo PRIVATE nodus_headless)
target_compile_features(nodus_headless_demo PUBLIC cxx_std_20)

# The job-scoped frame sink must publish exact compressed bytes once and
# refuse a replay of the same generation.
add_executable(frame_artifact_file_tool_test tests/frame_artifact_file_tool_test.cpp)
target_include_directories(frame_artifact_file_tool_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(frame_artifact_file_tool_test PRIVATE canvas_tables_static nodus_tensor_core)
target_compile_features(frame_artifact_file_tool_test PUBLIC cxx_std_20)

# The graph runs itself (nodus_headless_run_start/stop/running): a counter row ticked by Nodus's own threads while this
# thread only pushes and pulls port tokens.
add_executable(headless_run_test tests/headless_run_test.cpp)
target_include_directories(headless_run_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(headless_run_test PRIVATE nodus_headless nodus_tensor_core)
target_compile_features(headless_run_test PUBLIC cxx_std_20)

# A table's state is its object, saved with the canvas: every field's values come back exactly.
# The CPU law row's saved settings: passthrough pairs read back, and a version-4 row still reads.
add_executable(cpu_law_settings_test tests/cpu_law_settings_test.cpp)
target_include_directories(cpu_law_settings_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(cpu_law_settings_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static)
target_compile_features(cpu_law_settings_test PUBLIC cxx_std_20)

add_executable(table_object_save_test tests/table_object_save_test.cpp)
target_include_directories(table_object_save_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(table_object_save_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static)
target_compile_features(table_object_save_test PUBLIC cxx_std_20)

# A canvas nested in a table row (module_library/source/tools/canvas_row.cpp): two canvases in one process, each on its
# own scheduler, values carried through, and the row's canvas saved and restored with the canvas that holds it. Run it
# with the canvas_row plugin's path.
# The mesh fan: tensor_clone and stack_out, one tensor in and one out on each port. Run it with a work folder.
add_executable(stack_fan_test tests/stack_fan_test.cpp)
target_include_directories(stack_fan_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(stack_fan_test PRIVATE nodus_headless nodus_tensor_core)
target_compile_features(stack_fan_test PUBLIC cxx_std_20)
target_compile_definitions(stack_fan_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(canvas_row_test tests/canvas_row_test.cpp)
target_include_directories(canvas_row_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(canvas_row_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})  # the custody case compiles the row in
target_compile_features(canvas_row_test PUBLIC cxx_std_20)
target_compile_definitions(canvas_row_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")  # its rows are built from module_library sources
if(TARGET canvas_row)
  add_dependencies(canvas_row_test canvas_row)
endif()

# The native Nodus host (frontend_shell --canvas): it runs a saved canvas as tools/run_canvas.py does. Run it with a
# work folder and the frontend_shell executable.
add_executable(native_host_test tests/native_host_test.cpp)
target_include_directories(native_host_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(native_host_test PRIVATE nodus_headless ${NODUS_LINK_LIBS})
target_compile_features(native_host_test PUBLIC cxx_std_20)

# Links declared in the canvas (LINK_HOST records, the link tables, a tensor across a reloaded link). Run it with a
# work folder.
add_executable(link_canvas_test tests/link_canvas_test.cpp)
target_include_directories(link_canvas_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(link_canvas_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(link_canvas_test PUBLIC cxx_std_20)

# Two plain graphs joined by a link, one looking at the other's graph (include/graph_peer.h). Run it with a work folder.
# encapsidation_test PROGRAM REQUEST REPLY: a console table and one turn of it (tools/compile_table_console.py)
add_executable(encapsidation_test tests/encapsidation_test.cpp)
target_include_directories(encapsidation_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(encapsidation_test PRIVATE ${NODUS_LINK_LIBS})
target_compile_features(encapsidation_test PUBLIC cxx_std_20)
add_executable(instance_policy_test tests/instance_policy_test.cpp)
target_include_directories(instance_policy_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(instance_policy_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(instance_policy_test PUBLIC cxx_std_20)
add_test(NAME instance_policy_test COMMAND instance_policy_test .)
add_executable(graph_peer_test tests/graph_peer_test.cpp)
target_include_directories(graph_peer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(graph_peer_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(graph_peer_test PUBLIC cxx_std_20)
# What a graph lets the tuner at the other end of a link do (include/graph_tuning.h).
add_executable(graph_tuning_test tests/graph_tuning_test.cpp)
target_include_directories(graph_tuning_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(graph_tuning_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(graph_tuning_test PUBLIC cxx_std_20)
add_test(NAME graph_tuning_test COMMAND graph_tuning_test ${CMAKE_CURRENT_BINARY_DIR}/graph-tuning-test ${CMAKE_CURRENT_SOURCE_DIR})
# A worker at the far end of a cable that is a link of its own (nodus_headless_cross_cable, nodus_headless_offer_worker).
add_library(scale_law MODULE tests/fixtures/scale_law.cpp)
set_target_properties(scale_law PROPERTIES PREFIX "")
add_executable(nodus_work_time tools/work_time.cpp)
target_include_directories(nodus_work_time PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nodus_work_time PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(nodus_work_time PUBLIC cxx_std_20)
add_executable(work_cable_test tests/work_cable_test.cpp)
target_include_directories(work_cable_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(work_cable_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(work_cable_test PUBLIC cxx_std_20)
# The creature trainer's wire rows, the law worker and the compiled Adam chip in a closed loop; it is run by hand, with the chips' folders.
add_executable(creature_trainer_test tests/creature_trainer_test.cpp)
target_include_directories(creature_trainer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_trainer_test PRIVATE NOMINMAX)
target_link_libraries(creature_trainer_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(creature_trainer_test PRIVATE cxx_std_20)
# Two network cards on one carousel (house/card_carousel.h) with one worker between them; run by hand, as the trainer's test is.
add_executable(card_carousel_test tests/card_carousel_test.cpp)
target_include_directories(card_carousel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(card_carousel_test PRIVATE NOMINMAX)
target_link_libraries(card_carousel_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(card_carousel_test PRIVATE cxx_std_20)
# A herd of small graphs that learns by descent (house/creature_breeder.h), by itself and on real tries; and every network card there is on one carousel. Run by hand.
add_executable(creature_breeder_test tests/creature_breeder_test.cpp)
target_include_directories(creature_breeder_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_breeder_test PRIVATE NOMINMAX)
target_link_libraries(creature_breeder_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(creature_breeder_test PRIVATE cxx_std_20)
add_executable(creature_cards_test tests/creature_cards_test.cpp)
target_include_directories(creature_cards_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_cards_test PRIVATE NOMINMAX)
target_link_libraries(creature_cards_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(creature_cards_test PRIVATE cxx_std_20)
# Its two display rows on real tries: treadmill boxes and what is laid over them; run by hand, with the chips' folder and trained weights.
add_executable(creature_screen_test tests/creature_screen_test.cpp)
target_include_directories(creature_screen_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_screen_test PRIVATE NOMINMAX)
target_link_libraries(creature_screen_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(creature_screen_test PRIVATE cxx_std_20)
add_executable(creature_panel_test tests/creature_panel_test.cpp)
target_include_directories(creature_panel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_panel_test PRIVATE NOMINMAX)
target_link_libraries(creature_panel_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(creature_panel_test PRIVATE cxx_std_20)
# The Creature Day Care: lays its two canvases, or says what is in them. It steps and starts nothing.
add_executable(creature_daycare_lay tools/creature_daycare_lay.cpp src/frame_tensor_packet_tool.cpp)
target_include_directories(creature_daycare_lay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(creature_daycare_lay PRIVATE NOMINMAX)
target_link_libraries(creature_daycare_lay PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(creature_daycare_lay PRIVATE cxx_std_20)
# Cables introduced over a hub: an instance opens one with no address and no key of its own.
add_executable(link_udp_test tests/link_udp_test.cpp)
target_include_directories(link_udp_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(link_udp_test PRIVATE ${NODUS_LINK_LIBS})
target_compile_features(link_udp_test PUBLIC cxx_std_20)
add_executable(link_hub_test tests/link_hub_test.cpp)
target_include_directories(link_hub_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(link_hub_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(link_hub_test PUBLIC cxx_std_20)

# The front route map: many links on one public port, each routed by its name to its own loopback port (the row
# nodus.link.route). Run it with a work folder; tests/link_route_front.ps1 runs it through a private Apache front.
add_executable(link_route_test tests/link_route_test.cpp)
target_include_directories(link_route_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(link_route_test PRIVATE nodus_headless ${NODUS_LINK_LIBS})
target_compile_definitions(link_route_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(link_route_test PUBLIC cxx_std_20)

# The secured mesh across processes: one writer per canvas and read privacy, with hybrid post-quantum keys (the mesh
# rows on src/headless/nodus_mesh_crypto.cpp, the pinned OpenSSL). Run it with a work folder.
add_executable(mesh_secure_test tests/mesh_secure_test.cpp)
target_include_directories(mesh_secure_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mesh_secure_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_definitions(mesh_secure_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(mesh_secure_test PUBLIC cxx_std_20)
foreach(row canvas_row tensor_mint tensor_returns)
  if(TARGET ${row})
    add_dependencies(mesh_secure_test ${row})
  endif()
endforeach()

# The mesh's keys in one process (src/headless/nodus_mesh_crypto.cpp): seal/sign/verify/open round trips, a rotation
# stopped at each stage and resumed while another thread signs, an interrupted accept applied again, a replay refused,
# and a forced suite change. Run it with a work folder.
add_executable(mesh_keys_test tests/mesh_keys_test.cpp)
target_include_directories(mesh_keys_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mesh_keys_test PRIVATE nodus_headless)
target_compile_features(mesh_keys_test PUBLIC cxx_std_20)

# The mesh: a node's canvas (host canvas row) publishes its snapshot -- canvas file and meta edge records -- over the
# link to another node's replica canvas row. Run it with the canvas_row plugin's path.
add_executable(mesh_replica_test tests/mesh_replica_test.cpp)
target_include_directories(mesh_replica_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mesh_replica_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})  # counts live tensors
target_compile_features(mesh_replica_test PUBLIC cxx_std_20)
target_compile_definitions(mesh_replica_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")  # its rows are built from module_library sources
foreach(row canvas_row tensor_mint tensor_returns)
  if(TARGET ${row})
    add_dependencies(mesh_replica_test ${row})
  endif()
endforeach()

# The file rows (file_read, file_write) composed with the link's split rows in tables: files from a source folder to a
# destination folder, in one canvas and across a link between two canvases. Run it with both plugins' paths.
add_executable(file_link_test tests/file_link_test.cpp)
target_include_directories(file_link_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(file_link_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})  # counts live tensors
target_compile_features(file_link_test PUBLIC cxx_std_20)
target_compile_definitions(file_link_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")  # its rows are built from module_library sources
foreach(row file_read file_write tensor_mint tensor_returns)
  if(TARGET ${row})
    add_dependencies(file_link_test ${row})
  endif()
endforeach()

# Stack loopback options (include/stack_loopback.h): order, no input until empty, expiry by ticks and by time, saving.
# Run it with a work folder.
add_executable(stack_loopback_test tests/stack_loopback_test.cpp)
target_include_directories(stack_loopback_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(stack_loopback_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(stack_loopback_test PUBLIC cxx_std_20)
target_compile_definitions(stack_loopback_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# The canvas hook port's settings operations: edge contract, port empty, loopback.
add_executable(hook_settings_test tests/hook_settings_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(hook_settings_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(hook_settings_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(hook_settings_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(hook_settings_test PRIVATE ${NODUS_NET_LIBS})
endif()

# One row built and recorded as a version, apart from the graph that will run it (tools/row_build/row_build.cpp).
add_executable(nodus_row_build tools/row_build/row_build.cpp tools/row_build/python_row.cpp)
target_include_directories(nodus_row_build PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nodus_row_build PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_row_build PUBLIC cxx_std_20)
target_compile_definitions(nodus_row_build PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX
  NODUS_TURING_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../turing" NODUS_PYTHON="${NODUS_PYTHON_EXECUTABLE}")

# Which graphics card a program's OpenGL uses (tools/host/high_performance_gl.cpp): the fastest, or with this off the
# primary monitor's.
option(NODUS_FAST_GL "Programs that run rows ask Windows for the fastest graphics card" ON)
function(nodus_fast_gl target)
  if(WIN32 AND NODUS_FAST_GL)
    target_sources(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools/host/high_performance_gl.cpp)
  endif()
endfunction()

# The process of a row that runs apart from its graph (include/row_process.h); beside nodus_tensor_core.
add_executable(nodus_row_host tools/row_host/row_host.cpp)
nodus_fast_gl(nodus_row_host)
target_include_directories(nodus_row_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nodus_row_host PRIVATE nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_row_host PUBLIC cxx_std_20)
target_compile_definitions(nodus_row_host PRIVATE NOMINMAX)
add_dependencies(nodus_headless nodus_row_host)

# Rows put in, taken out and replaced by another version on a running graph, and a row's version history.
function(swap_row name)
  add_library(swap_row_${name} SHARED EXCLUDE_FROM_ALL tests/fixtures/swap_row.cpp)
  target_include_directories(swap_row_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(swap_row_${name} PRIVATE canvas_tables_static)
  target_compile_features(swap_row_${name} PUBLIC cxx_std_20)
  target_compile_definitions(swap_row_${name} PRIVATE NOMINMAX ${ARGN})
endfunction()
swap_row(one)
swap_row(hundred SWAP_STEP=100)
swap_row(port SWAP_OTHER_PORT)
swap_row(stubborn SWAP_TAKES=0)
swap_row(fault SWAP_FAULT)
swap_row(throw SWAP_THROW)
add_executable(row_replace_test tests/row_replace_test.cpp)
target_include_directories(row_replace_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(row_replace_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(row_replace_test PUBLIC cxx_std_20)
target_compile_definitions(row_replace_test PRIVATE NOMINMAX)
add_dependencies(row_replace_test swap_row_one swap_row_hundred swap_row_port swap_row_stubborn swap_row_fault swap_row_throw)
add_test(NAME row_replace_test COMMAND row_replace_test ${CMAKE_CURRENT_BINARY_DIR}/row-replace $<TARGET_FILE:swap_row_one>
         $<TARGET_FILE:swap_row_hundred> $<TARGET_FILE:swap_row_port> $<TARGET_FILE:swap_row_stubborn>
         $<TARGET_FILE:swap_row_fault> $<TARGET_FILE:swap_row_throw>)

# A row moved into a process of its own and back, and what that costs (include/row_process.h).
add_library(apart_row SHARED EXCLUDE_FROM_ALL tests/fixtures/apart_row.cpp)
target_include_directories(apart_row PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(apart_row PRIVATE nodus_tensor_core canvas_tables_static)
target_compile_features(apart_row PUBLIC cxx_std_20)
target_compile_definitions(apart_row PRIVATE NOMINMAX)
add_executable(row_process_test tests/row_process_test.cpp)
target_include_directories(row_process_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(row_process_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(row_process_test PUBLIC cxx_std_20)
target_compile_definitions(row_process_test PRIVATE NOMINMAX)
add_dependencies(row_process_test apart_row nodus_row_host)
add_test(NAME row_process_test COMMAND row_process_test ${CMAKE_CURRENT_BINARY_DIR}/row-process $<TARGET_FILE:apart_row>)

# A table as a console program that slows, ends when idle and is started by input (include/row_capsule.h).
add_executable(row_capsule_test tests/row_capsule_test.cpp)
target_include_directories(row_capsule_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(row_capsule_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(row_capsule_test PUBLIC cxx_std_20)
target_compile_definitions(row_capsule_test PRIVATE NOMINMAX)
add_dependencies(row_capsule_test apart_row nodus_row_host)
add_test(NAME row_capsule_test COMMAND row_capsule_test ${CMAKE_CURRENT_BINARY_DIR}/row-capsule $<TARGET_FILE:apart_row>)

# A table that runs on any input also runs when an output that refused its work has room (include/port_empty.h).
add_library(keep_row SHARED EXCLUDE_FROM_ALL tests/fixtures/keep_row.cpp)
target_include_directories(keep_row PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(keep_row PRIVATE nodus_tensor_core canvas_tables_static)
target_compile_features(keep_row PUBLIC cxx_std_20)
target_compile_definitions(keep_row PRIVATE NOMINMAX)
add_executable(output_room_test tests/output_room_test.cpp)
target_include_directories(output_room_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(output_room_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(output_room_test PUBLIC cxx_std_20)
target_compile_definitions(output_room_test PRIVATE NOMINMAX)
add_dependencies(output_room_test keep_row)
add_test(NAME output_room_test COMMAND output_room_test $<TARGET_FILE:keep_row>)

# Rows sent as source to another instance, built there, and a table handed over to them bit by bit (include/row_program.h).
add_executable(row_travel_test tests/row_travel_test.cpp)
target_include_directories(row_travel_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(row_travel_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(row_travel_test PUBLIC cxx_std_20)
target_compile_definitions(row_travel_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_dependencies(row_travel_test nodus_row_build)
# Tables compiled into one row and back (include/fused_rows.h), against the same tables running apart.
add_executable(fuse_test tests/fuse_test.cpp)
target_include_directories(fuse_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(fuse_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(fuse_test PUBLIC cxx_std_20)
target_compile_definitions(fuse_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_test(NAME fuse_test COMMAND fuse_test)

add_executable(kit_test tests/kit_test.cpp)
target_include_directories(kit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(kit_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(kit_test PUBLIC cxx_std_20)
target_compile_definitions(kit_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_dependencies(kit_test nodus_row_build)
add_test(NAME kit_test COMMAND kit_test ${CMAKE_CURRENT_BINARY_DIR}/kit-test $<TARGET_FILE:nodus_row_build>)
# The same two tables timed apart, as one row here, over the worker's shared link, and as a kit on roots of its own.
add_executable(kit_local_test tests/kit_local_test.cpp)
target_include_directories(kit_local_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(kit_local_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(kit_local_test PUBLIC cxx_std_20)
target_compile_definitions(kit_local_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_dependencies(kit_local_test nodus_row_build)
add_test(NAME kit_local_test COMMAND kit_local_test ${CMAKE_CURRENT_BINARY_DIR}/kit-local-test)

# A whole instance copied into a process of its own: as a child, and written for an independent start.
add_executable(instance_copy_test tests/instance_copy_test.cpp)
target_include_directories(instance_copy_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(instance_copy_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(instance_copy_test PUBLIC cxx_std_20)
target_compile_definitions(instance_copy_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_dependencies(instance_copy_test nodus_row_build frontend_shell)
add_test(NAME instance_copy_test COMMAND instance_copy_test ${CMAKE_CURRENT_BINARY_DIR}/instance-copy-test $<TARGET_FILE:nodus_row_build> $<TARGET_FILE:frontend_shell>)

add_executable(nodus_kit_time tools/kit_time.cpp)
target_include_directories(nodus_kit_time PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nodus_kit_time PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_kit_time PUBLIC cxx_std_20)
target_compile_definitions(nodus_kit_time PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_dependencies(nodus_kit_time nodus_row_build)

add_test(NAME row_travel_test COMMAND row_travel_test ${CMAKE_CURRENT_BINARY_DIR}/row-travel $<TARGET_FILE:nodus_row_build>)

# The edge meter: every edge and wire of a tree listened to, on the graph page, for its cost. Run it with a work folder.
# Whether the graph timing can be believed, on graphs whose true numbers are known (docs/TIMING_ON_LOAN.md).
add_executable(mock_network_test tests/mock_network_test.cpp)
target_include_directories(mock_network_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(mock_network_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(mock_network_test PUBLIC cxx_std_20)
target_compile_definitions(mock_network_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_executable(mock_network_watch tests/mock_network_watch.cpp)
target_include_directories(mock_network_watch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(mock_network_watch PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(mock_network_watch PUBLIC cxx_std_20)
target_compile_definitions(mock_network_watch PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
# Three microphones, three sources in open space and the row program that finds the sources again; with its graph page.
add_executable(sound_network_test tests/sound_network_test.cpp)
target_include_directories(sound_network_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(sound_network_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(sound_network_test PUBLIC cxx_std_20)
target_compile_definitions(sound_network_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
# Lays a row program that Turing wrote (tables of tensor rows), saves it as a canvas or checks it against its answers.
add_executable(nodus_tensor_program tools/tensor_program/tensor_program.cpp)
target_include_directories(nodus_tensor_program PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(nodus_tensor_program PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_tensor_program PUBLIC cxx_std_20)
target_compile_definitions(nodus_tensor_program PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_executable(graph_run_report_test tests/graph_run_report_test.cpp)
target_include_directories(graph_run_report_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(graph_run_report_test PUBLIC cxx_std_20)
target_compile_definitions(graph_run_report_test PRIVATE NOMINMAX)
add_executable(edge_meter_test tests/edge_meter_test.cpp)
target_include_directories(edge_meter_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(edge_meter_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(edge_meter_test PUBLIC cxx_std_20)
target_compile_definitions(edge_meter_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# A machine bench with a rack: the rack a table in its place, its machines its canvas rows.
add_executable(bench_rack_test tests/bench_rack_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(bench_rack_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(bench_rack_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bench_rack_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(bench_rack_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(bench_rack_test PRIVATE ${NODUS_NET_LIBS})
endif()

# A rack (nodus_headless_add_rack): its stack down machines that are canvas rows, through the ones on the ring.
add_executable(rack_ring_test tests/rack_ring_test.cpp)
target_include_directories(rack_ring_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(rack_ring_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(rack_ring_test PUBLIC cxx_std_20)
target_compile_definitions(rack_ring_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# The clock on the ring: tick contracts on change to a machine's timing mezzanine; quiet clocks; settings inside.
# The house rows in the catalogue: each builds, is made with no arguments, and its settings load back as saved.
# The Phong raster row draws one frame headless on a context of its own (tests/phong_raster_test.cpp).
add_executable(phong_raster_test tests/phong_raster_test.cpp module_library/source/tools/house/camera_rack.cpp)
nodus_fast_gl(phong_raster_test)
target_include_directories(phong_raster_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(phong_raster_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(phong_raster_test PUBLIC cxx_std_20)
target_compile_definitions(phong_raster_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(phong_still tools/phong_still.cpp)
nodus_fast_gl(phong_still)
target_include_directories(phong_still PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(phong_still PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(phong_still PUBLIC cxx_std_20)
target_compile_definitions(phong_still PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(house_rows_test tests/house_rows_test.cpp)
target_include_directories(house_rows_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(house_rows_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(house_rows_test PUBLIC cxx_std_20)
target_compile_definitions(house_rows_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# The head's graph view row between a shell and a house that this test plays.
add_executable(studio_set_test tests/studio_set_test.cpp)
target_include_directories(studio_set_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_features(studio_set_test PUBLIC cxx_std_20)

# The photo desk between its buttons, the walker, the camera rack and the renderer, all played by this test.
add_executable(photo_desk_test tests/photo_desk_test.cpp)
target_include_directories(photo_desk_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(photo_desk_test PRIVATE nodus_tensor_core)
target_compile_features(photo_desk_test PUBLIC cxx_std_20)
target_compile_definitions(photo_desk_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)

# A door between two levels: the seat's pilot and both walkers, all played by this test.
add_executable(seat_door_test tests/seat_door_test.cpp)
target_include_directories(seat_door_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(seat_door_test PRIVATE nodus_tensor_core)
target_compile_features(seat_door_test PUBLIC cxx_std_20)
target_compile_definitions(seat_door_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)

# The same door between two instances with a real link.
add_executable(seat_door_link_test tests/seat_door_link_test.cpp)
target_include_directories(seat_door_link_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(seat_door_link_test PRIVATE nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(seat_door_link_test PUBLIC cxx_std_20)
target_compile_definitions(seat_door_link_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# The head's work view and its shelf, over an album this test writes.
add_executable(work_view_test tests/work_view_test.cpp)
target_include_directories(work_view_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(work_view_test PRIVATE nodus_tensor_core)
target_compile_features(work_view_test PUBLIC cxx_std_20)
target_compile_definitions(work_view_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)

# Focus, input routing and the installed monitor pixels on a native peer.
add_executable(terminal_view_test tests/terminal_view_test.cpp)
target_include_directories(terminal_view_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(terminal_view_test PRIVATE nodus_tensor_core)
target_compile_features(terminal_view_test PUBLIC cxx_std_20)
target_compile_definitions(terminal_view_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME terminal_view_test COMMAND terminal_view_test)

# The number keys, the inventory's slots and the hotbar drawn over a picture.
add_executable(hotbar_test tests/hotbar_test.cpp module_library/source/tools/house/inventory.cpp
  module_library/source/tools/house/game_io_rows.cpp)
target_include_directories(hotbar_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(hotbar_test PRIVATE nodus_tensor_core)
target_compile_features(hotbar_test PUBLIC cxx_std_20)
target_compile_definitions(hotbar_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME hotbar_test COMMAND hotbar_test)

# The head's page of what the player carries, between a shell and a house that this test plays.
add_executable(carried_view_test tests/carried_view_test.cpp)
target_include_directories(carried_view_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(carried_view_test PRIVATE nodus_tensor_core)
target_compile_features(carried_view_test PUBLIC cxx_std_20)
target_compile_definitions(carried_view_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME carried_view_test COMMAND carried_view_test)

add_executable(go_to_test tests/go_to_test.cpp)
target_include_directories(go_to_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(go_to_test PRIVATE nodus_tensor_core)
target_compile_features(go_to_test PRIVATE cxx_std_20)
target_compile_definitions(go_to_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME go_to_test COMMAND go_to_test)

# A screen and a card's asker while their machine is off at its rear rocker.
add_executable(rear_rocker_rows_test tests/rear_rocker_rows_test.cpp)
target_include_directories(rear_rocker_rows_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(rear_rocker_rows_test PRIVATE nodus_tensor_core)
target_compile_features(rear_rocker_rows_test PUBLIC cxx_std_20)
target_compile_definitions(rear_rocker_rows_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME rear_rocker_rows_test COMMAND rear_rocker_rows_test)

add_executable(graph_view_row_test tests/graph_view_row_test.cpp)
target_include_directories(graph_view_row_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(graph_view_row_test PRIVATE nodus_tensor_core)
target_compile_features(graph_view_row_test PUBLIC cxx_std_20)
target_compile_definitions(graph_view_row_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)

# The light that runs along what is drawn as this graph's own cables, with the test as the hook port it asks.
add_executable(graph_light_row_test tests/graph_light_row_test.cpp)
target_include_directories(graph_light_row_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(graph_light_row_test PRIVATE nodus_tensor_core)
target_compile_features(graph_light_row_test PUBLIC cxx_std_20)
target_compile_definitions(graph_light_row_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME graph_light_row_test COMMAND graph_light_row_test)

# The list of running services, with the test as the hook port it asks.
add_executable(running_services_row_test tests/running_services_row_test.cpp)
target_include_directories(running_services_row_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(running_services_row_test PRIVATE nodus_tensor_core)
target_compile_features(running_services_row_test PUBLIC cxx_std_20)
target_compile_definitions(running_services_row_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME running_services_row_test COMMAND running_services_row_test)

# The rack's camera: when it asks for a photograph.
add_executable(face_photo_row_test tests/face_photo_row_test.cpp)
target_include_directories(face_photo_row_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(face_photo_row_test PRIVATE nodus_tensor_core)
target_compile_features(face_photo_row_test PUBLIC cxx_std_20)
target_compile_definitions(face_photo_row_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME face_photo_row_test COMMAND face_photo_row_test)

add_executable(graph_view_buds_test tests/graph_view_buds_test.cpp)
target_include_directories(graph_view_buds_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_compile_features(graph_view_buds_test PUBLIC cxx_std_20)
target_compile_definitions(graph_view_buds_test PRIVATE NOMINMAX)

# The graph solver's search, on made-up graphs whose best state is known.
add_executable(graph_solver_test tests/graph_solver_test.cpp)
target_include_directories(graph_solver_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_compile_features(graph_solver_test PUBLIC cxx_std_20)
target_compile_definitions(graph_solver_test PRIVATE NOMINMAX)
add_test(NAME graph_solver_test COMMAND graph_solver_test)

# The graph solver's own canvas, linked to the running house (tools/graph_solve/graph_solve.cpp).
add_executable(nodus_graph_solve tools/graph_solve/graph_solve.cpp)
target_include_directories(nodus_graph_solve PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(nodus_graph_solve PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_graph_solve PUBLIC cxx_std_20)
target_compile_definitions(nodus_graph_solve PRIVATE NOMINMAX)

# The head's own canvas without a window, against the running house. Not a test on its own: it needs that house.
add_executable(graph_view_peer_run EXCLUDE_FROM_ALL tests/graph_view_peer_run.cpp)
target_include_directories(graph_view_peer_run PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(graph_view_peer_run PRIVATE nodus_headless nodus_tensor_core)
target_compile_features(graph_view_peer_run PUBLIC cxx_std_20)

add_executable(inventory_pickup_test tests/inventory_pickup_test.cpp
  module_library/source/tools/house/inventory.cpp module_library/source/tools/house/inventory_poses.cpp)
target_include_directories(inventory_pickup_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(inventory_pickup_test PRIVATE nodus_tensor_core)
target_compile_features(inventory_pickup_test PUBLIC cxx_std_20)
target_compile_definitions(inventory_pickup_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME inventory_pickup_test COMMAND inventory_pickup_test)

# The ground dug, filled, saved and loaded again (module_library/source/tools/house/pond_ground.cpp).
add_executable(pond_ground_dig_test tests/pond_ground_dig_test.cpp module_library/source/tools/house/pond_ground.cpp
  module_library/source/tools/house/wall_press.cpp)
target_include_directories(pond_ground_dig_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(pond_ground_dig_test PRIVATE nodus_tensor_core)
target_compile_features(pond_ground_dig_test PUBLIC cxx_std_20)
target_compile_definitions(pond_ground_dig_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME pond_ground_dig_test COMMAND pond_ground_dig_test)

add_executable(house_use_test tests/house_use_test.cpp
  module_library/source/tools/house/game_io_rows.cpp module_library/source/tools/house/walk_world.cpp
  module_library/source/tools/house/house_map.cpp module_library/source/tools/house/avatar_projector.cpp)
target_include_directories(house_use_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(house_use_test PRIVATE nodus_tensor_core)
target_compile_features(house_use_test PUBLIC cxx_std_20)
target_compile_definitions(house_use_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME house_use_test COMMAND house_use_test)

add_executable(pather_test tests/pather_test.cpp
  module_library/source/tools/house/walk_world.cpp)
target_include_directories(pather_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(pather_test PRIVATE nodus_tensor_core)
target_compile_features(pather_test PUBLIC cxx_std_20)
target_compile_definitions(pather_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME pather_test COMMAND pather_test)

add_executable(path_work_test tests/path_work_test.cpp)
target_include_directories(path_work_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(path_work_test PRIVATE nodus_tensor_core)
target_compile_features(path_work_test PUBLIC cxx_std_20)
target_compile_definitions(path_work_test PRIVATE NOMINMAX)
add_test(NAME path_work_test COMMAND path_work_test)
add_executable(hal_navigation_test tests/hal_navigation_test.cpp
  module_library/source/tools/house/hal_navigation.cpp
  module_library/source/tools/pather.cpp)
target_include_directories(hal_navigation_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(hal_navigation_test PRIVATE nodus_tensor_core)
target_compile_features(hal_navigation_test PUBLIC cxx_std_20)
target_compile_definitions(hal_navigation_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME hal_navigation_test COMMAND hal_navigation_test)
add_executable(vcr_capture_test tests/vcr_capture_test.cpp module_library/source/tools/vcr_capture.cpp)
target_include_directories(vcr_capture_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(vcr_capture_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(vcr_capture_test PRIVATE cxx_std_20)
target_compile_definitions(vcr_capture_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME vcr_capture_test COMMAND vcr_capture_test)
add_test(NAME vcr_capture_environment_test COMMAND vcr_capture_test environment)
add_test(NAME vcr_capture_geometry_test COMMAND vcr_capture_test geometry)
add_executable(playback_presented_test tests/playback_presented_test.cpp module_library/source/tools/playback_presented.cpp)
target_include_directories(playback_presented_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(playback_presented_test PRIVATE nodus_tensor_core)
target_compile_features(playback_presented_test PUBLIC cxx_std_20)
target_compile_definitions(playback_presented_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME playback_presented_test COMMAND playback_presented_test)
add_executable(data_dish_geometry_test tests/data_dish_geometry_test.cpp)
target_include_directories(data_dish_geometry_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(data_dish_geometry_test PRIVATE nodus_tensor_core)
target_compile_features(data_dish_geometry_test PRIVATE cxx_std_20)
target_compile_definitions(data_dish_geometry_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME data_dish_geometry_test COMMAND data_dish_geometry_test)

add_executable(projectile_geometry_test tests/projectile_geometry_test.cpp module_library/source/tools/house/projectile_geometry.cpp)
target_include_directories(projectile_geometry_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(projectile_geometry_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS} ${CMAKE_DL_LIBS})
target_compile_features(projectile_geometry_test PRIVATE cxx_std_20)
target_compile_definitions(projectile_geometry_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME projectile_geometry_test COMMAND projectile_geometry_test)
foreach(remote_test IN ITEMS vcr_tap remote_session panorama_places port_split)
  add_executable(${remote_test}_test tests/${remote_test}_test.cpp module_library/source/tools/${remote_test}.cpp)
  target_include_directories(${remote_test}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
  target_link_libraries(${remote_test}_test PRIVATE nodus_tensor_core)
  target_compile_features(${remote_test}_test PRIVATE cxx_std_20)
  target_compile_definitions(${remote_test}_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
  add_test(NAME ${remote_test}_test COMMAND ${remote_test}_test)
endforeach()

foreach(chip_test IN ITEMS camera_guidance video_routing)
  if(chip_test STREQUAL "camera_guidance")
    set(chip_source camera_rack)
  else()
    set(chip_source video_switch)
  endif()
  add_executable(${chip_test}_test tests/${chip_test}_test.cpp module_library/source/tools/house/${chip_source}.cpp)
  target_include_directories(${chip_test}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
  target_link_libraries(${chip_test}_test PRIVATE nodus_tensor_core)
  target_compile_features(${chip_test}_test PUBLIC cxx_std_20)
  target_compile_definitions(${chip_test}_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
  add_test(NAME ${chip_test}_test COMMAND ${chip_test}_test)
endforeach()

target_link_libraries(video_routing_test PRIVATE ${NODUS_LINK_LIBS})
target_sources(video_routing_test PRIVATE module_library/source/tools/house/phong_board.cpp
  module_library/source/tools/house/file_source.cpp
  module_library/source/tools/archive_refinement_candidates.cpp)

# The Phong panel chip's AUTO shader rule, on frame times fed to its profile pin.
add_executable(phong_auto_shader_test tests/phong_auto_shader_test.cpp module_library/source/tools/house/phong_board.cpp
  module_library/source/tools/archive_refinement_candidates.cpp)
target_include_directories(phong_auto_shader_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(phong_auto_shader_test PRIVATE nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(phong_auto_shader_test PRIVATE cxx_std_20)
target_compile_definitions(phong_auto_shader_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME phong_auto_shader_test COMMAND phong_auto_shader_test)

# What a stopped geometry reader does to the player's picture: the Phong board and the raster row on their mirror wire.
add_executable(phong_stuck_reader_test tests/phong_stuck_reader_test.cpp module_library/source/tools/house/phong_board.cpp
  module_library/source/tools/archive_refinement_candidates.cpp)
target_include_directories(phong_stuck_reader_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(phong_stuck_reader_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(phong_stuck_reader_test PRIVATE cxx_std_20)
target_compile_definitions(phong_stuck_reader_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN STUDIO_MACHINE_ROW)
add_test(NAME phong_stuck_reader_test COMMAND phong_stuck_reader_test)

add_executable(sheet_motion_controls_test tests/sheet_motion_controls_test.cpp
  module_library/source/tools/house/board_timing_card.cpp module_library/source/tools/house/board_controls.cpp
  module_library/source/tools/house/sheet_job_memory.cpp)
target_include_directories(sheet_motion_controls_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(sheet_motion_controls_test PRIVATE nodus_tensor_core)
target_compile_features(sheet_motion_controls_test PUBLIC cxx_std_20)
target_compile_definitions(sheet_motion_controls_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME sheet_motion_controls_test COMMAND sheet_motion_controls_test)

add_executable(heavens_baseline_test tests/heavens_baseline_test.cpp
  module_library/source/tools/house/heavens_ephemeris.cpp module_library/source/tools/house/heavens_clouds.cpp)
target_include_directories(heavens_baseline_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(heavens_baseline_test PRIVATE nodus_tensor_core)
target_compile_features(heavens_baseline_test PUBLIC cxx_std_20)
target_compile_definitions(heavens_baseline_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME heavens_baseline_test COMMAND heavens_baseline_test)

add_executable(brake_output_test tests/brake_output_test.cpp
  module_library/source/tools/house/brake_wear.cpp module_library/source/tools/house/fabricator_output.cpp
  module_library/source/tools/house/unit_register.cpp)
target_include_directories(brake_output_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_features(brake_output_test PUBLIC cxx_std_20)
target_compile_definitions(brake_output_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME brake_output_test COMMAND brake_output_test)

add_executable(fabricator_job_test tests/fabricator_job_test.cpp
  module_library/source/tools/house/fabricator_job.cpp)
target_include_directories(fabricator_job_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_features(fabricator_job_test PUBLIC cxx_std_20)
target_compile_definitions(fabricator_job_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME fabricator_job_test COMMAND fabricator_job_test)

add_executable(house_power_delivery_test tests/house_power_delivery_test.cpp
  module_library/source/tools/house/house_power_core.cpp)
target_include_directories(house_power_delivery_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(house_power_delivery_test PRIVATE nodus_tensor_core)
target_compile_features(house_power_delivery_test PUBLIC cxx_std_20)
target_compile_definitions(house_power_delivery_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME house_power_delivery_test COMMAND house_power_delivery_test)

add_executable(canvas_timing_snapshot_packet_test tests/canvas_timing_snapshot_packet_test.cpp)
target_include_directories(canvas_timing_snapshot_packet_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(canvas_timing_snapshot_packet_test PUBLIC cxx_std_20)
add_test(NAME canvas_timing_snapshot_packet_test COMMAND canvas_timing_snapshot_packet_test)

# The records cabinet (module_library/source/tools/house/records_cabinet.h): its rows on a headless graph, over generated
# records: load, insert, every query, duplicate refusal, reload from the saved table.
add_executable(records_cabinet_test tests/records_cabinet_test.cpp)
target_include_directories(records_cabinet_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(records_cabinet_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(records_cabinet_test PUBLIC cxx_std_20)
target_compile_definitions(records_cabinet_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_test(NAME records_cabinet_test COMMAND records_cabinet_test ${CMAKE_BINARY_DIR}/records_cabinet_work)

# A canvas save keeps identities, cable contracts and the wires between canvases, at every depth.
add_executable(canvas_save_whole_test tests/canvas_save_whole_test.cpp)
target_include_directories(canvas_save_whole_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(canvas_save_whole_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(canvas_save_whole_test PUBLIC cxx_std_20)
target_compile_definitions(canvas_save_whole_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# A power board's latch and its BIOS procedure (module_library/source/tools/power_latch.cpp).
# The saved house loaded in a fresh process, as the shell loads it, and walked (tools/house_load/house_load.cpp).
add_executable(nodus_house_load ${CMAKE_CURRENT_SOURCE_DIR}/tools/house_load/house_load.cpp)
target_include_directories(nodus_house_load PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(nodus_house_load PRIVATE nodus_headless nodus_tensor_core canvas_tables_static)
target_compile_features(nodus_house_load PUBLIC cxx_std_20)
add_executable(house_retain_fields_test tests/house_retain_fields_test.cpp)
target_include_directories(house_retain_fields_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(house_retain_fields_test PRIVATE nodus_headless)
target_compile_features(house_retain_fields_test PRIVATE cxx_std_20)
add_dependencies(house_retain_fields_test nodus_house_load power_latch)
add_test(NAME house_retain_fields_test COMMAND house_retain_fields_test $<TARGET_FILE:nodus_house_load> ${CMAKE_CURRENT_BINARY_DIR}/retain-fields-fixture $<TARGET_FILE:power_latch>)
# The house, laid once with Nodus's building calls and saved as a canvas (tools/house_build/house_build.h).
file(GLOB NODUS_HOUSE_BUILD_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tools/house_build/*.cpp)
add_executable(nodus_still_save ${CMAKE_CURRENT_SOURCE_DIR}/tools/still_save/still_save.cpp)
target_compile_features(nodus_still_save PRIVATE cxx_std_20)
add_executable(nodus_house_build ${NODUS_HOUSE_BUILD_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/headless/machine_table.cpp
  module_library/source/tools/house/walk_world.cpp)
add_dependencies(nodus_house_build nodus_row_build)
target_include_directories(nodus_house_build PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(nodus_house_build PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_definitions(nodus_house_build PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
target_compile_features(nodus_house_build PUBLIC cxx_std_20)

add_executable(power_latch_test tests/power_latch_test.cpp)
target_include_directories(power_latch_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(power_latch_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(power_latch_test PUBLIC cxx_std_20)
target_compile_definitions(power_latch_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

add_executable(ring_clock_test tests/ring_clock_test.cpp)
target_include_directories(ring_clock_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ring_clock_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(ring_clock_test PUBLIC cxx_std_20)
target_compile_definitions(ring_clock_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# A machine asks its rack over the ring: ring card to the rack's ring controller to the canvas hook port.
add_executable(ring_controller_test tests/ring_controller_test.cpp)
target_include_directories(ring_controller_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ring_controller_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(ring_controller_test PUBLIC cxx_std_20)
target_compile_definitions(ring_controller_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# Taps inside one table and Input ports' empty settings (include/port_empty.h): forward and backward taps, zero, skip,
# hold, wait, saving, and a cable contract's "empty". Run it with a work folder.
add_executable(stack_tap_test tests/stack_tap_test.cpp)
target_include_directories(stack_tap_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(stack_tap_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(stack_tap_test PUBLIC cxx_std_20)
target_compile_definitions(stack_tap_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# Row addressing on a table's stack (include/stack_address.h): routing, broadcast, unclaimed, identity, saving,
# packed crossing, and the cost of the mode profiled. Run it with a work folder.
add_executable(stack_address_test tests/stack_address_test.cpp)
target_include_directories(stack_address_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(stack_address_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(stack_address_test PUBLIC cxx_std_20)
target_compile_definitions(stack_address_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# A whole stack as one value (include/stack_pack.h): mixed stacks pack and unpack whole; two tables joined by one tensor
# edge, stack_pack above the sender's Output row and stack_unpack below the receiver's Input row. Run it with a work folder.
add_executable(stack_pack_test tests/stack_pack_test.cpp)
target_include_directories(stack_pack_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(stack_pack_test PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(stack_pack_test PUBLIC cxx_std_20)
target_compile_definitions(stack_pack_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)

# Logical flow rows (ToolFlow: loop with its phi, if/else with its merge, switch, break, continue) in one stateful table.
# Its rows are built from module_library sources at run time. Run it with a work folder.
add_executable(flow_rows_test tests/flow_rows_test.cpp)
target_include_directories(flow_rows_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(flow_rows_test PRIVATE nodus_headless)
target_compile_definitions(flow_rows_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
target_compile_features(flow_rows_test PUBLIC cxx_std_20)

# A table of flow rows and row tools, run as rows and as one row compiled from it (tools/compile_row_table.py).
add_executable(compiled_table_test tests/compiled_table_test.cpp src/headless/nodus_headless_abi.cpp)
target_include_directories(compiled_table_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(compiled_table_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(compiled_table_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(compiled_table_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(compiled_table_test PRIVATE ${NODUS_NET_LIBS})
endif()

add_executable(frame_compression_pipeline_test tests/frame_compression_pipeline_test.cpp)
target_include_directories(frame_compression_pipeline_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(frame_compression_pipeline_test PRIVATE canvas_tables_static nodus_tensor_core)
target_compile_features(frame_compression_pipeline_test PUBLIC cxx_std_20)
# Native Radio: one headless table containing its ordered capture/fftfree and
# UDP rows, executed by the independent Free table worker.
add_executable(nodus_radio tools/nodus_radio.cpp)
target_include_directories(nodus_radio PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(nodus_radio PRIVATE nodus_headless)
target_compile_features(nodus_radio PRIVATE cxx_std_20)

add_executable(nodus_audio_codec tools/nodus_audio_codec.cpp)
target_include_directories(nodus_audio_codec PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nodus_audio_codec PRIVATE canvas_tables_static nodus_tensor_core)
target_compile_features(nodus_audio_codec PRIVATE cxx_std_20)

add_executable(nodus_pcm_playback tools/nodus_pcm_playback.cpp)
target_include_directories(nodus_pcm_playback PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(nodus_pcm_playback PRIVATE nodus_headless)
target_compile_features(nodus_pcm_playback PRIVATE cxx_std_20)

# Loads a real bridge-generated canvas (turing's nodus_canvas_kpn.py output)
# headlessly, validates its computed output against an independent Python
# oracle, and benchmarks steady-state per-sample throughput against NumPy.
add_executable(nodus_headless_validate tools/nodus_headless_validate.cpp)
target_include_directories(nodus_headless_validate PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nodus_headless_validate PRIVATE nodus_headless)
target_compile_features(nodus_headless_validate PUBLIC cxx_std_20)

# Demo: compile relational geometry into kpath outlines and rasterize a composed scene to PNG.
add_executable(kpath_relgeo_scene_demo tools/kpath_relgeo_scene_demo.cpp)
target_include_directories(kpath_relgeo_scene_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kpath_relgeo_scene_demo PRIVATE canvas_tables_static)
target_compile_features(kpath_relgeo_scene_demo PUBLIC cxx_std_20)

# Demo: tensor-backed rasterization with live SDL3 output.
add_executable(kpath_raster_tensor_demo tools/kpath_raster_tensor_demo.cpp)
target_include_directories(kpath_raster_tensor_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kpath_raster_tensor_demo PRIVATE canvas_tables_static)
if(TARGET SDL3::SDL3)
  target_link_libraries(kpath_raster_tensor_demo PRIVATE SDL3::SDL3)
else()
  message(FATAL_ERROR "SDL3 is required for kpath_raster_tensor_demo.")
endif()
target_compile_features(kpath_raster_tensor_demo PUBLIC cxx_std_20)

find_package(OpenGL REQUIRED)

# frontend_shell is built with or without Torch: only its device probe uses Torch (gated on NODUS_ENABLE_TORCH).
if(TRUE)
  # The native Nodus host (docs/NODUS_NATIVE_HOST_PLAN_2026-11-23.md): the headless ABI's own sources are compiled
  # into this image, so the host loads and saves every canvas-file record and attaches cron, compile hosts and links
  # exactly as the headless library does, on the one copy of the engine below.
  add_executable(frontend_shell tools/frontend_shell.cpp ${NODUS_HEADLESS_SOURCES})
  if(COMMAND nodus_link_regex)
    nodus_link_regex(frontend_shell)
  endif()
  nodus_fast_gl(frontend_shell)
  target_include_directories(frontend_shell PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_definitions(frontend_shell PRIVATE NODUS_HEADLESS_STATIC=1 NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
  if(NODUS_MESH_CRYPTO)
    target_compile_definitions(frontend_shell PRIVATE NODUS_MESH_CRYPTO=1)
    target_link_libraries(frontend_shell PRIVATE ${NODUS_MESH_CRYPTO_LIBS})
  endif()
  # One image only: the static canvas library carries the tool registry and the
  # contract-port runtime; linking the DLL beside it duplicated every gp_canvas_* symbol.
  target_link_libraries(frontend_shell PRIVATE
    canvas_tables_static
    nodus_runtime
    OpenGL::GL
    ${NODUS_LINK_LIBS}
  )
  # As for nodus_headless: keep the self-registering exec rows the static library would otherwise leave out.
  if(WIN32)
    target_link_options(frontend_shell PRIVATE "/INCLUDE:nodus_exec_row_source")
  elseif(APPLE)
    target_link_options(frontend_shell PRIVATE "LINKER:-u,_nodus_exec_row_source")
  else()
    target_link_options(frontend_shell PRIVATE "LINKER:--undefined=nodus_exec_row_source")
  endif()
  if(NODUS_ENABLE_TORCH)
    target_link_libraries(frontend_shell PRIVATE Torch::Torch)
  endif()
  if(WIN32)
    # contract ports hosted by the GUI canvas: loopback listener + socket adapters
    target_link_libraries(frontend_shell PRIVATE ${NODUS_NET_LIBS})
  endif()
  if(NODUS_ENABLE_TORCH AND TARGET nodus_torch_includes)
    target_link_libraries(frontend_shell PRIVATE nodus_torch_includes)
  endif()
  if(TARGET SDL3::SDL3)
    target_link_libraries(frontend_shell PRIVATE SDL3::SDL3)
  else()
    message(FATAL_ERROR "SDL3 is required (SDL2 support removed). Please install SDL3 or enable network fetch to fetch it.")
  endif()
  target_compile_features(frontend_shell PUBLIC cxx_std_20)   # the headless sources it compiles need C++20

  if(TARGET SDL3::SDL3)
    add_custom_command(TARGET frontend_shell POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:SDL3::SDL3>"
        "$<TARGET_FILE_DIR:frontend_shell>/$<TARGET_FILE_NAME:SDL3::SDL3>"
      COMMENT "Copy SDL3 runtime DLL beside frontend_shell"
      VERBATIM
    )
  else()
    message(FATAL_ERROR "SDL3 runtime target not available to copy DLL. Ensure SDL3 is found/built.")
  endif()

  if(NODUS_ENABLE_TORCH AND DEFINED Torch_DIR)
    get_filename_component(_TorchInstallPrefix "${Torch_DIR}/../../.." ABSOLUTE)
    set(_TorchDllDir "${_TorchInstallPrefix}/lib")
    if(EXISTS "${_TorchDllDir}")
      file(GLOB _TorchDlls "${_TorchDllDir}/*.dll")
      foreach(_TorchDll IN LISTS _TorchDlls)
        get_filename_component(_TorchDllName "${_TorchDll}" NAME)
        add_custom_command(TARGET frontend_shell POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${_TorchDll}"
            "$<TARGET_FILE_DIR:frontend_shell>/${_TorchDllName}"
          COMMENT "Copy ${_TorchDllName} beside frontend_shell"
          VERBATIM
        )
      endforeach()
    endif()
  endif()
endif()

find_package(Eigen3 REQUIRED)
find_package(PNG CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)   # vcpkg installs harfbuzzConfig.cmake: lower case (Windows' case-insensitive files hid it)
        # vcpkg provides a lowercase harfbuzz target; alias the canonical HarfBuzz::HarfBuzz name for compatibility.
        if(TARGET harfbuzz AND NOT TARGET HarfBuzz::HarfBuzz)
          add_library(HarfBuzz::HarfBuzz ALIAS harfbuzz)
        endif()
# vcpkg currently publishes the imported target harfbuzz (lower-case); alias HarfBuzz::HarfBuzz to that target.
if(TARGET harfbuzz AND NOT TARGET HarfBuzz::HarfBuzz)
  add_library(HarfBuzz::HarfBuzz ALIAS harfbuzz)
endif()

target_include_directories(canvas_tables PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(canvas_tables PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(canvas_tables PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# contract_negotiator_registry.cpp / contract_port_canvas.cpp (src glob) hold a
# ContractNegotiator whose standalone FIFO is the nodus_edge_runtime ABI.
target_link_libraries(canvas_tables PUBLIC nodus_runtime)
target_link_libraries(canvas_tables PUBLIC ${NODUS_LINK_LIBS})  # contract_listener.h / contract_socket.h, nodus_link.h, nodus_link_wss.h (the platform's set)
target_link_libraries(canvas_tables PUBLIC Eigen3::Eigen PNG::PNG Freetype::Freetype HarfBuzz::HarfBuzz)
if(NODUS_ENABLE_TORCH AND TARGET Torch::Torch)
  target_link_libraries(canvas_tables PUBLIC Torch::Torch)
endif()
if(NODUS_ENABLE_TORCH AND TARGET nodus_persisted_torch_includes)
  target_link_libraries(canvas_tables PUBLIC nodus_persisted_torch_includes)
endif()
if(NODUS_ENABLE_TORCH AND TARGET nodus_torch_includes)
  target_link_libraries(canvas_tables PUBLIC nodus_torch_includes)
endif()
if(TARGET SDL3::SDL3)
  target_include_directories(canvas_tables PUBLIC $<TARGET_PROPERTY:SDL3::SDL3,INTERFACE_INCLUDE_DIRECTORIES>)
else()
  message(FATAL_ERROR "SDL3 not available; SDL2 support removed. Install SDL3 or enable network fetch.")
endif()

target_compile_features(canvas_tables PUBLIC cxx_std_20)
target_compile_definitions(canvas_tables PUBLIC
  NODUS_ENABLE_TORCH=$<IF:$<BOOL:${NODUS_ENABLE_TORCH}>,1,0>
  NODUS_DEBUG_PLUGIN_DEPLOY=$<IF:$<BOOL:${NODUS_DEBUG_PLUGIN_DEPLOY}>,1,0>
  NODUS_DEBUG_MOUSE_LISTENER=$<IF:$<BOOL:${NODUS_DEBUG_MOUSE_LISTENER}>,1,0>
  NODUS_DEBUG_SERIALIZE=$<IF:$<BOOL:${NODUS_DEBUG_SERIALIZE}>,1,0>
)

target_include_directories(canvas_tables_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(canvas_tables_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(canvas_tables_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# contract_negotiator_registry.cpp / contract_port_canvas.cpp (src glob) hold a
# ContractNegotiator whose standalone FIFO is the nodus_edge_runtime ABI.
target_link_libraries(canvas_tables_static PUBLIC nodus_runtime)
target_link_libraries(canvas_tables_static PUBLIC ${NODUS_LINK_LIBS})  # contract_listener.h / contract_socket.h, nodus_link.h, nodus_link_wss.h (the platform's set)
target_link_libraries(canvas_tables_static PUBLIC Eigen3::Eigen PNG::PNG Freetype::Freetype HarfBuzz::HarfBuzz)
if(NODUS_ENABLE_TORCH AND TARGET Torch::Torch)
  target_link_libraries(canvas_tables_static PUBLIC Torch::Torch)
  if(MSVC AND TARGET c10 AND TARGET torch_cpu)
    # Runtime row builds link the canvas archive by filename, without its CMake interface.
    set_property(SOURCE src/plugin_manager.cpp APPEND PROPERTY COMPILE_DEFINITIONS
      "NODUS_ROW_LIBTORCH_C10=\"$<TARGET_LINKER_FILE:c10>\""
      "NODUS_ROW_LIBTORCH_CPU=\"$<TARGET_LINKER_FILE:torch_cpu>\"")
  endif()
endif()
if(NODUS_ENABLE_TORCH AND TARGET nodus_persisted_torch_includes)
  target_link_libraries(canvas_tables_static PUBLIC nodus_persisted_torch_includes)
endif()
if(NODUS_ENABLE_TORCH AND TARGET nodus_torch_includes)
  target_link_libraries(canvas_tables_static PUBLIC nodus_torch_includes)
endif()
if(TARGET SDL3::SDL3)
  target_include_directories(canvas_tables_static PUBLIC $<TARGET_PROPERTY:SDL3::SDL3,INTERFACE_INCLUDE_DIRECTORIES>)
endif()
target_compile_features(canvas_tables_static PUBLIC cxx_std_20)
target_compile_definitions(canvas_tables_static PUBLIC
  NODUS_ENABLE_TORCH=$<IF:$<BOOL:${NODUS_ENABLE_TORCH}>,1,0>
  NODUS_DEBUG_PLUGIN_DEPLOY=$<IF:$<BOOL:${NODUS_DEBUG_PLUGIN_DEPLOY}>,1,0>
  NODUS_DEBUG_MOUSE_LISTENER=$<IF:$<BOOL:${NODUS_DEBUG_MOUSE_LISTENER}>,1,0>
  NODUS_DEBUG_SERIALIZE=$<IF:$<BOOL:${NODUS_DEBUG_SERIALIZE}>,1,0>
)

if(WIN32)
  set_target_properties(canvas_tables PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF)
  target_link_options(canvas_tables PRIVATE "/DEF:${CMAKE_CURRENT_SOURCE_DIR}/cmake/canvas_tables.def")
endif()

# Make prepare_dev_bundle depend on the main library so DLLs exist.
if(NOT NODUS_DEPS_ONLY)
  add_dependencies(prepare_dev_bundle canvas_tables)
else()
  message(STATUS "prepare_dev_bundle will not depend on canvas_tables because NODUS_DEPS_ONLY=ON")
endif()

enable_testing()
if(TARGET re)
  add_executable(regex_row_test tests/regex_row_test.cpp module_library/source/tools/re.cpp)
  target_link_libraries(regex_row_test PRIVATE nodus_headless canvas_tables_static)
  target_compile_definitions(regex_row_test PRIVATE NOMINMAX)
  add_test(NAME regex_row_test COMMAND regex_row_test)
endif()

# Python interpreter for tests/tools.
if(NODUS_PYTHON_EXECUTABLE)
  set(Python3_EXECUTABLE "${NODUS_PYTHON_EXECUTABLE}" CACHE FILEPATH "Python3 interpreter" FORCE)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter Development)

# Optional-language row execution stays behind the ordinary plugin/tool ABI.
# This shared support library owns CPython interaction; generated row plugins
# link it and remain normal ITool sources/binaries discoverable by the existing
# module-library mechanism.
add_library(nodus_python_row SHARED
  src/python_row_tool.cpp
)
target_include_directories(nodus_python_row PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_definitions(nodus_python_row PRIVATE NODUS_PYTHON_ROW_BUILD=1)
target_compile_features(nodus_python_row PUBLIC cxx_std_20)
target_link_libraries(nodus_python_row PRIVATE Python3::Python nodus_tensor_core)
set_target_properties(nodus_python_row PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_link_libraries(canvas_tables PRIVATE nodus_python_row)
target_link_libraries(canvas_tables_static PUBLIC nodus_python_row)

# Unit tests
# Native development-service host reuses the same graph, tools and FIFO.
add_library(nodus_contract_service SHARED
  src/headless/contract_service_host.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(nodus_contract_service PRIVATE NODUS_HEADLESS_BUILD=1)
target_link_libraries(nodus_contract_service PRIVATE canvas_tables_static nodus_runtime)
if(WIN32)
  target_link_libraries(nodus_contract_service PRIVATE ${NODUS_NET_LIBS})
endif()
# The volunteer cycle end to end (case a11b5c9b1be74c9b9fb684790f7fd5a3): its session and its headless graph share
# one registry image, as the socket graph qualification below does.
#   test_volunteer_cycle <glslangValidator> <nodus root> <module library root> <work dir>
add_executable(test_volunteer_cycle tests/volunteer_cycle_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(test_volunteer_cycle PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(test_volunteer_cycle PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(test_volunteer_cycle PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(test_volunteer_cycle PRIVATE ${NODUS_NET_LIBS})
endif()
# The cycle across the Nodus link: the library on this host, the work on a volunteer child process.
#   test_volunteer_cycle_link run <glslangValidator> <nodus root> <module library root> <work dir>
add_executable(test_volunteer_cycle_link tests/volunteer_cycle_link_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(test_volunteer_cycle_link PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(test_volunteer_cycle_link PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(test_volunteer_cycle_link PRIVATE cxx_std_20)
# NODUS_LINK_LIBS is the platform's set (WinHTTP/bcrypt on Windows, OpenSSL on Linux): the link signs tickets everywhere.
target_link_libraries(test_volunteer_cycle_link PRIVATE ${NODUS_LINK_LIBS})
# A Turing law product as a stateful CPU law row in one headless canvas: feed write -> law -> feed read on FIFOs, its
# state carried in the tensor state library between packets (include/cpu_fabric_dispatch_tool.h, law_feed_tools.h).
#   test_law_row_canvas <manifest> <inputs.f64> <expected.f64> <steps per packet> <nodus root> <module library root>
#                       <row build root> [tolerance]
# A machine as one stateful table: feed write, the CPU law row and feed read sharing the table's object.
#   machine_table_test <machine table> <inputs.f64> <expected.f64> [values] [tolerance]  (turing tools/build_machine_table.py)
add_executable(machine_table_test tests/machine_table_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(machine_table_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")  # a `tool` stage is adopted: its wrapper built against this tree
target_link_libraries(machine_table_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(machine_table_test PRIVATE cxx_std_20)
# A socketed machine table keeps its contacts and cables as a chip is fitted and removed.
add_executable(machine_socket_test tests/machine_socket_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(machine_socket_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(machine_socket_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(machine_socket_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(machine_socket_test PRIVATE ${NODUS_NET_LIBS})
endif()
add_test(NAME machine_socket_test COMMAND machine_socket_test)
if(WIN32)
  target_link_libraries(machine_table_test PRIVATE ${NODUS_NET_LIBS})
endif()

# A whole machine bench: every machine one stateful table, every cable a lossless edge between two tables, compared
# with the web's bench run (turing tools/build_machine_bench.py).
#   machine_bench_test <bench> <reference dir> <frames> [--mode=...] [--ahead=K] [--medium=<placement>/<field>,...]
add_executable(machine_bench_test tests/machine_bench_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(machine_bench_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")  # a `tool` stage is adopted: its wrapper built against this tree
target_link_libraries(machine_bench_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(machine_bench_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(machine_bench_test PRIVATE ${NODUS_NET_LIBS})
endif()

# A seeded machine bench (a cable into a delayed input) runs in Free only: add_machine_bench refuses it in any other
# exec mode, before it changes the graph.
#   machine_bench_seed_mode_test   (no arguments)
add_executable(machine_bench_seed_mode_test tests/machine_bench_seed_mode_test.cpp src/headless/nodus_headless_abi.cpp
               src/headless/machine_table.cpp)
target_compile_definitions(machine_bench_seed_mode_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(machine_bench_seed_mode_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(machine_bench_seed_mode_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(machine_bench_seed_mode_test PRIVATE ${NODUS_NET_LIBS})
endif()

# A stateful table: a table given a representative class holds one object whose fields its rows share
# (include/table_object.h).
add_executable(table_object_test tests/table_object_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(table_object_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(table_object_test PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(table_object_test PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(table_object_test PRIVATE ${NODUS_NET_LIBS})
endif()
add_test(NAME table_object_test COMMAND table_object_test)

add_executable(test_law_row_canvas tests/law_row_canvas_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(test_law_row_canvas PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(test_law_row_canvas PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(test_law_row_canvas PRIVATE cxx_std_20)
if(WIN32)
  target_link_libraries(test_law_row_canvas PRIVATE ${NODUS_NET_LIBS})
endif()

# Socket qualification uses the same native registry image as its headless graph.
add_executable(contract_socket_test tests/contract_socket_graph_test.cpp)
target_link_libraries(contract_socket_test PRIVATE canvas_tables_static nodus_runtime)
add_executable(contract_socket_graph_test
  tests/contract_socket_graph_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(contract_socket_graph_test PRIVATE
  NODUS_HEADLESS_BUILD=1 CONTRACT_SOCKET_GRAPH_TEST=1)
target_link_libraries(contract_socket_graph_test PRIVATE canvas_tables_static nodus_runtime)
if(WIN32)
  target_link_libraries(contract_socket_test PRIVATE ${NODUS_NET_LIBS})
  target_link_libraries(contract_socket_graph_test PRIVATE ${NODUS_NET_LIBS})
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/contract-loopback-isolated")
foreach(_contract_target contract_socket_test contract_socket_graph_test)
  add_test(NAME ${_contract_target} COMMAND ${_contract_target})
  set_tests_properties(${_contract_target} PROPERTIES TIMEOUT 30
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/contract-loopback-isolated")
endforeach()

# Native domain mailman: existing tool registry + existing lossless FIFO ABI.
add_executable(contract_negotiator_test tests/contract_negotiator_test.cpp)
target_link_libraries(contract_negotiator_test PRIVATE canvas_tables_static nodus_runtime)
add_test(NAME contract_negotiator_test COMMAND contract_negotiator_test)
set_tests_properties(contract_negotiator_test PROPERTIES TIMEOUT 30)

# Turing compile host (include/turing_compile_host_tool.h): one-at-a-time,
# non-blocking compile peer, exercised with a stub compiler driver.
add_executable(turing_compile_host_test tests/turing_compile_host_test.cpp)
target_link_libraries(turing_compile_host_test PRIVATE canvas_tables_static nodus_runtime)
if(WIN32)
  target_link_libraries(turing_compile_host_test PRIVATE ${NODUS_NET_LIBS})
endif()
add_test(NAME turing_compile_host_test COMMAND turing_compile_host_test)
set_tests_properties(turing_compile_host_test PROPERTIES TIMEOUT 60)

# The same host attached through the headless ABI (abi.cpp compiled in so the test
# can reach the process-owned negotiator); no Turing compile runs.
add_executable(turing_compile_host_abi_test
  tests/turing_compile_host_abi_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(turing_compile_host_abi_test PRIVATE NODUS_HEADLESS_BUILD=1)
target_include_directories(turing_compile_host_abi_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(turing_compile_host_abi_test PRIVATE canvas_tables_static nodus_runtime)
if(WIN32)
  target_link_libraries(turing_compile_host_abi_test PRIVATE ${NODUS_NET_LIBS})
endif()
add_test(NAME turing_compile_host_abi_test COMMAND turing_compile_host_abi_test)
set_tests_properties(turing_compile_host_abi_test PROPERTIES TIMEOUT 60)

# Cron schedule core (include/cron_schedule.h): pure, header-only, no runtime dependencies.
add_executable(cron_schedule_test tests/cron_schedule_test.cpp)
target_include_directories(cron_schedule_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_test(NAME cron_schedule_test COMMAND cron_schedule_test)
set_tests_properties(cron_schedule_test PROPERTIES TIMEOUT 30)

# Cron tool (include/cron_tool.h): a negotiator ENGINE that asks for due work and reasons
# about missed runs; exercised against the real ContractNegotiator with a fake host and clock.
add_executable(cron_tool_test tests/cron_tool_test.cpp)
target_link_libraries(cron_tool_test PRIVATE canvas_tables_static nodus_runtime)
add_test(NAME cron_tool_test COMMAND cron_tool_test)
set_tests_properties(cron_tool_test PROPERTIES TIMEOUT 30)

# Engine-side socket protocol and loopback listener (include/contract_socket.h,
# include/contract_listener.h): a real 127.0.0.1 round trip, no graph.
add_executable(contract_engine_socket_test tests/contract_engine_socket_test.cpp)
target_link_libraries(contract_engine_socket_test PRIVATE canvas_tables_static nodus_runtime)
if(WIN32)
  target_link_libraries(contract_engine_socket_test PRIVATE ${NODUS_NET_LIBS})
endif()
add_test(NAME contract_engine_socket_test COMMAND contract_engine_socket_test)
set_tests_properties(contract_engine_socket_test PROPERTIES TIMEOUT 30)
if(WIN32)
  # The contract test executables load Torch through canvas_tables_static; without
  # these directories on PATH Windows raises a missing-DLL dialog and ctest times out.
  foreach(_contract_exe contract_socket_test contract_socket_graph_test contract_negotiator_test contract_engine_socket_test turing_compile_host_test turing_compile_host_abi_test)
    set_tests_properties(${_contract_exe} PROPERTIES
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:${_contract_exe}>\;${TORCH_INSTALL_PREFIX}/lib"
    )
  endforeach()
endif()

add_executable(test_thread_manager
  tests/thread_manager_test.cpp
)
target_link_libraries(test_thread_manager PRIVATE canvas_tables_static)
add_test(NAME thread_manager_test COMMAND test_thread_manager)
set_tests_properties(thread_manager_test PROPERTIES TIMEOUT 30)

# Actual ThreadManager/GraphRuntime row execution with native CPU table FIFOs.
# No graphics context, shader compilation, rendering, or device dispatch.
add_executable(test_thread_manager_affinity tests/thread_manager_affinity_test.cpp)
target_link_libraries(test_thread_manager_affinity PRIVATE canvas_tables_static)
target_compile_features(test_thread_manager_affinity PRIVATE cxx_std_20)
add_test(NAME thread_manager_affinity_test COMMAND test_thread_manager_affinity)
add_executable(kept_threads_test tests/kept_threads_test.cpp)
target_include_directories(kept_threads_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(kept_threads_test PRIVATE cxx_std_20)
add_test(NAME kept_threads_test COMMAND kept_threads_test)
add_executable(test_thread_manager_free tests/thread_manager_free_test.cpp)
target_link_libraries(test_thread_manager_free PRIVATE canvas_tables_static)
target_compile_features(test_thread_manager_free PRIVATE cxx_std_20)
add_test(NAME thread_manager_free_test COMMAND test_thread_manager_free)
add_executable(edge_fifo_concurrent_backpressure_test tests/edge_fifo_concurrent_backpressure_test.cpp)
target_link_libraries(edge_fifo_concurrent_backpressure_test PRIVATE canvas_tables_static)
target_compile_features(edge_fifo_concurrent_backpressure_test PRIVATE cxx_std_20)
add_test(NAME edge_fifo_concurrent_backpressure_test COMMAND edge_fifo_concurrent_backpressure_test)
add_executable(fftfree_tool_test tests/fftfree_tool_test.cpp)
target_link_libraries(fftfree_tool_test PRIVATE canvas_tables_static)
target_compile_features(fftfree_tool_test PRIVATE cxx_std_20)
set(NODUS_FFTFREE_TEST_DLL "" CACHE FILEPATH "fft_cffi library for the fftfree row test")
if(NODUS_FFTFREE_TEST_DLL)
  add_test(NAME fftfree_tool_test COMMAND fftfree_tool_test "${NODUS_FFTFREE_TEST_DLL}")
endif()
add_executable(wave_t4_state_tool_test tests/wave_t4_state_tool_test.cpp)
target_link_libraries(wave_t4_state_tool_test PRIVATE canvas_tables_static)
target_compile_features(wave_t4_state_tool_test PRIVATE cxx_std_20)
set(NODUS_WAVE_T4_TEST_DLL "" CACHE FILEPATH "Spectral wave_t4 library for the arena row test")
if(NODUS_WAVE_T4_TEST_DLL)
  add_test(NAME wave_t4_state_tool_test COMMAND wave_t4_state_tool_test "${NODUS_WAVE_T4_TEST_DLL}")
endif()
set_tests_properties(edge_fifo_concurrent_backpressure_test PROPERTIES TIMEOUT 15)
set_tests_properties(thread_manager_free_test PROPERTIES TIMEOUT 30 LABELS "cpu;scheduler")
set_tests_properties(thread_manager_affinity_test PROPERTIES TIMEOUT 30 LABELS "cpu;scheduler")
if(WIN32)
  set_tests_properties(thread_manager_test thread_manager_affinity_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:test_thread_manager>\;${TORCH_INSTALL_PREFIX}/lib"
  )
endif()

add_executable(test_frame_serialization
  tests/frame_serialization_test.cpp
)
target_link_libraries(test_frame_serialization PRIVATE canvas_tables_static)
add_test(NAME frame_serialization_test COMMAND test_frame_serialization)

add_executable(nodus_headless_runtime_test
  tests/nodus_headless_runtime_test.cpp
)
target_include_directories(nodus_headless_runtime_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nodus_headless_runtime_test PRIVATE nodus_headless)
# the link tests sign tickets (nodus_link.h, nodus_link_wss.h); NODUS_LINK_LIBS is the platform's set
target_link_libraries(nodus_headless_runtime_test PRIVATE ${NODUS_LINK_LIBS})
target_compile_features(nodus_headless_runtime_test PUBLIC cxx_std_20)
add_test(NAME nodus_headless_runtime_test COMMAND nodus_headless_runtime_test)

# Meta edges listen: a meta group over an edge is fed by the real scheduler, saved and loaded, and heard by edge_introspect.
add_executable(meta_edge_headless_test tests/meta_edge_headless_test.cpp)
target_include_directories(meta_edge_headless_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(meta_edge_headless_test PRIVATE nodus_headless canvas_tables)
if(WIN32)
  target_link_libraries(meta_edge_headless_test PRIVATE ${NODUS_LINK_LIBS})
endif()
target_compile_features(meta_edge_headless_test PUBLIC cxx_std_20)
target_compile_definitions(meta_edge_headless_test PRIVATE NOMINMAX)
add_test(NAME meta_edge_headless_test COMMAND meta_edge_headless_test)
set_tests_properties(meta_edge_headless_test PROPERTIES TIMEOUT 60)
set_tests_properties(nodus_headless_runtime_test PROPERTIES TIMEOUT 30)

# Python smoke test: exercises nodus_headless via the ctypes bridge
# (nodus_headless_bridge.py), the same way an external process would.
# NODUS_HEADLESS_TEST_DLL points the bridge at the freshly-built DLL instead
# of relying on default search-path discovery.
add_test(NAME nodus_headless_bridge_smoke
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/nodus_headless_bridge_smoke.py"
)
set_tests_properties(nodus_headless_bridge_smoke PROPERTIES
  ENVIRONMENT "NODUS_HEADLESS_TEST_DLL=$<TARGET_FILE:nodus_headless>"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_headless>\;${TORCH_INSTALL_PREFIX}/lib"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS nodus_headless_runtime_test
)
add_test(NAME nodus_python_graph_test
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/nodus_python_graph_test.py"
)
add_test(NAME turing_nodus_graph_crossing_test
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/turing_nodus_graph_crossing_test.py"
)
add_test(NAME turing_nodus_runtime_shape_crossing_test
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/turing_nodus_runtime_shape_crossing_test.py"
)
add_test(NAME turing_row_tool_compiler_test
  COMMAND ${Python3_EXECUTABLE} -m pytest -q
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_turing_row_tool_compiler.py"
)
set_tests_properties(turing_row_tool_compiler_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_test(NAME turing_shader_artifact_test
  COMMAND ${Python3_EXECUTABLE} -m pytest -q
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_turing_shader_artifact.py"
)
set_tests_properties(turing_shader_artifact_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_test(NAME turing_spirv_product_test
  COMMAND ${Python3_EXECUTABLE} -m pytest -q
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_turing_spirv_product.py"
)
set_tests_properties(turing_spirv_product_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_test(NAME turing_nodus_spirv_crossing_test
  COMMAND ${Python3_EXECUTABLE}
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/turing_nodus_spirv_crossing_test.py"
)
set_tests_properties(turing_nodus_spirv_crossing_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_executable(spirv_translation_stage_test
  tests/spirv_translation_stage_test.cpp
)
target_link_libraries(spirv_translation_stage_test PRIVATE nodus_tensor_core)
target_compile_features(spirv_translation_stage_test PRIVATE cxx_std_20)
add_test(NAME spirv_translation_stage_test COMMAND spirv_translation_stage_test)
add_executable(python_row_tool_test
  tests/python_row_tool_test.cpp
)
target_link_libraries(python_row_tool_test PRIVATE nodus_python_row nodus_tensor_core)
target_compile_features(python_row_tool_test PRIVATE cxx_std_20)
add_test(NAME python_row_tool_test COMMAND python_row_tool_test)
if(WIN32)
  set_tests_properties(python_row_tool_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_python_row>"
  )
endif()
add_executable(python_row_plugin_integration_test
  tests/python_row_plugin_integration_test.cpp
)
target_link_libraries(python_row_plugin_integration_test PRIVATE
  canvas_tables_static
  nodus_python_row
)
target_compile_definitions(python_row_plugin_integration_test PRIVATE
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
)
target_compile_features(python_row_plugin_integration_test PRIVATE cxx_std_20)
add_test(NAME python_row_plugin_integration_test
  COMMAND python_row_plugin_integration_test
)
if(WIN32)
  set_tests_properties(python_row_plugin_integration_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_python_row>"
  )
endif()
add_executable(python_row_results_test tests/python_row_results_test.cpp)
target_link_libraries(python_row_results_test PRIVATE canvas_tables_static nodus_python_row)
target_compile_definitions(python_row_results_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(python_row_results_test PRIVATE cxx_std_20)
add_test(NAME python_row_results_test COMMAND python_row_results_test)
if(WIN32)
  set_tests_properties(python_row_results_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_python_row>"
  )
endif()
add_executable(python_row_workflow_test
  tests/python_row_workflow_test.cpp
)
target_link_libraries(python_row_workflow_test PRIVATE
  canvas_tables_static
  nodus_python_row
)
target_compile_definitions(python_row_workflow_test PRIVATE
  NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
  TURING_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../turing"
  PYTHON_EXECUTABLE="${Python3_EXECUTABLE}"
)
target_compile_features(python_row_workflow_test PRIVATE cxx_std_20)
add_test(NAME python_row_workflow_test COMMAND python_row_workflow_test)
if(WIN32)
  set_tests_properties(python_row_workflow_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_python_row>"
  )
endif()
set_tests_properties(nodus_python_graph_test PROPERTIES
  ENVIRONMENT "NODUS_HEADLESS_TEST_DLL=$<TARGET_FILE:nodus_headless>"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_headless>\;${TORCH_INSTALL_PREFIX}/lib"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS nodus_headless_runtime_test
)
set_tests_properties(nodus_headless_runtime_test PROPERTIES
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_headless>\;${TORCH_INSTALL_PREFIX}/lib"
)

add_executable(test_edge_backend_coordination
  tests/edge_backend_coordination_test.cpp
)
target_link_libraries(test_edge_backend_coordination PRIVATE canvas_tables_static)
add_test(NAME edge_backend_coordination_test COMMAND test_edge_backend_coordination)

add_executable(test_edge_tensor_fifo_peek
  tests/edge_tensor_fifo_peek_test.cpp
)
target_link_libraries(test_edge_tensor_fifo_peek PRIVATE canvas_tables_static)
add_test(NAME edge_tensor_fifo_peek_test COMMAND test_edge_tensor_fifo_peek)

add_executable(test_meta_edge_snapshot_wrapper
  tests/meta_edge_snapshot_wrapper_test.cpp
)
target_link_libraries(test_meta_edge_snapshot_wrapper PRIVATE canvas_tables_static)
add_test(NAME meta_edge_snapshot_wrapper_test COMMAND test_meta_edge_snapshot_wrapper)

add_executable(test_mem_backend_manifest
  tests/mem_backend_manifest_test.cpp
)
target_link_libraries(test_mem_backend_manifest PRIVATE canvas_tables_static)
add_test(NAME mem_backend_manifest_test COMMAND test_mem_backend_manifest)

add_executable(test_tensor_backend_smoke
  tests/tensor_backend_smoke_test.cpp
)
target_link_libraries(test_tensor_backend_smoke PRIVATE canvas_tables_static)
add_test(NAME tensor_backend_smoke_test COMMAND test_tensor_backend_smoke)

add_executable(test_tensor_coo_matrix
  tests/tensor_coo_matrix_test.cpp
)
target_link_libraries(test_tensor_coo_matrix PRIVATE canvas_tables_static)
add_test(NAME tensor_coo_matrix_test COMMAND test_tensor_coo_matrix)

add_executable(test_tensor_registry
  tests/tensor_registry_test.cpp
)
target_link_libraries(test_tensor_registry PRIVATE canvas_tables_static)
add_test(NAME tensor_registry_test COMMAND test_tensor_registry)

add_executable(test_graph_sparse
  tests/graph_sparse_test.cpp
)
target_link_libraries(test_graph_sparse PRIVATE canvas_tables_static)
add_test(NAME graph_sparse_test COMMAND test_graph_sparse)

add_executable(test_graph_ir
  tests/graph_ir_test.cpp
)
target_link_libraries(test_graph_ir PRIVATE canvas_tables_static)
target_compile_features(test_graph_ir PRIVATE cxx_std_20)
add_test(NAME graph_ir_test COMMAND test_graph_ir)
if(WIN32)
  set_tests_properties(graph_ir_test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:test_graph_ir>\;${TORCH_INSTALL_PREFIX}/lib"
  )
endif()

add_executable(test_relgeo_esat_smoke
  tests/relgeo_esat_smoke_test.cpp
)
target_link_libraries(test_relgeo_esat_smoke PRIVATE canvas_tables_static)
target_compile_features(test_relgeo_esat_smoke PRIVATE cxx_std_20)
add_test(NAME relgeo_esat_smoke_test COMMAND test_relgeo_esat_smoke)

add_executable(test_relgeo_stencil_grid_render
  tests/relgeo_stencil_grid_render_test.cpp
)
target_link_libraries(test_relgeo_stencil_grid_render PRIVATE canvas_tables_static)
target_compile_features(test_relgeo_stencil_grid_render PRIVATE cxx_std_20)
add_test(NAME relgeo_stencil_grid_render_test COMMAND test_relgeo_stencil_grid_render)

add_executable(test_graph_sparse_builder
  tests/graph_sparse_builder_test.cpp
)
target_link_libraries(test_graph_sparse_builder PRIVATE canvas_tables_static)
target_compile_features(test_graph_sparse_builder PRIVATE cxx_std_20)
add_test(NAME graph_sparse_builder_test COMMAND test_graph_sparse_builder)

add_executable(test_kpath_pipeline
  tests/kpath_pipeline_test.cpp
)
target_link_libraries(test_kpath_pipeline PRIVATE canvas_tables_static)
target_compile_features(test_kpath_pipeline PRIVATE cxx_std_20)
add_test(NAME kpath_pipeline_test COMMAND test_kpath_pipeline)

add_executable(test_kpath_toolpath_facilities
  tests/kpath_toolpath_facilities_test.cpp
)
target_link_libraries(test_kpath_toolpath_facilities PRIVATE canvas_tables_static)
target_compile_features(test_kpath_toolpath_facilities PRIVATE cxx_std_20)
add_test(NAME kpath_toolpath_facilities_test COMMAND test_kpath_toolpath_facilities)

add_executable(test_kpath_film
  tests/kpath_film_test.cpp
)
target_link_libraries(test_kpath_film PRIVATE canvas_tables_static)
target_compile_features(test_kpath_film PRIVATE cxx_std_20)
add_test(NAME kpath_film_test COMMAND test_kpath_film)

add_executable(test_kpath_api_fill_token
  tests/kpath_api_fill_token_test.cpp
)
target_link_libraries(test_kpath_api_fill_token PRIVATE canvas_tables_static)
target_compile_features(test_kpath_api_fill_token PRIVATE cxx_std_20)
add_test(NAME kpath_api_fill_token_test COMMAND test_kpath_api_fill_token)

add_executable(test_kpath_functional_intersection
  tests/kpath_functional_intersection_test.cpp
)
target_link_libraries(test_kpath_functional_intersection PRIVATE canvas_tables_static)
target_compile_features(test_kpath_functional_intersection PRIVATE cxx_std_20)
add_test(NAME kpath_functional_intersection_test COMMAND test_kpath_functional_intersection)

add_executable(test_kpath_media_raycast
  tests/kpath_media_raycast_test.cpp
)
target_link_libraries(test_kpath_media_raycast PRIVATE canvas_tables_static)
target_compile_features(test_kpath_media_raycast PRIVATE cxx_std_20)
add_test(NAME kpath_media_raycast_test COMMAND test_kpath_media_raycast)

add_executable(test_thread_pool
  tests/thread_pool_test.cpp
)
target_link_libraries(test_thread_pool PRIVATE canvas_tables_static)
add_test(NAME thread_pool_test COMMAND test_thread_pool)

add_executable(test_tensor_compare
  tests/tensor_compare_test.cpp
)
target_link_libraries(test_tensor_compare PRIVATE canvas_tables_static)
add_test(NAME tensor_compare_test COMMAND test_tensor_compare)

add_executable(test_abstract_tensor_pool_torture
  tests/abstract_tensor_pool_torture_test.cpp
)
target_link_libraries(test_abstract_tensor_pool_torture PRIVATE canvas_tables_static)
add_test(NAME abstract_tensor_pool_torture_test COMMAND test_abstract_tensor_pool_torture)

# The tensor handle dup row refuses failure-atomically (review 924fc2a7, research case 6393486c).
add_executable(test_tensor_handle_dup tests/tensor_handle_dup_test.cpp)
target_include_directories(test_tensor_handle_dup PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(test_tensor_handle_dup PRIVATE canvas_tables_static)
target_compile_definitions(test_tensor_handle_dup PRIVATE NOMINMAX)
add_test(NAME tensor_handle_dup_test COMMAND test_tensor_handle_dup)

add_executable(test_scatter_indices
  tests/scatter_indices_test.cpp
)
target_link_libraries(test_scatter_indices PRIVATE canvas_tables_static)
add_test(NAME scatter_indices_test COMMAND test_scatter_indices)

add_executable(test_dyadic_bins_bench
  tests/dyadic_bins_bench_test.cpp
)
target_link_libraries(test_dyadic_bins_bench PRIVATE canvas_tables_static)
add_test(NAME dyadic_bins_bench_test COMMAND test_dyadic_bins_bench)

add_executable(test_dyadic_bins_bench_log
  tests/dyadic_bins_bench_test.cpp
)
target_link_libraries(test_dyadic_bins_bench_log PRIVATE canvas_tables_static)
target_compile_definitions(test_dyadic_bins_bench_log PRIVATE DYADIC_BINS_LOG=1)
add_test(NAME dyadic_bins_bench_log_test COMMAND test_dyadic_bins_bench_log)

add_executable(test_edge_fifo_sparse_delta
  tests/edge_fifo_sparse_delta_test.cpp
)
target_link_libraries(test_edge_fifo_sparse_delta PRIVATE canvas_tables_static)
add_test(NAME edge_fifo_sparse_delta_test COMMAND test_edge_fifo_sparse_delta)

add_executable(test_edge_fifo_drop_contract
  tests/edge_fifo_drop_contract_test.cpp
)
target_link_libraries(test_edge_fifo_drop_contract PRIVATE canvas_tables_static)
add_test(NAME edge_fifo_drop_contract_test COMMAND test_edge_fifo_drop_contract)
set_tests_properties(edge_fifo_drop_contract_test PROPERTIES
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:test_edge_fifo_drop_contract>\;${TORCH_INSTALL_PREFIX}/lib"
)

add_executable(test_tensor_ops_lowering
  tests/tensor_ops_lowering_test.cpp
)
target_link_libraries(test_tensor_ops_lowering PRIVATE canvas_tables_static)
add_test(NAME tensor_ops_lowering_test COMMAND test_tensor_ops_lowering)

add_executable(test_tensor_tiling_int8_int16_timing
  tests/tensor_tiling_int8_int16_timing_test.cpp
)
target_link_libraries(test_tensor_tiling_int8_int16_timing PRIVATE canvas_tables_static)
add_test(NAME tensor_tiling_int8_int16_timing_test COMMAND test_tensor_tiling_int8_int16_timing)

add_executable(test_tool_dll
  tests/tool_dll_test.cpp
)
target_link_libraries(test_tool_dll PRIVATE canvas_tables_static)
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" NODUS_REPO_ROOT_PATH)
file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}" NODUS_BUILD_DIR_PATH)
target_compile_definitions(test_tool_dll PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
add_test(NAME tool_dll_test COMMAND test_tool_dll)

# The vocabulary table checker: actualizes the canonical catalog into per-op
# backend-grouped tool DLLs, then loads and executes every one against real
# tensors, verifying results against an independent <cmath> reference and
# cross-checking engines against each other. Links nodus_tensor_core (shared)
# so host and generated plugins agree on one arena; needs no canvas_tables.
add_executable(test_vocab_tool_dll
  tests/vocab_tool_dll_test.cpp
)
target_link_libraries(test_vocab_tool_dll PRIVATE nodus_tensor_core)
target_compile_definitions(test_vocab_tool_dll PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
target_compile_features(test_vocab_tool_dll PRIVATE cxx_std_20)
add_test(NAME vocab_tool_dll_test COMMAND test_vocab_tool_dll)

# Rung 2 of the boundary fluency campaign: import a turing-compiled artifact
# (dll + api-v1 contract) through gp_artifact_import, build the generated
# wrapper, execute against the reference, emit a substitution certificate.
# Skips (exit 0) when the fixture has not been generated.
add_executable(test_artifact_import
  tests/artifact_import_test.cpp
)
target_link_libraries(test_artifact_import PRIVATE nodus_tensor_core)
target_compile_definitions(test_artifact_import PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
target_compile_features(test_artifact_import PRIVATE cxx_std_20)
add_test(NAME artifact_import_test COMMAND test_artifact_import)

# C/LLVM public-buffer ABI counterpart to the existing Fortran descriptor
# importer.  Builds a tiny backend DLL, imports its descriptor into a normal
# row-tool wrapper, and executes the wrapper through ITool::execute_stack.
add_executable(test_artifact_buffer_import
  tests/artifact_buffer_import_test.cpp
)
set_tests_properties(turing_nodus_graph_crossing_test PROPERTIES
  ENVIRONMENT "NODUS_HEADLESS_TEST_DLL=$<TARGET_FILE:nodus_headless>"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_headless>\;${TORCH_INSTALL_PREFIX}/lib"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS nodus_headless_runtime_test
  TIMEOUT 180
)
set_tests_properties(turing_nodus_runtime_shape_crossing_test PROPERTIES
  ENVIRONMENT "NODUS_HEADLESS_TEST_DLL=$<TARGET_FILE:nodus_headless>"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodus_headless>\;${TORCH_INSTALL_PREFIX}/lib"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS nodus_headless_runtime_test
  TIMEOUT 240
)
target_link_libraries(test_artifact_buffer_import PRIVATE nodus_tensor_core)
target_compile_definitions(test_artifact_buffer_import PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
target_compile_features(test_artifact_buffer_import PRIVATE cxx_std_20)
add_test(NAME artifact_buffer_import_test COMMAND test_artifact_buffer_import)

# Complete Turing-product adoption through the existing artifact importer and
# ordinary plugin build/load path.  The fixture proves that the retained row
# source and same-stem binary are discoverable while the loaded tool is also
# registered in the current process and numerically executable.
add_executable(test_turing_product_adopter
  tests/turing_product_adopter_test.cpp
)
target_link_libraries(test_turing_product_adopter PRIVATE canvas_tables_static)
target_compile_definitions(test_turing_product_adopter PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
target_compile_features(test_turing_product_adopter PRIVATE cxx_std_20)
add_test(NAME turing_product_adopter_test COMMAND test_turing_product_adopter)

# KernelIR -> SPIR-V -> real GPU. Skips when no device is present.
add_executable(test_vulkan_dispatch
  tests/vulkan_dispatch_test.cpp
)
target_link_libraries(test_vulkan_dispatch PRIVATE nodus_tensor_core)
target_compile_features(test_vulkan_dispatch PRIVATE cxx_std_20)
add_test(NAME vulkan_dispatch_test COMMAND test_vulkan_dispatch)

# Explicit hardware trials of the authored Spectral transport stages. Artifact
# paths are provided by the caller; these are not automatic CTest jobs.
add_executable(test_spectral_exact_lens_vulkan
  tests/spectral_exact_lens_vulkan_test.cpp)
target_link_libraries(test_spectral_exact_lens_vulkan PRIVATE canvas_tables_static)
target_compile_features(test_spectral_exact_lens_vulkan PRIVATE cxx_std_20)
add_executable(test_spectral_wave_vulkan
  tests/spectral_wave_vulkan_test.cpp)
target_link_libraries(test_spectral_wave_vulkan PRIVATE canvas_tables_static)
target_compile_features(test_spectral_wave_vulkan PRIVATE cxx_std_20)
# Nodus link stage 5 (research case 98d49cb8520e44d092c5d134c37c3c32): two Nodus host processes share GPU work over
# the link; the shader travels as GLSL + its Vulkan SDK (glslang) SPIR-V.
#   link_gpu_exchange run <turing spring shader dir> <work dir> <glslangValidator>
if(WIN32)
  add_executable(link_gpu_exchange tools/link_gpu_exchange/link_gpu_exchange.cpp)
  target_link_libraries(link_gpu_exchange PRIVATE canvas_tables_static ${NODUS_LINK_LIBS})
  target_compile_features(link_gpu_exchange PRIVATE cxx_std_20)
endif()
add_executable(test_tcp_byte_stream_tool tests/tcp_byte_stream_tool_test.cpp)
target_link_libraries(test_tcp_byte_stream_tool PRIVATE canvas_tables_static)
target_compile_features(test_tcp_byte_stream_tool PRIVATE cxx_std_20)
add_test(NAME tcp_byte_stream_tool_test COMMAND test_tcp_byte_stream_tool)
set_tests_properties(tcp_byte_stream_tool_test PROPERTIES TIMEOUT 10)
add_executable(tcp_byte_stream_restore_test tests/tcp_byte_stream_restore_test.cpp)
target_include_directories(tcp_byte_stream_restore_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(tcp_byte_stream_restore_test PRIVATE nodus_headless ${NODUS_LINK_LIBS})
target_compile_features(tcp_byte_stream_restore_test PUBLIC cxx_std_20)
target_compile_definitions(tcp_byte_stream_restore_test PRIVATE NODUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}" NOMINMAX)
add_test(NAME tcp_byte_stream_restore_test COMMAND tcp_byte_stream_restore_test "${CMAKE_CURRENT_BINARY_DIR}/tcp-restore-fixture")
add_executable(test_spectral_t3_vulkan tests/spectral_t3_vulkan_test.cpp)
target_link_libraries(test_spectral_t3_vulkan PRIVATE nodus_tensor_core)
target_compile_features(test_spectral_t3_vulkan PRIVATE cxx_std_20)
add_executable(test_spectral_t5_vulkan tests/spectral_t5_vulkan_test.cpp)
target_link_libraries(test_spectral_t5_vulkan PRIVATE canvas_tables_static)
target_compile_features(test_spectral_t5_vulkan PRIVATE cxx_std_20)
add_executable(scope_tensor_shader_test tests/scope_tensor_shader_test.cpp)
target_link_libraries(scope_tensor_shader_test PRIVATE canvas_tables_static)
target_compile_features(scope_tensor_shader_test PRIVATE cxx_std_20)
# Inventory/selection failures are tested with fake Vulkan entry points. These
# tests never submit or compile shaders and do not depend on a physical GPU.
if(Vulkan_FOUND)
  add_executable(test_vulkan_device_query
    tests/vulkan_device_query_test.cpp
    src/kernels/kernel_vulkan.cpp
  )
  target_include_directories(test_vulkan_device_query PRIVATE include src)
  target_compile_definitions(test_vulkan_device_query PRIVATE NODUS_HAVE_VULKAN=1)
  target_link_libraries(test_vulkan_device_query PRIVATE Vulkan::Vulkan)
  target_compile_features(test_vulkan_device_query PRIVATE cxx_std_20)
  add_test(NAME vulkan_device_query_test COMMAND test_vulkan_device_query)
  set_tests_properties(vulkan_device_query_test PROPERTIES LABELS "cpu;vulkan-mock")
endif()

add_executable(test_vulkan_unavailable
  tests/vulkan_unavailable_test.cpp
  src/kernels/kernel_vulkan.cpp
)
target_include_directories(test_vulkan_unavailable PRIVATE include src)
target_compile_features(test_vulkan_unavailable PRIVATE cxx_std_20)
add_test(NAME vulkan_unavailable_test COMMAND test_vulkan_unavailable)
set_tests_properties(vulkan_unavailable_test PROPERTIES LABELS "cpu")

# No GL/device calls: injected call recorder + mock Nodus context registry.
add_executable(test_opengl_compute_package
  tests/opengl_compute_package_test.cpp
  src/kernels/kernel_opengl.cpp
)
target_include_directories(test_opengl_compute_package PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(test_opengl_compute_package PRIVATE cxx_std_20)
target_link_libraries(test_opengl_compute_package PRIVATE nodus_tensor_core)
add_test(NAME opengl_compute_package_test COMMAND test_opengl_compute_package)

# Actual shared memory registry with CPU-injected OpenGL storage procedures.
# No context creation, hardware query, shader link, dispatch, or rendering.
add_executable(test_mem_backend_opengl tests/mem_backend_opengl_test.cpp)
target_include_directories(test_mem_backend_opengl PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(test_mem_backend_opengl PRIVATE cxx_std_20)
target_link_libraries(test_mem_backend_opengl PRIVATE nodus_tensor_core)
add_test(NAME mem_backend_opengl_test COMMAND test_mem_backend_opengl)
set_tests_properties(mem_backend_opengl_test PROPERTIES LABELS "cpu")

# Actual native contract FIFO/tool stack with GL entrypoints call-recorded.
add_executable(test_opengl_gpu_row
  tests/opengl_gpu_row_test.cpp src/kernels/kernel_opengl.cpp src/tool_registry.cpp)
target_include_directories(test_opengl_gpu_row PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(test_opengl_gpu_row PRIVATE cxx_std_20)
target_link_libraries(test_opengl_gpu_row PRIVATE nodus_runtime nodus_tensor_core)
add_test(NAME opengl_gpu_row_test COMMAND test_opengl_gpu_row)
add_executable(test_contract_protected_loan tests/contract_protected_loan_test.cpp)
target_include_directories(test_contract_protected_loan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(test_contract_protected_loan PRIVATE cxx_std_20)
target_link_libraries(test_contract_protected_loan PRIVATE nodus_runtime)
add_test(NAME contract_protected_loan_test COMMAND test_contract_protected_loan)

# Real canonical manager-lane graph and typed FIFO transport; GL is call-recorded.
add_executable(test_opengl_gpu_threadmanager
  tests/opengl_gpu_threadmanager_test.cpp src/kernels/kernel_opengl.cpp)
target_link_libraries(test_opengl_gpu_threadmanager PRIVATE canvas_tables_static)
target_compile_features(test_opengl_gpu_threadmanager PRIVATE cxx_std_20)
add_test(NAME opengl_gpu_threadmanager_test COMMAND test_opengl_gpu_threadmanager)
set_tests_properties(opengl_compute_package_test opengl_gpu_row_test
  contract_protected_loan_test opengl_gpu_threadmanager_test
  PROPERTIES TIMEOUT 30 LABELS "cpu;gpu-row")

# Protected native process owner is separate from the service's GL linkage.
# This CPU test launches only its own no-GL fixture child. The actual worker
# is built but is never registered as an automatic hardware integration test.
if(WIN32)
  add_library(nodus_protected_opengl STATIC
    src/kernels/opengl_protected_process.cpp
    src/kernels/opengl_protected_child.cpp)
  target_include_directories(nodus_protected_opengl PUBLIC include PRIVATE src)
  target_compile_features(nodus_protected_opengl PUBLIC cxx_std_20)
  target_link_libraries(nodus_protected_opengl PRIVATE bcrypt)
  add_executable(nodus_opengl_link_worker
    src/kernels/opengl_link_worker_main.cpp
    src/kernels/opengl_protected_wgl.cpp
    src/kernels/kernel_opengl.cpp)
  target_include_directories(nodus_opengl_link_worker PRIVATE include src)
  target_link_libraries(nodus_opengl_link_worker PRIVATE nodus_protected_opengl
    nodus_tensor_core opengl32 user32 gdi32)
  # Explicit development entry; never registered as an automatic real-GPU test.
  add_executable(nodus_opengl_link_once src/opengl_link_once.cpp src/kernels/kernel_opengl.cpp)
  target_include_directories(nodus_opengl_link_once PRIVATE include src)
  target_link_libraries(nodus_opengl_link_once PRIVATE nodus_protected_opengl canvas_tables_static)
  add_executable(test_opengl_protected_process tests/opengl_protected_process_test.cpp
    src/kernels/opengl_protected_process.cpp src/kernels/opengl_protected_child.cpp)
  target_include_directories(test_opengl_protected_process PRIVATE include src)
  target_compile_definitions(test_opengl_protected_process PRIVATE NODUS_PROTECTED_PROCESS_TEST_HOOKS=1)
  target_link_libraries(test_opengl_protected_process PRIVATE bcrypt)
  add_test(NAME opengl_protected_process_test COMMAND test_opengl_protected_process)
  set_tests_properties(opengl_protected_process_test PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "cpu;gpu-process-containment")
  add_executable(test_opengl_protected_row_threadmanager
    tests/opengl_protected_row_threadmanager_test.cpp src/kernels/kernel_opengl.cpp)
  target_link_libraries(test_opengl_protected_row_threadmanager PRIVATE
    nodus_protected_opengl canvas_tables_static)
  target_include_directories(test_opengl_protected_row_threadmanager PRIVATE include src)
  add_test(NAME opengl_protected_row_threadmanager_test COMMAND test_opengl_protected_row_threadmanager)
  set_tests_properties(opengl_protected_row_threadmanager_test PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77 LABELS "cpu;gpu-row;gpu-process-containment")
  # Supplied inventory only: factory/config and contract registration, no query
  # or GPU work. Uses the same canvas/static registry image as the caller.
  add_library(nodus_gpu_inventory_rows STATIC src/gpu_inventory_rows.cpp)
  target_include_directories(nodus_gpu_inventory_rows PUBLIC include)
  target_link_libraries(nodus_gpu_inventory_rows PUBLIC canvas_tables_static nodus_protected_opengl)
  target_compile_features(nodus_gpu_inventory_rows PUBLIC cxx_std_20)
  add_executable(test_gpu_inventory_rows tests/gpu_inventory_rows_test.cpp src/kernels/kernel_opengl.cpp)
  target_link_libraries(test_gpu_inventory_rows PRIVATE nodus_gpu_inventory_rows)
  add_test(NAME gpu_inventory_rows_test COMMAND test_gpu_inventory_rows)
  set_tests_properties(gpu_inventory_rows_test PROPERTIES TIMEOUT 30 LABELS "cpu;gpu-row;registry")
  add_executable(test_contract_registry_transaction tests/contract_registry_transaction_test.cpp
    src/contract_negotiator_registry.cpp src/tool_registry.cpp)
  target_include_directories(test_contract_registry_transaction PRIVATE include)
  target_link_libraries(test_contract_registry_transaction PRIVATE nodus_runtime nodus_tensor_core)
  target_compile_features(test_contract_registry_transaction PRIVATE cxx_std_20)
  add_test(NAME contract_registry_transaction_test COMMAND test_contract_registry_transaction)
  set_tests_properties(contract_registry_transaction_test PROPERTIES TIMEOUT 30 LABELS "cpu;registry;allocation-faults")
endif()
# The library's request packets and settled pin, on the row itself.
add_executable(test_tensor_state_library_packets tests/tensor_state_library_packets_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(test_tensor_state_library_packets PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(test_tensor_state_library_packets PRIVATE canvas_tables_static nodus_runtime)
target_compile_features(test_tensor_state_library_packets PRIVATE cxx_std_20)
target_link_libraries(test_tensor_state_library_packets PRIVATE ${NODUS_LINK_LIBS})
# The library's levels and its choice among law workers, on the rows themselves. Run it with the level_law library.
add_library(level_law MODULE tests/fixtures/level_law.cpp)
set_target_properties(level_law PROPERTIES PREFIX "")
add_executable(library_levels_test tests/library_levels_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(library_levels_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(library_levels_test PRIVATE canvas_tables_static nodus_runtime ${NODUS_LINK_LIBS})
target_compile_features(library_levels_test PRIVATE cxx_std_20)
add_dependencies(library_levels_test level_law)
add_test(NAME library_levels_test COMMAND library_levels_test $<TARGET_FILE:level_law>)
# The level and budget set on the library's table, seen by the jobs it hands out in a running graph.
add_executable(library_stress_test tests/library_stress_test.cpp src/headless/nodus_headless_abi.cpp)
target_compile_definitions(library_stress_test PRIVATE NODUS_HEADLESS_BUILD=1 NOMINMAX)
target_link_libraries(library_stress_test PRIVATE canvas_tables_static nodus_runtime ${NODUS_LINK_LIBS})
target_compile_features(library_stress_test PRIVATE cxx_std_20)
add_test(NAME library_stress_test COMMAND library_stress_test)
# Archive replay issues the same bounded library request and settlement packets.
add_executable(archive_replay_test tests/archive_replay_test.cpp module_library/source/tools/archive_replay.cpp)
target_include_directories(archive_replay_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(archive_replay_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
target_link_libraries(archive_replay_test PRIVATE canvas_tables_static nodus_runtime nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(archive_replay_test PRIVATE cxx_std_20)
add_test(NAME archive_replay_test COMMAND archive_replay_test)
add_executable(nodus_archive_exposure tools/archive_exposure.cpp)
target_include_directories(nodus_archive_exposure PRIVATE include module_library/source/tools)
target_compile_definitions(nodus_archive_exposure PRIVATE NOMINMAX)
target_compile_features(nodus_archive_exposure PRIVATE cxx_std_20)
add_executable(nodus_export_capsule tools/export_capsule.cpp)
target_include_directories(nodus_export_capsule PRIVATE include)
target_link_libraries(nodus_export_capsule PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_export_capsule PRIVATE cxx_std_20)
add_executable(archive_gl_replay_dispatch_test tests/archive_gl_replay_dispatch_test.cpp module_library/source/tools/archive_gl_replay_dispatch.cpp)
target_include_directories(archive_gl_replay_dispatch_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(archive_gl_replay_dispatch_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
target_link_libraries(archive_gl_replay_dispatch_test PRIVATE canvas_tables_static nodus_runtime nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(archive_gl_replay_dispatch_test PRIVATE cxx_std_20)
add_test(NAME archive_gl_replay_dispatch_test COMMAND archive_gl_replay_dispatch_test)
# Paired with the Turing WebGL fixture and a caller-supplied actual Studio
# package; opt-in because it requires a browser peer and a local Link port.
add_executable(browser_phong_preview_volunteer_test EXCLUDE_FROM_ALL tests/browser_phong_preview_volunteer_test.cpp)
target_include_directories(browser_phong_preview_volunteer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_compile_definitions(browser_phong_preview_volunteer_test PRIVATE NOMINMAX)
target_link_libraries(browser_phong_preview_volunteer_test PRIVATE canvas_tables_static nodus_runtime nodus_headless nodus_tensor_core ${NODUS_LINK_LIBS})
target_compile_features(browser_phong_preview_volunteer_test PRIVATE cxx_std_20)
add_executable(test_tensor_state_library tests/tensor_state_library_test.cpp)
target_link_libraries(test_tensor_state_library PRIVATE nodus_tensor_core)
target_compile_features(test_tensor_state_library PRIVATE cxx_std_20)
add_executable(test_vulkan_state_bank tests/vulkan_state_bank_test.cpp)
target_link_libraries(test_vulkan_state_bank PRIVATE nodus_tensor_core)
target_compile_features(test_vulkan_state_bank PRIVATE cxx_std_20)
add_executable(test_vulkan_device_local_state
  tests/vulkan_device_local_state_test.cpp)
target_link_libraries(test_vulkan_device_local_state PRIVATE nodus_tensor_core)
target_compile_features(test_vulkan_device_local_state PRIVATE cxx_std_20)

# Persistent Vulkan shader rows communicating through the ordinary FIFO ABI.
add_executable(test_vulkan_ssbo_fifo
  tests/vulkan_ssbo_fifo_test.cpp
)
target_link_libraries(test_vulkan_ssbo_fifo PRIVATE canvas_tables_static)
target_compile_features(test_vulkan_ssbo_fifo PRIVATE cxx_std_20)
add_test(NAME vulkan_ssbo_fifo_test COMMAND test_vulkan_ssbo_fifo)

# KernelIR -> CPU. The same two kernels vulkan_dispatch_test builds, run
# through the interpreter, so opcode semantics are checked with no device.
add_executable(test_eigen_kernel
  tests/eigen_kernel_test.cpp
)
target_link_libraries(test_eigen_kernel PRIVATE nodus_tensor_core)
target_compile_features(test_eigen_kernel PRIVATE cxx_std_20)
add_test(NAME eigen_kernel_test COMMAND test_eigen_kernel)

# A foreign class becomes a working C++ object from its schema alone.
add_executable(test_generic_object
  tests/generic_object_test.cpp
)
target_link_libraries(test_generic_object PRIVATE nodus_tensor_core)
target_compile_features(test_generic_object PRIVATE cxx_std_20)
add_test(NAME generic_object_test COMMAND test_generic_object)

add_executable(text_adventure_test tests/text_adventure_test.cpp)
target_link_libraries(text_adventure_test PRIVATE nodus_tensor_core)
target_compile_features(text_adventure_test PRIVATE cxx_std_20)
add_test(NAME text_adventure_test COMMAND text_adventure_test)

target_sources(text_adventure_io PRIVATE src/text_adventure.cpp)
target_compile_features(text_adventure_io PRIVATE cxx_std_20)
target_compile_definitions(text_adventure_io PRIVATE NOMINMAX)

add_executable(text_adventure_menu_test tests/text_adventure_menu_test.cpp
  module_library/source/tools/text_adventure_io.cpp module_library/source/tools/house/house_map.cpp
  module_library/source/tools/house/walk_world.cpp module_library/source/tools/house/object_store.cpp)
target_include_directories(text_adventure_menu_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(text_adventure_menu_test PRIVATE nodus_tensor_core)
target_compile_features(text_adventure_menu_test PRIVATE cxx_std_20)
target_compile_definitions(text_adventure_menu_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME text_adventure_menu_test COMMAND text_adventure_menu_test)

add_executable(walk_confine_test tests/walk_confine_test.cpp
  module_library/source/tools/house/signal_relays.cpp module_library/source/tools/house/walk_world.cpp)
target_include_directories(walk_confine_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(walk_confine_test PRIVATE nodus_tensor_core)
target_compile_features(walk_confine_test PRIVATE cxx_std_20)
target_compile_definitions(walk_confine_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME walk_confine_test COMMAND walk_confine_test)

add_executable(field_tensors_test tests/field_tensors_test.cpp
  module_library/source/tools/house/chip_rows.cpp)
target_include_directories(field_tensors_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools/house)
target_link_libraries(field_tensors_test PRIVATE nodus_tensor_core)
target_compile_features(field_tensors_test PRIVATE cxx_std_20)
target_compile_definitions(field_tensors_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME field_tensors_test COMMAND field_tensors_test)
add_executable(avatar_projector_physics_test tests/avatar_projector_physics_test.cpp
  module_library/source/tools/house/avatar_projector.cpp)
target_include_directories(avatar_projector_physics_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(avatar_projector_physics_test PRIVATE nodus_tensor_core)
target_compile_features(avatar_projector_physics_test PRIVATE cxx_std_20)
target_compile_definitions(avatar_projector_physics_test PRIVATE NOMINMAX STUDIO_MACHINE_ROW)
add_test(NAME avatar_projector_physics_test COMMAND avatar_projector_physics_test)

add_executable(nodus_text_adventure_lay tools/text_adventure_lay.cpp src/frame_tensor_packet_tool.cpp
  module_library/source/tools/house/walk_world.cpp)
target_include_directories(nodus_text_adventure_lay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module_library/source/tools)
target_link_libraries(nodus_text_adventure_lay PRIVATE nodus_headless nodus_tensor_core canvas_tables_static ${NODUS_LINK_LIBS})
target_compile_features(nodus_text_adventure_lay PRIVATE cxx_std_20)
target_compile_definitions(nodus_text_adventure_lay PRIVATE NOMINMAX)

# A frontend-emitted GraphIR script executed through the registered
# abstract_tensor tool vocabulary, checked against source-ecosystem values.
add_executable(tensor_graph_execute
  tests/tensor_graph_execute_test.cpp
)
target_link_libraries(tensor_graph_execute PRIVATE canvas_tables_static)
target_compile_features(tensor_graph_execute PRIVATE cxx_std_20)
add_test(NAME turing_process_graph_intake_test
  COMMAND ${Python3_EXECUTABLE} -m pytest -q
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_turing_process_graph_intake.py"
)
set_tests_properties(turing_process_graph_intake_test PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  ENVIRONMENT "NODUS_PROCESS_GRAPH_RUNNER=$<TARGET_FILE:tensor_graph_execute>;NODUS_TURING_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/../turing"
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:tensor_graph_execute>\;${TORCH_INSTALL_PREFIX}/lib"
)

# Python-emitted SCHEMA V1 parsed and instantiated by the C++ shell.
add_executable(test_schema_crossing tests/schema_crossing_test.cpp)
target_link_libraries(test_schema_crossing PRIVATE nodus_tensor_core)
target_compile_features(test_schema_crossing PRIVATE cxx_std_20)

# E13 alias-policy semantics (boundary error register): bare catalog ids ->
# loaded versioned tools, with real-entry priority and drop-on-unregister.
add_executable(test_registry_alias
  tests/registry_alias_test.cpp
)
target_link_libraries(test_registry_alias PRIVATE canvas_tables_static)
target_compile_features(test_registry_alias PRIVATE cxx_std_20)
add_test(NAME registry_alias_test COMMAND test_registry_alias)

add_executable(test_repo_package
  tests/repo_package_test.cpp
)
target_link_libraries(test_repo_package PRIVATE canvas_tables_static)
add_dependencies(test_repo_package file_read)
target_compile_definitions(test_repo_package PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
)
add_test(NAME repo_package_test COMMAND test_repo_package)
add_test(NAME repo_prebuilt_tools_test COMMAND test_repo_package --prebuilt $<TARGET_FILE:file_read>)

add_executable(test_kpath_raster_tool
  tests/kpath_raster_tool_test.cpp
)
target_include_directories(test_kpath_raster_tool PRIVATE
  "${NODUS_ROW_TOOL_DIR}"
)
target_link_libraries(test_kpath_raster_tool PRIVATE canvas_tables_static)
target_compile_definitions(test_kpath_raster_tool PRIVATE
  NODUS_REPO_ROOT="${NODUS_REPO_ROOT_PATH}"
  NODUS_BUILD_DIR="${NODUS_BUILD_DIR_PATH}"
  NODUS_ROW_TOOL_BIN="${NODUS_ROW_TOOL_BIN}"
)
add_dependencies(test_kpath_raster_tool kpath_raster_kernel kpath_raster_scatter)
add_test(NAME kpath_raster_tool_test COMMAND test_kpath_raster_tool)

# Many unit tests use assert() for both validation and required side effects
# (e.g., assert(backend.map(...)) to populate output pointers). In non-Debug
# configurations the standard NDEBUG definition compiles those expressions out,
# which can leave pointers uninitialized and lead to crashes.
#
# Ensure asserts remain enabled for test translation units in non-Debug builds.
set(NODUS_TEST_TARGETS
  contract_socket_test
  contract_socket_graph_test
  contract_negotiator_test
  turing_compile_host_test
  turing_compile_host_abi_test
  nodus_headless_runtime_test
  test_thread_manager
  test_frame_serialization
  test_edge_backend_coordination
  test_edge_tensor_fifo_peek
  test_meta_edge_snapshot_wrapper
  test_mem_backend_manifest
  test_tensor_backend_smoke
  test_tensor_coo_matrix
  test_tensor_registry
  test_graph_sparse
  test_thread_pool
  test_tensor_compare
  test_abstract_tensor_pool_torture
  test_scatter_indices
  test_edge_fifo_sparse_delta
  test_tensor_ops_lowering
  test_tensor_tiling_int8_int16_timing
  test_tool_dll
  test_kpath_toolpath_facilities
  test_kpath_functional_intersection
  test_kpath_media_raycast
  test_relgeo_stencil_grid_render
)

foreach(_NODUS_TEST_TARGET IN LISTS NODUS_TEST_TARGETS)
  if(TARGET ${_NODUS_TEST_TARGET})
    if(MSVC)
      target_compile_options(${_NODUS_TEST_TARGET} PRIVATE $<$<NOT:$<CONFIG:Debug>>:/UNDEBUG>)
    else()
      target_compile_options(${_NODUS_TEST_TARGET} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-UNDEBUG>)
    endif()
  endif()
endforeach()

option(ENABLE_EIGEN_SIM "Enable Eigen-accelerated rope simulation" OFF)
if(ENABLE_EIGEN_SIM)
  target_compile_definitions(canvas_tables PUBLIC EIGEN_SIM)
endif()
# include auto-discovered sources
include(cmake/auto_sources.cmake)

# Host programs that import Nodus: a program of its own (a shell with its window, input, sound and files) that links
# the engine in and runs its canvases inside it. Each directory named in NODUS_HOSTS holds a CMakeLists.txt that adds
# the host's executable and links canvas_tables_static and nodus_runtime; it is built in this tree, with this tree's
# targets, flags and dependencies (SDL3, OpenGL). turing's machine desktop target names its shell here.
set(NODUS_HOSTS "" CACHE STRING "Directories of host programs that import Nodus (';'-separated)")
foreach(host_dir IN LISTS NODUS_HOSTS)
  get_filename_component(host_name "${host_dir}" NAME)
  add_subdirectory("${host_dir}" "${CMAKE_BINARY_DIR}/hosts/${host_name}")
endforeach()
