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
#include <cassert>
#include <cstddef>  // For offsetof()
#include <cstring>  // For std::memset, std::memcmp
#include <iomanip>
#include <sstream>
#include <string_view>

#include "bitboard.h"
#include "misc.h"
#include "movegen.h"
#include "position.h"
#include "thread.h"
#include "tt.h"
#include "uci.h"
#include "syzygy/tbprobe.h"

using std::string;

namespace Stockfish {

namespace Zobrist {

Key psq[PIECE_NB][SQUARE_NB];
Key enpassant[FILE_NB];
Key castling[CASTLING_RIGHT_NB];
Key side, noPawns;
Key inHand[PIECE_NB][SQUARE_NB];
Key checks[COLOR_NB][CHECKS_NB];
Key wall[SQUARE_NB];
Key endgame[EG_EVAL_NB];

// Key for the number of pieces of a kind in hand. Negative counts only
// occur for virtual drops in two-board variants and use the top entries.
static Key hand(Piece pc, int count) {
    assert(count > -SQUARE_NB && count < SQUARE_NB);
    return inHand[pc][count >= 0 ? count : SQUARE_NB + count];
}
}


/// operator<<(Position) returns an ASCII representation of the position

std::ostream& operator<<(std::ostream& os, const Position& pos) {

    os << "\n ";
    for (File f = FILE_A; f <= pos.max_file(); ++f)
        os << "+---";
    os << "+\n";

    for (Rank r = pos.max_rank(); r >= RANK_1; --r)
    {
        for (File f = FILE_A; f <= pos.max_file(); ++f)
            if (pos.state()->wallSquares & make_square(f, r))
                os << " | *";
            else if (pos.unpromoted_piece_on(make_square(f, r)))
                os << " |+" << pos.piece_to_char()[pos.unpromoted_piece_on(make_square(f, r))];
            else if (((pos.captures_to_hand() && !pos.drop_loop()) || pos.two_boards())
                     && pos.is_promoted(make_square(f, r)))
                os << " |~" << pos.piece_to_char()[pos.piece_on(make_square(f, r))];
            else
                os << " | " << pos.piece_to_char()[pos.piece_on(make_square(f, r))];

#ifdef LARGEBOARDS
        os << " |" << (pos.max_rank() == RANK_10 && CurrentProtocol != UCI_GENERAL ? r : 1 + r);
#else
        os << " |" << (1 + r);
#endif
        if (r == pos.max_rank() || r == RANK_1)
        {
            Color c = r == RANK_1 ? WHITE : BLACK;
            if (c == pos.side_to_move())
                os << " *";
            else
                os << "  ";
            if (!pos.free_drops() && (pos.piece_drops() || pos.seirawan_gating()))
            {
                os << " [";
                for (PieceType pt = KING; pt >= PAWN; --pt)
                    os << std::string(pos.count_in_hand(c, pt),
                                      pos.piece_to_char()[make_piece(c, pt)]);
                os << "]";
            }
        }
        os << "\n ";
        for (File f = FILE_A; f <= pos.max_file(); ++f)
            os << "+---";
        os << "+\n";
    }

    for (File f = FILE_A; f <= pos.max_file(); ++f)
        os << "   " << char('a' + f);
    os << "\n";
    os << "\nFen: " << pos.fen() << "\nSfen: " << pos.fen(true) << "\nKey: " << std::hex
       << std::uppercase << std::setfill('0') << std::setw(16) << pos.key() << std::setfill(' ')
       << std::dec << "\nCheckers: ";

    for (Bitboard b = pos.checkers(); b;)
        os << UCI::square(pos, pop_lsb(b)) << " ";

    os << "\nChased: ";
    for (Bitboard b = pos.state()->chased; b;)
        os << UCI::square(pos, pop_lsb(b)) << " ";

    if (int(Tablebases::MaxCardinality) >= popcount(pos.pieces()) && !pos.can_castle(ANY_CASTLING))
    {
        StateInfo st;

        Position p;
        p.set(pos.variant(), pos.fen(), pos.is_chess960(), &st, pos.this_thread());
        Tablebases::ProbeState s1, s2;
        Tablebases::WDLScore   wdl = Tablebases::probe_wdl(p, &s1);
        int                    dtz = Tablebases::probe_dtz(p, &s2);
        os << "\nTablebases WDL: " << std::setw(4) << wdl << " (" << s1 << ")"
           << "\nTablebases DTZ: " << std::setw(4) << dtz << " (" << s2 << ")";
    }

    return os;
}


// Marcel van Kervinck's cuckoo algorithm for fast detection of "upcoming repetition"
// situations. Description of the algorithm in the following paper:
// http://web.archive.org/web/20201107002606/https://marcelk.net/2013-04-06/paper/upcoming-rep-v2.pdf

// First and second hash functions for indexing the cuckoo tables
#ifdef LARGEBOARDS
inline int H1(Key h) { return h & 0x7fff; }
inline int H2(Key h) { return (h >> 16) & 0x7fff; }
#else
inline int H1(Key h) { return h & 0x1fff; }
inline int H2(Key h) { return (h >> 16) & 0x1fff; }
#endif

// Cuckoo tables with Zobrist hashes of valid reversible moves, and the moves themselves
#ifdef LARGEBOARDS
Key  cuckoo[65536];
Move cuckooMove[65536];
#else
Key  cuckoo[8192];
Move cuckooMove[8192];
#endif


// Initializes at startup the various arrays used to compute hash keys
void Position::init() {

    PRNG rng(1070372);

    for (Color c : {WHITE, BLACK})
        for (PieceType pt = PAWN; pt <= KING; ++pt)
            for (Square s = SQ_A1; s <= SQ_MAX; ++s)
                Zobrist::psq[make_piece(c, pt)][s] = rng.rand<Key>();

    for (File f = FILE_A; f <= FILE_MAX; ++f)
        Zobrist::enpassant[f] = rng.rand<Key>();

    for (int cr = NO_CASTLING; cr <= ANY_CASTLING; ++cr)
        Zobrist::castling[cr] = rng.rand<Key>();

    Zobrist::side    = rng.rand<Key>();
    Zobrist::noPawns = rng.rand<Key>();

    for (Color c : {WHITE, BLACK})
        for (int n = 0; n < CHECKS_NB; ++n)
            Zobrist::checks[c][n] = rng.rand<Key>();

    for (Color c : {WHITE, BLACK})
        for (PieceType pt = PAWN; pt <= KING; ++pt)
            for (int n = 0; n < SQUARE_NB; ++n)
                Zobrist::inHand[make_piece(c, pt)][n] = rng.rand<Key>();

    for (Square s = SQ_A1; s <= SQ_MAX; ++s)
        Zobrist::wall[s] = rng.rand<Key>();

    for (int i = NO_EG_EVAL; i < EG_EVAL_NB; ++i)
        Zobrist::endgame[i] = rng.rand<Key>();

    // Prepare the cuckoo tables
    std::fill(std::begin(cuckoo), std::end(cuckoo), 0);
    std::fill(std::begin(cuckooMove), std::end(cuckooMove), Move::none());
    [[maybe_unused]] int count = 0;
    for (Color c : {WHITE, BLACK})
        for (PieceSet ps = CHESS_PIECES & ~piece_set(PAWN); ps;)
        {
            Piece pc = make_piece(c, pop_lsb(ps));
            for (Square s1 = SQ_A1; s1 <= SQ_MAX; ++s1)
                for (Square s2 = Square(s1 + 1); s2 <= SQ_MAX; ++s2)
                    if ((type_of(pc) != PAWN) && (attacks_bb(c, type_of(pc), s1, 0) & s2))
                    {
                        Move move = make_move(s1, s2);
                        Key  key  = Zobrist::psq[pc][s1] ^ Zobrist::psq[pc][s2] ^ Zobrist::side;
                        int  i    = H1(key);
                        while (true)
                        {
                            std::swap(cuckoo[i], key);
                            std::swap(cuckooMove[i], move);
                            if (move == MOVE_NONE)  // Arrived at empty slot?
                                break;
                            i = (i == H1(key)) ? H2(key)
                                               : H1(key);  // Push victim to alternative slot
                        }
                        count++;
                    }
        }
#ifdef LARGEBOARDS
    assert(count == 9344);
#else
    assert(count == 3668);
#endif
}

Key Position::material_key(EndgameEval e) const { return st->materialKey ^ Zobrist::endgame[e]; }


/// Position::set() initializes the position object with the given FEN string.
/// This function is not very robust - make sure that input FENs are correct,
/// this is assumed to be the responsibility of the GUI.

Position& Position::set(const Variant*  v,
                        const string&   fenStr,
                        bool            isChess960,
                        StateInfo*      si,
                        Search::Worker* th,
                        bool            sfen) {
    /*
   A FEN string defines a particular position using only the ASCII character set.

   A FEN string contains six fields separated by a space. The fields are:

   1) Piece placement (from white's perspective). Each rank is described, starting
      with rank 8 and ending with rank 1. Within each rank, the contents of each
      square are described from file A through file H. Following the Standard
      Algebraic Notation (SAN), each piece is identified by a single letter taken
      from the standard English names. White pieces are designated using upper-case
      letters ("PNBRQK") whilst Black uses lowercase ("pnbrqk"). Blank squares are
      noted using digits 1 through 8 (the number of blank squares), and "/"
      separates ranks.

   2) Active color. "w" means white moves next, "b" means black.

   3) Castling availability. If neither side can castle, this is "-". Otherwise,
      this has one or more letters: "K" (White can castle kingside), "Q" (White
      can castle queenside), "k" (Black can castle kingside), and/or "q" (Black
      can castle queenside).

   4) En passant target square (in algebraic notation). If there's no en passant
      target square, this is "-". If a pawn has just made a 2-square move, this
      is the position "behind" the pawn. Following X-FEN standard, this is recorded only
      if there is a pawn in position to make an en passant capture, and if there really
      is a pawn that might have advanced two squares.

   5) Halfmove clock. This is the number of halfmoves since the last pawn advance
      or capture. This is used to determine if a draw can be claimed under the
      fifty-move rule.

   6) Fullmove number. The number of the full move. It starts at 1, and is
      incremented after Black's move.
*/

    unsigned char      col, row, token;
    size_t             idx;
    std::istringstream ss(fenStr);

    std::memset(this, 0, sizeof(Position));
    std::memset(si, 0, sizeof(StateInfo));
    st = si;

    var = v;

    ss >> std::noskipws;

    Rank   r  = max_rank();
    Square sq = SQ_A1 + r * NORTH;

    // 1. Piece placement
    while ((ss >> token) && !isspace(token))
    {
        if (isdigit(token))
        {
#ifdef LARGEBOARDS
            if (isdigit(ss.peek()))
            {
                sq += 10 * (token - '0') * EAST;
                ss >> token;
            }
#endif
            sq += (token - '0') * EAST;  // Advance the given number of files
        }

        else if (token == '/')
        {
            sq = SQ_A1 + --r * NORTH;
            if (!is_ok(sq))
                break;
        }

        // Stop before pieces in hand
        else if (token == '[')
            break;

        // Ignore pieces outside the board and wait for next / or [ to return to a valid state
        else if (!is_ok(sq) || file_of(sq) > max_file() || rank_of(sq) > r)
            continue;

        // Wall square
        else if (token == '*')
        {
            st->wallSquares |= sq;
            byTypeBB[ALL_PIECES] |= sq;
            ++sq;
        }

        else if ((idx = piece_to_char().find(token)) != string::npos
                 || (idx = piece_to_char_synonyms().find(token)) != string::npos)
        {
            if (ss.peek() == '~')
                ss >> token;
            put_piece(Piece(idx), sq, token == '~');
            ++sq;
        }

        // Promoted shogi pieces
        else if (token == '+' && (idx = piece_to_char().find(ss.peek())) != string::npos
                 && promoted_piece_type(type_of(Piece(idx))))
        {
            ss >> token;
            put_piece(make_piece(color_of(Piece(idx)), promoted_piece_type(type_of(Piece(idx)))),
                      sq, true, Piece(idx));
            ++sq;
        }
    }
    // Pieces in hand
    if (!isspace(token))
        while ((ss >> token) && !isspace(token))
        {
            if (token == ']')
                continue;
            else if ((idx = piece_to_char().find(token)) != string::npos)
                add_to_hand(Piece(idx));
        }

    // 2. Active color
    ss >> token;
    sideToMove = (token != (sfen ? 'w' : 'b') ? WHITE : BLACK);  // Invert colors for SFEN
    ss >> token;

    // 3-4. Skip parsing castling and en passant flags if not present
    st->epSquares                 = 0;
    st->castlingKingSquare[WHITE] = st->castlingKingSquare[BLACK] = SQ_NONE;
    if (!isdigit(ss.peek()) && !sfen)
    {
        // 3. Castling availability. Compatible with 3 standards: Normal FEN standard,
        // Shredder-FEN that uses the letters of the columns on which the rooks began
        // the game instead of KQkq and also X-FEN standard that, in case of Chess960,
        // if an inner rook is associated with the castling right, the castling tag is
        // replaced by the file letter of the involved rook, as for the Shredder-FEN.
        while ((ss >> token) && !isspace(token))
        {
            Square rsq;
            Color  c = islower(token) ? BLACK : WHITE;

            token = char(toupper(token));

            if (castling_enabled() && token == 'K')
                for (rsq = make_square(var->castlingRookKingsideFile, castling_rank(c));
                     (!(castling_rook_pieces(c) & type_of(piece_on(rsq)))
                      || color_of(piece_on(rsq)) != c)
                     && file_of(rsq) > FILE_A;
                     --rsq)
                {}

            else if (castling_enabled() && token == 'Q')
                for (rsq = make_square(var->castlingRookQueensideFile, castling_rank(c));
                     (!(castling_rook_pieces(c) & type_of(piece_on(rsq)))
                      || color_of(piece_on(rsq)) != c)
                     && file_of(rsq) < max_file();
                     ++rsq)
                {}

            else if (token >= 'A' && token <= 'A' + max_file())
                rsq = make_square(File(token - 'A'), castling_rank(c));

            else
                continue;

            // Determine castling "king" position
            if (castling_enabled() && st->castlingKingSquare[c] == SQ_NONE)
            {
                Bitboard castlingKings =
                  pieces(c, castling_king_piece(c)) & rank_bb(castling_rank(c));
                // Ambiguity resolution for 960 variants with more than one "king"
                // e.g., EAH means that an e-file king can castle with a- and h-file rooks
                st->castlingKingSquare[c] =
                  isChess960 && piece_on(rsq) == make_piece(c, castling_king_piece(c)) ? rsq
                  : castlingKings && (!more_than_one(castlingKings) || isChess960)
                    ? lsb(castlingKings)
                    : make_square(castling_king_file(), castling_rank(c));
                // Skip invalid castling rights
                if (!(castlingKings & st->castlingKingSquare[c]))
                    st->castlingKingSquare[c] = SQ_NONE;
            }

            // Set gates (and skip castling rights)
            if (gating())
            {
                // Only add gates for occupied squares
                if (pieces(c) & rsq)
                    st->gatesBB[c] |= rsq;
                if ((token == 'K' || token == 'Q') && st->castlingKingSquare[c] != SQ_NONE)
                    st->gatesBB[c] |= st->castlingKingSquare[c];
                // Do not set castling rights for gates unless there are no pieces in hand,
                // which means that the file is referring to a chess960 castling right.
                else if (!seirawan_gating() || count_in_hand(c, ALL_PIECES) > 0
                         || captures_to_hand())
                    continue;
            }

            // Only add castling right if both king and rook are on expected squares
            if (castling_enabled() && st->castlingKingSquare[c] != SQ_NONE
                && (castling_rook_pieces(c) & type_of(piece_on(rsq)))
                && color_of(piece_on(rsq)) == c)
                set_castling_right(c, rsq);
        }

        // Set castling rights for 960 gating variants
        if (gating() && castling_enabled())
            for (Color c : {WHITE, BLACK})
                if ((gates(c) & pieces(castling_king_piece(c))) && !castling_rights(c)
                    && (!seirawan_gating() || count_in_hand(c, ALL_PIECES) > 0
                        || captures_to_hand()))
                {
                    Bitboard castling_rooks = gates(c) & pieces(c);
                    while (castling_rooks)
                    {
                        Square s = pop_lsb(castling_rooks);
                        if (castling_rook_pieces(c) & type_of(piece_on(s)))
                            set_castling_right(c, s);
                    }
                }

        // counting limit
        if (counting_rule() && isdigit(ss.peek()))
            ss >> st->countingLimit;

        // 4. En passant square.
        // Ignore if square is invalid or not on side to move relative rank 6.
        else
            while (((ss >> col) && (col >= 'a' && col <= 'a' + max_file()))
                   && ((ss >> row) && (row >= '1' && row <= '1' + max_rank())))
            {
                Square epSquare = make_square(File(col - 'a'), Rank(row - '1'));
#ifdef LARGEBOARDS
                // Consider different rank numbering in CECP
                if (max_rank() == RANK_10 && CurrentProtocol == XBOARD)
                    epSquare += NORTH;
#endif

                // En passant square will be considered only if
                // epSquare is within enPassantRegion and
                // 1) variant has non-standard rules
                // or
                // 2)
                // a) side to move have a pawn threatening epSquare
                // b) there is an enemy pawn one or two (for triple steps) squares in front of epSquare
                // c) there is no (non-wall) piece on epSquare or behind epSquare
                if ((var->enPassantRegion[sideToMove] & epSquare)
                    && (!var->fastAttacks || (var->enPassantTypes[sideToMove] & ~piece_set(PAWN))
                        || (pawn_attacks_bb(~sideToMove, epSquare) & pieces(sideToMove, PAWN)
                            && ((pieces(~sideToMove, PAWN) & (epSquare + pawn_push(~sideToMove)))
                                || (pieces(~sideToMove, PAWN)
                                    & (epSquare + 2 * pawn_push(~sideToMove))))
                            && !((pieces(WHITE) | pieces(BLACK))
                                 & (epSquare | (epSquare + pawn_push(sideToMove)))))))
                    st->epSquares |= epSquare;
            }
    }

    // Check counter for nCheck
    ss >> std::skipws >> token >> std::noskipws;

    if (check_counting())
    {
        if (ss.peek() == '+')
        {
            st->checksRemaining[WHITE] = CheckCount(std::max(token - '0', 0));
            ss >> token >> token;
            st->checksRemaining[BLACK] = CheckCount(std::max(token - '0', 0));
        }
        else
        {
            // If check count is not provided, assume that the next check wins
            st->checksRemaining[WHITE] = CheckCount(1);
            st->checksRemaining[BLACK] = CheckCount(1);
            ss.putback(token);
        }
    }
    else
        ss.putback(token);

    // 5-6. Halfmove clock and fullmove number
    if (sfen)
    {
        // Pieces in hand for SFEN
        int handCount = 1;
        while ((ss >> token) && !isspace(token))
        {
            if (token == '-')
                continue;
            else if (isdigit(token))
            {
                handCount = token - '0';
                while (isdigit(ss.peek()) && ss >> token)
                    handCount = 10 * handCount + (token - '0');
            }
            else if ((idx = piece_to_char().find(token)) != string::npos)
            {
                for (int i = 0; i < handCount; i++)
                    add_to_hand(Piece(idx));
                handCount = 1;
            }
        }
        // Move count is in ply for SFEN
        ss >> std::skipws >> gamePly;
        gamePly = std::max(gamePly - 1, 0);
    }
    else
    {
        ss >> std::skipws >> st->rule50 >> gamePly;

        // Convert from fullmove starting from 1 to gamePly starting from 0,
        // handle also common incorrect FEN with fullmove = 0.
        gamePly = std::max(2 * (gamePly - 1), 0) + (sideToMove == BLACK);
    }

    // counting rules
    if (st->countingLimit && st->rule50)
    {
        st->countingPly = st->rule50;
        st->rule50      = 0;
    }

    // Lichess-style counter for 3check
    if (check_counting())
    {
        if (ss >> token && token == '+')
        {
            ss >> token;
            st->checksRemaining[WHITE] = CheckCount(std::max(3 - (token - '0'), 0));
            ss >> token >> token;
            st->checksRemaining[BLACK] = CheckCount(std::max(3 - (token - '0'), 0));
        }
    }

    chess960   = isChess960 || v->chess960;
    tsumeMode  = Options["TsumeMode"];
    thisThread = th;
    set_state();

    assert(pos_is_ok());

    return *this;
}


// Helper function used to set castling
// rights given the corresponding color and the rook starting square.
void Position::set_castling_right(Color c, Square rfrom) {

    assert(st->castlingKingSquare[c] != SQ_NONE);
    Square         kfrom = st->castlingKingSquare[c];
    CastlingRights cr    = c & (kfrom < rfrom ? KING_SIDE : QUEEN_SIDE);

    st->castlingRights |= cr;
    castlingRightsMask[kfrom] |= cr;
    castlingRightsMask[rfrom] |= cr;
    castlingRookSquare[cr] = rfrom;

    Square kto = make_square(cr & KING_SIDE ? castling_kingside_file() : castling_queenside_file(),
                             castling_rank(c));
    Square rto = kto + (cr & KING_SIDE ? WEST : EAST);

    castlingPath[cr] = (between_bb(rfrom, rto) | between_bb(kfrom, kto)) & ~(kfrom | rfrom);
}


// Sets the pinned pieces and pinners of both kings.
// It does not depend on the side to move.
void Position::set_blockers() const {

    st->blockersForKing[WHITE] = slider_blockers(
      pieces(BLACK), count<KING>(WHITE) ? square<KING>(WHITE) : SQ_NONE, st->pinners[BLACK], BLACK);
    st->blockersForKing[BLACK] = slider_blockers(
      pieces(WHITE), count<KING>(BLACK) ? square<KING>(BLACK) : SQ_NONE, st->pinners[WHITE], WHITE);
}


// Sets king attacks to detect if a move gives check.
// The blockers have to be up to date, see set_blockers().
void Position::set_check_info() const {

    Square ksq = count<KING>(~sideToMove) ? square<KING>(~sideToMove) : SQ_NONE;

    // For unused piece types, the check squares are left uninitialized
    st->nonSlidingRiders = 0;
    if (var->fastAttacks || var->fastAttacks2)
    {
        // Without special riders and restricted mobility a single set of queen attacks
        // is sufficient to determine the check squares of all piece types
        Bitboard queenAttacks = ksq != SQ_NONE ? attacks_bb<QUEEN>(ksq, pieces()) : Bitboard(0);
        for (PieceSet ps = piece_types(); ps;)
        {
            PieceType pt = pop_lsb(ps);
            assert(!(AttackRiderTypes[pt] & NON_SLIDING_RIDERS));
            st->checkSquares[pt] = ksq != SQ_NONE
                                   ? LeaperAttacks[~sideToMove][pt][ksq]
                                       | (PseudoAttacks[~sideToMove][pt][ksq] & queenAttacks)
                                   : Bitboard(0);
        }
    }
    else if ((var->fastAttacksXiangqi || var->fastAttacksJanggi) && ksq != SQ_NONE)
    {
        auto setCheckSquares = [&](PieceType pt, Bitboard attacks) {
            // Pieces can not give check to a king outside of their mobility region
            const Bitboard& mobilityRegion = var->mobilityRegion[sideToMove][pt];
            st->checkSquares[pt] =
              !mobilityRegion || (mobilityRegion & ksq) ? attacks : Bitboard(0);
        };
        Bitboard cannonAttacks = rider_attacks_bb<RIDER_CANNON_H>(ksq, pieces())
                               | rider_attacks_bb<RIDER_CANNON_V>(ksq, pieces());
        setCheckSquares(KING, LeaperAttacks[~sideToMove][WAZIR][ksq]);
        setCheckSquares(ROOK, attacks_bb<ROOK>(ksq, pieces()));
        setCheckSquares(HORSE, rider_attacks_bb<RIDER_HORSE>(ksq, pieces()));
        setCheckSquares(SOLDIER, LeaperAttacks[~sideToMove][SOLDIER][ksq]);
        if (var->fastAttacksXiangqi)
        {
            setCheckSquares(CANNON, cannonAttacks);
            setCheckSquares(ELEPHANT, rider_attacks_bb<RIDER_ELEPHANT>(ksq, pieces()));
            setCheckSquares(FERS, LeaperAttacks[~sideToMove][FERS][ksq]);
            st->nonSlidingRiders = pieces(HORSE) | pieces(CANNON, ELEPHANT);
        }
        else
        {
            setCheckSquares(JANGGI_CANNON, cannonAttacks);
            setCheckSquares(JANGGI_ELEPHANT,
                            rider_attacks_bb<RIDER_JANGGI_ELEPHANT>(ksq, pieces()));
            setCheckSquares(WAZIR, LeaperAttacks[~sideToMove][WAZIR][ksq]);
            st->nonSlidingRiders = pieces(HORSE) | pieces(JANGGI_CANNON, JANGGI_ELEPHANT);
        }
    }
    else
        for (PieceSet ps = piece_types(); ps;)
        {
            PieceType pt     = pop_lsb(ps);
            PieceType movePt = pt == KING ? king_type() : pt;
            // Pieces can not give check to a king outside of their mobility region
            st->checkSquares[pt] = ksq != SQ_NONE && (board_bb(sideToMove, pt) & ksq)
                                   ? attacks_bb(~sideToMove, movePt, ksq, pieces())
                                   : Bitboard(0);
            // Collect special piece types that require slower check and evasion detection
            if (AttackRiderTypes[movePt] & NON_SLIDING_RIDERS)
                st->nonSlidingRiders |= pieces(pt);
        }
    // Unpromoted soldiers only attack forwards, i.e., can not give check from the rank of the king
    if ((piece_types() & SOLDIER) && ksq != SQ_NONE
        && relative_rank(sideToMove, ksq, max_rank()) < var->soldierPromotionRank)
        st->checkSquares[SOLDIER] &= PseudoAttacks[~sideToMove][SHOGI_PAWN][ksq];
    st->shak         = st->checkersBB & (byTypeBB[KNIGHT] | byTypeBB[ROOK] | byTypeBB[BERS]);
    st->bikjang      = var->bikjangRule && ksq != SQ_NONE
                       ? bool(attacks_bb(sideToMove, ROOK, ksq, pieces()) & pieces(sideToMove, KING))
                       : false;
    st->chased       = var->chasingRule ? chased() : Bitboard(0);
    st->legalCapture = NO_VALUE;
    if (var->extinctionPseudoRoyal)
    {
        st->pseudoRoyalCandidates = 0;
        st->pseudoRoyals          = 0;
        for (PieceSet ps = extinction_piece_types(); ps;)
        {
            PieceType pt = pop_lsb(ps);
            st->pseudoRoyalCandidates |= pieces(pt);
            if (count(sideToMove, pt) <= var->extinctionPieceCount + 1)
                st->pseudoRoyals |= pieces(sideToMove, pt);
            if (count(~sideToMove, pt) <= var->extinctionPieceCount + 1)
                st->pseudoRoyals |= pieces(~sideToMove, pt);
        }
    }
}


// Computes the hash keys of the position, and other
// data that once computed is updated incrementally as moves are made.
// The function is only used when a new position is set up
// Toggles the piece in the keys used by the correction histories. Called
// whenever a piece is put on, removed from or moved on the board, so that
// the keys stay consistent for all variant-specific move types as well.
void Position::update_piece_keys(Piece pc, Square s) const {

    // The pawn key is maintained separately, as the evaluation uses it
    if (type_of(pc) == PAWN)
        return;

    Key k = Zobrist::psq[pc][s];

    // Pieces of low value count as pawns
    if (PSQT::lowPieceTypes & type_of(pc))
    {
        st->lowPieceKey ^= k;

        // Without other pieces the keys by colour would be constant. Use them for the
        // low pieces, as the key of both colours is close to the key of the position.
        if (PSQT::lowPiecesOnly)
            st->nonPawnKey[color_of(pc)] ^= k;

        return;
    }

    st->nonPawnKey[color_of(pc)] ^= k;

    // Minor pieces and the king
    if (type_of(pc) == KING || (PSQT::mediumPieceTypes & type_of(pc)))
        st->minorPieceKey ^= k;
}


void Position::set_state() const {

    st->key = st->materialKey = 0;
    st->lowPieceKey           = 0;
    st->minorPieceKey         = 0;
    st->nonPawnKey[WHITE] = st->nonPawnKey[BLACK] = 0;
    st->pawnKey                                   = Zobrist::noPawns;
    st->nonPawnMaterial[WHITE] = st->nonPawnMaterial[BLACK] = VALUE_ZERO;
    st->checkersBB =
      count<KING>(sideToMove) ? attackers_to(square<KING>(sideToMove), ~sideToMove) : Bitboard(0);
    st->move = MOVE_NONE;

    set_blockers();
    set_check_info();

    for (Bitboard b = pieces(); b;)
    {
        Square s  = pop_lsb(b);
        Piece  pc = piece_on(s);
        st->key ^= Zobrist::psq[pc][s];

        // Wall squares count for the minor piece key of the correction history
        if (!pc)
        {
            st->key ^= Zobrist::wall[s];
            st->minorPieceKey ^= Zobrist::wall[s];
        }

        else if (type_of(pc) == PAWN)
            st->pawnKey ^= Zobrist::psq[pc][s];

        else
        {
            update_piece_keys(pc, s);

            if (type_of(pc) != KING)
                st->nonPawnMaterial[color_of(pc)] += PieceValue[MG][pc];
        }
    }

    for (Bitboard b = st->epSquares; b;)
        st->key ^= Zobrist::enpassant[file_of(pop_lsb(b))];

    if (sideToMove == BLACK)
        st->key ^= Zobrist::side;

    st->key ^= Zobrist::castling[st->castlingRights];

    for (Color c : {WHITE, BLACK})
        for (PieceType pt = PAWN; pt <= KING; ++pt)
        {
            Piece pc = make_piece(c, pt);

            for (int cnt = 0; cnt < pieceCount[pc]; ++cnt)
                st->materialKey ^= Zobrist::psq[pc][cnt];

            if (piece_drops() || seirawan_gating())
                st->key ^= Zobrist::hand(pc, pieceCountInHand[c][pt]);
        }

    if (check_counting())
        for (Color c : {WHITE, BLACK})
            st->key ^= Zobrist::checks[c][st->checksRemaining[c]];
}


// Overload to initialize the position object with the given endgame code string
// like "KBPKN". It's mainly a helper to get the material key out of an endgame code.
Position& Position::set(const string& code, Color c, StateInfo* si) {

    string sides[] = {
      code.substr(code.find('v') != string::npos ? code.find('v') + 1 : code.find('K', 1)),  // Weak
      code.substr(0, std::min(code.find('v'), code.find('K', 1)))};  // Strong

    assert(sides[0].length() > 0 && sides[0].length() < 8);
    assert(sides[1].length() > 0 && sides[1].length() < 8);

    std::transform(sides[c].begin(), sides[c].end(), sides[c].begin(), tolower);

    string n      = std::to_string(8);
    string fenStr = sides[0] + "///////" + sides[1] + " w - - 0 10";

    return set(variants.find("fairy")->second, fenStr, false, si, nullptr);
}


/// Position::fen() returns a FEN representation of the position. In case of
/// Chess960 the Shredder-FEN notation is used. This is mainly a debugging function.

string Position::fen(
  bool sfen, bool showPromoted, int countStarted, std::string holdings, Bitboard fogArea) const {

    int                emptyCnt;
    std::ostringstream ss;

    for (Rank r = max_rank(); r >= RANK_1; --r)
    {
        for (File f = FILE_A; f <= max_file(); ++f)
        {
            for (emptyCnt = 0; f <= max_file() && !(pieces() & make_square(f, r))
                               && !(fogArea & make_square(f, r));
                 ++f)
                ++emptyCnt;

            if (emptyCnt)
                ss << emptyCnt;

            if (f <= max_file())
            {
                if (empty(make_square(f, r)) || fogArea & make_square(f, r))
                    // Wall square
                    ss << "*";
                else if (unpromoted_piece_on(make_square(f, r)))
                    // Promoted shogi pieces, e.g., +r for dragon
                    ss << "+" << piece_to_char()[unpromoted_piece_on(make_square(f, r))];
                else
                {
                    ss << piece_to_char()[piece_on(make_square(f, r))];

                    // Set promoted pieces
                    if (((captures_to_hand() && !drop_loop()) || two_boards() || showPromoted)
                        && is_promoted(make_square(f, r)))
                        ss << "~";
                }
            }
        }

        if (r > RANK_1)
            ss << '/';
    }

    // SFEN
    if (sfen)
    {
        ss << (sideToMove == WHITE ? " b " : " w ");
        for (Color c : {WHITE, BLACK})
            for (PieceType pt = KING; pt >= PAWN; --pt)
                if (pieceCountInHand[c][pt] > 0)
                {
                    if (pieceCountInHand[c][pt] > 1)
                        ss << pieceCountInHand[c][pt];
                    ss << piece_to_char()[make_piece(c, pt)];
                }
        if (count_in_hand(ALL_PIECES) == 0)
            ss << '-';
        ss << " " << gamePly + 1;
        return ss.str();
    }

    // pieces in hand
    if (!free_drops() && (piece_drops() || seirawan_gating()))
    {
        ss << '[';
        if (holdings != "-")
            ss << holdings;
        else
            for (Color c : {WHITE, BLACK})
                for (PieceType pt = KING; pt >= PAWN; --pt)
                {
                    assert(pieceCountInHand[c][pt] >= 0);
                    ss << std::string(pieceCountInHand[c][pt], piece_to_char()[make_piece(c, pt)]);
                }
        ss << ']';
    }

    ss << (sideToMove == WHITE ? " w " : " b ");

    // Disambiguation for chess960 "king" square
    if (chess960 && can_castle(WHITE_CASTLING)
        && popcount(pieces(WHITE, castling_king_piece(WHITE)) & rank_bb(castling_rank(WHITE))) > 1)
        ss << char('A' + file_of(castling_king_square(WHITE)));

    if (can_castle(WHITE_OO))
        ss << (chess960 ? char('A' + file_of(castling_rook_square(WHITE_OO))) : 'K');

    if (can_castle(WHITE_OOO))
        ss << (chess960 ? char('A' + file_of(castling_rook_square(WHITE_OOO))) : 'Q');

    if (gating() && gates(WHITE)
        && (!seirawan_gating() || count_in_hand(WHITE, ALL_PIECES) > 0 || captures_to_hand()))
        for (File f = FILE_A; f <= max_file(); ++f)
            if ((gates(WHITE) & file_bb(f))
                // skip gating flags redundant with castling flags
                && !(!chess960 && can_castle(WHITE_CASTLING)
                     && f == file_of(castling_king_square(WHITE)))
                && !(can_castle(WHITE_OO) && f == file_of(castling_rook_square(WHITE_OO)))
                && !(can_castle(WHITE_OOO) && f == file_of(castling_rook_square(WHITE_OOO))))
                ss << char('A' + f);

    // Disambiguation for chess960 "king" square
    if (chess960 && can_castle(BLACK_CASTLING)
        && popcount(pieces(BLACK, castling_king_piece(BLACK)) & rank_bb(castling_rank(BLACK))) > 1)
        ss << char('a' + file_of(castling_king_square(BLACK)));

    if (can_castle(BLACK_OO))
        ss << (chess960 ? char('a' + file_of(castling_rook_square(BLACK_OO))) : 'k');

    if (can_castle(BLACK_OOO))
        ss << (chess960 ? char('a' + file_of(castling_rook_square(BLACK_OOO))) : 'q');

    if (gating() && gates(BLACK)
        && (!seirawan_gating() || count_in_hand(BLACK, ALL_PIECES) > 0 || captures_to_hand()))
        for (File f = FILE_A; f <= max_file(); ++f)
            if ((gates(BLACK) & file_bb(f))
                // skip gating flags redundant with castling flags
                && !(!chess960 && can_castle(BLACK_CASTLING)
                     && f == file_of(castling_king_square(BLACK)))
                && !(can_castle(BLACK_OO) && f == file_of(castling_rook_square(BLACK_OO)))
                && !(can_castle(BLACK_OOO) && f == file_of(castling_rook_square(BLACK_OOO))))
                ss << char('a' + f);

    if (!can_castle(ANY_CASTLING) && !(gating() && (gates(WHITE) | gates(BLACK))))
        ss << '-';

    // Counting limit or ep-square
    if (st->countingLimit)
        ss << " " << counting_limit(countStarted) << " ";
    else if (!ep_squares())
        ss << " - ";
    else
    {
        ss << " ";
        for (Bitboard b = ep_squares(); b;)
            ss << UCI::square(*this, pop_lsb(b));
        ss << " ";
    }

    // Check count
    if (check_counting())
        ss << st->checksRemaining[WHITE] << "+" << st->checksRemaining[BLACK] << " ";

    // Counting ply or 50-move rule counter
    if (st->countingLimit)
        ss << counting_ply(countStarted);
    else
        ss << st->rule50;

    ss << " " << 1 + (gamePly - (sideToMove == BLACK)) / 2;

    return ss.str();
}


/// Position::slider_blockers() returns a bitboard of all the pieces (both colors)
/// that are blocking attacks on the square 's' from 'sliders'. A piece blocks a
/// slider if removing that piece from the board would result in a position where
/// square 's' is attacked. For example, a king-attack blocking piece can be either
/// a pinned or a discovered check piece, according if its color is the opposite
/// or the same of the color of the slider.

Bitboard Position::slider_blockers(Bitboard sliders, Square s, Bitboard& pinners, Color c) const {

    Bitboard blockers = 0;
    pinners           = 0;

    if (s == SQ_NONE || !sliders)
        return blockers;

    // Snipers are sliders that attack 's' when a piece and other snipers are removed
    Bitboard snipers        = 0;
    Bitboard slidingSnipers = 0;

    if (var->fastAttacks)
    {
        snipers = ((attacks_bb<ROOK>(s) & pieces(c, QUEEN, ROOK, CHANCELLOR))
                   | (attacks_bb<BISHOP>(s) & pieces(c, QUEEN, BISHOP, ARCHBISHOP)))
                & sliders;
        slidingSnipers = snipers;
    }
    else if (var->fastAttacks2)
    {
        snipers =
          ((attacks_bb<ROOK>(s)
            & (pieces(c, ROOK, QUEEN, DRAGON) | (pieces(c, LANCE) & PseudoAttacks[~c][LANCE][s])))
           | (attacks_bb<BISHOP>(s) & pieces(c, BISHOP, QUEEN, DRAGON_HORSE)))
          & sliders;
        // Like the generic path, skip sliders that already attack 's' directly
        snipers &= ~(attacks_bb<ROOK>(s, pieces()) | attacks_bb<BISHOP>(s, pieces()));
        slidingSnipers = snipers;
    }
    else
    {
        // Only piece types with blockable attacks can be snipers
        for (PieceSet ps = piece_types() & SniperTypes; ps;)
        {
            PieceType pt = pop_lsb(ps);
            Bitboard  b =
              sliders & (PseudoAttacks[~c][pt][s] ^ LeaperAttacks[~c][pt][s]) & pieces(c, pt);
            if (b)
            {
                // Consider asymmetrical moves (e.g., horse)
                if (AttackRiderTypes[pt] & ASYMMETRICAL_RIDERS)
                {
                    Bitboard asymmetricals = PseudoAttacks[~c][pt][s] & pieces(c, pt);
                    while (asymmetricals)
                    {
                        Square s2 = pop_lsb(asymmetricals);
                        if (!(attacks_from(c, pt, s2) & s))
                            snipers |= s2;
                    }
                }
                else
                    snipers |= b & ~attacks_bb(~c, pt, s, pieces());
                if (AttackRiderTypes[pt] & ~HOPPING_RIDERS)
                    slidingSnipers |= snipers & pieces(pt);
            }
        }
        // Diagonal rook pins in Janggi palace
        if (diagonal_lines() & s)
        {
            Bitboard diags =
              diagonal_lines() & PseudoAttacks[~c][BISHOP][s] & sliders & pieces(c, ROOK);
            while (diags)
            {
                Square s2 = pop_lsb(diags);
                if (!(attacks_from(c, ROOK, s2) & s))
                {
                    snipers |= s2;
                    slidingSnipers |= s2;
                }
            }
        }
    }
    Bitboard occupancy = pieces() ^ slidingSnipers;

    while (snipers)
    {
        Square   sniperSq = pop_lsb(snipers);
        bool     isHopper = AttackRiderTypes[type_of(piece_on(sniperSq))] & HOPPING_RIDERS;
        Bitboard b        = between_bb(s, sniperSq, type_of(piece_on(sniperSq)))
                   & (isHopper ? (pieces() ^ sniperSq) : occupancy);

        if (b && (!more_than_one(b) || (isHopper && popcount(b) == 2)))
        {
            // Janggi cannons block each other
            if ((pieces(JANGGI_CANNON) & sniperSq) && (pieces(JANGGI_CANNON) & b))
                b &= pieces(JANGGI_CANNON);
            blockers |= b;
            if (b & pieces(color_of(piece_on(s))))
                pinners |= sniperSq;
        }
    }
    return blockers;
}


/// Position::attackers_to() computes a bitboard of all pieces which attack a
/// given square. Slider attacks use the occupied bitboard to indicate occupancy.

Bitboard
Position::attackers_to(Square s, Bitboard occupied, Color c, Bitboard janggiCannons) const {

    // Use a faster version for variants with moderate rule variations
    if (var->fastAttacks)
    {
        return (pawn_attacks_bb(~c, s) & pieces(c, PAWN))
             | (attacks_bb<KNIGHT>(s) & pieces(c, KNIGHT, ARCHBISHOP, CHANCELLOR))
             | (attacks_bb<ROOK>(s, occupied) & pieces(c, ROOK, QUEEN, CHANCELLOR))
             | (attacks_bb<BISHOP>(s, occupied) & pieces(c, BISHOP, QUEEN, ARCHBISHOP))
             | (attacks_bb<KING>(s) & pieces(c, KING, COMMONER));
    }

    // Use a faster version for selected fairy pieces
    if (var->fastAttacks2)
    {
        return (pawn_attacks_bb(~c, s) & pieces(c, PAWN, BREAKTHROUGH_PIECE, GOLD))
             | (attacks_bb<KNIGHT>(s) & pieces(c, KNIGHT))
             | (attacks_bb<ROOK>(s, occupied)
                & (pieces(c, ROOK, QUEEN, DRAGON)
                   | (pieces(c, LANCE) & PseudoAttacks[~c][LANCE][s])))
             | (attacks_bb<BISHOP>(s, occupied) & pieces(c, BISHOP, QUEEN, DRAGON_HORSE))
             | (attacks_bb<KING>(s) & pieces(c, KING, COMMONER))
             | (attacks_bb<FERS>(s) & pieces(c, FERS, DRAGON, SILVER))
             | (attacks_bb<WAZIR>(s) & pieces(c, WAZIR, DRAGON_HORSE, GOLD))
             | (LeaperAttacks[~c][SHOGI_KNIGHT][s] & pieces(c, SHOGI_KNIGHT))
             | (LeaperAttacks[~c][SHOGI_PAWN][s] & pieces(c, SHOGI_PAWN, SILVER));
    }

    // Use a faster version for xiangqi pieces
    if (var->fastAttacksXiangqi)
    {
        Bitboard b = (attacks_bb<ROOK>(s, occupied) & pieces(c, ROOK))
                   | ((rider_attacks_bb<RIDER_CANNON_H>(s, occupied)
                       | rider_attacks_bb<RIDER_CANNON_V>(s, occupied))
                      & pieces(c, CANNON))
                   | (LeaperAttacks[~c][SOLDIER][s] & pieces(c, SOLDIER));
        if (board_bb(c, KING) & s)
            b |= LeaperAttacks[~c][WAZIR][s] & pieces(c, KING);
        if (board_bb(c, FERS) & s)
            b |= LeaperAttacks[~c][FERS][s] & pieces(c, FERS);
        if ((board_bb(c, ELEPHANT) & s) && (PseudoAttacks[~c][ELEPHANT][s] & pieces(c, ELEPHANT)))
            b |= rider_attacks_bb<RIDER_ELEPHANT>(s, occupied) & pieces(c, ELEPHANT);
        // The horse is asymmetric, so test each candidate horse from its own square
        Bitboard horses = PseudoAttacks[~c][HORSE][s] & pieces(c, HORSE);
        while (horses)
        {
            Square s2 = pop_lsb(horses);
            if (rider_attacks_bb<RIDER_HORSE>(s2, occupied) & s)
                b |= s2;
        }
        // Unpromoted soldiers
        if (b & pieces(SOLDIER) && relative_rank(c, s, max_rank()) < var->soldierPromotionRank)
            b ^= b & pieces(SOLDIER) & ~PseudoAttacks[~c][SHOGI_PAWN][s];
        return b;
    }

    // Use a faster version for janggi pieces
    if (var->fastAttacksJanggi)
    {
        Bitboard b = (attacks_bb<ROOK>(s, occupied) & pieces(c, ROOK))
                   | (LeaperAttacks[~c][SOLDIER][s] & pieces(c, SOLDIER));
        // Cannons can not jump over or capture cannons
        if (PseudoAttacks[WHITE][ROOK][s] & pieces(c, JANGGI_CANNON))
        {
            Bitboard occupiedNoCannons = occupied & ~janggiCannons;
            b |= ((rider_attacks_bb<RIDER_CANNON_H>(s, occupied)
                   & rider_attacks_bb<RIDER_CANNON_H>(s, occupiedNoCannons))
                  | (rider_attacks_bb<RIDER_CANNON_V>(s, occupied)
                     & rider_attacks_bb<RIDER_CANNON_V>(s, occupiedNoCannons)))
               & pieces(c, JANGGI_CANNON);
        }
        if (board_bb(c, KING) & s)
            b |= LeaperAttacks[~c][WAZIR][s] & pieces(c, KING);
        if (board_bb(c, WAZIR) & s)
            b |= LeaperAttacks[~c][WAZIR][s] & pieces(c, WAZIR);
        // Horses and elephants are asymmetric, so test each candidate from its own square
        Bitboard horses = PseudoAttacks[~c][HORSE][s] & pieces(c, HORSE);
        while (horses)
        {
            Square s2 = pop_lsb(horses);
            if (rider_attacks_bb<RIDER_HORSE>(s2, occupied) & s)
                b |= s2;
        }
        Bitboard elephants = PseudoAttacks[~c][JANGGI_ELEPHANT][s] & pieces(c, JANGGI_ELEPHANT);
        while (elephants)
        {
            Square s2 = pop_lsb(elephants);
            if (rider_attacks_bb<RIDER_JANGGI_ELEPHANT>(s2, occupied) & s)
                b |= s2;
        }
        // Palace moves
        if (diagonal_lines() & s)
        {
            Bitboard diags = (attacks_bb(~c, FERS, s, occupied) & pieces(c, KING, WAZIR))
                           | (attacks_bb(~c, PAWN, s, occupied) & pieces(c, SOLDIER))
                           | (rider_attacks_bb<RIDER_BISHOP>(s, occupied) & pieces(c, ROOK))
                           | (rider_attacks_bb<RIDER_CANNON_DIAG>(s, occupied)
                              & rider_attacks_bb<RIDER_CANNON_DIAG>(s, occupied & ~janggiCannons)
                              & pieces(c, JANGGI_CANNON));
            b |= diags & diagonal_lines();
        }
        // Unpromoted soldiers
        if (b & pieces(SOLDIER) && relative_rank(c, s, max_rank()) < var->soldierPromotionRank)
            b ^= b & pieces(SOLDIER) & ~PseudoAttacks[~c][SHOGI_PAWN][s];
        return b;
    }

    Bitboard b = 0;
    for (PieceSet ps = piece_types(); ps;)
    {
        PieceType pt = pop_lsb(ps);
        if (board_bb(c, pt) & s)
        {
            PieceType move_pt = pt == KING ? king_type() : pt;
            // Consider asymmetrical moves (e.g., horse)
            if (AttackRiderTypes[move_pt] & ASYMMETRICAL_RIDERS)
            {
                Bitboard asymmetricals = PseudoAttacks[~c][move_pt][s] & pieces(c, pt);
                while (asymmetricals)
                {
                    Square s2 = pop_lsb(asymmetricals);
                    if (attacks_bb(c, move_pt, s2, occupied) & s)
                        b |= s2;
                }
            }
            else if (pt == JANGGI_CANNON)
                b |= attacks_bb(~c, move_pt, s, occupied)
                   & attacks_bb(~c, move_pt, s, occupied & ~janggiCannons)
                   & pieces(c, JANGGI_CANNON);
            else
                b |= attacks_bb(~c, move_pt, s, occupied) & pieces(c, pt);
        }
    }

    // Janggi palace moves
    if (diagonal_lines() & s)
    {
        Bitboard diags = 0;
        if (king_type() == WAZIR)
            diags |= attacks_bb(~c, FERS, s, occupied) & pieces(c, KING);
        diags |= attacks_bb(~c, FERS, s, occupied) & pieces(c, WAZIR);
        diags |= attacks_bb(~c, PAWN, s, occupied) & pieces(c, SOLDIER);
        diags |= rider_attacks_bb<RIDER_BISHOP>(s, occupied) & pieces(c, ROOK);
        diags |= rider_attacks_bb<RIDER_CANNON_DIAG>(s, occupied)
               & rider_attacks_bb<RIDER_CANNON_DIAG>(s, occupied & ~janggiCannons)
               & pieces(c, JANGGI_CANNON);
        b |= diags & diagonal_lines();
    }

    // Unpromoted soldiers
    if (b & pieces(SOLDIER) && relative_rank(c, s, max_rank()) < var->soldierPromotionRank)
        b ^= b & pieces(SOLDIER) & ~PseudoAttacks[~c][SHOGI_PAWN][s];

    return b;
}


Bitboard Position::attackers_to(Square s, Bitboard occupied) const {

    // Use a faster version for variants with moderate rule variations
    if (var->fastAttacks)
    {
        return (pawn_attacks_bb(BLACK, s) & pieces(WHITE, PAWN))
             | (pawn_attacks_bb(WHITE, s) & pieces(BLACK, PAWN))
             | (attacks_bb<KNIGHT>(s) & (pieces(KNIGHT, ARCHBISHOP) | pieces(CHANCELLOR)))
             | (attacks_bb<ROOK>(s, occupied) & (pieces(ROOK, QUEEN) | pieces(CHANCELLOR)))
             | (attacks_bb<BISHOP>(s, occupied) & (pieces(BISHOP, QUEEN) | pieces(ARCHBISHOP)))
             | (attacks_bb<KING>(s) & pieces(KING, COMMONER));
    }

    return attackers_to(s, occupied, WHITE) | attackers_to(s, occupied, BLACK);
}

/// Position::checked_pseudo_royals computes a bitboard of
/// all pseudo-royal pieces of a particular color that are in check
Bitboard Position::checked_pseudo_royals(Color c) const {
    assert(extinction_pseudo_royal());
    Bitboard checked            = 0;
    Bitboard pseudoRoyals       = st->pseudoRoyals & pieces(c);
    Bitboard pseudoRoyalsTheirs = st->pseudoRoyals & pieces(~c);
    while (pseudoRoyals)
    {
        Square sr = pop_lsb(pseudoRoyals);
        // skip if capturing this piece would blast any of the attacker's pseudo-royal pieces
        if (!(blast_on_capture() && (pseudoRoyalsTheirs & attacks_bb<KING>(sr)))
            && attackers_to(sr, ~c))
            checked |= sr;
    }
    // Look for duple check
    if (var->dupleCheck)
    {
        Bitboard allAttacked           = 0;
        Bitboard pseudoRoyalCandidates = st->pseudoRoyalCandidates & pieces(c);
        while (pseudoRoyalCandidates)
        {
            Square sr = pop_lsb(pseudoRoyalCandidates);
            if (!(blast_on_capture() && (pseudoRoyalsTheirs & attacks_bb<KING>(sr)))
                && attackers_to(sr, ~c))
                allAttacked |= sr;
            else
                // If at least one isn't attacked, it is not a duple check
                return checked;
        }
        checked |= allAttacked;
    }
    return checked;
}


// Tests whether the change in occupancy by a move might open an attack
// on the king of the given color in variants with cannons, see Variant::cannonLegal.
// Cannons can use the moved piece as a hurdle, the other pieces only attack when unblocked.
inline bool Position::unblocks_king(Move m, Color c) const {
    Bitboard fromTo = type_of(m) == DROP ? square_bb(to_sq(m)) : from_sq(m) | to_sq(m);
    Bitboard lines  = attacks_bb<QUEEN>(square<KING>(c));
    return (type_of(m) != DROP && (blockers_for_king(c) & from_sq(m)))
        || ((fromTo & lines) && (pieces(~c, CANNON, JANGGI_CANNON) & lines));
}


// Tests whether a pseudo-legal move is legal
bool Position::legal(Move m) const {

    assert(is_ok(m));
    assert(type_of(m) != DROP || piece_drops());

    // Rare rules that are unrelated to the safety of the king
    if (var->restrictedMoves && violates_move_restrictions(m))
        return false;

    // Only moving the king, a pinned piece, or capturing en passant can expose the king when not in
    // check. Pinned pieces still need the full test, since leapers can jump over the pinner.
    if (var->fastLegal && !checkers() && !(piece_types() & PinUnsafeTypes)
        && type_of(m) != EN_PASSANT && type_of(m) != CASTLING && type_of(moved_piece(m)) != KING
        && (type_of(m) == DROP || !(blockers_for_king(sideToMove) & from_sq(m))))
        return true;

    // Similarly for variants with cannons, unless kings facing each other needs to be considered
    if (var->cannonLegal && !checkers() && !st->bikjang && type_of(m) != EN_PASSANT
        && type_of(m) != CASTLING && type_of(moved_piece(m)) != KING && count<KING>(sideToMove)
        && !(var->flyingGeneral && type_of(m) != DROP
             && (attacks_bb<ROOK>(square<KING>(sideToMove)) & from_sq(m)))
        && !unblocks_king(m, sideToMove))
        return true;

    return legal_full(m);
}


// Tests for rules other than the safety of the king
// and pseudo-royal pieces that make a pseudo-legal move illegal, see Variant::restrictedMoves
bool Position::violates_move_restrictions(Move m) const {

    Color  us = sideToMove;
    Square to = to_sq(m);

    // Illegal checks
    if ((!checking_permitted() || (sittuyin_promotion() && type_of(m) == PROMOTION)
         || (!drop_checks() && type_of(m) == DROP))
        && gives_check(m))
        return true;

    // Illegal quiet moves (mandatory drops take precedence over mandatory captures)
    if (must_capture() && !capture(m)
        && !(must_drop() && type_of(m) == DROP && count_in_hand(us, var->mustDropType) > 0)
        && has_capture())
        return true;

    // Illegal non-drop moves
    if (must_drop() && count_in_hand(us, var->mustDropType) > 0)
    {
        if (type_of(m) == DROP)
        {
            if (var->mustDropType != ALL_PIECES && var->mustDropType != in_hand_piece_type(m))
                return true;
        }
        else if (checkers())
        {
            for (const auto& mevasion : MoveList<EVASIONS>(*this))
                if (type_of(mevasion) == DROP && legal(mevasion))
                    return true;
        }
        else
        {
            for (const auto& mquiet : MoveList<QUIETS>(*this))
                if (type_of(mquiet) == DROP && legal(mquiet))
                    return true;
        }
    }

    // Illegal drop move
    if (drop_opposite_colored_bishop() && type_of(m) == DROP)
    {
        if (type_of(moved_piece(m)) != BISHOP)
        {
            Bitboard remaining = drop_region(us, BISHOP) & ~pieces() & ~square_bb(to);
            // Are enough squares available to drop bishops on opposite colors?
            if (popcount(DarkSquares & (pieces(us, BISHOP) | remaining))
                  < count_with_hand(us, BISHOP) / 2
                || popcount(~DarkSquares & (pieces(us, BISHOP) | remaining))
                     < count_with_hand(us, BISHOP) / 2)
                return true;
        }
        else
            // Drop resulting in same-colored bishops
            if (popcount((DarkSquares & to ? DarkSquares : ~DarkSquares) & pieces(us, BISHOP)) + 1
                > (count_with_hand(us, BISHOP) + 1) / 2)
                return true;
    }

    // No legal moves from target square
    if (immobility_illegal() && (type_of(m) == DROP || type_of(m) == NORMAL)
        && !(PseudoMoves[0][us][type_of(moved_piece(m))][to] & board_bb()))
        return true;

    // Illegal king passing move
    if (pass_on_stalemate(us) && is_pass(m) && !checkers())
    {
        for (const auto& move : MoveList<NON_EVASIONS>(*this))
            if (!is_pass(move) && legal(move))
                return true;
    }

    return false;
}


// Tests the safety of the king and of pseudo-royal pieces
// for moves that are not covered by the shortcuts in legal()
bool Position::legal_full(Move m) const {

    Color  us   = sideToMove;
    Square from = from_sq(m);
    Square to   = to_sq(m);

    assert(color_of(moved_piece(m)) == us);
    assert(!count<KING>(us) || piece_on(square<KING>(us)) == make_piece(us, KING));
    assert(board_bb() & to);

    // Check for attacks to pseudo-royal pieces
    if (var->extinctionPseudoRoyal)
    {
        Square   kto      = to;
        Bitboard occupied = (type_of(m) != DROP ? pieces() ^ from : pieces());
        if (walling_rule() == DUCK)
            occupied ^= st->wallSquares;
        if (walling() || is_gating(m))
            occupied |= gating_square(m);
        if (type_of(m) == CASTLING)
        {
            // After castling, the rook and king final positions are the same in
            // Chess960 as they would be in standard chess.
            kto = make_square(to > from ? castling_kingside_file() : castling_queenside_file(),
                              castling_rank(us));
            Direction step = kto > from ? EAST : WEST;
            Square    rto  = kto - (to > from ? EAST : WEST);
            // Pseudo-royal king
            if (st->pseudoRoyals & from)
                // Loop over squares between the king and its final position
                // Ensure to include the initial square if from == kto
                for (Square s = from; from != kto ? s != kto : s == from; s += step)
                    if (!(blast_on_capture()
                          && (attacks_bb<KING>(s) & st->pseudoRoyals & pieces(~sideToMove)))
                        && attackers_to(s, occupied, ~us))
                        return false;
            // Move the rook
            occupied ^= to | rto;
        }
        occupied |= kto;
        if (type_of(m) == EN_PASSANT)
            occupied &= ~square_bb(capture_square(kto));
        if (capture(m) && blast_on_capture())
            occupied &=
              ~((attacks_bb<KING>(kto) & ((pieces(WHITE) | pieces(BLACK)) ^ pieces(PAWN))) | kto);
        // Petrifying a pseudo-royal piece is illegal
        if (capture(m) && (var->petrifyOnCaptureTypes & type_of(moved_piece(m)))
            && (st->pseudoRoyals & from))
            return false;
        Bitboard pseudoRoyals = st->pseudoRoyals & pieces(sideToMove);
        // Add dropped pseudo-royal
        if (type_of(m) == DROP && (extinction_piece_types() & type_of(moved_piece(m))))
            pseudoRoyals |= square_bb(to);
        Bitboard pseudoRoyalsTheirs = st->pseudoRoyals & pieces(~sideToMove);
        if (is_ok(from) && (pseudoRoyals & from))
            pseudoRoyals ^= square_bb(from) ^ kto;
        // Piece type after promotion/demotion (for shogi-style promotions as well)
        PieceType newType = type_of(m) == PROMOTION ? promotion_type(m)
                          : type_of(m) == PIECE_PROMOTION
                            ? promoted_piece_type(type_of(moved_piece(m)))
                          : type_of(m) == PIECE_DEMOTION ? type_of(unpromoted_piece_on(from))
                                                         : NO_PIECE_TYPE;
        if (newType != NO_PIECE_TYPE && (extinction_piece_types() & newType))
        {
            if (count(sideToMove, newType) > extinction_piece_count())
                // increase in count leads to loss of pseudo-royalty
                pseudoRoyals &= ~pieces(sideToMove, newType);
            else
                // promoted piece is pseudo-royal
                pseudoRoyals |= kto;
        }
        // Self-explosions are illegal
        if (pseudoRoyals & ~occupied)
            return false;
        // Petrifiable pseudo-royals can't capture
        Bitboard attackerCandidatesTheirs = occupied & ~square_bb(kto);
        for (PieceSet ps = var->petrifyOnCaptureTypes & extinction_piece_types(); ps;)
            attackerCandidatesTheirs &= ~pieces(~us, pop_lsb(ps));
        // Check for legality unless we capture a pseudo-royal piece
        if (!(pseudoRoyalsTheirs & ~occupied))
            while (pseudoRoyals)
            {
                Square sr = pop_lsb(pseudoRoyals);
                // Touching pseudo-royal pieces are immune
                if (!(blast_on_capture() && (pseudoRoyalsTheirs & attacks_bb<KING>(sr)))
                    && (attackers_to(sr, occupied, ~us) & attackerCandidatesTheirs))
                    return false;
            }
        // Look for duple check
        if (var->dupleCheck)
        {
            Bitboard pseudoRoyalCandidates = st->pseudoRoyalCandidates & pieces(sideToMove);
            if (is_ok(from) && (pseudoRoyalCandidates & from))
                pseudoRoyalCandidates ^= square_bb(from) ^ kto;
            if (newType != NO_PIECE_TYPE && (extinction_piece_types() & newType))
                pseudoRoyalCandidates |= kto;
            bool allCheck = bool(pseudoRoyalCandidates);
            while (allCheck && pseudoRoyalCandidates)
            {
                Square sr = pop_lsb(pseudoRoyalCandidates);
                // Touching pseudo-royal pieces are immune
                if (!(!(blast_on_capture() && (pseudoRoyalsTheirs & attacks_bb<KING>(sr)))
                      && (attackers_to(sr, occupied, ~us) & attackerCandidatesTheirs)))
                    allCheck = false;
            }
            if (allCheck)
                return false;
        }
    }

    // mutuallyImmuneTypes (diplomacy in Atomar)-- In no-check Atomic, kings can be beside each other, but in Atomar, this prevents them from actually taking.
    // Generalized to allow a custom set of pieces that can't capture a piece of the same type.
    if (capture(m) && (mutually_immune_types() & type_of(moved_piece(m)))
        && (type_of(moved_piece(m)) == type_of(piece_on(to))))
        return false;

    // En passant captures are a tricky special case. Because they are rather
    // uncommon, we do it simply by testing whether the king is attacked after
    // the move is made.
    if (type_of(m) == EN_PASSANT && count<KING>(us))
    {
        Square   ksq      = square<KING>(us);
        Square   capsq    = capture_square(to);
        Bitboard occupied = (pieces() ^ from ^ capsq) | to;

        assert(ep_squares() & to);
        assert(piece_on(to) == NO_PIECE);

        return !(attackers_to(ksq, occupied, ~us) & occupied);
    }

    // Castling moves generation does not check if the castling path is clear of
    // enemy attacks, it is delayed at a later time: now!
    if (m.type_of() == CASTLING)
    {
        // After castling, the rook and king final positions are the same in
        // Chess960 as they would be in standard chess.
        to = make_square(to > from ? castling_kingside_file() : castling_queenside_file(),
                         castling_rank(us));
        Direction step = to > from ? WEST : EAST;

        // Will the gate be blocked by king or rook?
        Square rto = to + (to_sq(m) > from_sq(m) ? WEST : EAST);
        if (is_gating(m) && (gating_square(m) == to || gating_square(m) == rto))
            return false;

        // Non-royal pieces can not be impeded from castling,
        // but the castling must not expose a royal king
        if (type_of(piece_on(from)) != KING)
        {
            if (!count<KING>(us))
                return true;
            Bitboard occupied = (pieces() ^ from ^ to_sq(m)) | to | rto;
            return !(attackers_to(square<KING>(us), occupied, ~us) & occupied);
        }

        for (Square s = to; s != from; s += step)
            if (attackers_to(s, ~us)
                || (var->flyingGeneral
                    && (attacks_bb(~us, ROOK, s, pieces() ^ from) & pieces(~us, KING))))
                return false;

        // In case of Chess960, verify if the Rook blocks some checks
        // For instance an enemy queen in SQ_A1 when castling rook is in SQ_B1.
        return !attackers_to(to, pieces() ^ to_sq(m), ~us);
    }

    Bitboard occupied = (type_of(m) != DROP ? pieces() ^ from : pieces()) | to;
    // The wall placed with the move can block attacks on the king
    if (walling() && (!var->wallOrMove || from == to))
        occupied |= gating_square(m);

    // Flying general rule and bikjang
    // In case of bikjang passing is always allowed, even when in check
    if (st->bikjang && is_pass(m))
        return true;
    if ((var->flyingGeneral && count<KING>(us)) || st->bikjang)
    {
        Square s = type_of(moved_piece(m)) == KING ? to : square<KING>(us);
        if (attacks_bb(~us, ROOK, s, occupied) & pieces(~us, KING) & ~square_bb(to))
            return false;
    }

    // Makpong rule
    if (var->makpongRule && checkers() && type_of(moved_piece(m)) == KING && (checkers() ^ to))
        return false;

    // If the moving piece is a king, check whether the destination square is
    // attacked by the opponent.
    if (type_of(moved_piece(m)) == KING)
        return !attackers_to(to, occupied, ~us);

    // Return early when without king
    if (!count<KING>(us))
        return true;

    Bitboard janggiCannons = pieces(JANGGI_CANNON);
    if (type_of(moved_piece(m)) == JANGGI_CANNON)
        janggiCannons = (type_of(m) == DROP ? janggiCannons : janggiCannons ^ from) | to;
    else if (janggiCannons & to)
        janggiCannons ^= to;

    // A non-king move is legal if the king is not under attack after the move.
    return !(attackers_to(square<KING>(us), occupied, ~us, janggiCannons) & ~SquareBB[to]);
}


// Takes a random move and tests whether the move is
// pseudo-legal. It is used to validate moves from TT that can be corrupted
// due to SMP concurrent access or hash position key aliasing.
bool Position::pseudo_legal(const Move m) const {

    Color  us   = sideToMove;
    Square from = m.from_sq();
    Square to   = m.to_sq();
    Piece  pc   = moved_piece(m);

    // Illegal moves to squares outside of board or to wall squares
    if (!(board_bb() & to))
        return false;

    // Use a fast check for piece drops
    if (type_of(m) == DROP)
        return piece_drops() && pc != NO_PIECE && color_of(pc) == us
            && (can_drop(us, in_hand_piece_type(m))
                || (two_boards() && allow_virtual_drop(us, type_of(pc))))
            && (drop_region(us, type_of(pc)) & ~pieces() & to)
            && (type_of(pc) == in_hand_piece_type(m)
                || (drop_promoted() && type_of(pc) == promoted_piece_type(in_hand_piece_type(m))));

    // Use a slower but simpler function for uncommon cases
    // yet we skip the legality check of MoveList<LEGAL>().
    if (type_of(m) != NORMAL || is_gating(m))
        return checkers() ? MoveList<EVASIONS>(*this).contains(m)
                          : MoveList<NON_EVASIONS>(*this).contains(m);

    //if walling, and walling is not optional, or they didn't move, do the checks.
    if (walling() && (!var->wallOrMove || (from == to)))
    {
        Bitboard wallsquares = st->wallSquares;

        // Illegal wall square placement
        if (!((board_bb() & ~((pieces() ^ from) | to)) & gating_square(m)))
            return false;
        if (!(var->wallingRegion[us] & gating_square(m)) ||  //putting a wall on disallowed square
            wallsquares & gating_square(m))                  //or square already with a wall
            return false;
        if (walling_rule() == ARROW
            && !(moves_bb(us, type_of(pc), to, pieces() ^ from) & gating_square(m)))
            return false;
        if (walling_rule() == PAST && (from != gating_square(m)))
            return false;
        if (walling_rule() == EDGE)
        {
            Bitboard validsquares = board_bb()
                                  & ((FileABB | file_bb(max_file()) | Rank1BB | rank_bb(max_rank()))
                                     | (shift<NORTH>(wallsquares) | shift<SOUTH>(wallsquares)
                                        | shift<EAST>(wallsquares) | shift<WEST>(wallsquares)));
            if (!(validsquares & gating_square(m)))
                return false;
        };
    }

    // Handle the case where a mandatory piece promotion/demotion is not taken
    if (mandatory_piece_promotion()
        && (is_promoted(from) ? piece_demotion()
                              : promoted_piece_type(type_of(pc)) != NO_PIECE_TYPE)
        && (promotion_zone(us) & (SquareBB[from] | to))
        && (!piece_promotion_on_capture() || capture(m)))
        return false;

    // Is not a promotion, so promotion piece must be empty
    if (promotion_type(m) != NO_PIECE_TYPE)
        return false;

    // If the 'from' square is not occupied by a piece belonging to the side to
    // move, the move is obviously not legal.
    if (pc == NO_PIECE || color_of(pc) != us)
        return false;

    // The destination square cannot be occupied by a friendly piece
    if (pieces(us) & to)
        return false;

    // Handle the special case of a pawn move
    if (type_of(pc) == PAWN)
    {
        // We have already handled promotion moves, so destination
        // cannot be on the 8th/1st rank.
        if (mandatory_pawn_promotion() && (promotion_zone(us) & to) && !sittuyin_promotion())
            return false;

        if (!(pawn_attacks_bb(us, from) & pieces(~us) & to)         // Not a capture
            && !((from + pawn_push(us) == to) && !(pieces() & to))  // Not a single push
            && !((from + 2 * pawn_push(us) == to)                   // Not a double push
                 && (double_step_region(us) & from) && !(pieces() & (to | (to - pawn_push(us)))))
            && !((from + 3 * pawn_push(us) == to)  // Not a triple push
                 && (triple_step_region(us) & from)
                 && !(pieces() & (to | (to - pawn_push(us)) | (to - 2 * pawn_push(us))))))
            return false;
    }
    else if (!((capture(m) ? attacks_from(us, type_of(pc), from)
                           : moves_from(us, type_of(pc), from))
               & to))
        return false;

    // Janggi cannon
    if (type_of(pc) == JANGGI_CANNON && (pieces(JANGGI_CANNON) & (between_bb(from, to) | to)))
        return false;

    // Evasions generator already takes care to avoid some kind of illegal moves
    // and legal() relies on this. We therefore have to take care that the same
    // kind of moves are filtered out here.
    if (checkers() && !(checkers() & non_sliding_riders()))
    {
        if (type_of(pc) != KING)
        {
            // Double check? In this case a king move is required
            if (more_than_one(checkers()))
                return false;

            // Our move must be a blocking evasion or a capture of the checking piece
            Square checksq = lsb(checkers());
            if (!(between_bb(square<KING>(us), lsb(checkers())) & to)
                || ((LeaperAttacks[~us][type_of(piece_on(checksq))][checksq] & square<KING>(us))
                    && !(checkers() & to)))
                return false;
        }
        // In case of king moves under check we have to remove king so as to catch
        // invalid moves like b1a1 when opposite queen is on c1.
        else if (attackers_to(to, pieces() ^ from, ~us))
            return false;
    }

    return true;
}


// Tests whether a pseudo-legal move gives a check
bool Position::gives_check(Move m) const {

    assert(m.is_ok());
    assert(color_of(moved_piece(m)) == sideToMove);

    Square from = m.from_sq();
    Square to   = m.to_sq();

    // No check possible without king
    if (!count<KING>(~sideToMove))
        return false;

    // Without special pieces and rules there are only direct and discovered checks
    if (var->fastChecks && (type_of(m) == NORMAL || type_of(m) == DROP) && !is_gating(m))
        return (check_squares(type_of(moved_piece(m))) & to)
            || (type_of(m) == NORMAL && (blockers_for_king(~sideToMove) & from)
                && (attackers_to(square<KING>(~sideToMove), (pieces() ^ from) | to, sideToMove)
                    & ~square_bb(from)));

    return gives_check_full(m);
}


// The complete test for checks, used for
// variants and moves that are not covered by the shortcut in gives_check()
bool Position::gives_check_full(Move m) const {

    Square from = from_sq(m);
    Square to   = to_sq(m);
    Square ksq  = square<KING>(~sideToMove);

    Bitboard occupied      = (type_of(m) != DROP ? pieces() ^ from : pieces()) | to;
    Bitboard janggiCannons = pieces(JANGGI_CANNON);
    if (type_of(moved_piece(m)) == JANGGI_CANNON)
        janggiCannons = (type_of(m) == DROP ? janggiCannons : janggiCannons ^ from) | to;
    else if (janggiCannons & to)
        janggiCannons ^= to;

    // Is there a direct check? Pieces can not attack outside of their mobility region.
    if (type_of(m) != PROMOTION && type_of(m) != PIECE_PROMOTION && type_of(m) != PIECE_DEMOTION
        && type_of(m) != CASTLING
        && !((var->petrifyOnCaptureTypes & type_of(moved_piece(m))) && capture(m)))
    {
        PieceType pt = type_of(moved_piece(m));
        if (!(AttackRiderTypes[pt] & (HOPPING_RIDERS | ASYMMETRICAL_RIDERS)))
        {
            // The mobility region is already considered in the check squares
            if (check_squares(pt) & to)
                return true;
        }
        else if ((PseudoAttacks[sideToMove][pt][to] & board_bb(sideToMove, pt) & ksq)
                 && (attacks_bb(sideToMove, pt, to, occupied) & ksq)
                 && (pt != JANGGI_CANNON
                     || (attacks_bb(sideToMove, pt, to, occupied & ~janggiCannons) & ksq)))
            return true;
    }

    // Is there a discovered check?
    // After passing in case of bikjang the king might already be in check
    if ((var->cannonLegal && !st->bikjang
           ? unblocks_king(m, ~sideToMove)
           : (type_of(m) != DROP && (blockers_for_king(~sideToMove) & from))
               || (non_sliding_riders() & pieces(sideToMove)))
        && attackers_to(ksq, occupied, sideToMove, janggiCannons) & occupied)
        return true;

    // Is there a check by gated pieces?
    if (is_gating(m)
        && attacks_bb(sideToMove, gating_type(m), gating_square(m), (pieces() ^ from) | to) & ksq)
        return true;

    // Petrified piece can't give check
    if ((var->petrifyOnCaptureTypes & type_of(moved_piece(m))) && capture(m))
        return false;

    // Is there a check by special diagonal moves?
    if (more_than_one(diagonal_lines() & (to | ksq)))
    {
        PieceType pt       = type_of(moved_piece(m));
        PieceType diagType = pt == WAZIR   ? FERS
                           : pt == SOLDIER ? PAWN
                           : pt == ROOK    ? BISHOP
                                           : NO_PIECE_TYPE;
        if (diagType && (attacks_bb(sideToMove, diagType, to, occupied) & ksq))
            return true;
        else if (pt == JANGGI_CANNON
                 && (rider_attacks_bb<RIDER_CANNON_DIAG>(to, occupied)
                     & rider_attacks_bb<RIDER_CANNON_DIAG>(to, occupied & ~janggiCannons) & ksq))
            return true;
    }

    switch (m.type_of())
    {
    case NORMAL :
    case DROP :
    case SPECIAL :
        return false;

    case PROMOTION :
        return attacks_bb(sideToMove, promotion_type(m), to, pieces() ^ from) & ksq;

    case PIECE_PROMOTION :
        return attacks_bb(sideToMove, promoted_piece_type(type_of(moved_piece(m))), to,
                          pieces() ^ from)
             & ksq;

    case PIECE_DEMOTION :
        return attacks_bb(sideToMove, type_of(unpromoted_piece_on(from)), to, pieces() ^ from)
             & ksq;

    // En passant capture with check? We have already handled the case of direct
    // checks and ordinary discovered check, so the only case we need to handle
    // is the unusual case of a discovered check through the captured pawn.
    case EN_PASSANT : {
        Square   capsq = capture_square(to);
        Bitboard b     = (pieces() ^ from ^ capsq) | to;

        return attackers_to(ksq, b) & pieces(sideToMove) & b;
    }
    default :  //CASTLING
    {
        // Castling is encoded as 'king captures the rook'
        Square kfrom = from;
        Square rfrom = to;
        Square kto =
          make_square(rfrom > kfrom ? castling_kingside_file() : castling_queenside_file(),
                      castling_rank(sideToMove));
        Square rto = kto + (rfrom > kfrom ? WEST : EAST);

        // Is there a discovered check?
        if (castling_rank(WHITE) > RANK_1
            && ((blockers_for_king(~sideToMove) & rfrom)
                || (non_sliding_riders() & pieces(sideToMove)))
            && attackers_to(ksq, (pieces() ^ kfrom ^ rfrom) | rto | kto, sideToMove))
            return true;

        // Direct check by a non-king castling piece
        if (type_of(piece_on(kfrom)) != KING
            && (attacks_bb(sideToMove, type_of(piece_on(kfrom)), kto,
                           (pieces() ^ kfrom ^ rfrom) | rto | kto)
                & ksq))
            return true;

        return (PseudoAttacks[sideToMove][type_of(piece_on(rfrom))][rto] & ksq)
            && (attacks_bb(sideToMove, type_of(piece_on(rfrom)), rto,
                           (pieces() ^ kfrom ^ rfrom) | rto | kto)
                & ksq);
    }
    }
}


// Makes a move, and saves all information necessary
// to a StateInfo object. The move is assumed to be legal. Pseudo-legal
// moves should be filtered out before this function is called.
void Position::do_move(Move m, StateInfo& newSt, bool givesCheck) {
    DirtyPiece dp;
    do_move(m, newSt, givesCheck, dp);
}

void Position::do_move(Move m, StateInfo& newSt, bool givesCheck, DirtyPiece& dp) {

    assert(m.is_ok());
    assert(&newSt != st);

    Key k = st->key ^ Zobrist::side;

    // Copy some fields of the old state to our new StateInfo object except the
    // ones which are going to be recalculated from scratch anyway and then switch
    // our state pointer to point to the new (ready to be updated) state.
    std::memcpy(static_cast<void*>(&newSt), static_cast<void*>(st), offsetof(StateInfo, key));
    newSt.previous = st;
    st             = &newSt;
    st->move       = m;

    // Increment ply counters. In particular, rule50 will be reset to zero later on
    // in case of a capture or a pawn move.
    ++gamePly;
    ++st->rule50;
    ++st->pliesFromNull;
    if (st->countingLimit)
        ++st->countingPly;

    // Used by NNUE
    dp.dirty_num = 1;

    Color  us       = sideToMove;
    Color  them     = ~us;
    Square from     = from_sq(m);
    Square to       = to_sq(m);
    Piece  pc       = moved_piece(m);
    Piece  captured = piece_on(type_of(m) == EN_PASSANT ? capture_square(to) : to);
    if (to == from)
    {
        assert((type_of(m) == PROMOTION && sittuyin_promotion())
               || (is_pass(m) && (pass(us) || var->wallOrMove)));
        captured = NO_PIECE;
    }
    st->capturedpromoted        = is_promoted(to);
    st->unpromotedCapturedPiece = captured ? unpromoted_piece_on(to) : NO_PIECE;
    st->pass                    = is_pass(m);

    assert(color_of(pc) == us);
    assert(captured == NO_PIECE || color_of(captured) == (m.type_of() != CASTLING ? them : us));
    assert(type_of(captured) != KING);

    if (check_counting() && givesCheck)
        k ^= Zobrist::checks[us][st->checksRemaining[us]]
           ^ Zobrist::checks[us][--(st->checksRemaining[us])];

    if (type_of(m) == CASTLING)
    {
        assert(type_of(pc) != NO_PIECE_TYPE);
        assert(castling_rook_pieces(us) & type_of(captured));

        Square rfrom, rto;
        do_castling<true>(us, from, to, rfrom, rto, &dp);

        k ^= Zobrist::psq[captured][rfrom] ^ Zobrist::psq[captured][rto];
        captured = NO_PIECE;
    }

    if (captured)
    {
        Square capsq = to;

        if (type_of(m) == EN_PASSANT)
        {
            capsq             = capture_square(to);
            st->captureSquare = capsq;

            assert(st->epSquares & to);
            assert(var->enPassantRegion[us] & to);
            assert(piece_on(to) == NO_PIECE);
        }

        // If the captured piece is a pawn, update pawn hash key, otherwise
        // update non-pawn material.
        if (type_of(captured) == PAWN)
            st->pawnKey ^= Zobrist::psq[captured][capsq];
        else
            st->nonPawnMaterial[them] -= PieceValue[MG][captured];

        if (Eval::useNNUE)
        {
            dp.dirty_num = 2;  // 1 piece moved, 1 piece captured
            dp.piece[1]  = captured;
            dp.from[1]   = capsq;
            dp.to[1]     = SQ_NONE;
        }

        // Update board and piece lists
        bool  capturedPromoted   = is_promoted(capsq);
        Piece unpromotedCaptured = unpromoted_piece_on(capsq);
        remove_piece(capsq);

        if (type_of(m) == EN_PASSANT)
            board[capsq] = NO_PIECE;
        if (captures_to_hand())
        {
            Piece pieceToHand =
              !capturedPromoted || drop_loop() ? ~captured
              : unpromotedCaptured
                ? ~unpromotedCaptured
                : make_piece(~color_of(captured), main_promotion_pawn_type(color_of(captured)));
            add_to_hand(pieceToHand);
            if (!free_drops())
            {
                int n = pieceCountInHand[color_of(pieceToHand)][type_of(pieceToHand)];
                k ^= Zobrist::hand(pieceToHand, n - 1) ^ Zobrist::hand(pieceToHand, n);
            }

            if (Eval::useNNUE)
            {
                dp.handPiece[1] = pieceToHand;
                dp.handCount[1] = pieceCountInHand[color_of(pieceToHand)][type_of(pieceToHand)];
            }
        }
        else if (Eval::useNNUE)
            dp.handPiece[1] = NO_PIECE;

        // Update material hash key and prefetch access to materialTable
        k ^= Zobrist::psq[captured][capsq];
        st->materialKey ^= Zobrist::psq[captured][pieceCount[captured]];
#ifndef NO_THREADS
        // Positions outside of the search, e.g. for perft, may have no worker
        if (thisThread)
            prefetch(thisThread->materialTable[material_key(var->endgameEval)]);
#endif
        // Reset rule 50 counter
        st->rule50 = 0;
    }

    // Update hash key
    if (type_of(m) == DROP)
    {
        k ^= Zobrist::psq[pc][to];
        // Free drops do not change the count in hand
        if (!free_drops())
        {
            Piece pc_hand = make_piece(us, in_hand_piece_type(m));
            int   n       = pieceCountInHand[us][in_hand_piece_type(m)];
            k ^= Zobrist::hand(pc_hand, n) ^ Zobrist::hand(pc_hand, n - 1);
        }

        // Reset rule 50 counter for irreversible drops
        st->rule50 = 0;
    }
    else
    {
        k ^= Zobrist::psq[pc][from] ^ Zobrist::psq[pc][to];

        // Reset rule 50 draw counter for irreversible moves
        // - irreversible pawn/piece promotions
        // - irreversible pawn moves
        if (type_of(m) == PROMOTION || (type_of(m) == PIECE_PROMOTION && !piece_demotion())
            || ((var->nMoveRuleTypes[us] & type_of(pc))
                && !(PseudoMoves[0][us][type_of(pc)][to] & from)))
            st->rule50 = 0;
    }

    // Reset en passant squares
    while (st->epSquares)
        k ^= Zobrist::enpassant[file_of(pop_lsb(st->epSquares))];

    // Update castling rights if needed
    if (type_of(m) != DROP && !is_pass(m) && st->castlingRights
        && (castlingRightsMask[from] | castlingRightsMask[to]))
    {
        k ^= Zobrist::castling[st->castlingRights];
        st->castlingRights &= ~(castlingRightsMask[from] | castlingRightsMask[to]);

        // Remove castling rights from opponent on the same side if oppositeCastling
        if ((var->oppositeCastling) && (type_of(m) == CASTLING))
        {
            bool kingSide = to > from;
            st->castlingRights &= ~(~us & (kingSide ? KING_SIDE : QUEEN_SIDE));
        }
        k ^= Zobrist::castling[st->castlingRights];
    }

    // Flip enclosed pieces
    st->flippedPieces = 0;
    if (flip_enclosed_pieces() && !is_pass(m))
    {
        // Find end of rows to be flipped
        if (flip_enclosed_pieces() == REVERSI)
        {
            Bitboard b =
              attacks_bb(us, QUEEN, to, ~pieces(~us)) & ~PseudoAttacks[us][KING][to] & pieces(us);
            while (b)
                st->flippedPieces |= between_bb(pop_lsb(b), to) ^ to;
        }
        else
        {
            assert((flip_enclosed_pieces() == ATAXX) || (flip_enclosed_pieces() == QUADWRANGLE));
            if ((flip_enclosed_pieces() == ATAXX)
                || (flip_enclosed_pieces() == QUADWRANGLE
                    && (PseudoAttacks[us][KING][to] & pieces(us) || type_of(m) == NORMAL)))
            {
                st->flippedPieces = PseudoAttacks[us][KING][to] & pieces(~us);
            }
        }

        // Flip pieces
        Bitboard to_flip = st->flippedPieces;
        while (to_flip)
        {
            Square s         = pop_lsb(to_flip);
            Piece  flipped   = piece_on(s);
            Piece  resulting = ~flipped;

            // remove opponent's piece
            remove_piece(s);
            k ^= Zobrist::psq[flipped][s];
            st->materialKey ^= Zobrist::psq[flipped][pieceCount[flipped]];
            st->nonPawnMaterial[them] -= PieceValue[MG][flipped];

            // add our piece
            put_piece(resulting, s);
            k ^= Zobrist::psq[resulting][s];
            st->materialKey ^= Zobrist::psq[resulting][pieceCount[resulting] - 1];
            st->nonPawnMaterial[us] += PieceValue[MG][resulting];
        }
    }

    // Move the piece. The tricky Chess960 castling is handled earlier
    if (type_of(m) == DROP)
    {
        if (Eval::useNNUE)
        {
            // Add drop piece
            dp.piece[0]     = pc;
            dp.handPiece[0] = make_piece(us, in_hand_piece_type(m));
            dp.handCount[0] = pieceCountInHand[us][in_hand_piece_type(m)];
            dp.from[0]      = SQ_NONE;
            dp.to[0]        = to;
        }

        int oldCastlingRights = st->castlingRights;
        drop_piece(make_piece(us, in_hand_piece_type(m)), pc, to);
        st->materialKey ^= Zobrist::psq[pc][pieceCount[pc] - 1];
        if (type_of(pc) != PAWN)
            st->nonPawnMaterial[us] += PieceValue[MG][pc];
        // Set castling rights for dropped king or rook
        if (castling_dropped_piece() && rank_of(to) == castling_rank(us))
        {
            if (type_of(pc) == castling_king_piece(us) && file_of(to) == castling_king_file())
            {
                st->castlingKingSquare[us] = to;
                Bitboard castling_rooks =
                  pieces(us) & rank_bb(castling_rank(us)) & (file_bb(FILE_A) | file_bb(max_file()));
                while (castling_rooks)
                {
                    Square s = pop_lsb(castling_rooks);
                    if (castling_rook_pieces(us) & type_of(piece_on(s)))
                        set_castling_right(us, s);
                }
            }
            else if (castling_rook_pieces(us) & type_of(pc))
            {
                if ((file_of(to) == FILE_A || file_of(to) == max_file())
                    && piece_on(make_square(castling_king_file(), castling_rank(us)))
                         == make_piece(us, castling_king_piece(us)))
                {
                    st->castlingKingSquare[us] =
                      make_square(castling_king_file(), castling_rank(us));
                    set_castling_right(us, to);
                }
            }
        }
        // Update the hash key for castling rights created by the drop
        if (st->castlingRights != oldCastlingRights)
            k ^= Zobrist::castling[oldCastlingRights] ^ Zobrist::castling[st->castlingRights];
    }
    else if (type_of(m) != CASTLING)
    {
        if (Eval::useNNUE)
        {
            dp.piece[0] = pc;
            dp.from[0]  = from;
            dp.to[0]    = to;
        }

        move_piece(from, to);
    }

    // If the moving piece is a pawn do some special extra work
    if (type_of(pc) == PAWN)
    {
        if (type_of(m) == PROMOTION || type_of(m) == PIECE_PROMOTION)
        {
            Piece promotion = make_piece(us, type_of(m) == PROMOTION ? promotion_type(m)
                                                                     : promoted_piece_type(PAWN));

            assert((promotion_zone(us) & to) || sittuyin_promotion());
            assert(type_of(promotion) >= KNIGHT && type_of(promotion) < KING);

            st->promotionPawn = piece_on(to);
            remove_piece(to);
            put_piece(promotion, to, true, type_of(m) == PIECE_PROMOTION ? pc : NO_PIECE);

            if (Eval::useNNUE)
            {
                // Promoting pawn to SQ_NONE, promoted piece from SQ_NONE
                dp.to[0]                   = SQ_NONE;
                dp.handPiece[0]            = NO_PIECE;
                dp.piece[dp.dirty_num]     = promotion;
                dp.handPiece[dp.dirty_num] = NO_PIECE;
                dp.from[dp.dirty_num]      = SQ_NONE;
                dp.to[dp.dirty_num]        = to;
                dp.dirty_num++;
            }

            // Update hash keys
            k ^= Zobrist::psq[pc][to] ^ Zobrist::psq[promotion][to];
            st->pawnKey ^= Zobrist::psq[pc][to];
            st->materialKey ^=
              Zobrist::psq[promotion][pieceCount[promotion] - 1] ^ Zobrist::psq[pc][pieceCount[pc]];

            // Update material
            st->nonPawnMaterial[us] += PieceValue[MG][promotion];
        }

        // Set en passant square(s) if the moved pawn can be captured
        else if (type_of(m) != DROP
                 && (std::abs(int(to) - int(from)) == 2 * NORTH
                     || std::abs(int(to) - int(from)) == 3 * NORTH))
        {
            if ((var->enPassantRegion[them] & (to - pawn_push(us)))
                && ((pawn_attacks_bb(us, to - pawn_push(us)) & pieces(them, PAWN))
                    || var->enPassantTypes[them] & ~piece_set(PAWN))
                && !(walling() && gating_square(m) == to - pawn_push(us)))
            {
                st->epSquares |= to - pawn_push(us);
                k ^= Zobrist::enpassant[file_of(to)];
            }
            if (std::abs(int(to) - int(from)) == 3 * NORTH
                && (var->enPassantRegion[them] & (to - 2 * pawn_push(us)))
                && ((pawn_attacks_bb(us, to - 2 * pawn_push(us)) & pieces(them, PAWN))
                    || var->enPassantTypes[them] & ~piece_set(PAWN))
                && !(walling() && gating_square(m) == to - 2 * pawn_push(us)))
            {
                st->epSquares |= to - 2 * pawn_push(us);
                k ^= Zobrist::enpassant[file_of(to)];
            }
        }

        // Update pawn hash key
        st->pawnKey ^= (type_of(m) != DROP ? Zobrist::psq[pc][from] : 0) ^ Zobrist::psq[pc][to];
    }
    else if (type_of(m) == PROMOTION || type_of(m) == PIECE_PROMOTION)
    {
        Piece promotion = make_piece(
          us, type_of(m) == PROMOTION ? promotion_type(m) : promoted_piece_type(type_of(pc)));

        st->promotionPawn = piece_on(to);
        remove_piece(to);
        put_piece(promotion, to, true, type_of(m) == PIECE_PROMOTION ? pc : NO_PIECE);

        if (Eval::useNNUE)
        {
            // Promoting piece to SQ_NONE, promoted piece from SQ_NONE
            dp.to[0]                   = SQ_NONE;
            dp.handPiece[0]            = NO_PIECE;
            dp.piece[dp.dirty_num]     = promotion;
            dp.handPiece[dp.dirty_num] = NO_PIECE;
            dp.from[dp.dirty_num]      = SQ_NONE;
            dp.to[dp.dirty_num]        = to;
            dp.dirty_num++;
        }

        // Update hash keys
        k ^= Zobrist::psq[pc][to] ^ Zobrist::psq[promotion][to];
        st->materialKey ^=
          Zobrist::psq[promotion][pieceCount[promotion] - 1] ^ Zobrist::psq[pc][pieceCount[pc]];

        // Update material
        st->nonPawnMaterial[us] += PieceValue[MG][promotion] - PieceValue[MG][pc];
    }
    else if (type_of(m) == PIECE_DEMOTION)
    {
        Piece demotion = unpromoted_piece_on(to);

        remove_piece(to);
        put_piece(demotion, to);

        if (Eval::useNNUE)
        {
            // Demoting piece to SQ_NONE, demoted piece from SQ_NONE
            dp.to[0]                   = SQ_NONE;
            dp.handPiece[0]            = NO_PIECE;
            dp.piece[dp.dirty_num]     = demotion;
            dp.handPiece[dp.dirty_num] = NO_PIECE;
            dp.from[dp.dirty_num]      = SQ_NONE;
            dp.to[dp.dirty_num]        = to;
            dp.dirty_num++;
        }

        // Update hash keys
        k ^= Zobrist::psq[pc][to] ^ Zobrist::psq[demotion][to];
        st->materialKey ^=
          Zobrist::psq[demotion][pieceCount[demotion] - 1] ^ Zobrist::psq[pc][pieceCount[pc]];

        // Update material
        st->nonPawnMaterial[us] += PieceValue[MG][demotion] - PieceValue[MG][pc];
    }
    // Set en passant square(s) if the moved piece can be captured
    else if (type_of(m) != DROP
             && ((PseudoMoves[1][us][type_of(pc)][from] & ~PseudoMoves[0][us][type_of(pc)][from])
                 & to))
    {
        assert(type_of(pc) != PAWN);
        st->epSquares = between_bb(from, to) & var->enPassantRegion[them];
        for (Bitboard b = st->epSquares; b;)
            k ^= Zobrist::enpassant[file_of(pop_lsb(b))];
    }


    // Set capture piece
    st->capturedPiece = captured;

    // Add gating piece
    if (is_gating(m))
    {
        Square gate         = gating_square(m);
        Piece  gating_piece = make_piece(us, gating_type(m));

        if (Eval::useNNUE)
        {
            // Add gating piece
            dp.piece[dp.dirty_num]     = gating_piece;
            dp.handPiece[dp.dirty_num] = gating_piece;
            dp.handCount[dp.dirty_num] = pieceCountInHand[us][gating_type(m)];
            dp.from[dp.dirty_num]      = SQ_NONE;
            dp.to[dp.dirty_num]        = gate;
            dp.dirty_num++;
        }

        put_piece(gating_piece, gate);
        if (!free_drops())
        {
            int n = pieceCountInHand[us][gating_type(m)];
            k ^= Zobrist::hand(gating_piece, n) ^ Zobrist::hand(gating_piece, n - 1);
        }
        remove_from_hand(gating_piece);

        st->gatesBB[us] ^= gate;
        k ^= Zobrist::psq[gating_piece][gate];
        st->materialKey ^= Zobrist::psq[gating_piece][pieceCount[gating_piece] - 1];
        st->nonPawnMaterial[us] += PieceValue[MG][gating_piece];
    }

    // Remove gates
    if (gating())
    {
        if (is_ok(from) && (gates(us) & from))
            st->gatesBB[us] ^= from;
        if (type_of(m) == CASTLING && (gates(us) & to_sq(m)))
            st->gatesBB[us] ^= to_sq(m);
        if (gates(them) & to)
            st->gatesBB[them] ^= to;
        if (seirawan_gating() && count_in_hand(us, ALL_PIECES) == 0 && !captures_to_hand())
            st->gatesBB[us] = 0;
    }

    // Remove king leaping right when aimed by a rook
    if (cambodian_moves() && type_of(pc) == ROOK
        && (square<KING>(them) & gates(them) & attacks_bb<ROOK>(to)))
        st->gatesBB[them] ^= square<KING>(them);


    // Remove the blast pieces
    if (captured && (blast_on_capture() || var->petrifyOnCaptureTypes))
    {
        std::memset(st->unpromotedBycatch, 0, sizeof(st->unpromotedBycatch));
        st->demotedBycatch = st->promotedBycatch = 0;
        Bitboard blastImmune                     = 0;
        for (PieceSet ps = blast_immune_types(); ps;)
        {
            PieceType pt = pop_lsb(ps);
            blastImmune |= pieces(pt);
        };
        Bitboard blast =
          blast_on_capture()
            ? ((attacks_bb<KING>(to) & ((pieces(WHITE) | pieces(BLACK)) ^ pieces(PAWN))) | to)
                & (pieces() ^ blastImmune)
          : var->petrifyOnCaptureTypes & type_of(pc) ? square_bb(to)
                                                     : Bitboard(0);
        while (blast)
        {
            Square bsq = pop_lsb(blast);
            Piece  bpc = piece_on(bsq);
            Color  bc  = color_of(bpc);
            if (type_of(bpc) != PAWN)
                st->nonPawnMaterial[bc] -= PieceValue[MG][bpc];

            if (Eval::useNNUE)
            {
                dp.piece[dp.dirty_num]     = bpc;
                dp.handPiece[dp.dirty_num] = NO_PIECE;
                dp.from[dp.dirty_num]      = bsq;
                dp.to[dp.dirty_num]        = SQ_NONE;
                dp.dirty_num++;
            }

            // Update board and piece lists
            // In order to not have to store the values of both board and unpromotedBoard,
            // demote promoted pieces, but keep promoted pawns as promoted,
            // and store demotion/promotion bitboards to disambiguate the piece state
            bool  capturedPromoted     = is_promoted(bsq);
            Piece unpromotedCaptured   = unpromoted_piece_on(bsq);
            st->unpromotedBycatch[bsq] = unpromotedCaptured ? unpromotedCaptured : bpc;
            if (unpromotedCaptured)
                st->demotedBycatch |= bsq;
            else if (capturedPromoted)
                st->promotedBycatch |= bsq;
            remove_piece(bsq);
            board[bsq] = NO_PIECE;
            if (captures_to_hand())
            {
                Piece pieceToHand = !capturedPromoted || drop_loop() ? ~bpc
                                  : unpromotedCaptured               ? ~unpromotedCaptured
                                                       : make_piece(~color_of(bpc), PAWN);
                add_to_hand(pieceToHand);
                if (!free_drops())
                {
                    int n = pieceCountInHand[color_of(pieceToHand)][type_of(pieceToHand)];
                    k ^= Zobrist::hand(pieceToHand, n - 1) ^ Zobrist::hand(pieceToHand, n);
                }

                if (Eval::useNNUE)
                {
                    dp.handPiece[dp.dirty_num - 1] = pieceToHand;
                    dp.handCount[dp.dirty_num - 1] =
                      pieceCountInHand[color_of(pieceToHand)][type_of(pieceToHand)];
                }
            }

            // Update material hash key
            k ^= Zobrist::psq[bpc][bsq];
            st->materialKey ^= Zobrist::psq[bpc][pieceCount[bpc]];
            if (type_of(bpc) == PAWN)
                st->pawnKey ^= Zobrist::psq[bpc][bsq];

            // Update castling rights if needed
            if (st->castlingRights && castlingRightsMask[bsq])
            {
                k ^= Zobrist::castling[st->castlingRights];
                st->castlingRights &= ~castlingRightsMask[bsq];
                k ^= Zobrist::castling[st->castlingRights];
            }

            // Make a wall square where the piece was
            if (bsq == to ? bool(var->petrifyOnCaptureTypes & type_of(bpc))
                          : var->petrifyBlastPieces)
            {
                st->wallSquares |= bsq;
                byTypeBB[ALL_PIECES] |= bsq;
                k ^= Zobrist::wall[bsq];
                st->minorPieceKey ^= Zobrist::wall[bsq];
            }
        }
    }

    // Add gated wall square
    // if wallOrMove, only actually place the wall if they gave up their move
    if (walling() && (!var->wallOrMove || (from == to)))
    {
        // Reset wall squares for duck walling
        if (walling_rule() == DUCK)
        {
            Bitboard b = st->previous->wallSquares;
            byTypeBB[ALL_PIECES] ^= b;
            while (b)
            {
                Square s = pop_lsb(b);
                k ^= Zobrist::wall[s];
                st->minorPieceKey ^= Zobrist::wall[s];
            }
            st->wallSquares = 0;
        }
        st->wallSquares |= gating_square(m);
        byTypeBB[ALL_PIECES] |= gating_square(m);
        k ^= Zobrist::wall[gating_square(m)];
        st->minorPieceKey ^= Zobrist::wall[gating_square(m)];
    }

    // Update the key with the final value
    st->key = k;
    // Calculate checkers bitboard (if move gives check)
    st->checkersBB = givesCheck ? attackers_to(square<KING>(them), us) & pieces(us) : Bitboard(0);
    assert(givesCheck == bool(st->checkersBB));

    sideToMove = ~sideToMove;

    if (counting_rule())
    {
        if (counting_rule() != ASEAN_COUNTING && type_of(captured) == PAWN
            && count<ALL_PIECES>(~sideToMove) == 1 && !count<PAWN>() && count_limit(~sideToMove))
        {
            st->countingLimit = 2 * count_limit(~sideToMove);
            st->countingPly   = 2 * count<ALL_PIECES>() - 1;
        }

        if ((!st->countingLimit
             || ((captured || type_of(m) == PROMOTION) && count<ALL_PIECES>(sideToMove) == 1))
            && count_limit(sideToMove))
        {
            st->countingLimit = 2 * count_limit(sideToMove);
            st->countingPly = counting_rule() == ASEAN_COUNTING || count<ALL_PIECES>(sideToMove) > 1
                              ? 0
                              : 2 * count<ALL_PIECES>();
        }
    }

    // Update king attacks used for fast check detection
    set_blockers();
    set_check_info();

    // Calculate the repetition info. It is the ply distance from the previous
    // occurrence of the same position, negative in the 3-fold case, or zero
    // if the position was not repeated.
    st->repetition = 0;
    int end = captures_to_hand() ? st->pliesFromNull : std::min(st->rule50, st->pliesFromNull);
    if (end >= 4)
    {
        StateInfo* stp = st->previous->previous;
        for (int i = 4; i <= end; i += 2)
        {
            stp = stp->previous->previous;
            if (stp->key == st->key)
            {
                st->repetition = stp->repetition ? -i : i;
                break;
            }
        }
    }

    assert(pos_is_ok());
}


// Unmakes a move. When it returns, the position should
// be restored to exactly the same state as before the move was made.
void Position::undo_move(Move m) {

    assert(m.is_ok());

    sideToMove = ~sideToMove;

    Color  us   = sideToMove;
    Square from = m.from_sq();
    Square to   = m.to_sq();
    Piece  pc   = piece_on(to);

    assert(type_of(m) == DROP || empty(from) || type_of(m) == CASTLING || is_gating(m)
           || (type_of(m) == PROMOTION && sittuyin_promotion())
           || (is_pass(m) && (pass(us) || var->wallOrMove)));
    assert(type_of(st->capturedPiece) != KING);

    // Reset wall squares
    byTypeBB[ALL_PIECES] ^= st->wallSquares ^ st->previous->wallSquares;

    // Add the blast pieces
    if (st->capturedPiece && (blast_on_capture() || var->petrifyOnCaptureTypes))
    {
        Bitboard blast = attacks_bb<KING>(to) | to;
        while (blast)
        {
            Square bsq           = pop_lsb(blast);
            Piece  unpromotedBpc = st->unpromotedBycatch[bsq];
            Piece  bpc =
              st->demotedBycatch & bsq
                 ? make_piece(color_of(unpromotedBpc), promoted_piece_type(type_of(unpromotedBpc)))
                 : unpromotedBpc;
            bool isPromoted = (st->promotedBycatch | st->demotedBycatch) & bsq;

            // Update board and piece lists
            if (bpc)
            {
                put_piece(bpc, bsq, isPromoted,
                          st->demotedBycatch & bsq ? unpromotedBpc : NO_PIECE);
                if (captures_to_hand())
                    remove_from_hand(!drop_loop() && (st->promotedBycatch & bsq)
                                       ? make_piece(~color_of(unpromotedBpc), PAWN)
                                       : ~unpromotedBpc);
            }
        }
        // Reset piece since it exploded itself
        pc = piece_on(to);
    }

    // Remove gated piece
    if (is_gating(m))
    {
        Piece gating_piece = make_piece(us, gating_type(m));
        remove_piece(gating_square(m));
        board[gating_square(m)] = NO_PIECE;
        add_to_hand(gating_piece);
        st->gatesBB[us] |= gating_square(m);
    }

    if (type_of(m) == PROMOTION)
    {
        assert((promotion_zone(us) & to) || sittuyin_promotion());
        assert(type_of(pc) == promotion_type(m));
        assert(type_of(pc) >= KNIGHT && type_of(pc) < KING);
        assert(type_of(st->promotionPawn) == main_promotion_pawn_type(us) || !captures_to_hand());

        remove_piece(to);
        pc = st->promotionPawn;
        put_piece(pc, to);
    }
    else if (type_of(m) == PIECE_PROMOTION)
    {
        Piece unpromotedPiece = unpromoted_piece_on(to);
        remove_piece(to);
        pc = unpromotedPiece;
        put_piece(pc, to);
    }
    else if (type_of(m) == PIECE_DEMOTION)
    {
        remove_piece(to);
        Piece unpromotedPc = pc;
        pc                 = make_piece(us, promoted_piece_type(type_of(pc)));
        put_piece(pc, to, true, unpromotedPc);
    }

    if (m.type_of() == CASTLING)
    {
        Square rfrom, rto;
        do_castling<false>(us, from, to, rfrom, rto);
    }
    else
    {
        if (type_of(m) == DROP)
            undrop_piece(make_piece(us, in_hand_piece_type(m)), to);  // Remove the dropped piece
        else
            move_piece(to, from);  // Put the piece back at the source square

        if (st->capturedPiece)
        {
            Square capsq = to;

            if (m.type_of() == EN_PASSANT)
            {
                capsq = st->captureSquare;

                assert(st->previous->epSquares & to);
                assert(var->enPassantRegion[sideToMove] & to);
                assert(piece_on(capsq) == NO_PIECE);
            }

            put_piece(st->capturedPiece, capsq, st->capturedpromoted,
                      st->unpromotedCapturedPiece);  // Restore the captured piece
            if (captures_to_hand())
                remove_from_hand(
                  !drop_loop() && st->capturedpromoted
                    ? (st->unpromotedCapturedPiece
                         ? ~st->unpromotedCapturedPiece
                         : make_piece(~color_of(st->capturedPiece), main_promotion_pawn_type(us)))
                    : ~st->capturedPiece);
        }
    }

    if (flip_enclosed_pieces())
    {
        // Flip pieces
        Bitboard to_flip = st->flippedPieces;
        while (to_flip)
        {
            Square s         = pop_lsb(to_flip);
            Piece  resulting = ~piece_on(s);
            remove_piece(s);
            put_piece(resulting, s);
        }
    }

    // Finally point our state pointer back to the previous state
    st = st->previous;
    --gamePly;

    assert(pos_is_ok());
}


// Helper used to do/undo a castling move. This is a bit
// tricky in Chess960 where from/to squares can overlap.
template<bool Do>
void Position::do_castling(
  Color us, Square from, Square& to, Square& rfrom, Square& rto, DirtyPiece* const dp) {

    bool kingSide = to > from;
    rfrom         = to;  // Castling is encoded as "king captures friendly rook"
    to            = make_square(kingSide ? castling_kingside_file() : castling_queenside_file(),
                     castling_rank(us));
    rto = to + (kingSide ? WEST : EAST);

    Piece castlingKingPiece = piece_on(Do ? from : to);
    Piece castlingRookPiece = piece_on(Do ? rfrom : rto);

    if (Do && Eval::useNNUE)
    {
        assert(dp);
        dp->piece[0]  = castlingKingPiece;
        dp->from[0]   = from;
        dp->to[0]     = to;
        dp->piece[1]  = castlingRookPiece;
        dp->from[1]   = rfrom;
        dp->to[1]     = rto;
        dp->dirty_num = 2;
    }

    // Remove both pieces first since squares could overlap in Chess960
    remove_piece(Do ? from : to);
    remove_piece(Do ? rfrom : rto);
    board[Do ? from : to] = board[Do ? rfrom : rto] =
      NO_PIECE;  // Since remove_piece doesn't do it for us
    put_piece(castlingKingPiece, Do ? to : from);
    put_piece(castlingRookPiece, Do ? rto : rfrom);
}


// Used to do a "null move": it flips
// the side to move without executing any move on the board.
void Position::do_null_move(StateInfo& newSt, TranspositionTable& tt) {

    assert(!checkers());
    assert(&newSt != st);

    std::memcpy(&newSt, st, sizeof(StateInfo));

    newSt.previous = st;
    st             = &newSt;

    while (st->epSquares)
        st->key ^= Zobrist::enpassant[file_of(pop_lsb(st->epSquares))];

    st->key ^= Zobrist::side;
    ++st->rule50;
    prefetch(tt.first_entry(key()));

    st->pliesFromNull = 0;

    st->capturedPiece = NO_PIECE;
    st->move          = Move::null();
    st->pass          = false;

    sideToMove = ~sideToMove;

    // The blockers are copied from the previous state, as the board does not change
    set_check_info();

    st->repetition = 0;

    assert(pos_is_ok());
}


// Must be used to undo a "null move"
void Position::undo_null_move() {

    assert(!checkers());

    st         = st->previous;
    sideToMove = ~sideToMove;
}


// Computes the new hash key after the given move. Needed
// for speculative prefetch. It doesn't recognize special moves like castling,
// en passant and promotions.
Key Position::key_after(Move m) const {

    Square from     = from_sq(m);
    Square to       = to_sq(m);
    Piece  pc       = moved_piece(m);
    Piece  captured = piece_on(to);
    Key    k        = st->key ^ Zobrist::side;

    if (captured)
    {
        k ^= Zobrist::psq[captured][to];
        if (captures_to_hand())
        {
            Piece removeFromHand =
              !drop_loop() && is_promoted(to)
                ? make_piece(~color_of(captured), main_promotion_pawn_type(color_of(captured)))
                : ~captured;
            if (!free_drops())
            {
                int n = pieceCountInHand[color_of(removeFromHand)][type_of(removeFromHand)];
                k ^= Zobrist::hand(removeFromHand, n + 1) ^ Zobrist::hand(removeFromHand, n);
            }
        }
    }
    if (type_of(m) == DROP)
    {
        k ^= Zobrist::psq[pc][to];
        // Free drops do not change the count in hand
        if (!free_drops())
        {
            Piece pc_hand = make_piece(sideToMove, in_hand_piece_type(m));
            int   n       = pieceCountInHand[sideToMove][in_hand_piece_type(m)];
            k ^= Zobrist::hand(pc_hand, n) ^ Zobrist::hand(pc_hand, n - 1);
        }
        return k;
    }

    k ^= Zobrist::psq[pc][to] ^ Zobrist::psq[pc][from];

    return (captured || type_of(pc) == PAWN) ? k : adjust_key50<true>(k);
}


Value Position::blast_see(Move m) const {
    assert(is_ok(m));

    Square   from   = from_sq(m);
    Square   to     = to_sq(m);
    Color    us     = color_of(moved_piece(m));
    Bitboard fromto = type_of(m) == DROP ? square_bb(to) : from | to;
    Bitboard blast =
      ((attacks_bb<KING>(to) & ~pieces(PAWN)) | fromto) & (pieces(WHITE) | pieces(BLACK));

    Value result = VALUE_ZERO;

    // Add the least valuable attacker for quiet moves
    if (!capture(m))
    {
        Bitboard attackers   = attackers_to(to, pieces() ^ fromto, ~us);
        Value    minAttacker = VALUE_INFINITE;

        while (attackers)
        {
            Square s = pop_lsb(attackers);
            if (!(extinction_piece_types() & type_of(piece_on(s))))
                minAttacker = std::min(minAttacker,
                                       blast & s ? VALUE_ZERO : CapturePieceValue[MG][piece_on(s)]);
        }

        if (minAttacker == VALUE_INFINITE)
            return VALUE_ZERO;

        result += minAttacker;
        if (type_of(m) == DROP)
            result -= CapturePieceValue[MG][dropped_piece_type(m)];
    }

    // Sum up blast piece values
    bool extinctsUs   = false;
    bool extinctsThem = false;
    while (blast)
    {
        Piece bpc = piece_on(pop_lsb(blast));
        if (extinction_piece_types() & type_of(bpc))
        {
            if (color_of(bpc) == us)
                extinctsUs = true;
            else
                extinctsThem = true;
        }
        result += color_of(bpc) == us ? -CapturePieceValue[MG][bpc] : CapturePieceValue[MG][bpc];
    }

    // Evaluate extinctions
    if (!capture(m))
    {
        // For quiet moves, the opponent can decide whether to capture or not
        // so they can pick the better of the two
        if (extinctsThem && extinctsUs)
            return VALUE_ZERO;
        if (extinctsThem)
            return std::min(-extinction_value(), VALUE_ZERO);
        if (extinctsUs)
            return std::min(extinction_value(), VALUE_ZERO);
    }
    else
    {
        if (extinctsUs)
            return extinction_value();
        if (extinctsThem)
            return -extinction_value();
    }

    return capture(m) || must_capture() ? result - 1 : std::min(result, VALUE_ZERO);
}


/// Position::see_ge (Static Exchange Evaluation Greater or Equal) tests if the
/// SEE value of move is greater or equal to the given threshold. We'll use an
/// algorithm similar to alpha-beta pruning with a null window.

bool Position::see_ge(Move m, Bitboard& occupied, Value threshold) const {

    // Initialize occupancy for callers inspecting it even when SEE is not evaluated
    occupied = pieces();

    assert(m.is_ok());

    // Only deal with normal moves, assume others pass a simple SEE
    if (type_of(m) != NORMAL && type_of(m) != DROP && type_of(m) != PIECE_PROMOTION)
        return VALUE_ZERO >= threshold;

    Square from = m.from_sq(), to = m.to_sq();

    // Rules that affect the evaluation of exchanges
    if (var->specialSee)
    {
        // nCheck
        if (check_counting() && color_of(moved_piece(m)) == sideToMove && gives_check(m))
            return true;

        // Atomic explosion SEE
        if (blast_on_capture())
            return blast_see(m) >= threshold;

        // Extinction
        if (extinction_value() != VALUE_NONE && piece_on(to)
            && (((extinction_piece_types() & type_of(piece_on(to)))
                 && pieceCount[piece_on(to)] == extinction_piece_count() + 1)
                || ((extinction_piece_types() & ALL_PIECES)
                    && count<ALL_PIECES>(~sideToMove) == extinction_piece_count() + 1)))
            return extinction_value() < VALUE_ZERO;

        // Do not evaluate SEE if value would be unreliable
        if (endgame_eval() == EG_EVAL_MISERE || must_capture() || !checking_permitted()
            || count<CLOBBER_PIECE>() == count<ALL_PIECES>())
            return VALUE_ZERO >= threshold;
    }

    // Do not evaluate SEE if value would be unreliable
    if (is_gating(m))
        return VALUE_ZERO >= threshold;

    int swap = PieceValue[MG][piece_on(to)] - threshold;
    if (swap < 0)
        return false;

    swap = PieceValue[MG][moved_piece(m)] - swap;
    if (swap <= 0)
        return true;

    // Petrification ends SEE
    if (var->petrifyOnCaptureTypes & type_of(moved_piece(m)) && capture(m))
        return false;

    occupied = (type_of(m) != DROP ? pieces() ^ from : pieces())
             ^ to;  // xoring to is important for pinned piece logic
    Color    stm       = color_of(moved_piece(m));
    Bitboard attackers = 0;
    Bitboard stmAttackers, bb;
    int      res = 1;

    if (var->fastAttacks)
        attackers = attackers_to(to, occupied);
    else
    {
        // The move is safe if there is no recapture, so only then we need our own attackers.
        // With flying general their king might also recapture along a line.
        attackers = attackers_to(to, occupied, ~stm);
        if (!attackers && !(var->flyingGeneral && (attacks_bb<ROOK>(to) & pieces(~stm, KING))))
            return true;
        attackers |= attackers_to(to, occupied, stm);
    }

    // Flying general rule
    if (var->flyingGeneral)
    {
        if (attackers & pieces(stm, KING))
            attackers |= attacks_bb(stm, ROOK, to, occupied & ~pieces(ROOK)) & pieces(~stm, KING);
        if (attackers & pieces(~stm, KING))
            attackers |= attacks_bb(~stm, ROOK, to, occupied & ~pieces(ROOK)) & pieces(stm, KING);
    }

    // Janggi cannons can not capture each other
    if (type_of(moved_piece(m)) == JANGGI_CANNON
        && !(attackers & pieces(~stm) & ~pieces(JANGGI_CANNON)))
        attackers &= ~pieces(~stm, JANGGI_CANNON);

    while (true)
    {
        stm = ~stm;
        attackers &= occupied;

        // If stm has no more attackers then give up: stm loses
        if (!(stmAttackers = attackers & pieces(stm)))
            break;

        // Don't allow pinned pieces to attack as long as there are
        // pinners on their original square.
        if (pinners(~stm) & occupied)
        {
            stmAttackers &= ~blockers_for_king(stm);

            if (!stmAttackers)
                break;
        }

        // Ignore distant sliders
        if (walling_rule() == DUCK)
            stmAttackers &= attacks_bb<KING>(to) | ~(pieces(BISHOP, ROOK) | pieces(QUEEN));

        if (!stmAttackers)
            break;

        res ^= 1;

        // Locate and remove the next least valuable attacker, and add to
        // the bitboard 'attackers' any X-ray attackers behind it.
        if ((bb = stmAttackers & pieces(PAWN)))
        {
            occupied ^= least_significant_square_bb(bb);
            if ((swap = PawnValueMg - swap) < res)
                break;

            attackers |= attacks_bb<BISHOP>(to, occupied) & pieces(BISHOP, QUEEN);
        }

        else if ((bb = stmAttackers & pieces(KNIGHT)))
        {
            occupied ^= least_significant_square_bb(bb);
            if ((swap = KnightValueMg - swap) < res)
                break;
        }

        else if ((bb = stmAttackers & pieces(BISHOP)))
        {
            occupied ^= least_significant_square_bb(bb);
            if ((swap = BishopValueMg - swap) < res)
                break;

            attackers |= attacks_bb<BISHOP>(to, occupied) & pieces(BISHOP, QUEEN);
        }

        else if ((bb = stmAttackers & pieces(ROOK)))
        {
            occupied ^= least_significant_square_bb(bb);
            if ((swap = RookValueMg - swap) < res)
                break;

            attackers |= attacks_bb<ROOK>(to, occupied) & pieces(ROOK, QUEEN);
        }

        else if ((bb = stmAttackers & pieces(QUEEN)))
        {
            occupied ^= least_significant_square_bb(bb);
            if ((swap = QueenValueMg - swap) < res)
                break;

            attackers |= (attacks_bb<BISHOP>(to, occupied) & pieces(BISHOP, QUEEN))
                       | (attacks_bb<ROOK>(to, occupied) & pieces(ROOK, QUEEN));
        }

        // fairy pieces
        // pick next piece without considering value
        else if ((bb = stmAttackers & ~pieces(KING)))
        {
            if ((swap = PieceValue[MG][piece_on(lsb(bb))] - swap) < res)
                break;

            occupied ^= lsb(bb);
        }

        else  // KING
              // If we "capture" with the king but opponent still has attackers,
              // reverse the result.
            return (attackers & ~pieces(stm)) ? res ^ 1 : res;
    }

    return bool(res);
}

bool Position::see_ge(Move m, Value threshold) const {
    Bitboard occupied;
    return see_ge(m, occupied, threshold);
}

/// Position::check_optional_game_end() tests whether the position may end the game by
/// 50-move rule, by repetition, or a variant rule that allows a player to claim a game result.
/// Rules added here have to be considered in Position::is_optional_game_end().

bool Position::check_optional_game_end(Value& result, int ply, int countStarted) const {

    // n-move rule
    if (n_move_rule() && st->rule50 > (2 * n_move_rule() - 1)
        && (!checkers() || MoveList<LEGAL>(*this).size()))
    {
        int offset = 0;
        if (var->chasingRule == AXF_CHASING && st->pliesFromNull >= 20)
        {
            int        end       = std::min(st->rule50, st->pliesFromNull);
            StateInfo* stp       = st;
            int        checkThem = bool(stp->checkersBB);
            int        checkUs   = bool(stp->previous->checkersBB);
            for (int i = 2; i < end; i += 2)
            {
                stp = stp->previous->previous;
                checkThem += bool(stp->checkersBB);
                checkUs += bool(stp->previous->checkersBB);
            }
            offset = 2 * std::max(std::max(checkThem, checkUs) - 10, 0)
                   + 20 * (CurrentProtocol == UCCI || CurrentProtocol == UCI_CYCLONE);
        }
        if (st->rule50 - offset > (2 * n_move_rule() - 1))
        {
            result = var->materialCounting ? convert_mate_value(material_counting_result(), ply)
                                           : VALUE_DRAW;
            return true;
        }
    }

    // n-fold repetition
    // Without a previous occurrence of the current position (see st->repetition)
    // only the Janggi move repetition rule can end the game.
    if (n_fold_rule() && (st->repetition || var->moveRepetitionIllegal))
    {
        int end = captures_to_hand() ? st->pliesFromNull : std::min(st->rule50, st->pliesFromNull);

        if (end >= 4)
        {
            StateInfo* stp     = st->previous->previous;
            int        cnt     = 0;
            bool perpetualThem = var->perpetualCheckIllegal && st->checkersBB && stp->checkersBB;
            bool perpetualUs =
              var->perpetualCheckIllegal && st->previous->checkersBB && stp->previous->checkersBB;
            Bitboard chaseThem = undo_move_board(st->chased, st->previous->move) & stp->chased;
            Bitboard chaseUs =
              undo_move_board(st->previous->chased, stp->move) & stp->previous->chased;
            int moveRepetition = var->moveRepetitionIllegal && type_of(st->move) == NORMAL
                                  && !st->previous->checkersBB && !stp->previous->checkersBB
                                  && (board_bb(~side_to_move(), type_of(piece_on(to_sq(st->move))))
                                      & board_bb(side_to_move(), KING))
                                 ? (stp->move == reverse_move(st->move) ? 2
                                    : is_pass(stp->move)                ? 1
                                                                        : 0)
                                 : 0;

            for (int i = 4; i <= end; i += 2)
            {
                // Janggi repetition rule
                if (moveRepetition > 0)
                {
                    if (i + 1 <= end && stp->previous->previous->previous->checkersBB)
                        moveRepetition = 0;
                    else if (moveRepetition < 4)
                    {
                        if (stp->previous->previous->move
                            == reverse_move((moveRepetition == 1 ? st : stp)->move))
                            moveRepetition++;
                        else
                            moveRepetition = 0;
                    }
                    else
                    {
                        assert(moveRepetition == 4);
                        if (!stp->previous->previous->capturedPiece
                            && stp->previous->previous->move.is_ok()
                            && from_sq(stp->move) == to_sq(stp->previous->previous->move))
                        {
                            result = VALUE_MATE;
                            return true;
                        }
                        else
                            moveRepetition = 0;
                    }
                }
                // Chased pieces are empty when there is no previous move
                if (i != st->pliesFromNull)
                    chaseThem = undo_move_board(chaseThem, stp->previous->move)
                              & stp->previous->previous->chased;
                stp = stp->previous->previous;
                perpetualThem &= bool(stp->checkersBB);

                // Return a draw score if a position repeats once earlier but strictly
                // after the root, or repeats twice before or at the root.
                if (stp->key == st->key
                    && ++cnt + 1 >= (ply > i && !moveRepetition && !chaseUs && !chaseThem
                                         && !perpetualUs && !perpetualThem
                                       ? 2
                                       : n_fold_rule()))
                {
                    result = convert_mate_value(
                      (perpetualThem || perpetualUs)                   ? (!perpetualUs     ? VALUE_MATE
                                                                          : !perpetualThem ? -VALUE_MATE
                                                                                           : VALUE_DRAW)
                      : (chaseThem || chaseUs)                         ? (!chaseUs     ? VALUE_MATE
                                                                          : !chaseThem ? -VALUE_MATE
                                                                                       : VALUE_DRAW)
                      : var->nFoldValueAbsolute && sideToMove == BLACK ? -var->nFoldValue
                                                                       : var->nFoldValue,
                      ply);
                    if (result == VALUE_DRAW && var->materialCounting)
                        result = convert_mate_value(material_counting_result(), ply);
                    return true;
                }

                if (i + 1 <= end)
                {
                    perpetualUs &= bool(stp->previous->checkersBB);
                    chaseUs = undo_move_board(chaseUs, stp->move) & stp->previous->chased;
                }
            }
        }
    }

    // counting rules
    if (counting_rule() && st->countingLimit
        && counting_ply(countStarted) > counting_limit(countStarted)
        && (!checkers() || MoveList<LEGAL>(*this).size()))
    {
        result = VALUE_DRAW;
        return true;
    }

    // sittuyin stalemate due to optional promotion (3.9 c.7)
    if (sittuyin_promotion() && count<ALL_PIECES>(sideToMove) == 2 && count<PAWN>(sideToMove) == 1
        && !checkers())
    {
        bool promotionsOnly = true;
        for (const auto& m : MoveList<LEGAL>(*this))
            if (type_of(m) != PROMOTION)
            {
                promotionsOnly = false;
                break;
            }
        if (promotionsOnly)
        {
            result = VALUE_DRAW;
            return true;
        }
    }

    return false;
}

/// Position::check_immediate_game_end() tests whether the position ends the game
/// immediately by a variant rule, i.e., there are no more legal moves.
/// It does not detect stalemates. Rules added here have to be considered in
/// Variant::immediateGameEnd, since the function is skipped if that is not set.

bool Position::check_immediate_game_end(Value& result, int ply) const {

    // Extinction
    // Extinction does not apply for pseudo-royal pieces, because they can not be captured
    if (extinction_value() != VALUE_NONE && (!var->extinctionPseudoRoyal || blast_on_capture()))
    {
        for (Color c : {~sideToMove, sideToMove})
            for (PieceSet ps = extinction_piece_types(); ps;)
            {
                PieceType pt = pop_lsb(ps);
                if (count_with_hand(c, pt) <= var->extinctionPieceCount
                    && count_with_hand(~c, pt) >= var->extinctionOpponentPieceCount
                                                    + (extinction_claim() && c == sideToMove))
                {
                    result = c == sideToMove ? extinction_value(ply) : -extinction_value(ply);
                    return true;
                }
            }
    }
    // Skip the remaining checks if extinction is the only rule, e.g., in atomic or antichess
    if (!var->nonExtinctionEnd && !tsumeMode)
        return false;

    // capture the flag
    // A flag win by the side to move is only possible if flagMove or flagPieceSafe are enabled
    // and they already reached the flag region the move before.
    // In the case both colors reached it, it is a draw for flagPieceSafe or if white's king was first (special case for racing kings).
    if ((flag_move() || var->flagPieceSafe) && flag_reached(sideToMove))
    {
        result = ((flag_move() && sideToMove == WHITE && flag_piece(~sideToMove) == KING)
                  || (var->flagPieceSafe && !flag_move()))
                  && flag_reached(~sideToMove)
                 ? VALUE_DRAW
                 : mate_in(ply);
        return true;
    }
    // A direct flag win is possible if the opponent does not get an extra flag move
    // or we can detect early for kings that they won't be able to reach the flag region
    // Note: This condition has to be after the above, since both might be true e.g. in racing kings.
    if ((!flag_move() || var->flagPieceSafe
         || flag_piece(sideToMove) == KING)  // we can do early win detection only for the king
        && flag_reached(~sideToMove))
    {
        bool gameEnd = true;
        // Check whether king can move to CTF zone (racing kings) to draw
        if (flag_move() && flag_piece(sideToMove) == KING && sideToMove == BLACK && !checkers()
            && count<KING>(sideToMove)
            && (flag_region(sideToMove) & attacks_from(sideToMove, KING, square<KING>(sideToMove))))
        {
            assert(flag_piece(sideToMove) == KING);
            for (const auto& m : MoveList<NON_EVASIONS>(*this))
                if (type_of(moved_piece(m)) == KING && (flag_region(sideToMove) & to_sq(m))
                    && legal(m))
                {
                    gameEnd = false;
                    break;
                }
        }
        if (gameEnd)
        {
            result = mated_in(ply);
            return true;
        }
    }

    // Castle chess
    if (var->castlingWins)
    {
        if (st->pliesFromNull > 0 && type_of(st->move) == CASTLING)
        {
            // check for victory first, because castling also removes castling rights.
            CastlingRights justCastled =
              ~sideToMove & ((from_sq(st->move) < to_sq(st->move)) ? KING_SIDE : QUEEN_SIDE);
            if (var->castlingWins & justCastled)
            {
                result = mated_in(ply);
                return true;
            }
        }
        // We check the opponent side first, because a rook capturing a rook could remove both sides castling rights,
        // which should likely be seen as losing, analogous to extinction rules.
        for (Color c : {~sideToMove, sideToMove})
            if ((c & var->castlingWins) && !(c & var->castlingWins & st->castlingRights))
            {
                // player permanently losing castling rights. either through moving a castling piece,
                // or having their rook captured.
                result = c == sideToMove ? mated_in(ply) : mate_in(ply);
                return true;
            }
    }

    // nCheck
    if (check_counting() && checks_remaining(~sideToMove) == 0)
    {
        result = mated_in(ply);
        return true;
    }

    //Calculate eligible pieces for connection once.
    Bitboard connectPieces = 0;
    for (PieceSet ps = connect_piece_types(); ps;)
    {
        PieceType pt = pop_lsb(ps);
        connectPieces |= pieces(pt);
    };
    connectPieces &= pieces(~sideToMove);

    // Connect-n
    if (connect_n() > 0)
    {
        Bitboard b;

        for (Direction d : var->connectDirections)
        {
            b = connectPieces;
            for (int i = 1; i < connect_n() && b; i++)
                b &= shift(d, b);
            if (b)
            {
                result = convert_mate_value(-var->connectValue, ply);
                return true;
            }
        }
    }

    if ((var->connectRegion1[~sideToMove] & connectPieces)
        && (var->connectRegion2[~sideToMove] & connectPieces))
    {
        Bitboard target  = var->connectRegion2[~sideToMove];
        Bitboard current = var->connectRegion1[~sideToMove] & connectPieces;

        while (true)
        {
            Bitboard newBitboard = 0;
            for (Direction d : var->connectDirections)
            {
                newBitboard |=
                  shift(d, current | newBitboard)
                  & connectPieces;  // the "| newBitboard" here probably saves a few loops
            }

            if (newBitboard & target)
            {
                // A connection has been made
                result = convert_mate_value(-var->connectValue, ply);
                return true;
            }

            if (!(newBitboard & ~current))
            {
                // The expansion got stuck; no further squares to explore
                break;
            }

            current |= newBitboard;
        }
    }

    if (connect_nxn())
    {
        Bitboard connectors = connectPieces;
        for (int i = 1; i < connect_nxn() && connectors; i++)
            connectors &=
              shift<SOUTH>(connectors) & shift<EAST>(connectors) & shift<SOUTH_EAST>(connectors);
        if (connectors)
        {
            result = convert_mate_value(-var->connectValue, ply);
            return true;
        }
    }

    // Collinear-n
    if (collinear_n() > 0)
    {
        Bitboard allPieces = connectPieces;
        for (Direction d : var->connectDirections)
        {
            Bitboard b = allPieces;
            while (b)
            {
                Square s = pop_lsb(b);

                int total_count = 1;  // Start with the current piece

                // Check in both directions
                for (int sign : {-1, 1})
                {
                    Bitboard shifted = shift(sign * d, square_bb(s));
                    while (shifted)
                    {
                        if (shifted & b)
                        {
                            total_count++;
                            b &= ~shifted;  // Remove this piece from further consideration
                        }
                        shifted = shift(sign * d, shifted);
                    }
                }

                if (total_count >= collinear_n())
                {
                    result = convert_mate_value(-var->connectValue, ply);
                    return true;
                }
            }
        }
    }

    // Check for bikjang rule (Janggi), double passing, or board running full
    if ((st->pliesFromNull > 0
         && ((st->bikjang && st->previous->bikjang)
             || ((st->pass && st->previous->pass) && !var->wallOrMove)))
        || (var->adjudicateFullBoard && !(~pieces() & board_bb())))
    {
        result =
          var->materialCounting ? convert_mate_value(material_counting_result(), ply) : VALUE_DRAW;
        return true;
    }

    // Tsume mode: Assume that side with king wins when not in check
    if (tsumeMode && !count<KING>(~sideToMove) && count<KING>(sideToMove) && !checkers())
    {
        result = mate_in(ply);
        return true;
    }

    // Failing to checkmate with virtual pieces is a loss
    if (two_boards() && !checkers())
    {
        int virtualCount = 0;
        for (PieceSet ps = piece_types(); ps;)
            virtualCount += std::max(-count_in_hand(~sideToMove, pop_lsb(ps)), 0);

        if (virtualCount > 0)
        {
            result = mate_in(ply);
            return true;
        }
    }

    return false;
}

// Position::chased() tests whether the last move was a chase.

Bitboard Position::chased() const {
    Bitboard b = 0;
    if (!st->move.is_ok())
        return b;

    Bitboard pins = blockers_for_king(sideToMove);
    if (var->flyingGeneral)
    {
        Bitboard kingFilePieces = file_bb(file_of(square<KING>(~sideToMove))) & pieces(sideToMove);
        if ((kingFilePieces & pieces(sideToMove, KING))
            && !more_than_one(kingFilePieces & ~pieces(KING)))
            pins |= kingFilePieces & ~pieces(KING);
    }
    auto addChased = [&](Square attackerSq, PieceType attackerType, Bitboard attacks) {
        if (attacks & ~b)
        {
            // Exclude attacks on unpromoted soldiers and checks
            attacks &= ~(pieces(sideToMove, KING, SOLDIER) ^ promoted_soldiers(sideToMove));
            // Attacks against stronger pieces
            if (attackerType == HORSE || attackerType == CANNON)
                b |= attacks & pieces(sideToMove, ROOK);
            if (attackerType == ELEPHANT || attackerType == FERS)
                b |= attacks & pieces(sideToMove, ROOK, CANNON, HORSE);
            // Exclude mutual/symmetric attacks
            // Exceptions:
            // - asymmetric pieces ("impaired horse")
            // - pins
            if (attackerType == HORSE && (PseudoAttacks[WHITE][FERS][attackerSq] & pieces()))
            {
                Bitboard horses = attacks & pieces(sideToMove, attackerType);
                while (horses)
                {
                    Square s = pop_lsb(horses);
                    if (attacks_bb(sideToMove, attackerType, s, pieces()) & attackerSq)
                        attacks ^= s;
                }
            }
            else
                attacks &= ~pieces(sideToMove, attackerType) | pins;
            // Attacks against potentially unprotected pieces
            while (attacks)
            {
                Square   s     = pop_lsb(attacks);
                Bitboard roots = attackers_to(s, pieces() ^ attackerSq, sideToMove) & ~pins;
                if (!roots
                    || (var->flyingGeneral && roots == pieces(sideToMove, KING)
                        && (attacks_bb(sideToMove, ROOK, square<KING>(~sideToMove),
                                       pieces() ^ attackerSq)
                            & s)))
                    b |= s;
            }
        }
    };

    // Direct attacks
    // Drops have no origin square, so all their attacks are new and there are no
    // discovered attacks from a vacated square.
    bool      drop       = type_of(st->move) == DROP;
    Square    from       = from_sq(st->move);
    Square    to         = to_sq(st->move);
    PieceType movedPiece = type_of(piece_on(to));
    if (movedPiece != KING && movedPiece != SOLDIER)
    {
        Bitboard directAttacks = attacks_from(~sideToMove, movedPiece, to) & pieces(sideToMove);
        // Only new attacks count. This avoids expensive comparison of previous and new attacks.
        if (!drop && (movedPiece == ROOK || movedPiece == CANNON))
            directAttacks &= ~line_bb(from, to);
        addChased(to, movedPiece, directAttacks);
    }

    // Discovered attacks
    Bitboard discoveryCandidates = PseudoAttacks[WHITE][ROOK][to] & pieces(~sideToMove, CANNON);
    if (!drop)
        discoveryCandidates |=
          (PseudoAttacks[WHITE][WAZIR][from] & pieces(~sideToMove, HORSE))
          | (PseudoAttacks[WHITE][FERS][from] & pieces(~sideToMove, ELEPHANT))
          | (PseudoAttacks[WHITE][ROOK][from] & pieces(~sideToMove, CANNON, ROOK));
    Bitboard previousOccupied = captured_piece() ? pieces() : pieces() ^ to;
    if (!drop)
        previousOccupied ^= from;
    while (discoveryCandidates)
    {
        Square    s              = pop_lsb(discoveryCandidates);
        PieceType discoveryPiece = type_of(piece_on(s));
        Bitboard  discoveries    = pieces(sideToMove)
                             & attacks_bb(~sideToMove, discoveryPiece, s, pieces())
                             & ~attacks_bb(~sideToMove, discoveryPiece, s, previousOccupied);
        addChased(s, discoveryPiece, discoveries);
    }

    // Changes in real roots and discovered checks
    if (st->pliesFromNull > 0)
    {
        // Fake roots
        Bitboard newPins = st->blockersForKing[sideToMove]
                         & ~st->previous->blockersForKing[sideToMove] & pieces(sideToMove);
        while (newPins)
        {
            Square    s           = pop_lsb(newPins);
            PieceType pinnedPiece = type_of(piece_on(s));
            Bitboard  fakeRooted =
              pieces(sideToMove)
              & ~(pieces(sideToMove, KING, SOLDIER) ^ promoted_soldiers(sideToMove))
              & attacks_bb(sideToMove, pinnedPiece, s, pieces());
            while (fakeRooted)
            {
                Square s2 = pop_lsb(fakeRooted);
                if (attackers_to(s2, ~sideToMove) & ~blockers_for_king(~sideToMove))
                    b |= s2;
            }
        }
        // Discovered checks
        Bitboard newDiscoverers = st->blockersForKing[sideToMove]
                                & ~st->previous->blockersForKing[sideToMove] & pieces(~sideToMove);
        while (newDiscoverers)
        {
            Square    s              = pop_lsb(newDiscoverers);
            PieceType discoveryPiece = type_of(piece_on(s));
            Bitboard  discoveryAttacks =
              attacks_from(~sideToMove, discoveryPiece, s) & pieces(sideToMove);
            // Include all captures except where the king can pseudo-legally recapture
            b |= discoveryAttacks & ~attacks_from(sideToMove, KING, square<KING>(sideToMove));
            // Include captures where king can not legally recapture
            discoveryAttacks &= attacks_from(sideToMove, KING, square<KING>(sideToMove));
            while (discoveryAttacks)
            {
                Square s2 = pop_lsb(discoveryAttacks);
                if (attackers_to(s2, pieces() ^ s ^ square<KING>(sideToMove), ~sideToMove)
                    & ~square_bb(s))
                    b |= s2;
            }
        }
    }

    return b;
}

// Tests whether there has been at least one repetition
// of positions since the last capture or pawn move.
bool Position::has_repeated() const {

    StateInfo* stc = st;
    int end = captures_to_hand() ? st->pliesFromNull : std::min(st->rule50, st->pliesFromNull);
    while (end-- >= 4)
    {
        if (stc->repetition)
            return true;

        stc = stc->previous;
    }
    return false;
}


// Tests if the position has a move which draws by repetition.
// This function accurately matches the outcome of is_draw() over all legal moves.
// Tests whether the position has been repeated during the search
bool Position::is_repetition(int ply) const { return st->repetition && st->repetition < ply; }


bool Position::upcoming_repetition(int ply) const {

    int j;

    int end = captures_to_hand() ? st->pliesFromNull : std::min(st->rule50, st->pliesFromNull);

    if (end < 3 || var->nFoldValue != VALUE_DRAW || var->perpetualCheckIllegal
        || var->materialCounting || var->moveRepetitionIllegal || walling_rule() == DUCK)
        return false;

    Key        originalKey = st->key;
    StateInfo* stp         = st->previous;
    Key        other       = originalKey ^ stp->key ^ Zobrist::side;

    for (int i = 3; i <= end; i += 2)
    {
        stp = stp->previous;
        other ^= stp->key ^ stp->previous->key ^ Zobrist::side;
        stp = stp->previous;

        if (other != 0)
            continue;

        Key moveKey = originalKey ^ stp->key;
        if ((j = H1(moveKey), cuckoo[j] == moveKey) || (j = H2(moveKey), cuckoo[j] == moveKey))
        {
            Move   move = cuckooMove[j];
            Square s1   = move.from_sq();
            Square s2   = move.to_sq();

            if (!((between_bb(s1, s2) ^ s2) & pieces()))
            {
                if (ply > i)
                    return true;

                // For nodes before or at the root, check that the move is a
                // repetition rather than a move to the current position.
                if (stp->repetition)
                    return true;
            }
        }
    }
    return false;
}


/// Position::count_limit() returns the counting limit in full moves.

int Position::count_limit(Color sideToCount) const {

    assert(counting_rule());

    switch (counting_rule())
    {
    case MAKRUK_COUNTING :
        // No counting for side to move
        if (count<PAWN>() || count<ALL_PIECES>(~sideToCount) == 1)
            return 0;
        // Board's honor rule
        if (count<ALL_PIECES>(sideToCount) > 1)
            return 64;
        // Pieces' honor rule
        if (count<ROOK>(~sideToCount) > 1)
            return 8;
        if (count<ROOK>(~sideToCount) == 1)
            return 16;
        if (count<KHON>(~sideToCount) > 1)
            return 22;
        if (count<KNIGHT>(~sideToCount) > 1)
            return 32;
        if (count<KHON>(~sideToCount) == 1)
            return 44;

        return 64;

    case CAMBODIAN_COUNTING :
        // No counting for side to move
        if (count<ALL_PIECES>(sideToCount) > 3 || count<ALL_PIECES>(~sideToCount) == 1)
            return 0;
        // Board's honor rule
        if (count<ALL_PIECES>(sideToCount) > 1)
            return 63;
        // Pieces' honor rule
        if (count<PAWN>())
            return 0;
        if (count<ROOK>(~sideToCount) > 1)
            return 7;
        if (count<ROOK>(~sideToCount) == 1)
            return 15;
        if (count<KHON>(~sideToCount) > 1)
            return 21;
        if (count<KNIGHT>(~sideToCount) > 1)
            return 31;
        if (count<KHON>(~sideToCount) == 1)
            return 43;

        return 63;

    case ASEAN_COUNTING :
        if (count<PAWN>() || count<ALL_PIECES>(sideToCount) > 1)
            return 0;
        if (count<ROOK>(~sideToCount))
            return 16;
        if (count<KHON>(~sideToCount))
            return 44;
        if (count<KNIGHT>(~sideToCount))
            return 64;

        return 0;

    default :
        assert(false);
        return 0;
    }
}


/// Position::flip() flips position with the white and black sides reversed. This
/// is only useful for debugging e.g. for finding evaluation symmetry bugs.

void Position::flip() {

    string            f, token;
    std::stringstream ss(fen());

    for (Rank r = max_rank(); r >= RANK_1; --r)  // Piece placement
    {
        std::getline(ss, token, r > RANK_1 ? '/' : ' ');
        size_t bracketPos = token.find('[');
        if (bracketPos != string::npos)
        {
            f.insert(0, token.substr(0, bracketPos) + (f.empty() ? "" : "/"));
            f += token.substr(bracketPos);
        }
        else
            f.insert(0, token + (f.empty() ? "" : "/"));
    }
    f += " ";

    ss >> token;                        // Active color
    f += (token == "w" ? "B " : "W ");  // Will be lowercased later

    ss >> token;  // Castling availability
    f += token + " ";

    std::transform(f.begin(), f.end(), f.begin(),
                   [](unsigned char c) { return char(islower(c) ? toupper(c) : tolower(c)); });

    ss >> token;  // En passant square
    f += (token == "-" ? token : token.replace(1, 1, token[1] == '3' ? "6" : "3"));

    std::getline(ss, token);  // Half and full moves
    f += token;

    set(variant(), f, is_chess960(), st, this_thread());

    assert(pos_is_ok());
}


// Performs some consistency checks for the position object
// and raise an assert if something wrong is detected.
// This is meant to be helpful when debugging.
bool Position::pos_is_ok() const {

    constexpr bool Fast = true;  // Quick (default) or full check?

    if ((sideToMove != WHITE && sideToMove != BLACK)
        || (count<KING>(WHITE) && piece_on(square<KING>(WHITE)) != make_piece(WHITE, KING))
        || (count<KING>(BLACK) && piece_on(square<KING>(BLACK)) != make_piece(BLACK, KING))
        || (ep_squares() & ~(var->enPassantRegion[WHITE] | var->enPassantRegion[BLACK])))
        assert(0 && "pos_is_ok: Default");

    if (Fast)
        return true;

    if (pieceCount[make_piece(~sideToMove, KING)]
        && (attackers_to(square<KING>(~sideToMove)) & pieces(sideToMove)))
        assert(0 && "pos_is_ok: Kings");

    if (pieceCount[make_piece(WHITE, PAWN)] > 64 || pieceCount[make_piece(BLACK, PAWN)] > 64)
        assert(0 && "pos_is_ok: Pawns");

    if ((pieces(WHITE) & pieces(BLACK)) || (pieces(WHITE) | pieces(BLACK)) != pieces()
        || popcount(pieces(WHITE)) > 64 || popcount(pieces(BLACK)) > 64)
        assert(0 && "pos_is_ok: Bitboards");

    for (PieceType p1 = PAWN; p1 <= KING; ++p1)
        for (PieceType p2 = PAWN; p2 <= KING; ++p2)
            if (p1 != p2 && (pieces(p1) & pieces(p2)))
                assert(0 && "pos_is_ok: Bitboards");


    for (Color c : {WHITE, BLACK})
        for (PieceType pt = PAWN; pt <= KING; ++pt)
        {
            Piece pc = make_piece(c, pt);
            if (pieceCount[pc] != popcount(pieces(c, pt))
                || pieceCount[pc] != std::count(board, board + SQUARE_NB, pc))
                assert(0 && "pos_is_ok: Pieces");
        }

    for (Color c : {WHITE, BLACK})
        for (CastlingRights cr : {c & KING_SIDE, c & QUEEN_SIDE})
        {
            if (!can_castle(cr))
                continue;

            if (!(castling_rook_pieces(c) & type_of(piece_on(castlingRookSquare[cr])))
                || castlingRightsMask[castlingRookSquare[cr]] != cr
                || (count<KING>(c) && (castlingRightsMask[square<KING>(c)] & cr) != cr))
                assert(0 && "pos_is_ok: Castling");
        }

    return true;
}

}  // namespace Stockfish
