/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_crave.h -- Zero-coupling CRAVE constrained-random PST stimulus helper.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_cmnhdr.h"

#if (defined(CRAVE_CONSTRAINED_RANDOM_HPP) || defined(CRAVE2UVM_H)) && !defined(SCLP_DISABLE) && !defined(SCLP_BRIDGE_CRAVE_ACTIVATED_)
#define SCLP_BRIDGE_CRAVE_ACTIVATED_ 1

#include <crave/ConstrainedRandom.hpp>
#include <cstdint>

namespace sc_lp {
namespace bridge {

class sclp_pst_rand_item : public crave::crv_sequence_item {
public:
    crave::crv_variable<uint32_t> target_pst_idx{"target_pst_idx"};
    crave::crv_variable<uint32_t> retain_state{"retain_state"};
    crave::crv_variable<uint32_t> dwell_cycles{"dwell_cycles"};

    uint32_t num_pst_states = 2;

    crave::crv_constraint c_bounds{
        "c_bounds",
        target_pst_idx() < crave::reference(num_pst_states),
        retain_state() <= 1u,
        dwell_cycles() >= 2u,
        dwell_cycles() <= 8u
    };

    explicit sclp_pst_rand_item(crave::crv_object_name name = "sclp_pst_rand_item")
      : crave::crv_sequence_item(name) {}
};

} // namespace bridge
} // namespace sc_lp

#endif // CRAVE && !SCLP_DISABLE && !SCLP_BRIDGE_CRAVE_ACTIVATED_
