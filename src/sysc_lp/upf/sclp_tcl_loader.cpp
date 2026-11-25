/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/upf/sclp_tcl_loader.h"
#include "sysc_lp/utils/sclp_report_ids.h"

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
    return clamp_value_e::ZERO;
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

int cmd_create_supply_net(ClientData cd, Tcl_Interp* interp, int objc, Tcl_Obj* const objv[]) {
    auto* ctx = static_cast<upf_eval_ctx*>(cd);
    if (objc < 2) {
        Tcl_SetResult(interp, const_cast<char*>("create_supply_net requires net_name"), TCL_STATIC);
        return TCL_ERROR;
    }
    std::string raw_name = Tcl_GetString(objv[1]);
    std::string scope    = ctx->current_scope;
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if ((opt == "-domain" || opt == "-resolve") && i + 1 < objc) {
            ++i;
        }
    }
    const std::string full = upf_design_intent::normalize_path(raw_name, scope);
    ctx->ir.supply_nets[raw_name] = upf_supply_net_def{raw_name, scope};
    if (full != raw_name) {
        ctx->ir.supply_nets[full] = upf_supply_net_def{full, scope};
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
    conn.net_name = Tcl_GetString(objv[1]);
    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-ports" && i + 1 < objc) {
            for (const auto& p : split_tcl_list(interp, objv[++i])) {
                conn.port_names.push_back(p);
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
                if (fn[0] == "power") ss.power_net = fn[1];
                else if (fn[0] == "ground") ss.ground_net = fn[1];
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
            dom.primary_power_net = Tcl_GetString(objv[++i]);
        } else if (opt == "-primary_ground_net" && i + 1 < objc) {
            dom.primary_ground_net = Tcl_GetString(objv[++i]);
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
            if (v.size() >= 2) sw.input_supply_port = {v[0], v[1]};
        } else if (opt == "-output_supply_port" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) sw.output_supply_port = {v[0], v[1]};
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
        } else if (opt == "-on_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 3) {
                sw.on_states.push_back(upf_switch_on_state{v[0], v[1], v[2]});
            }
        } else if (opt == "-off_state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                sw.off_states.push_back(upf_switch_off_state{v[0], v[1]});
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
    const std::string port_ref = Tcl_GetString(objv[1]);
    // Support both bare port name and switch_name/out_port_name
    auto& port = ctx->ir.supply_ports[port_ref];
    if (port.name.empty()) port.name = port_ref;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-state" && i + 1 < objc) {
            auto v = split_tcl_list(interp, objv[++i]);
            if (v.size() >= 2) {
                upf_port_state_def ps;
                ps.name = v[0];
                if (to_lower(v[1]) == "off") {
                    ps.state = supply_state_e::OFF;
                    ps.nom_voltage_uv = 0;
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
            }
        }
    }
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
    std::vector<upf_power_state_entry> entries;

    for (int i = 2; i < objc; ++i) {
        std::string opt = Tcl_GetString(objv[i]);
        if (opt == "-supply") {
            is_supply = true;
        } else if (opt == "-domain") {
            is_supply = false;
        } else if (opt == "-state" && i + 1 < objc) {
            auto toks = split_tcl_list(interp, objv[++i]);
            if (!toks.empty()) {
                upf_power_state_entry e;
                e.name = toks[0];
                for (size_t k = 1; k < toks.size(); ++k) {
                    if (toks[k] == "-supply_expr" && k + 1 < toks.size()) {
                        e.supply_expr = toks[++k];
                    } else if (toks[k] == "-simstate" && k + 1 < toks.size()) {
                        e.simstate = parse_simstate(toks[++k]);
                    }
                }
                entries.push_back(std::move(e));
            }
        }
    }

    auto dot = target.find('.');
    const std::string base = (dot == std::string::npos) ? target : target.substr(0, dot);
    if (is_supply || ctx->ir.supply_sets.count(target)) {
        auto& ss = ctx->ir.supply_sets[target];
        if (ss.name.empty()) ss.name = target;
        for (auto& e : entries) ss.states[e.name] = e;
    }
    if (ctx->ir.domains.count(base)) {
        for (auto& e : entries) ctx->ir.domains[base].states[e.name] = e;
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
            pst.supplies = split_tcl_list(interp, objv[++i]);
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
        } else if (opt == "-clamp_value" && i + 1 < objc) {
            iso.clamp_value = parse_clamp(Tcl_GetString(objv[++i]));
        } else if (opt == "-applies_to" && i + 1 < objc) {
            iso.applies_to = parse_applies_to(Tcl_GetString(objv[++i]));
        } else if (opt == "-location" && i + 1 < objc) {
            iso.location = parse_location(Tcl_GetString(objv[++i]));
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
            iso.location = parse_location(Tcl_GetString(objv[++i]));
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
                ret.elements.push_back(upf_design_intent::normalize_path(el, ctx->current_scope));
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
        }
    }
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
        {"create_power_domain",   cmd_create_power_domain},
        {"create_supply_port",    cmd_create_supply_port},
        {"create_supply_net",     cmd_create_supply_net},
        {"connect_supply_net",    cmd_connect_supply_net},
        {"create_supply_set",     cmd_create_supply_set},
        {"associate_supply_set",  cmd_associate_supply_set},
        {"set_domain_supply_net", cmd_set_domain_supply_net},
        {"create_power_switch",   cmd_create_power_switch},
        {"add_port_state",        cmd_add_port_state},
        {"add_power_state",       cmd_add_power_state},
        {"create_pst",            cmd_create_pst},
        {"add_pst_state",         cmd_add_pst_state},
        {"set_isolation",         cmd_set_isolation},
        {"set_isolation_control", cmd_set_isolation_control},
        {"set_retention",         cmd_set_retention},
        {"set_retention_control", cmd_set_retention_control},
        {"set_level_shifter",     cmd_set_level_shifter},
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
