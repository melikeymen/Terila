#pragma once

#include "data/registry_data.hpp"
#include "world/advancements.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace terila::commands {

    // The words completing a line would offer, and the span of the line they replace.
    struct Completion {
        std::size_t start = 0;
        std::size_t length = 0;
        std::vector<std::string> values;
    };

    namespace detail {

        inline bool starts_with(std::string_view text, std::string_view prefix) {
            return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
        }

        struct Word {
            std::string_view text;
            std::size_t at = 0;
        };

        // The line split at its spaces with the position of every word kept, plus an empty
        // word after a trailing space, because that is the one being typed.
        inline std::string lowered(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (const char c : text) {
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            return out;
        }

        // A resource location prefix matches at the start or after a path separator.
        inline bool matches_segment(std::string_view pattern, std::string_view value) {
            std::size_t at = 0;
            while (at + pattern.size() <= value.size()) {
                if (value.compare(at, pattern.size(), pattern) == 0) {
                    return true;
                }
                const auto splitter = value.find_first_of("._/", at);
                if (splitter == std::string_view::npos) {
                    return false;
                }
                at = splitter + 1;
            }
            return false;
        }

        inline std::vector<Word> words_of(std::string_view line) {
            std::vector<Word> words;
            std::size_t pos = 0;
            while (true) {
                const std::size_t space = line.find(' ', pos);
                const std::size_t end = space == std::string_view::npos ? line.size() : space;
                words.push_back(Word{ line.substr(pos, end - pos), pos });
                if (space == std::string_view::npos) {
                    break;
                }
                pos = space + 1;
            }
            return words;
        }

    } // namespace detail

    // Matches a mob effect id against the typed word, with or without its namespace.
    inline Completion suggest_effect(const data::RegistryData::ComponentIds& effects,
        std::string_view line) {
        Completion done;

        std::string_view text = line;
        std::size_t base = 0;
        if (!text.empty() && text.front() == '/') {
            text.remove_prefix(1);
            base = 1;
        }

        const auto words = detail::words_of(text);
        const auto& typed = words.back();
        done.start = base + typed.at;
        done.length = typed.text.size();

        // /effect give <targets> <effect> and /effect clear <targets> <effect>.
        const std::size_t index = words.size() - 1;
        if (index != 3 || words[0].text != "effect" ||
            (words[1].text != "give" && words[1].text != "clear")) {
            return done;
        }

        const std::string prefix = detail::lowered(typed.text);
        const bool qualified = prefix.find(':') != std::string::npos;
        for (const auto& [id, value] : effects) {
            (void)value;
            const std::string name = detail::lowered(id);
            const auto colon = name.find(':');
            const std::string_view path = colon == std::string::npos
                ? std::string_view(name)
                : std::string_view(name).substr(colon + 1);
            const bool matches = qualified
                ? detail::matches_segment(prefix, name)
                : (detail::matches_segment(prefix, name.substr(0, colon)) ||
                   detail::matches_segment(prefix, path));
            if (matches) {
                done.values.push_back(id);
            }
        }
        std::sort(done.values.begin(), done.values.end());
        return done;
    }

    inline Completion suggest_advancement(const world::advancements::Tree& tree,
        std::string_view line) {
        Completion done;

        std::string_view text = line;
        std::size_t base = 0;
        if (!text.empty() && text.front() == '/') {
            text.remove_prefix(1);
            base = 1;
        }

        const auto words = detail::words_of(text);
        const auto& typed = words.back();
        done.start = base + typed.at;
        done.length = typed.text.size();

        // /advancement <grant|revoke> <targets> <everything|only|from|until|through> [id]
        // [criterion]: the words after the opening are the ones only the server knows.
        const std::size_t index = words.size() - 1;
        if (index < 4 || words[0].text != "advancement" ||
            (words[1].text != "grant" && words[1].text != "revoke") ||
            words[3].text == "everything") {
            return done;
        }

        if (index == 4) {
            for (const auto& advancement : tree.all()) {
                if (detail::starts_with(advancement.id, typed.text)) {
                    done.values.push_back(advancement.id);
                }
            }
            std::sort(done.values.begin(), done.values.end());
            return done;
        }

        if (index == 5 && words[3].text == "only") {
            const auto* advancement = tree.find(words[4].text);
            if (advancement == nullptr) {
                return done;
            }
            for (const auto& criterion : advancement->criteria) {
                if (detail::starts_with(criterion.name, typed.text)) {
                    done.values.push_back(criterion.name);
                }
            }
        }
        return done;
    }

    // The words /advancement and /effect offer come from the server: the advancement ids
    // live in the pack and the effect ids in the registry. Everything else the client
    // completes from the tree it was handed, its literals included.
    inline Completion suggest_command(std::string_view line,
        const world::advancements::Tree* tree,
        const data::RegistryData::ComponentIds& effects) {
        std::string_view text = line;
        if (!text.empty() && text.front() == '/') {
            text.remove_prefix(1);
        }
        const auto words = detail::words_of(text);
        if (!words.empty() && words[0].text == "effect") {
            return suggest_effect(effects, line);
        }
        if (tree == nullptr) {
            return Completion{};
        }
        return suggest_advancement(*tree, line);
    }

} // namespace terila::commands
