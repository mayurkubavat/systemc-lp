/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_kernel_internal.h -- Private kernel data structures, expression parsers,
                            and channel policy classes shared across the five
                            modular kernel translation units:
                              - sclp_simcontext.cpp
                              - sclp_elaborator.cpp
                              - sclp_supply_solver.cpp
                              - sclp_strategy_eval.cpp
                              - sclp_pst_checker.cpp
                            Excluded from public header installation.

 *****************************************************************************/

#ifndef SCLP_KERNEL_INTERNAL_H_INCLUDED_
#define SCLP_KERNEL_INTERNAL_H_INCLUDED_

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#include <systemc>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sc_lp {
namespace kernel_detail {

inline uint64_t fnv1a_64(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

inline std::string str_to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline std::string str_to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

inline bool path_matches_prefix(std::string_view obj_path, std::string_view scope_prefix) noexcept {
    if (scope_prefix.empty()) return false;
    if (obj_path == scope_prefix) return true;
    if (obj_path.size() > scope_prefix.size() &&
        obj_path.compare(0, scope_prefix.size(), scope_prefix) == 0 &&
        (obj_path[scope_prefix.size()] == '.' || obj_path[scope_prefix.size()] == '[')) {
        return true;
    }
    return false;
}

inline bool single_pattern_matches(std::string_view sc_path, std::string_view pat) noexcept {
    if (pat.find('*') != std::string_view::npos || pat.find('?') != std::string_view::npos) {
        if (upf_design_intent::glob_match(pat, sc_path)) return true;
        std::string prefix_glob = std::string(pat) + ".*";
        return upf_design_intent::glob_match(prefix_glob, sc_path);
    }
    return path_matches_prefix(sc_path, pat);
}

inline bool upf_path_matches(std::string_view raw_sc_path, std::string_view raw_upf_path, std::string_view design_top) {
    const std::string sc_norm  = upf_design_intent::normalize_path(raw_sc_path);
    const std::string upf_base = upf_design_intent::strip_bit_slice(upf_design_intent::normalize_path(raw_upf_path));
    if (sc_norm.empty() || upf_base.empty()) return false;

    if (single_pattern_matches(sc_norm, upf_base)) return true;
    if (!design_top.empty() && path_matches_prefix(upf_base, design_top) && upf_base.size() > design_top.size() + 1) {
        std::string_view stripped = std::string_view(upf_base).substr(design_top.size() + 1);
        if (single_pattern_matches(sc_norm, stripped)) return true;
    }
    auto dot = sc_norm.find('.');
    if (dot != std::string::npos) {
        std::string_view after_root = std::string_view(sc_norm).substr(dot + 1);
        if (single_pattern_matches(after_root, upf_base)) return true;
        if (!design_top.empty() && path_matches_prefix(upf_base, design_top) && upf_base.size() > design_top.size() + 1) {
            std::string_view stripped = std::string_view(upf_base).substr(design_top.size() + 1);
            if (single_pattern_matches(after_root, stripped)) return true;
        }
    }
    return false;
}

inline bool retention_strategy_matches_path(
    const upf_design_intent& intent,
    const upf_retention_def& rdef,
    std::string_view         hier_path)
{
    std::vector<std::string> elems;
    std::vector<std::string> excls;
    intent.expand_retention_strategy(rdef, elems, excls);

    for (const auto& ex : excls) {
        if (upf_path_matches(hier_path, ex, intent.design_top)) {
            return false;
        }
    }
    if (elems.empty()) return true;
    for (const auto& el : elems) {
        if (upf_path_matches(hier_path, el, intent.design_top)) {
            return true;
        }
    }
    return false;
}

inline sc_core::sc_object* find_hdl_object_flexible(const std::string& raw_path, const std::string& design_top) {
    if (raw_path.empty()) return nullptr;
    const std::string base_path = upf_design_intent::strip_bit_slice(raw_path);
    if (auto* o = sc_core::sc_find_object(base_path.c_str())) return o;

    if (!design_top.empty() && path_matches_prefix(base_path, design_top) && base_path.size() > design_top.size() + 1) {
        std::string sub = base_path.substr(design_top.size() + 1);
        if (auto* o = sc_core::sc_find_object(sub.c_str())) return o;
        for (auto* top : sc_core::sc_get_top_level_objects()) {
            std::string cand = std::string(top->name()) + "." + sub;
            if (auto* o = sc_core::sc_find_object(cand.c_str())) return o;
        }
    }
    for (auto* top : sc_core::sc_get_top_level_objects()) {
        std::string cand = std::string(top->name()) + "." + base_path;
        if (auto* o = sc_core::sc_find_object(cand.c_str())) return o;
    }
    return nullptr;
}

struct bool_signal_reader {
    sc_core::sc_object*      obj          = nullptr;
    const sc_core::sc_event* change_ev    = nullptr;
    bool                     uses_ext_var = false;
    std::function<bool()>    read_fn;

    static bool_signal_reader bind(
        const std::string&                  raw_path,
        const std::string&                  design_top,
        const std::vector<external_var_ops>& ext_vars,
        bool                                prefer_ext_vars = false)
    {
        bool_signal_reader r;
        if (raw_path.empty()) return r;

        if (prefer_ext_vars) {
            for (const auto& ev : ext_vars) {
                if (ev.read_bool_fn && upf_path_matches(ev.hier_path, raw_path, design_top)) {
                    r.uses_ext_var = true;
                    r.read_fn      = ev.read_bool_fn;
                    return r;
                }
            }
        }

        if (sc_core::sc_object* o = find_hdl_object_flexible(raw_path, design_top)) {
            r.obj = o;
            sc_core::sc_interface* iface = dynamic_cast<sc_core::sc_interface*>(o);
            if (auto* p = dynamic_cast<sc_core::sc_port_base*>(o)) {
                iface = p->get_interface();
            }
            if (iface) {
                if (auto* b = dynamic_cast<const sc_core::sc_signal_in_if<bool>*>(iface)) {
                    r.change_ev = &b->value_changed_event();
                    r.read_fn   = [b]() { return b->read(); };
                    return r;
                }
                if (auto* l = dynamic_cast<const sc_core::sc_signal_in_if<sc_dt::sc_logic>*>(iface)) {
                    r.change_ev = &l->value_changed_event();
                    r.read_fn   = [l]() { return l->read() == sc_dt::SC_LOGIC_1; };
                    return r;
                }
                if (auto* u1 = dynamic_cast<const sc_core::sc_signal_in_if<sc_dt::sc_uint<1>>*>(iface)) {
                    r.change_ev = &u1->value_changed_event();
                    r.read_fn   = [u1]() { return u1->read() != 0; };
                    return r;
                }
                if (auto* u8 = dynamic_cast<const sc_core::sc_signal_in_if<uint8_t>*>(iface)) {
                    r.change_ev = &u8->value_changed_event();
                    r.read_fn   = [u8]() { return u8->read() != 0; };
                    return r;
                }
            }
        }

        for (const auto& ev : ext_vars) {
            if (ev.read_bool_fn && upf_path_matches(ev.hier_path, raw_path, design_top)) {
                r.uses_ext_var = true;
                r.read_fn      = ev.read_bool_fn;
                return r;
            }
        }
        return r;
    }

    bool valid() const noexcept { return static_cast<bool>(read_fn); }
    bool read() const { return read_fn ? read_fn() : false; }
};

class switch_expr_parser {
public:
    switch_expr_parser(std::string_view expr, const std::unordered_map<std::string, bool>& vars)
      : m_src(expr), m_vars(vars) {}

    bool eval() { return parse_or(); }

private:
    std::string_view                             m_src;
    size_t                                       m_pos = 0;
    const std::unordered_map<std::string, bool>& m_vars;

    void skip_ws() {
        while (m_pos < m_src.size() && std::isspace(static_cast<unsigned char>(m_src[m_pos]))) {
            ++m_pos;
        }
    }

    bool parse_or() {
        bool lhs = parse_xor();
        while (true) {
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == '|') {
                ++m_pos;
                if (m_pos < m_src.size() && m_src[m_pos] == '|') ++m_pos;
                bool rhs = parse_xor();
                lhs = lhs || rhs;
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_xor() {
        bool lhs = parse_and();
        while (true) {
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == '^') {
                ++m_pos;
                bool rhs = parse_and();
                lhs = (lhs != rhs);
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_and() {
        bool lhs = parse_eq();
        while (true) {
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == '&') {
                ++m_pos;
                if (m_pos < m_src.size() && m_src[m_pos] == '&') ++m_pos;
                bool rhs = parse_eq();
                lhs = lhs && rhs;
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_eq() {
        bool lhs = parse_unary();
        while (true) {
            skip_ws();
            if (m_pos + 1 < m_src.size() && m_src[m_pos] == '=' && m_src[m_pos + 1] == '=') {
                m_pos += 2;
                bool rhs = parse_unary();
                lhs = (lhs == rhs);
            } else if (m_pos + 1 < m_src.size() && m_src[m_pos] == '!' && m_src[m_pos + 1] == '=') {
                m_pos += 2;
                bool rhs = parse_unary();
                lhs = (lhs != rhs);
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_unary() {
        skip_ws();
        if (m_pos < m_src.size() && (m_src[m_pos] == '!' || m_src[m_pos] == '~')) {
            ++m_pos;
            return !parse_unary();
        }
        if (m_pos < m_src.size() && m_src[m_pos] == '(') {
            ++m_pos;
            bool v = parse_or();
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == ')') ++m_pos;
            return v;
        }
        size_t start = m_pos;
        while (m_pos < m_src.size() &&
               (std::isalnum(static_cast<unsigned char>(m_src[m_pos])) ||
                m_src[m_pos] == '_' || m_src[m_pos] == '.' || m_src[m_pos] == '/')) {
            ++m_pos;
        }
        std::string tok(m_src.substr(start, m_pos - start));
        if (tok == "1" || tok == "true" || tok == "TRUE") return true;
        if (tok == "0" || tok == "false" || tok == "FALSE" || tok.empty()) return false;
        auto it = m_vars.find(tok);
        if (it != m_vars.end()) return it->second;
        const std::string norm = upf_design_intent::normalize_path(tok);
        auto it2 = m_vars.find(norm);
        return (it2 != m_vars.end()) ? it2->second : false;
    }
};

class upf_supply_expr_parser {
public:
    using lookup_supply_fn = std::function<supply_net_type(const std::string&)>;
    using lookup_state_fn  = std::function<std::string(const std::string&)>;

    upf_supply_expr_parser(
        std::string_view expr,
        lookup_supply_fn sup_fn,
        lookup_state_fn  st_fn)
      : m_src(expr), m_sup_fn(std::move(sup_fn)), m_st_fn(std::move(st_fn)) {}

    bool eval() {
        skip_ws();
        if (m_src.empty()) return true;
        return parse_or();
    }

private:
    std::string_view m_src;
    size_t           m_pos = 0;
    lookup_supply_fn m_sup_fn;
    lookup_state_fn  m_st_fn;

    void skip_ws() {
        while (m_pos < m_src.size() &&
               (std::isspace(static_cast<unsigned char>(m_src[m_pos])) || m_src[m_pos] == '`')) {
            ++m_pos;
        }
    }

    std::string read_ident() {
        skip_ws();
        size_t s = m_pos;
        while (m_pos < m_src.size() &&
               (std::isalnum(static_cast<unsigned char>(m_src[m_pos])) ||
                m_src[m_pos] == '_' || m_src[m_pos] == '.' || m_src[m_pos] == '/')) {
            ++m_pos;
        }
        return std::string(m_src.substr(s, m_pos - s));
    }

    bool parse_or() {
        bool lhs = parse_and();
        while (true) {
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == '|') {
                ++m_pos;
                if (m_pos < m_src.size() && m_src[m_pos] == '|') ++m_pos;
                bool rhs = parse_and();
                lhs = lhs || rhs;
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_and() {
        bool lhs = parse_unary();
        while (true) {
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == '&') {
                ++m_pos;
                if (m_pos < m_src.size() && m_src[m_pos] == '&') ++m_pos;
                bool rhs = parse_unary();
                lhs = lhs && rhs;
            } else {
                break;
            }
        }
        return lhs;
    }

    bool parse_unary() {
        skip_ws();
        if (m_pos < m_src.size() && (m_src[m_pos] == '!' || m_src[m_pos] == '~')) {
            ++m_pos;
            return !parse_unary();
        }
        if (m_pos < m_src.size() && m_src[m_pos] == '(') {
            ++m_pos;
            bool v = parse_or();
            skip_ws();
            if (m_pos < m_src.size() && m_src[m_pos] == ')') ++m_pos;
            return v;
        }
        return parse_atom();
    }

    bool match_supply_rhs(const supply_net_type& actual, const std::string& lhs_name) {
        skip_ws();
        if (m_pos < m_src.size() && m_src[m_pos] == '{') {
            ++m_pos;
            std::string st_tok = str_to_upper(read_ident());
            supply_state_e exp_st = supply_state_e::OFF;
            if (st_tok == "FULL_ON") exp_st = supply_state_e::FULL_ON;
            else if (st_tok == "PARTIAL_ON") exp_st = supply_state_e::PARTIAL_ON;
            else if (st_tok == "UNDETERMINED") exp_st = supply_state_e::UNDETERMINED;
            else exp_st = supply_state_e::OFF;

            bool has_volt = false;
            int32_t exp_uv = 0;
            skip_ws();
            if (m_pos < m_src.size() &&
                (m_src[m_pos] == ',' ||
                 std::isdigit(static_cast<unsigned char>(m_src[m_pos])) ||
                 m_src[m_pos] == '.' || m_src[m_pos] == '+' || m_src[m_pos] == '-'))
            {
                if (m_src[m_pos] == ',') ++m_pos;
                skip_ws();
                size_t vs = m_pos;
                while (m_pos < m_src.size() && m_src[m_pos] != '}' && m_src[m_pos] != ',' &&
                       !std::isspace(static_cast<unsigned char>(m_src[m_pos])))
                {
                    ++m_pos;
                }
                std::string vstr(m_src.substr(vs, m_pos - vs));
                if (!vstr.empty()) {
                    exp_uv   = supply_net_type::volts_to_uv(std::strtod(vstr.c_str(), nullptr));
                    has_volt = true;
                }
            }
            while (m_pos < m_src.size() && m_src[m_pos] != '}') ++m_pos;
            if (m_pos < m_src.size() && m_src[m_pos] == '}') ++m_pos;

            if (actual.state != exp_st) return false;
            if (has_volt && exp_st != supply_state_e::OFF) {
                return std::abs(actual.voltage_uv - exp_uv) <= 10'000;
            }
            return true;
        }

        std::string rhs_tok = read_ident();
        std::string u = str_to_upper(rhs_tok);
        if (u == "FULL_ON")      return actual.state == supply_state_e::FULL_ON;
        if (u == "PARTIAL_ON")   return actual.state == supply_state_e::PARTIAL_ON;
        if (u == "OFF")          return actual.state == supply_state_e::OFF;
        if (u == "UNDETERMINED") return actual.state == supply_state_e::UNDETERMINED;

        const std::string active_named = m_st_fn ? m_st_fn(lhs_name) : std::string{};
        return !active_named.empty() && active_named == rhs_tok;
    }

    bool parse_atom() {
        std::string lhs = read_ident();
        if (lhs.empty()) return false;
        if (lhs == "1" || str_to_upper(lhs) == "TRUE") return true;
        if (lhs == "0" || str_to_upper(lhs) == "FALSE") return false;

        skip_ws();
        bool is_neq = false;
        if (m_pos + 1 < m_src.size() && m_src[m_pos] == '=' && m_src[m_pos + 1] == '=') {
            m_pos += 2;
        } else if (m_pos + 1 < m_src.size() && m_src[m_pos] == '!' && m_src[m_pos + 1] == '=') {
            m_pos += 2;
            is_neq = true;
        } else {
            const supply_net_type s = m_sup_fn(lhs);
            return s.state == supply_state_e::FULL_ON;
        }

        const supply_net_type actual = m_sup_fn(lhs);
        const bool eq = match_supply_rhs(actual, lhs);
        return is_neq ? !eq : eq;
    }
};

inline sc_core::sc_power_action clamp_to_sc_action(clamp_value_e cv) noexcept {
    switch (cv) {
    case clamp_value_e::ZERO:   return sc_core::SC_PWR_CLAMP_ZERO;
    case clamp_value_e::ONE:    return sc_core::SC_PWR_CLAMP_ONE;
    case clamp_value_e::LATCH:  return sc_core::SC_PWR_CLAMP_LATCH;
    case clamp_value_e::HIGH_Z: return sc_core::SC_PWR_CLAMP_Z;
    }
    return sc_core::SC_PWR_CLAMP_ZERO;
}

class sclp_channel_policy_impl : public sc_core::sc_channel_power_if {
public:
    sc_core::sc_signal_channel* channel              = nullptr;
    sclp_runtime_domain*        owner_domain         = nullptr;
    sclp_runtime_domain*        sink_domain          = nullptr;
    std::vector<std::string>    bound_port_paths;
    std::string                 driver_supply_override;
    std::string                 receiver_supply_override;

    bool matches_upf_path(std::string_view pat, std::string_view design_top) const {
        if (channel && upf_path_matches(channel->name(), pat, design_top)) {
            return true;
        }
        for (const auto& pp : bound_port_paths) {
            if (upf_path_matches(pp, pat, design_top)) {
                return true;
            }
        }
        return false;
    }

    bool                     is_retained               = false;
    bool                     is_boundary               = false;
    bool                     is_shared_resolved        = false;
    bool                     has_iso_rule              = false;
    bool                     no_isolation              = false;
    bool                     simstate_behavior_enabled = true;
    corruption_control_e     corrupt_control           = corruption_control_e::ALL;
    clamp_value_e            clamp_val                 = clamp_value_e::ZERO;
    uint64_t                 obj_hash                  = 0;

    bool is_comb_channel() const noexcept {
        if (!channel) return false;
        sc_core::sc_process_b* wr = channel->power_last_writer();
        return (wr != nullptr &&
                wr->proc_kind() == sc_core::SC_METHOD_PROC_ &&
                !wr->has_edge_sensitivity());
    }

    bool allows_corruption() const noexcept {
        if (!simstate_behavior_enabled) return false;
        switch (corrupt_control) {
        case corruption_control_e::ALL:                return true;
        case corruption_control_e::NONE:               return false;
        case corruption_control_e::REGISTER_ONLY:      return !is_comb_channel();
        case corruption_control_e::COMBINATIONAL_ONLY: return is_comb_channel();
        }
        return true;
    }

    bool                     iso_clamping              = false;
    bool                     corrupt_active            = false;
    bool                     activity_hold_latch       = false;
    bool                     corrupt_on_change_guard   = false;
    bool                     ret_save_level_guard      = false;
    bool                     post_restore_rst_guard    = false;
    bool                     restore_one_shot          = false;
    bool                     corrupt_one_shot          = false;
    sc_core::sc_power_action corrupt_act               = sc_core::SC_PWR_CORRUPT_FLIP;
    uint64_t                 current_seed              = 1ULL;

    std::function<void(sclp_channel_policy_impl&)> on_state_change_hazard;
    std::function<void(sclp_channel_policy_impl&)> on_level_save_hazard;
    std::function<void(sclp_channel_policy_impl&)> on_reset_clobber_check;
    std::function<sc_core::sc_power_action(sc_core::sc_process_b*, sc_dt::uint64&)> driver_resolver;

    void refresh_active_flag() {
        set_active(
            restore_one_shot ||
            corrupt_one_shot ||
            iso_clamping ||
            corrupt_active ||
            activity_hold_latch ||
            corrupt_on_change_guard ||
            ret_save_level_guard ||
            post_restore_rst_guard ||
            is_shared_resolved);
    }

    sc_core::sc_power_action evaluate_power_action(
        sc_core::sc_signal_channel* channel_p,
        sc_dt::uint64&              scramble_seed_out) override
    {
        return evaluate_power_action(channel_p, scramble_seed_out, false);
    }

    sc_core::sc_power_action evaluate_power_action(
        sc_core::sc_signal_channel* /*channel_p*/,
        sc_dt::uint64&              scramble_seed_out,
        bool                        value_changing) override
    {
        scramble_seed_out = current_seed;
        if (restore_one_shot) {
            restore_one_shot = false;
            refresh_active_flag();
            return sc_core::SC_PWR_RESTORE_RETAINED;
        }
        if (corrupt_one_shot) {
            corrupt_one_shot = false;
            refresh_active_flag();
            return allows_corruption() ? corrupt_act : sc_core::SC_PWR_NORMAL;
        }
        if (is_shared_resolved) {
            return sc_core::SC_PWR_NORMAL;
        }
        if (iso_clamping) {
            return clamp_to_sc_action(clamp_val);
        }
        if (!simstate_behavior_enabled) {
            return sc_core::SC_PWR_NORMAL;
        }
        if (corrupt_on_change_guard && value_changing) {
            if (!allows_corruption()) {
                return sc_core::SC_PWR_NORMAL;
            }
            corrupt_on_change_guard = false;
            corrupt_active          = true;
            refresh_active_flag();
            if (on_state_change_hazard) on_state_change_hazard(*this);
            return corrupt_act;
        }
        if (ret_save_level_guard && value_changing) {
            ret_save_level_guard = false;
            refresh_active_flag();
            if (on_level_save_hazard) on_level_save_hazard(*this);
        }
        if (post_restore_rst_guard && value_changing) {
            if (on_reset_clobber_check) on_reset_clobber_check(*this);
        }
        if (activity_hold_latch) {
            return sc_core::SC_PWR_CLAMP_LATCH;
        }
        if (corrupt_active) {
            return allows_corruption() ? corrupt_act : sc_core::SC_PWR_NORMAL;
        }
        return sc_core::SC_PWR_NORMAL;
    }

    sc_core::sc_power_action evaluate_driver_power_action(
        sc_core::sc_signal_channel* /*channel_p*/,
        sc_core::sc_process_b*      driver_proc_p,
        sc_dt::uint64&              scramble_seed_out) override
    {
        if (!is_shared_resolved || !driver_resolver || !driver_proc_p) {
            return sc_core::SC_PWR_NORMAL;
        }
        return driver_resolver(driver_proc_p, scramble_seed_out);
    }
};

class sclp_ack_driver_policy : public sc_core::sc_channel_power_if {
public:
    bool initialized = false;
    bool ack_high    = false;

    sclp_ack_driver_policy() { set_active(true); }

    sc_core::sc_power_action evaluate_power_action(
        sc_core::sc_signal_channel*,
        sc_dt::uint64&) override
    {
        return ack_high ? sc_core::SC_PWR_CLAMP_ONE : sc_core::SC_PWR_CLAMP_ZERO;
    }
};

inline bool ls_matches_channel(
    const upf_level_shifter_def&    ls_def,
    const sclp_channel_policy_impl& pol,
    std::string_view                design_top)
{
    if (!pol.is_boundary || !pol.owner_domain || !pol.sink_domain) return false;
    bool dir_ok = false;
    if (ls_def.domain == pol.owner_domain->name) {
        dir_ok = (ls_def.applies_to == applies_to_e::OUTPUTS || ls_def.applies_to == applies_to_e::BOTH);
    } else if (ls_def.domain == pol.sink_domain->name) {
        dir_ok = (ls_def.applies_to == applies_to_e::INPUTS || ls_def.applies_to == applies_to_e::BOTH);
    }
    if (!dir_ok) return false;

    if (!ls_def.source_supply_set.empty() &&
        pol.owner_domain->primary_supply_set != ls_def.source_supply_set &&
        pol.owner_domain->primary_power_net != ls_def.source_supply_set)
    {
        return false;
    }
    if (!ls_def.sink_supply_set.empty() &&
        pol.sink_domain->primary_supply_set != ls_def.sink_supply_set &&
        pol.sink_domain->primary_power_net != ls_def.sink_supply_set)
    {
        return false;
    }

    if (!ls_def.elements.empty()) {
        bool elem_match = false;
        for (const auto& el : ls_def.elements) {
            if (pol.matches_upf_path(el, design_top)) {
                elem_match = true;
                break;
            }
        }
        if (!elem_match) return false;
    }
    for (const auto& ex : ls_def.exclude_elements) {
        if (pol.matches_upf_path(ex, design_top)) {
            return false;
        }
    }
    return true;
}

inline bool ls_matches_ext_var(
    const upf_level_shifter_def& ls_def,
    const external_var_ops&      ev,
    const sclp_runtime_domain*   owner_dom,
    const sclp_runtime_domain*   sink_dom,
    std::string_view             design_top)
{
    if (!owner_dom || !sink_dom || owner_dom == sink_dom) return false;
    bool dir_ok = false;
    if (ls_def.domain == owner_dom->name) {
        dir_ok = (ls_def.applies_to == applies_to_e::OUTPUTS || ls_def.applies_to == applies_to_e::BOTH);
    } else if (ls_def.domain == sink_dom->name) {
        dir_ok = (ls_def.applies_to == applies_to_e::INPUTS || ls_def.applies_to == applies_to_e::BOTH);
    }
    if (!dir_ok) return false;

    if (!ls_def.source_supply_set.empty() &&
        owner_dom->primary_supply_set != ls_def.source_supply_set &&
        owner_dom->primary_power_net != ls_def.source_supply_set)
    {
        return false;
    }
    if (!ls_def.sink_supply_set.empty() &&
        sink_dom->primary_supply_set != ls_def.sink_supply_set &&
        sink_dom->primary_power_net != ls_def.sink_supply_set)
    {
        return false;
    }

    if (!ls_def.elements.empty()) {
        bool elem_match = false;
        for (const auto& el : ls_def.elements) {
            if (upf_path_matches(ev.hier_path, el, design_top)) {
                elem_match = true;
                break;
            }
        }
        if (!elem_match) return false;
    }
    for (const auto& ex : ls_def.exclude_elements) {
        if (upf_path_matches(ev.hier_path, ex, design_top)) {
            return false;
        }
    }
    return true;
}

inline bool ls_covers_voltage_delta(
    const upf_level_shifter_def& ls_def,
    int32_t                      v_src,
    int32_t                      v_dst,
    int32_t                      diff) noexcept
{
    if (diff <= ls_def.threshold_uv) return true;
    if (ls_def.rule == ls_rule_e::BOTH) return true;
    if (ls_def.rule == ls_rule_e::LOW_TO_HIGH && v_src < v_dst) return true;
    if (ls_def.rule == ls_rule_e::HIGH_TO_LOW && v_src > v_dst) return true;
    return false;
}

inline bool ext_var_allows_corruption(
    const external_var_ops& ev,
    corruption_control_e    ctrl,
    bool                    simstate_enabled) noexcept
{
    if (!simstate_enabled) return false;
    switch (ctrl) {
    case corruption_control_e::ALL:                return true;
    case corruption_control_e::NONE:               return false;
    case corruption_control_e::REGISTER_ONLY:      return ev.is_sequential;
    case corruption_control_e::COMBINATIONAL_ONLY: return !ev.is_sequential;
    }
    return true;
}

} // namespace kernel_detail

struct sclp_simcontext::impl {
    struct bound_ack {
        std::string                                             port_name;
        double                                                  delay_ns        = 0.0;
        sc_core::sc_signal_channel*                             ack_chan        = nullptr;
        std::unique_ptr<kernel_detail::sclp_ack_driver_policy>  ack_pol;
        std::function<void(bool)>                               ext_write_fn;
        std::unique_ptr<sc_core::sc_event>                      delay_ev;
        bool                                                    initialized     = false;
        bool                                                    target_high     = false;
        bool                                                    actual_high     = false;
        bool                                                    pending_rise    = false;
        sc_core::sc_time                                        rise_ready_time = sc_core::SC_ZERO_TIME;
    };

    struct bound_switch {
        upf_power_switch_def                                                   def;
        std::vector<std::pair<std::string, kernel_detail::bool_signal_reader>> ctrls;
        std::vector<bound_ack>                                                 acks;
        bool                                                                   fault_latched = false;
    };

    struct bound_iso {
        upf_isolation_def                                     def;
        sclp_runtime_domain*                                  dom         = nullptr;
        kernel_detail::bool_signal_reader                     ctrl_sig;
        bool                                                  last_active = false;
        std::vector<kernel_detail::sclp_channel_policy_impl*> policies;
        std::vector<size_t>                                   ext_var_indices;
    };

    struct bound_ret {
        upf_retention_def                                                      def;
        sclp_runtime_domain*                                                   dom                 = nullptr;
        kernel_detail::bool_signal_reader                                      save_sig;
        kernel_detail::bool_signal_reader                                      restore_sig;
        std::vector<std::pair<std::string, kernel_detail::bool_signal_reader>> cond_vars;
        bool                                                                   prev_save              = false;
        bool                                                                   prev_restore           = false;
        bool                                                                   initialized            = false;
        bool                                                                   save_level_holding     = false;
        bool                                                                   retention_valid        = false;
        bool                                                                   awaiting_restore       = false;
        bool                                                                   restored_ok            = false;
        bool                                                                   sim_sr_hazard_fired    = false;
        bool                                                                   brownout_hazard_fired  = false;
        bool                                                                   ret_cond_hazard_fired  = false;
        std::vector<kernel_detail::sclp_channel_policy_impl*>                  policies;
        std::vector<size_t>                                                    ext_var_indices;
    };

    struct bound_mem {
        size_t               mem_idx           = 0;
        sclp_runtime_domain* periph_dom        = nullptr;
        std::string          array_net;
        bool                 in_sram_retention = false;
        bool                 array_was_off     = false;
    };

    struct domain_reset_monitor {
        sclp_runtime_domain*              dom       = nullptr;
        kernel_detail::bool_signal_reader rst_sig;
        bool                              active_hi = false;
    };

    std::unique_ptr<sc_core::sc_event>                                         supply_ev;
    std::unique_ptr<sc_core::sc_event>                                         ext_delta_ev;
    sc_core::sc_process_handle                                                 eval_proc;
    sc_core::sc_process_handle                                                 clk_sync_proc;
    sc_core::sc_process_handle                                                 activity_proc;
    std::vector<bound_switch>                                                  switches;
    std::vector<bound_iso>                                                     isolations;
    std::vector<bound_ret>                                                     retentions;
    std::vector<bound_mem>                                                     memories;
    std::vector<domain_reset_monitor>                                          reset_monitors;
    std::map<std::string, supply_net_type>                                     root_net_values;
    std::unordered_map<std::string, std::string>                               active_ss_states;
    std::unordered_map<std::string, std::string>                               prev_ss_states;
    std::unordered_map<std::string, std::string>                               active_group_states;
    std::unordered_map<std::string, std::string>                               prev_group_states;
    std::unordered_map<std::string, bool>                                      illegal_state_latched;
    std::unordered_map<std::string, bool>                                      net_resolve_fault_latched;
    std::unordered_map<std::string, bool>                                      inrush_fault_latched;
    std::unordered_map<kernel_detail::sclp_channel_policy_impl*, uint64_t>     iso_viol_epoch;
    std::vector<corruption_control_e>                                          ext_var_corrupt_ctrl;
    std::vector<uint8_t>                                                       ext_var_simstate_en;
    std::vector<uint8_t>                                                       ext_var_has_iso;
    std::vector<uint8_t>                                                       ext_var_no_iso;
    std::vector<uint8_t>                                                       ext_var_iso_clamping;
    std::vector<clamp_value_e>                                                 ext_var_clamp_val;
    std::vector<std::unique_ptr<kernel_detail::sclp_channel_policy_impl>>      channel_policies;
    std::unordered_map<sc_core::sc_signal_channel*, kernel_detail::sclp_channel_policy_impl*> chan_map;
    std::unordered_map<sclp_runtime_domain*, std::vector<sc_core::sc_signal_channel*>> dom_inputs;
    bool                                                                       reentrant_guard = false;

    // Implemented in sclp_supply_solver.cpp
    void solve_supply_switches(sclp_simcontext& ctx);
    void evaluate_power_states(
        sclp_simcontext&                                     ctx,
        std::unordered_map<std::string, bool>&               logic_vars_out,
        std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates_out);

    // Implemented in sclp_strategy_eval.cpp
    void sync_domain_retention_flags(sclp_runtime_domain* dom);
    void evaluate_isolations(sclp_simcontext& ctx);
    void evaluate_retentions(
        sclp_simcontext&                                           ctx,
        const std::unordered_map<std::string, bool>&               logic_vars,
        const std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates);
    void apply_simstate_transitions(
        sclp_simcontext&                                           ctx,
        const std::unordered_map<sclp_runtime_domain*, simstate_e>& next_simstates);
    void check_boundary_and_srams(sclp_simcontext& ctx);
    void on_clock_edge(sclp_simcontext& ctx);
    void on_domain_input_activity(sclp_simcontext& ctx);
};

} // namespace sc_lp

#endif /* SCLP_KERNEL_INTERNAL_H_INCLUDED_ */
