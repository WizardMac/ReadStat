# CMake build for Windows with MSVC (Visual Studio) only.
#
# The Autotools build (configure.ac, Makefile.am) is the authoritative build
# of ReadStat and is used on all other platforms and toolchains, including
# MinGW/MSYS2. This file mirrors it for Windows so that Visual Studio users
# get a native project with vcpkg dependencies and Test Explorer support.
# When adding sources or tests to Makefile.am, please add them here too.
#
# See the "Installation on Windows" section of README.md for usage.

cmake_minimum_required(VERSION 3.21)

# Single source of truth for the version: AC_INIT in configure.ac
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/configure.ac" _ac_init REGEX "^AC_INIT\\(")
string(REGEX MATCH "\\[([0-9]+\\.[0-9]+\\.[0-9]+)\\]" _ "${_ac_init}")
if(NOT CMAKE_MATCH_1)
    message(FATAL_ERROR "Could not read the version from AC_INIT in configure.ac")
endif()

project(ReadStat VERSION ${CMAKE_MATCH_1} LANGUAGES C)

# Reconfigure when the version in configure.ac changes
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS configure.ac)

if(NOT MSVC)
    message(FATAL_ERROR
        "The CMake build of ReadStat is for Windows with MSVC only. "
        "Elsewhere, including MinGW/MSYS2, use the Autotools build: "
        "./autogen.sh && ./configure && make")
endif()

option(READSTAT_WITH_CSV  "readstat tool: read CSV files (needs libcsv, vcpkg feature 'csv')" OFF)
option(READSTAT_WITH_XLSX "readstat tool: write XLSX files (needs libxlsxwriter, vcpkg feature 'xlsx')" OFF)
option(BUILD_TESTING "Build the tests" ON)

if(BUILD_TESTING)
    enable_testing()
endif()

find_package(Iconv REQUIRED)
find_package(ZLIB REQUIRED)

# Match the Autotools build's GCC/Clang -Wall: these MSVC /W3 warnings
# (implicit narrowing conversions, signed/unsigned comparisons) are not
# part of -Wall there, so they are not treated as errors here either.
#   C4244, C4267: conversion, possible loss of data (cf. -Wconversion)
#   C4018: signed/unsigned mismatch (cf. -Wsign-compare, not in -Wall for C)
add_compile_options(/W3 /WX /wd4244 /wd4267 /wd4018)
add_compile_definitions(_CRT_SECURE_NO_WARNINGS)

# ---------------------------------------------------------------------------
# Library (libreadstat_la_SOURCES)
# ---------------------------------------------------------------------------

add_library(libreadstat STATIC
    src/CKHashTable.c
    src/readstat_bits.c
    src/readstat_convert.c
    src/readstat_error.c
    src/readstat_io_unistd.c
    src/readstat_malloc.c
    src/readstat_metadata.c
    src/readstat_parser.c
    src/readstat_value.c
    src/readstat_variable.c
    src/readstat_writer.c
    src/sas/ieee.c
    src/sas/readstat_sas.c
    src/sas/readstat_sas7bcat_read.c
    src/sas/readstat_sas7bcat_write.c
    src/sas/readstat_sas7bdat_read.c
    src/sas/readstat_sas7bdat_write.c
    src/sas/readstat_sas_rle.c
    src/sas/readstat_sas_rdc.c
    src/sas/readstat_xport.c
    src/sas/readstat_xport_read.c
    src/sas/readstat_xport_write.c
    src/sas/readstat_xport_parse_format.c
    src/spss/readstat_por.c
    src/spss/readstat_por_parse.c
    src/spss/readstat_por_read.c
    src/spss/readstat_por_write.c
    src/spss/readstat_sav.c
    src/spss/readstat_sav_compress.c
    src/spss/readstat_sav_parse.c
    src/spss/readstat_sav_parse_timestamp.c
    src/spss/readstat_sav_parse_mr_name.c
    src/spss/readstat_sav_read.c
    src/spss/readstat_sav_write.c
    src/spss/readstat_spss.c
    src/spss/readstat_spss_parse.c
    src/stata/readstat_dta.c
    src/stata/readstat_dta_parse_timestamp.c
    src/stata/readstat_dta_read.c
    src/stata/readstat_dta_write.c
    src/txt/commands_util.c
    src/txt/readstat_copy.c
    src/txt/readstat_sas_commands_read.c
    src/txt/readstat_spss_commands_read.c
    src/txt/readstat_schema.c
    src/txt/readstat_stata_dictionary_read.c
    src/txt/readstat_txt_read.c
    # HAVE_ZLIB
    src/spss/readstat_zsav_compress.c
    src/spss/readstat_zsav_read.c
    src/spss/readstat_zsav_write.c
)
target_include_directories(libreadstat PUBLIC src)
target_compile_definitions(libreadstat PRIVATE HAVE_ZLIB=1)
target_link_libraries(libreadstat PUBLIC Iconv::Iconv ZLIB::ZLIB)

# ---------------------------------------------------------------------------
# Command-line tools (bin_PROGRAMS)
# ---------------------------------------------------------------------------

