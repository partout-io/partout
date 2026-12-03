# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

if(NOT PP_BUILD_LIBRARY)
    return()
endif()

set_source_files_properties("${PARTOUT_ZIG_LIBRARY}" PROPERTIES GENERATED TRUE)
add_library(partout SHARED "${PARTOUT_ZIG_LIBRARY}")
if(MSVC)
    # Visual Studio needs a compiled source to run the DLL linker.
    set(partout_link_source "${CMAKE_CURRENT_BINARY_DIR}/PartoutLink.c")
    file(CONFIGURE OUTPUT "${partout_link_source}"
        CONTENT "typedef int PartoutLink;\n" @ONLY)
    target_sources(partout PRIVATE "${partout_link_source}")
endif()
set_target_properties(partout PROPERTIES
    LINKER_LANGUAGE C
    LIBRARY_OUTPUT_DIRECTORY "${PP_BUILD_OUTPUT}/partout/lib/${PARTOUT_OUTPUT_CONFIG}$<0:>"
    RUNTIME_OUTPUT_DIRECTORY "${PP_BUILD_OUTPUT}/partout/bin/${PARTOUT_OUTPUT_CONFIG}$<0:>"
    ARCHIVE_OUTPUT_DIRECTORY "${PP_BUILD_OUTPUT}/partout/lib/${PARTOUT_OUTPUT_CONFIG}$<0:>"
    LINK_DEPENDS "${PARTOUT_ZIG_LIBRARY}"
)
add_dependencies(partout partout-zig)
add_library(Partout::Partout ALIAS partout)
target_link_libraries(partout INTERFACE Partout::Headers)
target_link_libraries(partout PRIVATE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,${PARTOUT_ZIG_LIBRARY}>"
    ${PARTOUT_CORE_LIBRARIES}
)

