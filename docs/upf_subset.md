# Supported IEEE Std 1801 (UPF 3.1) Subset and Runtime Semantics

`sclp_tcl_loader` embeds `Tcl_Interp` (`libtcl`) so standard Tcl control flow (`set`, `foreach`,
`if`, `expr`, `proc`, string manipulation, nested `source` / `load_upf`) executes natively when
building `sc_lp::upf_design_intent`.

---

## 1. UPF Tcl Commands and Options

| Command | Supported Options and Semantics |
| :--- | :--- |
| `upf_version` | Accepts version string (e.g., `2.1`, `3.1`, `4.0`). |
| `name_format` | Accepts hierarchy/identifier naming format directives (compatibility no-op; `/` and `.` normalize automatically). |
| `set_design_top` | Sets top instance prefix stripped/normalized during SystemC hierarchy lookup. |
| `set_scope` | Updates current hierarchical scope (`.` / `/` normalized; `..` and `/` supported). |
| `load_upf` | `<file> [-scope <subpath>] [-version <ver>]` — evaluates nested child `.upf` in scope. |
| `find_objects` | `<scope> [-pattern <glob>] [-object_type {inst\|port\|net\|reg\|signal\|any}] [-direction {in\|out\|inout\|any}] [-transitive {TRUE\|FALSE}] [-ignore_case]` |
| `create_supply_port` | `<name> [-direction {in\|out}] [-domain <dom>]` |
| `create_supply_net` | `<name> [-domain <dom>] [-resolve {unresolved\|one_hot\|parallel\|parallel_one_hot}]` |
| `connect_supply_net` | `<net> -ports {<port_list>}` |
| `create_supply_set` | `<name> [-function {power <net>}] [-function {ground <net>}] [-update]` |
| `associate_supply_set` | `<supply_set> -handle <domain_or_handle>` |
| `set_domain_supply_net` | `<domain> -primary_power_net <net> -primary_ground_net <net>` (UPF 1.0/2.0 primary rail binding). |
| `create_power_domain` | `<name> [-include_scope] [-elements {<list>}] [-supply {primary <ss>}]` |
| `create_power_state_group` | `<group_name>` — defines a composite UPF 2.1+ power state group refined via `add_power_state -group`. |
| `add_port_state` | `<port_or_sw_out> -state {<name> <nom> [<min> <max>]} \| -state {<name> partial <nom> [<min> <nom> <max>]} \| -state {<name> off}` |
| `add_power_state` | `<target> [-domain \| -supply \| -group \| -update] [-state {<name> [-supply_expr {...}] [-logic_expr {...}] [-simstate {NORMAL\|CORRUPT\|CORRUPT_ON_ACTIVITY\|CORRUPT_STATE_ON_CHANGE}] [-illegal\|-legal]}]... [-transition {<name> <from_or_list> <to_or_list> [-illegal\|-legal]}]...` |
| `create_power_switch` | `<name> -domain <dom> -input_supply_port {<p> <net>}... -output_supply_port {<p> <net>} -control_port {<p> <sig>}... [-ack_port {<p> <sig> [<expr>]}] [-ack_delay {<p> <time_ns>}] -on_state {<n> <in_p> {<bool_expr>}}... [-on_partial_state {...}] [-off_state {<n> {<bool_expr>}}] [-error_state {<n> {<bool_expr>}}]` |
| `set_inrush_limit` | `<max_concurrent> [-supply <net>] [-domain <dom>]` (also `sc_lp::upf::set_inrush_limit`) — bounds concurrent `-ack_delay` switch ramp windows on a shared parent supply or domain (`SCLP_ID_SUPPLY_`). |
| `create_pst` | `<name> -supplies {<port_or_sw_out_list>}` |
| `add_pst_state` | `<name> -pst <pst_name> -state {<port_state_tuple>}` |
| `add_pst_transition` | `<name> -pst <pst_name> -from {<state_list>} -to {<state_list>} [-illegal \| -legal]` |
| `set_isolation` | `<name> -domain <dom> [-isolation_supply_set <ss>] [-isolation_power_net <net>] [-isolation_ground_net <net>] [-clamp_value {0\|1\|latch\|Z\|z}] [-applies_to {outputs\|inputs\|both}] [-location {self\|parent\|fanout\|automatic}] [-source <ss>] [-sink <ss>] [-diff_supply_only {TRUE\|FALSE}] [-no_isolation] [-elements {<list>}] [-exclude_elements {<list>}] [-isolation_signal <sig>] [-isolation_sense {high\|low}]` |
| `set_isolation_control` | `<name> -domain <dom> -isolation_signal <sig> [-isolation_sense {high\|low}] [-location {...}]` |
| `set_retention` | `<name> -domain <dom> [-retention_supply_set <ss>] [-retention_power_net <net>] [-retention_ground_net <net>] [-elements {<paths_or_list_names>}] [-exclude_elements {<list>}] [-save_signal {<sig> {posedge\|negedge\|high\|low}}] [-restore_signal {<sig> {posedge\|negedge\|high\|low}}] [-save_condition {<expr>}] [-restore_condition {<expr>}] [-retention_condition {<expr>}] [-use_retention_as_primary]` |
| `set_retention_control` | `<name> -domain <dom> -save_signal {<sig> <sense>} -restore_signal {<sig> <sense>} [-save_condition {<expr>}] [-restore_condition {<expr>}] [-retention_condition {<expr>}]` |
| `set_retention_elements` | `<list_name> -elements {<list>} [-exclude_elements {<list>}] [-applies_to {...}] [-retention_purpose {...}]` — defines reusable UPF 3.1 retention element lists referenced by `set_retention -elements`. |
| `set_level_shifter` | `<name> -domain <dom> [-elements {<list>}] [-exclude_elements {<list>}] [-applies_to {outputs\|inputs\|both}] [-rule {low_to_high\|high_to_low\|both}] [-threshold <volts>] [-source <ss>] [-sink <ss>] [-location {...}]` |
| `set_port_attributes` | `[-ports {<list>}] [-domains {<list>}] [-elements {<list>}] [-model <m>] [-applies_to {inputs\|outputs\|both}] [-clamp_value {0\|1\|latch\|Z}] [-is_isolated {TRUE\|FALSE}] [-driver_supply <ss>] [-receiver_supply <ss>]` |
| `set_simstate_behavior` | `{ENABLE \| DISABLE} [-domain <dom>] [-model <m>] [-elements {<list>}] [-exclude_elements {<list>}]` — selectively suppresses `simstate` corruption for black-box IPs or calibration registers during bring-up. |
| `sim_corruption_control` | `{ALL \| REGISTER_ONLY \| COMBINATIONAL_ONLY \| NONE} [-domain <dom>] [-model <m>] [-elements {<list>}] [-exclude_elements {<list>}]` — UPF 3.1 selective sequential vs. combinational corruption control. |

