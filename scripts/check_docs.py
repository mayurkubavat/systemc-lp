#!/usr/bin/env python3
# Licensed under the Apache License, Version 2.0 (the "License");
"""Zero-drift documentation guard for systemc-lp.

Verifies that:
  1. Every UPF Tcl command registered in `sclp_tcl_loader.cpp` is documented in `docs/upf_subset.md`.
  2. Every `SCLP_ID_*` constant and `/Accellera/SystemC-LP/*` report string in `sclp_report_ids.h`
     is documented in `docs/upf_subset.md`.
  3. Every primary CLI flag and `SYSTEMC_LP_*` environment variable parsed in `sclp_simcontext.cpp`
     is documented in `README.md`.
  4. Every `sysc_lp/kernel/*.cpp` translation unit in `src/CMakeLists.txt` is documented in
     `docs/architecture.md`.
  5. Every relative Markdown file link in `README.md` and `docs/*.md` resolves to an existing path.
"""

from pathlib import Path
import re
import sys


def check_upf_commands(repo_root: Path, errors: list[str]) -> None:
    loader_src = (repo_root / "src/sysc_lp/upf/sclp_tcl_loader.cpp").read_text(encoding="utf-8")
    subset_doc = (repo_root / "docs/upf_subset.md").read_text(encoding="utf-8")

    reg_match = re.search(r"register_upf_commands\s*\([^)]*\)\s*\{(.*?)\n\}", loader_src, re.DOTALL)
    if not reg_match:
        errors.append("Could not locate register_upf_commands() in sclp_tcl_loader.cpp")
        return

    registered = sorted(set(re.findall(r'\{"([a-zA-Z0-9_]+)"\s*,\s*cmd_[a-zA-Z0-9_]+\}', reg_match.group(1))))
    if not registered:
        errors.append("Found zero registered Tcl commands in sclp_tcl_loader.cpp")
        return

    for cmd in registered:
        if f"| `{cmd}` |" not in subset_doc:
            errors.append(f"UPF Tcl command `{cmd}` in sclp_tcl_loader.cpp is missing from docs/upf_subset.md table")


def check_report_ids(repo_root: Path, errors: list[str]) -> None:
    hdr = (repo_root / "src/sysc_lp/utils/sclp_report_ids.h").read_text(encoding="utf-8")
    subset_doc = (repo_root / "docs/upf_subset.md").read_text(encoding="utf-8")

    pairs = re.findall(
        r'constexpr\s+const\s+char\*\s+(SCLP_ID_[A-Z0-9_]+)\s*=\s*"([^"]+)"',
        hdr,
    )
    if not pairs:
        errors.append("Found zero SCLP_ID_* definitions in sclp_report_ids.h")
        return

    for const_name, id_str in pairs:
        if f"`{const_name}`" not in subset_doc:
            errors.append(f"Report constant `{const_name}` is missing from docs/upf_subset.md")
        if f"`{id_str}`" not in subset_doc:
            errors.append(f"Report string `{id_str}` is missing from docs/upf_subset.md")


def check_cli_and_env(repo_root: Path, errors: list[str]) -> None:
    sim_src = (repo_root / "src/sysc_lp/kernel/sclp_simcontext.cpp").read_text(encoding="utf-8")
    readme = (repo_root / "README.md").read_text(encoding="utf-8")

    env_vars = sorted(set(re.findall(r'std::getenv\("(SYSTEMC_LP_[A-Z0-9_]+)"\)', sim_src)))
    for env_name in env_vars:
        if f"`{env_name}`" not in readme:
            errors.append(f"Environment variable `{env_name}` in sclp_simcontext.cpp is missing from README.md")

    cli_tokens = sorted(
        set(
            re.findall(
                r'"(--upf=?|\+UPF=|--no-lp|--lp=off|--lp-corrupt=|--lp-seed=|--seed|--lp-ucis=?|--lp-lint=?)"',
                sim_src,
            )
        )
    )
    for flag in cli_tokens:
        bare = flag.rstrip("=")
        if bare not in readme:
            errors.append(f"CLI option `{flag}` in sclp_simcontext.cpp is missing from README.md")


def check_kernel_units(repo_root: Path, errors: list[str]) -> None:
    cmake_src = (repo_root / "src/CMakeLists.txt").read_text(encoding="utf-8")
    arch_doc = (repo_root / "docs/architecture.md").read_text(encoding="utf-8")

    units = sorted(set(re.findall(r"sysc_lp/kernel/(sclp_[a-zA-Z0-9_]+\.cpp)", cmake_src)))
    if not units:
        errors.append("Found zero sysc_lp/kernel/*.cpp sources in src/CMakeLists.txt")
        return

    for unit in units:
        if not (repo_root / "src/sysc_lp/kernel" / unit).is_file():
            errors.append(f"Missing kernel source file src/sysc_lp/kernel/{unit}")
        if f"`{unit}`" not in arch_doc:
            errors.append(f"Kernel unit `{unit}` in src/CMakeLists.txt is missing from docs/architecture.md")


def check_markdown_links(repo_root: Path, errors: list[str]) -> None:
    md_files = [repo_root / "README.md"] + sorted((repo_root / "docs").glob("*.md"))
    link_re = re.compile(r"\[[^\]]+\]\(([^)]+)\)")

    for md_path in md_files:
        text = md_path.read_text(encoding="utf-8")
        # Strip fenced code blocks before scanning links
        stripped = re.sub(r"```.*?```", "", text, flags=re.DOTALL)
        for raw_target in link_re.findall(stripped):
            target = raw_target.strip().split()[0]
            if (
                not target
                or target.startswith("#")
                or target.startswith("http://")
                or target.startswith("https://")
                or target.startswith("mailto:")
            ):
                continue
            rel_part = target.split("#", 1)[0]
            if not rel_part:
                continue
            resolved = (md_path.parent / rel_part).resolve()
            if not resolved.exists():
                errors.append(
                    f"Broken relative Markdown link `{raw_target}` in {md_path.relative_to(repo_root)}"
                )


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    errors: list[str] = []

    check_upf_commands(repo_root, errors)
    check_report_ids(repo_root, errors)
    check_cli_and_env(repo_root, errors)
    check_kernel_units(repo_root, errors)
    check_markdown_links(repo_root, errors)

    if errors:
        for err in errors:
            print(f"[DOC-DRIFT] {err}", file=sys.stderr)
        return 1

    print("[DOC-DRIFT] OK: UPF commands, report IDs, CLI/env flags, kernel units, and Markdown links verified.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
