/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_verilator.h -- Non-invasive bridge for Verilator --sc (--public-flat-rw)
                      sequential C++ state variables, 1-bit control/ack nets,
                      and unpacked SRAM arrays.

 *****************************************************************************/

#ifndef SCLP_BRIDGE_VERILATOR_H_INCLUDED_
#define SCLP_BRIDGE_VERILATOR_H_INCLUDED_

#include "sysc_lp/datatypes/sclp_memory.h"
#include "sysc_lp/kernel/sclp_simcontext.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>

namespace sc_lp {

#ifdef SCLP_DISABLE

template <typename T>
inline void sclp_register_verilator_var(
    const std::string&,
    T&,
    unsigned           = static_cast<unsigned>(sizeof(T) * 8u),
    bool               = true,
    const std::string& = {}) noexcept {}

template <typename T>
inline void sclp_register_verilator_unpacked(
    const std::string&,
    T*,
    std::size_t,
    unsigned = static_cast<unsigned>(sizeof(T) * 8u)) noexcept {}

#else

template <typename T>
inline void sclp_register_verilator_var(
    const std::string& hier_path,
    T&                 var_ref,
    unsigned           bit_width     = static_cast<unsigned>(sizeof(T) * 8u),
    bool               is_sequential = true,
    const std::string& sink_domain   = {})
{
    static_assert(std::is_integral_v<T>, "Verilator CData/SData/IData/QData scalar expected");
    using U = std::make_unsigned_t<T>;
    const U mask = (bit_width >= sizeof(U) * 8u)
        ? ~U(0)
        : ((U(1) << bit_width) - U(1));

    struct clamp_state_t {
        bool          active      = false;
        U             saved_val   = 0;
        U             clamped_val = 0;
        clamp_value_e mode        = clamp_value_e::ZERO;
    };

    auto shadow   = std::make_shared<U>(static_cast<U>(var_ref) & mask);
    auto clamp_st = std::make_shared<clamp_state_t>();

    external_var_ops ops;
    ops.hier_path     = hier_path;
    ops.is_sequential = is_sequential;
    ops.sink_domain   = sink_domain;
    ops.read_bool_fn  = [&var_ref, mask]() -> bool {
        return (static_cast<U>(var_ref) & mask) != 0;
    };
    ops.write_bool_fn = [&var_ref](bool v) {
        var_ref = static_cast<T>(v ? 1u : 0u);
    };
    ops.save_fn = [&var_ref, shadow, mask]() {
        *shadow = static_cast<U>(var_ref) & mask;
    };
    ops.restore_fn = [&var_ref, shadow, clamp_st, mask]() {
        const U val = *shadow & mask;
        if (clamp_st->active) {
            clamp_st->saved_val = val;
            if (clamp_st->mode == clamp_value_e::LATCH) {
                clamp_st->clamped_val = val;
                var_ref = static_cast<T>(val);
            }
        } else {
            var_ref = static_cast<T>(val);
        }
    };
    ops.corrupt_fn = [&var_ref, mask](corrupt_policy_e pol, uint64_t seed) {
        U cur = static_cast<U>(var_ref) & mask;
        switch (pol) {
        case corrupt_policy_e::FLIP_CURRENT:
            var_ref = static_cast<T>((~cur) & mask);
            break;
        case corrupt_policy_e::SEEDED_SCRAMBLE:
        case corrupt_policy_e::CORRUPT_JITTER:
        case corrupt_policy_e::ALL_X: {
            uint64_t x = sc_core::sc_power_detail::splitmix64(seed);
            var_ref = static_cast<T>(static_cast<U>(x) & mask);
            break;
        }
        case corrupt_policy_e::ALL_ZEROS:
            var_ref = static_cast<T>(0);
            break;
        case corrupt_policy_e::ALL_ONES:
            var_ref = static_cast<T>(mask);
            break;
        }
    };
    ops.clamp_fn = [&var_ref, clamp_st, mask](clamp_value_e cv) {
        if (!clamp_st->active) {
            clamp_st->saved_val = static_cast<U>(var_ref) & mask;
            clamp_st->active    = true;
        }
        clamp_st->mode = cv;
        switch (cv) {
        case clamp_value_e::ZERO:
        case clamp_value_e::HIGH_Z:
            clamp_st->clamped_val = U(0);
            break;
        case clamp_value_e::ONE:
            clamp_st->clamped_val = mask;
            break;
        case clamp_value_e::LATCH:
            clamp_st->clamped_val = clamp_st->saved_val & mask;
            break;
        }
        var_ref = static_cast<T>(clamp_st->clamped_val);
    };
    ops.release_clamp_fn = [&var_ref, clamp_st, mask]() {
        if (clamp_st->active) {
            const U cur = static_cast<U>(var_ref) & mask;
            if (cur == clamp_st->clamped_val) {
                var_ref = static_cast<T>(clamp_st->saved_val & mask);
            }
            clamp_st->active = false;
        }
    };

    sclp_simcontext::instance().register_external_var(std::move(ops));
}

template <typename T>
inline void sclp_register_verilator_unpacked(
    const std::string& hier_path,
    T*                 words_ptr,
    std::size_t        depth,
    unsigned           word_bits = static_cast<unsigned>(sizeof(T) * 8u))
{
    sclp_register_sram_words(hier_path, words_ptr, depth, word_bits);
}

#define SCLP_VERILATOR_BIND_REG(hier_path, var_ref, width_bits) \
    ::sc_lp::sclp_register_verilator_var((hier_path), (var_ref), (width_bits), true)

#endif // SCLP_DISABLE

} // namespace sc_lp

#endif /* SCLP_BRIDGE_VERILATOR_H_INCLUDED_ */
