#
# Copyright(c) 2019 Intel Corporation
#
# This source code is subject to the terms of the BSD 3 Clause Clear License and
# the Alliance for Open Media Patent License 1.0. If the BSD 3 Clause Clear License
# was not distributed with this source code in the LICENSE file, you can
# obtain it at https://www.aomedia.org/license/license. If the Alliance for Open
# Media Patent License 1.0 was not distributed with this source code in the
# PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
#

# Encoder Library directory CMakeLists.txt

add_library(common_lib INTERFACE)

if(COVERAGE)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU")
        list(APPEND PC_LIBS_PRIVATE -lgcov)
    elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
        list(APPEND PC_LIBS_PRIVATE --coverage)
    endif()
endif()

include_directories(${PROJECT_SOURCE_DIR}/Source/API/
    ${PROJECT_SOURCE_DIR}/Source/Lib/Codec/
    ${PROJECT_SOURCE_DIR}/Source/Lib/Codec/avm_compat/
    ${PROJECT_SOURCE_DIR}/Source/Lib/C_DEFAULT/
    ${PROJECT_SOURCE_DIR}/third_party/fastfeat/)

add_library(svtav2)
option(SVT_AV2_VULKAN "Experimental Vulkan compute motion search" OFF)
if(SVT_AV2_VULKAN)
    find_package(Vulkan REQUIRED)
    find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
    add_compile_definitions(SVT_AV2_VULKAN=1)
    set(SAD_HEADER ${CMAKE_CURRENT_BINARY_DIR}/sad_spv.h)
    add_custom_command(OUTPUT ${SAD_HEADER}
        COMMAND ${GLSLANG_VALIDATOR} -V --vn sad_spv -o ${SAD_HEADER}
                ${CMAKE_CURRENT_SOURCE_DIR}/Vulkan/sad.comp
        DEPENDS Vulkan/sad.comp VERBATIM)
    target_sources(svtav2 PRIVATE Vulkan/compute.c ${SAD_HEADER})
    target_include_directories(svtav2 PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(svtav2 PRIVATE Vulkan::Vulkan)
    list(APPEND PC_LIBS_PRIVATE -lvulkan)
endif()
# Required for cmake to be able to tell Xcode how to link all of the object files
if(CMAKE_GENERATOR STREQUAL "Xcode")
    file(WRITE ${PROJECT_BINARY_DIR}/dummy.c "")
    target_sources(svtav2 PRIVATE ${PROJECT_BINARY_DIR}/dummy.c)
endif()

add_subdirectory(C_DEFAULT)
add_subdirectory(Codec)
add_subdirectory(Globals)
if(NOT COMPILE_C_ONLY AND HAVE_X86_PLATFORM)
    # Include Encoder Subdirectories
    target_include_directories(svtav2 PRIVATE
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_SSE2/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_SSSE3/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_SSE4_1/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_AVX2/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_AVX512/)
    add_subdirectory(ASM_SSE2)
    add_subdirectory(ASM_SSSE3)
    add_subdirectory(ASM_SSE4_1)
    add_subdirectory(ASM_AVX2)
    if(ENABLE_AVX512)
        add_subdirectory(ASM_AVX512)
    endif()
elseif(NOT COMPILE_C_ONLY AND HAVE_ARM_PLATFORM)
    target_include_directories(svtav2 PRIVATE
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_NEON/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_NEON_DOTPROD/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_NEON_I8MM/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_SVE/
        ${PROJECT_SOURCE_DIR}/Source/Lib/ASM_SVE2/)
    add_subdirectory(ASM_NEON)
    if(ENABLE_NEON_RDM)
        add_subdirectory(ASM_NEON_RDM)
    endif()
    if(ENABLE_NEON_DOTPROD)
        add_subdirectory(ASM_NEON_DOTPROD)
    endif()
    if(ENABLE_NEON_I8MM)
        add_subdirectory(ASM_NEON_I8MM)
    endif()
    if(ENABLE_SVE)
      add_subdirectory(ASM_SVE)
    endif()
    if(ENABLE_SVE2)
      add_subdirectory(ASM_SVE2)
    endif()
endif()

# Encoder Lib Source Files
target_sources(svtav2 PRIVATE
    $<TARGET_OBJECTS:FASTFEAT>
    $<TARGET_OBJECTS:GLOBALS>
    $<TARGET_OBJECTS:CODEC>
    $<TARGET_OBJECTS:C_DEFAULT>)
if(NOT COMPILE_C_ONLY AND HAVE_X86_PLATFORM)
    target_sources(svtav2 PRIVATE
        $<TARGET_OBJECTS:ASM_SSE2>
        $<TARGET_OBJECTS:ASM_SSSE3>
        $<TARGET_OBJECTS:ASM_SSE4_1>
        $<TARGET_OBJECTS:ASM_AVX2>)
    if(ENABLE_AVX512)
        target_sources(svtav2 PRIVATE
            $<TARGET_OBJECTS:ASM_AVX512>)
    endif()
elseif(NOT COMPILE_C_ONLY AND HAVE_ARM_PLATFORM)
    target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_NEON>)
    if(ENABLE_NEON_RDM)
        target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_NEON_RDM>)
    endif()
    if(ENABLE_NEON_DOTPROD)
        target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_NEON_DOTPROD>)
    endif()
    if(ENABLE_NEON_I8MM)
        target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_NEON_I8MM>)
    endif()
    if(ENABLE_SVE)
        target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_SVE>)
    endif()
    if(ENABLE_SVE2)
        target_sources(svtav2 PRIVATE $<TARGET_OBJECTS:ASM_SVE2>)
    endif()
