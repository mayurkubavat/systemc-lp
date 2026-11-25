/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave6_upf31_ret_inrush.cpp -- Wave 6 Silicon Production & UPF 3.1 Suite:
    1. UPF 3.1 `sim_corruption_control` (`ALL`, `REGISTER_ONLY`,
       `COMBINATIONAL_ONLY`, `NONE`, `-exclude_elements`, plus external vars)
    2. UPF 3.1 `set_retention_elements`, retention partial-rail brownout below
       `add_port_state` minimum voltage floor, and `-retention_condition`
    3. Multi-switch daisy-chained staggered startup (`SW0.ack -> SW1.en -> SW2.en`)
       vs overlapping `-ack_delay` inrush concurrency violation (`set_inrush_limit`)
    4. Time-zero `[LINT_INRUSH_UNSTAGGERED]` static sign-off lint

 *****************************************************************************/

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <systemc>
#include <systemc-lp>

using namespace sc_core;

#define SCLP_CHECK(cond)                                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "     \
                      << #cond << std::endl;                                           \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

namespace {

// ============================================================================
// Case 1: UPF 3.1 `sim_corruption_control`
// ============================================================================

SC_MODULE(mixed_seq_comb_tile) {
    sc_in<bool>      clk{"clk"};
    sc_in<uint32_t>  din{"din"};
    sc_out<uint32_t> dout{"dout"};

    sc_signal<uint32_t> seq_q{"seq_q"};
    sc_signal<uint32_t> excl_q{"excl_q"};
    sc_signal<uint32_t> comb_w{"comb_w"};

    SC_CTOR(mixed_seq_comb_tile) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_proc);
        sensitive << din << seq_q;
    }

    void seq_proc() {
        seq_q.write(din.read() ^ 0x11111111u);
        excl_q.write(din.read() ^ 0x22222222u);
    }

    void comb_proc() {
        const uint32_t c = din.read() ^ 0x0F0F0F0Fu;
        comb_w.write(c);
        dout.write(c ^ seq_q.read());
    }
};

SC_MODULE(corrupt_ctrl_top) {
    sc_in<bool>         clk{"clk"};
    sc_signal<uint32_t> din{"din"};
    sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_signal<bool>     iso_en{"iso_en", false};

    sc_signal<uint32_t> out_all{"out_all"};
    sc_signal<uint32_t> out_reg{"out_reg"};
    sc_signal<uint32_t> out_comb{"out_comb"};
    sc_signal<uint32_t> out_none{"out_none"};

    mixed_seq_comb_tile u_all{"u_all"};
    mixed_seq_comb_tile u_reg{"u_reg"};
    mixed_seq_comb_tile u_comb{"u_comb"};
    mixed_seq_comb_tile u_none{"u_none"};

    SC_CTOR(corrupt_ctrl_top) {
        u_all.clk(clk);   u_all.din(din);   u_all.dout(out_all);
        u_reg.clk(clk);   u_reg.din(din);   u_reg.dout(out_reg);
        u_comb.clk(clk);  u_comb.din(din);  u_comb.dout(out_comb);
        u_none.clk(clk);  u_none.din(din);  u_none.dout(out_none);
    }
};

