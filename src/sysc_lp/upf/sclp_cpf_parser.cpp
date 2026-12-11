/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_cpf_parser.cpp -- Si2 CPF 2.0 Tcl parser and semantic lowering into
                         `sc_lp::upf_design_intent` so CPF 2.0 and UPF 3.1
                         power intent execute identically on the runtime
                         kernel (`sclp_simcontext`).

 *****************************************************************************/

#include "sysc_lp/upf/sclp_cpf_parser.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#include <systemc>

#ifdef SCLP_ENABLE_TCL_BACKEND
#ifndef USE_INTERP_ERRORLINE
#define USE_INTERP_ERRORLINE 1
#endif
#include <tcl.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace sc_lp {

#ifdef SCLP_ENABLE_TCL_BACKEND

namespace {

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim_ws(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

std::vector<std::string> split_tcl_list(Tcl_Interp* interp, Tcl_Obj* obj) {
    std::vector<std::string> res;
    int count = 0;
    Tcl_Obj** elems = nullptr;
    if (Tcl_ListObjGetElements(interp, obj, &count, &elems) == TCL_OK) {
        res.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            res.emplace_back(Tcl_GetString(elems[i]));
        }
    } else {
        res.emplace_back(Tcl_GetString(obj));
    }
    return res;
}

bool parse_double_strict(const std::string& raw, double& out) {
    if (raw.empty()) return false;
    char* end = nullptr;
    out = std::strtod(raw.c_str(), &end);
    if (!end || end == raw.c_str()) return false;
    while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end))) ++end;
    return *end == '\0';
}

double parse_delay_ns(const std::string& raw) {
    char* end = nullptr;
    const double val = std::strtod(raw.c_str(), &end);
    if (!end) return val;
    std::string unit = to_lower(trim_ws(end));
    if (unit == "ps") return val * 1e-3;
    if (unit == "us") return val * 1e3;
    if (unit == "ms") return val * 1e6;
    if (unit == "s")  return val * 1e9;
    return val;
}

bool parse_cpf_clamp(const std::string& raw, clamp_value_e& out) {
    const std::string l = to_lower(raw);
    if (l == "low" || l == "0" || l == "zero") {
        out = clamp_value_e::ZERO;
        return true;
    }
    if (l == "high" || l == "1" || l == "one") {
        out = clamp_value_e::ONE;
        return true;
    }
    if (l == "hold" || l == "latch") {
        out = clamp_value_e::LATCH;
        return true;
    }
    if (l == "tristate" || l == "z" || l == "high_z") {
        out = clamp_value_e::HIGH_Z;
        return true;
    }
    return false;
}

bool parse_cpf_location(const std::string& raw, location_e& out) {
    const std::string l = to_lower(raw);
    if (l == "from" || l == "self") {
        out = location_e::SELF;
        return true;
    }
    if (l == "to" || l == "fanout") {
        out = location_e::FANOUT;
        return true;
    }
    if (l == "parent") {
        out = location_e::PARENT;
        return true;
    }
    if (l == "automatic" || l == "auto") {
        out = location_e::AUTOMATIC;
        return true;
    }
    return false;
}

bool parse_cpf_ls_rule(const std::string& raw, ls_rule_e& out) {
    const std::string l = to_lower(raw);
    if (l == "low_to_high") {
        out = ls_rule_e::LOW_TO_HIGH;
        return true;
    }
    if (l == "high_to_low") {
        out = ls_rule_e::HIGH_TO_LOW;
        return true;
    }
    if (l == "both") {
        out = ls_rule_e::BOTH;
        return true;
    }
    return false;
}

std::string strip_matching_parens(std::string s) {
    s = trim_ws(s);
    while (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
        int depth = 0;
        bool wraps_all = true;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '(') ++depth;
            else if (s[i] == ')') --depth;
            if (depth == 0 && i + 1 < s.size()) {
                wraps_all = false;
                break;
            }
        }
        if (!wraps_all) break;
        s = trim_ws(s.substr(1, s.size() - 2));
    }
    return s;
}

std::string parse_cpf_unary_signal(std::string_view raw, std::string_view scope, bool& inverted_out) {
    inverted_out = false;
    std::string s = strip_matching_parens(std::string(raw));
    while (!s.empty() && (s.front() == '!' || s.front() == '~')) {
        inverted_out = !inverted_out;
        s = strip_matching_parens(s.substr(1));
    }
    return upf_design_intent::normalize_path(s, scope);
}

// Rewrites a CPF boolean expression (e.g. "!u_pmu/pwr_en_q") into clean switch
// control aliases (c0, c1, ...) and populates `control_ports`.
std::string rewrite_cpf_bool_expr(
    std::string_view                                  expr,
    std::string_view                                  scope,
    std::vector<std::pair<std::string, std::string>>& control_ports_out)
{
    std::map<std::string, std::string> alias_map;
    std::string out;
    out.reserve(expr.size() + 16);

    size_t i = 0;
    while (i < expr.size()) {
        const unsigned char ch = static_cast<unsigned char>(expr[i]);
        if (std::isalpha(ch) || ch == '_' || ch == '/') {
            const size_t start = i;
            while (i < expr.size()) {
                const unsigned char c2 = static_cast<unsigned char>(expr[i]);
                if (std::isalnum(c2) || c2 == '_' || c2 == '.' || c2 == '/' || c2 == '[' || c2 == ']') {
                    ++i;
                } else {
                    break;
                }
            }
            const std::string tok(expr.substr(start, i - start));
            const std::string low = to_lower(tok);
            if (low == "true" || low == "false") {
                out += tok;
            } else {
                const std::string norm = upf_design_intent::normalize_path(tok, scope);
                auto it = alias_map.find(norm);
                if (it == alias_map.end()) {
                    const std::string alias = "c" + std::to_string(control_ports_out.size());
                    alias_map[norm] = alias;
                    control_ports_out.emplace_back(alias, norm);
                    out += alias;
                } else {
                    out += it->second;
                }
            }
        } else {
            out.push_back(expr[i]);
            ++i;
        }
    }
    return out;
}

struct cpf_nominal_condition {
    std::string    name;
    double         voltage_v        = 0.0;
    double         ground_voltage_v = 0.0;
    supply_state_e state            = supply_state_e::FULL_ON;
};

struct cpf_power_domain {
    std::string              name;
    std::string              scope;
    bool                     is_default = false;
    std::vector<std::string> instances;
    std::vector<std::string> boundary_ports;
    std::string              shutoff_condition;
    std::string              primary_power_net;
    std::string              primary_ground_net;
    std::string              internal_power_net;
    std::string              external_power_net;
    std::string              ack_signal;
    double                   ack_delay_ns = 0.0;
    std::vector<std::string> base_domains;
};

