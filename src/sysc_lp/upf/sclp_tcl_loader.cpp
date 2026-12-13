/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/upf/sclp_tcl_loader.h"
#include "sysc_lp/kernel/sclp_simcontext.h"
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
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <vector>

namespace sc_lp {

#ifdef SCLP_ENABLE_TCL_BACKEND

namespace {

struct upf_eval_ctx {
    upf_design_intent& ir;
    std::string        current_scope;
    std::filesystem::path base_dir;
};

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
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

simstate_e parse_simstate(const std::string& raw) {
    const std::string u = to_upper(raw);
    if (u == "NORMAL") return simstate_e::NORMAL;
    if (u == "CORRUPT") return simstate_e::CORRUPT;
    if (u == "CORRUPT_ON_ACTIVITY") return simstate_e::CORRUPT_ON_ACTIVITY;
    if (u == "CORRUPT_STATE_ON_CHANGE") return simstate_e::CORRUPT_STATE_ON_CHANGE;
    return simstate_e::CORRUPT;
}

signal_sense_e parse_sense(const std::string& raw) {
    const std::string l = to_lower(raw);
    if (l == "low" || l == "0") return signal_sense_e::LOW;
    if (l == "posedge") return signal_sense_e::POSEDGE;
    if (l == "negedge") return signal_sense_e::NEGEDGE;
    return signal_sense_e::HIGH;
}

clamp_value_e parse_clamp(const std::string& raw) {
    const std::string l = to_lower(raw);
    if (l == "1" || l == "one") return clamp_value_e::ONE;
    if (l == "latch") return clamp_value_e::LATCH;
    if (l == "z" || l == "high_z") return clamp_value_e::HIGH_Z;
    return clamp_value_e::ZERO;
}

supply_resolve_e parse_resolve(const std::string& raw) {
    const std::string l = to_lower(raw);
    if (l == "one_hot") return supply_resolve_e::ONE_HOT;
    if (l == "parallel") return supply_resolve_e::PARALLEL;
    if (l == "parallel_one_hot") return supply_resolve_e::PARALLEL_ONE_HOT;
    return supply_resolve_e::UNRESOLVED;
}

double parse_delay_ns(const std::string& raw) {
    char* end = nullptr;
    const double val = std::strtod(raw.c_str(), &end);
    if (!end) return val;
    std::string unit = to_lower(std::string(end));
    unit.erase(std::remove_if(unit.begin(), unit.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    }), unit.end());
    if (unit == "ps") return val * 1e-3;
    if (unit == "us") return val * 1e3;
    if (unit == "ms") return val * 1e6;
    if (unit == "s")  return val * 1e9;
    return val; // default ns
}

applies_to_e parse_applies_to(const std::string& raw) {
    const std::string l = to_lower(raw);
    if (l == "inputs") return applies_to_e::INPUTS;
    if (l == "both") return applies_to_e::BOTH;
    return applies_to_e::OUTPUTS;
}

location_e parse_location(const std::string& raw) {
    const std::string l = to_lower(raw);
    if (l == "parent") return location_e::PARENT;
    if (l == "fanout") return location_e::FANOUT;
    if (l == "automatic") return location_e::AUTOMATIC;
    return location_e::SELF;
}

int cmd_upf_version(ClientData, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    if (objc > 1) {
        Tcl_SetObjResult(interp, objv[1]);
    } else {
        Tcl_SetObjResult(interp, Tcl_NewStringObj("3.1", -1));
    }
    return TCL_OK;
}

int cmd_name_format(ClientData, Tcl_Interp*, int, Tcl_Obj* const[]) {
    return TCL_OK;
}

int cmd_set_design_top(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_design_top requires top module/instance name"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::string top = Tcl_GetString(objv[objc - 1]);
    ctx->ir.design_top = upf_design_intent::normalize_path(top);
    if (ctx->current_scope.empty()) {
        ctx->current_scope = ctx->ir.design_top;
    }
    return TCL_OK;
}

int cmd_set_scope(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetObjResult(interp, Tcl_NewStringObj(ctx->current_scope.c_str(), -1));
        return TCL_OK;
    }
    std::string arg = Tcl_GetString(objv[1]);
    if (arg == "." || arg == "/") {
        ctx->current_scope = ctx->ir.design_top;
    } else if (arg == "..") {
        auto pos = ctx->current_scope.rfind('.');
        ctx->current_scope = (pos == std::string::npos) ? "" : ctx->current_scope.substr(0, pos);
    } else if (!arg.empty() && arg.front() == '/') {
        ctx->current_scope = upf_design_intent::normalize_path(arg);
    } else {
        ctx->current_scope = upf_design_intent::normalize_path(arg, ctx->current_scope);
    }
    Tcl_SetObjResult(interp, Tcl_NewStringObj(ctx->current_scope.c_str(), -1));
    return TCL_OK;
}

int cmd_load_upf(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("load_upf requires a filename"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::string file_arg;
    std::string scope_override = ctx->current_scope;
    for (int i = 1; i < objc; ++i) {
        std::string tok = Tcl_GetString(objv[i]);
        if (tok == "-scope" && i + 1 < objc) {
            scope_override = upf_design_intent::normalize_path(Tcl_GetString(objv[++i]), ctx->current_scope);
        } else if (!tok.empty() && tok[0] != '-') {
            file_arg = tok;
        }
    }
    std::filesystem::path target = file_arg;
    if (target.is_relative() && !ctx->base_dir.empty()) {
        target = ctx->base_dir / target;
    }
    const std::string saved_scope = ctx->current_scope;
    const auto saved_dir = ctx->base_dir;
    ctx->current_scope = scope_override;
    ctx->base_dir = target.parent_path();
    const int rc = Tcl_EvalFile(interp, target.string().c_str());
    ctx->current_scope = saved_scope;
    ctx->base_dir = saved_dir;
    return rc;
}

int cmd_create_power_domain(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_power_domain requires domain_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_power_domain_def dom;
    dom.name  = Tcl_GetString(objv[1]);
    dom.scope = ctx->current_scope;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-include_scope") {
            dom.include_scope = true;
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                dom.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-supply" && i + 1 < objc) {
            auto kv = split_tcl_list(interp, objv[++i]);
            if (kv.size() >= 2 && kv[0] == "primary") {
                dom.primary_supply_set = kv[1];
            } else if (!kv.empty()) {
                dom.primary_supply_set = kv.back();
            }
        }
    }
    ctx->ir.domains[dom.name] = std::move(dom);
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

