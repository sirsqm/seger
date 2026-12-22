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
constexpr int PairHidden = 8;
struct PairNetwork {
    std::array<int16_t, PairHidden> bias{}, output{};
    std::array<std::array<int16_t, PairHidden>, 4096> weights{};
};
PairNetwork pairNet;
bool pairsActive = false;
bool pairsLoaded = false;
uint64_t pairGeneration = 0;

int pawnPairScore(const Position& pos) {
    if (!pairsActive) return 0;
    struct Entry {
        uint64_t white = 0, black = 0, generation = 0;
        int score = 0;
    };
    thread_local std::array<Entry, 16384> cache{};
    const uint64_t white = pos.pieceBB(PAWN) & pos.colorBB(WHITE);
    const uint64_t black = pos.pieceBB(PAWN) & pos.colorBB(BLACK);
    const uint64_t hash = white * 0x9e3779b97f4a7c15ULL ^ black * 0xbf58476d1ce4e5b9ULL;
    Entry& e = cache[(hash ^ (hash >> 32)) & (cache.size() - 1)];
    if (e.generation != pairGeneration || e.white != white || e.black != black) {
        int score = 0;
        for (Color c : {WHITE, BLACK}) {
            uint64_t bb = c == WHITE ? white : black;
            int squares[64], n = 0;
            while (bb) {
                squares[n++] = __builtin_ctzll(bb) ^ (c == BLACK ? 56 : 0);
                bb &= bb - 1;
            }
            std::sort(squares, squares + n);
            int32_t hidden[PairHidden];
            for (int k = 0; k < PairHidden; ++k) hidden[k] = pairNet.bias[k];
            for (int i = 0; i < n; ++i)
                for (int j = i + 1; j < n; ++j) {
                    const auto& row = pairNet.weights[squares[i] * 64 + squares[j]];
                    for (int k = 0; k < PairHidden; ++k) hidden[k] += row[k];
                }
            int64_t value = 0;
            for (int k = 0; k < PairHidden; ++k)
                value += int64_t(std::clamp(hidden[k], 0, 256)) * pairNet.output[k];
            score += (c == WHITE ? 1 : -1) * int(value / 65536);
        }
        e = {white, black, pairGeneration, score};
    }
    return pos.sideToMove() == WHITE ? e.score : -e.score;
}
uint64_t networkGeneration = 0;

// Cache the last board seen for each king square and perspective. On a
// king move, refresh only the pieces that differ from that cached board.
struct RefreshEntry {
    std::array<int16_t, H> values{};
    std::array<uint64_t, 12> pieces{};
    uint64_t generation = 0;
};
thread_local std::array<std::array<RefreshEntry, 64>, 2> refreshCache;

int indexFor(Piece piece, int square, int king, Color perspective) {
    const int flip = perspective == BLACK ? 63 : 0;
    const int group = (int(typeOf(piece)) - 1) * 2 + (colorOf(piece) != perspective);
    return ((bitIndexOf(king) ^ flip) * 641) + group * 64 + (bitIndexOf(square) ^ flip) + 1;
}

// Every piece that enters or leaves the board updates both perspectives' 256
// entry accumulators, so this is the hottest loop in the search. SSE2 does
// eight int16 lanes at a time; the modular wrap-around is the same as the
// scalar int16_t arithmetic it replaces.
#ifdef SEGER_AVX2
__attribute__((target("avx2")))
void addAvx2(int16_t* dst, const int16_t* row, int sign) {
    for (int j = 0; j < H; j += 16) {
        const __m256i t = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + j));
        const __m256i r = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + j));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + j),
                            sign > 0 ? _mm256_add_epi16(t, r) : _mm256_sub_epi16(t, r));
    }
}
#endif

