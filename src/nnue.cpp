#include "nnue.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <vector>

namespace seger::nnue {
namespace {
struct Network {
    std::array<int16_t, Hidden> bias{};
    std::array<std::array<int16_t, Hidden>, Features> weights{};
    std::array<std::array<int16_t, Hidden>, 2> output{};
    int32_t outputBias = 0;
};
Network net;
bool active = false;

int feature(Piece p, int sq, Color perspective) {
    const int oriented = bitIndexOf(sq) ^ (perspective == BLACK ? 56 : 0);
    return ((colorOf(p) != perspective ? 6 : 0) + int(typeOf(p)) - 1) * 64 + oriented;
}
}  // namespace

bool load(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot open network"; return false; }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), {});
    constexpr size_t expected = 8 + 2 * (Hidden + Features * Hidden + 2 * Hidden) + 4;
    if (bytes.size() != expected || std::string(bytes.begin(), bytes.begin() + 8) != "SEGERN01") {
        error = "invalid network format";
        return false;
    }
    Network candidate;
    size_t i = 8;
    auto read16 = [&]() {
        uint16_t u = uint16_t(bytes[i]) | (uint16_t(bytes[i + 1]) << 8);
        i += 2;
        return int16_t(u);
    };
    for (auto& v : candidate.bias) v = read16();
    for (auto& row : candidate.weights) for (auto& v : row) v = read16();
    for (auto& row : candidate.output) for (auto& v : row) v = read16();
    uint32_t b = 0;
    for (int j = 0; j < 4; ++j) b |= uint32_t(bytes[i++]) << (8 * j);
    candidate.outputBias = int32_t(b);
    net = candidate;
    active = true;
    return true;
}

void disable() { active = false; }
bool enabled() { return active; }

void reset(Accumulator& acc) {
    for (auto& row : acc)
        for (int j = 0; j < Hidden; ++j) row[j] = net.bias[j];
}

void update(Accumulator& acc, Piece p, int sq, int sign) {
    for (Color c : {WHITE, BLACK}) {
        const auto& row = net.weights[feature(p, sq, c)];
        for (int j = 0; j < Hidden; ++j) acc[c][j] += sign * int(row[j]);
    }
}

int evaluate(const Accumulator& acc, Color side) {
    int64_t sum = net.outputBias;
    for (int p = 0; p < 2; ++p) {
        const auto& row = acc[p == 0 ? side : ~side];
        for (int j = 0; j < Hidden; ++j)
            sum += int64_t(std::clamp(row[j], 0, 256)) * net.output[p][j];
    }
    // Output is trained in units of 400 centipawns. Keep mate scores reserved.
    return int(std::clamp(sum * 400 / 65536, int64_t(-20000), int64_t(20000)));
}
}  // namespace seger::nnue
