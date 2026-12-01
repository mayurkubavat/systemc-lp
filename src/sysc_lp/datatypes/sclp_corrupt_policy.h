/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_DATATYPES_CORRUPT_POLICY_H_INCLUDED_
#define SCLP_DATATYPES_CORRUPT_POLICY_H_INCLUDED_

#include "sysc_lp/kernel/sclp_cmnhdr.h"

#include <cstdint>

namespace sc_lp {

enum class corrupt_policy_e : uint8_t {
    FLIP_CURRENT    = 0, // ~cur (and 'X on 4-state sc_logic/sc_lv)
    SEEDED_SCRAMBLE = 1, // deterministic PRNG from seed ^ obj_hash ^ epoch
    ALL_ZEROS       = 2, // force 0
    ALL_ONES        = 3, // force all 1s
    CORRUPT_JITTER  = 4, // multi-cycle re-scrambling across clock/timestep edges while OFF
    ALL_X           = 5  // 4-state all-'X (falls back to seeded scramble on 2-state types)
};

} // namespace sc_lp

#endif /* SCLP_DATATYPES_CORRUPT_POLICY_H_INCLUDED_ */
