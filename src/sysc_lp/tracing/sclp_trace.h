/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_TRACING_TRACE_H_INCLUDED_
#define SCLP_TRACING_TRACE_H_INCLUDED_

#include "sysc_lp/kernel/sclp_cmnhdr.h"

namespace sc_lp {

#ifdef SCLP_DISABLE
inline void sclp_trace_power(sc_core::sc_trace_file*) noexcept {}
#else
SCLP_API void sclp_trace_power(sc_core::sc_trace_file* tf);
#endif

} // namespace sc_lp

#endif /* SCLP_TRACING_TRACE_H_INCLUDED_ */
