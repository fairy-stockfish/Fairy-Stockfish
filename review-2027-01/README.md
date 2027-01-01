# Codebase review, January 2027

Findings of a review of the whole codebase by reading and short checks, to be worked through step by step.
This branch only stores the results and is not meant to be merged.

- **Reviewed state:** master b99ae3ae with the pull requests #1119 and #1161 to #1170 merged.
- **Status:** RUN = reproduced, RUN-R = reproduced by one reviewer only, READ = confirmed by reading,
  READ-R = read by one reviewer only, SUSPECTED = not confirmed. Findings 1 to 8 were reproduced a second
  time with and without the fix, finding 9 was checked in the git history.
- **No finding has an Elo test.** Changes of the evaluation or search need a match before they are merged.
- "In patch" refers to `patches/fixes-combined.diff`.

## Checklist

Bug fixes that do not need a match:

- [ ] 1: net alias of sortofalmost
- [ ] 5: Chess960 castling with the king on or beyond its target square
- [ ] 7: XBoard `level` with moves per time control
- [ ] Trailing blanks of values in variants.ini (minor findings)
- [ ] 11: unused engine in pyffish

Classical evaluation, matches needed:

- [ ] 2: mobility on large boards
- [ ] 3: king safety after quiet drops
- [ ] 4: sign of the xiangqi evaluation with a high halfmove clock
- [ ] 6: rank masks for Black
- [ ] 8: known wins with a single major piece
- [ ] 9: backward pawns, separately, since it also changes chess

Search, network and bindings:

- [ ] 10: impossible draws in upcoming_repetition()
- [ ] 12: selection of the network
- [ ] 13: transposition table key without an n-move rule
- [ ] 14: initialization of ffish.js
- [ ] 15: duplicate lookups in the move generator

Generalization:

- [ ] A: piece set for illegal drop mates
- [ ] B: drop regions per piece type
- [ ] C: promotion regions per piece type
- [ ] D: upcoming_repetition() without cuckoo tables
- [ ] E: parser helpers
- [ ] F to H: flip rule, moves depending on the square, walls for NNUE

## Patches

All patches apply to the reviewed state with `git apply`, each on its own.

| Patch | Content | State |
|---|---|---|
| `fixes-combined.diff` | findings 1 to 10 and 13, and the minor findings marked as in patch | built, symptoms gone; split it for pull requests |
| `network-selection.diff` | finding 12 | not tested with nets of variants or `nnue=yes`; a missing net now ends with an error instead of classical evaluation |
| `same-move-types.diff` | finding 15 | built, bench of chess, xiangqi, janggi and shogi identical; needs a proper speed measurement |
| `repetition-without-cuckoo.diff` | idea D | built, same bench; speed in chess and strength in fairy variants open; the cuckoo tables can be deleted in addition |
| `validate-fen.diff` | validate_fen (minor findings) | test.py not run |

## Earlier patches

Patches in `patches/earlier`, prepared in December 2026 and postponed until after v19. They all apply to
master b99ae3ae with `git apply`. Only the patches for issues and #1056 also apply to the reviewed state.

- [ ] `magics.diff`: smaller and faster magics, 22.6 -> 8.0 MB, +4 % speed without PEXT, grasshoppers on 8x8
  1 to 2.5 % slower. Conflicts with the reviewed state in the Makefile. Also run `git rm src/magic.h`. Draft of the message in `magics-commit-message.txt`.
- [ ] `profile-build-variants.diff`: `make profile-build variants="xiangqi janggi"`. Conflicts with the
  reviewed state in the Makefile.
- [ ] `prefetch-final-keys.diff`: ataxx about +8 % speed, most other variants +2 to 5 %. Measure it on a second
  CPU first. Conflicts with #1170 in do_move().
- [ ] `checks-and-walls.diff`: missing evasions and false checkmates in custom variants with a king and walls, wrong
  check counters with mobility regions, en passant next to hoppers. perft is 2 % slower, the search is not.
  Conflicts with the reviewed state in test.py.
