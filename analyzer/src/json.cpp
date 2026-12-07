#include "ctnet/json.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <system_error>

namespace ctnet::json {

namespace {

constexpr int kMaxDepth = 256;

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Value document() {
        Value value = parse_value(0);
        skip_space();
        if (pos_ != text_.size()) {
            fail("unexpected text after the document");
        }
        return value;
    }

private:
    [[noreturn]] void fail(const std::string& message) const {
        std::size_t line = 1;
        std::size_t column = 1;
        for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
            if (text_[i] == '\n') {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        throw ParseError("JSON error at line " + std::to_string(line) + ", column " + std::to_string(column) + ": " +
                         message);
    }

    void skip_space() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c != ' ' && c != '\n' && c != '\t' && c != '\r') {
                break;
            }
            ++pos_;
        }
    }

    [[nodiscard]] char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }

    void expect(char c) {
        if (peek() != c) {
            fail(std::string("expected '") + c + "'");
        }
        ++pos_;
    }

    void expect_word(std::string_view word) {
        if (text_.substr(pos_, word.size()) != word) {
            fail("invalid literal");
        }
        pos_ += word.size();
    }

    Value parse_value(int depth) {
        if (depth > kMaxDepth) {
            fail("nesting is too deep");
        }
        skip_space();
        switch (peek()) {
        case '{':
            return parse_object(depth);
        case '[':
            return parse_array(depth);
        case '"':
            return Value{parse_string()};
        case 't':
            expect_word("true");
            return Value{true};
        case 'f':
            expect_word("false");
            return Value{false};
        case 'n':
            expect_word("null");
            return Value{};
        default:
            return parse_number();
        }
    }

    Value parse_object(int depth) {
        expect('{');
        Value::Object members;
        skip_space();
        if (peek() == '}') {
            ++pos_;
            return Value{std::move(members)};
        }
        while (true) {
            skip_space();
            if (peek() != '"') {
                fail("expected a member name");
            }
            std::string key = parse_string();
            skip_space();
            expect(':');
            members.emplace_back(std::move(key), parse_value(depth + 1));
            skip_space();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            expect('}');
            return Value{std::move(members)};
        }
    }

    Value parse_array(int depth) {
        expect('[');
        Value::Array items;
        skip_space();
        if (peek() == ']') {
            ++pos_;
            return Value{std::move(items)};
        }
        while (true) {
            items.push_back(parse_value(depth + 1));
            skip_space();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            expect(']');
            return Value{std::move(items)};
        }
    }

    unsigned parse_hex4() {
        if (text_.size() - pos_ < 4) {
            fail("truncated \\u escape");
        }
        unsigned code = 0;
        const char* first = text_.data() + pos_;
        const auto result = std::from_chars(first, first + 4, code, 16);
        if (result.ec != std::errc() || result.ptr != first + 4) {
            fail("invalid \\u escape");
        }
        pos_ += 4;
        return code;
    }

    static void append_utf8(std::string& out, unsigned code) {
        const auto byte = [](unsigned value) { return static_cast<char>(static_cast<unsigned char>(value)); };
        if (code < 0x80U) {
            out += byte(code);
        } else if (code < 0x800U) {
            out += byte(0xC0U | (code >> 6U));
            out += byte(0x80U | (code & 0x3FU));
        } else if (code < 0x10000U) {
            out += byte(0xE0U | (code >> 12U));
            out += byte(0x80U | ((code >> 6U) & 0x3FU));
            out += byte(0x80U | (code & 0x3FU));
        } else {
            out += byte(0xF0U | (code >> 18U));
            out += byte(0x80U | ((code >> 12U) & 0x3FU));
            out += byte(0x80U | ((code >> 6U) & 0x3FU));
            out += byte(0x80U | (code & 0x3FU));
        }
    }

    void parse_escape(std::string& out) {
        const char c = peek();
        ++pos_;
        switch (c) {
        case '"':
        case '\\':
        case '/':
            out += c;
            break;
        case 'b':
            out += '\b';
            break;
        case 'f':
            out += '\f';
            break;
        case 'n':
            out += '\n';
            break;
        case 'r':
            out += '\r';
            break;
        case 't':
            out += '\t';
            break;
        case 'u': {
            unsigned code = parse_hex4();
            if (code >= 0xD800 && code <= 0xDBFF) {
                if (text_.substr(pos_, 2) != "\\u") {
                    fail("unpaired surrogate");
                }
                pos_ += 2;
                const unsigned low = parse_hex4();
                if (low < 0xDC00 || low > 0xDFFF) {
                    fail("unpaired surrogate");
                }
                code = 0x10000U + ((code - 0xD800U) << 10U) + (low - 0xDC00U);
            } else if (code >= 0xDC00 && code <= 0xDFFF) {
                fail("unpaired surrogate");
            }
            append_utf8(out, code);
            break;
        }
        default:
            --pos_;
            fail("invalid escape");
        }
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        while (true) {
            // Copy the run of ordinary characters in one step.
            const std::size_t start = pos_;
            while (pos_ < text_.size() && text_[pos_] != '"' && text_[pos_] != '\\' &&
                   static_cast<unsigned char>(text_[pos_]) >= 0x20) {
                ++pos_;
            }
            out.append(text_, start, pos_ - start);
            if (pos_ >= text_.size()) {
                fail("unterminated string");
            }
            const char c = text_[pos_];
            if (c == '"') {
                ++pos_;
                return out;
            }
            if (c != '\\') {
                fail("control character in string");
            }
            ++pos_;
            parse_escape(out);
        }
    }

    Value parse_number() {
        const std::size_t start = pos_;
        bool integral = true;
        if (peek() == '-') {
            ++pos_;
        }
        const std::size_t digits = pos_;
        while (peek() >= '0' && peek() <= '9') {
            ++pos_;
        }
        if (pos_ == digits) {
            pos_ = start;
            fail("expected a value");
        }
        if (text_[digits] == '0' && pos_ - digits > 1) {
            pos_ = start;
            fail("leading zero in number");
        }
        if (peek() == '.') {
            integral = false;
            ++pos_;
            const std::size_t fraction = pos_;
            while (peek() >= '0' && peek() <= '9') {
                ++pos_;
            }
            if (pos_ == fraction) {
                fail("expected digits after the decimal point");
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            integral = false;
            ++pos_;
            if (peek() == '+' || peek() == '-') {
                ++pos_;
            }
            const std::size_t exponent = pos_;
            while (peek() >= '0' && peek() <= '9') {
                ++pos_;
            }
            if (pos_ == exponent) {
                fail("expected digits in the exponent");
            }
        }
        const char* first = text_.data() + start;
        const char* last = text_.data() + pos_;
        if (integral) {
            std::int64_t number = 0;
            const auto result = std::from_chars(first, last, number);
            if (result.ec == std::errc() && result.ptr == last) {
                return Value{number};
            }
        }
        // Out-of-range integers and real numbers. strtod needs a terminated copy.
        const std::string copy(first, last);
        return Value{std::strtod(copy.c_str(), nullptr)};
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

}  // namespace

const Value* Value::find(std::string_view key) const {
    const auto* object = std::get_if<Object>(&data);
    if (object == nullptr) {
        return nullptr;
    }
    for (const Member& member : *object) {
        if (member.first == key) {
            return &member.second;
        }
    }
    return nullptr;
}

Value parse(std::string_view text) {
    return Parser(text).document();
}

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                static constexpr std::string_view kHex = "0123456789abcdef";
                const auto code = static_cast<unsigned char>(c);
                out += "\\u00";
                out += kHex[code >> 4U];
                out += kHex[code & 0xFU];
            } else {
                out += c;
            }
        }
    }
    return out;
}

}  // namespace ctnet::json
