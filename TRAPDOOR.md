# Trap Door Chess – Implementation and Opening Analysis

Experimental implementation of chess.com's "Trap Door" variant
(`setoption name UCI_Variant value trapdoor`).

## 1. Rules

- The game starts as normal chess.
- After black's 12th move (ply 24), the trap doors open. The outer ring of squares (a-file, h-file, 1st and 8th rank) disappears, together with all pieces standing on it.
- If a king stands on the ring at that moment, its side loses. If both kings do, the game is a draw.
- Play then continues on the 6x6 center (b2–g7):
  - Pawns may still double step from their original rank (rank 2/7, now the first rank of the small board).
  - Pawns now promote on the 7th rank (white) and the 2nd rank (black).
  - A pawn already standing on its new promotion rank when the ring drops ("stranded" pawn) may promote and immediately move as the chosen piece in the same move.

## 2. Implementation

**Why Fairy-Stockfish rather than Stockfish:**
- It already supports wall squares: they block moves and sliders, are part of the hash and appear as `*` in FENs.
- It supports bitboard-defined promotion regions.
- It has a classical evaluation. A standard 8x8 NNUE would judge 6x6 positions without back ranks poorly.

### Changes

| Rule | Implementation |
|---|---|
| Normal chess until ply 24 | Chess base variant with `trapdoorPly = 24`. Also configurable via variants.ini: `trapdoorPly`, `trapdoorRegion`, `trapdoorPromotionRegionWhite/Black` (see the `trapdoor8` example). |
| Ring drops away | Done in `do_move`: pieces on the ring are removed and the squares become walls. `undo_move` restores them. Castling rights are cleared. The en-passant right is kept only if the capturing pawn survives. The 50-move counter is reset. |
| King on the ring loses, both draw | The position becomes terminal (`is_immediate_game_end`): mate score or draw. |
| Promotion on rank 7/2 afterwards | `promotion_zone()` depends on whether the trap door is open. |
| Stranded pawns | New move type: promotion plus a move as the new piece, UCI e.g. `b7d5q`. |

### Consequences handled explicitly

- **Stranded pawns give check.** A stranded pawn can promote and capture in one move, so it effectively attacks like queen + knight. `attackers_to()` accounts for this; with the fast legality shortcut disabled for this variant, legality, checks and pins follow.
- **King left en prise by the drop.** If the side that just moved (black, with its 12th move) has its king attacked by such a pawn after the drop, it loses.
- **Hashing.** Before the drop, the ply count is part of the key: the same placement at ply 10 and ply 12 is a different position. As a result there are no false repetitions before the drop. The pawn hash key changes when the trap door opens.
- **Null moves.** They count as plies; a null move directly before the drop is not allowed.
- **Evaluation.**
  - Before the drop, material on the ring is discounted more and more as ply 24 approaches. A king on the ring is penalized, depending on how many moves remain.
  - After the drop, passed pawns are scored relative to the new promotion rank. The 8x8 endgame knowledge is disabled.
- **Minor fix.** King evasions could previously target wall squares; this only matters for variants with walls and check.
- **Unsupported combinations are rejected.** `trapdoorPly` works only with orthodox chess pieces and a royal king. It cannot be combined with walling, drops, blast or petrification.

### Testing

- **Debug build with asserts:** about 500 random games across the drop, with perft 3 at every ply between 15 and 24. No assert fired.
- **FEN round trip:** 1680 positions, each reached once via moves and once via FEN. Perft counts and hash keys are identical.
- **Targeted stranded-pawn positions:**
  - The `b7xx=Q/R/B/N` moves are generated.
  - Only replies that take the king out of the pawn's queen/knight reach are legal.
- **Regression:** `bench` for chess, crazyhouse, atomic and duck gives identical node counts compared to the unmodified engine.

## 3. Opening analysis

Data:
- Root analysis of the start position: 4 threads, 150 s, MultiPV 8, depth 25.
- Main moves and replies: 50–60 s each, depth 24–27.
- 200 self-play games up to ply 24 at 1 s per move. Moves were picked at random among those within 8–35 cp of the best; each resulting position was then evaluated for 5 s.

All evaluations are from white's point of view.

### First moves (depth 25)

| Move | Eval |
|---|---|
| **1.d4** | +0.52 |
| 1.Nf3 | +0.46 |
| 1.Nc3 | +0.45 |
| 1.e4 | +0.43 |
| 1.e3 | −0.53 |
| 1.c3 | −0.84 |
| 1.c4 | −1.53 |
| 1.b3 | −1.70 |

The four central moves are practically equal. Developing pawns instead of pieces, or moving edge pawns, is punished hard: with only 12 moves, every tempo counts.

**Best replies (depth 24–27):**
- **1.d4:** …Nf6, …Nc6 and …e5 are about equal (≈ +0.7).
- **1.Nf3:** …Nf6 ≈ …e5 ≈ …Nc6 (+0.4).
- **1.Nc3:** …e5, …Nf6, …Nc6 (+0.45).
- **1.e4:** …e5 or …d5 (+0.5). 1…Nc6 is slightly worse (+0.7).

### Typical opening lines (engine PVs up to the drop)

**A) Symmetrical mass exchange – the main line.** It is reached by transposition from 1.d4, 1.e4, 1.Nf3 and 1.Nc3:

1.d4 Nf6 2.Nf3 Nc6 3.e4 d5 4.Bb5 e5 5.Bg5 Bb4+ 6.Nc3 Bg4 7.Qd2 Qd7 8.Nxe5 Bxc3 9.Bxf6 Bxd2+ 10.Kxd2 Nxe5 11.Bxd7+ Kxd7 12.Bxe5 dxe4 (+0.46)

