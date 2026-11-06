
#
# Copyright(c) 2019 Netflix, Inc.
#
# This source code is subject to the terms of the BSD 2 Clause License and
# the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
# was not distributed with this source code in the LICENSE file, you can
# obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
# Media Patent License 1.0 was not distributed with this source code in the
# PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
#

# APP Directory CMakeLists.txt

# Include Subdirectories
include_directories(${PROJECT_SOURCE_DIR}/test/
    ${PROJECT_SOURCE_DIR}/test/e2e_test/
    ${PROJECT_SOURCE_DIR}/third_party/googletest/include
    ${PROJECT_SOURCE_DIR}/third_party/googletest/src
    ${PROJECT_SOURCE_DIR}/Source/API)

set(all_files
    MultiEncoderTest.cc
    SvtAv2EncApiTest.cc
    SvtAv2EncApiTest.h
    SvtAv2EncMultiviewApiTest.cc
    SvtAv2EncOnTheFlyApiTest.cc
    SvtAv2EncParamsTest.cc
    params.h
    ${PROJECT_SOURCE_DIR}/test/e2e_test/VideoSource.cc
    )

set(lib_list
    svtav2
    gtest_all)

if(UNIX)
  # App Source Files
    add_executable(SvtAv2ApiTests
      ${all_files})

    # Link the Encoder App
     target_link_libraries(SvtAv2ApiTests
        ${lib_list}
        pthread
        m)

else()
    cxx_executable_with_flags(SvtAv2ApiTests
        "${cxx_default}"
        "${lib_list}"
        ${all_files})
endif()

set(single_thread_files
    SingleThreadDispatchTest.cc)

if(UNIX)
    add_executable(SvtAv2SingleThreadTests
        ${single_thread_files})

    target_include_directories(SvtAv2SingleThreadTests PRIVATE
        ${PROJECT_SOURCE_DIR}/Source/Lib/Codec
        ${PROJECT_SOURCE_DIR}/Source/Lib/Globals)

    target_link_libraries(SvtAv2SingleThreadTests
        ${lib_list}
        pthread
        m)
else()
    cxx_executable_with_flags(SvtAv2SingleThreadTests
        "${cxx_default}"
        "${lib_list}"
        ${single_thread_files})
endif()

install(TARGETS SvtAv2ApiTests SvtAv2SingleThreadTests
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_test(NAME SvtAv2ApiTests COMMAND SvtAv2ApiTests)
add_test(NAME SvtAv2SingleThreadTests COMMAND SvtAv2SingleThreadTests)
set_tests_properties(SvtAv2SingleThreadTests PROPERTIES TIMEOUT 180)
