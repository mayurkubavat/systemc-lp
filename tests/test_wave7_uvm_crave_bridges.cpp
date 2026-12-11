/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave7_uvm_crave_bridges.cpp -- Wave 7 DV Stack Bridge Verification:
    1. Reverse-order explicit bridge header inclusion (<systemc-lp> BEFORE
       <sysc_lp/bridges/uvm.h> and <sysc_lp/bridges/crave.h>).
    2. UVM-SystemC RAL Bridge (<sysc_lp/bridges/uvm.h>):
       - Auto-discovery of uvm_reg_block::get_root_blocks() and per-register
         UPF domain / retention mapping at SC_POST_END_OF_ELABORATION.
       - Mirror save on RETENTION_SAVE and full preservation + restore on
         RETENTION_RESTORE for retained registers & fields (zero SCLP_ID_RAL_CORRUPT_).
       - HARD-reset mirror re-sync on EXIT_CORRUPT and SCLP_ID_RAL_CORRUPT_
         enforcement on uninitialized reads of non-retained registers after
         ENTER_CORRUPT.
       - Clean corrupt-flag clearing via normal-mode post_write() AND via
         sc_lp::bridge::notify_uvm_domain_por().
       - RETENTION_HAZARD invalidation forcing SCLP_ID_RAL_CORRUPT_ even on
         retained registers when power collapses without a valid save.
    3. CRAVE PST Bridge (<sysc_lp/bridges/crave.h>):
       - sc_lp::bridge::sclp_pst_rand_item dynamic num_pst_states bounding,
         illegal state / out-of-range UNSAT rejection, multi-sample coverage.
       - Constrained legal PST transition graph generation (zero illegal jumps).
       - Deterministic seeding reproducibility via crave::set_global_seed().
       - End-to-end live SystemC UPF PST simulation driven by sclp_pst_rand_item
         with active add_pst_transition legality checking.

 *****************************************************************************/

// Deliberately include <systemc-lp> FIRST before <sysc_lp/bridges/uvm.h> and
// <sysc_lp/bridges/crave.h> to prove order-independent bridge activation.
#include <systemc-lp>

#ifdef SCLP_TEST_WITH_UVM
#include <sysc_lp/bridges/uvm.h>
#ifndef SCLP_BRIDGE_UVM_ACTIVATED_
#error "Expected <sysc_lp/bridges/uvm.h> to activate SCLP_BRIDGE_UVM_ACTIVATED_"
#endif
#endif

#ifdef SCLP_TEST_WITH_CRAVE
#include <sysc_lp/bridges/crave.h>
#ifndef SCLP_BRIDGE_CRAVE_ACTIVATED_
#error "Expected <sysc_lp/bridges/crave.h> to activate SCLP_BRIDGE_CRAVE_ACTIVATED_"
#endif
#endif

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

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
// Part A: UVM-SystemC RAL Power-Domain & Retention Bridge Tests
// ============================================================================
#ifdef SCLP_TEST_WITH_UVM

SC_MODULE(ral_aon_block) {
    sc_core::sc_signal<uint32_t> aon_ctrl_q{"aon_ctrl_q", 0x000000A0u};

    SC_CTOR(ral_aon_block) {}
};

SC_MODULE(ral_core_block) {
    sc_core::sc_in<bool>         clk{"clk"};
    sc_core::sc_out<uint32_t>    dout{"dout"};
    sc_core::sc_signal<uint32_t> ret_cfg_q{"ret_cfg_q", 0x00000011u};
    sc_core::sc_signal<uint32_t> scratch_q{"scratch_q", 0x00001234u};
    sc_core::sc_signal<uint32_t> status_q{"status_q", 0x00005678u};

    SC_CTOR(ral_core_block) {
        SC_METHOD(comb_p);
        sensitive << ret_cfg_q << scratch_q;
    }

    void comb_p() {
        dout.write(ret_cfg_q.read() ^ scratch_q.read());
    }
};

SC_MODULE(ral_dut_top) {
    sc_core::sc_clock            clk{"clk", 10, sc_core::SC_NS};
    sc_core::sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_core::sc_signal<bool>     iso_en{"iso_en", false};
    sc_core::sc_signal<bool>     ret_save{"ret_save", false};
    sc_core::sc_signal<bool>     ret_restore{"ret_restore", false};
    sc_core::sc_signal<uint32_t> core_dout{"core_dout"};

    ral_aon_block  u_aon{"u_aon"};
    ral_core_block u_core{"u_core"};

    SC_CTOR(ral_dut_top) {
        u_core.clk(clk);
        u_core.dout(core_dout);
    }
};

