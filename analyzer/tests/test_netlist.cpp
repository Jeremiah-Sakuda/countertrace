#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ctnet/netlist.hpp"
#include "mini.hpp"

using ctnet::EdgeKind;
using ctnet::Netlist;
using ctnet::NodeId;
using ctnet::NodeKind;
using ctnet::test::Mini;
using ctnet::test::node;

namespace {

// Kind of the edge from -> to, or nothing when there is no such edge.
testing::AssertionResult has_edge(const Netlist& netlist, NodeId from, NodeId to, EdgeKind kind) {
    for (std::uint32_t e = netlist.fanout.begin(from); e < netlist.fanout.end(from); ++e) {
        if (netlist.fanout.node[e] == to) {
            if (netlist.fanout.kind[e] == kind) {
                return testing::AssertionSuccess();
            }
            return testing::AssertionFailure() << "edge has kind " << static_cast<int>(netlist.fanout.kind[e]);
        }
    }
    return testing::AssertionFailure() << "no edge " << netlist.name[from] << " -> " << netlist.name[to];
}

NodeId port(const Netlist& netlist, const std::string& name) {
    for (auto id = static_cast<NodeId>(netlist.cell_count); id < netlist.size(); ++id) {
        if (netlist.name[id] == name) {
            return id;
        }
    }
    return ctnet::kNoNode;
}

// clk, a, b -> AND -> flop -> y
Mini registered_and() {
    Mini mini;
    mini.input("clk", {2}).input("a", {3}).input("b", {4}).output("y", {6});
    mini.gate("g", 3, 4, 5).flop("ff", 2, 5, 6);
    return mini;
}

}  // namespace

TEST(Netlist, BuildsNodesAndEdges) {
    const Netlist netlist = registered_and().build();
    EXPECT_EQ(netlist.top, "top");
    EXPECT_EQ(netlist.cell_count, 2U);
    EXPECT_EQ(netlist.size(), 6U);
    EXPECT_EQ(netlist.count(NodeKind::Comb), 1U);
    EXPECT_EQ(netlist.count(NodeKind::Flop), 1U);
    EXPECT_EQ(netlist.count(NodeKind::Input), 3U);
    EXPECT_EQ(netlist.count(NodeKind::Output), 1U);
    EXPECT_EQ(netlist.edge_count(), 5U);
    EXPECT_TRUE(netlist.warnings.empty());

    const NodeId g = node(netlist, "g");
    const NodeId ff = node(netlist, "ff");
    EXPECT_TRUE(has_edge(netlist, port(netlist, "a"), g, EdgeKind::Comb));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "b"), g, EdgeKind::Comb));
    EXPECT_TRUE(has_edge(netlist, g, ff, EdgeKind::Sampled));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "clk"), ff, EdgeKind::Clock));
    EXPECT_TRUE(has_edge(netlist, ff, port(netlist, "y"), EdgeKind::Sampled));
}

TEST(Netlist, FaninMirrorsFanout) {
    const Netlist netlist = registered_and().build();
    ASSERT_EQ(netlist.fanin.node.size(), netlist.fanout.node.size());
    for (NodeId from = 0; from < netlist.size(); ++from) {
        for (std::uint32_t e = netlist.fanout.begin(from); e < netlist.fanout.end(from); ++e) {
            const NodeId to = netlist.fanout.node[e];
            bool mirrored = false;
            for (std::uint32_t r = netlist.fanin.begin(to); r < netlist.fanin.end(to); ++r) {
                mirrored = mirrored || (netlist.fanin.node[r] == from && netlist.fanin.kind[r] == netlist.fanout.kind[e]);
            }
            EXPECT_TRUE(mirrored) << netlist.name[from] << " -> " << netlist.name[to];
        }
    }
}

TEST(Netlist, ParallelBitsCollapseToOneEdge) {
    Mini mini;
    mini.input("a", {2, 3}).output("y", {4, 5});
    mini.cell("wide", "$not", {{"A", {2, 3}}}, {{"Y", {4, 5}}});
    const Netlist netlist = mini.build();
    EXPECT_EQ(netlist.edge_count(), 2U);
}