int cmd_create_supply_port(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_supply_port requires port_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::string raw_name = Tcl_GetString(objv[1]);
    std::string scope    = ctx->current_scope;
    bool is_out          = false;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-direction" && i + 1 < objc) {
            is_out = (to_lower(Tcl_GetString(objv[++i])) == "out");
        } else if (opt == "-domain" && i + 1 < objc) {
            ++i; // domain context accepted
        }
    }
    const std::string full = upf_design_intent::normalize_path(raw_name, scope);
    auto& port = ctx->ir.supply_ports[full];
    port.name      = full;
    port.scope     = scope;
    port.is_output = is_out;
    // Also register short alias if at top scope so PSTs referencing bare port name resolve cleanly
    if (scope == ctx->ir.design_top || scope.empty()) {
        ctx->ir.supply_ports[raw_name] = port;
        ctx->ir.supply_ports[raw_name].name = raw_name;
    }
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

bool is_switch_pin_ref(const upf_eval_ctx* ctx, const std::string& raw) {
    const size_t slash = raw.find('/');
    if (slash == std::string::npos || slash == 0) return false;
    return ctx->ir.power_switches.count(raw.substr(0, slash)) > 0;
}

std::string resolve_scoped_supply_port(const upf_eval_ctx* ctx, const std::string& raw) {
    if (raw.empty() || is_switch_pin_ref(ctx, raw)) {
        return raw;
    }
    const std::string scoped = upf_design_intent::normalize_path(raw, ctx->current_scope);
    const bool at_top = (ctx->current_scope.empty() || ctx->current_scope == ctx->ir.design_top);
    const bool has_sep = (raw.find('/') != std::string::npos || raw.find('.') != std::string::npos);

    if (at_top && !has_sep) {
        if (ctx->ir.supply_ports.count(raw)) return raw;
        if (ctx->ir.supply_ports.count(scoped)) return scoped;
        return raw;
    }
    if (ctx->ir.supply_ports.count(scoped)) return scoped;
    if (ctx->ir.supply_ports.count(raw)) return raw;
    return scoped.empty() ? raw : scoped;
}

std::string resolve_scoped_supply_net(const upf_eval_ctx* ctx, const std::string& raw) {
    if (raw.empty()) return raw;
    const std::string scoped = upf_design_intent::normalize_path(raw, ctx->current_scope);
    const bool at_top = (ctx->current_scope.empty() || ctx->current_scope == ctx->ir.design_top);
    const bool has_sep = (raw.find('/') != std::string::npos || raw.find('.') != std::string::npos);

    if (at_top && !has_sep) {
        if (ctx->ir.supply_nets.count(raw)) return raw;
        if (ctx->ir.supply_nets.count(scoped)) return scoped;
        return raw;
    }
    if (ctx->ir.supply_nets.count(scoped)) return scoped;
    if (ctx->ir.supply_nets.count(raw)) return raw;
    return scoped.empty() ? raw : scoped;
}

int cmd_create_supply_net(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_supply_net requires net_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::string raw_name     = Tcl_GetString(objv[1]);
    std::string scope        = ctx->current_scope;
    supply_resolve_e resolve = supply_resolve_e::UNRESOLVED;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            ++i;
        } else if (opt == "-resolve" && i + 1 < objc) {
            resolve = parse_resolve(Tcl_GetString(objv[++i]));
        }
    }
    const std::string full = upf_design_intent::normalize_path(raw_name, scope);
    ctx->ir.supply_nets[full] = upf_supply_net_def{full, scope, resolve};
    if ((scope == ctx->ir.design_top || scope.empty()) && full != raw_name) {
        ctx->ir.supply_nets[raw_name] = upf_supply_net_def{raw_name, scope, resolve};
    }
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

int cmd_connect_supply_net(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("connect_supply_net requires net_name -ports {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_supply_conn_def conn;
    conn.net_name = resolve_scoped_supply_net(ctx, Tcl_GetString(objv[1]));
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-ports" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                conn.port_names.push_back(resolve_scoped_supply_port(ctx, p));
            }
        }
    }
    ctx->ir.connections.push_back(std::move(conn));
    return TCL_OK;
}

int cmd_create_supply_set(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_supply_set requires set_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_supply_set_def ss;
    ss.name  = Tcl_GetString(objv[1]);
    ss.scope = ctx->current_scope;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-function" && i + 1 < objc) {
            auto fn = split_tcl_list(interp, objv[++i]);
            if (fn.size() >= 2) {
                if (fn[0] == "power") ss.power_net = resolve_scoped_supply_net(ctx, fn[1]);
                else if (fn[0] == "ground") ss.ground_net = resolve_scoped_supply_net(ctx, fn[1]);
            }
        }
    }
    ctx->ir.supply_sets[ss.name] = std::move(ss);
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

int cmd_associate_supply_set(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 4) {
        Tcl_SetResult(interp, const_cast<char*>("associate_supply_set requires set_name -handle domain.primary"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string ss_name = Tcl_GetString(objv[1]);
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-handle" && i + 1 < objc) {
            std::string h = Tcl_GetString(objv[++i]);
            auto dot = h.find('.');
            std::string dom_name = (dot == std::string::npos) ? h : h.substr(0, dot);
            std::string role     = (dot == std::string::npos) ? "primary" : h.substr(dot + 1);
            auto it = ctx->ir.domains.find(dom_name);
            if (it != ctx->ir.domains.end() && role == "primary") {
                it->second.primary_supply_set = ss_name;
            }
        }
    }
    return TCL_OK;
}

int cmd_set_domain_supply_net(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_domain_supply_net requires domain_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string dom_name = Tcl_GetString(objv[1]);
    auto& dom = ctx->ir.domains[dom_name];
    if (dom.name.empty()) dom.name = dom_name;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-primary_power_net" && i + 1 < objc) {
            dom.primary_power_net = resolve_scoped_supply_net(ctx, Tcl_GetString(objv[++i]));
        } else if (opt == "-primary_ground_net" && i + 1 < objc) {
            dom.primary_ground_net = resolve_scoped_supply_net(ctx, Tcl_GetString(objv[++i]));
        }
    }
    return TCL_OK;
}

