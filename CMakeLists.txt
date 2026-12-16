cmake_minimum_required(VERSION 3.16)
project(ZoomBlaster VERSION 0.3.2 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)
add_compile_definitions(ZOOMBLASTER_VERSION="${PROJECT_VERSION}")

set(ZOOMBLASTER_SOURCES src/log.c src/adapter.c src/drive.c src/disk_format.c src/disk_transfer.c src/disk_formatter.c src/bus_test.c src/system.c src/image.c)

# ---- The program ----
# Set LIBUSB_ROOT to a folder holding include/libusb-1.0 and lib/libusb-1.0.a to
# build that copy in; otherwise the system's libusb-1.0 is used.
option(BUILD_PROGRAM "Build the image program (needs libusb-1.0)" ON)
if(BUILD_PROGRAM)
    add_executable(image ${ZOOMBLASTER_SOURCES} src/transport_libusb.c)
    if(LIBUSB_ROOT)
        target_include_directories(image PRIVATE "${LIBUSB_ROOT}/include/libusb-1.0")
        target_link_libraries(image PRIVATE "${LIBUSB_ROOT}/lib/libusb-1.0.a")
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
        target_link_libraries(image PRIVATE PkgConfig::LIBUSB)
    endif()
    if(WIN32)
        target_link_options(image PRIVATE -static)
        target_link_libraries(image PRIVATE winmm)
    elseif(UNIX AND NOT APPLE AND LIBUSB_ROOT)
        target_link_libraries(image PRIVATE pthread)
    endif()
endif()

# ---- The same program, wired to a simulated ZoomFloppy (Linux) ----
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    enable_testing()
    set(FIRMWARE tests/firmware/original)
    add_library(firmware STATIC
        ${FIRMWARE}/main.c ${FIRMWARE}/commands.c ${FIRMWARE}/iec.c ${FIRMWARE}/ieee.c ${FIRMWARE}/s1.c
        ${FIRMWARE}/s2.c ${FIRMWARE}/pp.c ${FIRMWARE}/p2.c ${FIRMWARE}/nib.c ${FIRMWARE}/board-zoomfloppy.c
        tests/firmware/tape_stub.c)
    set_target_properties(firmware PROPERTIES C_EXTENSIONS ON)
    target_include_directories(firmware PRIVATE tests/firmware/stubs ${FIRMWARE})
    target_compile_definitions(firmware PRIVATE MODEL=ZOOMFLOPPY F_CPU=16000000UL
        __XUM1541_GIT_REVISION__="05c04338" main=firmware_main)
    target_compile_options(firmware PRIVATE -w)

    add_executable(image-simulated ${ZOOMBLASTER_SOURCES}
        tests/simulator/simulator.c tests/simulator/cpu6502.c tests/simulator/drive1541.c tests/simulator/drive_ieee.c)
    target_include_directories(image-simulated PRIVATE src tests/firmware/stubs)
    target_link_libraries(image-simulated PRIVATE firmware)

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        add_test(NAME simulated-drives COMMAND Python3::Interpreter
            ${CMAKE_SOURCE_DIR}/tests/run_tests.py $<TARGET_FILE:image-simulated>)
    endif()
endif()
