#pragma once

#include "world/advancements.hpp"

#include <algorithm>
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

    // Only the advancement command asks the server for its words: the ids live in the pack
    // and, once one is named, so do its criteria. Everything else the client completes from
    // the tree it was handed, its five literals included.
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

} // namespace terila::commands