int cmd_create_power_switch(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_power_switch requires switch_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_power_switch_def sw;
    sw.name = Tcl_GetString(objv[1]);
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            sw.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-input_supply_port" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                const std::string resolved_net = resolve_scoped_supply_net(ctx, v[1]);
                sw.input_supply_port = {v[0], resolved_net};
                sw.input_supply_ports.emplace_back(v[0], resolved_net);
            }
        } else if (opt == "-output_supply_port" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.output_supply_port = {v[0], resolve_scoped_supply_net(ctx, v[1])};
            }
        } else if (opt == "-control_port" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.control_ports.emplace_back(v[0], upf_design_intent::normalize_path(v[1], ctx->current_scope));
            }
        } else if (opt == "-ack_port" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.ack_ports.emplace_back(v[0], upf_design_intent::normalize_path(v[1], ctx->current_scope));
            }
        } else if (opt == "-ack_delay" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                std::string d_str = v[1];
                if (v.size() >= 3) d_str += v[2];
                sw.ack_delays_ns.emplace_back(v[0], parse_delay_ns(d_str));
            }
        } else if (opt == "-on_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 3) {
                sw.on_states.push_back(upf_switch_on_state{v[0], v[1], v[2]});
            }
        } else if (opt == "-on_partial_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 3) {
                sw.on_partial_states.push_back(upf_switch_on_state{v[0], v[1], v[2]});
            }
        } else if (opt == "-off_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.off_states.push_back(upf_switch_off_state{v[0], v[1]});
            }
        } else if (opt == "-error_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.error_states.push_back(upf_switch_off_state{v[0], v[1]});
            }
        }
    }
    ctx->ir.power_switches[sw.name] = std::move(sw);
    return TCL_OK;
}

int cmd_add_port_state(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("add_port_state requires port_name -state {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string raw_ref  = Tcl_GetString(objv[1]);
    const std::string port_ref = resolve_scoped_supply_port(ctx, raw_ref);
    auto& port = ctx->ir.supply_ports[port_ref];
    if (port.name.empty()) port.name = port_ref;

    // If top-scope alias exists alongside scoped entry, keep both synchronized.
    const std::string scoped_alias = is_switch_pin_ref(ctx, raw_ref)
        ? std::string{}
        : upf_design_intent::normalize_path(raw_ref, ctx->current_scope);
    upf_supply_port_def* mirror_port = nullptr;
    if (!scoped_alias.empty() && scoped_alias != port_ref) {
        auto mit = ctx->ir.supply_ports.find(scoped_alias);
        if (mit != ctx->ir.supply_ports.end()) {
            mirror_port = &mit->second;
        }
    }

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                upf_port_state_def ps;
                ps.name = v[0];
                const std::string kind_tok = to_lower(v[1]);
                if (kind_tok == "off") {
                    ps.state = supply_state_e::OFF;
                    ps.nom_voltage_uv = 0;
                } else if (kind_tok == "partial" && v.size() >= 3) {
                    ps.state = supply_state_e::PARTIAL_ON;
                    if (v.size() >= 5) {
                        ps.min_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[2].c_str(), nullptr));
                        ps.nom_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[3].c_str(), nullptr));
                        ps.max_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[4].c_str(), nullptr));
                    } else {
                        ps.nom_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[2].c_str(), nullptr));
                        ps.min_voltage_uv = ps.nom_voltage_uv;
                        ps.max_voltage_uv = ps.nom_voltage_uv;
                    }
                } else {
                    ps.state = supply_state_e::FULL_ON;
                    if (v.size() == 2) {
                        ps.nom_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[1].c_str(), nullptr));
                        ps.min_voltage_uv = ps.nom_voltage_uv;
                        ps.max_voltage_uv = ps.nom_voltage_uv;
                    } else if (v.size() >= 4) {
                        ps.min_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[1].c_str(), nullptr));
                        ps.nom_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[2].c_str(), nullptr));
                        ps.max_voltage_uv = supply_net_type::volts_to_uv(std::strtod(v[3].c_str(), nullptr));
                    }
                }
                if (ps.state == supply_state_e::FULL_ON && port.default_on_state.empty()) {
                    port.default_on_state = ps.name;
                }
                port.states[ps.name] = ps;
                if (mirror_port) {
                    if (ps.state == supply_state_e::FULL_ON && mirror_port->default_on_state.empty()) {
                        mirror_port->default_on_state = ps.name;
                    }
                    mirror_port->states[ps.name] = ps;
                }
            }
        }
    }
    return TCL_OK;
}

upf_transition_def parse_transition_obj(Tcl_Interp* interp, Tcl_Obj* obj) {
    upf_transition_def tr;
    int count = 0;
    Tcl_Obj** elems = nullptr;
    if (Tcl_ListObjGetElements(interp, obj, &count, &elems) != TCL_OK || count < 1) {
        return tr;
    }
    tr.name = Tcl_GetString(elems[0]);
    std::vector<Tcl_Obj*> positional;
    for (int k = 1; k < count; ++k) {
        std::string tok = Tcl_GetString(elems[k]);
        if (tok == "-illegal") {
            tr.illegal = true;
        } else if (tok == "-legal") {
            tr.illegal = false;
        } else if (tok == "-from" && k + 1 < count) {
            tr.from_states = split_tcl_list(interp, elems[++k]);
        } else if (tok == "-to" && k + 1 < count) {
            tr.to_states = split_tcl_list(interp, elems[++k]);
        } else {
            positional.push_back(elems[k]);
        }
    }
    if (tr.from_states.empty() && positional.size() >= 1) {
        tr.from_states = split_tcl_list(interp, positional[0]);
    }
    if (tr.to_states.empty() && positional.size() >= 2) {
        tr.to_states = split_tcl_list(interp, positional[1]);
    }
    return tr;
}

void merge_transition(std::vector<upf_transition_def>& dst, const upf_transition_def& tr) {
    if (tr.from_states.empty() || tr.to_states.empty()) return;
    for (auto& existing : dst) {
        if (!tr.name.empty() && existing.name == tr.name) {
            existing = tr;
            return;
        }
    }
    dst.push_back(tr);
}