void add(std::array<int16_t, H>& target, int index, int sign) {
    const int16_t* row = net.features.data() + index * H;
    int16_t* dst = target.data();
#ifdef SEGER_AVX2
    static const bool avx2 = __builtin_cpu_supports("avx2") &&
                             std::getenv("SEGER_DISABLE_AVX2") == nullptr;
    if (avx2) { addAvx2(dst, row, sign); return; }
#endif
#if defined(__SSE2__)
    if (sign > 0) {
        for (int j = 0; j < H; j += 8) {
            const __m128i t = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + j));
            const __m128i r = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + j));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + j), _mm_add_epi16(t, r));
        }
    } else {
        for (int j = 0; j < H; j += 8) {
            const __m128i t = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + j));
            const __m128i r = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + j));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + j), _mm_sub_epi16(t, r));
        }
    }
#else
    if (sign > 0) {
        for (int j = 0; j < H; ++j) target[j] = int16_t(target[j] + row[j]);
    } else {
        for (int j = 0; j < H; ++j) target[j] = int16_t(target[j] - row[j]);
    }
#endif
}

#ifdef SEGER_AVX2
// Sum the eight int32 lanes. Integer addition is associative, so this is the
// same value the scalar lane loop produced.
__attribute__((target("avx2")))
int32_t horizontalSum(__m256i v) {
    __m128i t = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
    t = _mm_hadd_epi32(t, t);
    t = _mm_hadd_epi32(t, t);
    return _mm_cvtsi128_si32(t);
}

// 32 int8 products reduced to eight int32 lanes: one weight row against the
// shared input vector. `ones` widens the int16 pairs back to int32.
__attribute__((target("avx2")))
__m256i dot32(const __m256i& x, const int8_t* w, const __m256i& ones) {
    return _mm256_madd_epi16(
        _mm256_maddubs_epi16(x, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w))), ones);
}

// Four outputs per pass: every 32-byte chunk of the shared input vector is
// loaded once and multiplied against four weight rows, instead of being
// reloaded for each output. The input is the same for all outputs, so this
// only removes load traffic -- each output's accumulation order is unchanged
// and the sums are exact, so the results are bit-identical.
__attribute__((target("avx2")))
void affineAvx2(const Layer& layer, const uint8_t* input, int32_t* output) {
    const __m256i ones = _mm256_set1_epi16(1);
    // Every layer's input count is a multiple of 32 (512, 32, 32), so the
    // inner loop never needs a tail.
    int i = 0;
    for (; i + 4 <= layer.outputs; i += 4) {
        const int8_t* w0 = layer.weights.data() + (i + 0) * layer.inputs;
        const int8_t* w1 = layer.weights.data() + (i + 1) * layer.inputs;
        const int8_t* w2 = layer.weights.data() + (i + 2) * layer.inputs;
        const int8_t* w3 = layer.weights.data() + (i + 3) * layer.inputs;
        __m256i s0 = _mm256_setzero_si256(), s1 = s0, s2 = s0, s3 = s0;
        for (int j = 0; j < layer.inputs; j += 32) {
            // Inputs are at most 127, so the pairwise int16 sums cannot saturate.
            const __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(input + j));
            s0 = _mm256_add_epi32(s0, dot32(x, w0 + j, ones));
            s1 = _mm256_add_epi32(s1, dot32(x, w1 + j, ones));
            s2 = _mm256_add_epi32(s2, dot32(x, w2 + j, ones));
            s3 = _mm256_add_epi32(s3, dot32(x, w3 + j, ones));
        }
        output[i + 0] = layer.bias[i + 0] + horizontalSum(s0);
        output[i + 1] = layer.bias[i + 1] + horizontalSum(s1);
        output[i + 2] = layer.bias[i + 2] + horizontalSum(s2);
        output[i + 3] = layer.bias[i + 3] + horizontalSum(s3);
    }
    for (; i < layer.outputs; ++i) {
        const int8_t* w = layer.weights.data() + i * layer.inputs;
        __m256i sum = _mm256_setzero_si256();
        for (int j = 0; j < layer.inputs; j += 32)
            sum = _mm256_add_epi32(sum, dot32(
                      _mm256_loadu_si256(reinterpret_cast<const __m256i*>(input + j)), w + j, ones));
        output[i] = layer.bias[i] + horizontalSum(sum);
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

// Convert one accumulator into the [0,127] bytes the first int8 layer consumes.
// This runs for both perspectives on every evaluation; the scalar clamp is 512
// loads, compares and stores, while the packed SSE2 form does the same in 64
// steps (max/min on 8 int16 lanes, then one saturating pack to bytes).
void clampCopy(const int16_t* src, uint8_t* dst) {
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    const __m128i hi = _mm_set1_epi16(127);
    for (int i = 0; i < H; i += 8) {
        __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        v = _mm_max_epi16(v, zero);
        v = _mm_min_epi16(v, hi);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(v, v));
    }
#else
    for (int i = 0; i < H; ++i) dst[i] = uint8_t(std::clamp(int(src[i]), 0, 127));
#endif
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
    ++networkGeneration;
    active = true;
    return true;
}

