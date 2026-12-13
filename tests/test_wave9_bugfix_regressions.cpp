/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave9_bugfix_regressions.cpp -- Targeted regression suite for:
    1. Multi-retention-strategy isolation on a single power domain
    2. CORRUPT_STATE_ON_CHANGE honoring UPF 3.1 sim_corruption_control
    3. Cascaded power-switch -ack_port/-ack_delay and -resolve convergence
    4. Hierarchical set_scope add_port_state & connect_supply_net scoping
    5. External variable isolation clamp_fn / release_clamp_fn (ZERO/ONE/LATCH)

 *****************************************************************************/

#include <sysc_lp/bridges/verilator.h>
#include <systemc-lp>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

using namespace sc_core;

#define SCLP_CHECK(cond)                                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "     \
                      << #cond << std::endl;                                           \
            return 1;                                                                  \
        }                                                                              \
    } while (false)

namespace {

// ============================================================================
// Case 1: Multiple retention strategies on the same power domain
// ============================================================================

SC_MODULE(dual_ret_core) {
    sc_in<bool>      clk{"clk"};
    sc_in<bool>      we{"we"};
    sc_in<uint32_t>  din_a{"din_a"};
    sc_in<uint32_t>  din_b{"din_b"};
    sc_out<uint32_t> dout{"dout"};

    sc_signal<uint32_t> reg_a_q{"reg_a_q", 0u};
    sc_signal<uint32_t> reg_b_q{"reg_b_q", 0u};
    sc_signal<uint32_t> volatile_q{"volatile_q", 0u};

    SC_CTOR(dual_ret_core) {
        SC_METHOD(seq_p);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_p);
        sensitive << reg_a_q << reg_b_q;
    }

    void seq_p() {
        if (we.read()) {
            reg_a_q.write(din_a.read());
            reg_b_q.write(din_b.read());
            volatile_q.write(din_a.read() ^ din_b.read());
        }
    }

    void comb_p() {
        dout.write(reg_a_q.read() ^ reg_b_q.read());
    }
};

SC_MODULE(dual_ret_top) {
    sc_clock            clk{"clk", 10, SC_NS};
    sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_signal<bool>     iso_en{"iso_en", false};
    sc_signal<bool>     save_a{"save_a", false};
    sc_signal<bool>     rest_a{"rest_a", false};
    sc_signal<bool>     save_b{"save_b", false};
    sc_signal<bool>     rest_b{"rest_b", false};
    sc_signal<bool>     we{"we", false};
    sc_signal<uint32_t> din_a{"din_a", 0u};
    sc_signal<uint32_t> din_b{"din_b", 0u};
    sc_signal<uint32_t> dout{"dout"};

    dual_ret_core u_core{"u_core"};

    SC_CTOR(dual_ret_top) {
        u_core.clk(clk);
        u_core.we(we);
        u_core.din_a(din_a);
        u_core.din_b(din_b);
        u_core.dout(dout);
    }
};