TEST(Netlist, StrongestUseWinsWhenBitsDiffer) {
    // The same driver reaches both the clock and the data pin of a flop.
    Mini mini;
    mini.input("a", {2}).output("y", {3});
    mini.flop("ff", 2, 2, 3);
    const Netlist netlist = mini.build();
    EXPECT_TRUE(has_edge(netlist, port(netlist, "a"), node(netlist, "ff"), EdgeKind::Sampled));
}

TEST(Netlist, FlopFeedbackIsSampledNotCombinational) {
    Mini mini;
    mini.input("clk", {2}).output("q", {3});
    mini.buf("inv", 3, 4).flop("ff", 2, 4, 3);
    const Netlist netlist = mini.build();
    EXPECT_TRUE(has_edge(netlist, node(netlist, "ff"), node(netlist, "inv"), EdgeKind::Comb));
    EXPECT_TRUE(has_edge(netlist, node(netlist, "inv"), node(netlist, "ff"), EdgeKind::Sampled));
}

TEST(Netlist, RecognizesGateLevelRegisters) {
    Mini mini;
    mini.input("clk", {2}).input("d", {3}).output("q", {6});
    mini.cell("a", "$_DFF_P_", {{"C", {2}}, {"D", {3}}}, {{"Q", {4}}});
    mini.cell("b", "$_SDFFE_PP0P_", {{"C", {2}}, {"D", {4}}, {"E", {3}}, {"R", {3}}}, {{"Q", {5}}});
    mini.cell("c", "$adffe", {{"CLK", {2}}, {"D", {5}}, {"EN", {3}}, {"ARST", {3}}}, {{"Q", {6}}});
    mini.cell("d", "$_DLATCH_P_", {{"E", {2}}, {"D", {3}}}, {{"Q", {7}}});
    mini.cell("e", "$_AND_", {{"A", {3}}, {"B", {4}}}, {{"Y", {8}}});
    const Netlist netlist = mini.build();
    EXPECT_EQ(netlist.count(NodeKind::Flop), 4U);
    EXPECT_EQ(netlist.kind[node(netlist, "e")], NodeKind::Comb);
    EXPECT_TRUE(has_edge(netlist, port(netlist, "clk"), node(netlist, "a"), EdgeKind::Clock));
    EXPECT_TRUE(has_edge(netlist, node(netlist, "a"), node(netlist, "b"), EdgeKind::Sampled));
}

TEST(Netlist, ConstantBitsMakeNoEdges) {
    Mini mini;
    mini.output("y", {3});
    mini.gate("g", -1, -1, 3);
    const Netlist netlist = mini.build();
    EXPECT_EQ(netlist.edge_count(), 1U);
    EXPECT_TRUE(netlist.warnings.empty());
}

TEST(Netlist, MemoryWritePortFeedsReadPortThroughItsContents) {
    const std::string id = R"({"MEMID": "\\mem", "CLK_ENABLE": "00000000000000000000000000000000"})";
    Mini mini;
    mini.input("clk", {2}).input("waddr", {3}).input("wdata", {4}).input("raddr", {5}).output("rdata", {6});
    mini.cell("wr", "$memwr_v2", {{"CLK", {2}}, {"ADDR", {3}}, {"DATA", {4}}, {"EN", {-1}}}, {}, id);
    mini.cell("rd", "$memrd_v2", {{"CLK", {-1}}, {"ADDR", {5}}, {"EN", {-1}}}, {{"DATA", {6}}}, id);
    const Netlist netlist = mini.build();
    EXPECT_EQ(netlist.count(NodeKind::Memory), 2U);
    EXPECT_TRUE(has_edge(netlist, node(netlist, "wr"), node(netlist, "rd"), EdgeKind::Sampled));
    // An asynchronous read passes its address through; a write port samples.
    EXPECT_TRUE(has_edge(netlist, port(netlist, "raddr"), node(netlist, "rd"), EdgeKind::Comb));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "wdata"), node(netlist, "wr"), EdgeKind::Sampled));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "clk"), node(netlist, "wr"), EdgeKind::Clock));
}

