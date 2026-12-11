# 1. Full IEEE 1801 Low-Power Engine (libsystemc-lp / SystemC::lp)
add_library(systemc-lp
    sysc_lp/upf/sclp_upf_ir.cpp
    sysc_lp/upf/sclp_tcl_loader.cpp
    sysc_lp/upf/sclp_cpf_parser.cpp
    sysc_lp/kernel/sclp_simcontext.cpp
    sysc_lp/kernel/sclp_elaborator.cpp
    sysc_lp/kernel/sclp_supply_solver.cpp
    sysc_lp/kernel/sclp_strategy_eval.cpp
    sysc_lp/kernel/sclp_pst_checker.cpp
    sysc_lp/supply/sclp_upf_pkg.cpp
    sysc_lp/tracing/sclp_trace.cpp
)
add_library(SystemCLP::systemc-lp ALIAS systemc-lp)
add_library(SystemCLP::lp ALIAS systemc-lp)
add_library(SystemC::lp ALIAS systemc-lp)

target_compile_features(systemc-lp PUBLIC cxx_std_17)
target_compile_definitions(systemc-lp
    PRIVATE
        SCLP_BUILD
        $<$<BOOL:${SYSTEMC_LP_ENABLE_TCL}>:SCLP_ENABLE_TCL_BACKEND>
        $<$<BOOL:${APPLE}>:TCL_SILENCE_DEPRECATION=1>
)
target_compile_options(systemc-lp PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
        -Wall -Wextra -Werror -Wno-unused-parameter>
)
target_include_directories(systemc-lp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        $<$<BOOL:${SYSTEMC_LP_ENABLE_TCL}>:${TCL_INCLUDE_PATH}>
)
target_link_libraries(systemc-lp
    PUBLIC
        SystemC::systemc
    PRIVATE
        $<$<BOOL:${SYSTEMC_LP_ENABLE_TCL}>:${TCL_LIBRARY}>
)
set_target_properties(systemc-lp PROPERTIES
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
)

# 2. Zero-Overhead / Zero-Tcl Drop-In Stub (libsystemc-lp-stub / SystemC::lp_stub)
add_library(systemc-lp-stub
    systemc_lp_stub.cpp
)
add_library(SystemCLP::systemc-lp-stub ALIAS systemc-lp-stub)
add_library(SystemCLP::lp_stub ALIAS systemc-lp-stub)
add_library(SystemC::lp_stub ALIAS systemc-lp-stub)

target_compile_features(systemc-lp-stub PUBLIC cxx_std_17)
target_compile_definitions(systemc-lp-stub PRIVATE SCLP_BUILD)
target_compile_options(systemc-lp-stub PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
        -Wall -Wextra -Werror -Wno-unused-parameter>
)
target_include_directories(systemc-lp-stub
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(systemc-lp-stub PUBLIC SystemC::systemc)
set_target_properties(systemc-lp-stub PROPERTIES
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
)

# 3. Header-only optional DV bridge component targets (SystemCLP::{uvm,fc4sc,crave,verilator,tlm})
set(_sclp_bridge_components uvm fc4sc crave verilator tlm)
set(_sclp_bridge_targets "")
foreach(_comp IN LISTS _sclp_bridge_components)
    set(_tgt "systemc-lp-${_comp}")
    add_library(${_tgt} INTERFACE)
    target_link_libraries(${_tgt} INTERFACE systemc-lp)
    set_target_properties(${_tgt} PROPERTIES EXPORT_NAME "${_comp}")
    add_library(SystemCLP::${_comp} ALIAS ${_tgt})
    list(APPEND _sclp_bridge_targets ${_tgt})
endforeach()

install(
    TARGETS systemc-lp systemc-lp-stub ${_sclp_bridge_targets}
    EXPORT SystemCLPTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

install(
    FILES systemc-lp systemc-lp.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

install(
    DIRECTORY sysc_lp/
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/sysc_lp"
    FILES_MATCHING
        PATTERN "*_internal.h" EXCLUDE
        PATTERN "*.h"
        PATTERN "*.sv"
)
