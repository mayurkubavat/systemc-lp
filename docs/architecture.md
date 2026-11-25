# Kernel Architecture and Execution Model

`systemc-lp` executes IEEE Std 1801 power intent at register-transfer accuracy without editing
`SC_MODULE` or SystemVerilog RTL source files (**Strict Flow A**). This document explains how the
library couples to the SystemC 3.0.3 kernel, organizes its modular kernel translation units, avoids
IEEE 1666-2023 stage-callback violations, and resolves hierarchical boundary crossings.

---

## 1. Modular Five-Unit Kernel Layout (`src/sysc_lp/kernel/`)

To keep each stage of IEEE 1801 execution isolated and testable, the runtime kernel is partitioned
into five focused translation units sharing a private internal header (`sclp_kernel_internal.h`,
excluded from public installation):

| Translation Unit | Responsibility |
| :--- | :--- |
| `sclp_simcontext.cpp` | Singleton bootstrap, CLI/environment option parser (`--upf`, `--lp-lint`, `--lp-corrupt`, `--lp-ucis`), supply/domain queries, and `sc_stage_callback_if` dispatch. |
| `sclp_elaborator.cpp` | Post-elaboration SystemC object-tree and port-binding walk, `set_port_attributes`, `set_simstate_behavior`, & `sim_corruption_control` application, `set_retention_elements` expansion, switch/isolation/retention/SRAM binding, `SCLP_ID_ELABORATION_` diagnostics, and kernel process spawning. |
| `sclp_supply_solver.cpp` | Topological fixed-point `create_power_switch` & `-resolve` multi-driver net solver, `-ack_delay` staggered ramp scheduling, `set_inrush_limit` concurrency guard, and `add_power_state` (`supply_set`, `domain`, and `power_state_group`) expression evaluation. |
| `sclp_strategy_eval.cpp` | Pre-collapse isolation conjunction & latch clamping, edge/level retention `save`/`restore`, partial-rail voltage-floor brownout & `-retention_condition` enforcement, four-mode `simstate` transitions, `CORRUPT_JITTER` clock updates, and dual-rail SRAM write-disturb checks. |
| `sclp_pst_checker.cpp` | Quiescent `SC_PRE_TIMESTEP` Power State Table tuple & `-transition` / `add_pst_transition` legality checks, runtime `set_level_shifter` checks, and time-zero static UPF/PST/RTL sign-off lint (`run_static_lint()`, 6 structural rules). |

---

## 2. Why Kernel Policy Hooks Instead of External `force`

Attempting to layer UPF corruption onto an unmodified SystemC kernel via external stage callbacks
and `uvm_hdl_force`-style channel overrides fails for three structural reasons:

1. **Active off-domain processes:** `SC_METHOD` and `SC_CTHREAD` processes inside a powered-down
   `SC_MODULE` continue waking on every clock edge, wasting host CPU cycles and computing fresh
   next-state values that contend with external overrides.
2. **Driver-check collisions:** Writing an `sc_signal` from an external observer trips
   `SC_ONE_WRITER` enforcement unless multi-writer mode is enabled globally.
3. **Fault-injection interference:** Overloading user `force`/`release` state clobbers legitimate
   functional fault-injection forces issued by UVM sequences.

