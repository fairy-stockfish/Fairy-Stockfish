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

## 3. How to play Trap Door (engine analysis)

This section is ordered from the basics to deeper strategy. It is based on:
- a root analysis of the start position (4 threads, 150 s, MultiPV 8, depth 26) and of the replies to the four main first moves (60 s each, MultiPV 4, depth 23–25);
- 200 self-play games up to the drop at 1 s per move, with moves picked at random among those within 8–35 cp of the best, and a 5 s evaluation of each position after the drop.

The engine is the current branch state (with the rescue simulation). All evaluations are from white's point of view. Self-play statistics show tendencies, not exact theory; some sub-cases below have only 10–30 examples.

### 3.1 The basic idea: 12 moves to save what matters

Each side has 12 moves before the board shrinks. Everything still standing on the a-/h-file or the 1st/8th rank is lost, and so is the game if the king is still there. So the opening is a race to bring the valuable pieces into the 6x6 center (b2–g7) in time:

- **King, queen, bishops and knights are saved.** Per game, only 0.04–0.06 queens, 0.2–0.3 bishops and 0.1–0.2 knights per side fall through the trap door.
- **Rooks and edge pawns are usually given up.** Per side, 1.8–1.9 rooks and 1.9 a-/h-pawns fall. A rook is saved in only 14% (white) / 8% (black) of games.
- **Never castle.** The king would land on g1/c1, i.e. on the ring.
- **Every tempo counts.** Only the four central first moves (1.e4, 1.d4, 1.Nf3, 1.Nc3) are good; anything else costs about 1.6 pawns.

### 3.2 The standard setup

Both sides play roughly the same "program" of about 8 moves:

| White | Black | Typical move number |
|---|---|---|
| e4, d4 | …d5, …e5 | 1–3 |
| Nc3, Nf3 | …Nc6, …Nf6 | 2–4 |
| Bb5 | …Bb4 | 5 |
| Bg5 | …Bg4 | 6 |
| King to e2 (d2) | King to e7 (d7) | 8–9 |
| Queen to d3/d2 | Queen to d6/d7 | 9 |

How often each move occurs in self-play:
- White: Nc3 95%, d4 91%, e4 88%, Nf3 87%, Bb5 76%, Bg5 only 39%.
- Black: …d5 89%, …Nc6 88%, …Nf6 83%, …e5 only 67%, …Bb4 62%, …Bg4 41%.

The order of the first four moves (centre pawns and knights) is flexible; the b-bishop pin follows on move 5, the g-bishop is optional. The king steps forward once, usually as the only king move, around move 8 (white) or 9 (black).

**Differences between the colours.** White plays both centre pawns almost always. Black nearly always plays …d5 but often skips …e5, using the tempo for …dxe4 instead (see 3.4). White moves first after the drop, so black has to be more careful with the last moves.

**Where king and queen stand at the drop:**

| | King | Queen |
|---|---|---|
| White | e2 58%, d2 16%, f2 8%, e3 8% | traded 42%, d3 12%, d2 12%, e2 5% |
| Black | e7 53%, d7 25%, f7 8%, f6 4% | traded 35%, d6 13%, c6/d7/d5/e7 5–6% each |

The typical pair is king e2 + queen d2/d3 (…Ke7 + …Qd6/…Qd7): the queen stands next to or diagonally in front of the king, already inside the 6x6 board.

### 3.3 First moves and replies

| Move | Eval (depth 25–26) |
|---|---|
| 1.e4, 1.d4, 1.Nf3 | +0.23 |
| 1.Nc3 | +0.14 |
| 1.f3 / 1.f4 / 1.e3 | ≈ −1.6 |
| 1.a3 | −1.82 |

Best replies (depth 23–25):
- **1.e4:** …e5 (+0.60), …Nc6 (+0.67), …d5 and …Nf6 (+0.75).
- **1.d4:** …Nf6 (+0.53), …d5 (+0.70), …e5 and …Nc6 (+0.75).
- **1.Nf3:** …d5 and …Nf6 (+0.37), …e5 (+0.46).
- **1.Nc3:** …e5 (+0.30), …d5 (+0.51); …Nf6 is worse (+1.07).

