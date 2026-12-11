/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave8_cpf2_interop.cpp -- Wave 8 Si2 CPF 2.0 Interoperability Suite
                                 (closes UPF-13):
    1. CPF 2.0 parsing, domain/mode/rule elaboration & lowering, plus negative
       rejection of undefined domains, nominal conditions, rules, and options.
    2. Live SystemC 3.0 multi-domain simulation driven by CPF 2.0 (isolation
       low/high/hold clamps, state retention save/restore, and directional
       level-shifter voltage mismatch detection).
    3. Byte-for-byte semantic equivalence check comparing identical multi-domain
       SystemC 3.0 subsystems described in CPF 2.0 vs IEEE 1801 UPF 3.1
       (zero trace divergence!).

 *****************************************************************************/

#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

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
// Shared Multi-Domain SystemC 3.0 Subsystem (Pure Strict Flow A RTL)
// ============================================================================

SC_MODULE(cpf_worker_core) {
    sc_in<bool>      clk{"clk"};
    sc_in<bool>      we{"we"};
    sc_in<uint32_t>  wdata{"wdata"};
    sc_out<uint32_t> out_low{"out_low"};
    sc_out<uint32_t> out_high{"out_high"};
    sc_out<uint32_t> out_hold{"out_hold"};

    sc_signal<uint32_t> cfg_q{"cfg_q"};
    sc_signal<uint32_t> scratch_q{"scratch_q"};

    SC_CTOR(cpf_worker_core) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_proc);
        sensitive << cfg_q << scratch_q;
    }

    void seq_proc() {
        if (we.read()) {
            cfg_q.write(wdata.read());
            scratch_q.write(wdata.read() ^ 0xA5A5A5A5u);
        } else {
            scratch_q.write(scratch_q.read() + 1u);
        }
    }

    void comb_proc() {
        out_low.write(cfg_q.read());
        out_high.write(cfg_q.read() ^ 0x00FF00FFu);
        out_hold.write(cfg_q.read() + 0x10u);
    }
};

SC_MODULE(cpf_aon_sink) {
    sc_in<uint32_t> in_low{"in_low"};
    sc_in<uint32_t> in_high{"in_high"};
    sc_in<uint32_t> in_hold{"in_hold"};
    sc_signal<uint32_t> obs_sum{"obs_sum"};

    SC_CTOR(cpf_aon_sink) {
        SC_METHOD(obs_proc);
        sensitive << in_low << in_high << in_hold;
    }

    void obs_proc() {
        obs_sum.write(in_low.read() ^ in_high.read() ^ in_hold.read());
    }
};

SC_MODULE(cpf_interop_top) {
    sc_in<bool>         clk{"clk"};
    sc_signal<bool>     we{"we", false};
    sc_signal<uint32_t> wdata{"wdata", 0u};

    sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_signal<bool>     iso_en{"iso_en", false};
    sc_signal<bool>     ret_save{"ret_save", false};
    sc_signal<bool>     ret_restore{"ret_restore", false};

    sc_signal<uint32_t> sig_low{"sig_low", 0u};
    sc_signal<uint32_t> sig_high{"sig_high", 0u};
    sc_signal<uint32_t> sig_hold{"sig_hold", 0u};

    cpf_worker_core u_core{"u_core"};
    cpf_aon_sink    u_aon{"u_aon"};

    SC_CTOR(cpf_interop_top) {
        u_core.clk(clk);
        u_core.we(we);
        u_core.wdata(wdata);
        u_core.out_low(sig_low);
        u_core.out_high(sig_high);
        u_core.out_hold(sig_hold);

        u_aon.in_low(sig_low);
        u_aon.in_high(sig_high);
        u_aon.in_hold(sig_hold);
    }
};

// ============================================================================
// Case 1: CPF 2.0 Parsing, Elaboration/Lowering & Negative Rejection
// ============================================================================

