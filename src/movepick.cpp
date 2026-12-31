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

#include "movepick.h"

#include <cassert>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "bitboard.h"
#include "misc.h"
#include "position.h"
#include "psqt.h"

namespace Stockfish {

namespace {

enum Stages {
    MAIN_TT,
    CAPTURE_INIT,
    GOOD_CAPTURE,
    QUIET_INIT,
    GOOD_QUIET,
    BAD_CAPTURE,
    BAD_QUIET,

    // generate evasion moves
    EVASION_TT,
    EVASION_INIT,
    EVASION,
    PROBCUT_TT,
    PROBCUT_INIT,
    PROBCUT,
    QSEARCH_TT,
    QCAPTURE_INIT,
    QCAPTURE
};

#ifdef USE_AVX512
// Load the Move, and the ExtMove value, into all lanes of 512-bit registers
static void splat_extmove(const ExtMove& m, __m512i& move, __m512i& value) {
    move  = _mm512_set1_epi32(m.raw());
    value = _mm512_set1_epi32(m.value);
}

// Sorts up to 16 moves.
struct MoveSorter {
    static constexpr int MAX_ELEMENTS = 16;
    __m512i              sortedValues, sortedMoves;

    explicit MoveSorter(const ExtMove& first) {
        splat_extmove(first, sortedMoves, sortedValues);

        // Set the uninitialized move values to INT_MIN, so that they sort less than any other move
        sortedValues = _mm512_mask_set1_epi32(sortedValues, ~1, std::numeric_limits<int>::min());
    }

    void insert(const ExtMove& m) {
        __m512i move, value;
        splat_extmove(m, move, value);

        // Mask of all elements except the insertion point
        assert(m.value != std::numeric_limits<int>::min());
        const u16 expand = _kadd_mask16(_mm512_cmplt_epi32_mask(sortedValues, value), -1);

        sortedValues = _mm512_mask_expand_epi32(value, expand, sortedValues);
        sortedMoves  = _mm512_mask_expand_epi32(move, expand, sortedMoves);
    }

