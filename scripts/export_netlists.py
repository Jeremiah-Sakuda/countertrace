"""Export designs as Yosys JSON netlists for the C++ analyzer in analyzer/.

Writes one netlist per catalog module (its golden reference at the first
parameter setting) and one per deliberately bad design in analyzer/designs/
into analyzer/tests/data/. With --picorv32 it also fetches PicoRV32 at a
pinned commit and writes word-level and gate-level netlists for benchmarking
into analyzer/build/picorv32/ (not committed).

Needs Yosys: the `yosys` on PATH, the one named by $YOSYS, or the
`yowasp-yosys` package. This script elaborates trusted fixture RTL only.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "src"))

from countertrace.checks.modules import catalog  # noqa: E402

DATA = ROOT / "analyzer" / "tests" / "data"
DESIGNS = ROOT / "analyzer" / "designs"
BENCH = ROOT / "analyzer" / "build" / "picorv32"

# The elaboration the mutant stage uses (verifier/worker.py), so cell names line up.
WORD_LEVEL = "proc; opt_clean; flatten"
GATE_LEVEL = "synth -flatten; opt_clean"

PICORV32_COMMIT = "ef203c2b0a3fb793280f5114941416c425c5b461"
PICORV32_URL = f"https://raw.githubusercontent.com/YosysHQ/picorv32/{PICORV32_COMMIT}/picorv32.v"
PICORV32_SHA256 = "0836050971b3c6cdd28ac3b1e5719a67fb645161912bef1e472e63995ceb0622"


def find_yosys() -> str:
    for candidate in (os.environ.get("YOSYS"), "yosys", "yowasp-yosys"):
        if candidate and shutil.which(candidate):
            return shutil.which(candidate)
    local = Path(sys.executable).parent / ("yowasp-yosys.exe" if os.name == "nt" else "yowasp-yosys")
    if local.exists():
        return str(local)
    raise SystemExit("Yosys not found. Install it, set YOSYS, or `pip install yowasp-yosys`.")


def export(yosys: str, source: Path, top: str, params: dict[str, int], passes: str, out: Path) -> None:
    """Paths are passed relative to the repository root so the WebAssembly build can see them."""
    out.parent.mkdir(parents=True, exist_ok=True)
    chparam = "".join(f" -chparam {key} {value}" for key, value in params.items())
    script = (f"read_verilog -sv {source.relative_to(ROOT).as_posix()}; hierarchy -top {top}{chparam}; "
              f"{passes}; write_json {out.relative_to(ROOT).as_posix()}")
    done = subprocess.run([yosys, "-q", "-p", script], cwd=ROOT, capture_output=True, text=True)
    if done.returncode != 0 or not out.is_file():
        raise SystemExit(f"Yosys failed on {source.name}:\n{done.stdout}{done.stderr}")
    out.write_bytes(out.read_bytes().replace(b"\r\n", b"\n"))
    print(f"wrote {out.relative_to(ROOT).as_posix()}")


def fetch_picorv32() -> Path:
    target = BENCH / "picorv32.v"
    if not target.is_file():
        BENCH.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(PICORV32_URL, timeout=60) as response:
            target.write_bytes(response.read())
    digest = hashlib.sha256(target.read_bytes()).hexdigest()
    if digest != PICORV32_SHA256:
        target.unlink()
        raise SystemExit(f"picorv32.v has SHA-256 {digest}, expected {PICORV32_SHA256}")
    return target


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--picorv32", action="store_true", help="also fetch PicoRV32 and export benchmark netlists")
    parser.add_argument("--skip-fixtures", action="store_true", help="do not rewrite analyzer/tests/data")
    args = parser.parse_args()
    yosys = find_yosys()
    if not args.skip_fixtures:
        for module in catalog():
            export(yosys, module.golden_path, module.top, module.primary, WORD_LEVEL, DATA / f"{module.id}.json")
        for design in sorted(DESIGNS.glob("*.v")):
            export(yosys, design, design.stem, {}, WORD_LEVEL, DATA / f"{design.stem}.json")
    if args.picorv32:
        source = fetch_picorv32()
        export(yosys, source, "picorv32", {}, WORD_LEVEL, BENCH / "picorv32_word.json")
        export(yosys, source, "picorv32", {}, GATE_LEVEL, BENCH / "picorv32_gates.json")


if __name__ == "__main__":
    main()