struct cpf_power_mode {
    std::string                        name;
    bool                               is_default = false;
    std::map<std::string, std::string> domain_conditions; // domain_name -> nominal_condition_name
};

struct cpf_isolation_rule {
    std::string              name;
    std::string              scope;
    std::vector<std::string> from_domains;
    std::vector<std::string> to_domains;
    std::vector<std::string> pins;
    std::vector<std::string> exclude_pins;
    std::string              isolation_condition;
    clamp_value_e            clamp_value           = clamp_value_e::ZERO;
    location_e               location              = location_e::SELF;
    bool                     has_explicit_location = false;
    std::string              secondary_domain;
};

struct cpf_retention_rule {
    std::string              name;
    std::string              scope;
    std::string              domain;
    std::string              secondary_domain;
    std::vector<std::string> instances;
    std::vector<std::string> exclude_instances;
    std::string              save_signal;
    signal_sense_e           save_sense    = signal_sense_e::POSEDGE;
    std::string              restore_signal;
    signal_sense_e           restore_sense = signal_sense_e::POSEDGE;
    std::string              save_condition;
    std::string              restore_condition;
    std::string              retention_condition;
};

struct cpf_level_shifter_rule {
    std::string              name;
    std::string              scope;
    std::vector<std::string> from_domains;
    std::vector<std::string> to_domains;
    std::vector<std::string> pins;
    std::vector<std::string> exclude_pins;
    ls_rule_e                rule         = ls_rule_e::BOTH;
    location_e               location     = location_e::AUTOMATIC;
    int32_t                  threshold_uv = 50'000;
};

struct cpf_model {
    std::string                                    version = "2.0";
    std::string                                    design_top;
    std::string                                    current_scope;
    bool                                           in_design = false;
    std::filesystem::path                          base_dir;
    std::map<std::string, cpf_nominal_condition>   nominal_conditions;
    std::vector<std::string>                       domain_order;
    std::map<std::string, cpf_power_domain>        domains;
    std::vector<std::string>                       mode_order;
    std::map<std::string, cpf_power_mode>          power_modes;
    std::vector<std::string>                       iso_order;
    std::map<std::string, cpf_isolation_rule>      iso_rules;
    std::vector<std::string>                       ret_order;
    std::map<std::string, cpf_retention_rule>      ret_rules;
    std::vector<std::string>                       ls_order;
    std::map<std::string, cpf_level_shifter_rule>  ls_rules;
    std::map<std::string, std::string>             switch_rule_to_domain;
};

int cmd_set_cpf_version(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_cpf_version requires version string"), TCL_STATIC);
        return TCL_ERROR;
    }
    m->version = Tcl_GetString(objv[1]);
    return TCL_OK;
}

int cmd_set_hierarchy_separator(ClientData, Tcl_Interp*, int, Tcl_Obj* const[]) {
    return TCL_OK;
}

int cmd_set_design(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_design requires design_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    m->design_top    = upf_design_intent::normalize_path(Tcl_GetString(objv[1]));
    m->current_scope = m->design_top;
    m->in_design     = true;
    return TCL_OK;
}

