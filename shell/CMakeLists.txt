cmake_minimum_required(VERSION 3.24)

project(ravel-shell
    VERSION 0.1.0
    DESCRIPTION "Ravel — Composed for Linux (Qt Quick / QML Wayland shell)"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick)
find_package(Qt6 QUIET COMPONENTS WaylandClient)

qt_standard_project_setup(REQUIRES 6.8)

include(RavelLadybird)

set_source_files_properties(qml/Theme.qml
    PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE
        QT_RESOURCE_ALIAS Theme.qml
)

set_source_files_properties(qml/Main.qml
    PROPERTIES
        QT_RESOURCE_ALIAS Main.qml
)

qt_add_executable(ravel-shell
    src/main.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/HeadlessRunner.h
    src/engine/HeadlessRunner.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/StringUtils.h
)

qt_add_qml_module(ravel-shell
    URI Ravel.Shell
    VERSION 1.0
    SOURCES
        src/engine/RavelWebViewItem.h
        src/engine/RavelWebViewItem.cpp
    QML_FILES
        qml/Theme.qml
        qml/Main.qml
)

target_include_directories(ravel-shell PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_definitions(ravel-shell PRIVATE
    "RAVEL_SHELL_VERSION=\"${PROJECT_VERSION}\""
)

target_compile_options(ravel-shell PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-shell PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

enable_testing()

add_executable(ravel-url-tests
    tests/test_url_parsing.cpp
)

target_include_directories(ravel-url-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-url-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-url-tests PRIVATE
    Qt6::Core
    Ravel::Ladybird
)

add_test(NAME ravel-url-tests COMMAND ravel-url-tests)