int cmd_create_power_state_group(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_power_state_group requires group_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_power_state_group_def grp;
    grp.name  = Tcl_GetString(objv[1]);
    grp.scope = ctx->current_scope;
    ctx->ir.power_state_groups[grp.name] = std::move(grp);
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

int cmd_add_power_state(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("add_power_state requires object_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string target = Tcl_GetString(objv[1]);
    bool is_supply = false;
    bool is_group  = false;
    std::vector<upf_power_state_entry> entries;
    std::vector<upf_transition_def>    transitions;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-supply") {
            is_supply = true;
        } else if (opt == "-group") {
            is_group = true;
        } else if (opt == "-domain" || opt == "-update") {
            if (opt == "-domain") is_supply = false;
        } else if (opt == "-state" && i + 1 < objc) {
            auto toks = split_tcl_list(interp, objv[++i]);
            if (!toks.empty()) {
                upf_power_state_entry e;
                e.name = toks[0];
                for (size_t k = 1; k < toks.size(); ++k) {
                    if (toks[k] == "-supply_expr" && k + 1 < toks.size()) {
                        e.supply_expr = toks[++k];
                    } else if (toks[k] == "-logic_expr" && k + 1 < toks.size()) {
                        e.logic_expr = toks[++k];
                    } else if (toks[k] == "-simstate" && k + 1 < toks.size()) {
                        e.simstate              = parse_simstate(toks[++k]);
                        e.has_explicit_simstate = true;
                    } else if (toks[k] == "-illegal") {
                        e.illegal = true;
                    } else if (toks[k] == "-legal") {
                        e.illegal = false;
                    }
                }
                entries.push_back(std::move(e));
            }
        } else if (opt == "-transition" && i + 1 < objc) {
            transitions.push_back(parse_transition_obj(interp, objv[++i]));
        }
    }

    auto apply_entries = [&](std::map<std::string, upf_power_state_entry>& state_map) {
        for (const auto& e : entries) {
            auto& dst = state_map[e.name];
            dst.name = e.name;
            if (!e.supply_expr.empty()) dst.supply_expr = e.supply_expr;
            if (!e.logic_expr.empty()) dst.logic_expr = e.logic_expr;
            if (e.has_explicit_simstate) {
                dst.simstate              = e.simstate;
                dst.has_explicit_simstate = true;
            }
            if (e.illegal) dst.illegal = true;
        }
    };

    auto dot = target.find('.');
    const std::string base = (dot == std::string::npos) ? target : target.substr(0, dot);
    if (is_group || ctx->ir.power_state_groups.count(target)) {
        auto& grp = ctx->ir.power_state_groups[target];
        if (grp.name.empty()) grp.name = target;
        apply_entries(grp.states);
        for (const auto& tr : transitions) merge_transition(grp.transitions, tr);
    }
    if (is_supply || ctx->ir.supply_sets.count(target)) {
        auto& ss = ctx->ir.supply_sets[target];
        if (ss.name.empty()) ss.name = target;
        apply_entries(ss.states);
        for (const auto& tr : transitions) merge_transition(ss.transitions, tr);
    }
    if (ctx->ir.domains.count(base)) {
        auto& dom = ctx->ir.domains[base];
        apply_entries(dom.states);
        for (const auto& tr : transitions) merge_transition(dom.transitions, tr);
    }
    if (ctx->ir.psts.count(target)) {
        auto& pst = ctx->ir.psts[target];
        for (const auto& tr : transitions) merge_transition(pst.transitions, tr);
    }
    return TCL_OK;
}

int cmd_create_pst(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_pst requires table_name -supplies {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_pst_def pst;
    pst.name  = Tcl_GetString(objv[1]);
    pst.scope = ctx->current_scope;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-supplies" && i + 1 < objc) {
            for (const auto& s : split_tcl_list(interp, objv[++i])) {
                pst.supplies.push_back(resolve_scoped_supply_port(ctx, s));
            }
        }
    }
    ctx->ir.psts[pst.name] = std::move(pst);
    return TCL_OK;
}

int cmd_add_pst_state(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("add_pst_state requires state_name -pst table -state {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string state_name = Tcl_GetString(objv[1]);
    std::string pst_name;
    std::vector<std::string> row;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-pst" && i + 1 < objc) {
            pst_name = Tcl_GetString(objv[++i]);
        } else if (opt == "-state" && i + 1 < objc) {
            row = split_tcl_list(interp, objv[++i]);
        }
    }
    auto it = ctx->ir.psts.find(pst_name);
    if (it == ctx->ir.psts.end()) {
        std::string msg = "add_pst_state references unknown PST '" + pst_name + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    it->second.states[state_name] = std::move(row);
    return TCL_OK;
}

int cmd_add_pst_transition(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("add_pst_transition requires transition_name -pst table -from {...} -to {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_transition_def tr;
    tr.name = Tcl_GetString(objv[1]);
    std::string pst_name;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-pst" && i + 1 < objc) {
            pst_name = Tcl_GetString(objv[++i]);
        } else if (opt == "-from" && i + 1 < objc) {
            tr.from_states = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-to" && i + 1 < objc) {
            tr.to_states = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-transition" && i + 1 < objc) {
            auto pair = split_tcl_list(interp, objv[++i]);
            if (pair.size() >= 2) {
                tr.from_states = {pair[0]};
                tr.to_states   = {pair[1]};
            }
        } else if (opt == "-illegal") {
            tr.illegal = true;
        } else if (opt == "-legal") {
            tr.illegal = false;
        }
    }
    auto it = ctx->ir.psts.find(pst_name);
    if (it == ctx->ir.psts.end()) {
        std::string msg = "add_pst_transition references unknown PST '" + pst_name + "'";
        Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
        return TCL_ERROR;
    }
    merge_transition(it->second.transitions, tr);
    return TCL_OK;
}

