/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_simcontext.cpp -- Singleton lifecycle, CLI/environment option parser,
                         supply/domain queries, and SystemC 3.0 stage-callback
                         dispatcher.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_kernel_internal.h"
#include "sysc_lp/upf/sclp_cpf_parser.h"
#include "sysc_lp/upf/sclp_tcl_loader.h"

#include <cstdlib>
#include <cstring>

namespace sc_lp {

using namespace kernel_detail;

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
    sc_core::sc_stage_callback_if::stage_cb_mask mask =
        sc_core::SC_PRE_TIMESTEP |
        sc_core::SC_PRE_PAUSE |
        sc_core::SC_PRE_STOP |
        sc_core::SC_POST_END_OF_SIMULATION;
    if (!sc_core::sc_get_curr_simcontext()->elaboration_done()) {
        mask |= sc_core::SC_POST_END_OF_ELABORATION;
    }
    sc_core::sc_register_stage_callback(*this, mask);
}

sclp_simcontext::~sclp_simcontext() {
    if (m_alive) *m_alive = false;
    m_enabled    = false;
    m_elaborated = false;
    sc_core::sc_unregister_stage_callback(
        *this,
        sc_core::SC_POST_END_OF_ELABORATION |
        sc_core::SC_PRE_TIMESTEP |
        sc_core::SC_PRE_PAUSE |
        sc_core::SC_PRE_STOP |
        sc_core::SC_POST_END_OF_SIMULATION);
}

void sclp_simcontext::reset() {
    if (m_alive) *m_alive = false;
    m_alive = std::make_shared<bool>(true);
    if (m_impl) {
        for (auto& pol : m_impl->channel_policies) {
            if (pol && pol->channel) {
                pol->channel->set_power_policy(nullptr);
            }
        }
        for (auto& sw : m_impl->switches) {
            for (auto& ba : sw.acks) {
                if (ba.ack_chan) {
                    ba.ack_chan->set_power_policy(nullptr);
                }
            }
        }
    }
    for (auto& [_, dom] : m_domains) {
        if (!dom) continue;
        for (auto* mod : dom->modules) {
            if (mod) mod->set_power_domain_policy(nullptr);
        }
    }

    for (auto& hook : m_persistent_reset_hooks) {
        hook(*this);
    }

    m_intent.clear();
    m_enabled          = false;
    m_elaborated       = false;
    m_external_mode    = false;
    m_stop_hooks_fired = false;
    m_last_lint_count  = 0;
    m_ucis_out.clear();
    m_net_values.clear();
    m_domains.clear();
    m_pst_status.clear();
    m_pst_violations.clear();
    m_state_transitions.clear();
    m_elab_hooks.clear();
    m_domain_observers.clear();
    m_timestep_hooks.clear();
    m_stop_hooks.clear();
    m_ext_vars.clear();
    m_mem_arrays.clear();
    m_impl = std::make_unique<impl>();

    sc_core::sc_stage_callback_if::stage_cb_mask mask =
        sc_core::SC_PRE_TIMESTEP |
        sc_core::SC_PRE_PAUSE |
        sc_core::SC_PRE_STOP |
        sc_core::SC_POST_END_OF_SIMULATION;
    if (!sc_core::sc_get_curr_simcontext()->elaboration_done()) {
        mask |= sc_core::SC_POST_END_OF_ELABORATION;
    }
    sc_core::sc_register_stage_callback(*this, mask);
}

void sclp_simcontext::reset_for_next_sim() {
    reset();
}

