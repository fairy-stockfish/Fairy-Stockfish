#!/bin/bash
# verify protocol implementations

error()
{
  echo "protocol testing failed on line $1"
  exit 1
}
trap 'error ${LINENO}' ERR

echo "protocol testing started"

cat << EOF > uci.exp
   spawn ./stockfish
   send "uci\\n"
   expect "default chess"
   expect "uciok"
   # A pass ends the game if the last move was a pass, so the keys have to differ
   send "setoption name UCI_Variant value janggi\\n"
   foreach position {{startpos moves e2e2} {fen rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 1 1}} {
      send "position \$position\\n"
      send "d\\n"
      expect "Fen: rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 1 1"
      expect -re {Key: ([0-9A-F]+)} {lappend keys \$expect_out(1,string)}
   }
   if {[lindex \$keys 0] == [lindex \$keys 1]} {exit 1}
   send "quit\\n"
   expect eof
EOF

cat << EOF > ucicastling.exp
   # A configuration can be read from a pipe
   spawn bash -c "./stockfish load <(cat variants.ini)"
   send "uci\\n"
   expect "uciok"
   send "setoption name UCI_Variant value diana\\n"
   # The king can also move to its castling target square without castling, so
   # castling is printed as king captures rook, for both sides and at any ply
   send "position fen 3k1r/6/6/2p1p1/P1P1P1/2PKP1 w k - 0 1\\n"
   send "go depth 10\\n"
   expect "pv a2a3 d6f6"
   expect "bestmove a2a3 ponder d6f6"
   send "position fen 2pkp1/p1p1p1/2P1P1/6/6/3KNR w K - 0 1\\n"
   send "go depth 10 searchmoves e1f3\\n"
   expect "pv e1f3 a5a4 d1f1"
   send "quit\\n"
   expect eof
EOF

# Positions with different en passant squares have different keys
cat << EOF > uciepkeys.exp
   spawn ./stockfish
   send "setoption name UCI_Variant value berolina\\n"
   set keys {}
   foreach squares {- e5 e6 e5e6} {
      send "position fen 4k3/8/8/3P1P2/4p3/8/8/4K3 w - \$squares 0 1\\n"
      send "d\\n"
      expect -re {Fen: ([^\n\r]*)}
      expect -re {Key: ([0-9A-F]+)} {lappend keys \$expect_out(1,string)}
   }
   if {[llength [lsort -unique \$keys]] != 4} {exit 1}
   send "quit\\n"
   expect eof
EOF

cat << EOF > ucigatekeys.exp
   spawn ./stockfish
   send "setoption name UCI_Variant value seirawan\\n"
   set keys {}
   foreach moves {"" "moves g1f3 g8f6 f3g1 f6g8"} {
      send "position startpos \$moves\\n"
      send "d\\n"
      expect -re {Fen: ([^\n\r]*)}
      expect -re {Key: ([0-9A-F]+)} {lappend keys \$expect_out(1,string)}
   }
   if {[llength [lsort -unique \$keys]] != 2} {exit 1}
   send "quit\\n"
   expect eof
EOF

cat << EOF > ucci.exp
   spawn ./stockfish
   send "ucci\\n"
   expect "option UCI_Variant"
   expect "default xiangqi"
   expect "ucciok"
   send "quit\\n"
   expect eof
EOF

cat << EOF > usi.exp
   spawn ./stockfish
   send "usi\\n"
   expect "default shogi"
   expect "usiok"
   # The byoyomi counts even if the main time is given after it
   send "position startpos\\n"
   send "go byoyomi 100 btime 0 wtime 0\\n"
   expect "bestmove"
   send "quit\\n"
   expect eof
EOF

cat << EOF > ucicyclone.exp
   spawn ./stockfish
   send "uci\\n"
   expect "uciok"
   send "startpos\\n"
   send "d\\n"
   expect "rnbakabnr/9/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/9/RNBAKABNR w - - 0 1"
   send "quit\\n"
   expect eof
EOF

cat << EOF > ucicyclone2.exp
   spawn ./stockfish ucicyclone
   send "uci\\n"
   expect "uciok"
   send "position startpos\\n"
   send "d\\n"
   expect "rnbakabnr/9/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/9/RNBAKABNR w - - 0 1"
   send "quit\\n"
   expect eof
