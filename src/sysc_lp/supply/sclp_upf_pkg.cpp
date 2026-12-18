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

bool load_cpf(const std::string& filepath) {
    return sclp_simcontext::instance().load_cpf_file(filepath);
}

bool load_cpf_string(std::string_view script) {
    return sclp_simcontext::instance().load_cpf_string(script);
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

bool supply_undetermined(std::string_view net_or_port) {
    return sclp_simcontext::instance().set_supply(net_or_port, supply_state_e::UNDETERMINED, 0);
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

void set_ucis_output_path(std::string path) {
    sclp_simcontext::instance().set_ucis_output_path(std::move(path));
}

void set_inrush_limit(std::size_t max_concurrent, std::string_view supply_net, std::string_view domain) {
    sclp_simcontext::instance().set_inrush_limit(max_concurrent, supply_net, domain);
}

std::size_t run_static_lint(bool promote_to_error) {
    return sclp_simcontext::instance().run_static_lint(promote_to_error);
}

std::size_t last_lint_count() noexcept {
    return sclp_simcontext::instance().last_lint_count();
}

#endif // SCLP_DISABLE

} // namespace upf

namespace cpf {

#ifndef SCLP_DISABLE

bool load_cpf(const std::string& filepath) {
    return sclp_simcontext::instance().load_cpf_file(filepath);
}

bool load_cpf_file(const std::string& filepath) {
    return sclp_simcontext::instance().load_cpf_file(filepath);
}

bool parse_cpf_string(std::string_view script) {
    return sclp_simcontext::instance().load_cpf_string(script);
}

bool load_cpf_string(std::string_view script) {
    return sclp_simcontext::instance().load_cpf_string(script);
}

#endif // SCLP_DISABLE

} // namespace cpf
} // namespace sc_lp

extern "C" {

SCLP_API uint8_t sclp_dpi_supply_on(const char* pad_name, double value) {
    if (!pad_name) return 0;
    return sc_lp::upf::supply_on(pad_name, value) ? 1u : 0u;
}

SCLP_API uint8_t sclp_dpi_supply_off(const char* pad_name) {
    if (!pad_name) return 0;
    return sc_lp::upf::supply_off(pad_name) ? 1u : 0u;
}

SCLP_API uint8_t sclp_dpi_supply_partial_on(const char* pad_name, double value) {
    if (!pad_name) return 0;
    return sc_lp::upf::supply_partial_on(pad_name, value) ? 1u : 0u;
}

SCLP_API uint8_t sclp_dpi_supply_undetermined(const char* pad_name) {
    if (!pad_name) return 0;
    return sc_lp::upf::supply_undetermined(pad_name) ? 1u : 0u;
}

SCLP_API int sclp_dpi_get_supply_state(const char* pad_name) {
    if (!pad_name) return static_cast<int>(sc_lp::supply_state_e::UNDETERMINED);
    return static_cast<int>(sc_lp::upf::get_supply_value(pad_name).state);
}

SCLP_API double sclp_dpi_get_supply_voltage(const char* pad_name) {
    if (!pad_name) return 0.0;
    return sc_lp::upf::get_supply_value(pad_name).voltage_v();
}

SCLP_API int sclp_dpi_get_domain_simstate(const char* domain_name) {
    if (!domain_name) return static_cast<int>(sc_lp::simstate_e::NORMAL);
    return static_cast<int>(sc_lp::upf::get_domain_simstate(domain_name));
}

} // extern "C"