int run_case_multi_retention_strategy_isolation() {
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_LOG | SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_LOG | SC_DISPLAY);

    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON   -direction in
        create_supply_port VDD_RET_A -direction in
        create_supply_port VDD_RET_B -direction in
        create_supply_port VSS       -direction in

        add_port_state VDD_AON   -state {ON_0V9 0.90}
        add_port_state VDD_RET_A -state {ON_0V9 0.85 0.90 0.95} -state {RET_0V7 partial 0.65 0.70 0.75} -state {OFF off}
        add_port_state VDD_RET_B -state {ON_0V9 0.85 0.90 0.95} -state {RET_0V7 partial 0.65 0.70 0.75} -state {OFF off}
        add_port_state VSS       -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE
        create_supply_net VDD_RET_A
        create_supply_net VDD_RET_B
        create_supply_net VSS

        connect_supply_net VDD_AON   -ports {VDD_AON}
        connect_supply_net VDD_RET_A -ports {VDD_RET_A}
        connect_supply_net VDD_RET_B -ports {VDD_RET_B}
        connect_supply_net VSS       -ports {VSS}

        create_supply_set SS_AON   -function {power VDD_AON}   -function {ground VSS}
        create_supply_set SS_CORE  -function {power VDD_CORE}  -function {ground VSS}
        create_supply_set SS_RET_A -function {power VDD_RET_A} -function {ground VSS}
        create_supply_set SS_RET_B -function {power VDD_RET_B} -function {ground VSS}

        create_power_domain PD_AON  -include_scope     -supply {primary SS_AON}
        create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}

        create_power_switch SW_CORE -domain PD_CORE \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_CORE} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        set_isolation ISO_CORE -domain PD_CORE \
            -isolation_supply_set SS_AON -clamp_value 0 \
            -applies_to outputs \
            -isolation_signal iso_en -isolation_sense high

        set_retention RET_A -domain PD_CORE \
            -retention_supply_set SS_RET_A \
            -elements {u_core/reg_a_q}
        set_retention_control RET_A -domain PD_CORE \
            -save_signal    {save_a posedge} \
            -restore_signal {rest_a posedge}

        set_retention RET_B -domain PD_CORE \
            -retention_supply_set SS_RET_B \
            -elements {u_core/reg_b_q}
        set_retention_control RET_B -domain PD_CORE \
            -save_signal    {save_b posedge} \
            -restore_signal {rest_b posedge}
    )UPF";

    dual_ret_top top{"top"};
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_RET_A", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_RET_B", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    sc_start(5, SC_NS);

    // Program distinct values into reg_a_q and reg_b_q
    top.din_a.write(0x11112222u);
    top.din_b.write(0x33334444u);
    top.we.write(true);
    sc_start(10, SC_NS);
    top.we.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(top.u_core.reg_a_q.read() == 0x11112222u);
    SCLP_CHECK(top.u_core.reg_b_q.read() == 0x33334444u);

    // Part A: Save ONLY RET_A (do NOT save RET_B), collapse PD_CORE, wake up.
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.save_a.write(true);
    sc_start(2, SC_NS);
    top.save_a.write(false);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(top.u_core.reg_a_q.read() == 0xFFFFFFFFu);
    SCLP_CHECK(top.u_core.reg_b_q.read() == 0xFFFFFFFFu);

    top.pwr_en.write(true);
    sc_start(5, SC_NS);

    // Restore RET_A: must restore ONLY reg_a_q, leaving reg_b_q corrupted, with 0 hazards!
    top.rest_a.write(true);
    sc_start(2, SC_NS);
    top.rest_a.write(false);
    top.iso_en.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) == 0);
    SCLP_CHECK(top.u_core.reg_a_q.read() == 0x11112222u);
    SCLP_CHECK(top.u_core.reg_b_q.read() == 0xFFFFFFFFu);

    // Attempting to restore RET_B without saving RET_B MUST trigger RET_HAZARD and NOT touch reg_a_q!
    top.rest_b.write(true);
    sc_start(2, SC_NS);
    top.rest_b.write(false);
    sc_start(3, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 1);
    SCLP_CHECK(top.u_core.reg_a_q.read() == 0x11112222u);

    // Part B: Save BOTH RET_A and RET_B, brownout ONLY VDD_RET_A during sleep.
    //         RET_B must remain valid and restore cleanly while RET_A fails restore.
    top.din_a.write(0xAAAA1111u);
    top.din_b.write(0xBBBB2222u);
    top.we.write(true);
    sc_start(10, SC_NS);
    top.we.write(false);
    sc_start(2, SC_NS);

    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.save_a.write(true);
    top.save_b.write(true);
    sc_start(2, SC_NS);
    top.save_a.write(false);
    top.save_b.write(false);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(5, SC_NS);

    // Brownout VDD_RET_A below 0.65V floor while VDD_RET_B stays at 0.70V partial retention
    SCLP_CHECK(sc_lp::upf::supply_partial_on("VDD_RET_B", 0.70));
    SCLP_CHECK(sc_lp::upf::supply_partial_on("VDD_RET_A", 0.50));
    sc_start(5, SC_NS);

    // Exactly 1 new RET_HAZARD from VDD_RET_A brownout
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 2);

    // Recover VDD_RET_A and wake up PD_CORE
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_RET_A", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_RET_B", 0.90));
    top.pwr_en.write(true);
    sc_start(5, SC_NS);

    // Restore RET_B first -> must succeed cleanly with NO new hazard!
    top.rest_b.write(true);
    sc_start(2, SC_NS);
    top.rest_b.write(false);
    sc_start(3, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 2);
    SCLP_CHECK(top.u_core.reg_b_q.read() == 0xBBBB2222u);

    // Restore RET_A -> must fire RET_HAZARD (brownout invalidated RET_A) and leave reg_b_q intact!
    top.rest_a.write(true);
    sc_start(2, SC_NS);
    top.rest_a.write(false);
    top.iso_en.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 3);
    SCLP_CHECK(top.u_core.reg_b_q.read() == 0xBBBB2222u);
    SCLP_CHECK(top.u_core.reg_a_q.read() != 0xAAAA1111u);

    sc_stop();
    std::cout << "run_case_multi_retention_strategy_isolation: PASS" << std::endl;
    return 0;
}