class signal_reg_backdoor : public uvm::uvm_reg_backdoor {
public:
    explicit signal_reg_backdoor(const std::string& name = "signal_reg_backdoor")
      : uvm::uvm_reg_backdoor(name) {}

    void bind_reg(const uvm::uvm_reg* reg, sc_core::sc_signal<uint32_t>* sig) {
        m_map[reg] = sig;
    }

    void write(uvm::uvm_reg_item* rw) override {
        auto* rg = dynamic_cast<uvm::uvm_reg*>(rw->element);
        auto  it = m_map.find(rg);
        if (it == m_map.end() || !it->second) {
            rw->status = uvm::UVM_NOT_OK;
            return;
        }
        it->second->write(static_cast<uint32_t>(rw->value[0].to_uint64()));
        rw->status = uvm::UVM_IS_OK;
    }

    void read(uvm::uvm_reg_item* rw) override {
        auto* rg = dynamic_cast<uvm::uvm_reg*>(rw->element);
        auto  it = m_map.find(rg);
        if (it == m_map.end() || !it->second) {
            rw->status = uvm::UVM_NOT_OK;
            return;
        }
        rw->value[0] = it->second->read();
        rw->status   = uvm::UVM_IS_OK;
    }

private:
    std::map<const uvm::uvm_reg*, sc_core::sc_signal<uint32_t>*> m_map;
};

class reg_aon_ctrl_t : public uvm::uvm_reg {
public:
    uvm::uvm_reg_field* val = nullptr;

    explicit reg_aon_ctrl_t(const std::string& name = "reg_aon_ctrl")
      : uvm::uvm_reg(name, 32, uvm::UVM_NO_COVERAGE) {}

    void build() {
        val = uvm::uvm_reg_field::type_id::create("val");
        val->configure(this, 32, 0, "RW", false, 0x000000A0u, true, false, true);
    }
};

class reg_ret_cfg_t : public uvm::uvm_reg {
public:
    uvm::uvm_reg_field* mode    = nullptr;
    uvm::uvm_reg_field* cfg_val = nullptr;

    explicit reg_ret_cfg_t(const std::string& name = "reg_ret_cfg")
      : uvm::uvm_reg(name, 32, uvm::UVM_NO_COVERAGE) {}

    void build() {
        mode = uvm::uvm_reg_field::type_id::create("mode");
        mode->configure(this, 8, 0, "RW", false, 0x11u, true, false, true);

        cfg_val = uvm::uvm_reg_field::type_id::create("cfg_val");
        cfg_val->configure(this, 24, 8, "RW", false, 0x000000u, true, false, true);
    }
};

class reg_scalar_32_t : public uvm::uvm_reg {
public:
    uvm::uvm_reg_field* data = nullptr;

    reg_scalar_32_t(const std::string& name, uint32_t rst_val)
      : uvm::uvm_reg(name, 32, uvm::UVM_NO_COVERAGE), m_rst_val(rst_val) {}

    void build() {
        data = uvm::uvm_reg_field::type_id::create("data");
        data->configure(this, 32, 0, "RW", false, m_rst_val, true, false, true);
    }

private:
    uint32_t m_rst_val = 0;
};

class ral_soc_block : public uvm::uvm_reg_block {
public:
    reg_aon_ctrl_t*  reg_aon_ctrl = nullptr;
    reg_ret_cfg_t*   reg_ret_cfg  = nullptr;
    reg_scalar_32_t* reg_scratch  = nullptr;
    reg_scalar_32_t* reg_status   = nullptr;
    uvm::uvm_reg_map* default_map = nullptr;

    explicit ral_soc_block(const std::string& name = "ral_soc")
      : uvm::uvm_reg_block(name, uvm::UVM_NO_COVERAGE) {}