Boolean expressions in `-on_state`, `-off_state`, `-error_state`, `-logic_expr`, `-save_condition`,
and `-restore_condition` support `!`, `~`, `&&`, `&`, `||`, `|`, `^`, `==`, `!=`, parentheses, and
boolean literals. Supply expressions in `add_power_state -supply_expr` support `{FULL_ON, 0.90}`
(10 mV matching tolerance), bare state tokens (`FULL_ON`, `PARTIAL_ON`, `OFF`, `UNDETERMINED`),
`power` / `ground` / `primary` handles, and named supply-set or domain state comparisons.

---

## 2. Time-Zero Static LP Sign-Off Lint (`--lp-lint` / `sc_lp::upf::run_static_lint`)

Passing `--lp-lint` (warnings) or `--lp-lint=error` (errors) — or calling
`sc_lp::upf::run_static_lint(promote_to_error)` — inspects the elaborated SystemC hierarchy against
all UPF strategies and PST rows before cycle 0 without requiring dynamic power-down stimulus:

| Lint Tag | Static Structural Check |
| :--- | :--- |
| `[LINT_ISO_MISSING]` | Boundary channel crosses from a collapsible domain into a sink domain that can remain active without a covering `set_isolation` or `-no_isolation` waiver. |
| `[LINT_ISO_SELF_SUPPLY]` | Non-waived `set_isolation` on a collapsible domain uses `-location self` without an independent always-on supply, or references a collapsible isolation rail. |
| `[LINT_RET_SUPPLY_OFF]` | `set_retention` on a collapsible domain uses the domain's switched primary rail or a retention supply rail that can turn `OFF`. |
| `[LINT_LS_MISSING]` | Cross-domain boundary channel exhibits an active voltage delta $> 50\text{ mV}$ in at least one legal PST state (including unvisited DVFS rows) without a matching `set_level_shifter`. |
| `[LINT_LS_REDUNDANT]` | `set_level_shifter` covers no boundary crossing whose active voltage delta ever exceeds `-threshold` in the configured `-rule` direction. |
| `[LINT_INRUSH_UNSTAGGERED]` | Switches governed by `set_inrush_limit` share identical control signals or lack non-zero `-ack_delay` ramp timers needed for staggered wakeup sequencing. |