- [ ] `pr-1056-rebased.diff`: rebase of #1056, checks of pseudo-royal pieces. First of the patches for issues.
- [ ] `issues-764-908-990.diff`: invalid positions with pseudo-royal pieces, atomic duck, pure hoppers.
- [ ] `issue-48.diff`: illegal pawn drop mates in the legal moves of pyffish.
- [ ] `issue-1054.diff`: mate of pseudo-royal pieces on the last move of the n-move rule.
- [ ] `issue-1044.diff`: cached king safety in variants with soldiers. Needs a match.
- [ ] `issue-307.diff`: asymmetric evaluation on boards other than 8x8. Overlaps with finding 6, use only one of them.

## 1. Top findings
| # | Category | Where | What and consequence | Status | Fix | When |
|---|---|---|---|---|---|---|
| 1 | bug | variant.cpp:1051 | sortofalmost keeps the chess net alias: the engine exits on `go` when a chess net is configured | RUN, fix tested, in patch | 1 line | v19 |
| 2 | eval | evaluate.cpp:123,430 | Mobility of R/B/Q is 0 above the 8x8 maximum: xiangqi, janggi, shogi, capablanca, grand | RUN, fix tested, in patch | 3 lines | v19 after a short match |
| 3 | eval | evaluate.cpp:631 | King safety is 0 after quiet drops (shogi family, torishogi), always in shatar | RUN, fix tested, in patch | 1 line | v19 after a short match |
| 4 | eval | evaluate.cpp:1730 | Xiangqi: evaluation changes sign when the halfmove clock passes 100 (UCCI/UCI_CYCLONE) | RUN, fix tested, in patch | 1 line | v19 |
| 5 | bug | movegen.cpp:51, position.cpp:2012, 2409 | Chess960 castling with the king on or beyond its target: board corruption in duck/atomicduck/atlantis, wrong right removed in opposite-castling | RUN, fix tested, in patch | 3 lines | v19 |
| 6 | eval | evaluate.cpp:384, 809, 1129 | Black's rank masks assume 8 ranks: White gets 0.6-0.8 pawns in grand, shako, opulent, tencubed | RUN, fix tested, in patch | ~10 lines | v19 or after |
| 7 | time | xboard.cpp:411 | `level N`: moves to go never count down, so much time stays unused | RUN, fix tested, in patch | 3 lines | v19 |
| 8 | eval | endgame.cpp:153 | No known win for K+chancellor/archbishop/amazon v K: almost and amazon underpromote to a rook | RUN, fix tested, in patch | 1 word | v19 |
| 9 | eval | pawns.cpp:144 | The 2019 merge 4e1f3f41 lost half of the backward pawn condition | READ + git, in patch | 1 line | after v19, needs a match |
| 10 | search | position.cpp:3576 | upcoming_repetition() claims impossible draws: nFoldRule = 0, must-capture, check counting | nFoldRule RUN, others RUN-R; fix tested, in patch | ~6 lines | nFoldRule part v19, rest after a match |
| 11 | memory | pyffish.cpp:571 | pyffish starts an engine it never uses: 135 instead of 40 MB, import 0.13 instead of 0.08 s | RUN, fix tested (test.py: 30 OK) | delete 3 lines | v19 or after |
| 12 | NNUE | engine.cpp:247, network.cpp:361 | Several nets in EvalFile: a missing net is reported as used, and atomicduck-* is taken for atomic | READ + RUN-R, fix tested by reviewer | ~15 lines | after v19 |
| 13 | search | position.h:1385 | TT key depends on rule50 without an n-move rule (shogi family, makruk, ataxx): entries lost every 8 plies | RUN (keys), fix tested, in patch | 1 condition | after v19, match |
| 14 | bindings | ffishjs.cpp:465 | ffish.js: variants() is empty before the first Board, set options are reset by the next Board | READ | ~15 lines | after v19 |
| 15 | speed | movegen.cpp:291 | Attacks and moves are looked up twice for pieces that capture as they move | READ; speed RUN-R | ~10 lines | after v19 |