    void build(signal_reg_backdoor* bkdr, ral_dut_top& top) {
        add_hdl_path("top");

        default_map = create_map("default_map", 0x0, 4, uvm::UVM_LITTLE_ENDIAN);

        reg_aon_ctrl = new reg_aon_ctrl_t("reg_aon_ctrl");
        reg_aon_ctrl->configure(this, nullptr, "u_aon.aon_ctrl_q");
        reg_aon_ctrl->build();
        reg_aon_ctrl->set_backdoor(bkdr);
        default_map->add_reg(reg_aon_ctrl, 0x00, "RW");
        bkdr->bind_reg(reg_aon_ctrl, &top.u_aon.aon_ctrl_q);

        reg_ret_cfg = new reg_ret_cfg_t("reg_ret_cfg");
        reg_ret_cfg->configure(this, nullptr, "u_core.ret_cfg_q");
        reg_ret_cfg->build();
        reg_ret_cfg->set_backdoor(bkdr);
        default_map->add_reg(reg_ret_cfg, 0x04, "RW");
        bkdr->bind_reg(reg_ret_cfg, &top.u_core.ret_cfg_q);

        reg_scratch = new reg_scalar_32_t("reg_scratch", 0x00001234u);
        reg_scratch->configure(this, nullptr, "u_core.scratch_q");
        reg_scratch->build();
        reg_scratch->set_backdoor(bkdr);
        default_map->add_reg(reg_scratch, 0x08, "RW");
        bkdr->bind_reg(reg_scratch, &top.u_core.scratch_q);

        reg_status = new reg_scalar_32_t("reg_status", 0x00005678u);
        reg_status->configure(this, nullptr, "u_core.status_q");
        reg_status->build();
        reg_status->set_backdoor(bkdr);
        default_map->add_reg(reg_status, 0x0C, "RW");
        bkdr->bind_reg(reg_status, &top.u_core.status_q);

        lock_model();
        reset("HARD");
    }
};

constexpr const char* kUvmRalUpf = R"UPF(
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

    create_power_domain PD_AON  -include_scope -supply {primary SS_AON}
    create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}

    create_power_switch SW_CORE -domain PD_CORE \
        -input_supply_port  {vin  VDD_AON} \
        -output_supply_port {vout VDD_CORE} \
        -control_port       {en   pwr_en} \
        -on_state           {ON   vin {en}} \
        -off_state          {OFF  {!en}}

    set_isolation ISO_CORE -domain PD_CORE \
        -isolation_supply_set SS_AON \
        -clamp_value 0 \
        -elements {u_core/dout} \
        -isolation_signal iso_en -isolation_sense high

    set_retention RET_CORE -domain PD_CORE \
        -retention_supply_set SS_AON \
        -elements {u_core/ret_cfg_q}
    set_retention_control RET_CORE -domain PD_CORE \
        -save_signal    {ret_save posedge} \
        -restore_signal {ret_restore posedge}
)UPF";