int cmd_end_design(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    if (objc >= 2) {
        const std::string arg = upf_design_intent::normalize_path(Tcl_GetString(objv[1]));
        if (!m->design_top.empty() && arg != m->design_top) {
            std::string msg = "end_design '" + arg + "' does not match set_design '" + m->design_top + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }
    m->in_design = false;
    return TCL_OK;
}

int cmd_set_instance(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    if (objc < 2) {
        m->current_scope = m->design_top;
        return TCL_OK;
    }
    std::string inst = Tcl_GetString(objv[1]);
    if (inst == "." || inst == "/") {
        m->current_scope = m->design_top;
    } else {
        m->current_scope = upf_design_intent::normalize_path(inst, m->design_top);
    }
    return TCL_OK;
}

int cmd_include(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("include requires filename"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::filesystem::path target = Tcl_GetString(objv[1]);
    if (target.is_relative() && !m->base_dir.empty()) {
        target = m->base_dir / target;
    }
    const auto saved_dir = m->base_dir;
    m->base_dir = target.parent_path();
    const int rc = Tcl_EvalFile(interp, target.string().c_str());
    m->base_dir = saved_dir;
    return rc;
}

int cmd_create_nominal_condition(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_nominal_condition nc;
    bool has_name    = false;
    bool has_voltage = false;
    bool has_state   = false;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            nc.name  = Tcl_GetString(objv[++i]);
            has_name = true;
        } else if (opt == "-voltage" && i + 1 < objc) {
            auto vals = split_tcl_list(interp, objv[++i]);
            if (vals.empty() || !parse_double_strict(vals[0], nc.voltage_v)) {
                std::string msg = "create_nominal_condition: invalid -voltage value";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
            if (vals.size() >= 2) {
                parse_double_strict(vals[1], nc.ground_voltage_v);
            }
            has_voltage = true;
        } else if (opt == "-ground_voltage" && i + 1 < objc) {
            if (!parse_double_strict(Tcl_GetString(objv[++i]), nc.ground_voltage_v)) {
                Tcl_SetResult(interp, const_cast<char*>("create_nominal_condition: invalid -ground_voltage"), TCL_STATIC);
                return TCL_ERROR;
            }
        } else if (opt == "-state" && i + 1 < objc) {
            const std::string st = to_lower(Tcl_GetString(objv[++i]));
            has_state = true;
            if (st == "off") {
                nc.state = supply_state_e::OFF;
            } else if (st == "standby" || st == "partial" || st == "partial_on") {
                nc.state = supply_state_e::PARTIAL_ON;
            } else if (st == "on" || st == "full_on") {
                nc.state = supply_state_e::FULL_ON;
            } else {
                std::string msg = "create_nominal_condition: invalid -state '" + st + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
        } else if ((opt == "-pmos_bias_voltage" || opt == "-nmos_bias_voltage") && i + 1 < objc) {
            ++i;
        }
    }

    if (!has_name || nc.name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_nominal_condition requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    if (!has_voltage && !(has_state && nc.state == supply_state_e::OFF)) {
        std::string msg = "create_nominal_condition '" + nc.name + "' requires -voltage";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    if (!has_state) {
        nc.state = (nc.voltage_v <= 0.0) ? supply_state_e::OFF : supply_state_e::FULL_ON;
    }
    m->nominal_conditions[nc.name] = std::move(nc);
    return TCL_OK;
}

int cmd_create_power_domain(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_power_domain dom;
    dom.scope = m->current_scope;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            dom.name = Tcl_GetString(objv[++i]);
        } else if (opt == "-default") {
            dom.is_default = true;
        } else if (opt == "-instances" && i + 1 < objc) {
            for (const auto& inst : split_tcl_list(interp, objv[++i])) {
                dom.instances.push_back(upf_design_intent::normalize_path(inst, m->current_scope));
            }
        } else if (opt == "-boundary_ports" && i + 1 < objc) {
            for (const auto& bp : split_tcl_list(interp, objv[++i])) {
                dom.boundary_ports.push_back(upf_design_intent::normalize_path(bp, m->current_scope));
            }
        } else if (opt == "-shutoff_condition" && i + 1 < objc) {
            dom.shutoff_condition = trim_ws(Tcl_GetString(objv[++i]));
        } else if (opt == "-base_domains" && i + 1 < objc) {
            dom.base_domains = split_tcl_list(interp, objv[++i]);
        } else if ((opt == "-active_state_conditions" || opt == "-secondary_domains") && i + 1 < objc) {
            ++i;
        }
    }

    if (dom.name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_power_domain requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    if (!m->domains.count(dom.name)) {
        m->domain_order.push_back(dom.name);
    }
    m->domains[dom.name] = std::move(dom);
    return TCL_OK;
}

int cmd_update_power_domain(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::string dom_name;
    std::string pwr_net;
    std::string gnd_net;
    std::string int_pwr_net;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            dom_name = Tcl_GetString(objv[++i]);
        } else if (opt == "-primary_power_net" && i + 1 < objc) {
            pwr_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-primary_ground_net" && i + 1 < objc) {
            gnd_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-internal_power_net" && i + 1 < objc) {
            int_pwr_net = Tcl_GetString(objv[++i]);
        } else if ((opt == "-equivalent_power_nets" || opt == "-equivalent_ground_nets" ||
                    opt == "-pmos_bias_net" || opt == "-nmos_bias_net" ||
                    opt == "-transition_slope" || opt == "-rail_connection") &&
                   i + 1 < objc)
        {
            ++i;
        }
    }

    if (dom_name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("update_power_domain requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    auto it = m->domains.find(dom_name);
    if (it == m->domains.end()) {
        std::string msg = "update_power_domain references undefined power domain '" + dom_name + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    if (!pwr_net.empty()) it->second.primary_power_net = pwr_net;
    if (!gnd_net.empty()) it->second.primary_ground_net = gnd_net;
    if (!int_pwr_net.empty()) it->second.internal_power_net = int_pwr_net;
    return TCL_OK;
}

int cmd_create_power_mode(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_power_mode pm;
    std::vector<std::string> cond_toks;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            pm.name = Tcl_GetString(objv[++i]);
        } else if (opt == "-default") {
            pm.is_default = true;
        } else if (opt == "-domain_conditions" && i + 1 < objc) {
            cond_toks = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-update") {
            // accepted
        }
    }

    if (pm.name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_power_mode requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    if (cond_toks.empty()) {
        std::string msg = "create_power_mode '" + pm.name + "' requires non-empty -domain_conditions";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }

    for (const auto& entry : cond_toks) {
        const size_t at = entry.find('@');
        if (at == std::string::npos || at == 0 || at + 1 >= entry.size()) {
            std::string msg = "create_power_mode '" + pm.name +
                              "': invalid domain_condition '" + entry + "' (expected <domain>@<condition>)";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        const std::string dname = entry.substr(0, at);
        const std::string cname = entry.substr(at + 1);
        if (!m->domains.count(dname)) {
            std::string msg = "create_power_mode '" + pm.name +
                              "' references undefined power domain '" + dname + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        if (!m->nominal_conditions.count(cname)) {
            std::string msg = "create_power_mode '" + pm.name +
                              "' references undefined nominal condition '" + cname + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        pm.domain_conditions[dname] = cname;
    }

    if (!m->power_modes.count(pm.name)) {
        m->mode_order.push_back(pm.name);
    }
    m->power_modes[pm.name] = std::move(pm);
    return TCL_OK;
}

int cmd_create_isolation_rule(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_isolation_rule rule;
    rule.scope = m->current_scope;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            rule.name = Tcl_GetString(objv[++i]);
        } else if (opt == "-from" && i + 1 < objc) {
            rule.from_domains = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-to" && i + 1 < objc) {
            rule.to_domains = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-pins" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                rule.pins.push_back(upf_design_intent::normalize_path(p, m->current_scope));
            }
        } else if (opt == "-exclude" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                rule.exclude_pins.push_back(upf_design_intent::normalize_path(p, m->current_scope));
            }
        } else if (opt == "-isolation_condition" && i + 1 < objc) {
            rule.isolation_condition = trim_ws(Tcl_GetString(objv[++i]));
        } else if (opt == "-isolation_output" && i + 1 < objc) {
            const std::string val = Tcl_GetString(objv[++i]);
            if (!parse_cpf_clamp(val, rule.clamp_value)) {
                std::string msg = "create_isolation_rule: unsupported -isolation_output '" + val + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
        } else if (opt == "-secondary_domain" && i + 1 < objc) {
            rule.secondary_domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-isolation_target" && i + 1 < objc) {
            ++i;
        }
    }

    if (rule.name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_isolation_rule requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    for (const auto& d : rule.from_domains) {
        if (!m->domains.count(d)) {
            std::string msg = "create_isolation_rule '" + rule.name + "' references undefined -from domain '" + d + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }
    for (const auto& d : rule.to_domains) {
        if (!m->domains.count(d)) {
            std::string msg = "create_isolation_rule '" + rule.name + "' references undefined -to domain '" + d + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }
    if (!rule.secondary_domain.empty() && !m->domains.count(rule.secondary_domain)) {
        std::string msg = "create_isolation_rule '" + rule.name +
                          "' references undefined -secondary_domain '" + rule.secondary_domain + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }

    if (!m->iso_rules.count(rule.name)) {
        m->iso_order.push_back(rule.name);
    }
    m->iso_rules[rule.name] = std::move(rule);
    return TCL_OK;
}

int cmd_update_isolation_rules(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::vector<std::string> names;
    bool has_loc = false;
    location_e loc = location_e::SELF;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-names" && i + 1 < objc) {
            names = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-location" && i + 1 < objc) {
            const std::string val = Tcl_GetString(objv[++i]);
            if (!parse_cpf_location(val, loc)) {
                std::string msg = "update_isolation_rules: invalid -location '" + val + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
            has_loc = true;
        } else if ((opt == "-cells" || opt == "-prefix" || opt == "-within_hierarchy") && i + 1 < objc) {
            ++i;
        } else if (opt == "-open_source_pins_only") {
            // accepted
        }
    }

    if (names.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("update_isolation_rules requires -names"), TCL_STATIC);
        return TCL_ERROR;
    }
    for (const auto& rname : names) {
        auto it = m->iso_rules.find(rname);
        if (it == m->iso_rules.end()) {
            std::string msg = "update_isolation_rules references undefined isolation rule '" + rname + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        if (has_loc) {
            it->second.location              = loc;
            it->second.has_explicit_location = true;
        }
    }
    return TCL_OK;
}

int cmd_create_state_retention_rule(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_retention_rule rule;
    rule.scope = m->current_scope;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            rule.name = Tcl_GetString(objv[++i]);
        } else if (opt == "-domain" && i + 1 < objc) {
            rule.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-secondary_domain" && i + 1 < objc) {
            rule.secondary_domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-instances" && i + 1 < objc) {
            for (const auto& inst : split_tcl_list(interp, objv[++i])) {
                rule.instances.push_back(upf_design_intent::normalize_path(inst, m->current_scope));
            }
        } else if (opt == "-exclude" && i + 1 < objc) {
            for (const auto& inst : split_tcl_list(interp, objv[++i])) {
                rule.exclude_instances.push_back(upf_design_intent::normalize_path(inst, m->current_scope));
            }
        } else if (opt == "-save_edge" && i + 1 < objc) {
            bool inv = false;
            rule.save_signal = parse_cpf_unary_signal(Tcl_GetString(objv[++i]), m->current_scope, inv);
            rule.save_sense  = inv ? signal_sense_e::NEGEDGE : signal_sense_e::POSEDGE;
        } else if (opt == "-restore_edge" && i + 1 < objc) {
            bool inv = false;
            rule.restore_signal = parse_cpf_unary_signal(Tcl_GetString(objv[++i]), m->current_scope, inv);
            rule.restore_sense  = inv ? signal_sense_e::NEGEDGE : signal_sense_e::POSEDGE;
        } else if (opt == "-save_level" && i + 1 < objc) {
            bool inv = false;
            rule.save_signal = parse_cpf_unary_signal(Tcl_GetString(objv[++i]), m->current_scope, inv);
            rule.save_sense  = inv ? signal_sense_e::LOW : signal_sense_e::HIGH;
        } else if (opt == "-restore_level" && i + 1 < objc) {
            bool inv = false;
            rule.restore_signal = parse_cpf_unary_signal(Tcl_GetString(objv[++i]), m->current_scope, inv);
            rule.restore_sense  = inv ? signal_sense_e::LOW : signal_sense_e::HIGH;
        } else if (opt == "-save_precondition" && i + 1 < objc) {
            rule.save_condition = trim_ws(Tcl_GetString(objv[++i]));
        } else if (opt == "-restore_precondition" && i + 1 < objc) {
            rule.restore_condition = trim_ws(Tcl_GetString(objv[++i]));
        } else if (opt == "-retention_condition" && i + 1 < objc) {
            rule.retention_condition = trim_ws(Tcl_GetString(objv[++i]));
        } else if (opt == "-target_type" && i + 1 < objc) {
            ++i;
        }
    }

    if (rule.name.empty() || rule.domain.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_state_retention_rule requires -name and -domain"), TCL_STATIC);
        return TCL_ERROR;
    }
    if (!m->domains.count(rule.domain)) {
        std::string msg = "create_state_retention_rule '" + rule.name +
                          "' references undefined domain '" + rule.domain + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    if (!rule.secondary_domain.empty() && !m->domains.count(rule.secondary_domain)) {
        std::string msg = "create_state_retention_rule '" + rule.name +
                          "' references undefined -secondary_domain '" + rule.secondary_domain + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }

    if (!m->ret_rules.count(rule.name)) {
        m->ret_order.push_back(rule.name);
    }
    m->ret_rules[rule.name] = std::move(rule);
    return TCL_OK;
}

int cmd_update_state_retention_rules(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::vector<std::string> names;
    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-names" && i + 1 < objc) {
            names = split_tcl_list(interp, objv[++i]);
        } else if ((opt == "-cells" || opt == "-cell_type" || opt == "-library_set" || opt == "-set_reset_control") &&
                   i + 1 < objc)
        {
            ++i;
        }
    }
    for (const auto& rname : names) {
        if (!m->ret_rules.count(rname)) {
            std::string msg = "update_state_retention_rules references undefined retention rule '" + rname + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }
    return TCL_OK;
}

int cmd_create_level_shifter_rule(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    cpf_level_shifter_rule rule;
    rule.scope = m->current_scope;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) {
            rule.name = Tcl_GetString(objv[++i]);
        } else if (opt == "-from" && i + 1 < objc) {
            rule.from_domains = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-to" && i + 1 < objc) {
            rule.to_domains = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-pins" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                rule.pins.push_back(upf_design_intent::normalize_path(p, m->current_scope));
            }
        } else if (opt == "-exclude" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                rule.exclude_pins.push_back(upf_design_intent::normalize_path(p, m->current_scope));
            }
        } else if (opt == "-rule" && i + 1 < objc) {
            const std::string val = Tcl_GetString(objv[++i]);
            if (!parse_cpf_ls_rule(val, rule.rule)) {
                std::string msg = "create_level_shifter_rule: invalid -rule '" + val + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
        } else if (opt == "-threshold" && i + 1 < objc) {
            double thr = 0.05;
            if (!parse_double_strict(Tcl_GetString(objv[++i]), thr)) {
                Tcl_SetResult(interp, const_cast<char*>("create_level_shifter_rule: invalid -threshold"), TCL_STATIC);
                return TCL_ERROR;
            }
            rule.threshold_uv = supply_net_type::volts_to_uv(thr);
        }
    }

    if (rule.name.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("create_level_shifter_rule requires -name"), TCL_STATIC);
        return TCL_ERROR;
    }
    for (const auto& d : rule.from_domains) {
        if (!m->domains.count(d)) {
            std::string msg = "create_level_shifter_rule '" + rule.name + "' references undefined -from domain '" + d + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }
    for (const auto& d : rule.to_domains) {
        if (!m->domains.count(d)) {
            std::string msg = "create_level_shifter_rule '" + rule.name + "' references undefined -to domain '" + d + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
    }

    if (!m->ls_rules.count(rule.name)) {
        m->ls_order.push_back(rule.name);
    }
    m->ls_rules[rule.name] = std::move(rule);
    return TCL_OK;
}

int cmd_update_level_shifter_rules(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::vector<std::string> names;
    bool has_loc = false;
    location_e loc = location_e::AUTOMATIC;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-names" && i + 1 < objc) {
            names = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-location" && i + 1 < objc) {
            const std::string val = Tcl_GetString(objv[++i]);
            if (!parse_cpf_location(val, loc)) {
                std::string msg = "update_level_shifter_rules: invalid -location '" + val + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
            has_loc = true;
        } else if ((opt == "-cells" || opt == "-prefix" || opt == "-within_hierarchy") && i + 1 < objc) {
            ++i;
        }
    }

    if (names.empty()) {
        Tcl_SetResult(interp, const_cast<char*>("update_level_shifter_rules requires -names"), TCL_STATIC);
        return TCL_ERROR;
    }
    for (const auto& rname : names) {
        auto it = m->ls_rules.find(rname);
        if (it == m->ls_rules.end()) {
            std::string msg = "update_level_shifter_rules references undefined level shifter rule '" + rname + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        if (has_loc) {
            it->second.location = loc;
        }
    }
    return TCL_OK;
}

int cmd_create_power_switch_rule(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::string rname;
    std::string dname;
    std::string ext_pwr;
    std::string ack_sig;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) rname = Tcl_GetString(objv[++i]);
        else if (opt == "-domain" && i + 1 < objc) dname = Tcl_GetString(objv[++i]);
        else if (opt == "-external_power_net" && i + 1 < objc) ext_pwr = Tcl_GetString(objv[++i]);
        else if (opt == "-acknowledge_receiver" && i + 1 < objc) ack_sig = Tcl_GetString(objv[++i]);
    }
    if (dname.empty() || !m->domains.count(dname)) {
        std::string msg = "create_power_switch_rule references undefined domain '" + dname + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    auto& dom = m->domains[dname];
    if (!ext_pwr.empty()) dom.external_power_net = ext_pwr;
    if (!ack_sig.empty()) dom.ack_signal = upf_design_intent::normalize_path(ack_sig, m->current_scope);
    if (!rname.empty()) m->switch_rule_to_domain[rname] = dname;
    return TCL_OK;
}

