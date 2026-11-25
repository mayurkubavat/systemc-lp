/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/upf/sclp_tcl_loader.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#include <systemc>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <sstream>
#include <unordered_map>

namespace sc_lp {

namespace {

uint64_t fnv1a_64(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string str_to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string str_to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

bool path_matches_prefix(std::string_view obj_path, std::string_view scope_prefix) noexcept {
    if (scope_prefix.empty()) return false;
    if (obj_path == scope_prefix) return true;
    if (obj_path.size() > scope_prefix.size() &&
        obj_path.compare(0, scope_prefix.size(), scope_prefix) == 0 &&
        (obj_path[scope_prefix.size()] == '.' || obj_path[scope_prefix.size()] == '[')) {
        return true;
    }
    return false;
}

bool single_pattern_matches(std::string_view sc_path, std::string_view pat) noexcept {
    if (pat.find('*') != std::string_view::npos || pat.find('?') != std::string_view::npos) {
        if (upf_design_intent::glob_match(pat, sc_path)) return true;
        // Also match if pat specifies a scope glob prefix
        std::string prefix_glob = std::string(pat) + ".*";
        return upf_design_intent::glob_match(prefix_glob, sc_path);
    }
    return path_matches_prefix(sc_path, pat);
}

// Match UPF path (with optional glob * / ? and bit-slice [msb:lsb]) against SystemC / Verilator path
bool upf_path_matches(std::string_view raw_sc_path, std::string_view raw_upf_path, std::string_view design_top) {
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

sc_core::sc_object* find_hdl_object_flexible(const std::string& raw_path, const std::string& design_top) {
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
        const std::vector<external_var_ops>& ext_vars)
    {
        bool_signal_reader r;
        if (raw_path.empty()) return r;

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

        // Fallback: bind to registered Verilator / external C++ 1-bit variable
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

// Recursive-descent boolean expression evaluator for UPF switch & retention control expressions
class switch_expr_parser {
public:
    switch_expr_parser(std::string_view expr, const std::unordered_map<std::string, bool>& vars)
      : m_src(expr), m_vars(vars) {}

    bool eval() { return parse_or(); }

private:
    std::string_view                            m_src;
    size_t                                      m_pos = 0;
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

// Evaluator for IEEE 1801 add_power_state -supply_expr (e.g. `power == `{FULL_ON, 0.90} && ground == `{FULL_ON, 0.0}`)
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
            if (m_pos < m_src.size() && m_src[m_pos] == ',') {
                ++m_pos;
                skip_ws();
                size_t vs = m_pos;
                while (m_pos < m_src.size() && m_src[m_pos] != '}' && m_src[m_pos] != ',') {
                    ++m_pos;
                }
                std::string vstr(m_src.substr(vs, m_pos - vs));
                exp_uv   = supply_net_type::volts_to_uv(std::strtod(vstr.c_str(), nullptr));
                has_volt = true;
            }
            while (m_pos < m_src.size() && m_src[m_pos] != '}') ++m_pos;
            if (m_pos < m_src.size() && m_src[m_pos] == '}') ++m_pos;

            if (actual.state != exp_st) return false;
            if (has_volt && exp_st != supply_state_e::OFF) {
                return std::abs(actual.voltage_uv - exp_uv) <= 10'000; // 10 mV tolerance
            }
            return true;
        }

        std::string rhs_tok = read_ident();
        std::string u = str_to_upper(rhs_tok);
        if (u == "FULL_ON")      return actual.state == supply_state_e::FULL_ON;
        if (u == "PARTIAL_ON")   return actual.state == supply_state_e::PARTIAL_ON;
        if (u == "OFF")          return actual.state == supply_state_e::OFF;
        if (u == "UNDETERMINED") return actual.state == supply_state_e::UNDETERMINED;

        // Check supply-set / domain named power state (e.g. `SS_CORE == RUN`)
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
            // Bare supply handle (e.g. `power` -> check FULL_ON)
            const supply_net_type s = m_sup_fn(lhs);
            return s.state == supply_state_e::FULL_ON;
        }

        const supply_net_type actual = m_sup_fn(lhs);
        const bool eq = match_supply_rhs(actual, lhs);
        return is_neq ? !eq : eq;
    }
};

sc_core::sc_power_action clamp_to_sc_action(clamp_value_e cv) noexcept {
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
    bool                        is_retained          = false;
    bool                        is_boundary          = false;
    bool                        is_shared_resolved   = false;
    bool                        has_iso_rule         = false;
    bool                        no_isolation         = false;
    clamp_value_e               clamp_val            = clamp_value_e::ZERO;
    uint64_t                    obj_hash             = 0;

    bool                        iso_clamping            = false;
    bool                        corrupt_active          = false;
    bool                        activity_hold_latch     = false;
    bool                        corrupt_on_change_guard = false;
    bool                        ret_save_level_guard    = false;
    bool                        post_restore_rst_guard  = false;
    bool                        restore_one_shot        = false;
    bool                        corrupt_one_shot        = false;
    sc_core::sc_power_action    corrupt_act             = sc_core::SC_PWR_CORRUPT_FLIP;
    uint64_t                    current_seed            = 1ULL;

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
            return corrupt_act;
        }
        if (is_shared_resolved) {
            // Per-driver clamp/corrupt was already resolved in sc_signal_resolved / sc_signal_rv::update()!
            return sc_core::SC_PWR_NORMAL;
        }
        if (iso_clamping) {
            return clamp_to_sc_action(clamp_val);
        }
        if (corrupt_on_change_guard && value_changing) {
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
            return corrupt_act;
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

} // namespace

struct sclp_simcontext::impl {
    struct bound_ack {
        std::string                                 port_name;
        double                                      delay_ns       = 0.0;
        sc_core::sc_signal_channel*                 ack_chan       = nullptr;
        std::unique_ptr<sclp_ack_driver_policy>     ack_pol;
        std::function<void(bool)>                   ext_write_fn;
        std::unique_ptr<sc_core::sc_event>          delay_ev;
        bool                                        initialized    = false;
        bool                                        target_high    = false;
        bool                                        actual_high    = false;
        bool                                        pending_rise   = false;
        sc_core::sc_time                            rise_ready_time = sc_core::SC_ZERO_TIME;
    };

    struct bound_switch {
        upf_power_switch_def                                    def;
        std::vector<std::pair<std::string, bool_signal_reader>> ctrls;
        std::vector<bound_ack>                                  acks;
        bool                                                    fault_latched = false;
    };

    struct bound_iso {
        upf_isolation_def                      def;
        sclp_runtime_domain*                   dom         = nullptr;
        bool_signal_reader                     ctrl_sig;
        bool                                   last_active = false;
        std::vector<sclp_channel_policy_impl*> policies;
    };

    struct bound_ret {
        upf_retention_def                      def;
        sclp_runtime_domain*                   dom                 = nullptr;
        bool_signal_reader                     save_sig;
        bool_signal_reader                     restore_sig;
        std::vector<std::pair<std::string, bool_signal_reader>> cond_vars;
        bool                                   prev_save           = false;
        bool                                   prev_restore        = false;
        bool                                   initialized         = false;
        bool                                   save_level_holding  = false;
        bool                                   sim_sr_hazard_fired = false;
        std::vector<sclp_channel_policy_impl*> policies;
        std::vector<size_t>                    ext_var_indices;
    };

