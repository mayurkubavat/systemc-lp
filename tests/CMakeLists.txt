function(sclp_compile_warnings target_name)
    target_compile_options(${target_name} PRIVATE
        $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:
            -Wall -Wextra -Werror -Wno-unused-parameter>
    )
endfunction()

# 1. UPF Tcl Loader & IR tests
add_executable(test_upf_tcl_parser test_upf_tcl_parser.cpp)
target_link_libraries(test_upf_tcl_parser PRIVATE SystemC::lp)
sclp_compile_warnings(test_upf_tcl_parser)
add_test(NAME upf_tcl_parser COMMAND test_upf_tcl_parser)

# 2. Native SystemC RTL Low-Power Kernel Semantics (ISO / RET / Switch / PST / LS / VCD)
add_executable(test_sc_rtl_low_power test_sc_rtl_low_power.cpp)
target_link_libraries(test_sc_rtl_low_power PRIVATE SystemC::lp)
sclp_compile_warnings(test_sc_rtl_low_power)
add_test(NAME sc_rtl_low_power COMMAND test_sc_rtl_low_power)

# 3. Three-Tier Swap-In / Swap-Out Verification (CLI Off, CLI On, Link Stub, Compile Elision)
add_executable(test_swap_full test_swap_modes.cpp)
target_link_libraries(test_swap_full PRIVATE SystemC::lp)
sclp_compile_warnings(test_swap_full)

add_executable(test_swap_stub test_swap_modes.cpp)
target_link_libraries(test_swap_stub PRIVATE SystemC::lp_stub)
sclp_compile_warnings(test_swap_stub)

