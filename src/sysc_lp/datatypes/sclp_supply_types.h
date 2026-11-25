/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_DATATYPES_SUPPLY_TYPES_H_INCLUDED_
#define SCLP_DATATYPES_SUPPLY_TYPES_H_INCLUDED_

#include "sysc_lp/kernel/sclp_cmnhdr.h"

#include <cmath>
#include <cstdint>
#include <ostream>
#include <string_view>

namespace sc_lp {

enum class supply_state_e : uint8_t {
    OFF          = 0,
    UNDETERMINED = 1,
    PARTIAL_ON   = 2,
    FULL_ON      = 3
};

enum class simstate_e : uint8_t {
    NORMAL                  = 0,
    CORRUPT                 = 1,
    CORRUPT_ON_ACTIVITY     = 2,
    CORRUPT_STATE_ON_CHANGE = 3
};

enum class clamp_value_e : uint8_t {
    ZERO   = 0,
    ONE    = 1,
    LATCH  = 2,
    HIGH_Z = 3
};

enum class supply_resolve_e : uint8_t {
    UNRESOLVED       = 0,
    ONE_HOT          = 1,
    PARALLEL         = 2,
    PARALLEL_ONE_HOT = 3
};

enum class location_e : uint8_t {
    SELF      = 0,
    PARENT    = 1,
    FANOUT    = 2,
    AUTOMATIC = 3
};

enum class applies_to_e : uint8_t {
    OUTPUTS = 0,
    INPUTS  = 1,
    BOTH    = 2
};

enum class ls_rule_e : uint8_t {
    BOTH        = 0,
    LOW_TO_HIGH = 1,
    HIGH_TO_LOW = 2
};

struct supply_net_type {
    supply_state_e state      = supply_state_e::UNDETERMINED;
    int32_t        voltage_uv = 0;

    constexpr bool is_on() const noexcept {
        return state == supply_state_e::FULL_ON;
    }

    constexpr double voltage_v() const noexcept {
        return static_cast<double>(voltage_uv) * 1e-6;
    }

    static int32_t volts_to_uv(double v) noexcept {
        return static_cast<int32_t>(std::llround(v * 1'000'000.0));
    }

    constexpr bool operator==(const supply_net_type& o) const noexcept {
        return state == o.state && voltage_uv == o.voltage_uv;
    }
    constexpr bool operator!=(const supply_net_type& o) const noexcept {
        return !(*this == o);
    }
};

inline const char* to_cstr(supply_state_e s) noexcept {
    switch (s) {
    case supply_state_e::OFF:          return "OFF";
    case supply_state_e::UNDETERMINED: return "UNDETERMINED";
    case supply_state_e::PARTIAL_ON:   return "PARTIAL_ON";
    case supply_state_e::FULL_ON:      return "FULL_ON";
    }
    return "UNDETERMINED";
}

inline const char* to_cstr(simstate_e s) noexcept {
    switch (s) {
    case simstate_e::NORMAL:                  return "NORMAL";
    case simstate_e::CORRUPT:                 return "CORRUPT";
    case simstate_e::CORRUPT_ON_ACTIVITY:     return "CORRUPT_ON_ACTIVITY";
    case simstate_e::CORRUPT_STATE_ON_CHANGE: return "CORRUPT_STATE_ON_CHANGE";
    }
    return "CORRUPT";
}

inline std::ostream& operator<<(std::ostream& os, const supply_net_type& v) {
    os << "{" << to_cstr(v.state) << ", " << v.voltage_uv << "uV}";
    return os;
}

} // namespace sc_lp

#endif /* SCLP_DATATYPES_SUPPLY_TYPES_H_INCLUDED_ */