    struct bound_mem {
        size_t               mem_idx           = 0;
        sclp_runtime_domain* periph_dom        = nullptr;
        std::string          array_net;
        bool                 in_sram_retention = false;
        bool                 array_was_off     = false;
    };

    struct domain_reset_monitor {
        sclp_runtime_domain* dom       = nullptr;
        bool_signal_reader   rst_sig;
        bool                 active_hi = false;
    };

    std::unique_ptr<sc_core::sc_event>                     supply_ev;
    std::unique_ptr<sc_core::sc_event>                     ext_delta_ev;
    sc_core::sc_process_handle                             eval_proc;
    sc_core::sc_process_handle                             clk_sync_proc;
    sc_core::sc_process_handle                             activity_proc;
    std::vector<bound_switch>                              switches;
    std::vector<bound_iso>                                 isolations;
    std::vector<bound_ret>                                 retentions;
    std::vector<bound_mem>                                 memories;
    std::vector<domain_reset_monitor>                      reset_monitors;
    std::map<std::string, supply_net_type>                 root_net_values;
    std::unordered_map<std::string, std::string>           active_ss_states;
    std::unordered_map<std::string, bool>                  illegal_state_latched;
    std::unordered_map<std::string, bool>                  net_resolve_fault_latched;
    std::unordered_map<sclp_channel_policy_impl*, uint64_t> iso_viol_epoch;
    std::vector<std::unique_ptr<sclp_channel_policy_impl>> channel_policies;
    std::unordered_map<sc_core::sc_signal_channel*, sclp_channel_policy_impl*> chan_map;
    std::unordered_map<sclp_runtime_domain*, std::vector<sc_core::sc_signal_channel*>> dom_inputs;
    bool                                                   reentrant_guard = false;

    void on_clock_edge(sclp_simcontext& ctx);
    void on_domain_input_activity(sclp_simcontext& ctx);
};

namespace {
struct sclp_auto_bootstrap {
    sclp_auto_bootstrap() {
        (void)sclp_simcontext::instance();
    }
};
static sclp_auto_bootstrap g_sclp_bootstrap;
} // namespace

sclp_simcontext& sclp_simcontext::instance() {
    static sclp_simcontext ctx;
    return ctx;
}

sclp_simcontext::sclp_simcontext()
  : m_impl(std::make_unique<impl>())
{
    sc_core::sc_register_stage_callback(
        *this,
        sc_core::SC_POST_END_OF_ELABORATION |
        sc_core::SC_PRE_TIMESTEP |
        sc_core::SC_PRE_PAUSE |
        sc_core::SC_PRE_STOP |
        sc_core::SC_POST_END_OF_SIMULATION);
}

sclp_simcontext::~sclp_simcontext() {
    sc_core::sc_unregister_stage_callback(
        *this,
        sc_core::SC_POST_END_OF_ELABORATION |
        sc_core::SC_PRE_TIMESTEP |
        sc_core::SC_PRE_PAUSE |
        sc_core::SC_PRE_STOP |
        sc_core::SC_POST_END_OF_SIMULATION);
}

bool sclp_simcontext::load_upf_file(const std::string& filepath) {
    if (!sclp_tcl_loader::load_file(filepath, m_intent)) {
        return false;
    }
    m_enabled = !m_intent.empty();
    return true;
}

bool sclp_simcontext::load_upf_string(std::string_view script) {
    if (!sclp_tcl_loader::load_string(script, m_intent)) {
        return false;
    }
    m_enabled = !m_intent.empty();
    return true;
}

void sclp_simcontext::set_corrupt_policy(corrupt_policy_e pol, uint64_t s) noexcept {
    m_corrupt_policy = pol;
    m_seed           = s;
}

void sclp_simcontext::add_elaboration_hook(elab_hook_fn fn) {
    m_elab_hooks.push_back(std::move(fn));
}

void sclp_simcontext::add_domain_observer(domain_event_fn fn) {
    m_domain_observers.push_back(std::move(fn));
}

void sclp_simcontext::add_pre_timestep_hook(timestep_hook_fn fn) {
    m_timestep_hooks.push_back(std::move(fn));
}

void sclp_simcontext::add_pre_stop_hook(timestep_hook_fn fn) {
    m_stop_hooks.push_back(std::move(fn));
}

void sclp_simcontext::register_external_var(external_var_ops ops) {
    m_ext_vars.push_back(std::move(ops));
}

void sclp_simcontext::register_memory_array(memory_array_ops ops) {
    m_mem_arrays.push_back(std::move(ops));
}

void sclp_simcontext::parse_cli_options() {
    bool force_off = false;
    std::string cli_upf;

    if (const char* env_upf = std::getenv("SYSTEMC_LP_UPF")) {
        if (*env_upf != '\0') cli_upf = env_upf;
    } else if (const char* env_legacy = std::getenv("SCLP_UPF")) {
        if (*env_legacy != '\0') cli_upf = env_legacy;
    }
    if (const char* env_off = std::getenv("SYSTEMC_LP_DISABLE")) {
        if (std::strcmp(env_off, "1") == 0 || std::strcmp(env_off, "true") == 0) {
            force_off = true;
        }
    } else if (const char* env_off_legacy = std::getenv("SCLP_DISABLE")) {
        if (std::strcmp(env_off_legacy, "1") == 0 || std::strcmp(env_off_legacy, "true") == 0) {
            force_off = true;
        }
    }

    const int argc = sc_core::sc_argc();
    const char* const* argv = sc_core::sc_argv();
    for (int i = 1; i < argc && argv != nullptr; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--upf" && i + 1 < argc) {
            cli_upf = argv[++i];
        } else if (arg.rfind("--upf=", 0) == 0) {
            cli_upf = std::string(arg.substr(6));
        } else if (arg.rfind("+UPF=", 0) == 0 || arg.rfind("+upf=", 0) == 0) {
            cli_upf = std::string(arg.substr(5));
        } else if (arg == "--lp=off" || arg == "--no-lp" || arg == "--sclp=off" || arg == "--no-sclp") {
            force_off = true;
        } else if (arg.rfind("--lp-corrupt=", 0) == 0 || arg.rfind("--sclp-corrupt=", 0) == 0) {
            const size_t eq = arg.find('=');
            std::string_view p = arg.substr(eq + 1);
            if (p == "flip") m_corrupt_policy = corrupt_policy_e::FLIP_CURRENT;
            else if (p == "scramble") m_corrupt_policy = corrupt_policy_e::SEEDED_SCRAMBLE;
            else if (p == "zero") m_corrupt_policy = corrupt_policy_e::ALL_ZEROS;
            else if (p == "one") m_corrupt_policy = corrupt_policy_e::ALL_ONES;
            else if (p == "jitter") m_corrupt_policy = corrupt_policy_e::CORRUPT_JITTER;
        } else if (arg.rfind("--lp-seed=", 0) == 0 || arg.rfind("--sclp-seed=", 0) == 0) {
            const size_t eq = arg.find('=');
            m_seed = std::strtoull(std::string(arg.substr(eq + 1)).c_str(), nullptr, 0);
        } else if (arg == "--seed" && i + 1 < argc) {
            m_seed = std::strtoull(argv[++i], nullptr, 0);
        } else if ((arg == "--lp-ucis" || arg == "--sclp-ucis") && i + 1 < argc) {
            m_ucis_out = argv[++i];
        } else if (arg.rfind("--lp-ucis=", 0) == 0 || arg.rfind("--sclp-ucis=", 0) == 0) {
            const size_t eq = arg.find('=');
            m_ucis_out = std::string(arg.substr(eq + 1));
        }
    }

