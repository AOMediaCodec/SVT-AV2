# We can't easily use FetchContent because aom's CMakeLists.txt adds a bunch of flags that we don't want to deal with
include(ExternalProject)

# This check is to account for the fact that you don't link to the shared dll
# Windows, but instead the import lib.
if(BUILD_SHARED_LIBS AND NOT MSVC)
    set(LIB_PREFIX ${CMAKE_SHARED_LIBRARY_PREFIX})
else()
    set(LIB_PREFIX ${CMAKE_STATIC_LIBRARY_PREFIX})
endif()

# Use the configuration-specific directory so multi-config generators are
# handled
set(AOM_LIB
    "${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}/${CMAKE_CFG_INTDIR}/${LIB_PREFIX}aom${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

set(PATCHES
    ${CMAKE_CURRENT_SOURCE_DIR}/0001-cmake-install-files-on-msvc-as-well.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0002-pred_common-fix-unused-but-set-variable-warning.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0003-Fix-warning-C4334.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0004-cfl_neon-remove-unused-function.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0005-selfguided_neon-fix-unused-warnings.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0006-cmake-support-using-CMAKE_OSX_ARCHITECTURES-for-arch.patch
    ${CMAKE_CURRENT_SOURCE_DIR}/0007-cmake-fix-nasm-detection-w-3.0.patch)

ExternalProject_Add(
    DepLibAom
    UPDATE_DISCONNECTED True
    PREFIX "${CMAKE_BINARY_DIR}/libaom"
    GIT_REPOSITORY "https://gitlab.com/AOMediaCodec/avm.git"
    GIT_TAG research-v3.0.0
    GIT_SHALLOW 1
    PATCH_COMMAND git -C ${CMAKE_BINARY_DIR}/libaom/src/DepLibAom apply ${PATCHES}
    CMAKE_ARGS
        ${CUSTOM_CONFIG}
        -DCONFIG_INSPECTION=1
        -DENABLE_TESTS=0
        -DCONFIG_AV1_ENCODER=0
        -DENABLE_DOCS=0
        -DENABLE_EXAMPLES=0
        -DENABLE_TESTDATA=0
        -DENABLE_TOOLS=0
        -DCONFIG_REF_MV_BANK=0
        -DCONFIG_FORWARDSKIP=0
        -DCONFIG_NEW_REF_SIGNALING=0
        -DCONFIG_IBP_DIR=0
        -DCONFIG_IBP_DC=0
        -DCONFIG_ADAPTIVE_MVD=0
        -DCONFIG_JOINT_MVD=0
        -DCONFIG_AIMC=0
        -DCONFIG_COMPLEXITY_SCALABLE_MVP=0
        -DCONFIG_IST_FIX_B076=0
        -DCONFIG_CONTEXT_DERIVATION=0
        -DCONFIG_IST_FIX_B098=0
        -DCONFIG_BVCOST_UPDATE=0
        -DCONFIG_CCSO_EXT=0
        -DCONFIG_SKIP_MODE_ENHANCEMENT=0
        -DCONFIG_NEW_DF=0
        -DCONFIG_MV_SEARCH_RANGE=0
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY=${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}
        -DCMAKE_LIBRARY_OUTPUT_DIRECTORY=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
        -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        -DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
        -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
        -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
    INSTALL_DIR "${CMAKE_BINARY_DIR}/libaom/install"
    BUILD_BYPRODUCTS ${AOM_LIB}
    )

if(NOT TARGET aom)
    add_library(aom STATIC IMPORTED GLOBAL)
    set_target_properties(aom PROPERTIES IMPORTED_LOCATION "${AOM_LIB}")
    add_dependencies(aom DepLibAom)
endif()
