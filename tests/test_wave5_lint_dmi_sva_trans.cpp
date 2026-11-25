/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  test_wave5_lint_dmi_sva_trans.cpp -- Verification of P0 & P1 enhancements:
    1. Reverse-order explicit bridge header inclusion (<systemc-lp> BEFORE
       <sysc_lp/bridges/fc4sc_sva.h> and <sysc_lp/bridges/tlm.h>).
    2. Time-zero static LP sign-off lint (`--lp-lint` / `--lp-lint=error`):
       LINT_ISO_MISSING, LINT_ISO_SELF_SUPPLY, LINT_RET_SUPPLY_OFF,
       LINT_LS_MISSING, and LINT_LS_REDUNDANT (+ 0 warnings on clean UPF).
    3. TLM-2.0 `sclp_tlm_domain_guard` automatic DMI pointer invalidation on
       `ENTER_CORRUPT` (`invalidate_direct_mem_ptr`) and `gate_dmi` refusal.
    4. IEEE 1801 `add_power_state -transition` & `add_pst_transition` legality
       enforcement + 100% legal-only FC4SC PST transition coverage.
    5. `SCLP_ASSERT_DOMAIN_PROPERTY` off-domain FC4SC SVA suspension during
       `CORRUPT_JITTER` (`fail_count() == 0`, `disabled_count() > 0`) and
       automatic re-arming on wakeup.
    6. IEEE 1801 `set_simstate_behavior DISABLE` (domain-level and per-element).

 *****************************************************************************/

// Deliberately include <systemc-lp> FIRST before any FC4SC or TLM headers to
// verify that explicit <sysc_lp/bridges/*.h> headers eliminate include-order fragility!
#include <systemc-lp>
#include <sysc_lp/bridges/tlm.h>
#ifdef SCLP_TEST_WITH_FC4SC
#include <sysc_lp/bridges/fc4sc_sva.h>
#endif

#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

namespace {

SC_MODULE(lint_and_sva_worker) {
    sc_core::sc_in<bool>      clk{"clk"};
    sc_core::sc_in<bool>      por_n{"por_n"};
    sc_core::sc_in<uint32_t>  din{"din"};
    sc_core::sc_in<bool>      inject_bad_odd{"inject_bad_odd"};
    sc_core::sc_out<uint32_t> iso_out{"iso_out"};
    sc_core::sc_out<uint32_t> uniso_out{"uniso_out"};

    sc_core::sc_signal<uint32_t> reg_even{"reg_even"};
    sc_core::sc_signal<uint32_t> ret_cfg_q{"ret_cfg_q"};
    sc_core::sc_signal<uint32_t> sticky_cal_q{"sticky_cal_q"};

    SC_CTOR(lint_and_sva_worker) {
        SC_METHOD(seq_p);
        sensitive << clk.pos();
        dont_initialize();

        SC_METHOD(comb_p);
        sensitive << reg_even << ret_cfg_q;
    }

    void seq_p() {
        if (!por_n.read()) {
            reg_even.write(0u);
            return;
        }
        const uint32_t base_even = (din.read() & ~1u);
        reg_even.write(inject_bad_odd.read() ? (base_even | 1u) : base_even);
        if (din.read() != 0u) {
            ret_cfg_q.write(din.read());
            sticky_cal_q.write(0xC0DEC0DEu);
        }
    }

    void comb_p() {
        iso_out.write(reg_even.read());
        uniso_out.write(ret_cfg_q.read());
    }
};

SC_MODULE(blackbox_ip) {
    sc_core::sc_in<bool>      clk{"clk"};
    sc_core::sc_out<uint32_t> heartbeat_o{"heartbeat_o"};
    sc_core::sc_signal<uint32_t> cnt_q{"cnt_q"};

    SC_CTOR(blackbox_ip) {
        SC_METHOD(tick_p);
        sensitive << clk.pos();
        dont_initialize();
    }

    void tick_p() {
        const uint32_t nxt = cnt_q.read() + 1u;
        cnt_q.write(nxt);
        heartbeat_o.write(nxt);
    }
};

SC_MODULE(tlm_guarded_sram) {
    tlm_utils::simple_target_socket<tlm_guarded_sram> sock{"sock"};
    sc_lp::sclp_tlm_domain_guard                      pwr_guard{"PD_WRK", false};
    uint8_t                                           mem[256]{};

    SC_CTOR(tlm_guarded_sram) {
        for (size_t i = 0; i < sizeof(mem); ++i) {
            mem[i] = static_cast<uint8_t>(0xA0u + (i & 0x0Fu));
        }
        sock.register_b_transport(this, &tlm_guarded_sram::b_transport);
        sock.register_get_direct_mem_ptr(this, &tlm_guarded_sram::get_direct_mem_ptr);
        pwr_guard.bind_target_socket(sock, 0x0, 0xFF);
    }

    void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time&) {
        if (!pwr_guard.check_and_gate(trans)) return;
        const auto addr = trans.get_address();
        const auto len  = trans.get_data_length();
        if (addr + len > sizeof(mem)) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return;
        }
        if (trans.is_write()) {
            std::memcpy(&mem[addr], trans.get_data_ptr(), len);
        } else {
            std::memcpy(trans.get_data_ptr(), &mem[addr], len);
        }
        trans.set_dmi_allowed(true);
        trans.set_response_status(tlm::TLM_OK_RESPONSE);
    }

    bool get_direct_mem_ptr(tlm::tlm_generic_payload& trans, tlm::tlm_dmi& dmi_data) {
        if (!pwr_guard.gate_dmi(trans, dmi_data)) return false;
        dmi_data.allow_read_write();
        dmi_data.set_dmi_ptr(mem);
        dmi_data.set_start_address(0x0);
        dmi_data.set_end_address(0xFF);
        return true;
    }
};

