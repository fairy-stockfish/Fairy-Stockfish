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
void make_move_and_gating(const Position& pos,
                          MoveBuffer&     moveList,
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
            Direction step = to > from ? EAST : WEST;
            Square    rto  = kto - step;
            b ^= square_bb(to) ^ kto ^ rto;
        }
        if (T == EN_PASSANT)
            b ^= pos.capture_square(to);

        if (pos.blast_on_capture() && pos.capture(make<T>(from, to, pt)))
        {
            // The wall is placed after the explosion, including on squares
            // vacated by bycatch and by the capturing piece itself.
            Bitboard blast = attacks_bb<KING>(to) & (pos.pieces(WHITE) | pos.pieces(BLACK))
                           & ~pos.pieces(PAWN) & ~square_bb(from);
            for (PieceSet ps = pos.blast_immune_types(); ps;)
                blast &= ~pos.pieces(pop_lsb(ps));
            PieceType movedType = T == PROMOTION ? pt
                                : T == PIECE_PROMOTION
                                  ? pos.promoted_piece_type(type_of(pos.piece_on(from)))
                                : T == PIECE_DEMOTION ? type_of(pos.unpromoted_piece_on(from))
                                                      : type_of(pos.piece_on(from));
            if (!(pos.blast_immune_types() & movedType))
                blast |= to;
            b |= blast;
        }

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
        moveList.append(b, [&](Square gate) { return make_gating<T>(from, to, pt, gate); });
        return;
    }

    moveList.append(make<T>(from, to, pt));

    // Gating moves
    if (pos.seirawan_gating() && (pos.gates(us) & from))
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt_gating = pop_lsb(ps);
            if (pos.can_drop(us, pt_gating) && (pos.drop_region(us, pt_gating) & from))
                moveList.append(make_gating<T>(from, to, pt_gating, from));
        }
    if (pos.seirawan_gating() && T == CASTLING && (pos.gates(us) & to))
        for (PieceSet ps = pos.piece_types(); ps;)
        {
            PieceType pt_gating = pop_lsb(ps);
            if (pos.can_drop(us, pt_gating) && (pos.drop_region(us, pt_gating) & to))
                moveList.append(make_gating<T>(from, to, pt_gating, to));
        }
}

template<Color c, GenType Type, Direction D>
void make_promotions(const Position& pos, MoveBuffer& moveList, Square to) {

    if (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS)
    {
        for (PieceSet promotions = pos.promotion_piece_types(c); promotions;)
        {
            PieceType pt = pop_msb(promotions);
            if (!pos.promotion_limit(pt) || pos.promotion_limit(pt) > pos.count(c, pt))
                make_move_and_gating<PROMOTION>(pos, moveList, pos.side_to_move(), to - D, to, pt);
        }
        PieceType pt = pos.promoted_piece_type(PAWN);
        if (pt && !(pos.piece_promotion_on_capture() && pos.empty(to)))
            make_move_and_gating<PIECE_PROMOTION>(pos, moveList, pos.side_to_move(), to - D, to);
    }
}

template<Color Us, GenType Type>
void generate_drops(const Position& pos, MoveBuffer& moveList, PieceType pt, Bitboard b) {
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
            const PieceType promPt = pos.promoted_piece_type(pt);
            moveList.append(b, [&](Square to) { return make_drop(to, pt, promPt); });
        }
        if (!pos.can_drop(Us, pt))
            b &= pos.check_squares(pt);
        moveList.append(b, [&](Square to) { return make_drop(to, pt, pt); });
    }
}

