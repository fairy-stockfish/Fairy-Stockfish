/*
  Fairy-Stockfish, a UCI chess variant playing engine derived from Stockfish
  Copyright (C) 2018-2022 Fabian Fichter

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

#ifndef FIXED_H_INCLUDED
#define FIXED_H_INCLUDED

// Compile the rules of a single variant into the binary.
// Without FIXED_VARIANT, RULE(x) reads the rule from the runtime variant.
// With it, RULE(x) is a constexpr from the header written by "export_variant".

#include <ostream>
#include <string>
#include "variant.h"

#define VARIANT_RULES(X) \
    X(maxRank) \
    X(maxFile) \
    X(twoBoards) \
    X(pieceTypes) \
    X(mobilityRegion) \
    X(promotionRegion) \
    X(mainPromotionPawnType) \
    X(promotionPawnTypes) \
    X(promotionPieceTypes) \
    X(sittuyinPromotion) \
    X(promotionLimit) \
    X(promotedPieceType) \
    X(piecePromotionOnCapture) \
    X(mandatoryPawnPromotion) \
    X(mandatoryPiecePromotion) \
    X(pieceDemotion) \
    X(blastOnCapture) \
    X(blastImmuneTypes) \
    X(mutuallyImmuneTypes) \
    X(petrifyOnCaptureTypes) \
    X(petrifyBlastPieces) \
    X(doubleStep) \
    X(doubleStepRegion) \
    X(tripleStepRegion) \
    X(enPassantRegion) \
    X(enPassantTypes) \
    X(castling) \
    X(castlingDroppedPiece) \
    X(castlingKingsideFile) \
    X(castlingQueensideFile) \
    X(castlingRank) \
    X(castlingKingFile) \
    X(castlingKingPiece) \
    X(castlingRookKingsideFile) \
    X(castlingRookQueensideFile) \
    X(castlingRookPieces) \
    X(oppositeCastling) \
    X(kingType) \
    X(checking) \
    X(dropChecks) \
    X(mustCapture) \
    X(mustDrop) \
    X(mustDropType) \
    X(pieceDrops) \
    X(dropLoop) \
    X(capturesToHand) \
    X(firstRankPawnDrops) \
    X(promotionZonePawnDrops) \
    X(enclosingDrop) \
    X(enclosingDropStart) \
    X(dropRegion) \
    X(sittuyinRookDrop) \
    X(dropOppositeColoredBishop) \
    X(dropPromoted) \
    X(dropNoDoubled) \
    X(dropNoDoubledCount) \
    X(immobilityIllegal) \
    X(gating) \
    X(wallingRule) \
    X(wallingRegion) \
    X(wallOrMove) \
    X(seirawanGating) \
    X(cambodianMoves) \
    X(diagonalLines) \
    X(pass) \
    X(passOnStalemate) \
    X(makpongRule) \
    X(flyingGeneral) \
    X(soldierPromotionRank) \
    X(flipEnclosedPieces) \
    X(freeDrops) \
    X(nMoveRuleTypes) \
    X(nMoveRule) \
    X(nFoldRule) \
    X(nFoldValue) \
    X(nFoldValueAbsolute) \
    X(perpetualCheckIllegal) \
    X(moveRepetitionIllegal) \
    X(chasingRule) \
    X(stalemateValue) \
    X(stalematePieceCount) \
    X(checkmateValue) \
    X(shogiPawnDropMateIllegal) \
    X(shatarMateRule) \
    X(bikjangRule) \
    X(extinctionValue) \
    X(extinctionClaim) \
    X(extinctionPseudoRoyal) \
    X(dupleCheck) \
    X(extinctionPieceTypes) \
    X(extinctionPieceCount) \
    X(extinctionOpponentPieceCount) \
    X(flagPiece) \
    X(flagRegion) \
    X(flagPieceCount) \
    X(flagPieceBlockedWin) \
    X(flagMove) \
    X(flagPieceSafe) \
    X(checkCounting) \
    X(connectN) \
    X(connectPieceTypes) \
    X(connectHorizontal) \
    X(connectVertical) \
    X(connectDiagonal) \
    X(connectRegion1) \
    X(connectRegion2) \
    X(connectNxN) \
    X(collinearN) \
    X(connectValue) \
    X(materialCounting) \
    X(adjudicateFullBoard) \
    X(countingRule) \
    X(castlingWins) \
    X(boardBB) \
    X(fastAttacks) \
    X(fastAttacks2) \
    X(fastAttacksXiangqi) \
    X(fastAttacksJanggi) \
    X(fastLegal) \
    X(nnueKing) \
    X(nnueUsePockets) \
    X(endgameEval) \
    X(shogiStylePromotions) \
    X(connectPieceTypesTrimmed)

#ifdef FIXED_VARIANT
    #include "fixed_variant.h"
    #define RULE(field) FixedVariant::field
#else
    #define RULE(field) var->field
#endif

namespace Stockfish {

void export_variant(const Variant* v, const std::string& name, std::ostream& os);
#ifdef FIXED_VARIANT
// Returns the first rule that differs from the compiled-in rules, or nullptr
const char* fixed_variant_mismatch(const Variant* v);
#endif

}

#endif
