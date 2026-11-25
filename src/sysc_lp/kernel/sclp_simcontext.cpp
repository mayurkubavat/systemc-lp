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

// Match UPF path that may omit or include top instance prefix (e.g. "u_tim/cfg" vs "dut.u_tim.cfg")
bool upf_path_matches(std::string_view sc_path, std::string_view upf_path, std::string_view design_top) noexcept {
    if (path_matches_prefix(sc_path, upf_path)) return true;
    if (!design_top.empty() && path_matches_prefix(upf_path, design_top) && upf_path.size() > design_top.size() + 1) {
        std::string_view stripped = upf_path.substr(design_top.size() + 1);
        if (path_matches_prefix(sc_path, stripped)) return true;
    }
    // Also support top module wrapper named "dut" in sc_main when UPF set_design_top named the module type
    auto dot = sc_path.find('.');
    if (dot != std::string_view::npos) {
        std::string_view after_root = sc_path.substr(dot + 1);
        if (path_matches_prefix(after_root, upf_path)) return true;
        if (!design_top.empty() && path_matches_prefix(upf_path, design_top) && upf_path.size() > design_top.size() + 1) {
            if (path_matches_prefix(after_root, upf_path.substr(design_top.size() + 1))) return true;
        }
    }
    return false;
}

sc_core::sc_object* find_hdl_object_flexible(const std::string& raw_path, const std::string& design_top) {
    if (raw_path.empty()) return nullptr;
    if (auto* o = sc_core::sc_find_object(raw_path.c_str())) return o;

    if (!design_top.empty() && path_matches_prefix(raw_path, design_top) && raw_path.size() > design_top.size() + 1) {
        std::string sub = raw_path.substr(design_top.size() + 1);
        if (auto* o = sc_core::sc_find_object(sub.c_str())) return o;
        for (auto* top : sc_core::sc_get_top_level_objects()) {
            std::string cand = std::string(top->name()) + "." + sub;
            if (auto* o = sc_core::sc_find_object(cand.c_str())) return o;
        }
    }
    for (auto* top : sc_core::sc_get_top_level_objects()) {
        std::string cand = std::string(top->name()) + "." + raw_path;
        if (auto* o = sc_core::sc_find_object(cand.c_str())) return o;
    }
    return nullptr;
}

struct bool_signal_reader {
    sc_core::sc_object*            obj       = nullptr;
    const sc_core::sc_event*       change_ev = nullptr;
    std::function<bool()>          read_fn;

    static bool_signal_reader bind(sc_core::sc_object* o) {
        bool_signal_reader r;
        if (!o) return r;
        r.obj = o;

        sc_core::sc_interface* iface = dynamic_cast<sc_core::sc_interface*>(o);
        if (auto* p = dynamic_cast<sc_core::sc_port_base*>(o)) {
            iface = p->get_interface();
        }
        if (!iface) return r;

        if (auto* b = dynamic_cast<const sc_core::sc_signal_in_if<bool>*>(iface)) {
            r.change_ev = &b->value_changed_event();
            r.read_fn   = [b]() { return b->read(); };
        } else if (auto* l = dynamic_cast<const sc_core::sc_signal_in_if<sc_dt::sc_logic>*>(iface)) {
            r.change_ev = &l->value_changed_event();
            r.read_fn   = [l]() { return l->read() == sc_dt::SC_LOGIC_1; };
        } else if (auto* u1 = dynamic_cast<const sc_core::sc_signal_in_if<sc_dt::sc_uint<1>>*>(iface)) {
            r.change_ev = &u1->value_changed_event();
            r.read_fn   = [u1]() { return u1->read() != 0; };
        } else if (auto* u8 = dynamic_cast<const sc_core::sc_signal_in_if<uint8_t>*>(iface)) {
            r.change_ev = &u8->value_changed_event();
            r.read_fn   = [u8]() { return u8->read() != 0; };
        }
        return r;
    }

    bool valid() const noexcept { return static_cast<bool>(read_fn); }
    bool read() const { return read_fn ? read_fn() : false; }
};

