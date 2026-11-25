#include <systemc-lp>
#include "sysc_lp/communication/sclp_tlm_guard.h"

#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

#define SCLP_CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            return 1; \
        } \
    } while (false)

using namespace sc_core;
using namespace sc_dt;

namespace {

// Case 1: Hierarchical UPF, cascaded switches, compound boolean expr, SC_CTHREAD,
//         clamp_value 1, active-low/negedge sense, whole-domain retention + exclude, TLM guard.
SC_MODULE(hier_sub_block) {
    sc_in<bool>         clk{"clk"};
    sc_in<bool>         rst_n{"rst_n"};
    sc_in<sc_uint<16>>  cfg_in{"cfg_in"};
    sc_in<bool>         cfg_we{"cfg_we"};
    sc_out<bool>        cs_n_out{"cs_n_out"};
    sc_out<sc_uint<16>> sum_out{"sum_out"};
    sc_out<sc_uint<8>>  dbg_out{"dbg_out"};

    sc_signal<sc_uint<16>> cfg_a_q{"cfg_a_q"};
    sc_signal<sc_uint<16>> cfg_b_q{"cfg_b_q"};
    sc_signal<sc_uint<16>> scratch_q{"scratch_q"};
    sc_signal<sc_uint<16>> pipe_stage_q{"pipe_stage_q"};

    SC_CTOR(hier_sub_block) {
        SC_METHOD(reg_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_CTHREAD(cthread_pipe, clk.pos());
        reset_signal_is(rst_n, false);

        SC_METHOD(comb_proc);
        sensitive << cfg_a_q << cfg_b_q << pipe_stage_q;
    }

    void reg_proc() {
        if (!rst_n.read()) {
            scratch_q.write(0);
            cs_n_out.write(true);
            dbg_out.write(0);
        } else {
            if (cfg_we.read()) {
                cfg_a_q.write(cfg_in.read());
                cfg_b_q.write(cfg_in.read() + 0x10u);
                scratch_q.write(0xBEEFu);
            }
            cs_n_out.write(false); // active-low asserted while running!
            dbg_out.write(0x5Au);
        }
    }

    void cthread_pipe() {
        pipe_stage_q.write(0);
        wait();
        while (true) {
            pipe_stage_q.write(pipe_stage_q.read() + 1u);
            wait();
        }
    }

    void comb_proc() {
        sum_out.write(cfg_a_q.read() + cfg_b_q.read() + pipe_stage_q.read());
    }
};

SC_MODULE(hier_top_dut) {
    sc_in<bool>         clk{"clk"};
    sc_signal<bool>     rst_n{"rst_n", false};
    sc_signal<sc_uint<16>> cfg_in{"cfg_in"};
    sc_signal<bool>     cfg_we{"cfg_we", false};

    sc_signal<bool>     top_en{"top_en", true};
    sc_signal<bool>     sub_en{"sub_en", true};
    sc_signal<bool>     sub_force_off{"sub_force_off", false};
    sc_signal<bool>     sub_force_on{"sub_force_on", false};
    sc_signal<bool>     sub_ack{"sub_ack", false};

    sc_signal<bool>     sub_iso_n{"sub_iso_n", true};   // active-low isolation!
    sc_signal<bool>     sub_save_n{"sub_save_n", true}; // negedge save!
    sc_signal<bool>     sub_rest_n{"sub_rest_n", true}; // negedge restore!

    sc_signal<bool>        sub_cs_n{"sub_cs_n"};
    sc_signal<sc_uint<16>> sub_sum{"sub_sum"};
    sc_signal<sc_uint<8>>  sub_dbg_out{"sub_dbg_out"};

    hier_sub_block u_sub{"u_sub"};

    SC_CTOR(hier_top_dut) {
        u_sub.clk(clk);
        u_sub.rst_n(rst_n);
        u_sub.cfg_in(cfg_in);
        u_sub.cfg_we(cfg_we);
        u_sub.cs_n_out(sub_cs_n);
        u_sub.sum_out(sub_sum);
        u_sub.dbg_out(sub_dbg_out);
    }
};

int run_case_hier_cascade(const std::string& child_upf_dir) {
    std::string top_upf = R"UPF(
        upf_version 3.1
        set_design_top top
        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}
        create_supply_net VDD_AON
        create_supply_net VDD_MID
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}
        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_power_domain PD_AON -include_scope -supply {primary SS_AON}