TEST(Netlist, MemoriesDoNotShareContents) {
    Mini mini;
    mini.input("a", {2}).output("y", {3});
    mini.cell("wr", "$memwr_v2", {{"ADDR", {2}}}, {}, R"({"MEMID": "\\one"})");
    mini.cell("rd", "$memrd_v2", {{"ADDR", {2}}}, {{"DATA", {3}}}, R"({"MEMID": "\\two"})");
    const Netlist netlist = mini.build();
    for (std::uint32_t e = netlist.fanout.begin(node(netlist, "wr")); e < netlist.fanout.end(node(netlist, "wr")); ++e) {
        ADD_FAILURE() << "unexpected edge to " << netlist.name[netlist.fanout.node[e]];
    }
}

TEST(Netlist, ClockedMemoryReadSamplesItsAddress) {
    Mini mini;
    mini.input("clk", {2}).input("raddr", {3}).output("rdata", {4});
    mini.cell("rd", "$memrd_v2", {{"CLK", {2}}, {"ADDR", {3}}}, {{"DATA", {4}}},
              R"({"MEMID": "\\mem", "CLK_ENABLE": "00000000000000000000000000000001"})");
    const Netlist netlist = mini.build();
    EXPECT_TRUE(has_edge(netlist, port(netlist, "raddr"), node(netlist, "rd"), EdgeKind::Sampled));
}

TEST(Netlist, PackedMemoryPassesOnlyAsynchronousReadAddress) {
    Mini mini;
    mini.input("clk", {2}).input("raddr", {3}).input("wdata", {4}).output("rdata", {5});
    mini.cell("m", "$mem_v2", {{"RD_CLK", {2}}, {"RD_ADDR", {3}}, {"WR_CLK", {2}}, {"WR_DATA", {4}}},
              {{"RD_DATA", {5}}}, R"({"RD_CLK_ENABLE": "0"})");
    mini.cell("s", "$mem_v2", {{"RD_CLK", {2}}, {"RD_ADDR", {3}}, {"WR_CLK", {2}}, {"WR_DATA", {4}}},
              {{"RD_DATA", {6}}}, R"({"RD_CLK_ENABLE": "1"})");
    const Netlist netlist = mini.build();
    EXPECT_TRUE(has_edge(netlist, port(netlist, "raddr"), node(netlist, "m"), EdgeKind::Comb));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "wdata"), node(netlist, "m"), EdgeKind::Sampled));
    EXPECT_TRUE(has_edge(netlist, port(netlist, "raddr"), node(netlist, "s"), EdgeKind::Sampled));
}

TEST(Netlist, WarnsAboutMultipleDrivers) {
    Mini mini;
    mini.input("a", {2}).output("y", {3});
    mini.buf("one", 2, 3).buf("two", 2, 3);
    const Netlist netlist = mini.build();
    ASSERT_EQ(netlist.warnings.size(), 1U);
    EXPECT_NE(netlist.warnings[0].find("more than one driver"), std::string::npos);
    EXPECT_EQ(netlist.bit_driver[3], node(netlist, "one"));
}

TEST(Netlist, WarnsAboutUndrivenInputs) {
    Mini mini;
    mini.output("y", {3});
    mini.buf("g", 9, 3);
    const Netlist netlist = mini.build();
    ASSERT_EQ(netlist.warnings.size(), 1U);
    EXPECT_NE(netlist.warnings[0].find("nothing drives"), std::string::npos);
}

TEST(Netlist, WarnsAboutUnflattenedHierarchy) {
    const char* text = R"({"modules": {
        "child": {"ports": {}, "cells": {}, "netnames": {}},
        "parent": {"attributes": {"top": 1}, "ports": {"a": {"direction": "input", "bits": [2]}},
                   "cells": {"u": {"type": "child", "port_directions": {"x": "input"}, "connections": {"x": [2]}}},
                   "netnames": {}}}})";
    const Netlist netlist = ctnet::build_netlist(ctnet::json::parse(text));
    EXPECT_EQ(netlist.top, "parent");
    ASSERT_EQ(netlist.warnings.size(), 1U);
    EXPECT_NE(netlist.warnings[0].find("flatten"), std::string::npos);
}

