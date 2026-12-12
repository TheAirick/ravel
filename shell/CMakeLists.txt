cmake_minimum_required(VERSION 3.24)

project(ravel-shell
    VERSION 0.1.0
    DESCRIPTION "Ravel — Composed for Linux (Qt Quick / QML Wayland shell)"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Qml Quick)
find_package(Qt6 QUIET COMPONENTS WaylandClient)

qt_standard_project_setup(REQUIRES 6.8)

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
)

qt_add_qml_module(ravel-shell
    URI Ravel.Shell
    VERSION 1.0
    QML_FILES
        qml/Theme.qml
        qml/Main.qml
)

target_link_libraries(ravel-shell PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(DEFINED ENV{LADYBIRD_PREFIX} AND EXISTS "$ENV{LADYBIRD_PREFIX}/lib/liblagom-webview.so")
    message(STATUS "Detected pinned Ladybird engine prefix: $ENV{LADYBIRD_PREFIX}")
endif()
