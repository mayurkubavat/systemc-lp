/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/tracing/sclp_trace.h"
#include "sysc_lp/kernel/sclp_simcontext.h"

#include <memory>
#include <string>
#include <vector>

namespace sc_lp {

namespace {

struct trace_probe_holder {
    struct net_probe {
        std::string net_name;
        double      voltage_v = 0.0;
        unsigned    state_code = 0;
    };
    struct dom_probe {
        std::string dom_name;
        unsigned    simstate_code = 0;
        bool        iso_active    = false;
        bool        ret_valid     = false;
    };

    std::vector<std::unique_ptr<net_probe>> nets;
    std::vector<std::unique_ptr<dom_probe>> doms;

    void refresh(const sclp_simcontext& ctx) {
        for (auto& np : nets) {
            const auto v = ctx.get_supply(np->net_name);
            np->voltage_v  = v.voltage_v();
            np->state_code = static_cast<unsigned>(v.state);
        }
        for (auto& dp : doms) {
            auto it = ctx.runtime_domains().find(dp->dom_name);
            if (it != ctx.runtime_domains().end()) {
                dp->simstate_code = static_cast<unsigned>(it->second->simstate);
                dp->iso_active    = it->second->iso_asserted;
                dp->ret_valid     = it->second->retention_valid;
            }
        }
    }
};

} // namespace

void sclp_trace_power(sc_core::sc_trace_file* tf) {
    if (!tf) return;
    auto& ctx = sclp_simcontext::instance();
    auto holder = std::make_shared<trace_probe_holder>();

    ctx.add_elaboration_hook([tf, holder](sclp_simcontext& c) {
        if (!c.is_enabled()) return;
        for (const auto& [name, val] : c.supply_values()) {
            auto p = std::make_unique<trace_probe_holder::net_probe>();
            p->net_name   = name;
            p->voltage_v  = val.voltage_v();
            p->state_code = static_cast<unsigned>(val.state);
            sc_core::sc_trace(tf, p->voltage_v, ("sclp." + name + ".V").c_str());
            sc_core::sc_trace(tf, p->state_code, ("sclp." + name + ".state").c_str());
            holder->nets.push_back(std::move(p));
        }
        for (const auto& [dname, dptr] : c.runtime_domains()) {
            auto p = std::make_unique<trace_probe_holder::dom_probe>();
            p->dom_name      = dname;
            p->simstate_code = static_cast<unsigned>(dptr->simstate);
            p->iso_active    = dptr->iso_asserted;
            p->ret_valid     = dptr->retention_valid;
            sc_core::sc_trace(tf, p->simstate_code, ("sclp." + dname + ".simstate").c_str());
            sc_core::sc_trace(tf, p->iso_active, ("sclp." + dname + ".iso").c_str());
            sc_core::sc_trace(tf, p->ret_valid, ("sclp." + dname + ".ret_valid").c_str());
            holder->doms.push_back(std::move(p));
        }
    });

    ctx.add_pre_timestep_hook([holder](sclp_simcontext& c) {
        holder->refresh(c);
    });
}

} // namespace sc_lp
