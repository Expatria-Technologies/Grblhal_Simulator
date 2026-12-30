# The simulator as a FlexiHAL with the flexihal_atc and ATCi plugins, see
# README.md. The files of the simulator itself are used as they are, so
# upstream can be merged without conflicts.
cmake_minimum_required(VERSION 3.13)
project(flexihal_sim C)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# In C23, the default since gcc 15, powr() of glibc 2.43 collides with the one
# of grbl/real.h
set(CMAKE_C_STANDARD 17)

set(FLEXIHAL_ATC_DIR ${CMAKE_CURRENT_LIST_DIR}/flexihal_atc CACHE PATH
    "flexihal_atc plugin, e.g. a working copy to try a change")

# Off by default in the core. For all targets: the core is a library of its own
option(ENABLE_JERK_ACCELERATION "Jerk control" ON)
option(ENABLE_PATH_BLENDING "G64 and G61.1" ON)
option(ENABLE_ARC_RADIUS_LIMIT "Limit the speed of arcs from their radius" ON)
foreach(feature ENABLE_JERK_ACCELERATION ENABLE_PATH_BLENDING ENABLE_ARC_RADIUS_LIMIT)
    if(${feature})
        add_compile_definitions(${feature}=1)
    endif()
endforeach()

# As in ci/defaults.yml of our RP2040 driver, which builds the firmware of the Bill Mill
add_compile_definitions(ACCELERATION_TICKS_PER_SECOND=1000 SEGMENT_BUFFER_SIZE=50 DEFAULT_PLANNER_BUFFER_BLOCKS=128)

# Rotated coordinate systems (G10 L2 R), as in the firmware for the boards
add_compile_definitions(ROTATION_ENABLE=1)

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/.. simulator)

