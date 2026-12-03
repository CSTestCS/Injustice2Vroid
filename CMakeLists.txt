cmake_minimum_required(VERSION 3.16)
project(Injustice2Vroid VERSION 1.0.0 LANGUAGES CXX)
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Default config.json is compiled into both the mod and the installer.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/config/config.default.json)
file(READ ${CMAKE_SOURCE_DIR}/config/config.default.json I2V_DEFAULT_CONFIG)
configure_file(${CMAKE_SOURCE_DIR}/cmake/DefaultConfig.h.in ${CMAKE_BINARY_DIR}/generated/DefaultConfig.h @ONLY)

# ---------------------------------------------------------------- core (portable)
add_library(i2v_core STATIC
  src/core/Avatar.cpp
  src/core/BoneMap.cpp
  src/core/Json.cpp
  src/core/LayoutProbe.cpp
  src/core/Profile.cpp
  src/core/ReferenceSkeleton.cpp
  src/core/Retarget.cpp
  src/core/SteamLocator.cpp
  src/core/Visemes.cpp)
target_include_directories(i2v_core PUBLIC src/core)
if(MSVC)
  target_compile_options(i2v_core PRIVATE /W4)
else()
  target_compile_options(i2v_core PRIVATE -Wall -Wextra)
endif()

option(I2V_BUILD_TESTS "Build unit tests" ON)
if(I2V_BUILD_TESTS)
  enable_testing()
  add_executable(i2v_tests tests/test_main.cpp)
  target_link_libraries(i2v_tests PRIVATE i2v_core)
  add_test(NAME i2v_tests COMMAND i2v_tests)
  # Debug tool: renders a VRM posed on the reference skeleton to a .ppm image.
  add_executable(pose_render tests/pose_render.cpp)
  target_link_libraries(pose_render PRIVATE i2v_core)
endif()

# ---------------------------------------------------------------- Windows: mod + installer
if(WIN32)
  set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
  add_library(Injustice2Vroid SHARED
    src/win/AudioCapture.cpp
    src/win/D3DCompilerShim.cpp
    src/win/DllMain.cpp
    src/win/LazyImports.cpp
    src/win/GameAdapter.cpp
    src/win/Hooks.cpp
    src/win/Mod.cpp
    src/win/Overlay.cpp
    src/win/Renderer.cpp
    src/win/Util.cpp
    src/win/dinput8.def
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp)
  set_target_properties(Injustice2Vroid PROPERTIES PREFIX "" OUTPUT_NAME "Injustice2Vroid")
  target_include_directories(Injustice2Vroid PRIVATE ${CMAKE_BINARY_DIR}/generated ${IMGUI_DIR})
  target_compile_definitions(Injustice2Vroid PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(Injustice2Vroid PRIVATE i2v_core uuid user32 imm32)
  if(MINGW)
    target_link_options(Injustice2Vroid PRIVATE -static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>
      -Wl,-Map=${CMAKE_BINARY_DIR}/Injustice2Vroid.map)
  endif()

  add_executable(Injustice2Vroid-Setup WIN32 installer/Installer.cpp installer/installer.rc)
  target_include_directories(Injustice2Vroid-Setup PRIVATE ${CMAKE_BINARY_DIR}/generated ${CMAKE_BINARY_DIR}/bin ${CMAKE_SOURCE_DIR}/installer)
  target_compile_definitions(Injustice2Vroid-Setup PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(Injustice2Vroid-Setup PRIVATE i2v_core ole32 shell32 comdlg32 advapi32 user32 uuid)
  if(MINGW)
    target_link_options(Injustice2Vroid-Setup PRIVATE -static -static-libgcc -static-libstdc++ -municode $<$<CONFIG:Release>:-s>)
  endif()
  add_dependencies(Injustice2Vroid-Setup Injustice2Vroid)
  set_source_files_properties(installer/installer.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/bin/Injustice2Vroid.dll;${CMAKE_SOURCE_DIR}/installer/installer.manifest")
endif()
