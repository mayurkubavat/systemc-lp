/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_memory.h -- Dual-rail SRAM & unpacked memory array low-power policy
                   (periphery VDD vs. bitcell retention VDDM/VCS, $O(N)$ bulk
                   collapse scramble, and write-disturb hazard detection).

 *****************************************************************************/

#ifndef SCLP_DATATYPES_MEMORY_H_INCLUDED_
#define SCLP_DATATYPES_MEMORY_H_INCLUDED_

#include "sysc_lp/kernel/sclp_simcontext.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace sc_lp {

#ifdef SCLP_DISABLE

template <typename T>
inline void sclp_register_sram_words(
    const std::string&,
    T*,
    std::size_t,
    unsigned = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& = "",
    const std::string& = "") noexcept {}

template <typename T, std::size_t N>
inline void sclp_register_sram_array(
    const std::string&,
    T (&)[N],
    unsigned = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& = "",
    const std::string& = "") noexcept {}

template <typename T, std::size_t N>
inline void sclp_register_sram_array(
    const std::string&,
    std::array<T, N>&,
    unsigned = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& = "",
    const std::string& = "") noexcept {}

template <int W>
inline void sclp_register_sram_words(
    const std::string&,
    sc_dt::sc_lv<W>*,
    std::size_t,
    const std::string& = "",
    const std::string& = "") noexcept {}

template <int W, std::size_t N>
inline void sclp_register_sram_array(
    const std::string&,
    sc_dt::sc_lv<W> (&)[N],
    const std::string& = "",
    const std::string& = "") noexcept {}

template <int W, std::size_t N>
inline void sclp_register_sram_array(
    const std::string&,
    std::array<sc_dt::sc_lv<W>, N>&,
    const std::string& = "",
    const std::string& = "") noexcept {}

#else

template <typename T>
inline void sclp_register_sram_words(
    const std::string& hier_path,
    T*                 words_ptr,
    std::size_t        num_words,
    unsigned           word_bits        = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& periphery_domain = "",
    const std::string& array_supply_net = "")
{
    static_assert(std::is_integral_v<T>, "Integral word storage expected for SRAM array");
    if (!words_ptr || num_words == 0) return;

    using U = std::make_unsigned_t<T>;
    const U mask = (word_bits >= sizeof(U) * 8u)
        ? ~U(0)
        : ((U(1) << word_bits) - U(1));

    auto shadow = std::make_shared<std::vector<U>>(num_words, U(0));

    memory_array_ops ops;
    ops.hier_path        = hier_path;
    ops.periphery_domain = periphery_domain;
    ops.array_supply_net = array_supply_net;

    ops.snapshot_fn = [words_ptr, num_words, shadow, mask]() {
        for (std::size_t i = 0; i < num_words; ++i) {
            (*shadow)[i] = static_cast<U>(words_ptr[i]) & mask;
        }
    };

    ops.check_write_disturb_fn = [words_ptr, num_words, shadow, mask](corrupt_policy_e pol, uint64_t seed) -> bool {
        bool disturbed = false;
        uint64_t s = seed;
        for (std::size_t i = 0; i < num_words; ++i) {
            const U cur = static_cast<U>(words_ptr[i]) & mask;
            if (cur != (*shadow)[i]) {
                disturbed = true;
                s = sc_core::sc_power_detail::splitmix64(s ^ static_cast<uint64_t>(i));
                switch (pol) {
                case corrupt_policy_e::ALL_ZEROS:
                    words_ptr[i] = static_cast<T>(0);
                    break;
                case corrupt_policy_e::ALL_ONES:
                    words_ptr[i] = static_cast<T>(mask);
                    break;
                case corrupt_policy_e::FLIP_CURRENT:
                    words_ptr[i] = static_cast<T>((~cur) & mask);
                    break;
                case corrupt_policy_e::SEEDED_SCRAMBLE:
                case corrupt_policy_e::CORRUPT_JITTER:
                case corrupt_policy_e::ALL_X:
                    words_ptr[i] = static_cast<T>(static_cast<U>(s) & mask);
                    break;
                }
                (*shadow)[i] = static_cast<U>(words_ptr[i]) & mask;
            }
        }
        return disturbed;
    };

    ops.corrupt_array_fn = [words_ptr, num_words, shadow, mask](corrupt_policy_e pol, uint64_t seed) {
        uint64_t s = seed;
        for (std::size_t i = 0; i < num_words; ++i) {
            const U cur = static_cast<U>(words_ptr[i]) & mask;
            switch (pol) {
            case corrupt_policy_e::ALL_ZEROS:
                words_ptr[i] = static_cast<T>(0);
                break;
            case corrupt_policy_e::ALL_ONES:
                words_ptr[i] = static_cast<T>(mask);
                break;
            case corrupt_policy_e::FLIP_CURRENT:
                words_ptr[i] = static_cast<T>((~cur) & mask);
                break;
            case corrupt_policy_e::SEEDED_SCRAMBLE:
            case corrupt_policy_e::CORRUPT_JITTER:
            case corrupt_policy_e::ALL_X:
                s = sc_core::sc_power_detail::splitmix64(s);
                words_ptr[i] = static_cast<T>(static_cast<U>(s) & mask);
                break;
            }
            (*shadow)[i] = static_cast<U>(words_ptr[i]) & mask;
        }
    };

    sclp_simcontext::instance().register_memory_array(std::move(ops));
}

