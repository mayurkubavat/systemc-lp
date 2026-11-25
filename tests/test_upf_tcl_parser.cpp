#include <systemc-lp>
#include <cstdlib>
#include <iostream>

#define SCLP_CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            return 1; \
        } \
    } while (false)

int sc_main(int, char*[]) {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_UPF_PARSE_, sc_core::SC_DO_NOTHING);

    const char* upf_script = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90} -state {LV_0V75 0.75}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_CORE_SW
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}     -function {ground VSS}
        create_supply_set SS_CORE -function {power VDD_CORE_SW} -function {ground VSS}

        create_power_domain PD_AON  -include_scope -supply {primary SS_AON}
        set_scope u_subsys
        foreach idx {0 1} {
            create_power_domain PD_TILE_${idx} -elements "u_tile_${idx}" -supply {primary SS_CORE}
        }
        set_scope /

        create_power_switch SW_CORE \
            -domain PD_TILE_0 \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_CORE_SW} \
            -control_port       {ctrl u_pmu/core_pwr_en} \
            -ack_port           {ack  u_pmu/core_pwr_ack} \
            -on_state           {ON_ST vin {ctrl}} \
            -off_state          {OFF_ST {!ctrl}}

        add_port_state SW_CORE/vout -state {ON_0V9 0.90} -state {LV_0V75 0.75} -state {OFF off}

        create_pst CHIP_PST -supplies {VDD_AON SW_CORE/vout}
        add_pst_state FULL_PERF  -pst CHIP_PST -state {ON_0V9  ON_0V9}
        add_pst_state LOW_VOLT   -pst CHIP_PST -state {LV_0V75 LV_0V75}
        add_pst_state CORE_SLEEP -pst CHIP_PST -state {ON_0V9  OFF}

        set_isolation ISO_TILE0 -domain PD_TILE_0 \
            -isolation_supply_set SS_AON \
            -clamp_value latch \
            -applies_to outputs
        set_isolation_control ISO_TILE0 -domain PD_TILE_0 \
            -isolation_signal u_pmu/iso_en \
            -isolation_sense high

        set_retention RET_TILE0 -domain PD_TILE_0 \
            -retention_supply_set SS_AON \
            -elements {u_subsys/u_tile_0/cfg_reg}
        set_retention_control RET_TILE0 -domain PD_TILE_0 \
            -save_signal    {u_pmu/ret_save high} \
            -restore_signal {u_pmu/ret_restore posedge}

        set_level_shifter LS_TILE0 -domain PD_TILE_0 \
            -rule low_to_high -threshold 0.10
    )UPF";

    sc_lp::upf_design_intent ir;
    std::string err;
    const bool ok = sc_lp::sclp_tcl_loader::load_string(upf_script, ir, &err);
    SCLP_CHECK(ok && err.empty());
    SCLP_CHECK(ir.design_top == "top");
    SCLP_CHECK(ir.domains.size() == 3);
    SCLP_CHECK(ir.domains.count("PD_TILE_0") == 1);
    SCLP_CHECK(ir.domains.count("PD_TILE_1") == 1);
    SCLP_CHECK(ir.domains["PD_TILE_0"].elements.size() == 1);
    SCLP_CHECK(ir.domains["PD_TILE_0"].elements[0] == "top.u_subsys.u_tile_0");
    SCLP_CHECK(ir.psts["CHIP_PST"].states.size() == 3);
    SCLP_CHECK(ir.isolations["ISO_TILE0"].clamp_value == sc_lp::clamp_value_e::LATCH);
    SCLP_CHECK(ir.retentions["RET_TILE0"].save_signal == "top.u_pmu.ret_save");
    SCLP_CHECK(ir.level_shifters["LS_TILE0"].threshold_uv == 100'000);

    sc_lp::upf_design_intent bad_ir;
    std::string bad_err;
    const bool bad_ok = sc_lp::sclp_tcl_loader::load_string(
        "add_pst_state S0 -pst NONEXISTENT -state {ON}", bad_ir, &bad_err);
    SCLP_CHECK(!bad_ok && !bad_err.empty());

    std::cout << "test_upf_tcl_parser: PASS" << std::endl;
    return 0;
}
