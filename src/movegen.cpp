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

#include "movegen.h"

#include <cassert>
#include <initializer_list>
#include <memory>
#include <vector>

#include "bitboard.h"
#include "position.h"

namespace Stockfish {

namespace {

template<MoveType T>
ExtMove* make_move_and_gating(const Position& pos,
                              ExtMove*        moveList,
                              Color           us,
                              Square          from,
                              Square          to,
                              PieceType       pt = NO_PIECE_TYPE) {

    // Wall placing moves
    //if it's "wall or move", and they chose non-null move, skip even generating wall move
    if (pos.walling() && !(pos.wall_or_move() && (from != to)))
    {
        Bitboard b = pos.board_bb() & ~((pos.pieces() ^ from) | to);
        if (T == CASTLING)
        {
            Square kto =
              make_square(to > from ? pos.castling_kingside_file() : pos.castling_queenside_file(),
                          pos.castling_rank(us));
            Direction step = kto > from ? EAST : WEST;
            Square    rto  = kto - step;
            b ^= square_bb(to) ^ kto ^ rto;
        }
        if (T == EN_PASSANT)
            b ^= pos.capture_square(to);

        if (pos.walling_rule() == ARROW)
            b &= moves_bb(us, type_of(pos.piece_on(from)), to, pos.pieces() ^ from);

        //Any current or future wall variant must follow the walling region rule if set:
        b &= pos.walling_region(us);

        if (pos.walling_rule() == PAST)
            b &= square_bb(from);
        if (pos.walling_rule() == EDGE)
        {
            Bitboard wallsquares = pos.state()->wallSquares;

            b &= (FileABB | file_bb(pos.max_file()) | Rank1BB | rank_bb(pos.max_rank()))
               | (shift<NORTH>(wallsquares) | shift<SOUTH>(wallsquares) | shift<EAST>(wallsquares)
                  | shift<WEST>(wallsquares));
        }
        while (b)
            *moveList++ = make_gating<T>(from, to, pt, pop_lsb(b));
        return moveList;
    }

    *moveList++ = make<T>(from, to, pt);

    // Gating moves
    if (pos.seirawan_gating() && (pos.gates(us) & from))
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt_gating = pop_lsb(ps);
            if (pos.can_drop(us, pt_gating) && (pos.drop_region(us, pt_gating) & from))
                *moveList++ = make_gating<T>(from, to, pt_gating, from);
        }
    if (pos.seirawan_gating() && T == CASTLING && (pos.gates(us) & to))
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt_gating = pop_lsb(ps);
            if (pos.can_drop(us, pt_gating) && (pos.drop_region(us, pt_gating) & to))
                *moveList++ = make_gating<T>(from, to, pt_gating, to);
        }

    return moveList;
}

template<Color c, GenType Type, Direction D>
ExtMove* make_promotions(const Position& pos, ExtMove* moveList, Square to) {

    if (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS)
    {
        for (PieceSet promotions = pos.promotion_piece_types(c); promotions;)
        {
            PieceType pt = pop_msb(promotions);
            if (!pos.promotion_limit(pt) || pos.promotion_limit(pt) > pos.count(c, pt))
                moveList = make_move_and_gating<PROMOTION>(pos, moveList, pos.side_to_move(),
                                                           to - D, to, pt);
        }
        PieceType pt = pos.promoted_piece_type(PAWN);
        if (pt && !(pos.piece_promotion_on_capture() && pos.empty(to)))
            moveList =
              make_move_and_gating<PIECE_PROMOTION>(pos, moveList, pos.side_to_move(), to - D, to);
    }

    return moveList;
}

