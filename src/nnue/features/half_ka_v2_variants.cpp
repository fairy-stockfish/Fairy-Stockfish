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

//Definition of input features HalfKAv2 of NNUE evaluation function

#include "half_ka_v2_variants.h"

#include <algorithm>

#include "../../position.h"

namespace Stockfish::Eval::NNUE::Features {

// Map square to numbering on variant board
inline Square to_variant_square(Square s, const Position& pos) {
    return Square(s - rank_of(s) * (FILE_MAX - pos.max_file()));
}

// Orient a square according to perspective (rotates by 180 for black)
// Missing kings map to index 0 (SQ_A1)
inline Square HalfKAv2Variants::orient(Color perspective, Square s, const Position& pos) {
    return s != SQ_NONE
           ? to_variant_square(perspective == WHITE || (pos.flag_region(BLACK) & Rank8BB)
                                 ? s
                                 : flip_rank(s, pos.max_rank()),
                               pos)
           : SQ_A1;
}

// Index of a feature for a given king position and another piece on some square
inline IndexType HalfKAv2Variants::make_index(const NnueLayout& layout,
                                              Color             perspective,
                                              Square            s,
                                              Piece             pc,
                                              Square            ksq,
                                              const Position&   pos) {
    return IndexType(orient(perspective, s, pos) + layout.pieceSquareIndex[perspective][pc]
                     + layout.kingSquareIndex[ksq]);
}

// Index of a feature for a given king position and another piece in hand
inline IndexType HalfKAv2Variants::make_index(const NnueLayout& layout,
                                              Color             perspective,
                                              int               handCount,
                                              Piece             pc,
                                              Square            ksq,
                                              const Position&) {
    return IndexType(handCount + layout.pieceHandIndex[perspective][pc]
                     + layout.kingSquareIndex[ksq]);
}

// Number of feature slots per piece in hand, larger counts are not represented
static int hand_slots(const Position& pos) {
    return pos.nnue_use_pockets() ? 2 * (pos.max_file() + 1) : 0;
}

// The piece types with features in hand. The layout king has none, its hand
// indices would lie past the piece indices of a king bucket.
static PieceSet hand_types(const Position& pos, const NnueLayout& layout) {
    return layout.king ? pos.piece_types() & ~piece_set(layout.king) : pos.piece_types();
}

// The square of the king of the layout, if any
Square HalfKAv2Variants::king_square(const Position& pos, const NnueLayout& layout, Color c) {
    return layout.king ? pos.square(c, layout.king) : SQ_NONE;
}

// Returns whether the position has the kings required by the layout
bool HalfKAv2Variants::applicable(const Position& pos, const NnueLayout& layout) {
    // The index lists are limited to MaxActiveFeatures, which only
    // hand-edited positions exceed
    int features = popcount(pos.pieces());
    if (const int slots = hand_slots(pos))
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = hand_types(pos, layout); ps;)
                features += std::clamp(pos.count_in_hand(c, pop_lsb(ps)), 0, slots);
    if (features > int(MaxActiveFeatures))
        return false;

    return !layout.king
        || (pos.count(WHITE, layout.king) == 1 && pos.count(BLACK, layout.king) == 1);
}

// Get a list of indices for active features
void HalfKAv2Variants::append_active_indices(const Position&   pos,
                                             const NnueLayout& layout,
                                             Color             perspective,
                                             IndexList&        active) {
    Square   oriented_ksq = orient(perspective, king_square(pos, layout, perspective), pos);
    Bitboard bb           = pos.pieces(WHITE) | pos.pieces(BLACK);
    while (bb)
    {
        Square s = pop_lsb(bb);
        active.push_back(make_index(layout, perspective, s, pos.piece_on(s), oriented_ksq, pos));
    }

    // Indices for pieces in hand
    const int slots = hand_slots(pos);
    if (slots)
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = hand_types(pos, layout); ps;)
            {
                PieceType pt = pop_lsb(ps);
                for (int i = 0; i < std::min(pos.count_in_hand(c, pt), slots); i++)
                    active.push_back(
                      make_index(layout, perspective, i, make_piece(c, pt), oriented_ksq, pos));
            }
}

