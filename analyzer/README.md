# ct-netlist: a netlist analyzer in C++17

`ct-netlist` reads a design that Yosys has exported with `write_json` and answers three structural questions about it:

- **Combinational loops.** Strongly connected components of the combinational subgraph, found with Tarjan's algorithm.
- **Logic depth.** The longest combinational path between registers (and from inputs, and to outputs), by dynamic programming over a topological order. It is a rough stand-in for the critical path.
- **Cone of influence.** Every cell that can affect a given signal or cell, by reverse traversal. With `--comb-only` it stops at registers and gives the single-cycle cone.

It does not parse Verilog. Yosys does that; this tool starts from the netlist.

## What has been checked, and what has not

Checked on December 4, 2026, on Windows 11 with Clang 23.1.6 and Yosys 0.71:

- All nine fixture netlists analyze as expected: the seven golden modules of the Countertrace catalog are loop-free with depths 3 to 16, `bad_loop` is reported as one loop of two cells, and `bad_deep_path` is reported at depth 48 and fails `--max-depth 16`.
- Loop results equal Yosys's own `scc` pass on six designs, and depth equals `ltp -noff` on the five loop-free ones, including both PicoRV32 netlists (depth 16 at word level, 66 at gate level, no loops).
- The sources build without warnings under `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror`, and `clang-tidy` with [.clang-tidy](.clang-tidy) reports nothing.

