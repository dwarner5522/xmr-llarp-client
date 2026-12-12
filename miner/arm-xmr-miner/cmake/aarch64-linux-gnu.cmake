# Cross-compile ARM-xmr-miner for 64-bit ARM Linux (e.g. Orange Pi 5) from an x86-64 PC.
#
#   sudo apt install g++-aarch64-linux-gnu        # plus libssl-dev:arm64 (multiarch) for OpenSSL
#   cmake -S . -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake -DARCH=rk3588
#   cmake --build build-arm64 -j
#
# AXM_CROSS_ROOT can point at an extracted toolchain/sysroot tree instead of /,
# and AXM_CROSS_GCC_VERSION selects a versioned compiler (e.g. 13 -> aarch64-linux-gnu-gcc-13).

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(AXM_CROSS_ROOT "$ENV{AXM_CROSS_ROOT}" CACHE PATH "Root of an extracted cross toolchain (empty = /)")
set(AXM_CROSS_GCC_VERSION "$ENV{AXM_CROSS_GCC_VERSION}" CACHE STRING "Versioned compiler suffix, e.g. 13")
set(_suffix "")
if(AXM_CROSS_GCC_VERSION)
  set(_suffix "-${AXM_CROSS_GCC_VERSION}")
endif()

set(CMAKE_C_COMPILER "${AXM_CROSS_ROOT}/usr/bin/aarch64-linux-gnu-gcc${_suffix}")
set(CMAKE_CXX_COMPILER "${AXM_CROSS_ROOT}/usr/bin/aarch64-linux-gnu-g++${_suffix}")

if(AXM_CROSS_ROOT)
  # OpenSSL from libssl-dev:arm64 lives in the multiarch directories of the extracted tree.
  set(OPENSSL_INCLUDE_DIR "${AXM_CROSS_ROOT}/usr/include")
  set(OPENSSL_CRYPTO_LIBRARY "${AXM_CROSS_ROOT}/usr/lib/aarch64-linux-gnu/libcrypto.so")
  set(OPENSSL_SSL_LIBRARY "${AXM_CROSS_ROOT}/usr/lib/aarch64-linux-gnu/libssl.so")
  include_directories(SYSTEM "${AXM_CROSS_ROOT}/usr/include/aarch64-linux-gnu")
  set(CMAKE_FIND_ROOT_PATH "${AXM_CROSS_ROOT}/usr/aarch64-linux-gnu" "${AXM_CROSS_ROOT}")
else()
  set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