int run_case_parse_and_validation(const std::string& cpf_fixture_path) {
    sc_report_handler::set_actions(sc_lp::SCLP_ID_UPF_PARSE_, SC_DO_NOTHING);

    // 1. Load valid CPF 2.0 file via sclp_cpf_parser::load_file
    sc_lp::upf_design_intent ir;
    std::string err;
    SCLP_CHECK(sc_lp::sclp_cpf_parser::load_file(cpf_fixture_path, ir, &err));
    SCLP_CHECK(err.empty());
    SCLP_CHECK(ir.design_top == "top");
    SCLP_CHECK(ir.domains.size() == 2);
    SCLP_CHECK(ir.domains.count("PD_AON") == 1);
    SCLP_CHECK(ir.domains.count("PD_CORE") == 1);
    SCLP_CHECK(ir.domains["PD_AON"].include_scope == true);
    SCLP_CHECK(ir.domains["PD_AON"].primary_power_net == "VDD_AON");
    SCLP_CHECK(ir.domains["PD_CORE"].primary_power_net == "VDD_CORE");
    SCLP_CHECK(ir.domains["PD_CORE"].elements.size() == 1);
    SCLP_CHECK(ir.domains["PD_CORE"].elements[0] == "top.u_core");

    // Verify synthesized power switch for PD_CORE (-shutoff_condition {!pwr_en})
    SCLP_CHECK(ir.power_switches.count("SW_PD_CORE") == 1);
    const auto& sw = ir.power_switches.at("SW_PD_CORE");
    SCLP_CHECK(sw.domain == "PD_CORE");
    SCLP_CHECK(sw.input_supply_port.second == "VDD_AON");
    SCLP_CHECK(sw.output_supply_port.second == "VDD_CORE");
    SCLP_CHECK(sw.control_ports.size() == 1);
    SCLP_CHECK(sw.control_ports[0].second == "top.pwr_en");

    // Verify lowered CPF_PST matches all 3 power modes
    SCLP_CHECK(ir.psts.count("CPF_PST") == 1);
    const auto& pst = ir.psts.at("CPF_PST");
    SCLP_CHECK(pst.supplies.size() == 2);
    SCLP_CHECK(pst.states.size() == 3);
    SCLP_CHECK(pst.states.count("PM_NOM") == 1);
    SCLP_CHECK(pst.states.count("PM_DVFS") == 1);
    SCLP_CHECK(pst.states.count("PM_SLEEP") == 1);

    // Verify isolation rules (low, high, hold) + update_isolation_rules (-location to -> FANOUT)
    SCLP_CHECK(ir.isolations.size() == 3);
    SCLP_CHECK(ir.isolations.at("ISO_LOW").clamp_value  == sc_lp::clamp_value_e::ZERO);
    SCLP_CHECK(ir.isolations.at("ISO_HIGH").clamp_value == sc_lp::clamp_value_e::ONE);
    SCLP_CHECK(ir.isolations.at("ISO_HOLD").clamp_value == sc_lp::clamp_value_e::LATCH);
    SCLP_CHECK(ir.isolations.at("ISO_LOW").location     == sc_lp::location_e::FANOUT);
    SCLP_CHECK(ir.isolations.at("ISO_LOW").isolation_signal == "top.iso_en");
    SCLP_CHECK(ir.isolations.at("ISO_LOW").isolation_sense  == sc_lp::signal_sense_e::HIGH);

    // Verify state retention rule (-save_edge / -restore_edge)
    SCLP_CHECK(ir.retentions.count("RET_CORE") == 1);
    const auto& ret = ir.retentions.at("RET_CORE");
    SCLP_CHECK(ret.domain == "PD_CORE");
    SCLP_CHECK(ret.save_signal == "top.ret_save");
    SCLP_CHECK(ret.save_sense == sc_lp::signal_sense_e::POSEDGE);
    SCLP_CHECK(ret.restore_signal == "top.ret_restore");
    SCLP_CHECK(ret.restore_sense == sc_lp::signal_sense_e::POSEDGE);

    // Verify level shifter rule + update_level_shifter_rules (-location to -> FANOUT)
    SCLP_CHECK(ir.level_shifters.count("LS_CORE") == 1);
    const auto& ls = ir.level_shifters.at("LS_CORE");
    SCLP_CHECK(ls.domain == "PD_CORE");
    SCLP_CHECK(ls.rule == sc_lp::ls_rule_e::LOW_TO_HIGH);
    SCLP_CHECK(ls.location == sc_lp::location_e::FANOUT);
    SCLP_CHECK(ls.source_supply_set == "SS_PD_CORE");
    SCLP_CHECK(ls.sink_supply_set == "SS_PD_AON");

    // 2. Negative validation tests: every malformed CPF script MUST fail cleanly
    auto expect_cpf_error = [](const char* label, const char* script, const char* expected_substr) -> bool {
        sc_lp::upf_design_intent bad_ir;
        std::string bad_err;
        const bool ok = sc_lp::sclp_cpf_parser::parse_string(script, bad_ir, &bad_err);
        if (ok) {
            std::cerr << "Negative CPF test '" << label << "' unexpectedly succeeded!" << std::endl;
            return false;
        }
        if (bad_err.empty() || !bad_ir.empty()) {
            std::cerr << "Negative CPF test '" << label << "' left empty error or partial IR" << std::endl;
            return false;
        }
        if (expected_substr && bad_err.find(expected_substr) == std::string::npos) {
            std::cerr << "Negative CPF test '" << label << "' error '" << bad_err
                      << "' did not contain '" << expected_substr << "'" << std::endl;
            return false;
        }
        return true;
    };

    SCLP_CHECK(expect_cpf_error(
        "undefined_domain_in_mode",
        R"CPF(
            set_design top
            create_nominal_condition -name NC_0V9 -voltage 0.90
            create_power_domain -name PD_AON -default
            create_power_mode -name PM_BAD -domain_conditions {PD_AON@NC_0V9 PD_MISSING@NC_0V9}
            end_design
        )CPF",
        "undefined power domain"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_condition_in_mode",
        R"CPF(
            set_design top
            create_nominal_condition -name NC_0V9 -voltage 0.90
            create_power_domain -name PD_AON -default
            create_power_mode -name PM_BAD -domain_conditions {PD_AON@NC_NO_SUCH}
            end_design
        )CPF",
        "undefined nominal condition"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_domain_in_update_power_domain",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            update_power_domain -name PD_GHOST -primary_power_net VDD_GHOST
            end_design
        )CPF",
        "undefined power domain"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_domain_in_iso_rule",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            create_isolation_rule -name ISO_BAD -from PD_GHOST -to PD_AON -isolation_output low
            end_design
        )CPF",
        "undefined -from domain"));

    SCLP_CHECK(expect_cpf_error(
        "invalid_iso_output",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            create_isolation_rule -name ISO_BAD -from PD_AON -isolation_output bogus
            end_design
        )CPF",
        "unsupported -isolation_output"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_iso_rule_in_update",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            update_isolation_rules -names {ISO_NO_SUCH} -location to
            end_design
        )CPF",
        "undefined isolation rule"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_domain_in_retention_rule",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            create_state_retention_rule -name RET_BAD -domain PD_GHOST -save_edge {s} -restore_edge {r}
            end_design
        )CPF",
        "undefined domain"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_domain_in_ls_rule",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            create_level_shifter_rule -name LS_BAD -from PD_AON -to PD_GHOST -rule both
            end_design
        )CPF",
        "undefined -to domain"));

    SCLP_CHECK(expect_cpf_error(
        "undefined_ls_rule_in_update",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            update_level_shifter_rules -names {LS_NO_SUCH} -location to
            end_design
        )CPF",
        "undefined level shifter rule"));

    SCLP_CHECK(expect_cpf_error(
        "mismatched_end_design",
        R"CPF(
            set_design top
            create_power_domain -name PD_AON -default
            end_design wrong_top
        )CPF",
        "does not match"));

    return 0;
}

