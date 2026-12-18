/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_pst_checker.cpp -- Quiescent SC_PRE_TIMESTEP Power State Table legality,
                          PST / `add_power_state -transition` transition checks,
                          runtime cross-domain voltage level-shifter checks, and
                          time-zero static UPF/PST/RTL sign-off lint
                          (`--lp-lint` / `sc_lp::upf::run_static_lint`).

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_kernel_internal.h"

#include <set>
#include <sstream>

namespace sc_lp {

using namespace kernel_detail;

void sclp_simcontext::check_psts_and_shifters() {
    if (!m_enabled) return;

    // 1. Evaluate all PST tables and PST state transitions against settled supply states
    auto find_port_state = [&](const std::string& sup_name,
                               const std::string& exp_state) -> const upf_port_state_def* {
        auto pit = m_intent.supply_ports.find(sup_name);
        if (pit != m_intent.supply_ports.end()) {
            auto sit = pit->second.states.find(exp_state);
            if (sit != pit->second.states.end()) return &sit->second;
        }
        // Check supply ports connected to `sup_name` if `sup_name` is a supply net
        for (const auto& conn : m_intent.connections) {
            if (conn.net_name == sup_name) {
                for (const auto& pname : conn.port_names) {
                    auto cpit = m_intent.supply_ports.find(pname);
                    if (cpit != m_intent.supply_ports.end()) {
                        auto sit = cpit->second.states.find(exp_state);
                        if (sit != cpit->second.states.end()) return &sit->second;
                    }
                }
            }
        }
        // Check switch output port states if `sup_name` is a switched net
        for (const auto& [sw_name, sw_def] : m_intent.power_switches) {
            if (sw_def.output_supply_port.second == sup_name) {
                const std::string sw_port = sw_name + "/" + sw_def.output_supply_port.first;
                auto spit = m_intent.supply_ports.find(sw_port);
                if (spit != m_intent.supply_ports.end()) {
                    auto sit = spit->second.states.find(exp_state);
                    if (sit != spit->second.states.end()) return &sit->second;
                }
            }
        }
        return nullptr;
    };

    auto resolve_pst_supply_val = [&](const std::string& sup_name) -> supply_net_type {
        auto ssit = m_intent.supply_sets.find(sup_name);
        if (ssit != m_intent.supply_sets.end() && !ssit->second.power_net.empty()) {
            return get_supply(ssit->second.power_net);
        }
        return get_supply(sup_name);
    };

    for (const auto& [pst_name, pst_def] : m_intent.psts) {
        auto& st_out = m_pst_status[pst_name];
        st_out.active_state.clear();
        st_out.is_legal = false;

        for (const auto& [row_name, row_states] : pst_def.states) {
            if (row_states.size() != pst_def.supplies.size()) continue;
            bool row_matches = true;
            for (size_t i = 0; i < pst_def.supplies.size(); ++i) {
                const std::string& sup_name       = pst_def.supplies[i];
                const std::string& exp_port_state = row_states[i];

                bool cell_ok = false;
                auto ssit = m_intent.supply_sets.find(sup_name);
                if (ssit != m_intent.supply_sets.end() && ssit->second.states.count(exp_port_state)) {
                    const auto ait = m_impl->active_ss_states.find(sup_name);
                    cell_ok = (ait != m_impl->active_ss_states.end() && ait->second == exp_port_state);
                } else {
                    const supply_net_type actual = resolve_pst_supply_val(sup_name);
                    if (const upf_port_state_def* ps = find_port_state(sup_name, exp_port_state)) {
                        if (ps->state == supply_state_e::OFF) {
                            cell_ok = (actual.state == supply_state_e::OFF);
                        } else if (ps->state == supply_state_e::UNDETERMINED) {
                            cell_ok = (actual.state == supply_state_e::UNDETERMINED);
                        } else {
                            cell_ok = (actual.state == ps->state &&
                                       actual.voltage_uv >= ps->min_voltage_uv &&
                                       actual.voltage_uv <= ps->max_voltage_uv);
                        }
                    } else {
                        const std::string low = str_to_lower(exp_port_state);
                        if (low == "off") cell_ok = (actual.state == supply_state_e::OFF);
                        else if (low == "partial" || low == "partial_on") cell_ok = (actual.state == supply_state_e::PARTIAL_ON);
                        else if (low == "undetermined") cell_ok = (actual.state == supply_state_e::UNDETERMINED);
                        else cell_ok = (actual.state == supply_state_e::FULL_ON);
                    }
                }
                if (!cell_ok) {
                    row_matches = false;
                    break;
                }
            }
            if (row_matches) {
                st_out.active_state = row_name;
                st_out.is_legal     = true;
                break;
            }
        }

        if (!st_out.is_legal && !pst_def.states.empty()) {
            std::ostringstream oss;
            oss << "Illegal Power State Table tuple on PST '" << pst_name << "' at "
                << sc_core::sc_time_stamp() << ": {";
            for (size_t i = 0; i < pst_def.supplies.size(); ++i) {
                if (i) oss << ", ";
                const std::string& sup = pst_def.supplies[i];
                auto ssit = m_intent.supply_sets.find(sup);
                if (ssit != m_intent.supply_sets.end() && !m_impl->active_ss_states[sup].empty()) {
                    oss << sup << "=" << m_impl->active_ss_states[sup];
                } else {
                    oss << sup << "=" << resolve_pst_supply_val(sup);
                }
            }
            oss << "}";
            const std::string msg = oss.str();
            m_pst_violations.push_back(sclp_pst_violation{
                sc_core::sc_time_stamp(),
                pst_violation_kind_e::PST_ILLEGAL_TUPLE,
                pst_name,
                st_out.prev_active_state,
                "<ILLEGAL>",
                msg
            });
            SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
        } else if (st_out.is_legal && !st_out.active_state.empty()) {
            if (!st_out.prev_active_state.empty() && st_out.prev_active_state != st_out.active_state) {
                const bool legal = is_upf_transition_legal(
                    pst_def.transitions, st_out.prev_active_state, st_out.active_state);
                m_state_transitions.push_back(sclp_state_transition{
                    sc_core::sc_time_stamp(),
                    pst_name,
                    st_out.prev_active_state,
                    st_out.active_state,
                    legal
                });
                if (!legal) {
                    std::ostringstream oss;
                    oss << "Illegal PST state transition on PST '" << pst_name << "' at "
                        << sc_core::sc_time_stamp() << ": " << st_out.prev_active_state
                        << " -> " << st_out.active_state;
                    const std::string msg = oss.str();
                    m_pst_violations.push_back(sclp_pst_violation{
                        sc_core::sc_time_stamp(),
                        pst_violation_kind_e::PST_ILLEGAL_TRANSITION,
                        pst_name,
                        st_out.prev_active_state,
                        st_out.active_state,
                        msg
                    });
                    SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                }
            }
            st_out.prev_active_state = st_out.active_state;
        }
    }

    // 2. Check settled UPF 2.1+ supply_set, domain, and power_state_group `-transition` legality
    for (const auto& [ss_name, ss_def] : m_intent.supply_sets) {
        const std::string& cur = m_impl->active_ss_states[ss_name];
        if (cur.empty()) continue;
        std::string& prev = m_impl->prev_ss_states[ss_name];
        if (!prev.empty() && prev != cur) {
            const bool legal = is_upf_transition_legal(ss_def.transitions, prev, cur);
            m_state_transitions.push_back(sclp_state_transition{
                sc_core::sc_time_stamp(),
                ss_name,
                prev,
                cur,
                legal
            });
            if (!legal) {
                std::ostringstream oss;
                oss << "Illegal power state transition on supply set '" << ss_name << "' at "
                    << sc_core::sc_time_stamp() << ": " << prev << " -> " << cur;
                const std::string msg = oss.str();
                m_pst_violations.push_back(sclp_pst_violation{
                    sc_core::sc_time_stamp(),
                    pst_violation_kind_e::SUPPLY_SET_ILLEGAL_TRANSITION,
                    ss_name,
                    prev,
                    cur,
                    msg
                });
                SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
            }
        }
        prev = cur;
    }

    for (auto& [dname, dom] : m_domains) {
        const std::string& cur = dom->active_power_state;
        if (cur.empty()) continue;
        const auto& ddef = m_intent.domains.at(dname);
        const std::vector<upf_transition_def>* rules = &ddef.transitions;
        if (rules->empty() && !dom->primary_supply_set.empty() && m_intent.supply_sets.count(dom->primary_supply_set)) {
            rules = &m_intent.supply_sets.at(dom->primary_supply_set).transitions;
        }
        if (!dom->prev_active_power_state.empty() && dom->prev_active_power_state != cur) {
            const bool legal = is_upf_transition_legal(*rules, dom->prev_active_power_state, cur);
            m_state_transitions.push_back(sclp_state_transition{
                sc_core::sc_time_stamp(),
                dname,
                dom->prev_active_power_state,
                cur,
                legal
            });
            if (!legal) {
                std::ostringstream oss;
                oss << "Illegal power state transition on domain '" << dname << "' at "
                    << sc_core::sc_time_stamp() << ": " << dom->prev_active_power_state << " -> " << cur;
                const std::string msg = oss.str();
                m_pst_violations.push_back(sclp_pst_violation{
                    sc_core::sc_time_stamp(),
                    pst_violation_kind_e::DOMAIN_ILLEGAL_TRANSITION,
                    dname,
                    dom->prev_active_power_state,
                    cur,
                    msg
                });
                SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
            }
        }
        dom->prev_active_power_state = cur;
    }

    for (const auto& [gname, gdef] : m_intent.power_state_groups) {
        const std::string& cur = m_impl->active_group_states[gname];
        if (cur.empty()) continue;
        std::string& prev = m_impl->prev_group_states[gname];
        if (!prev.empty() && prev != cur) {
            const bool legal = is_upf_transition_legal(gdef.transitions, prev, cur);
            m_state_transitions.push_back(sclp_state_transition{
                sc_core::sc_time_stamp(),
                gname,
                prev,
                cur,
                legal
            });
            if (!legal) {
                std::ostringstream oss;
                oss << "Illegal power state transition on group '" << gname << "' at "
                    << sc_core::sc_time_stamp() << ": " << prev << " -> " << cur;
                const std::string msg = oss.str();
                m_pst_violations.push_back(sclp_pst_violation{
                    sc_core::sc_time_stamp(),
                    pst_violation_kind_e::GROUP_ILLEGAL_TRANSITION,
                    gname,
                    prev,
                    cur,
                    msg
                });
                SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
            }
        }
        prev = cur;
    }

    // 3. Check cross-domain voltage compatibility against set_level_shifter & set_port_attributes
    auto resolve_supply = [&](const std::string& ss_or_net, const sclp_runtime_domain* dom) -> supply_net_type {
        if (!ss_or_net.empty()) {
            auto sit = m_intent.supply_sets.find(ss_or_net);
            if (sit != m_intent.supply_sets.end()) {
                return get_supply(sit->second.power_net);
            }
            return get_supply(ss_or_net);
        }
        return dom ? get_supply(dom->primary_power_net) : supply_net_type{supply_state_e::FULL_ON, 1'000'000};
    };

    for (const auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain) continue;
        if (pol->owner_domain->simstate != simstate_e::NORMAL ||
            pol->sink_domain->simstate != simstate_e::NORMAL) continue;

        const supply_net_type s_src = resolve_supply(pol->driver_supply_override, pol->owner_domain);
        const supply_net_type s_dst = resolve_supply(pol->receiver_supply_override, pol->sink_domain);
        if ((s_src.state != supply_state_e::FULL_ON && s_src.state != supply_state_e::PARTIAL_ON) ||
            (s_dst.state != supply_state_e::FULL_ON && s_dst.state != supply_state_e::PARTIAL_ON))
        {
            continue;
        }

        const int32_t v_src = s_src.voltage_uv;
        const int32_t v_dst = s_dst.voltage_uv;
        const int32_t diff  = std::abs(v_src - v_dst);
        if (diff <= 50'000) continue;

        bool covered = false;
        for (const auto& [ls_name, ls_def] : m_intent.level_shifters) {
            if (!ls_matches_channel(ls_def, *pol, m_intent.design_top)) continue;
            if (ls_covers_voltage_delta(ls_def, v_src, v_dst, diff)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            std::ostringstream oss;
            oss << "Missing or mismatched level shifter on '" << pol->channel->name()
                << "' (" << pol->owner_domain->name << " " << v_src << "uV -> "
                << pol->sink_domain->name << " " << v_dst << "uV)";
            SC_REPORT_ERROR(SCLP_ID_LS_VIOLATION_, oss.str().c_str());
        }
    }

    for (const auto& ev : m_ext_vars) {
        if (ev.sink_domain.empty()) continue;
        const std::string src_dname = find_domain_for_path(ev.hier_path);
        auto src_it = m_domains.find(src_dname);
        auto dst_it = m_domains.find(ev.sink_domain);
        if (src_it == m_domains.end() || dst_it == m_domains.end()) continue;
        const sclp_runtime_domain* src_dom = src_it->second.get();
        const sclp_runtime_domain* dst_dom = dst_it->second.get();
        if (src_dom == dst_dom) continue;
        if (src_dom->simstate != simstate_e::NORMAL ||
            dst_dom->simstate != simstate_e::NORMAL)
        {
            continue;
        }

        const supply_net_type s_src = resolve_supply("", src_dom);
        const supply_net_type s_dst = resolve_supply("", dst_dom);
        if ((s_src.state != supply_state_e::FULL_ON && s_src.state != supply_state_e::PARTIAL_ON) ||
            (s_dst.state != supply_state_e::FULL_ON && s_dst.state != supply_state_e::PARTIAL_ON))
        {
            continue;
        }

        const int32_t v_src = s_src.voltage_uv;
        const int32_t v_dst = s_dst.voltage_uv;
        const int32_t diff  = std::abs(v_src - v_dst);
        if (diff <= 50'000) continue;

        bool covered = false;
        for (const auto& [ls_name, ls_def] : m_intent.level_shifters) {
            if (!ls_matches_ext_var(ls_def, ev, src_dom, dst_dom, m_intent.design_top)) continue;
            if (ls_covers_voltage_delta(ls_def, v_src, v_dst, diff)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            std::ostringstream oss;
            oss << "Missing or mismatched level shifter on external signal '" << ev.hier_path
                << "' (" << src_dom->name << " " << v_src << "uV -> "
                << dst_dom->name << " " << v_dst << "uV)";
            SC_REPORT_ERROR(SCLP_ID_LS_VIOLATION_, oss.str().c_str());
        }
    }
}

size_t sclp_simcontext::run_static_lint(bool promote_to_error) {
    m_last_lint_count = 0;
    if (!m_enabled || !m_elaborated || m_intent.empty()) {
        return 0;
    }

    size_t findings = 0;
    auto report_lint = [&](const std::string& msg) {
        ++findings;
        if (promote_to_error) {
            SC_REPORT_ERROR(SCLP_ID_LINT_, msg.c_str());
        } else {
            SC_REPORT_WARNING(SCLP_ID_LINT_, msg.c_str());
        }
    };

    auto resolve_ss_or_net = [&](const std::string& ss_or_net, const sclp_runtime_domain* dom) -> std::string {
        if (!ss_or_net.empty()) {
            auto sit = m_intent.supply_sets.find(ss_or_net);
            if (sit != m_intent.supply_sets.end() && !sit->second.power_net.empty()) {
                return sit->second.power_net;
            }
            return ss_or_net;
        }
        return dom ? dom->primary_power_net : std::string{};
    };

    auto cell_is_off = [&](const std::string& sup_col, const std::string& cell_tok) -> bool {
        auto pit = m_intent.supply_ports.find(sup_col);
        if (pit != m_intent.supply_ports.end() && pit->second.states.count(cell_tok)) {
            return pit->second.states.at(cell_tok).state == supply_state_e::OFF;
        }
        return str_to_lower(cell_tok) == "off";
    };

    auto find_pst_col = [&](const upf_pst_def& pst, const std::string& net) -> int {
        if (net.empty()) return -1;
        for (size_t i = 0; i < pst.supplies.size(); ++i) {
            if (pst.supplies[i] == net) return static_cast<int>(i);
        }
        for (const auto& conn : m_intent.connections) {
            if (conn.net_name == net) {
                for (const auto& p : conn.port_names) {
                    for (size_t i = 0; i < pst.supplies.size(); ++i) {
                        if (pst.supplies[i] == p) return static_cast<int>(i);
                    }
                }
            }
        }
        for (const auto& [sw_name, sw_def] : m_intent.power_switches) {
            if (sw_def.output_supply_port.second == net) {
                const std::string sw_port = sw_name + "/" + sw_def.output_supply_port.first;
                for (size_t i = 0; i < pst.supplies.size(); ++i) {
                    if (pst.supplies[i] == sw_port) return static_cast<int>(i);
                }
            }
        }
        return -1;
    };

    auto can_supply_turn_off = [&](const std::string& net) -> bool {
        if (net.empty()) return false;
        for (const auto& [sw_name, sw_def] : m_intent.power_switches) {
            if (sw_def.output_supply_port.second == net) return true;
        }
        auto check_port_off = [&](const std::string& pname) -> bool {
            auto pit = m_intent.supply_ports.find(pname);
            if (pit == m_intent.supply_ports.end()) return false;
            for (const auto& [_, ps] : pit->second.states) {
                if (ps.state == supply_state_e::OFF) return true;
            }
            return false;
        };
        if (check_port_off(net)) return true;
        for (const auto& conn : m_intent.connections) {
            if (conn.net_name == net) {
                for (const auto& p : conn.port_names) {
                    if (check_port_off(p)) return true;
                }
            }
        }
        for (const auto& [_, pst_def] : m_intent.psts) {
            const int col = find_pst_col(pst_def, net);
            if (col >= 0) {
                for (const auto& [_, row] : pst_def.states) {
                    if (static_cast<size_t>(col) < row.size() && cell_is_off(pst_def.supplies[col], row[col])) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    auto can_domain_collapse = [&](const sclp_runtime_domain* dom) -> bool {
        if (!dom || !dom->simstate_behavior_enabled) return false;
        if (can_supply_turn_off(dom->primary_power_net)) return true;
        auto dit = m_intent.domains.find(dom->name);
        if (dit != m_intent.domains.end()) {
            for (const auto& [_, st] : dit->second.states) {
                if (!st.illegal && st.has_explicit_simstate && st.simstate != simstate_e::NORMAL) return true;
            }
        }
        if (!dom->primary_supply_set.empty() && m_intent.supply_sets.count(dom->primary_supply_set)) {
            for (const auto& [_, st] : m_intent.supply_sets.at(dom->primary_supply_set).states) {
                if (!st.illegal && st.has_explicit_simstate && st.simstate != simstate_e::NORMAL) return true;
            }
        }
        return false;
    };

    auto can_src_off_while_dst_on = [&](const sclp_runtime_domain* src, const sclp_runtime_domain* dst) -> bool {
        if (!src || !dst || src == dst) return false;
        if (!can_domain_collapse(src)) return false;
        if (!src->primary_power_net.empty() && src->primary_power_net == dst->primary_power_net) return false;

        bool any_pst_covers_both = false;
        bool seen_off_to_on      = false;
        for (const auto& [_, pst_def] : m_intent.psts) {
            const int c_src = find_pst_col(pst_def, src->primary_power_net);
            const int c_dst = find_pst_col(pst_def, dst->primary_power_net);
            if (c_src >= 0 && c_dst >= 0) {
                any_pst_covers_both = true;
                for (const auto& [_, row] : pst_def.states) {
                    if (static_cast<size_t>(c_src) < row.size() && static_cast<size_t>(c_dst) < row.size()) {
                        if (cell_is_off(pst_def.supplies[c_src], row[c_src]) &&
                            !cell_is_off(pst_def.supplies[c_dst], row[c_dst]))
                        {
                            seen_off_to_on = true;
                        }
                    }
                }
            }
        }
        return any_pst_covers_both ? seen_off_to_on : true;
    };

    // Rule 1: LINT_ISO_MISSING -- un-isolated boundary crossing from collapsible source to active sink
    for (const auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain) continue;
        if (pol->owner_domain == pol->sink_domain) continue;
        if (pol->has_iso_rule || pol->no_isolation) continue;
        if (can_src_off_while_dst_on(pol->owner_domain, pol->sink_domain)) {
            std::ostringstream oss;
            oss << "[LINT_ISO_MISSING] Un-isolated boundary signal '" << pol->channel->name()
                << "' crosses from collapsible domain '" << pol->owner_domain->name
                << "' to active domain '" << pol->sink_domain->name << "'";
            report_lint(oss.str());
        }
    }
    for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
        const auto& ev = m_ext_vars[idx];
        if (ev.sink_domain.empty()) continue;
        const std::string src_dname = find_domain_for_path(ev.hier_path);
        auto src_it = m_domains.find(src_dname);
        auto dst_it = m_domains.find(ev.sink_domain);
        if (src_it == m_domains.end() || dst_it == m_domains.end()) continue;
        const sclp_runtime_domain* src_dom = src_it->second.get();
        const sclp_runtime_domain* dst_dom = dst_it->second.get();
        if (src_dom == dst_dom) continue;
        const bool has_iso = idx < m_impl->ext_var_has_iso.size() && m_impl->ext_var_has_iso[idx] != 0;
        const bool no_iso  = idx < m_impl->ext_var_no_iso.size() && m_impl->ext_var_no_iso[idx] != 0;
        if (has_iso || no_iso) continue;
        if (can_src_off_while_dst_on(src_dom, dst_dom)) {
            std::ostringstream oss;
            oss << "[LINT_ISO_MISSING] Un-isolated external boundary signal '" << ev.hier_path
                << "' crosses from collapsible domain '" << src_dom->name
                << "' to active domain '" << dst_dom->name << "'";
            report_lint(oss.str());
        }
    }

    // Rule 2: LINT_ISO_SELF_SUPPLY -- isolation cell on collapsible domain powered by switched/missing self rail
    for (const auto& [iso_name, iso_def] : m_intent.isolations) {
        if (iso_def.no_isolation) continue;
        auto dit = m_domains.find(iso_def.domain);
        if (dit == m_domains.end() || !can_domain_collapse(dit->second.get())) continue;
        const sclp_runtime_domain* dom = dit->second.get();

        std::string iso_net = iso_def.isolation_power_net;
        if (iso_net.empty() && !iso_def.isolation_supply_set.empty() &&
            m_intent.supply_sets.count(iso_def.isolation_supply_set))
        {
            iso_net = m_intent.supply_sets.at(iso_def.isolation_supply_set).power_net;
        }

        if (iso_net.empty()) {
            if (iso_def.location == location_e::SELF) {
                std::ostringstream oss;
                oss << "[LINT_ISO_SELF_SUPPLY] Isolation strategy '" << iso_name
                    << "' on collapsible domain '" << dom->name
                    << "' uses -location self without an independent isolation supply";
                report_lint(oss.str());
            }
        } else if (iso_net == dom->primary_power_net || can_supply_turn_off(iso_net)) {
            std::ostringstream oss;
            oss << "[LINT_ISO_SELF_SUPPLY] Isolation strategy '" << iso_name
                << "' on collapsible domain '" << dom->name
                << "' is powered by collapsible rail '" << iso_net << "'";
            report_lint(oss.str());
        }
    }

    // Rule 3: LINT_RET_SUPPLY_OFF -- retention strategy powered by primary or collapsible supply rail
    for (const auto& [ret_name, ret_def] : m_intent.retentions) {
        auto dit = m_domains.find(ret_def.domain);
        if (dit == m_domains.end() || !can_domain_collapse(dit->second.get())) continue;
        const sclp_runtime_domain* dom = dit->second.get();

        std::string ret_net = ret_def.retention_power_net;
        if (ret_net.empty() && !ret_def.retention_supply_set.empty() &&
            m_intent.supply_sets.count(ret_def.retention_supply_set))
        {
            ret_net = m_intent.supply_sets.at(ret_def.retention_supply_set).power_net;
        }

        if (ret_net.empty() || ret_net == dom->primary_power_net || can_supply_turn_off(ret_net)) {
            std::ostringstream oss;
            oss << "[LINT_RET_SUPPLY_OFF] Retention strategy '" << ret_name
                << "' on collapsible domain '" << dom->name
                << "' uses collapsible or primary rail '"
                << (ret_net.empty() ? dom->primary_power_net : ret_net) << "'";
            report_lint(oss.str());
        }
    }

    // Static active-voltage resolver across PST rows and port states for Rules 4 & 5
    std::function<std::vector<int32_t>(const upf_pst_def*, const std::vector<std::string>*, const std::string&, int)>
        resolve_net_uvs = [&](const upf_pst_def* pst,
                              const std::vector<std::string>* row,
                              const std::string& net,
                              int depth) -> std::vector<int32_t>
    {
        std::vector<int32_t> out;
        if (net.empty() || depth > 6) return out;

        auto push_uniq = [&](int32_t uv) {
            if (uv > 0 && std::find(out.begin(), out.end(), uv) == out.end()) out.push_back(uv);
        };

        if (pst && row) {
            const int col = find_pst_col(*pst, net);
            if (col >= 0 && static_cast<size_t>(col) < row->size()) {
                const std::string& sup_col  = pst->supplies[col];
                const std::string& cell_tok = (*row)[col];
                if (cell_is_off(sup_col, cell_tok)) {
                    return out; // inactive in this PST row
                }
                auto pit = m_intent.supply_ports.find(sup_col);
                if (pit != m_intent.supply_ports.end() && pit->second.states.count(cell_tok)) {
                    const int32_t uv = pit->second.states.at(cell_tok).nom_voltage_uv;
                    if (uv > 0) {
                        push_uniq(uv);
                        return out;
                    }
                }
            }
        }

        // Trace feeding power switches (including multi-rail supply muxes)
        for (const auto& [_, sw_def] : m_intent.power_switches) {
            if (sw_def.output_supply_port.second == net) {
                if (!sw_def.input_supply_ports.empty()) {
                    for (const auto& [_, in_net] : sw_def.input_supply_ports) {
                        for (int32_t uv : resolve_net_uvs(pst, row, in_net, depth + 1)) push_uniq(uv);
                    }
                } else if (!sw_def.input_supply_port.second.empty()) {
                    for (int32_t uv : resolve_net_uvs(pst, row, sw_def.input_supply_port.second, depth + 1)) push_uniq(uv);
                }
            }
        }
        if (!out.empty()) return out;

        // Check port states directly on net or connected ports
        auto add_port_uvs = [&](const std::string& pname) {
            auto pit = m_intent.supply_ports.find(pname);
            if (pit == m_intent.supply_ports.end()) return;
            for (const auto& [_, ps] : pit->second.states) {
                if (ps.state != supply_state_e::OFF) push_uniq(ps.nom_voltage_uv);
            }
        };
        add_port_uvs(net);
        for (const auto& conn : m_intent.connections) {
            if (conn.net_name == net) {
                for (const auto& p : conn.port_names) add_port_uvs(p);
            }
        }
        if (!out.empty()) return out;

        const supply_net_type cur = get_supply(net);
        if (cur.state != supply_state_e::OFF) push_uniq(cur.voltage_uv);
        return out;
    };

    auto collect_crossing_pairs_nets = [&](const std::string& src_net,
                                           const std::string& dst_net) -> std::vector<std::pair<int32_t, int32_t>> {
        std::vector<std::pair<int32_t, int32_t>> pairs;
        auto add_cross = [&](const std::vector<int32_t>& svs, const std::vector<int32_t>& dvs) {
            for (int32_t sv : svs) {
                for (int32_t dv : dvs) {
                    std::pair<int32_t, int32_t> pr{sv, dv};
                    if (std::find(pairs.begin(), pairs.end(), pr) == pairs.end()) {
                        pairs.push_back(pr);
                    }
                }
            }
        };

        if (!m_intent.psts.empty()) {
            for (const auto& [_, pst_def] : m_intent.psts) {
                for (const auto& [_, row] : pst_def.states) {
                    if (row.size() != pst_def.supplies.size()) continue;
                    add_cross(resolve_net_uvs(&pst_def, &row, src_net, 0),
                              resolve_net_uvs(&pst_def, &row, dst_net, 0));
                }
            }
        } else {
            add_cross(resolve_net_uvs(nullptr, nullptr, src_net, 0),
                      resolve_net_uvs(nullptr, nullptr, dst_net, 0));
        }
        return pairs;
    };

    auto collect_crossing_pairs = [&](const sclp_channel_policy_impl& pol) -> std::vector<std::pair<int32_t, int32_t>> {
        const std::string src_net = resolve_ss_or_net(pol.driver_supply_override, pol.owner_domain);
        const std::string dst_net = resolve_ss_or_net(pol.receiver_supply_override, pol.sink_domain);
        return collect_crossing_pairs_nets(src_net, dst_net);
    };

    // Rule 4: LINT_LS_MISSING -- static voltage delta > 50mV without covering set_level_shifter
    for (const auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain) continue;
        if (pol->owner_domain == pol->sink_domain) continue;

        for (const auto& [v_src, v_dst] : collect_crossing_pairs(*pol)) {
            const int32_t diff = std::abs(v_src - v_dst);
            if (diff <= 50'000) continue;

            bool covered = false;
            for (const auto& [_, ls_def] : m_intent.level_shifters) {
                if (!ls_matches_channel(ls_def, *pol, m_intent.design_top)) continue;
                if (ls_covers_voltage_delta(ls_def, v_src, v_dst, diff)) {
                    covered = true;
                    break;
                }
            }
            if (!covered) {
                std::ostringstream oss;
                oss << "[LINT_LS_MISSING] Boundary signal '" << pol->channel->name()
                    << "' (" << pol->owner_domain->name << " " << (v_src / 1000) << " mV -> "
                    << pol->sink_domain->name << " " << (v_dst / 1000)
                    << " mV) lacks a covering set_level_shifter";
                report_lint(oss.str());
                break; // report once per uncovered boundary signal
            }
        }
    }
    for (const auto& ev : m_ext_vars) {
        if (ev.sink_domain.empty()) continue;
        const std::string src_dname = find_domain_for_path(ev.hier_path);
        auto src_it = m_domains.find(src_dname);
        auto dst_it = m_domains.find(ev.sink_domain);
        if (src_it == m_domains.end() || dst_it == m_domains.end()) continue;
        const sclp_runtime_domain* src_dom = src_it->second.get();
        const sclp_runtime_domain* dst_dom = dst_it->second.get();
        if (src_dom == dst_dom) continue;

        for (const auto& [v_src, v_dst] :
             collect_crossing_pairs_nets(src_dom->primary_power_net, dst_dom->primary_power_net))
        {
            const int32_t diff = std::abs(v_src - v_dst);
            if (diff <= 50'000) continue;

            bool covered = false;
            for (const auto& [_, ls_def] : m_intent.level_shifters) {
                if (!ls_matches_ext_var(ls_def, ev, src_dom, dst_dom, m_intent.design_top)) continue;
                if (ls_covers_voltage_delta(ls_def, v_src, v_dst, diff)) {
                    covered = true;
                    break;
                }
            }
            if (!covered) {
                std::ostringstream oss;
                oss << "[LINT_LS_MISSING] External boundary signal '" << ev.hier_path
                    << "' (" << src_dom->name << " " << (v_src / 1000) << " mV -> "
                    << dst_dom->name << " " << (v_dst / 1000)
                    << " mV) lacks a covering set_level_shifter";
                report_lint(oss.str());
                break;
            }
        }
    }

    // Rule 5: LINT_LS_REDUNDANT -- set_level_shifter covers no crossing with active delta > threshold
    for (const auto& [ls_name, ls_def] : m_intent.level_shifters) {
        bool needed = false;
        for (const auto& pol : m_impl->channel_policies) {
            if (!ls_matches_channel(ls_def, *pol, m_intent.design_top)) continue;
            for (const auto& [v_src, v_dst] : collect_crossing_pairs(*pol)) {
                const int32_t diff = std::abs(v_src - v_dst);
                if (diff <= ls_def.threshold_uv) continue;
                if (ls_def.rule == ls_rule_e::BOTH ||
                    (ls_def.rule == ls_rule_e::LOW_TO_HIGH && v_src < v_dst) ||
                    (ls_def.rule == ls_rule_e::HIGH_TO_LOW && v_src > v_dst))
                {
                    needed = true;
                    break;
                }
            }
            if (needed) break;
        }
        if (!needed) {
            for (const auto& ev : m_ext_vars) {
                if (ev.sink_domain.empty()) continue;
                const std::string src_dname = find_domain_for_path(ev.hier_path);
                auto src_it = m_domains.find(src_dname);
                auto dst_it = m_domains.find(ev.sink_domain);
                if (src_it == m_domains.end() || dst_it == m_domains.end()) continue;
                const sclp_runtime_domain* src_dom = src_it->second.get();
                const sclp_runtime_domain* dst_dom = dst_it->second.get();
                if (!ls_matches_ext_var(ls_def, ev, src_dom, dst_dom, m_intent.design_top)) continue;
                for (const auto& [v_src, v_dst] :
                     collect_crossing_pairs_nets(src_dom->primary_power_net, dst_dom->primary_power_net))
                {
                    const int32_t diff = std::abs(v_src - v_dst);
                    if (diff <= ls_def.threshold_uv) continue;
                    if (ls_def.rule == ls_rule_e::BOTH ||
                        (ls_def.rule == ls_rule_e::LOW_TO_HIGH && v_src < v_dst) ||
                        (ls_def.rule == ls_rule_e::HIGH_TO_LOW && v_src > v_dst))
                    {
                        needed = true;
                        break;
                    }
                }
                if (needed) break;
            }
        }
        if (!needed) {
            std::ostringstream oss;
            oss << "[LINT_LS_REDUNDANT] Level shifter strategy '" << ls_name
                << "' on domain '" << ls_def.domain
                << "' covers no boundary crossing with active voltage delta > "
                << (ls_def.threshold_uv / 1000) << " mV";
            report_lint(oss.str());
        }
    }

    // Rule 6: LINT_INRUSH_UNSTAGGERED -- switches under set_inrush_limit share identical control or lack -ack_delay
    for (const auto& lim : m_intent.inrush_limits) {
        std::vector<const upf_power_switch_def*> matched_sw;
        for (const auto& [_, sw_def] : m_intent.power_switches) {
            if (!lim.domain.empty() && sw_def.domain != lim.domain) continue;
            if (!lim.supply_net.empty()) {
                bool feeds = (sw_def.input_supply_port.second == lim.supply_net);
                for (const auto& [_, in_net] : sw_def.input_supply_ports) {
                    if (in_net == lim.supply_net) {
                        feeds = true;
                        break;
                    }
                }
                if (!feeds) continue;
            }
            matched_sw.push_back(&sw_def);
        }
        if (matched_sw.size() <= lim.max_concurrent) continue;

        size_t zero_delay_cnt = 0;
        std::map<std::string, std::vector<std::string>> ctrl_groups;
        for (const auto* swp : matched_sw) {
            bool has_pos_delay = false;
            for (const auto& [_, d_ns] : swp->ack_delays_ns) {
                if (d_ns > 0.0) {
                    has_pos_delay = true;
                    break;
                }
            }
            if (!has_pos_delay) ++zero_delay_cnt;

            std::string sig_key;
            for (const auto& [_, cp_path] : swp->control_ports) {
                if (!sig_key.empty()) sig_key += ",";
                sig_key += cp_path;
            }
            if (!sig_key.empty()) {
                ctrl_groups[sig_key].push_back(swp->name);
            }
        }

        if (zero_delay_cnt > 0 && matched_sw.size() > lim.max_concurrent) {
            std::ostringstream oss;
            oss << "[LINT_INRUSH_UNSTAGGERED] Inrush limit (" << lim.max_concurrent << ") on '"
                << (lim.supply_net.empty() ? lim.domain : lim.supply_net) << "' covers "
                << matched_sw.size() << " switches, but " << zero_delay_cnt
                << " switch(es) lack non-zero -ack_delay";
            report_lint(oss.str());
        }
        for (const auto& [ctrl_sig, sw_names] : ctrl_groups) {
            if (sw_names.size() > lim.max_concurrent) {
                std::ostringstream oss;
                oss << "[LINT_INRUSH_UNSTAGGERED] " << sw_names.size()
                    << " switches share identical control signal '" << ctrl_sig
                    << "', exceeding set_inrush_limit " << lim.max_concurrent;
                report_lint(oss.str());
            }
        }
    }

    m_last_lint_count = findings;
    return findings;
}

} // namespace sc_lp
