#ifdef SCLP_TEST_WITH_FC4SC
#include <fc4sc.hpp>
#include <fc4sc_sva.hpp>
#endif
#include <systemc-lp>

#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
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

// Case 1: Dual-rail SRAM write-disturb + 4-mode simstate (CORRUPT_ON_ACTIVITY & CORRUPT_STATE_ON_CHANGE)
SC_MODULE(activity_drowsy_core) {
    sc_in<bool>            clk{"clk"};
    sc_in<bool>            clk_en{"clk_en"};
    sc_in<sc_uint<16>>     ext_in{"ext_in"};
    sc_out<sc_uint<16>>    comb_out{"comb_out"};

    sc_signal<sc_uint<16>> seq_q{"seq_q"};
    sc_signal<sc_uint<16>> comb_wire{"comb_wire"};
    std::array<uint32_t, 32> sram_words{};

    SC_CTOR(activity_drowsy_core) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_proc);
        sensitive << ext_in << seq_q;
    }

    void seq_proc() {
        if (clk_en.read()) {
            seq_q.write(seq_q.read() + 0x11u);
        }
    }

    void comb_proc() {
        const sc_uint<16> v = ext_in.read() ^ 0x0F0Fu;
        comb_wire.write(v);
        comb_out.write(v);
    }
};

SC_MODULE(simstate_top) {
    sc_in<bool>            clk{"clk"};
    sc_signal<bool>        clk_en{"clk_en", true};
    sc_signal<sc_uint<16>> ext_in{"ext_in", 0x1111u};
    sc_signal<sc_uint<16>> comb_out{"comb_out"};

    activity_drowsy_core u_act{"u_act"};
    activity_drowsy_core u_drowsy{"u_drowsy"};
    sc_signal<sc_uint<16>> drowsy_out{"drowsy_out"};

    SC_CTOR(simstate_top) {
        u_act.clk(clk);
        u_act.clk_en(clk_en);
        u_act.ext_in(ext_in);
        u_act.comb_out(comb_out);

        u_drowsy.clk(clk);
        u_drowsy.clk_en(clk_en);
        u_drowsy.ext_in(ext_in);
        u_drowsy.comb_out(drowsy_out);
    }
};

