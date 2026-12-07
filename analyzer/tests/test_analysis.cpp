#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ctnet/analysis.hpp"
#include "ctnet/netlist.hpp"
#include "mini.hpp"

using ctnet::Netlist;
using ctnet::NodeId;
using ctnet::test::Mini;
using ctnet::test::names;
using ctnet::test::node;

namespace {

using Strings = std::vector<std::string>;

std::vector<Strings> loop_names(const Netlist& netlist) {
    std::vector<Strings> out;
    for (const std::vector<NodeId>& loop : ctnet::find_combinational_loops(netlist)) {
        Strings loop_names_sorted = names(netlist, loop);
        std::sort(loop_names_sorted.begin(), loop_names_sorted.end());
        out.push_back(std::move(loop_names_sorted));
    }
    std::sort(out.begin(), out.end());
    return out;
}

Strings cone_names(const Netlist& netlist, const std::string& signal, bool through_state = true) {
    Strings out;
    for (const NodeId id : ctnet::cone_of_influence(netlist, ctnet::resolve_signal(netlist, signal), through_state)) {
        if (id < netlist.cell_count) {
            out.push_back(netlist.name[id]);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// A random circuit: cell i drives bit 10 + i and reads the listed cells.
struct Random {
    int cells = 0;
    std::vector<bool> flop;
    std::vector<std::pair<int, int>> edges;  // from -> to

    [[nodiscard]] Netlist build() const {
        Mini mini;
        mini.input("clk", {2});
        for (int to = 0; to < cells; ++to) {
            std::vector<int> bits;
            for (const auto& [from, sink] : edges) {
                if (sink == to) {
                    bits.push_back(10 + from);
                }
            }
            const auto index = static_cast<std::size_t>(to);
            if (flop[index]) {
                mini.cell("n" + std::to_string(to), "$dff", {{"CLK", {2}}, {"D", bits}}, {{"Q", {10 + to}}});
            } else {
                mini.cell("n" + std::to_string(to), "$and", {{"A", bits}}, {{"Y", {10 + to}}});
            }
        }
        return mini.build();
    }

    // reach[a][b]: a path of one or more edges from a to b. With comb_only, a
    // path may end at a flop but never continue through one.
    [[nodiscard]] std::vector<std::vector<bool>> closure(bool comb_only) const {
        const auto n = static_cast<std::size_t>(cells);
        std::vector<std::vector<bool>> reach(n, std::vector<bool>(n, false));
        for (const auto& [from, to] : edges) {
            if (!comb_only || !flop[static_cast<std::size_t>(to)]) {
                reach[static_cast<std::size_t>(from)][static_cast<std::size_t>(to)] = true;
            }
        }
        for (std::size_t k = 0; k < n; ++k) {
            for (std::size_t i = 0; i < n; ++i) {
                for (std::size_t j = 0; j < n; ++j) {
                    reach[i][j] = reach[i][j] || (reach[i][k] && reach[k][j]);
                }
            }
        }
        return reach;
    }
};

Random random_circuit(std::mt19937& rng, int cells, double density, double flop_share, bool acyclic) {
    Random out;
    out.cells = cells;
    std::bernoulli_distribution is_flop(flop_share);
    std::bernoulli_distribution connect(density);
    for (int i = 0; i < cells; ++i) {
        out.flop.push_back(is_flop(rng));
    }
    for (int from = 0; from < cells; ++from) {
        for (int to = 0; to < cells; ++to) {
            // An acyclic circuit only wires lower numbers to higher ones,
            // except into flops, which may close feedback.
            const bool allowed = !acyclic || from < to || out.flop[static_cast<std::size_t>(to)];
            if (allowed && connect(rng)) {
                out.edges.emplace_back(from, to);
            }
        }
    }
    return out;
}

}  // namespace

// ---- combinational loops ---------------------------------------------------

TEST(Loops, NoneInAFeedForwardCircuit) {
    Mini mini;
    mini.input("a", {2}).input("b", {3}).output("y", {6});
    mini.gate("g1", 2, 3, 4).gate("g2", 4, 3, 5).buf("g3", 5, 6);
    EXPECT_TRUE(loop_names(mini.build()).empty());
}

TEST(Loops, FindsTwoCellLoop) {
    Mini mini;
    mini.input("a", {2}).output("y", {4});
    mini.gate("g1", 2, 4, 3).buf("g2", 3, 4);
    EXPECT_EQ(loop_names(mini.build()), (std::vector<Strings>{{"g1", "g2"}}));
}

TEST(Loops, FindsSelfLoop) {
    Mini mini;
    mini.input("a", {2}).output("y", {3});
    mini.gate("latchy", 2, 3, 3).buf("bystander", 3, 4);
    EXPECT_EQ(loop_names(mini.build()), (std::vector<Strings>{{"latchy"}}));
}

TEST(Loops, FeedbackThroughARegisterIsNotALoop) {
    Mini mini;
    mini.input("clk", {2}).output("q", {3});
    mini.buf("inv", 3, 4).flop("ff", 2, 4, 3);
    EXPECT_TRUE(loop_names(mini.build()).empty());
}

TEST(Loops, RegisterFeedingItselfIsNotALoop) {
    Mini mini;
    mini.input("clk", {2}).output("q", {3});
    mini.flop("hold", 2, 3, 3);
    EXPECT_TRUE(loop_names(mini.build()).empty());
}

TEST(Loops, AsynchronousMemoryReadCanCloseALoop) {
    Mini mini;
    mini.output("y", {3});
    mini.cell("rd", "$memrd_v2", {{"ADDR", {4}}}, {{"DATA", {3}}}, R"({"MEMID": "\\m", "CLK_ENABLE": "0"})");
    mini.buf("g", 3, 4);
    EXPECT_EQ(loop_names(mini.build()), (std::vector<Strings>{{"g", "rd"}}));
}

TEST(Loops, SeparatesIndependentLoops) {
    Mini mini;
    mini.input("a", {2});
    mini.gate("p1", 2, 4, 3).buf("p2", 3, 4);  // loop p
    mini.gate("q1", 4, 6, 5).buf("q2", 5, 6);  // loop q, fed by p but not feeding it
    mini.buf("tail", 6, 7);
    EXPECT_EQ(loop_names(mini.build()), (std::vector<Strings>{{"p1", "p2"}, {"q1", "q2"}}));
}

TEST(Loops, MergesLoopsThatShareACell) {
    // Two cycles through `hub` form one strongly connected component.
    Mini mini;
    mini.cell("hub", "$and", {{"A", {4}}, {"B", {6}}}, {{"Y", {3}}});
    mini.buf("left", 3, 4).buf("right1", 3, 5).buf("right2", 5, 6);
    EXPECT_EQ(loop_names(mini.build()), (std::vector<Strings>{{"hub", "left", "right1", "right2"}}));
}

TEST(Loops, MatchesBruteForceOnRandomCircuits) {
    std::mt19937 rng(20261204);
    for (int round = 0; round < 300; ++round) {
        const Random circuit = random_circuit(rng, 2 + round % 11, 0.05 + 0.02 * (round % 9), 0.2, false);
        const Netlist netlist = circuit.build();
        // Two cells share a loop exactly when each reaches the other; a cell
        // is in a loop exactly when it reaches itself.
        const auto reach = circuit.closure(true);
        std::set<Strings> expected;
        for (std::size_t i = 0; i < reach.size(); ++i) {
            if (!reach[i][i]) {
                continue;
            }
            Strings members;
            for (std::size_t j = 0; j < reach.size(); ++j) {
                if (reach[i][j] && reach[j][i]) {
                    members.push_back("n" + std::to_string(j));
                }
            }
            std::sort(members.begin(), members.end());
            expected.insert(members);
        }
        const std::vector<Strings> found = loop_names(netlist);
        EXPECT_EQ(std::set<Strings>(found.begin(), found.end()), expected) << "round " << round;
        EXPECT_EQ(found.size(), expected.size()) << "round " << round;
    }
}

// ---- topological order and depth -------------------------------------------

TEST(Order, PutsEveryCombinationalDriverFirst) {
    std::mt19937 rng(7);
    for (int round = 0; round < 100; ++round) {
        const Netlist netlist = random_circuit(rng, 3 + round % 20, 0.2, 0.3, true).build();
        const std::vector<NodeId> order = ctnet::topological_order(netlist);
        ASSERT_EQ(order.size(), netlist.size());
        std::vector<std::size_t> position(netlist.size(), 0);
        for (std::size_t i = 0; i < order.size(); ++i) {
            position[order[i]] = i;
        }
        for (NodeId from = 0; from < netlist.size(); ++from) {
            for (std::uint32_t e = netlist.fanout.begin(from); e < netlist.fanout.end(from); ++e) {
                if (netlist.fanout.is_comb(e)) {
                    EXPECT_LT(position[from], position[netlist.fanout.node[e]]);
                }
            }
        }
    }
}

TEST(Depth, CountsCellsOnEachKindOfPath) {
    // in -> a -> b -> ff1 -> c -> ff2 -> d -> out, and in -> e -> out2
    Mini mini;
    mini.input("clk", {2}).input("in", {3}).output("out", {10}).output("out2", {11});
    mini.buf("a", 3, 4).buf("b", 4, 5).flop("ff1", 2, 5, 6);
    mini.buf("c", 6, 7).flop("ff2", 2, 7, 8);
    mini.buf("d", 8, 9).buf("d2", 9, 10);
    mini.buf("e", 3, 11);
    const Netlist netlist = mini.build();
    const ctnet::DepthReport report = ctnet::logic_depth(netlist);
    EXPECT_TRUE(report.acyclic);
    EXPECT_EQ(report.unordered, 0U);
    EXPECT_EQ(report.in_to_reg.depth, 2);
    EXPECT_EQ(report.reg_to_reg.depth, 1);
    EXPECT_EQ(report.reg_to_out.depth, 2);
    EXPECT_EQ(report.in_to_out.depth, 1);
    EXPECT_EQ(names(netlist, report.in_to_reg.nodes), (Strings{"in", "a", "b", "ff1"}));
    EXPECT_EQ(names(netlist, report.reg_to_reg.nodes), (Strings{"ff1", "c", "ff2"}));
    EXPECT_EQ(names(netlist, report.reg_to_out.nodes), (Strings{"ff2", "d", "d2", "out"}));
    EXPECT_EQ(names(netlist, report.in_to_out.nodes), (Strings{"in", "e", "out2"}));
    EXPECT_EQ(&report.worst(), &report.in_to_reg);
}

TEST(Depth, TakesTheLongerBranchWhereTheyReconverge) {
    Mini mini;
    mini.input("clk", {2}).output("q", {9});
    mini.flop("src", 2, 9, 3);
    mini.buf("short", 3, 4);
    mini.buf("long1", 3, 5).buf("long2", 5, 6).buf("long3", 6, 7);
    mini.gate("join", 4, 7, 8).flop("dst", 2, 8, 9);
    const Netlist netlist = mini.build();
    const ctnet::DepthReport report = ctnet::logic_depth(netlist);
    EXPECT_EQ(report.reg_to_reg.depth, 4);
    EXPECT_EQ(names(netlist, report.reg_to_reg.nodes), (Strings{"src", "long1", "long2", "long3", "join", "dst"}));
}

TEST(Depth, DirectRegisterToRegisterIsZero) {
    Mini mini;
    mini.input("clk", {2}).input("d", {3}).output("q", {5});
    mini.flop("first", 2, 3, 4).flop("second", 2, 4, 5);
    const ctnet::DepthReport report = ctnet::logic_depth(mini.build());
    EXPECT_EQ(report.reg_to_reg.depth, 0);
    EXPECT_EQ(report.in_to_reg.depth, 0);
    EXPECT_EQ(report.reg_to_out.depth, 0);
    EXPECT_EQ(report.in_to_out.depth, -1);
}

TEST(Depth, ClockIsNotADataPath) {
    // The only input is the clock, so there is no input-to-register path.
    Mini mini;
    mini.input("clk", {2}).output("q", {3});
    mini.buf("inv", 3, 4).flop("ff", 2, 4, 3);
    const ctnet::DepthReport report = ctnet::logic_depth(mini.build());
    EXPECT_EQ(report.in_to_reg.depth, -1);
    EXPECT_EQ(report.reg_to_reg.depth, 1);
}

TEST(Depth, PurelyCombinationalDesignHasOnlyInputToOutput) {
    Mini mini;
    mini.input("a", {2}).input("b", {3}).output("y", {5});
    mini.gate("g1", 2, 3, 4).buf("g2", 4, 5);
    const ctnet::DepthReport report = ctnet::logic_depth(mini.build());
    EXPECT_EQ(report.in_to_out.depth, 2);
    EXPECT_EQ(report.reg_to_reg.depth, -1);
    EXPECT_EQ(report.worst().depth, 2);
}

TEST(Depth, CountsThroughAnAsynchronousMemoryRead) {
    // ff -> a -> (read address) rd -> b -> ff2
    Mini mini;
    mini.input("clk", {2}).output("q", {8});
    mini.flop("ff", 2, 8, 3).buf("a", 3, 4);
    mini.cell("rd", "$memrd_v2", {{"ADDR", {4}}}, {{"DATA", {5}}}, R"({"MEMID": "\\m", "CLK_ENABLE": "0"})");
    mini.buf("b", 5, 6).flop("ff2", 2, 6, 8);
    const Netlist netlist = mini.build();
    const ctnet::DepthReport report = ctnet::logic_depth(netlist);
    EXPECT_EQ(report.reg_to_reg.depth, 3);
    EXPECT_EQ(names(netlist, report.reg_to_reg.nodes), (Strings{"ff", "a", "rd", "b", "ff2"}));
}

TEST(Depth, ReportsWhenLoopsLeaveNodesOut) {
    Mini mini;
    mini.input("clk", {2}).input("a", {3}).output("y", {7});
    mini.gate("g1", 3, 5, 4).buf("g2", 4, 5);  // loop
    mini.buf("after", 5, 6).flop("ff", 2, 6, 7);
    const ctnet::DepthReport report = ctnet::logic_depth(mini.build());
    EXPECT_FALSE(report.acyclic);
    EXPECT_EQ(report.unordered, 3U);  // g1, g2 and the cell after them
    EXPECT_EQ(report.reg_to_out.depth, 0);
}

TEST(Depth, MatchesBruteForceOnRandomCircuits) {
    std::mt19937 rng(424242);
    for (int round = 0; round < 300; ++round) {
        const Random circuit = random_circuit(rng, 2 + round % 10, 0.15 + 0.03 * (round % 8), 0.35, true);
        const Netlist netlist = circuit.build();
        // Longest register-to-register path by trying every path.
        const auto n = static_cast<std::size_t>(circuit.cells);
        int expected = -1;
        const auto walk = [&](const auto& self, std::size_t at, int cells_passed) -> void {
            for (const auto& [from, to] : circuit.edges) {
                if (static_cast<std::size_t>(from) != at) {
                    continue;
                }
                if (circuit.flop[static_cast<std::size_t>(to)]) {
                    expected = std::max(expected, cells_passed);
                } else {
                    self(self, static_cast<std::size_t>(to), cells_passed + 1);
                }
            }
        };
        for (std::size_t start = 0; start < n; ++start) {
            if (circuit.flop[start]) {
                walk(walk, start, 0);
            }
        }
        const ctnet::DepthReport report = ctnet::logic_depth(netlist);
        ASSERT_TRUE(report.acyclic) << "round " << round;
        EXPECT_EQ(report.reg_to_reg.depth, expected) << "round " << round;
        if (expected >= 0) {
            // The reported path is real: consecutive nodes are connected, and
            // it has `depth` cells between two registers.
            const std::vector<NodeId>& path = report.reg_to_reg.nodes;
            ASSERT_EQ(path.size(), static_cast<std::size_t>(expected) + 2);
            for (std::size_t i = 0; i + 1 < path.size(); ++i) {
                bool connected = false;
                for (std::uint32_t e = netlist.fanout.begin(path[i]); e < netlist.fanout.end(path[i]); ++e) {
                    connected = connected || netlist.fanout.node[e] == path[i + 1];
                }
                EXPECT_TRUE(connected) << "round " << round << " hop " << i;
            }
            EXPECT_EQ(netlist.kind[path.front()], ctnet::NodeKind::Flop);
            EXPECT_EQ(netlist.kind[path.back()], ctnet::NodeKind::Flop);
        }
    }
}

// ---- cone of influence -----------------------------------------------------

TEST(Cone, CollectsEverythingUpstreamAndNothingElse) {
    Mini mini;
    mini.input("a", {2}).input("b", {3}).input("c", {4}).output("y", {6}).output("z", {7});
    mini.gate("g1", 2, 3, 5).buf("g2", 5, 6);  // y = f(a, b)
    mini.buf("g3", 4, 7);                      // z = f(c)
    const Netlist netlist = mini.build();
    EXPECT_EQ(cone_names(netlist, "y"), (Strings{"g1", "g2"}));
    EXPECT_EQ(cone_names(netlist, "z"), (Strings{"g3"}));

    // Inputs are part of the cone too.
    const std::vector<NodeId> cone = ctnet::cone_of_influence(netlist, ctnet::resolve_signal(netlist, "y"));
    Strings all = names(netlist, cone);
    std::sort(all.begin(), all.end());
    EXPECT_EQ(all, (Strings{"a", "b", "g1", "g2"}));
}

TEST(Cone, CrossesRegistersOnlyWhenAsked) {
    // a -> pre -> ff -> post -> y
    Mini mini;
    mini.input("clk", {2}).input("a", {3}).output("y", {7});
    mini.buf("pre", 3, 4).flop("ff", 2, 4, 5).buf("post", 5, 7);
    const Netlist netlist = mini.build();
    EXPECT_EQ(cone_names(netlist, "y", true), (Strings{"ff", "post", "pre"}));
    EXPECT_EQ(cone_names(netlist, "y", false), (Strings{"ff", "post"}));
}

TEST(Cone, FollowsMemoryContentsFromWriteToRead) {
    const std::string id = R"({"MEMID": "\\m", "CLK_ENABLE": "0"})";
    Mini mini;
    mini.input("clk", {2}).input("d", {3}).input("ra", {4}).output("q", {6});
    mini.buf("prep", 3, 5);
    mini.cell("wr", "$memwr_v2", {{"CLK", {2}}, {"DATA", {5}}}, {}, id);
    mini.cell("rd", "$memrd_v2", {{"ADDR", {4}}}, {{"DATA", {6}}}, id);
    const Netlist netlist = mini.build();
    EXPECT_EQ(cone_names(netlist, "q", true), (Strings{"prep", "rd", "wr"}));
    EXPECT_EQ(cone_names(netlist, "q", false), (Strings{"rd"}));
}

TEST(Cone, HandlesFeedbackAndRepeatedRoots) {
    Mini mini;
    mini.input("clk", {2}).output("q", {3});
    mini.buf("inv", 3, 4).flop("ff", 2, 4, 3);
    const Netlist netlist = mini.build();
    const NodeId ff = node(netlist, "ff");
    const std::vector<NodeId> cone = ctnet::cone_of_influence(netlist, {ff, ff, ctnet::kNoNode});
    EXPECT_EQ(cone.size(), 3U);  // ff, inv, clk
    EXPECT_TRUE(std::is_sorted(cone.begin(), cone.end()));
    EXPECT_TRUE(ctnet::cone_of_influence(netlist, {}).empty());
}

TEST(Cone, MatchesBruteForceOnRandomCircuits) {
    std::mt19937 rng(99);
    for (int round = 0; round < 300; ++round) {
        const Random circuit = random_circuit(rng, 2 + round % 12, 0.05 + 0.02 * (round % 8), 0.3, false);
        const Netlist netlist = circuit.build();
        for (const bool through_state : {true, false}) {
            const auto reach = circuit.closure(!through_state);
            for (std::size_t root = 0; root < reach.size(); ++root) {
                Strings expected{"n" + std::to_string(root)};
                for (std::size_t other = 0; other < reach.size(); ++other) {
                    if (other != root && reach[other][root]) {
                        expected.push_back("n" + std::to_string(other));
                    }
                }
                std::sort(expected.begin(), expected.end());
                Strings found;
                const NodeId id = node(netlist, "n" + std::to_string(root));
                for (const NodeId member : ctnet::cone_of_influence(netlist, {id}, through_state)) {
                    if (member < netlist.cell_count) {
                        found.push_back(netlist.name[member]);
                    }
                }
                std::sort(found.begin(), found.end());
                EXPECT_EQ(found, expected) << "round " << round << " root " << root << " through " << through_state;
            }
        }
    }
}

// ---- scale -----------------------------------------------------------------

TEST(Scale, LongChainsDoNotExhaustTheStack) {
    // 200,000 cells in a row: a recursive traversal would overflow here.
    constexpr int kCells = 200000;
    Mini chain;
    chain.input("clk", {2}).output("q", {3});
    chain.flop("ff", 2, 10 + kCells, 3);
    chain.buf("c0", 3, 11);
    for (int i = 1; i < kCells; ++i) {
        chain.buf("c" + std::to_string(i), 10 + i, 11 + i);
    }
    const Netlist netlist = chain.build();
    EXPECT_TRUE(ctnet::find_combinational_loops(netlist).empty());
    const ctnet::DepthReport report = ctnet::logic_depth(netlist);
    EXPECT_EQ(report.reg_to_reg.depth, kCells);
    EXPECT_EQ(report.reg_to_reg.nodes.size(), static_cast<std::size_t>(kCells) + 2);
    EXPECT_EQ(ctnet::cone_of_influence(netlist, ctnet::resolve_signal(netlist, "q")).size(),
              static_cast<std::size_t>(kCells) + 2);

    // The same chain closed into a ring is one loop holding every cell.
    Mini ring;
    ring.buf("c0", 10 + kCells, 11);
    for (int i = 1; i < kCells; ++i) {
        ring.buf("c" + std::to_string(i), 10 + i, 11 + i);
    }
    const std::vector<std::vector<NodeId>> loops = ctnet::find_combinational_loops(ring.build());
    ASSERT_EQ(loops.size(), 1U);
    EXPECT_EQ(loops[0].size(), static_cast<std::size_t>(kCells));
}
