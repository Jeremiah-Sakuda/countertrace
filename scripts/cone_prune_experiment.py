"""Experiment: can cone of influence predict mutants the properties cannot kill?

For every recorded mutant run under recorded/, this script
  1. elaborates the recorded golden the way the verifier's mutant stage does,
  2. elaborates the recorded checker around it and asks the C++ analyzer which
     design outputs each assertion can observe,
  3. asks the analyzer for the cone of influence of those outputs, and
  4. compares "mutated cell is outside every cone" with what the solver
     actually recorded for that mutant.

A mutant the solver killed must never be predicted unkillable. Any such
contradiction makes the script exit non-zero. It reads recorded evidence and
trusted fixture RTL only, calls no model, and changes nothing the gate uses.

Needs Yosys (see scripts/export_netlists.py) and a built analyzer:
    cmake --preset release -S analyzer && cmake --build --preset release
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "src"))
sys.path.insert(0, str(ROOT / "scripts"))

from countertrace.checks import cone  # noqa: E402
from countertrace.checks.gate import failed_properties  # noqa: E402
from export_netlists import find_yosys  # noqa: E402

WORK = ROOT / "analyzer" / "build" / "cone-experiment"
REPORT = ROOT / "analyzer" / "experiments" / "cone-pruning.json"
CHECKER_TOP = "ct_props_top"


def find_analyzer(explicit: str | None) -> str:
    suffix = ".exe" if os.name == "nt" else ""
    candidates = [explicit, os.environ.get("CT_NETLIST"), shutil.which("ct-netlist"),
                  str(ROOT / "analyzer" / "build" / "release" / f"ct-netlist{suffix}")]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    raise SystemExit("ct-netlist not found. Build analyzer/ or pass --analyzer.")


def run_yosys(yosys: str, cwd: Path, script: str) -> None:
    done = subprocess.run([yosys, "-q", "-p", script], cwd=cwd, capture_output=True, text=True)
    if done.returncode != 0:
        raise SystemExit(f"Yosys failed in {cwd}:\n{done.stdout}{done.stderr}")


def cone_query(analyzer: str, netlist: Path, *, signals: list[str] = (), cells: list[str] = (), comb_only: bool = False) -> dict:
    command = [analyzer, "cone", str(netlist), "--json"]
    for signal in signals:
        command += ["--signal", signal]
    for cell in cells:
        command += ["--cell", cell]
    if comb_only:
        command.append("--comb-only")
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode != 0:
        raise SystemExit(f"ct-netlist failed: {done.stderr}")
    return json.loads(done.stdout)


def status(out: Path, name: str) -> str | None:
    path = out / name / "status"
    return path.read_text().split()[0] if path.is_file() and path.read_text().split() else None


def analyze(mutations_file: Path, yosys: str, analyzer: str) -> dict:
    stage = mutations_file.parents[2]  # .../mutants
    job = json.loads((stage / "job" / "job.json").read_text())
    top, params = job["top"], job["configs"][0]["params"]
    label = stage.relative_to(ROOT / "recorded").as_posix()
    work = WORK / label.replace("/", "__")
    work.mkdir(parents=True, exist_ok=True)
    for name in ("golden.v", "props.sv"):
        shutil.copy(stage / "job" / name, work / name)
    chparam = " ".join(f"-chparam {key} {value}" for key, value in params.items())

    # The design alone, elaborated as verifier/worker.py does before `mutate`.
    run_yosys(yosys, work, f"read_verilog -sv golden.v; hierarchy -top {top} {chparam}; proc; opt_clean; write_json design.json")
    # The checker with the design inside it, flattened so cones cross the boundary.
    run_yosys(yosys, work, f"read_verilog -formal -sv -DCT_DUT={top} golden.v props.sv; "
                           f"hierarchy -top {CHECKER_TOP} {chparam}; proc; opt_clean; flatten; write_json checker.json")
    design = json.loads((work / "design.json").read_text())["modules"][top]
    checker = json.loads((work / "checker.json").read_text())["modules"][CHECKER_TOP]
    outputs = [name for name, port in design["ports"].items() if port["direction"] == "output"]

    # An output is observed by a property when a cell driving it is in the property's cone.
    drivers = {o: set(cone_query(analyzer, work / "checker.json", signals=[o], comb_only=True)["roots"]) for o in outputs}
    observed: dict[str, list[str]] = {}
    for name, flavor in cone.property_cells(checker["cells"]).items():
        reach = set(cone_query(analyzer, work / "checker.json", cells=[name])["cells"])
        key = name[2:] if flavor == "assert" and name.startswith("p_") else f"({flavor}) {name}"
        observed[key] = [o for o in outputs if drivers[o] & reach]

    def design_cone(signals: list[str]) -> set[str]:
        return set(cone_query(analyzer, work / "design.json", signals=signals)["cells"]) if signals else set()

    per_property = {key: design_cone(signals) for key, signals in observed.items()}
    every_observed = sorted({o for signals in observed.values() for o in signals})
    reachable = design_cone(every_observed)

    mutations = cone.parse_mutations(mutations_file.read_text())
    cells = cone.match_cells(mutations, design["cells"])
    out = stage / "out"
    outcomes, failed = {}, {}
    for mutation in mutations:
        props_status = status(out, f"mutant_{mutation.index}_props")
        outcomes[mutation.index] = cone.outcome(props_status, status(out, f"mutant_{mutation.index}_equiv"))
        log = out / f"mutant_{mutation.index}_props" / "logfile.txt"
        if props_status == "FAIL" and log.is_file():
            failed[mutation.index] = failed_properties(log.read_text(errors="replace"))
    verdict = cone.judge(mutations, cells, reachable, per_property, outcomes, failed)
    return {"run": label, "top": top, "params": params, "design_cells": len(design["cells"]),
            "observed_outputs": observed, "unobserved_outputs": [o for o in outputs if o not in every_observed],
            "cells_in_observed_cone": len(reachable), **verdict}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--analyzer", help="path to ct-netlist (default: $CT_NETLIST, PATH, analyzer/build/release)")
    parser.add_argument("--no-write", action="store_true", help=f"do not rewrite {REPORT.relative_to(ROOT).as_posix()}")
    args = parser.parse_args()
    yosys, analyzer = find_yosys(), find_analyzer(args.analyzer)
    runs = [analyze(path, yosys, analyzer) for path in sorted((ROOT / "recorded").glob("**/mutants/out/mutants/mutations.ys"))]
    if not runs:
        raise SystemExit("no recorded mutant runs found")

    total = lambda key: sum(run[key] for run in runs)  # noqa: E731
    summary = {key: total(key) for key in ("mutants", "matched", "killed", "survived", "equivalent", "unresolved",
                                           "predicted_unkillable", "predicted_and_survived", "predicted_and_equivalent",
                                           "predicted_and_unresolved", "kill_checks")}
    summary["contradictions"] = sum(len(run["contradictions"]) for run in runs)
    summary["solver_runs_recorded"] = 2 * summary["mutants"]
    summary["solver_runs_avoidable"] = summary["predicted_unkillable"]
    version = subprocess.run([yosys, "-V"], capture_output=True, text=True).stdout.strip().splitlines()[-1]
    report = {"schema": "countertrace-cone-pruning-experiment/1",
              "note": "Offline comparison against recorded solver outcomes. The gate does not use this prediction.",
              "yosys": version, "summary": summary, "runs": runs}
    if not args.no_write:
        REPORT.parent.mkdir(parents=True, exist_ok=True)
        REPORT.write_text(json.dumps(report, indent=2) + "\n", newline="\n")

    print(f"{'run':<62} {'mut':>4} {'kill':>5} {'surv':>5} {'equiv':>5} {'pred':>5} {'contra':>6}")
    for run in runs:
        print(f"{run['run']:<62} {run['mutants']:>4} {run['killed']:>5} {run['survived']:>5} {run['equivalent']:>5} "
              f"{run['predicted_unkillable']:>5} {len(run['contradictions']):>6}")
    print(json.dumps(summary, indent=2))
    for run in runs:
        for line in run["contradictions"]:
            print(f"CONTRADICTION in {run['run']}: {line}")
    if summary["contradictions"]:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
