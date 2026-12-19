#include <iostream>
#include <cstdlib>
#include <filesystem>
#include "nnue.h"
#include <string>

#include "bench.h"
#include "position.h"
#include "search.h"
#include "types.h"
#include "uci.h"

int main(int argc, char** argv) {
    seger::zobrist::init();
    const char* halfPath = std::getenv("SEGER_HALFKP");
    const char* smallPath = std::getenv("SEGER_NNUE");
    const bool classical = std::getenv("SEGER_CLASSICAL") != nullptr;
    std::string defaultPath = (std::filesystem::path(argv[0]).parent_path() / "seger.nnue").string();
    if (!classical && (halfPath || (!smallPath && std::filesystem::exists(defaultPath)))) {
        std::string error;
        if (!seger::halfkp::load(halfPath ? halfPath : defaultPath, error)) {
            std::cerr << "HalfKP: " << error << "\n";
            return 1;
        }
        // A custom HalfKP net can supply its matching head explicitly.
        const char* pairsPath = std::getenv("SEGER_PAIRS");
        std::string defaultPairs = (std::filesystem::path(argv[0]).parent_path() / "seger.pairs").string();
        if (!std::getenv("SEGER_NO_PAIRS") &&
            (pairsPath || (!halfPath && std::filesystem::exists(defaultPairs)))) {
            if (!seger::halfkp::loadPawnPairs(pairsPath ? pairsPath : defaultPairs, error)) {
                std::cerr << "Pawn pairs: " << error << "\n";
                return 1;
            }
            // The new head remains opt-in until matches establish a gain.
            if (!pairsPath && !std::getenv("SEGER_ENABLE_PAIRS"))
                seger::halfkp::setPawnPairsEnabled(false);
        }
    } else if (!classical && smallPath) {
        std::string error;
        if (!seger::nnue::load(smallPath, error)) {
            std::cerr << "NNUE: " << error << "\n";
            return 1;
        }
    }

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout << "Seger chess engine\n"
                      << "Usage:\n"
                      << "  seger                 run UCI protocol on stdin/stdout\n"
                      << "  seger bench [depth]   run a fixed-depth search benchmark\n";
            return 0;
        }
        if (arg == "bench") {
            int depth = 12;
            if (i + 1 < argc) {
                int d = std::atoi(argv[i + 1]);
                if (d > 0 && d <= seger::MAX_PLY) depth = d;
            }
            seger::runBench(depth, &std::cout);
            return 0;
        }
    }

    seger::uciLoop();
    return 0;
}
