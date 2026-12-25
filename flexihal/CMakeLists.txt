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

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/.. simulator)

target_sources(grblHAL_sim PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/flexihal_board.c
    ${FLEXIHAL_ATC_DIR}/flexihal_atc.c
    ${FLEXIHAL_ATC_DIR}/tooltable.c
    ${CMAKE_CURRENT_LIST_DIR}/sienci-atci-plugin/sienci-atci-plugin.c
)
target_compile_definitions(grblHAL_sim PRIVATE
    ATC_ENABLE=2
    TOOLTABLE_ENABLE=2
    NGC_EXPRESSIONS_ENABLE=1
    ATCI_ENABLE=1
    BOARD_FLEXI_HAL=1
)
# main.c mounts the -d directory, flexihal_board.c adds the plugins there
target_link_options(grblHAL_sim PRIVATE -Wl,--wrap=fs_posix_mount)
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