int cmd_update_power_switch_rule(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* m = static_cast<cpf_model*>(cd);
    std::string rname;
    std::string ack_sig;
    double ack_dly = -1.0;

    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-name" && i + 1 < objc) rname = Tcl_GetString(objv[++i]);
        else if ((opt == "-acknowledge_receiver_1" || opt == "-acknowledge_receiver") && i + 1 < objc) {
            ack_sig = Tcl_GetString(objv[++i]);
        } else if (opt == "-ack_delay" && i + 1 < objc) {
            ack_dly = parse_delay_ns(Tcl_GetString(objv[++i]));
        } else if ((opt == "-cells" || opt == "-prefix" || opt == "-enable_condition_1") && i + 1 < objc) {
            ++i;
        }
    }
    auto it = m->switch_rule_to_domain.find(rname);
    if (it != m->switch_rule_to_domain.end()) {
        auto& dom = m->domains[it->second];
        if (!ack_sig.empty()) dom.ack_signal = upf_design_intent::normalize_path(ack_sig, m->current_scope);
        if (ack_dly >= 0.0) dom.ack_delay_ns = ack_dly;
    }
    return TCL_OK;
}

int cmd_noop_cpf_nets(ClientData, Tcl_Interp*, int, Tcl_Obj* const[]) {
    return TCL_OK;
}

