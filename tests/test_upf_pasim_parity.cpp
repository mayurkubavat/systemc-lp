/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_upf_pasim_parity.cpp -- IEEE 1801-2018 (UPF 3.1) PA-Sim parity suite:
    1. Dynamic shutoff X-corruption parity across registers, level-sensitive
       latches, 4-state memories (single-rail and dual-rail), and combinational
       outputs across FULL_ON -> OFF, OFF -> FULL_ON, PARTIAL_ON, UNDETERMINED,
       and independent multi-domain power transitions.
    2. Runtime supply_set state transition tracking and Power State Table (PST)
       + power_state_group illegal-state combination violation reporting.

 *****************************************************************************/

#include <systemc-lp>

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <string>

#define SCLP_CHECK(cond)                                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__             \
                      << ": " #cond << std::endl;                                      \
            return 1;                                                                  \
        }                                                                              \
    } while (false)

using namespace sc_core;
using namespace sc_dt;

namespace {

bool is_all_x(const sc_lv<16>& v) {
    for (int i = 0; i < 16; ++i) {
        if (v.get_bit(i) != Log_X) return false;
    }
    return true;
}

bool is_known_equal(const sc_lv<16>& v, uint16_t expected) {
    if (!v.is_01()) return false;
    return static_cast<uint16_t>(v.to_uint()) == expected;
}

// Switchable block containing a clocked register, level-sensitive latch,
// combinational datapath, and 4-state SRAM arrays (single-rail + dual-rail).
SC_MODULE(pasim_domain_block) {
    sc_in<bool>       clk{"clk"};
    sc_in<bool>       rst_n{"rst_n"};
    sc_in<bool>       clk_en{"clk_en"};
    sc_in<bool>       latch_en{"latch_en"};
    sc_in<sc_lv<16>>  din{"din"};
    sc_out<sc_lv<16>> reg_out{"reg_out"};
    sc_out<sc_lv<16>> latch_out{"latch_out"};
    sc_out<sc_lv<16>> comb_out{"comb_out"};

    sc_signal<sc_lv<16>> reg_q{"reg_q"};
    sc_signal<sc_lv<16>> latch_q{"latch_q"};

    std::array<sc_lv<16>, 16> mem_single_rail{};
    std::array<sc_lv<16>, 16> mem_dual_rail{};

    SC_CTOR(pasim_domain_block) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(latch_proc);
        sensitive << latch_en << din;

        SC_METHOD(comb_proc);
        sensitive << din << reg_q << latch_q;
    }

    void seq_proc() {
        if (!rst_n.read()) {
            reg_q.write(sc_lv<16>(0u));
        } else if (clk_en.read()) {
            reg_q.write(din.read());
        }
    }

    void latch_proc() {
        if (latch_en.read()) {
            latch_q.write(din.read());
        }
    }

    void comb_proc() {
        reg_out.write(reg_q.read());
        latch_out.write(latch_q.read());
        const sc_lv<16> d = din.read();
        if (d.is_01()) {
            comb_out.write(sc_lv<16>(static_cast<uint16_t>(d.to_uint() ^ 0x0F0Fu)));
        } else {
            comb_out.write(sc_lv<16>(SC_LOGIC_X));
        }
    }
};

