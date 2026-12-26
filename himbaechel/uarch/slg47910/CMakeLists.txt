set(SOURCES
    constids.inc
    emit.cc
    pack.cc
    pack_io.cc
    pcf.cc
    slg47910.cc
    slg47910.h
)

add_nextpnr_himbaechel_microarchitecture(${uarch}
    CORE_SOURCES ${SOURCES}
)

set(HIMBAECHEL_SLG47910_DB "" CACHE PATH "Path to a Project-Inkwell/forgefpga-db checkout")

if (NOT IMPORT_BBA_FILES)
    if (NOT HIMBAECHEL_SLG47910_DB)
        message(FATAL_ERROR
            "Set HIMBAECHEL_SLG47910_DB to a Project-Inkwell/forgefpga-db checkout.")
    endif()

    foreach (input graph hops timing)
        set(path "${HIMBAECHEL_SLG47910_DB}/slg47910/${input}.json")

        if (NOT EXISTS "${path}")
            message(FATAL_ERROR
                "Missing ${path}. Set HIMBAECHEL_SLG47910_DB to a forgefpga-db checkout.")
        endif()

        list(APPEND db_inputs "${path}")
    endforeach()
endif()

add_bba_produce_command(
    TARGET  nextpnr-himbaechel-slg47910-bba
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/gen/slg47910_gen.py
        --db ${HIMBAECHEL_SLG47910_DB}
        --bba ${CMAKE_CURRENT_BINARY_DIR}/chipdb-slg47910.bba.new
    OUTPUT
        ${CMAKE_CURRENT_BINARY_DIR}/chipdb-slg47910.bba
    INPUTS
        ${CMAKE_CURRENT_SOURCE_DIR}/gen/slg47910_gen.py
        ${CMAKE_CURRENT_SOURCE_DIR}/constids.inc
        ${CMAKE_CURRENT_SOURCE_DIR}/../../himbaechel_dbgen/chip.py
        ${CMAKE_CURRENT_SOURCE_DIR}/../../himbaechel_dbgen/bba.py
        ${db_inputs}
)

add_bba_compile_command(
    TARGET  nextpnr-himbaechel-slg47910-chipdb
    OUTPUT  himbaechel/slg47910/chipdb-slg47910.bin
    INPUT   ${CMAKE_CURRENT_BINARY_DIR}/chipdb-slg47910.bba
    MODE    binary
)
