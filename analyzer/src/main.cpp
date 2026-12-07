// ct-netlist: structural checks on a Yosys JSON netlist.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ctnet/analysis.hpp"
#include "ctnet/json.hpp"
#include "ctnet/netlist.hpp"

namespace {

using ctnet::NodeId;
using ctnet::NodeKind;

constexpr int kExitFindings = 1;
constexpr int kExitError = 2;

constexpr std::string_view kUsage = R"(usage: ct-netlist <command> <netlist.json> [options]

commands:
  report   size, combinational loops and logic depth (the default check)
  loops    combinational loops only
  depth    logic depth only
  cone     cone of influence of one or more signals or cells
  bench    time each stage on this netlist

options:
  --top NAME       module to analyze (default: the one Yosys marked top)
  --json           machine-readable output
  --max-depth N    report, depth: fail when any path is deeper than N cells
  --signal NAME    cone: signal to trace, `name` or `name[bit]`; repeatable
  --cell NAME      cone: cell to trace back from, such as an assertion; repeatable
  --comb-only      cone: stop at registers and memories
  --iters N        bench: repetitions (default 20)

exit status: 0 clean, 1 loops found or depth limit exceeded, 2 bad input
)";

struct Options {
    std::string command;
    std::string path;
    std::string top;
    std::vector<std::string> signals;
    std::vector<std::string> cells;
    std::optional<int> max_depth;
    int iters = 20;
    bool json = false;
    bool comb_only = false;
};

class UsageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

int parse_count(const std::string& flag, const std::string& text) {
    int value = 0;
    const char* last = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), last, value);
    if (parsed.ec != std::errc() || parsed.ptr != last || value < 0) {
        throw UsageError(flag + " needs a non-negative integer");
    }
    return value;
}

Options parse_options(const std::vector<std::string>& args) {
    Options options;
    std::vector<std::string> positional;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        const auto value = [&]() -> const std::string& {
            if (i + 1 >= args.size()) {
                throw UsageError(arg + " needs a value");
            }
            return args[++i];
        };
        if (arg == "--top") {
            options.top = value();
        } else if (arg == "--signal") {
            options.signals.push_back(value());
        } else if (arg == "--max-depth") {
            options.max_depth = parse_count(arg, value());
        } else if (arg == "--iters") {
            options.iters = std::max(1, parse_count(arg, value()));
        } else if (arg == "--json") {
            options.json = true;
        } else if (arg == "--cell") {
            options.cells.push_back(value());
        } else if (arg == "--comb-only") {
            options.comb_only = true;
        } else if (arg.rfind("--", 0) == 0) {
            throw UsageError("unknown option " + arg);
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.size() != 2) {
        throw UsageError("expected a command and a netlist file");
    }
    options.command = positional[0];
    options.path = positional[1];
    return options;
}

std::string json_string(std::string_view text) {
    return "\"" + ctnet::json::escape(text) + "\"";
}

std::string name_list(const ctnet::Netlist& netlist, const std::vector<NodeId>& nodes) {
    std::string out = "[";
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        out += (i == 0 ? "" : ", ") + json_string(netlist.name[nodes[i]]);
    }
    return out + "]";
}

std::string string_list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : ", ") + json_string(items[i]);
    }
    return out + "]";
}

std::string size_json(const ctnet::Netlist& netlist) {
    std::ostringstream out;
    out << "\"top\": " << json_string(netlist.top) << ", \"cells\": " << netlist.cell_count
        << ", \"flops\": " << netlist.count(NodeKind::Flop) << ", \"memory_cells\": " << netlist.count(NodeKind::Memory)
        << ", \"inputs\": " << netlist.count(NodeKind::Input) << ", \"outputs\": " << netlist.count(NodeKind::Output)
        << ", \"edges\": " << netlist.edge_count() << ", \"warnings\": " << string_list(netlist.warnings);
    return out.str();
}