SC_MODULE(tlm_dmi_initiator) {
    tlm_utils::simple_initiator_socket<tlm_dmi_initiator> sock{"sock"};
    bool          dmi_valid     = false;
    sc_dt::uint64 last_inv_s    = 0;
    sc_dt::uint64 last_inv_e    = 0;
    unsigned      inv_callbacks = 0;
    tlm::tlm_dmi  cached_dmi;

    SC_CTOR(tlm_dmi_initiator) {
        sock.register_invalidate_direct_mem_ptr(this, &tlm_dmi_initiator::invalidate_direct_mem_ptr);
    }

    void invalidate_direct_mem_ptr(sc_dt::uint64 start_range, sc_dt::uint64 end_range) {
        dmi_valid  = false;
        last_inv_s = start_range;
        last_inv_e = end_range;
        ++inv_callbacks;
    }

    bool request_dmi(sc_dt::uint64 addr) {
        tlm::tlm_generic_payload trans;
        trans.set_read();
        trans.set_address(addr);
        tlm::tlm_dmi dmi;
        dmi_valid = sock->get_direct_mem_ptr(trans, dmi);
        if (dmi_valid) cached_dmi = dmi;
        return dmi_valid;
    }

    tlm::tlm_response_status read_word(sc_dt::uint64 addr, uint32_t& out) {
        tlm::tlm_generic_payload trans;
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        trans.set_read();
        trans.set_address(addr);
        trans.set_data_ptr(reinterpret_cast<unsigned char*>(&out));
        trans.set_data_length(sizeof(out));
        trans.set_streaming_width(sizeof(out));
        sock->b_transport(trans, delay);
        return trans.get_response_status();
    }
};

SC_MODULE(wave5_top) {
    sc_core::sc_clock            clk{"clk", 10, sc_core::SC_NS};
    sc_core::sc_signal<bool>     por_n{"por_n", true};
    sc_core::sc_signal<uint32_t> din{"din", 0x100u};
    sc_core::sc_signal<bool>     inject_bad_odd{"inject_bad_odd", false};
    sc_core::sc_signal<uint32_t> iso_wire{"iso_wire"};
    sc_core::sc_signal<uint32_t> uniso_wire{"uniso_wire"};
    sc_core::sc_signal<uint32_t> bb_heartbeat{"bb_heartbeat"};

    sc_core::sc_signal<bool>     pwr_en{"pwr_en", true};
    sc_core::sc_signal<bool>     iso_en{"iso_en", false};
    sc_core::sc_signal<bool>     ret_save{"ret_save", false};
    sc_core::sc_signal<bool>     ret_restore{"ret_restore", false};

    lint_and_sva_worker u_worker{"u_worker"};
    blackbox_ip         u_bb{"u_bb"};
    tlm_dmi_initiator   u_init{"u_init"};
    tlm_guarded_sram    u_sram{"u_sram"};

    SC_CTOR(wave5_top) {
        u_worker.clk(clk);
        u_worker.por_n(por_n);
        u_worker.din(din);
        u_worker.inject_bad_odd(inject_bad_odd);
        u_worker.iso_out(iso_wire);
        u_worker.uniso_out(uniso_wire);

        u_bb.clk(clk);
        u_bb.heartbeat_o(bb_heartbeat);

        u_init.sock.bind(u_sram.sock);
    }
};

