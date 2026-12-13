# SystemCLPVerilator.cmake
# Zero-touch Verilator --sc + IEEE 1801 UPF integration helper for systemc-lp.

include_guard(GLOBAL)

set(_SCLP_VERILATOR_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(systemc_lp_verilate)
    set(options)
    set(oneValueArgs TARGET PREFIX TOP_MODULE)
    set(multiValueArgs SOURCES VERILATOR_ARGS)
    cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT ARG_TARGET OR NOT ARG_SOURCES)
        message(FATAL_ERROR "systemc_lp_verilate requires TARGET and SOURCES")
    endif()

    if(NOT ARG_PREFIX)
        set(ARG_PREFIX "V${ARG_TARGET}")
    endif()

    find_program(SCLP_VERILATOR_BIN verilator REQUIRED)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    execute_process(
        COMMAND "${SCLP_VERILATOR_BIN}" -getenv VERILATOR_ROOT
        OUTPUT_VARIABLE _VROOT
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )

    # Resolve SystemC include and library directories from SystemC::systemc target
    get_target_property(_SC_INC SystemC::systemc INTERFACE_INCLUDE_DIRECTORIES)
    list(GET _SC_INC 0 _SC_INC_DIR)
    set(_SC_LOC "")
    get_target_property(_SC_CFGS SystemC::systemc IMPORTED_CONFIGURATIONS)
    if(_SC_CFGS)
        foreach(_CFG IN LISTS _SC_CFGS)
            get_target_property(_SC_LOC SystemC::systemc "IMPORTED_LOCATION_${_CFG}")
            if(_SC_LOC)
                break()
            endif()
        endforeach()
    endif()
    if(NOT _SC_LOC)
        get_target_property(_SC_LOC SystemC::systemc IMPORTED_LOCATION)
    endif()
    if(_SC_LOC)
        get_filename_component(_SC_LIB_DIR "${_SC_LOC}" DIRECTORY)
    else()
        set(_SC_LIB_DIR "")
    endif()

    # Locate systemc_lp_upf_pkg.sv from SystemCLP::systemc-lp INTERFACE_INCLUDE_DIRECTORIES
    set(_UPF_PKG_SV "")
    if(TARGET SystemCLP::systemc-lp)
        get_target_property(_SCLP_INC SystemCLP::systemc-lp INTERFACE_INCLUDE_DIRECTORIES)
        if(_SCLP_INC)
            foreach(_DIR IN LISTS _SCLP_INC)
                string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" _CLEAN_DIR "${_DIR}")
                if(EXISTS "${_CLEAN_DIR}/sysc_lp/sv/systemc_lp_upf_pkg.sv")
                    set(_UPF_PKG_SV "${_CLEAN_DIR}/sysc_lp/sv/systemc_lp_upf_pkg.sv")
                    break()
                endif()
            endforeach()
        endif()
    endif()
    if(NOT _UPF_PKG_SV OR NOT EXISTS "${_UPF_PKG_SV}")
        foreach(_CAND IN ITEMS
            "${_SCLP_VERILATOR_DIR}/../src/sysc_lp/sv/systemc_lp_upf_pkg.sv"
            "${_SCLP_VERILATOR_DIR}/../../../include/sysc_lp/sv/systemc_lp_upf_pkg.sv"
            "${_SCLP_VERILATOR_DIR}/../../../../include/sysc_lp/sv/systemc_lp_upf_pkg.sv")
            if(EXISTS "${_CAND}")
                set(_UPF_PKG_SV "${_CAND}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT _UPF_PKG_SV OR NOT EXISTS "${_UPF_PKG_SV}")
        message(FATAL_ERROR "systemc_lp_verilate could not locate sysc_lp/sv/systemc_lp_upf_pkg.sv")
    endif()

    set(_MDIR "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${ARG_TARGET}_vlt.dir")
    set(_BIND_HDR "${_MDIR}/${ARG_PREFIX}_sclp_bind.h")
    set(_TOP_FLAG "")
    if(ARG_TOP_MODULE)
        set(_TOP_FLAG --top-module "${ARG_TOP_MODULE}")
    endif()

    # Run Verilator at configure/generate or custom-command time so we know exact generated .cpp list
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${ARG_SOURCES}
        "${_UPF_PKG_SV}"
        "${_SCLP_VERILATOR_DIR}/gen_verilator_bind.py")
    file(MAKE_DIRECTORY "${_MDIR}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "SYSTEMC_INCLUDE=${_SC_INC_DIR}"
            "SYSTEMC_LIBDIR=${_SC_LIB_DIR}"
            "${SCLP_VERILATOR_BIN}" --sc --public-flat-rw
            --prefix "${ARG_PREFIX}"
            --Mdir "${_MDIR}"
            ${_TOP_FLAG}
            ${ARG_VERILATOR_ARGS}
            "${_UPF_PKG_SV}"
            ${ARG_SOURCES}
        RESULT_VARIABLE _VRC
    )
    if(NOT _VRC EQUAL 0)
        message(FATAL_ERROR "Verilator failed with exit code ${_VRC} for target ${ARG_TARGET}")
    endif()

    set(_BIND_TOP_ARGS "")
    if(ARG_TOP_MODULE)
        set(_BIND_TOP_ARGS --top-module "${ARG_TOP_MODULE}")
    endif()
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${_SCLP_VERILATOR_DIR}/gen_verilator_bind.py"
            --mdir "${_MDIR}"
            --prefix "${ARG_PREFIX}"
            ${_BIND_TOP_ARGS}
            --output "${_BIND_HDR}"
        RESULT_VARIABLE _BRC
    )
    if(NOT _BRC EQUAL 0)
        message(FATAL_ERROR "gen_verilator_bind.py failed for ${ARG_PREFIX}")
    endif()

    file(GLOB _VLT_GEN_CPPS "${_MDIR}/${ARG_PREFIX}*.cpp")

    set(_VLT_RT_CPPS
        "${_VROOT}/include/verilated.cpp"
        "${_VROOT}/include/verilated_threads.cpp"
    )
    if(EXISTS "${_VROOT}/include/verilated_dpi.cpp")
        list(APPEND _VLT_RT_CPPS "${_VROOT}/include/verilated_dpi.cpp")
    endif()

    add_library(${ARG_TARGET}_vlt OBJECT ${_VLT_GEN_CPPS} ${_VLT_RT_CPPS})
    target_compile_definitions(${ARG_TARGET}_vlt PUBLIC VM_SC=1)
    target_include_directories(${ARG_TARGET}_vlt PUBLIC
        "${_MDIR}"
        "${_VROOT}/include"
        "${_VROOT}/include/vltstd"
    )
    target_link_libraries(${ARG_TARGET}_vlt PUBLIC SystemC::systemc)
    target_compile_options(${ARG_TARGET}_vlt PRIVATE -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare)

    target_sources(${ARG_TARGET} PRIVATE $<TARGET_OBJECTS:${ARG_TARGET}_vlt>)
    target_compile_definitions(${ARG_TARGET} PRIVATE VM_SC=1)
    target_include_directories(${ARG_TARGET} PRIVATE
        "${_MDIR}"
        "${_VROOT}/include"
        "${_VROOT}/include/vltstd"
    )
endfunction()