The same position also arises via 1.e4 e5 2.Bb5 Nc6 3.Nc3 d5 4.Nf3 Nf6 5.d4 Bg4 6.Bg5 Bb4 7.Qd2 Qd7 … After the drop, a bishop endgame remains on 6x6:

`********/*ppk1pp*/*6*/*3B2*/*2Pp1b*/*6*/*PPK1PP*/******** w - - 0 13` – +0.85 (depth 42).

**B) King march to e3:**

1.Nc3 e5 2.Nf3 Nf6 3.e4 d5 4.d4 Bb4 5.Bg5 Nc6 6.Bb5 Bg4 7.dxe5 Bxc3+ 8.bxc3 dxe4 9.Ke2 Ke7 10.Ke3 exf3 11.Qxf3 Qd2+ 12.Kxd2 Bxf3 (+0.45)

**C) Queen excursion to d4:**

1.Nf3 Nf6 2.e4 Nc6 3.Nc3 e5 4.Bb5 Bb4 5.d4 d5 6.dxe5 Bg4 7.Qd4 Nxe4 8.Qxb4 Qe7 9.Qd4 Bxf3 10.gxf3 Qd7 11.fxe4 Nxd4 12.Kd2 Ke7 (+0.38)

**D) Early queen trade via c4:**

1.e4 e5 2.Bb5 Nc6 3.Nc3 Bb4 4.d4 d5 5.Nf3 Bg4 6.Qd3 Nf6 7.Nxe5 dxe4 8.Qc4 Bxc3+ 9.bxc3 Qd5 10.Qxd5 Nxd5 11.Kd2 Ke7 12.Nxg4 f5 (+0.52)

Almost identical: 1.e4 d5 2.Nf3 e5 3.d4 Nc6 4.Bb5 Nf6 5.Nc3 Bg4 6.Qd3 … (+0.53).

**E) Saving rooks with a rook lift (rare):**

1.d4 e5 2.Nc3 Bb4 3.Nf3 Nc6 4.Bg5 Nf6 5.e3 d6 6.Bb5 Bg4 7.Qd3 Qd7 8.Bxf6 gxf6 9.Kd2 Ke7 10.Rhe1 Rhg8 11.Re2 Rg6 12.d5 f5 (+0.75)

In self-play, these building blocks appeared in many move orders. No six-ply beginning occurred more than twice, so there is no fixed theory, but a common recipe.

### Strategic patterns

1. **Rooks are given up.**
   - Per side, on average 1.86 rooks and 1.9 edge pawns (a/h) fall through the trap door.
   - Queens and minor pieces are almost always saved: losses per game are 0.01–0.02 queens, 0.16–0.29 bishops and 0.07–0.08 knights.
   - Only in about 10% of games is a rook saved, via a rook lift.
2. **Kings walk to the center late.** The first king move comes on move 10 (median), usually it is the only king move, and it goes to e2/d2 or …e7/…d7 (about 75% of games). Castling is fatal, because the king lands on g1/c1, i.e. on the ring.
3. **Trade ring pieces for center pieces.** Typical exchanges are Bb5xc6, Bg5xf6, …Bb4xc3 and a queen trade on d2/d7: a piece that would drop anyway is traded for an enemy piece that would survive. On average there are 6 captures before the drop.
4. **The move after the drop matters.** White moves first on the 6x6 board, where pieces are immediately in contact. The median evaluation right after the drop was **+1.76** for white, although material was balanced on average.
5. **A king falling is a real danger.** 27 of 200 fast self-play games ended at the drop because a king stood on the ring. A mutual king fall is a draw, which is also a resource for the worse side.

### Typical positions after the drop (173 games)

**Material:**
- White 17.7 points, black 18.1 on average; the difference is mostly within ±3.
- Most common setup per side: **queen + bishop + knight + 5 pawns**.
- The queen is present in 65–72% of games; both queens were traded before the drop in 34 games.
- Rooks: none in about 90% of games.

**Kings:**
- White: e2 (49%), d2 (32%), f2 (12%).
- Black: e7 (49%), d7 (34%), f7 (6%).

**Pawns:** usually the b- to g-pawns with an open center after a d/e exchange. From the 6x6 back rank it is only 5 steps to promotion, so passed pawns decide quickly.

**Evaluation:**
- Median +1.76; with queens +1.80, without queens +1.30.
- 54% of positions are above +1.5, 20% are equal, and 16% are better for black.

**Example of a middlegame with queens and saved rooks.** White to move is clearly better (+5 after 20 s):

`********/*ppqkp1*/*1np2r*/*B1Ppp1*/*b4b*/*1NQPN1*/*PPKRPP*/******** w - - 0 13`

## 4. Practical advice

- **Opening.** Open with d4, e4, Nf3 or Nc3, and develop pieces rather than edge pawns. Treat rooks as lost from the start; don't spend tempi on castling or rook moves.
- **Pieces.** Bring the queen and minor pieces to b2–g7. Trade ring pieces for enemy center pieces in time.
- **King.** Move it to d2/e2 (…d7/…e7) around moves 9–11, not earlier, or it becomes a target in the middlegame.
- **For black.** White gets the first move on the small board. Make sure your 12th move leaves no hanging piece and no exposed king; ideally it is a capture or a check.

## Limitations

- The evaluation terms are hand-made heuristics, not tuned, and there is no NNUE for the variant.
- Self-play used 1 s per move, so the statistics show trends rather than exact theory.
- The chess.com rules could not be checked directly; the implementation follows the rules as described. Two assumptions:
  - Promoting a stranded pawn is optional.
  - A king left en prise to a stranded pawn by the drop loses.
