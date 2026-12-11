/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_crave.h -- Zero-coupling CRAVE constrained-random PST stimulus helper.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_cmnhdr.h"

#if (defined(SCLP_FORCE_CRAVE_BRIDGE) || defined(CRAVE_CONSTRAINED_RANDOM_HPP) || defined(CRAVE2UVM_H) || \
     defined(CRAVE_ENUM) || defined(CRV_VARIABLE_COMMON_CONSTRUCTORS)) && \
    !defined(SCLP_DISABLE) && !defined(SCLP_BRIDGE_CRAVE_ACTIVATED_)
#define SCLP_BRIDGE_CRAVE_ACTIVATED_ 1

#include <crave/ConstrainedRandom.hpp>
#include <crave/experimental/Experimental.hpp>
#include <cstdint>

namespace sc_lp {
namespace bridge {

class sclp_pst_rand_item final : public crave::crv_sequence_item {
public:
    crave::crv_variable<uint32_t> target_pst_idx{"target_pst_idx"};
    crave::crv_variable<uint32_t> retain_state{"retain_state"};
    crave::crv_variable<uint32_t> dwell_cycles{"dwell_cycles"};

    uint32_t num_pst_states = 2;

    crave::crv_constraint c_bounds{
        "c_bounds",
        target_pst_idx() < 2u,
        retain_state() <= 1u,
        dwell_cycles() >= 2u,
        dwell_cycles() <= 8u
    };

    explicit sclp_pst_rand_item(crave::crv_object_name /*name*/ = "sclp_pst_rand_item")
      : crave::crv_sequence_item() {}

    void pre_randomize() override {
        crave::crv_sequence_item::pre_randomize();
        if (num_pst_states != m_bound_pst_states_) {
            m_bound_pst_states_ = num_pst_states;
            c_bounds = {
                target_pst_idx() < m_bound_pst_states_,
                retain_state() <= 1u,
                dwell_cycles() >= 2u,
                dwell_cycles() <= 8u
            };
        }
    }

private:
    uint32_t m_bound_pst_states_ = 2;
};

} // namespace bridge
} // namespace sc_lp

#endif // CRAVE && !SCLP_DISABLE && !SCLP_BRIDGE_CRAVE_ACTIVATED_
