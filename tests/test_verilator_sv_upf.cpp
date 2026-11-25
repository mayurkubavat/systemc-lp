#include <systemc-lp>
#include "Vsv_subsys_dut_sclp_bind.h"

#include <cstring>
#include <iostream>
#include <set>
#include <string>

#define SCLP_CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            return 1; \
        } \
    } while (false)

using namespace sc_core;

int sc_main(int argc, char* argv[]) {
    Verilated::commandArgs(argc, argv);

    std::string upf_path = "sv_subsys.upf";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--test-upf") == 0 && i + 1 < argc) {
            upf_path = argv[++i];
        }
    }

    sc_clock            clk("clk", 10, SC_NS);
    sc_signal<bool>     rst_n{"rst_n", false};
    sc_signal<uint32_t> pmu_cmd{"pmu_cmd", 0x11u};
    sc_signal<bool>     pmu_cmd_valid{"pmu_cmd_valid", false};
    sc_signal<bool>     sv_dpi_dvfs_low{"sv_dpi_dvfs_low", false};
    sc_signal<bool>     cfg_we{"cfg_we", false};
    sc_signal<bool>     sram_we{"sram_we", false};
    sc_signal<uint32_t> sram_addr{"sram_addr", 0u};
    sc_signal<uint32_t> wdata{"wdata", 0u};
    sc_signal<uint32_t> core_dout_sig{"core_dout_sig"};
    sc_signal<bool>     core_valid_sig{"core_valid_sig"};
    sc_signal<bool>     pwr_ack_mon{"pwr_ack_mon"};

    Vsv_subsys_dut dut("sv_subsys_dut");
    dut.clk(clk);
    dut.rst_n(rst_n);
    dut.pmu_cmd(pmu_cmd);
    dut.pmu_cmd_valid(pmu_cmd_valid);
    dut.sv_dpi_dvfs_low(sv_dpi_dvfs_low);
    dut.cfg_we(cfg_we);
    dut.sram_we(sram_we);
    dut.sram_addr(sram_addr);
    dut.wdata(wdata);
    dut.core_dout(core_dout_sig);
    dut.core_valid(core_valid_sig);
    dut.pwr_ack_mon(pwr_ack_mon);

    // Zero-touch auto-generated Verilator rootp registration (flops + VlUnpacked SRAM + 1-bit PMU nets)!
    sc_lp::sclp_bind_verilated(dut);
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::CORRUPT_JITTER, 0xCAFE1234ULL);
    SCLP_CHECK(sc_lp::upf::load_upf(upf_path));

    // 1. Reset & active programming
    sc_start(15, SC_NS);
    rst_n.write(true);
    cfg_we.write(true);
    sram_we.write(true);
    sram_addr.write(3u);
    wdata.write(0x1234u);
    sc_start(10, SC_NS);
    cfg_we.write(false);
    sram_we.write(false);
    sc_start(20, SC_NS);

    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__cfg_alpha_q == 0x1234u);
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__cfg_beta_q == (0x1234u ^ 0x00FFu));
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__sram_mem[3] == 0xA5001234u);
    SCLP_CHECK(core_valid_sig.read() == true);

    // 2. Test SystemVerilog `import UPF::*; supply_on("VDD_AON", 0.75)` DPI-C call!
    sv_dpi_dvfs_low.write(true);
    sc_start(20, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_PST") == "RUN_DVFS");
    sv_dpi_dvfs_low.write(false);
    sc_start(20, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_PST") == "RUN_NOM");

    // 3. Save retained regs (cmd = [por_n=1, restore=0, save=1, iso=0, pwr=1] = 0x15)
    auto send_pmu = [&](uint32_t c) {
        pmu_cmd.write(c);
        pmu_cmd_valid.write(true);
        sc_start(10, SC_NS);
        pmu_cmd_valid.write(false);
    };
    send_pmu(0x15u); // save pulse
    send_pmu(0x13u); // assert iso_en
    send_pmu(0x02u); // cut pwr_en=0, por_n=0 while VDD_SRAM stays FULL_ON!

    // 4. Observe CORRUPT_JITTER across 8 off-cycles: 2-state acc_q & valid_q take multiple distinct values!
    std::set<uint16_t> jitter_acc_samples;
    std::set<uint8_t>  jitter_valid_samples;
    for (int cyc = 0; cyc < 8; ++cyc) {
        sc_start(10, SC_NS);
        jitter_acc_samples.insert(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__acc_q);
        jitter_valid_samples.insert(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__valid_q);
    }
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("SV_PST") == "CORE_OFF");
    SCLP_CHECK(core_valid_sig.read() == false); // clamped to 0 by ISO_SV_CORE!
    SCLP_CHECK(core_dout_sig.read() == 0u);     // clamped to 0 by ISO_SV_CORE!
    SCLP_CHECK(jitter_acc_samples.size() >= 4); // CORRUPT_JITTER re-scrambled acc_q across clock cycles!
    SCLP_CHECK(jitter_valid_samples.size() == 2); // 1-bit valid_q hit BOTH 0 and 1 across 8 cycles!
    // Dual-rail SRAM preserved word[3] while periphery PD_CORE was CORRUPT!
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__sram_mem[3] == 0xA5001234u);

    // 5. Wakeup, pulse restore (0x1B), deassert isolation (0x11), verify find_objects retained cfgs & SRAM!
    send_pmu(0x03u); // pwr_en=1, iso_en=1, por_n=0
    sc_start(10, SC_NS);
    send_pmu(0x1Bu); // restore=1, por_n=1
    send_pmu(0x11u); // iso_en=0, por_n=1
    sc_start(10, SC_NS);

    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__cfg_alpha_q == 0x1234u);
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__cfg_beta_q == (0x1234u ^ 0x00FFu));
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__sram_mem[3] == 0xA5001234u);
    SCLP_CHECK(core_valid_sig.read() == true);

    // 6. Collapse VDD_SRAM bitcell rail -> entire VlUnpacked SRAM scrambles!
    sc_lp::upf::supply_off("VDD_SRAM");
    sc_start(10, SC_NS);
    SCLP_CHECK(dut.rootp->sv_subsys_dut__DOT__u_core__DOT__sram_mem[3] != 0xA5001234u);

    std::cout << "test_verilator_sv_upf: PASS" << std::endl;
    return 0;
}