int run_case_corruption_control() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_ALL
        create_supply_net VDD_REG
        create_supply_net VDD_COMB
        create_supply_net VDD_NONE
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_ALL  -function {power VDD_ALL}  -function {ground VSS}
        create_supply_set SS_REG  -function {power VDD_REG}  -function {ground VSS}
        create_supply_set SS_COMB -function {power VDD_COMB} -function {ground VSS}
        create_supply_set SS_NONE -function {power VDD_NONE} -function {ground VSS}

        create_power_domain PD_AON  -include_scope      -supply {primary SS_AON}
        create_power_domain PD_ALL  -elements {u_all}   -supply {primary SS_ALL}
        create_power_domain PD_REG  -elements {u_reg}   -supply {primary SS_REG}
        create_power_domain PD_COMB -elements {u_comb}  -supply {primary SS_COMB}
        create_power_domain PD_NONE -elements {u_none}  -supply {primary SS_NONE}

        foreach {sw dom net} {
            SW_ALL  PD_ALL  VDD_ALL
            SW_REG  PD_REG  VDD_REG
            SW_COMB PD_COMB VDD_COMB
            SW_NONE PD_NONE VDD_NONE
        } {
            create_power_switch $sw -domain $dom \
                -input_supply_port  {vin  VDD_AON} \
                -output_supply_port [list vout $net] \
                -control_port       {en   pwr_en} \
                -on_state           {ON   vin {en}} \
                -off_state          {OFF  {!en}}

            set_isolation ISO_${dom} -domain $dom \
                -isolation_supply_set SS_AON -clamp_value 0 \
                -applies_to outputs \
                -isolation_signal iso_en -isolation_sense high
        }

        sim_corruption_control ALL                -domain PD_ALL
        sim_corruption_control REGISTER_ONLY      -domain PD_REG
        sim_corruption_control NONE               -elements {u_reg/excl_q}
        sim_corruption_control COMBINATIONAL_ONLY -domain PD_COMB
        sim_corruption_control NONE               -domain PD_NONE -exclude_elements {u_none/excl_q}
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));

    uint32_t ext_reg_seq  = 0xAABBCCDDu;
    uint32_t ext_reg_comb = 0x55667788u;
    uint32_t ext_cmb_seq  = 0xAABBCCDDu;
    uint32_t ext_cmb_comb = 0x55667788u;

    auto reg_ev = [](const char* path, bool is_seq, uint32_t& storage) {
        sc_lp::external_var_ops ops;
        ops.hier_path     = path;
        ops.is_sequential = is_seq;
        ops.corrupt_fn    = [&storage](sc_lp::corrupt_policy_e, uint64_t) { storage = ~storage; };
        sc_lp::sclp_simcontext::instance().register_external_var(std::move(ops));
    };
    reg_ev("top.u_reg.ext_seq",   true,  ext_reg_seq);
    reg_ev("top.u_reg.ext_comb",  false, ext_reg_comb);
    reg_ev("top.u_comb.ext_seq",  true,  ext_cmb_seq);
    reg_ev("top.u_comb.ext_comb", false, ext_cmb_comb);

    sc_clock clk{"clk", 10, SC_NS};
    corrupt_ctrl_top top{"top"};
    top.clk(clk);

    const uint32_t v_in       = 0x12345678u;
    const uint32_t exp_seq    = v_in ^ 0x11111111u;
    const uint32_t exp_excl   = v_in ^ 0x22222222u;
    const uint32_t exp_comb   = v_in ^ 0x0F0F0F0Fu;

    top.din.write(v_in);
    sc_start(20, SC_NS);

    SCLP_CHECK(top.u_all.seq_q.read()  == exp_seq);
    SCLP_CHECK(top.u_all.comb_w.read() == exp_comb);
    SCLP_CHECK(top.u_reg.excl_q.read() == exp_excl);

    // Isolate and collapse all four domains
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(10, SC_NS);

    // 1. ALL: both sequential and combinational channels corrupt
    SCLP_CHECK(top.u_all.seq_q.read()  == ~exp_seq);
    SCLP_CHECK(top.u_all.comb_w.read() == ~exp_comb);

    // 2. REGISTER_ONLY: sequential seq_q corrupts; combinational comb_w and excluded excl_q hold!
    SCLP_CHECK(top.u_reg.seq_q.read()  == ~exp_seq);
    SCLP_CHECK(top.u_reg.comb_w.read() == exp_comb);
    SCLP_CHECK(top.u_reg.excl_q.read() == exp_excl);
    SCLP_CHECK(ext_reg_seq  != 0xAABBCCDDu);
    SCLP_CHECK(ext_reg_comb == 0x55667788u);

    // 3. COMBINATIONAL_ONLY: combinational comb_w corrupts; sequential seq_q holds!
    SCLP_CHECK(top.u_comb.seq_q.read()  == exp_seq);
    SCLP_CHECK(top.u_comb.comb_w.read() == ~exp_comb);
    SCLP_CHECK(ext_cmb_seq  == 0xAABBCCDDu);
    SCLP_CHECK(ext_cmb_comb != 0x55667788u);

    // 4. NONE (with -exclude_elements {u_none/excl_q}): seq_q & comb_w hold, excluded excl_q corrupts!
    SCLP_CHECK(top.u_none.seq_q.read()  == exp_seq);
    SCLP_CHECK(top.u_none.comb_w.read() == exp_comb);
    SCLP_CHECK(top.u_none.excl_q.read() == ~exp_excl);

    // Wake up and verify clean resumption
    top.pwr_en.write(true);
    sc_start(5, SC_NS);
    top.iso_en.write(false);
    top.din.write(0xCAFE0001u);
    sc_start(20, SC_NS);

    SCLP_CHECK(top.u_all.seq_q.read()  == (0xCAFE0001u ^ 0x11111111u));
    SCLP_CHECK(top.u_reg.seq_q.read()  == (0xCAFE0001u ^ 0x11111111u));
    SCLP_CHECK(top.u_comb.seq_q.read() == (0xCAFE0001u ^ 0x11111111u));
    SCLP_CHECK(top.u_none.seq_q.read() == (0xCAFE0001u ^ 0x11111111u));
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) == 0);
    return 0;
}

