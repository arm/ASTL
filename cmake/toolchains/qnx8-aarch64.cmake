# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
#
# SPDX-License-Identifier: Apache-2.0

set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_VERSION 8.0)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if("$ENV{QNX_HOST}" STREQUAL "" OR "$ENV{QNX_TARGET}" STREQUAL "")
  message(FATAL_ERROR "Source the QNX SDP 8 qnxsdp-env.sh script before configuring ASTL.")
endif()

set(CMAKE_C_COMPILER "$ENV{QNX_HOST}/usr/bin/qcc")
set(CMAKE_C_COMPILER_TARGET gcc_ntoaarch64le)
set(CMAKE_CXX_COMPILER "$ENV{QNX_HOST}/usr/bin/q++")
set(CMAKE_CXX_COMPILER_TARGET gcc_ntoaarch64le_cxx)
set(CMAKE_SYSROOT "$ENV{QNX_TARGET}")

# Keep caller-provided roots for QNX dependencies installed outside the SDK.
list(APPEND CMAKE_FIND_ROOT_PATH "$ENV{QNX_TARGET}")
list(REMOVE_DUPLICATES CMAKE_FIND_ROOT_PATH)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Expose QNX's POSIX interfaces without replacing caller-provided flags.
foreach(_astl_qnx_flags_variable CMAKE_C_FLAGS_INIT CMAKE_CXX_FLAGS_INIT)
  if(NOT "${${_astl_qnx_flags_variable}}" MATCHES "(^|[ \t])-D_QNX_SOURCE([= \t]|$)")
    string(APPEND ${_astl_qnx_flags_variable} " -D_QNX_SOURCE")
  endif()
endforeach()
unset(_astl_qnx_flags_variable)
