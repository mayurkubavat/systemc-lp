/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_supply_solver.cpp -- Topological fixed-point power-switch evaluator,
                            multi-driver `-resolve` supply net solver, delayed
                            `-ack_port` driver, and `add_power_state` supply-set,
                            group, and domain state evaluator.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_kernel_internal.h"

namespace sc_lp {

using namespace kernel_detail;

void sclp_simcontext::impl::solve_supply_switches(sclp_simcontext& ctx) {
    std::vector<supply_net_type>          final_sw_out(switches.size(), supply_net_type{supply_state_e::OFF, 0});
    std::vector<bool>                     final_sw_fault(switches.size(), false);
    std::unordered_map<std::string, bool> final_net_resolve_fault;

    for (size_t iter = 0; iter < switches.size() + 1; ++iter) {
        bool changed = false;
        std::unordered_map<std::string, std::vector<supply_net_type>> net_drivers;
        final_net_resolve_fault.clear();

        for (size_t sw_idx = 0; sw_idx < switches.size(); ++sw_idx) {
            auto& sw = switches[sw_idx];
            std::unordered_map<std::string, bool> vars;
            for (const auto& [cname, creader] : sw.ctrls) {
                vars[cname] = creader.read();
            }

            bool has_err = false;
            for (const auto& err_st : sw.def.error_states) {
                switch_expr_parser parser(err_st.boolean_expr, vars);
                if (parser.eval()) {
                    has_err = true;
                    break;
                }
            }

            bool any_off = false;
            for (const auto& off_st : sw.def.off_states) {
                switch_expr_parser parser(off_st.boolean_expr, vars);
                if (parser.eval()) {
                    any_off = true;
                    break;
                }
            }

            auto find_in_net = [&](const std::string& in_port_name) -> std::string {
                for (const auto& [pname, nname] : sw.def.input_supply_ports) {
                    if (pname == in_port_name) return nname;
                }
                return sw.def.input_supply_ports.empty()
                    ? sw.def.input_supply_port.second
                    : sw.def.input_supply_ports.front().second;
            };

            std::vector<std::string> active_in_nets;
            for (const auto& on_st : sw.def.on_states) {
                switch_expr_parser parser(on_st.boolean_expr, vars);
                if (parser.eval()) {
                    const std::string net = find_in_net(on_st.input_supply_port);
                    if (std::find(active_in_nets.begin(), active_in_nets.end(), net) == active_in_nets.end()) {
                        active_in_nets.push_back(net);
                    }
                }
            }

            std::vector<std::string> partial_in_nets;
            for (const auto& pst : sw.def.on_partial_states) {
                switch_expr_parser parser(pst.boolean_expr, vars);
                if (parser.eval()) {
                    const std::string net = find_in_net(pst.input_supply_port);
                    if (std::find(partial_in_nets.begin(), partial_in_nets.end(), net) == partial_in_nets.end()) {
                        partial_in_nets.push_back(net);
                    }
                }
            }

            const bool any_on              = !active_in_nets.empty();
            const bool any_partial         = !partial_in_nets.empty();
            const bool multi_in_contention = (active_in_nets.size() > 1) || (any_on && any_partial);
            const bool on_off_contention   = (any_on || any_partial) && any_off;
            const bool sw_fault            = has_err || multi_in_contention || on_off_contention;

            supply_net_type next_out{supply_state_e::OFF, 0};
            if (sw_fault) {
                next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
            } else {
                if (any_on) {
                    const supply_net_type in_val = ctx.get_supply(active_in_nets.front());
                    if (in_val.state == supply_state_e::FULL_ON || in_val.state == supply_state_e::PARTIAL_ON) {
                        next_out = in_val;
                    } else if (in_val.state == supply_state_e::UNDETERMINED) {
                        next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                    }
                } else if (any_partial) {
                    const supply_net_type in_val = ctx.get_supply(partial_in_nets.front());
                    if (in_val.state == supply_state_e::FULL_ON || in_val.state == supply_state_e::PARTIAL_ON) {
                        next_out = supply_net_type{supply_state_e::PARTIAL_ON, in_val.voltage_uv};
                    } else if (in_val.state == supply_state_e::UNDETERMINED) {
                        next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                    }
                } else if (!sw.def.off_states.empty() && !any_off) {
                    next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                }
            }

            final_sw_fault[sw_idx] = sw_fault;
            final_sw_out[sw_idx]   = next_out;

            const std::string& out_net = sw.def.output_supply_port.second;
            if (!out_net.empty()) {
                net_drivers[out_net].push_back(next_out);
                ctx.m_net_values[sw.def.name + "/" + sw.def.output_supply_port.first] = next_out;
            }
        }

        for (const auto& [out_net, drvs] : net_drivers) {
            supply_resolve_e res_mode = supply_resolve_e::UNRESOLVED;
            auto nit = ctx.m_intent.supply_nets.find(out_net);
            if (nit != ctx.m_intent.supply_nets.end()) res_mode = nit->second.resolve;

            supply_net_type resolved{supply_state_e::OFF, 0};
            bool resolve_fault = false;

            if (drvs.size() == 1) {
                resolved = drvs.front();
            } else {
                std::vector<supply_net_type> active_drvs;
                bool any_undet = false;
                for (const auto& d : drvs) {
                    if (d.state == supply_state_e::UNDETERMINED) any_undet = true;
                    else if (d.state != supply_state_e::OFF) active_drvs.push_back(d);
                }
                if (any_undet) {
                    resolved = supply_net_type{supply_state_e::UNDETERMINED, 0};
                } else if (active_drvs.empty()) {
                    resolved = supply_net_type{supply_state_e::OFF, 0};
                } else if (active_drvs.size() == 1) {
                    resolved = active_drvs.front();
                } else {
                    if (res_mode == supply_resolve_e::PARALLEL) {
                        resolved = active_drvs.front();
                        for (size_t k = 1; k < active_drvs.size(); ++k) {
                            if (active_drvs[k].state != resolved.state ||
                                std::abs(active_drvs[k].voltage_uv - resolved.voltage_uv) > 1'000)
                            {
                                resolved      = supply_net_type{supply_state_e::UNDETERMINED, 0};
                                resolve_fault = true;
                                break;
                            }
                        }
                    } else {
                        resolved      = supply_net_type{supply_state_e::UNDETERMINED, 0};
                        resolve_fault = true;
                    }
                }
            }

            final_net_resolve_fault[out_net] = resolve_fault;

            if (ctx.m_net_values[out_net] != resolved) {
                ctx.m_net_values[out_net] = resolved;
                for (const auto& conn : ctx.m_intent.connections) {
                    if (conn.net_name == out_net) {
                        for (const auto& p : conn.port_names) ctx.m_net_values[p] = resolved;
                    }
                }
                changed = true;
            }
        }
        if (!changed) break;
    }

    // Commit switch faults, -ack_port / -ack_delay timers, and net resolution faults once after convergence.
    const sc_core::sc_time now = sc_core::sc_time_stamp();
    for (size_t sw_idx = 0; sw_idx < switches.size(); ++sw_idx) {
        auto& sw = switches[sw_idx];
        if (final_sw_fault[sw_idx]) {
            if (!sw.fault_latched) {
                sw.fault_latched = true;
                std::string msg = "Control contention or error_state active on power switch '" + sw.def.name + "'";
                SC_REPORT_ERROR(SCLP_ID_SUPPLY_, msg.c_str());
            }
        } else {
            sw.fault_latched = false;
        }

        const supply_net_type& next_out = final_sw_out[sw_idx];
        const bool sw_ready = (next_out.state == supply_state_e::FULL_ON ||
                               next_out.state == supply_state_e::PARTIAL_ON);
        for (auto& ba : sw.acks) {
            bool next_ack = ba.actual_high;
            if (!ba.initialized || ba.delay_ns <= 0.0) {
                ba.target_high  = sw_ready;
                ba.pending_rise = false;
                next_ack        = sw_ready;
            } else {
                if (!sw_ready) {
                    ba.target_high  = false;
                    ba.pending_rise = false;
                    if (ba.delay_ev) ba.delay_ev->cancel();
                    next_ack = false;
                } else {
                    if (!ba.target_high) {
                        ba.target_high     = true;
                        ba.pending_rise    = true;
                        ba.rise_ready_time = now + sc_core::sc_time(ba.delay_ns, sc_core::SC_NS);
                        if (ba.delay_ev) {
                            ba.delay_ev->notify(sc_core::sc_time(ba.delay_ns, sc_core::SC_NS));
                        }
                    }
                    if (ba.pending_rise && now >= ba.rise_ready_time) {
                        ba.pending_rise = false;
                        next_ack        = true;
                    }
                }
            }

            if (!ba.initialized || ba.actual_high != next_ack) {
                ba.initialized = true;
                ba.actual_high = next_ack;
                if (ba.ack_pol && ba.ack_chan) {
                    ba.ack_pol->initialized = true;
                    ba.ack_pol->ack_high    = next_ack;
                    ba.ack_chan->trigger_power_update();
                } else if (ba.ext_write_fn) {
                    ba.ext_write_fn(next_ack);
                }
            }
        }
    }

    for (const auto& [out_net, resolve_fault] : final_net_resolve_fault) {
        if (resolve_fault) {
            if (!net_resolve_fault_latched[out_net]) {
                net_resolve_fault_latched[out_net] = true;
                std::string msg = "Supply resolution conflict on net '" + out_net + "'";
                SC_REPORT_ERROR(SCLP_ID_SUPPLY_, msg.c_str());
            }
        } else {
            net_resolve_fault_latched[out_net] = false;
        }
    }

    // Multi-switch inrush-current concurrency guard across active -ack_delay ramp windows
    if ((sc_core::sc_is_running() || ctx.is_external_mode()) && !ctx.m_intent.inrush_limits.empty()) {
        const sc_core::sc_time now = sc_core::sc_time_stamp();
        for (size_t idx = 0; idx < ctx.m_intent.inrush_limits.size(); ++idx) {
            const auto& lim = ctx.m_intent.inrush_limits[idx];
            std::vector<std::string> ramping_switches;

            for (const auto& sw : switches) {
                if (!lim.domain.empty() && sw.def.domain != lim.domain) continue;
                if (!lim.supply_net.empty()) {
                    bool feeds_from_net = (sw.def.input_supply_port.second == lim.supply_net);
                    for (const auto& [_, in_net] : sw.def.input_supply_ports) {
                        if (in_net == lim.supply_net) {
                            feeds_from_net = true;
                            break;
                        }
                    }
                    if (!feeds_from_net) continue;
                }

                bool is_ramping = false;
                for (const auto& ba : sw.acks) {
                    if (ba.pending_rise && now < ba.rise_ready_time) {
                        is_ramping = true;
                        break;
                    }
                }
                if (is_ramping) {
                    ramping_switches.push_back(sw.def.name);
                }
            }

            const std::string key = std::to_string(idx) + ":" + lim.supply_net + ":" + lim.domain;
            if (ramping_switches.size() > lim.max_concurrent) {
                if (!inrush_fault_latched[key]) {
                    inrush_fault_latched[key] = true;
                    std::string msg = "Inrush current limit exceeded";
                    if (!lim.supply_net.empty()) msg += " on supply '" + lim.supply_net + "'";
                    if (!lim.domain.empty()) msg += " in domain '" + lim.domain + "'";
                    msg += ": " + std::to_string(ramping_switches.size()) +
                           " power switches ramping concurrently (limit " +
                           std::to_string(lim.max_concurrent) + "): {";
                    for (size_t k = 0; k < ramping_switches.size(); ++k) {
                        if (k) msg += ", ";
                        msg += ramping_switches[k];
                    }
                    msg += "}";
                    SC_REPORT_ERROR(SCLP_ID_SUPPLY_, msg.c_str());
                }
            } else {
                inrush_fault_latched[key] = false;
            }
        }
    }
}

void sclp_simcontext::impl::evaluate_power_states(
    sclp_simcontext&                                     ctx,
    std::unordered_map<std::string, bool>&               logic_vars_out,
    std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates_out)
{
    logic_vars_out.clear();
    next_simstates_out.clear();

    for (const auto& sw : switches) {
        for (const auto& [cn, cr] : sw.ctrls) logic_vars_out[cn] = cr.read();
    }
    for (const auto& bi : isolations) {
        if (!bi.def.isolation_signal.empty() && bi.ctrl_sig.valid()) {
            logic_vars_out[bi.def.isolation_signal] = bi.ctrl_sig.read();
        }
    }

    // 1. Supply set power states
    for (const auto& ss_kv : ctx.m_intent.supply_sets) {
        const std::string& ss_name       = ss_kv.first;
        const upf_supply_set_def& ss_def = ss_kv.second;
        active_ss_states[ss_name].clear();
        for (const auto& [st_name, entry] : ss_def.states) {
            auto sup_lookup = [&](const std::string& tok) -> supply_net_type {
                if (tok == "power")  return ctx.get_supply(ss_def.power_net);
                if (tok == "ground") return ss_def.ground_net.empty()
                    ? supply_net_type{supply_state_e::FULL_ON, 0}
                    : ctx.get_supply(ss_def.ground_net);
                return ctx.get_supply(tok);
            };
            auto st_lookup = [&](const std::string& tok) -> std::string {
                auto it = active_ss_states.find(tok);
                return (it != active_ss_states.end()) ? it->second : std::string{};
            };
            bool ok = true;
            if (!entry.supply_expr.empty()) {
                upf_supply_expr_parser sp(entry.supply_expr, sup_lookup, st_lookup);
                ok = sp.eval();
            }
            if (ok && !entry.logic_expr.empty()) {
                switch_expr_parser lp(entry.logic_expr, logic_vars_out);
                ok = lp.eval();
            }
            if (ok) {
                active_ss_states[ss_name] = st_name;
                const std::string key = "ss:" + ss_name + ":" + st_name;
                if (entry.illegal) {
                    if (!illegal_state_latched[key]) {
                        illegal_state_latched[key] = true;
                        std::string msg = "Supply set '" + ss_name + "' entered illegal power state '" + st_name + "'";
                        ctx.m_pst_violations.push_back(sclp_pst_violation{
                            sc_core::sc_time_stamp(),
                            pst_violation_kind_e::SUPPLY_SET_ILLEGAL_STATE,
                            ss_name,
                            prev_ss_states[ss_name],
                            st_name,
                            msg
                        });
                        SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                    }
                } else {
                    illegal_state_latched[key] = false;
                }
                break;
            } else {
                illegal_state_latched["ss:" + ss_name + ":" + st_name] = false;
            }
        }
    }

    // 2. Domain power states & simstates
    for (auto& dom_kv : ctx.m_domains) {
        const std::string& dname = dom_kv.first;
        auto& dom                = dom_kv.second;
        const auto& ddef         = ctx.m_intent.domains.at(dname);
        supply_net_type pwr{supply_state_e::FULL_ON, 1'000'000};
        if (!dom->primary_power_net.empty()) {
            pwr = ctx.get_supply(dom->primary_power_net);
        }
        bool gnd_ok = true;
        if (!dom->primary_ground_net.empty()) {
            const auto gnd = ctx.get_supply(dom->primary_ground_net);
            gnd_ok = (gnd.state == supply_state_e::FULL_ON && gnd.voltage_uv == 0);
        }

        simstate_e next_st = simstate_e::NORMAL;
        if (!gnd_ok || pwr.state == supply_state_e::OFF || pwr.state == supply_state_e::UNDETERMINED || pwr.voltage_uv <= 0) {
            next_st = simstate_e::CORRUPT;
        } else if (pwr.state == supply_state_e::PARTIAL_ON) {
            next_st = simstate_e::CORRUPT_STATE_ON_CHANGE;
        }

        const std::map<std::string, upf_power_state_entry>* state_map = &ddef.states;
        if (state_map->empty() && !dom->primary_supply_set.empty() && ctx.m_intent.supply_sets.count(dom->primary_supply_set)) {
            state_map = &ctx.m_intent.supply_sets.at(dom->primary_supply_set).states;
        }
        dom->active_power_state.clear();
        for (const auto& [st_name, entry] : *state_map) {
            auto sup_lookup = [&](const std::string& tok) -> supply_net_type {
                if (tok == "power" || tok == "primary.power") return pwr;
                if (tok == "ground" || tok == "primary.ground") {
                    return dom->primary_ground_net.empty()
                        ? supply_net_type{supply_state_e::FULL_ON, 0}
                        : ctx.get_supply(dom->primary_ground_net);
                }
                if (ctx.m_intent.supply_sets.count(tok)) {
                    return ctx.get_supply(ctx.m_intent.supply_sets.at(tok).power_net);
                }
                return ctx.get_supply(tok);
            };
            auto st_lookup = [&](const std::string& tok) -> std::string {
                if (tok == "primary" && !dom->primary_supply_set.empty()) {
                    return active_ss_states[dom->primary_supply_set];
                }
                auto it = active_ss_states.find(tok);
                if (it != active_ss_states.end()) return it->second;
                auto dit = ctx.m_domains.find(tok);
                return (dit != ctx.m_domains.end()) ? dit->second->active_power_state : std::string{};
            };
            bool ok = true;
            if (!entry.supply_expr.empty()) {
                upf_supply_expr_parser sp(entry.supply_expr, sup_lookup, st_lookup);
                ok = sp.eval();
            }
            if (ok && !entry.logic_expr.empty()) {
                switch_expr_parser lp(entry.logic_expr, logic_vars_out);
                ok = lp.eval();
            }
            if (ok) {
                dom->active_power_state = st_name;
                if (entry.has_explicit_simstate) {
                    next_st = entry.simstate;
                }
                const std::string key = "dom:" + dname + ":" + st_name;
                if (entry.illegal) {
                    if (!illegal_state_latched[key]) {
                        illegal_state_latched[key] = true;
                        std::string msg = "Domain '" + dname + "' entered illegal power state '" + st_name + "'";
                        ctx.m_pst_violations.push_back(sclp_pst_violation{
                            sc_core::sc_time_stamp(),
                            pst_violation_kind_e::DOMAIN_ILLEGAL_STATE,
                            dname,
                            dom->prev_active_power_state,
                            st_name,
                            msg
                        });
                        SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                    }
                } else {
                    illegal_state_latched[key] = false;
                }
                break;
            } else {
                illegal_state_latched["dom:" + dname + ":" + st_name] = false;
            }
        }

        // IEEE 1801 set_simstate_behavior DISABLE suppresses domain-wide corruption
        if (!dom->simstate_behavior_enabled) {
            next_st = simstate_e::NORMAL;
        }
        next_simstates_out[dom.get()] = next_st;
    }

    // 3. Power state groups (`create_power_state_group` + `add_power_state -group`)
    for (const auto& [gname, gdef] : ctx.m_intent.power_state_groups) {
        active_group_states[gname].clear();
        for (const auto& [st_name, entry] : gdef.states) {
            auto sup_lookup = [&](const std::string& tok) -> supply_net_type {
                if (ctx.m_intent.supply_sets.count(tok)) {
                    return ctx.get_supply(ctx.m_intent.supply_sets.at(tok).power_net);
                }
                return ctx.get_supply(tok);
            };
            auto st_lookup = [&](const std::string& tok) -> std::string {
                auto sit = active_ss_states.find(tok);
                if (sit != active_ss_states.end()) return sit->second;
                auto dit = ctx.m_domains.find(tok);
                if (dit != ctx.m_domains.end()) return dit->second->active_power_state;
                auto git = active_group_states.find(tok);
                return (git != active_group_states.end()) ? git->second : std::string{};
            };
            bool ok = true;
            if (!entry.supply_expr.empty()) {
                upf_supply_expr_parser sp(entry.supply_expr, sup_lookup, st_lookup);
                ok = sp.eval();
            }
            if (ok && !entry.logic_expr.empty()) {
                switch_expr_parser lp(entry.logic_expr, logic_vars_out);
                ok = lp.eval();
            }
            if (ok) {
                active_group_states[gname] = st_name;
                const std::string key = "grp:" + gname + ":" + st_name;
                if (entry.illegal) {
                    if (!illegal_state_latched[key]) {
                        illegal_state_latched[key] = true;
                        std::string msg = "Power state group '" + gname + "' entered illegal state '" + st_name + "'";
                        ctx.m_pst_violations.push_back(sclp_pst_violation{
                            sc_core::sc_time_stamp(),
                            pst_violation_kind_e::GROUP_ILLEGAL_STATE,
                            gname,
                            prev_group_states[gname],
                            st_name,
                            msg
                        });
                        SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                    }
                } else {
                    illegal_state_latched[key] = false;
                }
                break;
            } else {
                illegal_state_latched["grp:" + gname + ":" + st_name] = false;
            }
        }
    }
}

} // namespace sc_lp
