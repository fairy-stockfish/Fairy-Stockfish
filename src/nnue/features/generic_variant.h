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

// Generic variant features (GVN): the input of a network is a list of feature
// blocks that the network file describes. The engine derives the blocks a variant
// supports, and a network may use any subset of them, so that networks stay
// valid when the engine learns to encode more of the game state.

#ifndef NNUE_FEATURES_GENERIC_VARIANT_H_INCLUDED
#define NNUE_FEATURES_GENERIC_VARIANT_H_INCLUDED

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

#include "../nnue_common.h"

#include "../../types.h"
#include "../../variant.h"

namespace Stockfish {
class Position;
}

namespace Stockfish::Eval::NNUE::Features {

// The types of feature blocks. The values are stored in network files.
enum GvnBlockType : std::uint32_t {
    GVN_PIECES   = 1,  // Pieces on squares and in hand, optionally per king square
    GVN_WALLS    = 2,  // Wall squares (walling rules, petrification)
    GVN_CHECKS   = 3,  // Remaining checks of both sides as thermometer
    GVN_CASTLING = 4,  // Castling rights of both sides
    GVN_GATES    = 5,  // Gating squares of both sides (S-chess)
    GVN_PROMOTED = 6,  // Promoted pieces of both sides (pieces return demoted to hand)
    GVN_COLOR    = 7,  // The color of the perspective
    GVN_COUNTING = 8,  // Whether a counting rule is active, and the plies left as thermometer
    GVN_BLOCK_NB = 9
};

// How the features of both perspectives relate to each other
enum GvnSymmetry : std::uint8_t {
    GVN_MIRRORED = 0,  // Shared weights for both perspectives (like HalfKAv2)
    GVN_TAGGED   = 1,  // Shared weights, plus a color feature and buckets per side to move
    GVN_SPLIT    = 2,  // Separate weights for the white and the black perspective
    GVN_SYMMETRY_NB
};

// How the layer stack and PSQT bucket is selected
enum GvnBucketFunction : std::uint8_t {
    GVN_BUCKET_MATERIAL = 0,  // Number of pieces on the board
    GVN_BUCKET_FILL     = 1,  // Number of occupied and wall squares
    GVN_BUCKET_NONE     = 2,  // A single bucket
    GVN_BUCKET_NB
};

// The choices of a network that together with the variant determine its features
struct GvnOptions {
    std::uint8_t symmetry    = GVN_MIRRORED;
    std::uint8_t kingBuckets = 0;  // 1 to use the king relative piece features
    std::uint8_t bucket      = GVN_BUCKET_MATERIAL;
    std::uint8_t flip        = 1;  // Board for the black perspective: 0 as is,
                                   // 1 ranks flipped, 2 rotated, 3 files flipped

    // The default options for a variant
    static GvnOptions automatic(const Variant* v);
};

struct GvnBlock {
    std::uint32_t type;
    std::uint32_t size;
};

// The feature layout of a network for a variant
struct GvnLayout {
    const Variant*        variant = nullptr;
    GvnOptions            options;
    std::vector<GvnBlock> blocks;  // In the order of the network

    // Derived data
    const NnueLayout* pieces = nullptr;
    PieceType         king   = NO_PIECE_TYPE;
    int               offset[GVN_BLOCK_NB];  // -1 if the network has no such block
    int               checksDepth    = 0;    // Size of the thermometer per side
    int               squares        = 0;
    int               halfDimensions = 0;  // Features of one perspective
    int               dimensions     = 0;  // Input dimensions of the network
    int               layerStacks    = 8;

    // All blocks the engine supports for the variant with the given options
    static std::vector<GvnBlock> supported_blocks(const Variant* v, const GvnOptions& o);

    // Returns the interned layout for the variant and the description of a network,
    // or nullptr if the network does not fit the variant.
    static std::shared_ptr<const GvnLayout>
    get(const Variant* v, const GvnOptions& o, const std::vector<GvnBlock>& blocks);

    // The layout with all supported blocks
    static std::shared_ptr<const GvnLayout> get(const Variant* v, const GvnOptions& o);

    // Serialization of the description in network files
    static std::shared_ptr<const GvnLayout> read(std::istream& stream, const Variant* v);
    bool                                    write(std::ostream& stream) const;
    std::size_t                             serialized_size() const;

    // A JSON description for the trainer
    std::string json() const;

    bool has(GvnBlockType t) const { return offset[t] >= 0; }
};

// Feature set of the generic variant networks
class GenericVariant {
   public:
    static constexpr const char* Name = "GenericVariant";

    // Hash value embedded in the evaluation file
    static constexpr std::uint32_t HashValue = 0x3C9A4F1Du;

    using Layout     = GvnLayout;
    using IndexList  = FeatureIndexList;
    using PieceState = NNUE::PieceState;

    static IndexType dimensions(const Layout& layout) { return IndexType(layout.dimensions); }

    static PieceType king(const Layout& layout) { return layout.king; }

    // Whether the remaining checks are part of the input
    static bool encodes_checks(const Layout& layout) { return layout.has(GVN_CHECKS); }

    // The square of the king of the layout, if any
    static Square king_square(const Position& pos, const Layout& layout, Color c);

    // Returns whether the position has the kings required by the layout
    static bool applicable(const Position& pos, const Layout& layout);

    // The layer stack and PSQT bucket of a position
    static int bucket(const Position& pos, const Layout& layout);

    // Get a list of indices for active features
    static void append_active_indices(const Position& pos,
                                      const Layout&   layout,
                                      Color           perspective,
                                      IndexList&      active);

    // Get a list of indices for recently changed features
    static void append_changed_indices(const Layout&     layout,
                                       Square            ksq,
                                       const DirtyPiece& dp,
                                       Color             perspective,
                                       IndexList&        removed,
                                       IndexList&        added,
                                       const Position&   pos);

    // Get the lists of indices that differ between a cached state
    // and the position, and update the cached state to the position
    static void append_changed_indices(const Position& pos,
                                       const Layout&   layout,
                                       Color           perspective,
                                       PieceState&     state,
                                       IndexList&      removed,
                                       IndexList&      added);

    // Initial PSQT weights of the features for the trainer:
    // the piece values, positive for own and negative for opponent pieces
    static std::vector<int> initial_psqt(const Layout& layout, const Value* pieceValues);

    static bool requires_refresh(const Layout&     layout,
                                 const DirtyPiece& dp,
                                 Color             perspective,
                                 const Position&   pos);
};

}  // namespace Stockfish::Eval::NNUE::Features

#endif  // #ifndef NNUE_FEATURES_GENERIC_VARIANT_H_INCLUDED
