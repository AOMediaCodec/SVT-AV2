#
# Copyright(c) 2019 Intel Corporation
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
include_directories(${PROJECT_SOURCE_DIR}/Source/API/)

set(all_files
    ../API/svt_av2_config_macros.h
    ../API/svt_av2_debug_macros.h
    ../API/svt_av2.h
    ../API/svt_av2_enc.h
    ../API/svt_av2_error_codes.h
    ../API/svt_av2_formats.h
    ../API/svt_av2_metadata.h
    app_config.c
    app_config.h
    app_context.c
    app_context.h
    app_input_y4m.c
    app_input_y4m.h
    app_main.c
    app_output_ivf.c
    app_output_ivf.h
    app_process_cmd.c
    svt_time.c
    svt_time.h
    )

# App Source Files
add_executable(svtav2app
    ${all_files})

# The app and the library are both named svtav2. The app keeps its own PDB name
# so that it does not overwrite the library's svtav2.pdb in the same directory.
set_target_properties(svtav2app PROPERTIES
    OUTPUT_NAME svtav2
    PDB_NAME svtav2app)

if(TARGET safestringlib)
    target_sources(svtav2app PRIVATE $<TARGET_OBJECTS:safestringlib>)
endif()

#********** SET COMPILE FLAGS************
# Link the Encoder App
target_link_libraries(svtav2app PRIVATE svtav2)

install(TARGETS svtav2app RUNTIME COMPONENT Runtime DESTINATION ${CMAKE_INSTALL_BINDIR})