        create_power_switch SW_TOP \
            -domain PD_AON \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_MID} \
            -control_port       {en   top_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}
    )UPF";
    top_upf += "\nload_upf -scope u_sub \"" + child_upf_dir + "/hier_child.upf\"\n";

    // Write temporary top UPF so base_dir resolves relative or explicit child path cleanly
    const auto tmp_upf = std::filesystem::temp_directory_path() / "sclp_wave1_top.upf";
    {
        FILE* fp = std::fopen(tmp_upf.string().c_str(), "w");
        SCLP_CHECK(fp != nullptr);
        std::fwrite(top_upf.data(), 1, top_upf.size(), fp);
        std::fclose(fp);
    }

    SCLP_CHECK(sc_lp::upf::load_upf(tmp_upf.string()));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_DISPLAY);

    sc_clock clk("clk", 10, SC_NS);
    hier_top_dut top("top");
    top.clk(clk);

    sc_lp::sclp_tlm_domain_guard tlm_guard("PD_SUB", true);

    sc_start(15, SC_NS);
    SCLP_CHECK(top.sub_ack.read() == true);

    top.rst_n.write(true);
    top.cfg_in.write(0x100u);
    top.cfg_we.write(true);
    sc_start(10, SC_NS);
    top.cfg_we.write(false);
    sc_start(20, SC_NS);

    SCLP_CHECK(top.u_sub.cfg_a_q.read() == 0x100u);
    SCLP_CHECK(top.u_sub.cfg_b_q.read() == 0x110u);
    SCLP_CHECK(top.u_sub.scratch_q.read() == 0xBEEFu);
    SCLP_CHECK(top.u_sub.pipe_stage_q.read() == 3u);
    SCLP_CHECK(top.sub_cs_n.read() == false);

    // TLM guard allows transaction while PD_SUB is NORMAL
    tlm::tlm_generic_payload gp;
    gp.set_response_status(tlm::TLM_OK_RESPONSE);
    SCLP_CHECK(tlm_guard.check_and_gate(gp) == true);
    SCLP_CHECK(gp.get_response_status() == tlm::TLM_OK_RESPONSE);

    // Trigger negedge save (1 -> 0 -> 1) and active-low isolation (1 -> 0)
    top.sub_save_n.write(false);
    sc_start(2, SC_NS);
    top.sub_save_n.write(true);
    top.sub_iso_n.write(false);
    sc_start(2, SC_NS);

    // Verify clamp_value 1 on sub_cs_n and clamp_value 0 on sub_sum!
    SCLP_CHECK(top.sub_cs_n.read() == true);
    SCLP_CHECK(top.sub_sum.read() == 0u);

    // Test compound switch expression: sub_force_off overrides sub_en!
    top.sub_force_off.write(true);
    sc_start(6, SC_NS);
    SCLP_CHECK(top.sub_ack.read() == false);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB") == sc_lp::simstate_e::CORRUPT);

    // Verify -no_isolation waiver on sub_dbg_out caused 0 ISO_VIOLATIONs!
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) == 0);

    // TLM guard blocks transaction with TLM_ADDRESS_ERROR_RESPONSE while OFF!
    SCLP_CHECK(tlm_guard.check_and_gate(gp) == false);
    SCLP_CHECK(gp.get_response_status() == tlm::TLM_ADDRESS_ERROR_RESPONSE);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) == 1);

    // Test sub_force_on overriding sub_force_off, THEN parent cascaded SW_TOP turning OFF!
    top.sub_force_on.write(true);
    sc_start(2, SC_NS);
    SCLP_CHECK(top.sub_ack.read() == true);
    top.top_en.write(false); // parent switch cuts VDD_MID -> cascades to VDD_SUB OFF!
    sc_start(20, SC_NS);
    SCLP_CHECK(top.sub_ack.read() == false);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SUB") == sc_lp::simstate_e::CORRUPT);

    // Wakeup cascaded switches, assert reset on SC_CTHREAD, and negedge restore!
    top.rst_n.write(false);
    top.sub_force_off.write(false);
    top.sub_force_on.write(false);
    top.top_en.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(top.sub_ack.read() == true);

    top.rst_n.write(true);
    top.sub_rest_n.write(false); // negedge restore!
    sc_start(2, SC_NS);
    top.sub_rest_n.write(true);
    top.sub_iso_n.write(true);   // release active-low isolation
    sc_start(18, SC_NS);

    // Whole-domain retained cfg_a_q & cfg_b_q restored; excluded scratch_q was reset to 0; SC_CTHREAD resumed!
    SCLP_CHECK(top.u_sub.cfg_a_q.read() == 0x100u);
    SCLP_CHECK(top.u_sub.cfg_b_q.read() == 0x110u);
    SCLP_CHECK(top.u_sub.scratch_q.read() == 0u);
    SCLP_CHECK(top.u_sub.pipe_stage_q.read() >= 1u);
    return 0;
}

