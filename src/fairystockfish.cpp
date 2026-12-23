/*
  Fairy-Stockfish, a UCI chess variant playing engine derived from Stockfish
  Copyright (C) 2018-2026 Fabian Fichter

  Fairy-Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Fairy-Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "fairystockfish.h"

#include <algorithm>
#include <deque>
#include <sstream>
#include <utility>

#include "apiutil.h"
#include "bitboard.h"
#include "movegen.h"
#include "piece.h"
#include "position.h"
#include "psqt.h"
#include "uci.h"
#include "variant.h"

namespace SF = Stockfish;

namespace FairyStockfish {

namespace {

// Global state of the engine that is needed for the rules. It is not changed anymore
// after the initialization, so that it can be used by several threads.
struct Globals {
    Globals() {
        SF::pieceMap.init();
        SF::variants.init();
        SF::UCI::init(SF::Options);
        SF::PSQT::init(SF::variants.find("chess")->second);
        SF::Bitboards::init();
        SF::Position::init();
    }
    ~Globals() {
        SF::variants.clear_all();
        SF::pieceMap.clear_all();
    }
};

SF::Notation to_engine(Notation n, const SF::Variant* v) {
    switch (n)
    {
    case Notation::San :
        return SF::NOTATION_SAN;
    case Notation::Lan :
        return SF::NOTATION_LAN;
    case Notation::ShogiHosking :
        return SF::NOTATION_SHOGI_HOSKING;
    case Notation::ShogiHodges :
        return SF::NOTATION_SHOGI_HODGES;
    case Notation::ShogiHodgesNumber :
        return SF::NOTATION_SHOGI_HODGES_NUMBER;
    case Notation::Janggi :
        return SF::NOTATION_JANGGI;
    case Notation::XiangqiWxf :
        return SF::NOTATION_XIANGQI_WXF;
    case Notation::ThaiSan :
        return SF::NOTATION_THAI_SAN;
    case Notation::ThaiLan :
        return SF::NOTATION_THAI_LAN;
    default :
        return SF::default_notation(v);
    }
}

std::string to_string(SF::FEN::FenValidation error) {
    switch (error)
    {
    case SF::FEN::FEN_OK :
        return "";
    case SF::FEN::FEN_EMPTY :
        return "FEN is empty";
    case SF::FEN::FEN_INVALID_COUNTING_RULE :
        return "Invalid counting rule";
    case SF::FEN::FEN_INVALID_CHECK_COUNT :
        return "Invalid check count";
    case SF::FEN::FEN_INVALID_PROMOTED_PIECE :
        return "Invalid promoted piece";
    case SF::FEN::FEN_INVALID_NB_PARTS :
        return "Invalid number of fields";
    case SF::FEN::FEN_INVALID_CHAR :
        return "Invalid piece character";
    case SF::FEN::FEN_TOUCHING_KINGS :
        return "Kings are next to each other";
    case SF::FEN::FEN_INVALID_BOARD_GEOMETRY :
        return "Invalid board size";
    case SF::FEN::FEN_INVALID_POCKET_INFO :
        return "Invalid pieces in hand";
    case SF::FEN::FEN_INVALID_SIDE_TO_MOVE :
        return "Invalid side to move";
    case SF::FEN::FEN_INVALID_CASTLING_INFO :
        return "Invalid castling rights";
    case SF::FEN::FEN_INVALID_EN_PASSANT_SQ :
        return "Invalid en passant square";
    case SF::FEN::FEN_INVALID_NUMBER_OF_KINGS :
        return "Invalid number of kings";
    case SF::FEN::FEN_INVALID_HALF_MOVE_COUNTER :
        return "Invalid half move counter";
    case SF::FEN::FEN_INVALID_MOVE_COUNTER :
        return "Invalid move counter";
    }
    return "Invalid FEN";
}

}  // namespace


/// Variant

const std::string& Variant::start_fen() const { return rules->startFen; }
int                Variant::files() const { return rules->maxFile + 1; }
int                Variant::ranks() const { return rules->maxRank + 1; }
bool               Variant::chess960() const { return rules->chess960; }
bool               Variant::two_boards() const { return rules->twoBoards; }
bool               Variant::captures_to_hand() const { return rules->capturesToHand; }

std::string Variant::fen_error(const std::string& fen, bool chess960) const {
    return to_string(SF::FEN::validate_fen(fen, rules.get(), chess960 || rules->chess960));
}


/// VariantSet

struct VariantSet::Storage {
    Storage()                          = default;
    Storage(const Storage&)            = delete;
    Storage& operator=(const Storage&) = delete;
    ~Storage() { map.clear_all(); }

    SF::VariantMap map;
};

VariantSet VariantSet::builtin() {
    static const Globals                        globals;
    static const std::shared_ptr<const Storage> storage = [] {
        auto s = std::make_shared<Storage>();
        s->map.init();
        return s;
    }();
    return VariantSet(storage);
}

VariantSet VariantSet::with(const std::string& ini, std::vector<std::string>* errors) const {
    auto s = std::make_shared<Storage>();
    for (const auto& [name, v] : storage->map)
        s->map.emplace(name, new SF::Variant(*v));

    std::istringstream input(ini);
    std::stringstream  messages;
    s->map.parse_istream<false>(input, messages);

    if (errors)
    {
        std::string line;
        while (std::getline(messages, line))
            errors->push_back(line);

        // Too large boards are skipped without a message by the parser
        std::istringstream lines(ini);
        while (std::getline(lines, line))
            if (!line.empty() && line[0] == '[')
            {
                std::string name = line.substr(1, line.find_first_of(":]") - 1);
                if (!s->map.count(name)
                    && messages.str().find("'" + name + "'") == std::string::npos)
                    errors->push_back("Variant '" + name + "' has an unsupported board size.");
            }
    }
    return VariantSet(s);
}

std::optional<Variant> VariantSet::find(const std::string& name) const {
    auto it = storage->map.find(name);
    if (it == storage->map.end())
        return std::nullopt;
    // Share ownership of the whole set, since it owns the variant
    return Variant(name, std::shared_ptr<const SF::Variant>(storage, it->second));
}

std::vector<std::string> VariantSet::names() const {
    std::vector<std::string> names;
    for (const auto& [name, v] : storage->map)
        names.push_back(name);
    return names;
}


/// Board

struct Board::State {
    State(const Variant& v, const std::string& fen, bool is960) :
        variant(v),
        startFen(fen),
        chess960(is960),
        states(1) {
        pos.set(v.rules.get(), fen, chess960, &states.back(), nullptr);
    }

    SF::Move find(std::string move) const { return SF::UCI::to_move(pos, move); }

    // SAN needs to try moves to find out about check and checkmate
    std::string san(SF::Move m, Notation n) {
        return SF::SAN::move_to_san(pos, m, to_engine(n, variant.rules.get()));
    }

    void push(SF::Move m) {
        history.push_back(SF::UCI::move(pos, m));
        moves.push_back(m);
        states.emplace_back();
        pos.do_move(m, states.back());
    }

    Variant                   variant;
    std::string               startFen;
    bool                      chess960;
    std::deque<SF::StateInfo> states;
    std::vector<SF::Move>     moves;
    std::vector<std::string>  history;
    SF::Position              pos;
};

Board::Board(std::unique_ptr<State> s) :
    state(std::move(s)) {}
Board::Board(Board&&) noexcept            = default;
Board& Board::operator=(Board&&) noexcept = default;
Board::~Board()                           = default;

std::optional<Board>
Board::create(const Variant& variant, const std::string& fen, bool chess960, std::string* error) {
    const std::string& position = fen.empty() ? variant.start_fen() : fen;
    const std::string  message  = variant.fen_error(position, chess960);
    if (error)
        *error = message;
    if (!message.empty())
        return std::nullopt;
    return Board(std::make_unique<State>(variant, position, chess960 || variant.chess960()));
}

Board Board::clone() const {
    // Positions refer to previous states, so replay the game instead of copying it
    auto copy = std::make_unique<State>(state->variant, state->startFen, state->chess960);
    for (SF::Move m : state->moves)
        copy->push(m);
    return Board(std::move(copy));
}

const Variant& Board::variant() const { return state->variant; }

std::string Board::fen() const { return state->pos.fen(); }

Color Board::turn() const {
    return state->pos.side_to_move() == SF::WHITE ? Color::White : Color::Black;
}

bool Board::is_check() const { return bool(SF::checked(state->pos)); }

std::vector<std::string> Board::legal_moves() const {
    std::vector<std::string> moves;
    for (const auto& m : SF::MoveList<SF::LEGAL>(state->pos))
        moves.push_back(SF::UCI::move(state->pos, m));
    return moves;
}

const std::vector<std::string>& Board::moves() const { return state->history; }

bool Board::push(const std::string& move) {
    const SF::Move m = state->find(move);
    if (m == SF::MOVE_NONE)
        return false;
    state->push(m);
    return true;
}

bool Board::push_san(const std::string& san, Notation notation) {
    for (const auto& m : SF::MoveList<SF::LEGAL>(state->pos))
        if (state->san(m, notation) == san)
        {
            state->push(m);
            return true;
        }
    return false;
}

bool Board::pop() {
    if (state->moves.empty())
        return false;
    state->pos.undo_move(state->moves.back());
    state->states.pop_back();
    state->moves.pop_back();
    state->history.pop_back();
    return true;
}

std::optional<std::string> Board::san(const std::string& move, Notation notation) const {
    const SF::Move m = state->find(move);
    if (m == SF::MOVE_NONE)
        return std::nullopt;
    return state->san(m, notation);
}

Result Board::result(bool claim) const {
    const SF::Position& pos = state->pos;

    // Values are from the point of view of the side to move
    auto make_result = [&](SF::Value v, Reason reason) {
        if (v == SF::VALUE_DRAW)
            return Result{Outcome::Draw, reason};
        return Result{(v > SF::VALUE_DRAW) == (pos.side_to_move() == SF::WHITE)
                        ? Outcome::WhiteWins
                        : Outcome::BlackWins,
                      reason};
    };

    SF::Value v;
    if (pos.is_immediate_game_end(v))
        return make_result(v, Reason::VariantRule);
    if (!SF::MoveList<SF::LEGAL>(pos).size())
        // The stalemate value covers the checkmate of pseudo-royal pieces
        return make_result(pos.checkers() ? pos.checkmate_value() : pos.stalemate_value(),
                           is_check() ? Reason::Checkmate : Reason::Stalemate);
    if (SF::has_insufficient_material(SF::WHITE, pos)
        && SF::has_insufficient_material(SF::BLACK, pos))
        return make_result(SF::VALUE_DRAW, Reason::InsufficientMaterial);
    if (claim && pos.is_optional_game_end(v))
        return make_result(v, Reason::OptionalRule);
    return Result{};
}

}  // namespace FairyStockfish
