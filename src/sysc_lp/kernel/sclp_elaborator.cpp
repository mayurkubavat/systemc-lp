/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_elaborator.cpp -- Post-elaboration SystemC hierarchy binder: domain
                         mapping, boundary port-path discovery, port attributes,
                         simstate behavior overrides, power switches, isolation,
                         retention, dual-rail SRAMs, and kernel worker spawning.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_kernel_internal.h"

#include <set>

namespace sc_lp {

using namespace kernel_detail;

void sclp_simcontext::elaborate_power_intent() {
    m_domains.clear();
    m_pst_status.clear();
    m_pst_violations.clear();
    m_state_transitions.clear();
    m_stop_hooks_fired = false;
    m_last_lint_count  = 0;
    m_impl->switches.clear();
    m_impl->isolations.clear();
    m_impl->retentions.clear();
    m_impl->memories.clear();
    m_impl->reset_monitors.clear();
    m_impl->active_ss_states.clear();
    m_impl->prev_ss_states.clear();
    m_impl->active_group_states.clear();
    m_impl->prev_group_states.clear();
    m_impl->illegal_state_latched.clear();
    m_impl->net_resolve_fault_latched.clear();
    m_impl->inrush_fault_latched.clear();
    m_impl->iso_viol_epoch.clear();
    m_impl->ext_var_corrupt_ctrl.assign(m_ext_vars.size(), corruption_control_e::ALL);
    m_impl->ext_var_simstate_en.assign(m_ext_vars.size(), 1u);
    m_impl->ext_var_has_iso.assign(m_ext_vars.size(), 0u);
    m_impl->ext_var_no_iso.assign(m_ext_vars.size(), 0u);
    m_impl->ext_var_iso_clamping.assign(m_ext_vars.size(), 0u);
    m_impl->ext_var_clamp_val.assign(m_ext_vars.size(), clamp_value_e::ZERO);
    m_impl->channel_policies.clear();
    m_impl->chan_map.clear();
    m_impl->dom_inputs.clear();

    // 1. Seed initial supply states from add_port_state
    for (const auto& [pname, pdef] : m_intent.supply_ports) {
        if (pdef.is_output || m_net_values.count(pname)) continue;
        if (!pdef.default_on_state.empty() && pdef.states.count(pdef.default_on_state)) {
            set_supply(pname, supply_state_e::FULL_ON, pdef.states.at(pdef.default_on_state).nom_voltage_uv);
            continue;
        }
        for (const auto& [sname, sdef] : pdef.states) {
            if (sdef.state == supply_state_e::FULL_ON) {
                set_supply(pname, supply_state_e::FULL_ON, sdef.nom_voltage_uv);
                break;
            }
        }
    }
    for (const auto& kv : m_intent.supply_nets) {
        const std::string& nname = kv.first;
        if (!m_net_values.count(nname)) {
            const std::string low = str_to_lower(nname);
            if (low.find("vss") != std::string::npos || low.find("gnd") != std::string::npos) {
                m_net_values[nname]            = supply_net_type{supply_state_e::FULL_ON, 0};
                m_impl->root_net_values[nname] = supply_net_type{supply_state_e::FULL_ON, 0};
            } else {
                m_net_values[nname]            = supply_net_type{supply_state_e::FULL_ON, 1'000'000};
                m_impl->root_net_values[nname] = supply_net_type{supply_state_e::FULL_ON, 1'000'000};
            }
        }
    }

    // 2. Build runtime domains & resolve primary power/ground nets from supply sets
    for (const auto& [dname, ddef] : m_intent.domains) {
        auto rdom = std::make_unique<sclp_runtime_domain>();
        rdom->name               = dname;
        rdom->primary_supply_set = ddef.primary_supply_set;
        rdom->primary_power_net  = ddef.primary_power_net;
        rdom->primary_ground_net = ddef.primary_ground_net;
        if (!ddef.primary_supply_set.empty()) {
            auto sit = m_intent.supply_sets.find(ddef.primary_supply_set);
            if (sit != m_intent.supply_sets.end()) {
                if (!sit->second.power_net.empty()) rdom->primary_power_net = sit->second.power_net;
                if (!sit->second.ground_net.empty()) rdom->primary_ground_net = sit->second.ground_net;
            }
        }
        m_domains[dname] = std::move(rdom);
    }

    // 3. Walk SystemC hierarchy and bind sc_modules, processes, clocks, and sc_signal_channels
    std::vector<sc_core::sc_clock*> clocks;
    auto get_or_create_policy = [&](sc_core::sc_signal_channel* ch, sclp_runtime_domain* owner) -> sclp_channel_policy_impl* {
        auto it = m_impl->chan_map.find(ch);
        if (it != m_impl->chan_map.end()) {
            if (!it->second->owner_domain && owner) it->second->owner_domain = owner;
            return it->second;
        }
        auto pol = std::make_unique<sclp_channel_policy_impl>();
        pol->channel      = ch;
        pol->owner_domain = owner;
        pol->obj_hash     = fnv1a_64(ch->name());
        const std::string_view k = ch->kind();
        if (k == "sc_signal_resolved" || k == "sc_signal_rv") {
            pol->is_shared_resolved = true;
            pol->driver_resolver = [this, raw_pol = pol.get()](
                                       sc_core::sc_process_b* drv_proc,
                                       sc_dt::uint64&         seed_out) -> sc_core::sc_power_action {
                auto* parent_mod = dynamic_cast<sc_core::sc_module*>(drv_proc->get_parent_object());
                if (!parent_mod) return sc_core::SC_PWR_NORMAL;
                auto* drv_dom = dynamic_cast<sclp_runtime_domain*>(parent_mod->get_power_domain_policy());
                if (!drv_dom) return sc_core::SC_PWR_NORMAL;
                seed_out = m_seed ^ raw_pol->obj_hash ^ drv_dom->collapse_epoch;
                if (drv_dom->iso_asserted) {
                    return clamp_to_sc_action(raw_pol->clamp_val);
                }
                if (drv_dom->simstate != simstate_e::NORMAL) {
                    return sc_core::SC_PWR_CORRUPT_SCRAMBLE;
                }
                return sc_core::SC_PWR_NORMAL;
            };
        }
        pol->on_state_change_hazard = [this](sclp_channel_policy_impl& p) {
            std::string dname = p.owner_domain ? p.owner_domain->name : "<domain>";
            std::string msg   = "State change attempted on '" + std::string(p.channel->name()) +
                                "' while domain '" + dname + "' is in CORRUPT_STATE_ON_CHANGE";
            SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
            if (p.owner_domain) {
                notify_domain_observers(*p.owner_domain, domain_event_e::RETENTION_HAZARD);
            }
        };
        pol->on_level_save_hazard = [this](sclp_channel_policy_impl& p) {
            if (p.owner_domain) {
                for (auto& br : m_impl->retentions) {
                    if (br.dom != p.owner_domain) continue;
                    if (std::find(br.policies.begin(), br.policies.end(), &p) != br.policies.end()) {
                        br.retention_valid  = false;
                        br.awaiting_restore = false;
                    }
                }
                m_impl->sync_domain_retention_flags(p.owner_domain);
            }
            p.channel->power_corrupt_retention(m_seed ^ p.obj_hash ^ 0xBAD5A7EULL);
            std::string dname = p.owner_domain ? p.owner_domain->name : "<domain>";
            std::string msg   = "Retained register '" + std::string(p.channel->name()) +
                                "' toggled while level-sensitive save signal was active in domain '" + dname + "'";
            SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
            if (p.owner_domain) {
                notify_domain_observers(*p.owner_domain, domain_event_e::RETENTION_HAZARD);
            }
        };
        pol->on_reset_clobber_check = [this](sclp_channel_policy_impl& p) {
            if (!p.owner_domain || !p.owner_domain->restored_ok) return;
            bool rst_was_active = false;
            for (const auto& rm : m_impl->reset_monitors) {
                if (rm.dom == p.owner_domain && rm.rst_sig.valid()) {
                    const bool rst_val    = rm.rst_sig.read();
                    const bool rst_active = rm.active_hi ? rst_val : !rst_val;
                    if (rst_active) {
                        rst_was_active           = true;
                        p.post_restore_rst_guard = false;
                        for (auto& br : m_impl->retentions) {
                            if (br.dom == p.owner_domain &&
                                std::find(br.policies.begin(), br.policies.end(), &p) != br.policies.end())
                            {
                                br.restored_ok = false;
                            }
                        }
                        m_impl->sync_domain_retention_flags(p.owner_domain);
                        p.refresh_active_flag();
                        std::string msg = "Retained register '" + std::string(p.channel->name()) +
                                          "' in domain '" + p.owner_domain->name +
                                          "' was clobbered by active reset immediately after retention restore";
                        SC_REPORT_ERROR(SCLP_ID_RET_CLOBBERED_BY_RESET_, msg.c_str());
                        break;
                    }
                }
            }
            if (!rst_was_active) {
                p.post_restore_rst_guard = false;
                p.refresh_active_flag();
            }
        };
        pol->refresh_active_flag();
        ch->set_power_policy(pol.get());
        auto* raw = pol.get();
        m_impl->chan_map[ch] = raw;
        m_impl->channel_policies.push_back(std::move(pol));
        return raw;
    };

    std::function<void(sc_core::sc_object*, sclp_runtime_domain*)> walk_obj =
        [&](sc_core::sc_object* obj, sclp_runtime_domain* inherited_dom) {
            if (!obj) return;
            sclp_runtime_domain* cur_dom = inherited_dom;

            const std::string mapped = find_domain_for_path(obj->name());
            if (!mapped.empty() && m_domains.count(mapped)) {
                cur_dom = m_domains[mapped].get();
            }

            if (auto* mod = dynamic_cast<sc_core::sc_module*>(obj)) {
                if (cur_dom) {
                    mod->set_power_domain_policy(cur_dom);
                    cur_dom->modules.push_back(mod);
                }
            } else if (auto* clk = dynamic_cast<sc_core::sc_clock*>(obj)) {
                clocks.push_back(clk);
            } else if (auto* sig = dynamic_cast<sc_core::sc_signal_channel*>(obj)) {
                if (cur_dom || std::string_view(sig->kind()) == "sc_signal_resolved" ||
                    std::string_view(sig->kind()) == "sc_signal_rv")
                {
                    get_or_create_policy(sig, cur_dom);
                }
            } else {
                sc_core::sc_process_handle ph(obj);
                if (ph.valid() && !ph.dynamic() && cur_dom) {
                    cur_dom->processes.push_back(ph);
                }
            }

            for (auto* child : obj->get_child_objects()) {
                walk_obj(child, cur_dom);
            }
        };

    for (auto* top : sc_core::sc_get_top_level_objects()) {
        walk_obj(top, nullptr);
    }

    // 4. Detect cross-domain port crossings, domain input ports, and reset ports.
    //    Run two passes (drivers first, sinks second) so boundary attribution is
    //    independent of SystemC child declaration order.
    std::set<const sc_core::sc_event*> input_activity_events;
    std::vector<sclp_channel_policy_impl*> driven_policies;
    std::function<void(sc_core::sc_object*, bool)> walk_ports = [&](sc_core::sc_object* obj, bool bind_outputs) {
        if (!obj) return;
        if (auto* port = dynamic_cast<sc_core::sc_port_base*>(obj)) {
            auto* parent_mod = dynamic_cast<sc_core::sc_module*>(port->get_parent_object());
            auto* sig_chan   = dynamic_cast<sc_core::sc_signal_channel*>(port->get_interface());
            if (parent_mod && sig_chan && dynamic_cast<sc_core::sc_clock*>(sig_chan) == nullptr) {
                auto* port_dom = dynamic_cast<sclp_runtime_domain*>(parent_mod->get_power_domain_policy());
                if (port_dom) {
                    const std::string_view k = port->kind();
                    const bool is_out = (k == "sc_out" || k == "sc_inout" || k == "sc_out_rv" || k == "sc_inout_rv" ||
                                         k == "sc_out_resolved" || k == "sc_inout_resolved");
                    const bool is_in  = (k == "sc_in" || k == "sc_inout" || k == "sc_in_rv" || k == "sc_inout_rv" ||
                                         k == "sc_in_resolved" || k == "sc_inout_resolved");
                    if (bind_outputs) {
                        if (is_out) {
                            auto* pol = get_or_create_policy(sig_chan, port_dom);
                            const std::string pname(port->name());
                            if (std::find(pol->bound_port_paths.begin(), pol->bound_port_paths.end(), pname) ==
                                pol->bound_port_paths.end())
                            {
                                pol->bound_port_paths.push_back(pname);
                            }
                            if (!pol->is_shared_resolved || !pol->owner_domain) {
                                pol->owner_domain = port_dom;
                            }
                            driven_policies.push_back(pol);
                        }
                    } else if (is_in) {
                        auto* pol = get_or_create_policy(sig_chan, nullptr);
                        const std::string pname(port->name());
                        if (std::find(pol->bound_port_paths.begin(), pol->bound_port_paths.end(), pname) ==
                            pol->bound_port_paths.end())
                        {
                            pol->bound_port_paths.push_back(pname);
                        }
                        m_impl->dom_inputs[port_dom].push_back(sig_chan);
                        input_activity_events.insert(&sig_chan->value_changed_event());

                        const std::string leaf_low = str_to_lower(port->basename());
                        if (leaf_low.find("rst") != std::string::npos ||
                            leaf_low.find("reset") != std::string::npos ||
                            leaf_low.find("por") != std::string::npos)
                        {
                            auto rdr = bool_signal_reader::bind(port->name(), m_intent.design_top, m_ext_vars);
                            if (rdr.valid()) {
                                const bool active_low =
                                    (leaf_low.size() >= 2 && leaf_low.substr(leaf_low.size() - 2) == "_n") ||
                                    (leaf_low.back() == 'n' && leaf_low != "en");
                                m_impl->reset_monitors.push_back(impl::domain_reset_monitor{port_dom, std::move(rdr), !active_low});
                            }
                        }

                        const std::string sig_dom_name = find_domain_for_path(sig_chan->name());
                        if (!pol->owner_domain && !sig_dom_name.empty() && m_domains.count(sig_dom_name)) {
                            pol->owner_domain = m_domains[sig_dom_name].get();
                        }
                        if (pol->owner_domain && pol->owner_domain != port_dom) {
                            pol->sink_domain = port_dom;
                            pol->is_boundary = true;
                        }
                    }
                }
            }
        }
        for (auto* child : obj->get_child_objects()) {
            walk_ports(child, bind_outputs);
        }
    };
    for (auto* top : sc_core::sc_get_top_level_objects()) {
        walk_ports(top, true);
    }
    for (auto* top : sc_core::sc_get_top_level_objects()) {
        walk_ports(top, false);
    }
    // Fallback for module outputs driving signals observed outside any module sc_in port
    // (e.g. top-level sc_signal read directly from sc_main).
    for (auto* pol : driven_policies) {
        if (!pol || !pol->channel || !pol->owner_domain || pol->sink_domain) continue;
        const std::string sig_dom_name = find_domain_for_path(pol->channel->name());
        if (sig_dom_name != pol->owner_domain->name) {
            pol->is_boundary = true;
            if (!sig_dom_name.empty() && m_domains.count(sig_dom_name)) {
                pol->sink_domain = m_domains[sig_dom_name].get();
            }
        }
    }

    // Apply set_port_attributes annotations before isolation & level-shifter binding
    for (const auto& pa : m_intent.port_attributes) {
        for (auto& pol : m_impl->channel_policies) {
            bool matched = false;
            for (const auto& p : pa.ports) {
                if (pol->matches_upf_path(p, m_intent.design_top)) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                for (const auto& el : pa.elements) {
                    if (pol->matches_upf_path(el, m_intent.design_top)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched && !pa.domains.empty() && pol->is_boundary) {
                for (const auto& d : pa.domains) {
                    if ((pa.applies_to == applies_to_e::OUTPUTS || pa.applies_to == applies_to_e::BOTH) &&
                        pol->owner_domain && pol->owner_domain->name == d)
                    {
                        matched = true;
                        break;
                    }
                    if ((pa.applies_to == applies_to_e::INPUTS || pa.applies_to == applies_to_e::BOTH) &&
                        pol->sink_domain && pol->sink_domain->name == d)
                    {
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                if (pa.has_clamp_value) pol->clamp_val = pa.clamp_value;
                if (pa.has_is_isolated && pa.is_isolated) pol->has_iso_rule = true;
                if (!pa.driver_supply.empty()) pol->driver_supply_override = pa.driver_supply;
                if (!pa.receiver_supply.empty()) pol->receiver_supply_override = pa.receiver_supply;
            }
        }
    }

    // Apply IEEE 1801 set_simstate_behavior ENABLE / DISABLE rules
    for (const auto& sb : m_intent.simstate_behaviors) {
        auto is_excluded = [&](const sclp_channel_policy_impl& pol) {
            for (const auto& ex : sb.exclude_elements) {
                if (pol.matches_upf_path(ex, m_intent.design_top)) return true;
            }
            return false;
        };

        auto is_ev_excluded = [&](const external_var_ops& ev) {
            for (const auto& ex : sb.exclude_elements) {
                if (upf_path_matches(ev.hier_path, ex, m_intent.design_top)) return true;
            }
            return false;
        };

        if (sb.domain.empty() && sb.elements.empty() && sb.model.empty()) {
            for (auto& [_, dom] : m_domains) {
                if (sb.exclude_elements.empty()) dom->simstate_behavior_enabled = sb.enable;
            }
            for (auto& pol : m_impl->channel_policies) {
                if (!is_excluded(*pol)) pol->simstate_behavior_enabled = sb.enable;
            }
            for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                if (!is_ev_excluded(m_ext_vars[idx])) m_impl->ext_var_simstate_en[idx] = sb.enable ? 1u : 0u;
            }
        } else if (!sb.domain.empty() && sb.elements.empty()) {
            auto dit = m_domains.find(sb.domain);
            if (dit != m_domains.end()) {
                if (sb.exclude_elements.empty()) {
                    dit->second->simstate_behavior_enabled = sb.enable;
                }
                for (auto& pol : m_impl->channel_policies) {
                    if (pol->owner_domain == dit->second.get() && !is_excluded(*pol)) {
                        pol->simstate_behavior_enabled = sb.enable;
                    }
                }
                for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                    if (find_domain_for_path(m_ext_vars[idx].hier_path) == sb.domain && !is_ev_excluded(m_ext_vars[idx])) {
                        m_impl->ext_var_simstate_en[idx] = sb.enable ? 1u : 0u;
                    }
                }
            }
        } else if (!sb.elements.empty()) {
            for (auto& pol : m_impl->channel_policies) {
                if (is_excluded(*pol)) continue;
                for (const auto& el : sb.elements) {
                    if (pol->matches_upf_path(el, m_intent.design_top)) {
                        pol->simstate_behavior_enabled = sb.enable;
                        break;
                    }
                }
            }
            for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                if (is_ev_excluded(m_ext_vars[idx])) continue;
                for (const auto& el : sb.elements) {
                    if (upf_path_matches(m_ext_vars[idx].hier_path, el, m_intent.design_top)) {
                        m_impl->ext_var_simstate_en[idx] = sb.enable ? 1u : 0u;
                        break;
                    }
                }
            }
            if (sb.exclude_elements.empty()) {
                for (auto& [_, dom] : m_domains) {
                    if (dom->modules.empty()) continue;
                    bool all_mods_match = true;
                    for (auto* mod : dom->modules) {
                        bool mod_matched = false;
                        for (const auto& el : sb.elements) {
                            if (upf_path_matches(mod->name(), el, m_intent.design_top)) {
                                mod_matched = true;
                                break;
                            }
                        }
                        if (!mod_matched) {
                            all_mods_match = false;
                            break;
                        }
                    }
                    if (all_mods_match) {
                        dom->simstate_behavior_enabled = sb.enable;
                    }
                }
            }
        }
    }

    // Apply UPF 3.1 sim_corruption_control {ALL | REGISTER_ONLY | COMBINATIONAL_ONLY | NONE}
    for (const auto& cc : m_intent.corruption_controls) {
        auto is_pol_excluded = [&](const sclp_channel_policy_impl& pol) {
            for (const auto& ex : cc.exclude_elements) {
                if (pol.matches_upf_path(ex, m_intent.design_top)) return true;
            }
            return false;
        };
        auto is_ev_excluded = [&](const external_var_ops& ev) {
            for (const auto& ex : cc.exclude_elements) {
                if (upf_path_matches(ev.hier_path, ex, m_intent.design_top)) return true;
            }
            return false;
        };

        if (cc.domain.empty() && cc.elements.empty() && cc.model.empty()) {
            for (auto& [_, dom] : m_domains) {
                if (cc.exclude_elements.empty()) dom->corrupt_control = cc.mode;
            }
            for (auto& pol : m_impl->channel_policies) {
                if (!is_pol_excluded(*pol)) pol->corrupt_control = cc.mode;
            }
            for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                if (!is_ev_excluded(m_ext_vars[idx])) m_impl->ext_var_corrupt_ctrl[idx] = cc.mode;
            }
        } else if (!cc.domain.empty() && cc.elements.empty()) {
            auto dit = m_domains.find(cc.domain);
            if (dit != m_domains.end()) {
                if (cc.exclude_elements.empty()) dit->second->corrupt_control = cc.mode;
                for (auto& pol : m_impl->channel_policies) {
                    if (pol->owner_domain == dit->second.get() && !is_pol_excluded(*pol)) {
                        pol->corrupt_control = cc.mode;
                    }
                }
                for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                    if (find_domain_for_path(m_ext_vars[idx].hier_path) == cc.domain &&
                        !is_ev_excluded(m_ext_vars[idx]))
                    {
                        m_impl->ext_var_corrupt_ctrl[idx] = cc.mode;
                    }
                }
            }
        } else if (!cc.elements.empty()) {
            for (auto& pol : m_impl->channel_policies) {
                if (is_pol_excluded(*pol)) continue;
                for (const auto& el : cc.elements) {
                    if (pol->matches_upf_path(el, m_intent.design_top)) {
                        pol->corrupt_control = cc.mode;
                        break;
                    }
                }
            }
            for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
                if (is_ev_excluded(m_ext_vars[idx])) continue;
                for (const auto& el : cc.elements) {
                    if (upf_path_matches(m_ext_vars[idx].hier_path, el, m_intent.design_top)) {
                        m_impl->ext_var_corrupt_ctrl[idx] = cc.mode;
                        break;
                    }
                }
            }
        }
    }

    // 5. Bind power switches, isolation strategies, retention strategies, and dual-rail SRAM arrays
    m_impl->supply_ev    = std::make_unique<sc_core::sc_event>(sc_core::sc_gen_unique_name("__sclp_supply_ev__"));
    m_impl->ext_delta_ev = std::make_unique<sc_core::sc_event>(sc_core::sc_gen_unique_name("__sclp_ext_delta_ev__"));
    std::set<const sc_core::sc_event*> sensitivity_events;
    sensitivity_events.insert(m_impl->supply_ev.get());
    sensitivity_events.insert(m_impl->ext_delta_ev.get());

    for (const auto& [sw_name, sw_def] : m_intent.power_switches) {
        impl::bound_switch bs;
        bs.def = sw_def;
        if (bs.def.input_supply_ports.empty() && !bs.def.input_supply_port.second.empty()) {
            bs.def.input_supply_ports.push_back(bs.def.input_supply_port);
        }
        for (const auto& [cp_name, cp_path] : sw_def.control_ports) {
            auto r = bool_signal_reader::bind(cp_path, m_intent.design_top, m_ext_vars, m_external_mode);
            if (!cp_path.empty() && !r.valid()) {
                std::string msg = "Power switch '" + sw_name + "' control_port '" + cp_name +
                                  "' ('" + cp_path + "') resolved to no SystemC signal/port";
                SC_REPORT_WARNING(SCLP_ID_ELABORATION_, msg.c_str());
            }
            if (r.valid() && r.change_ev) sensitivity_events.insert(r.change_ev);
            bs.ctrls.emplace_back(cp_name, std::move(r));
        }
        for (const auto& [ack_name, ack_path] : sw_def.ack_ports) {
            impl::bound_ack ba;
            ba.port_name = ack_name;
            for (const auto& [dp_name, d_ns] : sw_def.ack_delays_ns) {
                if (dp_name == ack_name) {
                    ba.delay_ns = d_ns;
                    break;
                }
            }
            if (ba.delay_ns > 0.0) {
                ba.delay_ev = std::make_unique<sc_core::sc_event>(
                    sc_core::sc_gen_unique_name("__sclp_ack_dly_ev__"));
                sensitivity_events.insert(ba.delay_ev.get());
            }

            if (auto* ack_obj = find_hdl_object_flexible(ack_path, m_intent.design_top)) {
                sc_core::sc_signal_channel* ack_sig = dynamic_cast<sc_core::sc_signal_channel*>(ack_obj);
                if (!ack_sig) {
                    if (auto* p = dynamic_cast<sc_core::sc_port_base*>(ack_obj)) {
                        ack_sig = dynamic_cast<sc_core::sc_signal_channel*>(p->get_interface());
                    }
                }
                if (ack_sig) {
                    m_impl->chan_map.erase(ack_sig);
                    m_impl->channel_policies.erase(
                        std::remove_if(m_impl->channel_policies.begin(),
                                       m_impl->channel_policies.end(),
                                       [ack_sig](const auto& p) { return p->channel == ack_sig; }),
                        m_impl->channel_policies.end());
                    ba.ack_chan = ack_sig;
                    ba.ack_pol  = std::make_unique<sclp_ack_driver_policy>();
                    ack_sig->set_power_policy(ba.ack_pol.get());
                }
            }
            if (!ba.ack_chan) {
                for (const auto& ev : m_ext_vars) {
                    if (ev.write_bool_fn && upf_path_matches(ev.hier_path, ack_path, m_intent.design_top)) {
                        ba.ext_write_fn = ev.write_bool_fn;
                        break;
                    }
                }
            }
            if (ba.ack_chan || ba.ext_write_fn || ba.delay_ns > 0.0) {
                bs.acks.push_back(std::move(ba));
            }
        }
        m_impl->switches.push_back(std::move(bs));
    }

    auto domain_matches_ss = [&](const sclp_runtime_domain* d, const std::string& ss_or_net) -> bool {
        if (ss_or_net.empty()) return true;
        if (!d) return false;
        if (d->primary_supply_set == ss_or_net || d->primary_power_net == ss_or_net) return true;
        auto sit = m_intent.supply_sets.find(ss_or_net);
        return (sit != m_intent.supply_sets.end() && sit->second.power_net == d->primary_power_net);
    };

    for (const auto& [iso_name, iso_def] : m_intent.isolations) {
        auto dit = m_domains.find(iso_def.domain);
        if (dit == m_domains.end()) continue;

        impl::bound_iso bi;
        bi.def      = iso_def;
        bi.dom      = dit->second.get();
        bi.ctrl_sig = bool_signal_reader::bind(iso_def.isolation_signal, m_intent.design_top, m_ext_vars, m_external_mode);
        if (!iso_def.no_isolation && !iso_def.isolation_signal.empty() && !bi.ctrl_sig.valid()) {
            std::string msg = "Isolation strategy '" + iso_name + "' control signal '" +
                              iso_def.isolation_signal + "' resolved to no SystemC signal/port";
            SC_REPORT_WARNING(SCLP_ID_ELABORATION_, msg.c_str());
        }
        if (bi.ctrl_sig.valid() && bi.ctrl_sig.change_ev) {
            sensitivity_events.insert(bi.ctrl_sig.change_ev);
        }
        if (!iso_def.no_isolation) {
            bi.dom->has_iso_strategy = true;
        }

        std::set<std::string> matched_iso_elems;
        for (auto& pol : m_impl->channel_policies) {
            bool target_match = false;
            if (!iso_def.elements.empty()) {
                for (const auto& el : iso_def.elements) {
                    if (pol->matches_upf_path(el, m_intent.design_top)) {
                        target_match = true;
                        matched_iso_elems.insert(el);
                    }
                }
            } else if (pol->is_boundary) {
                const bool match_out = (pol->owner_domain == bi.dom);
                const bool match_in  = (pol->sink_domain == bi.dom);
                if (iso_def.applies_to == applies_to_e::OUTPUTS) target_match = match_out;
                else if (iso_def.applies_to == applies_to_e::INPUTS) target_match = match_in;
                else target_match = (match_out || match_in);

                if (target_match && iso_def.diff_supply_only && pol->owner_domain && pol->sink_domain) {
                    if (!pol->owner_domain->primary_power_net.empty() &&
                        pol->owner_domain->primary_power_net == pol->sink_domain->primary_power_net &&
                        pol->owner_domain->primary_ground_net == pol->sink_domain->primary_ground_net)
                    {
                        target_match = false;
                    }
                }
            }
            if (target_match && (!iso_def.source_supply_set.empty() || !iso_def.sink_supply_set.empty())) {
                if (!domain_matches_ss(pol->owner_domain, iso_def.source_supply_set) ||
                    !domain_matches_ss(pol->sink_domain, iso_def.sink_supply_set))
                {
                    target_match = false;
                }
            }
            for (const auto& ex : iso_def.exclude_elements) {
                if (pol->matches_upf_path(ex, m_intent.design_top)) {
                    target_match = false;
                    break;
                }
            }
            if (target_match) {
                pol->has_iso_rule = !iso_def.no_isolation;
                pol->no_isolation = iso_def.no_isolation;
                pol->clamp_val    = iso_def.clamp_value;
                bi.policies.push_back(pol.get());
            }
        }
        for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
            const auto& ev = m_ext_vars[idx];
            bool target_match = false;
            const std::string ev_dom_name = find_domain_for_path(ev.hier_path);
            sclp_runtime_domain* ev_owner = (!ev_dom_name.empty() && m_domains.count(ev_dom_name))
                ? m_domains[ev_dom_name].get()
                : nullptr;
            sclp_runtime_domain* ev_sink = (!ev.sink_domain.empty() && m_domains.count(ev.sink_domain))
                ? m_domains[ev.sink_domain].get()
                : nullptr;

            if (!iso_def.elements.empty()) {
                for (const auto& el : iso_def.elements) {
                    if (upf_path_matches(ev.hier_path, el, m_intent.design_top)) {
                        target_match = true;
                        matched_iso_elems.insert(el);
                    }
                }
            } else if (ev_owner && ev_sink && ev_owner != ev_sink) {
                const bool match_out = (ev_owner == bi.dom);
                const bool match_in  = (ev_sink == bi.dom);
                if (iso_def.applies_to == applies_to_e::OUTPUTS) target_match = match_out;
                else if (iso_def.applies_to == applies_to_e::INPUTS) target_match = match_in;
                else target_match = (match_out || match_in);

                if (target_match && iso_def.diff_supply_only) {
                    if (!ev_owner->primary_power_net.empty() &&
                        ev_owner->primary_power_net == ev_sink->primary_power_net &&
                        ev_owner->primary_ground_net == ev_sink->primary_ground_net)
                    {
                        target_match = false;
                    }
                }
            }
            if (target_match && (!iso_def.source_supply_set.empty() || !iso_def.sink_supply_set.empty())) {
                if (!domain_matches_ss(ev_owner, iso_def.source_supply_set) ||
                    !domain_matches_ss(ev_sink, iso_def.sink_supply_set))
                {
                    target_match = false;
                }
            }
            for (const auto& ex : iso_def.exclude_elements) {
                if (upf_path_matches(ev.hier_path, ex, m_intent.design_top)) {
                    target_match = false;
                    break;
                }
            }
            if (target_match) {
                m_impl->ext_var_has_iso[idx]   = iso_def.no_isolation ? 0u : 1u;
                m_impl->ext_var_no_iso[idx]    = iso_def.no_isolation ? 1u : 0u;
                m_impl->ext_var_clamp_val[idx] = iso_def.clamp_value;
                bi.ext_var_indices.push_back(idx);
            }
        }
        for (const auto& el : iso_def.elements) {
            if (!matched_iso_elems.count(el)) {
                std::string msg = "Isolation strategy '" + iso_name + "' element '" + el +
                                  "' matched no SystemC channel, boundary port, or external variable";
                SC_REPORT_WARNING(SCLP_ID_ELABORATION_, msg.c_str());
            }
        }
        m_impl->isolations.push_back(std::move(bi));
    }

    for (const auto& [ret_name, ret_def] : m_intent.retentions) {
        auto dit = m_domains.find(ret_def.domain);
        if (dit == m_domains.end()) continue;

        impl::bound_ret br;
        br.def                   = ret_def;
        br.dom                   = dit->second.get();
        br.dom->has_ret_strategy = true;
        br.save_sig              = bool_signal_reader::bind(ret_def.save_signal, m_intent.design_top, m_ext_vars, m_external_mode);
        br.restore_sig           = bool_signal_reader::bind(ret_def.restore_signal, m_intent.design_top, m_ext_vars, m_external_mode);
        if (!ret_def.use_retention_as_primary) {
            if (!ret_def.save_signal.empty() && !br.save_sig.valid()) {
                std::string msg = "Retention strategy '" + ret_name + "' save_signal '" +
                                  ret_def.save_signal + "' resolved to no SystemC signal/port";
                SC_REPORT_WARNING(SCLP_ID_ELABORATION_, msg.c_str());
            }
            if (!ret_def.restore_signal.empty() && !br.restore_sig.valid()) {
                std::string msg = "Retention strategy '" + ret_name + "' restore_signal '" +
                                  ret_def.restore_signal + "' resolved to no SystemC signal/port";
                SC_REPORT_WARNING(SCLP_ID_ELABORATION_, msg.c_str());
            }
        }
        if (br.save_sig.valid() && br.save_sig.change_ev) sensitivity_events.insert(br.save_sig.change_ev);
        if (br.restore_sig.valid() && br.restore_sig.change_ev) sensitivity_events.insert(br.restore_sig.change_ev);

        auto bind_cond_tokens = [&](const std::string& expr) {
            size_t pos = 0;
            while (pos < expr.size()) {
                while (pos < expr.size() &&
                       !(std::isalnum(static_cast<unsigned char>(expr[pos])) ||
                         expr[pos] == '_' || expr[pos] == '.' || expr[pos] == '/')) {
                    ++pos;
                }
                size_t s = pos;
                while (pos < expr.size() &&
                       (std::isalnum(static_cast<unsigned char>(expr[pos])) ||
                        expr[pos] == '_' || expr[pos] == '.' || expr[pos] == '/')) {
                    ++pos;
                }
                std::string tok = expr.substr(s, pos - s);
                if (tok.empty() || tok == "0" || tok == "1" || str_to_lower(tok) == "true" || str_to_lower(tok) == "false") {
                    continue;
                }
                std::string norm_tok = upf_design_intent::normalize_path(tok, m_intent.design_top);
                auto r = bool_signal_reader::bind(norm_tok, m_intent.design_top, m_ext_vars);
                if (!r.valid()) r = bool_signal_reader::bind(tok, m_intent.design_top, m_ext_vars);
                if (r.valid()) {
                    if (r.change_ev) sensitivity_events.insert(r.change_ev);
                    br.cond_vars.emplace_back(tok, r);
                    if (norm_tok != tok) br.cond_vars.emplace_back(norm_tok, r);
                }
            }
        };
        bind_cond_tokens(ret_def.save_condition);
        bind_cond_tokens(ret_def.restore_condition);
        bind_cond_tokens(ret_def.retention_condition);

        for (auto& pol : m_impl->channel_policies) {
            if (pol->owner_domain != br.dom || pol->is_boundary) continue;
            if (retention_strategy_matches_path(m_intent, ret_def, pol->channel->name())) {
                pol->is_retained = true;
                br.policies.push_back(pol.get());
            }
        }
        for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
            if (find_domain_for_path(m_ext_vars[idx].hier_path) == ret_def.domain &&
                retention_strategy_matches_path(m_intent, ret_def, m_ext_vars[idx].hier_path))
            {
                br.ext_var_indices.push_back(idx);
            }
        }
        m_impl->retentions.push_back(std::move(br));
    }

    // Bind dual-rail SRAM / unpacked memory arrays
    for (size_t idx = 0; idx < m_mem_arrays.size(); ++idx) {
        const auto& ma = m_mem_arrays[idx];
        impl::bound_mem bm;
        bm.mem_idx = idx;
        std::string dname = ma.periphery_domain.empty() ? find_domain_for_path(ma.hier_path) : ma.periphery_domain;
        if (!dname.empty() && m_domains.count(dname)) {
            bm.periph_dom = m_domains[dname].get();
        }
        bm.array_net = ma.array_supply_net;
        if (bm.array_net.empty() && bm.periph_dom) {
            for (const auto& [rname, rdef] : m_intent.retentions) {
                if (rdef.domain != bm.periph_dom->name) continue;
                std::vector<std::string> ret_elems;
                std::vector<std::string> ret_excls;
                m_intent.expand_retention_strategy(rdef, ret_elems, ret_excls);
                bool excluded = false;
                for (const auto& ex : ret_excls) {
                    if (upf_path_matches(ma.hier_path, ex, m_intent.design_top)) {
                        excluded = true;
                        break;
                    }
                }
                if (excluded) continue;
                bool elem_ok = ret_elems.empty();
                for (const auto& el : ret_elems) {
                    if (upf_path_matches(ma.hier_path, el, m_intent.design_top)) {
                        elem_ok = true;
                        break;
                    }
                }
                if (elem_ok) {
                    if (!rdef.retention_power_net.empty()) {
                        bm.array_net = rdef.retention_power_net;
                    } else if (!rdef.retention_supply_set.empty() &&
                               m_intent.supply_sets.count(rdef.retention_supply_set))
                    {
                        bm.array_net = m_intent.supply_sets.at(rdef.retention_supply_set).power_net;
                    }
                    if (!bm.array_net.empty()) break;
                }
            }
            if (bm.array_net.empty()) {
                bm.array_net = bm.periph_dom->primary_power_net;
            }
        }
        m_impl->memories.push_back(std::move(bm));
    }

    // 6. Initialize PST descriptors
    for (const auto& [pname, pdef] : m_intent.psts) {
        sclp_pst_status st;
        st.pst_name = pname;
        for (const auto& [row_name, _] : pdef.states) {
            st.legal_state_names.push_back(row_name);
        }
        m_pst_status[pname] = std::move(st);
    }

    // 7. Spawn dynamic kernel evaluation methods (skipped in standalone external-simulator mode)
    if (!m_external_mode) {
        auto alive = m_alive;
        sc_core::sc_spawn_options opts;
        opts.spawn_method();
        for (const auto* ev : sensitivity_events) {
            opts.set_sensitivity(ev);
        }
        m_impl->eval_proc = sc_core::sc_spawn(
            [this, alive]() {
                if (!*alive) return;
                this->evaluate_power_network();
            },
            sc_core::sc_gen_unique_name("__sclp_power_eval__"),
            &opts);

        if (!clocks.empty()) {
            sc_core::sc_spawn_options clk_opts;
            clk_opts.spawn_method();
            clk_opts.dont_initialize();
            for (auto* c : clocks) {
                clk_opts.set_sensitivity(&c->posedge_event());
                clk_opts.set_sensitivity(&c->negedge_event());
            }
            m_impl->clk_sync_proc = sc_core::sc_spawn(
                [this, alive]() {
                    if (!*alive) return;
                    m_impl->on_clock_edge(*this);
                },
                sc_core::sc_gen_unique_name("__sclp_clk_sync__"),
                &clk_opts);
        }

        if (!input_activity_events.empty()) {
            sc_core::sc_spawn_options act_opts;
            act_opts.spawn_method();
            act_opts.dont_initialize();
            for (const auto* ev : input_activity_events) {
                act_opts.set_sensitivity(ev);
            }
            m_impl->activity_proc = sc_core::sc_spawn(
                [this, alive]() {
                    if (!*alive) return;
                    m_impl->on_domain_input_activity(*this);
                },
                sc_core::sc_gen_unique_name("__sclp_dom_activity__"),
                &act_opts);
        }
    }

    m_elaborated = true;

    for (auto& hook : m_persistent_elab_hooks) {
        hook(*this);
    }
    for (auto& hook : m_elab_hooks) {
        hook(*this);
    }
}

} // namespace sc_lp
