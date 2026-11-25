# Verilator, DV Stack Bridges, Tracing, and Formal Sign-Off

`libsystemc-lp` links only against `SystemC::systemc` (and `libtcl` when enabled). Support for
`Verilator --sc`, `uvm-systemc`, `fc4sc`, `crave`, and TLM-2.0 lives in header-only bridges and
CMake helpers that require zero edits to those projects.

---

## 1. Zero-Touch `Verilator --sc` and `package UPF` DPI

`Verilator --sc` exposes top-level module ports as `sc_in`/`sc_out` channels, while internal
registers and unpacked arrays become C++ members inside `V<prefix>___024root`. The
`systemc_lp_verilate` CMake function (`SystemCLPVerilator.cmake`, auto-included by
`find_package(SystemCLP)`) automates Verilation and structural UPF registration:

```cmake
find_package(SystemCLP 1.0 CONFIG REQUIRED)

add_executable(sim_sv tb_sv.cpp)
target_link_libraries(sim_sv PRIVATE SystemC::lp)

systemc_lp_verilate(
    TARGET         sim_sv
    PREFIX         Vdut
    TOP_MODULE     sv_subsys_dut
    SOURCES        rtl/sv_subsys_dut.sv
    VERILATOR_ARGS -Wall -Wno-fatal
)
```

During configure/build, `systemc_lp_verilate`:

1. Compiles `sysc_lp/sv/systemc_lp_upf_pkg.sv` alongside your RTL with `verilator --sc --public-flat-rw`, providing an IEEE 1801 SystemVerilog `package UPF;` (`supply_on`, `supply_off`, `supply_partial_on`, `query_supply`, `get_domain_simstate`) synchronized with `sc_lp::upf::*` over DPI-C.
2. Runs `gen_verilator_bind.py` on the generated `Vdut___024root.{h,cpp}` files to decode `__DOT__` paths, classify sequential flip-flops (`__VdlyVal__*`) versus combinational nets, and emit `Vdut_sclp_bind.h`.

In your C++ testbench, call `sclp_bind_verilated(*dut)` once after instantiating `Vdut`:

```cpp
#include <sysc_lp/bridges/verilator.h>
#include "Vdut.h"
#include "Vdut_sclp_bind.h"

int sc_main(int argc, char* argv[]) {
    Vdut dut{"dut"};
    sc_lp::sclp_bind_verilated(dut);
    sc_core::sc_start();
    return 0;
}
```

---

## 2. Explicit Order-Independent Accellera C++17 DV Bridges

Testbenches can either include `<systemc-lp>` after companion DV headers (classic auto-detection) or
include the explicit order-independent bridge headers under `<sysc_lp/bridges/*.h>` in **any** order
(and optionally link CMake `INTERFACE` components `SystemCLP::{uvm,fc4sc,crave,verilator,tlm}`):

| Explicit Header | CMake Component | Activated Capabilities |
| :--- | :--- | :--- |
| `<sysc_lp/bridges/uvm.h>` | `SystemCLP::uvm` | UVM-SystemC RAL power-domain mirror save/restore, `"HARD"` reset on cold wake, and `SCLP_ID_RAL_CORRUPT_` uninitialized-read guard. |
| `<sysc_lp/bridges/fc4sc.h>` | `SystemCLP::fc4sc` | Dynamic PST state (`cg_pst_state_<pst>`) and legal-only transition (`cg_pst_trans_<pst>`) covergroups + UCIS 1.0 XML export. |
| `<sysc_lp/bridges/fc4sc_sva.h>` | `SystemCLP::fc4sc` | Everything in `fc4sc.h` plus auto-synthesized UPF SVA assertions/covers and off-domain assertion suspension (`SCLP_ASSERT_DOMAIN_PROPERTY`). |
| `<sysc_lp/bridges/crave.h>` | `SystemCLP::crave` | `sc_lp::bridge::sclp_pst_rand_item` constrained-random PST sequence items. |
| `<sysc_lp/bridges/tlm.h>` | `SystemCLP::tlm` | `sc_lp::sclp_tlm_domain_guard` target socket gating + automatic DMI pointer invalidation on `ENTER_CORRUPT`. |
| `<sysc_lp/bridges/verilator.h>` | `SystemCLP::verilator` | `sclp_register_verilator_var` / `sclp_register_verilator_unpacked` helpers. |

