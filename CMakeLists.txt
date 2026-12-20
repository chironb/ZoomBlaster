cmake_minimum_required(VERSION 3.16)
project(ZoomBlaster VERSION 0.20.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)
add_compile_definitions(ZOOMBLASTER_VERSION="${PROJECT_VERSION}")

set(ZOOMBLASTER_SOURCES src/log.c src/adapter.c src/drive.c src/drive_model.c src/disk_format.c src/disk_transfer.c src/disk_formatter.c src/bus_test.c src/directory.c src/file_writer.c src/relative.c src/system.c src/common.c)

set(zbimage_SOURCE src/image.c)
set(zbfile_SOURCE src/file.c)
set(zbdrive_SOURCE src/drive_program.c)

# ---- The programs ----
# Set LIBUSB_ROOT to a folder holding include/libusb-1.0 and lib/libusb-1.0.a to
# build that copy in; otherwise the system's libusb-1.0 is used.
option(BUILD_PROGRAM "Build the programs (needs libusb-1.0)" ON)
if(BUILD_PROGRAM)
    if(NOT LIBUSB_ROOT)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
    endif()
    foreach(program zbimage zbfile zbdrive)
        add_executable(${program} ${ZOOMBLASTER_SOURCES} ${${program}_SOURCE} src/transport_libusb.c)
        if(LIBUSB_ROOT)
            target_include_directories(${program} PRIVATE "${LIBUSB_ROOT}/include/libusb-1.0")
            target_link_libraries(${program} PRIVATE "${LIBUSB_ROOT}/lib/libusb-1.0.a")
        else()
            target_link_libraries(${program} PRIVATE PkgConfig::LIBUSB)
        endif()
        if(WIN32)
            target_link_options(${program} PRIVATE -static)
            target_link_libraries(${program} PRIVATE winmm)
        elseif(UNIX AND NOT APPLE AND LIBUSB_ROOT)
            target_link_libraries(${program} PRIVATE pthread)
        endif()
    endforeach()
    if(WIN32 AND LIBUSB_ROOT)
        # ---- For the emulator VICE: a file called opencbm.dll ----
        add_library(opencbm SHARED ${ZOOMBLASTER_SOURCES} src/vice_opencbm.c src/transport_libusb.c)
        set_target_properties(opencbm PROPERTIES PREFIX "")
        target_include_directories(opencbm PRIVATE "${LIBUSB_ROOT}/include/libusb-1.0")
        target_link_libraries(opencbm PRIVATE "${LIBUSB_ROOT}/lib/libusb-1.0.a" winmm)
        target_link_options(opencbm PRIVATE -static)
    endif()
endif()

# ---- The same programs, wired to a simulated ZoomFloppy (Linux) ----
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

    foreach(program zbimage zbfile zbdrive)
        add_executable(${program}-simulated ${ZOOMBLASTER_SOURCES} ${${program}_SOURCE}
            tests/simulator/simulator.c tests/simulator/cpu6502.c tests/simulator/drive1541.c tests/simulator/drive1581.c tests/simulator/drive_ieee.c)
        target_include_directories(${program}-simulated PRIVATE src tests/firmware/stubs)
        target_link_libraries(${program}-simulated PRIVATE firmware)
    endforeach()

    # What VICE would do with opencbm.dll, in one program
    add_executable(vice-simulated tests/vice_calls.c src/vice_opencbm.c ${ZOOMBLASTER_SOURCES}
        tests/simulator/simulator.c tests/simulator/cpu6502.c tests/simulator/drive1541.c tests/simulator/drive1581.c tests/simulator/drive_ieee.c)
    target_include_directories(vice-simulated PRIVATE src tests/firmware/stubs)
    target_link_libraries(vice-simulated PRIVATE firmware)

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        add_test(NAME simulated-drives COMMAND Python3::Interpreter
            ${CMAKE_SOURCE_DIR}/tests/run_tests.py $<TARGET_FILE:zbimage-simulated>)
    endif()
endif()
