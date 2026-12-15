# RavelLadybird.cmake — Clean imported CMake target for pinned upstream Ladybird SDK
#
# Links directly against prebuilt liblagom-*.so libraries in $LADYBIRD_SDK_DIR
# (avoiding broken build-time targets such as Lagom::GenericClangPlugin in
# upstream ladybirdTargets.cmake) and embeds the SDK's library rpath.

include_guard(GLOBAL)

if(NOT DEFINED RAVEL_LADYBIRD_SDK_DIR OR RAVEL_LADYBIRD_SDK_DIR STREQUAL "")
    if(DEFINED ENV{LADYBIRD_SDK_DIR} AND NOT "$ENV{LADYBIRD_SDK_DIR}" STREQUAL "")
        set(RAVEL_LADYBIRD_SDK_DIR "$ENV{LADYBIRD_SDK_DIR}")
    elseif(DEFINED ENV{LADYBIRD_PREFIX} AND NOT "$ENV{LADYBIRD_PREFIX}" STREQUAL "")
        set(RAVEL_LADYBIRD_SDK_DIR "$ENV{LADYBIRD_PREFIX}")
    endif()
endif()

if(NOT RAVEL_LADYBIRD_SDK_DIR OR NOT EXISTS "${RAVEL_LADYBIRD_SDK_DIR}/include/LibWebView/ViewImplementation.h")
    message(FATAL_ERROR
        "RavelLadybird: LADYBIRD_SDK_DIR is not set or incomplete ('${RAVEL_LADYBIRD_SDK_DIR}'). "
        "Run CMake inside 'nix develop' or pass -DRAVEL_LADYBIRD_SDK_DIR=/path/to/ladybird-sdk.")
endif()

set(RAVEL_LADYBIRD_INCLUDE_DIR "${RAVEL_LADYBIRD_SDK_DIR}/include")
set(RAVEL_LADYBIRD_LIB_DIR "${RAVEL_LADYBIRD_SDK_DIR}/lib")
set(RAVEL_LADYBIRD_LIBEXEC_DIR "${RAVEL_LADYBIRD_SDK_DIR}/libexec")

set(RAVEL_LADYBIRD_RUNTIME_PREFIX "" CACHE PATH
    "Final install prefix of the Ladybird engine when the SDK is staged elsewhere (distro packages). Empty = the SDK dir.")
if(RAVEL_LADYBIRD_RUNTIME_PREFIX)
    set(_ravel_ladybird_runtime_lib "${RAVEL_LADYBIRD_RUNTIME_PREFIX}/lib")
    set(_ravel_ladybird_runtime_libexec "${RAVEL_LADYBIRD_RUNTIME_PREFIX}/libexec")
else()
    set(_ravel_ladybird_runtime_lib "${RAVEL_LADYBIRD_LIB_DIR}")
    set(_ravel_ladybird_runtime_libexec "${RAVEL_LADYBIRD_LIBEXEC_DIR}")
endif()

set(_ravel_ladybird_libs
    lagom-webview
    lagom-webcommon
    lagom-compositing
    lagom-requests
    lagom-gfx
    lagom-ipc
    lagom-url
    lagom-core
    lagom-ak
    lagom-filesystem
    lagom-http
    lagom-devtools
    lagom-database
    lagom-threading
    lagom-unicode
)

set(_ravel_ladybird_lib_paths "")
foreach(_lib IN LISTS _ravel_ladybird_libs)
    set(_candidate "${RAVEL_LADYBIRD_LIB_DIR}/lib${_lib}.so")
    if(NOT EXISTS "${_candidate}")
        message(FATAL_ERROR "RavelLadybird: required shared library missing: ${_candidate}")
    endif()
    list(APPEND _ravel_ladybird_lib_paths "${_candidate}")
endforeach()

if(NOT TARGET Ravel::Ladybird)
    add_library(Ravel::Ladybird INTERFACE IMPORTED)

    target_include_directories(Ravel::Ladybird INTERFACE
        "${RAVEL_LADYBIRD_INCLUDE_DIR}"
        "${RAVEL_LADYBIRD_INCLUDE_DIR}/Libraries"
        "${RAVEL_LADYBIRD_INCLUDE_DIR}/Services"
    )

    target_link_libraries(Ravel::Ladybird INTERFACE
        ${_ravel_ladybird_lib_paths}
    )

    target_link_options(Ravel::Ladybird INTERFACE
        "-Wl,-rpath,${_ravel_ladybird_runtime_lib}"
        "-Wl,-rpath-link,${RAVEL_LADYBIRD_LIB_DIR}"
    )

    set(_ravel_ladybird_compile_defs
        # Match Linux liblagom-gfx.so ABI for Gfx::SharedImage / Gfx::SharedImageBuffer / VulkanContext layout.
        USE_VULKAN=1
        USE_VULKAN_DMABUF_IMAGES=1
        "RAVEL_DEFAULT_LADYBIRD_LIBEXEC_DIR=\"${_ravel_ladybird_runtime_libexec}\""
    )

    # Propagate ABI-affecting interface definitions exported by upstream ladybirdTargets.cmake
    # (e.g. LADYBIRD_HAS_UPDATE_CHECK, which changes WebView::Application and Settings vtables/layout).
    set(_ravel_ladybird_targets_file "${RAVEL_LADYBIRD_SDK_DIR}/share/Ladybird/ladybirdTargets.cmake")
    if(EXISTS "${_ravel_ladybird_targets_file}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ravel_ladybird_targets_file}")
        file(READ "${_ravel_ladybird_targets_file}" _ravel_ladybird_targets_content)
        if(_ravel_ladybird_targets_content MATCHES "LADYBIRD_HAS_UPDATE_CHECK")
            list(APPEND _ravel_ladybird_compile_defs LADYBIRD_HAS_UPDATE_CHECK)
        endif()
    endif()

    target_compile_definitions(Ravel::Ladybird INTERFACE
        ${_ravel_ladybird_compile_defs}
    )
endif()

message(STATUS "RavelLadybird: using pinned SDK at ${RAVEL_LADYBIRD_SDK_DIR}")
