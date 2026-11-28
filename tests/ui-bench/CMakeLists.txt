# Medição do painel Qt fora do OBS (Linux). Uso: cmake -S tests/ui-bench -B /tmp/uib && cmake --build /tmp/uib
cmake_minimum_required(VERSION 3.20)
project(ui-bench CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_BUILD_TYPE Release)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
set(R ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
file(GLOB CORE ${R}/core/*.cpp)
add_executable(ui-bench main.cpp stubs.cpp ${CORE} ${R}/platform/joystick-dinput.cpp
  ${R}/plugin/config-store.cpp ${R}/plugin/plugin-state.cpp ${R}/plugin/ptz-dock.cpp ${R}/plugin/settings-dialog.cpp
  ${R}/plugin/plugin-state.hpp ${R}/plugin/ptz-dock.hpp ${R}/plugin/settings-dialog.hpp)
target_include_directories(ui-bench PRIVATE ${R} /usr/include/obs)
target_link_libraries(ui-bench Qt6::Widgets pthread)
