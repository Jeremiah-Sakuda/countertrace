// Builds small Yosys-style JSON netlists for tests, so each test states its
// circuit in a few lines and still goes through the real parser and loader.
#pragma once

#include <cstddef>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "ctnet/json.hpp"
#include "ctnet/netlist.hpp"

namespace ctnet::test {

using Pins = std::vector<std::pair<std::string, std::vector<int>>>;

class Mini {
public:
    explicit Mini(std::string module = "top") : module_(std::move(module)) {}

    Mini& input(const std::string& name, const std::vector<int>& bits) { return port(name, "input", bits); }
    Mini& output(const std::string& name, const std::vector<int>& bits) { return port(name, "output", bits); }

    Mini& cell(const std::string& name, const std::string& type, const Pins& inputs, const Pins& outputs,
               const std::string& parameters = "{}") {
        std::string directions;
        std::string connections;
        for (const auto* pins : {&inputs, &outputs}) {
            for (const auto& [pin, bits] : *pins) {
                const std::string comma = directions.empty() ? "" : ", ";
                directions += comma + "\"" + pin + "\": \"" + (pins == &inputs ? "input" : "output") + "\"";
                connections += comma + "\"" + pin + "\": " + list(bits);
            }
        }
        cells_ += std::string(cells_.empty() ? "" : ", ") + "\"" + json::escape(name) + "\": {\"type\": \"" +
                  json::escape(type) + "\", \"parameters\": " + parameters + ", \"port_directions\": {" + directions +
                  "}, \"connections\": {" + connections + "}}";
        return *this;
    }

    // A two-input combinational gate.
    Mini& gate(const std::string& name, int a, int b, int y) {
        return cell(name, "$and", {{"A", {a}}, {"B", {b}}}, {{"Y", {y}}});
    }

    // A one-input combinational cell.
    Mini& buf(const std::string& name, int a, int y) { return cell(name, "$not", {{"A", {a}}}, {{"Y", {y}}}); }

    // A D flip-flop.
    Mini& flop(const std::string& name, int clk, int d, int q) {
        return cell(name, "$dff", {{"CLK", {clk}}, {"D", {d}}}, {{"Q", {q}}});
    }

    Mini& net(const std::string& name, const std::vector<int>& bits, const std::string& extra = "") {
        nets_ += std::string(nets_.empty() ? "" : ", ") + "\"" + name + "\": {\"bits\": " + list(bits) + extra + "}";
        return *this;
    }

    [[nodiscard]] std::string text() const {
        return "{\"creator\": \"mini\", \"modules\": {\"" + module_ + "\": {\"attributes\": {\"top\": " + top_ +
               "}, \"ports\": {" + ports_ + "}, \"cells\": {" + cells_ + "}, \"netnames\": {" + nets_ + "}}}}";
    }

    [[nodiscard]] Netlist build() const { return build_netlist(json::parse(text())); }

private:
    // Negative numbers stand for constant bits.
    static std::string list(const std::vector<int>& bits) {
        std::string out = "[";
        for (std::size_t i = 0; i < bits.size(); ++i) {
            out += (i == 0 ? "" : ", ") + (bits[i] < 0 ? std::string("\"0\"") : std::to_string(bits[i]));
        }
        return out + "]";
    }

    Mini& port(const std::string& name, const std::string& direction, const std::vector<int>& bits) {
        ports_ += std::string(ports_.empty() ? "" : ", ") + "\"" + name + "\": {\"direction\": \"" + direction +
                  "\", \"bits\": " + list(bits) + "}";
        return *this;
    }

    std::string module_;
    std::string top_ = "\"00000000000000000000000000000001\"";
    std::string ports_;
    std::string cells_;
    std::string nets_;
};

inline NodeId node(const Netlist& netlist, const std::string& name) {
    const auto found = netlist.cell_by_name.find(name);
    return found == netlist.cell_by_name.end() ? kNoNode : found->second;
}

inline std::vector<std::string> names(const Netlist& netlist, const std::vector<NodeId>& nodes) {
    std::vector<std::string> out;
    out.reserve(nodes.size());
    for (const NodeId id : nodes) {
        out.push_back(netlist.name[id]);
    }
    return out;
}

}  // namespace ctnet::test
