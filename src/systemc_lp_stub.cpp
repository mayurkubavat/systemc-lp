/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_stub.cpp -- Zero-overhead, zero-Tcl ABI-compatible stub library
                   (SystemC::sclp_stub) for swapping SCLP out at link time.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/supply/sclp_upf_pkg.h"
#include "sysc_lp/tracing/sclp_trace.h"
#include "sysc_lp/upf/sclp_cpf_parser.h"
#include "sysc_lp/upf/sclp_tcl_loader.h"

namespace sc_lp {

struct sclp_simcontext::impl {};

void upf_design_intent::clear() {}
void upf_design_intent::expand_retention_strategy(
    const upf_retention_def&  rdef,
    std::vector<std::string>& elements_out,
    std::vector<std::string>& exclude_out) const
{
    elements_out = rdef.elements;
    exclude_out  = rdef.exclude_elements;
}
std::string upf_design_intent::normalize_path(std::string_view raw, std::string_view) {
    return std::string(raw);
}
bool upf_design_intent::glob_match(std::string_view, std::string_view) noexcept {
    return false;
}
std::string upf_design_intent::strip_bit_slice(std::string_view path, int* msb_out, int* lsb_out) {
    if (msb_out) *msb_out = -1;
    if (lsb_out) *lsb_out = -1;
    return std::string(path);
}

bool sclp_tcl_loader::load_file(const std::string&, upf_design_intent&, std::string*) { return true; }
bool sclp_tcl_loader::load_string(std::string_view, upf_design_intent&, std::string*) { return true; }
bool sclp_cpf_parser::load_file(const std::string&, upf_design_intent&, std::string*) { return true; }
bool sclp_cpf_parser::parse_string(std::string_view, upf_design_intent&, std::string*) { return true; }

sclp_simcontext& sclp_simcontext::instance() {
    static sclp_simcontext ctx;
    return ctx;
}

sclp_simcontext::sclp_simcontext() : m_impl(std::make_unique<impl>()) {}
sclp_simcontext::~sclp_simcontext() = default;

bool sclp_simcontext::load_upf_file(const std::string&) { return true; }
bool sclp_simcontext::load_upf_string(std::string_view) { return true; }
bool sclp_simcontext::load_cpf_file(const std::string&) { return true; }
bool sclp_simcontext::load_cpf_string(std::string_view) { return true; }
void sclp_simcontext::reset() {}
void sclp_simcontext::elaborate_external() {}
void sclp_simcontext::reset_for_next_sim() {}
void sclp_simcontext::set_corrupt_policy(corrupt_policy_e pol, uint64_t s) noexcept {
    m_corrupt_policy = pol;
    m_seed           = s;
}
void sclp_simcontext::set_lint_mode(lint_mode_e mode) noexcept { m_lint_mode = mode; }
size_t sclp_simcontext::run_static_lint(bool) { return 0; }
void sclp_simcontext::set_inrush_limit(size_t, std::string_view, std::string_view) {}
bool sclp_simcontext::set_supply(std::string_view, supply_state_e, int32_t) { return true; }
supply_net_type sclp_simcontext::get_supply(std::string_view) const {
    return supply_net_type{supply_state_e::FULL_ON, 1'000'000};
}
simstate_e sclp_simcontext::get_domain_simstate(std::string_view) const { return simstate_e::NORMAL; }
std::string sclp_simcontext::get_active_pst_state(std::string_view) const { return "STUB_DISABLED"; }
std::string sclp_simcontext::get_active_supply_set_state(std::string_view) const { return {}; }
bool sclp_simcontext::is_element_retained(std::string_view, std::string*) const { return false; }
std::string sclp_simcontext::find_domain_for_path(std::string_view) const { return {}; }

void sclp_simcontext::add_elaboration_hook(elab_hook_fn) {}
void sclp_simcontext::add_domain_observer(domain_event_fn) {}
void sclp_simcontext::add_pre_timestep_hook(timestep_hook_fn) {}
void sclp_simcontext::add_pre_stop_hook(timestep_hook_fn) {}
void sclp_simcontext::add_persistent_elaboration_hook(elab_hook_fn) {}
void sclp_simcontext::add_persistent_domain_observer(domain_event_fn) {}
void sclp_simcontext::add_persistent_pre_timestep_hook(timestep_hook_fn) {}
void sclp_simcontext::add_persistent_pre_stop_hook(timestep_hook_fn) {}
void sclp_simcontext::add_persistent_reset_hook(elab_hook_fn) {}
void sclp_simcontext::notify_domain_observers(const sclp_runtime_domain&, domain_event_e) {}
void sclp_simcontext::register_external_var(external_var_ops) {}
void sclp_simcontext::register_memory_array(memory_array_ops) {}
void sclp_simcontext::stage_callback(const sc_core::sc_stage&) {}
void sclp_simcontext::evaluate_power_network() {}

void sclp_trace_power(sc_core::sc_trace_file*) {}

namespace upf {
bool load_upf(const std::string&) { return true; }
bool load_upf_string(std::string_view) { return true; }
bool load_cpf(const std::string&) { return true; }
bool load_cpf_string(std::string_view) { return true; }
bool is_enabled() noexcept { return false; }
bool supply_on(std::string_view, double) { return true; }
bool supply_off(std::string_view) { return true; }
bool supply_partial_on(std::string_view, double) { return true; }
bool supply_undetermined(std::string_view) { return true; }
supply_net_type get_supply_value(std::string_view) {
    return supply_net_type{supply_state_e::FULL_ON, 1'000'000};
}
simstate_e get_domain_simstate(std::string_view) { return simstate_e::NORMAL; }
std::string get_active_pst_state(std::string_view) { return "STUB_DISABLED"; }
void set_corrupt_policy(corrupt_policy_e, uint64_t) noexcept {}
void set_ucis_output_path(std::string) {}
void set_inrush_limit(std::size_t, std::string_view, std::string_view) {}
std::size_t run_static_lint(bool) { return 0; }
std::size_t last_lint_count() noexcept { return 0; }
} // namespace upf

namespace cpf {
bool load_cpf(const std::string&) { return true; }
bool load_cpf_file(const std::string&) { return true; }
bool parse_cpf_string(std::string_view) { return true; }
bool load_cpf_string(std::string_view) { return true; }
} // namespace cpf

} // namespace sc_lp

extern "C" {
SCLP_API uint8_t sclp_dpi_supply_on(const char*, double) { return 1u; }
SCLP_API uint8_t sclp_dpi_supply_off(const char*) { return 1u; }
SCLP_API uint8_t sclp_dpi_supply_partial_on(const char*, double) { return 1u; }
SCLP_API uint8_t sclp_dpi_supply_undetermined(const char*) { return 1u; }
SCLP_API int sclp_dpi_get_supply_state(const char*) { return static_cast<int>(sc_lp::supply_state_e::FULL_ON); }
SCLP_API double sclp_dpi_get_supply_voltage(const char*) { return 1.0; }
SCLP_API int sclp_dpi_get_domain_simstate(const char*) { return static_cast<int>(sc_lp::simstate_e::NORMAL); }
} // extern "C"
