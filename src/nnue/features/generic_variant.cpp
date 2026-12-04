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

#include "generic_variant.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <istream>
#include <ostream>
#include <sstream>

#include "../../bitboard.h"
#include "../../position.h"

namespace Stockfish::Eval::NNUE::Features {

namespace {

constexpr std::uint32_t SchemaMagic   = 0x534E5647u;  // "GVNS"
constexpr std::uint32_t SchemaVersion = 1;
constexpr int           MaxChecks     = 16;

// Thresholds of the plies left until a counting rule ends the game
constexpr int CountingSteps[] = {1, 2, 4, 8, 16, 32, 64};
constexpr int CountingSize    = 1 + int(std::size(CountingSteps));

inline bool counting_active(const NnueState& s, int i) {
    return s.countingRemaining >= 0 && (i == 0 || s.countingRemaining <= CountingSteps[i - 1]);
}

const char* block_name(std::uint32_t t) {
    switch (t)
    {
    case GVN_PIECES :
        return "pieces";
    case GVN_WALLS :
        return "walls";
    case GVN_CHECKS :
        return "checks";
    case GVN_CASTLING :
        return "castling";
    case GVN_GATES :
        return "gates";
    case GVN_PROMOTED :
        return "promoted";
    case GVN_COLOR :
        return "color";
    case GVN_COUNTING :
        return "counting";
    default :
        return "unknown";
    }
}

// The fields of the start position FEN after the board
std::vector<std::string> fen_fields(const Variant* v) {
    std::istringstream       ss(v->startFen);
    std::vector<std::string> fields;
    for (std::string token; ss >> token;)
        fields.push_back(token);
    return fields;
}

// Number of checks needed to win in the start position
int start_checks(const Variant* v) {
    for (const std::string& f : fen_fields(v))
    {
        auto plus = f.find('+');
        if (plus != std::string::npos && plus > 0 && std::isdigit(f[0]))
            return std::max(std::atoi(f.c_str()), std::atoi(f.c_str() + plus + 1));
    }
    return 3;
}

bool start_castling(const Variant* v) {
    std::vector<std::string> fields = fen_fields(v);
    return v->castling && fields.size() > 2 && fields[2] != "-";
}

// The squares of the board of a FEN as tokens per rank (empty string for empty squares)
std::vector<std::vector<std::string>> board_tokens(const std::string& board) {
    std::vector<std::vector<std::string>> ranks(1);
    for (std::size_t i = 0; i < board.size() && board[i] != '[' && board[i] != ' '; ++i)
    {
        char c = board[i];
        if (c == '/')
            ranks.emplace_back();
        else if (std::isdigit(c))
        {
            int n = 0;
            while (i < board.size() && std::isdigit(board[i]))
                n = 10 * n + (board[i++] - '0');
            --i;
            ranks.back().insert(ranks.back().end(), n, std::string());
        }
        else if (c == '+' && i + 1 < board.size())
            ranks.back().push_back(std::string(1, c) + board[++i]);
        else if (c == '~' && !ranks.back().empty())
            ranks.back().back() += c;
        else
            ranks.back().push_back(std::string(1, c));
    }
    return ranks;
}

std::string swap_case(std::string str) {
    for (char& c : str)
        c = std::islower(c) ? char(std::toupper(c)) : char(std::tolower(c));
    return str;
}

std::string sorted_pockets(const std::string& board, bool swapCase) {
    auto        b = board.find('[');
    std::string pockets =
      b == std::string::npos ? std::string() : board.substr(b, board.find(']', b) - b);
    if (swapCase)
        pockets = swap_case(pockets);
    std::sort(pockets.begin(), pockets.end());
    return pockets;
}

// Whether the start position is the same after transforming the board
// for the other side (see orient()) and swapping the colors
bool symmetric_board(const std::string& board, int flip) {
    auto ranks       = board_tokens(board);
    auto transformed = ranks;
    if (flip == 1 || flip == 2)
        std::reverse(transformed.begin(), transformed.end());
    for (auto& rank : transformed)
    {
        if (flip == 2 || flip == 3)
            std::reverse(rank.begin(), rank.end());
        for (auto& token : rank)
            token = swap_case(token);
    }
    return ranks == transformed && sorted_pockets(board, false) == sorted_pockets(board, true);
}

inline Square transform(Square s, int flip, Rank maxRank, File maxFile) {
    if (flip == 1 || flip == 2)
        s = flip_rank(s, maxRank);
    if (flip == 2 || flip == 3)
        s = flip_file(s, maxFile);
    return s;
}

Bitboard transform(Bitboard b, int flip, Rank maxRank, File maxFile) {
    Bitboard r = 0;
    while (b)
        r |= make_bitboard(transform(pop_lsb(b), flip, maxRank, maxFile));
    return r;
}

// Whether the rules treat both colors alike for the given orientation
bool symmetric_rules(const Variant* v, int flip) {
    Bitboard board = 0;
    for (Rank r = RANK_1; r <= v->maxRank; ++r)
        for (File f = FILE_A; f <= v->maxFile; ++f)
            board |= make_bitboard(make_square(f, r));
    auto mirrored = [&](Bitboard w, Bitboard b) {
        return (w & board) == transform(b & board, flip, v->maxRank, v->maxFile);
    };
    const bool promotions =
      ((v->promotionPawnTypes[WHITE] | v->promotionPawnTypes[BLACK]) & v->pieceTypes)
      && (v->promotionPieceTypes[WHITE] | v->promotionPieceTypes[BLACK]);
    if ((promotions && !mirrored(v->promotionRegion[WHITE], v->promotionRegion[BLACK]))
        || !mirrored(v->flagRegion[WHITE], v->flagRegion[BLACK])
        || v->flagPiece[WHITE] != v->flagPiece[BLACK] || v->pass[WHITE] != v->pass[BLACK]
        || v->passOnStalemate[WHITE] != v->passOnStalemate[BLACK]
        || v->promotionPieceTypes[WHITE] != v->promotionPieceTypes[BLACK]
        || v->promotionPawnTypes[WHITE] != v->promotionPawnTypes[BLACK]
        || v->castlingKingPiece[WHITE] != v->castlingKingPiece[BLACK]
        || v->nMoveRuleTypes[WHITE] != v->nMoveRuleTypes[BLACK])
        return false;
    // Castling moves the king to the same files for both sides, which
    // is symmetric for a horizontally flipped board only if the files are
    if (v->castling && (flip == 2 || flip == 3)
        && v->castlingKingsideFile + v->castlingQueensideFile != v->maxFile)
        return false;
    for (PieceSet ps = v->pieceTypes; ps;)
    {
        PieceType pt = pop_lsb(ps);
        if (!mirrored(v->mobilityRegion[WHITE][pt], v->mobilityRegion[BLACK][pt]))
            return false;
    }
    return true;
}

// Orient a square according to perspective and map it to the numbering on the variant board
inline int orient(const GvnLayout& l, Color perspective, Square s) {
    if (s == SQ_NONE)
        return 0;
    if (perspective == BLACK)
        s = transform(s, l.options.flip, l.variant->maxRank, l.variant->maxFile);
    return int(s) - int(rank_of(s)) * (FILE_MAX - l.variant->maxFile);
}

// Offset of the features of a perspective
inline int base(const GvnLayout& l, Color perspective) {
    return l.options.symmetry == GVN_SPLIT && perspective == BLACK ? l.halfDimensions : 0;
}

inline IndexType
piece_index(const GvnLayout& l, Color perspective, Square s, Piece pc, int orientedKsq) {
    return IndexType(base(l, perspective) + l.offset[GVN_PIECES] + orient(l, perspective, s)
                     + l.pieces->pieceSquareIndex[perspective][pc]
                     + l.pieces->kingSquareIndex[orientedKsq]);
}

inline IndexType
hand_index(const GvnLayout& l, Color perspective, int handCount, Piece pc, int orientedKsq) {
    return IndexType(base(l, perspective) + l.offset[GVN_PIECES] + handCount
                     + l.pieces->pieceHandIndex[perspective][pc]
                     + l.pieces->kingSquareIndex[orientedKsq]);
}

// Features of a set of squares in a plane of a block
inline void append_squares(
  const GvnLayout& l, Color perspective, int offset, Bitboard b, FeatureIndexList& list) {
    while (b)
        list.push_back(IndexType(offset + orient(l, perspective, pop_lsb(b))));
}

// Whether the thermometer feature k (0-based) of a remaining check count is active
inline bool check_active(int remaining, int k) { return remaining <= k + 1; }

// Features of the game state besides the pieces. A state that is not valid has none.
void append_state_changes(const GvnLayout&  l,
                          Color             p,
                          const NnueState&  before,
                          const NnueState&  after,
                          FeatureIndexList& removed,
                          FeatureIndexList& added) {
    const int  b  = base(l, p);
    const int  S  = l.squares;
    const bool vb = before.valid, va = after.valid;

    auto squares = [&](int offset, Bitboard bb, Bitboard ba) {
        append_squares(l, p, b + offset, bb & ~ba, removed);
        append_squares(l, p, b + offset, ba & ~bb, added);
    };

    if (l.has(GVN_WALLS))
        squares(l.offset[GVN_WALLS], vb ? before.walls : 0, va ? after.walls : 0);

    if (l.has(GVN_GATES))
        for (Color c : {p, ~p})
            squares(l.offset[GVN_GATES] + (c != p) * S, vb ? before.gates[c] : 0,
                    va ? after.gates[c] : 0);

    if (l.has(GVN_PROMOTED))
        for (Color c : {p, ~p})
            squares(l.offset[GVN_PROMOTED] + (c != p) * S, vb ? before.promoted[c] : 0,
                    va ? after.promoted[c] : 0);

    if (l.has(GVN_CHECKS))
        for (Color c : {p, ~p})
        {
            int offset = b + l.offset[GVN_CHECKS] + (c != p) * l.checksDepth;
            for (int k = 0; k < l.checksDepth; ++k)
            {
                bool ab = vb && check_active(before.checksRemaining[c], k);
                bool aa = va && check_active(after.checksRemaining[c], k);
                if (ab && !aa)
                    removed.push_back(IndexType(offset + k));
                else if (aa && !ab)
                    added.push_back(IndexType(offset + k));
            }
        }

    if (l.has(GVN_CASTLING))
    {
        // Castling to the right and left on the oriented board, so that the files
        // are swapped for the black perspective if its board is flipped horizontally
        const bool           swap      = p == BLACK && (l.options.flip == 2 || l.options.flip == 3);
        const CastlingRights own       = p == WHITE ? WHITE_CASTLING : BLACK_CASTLING;
        const CastlingRights opp       = p == WHITE ? BLACK_CASTLING : WHITE_CASTLING;
        const CastlingRights right     = swap ? QUEEN_SIDE : KING_SIDE;
        const CastlingRights left      = swap ? KING_SIDE : QUEEN_SIDE;
        const CastlingRights rights[4] = {CastlingRights(own & right), CastlingRights(own & left),
                                          CastlingRights(opp & right), CastlingRights(opp & left)};
        for (int i = 0; i < 4; ++i)
        {
            bool ab = vb && (before.castlingRights & rights[i]);
            bool aa = va && (after.castlingRights & rights[i]);
            if (ab && !aa)
                removed.push_back(IndexType(b + l.offset[GVN_CASTLING] + i));
            else if (aa && !ab)
                added.push_back(IndexType(b + l.offset[GVN_CASTLING] + i));
        }
    }

    if (l.has(GVN_COUNTING))
        for (int i = 0; i < CountingSize; ++i)
        {
            bool ab = vb && counting_active(before, i);
            bool aa = va && counting_active(after, i);
            if (ab && !aa)
                removed.push_back(IndexType(b + l.offset[GVN_COUNTING] + i));
            else if (aa && !ab)
                added.push_back(IndexType(b + l.offset[GVN_COUNTING] + i));
        }

    if (l.has(GVN_COLOR) && p == BLACK && vb != va)
        (va ? added : removed).push_back(IndexType(b + l.offset[GVN_COLOR]));
}

}  // namespace


GvnOptions GvnOptions::automatic(const Variant* v) {
    GvnOptions o;

    // Use the first orientation of the board for the black perspective
    // (flipped ranks, rotation, flipped files) under which the start position
    // and the rules are the same for both sides. If only the position is,
    // tag the perspectives by color, and use separate weights if neither is.
    std::vector<std::string> fields = fen_fields(v);
    std::string              board  = fields.empty() ? std::string() : fields[0];
    o.symmetry                      = GVN_SPLIT;
    o.flip                          = 1;
    for (int flip : {1, 2, 3})
        if (symmetric_board(board, flip))
        {
            if (symmetric_rules(v, flip))
            {
                o.symmetry = GVN_MIRRORED;
                o.flip     = std::uint8_t(flip);
                break;
            }
            if (o.symmetry == GVN_SPLIT)
            {
                o.symmetry = GVN_TAGGED;
                o.flip     = std::uint8_t(flip);
            }
        }

    // Games that fill the board progress by the number of occupied squares
    o.bucket = v->wallingRule == ARROW || v->flipEnclosedPieces || v->connectN
                || (v->pieceDrops && !v->capturesToHand && v->enclosingDrop)
               ? GVN_BUCKET_FILL
               : GVN_BUCKET_MATERIAL;

    o.kingBuckets = 0;
    return o;
}

std::vector<GvnBlock> GvnLayout::supported_blocks(const Variant* v, const GvnOptions& o) {
    std::vector<GvnBlock> blocks;
    const int             S = (v->maxRank + 1) * (v->maxFile + 1);

    const NnueLayout& pieces =
      v->nnueLayouts[o.kingBuckets ? NNUE_LAYOUT_KING : NNUE_LAYOUT_NO_KING];
    if (o.kingBuckets && !pieces.king)
        return blocks;
    blocks.push_back({GVN_PIECES, std::uint32_t(pieces.dimensions)});

    if (v->wallingRule != NO_WALLING || v->petrifyOnCaptureTypes || v->petrifyBlastPieces)
        blocks.push_back({GVN_WALLS, std::uint32_t(S)});

    if (v->checkCounting)
    {
        int depth = std::min(start_checks(v), MaxChecks) - 1;
        if (depth > 0)
            blocks.push_back({GVN_CHECKS, std::uint32_t(2 * depth)});
    }

    if (start_castling(v))
        blocks.push_back({GVN_CASTLING, 4});

    if (v->seirawanGating)
        blocks.push_back({GVN_GATES, std::uint32_t(2 * S)});

    // Pieces are not demoted with drop loop rules, and FENs do not tell promoted pieces
    if (v->capturesToHand && !v->dropLoop)
        blocks.push_back({GVN_PROMOTED, std::uint32_t(2 * S)});

    if (v->countingRule != NO_COUNTING)
        blocks.push_back({GVN_COUNTING, std::uint32_t(CountingSize)});

    if (o.symmetry == GVN_TAGGED)
        blocks.push_back({GVN_COLOR, 1});

    return blocks;
}

std::shared_ptr<const GvnLayout>
GvnLayout::get(const Variant* v, const GvnOptions& o, const std::vector<GvnBlock>& blocks) {
    if (!v || o.symmetry >= GVN_SYMMETRY_NB || o.bucket >= GVN_BUCKET_NB || o.kingBuckets > 1
        || o.flip > 3)
        return nullptr;

    const int S = (v->maxRank + 1) * (v->maxFile + 1);
    if (S > SQUARE_NB)
        return nullptr;

    auto l     = std::make_shared<GvnLayout>();
    l->variant = v;
    l->options = o;
    l->blocks  = blocks;
    l->squares = S;
    l->pieces  = &v->nnueLayouts[o.kingBuckets ? NNUE_LAYOUT_KING : NNUE_LAYOUT_NO_KING];
    l->king    = l->pieces->king;
    std::fill(std::begin(l->offset), std::end(l->offset), -1);

    std::vector<GvnBlock> supported = supported_blocks(v, o);
    int                   offset    = 0;
    for (const GvnBlock& block : blocks)
    {
        auto it = std::find_if(supported.begin(), supported.end(),
                               [&](const GvnBlock& s) { return s.type == block.type; });
        if (it == supported.end() || it->size != block.size || l->offset[block.type] >= 0)
            return nullptr;
        l->offset[block.type] = offset;
        offset += int(block.size);
    }
    if (!l->has(GVN_PIECES))
        return nullptr;

    l->checksDepth    = l->has(GVN_CHECKS)
                        ? int(std::find_if(blocks.begin(), blocks.end(),
                                           [](const GvnBlock& b) { return b.type == GVN_CHECKS; })
                             ->size)
                         / 2
                        : 0;
    l->halfDimensions = offset;
    l->dimensions     = offset * (o.symmetry == GVN_SPLIT ? 2 : 1);
    return l;
}

std::shared_ptr<const GvnLayout> GvnLayout::get(const Variant* v, const GvnOptions& o) {
    return get(v, o, supported_blocks(v, o));
}

std::shared_ptr<const GvnLayout> GvnLayout::read(std::istream& stream, const Variant* v) {
    if (read_little_endian<std::uint32_t>(stream) != SchemaMagic
        || read_little_endian<std::uint32_t>(stream) != SchemaVersion)
        return nullptr;

    GvnOptions o;
    o.symmetry    = read_little_endian<std::uint8_t>(stream);
    o.kingBuckets = read_little_endian<std::uint8_t>(stream);
    o.bucket      = read_little_endian<std::uint8_t>(stream);
    o.flip        = read_little_endian<std::uint8_t>(stream);

    std::uint32_t n = read_little_endian<std::uint32_t>(stream);
    if (!stream || n > 64)
        return nullptr;

    std::vector<GvnBlock> blocks(n);
    for (GvnBlock& b : blocks)
    {
        b.type = read_little_endian<std::uint32_t>(stream);
        b.size = read_little_endian<std::uint32_t>(stream);
    }
    return stream ? get(v, o, blocks) : nullptr;
}

bool GvnLayout::write(std::ostream& stream) const {
    write_little_endian<std::uint32_t>(stream, SchemaMagic);
    write_little_endian<std::uint32_t>(stream, SchemaVersion);
    write_little_endian<std::uint8_t>(stream, options.symmetry);
    write_little_endian<std::uint8_t>(stream, options.kingBuckets);
    write_little_endian<std::uint8_t>(stream, options.bucket);
    write_little_endian<std::uint8_t>(stream, options.flip);
    write_little_endian<std::uint32_t>(stream, std::uint32_t(blocks.size()));
    for (const GvnBlock& b : blocks)
    {
        write_little_endian<std::uint32_t>(stream, b.type);
        write_little_endian<std::uint32_t>(stream, b.size);
    }
    return !stream.fail();
}

std::size_t GvnLayout::serialized_size() const { return 16 + 8 * blocks.size(); }

std::string GvnLayout::json() const {
    std::ostringstream ss;
    ss << "{\"schema_version\": " << SchemaVersion << ", \"symmetry\": " << int(options.symmetry)
       << ", \"king_buckets\": " << int(options.kingBuckets)
       << ", \"bucket\": " << int(options.bucket) << ", \"flip\": " << int(options.flip)
       << ", \"layer_stacks\": " << layerStacks << ", \"psqt_buckets\": 8"
       << ", \"squares\": " << squares << ", \"king_squares\": " << pieces->kingSquares
       << ", \"piece_indices\": " << pieces->pieceIndices
       << ", \"half_dimensions\": " << halfDimensions << ", \"dimensions\": " << dimensions
       << ", \"blocks\": [";
    for (std::size_t i = 0; i < blocks.size(); ++i)
        ss << (i ? ", " : "") << "{\"type\": \"" << block_name(blocks[i].type)
           << "\", \"id\": " << blocks[i].type << ", \"offset\": " << offset[blocks[i].type]
           << ", \"size\": " << blocks[i].size << "}";
    ss << "]}";
    return ss.str();
}


// The square of the king of the layout, if any
Square GenericVariant::king_square(const Position& pos, const Layout& layout, Color c) {
    return layout.king ? pos.square(c, layout.king) : SQ_NONE;
}

bool GenericVariant::applicable(const Position& pos, const Layout& layout) {
    return !layout.king
        || (pos.count(WHITE, layout.king) == 1 && pos.count(BLACK, layout.king) == 1);
}

int GenericVariant::bucket(const Position& pos, const Layout& layout) {
    const bool perSide = layout.options.symmetry != GVN_MIRRORED;
    const int  n       = perSide ? layout.layerStacks / 2 : layout.layerStacks;
    int        b       = 0;

    switch (layout.options.bucket)
    {
    case GVN_BUCKET_MATERIAL :
        b = (pos.count<ALL_PIECES>() - 1) * n / layout.variant->nnueMaxPieces;
        break;
    case GVN_BUCKET_FILL :
        b = popcount(pos.pieces(WHITE) | pos.pieces(BLACK) | pos.state()->wallSquares) * n
          / layout.squares;
        break;
    default :
        b = 0;
    }
    b = std::clamp(b, 0, n - 1);
    return perSide ? 2 * b + (pos.side_to_move() == BLACK) : b;
}

void GenericVariant::append_active_indices(const Position& pos,
                                           const Layout&   layout,
                                           Color           perspective,
                                           IndexList&      active) {
    const int oksq = orient(layout, perspective, king_square(pos, layout, perspective));

    Bitboard bb = pos.pieces(WHITE) | pos.pieces(BLACK);
    while (bb)
    {
        Square s = pop_lsb(bb);
        active.push_back(piece_index(layout, perspective, s, pos.piece_on(s), oksq));
    }

    if (pos.nnue_use_pockets())
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = pos.piece_types(); ps;)
            {
                PieceType pt = pop_lsb(ps);
                for (int i = 0; i < pos.count_in_hand(c, pt); i++)
                    active.push_back(hand_index(layout, perspective, i, make_piece(c, pt), oksq));
            }

