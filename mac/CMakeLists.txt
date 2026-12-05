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

# System 7: the background-only receiver application, for Startup Items
add_application(CRHBackground
    TYPE "APPL"
    CREATOR "CRHb"
    src/background.c
    src/background.r
    src/crh_core.c
    src/folder.c
)
set_target_properties(CRHBackground PROPERTIES LINK_FLAGS "-Wl,-gc-sections")

# Stage 2: the INIT and the control panel, as flat code resources ...
add_executable(CRHInit src/init.c src/crh_core.c src/folder.c src/ShowInitIcon.c)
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
# Two builds that differ only in the icon: System 7's control panel style, and
# the plain Mac Plus that suits System 6.
foreach(variant "" "-System6")
    if(variant)
        set(define -DSYSTEM6)
    else()
        set(define)
    endif()
    add_custom_command(
        OUTPUT ClassicRunHelper${variant}.bin
        COMMAND ${REZ} ${REZ_INCLUDE_FLAG} -I${CMAKE_CURRENT_SOURCE_DIR}/src ${define}
                ${CMAKE_CURRENT_SOURCE_DIR}/src/ClassicRunHelper.r
                -o ClassicRunHelper${variant}.bin -t cdev -c CRHr
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/set_bundle_bit.py ClassicRunHelper${variant}.bin ClassicRunHelper
        DEPENDS CRHInit CRHcdev src/ClassicRunHelper.r src/icons.r src/icons6.r
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
endforeach()
add_custom_target(ClassicRunHelper ALL DEPENDS ClassicRunHelper.bin ClassicRunHelper-System6.bin)
