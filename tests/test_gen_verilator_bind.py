#!/usr/bin/env python3
"""Unit tests for cmake/gen_verilator_bind.py and cmake/SystemCLPVerilator.cmake."""

import argparse
import importlib.util
from pathlib import Path
import re
import sys
import tempfile


def load_gen_verilator_bind(repo_root: Path):
    mod_path = repo_root / "cmake" / "gen_verilator_bind.py"
    spec = importlib.util.spec_from_file_location("gen_verilator_bind", mod_path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_synthetic_verilator_classification(repo_root: Path) -> None:
    gvb = load_gen_verilator_bind(repo_root)

    root_h = """\
class alignas(64) Vfake_dut___024root final {
  public:
    union {
        struct {
            sc_core::sc_in<bool> clk;
            sc_core::sc_in<bool> rst_n;
            sc_core::sc_in<uint32_t> wdata;
            sc_core::sc_out<uint32_t> dout;
        } __VprimaryPorts;
    };
    ::CData/*0:0*/ fake_dut__DOT__clk;
    ::CData/*0:0*/ fake_dut__DOT__rst_n;
    ::SData/*15:0*/ fake_dut__DOT__wdata;
    ::SData/*15:0*/ fake_dut__DOT__dout;
    ::SData/*15:0*/ fake_dut__DOT__comb_wire;
    ::SData/*15:0*/ fake_dut__DOT__flop_multiline;
    ::SData/*15:0*/ fake_dut__DOT__flop_inline;
    ::SData/*15:0*/ fake_dut__DOT__flop_dly;
    ::CData/*0:0*/ fake_dut__DOT__act_only_sig;
    ::CData/*0:0*/ fake_dut__DOT__nba_comb_sig;
};
"""

    root_cpp = """\
bool Vfake_dut___024root___eval_ico(Vfake_dut___024root* vlSelf, ::CData/*0:0*/ firstIteration) {
    // Comment with misleading brace } and assignment vlSelfRef.fake_dut__DOT__flop_inline = 0;
    const char* s = "string with { brace and vlSelfRef.fake_dut__DOT__flop_multiline = 0;";
    vlSelfRef.fake_dut__DOT__clk = 0;
    vlSelfRef.fake_dut__DOT__rst_n = 0;
    vlSelfRef.fake_dut__DOT__wdata = 0;
    vlSelfRef.fake_dut__DOT__comb_wire
        = vlSelfRef.fake_dut__DOT__flop_multiline;
    vlSelfRef.fake_dut__DOT__dout
        = vlSelfRef.fake_dut__DOT__comb_wire;
    return 0;
}

bool Vfake_dut___024root___eval_act(Vfake_dut___024root* vlSelf) {
    vlSelfRef.fake_dut__DOT__act_only_sig = 1U;
    return 0;
}

void Vfake_dut___024root___nba_comb__TOP__0(Vfake_dut___024root* vlSelf) {
    vlSelfRef.fake_dut__DOT__nba_comb_sig = 1U;
}

void Vfake_dut___024root___eval_body__nba(Vfake_dut___024root* vlSelf) {
    ::SData/*15:0*/ __VdlyVal__fake_dut__DOT__flop_dly__v0;
    __VdlyVal__fake_dut__DOT__flop_dly__v0 = vlSelfRef.fake_dut__DOT__wdata;
    if (vlSelfRef.fake_dut__DOT__rst_n == 1U) {
        vlSelfRef.fake_dut__DOT__flop_multiline
            = vlSelfRef.fake_dut__DOT__wdata;
    }
    // Combinational fanout inlined into NBA by Verilator 5.x must remain non-sequential:
    vlSelfRef.fake_dut__DOT__comb_wire = vlSelfRef.fake_dut__DOT__flop_multiline;
    vlSelfRef.fake_dut__DOT__dout = vlSelfRef.fake_dut__DOT__comb_wire;
}

void Vfake_dut___024root___nba_sequent__TOP__0(Vfake_dut___024root* vlSelf) {
    vlSelfRef.fake_dut__DOT__flop_inline = vlSelfRef.fake_dut__DOT__wdata;
}
"""

    root_slow_cpp = """\
VL_ATTR_COLD void Vfake_dut___024root___ctor_var_reset(Vfake_dut___024root* vlSelf) {
    vlSelf->fake_dut__DOT__clk = 0;
    vlSelf->fake_dut__DOT__flop_multiline = 0;
    vlSelf->fake_dut__DOT__act_only_sig = 0;
}

VL_ATTR_COLD bool Vfake_dut___024root___eval_stl(Vfake_dut___024root* vlSelf, ::CData/*0:0*/ firstIteration) {
    vlSelfRef.fake_dut__DOT__comb_wire = vlSelfRef.fake_dut__DOT__flop_multiline;
    vlSelfRef.fake_dut__DOT__dout = vlSelfRef.fake_dut__DOT__comb_wire;
    return 0;
}
"""

    with tempfile.TemporaryDirectory() as td:
        mdir = Path(td)
        (mdir / "Vfake_dut___024root.h").write_text(root_h, encoding="utf-8")
        (mdir / "Vfake_dut___024root__0.cpp").write_text(root_cpp, encoding="utf-8")
        (mdir / "Vfake_dut___024root__0__Slow.cpp").write_text(root_slow_cpp, encoding="utf-8")

        scalars, _ = gvb.classify_verilator_signals(str(mdir), "Vfake_dut", "fake_dut")
        seq_map = {hpath: is_seq for _, hpath, _, is_seq in scalars}

        assert seq_map["fake_dut.clk"] is False
        assert seq_map["fake_dut.rst_n"] is False
        assert seq_map["fake_dut.wdata"] is False
        assert seq_map["fake_dut.dout"] is False
        assert seq_map["fake_dut.comb_wire"] is False
        assert seq_map["fake_dut.act_only_sig"] is False
        assert seq_map["fake_dut.nba_comb_sig"] is False

        assert seq_map["fake_dut.flop_multiline"] is True
        assert seq_map["fake_dut.flop_inline"] is True
        assert seq_map["fake_dut.flop_dly"] is True


def test_generated_subsys_bind_header(bind_hdr: Path) -> None:
    text = bind_hdr.read_text(encoding="utf-8")
    entries: dict[str, bool] = {}
    pat = re.compile(
        r'sclp_register_verilator_var\(make_path\("([^"]+)"\),\s*[^,]+,\s*\d+u,\s*(true|false)\);'
    )
    for m in pat.finditer(text):
        entries[m.group(1)] = m.group(2) == "true"

    expected_false = [
        "clk",
        "rst_n",
        "wdata",
        "pmu_cmd",
        "pmu_cmd_valid",
        "cfg_we",
        "sram_we",
        "sram_addr",
        "core_dout",
        "core_valid",
        "pwr_en_w",
        "iso_en_w",
        "ret_save_w",
        "ret_restore_w",
        "core_por_n_w",
        "u_core.clk",
        "u_core.por_n",
        "u_core.wdata",
        "u_core.core_dout",
        "u_core.core_valid",
    ]
    expected_true = [
        "u_core.acc_q",
        "u_core.valid_q",
        "u_core.cfg_alpha_q",
        "u_core.cfg_beta_q",
        "u_pmu.pwr_en_q",
        "u_pmu.iso_en_q",
        "u_pmu.ret_save_q",
        "u_pmu.ret_restore_q",
        "u_pmu.core_por_n_q",
    ]

    for sig in expected_false:
        assert sig in entries, f"missing expected non-sequential signal {sig} in {bind_hdr}"
        assert entries[sig] is False, f"expected {sig} to have is_sequential=false, got true"

    for sig in expected_true:
        assert sig in entries, f"missing expected sequential flop {sig} in {bind_hdr}"
        assert entries[sig] is True, f"expected {sig} to have is_sequential=true, got false"


def test_cmake_verilator_uses_target_include_dir(repo_root: Path) -> None:
    cmake_text = (repo_root / "cmake" / "SystemCLPVerilator.cmake").read_text(encoding="utf-8")
    assert "get_target_property(_SCLP_INC SystemCLP::systemc-lp INTERFACE_INCLUDE_DIRECTORIES)" in cmake_text
    assert "BUILD_INTERFACE" in cmake_text


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind-hdr", default="", help="Optional generated Vsv_subsys_dut_sclp_bind.h to verify")
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    test_synthetic_verilator_classification(repo_root)
    if args.bind_hdr:
        test_generated_subsys_bind_header(Path(args.bind_hdr))
    test_cmake_verilator_uses_target_include_dir(repo_root)

    print("test_gen_verilator_bind: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