int cmd_set_simstate_behavior(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_simstate_behavior requires ENABLE or DISABLE"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_simstate_behavior_def sb;
    const std::string mode = to_upper(Tcl_GetString(objv[1]));
    if (mode == "DISABLE" || mode == "OFF" || mode == "0" || mode == "FALSE") {
        sb.enable = false;
    } else {
        sb.enable = true;
    }
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            sb.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-model" && i + 1 < objc) {
            sb.model = Tcl_GetString(objv[++i]);
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                sb.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                sb.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        }
    }
    ctx->ir.simstate_behaviors.push_back(std::move(sb));
    return TCL_OK;
}

bool parse_corruption_mode(const std::string& raw, corruption_control_e& out) {
    const std::string u = to_upper(raw);
    if (u == "ALL" || u == "CORRUPT_ALL" || u == "ENABLE") {
        out = corruption_control_e::ALL;
        return true;
    }
    if (u == "REGISTER_ONLY" || u == "SEQUENTIAL_ONLY" || u == "CORRUPT_REGISTER_ONLY") {
        out = corruption_control_e::REGISTER_ONLY;
        return true;
    }
    if (u == "COMBINATIONAL_ONLY" || u == "CORRUPT_COMBINATIONAL_ONLY") {
        out = corruption_control_e::COMBINATIONAL_ONLY;
        return true;
    }
    if (u == "NONE" || u == "DISABLE" || u == "CORRUPT_NONE") {
        out = corruption_control_e::NONE;
        return true;
    }
    return false;
}

int cmd_sim_corruption_control(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>(
            "sim_corruption_control requires {ALL|REGISTER_ONLY|COMBINATIONAL_ONLY|NONE}"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_corruption_control_def cc;
    bool has_mode = false;
    int i = 1;
    std::string first = Tcl_GetString(objv[1]);
    if (!first.empty() && first[0] != '-') {
        if (!parse_corruption_mode(first, cc.mode)) {
            std::string msg = "sim_corruption_control: unknown mode '" + first + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        has_mode = true;
        ++i;
    }
    for (; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if ((opt == "-capability" || opt == "-corruption_type") && i + 1 < objc) {
            std::string m = Tcl_GetString(objv[++i]);
            if (!parse_corruption_mode(m, cc.mode)) {
                std::string msg = "sim_corruption_control: unknown mode '" + m + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
            has_mode = true;
        } else if (opt == "-domain" && i + 1 < objc) {
            cc.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-model" && i + 1 < objc) {
            cc.model = Tcl_GetString(objv[++i]);
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                cc.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                cc.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        }
    }
    if (!has_mode) {
        Tcl_SetResult(interp, const_cast<char*>(
            "sim_corruption_control requires a corruption mode"), TCL_STATIC);
        return TCL_ERROR;
    }
    ctx->ir.corruption_controls.push_back(std::move(cc));
    return TCL_OK;
}

int cmd_set_retention_elements(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>(
            "set_retention_elements requires list_name -elements {...}"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_retention_elements_def rel;
    rel.name = Tcl_GetString(objv[1]);
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                rel.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                rel.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if ((opt == "-applies_to" || opt == "-retention_purpose") && i + 1 < objc) {
            ++i; // UPF 3.1 retention purpose/applies_to metadata accepted
        }
    }
    ctx->ir.retention_element_lists[rel.name] = std::move(rel);
    Tcl_SetObjResult(interp, objv[1]);
    return TCL_OK;
}

int cmd_set_inrush_limit(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>(
            "set_inrush_limit requires max_concurrent [-supply <net>] [-domain <dom>]"), TCL_STATIC);
        return TCL_ERROR;
    }
    upf_inrush_limit_def lim;
    bool has_limit = false;
    int i = 1;
    std::string first = Tcl_GetString(objv[1]);
    if (!first.empty() && first[0] != '-') {
        char* end = nullptr;
        const unsigned long v = std::strtoul(first.c_str(), &end, 0);
        if (!end || *end != '\0') {
            std::string msg = "set_inrush_limit: invalid integer '" + first + "'";
            Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
            return TCL_ERROR;
        }
        lim.max_concurrent = static_cast<std::size_t>(v);
        has_limit = true;
        ++i;
    }
    for (; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-max_concurrent" && i + 1 < objc) {
            char* end = nullptr;
            std::string s = Tcl_GetString(objv[++i]);
            const unsigned long v = std::strtoul(s.c_str(), &end, 0);
            if (!end || *end != '\0') {
                std::string msg = "set_inrush_limit: invalid -max_concurrent '" + s + "'";
                Tcl_SetObjResult(interp, Tcl_NewStringObj(msg.c_str(), -1));
                return TCL_ERROR;
            }
            lim.max_concurrent = static_cast<std::size_t>(v);
            has_limit = true;
        } else if (opt == "-supply" && i + 1 < objc) {
            lim.supply_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-domain" && i + 1 < objc) {
            lim.domain = Tcl_GetString(objv[++i]);
        }
    }
    if (!has_limit) {
        Tcl_SetResult(interp, const_cast<char*>(
            "set_inrush_limit requires a max_concurrent integer"), TCL_STATIC);
        return TCL_ERROR;
    }
    ctx->ir.inrush_limits.push_back(std::move(lim));
    return TCL_OK;
}

int cmd_set_isolation(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_isolation requires strategy_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string name = Tcl_GetString(objv[1]);
    auto& iso = ctx->ir.isolations[name];
    iso.name = name;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            iso.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-isolation_supply_set" && i + 1 < objc) {
            iso.isolation_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-isolation_power_net" && i + 1 < objc) {
            iso.isolation_power_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-isolation_ground_net" && i + 1 < objc) {
            iso.isolation_ground_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-source" && i + 1 < objc) {
            iso.source_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-sink" && i + 1 < objc) {
            iso.sink_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-clamp_value" && i + 1 < objc) {
            iso.clamp_value = parse_clamp(Tcl_GetString(objv[++i]));
        } else if (opt == "-applies_to" && i + 1 < objc) {
            iso.applies_to = parse_applies_to(Tcl_GetString(objv[++i]));
        } else if (opt == "-location" && i + 1 < objc) {
            iso.location              = parse_location(Tcl_GetString(objv[++i]));
            iso.has_explicit_location = true;
        } else if (opt == "-diff_supply_only" && i + 1 < objc) {
            std::string b = to_lower(Tcl_GetString(objv[++i]));
            iso.diff_supply_only = (b == "true" || b == "1");
        } else if (opt == "-no_isolation") {
            iso.no_isolation = true;
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                iso.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                iso.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-isolation_signal" && i + 1 < objc) {
            iso.isolation_signal = upf_design_intent::normalize_path(Tcl_GetString(objv[++i]), ctx->current_scope);
        } else if (opt == "-isolation_sense" && i + 1 < objc) {
            iso.isolation_sense = parse_sense(Tcl_GetString(objv[++i]));
        }
    }
    return TCL_OK;
}