// Case 1: Verify `--lp-lint` catches all 5 static UPF/PST/RTL lint categories at t=0
int run_static_lint_catch_case() {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_LINT_, sc_core::SC_LOG);
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_LS_VIOLATION_, sc_core::SC_LOG);

    const char* buggy_upf = R"(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_DVFS -direction in
        create_supply_port VDD_DROP -direction in
        create_supply_port VSS      -direction in

        add_port_state VDD_AON  -state {ON_0V9  0.90}
        add_port_state VDD_DVFS -state {NOM_0V9 0.90} -state {LP_0V75 0.75}
        add_port_state VDD_DROP -state {ON_0V9  0.90} -state {OFF off}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_DVFS
        create_supply_net VDD_DROP
        create_supply_net VDD_WRK
        create_supply_net VSS
        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_DVFS -ports {VDD_DVFS}
        connect_supply_net VDD_DROP -ports {VDD_DROP}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON  -function {power VDD_AON}  -function {ground VSS}
        create_supply_set SS_DROP -function {power VDD_DROP} -function {ground VSS}
        create_supply_set SS_WRK  -function {power VDD_WRK}  -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_WRK}
        create_power_domain PD_BB  -elements {u_bb}     -supply {primary SS_AON}

        create_power_switch SW_WRK -domain PD_WRK \
            -input_supply_port  {vin  VDD_DVFS} \
            -output_supply_port {vout VDD_WRK} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_pst PST_LINT -supplies {VDD_AON VDD_DVFS VDD_DROP}
        add_pst_state S_NOM -pst PST_LINT -state {ON_0V9 NOM_0V9 ON_0V9}
        add_pst_state S_LP  -pst PST_LINT -state {ON_0V9 LP_0V75 OFF}

        # Bug 1 (LINT_ISO_MISSING): u_worker/uniso_out is NOT isolated!
        # Bug 2 (LINT_ISO_SELF_SUPPLY): ISO_SELF uses -location self with NO AON isolation supply!
        set_isolation ISO_SELF -domain PD_WRK \
            -location self \
            -clamp_value 0 \
            -elements {u_worker/iso_out} \
            -isolation_signal iso_en -isolation_sense high

        # Bug 3 (LINT_RET_SUPPLY_OFF): RET_WRK uses SS_DROP which collapses to OFF in S_LP!
        set_retention RET_WRK -domain PD_WRK \
            -retention_supply_set SS_DROP \
            -elements {u_worker/ret_cfg_q} \
            -save_signal    {ret_save posedge} \
            -restore_signal {ret_restore posedge}

        # Bug 4 (LINT_LS_MISSING): PD_WRK (0.75V in S_LP) -> PD_AON (0.90V) has NO level shifter!
        # Bug 5 (LINT_LS_REDUNDANT): LS_NOOP is placed on PD_BB (0.90V -> 0.90V always)!
        set_level_shifter LS_NOOP -domain PD_BB -elements {u_bb/heartbeat_o} -rule both
    )";

    wave5_top top{"top"};
    if (!sc_lp::upf::load_upf_string(buggy_upf)) {
        std::cerr << "FAIL: buggy_upf parse failed\n";
        return 1;
    }

    sc_core::sc_start(sc_core::SC_ZERO_TIME);

    // Note: `--lp-lint` CLI flag triggers run_static_lint() at SC_POST_END_OF_ELABORATION!
    // Expect 9 findings across all 5 static lint categories:
    //   - 1 LINT_ISO_MISSING     (uniso_wire)
    //   - 1 LINT_ISO_SELF_SUPPLY (ISO_SELF)
    //   - 1 LINT_RET_SUPPLY_OFF  (RET_WRK)
    //   - 5 LINT_LS_MISSING      (3 inputs + 2 outputs of u_worker across S_LP 0.75V <-> 0.90V)
    //   - 1 LINT_LS_REDUNDANT    (LS_NOOP on fixed 0.90V PD_BB)
    const auto lint_cnt = sc_lp::upf::last_lint_count();
    const auto rep_cnt  = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_LINT_);
    if (lint_cnt != 9 || rep_cnt != 9) {
        std::cerr << "FAIL: expected 9 static lint findings across all 5 categories, got last_lint_count="
                  << lint_cnt << " report_count=" << rep_cnt << "\n";
        return 1;
    }
    return 0;
}

