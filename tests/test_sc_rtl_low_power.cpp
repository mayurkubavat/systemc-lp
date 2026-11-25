#include <sclp>
#include <cassert>
#include <iostream>

using namespace sc_core;
using namespace sc_dt;

namespace {

// Pure IEEE 1666.1 / svcc-compatible SystemC RTL: ZERO LP macros inside RTL!
SC_MODULE(worker_core_rtl) {
    sc_in<bool>            clk{"clk"};
    sc_in<bool>            rst_n{"rst_n"};
    sc_in<sc_uint<16>>     cfg_wdata{"cfg_wdata"};
    sc_in<bool>            cfg_wen{"cfg_wen"};
    sc_out<sc_uint<16>>    data_out{"data_out"};
    sc_out<bool>           valid_out{"valid_out"};

    sc_signal<sc_uint<16>> cfg_reg{"cfg_reg"};
    sc_signal<sc_uint<16>> acc_reg{"acc_reg"};
    sc_signal<sc_lv<8>>    tag_lv{"tag_lv"};

    SC_CTOR(worker_core_rtl) {
        SC_METHOD(seq_logic);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_outputs);
        sensitive << cfg_reg << acc_reg;
    }

    void seq_logic() {
        if (!rst_n.read()) {
            acc_reg.write(0);
            valid_out.write(false);
            tag_lv.write("00000000");
        } else {
            if (cfg_wen.read()) {
                cfg_reg.write(cfg_wdata.read());
            }
            acc_reg.write(acc_reg.read() + 1);
            valid_out.write(true);
            tag_lv.write("11001010");
        }
    }

    void comb_outputs() {
        data_out.write(cfg_reg.read() + acc_reg.read());
    }
};

SC_MODULE(aon_top_rtl) {
    sc_in<bool>            clk{"clk"};
    sc_signal<bool>        rst_n{"rst_n"};
    sc_signal<sc_uint<16>> cfg_wdata{"cfg_wdata"};
    sc_signal<bool>        cfg_wen{"cfg_wen"};
    sc_signal<sc_uint<16>> core_data{"core_data"};
    sc_signal<bool>        core_valid{"core_valid"};

    // PMU control signals (driven from AON domain)
    sc_signal<bool>        pwr_en{"pwr_en"};
    sc_signal<bool>        pwr_ack{"pwr_ack"};
    sc_signal<bool>        iso_en{"iso_en"};
    sc_signal<bool>        ret_save{"ret_save"};
    sc_signal<bool>        ret_restore{"ret_restore"};

    worker_core_rtl        u_core{"u_core"};

    SC_CTOR(aon_top_rtl) {
        u_core.clk(clk);
        u_core.rst_n(rst_n);
        u_core.cfg_wdata(cfg_wdata);
        u_core.cfg_wen(cfg_wen);
        u_core.data_out(core_data);
        u_core.valid_out(core_valid);
    }
};

} // namespace

