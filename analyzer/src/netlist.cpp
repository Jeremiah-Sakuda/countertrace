#include "ctnet/netlist.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <system_error>
#include <tuple>
#include <utility>

namespace ctnet {

namespace {

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

// Yosys writes integer parameters as strings of '0' and '1'; older versions
// write small ones as JSON numbers.
bool any_bit_set(const json::Value* value) {
    if (value == nullptr) {
        return false;
    }
    if (value->is_int()) {
        return value->as_int() != 0;
    }
    return value->is_string() && value->as_string().find('1') != std::string::npos;
}

bool all_bits_set(const json::Value* value) {
    if (value == nullptr) {
        return false;
    }
    if (value->is_int()) {
        return value->as_int() != 0;
    }
    if (!value->is_string() || value->as_string().empty()) {
        return false;
    }
    const std::string& bits = value->as_string();
    return std::all_of(bits.begin(), bits.end(), [](char c) { return c == '1'; });
}

bool is_flop_type(std::string_view type) {
    static constexpr std::array<std::string_view, 17> kWordLevel = {
        "$dff",   "$dffe",   "$adff",   "$adffe",  "$sdff",     "$sdffe", "$sdffce", "$dffsr", "$dffsre",
        "$aldff", "$aldffe", "$dlatch", "$adlatch", "$dlatchsr", "$sr",    "$ff",     "$anyinit",
    };
    static constexpr std::array<std::string_view, 7> kGateLevel = {
        "$_DFF", "$_SDFF", "$_ALDFF", "$_DLATCH", "$_SR_", "$_FF_", "$_DFFE",
    };
    if (std::find(kWordLevel.begin(), kWordLevel.end(), type) != kWordLevel.end()) {
        return true;
    }
    return std::any_of(kGateLevel.begin(), kGateLevel.end(),
                       [type](std::string_view prefix) { return starts_with(type, prefix); });
}

// Which inputs of a cell reach its outputs within the same cycle.
enum class Through : std::uint8_t { All, None, MemoryRead };

struct CellClass {
    NodeKind kind = NodeKind::Comb;
    Through through = Through::All;
};

CellClass classify(std::string_view type, const json::Value* parameters) {
    const auto param = [parameters](std::string_view key) {
        return parameters != nullptr ? parameters->find(key) : nullptr;
    };
    if (is_flop_type(type)) {
        return {NodeKind::Flop, Through::None};
    }
    if (type == "$memrd" || type == "$memrd_v2") {
        return {NodeKind::Memory, any_bit_set(param("CLK_ENABLE")) ? Through::None : Through::All};
    }
    if (type == "$memwr" || type == "$memwr_v2" || type == "$meminit" || type == "$meminit_v2") {
        return {NodeKind::Memory, Through::None};
    }
    if (type == "$mem" || type == "$mem_v2") {
        return {NodeKind::Memory, all_bits_set(param("RD_CLK_ENABLE")) ? Through::None : Through::MemoryRead};
    }
    return {NodeKind::Comb, Through::All};
}

bool is_clock_port(std::string_view port) {
    return port == "CLK" || port == "C" || port == "RD_CLK" || port == "WR_CLK";
}

EdgeKind input_kind(const CellClass& cls, std::string_view port) {
    if (cls.kind != NodeKind::Comb && is_clock_port(port)) {
        return EdgeKind::Clock;
    }
    switch (cls.through) {
    case Through::All:
        return EdgeKind::Comb;
    case Through::None:
        return EdgeKind::Sampled;
    case Through::MemoryRead:
        return starts_with(port, "RD_") ? EdgeKind::Comb : EdgeKind::Sampled;
    }
    return EdgeKind::Comb;
}

struct Edge {
    NodeId from;
    NodeId to;
    EdgeKind kind;
};

struct Sink {
    std::int32_t bit;
    NodeId node;
    EdgeKind kind;
};

Adjacency make_adjacency(const std::vector<Edge>& edges, std::size_t nodes, bool reverse) {
    Adjacency out;
    out.offset.assign(nodes + 1, 0);
    for (const Edge& edge : edges) {
        ++out.offset[(reverse ? edge.to : edge.from) + 1];
    }
    for (std::size_t n = 0; n < nodes; ++n) {
        out.offset[n + 1] += out.offset[n];
    }
    out.node.resize(edges.size());
    out.kind.resize(edges.size());
    std::vector<std::uint32_t> next(out.offset.begin(), out.offset.end() - 1);
    for (const Edge& edge : edges) {
        const std::uint32_t slot = next[reverse ? edge.to : edge.from]++;
        out.node[slot] = reverse ? edge.from : edge.to;
        out.kind[slot] = edge.kind;
    }
    return out;
}

class Builder {
public:
    Builder(const json::Value& root, std::string_view top) { select_module(root, top); }