void register_cpf_commands(Tcl_Interp* interp, cpf_model* model) {
    struct entry { const char* name; Tcl_ObjCmdProc* proc; };
    const entry cmds[] = {
        {"set_cpf_version",              cmd_set_cpf_version},
        {"set_hierarchy_separator",      cmd_set_hierarchy_separator},
        {"set_design",                   cmd_set_design},
        {"end_design",                   cmd_end_design},
        {"set_instance",                 cmd_set_instance},
        {"include",                      cmd_include},
        {"create_nominal_condition",     cmd_create_nominal_condition},
        {"create_power_domain",          cmd_create_power_domain},
        {"update_power_domain",          cmd_update_power_domain},
        {"create_power_mode",            cmd_create_power_mode},
        {"create_isolation_rule",        cmd_create_isolation_rule},
        {"update_isolation_rules",       cmd_update_isolation_rules},
        {"create_state_retention_rule",  cmd_create_state_retention_rule},
        {"update_state_retention_rules", cmd_update_state_retention_rules},
        {"create_level_shifter_rule",    cmd_create_level_shifter_rule},
        {"update_level_shifter_rules",   cmd_update_level_shifter_rules},
        {"create_power_switch_rule",     cmd_create_power_switch_rule},
        {"update_power_switch_rule",     cmd_update_power_switch_rule},
        {"create_power_nets",            cmd_noop_cpf_nets},
        {"create_ground_nets",           cmd_noop_cpf_nets},
    };
    for (const auto& c : cmds) {
        Tcl_CreateObjCommand(interp, c.name, c.proc, static_cast<ClientData>(model), nullptr);
    }
}

upf_port_state_def nominal_to_port_state(const cpf_nominal_condition& nc) {
    upf_port_state_def ps;
    ps.name  = nc.name;
    ps.state = nc.state;
    if (nc.state == supply_state_e::OFF) {
        ps.nom_voltage_uv = 0;
        ps.min_voltage_uv = 0;
        ps.max_voltage_uv = 0;
    } else {
        const int32_t uv  = supply_net_type::volts_to_uv(nc.voltage_v);
        ps.nom_voltage_uv = uv;
        ps.min_voltage_uv = uv;
        ps.max_voltage_uv = uv;
    }
    return ps;
}