// ============================================================================
// Case 2: Live SystemC 3.0 Simulation of CPF 2.0 Multi-Domain Subsystem
// ============================================================================

int run_case_live_sim() {
    const char* cpf = R"CPF(
        set_cpf_version 2.0
        set_hierarchy_separator /
        set_design top

        create_nominal_condition -name NC_0V9  -voltage 0.90
        create_nominal_condition -name NC_0V75 -voltage 0.75
        create_nominal_condition -name NC_1V15 -voltage 1.15
        create_nominal_condition -name NC_OFF  -voltage 0.0

        create_power_domain -name PD_AON  -default
        create_power_domain -name PD_CORE -instances {u_core} -shutoff_condition {!pwr_en}

        update_power_domain -name PD_AON  -primary_power_net VDD_AON  -primary_ground_net VSS
        update_power_domain -name PD_CORE -primary_power_net VDD_CORE -primary_ground_net VSS

        # PD_CORE runs at 0.75V (independent rail VDD_CORE_IN) while PD_AON runs at 0.90V!
        create_power_mode -name PM_LOW_CORE  -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_0V75} -default
        create_power_mode -name PM_SLEEP     -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_OFF}
        create_power_mode -name PM_OVERDRIVE -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_1V15}

        create_isolation_rule -name ISO_LOW \
            -from PD_CORE -to PD_AON \
            -pins {u_core/out_low} \
            -isolation_condition {iso_en} \
            -isolation_output low

        create_isolation_rule -name ISO_HIGH \
            -from PD_CORE -to PD_AON \
            -pins {u_core/out_high} \
            -isolation_condition {iso_en} \
            -isolation_output high

        create_isolation_rule -name ISO_HOLD \
            -from PD_CORE -to PD_AON \
            -pins {u_core/out_hold} \
            -isolation_condition {iso_en} \
            -isolation_output hold

        update_isolation_rules -names {ISO_LOW ISO_HIGH ISO_HOLD} -location to

        create_state_retention_rule -name RET_CORE \
            -domain PD_CORE \
            -instances {u_core/cfg_q} \
            -save_edge {ret_save} \
            -restore_edge {ret_restore}

        # Directional level shifters for PM_LOW_CORE (PD_CORE=0.75V <-> PD_AON=0.90V)
        create_level_shifter_rule -name LS_CORE \
            -from PD_CORE -to PD_AON \
            -rule low_to_high

        create_level_shifter_rule -name LS_AON_TO_CORE \
            -from PD_AON -to PD_CORE \
            -rule high_to_low

        update_level_shifter_rules -names {LS_CORE LS_AON_TO_CORE} -location to

        end_design top
    )CPF";

    SCLP_CHECK(sc_lp::cpf::parse_cpf_string(cpf));
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_, SC_DISPLAY);

    sc_clock clk{"clk", 10, SC_NS};
    cpf_interop_top top{"top"};
    top.clk(clk);

    // 1. Active operation in PM_LOW_CORE (PD_CORE=0.75V -> PD_AON=0.90V, covered by low_to_high LS!)
    const uint32_t cfg_val = 0x13572468u;
    top.wdata.write(cfg_val);
    top.we.write(true);
    sc_start(15, SC_NS);
    top.we.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_active_pst_state("CPF_PST") == "PM_LOW_CORE");
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_AON") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == 0);
    SCLP_CHECK(top.u_core.cfg_q.read() == cfg_val);
    const uint32_t scratch_pre = top.u_core.scratch_q.read();
    const uint32_t hold_pre    = top.sig_hold.read();
    SCLP_CHECK(top.sig_low.read()  == cfg_val);
    SCLP_CHECK(top.sig_high.read() == (cfg_val ^ 0x00FF00FFu));
    SCLP_CHECK(hold_pre            == (cfg_val + 0x10u));

    // 2. Save retention -> assert isolation (low, high, hold clamps!) -> collapse PD_CORE
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    top.iso_en.write(true);
    sc_start(2, SC_NS);
    top.pwr_en.write(false);
    sc_start(16, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_active_pst_state("CPF_PST") == "PM_SLEEP");
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(top.sig_low.read()  == 0u);          // CPF -isolation_output low
    SCLP_CHECK(top.sig_high.read() == 0xFFFFFFFFu); // CPF -isolation_output high
    SCLP_CHECK(top.sig_hold.read() == hold_pre);    // CPF -isolation_output hold
    SCLP_CHECK(top.u_core.scratch_q.read() != scratch_pre);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_) == 0);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) == 0);

    // 3. Power up -> restore retention -> release isolation
    top.pwr_en.write(true);
    sc_start(5, SC_NS);
    top.ret_restore.write(true);
    sc_start(2, SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_start(5, SC_NS);

    SCLP_CHECK(sc_lp::upf::get_active_pst_state("CPF_PST") == "PM_LOW_CORE");
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(top.u_core.cfg_q.read() == cfg_val); // Restored cleanly!
    SCLP_CHECK(top.sig_low.read() == cfg_val);
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) == 0);

    // 4. Overdrive VDD_CORE_IN to 1.15V (PD_CORE 1.15V -> PD_AON 0.90V = high_to_low mismatch!)
    sc_lp::upf::supply_on("VDD_CORE_IN", 1.15);
    sc_start(10, SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("CPF_PST") == "PM_OVERDRIVE");
    // All 3 boundary signals cross 1.15V -> 0.90V violating low_to_high LS_CORE!
    SCLP_CHECK(sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_) >= 3);

    return 0;
}