template<Color Us, GenType Type>
ExtMove* generate_drops(const Position& pos, ExtMove* moveList, PieceType pt, Bitboard b) {
    assert(Type != CAPTURES);
    // Do not generate virtual drops for perft and at root
    if (pos.can_drop(Us, pt)
        || (Type != NON_EVASIONS && pos.two_boards() && pos.allow_virtual_drop(Us, pt)))
    {
        // Restrict to valid target
        b &= pos.drop_region(Us, pt);

        // Add to move list
        if (pos.drop_promoted() && pos.promoted_piece_type(pt))
        {
            Bitboard b2 = b;
            while (b2)
                *moveList++ = make_drop(pop_lsb(b2), pt, pos.promoted_piece_type(pt));
        }
        if (!pos.can_drop(Us, pt))
            b &= pos.check_squares(pt);
        while (b)
            *moveList++ = make_drop(pop_lsb(b), pt, pt);
    }

    return moveList;
}

template<Color Us, GenType Type>
ExtMove* generate_pawn_moves(const Position& pos, ExtMove* moveList, Bitboard target) {

    if (!pos.pieces(Us, PAWN))
        return moveList;

    constexpr Color     Them    = ~Us;
    constexpr Direction Up      = pawn_push(Us);
    constexpr Direction UpRight = (Us == WHITE ? NORTH_EAST : SOUTH_WEST);
    constexpr Direction UpLeft  = (Us == WHITE ? NORTH_WEST : SOUTH_EAST);

    const Bitboard promotionZone         = pos.promotion_zone(Us);
    const Bitboard standardPromotionZone = pos.sittuyin_promotion() ? Bitboard(0) : promotionZone;
    const Bitboard doubleStepRegion      = pos.double_step_region(Us);
    const Bitboard tripleStepRegion      = pos.triple_step_region(Us);

    const Bitboard pawns      = pos.pieces(Us, PAWN);
    const Bitboard movable    = pos.board_bb(Us, PAWN) & ~pos.pieces();
    const Bitboard capturable = pos.board_bb(Us, PAWN) & pos.pieces(Them);

    target = Type == EVASIONS ? target : AllSquares;

    // Define single and double push, left and right capture, as well as respective promotion moves
    Bitboard b1 = shift<Up>(pawns) & movable & target;
    Bitboard b2 = shift<Up>(shift<Up>(pawns & doubleStepRegion) & movable) & movable & target;
    Bitboard b3 = shift<Up>(shift<Up>(shift<Up>(pawns & tripleStepRegion) & movable) & movable)
                & movable & target;
    Bitboard brc = shift<UpRight>(pawns) & capturable & target;
    Bitboard blc = shift<UpLeft>(pawns) & capturable & target;

    Bitboard b1p  = b1 & standardPromotionZone;
    Bitboard b2p  = b2 & standardPromotionZone;
    Bitboard b3p  = b3 & standardPromotionZone;
    Bitboard brcp = brc & standardPromotionZone;
    Bitboard blcp = blc & standardPromotionZone;

    // Restrict regions based on rules and move generation type
    if (pos.mandatory_pawn_promotion())
    {
        b1 &= ~standardPromotionZone;
        b2 &= ~standardPromotionZone;
        b3 &= ~standardPromotionZone;
        brc &= ~standardPromotionZone;
        blc &= ~standardPromotionZone;
    }


    // Single and double pawn pushes, no promotions
    if (Type != CAPTURES)
    {
        while (b1)
        {
            Square to = pop_lsb(b1);
            moveList  = make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up, to);
        }

        while (b2)
        {
            Square to = pop_lsb(b2);
            moveList  = make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up - Up, to);
        }

        while (b3)
        {
            Square to = pop_lsb(b3);
            moveList  = make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up - Up - Up, to);
        }
    }

    // Promotions and underpromotions
    while (brcp)
        moveList = make_promotions<Us, Type, UpRight>(pos, moveList, pop_lsb(brcp));

    while (blcp)
        moveList = make_promotions<Us, Type, UpLeft>(pos, moveList, pop_lsb(blcp));

    while (b1p)
        moveList = make_promotions<Us, Type, Up>(pos, moveList, pop_lsb(b1p));

    while (b2p)
        moveList = make_promotions<Us, Type, Up + Up>(pos, moveList, pop_lsb(b2p));

    while (b3p)
        moveList = make_promotions<Us, Type, Up + Up + Up>(pos, moveList, pop_lsb(b3p));

    // Sittuyin promotions
    if (pos.sittuyin_promotion() && (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS))
    {
        // Pawns need to be in promotion zone if there is more than one pawn
        Bitboard promotionPawns = pos.count<PAWN>(Us) > 1 ? pawns & promotionZone : pawns;
        while (promotionPawns)
        {
            Square from = pop_lsb(promotionPawns);
            for (PieceSet ps = pos.promotion_piece_types(Us); ps;)
            {
                PieceType pt = pop_msb(ps);
                if (pos.promotion_limit(pt) && pos.promotion_limit(pt) <= pos.count(Us, pt))
                    continue;
                Bitboard b = ((pos.attacks_from(Us, pt, from) & ~pos.pieces()) | from) & target;
                while (b)
                {
                    Square to = pop_lsb(b);
                    if (!(attacks_bb(Us, pt, to, pos.pieces() ^ from) & pos.pieces(Them)))
                        *moveList++ = make<PROMOTION>(from, to, pt);
                }
            }
        }
    }

    // Standard and en passant captures
    if (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS)
    {
        while (brc)
        {
            Square to = pop_lsb(brc);
            moveList  = make_move_and_gating<NORMAL>(pos, moveList, Us, to - UpRight, to);
        }

        while (blc)
        {
            Square to = pop_lsb(blc);
            moveList  = make_move_and_gating<NORMAL>(pos, moveList, Us, to - UpLeft, to);
        }

        for (Bitboard epSquares = pos.ep_squares() & ~pos.pieces(); epSquares;)
        {
            Square epSquare = pop_lsb(epSquares);

            // An en passant capture cannot resolve a discovered check (unless there non-sliding riders)
            if (Type == EVASIONS && (target & (epSquare + Up)) && !pos.non_sliding_riders())
                return moveList;

            Bitboard b = pawns & pawn_attacks_bb(Them, epSquare);

            // En passant square is already disabled for non-fairy variants if there is no attacker
            assert(b || !pos.fast_attacks());

            while (b)
                moveList =
                  make_move_and_gating<EN_PASSANT>(pos, moveList, Us, pop_lsb(b), epSquare);
        }
    }

    return moveList;
}