Instead, `systemc-lp` relies on a minimal, UPF-agnostic policy interface (`sc_power_policy_if.h`,
zero Tcl dependencies) in [`mayurkubavat/systemc`](https://github.com/mayurkubavat/systemc):

- **`sc_module` domain tag (`sc_domain_policy_if*`):** Associates each elaborated `sc_module`
  subtree with its resolved runtime domain without changing `SC_MODULE` constructors.
- **Orthogonal process power gating (`sc_process_b::set_power_gated(bool, bool)`):** Suppresses
  static `SC_METHOD` and `SC_CTHREAD` dispatch while a domain's `simstate` is `CORRUPT` or
  `CORRUPT_ON_ACTIVITY`, independent of user `disable()`/`suspend()` calls. On wakeup
  (`true -> false`), combinational methods are re-scheduled and active reset levels are re-sampled.
- **Predicted-inactive channel update hook (`sc_signal_channel`):** A single predicted
  `bool m_power_policy_active` flag (`false` when LP is inactive) guards `m_power_ext_p` inside
  `sc_signal_t<T,POL>::update()`, `sc_signal<bool>::update()`, `sc_signal<sc_logic>::update()`,
  `sc_buffer`, `sc_signal_resolved`, and `sc_signal_rv<W>`. When an RTL driver process is gated
  off, `trigger_power_update()` schedules the channel onto the kernel update phase while keeping
  `SC_ONE_WRITER` active during normal operation. `posedge_event()`, `negedge_event()`, and
  `value_changed_event()` fire identically across `bool`, C++ fixed-width integers,
  `sc_int`/`sc_uint`, `sc_bigint`/`sc_biguint`, `sc_bv`, `sc_logic`, and `sc_lv`.

---

## 3. Four-Phase Scheduler and IEEE 1666-2023 `W553` Compliance

IEEE Std 1666-2023 forbids immediate, delta, and timed `sc_event::notify()` calls inside
`SC_POST_UPDATE` and `SC_PRE_TIMESTEP` stage callbacks, issuing kernel warning `(W553) forbidden
action in stage callback` if violated. `sclp_simcontext` decouples active power-network evaluation
from quiescent postponed checks across four phases:

1. **Elaboration & Time-Zero Lint (`SC_POST_END_OF_ELABORATION`):**
   - Parses CLI flags and environment variables. If no `.upf` sidecar was loaded (or `--no-lp` is
     set), `sclp_simcontext` unregisters `SC_PRE_TIMESTEP`, `SC_PRE_PAUSE`, and `SC_PRE_STOP`
     immediately so functional runs incur zero runtime callback invocations.
   - Otherwise, evaluates `.upf` Tcl via `sclp_tcl_loader`, walks the SystemC object tree to bind
     modules, processes, clocks, channels, and boundary ports, spawns `__sclp_power_eval__`,
     `__sclp_clk_sync__`, and `__sclp_dom_activity__`, and (when `--lp-lint` or `SYSTEMC_LP_LINT`
     is active) executes static structural sign-off checks over all elaborated crossings and PST
     rows before cycle 0.
2. **Evaluate Phase (Delta $d$):**
   - `__sclp_power_eval__` wakes on `supply_ev` (notified by `sc_lp::upf::supply_on/off`) or any
     HDL control signal referenced by switches, isolation, or retention strategies.
   - Iterates switch transfer functions and `-resolve` supply nets to a topological fixed point,
     evaluates isolation clamps *before* domain collapse (so `-clamp_value latch` captures clean
     pre-collapse values), processes retention `save`/`restore` triggers and hazards, updates
     domain `simstate`s, gates/ungates processes, notifies TLM DMI invalidators on `ENTER_CORRUPT`,
     and calls `trigger_power_update()` with zero `W553` warnings.
3. **Update Phase (`sc_signal::update()`):**
   - Each scheduled channel queries `evaluate_power_action()` (or `evaluate_driver_power_action()`
     on resolved multi-driver buses) to commit `SC_PWR_CLAMP_{ZERO,ONE,Z,LATCH}`,
     `SC_PWR_RESTORE_RETAINED`, or `SC_PWR_CORRUPT_{FLIP,SCRAMBLE,ZERO,ONE}`.
4. **Postponed Quiescent Point (`SC_PRE_TIMESTEP`):**
   - After all delta cycles at the current timestamp settle, `check_psts_and_shifters()` performs
     read-only Power State Table tuple legality checks, `prev_state -> cur_state` transition
     legality checks, cross-domain voltage level-shifter checks, and FC4SC covergroup sampling.

---

## 4. Boundary Port-Path Resolution and Multi-Strategy Isolation

In SystemC RTL, a child module's output port (`sc_out<T> u_timer.tim_irq`, an `sc_port_base`) is
bound via `get_interface()` to a parent channel (`sc_signal<T> dut.tim_irq`, an
`sc_signal_channel`), often with distinct local names. Meanwhile, IEEE Std 1801-2018 §6.19 scopes
`set_isolation -elements`, `set_level_shifter -elements`, and `set_port_attributes -ports` to
domain instances or boundary ports (`u_timer/tim_irq`).

During elaboration (`walk_ports()`), `sclp_elaborator.cpp` records every bound `sc_port_base::name()`
on its target channel policy (`bound_port_paths`). Path matching (`matches_upf_path()`) checks both
the `sc_signal_channel` name and all bound child/parent port paths, normalizing `/` and `.`
separators, stripping `set_design_top` prefixes, stripping bit slices `[msb:lsb]`, and expanding
`*`/`?` globs. Unmatched UPF `-elements` or control signal paths emit `SC_REPORT_WARNING` under
`/Accellera/SystemC-LP/ELABORATION` rather than failing open silently.

When multiple `set_isolation` strategies apply to the same switchable domain, `sclp_strategy_eval.cpp`
computes domain-wide isolation status (`dom->iso_asserted`) as the logical conjunction (`&&`) across
all non-`-no_isolation` strategies on that domain. On shared multi-driver buses
(`sc_signal_resolved`, `sc_signal_rv<W>`), `evaluate_driver_power_action()` inspects each driving
process's parent module domain individually: under `-clamp_value Z`, only drivers in an isolated
domain contribute `SC_LOGIC_Z`, allowing always-on peers on the same bus to drive valid logic
levels without `'X` contention.
