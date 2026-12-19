#include "uci.h"

#include <cstdlib>
#include <charconv>
#include <mutex>
#include <streambuf>
#include <system_error>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "eval.h"
#include "perft.h"
#include "types.h"

namespace seger {

namespace {

const char* kEngineName = "Seger";
const char* kEngineAuthor = "sqm";

std::vector<std::string> split(const std::string& s) {
    std::istringstream ss(s);
    std::vector<std::string> out;
    std::string tok;
    while (ss >> tok) out.push_back(tok);
    return out;
}

// Parses the "position" command body into the board state.
void applyPositionCommand(Position& pos, const std::vector<std::string>& t) {
    Position candidate = pos;
    size_t i = 1;
    if (i >= t.size()) return;
    if (t[i] == "startpos") {
        candidate.setStartpos();
        ++i;
    } else if (t[i] == "fen") {
        std::string fen;
        ++i;
        while (i < t.size() && t[i] != "moves") {
            if (!fen.empty()) fen += ' ';
            fen += t[i++];
        }
        if (!candidate.setFen(fen)) return;
    } else {
        return;
    }
    if (i < t.size() && t[i] == "moves") {
        ++i;
        for (; i < t.size(); ++i) {
            // Parse a UCI move against the current position.
            std::string s = t[i];
            if (s.size() != 4 && s.size() != 5) return;
            int from = stringToSquare(s.substr(0, 2));
            int to = stringToSquare(s.substr(2, 2));
            PieceType promo = NO_PIECE_TYPE;
            if (s.size() >= 5) {
                switch (s[4]) {
                    case 'n': promo = KNIGHT; break;
                    case 'b': promo = BISHOP; break;
                    case 'r': promo = ROOK; break;
                    case 'q': promo = QUEEN; break;
                    default: return;
                }
            }
            std::vector<Move> legal;
            legal.reserve(64);
            candidate.generateLegalMoves(legal);
            bool matched = false;
            for (const Move& m : legal) {
                if (m.from == from && m.to == to &&
                    (promo == NO_PIECE_TYPE || m.promotion == promo) &&
                    (promo != NO_PIECE_TYPE || m.promotion == NO_PIECE_TYPE)) {
                    candidate.doMove(m);
                    matched = true;
                    break;
                }

            }
            if (!matched) return;
        }
    }
    pos = std::move(candidate);
}

}  // namespace

// Publish complete search messages while the input thread handles isready.
class SearchOutput : public std::streambuf {
public:
    explicit SearchOutput(std::mutex& mutex) : mutex_(mutex) {}
protected:
    int_type overflow(int_type ch) override {
        if (!traits_type::eq_int_type(ch, traits_type::eof()))
            pending_ += traits_type::to_char_type(ch);
        return traits_type::not_eof(ch);
    }
    int sync() override {
        std::lock_guard<std::mutex> lock(mutex_);
        std::cout << pending_ << std::flush;
        pending_.clear();
        return 0;
    }
private:
    std::mutex& mutex_;
    std::string pending_;
};

static bool parseUnsigned(const std::string& text, uint64_t& value) {
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

void uciLoop(bool asynchronous) {
    zobrist::init();

    std::string line;
    Position pos;
    pos.setStartpos();
    Search search(pos);

    auto& out = std::cout;
    std::mutex outputMutex;
    std::thread worker;
    auto stopAndJoin = [&]() {
        if (worker.joinable()) {
            search.stop();
            worker.join();
        }
    };

    while (std::getline(std::cin, line)) {
        std::vector<std::string> t = split(line);
        if (t.empty()) continue;

        // These commands may safely arrive while a search is running.
        if (t[0] == "stop") { stopAndJoin(); continue; }
        if (t[0] == "isready") {
            std::lock_guard<std::mutex> lock(outputMutex);
            out << "readyok\n" << std::flush;
            continue;
        }
        if (t[0] != "uci" && t[0] != "ucinewgame" && t[0] != "setoption" &&
            t[0] != "position" && t[0] != "go" && t[0] != "d" &&
            t[0] != "print" && t[0] != "eval" && t[0] != "quit") continue;
        stopAndJoin();
        if (t[0] == "uci") {
            out << "id name " << kEngineName << "\n";
            out << "id author " << kEngineAuthor << "\n";
            out << "option name Hash type spin default 64 min 1 max 4096\n";
            out << "option name Threads type spin default 1 min 1 max 32\n";
            out << "option name SearchTuning type check default false\n";
            out << "option name PawnPairs type check default "
                << (halfkp::pawnPairsEnabled() ? "true" : "false") << "\n";
            out << "uciok\n";
            out.flush();
        } else if (t[0] == "ucinewgame") {
            pos.setStartpos();
            search.clearTT();
        } else if (t[0] == "setoption") {
            // setoption name Hash value 64
            for (size_t i = 1; i + 1 < t.size(); ++i) {
                if (t[i] == "name" && t[i + 1] == "PawnPairs" && i + 3 < t.size() &&
                    t[i + 2] == "value" && (t[i + 3] == "true" || t[i + 3] == "false")) {
                    search.clearTT();
                    if (!halfkp::setPawnPairsEnabled(t[i + 3] == "true"))
                        out << "info string PawnPairs head is unavailable\n" << std::flush;
                }
                if (t[i] == "name" && t[i + 1] == "SearchTuning" && i + 3 < t.size() &&
                    t[i + 2] == "value" && (t[i + 3] == "true" || t[i + 3] == "false")) {
                    search.setSearchTuning(t[i + 3] == "true");
                    search.clearTT();
                }
                if (t[i] == "name" && t[i + 1] == "Threads" && i + 3 < t.size() &&
                    t[i + 2] == "value") {
                    uint64_t n = 0;
                    if (parseUnsigned(t[i + 3], n) && n >= 1 && n <= 32)
                        search.setThreads((int)n);
                }
                if (t[i] == "name" && t[i + 1] == "Hash" && i + 3 < t.size() &&
                    t[i + 2] == "value") {
                    uint64_t mb = 0;
                    if (parseUnsigned(t[i + 3], mb) && mb >= 1 && mb <= 4096) {
                        try {
                            search.tt().resize((size_t)mb);
                            search.clearTT();
                        } catch (const std::bad_alloc&) {
                            out << "info string Hash allocation failed\n" << std::flush;
                        }
                    }
                }
            }
        } else if (t[0] == "position") {
            applyPositionCommand(pos, t);
        } else if (t[0] == "go") {
            // Parse go arguments directly here so side-specific clock values
            // (wtime/btime) are applied correctly.
            SearchLimits lim;
            bool invalidLimits = false;
            bool perftOnly = false;
            int perftDepth = 1;
            for (size_t i = 1; i < t.size(); ++i) {
                const std::string& tok = t[i];
                auto nextInt = [&](int def) -> int {
                    uint64_t value = 0;
                    if (i + 1 >= t.size()) { invalidLimits = true; return def; }
                    if (!parseUnsigned(t[++i], value) || value > 2147483647ULL) {
                        invalidLimits = true;
                        return def;
                    }
                    return (int)value;
                };
                if (tok == "depth") { lim.depth = nextInt(MAX_PLY); lim.useDepth = true; }
                else if (tok == "movetime") lim.movetime = nextInt(0);
                else if (tok == "wtime") { int v = nextInt(0); if (pos.sideToMove() == WHITE) lim.timeLeft = v; }
                else if (tok == "btime") { int v = nextInt(0); if (pos.sideToMove() == BLACK) lim.timeLeft = v; }
                else if (tok == "winc") { int v = nextInt(0); if (pos.sideToMove() == WHITE) lim.increment = v; }
                else if (tok == "binc") { int v = nextInt(0); if (pos.sideToMove() == BLACK) lim.increment = v; }
                else if (tok == "movestogo") lim.movestogo = nextInt(0);
                else if (tok == "nodes") {
                    if (i + 1 >= t.size() || !parseUnsigned(t[++i], lim.nodes) || lim.nodes == 0)
                        invalidLimits = true;
                }
                else if (tok == "infinite") lim.infinite = true;
                else if (tok == "perft") { perftOnly = true; perftDepth = nextInt(1); }
            }

            if (invalidLimits || (lim.useDepth && (lim.depth < 1 || lim.depth > MAX_PLY)) ||
                (perftOnly && perftDepth > MAX_PLY)) {
                out << "info string Invalid go limits\n" << std::flush;
                if (!perftOnly) out << "bestmove 0000\n" << std::flush;
                continue;
            }
            if (perftOnly) {
                Position p = pos;
                uint64_t n = perft(p, perftDepth);
                out << "nodes " << n << "\n";
                out.flush();
                continue;
            }

            auto runSearch = [&search, &outputMutex, lim]() {
                SearchOutput buffer(outputMutex);
                std::ostream info(&buffer);
                search.setInfoCallback(info);
                Move best = search.think(lim, false);
                info.flush();
                std::lock_guard<std::mutex> lock(outputMutex);
                std::cout << "bestmove " << (best.isNone() ? "0000" : moveToString(best))
                          << "\n" << std::flush;
            };
            search.prepareSearch();
            if (asynchronous) worker = std::thread(runSearch);
            else runSearch();
        } else if (t[0] == "d" || t[0] == "print") {
            pos.print();
        } else if (t[0] == "eval") {
            out << "static eval: " << evaluate(pos) << "\n";
            out.flush();
        } else if (t[0] == "quit") {
            break;
        }
        // Unknown commands are ignored, as the UCI spec requires.
    }
    stopAndJoin();
}

}  // namespace seger
