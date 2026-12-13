#!/usr/bin/env python3
"""
Generate a zero-touch systemc-lp C++ binding header from a Verilator --sc
(--public-flat-rw) output directory (V<prefix>___024root.h and *024root*.cpp).
"""

import argparse
import glob
import os
import re
import sys


SCALAR_RE = re.compile(
    r"^\s*(?:::)?(CData|SData|IData|QData)/\*(\d+):(\d+)\*/\s+([A-Za-z_][A-Za-z0-9_]*)\s*;"
)
UNPACKED_RE = re.compile(
    r"^\s*(?:::)?VlUnpacked<\s*(?:::)?(CData|SData|IData|QData)/\*(\d+):(\d+)\*/\s*,\s*(\d+)\s*>\s+([A-Za-z_][A-Za-z0-9_]*)\s*;"
)
PRIMARY_INPUT_RE = re.compile(
    r"^\s*sc_core::sc_in<[^>]+>\s+([A-Za-z_][A-Za-z0-9_]*)\s*;"
)
FUNC_DEF_RE = re.compile(
    r"^\s*(?:[A-Za-z_][A-Za-z0-9_:<>*&\s]*\s+)?([A-Za-z_][A-Za-z0-9_:]*)\s*\([^;]*\)\s*\{"
)
ASSIGN_LHS_RE = re.compile(r"vlSelf(?:Ref\.|->)([A-Za-z_][A-Za-z0-9_]*)\s*=(?!=)")
DLY_STAGING_RE = re.compile(
    r"__Vdly(?:Val|_Val)?__([A-Za-z0-9_]+?)(?:__v\d+|_\d+)\b"
)


def decode_verilator_name(raw: str) -> str:
    s = raw.replace("__DOT__", ".").replace("__BRA__", "[").replace("__KET__", "]")
    return s


