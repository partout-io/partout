# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

if(NOT PP_BUILD_LIBRARY)
    return()
endif()

set(partout_platform_target "")
set(partout_sdk_runtime_targets)

if(NOT ANDROID AND PP_BUILD_CPP_RUNTIME)
    set(partout_private_include "${CMAKE_CURRENT_BINARY_DIR}/private")
    configure_file(src/partout_helpers.h "${partout_private_include}/partout_helpers.h" COPYONLY)
    set(partout_cpp_sources
        "${PARTOUT_CPP_ROOT}/Log.cc"
        "${PARTOUT_CPP_ROOT}/Runtime.cc"
        "${PARTOUT_CPP_ROOT}/PartoutError.cc"
        "${PARTOUT_CPP_ROOT}/extensions/ModuleExtensions.cc"
        "${PARTOUT_CPP_ROOT}/extensions/ProfileExtensions.cc"
        "${PARTOUT_CPP_ROOT}/tunnel/Tunnel.cc")
    add_library(partout-cpp-runtime STATIC ${partout_cpp_sources})
    add_library(Partout::CppRuntime ALIAS partout-cpp-runtime)
    target_compile_features(partout-cpp-runtime PUBLIC cxx_std_17)
    target_compile_definitions(partout-cpp-runtime PUBLIC NOMINMAX)
    if(WIN32)
        target_compile_definitions(partout-cpp-runtime PRIVATE WIN32_LEAN_AND_MEAN)
        target_link_libraries(partout-cpp-runtime PRIVATE advapi32)
    endif()
    target_include_directories(partout-cpp-runtime SYSTEM PUBLIC
        "$<BUILD_INTERFACE:${PARTOUT_CPP_INCLUDE}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    target_link_libraries(partout-cpp-runtime PUBLIC Partout::Core Partout::Models)
    find_package(Threads REQUIRED)
    target_link_libraries(partout-cpp-runtime PRIVATE Threads::Threads)
    target_include_directories(partout-cpp-runtime PRIVATE "${partout_private_include}")
    target_precompile_headers(partout-cpp-runtime PRIVATE <partout/Json.h>)
    if(MSVC)
        target_compile_options(partout-cpp-runtime PRIVATE /EHsc /permissive- /W4)
    endif()
    list(APPEND partout_sdk_runtime_targets partout-cpp-runtime)
endif()

# C++ integration layers are linked into their consumers.
if(PP_BUILD_WINRT)
    if(CMAKE_VERSION VERSION_LESS 4.0)
        message(FATAL_ERROR "PP_BUILD_WINRT requires CMake 4.0 or newer")
    endif()
    if(NOT WIN32 OR NOT MSVC)
        message(FATAL_ERROR "PP_BUILD_WINRT requires MSVC and the Windows SDK")
    endif()

    set(PP_WINRT_BATCH_SIZE "16" CACHE STRING "VPN receive packets per flush (0 disables explicit flushes)")
    if(NOT PP_WINRT_BATCH_SIZE MATCHES "^(0|[1-9][0-9]*)$" OR PP_WINRT_BATCH_SIZE GREATER 65535)
        message(FATAL_ERROR "PP_WINRT_BATCH_SIZE must be an integer from 0 to 65535")
    endif()
    add_library(partout-winrt-runtime STATIC
        runtimes/windows/SocketPolicy.cc
        runtimes/windows/winrt/VpnChannelRuntime.cc
        runtimes/windows/winrt/WinRTTunnelStrategy.cc
        runtimes/windows/winrt/backend/Errors.cc
        runtimes/windows/winrt/backend/NetworkMonitor.cc
        runtimes/windows/winrt/backend/Platform.cc
        runtimes/windows/winrt/backend/Tun.cc
        runtimes/windows/winrt/backend/TunnelController.cc
        runtimes/windows/winrt/backend/TunSettings.cc
    )
    set(partout_platform_target partout-winrt-runtime)
    target_include_directories(partout-winrt-runtime PRIVATE "${partout_private_include}")
    target_include_directories(partout-winrt-runtime PUBLIC
        "$<BUILD_INTERFACE:${PARTOUT_CPP_INCLUDE}>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/runtimes/windows/winrt/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    target_link_libraries(partout-winrt-runtime
        PUBLIC Partout::CppRuntime windowsapp runtimeobject ws2_32 iphlpapi
        PRIVATE ole32)
    target_compile_features(partout-winrt-runtime PUBLIC cxx_std_20)
    target_compile_definitions(partout-winrt-runtime
        PUBLIC NOMINMAX
        PRIVATE WINRT_LEAN_AND_MEAN PP_WINRT_BATCH_SIZE=${PP_WINRT_BATCH_SIZE})
    target_compile_options(partout-winrt-runtime PRIVATE /EHsc /permissive- /W4)
    # Parse the common Windows projections once. Winsock must precede windows.h.
    target_precompile_headers(partout-winrt-runtime PRIVATE
        <winsock2.h>
        <winrt/Windows.Foundation.h>
        <winrt/Windows.Foundation.Collections.h>
        <winrt/Windows.Networking.h>
        <winrt/Windows.Networking.Connectivity.h>
        <winrt/Windows.Networking.Sockets.h>
        <winrt/Windows.Networking.Vpn.h>
        <winrt/Windows.Storage.Streams.h>
        <partout/Json.h>
    )
elseif(PP_BUILD_WINTUN)
    add_library(partout-wintun-runtime STATIC
        runtimes/windows/SocketPolicy.cc
        runtimes/windows/wintun/platform.c
        runtimes/windows/wintun/NetworkSettings.cc
    )
    set(partout_platform_target partout-wintun-runtime)
    target_include_directories(partout-wintun-runtime PRIVATE
        "${partout_private_include}" "${WINTUN_DIR}")
    target_compile_definitions(partout-wintun-runtime PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_features(partout-wintun-runtime PRIVATE cxx_std_17)
    target_compile_options(partout-wintun-runtime PRIVATE /EHsc)
    target_link_libraries(partout-wintun-runtime PUBLIC Partout::CppRuntime
        PRIVATE ole32 iphlpapi ws2_32)
elseif(ANDROID)
    add_library(partout-android-runtime STATIC
        runtimes/android/native/jni.c
        runtimes/android/native/partout_jni.c
        runtimes/android/native/platform.c
    )
    set_target_properties(partout-android-runtime PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden
    )
    target_link_libraries(partout-android-runtime PUBLIC Partout::Headers PRIVATE android log)
elseif(UNIX)
    add_library(partout-posix-runtime STATIC
        runtimes/posix/platform.c
    )
    target_link_libraries(partout-posix-runtime PUBLIC Partout::Core)
    set(partout_platform_target partout-posix-runtime)
endif()

if(partout_platform_target)
    add_library(Partout::Platform ALIAS ${partout_platform_target})
    if(NOT PP_BUILD_WINRT)
        target_include_directories(${partout_platform_target} PUBLIC
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/runtimes/include>"
            "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    endif()
    list(APPEND partout_sdk_runtime_targets ${partout_platform_target})
endif()

foreach(target IN LISTS partout_sdk_runtime_targets)
    set_target_properties(${target} PROPERTIES
        UNITY_BUILD OFF
        POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        MSVC_RUNTIME_LIBRARY MultiThreadedDLL
        MSVC_RUNTIME_CHECKS "")
endforeach()
