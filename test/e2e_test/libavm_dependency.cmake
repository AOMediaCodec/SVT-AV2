# We can't easily use FetchContent because avm's CMakeLists.txt adds a bunch of flags that we don't want to deal with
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
set(AVM_LIB
    "${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}/${CMAKE_CFG_INTDIR}/${LIB_PREFIX}avm${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

ExternalProject_Add(
    DepLibAvm
    UPDATE_DISCONNECTED True
    PREFIX "${CMAKE_BINARY_DIR}/libavm"
    GIT_REPOSITORY "https://gitlab.com/AOMediaCodec/avm.git"
    GIT_TAG research-v14.0.0
    GIT_SHALLOW 1
    CMAKE_ARGS
        ${CUSTOM_CONFIG}
        -DCONFIG_INSPECTION=1
        -DENABLE_TESTS=0
        -DCONFIG_AV2_ENCODER=0
        -DENABLE_DOCS=0
        -DENABLE_EXAMPLES=0
        -DENABLE_TESTDATA=0
        -DENABLE_TOOLS=0
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY=${CMAKE_ARCHIVE_OUTPUT_DIRECTORY}
        -DCMAKE_LIBRARY_OUTPUT_DIRECTORY=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
        -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        -DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
        -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
        -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
    INSTALL_DIR "${CMAKE_BINARY_DIR}/libavm/install"
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS ${AVM_LIB}
    )

if(NOT TARGET avm)
    add_library(avm STATIC IMPORTED GLOBAL)
    set_target_properties(avm PROPERTIES IMPORTED_LOCATION "${AVM_LIB}")
    add_dependencies(avm DepLibAvm)
endif()