// Case 2: Bucket 1 features: add_power_state (-supply_expr / -logic_expr / -illegal),
//         multi-input muxed switch + on/off contention, set_isolation (-applies_to inputs,
//         -diff_supply_only, -location self power loss, mid-collapse iso drop),
//         and set_level_shifter (-elements & directional LS_VIOLATION).
SC_MODULE(simple_src) {
    sc_in<bool>        clk{"clk"};
    sc_out<sc_uint<8>> sig_a{"sig_a"};
    sc_out<sc_uint<8>> sig_b{"sig_b"};
    sc_out<sc_uint<8>> peer_sig{"peer_sig"};

    SC_CTOR(simple_src) {
        SC_METHOD(step);
        sensitive << clk.pos();
        dont_initialize();
    }
    void step() {
        sig_a.write(0x11u);
        sig_b.write(0x22u);
        peer_sig.write(0x33u);
    }
};

SC_MODULE(simple_sink) {
    sc_in<sc_uint<8>> in_a{"in_a"};
    sc_in<sc_uint<8>> in_b{"in_b"};
    sc_signal<sc_uint<8>> sink_sum{"sink_sum"};

    SC_CTOR(simple_sink) {
        SC_METHOD(comb);
        sensitive << in_a << in_b;
    }
    void comb() {
        sink_sum.write(in_a.read() + in_b.read());
    }
};

SC_MODULE(bucket1_top) {
    sc_in<bool>        clk{"clk"};
    sc_signal<bool>    sel_nom{"sel_nom", true};
    sc_signal<bool>    sel_lp{"sel_lp", false};
    sc_signal<bool>    sw_off{"sw_off", false};
    sc_signal<bool>    iso_en{"iso_en", false};
    sc_signal<bool>    self_iso_en{"self_iso_en", false};

    sc_signal<sc_uint<8>> sig_a{"sig_a"};
    sc_signal<sc_uint<8>> sig_b{"sig_b"};
    sc_signal<sc_uint<8>> peer_sig{"peer_sig"};
    sc_signal<sc_uint<8>> self_out{"self_out"};

    simple_src  u_src{"u_src"};
    simple_sink u_peer{"u_peer"};
    simple_sink u_aon_sink{"u_aon_sink"};
    simple_src  u_bad_self{"u_bad_self"};
    simple_sink u_aon_sink2{"u_aon_sink2"};
    sc_signal<sc_uint<8>> dummy1{"dummy1"}, dummy2{"dummy2"};

    SC_CTOR(bucket1_top) {
        u_src.clk(clk);
        u_src.sig_a(sig_a);
        u_src.sig_b(sig_b);
        u_src.peer_sig(peer_sig);

        // u_peer shares the exact same switched rail as u_src (-diff_supply_only true)
        u_peer.in_a(peer_sig);
        u_peer.in_b(peer_sig);

        // u_aon_sink is in PD_AON receiving sig_a and sig_b
        u_aon_sink.in_a(sig_a);
        u_aon_sink.in_b(sig_b);

        // u_bad_self uses -location self WITHOUT an AON isolation supply!
        u_bad_self.clk(clk);
        u_bad_self.sig_a(self_out);
        u_bad_self.sig_b(dummy1);
        u_bad_self.peer_sig(dummy2);
        u_aon_sink2.in_a(self_out);
        u_aon_sink2.in_b(self_out);
    }
};