    void write_sorted(ExtMove* moves, isize count) const {
        static_assert(sizeof(ExtMove) == 8);
        assert(count <= MAX_ELEMENTS);

        // Because values and moves are stored separately, we need to reassemble the ExtMoves
        auto write = [&](int offset, const __m512i indices) {
            const __m512i extMoves = _mm512_permutex2var_epi32(sortedMoves, indices, sortedValues);
            const isize   storeCount = count - offset;

            if (storeCount > 0)
                _mm512_mask_storeu_epi64(moves + offset, (1 << storeCount) - 1, extMoves);
        };

        write(0, _mm512_setr_epi32(0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23));
        write(8, _mm512_setr_epi32(8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31));
    }
};
#endif

// Sort moves in descending order up to and including a given limit.
// The order of moves smaller than the limit is left unspecified.
void partial_insertion_sort(ExtMove* begin, ExtMove* end, int limit) {
    if (begin == end)
        return;

    ExtMove *sortedEnd = begin, *p = begin + 1;

#ifdef USE_AVX512
    MoveSorter sorter(*begin);
    for (; p < end; ++p)
    {
        if (p->value >= limit)
        {
            if (sortedEnd - begin + 1 >= MoveSorter::MAX_ELEMENTS)  // sorter full
                break;

            sorter.insert(*p);
            *p = *++sortedEnd;
        }
    }
    sorter.write_sorted(begin, sortedEnd - begin + 1);
    // Use scalar implementation for any remaining elements
#endif

    for (; p < end; ++p)
        if (p->value >= limit)
        {
            ExtMove tmp = *p, *q;
            *p          = *++sortedEnd;
            for (q = sortedEnd; q != begin && *(q - 1) < tmp; --q)
                *q = *(q - 1);
            *q = tmp;
        }
}

}  // namespace


MovePicker::~MovePicker() { release_move_buffer(moves); }

// Constructors of the MovePicker class. As arguments, we pass information
// to decide which class of moves to emit, to help sorting the (presumably)
// good moves first, and how important move ordering is at the current node.

// MovePicker constructor for the main search and for the quiescence search
MovePicker::MovePicker(const Position&              p,
                       Move                         ttm,
                       Depth                        d,
                       const ButterflyHistory*      mh,
                       const GateHistory*           dh,
                       const LowPlyHistory*         lph,
                       const CapturePieceToHistory* cph,
                       const PieceToHistory**       ch,
                       const SharedHistories*       sh,
                       int                          pl) :
    pos(p),
    mainHistory(mh),
    gateHistory(dh),
    lowPlyHistory(lph),
    captureHistory(cph),
    continuationHistory(ch),
    sharedHistory(sh),
    ttMove(ttm),
    depth(d),
    ply(pl),
    moves(acquire_move_buffer()) {

    if (pos.checkers())
        stage = EVASION_TT + !(ttm && pos.pseudo_legal(ttm));

    else
        stage = (depth > 0 ? MAIN_TT : QSEARCH_TT) + !(ttm && pos.pseudo_legal(ttm));
}

/// MovePicker constructor for ProbCut: we generate captures with SEE greater
/// than or equal to the given threshold.
MovePicker::MovePicker(
  const Position& p, Move ttm, Value th, const GateHistory* dh, const CapturePieceToHistory* cph) :
    pos(p),
    gateHistory(dh),
    captureHistory(cph),
    ttMove(ttm),
    threshold(th),
    moves(acquire_move_buffer()) {

    assert(!pos.checkers());

    stage = PROBCUT_TT + !(ttm && pos.capture_stage(ttm) && pos.pseudo_legal(ttm));
}

// Assigns a numerical value to each move in a list, used for sorting.
// Captures are ordered by Most Valuable Victim (MVV), preferring captures
// with a good history. Quiet moves are ordered using the history tables.
template<GenType Type>
void MovePicker::score() {

    static_assert(Type == CAPTURES || Type == QUIETS || Type == EVASIONS, "Wrong type");

    // Squares attacked by enemy pieces of lesser value than a given piece type
    [[maybe_unused]] Bitboard threatByLesser[PIECE_TYPE_NB], threatenedPieces = Bitboard(0);
    [[maybe_unused]] Bitboard attackedByThem = Bitboard(0);
    if constexpr (Type == QUIETS)
    {
        Color    us = pos.side_to_move();
        Bitboard attacksBy[PIECE_TYPE_NB];
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt  = pop_lsb(ps);
            attacksBy[pt] = pos.count(~us, pt) ? pos.attacks_by(~us, pt) : Bitboard(0);
            attackedByThem |= attacksBy[pt];
        }
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt       = pop_lsb(ps);
            threatByLesser[pt] = Bitboard(0);
            for (PieceSet ps2 = pos.piece_types(); ps2;)
            {
                PieceType pt2 = pop_lsb(ps2);
                // The king is threatened by any piece
                if (pt == KING || PieceValue[MG][pt2] < PieceValue[MG][pt])
                    threatByLesser[pt] |= attacksBy[pt2];
            }
            // Pieces threatened by pieces of lesser material value
            threatenedPieces |= pos.pieces(us, pt) & threatByLesser[pt];
        }
    }

    if constexpr (Type == QUIETS)
    {
        // The tables of the side to move and the current ply are looked up once
        // per move list instead of once per move, since the shared histories are
        // atomic and their loads would otherwise not be hoisted out of the loop.
        const Color           us          = pos.side_to_move();
        const auto&           mainHist    = (*mainHistory)[us];
        const auto&           gateHist    = (*gateHistory)[us];
        const auto&           pawnHist    = sharedHistory->pawn_entry(pos);
        const PieceToHistory& contHist0   = *continuationHistory[0];
        const PieceToHistory& contHist1   = *continuationHistory[1];
        const PieceToHistory& contHist2   = *continuationHistory[2];
        const PieceToHistory& contHist3   = *continuationHistory[3];
        const PieceToHistory& contHist5   = *continuationHistory[5];
        const bool            usePawnHist = !PSQT::lowPiecesOnly;
        const bool            mustCapture = pos.must_capture();

        // The low ply history only exists for the first plies
        const auto* lowPlyHist = ply < LOW_PLY_HISTORY_SIZE ? &(*lowPlyHistory)[ply] : nullptr;

        // Moves that only differ in the gating square are generated in a row
        // and share all terms except for the gate history
        Move lastMove  = Move::none();
        int  lastValue = 0;

        for (auto& m : *this)
        {
            // The gate history is only filled by walling variants
            const int gateValue = 4 * gateHist[gating_square(m)];

            if (m.equal_except_gate(lastMove))
            {
                m.value = lastValue + gateValue;
                continue;
            }

            const Square    to   = m.to_sq();
            const Piece     pc   = pos.moved_piece(m);
            const PieceType pt   = type_of(pc);
            const int       slot = history_slot(pc);

            // histories
            int v = 2 * mainHist[from_to(m)];
            // With a single class of pieces the key of the pawn history is close to the
            // key of the position, so the pawn history hardly generalizes
            if (usePawnHist)
                v += 2 * pawnHist[slot][to];
            v += contHist0[slot][to];
            v += contHist1[slot][to];
            v += contHist2[slot][to];
            v += contHist3[slot][to];
            v += contHist5[slot][to];

            // bonus for checks
            v += ((pos.check_squares(pt) & to) && pos.see_ge(m, -75)) * 16384;

            // penalty for moving to a square threatened by a lesser piece
            // or bonus for escaping an attack by a lesser piece.
            // With mandatory captures, moving to an attacked square forces a capture
            if (mustCapture)
                v += 16384 * bool(attackedByThem & to);

            else if (type_of(m) != DROP && pt != KING)
            {
                Square from = from_sq(m);
                int    t    = 20 * (bool(threatenedPieces & from) - bool(threatByLesser[pt] & to));
                v += int(PieceValue[MG][pt]) * t;
            }

            if (lowPlyHist)
                v += 8 * (*lowPlyHist)[from_to(m)] / (1 + ply);

            m.value = v + gateValue;

            // The exchange evaluation of checks can depend on the gating square
            lastMove  = pos.check_squares(pt) & to ? Move::none() : m;
            lastValue = v;
        }
        return;
    }

    for (auto& m : *this)
    {
        if constexpr (Type == CAPTURES)
            m.value =
              7 * int(PieceValue[MG][pos.piece_on(to_sq(m))]) * !pos.must_capture()
              + (*gateHistory)[pos.side_to_move()][gating_square(m)]
              + (*captureHistory)[pos.moved_piece(m)][to_sq(m)][type_of(pos.piece_on(to_sq(m)))];

        else  // Type == EVASIONS
        {
            if (pos.capture_stage(m))
                m.value = PieceValue[MG][pos.piece_on(to_sq(m))] + (1 << 28);
            else
                m.value = (*mainHistory)[pos.side_to_move()][from_to(m)]
                        + (*continuationHistory[0])[history_slot(pos.moved_piece(m))][to_sq(m)];
        }
    }
}

