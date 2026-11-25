/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_UPF_IR_H_INCLUDED_
#define SCLP_UPF_IR_H_INCLUDED_

#include "sysc_lp/datatypes/sclp_supply_types.h"
#include "sysc_lp/kernel/sclp_cmnhdr.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sc_lp {

enum class signal_sense_e : uint8_t {
    HIGH    = 0,
    LOW     = 1,
    POSEDGE = 2,
    NEGEDGE = 3
};

enum class corruption_control_e : uint8_t {
    ALL                = 0,
    REGISTER_ONLY      = 1,
    COMBINATIONAL_ONLY = 2,
    NONE               = 3
};

struct upf_port_state_def {
    std::string    name;
    supply_state_e state          = supply_state_e::OFF;
    int32_t        nom_voltage_uv = 0;
    int32_t        min_voltage_uv = 0;
    int32_t        max_voltage_uv = 0;
};

struct upf_supply_port_def {
    std::string                          name; // hierarchical normalized path
    std::string                          scope;
    bool                                 is_output = false;
    std::string                          default_on_state;
    std::map<std::string, upf_port_state_def> states;
};

struct upf_supply_net_def {
    std::string      name;
    std::string      scope;
    supply_resolve_e resolve = supply_resolve_e::UNRESOLVED;
};

struct upf_supply_conn_def {
    std::string              net_name;
    std::vector<std::string> port_names;
};

struct upf_transition_def {
    std::string              name;
    std::vector<std::string> from_states;
    std::vector<std::string> to_states;
    bool                     illegal = false;
};

inline bool upf_state_list_matches(const std::vector<std::string>& list, std::string_view st) noexcept {
    for (const auto& item : list) {
        if (item == "*" || item == st) return true;
    }
    return false;
}

inline bool is_upf_transition_legal(
    const std::vector<upf_transition_def>& rules,
    std::string_view                       from_state,
    std::string_view                       to_state) noexcept
{
    if (from_state.empty() || to_state.empty() || from_state == to_state || rules.empty()) {
        return true;
    }
    bool has_positive_rules = false;
    bool matched_positive   = false;
    for (const auto& r : rules) {
        const bool match = upf_state_list_matches(r.from_states, from_state) &&
                           upf_state_list_matches(r.to_states, to_state);
        if (r.illegal) {
            if (match) return false;
        } else {
            has_positive_rules = true;
            if (match) matched_positive = true;
        }
    }
    return !has_positive_rules || matched_positive;
}

struct upf_power_state_entry {
    std::string name;
    std::string supply_expr;
    std::string logic_expr;
    simstate_e  simstate              = simstate_e::NORMAL;
    bool        has_explicit_simstate = false;
    bool        illegal               = false;
};

struct upf_supply_set_def {
    std::string                                  name;
    std::string                                  scope;
    std::string                                  power_net;
    std::string                                  ground_net;
    std::map<std::string, upf_power_state_entry> states;
    std::vector<upf_transition_def>              transitions;
};

struct upf_power_state_group_def {
    std::string                                  name;
    std::string                                  scope;
    std::map<std::string, upf_power_state_entry> states;
    std::vector<upf_transition_def>              transitions;
};

struct upf_power_domain_def {
    std::string                                  name;
    std::string                                  scope;
    bool                                         include_scope = false;
    std::vector<std::string>                     elements;
    std::string                                  primary_supply_set;
    std::string                                  primary_power_net;
    std::string                                  primary_ground_net;
    std::map<std::string, upf_power_state_entry> states;
    std::vector<upf_transition_def>              transitions;
};

struct upf_switch_on_state {
    std::string state_name;
    std::string input_supply_port;
    std::string boolean_expr;
};

struct upf_switch_off_state {
    std::string state_name;
    std::string boolean_expr;
};

struct upf_power_switch_def {
    std::string                                      name;
    std::string                                      domain;
    std::pair<std::string, std::string>              input_supply_port;   // primary/last {port_name, net_name}
    std::vector<std::pair<std::string, std::string>> input_supply_ports;  // multi-rail {port_name, net_name}
    std::pair<std::string, std::string>              output_supply_port;  // {port_name, net_name}
    std::vector<std::pair<std::string, std::string>> control_ports;       // {port_name, hdl_net_path}
    std::vector<std::pair<std::string, std::string>> ack_ports;           // {port_name, hdl_net_path}
    std::vector<std::pair<std::string, double>>      ack_delays_ns;       // {ack_port_name, delay_ns}
    std::vector<upf_switch_on_state>                 on_states;
    std::vector<upf_switch_on_state>                 on_partial_states;
    std::vector<upf_switch_off_state>                off_states;
    std::vector<upf_switch_off_state>                error_states;
};