add_executable(test_swap_elided test_swap_modes.cpp)
target_include_directories(test_swap_elided PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(test_swap_elided PRIVATE SYSTEMC_LP_DISABLE)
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

# 4. Wave 1: IEEE 1801 Bucket 1 & Bucket 2 Full Spec Semantics + CLI/Env Matrix
add_executable(test_wave1_upf_semantics test_wave1_upf_semantics.cpp)
target_link_libraries(test_wave1_upf_semantics PRIVATE SystemC::lp)
sclp_compile_warnings(test_wave1_upf_semantics)

add_test(NAME wave1_hier_cascade_cthread_tlm
    COMMAND test_wave1_upf_semantics --case hier_cascade --child-dir "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME wave1_bucket1_power_states_mux_ls
    COMMAND test_wave1_upf_semantics --case bucket1)
add_test(NAME wave1_retention_hazards
    COMMAND test_wave1_upf_semantics --case retention_hazards)

add_test(NAME wave1_cli_lp_off
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --lp=off --expect-cli off)
add_test(NAME wave1_cli_no_lp
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --no-lp --expect-cli off)
add_test(NAME wave1_cli_corrupt_zero
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --lp-corrupt=zero --expect-cli zero)
add_test(NAME wave1_cli_corrupt_one
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --lp-corrupt=one --expect-cli one)
add_test(NAME wave1_cli_corrupt_scramble
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --lp-corrupt=scramble --lp-seed=0xBEEF --expect-cli scramble)
add_test(NAME wave1_cli_corrupt_jitter
    COMMAND test_wave1_upf_semantics --case cli_matrix --upf "${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf" --lp-corrupt=jitter --lp-seed=0xCAFE --expect-cli jitter)
add_test(NAME wave1_env_upf_and_disable
    COMMAND "${CMAKE_COMMAND}" -E env
        "SYSTEMC_LP_UPF=${CMAKE_CURRENT_SOURCE_DIR}/swap_fixture.upf"
        "SYSTEMC_LP_DISABLE=1"
        $<TARGET_FILE:test_wave1_upf_semantics> --case cli_matrix --expect-cli off)

# 5. Wave 2: Verilator --sc Zero-Touch SV + UPF + `find_objects` + `import UPF::*;` DPI + CORRUPT_JITTER
find_program(SCLP_TEST_VERILATOR verilator)
if(SCLP_TEST_VERILATOR)
    include("${PROJECT_SOURCE_DIR}/cmake/SystemCLPVerilator.cmake")
    add_executable(test_verilator_sv_upf test_verilator_sv_upf.cpp)
    target_link_libraries(test_verilator_sv_upf PRIVATE SystemC::lp)
    systemc_lp_verilate(
        TARGET     test_verilator_sv_upf
        PREFIX     Vsv_subsys_dut
        TOP_MODULE sv_subsys_dut
        SOURCES    "${CMAKE_CURRENT_SOURCE_DIR}/sv_subsys_dut.sv"
    )
    add_test(NAME wave2_verilator_sv_upf
        COMMAND test_verilator_sv_upf --test-upf "${CMAKE_CURRENT_SOURCE_DIR}/sv_subsys.upf")

    add_executable(test_verilator_sv_upf_ls_inrush test_verilator_sv_upf_ls_inrush.cpp)
    target_link_libraries(test_verilator_sv_upf_ls_inrush PRIVATE SystemC::lp)
    systemc_lp_verilate(
        TARGET     test_verilator_sv_upf_ls_inrush
        PREFIX     Vsv_ls_tile
        TOP_MODULE sv_ls_tile
        SOURCES    "${CMAKE_CURRENT_SOURCE_DIR}/sv_ls_inrush_dut.sv"
    )
    add_test(NAME wave2b_verilator_sv_upf_ls_inrush
        COMMAND test_verilator_sv_upf_ls_inrush --test-upf "${CMAKE_CURRENT_SOURCE_DIR}/sv_ls_inrush.upf" --lp-lint=error)
endif()

# 6. Wave 3: Dual-Rail SRAM, 4-Mode simstate, -resolve, -ack_delay, Z-clamp, set_port_attributes & Auto-SVA
add_executable(test_wave3_sram_simstate_sva test_wave3_sram_simstate_sva.cpp)
target_link_libraries(test_wave3_sram_simstate_sva PRIVATE SystemC::lp)
sclp_compile_warnings(test_wave3_sram_simstate_sva)

find_package(FC4SC QUIET)
if(FC4SC_FOUND OR TARGET FC4SC::fc4sc)
    target_link_libraries(test_wave3_sram_simstate_sva PRIVATE FC4SC::fc4sc)
    target_compile_definitions(test_wave3_sram_simstate_sva PRIVATE SCLP_TEST_WITH_FC4SC)
endif()

add_test(NAME wave3_sram_and_simstates
    COMMAND test_wave3_sram_simstate_sva --case sram_and_simstates)
add_test(NAME wave3_resolve_ackdelay_zclamp_sva
    COMMAND test_wave3_sram_simstate_sva --case resolve_ackdelay_zclamp_sva --lp-ucis "${CMAKE_CURRENT_BINARY_DIR}/wave3_ucis.xml")

# 7. Wave 4 Cross-Tool Formal Alignment Fixes (SCLP-BUG-01..03)
add_executable(test_wave4_cross_tool_fixes test_wave4_cross_tool_fixes.cpp)
target_link_libraries(test_wave4_cross_tool_fixes PRIVATE SystemC::lp)
sclp_compile_warnings(test_wave4_cross_tool_fixes)
add_test(NAME wave4_port_path_and_multi_iso
    COMMAND test_wave4_cross_tool_fixes --case port_path)
add_test(NAME wave4_unresolved_target_diag
    COMMAND test_wave4_cross_tool_fixes --case unresolved_diag)

# 8. Wave 5: Static LP Lint, Explicit Bridge Headers, TLM DMI Invalidation, PST Transitions & Off-Domain SVA
add_executable(test_wave5_lint_dmi_sva_trans test_wave5_lint_dmi_sva_trans.cpp)
target_link_libraries(test_wave5_lint_dmi_sva_trans PRIVATE SystemCLP::tlm SystemCLP::fc4sc)
sclp_compile_warnings(test_wave5_lint_dmi_sva_trans)
if(FC4SC_FOUND OR TARGET FC4SC::fc4sc)
    target_link_libraries(test_wave5_lint_dmi_sva_trans PRIVATE FC4SC::fc4sc)
    target_compile_definitions(test_wave5_lint_dmi_sva_trans PRIVATE SCLP_TEST_WITH_FC4SC)
endif()

add_test(NAME wave5_static_lint_catch
    COMMAND test_wave5_lint_dmi_sva_trans --case static_lint_catch --lp-lint)
add_test(NAME wave5_clean_lint_and_tlm_dmi
    COMMAND test_wave5_lint_dmi_sva_trans --case clean_lint_and_tlm_dmi --lp-lint=error)
add_test(NAME wave5_pst_transitions_and_domain_sva
    COMMAND test_wave5_lint_dmi_sva_trans --case pst_transitions_and_domain_sva --lp-ucis "${CMAKE_CURRENT_BINARY_DIR}/wave5_ucis.xml")
add_test(NAME wave5_simstate_behavior_disable
    COMMAND test_wave5_lint_dmi_sva_trans --case simstate_behavior_disable)

# 9. Wave 6: UPF 3.1 sim_corruption_control, set_retention_elements, Retention Brownout & Multi-Switch Inrush
add_executable(test_wave6_upf31_ret_inrush test_wave6_upf31_ret_inrush.cpp)
target_link_libraries(test_wave6_upf31_ret_inrush PRIVATE SystemC::lp)
sclp_compile_warnings(test_wave6_upf31_ret_inrush)

add_test(NAME wave6_corruption_control
    COMMAND test_wave6_upf31_ret_inrush --case corruption_control)
add_test(NAME wave6_retention_elements_and_brownout
    COMMAND test_wave6_upf31_ret_inrush --case retention_elements_and_brownout)
add_test(NAME wave6_staggered_inrush_sequencing
    COMMAND test_wave6_upf31_ret_inrush --case staggered_inrush_sequencing --lp-lint=error)
add_test(NAME wave6_inrush_static_lint
    COMMAND test_wave6_upf31_ret_inrush --case inrush_static_lint --lp-lint)

# 10. Wave 7: Explicit UVM-SystemC RAL Bridge (<sysc_lp/bridges/uvm.h>) & CRAVE PST Bridge (<sysc_lp/bridges/crave.h>)
set(_sclp_saved_prefix_path "${CMAKE_PREFIX_PATH}")
foreach(_hint IN ITEMS
    "$ENV{UVM_SYSTEMC_HOME}"
    "$ENV{CRAVE_HOME}"
    "$ENV{HOME}/.local/opt/accellera/uvm-systemc"
    "$ENV{HOME}/.local/opt/accellera/crave")
    if(_hint AND EXISTS "${_hint}")
        list(APPEND CMAKE_PREFIX_PATH "${_hint}")
    endif()
endforeach()

find_package(UVMSystemC QUIET)
find_package(crave QUIET)
set(CMAKE_PREFIX_PATH "${_sclp_saved_prefix_path}")

if((UVMSystemC_FOUND OR TARGET UVMSystemC::uvm-systemc) OR (crave_FOUND OR TARGET crave::crave))
    add_executable(test_wave7_uvm_crave_bridges test_wave7_uvm_crave_bridges.cpp)
    sclp_compile_warnings(test_wave7_uvm_crave_bridges)

    if(UVMSystemC_FOUND OR TARGET UVMSystemC::uvm-systemc)
        target_link_libraries(test_wave7_uvm_crave_bridges PRIVATE
            SystemCLP::uvm UVMSystemC::uvm-systemc)
        target_compile_definitions(test_wave7_uvm_crave_bridges PRIVATE SCLP_TEST_WITH_UVM)

        add_test(NAME wave7_uvm_ral_power_collapse
            COMMAND test_wave7_uvm_crave_bridges --case uvm_ral_power_collapse)
        add_test(NAME wave7_uvm_ral_retention_hazard
            COMMAND test_wave7_uvm_crave_bridges --case uvm_ral_retention_hazard)
    endif()

    if(crave_FOUND OR TARGET crave::crave)
        target_link_libraries(test_wave7_uvm_crave_bridges PRIVATE
            SystemCLP::crave crave::crave)
        target_compile_definitions(test_wave7_uvm_crave_bridges PRIVATE SCLP_TEST_WITH_CRAVE)

        add_test(NAME wave7_crave_pst_randomization
            COMMAND test_wave7_uvm_crave_bridges --case crave_pst_randomization)
        add_test(NAME wave7_crave_pst_sim_drive
            COMMAND test_wave7_uvm_crave_bridges --case crave_pst_sim_drive)
    endif()
endif()

# 11. Wave 8: Si2 CPF 2.0 Interoperability (Parse/Validate, Live Sim, CPF 2.0 vs UPF 3.1 Equivalence)
add_executable(test_wave8_cpf2_interop test_wave8_cpf2_interop.cpp)
target_link_libraries(test_wave8_cpf2_interop PRIVATE SystemC::lp)
sclp_compile_warnings(test_wave8_cpf2_interop)

add_test(NAME wave8_cpf2_parse_and_validation
    COMMAND test_wave8_cpf2_interop --case parse_and_validation --cpf-fixture "${CMAKE_CURRENT_SOURCE_DIR}/cpf_subsys.cpf")
add_test(NAME wave8_cpf2_live_sim
    COMMAND test_wave8_cpf2_interop --case live_sim)
add_test(NAME wave8_cpf2_upf31_equivalence
    COMMAND test_wave8_cpf2_interop --case cpf_vs_upf_equiv)

# 12. Wave 9: Targeted Kernel, Bridge Reset/Re-Elab, Hierarchical UPF & Verilator Bind Regressions
add_executable(test_wave9_bugfix_regressions test_wave9_bugfix_regressions.cpp)
target_link_libraries(test_wave9_bugfix_regressions PRIVATE SystemCLP::verilator)
sclp_compile_warnings(test_wave9_bugfix_regressions)

add_test(NAME wave9_multi_retention_strategy_isolation
    COMMAND test_wave9_bugfix_regressions --case multi_retention_strategy_isolation)
add_test(NAME wave9_corrupt_state_on_change_corruption_control
    COMMAND test_wave9_bugfix_regressions --case corrupt_state_on_change_corruption_control)
add_test(NAME wave9_cascaded_switch_ack_and_resolve_convergence
    COMMAND test_wave9_bugfix_regressions --case cascaded_switch_ack_and_resolve_convergence)
add_test(NAME wave9_hierarchical_set_scope_supply_ports_and_nets
    COMMAND test_wave9_bugfix_regressions --case hierarchical_set_scope_supply_ports_and_nets)
add_test(NAME wave9_external_var_isolation_clamp_modes
    COMMAND test_wave9_bugfix_regressions --case external_var_isolation_clamp_modes)

if((UVMSystemC_FOUND OR TARGET UVMSystemC::uvm-systemc) OR (FC4SC_FOUND OR TARGET FC4SC::fc4sc))
    add_executable(test_wave9_bridge_reset_safety test_wave9_bridge_reset_safety.cpp)
    sclp_compile_warnings(test_wave9_bridge_reset_safety)

    if(UVMSystemC_FOUND OR TARGET UVMSystemC::uvm-systemc)
        target_link_libraries(test_wave9_bridge_reset_safety PRIVATE
            SystemCLP::uvm UVMSystemC::uvm-systemc)
        target_compile_definitions(test_wave9_bridge_reset_safety PRIVATE SCLP_TEST_WITH_UVM)
        add_test(NAME wave9_uvm_ral_reelab_and_reset_persistence
            COMMAND test_wave9_bridge_reset_safety --case uvm_ral_reelab_and_reset_persistence)
    endif()

    if(FC4SC_FOUND OR TARGET FC4SC::fc4sc)
        target_link_libraries(test_wave9_bridge_reset_safety PRIVATE
            SystemCLP::fc4sc FC4SC::fc4sc)
        target_compile_definitions(test_wave9_bridge_reset_safety PRIVATE SCLP_TEST_WITH_FC4SC)
        add_test(NAME wave9_fc4sc_bridge_reset_persistence
            COMMAND test_wave9_bridge_reset_safety --case fc4sc_bridge_reset_persistence
                --ucis-out "${CMAKE_CURRENT_BINARY_DIR}/wave9_fc4sc_reset_ucis.xml")
    endif()
endif()

# 13. IEEE 1801-2018 PA-Sim Parity: Shutoff X-Corruption & PST / Supply-Set Runtime Checks
add_executable(test_upf_pasim_parity test_upf_pasim_parity.cpp)
target_link_libraries(test_upf_pasim_parity PRIVATE SystemC::lp)
sclp_compile_warnings(test_upf_pasim_parity)

add_test(NAME upf_pasim_shutoff_x_corruption_parity
    COMMAND test_upf_pasim_parity --case shutoff_x_corruption_parity)
add_test(NAME upf_pasim_pst_supply_set_runtime_tracking
    COMMAND test_upf_pasim_parity --case pst_supply_set_runtime_tracking)

# 14. Zero-Drift Documentation Synchronization Guard & Verilator Bind Generator Unit Test
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    if(SCLP_TEST_VERILATOR)
        add_test(NAME wave9_gen_verilator_bind_classification
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_gen_verilator_bind.py"
                --bind-hdr "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/test_verilator_sv_upf_vlt.dir/Vsv_subsys_dut_sclp_bind.h")
    else()
        add_test(NAME wave9_gen_verilator_bind_classification
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_gen_verilator_bind.py")
    endif()

    add_test(NAME doc_drift_check
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/check_docs.py")
endif()
