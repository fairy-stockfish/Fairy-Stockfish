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
  - Before the drop, a greedy rescue simulation estimates which ring material is lost: pieces are rescued by decreasing value, each costing one move if it can leave the ring directly and two otherwise, within the moves left before the drop. The unrescued material is counted at 80%.
  - A king on the ring is penalized heavily, depending on how many moves remain.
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

Data (engine with the rescue simulation, i.e. the current branch state):
- Root analysis of the start position: 4 threads, 150 s, MultiPV 8, depth 25–26.
- Replies to the four main moves: 60 s each, MultiPV 4, depth 23–25.
- 200 self-play games up to ply 24 at 1 s per move. Moves were picked at random among those within 8–35 cp of the best; each resulting position was then evaluated for 5 s.

All evaluations are from white's point of view. Depending on the search, the same position can differ by up to ~0.5, so small differences are not meaningful.

### First moves (depth 25–26)

| Move | Eval |
|---|---|
| **1.e4** | +0.23 |
| **1.d4** | +0.23 |
| **1.Nf3** | +0.23 |
| 1.Nc3 | +0.14 |
| 1.f3 | −1.59 |
| 1.f4 | −1.61 |
| 1.e3 | −1.62 |
| 1.a3 | −1.82 |

The four central moves are equal. Every other first move is punished hard: with only 12 moves, every tempo counts.

**Best replies (depth 23–25):**
- **1.e4:** …e5 (+0.60), …Nc6 (+0.67), …d5 and …Nf6 (+0.75).
- **1.d4:** …Nf6 (+0.53), …d5 (+0.70), …e5 and …Nc6 (+0.75).
- **1.Nf3:** …d5 and …Nf6 (+0.37), …e5 (+0.46).
- **1.Nc3:** …e5 (+0.30), …d5 (+0.51). 1…Nf6 is worse (+1.07).

In self-play, **1…d5** was the most frequent reply to 1.e4, 1.d4 and 1.Nf3 (tied with 1…Nf6 after 1.Nc3).

### Typical opening lines (engine PVs up to the drop)

**A) Bishop sacrifice on g5 and rook lift – the main line of the root analysis.** It is reached from 1.e4 and 1.d4:

1.e4 d5 2.d4 dxe4 3.Bg5 h6 4.Bb5+ Bd7 5.Qe2 hxg5 6.Kd2 e6 7.Nc3 Bb4 8.Qc4 Bxb5 9.Qxb4 Nc6 10.Qc5 Qe7 11.Re1 Kd7 12.Re3 Nf6 (+0.23)

White lets the g5 bishop go; in return black's h-pawn spends a tempo, and white rescues a rook via e1–e3.

**B) Symmetrical mass exchange.** It is reached via 1.e4 e5, 1.d4 e5 and 1.d4 Nc6:

1.e4 e5 2.d4 Nc6 3.Bb5 Bb4+ 4.Nc3 d5 5.dxe5 Be6 6.exd5 Ke7 7.Bxc6 bxc6 8.Ke2 Bxc3 9.bxc3 Qxd5 10.Qxd5 Bxd5 11.Bg5+ Kd7 12.Nf3 Ne7 (+0.60)

**C) Early queen trade on d1:**

1.Nf3 Nf6 2.d4 d5 3.Nc3 Nc6 4.e4 e5 5.Bb5 dxe4 6.dxe5 Qxd1+ 7.Kxd1 exf3 8.gxf3 Bb4 9.Ke2 Bxc3 10.Bd2 Ke7 11.Bxc3 Bd7 12.exf6+ gxf6 (+0.38)

**D) Queen trade on d5 after …Nc6, …e5, …d5:**

1.Nc3 d5 2.d4 e5 3.e4 dxe4 4.Bb5+ Nc6 5.Ke2 Bb4 6.Nxe4 Qd5 7.Qd3 Bf5 8.dxe5 Bxe4 9.Qxd5 Bxd5 10.Bd2 Ke7 11.Nf3 Nf6 12.exf6+ Kxf6 (+0.14)

