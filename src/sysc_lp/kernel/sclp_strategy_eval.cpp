/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_strategy_eval.cpp -- Runtime isolation conjunction & clamp evaluation,
                            retention save/restore/hazard enforcement, 4-mode
                            simstate execution, CORRUPT_JITTER clock updates,
                            and dual-rail SRAM write-disturb checks.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_kernel_internal.h"

namespace sc_lp {

using namespace kernel_detail;

namespace {
sc_core::sc_power_action policy_to_sc_corrupt(corrupt_policy_e pol) noexcept {
    switch (pol) {
    case corrupt_policy_e::FLIP_CURRENT:    return sc_core::SC_PWR_CORRUPT_FLIP;
    case corrupt_policy_e::SEEDED_SCRAMBLE:
    case corrupt_policy_e::CORRUPT_JITTER:  return sc_core::SC_PWR_CORRUPT_SCRAMBLE;
    case corrupt_policy_e::ALL_ZEROS:       return sc_core::SC_PWR_CORRUPT_ZERO;
    case corrupt_policy_e::ALL_ONES:        return sc_core::SC_PWR_CORRUPT_ONE;
    case corrupt_policy_e::ALL_X:           return sc_core::SC_PWR_CORRUPT_X;
    }
    return sc_core::SC_PWR_CORRUPT_FLIP;
}
} // namespace

void sclp_simcontext::impl::on_clock_edge(sclp_simcontext& ctx) {
    if (!ctx.m_enabled) return;

    if (ext_delta_ev && (!ctx.m_ext_vars.empty() || !ctx.m_mem_arrays.empty())) {
        ext_delta_ev->notify(sc_core::SC_ZERO_TIME);
    }

    if (ctx.m_corrupt_policy == corrupt_policy_e::CORRUPT_JITTER) {
        for (auto& [dname, dom] : ctx.m_domains) {
            if (dom->simstate != simstate_e::CORRUPT) continue;
            ++dom->jitter_step;
            const uint64_t j_salt = dom->jitter_step * 0x9e3779b97f4a7c15ULL;
            for (auto& pol : channel_policies) {
                if (pol->owner_domain != dom.get() || !pol->corrupt_active ||
                    pol->iso_clamping || !pol->allows_corruption())
                {
                    continue;
                }
                pol->corrupt_act  = sc_core::SC_PWR_CORRUPT_SCRAMBLE;
                pol->current_seed = ctx.m_seed ^ pol->obj_hash ^ dom->collapse_epoch ^ j_salt;
                pol->channel->trigger_power_update();
            }
            for (size_t idx = 0; idx < ctx.m_ext_vars.size(); ++idx) {
                auto& ev = ctx.m_ext_vars[idx];
                const bool sim_en = idx < ext_var_simstate_en.size() ? (ext_var_simstate_en[idx] != 0) : true;
                const bool iso_cl = idx < ext_var_iso_clamping.size() ? (ext_var_iso_clamping[idx] != 0) : false;
                const auto c_ctrl = idx < ext_var_corrupt_ctrl.size() ? ext_var_corrupt_ctrl[idx] : corruption_control_e::ALL;
                if (ev.is_sequential && ev.corrupt_fn && !iso_cl &&
                    ext_var_allows_corruption(ev, c_ctrl, sim_en) &&
                    ctx.find_domain_for_path(ev.hier_path) == dname)
                {
                    ev.corrupt_fn(
                        corrupt_policy_e::CORRUPT_JITTER,
                        ctx.m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch ^ j_salt);
                }
            }
        }
    }
}

void sclp_simcontext::impl::on_domain_input_activity(sclp_simcontext& ctx) {
    if (!ctx.m_enabled) return;
    for (auto& [dom, inputs] : dom_inputs) {
        if (dom->simstate != simstate_e::CORRUPT_ON_ACTIVITY || dom->activity_seen) continue;
        bool toggled = false;
        for (auto* ch : inputs) {
            if (ch && ch->event()) {
                toggled = true;
                break;
            }
        }
        if (toggled) {
            dom->activity_seen = true;
            for (auto& pol : channel_policies) {
                if (pol->owner_domain == dom && pol->activity_hold_latch) {
                    pol->activity_hold_latch = false;
                    pol->corrupt_active      = (!pol->iso_clamping && pol->allows_corruption());
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
            }
        }
    }
}

void sclp_simcontext::impl::evaluate_isolations(sclp_simcontext& ctx) {
    std::unordered_map<sclp_runtime_domain*, bool> dom_iso_conj;
    std::unordered_map<sclp_runtime_domain*, bool> dom_iso_seen;

    for (auto& bi : isolations) {
        if (bi.def.no_isolation) continue;
        bool active = false;
        if (bi.ctrl_sig.valid()) {
            const bool v = bi.ctrl_sig.read();
            active = (bi.def.isolation_sense == signal_sense_e::LOW) ? !v : v;
        }
        std::string iso_net = bi.def.isolation_power_net;
        if (iso_net.empty() && !bi.def.isolation_supply_set.empty()) {
            auto sit = ctx.m_intent.supply_sets.find(bi.def.isolation_supply_set);
            if (sit != ctx.m_intent.supply_sets.end()) iso_net = sit->second.power_net;
        }
        if (iso_net.empty() && bi.def.has_explicit_location && bi.def.location == location_e::SELF && bi.dom) {
            iso_net = bi.dom->primary_power_net;
        }
        if (!iso_net.empty()) {
            const auto isup = ctx.get_supply(iso_net);
            if (isup.state != supply_state_e::FULL_ON && isup.state != supply_state_e::PARTIAL_ON) {
                active = false;
            }
        }

        if (!dom_iso_seen[bi.dom]) {
            dom_iso_seen[bi.dom] = true;
            dom_iso_conj[bi.dom] = active;
        } else {
            dom_iso_conj[bi.dom] = dom_iso_conj[bi.dom] && active;
        }
        bi.dom->iso_asserted = dom_iso_conj[bi.dom];

        const bool was_active = bi.last_active;
        if (active != was_active) {
            bi.last_active = active;
            if (was_active && !active &&
                bi.dom->simstate == simstate_e::NORMAL &&
                bi.dom->retention_valid &&
                bi.dom->awaiting_restore)
            {
                std::string msg = "Isolation '" + bi.def.name + "' on domain '" + bi.dom->name +
                                  "' deasserted on wakeup before retention restore completed";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }

            for (auto* pol : bi.policies) {
                if (active && pol->clamp_val == clamp_value_e::LATCH) {
                    pol->channel->power_capture_isolation_latch();
                }
                pol->iso_clamping = active;
                if (active) {
                    pol->corrupt_active = false;
                } else if (pol->owner_domain && pol->owner_domain->simstate != simstate_e::NORMAL &&
                           pol->allows_corruption())
                {
                    pol->corrupt_active = true;
                }
                pol->refresh_active_flag();
                pol->channel->trigger_power_update();
            }
            for (size_t idx : bi.ext_var_indices) {
                if (idx >= ctx.m_ext_vars.size()) continue;
                if (idx < ext_var_iso_clamping.size()) {
                    ext_var_iso_clamping[idx] = active ? 1u : 0u;
                }
                auto& ev = ctx.m_ext_vars[idx];
                if (active) {
                    if (ev.clamp_fn) {
                        ev.clamp_fn(bi.def.clamp_value);
                    }
                } else {
                    if (ev.release_clamp_fn) {
                        ev.release_clamp_fn();
                    }
                    const bool sim_en = idx < ext_var_simstate_en.size() ? (ext_var_simstate_en[idx] != 0) : true;
                    const auto c_ctrl = idx < ext_var_corrupt_ctrl.size() ? ext_var_corrupt_ctrl[idx] : corruption_control_e::ALL;
                    if (bi.dom && bi.dom->simstate != simstate_e::NORMAL && ev.corrupt_fn &&
                        ext_var_allows_corruption(ev, c_ctrl, sim_en))
                    {
                        ev.corrupt_fn(
                            ctx.m_corrupt_policy,
                            ctx.m_seed ^ fnv1a_64(ev.hier_path) ^ bi.dom->collapse_epoch);
                    }
                }
            }
        }
    }
}

void sclp_simcontext::impl::sync_domain_retention_flags(sclp_runtime_domain* dom) {
    if (!dom) return;
    bool any_valid    = false;
    bool any_awaiting = false;
    bool any_restored = false;
    for (const auto& br : retentions) {
        if (br.dom != dom) continue;
        if (br.retention_valid)  any_valid    = true;
        if (br.awaiting_restore) any_awaiting = true;
        if (br.restored_ok)      any_restored = true;
    }
    dom->retention_valid  = any_valid;
    dom->awaiting_restore = any_awaiting;
    dom->restored_ok      = any_restored;
}

void sclp_simcontext::impl::evaluate_retentions(
    sclp_simcontext&                                           ctx,
    const std::unordered_map<std::string, bool>&               logic_vars,
    const std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates)
{
    const sc_core::sc_power_action c_act = policy_to_sc_corrupt(ctx.m_corrupt_policy);

    auto is_level_sense = [](signal_sense_e s) noexcept {
        return s == signal_sense_e::HIGH || s == signal_sense_e::LOW;
    };
    auto is_sense_active = [](bool val, signal_sense_e s) noexcept {
        return (s == signal_sense_e::LOW || s == signal_sense_e::NEGEDGE) ? !val : val;
    };
    auto trigger_edge = [](bool cur, bool prev, signal_sense_e sense, bool first_sample) noexcept -> bool {
        switch (sense) {
        case signal_sense_e::HIGH:
        case signal_sense_e::POSEDGE: return !first_sample && cur && !prev;
        case signal_sense_e::LOW:
        case signal_sense_e::NEGEDGE: return !first_sample && !cur && prev;
        }
        return false;
    };

    auto min_retention_floor_uv = [&](const std::string& net, supply_state_e st) -> int32_t {
        if (net.empty() || (st != supply_state_e::PARTIAL_ON && st != supply_state_e::FULL_ON)) {
            return 0;
        }
        int32_t min_matching = 0;
        int32_t min_any_on   = 0;
        auto inspect_port = [&](const std::string& pname) {
            auto pit = ctx.m_intent.supply_ports.find(pname);
            if (pit == ctx.m_intent.supply_ports.end()) return;
            for (const auto& [_, ps] : pit->second.states) {
                if (ps.state == supply_state_e::OFF || ps.min_voltage_uv <= 0) continue;
                if (min_any_on == 0 || ps.min_voltage_uv < min_any_on) {
                    min_any_on = ps.min_voltage_uv;
                }
                if (ps.state == st) {
                    if (min_matching == 0 || ps.min_voltage_uv < min_matching) {
                        min_matching = ps.min_voltage_uv;
                    }
                }
            }
        };
        inspect_port(net);
        for (const auto& conn : ctx.m_intent.connections) {
            if (conn.net_name == net) {
                for (const auto& p : conn.port_names) inspect_port(p);
            }
        }
        for (const auto& [sw_name, sw_def] : ctx.m_intent.power_switches) {
            if (sw_def.output_supply_port.second == net) {
                inspect_port(sw_name + "/" + sw_def.output_supply_port.first);
            }
        }
        return (min_matching > 0) ? min_matching : min_any_on;
    };

    for (auto& br : retentions) {
        std::string ret_net = br.def.retention_power_net;
        if (ret_net.empty() && !br.def.retention_supply_set.empty()) {
            auto sit = ctx.m_intent.supply_sets.find(br.def.retention_supply_set);
            if (sit != ctx.m_intent.supply_sets.end()) ret_net = sit->second.power_net;
        }
        const auto ret_sup = ret_net.empty()
            ? supply_net_type{supply_state_e::FULL_ON, 1'000'000}
            : ctx.get_supply(ret_net);
        const bool ret_state_on = (ret_sup.state == supply_state_e::FULL_ON ||
                                   ret_sup.state == supply_state_e::PARTIAL_ON);
        const int32_t min_floor_uv = min_retention_floor_uv(ret_net, ret_sup.state);
        const bool ret_brownout    = (ret_state_on && min_floor_uv > 0 && ret_sup.voltage_uv < min_floor_uv);
        const bool ret_supply_ok   = (ret_state_on && ret_sup.voltage_uv > 0 && !ret_brownout);

        const bool sim_active = sc_core::sc_is_running() || ctx.is_external_mode();
        if (ret_brownout) {
            if (sim_active && br.retention_valid && !br.brownout_hazard_fired) {
                br.brownout_hazard_fired = true;
                br.retention_valid       = false;
                br.awaiting_restore      = false;
                sync_domain_retention_flags(br.dom);
                for (auto* pol : br.policies) {
                    pol->channel->power_corrupt_retention(ctx.m_seed ^ pol->obj_hash ^ 0xB80AE007ULL);
                }
                for (size_t idx : br.ext_var_indices) {
                    if (ctx.m_ext_vars[idx].corrupt_fn) {
                        ctx.m_ext_vars[idx].corrupt_fn(
                            ctx.m_corrupt_policy,
                            ctx.m_seed ^ fnv1a_64(ctx.m_ext_vars[idx].hier_path) ^ 0xB80AE007ULL);
                    }
                }
                std::string msg = "Retention supply '" + ret_net + "' drooped to " +
                                  std::to_string(ret_sup.voltage_uv / 1000) +
                                  " mV below minimum retention floor " +
                                  std::to_string(min_floor_uv / 1000) +
                                  " mV on domain '" + br.dom->name + "'";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
            }
            br.retention_valid  = false;
            br.awaiting_restore = false;
            sync_domain_retention_flags(br.dom);
        } else {
            br.brownout_hazard_fired = false;
            if (!ret_supply_ok) {
                br.retention_valid  = false;
                br.awaiting_restore = false;
                sync_domain_retention_flags(br.dom);
            }
        }

        const simstate_e next_dom_st = next_simstates.at(br.dom);

        std::unordered_map<std::string, bool> cond_map = logic_vars;
        for (const auto& [ck, cr] : br.cond_vars) cond_map[ck] = cr.read();
        const bool ret_cond_ok = br.def.retention_condition.empty() ||
                                 switch_expr_parser(br.def.retention_condition, cond_map).eval();

        if (sim_active && br.retention_valid &&
            next_dom_st != simstate_e::NORMAL && !ret_cond_ok)
        {
            if (!br.ret_cond_hazard_fired) {
                br.ret_cond_hazard_fired = true;
                br.retention_valid       = false;
                br.awaiting_restore      = false;
                sync_domain_retention_flags(br.dom);
                for (auto* pol : br.policies) {
                    pol->channel->power_corrupt_retention(ctx.m_seed ^ pol->obj_hash ^ 0xC04DFA11ULL);
                }
                for (size_t idx : br.ext_var_indices) {
                    if (ctx.m_ext_vars[idx].corrupt_fn) {
                        ctx.m_ext_vars[idx].corrupt_fn(
                            ctx.m_corrupt_policy,
                            ctx.m_seed ^ fnv1a_64(ctx.m_ext_vars[idx].hier_path) ^ 0xC04DFA11ULL);
                    }
                }
                std::string msg = "Retention condition '" + br.def.retention_condition +
                                  "' violated while holding retained state on domain '" + br.dom->name + "'";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
            }
        } else if (ret_cond_ok || next_dom_st == simstate_e::NORMAL) {
            br.ret_cond_hazard_fired = false;
        }

        if (br.def.use_retention_as_primary && !br.save_sig.valid() && !br.restore_sig.valid()) {
            const simstate_e prev_st = br.dom->simstate;
            if (prev_st == simstate_e::NORMAL && next_dom_st != simstate_e::NORMAL && ret_supply_ok) {
                if (!ret_cond_ok) {
                    br.retention_valid  = false;
                    br.awaiting_restore = false;
                    sync_domain_retention_flags(br.dom);
                    std::string msg = "Retention condition '" + br.def.retention_condition +
                                      "' violated upon sleep entry on domain '" + br.dom->name + "'";
                    SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                    ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
                } else {
                    for (auto* pol : br.policies) pol->channel->power_capture_retention();
                    for (size_t idx : br.ext_var_indices) {
                        if (ctx.m_ext_vars[idx].save_fn) ctx.m_ext_vars[idx].save_fn();
                    }
                    br.retention_valid = true;
                    sync_domain_retention_flags(br.dom);
                    ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_SAVE);
                }
            } else if (prev_st != simstate_e::NORMAL && next_dom_st == simstate_e::NORMAL &&
                       ret_supply_ok && br.retention_valid)
            {
                for (auto* pol : br.policies) {
                    pol->corrupt_active         = false;
                    pol->restore_one_shot       = true;
                    pol->post_restore_rst_guard = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (ctx.m_ext_vars[idx].restore_fn) ctx.m_ext_vars[idx].restore_fn();
                }
                br.awaiting_restore = false;
                br.restored_ok      = true;
                sync_domain_retention_flags(br.dom);
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_RESTORE);
            }
            continue;
        }

        const bool cur_save        = br.save_sig.read();
        const bool cur_restore     = br.restore_sig.read();
        const bool save_active_lvl = br.save_sig.valid() && is_sense_active(cur_save, br.def.save_sense);
        const bool rest_active_lvl = br.restore_sig.valid() && is_sense_active(cur_restore, br.def.restore_sense);

        const bool save_cond_ok = br.def.save_condition.empty() ||
                                  switch_expr_parser(br.def.save_condition, cond_map).eval();
        const bool rest_cond_ok = br.def.restore_condition.empty() ||
                                  switch_expr_parser(br.def.restore_condition, cond_map).eval();

        if (sim_active && br.initialized &&
            save_active_lvl && rest_active_lvl && save_cond_ok && rest_cond_ok)
        {
            if (!br.sim_sr_hazard_fired) {
                br.sim_sr_hazard_fired = true;
                br.retention_valid     = false;
                br.awaiting_restore    = false;
                sync_domain_retention_flags(br.dom);
                std::string msg = "Simultaneous retention save and restore asserted on domain '" + br.dom->name + "'";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                for (auto* pol : br.policies) {
                    pol->channel->power_corrupt_retention(ctx.m_seed ^ pol->obj_hash ^ 0x5A7E5E5ULL);
                    if (pol->allows_corruption()) {
                        pol->corrupt_act      = c_act;
                        pol->current_seed     = ctx.m_seed ^ pol->obj_hash ^ (br.dom->collapse_epoch + 77ULL);
                        pol->corrupt_one_shot = (next_dom_st == simstate_e::NORMAL);
                        pol->corrupt_active   = (next_dom_st != simstate_e::NORMAL);
                    }
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (idx < ctx.m_ext_vars.size() && ctx.m_ext_vars[idx].corrupt_fn) {
                        const bool sim_en = idx < ext_var_simstate_en.size() ? (ext_var_simstate_en[idx] != 0) : true;
                        const auto c_ctrl = idx < ext_var_corrupt_ctrl.size() ? ext_var_corrupt_ctrl[idx] : corruption_control_e::ALL;
                        if (ext_var_allows_corruption(ctx.m_ext_vars[idx], c_ctrl, sim_en)) {
                            ctx.m_ext_vars[idx].corrupt_fn(
                                ctx.m_corrupt_policy,
                                ctx.m_seed ^ fnv1a_64(ctx.m_ext_vars[idx].hier_path) ^ (br.dom->collapse_epoch + 77ULL));
                        }
                    }
                }
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
            }
            br.prev_save    = cur_save;
            br.prev_restore = cur_restore;
            continue;
        }
        br.sim_sr_hazard_fired = false;

        const bool save_trig = br.save_sig.valid() && save_cond_ok &&
                               trigger_edge(cur_save, br.prev_save, br.def.save_sense, !br.initialized);
        const bool rest_trig = br.restore_sig.valid() && rest_cond_ok &&
                               trigger_edge(cur_restore, br.prev_restore, br.def.restore_sense, !br.initialized);
        br.prev_save    = cur_save;
        br.prev_restore = cur_restore;
        br.initialized  = true;

        if (is_level_sense(br.def.save_sense) && br.save_level_holding && !save_active_lvl) {
            br.save_level_holding = false;
            for (auto* pol : br.policies) {
                pol->ret_save_level_guard = false;
                pol->refresh_active_flag();
            }
        }

        if (is_level_sense(br.def.save_sense) && br.save_level_holding && save_active_lvl &&
            br.dom->simstate == simstate_e::NORMAL && next_dom_st != simstate_e::NORMAL)
        {
            br.save_level_holding = false;
            br.retention_valid    = false;
            br.awaiting_restore   = false;
            sync_domain_retention_flags(br.dom);
            for (auto* pol : br.policies) {
                pol->ret_save_level_guard = false;
                pol->channel->power_corrupt_retention(ctx.m_seed ^ pol->obj_hash ^ 0xDEAD5A7EULL);
                pol->refresh_active_flag();
            }
            for (size_t idx : br.ext_var_indices) {
                if (idx < ctx.m_ext_vars.size() && ctx.m_ext_vars[idx].corrupt_fn) {
                    ctx.m_ext_vars[idx].corrupt_fn(
                        ctx.m_corrupt_policy,
                        ctx.m_seed ^ fnv1a_64(ctx.m_ext_vars[idx].hier_path) ^ 0xDEAD5A7EULL);
                }
            }
            std::string msg = "Level-sensitive retention save remained asserted during primary power collapse on domain '" +
                              br.dom->name + "'";
            SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
            ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
        }

        if (save_trig) {
            if (br.dom->simstate != simstate_e::NORMAL ||
                next_dom_st != simstate_e::NORMAL ||
                !ret_supply_ok)
            {
                br.retention_valid  = false;
                br.awaiting_restore = false;
                sync_domain_retention_flags(br.dom);
                std::string msg = "Retention save triggered on domain '" + br.dom->name +
                                  "' while primary or retention supply is not FULL_ON";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
            } else {
                for (auto* pol : br.policies) {
                    pol->channel->power_capture_retention();
                    if (is_level_sense(br.def.save_sense)) {
                        pol->ret_save_level_guard = true;
                        pol->refresh_active_flag();
                    }
                }
                if (is_level_sense(br.def.save_sense)) {
                    br.save_level_holding = true;
                }
                for (size_t idx : br.ext_var_indices) {
                    if (ctx.m_ext_vars[idx].save_fn) ctx.m_ext_vars[idx].save_fn();
                }
                br.retention_valid = true;
                sync_domain_retention_flags(br.dom);
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_SAVE);
            }
        }