template<Color Us, GenType Type>
void generate_pawn_moves(const Position& pos, MoveBuffer& moveList, Bitboard target) {

    if (!pos.pieces(Us, PAWN))
        return;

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
            make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up, to);
        }

        while (b2)
        {
            Square to = pop_lsb(b2);
            make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up - Up, to);
        }

        while (b3)
        {
            Square to = pop_lsb(b3);
            make_move_and_gating<NORMAL>(pos, moveList, Us, to - Up - Up - Up, to);
        }
    }

    // Promotions and underpromotions
    while (brcp)
        make_promotions<Us, Type, UpRight>(pos, moveList, pop_lsb(brcp));

    while (blcp)
        make_promotions<Us, Type, UpLeft>(pos, moveList, pop_lsb(blcp));

    while (b1p)
        make_promotions<Us, Type, Up>(pos, moveList, pop_lsb(b1p));

    while (b2p)
        make_promotions<Us, Type, Up + Up>(pos, moveList, pop_lsb(b2p));

    while (b3p)
        make_promotions<Us, Type, Up + Up + Up>(pos, moveList, pop_lsb(b3p));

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
                        moveList.append(make<PROMOTION>(from, to, pt));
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
            make_move_and_gating<NORMAL>(pos, moveList, Us, to - UpRight, to);
        }

        while (blc)
        {
            Square to = pop_lsb(blc);
            make_move_and_gating<NORMAL>(pos, moveList, Us, to - UpLeft, to);
        }

        for (Bitboard epSquares = pos.ep_squares() & ~pos.pieces(); epSquares;)
        {
            Square epSquare = pop_lsb(epSquares);

            // An en passant capture cannot resolve a discovered check (unless there non-sliding riders)
            if (Type == EVASIONS && (target & (epSquare + Up)) && !pos.non_sliding_riders())
                return;

            Bitboard b = pawns & pawn_attacks_bb(Them, epSquare);

            // En passant square is already disabled for non-fairy variants if there is no attacker
            assert(b || !pos.fast_attacks());

            while (b)
                make_move_and_gating<EN_PASSANT>(pos, moveList, Us, pop_lsb(b), epSquare);
        }
    }
}


// Target squares of a piece. Captures and quiet moves are looked up separately,
// so only evaluate what is required for the given move generation type.
template<Color Us, GenType Type>
Bitboard destinations(const Position& pos, PieceType pt, Square from) {

    if (Type == CAPTURES)
        return pos.attacks_from(Us, pt, from);
    if (Type == QUIETS)
        return pos.moves_from(Us, pt, from);
    if (!(DivergentTypes & (pt == KING ? pos.king_type() : pt)))
    {
        assert(pos.attacks_from(Us, pt, from) == pos.moves_from(Us, pt, from));
        return pos.attacks_from(Us, pt, from);
    }
    return (pos.attacks_from(Us, pt, from) & pos.pieces())
         | (pos.moves_from(Us, pt, from) & ~pos.pieces());
}