In self-play, 1…d5 was the most frequent reply to 1.e4, 1.d4 and 1.Nf3. Depending on the search, evaluations of the same position vary by up to ~0.5.

### 3.4 Captures and the standard reactions

On average there are 6.4 captures per game before the drop. Most of them follow a few recurring patterns.

**The tempo rule.** The program takes about 8 of the 12 moves, which leaves about 4 spare tempi. While pieces still need to leave the ring, a move is worth roughly a piece; a spare tempo is worth about 2 pawns (a rook lift saves 5 points for 2–3 moves). Hence:
- Ignore an enemy capture if it gains the opponent less than ~2 pawns per move invested, e.g. a plain pawn capture.
- React when the capture is free for the opponent: it is also a developing move, it gives check or wins a tempo, or a ring piece captures into the centre and so saves itself as well (…axb5, …hxg5).
- From move 11 on there are no spare tempi left: everything that hangs at the drop is really lost.

Self-play shows the same: pawn captures are recaptured immediately in only 9% of cases in moves 1–6, 19% in moves 7–10 and 29% in moves 11–12; attacked pieces react in 23% / 38% / 45% of cases.

**Centre pawn takes centre pawn (…dxe4, dxe5).** About one per game (216 in 200 games): …dxe4 105, dxe5 69, exd5 20, …exd4 17.
- It is almost always the **d-pawn taking the e-pawn**, for two reasons. The pawn on e4/e5 then attacks the knight square f3/f6 (in 62% of the cases it attacks a piece). And the queen on d1/d8 cannot recapture on e4/e5. With exd5, by contrast, the queen recaptures on d5 and develops at the same time, so exd5 is rare.
- Capture opportunities are taken in 21% of positions in moves 1–4, 17% in moves 5–8 and 10% in moves 9–12. Usually the tension is kept.
- **Recaptures are rare and late.** The pawn is recaptured immediately in 13% of cases and later in 24%; 34% of the time it is never recaptured, and 29% of the time it captures again (mostly …exf3 / exf6). Immediate recaptures rise from 6% (moves 1–4) to 36% (moves 9–12). Typical recapturers are Nc3xe4 and a queen that has already moved (Qd3xe4); with the queen still at home an immediate queen recapture is very rare.
- Instead of recapturing, the side usually continues its program (131 of 187 cases), captures elsewhere (27) or makes a counter pawn capture such as dxe5 after …dxe4 (15).
- **The attacked knight on f3/f6 usually stays.** It is taken by the pawn in 34% of the cases, survives in 22%, captures something itself (e.g. Nxe5) in 22%, and retreats in only 12%.

**A pawn takes on f3/c3 (f6/c6).** This needs an answer before or right after the drop: after the drop black promotes on the 2nd rank, so a black pawn on f3/c3 is one step from promotion, and on g2/b2 it is a stranded pawn that promotes and moves in the same move. The same applies to white pawns on c6/f6, and is even worse for black because white moves first after the drop.
- About three quarters of these pawns are recaptured, often a few moves later.
- **On f3/f6 the queen from d1/d8 recaptures** (9 of 21 cases with the queen at home, plus 7 of 14 on f6). It has to move anyway, so this costs no tempo. If the queen has already moved, the g-pawn recaptures, and for black often the king from e7 (Kxf6).
- **On c3/c6 the queen cannot reach the square.** The b-pawn recaptures, or the pawn is left standing; on c3 it often captures on to b2/d2.
- A pawn that has reached b2/g2 can be answered with **Rb1/Rg1 and Rxb2/Rxg2**, which also saves the rook. It needs two spare tempi, and the rook should step in front at once, since the pawn threatens to promote on a1/c1 even before the drop.
- Recapturing with the g-/b-pawn to open the file for a rook lift hardly ever happens: there is no time left.

