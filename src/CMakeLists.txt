# 1. Full IEEE 1801 Low-Power Engine (SystemC::sclp)
add_library(sclp
    sysc_lp/upf/sclp_upf_ir.cpp
    sysc_lp/upf/sclp_tcl_loader.cpp
    sysc_lp/kernel/sclp_simcontext.cpp
    sysc_lp/supply/sclp_upf_pkg.cpp
    sysc_lp/tracing/sclp_trace.cpp
)
add_library(SystemCLP::sclp ALIAS sclp)
add_library(SystemC::sclp ALIAS sclp)

target_compile_features(sclp PUBLIC cxx_std_17)
target_compile_definitions(sclp
    PRIVATE
        SCLP_BUILD
        $<$<BOOL:${SCLP_ENABLE_TCL}>:SCLP_ENABLE_TCL_BACKEND>
        $<$<BOOL:${APPLE}>:TCL_SILENCE_DEPRECATION=1>
)
target_compile_options(sclp PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
        -Wall -Wextra -Werror -Wno-unused-parameter>
)
target_include_directories(sclp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        $<$<BOOL:${SCLP_ENABLE_TCL}>:${TCL_INCLUDE_PATH}>
)
target_link_libraries(sclp
    PUBLIC
        SystemC::systemc
    PRIVATE
        $<$<BOOL:${SCLP_ENABLE_TCL}>:${TCL_LIBRARY}>
)
set_target_properties(sclp PROPERTIES
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
)

# 2. Zero-Overhead / Zero-Tcl Drop-In Stub (SystemC::sclp_stub)
add_library(sclp_stub
    sclp_stub.cpp
)
add_library(SystemCLP::sclp_stub ALIAS sclp_stub)
add_library(SystemC::sclp_stub ALIAS sclp_stub)

target_compile_features(sclp_stub PUBLIC cxx_std_17)
target_compile_definitions(sclp_stub PRIVATE SCLP_BUILD)
target_compile_options(sclp_stub PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
        -Wall -Wextra -Werror -Wno-unused-parameter>
)
target_include_directories(sclp_stub
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(sclp_stub PUBLIC SystemC::systemc)
set_target_properties(sclp_stub PROPERTIES
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
)

install(
    TARGETS sclp sclp_stub
    EXPORT SystemCLPTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

install(
    FILES sclp sclp.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

install(
    DIRECTORY sysc_lp/
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/sysc_lp"
    FILES_MATCHING PATTERN "*.h"
)