SC_MODULE(pasim_multi_domain_top) {
    sc_in<bool>           clk{"clk"};
    sc_signal<bool>       rst_n{"rst_n", true};
    sc_signal<bool>       core_clk_en{"core_clk_en", true};
    sc_signal<bool>       core_latch_en{"core_latch_en", true};
    sc_signal<bool>       aux_clk_en{"aux_clk_en", true};
    sc_signal<bool>       aux_latch_en{"aux_latch_en", true};
    sc_signal<sc_lv<16>>  core_din{"core_din", sc_lv<16>(0xA55Au)};
    sc_signal<sc_lv<16>>  aux_din{"aux_din", sc_lv<16>(0x3C3Cu)};

    sc_signal<sc_lv<16>>  core_reg_o{"core_reg_o"};
    sc_signal<sc_lv<16>>  core_latch_o{"core_latch_o"};
    sc_signal<sc_lv<16>>  core_comb_o{"core_comb_o"};
    sc_signal<sc_lv<16>>  aux_reg_o{"aux_reg_o"};
    sc_signal<sc_lv<16>>  aux_latch_o{"aux_latch_o"};
    sc_signal<sc_lv<16>>  aux_comb_o{"aux_comb_o"};

    pasim_domain_block u_core{"u_core"};
    pasim_domain_block u_aux{"u_aux"};

    SC_CTOR(pasim_multi_domain_top) {
        u_core.clk(clk);
        u_core.rst_n(rst_n);
        u_core.clk_en(core_clk_en);
        u_core.latch_en(core_latch_en);
        u_core.din(core_din);
        u_core.reg_out(core_reg_o);
        u_core.latch_out(core_latch_o);
        u_core.comb_out(core_comb_o);

        u_aux.clk(clk);
        u_aux.rst_n(rst_n);
        u_aux.clk_en(aux_clk_en);
        u_aux.latch_en(aux_latch_en);
        u_aux.din(aux_din);
        u_aux.reg_out(aux_reg_o);
        u_aux.latch_out(aux_latch_o);
        u_aux.comb_out(aux_comb_o);
    }
};