    Netlist build() {
        const json::Value* cells = module_->find("cells");
        const json::Value* ports = module_->find("ports");
        if (cells != nullptr && cells->is_object()) {
            for (const auto& [cell_name, cell] : cells->as_object()) {
                add_cell(cell_name, cell);
            }
        }
        out_.cell_count = out_.size();
        if (ports != nullptr && ports->is_object()) {
            for (const auto& [port_name, port] : ports->as_object()) {
                add_port(port_name, port);
            }
        }
        read_signals();
        connect();
        report();
        return std::move(out_);
    }

private:
    void select_module(const json::Value& root, std::string_view top) {
        const json::Value* modules = root.find("modules");
        if (modules == nullptr || !modules->is_object() || modules->as_object().empty()) {
            throw NetlistError("no modules found; expected Yosys write_json output");
        }
        const json::Value::Object& list = modules->as_object();
        for (const auto& [module_name, module] : list) {
            module_names_.push_back(module_name);
            const json::Value* attributes = module.find("attributes");
            const bool marked = attributes != nullptr && any_bit_set(attributes->find("top"));
            if ((top.empty() && marked) || (!top.empty() && module_name == top)) {
                module_ = &module;
                out_.top = module_name;
            }
        }
        if (module_ == nullptr && top.empty() && list.size() == 1) {
            module_ = &list.front().second;
            out_.top = list.front().first;
        }
        if (module_ == nullptr) {
            throw NetlistError(top.empty() ? "several modules and none is marked top; pass --top"
                                           : "module '" + std::string(top) + "' is not in the netlist");
        }
    }

    NodeId add_node(const std::string& node_name, std::string node_type, NodeKind kind) {
        const auto id = static_cast<NodeId>(out_.size());
        out_.name.push_back(node_name);
        out_.type.push_back(std::move(node_type));
        out_.kind.push_back(kind);
        return id;
    }

    void drive(const json::Value& bit, NodeId node) {
        if (!bit.is_int()) {
            return;  // constant
        }
        const std::int64_t id = bit.as_int();
        if (id < 0 || id >= std::numeric_limits<std::int32_t>::max()) {
            throw NetlistError("bit id out of range");
        }
        const auto index = static_cast<std::size_t>(id);
        if (index >= out_.bit_driver.size()) {
            out_.bit_driver.resize(index + 1, kNoNode);
        }
        if (out_.bit_driver[index] != kNoNode && out_.bit_driver[index] != node) {
            ++multiple_drivers_;
            return;
        }
        out_.bit_driver[index] = node;
    }

    void read(const json::Value& bit, NodeId node, EdgeKind kind) {
        if (!bit.is_int()) {
            return;
        }
        const std::int64_t id = bit.as_int();
        if (id < 0 || id >= std::numeric_limits<std::int32_t>::max()) {
            throw NetlistError("bit id out of range");
        }
        sinks_.push_back({static_cast<std::int32_t>(id), node, kind});
    }