// Returns the next move satisfying a predicate function.
// This never returns the TT move, as it was emitted before.
template<typename Pred>
Move MovePicker::select(Pred filter) {

    for (; cur < endCur; ++cur)
        if (*cur != ttMove && filter())
            return *cur++;

    return Move::none();
}

// This is the most important method of the MovePicker class. We emit one
// new pseudo-legal move on every call until there are no more moves left,
// picking the move with the highest score from a list of generated moves.
Move MovePicker::next_move() {

    constexpr int goodQuietThreshold = -14000;
top:
    switch (stage)
    {

    case MAIN_TT :
    case EVASION_TT :
    case QSEARCH_TT :
    case PROBCUT_TT :
        ++stage;
        assert(pos.legal(ttMove) == MoveList<LEGAL>(pos).contains(ttMove)
               || pos.virtual_drop(ttMove));
        return ttMove;

    case CAPTURE_INIT :
    case PROBCUT_INIT :
    case QCAPTURE_INIT :
        generate<CAPTURES>(pos, moves);
        cur             = moves.begin();
        endCur          = moves.end();
        captureCount    = endCur - cur;
        badCaptureCount = 0;

        score<CAPTURES>();
        partial_insertion_sort(cur, endCur, std::numeric_limits<int>::min());
        ++stage;
        goto top;

    case GOOD_CAPTURE :
        if (select([&]() {
                if (pos.see_ge(*cur, -cur->value / 18
                                       - 500 * (pos.captures_to_hand() && pos.gives_check(*cur))))
                    return true;
                std::swap(moves.begin()[badCaptureCount++], *cur);
                return false;
            }))
            return *(cur - 1);

        ++stage;
        [[fallthrough]];

    case QUIET_INIT :
        // Skip quiet moves in case of mandatory captures
        if (!skipQuiets && !(pos.must_capture() && pos.has_capture()))
        {
            generate<QUIETS>(pos, moves);
            cur    = moves.begin() + captureCount;
            endCur = moves.end();

            score<QUIETS>();
            partial_insertion_sort(cur, endCur, -3560 * depth);
        }

        ++stage;
        [[fallthrough]];

    case GOOD_QUIET :
        if (!skipQuiets && select([&]() { return cur->value > goodQuietThreshold; }))
            return *(cur - 1);

        // Prepare the pointers to loop over the bad captures
        cur    = moves.begin();
        endCur = cur + badCaptureCount;

        ++stage;
        [[fallthrough]];

    case BAD_CAPTURE :
        if (select([]() { return true; }))
            return *(cur - 1);

        // Prepare the pointers to loop over quiets again
        cur    = moves.begin() + captureCount;
        endCur = moves.end();

        ++stage;
        [[fallthrough]];

    case BAD_QUIET :
        if (!skipQuiets)
            return select([&]() { return cur->value <= goodQuietThreshold; });

        return Move::none();

    case EVASION_INIT :
        generate<EVASIONS>(pos, moves);
        cur    = moves.begin();
        endCur = moves.end();

        score<EVASIONS>();
        partial_insertion_sort(cur, endCur, std::numeric_limits<int>::min());
        ++stage;
        [[fallthrough]];

    case EVASION :
    case QCAPTURE :
        return select([]() { return true; });

    case PROBCUT :
        return select([&]() { return pos.see_ge(*cur, threshold); });
    }

    assert(false);
    return Move::none();  // Silence warning
}

void MovePicker::skip_quiet_moves() { skipQuiets = true; }

// this function must be called after all quiet moves and captures have been generated
}  // namespace Stockfish
