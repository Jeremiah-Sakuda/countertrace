// Minimal JSON reader for Yosys `write_json` output.
//
// Objects keep their members in file order so that node numbering, and
// therefore every report, is deterministic for a given netlist file.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ctnet::json {

class ParseError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Value {
    using Array = std::vector<Value>;
    using Member = std::pair<std::string, Value>;
    using Object = std::vector<Member>;

    std::variant<std::monostate, bool, std::int64_t, double, std::string, Array, Object> data;

    [[nodiscard]] bool is_null() const { return std::holds_alternative<std::monostate>(data); }
    [[nodiscard]] bool is_int() const { return std::holds_alternative<std::int64_t>(data); }
    [[nodiscard]] bool is_string() const { return std::holds_alternative<std::string>(data); }
    [[nodiscard]] bool is_array() const { return std::holds_alternative<Array>(data); }
    [[nodiscard]] bool is_object() const { return std::holds_alternative<Object>(data); }

    [[nodiscard]] std::int64_t as_int() const { return std::get<std::int64_t>(data); }
    [[nodiscard]] const std::string& as_string() const { return std::get<std::string>(data); }
    [[nodiscard]] const Array& as_array() const { return std::get<Array>(data); }
    [[nodiscard]] const Object& as_object() const { return std::get<Object>(data); }

    // Member lookup by key; nullptr when this is not an object or the key is absent.
    [[nodiscard]] const Value* find(std::string_view key) const;
};

// Parses one JSON document. Throws ParseError with a line and column on bad input.
[[nodiscard]] Value parse(std::string_view text);

// Escapes a string for embedding between double quotes in JSON output.
[[nodiscard]] std::string escape(std::string_view text);

}  // namespace ctnet::json