TEST(Netlist, WarnsAboutCellsWithoutPortDirections) {
    const char* text = R"({"modules": {"top": {"ports": {"a": {"direction": "input", "bits": [2]}},
        "cells": {"box": {"type": "mystery", "connections": {"p": [2]}}}, "netnames": {}}}})";
    const Netlist netlist = ctnet::build_netlist(ctnet::json::parse(text));
    ASSERT_EQ(netlist.warnings.size(), 1U);
    EXPECT_NE(netlist.warnings[0].find("no direction"), std::string::npos);
    EXPECT_EQ(netlist.edge_count(), 0U);
}

TEST(Netlist, SelectsTheModule) {
    const char* text = R"({"modules": {"first": {"ports": {}, "cells": {}}, "second": {"ports": {}, "cells": {}}}})";
    const ctnet::json::Value document = ctnet::json::parse(text);
    EXPECT_EQ(ctnet::build_netlist(document, "second").top, "second");
    EXPECT_THROW((void)ctnet::build_netlist(document), ctnet::NetlistError);
    EXPECT_THROW((void)ctnet::build_netlist(document, "third"), ctnet::NetlistError);
    EXPECT_THROW((void)ctnet::build_netlist(ctnet::json::parse("{}")), ctnet::NetlistError);
    EXPECT_THROW((void)ctnet::build_netlist(ctnet::json::parse(R"({"modules": []})")), ctnet::NetlistError);
    EXPECT_THROW((void)ctnet::load_netlist("no/such/file.json"), ctnet::NetlistError);
}

TEST(Netlist, RejectsBadBitIds) {
    EXPECT_THROW((void)Mini().input("a", {2}).buf("g", 2, 2147483647).build(), ctnet::NetlistError);
    const char* text = R"({"modules": {"top": {"ports": {"a": {"direction": "input"}}, "cells": {}}}})";
    EXPECT_THROW((void)ctnet::build_netlist(ctnet::json::parse(text)), ctnet::NetlistError);
}

TEST(Netlist, ResolvesSignalsToTheirDrivers) {
    Mini mini;
    mini.input("a", {2}).input("b", {3}).output("y", {4, 5});
    mini.buf("lo", 2, 4).buf("hi", 3, 5);
    mini.net("bus", {4, 5}).net("shifted", {4, 5}, R"(, "offset": 8)").net("rising", {4, 5}, R"(, "upto": 1)");
    mini.net("tied", {-1, -1}).net("odd[name]", {5});
    const Netlist netlist = mini.build();
    const NodeId lo = node(netlist, "lo");
    const NodeId hi = node(netlist, "hi");

    EXPECT_EQ(ctnet::resolve_signal(netlist, "bus"), (std::vector<NodeId>{lo, hi}));
    EXPECT_EQ(ctnet::resolve_signal(netlist, "y"), (std::vector<NodeId>{lo, hi}));
    EXPECT_EQ(ctnet::resolve_signal(netlist, "bus[0]"), std::vector<NodeId>{lo});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "bus[1]"), std::vector<NodeId>{hi});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "shifted[9]"), std::vector<NodeId>{hi});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "rising[0]"), std::vector<NodeId>{hi});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "rising[1]"), std::vector<NodeId>{lo});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "odd[name]"), std::vector<NodeId>{hi});
    EXPECT_EQ(ctnet::resolve_signal(netlist, "a"), std::vector<NodeId>{port(netlist, "a")});
    EXPECT_TRUE(ctnet::resolve_signal(netlist, "tied").empty());

    for (const char* bad : {"nope", "bus[2]", "shifted[0]", "bus[-1]", "bus[x]", "bus[1", "nope[0]", "bus[]"}) {
        EXPECT_THROW((void)ctnet::resolve_signal(netlist, bad), ctnet::NetlistError) << bad;
    }
}