EOF

cat << EOF > xboard.exp
   spawn ./stockfish load variants.ini
   # A ponder search before the change of the protocol does not affect XBoard mode
   send "go ponder\\n"
   send "stop\\n"
   expect "bestmove"
   send "xboard\\n"
   send "protover 2\\n"
   expect "feature done=1"
   send "ping\\n"
   expect "pong"
   send "ping\\n"
   expect "pong"
   send "variant 3check-crazyhouse\\n"
   expect "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR\\\\\[] w KQkq - 3+3 0 1"
   send "variant normal\\n"
   send "force\\n"
   send "usermove e2e4\\n"
   send "remove\\n"
   send "usermove e7e5\\n"
   send "remove\\n"
   send "d\\n"
   expect "Fen: rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
   # The analysis continues if there is no move to take back
   send "analyze\\n"
   expect " e2e4"
   send "remove\\n"
   send "ping\\n"
   expect "pong"
   expect " e2e4"
   send "undo\\n"
   send "ping\\n"
   expect "pong"
   expect " e2e4"
   send "exit\\n"
   # The result is claimed if the expected move ends the game
   send "sd 6\\n"
   send "hard\\n"
   send "setboard 7k/8/6K1/8/8/8/R7/8 b - - 0 1\\n"
   send "go\\n"
   expect "Hint: a2a8"
   send "usermove a2a8\\n"
   expect "1-0 {White wins}"
   # A king move to the castling target square is not mistaken for the expected castling
   send "variant diana\\n"
   send "sd 10\\n"
   send "setboard 3k1r/6/6/2p1p1/P1P1P1/2PKP1 w k - 0 1\\n"
   send "go\\n"
   expect " a2a3 d6f6"
   expect "Hint: d6f6"
   send "usermove d6e6\\n"
   expect "move a3a4"
   # A setboard command after a pass is only treated as a pass if the position matches
   send "variant janggi\\n"
   send "force\\n"
   send "setboard rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 0 1\\n"
   send "undo\\n"
   send "d\\n"
   expect "Fen: rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR w - - 0 1"
   send "setboard rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 80 41\\n"
   send "d\\n"
   expect "Fen: rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 80 41"
   send "new\\n"
   send "variant janggi\\n"
   send "force\\n"
   send "setboard rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 10 6\\n"
   send "d\\n"
   expect "Fen: rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 10 6"
   # A pass is recognized if the halfmove clock differs
   send "setboard rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR w - - 13 10\\n"
   send "setboard rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 0 10\\n"
   send "d\\n"
   expect "Fen: rnba1abnr/4k4/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/4K4/RNBA1ABNR b - - 14 10"
   # The same position is set again if passing is illegal
   send "setboard 4k4/9/9/9/4R4/9/9/9/4K4/9 b - - 1 10\\n"
   send "setboard 4k4/9/9/9/4R4/9/9/9/4K4/9 b - - 18 10\\n"
   send "d\\n"
   expect "Fen: 4k4/9/9/9/4R4/9/9/9/4K4/9 b - - 18 10"
   # Commands with invalid parameters are ignored
   send "new\\n"
   send "force\\n"
   send "usermove e2e4\\n"
   send "holding \\[K\\] \\[k\\] bP\\n"
   send "undo\\n"
   send "d\\n"
   expect "Fen: rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
   send "sd 99\\n"
   send "level 0 0:01 0\\n"
   send "level x y z\\n"
   send "level 0 0:00x 0\\n"
   send "st x\\n"
   send "st 0x\\n"
   send "sd x\\n"
   send "time x\\n"
   send "go\\n"
   expect "move "
   # The search time can be a fraction of a second
   send "new\\n"
   send "force\\n"
   send "level 0 60 0\\n"
   send "st 0.5\\n"
   send "go\\n"
   expect "move "
   send "st 0.0005\\n"
   send "go\\n"
   expect "move "
   # A new game removes the depth limit
   send "new\\n"
   send "force\\n"
   send "level 0 60 0\\n"
   send "sd 1\\n"
   send "new\\n"
   send "force\\n"
   send "go\\n"
   expect {
      "move " {exit 1}
      -timeout 1 timeout {}
   }
   send "?\\n"
   expect "move "
   # The clock is used if less than a second is left
   send "new\\n"
   send "force\\n"
   send "level 0 60 0\\n"
   send "level 0 0:00 0\\n"
   send "time 50\\n"
   send "otim 50\\n"
   send "go\\n"
   expect "move "
   # A new game is a chess game unless a variant is selected
   send "variant capablanca\\n"
   send "new\\n"
   send "d\\n"
   expect "Fen: rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
   # Castling in Chess960
   send "variant fischerandom\\n"
   send "force\\n"
   send "setboard 4k3/8/8/8/8/8/8/R3K2R w HA - 0 1\\n"
   send "usermove O-O\\n"
   send "d\\n"
   expect "Fen: 4k3/8/8/8/8/8/8/R4RK1 b - - 1 1"
   send "setboard 4k3/8/8/8/8/8/8/R3K2R w HA - 0 1\\n"
   send "usermove O-O-O\\n"
   send "d\\n"
   expect "Fen: 4k3/8/8/8/8/8/8/2KR3R b - - 1 1"
   send "setboard 4k3/8/8/8/8/8/8/R3K2R w HA - 0 1\\n"
   send "usermove e1h1\\n"
   send "d\\n"
   expect "Fen: 4k3/8/8/8/8/8/8/R4RK1 b - - 1 1"
   send "quit\\n"
   expect eof
