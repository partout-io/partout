add_executable(partout-wintun-settings-test NetworkSettingsTests.cc)
target_compile_features(partout-wintun-settings-test PRIVATE cxx_std_17)
target_include_directories(partout-wintun-settings-test PRIVATE
    "${PROJECT_SOURCE_DIR}/runtimes/windows/wintun"
    "${PROJECT_SOURCE_DIR}/src/c/portable/include")
# Private runtime code and its internal core bridges must share one logger.
add_dependencies(partout-wintun-settings-test partout-zig)
target_link_libraries(partout-wintun-settings-test PRIVATE
    partout-wintun-runtime partout-cpp-runtime
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,${PARTOUT_ZIG_LIBRARY}>"
    ${PARTOUT_CORE_LIBRARIES}
    bcrypt msvcrt ntdll ole32 pathcch ws2_32)
set_target_properties(partout-wintun-settings-test PROPERTIES
    MSVC_RUNTIME_LIBRARY MultiThreadedDLL
    MSVC_RUNTIME_CHECKS "")
foreach(runtime IN LISTS PARTOUT_RUNTIME_LIBRARIES)
    add_custom_command(TARGET partout-wintun-settings-test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${runtime}> $<TARGET_FILE_DIR:partout-wintun-settings-test>)
endforeach()
add_test(NAME partout-wintun-settings COMMAND partout-wintun-settings-test)
