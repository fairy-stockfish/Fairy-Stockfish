// Tests of the C++ API, see src/fairystockfish.h

#include "fairystockfish.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <thread>

using namespace FairyStockfish;

#define CHECK(condition) \
    do \
        if (!(condition)) \
        { \
            std::cerr << __FILE__ << ":" << __LINE__ << ": " << #condition << std::endl; \
            std::exit(1); \
        } \
    while (false)

namespace {

const std::string RIDERS = R"([wazirs:chess]
customPiece1 = a:W
startFen = 4k3/8/8/8/3A4/8/8/4K3 w - - 0 1

[knights:chess]
customPiece1 = a:N
startFen = 4k3/8/8/8/3A4/8/8/4K3 w - - 0 1
)";

Board start(const VariantSet& set, const std::string& name) {
    auto variant = set.find(name);
    CHECK(variant);
    auto board = Board::create(*variant);
    CHECK(board);
    return std::move(*board);
}

bool contains(const std::vector<std::string>& list, const std::string& entry) {
    return std::find(list.begin(), list.end(), entry) != list.end();
}

void play(Board& board, const std::vector<std::string>& moves) {
    for (const auto& move : moves)
        CHECK(board.push(move));
}

void test_moves() {
    Board board = start(VariantSet::builtin(), "chess");
    CHECK(board.legal_moves().size() == 20);
    CHECK(board.turn() == Color::White);

    // Illegal moves do not change the board
    const std::string fen = board.fen();
    CHECK(!board.push("e2e5"));
    CHECK(!board.push(""));
    CHECK(!board.san("e2e5"));
    CHECK(!board.push_san("Nd4"));
    CHECK(!board.pop());
    CHECK(board.fen() == fen);

    CHECK(board.san("g1f3") == "Nf3");
    CHECK(board.push_san("Nf3"));
    CHECK(board.turn() == Color::Black);
    CHECK(board.moves() == std::vector<std::string>{"g1f3"});

    // Copies are independent
    Board copy = board.clone();
    CHECK(copy.push("e7e5"));
    CHECK(copy.moves().size() == 2 && board.moves().size() == 1);
    CHECK(copy.pop() && copy.fen() == board.fen());
    CHECK(board.pop() && board.fen() == fen);
}