// Case 2: Clean UPF under `--lp-lint=error` + TLM-2.0 automatic DMI invalidation on collapse
int run_clean_lint_and_tlm_dmi_case() {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_LINT_, sc_core::SC_LOG);

    const char* clean_upf = R"(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON  -direction in
        create_supply_port VDD_DVFS -direction in
        create_supply_port VSS      -direction in

        add_port_state VDD_AON  -state {ON_0V9  0.90}
        add_port_state VDD_DVFS -state {NOM_0V9 0.90} -state {LP_0V75 0.75}
        add_port_state VSS      -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_DVFS
        create_supply_net VDD_WRK
        create_supply_net VSS
        connect_supply_net VDD_AON  -ports {VDD_AON}
        connect_supply_net VDD_DVFS -ports {VDD_DVFS}
        connect_supply_net VSS      -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_WRK -function {power VDD_WRK} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_WRK}

        create_power_switch SW_WRK -domain PD_WRK \
            -input_supply_port  {vin  VDD_DVFS} \
            -output_supply_port {vout VDD_WRK} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        create_pst PST_CLEAN -supplies {VDD_AON VDD_DVFS}
        add_pst_state S_NOM -pst PST_CLEAN -state {ON_0V9 NOM_0V9}
        add_pst_state S_LP  -pst PST_CLEAN -state {ON_0V9 LP_0V75}

        set_isolation ISO_WRK -domain PD_WRK \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {u_worker/iso_out u_worker/uniso_out} \
            -isolation_signal iso_en -isolation_sense high

        set_retention RET_WRK -domain PD_WRK \
            -retention_supply_set SS_AON \
            -elements {u_worker/ret_cfg_q} \
            -save_signal    {ret_save posedge} \
            -restore_signal {ret_restore posedge}

        set_level_shifter LS_WRK_OUT -domain PD_WRK \
            -applies_to outputs \
            -elements {u_worker/iso_out u_worker/uniso_out} \
            -rule low_to_high

        set_level_shifter LS_WRK_IN -domain PD_WRK \
            -applies_to inputs \
            -rule high_to_low
    )";

    wave5_top top{"top"};
    if (!sc_lp::upf::load_upf_string(clean_upf)) {
        return 1;
    }

    sc_core::sc_start(10, sc_core::SC_NS);

    if (sc_lp::upf::last_lint_count() != 0 ||
        sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_LINT_) != 0)
    {
        std::cerr << "FAIL: clean UPF produced unexpected lint findings\n";
        return 1;
    }

    // 1. Acquire TLM DMI while PD_WRK is NORMAL
    if (!top.u_init.request_dmi(0x10) || !top.u_init.dmi_valid) {
        std::cerr << "FAIL: DMI acquisition failed while PD_WRK was NORMAL\n";
        return 1;
    }
    uint32_t w = 0;
    if (top.u_init.read_word(0x0, w) != tlm::TLM_OK_RESPONSE) {
        std::cerr << "FAIL: b_transport failed while PD_WRK was NORMAL\n";
        return 1;
    }

    // 2. Isolate & collapse PD_WRK -> automatic DMI invalidation must fire on ENTER_CORRUPT!
    top.iso_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);

    if (top.u_init.dmi_valid || top.u_init.inv_callbacks != 1 ||
        top.u_sram.pwr_guard.dmi_invalidation_count() != 1 ||
        top.u_init.last_inv_s != 0x0 || top.u_init.last_inv_e != 0xFF)
    {
        std::cerr << "FAIL: TLM DMI invalidation did not fire automatically on ENTER_CORRUPT\n";
        return 1;
    }

    // 3. While OFF, both DMI re-acquisition and b_transport must be refused
    if (top.u_init.request_dmi(0x10)) {
        std::cerr << "FAIL: gate_dmi allowed DMI grant while PD_WRK was OFF\n";
        return 1;
    }
    if (top.u_init.read_word(0x0, w) != tlm::TLM_ADDRESS_ERROR_RESPONSE) {
        std::cerr << "FAIL: check_and_gate did not return TLM_ADDRESS_ERROR_RESPONSE while OFF\n";
        return 1;
    }

    // 4. Wake PD_WRK -> DMI and b_transport succeed again
    top.pwr_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.iso_en.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);

    if (!top.u_init.request_dmi(0x10) || top.u_init.read_word(0x0, w) != tlm::TLM_OK_RESPONSE) {
        std::cerr << "FAIL: TLM DMI / b_transport did not recover after PD_WRK wakeup\n";
        return 1;
    }
    return 0;
}