template<Color Us, GenType Type>
void generate_moves(const Position& pos, MoveBuffer& moveList, PieceType Pt, Bitboard target) {

    assert(Pt != KING && Pt != PAWN);

    Bitboard bb = pos.pieces(Us, Pt);

    if (!bb)
        return;

    // Rules that only depend on the piece type
    const Bitboard  promotion_zone = pos.promotion_zone(Us);
    const PieceType promPt         = pos.promoted_piece_type(Pt);
    const bool      canPromote =
      promPt
      && (!pos.promotion_limit(promPt) || pos.promotion_limit(promPt) > pos.count(Us, promPt));
    const bool canDemote     = pos.piece_demotion();
    const bool promotionPawn = pos.promotion_pawn_types(Us) & Pt;
    const bool enPassant     = pos.en_passant_types(Us) & Pt;

    while (bb)
    {
        Square   from = pop_lsb(bb);
        Bitboard b1;
        Bitboard pawnPromotions = 0;
        Bitboard epSquares      = 0;

        if (promotionPawn || enPassant)
        {
            Bitboard attacks = pos.attacks_from(Us, Pt, from);
            Bitboard quiets  = pos.moves_from(Us, Pt, from);
            Bitboard b       = ((attacks & pos.pieces()) | (quiets & ~pos.pieces()));

            b1 = b & target;
            if (promotionPawn)
                pawnPromotions = b & (Type == EVASIONS ? target : ~pos.pieces(Us)) & promotion_zone;
            if (enPassant)
                epSquares = attacks & ~quiets & pos.ep_squares() & ~pos.pieces();
        }
        else
            b1 = destinations<Us, Type>(pos, Pt, from) & target;

        Bitboard b2 = canPromote ? b1 : Bitboard(0);
        Bitboard b3 = canDemote && pos.is_promoted(from) ? b1 : Bitboard(0);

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
            make_move_and_gating<NORMAL>(pos, moveList, Us, from, pop_lsb(b1));

        // Shogi-style piece promotions
        moveList.append(b2, [&](Square to) { return make<PIECE_PROMOTION>(from, to); });

        // Piece demotions
        moveList.append(b3, [&](Square to) { return make<PIECE_DEMOTION>(from, to); });

        // Pawn-style promotions
        if ((Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS) && pawnPromotions)
            for (PieceSet ps = pos.promotion_piece_types(Us); ps;)
            {
                PieceType ptP = pop_msb(ps);
                if (!pos.promotion_limit(ptP) || pos.promotion_limit(ptP) > pos.count(Us, ptP))
                    for (Bitboard promotions = pawnPromotions; promotions;)
                        make_move_and_gating<PROMOTION>(pos, moveList, pos.side_to_move(), from,
                                                        pop_lsb(promotions), ptP);
            }

        // En passant captures
        if (Type == CAPTURES || Type == EVASIONS || Type == NON_EVASIONS)
            while (epSquares)
                make_move_and_gating<EN_PASSANT>(pos, moveList, Us, from, pop_lsb(epSquares));
    }
}


template<Color Us, GenType Type>
void generate_all(const Position& pos, MoveBuffer& moveList) {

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

        generate_pawn_moves<Us, Type>(pos, moveList, target);
        for (PieceSet ps = pos.piece_types() & ~(piece_set(PAWN) | KING); ps;)
            generate_moves<Us, Type>(pos, moveList, pop_lsb(ps), target);
        // generate drops
        if (pos.piece_drops() && Type != CAPTURES
            && (pos.can_drop(Us, ALL_PIECES) || pos.two_boards()))
            for (PieceSet ps = pos.piece_types(); ps;)
                generate_drops<Us, Type>(pos, moveList, pop_lsb(ps), target & ~pos.pieces(~Us));

        // Castling with non-king piece
        if (pos.castling_king_piece(Us) != KING && Type != CAPTURES
            && pos.can_castle(Us & ANY_CASTLING))
        {
            Square from = pos.castling_king_square(Us);
            for (CastlingRights cr : {Us & KING_SIDE, Us & QUEEN_SIDE})
                if (!pos.castling_impeded(cr) && pos.can_castle(cr))
                    make_move_and_gating<CASTLING>(pos, moveList, Us, from,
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
                    make_move_and_gating<SPECIAL>(pos, moveList, Us, from, pop_lsb(b));
            }

            Bitboard b = pos.pieces(Us, FERS) & pos.gates(Us);
            while (b)
            {
                Square from = pop_lsb(b);
                Square to   = from + 2 * (Us == WHITE ? NORTH : SOUTH);
                if (is_ok(to) && (target & to & ~pos.pieces()))
                    make_move_and_gating<SPECIAL>(pos, moveList, Us, from, to);
            }
        }

        // Workaround for passing: Execute a non-move with any piece
        if (Type != CAPTURES && pos.pass(Us) && !pos.count<KING>(Us) && pos.pieces(Us))
            moveList.append(make<SPECIAL>(lsb(pos.pieces(Us)), lsb(pos.pieces(Us))));

        //if "wall or move", generate walling action with null move
        if (Type != CAPTURES && pos.wall_or_move())
        {
            make_move_and_gating<SPECIAL>(pos, moveList, Us, lsb(pos.pieces(Us)),
                                          lsb(pos.pieces(Us)));
        }
    }

    // King moves
    if (pos.count<KING>(Us))
    {
        Bitboard b =
          destinations<Us, Type>(pos, KING, ksq) & (Type == EVASIONS ? ~pos.pieces(Us) : target);
        while (b)
            make_move_and_gating<NORMAL>(pos, moveList, Us, ksq, pop_lsb(b));

        // Passing move by king
        if (Type != CAPTURES && pos.pass(Us))
            moveList.append(make<SPECIAL>(ksq, ksq));

        if ((Type == QUIETS || Type == NON_EVASIONS) && pos.castling_king_piece(Us) == KING
            && pos.can_castle(Us & ANY_CASTLING))
            for (CastlingRights cr : {Us & KING_SIDE, Us & QUEEN_SIDE})
                if (!pos.castling_impeded(cr) && pos.can_castle(cr))
                    make_move_and_gating<CASTLING>(pos, moveList, Us, ksq,
                                                   pos.castling_rook_square(cr));
    }
}

}  // namespace


