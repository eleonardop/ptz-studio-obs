cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)
option(BUILD_CORE_TESTS "Compilar os testes da lógica" ON)

include(compilerconfig)
include(defaults)
include(helpers)

# Núcleo (sem Qt e sem OBS): protocolo, movimento, controle, rede
add_library(ptz-core STATIC)
target_sources(
  ptz-core
  PRIVATE
    src/core/visca.cpp
    src/core/settings.cpp
    src/core/motion.cpp
    src/core/input.cpp
    src/core/controller.cpp
    src/core/net.cpp
    src/core/engine.cpp
    src/core/perf.cpp
    src/core/features.cpp
    src/platform/joystick-dinput.cpp
)
set_property(TARGET ptz-core PROPERTY POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  target_link_libraries(ptz-core PRIVATE ws2_32 dinput8 dxguid)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(ptz-core PUBLIC Threads::Threads)
endif()

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs ptz-core)

find_package(obs-frontend-api REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)

find_package(Qt6 REQUIRED COMPONENTS Widgets Core)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
target_compile_options(
  ${CMAKE_PROJECT_NAME}
  PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
)
set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.cpp
    src/plugin/config-store.cpp
    src/plugin/plugin-state.cpp
    src/plugin/ptz-dock.cpp
    src/plugin/settings-dialog.cpp
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

if(BUILD_CORE_TESTS)
  add_executable(ptz-core-tests tests/core-tests.cpp)
  target_link_libraries(ptz-core-tests PRIVATE ptz-core)
  set_target_properties(ptz-core-tests PROPERTIES FOLDER tests)
endif()
