// A line's words, and the matching the line and word comparisons share. For src/git only.
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace git {

struct Word {
    std::size_t offset = 0;
    std::size_t length = 0;
    bool space = false;
    bool letters = false;   // or digits
};
// Runs of letters and digits, runs of spaces, and every other character on its own.
std::vector<Word> wordsOf(const std::wstring& line);

// Pairs (i, j), both rising, whose weights come to the most; a weight of 0 is no pair. Takes a table of oldCount * newCount.
template <typename Weight, typename WeightOf>
std::vector<std::pair<std::size_t, std::size_t>> heaviest(std::size_t oldCount, std::size_t newCount, const WeightOf& weightOf) {
    const std::size_t width = newCount + 1;
    std::vector<Weight> best((oldCount + 1) * width, Weight{});   // from (i, j) to the end
    for (std::size_t i = oldCount; i-- > 0;) {
        for (std::size_t j = newCount; j-- > 0;) {
            const Weight down = best[(i + 1) * width + j];
            const Weight right = best[i * width + j + 1];
            Weight most = down > right ? down : right;
            const Weight weight = weightOf(i, j);
            if (weight > Weight{} && weight + best[(i + 1) * width + j + 1] >= most) {
                most = weight + best[(i + 1) * width + j + 1];
            }
            best[i * width + j] = most;
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (std::size_t i = 0, j = 0; i < oldCount && j < newCount;) {
        const Weight weight = weightOf(i, j);
        if (weight > Weight{} && best[i * width + j] == weight + best[(i + 1) * width + j + 1]) {
            pairs.emplace_back(i++, j++);
        } else if (best[i * width + j] == best[(i + 1) * width + j]) {
            ++i;
        } else {
            ++j;
        }
    }
    return pairs;
}

}  // namespace git
