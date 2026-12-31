cmake_minimum_required(VERSION 3.22)
project(HOI4PerfAccelerator LANGUAGES C CXX)
enable_language(ASM_MASM)

# Enforce static CRT (/MT) across every target and third-party subproject
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

set(OUT_DIR "${CMAKE_SOURCE_DIR}/src/build")
set(PDX_PGO_MODE "OFF" CACHE STRING "Optional MSVC PGO mode: OFF|GEN|USE")
set_property(CACHE PDX_PGO_MODE PROPERTY STRINGS OFF GEN USE)

# Shared baseline x86-64 C++20 compiler flags (NEVER add /arch:AVX2 or /fp:fast here!)
add_library(perf_baseline_opts INTERFACE)
target_compile_features(perf_baseline_opts INTERFACE cxx_std_20)
target_compile_options(perf_baseline_opts INTERFACE
    /nologo /O2 /Zi /W4 /wd4324 /utf-8 /EHsc /fp:precise
)

# ==============================================================================
# Core SDK Submodules (GPL-3.0): algo_core, sig_engine, engine_core, clausewitz_kit
# Uses local sdk/ if present, otherwise reuses shared sibling SDK checkout.
# ==============================================================================
if(EXISTS "${CMAKE_SOURCE_DIR}/sdk/algo_core/CMakeLists.txt")
    set(_DEFAULT_SDK_ROOT "${CMAKE_SOURCE_DIR}/sdk")
elseif(EXISTS "${CMAKE_SOURCE_DIR}/../../sdk/algo_core/CMakeLists.txt")
    set(_DEFAULT_SDK_ROOT "${CMAKE_SOURCE_DIR}/../../sdk")
else()
    set(_DEFAULT_SDK_ROOT "${CMAKE_SOURCE_DIR}/../EU4-Perf-Accelerator/sdk")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/src/third_party/mimalloc/src/static.c")
    set(_DEFAULT_TP_ROOT  "${CMAKE_SOURCE_DIR}/src/third_party")
elseif(EXISTS "${CMAKE_SOURCE_DIR}/../../third_party/mimalloc/src/static.c")
    set(_DEFAULT_TP_ROOT  "${CMAKE_SOURCE_DIR}/../../third_party")
else()
    set(_DEFAULT_TP_ROOT  "${CMAKE_SOURCE_DIR}/../EU4-Perf-Accelerator/src/third_party")
endif()

set(ALGO_CORE_DIR      "${_DEFAULT_SDK_ROOT}/algo_core"      CACHE PATH "" FORCE)
set(SIG_ENGINE_DIR     "${_DEFAULT_SDK_ROOT}/sig_engine"     CACHE PATH "" FORCE)
set(ENGINE_CORE_DIR    "${_DEFAULT_SDK_ROOT}/engine_core"    CACHE PATH "" FORCE)
set(CLAUSEWITZ_KIT_DIR "${_DEFAULT_SDK_ROOT}/clausewitz_kit" CACHE PATH "" FORCE)
set(THIRD_PARTY_DIR    "${_DEFAULT_TP_ROOT}"                 CACHE PATH "" FORCE)

add_subdirectory("${ALGO_CORE_DIR}"      "${CMAKE_BINARY_DIR}/algo_core")
add_subdirectory("${SIG_ENGINE_DIR}"     "${CMAKE_BINARY_DIR}/sig_engine")
add_subdirectory("${ENGINE_CORE_DIR}"    "${CMAKE_BINARY_DIR}/engine_core")
add_subdirectory("${CLAUSEWITZ_KIT_DIR}" "${CMAKE_BINARY_DIR}/clausewitz_kit")

# The packaged game must exercise the exact SDK sources in this checkout.
option(PDX_SDK_TESTS "Build all four SDK regression suites before packaging" OFF)
if(PDX_SDK_TESTS)
    enable_testing()
    function(pdx_sdk_case module suite)
        set(target "pdx_test_${suite}")
        add_executable(${target} "sdk/${module}/tests/test_${suite}.cpp")
        target_link_libraries(${target} PRIVATE ${module} perf_baseline_opts)
        set(test_name "sdk_${module}${ARGV2}")
        add_test(NAME "${test_name}" COMMAND ${target})
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 90)
    endfunction()
    pdx_sdk_case(algo_core algo_core)
    pdx_sdk_case(engine_core config_ini)
    pdx_sdk_case(engine_core text_codec _text_codec)
    pdx_sdk_case(sig_engine override_config)
    pdx_sdk_case(clausewitz_kit session_lifecycle)
