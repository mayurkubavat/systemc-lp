/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_verilator_sv_upf_ls_inrush.cpp -- Wave 2b Verilator --sc SV+UPF DPI
  level-shifter and staggered inrush-limit co-simulation suite.

  Closes the 5 remaining M5_IEEE1801_Upf31 corners under boundary = 2
  (`sv_sc_verilator_dpi`):
    1. set_level_shifter across switchable_to_always_on (SV PD_SV_CORE0/1 -> SC PD_AON)
    2. set_level_shifter across always_on_to_switchable (SC PD_AON -> SV PD_SV_CORE0/1)
    3. set_level_shifter across switchable_to_switchable (SV PD_SV_CORE0 <-> SV PD_SV_CORE1)
    4. set_level_shifter voltage-mismatch detection via SV DPI `import UPF::*; supply_on(...)`
       on both SystemC boundary ports and Verilator external_var_ops boundary signals
    5. inrush_or_voltage_mismatch staggered power-switch wakeup vs concurrent ramp
       violation (`set_inrush_limit 1 -supply VDD_MAIN`) across Verilated SV domains

 *****************************************************************************/

#include <systemc-lp>
#include "Vsv_ls_tile_sclp_bind.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

#define SCLP_CHECK(cond)                                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "     \
                      << #cond << std::endl;                                           \
            return 1;                                                                  \
        }                                                                              \
    } while (false)

using namespace sc_core;

namespace {

SC_MODULE(sc_aon_host) {
    sc_in<uint32_t>  from_c0_i{"from_c0_i"};
    sc_in<uint32_t>  from_c1_i{"from_c1_i"};
    sc_out<uint32_t> to_c0_o{"to_c0_o"};
    sc_out<uint32_t> to_c1_o{"to_c1_o"};

    sc_signal<uint32_t> tx_c0_q{"tx_c0_q", 0x1000u};
    sc_signal<uint32_t> tx_c1_q{"tx_c1_q", 0x2000u};
    sc_signal<uint32_t> rx_xor_q{"rx_xor_q", 0u};

    SC_CTOR(sc_aon_host) {
        SC_METHOD(drive_proc);
        sensitive << tx_c0_q << tx_c1_q << from_c0_i << from_c1_i;
    }

    void drive_proc() {
        to_c0_o.write(tx_c0_q.read());
        to_c1_o.write(tx_c1_q.read());
        rx_xor_q.write(from_c0_i.read() ^ from_c1_i.read());
    }
};

SC_MODULE(sv_ls_inrush_top) {
    sc_in<bool>         clk{"clk"};
    sc_signal<bool>     rst_n{"rst_n", false};

    sc_signal<bool>     chain_mode{"chain_mode", true};
    sc_signal<bool>     pmu_wake{"pmu_wake", false};
    sc_signal<bool>     manual_c0_en{"manual_c0_en", false};
    sc_signal<bool>     manual_c1_en{"manual_c1_en", false};

    sc_signal<bool>     c0_pwr_en{"c0_pwr_en", false};
    sc_signal<bool>     c1_pwr_en{"c1_pwr_en", false};
    sc_signal<bool>     c0_pwr_ack{"c0_pwr_ack", false};
    sc_signal<bool>     c1_pwr_ack{"c1_pwr_ack", false};
    sc_signal<bool>     c0_lv_sel{"c0_lv_sel", false};
    sc_signal<bool>     c1_hv_sel{"c1_hv_sel", false};
    sc_signal<bool>     iso_en{"iso_en", true};

    sc_signal<uint32_t> c0_volt_cmd{"c0_volt_cmd", 0u};
    sc_signal<uint32_t> c1_volt_cmd{"c1_volt_cmd", 0u};

    sc_signal<uint32_t> aon_to_c0_sig{"aon_to_c0_sig", 0u};
    sc_signal<uint32_t> aon_to_c1_sig{"aon_to_c1_sig", 0u};
    sc_signal<uint32_t> c0_to_aon_sig{"c0_to_aon_sig", 0u};
    sc_signal<uint32_t> c1_to_aon_sig{"c1_to_aon_sig", 0u};
    sc_signal<uint32_t> c0_to_c1_sig{"c0_to_c1_sig", 0u};
    sc_signal<uint32_t> c1_to_c0_sig{"c1_to_c0_sig", 0u};

    // Deliberately declare u_sv_core1 before u_sv_core0 to verify declaration-order
    // independence of switchable_to_switchable boundary attribution!
    sc_aon_host u_sc_aon{"u_sc_aon"};
    Vsv_ls_tile u_sv_core1{"u_sv_core1"};
    Vsv_ls_tile u_sv_core0{"u_sv_core0"};

    SC_CTOR(sv_ls_inrush_top) {
        u_sc_aon.from_c0_i(c0_to_aon_sig);
        u_sc_aon.from_c1_i(c1_to_aon_sig);
        u_sc_aon.to_c0_o(aon_to_c0_sig);
        u_sc_aon.to_c1_o(aon_to_c1_sig);

        u_sv_core0.clk(clk);
        u_sv_core0.rst_n(rst_n);
        u_sv_core0.aon_din(aon_to_c0_sig);
        u_sv_core0.peer_din(c1_to_c0_sig);
        u_sv_core0.dpi_volt_cmd(c0_volt_cmd);
        u_sv_core0.to_aon_dout(c0_to_aon_sig);
        u_sv_core0.to_peer_dout(c0_to_c1_sig);

        u_sv_core1.clk(clk);
        u_sv_core1.rst_n(rst_n);
        u_sv_core1.aon_din(aon_to_c1_sig);
        u_sv_core1.peer_din(c0_to_c1_sig);
        u_sv_core1.dpi_volt_cmd(c1_volt_cmd);
        u_sv_core1.to_aon_dout(c1_to_aon_sig);
        u_sv_core1.to_peer_dout(c1_to_c0_sig);

        SC_METHOD(pmu_seq);
        sensitive << chain_mode << pmu_wake << manual_c0_en << manual_c1_en << c0_pwr_ack;
    }

    void pmu_seq() {
        if (chain_mode.read()) {
            // Staggered hardware daisy-chain: pmu_wake -> SW_CORE0 -> c0_pwr_ack -> SW_CORE1
            c0_pwr_en.write(pmu_wake.read());
            c1_pwr_en.write(pmu_wake.read() && c0_pwr_ack.read());
        } else {
            c0_pwr_en.write(manual_c0_en.read());
            c1_pwr_en.write(manual_c1_en.read());
        }
    }
};

} // namespace