template<Color Us, GenType Type>
ExtMove* generate_moves(const Position& pos, ExtMove* moveList, PieceType Pt, Bitboard target) {

    assert(Pt != KING && Pt != PAWN);

    Bitboard bb = pos.pieces(Us, Pt);

    while (bb)
    {
        Square from = pop_lsb(bb);

        Bitboard  attacks        = pos.attacks_from(Us, Pt, from);
        Bitboard  quiets         = pos.moves_from(Us, Pt, from);
        Bitboard  b              = ((attacks & pos.pieces()) | (quiets & ~pos.pieces()));
        Bitboard  b1             = b & target;
        Bitboard  promotion_zone = pos.promotion_zone(Us);
        PieceType promPt         = pos.promoted_piece_type(Pt);
        Bitboard  b2             = promPt
                       && (!pos.promotion_limit(promPt)
                           || pos.promotion_limit(promPt) > pos.count(Us, promPt))
                                   ? b1
                                   : Bitboard(0);
        Bitboard  b3             = pos.piece_demotion() && pos.is_promoted(from) ? b1 : Bitboard(0);
        Bitboard  pawnPromotions =
          (pos.promotion_pawn_types(Us) & Pt)
             ? (b & (Type == EVASIONS ? target : ~pos.pieces(Us)) & promotion_zone)
             : Bitboard(0);
        Bitboard epSquares = (pos.en_passant_types(Us) & Pt)
                             ? (attacks & ~quiets & pos.ep_squares() & ~pos.pieces())
                             : Bitboard(0);

        // target squares considering pawn promotions
        if (pawnPromotions && pos.mandatory_pawn_promotion())
            b1 &= ~pawnPromotions;

        // Restrict target squares considering promotion zone
        if (b2 | b3)
        {
            if (pos.mandatory_piece_promotion())
                b1 &= (promotion_zone & from ? Bitboard(0) : ~promotion_zone)
                    | (pos.piece_promotion_on_capture() ? ~pos.pieces() : Bitboard(0));
            // Exclude quiet promotions/demotions
            if (pos.piece_promotion_on_capture())
            {
                b2 &= pos.pieces();
                b3 &= pos.pieces();
            }
            // Consider promotions/demotions into promotion zone
            if (!(promotion_zone & from))
            {
                b2 &= promotion_zone;
                b3 &= promotion_zone;
            }
        }

        while (b1)
            moveList = make_move_and_gating<NORMAL>(pos, moveList, Us, from, pop_lsb(b1));

        // Shogi-style piece promotions
        while (b2)
            *moveList++ = make<PIECE_PROMOTION>(from, pop_lsb(b2));

        // Piece demotions
        while (b3)
            *moveList++ = make<PIECE_DEMOTION>(from, pop_lsb(b3));

        // Pawn-style promotions
        if ((Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS) && pawnPromotions)
            for (PieceSet ps = pos.promotion_piece_types(Us); ps;)
            {
                PieceType ptP = pop_msb(ps);
                if (!pos.promotion_limit(ptP) || pos.promotion_limit(ptP) > pos.count(Us, ptP))
                    for (Bitboard promotions = pawnPromotions; promotions;)
                        moveList = make_move_and_gating<PROMOTION>(
                          pos, moveList, pos.side_to_move(), from, pop_lsb(promotions), ptP);
            }

        // En passant captures
        if (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS)
            while (epSquares)
                moveList =
                  make_move_and_gating<EN_PASSANT>(pos, moveList, Us, from, pop_lsb(epSquares));
    }

    return moveList;
}