## 2. Details
**1 sortofalmost.** It is built from `chess_variant()` without `->init()`, so `nnueAlias = "nn-"` survives although a chancellor is added (53248 v 45056 features). Repro: `setoption name EvalFile value /path/nn-foo.nnue`, `UCI_Variant sortofalmost`, `position startpos`, `go depth 2` -> exit code 1; `almost` plays on. I used a dummy file, the reviewer the real chess net. Builds with nnue=yes should hit this without any option, but that build was not made. It is the only shipped variant with a mismatching alias.

**2 Mobility.** `MobilityBonus[][4 * RANK_NB]` has only the chess entries, the rest is zero. Capablanca `9k/p4p3P/10/10/5R4/10/p8P/K9 w - - 0 1`: mobility 0.00/0.00. With a pawn on f7 that blocks the rook it is 0.22/0.77. With the fix the first position gives 0.32/0.84. So opening the last line costs the rook about 0.8 pawns in the endgame.

**3 King safety.** `pos.checkmate_value() != -VALUE_MATE` is meant as a test of the rule, but checkmate_value() (position.h:979-990) judges the current position. Without a checker it returns +MATE after each non-capturing drop or promotion, and always with shatarMateRule. Shogi `3gkg3/9/3+R1+B3/9/9/9/PPPPPPPP1/9/4K3[Pp] w - - 0 1`, `go depth 1 searchmoves P@i5`: 538, with the fix 746.

**4 Xiangqi clock.** The AXF rule postpones the draw by 20 plies, but the damping factor (100 - rule50) becomes negative. Repro: `ucicyclone`, UCI_Variant xiangqi, `position fen 3k5/9/9/p1p1p1p1p/9/9/P1P1P1P1P/9/9/R1B1K4 w - - 80 100 moves a0b0 d9e9 b0b1 e9e8 b1c1 e8e7 c1d1 e7e8 d1c1 e8e9 c1g1 e9f9 g1h1 f9f8 h1i1 f8f7 i1i0 f7e7 i0h0 e7d7 h0g0 d7d8 g0g1 d8e8`, `go depth 10`. Now: cp 0, g1c1 (repetition). With the fix: cp 886, g3g4.

**5 Chess960 castling.** All need UCI_Chess960.
- duck `4k3/8/8/8/8/8/8/6KR w H - 0 1`, perft 1: lists `g1h1,h1f1` (the duck on the castled rook) and not `g1h1,h1h1`.
- atlantis `1n4kr/8/8/8/8/8/8/N5KR w Hh - 0 1`, `go perft 3`, `d`: the knight on a1 is gone; 42269 nodes, correct 41187.
- opposite-castling `r5kr/8/8/8/8/8/8/R5KR w AHah - 0 1 moves g1h1`: Black keeps `h` instead of `a`.
In do_move() the local `to` has already been replaced by the king's target. Two perft lines for tests/perft.sh would cover this.

**6 Rank masks.** Space, outposts and the third rank for pawn pushes use Rank7BB, Rank6BB etc. for Black. The fully mirrored grand position `r8r/1nbqkcabn1/pppp2pppp/10/4pp4/4PP4/10/PPPP2PPPP/1NBQKCABN1/R8R[] w - - 0 1` evaluates to +0.92, with the fix 0.00. Smaller shifts exist on 6 ranks (losalamos, gardner). The masks are identical in chess.

**7 XBoard level.** `level 20 1 0`, 18 moves played, 20 s left for 2 moves: 1.2 s used, with the fix 11.5 s. Check that the count is right for your GUIs after `setboard`, which clears moveList.

**8 KXK.** `8/P7/8/8/4k3/8/8/4K3 w - - 0 1`, depth 4, 8, 10: almost and amazon play a7a8r. Lone king evaluation in almost: chancellor +11.6, rook +54.7. With `major_pieces()`: a7a8c and a7a8a.

**9 Backward pawns.** Parent 97796714 has `stoppers & (leverPush | blocked)`, parent a1319751 `leverPush | blocked`, the merge only `stoppers & blocked`. Pawns whose stop square is controlled by enemy pawns are therefore never backward. This changes the classical evaluation of all variants with pawns.

