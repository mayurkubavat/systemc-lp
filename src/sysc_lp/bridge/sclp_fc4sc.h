/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_fc4sc.h -- Zero-coupling FC4SC PST functional coverage, legal-transition
                  bin filtering, auto-synthesized UPF temporal SVA protocol
                  checkers, off-domain assertion suspension (`disable_iff`),
                  and UCIS 1.0 bridge.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_simcontext.h"

// 1. FC4SC Dynamic Covergroups & UCIS XML Export (activated once <fc4sc.hpp> is visible)
#if defined(FC4SC_HPP) && !defined(SCLP_DISABLE) && !defined(SCLP_BRIDGE_FC4SC_CG_ACTIVATED_)
#define SCLP_BRIDGE_FC4SC_CG_ACTIVATED_ 1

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
    size_t                                                     registered_sva_count = 0;
    uint64_t                                                   elab_generation      = 0;

    static sclp_fc4sc_manager& instance() {
        static sclp_fc4sc_manager mgr;
        return mgr;
    }

    size_t auto_sva_count() const noexcept {
        return registered_sva_count;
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
    sclp_fc4sc_manager() {
        auto& ctx = sclp_simcontext::instance();

        ctx.add_persistent_reset_hook([this](sclp_simcontext&) {
            pst_bundles.clear();
            registered_sva_count = 0;
        });

        ctx.add_persistent_elaboration_hook([this](sclp_simcontext& c) {
            pst_bundles.clear();
            registered_sva_count = 0;
            if (!c.is_enabled()) return;

            ++elab_generation;
            const std::string gen_suffix =
                (elab_generation > 1u) ? ("_g" + std::to_string(elab_generation)) : std::string{};

            for (const auto& [pname, pdef] : c.intent().psts) {
                if (pdef.states.empty()) continue;

                auto b = std::make_unique<sclp_pst_cg_bundle>();
                b->pst_name = pname;

                b->state_fact = std::make_unique<fc4sc::dynamic_covergroup_factory>(
                    ("sclp_pst_state_cg_" + pname + gen_suffix).c_str(), __FILE__, __LINE__);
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
                    *b->state_fact, "cg_pst_state_" + pname + gen_suffix, __FILE__, __LINE__);
                cp_st.bind_sample(*b->state_cg, b->cur_state_idx);

                if (ordered.size() >= 2) {
                    std::vector<std::pair<std::string, uint32_t>> legal_bins;
                    for (const auto& [s_from, i_from] : ordered) {
                        for (const auto& [s_to, i_to] : ordered) {
                            if (i_from == i_to) continue;
                            if (!is_upf_transition_legal(pdef.transitions, s_from, s_to)) continue;
                            legal_bins.emplace_back(s_from + "_to_" + s_to, (i_from << 8u) | i_to);
                        }
                    }
                    if (!legal_bins.empty()) {
                        b->trans_fact = std::make_unique<fc4sc::dynamic_covergroup_factory>(
                            ("sclp_pst_trans_cg_" + pname + gen_suffix).c_str(), __FILE__, __LINE__);
                        auto cp_tr = b->trans_fact->create_coverpoint<uint32_t(uint32_t)>(
                            "cp_pst_transition", [](uint32_t x) { return x; });
                        for (const auto& [bname, bcode] : legal_bins) {
                            cp_tr.create_bin(bname, bcode);
                        }
                        b->trans_cg = std::make_unique<fc4sc::dynamic_covergroup>(
                            *b->trans_fact, "cg_pst_trans_" + pname + gen_suffix, __FILE__, __LINE__);
                        cp_tr.bind_sample(*b->trans_cg, b->trans_code);
                    }
                }

                pst_bundles[pname] = std::move(b);
            }
        });

        ctx.add_persistent_pre_timestep_hook([this](sclp_simcontext& c) {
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

        ctx.add_persistent_pre_stop_hook([](sclp_simcontext& c) {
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

#endif // FC4SC_HPP && !SCLP_DISABLE && !SCLP_BRIDGE_FC4SC_CG_ACTIVATED_

// 2. FC4SC SVA Auto-Checkers & Off-Domain Assertion Suspension (activated once <fc4sc_sva.hpp> is visible)
#if defined(FC4SC_SVA_HPP) && !defined(SCLP_DISABLE) && !defined(SCLP_BRIDGE_FC4SC_SVA_ACTIVATED_)
#define SCLP_BRIDGE_FC4SC_SVA_ACTIVATED_ 1

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sc_lp {
namespace bridge {

inline fc4sc::sva::pred_expr domain_off(std::string domain_name) {
    return fc4sc::sva::pred([dom = std::move(domain_name)]() -> bool {
        const auto& ctx = sclp_simcontext::instance();
        return ctx.is_enabled() && ctx.get_domain_simstate(dom) != simstate_e::NORMAL;
    });
}

inline fc4sc::sva::pred_expr object_domain_off(const sc_core::sc_object& obj) {
    const std::string obj_path = obj.name();
    return fc4sc::sva::pred([obj_path]() -> bool {
        const auto& ctx = sclp_simcontext::instance();
        if (!ctx.is_enabled()) return false;
        const std::string dom = ctx.find_domain_for_path(obj_path);
        return !dom.empty() && ctx.get_domain_simstate(dom) != simstate_e::NORMAL;
    });
}

namespace detail {

inline fc4sc::sva::pred_expr resolve_domain_off(std::string_view domain_name) {
    return domain_off(std::string(domain_name));
}

inline fc4sc::sva::pred_expr resolve_domain_off(const char* domain_name) {
    return domain_off(domain_name ? std::string(domain_name) : std::string{});
}

inline fc4sc::sva::pred_expr resolve_domain_off(const std::string& domain_name) {
    return domain_off(domain_name);
}

inline fc4sc::sva::pred_expr resolve_domain_off(const sc_core::sc_object& obj) {
    return object_domain_off(obj);
}

inline fc4sc::sva::prop_expr wrap_domain_disable(
    const fc4sc::sva::pred_expr& dom_off,
    const fc4sc::sva::prop_expr& prop)
{
    if (prop.has_disable) {
        fc4sc::sva::pred_expr combined;
        auto prev_eval = prop.disable_cond.eval;
        auto off_eval  = dom_off.eval;
        combined.eval = [prev_eval, off_eval]() -> bool {
            return (prev_eval && prev_eval()) || (off_eval && off_eval());
        };
        combined.deps = prop.disable_cond.deps;
        fc4sc::sva::detail::merge_deps(combined.deps, dom_off.deps);
        return prop.disable_iff(combined);
    }
    return prop.disable_iff(dom_off);
}

} // namespace detail

template <typename DomOrObj>
inline fc4sc::sva_handle assert_domain_property(
    const DomOrObj&               dom_or_obj,
    const std::string&            name,
    const fc4sc::sva::clock_spec& clk,
    const fc4sc::sva::prop_expr&  prop,
    const fc4sc::sva_options&     opts     = fc4sc::sva_options(),
    const std::string&            expr_str = "",
    const char*                   file     = __FILE__,
    uint32_t                      line     = __LINE__)
{
    return fc4sc::sva::assert_property(
        name,
        clk,
        detail::wrap_domain_disable(detail::resolve_domain_off(dom_or_obj), prop),
        opts,
        expr_str,
        file,
        line);
}

class sclp_fc4sc_sva_manager {
public:
    std::vector<fc4sc::sva_handle> sva_handles;
    uint64_t                       elab_generation = 0;

    static sclp_fc4sc_sva_manager& instance() {
        static sclp_fc4sc_sva_manager mgr;
        return mgr;
    }

private:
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

    sclp_fc4sc_sva_manager() {
        auto& ctx = sclp_simcontext::instance();
        (void)sclp_fc4sc_manager::instance();

        ctx.add_persistent_reset_hook([this](sclp_simcontext&) {
            sva_handles.clear();
            sclp_fc4sc_manager::instance().registered_sva_count = 0;
        });

        ctx.add_persistent_elaboration_hook([this](sclp_simcontext& c) {
            sva_handles.clear();
            sclp_fc4sc_manager::instance().registered_sva_count = 0;
            if (!c.is_enabled()) return;

            ++elab_generation;
            const std::string gen_suffix =
                (elab_generation > 1u) ? ("_g" + std::to_string(elab_generation)) : std::string{};

            if (sc_core::sc_clock* clk = find_primary_clock()) {
                fc4sc::sva_options opts;
                opts.no_throw = true;

                for (const auto& [iso_name, iso_def] : c.intent().isolations) {
                    if (iso_def.no_isolation || iso_def.domain.empty()) continue;
                    auto dit = c.runtime_domains().find(iso_def.domain);
                    if (dit == c.runtime_domains().end()) continue;
                    const sclp_runtime_domain* dom_ptr = dit->second.get();
                    sva_handles.push_back(FC4SC_ASSERT_PROPERTY(
                        "SCLP_SVA_ISO_" + iso_name + gen_suffix,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::implies(
                            fc4sc::sva::pred([dom_ptr]() { return dom_ptr->simstate != simstate_e::NORMAL; }),
                            fc4sc::sva::pred([dom_ptr]() { return dom_ptr->iso_asserted; })),
                        opts));
                }

                for (const auto& [sw_name, sw_def] : c.intent().power_switches) {
                    const std::string out_net = sw_def.output_supply_port.second;
                    if (out_net.empty()) continue;
                    sva_handles.push_back(FC4SC_COVER_PROPERTY(
                        "SCLP_COV_SW_OFF_" + sw_name + gen_suffix,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::pred([&c, out_net]() {
                            return c.get_supply(out_net).state == supply_state_e::OFF;
                        }),
                        opts));
                }

                for (const auto& [ret_name, ret_def] : c.intent().retentions) {
                    auto dit = c.runtime_domains().find(ret_def.domain);
                    if (dit == c.runtime_domains().end()) continue;
                    const sclp_runtime_domain* dom_ptr = dit->second.get();
                    sva_handles.push_back(FC4SC_COVER_PROPERTY(
                        "SCLP_COV_RET_" + ret_name + gen_suffix,
                        fc4sc::sva::posedge(*clk),
                        fc4sc::sva::pred([dom_ptr]() {
                            return dom_ptr->simstate != simstate_e::NORMAL && dom_ptr->retention_valid;
                        }),
                        opts));
                }

                sclp_fc4sc_manager::instance().registered_sva_count = sva_handles.size();
            }
        });

        ctx.add_persistent_pre_stop_hook([](sclp_simcontext& c) {
            fc4sc::sc_flush_sva();
            if (!c.ucis_output_path().empty()) {
                ::xml_printer::coverage_save(c.ucis_output_path());
            }
        });
    }
};

namespace detail {
inline const sclp_fc4sc_sva_manager& g_sclp_fc4sc_sva_auto_reg = sclp_fc4sc_sva_manager::instance();
} // namespace detail

} // namespace bridge
} // namespace sc_lp

#undef SCLP_ASSERT_DOMAIN_PROPERTY
#undef SCLP_ASSERT_DOMAIN_PROPERTY_4
#undef SCLP_ASSERT_DOMAIN_PROPERTY_5
#undef SCLP_ASSERT_DOMAIN_PROPERTY_DISPATCH

#define SCLP_ASSERT_DOMAIN_PROPERTY_4(dom_or_obj, name, clk_edge, prop) \
    ::sc_lp::bridge::assert_domain_property((dom_or_obj), (name), (clk_edge), (prop), ::fc4sc::sva_options(), #prop, __FILE__, __LINE__)
#define SCLP_ASSERT_DOMAIN_PROPERTY_5(dom_or_obj, name, clk_edge, prop, opts) \
    ::sc_lp::bridge::assert_domain_property((dom_or_obj), (name), (clk_edge), (prop), (opts), #prop, __FILE__, __LINE__)
#define SCLP_ASSERT_DOMAIN_PROPERTY_DISPATCH(_1, _2, _3, _4, _5, NAME, ...) NAME
#define SCLP_ASSERT_DOMAIN_PROPERTY(...) \
    SCLP_ASSERT_DOMAIN_PROPERTY_DISPATCH(__VA_ARGS__, SCLP_ASSERT_DOMAIN_PROPERTY_5, SCLP_ASSERT_DOMAIN_PROPERTY_4)(__VA_ARGS__)

#elif defined(FC4SC_SVA_HPP) && defined(SCLP_DISABLE) && !defined(SCLP_ASSERT_DOMAIN_PROPERTY)

#define SCLP_ASSERT_DOMAIN_PROPERTY_4(dom_or_obj, name, clk_edge, prop) \
    (static_cast<void>(sizeof(dom_or_obj)), FC4SC_ASSERT_PROPERTY((name), (clk_edge), (prop)))
#define SCLP_ASSERT_DOMAIN_PROPERTY_5(dom_or_obj, name, clk_edge, prop, opts) \
    (static_cast<void>(sizeof(dom_or_obj)), FC4SC_ASSERT_PROPERTY((name), (clk_edge), (prop), (opts)))
#define SCLP_ASSERT_DOMAIN_PROPERTY_DISPATCH(_1, _2, _3, _4, _5, NAME, ...) NAME
#define SCLP_ASSERT_DOMAIN_PROPERTY(...) \
    SCLP_ASSERT_DOMAIN_PROPERTY_DISPATCH(__VA_ARGS__, SCLP_ASSERT_DOMAIN_PROPERTY_5, SCLP_ASSERT_DOMAIN_PROPERTY_4)(__VA_ARGS__)

#endif