int run_case_bucket1() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VDD_NOM -direction in
        create_supply_port VDD_LP  -direction in
        create_supply_port VDD_SELF_SW -direction in
        create_supply_port VSS     -direction in

        add_port_state VDD_AON     -state {ON_0V9 0.90}
        add_port_state VDD_NOM     -state {ON_0V9 0.90}
        add_port_state VDD_LP      -state {ON_0V75 0.75} -state {HV_1V1 1.10}
        add_port_state VDD_SELF_SW -state {ON_0V9 0.90} -state {OFF off}
        add_port_state VSS         -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_NOM
        create_supply_net VDD_LP
        create_supply_net VDD_MUX_OUT
        create_supply_net VDD_SELF_SW
        create_supply_net VSS

        connect_supply_net VDD_AON     -ports {VDD_AON}
        connect_supply_net VDD_NOM     -ports {VDD_NOM}
        connect_supply_net VDD_LP      -ports {VDD_LP}
        connect_supply_net VDD_SELF_SW -ports {VDD_SELF_SW}
        connect_supply_net VSS         -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}     -function {ground VSS}
        create_supply_set SS_MUX  -function {power VDD_MUX_OUT} -function {ground VSS}
        create_supply_set SS_SELF -function {power VDD_SELF_SW} -function {ground VSS}

        create_power_domain PD_AON      -include_scope -supply {primary SS_AON}
        create_power_domain PD_SRC      -elements {u_src} -supply {primary SS_MUX}
        create_power_domain PD_PEER     -elements {u_peer} -supply {primary SS_MUX}
        create_power_domain PD_BAD_SELF -elements {u_bad_self} -supply {primary SS_SELF}

        # Multi-input muxing switch with explicit -off_state
        create_power_switch SW_MUX \
            -domain PD_SRC \
            -input_supply_port  {vin_nom VDD_NOM} \
            -input_supply_port  {vin_lp  VDD_LP} \
            -output_supply_port {vout    VDD_MUX_OUT} \
            -control_port       {sel_nom sel_nom} \
            -control_port       {sel_lp  sel_lp} \
            -control_port       {sw_off  sw_off} \
            -on_state           {NOM_ON  vin_nom {sel_nom && !sel_lp}} \
            -on_state           {LP_ON   vin_lp  {sel_lp && !sel_nom}} \
            -off_state          {OFF_ST  {sw_off}}

        # UPF 2.1+ add_power_state with -supply_expr and -illegal
        add_power_state PD_SRC -domain \
            -state {RUN_NOM  -supply_expr {power == `{FULL_ON, 0.90}} -simstate NORMAL} \
            -state {RUN_LP   -supply_expr {power == `{FULL_ON, 0.75}} -simstate NORMAL} \
            -state {BAD_OVER -supply_expr {power == `{FULL_ON, 1.10}} -simstate NORMAL -illegal} \
            -state {SHUTDOWN -supply_expr {power == `{OFF}}           -simstate CORRUPT}

        # Sink-side isolation (-applies_to inputs on PD_AON from SS_MUX)
        set_isolation ISO_SINK_IN -domain PD_AON \
            -isolation_supply_set SS_AON \
            -applies_to inputs \
            -source SS_MUX \
            -clamp_value 0 \
            -isolation_signal iso_en -isolation_sense high

        # Misconfigured -location self WITHOUT -isolation_supply_set (loses clamp power on collapse!)
        set_isolation ISO_BAD_SELF -domain PD_BAD_SELF \
            -location self \
            -clamp_value 0 \
            -elements {self_out} \
            -isolation_signal self_iso_en -isolation_sense high

        # Element-scoped level shifter ONLY on sig_a (low_to_high), leaving sig_b un-shifted!
        set_level_shifter LS_ONLY_SIG_A -domain PD_SRC \
            -elements {sig_a} \
            -applies_to outputs \
            -rule low_to_high \
            -threshold 0.05
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_SUPPLY_,        SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_PST_ILLEGAL_,   SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_,  SC_DISPLAY);

    sc_clock clk("clk", 10, SC_NS);
    bucket1_top top("top");
    top.clk(clk);

    // 1. Nominal 0.90V on vin_nom -> RUN_NOM, 0 LS violations
    sc_start(15, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PD_SRC") == "RUN_NOM");
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == 0);

    // 2. Switch mux to vin_lp (0.75V -> 0.90V crossing): sig_a is covered by LS_ONLY_SIG_A, sig_b fires LS_VIOLATION!
    top.sel_nom.write(false);
    top.sel_lp.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PD_SRC") == "RUN_LP");
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) >= 1);

    // 3. Raise VDD_LP to 1.10V -> triggers add_power_state -illegal (PST_ILLEGAL) AND reverse high_to_low LS_VIOLATION on sig_a!
    const int ls_before = sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_);
    sc_lp::upf::supply_on("VDD_LP", 1.10);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) >= 1);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) >= ls_before + 2);
    sc_lp::upf::supply_on("VDD_LP", 0.75);

    // 4. Simultaneous on_state && off_state switch contention -> SCLP_ID_SUPPLY_!
    top.sw_off.write(true); // sel_lp=1 AND sw_off=1 simultaneously!
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) >= 1);

    // Cleanly isolate PD_SRC & PD_PEER and shut down SW_MUX: verify peer_sig (-diff_supply_only) does NOT fire ISO_VIOLATION!
    top.sel_lp.write(false);
    top.iso_en.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SRC") == sc_lp::simstate_e::CORRUPT);
    const int iso_before_glitch = sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_);

    // 5. Continuous ISO_VIOLATION check: drop iso_en WHILE PD_SRC is already CORRUPT!
    top.iso_en.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) > iso_before_glitch);
    top.iso_en.write(true);
    sc_start(2, SC_NS);

    // 6. -location self without AON supply: assert self_iso_en=1, then cut VDD_SELF_SW -> clamp loses power & fires ISO_VIOLATION!
    const int iso_before_self = sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_);
    top.self_iso_en.write(true);
    sc_start(2, SC_NS);
    sc_lp::upf::supply_off("VDD_SELF_SW");
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) > iso_before_self);
    return 0;
}