// ============================================================================
// Case 2: CORRUPT_STATE_ON_CHANGE honoring UPF 3.1 sim_corruption_control
// ============================================================================

SC_MODULE(csoc_tile) {
    sc_in<bool>      clk{"clk"};
    sc_in<bool>      reg_we{"reg_we"};
    sc_in<uint32_t>  reg_din{"reg_din"};
    sc_in<uint32_t>  comb_din{"comb_din"};
    sc_out<uint32_t> dout{"dout"};

    sc_signal<uint32_t> reg_q{"reg_q", 0x10101010u};
    sc_signal<uint32_t> comb_w{"comb_w", 0x20202020u};

    SC_CTOR(csoc_tile) {
        SC_METHOD(seq_p);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_p);
        sensitive << comb_din;
    }

    void seq_p() {
        if (reg_we.read()) {
            reg_q.write(reg_din.read());
        }
    }

    void comb_p() {
        const uint32_t v = comb_din.read() ^ 0x00FF00FFu;
        comb_w.write(v);
        dout.write(v);
    }
};

SC_MODULE(csoc_top) {
    sc_clock            clk{"clk", 10, SC_NS};
    sc_signal<bool>     iso_en{"iso_en", false};
    sc_signal<bool>     reg_we_none{"reg_we_none", false};
    sc_signal<bool>     reg_we_reg{"reg_we_reg", false};
    sc_signal<bool>     reg_we_comb{"reg_we_comb", false};
    sc_signal<uint32_t> reg_din{"reg_din", 0x12340000u};
    sc_signal<uint32_t> comb_din_none{"comb_din_none", 0x00000001u};
    sc_signal<uint32_t> comb_din_reg{"comb_din_reg", 0x00000001u};
    sc_signal<uint32_t> comb_din_comb{"comb_din_comb", 0x00000001u};
    sc_signal<uint32_t> out_none{"out_none"};
    sc_signal<uint32_t> out_reg{"out_reg"};
    sc_signal<uint32_t> out_comb{"out_comb"};

    csoc_tile u_none{"u_none"};
    csoc_tile u_reg{"u_reg"};
    csoc_tile u_comb{"u_comb"};

    SC_CTOR(csoc_top) {
        u_none.clk(clk); u_none.reg_we(reg_we_none); u_none.reg_din(reg_din); u_none.comb_din(comb_din_none); u_none.dout(out_none);
        u_reg.clk(clk);  u_reg.reg_we(reg_we_reg);   u_reg.reg_din(reg_din);  u_reg.comb_din(comb_din_reg);   u_reg.dout(out_reg);
        u_comb.clk(clk); u_comb.reg_we(reg_we_comb); u_comb.reg_din(reg_din); u_comb.comb_din(comb_din_comb); u_comb.dout(out_comb);
    }
};

