set(SOURCES
    constids.inc
    mistral.cc
)

add_nextpnr_himbaechel_microarchitecture(${uarch}
    CORE_SOURCES ${SOURCES}
)

set(HIMBAECHEL_MISTRAL_LIBDIR "" CACHE PATH "Path to pymistral module, built from Project Mistral")
if (NOT HIMBAECHEL_MISTRAL_LIBDIR AND NOT IMPORT_BBA_FILES)
    message(FATAL_ERROR "HIMBAECHEL_MISTRAL_LIBDIR must be set to a directory containing pymistral module")
endif()

set(ALL_HIMBAECHEL_MISTRAL_DEVICES e50f gx25f gt75f gt150f gt300f sx50f sx120f)
set(HIMBAECHEL_MISTRAL_DEVICES ${ALL_HIMBAECHEL_MISTRAL_DEVICES} CACHE STRING
    "Include support for these Cyclone V device (available: ${ALL_HIMBAECHEL_MISTRAL_DEVICES})")
if (HIMBAECHEL_MISTRAL_DEVICES STREQUAL "all")
    set(HIMBAECHEL_MISTRAL_DEVICES ${ALL_HIMBAECHEL_MISTRAL_DEVICES})
endif()
message(STATUS "Enabled Himbaechel-Mistral devices: ${HIMBAECHEL_MISTRAL_DEVICES}")

foreach (device ${HIMBAECHEL_MISTRAL_DEVICES})
    if (NOT device IN_LIST ALL_HIMBAECHEL_MISTRAL_DEVICES)
        message(FATAL_ERROR "Device ${device} is not a supported Cyclone V device")
    endif()

    add_bba_produce_command(
        TARGET  nextpnr-himbaechel-mistral-bba
        COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/gen/arch_gen.py
            --lib ${HIMBAECHEL_MISTRAL_LIBDIR}
            --device ${device}
            --bba ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba.new
        OUTPUT
            ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        INPUTS
            ${CMAKE_CURRENT_SOURCE_DIR}/gen/arch_gen.py
            ${CMAKE_CURRENT_SOURCE_DIR}/constids.inc
    )

    add_bba_compile_command(
        TARGET  nextpnr-himbaechel-mistral-chipdb
        OUTPUT  himbaechel/mistral/chipdb-${device}.bin
        INPUT   ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        MODE    binary
    )
endforeach()