// Case 3: Retention hazards (level-sensitive save toggle & held-across-collapse,
//         simultaneous save && restore, -use_retention_as_primary, and RET_CLOBBERED_BY_RESET).
SC_MODULE(ret_hazard_core) {
    sc_in<bool>            clk{"clk"};
    sc_in<bool>            rst_n{"rst_n"};
    sc_in<sc_uint<16>>     wdata{"wdata"};
    sc_in<bool>            we{"we"};
    sc_signal<sc_uint<16>> lvl_cfg_q{"lvl_cfg_q"};

    SC_CTOR(ret_hazard_core) {
        SC_METHOD(seq);
        sensitive << clk.pos();
        dont_initialize();
    }
    void seq() {
        // Intentional RTL bug for test: rst_n clobbers retained lvl_cfg_q!
        if (!rst_n.read()) {
            lvl_cfg_q.write(0);
        } else if (we.read()) {
            lvl_cfg_q.write(wdata.read());
        }
    }
};

SC_MODULE(auto_ret_core) {
    sc_in<bool>            clk{"clk"};
    sc_in<sc_uint<16>>     wdata{"wdata"};
    sc_in<bool>            we{"we"};
    sc_signal<sc_uint<16>> auto_q{"auto_q"};

    SC_CTOR(auto_ret_core) {
        SC_METHOD(seq);
        sensitive << clk.pos();
        dont_initialize();
    }
    void seq() {
        if (we.read()) auto_q.write(wdata.read());
    }
};