void print_size(const ctnet::Netlist& netlist, const std::string& path) {
    std::cout << "design " << netlist.top << " (" << path << ")\n"
              << "  " << netlist.cell_count << " cells (" << netlist.count(NodeKind::Flop) << " flops, "
              << netlist.count(NodeKind::Memory) << " memory cells), " << netlist.count(NodeKind::Input)
              << " inputs, " << netlist.count(NodeKind::Output) << " outputs, " << netlist.edge_count() << " edges\n";
    for (const std::string& warning : netlist.warnings) {
        std::cout << "  warning: " << warning << "\n";
    }
}

std::string loops_json(const ctnet::Netlist& netlist, const std::vector<std::vector<NodeId>>& loops) {
    std::string out = "[";
    for (std::size_t i = 0; i < loops.size(); ++i) {
        out += (i == 0 ? "" : ", ") + name_list(netlist, loops[i]);
    }
    return out + "]";
}

void print_loops(const ctnet::Netlist& netlist, const std::vector<std::vector<NodeId>>& loops) {
    constexpr std::size_t kShown = 8;
    if (loops.empty()) {
        std::cout << "  combinational loops: none\n";
        return;
    }
    std::cout << "  combinational loops: " << loops.size() << "\n";
    for (const std::vector<NodeId>& loop : loops) {
        std::cout << "    loop of " << loop.size() << " cell(s):";
        for (std::size_t i = 0; i < loop.size() && i < kShown; ++i) {
            std::cout << " " << netlist.name[loop[i]];
        }
        std::cout << (loop.size() > kShown ? " ...\n" : "\n");
    }
}

std::string path_json(const ctnet::Netlist& netlist, const ctnet::LongestPath& path) {
    if (path.depth < 0) {
        return "null";
    }
    return "{\"depth\": " + std::to_string(path.depth) + ", \"path\": " + name_list(netlist, path.nodes) + "}";
}

std::string depth_json(const ctnet::Netlist& netlist, const ctnet::DepthReport& depth) {
    return std::string("{\"acyclic\": ") + (depth.acyclic ? "true" : "false") +
           ", \"unordered\": " + std::to_string(depth.unordered) + ", \"worst\": " + std::to_string(depth.worst().depth) +
           ", \"reg_to_reg\": " + path_json(netlist, depth.reg_to_reg) +
           ", \"in_to_reg\": " + path_json(netlist, depth.in_to_reg) +
           ", \"reg_to_out\": " + path_json(netlist, depth.reg_to_out) +
           ", \"in_to_out\": " + path_json(netlist, depth.in_to_out) + "}";
}

void print_depth(const ctnet::Netlist& netlist, const ctnet::DepthReport& depth) {
    const auto show = [](const ctnet::LongestPath& path) {
        return path.depth < 0 ? std::string("none") : std::to_string(path.depth);
    };
    std::cout << "  logic depth in cells: reg->reg " << show(depth.reg_to_reg) << ", in->reg " << show(depth.in_to_reg)
              << ", reg->out " << show(depth.reg_to_out) << ", in->out " << show(depth.in_to_out) << "\n";
    if (!depth.acyclic) {
        std::cout << "  " << depth.unordered << " node(s) on or after a loop were left out, so depth is a lower bound\n";
    }
    const ctnet::LongestPath& worst = depth.worst();
    if (worst.depth >= 0) {
        // Long paths are abbreviated here; --json carries every node.
        constexpr std::size_t kEnds = 4;
        const std::size_t count = worst.nodes.size();
        std::cout << "  deepest path (" << worst.depth << "):\n";
        for (std::size_t i = 0; i < count; ++i) {
            if (count > (2 * kEnds) + 1 && i == kEnds) {
                std::cout << "    ... " << count - (2 * kEnds) << " more cells ...\n";
                i = count - kEnds;
            }
            std::cout << "    " << netlist.name[worst.nodes[i]] << "  " << netlist.type[worst.nodes[i]] << "\n";
        }
    }
}

bool too_deep(const Options& options, const ctnet::DepthReport& depth) {
    return depth.worst().depth > options.max_depth.value_or(std::numeric_limits<int>::max());
}

