#pragma once

#include <array>
#include <cstdint>
#include <string>
#include "types.h"

namespace seger::nnue {

constexpr int Hidden = 64;
constexpr int Features = 768;
using Accumulator = std::array<std::array<int32_t, Hidden>, COLOR_NB>;

// The network can be replaced only while no search is running.
bool load(const std::string& path, std::string& error);
void disable();
bool enabled();
void reset(Accumulator& acc);
void update(Accumulator& acc, Piece piece, int square, int sign);
int evaluate(const Accumulator& acc, Color side);

}  // namespace seger::nnue
