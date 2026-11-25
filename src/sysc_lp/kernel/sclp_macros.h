/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_KERNEL_MACROS_H_INCLUDED_
#define SCLP_KERNEL_MACROS_H_INCLUDED_

#include "sysc_lp/kernel/sclp_cmnhdr.h"

#ifdef SCLP_DISABLE

#define SCLP_LOAD_UPF(filepath)                   ((void)0)
#define SCLP_SUPPLY_ON(net, volts)                ((void)0)
#define SCLP_SUPPLY_OFF(net)                      ((void)0)
#define SCLP_TRACE_POWER(tf)                      ((void)0)
#define SCLP_VERILATOR_BIND_REG(path, var_ref, ...) ((void)0)

#else

#define SCLP_LOAD_UPF(filepath)         ::sc_lp::upf::load_upf(filepath)
#define SCLP_SUPPLY_ON(net, volts)      ::sc_lp::upf::supply_on((net), (volts))
#define SCLP_SUPPLY_OFF(net)            ::sc_lp::upf::supply_off(net)
#define SCLP_TRACE_POWER(tf)            ::sc_lp::sclp_trace_power(tf)

#endif // SCLP_DISABLE

#endif /* SCLP_KERNEL_MACROS_H_INCLUDED_ */