int run_report(const Options& options, const ctnet::Netlist& netlist) {
    const bool want_loops = options.command != "depth";
    const bool want_depth = options.command != "loops";
    const std::vector<std::vector<NodeId>> loops =
        want_loops ? ctnet::find_combinational_loops(netlist) : std::vector<std::vector<NodeId>>{};
    const ctnet::DepthReport depth = want_depth ? ctnet::logic_depth(netlist) : ctnet::DepthReport{};
    const bool failed = !loops.empty() || (want_depth && too_deep(options, depth));
    if (options.json) {
        std::cout << "{" << size_json(netlist);
        if (want_loops) {
            std::cout << ", \"loops\": " << loops_json(netlist, loops);
        }
        if (want_depth) {
            std::cout << ", \"depth\": " << depth_json(netlist, depth);
        }
        std::cout << ", \"passed\": " << (failed ? "false" : "true") << "}\n";
    } else {
        print_size(netlist, options.path);
        if (want_loops) {
            print_loops(netlist, loops);
        }
        if (want_depth) {
            print_depth(netlist, depth);
            if (too_deep(options, depth)) {
                std::cout << "  depth " << depth.worst().depth << " exceeds the limit of "
                          << options.max_depth.value_or(0) << "\n";
            }
        }
    }
    return failed ? kExitFindings : 0;
}

int run_cone(const Options& options, const ctnet::Netlist& netlist) {
    if (options.signals.empty() && options.cells.empty()) {
        throw UsageError("cone needs at least one --signal or --cell");
    }
    std::vector<NodeId> roots;
    for (const std::string& signal : options.signals) {
        const std::vector<NodeId> drivers = ctnet::resolve_signal(netlist, signal);
        roots.insert(roots.end(), drivers.begin(), drivers.end());
    }
    for (const std::string& cell : options.cells) {
        const auto found = netlist.cell_by_name.find(cell);
        if (found == netlist.cell_by_name.end()) {
            throw ctnet::NetlistError("unknown cell '" + cell + "'");
        }
        roots.push_back(found->second);
    }
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    std::vector<std::string> targets = options.signals;
    targets.insert(targets.end(), options.cells.begin(), options.cells.end());
    const std::vector<NodeId> cone = ctnet::cone_of_influence(netlist, roots, !options.comb_only);
    std::vector<NodeId> cells;
    std::vector<NodeId> inputs;
    std::vector<NodeId> outside;
    std::vector<bool> inside(netlist.size(), false);
    for (const NodeId node : cone) {
        inside[node] = true;
        if (node < netlist.cell_count) {
            cells.push_back(node);
        } else if (netlist.kind[node] == NodeKind::Input) {
            inputs.push_back(node);
        }
    }
    for (NodeId node = 0; node < netlist.cell_count; ++node) {
        if (!inside[node]) {
            outside.push_back(node);
        }
    }
    if (options.json) {
        std::cout << "{\"top\": " << json_string(netlist.top) << ", \"signals\": " << string_list(options.signals)
                  << ", \"root_cells\": " << string_list(options.cells) << ", \"roots\": " << name_list(netlist, roots)
                  << ", \"through_state\": " << (options.comb_only ? "false" : "true")
                  << ", \"cells_total\": " << netlist.cell_count << ", \"cells_in_cone\": " << cells.size()
                  << ", \"cells\": " << name_list(netlist, cells) << ", \"inputs\": " << name_list(netlist, inputs)
                  << ", \"outside\": " << name_list(netlist, outside) << "}\n";
        return 0;
    }
    std::cout << "cone of influence in " << netlist.top << " for";
    for (const std::string& target : targets) {
        std::cout << " " << target;
    }
    std::cout << (options.comb_only ? " (single cycle)\n" : " (through registers)\n")
              << "  " << cells.size() << " of " << netlist.cell_count << " cells, " << inputs.size() << " inputs\n";
    for (const NodeId node : cells) {
        std::cout << "    " << netlist.name[node] << "  " << netlist.type[node] << "\n";
    }
    for (const NodeId node : inputs) {
        std::cout << "    " << netlist.name[node] << "  input\n";
    }
    return 0;
}

