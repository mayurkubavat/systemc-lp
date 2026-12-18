/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_KERNEL_SIMCONTEXT_H_INCLUDED_
#define SCLP_KERNEL_SIMCONTEXT_H_INCLUDED_

#include "sysc_lp/datatypes/sclp_corrupt_policy.h"
#include "sysc_lp/datatypes/sclp_supply_types.h"
#include "sysc_lp/kernel/sclp_cmnhdr.h"
#include "sysc_lp/upf/sclp_upf_ir.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sc_lp {

enum class domain_event_e : uint8_t {
    ENTER_CORRUPT     = 0,
    EXIT_CORRUPT      = 1,
    RETENTION_SAVE    = 2,
    RETENTION_RESTORE = 3,
    RETENTION_HAZARD  = 4
};

enum class lint_mode_e : uint8_t {
    OFF   = 0,
    WARN  = 1,
    ERROR = 2
};

struct external_var_ops {
    std::string                        hier_path;
    bool                               is_sequential = true;
    std::function<bool()>              read_bool_fn;
    std::function<void(bool)>          write_bool_fn;
    std::function<void()>              save_fn;
    std::function<void()>              restore_fn;
    std::function<void(corrupt_policy_e, uint64_t)> corrupt_fn;
    std::function<void(clamp_value_e)> clamp_fn;
    std::function<void()>              release_clamp_fn;
    std::string                        sink_domain;
};

struct memory_array_ops {
    std::string                                     hier_path;
    std::string                                     periphery_domain;
    std::string                                     array_supply_net;
    std::function<void()>                           snapshot_fn;
    std::function<bool(corrupt_policy_e, uint64_t)> check_write_disturb_fn; // returns true if disturbed while periphery OFF
    std::function<void(corrupt_policy_e, uint64_t)> corrupt_array_fn;
};

struct sclp_runtime_domain : public sc_core::sc_domain_policy_if {
    std::string                          name;
    std::string                          primary_supply_set;
    std::string                          primary_power_net;
    std::string                          primary_ground_net;
    std::string                          active_power_state;
    std::string                          prev_active_power_state;
    simstate_e                           simstate                   = simstate_e::NORMAL;
    uint64_t                             collapse_epoch             = 0;
    uint64_t                             jitter_step                = 0;
    bool                                 retention_valid            = false;
    bool                                 awaiting_restore           = false;
    bool                                 restored_ok                = false;
    bool                                 activity_seen              = false;
    bool                                 iso_asserted               = false;
    bool                                 has_iso_strategy           = false;
    bool                                 has_ret_strategy           = false;
    bool                                 simstate_behavior_enabled  = true;
    corruption_control_e                 corrupt_control            = corruption_control_e::ALL;
    std::vector<sc_core::sc_module*>     modules;
    std::vector<sc_core::sc_process_handle> processes;

    const char* domain_name() const override { return name.c_str(); }
    bool is_power_corrupt() const override { return simstate != simstate_e::NORMAL; }
};

struct sclp_pst_status {
    std::string              pst_name;
    std::string              active_state; // empty if illegal!
    std::string              prev_active_state;
    bool                     is_legal = true;
    std::vector<std::string> legal_state_names;
};

enum class pst_violation_kind_e : uint8_t {
    PST_ILLEGAL_TUPLE            = 0,
    PST_ILLEGAL_TRANSITION       = 1,
    SUPPLY_SET_ILLEGAL_STATE     = 2,
    SUPPLY_SET_ILLEGAL_TRANSITION = 3,
    DOMAIN_ILLEGAL_STATE         = 4,
    DOMAIN_ILLEGAL_TRANSITION    = 5,
    GROUP_ILLEGAL_STATE          = 6,
    GROUP_ILLEGAL_TRANSITION     = 7
};

struct sclp_pst_violation {
    sc_core::sc_time     timestamp;
    pst_violation_kind_e kind = pst_violation_kind_e::PST_ILLEGAL_TUPLE;
    std::string          target_name;
    std::string          from_state;
    std::string          to_state;
    std::string          detail;
};

struct sclp_state_transition {
    sc_core::sc_time timestamp;
    std::string      target_name;
    std::string      from_state;
    std::string      to_state;
    bool             legal = true;
};

class SCLP_API sclp_simcontext : public sc_core::sc_stage_callback_if {
public:
    using elab_hook_fn      = std::function<void(sclp_simcontext&)>;
    using domain_event_fn   = std::function<void(const sclp_runtime_domain&, domain_event_e)>;
    using timestep_hook_fn  = std::function<void(sclp_simcontext&)>;

    static sclp_simcontext& instance();

    sclp_simcontext();
    ~sclp_simcontext() override;

    // Intent & configuration
    bool load_upf_file(const std::string& filepath);
    bool load_upf_string(std::string_view script);
    bool load_cpf_file(const std::string& filepath);
    bool load_cpf_string(std::string_view script);
    void reset();
    void set_external_mode(bool enable) noexcept { m_external_mode = enable; }
    bool is_external_mode() const noexcept { return m_external_mode; }
    void elaborate_external();
    bool is_enabled() const noexcept { return m_enabled; }
    const upf_design_intent& intent() const noexcept { return m_intent; }