int cmd_set_isolation_control(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_isolation_control requires strategy_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string name = Tcl_GetString(objv[1]);
    auto& iso = ctx->ir.isolations[name];
    if (iso.name.empty()) iso.name = name;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            iso.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-isolation_signal" && i + 1 < objc) {
            iso.isolation_signal = upf_design_intent::normalize_path(Tcl_GetString(objv[++i]), ctx->current_scope);
        } else if (opt == "-isolation_sense" && i + 1 < objc) {
            iso.isolation_sense = parse_sense(Tcl_GetString(objv[++i]));
        } else if (opt == "-location" && i + 1 < objc) {
            iso.location              = parse_location(Tcl_GetString(objv[++i]));
            iso.has_explicit_location = true;
        }
    }
    return TCL_OK;
}

int cmd_set_retention(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_retention requires strategy_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string name = Tcl_GetString(objv[1]);
    auto& ret = ctx->ir.retentions[name];
    ret.name = name;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            ret.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-retention_supply_set" && i + 1 < objc) {
            ret.retention_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-retention_power_net" && i + 1 < objc) {
            ret.retention_power_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-retention_ground_net" && i + 1 < objc) {
            ret.retention_ground_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                if (ctx->ir.retention_element_lists.count(el)) {
                    ret.elements.push_back(el);
                } else {
                    ret.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
                }
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                ret.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-save_signal" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (!v.empty()) ret.save_signal = upf_design_intent::normalize_path(v[0], ctx->current_scope);
            if (v.size() >= 2) ret.save_sense = parse_sense(v[1]);
        } else if (opt == "-restore_signal" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (!v.empty()) ret.restore_signal = upf_design_intent::normalize_path(v[0], ctx->current_scope);
            if (v.size() >= 2) ret.restore_sense = parse_sense(v[1]);
        } else if (opt == "-save_condition" && i + 1 < objc) {
            ret.save_condition = Tcl_GetString(objv[++i]);
        } else if (opt == "-restore_condition" && i + 1 < objc) {
            ret.restore_condition = Tcl_GetString(objv[++i]);
        } else if (opt == "-retention_condition" && i + 1 < objc) {
            ret.retention_condition = Tcl_GetString(objv[++i]);
        } else if (opt == "-use_retention_as_primary") {
            ret.use_retention_as_primary = true;
        }
    }
    return TCL_OK;
}

int cmd_set_retention_control(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_retention_control requires strategy_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string name = Tcl_GetString(objv[1]);
    auto& ret = ctx->ir.retentions[name];
    if (ret.name.empty()) ret.name = name;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            ret.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-save_signal" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (!v.empty()) ret.save_signal = upf_design_intent::normalize_path(v[0], ctx->current_scope);
            if (v.size() >= 2) ret.save_sense = parse_sense(v[1]);
        } else if (opt == "-restore_signal" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (!v.empty()) ret.restore_signal = upf_design_intent::normalize_path(v[0], ctx->current_scope);
            if (v.size() >= 2) ret.restore_sense = parse_sense(v[1]);
        } else if (opt == "-save_condition" && i + 1 < objc) {
            ret.save_condition = Tcl_GetString(objv[++i]);
        } else if (opt == "-restore_condition" && i + 1 < objc) {
            ret.restore_condition = Tcl_GetString(objv[++i]);
        } else if (opt == "-retention_condition" && i + 1 < objc) {
            ret.retention_condition = Tcl_GetString(objv[++i]);
        }
    }
    return TCL_OK;
}

int cmd_set_level_shifter(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("set_level_shifter requires strategy_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    const std::string name = Tcl_GetString(objv[1]);
    auto& ls = ctx->ir.level_shifters[name];
    ls.name = name;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-domain" && i + 1 < objc) {
            ls.domain = Tcl_GetString(objv[++i]);
        } else if (opt == "-source" && i + 1 < objc) {
            ls.source_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-sink" && i + 1 < objc) {
            ls.sink_supply_set = Tcl_GetString(objv[++i]);
        } else if (opt == "-applies_to" && i + 1 < objc) {
            ls.applies_to = parse_applies_to(Tcl_GetString(objv[++i]));
        } else if (opt == "-location" && i + 1 < objc) {
            ls.location = parse_location(Tcl_GetString(objv[++i]));
        } else if (opt == "-rule" && i + 1 < objc) {
            std::string r = to_lower(Tcl_GetString(objv[++i]));
            if (r == "low_to_high") ls.rule = ls_rule_e::LOW_TO_HIGH;
            else if (r == "high_to_low") ls.rule = ls_rule_e::HIGH_TO_LOW;
            else ls.rule = ls_rule_e::BOTH;
        } else if (opt == "-threshold" && i + 1 < objc) {
            ls.threshold_uv = supply_net_type::volts_to_uv(std::strtod(Tcl_GetString(objv[++i]), nullptr));
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                ls.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-exclude_elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                ls.exclude_elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        }
    }
    return TCL_OK;
}