// append_changed_indices() : get a list of indices for recently changed features
void HalfKAv2Variants::append_changed_indices(const NnueLayout& layout,
                                              Square            ksq,
                                              const DirtyPiece& dp,
                                              Color             perspective,
                                              IndexList&        removed,
                                              IndexList&        added,
                                              const Position&   pos) {
    Square oriented_ksq = orient(perspective, ksq, pos);
    // Pieces in hand are only features if the variant uses pockets,
    // and only up to the number of slots per piece
    const int slots = hand_slots(pos);
    for (int i = 0; i < dp.dirty_num; ++i)
    {
        Piece pc = dp.piece[i];
        if (dp.from[i] != SQ_NONE)
            removed.push_back(make_index(layout, perspective, dp.from[i], pc, oriented_ksq, pos));
        else if (dp.handPiece[i] != NO_PIECE && dp.handCount[i] >= 1 && dp.handCount[i] <= slots
                 && type_of(dp.handPiece[i]) != layout.king)
            removed.push_back(make_index(layout, perspective, dp.handCount[i] - 1, dp.handPiece[i],
                                         oriented_ksq, pos));
        if (dp.to[i] != SQ_NONE)
            added.push_back(make_index(layout, perspective, dp.to[i], pc, oriented_ksq, pos));
        else if (dp.handPiece[i] != NO_PIECE && dp.handCount[i] >= 1 && dp.handCount[i] <= slots
                 && type_of(dp.handPiece[i]) != layout.king)
            added.push_back(make_index(layout, perspective, dp.handCount[i] - 1, dp.handPiece[i],
                                       oriented_ksq, pos));
    }
}

// Get the lists of indices that differ between a piece state
// and the position, and update the piece state to the position
void HalfKAv2Variants::append_changed_indices(const Position&   pos,
                                              const NnueLayout& layout,
                                              Color             perspective,
                                              PieceState&       state,
                                              IndexList&        removed,
                                              IndexList&        added) {
    Square   oriented_ksq = orient(perspective, king_square(pos, layout, perspective), pos);
    Bitboard occupied     = pos.pieces(WHITE) | pos.pieces(BLACK);

    for (Bitboard bb = state.pieceBB | occupied; bb;)
    {
        Square s      = pop_lsb(bb);
        Piece  before = state.pieces[s];
        Piece  after  = pos.piece_on(s);
        if (before == after)
            continue;

        if (before != NO_PIECE)
            removed.push_back(make_index(layout, perspective, s, before, oriented_ksq, pos));
        if (after != NO_PIECE)
            added.push_back(make_index(layout, perspective, s, after, oriented_ksq, pos));
        state.pieces[s] = after;
    }
    state.pieceBB = occupied;

    // Indices for pieces in hand
    const int slots = hand_slots(pos);
    if (slots)
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = hand_types(pos, layout); ps;)
            {
                PieceType pt     = pop_lsb(ps);
                int       before = state.handCount[c][pt];
                int       after  = std::clamp(pos.count_in_hand(c, pt), 0, slots);

                for (int i = after; i < before; i++)
                    removed.push_back(
                      make_index(layout, perspective, i, make_piece(c, pt), oriented_ksq, pos));
                for (int i = before; i < after; i++)
                    added.push_back(
                      make_index(layout, perspective, i, make_piece(c, pt), oriented_ksq, pos));
                state.handCount[c][pt] = std::int16_t(after);
            }
}

bool HalfKAv2Variants::requires_refresh(const NnueLayout& layout,
                                        const DirtyPiece& dp,
                                        Color             perspective,
                                        const Position&   pos) {
    if (pos.flip_enclosed_pieces())
        return true;

    // Any change of the own king requires a refresh, also if it is not
    // the moved piece (e.g. one of several kings captured or blasted)
    if (layout.king)
        for (int i = 0; i < dp.dirty_num; ++i)
            if (dp.piece[i] == make_piece(perspective, layout.king))
                return true;

    return false;
}

}  // namespace Stockfish::Eval::NNUE::Features