int run_case_corrupt_state_on_change_corruption_control() {
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_LOG | SC_DISPLAY);

    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VDD_SUB -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VDD_SUB -state {ON_0V9 0.90} -state {RET_0V6 partial 0.60}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_SUB
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VDD_SUB -ports {VDD_SUB}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_SUB -function {power VDD_SUB} -function {ground VSS}

        add_power_state SS_SUB -supply \
            -state {RUN -supply_expr {power == FULL_ON} -simstate NORMAL} \
            -state {CSOC -supply_expr {power == PARTIAL_ON} -simstate CORRUPT_STATE_ON_CHANGE}

        create_power_domain PD_AON  -include_scope     -supply {primary SS_AON}
        create_power_domain PD_NONE -elements {u_none} -supply {primary SS_SUB}
        create_power_domain PD_REG  -elements {u_reg}  -supply {primary SS_SUB}
        create_power_domain PD_COMB -elements {u_comb} -supply {primary SS_SUB}

        foreach dom {PD_NONE PD_REG PD_COMB} {
            set_isolation ISO_${dom} -domain $dom \
                -isolation_supply_set SS_AON -clamp_value 0 \
                -applies_to outputs \
                -isolation_signal iso_en -isolation_sense high
        }

        sim_corruption_control NONE               -domain PD_NONE
        sim_corruption_control REGISTER_ONLY      -domain PD_REG
        sim_corruption_control COMBINATIONAL_ONLY -domain PD_COMB
    )UPF";

    csoc_top top{"top"};
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    // Perform an initial write in NORMAL so power_last_writer() is established for both seq & comb channels
    top.reg_we_none.write(true);
    top.reg_we_reg.write(true);
    top.reg_we_comb.write(true);
    sc_start(10, SC_NS);
    top.reg_we_none.write(false);
    top.reg_we_reg.write(false);
    top.reg_we_comb.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(top.u_none.reg_q.read() == 0x12340000u);
    SCLP_CHECK(top.u_reg.reg_q.read() == 0x12340000u);
    SCLP_CHECK(top.u_comb.reg_q.read() == 0x12340000u);

    // Enter CORRUPT_STATE_ON_CHANGE on all three sub-domains
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_lp::upf::supply_partial_on("VDD_SUB", 0.60));
    sc_start(3, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_NONE") == sc_lp::simstate_e::CORRUPT_STATE_ON_CHANGE);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_REG") == sc_lp::simstate_e::CORRUPT_STATE_ON_CHANGE);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_COMB") == sc_lp::simstate_e::CORRUPT_STATE_ON_CHANGE);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);

    // 1. PD_NONE (sim_corruption_control NONE): toggle BOTH reg_q and comb_w -> NO hazard, NO corruption!
    top.reg_din.write(0x55550001u);
    top.reg_we_none.write(true);
    top.comb_din_none.write(0x00000002u);
    sc_start(10, SC_NS);
    top.reg_we_none.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);
    SCLP_CHECK(top.u_none.reg_q.read() == 0x55550001u);
    SCLP_CHECK(top.u_none.comb_w.read() == (0x00000002u ^ 0x00FF00FFu));

    // 2. PD_REG (REGISTER_ONLY): toggle comb_w -> NO hazard, NO corruption!
    top.comb_din_reg.write(0x00000003u);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);
    SCLP_CHECK(top.u_reg.comb_w.read() == (0x00000003u ^ 0x00FF00FFu));

    //    Now toggle reg_q in PD_REG -> MUST trigger hazard & corrupt reg_q to ALL_ONES!
    top.reg_din.write(0x66660002u);
    top.reg_we_reg.write(true);
    sc_start(10, SC_NS);
    top.reg_we_reg.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 1);
    SCLP_CHECK(top.u_reg.reg_q.read() == 0xFFFFFFFFu);

    // 3. PD_COMB (COMBINATIONAL_ONLY): toggle reg_q -> NO hazard, NO corruption!
    top.reg_din.write(0x77770003u);
    top.reg_we_comb.write(true);
    sc_start(10, SC_NS);
    top.reg_we_comb.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 1);
    SCLP_CHECK(top.u_comb.reg_q.read() == 0x77770003u);

    //    Now toggle comb_w in PD_COMB -> MUST trigger hazard & corrupt comb_w to ALL_ONES!
    top.comb_din_comb.write(0x00000004u);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 2);
    SCLP_CHECK(top.u_comb.comb_w.read() == 0xFFFFFFFFu);

    sc_stop();
    std::cout << "run_case_corrupt_state_on_change_corruption_control: PASS" << std::endl;
    return 0;
}