bool lower_cpf_to_upf(const cpf_model& m, upf_design_intent& ir, std::string* err_out) {
    if (m.domains.empty()) {
        if (err_out) *err_out = "CPF script defines no power domains";
        return false;
    }

    ir.design_top = m.design_top;

    // 1. Identify default always-on domain and default power mode
    std::string default_dom_name;
    for (const auto& dname : m.domain_order) {
        if (m.domains.at(dname).is_default) {
            default_dom_name = dname;
            break;
        }
    }
    if (default_dom_name.empty()) {
        for (const auto& dname : m.domain_order) {
            if (m.domains.at(dname).shutoff_condition.empty()) {
                default_dom_name = dname;
                break;
            }
        }
    }
    if (default_dom_name.empty()) {
        default_dom_name = m.domain_order.front();
    }

    const cpf_power_mode* default_mode = nullptr;
    for (const auto& mname : m.mode_order) {
        if (m.power_modes.at(mname).is_default) {
            default_mode = &m.power_modes.at(mname);
            break;
        }
    }
    if (!default_mode && !m.mode_order.empty()) {
        default_mode = &m.power_modes.at(m.mode_order.front());
    }

    auto ensure_supply_net = [&](const std::string& net) {
        if (!ir.supply_nets.count(net)) {
            ir.supply_nets[net] = upf_supply_net_def{net, ir.design_top, supply_resolve_e::UNRESOLVED};
        }
    };

    auto ensure_supply_port = [&](const std::string& port_name, bool is_output) -> upf_supply_port_def& {
        auto& sp = ir.supply_ports[port_name];
        if (sp.name.empty()) {
            sp.name      = port_name;
            sp.scope     = ir.design_top;
            sp.is_output = is_output;
        }
        return sp;
    };

    auto ensure_connected_port = [&](const std::string& net_name) -> upf_supply_port_def& {
        auto& sp = ensure_supply_port(net_name, false);
        ensure_supply_net(net_name);
        bool already_conn = false;
        for (const auto& c : ir.connections) {
            if (c.net_name == net_name &&
                std::find(c.port_names.begin(), c.port_names.end(), net_name) != c.port_names.end())
            {
                already_conn = true;
                break;
            }
        }
        if (!already_conn) {
            ir.connections.push_back(upf_supply_conn_def{net_name, {net_name}});
        }
        return sp;
    };

    // Resolve each domain's primary power net, ground net, and supply set name
    std::map<std::string, std::string> dom_pwr_net;
    std::map<std::string, std::string> dom_gnd_net;
    std::map<std::string, std::string> dom_ss_name;
    std::map<std::string, std::string> dom_sw_name;
    std::map<std::string, std::string> dom_pst_col;

    for (const auto& dname : m.domain_order) {
        const auto& dom = m.domains.at(dname);
        std::string gnd = dom.primary_ground_net.empty() ? "VSS" : dom.primary_ground_net;
        std::string pwr;
        if (!dom.internal_power_net.empty()) {
            pwr = dom.internal_power_net;
        } else if (!dom.primary_power_net.empty()) {
            pwr = dom.primary_power_net;
        } else {
            pwr = "VDD_" + dname;
        }
        dom_pwr_net[dname] = pwr;
        dom_gnd_net[dname] = gnd;
        dom_ss_name[dname] = "SS_" + dname;

        // Ground port + net
        auto& gport = ensure_connected_port(gnd);
        if (!gport.states.count("GND")) {
            gport.states["GND"] = upf_port_state_def{"GND", supply_state_e::FULL_ON, 0, 0, 0};
            if (gport.default_on_state.empty()) gport.default_on_state = "GND";
        }
    }

    const std::string& def_pwr_net = dom_pwr_net.at(default_dom_name);

    // Helper: check whether a switchable domain always matches default_dom's voltage when ON
    auto tracks_default_voltage = [&](const std::string& dname) -> bool {
        if (dname == default_dom_name) return false;
        const auto& dom = m.domains.at(dname);
        if (!dom.internal_power_net.empty() && !dom.primary_power_net.empty() &&
            dom.primary_power_net != dom.internal_power_net)
        {
            return false;
        }
        if (!dom.external_power_net.empty()) {
            return dom.external_power_net == def_pwr_net;
        }
        if (m.power_modes.empty()) return true;
        bool saw_on_mode = false;
        for (const auto& mname : m.mode_order) {
            const auto& pm = m.power_modes.at(mname);
            auto dit = pm.domain_conditions.find(dname);
            if (dit == pm.domain_conditions.end()) continue;
            const auto& dnc = m.nominal_conditions.at(dit->second);
            if (dnc.state == supply_state_e::OFF) continue;
            saw_on_mode = true;
            auto aon_it = pm.domain_conditions.find(default_dom_name);
            if (aon_it == pm.domain_conditions.end()) return false;
            const auto& anc = m.nominal_conditions.at(aon_it->second);
            if (anc.state != dnc.state || std::abs(anc.voltage_v - dnc.voltage_v) > 1e-4) {
                return false;
            }
        }
        return saw_on_mode;
    };

    // 2. Build domains, supply sets, supply ports, and power switches
    for (const auto& dname : m.domain_order) {
        const auto& dom       = m.domains.at(dname);
        const std::string& pwr = dom_pwr_net.at(dname);
        const std::string& gnd = dom_gnd_net.at(dname);
        const std::string& ss  = dom_ss_name.at(dname);
        const bool is_switchable = !dom.shutoff_condition.empty();

        ensure_supply_net(pwr);

        upf_supply_set_def ss_def;
        ss_def.name       = ss;
        ss_def.scope      = ir.design_top;
        ss_def.power_net  = pwr;
        ss_def.ground_net = gnd;
        ir.supply_sets[ss] = std::move(ss_def);

        upf_power_domain_def upf_dom;
        upf_dom.name               = dname;
        upf_dom.scope              = dom.scope.empty() ? ir.design_top : dom.scope;
        upf_dom.include_scope      = dom.is_default;
        upf_dom.elements           = dom.instances;
        upf_dom.primary_supply_set = ss;
        upf_dom.primary_power_net  = pwr;
        upf_dom.primary_ground_net = gnd;
        ir.domains[dname]          = std::move(upf_dom);

        // Collect all nominal conditions used by this domain across power modes
        std::vector<std::string> used_conds;
        for (const auto& mname : m.mode_order) {
            const auto& pm = m.power_modes.at(mname);
            auto it = pm.domain_conditions.find(dname);
            if (it != pm.domain_conditions.end()) {
                if (std::find(used_conds.begin(), used_conds.end(), it->second) == used_conds.end()) {
                    used_conds.push_back(it->second);
                }
            }
        }
        std::string def_cond_name;
        if (default_mode) {
            auto it = default_mode->domain_conditions.find(dname);
            if (it != default_mode->domain_conditions.end()) {
                def_cond_name = it->second;
            }
        }

        if (!is_switchable) {
            auto& pport = ensure_connected_port(pwr);
            for (const auto& cname : used_conds) {
                const auto& nc = m.nominal_conditions.at(cname);
                pport.states[cname] = nominal_to_port_state(nc);
            }
            if (!def_cond_name.empty() && pport.states.count(def_cond_name) &&
                pport.states[def_cond_name].state != supply_state_e::OFF)
            {
                pport.default_on_state = def_cond_name;
            } else {
                for (const auto& cname : used_conds) {
                    if (pport.states[cname].state != supply_state_e::OFF) {
                        pport.default_on_state = cname;
                        break;
                    }
                }
            }
            if (pport.states.empty()) {
                double fallback_v = 1.0;
                for (const auto& [_, nc] : m.nominal_conditions) {
                    if (nc.state == supply_state_e::FULL_ON && nc.voltage_v > 0.0) {
                        fallback_v = nc.voltage_v;
                        break;
                    }
                }
                const int32_t uv = supply_net_type::volts_to_uv(fallback_v);
                pport.states["ON_DEFAULT"] = upf_port_state_def{"ON_DEFAULT", supply_state_e::FULL_ON, uv, uv, uv};
                pport.default_on_state = "ON_DEFAULT";
            }
            dom_pst_col[dname] = pwr;
        } else {
            // Switchable domain -> synthesize power switch
            std::string in_net;
            if (!dom.external_power_net.empty()) {
                in_net = dom.external_power_net;
            } else if (!dom.internal_power_net.empty() && !dom.primary_power_net.empty() &&
                       dom.primary_power_net != dom.internal_power_net)
            {
                in_net = dom.primary_power_net;
            } else if (tracks_default_voltage(dname)) {
                in_net = def_pwr_net;
            } else {
                in_net = pwr + "_IN";
            }

            auto& in_port = ensure_connected_port(in_net);
            for (const auto& cname : used_conds) {
                const auto& nc = m.nominal_conditions.at(cname);
                if (nc.state != supply_state_e::OFF && !in_port.states.count(cname)) {
                    in_port.states[cname] = nominal_to_port_state(nc);
                }
            }
            if (in_net != def_pwr_net) {
                if (!def_cond_name.empty() && in_port.states.count(def_cond_name) &&
                    in_port.states[def_cond_name].state != supply_state_e::OFF)
                {
                    in_port.default_on_state = def_cond_name;
                } else if (in_port.default_on_state.empty()) {
                    for (const auto& cname : used_conds) {
                        if (in_port.states.count(cname) && in_port.states[cname].state != supply_state_e::OFF) {
                            in_port.default_on_state = cname;
                            break;
                        }
                    }
                }
                if (in_port.states.empty()) {
                    double fallback_v = 1.0;
                    for (const auto& [_, nc] : m.nominal_conditions) {
                        if (nc.state == supply_state_e::FULL_ON && nc.voltage_v > 0.0) {
                            fallback_v = nc.voltage_v;
                            break;
                        }
                    }
                    const int32_t uv = supply_net_type::volts_to_uv(fallback_v);
                    in_port.states["ON_DEFAULT"] = upf_port_state_def{"ON_DEFAULT", supply_state_e::FULL_ON, uv, uv, uv};
                    in_port.default_on_state = "ON_DEFAULT";
                }
            }

            const std::string sw_name = "SW_" + dname;
            dom_sw_name[dname] = sw_name;

            upf_power_switch_def sw;
            sw.name               = sw_name;
            sw.domain             = dname;
            sw.input_supply_port  = {"vin", in_net};
            sw.input_supply_ports.emplace_back("vin", in_net);
            sw.output_supply_port = {"vout", pwr};

            const std::string off_expr = rewrite_cpf_bool_expr(
                dom.shutoff_condition,
                dom.scope.empty() ? ir.design_top : dom.scope,
                sw.control_ports);
            sw.off_states.push_back(upf_switch_off_state{"OFF", off_expr});
            sw.on_states.push_back(upf_switch_on_state{"ON", "vin", "!(" + off_expr + ")"});

            if (!dom.ack_signal.empty()) {
                sw.ack_ports.emplace_back("ack", dom.ack_signal);
                if (dom.ack_delay_ns > 0.0) {
                    sw.ack_delays_ns.emplace_back("ack", dom.ack_delay_ns);
                }
            }
            ir.power_switches[sw_name] = std::move(sw);

            const std::string sw_out_port = sw_name + "/vout";
            auto& out_port = ensure_supply_port(sw_out_port, true);
            for (const auto& cname : used_conds) {
                const auto& nc = m.nominal_conditions.at(cname);
                out_port.states[cname] = nominal_to_port_state(nc);
            }
            if (!out_port.states.count("OFF")) {
                out_port.states["OFF"] = upf_port_state_def{"OFF", supply_state_e::OFF, 0, 0, 0};
            }
            dom_pst_col[dname] = sw_out_port;
        }
    }

    // 3. Lower CPF power modes into a UPF PST ("CPF_PST")
    if (!m.mode_order.empty()) {
        upf_pst_def pst;
        pst.name  = "CPF_PST";
        pst.scope = ir.design_top;
        for (const auto& dname : m.domain_order) {
            pst.supplies.push_back(dom_pst_col.at(dname));
        }
        for (const auto& mname : m.mode_order) {
            const auto& pm = m.power_modes.at(mname);
            std::vector<std::string> row;
            row.reserve(m.domain_order.size());
            for (const auto& dname : m.domain_order) {
                auto it = pm.domain_conditions.find(dname);
                if (it != pm.domain_conditions.end()) {
                    row.push_back(it->second);
                } else {
                    row.push_back("OFF");
                }
            }
            pst.states[mname] = std::move(row);
        }
        ir.psts[pst.name] = std::move(pst);
    }

    // 4. Lower CPF isolation rules into upf_isolation_def
    for (const auto& rname : m.iso_order) {
        const auto& r = m.iso_rules.at(rname);
        std::vector<std::pair<std::string, std::string>> pairs;
        if (!r.from_domains.empty() && !r.to_domains.empty()) {
            for (const auto& fd : r.from_domains) {
                for (const auto& td : r.to_domains) {
                    pairs.emplace_back(fd, td);
                }
            }
        } else if (!r.from_domains.empty()) {
            for (const auto& fd : r.from_domains) {
                pairs.emplace_back(fd, "");
            }
        } else if (!r.to_domains.empty()) {
            for (const auto& td : r.to_domains) {
                pairs.emplace_back("", td);
            }
        } else {
            pairs.emplace_back(default_dom_name, "");
        }

        const bool multi = pairs.size() > 1;
        for (const auto& [fd, td] : pairs) {
            upf_isolation_def iso;
            iso.name = multi
                ? (r.name + "__" + (fd.empty() ? "ANY" : fd) + "_to_" + (td.empty() ? "ANY" : td))
                : r.name;
            if (!fd.empty()) {
                iso.domain            = fd;
                iso.applies_to        = applies_to_e::OUTPUTS;
                iso.source_supply_set = dom_ss_name.at(fd);
                if (!td.empty()) iso.sink_supply_set = dom_ss_name.at(td);
            } else {
                iso.domain          = td;
                iso.applies_to      = applies_to_e::INPUTS;
                iso.sink_supply_set = dom_ss_name.at(td);
            }

            if (!r.secondary_domain.empty()) {
                iso.isolation_supply_set = dom_ss_name.at(r.secondary_domain);
            } else if (r.has_explicit_location && r.location == location_e::FANOUT && !td.empty()) {
                iso.isolation_supply_set = dom_ss_name.at(td);
            } else {
                iso.isolation_supply_set = dom_ss_name.at(default_dom_name);
            }

            iso.clamp_value           = r.clamp_value;
            iso.location              = r.location;
            iso.has_explicit_location = r.has_explicit_location;
            iso.elements              = r.pins;
            iso.exclude_elements      = r.exclude_pins;

            if (!r.isolation_condition.empty()) {
                bool inv = false;
                iso.isolation_signal = parse_cpf_unary_signal(
                    r.isolation_condition,
                    r.scope.empty() ? ir.design_top : r.scope,
                    inv);
                iso.isolation_sense = inv ? signal_sense_e::LOW : signal_sense_e::HIGH;
            }
            ir.isolations[iso.name] = std::move(iso);
        }
    }

    // 5. Lower CPF state retention rules into upf_retention_def
    for (const auto& rname : m.ret_order) {
        const auto& r = m.ret_rules.at(rname);
        upf_retention_def ret;
        ret.name                 = r.name;
        ret.domain               = r.domain;
        ret.retention_supply_set = !r.secondary_domain.empty()
            ? dom_ss_name.at(r.secondary_domain)
            : dom_ss_name.at(default_dom_name);
        ret.elements            = r.instances;
        ret.exclude_elements    = r.exclude_instances;
        ret.save_signal         = r.save_signal;
        ret.save_sense          = r.save_sense;
        ret.restore_signal      = r.restore_signal;
        ret.restore_sense       = r.restore_sense;
        ret.save_condition      = r.save_condition;
        ret.restore_condition   = r.restore_condition;
        ret.retention_condition = r.retention_condition;
        ir.retentions[ret.name] = std::move(ret);
    }

    // 6. Lower CPF level shifter rules into upf_level_shifter_def
    for (const auto& rname : m.ls_order) {
        const auto& r = m.ls_rules.at(rname);
        std::vector<std::pair<std::string, std::string>> pairs;
        if (!r.from_domains.empty() && !r.to_domains.empty()) {
            for (const auto& fd : r.from_domains) {
                for (const auto& td : r.to_domains) {
                    pairs.emplace_back(fd, td);
                }
            }
        } else if (!r.from_domains.empty()) {
            for (const auto& fd : r.from_domains) {
                pairs.emplace_back(fd, "");
            }
        } else if (!r.to_domains.empty()) {
            for (const auto& td : r.to_domains) {
                pairs.emplace_back("", td);
            }
        } else {
            pairs.emplace_back(default_dom_name, "");
        }

        const bool multi = pairs.size() > 1;
        for (const auto& [fd, td] : pairs) {
            upf_level_shifter_def ls;
            ls.name = multi
                ? (r.name + "__" + (fd.empty() ? "ANY" : fd) + "_to_" + (td.empty() ? "ANY" : td))
                : r.name;
            if (!fd.empty()) {
                ls.domain            = fd;
                ls.applies_to        = applies_to_e::OUTPUTS;
                ls.source_supply_set = dom_ss_name.at(fd);
                if (!td.empty()) ls.sink_supply_set = dom_ss_name.at(td);
            } else {
                ls.domain          = td;
                ls.applies_to      = applies_to_e::INPUTS;
                ls.sink_supply_set = dom_ss_name.at(td);
            }
            ls.rule             = r.rule;
            ls.location         = r.location;
            ls.threshold_uv     = r.threshold_uv;
            ls.elements         = r.pins;
            ls.exclude_elements = r.exclude_pins;
            ir.level_shifters[ls.name] = std::move(ls);
        }
    }

    return true;
}

