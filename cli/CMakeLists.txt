# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

cmake_minimum_required(VERSION 3.28)
project(PartoutCLI LANGUAGES C CXX)
include(GNUInstallDirs)

set(PP_BUILD_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lib")
set(PP_BUILD_MODELS OFF)
set(PP_BUILD_USE_OPENVPN ON)
set(PP_BUILD_USE_WIREGUARD ON)
set(PP_BUILD_USE_OPENSSL ON)
set(PP_BUILD_USE_MBEDTLS ON)
set(PP_BUILD_VENDOR_PREBUILT_URL "https://github.com/partout-io/prebuilts/releases/download/0.8.3")
if(WIN32)
    set(PP_BUILD_WINRT OFF)
    set(PP_BUILD_WINTUN ON)
endif()

# Enable install stripping for our built targets; imported vendors stay untouched.
if(UNIX)
    install(CODE "
        if(CMAKE_INSTALL_CONFIG_NAME MATCHES \"^(Release|MinSizeRel)$\")
            set(CMAKE_INSTALL_DO_STRIP TRUE)
        endif()
    ")
endif()

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." partout)

add_executable(partout-cli main.c)
set_target_properties(partout-cli PROPERTIES
    OUTPUT_NAME partout
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
)

target_link_libraries(partout-cli PRIVATE Partout::Partout)
if(MSVC)
    target_link_options(partout-cli PRIVATE
        "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
if(APPLE)
    set_target_properties(partout-cli PROPERTIES
        INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set_target_properties(partout-cli PROPERTIES
        INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()

# Partout installs the core and selected vendor runtimes into the same prefix.
install(TARGETS partout-cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
