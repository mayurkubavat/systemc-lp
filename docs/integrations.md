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
#include <systemc-lp>
#include "Vdut.h"
#include "Vdut_sclp_bind.h"

int sc_main(int argc, char* argv[]) {
    Vdut dut{"dut"};
    sc_lp::sclp_bind_verilated(dut);
    // UPF `find_objects`, `set_retention`, switch `-control_port`, and dual-rail SRAMs now bind automatically!
    sc_core::sc_start();
    return 0;
}
```

---

## 2. Zero-Coupling Accellera C++17 DV Bridges

Include `<systemc-lp>` **after** the companion DV headers in your testbench translation unit:

```cpp
#include <systemc>
#include <uvm>             // enables sc_lp::bridge::sclp_uvm_ral_manager
#include <fc4sc.hpp>       // enables sc_lp::bridge::sclp_fc4sc_manager (PST covergroups + UCIS)
#include <fc4sc_sva.hpp>   // also synthesizes Preponed UPF SVA assertions & witness covers
#include <crave2uvm.h>     // enables sc_lp::bridge::sclp_pst_rand_item
#include <systemc-lp>
```

- **UVM-SystemC RAL (`sysc_lp/bridge/sclp_uvm.h`):** Walks `uvm_reg_block::get_root_blocks()` at
  elaboration, maps each `uvm_reg` HDL path to its UPF domain and `set_retention` status, snapshots
  and restores `predict(saved_mirror)` across `RETENTION_SAVE`/`RETENTION_RESTORE`, resets `"HARD"`
  mirrors on `EXIT_CORRUPT`, and raises `SCLP_ID_RAL_CORRUPT_` if a sequence reads an un-retained
  register after cold wake before re-writing it or calling `sc_lp::bridge::notify_uvm_domain_por(dom)`.
- **FC4SC Coverage, Auto-SVA, and UCIS 1.0 (`sysc_lp/bridge/sclp_fc4sc.h`):** Instantiates dynamic
  PST state (`cg_pst_state_<pst>`) and pairwise state-transition (`cg_pst_trans_<pst>`) covergroups
  sampled at `SC_PRE_TIMESTEP`. When `<fc4sc_sva.hpp>` is present, registers Preponed assertions
  (`SCLP_SVA_ISO_<iso>`) and power-switch/retention witness covers (`SCLP_COV_SW_OFF_<sw>`,
  `SCLP_COV_RET_<ret>`), flushing schema-valid UCIS 1.0 XML at `SC_PRE_STOP` when `--lp-ucis <path>`
  is supplied.
- **CRAVE Stimulus (`sysc_lp/bridge/sclp_crave.h`):** Provides `sc_lp::bridge::sclp_pst_rand_item`
  (`target_pst_idx`, `retain_state`, `dwell_cycles`) for PST-directed constrained-random sequences.
- **TLM-2.0 Socket Guard (`sysc_lp/communication/sclp_tlm_guard.h`):** Include explicitly when
  guarding loosely-timed/approximately-timed target `b_transport` or `nb_transport_fw` callbacks;
  `sclp_tlm_domain_guard::check_and_gate(trans)` stamps `tlm::TLM_ADDRESS_ERROR_RESPONSE` (and
  optionally reports `SCLP_ID_ISO_VIOLATION_`) when the target domain is not `NORMAL`.
- **VCD Power Tracing (`sysc_lp/tracing/sclp_trace.h`):** Call `sc_lp::sclp_trace_power(tf)` (or
  `SCLP_TRACE_POWER(tf)`) before `sc_start()` to record supply states, microvolt levels, and domain
  `simstate` waveforms into a SystemC `sc_trace_file`.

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
