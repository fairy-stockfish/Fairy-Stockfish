/*
  Stockfish, a UCI chess playing engine derived from Glaurung 2.1
  Copyright (C) 2004-2026 The Stockfish developers (see AUTHORS file)

  Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef MOVEGEN_H_INCLUDED
#define MOVEGEN_H_INCLUDED

#include <algorithm>
#include <memory>

#include "bitboard.h"
#include "types.h"

namespace Stockfish {

class Position;

enum GenType {
    CAPTURES,
    QUIETS,
    EVASIONS,
    NON_EVASIONS,
    LEGAL
};

struct ExtMove: public Move {
    int value;

    void operator=(Move m) { data = m.raw(); }

    // Inhibit unwanted implicit conversions to Move
    // with an ambiguity that yields to a compile error.
    operator float() const = delete;
};

inline bool operator<(const ExtMove& f, const ExtMove& s) { return f.value < s.value; }

/// MoveBuffer is a list of moves that grows as needed. All moves are written by
/// append(), which ensures that there is room for them. Pointers to the moves
/// are only valid until the next call of append().
class MoveBuffer {

   public:
    ExtMove* begin() const { return moves.get(); }
    ExtMove* end() const { return last; }
    void     truncate(ExtMove* newEnd) { last = newEnd; }

    void append(Move move) {
        if (last == limit)
            grow();
        *last++ = move;
    }

    // Appends the move returned by makeMove for each of the squares
    template<typename MakeMove>
    void append(Bitboard squares, MakeMove makeMove) {
        if (!squares)
            return;
        if (limit - last < SQUARE_NB)
            grow();
        ExtMove* out = last;
        while (squares)
            *out++ = makeMove(pop_lsb(squares));
        last = out;
    }

   private:
    // Adds room for at least SQUARE_NB moves
    void grow();

    std::unique_ptr<ExtMove[]> moves;
    ExtMove*                   last  = nullptr;
    ExtMove*                   limit = nullptr;
};

template<GenType>
void generate(const Position& pos, MoveBuffer& moveList);

/// acquire_move_buffer() and release_move_buffer() hand out empty buffers from
/// a per-thread pool. Buffers have to be released in reverse order.
MoveBuffer& acquire_move_buffer();
void        release_move_buffer(MoveBuffer& buffer);

/// The MoveList struct is a simple wrapper around generate(). It sometimes comes
/// in handy to use this class instead of the low level generate() function.
template<GenType T>
struct MoveList {

    explicit MoveList(const Position& pos) :
        moveList(acquire_move_buffer()) {
        generate<T>(pos, moveList);
    }
    ~MoveList() { release_move_buffer(moveList); }

    // The buffer has to be released exactly once, in reverse order of acquisition
    MoveList(const MoveList&)            = delete;
    MoveList& operator=(const MoveList&) = delete;

    const ExtMove* begin() const { return moveList.begin(); }
    const ExtMove* end() const { return moveList.end(); }
    size_t         size() const { return end() - begin(); }
    bool           contains(Move move) const { return std::find(begin(), end(), move) != end(); }

   private:
    MoveBuffer& moveList;
};

}  // namespace Stockfish

#endif  // #ifndef MOVEGEN_H_INCLUDED