target_sources(grblHAL_sim PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/flexihal_board.c
    ${CMAKE_CURRENT_LIST_DIR}/machine/carousel.c
    ${CMAKE_CURRENT_LIST_DIR}/machine/main.c
    ${CMAKE_CURRENT_LIST_DIR}/machine/machine.c
    ${CMAKE_CURRENT_LIST_DIR}/machine/web.c
    ${CMAKE_CURRENT_LIST_DIR}/motion/steplog.c
    ${FLEXIHAL_ATC_DIR}/flexihal_atc.c
    ${FLEXIHAL_ATC_DIR}/tooltable.c
    ${CMAKE_CURRENT_LIST_DIR}/sienci-atci-plugin/sienci-atci-plugin.c
    ${CMAKE_CURRENT_LIST_DIR}/grblhal_g64/path_blending.c
)
target_compile_definitions(grblHAL_sim PRIVATE
    ATC_ENABLE=2
    TOOLTABLE_ENABLE=2
    NGC_EXPRESSIONS_ENABLE=1
    ATCI_ENABLE=1
    BOARD_FLEXI_HAL=1
)
# main.c mounts the -d directory, flexihal_board.c adds the plugins there
# machine/main.c handles the options of the virtual machine. strtok and vfs_*: see flexihal_board.c
target_link_options(grblHAL_sim PRIVATE -Wl,--wrap=fs_posix_mount -Wl,--wrap=main -Wl,--wrap=strtok -Wl,--wrap=vfs_open -Wl,--wrap=vfs_stat -Wl,--wrap=vfs_locate_file -Wl,--wrap=vfs_read -Wl,--wrap=vfs_write)
# motion/steplog.c
target_link_options(grblHAL_sim PRIVATE -Wl,--wrap=mcu_gpio_set)
# A driver.h that adds YMODEM to the SD card plugin
target_include_directories(grblHAL_sim BEFORE PRIVATE ${CMAKE_CURRENT_LIST_DIR}/machine/include)
set_target_properties(grblHAL_sim PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# An SD card with the test macros of the plugin: they only print what the
# real ones do, the carousel and the toolsetter are not simulated. The hand
# loading ones are the real ones, they only need the operator.
add_custom_target(sd
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${FLEXIHAL_ATC_DIR}/test_macros ${CMAKE_BINARY_DIR}/sd
    COMMAND ${CMAKE_COMMAND} -E copy
        ${FLEXIHAL_ATC_DIR}/controller_macros/P392.macro
        ${FLEXIHAL_ATC_DIR}/controller_macros/P393.macro
        ${CMAKE_BINARY_DIR}/sd)
add_dependencies(grblHAL_sim sd)

# The virtual machine (--web). Its SD card has the real macros of the plugin,
# only the ones that know the geometry are its own
set(MACHINE_DIR ${CMAKE_CURRENT_LIST_DIR}/machine)
set(MACHINE_SD ${CMAKE_BINARY_DIR}/machine-sd)
set(FLEXISENDER_DIR "" CACHE PATH "Folder with flexisender.html, e.g. a clone of FlexiSender. Empty: download the published page")

file(MAKE_DIRECTORY ${MACHINE_SD})
foreach(name tc.macro ts.macro P392.macro P393.macro)
    configure_file(${FLEXIHAL_ATC_DIR}/controller_macros/${name} ${MACHINE_SD}/${name} COPYONLY)
endforeach()
foreach(name P200.macro P390.macro P391.macro tooltable.tbl demo.nc)
    configure_file(${MACHINE_DIR}/sd/${name} ${MACHINE_SD}/${name} COPYONLY)
endforeach()

# The Bill Mill runs the controller macros of the plugin as they are
set(BILLMILL_SD ${CMAKE_BINARY_DIR}/billmill-sd)
file(REMOVE_RECURSE ${BILLMILL_SD})
file(MAKE_DIRECTORY ${BILLMILL_SD})
file(GLOB BILLMILL_MACROS CONFIGURE_DEPENDS ${FLEXIHAL_ATC_DIR}/controller_macros/*.macro)
foreach(file ${BILLMILL_MACROS} ${MACHINE_DIR}/billmill/tooltable.tbl ${MACHINE_DIR}/sd/demo.nc)
    get_filename_component(name ${file} NAME)
    configure_file(${file} ${BILLMILL_SD}/${name} COPYONLY)
endforeach()

# P394 only moves X to the toolsetter, as Y is the same at the plugin's own
# carousel. Here Y depends on the pocket the tool came from
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${FLEXIHAL_ATC_DIR}/controller_macros/P394.macro)
file(READ ${FLEXIHAL_ATC_DIR}/controller_macros/P394.macro P394)
if(NOT P394 MATCHES "X#5381 *Y#5382")
    string(REPLACE "G53 G0 X#5381" "G53 G0 X#5381 Y#5382" P394 "${P394}")
endif()
if(NOT P394 MATCHES "X#5381 *Y#5382")
    message(WARNING "P394.macro has changed: check that it moves X and Y to the toolsetter of the virtual machine")
endif()
file(WRITE ${MACHINE_SD}/P394.macro "${P394}")

if(FLEXISENDER_DIR)
    set(MACHINE_SENDER_DIR ${FLEXISENDER_DIR})
else()
    set(MACHINE_SENDER_DIR ${CMAKE_BINARY_DIR}/flexisender)
    set(url https://expatria-technologies.github.io/FlexiSender/flexisender.html)
    file(DOWNLOAD ${url} ${MACHINE_SENDER_DIR}/flexisender.new STATUS status TIMEOUT 30)
    list(GET status 0 code)
    if(code EQUAL 0)
        file(RENAME ${MACHINE_SENDER_DIR}/flexisender.new ${MACHINE_SENDER_DIR}/flexisender.html)
    else()
        file(REMOVE ${MACHINE_SENDER_DIR}/flexisender.new)
        message(WARNING "FlexiSender was not downloaded (${status}). Use FLEXISENDER_DIR or --sender for a copy of it")
    endif()
endif()

# Without jerk control $800 to $802 are refused, and with them the whole setup
set(MACHINE_SETUP ${MACHINE_DIR}/setup.nc)
set(BILLMILL_SETUP ${MACHINE_DIR}/billmill/setup.nc)
if(NOT ENABLE_JERK_ACCELERATION)
    foreach(setup MACHINE_SETUP BILLMILL_SETUP)
        file(READ ${${setup}} lines)
        string(REGEX REPLACE "[$]80[0-2]=[0-9]+\n" "" lines "${lines}")
        set(${setup} ${CMAKE_BINARY_DIR}/${setup}.nc)
        file(WRITE ${${setup}} "${lines}")
    endforeach()
endif()

target_compile_definitions(grblHAL_sim PRIVATE
    MACHINE_SD_DIR="${MACHINE_SD}"
    MACHINE_SETUP="${MACHINE_SETUP}"
    BILLMILL_SD_DIR="${BILLMILL_SD}"
    BILLMILL_SETUP="${BILLMILL_SETUP}"
    MACHINE_WEB_DIR="${MACHINE_DIR}/web"
    MACHINE_SENDER_DIR="${MACHINE_SENDER_DIR}")
