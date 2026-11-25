/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/supply/sclp_upf_pkg.h"
#include "sysc_lp/kernel/sclp_simcontext.h"

namespace sc_lp {
namespace upf {

#ifndef SCLP_DISABLE

bool load_upf(const std::string& filepath) {
    return sclp_simcontext::instance().load_upf_file(filepath);
}

bool load_upf_string(std::string_view script) {
    return sclp_simcontext::instance().load_upf_string(script);
}

bool is_enabled() noexcept {
    return sclp_simcontext::instance().is_enabled();
}

bool supply_on(std::string_view net_or_port, double voltage_v) {
    return sclp_simcontext::instance().set_supply(
        net_or_port, supply_state_e::FULL_ON, supply_net_type::volts_to_uv(voltage_v));
}

bool supply_off(std::string_view net_or_port) {
    return sclp_simcontext::instance().set_supply(net_or_port, supply_state_e::OFF, 0);
}

bool supply_partial_on(std::string_view net_or_port, double voltage_v) {
    return sclp_simcontext::instance().set_supply(
        net_or_port, supply_state_e::PARTIAL_ON, supply_net_type::volts_to_uv(voltage_v));
}

supply_net_type get_supply_value(std::string_view net_or_port) {
    return sclp_simcontext::instance().get_supply(net_or_port);
}

simstate_e get_domain_simstate(std::string_view domain_name) {
    return sclp_simcontext::instance().get_domain_simstate(domain_name);
}

std::string get_active_pst_state(std::string_view pst_name) {
    return sclp_simcontext::instance().get_active_pst_state(pst_name);
}

void set_corrupt_policy(corrupt_policy_e policy, uint64_t seed) noexcept {
    sclp_simcontext::instance().set_corrupt_policy(policy, seed);
}

#endif // SCLP_DISABLE

} // namespace upf
} // namespace sc_lp