Checked in GitHub Actions on December 6, 2026 ([run 47727135330](https://github.com/Jeremiah-Sakuda/countertrace/actions/runs/47727135330), commit `8486a3a`, Ubuntu): all 85 tests pass under AddressSanitizer and UndefinedBehaviorSanitizer with Clang 21.1.8, and again in the optimized build with GCC 15.2.0; `clang-tidy` reports nothing; the cone experiment below reproduces. These tests cannot run on the Windows development machine, where Smart App Control blocks the unsigned test binary and the sanitizer build, so CI is the only place they have run.

## Build and test

Needs CMake 3.25 or newer, Ninja, and a C++17 compiler. GoogleTest v1.17.0 is fetched at configure time, pinned by commit.

```sh
cd analyzer
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan    && cmake --build --preset asan    && ctest --preset asan     # ASan + UBSan, Clang
cmake --preset tidy    && cmake --build --preset tidy                               # clang-tidy, warnings are errors
```

The binary is `build/<preset>/ct-netlist`.

## Use

```sh
# Export a design. Flatten first: the analyzer works on one module.
yosys -p "read_verilog -sv design.v; hierarchy -top top; proc; opt_clean; flatten; write_json design.json"

ct-netlist report design.json                  # size, loops, depth
ct-netlist report design.json --max-depth 20   # exit 1 if any path is deeper
ct-netlist cone design.json --signal full --signal 'count[2]'
ct-netlist cone design.json --cell p_full_flag --json
ct-netlist bench design.json
```

Exit status is 0 for a clean design, 1 when a loop is found or the depth limit is exceeded, and 2 for bad input. `--json` gives the same information for scripts.

On the FIFO golden reference:

```text
design fifo (tests/data/sync_fifo.json)
  35 cells (4 flops, 2 memory cells), 5 inputs, 3 outputs, 73 edges
  combinational loops: none
  logic depth in cells: reg->reg 5, in->reg 4, reg->out 1, in->out none
```

## How it works

**Graph.** Nodes are cells plus one node per top-level port. Yosys numbers every net bit, so the loader records which node drives each bit and turns every cell input into an edge from that driver. Names are hashed once while loading; after that everything is an integer index. Edges are stored in compressed sparse row form, forward and reverse, so a traversal walks contiguous arrays. Parallel bits between the same two cells collapse into one edge.

**Edge kinds.** Each edge is combinational, sampled, or clock. An edge into a flip-flop's data pin is sampled; into its clock pin, clock; into an ordinary cell, combinational. Loops and depth follow combinational edges only. The cone follows all of them unless `--comb-only` is given.

**Memories.** After `proc`, a memory is separate read-port and write-port cells joined only by a shared `MEMID`. The loader adds a sampled edge from each write port to each read port of the same memory, so a cone crosses the stored data. An asynchronous read port passes its address through combinationally; a clocked one samples it.

**Loops.** Tarjan's algorithm with an explicit stack, so a 200,000-cell chain cannot overflow the call stack. A component is a loop when it has more than one node or a node that feeds itself.

**Depth.** Kahn's algorithm orders the combinational subgraph; one pass over that order computes the longest distance from any register, and a second from any input. A path ends wherever a value is sampled. Nodes on or after a loop cannot be ordered; they are counted and reported, and the depth is then a lower bound.

## Limits

- **Depth is in cells, not time.** A 32-bit adder and an inverter each count as one. Run Yosys `synth` first for a count in gates, which is closer to delay. There is no wire or cell delay model.
- **Cell granularity.** A word-level cell is one node. A design that feeds one bit of a wide cell back into another bit of the same cell is reported as a loop although no bit depends on itself. None of the designs here do this; a gate-level netlist avoids it.
- **Latches are treated as registers**, so a loop through a transparent latch is not reported.
- **One module.** Unflattened instances are treated as opaque combinational cells, with a warning.

## Designs

`tests/data/` holds the netlists the tests read. [scripts/export_netlists.py](../scripts/export_netlists.py) regenerates them from the catalog's golden references and from the two deliberately bad designs in [designs/](designs/). Yosys 0.71 (`yowasp-yosys` 0.71.0.0.post1285) wrote the committed files.

| Design | Cells | Flops | reg→reg depth | Loops |
| --- | ---: | ---: | ---: | ---: |
| debouncer | 15 | 3 | 4 | 0 |
| rr_arbiter | 41 | 2 | 16 | 0 |
| sat_counter | 17 | 1 | 7 | 0 |
| seq_detector | 12 | 3 | 3 | 0 |
| skid_buffer | 26 | 4 | 6 | 0 |
| sync_fifo | 35 | 4 | 5 | 0 |
| uart_tx | 34 | 5 | 6 | 0 |
| bad_loop | 3 | 1 | not ordered | **1** (2 cells) |
| bad_deep_path | 50 | 2 | **48** | 0 |

## Benchmark: PicoRV32

[PicoRV32](https://github.com/YosysHQ/picorv32) at commit `ef203c2`, exported by `python scripts/export_netlists.py --picorv32` (the source is downloaded and checked against a pinned SHA-256; it is not stored in this repository). Median of 30 runs of `ct-netlist bench`, Release build, on an Intel Core i7-10750H:

| Netlist | Cells | Edges | Loops + depth + cone | Parse and build graph | End to end |
| --- | ---: | ---: | ---: | ---: | ---: |
| Gate level (`synth -flatten`) | 9,442 | 22,229 | 2.3 ms | 53.7 ms | 55.9 ms |
| Word level (`proc; opt_clean; flatten`) | 879 | 1,944 | 0.16 ms | 11.9 ms | 12.1 ms |

Reading the 5 MB JSON file dominates. Both netlists are loop-free; the deepest register-to-register path is 66 gates, or 16 word-level cells. The same benchmark on a GitHub Actions Ubuntu runner (GCC 15.2.0, run 47727135330) gave 0.83 ms for the three analyses and 20.6 ms end to end at gate level.

## Experiment: predicting mutants the checks cannot kill

Countertrace scores a set of properties by mutating the golden design and asking a solver whether the properties catch each mutant. A mutation changes one cell's output. If that cell is outside the cone of influence of every design output the properties read, no property can ever tell the mutant from the original, and the solver run is wasted.

[scripts/cone_prune_experiment.py](../scripts/cone_prune_experiment.py) tests that prediction against the eight mutant runs recorded under `recorded/`. For each it rebuilds the netlists with Yosys, uses `ct-netlist cone --cell <assertion>` on the flattened checker to find which outputs each assertion observes, takes the cone of those outputs in the design, and compares with the solver's recorded verdicts. The result is in [experiments/cone-pruning.json](experiments/cone-pruning.json):

| | |
| --- | ---: |
| Recorded mutants | 320 |
| Matched to a netlist cell | 320 |
| Killed / equivalent / survived | 298 / 22 / 0 |
| Recorded (mutant, failed assertion) pairs consistent with that assertion's cone | 320 of 320 |
| Mutants predicted unkillable | **0** |
| Contradictions (predicted unkillable but killed) | 0 |

So the prediction never contradicted the solver, and it would also have saved nothing: every recorded property set reads every output, and every cell of these small designs reaches some output. On this evidence the pruning is sound but not useful as a solver shortcut for the current catalog.

The per-assertion cones say more. In the recorded FIFO runs, 21 of 40 mutants sit in logic that only the read-data assertion can see, against 2 and 3 for the two flag assertions. A property set without the data assertion would leave those 21 unkillable, and the analyzer can say so, and name the cells, before any solver runs. That use is feedback to the check writer and has not been built or evaluated.

Nothing in the gate uses this. Wiring it in would mean building the analyzer into the verifier image and calling it from `verifier/worker.py`, which has not been done.
