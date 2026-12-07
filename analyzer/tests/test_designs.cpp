// Runs the analyzer on real Yosys output: the seven golden modules of the
// Countertrace catalog and two deliberately bad designs. The netlists in
// tests/data are written by scripts/export_netlists.py.
#include <gtest/gtest.h>

#include <algorithm>
#include <ostream>
#include <string>
#include <vector>

#include "ctnet/analysis.hpp"
#include "ctnet/netlist.hpp"

using ctnet::Netlist;
using ctnet::NodeId;
using ctnet::NodeKind;

namespace {

Netlist load(const std::string& name) {
    return ctnet::load_netlist(std::string(CTNET_TEST_DATA_DIR) + "/" + name + ".json");
}

std::vector<NodeId> output_drivers(const Netlist& netlist) {
    std::vector<NodeId> roots;
    for (auto id = static_cast<NodeId>(netlist.cell_count); id < netlist.size(); ++id) {
        if (netlist.kind[id] == NodeKind::Output) {
            const std::vector<NodeId> drivers = ctnet::resolve_signal(netlist, netlist.name[id]);
            roots.insert(roots.end(), drivers.begin(), drivers.end());
        }
    }
    return roots;
}

std::size_t cells_in(const Netlist& netlist, const std::vector<NodeId>& nodes) {
    return static_cast<std::size_t>(
        std::count_if(nodes.begin(), nodes.end(), [&](NodeId id) { return id < netlist.cell_count; }));
}

struct Golden {
    const char* file;
    const char* top;
    std::size_t cells;
    std::size_t flops;
    int reg_to_reg;
};

std::ostream& operator<<(std::ostream& out, const Golden& golden) {
    return out << golden.file;
}

class GoldenModule : public testing::TestWithParam<Golden> {};

}  // namespace

TEST_P(GoldenModule, IsCleanAndMatchesItsRecordedShape) {
    const Golden& expected = GetParam();
    const Netlist netlist = load(expected.file);
    EXPECT_EQ(netlist.top, expected.top);
    EXPECT_TRUE(netlist.warnings.empty()) << netlist.warnings.front();
    EXPECT_EQ(netlist.cell_count, expected.cells);
    EXPECT_EQ(netlist.count(NodeKind::Flop), expected.flops);

    EXPECT_TRUE(ctnet::find_combinational_loops(netlist).empty());

    const ctnet::DepthReport depth = ctnet::logic_depth(netlist);
    EXPECT_TRUE(depth.acyclic);
    EXPECT_EQ(depth.reg_to_reg.depth, expected.reg_to_reg);
    EXPECT_LE(depth.worst().depth, 16);
    ASSERT_GE(depth.reg_to_reg.nodes.size(), 2U);
    EXPECT_NE(netlist.kind[depth.reg_to_reg.nodes.front()], NodeKind::Comb);
    EXPECT_NE(netlist.kind[depth.reg_to_reg.nodes.back()], NodeKind::Comb);

    // No dead logic: every cell can affect some output.
    const std::vector<NodeId> cone = ctnet::cone_of_influence(netlist, output_drivers(netlist));
    EXPECT_EQ(cells_in(netlist, cone), netlist.cell_count);
}

INSTANTIATE_TEST_SUITE_P(Catalog, GoldenModule,
                         testing::Values(Golden{"debouncer", "debouncer", 15, 3, 4},
                                         Golden{"rr_arbiter", "rr_arbiter", 41, 2, 16},
                                         Golden{"sat_counter", "sat_counter", 17, 1, 7},
                                         Golden{"seq_detector", "seq_detector", 12, 3, 3},
                                         Golden{"skid_buffer", "skid_buffer", 26, 4, 6},
                                         Golden{"sync_fifo", "fifo", 35, 4, 5},
                                         Golden{"uart_tx", "uart_tx", 34, 5, 6}),
                         [](const testing::TestParamInfo<Golden>& info) { return std::string(info.param.file); });

TEST(BadDesigns, LoopIsFlagged) {
    const Netlist netlist = load("bad_loop");
    const std::vector<std::vector<NodeId>> loops = ctnet::find_combinational_loops(netlist);
    ASSERT_EQ(loops.size(), 1U);
    ASSERT_EQ(loops[0].size(), 2U);
    std::vector<std::string> types{netlist.type[loops[0][0]], netlist.type[loops[0][1]]};
    std::sort(types.begin(), types.end());
    EXPECT_EQ(types, (std::vector<std::string>{"$and", "$xor"}));

    const ctnet::DepthReport depth = ctnet::logic_depth(netlist);
    EXPECT_FALSE(depth.acyclic);
    EXPECT_EQ(depth.unordered, 2U);
}

TEST(BadDesigns, DeepPathIsFlagged) {
    const Netlist netlist = load("bad_deep_path");
    EXPECT_TRUE(ctnet::find_combinational_loops(netlist).empty());
    const ctnet::DepthReport depth = ctnet::logic_depth(netlist);
    EXPECT_TRUE(depth.acyclic);
    // 24 stages of an adder followed by an XOR, between two registers.
    EXPECT_EQ(depth.reg_to_reg.depth, 48);
    ASSERT_EQ(depth.reg_to_reg.nodes.size(), 50U);
    EXPECT_EQ(netlist.type[depth.reg_to_reg.nodes.front()], "$dff");
    EXPECT_EQ(netlist.type[depth.reg_to_reg.nodes.back()], "$dff");
    EXPECT_EQ(netlist.type[depth.reg_to_reg.nodes[1]], "$add");
    EXPECT_EQ(netlist.type[depth.reg_to_reg.nodes[2]], "$xor");
}

TEST(FifoCone, FlagsDoNotDependOnTheStoredData) {
    const Netlist netlist = load("sync_fifo");
    std::vector<NodeId> roots = ctnet::resolve_signal(netlist, "full");
    const std::vector<NodeId> empty = ctnet::resolve_signal(netlist, "empty");
    roots.insert(roots.end(), empty.begin(), empty.end());
    const std::vector<NodeId> flags = ctnet::cone_of_influence(netlist, roots);
    const std::vector<NodeId> data = ctnet::cone_of_influence(netlist, ctnet::resolve_signal(netlist, "dout"));

    const auto memory_cells = [&](const std::vector<NodeId>& cone) {
        return std::count_if(cone.begin(), cone.end(), [&](NodeId id) { return netlist.kind[id] == NodeKind::Memory; });
    };
    EXPECT_EQ(memory_cells(flags), 0);
    EXPECT_EQ(memory_cells(data), 2);  // the write port and the read port
    EXPECT_LT(cells_in(netlist, flags), cells_in(netlist, data));

    // The flags are computed from the occupancy counter alone, so their
    // single-cycle cone holds exactly one register.
    const std::vector<NodeId> flags_now = ctnet::cone_of_influence(netlist, roots, false);
    EXPECT_EQ(std::count_if(flags_now.begin(), flags_now.end(),
                            [&](NodeId id) { return netlist.kind[id] == NodeKind::Flop; }),
              1);
}
