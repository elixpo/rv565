# ZMBV playback benchmark for the Falera Badge, for comparison with
# esp32s3_v7_player. Builds the player around one .zpk clip (pack_zmbv.py):
#   idf.py -DZMBV_CLIP=/abs/path/clip.zpk -DZMBV_OVERLAP=1 -DZMBV_MODE=0 build
# ZMBV_OVERLAP=1 decodes on core 1 (dual-core, the default); 0 is serial.
# ZMBV_MODE 0 sends whole frames, 1 each changed block, 2 runs of blocks.
cmake_minimum_required(VERSION 3.16)
# The RV565 library supplies the display driver, scaling maps and pacer, so
# both benchmarks send pixels the same way. See esp32s3_v7_player for why a
# checkout not called rv565 is linked into the build folder.
get_filename_component(RV565_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." REALPATH)
get_filename_component(RV565_DIR_NAME "${RV565_ROOT}" NAME)
if(RV565_DIR_NAME STREQUAL "rv565")
    set(EXTRA_COMPONENT_DIRS "${RV565_ROOT}")
else()
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/components")
    file(CREATE_LINK "${RV565_ROOT}" "${CMAKE_BINARY_DIR}/components/rv565" SYMBOLIC)
    set(EXTRA_COMPONENT_DIRS "${CMAKE_BINARY_DIR}/components/rv565")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zmbv_player)