        if (rest_trig) {
            if (next_dom_st != simstate_e::NORMAL || !br.retention_valid || !ret_supply_ok) {
                br.retention_valid  = false;
                br.awaiting_restore = false;
                sync_domain_retention_flags(br.dom);
                std::string msg = "Retention restore triggered on domain '" + br.dom->name +
                                  "' without valid saved state or while primary supply is OFF";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                for (auto* pol : br.policies) {
                    if (pol->allows_corruption()) {
                        pol->corrupt_act      = (c_act == sc_core::SC_PWR_CORRUPT_FLIP)
                                                    ? sc_core::SC_PWR_CORRUPT_SCRAMBLE
                                                    : c_act;
                        pol->current_seed     = ctx.m_seed ^ pol->obj_hash ^ (br.dom->collapse_epoch + 99ULL);
                        pol->corrupt_one_shot = (next_dom_st == simstate_e::NORMAL);
                        pol->corrupt_active   = (next_dom_st != simstate_e::NORMAL);
                    }
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (idx < ctx.m_ext_vars.size() && ctx.m_ext_vars[idx].corrupt_fn) {
                        const bool sim_en = idx < ext_var_simstate_en.size() ? (ext_var_simstate_en[idx] != 0) : true;
                        const auto c_ctrl = idx < ext_var_corrupt_ctrl.size() ? ext_var_corrupt_ctrl[idx] : corruption_control_e::ALL;
                        if (ext_var_allows_corruption(ctx.m_ext_vars[idx], c_ctrl, sim_en)) {
                            const corrupt_policy_e r_pol = (ctx.m_corrupt_policy == corrupt_policy_e::FLIP_CURRENT)
                                ? corrupt_policy_e::SEEDED_SCRAMBLE
                                : ctx.m_corrupt_policy;
                            ctx.m_ext_vars[idx].corrupt_fn(
                                r_pol,
                                ctx.m_seed ^ fnv1a_64(ctx.m_ext_vars[idx].hier_path) ^ (br.dom->collapse_epoch + 99ULL));
                        }
                    }
                }
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_HAZARD);
            } else {
                for (auto* pol : br.policies) {
                    pol->corrupt_active         = false;
                    pol->restore_one_shot       = true;
                    pol->post_restore_rst_guard = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (ctx.m_ext_vars[idx].restore_fn) ctx.m_ext_vars[idx].restore_fn();
                }
                br.awaiting_restore = false;
                br.restored_ok      = true;
                sync_domain_retention_flags(br.dom);
                ctx.notify_domain_observers(*br.dom, domain_event_e::RETENTION_RESTORE);
            }
        }
    }
}