// ============================================================================
// Case 2: `set_retention_elements`, Partial-Rail Brownout, & `-retention_condition`
// ============================================================================

SC_MODULE(ret_worker_mod) {
    sc_in<bool>      clk{"clk"};
    sc_in<bool>      we{"we"};
    sc_in<uint32_t>  wdata{"wdata"};
    sc_out<uint32_t> status_o{"status_o"};

    sc_signal<uint32_t> cfg_a{"cfg_a"};
    sc_signal<uint32_t> cfg_b{"cfg_b"};
    sc_signal<uint32_t> scratch_q{"scratch_q"};

    SC_CTOR(ret_worker_mod) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_proc);
        sensitive << cfg_a << cfg_b;
    }

    void seq_proc() {
        if (we.read()) {
            cfg_a.write(wdata.read());
            cfg_b.write(wdata.read() ^ 0x55AA55AAu);
            scratch_q.write(wdata.read() + 7u);
        }
    }

    void comb_proc() {
        status_o.write(cfg_a.read() ^ cfg_b.read());
    }
};

SC_MODULE(ret_brownout_top) {
    sc_in<bool>         clk{"clk"};
    sc_signal<bool>     we{"we", false};
    sc_signal<uint32_t> wdata{"wdata", 0};
    sc_signal<uint32_t> status_w{"status_w"};

    sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_signal<bool>     iso_en{"iso_en", false};
    sc_signal<bool>     ret_save{"ret_save", false};
    sc_signal<bool>     ret_restore{"ret_restore", false};
    sc_signal<bool>     ret_keep_en{"ret_keep_en", true};
    sc_signal<bool>     ret_clk_ungated{"ret_clk_ungated", false};

    ret_worker_mod u_ret{"u_ret"};

    SC_CTOR(ret_brownout_top) {
        u_ret.clk(clk);
        u_ret.we(we);
        u_ret.wdata(wdata);
        u_ret.status_o(status_w);
    }
};

