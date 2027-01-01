# A Windows x86_64 build made on another system (ghc.py build --windows):
# llvm-mingw's clang from GHC_CROSS_BIN, with the Windows headers and
# libraries it carries, as the Windows build itself uses. From the
# environment, so CMake's own test compiles see it too.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER "$ENV{GHC_CROSS_BIN}/x86_64-w64-mingw32-clang")
set(CMAKE_CXX_COMPILER "$ENV{GHC_CROSS_BIN}/x86_64-w64-mingw32-clang++")
set(CMAKE_RC_COMPILER "$ENV{GHC_CROSS_BIN}/x86_64-w64-mingw32-windres")
set(CMAKE_AR "$ENV{GHC_CROSS_BIN}/llvm-ar")
set(CMAKE_RANLIB "$ENV{GHC_CROSS_BIN}/llvm-ranlib")

# Libraries and headers from llvm-mingw's alone; programs from this system.
set(CMAKE_FIND_ROOT_PATH "$ENV{GHC_CROSS_BIN}/../x86_64-w64-mingw32")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