---

## 3. Four `simstate` Modes, `set_simstate_behavior`, and UPF 3.1 `sim_corruption_control`

1. **`NORMAL`:** Domain processes execute and channels update normally.
2. **`CORRUPT`:** Domain processes are power-gated; non-clamped domain channels and external
   variables corrupt immediately according to `set_simstate_behavior` and `sim_corruption_control`:
   - `ALL` (default): corrupts both sequential registers and combinational nets.
   - `REGISTER_ONLY`: corrupts sequential flip-flops/CTHREAD channels while combinational nets hold pre-collapse values.
   - `COMBINATIONAL_ONLY`: corrupts combinational nets while sequential registers hold state.
   - `NONE`: suppresses corruption on matching elements/domains.
3. **`CORRUPT_ON_ACTIVITY`:** Domain processes are power-gated and sequential channels corrupt
   immediately, while combinational channels hold their pre-collapse output until any domain input
   channel toggles.
4. **`CORRUPT_STATE_ON_CHANGE`:** Models drowsy/partial-on standby (`PARTIAL_ON` primary rail or
   explicit `add_power_state -simstate CORRUPT_STATE_ON_CHANGE`). Processes remain runnable so any
   attempted register write or ungated clock mutation fires `/Accellera/SystemC-LP/RET_HAZARD` and
   corrupts the mutated state.

---

## 4. Off-Domain Corruption Policies

On 4-state SystemC types (`sc_logic`, `sc_lv<W>`), corruption always drives `SC_LOGIC_X`. On
2-state C++ and SystemC types (`bool`, `uint*_t`, `sc_int<W>`, `sc_uint<W>`, `sc_bv<W>`,
`sc_biguint<W>`), `corrupt_policy_e` (`--lp-corrupt=<mode>`) controls the value written:

| Policy (`corrupt_policy_e`) | CLI Value | 2-State Mapping | Tradeoff |
| :--- | :--- | :--- | :--- |
| `FLIP_CURRENT` (default) | `flip` | `~cur` | Deterministic single-collapse bit flip; cancels across even glitch counts. |
| `SEEDED_SCRAMBLE` | `scramble` | `splitmix64(seed ^ hash ^ epoch)` | Distinct pseudo-random vector per collapse epoch; static while OFF ($50\%$ 1-bit mask rate per episode). |
| `CORRUPT_JITTER` | `jitter` | `splitmix64(seed ^ hash ^ epoch ^ step)` | Re-scrambles un-isolated channels and flops on every clock edge while `CORRUPT` ($2^{-K}$ 1-bit escape over $K$ cycles). |
| `ALL_ZEROS` | `zero` | `0` | Diagnostic check for active-low logic. |
| `ALL_ONES` | `one` | `~0` | Diagnostic check for active-high logic. |

---

## 5. Retention Hazard Checks and Dual-Rail SRAMs

`sclp_strategy_eval.cpp` enforces eight retention and wakeup ordering checks automatically:

1. **Simultaneous `save && restore`:** Corrupts both shadow and active state and reports `RET_HAZARD`.
2. **`save` while primary or retention supply is not healthy:** Invalidates shadow state and reports `RET_HAZARD`.
3. **`restore` without valid saved shadow or while OFF:** Corrupts active state and reports `RET_HAZARD`.
4. **Level-sensitive `save` hazards:** When `-save_signal {<sig> high|low}` is used, toggling a
   retained register while `save` is asserted — or holding `save` asserted across primary rail
   collapse — invalidates the shadow latch and reports `RET_HAZARD`.