// <CAPTURES>     Generates all pseudo-legal captures plus queen promotions
// <QUIETS>       Generates all pseudo-legal non-captures and underpromotions
// <EVASIONS>     Generates all pseudo-legal check evasions
// <NON_EVASIONS> Generates all pseudo-legal captures and non-captures
//
// The moves are appended to the given buffer.
template<GenType Type>
void generate(const Position& pos, MoveBuffer& moveList) {

    static_assert(Type != LEGAL, "Unsupported type in generate()");
    assert((Type == EVASIONS) == bool(pos.checkers()));

    Color us = pos.side_to_move();

    us == WHITE ? generate_all<WHITE, Type>(pos, moveList)
                : generate_all<BLACK, Type>(pos, moveList);
}

// Explicit template instantiations
template void generate<CAPTURES>(const Position&, MoveBuffer&);
template void generate<QUIETS>(const Position&, MoveBuffer&);
template void generate<EVASIONS>(const Position&, MoveBuffer&);
template void generate<NON_EVASIONS>(const Position&, MoveBuffer&);


// generate<LEGAL> generates all the legal moves in the given position

template<>
void generate<LEGAL>(const Position& pos, MoveBuffer& moveList) {

    if (pos.is_immediate_game_end())
        return;

    pos.checkers() ? generate<EVASIONS>(pos, moveList) : generate<NON_EVASIONS>(pos, moveList);

    ExtMove *cur = moveList.begin(), *end = moveList.end();
    while (cur != end)
        if (!pos.legal(*cur) || pos.virtual_drop(*cur))
            *cur = *(--end);
        else
            ++cur;
    moveList.truncate(end);
}

void MoveBuffer::grow() {
    const size_t size     = last - begin();
    const size_t capacity = 2 * (limit - begin()) + SQUARE_NB;

    std::unique_ptr<ExtMove[]> larger(new ExtMove[capacity]);
    std::copy(begin(), end(), larger.get());
    moves = std::move(larger);
    last  = begin() + size;
    limit = begin() + capacity;
}

namespace {

// Per-thread LIFO pool of move buffers. MovePicker and MoveList instances have
// strictly nested lifetimes within a thread, so buffers can be handed out and
// returned stack-wise. This keeps the moves off the machine stack, whose 8MB
// limit deep searches can otherwise exceed (see issue #957), and avoids a heap
// allocation for each MoveList.
thread_local std::vector<std::unique_ptr<MoveBuffer>> moveBuffers;
thread_local size_t                                   usedMoveBuffers = 0;

}  // namespace

MoveBuffer& acquire_move_buffer() {
    if (usedMoveBuffers == moveBuffers.size())
        moveBuffers.emplace_back(new MoveBuffer);
    MoveBuffer& buffer = *moveBuffers[usedMoveBuffers++];
    buffer.truncate(buffer.begin());
    return buffer;
}

void release_move_buffer([[maybe_unused]] MoveBuffer& buffer) {
    assert(usedMoveBuffers > 0 && moveBuffers[usedMoveBuffers - 1].get() == &buffer);
    --usedMoveBuffers;
}

}  // namespace Stockfish