template<Color Us, GenType Type>
ExtMove* generate_all(const Position& pos, ExtMove* moveList) {

    static_assert(Type != LEGAL, "Unsupported type in generate_all()");

    const Square ksq = pos.count<KING>(Us) ? pos.square<KING>(Us) : SQ_NONE;
    Bitboard     target;

    // Skip generating non-king moves when in double check
    if (Type != EVASIONS || !more_than_one(pos.checkers() & ~pos.non_sliding_riders()))
    {
        target = Type == EVASIONS     ? between_bb(ksq, lsb(pos.checkers()))
               : Type == NON_EVASIONS ? ~pos.pieces(Us)
               : Type == CAPTURES     ? pos.pieces(~Us)
                                      : ~pos.pieces();  // QUIETS

        if (Type == EVASIONS)
        {
            if (pos.checkers() & pos.non_sliding_riders())
                target = ~pos.pieces(Us);
            // Leaper attacks can not be blocked
            Square checksq = lsb(pos.checkers());
            if (LeaperAttacks[~Us][type_of(pos.piece_on(checksq))][checksq] & pos.square<KING>(Us))
                target = pos.checkers();
        }

        // Remove inaccessible squares (outside board + wall squares)
        target &= pos.board_bb();

        moveList = generate_pawn_moves<Us, Type>(pos, moveList, target);
        for (PieceSet ps = pos.piece_types() & ~(piece_set(PAWN) | KING); ps;)
            moveList = generate_moves<Us, Type>(pos, moveList, pop_lsb(ps), target);
        // generate drops
        if (pos.piece_drops() && Type != CAPTURES
            && (pos.can_drop(Us, ALL_PIECES) || pos.two_boards()))
            for (PieceSet ps = pos.piece_types(); ps;)
                moveList =
                  generate_drops<Us, Type>(pos, moveList, pop_lsb(ps), target & ~pos.pieces(~Us));

        // Castling with non-king piece
        if (pos.castling_king_piece(Us) != KING && Type != CAPTURES
            && pos.can_castle(Us & ANY_CASTLING))
        {
            Square from = pos.castling_king_square(Us);
            for (CastlingRights cr : {Us & KING_SIDE, Us & QUEEN_SIDE})
                if (!pos.castling_impeded(cr) && pos.can_castle(cr))
                    moveList = make_move_and_gating<CASTLING>(pos, moveList, Us, from,
                                                              pos.castling_rook_square(cr));
        }

        // Special moves
        if (pos.cambodian_moves() && pos.gates(Us) && Type != CAPTURES)
        {
            if (Type != EVASIONS && (pos.pieces(Us, KING) & pos.gates(Us)))
            {
                Square   from = pos.square<KING>(Us);
                Bitboard b    = PseudoAttacks[WHITE][KNIGHT][from]
                           & rank_bb(rank_of(from + (Us == WHITE ? NORTH : SOUTH))) & target
                           & ~pos.pieces();
                while (b)
                    moveList = make_move_and_gating<SPECIAL>(pos, moveList, Us, from, pop_lsb(b));
            }

            Bitboard b = pos.pieces(Us, FERS) & pos.gates(Us);
            while (b)
            {
                Square from = pop_lsb(b);
                Square to   = from + 2 * (Us == WHITE ? NORTH : SOUTH);
                if (is_ok(to) && (target & to & ~pos.pieces()))
                    moveList = make_move_and_gating<SPECIAL>(pos, moveList, Us, from, to);
            }
        }

        // Workaround for passing: Execute a non-move with any piece
        if (pos.pass(Us) && !pos.count<KING>(Us) && pos.pieces(Us))
            *moveList++ = make<SPECIAL>(lsb(pos.pieces(Us)), lsb(pos.pieces(Us)));

        //if "wall or move", generate walling action with null move
        if (pos.wall_or_move())
        {
            moveList = make_move_and_gating<SPECIAL>(pos, moveList, Us, lsb(pos.pieces(Us)),
                                                     lsb(pos.pieces(Us)));
        }
    }

    // King moves
    if (pos.count<KING>(Us))
    {
        Bitboard b = ((pos.attacks_from(Us, KING, ksq) & pos.pieces())
                      | (pos.moves_from(Us, KING, ksq) & ~pos.pieces()))
                   & (Type == EVASIONS ? ~pos.pieces(Us) : target);
        while (b)
            moveList = make_move_and_gating<NORMAL>(pos, moveList, Us, ksq, pop_lsb(b));

        // Passing move by king
        if (pos.pass(Us))
            *moveList++ = make<SPECIAL>(ksq, ksq);

        if ((Type == QUIETS || Type == NON_EVASIONS) && pos.castling_king_piece(Us) == KING
            && pos.can_castle(Us & ANY_CASTLING))
            for (CastlingRights cr : {Us & KING_SIDE, Us & QUEEN_SIDE})
                if (!pos.castling_impeded(cr) && pos.can_castle(cr))
                    moveList = make_move_and_gating<CASTLING>(pos, moveList, Us, ksq,
                                                              pos.castling_rook_square(cr));
    }

    return moveList;
}

}  // namespace


