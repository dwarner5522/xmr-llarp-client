cmake_minimum_required(VERSION 3.16)
project(ARM-xmr-miner VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

# Target CPU for the RandomX core:
#   native  - the machine you build on (recommended when building on the Orange Pi itself)
#   rk3588  - Rockchip RK3588/RK3588S (Orange Pi 5 family), for cross-compiling or portable binaries
#   default - any ARMv8-A CPU with the crypto extensions
set(ARCH "native" CACHE STRING "RandomX target CPU: native, rk3588 or default")
set_property(CACHE ARCH PROPERTY STRINGS native rk3588 default)

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" AXM_PROCESSOR)
if(NOT AXM_PROCESSOR MATCHES "^(aarch64|arm64|armv8)")
  message(WARNING "ARM-xmr-miner targets 64-bit ARM (aarch64); building for '${CMAKE_SYSTEM_PROCESSOR}' "
                  "is supported for development and testing only.")
endif()

# --- RandomX 1.2.1 (BSD-3-Clause, vendored; ARM64 JIT included) -------------
add_subdirectory(third_party/randomx EXCLUDE_FROM_ALL)

# --- ARM-xmr-miner ------------------------------------------------------------
add_executable(arm-xmr-miner
  src/main.cpp
  src/Api.cpp
  src/Config.cpp
  src/Log.cpp
  src/Miner.cpp
  src/Platform.cpp
  src/PoolManager.cpp
  src/Setup.cpp
  src/Util.cpp
  src/hash/RandomXHasher.cpp
  src/net/Socket.cpp
  src/net/Stratum.cpp)

target_include_directories(arm-xmr-miner PRIVATE src third_party third_party/randomx/src)
target_compile_options(arm-xmr-miner PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2 -Wall -Wextra -Wno-unused-parameter>)
target_compile_definitions(arm-xmr-miner PRIVATE AXM_VERSION="${PROJECT_VERSION}")
target_link_libraries(arm-xmr-miner PRIVATE randomx OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

install(TARGETS arm-xmr-miner RUNTIME DESTINATION bin)

# --- Shared library used only by tests/mock_pool.py to verify shares ---------
add_library(axm_testhash SHARED EXCLUDE_FROM_ALL tests/testhash.cpp)
target_include_directories(axm_testhash PRIVATE third_party/randomx/src)
target_link_libraries(axm_testhash PRIVATE randomx)