endif()

get_target_property(common_lib_source common_lib INTERFACE_SOURCES)
if(common_lib_source)
    target_sources(svtav2 PRIVATE ${common_lib_source})
endif()

if(BUILD_SHARED_LIBS)
    set(SVT_AV2_TARGET SVT-AV2-shared)
else()
    set(SVT_AV2_TARGET SVT-AV2-static)
endif()

set_target_properties(svtav2 PROPERTIES VERSION ${PROJECT_VERSION})
set_target_properties(svtav2 PROPERTIES SOVERSION ${PROJECT_VERSION_MAJOR})
set_target_properties(svtav2 PROPERTIES C_VISIBILITY_PRESET hidden)
set_target_properties(svtav2 PROPERTIES EXPORT_NAME ${SVT_AV2_TARGET})

# Only keep the public svt_av2_ API global in static builds, see
# SVT_AV2_LOCALIZE_SYMBOLS in the top-level CMakeLists.txt.
if(SVT_AV2_LOCALIZE_SYMBOLS AND NOT BUILD_SHARED_LIBS)
    if(NOT CMAKE_OBJCOPY OR NOT CMAKE_NM)
        message(FATAL_ERROR "SVT_AV2_LOCALIZE_SYMBOLS requires objcopy and nm")
    endif()
    get_target_property(svt_av2_lto svtav2 INTERPROCEDURAL_OPTIMIZATION)
    if(NOT svt_av2_lto)
        set(svt_av2_lto OFF)
    elseif(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU")
        # LTO code generation during the partial link is only wired up for GCC.
        message(FATAL_ERROR "SVT_AV2_LOCALIZE_SYMBOLS with LTO requires GCC, disable one of them")
    endif()
    string(TOUPPER "${CMAKE_BUILD_TYPE}" svt_av2_build_type)
    add_custom_command(
        TARGET svtav2
        POST_BUILD
        COMMAND
            ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:svtav2> -DC_COMPILER=${CMAKE_C_COMPILER} -DNM=${CMAKE_NM}
            -DOBJCOPY=${CMAKE_OBJCOPY} -DAR=${CMAKE_AR} -DKEEP_REGEX=^svt_av2_ -DLTO=${svt_av2_lto}
            "-DC_FLAGS=${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${svt_av2_build_type}}" -P
            ${PROJECT_SOURCE_DIR}/cmake/localize_symbols.cmake
        COMMENT "Hiding internal symbols of the static svtav2 library"
        VERBATIM)
endif()

target_link_libraries(svtav2 PUBLIC  "$<BUILD_INTERFACE:${PLATFORM_LIBS}>"
                                PRIVATE "$<INSTALL_INTERFACE:${PLATFORM_LIBS}>")

file(GLOB API_HEADERS ${PROJECT_SOURCE_DIR}/Source/API/*.h)
set_target_properties(svtav2 PROPERTIES PUBLIC_HEADER "${API_HEADERS}")

# Alias for the exported library target for use in subproject
add_library(SVT-AV2::SVT-AV2 ALIAS svtav2)
add_library(SVT-AV2::${SVT_AV2_TARGET} ALIAS svtav2)

set(ENC_PKG_CONFIG_EXTRA_CFLAGS "")
if (BUILD_SHARED_LIBS)
    target_compile_definitions(svtav2
        PUBLIC SVT_DLL
        PRIVATE SVT_BUILDING_SHARED_LIBS)
    set(ENC_PKG_CONFIG_EXTRA_CFLAGS " -DSVT_DLL")
endif()

if(RTC_BUILD)
    target_compile_definitions(svtav2 PUBLIC RTC_BUILD=1)
    set(ENC_PKG_CONFIG_EXTRA_CFLAGS "${ENC_PKG_CONFIG_EXTRA_CFLAGS} -DRTC_BUILD=1")
else()
    target_compile_definitions(svtav2 PUBLIC RTC_BUILD=0)
    set(ENC_PKG_CONFIG_EXTRA_CFLAGS "${ENC_PKG_CONFIG_EXTRA_CFLAGS} -DRTC_BUILD=0")
endif()

install(TARGETS svtav2
        EXPORT ${SVT_AV2_TARGET}Targets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
                COMPONENT Development
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
                COMPONENT Runtime
                NAMELINK_COMPONENT Development
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
                COMPONENT Runtime
        PUBLIC_HEADER DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/svt-av2"
                COMPONENT Development
)

# pkg-config .pc file
list(JOIN PC_LIBS_PRIVATE " " LIBS_PRIVATE)
list(JOIN PC_REQUIRES_PRIVATE " " REQUIRES_PRIVATE)
configure_file(pkg-config.pc.in ${CMAKE_BINARY_DIR}/svtav2.pc @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/svtav2.pc COMPONENT Development DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")

# CMake config file
include(CMakePackageConfigHelpers)

target_include_directories(svtav2 INTERFACE
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/Source/API>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/svt-av2>)

configure_package_config_file(config.cmake.in SVT-AV2Config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/SVT-AV2
    PATH_VARS CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_INCLUDEDIR)

write_basic_package_version_file(SVT-AV2ConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion)

install(EXPORT ${SVT_AV2_TARGET}Targets
        NAMESPACE SVT-AV2::
        COMPONENT Development
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/SVT-AV2)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/SVT-AV2Config.cmake
              ${CMAKE_CURRENT_BINARY_DIR}/SVT-AV2ConfigVersion.cmake
        COMPONENT Development
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/SVT-AV2)