int sc_main(int, char*[]) {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90} -state {HV_1V2 1.20}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_CORE -function {power VDD_CORE} -function {ground VSS}

        create_power_domain PD_AON  -include_scope -supply {primary SS_AON}
        create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}

        create_power_switch SW_CORE \
            -domain PD_CORE \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_CORE} \
            -control_port       {en   pwr_en} \
            -ack_port           {ack  pwr_ack} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        add_port_state SW_CORE/vout -state {ON_0V9 0.90} -state {OFF off}

        create_pst SUBSYS_PST -supplies {VDD_AON SW_CORE/vout}
        add_pst_state RUN   -pst SUBSYS_PST -state {ON_0V9 ON_0V9}
        add_pst_state SLEEP -pst SUBSYS_PST -state {ON_0V9 OFF}

        set_isolation ISO_CORE_ZERO -domain PD_CORE \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {core_valid}
        set_isolation_control ISO_CORE_ZERO -domain PD_CORE \
            -isolation_signal iso_en -isolation_sense high

        set_isolation ISO_CORE_LATCH -domain PD_CORE \
            -isolation_supply_set SS_AON \
            -clamp_value latch \
            -elements {core_data}
        set_isolation_control ISO_CORE_LATCH -domain PD_CORE \
            -isolation_signal iso_en -isolation_sense high

        set_retention RET_CFG -domain PD_CORE \
            -retention_supply_set SS_AON \
            -elements {u_core/cfg_reg}
        set_retention_control RET_CFG -domain PD_CORE \
            -save_signal    {ret_save posedge} \
            -restore_signal {ret_restore posedge}
    )UPF";

    assert(sc_lp::upf::load_upf_string(upf));

    sc_clock clk("clk", 10, SC_NS);
    aon_top_rtl top("top");
    top.clk(clk);

    sc_trace_file* tf = sc_create_vcd_trace_file("sclp_test_wave");
    sc_lp::sclp_trace_power(tf);

    // Initialize in RUN state
    top.pwr_en.write(true);
    top.iso_en.write(false);
    top.ret_save.write(false);
    top.ret_restore.write(false);
    top.rst_n.write(false);
    sc_start(15, SC_NS);

    assert(top.pwr_ack.read() == true);
    assert(sc_lp::upf::get_active_pst_state("SUBSYS_PST") == "RUN");

    // Program cfg_reg = 0x0500 and count 3 cycles -> acc_reg = 3, core_data = 0x0503
    top.rst_n.write(true);
    top.cfg_wdata.write(0x0500);
    top.cfg_wen.write(true);
    sc_start(10, SC_NS);
    top.cfg_wen.write(false);
    sc_start(20, SC_NS);

    assert(top.u_core.cfg_reg.read() == 0x0500);
    assert(top.u_core.acc_reg.read() == 3);
    assert(top.core_data.read() == 0x0503);
    assert(top.core_valid.read() == true);
    assert(top.u_core.tag_lv.read() == sc_lv<8>("11001010"));

    // Clean Power-Down Handshake: Save -> Isolate -> Power Off
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(26, SC_NS); // Run across multiple clock edges while OFF!

    assert(top.pwr_ack.read() == false);
    assert(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    assert(sc_lp::upf::get_active_pst_state("SUBSYS_PST") == "SLEEP");
    // Isolated outputs remain cleanly clamped (0 and latched 0x0503)!
    assert(top.core_valid.read() == false);
    assert(top.core_data.read() == 0x0503);
    // Internal registers corrupted (bit-flipped on 2-state, 'X on 4-state sc_lv)!
    assert(top.u_core.cfg_reg.read() == static_cast<uint16_t>(~0x0500u));
    assert(top.u_core.acc_reg.read() == static_cast<uint16_t>(~0x0003u));
    assert(top.u_core.tag_lv.read() == sc_lv<8>("XXXXXXXX"));

    // Clean Wakeup Handshake: Power On -> Assert Reset -> Restore -> Release Isolation
    top.rst_n.write(false);
    top.pwr_en.write(true);
    sc_start(10, SC_NS); // clock edge resets non-retained acc_reg to 0!

    top.ret_restore.write(true);
    sc_start(2, SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    top.rst_n.write(true);
    sc_start(10, SC_NS); // 1 active cycle post-wakeup!

    assert(top.u_core.cfg_reg.read() == 0x0500); // Retained!
    assert(top.u_core.acc_reg.read() == 1);      // Reset to 0 + 1 cycle!
    assert(top.core_data.read() == 0x0501);
    assert(top.core_valid.read() == true);

    // Negative Hazard Checks (counted via sc_report_handler)
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_,    SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_PST_ILLEGAL_,   SC_DISPLAY);

    // Trigger missing-isolation power collapse + illegal save while OFF!
    top.pwr_en.write(false); // iso_en is still false!
    sc_start(2, SC_NS);
    assert(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) >= 1);

    top.ret_save.write(true); // save while OFF!
    sc_start(2, SC_NS);
    assert(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) >= 1);

    // Trigger illegal PST voltage state (HV_1V2 not in SUBSYS_PST)
    sc_lp::upf::supply_on("VDD_AON", 1.20);
    sc_start(10, SC_NS);
    assert(sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) >= 1);

    sc_close_vcd_trace_file(tf);
    std::cout << "test_sc_rtl_low_power: PASS" << std::endl;
    return 0;
}