int run_case_uvm_ral_power_collapse() {
    sc_core::sc_report_handler::set_actions(
        sc_lp::SCLP_ID_RAL_CORRUPT_, sc_core::SC_LOG | sc_core::SC_DISPLAY);

    // Ensure UVM root sc_module is instantiated during elaboration before sc_start()
    (void)uvm::uvm_root::get();

    ral_dut_top         top{"top"};
    signal_reg_backdoor bkdr{"bkdr"};
    ral_soc_block       ral{"ral_soc"};
    ral.build(&bkdr, top);

    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    SCLP_CHECK(sc_lp::upf::load_upf_string(kUvmRalUpf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    // Trigger elaboration + initial power-network evaluation
    sc_core::sc_start(10, sc_core::SC_NS);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_AON") == sc_lp::simstate_e::NORMAL);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);

    // Verify auto-discovery of all 4 RAL registers and exact domain/retention classification
    const auto& entries = sc_lp::bridge::sclp_uvm_ral_manager::instance().entries;
    SCLP_CHECK(entries.size() == 4u);

    auto find_entry = [&](const uvm::uvm_reg* rg) -> const sc_lp::bridge::sclp_uvm_ral_manager::reg_entry* {
        for (const auto& e : entries) {
            if (e->reg == rg) return e.get();
        }
        return nullptr;
    };

    const auto* e_aon     = find_entry(ral.reg_aon_ctrl);
    const auto* e_ret     = find_entry(ral.reg_ret_cfg);
    const auto* e_scratch = find_entry(ral.reg_scratch);
    const auto* e_status  = find_entry(ral.reg_status);
    SCLP_CHECK(e_aon != nullptr && e_aon->domain == "PD_AON" && !e_aon->is_retained);
    SCLP_CHECK(e_ret != nullptr && e_ret->domain == "PD_CORE" && e_ret->is_retained);
    SCLP_CHECK(e_scratch != nullptr && e_scratch->domain == "PD_CORE" && !e_scratch->is_retained);
    SCLP_CHECK(e_status != nullptr && e_status->domain == "PD_CORE" && !e_status->is_retained);

    // Program all 4 registers via UVM RAL write (updates DUT signals + RAL mirrors)
    uvm::uvm_status_e   st  = uvm::UVM_NOT_OK;
    uvm::uvm_reg_data_t val = 0;

    ral.reg_aon_ctrl->write(st, 0xA0A01234u, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    ral.reg_ret_cfg->write(st, 0xCAFE0042u, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    ral.reg_scratch->write(st, 0xDEADBEAFu, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    ral.reg_status->write(st, 0xFEEDF00Du, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);

    sc_core::sc_start(10, sc_core::SC_NS);

    // Confirm mirrors & clean pre-collapse reads
    SCLP_CHECK(ral.reg_aon_ctrl->get_mirrored_value().to_uint64() == 0xA0A01234u);
    SCLP_CHECK(ral.reg_ret_cfg->get_mirrored_value().to_uint64() == 0xCAFE0042u);
    SCLP_CHECK(ral.reg_ret_cfg->mode->get_mirrored_value().to_uint64() == 0x42u);
    SCLP_CHECK(ral.reg_ret_cfg->cfg_val->get_mirrored_value().to_uint64() == 0xCAFE00u);
    SCLP_CHECK(ral.reg_scratch->get_mirrored_value().to_uint64() == 0xDEADBEAFu);
    SCLP_CHECK(ral.reg_status->get_mirrored_value().to_uint64() == 0xFEEDF00Du);

    ral.reg_ret_cfg->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0xCAFE0042u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 0);

    // 1. Clean power-down of PD_CORE: isolate -> retention save -> switch OFF
    top.iso_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.ret_save.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.ret_save.write(false);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);

    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);
    SCLP_CHECK(e_ret->has_saved_mirror && e_ret->saved_mirror.to_uint64() == 0xCAFE0042u);
    SCLP_CHECK(e_ret->corrupt_uninit);
    SCLP_CHECK(e_scratch->corrupt_uninit);
    SCLP_CHECK(e_status->corrupt_uninit);
    SCLP_CHECK(!e_aon->corrupt_uninit);

    // Non-retained RTL signals must be corrupted to ALL_ONES while PD_CORE is OFF
    SCLP_CHECK(top.u_core.scratch_q.read() == 0xFFFFFFFFu);
    SCLP_CHECK(top.u_core.status_q.read() == 0xFFFFFFFFu);

    // Always-on register remains readable with zero SCLP_ID_RAL_CORRUPT_
    ral.reg_aon_ctrl->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0xA0A01234u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 0);

    // 2. Wake up PD_CORE: switch ON -> EXIT_CORRUPT -> retention restore -> release ISO
    top.pwr_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::NORMAL);

    // Immediately after EXIT_CORRUPT, non-retained registers reset their RAL mirror to HARD reset!
    SCLP_CHECK(ral.reg_scratch->get_mirrored_value().to_uint64() == 0x00001234u);
    SCLP_CHECK(ral.reg_status->get_mirrored_value().to_uint64() == 0x00005678u);
    SCLP_CHECK(e_scratch->corrupt_uninit);
    SCLP_CHECK(e_status->corrupt_uninit);

    // Pulse retention restore -> restores retained RTL signal AND retained RAL mirror + clears guard
    top.ret_restore.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_core::sc_start(5, sc_core::SC_NS);

    // 3. Retained register & its fields: mirror preserved and clean read with 0 errors
    SCLP_CHECK(!e_ret->corrupt_uninit);
    SCLP_CHECK(ral.reg_ret_cfg->get_mirrored_value().to_uint64() == 0xCAFE0042u);
    SCLP_CHECK(ral.reg_ret_cfg->mode->get_mirrored_value().to_uint64() == 0x42u);
    SCLP_CHECK(ral.reg_ret_cfg->cfg_val->get_mirrored_value().to_uint64() == 0xCAFE00u);
    ral.reg_ret_cfg->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0xCAFE0042u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 0);

    // 4. Non-retained reg_scratch: reading BEFORE re-init MUST trigger SCLP_ID_RAL_CORRUPT_!
    ral.reg_scratch->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    // Re-initialize reg_scratch via normal-mode write -> post_write clears corrupt_uninit!
    ral.reg_scratch->write(st, 0x13572468u, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(!e_scratch->corrupt_uninit);
    sc_core::sc_start(5, sc_core::SC_NS);

    // Subsequent read succeeds cleanly with NO additional SCLP_ID_RAL_CORRUPT_
    ral.reg_scratch->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0x13572468u);
    SCLP_CHECK(ral.reg_scratch->get_mirrored_value().to_uint64() == 0x13572468u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    // 5. Non-retained reg_status: uninitialized read triggers SCLP_ID_RAL_CORRUPT_, then
    //    notify_uvm_domain_por("PD_CORE") clears corrupt_uninit cleanly for POR recovery!
    SCLP_CHECK(e_status->corrupt_uninit);
    ral.reg_status->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 2);

    // Simulate domain POR restoring RTL reset value + notifying RAL bridge
    top.u_core.status_q.write(0x00005678u);
    sc_lp::bridge::notify_uvm_domain_por("PD_CORE");
    SCLP_CHECK(!e_status->corrupt_uninit);
    sc_core::sc_start(5, sc_core::SC_NS);

    ral.reg_status->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0x00005678u);
    SCLP_CHECK(ral.reg_status->get_mirrored_value().to_uint64() == 0x00005678u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 2);

    sc_core::sc_stop();
    return 0;
}

