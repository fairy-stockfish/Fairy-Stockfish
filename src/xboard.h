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

#ifndef XBOARD_H_INCLUDED
#define XBOARD_H_INCLUDED

#include <algorithm>
#include <atomic>
#include <mutex>
#include <sstream>
#include <string>

#include "boardsizes.h"
#include "types.h"

namespace Stockfish {

class Position;

namespace XBoard {

/// StateMachine class maintains the states required by XBoard protocol

class StateMachine {
   public:
    StateMachine(Position& uciPos, StateListPtr& uciPosStates) :
        pos(uciPos),
        states(uciPosStates) {
        moveList        = std::deque<Move>();
        moveAfterSearch = false;
        playColor       = COLOR_NB;
        ponderMove      = MOVE_NONE;
        ponderHighlight = "";
        ponderClock     = 0;
        startPly        = 0;
    }
    void              go(Search::LimitsType searchLimits, bool ponder = false);
    void              ponder();
    void              start_pending_ponder();
    bool              stop(bool abort = true);
    void              finish();
    void              setboard(std::string fen = "");
    void              save(BoardSizes::State& state) const;  // for the other board size
    void              restore(const BoardSizes::State& state);
    void              do_move(Move m);
    void              undo_move();
    std::string       highlight(std::string square);
    void              process_command(std::string token, std::istringstream& is);
    std::atomic<bool> moveAfterSearch;  // The search is for our move, so not when pondering
    std::atomic<Move> ponderMove;
    std::atomic<int>  ponderThreads{0};  // Running threads of start_pending_ponder()

   private:
    std::mutex         mutex;
    Position&          pos;
    StateListPtr&      states;
    std::deque<Move>   moveList;
    Search::LimitsType limits;
    Color              playColor;
    std::string        ponderHighlight;
    TimePoint          ponderClock;  // Our clock at the start of the ponder search
    int                startPly;     // Ply at the start of the game
};

extern StateMachine* stateMachine;

}  // namespace XBoard

}  // namespace Stockfish

#endif  // #ifndef XBOARD_H_INCLUDED
