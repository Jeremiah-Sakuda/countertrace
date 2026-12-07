"""Cone-of-influence reasoning about mutants. Experimental; the gate does not use it.

A mutation changes one output bit of one cell. If that cell is outside the
cone of influence of every design output a property can observe, no input
sequence can make that property distinguish the mutant from the golden, so a
solver run for it can only end in "not killed".

This module holds the pure parts: reading `mutate` lines, matching their cell
names across Yosys versions, and judging mutants against cones computed by the
C++ analyzer in analyzer/. Nothing here runs a tool.
"""

from __future__ import annotations

from dataclasses import dataclass
import re

# Yosys cells that state a property after `read_verilog -formal`.
PROPERTY_TYPES = {"$check", "$assert", "$assume"}


@dataclass(frozen=True)
class Mutation:
    index: int  # 1-based, as in mutant_<index>_props
    cell: str
    port: str
    portbit: int
    sources: tuple[str, ...]


def parse_mutations(text: str) -> list[Mutation]:
    """Lines of the `mutations.ys` the verifier writes. Blank lines do not count."""
    out = []
    for line in (l for l in text.splitlines() if l.strip()):
        tokens = line.split()
        if tokens[0] != "mutate" or "-cell" not in tokens or "-port" not in tokens or "-portbit" not in tokens:
            raise ValueError(f"not a mutate line: {line}")
        value = lambda flag: tokens[tokens.index(flag) + 1]  # noqa: E731
        sources = tuple(tokens[i + 1] for i, token in enumerate(tokens[:-1]) if token == "-src")
        out.append(Mutation(len(out) + 1, value("-cell"), value("-port"), int(value("-portbit")), sources))
    return out


def cell_key(name: str) -> tuple[str, ...]:
    """A cell name reduced to what Yosys versions agree on.

    Automatic names are `$`-separated parts whose order changed between
    releases (`$add$golden.v:38$40` became `$golden.v:38$add$40`), and names
    made inside Yosys embed a line number of its own source
    (`$auto$proc_memwr.cc:45:proc_memwr$102`). The parts themselves, including
    the unique counter, are stable, so the sorted parts identify the cell.
    """
    parts = [re.sub(r"\.cc:\d+:", ".cc:", part) for part in name.split("$") if part]
    return tuple(sorted(parts))


def match_cells(mutations: list[Mutation], netlist_cells: dict) -> dict[int, str | None]:
    """Each mutation's cell in a netlist elaborated the same way, or None.

    `netlist_cells` is the `cells` object of a Yosys JSON module. A match must
    be unique by key and, where the cell records a source location, that
    location must be one the mutation names. Anything else stays unmatched and
    is never judged.
    """
    by_key: dict[tuple[str, ...], list[str]] = {}
    for name in netlist_cells:
        by_key.setdefault(cell_key(name), []).append(name)
    out: dict[int, str | None] = {}
    for mutation in mutations:
        names = by_key.get(cell_key(mutation.cell), [])
        match = names[0] if len(names) == 1 else None
        if match is not None:
            recorded = str(netlist_cells[match].get("attributes", {}).get("src", ""))
            locations = [s for s in recorded.split("|") if s]
            if locations and mutation.sources and not set(locations) & set(mutation.sources):
                match = None
        out[mutation.index] = match
    return out


def property_cells(netlist_cells: dict) -> dict[str, str]:
    """Assertions and assumptions of a flattened checker netlist: cell name -> "assert" or "assume"."""
    out = {}
    for name, cell in netlist_cells.items():
        kind = cell.get("type")
        if kind not in PROPERTY_TYPES:
            continue
        flavor = cell.get("parameters", {}).get("FLAVOR", kind.lstrip("$")).strip()
        if flavor in ("assert", "assume"):
            out[name] = flavor
    return out


def outcome(props_status: str | None, equiv_status: str | None) -> str:
    """The gate's reading of one mutant's two solver runs (see gate.classify_mutants)."""
    if props_status in (None, "ERROR") or equiv_status in (None, "ERROR"):
        return "unresolved"
    if props_status == "FAIL" and equiv_status == "FAIL":
        return "killed"
    if props_status == "PASS" and equiv_status == "PASS":
        return "equivalent"
    if props_status == "PASS" and equiv_status == "FAIL":
        return "survived"
    return "unresolved"


def judge(mutations: list[Mutation], cells: dict[int, str | None], reachable: set[str],
          per_property: dict[str, set[str]], outcomes: dict[int, str], failed: dict[int, list[str]]) -> dict:
    """Compare cone predictions with recorded solver outcomes.

    `reachable` is the cone of every observed output; `per_property` maps a
    property id to the cone of the outputs that property observes. A
    contradiction is a recorded kill the cones say is impossible; any
    contradiction means the prediction is unsound and must not be used.
    """
    rows, contradictions = [], []
    kill_checks = 0
    asserts = [prop for prop in per_property if not prop.startswith("(")]
    sole_observer = {prop: 0 for prop in asserts}
    for mutation in mutations:
        cell = cells.get(mutation.index)
        result = outcomes.get(mutation.index, "unresolved")
        outside = cell is not None and cell not in reachable
        if outside and result == "killed":
            contradictions.append(f"mutant {mutation.index} was killed but its cell is outside every observed cone")
        for prop in failed.get(mutation.index, []):
            if cell is not None and prop in per_property:
                kill_checks += 1
                if cell not in per_property[prop]:
                    contradictions.append(f"mutant {mutation.index} failed {prop}, whose cone does not contain its cell")
        watchers = [prop for prop in asserts if cell is not None and cell in per_property[prop]]
        if len(watchers) == 1:
            sole_observer[watchers[0]] += 1
        rows.append({"mutant": mutation.index, "cell": mutation.cell, "matched": cell is not None,
                     "outside_every_cone": outside, "outcome": result})
    predicted = [r for r in rows if r["outside_every_cone"]]
    count = lambda items, result: sum(1 for r in items if r["outcome"] == result)  # noqa: E731
    return {
        "mutants": len(rows),
        "matched": sum(1 for r in rows if r["matched"]),
        "killed": count(rows, "killed"),
        "survived": count(rows, "survived"),
        "equivalent": count(rows, "equivalent"),
        "unresolved": count(rows, "unresolved"),
        "predicted_unkillable": len(predicted),
        "predicted_and_survived": count(predicted, "survived"),
        "predicted_and_equivalent": count(predicted, "equivalent"),
        "predicted_and_unresolved": count(predicted, "unresolved"),
        # Recorded (mutant, failed property) pairs that were checked against that property's cone.
        "kill_checks": kill_checks,
        # Mutants only one property can see: dropping that property would leave them unkillable.
        "sole_observer": sole_observer,
        "contradictions": contradictions,
        "rows": rows,
    }