int run_case_sram_and_simstates() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON    -direction in
        create_supply_port VDD_ACT    -direction in
        create_supply_port VDD_DROWSY -direction in
        create_supply_port VDDM_SRAM  -direction in
        create_supply_port VSS        -direction in

        add_port_state VDD_AON    -state {ON 0.90}
        add_port_state VDD_ACT    -state {ON 0.90} -state {ACT_LP partial 0.55}
        add_port_state VDD_DROWSY -state {ON 0.90} -state {RET_LP partial 0.60}
        add_port_state VDDM_SRAM  -state {ON 0.90} -state {OFF off}
        add_port_state VSS        -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_ACT
        create_supply_net VDD_DROWSY
        create_supply_net VDDM_SRAM
        create_supply_net VSS

        connect_supply_net VDD_AON    -ports {VDD_AON}
        connect_supply_net VDD_ACT    -ports {VDD_ACT}
        connect_supply_net VDD_DROWSY -ports {VDD_DROWSY}
        connect_supply_net VDDM_SRAM  -ports {VDDM_SRAM}
        connect_supply_net VSS        -ports {VSS}

        create_supply_set SS_AON    -function {power VDD_AON}    -function {ground VSS}
        create_supply_set SS_ACT    -function {power VDD_ACT}    -function {ground VSS}
        create_supply_set SS_DROWSY -function {power VDD_DROWSY} -function {ground VSS}
        create_supply_set SS_SRAM   -function {power VDDM_SRAM}  -function {ground VSS}

        create_power_domain PD_AON    -include_scope -supply {primary SS_AON}
        create_power_domain PD_ACT    -elements {u_act}    -supply {primary SS_ACT}
        create_power_domain PD_DROWSY -elements {u_drowsy} -supply {primary SS_DROWSY}

        add_power_state PD_ACT -domain \
            -state {RUN      -supply_expr {power == `{FULL_ON, 0.90}}    -simstate NORMAL} \
            -state {ACT_HOLD -supply_expr {power == `{PARTIAL_ON, 0.55}} -simstate CORRUPT_ON_ACTIVITY}

        add_power_state PD_DROWSY -domain \
            -state {RUN    -supply_expr {power == `{FULL_ON, 0.90}}    -simstate NORMAL} \
            -state {DROWSE -supply_expr {power == `{PARTIAL_ON, 0.60}} -simstate CORRUPT_STATE_ON_CHANGE}

        set_isolation WAIVE_ACT    -domain PD_ACT    -no_isolation -applies_to outputs
        set_isolation WAIVE_DROWSY -domain PD_DROWSY -no_isolation -applies_to outputs

        set_retention RET_SRAM -domain PD_ACT -retention_supply_set SS_SRAM \
            -elements {u_act/sram_words} -use_retention_as_primary
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::SEEDED_SCRAMBLE, 0x99887766ULL);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_DISPLAY);

    sc_clock clk("clk", 10, SC_NS);
    simstate_top top("top");
    top.clk(clk);

    sc_lp::sclp_register_sram_array("top.u_act.sram_words", top.u_act.sram_words, 32u, "PD_ACT", "VDDM_SRAM");

    for (size_t i = 0; i < 32; ++i) top.u_act.sram_words[i] = 0xCAFE0000u + static_cast<uint32_t>(i);
    sc_start(25, SC_NS);

    const uint16_t saved_drowsy_seq  = top.u_drowsy.seq_q.read().to_uint();
    const uint16_t initial_comb_wire = top.u_act.comb_wire.read().to_uint();
    SCLP_CHECK(saved_drowsy_seq == 0x33u);
    SCLP_CHECK(initial_comb_wire == (0x1111u ^ 0x0F0Fu));

    // 1. Gate clock (clk_en=0) and enter CORRUPT_ON_ACTIVITY (PD_ACT) & CORRUPT_STATE_ON_CHANGE (PD_DROWSY)!
    top.clk_en.write(false);
    sc_lp::upf::supply_partial_on("VDD_ACT", 0.55);
    sc_lp::upf::supply_partial_on("VDD_DROWSY", 0.60);
    sc_start(20, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_ACT") == sc_lp::simstate_e::CORRUPT_ON_ACTIVITY);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_DROWSY") == sc_lp::simstate_e::CORRUPT_STATE_ON_CHANGE);

    // In CORRUPT_ON_ACTIVITY: sequential seq_q corrupted immediately, combinational comb_wire HELD!
    SCLP_CHECK(top.u_act.seq_q.read().to_uint() != 0x33u);
    SCLP_CHECK(top.u_act.comb_wire.read().to_uint() == initial_comb_wire);

    // In CORRUPT_STATE_ON_CHANGE: idle seq_q HELD intact!
    SCLP_CHECK(top.u_drowsy.seq_q.read().to_uint() == saved_drowsy_seq);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);

    // Dual-rail SRAM preserved all 32 words while PD_ACT periphery is non-NORMAL!
    SCLP_CHECK(top.u_act.sram_words[7] == 0xCAFE0007u);

    // 2. Toggle domain input ext_in -> triggers activity in PD_ACT, corrupting comb_wire!
    top.ext_in.write(0x2222u);
    sc_start(10, SC_NS);
    SCLP_CHECK(top.u_act.comb_wire.read().to_uint() != initial_comb_wire);
    SCLP_CHECK(top.u_act.comb_wire.read().to_uint() != (0x2222u ^ 0x0F0Fu));

    // 3. Illegally enable clock (clk_en=1) while PD_DROWSY is in CORRUPT_STATE_ON_CHANGE -> corrupts seq_q & fires RET_HAZARD!
    top.clk_en.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) >= 1);
    SCLP_CHECK(top.u_drowsy.seq_q.read().to_uint() != saved_drowsy_seq);
    SCLP_CHECK(top.u_drowsy.seq_q.read().to_uint() != (saved_drowsy_seq + 0x11u));

    // 4. Write-disturb SRAM word[5] while PD_ACT periphery is non-NORMAL -> scrambles word[5] & fires RET_HAZARD!
    const int haz_before_sram = sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_);
    top.u_act.sram_words[5] = 0xDEAD1234u;
    sc_lp::upf::supply_on("VDD_ACT", 0.90);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) > haz_before_sram);
    SCLP_CHECK(top.u_act.sram_words[5] != 0xDEAD1234u && top.u_act.sram_words[5] != 0xCAFE0005u);
    SCLP_CHECK(top.u_act.sram_words[7] == 0xCAFE0007u); // undisturbed words intact!

    // 5. Cut VDDM_SRAM array supply -> scrambles all 32 words!
    sc_lp::upf::supply_off("VDDM_SRAM");
    sc_start(2, SC_NS);
    SCLP_CHECK(top.u_act.sram_words[7] != 0xCAFE0007u);
    return 0;
}