struct upf_pst_def {
    std::string                                     name;
    std::string                                     scope;
    std::vector<std::string>                        supplies;
    std::map<std::string, std::vector<std::string>> states; // state_name -> tuple of port state names
    std::vector<upf_transition_def>                 transitions;
};

struct upf_isolation_def {
    std::string              name;
    std::string              domain;
    std::string              isolation_supply_set;
    std::string              isolation_power_net;
    std::string              isolation_ground_net;
    std::string              source_supply_set;
    std::string              sink_supply_set;
    clamp_value_e            clamp_value           = clamp_value_e::ZERO;
    applies_to_e             applies_to            = applies_to_e::OUTPUTS;
    location_e               location              = location_e::SELF;
    bool                     has_explicit_location = false;
    bool                     diff_supply_only      = true;
    bool                     no_isolation          = false;
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
    std::string              isolation_signal;
    signal_sense_e           isolation_sense       = signal_sense_e::HIGH;
};

struct upf_retention_def {
    std::string              name;
    std::string              domain;
    std::string              retention_supply_set;
    std::string              retention_power_net;
    std::string              retention_ground_net;
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
    std::string              save_signal;
    signal_sense_e           save_sense               = signal_sense_e::HIGH;
    std::string              restore_signal;
    signal_sense_e           restore_sense            = signal_sense_e::HIGH;
    std::string              save_condition;
    std::string              restore_condition;
    std::string              retention_condition;
    bool                     use_retention_as_primary = false;
};

struct upf_retention_elements_def {
    std::string              name;
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
};

struct upf_level_shifter_def {
    std::string              name;
    std::string              domain;
    std::string              source_supply_set;
    std::string              sink_supply_set;
    applies_to_e             applies_to   = applies_to_e::BOTH;
    ls_rule_e                rule         = ls_rule_e::BOTH;
    location_e               location     = location_e::AUTOMATIC;
    int32_t                  threshold_uv = 50'000; // 0.05V default
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
};

struct upf_port_attribute_def {
    std::vector<std::string> ports;
    std::vector<std::string> domains;
    std::vector<std::string> elements;
    std::string              model;
    applies_to_e             applies_to      = applies_to_e::BOTH;
    std::string              driver_supply;
    std::string              receiver_supply;
    bool                     has_clamp_value = false;
    clamp_value_e            clamp_value     = clamp_value_e::ZERO;
    bool                     has_is_isolated = false;
    bool                     is_isolated     = false;
};

struct upf_simstate_behavior_def {
    bool                     enable = true;
    std::string              domain;
    std::string              model;
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
};

struct upf_corruption_control_def {
    corruption_control_e     mode = corruption_control_e::ALL;
    std::string              domain;
    std::string              model;
    std::vector<std::string> elements;
    std::vector<std::string> exclude_elements;
};

struct upf_inrush_limit_def {
    std::size_t max_concurrent = 0;
    std::string supply_net;
    std::string domain;
};

class SCLP_API upf_design_intent {
public:
    std::string                                       design_top;
    std::map<std::string, upf_power_domain_def>       domains;
    std::map<std::string, upf_supply_port_def>        supply_ports;
    std::map<std::string, upf_supply_net_def>         supply_nets;
    std::vector<upf_supply_conn_def>                  connections;
    std::map<std::string, upf_supply_set_def>         supply_sets;
    std::map<std::string, upf_power_state_group_def>  power_state_groups;
    std::map<std::string, upf_power_switch_def>       power_switches;
    std::map<std::string, upf_pst_def>                psts;
    std::map<std::string, upf_isolation_def>          isolations;
    std::map<std::string, upf_retention_def>          retentions;
    std::map<std::string, upf_retention_elements_def> retention_element_lists;
    std::map<std::string, upf_level_shifter_def>      level_shifters;
    std::vector<upf_port_attribute_def>               port_attributes;
    std::vector<upf_simstate_behavior_def>            simstate_behaviors;
    std::vector<upf_corruption_control_def>           corruption_controls;
    std::vector<upf_inrush_limit_def>                 inrush_limits;

    void clear();
    bool empty() const noexcept { return domains.empty(); }

    void expand_retention_strategy(
        const upf_retention_def&  rdef,
        std::vector<std::string>& elements_out,
        std::vector<std::string>& exclude_out) const;

    static std::string normalize_path(std::string_view raw, std::string_view scope = "");
    static bool glob_match(std::string_view pattern, std::string_view text) noexcept;
    static std::string strip_bit_slice(std::string_view path, int* msb_out = nullptr, int* lsb_out = nullptr);
};

} // namespace sc_lp

#endif /* SCLP_UPF_IR_H_INCLUDED_ */
