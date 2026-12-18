/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_SUPPLY_UPF_PKG_H_INCLUDED_
#define SCLP_SUPPLY_UPF_PKG_H_INCLUDED_

#include "sysc_lp/datatypes/sclp_corrupt_policy.h"
#include "sysc_lp/datatypes/sclp_supply_types.h"
#include "sysc_lp/kernel/sclp_cmnhdr.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace sc_lp {
namespace upf {

#ifdef SCLP_DISABLE

inline bool load_upf(const std::string&) noexcept { return true; }
inline bool load_upf_string(std::string_view) noexcept { return true; }
inline bool load_cpf(const std::string&) noexcept { return true; }
inline bool load_cpf_string(std::string_view) noexcept { return true; }
inline bool is_enabled() noexcept { return false; }

inline bool supply_on(std::string_view, double = 1.0) noexcept { return true; }
inline bool supply_off(std::string_view) noexcept { return true; }
inline bool supply_partial_on(std::string_view, double = 0.5) noexcept { return true; }
inline bool supply_undetermined(std::string_view) noexcept { return true; }

inline supply_net_type get_supply_value(std::string_view) noexcept {
    return supply_net_type{supply_state_e::FULL_ON, 1'000'000};
}

inline simstate_e get_domain_simstate(std::string_view) noexcept {
    return simstate_e::NORMAL;
}

inline std::string get_active_pst_state(std::string_view = "") {
    return "DISABLED";
}

inline void set_corrupt_policy(corrupt_policy_e, uint64_t = 1ULL) noexcept {}
inline void set_ucis_output_path(std::string) noexcept {}
inline void set_inrush_limit(std::size_t, std::string_view = "", std::string_view = "") noexcept {}
inline std::size_t run_static_lint(bool = false) noexcept { return 0; }
inline std::size_t last_lint_count() noexcept { return 0; }

#else

SCLP_API bool load_upf(const std::string& filepath);
SCLP_API bool load_upf_string(std::string_view script);
SCLP_API bool load_cpf(const std::string& filepath);
SCLP_API bool load_cpf_string(std::string_view script);
SCLP_API bool is_enabled() noexcept;

SCLP_API bool supply_on(std::string_view net_or_port, double voltage_v = 1.0);
SCLP_API bool supply_off(std::string_view net_or_port);
SCLP_API bool supply_partial_on(std::string_view net_or_port, double voltage_v = 0.5);
SCLP_API bool supply_undetermined(std::string_view net_or_port);

SCLP_API supply_net_type get_supply_value(std::string_view net_or_port);
SCLP_API simstate_e      get_domain_simstate(std::string_view domain_name);
SCLP_API std::string     get_active_pst_state(std::string_view pst_name = "");

SCLP_API void        set_corrupt_policy(corrupt_policy_e policy, uint64_t seed = 1ULL) noexcept;
SCLP_API void        set_ucis_output_path(std::string path);
SCLP_API void        set_inrush_limit(std::size_t max_concurrent, std::string_view supply_net = "", std::string_view domain = "");
SCLP_API std::size_t run_static_lint(bool promote_to_error = false);
SCLP_API std::size_t last_lint_count() noexcept;

#endif // SCLP_DISABLE

} // namespace upf

namespace cpf {

#ifdef SCLP_DISABLE
inline bool load_cpf(const std::string&) noexcept { return true; }
inline bool load_cpf_file(const std::string&) noexcept { return true; }
inline bool parse_cpf_string(std::string_view) noexcept { return true; }
inline bool load_cpf_string(std::string_view) noexcept { return true; }
#else
SCLP_API bool load_cpf(const std::string& filepath);
SCLP_API bool load_cpf_file(const std::string& filepath);
SCLP_API bool parse_cpf_string(std::string_view script);
SCLP_API bool load_cpf_string(std::string_view script);
#endif

} // namespace cpf
} // namespace sc_lp

#endif /* SCLP_SUPPLY_UPF_PKG_H_INCLUDED_ */