endif()

# ==============================================================================
# Zstandard Static Library (Phase 3b transparent MP payload compression)
# Built directly from lib/{common,compress,decompress}/*.c to stay 100% /MT,
# baseline x64 (0 aligned-SIMD issues), and CMake 4.x + MSVC ASM-free.
# ==============================================================================
file(GLOB ZSTD_COMMON_SRCS     "${THIRD_PARTY_DIR}/zstd/lib/common/*.c")
file(GLOB ZSTD_COMPRESS_SRCS   "${THIRD_PARTY_DIR}/zstd/lib/compress/*.c")
file(GLOB ZSTD_DECOMPRESS_SRCS "${THIRD_PARTY_DIR}/zstd/lib/decompress/*.c")
add_library(libzstd_static STATIC
    ${ZSTD_COMMON_SRCS}
    ${ZSTD_COMPRESS_SRCS}
    ${ZSTD_DECOMPRESS_SRCS}
)
target_include_directories(libzstd_static PUBLIC
    "${THIRD_PARTY_DIR}/zstd/lib"
    "${THIRD_PARTY_DIR}/zstd/lib/common"
)
target_compile_definitions(libzstd_static PRIVATE
    ZSTD_DISABLE_ASM=1
    ZSTD_MULTITHREAD=1
    ZSTD_LEGACY_SUPPORT=0
    XXH_NAMESPACE=ZSTD_
)
target_compile_options(libzstd_static PRIVATE
    /nologo /O2 /W0 /utf-8 /fp:precise
)

# ==============================================================================
# Managed Zero-CRT Proxy Loader -> src/build/version.dll (kernel32 ONLY)
# ==============================================================================
set(VERSION_THUNKS_OBJ "${CMAKE_BINARY_DIR}/version_thunks.obj")
file(RELATIVE_PATH VERSION_THUNKS_REL "${CMAKE_SOURCE_DIR}" "${VERSION_THUNKS_OBJ}")
add_custom_command(
    OUTPUT  "${VERSION_THUNKS_OBJ}"
    COMMAND ml64 /nologo /c /Fo"${VERSION_THUNKS_REL}" "sdk/engine_core/src/loader/version_thunks.asm"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    DEPENDS "${CMAKE_SOURCE_DIR}/sdk/engine_core/src/loader/version_thunks.asm"
    COMMENT "Assembling version_thunks.asm (ml64)"
)
add_library(version SHARED
    src/proxy/version_proxy.cpp
    sdk/engine_core/src/loader/version_proxy.rc
    "${VERSION_THUNKS_OBJ}"
)
target_include_directories(version PRIVATE
    "${ENGINE_CORE_DIR}/src/loader"
    "${CMAKE_SOURCE_DIR}/src/games/hoi4"
)
target_compile_definitions(version PRIVATE
    ENG_PROXY_TARGET_EXE=L"hoi4.exe"
    ENG_PROXY_PLUGIN_SUBDIR=L"plugins"
)
target_compile_options(version PRIVATE /nologo /O2 /W4 /utf-8 /GS- /EHs-c- /GR-)
target_link_options(version PRIVATE
    /NODEFAULTLIB /ENTRY:DllMain /NOIMPLIB /NOEXP /CETCOMPAT /DEBUG /OPT:REF /OPT:ICF
    "/DEF:${CMAKE_SOURCE_DIR}/sdk/engine_core/src/loader/version_proxy.def"
)
target_link_libraries(version PRIVATE kernel32)
set_target_properties(version PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OUT_DIR}"
    OUTPUT_NAME "version"
)