// <CAPTURES>     Generates all pseudo-legal captures plus queen promotions
// <QUIETS>       Generates all pseudo-legal non-captures and underpromotions
// <EVASIONS>     Generates all pseudo-legal check evasions
// <NON_EVASIONS> Generates all pseudo-legal captures and non-captures
//
// Returns a pointer to the end of the move list.
template<GenType Type>
ExtMove* generate(const Position& pos, ExtMove* moveList) {

    static_assert(Type != LEGAL, "Unsupported type in generate()");
    assert((Type == EVASIONS) == bool(pos.checkers()));

    Color us = pos.side_to_move();

    return us == WHITE ? generate_all<WHITE, Type>(pos, moveList)
                       : generate_all<BLACK, Type>(pos, moveList);
}

// Explicit template instantiations
template ExtMove* generate<CAPTURES>(const Position&, ExtMove*);
template ExtMove* generate<QUIETS>(const Position&, ExtMove*);
template ExtMove* generate<EVASIONS>(const Position&, ExtMove*);
template ExtMove* generate<NON_EVASIONS>(const Position&, ExtMove*);


// generate<LEGAL> generates all the legal moves in the given position

template<>
ExtMove* generate<LEGAL>(const Position& pos, ExtMove* moveList) {

    if (pos.is_immediate_game_end())
        return moveList;

    ExtMove* cur = moveList;

    moveList =
      pos.checkers() ? generate<EVASIONS>(pos, moveList) : generate<NON_EVASIONS>(pos, moveList);
    while (cur != moveList)
        if (!pos.legal(*cur) || pos.virtual_drop(*cur))
            *cur = *(--moveList);
        else
            ++cur;

    return moveList;
}

