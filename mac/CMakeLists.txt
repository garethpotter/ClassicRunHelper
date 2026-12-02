cmake_minimum_required(VERSION 3.10)
project(ClassicRunHelper C)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Os -Wall -Wno-multichar -Wno-pointer-sign -Wno-array-bounds -ffunction-sections -fdata-sections")

# Stage 1: stand-alone receiver application (handy for testing the core)
add_application(CRHReceiver
    TYPE "APPL"
    CREATOR "CRHr"
    src/receiver_app.c
    src/crh_core.c
)

# Stage 2: the INIT and the control panel, as flat code resources ...
add_executable(CRHInit src/init.c src/crh_core.c src/ShowInitIcon.c)
set_target_properties(CRHInit PROPERTIES
    OUTPUT_NAME CRHInit.flt
    LINK_FLAGS "-Wl,--mac-flat -Wl,-gc-sections")

add_executable(CRHcdev src/cdev.c)
set_target_properties(CRHcdev PROPERTIES
    OUTPUT_NAME CRHcdev.flt
    LINK_FLAGS "-Wl,--mac-flat -Wl,-eCRHCDEV -Wl,-gc-sections")

# ... combined into one 'cdev' file for the System Folder.
if(REZ_INCLUDE_PATH)
    set(REZ_INCLUDE_FLAG -I${REZ_INCLUDE_PATH})
endif()
add_custom_command(
    OUTPUT ClassicRunHelper.bin
    COMMAND ${REZ} ${REZ_INCLUDE_FLAG} -I${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/src/ClassicRunHelper.r
            -o ClassicRunHelper.bin -t cdev -c CRHr
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/set_bundle_bit.py ClassicRunHelper.bin
    DEPENDS CRHInit CRHcdev src/ClassicRunHelper.r src/icons.r
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_custom_target(ClassicRunHelper ALL DEPENDS ClassicRunHelper.bin)
