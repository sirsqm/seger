#include "eval.h"
#include "halfkp.h"
#include "position.h"

#include <iostream>
#include <random>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    using namespace seger;
    if (argc != 3) return 1;
    zobrist::init();
    std::string error;
    if (!halfkp::load(argv[1], error) || !halfkp::loadPawnPairs(argv[2], error)) {
        std::cerr << error << "\n";
        return 1;
    }
    Position pos;
    std::mt19937 rng(42);
    for (int game = 0; game < 12; ++game) {
        pos.setStartpos();
        std::vector<Move> played;
        for (int ply = 0; ply < 100; ++ply) {
            int incremental = evaluate(pos);
            pos.halfkpState().valid = {{false, false}};
            if (evaluate(pos) != incremental) {
                std::cerr << "NNUE refresh mismatch at " << pos.fen() << "\n";
                return 1;
            }
            std::vector<Move> moves;
            pos.generateLegalMoves(moves);
            if (moves.empty()) break;
            Move move = moves[rng() % moves.size()];
            played.push_back(move);
            pos.doMove(move);
        }
        while (!played.empty()) {
            Move move = played.back();
            played.pop_back();
            pos.undoMove(move);
            int incremental = evaluate(pos);
            pos.halfkpState().valid = {{false, false}};
            if (evaluate(pos) != incremental) {
                std::cerr << "NNUE undo mismatch at " << pos.fen() << "\n";
                return 1;
            }
        }
    }
    std::cout << "NNUE incremental and refresh checks passed.\n";
}
