// Structural analyses over a Netlist. All of them are linear in nodes plus
// edges and use explicit stacks, so they are safe on large designs.
#pragma once

#include <cstddef>
#include <vector>

#include "ctnet/netlist.hpp"

namespace ctnet {

// Strongly connected components of the combinational subgraph that contain a
// cycle: more than one node, or one node that feeds itself. Found with
// Tarjan's algorithm. Each loop lists its nodes in ascending order.
[[nodiscard]] std::vector<std::vector<NodeId>> find_combinational_loops(const Netlist& netlist);

// Nodes in an order where every combinational driver precedes its readers
// (Kahn's algorithm). Nodes on or downstream of a combinational loop cannot be
// ordered and are left out, so the result is shorter than the netlist then.
[[nodiscard]] std::vector<NodeId> topological_order(const Netlist& netlist);

// The longest path of one kind. `depth` counts the combinational cells between
// the start point and the end point; -1 means there is no such path.
struct LongestPath {
    int depth = -1;
    std::vector<NodeId> nodes;  // start point, combinational cells, end point
};

struct DepthReport {
    bool acyclic = true;        // false when loops kept some nodes unordered
    std::size_t unordered = 0;  // nodes left out of the levelization
    LongestPath reg_to_reg;
    LongestPath in_to_reg;
    LongestPath reg_to_out;
    LongestPath in_to_out;

    [[nodiscard]] const LongestPath& worst() const;
};

// Longest combinational paths, by dynamic programming over the topological
// order. Registers and memories are start and end points, as are ports. The
// unit is one cell, so the number depends on how far Yosys has lowered the
// design: word-level after `proc`, gate-level after `synth` or `abc`.
[[nodiscard]] DepthReport logic_depth(const Netlist& netlist);

// Every node that can affect one of `roots`: a reverse traversal from them.
// With `through_state` false the traversal stops at registers and memories,
// giving the single-cycle cone; with true it gives the full sequential cone.
// The result is sorted and includes the roots.
[[nodiscard]] std::vector<NodeId> cone_of_influence(const Netlist& netlist, const std::vector<NodeId>& roots,
                                                    bool through_state = true);

}  // namespace ctnet