int run_case_uvm_ral_retention_hazard() {
    sc_core::sc_report_handler::set_actions(
        sc_lp::SCLP_ID_RAL_CORRUPT_, sc_core::SC_LOG | sc_core::SC_DISPLAY);
    sc_core::sc_report_handler::set_actions(
        sc_lp::SCLP_ID_RET_HAZARD_, sc_core::SC_LOG | sc_core::SC_DISPLAY);

    // Ensure UVM root sc_module is instantiated during elaboration before sc_start()
    (void)uvm::uvm_root::get();

    ral_dut_top         top{"top"};
    signal_reg_backdoor bkdr{"bkdr"};
    ral_soc_block       ral{"ral_soc"};
    ral.build(&bkdr, top);

    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    SCLP_CHECK(sc_lp::upf::load_upf_string(kUvmRalUpf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    sc_core::sc_start(10, sc_core::SC_NS);

    uvm::uvm_status_e   st  = uvm::UVM_NOT_OK;
    uvm::uvm_reg_data_t val = 0;

    ral.reg_ret_cfg->write(st, 0x55AA33CCu, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    sc_core::sc_start(5, sc_core::SC_NS);

    // Collapse PD_CORE WITHOUT asserting ret_save, then attempt ret_restore on wake -> RETENTION_HAZARD!
    top.iso_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);
    SCLP_CHECK(sc_lp::upf::get_domain_simstate("PD_CORE") == sc_lp::simstate_e::CORRUPT);

    top.pwr_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.ret_restore.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    top.ret_restore.write(false);
    top.iso_en.write(false);
    sc_core::sc_start(5, sc_core::SC_NS);

    // Kernel must have emitted SCLP_ID_RET_HAZARD_
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RET_HAZARD_) >= 1);

    // Even the retained register must now flag SCLP_ID_RAL_CORRUPT_ on read!
    ral.reg_ret_cfg->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    // Re-writing while NORMAL re-syncs the register cleanly
    ral.reg_ret_cfg->write(st, 0x11223344u, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK);
    sc_core::sc_start(5, sc_core::SC_NS);

    ral.reg_ret_cfg->read(st, val, uvm::UVM_BACKDOOR);
    SCLP_CHECK(st == uvm::UVM_IS_OK && val.to_uint64() == 0x11223344u);
    SCLP_CHECK(ral.reg_ret_cfg->get_mirrored_value().to_uint64() == 0x11223344u);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_RAL_CORRUPT_) == 1);

    sc_core::sc_stop();
    return 0;
}

#endif // SCLP_TEST_WITH_UVM

// ============================================================================
// Part B: CRAVE Constrained-Random PST Bridge Tests
// ============================================================================
#ifdef SCLP_TEST_WITH_CRAVE

using pst_sample_t = std::tuple<uint32_t, uint32_t, uint32_t>;