    NnueState none{};
    IndexList unused;
    append_state_changes(layout, perspective, none, pos.nnue_state(), unused, active);
}

void GenericVariant::append_changed_indices(const Layout&     layout,
                                            Square            ksq,
                                            const DirtyPiece& dp,
                                            Color             perspective,
                                            IndexList&        removed,
                                            IndexList&        added,
                                            const Position&) {
    const int oksq = orient(layout, perspective, ksq);
    // Pieces in hand only have features if the variant uses pockets (see append_active_indices)
    const bool pockets = layout.variant->nnueUsePockets;
    for (int i = 0; i < dp.dirty_num; ++i)
    {
        Piece pc = dp.piece[i];
        if (dp.from[i] != SQ_NONE)
            removed.push_back(piece_index(layout, perspective, dp.from[i], pc, oksq));
        else if (dp.handPiece[i] != NO_PIECE && pockets)
            removed.push_back(
              hand_index(layout, perspective, dp.handCount[i] - 1, dp.handPiece[i], oksq));
        if (dp.to[i] != SQ_NONE)
            added.push_back(piece_index(layout, perspective, dp.to[i], pc, oksq));
        else if (dp.handPiece[i] != NO_PIECE && pockets)
            added.push_back(
              hand_index(layout, perspective, dp.handCount[i] - 1, dp.handPiece[i], oksq));
    }

    append_state_changes(layout, perspective, dp.stateBefore, dp.stateAfter, removed, added);
}