template <typename T, std::size_t N>
inline void sclp_register_sram_array(
    const std::string& hier_path,
    T                  (&arr)[N],
    unsigned           word_bits        = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& periphery_domain = "",
    const std::string& array_supply_net = "")
{
    sclp_register_sram_words(hier_path, &arr[0], N, word_bits, periphery_domain, array_supply_net);
}

template <typename T, std::size_t N>
inline void sclp_register_sram_array(
    const std::string& hier_path,
    std::array<T, N>&  arr,
    unsigned           word_bits        = static_cast<unsigned>(sizeof(T) * 8u),
    const std::string& periphery_domain = "",
    const std::string& array_supply_net = "")
{
    sclp_register_sram_words(hier_path, arr.data(), N, word_bits, periphery_domain, array_supply_net);
}

// 4-state IEEE 1801 sc_dt::sc_lv<W> SRAM word/array overloads supporting true 'X' shutoff corruption.
template <int W>
inline void sclp_register_sram_words(
    const std::string& hier_path,
    sc_dt::sc_lv<W>*   words_ptr,
    std::size_t        num_words,
    const std::string& periphery_domain = "",
    const std::string& array_supply_net = "")
{
    if (!words_ptr || num_words == 0) return;

    auto shadow = std::make_shared<std::vector<sc_dt::sc_lv<W>>>(num_words, sc_dt::sc_lv<W>(sc_dt::SC_LOGIC_0));

    auto apply_corrupt_lv = [](sc_dt::sc_lv<W>& dst, corrupt_policy_e pol, uint64_t seed) {
        switch (pol) {
        case corrupt_policy_e::ALL_ZEROS:
            dst = sc_dt::sc_lv<W>(sc_dt::SC_LOGIC_0);
            break;
        case corrupt_policy_e::ALL_ONES:
            dst = sc_dt::sc_lv<W>(sc_dt::SC_LOGIC_1);
            break;
        case corrupt_policy_e::FLIP_CURRENT:
        case corrupt_policy_e::ALL_X:
            dst = sc_dt::sc_lv<W>(sc_dt::SC_LOGIC_X);
            break;
        case corrupt_policy_e::SEEDED_SCRAMBLE:
        case corrupt_policy_e::CORRUPT_JITTER: {
            uint64_t s = seed;
            for (int b = 0; b < W; ++b) {
                if ((b & 63) == 0) s = sc_core::sc_power_detail::splitmix64(s);
                dst.set_bit(b, ((s >> (b & 63)) & 1ULL) ? sc_dt::Log_1 : sc_dt::Log_0);
            }
            break;
        }
        }
    };

    memory_array_ops ops;
    ops.hier_path        = hier_path;
    ops.periphery_domain = periphery_domain;
    ops.array_supply_net = array_supply_net;

    ops.snapshot_fn = [words_ptr, num_words, shadow]() {
        for (std::size_t i = 0; i < num_words; ++i) {
            (*shadow)[i] = words_ptr[i];
        }
    };

    ops.check_write_disturb_fn =
        [words_ptr, num_words, shadow, apply_corrupt_lv](corrupt_policy_e pol, uint64_t seed) -> bool {
            bool disturbed = false;
            uint64_t s = seed;
            for (std::size_t i = 0; i < num_words; ++i) {
                if (words_ptr[i] != (*shadow)[i]) {
                    disturbed = true;
                    s = sc_core::sc_power_detail::splitmix64(s ^ static_cast<uint64_t>(i));
                    apply_corrupt_lv(words_ptr[i], pol, s);
                    (*shadow)[i] = words_ptr[i];
                }
            }
            return disturbed;
        };

    ops.corrupt_array_fn = [words_ptr, num_words, shadow, apply_corrupt_lv](corrupt_policy_e pol, uint64_t seed) {
        uint64_t s = seed;
        for (std::size_t i = 0; i < num_words; ++i) {
            s = sc_core::sc_power_detail::splitmix64(s ^ static_cast<uint64_t>(i));
            apply_corrupt_lv(words_ptr[i], pol, s);
            (*shadow)[i] = words_ptr[i];
        }
    };

    sclp_simcontext::instance().register_memory_array(std::move(ops));
}

template <int W, std::size_t N>
inline void sclp_register_sram_array(
    const std::string& hier_path,
    sc_dt::sc_lv<W>    (&arr)[N],
    const std::string& periphery_domain = "",
    const std::string& array_supply_net = "")
{
    sclp_register_sram_words<W>(hier_path, &arr[0], N, periphery_domain, array_supply_net);
}

template <int W, std::size_t N>
inline void sclp_register_sram_array(
    const std::string&              hier_path,
    std::array<sc_dt::sc_lv<W>, N>& arr,
    const std::string&              periphery_domain = "",
    const std::string&              array_supply_net = "")
{
    sclp_register_sram_words<W>(hier_path, arr.data(), N, periphery_domain, array_supply_net);
}

#endif // SCLP_DISABLE

} // namespace sc_lp

#endif /* SCLP_DATATYPES_MEMORY_H_INCLUDED_ */