// ============================================================================
// Case 3: Semantic Equivalence (CPF 2.0 vs UPF 3.1 -- Zero Trace Divergence!)
// ============================================================================

std::string run_equivalence_sim(bool use_cpf, int& exit_code_out) {
    exit_code_out = 0;

    const char* cpf_script = R"CPF(
        set_cpf_version 2.0
        set_hierarchy_separator /
        set_design top

        create_nominal_condition -name NC_0V9  -voltage 0.90
        create_nominal_condition -name NC_0V75 -voltage 0.75
        create_nominal_condition -name NC_1V10 -voltage 1.10
        create_nominal_condition -name NC_OFF  -voltage 0.0

        create_power_domain -name PD_AON  -default
        create_power_domain -name PD_CORE -instances {u_core} -shutoff_condition {!pwr_en}

        update_power_domain -name PD_AON  -primary_power_net VDD_AON  -primary_ground_net VSS
        update_power_domain -name PD_CORE -primary_power_net VDD_CORE -primary_ground_net VSS

        create_power_mode -name MODE_NOM   -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_0V75} -default
        create_power_mode -name MODE_SLEEP -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_OFF}
        create_power_mode -name MODE_HI    -domain_conditions {PD_AON@NC_0V9 PD_CORE@NC_1V10}

        create_isolation_rule -name ISO_LOW \
            -from PD_CORE -to PD_AON -pins {u_core/out_low} \
            -isolation_condition {iso_en} -isolation_output low
        create_isolation_rule -name ISO_HIGH \
            -from PD_CORE -to PD_AON -pins {u_core/out_high} \
            -isolation_condition {iso_en} -isolation_output high
        create_isolation_rule -name ISO_HOLD \
            -from PD_CORE -to PD_AON -pins {u_core/out_hold} \
            -isolation_condition {iso_en} -isolation_output hold
        update_isolation_rules -names {ISO_LOW ISO_HIGH ISO_HOLD} -location to

        create_state_retention_rule -name RET_CORE \
            -domain PD_CORE -instances {u_core/cfg_q} \
            -save_edge {ret_save} -restore_edge {ret_restore}

        create_level_shifter_rule -name LS_CORE \
            -from PD_CORE -to PD_AON -rule low_to_high
        create_level_shifter_rule -name LS_AON_TO_CORE \
            -from PD_AON -to PD_CORE -rule high_to_low
        update_level_shifter_rules -names {LS_CORE LS_AON_TO_CORE} -location to

        end_design top
    )CPF";

    const char* upf_script = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON     -direction in
        create_supply_port VDD_CORE_IN -direction in
        create_supply_port VSS         -direction in
        add_port_state VDD_AON     -state {NC_0V9  0.90}
        add_port_state VDD_CORE_IN -state {NC_0V75 0.75} -state {NC_1V10 1.10}
        add_port_state VSS         -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE_IN
        create_supply_net VDD_CORE
        create_supply_net VSS
        connect_supply_net VDD_AON     -ports {VDD_AON}
        connect_supply_net VDD_CORE_IN -ports {VDD_CORE_IN}
        connect_supply_net VSS         -ports {VSS}

        create_supply_set SS_PD_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_PD_CORE -function {power VDD_CORE} -function {ground VSS}

        create_power_domain PD_AON  -include_scope    -supply {primary SS_PD_AON}
        create_power_domain PD_CORE -elements {u_core} -supply {primary SS_PD_CORE}

        create_power_switch SW_PD_CORE -domain PD_CORE \
            -input_supply_port  {vin  VDD_CORE_IN} \
            -output_supply_port {vout VDD_CORE} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        add_port_state SW_PD_CORE/vout -state {NC_0V75 0.75} -state {NC_1V10 1.10} -state {NC_OFF off}

        create_pst EQ_PST -supplies {VDD_AON SW_PD_CORE/vout}
        add_pst_state MODE_NOM   -pst EQ_PST -state {NC_0V9 NC_0V75}
        add_pst_state MODE_SLEEP -pst EQ_PST -state {NC_0V9 NC_OFF}
        add_pst_state MODE_HI    -pst EQ_PST -state {NC_0V9 NC_1V10}

        set_isolation ISO_LOW -domain PD_CORE \
            -isolation_supply_set SS_PD_AON -source SS_PD_CORE -sink SS_PD_AON \
            -clamp_value 0 -location fanout -elements {u_core/out_low} \
            -isolation_signal iso_en -isolation_sense high
        set_isolation ISO_HIGH -domain PD_CORE \
            -isolation_supply_set SS_PD_AON -source SS_PD_CORE -sink SS_PD_AON \
            -clamp_value 1 -location fanout -elements {u_core/out_high} \
            -isolation_signal iso_en -isolation_sense high
        set_isolation ISO_HOLD -domain PD_CORE \
            -isolation_supply_set SS_PD_AON -source SS_PD_CORE -sink SS_PD_AON \
            -clamp_value latch -location fanout -elements {u_core/out_hold} \
            -isolation_signal iso_en -isolation_sense high

        set_retention RET_CORE -domain PD_CORE \
            -retention_supply_set SS_PD_AON -elements {u_core/cfg_q}
        set_retention_control RET_CORE -domain PD_CORE \
            -save_signal {ret_save posedge} -restore_signal {ret_restore posedge}

        set_level_shifter LS_CORE -domain PD_CORE \
            -source SS_PD_CORE -sink SS_PD_AON -applies_to outputs \
            -location fanout -rule low_to_high
        set_level_shifter LS_AON_TO_CORE -domain PD_AON \
            -source SS_PD_AON -sink SS_PD_CORE -applies_to outputs \
            -location fanout -rule high_to_low
    )UPF";

    const bool loaded = use_cpf
        ? sc_lp::cpf::parse_cpf_string(cpf_script)
        : sc_lp::upf::load_upf_string(upf_script);
    if (!loaded) {
        exit_code_out = 2;
        return {};
    }

    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::SEEDED_SCRAMBLE, 0x51C0FFEEULL);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_, SC_DO_NOTHING);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_ISO_VIOLATION_, SC_DO_NOTHING);
    sc_report_handler::set_actions(sc_lp::SCLP_ID_RET_HAZARD_, SC_DO_NOTHING);

    sc_clock clk{"clk", 10, SC_NS};
    cpf_interop_top top{"top"};
    top.clk(clk);

    std::ostringstream trace;
    auto sample = [&](const char* phase) {
        trace << phase
              << "|t=" << sc_time_stamp().to_double()
              << "|pst=" << sc_lp::upf::get_active_pst_state()
              << "|aon=" << static_cast<int>(sc_lp::upf::get_domain_simstate("PD_AON"))
              << "|core=" << static_cast<int>(sc_lp::upf::get_domain_simstate("PD_CORE"))
              << "|low=" << top.sig_low.read()
              << "|high=" << top.sig_high.read()
              << "|hold=" << top.sig_hold.read()
              << "|cfg=" << top.u_core.cfg_q.read()
              << "|scr=" << top.u_core.scratch_q.read()
              << "|obs=" << top.u_aon.obs_sum.read()
              << "|iso_v=" << sc_report_handler::get_count(sc_lp::SCLP_ID_ISO_VIOLATION_)
              << "|ret_h=" << sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_)
              << "|ls_v=" << sc_report_handler::get_count(sc_lp::SCLP_ID_LS_VIOLATION_)
              << "\n";
    };

    // Phase 1: Program registers and execute active compute
    top.wdata.write(0xDEADBEEFu);
    top.we.write(true);
    sc_start(15, SC_NS);
    top.we.write(false);
    sc_start(15, SC_NS);
    sample("P1_ACTIVE");

    // Phase 2: Save retention state
    top.ret_save.write(true);
    sc_start(2, SC_NS);
    top.ret_save.write(false);
    sc_start(2, SC_NS);
    sample("P2_SAVED");

    // Phase 3: Assert isolation (low / high / hold)
    top.iso_en.write(true);
    sc_start(4, SC_NS);
    sample("P3_ISOLATED");

    // Phase 4: Power-gate PD_CORE
    top.pwr_en.write(false);
    sc_start(22, SC_NS);
    sample("P4_COLLAPSED");

    // Phase 5: Wake rail while staying isolated
    top.pwr_en.write(true);
    sc_start(10, SC_NS);
    sample("P5_WAKE_ISO");

    // Phase 6: Pulse restore and release isolation
    top.ret_restore.write(true);
    sc_start(2, SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_start(8, SC_NS);
    sample("P6_RESTORED");

    // Phase 7: Resume active clocking after restore
    sc_start(20, SC_NS);
    sample("P7_POST_WAKE");

    // Phase 8: Inject voltage overdrive mismatch (1.10V -> 0.90V)
    sc_lp::upf::supply_on("VDD_CORE_IN", 1.10);
    sc_start(10, SC_NS);
    sample("P8_LS_MISMATCH");

    return trace.str();
}