def strip_cpp_comments_and_strings(text: str) -> str:
    """Replace C++ comments and string literals with spaces while preserving newlines."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch == '"' or ch == "'":
            quote = ch
            out.append(" ")
            i += 1
            while i < n and text[i] != quote:
                if text[i] == "\\" and i + 1 < n:
                    i += 2
                    continue
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            if i < n:
                i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def is_nba_function(func_name: str) -> bool:
    if "dump_triggers" in func_name or "_nba_comb" in func_name:
        return False
    return (
        "_eval_nba" in func_name
        or "_eval_body__nba" in func_name
        or "_nba_sequent" in func_name
    )


def is_comb_or_input_function(func_name: str) -> bool:
    if "dump_triggers" in func_name:
        return False
    return (
        "_eval_ico" in func_name
        or "_ico_comb" in func_name
        or "_eval_stl" in func_name
        or "_stl_comb" in func_name
        or "_stl_sequent" in func_name
        or "_act_comb" in func_name
        or "_nba_comb" in func_name
    )


def scan_cpp_function_assignments(text: str, is_slow_file: bool) -> tuple[set[str], set[str], set[str]]:
    """
    Walk function bodies tracking `{`/`}` brace depth across a Verilator root .cpp file.
    Returns (nba_lhs, dly_lhs, comb_lhs).
    """
    cleaned = strip_cpp_comments_and_strings(text)
    nba_lhs: set[str] = set()
    dly_lhs: set[str] = set()
    comb_lhs: set[str] = set()

    brace_depth = 0
    cur_func = ""
    cur_in_nba = False
    cur_in_comb = False
    pending_header = ""
    body_lines: list[str] = []

    def flush_body() -> None:
        if not body_lines:
            return
        body_text = "\n".join(body_lines)
        if cur_in_nba:
            for m in ASSIGN_LHS_RE.finditer(body_text):
                nba_lhs.add(m.group(1))
            for m in DLY_STAGING_RE.finditer(body_text):
                dly_lhs.add(m.group(1))
        if cur_in_comb:
            for m in ASSIGN_LHS_RE.finditer(body_text):
                comb_lhs.add(m.group(1))
        body_lines.clear()

    for line in cleaned.splitlines():
        if brace_depth == 0:
            candidate = (pending_header + " " + line).strip() if pending_header else line.strip()
            if "{" in candidate:
                m = FUNC_DEF_RE.match(candidate)
                if m:
                    cur_func = m.group(1)
                    cur_in_nba = (not is_slow_file) and is_nba_function(cur_func)
                    cur_in_comb = is_comb_or_input_function(cur_func)
                else:
                    cur_func = ""
                    cur_in_nba = False
                    cur_in_comb = False
                pending_header = ""
            elif candidate.endswith(";") or not candidate or candidate.startswith("#"):
                pending_header = ""
            else:
                pending_header = candidate

        opens = line.count("{")
        closes = line.count("}")
        next_depth = max(0, brace_depth + opens - closes)

        if (brace_depth > 0 or (brace_depth == 0 and opens > 0)) and (cur_in_nba or cur_in_comb):
            body_lines.append(line)

        brace_depth = next_depth
        if brace_depth == 0:
            flush_body()
            cur_func = ""
            cur_in_nba = False
            cur_in_comb = False

    flush_body()
    return nba_lhs, dly_lhs, comb_lhs


def classify_verilator_signals(
    mdir: str, prefix: str, top_mod: str
) -> tuple[list[tuple[str, str, int, bool]], list[tuple[str, str, int, int]]]:
    root_hdr = os.path.join(mdir, f"{prefix}___024root.h")
    if not os.path.isfile(root_hdr):
        raise FileNotFoundError(f"missing {root_hdr}")

    nba_lhs: set[str] = set()
    dly_lhs: set[str] = set()
    comb_lhs: set[str] = set()

    for cpp_path in sorted(glob.glob(os.path.join(mdir, f"{prefix}___024root*.cpp"))):
        is_slow = "__Slow.cpp" in os.path.basename(cpp_path)
        with open(cpp_path, "r", encoding="utf-8") as fh:
            text = fh.read()
        f_nba, f_dly, f_comb = scan_cpp_function_assignments(text, is_slow)
        nba_lhs.update(f_nba)
        dly_lhs.update(f_dly)
        comb_lhs.update(f_comb)

    primary_inputs: set[str] = set()
    scalars: list[tuple[str, str, int, bool]] = []
    memories: list[tuple[str, str, int, int]] = []
    with open(root_hdr, "r", encoding="utf-8") as fh:
        hdr_lines = fh.readlines()

    for line in hdr_lines:
        mp = PRIMARY_INPUT_RE.match(line)
        if mp:
            pname = mp.group(1)
            primary_inputs.add(pname)
            if top_mod:
                primary_inputs.add(f"{top_mod}__DOT__{pname}")

    for line in hdr_lines:
        ms = SCALAR_RE.match(line)
        if ms:
            _, msb_s, lsb_s, cname = ms.groups()
            if cname.startswith("__V") or cname.startswith("vl"):
                continue
            width = abs(int(msb_s) - int(lsb_s)) + 1
            hpath = decode_verilator_name(cname)
            is_seq = ((cname in nba_lhs) or (cname in dly_lhs)) and (
                cname not in comb_lhs
            ) and (cname not in primary_inputs)
            scalars.append((cname, hpath, width, is_seq))
            continue

        mu = UNPACKED_RE.match(line)
        if mu:
            _, msb_s, lsb_s, depth_s, cname = mu.groups()
            if cname.startswith("__V") or cname.startswith("vl"):
                continue
            width = abs(int(msb_s) - int(lsb_s)) + 1
            depth = int(depth_s)
            hpath = decode_verilator_name(cname)
            memories.append((cname, hpath, depth, width))

    return scalars, memories


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mdir", required=True, help="Verilator output directory")
    ap.add_argument("--prefix", required=True, help="Verilator class prefix (e.g. Vsubsys_top)")
    ap.add_argument("--top-module", default="", help="Optional SV top module name stripped when prefixing dut.name()")
    ap.add_argument("--output", required=True, help="Generated C++ header path")
    args = ap.parse_args()

    top_mod = args.top_module or (args.prefix[1:] if args.prefix.startswith("V") else args.prefix)

    try:
        scalars, memories = classify_verilator_signals(args.mdir, args.prefix, top_mod)
    except FileNotFoundError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    guard = re.sub(r"[^A-Za-z0-9_]", "_", os.path.basename(args.output)).upper() + "_"
    lines = [
        "// Auto-generated by systemc-lp gen_verilator_bind.py -- DO NOT EDIT",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f'#include "{args.prefix}.h"',
        f'#include "{args.prefix}___024root.h"',
        '#include "sysc_lp/bridge/sclp_verilator.h"',
        "",
        "namespace sc_lp {",
        "",
        f"inline void sclp_bind_verilated({args.prefix}& dut) {{",
        "    auto* r = dut.rootp;",
        "    if (!r) return;",
        "    const std::string inst_prefix = dut.name() ? std::string(dut.name()) : std::string();",
        "    auto make_path = [&](const char* rel) -> std::string {",
        '        return inst_prefix.empty() ? std::string(rel) : (inst_prefix + "." + rel);',
        "    };",
    ]
    def rel_path(hpath: str) -> str:
        pfx = top_mod + "."
        return hpath[len(pfx):] if (top_mod and hpath.startswith(pfx)) else hpath

    for cname, hpath, width, is_seq in scalars:
        seq_lit = "true" if is_seq else "false"
        rp = rel_path(hpath)
        lines.append(
            f'    ::sc_lp::sclp_register_verilator_var(make_path("{rp}"), r->{cname}, {width}u, {seq_lit});'
        )
    for cname, hpath, depth, width in memories:
        rp = rel_path(hpath)
        lines.append(
            f'    ::sc_lp::sclp_register_verilator_unpacked(make_path("{rp}"), &r->{cname}[0], {depth}u, {width}u);'
        )
    lines += [
        "}",
        "",
        "} // namespace sc_lp",
        "",
        f"#endif // {guard}",
        "",
    ]

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as out:
        out.write("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
