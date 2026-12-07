#include "ctnet/analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <utility>

namespace ctnet {

namespace {

constexpr std::uint32_t kUnvisited = std::numeric_limits<std::uint32_t>::max();

bool is_state(NodeKind kind) {
    return kind == NodeKind::Flop || kind == NodeKind::Memory;
}

// Longest combinational distance from a set of start points to every node.
struct Levels {
    std::vector<std::int32_t> level;  // -1: not reachable from a start point
    std::vector<NodeId> pred;         // previous node on a longest path
};

template <typename IsStart>
Levels levelize(const Netlist& netlist, const std::vector<NodeId>& order, IsStart is_start) {
    Levels out;
    out.level.assign(netlist.size(), -1);
    out.pred.assign(netlist.size(), kNoNode);
    for (const NodeId node : order) {
        std::int32_t best = is_start(netlist.kind[node]) ? 0 : -1;
        NodeId best_pred = kNoNode;
        for (std::uint32_t e = netlist.fanin.begin(node); e < netlist.fanin.end(node); ++e) {
            const NodeId driver = netlist.fanin.node[e];
            if (netlist.fanin.is_comb(e) && out.level[driver] >= 0 && out.level[driver] + 1 > best) {
                best = out.level[driver] + 1;
                best_pred = driver;
            }
        }
        out.level[node] = best;
        out.pred[node] = best_pred;
    }
    return out;
}

// Keeps the deepest path that ends by being sampled at `end` from `last`.
void offer(LongestPath& best, const Levels& levels, NodeId last, NodeId end) {
    if (levels.level[last] < 0 || levels.level[last] <= best.depth) {
        return;
    }
    best.depth = levels.level[last];
    best.nodes.clear();
    best.nodes.push_back(end);
    for (NodeId node = last; node != kNoNode; node = levels.pred[node]) {
        best.nodes.push_back(node);
    }
    std::reverse(best.nodes.begin(), best.nodes.end());
}

}  // namespace

std::vector<std::vector<NodeId>> find_combinational_loops(const Netlist& netlist) {
    const std::size_t nodes = netlist.size();
    const Adjacency& out = netlist.fanout;
    std::vector<std::uint32_t> index(nodes, kUnvisited);
    std::vector<std::uint32_t> low(nodes, 0);
    std::vector<std::uint8_t> on_stack(nodes, 0);
    std::vector<NodeId> component_stack;
    // The recursion of the textbook algorithm, kept on the heap: each frame is
    // a node and the next outgoing edge to look at.
    std::vector<std::pair<NodeId, std::uint32_t>> frames;
    std::vector<std::vector<NodeId>> loops;
    std::uint32_t counter = 0;

    for (NodeId root = 0; root < nodes; ++root) {
        if (index[root] != kUnvisited) {
            continue;
        }
        frames.emplace_back(root, out.begin(root));
        index[root] = low[root] = counter++;
        component_stack.push_back(root);
        on_stack[root] = 1;

        while (!frames.empty()) {
            const NodeId node = frames.back().first;
            std::uint32_t& edge = frames.back().second;
            bool descended = false;
            while (edge < out.end(node)) {
                const std::uint32_t e = edge++;
                if (!out.is_comb(e)) {
                    continue;
                }
                const NodeId next = out.node[e];
                if (index[next] == kUnvisited) {
                    index[next] = low[next] = counter++;
                    component_stack.push_back(next);
                    on_stack[next] = 1;
                    frames.emplace_back(next, out.begin(next));  // invalidates `edge`
                    descended = true;
                    break;
                }
                if (on_stack[next] != 0) {
                    low[node] = std::min(low[node], index[next]);
                }
            }
            if (descended) {
                continue;
            }
            frames.pop_back();
            if (!frames.empty()) {
                const NodeId parent = frames.back().first;
                low[parent] = std::min(low[parent], low[node]);
            }
            if (low[node] != index[node]) {
                continue;
            }
            std::vector<NodeId> component;
            NodeId member = kNoNode;
            do {
                member = component_stack.back();
                component_stack.pop_back();
                on_stack[member] = 0;
                component.push_back(member);
            } while (member != node);
            bool cyclic = component.size() > 1;
            for (std::uint32_t e = out.begin(node); !cyclic && e < out.end(node); ++e) {
                cyclic = out.is_comb(e) && out.node[e] == node;
            }
            if (cyclic) {
                std::sort(component.begin(), component.end());
                loops.push_back(std::move(component));
            }
        }
    }
    std::sort(loops.begin(), loops.end());
    return loops;
}

std::vector<NodeId> topological_order(const Netlist& netlist) {
    const std::size_t nodes = netlist.size();
    std::vector<std::uint32_t> pending(nodes, 0);
    for (NodeId node = 0; node < nodes; ++node) {
        for (std::uint32_t e = netlist.fanin.begin(node); e < netlist.fanin.end(node); ++e) {
            pending[node] += netlist.fanin.is_comb(e) ? 1U : 0U;
        }
    }
    std::vector<NodeId> order;
    order.reserve(nodes);
    for (NodeId node = 0; node < nodes; ++node) {
        if (pending[node] == 0) {
            order.push_back(node);
        }
    }
    // `order` doubles as the work queue.
    for (std::size_t head = 0; head < order.size(); ++head) {
        const NodeId node = order[head];
        for (std::uint32_t e = netlist.fanout.begin(node); e < netlist.fanout.end(node); ++e) {
            if (netlist.fanout.is_comb(e) && --pending[netlist.fanout.node[e]] == 0) {
                order.push_back(netlist.fanout.node[e]);
            }
        }
    }
    return order;
}

const LongestPath& DepthReport::worst() const {
    const LongestPath* best = &reg_to_reg;
    for (const LongestPath* other : {&in_to_reg, &reg_to_out, &in_to_out}) {
        if (other->depth > best->depth) {
            best = other;
        }
    }
    return *best;
}

DepthReport logic_depth(const Netlist& netlist) {
    const std::vector<NodeId> order = topological_order(netlist);
    const Levels from_state = levelize(netlist, order, is_state);
    const Levels from_input = levelize(netlist, order, [](NodeKind kind) { return kind == NodeKind::Input; });

    DepthReport report;
    report.unordered = netlist.size() - order.size();
    report.acyclic = report.unordered == 0;
    // A path ends wherever a value is sampled. Clock edges are not data paths.
    for (NodeId end = 0; end < netlist.size(); ++end) {
        const bool to_output = netlist.kind[end] == NodeKind::Output;
        for (std::uint32_t e = netlist.fanin.begin(end); e < netlist.fanin.end(end); ++e) {
            if (netlist.fanin.kind[e] != EdgeKind::Sampled) {
                continue;
            }
            const NodeId last = netlist.fanin.node[e];
            offer(to_output ? report.reg_to_out : report.reg_to_reg, from_state, last, end);
            offer(to_output ? report.in_to_out : report.in_to_reg, from_input, last, end);
        }
    }
    return report;
}

std::vector<NodeId> cone_of_influence(const Netlist& netlist, const std::vector<NodeId>& roots, bool through_state) {
    std::vector<std::uint8_t> seen(netlist.size(), 0);
    std::vector<NodeId> cone;
    for (const NodeId root : roots) {
        if (root < netlist.size() && seen[root] == 0) {
            seen[root] = 1;
            cone.push_back(root);
        }
    }
    for (std::size_t head = 0; head < cone.size(); ++head) {
        const NodeId node = cone[head];
        for (std::uint32_t e = netlist.fanin.begin(node); e < netlist.fanin.end(node); ++e) {
            const NodeId driver = netlist.fanin.node[e];
            if ((through_state || netlist.fanin.is_comb(e)) && seen[driver] == 0) {
                seen[driver] = 1;
                cone.push_back(driver);
            }
        }
    }
    std::sort(cone.begin(), cone.end());
    return cone;
}

}  // namespace ctnet