namespace {

// Duck squares after which our king cannot be captured following piece move m. The duck
// can only block one slider ray: with a non-slider attacker or two sliders attacking the
// king no duck square is safe, with a single slider only the squares between king and slider.
Bitboard duck_safe_squares(const Position& pos, Move m) {

    const Color  us = pos.side_to_move(), them = ~us;
    const Square from = from_sq(m), to = to_sq(m);

    if ((type_of(m) != NORMAL && type_of(m) != PROMOTION) || !pos.pieces(us, COMMONER)
        || type_of(pos.piece_on(to)) == COMMONER)
        return AllSquares;

    const Square   k   = from == lsb(pos.pieces(us, COMMONER)) ? to : lsb(pos.pieces(us, COMMONER));
    const Bitboard occ = (pos.pieces() ^ pos.state()->wallSquares ^ from) | to;
    const Bitboard enemies = pos.pieces(them) & ~square_bb(to);

    const Bitboard hard = ((pawn_attacks_bb(us, k) & pos.pieces(them, PAWN))
                           | (attacks_bb<KNIGHT>(k) & pos.pieces(them, KNIGHT))
                           | (attacks_bb<KING>(k) & pos.pieces(them, COMMONER)))
                        & enemies;
    const Bitboard sliders = ((attacks_bb<BISHOP>(k, occ) & pos.pieces(them, BISHOP, QUEEN))
                              | (attacks_bb<ROOK>(k, occ) & pos.pieces(them, ROOK, QUEEN)))
                           & enemies;

    if (hard || more_than_one(sliders))
        return Bitboard(0);
    return sliders ? between_bb(k, lsb(sliders)) : AllSquares;
}

}  // namespace

/// walling_post_process() is applied to a scored list of moves in walling variants. The
/// twins of a piece move (moves differing only in the wall square, generated consecutively)
/// are ranked: the best twin keeps its score, the others get a penalty (depth <= 0, i.e.
/// qsearch and ProbCut: they are removed), so that the best twins of other piece moves come
/// first. In duck chess, wall squares after which our king can be captured are tried last,
/// and in the main search below the root (depth > 0, ply > 0) these are removed (all but one
/// if none is safe), as well as wall squares that are dominated: an opponent that reaches a
/// square only along one slider ray, with another wall square between slider and square,
/// loses all of its moves by that wall square as well.
/// At least one twin of each piece move is always kept.