void GenericVariant::append_changed_indices(const Position& pos,
                                            const Layout&   layout,
                                            Color           perspective,
                                            PieceState&     state,
                                            IndexList&      removed,
                                            IndexList&      added) {
    const int oksq     = orient(layout, perspective, king_square(pos, layout, perspective));
    Bitboard  occupied = pos.pieces(WHITE) | pos.pieces(BLACK);

    for (Bitboard bb = state.pieceBB | occupied; bb;)
    {
        Square s      = pop_lsb(bb);
        Piece  before = state.pieces[s];
        Piece  after  = pos.piece_on(s);
        if (before == after)
            continue;

        if (before != NO_PIECE)
            removed.push_back(piece_index(layout, perspective, s, before, oksq));
        if (after != NO_PIECE)
            added.push_back(piece_index(layout, perspective, s, after, oksq));
        state.pieces[s] = after;
    }
    state.pieceBB = occupied;

    if (pos.nnue_use_pockets())
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = pos.piece_types(); ps;)
            {
                PieceType pt     = pop_lsb(ps);
                int       before = state.handCount[c][pt];
                int       after  = std::max(pos.count_in_hand(c, pt), 0);

                for (int i = after; i < before; i++)
                    removed.push_back(hand_index(layout, perspective, i, make_piece(c, pt), oksq));
                for (int i = before; i < after; i++)
                    added.push_back(hand_index(layout, perspective, i, make_piece(c, pt), oksq));
                state.handCount[c][pt] = std::int16_t(after);
            }

    NnueState current = pos.nnue_state();
    append_state_changes(layout, perspective, state.state, current, removed, added);
    state.state = current;
}

