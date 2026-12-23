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

#ifndef FAIRYSTOCKFISH_H_INCLUDED
#define FAIRYSTOCKFISH_H_INCLUDED

/// Public C++ API of the Fairy-Stockfish rules library: variants, legal moves, notation
/// and game results, without search and evaluation. This header does not depend on any
/// other header of the engine or on its build flags. See the "lib" target of the Makefile.
///
/// Thread safety: VariantSet and Variant are immutable and can be shared freely between
/// threads. Different boards can be used at the same time, also with different variants.
/// A single board must not be used by several threads at the same time.
///
/// The library does not throw exceptions, errors are reported by return values.
/// It initializes itself on first use and must not be combined with the main()
/// function of the engine or other bindings in the same program.

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Stockfish {
struct Variant;
}

namespace FairyStockfish {

enum class Color {
    White,
    Black
};

enum class Notation {
    Default,  // Usual notation of the variant
    San,
    Lan,
    ShogiHosking,
    ShogiHodges,
    ShogiHodgesNumber,
    Janggi,
    XiangqiWxf,
    ThaiSan,
    ThaiLan
};

enum class Outcome {
    Ongoing,
    WhiteWins,
    BlackWins,
    Draw
};

enum class Reason {
    None,
    VariantRule,  // E.g., king of the hill, extinction, or connecting pieces
    Checkmate,
    Stalemate,
    InsufficientMaterial,
    OptionalRule  // Repetition, move counting, and similar rules that have to be claimed
};

struct Result {
    Outcome outcome = Outcome::Ongoing;
    Reason  reason  = Reason::None;
};


/// Variant is a cheap handle to the immutable rules of a variant. It stays valid
/// independently of the VariantSet it was taken from.

class Variant {
   public:
    const std::string& name() const { return variantName; }
    const std::string& start_fen() const;
    int                files() const;
    int                ranks() const;
    bool               chess960() const;
    bool               two_boards() const;
    bool               captures_to_hand() const;

    // Returns an empty string if the FEN is valid, otherwise a description of the error
    std::string fen_error(const std::string& fen, bool chess960 = false) const;

   private:
    friend class VariantSet;
    friend class Board;
    Variant(std::string name, std::shared_ptr<const Stockfish::Variant> v) :
        variantName(std::move(name)),
        rules(std::move(v)) {}

    std::string                               variantName;
    std::shared_ptr<const Stockfish::Variant> rules;
};


/// VariantSet is an immutable collection of variants. Loading further variants returns
/// a new set and does not affect existing sets, variants, and boards.

class VariantSet {
   public:
    // Variants that are part of the library
    static VariantSet builtin();

    // This set plus the variants defined in the content of a variants.ini file. Variants that
    // can not be added are left out and reported in errors.
    VariantSet with(const std::string& ini, std::vector<std::string>* errors = nullptr) const;

    std::optional<Variant>   find(const std::string& name) const;
    std::vector<std::string> names() const;

   private:
    struct Storage;
    explicit VariantSet(std::shared_ptr<const Storage> s) :
        storage(std::move(s)) {}

    std::shared_ptr<const Storage> storage;
};


/// Board is a game in progress: a position and the moves that led to it. Moves are given
/// in UCI notation. After moving from a board, it can only be assigned to or destroyed.

class Board {
   public:
    // Returns nothing if the FEN is invalid. An empty FEN is the starting position.
    static std::optional<Board> create(const Variant&     variant,
                                       const std::string& fen      = "",
                                       bool               chess960 = false,
                                       std::string*       error    = nullptr);

    Board(Board&&) noexcept;
    Board& operator=(Board&&) noexcept;
    ~Board();

    // Independent copy including the move history
    Board clone() const;

    const Variant&                  variant() const;
    std::string                     fen() const;
    Color                           turn() const;
    bool                            is_check() const;
    std::vector<std::string>        legal_moves() const;
    const std::vector<std::string>& moves() const;

    // The board is unchanged if the move is not legal, or if there is no move to take back
    bool push(const std::string& move);
    bool push_san(const std::string& san, Notation notation = Notation::Default);
    bool pop();

    // Returns nothing if the move is not legal
    std::optional<std::string> san(const std::string& move,
                                   Notation           notation = Notation::Default) const;

    // Rules that have to be claimed, like repetition, are only considered if claim is set
    Result result(bool claim = true) const;

   private:
    struct State;
    explicit Board(std::unique_ptr<State> s);

    std::unique_ptr<State> state;
};

}  // namespace FairyStockfish

#endif  // #ifndef FAIRYSTOCKFISH_H_INCLUDED
