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

template<GenType>
ExtMove* generate(const Position& pos, ExtMove* moveList);

/// Walling variants: ranks the wall-square twins of a scored list of moves and in duck chess
/// removes dominated wall squares (depth <= 0: qsearch/ProbCut, ply == 0: root).
void walling_post_process(
  const Position& pos, ExtMove* first, ExtMove*& last, Depth depth, int ply);

/// acquire_move_buffer() and release_move_buffer() hand out buffers of MAX_MOVES
/// moves from a per-thread pool. Buffers have to be released in reverse order.
ExtMove* acquire_move_buffer();
void     release_move_buffer(ExtMove* buffer);

/// The MoveList struct is a simple wrapper around generate(). It sometimes comes
/// in handy to use this class instead of the low level generate() function.
template<GenType T>
struct MoveList {

    explicit MoveList(const Position& pos) :
        moveList(acquire_move_buffer()),
        last(generate<T>(pos, moveList)) {}
    ~MoveList() { release_move_buffer(moveList); }

    // The buffer has to be released exactly once, in reverse order of acquisition
    MoveList(const MoveList&)            = delete;
    MoveList& operator=(const MoveList&) = delete;

    const ExtMove* begin() const { return moveList; }
    const ExtMove* end() const { return last; }
    size_t         size() const { return last - moveList; }
    bool           contains(Move move) const { return std::find(begin(), end(), move) != end(); }

   private:
    ExtMove* const moveList;
    ExtMove*       last;
};

}  // namespace Stockfish

#endif  // #ifndef MOVEGEN_H_INCLUDED
