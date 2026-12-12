cmake_minimum_required(VERSION 3.16)
project(BRSMiner VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(BRS_ENABLE_CUDA "Build the NVIDIA GPU backend when the CUDA toolkit is available" ON)
if(BRS_ENABLE_CUDA)
  include(CheckLanguage)
  check_language(CUDA)
endif()
if(BRS_ENABLE_CUDA AND CMAKE_CUDA_COMPILER)
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    # Turing, Ampere, Ada; PTX for newer GPUs is JIT-compiled from the last entry.
    set(CMAKE_CUDA_ARCHITECTURES 75-real 80-real 86-real 89)
  endif()
  enable_language(CUDA)
  find_package(CUDAToolkit REQUIRED)
  set(BRS_CUDA ON)
endif()

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

# --- RandomX (BSD-3-Clause, vendored, with a small 1 GB page patch) ---------
set(ARCH "native" CACHE STRING "RandomX target architecture")
add_subdirectory(third_party/randomx EXCLUDE_FROM_ALL)

# --- yespower 1.0.1 (permissive license, vendored) ---------------------------
add_library(yespower STATIC
  third_party/yespower/yespower-opt.c
  third_party/yespower/sha256.c)
target_include_directories(yespower PUBLIC third_party/yespower)
target_compile_options(yespower PRIVATE -O2 -fomit-frame-pointer -w)
if(ARCH STREQUAL "native")  # xmr-llarp-client: portable builds (ARCH=default) for releases
  target_compile_options(yespower PRIVATE -march=native)
endif()

# --- BLAKE3 (CC0 / Apache-2.0, vendored official C implementation) ---------
enable_language(ASM)
add_library(blake3 STATIC
  third_party/blake3/blake3.c
  third_party/blake3/blake3_dispatch.c
  third_party/blake3/blake3_portable.c
  third_party/blake3/blake3_sse2_x86-64_unix.S
  third_party/blake3/blake3_sse41_x86-64_unix.S
  third_party/blake3/blake3_avx2_x86-64_unix.S
  third_party/blake3/blake3_avx512_x86-64_unix.S)
target_include_directories(blake3 PUBLIC third_party/blake3)
target_compile_options(blake3 PRIVATE $<$<COMPILE_LANGUAGE:C>:-O3>)

# --- VerusHash 2.2 core (Haraka: MIT; VerusCLHash: MIT / Apache-2.0) ---------
add_library(verus STATIC
  third_party/verus/haraka.c
  third_party/verus/verus_clhash.cpp)
target_include_directories(verus PUBLIC third_party/verus)
target_compile_options(verus PRIVATE -O3 -maes -mpclmul -msse4.1 -mavx -w)
set_source_files_properties(src/hash/VerusHash.cpp PROPERTIES COMPILE_OPTIONS "-O3;-maes;-mpclmul;-msse4.1;-mavx;-Wno-strict-aliasing")

# --- BRSMiner ---------------------------------------------------------------
add_executable(brsminer
  src/main.cpp
  src/Algorithms.cpp
  src/Api.cpp
  src/Config.cpp
  src/Gpu.cpp
  src/HugePages.cpp
  src/Log.cpp
  src/Miner.cpp
  src/Msr.cpp
  src/PearlTune.cpp
  src/Platform.cpp
  src/PoolManager.cpp
  src/Setup.cpp
  src/Util.cpp
  src/hash/RandomXHasher.cpp
  src/hash/VerusHash.cpp
  src/hash/VerusWork.cpp
  src/hash/YespowerHasher.cpp
  src/net/Socket.cpp
  src/net/Stratum.cpp
  src/gpu/GpuMiner.cpp
  src/gpu/Nvml.cpp
  src/pearl/PearlCore.cpp
  src/pearl/PearlEngine.cpp)

if(BRS_CUDA)
  target_sources(brsminer PRIVATE src/gpu/cuda/Device.cu src/gpu/cuda/Quantus.cu src/gpu/cuda/Pearl.cu src/gpu/cuda/Verus.cu)
  target_link_libraries(brsminer PRIVATE CUDA::cudart_static)
  set_target_properties(brsminer PROPERTIES CUDA_STANDARD 17)
  # CUTLASS (BSD-3, vendored headers) provides the Pearl GEMM mainloop.
  target_include_directories(brsminer PRIVATE third_party/cutlass/include)
  target_compile_options(brsminer PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:-O3 --use_fast_math -diag-suppress 177,20012,20013,20014,20015>)
  message(STATUS "BRSMiner: CUDA GPU backend enabled (${CMAKE_CUDA_ARCHITECTURES})")
else()
  target_sources(brsminer PRIVATE src/gpu/CudaStub.cpp)
  message(STATUS "BRSMiner: CUDA not found, building CPU-only")
endif()

target_include_directories(brsminer PRIVATE src third_party third_party/randomx/src)
target_compile_options(brsminer PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2 -Wall -Wextra -Wno-unused-parameter>)
target_compile_definitions(brsminer PRIVATE BRS_VERSION="${PROJECT_VERSION}")
target_link_libraries(brsminer PRIVATE randomx yespower blake3 verus OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})

# --- Shared libraries used only by tests/mock_pool.py to verify shares --------
add_library(brs_testhash SHARED EXCLUDE_FROM_ALL tests/testhash.cpp)
target_include_directories(brs_testhash PRIVATE src third_party third_party/randomx/src)
target_link_libraries(brs_testhash PRIVATE yespower randomx verus)
target_sources(brs_testhash PRIVATE src/hash/VerusHash.cpp)
set_target_properties(brs_testhash PROPERTIES LINKER_LANGUAGE CXX)
