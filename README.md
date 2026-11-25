# systemc-lp

`systemc-lp` executes IEEE Std 1801 (UPF 3.1) power intent natively in C++17 / SystemC 3.0.3 and
`Verilator --sc` simulations without low-power macros in RTL (**Strict Flow A**). Synthesizable
`SC_MODULE` headers and `.sv` files stay unmodified; power domains, supply switches, isolation
clamps, state retention, level shifters, and Power State Tables (PSTs) live in sidecar `.upf` Tcl
scripts. Because RTL remains unpolluted, the same source and `.upf` files pass directly into
[`svcc`](https://github.com/mayurkubavat/svcc) (`prove-upf`, `sc2sv --upf`) and `InFormal`
(`load_upf`, `check_lp`) for formal verification.

## Prerequisites

- **SystemC 3.0.3+** with kernel power-policy hooks (`sc_power_policy_if.h` on the
  [`mayurkubavat/systemc`](https://github.com/mayurkubavat/systemc) `development` branch)
- **CMake** 3.16+ and a **C++17** compiler (GCC 9+, Clang 14+, or AppleClang 15+)
- **Tcl 8.6+** (`libtcl`, required when `SYSTEMC_LP_ENABLE_TCL=ON`, the default)
- **Optional (auto-detected, zero hard link dependencies):**
  - `verilator` 5.x + Python 3 (`systemc_lp_verilate` CMake helper and `package UPF` DPI bridge)
  - `uvm-systemc` (`<uvm>` power-aware RAL mirror and uninitialized-read checks)
  - `fc4sc` (`<fc4sc.hpp>` PST state/transition covergroups, `<fc4sc_sva.hpp>` assertions, UCIS 1.0 XML)
  - `crave` (`<crave2uvm.h>` PST-bounded constrained-random sequence items)

## Build, Test, and Install

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$SYSTEMC_HOME;$FC4SC_HOME" \
  -DCMAKE_INSTALL_PREFIX="$HOME/.local/opt/systemc-lp" \
  -DENABLE_TESTING=ON

cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build
```

CMake options:

| Option | Default | Description |
| :--- | :--- | :--- |
| `BUILD_SHARED_LIBS` | `ON` | Build shared (`libsystemc-lp`, `libsystemc-lp-stub`) or static libraries |
| `ENABLE_TESTING` | `ON` | Build the 21-test unit, swap-mode, Verilator, SRAM, and UCIS suite |
| `SYSTEMC_LP_ENABLE_TCL` | `ON` | Embed `libtcl` for `.upf` Tcl evaluation (`sclp_tcl_loader`) |

## Quick Start

### 1. Keep RTL Free of Power Macros

```cpp
// timer_rtl.h — standard synthesizable IEEE 1666.1 SystemC RTL
#include <cstdint>
#include <systemc>

SC_MODULE(gated_timer) {
    sc_core::sc_in<bool>      clk{"clk"};
    sc_core::sc_in<bool>      por_n{"por_n"};
    sc_core::sc_in<uint16_t>  load_i{"load_i"};
    sc_core::sc_in<bool>      load_we{"load_we"};
    sc_core::sc_out<bool>     irq_o{"irq_o"};

    sc_core::sc_signal<uint16_t> load_q{"load_q"};   // retained via UPF
    sc_core::sc_signal<uint16_t> count_q{"count_q"}; // non-retained: scrambles when OFF

    SC_CTOR(gated_timer) {
        SC_METHOD(seq_proc);
        sensitive << clk.pos();
        dont_initialize();
    }
    void seq_proc();
};
```

### 2. Author Sidecar Power Intent (`subsys.upf`)

```tcl
upf_version 3.1
set_design_top dut

create_supply_port VDD_AON -direction in
create_supply_port VSS     -direction in
add_port_state VDD_AON -state {ON_0V9 0.90} -state {LV_0V75 0.75}
add_port_state VSS     -state {GND 0.0}

create_supply_net VDD_AON
create_supply_net VDD_TIM
create_supply_net VSS
connect_supply_net VDD_AON -ports {VDD_AON}
connect_supply_net VSS     -ports {VSS}

create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}
create_supply_set SS_TIM -function {power VDD_TIM} -function {ground VSS}

create_power_domain PD_AON -include_scope -supply {primary SS_AON}
create_power_domain PD_TIM -elements {u_timer} -supply {primary SS_TIM}

create_power_switch SW_TIM -domain PD_TIM \
    -input_supply_port  {vin  VDD_AON} \
    -output_supply_port {vout VDD_TIM} \
    -control_port       {en   u_pmu/tim_pwr_en_q} \
    -ack_port           {ack  tim_pwr_ack} \
    -on_state           {ON   vin {en}} \
    -off_state          {OFF  {!en}}

set_isolation ISO_TIM -domain PD_TIM \
    -isolation_supply_set SS_AON -clamp_value 0 \
    -elements {u_timer/irq_o} \
    -isolation_signal u_pmu/tim_iso_en_q -isolation_sense high

set_retention RET_TIM -domain PD_TIM \
    -retention_supply_set SS_AON \
    -elements {u_timer/load_q}
set_retention_control RET_TIM -domain PD_TIM \
    -save_signal    {u_pmu/tim_ret_save_q posedge} \
    -restore_signal {u_pmu/tim_ret_restore_q posedge}
```

### 3. Link `SystemC::lp` and Run

```cmake
find_package(SystemCLP 1.0 CONFIG REQUIRED)
add_executable(sim tb_main.cpp)
target_link_libraries(sim PRIVATE SystemC::lp)
```

Include `<systemc-lp>` in the testbench (after `<uvm>`, `<fc4sc.hpp>`, or `<crave2uvm.h>` if you
use those libraries so their header-only bridges activate automatically):

```cpp
#include <systemc>
#include <uvm>         // optional: activates sclp_uvm.h RAL bridge
#include <fc4sc.hpp>   // optional: activates sclp_fc4sc.h PST & SVA bridge
#include <systemc-lp>

// Drive root supply pads from the testbench (mirrors IEEE 1801 `import UPF::*;`):
sc_lp::upf::supply_on("VDD_AON", 0.90);
sc_lp::upf::supply_on("VSS", 0.0);
```

Run functional or power-aware simulations from the same binary:

```bash
./sim                                                   # LP-OFF: callbacks unregister (0% overhead)
./sim --upf subsys.upf                                  # LP-ON: UPF 3.1 active
./sim --upf subsys.upf --lp-corrupt=jitter --lp-seed=42 --lp-ucis ucis.xml
```

## Three-Tier Turnoff

| Mode | Selection | Recompile | Relink | `libtcl` Needed | Behavior |
| :--- | :--- | :---: | :---: | :---: | :--- |
| **1a. CLI LP-ON** | `./sim --upf top.upf` | No | No | Yes | Full IEEE 1801 execution |
| **1b. CLI LP-OFF** | `./sim` or `./sim --no-lp` | No | No | Yes | Unregisters runtime callbacks after elaboration; `m_power_policy_active == false` |
| **2. Link Stub** | Link `SystemC::lp_stub` | No | Yes | **No** | ABI-compatible no-op library (`libsystemc-lp-stub`) for hosts without Tcl |
| **3. Elision** | `-DSYSTEMC_LP_DISABLE` | Yes | Yes | **No** | Folds `SCLP_*` macros and `sc_lp::upf::*` inline calls to `((void)0)` / constants |

Exported CMake targets (`SystemC::lp` and `SystemCLP::lp` are aliases for `SystemCLP::systemc-lp`;
`SystemC::lp_stub` and `SystemCLP::lp_stub` are aliases for `SystemCLP::systemc-lp-stub`).

## CLI Flags and Environment Variables

`sclp_simcontext` inspects `sc_core::sc_argv()` and environment variables at
`SC_POST_END_OF_ELABORATION`:

| Flag / Variable | Values | Effect |
| :--- | :--- | :--- |
| `--upf <file>`, `--upf=<file>`, `+UPF=<file>` | path | Load `.upf` Tcl script if none was loaded programmatically |
| `SYSTEMC_LP_UPF` (alias `SCLP_UPF`) | path | Environment fallback for `--upf` |
| `--no-lp`, `--lp=off` | — | Force low-power instrumentation off even if `--upf` or `load_upf()` was used |
| `SYSTEMC_LP_DISABLE` (alias `SCLP_DISABLE`) | `1` / `true` | Environment fallback for `--no-lp` (`-DSYSTEMC_LP_DISABLE` elides at compile time) |
| `--lp-corrupt=<mode>` | `flip`, `scramble`, `zero`, `one`, `jitter` | Select 2-state off-domain corruption policy (default: `flip`; 4-state channels always drive `'X`) |
| `--lp-seed=<uint64>`, `--seed <uint64>` | integer (`0x...` ok) | Base PRNG seed for `scramble` and `jitter` |
| `--lp-ucis <file>`, `--lp-ucis=<file>` | path | Write schema-valid UCIS 1.0 XML coverage at `SC_PRE_STOP` (when `<fc4sc.hpp>` is active) |

## Known Limits and Formal Pairing

- **Post-elaboration Tcl specialization:** `.upf` files execute as Tcl programs against one
  elaborated parameter configuration; unexecuted Tcl branches are not analyzed statically.
- **Digital rail abstraction:** Supply nets carry discrete states (`OFF`, `UNDETERMINED`,
  `PARTIAL_ON`, `FULL_ON`), integer microvolt potentials, and digital `-ack_delay` timers. Analog
  IR drop, inrush current, and LDO droop require SPICE or SystemC-AMS.
- **Two-state wide-comparator masking:** On 2-state C++ / Verilator signals, `--lp-corrupt=jitter`
  reduces single-bit control-masking escape to $2^{-K}$ across $K$ off-domain clock cycles, but a
  wide equality decoder (`tag == 32'hDEAD_BEEF`) still escapes random 2-state values with
  probability $1 - 2^{-32}$ per cycle. Pair `systemc-lp` with `svcc prove-upf` or `InFormal
  check_lp` two-copy miters for exhaustive $2^W$ corruption checks; see
  [`docs/integrations.md`](docs/integrations.md).

## Documentation and Repository Layout

| Path | Description |
| :--- | :--- |
| [`docs/architecture.md`](docs/architecture.md) | Kernel power-policy hooks, four-phase `W553`-free scheduler, port-path resolution, and resolved-bus Z-clamping |
| [`docs/upf_subset.md`](docs/upf_subset.md) | Supported IEEE Std 1801 (UPF 3.1) Tcl commands/options, `simstate` quartet, corruption modes, SRAMs, and `SC_REPORT` IDs |
| [`docs/integrations.md`](docs/integrations.md) | `Verilator --sc` + `package UPF` DPI, UVM-SystemC RAL, FC4SC SVA/UCIS, CRAVE, TLM-2.0, VCD tracing, and `svcc`/`InFormal` formal flows |
| `src/systemc-lp`, `src/systemc-lp.h` | Public top-level C++17 headers |
| `src/sysc_lp/` | UPF IR (`upf/`), `libtcl` loader, runtime kernel (`kernel/`), supply package (`supply/`), SV DPI (`sv/`), SRAMs (`datatypes/`), and DV bridges (`bridge/`) |
| `cmake/` | `SystemCLPConfig.cmake.in`, `SystemCLPVerilator.cmake`, and `gen_verilator_bind.py` |
| `tests/` | 21 CTests covering Tcl parsing, RTL UPF semantics, 3-tier swap, Verilator `--sc`, dual-rail SRAMs, UCIS XML, and cross-tool formal regression cases |

## License and Citation

Licensed under the [Apache License, Version 2.0](LICENSE). Citation metadata is provided in
[`CITATION.cff`](CITATION.cff).
