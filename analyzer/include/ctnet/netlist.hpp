// A flattened Yosys netlist as a directed graph of cells.
//
// Nodes are cells and top-level ports. An edge A -> B means some output bit of
// A is read by an input of B. Everything is stored in index-based vectors
// (compressed sparse rows for the edges), so traversals touch contiguous
// memory and never chase pointers or hash names.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ctnet/json.hpp"

namespace ctnet {

using NodeId = std::uint32_t;
inline constexpr NodeId kNoNode = std::numeric_limits<NodeId>::max();

class NetlistError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class NodeKind : std::uint8_t {
    Comb,    // output is a function of the current inputs
    Flop,    // flip-flop or latch: inputs are sampled, never passed through
    Memory,  // memory cell; an asynchronous read still passes its address through
    Input,   // top-level input port
    Output,  // top-level output port
};

// How the sink of an edge uses the value. When several bits connect the same
// two nodes the edge takes the strongest use: Comb, then Sampled, then Clock.
enum class EdgeKind : std::uint8_t {
    Clock,    // clocks a register or memory port; not a data path
    Sampled,  // captured by a register or memory write port, or leaves through an output port
    Comb,     // reaches the sink's output within the same cycle
};

// Edges in compressed sparse row form: the neighbours of node n are
// node[offset[n]] .. node[offset[n + 1] - 1], with a parallel kind per edge.
struct Adjacency {
    std::vector<std::uint32_t> offset;
    std::vector<NodeId> node;
    std::vector<EdgeKind> kind;

    [[nodiscard]] bool is_comb(std::uint32_t edge) const { return kind[edge] == EdgeKind::Comb; }

    [[nodiscard]] std::uint32_t begin(NodeId n) const { return offset[n]; }
    [[nodiscard]] std::uint32_t end(NodeId n) const { return offset[n + 1]; }
};

// A named wire. Bits are Yosys bit ids; -1 marks a constant bit.
struct Signal {
    std::vector<std::int32_t> bits;
    std::int32_t offset = 0;  // index of the least significant declared bit
    bool upto = false;        // declared [low:high]
};

struct Netlist {
    std::string top;
    std::size_t cell_count = 0;  // nodes [0, cell_count) are cells; ports follow
    std::vector<std::string> name;
    std::vector<std::string> type;
    std::vector<NodeKind> kind;
    Adjacency fanout;
    Adjacency fanin;
    std::vector<NodeId> bit_driver;  // by bit id; kNoNode when nothing drives it
    std::unordered_map<std::string, NodeId> cell_by_name;
    std::unordered_map<std::string, Signal> signals;
    std::vector<std::string> warnings;

    [[nodiscard]] std::size_t size() const { return name.size(); }
    [[nodiscard]] std::size_t edge_count() const { return fanout.node.size(); }
    [[nodiscard]] std::size_t count(NodeKind wanted) const;
};

// Builds the graph for one module of a parsed `write_json` document. With an
// empty `top`, the module carrying the `top` attribute is used, or the only
// module in the file.
[[nodiscard]] Netlist build_netlist(const json::Value& root, std::string_view top = {});

// Reads and parses a file, then builds its graph.
[[nodiscard]] Netlist load_netlist(const std::string& path, std::string_view top = {});

// Nodes driving a named signal. Accepts `name` or `name[index]`.
[[nodiscard]] std::vector<NodeId> resolve_signal(const Netlist& netlist, std::string_view spec);

}  // namespace ctnet
