cmake_minimum_required(VERSION 3.16...3.31)

project(SystemCLP VERSION 1.1.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(BUILD_SHARED_LIBS "Build shared libraries" ON)
option(ENABLE_TESTING "Build systemc-lp unit and integration tests" ON)
option(SYSTEMC_LP_ENABLE_TCL "Enable embedded libtcl IEEE 1801 .upf script loader" ON)

find_package(SystemCLanguage 3.0 CONFIG REQUIRED)

if(SYSTEMC_LP_ENABLE_TCL)
    # Query FindTCL quietly first so headless Linux servers with tcl-dev
    # installed (but without X11 tk-dev / TK_INCLUDE_PATH) configure cleanly.
    find_package(TCL QUIET)
    if(NOT TCL_LIBRARY)
        find_library(TCL_LIBRARY NAMES tcl tcl8.6 tcl86 tcl8.7 tcl9.0)
    endif()
    if(NOT TCL_INCLUDE_PATH)
        find_path(TCL_INCLUDE_PATH NAMES tcl.h
            PATH_SUFFIXES tcl tcl8.6 tcl8.7 tcl9.0 include/tcl include/tcl8.6)
    endif()
    if(NOT TCL_LIBRARY OR NOT TCL_INCLUDE_PATH)
        message(FATAL_ERROR
            "SYSTEMC_LP_ENABLE_TCL=ON requires libtcl and tcl.h "
            "(TCL_LIBRARY='${TCL_LIBRARY}', TCL_INCLUDE_PATH='${TCL_INCLUDE_PATH}').")
    endif()
    message(STATUS "Using Tcl: ${TCL_LIBRARY} (headers: ${TCL_INCLUDE_PATH})")
endif()

add_subdirectory(src)

if(ENABLE_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()

set(INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/SystemCLP")

configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/SystemCLPConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/SystemCLPConfig.cmake"
    INSTALL_DESTINATION "${INSTALL_CMAKEDIR}"
)

write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/SystemCLPConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(
    EXPORT SystemCLPTargets
    FILE SystemCLPTargets.cmake
    NAMESPACE SystemCLP::
    DESTINATION "${INSTALL_CMAKEDIR}"
)

install(
    FILES
        "${PROJECT_BINARY_DIR}/SystemCLPConfig.cmake"
        "${PROJECT_BINARY_DIR}/SystemCLPConfigVersion.cmake"
        "${PROJECT_SOURCE_DIR}/cmake/SystemCLPVerilator.cmake"
        "${PROJECT_SOURCE_DIR}/cmake/gen_verilator_bind.py"
    DESTINATION "${INSTALL_CMAKEDIR}"
)

install(
    FILES
        "${PROJECT_SOURCE_DIR}/README.md"
        "${PROJECT_SOURCE_DIR}/LICENSE"
        "${PROJECT_SOURCE_DIR}/CITATION.cff"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)

install(
    DIRECTORY "${PROJECT_SOURCE_DIR}/docs/"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}/docs"
    FILES_MATCHING PATTERN "*.md"
)
