set(SOURCES
    baseconfigs.cc
    bitstream.cc
    cells.cc
    cells.h
    config.cc
    config.h
    constids.inc
    extra_data.h
    gfx.cc
    globals.cc
    lpf.cc
    machxo2.cc
    machxo2.h
    pack.cc
    pio.cc
    pio.h
)

add_nextpnr_himbaechel_microarchitecture(${uarch}
    CORE_SOURCES ${SOURCES}
)

if (NOT IMPORT_BBA_FILES)
    include(FindTrellis)
endif()

set(ALL_HIMBAECHEL_MACHXO2_DEVICES
    LCMXO2-256 LCMXO2-640 LCMXO2-1200 LCMXO2-2000 LCMXO2-4000 LCMXO2-7000
    LCMXO3-1300 LCMXO3-2100 LCMXO3-4300 LCMXO3-6900 LCMXO3-9400
    LCMXO3D-4300 LCMXO3D-9400)

#set(HIMBAECHEL_MACHXO2_DEVICES ${ALL_HIMBAECHEL_MACHXO2_DEVICES} CACHE STRING
set(HIMBAECHEL_MACHXO2_DEVICES LCMXO2-1200 CACHE STRING
    "Include support for these MachXO2/XO3 devices (available: ${ALL_HIMBAECHEL_MACHXO2_DEVICES})")
if (HIMBAECHEL_MACHXO2_DEVICES STREQUAL "all")
    set(HIMBAECHEL_MACHXO2_DEVICES ${ALL_HIMBAECHEL_MACHXO2_DEVICES})
endif()
message(STATUS "Enabled Himbaechel-MachXO2/XO3 devices: ${HIMBAECHEL_MACHXO2_DEVICES}")

configure_file(machxo2_available.h.in ${CMAKE_CURRENT_BINARY_DIR}/machxo2_available.h)
target_include_directories(nextpnr-${family}-core INTERFACE ${CMAKE_CURRENT_BINARY_DIR})
if (BUILD_GUI)
    target_include_directories(nextpnr-${family}-gui PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
endif()

foreach (device ${HIMBAECHEL_MACHXO2_DEVICES})
    if (NOT device IN_LIST ALL_HIMBAECHEL_MACHXO2_DEVICES)
        message(FATAL_ERROR "Device ${device} is not a supported MachXO2/XO3 device")
    endif()

    add_bba_produce_command(
        TARGET  nextpnr-himbaechel-machxo2-bba
        COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/gen/arch_gen.py
            -L ${TRELLIS_LIBDIR}
            -L ${TRELLIS_DATADIR}/util/common
            -L ${TRELLIS_DATADIR}/timing/util
            --device ${device}
            --bba ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba.new
        OUTPUT
            ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        INPUTS
            ${CMAKE_CURRENT_SOURCE_DIR}/gen/arch_gen.py
            ${CMAKE_CURRENT_SOURCE_DIR}/constids.inc
    )

    add_bba_compile_command(
        TARGET  nextpnr-himbaechel-machxo2-chipdb
        OUTPUT  himbaechel/machxo2/chipdb-${device}.bin
        INPUT   ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        MODE    binary
    )
endforeach()