void sclp_simcontext::elaborate_external() {
    m_external_mode = true;
    if (!m_enabled || m_intent.empty()) return;
    elaborate_power_intent();
    if (m_lint_mode != lint_mode_e::OFF) {
        run_static_lint(m_lint_mode == lint_mode_e::ERROR);
    }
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

bool sclp_simcontext::load_cpf_file(const std::string& filepath) {
    if (!sclp_cpf_parser::load_file(filepath, m_intent)) {
        return false;
    }
    m_enabled = !m_intent.empty();
    return true;
}

bool sclp_simcontext::load_cpf_string(std::string_view script) {
    if (!sclp_cpf_parser::parse_string(script, m_intent)) {
        return false;
    }
    m_enabled = !m_intent.empty();
    return true;
}

void sclp_simcontext::set_corrupt_policy(corrupt_policy_e pol, uint64_t s) noexcept {
    m_corrupt_policy = pol;
    m_seed           = s;
}

void sclp_simcontext::set_lint_mode(lint_mode_e mode) noexcept {
    m_lint_mode = mode;
}

void sclp_simcontext::set_inrush_limit(size_t max_concurrent, std::string_view supply_net, std::string_view domain) {
    upf_inrush_limit_def lim;
    lim.max_concurrent = max_concurrent;
    lim.supply_net     = std::string(supply_net);
    lim.domain         = std::string(domain);
    m_intent.inrush_limits.push_back(std::move(lim));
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

void sclp_simcontext::add_persistent_elaboration_hook(elab_hook_fn fn) {
    m_persistent_elab_hooks.push_back(std::move(fn));
}

void sclp_simcontext::add_persistent_domain_observer(domain_event_fn fn) {
    m_persistent_domain_observers.push_back(std::move(fn));
}

void sclp_simcontext::add_persistent_pre_timestep_hook(timestep_hook_fn fn) {
    m_persistent_timestep_hooks.push_back(std::move(fn));
}

void sclp_simcontext::add_persistent_pre_stop_hook(timestep_hook_fn fn) {
    m_persistent_stop_hooks.push_back(std::move(fn));
}

void sclp_simcontext::add_persistent_reset_hook(elab_hook_fn fn) {
    m_persistent_reset_hooks.push_back(std::move(fn));
}

void sclp_simcontext::notify_domain_observers(const sclp_runtime_domain& dom, domain_event_e ev) {
    for (auto& obs : m_persistent_domain_observers) {
        obs(dom, ev);
    }
    for (auto& obs : m_domain_observers) {
        obs(dom, ev);
    }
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
    if (const char* env_lint = std::getenv("SYSTEMC_LP_LINT")) {
        const std::string el = str_to_lower(env_lint);
        if (el == "error" || el == "strict") {
            m_lint_mode = lint_mode_e::ERROR;
        } else if (el == "1" || el == "true" || el == "warn" || el == "on") {
            m_lint_mode = lint_mode_e::WARN;
        } else if (el == "0" || el == "false" || el == "off") {
            m_lint_mode = lint_mode_e::OFF;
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
            else if (p == "x" || p == "all_x") m_corrupt_policy = corrupt_policy_e::ALL_X;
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
        } else if (arg == "--lp-lint" || arg == "--sclp-lint") {
            m_lint_mode = lint_mode_e::WARN;
        } else if (arg.rfind("--lp-lint=", 0) == 0 || arg.rfind("--sclp-lint=", 0) == 0) {
            const size_t eq = arg.find('=');
            const std::string lval = str_to_lower(std::string(arg.substr(eq + 1)));
            if (lval == "error" || lval == "strict") {
                m_lint_mode = lint_mode_e::ERROR;
            } else if (lval == "off" || lval == "0" || lval == "false") {
                m_lint_mode = lint_mode_e::OFF;
            } else {
                m_lint_mode = lint_mode_e::WARN;
            }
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
    const std::string key_norm = upf_design_intent::normalize_path(key, m_intent.design_top);
    const supply_net_type val{st, (st == supply_state_e::OFF) ? 0 : voltage_uv};
    m_net_values[key]            = val;
    m_impl->root_net_values[key] = val;
    if (!key_norm.empty() && key_norm != key) {
        m_net_values[key_norm]            = val;
        m_impl->root_net_values[key_norm] = val;
    }

    for (const auto& conn : m_intent.connections) {
        bool matches_port = false;
        for (const auto& p : conn.port_names) {
            const std::string p_norm = upf_design_intent::normalize_path(p, m_intent.design_top);
            if (p == key || p == key_norm || p_norm == key || p_norm == key_norm) {
                matches_port = true;
                break;
            }
        }
        const std::string net_norm = upf_design_intent::normalize_path(conn.net_name, m_intent.design_top);
        if (conn.net_name == key || conn.net_name == key_norm || net_norm == key_norm || matches_port) {
            m_net_values[conn.net_name]            = val;
            m_impl->root_net_values[conn.net_name] = val;
            for (const auto& p : conn.port_names) {
                m_net_values[p]            = val;
                m_impl->root_net_values[p] = val;
            }
        }
    }

    if (m_elaborated) {
        if (sc_core::sc_is_running() && m_impl->supply_ev) {
            m_impl->supply_ev->notify(sc_core::SC_ZERO_TIME);
        } else if (m_external_mode) {
            evaluate_power_network();
        }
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
    if (!pst_name.empty()) {
        auto dit = m_domains.find(std::string(pst_name));
        if (dit != m_domains.end()) return dit->second->active_power_state;
        auto sit = m_impl->active_ss_states.find(std::string(pst_name));
        if (sit != m_impl->active_ss_states.end()) return sit->second;
        auto git = m_impl->active_group_states.find(std::string(pst_name));
        if (git != m_impl->active_group_states.end()) return git->second;
    }
    return "DISABLED";
}

std::string sclp_simcontext::get_active_supply_set_state(std::string_view ss_name) const {
    if (!m_enabled || ss_name.empty()) return {};
    auto sit = m_impl->active_ss_states.find(std::string(ss_name));
    if (sit != m_impl->active_ss_states.end()) return sit->second;
    return {};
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
        if (retention_strategy_matches_path(m_intent, rdef, hier_path)) {
            return true;
        }
    }
    return false;
}

void sclp_simcontext::evaluate_power_network() {
    if (!m_enabled || m_impl->reentrant_guard) return;
    m_impl->reentrant_guard = true;

    m_impl->solve_supply_switches(*this);
    m_impl->evaluate_isolations(*this);

    std::unordered_map<std::string, bool>                logic_vars;
    std::unordered_map<sclp_runtime_domain*, simstate_e> next_simstates;
    m_impl->evaluate_power_states(*this, logic_vars, next_simstates);

    m_impl->evaluate_retentions(*this, logic_vars, next_simstates);
    m_impl->apply_simstate_transitions(*this, next_simstates);
    m_impl->check_boundary_and_srams(*this);

    m_impl->reentrant_guard = false;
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
        if (m_lint_mode != lint_mode_e::OFF) {
            run_static_lint(m_lint_mode == lint_mode_e::ERROR);
        }
        break;

    case sc_core::SC_PRE_TIMESTEP:
        if (!m_enabled) return;
        check_psts_and_shifters();
        for (auto& hook : m_persistent_timestep_hooks) {
            hook(*this);
        }
        for (auto& hook : m_timestep_hooks) {
            hook(*this);
        }
        break;

    case sc_core::SC_PRE_PAUSE:
        // Stepped sc_start(dt) pauses must NOT fire or clear m_stop_hooks.
        break;

    case sc_core::SC_PRE_STOP:
    case sc_core::SC_POST_END_OF_SIMULATION:
        if (!m_enabled) return;
        if (!m_stop_hooks_fired) {
            m_stop_hooks_fired = true;
            for (auto& hook : m_persistent_stop_hooks) {
                hook(*this);
            }
        }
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