int run_in_child(bool use_cpf, std::string& trace_out) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    const pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        int rc = 0;
        const std::string tr = run_equivalence_sim(use_cpf, rc);
        size_t off = 0;
        while (off < tr.size()) {
            const ssize_t n = write(pipefd[1], tr.data() + off, tr.size() - off);
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
        close(pipefd[1]);
        _exit(rc);
    }
    close(pipefd[1]);
    trace_out.clear();
    char buf[1024];
    ssize_t n = 0;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        trace_out.append(buf, static_cast<size_t>(n));
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return (WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
}

int run_case_cpf_vs_upf_equiv() {
    std::string cpf_trace;
    std::string upf_trace;
    SCLP_CHECK(run_in_child(true, cpf_trace) == 0);
    SCLP_CHECK(run_in_child(false, upf_trace) == 0);
    SCLP_CHECK(!cpf_trace.empty());
    SCLP_CHECK(cpf_trace.find("P1_ACTIVE") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("P1_ACTIVE|t=30000|pst=MODE_NOM|aon=0|core=0|") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("|iso_v=0|ret_h=0|ls_v=0") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("P4_COLLAPSED") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("P6_RESTORED") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("P8_LS_MISMATCH") != std::string::npos);
    SCLP_CHECK(cpf_trace.find("P8_LS_MISMATCH") < cpf_trace.size());
    SCLP_CHECK(cpf_trace.substr(cpf_trace.find("P8_LS_MISMATCH")).find("|ls_v=0") == std::string::npos);

    if (cpf_trace != upf_trace) {
        std::cerr << "CPF 2.0 vs UPF 3.1 TRACE DIVERGENCE!\n--- CPF 2.0 ---\n"
                  << cpf_trace << "\n--- UPF 3.1 ---\n" << upf_trace << std::endl;
        return 1;
    }
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string which = "parse_and_validation";
    std::string cpf_file = "cpf_subsys.cpf";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            which = argv[++i];
        } else if (std::strcmp(argv[i], "--cpf-fixture") == 0 && i + 1 < argc) {
            cpf_file = argv[++i];
        }
    }

    int rc = 1;
    if (which == "parse_and_validation") {
        rc = run_case_parse_and_validation(cpf_file);
    } else if (which == "live_sim") {
        rc = run_case_live_sim();
    } else if (which == "cpf_vs_upf_equiv") {
        rc = run_case_cpf_vs_upf_equiv();
    } else {
        std::cerr << "Unknown --case '" << which << "'" << std::endl;
        return 2;
    }

    if (rc == 0) {
        std::cout << "test_wave8_cpf2_interop (" << which << "): PASS" << std::endl;
    }
    return rc;
}
