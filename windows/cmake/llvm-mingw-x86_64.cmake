# Cross toolchain: build the Windows x86_64 binaries with llvm-mingw (UCRT).
# Locate it with LLVM_MINGW_ROOT, or put its bin directory on PATH.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

set(_tv_triple x86_64-w64-mingw32)
if(DEFINED ENV{LLVM_MINGW_ROOT})
  set(_tv_bin "$ENV{LLVM_MINGW_ROOT}/bin")
else()
  find_program(_tv_clang ${_tv_triple}-clang REQUIRED)
  get_filename_component(_tv_bin "${_tv_clang}" DIRECTORY)
endif()

set(CMAKE_C_COMPILER "${_tv_bin}/${_tv_triple}-clang")
set(CMAKE_CXX_COMPILER "${_tv_bin}/${_tv_triple}-clang++")
set(CMAKE_RC_COMPILER "${_tv_bin}/${_tv_triple}-windres")
set(CMAKE_AR "${_tv_bin}/llvm-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_tv_bin}/llvm-ranlib" CACHE FILEPATH "")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