    void add_cell(const std::string& cell_name, const json::Value& cell) {
        const json::Value* type_value = cell.find("type");
        const std::string type = type_value != nullptr && type_value->is_string() ? type_value->as_string() : "";
        const json::Value* parameters = cell.find("parameters");
        const CellClass cls = classify(type, parameters);
        const NodeId node = add_node(cell_name, type, cls.kind);
        out_.cell_by_name.emplace(cell_name, node);

        if (std::find(module_names_.begin(), module_names_.end(), type) != module_names_.end()) {
            ++instances_;
        }
        if (cls.kind == NodeKind::Memory && parameters != nullptr) {
            const json::Value* memid = parameters->find("MEMID");
            if (memid != nullptr && memid->is_string()) {
                const bool writes = starts_with(type, "$memwr") || starts_with(type, "$meminit");
                (writes ? mem_writers_ : mem_readers_)[memid->as_string()].push_back(node);
            }
        }

        const json::Value* connections = cell.find("connections");
        if (connections == nullptr || !connections->is_object()) {
            return;
        }
        const json::Value* directions = cell.find("port_directions");
        for (const auto& [port, bits] : connections->as_object()) {
            if (!bits.is_array()) {
                continue;
            }
            const json::Value* direction = directions != nullptr ? directions->find(port) : nullptr;
            if (direction == nullptr || !direction->is_string()) {
                ++unknown_directions_;
                continue;
            }
            const std::string& dir = direction->as_string();
            const EdgeKind kind = input_kind(cls, port);
            for (const json::Value& bit : bits.as_array()) {
                if (dir == "output" || dir == "inout") {
                    drive(bit, node);
                }
                if (dir == "input" || dir == "inout") {
                    read(bit, node, kind);
                }
            }
        }
    }

    void add_port(const std::string& port_name, const json::Value& port) {
        const json::Value* direction = port.find("direction");
        const json::Value* bits = port.find("bits");
        if (direction == nullptr || !direction->is_string() || bits == nullptr || !bits->is_array()) {
            throw NetlistError("port '" + port_name + "' has no direction or bits");
        }
        const bool is_output = direction->as_string() == "output";
        const NodeId node = add_node(port_name, is_output ? "$output" : "$input", is_output ? NodeKind::Output : NodeKind::Input);
        Signal signal;
        for (const json::Value& bit : bits->as_array()) {
            if (is_output) {
                read(bit, node, EdgeKind::Sampled);
            } else {
                drive(bit, node);
            }
            signal.bits.push_back(bit.is_int() ? static_cast<std::int32_t>(bit.as_int()) : -1);
        }
        out_.signals.emplace(port_name, std::move(signal));
    }

    void read_signals() {
        const json::Value* netnames = module_->find("netnames");
        if (netnames == nullptr || !netnames->is_object()) {
            return;
        }
        for (const auto& [net_name, net] : netnames->as_object()) {
            const json::Value* bits = net.find("bits");
            if (bits == nullptr || !bits->is_array()) {
                continue;
            }
            Signal signal;
            for (const json::Value& bit : bits->as_array()) {
                signal.bits.push_back(bit.is_int() ? static_cast<std::int32_t>(bit.as_int()) : -1);
            }
            if (const json::Value* offset = net.find("offset"); offset != nullptr && offset->is_int()) {
                signal.offset = static_cast<std::int32_t>(offset->as_int());
            }
            if (const json::Value* upto = net.find("upto"); upto != nullptr && upto->is_int()) {
                signal.upto = upto->as_int() != 0;
            }
            out_.signals.insert_or_assign(net_name, std::move(signal));
        }
    }

    void connect() {
        std::vector<Edge> edges;
        edges.reserve(sinks_.size());
        for (const Sink& sink : sinks_) {
            const auto index = static_cast<std::size_t>(sink.bit);
            const NodeId driver = index < out_.bit_driver.size() ? out_.bit_driver[index] : kNoNode;
            if (driver == kNoNode) {
                ++undriven_;
                continue;
            }
            edges.push_back({driver, sink.node, sink.kind});
        }
        // A memory's contents link its write ports to its read ports without a net.
        for (const auto& [memid, writers] : mem_writers_) {
            const auto readers = mem_readers_.find(memid);
            if (readers == mem_readers_.end()) {
                continue;
            }
            for (const NodeId writer : writers) {
                for (const NodeId reader : readers->second) {
                    edges.push_back({writer, reader, EdgeKind::Sampled});
                }
            }
        }
        // One edge per node pair, keeping the strongest use among its bits.
        std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
            return std::tie(a.from, a.to, b.kind) < std::tie(b.from, b.to, a.kind);
        });
        edges.erase(std::unique(edges.begin(), edges.end(),
                                [](const Edge& a, const Edge& b) { return a.from == b.from && a.to == b.to; }),
                    edges.end());
        out_.fanout = make_adjacency(edges, out_.size(), false);
        out_.fanin = make_adjacency(edges, out_.size(), true);
    }