int run_case_retention_elements_and_brownout() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VDD_RET -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VDD_RET -state {ON_0V9 0.90} -state {RET_0V6 partial 0.55 0.60 0.65}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_RET
        create_supply_net VDD_WRK
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VDD_RET -ports {VDD_RET}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_RET -function {power VDD_RET} -function {ground VSS}
        create_supply_set SS_WRK -function {power VDD_WRK} -function {ground VSS}

        create_power_domain PD_AON -include_scope    -supply {primary SS_AON}
        create_power_domain PD_RET -elements {u_ret} -supply {primary SS_WRK}

        create_power_switch SW_WRK -domain PD_RET \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_WRK} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        set_isolation ISO_RET -domain PD_RET \
            -isolation_supply_set SS_AON -clamp_value 0 \
            -elements {u_ret/status_o} \
            -isolation_signal iso_en -isolation_sense high

        # UPF 3.1 named retention element list with explicit exclusion
        set_retention_elements RET_CFG_LIST \
            -elements {u_ret/cfg_a u_ret/cfg_b u_ret/scratch_q} \
            -exclude_elements {u_ret/scratch_q} \
            -applies_to required

        set_retention RET_WRK -domain PD_RET \
            -retention_supply_set SS_RET \
            -elements {RET_CFG_LIST}

        set_retention_control RET_WRK -domain PD_RET \
            -save_signal         {ret_save posedge} \
            -restore_signal      {ret_restore posedge} \
            -retention_condition {ret_keep_en && !ret_clk_ungated}
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_DISPLAY);

    sc_clock clk{"clk", 10, SC_NS};
    ret_brownout_top top{"top"};
    top.clk(clk);

    // Program registers
    top.wdata.write(0xCAFE1111u);
    top.we.write(true);
    sc_start(15, SC_NS);
    top.we.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_lp::sclp_simcontext::instance().is_element_retained("top.u_ret.cfg_a"));
    SCLP_CHECK(sc_lp::sclp_simcontext::instance().is_element_retained("top.u_ret.cfg_b"));
    SCLP_CHECK(!sc_lp::sclp_simcontext::instance().is_element_retained("top.u_ret.scratch_q"));

    // Cycle A: Clean save -> collapse -> partial-on standby above 0.55V floor (0.58V) -> restore
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_lp::upf::supply_partial_on("VDD_RET", 0.58);
    sc_start(10, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);

    sc_lp::upf::supply_on("VDD_RET", 0.90);
    top.pwr_en.write(true);
    sc_start(5, SC_NS);
    top.ret_restore.write(true);
    sc_start(2, SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);
    SCLP_CHECK(top.u_ret.cfg_a.read()     == 0xCAFE1111u);
    SCLP_CHECK(top.u_ret.cfg_b.read()     == (0xCAFE1111u ^ 0x55AA55AAu));
    SCLP_CHECK(top.u_ret.scratch_q.read() != (0xCAFE1111u + 7u)); // non-retained!

    // Cycle B: Partial-rail brownout (0.48V < 0.55V min_voltage_uv while staying PARTIAL_ON!)
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_lp::upf::supply_partial_on("VDD_RET", 0.58);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);

    // Inject brownout droop to 0.48V while still PARTIAL_ON
    sc_lp::upf::supply_partial_on("VDD_RET", 0.48);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 1);

    // Recover VDD_RET and attempt restore: shadow was invalidated so restore also flags hazard
    sc_lp::upf::supply_on("VDD_RET", 0.90);
    top.pwr_en.write(true);
    sc_start(5, SC_NS);
    top.ret_restore.write(true);
    sc_start(2, SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 2);
    SCLP_CHECK(top.u_ret.cfg_a.read() != 0xCAFE1111u);

    // Cycle C: -retention_condition violation during sleep (`ret_clk_ungated` glitches high)
    top.wdata.write(0x13572468u);
    top.we.write(true);
    sc_start(12, SC_NS);
    top.we.write(false);
    sc_start(3, SC_NS);
    SCLP_CHECK(top.u_ret.cfg_a.read() == 0x13572468u);

    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 2);

    // Violate -retention_condition {ret_keep_en && !ret_clk_ungated} while asleep
    top.ret_clk_ungated.write(true);
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 3);

    return 0;
}

// ============================================================================
// Case 3 & 4: Multi-Switch Staggered Startup vs Inrush-Current Violation & Lint
// ============================================================================

SC_MODULE(tile_leaf_mod) {
    sc_in<bool> clk{"clk"};
    sc_signal<uint32_t> q{"q"};
    SC_CTOR(tile_leaf_mod) {
        SC_METHOD(p);
        sensitive << clk.pos();
        dont_initialize();
    }
    void p() { q.write(q.read() + 1u); }
};

