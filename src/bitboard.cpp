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

#include <algorithm>
#include <bitset>

#include "bitboard.h"
#include "misc.h"
#include "piece.h"

namespace Stockfish {

uint8_t PopCnt16[1 << 16];
uint8_t SquareDistance[SQUARE_NB][SQUARE_NB];

Bitboard  LineBB[SQUARE_NB][SQUARE_NB];
Bitboard  BetweenBB[SQUARE_NB][SQUARE_NB];
Bitboard  PseudoAttacks[COLOR_NB][PIECE_TYPE_NB][SQUARE_NB];
Bitboard  PseudoMoves[2][COLOR_NB][PIECE_TYPE_NB][SQUARE_NB];
Bitboard  LeaperAttacks[COLOR_NB][PIECE_TYPE_NB][SQUARE_NB];
Bitboard  LeaperMoves[2][COLOR_NB][PIECE_TYPE_NB][SQUARE_NB];
Bitboard  SquareBB[SQUARE_NB];
Bitboard  BoardSizeBB[FILE_NB][RANK_NB];
RiderType AttackRiderTypes[PIECE_TYPE_NB];
PieceSet  PinUnsafeTypes;
PieceSet  DivergentTypes;
PieceSet  SniperTypes;
RiderType MoveRiderTypes[2][PIECE_TYPE_NB];

Magic Magics[RIDER_TYPE_NB][SQUARE_NB];

namespace {

// Rider directions
const std::map<Direction, int> RookDirectionsV{{NORTH, 0}, {SOUTH, 0}};
const std::map<Direction, int> RookDirectionsH{{EAST, 0}, {WEST, 0}};
const std::map<Direction, int> BishopDirections{
  {NORTH_EAST, 0}, {SOUTH_EAST, 0}, {SOUTH_WEST, 0}, {NORTH_WEST, 0}};
const std::map<Direction, int> BishopDirectionsD{{NORTH_EAST, 0}, {SOUTH_WEST, 0}};
const std::map<Direction, int> BishopDirectionsA{{NORTH_WEST, 0}, {SOUTH_EAST, 0}};
const std::map<Direction, int> LameDabbabaDirections{
  {2 * NORTH, 0}, {2 * EAST, 0}, {2 * SOUTH, 0}, {2 * WEST, 0}};
const std::map<Direction, int> HorseDirectionsL{
  {NORTH + 2 * EAST, 0}, {2 * NORTH + WEST, 0}, {SOUTH + 2 * WEST, 0}, {2 * SOUTH + EAST, 0}};
const std::map<Direction, int> HorseDirectionsR{
  {2 * NORTH + EAST, 0}, {NORTH + 2 * WEST, 0}, {2 * SOUTH + WEST, 0}, {SOUTH + 2 * EAST, 0}};
const std::map<Direction, int> HorseDirections{
  {2 * SOUTH + WEST, 0}, {2 * SOUTH + EAST, 0}, {SOUTH + 2 * WEST, 0}, {SOUTH + 2 * EAST, 0},
  {NORTH + 2 * WEST, 0}, {NORTH + 2 * EAST, 0}, {2 * NORTH + WEST, 0}, {2 * NORTH + EAST, 0}};
const std::map<Direction, int> ElephantDirections{
  {2 * NORTH_EAST, 0}, {2 * SOUTH_EAST, 0}, {2 * SOUTH_WEST, 0}, {2 * NORTH_WEST, 0}};
const std::map<Direction, int> JanggiElephantDirectionsH{{EAST + 2 * NORTH_EAST, 0},
                                                         {EAST + 2 * SOUTH_EAST, 0},
                                                         {WEST + 2 * SOUTH_WEST, 0},
                                                         {WEST + 2 * NORTH_WEST, 0}};
const std::map<Direction, int> JanggiElephantDirectionsV{{NORTH + 2 * NORTH_EAST, 0},
                                                         {NORTH + 2 * NORTH_WEST, 0},
                                                         {SOUTH + 2 * SOUTH_EAST, 0},
                                                         {SOUTH + 2 * SOUTH_WEST, 0}};
const std::map<Direction, int> GrasshopperDirectionsV{{NORTH, 1}, {SOUTH, 1}};
const std::map<Direction, int> GrasshopperDirectionsH{{EAST, 1}, {WEST, 1}};
const std::map<Direction, int> GrasshopperDirectionsD{{NORTH_EAST, 1}, {SOUTH_WEST, 1}};
const std::map<Direction, int> GrasshopperDirectionsA{{NORTH_WEST, 1}, {SOUTH_EAST, 1}};

enum MovementType {
    RIDER,
    HOPPER,
    LAME_LEAPER,
    HOPPER_RANGE
};

// Movements covered by each rider type. Every type has its own magics. The
// number of table entries grows exponentially with the number of squares in the
// mask, so riders with many of them are split into several types.
struct Rider {
    RiderType                       type;
    MovementType                    movement;
    const std::map<Direction, int>& directions;
};

const Rider Riders[] = {{RIDER_BISHOP, RIDER, BishopDirections},
                        {RIDER_ROOK_H, RIDER, RookDirectionsH},
                        {RIDER_ROOK_V, RIDER, RookDirectionsV},
                        {RIDER_CANNON_H, HOPPER, RookDirectionsH},
                        {RIDER_CANNON_V, HOPPER, RookDirectionsV},
                        {RIDER_CANNON_D, HOPPER, BishopDirectionsD},
                        {RIDER_CANNON_A, HOPPER, BishopDirectionsA},
                        {RIDER_LAME_DABBABA, LAME_LEAPER, LameDabbabaDirections},
                        {RIDER_HORSE, LAME_LEAPER, HorseDirections},
                        {RIDER_ELEPHANT, LAME_LEAPER, ElephantDirections},
                        {RIDER_JANGGI_ELEPHANT_H, LAME_LEAPER, JanggiElephantDirectionsH},
                        {RIDER_JANGGI_ELEPHANT_V, LAME_LEAPER, JanggiElephantDirectionsV},
                        {RIDER_NIGHTRIDER_L, RIDER, HorseDirectionsL},
                        {RIDER_NIGHTRIDER_R, RIDER, HorseDirectionsR},
                        {RIDER_GRASSHOPPER_H, HOPPER, GrasshopperDirectionsH},
                        {RIDER_GRASSHOPPER_V, HOPPER, GrasshopperDirectionsV},
                        {RIDER_GRASSHOPPER_D, HOPPER, GrasshopperDirectionsD},
                        {RIDER_GRASSHOPPER_A, HOPPER, GrasshopperDirectionsA}};

// Number of entries in the attack tables of all riders and squares
#ifdef LARGEBOARDS
constexpr size_t AttackTableSize = 0x80460;
#else
constexpr size_t AttackTableSize = 0x6D20;
#endif

// Highest number of squares in a mask, reached by the bishop on a 12x10 board
constexpr int MaxMaskSquares = 14;

Bitboard* init_magics(const Rider& rider, Bitboard* table);

template<MovementType MT>
Bitboard sliding_attack(const std::map<Direction, int>& directions,
                        Square                          sq,
                        Bitboard                        occupied,
                        Color                           c = WHITE) {
    assert(MT != LAME_LEAPER);

    Bitboard attack = 0;

    for (auto const& [d, limit] : directions)
    {
        int  count  = 0;
        bool hurdle = false;
        for (Square s = sq + (c == WHITE ? d : -d);
             is_ok(s) && distance(s, s - (c == WHITE ? d : -d)) <= 2; s += (c == WHITE ? d : -d))
        {
            if (MT != HOPPER || hurdle)
            {
                attack |= s;
                // For hoppers we consider limit == 1 as a grasshopper,
                // but limit > 1 as a limited distance hopper
                if (limit && !(MT == HOPPER_RANGE && limit == 1) && ++count >= limit)
                    break;
            }

            if (occupied & s)
            {
                if (MT == HOPPER && !hurdle)
                    hurdle = true;
                else
                    break;
            }
        }
    }

    return attack;
}

// Returns the squares that can block a rider or a hopper. The last square in
// each direction is not included, since there is no square behind it.
Bitboard rider_path(const std::map<Direction, int>& directions, Square s) {
    Bitboard b = 0;
    for (const auto& i : directions)
        if (Bitboard ray = sliding_attack<RIDER>({{i.first, 0}}, s, 0))
            b |= ray ^ (i.first > 0 ? msb(ray) : lsb(ray));
    return b;
}

Bitboard lame_leaper_path(Direction d, Square s) {
    Direction dr = d > 0 ? NORTH : SOUTH;
    Direction df = (std::abs(d % NORTH) < NORTH / 2 ? d % NORTH : -(d % NORTH)) < 0 ? WEST : EAST;
    Square    to = s + d;
    Bitboard  b  = 0;
    if (!is_ok(to) || distance(s, to) >= 4)
        return b;
    while (s != to)
    {
        int diff = std::abs(file_of(to) - file_of(s)) - std::abs(rank_of(to) - rank_of(s));
        if (diff > 0)
            s += df;
        else if (diff < 0)
            s += dr;
        else
            s += df + dr;

        if (s != to)
            b |= s;
    }
    return b;
}

Bitboard lame_leaper_path(const std::map<Direction, int>& directions, Square s) {
    Bitboard b = 0;
    for (const auto& i : directions)
        b |= lame_leaper_path(i.first, s);
    return b;
}

Bitboard
lame_leaper_attack(const std::map<Direction, int>& directions, Square s, Bitboard occupied) {
    Bitboard b = 0;
    for (const auto& i : directions)
    {
        Square to = s + i.first;
        if (is_ok(to) && distance(s, to) < 4 && !(lame_leaper_path(i.first, s) & occupied))
            b |= to;
    }
    return b;
}

// Returns the bitboard of target square for the given step
// from the given square. If the step is off the board, returns empty bitboard.
Bitboard safe_destination(Square s, int step) {
    Square to = Square(s + step);
    return is_ok(to) && distance(s, to) <= 3 ? square_bb(to) : Bitboard(0);
}
}

// Returns an ASCII representation of a bitboard suitable
// to be printed to standard output. Useful for debugging.
std::string Bitboards::pretty(Bitboard b) {

    std::string s = "+---+---+---+---+---+---+---+---+---+---+---+---+\n";

    for (Rank r = RANK_MAX; r >= RANK_1; --r)
    {
        for (File f = FILE_A; f <= FILE_MAX; ++f)
            s += b & make_square(f, r) ? "| X " : "|   ";

        s += "| " + std::to_string(1 + r) + "\n+---+---+---+---+---+---+---+---+---+---+---+---+\n";
    }
    s += "  a   b   c   d   e   f   g   h   i   j   k   l\n";

    return s;
}

/// Bitboards::init_pieces() initializes piece move/attack bitboards and rider types

void Bitboards::init_pieces() {

    PinUnsafeTypes = NO_PIECE_SET;
    SniperTypes    = NO_PIECE_SET;
    DivergentTypes = NO_PIECE_SET;

    for (PieceType pt = PAWN; pt <= KING; ++pt)
    {
        const PieceInfo* pi = pieceMap.find(pt)->second;

        // Detect rider types
        for (auto modality : {MODALITY_QUIET, MODALITY_CAPTURE})
        {
            for (bool initial : {false, true})
            {
                // We do not support initial captures
                if (modality == MODALITY_CAPTURE && initial)
                    continue;
                auto& riderTypes =
                  modality == MODALITY_CAPTURE ? AttackRiderTypes[pt] : MoveRiderTypes[initial][pt];
                riderTypes      = NO_RIDER;
                auto add_riders = [&](const std::map<Direction, int>& directions, auto covers) {
                    for (auto const& [d, limit] : directions)
                        for (const Rider& r : Riders)
                            if (r.directions.count(d) && covers(r, limit))
                                riderTypes |= r.type;
                };
                add_riders(pi->steps[initial][modality], [](const Rider& r, int limit) {
                    return limit && r.movement == LAME_LEAPER;
                });
                add_riders(pi->slider[initial][modality],
                           [](const Rider& r, int) { return r.movement == RIDER; });
                add_riders(pi->hopper[initial][modality], [](const Rider& r, int limit) {
                    return r.movement == HOPPER
                        && (limit == 1) == bool(r.type & GRASSHOPPER_RIDERS);
                });
            }
        }

        // Pieces whose attacks are not fully covered by slider_blockers()
        if (AttackRiderTypes[pt] & NON_SLIDING_RIDERS)
            PinUnsafeTypes |= pt;

        // Pieces whose captures and quiet moves can differ
        if (pi->steps[0][MODALITY_QUIET] != pi->steps[0][MODALITY_CAPTURE]
            || pi->slider[0][MODALITY_QUIET] != pi->slider[0][MODALITY_CAPTURE]
            || pi->hopper[0][MODALITY_QUIET] != pi->hopper[0][MODALITY_CAPTURE]
            || !pi->steps[1][MODALITY_QUIET].empty() || !pi->slider[1][MODALITY_QUIET].empty()
            || !pi->hopper[1][MODALITY_QUIET].empty())
            DivergentTypes |= pt;

        // Initialize move/attack bitboards
        for (Color c : {WHITE, BLACK})
        {
            for (Square s = SQ_A1; s <= SQ_MAX; ++s)
            {
                for (auto modality : {MODALITY_QUIET, MODALITY_CAPTURE})
                {
                    for (bool initial : {false, true})
                    {
                        // We do not support initial captures
                        if (modality == MODALITY_CAPTURE && initial)
                            continue;
                        auto& pseudo = modality == MODALITY_CAPTURE
                                       ? PseudoAttacks[c][pt][s]
                                       : PseudoMoves[initial][c][pt][s];
                        auto& leaper = modality == MODALITY_CAPTURE
                                       ? LeaperAttacks[c][pt][s]
                                       : LeaperMoves[initial][c][pt][s];
                        pseudo       = 0;
                        leaper       = 0;
                        for (auto const& [d, limit] : pi->steps[initial][modality])
                        {
                            pseudo |= safe_destination(s, c == WHITE ? d : -d);
                            if (!limit)
                                leaper |= safe_destination(s, c == WHITE ? d : -d);
                        }
                        Bitboard sliding =
                          sliding_attack<RIDER>(pi->slider[initial][modality], s, 0, c);
                        // Leaps overlapping slides beyond adjacent squares
                        // hide pins from slider_blockers()
                        if (modality == MODALITY_CAPTURE)
                            for (Bitboard overlap = sliding & leaper; overlap;)
                                if (distance(s, pop_lsb(overlap)) > 1)
                                    PinUnsafeTypes |= pt;
                        pseudo |= sliding;
                        // Hoppers need a hurdle, so they can not reach adjacent squares
                        Bitboard hops =
                          sliding_attack<HOPPER_RANGE>(pi->hopper[initial][modality], s, 0, c);
                        for (auto const& [d, limit] : pi->hopper[initial][modality])
                            hops &= ~safe_destination(s, c == WHITE ? d : -d);
                        pseudo |= hops;
                    }
                }
                // Pieces with attacks that can be blocked
                if (PseudoAttacks[c][pt][s] != LeaperAttacks[c][pt][s])
                    SniperTypes |= pt;
            }
        }
    }
}


/// Bitboards::init_squares() initializes the tables of the squares and board sizes, which
/// is all that the parser of the variants needs. It is called at startup.

void Bitboards::init_squares() {

    for (unsigned i = 0; i < (1 << 16); ++i)
        PopCnt16[i] = uint8_t(std::bitset<16>(i).count());

    for (Square s = SQ_A1; s <= SQ_MAX; ++s)
        SquareBB[s] = make_bitboard(s);

    for (File f = FILE_A; f <= FILE_MAX; ++f)
        for (Rank r = RANK_1; r <= RANK_MAX; ++r)
            BoardSizeBB[f][r] = forward_file_bb(BLACK, make_square(f, r))
                              | SquareBB[make_square(f, r)]
                              | (f > FILE_A ? BoardSizeBB[f - 1][r] : Bitboard(0));
}

/// Bitboards::init() initializes various bitboard tables. It is called at
/// startup and relies on global objects to be already zero-initialized.

void Bitboards::init() {

    init_squares();

    for (Square s1 = SQ_A1; s1 <= SQ_MAX; ++s1)
        for (Square s2 = SQ_A1; s2 <= SQ_MAX; ++s2)
            SquareDistance[s1][s2] = std::max(distance<File>(s1, s2), distance<Rank>(s1, s2));

    // The attack tables are allocated at startup, so that a universal binary only
    // takes memory for the build that is used.
    static Bitboard* const attackTable = new Bitboard[AttackTableSize];

    Bitboard* table = attackTable;
    for (const Rider& rider : Riders)
        table = init_magics(rider, table);
    assert(table == attackTable + AttackTableSize);

    init_pieces();

    for (Square s1 = SQ_A1; s1 <= SQ_MAX; ++s1)
    {
        for (PieceType pt : {BISHOP, ROOK})
            for (Square s2 = SQ_A1; s2 <= SQ_MAX; ++s2)
            {
                if (PseudoAttacks[WHITE][pt][s1] & s2)
                {
                    LineBB[s1][s2] =
                      (attacks_bb(WHITE, pt, s1, 0) & attacks_bb(WHITE, pt, s2, 0)) | s1 | s2;
                    BetweenBB[s1][s2] = (attacks_bb(WHITE, pt, s1, square_bb(s2))
                                         & attacks_bb(WHITE, pt, s2, square_bb(s1)));
                }
                BetweenBB[s1][s2] |= s2;
            }
    }
}

namespace {

// attacks_reference() computes the attacks of a rider step by step

Bitboard attacks_reference(const Rider& rider, Square s, Bitboard occupied) {
    return rider.movement == LAME_LEAPER ? lame_leaper_attack(rider.directions, s, occupied)
         : rider.movement == HOPPER      ? sliding_attack<HOPPER>(rider.directions, s, occupied)
                                         : sliding_attack<RIDER>(rider.directions, s, occupied);
}

// init_magics() computes all attacks of a rider type at startup and returns the
// end of the used part of the table. Magic bitboards are used to look up attacks
// of pieces that can be blocked. As a reference see
// www.chessprogramming.org/Magic_Bitboards. In particular, here we use the so
// called "fancy" approach.

Bitboard* init_magics(const Rider& rider, Bitboard* table) {

    Magic* magics = Magics[rider_index(rider.type)];

    // PRNG seeds to find the magics in the shortest time. They were determined by trying
    // consecutive seeds for each rank and choosing the one that needs the fewest table
    // accesses for the magics of all riders on this rank. Most of them are needed for the
    // bishop, which has the largest masks.
#ifdef LARGEBOARDS
    constexpr int seeds[RANK_NB] = {9483, 1053, 12957, 4862, 19412, 6503, 21281, 4117, 9092, 22651};
#elif defined(IS_64BIT)
    constexpr int seeds[RANK_NB] = {26130, 145093, 123910, 131539, 112513, 94034, 129553, 72285};
#else
    constexpr int seeds[RANK_NB] = {9102, 2, 24769, 12371, 13846, 27974, 15150, 16174};
#endif

    Bitboard* occupancy = new Bitboard[1 << MaxMaskSquares];
    Bitboard* reference = new Bitboard[1 << MaxMaskSquares];
    Bitboard  b;
    int*      epoch = new int[1 << MaxMaskSquares]();
    int       cnt = 0, size = 0;

    for (Square s = SQ_A1; s <= SQ_MAX; ++s)
    {
        // Given a square 's', the mask is the bitboard of the squares that can
        // block an attack from 's'. The index must be big enough to contain
        // all the attacks for each possible subset of the mask and so is 2 power
        // the number of 1s of the mask. Hence we deduce the size of the shift to
        // apply to the 64 or 32 bits word to get the index. The mask can be empty,
        // e.g., for the anti-diagonal of a corner, and shifting by the full width
        // is undefined.
        Magic& m = magics[s];
        // The mask for hoppers is unlimited distance, even if the hopper is limited distance (e.g., grasshopper)
        m.mask = rider.movement == LAME_LEAPER ? lame_leaper_path(rider.directions, s)
                                               : rider_path(rider.directions, s);
        assert(popcount(m.mask) <= MaxMaskSquares);
#ifdef LARGEBOARDS
        m.shift =
          HasPext ? popcount(Bitboard(uint64_t(m.mask))) : 64 - std::max(popcount(m.mask), 1);
#else
        m.shift = (Is64Bit ? 64 : 32) - std::max(popcount(m.mask), 1);
#endif

        // Set the offset for the attacks table of the square. We have individual
        // table sizes for each square with "Fancy Magic Bitboards".
        m.attacks = s == SQ_A1 ? table : magics[s - 1].attacks + size;

        // Use Carry-Rippler trick to enumerate all subsets of masks[s] and
        // store the corresponding sliding attack bitboard in reference[].
        b = size = 0;
        do
        {
            occupancy[size] = b;
            reference[size] = attacks_reference(rider, s, b);

            if (HasPext)
                m.attacks[m.index(b)] = reference[size];

            size++;
            b = (b - m.mask) & m.mask;
        } while (b);

        if (HasPext)
            continue;

        // Start with the magic of a previous rider if it has the same mask (e.g.,
        // cannon and rook), since it is usually valid for both.
        m.magic = 0;
        for (const auto& other : Magics)
            if (other[s].mask == m.mask)
                m.magic = other[s].magic;

        PRNG rng(seeds[rank_of(s)]);

        // Find a magic for square 's' picking up an (almost) random number
        // until we find the one that passes the verification test.
        for (int i = 0;;)
        {
            // A good magic must map every possible occupancy to an index that
            // looks up the correct sliding attack in the attacks[s] database.
            // Note that we build up the database for square 's' as a side
            // effect of verifying the magic. Keep track of the attempt count
            // and save it in epoch[], little speed-up trick to avoid resetting
            // m.attacks[] after every failed attempt.
            for (++cnt, i = 0; i < size; ++i)
            {
                unsigned idx = m.index(occupancy[i]);

                if (epoch[idx] < cnt)
                {
                    epoch[idx]     = cnt;
                    m.attacks[idx] = reference[i];
                }
                else if (m.attacks[idx] != reference[i])
                    break;
            }

            if (i == size)
                break;

#ifdef LARGEBOARDS
            // The lower half of a candidate is the upper half of the next one
            m.magic = (m.magic << 64) | rng.sparse_rand<Bitboard>();
#else
            m.magic = rng.sparse_rand<Bitboard>();
#endif
        }
    }

    delete[] occupancy;
    delete[] reference;
    delete[] epoch;

    return magics[SQ_MAX].attacks + size;
}
}

}  // namespace Stockfish