### Off-Domain FC4SC SVA Suspension (`SCLP_ASSERT_DOMAIN_PROPERTY`)

Functional assertions monitoring internal registers of a switchable domain would otherwise fire
spuriously when `--lp-corrupt=scramble` or `jitter` scrambles powered-off nets. Wrapping properties
with `SCLP_ASSERT_DOMAIN_PROPERTY(dom_or_obj, name, clk_edge, prop[, opts])` (accepting either a
domain name like `"PD_TIM"` or an `sc_object&` like `dut.u_timer`) composes an automatic
`fc4sc::sva::disable_iff` predicate (preserving any existing reset `disable_iff`):

```cpp
#include <sysc_lp/bridges/fc4sc_sva.h>

auto h = SCLP_ASSERT_DOMAIN_PROPERTY(
    dut.u_timer,
    "SVA_TIMER_INVARIANT",
    fc4sc::sva::posedge(dut.clk),
    fc4sc::sva::implies(
        fc4sc::sva::expr<bool>([&]() { return dut.u_timer.irq_o.read(); }),
        fc4sc::sva::expr<bool>([&]() { return dut.u_timer.count_q.read() == 0; })));
```

While `PD_TIM` is non-`NORMAL`, in-flight NFA threads cancel cleanly and increment `disabled_count()`
in UCIS `<assertionCoverage>` (`fail_count() == 0`); once `PD_TIM` returns to `NORMAL`, checking
resumes automatically.

### TLM-2.0 Socket Gating and Automatic DMI Invalidation

Loosely-timed TLM-2.0 initiators cache raw host pointers returned by `get_direct_mem_ptr()`,
bypassing `b_transport` on subsequent memory accesses. Binding a target socket or backward DMI
interface to `sc_lp::sclp_tlm_domain_guard` automatically invokes
`invalidate_direct_mem_ptr(start_addr, end_addr)` on `ENTER_CORRUPT` and blocks new DMI grants while
powered down:

```cpp
#include <sysc_lp/bridges/tlm.h>

sc_lp::sclp_tlm_domain_guard m_pwr_guard{"PD_SRAM", /*report_error=*/false};
// In SC_CTOR after socket creation:
m_pwr_guard.bind_target_socket(socket, 0x0000, 0xFFFF);

// In b_transport:
if (!m_pwr_guard.check_and_gate(trans)) return;

// In get_direct_mem_ptr:
if (!m_pwr_guard.gate_dmi(trans, dmi_data)) return false;
```

### VCD Power Tracing

Call `sc_lp::sclp_trace_power(tf)` (or `SCLP_TRACE_POWER(tf)`) before `sc_start()` to record supply
states, microvolt levels, and domain `simstate` waveforms into a SystemC `sc_trace_file`.

---

## 3. Shared-Collateral Formal Verification (`svcc` and `InFormal`)

Because Strict Flow A keeps `SC_MODULE` and `.sv` RTL free of custom low-power macros, the exact
same RTL and `.upf` files used with `systemc-lp` can be verified exhaustively with
[`svcc`](https://github.com/mayurkubavat/svcc) and `InFormal`:

```bash
# 1. Direct Btor2 + Z3 formal miters on untouched SystemC RTL + UPF
#    (checks C++17 UB, 2-copy isolation non-interference, 4-step retention exactness, and protocol BMC)
svcc prove-upf rtl/apb_pmu_timer_subsys.h --upf rtl/apb_subsys.upf

# 2. Emit pure SystemVerilog for InFormal native UPF verification (`load_upf` + `check_lp`)
svcc sc2sv rtl/apb_pmu_timer_subsys.h -o build/subsys_pure.sv

# 3. Emit power-lowered SystemVerilog with explicit ISO muxes, shadow registers, and concurrent SVA
svcc sc2sv rtl/apb_pmu_timer_subsys.h --upf rtl/apb_subsys.upf -o build/subsys_upf.sv
```

Recommended cross-tool UPF authoring practice: list child boundary ports (`-elements
{u_timer/tim_irq u_timer/tim_rdata}`) or omit `-elements` on `set_isolation` so port-level formal
analyzers (`InFormal check_lp`) and channel/port-level engines (`systemc-lp`, `svcc`) align without
manual waivers.