EOF

cat << EOF > xboardponder.exp
   spawn ./stockfish
   send "xboard\\n"
   send "protover 2\\n"
   expect "feature done=1"
   send "hard\\n"
   send "level 0 60 0\\n"
   send "go\\n"
   expect -re "\\n6 "
   send "?\\n"
   # The clock sent before a ponder hit is used, not the one before our last move
   expect -re {Hint: (\\w+)\\r}
   send "time 10\\n"
   send "usermove \$expect_out(1,string)\\n"
   expect -re "\\nmove "
   send "quit\\n"
   expect eof
EOF

cat << EOF > xboardbughouse.exp
   spawn ./stockfish
   send "xboard\\n"
   send "protover 2\\n"
   expect "feature done=1"
   send "variant bughouse\\n"
   send "level 0 60 0\\n"
   send "sd 6\\n"
   send "hard\\n"
   # Requests of the partner do not affect a ponder search
   send "go\\n"
   expect -re {Hint: (\\w+)\\r}
   set hint \$expect_out(1,string)
   send "ptell move h2h3\\n"
   expect "sorry, not possible"
   send "ptell go\\n"
   send "ptell move\\n"
   send "ping 1\\n"
   expect "pong 1"
   send "usermove \$hint\\n"
   expect -re "\\nmove "
   # A ponder search does not wait for a piece from the partner
   send "ptell otim 1000\\n"
   send "setboard 7k/8/5P2/8/8/6PP/5nPR/6BK\\[\\] w - - 0 1\\n"
   send "go\\n"
   expect "Hint: h8g8"
   expect -re "\\n6 "
   send "usermove h8h7\\n"
   send "ping 2\\n"
   expect "pong 2"
   send "force\\n"
   send "ping 3\\n"
   expect "pong 3"
   # The partner can end fast play with x, so that we wait for a piece
   send "ptell fast\\n"
   send "ptell x\\n"
   send "setboard 8/7k/5P2/8/8/6PP/5BPR/7K\\[\\] w - - 0 1\\n"
   send "go\\n"
   expect "tellics ptell fast"
   send "holding \\[Q\\] \\[\\]\\n"
   expect -re "\\nmove Q@g7"
   send "quit\\n"
   expect eof
EOF

for exp in uci.exp ucicastling.exp uciepkeys.exp ucigatekeys.exp ucci.exp usi.exp ucicyclone.exp ucicyclone2.exp xboard.exp xboardponder.exp xboardbughouse.exp
do
  echo "Testing $exp"
  timeout 5 expect $exp > /dev/null
  rm $exp
done

echo "protocol testing OK"