int run_shutoff_x_corruption_parity() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_CORE -direction in
        create_supply_port VDDM_RET -direction in
        create_supply_port VDD_AUX  -direction in
        create_supply_port VSS      -direction in

        add_port_state VDD_AON  -state {ON 0.90}
        add_port_state VDD_CORE -state {ON 0.90} -state {RET partial 0.60} -state {OFF off}
        add_port_state VDDM_RET -state {ON 0.90} -state {OFF off}
        add_port_state VDD_AUX  -state {ON 0.90} -state {OFF off}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE
        create_supply_net VDDM_RET
        create_supply_net VDD_AUX
        create_supply_net VSS

        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_CORE -ports {VDD_CORE}
        connect_supply_net VDDM_RET -ports {VDDM_RET}
        connect_supply_net VDD_AUX  -ports {VDD_AUX}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_CORE -function {power VDD_CORE} -function {ground VSS}
        create_supply_set SS_AUX  -function {power VDD_AUX}  -function {ground VSS}

        create_power_domain PD_AON  -include_scope   -supply {primary SS_AON}
        create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}
        create_power_domain PD_AUX  -elements {u_aux}  -supply {primary SS_AUX}

        add_power_state SS_CORE \
            -state {ON  -supply_expr {power == {FULL_ON 0.90}}    -simstate NORMAL} \
            -state {RET -supply_expr {power == {PARTIAL_ON 0.60}} -simstate CORRUPT_STATE_ON_CHANGE} \
            -state {OFF -supply_expr {power == {OFF}}             -simstate CORRUPT}

        add_power_state SS_AUX \
            -state {ON  -supply_expr {power == {FULL_ON 0.90}} -simstate NORMAL} \
            -state {OFF -supply_expr {power == {OFF}}          -simstate CORRUPT}

        set_isolation WAIVE_CORE -domain PD_CORE -no_isolation -applies_to outputs
        set_isolation WAIVE_AUX  -domain PD_AUX  -no_isolation -applies_to outputs
    )UPF";

    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_LOG);

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_X, 0x12345678ULL);

    sc_clock clk("clk", 10, SC_NS);
    pasim_multi_domain_top top("top");
    top.clk(clk);

    // Register both single-rail (collapses with VDD_CORE) and dual-rail (backed by VDDM_RET) 4-state memories.
    sc_lp::sclp_register_sram_array("top.u_core.mem_single_rail", top.u_core.mem_single_rail, "PD_CORE", "VDD_CORE");
    sc_lp::sclp_register_sram_array("top.u_core.mem_dual_rail", top.u_core.mem_dual_rail, "PD_CORE", "VDDM_RET");

    for (std::size_t i = 0; i < 16; ++i) {
        top.u_core.mem_single_rail[i] = sc_lv<16>(static_cast<uint16_t>(0x1100u + i));
        top.u_core.mem_dual_rail[i]   = sc_lv<16>(static_cast<uint16_t>(0x2200u + i));
    }

    // 1. Baseline FULL_ON: registers, latches, combinational outputs, and memories are clean.
    sc_start(25, SC_NS);
    top.core_latch_en.write(false); // close latch holding 0xA55A
    top.core_din.write(sc_lv<16>(0x1234u));
    sc_start(10, SC_NS); // clock captures 0x1234 into reg_q, latch holds 0xA55A

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_AUX") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0x1234u));
    SCLP_CHECK(is_known_equal(top.u_core.latch_q.read(), 0xA55Au));
    SCLP_CHECK(is_known_equal(top.core_comb_o.read(), 0x1234u ^ 0x0F0Fu));
    SCLP_CHECK(is_known_equal(top.u_core.mem_single_rail[3], 0x1103u));
    SCLP_CHECK(is_known_equal(top.u_core.mem_dual_rail[3], 0x2203u));
    SCLP_CHECK(is_known_equal(top.u_aux.reg_q.read(), 0x3C3Cu));
    SCLP_CHECK(is_known_equal(top.aux_comb_o.read(), 0x3C3Cu ^ 0x0F0Fu));

    // 2. FULL_ON -> OFF on PD_CORE (PD_AUX remains FULL_ON):
    //    Register, latch, combinational output, and single-rail memory all corrupt to 'X';
    //    dual-rail retained memory and independent PD_AUX stay completely intact!
    top.core_clk_en.write(false);
    sc_lp::upf::supply_off("VDD_CORE");
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_AUX") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(is_all_x(top.u_core.reg_q.read()));
    SCLP_CHECK(is_all_x(top.u_core.latch_q.read()));
    SCLP_CHECK(is_all_x(top.core_comb_o.read()));
    for (std::size_t i = 0; i < 16; ++i) {
        SCLP_CHECK(is_all_x(top.u_core.mem_single_rail[i]));
        SCLP_CHECK(is_known_equal(top.u_core.mem_dual_rail[i], static_cast<uint16_t>(0x2200u + i)));
    }
    SCLP_CHECK(is_known_equal(top.u_aux.reg_q.read(), 0x3C3Cu));
    SCLP_CHECK(is_known_equal(top.u_aux.latch_q.read(), 0x3C3Cu));
    SCLP_CHECK(is_known_equal(top.aux_comb_o.read(), 0x3C3Cu ^ 0x0F0Fu));

    // 3. OFF -> FULL_ON recovery on PD_CORE (clk_en still 0, latch_en still 0):
    //    - Combinational output recovers immediately to clean din ^ 0x0F0F.
    //    - Unretained register, closed latch, and uninitialized single-rail memory remain 'X'
    //      until explicitly clocked / opened / rewritten!
    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(is_known_equal(top.core_comb_o.read(), 0x1234u ^ 0x0F0Fu));
    SCLP_CHECK(is_all_x(top.u_core.reg_q.read()));
    SCLP_CHECK(is_all_x(top.u_core.latch_q.read()));
    SCLP_CHECK(is_all_x(top.u_core.mem_single_rail[3]));

    // Re-enable clock and latch transparency -> register and latch recover cleanly.
    top.core_din.write(sc_lv<16>(0xBEEFu));
    top.core_clk_en.write(true);
    top.core_latch_en.write(true);
    top.u_core.mem_single_rail[3] = sc_lv<16>(0x4444u);
    sc_start(10, SC_NS);
    top.core_clk_en.write(false);
    top.core_latch_en.write(false);
    sc_start(10, SC_NS);

    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0xBEEFu));
    SCLP_CHECK(is_known_equal(top.u_core.latch_q.read(), 0xBEEFu));
    SCLP_CHECK(is_known_equal(top.u_core.mem_single_rail[3], 0x4444u));

    // 4. FULL_ON -> PARTIAL_ON (CORRUPT_STATE_ON_CHANGE):
    //    Idle register holds 0xBEEF; illegal write during PARTIAL_ON corrupts to 'X' + RET_HAZARD!
    const int ret_haz_before = sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_);
    sc_lp::upf::supply_partial_on("VDD_CORE", 0.60);
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT_STATE_ON_CHANGE);
    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0xBEEFu));
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == ret_haz_before);

    top.core_din.write(sc_lv<16>(0xCAFEu));
    top.core_clk_en.write(true);
    sc_start(10, SC_NS);
    top.core_clk_en.write(false);

    SCLP_CHECK(is_all_x(top.u_core.reg_q.read()));
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) > ret_haz_before);

    // Return to FULL_ON and restore clean register & latch values.
    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    top.core_din.write(sc_lv<16>(0x55AAu));
    top.core_clk_en.write(true);
    top.core_latch_en.write(true);
    sc_start(10, SC_NS);
    top.core_clk_en.write(false);
    top.core_latch_en.write(false);
    sc_start(10, SC_NS);
    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0x55AAu));
    SCLP_CHECK(is_known_equal(top.u_core.latch_q.read(), 0x55AAu));

    // 5. FULL_ON -> UNDETERMINED -> FULL_ON:
    //    UNDETERMINED supply drives CORRUPT and X-corrupts register, latch, comb, and single-rail memory!
    sc_lp::upf::supply_undetermined("VDD_CORE");
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(is_all_x(top.u_core.reg_q.read()));
    SCLP_CHECK(is_all_x(top.u_core.latch_q.read()));
    SCLP_CHECK(is_all_x(top.core_comb_o.read()));
    SCLP_CHECK(is_all_x(top.u_core.mem_single_rail[3]));

    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    top.core_clk_en.write(true);
    top.core_latch_en.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0x55AAu));
    SCLP_CHECK(is_known_equal(top.u_core.latch_q.read(), 0x55AAu));
    SCLP_CHECK(is_known_equal(top.core_comb_o.read(), 0x55AAu ^ 0x0F0Fu));

    // 6. Multi-domain transition: shut off PD_AUX while PD_CORE remains FULL_ON.
    top.aux_clk_en.write(false);
    top.aux_latch_en.write(false);
    sc_lp::upf::supply_off("VDD_AUX");
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_AUX") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(is_all_x(top.u_aux.reg_q.read()));
    SCLP_CHECK(is_all_x(top.u_aux.latch_q.read()));
    SCLP_CHECK(is_all_x(top.aux_comb_o.read()));
    SCLP_CHECK(is_known_equal(top.u_core.reg_q.read(), 0x55AAu));
    SCLP_CHECK(is_known_equal(top.core_comb_o.read(), 0x55AAu ^ 0x0F0Fu));

    // Cut dual-rail array supply VDDM_RET -> corrupts mem_dual_rail to all-'X'!
    sc_lp::upf::supply_off("VDDM_RET");
    sc_start(5, SC_NS);
    for (std::size_t i = 0; i < 16; ++i) {
        SCLP_CHECK(is_all_x(top.u_core.mem_dual_rail[i]));
    }

    sc_stop();
    return 0;
}