int sc_main(int argc, char* argv[]) {
    Verilated::commandArgs(argc, argv);

    std::string upf_path = "sv_ls_inrush.upf";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--test-upf") == 0 && i + 1 < argc) {
            upf_path = argv[++i];
        }
    }

    sc_clock         clk{"clk", 10, SC_NS};
    sv_ls_inrush_top top{"top"};
    top.clk(clk);

    // Multi-instance Verilator auto-binding (verifies hierarchical dut.name() prefixing)
    sc_lp::sclp_bind_verilated(top.u_sv_core0);
    sc_lp::sclp_bind_verilated(top.u_sv_core1);

    // Also register an internal Verilator cross-domain variable (PD_SV_CORE0 -> PD_AON)
    // to verify runtime level-shifter enforcement on external_var_ops!
    sc_lp::sclp_register_verilator_var(
        "top.u_sv_core0.internal_cross_q",
        top.u_sv_core0.rootp->sv_ls_tile__DOT__internal_cross_q,
        16u,
        true,
        "PD_AON");

    SCLP_CHECK(sc_lp::upf::load_upf(upf_path));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_, SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_SUPPLY_,       SC_DISPLAY);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_PST_ILLEGAL_,  SC_DISPLAY);

    // ------------------------------------------------------------------------
    // Phase 1: Time-zero static lint clean + Staggered daisy-chained wakeup
    // ------------------------------------------------------------------------
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_lp::upf::last_lint_count() == 0);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_LS_PST") == "ALL_OFF");
    SCLP_CHECK(!top.c0_pwr_ack.read() && !top.c1_pwr_ack.read());

    // Trigger staggered wakeup at t=10ns: SW_CORE0 ramps [10ns, 30ns), then SW_CORE1 ramps [30ns, 50ns)
    top.pmu_wake.write(true);
    sc_start(10, SC_NS); // t=20ns: SW_CORE0 mid-ramp, SW_CORE1 still OFF
    SCLP_CHECK(!top.c0_pwr_ack.read() && !top.c1_pwr_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    sc_start(15, SC_NS); // t=35ns: SW_CORE0 acked, SW_CORE1 mid-ramp
    SCLP_CHECK(top.c0_pwr_ack.read() && !top.c1_pwr_ack.read());
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    sc_start(20, SC_NS); // t=55ns: both SV domains ON cleanly with 0 inrush violations!
    SCLP_CHECK(top.c0_pwr_ack.read() && top.c1_pwr_ack.read());
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_LS_PST") == "BOTH_NOM");
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    // Release isolation & reset, verify active SV<->SC dataflow across both Verilated tiles
    top.iso_en.write(false);
    top.rst_n.write(true);
    sc_start(20, SC_NS);
    SCLP_CHECK(top.c0_to_aon_sig.read() == 0x1001u);
    SCLP_CHECK(top.c1_to_aon_sig.read() == 0x2001u);
    SCLP_CHECK(top.c0_to_c1_sig.read()  == (0x1001u ^ 0x00F0u));
    SCLP_CHECK(top.c1_to_c0_sig.read()  == (0x2001u ^ 0x00F0u));
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == 0);

    // ------------------------------------------------------------------------
    // Phase 2: DVFS Split (PD_AON=0.90V, PD_SV_CORE0=0.75V, PD_SV_CORE1=1.05V)
    //          Exercises switchable_to_always_on, always_on_to_switchable, and
    //          switchable_to_switchable with properly directional level shifters
    // ------------------------------------------------------------------------
    top.c0_lv_sel.write(true);
    top.c1_hv_sel.write(true);
    sc_start(20, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_LS_PST") == "DVFS_SPLIT");
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == 0);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) == 0);

    // ------------------------------------------------------------------------
    // Phase 3: Inject voltage mismatch from SV via `import UPF::*; supply_on("VDD_LV", 1.15)`
    //          PD_SV_CORE0 jumps to 1.15V (> PD_AON 0.90V and > PD_SV_CORE1 1.05V),
    //          reversing voltage polarity across ALL 3 crossing directions + ext_var!
    // ------------------------------------------------------------------------
    const int ls_before = sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_);
    top.c0_volt_cmd.write(2u); // SV DPI: supply_on("VDD_LV", 1.15)
    sc_start(20, SC_NS);
    const int ls_after_mismatch = sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_);
    // Must fire on: c0_to_aon (sw->aon), aon_to_c0 (aon->sw), c0_to_c1 & c1_to_c0 (sw<->sw),
    // and external Verilator var top.u_sv_core0.internal_cross_q -> >= 5 distinct violations!
    SCLP_CHECK(ls_after_mismatch >= ls_before + 5);

    // Recover VDD_LV back to 0.75V via SV DPI call -> no further LS violations!
    top.c0_volt_cmd.write(1u); // SV DPI: supply_on("VDD_LV", 0.75)
    sc_start(20, SC_NS);
    top.c0_volt_cmd.write(0u);
    sc_start(10, SC_NS);
    const int ls_after_recover = sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_);
    sc_start(20, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == ls_after_recover);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_LS_PST") == "DVFS_SPLIT");

    // ------------------------------------------------------------------------
    // Phase 4: Collapse both SV domains (verifying independent multi-instance
    //          Verilator corruption), then violate `set_inrush_limit 1`!
    // ------------------------------------------------------------------------
    top.iso_en.write(true);
    sc_start(5, SC_NS);
    top.c0_lv_sel.write(false);
    top.c1_hv_sel.write(false);
    top.pmu_wake.write(false);
    top.chain_mode.write(false);
    sc_start(20, SC_NS);

    SCLP_CHECK(!top.c0_pwr_ack.read() && !top.c1_pwr_ack.read());
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SV_CORE0") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_SV_CORE1") == sc_lp::simstate_e::CORRUPT);
    // Both Verilated tile instances corrupted independently via multi-instance binding!
    SCLP_CHECK(top.u_sv_core0.rootp->sv_ls_tile__DOT__state_q != 0x1001u);
    SCLP_CHECK(top.u_sv_core1.rootp->sv_ls_tile__DOT__state_q != 0x2001u);
    SCLP_CHECK(top.c0_to_aon_sig.read() == 0u);
    SCLP_CHECK(top.c1_to_aon_sig.read() == 0u);

    // Overlap SW_CORE0 and SW_CORE1 ramp windows on shared VDD_MAIN -> INRUSH ERROR!
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);
    top.manual_c0_en.write(true);
    sc_start(10, SC_NS); // SW_CORE0 is halfway through its 20ns ramp
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 0);

    top.manual_c1_en.write(true); // Turn on SW_CORE1 concurrently -> violates set_inrush_limit 1!
    sc_start(5, SC_NS);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_SUPPLY_) == 1);

    std::cout << "test_verilator_sv_upf_ls_inrush: PASS" << std::endl;
    return 0;
}