std::string read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw ctnet::NetlistError("cannot open " + path);
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Median wall time of `work` in milliseconds.
template <typename Work>
double time_ms(int iters, Work work) {
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(iters));
    for (int i = 0; i < iters; ++i) {
        const auto start = std::chrono::steady_clock::now();
        work();
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        samples.push_back(elapsed.count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

int run_bench(const Options& options) {
    const std::string text = read_file(options.path);
    ctnet::json::Value document;
    ctnet::Netlist netlist;
    std::size_t checksum = 0;  // keeps the optimizer from discarding results
    const double parse_ms = time_ms(options.iters, [&] { document = ctnet::json::parse(text); });
    const double build_ms = time_ms(options.iters, [&] { netlist = ctnet::build_netlist(document, options.top); });
    const double loops_ms =
        time_ms(options.iters, [&] { checksum += ctnet::find_combinational_loops(netlist).size(); });
    const double depth_ms = time_ms(
        options.iters, [&] { checksum += static_cast<std::size_t>(ctnet::logic_depth(netlist).worst().depth + 1); });
    std::vector<NodeId> outputs;
    for (auto node = static_cast<NodeId>(netlist.cell_count); node < netlist.size(); ++node) {
        if (netlist.kind[node] == NodeKind::Output) {
            outputs.push_back(node);
        }
    }
    const double cone_ms =
        time_ms(options.iters, [&] { checksum += ctnet::cone_of_influence(netlist, outputs).size(); });
    const double analysis_ms = loops_ms + depth_ms + cone_ms;
    const double total_ms = parse_ms + build_ms + analysis_ms;
    if (options.json) {
        std::cout << "{" << size_json(netlist) << ", \"bytes\": " << text.size() << ", \"iters\": " << options.iters
                  << ", \"parse_ms\": " << parse_ms << ", \"build_ms\": " << build_ms << ", \"loops_ms\": " << loops_ms
                  << ", \"depth_ms\": " << depth_ms << ", \"cone_ms\": " << cone_ms
                  << ", \"analysis_ms\": " << analysis_ms << ", \"total_ms\": " << total_ms << "}\n";
        return checksum == 0 && netlist.size() == 0 ? kExitError : 0;
    }
    print_size(netlist, options.path);
    std::cout << "  median of " << options.iters << " runs, milliseconds\n"
              << "    parse JSON (" << text.size() / 1024 << " KiB)  " << parse_ms << "\n"
              << "    build graph             " << build_ms << "\n"
              << "    loops (Tarjan SCC)      " << loops_ms << "\n"
              << "    logic depth             " << depth_ms << "\n"
              << "    cone of all outputs     " << cone_ms << "\n"
              << "    analyses together       " << analysis_ms << "\n"
              << "    end to end              " << total_ms << "\n";
    return checksum == 0 && netlist.size() == 0 ? kExitError : 0;
}

int run(const std::vector<std::string>& args) {
    const Options options = parse_options(args);
    if (options.command == "bench") {
        return run_bench(options);
    }
    if (options.command != "report" && options.command != "loops" && options.command != "depth" &&
        options.command != "cone") {
        throw UsageError("unknown command " + options.command);
    }
    const ctnet::Netlist netlist = ctnet::load_netlist(options.path, options.top);
    return options.command == "cone" ? run_cone(options, netlist) : run_report(options, netlist);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string> args(argv + 1, argv + argc);
        if (args.empty() || args[0] == "--help" || args[0] == "-h") {
            std::cout << kUsage;
            return args.empty() ? kExitError : 0;
        }
        return run(args);
    } catch (const UsageError& error) {
        std::cerr << "ct-netlist: " << error.what() << "\n\n" << kUsage;
    } catch (const std::exception& error) {
        std::cerr << "ct-netlist: " << error.what() << "\n";
    } catch (...) {
        std::cerr << "ct-netlist: unexpected failure\n";
    }
    return kExitError;
}
