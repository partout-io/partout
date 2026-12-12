# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

execute_process(COMMAND "${LINKER}" /dump /exports "${LIBRARY}"
    OUTPUT_VARIABLE exports RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Cannot inspect DLL exports: ${error}")
endif()
if(NOT exports MATCHES "[ \t]partout_version[ \r\n]")
    message(FATAL_ERROR "The core DLL must export the C ABI")
endif()
if(exports MATCHES "[ \t][?]" OR exports MATCHES "[ \t]pp_[A-Za-z0-9_]+[ \r\n]")
    message(FATAL_ERROR "The core DLL must not export C++ or private helpers")
endif()

execute_process(COMMAND "${LINKER}" /dump /imports "${LIBRARY}"
    OUTPUT_VARIABLE imports RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Cannot inspect core DLL imports: ${error}")
endif()
if(imports MATCHES "winrt_" OR imports MATCHES "partout-winrt" OR imports MATCHES "partout-runtime")
    message(FATAL_ERROR "The core DLL must not import the WinRT runtime")
endif()
