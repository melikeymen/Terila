#pragma once

// Small readers over simdjson's DOM, for the data files the server reads at startup. simdjson
// only reads, so nothing here builds JSON text. A document and the parser that owns its buffer
// travel together: the element tree points into that buffer and must not outlive it.

#include <simdjson.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::data::json {

    class Document {
    public:
        Document() = default;
        Document(const Document&) = delete;
        Document& operator=(const Document&) = delete;

        bool load_text(std::string_view text, std::string& error) {
            const simdjson::padded_string padded{ text };
            const auto code = parser_.parse(padded).get(root_);
            if (code != simdjson::SUCCESS) {
                error = simdjson::error_message(code);
                return false;
            }
            return true;
        }

        bool load_file(const std::filesystem::path& path, std::string& error) {
            const auto code = parser_.load(path.string().c_str()).get(root_);
            if (code != simdjson::SUCCESS) {
                error = simdjson::error_message(code);
                return false;
            }
            return true;
        }

        simdjson::dom::element root() const noexcept { return root_; }

    private:
        simdjson::dom::parser parser_;
        simdjson::dom::element root_{};
    };

    inline bool has(simdjson::dom::element object, std::string_view key) {
        return object[key].error() == simdjson::SUCCESS;
    }

    // The member itself, or a null element when it is absent, so nested lookups can chain.
    inline simdjson::dom::element member(simdjson::dom::element object, std::string_view key) {
        simdjson::dom::element value{};
        if (object[key].get(value) != simdjson::SUCCESS) {
            return simdjson::dom::element{};
        }
        return value;
    }

    // A missing member, a null and a value of another type all leave the fallback in place.
    inline std::string string_or(simdjson::dom::element object, std::string_view key,
        std::string fallback = {}) {

        std::string_view value;
        if (object[key].get_string().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return std::string(value);
    }

    inline double number_or(simdjson::dom::element object, std::string_view key, double fallback) {
        double value = 0.0;
        if (object[key].get_double().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline std::int64_t integer_or(simdjson::dom::element object, std::string_view key,
        std::int64_t fallback) {

        std::int64_t value = 0;
        if (object[key].get_int64().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline bool bool_or(simdjson::dom::element object, std::string_view key, bool fallback) {
        bool value = false;
        if (object[key].get_bool().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline simdjson::dom::array array_or_empty(simdjson::dom::element object,
        std::string_view key, bool& found) {

        simdjson::dom::array value;
        found = object[key].get_array().get(value) == simdjson::SUCCESS;
        return value;
    }

    // One JSON string literal, quotes included. simdjson reads only, so the few files the
    // server writes build their text from this and plain concatenation.
    inline std::string quote(std::string_view text) {
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('"');
        for (const char c : text) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    constexpr char digits[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(digits[(c >> 4) & 0xF]);
                    out.push_back(digits[c & 0xF]);
                }
                else {
                    out.push_back(c);
                }
            }
        }
        out.push_back('"');
        return out;
    }

    // A missing member reads as an empty value: every accessor then answers its fallback, so
    // a loader can walk an optional part of the file without a check at each step.
    class Value {
    public:
        Value() = default;

        Value(simdjson::dom::element element, bool valid) noexcept
            : element_(element), valid_(valid) {}

        bool valid() const noexcept { return valid_; }
        explicit operator bool() const noexcept { return valid_; }

        bool is_object() const noexcept { return valid_ && element_.is_object(); }
        bool is_array() const noexcept { return valid_ && element_.is_array(); }
        bool is_null() const noexcept {
            return !valid_ || element_.is_null();
        }
        bool is_string() const noexcept {
            return valid_ && element_.type() == simdjson::dom::element_type::STRING;
        }

        Value operator[](std::string_view key) const noexcept {
            if (!valid_) return Value{};
            return Value{ member(element_, key), has(element_, key) };
        }

        std::size_t size() const noexcept {
            if (!valid_) return 0;
            simdjson::dom::array array;
            if (element_.get_array().get(array) == simdjson::SUCCESS) return array.size();
            simdjson::dom::object object;
            if (element_.get_object().get(object) == simdjson::SUCCESS) return object.size();
            return 0;
        }

        Value at(std::size_t index) const {
            simdjson::dom::array array;
            if (!valid_ || element_.get_array().get(array) != simdjson::SUCCESS) return Value{};
            std::size_t seen = 0;
            for (simdjson::dom::element child : array) {
                if (seen++ == index) return Value{ child, true };
            }
            return Value{};
        }

        std::vector<Value> items() const {
            std::vector<Value> out;
            simdjson::dom::array array;
            if (!valid_ || element_.get_array().get(array) != simdjson::SUCCESS) return out;
            for (simdjson::dom::element child : array) {
                out.emplace_back(child, true);
            }
            return out;
        }

        // Every member as {key, value}, for the objects whose keys are data.
        std::vector<std::pair<std::string, Value>> members() const {
            std::vector<std::pair<std::string, Value>> out;
            simdjson::dom::object object;
            if (!valid_ || element_.get_object().get(object) != simdjson::SUCCESS) return out;
            for (const auto& field : object) {
                out.emplace_back(std::string(field.key), Value{ field.value, true });
            }
            return out;
        }

        std::string text(std::string fallback = {}) const {
            std::string_view out;
            if (!valid_ || element_.get_string().get(out) != simdjson::SUCCESS) {
                return fallback;
            }
            return std::string(out);
        }

        double number(double fallback = 0.0) const {
            double out = 0.0;
            if (!valid_ || element_.get_double().get(out) != simdjson::SUCCESS) return fallback;
            return out;
        }

        std::int64_t integer(std::int64_t fallback = 0) const {
            std::int64_t out = 0;
            if (!valid_ || element_.get_int64().get(out) != simdjson::SUCCESS) return fallback;
            return out;
        }

        bool boolean(bool fallback = false) const {
            bool out = false;
            if (!valid_ || element_.get_bool().get(out) != simdjson::SUCCESS) return fallback;
            return out;
        }

        simdjson::dom::element element() const noexcept { return element_; }

    private:
        simdjson::dom::element element_{};
        bool valid_ = false;
    };

} // namespace terila::data::json