add_executable(readstat
    src/bin/readstat.c
    src/bin/read_csv/jsmn.c
    src/bin/read_csv/json_metadata.c
    src/bin/read_csv/mod_csv.c
    src/bin/read_csv/mod_dta.c
    src/bin/read_csv/mod_sav.c
    src/bin/read_csv/value.c
    src/bin/write/double_decimals.c
    src/bin/write/mod_csv.c
    src/bin/write/mod_readstat.c
    src/bin/write/module_util.c
    src/bin/util/file_format.c
    src/bin/util/quote_and_escape.c
    src/bin/util/readstat_dta_days.c
    src/bin/util/readstat_sav_date.c
)
target_compile_definitions(readstat PRIVATE READSTAT_VERSION="${PROJECT_VERSION}" HAVE_ZLIB=1)
target_link_libraries(readstat PRIVATE libreadstat)

if(READSTAT_WITH_CSV)
    find_path(CSV_INCLUDE_DIR csv.h REQUIRED)
    find_library(CSV_LIBRARY NAMES csv libcsv REQUIRED)
    target_sources(readstat PRIVATE src/bin/read_csv/read_csv.c)
    target_include_directories(readstat PRIVATE ${CSV_INCLUDE_DIR})
    target_compile_definitions(readstat PRIVATE HAVE_CSVREADER=1)
    target_link_libraries(readstat PRIVATE ${CSV_LIBRARY})
endif()

if(READSTAT_WITH_XLSX)
    find_path(XLSXWRITER_INCLUDE_DIR xlsxwriter.h REQUIRED)
    find_library(XLSXWRITER_LIBRARY NAMES xlsxwriter libxlsxwriter REQUIRED)
    target_sources(readstat PRIVATE src/bin/write/mod_xlsx.c)
    target_include_directories(readstat PRIVATE ${XLSXWRITER_INCLUDE_DIR})
    target_compile_definitions(readstat PRIVATE HAVE_XLSXWRITER=1)
    target_link_libraries(readstat PRIVATE ${XLSXWRITER_LIBRARY})
endif()

add_executable(extract_metadata
    src/bin/extract_metadata.c
    src/bin/write/json/write_missing_values.c
    src/bin/write/json/write_value_labels.c
    src/bin/util/file_format.c
    src/bin/util/quote_and_escape.c
    src/bin/util/readstat_dta_days.c
    src/bin/util/readstat_sav_date.c
)
target_link_libraries(extract_metadata PRIVATE libreadstat)

# ---------------------------------------------------------------------------
# Tests (check_PROGRAMS / TESTS)
# ---------------------------------------------------------------------------

if(BUILD_TESTING)
    # readstat_add_test(<name> [LINK_LIBREADSTAT] SOURCES <src>...)
    function(readstat_add_test name)
        cmake_parse_arguments(ARG "LINK_LIBREADSTAT" "" "SOURCES" ${ARGN})
        add_executable(${name} ${ARG_SOURCES})
        target_include_directories(${name} PRIVATE src)
        if(ARG_LINK_LIBREADSTAT)
            target_link_libraries(${name} PRIVATE libreadstat)
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    readstat_add_test(test_readstat LINK_LIBREADSTAT SOURCES
        src/test/test_buffer.c
        src/test/test_buffer_io.c
        src/test/test_dta.c
        src/test/test_error.c
        src/test/test_read.c
        src/test/test_readstat.c
        src/test/test_sas.c
        src/test/test_sav.c
        src/test/test_write.c)
    # test_buffer.c finds resources/ through this, also when the test is
    # started outside of CTest
    target_compile_definitions(test_readstat PRIVATE DEBUG=1
        READSTAT_TEST_SRCDIR="${CMAKE_CURRENT_SOURCE_DIR}")

    readstat_add_test(test_dta_days LINK_LIBREADSTAT SOURCES
        src/bin/util/readstat_dta_days.c
        src/test/test_dta_days.c)

    readstat_add_test(test_sav_date LINK_LIBREADSTAT SOURCES
        src/bin/util/readstat_sav_date.c
        src/test/test_sav_date.c)

    readstat_add_test(test_double_decimals SOURCES
        src/bin/write/double_decimals.c
        src/test/test_double_decimals.c)

    readstat_add_test(test_json_metadata SOURCES
        src/bin/read_csv/jsmn.c
        src/bin/read_csv/json_metadata.c
        src/test/test_json_metadata.c)

    readstat_add_test(test_sav_format LINK_LIBREADSTAT SOURCES
        src/bin/read_csv/jsmn.c
        src/bin/read_csv/json_metadata.c
        src/bin/read_csv/mod_sav.c
        src/bin/read_csv/value.c
        src/bin/util/readstat_sav_date.c
        src/bin/write/mod_readstat.c
        src/bin/write/module_util.c
        src/test/test_sav_format.c)

    readstat_add_test(test_json_missing_values LINK_LIBREADSTAT SOURCES
        src/bin/util/quote_and_escape.c
        src/bin/util/readstat_dta_days.c
        src/bin/util/readstat_sav_date.c
        src/bin/write/json/write_missing_values.c
        src/test/test_json_missing_values.c)
endif()
