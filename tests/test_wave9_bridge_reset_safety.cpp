/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave9_bridge_reset_safety.cpp -- Regression tests for:
    1. UVM-SystemC RAL bridge callback unregistration on re-elaboration and
       persistent hook survival across sclp_simcontext::reset()
    2. FC4SC & FC4SC-SVA bridge persistent hook survival and clean per-sim
       state reset across sclp_simcontext::reset()

 *****************************************************************************/

#include <systemc-lp>

#ifdef SCLP_TEST_WITH_UVM
#include <sysc_lp/bridges/uvm.h>
#endif

#ifdef SCLP_TEST_WITH_FC4SC
#include <sysc_lp/bridges/fc4sc_sva.h>
#endif

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

#define SCLP_CHECK(cond)                                                               \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "     \
                      << #cond << std::endl;                                           \
            return 1;                                                                  \
        }                                                                              \
    } while (false)

namespace {

#ifdef SCLP_TEST_WITH_UVM

class mem_reg_backdoor : public uvm::uvm_reg_backdoor {
public:
    explicit mem_reg_backdoor(const std::string& name = "mem_reg_backdoor")
      : uvm::uvm_reg_backdoor(name) {}

    void write(uvm::uvm_reg_item* rw) override {
        auto* rg = dynamic_cast<uvm::uvm_reg*>(rw->element);
        if (!rg) {
            rw->status = uvm::UVM_NOT_OK;
            return;
        }
        m_storage[rg] = static_cast<uint32_t>(rw->value[0].to_uint64());
        rw->status    = uvm::UVM_IS_OK;
    }

    void read(uvm::uvm_reg_item* rw) override {
        auto* rg = dynamic_cast<uvm::uvm_reg*>(rw->element);
        if (!rg) {
            rw->status = uvm::UVM_NOT_OK;
            return;
        }
        rw->value[0] = m_storage[rg];
        rw->status   = uvm::UVM_IS_OK;
    }

private:
    std::map<const uvm::uvm_reg*, uint32_t> m_storage;
};

class reset_test_reg : public uvm::uvm_reg {
public:
    uvm::uvm_reg_field* data = nullptr;

    explicit reset_test_reg(const std::string& name)
      : uvm::uvm_reg(name, 32, uvm::UVM_NO_COVERAGE) {}

    void build() {
        data = uvm::uvm_reg_field::type_id::create("data");
        data->configure(this, 32, 0, "RW", false, 0x0000CAFEu, true, false, true);
    }
};

class reset_test_ral_block : public uvm::uvm_reg_block {
public:
    reset_test_reg*   reg_aon  = nullptr;
    reset_test_reg*   reg_core = nullptr;
    uvm::uvm_reg_map* reg_map  = nullptr;

    explicit reset_test_ral_block(const std::string& name = "reset_test_ral")
      : uvm::uvm_reg_block(name, uvm::UVM_NO_COVERAGE) {}

    void build(mem_reg_backdoor* bkdr) {
        add_hdl_path("top");
        reg_map = create_map("default_map", 0x0, 4, uvm::UVM_LITTLE_ENDIAN);

        reg_aon = new reset_test_reg("reg_aon");
        reg_aon->configure(this, nullptr, "u_aon.ctrl_q");
        reg_aon->build();
        reg_aon->set_backdoor(bkdr);
        reg_map->add_reg(reg_aon, 0x00, "RW");

        reg_core = new reset_test_reg("reg_core");
        reg_core->configure(this, nullptr, "u_core.scratch_q");
        reg_core->build();
        reg_core->set_backdoor(bkdr);
        reg_map->add_reg(reg_core, 0x04, "RW");

        lock_model();
        reset("HARD");
    }
};

constexpr const char* kResetRalUpf = R"UPF(
    upf_version 3.1
    set_design_top top

    create_supply_port VDD_AON  -direction in
    create_supply_port VDD_CORE -direction in
    create_supply_port VSS      -direction in
    add_port_state VDD_AON  -state {ON_0V9 0.90}
    add_port_state VDD_CORE -state {ON_0V9 0.90} -state {OFF off}
    add_port_state VSS      -state {GND 0.0}

    create_supply_net VDD_AON
    create_supply_net VDD_CORE
    create_supply_net VSS
    connect_supply_net VDD_AON  -ports {VDD_AON}
    connect_supply_net VDD_CORE -ports {VDD_CORE}
    connect_supply_net VSS      -ports {VSS}

    create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
    create_supply_set SS_CORE -function {power VDD_CORE} -function {ground VSS}

    create_power_domain PD_AON  -include_scope     -supply {primary SS_AON}
    create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}
)UPF";