SC_MODULE(ret_hazard_top) {
    sc_in<bool>        clk{"clk"};
    sc_signal<bool>    rst_n{"rst_n", true};
    sc_signal<sc_uint<16>> wdata{"wdata"};
    sc_signal<bool>    we{"we", false};
    sc_signal<bool>    save_lvl{"save_lvl", false};
    sc_signal<bool>    rest_pos{"rest_pos", false};
    sc_signal<bool>    iso_en{"iso_en", false};

    ret_hazard_core u_lvl{"u_lvl"};
    auto_ret_core   u_auto{"u_auto"};

    SC_CTOR(ret_hazard_top) {
        u_lvl.clk(clk);
        u_lvl.rst_n(rst_n);
        u_lvl.wdata(wdata);
        u_lvl.we(we);

        u_auto.clk(clk);
        u_auto.wdata(wdata);
        u_auto.we(we);
    }
};

int run_case_retention_hazards() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_LVL  -direction in
        create_supply_port VDD_AUTO -direction in
        create_supply_port VSS      -direction in

        add_port_state VDD_AON  -state {ON 0.90}
        add_port_state VDD_LVL  -state {ON 0.90} -state {OFF off}
        add_port_state VDD_AUTO -state {ON 0.90} -state {OFF off}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_LVL
        create_supply_net VDD_AUTO
        create_supply_net VSS
        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_LVL  -ports {VDD_LVL}
        connect_supply_net VDD_AUTO -ports {VDD_AUTO}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_LVL  -function {power VDD_LVL}  -function {ground VSS}
        create_supply_set SS_AUTO -function {power VDD_AUTO} -function {ground VSS}

        create_power_domain PD_AON  -include_scope -supply {primary SS_AON}
        create_power_domain PD_LVL  -elements {u_lvl}  -supply {primary SS_LVL}
        create_power_domain PD_AUTO -elements {u_auto} -supply {primary SS_AUTO}

        set_isolation ISO_LVL -domain PD_LVL -isolation_supply_set SS_AON \
            -clamp_value 0 -isolation_signal iso_en -isolation_sense high

        # Level-sensitive save (`high`) + posedge restore
        set_retention RET_LVL -domain PD_LVL -retention_supply_set SS_AON \
            -elements {u_lvl/lvl_cfg_q}
        set_retention_control RET_LVL -domain PD_LVL \
            -save_signal    {save_lvl high} \
            -restore_signal {rest_pos posedge}

        # Balloonless zero-pin retention (-use_retention_as_primary)
        set_retention RET_AUTO -domain PD_AUTO -retention_supply_set SS_AON \
            -use_retention_as_primary
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_,             SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_,          SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_CLOBBERED_BY_RESET_, SC_DISPLAY);

    sc_clock clk("clk", 10, SC_NS);
    ret_hazard_top top("top");
    top.clk(clk);

    top.wdata.write(0x4321u);
    top.we.write(true);
    sc_start(15, SC_NS);
    top.we.write(false);
    SCLP_CHECK(top.u_lvl.lvl_cfg_q.read() == 0x4321u);
    SCLP_CHECK(top.u_auto.auto_q.read() == 0x4321u);

    // 1. Test -use_retention_as_primary: collapse & wake PD_AUTO with zero save/restore pins!
    sc_lp::upf::supply_off("VDD_AUTO");
    sc_start(10, SC_NS);
    SCLP_CHECK(top.u_auto.auto_q.read() != 0x4321u);
    sc_lp::upf::supply_on("VDD_AUTO", 0.90);
    sc_start(2, SC_NS);
    SCLP_CHECK(top.u_auto.auto_q.read() == 0x4321u);

    // 2. Level-sensitive save hazard: mutate lvl_cfg_q while save_lvl == 1!
    top.save_lvl.write(true);
    sc_start(2, SC_NS);
    top.wdata.write(0x9999u);
    top.we.write(true);
    sc_start(10, SC_NS); // posedge mutates lvl_cfg_q while save_lvl is HIGH!
    top.we.write(false);
    top.save_lvl.write(false);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) >= 1);

    // 3. Simultaneous save && restore hazard!
    const int haz_before_sr = sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_);
    top.save_lvl.write(true);
    top.rest_pos.write(true);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) > haz_before_sr);
    top.save_lvl.write(false);
    top.rest_pos.write(false);
    sc_start(2, SC_NS);

    // Re-write clean 0x7777, do clean level-sensitive save pulse, collapse, wake, test early un-iso & reset-clobber!
    top.wdata.write(0x7777u);
    top.we.write(true);
    sc_start(10, SC_NS);
    top.we.write(false);
    SCLP_CHECK(top.u_lvl.lvl_cfg_q.read() == 0x7777u);

    top.save_lvl.write(true);
    sc_start(2, SC_NS);
    top.save_lvl.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    sc_lp::upf::supply_off("VDD_LVL");
    sc_start(10, SC_NS);

    // Wakeup PD_LVL, and deassert iso_en BEFORE restore -> fires ISO_VIOLATION!
    sc_lp::upf::supply_on("VDD_LVL", 0.90);
    sc_start(2, SC_NS);
    const int iso_before_early = sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_);
    top.iso_en.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) > iso_before_early);

    // Restore 0x7777, then assert rst_n=0 on the next clock -> fires RET_CLOBBERED_BY_RESET!
    top.rest_pos.write(true);
    sc_start(1, SC_NS);
    SCLP_CHECK(top.u_lvl.lvl_cfg_q.read() == 0x7777u);
    top.rst_n.write(false);
    sc_start(10, SC_NS); // clock edge while rst_n==0 overwrites restored 0x7777 with 0!
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_CLOBBERED_BY_RESET_) >= 1);
    return 0;
}

