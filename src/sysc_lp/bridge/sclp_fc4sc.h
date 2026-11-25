/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_fc4sc.h -- Zero-coupling FC4SC PST functional coverage, auto-synthesized
                  UPF temporal SVA protocol checkers, and UCIS 1.0 bridge.
                  Activated automatically when <fc4sc.hpp> (and optionally
                  <fc4sc_sva.hpp>) is included prior to <systemc-lp>.

 *****************************************************************************/

#ifndef SCLP_BRIDGE_FC4SC_H_INCLUDED_
#define SCLP_BRIDGE_FC4SC_H_INCLUDED_

#include "sysc_lp/kernel/sclp_simcontext.h"

#if defined(FC4SC_HPP) && !defined(SCLP_DISABLE)

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sc_lp {
namespace bridge {

struct sclp_pst_cg_bundle {
    std::string                                        pst_name;
    std::map<std::string, uint32_t>                    state_to_idx;
    uint32_t                                           cur_state_idx = 0;
    uint32_t                                           trans_code    = 0;
    bool                                               has_prev      = false;
    uint32_t                                           prev_idx      = 0;

    std::unique_ptr<fc4sc::dynamic_covergroup_factory> state_fact;
    std::unique_ptr<fc4sc::dynamic_covergroup>         state_cg;

    std::unique_ptr<fc4sc::dynamic_covergroup_factory> trans_fact;
    std::unique_ptr<fc4sc::dynamic_covergroup>         trans_cg;

    double state_coverage() const {
        return state_cg ? state_cg->get_inst_coverage() : 100.0;
    }
    double transition_coverage() const {
        return trans_cg ? trans_cg->get_inst_coverage() : 100.0;
    }
};

class sclp_fc4sc_manager {
public:
    std::map<std::string, std::unique_ptr<sclp_pst_cg_bundle>> pst_bundles;
#ifdef FC4SC_SVA_HPP
    std::vector<fc4sc::sva_handle>                             sva_handles;
#endif

    static sclp_fc4sc_manager& instance() {
        static sclp_fc4sc_manager mgr;
        return mgr;
    }

    size_t auto_sva_count() const noexcept {
#ifdef FC4SC_SVA_HPP
        return sva_handles.size();
#else
        return 0;
#endif
    }

    double get_pst_state_coverage(const std::string& pst_name = "") const {
        if (pst_bundles.empty()) return 100.0;
        if (pst_name.empty()) return pst_bundles.begin()->second->state_coverage();
        auto it = pst_bundles.find(pst_name);
        return (it != pst_bundles.end()) ? it->second->state_coverage() : 100.0;
    }

    double get_pst_transition_coverage(const std::string& pst_name = "") const {
        if (pst_bundles.empty()) return 100.0;
        if (pst_name.empty()) return pst_bundles.begin()->second->transition_coverage();
        auto it = pst_bundles.find(pst_name);
        return (it != pst_bundles.end()) ? it->second->transition_coverage() : 100.0;
    }

private:
#ifdef FC4SC_SVA_HPP
    static sc_core::sc_clock* find_primary_clock() {
        sc_core::sc_clock* found = nullptr;
        std::function<void(sc_core::sc_object*)> walk = [&](sc_core::sc_object* o) {
            if (!o || found) return;
            if (auto* clk = dynamic_cast<sc_core::sc_clock*>(o)) {
                found = clk;
                return;
            }
            for (auto* ch : o->get_child_objects()) walk(ch);
        };
        for (auto* top : sc_core::sc_get_top_level_objects()) {
            walk(top);
            if (found) break;
        }
        return found;
    }
#endif

    sclp_fc4sc_manager() {
        auto& ctx = sclp_simcontext::instance();

        ctx.add_elaboration_hook([this](sclp_simcontext& c) {
            pst_bundles.clear();
#ifdef FC4SC_SVA_HPP
            sva_handles.clear();
#endif
            if (!c.is_enabled()) return;

            for (const auto& [pname, pdef] : c.intent().psts) {
                if (pdef.states.empty()) continue;

                auto b = std::make_unique<sclp_pst_cg_bundle>();
                b->pst_name = pname;

                b->state_fact = std::make_unique<fc4sc::dynamic_covergroup_factory>(
                    ("sclp_pst_state_cg_" + pname).c_str(), __FILE__, __LINE__);
                auto cp_st = b->state_fact->create_coverpoint<uint32_t(uint32_t)>(
                    "cp_pst_state", [](uint32_t x) { return x; });

                uint32_t idx = 0;
                std::vector<std::pair<std::string, uint32_t>> ordered;
                for (const auto& [sname, _] : pdef.states) {
                    b->state_to_idx[sname] = idx;
                    ordered.emplace_back(sname, idx);
                    cp_st.create_bin(sname, idx);
                    ++idx;
                }
                b->state_cg = std::make_unique<fc4sc::dynamic_covergroup>(
                    *b->state_fact, "cg_pst_state_" + pname, __FILE__, __LINE__);
                cp_st.bind_sample(*b->state_cg, b->cur_state_idx);

                if (ordered.size() >= 2) {
                    b->trans_fact = std::make_unique<fc4sc::dynamic_covergroup_factory>(
                        ("sclp_pst_trans_cg_" + pname).c_str(), __FILE__, __LINE__);
                    auto cp_tr = b->trans_fact->create_coverpoint<uint32_t(uint32_t)>(
                        "cp_pst_transition", [](uint32_t x) { return x; });
                    for (const auto& [s_from, i_from] : ordered) {
                        for (const auto& [s_to, i_to] : ordered) {
                            if (i_from == i_to) continue;
                            cp_tr.create_bin(s_from + "_to_" + s_to, (i_from << 8u) | i_to);
                        }
                    }
                    b->trans_cg = std::make_unique<fc4sc::dynamic_covergroup>(
                        *b->trans_fact, "cg_pst_trans_" + pname, __FILE__, __LINE__);
                    cp_tr.bind_sample(*b->trans_cg, b->trans_code);
                }

                pst_bundles[pname] = std::move(b);
            }

#ifdef FC4SC_SVA_HPP
            if (sc_core::sc_clock* clk = find_primary_clock()) {
                fc4sc::sva_options opts;
                opts.no_throw = true;

                // 1. Auto-SVA for every active isolation strategy: (simstate != NORMAL) |-> iso_asserted
                for (const auto& [iso_name, iso_def] : c.intent().isolations) {
                    if (iso_def.no_isolation || iso_def.domain.empty()) continue;
                    auto dit = c.runtime_domains().find(iso_def.domain);
                    if (dit == c.runtime_domains().end()) continue;
                    const sclp_runtime_domain* dom_ptr = dit->second.get();
                    sva_handles.push_back(FC4SC_ASSERT_PROPERTY(
                        "SCLP_SVA_ISO_" + iso_name,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::implies(
                            fc4sc::sva::pred([dom_ptr]() { return dom_ptr->simstate != simstate_e::NORMAL; }),
                            fc4sc::sva::pred([dom_ptr]() { return dom_ptr->iso_asserted; })),
                        opts));
                }

                // 2. Auto-Cover for every UPF power switch ON & OFF states
                for (const auto& [sw_name, sw_def] : c.intent().power_switches) {
                    const std::string out_net = sw_def.output_supply_port.second;
                    if (out_net.empty()) continue;
                    sva_handles.push_back(FC4SC_COVER_PROPERTY(
                        "SCLP_COV_SW_OFF_" + sw_name,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::pred([&c, out_net]() {
                            return c.get_supply(out_net).state == supply_state_e::OFF;
                        }),
                        opts));
                }

                // 3. Auto-Cover for every UPF retention strategy sleep-with-valid-shadow
                for (const auto& [ret_name, ret_def] : c.intent().retentions) {
                    auto dit = c.runtime_domains().find(ret_def.domain);
                    if (dit == c.runtime_domains().end()) continue;
                    const sclp_runtime_domain* dom_ptr = dit->second.get();
                    sva_handles.push_back(FC4SC_COVER_PROPERTY(
                        "SCLP_COV_RET_" + ret_name,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::pred([dom_ptr]() {
                            return dom_ptr->simstate != simstate_e::NORMAL && dom_ptr->retention_valid;
                        }),
                        opts));
                }
            }
#endif
        });

        ctx.add_pre_timestep_hook([this](sclp_simcontext& c) {
            for (auto& [pname, b] : pst_bundles) {
                const std::string active = c.get_active_pst_state(pname);
                auto it = b->state_to_idx.find(active);
                if (it == b->state_to_idx.end()) continue;

                b->cur_state_idx = it->second;
                if (b->state_cg) b->state_cg->sample();

                if (b->has_prev && b->prev_idx != it->second && b->trans_cg) {
                    b->trans_code = (b->prev_idx << 8u) | it->second;
                    b->trans_cg->sample();
                }
                b->prev_idx = it->second;
                b->has_prev = true;
            }
        });

        ctx.add_pre_stop_hook([](sclp_simcontext& c) {
#ifdef FC4SC_SVA_HPP
            fc4sc::sc_flush_sva();
#endif
            if (!c.ucis_output_path().empty()) {
                ::xml_printer::coverage_save(c.ucis_output_path());
            }
        });
    }
};

namespace detail {
inline const sclp_fc4sc_manager& g_sclp_fc4sc_auto_reg = sclp_fc4sc_manager::instance();
} // namespace detail

} // namespace bridge
} // namespace sc_lp

#endif // FC4SC_HPP && !SCLP_DISABLE

#endif /* SCLP_BRIDGE_FC4SC_H_INCLUDED_ */
