# Copyright (C) 2024-2026 Jelte Kruisberg
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)

project(sioyekshelf
    VERSION 0.3.0
    DESCRIPTION "In-window page-thumbnail and library browser for sioyek"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

find_package(unofficial-libmupdf CONFIG QUIET)

if(TARGET unofficial::libmupdf::libmupdf)
    set(SHELF_MUPDF unofficial::libmupdf::libmupdf)
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(MUPDF QUIET IMPORTED_TARGET mupdf)
    endif()

    if(TARGET PkgConfig::MUPDF)
        set(SHELF_MUPDF PkgConfig::MUPDF)
    else()
        find_path(MUPDF_INCLUDE_DIR NAMES mupdf/fitz.h)
        find_library(MUPDF_LIBRARY NAMES mupdf libmupdf)
        set(MUPDF_EXTRA_LIBRARIES "" CACHE STRING
            "Extra libraries to link alongside MuPDF")
        if(NOT MUPDF_INCLUDE_DIR OR NOT MUPDF_LIBRARY)
            message(FATAL_ERROR
                "MuPDF not found. Install it with pkg-config or vcpkg, "
                "or set MUPDF_INCLUDE_DIR and MUPDF_LIBRARY.")
        endif()
        add_library(ShelfMuPDF UNKNOWN IMPORTED)
        set_target_properties(ShelfMuPDF PROPERTIES
            IMPORTED_LOCATION "${MUPDF_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${MUPDF_INCLUDE_DIR}"
        )
        if(MUPDF_EXTRA_LIBRARIES)
            set_property(TARGET ShelfMuPDF APPEND PROPERTY
                INTERFACE_LINK_LIBRARIES "${MUPDF_EXTRA_LIBRARIES}")
        endif()
        set(SHELF_MUPDF ShelfMuPDF)
    endif()
endif()

qt_add_plugin(sioyekshelf
    CLASS_NAME ShelfPlugin
    src/plugin.cpp
    src/mupdf.cpp
    src/pagebrowser.cpp
    src/librarybrowser.cpp
    shelf.json
)

target_include_directories(sioyekshelf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} src)

set_target_properties(sioyekshelf PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/generic"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/generic"
)

target_link_libraries(sioyekshelf PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    ${SHELF_MUPDF}
)

target_compile_options(sioyekshelf PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W3>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
)

target_compile_definitions(sioyekshelf PRIVATE
    SIOYEK_SHELF_VERSION="${PROJECT_VERSION}"
)


# qt's own auto load  generic-plugin dir
set(SIOYEK_SHELF_PLUGIN_DIR "" CACHE PATH
    "Install directory for the sioyekshelf generic plugin")

if(NOT SIOYEK_SHELF_PLUGIN_DIR)
    if(QT6_INSTALL_PREFIX AND QT6_INSTALL_PLUGINS)
        set(_shelf_qt_plugins "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS}")
    else()
        execute_process(
            COMMAND qmake6 -query QT_INSTALL_PLUGINS
            OUTPUT_VARIABLE _shelf_qt_plugins
            OUTPUT_STRIP_TRAILING_WHITESPACE)
    endif()
    set(SIOYEK_SHELF_PLUGIN_DIR "${_shelf_qt_plugins}/generic")
endif()

install(TARGETS sioyekshelf
    LIBRARY DESTINATION "${SIOYEK_SHELF_PLUGIN_DIR}"
    RUNTIME DESTINATION "${SIOYEK_SHELF_PLUGIN_DIR}"
)