int cmd_set_port_attributes(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    upf_port_attribute_def pa;
    for (int i = 1; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-ports" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                pa.ports.push_back(upf_design_intent::normalize_path(p, ctx->current_scope));
            }
        } else if (opt == "-elements" && i + 1 < objc) {
            for (const auto& el : split_tcl_list(interp, objv[++i])) {
                pa.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
            }
        } else if (opt == "-domains" && i + 1 < objc) {
            pa.domains = split_tcl_list(interp, objv[++i]);
        } else if (opt == "-model" && i + 1 < objc) {
            pa.model = Tcl_GetString(objv[++i]);
        } else if (opt == "-applies_to" && i + 1 < objc) {
            pa.applies_to = parse_applies_to(Tcl_GetString(objv[++i]));
        } else if (opt == "-driver_supply" && i + 1 < objc) {
            pa.driver_supply = Tcl_GetString(objv[++i]);
        } else if (opt == "-receiver_supply" && i + 1 < objc) {
            pa.receiver_supply = Tcl_GetString(objv[++i]);
        } else if (opt == "-clamp_value" && i + 1 < objc) {
            pa.clamp_value     = parse_clamp(Tcl_GetString(objv[++i]));
            pa.has_clamp_value = true;
        } else if (opt == "-is_isolated" && i + 1 < objc) {
            std::string b = to_lower(Tcl_GetString(objv[++i]));
            pa.is_isolated     = (b == "true" || b == "1");
            pa.has_is_isolated = true;
        }
    }
    ctx->ir.port_attributes.push_back(std::move(pa));
    return TCL_OK;
}

int cmd_find_objects(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    std::string scope_arg = ".";
    std::string pattern   = "*";
    std::string obj_type  = "any";
    std::string direction = "any";
    bool transitive       = false;
    bool ignore_case      = false;

    int idx = 1;
    if (idx < objc) {
        std::string first = Tcl_GetString(objv[idx]);
        if (!first.empty() && first[0] != '-') {
            scope_arg = first;
            ++idx;
        }
    }
    for (; idx < objc; ++idx) {
        std::string opt = Tcl_GetString(objv[idx]);
        if (opt == "-pattern" && idx + 1 < objc) {
            pattern = Tcl_GetString(objv[++idx]);
        } else if (opt == "-object_type" && idx + 1 < objc) {
            obj_type = to_lower(Tcl_GetString(objv[++idx]));
        } else if (opt == "-direction" && idx + 1 < objc) {
            direction = to_lower(Tcl_GetString(objv[++idx]));
        } else if (opt == "-transitive" && idx + 1 < objc) {
            std::string b = to_lower(Tcl_GetString(objv[++idx]));
            transitive = (b == "true" || b == "1" || b == "yes");
        } else if (opt == "-ignore_case") {
            ignore_case = true;
        }
    }

    const std::string search_scope = upf_design_intent::normalize_path(scope_arg, ctx->current_scope);
    std::string norm_pat = pattern;
    std::replace(norm_pat.begin(), norm_pat.end(), '/', '.');

    const auto& tops = sc_core::sc_get_top_level_objects();
    const auto& ext_vars = sclp_simcontext::instance().external_vars();
    const auto& mem_arrs = sclp_simcontext::instance().memory_arrays();

    // Deferred glob fallback when load_upf is called prior to sc_module / Verilator instantiation
    if (tops.empty() && ext_vars.empty() && mem_arrs.empty()) {
        std::string deferred = search_scope.empty() ? norm_pat : (search_scope + "." + norm_pat);
        if (transitive && norm_pat.find('*') != 0) {
            deferred = search_scope.empty() ? ("*" + norm_pat) : (search_scope + ".*" + norm_pat);
        }
        Tcl_Obj* list_obj = Tcl_NewListObj(0, nullptr);
        Tcl_ListObjAppendElement(interp, list_obj, Tcl_NewStringObj(deferred.c_str(), -1));
        Tcl_SetObjResult(interp, list_obj);
        return TCL_OK;
    }

    auto match_str = [&](std::string cand, std::string pat) -> bool {
        if (ignore_case) {
            cand = to_lower(cand);
            pat  = to_lower(pat);
        }
        return upf_design_intent::glob_match(pat, cand);
    };

    auto in_scope = [&](std::string_view full_path, std::string& rel_out) -> bool {
        std::string norm_full = upf_design_intent::normalize_path(full_path);
        // Try matching with or without top wrapper instance name
        std::vector<std::string> candidates{norm_full};
        auto dot = norm_full.find('.');
        if (dot != std::string::npos) {
            candidates.push_back(norm_full.substr(dot + 1));
            if (!ctx->ir.design_top.empty()) {
                candidates.push_back(ctx->ir.design_top + "." + norm_full.substr(dot + 1));
            }
        }
        for (const auto& c : candidates) {
            if (search_scope.empty() || search_scope == ctx->ir.design_top) {
                if (c == search_scope) continue;
                std::string sub = c;
                if (!search_scope.empty() && c.size() > search_scope.size() + 1 &&
                    c.compare(0, search_scope.size(), search_scope) == 0 &&
                    c[search_scope.size()] == '.')
                {
                    sub = c.substr(search_scope.size() + 1);
                }
                if (!transitive && sub.find('.') != std::string::npos) continue;
                rel_out = sub;
                return true;
            }
            if (c.size() > search_scope.size() + 1 &&
                c.compare(0, search_scope.size(), search_scope) == 0 &&
                c[search_scope.size()] == '.')
            {
                std::string sub = c.substr(search_scope.size() + 1);
                if (!transitive && sub.find('.') != std::string::npos) continue;
                rel_out = sub;
                return true;
            }
        }
        return false;
    };

    std::vector<std::string> results;
    std::function<void(sc_core::sc_object*)> visit = [&](sc_core::sc_object* o) {
        if (!o) return;
        const bool is_mod  = (dynamic_cast<sc_core::sc_module*>(o) != nullptr);
        const bool is_port = (dynamic_cast<sc_core::sc_port_base*>(o) != nullptr);
        const bool is_clk  = (dynamic_cast<sc_core::sc_clock*>(o) != nullptr);
        const bool is_sig  = (!is_clk && dynamic_cast<sc_core::sc_signal_channel*>(o) != nullptr);

        bool kind_ok = false;
        if (obj_type == "any") kind_ok = (is_mod || is_port || is_sig);
        else if (obj_type == "inst" || obj_type == "model") kind_ok = is_mod;
        else if (obj_type == "port") kind_ok = is_port;
        else if (obj_type == "net" || obj_type == "reg" || obj_type == "signal") kind_ok = is_sig;

        if (kind_ok && is_port && direction != "any") {
            const std::string_view k = o->kind();
            if (direction == "in" && k != "sc_in") kind_ok = false;
            else if (direction == "out" && k != "sc_out") kind_ok = false;
            else if (direction == "inout" && k != "sc_inout") kind_ok = false;
        }

        if (kind_ok) {
            std::string rel;
            if (in_scope(o->name(), rel)) {
                const std::string leaf = o->basename();
                if (match_str(leaf, norm_pat) || match_str(rel, norm_pat)) {
                    results.emplace_back(o->name());
                }
            }
        }
        for (auto* ch : o->get_child_objects()) {
            visit(ch);
        }
    };

    for (auto* top : tops) {
        visit(top);
    }

    if (obj_type == "any" || obj_type == "net" || obj_type == "reg" || obj_type == "signal") {
        for (const auto& ev : ext_vars) {
            std::string rel;
            if (in_scope(ev.hier_path, rel)) {
                auto dot = rel.rfind('.');
                std::string leaf = (dot == std::string::npos) ? rel : rel.substr(dot + 1);
                if (match_str(leaf, norm_pat) || match_str(rel, norm_pat)) {
                    results.push_back(upf_design_intent::normalize_path(ev.hier_path));
                }
            }
        }
        for (const auto& ma : mem_arrs) {
            std::string rel;
            if (in_scope(ma.hier_path, rel)) {
                auto dot = rel.rfind('.');
                std::string leaf = (dot == std::string::npos) ? rel : rel.substr(dot + 1);
                if (match_str(leaf, norm_pat) || match_str(rel, norm_pat)) {
                    results.push_back(upf_design_intent::normalize_path(ma.hier_path));
                }
            }
        }
    }

    Tcl_Obj* list_obj = Tcl_NewListObj(0, nullptr);
    for (const auto& r : results) {
        Tcl_ListObjAppendElement(interp, list_obj, Tcl_NewStringObj(r.c_str(), -1));
    }
    Tcl_SetObjResult(interp, list_obj);
    return TCL_OK;
}