int get_tcl_err_line(Tcl_Interp* interp) {
#if (TCL_MAJOR_VERSION > 8) || (TCL_MAJOR_VERSION == 8 && TCL_MINOR_VERSION >= 6)
    return Tcl_GetErrorLine(interp);
#else
    return interp ? interp->errorLine : 0;
#endif
}

} // namespace

bool sclp_cpf_parser::load_file(const std::string& filepath, upf_design_intent& out_ir, std::string* err_out) {
    Tcl_Interp* interp = Tcl_CreateInterp();
    if (!interp) {
        if (err_out) *err_out = "Tcl_CreateInterp failed";
        return false;
    }
    cpf_model model;
    model.base_dir = std::filesystem::path(filepath).parent_path();
    register_cpf_commands(interp, &model);

    const int rc = Tcl_EvalFile(interp, filepath.c_str());
    if (rc != TCL_OK) {
        std::ostringstream oss;
        oss << filepath << ":" << get_tcl_err_line(interp) << ": " << Tcl_GetStringResult(interp);
        if (err_out) *err_out = oss.str();
        SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, oss.str().c_str());
        Tcl_DeleteInterp(interp);
        return false;
    }
    Tcl_DeleteInterp(interp);

    upf_design_intent lowered;
    std::string lower_err;
    if (!lower_cpf_to_upf(model, lowered, &lower_err)) {
        std::string msg = filepath + ": " + lower_err;
        if (err_out) *err_out = msg;
        SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, msg.c_str());
        return false;
    }
    out_ir = std::move(lowered);
    return true;
}

