# Testes do lado OBS/Qt do plug-in (painel, proteção de cena, gravação das configurações), fora do OBS:
# as funções do OBS são simuladas (stubs.cpp) e o Qt roda sem tela (QT_QPA_PLATFORM=offscreen).
# Uso (Linux, com qt6-base-dev e libobs-dev):
#   cmake -S tests/plugin-tests -B /tmp/pt && cmake --build /tmp/pt && QT_QPA_PLATFORM=offscreen /tmp/pt/plugin-tests
cmake_minimum_required(VERSION 3.20)
project(plugin-tests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets Test)
find_package(Threads REQUIRED)
set(R ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
file(GLOB CORE ${R}/core/*.cpp)
add_executable(plugin-tests main.cpp stubs.cpp ${CORE} ${R}/platform/joystick-dinput.cpp
  ${R}/plugin/config-store.cpp ${R}/plugin/plugin-state.cpp ${R}/plugin/ptz-dock.cpp ${R}/plugin/settings-dialog.cpp
  ${R}/plugin/plugin-state.hpp ${R}/plugin/ptz-dock.hpp ${R}/plugin/settings-dialog.hpp)
target_include_directories(plugin-tests PRIVATE ${R} /usr/include/obs)
target_compile_options(plugin-tests PRIVATE -Wall -Wextra)
target_link_libraries(plugin-tests Qt6::Widgets Qt6::Test Threads::Threads)