void register_upf_commands(Tcl_Interp* interp, upf_eval_ctx* ctx) {
    struct entry { const char* name; Tcl_ObjCmdProc* proc; };
    const entry cmds[] = {
        {"upf_version",           cmd_upf_version},
        {"name_format",           cmd_name_format},
        {"set_design_top",        cmd_set_design_top},
        {"set_scope",             cmd_set_scope},
        {"load_upf",              cmd_load_upf},
        {"find_objects",          cmd_find_objects},
        {"create_power_domain",   cmd_create_power_domain},
        {"create_supply_port",    cmd_create_supply_port},
        {"create_supply_net",     cmd_create_supply_net},
        {"connect_supply_net",    cmd_connect_supply_net},
        {"create_supply_set",     cmd_create_supply_set},
        {"associate_supply_set",  cmd_associate_supply_set},
        {"set_domain_supply_net", cmd_set_domain_supply_net},
        {"create_power_switch",   cmd_create_power_switch},
        {"add_port_state",           cmd_add_port_state},
        {"create_power_state_group", cmd_create_power_state_group},
        {"add_power_state",          cmd_add_power_state},
        {"create_pst",               cmd_create_pst},
        {"add_pst_state",            cmd_add_pst_state},
        {"add_pst_transition",       cmd_add_pst_transition},
        {"set_isolation",            cmd_set_isolation},
        {"set_isolation_control",    cmd_set_isolation_control},
        {"set_retention",            cmd_set_retention},
        {"set_retention_control",    cmd_set_retention_control},
        {"set_retention_elements",   cmd_set_retention_elements},
        {"set_level_shifter",        cmd_set_level_shifter},
        {"set_port_attributes",      cmd_set_port_attributes},
        {"set_simstate_behavior",    cmd_set_simstate_behavior},
        {"sim_corruption_control",   cmd_sim_corruption_control},
        {"set_inrush_limit",         cmd_set_inrush_limit},
    };
    for (const auto& c : cmds) {
        Tcl_CreateObjCommand(interp, c.name, c.proc, static_cast<ClientData>(ctx), nullptr);
    }
}

int get_tcl_err_line(Tcl_Interp* interp) {
#if (TCL_MAJOR_VERSION > 8) || (TCL_MAJOR_VERSION == 8 && TCL_MINOR_VERSION >= 6)
    return Tcl_GetErrorLine(interp);
#else
    return interp ? interp->errorLine : 0;
#endif
}

} // namespace

bool sclp_tcl_loader::load_file(const std::string& filepath, upf_design_intent& out_ir, std::string* err_out) {
    Tcl_Interp* interp = Tcl_CreateInterp();
    if (!interp) {
        if (err_out) *err_out = "Tcl_CreateInterp failed";
        return false;
    }
    upf_eval_ctx ctx{out_ir, "", std::filesystem::path(filepath).parent_path()};
    register_upf_commands(interp, &ctx);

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
    return true;
}

bool sclp_tcl_loader::load_string(std::string_view upf_script, upf_design_intent& out_ir, std::string* err_out) {
    Tcl_Interp* interp = Tcl_CreateInterp();
    if (!interp) {
        if (err_out) *err_out = "Tcl_CreateInterp failed";
        return false;
    }
    upf_eval_ctx ctx{out_ir, "", {}};
    register_upf_commands(interp, &ctx);

    std::string buf(upf_script);
    const int rc = Tcl_Eval(interp, buf.c_str());
    if (rc != TCL_OK) {
        std::ostringstream oss;
        oss << "<upf_string>:" << get_tcl_err_line(interp) << ": " << Tcl_GetStringResult(interp);
        if (err_out) *err_out = oss.str();
        SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, oss.str().c_str());
        Tcl_DeleteInterp(interp);
        return false;
    }
    Tcl_DeleteInterp(interp);
    return true;
}

#else

bool sclp_tcl_loader::load_file(const std::string&, upf_design_intent&, std::string* err_out) {
    if (err_out) *err_out = "SCLP built without Tcl backend";
    SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, "SCLP built without Tcl backend");
    return false;
}

bool sclp_tcl_loader::load_string(std::string_view, upf_design_intent&, std::string* err_out) {
    if (err_out) *err_out = "SCLP built without Tcl backend";
    SC_REPORT_ERROR(SCLP_ID_UPF_PARSE_, "SCLP built without Tcl backend");
    return false;
}

#endif // SCLP_ENABLE_TCL_BACKEND

} // namespace sc_lp