# Embed the runtime implementations. Their Partout::Models dependency is linked
# normally, and propagated to consumers below, rather than force-loaded here.
foreach(target IN LISTS partout_runtime_targets)
    set_target_properties(${target} PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    target_link_libraries(partout PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,${target}>")
    if(partout_export_cpp_abi)
        foreach(property IN ITEMS INCLUDE_DIRECTORIES COMPILE_FEATURES COMPILE_DEFINITIONS LINK_LIBRARIES)
            get_target_property(requirements ${target} INTERFACE_${property})
            if(requirements)
                set_property(TARGET partout APPEND PROPERTY INTERFACE_${property} "${requirements}")
            endif()
        endforeach()
    endif()
    if(MSVC AND partout_export_cpp_abi)
        target_compile_definitions(${target} PRIVATE PARTOUT_API_BUILD_DLL)
    endif()
endforeach()

if(TARGET partout-models)
    set_target_properties(partout PROPERTIES LINKER_LANGUAGE CXX)
endif()

set(partout_exports)
if(partout_export_c_abi)
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/src/partout.exports" partout_exports REGEX "^partout_")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/partout.exports)
endif()

if(APPLE)
    set(PP_BUILD_APPLE_INSTALL_NAME "@rpath/libpartout.dylib" CACHE STRING
        "Install name for the Apple shared library"
    )
    set_target_properties(partout PROPERTIES NO_SONAME TRUE)
    target_link_options(partout PRIVATE
        "LINKER:-install_name,${PP_BUILD_APPLE_INSTALL_NAME}"
        "LINKER:-compatibility_version,1.0.0" "LINKER:-current_version,1.0.0"
        "LINKER:-dead_strip" "LINKER:-rpath,@loader_path"
    )
    target_link_libraries(partout PRIVATE "-framework CoreFoundation" "-framework Security")
    set(partout_apple_exports ${partout_exports})
    list(TRANSFORM partout_apple_exports PREPEND "_")
    if(partout_export_cpp_abi)
        # Allow ordinary and const Partout members, including nested namespaces.
        # Hidden visibility still excludes unannotated runtime implementations.
        # Mach-O adds an underscore to these Itanium C++ ABI symbols:
        # _ZTI = typeinfo object, _ZTS = typeinfo name, _ZTV = virtual table.
        # N7Partout matches types in the Partout namespace, including nested namespaces.
        # Keep visible type metadata exported so consumers can catch exceptions thrown
        # by the dylib; member exports alone are insufficient. Hidden types stay hidden.
        list(APPEND partout_apple_exports
            "__ZN7Partout*" "__ZNK7Partout*"
            "__ZTIN7Partout*" "__ZTSN7Partout*" "__ZTVN7Partout*")
    endif()
    if(partout_apple_exports)
        list(JOIN partout_apple_exports "\n" partout_apple_exports)
        set(partout_apple_exports_file "${CMAKE_CURRENT_BINARY_DIR}/partout.exports")
        file(CONFIGURE OUTPUT "${partout_apple_exports_file}"
            CONTENT "@partout_apple_exports@\n" @ONLY)
        target_link_options(partout PRIVATE
            "LINKER:-exported_symbols_list,${partout_apple_exports_file}")
        set_property(TARGET partout APPEND PROPERTY LINK_DEPENDS "${partout_apple_exports_file}")
    else()
        target_link_options(partout PRIVATE "LINKER:-no_exported_symbols")
    endif()
endif()

if(WIN32)
    # Match the DLL architecture to the configured native toolchain.
    target_link_options(partout PRIVATE "LINKER:/MACHINE:${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
    set_target_properties(partout ${partout_runtime_targets} PROPERTIES
        MSVC_RUNTIME_LIBRARY MultiThreadedDLL MSVC_RUNTIME_CHECKS "")
    if(partout_export_cpp_abi)
        target_compile_definitions(partout INTERFACE PARTOUT_API_USE_DLL)
    endif()
    set_target_properties(partout PROPERTIES
        PDB_OUTPUT_DIRECTORY "${PP_BUILD_OUTPUT}/partout/bin/${PARTOUT_OUTPUT_CONFIG}$<0:>"
        WINDOWS_EXPORT_ALL_SYMBOLS OFF
    )
    # C++ exports are annotated in the static runtime implementations.
    foreach(symbol IN LISTS partout_exports)
        target_link_options(partout PRIVATE "LINKER:/EXPORT:${symbol}")
    endforeach()
    target_link_libraries(partout PRIVATE msvcrt bcrypt ole32 ws2_32 ntdll)
elseif(NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(partout PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
    set_target_properties(partout PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    target_link_options(partout PRIVATE "LINKER:-z,defs")
    # Android exports only the Zig C ABI and JNI entry points.
    if(ANDROID)
        target_link_libraries(partout PRIVATE android)
        set(PARTOUT_JNI_PREFIX "Java_io_partout_")
        list(APPEND partout_exports JNI_OnLoad "${PARTOUT_JNI_PREFIX}*")
        list(JOIN partout_exports "; " partout_elf_exports)
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/partout.map"
            CONTENT "{ global: @partout_elf_exports@; local: *; };\n" @ONLY
        )
        target_link_options(partout PRIVATE
            "LINKER:--version-script,${CMAKE_CURRENT_BINARY_DIR}/partout.map"
        )
        set_property(TARGET partout APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/partout.map")
        set(partout_jni_check "${CMAKE_CURRENT_SOURCE_DIR}/runtimes/android/verify-jni.cmake")
        set_property(TARGET partout APPEND PROPERTY LINK_DEPENDS "${partout_jni_check}")
        add_custom_command(TARGET partout POST_BUILD
            COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DLIBRARY=$<TARGET_FILE:partout>"
                "-DJNI_PREFIX=${PARTOUT_JNI_PREFIX}"
                -P "${partout_jni_check}"
            COMMENT "Verifying Android JNI exports"
            VERBATIM)
    endif()
endif()