    void report() {
        if (instances_ > 0) {
            out_.warnings.push_back(std::to_string(instances_) +
                                    " cell(s) instantiate other modules and are treated as opaque combinational "
                                    "cells; run `flatten` before `write_json`");
        }
        if (unknown_directions_ > 0) {
            out_.warnings.push_back(std::to_string(unknown_directions_) +
                                    " cell port(s) have no direction and were ignored");
        }
        if (multiple_drivers_ > 0) {
            out_.warnings.push_back(std::to_string(multiple_drivers_) +
                                    " bit(s) have more than one driver; the first was kept");
        }
        if (undriven_ > 0) {
            out_.warnings.push_back(std::to_string(undriven_) + " input bit(s) read a net that nothing drives");
        }
    }

    const json::Value* module_ = nullptr;
    Netlist out_;
    std::vector<std::string> module_names_;
    std::vector<Sink> sinks_;
    std::unordered_map<std::string, std::vector<NodeId>> mem_writers_;
    std::unordered_map<std::string, std::vector<NodeId>> mem_readers_;
    std::size_t instances_ = 0;
    std::size_t unknown_directions_ = 0;
    std::size_t multiple_drivers_ = 0;
    std::size_t undriven_ = 0;
};

void add_drivers(const Netlist& netlist, std::int32_t bit, std::vector<NodeId>& out) {
    if (bit < 0 || static_cast<std::size_t>(bit) >= netlist.bit_driver.size()) {
        return;
    }
    const NodeId driver = netlist.bit_driver[static_cast<std::size_t>(bit)];
    if (driver != kNoNode) {
        out.push_back(driver);
    }
}

}  // namespace

std::size_t Netlist::count(NodeKind wanted) const {
    return static_cast<std::size_t>(std::count(kind.begin(), kind.end(), wanted));
}

Netlist build_netlist(const json::Value& root, std::string_view top) {
    return Builder(root, top).build();
}

Netlist load_netlist(const std::string& path, std::string_view top) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw NetlistError("cannot open " + path);
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return build_netlist(json::parse(text), top);
}

std::vector<NodeId> resolve_signal(const Netlist& netlist, std::string_view spec) {
    std::vector<NodeId> drivers;
    auto found = netlist.signals.find(std::string(spec));
    if (found != netlist.signals.end()) {
        for (const std::int32_t bit : found->second.bits) {
            add_drivers(netlist, bit, drivers);
        }
    } else {
        const std::size_t open = spec.rfind('[');
        if (open == std::string_view::npos || spec.back() != ']') {
            throw NetlistError("unknown signal '" + std::string(spec) + "'");
        }
        found = netlist.signals.find(std::string(spec.substr(0, open)));
        std::int32_t index = 0;
        const char* first = spec.data() + open + 1;
        const char* last = spec.data() + spec.size() - 1;
        const auto parsed = std::from_chars(first, last, index);
        if (found == netlist.signals.end() || parsed.ec != std::errc() || parsed.ptr != last) {
            throw NetlistError("unknown signal '" + std::string(spec) + "'");
        }
        const Signal& signal = found->second;
        const auto width = static_cast<std::int32_t>(signal.bits.size());
        const std::int32_t position = signal.upto ? signal.offset + width - 1 - index : index - signal.offset;
        if (position < 0 || position >= width) {
            throw NetlistError("index out of range in '" + std::string(spec) + "'");
        }
        add_drivers(netlist, signal.bits[static_cast<std::size_t>(position)], drivers);
    }
    std::sort(drivers.begin(), drivers.end());
    drivers.erase(std::unique(drivers.begin(), drivers.end()), drivers.end());
    return drivers;
}

}  // namespace ctnet