5. **Retention partial-rail voltage-floor brownout:** If the retention supply stays `PARTIAL_ON` or
   `FULL_ON` during standby but droops below the minimum voltage floor declared via `add_port_state`
   (`min_voltage_uv`), `systemc-lp` invalidates `retention_valid`, corrupts shadow latches, and
   reports `RET_HAZARD`.
6. **Continuous `-retention_condition` hold check:** Violating `-retention_condition {<bool_expr>}`
   while holding retained state across sleep invalidates and corrupts shadow latches and reports
   `RET_HAZARD`.
7. **Post-restore active-reset clobber (`RET_CLOBBERED_BY_RESET`):** Auto-discovers reset input
   ports (`*rst*`, `*reset*`, `*por*`) on switchable domains and reports an error if an active
   reset overwrites a retained register immediately following `restore`.
8. **Early wakeup de-isolation:** Deasserting isolation after rail restoration before pending
   retention `restore` completes reports `ISO_VIOLATION`.

For embedded SRAMs with separate periphery (`VDD_PERIPH`) and bitcell-array (`VDDM`) rails,
`sc_lp::sclp_register_sram_array` / `sclp_register_sram_words` (`sysc_lp/datatypes/sclp_memory.h`)
corrupts the full buffer in $O(N)$ word operations when `VDDM` collapses, snapshots the array when
`VDD_PERIPH` turns off while `VDDM` stays on, and checks for write-disturb mutations across the
periphery-off window.

---

## 6. SystemC Report IDs (`sysc_lp/utils/sclp_report_ids.h`)

All diagnostics route through `sc_core::sc_report_handler` so tests can filter, promote, or count
them via `sc_report_handler::set_actions(...)` and `get_count(...)`:

| Constant | Report Type String | Default Severity | Trigger |
| :--- | :--- | :--- | :--- |
| `SCLP_ID_INFO_` | `/Accellera/SystemC-LP/INFO` | Info | Informational trace/status messages |
| `SCLP_ID_UPF_PARSE_` | `/Accellera/SystemC-LP/UPF_PARSE` | Error | Tcl syntax error or invalid UPF command option |
| `SCLP_ID_ELABORATION_` | `/Accellera/SystemC-LP/ELABORATION` | Warning | Unmatched UPF `-elements` target or unresolved switch/iso/ret control signal |
| `SCLP_ID_LINT_` | `/Accellera/SystemC-LP/LINT` | Warning / Error | Time-zero static LP sign-off lint finding (`--lp-lint` / `--lp-lint=error`) |
| `SCLP_ID_SUPPLY_` | `/Accellera/SystemC-LP/SUPPLY` | Error | Power-switch `-error_state`, control contention, `-resolve` driver conflict, or `set_inrush_limit` ramp overlap |
| `SCLP_ID_PST_ILLEGAL_` | `/Accellera/SystemC-LP/PST_ILLEGAL` | Error | Illegal PST tuple, `add_power_state -illegal`, or illegal `-transition` / `add_pst_transition` arc |
| `SCLP_ID_ISO_VIOLATION_` | `/Accellera/SystemC-LP/ISO_VIOLATION` | Error | Un-isolated boundary crossing from non-`NORMAL` domain into `NORMAL` sink, early de-isolation, or TLM off-domain access |
| `SCLP_ID_RET_HAZARD_` | `/Accellera/SystemC-LP/RET_HAZARD` | Error | Invalid `save`/`restore` rail state, retention brownout, `-retention_condition` violation, `save && restore`, level-save toggle, `CORRUPT_STATE_ON_CHANGE` write, or SRAM write-disturb |
| `SCLP_ID_RET_CLOBBERED_BY_RESET_` | `/Accellera/SystemC-LP/RET_CLOBBERED_BY_RESET` | Error | Active reset overwrites retained register immediately after `restore` |
| `SCLP_ID_LS_VIOLATION_` | `/Accellera/SystemC-LP/LS_VIOLATION` | Error | Active cross-domain voltage delta exceeds 50 mV without a matching `set_level_shifter` |
| `SCLP_ID_RAL_CORRUPT_` | `/Accellera/SystemC-LP/RAL_CORRUPT` | Error | UVM RAL `read()` on a non-retained register after power collapse prior to reset or re-write |