**10 Upcoming repetition.** Chess with nFoldRule = 0 and nMoveRule = 0, `7k/8/8/8/p1p1p1p1/PpPpPpPp/1P1P1P1P/K1B4R w - - 0 1`, depth 12: cp 0, with the fix 687. Shipped with nFoldRule = 0: kono, picaria, alapo, allqueenschess. In must-capture variants the move back can be illegal, and in n-check a checking move back changes the counter. In the reviewer's repetition-biased random games 5-17 % of the claims were false in antichess, giveaway and suicide.

**11 pyffish.** Delete `static Engine engine; engine.resize_threads(); engine.search_clear();` and the includes that become unused. set_option("Hash"/"Threads") then only stores the value, as in ffish.js.

**12 Net selection.** (a) verify() tests whether the current file name is a substring of the whole option, and a failed open keeps the old net. The engine then prints "NNUE evaluation using <old net>", but use_nnue() rejects it and the evaluation is classical. Fix: remember the selected file and test `evalFile.current != evalfilePath || var != v`. (b) The first file that starts with the variant name wins. Simple rule: prefer files where the name is followed by a non-alphanumeric character, otherwise use today's prefix rule. With (a), setups that silently played classical end with the existing error.

**13 TT key.** adjust_key50() changes the key every 8 plies from rule50 = 14 on. The condition `|| !n_move_rule()` keeps the shogi key constant (checked for 5, 20, 30).

**14 ffish.js.** The library is initialised only in Board::init() and load_variant_config(). set_option() resets `sfInitialized`, so the next Board calls UCI::init() and restores the defaults. setOptionInt/Bool assign through the implicit Option(bool) constructor and replace the option by a check option. Fix: one ensure_initialized() with a function-local static, called by all entry points; drop the flag; convert int/bool to string. emscripten was not available.

**15 Duplicate lookups.** In Bitboards::init_pieces() fill a PieceSet `SameMoveTypes` (same steps, slider and hopper for both modalities, no initial moves). In generate_moves(): `quiets = SameMoveTypes & Pt ? attacks : pos.moves_from(...)`; the king likewise. Reviewer's prototype on a noisy machine: chess about +2 % nps (-2.3 % instructions), xiangqi +3 %, janggi +5.6 %, shogi +1 %; bench identical in all built-in variants. Measure with a proper nps comparison.