void test_results() {
    Board mate = start(VariantSet::builtin(), "chess");
    CHECK(mate.result().outcome == Outcome::Ongoing);
    play(mate, {"f2f3", "e7e5", "g2g4"});
    CHECK(mate.san("d8h4") == "Qh4#");
    play(mate, {"d8h4"});
    CHECK(mate.is_check() && mate.legal_moves().empty());
    CHECK(mate.result().outcome == Outcome::BlackWins);
    CHECK(mate.result().reason == Reason::Checkmate);

    // Repetition has to be claimed
    Board repetition = start(VariantSet::builtin(), "chess");
    for (int i = 0; i < 2; ++i)
        play(repetition, {"g1f3", "g8f6", "f3g1", "f6g8"});
    CHECK(repetition.result(false).outcome == Outcome::Ongoing);
    CHECK(repetition.result().outcome == Outcome::Draw);
    CHECK(repetition.result().reason == Reason::OptionalRule);

    const Variant chess     = *VariantSet::builtin().find("chess");
    auto          stalemate = Board::create(chess, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1");
    CHECK(stalemate && stalemate->result().reason == Reason::Stalemate);
    CHECK(stalemate->result().outcome == Outcome::Draw);
    auto kings = Board::create(chess, "7k/8/6K1/8/8/8/8/8 b - - 0 1");
    CHECK(kings && kings->result().reason == Reason::InsufficientMaterial);

    // Variant rules
    const Variant koth = *VariantSet::builtin().find("kingofthehill");
    auto          hill = Board::create(koth, "7k/8/8/8/4K3/8/8/8 b - - 0 1");
    CHECK(hill && hill->result().reason == Reason::VariantRule);
    CHECK(hill->result().outcome == Outcome::WhiteWins);
    auto antichess =
      Board::create(*VariantSet::builtin().find("antichess"), "8/8/8/8/8/8/8/R7 b - - 0 1");
    CHECK(antichess && antichess->result().outcome == Outcome::BlackWins);
}

void test_fen() {
    const Variant chess = *VariantSet::builtin().find("chess");
    std::string   error;
    CHECK(!Board::create(chess, "nonsense", false, &error));
    CHECK(!error.empty());
    CHECK(Board::create(chess, "", false, &error));
    CHECK(error.empty());
    CHECK(!VariantSet::builtin().find("unknown"));
}

void test_variant_sets() {
    std::vector<std::string> errors;
    const VariantSet         base = VariantSet::builtin();
    const VariantSet         set  = base.with(RIDERS, &errors);
    CHECK(errors.empty());
    CHECK(!base.find("wazirs") && set.find("wazirs"));

    // Same names can have different rules in different sets
    const VariantSet other = base.with("[wazirs:chess]\npawnTypes = -\n", &errors);
    CHECK(errors.empty() && other.find("wazirs")->start_fen() != set.find("wazirs")->start_fen());

    base.with("[chess]\n[a:unknown]\n[b:chess]\nmaxRank = 100\n", &errors);
    CHECK(errors.size() >= 2);

    // Interleaved use of variants that define the same piece differently
    Board wazirs  = start(set, "wazirs");
    Board knights = start(set, "knights");
    CHECK(contains(wazirs.legal_moves(), "d4d5") && !contains(wazirs.legal_moves(), "d4e6"));
    CHECK(!contains(knights.legal_moves(), "d4d5") && contains(knights.legal_moves(), "d4e6"));

    // Boards keep their variant alive
    Board board = start(VariantSet::builtin().with(RIDERS), "wazirs");
    CHECK(board.push("d4d5") && board.variant().name() == "wazirs");
}

// Plays random games, takes them back, and returns a hash of everything that was seen
uint64_t playout(const Variant& variant, unsigned seed, int games, int maxPly) {
    uint64_t hash = 14695981039346656037ULL;
    auto     mix  = [&](const std::string& s) {
        for (char c : s)
            hash = (hash ^ uint8_t(c)) * 1099511628211ULL;
    };

    std::mt19937 rng(seed);
    for (int i = 0; i < games; ++i)
    {
        std::string error;
        auto        board = Board::create(variant, "", false, &error);
        if (!board)
            std::cerr << variant.name() << ": " << error << std::endl;
        CHECK(board);
        const std::string fen = board->fen();
        for (int ply = 0; ply < maxPly && board->result().outcome == Outcome::Ongoing; ++ply)
        {
            const auto moves = board->legal_moves();
            CHECK(!moves.empty());
            const std::string& move = moves[rng() % moves.size()];
            mix(move);
            mix(*board->san(move));
            CHECK(board->push(move));
            mix(board->fen());
        }
        mix(std::to_string(int(board->result().outcome))
            + std::to_string(int(board->result().reason)));
        CHECK(board->clone().fen() == board->fen());
        while (board->pop())
        {}
        CHECK(board->fen() == fen);
    }
    return hash;
}

// All variants at the same time have to give the same games as one after the other
void test_threads(const VariantSet& set) {
    const auto            names = set.names();
    std::vector<uint64_t> parallel(names.size()), sequential(names.size());

    constexpr size_t         THREADS = 8;
    std::vector<std::thread> threads;
    for (size_t t = 0; t < THREADS; ++t)
        threads.emplace_back([&, t] {
            const VariantSet own = set.with("[own" + std::to_string(t) + ":chess]\n");
            for (size_t i = t; i < names.size(); i += THREADS)
                parallel[i] = playout(*own.find(names[i]), unsigned(i), 2, 80);
        });
    for (auto& thread : threads)
        thread.join();

    for (size_t i = 0; i < names.size(); ++i)
    {
        sequential[i] = playout(*set.find(names[i]), unsigned(i), 2, 80);
        if (parallel[i] != sequential[i])
            std::cerr << names[i] << " differs" << std::endl;
        CHECK(parallel[i] == sequential[i]);
    }
    std::cout << "Played random games in " << names.size() << " variants" << std::endl;
}

}  // namespace

int main(int argc, char* argv[]) {
    VariantSet set = VariantSet::builtin().with(RIDERS);
    if (argc > 1)
    {
        std::ifstream file(argv[1]);
        CHECK(file.is_open());
        set = set.with(std::string(std::istreambuf_iterator<char>(file), {}));
    }

    test_moves();
    test_results();
    test_fen();
    test_variant_sets();
    test_threads(set);
    return 0;
}