    void set_corrupt_policy(corrupt_policy_e pol, uint64_t seed = 1ULL) noexcept;
    corrupt_policy_e corrupt_policy() const noexcept { return m_corrupt_policy; }
    uint64_t seed() const noexcept { return m_seed; }
    void set_ucis_output_path(std::string path) { m_ucis_out = std::move(path); }
    const std::string& ucis_output_path() const noexcept { return m_ucis_out; }

    void set_lint_mode(lint_mode_e mode) noexcept;
    lint_mode_e lint_mode() const noexcept { return m_lint_mode; }
    size_t run_static_lint(bool promote_to_error = false);
    size_t last_lint_count() const noexcept { return m_last_lint_count; }
    void set_inrush_limit(size_t max_concurrent, std::string_view supply_net = "", std::string_view domain = "");

    // Supply control & queries
    bool set_supply(std::string_view net_or_port, supply_state_e st, int32_t voltage_uv);
    supply_net_type get_supply(std::string_view net_or_port) const;
    simstate_e get_domain_simstate(std::string_view domain_name) const;
    std::string get_active_pst_state(std::string_view pst_name = "") const;

    // Runtime inspection for bridges & tracing
    const std::map<std::string, supply_net_type>& supply_values() const noexcept { return m_net_values; }
    const std::map<std::string, std::unique_ptr<sclp_runtime_domain>>& runtime_domains() const noexcept {
        return m_domains;
    }
    const std::map<std::string, sclp_pst_status>& pst_statuses() const noexcept { return m_pst_status; }
    const std::vector<sclp_pst_violation>& pst_violations() const noexcept { return m_pst_violations; }
    const std::vector<sclp_state_transition>& state_transitions() const noexcept { return m_state_transitions; }
    std::string get_active_supply_set_state(std::string_view ss_name) const;
    bool is_element_retained(std::string_view hier_path, std::string* domain_out = nullptr) const;
    std::string find_domain_for_path(std::string_view hier_path) const;

    // Zero-coupling bridge registration hooks (per-sim hooks cleared by reset())
    void add_elaboration_hook(elab_hook_fn fn);
    void add_domain_observer(domain_event_fn fn);
    void add_pre_timestep_hook(timestep_hook_fn fn);
    void add_pre_stop_hook(timestep_hook_fn fn);

    // Persistent bridge registration hooks (preserved across reset())
    void add_persistent_elaboration_hook(elab_hook_fn fn);
    void add_persistent_domain_observer(domain_event_fn fn);
    void add_persistent_pre_timestep_hook(timestep_hook_fn fn);
    void add_persistent_pre_stop_hook(timestep_hook_fn fn);
    void add_persistent_reset_hook(elab_hook_fn fn);

    void register_external_var(external_var_ops ops);
    void register_memory_array(memory_array_ops ops);

    const std::vector<external_var_ops>& external_vars() const noexcept { return m_ext_vars; }
    const std::vector<memory_array_ops>& memory_arrays() const noexcept { return m_mem_arrays; }

    // Stage callback entry point
    void stage_callback(const sc_core::sc_stage& stage) override;

    // Evaluation pass invoked on supply or control-signal activity
    void evaluate_power_network();

private:
    struct impl;
    std::unique_ptr<impl> m_impl;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);

    upf_design_intent                                           m_intent;
    bool                                                        m_enabled         = false;
    bool                                                        m_elaborated      = false;
    bool                                                        m_external_mode   = false;
    corrupt_policy_e                                            m_corrupt_policy  = corrupt_policy_e::FLIP_CURRENT;
    uint64_t                                                    m_seed            = 1ULL;
    lint_mode_e                                                 m_lint_mode       = lint_mode_e::OFF;
    size_t                                                      m_last_lint_count = 0;
    std::string                                                 m_ucis_out;

    std::map<std::string, supply_net_type>                      m_net_values;
    std::map<std::string, std::unique_ptr<sclp_runtime_domain>> m_domains;
    std::map<std::string, sclp_pst_status>                      m_pst_status;
    std::vector<sclp_pst_violation>                             m_pst_violations;
    std::vector<sclp_state_transition>                          m_state_transitions;

    std::vector<elab_hook_fn>                                   m_elab_hooks;
    std::vector<domain_event_fn>                                m_domain_observers;
    std::vector<timestep_hook_fn>                               m_timestep_hooks;
    std::vector<timestep_hook_fn>                               m_stop_hooks;
    std::vector<elab_hook_fn>                                   m_persistent_elab_hooks;
    std::vector<domain_event_fn>                                m_persistent_domain_observers;
    std::vector<timestep_hook_fn>                               m_persistent_timestep_hooks;
    std::vector<timestep_hook_fn>                               m_persistent_stop_hooks;
    std::vector<elab_hook_fn>                                   m_persistent_reset_hooks;
    bool                                                        m_stop_hooks_fired = false;
    std::vector<external_var_ops>                               m_ext_vars;
    std::vector<memory_array_ops>                               m_mem_arrays;

    void notify_domain_observers(const sclp_runtime_domain& dom, domain_event_e ev);
    void parse_cli_options();
    void elaborate_power_intent();
    void check_psts_and_shifters();
    void reset_for_next_sim();
};

} // namespace sc_lp

#endif /* SCLP_KERNEL_SIMCONTEXT_H_INCLUDED_ */