// Case 2: Supply -resolve (one_hot & parallel), switch -ack_delay, multi-driver Z-clamp bus,
//         set_port_attributes, and auto-synthesized FC4SC SVA + UCIS export!
SC_MODULE(tristate_driver_mod) {
    sc_in<bool>        clk{"clk"};
    sc_in<sc_lv<8>>    drive_val{"drive_val"};
    sc_inout_rv<8>     shared_bus{"shared_bus"};

    SC_CTOR(tristate_driver_mod) {
        SC_METHOD(drive_proc);
        sensitive << clk.pos() << drive_val;
    }
    void drive_proc() {
        shared_bus.write(drive_val.read());
    }
};

SC_MODULE(wave3_bus_top) {
    sc_in<bool>        clk{"clk"};
    sc_signal<bool>    sw1_en{"sw1_en", true};
    sc_signal<bool>    sw2_en{"sw2_en", false};
    sc_signal<bool>    par1_en{"par1_en", true};
    sc_signal<bool>    par2_en{"par2_en", true};
    sc_signal<bool>    dly_en{"dly_en", true};
    sc_signal<bool>    dly_ack{"dly_ack", true};
    sc_signal<bool>    iso_a{"iso_a", false};
    sc_signal<bool>    ret_save{"ret_save", false};
    sc_signal<bool>    ret_rest{"ret_rest", false};

    sc_signal<sc_lv<8>> val_a{"val_a"};
    sc_signal<sc_lv<8>> val_b{"val_b"};
    sc_signal_rv<8>     shared_bus{"shared_bus"};

    tristate_driver_mod u_drv_a{"u_drv_a"}; // gated PD_DRV_A
    tristate_driver_mod u_drv_b{"u_drv_b"}; // always-on PD_AON

    SC_CTOR(wave3_bus_top) {
        u_drv_a.clk(clk);
        u_drv_a.drive_val(val_a);
        u_drv_a.shared_bus(shared_bus);

        u_drv_b.clk(clk);
        u_drv_b.drive_val(val_b);
        u_drv_b.shared_bus(shared_bus);
    }
};