int run_case_crave_pst_randomization() {
    // 1. Dynamic num_pst_states bounds & multi-sample coverage
    crave::set_global_seed(0x20260707u);
    {
        sc_lp::bridge::sclp_pst_rand_item item{"pst_item_4"};
        item.num_pst_states = 4u;

        std::set<uint32_t> seen_states;
        std::set<uint32_t> seen_retain;
        std::set<uint32_t> seen_dwell;

        for (int i = 0; i < 80; ++i) {
            SCLP_CHECK(item.randomize());
            const uint32_t st  = item.target_pst_idx;
            const uint32_t ret = item.retain_state;
            const uint32_t dw  = item.dwell_cycles;

            SCLP_CHECK(st < 4u);
            SCLP_CHECK(ret <= 1u);
            SCLP_CHECK(dw >= 2u && dw <= 8u);

            seen_states.insert(st);
            seen_retain.insert(ret);
            seen_dwell.insert(dw);
        }

        // All 4 legal PST states, both retain modes, and rich dwell spread must be hit
        SCLP_CHECK(seen_states.size() == 4u);
        SCLP_CHECK(seen_retain.size() == 2u);
        SCLP_CHECK(seen_dwell.size() >= 4u);

        // Dynamically shrink num_pst_states to 2 via crave::reference() and verify no state >= 2
        item.num_pst_states = 2u;
        std::set<uint32_t> shrunk_states;
        for (int i = 0; i < 40; ++i) {
            SCLP_CHECK(item.randomize());
            const uint32_t st = item.target_pst_idx;
            SCLP_CHECK(st < 2u);
            shrunk_states.insert(st);
        }
        SCLP_CHECK(shrunk_states.size() == 2u);

        // Illegal state / out-of-bounds constraints MUST be unsatisfiable!
        SCLP_CHECK(!item.randomize_with(item.target_pst_idx() == 2u));
        SCLP_CHECK(!item.randomize_with(item.target_pst_idx() == 3u));
        SCLP_CHECK(!item.randomize_with(item.retain_state() == 2u));
        SCLP_CHECK(!item.randomize_with(item.dwell_cycles() == 1u));
        SCLP_CHECK(!item.randomize_with(item.dwell_cycles() == 9u));

        // Zero legal PST states => c_bounds (target_pst_idx < 0) is UNSAT
        item.num_pst_states = 0u;
        SCLP_CHECK(!item.randomize());
    }

    // 2. Constrained legal PST transition graph: 0 (S_RUN) <-> 1 (S_RET) <-> 2 (S_OFF)
    //    Direct 0 -> 2 and 2 -> 0 jumps are ILLEGAL and must never be generated!
    {
        crave::set_global_seed(0x18012026u);
        sc_lp::bridge::sclp_pst_rand_item item{"pst_graph"};
        item.num_pst_states = 3u;

        const std::array<std::vector<uint32_t>, 3> legal_next = {{
            {0u, 1u},      // from 0 (S_RUN)
            {0u, 1u, 2u},  // from 1 (S_RET)
            {1u, 2u}       // from 2 (S_OFF)
        }};

        uint32_t                             cur = 0u;
        std::set<uint32_t>                   visited_states{cur};
        std::set<std::pair<uint32_t, uint32_t>> visited_edges;

        for (int step = 0; step < 80; ++step) {
            const auto& allowed = legal_next[cur];
            SCLP_CHECK(item.randomize_with(
                crave::inside(item.target_pst_idx(), allowed),
                crave::if_then(item.target_pst_idx() == 2u, item.retain_state() == 0u)));

            const uint32_t nxt = item.target_pst_idx;
            const uint32_t ret = item.retain_state;
            const uint32_t dw  = item.dwell_cycles;

            SCLP_CHECK(nxt < 3u);
            SCLP_CHECK(ret <= 1u);
            SCLP_CHECK(dw >= 2u && dw <= 8u);
            // Forbidden direct jumps must NEVER occur
            SCLP_CHECK(!(cur == 0u && nxt == 2u));
            SCLP_CHECK(!(cur == 2u && nxt == 0u));
            if (nxt == 2u) {
                SCLP_CHECK(ret == 0u);
            }

            visited_states.insert(nxt);
            visited_edges.insert({cur, nxt});
            cur = nxt;
        }

        // All 3 legal states and all 4 cross-state legal transitions covered
        SCLP_CHECK(visited_states.size() == 3u);
        SCLP_CHECK(visited_edges.count({0u, 1u}) == 1u);
        SCLP_CHECK(visited_edges.count({1u, 2u}) == 1u);
        SCLP_CHECK(visited_edges.count({2u, 1u}) == 1u);
        SCLP_CHECK(visited_edges.count({1u, 0u}) == 1u);
        SCLP_CHECK(visited_edges.count({0u, 2u}) == 0u);
        SCLP_CHECK(visited_edges.count({2u, 0u}) == 0u);
    }

    // 3. Deterministic seeding reproducibility & seed sensitivity
    auto sample_sequence = [](unsigned int seed) -> std::vector<pst_sample_t> {
        crave::set_global_seed(seed);
        sc_lp::bridge::sclp_pst_rand_item item{"pst_seed_item"};
        item.num_pst_states = 4u;
        std::vector<pst_sample_t> out;
        out.reserve(24);
        for (int i = 0; i < 24; ++i) {
            if (!item.randomize()) return {};
            out.emplace_back(
                static_cast<uint32_t>(item.target_pst_idx),
                static_cast<uint32_t>(item.retain_state),
                static_cast<uint32_t>(item.dwell_cycles));
        }
        return out;
    };

    const auto seq_a = sample_sequence(0xC0FFEEu);
    const auto seq_b = sample_sequence(0xC0FFEEu);
    const auto seq_c = sample_sequence(0xBAD5EEDu);

    SCLP_CHECK(seq_a.size() == 24u);
    SCLP_CHECK(seq_a == seq_b);
    SCLP_CHECK(seq_c.size() == 24u);
    SCLP_CHECK(seq_c != seq_a);

    return 0;
}