void sclp_simcontext::impl::apply_simstate_transitions(
    sclp_simcontext&                                           ctx,
    const std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates)
{
    const sc_core::sc_power_action c_act = policy_to_sc_corrupt(ctx.m_corrupt_policy);

    auto ev_can_corrupt = [&](size_t idx) -> bool {
        const auto& ev    = ctx.m_ext_vars[idx];
        const bool sim_en = idx < ext_var_simstate_en.size() ? (ext_var_simstate_en[idx] != 0) : true;
        const bool iso_cl = idx < ext_var_iso_clamping.size() ? (ext_var_iso_clamping[idx] != 0) : false;
        if (iso_cl) return false;
        const auto c_ctrl = idx < ext_var_corrupt_ctrl.size() ? ext_var_corrupt_ctrl[idx] : corruption_control_e::ALL;
        return ext_var_allows_corruption(ev, c_ctrl, sim_en);
    };

    for (auto& [dname, dom] : ctx.m_domains) {
        const simstate_e prev_st = dom->simstate;
        const simstate_e next_st = next_simstates.at(dom.get());

        if (prev_st == next_st) {
            if ((next_st == simstate_e::CORRUPT || next_st == simstate_e::CORRUPT_ON_ACTIVITY) &&
                ctx.m_corrupt_policy != corrupt_policy_e::FLIP_CURRENT)
            {
                for (size_t idx = 0; idx < ctx.m_ext_vars.size(); ++idx) {
                    auto& ev = ctx.m_ext_vars[idx];
                    if (ev.is_sequential && ev.corrupt_fn && ev_can_corrupt(idx) &&
                        ctx.find_domain_for_path(ev.hier_path) == dname)
                    {
                        ev.corrupt_fn(
                            ctx.m_corrupt_policy,
                            ctx.m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch ^
                                (dom->jitter_step * 0x9e3779b97f4a7c15ULL));
                    }
                }
            }
            continue;
        }

        dom->simstate      = next_st;
        dom->activity_seen = false;

        if (next_st != simstate_e::NORMAL) {
            if (prev_st == simstate_e::NORMAL) {
                ++dom->collapse_epoch;
                dom->jitter_step = 0;
                for (auto& br : retentions) {
                    if (br.dom != dom.get()) continue;
                    br.restored_ok      = false;
                    br.awaiting_restore = br.retention_valid;
                }
                sync_domain_retention_flags(dom.get());
            }

            if (dom->has_iso_strategy && !dom->iso_asserted) {
                std::string msg = "Domain '" + dname + "' entered " + to_cstr(next_st) +
                                  " while isolation is NOT asserted";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }

            if (next_st == simstate_e::CORRUPT) {
                for (auto& ph : dom->processes) ph.set_power_gated(true);
                for (auto& pol : channel_policies) {
                    if (pol->is_shared_resolved) {
                        pol->channel->trigger_power_update();
                    }
                    if (pol->owner_domain != dom.get()) continue;
                    pol->activity_hold_latch     = false;
                    pol->corrupt_on_change_guard = false;
                    pol->post_restore_rst_guard  = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = ctx.m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    pol->corrupt_active          = (!pol->iso_clamping && pol->allows_corruption());
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx = 0; idx < ctx.m_ext_vars.size(); ++idx) {
                    auto& ev = ctx.m_ext_vars[idx];
                    if (ev.corrupt_fn && ev_can_corrupt(idx) && ctx.find_domain_for_path(ev.hier_path) == dname) {
                        ev.corrupt_fn(ctx.m_corrupt_policy, ctx.m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch);
                    }
                }
            } else if (next_st == simstate_e::CORRUPT_ON_ACTIVITY) {
                for (auto& ph : dom->processes) ph.set_power_gated(true);
                for (auto& pol : channel_policies) {
                    if (pol->owner_domain != dom.get()) continue;
                    pol->corrupt_on_change_guard = false;
                    pol->post_restore_rst_guard  = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = ctx.m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    if (pol->iso_clamping || !pol->allows_corruption()) {
                        pol->activity_hold_latch = false;
                        pol->corrupt_active      = false;
                    } else if (pol->is_comb_channel()) {
                        pol->channel->power_capture_isolation_latch();
                        pol->activity_hold_latch = true;
                        pol->corrupt_active      = false;
                    } else {
                        pol->activity_hold_latch = false;
                        pol->corrupt_active      = true;
                    }
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx = 0; idx < ctx.m_ext_vars.size(); ++idx) {
                    auto& ev = ctx.m_ext_vars[idx];
                    if (ev.is_sequential && ev.corrupt_fn && ev_can_corrupt(idx) &&
                        ctx.find_domain_for_path(ev.hier_path) == dname)
                    {
                        ev.corrupt_fn(ctx.m_corrupt_policy, ctx.m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch);
                    }
                }
            } else if (next_st == simstate_e::CORRUPT_STATE_ON_CHANGE) {
                for (auto& ph : dom->processes) ph.set_power_gated(false, false);
                for (auto& pol : channel_policies) {
                    if (pol->owner_domain != dom.get()) continue;
                    pol->activity_hold_latch     = false;
                    pol->corrupt_active          = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = ctx.m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    pol->corrupt_on_change_guard = (!pol->iso_clamping && pol->allows_corruption());
                    pol->refresh_active_flag();
                }
            }

            if (prev_st == simstate_e::NORMAL) {
                ctx.notify_domain_observers(*dom, domain_event_e::ENTER_CORRUPT);
            }
        } else {
            for (auto& pol : channel_policies) {
                if (pol->is_shared_resolved) {
                    pol->channel->trigger_power_update();
                }
                if (pol->owner_domain != dom.get()) continue;
                pol->corrupt_active          = false;
                pol->activity_hold_latch     = false;
                pol->corrupt_on_change_guard = false;
                pol->refresh_active_flag();
            }
            for (auto& ph : dom->processes) {
                ph.set_power_gated(false, true);
            }
            ctx.notify_domain_observers(*dom, domain_event_e::EXIT_CORRUPT);
        }
    }
}