int run_case_resolve_ackdelay_zclamp_sva() {
    const char* upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_PAR2 -direction in
        create_supply_port VSS      -direction in
        add_port_state VDD_AON  -state {ON_0V9 0.90}
        add_port_state VDD_PAR2 -state {ON_0V9 0.90} -state {HV_1V1 1.10}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_PAR2
        create_supply_net VDD_ONEHOT -resolve one_hot
        create_supply_net VDD_PAR    -resolve parallel
        create_supply_net VDD_DRV_A
        create_supply_net VSS

        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_PAR2 -ports {VDD_PAR2}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON   -function {power VDD_AON}    -function {ground VSS}
        create_supply_set SS_OH    -function {power VDD_ONEHOT} -function {ground VSS}
        create_supply_set SS_PAR   -function {power VDD_PAR}    -function {ground VSS}
        create_supply_set SS_DRV_A -function {power VDD_DRV_A}  -function {ground VSS}

        create_power_domain PD_AON   -include_scope -supply {primary SS_AON}
        create_power_domain PD_OH    -supply {primary SS_OH}
        create_power_domain PD_PAR   -supply {primary SS_PAR}
        create_power_domain PD_DRV_A -elements {u_drv_a} -supply {primary SS_DRV_A}

        # Two switches driving one_hot VDD_ONEHOT
        create_power_switch SW_OH1 -domain PD_OH \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_ONEHOT} \
            -control_port {en sw1_en} -on_state {ON vin {en}}
        create_power_switch SW_OH2 -domain PD_OH \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_ONEHOT} \
            -control_port {en sw2_en} -on_state {ON vin {en}}

        # Two switches driving parallel VDD_PAR
        create_power_switch SW_PAR1 -domain PD_PAR \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_PAR} \
            -control_port {en par1_en} -on_state {ON vin {en}}
        create_power_switch SW_PAR2 -domain PD_PAR \
            -input_supply_port {vin VDD_PAR2} -output_supply_port {vout VDD_PAR} \
            -control_port {en par2_en} -on_state {ON vin {en}}

        # Switch with 25ns analog ramp -ack_delay!
        create_power_switch SW_DRV_A -domain PD_DRV_A \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_DRV_A} \
            -control_port       {en   dly_en} \
            -ack_port           {ack  dly_ack} \
            -ack_delay          {ack  25ns} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}
        add_port_state SW_DRV_A/vout -state {ON_0V9 0.90} -state {OFF off}

        create_pst BUS_PST -supplies {VDD_AON SW_DRV_A/vout}
        add_pst_state ALL_ON  -pst BUS_PST -state {ON_0V9 ON_0V9}
        add_pst_state DRV_OFF -pst BUS_PST -state {ON_0V9 OFF}

        # Tri-state Z-clamp via set_port_attributes + set_isolation!
        set_isolation ISO_DRV_A -domain PD_DRV_A \
            -isolation_supply_set SS_AON \
            -clamp_value Z \
            -elements {shared_bus} \
            -isolation_signal iso_a -isolation_sense high
        set_port_attributes -ports {shared_bus} -clamp_value Z -is_isolated true

        set_retention RET_DRV_A -domain PD_DRV_A -retention_supply_set SS_AON
        set_retention_control RET_DRV_A -domain PD_DRV_A \
            -save_signal {ret_save posedge} -restore_signal {ret_rest posedge}
    )UPF";

    SCLP_CHECK(sc_lp::upf::load_upf_string(upf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_SUPPLY_,        SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_DISPLAY);

    sc_clock clk("clk", 10, SC_NS);
    wave3_bus_top top("top");
    top.clk(clk);

    // Initially u_drv_a drives "00110011", u_drv_b drives "ZZZZZZZZ"
    top.val_a.write(sc_lv<8>("00110011"));
    top.val_b.write(sc_lv<8>("ZZZZZZZZ"));
    sc_start(15, SC_NS);

#ifdef SCLP_TEST_WITH_FC4SC
    SCLP_CHECK(sc_lp::bridge::sclp_fc4sc_manager::instance().auto_sva_count() >= 3);
#endif
    SCLP_CHECK(top.shared_bus.read() == sc_lv<8>("00110011"));
    SCLP_CHECK(top.dly_ack.read() == true);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // 1. Test one_hot contention: turn sw2_en=1 while sw1_en=1 -> VDD_ONEHOT UNDETERMINED + SCLP_ID_SUPPLY_!
    top.sw2_en.write(true);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_ONEHOT").state == sc_lp::supply_state_e::UNDETERMINED);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 1);
    top.sw2_en.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_ONEHOT").state == sc_lp::supply_state_e::FULL_ON);

    // 2. Test parallel voltage mismatch short: par1_en=1 (0.9V) & par2_en=1 (raise VDD_PAR2 to 1.1V) -> SCLP_ID_SUPPLY_!
    sc_lp::upf::supply_on("VDD_PAR2", 1.10);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_PAR").state == sc_lp::supply_state_e::UNDETERMINED);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 2);
    sc_lp::upf::supply_on("VDD_PAR2", 0.90);
    sc_start(2, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_supply_value("VDD_PAR").state == sc_lp::supply_state_e::FULL_ON);

    // 3. Save, isolate u_drv_a to high-Z ('Z'), and power down PD_DRV_A while u_drv_b drives "10100101"!
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_a.write(true);
    top.val_b.write(sc_lv<8>("10100101"));
    sc_start(5, SC_NS);
    top.dly_en.write(false);
    sc_start(15, SC_NS);

    SCLP_CHECK(top.dly_ack.read() == false);
    // Because u_drv_a's driver is clamped to 'Z', u_drv_b's "10100101" resolves cleanly with ZERO 'X' contention!
    SCLP_CHECK(top.shared_bus.read() == sc_lv<8>("10100101"));

    // Drop iso_a while PD_DRV_A is OFF -> u_drv_a's driver goes 'X', corrupting the shared bus to "XXXXXXXX"!
    top.iso_a.write(false);
    sc_start(2, SC_NS);
    SCLP_CHECK(top.shared_bus.read() == sc_lv<8>("XXXXXXXX"));
    top.iso_a.write(true);
    sc_start(2, SC_NS);
    SCLP_CHECK(top.shared_bus.read() == sc_lv<8>("10100101"));

    // 4. Test 25ns -ack_delay on wakeup: turn dly_en=1, check ack==false at +10ns, ack==true at +25ns!
    top.dly_en.write(true);
    sc_start(10, SC_NS);
    SCLP_CHECK(top.dly_ack.read() == false); // still ramping!
    sc_start(20, SC_NS);
    SCLP_CHECK(top.dly_ack.read() == true);  // 25ns elapsed -> ack asserted!

    top.ret_rest.write(true);
    sc_start(2, SC_NS);
    top.ret_rest.write(false);
    top.val_b.write(sc_lv<8>("ZZZZZZZZ"));
    top.iso_a.write(false);
    sc_start(10, SC_NS);
    SCLP_CHECK(top.shared_bus.read() == sc_lv<8>("00110011"));

    sc_stop();
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string test_case = "sram_and_simstates";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            test_case = argv[++i];
        }
    }

    int rc = 1;
    if (test_case == "sram_and_simstates") {
        rc = run_case_sram_and_simstates();
    } else if (test_case == "resolve_ackdelay_zclamp_sva") {
        rc = run_case_resolve_ackdelay_zclamp_sva();
    }
    if (rc == 0) {
        std::cout << "test_wave3_sram_simstate_sva (" << test_case << "): PASS" << std::endl;
    }
    return rc;
}