SC_MODULE(inrush_cluster_top) {
    sc_in<bool>     clk{"clk"};
    sc_signal<bool> chain_mode{"chain_mode", true};
    sc_signal<bool> pmu_start{"pmu_start", false};
    sc_signal<bool> manual_en0{"manual_en0", false};
    sc_signal<bool> manual_en1{"manual_en1", false};
    sc_signal<bool> manual_en2{"manual_en2", false};

    sc_signal<bool> t0_en{"t0_en", false};
    sc_signal<bool> t1_en{"t1_en", false};
    sc_signal<bool> t2_en{"t2_en", false};
    sc_signal<bool> t0_ack{"t0_ack", false};
    sc_signal<bool> t1_ack{"t1_ack", false};
    sc_signal<bool> t2_ack{"t2_ack", false};

    tile_leaf_mod u_t0{"u_t0"};
    tile_leaf_mod u_t1{"u_t1"};
    tile_leaf_mod u_t2{"u_t2"};

    SC_CTOR(inrush_cluster_top) {
        u_t0.clk(clk);
        u_t1.clk(clk);
        u_t2.clk(clk);

        SC_METHOD(seq_ctrl);
        sensitive << chain_mode << pmu_start
                  << manual_en0 << manual_en1 << manual_en2
                  << t0_ack << t1_ack;
    }

    void seq_ctrl() {
        if (chain_mode.read()) {
            // Hardware daisy-chained power-up: pmu_start -> SW0 -> t0_ack -> SW1 -> t1_ack -> SW2
            t0_en.write(pmu_start.read());
            t1_en.write(pmu_start.read() && t0_ack.read());
            t2_en.write(pmu_start.read() && t1_ack.read());
        } else {
            t0_en.write(manual_en0.read());
            t1_en.write(manual_en1.read());
            t2_en.write(manual_en2.read());
        }
    }
};