bool enabled() { return active; }

bool loadPawnPairs(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    char magic[8];
    if (!in.read(magic, 8) || std::string(magic, 8) != "SEGERPP2") {
        error = "invalid pawn-pair header"; return false;
    }
    PairNetwork candidate;
    auto readWord = [&]() {
        int lo = in.get(), hi = in.get();
        if (lo < 0 || hi < 0) return int16_t(0);
        return int16_t(uint16_t(lo) | (uint16_t(hi) << 8));
    };
    for (auto& w : candidate.bias) w = readWord();
    for (auto& row : candidate.weights) for (auto& w : row) w = readWord();
    for (auto& w : candidate.output) w = readWord();
    if (!in || in.peek() != std::char_traits<char>::eof()) {
        error = "truncated or oversized pawn-pair head"; return false;
    }
    pairNet = candidate;
    ++pairGeneration;
    pairsLoaded = true;
    pairsActive = true;
    return true;
}

bool setPawnPairsEnabled(bool enabled) {
    pairsActive = enabled && pairsLoaded;
    return pairsActive == enabled;
}

bool pawnPairsEnabled() { return pairsActive; }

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
        const int king = pos.kingSquare(c);
        RefreshEntry& entry = refreshCache[c][bitIndexOf(king)];
        if (entry.generation != networkGeneration || refresh) {
            entry.values = net.bias;
            entry.pieces.fill(0);
            entry.generation = networkGeneration;
        }
        for (int t = PAWN; t <= QUEEN; ++t) {
            for (Color owner : {WHITE, BLACK}) {
                const int slot = (t - PAWN) * 2 + int(owner);
                const uint64_t current = pos.pieceBB(PieceType(t)) & pos.colorBB(owner);
                uint64_t removed = entry.pieces[slot] & ~current;
                uint64_t added = current & ~entry.pieces[slot];
                while (removed) {
                    int sq = squareOfBitIndex(__builtin_ctzll(removed));
                    Piece piece = makePiece(owner, PieceType(t));
                    add(entry.values, indexFor(piece, sq, king, c), -1);
                    removed &= removed - 1;
                }
                while (added) {
                    int sq = squareOfBitIndex(__builtin_ctzll(added));
                    Piece piece = makePiece(owner, PieceType(t));
                    add(entry.values, indexFor(piece, sq, king, c), 1);
                    added &= added - 1;
                }
                entry.pieces[slot] = current;
            }
        }
        state.values[c] = entry.values;
        state.valid[c] = true;
    }
    uint8_t input[512], h1[32], h2[32];
    for (int p = 0; p < 2; ++p) {
        Color c = p ? ~pos.sideToMove() : pos.sideToMove();
        clampCopy(state.values[c].data(), input + p * H);
    }
    int32_t sums[32], result;
    affine(net.first, input, sums);
    activate(sums, h1);
    affine(net.second, h1, sums);
    activate(sums, h2);
    affine(net.last, h2, &result);
    // Convert the network's fixed-point score to the engine's centipawns.
    return std::clamp(result / 32 + pawnPairScore(pos), -20000, 20000);
}
}  // namespace seger::halfkp