**E) Rook lifts.** Many engine PVs now save a rook with a lift onto the 2nd/3rd rank (7th/6th for black), for example:
- 1.e4 Nc6 2.d4 e5 3.Bb5 d5 4.dxe5 Bb4+ 5.Nc3 Bxc3+ 6.bxc3 Be6 7.exd5 Qxd5 8.Qxd5 Bxd5 9.Be3 Ke7 10.Ke2 Rd8 11.Rd1 Rd7 12.Rd3 Nf6 (+0.67): both sides lift a rook on the d-file.
- 1.Nc3 Nf6 2.e4 d5 3.d4 dxe4 4.Bg5 e6 5.Bb5+ Bd7 6.Bc4 Bc6 7.Ke2 Kd7 8.Nf3 exf3+ 9.gxf3 Bd6 10.Qd3 Qe7 11.Rag1 h6 12.Rg2 hxg5 (+1.07)

In self-play, these building blocks appeared in many move orders. No four-ply beginning occurred more than 9 times in 200 games, so there is no fixed theory, but a common recipe.

### Strategic patterns

1. **Rooks are usually given up.**
   - Per side, on average 1.83–1.89 rooks and 1.9 edge pawns (a/h) fall through the trap door.
   - Queens and minor pieces are almost always saved: losses per game are 0.04–0.06 queens, 0.19–0.27 bishops and 0.09–0.21 knights.
   - White saves a rook in 14% of games, black in 8%, via a rook lift.
2. **Kings walk to the center around move 8.** The first king move comes on move 8 (white) or 9 (black) (median), usually it is the only king move, and it goes to e2/d2 or …e7/…d7. Castling is fatal, because the king lands on g1/c1, i.e. on the ring; it occurred only twice in 200 games.
3. **Trade ring pieces for center pieces.** Typical exchanges are Bb5xc6, Bg5xf6, …Bb4xc3 and queen trades on d5 or d1: a piece that would drop anyway is traded for an enemy piece that would survive. On average there are 6.4 captures before the drop, and both queens were traded before the drop in 31% of games.
4. **The move after the drop matters.** White moves first on the 6x6 board, where pieces are immediately in contact. The median evaluation right after the drop is **+1.16** for white, although material is balanced on average.
5. **A king falling is still a danger.** 8 of 200 fast self-play games ended at the drop because a king stood on the ring. A mutual king fall is a draw, which is also a resource for the worse side.

### Typical positions after the drop (192 games)

**Material:**
- White 16.5 points, black 16.8 on average; the difference is mostly within ±3, and exactly 0 in a quarter of the games.
- Most common setups per side: **queen + bishop + knight + 5 pawns**, or **bishop + knight + 5 pawns** after a queen trade.
- The queen is present in 54% (white) and 58% (black) of games.
- Rooks: none in 86% (white) and 92% (black) of games.

**Kings:**
- White: e2 (61%), d2 (16%), f2 (9%), e3 (8%).
- Black: e7 (55%), d7 (27%), f7 (9%).

**Pawns:** usually the b- to g-pawns with an open center after a d/e exchange. From the 6x6 back rank it is only 5 steps to promotion, so passed pawns decide quickly.

**Evaluation:**
- Median +1.16; with both queens +1.18, without queens +1.09.
- 45% of positions are above +1.5, 35% are roughly equal (±0.5), and 7% are better for black.

**Example of a middlegame with queens and saved rooks.** White to move is clearly better (+5 after 20 s):

`********/*ppqkp1*/*1np2r*/*B1Ppp1*/*b4b*/*1NQPN1*/*PPKRPP*/******** w - - 0 13`

## 4. Practical advice

- **Opening.** Open with d4, e4, Nf3 or Nc3, and develop pieces rather than edge pawns. Treat rooks as lost unless a cheap rook lift onto the 2nd/3rd rank fits in; don't castle.
- **Pieces.** Bring the queen and minor pieces to b2–g7. Trade ring pieces for enemy center pieces in time.
- **King.** Move it to d2/e2 (…d7/…e7) around moves 7–10; it usually needs only this one move.
- **For black.** White gets the first move on the small board. Make sure your 12th move leaves no hanging piece and no exposed king; ideally it is a capture or a check.

## Limitations

- The evaluation terms are hand-made heuristics, tuned only roughly in fast self-play matches (20k–40k nodes per move), and there is no NNUE for the variant.
- Self-play used 1 s per move, so the statistics show trends rather than exact theory.
- The chess.com rules could not be checked directly; the implementation follows the rules as described. Two assumptions:
  - Promoting a stranded pawn is optional.
  - A king left en prise to a stranded pawn by the drop loses.
