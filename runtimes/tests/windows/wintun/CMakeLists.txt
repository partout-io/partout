add_executable(partout-wintun-settings-test
    NetworkSettingsTests.cc
    "${PROJECT_SOURCE_DIR}/src/c/portable/common.c")
target_compile_features(partout-wintun-settings-test PRIVATE cxx_std_17)
target_include_directories(partout-wintun-settings-test PRIVATE
    "${PROJECT_SOURCE_DIR}/runtimes/windows/wintun"
    "${PROJECT_SOURCE_DIR}/src/c/portable/include")
target_link_libraries(partout-wintun-settings-test PRIVATE partout-wintun-runtime partout-cpp-runtime Partout::Partout)
set_target_properties(partout-wintun-settings-test PROPERTIES
    MSVC_RUNTIME_LIBRARY MultiThreadedDLL
    MSVC_RUNTIME_CHECKS "")
add_custom_command(TARGET partout-wintun-settings-test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:partout-wintun-settings-test>
        $<TARGET_FILE_DIR:partout-wintun-settings-test>
    COMMAND_EXPAND_LISTS)
add_test(NAME partout-wintun-settings COMMAND partout-wintun-settings-test)