bool sclp_cpf_parser::parse_string(std::string_view cpf_script, upf_design_intent& out_ir, std::string* err_out) {
    Tcl_Interp* interp = Tcl_CreateInterp();
    if (!interp) {
        if (err_out) *err_out = "Tcl_CreateInterp failed";
        return false;
    }
    cpf_model model;
    register_cpf_commands(interp, &model);

    std::string buf(cpf_script);
    const int rc = Tcl_Eval(interp, buf.c_str());
    if (rc != TCL_OK) {
        std::ostringstream oss;
        oss << "<cpf_string>:" << get_tcl_err_line(interp) << ": " << Tcl_GetStringResult(interp);
        if (err_out) *err_out = oss.str();
        SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, oss.str().c_str());
        Tcl_DeleteInterp(interp);
        return false;
    }
    Tcl_DeleteInterp(interp);

    upf_design_intent lowered;
    std::string lower_err;
    if (!lower_cpf_to_upf(model, lowered, &lower_err)) {
        std::string msg = "<cpf_string>: " + lower_err;
        if (err_out) *err_out = msg;
        SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, msg.c_str());
        return false;
    }
    out_ir = std::move(lowered);
    return true;
}

#else

bool sclp_cpf_parser::load_file(const std::string&, upf_design_intent&, std::string* err_out) {
    if (err_out) *err_out = "SCLP built without Tcl backend";
    SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, "SCLP built without Tcl backend");
    return false;
}

bool sclp_cpf_parser::parse_string(std::string_view, upf_design_intent&, std::string* err_out) {
    if (err_out) *err_out = "SCLP built without Tcl backend";
    SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, "SCLP built without Tcl backend");
    return false;
}

#endif // SCLP_ENABLE_TCL_BACKEND

} // namespace sc_lp
