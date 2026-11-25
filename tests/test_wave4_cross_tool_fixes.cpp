/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

// Regression tests for SCLP-BUG-01..03 discovered via cross-tool svcc + InFormal alignment:
//   SCLP-BUG-01: IEEE 1801 child boundary port-path resolution (`u_worker/out_a`) on
//                `set_isolation -elements/-exclude_elements`, `set_level_shifter -elements`,
//                and `set_port_attributes -ports` (when parent wire has a distinct name).
//   SCLP-BUG-02: Multi-strategy `set_isolation` logical conjunction (`ISO_A` && `ISO_Z`) so a
//                trailing active strategy never masks an un-asserted earlier strategy.
//   SCLP-BUG-03: Elaboration diagnostic (`SCLP_ID_ELABORATION_`) on unresolved UPF elements
//                or control signal paths instead of silent vacuous pass.

#include <cstdint>
#include <cstring>
#include <iostream>
#include <systemc>
#include <systemc-lp>

namespace {

SC_MODULE(gated_worker) {
    sc_core::sc_in<bool>      clk{"clk"};
    sc_core::sc_in<uint32_t>  din{"din"};
    sc_core::sc_out<uint32_t> port_out_a{"port_out_a"};
    sc_core::sc_out<uint32_t> port_out_b{"port_out_b"};

    sc_core::sc_signal<uint32_t> reg_a{"reg_a"};
    sc_core::sc_signal<uint32_t> reg_b{"reg_b"};

    SC_CTOR(gated_worker) {
        SC_METHOD(seq_p);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_p);
        sensitive << reg_a << reg_b;
    }

    void seq_p() {
        reg_a.write(din.read());
        reg_b.write(din.read() ^ 0xA5A5A5A5u);
    }

    void comb_p() {
        port_out_a.write(reg_a.read());
        port_out_b.write(reg_b.read());
    }
};

SC_MODULE(top_harness) {
    sc_core::sc_clock            clk{"clk", 10, sc_core::SC_NS};
    sc_core::sc_signal<uint32_t> din{"din"};
    // Distinct parent signal names (`parent_wire_a`, `parent_wire_b`) vs child port names
    // (`port_out_a`, `port_out_b`) so net-name fallback CANNOT accidentally match!
    sc_core::sc_signal<uint32_t> parent_wire_a{"parent_wire_a"};
    sc_core::sc_signal<uint32_t> parent_wire_b{"parent_wire_b"};
    sc_core::sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_core::sc_signal<bool>     iso_a{"iso_a", false};
    sc_core::sc_signal<bool>     iso_z{"iso_z", false};

    gated_worker u_worker{"u_worker"};

    SC_CTOR(top_harness) {
        u_worker.clk(clk);
        u_worker.din(din);
        u_worker.port_out_a(parent_wire_a);
        u_worker.port_out_b(parent_wire_b);
    }
};

int run_port_path_and_multi_iso_case() {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, sc_core::SC_LOG);
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_,  sc_core::SC_LOG);
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_ELABORATION_,   sc_core::SC_DISPLAY);

    const char* upf = R"(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90} -state {LV_0V75 0.75}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_WRK
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_WRK -function {power VDD_WRK} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_WRK}

        create_power_switch SW_WRK \
            -domain PD_WRK \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_WRK} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        # Two separate isolation strategies targeting child port paths (NOT parent wire names!)
        set_isolation ISO_A -domain PD_WRK \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {u_worker/port_out_a} \
            -isolation_signal iso_a -isolation_sense high

        set_isolation ISO_Z -domain PD_WRK \
            -isolation_supply_set SS_AON \
            -clamp_value 1 \
            -elements {u_worker/port_out_b} \
            -isolation_signal iso_z -isolation_sense high

        set_port_attributes -ports {u_worker/port_out_b} -clamp_value 1
        set_level_shifter LS_WRK -domain PD_WRK -elements {u_worker/port_out_a u_worker/port_out_b} -rule both
    )";

    top_harness top{"top"};
    if (!sc_lp::sclp_simcontext::instance().load_upf_string(upf)) {
        std::cerr << "FAIL: UPF parse failed\n";
        return 1;
    }

    top.din.write(0x12345678u);
    sc_core::sc_start(20, sc_core::SC_NS);

    // SCLP-BUG-03 check: valid IEEE 1801 port-path elements must produce ZERO elaboration warnings!
    if (sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_ELABORATION_) != 0) {
        std::cerr << "FAIL: unexpected elaboration warnings on valid port-path UPF\n";
        return 1;
    }
    if (top.parent_wire_a.read() != 0x12345678u) {
        std::cerr << "FAIL: active output mismatch\n";
        return 1;
    }

    // 1. Clean isolation of BOTH ISO_A (clamp 0) and ISO_Z (clamp 1) before power-off:
    top.iso_a.write(true);
    top.iso_z.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);

    if (top.parent_wire_a.read() != 0u || top.parent_wire_b.read() != 0xFFFFFFFFu) {
        std::cerr << "FAIL: SCLP-BUG-01 port-path isolation clamp did not take effect: a=0x"
                  << std::hex << top.parent_wire_a.read() << " b=0x" << top.parent_wire_b.read() << "\n";
        return 1;
    }
    if (sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) != 0) {
        std::cerr << "FAIL: unexpected ISO_VIOLATION during clean dual-strategy collapse\n";
        return 1;
    }

    // 2. Wake up, then test SCLP-BUG-02: assert ONLY trailing ISO_Z (`iso_z=1, iso_a=0`) and collapse!
    top.pwr_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.iso_a.write(false);
    top.iso_z.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);

    const auto viol_before = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_);
    top.pwr_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);
    const auto viol_after = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_);

    if (viol_after <= viol_before) {
        std::cerr << "FAIL: SCLP-BUG-02 multi-strategy partial isolation failed to raise ISO_VIOLATION\n";
        return 1;
    }
    return 0;
}

int run_unresolved_target_diag_case() {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_ELABORATION_,   sc_core::SC_LOG);
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, sc_core::SC_LOG);

    const char* bad_upf = R"(
        upf_version 3.1
        set_design_top top
        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON 0.90}
        add_port_state VSS     -state {GND 0.0}
        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_WRK -function {power VDD_WRK} -function {ground VSS}
        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_WRK}
        create_power_switch SW_WRK -domain PD_WRK \
            -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_WRK} \
            -control_port {en typo_pwr_en} -on_state {ON vin {en}}
        set_isolation ISO_BAD -domain PD_WRK -isolation_supply_set SS_AON \
            -clamp_value 0 -elements {u_worker/no_such_port} \
            -isolation_signal typo_iso_sig -isolation_sense high
    )";

    top_harness top{"top"};
    if (!sc_lp::sclp_simcontext::instance().load_upf_string(bad_upf)) {
        return 1;
    }
    sc_core::sc_start(10, sc_core::SC_NS);

    const auto warn_cnt = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_ELABORATION_);
    if (warn_cnt < 3) {
        std::cerr << "FAIL: SCLP-BUG-03 expected >=3 SCLP_ID_ELABORATION_ warnings, got " << warn_cnt << "\n";
        return 1;
    }
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            if (std::strcmp(argv[i + 1], "unresolved_diag") == 0) {
                return run_unresolved_target_diag_case();
            }
        }
    }
    return run_port_path_and_multi_iso_case();
}