std::vector<int> GenericVariant::initial_psqt(const Layout& layout, const Value* pieceValues) {
    std::vector<int> values(layout.dimensions, 0);
    const Variant*   v = layout.variant;

    // Material is no good guess where stones are flipped or only added (e.g. ataxx,
    // flipello, connect games): with growing stone counts the initial output saturates.
    if (!pieceValues || v->flipEnclosedPieces || v->connectN)
        return values;
    const int pocketDepth  = v->nnueUsePockets ? 2 * (v->maxFile + 1) : 0;
    const int kingBuckets  = std::max(layout.pieces->kingSquares, 1);
    const int pieceIndices = layout.pieces->pieceIndices;

    for (Color p : {WHITE, BLACK})
        for (int kb = 0; kb < kingBuckets; ++kb)
            for (PieceSet ps = v->pieceTypes; ps;)
            {
                PieceType pt = pop_lsb(ps);
                for (Color c : {WHITE, BLACK})
                {
                    Piece pc  = make_piece(c, pt);
                    int   val = (c == p ? 1 : -1) * int(pieceValues[pc]);
                    int   b   = base(layout, p) + layout.offset[GVN_PIECES] + kb * pieceIndices;
                    if (pt == layout.king)
                        continue;
                    for (int s = 0; s < layout.squares; ++s)
                        values[b + s + layout.pieces->pieceSquareIndex[p][pc]] = val;
                    for (int i = 0; i < pocketDepth; ++i)
                        values[b + i + layout.pieces->pieceHandIndex[p][pc]] = val;
                }
            }
    return values;
}

bool GenericVariant::requires_refresh(const Layout&     layout,
                                      const DirtyPiece& dp,
                                      Color             perspective,
                                      const Position&   pos) {
    return (layout.king && dp.piece[0] == make_piece(perspective, layout.king))
        || pos.flip_enclosed_pieces();
}

}  // namespace Stockfish::Eval::NNUE::Features