// ============================================================================
// Case 3: Cascaded switch -ack_port/-ack_delay and -resolve convergence
// ============================================================================

SC_MODULE(cascade_ack_top) {
    sc_signal<bool> parent_en{"parent_en", true};
    sc_signal<bool> child_en{"child_en", true};
    sc_signal<bool> child_ack{"child_ack", false};
    sc_signal<bool> aux_en{"aux_en", false};

    sc_signal<bool> up_a_en{"up_a_en", true};
    sc_signal<bool> up_b_en{"up_b_en", false};
    sc_signal<bool> drv_a_en{"drv_a_en", true};
    sc_signal<bool> drv_b_en{"drv_b_en", true};

    SC_CTOR(cascade_ack_top) {}
};

int run_case_cascaded_switch_ack_and_resolve_convergence() {
    sc_report_handler::set_actions(sc_lp::SCLP_ID_SUPPLY_, SC_LOG | SC_DISPLAY);

    // Note alphabetical ordering:
    //   SW_0_CHILD appears BEFORE SW_1_PARENT in std::map<string, upf_power_switch_def>,
    //   and SW_A_DRV / SW_B_DRV appear BEFORE SW_Z_UP_A / SW_Z_UP_B!
    //   This guarantees multi-iteration fixed-point convergence is exercised.
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_MID
        create_supply_net VDD_LEAF
        create_supply_net VDD_AUX
        create_supply_net VDD_MID_A
        create_supply_net VDD_MID_B
        create_supply_net VDD_SHARED -resolve one_hot
        create_supply_net VSS

        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON    -function {power VDD_AON}    -function {ground VSS}
        create_supply_set SS_LEAF   -function {power VDD_LEAF}   -function {ground VSS}
        create_supply_set SS_SHARED -function {power VDD_SHARED} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}

        create_power_switch SW_0_CHILD -domain PD_AON \
            -input_supply_port  {vin  VDD_MID} \
            -output_supply_port {vout VDD_LEAF} \
            -control_port       {en   child_en} \
            -ack_port           {ack  child_ack} \
            -ack_delay          {ack  20ns} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_1_PARENT -domain PD_AON \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_MID} \
            -control_port       {en   parent_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_2_AUX -domain PD_AON \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_AUX} \
            -control_port       {en   aux_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_A_DRV -domain PD_AON \
            -input_supply_port  {vin  VDD_MID_A} \
            -output_supply_port {vout VDD_SHARED} \
            -control_port       {en   drv_a_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_B_DRV -domain PD_AON \
            -input_supply_port  {vin  VDD_MID_B} \
            -output_supply_port {vout VDD_SHARED} \
            -control_port       {en   drv_b_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_Z_UP_A -domain PD_AON \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_MID_A} \
            -control_port       {en   up_a_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_Z_UP_B -domain PD_AON \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_MID_B} \
            -control_port       {en   up_b_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}
    )UPF";

    cascade_ack_top top{"top"};
    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    // At time 0 + 1ns: both SW_1_PARENT and SW_0_CHILD are enabled -> child_ack MUST initialize high!
    sc_start(1, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_LEAF").state == sc_lp::supply_state_e::FULL_ON);
    SCLP_CHECK(top.child_ack.read() == true);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // Cut parent switch -> child_ack drops immediately
    top.parent_en.write(false);
    sc_start(9, SC_NS); // t = 10ns
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_LEAF").state == sc_lp::supply_state_e::OFF);
    SCLP_CHECK(top.child_ack.read() == false);

    // Re-enable parent switch at t = 10ns -> SW_0_CHILD starts 20ns ramp (ready at t = 30ns)
    top.parent_en.write(true);
    sc_start(10, SC_NS); // t = 20ns
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_LEAF").state == sc_lp::supply_state_e::FULL_ON);
    SCLP_CHECK(top.child_ack.read() == false);

    // Toggle an unrelated switch at t = 20ns (re-runs solve_supply_switches mid-ramp):
    // must NOT cancel or restart SW_0_CHILD's 20ns delay timer!
    top.aux_en.write(true);
    sc_start(9, SC_NS); // t = 29ns
    SCLP_CHECK(top.child_ack.read() == false);
    sc_start(2, SC_NS); // t = 31ns (past original t = 30ns deadline!)
    SCLP_CHECK(top.child_ack.read() == true);

    // Atomic handoff across cascaded one_hot drivers (up_a_en: 1->0, up_b_en: 0->1):
    // must converge cleanly with ZERO spurious SCLP_ID_SUPPLY_ resolution faults!
    top.up_a_en.write(false);
    top.up_b_en.write(true);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_SHARED").state == sc_lp::supply_state_e::FULL_ON);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // Reverse atomic handoff (up_b_en: 1->0, up_a_en: 0->1): also zero spurious faults
    top.up_b_en.write(false);
    top.up_a_en.write(true);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_SHARED").state == sc_lp::supply_state_e::FULL_ON);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // Genuine one_hot conflict (both upstream switches ON): MUST fire SCLP_ID_SUPPLY_ once!
    top.up_b_en.write(true);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_SHARED").state == sc_lp::supply_state_e::UNDETERMINED);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 1);

    sc_stop();
    std::cout << "run_case_cascaded_switch_ack_and_resolve_convergence: PASS" << std::endl;
    return 0;
}

// ============================================================================
// Case 4: Hierarchical set_scope add_port_state & connect_supply_net
// ============================================================================

SC_MODULE(hier_scope_leaf) {
    sc_signal<uint32_t> data_q{"data_q", 0x1234u};
    SC_CTOR(hier_scope_leaf) {}
};

SC_MODULE(hier_scope_top) {
    sc_signal<bool> sw0_en{"sw0_en", true};
    hier_scope_leaf u_sub0{"u_sub0"};
    hier_scope_leaf u_sub1{"u_sub1"};
    SC_CTOR(hier_scope_top) {}
};

int run_case_hierarchical_set_scope_supply_ports_and_nets() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_power_domain PD_AON -include_scope -supply {primary SS_AON}

        # Scope u_sub0: local VDD_LOC at 0.90V + switch pin SW_SUB0/vout
        set_scope u_sub0
        create_supply_port VDD_LOC -direction in
        add_port_state VDD_LOC -state {ON_0V9 0.90} -state {OFF off}
        create_supply_net VDD_LOC
        create_supply_net VDD_SW
        connect_supply_net VDD_LOC -ports {VDD_LOC}
        create_supply_set SS_SUB0 -function {power VDD_SW} -function {ground VSS}
        create_power_domain PD_SUB0 -include_scope -supply {primary SS_SUB0}
        create_power_switch SW_SUB0 -domain PD_SUB0 \
            -input_supply_port  {vin  VDD_LOC} \
            -output_supply_port {vout VDD_SW} \
            -control_port       {en   /top/sw0_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}
        add_port_state SW_SUB0/vout -state {ON_0V9 0.90} -state {OFF off}

        # Scope u_sub1: identically named local VDD_LOC at 0.75V (must not collide with u_sub0!)
        set_scope /
        set_scope u_sub1
        create_supply_port VDD_LOC -direction in
        add_port_state VDD_LOC -state {ON_0V75 0.75} -state {OFF off}
        create_supply_net VDD_LOC
        connect_supply_net VDD_LOC -ports {VDD_LOC}
        create_supply_set SS_SUB1 -function {power VDD_LOC} -function {ground VSS}
        create_power_domain PD_SUB1 -include_scope -supply {primary SS_SUB1}
        set_scope /
    )UPF";

    hier_scope_top top{"top"};
    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));

    const auto& ir = sc_lp::sclp_simcontext::instance().intent();
    SCLP_CHECK(ir.supply_ports.count("top.u_sub0.VDD_LOC") == 1u);
    SCLP_CHECK(ir.supply_ports.count("top.u_sub1.VDD_LOC") == 1u);
    SCLP_CHECK(ir.supply_ports.count("SW_SUB0/vout") == 1u);
    SCLP_CHECK(ir.supply_ports.at("top.u_sub0.VDD_LOC").states.count("ON_0V9") == 1u);
    SCLP_CHECK(ir.supply_ports.at("top.u_sub0.VDD_LOC").states.at("ON_0V9").nom_voltage_uv == 900'000);
    SCLP_CHECK(ir.supply_ports.at("top.u_sub1.VDD_LOC").states.count("ON_0V75") == 1u);
    SCLP_CHECK(ir.supply_ports.at("top.u_sub1.VDD_LOC").states.at("ON_0V75").nom_voltage_uv == 750'000);
    SCLP_CHECK(ir.supply_ports.at("SW_SUB0/vout").states.count("ON_0V9") == 1u);

    sc_start(5, SC_NS);

    // Scoped port states must seed each sub-scope independently
    const auto s0 = sc_lp::upf::get_supply_value("top.u_sub0.VDD_LOC");
    const auto s1 = sc_lp::upf::get_supply_value("top.u_sub1.VDD_LOC");
    SCLP_CHECK(s0.state == sc_lp::supply_state_e::FULL_ON && s0.voltage_uv == 900'000);
    SCLP_CHECK(s1.state == sc_lp::supply_state_e::FULL_ON && s1.voltage_uv == 750'000);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB0") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB1") == sc_lp::simstate_e::NORMAL);

    // Shutting off top.u_sub0.VDD_LOC collapses ONLY PD_SUB0; PD_SUB1 stays NORMAL at 0.75V!
    SCLP_CHECK(sc_lp::upf::supply_off("top.u_sub0.VDD_LOC"));
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB0") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB1") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_lp::upf::get_supply_value("top.u_sub1.VDD_LOC").voltage_uv == 750'000);

    sc_stop();
    std::cout << "run_case_hierarchical_set_scope_supply_ports_and_nets: PASS" << std::endl;
    return 0;
}

// ============================================================================
// Case 5: External variable isolation clamp_fn / release_clamp_fn
// ============================================================================

SC_MODULE(ext_clamp_top) {
    sc_signal<bool> pwr_en{"pwr_en", true};
    sc_signal<bool> iso_en{"iso_en", false};
    SC_CTOR(ext_clamp_top) {}
};

int run_case_external_var_isolation_clamp_modes() {
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_LOG | SC_DISPLAY);

    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_EXT
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_EXT -function {power VDD_EXT} -function {ground VSS}

        create_power_domain PD_AON -include_scope    -supply {primary SS_AON}
        create_power_domain PD_EXT -elements {u_ext} -supply {primary SS_EXT}

        create_power_switch SW_EXT -domain PD_EXT \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_EXT} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        set_isolation ISO_ZERO -domain PD_EXT \
            -isolation_supply_set SS_AON -clamp_value 0 \
            -elements {u_ext/sig_zero} \
            -isolation_signal iso_en -isolation_sense high

        set_isolation ISO_ONE -domain PD_EXT \
            -isolation_supply_set SS_AON -clamp_value 1 \
            -elements {u_ext/sig_one} \
            -isolation_signal iso_en -isolation_sense high

        set_isolation ISO_LATCH -domain PD_EXT \
            -isolation_supply_set SS_AON -clamp_value latch \
            -elements {u_ext/sig_latch} \
            -isolation_signal iso_en -isolation_sense high
    )UPF";

    ext_clamp_top top{"top"};

    uint16_t ext_zero  = 0x05A5u;
    uint16_t ext_one   = 0x03C3u;
    uint16_t ext_latch = 0x0A5Au;

    sc_lp::sclp_register_verilator_var("top.u_ext.sig_zero",  ext_zero,  12u, false, "PD_AON");
    sc_lp::sclp_register_verilator_var("top.u_ext.sig_one",   ext_one,   12u, false, "PD_AON");
    sc_lp::sclp_register_verilator_var("top.u_ext.sig_latch", ext_latch, 12u, true,  "PD_AON");

    // Verify clamp_fn and release_clamp_fn are populated (non-null)
    const auto& evs = sc_lp::sclp_simcontext::instance().external_vars();
    SCLP_CHECK(evs.size() == 3u);
    for (const auto& ev : evs) {
        SCLP_CHECK(static_cast<bool>(ev.clamp_fn));
        SCLP_CHECK(static_cast<bool>(ev.release_clamp_fn));
    }

    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    sc_start(5, SC_NS);
    SCLP_CHECK(ext_zero == 0x05A5u);
    SCLP_CHECK(ext_one == 0x03C3u);
    SCLP_CHECK(ext_latch == 0x0A5Au);

    // Assert isolation -> ZERO clamps to 0, ONE clamps to 12-bit mask 0x0FFF, LATCH holds 0x0A5A
    top.iso_en.write(true);
    sc_start(5, SC_NS);
    SCLP_CHECK(ext_zero == 0x0000u);
    SCLP_CHECK(ext_one == 0x0FFFu);
    SCLP_CHECK(ext_latch == 0x0A5Au);

    // Power down PD_EXT while isolated -> clamped vars stay clamped (not corrupted!)
    top.pwr_en.write(false);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_EXT") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(ext_zero == 0x0000u);
    SCLP_CHECK(ext_one == 0x0FFFu);
    SCLP_CHECK(ext_latch == 0x0A5Au);

    // Wake up PD_EXT and release isolation -> pre-clamp values restored cleanly
    top.pwr_en.write(true);
    sc_start(5, SC_NS);
    top.iso_en.write(false);
    sc_start(5, SC_NS);
    SCLP_CHECK(ext_zero == 0x05A5u);
    SCLP_CHECK(ext_one == 0x03C3u);
    SCLP_CHECK(ext_latch == 0x0A5Au);

    // Release isolation while domain is OFF -> releases clamp and corrupts ext_zero / ext_latch to 0x0FFF
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(ext_zero == 0x0000u);
    top.iso_en.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(ext_zero == 0x0FFFu);
    SCLP_CHECK(ext_latch == 0x0FFFu);

    sc_stop();
    std::cout << "run_case_external_var_isolation_clamp_modes: PASS" << std::endl;
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string test_case;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            test_case = argv[++i];
        }
    }

    if (test_case == "multi_retention_strategy_isolation") {
        return run_case_multi_retention_strategy_isolation();
    }
    if (test_case == "corrupt_state_on_change_corruption_control") {
        return run_case_corrupt_state_on_change_corruption_control();
    }
    if (test_case == "cascaded_switch_ack_and_resolve_convergence") {
        return run_case_cascaded_switch_ack_and_resolve_convergence();
    }
    if (test_case == "hierarchical_set_scope_supply_ports_and_nets") {
        return run_case_hierarchical_set_scope_supply_ports_and_nets();
    }
    if (test_case == "external_var_isolation_clamp_modes") {
        return run_case_external_var_isolation_clamp_modes();
    }

    std::cerr << "Unknown or missing --case: '" << test_case << "'" << std::endl;
    return 2;
}