// Case 3: PST & `add_power_state -transition` legality + legal-only FC4SC coverage + off-domain SVA gating
int run_pst_transitions_and_domain_sva_case() {
    sc_core::sc_report_handler::set_actions(sc_lp::SCLP_ID_PST_ILLEGAL_, sc_core::SC_LOG);

    const char* trans_upf = R"(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VDD_SUB -direction in
        create_supply_port VSS     -direction in

        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VDD_SUB -state {RUN_0V9 0.90} -state {RET_0V6 partial 0.60} -state {OFF off}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_SUB
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VDD_SUB -ports {VDD_SUB}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
        create_supply_set SS_WRK -function {power VDD_SUB} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_WRK}

        add_power_state PD_WRK -domain \
            -state {RUN -supply_expr {power == `{FULL_ON, 0.90}}    -simstate NORMAL} \
            -state {RET -supply_expr {power == `{PARTIAL_ON, 0.60}} -simstate CORRUPT_STATE_ON_CHANGE} \
            -state {OFF -supply_expr {power == `{OFF}}              -simstate CORRUPT} \
            -transition {TR_ENTER_RET RUN RET} \
            -transition {TR_ENTER_OFF RET OFF} \
            -transition {TR_EXIT_OFF  OFF RET} \
            -transition {TR_EXIT_RET  RET RUN}

        create_pst PST_SYS -supplies {VDD_AON VDD_SUB}
        add_pst_state S_RUN -pst PST_SYS -state {ON_0V9 RUN_0V9}
        add_pst_state S_RET -pst PST_SYS -state {ON_0V9 RET_0V6}
        add_pst_state S_OFF -pst PST_SYS -state {ON_0V9 OFF}

        # Legal PST transitions: S_RUN <-> S_RET <-> S_OFF (direct S_RUN <-> S_OFF is illegal!)
        add_pst_transition T_R2RET -pst PST_SYS -from {S_RUN} -to {S_RET}
        add_pst_transition T_RET2O -pst PST_SYS -from {S_RET} -to {S_OFF}
        add_pst_transition T_O2RET -pst PST_SYS -from {S_OFF} -to {S_RET}
        add_pst_transition T_RET2R -pst PST_SYS -from {S_RET} -to {S_RUN}
        add_pst_transition T_NO_SKIP -pst PST_SYS -from {S_RUN S_OFF} -to {S_OFF S_RUN} -illegal

        set_isolation ISO_WRK -domain PD_WRK \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {u_worker/iso_out u_worker/uniso_out} \
            -isolation_signal iso_en -isolation_sense high
    )";

    wave5_top top{"top"};
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::CORRUPT_JITTER, 0x13579BDFULL);
    if (!sc_lp::upf::load_upf_string(trans_upf)) {
        return 1;
    }

#ifdef SCLP_TEST_WITH_FC4SC
    fc4sc::sva_options sva_opts;
    sva_opts.no_throw = true;
    // Domain-aware SVA: checks reg_even is always even (and !inject_bad_odd) when PD_WRK is NORMAL,
    // automatically suspending via disable_iff when PD_WRK enters RET/OFF!
    auto sva_h = SCLP_ASSERT_DOMAIN_PROPERTY(
        top.u_worker,
        "SVA_WRK_EVEN_INVARIANT",
        fc4sc::sva::posedge(top.clk),
        fc4sc::sva::pred([&]() -> bool {
            return ((top.u_worker.reg_even.read() & 1u) == 0u) && !top.inject_bad_odd.read();
        }),
        sva_opts);
#endif

    sc_lp::upf::supply_on("VDD_AON", 0.90);
    sc_lp::upf::supply_on("VDD_SUB", 0.90);
    sc_lp::upf::supply_on("VSS", 0.0);

    // 1. Run in S_RUN (NORMAL)
    sc_core::sc_start(20, sc_core::SC_NS);

    // 2. Legal S_RUN -> S_RET (isolate first, hold clock input steady, partial_on 0.60V)
    top.iso_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    sc_lp::upf::supply_partial_on("VDD_SUB", 0.60);
    sc_core::sc_start(10, sc_core::SC_NS);

    // 3. Legal S_RET -> S_OFF (CORRUPT_JITTER scrambles reg_even across 6 clock edges!)
    sc_lp::upf::supply_off("VDD_SUB");
    sc_core::sc_start(60, sc_core::SC_NS);

    // 4. Legal S_OFF -> S_RET -> S_RUN
    sc_lp::upf::supply_partial_on("VDD_SUB", 0.60);
    sc_core::sc_start(10, sc_core::SC_NS);
    sc_lp::upf::supply_on("VDD_SUB", 0.90);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.iso_en.write(false);
    sc_core::sc_start(20, sc_core::SC_NS);

    if (sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_) != 0) {
        std::cerr << "FAIL: legal transition sequence S_RUN->S_RET->S_OFF->S_RET->S_RUN raised PST_ILLEGAL\n";
        return 1;
    }

#ifdef SCLP_TEST_WITH_FC4SC
    fc4sc::sc_flush_sva();
    const double st_cov = sc_lp::bridge::sclp_fc4sc_manager::instance().get_pst_state_coverage("PST_SYS");
    const double tr_cov = sc_lp::bridge::sclp_fc4sc_manager::instance().get_pst_transition_coverage("PST_SYS");
    if (std::abs(st_cov - 100.0) > 1e-6 || std::abs(tr_cov - 100.0) > 1e-6) {
        std::cerr << "FAIL: expected 100% legal PST state & transition coverage, got state="
                  << st_cov << "% trans=" << tr_cov << "%\n";
        return 1;
    }
    if (sva_h.fail_count() != 0 || sva_h.disabled_count() == 0) {
        std::cerr << "FAIL: SCLP_ASSERT_DOMAIN_PROPERTY did not suspend cleanly during OFF jitter: fail="
                  << sva_h.fail_count() << " disabled=" << sva_h.disabled_count() << "\n";
        return 1;
    }

    // Prove SCLP_ASSERT_DOMAIN_PROPERTY re-armed after wakeup by injecting a real NORMAL-mode violation!
    top.inject_bad_odd.write(true);
    sc_core::sc_start(20, sc_core::SC_NS);
    top.inject_bad_odd.write(false);
    sc_core::sc_start(10, sc_core::SC_NS);
    fc4sc::sc_flush_sva();
    if (sva_h.fail_count() == 0) {
        std::cerr << "FAIL: SCLP_ASSERT_DOMAIN_PROPERTY did not re-arm to catch NORMAL-mode violation\n";
        return 1;
    }
#endif

    // 5. Trigger an ILLEGAL direct jump S_RUN -> S_OFF (skipping S_RET)!
    top.iso_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    const auto illegal_before = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_);
    sc_lp::upf::supply_off("VDD_SUB");
    sc_core::sc_start(10, sc_core::SC_NS);
    const auto illegal_after = sc_core::sc_report_handler::get_count(sc_lp::SCLP_ID_PST_ILLEGAL_);

    if (illegal_after <= illegal_before) {
        std::cerr << "FAIL: illegal direct jump S_RUN -> S_OFF was not caught by transition checker\n";
        return 1;
    }

    sc_core::sc_stop();
    return 0;
}

// Case 4: IEEE 1801 `set_simstate_behavior DISABLE` (domain-wide & per-element)
int run_simstate_behavior_disable_case() {
    const char* sb_upf = R"(
        upf_version 3.1
        set_design_top top

        create_supply_port VDD_AON -direction in
        create_supply_port VSS     -direction in
        add_port_state VDD_AON -state {ON_0V9 0.90}
        add_port_state VSS     -state {GND 0.0}

        create_supply_net VDD_AON
        create_supply_net VDD_GATED
        create_supply_net VSS
        connect_supply_net VDD_AON -ports {VDD_AON}
        connect_supply_net VSS     -ports {VSS}

        create_supply_set SS_AON   -function {power VDD_AON}   -function {ground VSS}
        create_supply_set SS_GATED -function {power VDD_GATED} -function {ground VSS}

        create_power_domain PD_AON -include_scope -supply {primary SS_AON}
        create_power_domain PD_WRK -elements {u_worker} -supply {primary SS_GATED}
        create_power_domain PD_BB  -elements {u_bb}     -supply {primary SS_GATED}

        create_power_switch SW_GATED -domain PD_WRK \
            -input_supply_port  {vin  VDD_AON} \
            -output_supply_port {vout VDD_GATED} \
            -control_port       {en   pwr_en} \
            -on_state           {ON   vin {en}} \
            -off_state          {OFF  {!en}}

        set_isolation ISO_WRK -domain PD_WRK \
            -isolation_supply_set SS_AON \
            -clamp_value 0 \
            -elements {u_worker/iso_out u_worker/uniso_out} \
            -isolation_signal iso_en -isolation_sense high

        # Suppress corruption on black-box IP domain PD_BB and on sticky_cal_q inside PD_WRK!
        set_simstate_behavior DISABLE -domain PD_BB
        set_simstate_behavior DISABLE -elements {u_worker/sticky_cal_q}
    )";

    wave5_top top{"top"};
    sc_lp::upf::set_corrupt_policy(sc_lp::corrupt_policy_e::ALL_ONES);
    if (!sc_lp::upf::load_upf_string(sb_upf)) {
        return 1;
    }

    top.din.write(0x2468ACE0u);
    sc_core::sc_start(20, sc_core::SC_NS);

    if (top.u_worker.sticky_cal_q.read() != 0xC0DEC0DEu) {
        std::cerr << "FAIL: initial sticky_cal_q value mismatch\n";
        return 1;
    }
    const uint32_t hb_before = top.bb_heartbeat.read();

    // Collapse VDD_GATED (shared by PD_WRK and PD_BB!)
    top.iso_en.write(true);
    sc_core::sc_start(10, sc_core::SC_NS);
    top.pwr_en.write(false);
    sc_core::sc_start(30, sc_core::SC_NS);

    // PD_BB had `set_simstate_behavior DISABLE -domain PD_BB`: stays NORMAL and keeps counting!
    if (sc_lp::upf::get_domain_simstate("PD_BB") != sc_lp::simstate_e::NORMAL ||
        top.bb_heartbeat.read() <= hb_before)
    {
        std::cerr << "FAIL: set_simstate_behavior DISABLE -domain PD_BB did not keep blackbox running\n";
        return 1;
    }

    // PD_WRK entered CORRUPT (reg_even corrupted to ALL_ONES), EXCEPT sticky_cal_q!
    if (sc_lp::upf::get_domain_simstate("PD_WRK") != sc_lp::simstate_e::CORRUPT ||
        top.u_worker.reg_even.read() != 0xFFFFFFFFu ||
        top.u_worker.sticky_cal_q.read() != 0xC0DEC0DEu)
    {
        std::cerr << "FAIL: per-element set_simstate_behavior DISABLE did not preserve sticky_cal_q\n";
        return 1;
    }
    return 0;
}

} // namespace

int sc_main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            const char* c = argv[i + 1];
            if (std::strcmp(c, "static_lint_catch") == 0) {
                return run_static_lint_catch_case();
            }
            if (std::strcmp(c, "clean_lint_and_tlm_dmi") == 0) {
                return run_clean_lint_and_tlm_dmi_case();
            }
            if (std::strcmp(c, "pst_transitions_and_domain_sva") == 0) {
                return run_pst_transitions_and_domain_sva_case();
            }
            if (std::strcmp(c, "simstate_behavior_disable") == 0) {
                return run_simstate_behavior_disable_case();
            }
        }
    }
    return run_clean_lint_and_tlm_dmi_case();
}
