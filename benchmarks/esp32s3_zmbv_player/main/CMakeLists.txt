# The dependency scan reads this file before -DZMBV_CLIP is visible.
if(CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_register(REQUIRES rv565 esp_driver_spi esp_rom)
    return()
endif()
if(NOT ZMBV_CLIP)
    message(FATAL_ERROR "set ZMBV_CLIP to a .zpk file from pack_zmbv.py")
endif()
if(NOT EXISTS "${ZMBV_CLIP}")
    message(FATAL_ERROR "ZMBV_CLIP not found: ${ZMBV_CLIP}")
endif()
if(NOT DEFINED ZMBV_OVERLAP)
    set(ZMBV_OVERLAP 1)
endif()
if(NOT DEFINED ZMBV_MODE)
    set(ZMBV_MODE 0)
endif()
# Embedded as clip.zpk whatever its name, so the symbols stay fixed.
configure_file("${ZMBV_CLIP}" "${CMAKE_CURRENT_BINARY_DIR}/clip.zpk" COPYONLY)
get_filename_component(clip_name "${ZMBV_CLIP}" NAME)

idf_component_register(SRCS "main.c" "zmbv_dec.c"
                       INCLUDE_DIRS "."
                       REQUIRES rv565 esp_driver_spi esp_rom
                       EMBED_FILES "${CMAKE_CURRENT_BINARY_DIR}/clip.zpk")
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ZMBV_OVERLAP=${ZMBV_OVERLAP} ZMBV_MODE=${ZMBV_MODE} ZMBV_CLIP_NAME="${clip_name}")