# ==============================================================================
# HOI4 Thin Game Plugin -> src/build/hoi4_perf_accel.dll
# ==============================================================================
add_library(hoi4_perf_accel SHARED
    src/games/hoi4/plugin_main.cpp
    src/games/hoi4/hoi4_sigs.cpp
    src/games/hoi4/hoi4_startup.cpp
    src/games/hoi4/hoi4_save_accel.cpp
    src/games/hoi4/hoi4_mp_accel.cpp
    src/games/hoi4/hoi4_threadpool.cpp
    src/games/hoi4/hoi4_frame_gov.cpp
    src/games/hoi4/hoi4_telemetry.cpp
    src/games/hoi4/hoi4_avx2_dispatch.cpp
    src/games/hoi4/hoi4_avx2_kernels.cpp
    src/games/hoi4/hoi4_sim_accel.cpp
    src/games/hoi4/hoi4_supply_pwch.cpp
    src/games/hoi4/hoi4_kswi_jit.cpp
    src/games/hoi4/hoi4_jzmc_accel.cpp
    src/games/hoi4/hoi4_unit_ai_accel.cpp
    src/games/hoi4/hoi4_render_accel.cpp
    src/games/hoi4/hoi4_late_accel.cpp
    src/games/hoi4/hoi4_lpt_sched.cpp
    src/games/hoi4/hoi4_collapse_accel.cpp
    src/games/hoi4/hoi4_tier2.cpp
    src/games/hoi4/hoi4_bench.cpp
    src/games/hoi4/hoi4_perf_accel.rc
)
target_include_directories(hoi4_perf_accel PRIVATE
    "${CMAKE_SOURCE_DIR}/src/games/hoi4"
    "${THIRD_PARTY_DIR}/zstd/lib"
)
target_link_libraries(hoi4_perf_accel PRIVATE
    perf_baseline_opts
    clausewitz_kit algo_core engine_core sig_engine
    mimalloc_static zlibstatic libdeflate_static libzstd_static
    advapi32 psapi user32
)
target_link_options(hoi4_perf_accel PRIVATE /NOIMPLIB /NOEXP /CETCOMPAT /DEBUG /OPT:REF /OPT:ICF)
if(MSVC)
    string(TOUPPER "${PDX_PGO_MODE}" _PDX_PGO_MODE_UP)
    if(_PDX_PGO_MODE_UP STREQUAL "GEN")
        target_compile_options(hoi4_perf_accel PRIVATE /GL)
        target_link_options(hoi4_perf_accel PRIVATE
            /LTCG:PGI
            "/PGD:${CMAKE_CURRENT_BINARY_DIR}/hoi4_perf_accel.pgd"
        )
    elseif(_PDX_PGO_MODE_UP STREQUAL "USE")
        target_compile_options(hoi4_perf_accel PRIVATE /GL)
        target_link_options(hoi4_perf_accel PRIVATE
            /LTCG:PGO
            "/PGD:${CMAKE_CURRENT_BINARY_DIR}/hoi4_perf_accel.pgd"
        )
    endif()
endif()
set_target_properties(hoi4_perf_accel PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OUT_DIR}"
)

set_source_files_properties(src/games/hoi4/hoi4_avx2_kernels.cpp PROPERTIES
    COMPILE_OPTIONS "/arch:AVX2"
)

# ==============================================================================
# Offline Verification Suite -> src/build/test_hoi4_offline.exe
# ==============================================================================
add_executable(test_hoi4_offline
    src/tests/test_hoi4_offline.cpp
    src/games/hoi4/hoi4_sigs.cpp
    src/games/hoi4/hoi4_startup.cpp
    src/games/hoi4/hoi4_save_accel.cpp
    src/games/hoi4/hoi4_mp_accel.cpp
    src/games/hoi4/hoi4_threadpool.cpp
    src/games/hoi4/hoi4_frame_gov.cpp
    src/games/hoi4/hoi4_telemetry.cpp
    src/games/hoi4/hoi4_avx2_dispatch.cpp
    src/games/hoi4/hoi4_avx2_kernels.cpp
    src/games/hoi4/hoi4_sim_accel.cpp
    src/games/hoi4/hoi4_supply_pwch.cpp
    src/games/hoi4/hoi4_kswi_jit.cpp
    src/games/hoi4/hoi4_jzmc_accel.cpp
    src/games/hoi4/hoi4_unit_ai_accel.cpp
    src/games/hoi4/hoi4_render_accel.cpp
    src/games/hoi4/hoi4_late_accel.cpp
    src/games/hoi4/hoi4_lpt_sched.cpp
    src/games/hoi4/hoi4_collapse_accel.cpp
    src/games/hoi4/hoi4_tier2.cpp
)
target_include_directories(test_hoi4_offline PRIVATE
    "${CMAKE_SOURCE_DIR}/src/games/hoi4"
    "${THIRD_PARTY_DIR}/zstd/lib"
)
target_link_libraries(test_hoi4_offline PRIVATE
    perf_baseline_opts
    clausewitz_kit algo_core engine_core sig_engine
    mimalloc_static zlibstatic libdeflate_static libzstd_static
    advapi32 psapi user32
)
set_target_properties(test_hoi4_offline PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OUT_DIR}"
)