**a6/h6 (a3/h3) against a bishop on b5/g5 (b4/g4).** The pawn move is dangerous because the capture …axb5/…hxg5 also rescues the edge pawn: two moves for bishop plus pawn.
- The bishop usually **stays**: 20 of 30 times for white, 12 of 23 times for black. Most of these bishops (18 of 20 white, 7 of 12 black) are later taken by the edge pawn.
- It **takes the knight** in about a quarter to a third of the cases and **retreats** in only 6 of 61 cases. If there is no knight to take, the bishop always stays.

**Bishop takes knight (Bxc6, Bxf6, …Bxc3, …Bxf3).** The rate is per position in which the capture is possible:

| Who can recapture? | Bishop not attacked | Bishop attacked by a pawn |
|---|---|---|
| A centre pawn (d/e) | 2% | 33% |
| The queen | 7% | 21% |
| Only the b-/g-pawn | 12% | 12% |

- If a centre pawn can recapture, the trade is almost never made unforced: the recapture would open lines for the opponent's pieces.
- Trades are most common when only the b-/g-pawn can recapture, which costs the opponent a non-developing move. They often come with check (Bxc6+ bxc6).
- When the queen could recapture but the trade is still made, there is nearly always a reason (25 of 30 cases): the capture gives check, or the queen on c6/f6 (c3/f3) could be attacked with tempo by Nd5, Ne4 or a pawn move.
- Once the bishop is attacked anyway, it takes the knight more often, even if a centre pawn recaptures.

### 3.5 Using spare tempi

The side that captures less does not fall behind. It uses the saved tempi for:
1. **A rook lift.** This is by far the most valuable use: a rook to the 2nd/3rd rank (7th/6th for black) via e1–e3, d1–d3, b1–b2 or g1–g2 saves 5 points for 2–3 moves. Sides with at least two captures fewer than the opponent save a rook in 31% of games, against 7% with equal captures and 4% with at least two captures more.
2. **Better piece placement.** A second move for a knight or bishop so that it stands well on the 6x6 board (4.4 minor piece moves per side versus 3.4 for the side that captures more).

Edge pawns cannot be saved with spare tempi: an a-/h-pawn can only leave the ring by capturing.

Even with two or more extra captures, the capturing side is only about one pawn ahead in surviving material at the drop, and the evaluation does not favour it: the median after the drop is +1.26 (white) when white captures at least twice less, +0.39 with equal captures, and +1.75 when white captures at least twice more. This is a correlation, not proof, but it does not support "the side that captures gains the advantage".

### 3.6 Typical opening lines (engine PVs up to the drop)

**A) Bishop sacrifice on g5 and rook lift – the main line of the root analysis.** It is reached from 1.e4 and 1.d4:

1.e4 d5 2.d4 dxe4 3.Bg5 h6 4.Bb5+ Bd7 5.Qe2 hxg5 6.Kd2 e6 7.Nc3 Bb4 8.Qc4 Bxb5 9.Qxb4 Nc6 10.Qc5 Qe7 11.Re1 Kd7 12.Re3 Nf6 (+0.23)

Black spends three moves on captures (…dxe4, …hxg5, …Bxb5) and gets a pawn, the g5 bishop and its saved h-pawn; white captures once and rescues a rook via e1–e3.

**B) Symmetrical mass exchange.** It is reached via 1.e4 e5, 1.d4 e5 and 1.d4 Nc6:

1.e4 e5 2.d4 Nc6 3.Bb5 Bb4+ 4.Nc3 d5 5.dxe5 Be6 6.exd5 Ke7 7.Bxc6 bxc6 8.Ke2 Bxc3 9.bxc3 Qxd5 10.Qxd5 Bxd5 11.Bg5+ Kd7 12.Nf3 Ne7 (+0.60)

**C) Early queen trade on d1:**

1.Nf3 Nf6 2.d4 d5 3.Nc3 Nc6 4.e4 e5 5.Bb5 dxe4 6.dxe5 Qxd1+ 7.Kxd1 exf3 8.gxf3 Bb4 9.Ke2 Bxc3 10.Bd2 Ke7 11.Bxc3 Bd7 12.exf6+ gxf6 (+0.38)

