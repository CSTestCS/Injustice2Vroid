# Cross-compile the Windows mod and installer from Linux:
#   cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake -DI2V_BUILD_TESTS=OFF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(TOOLCHAIN_PREFIX x86_64-w64-mingw32)
# The win32 threading flavour (GCC 13+ implements std::thread / std::mutex on
# native Win32 primitives) avoids bundling winpthreads, whose TLS callbacks and
# global state run inside the game's threads from the moment the DLL loads.
find_program(_win32_cxx ${TOOLCHAIN_PREFIX}-g++-win32)
find_program(_win32_cc ${TOOLCHAIN_PREFIX}-gcc-win32)
if(_win32_cxx)
  set(CMAKE_CXX_COMPILER ${_win32_cxx})
  if(_win32_cc)
    set(CMAKE_C_COMPILER ${_win32_cc})
  endif()
else()
  set(CMAKE_CXX_COMPILER ${TOOLCHAIN_PREFIX}-g++)
endif()
set(CMAKE_RC_COMPILER ${TOOLCHAIN_PREFIX}-windres)
set(CMAKE_FIND_ROOT_PATH /usr/${TOOLCHAIN_PREFIX})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
