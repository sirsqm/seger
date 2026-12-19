#pragma once
#include <array>
#include <string>
#include "types.h"

namespace seger {
class Position;
namespace halfkp {
struct State {
    std::array<std::array<int16_t, 256>, 2> values{};
    std::array<bool, 2> valid{{false, false}};
};
bool load(const std::string& path, std::string& error);
bool enabled();
// Optional quantized pawn-pair output head, loaded before search starts.
bool loadPawnPairs(const std::string& path, std::string& error);
bool setPawnPairsEnabled(bool enabled);
bool pawnPairsEnabled();
void change(State& state, Piece piece, int square, int sign, const int* kings);
int evaluate(const Position& position);
}  // namespace halfkp
}  // namespace seger