// Recursive-descent boolean expression evaluator for UPF switch -on_state / -off_state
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
        return (it != m_vars.end()) ? it->second : false;
    }
};

class sclp_channel_policy_impl : public sc_core::sc_channel_power_if {
public:
    sc_core::sc_signal_channel* channel       = nullptr;
    sclp_runtime_domain*        owner_domain  = nullptr;
    sclp_runtime_domain*        sink_domain   = nullptr;
    bool                        is_retained   = false;
    bool                        is_boundary   = false;
    bool                        has_iso_rule  = false;
    bool                        no_isolation  = false;
    clamp_value_e               clamp_val     = clamp_value_e::ZERO;
    uint64_t                    obj_hash      = 0;

    bool                        iso_clamping      = false;
    bool                        corrupt_active    = false;
    bool                        restore_one_shot  = false;
    sc_core::sc_power_action    corrupt_act       = sc_core::SC_PWR_CORRUPT_FLIP;
    uint64_t                    current_seed      = 1ULL;

    void refresh_active_flag() {
        set_active(restore_one_shot || iso_clamping || corrupt_active);
    }

    sc_core::sc_power_action evaluate_power_action(
        sc_core::sc_signal_channel* /*channel_p*/,
        sc_dt::uint64&              scramble_seed_out) override
    {
        scramble_seed_out = current_seed;
        if (restore_one_shot) {
            restore_one_shot = false;
            refresh_active_flag();
            return sc_core::SC_PWR_RESTORE_RETAINED;
        }
        if (iso_clamping) {
            switch (clamp_val) {
            case clamp_value_e::ZERO:  return sc_core::SC_PWR_CLAMP_ZERO;
            case clamp_value_e::ONE:   return sc_core::SC_PWR_CLAMP_ONE;
            case clamp_value_e::LATCH: return sc_core::SC_PWR_CLAMP_LATCH;
            }
        }
        if (corrupt_active) {
            return corrupt_act;
        }
        return sc_core::SC_PWR_NORMAL;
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
    struct bound_switch {
        upf_power_switch_def                           def;
        std::vector<std::pair<std::string, bool_signal_reader>> ctrls;
        std::vector<std::pair<sc_core::sc_signal_channel*, std::unique_ptr<sclp_ack_driver_policy>>> acks;
    };

    struct bound_iso {
        upf_isolation_def                     def;
        sclp_runtime_domain*                  dom        = nullptr;
        bool_signal_reader                    ctrl_sig;
        bool                                  last_active = false;
        std::vector<sclp_channel_policy_impl*> policies;
    };

    struct bound_ret {
        upf_retention_def                     def;
        sclp_runtime_domain*                  dom          = nullptr;
        bool_signal_reader                    save_sig;
        bool_signal_reader                    restore_sig;
        bool                                  prev_save    = false;
        bool                                  prev_restore = false;
        bool                                  initialized  = false;
        std::vector<sclp_channel_policy_impl*> policies;
        std::vector<size_t>                   ext_var_indices;
    };

    std::unique_ptr<sc_core::sc_event>                     supply_ev;
    sc_core::sc_process_handle                             eval_proc;
    std::vector<bound_switch>                              switches;
    std::vector<bound_iso>                                 isolations;
    std::vector<bound_ret>                                 retentions;
    std::vector<std::unique_ptr<sclp_channel_policy_impl>> channel_policies;
    std::unordered_map<sc_core::sc_signal_channel*, sclp_channel_policy_impl*> chan_map;
    bool                                                   reentrant_guard = false;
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
    m_net_values[key] = val;

    // Propagate across explicit UPF connect_supply_net links
    for (const auto& conn : m_intent.connections) {
        bool matches_port = false;
        for (const auto& p : conn.port_names) {
            if (p == key || upf_design_intent::normalize_path(p, m_intent.design_top) == key) {
                matches_port = true;
                break;
            }
        }
        if (conn.net_name == key || matches_port) {
            m_net_values[conn.net_name] = val;
            for (const auto& p : conn.port_names) {
                m_net_values[p] = val;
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
    return supply_net_type{supply_state_e::UNDETERMINED, 0};
}

simstate_e sclp_simcontext::get_domain_simstate(std::string_view domain_name) const {
    if (!m_enabled) return simstate_e::NORMAL;
    auto it = m_domains.find(std::string(domain_name));
    if (it != m_domains.end()) return it->second->simstate;
    return simstate_e::NORMAL;
}

std::string sclp_simcontext::get_active_pst_state(std::string_view pst_name) const {
    if (!m_enabled || m_pst_status.empty()) return "DISABLED";
    if (pst_name.empty()) return m_pst_status.begin()->second.active_state;
    auto it = m_pst_status.find(std::string(pst_name));
    return (it != m_pst_status.end()) ? it->second.active_state : "";
}

std::string sclp_simcontext::find_domain_for_path(std::string_view hier_path) const {
    std::string best_dom;
    size_t best_len = 0;

    for (const auto& [dname, ddef] : m_intent.domains) {
        if (ddef.include_scope) {
            const std::string sc = ddef.scope.empty() ? m_intent.design_top : ddef.scope;
            if (sc.empty() || upf_path_matches(hier_path, sc, m_intent.design_top)) {
                const size_t l = std::max<size_t>(1, sc.size());
                if (l >= best_len && best_dom.empty()) {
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

void sclp_simcontext::elaborate_power_intent() {
    m_domains.clear();
    m_pst_status.clear();
    m_impl->switches.clear();
    m_impl->isolations.clear();
    m_impl->retentions.clear();
    m_impl->channel_policies.clear();
    m_impl->chan_map.clear();

    // 1. Seed initial supply states from add_port_state (preserving UPF declaration order)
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
            std::string low = nname;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (low.find("vss") != std::string::npos || low.find("gnd") != std::string::npos) {
                m_net_values[nname] = supply_net_type{supply_state_e::FULL_ON, 0};
            } else {
                m_net_values[nname] = supply_net_type{supply_state_e::FULL_ON, 1'000'000};
            }
        }
    }

    // 2. Build runtime domains & resolve primary power/ground nets from supply sets
    for (const auto& [dname, ddef] : m_intent.domains) {
        auto rdom = std::make_unique<sclp_runtime_domain>();
        rdom->name               = dname;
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

    // 3. Walk SystemC object hierarchy and bind sc_modules, processes, and sc_signal_channels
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
            } else if (dynamic_cast<sc_core::sc_clock*>(obj) != nullptr) {
                // Never corrupt sc_clock generators
            } else if (auto* sig = dynamic_cast<sc_core::sc_signal_channel*>(obj)) {
                if (cur_dom) {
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

    // 4. Detect cross-domain port crossings on sc_modules (for boundary isolation & level-shifter checks)
    std::function<void(sc_core::sc_object*)> walk_ports = [&](sc_core::sc_object* obj) {
        if (!obj) return;
        if (auto* port = dynamic_cast<sc_core::sc_port_base*>(obj)) {
            auto* parent_mod = dynamic_cast<sc_core::sc_module*>(port->get_parent_object());
            auto* sig_chan   = dynamic_cast<sc_core::sc_signal_channel*>(port->get_interface());
            if (parent_mod && sig_chan && dynamic_cast<sc_core::sc_clock*>(sig_chan) == nullptr) {
                auto* port_dom = dynamic_cast<sclp_runtime_domain*>(parent_mod->get_power_domain_policy());
                if (port_dom) {
                    const std::string_view k = port->kind();
                    const bool is_out = (k == "sc_out" || k == "sc_inout");
                    const bool is_in  = (k == "sc_in"  || k == "sc_inout");
                    auto* pol = get_or_create_policy(sig_chan, is_out ? port_dom : nullptr);
                    if (is_out) {
                        pol->owner_domain = port_dom;
                    }
                    if (is_in && pol->owner_domain && pol->owner_domain != port_dom) {
                        pol->sink_domain = port_dom;
                        pol->is_boundary = true;
                    } else if (is_out) {
                        // Also check if signal channel itself lives in a different domain (e.g. top vif)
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

    // 5. Bind power switches, isolation strategies, and retention strategies
    m_impl->supply_ev = std::make_unique<sc_core::sc_event>(
        sc_core::sc_gen_unique_name("__sclp_supply_ev__"));
    std::set<const sc_core::sc_event*> sensitivity_events;
    sensitivity_events.insert(m_impl->supply_ev.get());

    for (const auto& [sw_name, sw_def] : m_intent.power_switches) {
        impl::bound_switch bs;
        bs.def = sw_def;
        for (const auto& [cp_name, cp_path] : sw_def.control_ports) {
            auto r = bool_signal_reader::bind(find_hdl_object_flexible(cp_path, m_intent.design_top));
            if (r.valid() && r.change_ev) sensitivity_events.insert(r.change_ev);
            bs.ctrls.emplace_back(cp_name, std::move(r));
        }
        for (const auto& [ack_name, ack_path] : sw_def.ack_ports) {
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
                    auto drv = std::make_unique<sclp_ack_driver_policy>();
                    ack_sig->set_power_policy(drv.get());
                    bs.acks.emplace_back(ack_sig, std::move(drv));
                }
            }
        }
        m_impl->switches.push_back(std::move(bs));
    }

    for (const auto& [iso_name, iso_def] : m_intent.isolations) {
        auto dit = m_domains.find(iso_def.domain);
        if (dit == m_domains.end()) continue;

        impl::bound_iso bi;
        bi.def      = iso_def;
        bi.dom      = dit->second.get();
        bi.ctrl_sig = bool_signal_reader::bind(find_hdl_object_flexible(iso_def.isolation_signal, m_intent.design_top));
        if (bi.ctrl_sig.valid() && bi.ctrl_sig.change_ev) {
            sensitivity_events.insert(bi.ctrl_sig.change_ev);
        }
        if (!iso_def.no_isolation) {
            bi.dom->has_iso_strategy = true;
        }

        for (auto& pol : m_impl->channel_policies) {
            bool target_match = false;
            if (!iso_def.elements.empty()) {
                for (const auto& el : iso_def.elements) {
                    if (upf_path_matches(pol->channel->name(), el, m_intent.design_top)) {
                        target_match = true;
                        break;
                    }
                }
            } else if (pol->owner_domain == bi.dom && pol->is_boundary) {
                target_match = true;
            }
            for (const auto& ex : iso_def.exclude_elements) {
                if (upf_path_matches(pol->channel->name(), ex, m_intent.design_top)) {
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
        m_impl->isolations.push_back(std::move(bi));
    }

    for (const auto& [ret_name, ret_def] : m_intent.retentions) {
        auto dit = m_domains.find(ret_def.domain);
        if (dit == m_domains.end()) continue;

        impl::bound_ret br;
        br.def         = ret_def;
        br.dom         = dit->second.get();
        br.dom->has_ret_strategy = true;
        br.save_sig    = bool_signal_reader::bind(find_hdl_object_flexible(ret_def.save_signal, m_intent.design_top));
        br.restore_sig = bool_signal_reader::bind(find_hdl_object_flexible(ret_def.restore_signal, m_intent.design_top));
        if (br.save_sig.valid() && br.save_sig.change_ev) sensitivity_events.insert(br.save_sig.change_ev);
        if (br.restore_sig.valid() && br.restore_sig.change_ev) sensitivity_events.insert(br.restore_sig.change_ev);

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

    // 6. Initialize PST descriptors
    for (const auto& [pname, pdef] : m_intent.psts) {
        sclp_pst_status st;
        st.pst_name = pname;
        for (const auto& [row_name, _] : pdef.states) {
            st.legal_state_names.push_back(row_name);
        }
        m_pst_status[pname] = std::move(st);
    }

    // 7. Spawn dynamic kernel evaluation method (runs at time-0 initialization & on supply/ctrl events)
    sc_core::sc_spawn_options opts;
    opts.spawn_method();
    for (const auto* ev : sensitivity_events) {
        opts.set_sensitivity(ev);
    }
    m_impl->eval_proc = sc_core::sc_spawn(
        [this]() { this->evaluate_power_network(); },
        sc_core::sc_gen_unique_name("__sclp_power_eval__"),
        &opts);

    m_elaborated = true;

    // Fire bridge elaboration hooks (UVM RAL auto-discovery, FC4SC SVA & PST covergroups, trace probes)
    for (auto& hook : m_elab_hooks) {
        hook(*this);
    }
}

void sclp_simcontext::evaluate_power_network() {
    if (!m_enabled || m_impl->reentrant_guard) return;
    m_impl->reentrant_guard = true;

    // 1. Evaluate power switches to fixed point
    for (size_t iter = 0; iter < m_impl->switches.size() + 1; ++iter) {
        bool changed = false;
        for (auto& sw : m_impl->switches) {
            std::unordered_map<std::string, bool> vars;
            for (const auto& [cname, creader] : sw.ctrls) {
                vars[cname] = creader.read();
            }
            const supply_net_type in_val = get_supply(sw.def.input_supply_port.second);
            bool sw_on = false;
            if (in_val.state == supply_state_e::FULL_ON) {
                for (const auto& on_st : sw.def.on_states) {
                    switch_expr_parser parser(on_st.boolean_expr, vars);
                    if (parser.eval()) {
                        sw_on = true;
                        break;
                    }
                }
            }
            const supply_net_type next_out = sw_on
                ? supply_net_type{supply_state_e::FULL_ON, in_val.voltage_uv}
                : supply_net_type{supply_state_e::OFF, 0};

            const std::string& out_net = sw.def.output_supply_port.second;
            if (!out_net.empty() && m_net_values[out_net] != next_out) {
                m_net_values[out_net] = next_out;
                // Also record switch/port alias for PSTs referencing switch_name/out_port
                m_net_values[sw.def.name + "/" + sw.def.output_supply_port.first] = next_out;
                changed = true;
            }
            for (auto& [ack_chan, ack_pol] : sw.acks) {
                if (!ack_pol->initialized || ack_pol->ack_high != sw_on) {
                    ack_pol->initialized = true;
                    ack_pol->ack_high    = sw_on;
                    ack_chan->trigger_power_update();
                }
            }
        }
        if (!changed) break;
    }

    // 2. Evaluate isolation controls BEFORE domain collapse so clamp latches capture clean values
    for (auto& bi : m_impl->isolations) {
        if (bi.def.no_isolation) continue;
        bool active = false;
        if (bi.ctrl_sig.valid()) {
            const bool v = bi.ctrl_sig.read();
            active = (bi.def.isolation_sense == signal_sense_e::LOW) ? !v : v;
        }
        // Check isolation supply is ON if specified
        std::string iso_net = bi.def.isolation_power_net;
        if (iso_net.empty() && !bi.def.isolation_supply_set.empty()) {
            auto sit = m_intent.supply_sets.find(bi.def.isolation_supply_set);
            if (sit != m_intent.supply_sets.end()) iso_net = sit->second.power_net;
        }
        if (!iso_net.empty() && get_supply(iso_net).state != supply_state_e::FULL_ON) {
            active = false;
        }

        bi.dom->iso_asserted = active;
        if (active != bi.last_active) {
            bi.last_active = active;
            for (auto* pol : bi.policies) {
                if (active && pol->clamp_val == clamp_value_e::LATCH) {
                    pol->channel->power_capture_isolation_latch();
                }
                pol->iso_clamping = active;
                pol->refresh_active_flag();
                pol->channel->trigger_power_update();
            }
        }
    }

    // 3. Evaluate retention SAVE before domain collapse (so simultaneous save+off edge catches hazard cleanly)
    auto map_corrupt_act = [this]() -> sc_core::sc_power_action {
        switch (m_corrupt_policy) {
        case corrupt_policy_e::FLIP_CURRENT:    return sc_core::SC_PWR_CORRUPT_FLIP;
        case corrupt_policy_e::SEEDED_SCRAMBLE: return sc_core::SC_PWR_CORRUPT_SCRAMBLE;
        case corrupt_policy_e::ALL_ZEROS:       return sc_core::SC_PWR_CORRUPT_ZERO;
        case corrupt_policy_e::ALL_ONES:        return sc_core::SC_PWR_CORRUPT_ONE;
        }
        return sc_core::SC_PWR_CORRUPT_FLIP;
    };

    // Resolve new domain simstates first to detect power state transitions
    std::unordered_map<sclp_runtime_domain*, simstate_e> next_simstates;
    for (auto& [dname, dom] : m_domains) {
        simstate_e next_st = simstate_e::NORMAL;
        if (!dom->primary_power_net.empty()) {
            const auto pwr = get_supply(dom->primary_power_net);
            if (pwr.state != supply_state_e::FULL_ON || pwr.voltage_uv <= 0) {
                next_st = simstate_e::CORRUPT;
            }
        }
        if (!dom->primary_ground_net.empty()) {
            const auto gnd = get_supply(dom->primary_ground_net);
            if (gnd.state != supply_state_e::FULL_ON || gnd.voltage_uv != 0) {
                next_st = simstate_e::CORRUPT;
            }
        }
        next_simstates[dom.get()] = next_st;
    }

    auto trigger_edge = [](bool cur, bool prev, signal_sense_e sense, bool first_sample) -> bool {
        switch (sense) {
        case signal_sense_e::HIGH:
        case signal_sense_e::POSEDGE: return !first_sample && cur && !prev;
        case signal_sense_e::LOW:
        case signal_sense_e::NEGEDGE: return !first_sample && !cur && prev;
        }
        return false;
    };

    for (auto& br : m_impl->retentions) {
        const bool cur_save    = br.save_sig.read();
        const bool cur_restore = br.restore_sig.read();
        const bool save_trig   = br.save_sig.valid() && trigger_edge(cur_save, br.prev_save, br.def.save_sense, !br.initialized);
        const bool rest_trig   = br.restore_sig.valid() && trigger_edge(cur_restore, br.prev_restore, br.def.restore_sense, !br.initialized);
        br.prev_save    = cur_save;
        br.prev_restore = cur_restore;
        br.initialized  = true;

        std::string ret_net = br.def.retention_power_net;
        if (ret_net.empty() && !br.def.retention_supply_set.empty()) {
            auto sit = m_intent.supply_sets.find(br.def.retention_supply_set);
            if (sit != m_intent.supply_sets.end()) ret_net = sit->second.power_net;
        }
        const bool ret_supply_ok = ret_net.empty() || get_supply(ret_net).state == supply_state_e::FULL_ON;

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
                }
                for (size_t idx : br.ext_var_indices) {
                    if (m_ext_vars[idx].save_fn) m_ext_vars[idx].save_fn();
                }
                br.dom->retention_valid = true;
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_SAVE);
            }
        }

        // Invalidate retention shadow if retention supply itself collapses
        if (!ret_supply_ok) {
            br.dom->retention_valid = false;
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
                    pol->corrupt_active   = false;
                    pol->restore_one_shot = true;
                    pol->refresh_active_flag();
                    pol->channel->trigger_power_update();
                }
                for (size_t idx : br.ext_var_indices) {
                    if (m_ext_vars[idx].restore_fn) m_ext_vars[idx].restore_fn();
                }
                for (auto& obs : m_domain_observers) obs(*br.dom, domain_event_e::RETENTION_RESTORE);
            }
        }
    }

    // 4. Apply domain simstate transitions (process gating + channel/flop corruption)
    const sc_core::sc_power_action c_act = map_corrupt_act();
    for (auto& [dname, dom] : m_domains) {
        const simstate_e prev_st = dom->simstate;
        const simstate_e next_st = next_simstates[dom.get()];
        if (prev_st == next_st) continue;

        dom->simstate = next_st;
        if (next_st != simstate_e::NORMAL) {
            ++dom->collapse_epoch;

            // Check missing isolation on collapse!
            if (dom->has_iso_strategy && !dom->iso_asserted) {
                std::string msg = "Domain '" + dname + "' entered CORRUPT while isolation is NOT asserted";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }

            // Gate all static processes inside the collapsed domain
            for (auto& ph : dom->processes) {
                ph.set_power_gated(true);
            }

            // Corrupt all domain channels (unless clamped by active isolation!)
            for (auto& pol : m_impl->channel_policies) {
                if (pol->owner_domain != dom.get()) continue;
                if (pol->is_boundary && pol->sink_domain &&
                    pol->sink_domain->simstate == simstate_e::NORMAL &&
                    !pol->iso_clamping && !pol->no_isolation)
                {
                    std::string msg = "Un-isolated boundary signal '" + std::string(pol->channel->name()) +
                                      "' crossing from CORRUPT domain '" + dname +
                                      "' into active domain '" + pol->sink_domain->name + "'";
                    SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
                }
                pol->corrupt_act    = c_act;
                pol->current_seed   = m_seed ^ pol->obj_hash ^ dom->collapse_epoch;
                pol->corrupt_active = !pol->iso_clamping;
                pol->refresh_active_flag();
                pol->channel->trigger_power_update();
            }

            // Corrupt external/Verilator registered variables in this domain
            for (auto& ev : m_ext_vars) {
                if (find_domain_for_path(ev.hier_path) == dname && ev.corrupt_fn) {
                    ev.corrupt_fn(m_corrupt_policy, m_seed ^ fnv1a_64(ev.hier_path) ^ dom->collapse_epoch);
                }
            }

            for (auto& obs : m_domain_observers) {
                obs(*dom, domain_event_e::ENTER_CORRUPT);
            }
        } else {
            // Wakeup (CORRUPT -> NORMAL): release continuous corruption override (values stay scrambled until reset/restore!)
            for (auto& pol : m_impl->channel_policies) {
                if (pol->owner_domain != dom.get()) continue;
                pol->corrupt_active = false;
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
                const std::string& sup_name = pst_def.supplies[i];
                const std::string& exp_port_state = row_states[i];
                const supply_net_type actual = get_supply(sup_name);

                bool cell_ok = false;
                auto pit = m_intent.supply_ports.find(sup_name);
                if (pit != m_intent.supply_ports.end() && pit->second.states.count(exp_port_state)) {
                    const auto& ps = pit->second.states.at(exp_port_state);
                    if (ps.state == supply_state_e::OFF) {
                        cell_ok = (actual.state == supply_state_e::OFF);
                    } else {
                        cell_ok = (actual.state == supply_state_e::FULL_ON &&
                                   actual.voltage_uv >= ps.min_voltage_uv &&
                                   actual.voltage_uv <= ps.max_voltage_uv);
                    }
                } else {
                    std::string low = exp_port_state;
                    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (low == "off") cell_ok = (actual.state == supply_state_e::OFF);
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

    // 2. Check cross-domain voltage compatibility against set_level_shifter
    for (const auto& pol : m_impl->channel_policies) {
        if (!pol->is_boundary || !pol->owner_domain || !pol->sink_domain) continue;
        if (pol->owner_domain->simstate != simstate_e::NORMAL ||
            pol->sink_domain->simstate != simstate_e::NORMAL) continue;

        const auto v_src = get_supply(pol->owner_domain->primary_power_net).voltage_uv;
        const auto v_dst = get_supply(pol->sink_domain->primary_power_net).voltage_uv;
        const int32_t diff = std::abs(v_src - v_dst);
        if (diff <= 50'000) continue; // within default 50mV tolerance

        bool covered = false;
        for (const auto& [ls_name, ls_def] : m_intent.level_shifters) {
            if (ls_def.domain != pol->owner_domain->name && ls_def.domain != pol->sink_domain->name) continue;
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
            // Zero-overhead fast path: unregister runtime timestep & stop callbacks!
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
        m_stop_hooks.clear(); // ensure UCIS/report hooks run at most once
        break;

    default:
        break;
    }
}

} // namespace sc_lp