int run_case_uvm_ral_reelab_and_reset_persistence() {
    sc_core::sc_report_handler::set_actions(
        sc_lp::SCLP_ID_RAL_CORRUPT_, sc_core::SC_LOG | sc_core::SC_DISPLAY);

    (void)uvm::uvm_root::get();

    mem_reg_backdoor     bkdr{"bkdr"};
    reset_test_ral_block ral{"reset_test_ral"};
    ral.build(&bkdr);

    auto& ctx = sc_lp::sclp_simcontext::instance();
    auto& mgr = sc_lp::bridge::sclp_uvm_ral_manager::instance();

    // Pass 1: Elaborate, collapse PD_CORE, verify RAL corrupt error fires once
    SCLP_CHECK(ctx.load_upf_string(kResetRalUpf));
    ctx.set_supply("VDD_AON", sc_lp::supply_state_e::FULL_ON, 900'000);
    ctx.set_supply("VDD_CORE", sc_lp::supply_state_e::FULL_ON, 900'000);
    ctx.set_supply("VSS", sc_lp::supply_state_e::FULL_ON, 0);
    ctx.elaborate_external();
    ctx.evaluate_power_network();

    SCLP_CHECK(mgr.entries.size() == 2u);

    uvm::uvm_status_e   st  = uvm::UVM_NOT_OK;
    uvm::uvm_reg_data_t val = 0;

    ral.reg_core->write(st, 0x12345678u, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);

    ctx.set_supply("VDD_CORE", sc_lp::supply_state_e::OFF, 0);
    SCLP_CHECK(ctx.get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);

    ral.reg_core->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    // Call reset(): MUST unregister old callbacks cleanly (no UAF on subsequent read)
    //               AND preserve persistent hooks for Pass 2!
    ctx.reset();
    SCLP_CHECK(mgr.entries.empty());

    // Reading reg_core right after reset() must NOT crash (old cb was unregistered!) and emits 0 errors
    ral.reg_core->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    // Pass 2: Load UPF and elaborate again after reset() -> bridge MUST still be attached!
    SCLP_CHECK(ctx.load_upf_string(kResetRalUpf));
    ctx.set_supply("VDD_AON", sc_lp::supply_state_e::FULL_ON, 900'000);
    ctx.set_supply("VDD_CORE", sc_lp::supply_state_e::FULL_ON, 900'000);
    ctx.set_supply("VSS", sc_lp::supply_state_e::FULL_ON, 0);
    ctx.elaborate_external();
    ctx.evaluate_power_network();
    SCLP_CHECK(mgr.entries.size() == 2u);

    // Pass 3: Re-elaborate directly (without reset) -> old callbacks must be unregistered before entries.clear()
    ctx.elaborate_external();
    ctx.evaluate_power_network();
    SCLP_CHECK(mgr.entries.size() == 2u);

    // Collapse PD_CORE -> read must fire SCLP_ID_RAL_CORRUPT_ EXACTLY once (no UAF, no duplicate cb!)
    ctx.set_supply("VDD_CORE", sc_lp::supply_state_e::OFF, 0);
    SCLP_CHECK(ctx.get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);

    ral.reg_core->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 2);

    // Cleanly unregister before local ral goes out of scope
    ctx.reset();
    SCLP_CHECK(mgr.entries.empty());

    std::cout << "run_case_uvm_ral_reelab_and_reset_persistence: PASS" << std::endl;
    return 0;
}

#endif // SCLP_TEST_WITH_UVM

#ifdef SCLP_TEST_WITH_FC4SC

SC_MODULE(fc4sc_reset_core) {
    sc_core::sc_in<bool>         clk{"clk"};
    sc_core::sc_out<uint32_t>    dout{"dout"};
    sc_core::sc_signal<uint32_t> cnt_q{"cnt_q", 0u};

    SC_CTOR(fc4sc_reset_core) {
        SC_METHOD(tick_p);
        sensitive << clk.pos();
        dont_initialize();
    }

    void tick_p() {
        const uint32_t n = cnt_q.read() + 1u;
        cnt_q.write(n);
        dout.write(n);
    }
};

SC_MODULE(fc4sc_reset_top) {
    sc_core::sc_clock            clk{"clk", 10, sc_core::SC_NS};
    sc_core::sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_core::sc_signal<bool>     iso_en{"iso_en", false};
    sc_core::sc_signal<uint32_t> dout{"dout"};
    fc4sc_reset_core             u_core{"u_core"};

    SC_CTOR(fc4sc_reset_top) {
        u_core.clk(clk);
        u_core.dout(dout);
    }
};

constexpr const char* kResetFc4scUpf = R"UPF(
    upf_version 3.1
    set_design_top top

    create_supply_port VDD_AON -direction in
    create_supply_port VSS     -direction in
    add_port_state VDD_AON -state {ON_0V9 0.90}
    add_port_state VSS     -state {GND 0.0}

    create_supply_net VDD_AON
    create_supply_net VDD_CORE
    create_supply_net VSS
    connect_supply_net VDD_AON -ports {VDD_AON}
    connect_supply_net VSS     -ports {VSS}

    create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
    create_supply_set SS_CORE -function {power VDD_CORE} -function {ground VSS}

    create_power_domain PD_AON  -include_scope     -supply {primary SS_AON}
    create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}

    create_power_switch SW_CORE -domain PD_CORE \
        -input_supply_port  {vin  VDD_AON} \
        -output_supply_port {vout VDD_CORE} \
        -control_port       {en   pwr_en} \
        -on_state           {ON   vin {en}} \
        -off_state          {OFF  {!en}}

    add_port_state SW_CORE/vout -state {ON_0V9 0.90} -state {OFF off}

    create_pst PST_RST -supplies {VDD_AON SW_CORE/vout}
    add_pst_state S_RUN -pst PST_RST -state {ON_0V9 ON_0V9}
    add_pst_state S_OFF -pst PST_RST -state {ON_0V9 OFF}

    set_isolation ISO_CORE -domain PD_CORE \
        -isolation_supply_set SS_AON -clamp_value 0 \
        -applies_to outputs \
        -isolation_signal iso_en -isolation_sense high
)UPF";

int run_case_fc4sc_bridge_reset_persistence(const std::string& ucis_path) {
    auto& ctx     = sc_lp::sclp_simcontext::instance();
    auto& cg_mgr  = sc_lp::bridge::sclp_fc4sc_manager::instance();
    auto& sva_mgr = sc_lp::bridge::sclp_fc4sc_sva_manager::instance();

    // Pre-sim reset() MUST NOT detach sclp_fc4sc_manager or sclp_fc4sc_sva_manager!
    SCLP_CHECK(ctx.load_upf_string(kResetFc4scUpf));
    ctx.elaborate_external();
    SCLP_CHECK(cg_mgr.pst_bundles.count("PST_RST") == 1u);

    ctx.reset();
    SCLP_CHECK(cg_mgr.pst_bundles.empty());
    SCLP_CHECK(sva_mgr.sva_handles.empty());
    SCLP_CHECK(cg_mgr.auto_sva_count() == 0u);

    // Now build live SystemC hierarchy and run simulation after reset()
    fc4sc_reset_top top{"top"};
    SCLP_CHECK(sc_lp::upf::load_upf_string(kResetFc4scUpf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));
    if (!ucis_path.empty()) {
        std::filesystem::remove(ucis_path);
        sc_lp::upf::set_ucis_output_path(ucis_path);
    }

    sc_core::sc_start(20, sc_core::SC_NS);
    SCLP_CHECK(cg_mgr.pst_bundles.count("PST_RST") == 1u);
    SCLP_CHECK(cg_mgr.auto_sva_count() >= 2u);
    SCLP_CHECK(cg_mgr.get_pst_state_coverage("PST_RST") >= 49.0);

    // Transition to S_OFF and back to S_RUN -> 100% PST state & transition coverage proves pre_timestep hook survived reset()!
    top.iso_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(20, sc_core::SC_NS);
    top.pwr_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.iso_en.write(false);
    sc_core::sc_start(20, sc_core::SC_NS);

    SCLP_CHECK(cg_mgr.get_pst_state_coverage("PST_RST") >= 99.0);
    SCLP_CHECK(cg_mgr.get_pst_transition_coverage("PST_RST") >= 99.0);

    sc_core::sc_stop();

    if (!ucis_path.empty()) {
        std::ifstream ifs(ucis_path);
        SCLP_CHECK(ifs.good());
        std::string xml((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        SCLP_CHECK(xml.find("UCIS") != std::string::npos);
    }

    std::cout << "run_case_fc4sc_bridge_reset_persistence: PASS" << std::endl;
    return 0;
}

#endif // SCLP_TEST_WITH_FC4SC

} // namespace

int sc_main(int argc, char* argv[]) {
    std::string test_case;
    std::string ucis_path;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            test_case = argv[++i];
        } else if (std::strcmp(argv[i], "--ucis-out") == 0 && i + 1 < argc) {
            ucis_path = argv[++i];
        }
    }

#ifdef SCLP_TEST_WITH_UVM
    if (test_case == "uvm_ral_reelab_and_reset_persistence") {
        return run_case_uvm_ral_reelab_and_reset_persistence();
    }
#endif

#ifdef SCLP_TEST_WITH_FC4SC
    if (test_case == "fc4sc_bridge_reset_persistence") {
        return run_case_fc4sc_bridge_reset_persistence(ucis_path);
    }
#endif

    std::cerr << "Unknown or disabled --case: '" << test_case << "'" << std::endl;
    return 2;
}