void sclp_simcontext::impl::check_boundary_and_srams(sclp_simcontext& ctx) {
    // 1. Continuous boundary ISO_VIOLATION check
    for (auto& pol : channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain || pol->no_isolation) continue;
        if (!pol->owner_domain->primary_power_net.empty() &&
            pol->owner_domain->primary_power_net == pol->sink_domain->primary_power_net &&
            pol->owner_domain->primary_ground_net == pol->sink_domain->primary_ground_net)
        {
            continue;
        }
        if (pol->owner_domain->simstate != simstate_e::NORMAL &&
            pol->sink_domain->simstate == simstate_e::NORMAL &&
            !pol->iso_clamping)
        {
            const uint64_t ep = pol->owner_domain->collapse_epoch;
            if (iso_viol_epoch[pol.get()] != ep) {
                iso_viol_epoch[pol.get()] = ep;
                std::string msg = "Un-isolated boundary signal '" + std::string(pol->channel->name()) +
                                  "' crossing from " + to_cstr(pol->owner_domain->simstate) +
                                  " domain '" + pol->owner_domain->name +
                                  "' into active domain '" + pol->sink_domain->name + "'";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }
        } else if (pol->iso_clamping || pol->owner_domain->simstate == simstate_e::NORMAL) {
            iso_viol_epoch[pol.get()] = 0;
        }
    }

    // 2. Dual-Rail SRAM / unpacked memory array retention & write-disturb checks
    for (auto& bm : memories) {
        auto& ma = ctx.m_mem_arrays[bm.mem_idx];
        const bool periph_on = (!bm.periph_dom || bm.periph_dom->simstate == simstate_e::NORMAL);
        const auto arr_sup   = bm.array_net.empty()
            ? supply_net_type{supply_state_e::FULL_ON, 1'000'000}
            : ctx.get_supply(bm.array_net);
        const bool array_on  = (arr_sup.state == supply_state_e::FULL_ON ||
                                arr_sup.state == supply_state_e::PARTIAL_ON);
        const uint64_t epoch = bm.periph_dom ? bm.periph_dom->collapse_epoch : 1ULL;
        const uint64_t seed  = ctx.m_seed ^ fnv1a_64(ma.hier_path) ^ epoch;

        if (!array_on) {
            if (!bm.array_was_off && ma.corrupt_array_fn) {
                ma.corrupt_array_fn(ctx.m_corrupt_policy, seed);
            }
            bm.array_was_off     = true;
            bm.in_sram_retention = false;
        } else {
            bm.array_was_off = false;
            if (!periph_on) {
                if (!bm.in_sram_retention) {
                    if (ma.snapshot_fn) ma.snapshot_fn();
                    bm.in_sram_retention = true;
                } else if (ma.check_write_disturb_fn) {
                    if (ma.check_write_disturb_fn(ctx.m_corrupt_policy, seed)) {
                        std::string msg = "SRAM write-disturb hazard on '" + ma.hier_path +
                                          "' while periphery domain is OFF";
                        SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                    }
                }
            } else {
                if (bm.in_sram_retention && ma.check_write_disturb_fn) {
                    if (ma.check_write_disturb_fn(ctx.m_corrupt_policy, seed)) {
                        std::string msg = "SRAM write-disturb hazard on '" + ma.hier_path +
                                          "' while periphery domain was OFF";
                        SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                    }
                }
                bm.in_sram_retention = false;
            }
        }
    }
}

} // namespace sc_lp
