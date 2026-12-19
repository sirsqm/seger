#include "halfkp.h"
#include "position.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <cstdlib>
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#define SEGER_AVX2 1
#endif
#include <vector>

namespace seger::halfkp {
namespace {
constexpr int H = 256, Features = 41024;
struct Layer {
    int inputs, outputs;
    std::vector<int32_t> bias;
    std::vector<int8_t> weights;
};
struct Network {
    std::array<int16_t, H> bias{};
    std::vector<int16_t> features;
    Layer first{512, 32, {}, {}}, second{32, 32, {}, {}}, last{32, 1, {}, {}};
};
Network net;
bool active = false;

int indexFor(Piece piece, int square, int king, Color perspective) {
    const int flip = perspective == BLACK ? 63 : 0;
    const int group = (int(typeOf(piece)) - 1) * 2 + (colorOf(piece) != perspective);
    return ((bitIndexOf(king) ^ flip) * 641) + group * 64 + (bitIndexOf(square) ^ flip) + 1;
}

void add(std::array<int16_t, H>& target, int index, int sign) {
    const int16_t* row = net.features.data() + index * H;
    if (sign > 0) {
        for (int j = 0; j < H; ++j) target[j] = int16_t(target[j] + row[j]);
    } else {
        for (int j = 0; j < H; ++j) target[j] = int16_t(target[j] - row[j]);
    }
}

#ifdef SEGER_AVX2
__attribute__((target("avx2")))
void affineAvx2(const Layer& layer, const uint8_t* input, int32_t* output) {
    const __m256i ones = _mm256_set1_epi16(1);
    for (int i = 0; i < layer.outputs; ++i) {
        const int8_t* weights = layer.weights.data() + i * layer.inputs;
        __m256i sum = _mm256_setzero_si256();
        for (int j = 0; j < layer.inputs; j += 32) {
            __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(input + j));
            __m256i w = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(weights + j));
            // Inputs are at most 127, so the pairwise int16 sums cannot saturate.
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(_mm256_maddubs_epi16(x, w), ones));
        }
        alignas(32) int32_t lanes[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), sum);
        int32_t total = layer.bias[i];
        for (int lane : lanes) total += lane;
        output[i] = total;
    }
}
#endif

void affine(const Layer& layer, const uint8_t* input, int32_t* output) {
#ifdef SEGER_AVX2
    static const bool avx2 = __builtin_cpu_supports("avx2") &&
                             std::getenv("SEGER_DISABLE_AVX2") == nullptr;
    if (avx2) { affineAvx2(layer, input, output); return; }
#endif
    for (int i = 0; i < layer.outputs; ++i) {
        int32_t sum = layer.bias[i];
        const int8_t* weights = layer.weights.data() + i * layer.inputs;
        for (int j = 0; j < layer.inputs; ++j) sum += int(weights[j]) * int(input[j]);
        output[i] = sum;
    }
}

void activate(const int32_t* in, uint8_t* out) {
    for (int i = 0; i < 32; ++i) out[i] = uint8_t(std::clamp(in[i] >> 6, 0, 127));
}
}  // namespace

bool load(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot open HalfKP network"; return false; }
    auto u8 = [&]() { return uint8_t(in.get()); };
    auto u32 = [&]() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(u8()) << (8 * i);
        return v;
    };
    auto i16 = [&]() { uint16_t lo = u8(); return int16_t(lo | (uint16_t(u8()) << 8)); };
    if (u32() != 0x7af32f16 || u32() != 0x3e5aa6ee) {
        error = "unsupported HalfKP network header"; return false;
    }
    const uint32_t length = u32();
    if (length > 4096) { error = "invalid network description"; return false; }
    in.ignore(length);
    if (u32() != 0x5d69d7b8) { error = "unsupported feature transformer"; return false; }
    Network candidate;
    for (auto& b : candidate.bias) b = i16();
    candidate.features.resize(Features * H);
    for (auto& w : candidate.features) w = i16();
    if (u32() != 0x63337156) { error = "unsupported network layers"; return false; }
    for (Layer* layer : {&candidate.first, &candidate.second, &candidate.last}) {
        layer->bias.resize(layer->outputs);
        layer->weights.resize(layer->inputs * layer->outputs);
        for (auto& b : layer->bias) b = int32_t(u32());
        for (auto& w : layer->weights) w = int8_t(u8());
    }
    if (!in || in.peek() != std::char_traits<char>::eof()) {
        error = "truncated or oversized HalfKP network"; return false;
    }
    net = std::move(candidate);
    active = true;
    return true;
}

bool enabled() { return active; }

void change(State& state, Piece piece, int square, int sign, const int* kings) {
    if (typeOf(piece) == KING) {
        state.valid[colorOf(piece)] = false;
        return;
    }
    for (Color c : {WHITE, BLACK})
        if (state.valid[c]) add(state.values[c], indexFor(piece, square, kings[c], c), sign);
}

int evaluate(const Position& pos) {
    State& state = pos.halfkpState();
    // Optional diagnostic mode for checking incremental updates.
    static const bool refresh = std::getenv("SEGER_HALFKP_REFRESH") != nullptr;
    if (refresh) state.valid = {{false, false}};
    for (Color c : {WHITE, BLACK}) {
        if (state.valid[c]) continue;
        for (int i = 0; i < H; ++i) state.values[c][i] = net.bias[i];
        for (int t = PAWN; t <= QUEEN; ++t) {
            uint64_t bb = pos.pieceBB(PieceType(t));
            while (bb) {
                int sq = squareOfBitIndex(__builtin_ctzll(bb));
                Piece piece = pos.pieceOn(sq);
                add(state.values[c], indexFor(piece, sq, pos.kingSquare(c), c), 1);
                bb &= bb - 1;
            }
        }
        state.valid[c] = true;
    }
    uint8_t input[512], h1[32], h2[32];
    for (int p = 0; p < 2; ++p) {
        Color c = p ? ~pos.sideToMove() : pos.sideToMove();
        for (int i = 0; i < H; ++i) input[p * H + i] = uint8_t(std::clamp(int(state.values[c][i]), 0, 127));
    }
    int32_t sums[32], result;
    affine(net.first, input, sums);
    activate(sums, h1);
    affine(net.second, h1, sums);
    activate(sums, h2);
    affine(net.last, h2, &result);
    // Convert the network's fixed-point score to the engine's centipawns.
    return std::clamp(result / 32, -20000, 20000);
}
}  // namespace seger::halfkp