int run_pst_supply_set_runtime_tracking() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_CORE -direction in
        create_supply_port VDD_AUX  -direction in
        create_supply_port VSS      -direction in

        add_port_state VDD_AON  -state {ON_0V9 0.90}
        add_port_state VDD_CORE -state {HV_1V1 1.10} -state {NOM_0V9 0.90} -state {RET_0V6 partial 0.60} -state {OFF off}
        add_port_state VDD_AUX  -state {ON_0V9 0.90} -state {OFF off}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE
        create_supply_net VDD_AUX
        create_supply_net VSS

        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_CORE -ports {VDD_CORE}
        connect_supply_net VDD_AUX  -ports {VDD_AUX}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_CORE -function {power VDD_CORE} -function {ground VSS}
        create_supply_set SS_AUX  -function {power VDD_AUX}  -function {ground VSS}

        create_power_domain PD_AON  -include_scope     -supply {primary SS_AON}
        create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}
        create_power_domain PD_AUX  -elements {u_aux}  -supply {primary SS_AUX}

        # Standard IEEE 1801-2018 whitespace-separated {FULL_ON 1.10} supply_exprs & transitions
        add_power_state SS_AON -supply \
            -state {ON -supply_expr {power == {FULL_ON 0.90} && ground == {FULL_ON 0.0}} -simstate NORMAL}

        add_power_state SS_CORE -supply \
            -state {TURBO -supply_expr {power == {FULL_ON 1.10} && ground == {FULL_ON 0.0}}    -simstate NORMAL} \
            -state {NOM   -supply_expr {power == {FULL_ON 0.90} && ground == {FULL_ON 0.0}}    -simstate NORMAL} \
            -state {RET   -supply_expr {power == {PARTIAL_ON 0.60} && ground == {FULL_ON 0.0}} -simstate CORRUPT_STATE_ON_CHANGE} \
            -state {OFF   -supply_expr {power == {OFF} && ground == {FULL_ON 0.0}}             -simstate CORRUPT} \
            -transition {T_T2N TURBO NOM} \
            -transition {T_N2T NOM   TURBO} \
            -transition {T_N2R NOM   RET} \
            -transition {T_R2N RET   NOM} \
            -transition {T_R2O RET   OFF} \
            -transition {T_O2R OFF   RET} \
            -transition {T_NO_DIRECT_OFF TURBO OFF -illegal}

        add_power_state SS_AUX -supply \
            -state {ON      -supply_expr {power == {FULL_ON 0.90} && ground == {FULL_ON 0.0}}    -simstate NORMAL} \
            -state {OFF     -supply_expr {power == {OFF} && ground == {FULL_ON 0.0}}             -simstate CORRUPT} \
            -state {BAD_LOW -supply_expr {power == {PARTIAL_ON 0.45} && ground == {FULL_ON 0.0}} -simstate CORRUPT -illegal}

        # Supply-set-based PST
        create_pst PST_SOC -supplies {SS_AON SS_CORE SS_AUX}
        add_pst_state S_TURBO    -pst PST_SOC -state {ON TURBO ON}
        add_pst_state S_NOM      -pst PST_SOC -state {ON NOM   ON}
        add_pst_state S_CORE_RET -pst PST_SOC -state {ON RET   ON}
        add_pst_state S_AUX_OFF  -pst PST_SOC -state {ON NOM   OFF}
        add_pst_state S_BOTH_OFF -pst PST_SOC -state {ON OFF   OFF}

        add_pst_transition P_T2N -pst PST_SOC -from {S_TURBO}    -to {S_NOM}
        add_pst_transition P_N2T -pst PST_SOC -from {S_NOM}      -to {S_TURBO}
        add_pst_transition P_N2R -pst PST_SOC -from {S_NOM}      -to {S_CORE_RET}
        add_pst_transition P_R2N -pst PST_SOC -from {S_CORE_RET} -to {S_NOM}
        add_pst_transition P_N2A -pst PST_SOC -from {S_NOM}      -to {S_AUX_OFF}
        add_pst_transition P_A2N -pst PST_SOC -from {S_AUX_OFF}  -to {S_NOM}
        add_pst_transition P_A2B -pst PST_SOC -from {S_AUX_OFF}  -to {S_BOTH_OFF}
        add_pst_transition P_B2A -pst PST_SOC -from {S_BOTH_OFF} -to {S_AUX_OFF}

        # Supply-net-based PST verifying port-state voltage matching via connected ports
        create_pst PST_RAILS -supplies {VDD_AON VDD_CORE VDD_AUX}
        add_pst_state R_TURBO    -pst PST_RAILS -state {ON_0V9 HV_1V1  ON_0V9}
        add_pst_state R_NOM      -pst PST_RAILS -state {ON_0V9 NOM_0V9 ON_0V9}
        add_pst_state R_CORE_RET -pst PST_RAILS -state {ON_0V9 RET_0V6 ON_0V9}
        add_pst_state R_AUX_OFF  -pst PST_RAILS -state {ON_0V9 NOM_0V9 OFF}
        add_pst_state R_BOTH_OFF -pst PST_RAILS -state {ON_0V9 OFF     OFF}

        # Power-state group with explicit illegal cross-domain combination: SS_CORE OFF while SS_AUX ON
        create_power_state_group GRP_SYS
        add_power_state GRP_SYS -group \
            -state {G_ACTIVE    -supply_expr {SS_CORE == NOM && SS_AUX == ON}} \
            -state {G_TURBO     -supply_expr {SS_CORE == TURBO && SS_AUX == ON}} \
            -state {G_RET       -supply_expr {SS_CORE == RET && SS_AUX == ON}} \
            -state {G_AUX_OFF   -supply_expr {SS_CORE == NOM && SS_AUX == OFF}} \
            -state {G_BOTH_OFF  -supply_expr {SS_CORE == OFF && SS_AUX == OFF}} \
            -state {G_BAD_CROSS -supply_expr {SS_CORE == OFF && SS_AUX == ON} -illegal}

        set_isolation WAIVE_CORE -domain PD_CORE -no_isolation -applies_to outputs
        set_isolation WAIVE_AUX  -domain PD_AUX  -no_isolation -applies_to outputs
        set_level_shifter LS_CORE_TO_AON -domain PD_CORE -applies_to outputs -rule both -location parent
    )UPF";

    sc_report_handler::set_actions(sc_lp::SCLP_ID_PST_ILLEGAL_, SC_LOG);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_, SC_LOG);

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));

    sc_clock clk("clk", 10, SC_NS);
    pasim_multi_domain_top top("top");
    top.clk(clk);

    auto& ctx = sc_lp::sclp_simcontext::instance();

    // Start in legal NOM state (0.90V / 0.90V / 0.90V)
    sc_lp::upf::supply_on("VDD_AON", 0.90);
    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    sc_lp::upf::supply_on("VDD_AUX", 0.90);
    sc_lp::upf::supply_on("VSS", 0.0);
    sc_start(10, SC_NS);

    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "NOM");
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_AUX") == "ON");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_NOM");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_RAILS") == "R_NOM");

    // 1. Legal transition chain: NOM -> TURBO -> NOM -> RET -> NOM -> AUX_OFF -> NOM
    sc_lp::upf::supply_on("VDD_CORE", 1.10);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "TURBO");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_TURBO");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_RAILS") == "R_TURBO");

    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "NOM");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_NOM");

    top.core_clk_en.write(false);
    sc_lp::upf::supply_partial_on("VDD_CORE", 0.60);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "RET");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_CORE_RET");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_RAILS") == "R_CORE_RET");

    sc_lp::upf::supply_on("VDD_CORE", 0.90);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "NOM");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_NOM");

    sc_lp::upf::supply_off("VDD_AUX");
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_AUX") == "OFF");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_AUX_OFF");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_RAILS") == "R_AUX_OFF");

    sc_lp::upf::supply_on("VDD_AUX", 0.90);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_AUX") == "ON");
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_NOM");

    // Legal chain must produce zero PST_ILLEGAL reports and zero structured violations.
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) == 0);
    SCLP_CHECK(ctx.pst_violations().empty());
    SCLP_CHECK(!ctx.state_transitions().empty());
    SCLP_CHECK(std::all_of(
        ctx.state_transitions().begin(),
        ctx.state_transitions().end(),
        [](const sc_lp::sclp_state_transition& tr) { return tr.legal; }));

    // 2. Illegal multi-domain combination: SS_CORE = TURBO (1.10V) while SS_AUX = OFF!
    //    Not listed in PST_SOC or PST_RAILS -> fires structured PST_ILLEGAL_TUPLE violations.
    sc_lp::upf::supply_on("VDD_CORE", 1.10);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_TURBO");
    SCLP_CHECK(ctx.pst_violations().empty());

    const int viol_before_tuple = sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_);
    sc_lp::upf::supply_off("VDD_AUX");
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) > viol_before_tuple);
    SCLP_CHECK(!ctx.pst_statuses().at("PST_SOC").is_legal);
    SCLP_CHECK(!ctx.pst_statuses().at("PST_RAILS").is_legal);
    const auto has_viol = [&](sc_lp::pst_violation_kind_e kind, const std::string& target) {
        return std::any_of(
            ctx.pst_violations().begin(),
            ctx.pst_violations().end(),
            [&](const sc_lp::sclp_pst_violation& v) {
                return v.kind == kind && v.target_name == target;
            });
    };
    SCLP_CHECK(has_viol(sc_lp::pst_violation_kind_e::PST_ILLEGAL_TUPLE, "PST_SOC"));
    SCLP_CHECK(has_viol(sc_lp::pst_violation_kind_e::PST_ILLEGAL_TUPLE, "PST_RAILS"));

    // 3. Illegal supply_set transition: SS_CORE jumps directly TURBO -> OFF (skipping NOM & RET),
    //    while SS_AUX is ON (also triggering GRP_SYS illegal cross-domain combination G_BAD_CROSS)!
    sc_lp::upf::supply_on("VDD_AUX", 0.90);
    sc_start(10, SC_NS);
    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "TURBO");

    sc_lp::upf::supply_off("VDD_CORE");
    sc_start(10, SC_NS);

    SCLP_CHECK(ctx.get_active_supply_set_state("SS_CORE") == "OFF");
    SCLP_CHECK(has_viol(sc_lp::pst_violation_kind_e::SUPPLY_SET_ILLEGAL_TRANSITION, "SS_CORE"));
    SCLP_CHECK(has_viol(sc_lp::pst_violation_kind_e::GROUP_ILLEGAL_STATE, "GRP_SYS"));
    SCLP_CHECK(std::any_of(
        ctx.pst_violations().begin(),
        ctx.pst_violations().end(),
        [](const sc_lp::sclp_pst_violation& v) {
            return v.kind == sc_lp::pst_violation_kind_e::SUPPLY_SET_ILLEGAL_TRANSITION &&
                   v.target_name == "SS_CORE" &&
                   v.from_state == "TURBO" &&
                   v.to_state == "OFF";
        }));
    SCLP_CHECK(std::any_of(
        ctx.state_transitions().begin(),
        ctx.state_transitions().end(),
        [](const sc_lp::sclp_state_transition& tr) {
            return tr.target_name == "SS_CORE" &&
                   tr.from_state == "TURBO" &&
                   tr.to_state == "OFF" &&
                   !tr.legal;
        }));

    // 4. Explicit illegal supply_set state: SS_AUX enters BAD_LOW (PARTIAL_ON 0.45V)
    sc_lp::upf::supply_partial_on("VDD_AUX", 0.45);
    sc_start(10, SC_NS);

    SCLP_CHECK(ctx.get_active_supply_set_state("SS_AUX") == "BAD_LOW");
    SCLP_CHECK(std::any_of(
        ctx.pst_violations().begin(),
        ctx.pst_violations().end(),
        [](const sc_lp::sclp_pst_violation& v) {
            return v.kind == sc_lp::pst_violation_kind_e::SUPPLY_SET_ILLEGAL_STATE &&
                   v.target_name == "SS_AUX" &&
                   v.to_state == "BAD_LOW";
        }));

    sc_stop();
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            const char* c = argv[i + 1];
            if (std::strcmp(c, "shutoff_x_corruption_parity") == 0) {
                return run_shutoff_x_corruption_parity();
            }
            if (std::strcmp(c, "pst_supply_set_runtime_tracking") == 0) {
                return run_pst_supply_set_runtime_tracking();
            }
        }
    }
    return run_shutoff_x_corruption_parity();
}
