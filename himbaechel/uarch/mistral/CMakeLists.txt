set(SOURCES
    bitstream.cc
    constids.inc
    cyclonev.h
    delay.cc
    extra_data.h
    gfx.cc
    globals.cc
    io.cc
    lab.cc
    mistral.cc
    mistral.h
    pack.cc
    pins.cc
    qsf.cc
)

add_nextpnr_himbaechel_microarchitecture(${uarch}
    CORE_SOURCES ${SOURCES}
)

if (NOT IMPORT_BBA_FILES)
    set(MISTRAL_ROOT "" CACHE STRING "Mistral install path")
    if (NOT MISTRAL_ROOT)
        message(FATAL_ERROR "MISTRAL_ROOT must be set to Project Mistral source directory")
    endif()
    file(REAL_PATH "${MISTRAL_ROOT}" MISTRAL_ROOT_DIR EXPAND_TILDE)

    set(MISTRAL_REVISION e8616717ba758d7515a77fdeb8d7ef53f3ac5471)
    execute_process(
        COMMAND git rev-parse HEAD
        WORKING_DIRECTORY ${MISTRAL_ROOT_DIR}
        OUTPUT_VARIABLE MISTRAL_CURRENT_REVISION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if (NOT MISTRAL_CURRENT_REVISION STREQUAL MISTRAL_REVISION)
        message(FATAL_ERROR "Mistral version does not match, run: git checkout ${MISTRAL_REVISION}")
    endif()

    set(MISTRAL_DONT_INSTALL ON)
    add_subdirectory(${MISTRAL_ROOT_DIR}/tools ${CMAKE_CURRENT_BINARY_DIR}/tools)
    add_subdirectory(${MISTRAL_ROOT_DIR}/generator ${CMAKE_CURRENT_BINARY_DIR}/generator)
    add_subdirectory(${MISTRAL_ROOT_DIR}/libmistral ${CMAKE_CURRENT_BINARY_DIR}/libmistral)
    set_property(TARGET mistral PROPERTY POSITION_INDEPENDENT_CODE ON)

    # Python module used by chip database generator
    find_package(Python3 3.5 REQUIRED COMPONENTS Interpreter Development.Module)
    find_package(LibLZMA REQUIRED)
    Python3_add_library(pymistral MODULE gen/pymistral.cc)
    target_include_directories(pymistral PRIVATE ${CMAKE_SOURCE_DIR}/3rdparty/pybind11/include)
    target_link_libraries(pymistral PRIVATE mistral ${LIBLZMA_LIBRARIES})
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
            --lib $<TARGET_FILE_DIR:pymistral>
            --device ${device}
            --bba ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba.new
        OUTPUT
            ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        INPUTS
            ${CMAKE_CURRENT_SOURCE_DIR}/gen/arch_gen.py
            ${CMAKE_CURRENT_SOURCE_DIR}/constids.inc
            pymistral
    )

    add_bba_compile_command(
        TARGET  nextpnr-himbaechel-mistral-chipdb
        OUTPUT  himbaechel/mistral/chipdb-${device}.bin
        INPUT   ${CMAKE_CURRENT_BINARY_DIR}/chipdb-${device}.bba
        MODE    binary
    )
endforeach()