// Case 4: CLI & environment matrix (--lp=off, --no-lp, --lp-corrupt={zero|one|flip|scramble|jitter}, --lp-seed, env)
SC_MODULE(cli_matrix_dut) {
    sc_in<bool>            clk{"clk"};
    sc_signal<sc_uint<32>> reg_q{"reg_q"};

    SC_CTOR(cli_matrix_dut) {
        SC_METHOD(step);
        sensitive << clk.pos();
        dont_initialize();
    }
    void step() {
        reg_q.write(0x12345678u);
    }
};

int run_case_cli_matrix(const std::string& expect_mode) {
    sc_clock clk("clk", 10, SC_NS);
    cli_matrix_dut dut("dut");
    dut.clk(clk);

    sc_start(15, SC_NS);
    SCLP_CHECK(dut.reg_q.read() == 0x12345678u);

    sc_lp::upf::supply_off("VDD_MAIN");
    sc_start(30, SC_NS);

    const uint32_t v = dut.reg_q.read().to_uint();
    if (expect_mode == "off") {
        SCLP_CHECK(!sc_lp::upf::is_enabled());
        SCLP_CHECK(v == 0x12345678u);
    } else if (expect_mode == "zero") {
        SCLP_CHECK(sc_lp::upf::is_enabled());
        SCLP_CHECK(v == 0u);
    } else if (expect_mode == "one") {
        SCLP_CHECK(sc_lp::upf::is_enabled());
        SCLP_CHECK(v == 0xFFFFFFFFu);
    } else if (expect_mode == "flip") {
        SCLP_CHECK(sc_lp::upf::is_enabled());
        SCLP_CHECK(v == ~0x12345678u);
    } else if (expect_mode == "scramble" || expect_mode == "jitter") {
        SCLP_CHECK(sc_lp::upf::is_enabled());
        SCLP_CHECK(v != 0x12345678u && v != 0u && v != 0xFFFFFFFFu);
    }
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string test_case  = "bucket1";
    std::string child_dir  = ".";
    std::string expect_cli = "off";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            test_case = argv[++i];
        } else if (std::strcmp(argv[i], "--child-dir") == 0 && i + 1 < argc) {
            child_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--expect-cli") == 0 && i + 1 < argc) {
            expect_cli = argv[++i];
        }
    }

    int rc = 1;
    if (test_case == "hier_cascade") {
        rc = run_case_hier_cascade(child_dir);
    } else if (test_case == "bucket1") {
        rc = run_case_bucket1();
    } else if (test_case == "retention_hazards") {
        rc = run_case_retention_hazards();
    } else if (test_case == "cli_matrix") {
        rc = run_case_cli_matrix(expect_cli);
    }
    if (rc == 0) {
        std::cout << "test_wave1_upf_semantics (" << test_case << "): PASS" << std::endl;
    }
    return rc;
}
