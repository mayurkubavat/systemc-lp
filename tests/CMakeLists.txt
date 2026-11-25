function(sclp_compile_warnings target_name)
    target_compile_options(${target_name} PRIVATE
        $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
            -Wall -Wextra -Werror -Wno-unused-parameter>
    )
endfunction()

# 1. UPF Tcl Loader & IR tests
add_executable(test_upf_tcl_parser test_upf_tcl_parser.cpp)
target_link_libraries(test_upf_tcl_parser PRIVATE SystemC::sclp)
sclp_compile_warnings(test_upf_tcl_parser)
add_test(NAME upf_tcl_parser COMMAND test_upf_tcl_parser)

# 2. Native SystemC RTL Low-Power Kernel Semantics (ISO / RET / Switch / PST / LS / VCD)
add_executable(test_sc_rtl_low_power test_sc_rtl_low_power.cpp)
target_link_libraries(test_sc_rtl_low_power PRIVATE SystemC::sclp)
sclp_compile_warnings(test_sc_rtl_low_power)
add_test(NAME sc_rtl_low_power COMMAND test_sc_rtl_low_power)

# 3. Three-Tier Swap-In / Swap-Out Verification (CLI Off, CLI On, Link Stub, Compile Elision)
add_executable(test_swap_full test_swap_modes.cpp)
target_link_libraries(test_swap_full PRIVATE SystemC::sclp)
sclp_compile_warnings(test_swap_full)

add_executable(test_swap_stub test_swap_modes.cpp)
target_link_libraries(test_swap_stub PRIVATE SystemC::sclp_stub)
sclp_compile_warnings(test_swap_stub)

add_executable(test_swap_elided test_swap_modes.cpp)
target_include_directories(test_swap_elided PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(test_swap_elided PRIVATE SCLP_DISABLE)
target_link_libraries(test_swap_elided PRIVATE SystemC::systemc)
sclp_compile_warnings(test_swap_elided)

add_test(NAME swap_mode_cli_off
    COMMAND test_swap_full --expect-lp 0)
add_test(NAME swap_mode_cli_on
    COMMAND test_swap_full --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --expect-lp 1)
add_test(NAME swap_mode_link_stub
    COMMAND test_swap_stub --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --expect-lp 0)
add_test(NAME swap_mode_compile_disable
    COMMAND test_swap_elided --expect-lp 0)
