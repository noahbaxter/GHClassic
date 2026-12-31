# A Linux x86_64 build made on another system (ghc.py build --linux): clang
# and lld from GHC_CROSS_BIN, against GHC_SYSROOT, Ubuntu 22.04's libraries
# (tools/sysroot.py), the release baseline. From the environment, so CMake's
# own test compiles see them too.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_SYSROOT "$ENV{GHC_SYSROOT}")

set(CMAKE_C_COMPILER "$ENV{GHC_CROSS_BIN}/clang")
set(CMAKE_CXX_COMPILER "$ENV{GHC_CROSS_BIN}/clang++")
set(CMAKE_C_COMPILER_TARGET x86_64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET x86_64-linux-gnu)
set(CMAKE_AR "$ENV{GHC_CROSS_BIN}/llvm-ar")
set(CMAKE_RANLIB "$ENV{GHC_CROSS_BIN}/llvm-ranlib")
foreach(KIND EXE SHARED MODULE)
    set(CMAKE_${KIND}_LINKER_FLAGS_INIT "-fuse-ld=lld")
endforeach()

# Libraries and headers from the sysroot alone; programs from this system.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
