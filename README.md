# SystemC-LP (`systemc-lp`) — IEEE Std 1801 UPF Power-Aware Simulation for SystemC

`systemc-lp` (`SystemCLP`) brings **IEEE Std 1801 (UPF)** power-aware simulation and verification to C++17 / SystemC 3.0.3 testbenches under **Strict Flow A** (100% pure golden RTL + sidecar `.upf` files + testbench `sc_lp::upf::supply_on` / `supply_off`).

## Key Capabilities
- **Embedded `libtcl` IEEE 1801 Front-End (`sclp_tcl_loader`):** Executes real `.upf` Tcl scripts (`foreach`, variables, `set_scope`, `load_upf`, `create_power_domain`, `create_supply_port/net/set`, `create_power_switch`, `create_pst`/`add_pst_state`, `set_isolation`, `set_retention`, `set_level_shifter`).
- **On-Demand SystemC 3.0.3 Kernel Execution:** Attaches domain process gating (`sc_process_b`), channel corruption (`FLIP_CURRENT` / `SEEDED_SCRAMBLE` on 2-state types, `'X` on 4-state `sc_logic`/`sc_lv`), boundary isolation (`0`, `1`, `latch`), and shadow retention (`save`/`restore` + hazard checks) directly onto `sc_module` and `sc_signal_channel` without modifying RTL.
- **Three Zero-Churn Swap Modes:**
  1. **Runtime CLI Toggle:** Same binary runs functional (`./sim`) at 0% callback overhead or power-aware (`./sim --upf top.upf`).
  2. **Link-Time Swap:** Link `SystemC::lp` (`libsystemc-lp`, full UPF + Tcl) vs. `SystemC::lp_stub` (`libsystemc-lp-stub`, zero-Tcl ABI-compatible no-op stub).
  3. **Compile-Time Elision:** `-DSYSTEMC_LP_DISABLE` folds all `SCLP_*` macros and `sc_lp::upf::*` calls to `((void)0)`.
- **Zero-Coupling DV Stack Bridges:** Header-only `#ifdef` bridges via `#include <systemc-lp>` for `uvm-systemc` (`uvm_reg_block::get_root_blocks()` mirror corruption/retention sync), `fc4sc` (dynamic PST state/transition covergroups + UCIS 1.0 XML), `crave`, and `Verilator --sc` (`sysc_lp/bridge/sclp_verilator.h`).