    if (force_off) {
        m_intent.clear();
        m_enabled = false;
        return;
    }

    if (m_intent.empty() && !cli_upf.empty()) {
        load_upf_file(cli_upf);
    }
}

bool sclp_simcontext::set_supply(std::string_view net_or_port, supply_state_e st, int32_t voltage_uv) {
    if (!m_enabled && m_intent.empty()) return true;

    const std::string key(net_or_port);
    const supply_net_type val{st, (st == supply_state_e::OFF) ? 0 : voltage_uv};
    m_net_values[key]            = val;
    m_impl->root_net_values[key] = val;

    for (const auto& conn : m_intent.connections) {
        bool matches_port = false;
        for (const auto& p : conn.port_names) {
            if (p == key || upf_design_intent::normalize_path(p, m_intent.design_top) == key) {
                matches_port = true;
                break;
            }
        }
        if (conn.net_name == key || matches_port) {
            m_net_values[conn.net_name]            = val;
            m_impl->root_net_values[conn.net_name] = val;
            for (const auto& p : conn.port_names) {
                m_net_values[p]            = val;
                m_impl->root_net_values[p] = val;
            }
        }
    }

    if (m_elaborated && sc_core::sc_is_running() && m_impl->supply_ev) {
        m_impl->supply_ev->notify(sc_core::SC_ZERO_TIME);
    }
    return true;
}

supply_net_type sclp_simcontext::get_supply(std::string_view net_or_port) const {
    if (!m_enabled) {
        return supply_net_type{supply_state_e::FULL_ON, 1'000'000};
    }
    auto it = m_net_values.find(std::string(net_or_port));
    if (it != m_net_values.end()) return it->second;
    const std::string norm = upf_design_intent::normalize_path(net_or_port, m_intent.design_top);
    auto it2 = m_net_values.find(norm);
    if (it2 != m_net_values.end()) return it2->second;
    return supply_net_type{supply_state_e::UNDETERMINED, 0};
}

simstate_e sclp_simcontext::get_domain_simstate(std::string_view domain_name) const {
    if (!m_enabled) return simstate_e::NORMAL;
    auto it = m_domains.find(std::string(domain_name));
    if (it != m_domains.end()) return it->second->simstate;
    return simstate_e::NORMAL;
}

std::string sclp_simcontext::get_active_pst_state(std::string_view pst_name) const {
    if (!m_enabled) return "DISABLED";
    if (!m_pst_status.empty()) {
        if (pst_name.empty()) return m_pst_status.begin()->second.active_state;
        auto it = m_pst_status.find(std::string(pst_name));
        if (it != m_pst_status.end()) return it->second.active_state;
    }
    // Fallback to UPF 2.1+ domain/supply_set power state name if queried by domain/supply_set
    if (!pst_name.empty()) {
        auto dit = m_domains.find(std::string(pst_name));
        if (dit != m_domains.end()) return dit->second->active_power_state;
        auto sit = m_impl->active_ss_states.find(std::string(pst_name));
        if (sit != m_impl->active_ss_states.end()) return sit->second;
    }
    return "DISABLED";
}

std::string sclp_simcontext::find_domain_for_path(std::string_view hier_path) const {
    std::string best_dom;
    size_t best_len = 0;

    for (const auto& [dname, ddef] : m_intent.domains) {
        if (ddef.include_scope) {
            const std::string sc = ddef.scope.empty() ? m_intent.design_top : ddef.scope;
            if (sc.empty() || upf_path_matches(hier_path, sc, m_intent.design_top)) {
                const size_t l = sc.size();
                if (l > best_len || best_dom.empty()) {
                    best_len = l;
                    best_dom = dname;
                }
            }
        }
        for (const auto& el : ddef.elements) {
            if (upf_path_matches(hier_path, el, m_intent.design_top)) {
                if (el.size() + 10 > best_len) {
                    best_len = el.size() + 10;
                    best_dom = dname;
                }
            }
        }
    }
    return best_dom;
}

bool sclp_simcontext::is_element_retained(std::string_view hier_path, std::string* domain_out) const {
    const std::string dom = find_domain_for_path(hier_path);
    if (domain_out) *domain_out = dom;
    if (dom.empty()) return false;

    for (const auto& [rname, rdef] : m_intent.retentions) {
        if (rdef.domain != dom) continue;
        bool excluded = false;
        for (const auto& ex : rdef.exclude_elements) {
            if (upf_path_matches(hier_path, ex, m_intent.design_top)) {
                excluded = true;
                break;
            }
        }
        if (excluded) continue;
        if (rdef.elements.empty()) return true; // whole domain retained
        for (const auto& el : rdef.elements) {
            if (upf_path_matches(hier_path, el, m_intent.design_top)) {
                return true;
            }
        }
    }
    return false;
}

void sclp_simcontext::impl::on_clock_edge(sclp_simcontext& ctx) {
    if (!ctx.m_enabled) return;

    // Schedule delta+1 re-evaluation so any Verilator C++ NBA updates settle first
    if (ext_delta_ev && (!ctx.m_ext_vars.empty() || !ctx.m_mem_arrays.empty())) {
        ext_delta_ev->notify(sc_core::SC_ZERO_TIME);
    }

    // CORRUPT_JITTER: re-scramble CORRUPT 2-state channels & external vars across clock edges!
    if (ctx.m_corrupt_policy == corrupt_policy_e::CORRUPT_JITTER) {
        for (auto& [dname, dom] : ctx.m_domains) {
            if (dom->simstate != simstate_e::CORRUPT) continue;
            ++dom->jitter_step;
            const uint64_t j_salt = dom->jitter_step * 0x9e3779b97f4a7c15ULL;
            for (auto& pol : channel_policies) {
                if (pol->owner_domain != dom.get() || !pol->corrupt_active || pol->iso_clamping) continue;
                pol->corrupt_act  = sc_core::SC_PWR_CORRUPT_SCRAMBLE;
                pol->current_seed = ctx.m_seed ^ pol->obj_hash ^ dom->collapse_epoch ^ j_salt;
                pol->channel->trigger_power_update();
            }
            for (auto& ev : ctx.m_ext_vars) {
                if (ev.is_sequential && ev.corrupt_fn && ctx.find_domain_for_path(ev.hier_path) == dname) {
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
                    pol->corrupt_active      = !pol->iso_clamping;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
            }
        }
    }
}

void sclp_simcontext::elaborate_power_intent() {
    m_domains.clear();
    m_pst_status.clear();
    m_impl->switches.clear();
    m_impl->isolations.clear();
    m_impl->retentions.clear();
    m_impl->memories.clear();
    m_impl->reset_monitors.clear();
    m_impl->active_ss_states.clear();
    m_impl->illegal_state_latched.clear();
    m_impl->net_resolve_fault_latched.clear();
    m_impl->iso_viol_epoch.clear();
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
                for (auto& obs : m_domain_observers) obs(*p.owner_domain, domain_event_e::RETENTION_HAZARD);
            }
        };
        pol->on_level_save_hazard = [this](sclp_channel_policy_impl& p) {
            if (p.owner_domain) p.owner_domain->retention_valid = false;
            p.channel->power_corrupt_retention(m_seed ^ p.obj_hash ^ 0xBAD5A7EULL);
            std::string dname = p.owner_domain ? p.owner_domain->name : "<domain>";
            std::string msg   = "Retained register '" + std::string(p.channel->name()) +
                                "' toggled while level-sensitive save signal was active in domain '" + dname + "'";
            SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
            if (p.owner_domain) {
                for (auto& obs : m_domain_observers) obs(*p.owner_domain, domain_event_e::RETENTION_HAZARD);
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
                        rst_was_active              = true;
                        p.post_restore_rst_guard    = false;
                        p.owner_domain->restored_ok = false;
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
                // Clean functional write while not in reset disarms the post-restore reset race guard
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

    // 4. Detect cross-domain port crossings, domain input ports, and reset ports
    std::set<const sc_core::sc_event*> input_activity_events;
    std::function<void(sc_core::sc_object*)> walk_ports = [&](sc_core::sc_object* obj) {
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
                    auto* pol = get_or_create_policy(sig_chan, is_out ? port_dom : nullptr);
                    const std::string pname(port->name());
                    if (std::find(pol->bound_port_paths.begin(), pol->bound_port_paths.end(), pname) ==
                        pol->bound_port_paths.end())
                    {
                        pol->bound_port_paths.push_back(pname);
                    }
                    if (is_out && (!pol->is_shared_resolved || !pol->owner_domain)) {
                        pol->owner_domain = port_dom;
                    }
                    if (is_in) {
                        m_impl->dom_inputs[port_dom].push_back(sig_chan);
                        input_activity_events.insert(&sig_chan->value_changed_event());

                        // Auto-register reset input ports (*rst*, *reset*, *por*) for RET_CLOBBERED_BY_RESET check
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
                    if (is_out) {
                        const std::string sig_dom_name = find_domain_for_path(sig_chan->name());
                        if (sig_dom_name != port_dom->name) {
                            pol->is_boundary = true;
                            if (!sig_dom_name.empty() && m_domains.count(sig_dom_name)) {
                                pol->sink_domain = m_domains[sig_dom_name].get();
                            }
                        }
                    }
                }
            }
        }
        for (auto* child : obj->get_child_objects()) {
            walk_ports(child);
        }
    };
    for (auto* top : sc_core::sc_get_top_level_objects()) {
        walk_ports(top);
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
            auto r = bool_signal_reader::bind(cp_path, m_intent.design_top, m_ext_vars);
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
            if (ba.ack_chan || ba.ext_write_fn) {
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
        bi.ctrl_sig = bool_signal_reader::bind(iso_def.isolation_signal, m_intent.design_top, m_ext_vars);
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

                // -diff_supply_only filtering: skip shared primary supply rail crossings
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
        for (const auto& el : iso_def.elements) {
            if (!matched_iso_elems.count(el)) {
                std::string msg = "Isolation strategy '" + iso_name + "' element '" + el +
                                  "' matched no SystemC channel or boundary port";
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
        br.save_sig              = bool_signal_reader::bind(ret_def.save_signal, m_intent.design_top, m_ext_vars);
        br.restore_sig           = bool_signal_reader::bind(ret_def.restore_signal, m_intent.design_top, m_ext_vars);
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

        // Extract identifier tokens referenced in -save_condition / -restore_condition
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

        for (auto& pol : m_impl->channel_policies) {
            if (pol->owner_domain != br.dom || pol->is_boundary) continue;
            if (is_element_retained(pol->channel->name())) {
                pol->is_retained = true;
                br.policies.push_back(pol.get());
            }
        }
        for (size_t idx = 0; idx < m_ext_vars.size(); ++idx) {
            std::string edom;
            if (is_element_retained(m_ext_vars[idx].hier_path, &edom) && edom == ret_def.domain) {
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
            // Check if a retention strategy on this domain specifies a separate array retention supply
            for (const auto& [rname, rdef] : m_intent.retentions) {
                if (rdef.domain != bm.periph_dom->name) continue;
                bool elem_ok = rdef.elements.empty();
                for (const auto& el : rdef.elements) {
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

    // 7. Spawn dynamic kernel evaluation methods
    sc_core::sc_spawn_options opts;
    opts.spawn_method();
    for (const auto* ev : sensitivity_events) {
        opts.set_sensitivity(ev);
    }
    m_impl->eval_proc = sc_core::sc_spawn(
        [this]() { this->evaluate_power_network(); },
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
            [this]() { m_impl->on_clock_edge(*this); },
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
            [this]() { m_impl->on_domain_input_activity(*this); },
            sc_core::sc_gen_unique_name("__sclp_dom_activity__"),
            &act_opts);
    }

    m_elaborated = true;

    for (auto& hook : m_elab_hooks) {
        hook(*this);
    }
}

void sclp_simcontext::evaluate_power_network() {
    if (!m_enabled || m_impl->reentrant_guard) return;
    m_impl->reentrant_guard = true;

    // 1. Evaluate power switches and multi-driver supply net resolution to fixed point
    for (size_t iter = 0; iter < m_impl->switches.size() + 1; ++iter) {
        bool changed = false;
        std::unordered_map<std::string, std::vector<supply_net_type>> net_drivers;

        for (auto& sw : m_impl->switches) {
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

            const bool any_on      = !active_in_nets.empty();
            const bool any_partial = !partial_in_nets.empty();
            const bool multi_in_contention = (active_in_nets.size() > 1) || (any_on && any_partial);
            const bool on_off_contention   = (any_on || any_partial) && any_off;

            supply_net_type next_out{supply_state_e::OFF, 0};
            if (has_err || multi_in_contention || on_off_contention) {
                next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                if (!sw.fault_latched) {
                    sw.fault_latched = true;
                    std::string msg = "Control contention or error_state active on power switch '" + sw.def.name + "'";
                    SC_REPORT_ERROR(SCLP_ID_SUPPLY_, msg.c_str());
                }
            } else {
                sw.fault_latched = false;
                if (any_on) {
                    const supply_net_type in_val = get_supply(active_in_nets.front());
                    if (in_val.state == supply_state_e::FULL_ON || in_val.state == supply_state_e::PARTIAL_ON) {
                        next_out = in_val;
                    } else if (in_val.state == supply_state_e::UNDETERMINED) {
                        next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                    }
                } else if (any_partial) {
                    const supply_net_type in_val = get_supply(partial_in_nets.front());
                    if (in_val.state == supply_state_e::FULL_ON || in_val.state == supply_state_e::PARTIAL_ON) {
                        next_out = supply_net_type{supply_state_e::PARTIAL_ON, in_val.voltage_uv};
                    } else if (in_val.state == supply_state_e::UNDETERMINED) {
                        next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                    }
                } else if (!sw.def.off_states.empty() && !any_off) {
                    next_out = supply_net_type{supply_state_e::UNDETERMINED, 0};
                }
            }

            const std::string& out_net = sw.def.output_supply_port.second;
            if (!out_net.empty()) {
                net_drivers[out_net].push_back(next_out);
                m_net_values[sw.def.name + "/" + sw.def.output_supply_port.first] = next_out;
            }

            // Drive immediate or delayed ack_ports
            const bool sw_ready = (next_out.state == supply_state_e::FULL_ON ||
                                   next_out.state == supply_state_e::PARTIAL_ON);
            const sc_core::sc_time now = sc_core::sc_time_stamp();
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

        // Resolve each switch-driven supply net according to create_supply_net -resolve
        for (const auto& [out_net, drvs] : net_drivers) {
            supply_resolve_e res_mode = supply_resolve_e::UNRESOLVED;
            auto nit = m_intent.supply_nets.find(out_net);
            if (nit != m_intent.supply_nets.end()) res_mode = nit->second.resolve;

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
                        // UNRESOLVED, ONE_HOT, PARALLEL_ONE_HOT: >1 active driver is illegal contention!
                        resolved      = supply_net_type{supply_state_e::UNDETERMINED, 0};
                        resolve_fault = true;
                    }
                }
            }

            if (resolve_fault) {
                if (!m_impl->net_resolve_fault_latched[out_net]) {
                    m_impl->net_resolve_fault_latched[out_net] = true;
                    std::string msg = "Supply resolution conflict on net '" + out_net + "'";
                    SC_REPORT_ERROR(SCLP_ID_SUPPLY_, msg.c_str());
                }
            } else {
                m_impl->net_resolve_fault_latched[out_net] = false;
            }

            if (m_net_values[out_net] != resolved) {
                m_net_values[out_net] = resolved;
                for (const auto& conn : m_intent.connections) {
                    if (conn.net_name == out_net) {
                        for (const auto& p : conn.port_names) m_net_values[p] = resolved;
                    }
                }
                changed = true;
            }
        }
        if (!changed) break;
    }

    // 2. Evaluate isolation controls BEFORE domain collapse so clamp latches capture clean values
    std::unordered_map<sclp_runtime_domain*, bool> dom_iso_conj;
    std::unordered_map<sclp_runtime_domain*, bool> dom_iso_seen;
    for (auto& bi : m_impl->isolations) {
        if (bi.def.no_isolation) continue;
        bool active = false;
        if (bi.ctrl_sig.valid()) {
            const bool v = bi.ctrl_sig.read();
            active = (bi.def.isolation_sense == signal_sense_e::LOW) ? !v : v;
        }
        std::string iso_net = bi.def.isolation_power_net;
        if (iso_net.empty() && !bi.def.isolation_supply_set.empty()) {
            auto sit = m_intent.supply_sets.find(bi.def.isolation_supply_set);
            if (sit != m_intent.supply_sets.end()) iso_net = sit->second.power_net;
        }
        // If -location self was explicitly requested with no dedicated isolation supply, isolation cell uses domain primary rail!
        if (iso_net.empty() && bi.def.has_explicit_location && bi.def.location == location_e::SELF && bi.dom) {
            iso_net = bi.dom->primary_power_net;
        }
        if (!iso_net.empty()) {
            const auto isup = get_supply(iso_net);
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
            // Check early isolation deassertion on wakeup before retention restore!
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
                } else if (pol->owner_domain && pol->owner_domain->simstate != simstate_e::NORMAL) {
                    pol->corrupt_active = true;
                }
                pol->refresh_active_flag();
                pol->channel->trigger_power_update();
            }
        }
    }

    // 3. Evaluate add_power_state (-supply_expr / -logic_expr / -simstate / -illegal) & resolve domain simstates
    auto map_corrupt_act = [this]() -> sc_core::sc_power_action {
        switch (m_corrupt_policy) {
        case corrupt_policy_e::FLIP_CURRENT:    return sc_core::SC_PWR_CORRUPT_FLIP;
        case corrupt_policy_e::SEEDED_SCRAMBLE:
        case corrupt_policy_e::CORRUPT_JITTER:  return sc_core::SC_PWR_CORRUPT_SCRAMBLE;
        case corrupt_policy_e::ALL_ZEROS:       return sc_core::SC_PWR_CORRUPT_ZERO;
        case corrupt_policy_e::ALL_ONES:        return sc_core::SC_PWR_CORRUPT_ONE;
        }
        return sc_core::SC_PWR_CORRUPT_FLIP;
    };

    // Build boolean variable table from known switch/iso/ret control readers for -logic_expr
    std::unordered_map<std::string, bool> logic_vars;
    for (const auto& sw : m_impl->switches) {
        for (const auto& [cn, cr] : sw.ctrls) logic_vars[cn] = cr.read();
    }
    for (const auto& bi : m_impl->isolations) {
        if (!bi.def.isolation_signal.empty() && bi.ctrl_sig.valid()) {
            logic_vars[bi.def.isolation_signal] = bi.ctrl_sig.read();
        }
    }

    // Evaluate supply_set power states first
    for (const auto& ss_kv : m_intent.supply_sets) {
        const std::string& ss_name      = ss_kv.first;
        const upf_supply_set_def& ss_def = ss_kv.second;
        m_impl->active_ss_states[ss_name].clear();
        for (const auto& [st_name, entry] : ss_def.states) {
            auto sup_lookup = [&](const std::string& tok) -> supply_net_type {
                if (tok == "power")  return get_supply(ss_def.power_net);
                if (tok == "ground") return ss_def.ground_net.empty()
                    ? supply_net_type{supply_state_e::FULL_ON, 0}
                    : get_supply(ss_def.ground_net);
                return get_supply(tok);
            };
            auto st_lookup = [&](const std::string& tok) -> std::string {
                auto it = m_impl->active_ss_states.find(tok);
                return (it != m_impl->active_ss_states.end()) ? it->second : std::string{};
            };
            bool ok = true;
            if (!entry.supply_expr.empty()) {
                upf_supply_expr_parser sp(entry.supply_expr, sup_lookup, st_lookup);
                ok = sp.eval();
            }
            if (ok && !entry.logic_expr.empty()) {
                switch_expr_parser lp(entry.logic_expr, logic_vars);
                ok = lp.eval();
            }
            if (ok) {
                m_impl->active_ss_states[ss_name] = st_name;
                const std::string key = "ss:" + ss_name + ":" + st_name;
                if (entry.illegal) {
                    if (!m_impl->illegal_state_latched[key]) {
                        m_impl->illegal_state_latched[key] = true;
                        std::string msg = "Supply set '" + ss_name + "' entered illegal power state '" + st_name + "'";
                        SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                    }
                } else {
                    m_impl->illegal_state_latched[key] = false;
                }
                break;
            } else {
                m_impl->illegal_state_latched["ss:" + ss_name + ":" + st_name] = false;
            }
        }
    }

    std::unordered_map<sclp_runtime_domain*, simstate_e> next_simstates;
    for (auto& dom_kv : m_domains) {
        const std::string& dname = dom_kv.first;
        auto& dom                = dom_kv.second;
        const auto& ddef         = m_intent.domains.at(dname);
        supply_net_type pwr{supply_state_e::FULL_ON, 1'000'000};
        if (!dom->primary_power_net.empty()) {
            pwr = get_supply(dom->primary_power_net);
        }
        bool gnd_ok = true;
        if (!dom->primary_ground_net.empty()) {
            const auto gnd = get_supply(dom->primary_ground_net);
            gnd_ok = (gnd.state == supply_state_e::FULL_ON && gnd.voltage_uv == 0);
        }

        // Default simstate from physical rail state
        simstate_e next_st = simstate_e::NORMAL;
        if (!gnd_ok || pwr.state == supply_state_e::OFF || pwr.state == supply_state_e::UNDETERMINED || pwr.voltage_uv <= 0) {
            next_st = simstate_e::CORRUPT;
        } else if (pwr.state == supply_state_e::PARTIAL_ON) {
            next_st = simstate_e::CORRUPT_STATE_ON_CHANGE;
        }

        // Override with explicit add_power_state (-domain or primary supply_set) if matched
        const std::map<std::string, upf_power_state_entry>* state_map = &ddef.states;
        if (state_map->empty() && !dom->primary_supply_set.empty() && m_intent.supply_sets.count(dom->primary_supply_set)) {
            state_map = &m_intent.supply_sets.at(dom->primary_supply_set).states;
        }
        dom->active_power_state.clear();
        for (const auto& [st_name, entry] : *state_map) {
            auto sup_lookup = [&](const std::string& tok) -> supply_net_type {
                if (tok == "power" || tok == "primary.power") return pwr;
                if (tok == "ground" || tok == "primary.ground") {
                    return dom->primary_ground_net.empty()
                        ? supply_net_type{supply_state_e::FULL_ON, 0}
                        : get_supply(dom->primary_ground_net);
                }
                if (m_intent.supply_sets.count(tok)) {
                    return get_supply(m_intent.supply_sets.at(tok).power_net);
                }
                return get_supply(tok);
            };
            auto st_lookup = [&](const std::string& tok) -> std::string {
                if (tok == "primary" && !dom->primary_supply_set.empty()) {
                    return m_impl->active_ss_states[dom->primary_supply_set];
                }
                auto it = m_impl->active_ss_states.find(tok);
                return (it != m_impl->active_ss_states.end()) ? it->second : std::string{};
            };
            bool ok = true;
            if (!entry.supply_expr.empty()) {
                upf_supply_expr_parser sp(entry.supply_expr, sup_lookup, st_lookup);
                ok = sp.eval();
            }
            if (ok && !entry.logic_expr.empty()) {
                switch_expr_parser lp(entry.logic_expr, logic_vars);
                ok = lp.eval();
            }
            if (ok) {
                dom->active_power_state = st_name;
                if (entry.has_explicit_simstate) {
                    next_st = entry.simstate;
                }
                const std::string key = "dom:" + dname + ":" + st_name;
                if (entry.illegal) {
                    if (!m_impl->illegal_state_latched[key]) {
                        m_impl->illegal_state_latched[key] = true;
                        std::string msg = "Domain '" + dname + "' entered illegal power state '" + st_name + "'";
                        SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, msg.c_str());
                    }
                } else {
                    m_impl->illegal_state_latched[key] = false;
                }
                break;
            } else {
                m_impl->illegal_state_latched["dom:" + dname + ":" + st_name] = false;
            }
        }
        next_simstates[dom.get()] = next_st;
    }

    // 4. Evaluate retention strategies (edge vs level, save && restore hazard, conditions, -use_retention_as_primary)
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

    for (auto& br : m_impl->retentions) {
        std::string ret_net = br.def.retention_power_net;
        if (ret_net.empty() && !br.def.retention_supply_set.empty()) {
            auto sit = m_intent.supply_sets.find(br.def.retention_supply_set);
            if (sit != m_intent.supply_sets.end()) ret_net = sit->second.power_net;
        }
        const auto ret_sup = ret_net.empty()
            ? supply_net_type{supply_state_e::FULL_ON, 1'000'000}
            : get_supply(ret_net);
        const bool ret_supply_ok = (ret_sup.state == supply_state_e::FULL_ON ||
                                    ret_sup.state == supply_state_e::PARTIAL_ON);

        if (!ret_supply_ok) {
            br.dom->retention_valid = false;
        }

        // Balloonless / zero-pin retention (-use_retention_as_primary)
        if (br.def.use_retention_as_primary && !br.save_sig.valid() && !br.restore_sig.valid()) {
            const simstate_e prev_st = br.dom->simstate;
            const simstate_e next_st = next_simstates[br.dom];
            if (prev_st == simstate_e::NORMAL && next_st != simstate_e::NORMAL && ret_supply_ok) {
                for (auto* pol : br.policies) pol->channel->power_capture_retention();
                for (size_t idx : br.ext_var_indices) {
                    if (m_ext_vars[idx].save_fn) m_ext_vars[idx].save_fn();
                }
                br.dom->retention_valid = true;
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_SAVE);
            } else if (prev_st != simstate_e::NORMAL && next_st == simstate_e::NORMAL &&
                       ret_supply_ok && br.dom->retention_valid)
            {
                for (auto* pol : br.policies) {
                    pol->corrupt_active         = false;
                    pol->restore_one_shot       = true;
                    pol->post_restore_rst_guard = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (m_ext_vars[idx].restore_fn) m_ext_vars[idx].restore_fn();
                }
                br.dom->awaiting_restore = false;
                br.dom->restored_ok      = true;
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_RESTORE);
            }
            continue;
        }

        const bool cur_save    = br.save_sig.read();
        const bool cur_restore = br.restore_sig.read();
        const bool save_active_lvl = br.save_sig.valid() && is_sense_active(cur_save, br.def.save_sense);
        const bool rest_active_lvl = br.restore_sig.valid() && is_sense_active(cur_restore, br.def.restore_sense);

        std::unordered_map<std::string, bool> cond_map = logic_vars;
        for (const auto& [ck, cr] : br.cond_vars) cond_map[ck] = cr.read();
        const bool save_cond_ok = br.def.save_condition.empty() ||
                                  switch_expr_parser(br.def.save_condition, cond_map).eval();
        const bool rest_cond_ok = br.def.restore_condition.empty() ||
                                  switch_expr_parser(br.def.restore_condition, cond_map).eval();

        // Simultaneous save && restore hazard!
        if (sc_core::sc_is_running() && br.initialized &&
            save_active_lvl && rest_active_lvl && save_cond_ok && rest_cond_ok)
        {
            if (!br.sim_sr_hazard_fired) {
                br.sim_sr_hazard_fired  = true;
                br.dom->retention_valid = false;
                std::string msg = "Simultaneous retention save and restore asserted on domain '" + br.dom->name + "'";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                for (auto* pol : br.policies) {
                    pol->channel->power_corrupt_retention(m_seed ^ pol->obj_hash ^ 0x5A7E5E5ULL);
                    pol->corrupt_act      = map_corrupt_act();
                    pol->current_seed     = m_seed ^ pol->obj_hash ^ (br.dom->collapse_epoch + 77ULL);
                    pol->corrupt_one_shot = (next_simstates[br.dom] == simstate_e::NORMAL);
                    pol->corrupt_active   = (next_simstates[br.dom] != simstate_e::NORMAL);
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_HAZARD);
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

        // Release level-sensitive save guard cleanly when save level deasserts while NORMAL
        if (is_level_sense(br.def.save_sense) && br.save_level_holding && !save_active_lvl) {
            br.save_level_holding = false;
            for (auto* pol : br.policies) {
                pol->ret_save_level_guard = false;
                pol->refresh_active_flag();
            }
        }

        // Level-sensitive save held across power collapse is a hazard in IEEE 1801!
        if (is_level_sense(br.def.save_sense) && br.save_level_holding && save_active_lvl &&
            br.dom->simstate == simstate_e::NORMAL && next_simstates[br.dom] != simstate_e::NORMAL)
        {
            br.save_level_holding   = false;
            br.dom->retention_valid = false;
            for (auto* pol : br.policies) {
                pol->ret_save_level_guard = false;
                pol->channel->power_corrupt_retention(m_seed ^ pol->obj_hash ^ 0xDEAD5A7EULL);
                pol->refresh_active_flag();
            }
            std::string msg = "Level-sensitive retention save remained asserted during primary power collapse on domain '" +
                              br.dom->name + "'";
            SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
            for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_HAZARD);
        }

        if (save_trig) {
            if (br.dom->simstate != simstate_e::NORMAL ||
                next_simstates[br.dom] != simstate_e::NORMAL ||
                !ret_supply_ok)
            {
                br.dom->retention_valid = false;
                std::string msg = "Retention save triggered on domain '" + br.dom->name +
                                  "' while primary or retention supply is not FULL_ON";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_HAZARD);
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
                    if (m_ext_vars[idx].save_fn) m_ext_vars[idx].save_fn();
                }
                br.dom->retention_valid = true;
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_SAVE);
            }
        }

        if (rest_trig) {
            if (next_simstates[br.dom] != simstate_e::NORMAL || !br.dom->retention_valid || !ret_supply_ok) {
                br.dom->retention_valid = false;
                std::string msg = "Retention restore triggered on domain '" + br.dom->name +
                                  "' without valid saved state or while primary supply is OFF";
                SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                for (auto* pol : br.policies) {
                    pol->corrupt_act    = map_corrupt_act();
                    pol->current_seed   = m_seed ^ pol->obj_hash ^ (br.dom->collapse_epoch + 99ULL);
                    pol->corrupt_active = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_HAZARD);
            } else {
                for (auto* pol : br.policies) {
                    pol->corrupt_active         = false;
                    pol->restore_one_shot       = true;
                    pol->post_restore_rst_guard = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (m_ext_vars[idx].restore_fn) m_ext_vars[idx].restore_fn();
                }
                br.dom->awaiting_restore = false;
                br.dom->restored_ok      = true;
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_RESTORE);
            }
        }
    }

    // 5. Apply domain simstate transitions (NORMAL, CORRUPT, CORRUPT_ON_ACTIVITY, CORRUPT_STATE_ON_CHANGE)
    const sc_core::sc_power_action c_act = map_corrupt_act();
    auto is_comb_channel = [](const sclp_channel_policy_impl* pol) -> bool {
        if (!pol || !pol->channel) return false;
        sc_core::sc_process_b* wr = pol->channel->power_last_writer();
        return (wr != nullptr &&
                wr->proc_kind() == sc_core::SC_METHOD_PROC_ &&
                !wr->has_edge_sensitivity());
    };

    for (auto& [dname, dom] : m_domains) {
        const simstate_e prev_st = dom->simstate;
        const simstate_e next_st = next_simstates[dom.get()];

        // Keep Verilator external sequential variables corrupted while domain stays CORRUPT
        if (prev_st == next_st) {
            if (next_st == simstate_e::CORRUPT || next_st == simstate_e::CORRUPT_ON_ACTIVITY) {
                for (auto& ev : m_ext_vars) {
                    if (ev.is_sequential && ev.corrupt_fn && find_domain_for_path(ev.hier_path) == dname) {
                        ev.corrupt_fn(
                            m_corrupt_policy,
                            m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch ^ (dom->jitter_step * 0x9e3779b97f4a7c15ULL));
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
                dom->jitter_step      = 0;
                dom->restored_ok      = false;
                dom->awaiting_restore = dom->retention_valid;
            }

            if (dom->has_iso_strategy && !dom->iso_asserted) {
                std::string msg = "Domain '" + dname + "' entered " + to_cstr(next_st) +
                                  " while isolation is NOT asserted";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }

            if (next_st == simstate_e::CORRUPT) {
                for (auto& ph : dom->processes) ph.set_power_gated(true);
                for (auto& pol : m_impl->channel_policies) {
                    if (pol->is_shared_resolved) {
                        pol->channel->trigger_power_update();
                    }
                    if (pol->owner_domain != dom.get()) continue;
                    pol->activity_hold_latch     = false;
                    pol->corrupt_on_change_guard = false;
                    pol->post_restore_rst_guard  = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    pol->corrupt_active          = !pol->iso_clamping;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (auto& ev : m_ext_vars) {
                    if (ev.corrupt_fn && find_domain_for_path(ev.hier_path) == dname) {
                        ev.corrupt_fn(m_corrupt_policy, m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch);
                    }
                }
            } else if (next_st == simstate_e::CORRUPT_ON_ACTIVITY) {
                for (auto& ph : dom->processes) ph.set_power_gated(true);
                for (auto& pol : m_impl->channel_policies) {
                    if (pol->owner_domain != dom.get()) continue;
                    pol->corrupt_on_change_guard = false;
                    pol->post_restore_rst_guard  = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    if (pol->iso_clamping) {
                        pol->activity_hold_latch = false;
                        pol->corrupt_active      = false;
                    } else if (is_comb_channel(pol.get())) {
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
                for (auto& ev : m_ext_vars) {
                    if (ev.is_sequential && ev.corrupt_fn && find_domain_for_path(ev.hier_path) == dname) {
                        ev.corrupt_fn(m_corrupt_policy, m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch);
                    }
                }
            } else if (next_st == simstate_e::CORRUPT_STATE_ON_CHANGE) {
                // Keep processes runnable so illegal clock/write activity is caught on change!
                for (auto& ph : dom->processes) ph.set_power_gated(false, false);
                for (auto& pol : m_impl->channel_policies) {
                    if (pol->owner_domain != dom.get()) continue;
                    pol->activity_hold_latch     = false;
                    pol->corrupt_active          = false;
                    pol->corrupt_act             = c_act;
                    pol->current_seed            = m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                    pol->corrupt_on_change_guard = !pol->iso_clamping;
                    pol->refresh_active_flag();
                }
            }

            if (prev_st == simstate_e::NORMAL) {
                for (auto& obs : m_domain_observers) {
                    obs(*dom, domain_event_e::ENTER_CORRUPT);
                }
            }
        } else {
            // Wakeup -> NORMAL
            for (auto& pol : m_impl->channel_policies) {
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
            for (auto& obs : m_domain_observers) {
                obs(*dom, domain_event_e::EXIT_CORRUPT);
            }
        }
    }

    // 6. Continuous boundary ISO_VIOLATION check (catches iso_en drop while already CORRUPT!)
    for (auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain || pol->no_isolation) continue;
        // Skip shared primary rail peers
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
            if (m_impl->iso_viol_epoch[pol.get()] != ep) {
                m_impl->iso_viol_epoch[pol.get()] = ep;
                std::string msg = "Un-isolated boundary signal '" + std::string(pol->channel->name()) +
                                  "' crossing from " + to_cstr(pol->owner_domain->simstate) +
                                  " domain '" + pol->owner_domain->name +
                                  "' into active domain '" + pol->sink_domain->name + "'";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }
        } else if (pol->iso_clamping || pol->owner_domain->simstate == simstate_e::NORMAL) {
            // Reset tracker when clamped or normal so a subsequent mid-collapse iso_en drop fires immediately!
            m_impl->iso_viol_epoch[pol.get()] = 0;
        }
    }

    // 7. Dual-Rail SRAM / unpacked memory array retention & write-disturb checks
    for (auto& bm : m_impl->memories) {
        auto& ma = m_mem_arrays[bm.mem_idx];
        const bool periph_on = (!bm.periph_dom || bm.periph_dom->simstate == simstate_e::NORMAL);
        const auto arr_sup   = bm.array_net.empty()
            ? supply_net_type{supply_state_e::FULL_ON, 1'000'000}
            : get_supply(bm.array_net);
        const bool array_on  = (arr_sup.state == supply_state_e::FULL_ON ||
                                arr_sup.state == supply_state_e::PARTIAL_ON);
        const uint64_t epoch = bm.periph_dom ? bm.periph_dom->collapse_epoch : 1ULL;
        const uint64_t seed  = m_seed ^ fnv1a_64(ma.hier_path) ^ epoch;

        if (!array_on) {
            if (!bm.array_was_off && ma.corrupt_array_fn) {
                ma.corrupt_array_fn(m_corrupt_policy, seed);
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
                    if (ma.check_write_disturb_fn(m_corrupt_policy, seed)) {
                        std::string msg = "SRAM write-disturb hazard on '" + ma.hier_path +
                                          "' while periphery domain is OFF";
                        SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                    }
                }
            } else {
                if (bm.in_sram_retention && ma.check_write_disturb_fn) {
                    if (ma.check_write_disturb_fn(m_corrupt_policy, seed)) {
                        std::string msg = "SRAM write-disturb hazard on '" + ma.hier_path +
                                          "' while periphery domain was OFF";
                        SC_REPORT_ERROR(SCLP_ID_RET_HAZARD_, msg.c_str());
                    }
                }
                bm.in_sram_retention = false;
            }
        }
    }

    m_impl->reentrant_guard = false;
}

void sclp_simcontext::check_psts_and_shifters() {
    if (!m_enabled) return;

    // 1. Evaluate all PST tables against settled supply states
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
                const supply_net_type actual      = get_supply(sup_name);

                bool cell_ok = false;
                auto pit = m_intent.supply_ports.find(sup_name);
                if (pit != m_intent.supply_ports.end() && pit->second.states.count(exp_port_state)) {
                    const auto& ps = pit->second.states.at(exp_port_state);
                    if (ps.state == supply_state_e::OFF) {
                        cell_ok = (actual.state == supply_state_e::OFF);
                    } else {
                        cell_ok = (actual.state == ps.state &&
                                   actual.voltage_uv >= ps.min_voltage_uv &&
                                   actual.voltage_uv <= ps.max_voltage_uv);
                    }
                } else {
                    const std::string low = str_to_lower(exp_port_state);
                    if (low == "off") cell_ok = (actual.state == supply_state_e::OFF);
                    else if (low == "partial" || low == "partial_on") cell_ok = (actual.state == supply_state_e::PARTIAL_ON);
                    else cell_ok = (actual.state == supply_state_e::FULL_ON);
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
                oss << pst_def.supplies[i] << "=" << get_supply(pst_def.supplies[i]);
            }
            oss << "}";
            SC_REPORT_ERROR(SCLP_ID_PST_ILLEGAL_, oss.str().c_str());
        }
    }

    // 2. Check cross-domain voltage compatibility against set_level_shifter & set_port_attributes
    auto resolve_supply_uv = [&](const std::string& ss_or_net, const sclp_runtime_domain* dom) -> int32_t {
        if (!ss_or_net.empty()) {
            auto sit = m_intent.supply_sets.find(ss_or_net);
            if (sit != m_intent.supply_sets.end()) {
                return get_supply(sit->second.power_net).voltage_uv;
            }
            return get_supply(ss_or_net).voltage_uv;
        }
        return dom ? get_supply(dom->primary_power_net).voltage_uv : 1'000'000;
    };

    for (const auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain) continue;
        if (pol->owner_domain->simstate != simstate_e::NORMAL ||
            pol->sink_domain->simstate != simstate_e::NORMAL) continue;

        const int32_t v_src = resolve_supply_uv(pol->driver_supply_override, pol->owner_domain);
        const int32_t v_dst = resolve_supply_uv(pol->receiver_supply_override, pol->sink_domain);
        const int32_t diff  = std::abs(v_src - v_dst);
        if (diff <= 50'000) continue; // within default 50mV tolerance

        bool covered = false;
        for (const auto& [ls_name, ls_def] : m_intent.level_shifters) {
            bool dir_ok = false;
            if (ls_def.domain == pol->owner_domain->name) {
                dir_ok = (ls_def.applies_to == applies_to_e::OUTPUTS || ls_def.applies_to == applies_to_e::BOTH);
            } else if (ls_def.domain == pol->sink_domain->name) {
                dir_ok = (ls_def.applies_to == applies_to_e::INPUTS || ls_def.applies_to == applies_to_e::BOTH);
            }
            if (!dir_ok) continue;

            if (!ls_def.source_supply_set.empty() &&
                pol->owner_domain->primary_supply_set != ls_def.source_supply_set &&
                pol->owner_domain->primary_power_net != ls_def.source_supply_set)
            {
                continue;
            }
            if (!ls_def.sink_supply_set.empty() &&
                pol->sink_domain->primary_supply_set != ls_def.sink_supply_set &&
                pol->sink_domain->primary_power_net != ls_def.sink_supply_set)
            {
                continue;
            }

            if (!ls_def.elements.empty()) {
                bool elem_match = false;
                for (const auto& el : ls_def.elements) {
                    if (pol->matches_upf_path(el, m_intent.design_top)) {
                        elem_match = true;
                        break;
                    }
                }
                if (!elem_match) continue;
            }
            bool excluded = false;
            for (const auto& ex : ls_def.exclude_elements) {
                if (pol->matches_upf_path(ex, m_intent.design_top)) {
                    excluded = true;
                    break;
                }
            }
            if (excluded) continue;

            if (diff <= ls_def.threshold_uv) {
                covered = true;
                break;
            }
            if (ls_def.rule == ls_rule_e::BOTH) covered = true;
            else if (ls_def.rule == ls_rule_e::LOW_TO_HIGH && v_src < v_dst) covered = true;
            else if (ls_def.rule == ls_rule_e::HIGH_TO_LOW && v_src > v_dst) covered = true;
            if (covered) break;
        }
        if (!covered) {
            std::ostringstream oss;
            oss << "Missing or mismatched level shifter on '" << pol->channel->name()
                << "' (" << pol->owner_domain->name << " " << v_src << "uV -> "
                << pol->sink_domain->name << " " << v_dst << "uV)";
            SC_REPORT_ERROR(SCLP_ID_LS_VIOLATION_, oss.str().c_str());
        }
    }
}

void sclp_simcontext::stage_callback(const sc_core::sc_stage& stage) {
    switch (stage) {
    case sc_core::SC_POST_END_OF_ELABORATION:
        parse_cli_options();
        if (!m_enabled || m_intent.empty()) {
            m_enabled = false;
            sc_core::sc_unregister_stage_callback(
                *this,
                sc_core::SC_PRE_TIMESTEP | sc_core::SC_PRE_PAUSE | sc_core::SC_PRE_STOP);
            return;
        }
        elaborate_power_intent();
        break;

    case sc_core::SC_PRE_TIMESTEP:
        if (!m_enabled) return;
        check_psts_and_shifters();
        for (auto& hook : m_timestep_hooks) {
            hook(*this);
        }
        break;

    case sc_core::SC_PRE_PAUSE:
    case sc_core::SC_PRE_STOP:
    case sc_core::SC_POST_END_OF_SIMULATION:
        if (!m_enabled) return;
        for (auto& hook : m_stop_hooks) {
            hook(*this);
        }
        m_stop_hooks.clear();
        break;

    default:
        break;
    }
}

} // namespace sc_lp