int run_case_staggered_inrush_sequencing() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_T0
        create_supply_net VDD_T1
        create_supply_net VDD_T2
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_T0  -function {power VDD_T0}  -function {ground VSS}
        create_supply_set SS_T1  -function {power VDD_T1}  -function {ground VSS}
        create_supply_set SS_T2  -function {power VDD_T2}  -function {ground VSS}

        create_power_domain PD_AON -include_scope   -supply {primary SS_AON}
        create_power_domain PD_T0  -elements {u_t0} -supply {primary SS_T0}
        create_power_domain PD_T1  -elements {u_t1} -supply {primary SS_T1}
        create_power_domain PD_T2  -elements {u_t2} -supply {primary SS_T2}

        create_power_switch SW_T0 -domain PD_T0 \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_T0} \
            -control_port       {en   t0_en} \
            -ack_port           {ack  t0_ack} \
            -ack_delay          {ack  20ns} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_T1 -domain PD_T1 \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_T1} \
            -control_port       {en   t1_en} \
            -ack_port           {ack  t1_ack} \
            -ack_delay          {ack  20ns} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_power_switch SW_T2 -domain PD_T2 \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_T2} \
            -control_port       {en   t2_en} \
            -ack_port           {ack  t2_ack} \
            -ack_delay          {ack  20ns} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        # Allow at most 1 power switch fed by VDD_AON to be in its -ack_delay ramp window!
        set_inrush_limit 1 -supply VDD_AON
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_SUPPLY_, SC_DISPLAY);

    sc_clock clk{"clk", 10, SC_NS};
    inrush_cluster_top top{"top"};
    top.clk(clk);

    // At t=0..20ns, all 3 tiles are OFF; static lint (--lp-lint=error) must pass cleanly (0 findings)
    sc_start(20, SC_NS);
    SCLP_CHECK(sc_lp::upf::last_lint_count() == 0);
    SCLP_CHECK(!top.t0_ack.read() && !top.t1_ack.read() && !top.t2_ack.read());

    // Phase 1: Staggered daisy-chained wake-up at t=20ns (20ns per switch -> 40ns, 60ns, 80ns)
    top.pmu_start.write(true);

    sc_start(10, SC_NS); // t = 30ns: SW_T0 ramping, t0_ack still 0
    SCLP_CHECK(!top.t0_ack.read() && !top.t1_ack.read() && !top.t2_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    sc_start(15, SC_NS); // t = 45ns: SW_T0 done (t0_ack=1), SW_T1 ramping (t1_ack=0)
    SCLP_CHECK(top.t0_ack.read() && !top.t1_ack.read() && !top.t2_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    sc_start(20, SC_NS); // t = 65ns: SW_T1 done (t1_ack=1), SW_T2 ramping (t2_ack=0)
    SCLP_CHECK(top.t0_ack.read() && top.t1_ack.read() && !top.t2_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    sc_start(20, SC_NS); // t = 85ns: all 3 switches ramped sequentially with zero inrush violations!
    SCLP_CHECK(top.t0_ack.read() && top.t1_ack.read() && top.t2_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // Phase 2: Collapse all 3 tiles, then overlap SW_T0 and SW_T1 ramp windows by 10ns -> INRUSH ERROR!
    top.pmu_start.write(false);
    top.chain_mode.write(false);
    sc_start(15, SC_NS); // t = 100ns: all OFF
    SCLP_CHECK(!top.t0_ack.read() && !top.t1_ack.read() && !top.t2_ack.read());

    top.manual_en0.write(true);
    sc_start(10, SC_NS); // t = 110ns: SW_T0 is halfway through its [100ns, 120ns) ramp
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    top.manual_en1.write(true); // Turn on SW_T1 while SW_T0 is still ramping!
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 1);

    return 0;
}

int run_case_inrush_static_lint() {
    const char* bad_upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_T0
        create_supply_net VDD_T1
        create_supply_net VDD_T2
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_T0  -function {power VDD_T0}  -function {ground VSS}
        create_supply_set SS_T1  -function {power VDD_T1}  -function {ground VSS}
        create_supply_set SS_T2  -function {power VDD_T2}  -function {ground VSS}

        create_power_domain PD_AON -include_scope   -supply {primary SS_AON}
        create_power_domain PD_T0  -elements {u_t0} -supply {primary SS_T0}
        create_power_domain PD_T1  -elements {u_t1} -supply {primary SS_T1}
        create_power_domain PD_T2  -elements {u_t2} -supply {primary SS_T2}

        # Bug 1: SW_T0 and SW_T1 share identical control signal pmu_start
        create_power_switch SW_T0 -domain PD_T0 \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_T0} \
            -control_port {en pmu_start} -ack_port {ack t0_ack} -ack_delay {ack 20ns} \
            -on_state {ON vin {en}} -off_state {OFF {!en}}

        create_power_switch SW_T1 -domain PD_T1 \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_T1} \
            -control_port {en pmu_start} -ack_port {ack t1_ack} -ack_delay {ack 20ns} \
            -on_state {ON vin {en}} -off_state {OFF {!en}}

        # Bug 2: SW_T2 lacks non-zero -ack_delay under an inrush-limited rail
        create_power_switch SW_T2 -domain PD_T2 \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_T2} \
            -control_port {en t2_en} -ack_port {ack t2_ack} \
            -on_state {ON vin {en}} -off_state {OFF {!en}}
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(bad_upf));
    sc_lp::upf::set_inrush_limit(1, "VDD_AON");
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LINT_, SC_DISPLAY);

    sc_clock clk{"clk", 10, SC_NS};
    inrush_cluster_top top{"top"};
    top.clk(clk);

    sc_start(5, SC_NS);
    SCLP_CHECK(sc_lp::upf::last_lint_count() == 2);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LINT_) == 2);
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string which = "corruption_control";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            which = argv[++i];
        }
    }

    int rc = 1;
    if (which == "corruption_control") {
        rc = run_case_corruption_control();
    } else if (which == "retention_elements_and_brownout") {
        rc = run_case_retention_elements_and_brownout();
    } else if (which == "staggered_inrush_sequencing") {
        rc = run_case_staggered_inrush_sequencing();
    } else if (which == "inrush_static_lint") {
        rc = run_case_inrush_static_lint();
    } else {
        std::cerr << "Unknown --case '" << which << "'" << std::endl;
        return 2;
    }

    if (rc == 0) {
        std::cout << "test_wave6_upf31_ret_inrush (" << which << "): PASS" << std::endl;
    }
    return rc;
}