void walling_post_process(
  const Position& pos, ExtMove* first, ExtMove*& last, Depth depth, int ply) {

    constexpr int PieceMoveMask = (1 << (2 * SQUARE_BITS + MOVE_TYPE_BITS + PIECE_TYPE_BITS)) - 1;
    const bool    duck          = pos.walling_rule() == DUCK;
    const bool    filter        = duck && depth > 0 && ply > 0;
    const bool    dominance     = filter && depth <= 8;
    const Color   them          = ~pos.side_to_move();
    ExtMove*      out           = first;

    for (ExtMove *g = first, *e; g != last; g = e)
    {
        Bitboard keep = 0;
        for (e = g; e != last && !((e->raw() ^ g->raw()) & PieceMoveMask); ++e)
            keep |= square_bb(gating_square(*e));

        const Bitboard safe   = duck ? duck_safe_squares(pos, *g) : AllSquares;
        const Bitboard unsafe = keep & ~safe;
        keep &= safe;

        // Skip wall squares that lose the king, but keep one twin if all of them do
        Bitboard dominated = !filter ? Bitboard(0) : keep ? unsafe : unsafe & (unsafe - 1);

        if (dominance && more_than_one(keep) && type_of(pos.piece_on(to_sq(*g))) != COMMONER)
        {
            const Bitboard before = keep;
            const Bitboard occ =
              (pos.pieces() ^ pos.state()->wallSquares ^ from_sq(*g)) | to_sq(*g);
            const Bitboard enemies = pos.pieces(them) & ~square_bb(to_sq(*g));

            // Squares reached by several pieces, pawns, knights, the king or castling are not dominated
            auto push = [&](Bitboard b) {
                return them == WHITE ? shift<NORTH>(b) : shift<SOUTH>(b);
            };
            const Bitboard pawns = push(pos.pieces(them, PAWN) & enemies);
            Bitboard       fixed = pawns | push(pawns);
            if (pos.castling_rights(them))
                fixed |= rank_bb(relative_rank(them, RANK_1));
            Bitboard seen = 0, multi = 0, near = 0;
            for (Bitboard b = enemies; b;)
            {
                const Square    s   = pop_lsb(b);
                const PieceType pt  = type_of(pos.piece_on(s));
                const Bitboard  att = attacks_bb(them, pt, s, occ);
                if (pt == BISHOP || pt == ROOK || pt == QUEEN)
                {
                    multi |= seen & att;
                    seen |= att;
                    near |= attacks_bb(them, pt, s, occ | keep);
                }
                else
                    fixed |= att;
            }
            // Taking away moves could stalemate the opponent, which is a win for him
            if (popcount((fixed | seen) & ~enemies) >= 12)
            {
                const Bitboard neutral = keep & ~(fixed | seen);
                const Bitboard rest    = keep & ~neutral & ~(seen & ~near & ~multi & ~fixed);
                keep                   = rest ? rest : neutral & -neutral;
            }
            dominated |= before & ~keep;
        }

        ExtMove *start = out, *best = nullptr;
        for (ExtMove* x = g; x != e; ++x)
            if (!(dominated & square_bb(gating_square(*x))))
            {
                *out = *x;
                out->value -= !(safe & gating_square(*x)) << 18;
                if (!best || out->value > best->value)
                    best = out;
                ++out;
            }

        if (depth <= 0)
        {
            *start = *best;
            out    = start + 1;
        }
        else
            for (ExtMove* x = start; x != out; ++x)
                x->value -= (x != best) * 16000;
    }
    last = out;
}

namespace {

// Per-thread LIFO pool of move buffers. MovePicker and MoveList instances have
// strictly nested lifetimes within a thread, so buffers can be handed out and
// returned stack-wise. This keeps the large MAX_MOVES array off the machine
// stack, whose 8MB limit deep searches can otherwise exceed (see issue #957),
// and avoids a heap allocation for each MoveList.
thread_local std::vector<std::unique_ptr<ExtMove[]>> moveBuffers;
thread_local size_t                                  usedMoveBuffers = 0;

}  // namespace

ExtMove* acquire_move_buffer() {
    if (usedMoveBuffers == moveBuffers.size())
        moveBuffers.emplace_back(new ExtMove[MAX_MOVES]);
    return moveBuffers[usedMoveBuffers++].get();
}

void release_move_buffer([[maybe_unused]] ExtMove* buffer) {
    assert(usedMoveBuffers > 0 && moveBuffers[usedMoveBuffers - 1].get() == buffer);
    --usedMoveBuffers;
}

}  // namespace Stockfish