## 3. Generalisation ideas, best first
**A. Piece set for illegal drop mates.** Replace `shogiPawnDropMateIllegal` by `dropMateIllegalTypes`; the rule reads `type_of(st->move) == DROP`, piece in the set, and the piece on `to` gives check. Enables "no drop mates" in bughouse/crazyhouse (#811), dropNoCheckmate of #1026, and the shogi rule for custom pawns. ini: `dropMateIllegalTypes = p` or `*`. About 25 lines, shorter than now; the old option stays as an alias. No cost, evaluated only at mates. Needs finding 3 first. Risk: as today the mate is scored as a loss, the move is not removed.

**B. Drop regions per piece type.** `dropRegion<Color><Piece>`, like mobilityRegion, derived in conclude(). Replaces three branches in drop_region() (position.h:722) for firstRankPawnDrops, promotionZonePawnDrops, sittuyinRookDrop. Enables pawn drop rules of #811, dropRegion of #1026, the drop part of #618. Closes a gap I confirmed: a custom pawn in a crazyhouse variant may be dropped on ranks 1 and 8 (Z@a1, Z@a8). About 40 lines, net near 0. Slightly faster for drop variants, 2-8 KB per Variant. NNUE, move encoding and SEE are not affected.

**C. Promotion regions per piece type.** `promotionRegion<Color><Piece>`. Together with the existing chained promotions (`promotedPieceType = a:c c:a`) this gives zonal pieces (#843) and #618: knight in one half, bishop in the other. About 45 lines, 12 places which all know the piece type. Cost in chess: one more array index. First make pseudo_legal() (position.cpp:1609) use the same condition as the generator for chained promotions.

**D. upcoming_repetition() without cuckoo tables.** When the keys match, search the moving piece directly with moves_from(). Covers all fairy pieces (today makruk misses about 1/3, capablanca 1/3, orda 44 % in biased games), removes about 45 lines and 768 KB. Chess node-identical in the reviewer's prototype; nps 2-5 % lower, but measured in an unsuitable build, so the speed is open. Needs nps and Elo tests.

**E. Parser helpers.** One function for options with White/Black/common spelling, one for `piece:value` lists. About -70 to -100 lines; every colour option gets all three spellings (#899), and rules that differ by colour (#786) become cheap. No run-time cost.

**F. Flip rule "attacked pieces" (Benedict).** About 8 lines on the existing flippedPieces code; needs PR #1041 for "no captures". Would replace PR #928.

**G. Moves that depend on the square (#996).** Editing the attack tables costs nothing at run time, but reverse lookups need a second table "who attacks this square". soldierPromotionRank and part of diagonalLines would then become data. About 120 lines added, 60 removed. Design only, not tested; C gives most of the benefit for less.

**H. Walls for NNUE.** Duck and other walls are invisible to the nets. A third feature layout, chosen by the size as today, would leave existing nets valid. About 40 lines, but the trainer needs it too; gain unknown.

Already possible without code: two kinds of pawns (#1008), triple step for custom pawns (`ifmR3`) including en passant.
Rejected: sending pawns through the general generator (#945, slows chess); king as pseudo-royal (#901, large); flying general as a check-only move (#842, more code); tame/iron pieces only through a capture matrix (#683, #606, check detection must know them too); Annan (#679), Andernach (#647), anti-king (#892), sittuyin placement order (#371): each breaks an assumption used everywhere.

## 4. What was found to be fine
- do/undo, keys, gives_check, FEN round trip, generation stages against full generation: random games in all variants (UBSan in the movegen harness) show nothing beyond the findings above.
- SEE: differs from an exact order in at most 1.1 % of non-trivial captures. No change needed.
- NNUE: incremental equals refreshed evaluation with random nets in the 261 of 264 variants that used the net; AVX512-VNNI, BMI2 and generic give identical results.
- Move notation round trips, Variant size (2.6 MB in total), startup of variants.ini.

## 5. Not reviewed
- Correctness of the AXF chasing rules, makruk counting rules and material counting; tbprobe internals; chess scale functions KRPKR to KBPKN; NUMA.
- About 125 definitions in variants.ini were not compared with published rules; the others only from memory.
- Not built or run: nnue=yes, 8x8-only, non-PEXT on its own, MSVC, 32 bit, NEON, universal binaries, emscripten, ThreadSanitizer. No real variant nets, no bughouse partner play. Makefile only skimmed, stockfish.yml not read.

## 6. Minor findings
Evaluation
- evaluate.cpp:1311: connect-n term ignores connectValue, so cfour-misere has the wrong sign (RUN, fix tested, in patch).
- evaluate.cpp:896: ThreatByMinor/ThreatByRook are 0 for fairy pieces; a knight attacking a chancellor counts 0.5-0.9 pawns less than one attacking a rook (RUN-R). Map fairy types to the nearest chess class by value, ~6 lines, needs a match.
- Material and pawn tables survive a variant change without `ucinewgame`; the patch for "TT on variant change" should call the full search_clear() (RUN-R).
- evaluate.cpp:515, 1613, 1716: the cornered bishop penalty uses a1/h1/a8/h8 on every board, wrong in capablanca/caparandom with Chess960 (RUN-R).
- endgame.cpp:212: the KPK bitbase is off in large-board builds: chess `k7/8/8/8/8/8/P7/K7 w` gives +1.00 (RUN). ~12 lines to index by 8x8 squares.
- psqt.cpp:36-312: PieceValue is written out four times, about -200 lines possible (READ-R, only by the reviewer).

Search
- Null move in connect four: off v on gave +141 =43 -106 at 10000 nodes/move (reviewer, about +42 Elo +-37). Candidate condition `!pos.enclosing_drop()`, untested. SUSPECTED.
- Exempting flag moves from pruning was tried by the reviewer: no gain in breakthrough, kingofthehill, racingkings.

Position, moves
- position.cpp:2597: undo_move() takes the pawn type of the wrong colour from the hand; a khans child with captures to hand crashes (RUN, fix tested, in patch; no shipped variant).
- pseudo_legal() accepts a non-promoting move of a custom pawn into a mandatory zone (berolina etc.), only reachable by a key collision (RUN-R).
- pseudo_legal() ignores promotionLimit with mandatory piece promotion, so such a TT move is skipped in that node (RUN-R, ini only).
- Walls plus shogi-style promotion: the wall always lands on a1 (RUN-R, ini only). Simplest fix: reject the combination in the parser.
- position.h:943: stalemate_value() repeats checked_pseudo_royals(), -28 lines (may overlap with PR #1056).
- do_move(): three nearly equal promotion blocks, about -45 lines. attacks_from()/moves_from() and the palace diagonals are duplicated, about -45 lines.
- bitboard: one `magics[type][square]` table instead of 14 named arrays, about -50 lines, speed neutral in a prototype; only after the "smaller magics" patch.
- Dead: find_drop_region, connect_horizontal/vertical/diagonal(), fast_attacks2().
- tripleStepRegion is used in variants.ini only by wildebeest and could be a custom pawn with `ifmR3`; built-in wolf also produces triple steps, check it first.

Variants, parser
- variant.cpp:2226: a blank at the end of an ini value silently changes the rule: `stalemateValue = loss ` gives cp 208 instead of mate 1 (RUN, fix tested, in patch).
- variant.cpp:2005: `doubleStep = true` has no effect in a child of a parent with `doubleStep = false` (perft 12 instead of 20, RUN). ~4 lines.
- remove_piece() leaves references in promotedPieceType etc.; replacing the gold in a minishogi child creates a piece that neither moves nor checks (RUN-R). Let `check` report types outside pieceTypes, ~8 lines.
- No check that castling files are on the board; the king can castle to a non-existent file (RUN-R, ini only). 3 lines.
- fastAttacksXiangqi/Janggi ignore mobility regions of rook, cannon, horse, soldier (RUN-R, ini only).
- `king = k` in a child resets kingType: a xiangqi child gets a chess king (RUN-R).
- Rules, from memory only: wildebeest lacks `stalemateValue = loss`; petty's start FEN is one field short (clock starts at 1); dobutsu probably needs nFoldRule 3.
- Docs: wallingRegion, castlingKingPieceWhite/Black, castlingRookPiecesWhite/Black undocumented; `check` calls the valid value `countingRule = cambodian` invalid.
- Check counters in a FEN read one digit: `3+10` becomes `3+1` (RUN-R).

Protocols, bindings
- validate_fen rejects the engine's own FENs with two en passant squares (wolf, wildebeest) and legal doublearmy FENs, does not check the width of the last rank, accepts `+g` for Black (RUN-R). Patch of about +21/-28 lines was made by the reviewer, not included.
- validate_fen accepts positions where the king can be captured; the reviewer saw a segfault afterwards in judkins in a harness. I could not reproduce the crash with `go perft 2` in the engine. SUSPECTED.
- UCI: after changing UCI_Variant without `position`, the old position stays (shogi then plays e2e4; RUN). 2-3 lines.
- ffishjs.cpp readGamePGN ignores a failed push_san() and continues with a wrong game, and prints every move to stdout (READ).
- USI: `gameover` is answered with "Unknown command"; `go mate` is not supported. UCCI: `bestmove (none)` instead of `nobestmove` (RUN-R, protocol from memory).
- XBoard: `hint` ends the search like draw/cores/memory; a general fix is to call stop() only when a move was recognised (RUN-R).
- SAN in kyotoshogi/micro: two promoted drops share `G@a1` (RUN-R).
- pyffish: one helper for parsing the arguments and building the position, about -60 to -80 lines; also removes small leaks on bad arguments.

NNUE
- `bench <variant>` always uses the classical evaluation, because a single FEN has an even index in "mixed" mode (benchmark.cpp:465; RUN-R). Relevant for profile builds and for anyone measuring a variant net. 1 line.
- UCI_Variant fischerandom/normal use the chess net without optimism and material blending (RUN-R); chess with UCI_Chess960 is not affected.
- About 250 unused lines in src/nnue (leb128, SIMD wrappers, content hashes, append_active_indices); they ease upstream merges.