SC_MODULE(crave_pst_worker) {
    sc_core::sc_in<bool>         clk{"clk"};
    sc_core::sc_out<uint32_t>    dout{"dout"};
    sc_core::sc_signal<uint32_t> cnt_q{"cnt_q", 0u};

    SC_CTOR(crave_pst_worker) {
        SC_METHOD(tick_p);
        sensitive << clk.pos();
        dont_initialize();
    }

    void tick_p() {
        const uint32_t nxt = cnt_q.read() + 1u;
        cnt_q.write(nxt);
        dout.write(nxt);
    }
};

SC_MODULE(crave_pst_top) {
    sc_core::sc_clock            clk{"clk", 10, sc_core::SC_NS};
    sc_core::sc_signal<bool>     iso_en{"iso_en", false};
    sc_core::sc_signal<uint32_t> dout{"dout"};
    crave_pst_worker             u_wrk{"u_wrk"};

    SC_CTOR(crave_pst_top) {
        u_wrk.clk(clk);
        u_wrk.dout(dout);
    }
};

int run_case_crave_pst_sim_drive() {
    sc_core::sc_report_handler::set_actions(
        sc_lp::SCLP_ID_PST_ILLEGAL_, sc_core::SC_LOG | sc_core::SC_DISPLAY);

    const char* pst_upf = R"UPF(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VDD_SUB -direction in
        create_supply_port VSS     -direction in

        add_port_state VDD_AON -state {ON_0V9  0.90}
        add_port_state VDD_SUB -state {RUN_0V9 0.90} -state {RET_0V6 0.60} -state {OFF off}
        add_port_state VSS     -state {GND     0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_SUB
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VDD_SUB -ports {VDD_SUB}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_SUB -function {power VDD_SUB} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_SUB -elements {u_wrk} -supply {primary SS_SUB}

        create_pst PST_SOC -supplies {VDD_AON VDD_SUB}
        add_pst_state S_RUN -pst PST_SOC -state {ON_0V9 RUN_0V9}
        add_pst_state S_RET -pst PST_SOC -state {ON_0V9 RET_0V6}
        add_pst_state S_OFF -pst PST_SOC -state {ON_0V9 OFF}

        # Legal graph: S_RUN <-> S_RET <-> S_OFF (direct S_RUN <-> S_OFF is illegal)
        add_pst_transition T_R2RET  -pst PST_SOC -from {S_RUN} -to {S_RET}
        add_pst_transition T_RET2O  -pst PST_SOC -from {S_RET} -to {S_OFF}
        add_pst_transition T_O2RET  -pst PST_SOC -from {S_OFF} -to {S_RET}
        add_pst_transition T_RET2R  -pst PST_SOC -from {S_RET} -to {S_RUN}
        add_pst_transition T_NOSKIP -pst PST_SOC -from {S_RUN S_OFF} -to {S_OFF S_RUN} -illegal

        set_isolation ISO_SUB -domain PD_SUB \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {u_wrk/dout} \
            -isolation_signal iso_en -isolation_sense high

        set_level_shifter LS_SUB -domain PD_SUB \
            -applies_to outputs \
            -rule both \
            -location parent \
            -elements {u_wrk/dout}
    )UPF";

    crave_pst_top top{"top"};
    SCLP_CHECK(sc_lp::upf::load_upf_string(pst_upf));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_AON", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.90));
    SCLP_CHECK(sc_lp::upf::supply_on("VSS", 0.0));

    sc_core::sc_start(10, sc_core::SC_NS);
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_RUN");
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) == 0);

    // Drive 40 CRAVE-constrained legal transitions into live SystemC simulation
    crave::set_global_seed(0x51C01801u);
    sc_lp::bridge::sclp_pst_rand_item item{"pst_sim_item"};
    item.num_pst_states = 3u;

    const std::array<const char*, 3>           state_names = {"S_RUN", "S_RET", "S_OFF"};
    const std::array<std::vector<uint32_t>, 3> legal_next  = {{
        {0u, 1u},
        {0u, 1u, 2u},
        {1u, 2u}
    }};

    uint32_t              cur = 0u;
    std::set<std::string> visited_sim_states{"S_RUN"};

    for (int step = 0; step < 40; ++step) {
        const auto& allowed = legal_next[cur];
        SCLP_CHECK(item.randomize_with(crave::inside(item.target_pst_idx(), allowed)));

        const uint32_t nxt = item.target_pst_idx;
        const uint32_t dw  = item.dwell_cycles;
        SCLP_CHECK(nxt < 3u);
        SCLP_CHECK(dw >= 2u && dw <= 8u);

        if (nxt == 2u) {
            // Assert isolation before cutting VDD_SUB
            top.iso_en.write(true);
            sc_core::sc_start(5, sc_core::SC_NS);
            SCLP_CHECK(sc_lp::upf::supply_off("VDD_SUB"));
        } else if (nxt == 1u) {
            if (cur == 2u) {
                SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.60));
                sc_core::sc_start(5, sc_core::SC_NS);
                top.iso_en.write(false);
            } else {
                SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.60));
            }
        } else {
            SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.90));
            top.iso_en.write(false);
        }

        sc_core::sc_start(static_cast<double>(dw) * 10.0, sc_core::SC_NS);

        const std::string active = sc_lp::upf::get_active_pst_state("PST_SOC");
        SCLP_CHECK(active == state_names[nxt]);
        SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) == 0);

        visited_sim_states.insert(active);
        cur = nxt;
    }

    SCLP_CHECK(visited_sim_states.count("S_RUN") == 1u);
    SCLP_CHECK(visited_sim_states.count("S_RET") == 1u);
    SCLP_CHECK(visited_sim_states.count("S_OFF") == 1u);

    // Negative control: force an illegal direct S_RUN -> S_OFF transition and confirm
    // the UPF PST transition checker WAS armed and catches it!
    if (cur == 2u) {
        SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.60));
        sc_core::sc_start(10, sc_core::SC_NS);
        top.iso_en.write(false);
        cur = 1u;
    }
    if (cur == 1u) {
        SCLP_CHECK(sc_lp::upf::supply_on("VDD_SUB", 0.90));
        sc_core::sc_start(10, sc_core::SC_NS);
        cur = 0u;
    }
    SCLP_CHECK(sc_lp::upf::get_active_pst_state("PST_SOC") == "S_RUN");
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) == 0);

    top.iso_en.write(true);
    sc_core::sc_start(5, sc_core::SC_NS);
    SCLP_CHECK(sc_lp::upf::supply_off("VDD_SUB"));
    sc_core::sc_start(10, sc_core::SC_NS);
    SCLP_CHECK(sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) >= 1);

    sc_core::sc_stop();
    return 0;
}

#endif // SCLP_TEST_WITH_CRAVE

} // namespace

int sc_main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            const char* c = argv[i + 1];
#ifdef SCLP_TEST_WITH_UVM
            if (std::strcmp(c, "uvm_ral_power_collapse") == 0) {
                return run_case_uvm_ral_power_collapse();
            }
            if (std::strcmp(c, "uvm_ral_retention_hazard") == 0) {
                return run_case_uvm_ral_retention_hazard();
            }
#endif
#ifdef SCLP_TEST_WITH_CRAVE
            if (std::strcmp(c, "crave_pst_randomization") == 0) {
                return run_case_crave_pst_randomization();
            }
            if (std::strcmp(c, "crave_pst_sim_drive") == 0) {
                return run_case_crave_pst_sim_drive();
            }
#endif
            std::cerr << "Unknown or disabled --case: " << c << std::endl;
            return 2;
        }
    }

#ifdef SCLP_TEST_WITH_CRAVE
    return run_case_crave_pst_randomization();
#elif defined(SCLP_TEST_WITH_UVM)
    return run_case_uvm_ral_power_collapse();
#else
    return 0;
#endif
}