**D) Queen trade on d5:**

1.Nc3 d5 2.d4 e5 3.e4 dxe4 4.Bb5+ Nc6 5.Ke2 Bb4 6.Nxe4 Qd5 7.Qd3 Bf5 8.dxe5 Bxe4 9.Qxd5 Bxd5 10.Bd2 Ke7 11.Nf3 Nf6 12.exf6+ Kxf6 (+0.14)

**E) Rook lifts on both sides:**

1.e4 Nc6 2.d4 e5 3.Bb5 d5 4.dxe5 Bb4+ 5.Nc3 Bxc3+ 6.bxc3 Be6 7.exd5 Qxd5 8.Qxd5 Bxd5 9.Be3 Ke7 10.Ke2 Rd8 11.Rd1 Rd7 12.Rd3 Nf6 (+0.67)

No four-ply beginning occurred more than 9 times in 200 self-play games: there is no fixed theory, but a common recipe.

### 3.7 After the drop

Statistics from the 192 games in which both kings survived:
- **Material:** white 16.5 points, black 16.8 on average; the difference is mostly within ±3 and exactly 0 in a quarter of the games. The most common setups per side are queen + bishop + knight + 5 pawns, or bishop + knight + 5 pawns after a queen trade. No rook in 86% (white) / 92% (black) of games.
- **Pawns:** usually the b- to g-pawns with an open centre. From the 6x6 back rank it is only 5 steps to promotion, so passed pawns decide quickly.
- **Evaluation:** median +1.16 for white (with queens +1.18, without +1.09); 45% of positions are above +1.5, 35% roughly equal, 7% better for black. White moving first on the small board, where the pieces are immediately in contact, is a real advantage.

Example of a middlegame with queens and saved rooks; white to move is clearly better (+5 after 20 s):

`********/*ppqkp1*/*1np2r*/*B1Ppp1*/*b4b*/*1NQPN1*/*PPKRPP*/******** w - - 0 13`

### 3.8 Side notes

- **King on the ring.** A king needs only two moves to escape (e.g. …e6 and …Ke7), and once on e7 checks only push it to other centre squares. In a test where black wasted its first moves on edge pawn and rook moves, white could force the black king to stay on the ring only after 7 wasted moves; with 6 wasted moves black was lost on material but the king still escaped. In self-play, 8 of 200 fast games ended with a king falling, always after a blunder.
- **Mutual king fall is a draw.** It is only useful as an emergency brake for a side that is otherwise lost.

## 4. Practical advice

1. **Program first.** Play e4/d4 and the knights, pin with the b-bishop, step the king to e2/d2 (…e7/…d7) around move 8–9 and put the queen next to it. Don't castle, don't move edge pawns.
2. **Count tempi.** Ignore captures that gain the opponent less than about 2 pawns per move; react to captures that are free for him (developing captures, checks, ring pieces capturing into the centre).
3. **Capture with the d-pawn on e4/e5** when the queen can't recapture and the pawn then attacks the f-knight; avoid exd5 when …Qxd5 develops the queen.
4. **Let the knight on f3/f6 go if necessary** and recapture with the queen from d1/d8; on c3/c6 recapture with the b-pawn, or answer …cxb2 with Rb1 and Rxb2.
5. **Don't move the bishop away from a6/h6.** Leave it, or trade it for the knight when the recapture costs the opponent a non-developing move.
6. **Spend spare tempi on a rook lift.**
7. **For black:** white moves first on the small board. Make sure your 12th move leaves nothing hanging and no exposed king; ideally it is a capture or a check.

## Limitations

- The evaluation terms are hand-made heuristics, tuned only roughly in fast self-play matches (20k–40k nodes per move), and there is no NNUE for the variant.
- Self-play used 1 s per move, so the statistics show trends rather than exact theory.
- The chess.com rules could not be checked directly; the implementation follows the rules as described. Two assumptions:
  - Promoting a stranded pawn is optional.
  - A king left en prise to a stranded pawn by the drop loses.
