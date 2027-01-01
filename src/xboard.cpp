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

#include <algorithm>
#include <chrono>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>

#include "engine.h"
#include "evaluate.h"
#include "misc.h"
#include "partner.h"
#include "search.h"
#include "thread.h"
#include "types.h"
#include "uci.h"
#include "perft.h"
#include "xboard.h"

namespace Stockfish {

namespace {

const Search::LimitsType analysisLimits = [] {
    Search::LimitsType limits;
    limits.infinite = 1;
    return limits;
}();

}  // namespace

namespace XBoard {

StateMachine* stateMachine = nullptr;

// go() starts the search for game play, analysis, or perft.

void StateMachine::go(Search::LimitsType searchLimits, bool ponder) {

    searchLimits.startTime = now();  // As early as possible!

    searchLimits.ponderMode = ponder;
    // The level command gives the moves per time control, not the moves left
    if (searchLimits.movestogo > 0)
        searchLimits.movestogo -= (pos.game_ply() - startPly) / 2 % searchLimits.movestogo;
    mainEngine->verify_networks();
    Threads.start_thinking(Options, pos, states, searchLimits);
}

// ponder() starts a ponder search. The caller has to hold the mutex
// of the state machine.

void StateMachine::ponder() {

    // In two-board variants the expected reply can be a virtual drop, i.e. the
    // drop of a piece that the opponent does not hold (yet). It can not be
    // played on the board, so do not ponder on it.
    if (pos.virtual_drop(ponderMove))
    {
        ponderMove = MOVE_NONE;
        return;
    }

    sync_cout << "Hint: " << UCI::move(pos, ponderMove) << sync_endl;
    ponderHighlight = highlight(UCI::square(pos, from_sq(ponderMove)));
    do_move(ponderMove);
    ponderMove  = MOVE_NONE;
    ponderClock = limits.time[pos.side_to_move()];
    go(limits, true);
}

// start_pending_ponder() starts the ponder search after a search that
// played a move. It runs in its own thread, since it is triggered by the
// main search thread when it becomes idle, and is serialized with the
// command processing so that both do not change the position or start a
// search at the same time.

void StateMachine::start_pending_ponder() {

    {
        std::lock_guard<std::mutex> lock(mutex);
        // The ponder search might have been started already by process_command()
        if (ponderMove.load() != MOVE_NONE)
            ponder();
    }
    --ponderThreads;  // The state machine can be deleted from now on
}

// stop() stops an ongoing search (if any)
// and does not print/apply a move if aborted.
// Returns whether a search for the engine's move was aborted.

bool StateMachine::stop(bool abort) {

    if (abort)
        Threads.abort = true;
    Threads.stop = true;
    Threads.main_thread()->wait_for_search_finished();
    // The search did not play its move if it was aborted
    bool aborted = abort && moveAfterSearch;
    // A pending ponder search is obsolete if the search was aborted
    if (abort)
    {
        ponderMove      = MOVE_NONE;
        moveAfterSearch = false;
    }
    // Ensure that current position does not get out of sync with GUI
    if (Threads.main_manager()->ponder)
    {
        assert(moveList.size());
        undo_move();
        Threads.main_manager()->ponder = false;
    }
    return aborted;
}

// finish() stops the search for good. A pending ponder search is not started anymore,
// so the state machine can be deleted afterwards.

void StateMachine::finish() {

    {
        std::lock_guard<std::mutex> lock(mutex);
        // In two-board variants a search only stops waiting for a piece from the
        // partner if it is aborted
        stop(pos.two_boards());
        ponderMove = MOVE_NONE;
    }
    while (ponderThreads.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// setboard() is called when engine receives the "setboard" XBoard command.

void StateMachine::setboard(std::string fen) {

    if (fen.empty())
        fen = variants.find(Options["UCI_Variant"])->second->startFen;

    states = StateListPtr(new std::deque<StateInfo>(1));  // Drop old and create a new one
    // Also drop the states that the last search still holds. Otherwise the
    // next do_move() would take them back and free the new ones, to which
    // the position points.
    Threads.setupStates.reset();
    moveList.clear();
    // The protocol position is not bound to a thread, since the threads are
    // recreated whenever the number of threads changes
    pos.set(variants.find(Options["UCI_Variant"])->second, fen, Options["UCI_Chess960"],
            &states->back(), nullptr);
    startPly = pos.game_ply();
}

void StateMachine::save(BoardSizes::State& state) const {
    state.playColor = playColor;
    for (Color c : {WHITE, BLACK})
    {
        state.time[c] = limits.time[c];
        state.inc[c]  = limits.inc[c];
    }
    state.movetime  = limits.movetime;
    state.movestogo = limits.movestogo;
    state.depth     = limits.depth;
}

void StateMachine::restore(const BoardSizes::State& state) {
    playColor = Color(state.playColor);
    for (Color c : {WHITE, BLACK})
    {
        limits.time[c] = state.time[c];
        limits.inc[c]  = state.inc[c];
    }
    limits.movetime  = state.movetime;
    limits.movestogo = state.movestogo;
    limits.depth     = state.depth;
}

// do_move() is called when engine needs to apply a move when using XBoard protocol.

void StateMachine::do_move(Move m) {

    // transfer states back
    if (Threads.setupStates.get())
        states = std::move(Threads.setupStates);

    if (m == MOVE_NONE)
        return;
    moveList.push_back(m);
    states->emplace_back();
    pos.do_move(m, states->back());
}

// undo_move() is called when the engine receives the undo command in XBoard protocol.

void StateMachine::undo_move() {

    // transfer states back
    if (Threads.setupStates.get())
        states = std::move(Threads.setupStates);

    pos.undo_move(moveList.back());
    states->pop_back();
    moveList.pop_back();
}

std::string StateMachine::highlight(std::string square) {
    Bitboard promotions = 0, captures = 0, quiets = 0;
    // Collect targets
    for (const auto& m : MoveList<LEGAL>(pos))
    {
        Square from = from_sq(m), to = to_sq(m);
        if (is_ok(from) && UCI::square(pos, from) == square && !is_pass(m))
        {
            if (type_of(m) == PROMOTION)
                promotions |= to;
            else if (pos.capture(m))
                captures |= to;
            else
            {
                if (type_of(m) == CASTLING && !pos.is_chess960())
                    to = make_square(to > from ? pos.castling_kingside_file()
                                               : pos.castling_queenside_file(),
                                     rank_of(from));
                quiets |= to;
            }
        }
    }
    // Generate color FEN
    int                emptyCnt;
    std::ostringstream ss;
    for (Rank r = pos.max_rank(); r >= RANK_1; --r)
    {
        for (File f = FILE_A; f <= pos.max_file(); ++f)
        {
            for (emptyCnt = 0;
                 f <= pos.max_file() && !((promotions | captures | quiets) & make_square(f, r));
                 ++f)
                ++emptyCnt;

            if (emptyCnt)
                ss << emptyCnt;

            if (f <= pos.max_file())
                ss << (promotions & make_square(f, r) ? "M"
                       : captures & make_square(f, r) ? "R"
                                                      : "Y");
        }

        if (r > RANK_1)
            ss << '/';
    }
    return ss.str();
}

/// StateMachine::process_command() processes commands of the XBoard protocol.

void StateMachine::process_command(std::string token, std::istringstream& is) {
    std::lock_guard<std::mutex> lock(mutex);

    // If the search that played the last move has a pending ponder search,
    // start it before processing the command, so that e.g. a ponder hit is
    // recognized. The search sets the ponder move right before it finishes.
    if (ponderMove.load() != MOVE_NONE)
    {
        Threads.main_thread()->wait_for_search_finished();
        if (ponderMove.load() != MOVE_NONE)
            ponder();
    }

    if (token == "protover")
    {
        std::string vars = "chess";
        for (std::string v : all_variants())
            if (v != "chess")
                vars += "," + v;
        sync_cout << "feature setboard=1 usermove=1 time=1 memory=1 smp=1 colors=0 draw=0 "
                  << "highlight=1 name=0 sigint=0 ping=1 myname=\"" << engine_info(false, true)
                  << "\" "
                  << "variants=\"" << vars << "\"" << Options << sync_endl;
        sync_cout << "feature done=1" << sync_endl;
    }
    else if (token == "accepted" || token == "rejected" || token == "post" || token == "nopost"
             || token == ".")
    {}
    else if (token == "hover" || token == "put")
    {}
    else if (token == "lift")
    {
        if (is >> token)
        {
            if (Threads.main_manager()->ponder)
            {
                if (token == UCI::square(pos, from_sq(moveList.back())))
                    sync_cout << "highlight " << ponderHighlight << sync_endl;
                else
                {
                    Move currentPonderMove = moveList.back();
                    stop();
                    sync_cout << "highlight " << highlight(token) << sync_endl;
                    // Restart ponder search with random guess
                    auto              moves = MoveList<LEGAL>(pos);
                    std::vector<Move> filteredMoves;
                    copy_if(moves.begin(), moves.end(), back_inserter(filteredMoves),
                            [&](const Move m) {
                                return is_ok(from_sq(m)) && UCI::square(pos, from_sq(m)) == token;
                            });
                    if (filteredMoves.size())
                    {
                        static PRNG rng(now());
                        ponderMove = filteredMoves.at(rng.rand<unsigned>() % filteredMoves.size());
                    }
                    else
                        ponderMove = currentPonderMove;
                    ponder();
                }
            }
            else
                sync_cout << "highlight " << highlight(token) << sync_endl;
        }
    }
    else if (token == "ping")
    {
        if (!(is >> token))
            token = "";
        sync_cout << "pong " << token << sync_endl;
    }
    else if (token == "new")
    {
        stop();
        // Other variants are selected by the variant command after this one
        if (Options["UCI_Variant"] != "chess")
        {
            if (switch_build_for("chess"))
                return;
            Options["UCI_Variant"].set_default("chess");
        }
        Search::clear();
        setboard();
        // play second by default
        playColor    = ~pos.side_to_move();
        limits.depth = 0;
        Threads.sit  = false;
        Partner.reset();
    }
    else if (token == "variant")
    {
        stop();
        if (is >> token)
        {
            if (switch_build_for(token))
                return;
            Options["UCI_Variant"] = token;
        }
        setboard();
    }
    else if (token == "force" || token == "result")
    {
        stop();
        playColor = COLOR_NB;
    }
    else if (token == "?")
    {
        if (!Threads.main_manager()->ponder)
            stop(false);
    }
    else if (token == "go")
    {
        stop();
        playColor       = pos.side_to_move();
        moveAfterSearch = true;
        go(limits);
    }
    else if (token == "level" || token == "st" || token == "sd" || token == "time"
             || token == "otim")
    {
        int num;
        // Zero would mean that there is no limit
        constexpr TimePoint MinTime = 1;
        // Checks that nothing follows a number, e.g. a unit
        const auto endOfNumber = [&is]() { return is.eof() || isspace(is.peek()); };
        if (token == "level")
        {
            int         movesToGo, minutes, seconds = 0;
            std::string baseTime;
            char        separator;
            // Increment, read as a real number of seconds. The protocol only
            // documents whole seconds here, but the clocks themselves are
            // exchanged in centiseconds via time/otim, so the increment is the
            // only part of a time control such as 10+0.1 that could not be
            // expressed.
            double inc;
            is >> movesToGo >> baseTime >> inc;
            // The base time is given as minutes or minutes:seconds
            std::istringstream ss(baseTime);
            // Keep the time control if a parameter is invalid
            if (is && endOfNumber() && ss >> minutes
                && (ss.eof() || (ss >> separator >> seconds && separator == ':' && ss.eof())))
            {
                limits.movestogo   = movesToGo;
                limits.movetime    = 0;
                limits.time[WHITE] = limits.time[BLACK] =
                  std::max(TimePoint(minutes * 60 + seconds) * 1000, MinTime);
                limits.inc[WHITE] = limits.inc[BLACK] = TimePoint(inc * 1000);
            }
        }
        else if (token == "st")
        {
            double seconds;
            if (is >> seconds && endOfNumber())
            {
                limits.movetime    = std::max(TimePoint(seconds * 1000), MinTime);
                limits.time[WHITE] = limits.time[BLACK] = 0;
            }
        }
        else if (!(is >> num && endOfNumber()))
        {}
        else if (token == "sd")
            limits.depth = num;
        // Note: time/otim are in centi-, not milliseconds
        else if (token == "time")
        {
            Color us = playColor != COLOR_NB ? playColor : pos.side_to_move();
            if (limits.time[us])
                limits.time[us] = std::max(TimePoint(num) * 10, MinTime);
        }
        else if (token == "otim")
        {
            Color them = playColor != COLOR_NB ? ~playColor : ~pos.side_to_move();
            if (limits.time[them])
                limits.time[them] = std::max(TimePoint(num) * 10, MinTime);
        }
    }
    else if (token == "setboard")
    {
        stop();
        std::string fen;
        std::getline(is >> std::ws, fen);
        // Check if setboard actually indicates a passing move
        // to avoid unnecessarily clearing the move history
        if (pos.pass(~pos.side_to_move()))
        {
            StateInfo st;
            Position  p;
            p.set(pos.variant(), fen, pos.is_chess960(), &st, pos.this_thread());
            Move        m;
            std::string passMove = "@@@@";
            if ((m = UCI::to_move(pos, passMove)) != MOVE_NONE)
                do_move(m);
            // Apply setboard if passing is illegal or does not lead to a match. The key of the state
            // does not depend on the halfmove clock, which GUIs might count differently.
            if (m == MOVE_NONE || pos.state()->key != p.state()->key
                || pos.game_ply() != p.game_ply())
                setboard(fen);
        }
        else
            setboard(fen);
        // Winboard sends setboard after passing moves
        if (Options["UCI_AnalyseMode"])
            go(analysisLimits);
        else if (pos.side_to_move() == playColor)
        {
            moveAfterSearch = true;
            go(limits);
        }
    }
    else if (token == "cores")
    {
        stop();
        if (is >> token)
            Options["Threads"] = token;
    }
    else if (token == "memory")
    {
        stop();
        if (is >> token)
            Options["Hash"] = token;
    }
    else if (token == "hard" || token == "easy")
    {
        // The search reads the option, so stop it before changing it,
        // and restart it afterwards (as for the option command). Nothing
        // to do if it is unchanged, e.g. a repeated "hard" must not end pondering.
        if (bool(Options["Ponder"]) != (token == "hard"))
        {
            bool thinking     = stop();
            Options["Ponder"] = std::string(token == "hard" ? "true" : "false");
            if (Options["UCI_AnalyseMode"])
                go(analysisLimits);
            else if (thinking)
            {
                moveAfterSearch = true;
                go(limits);
            }
        }
    }
    else if (token == "option")
    {
        std::string name, value;
        is.get();
        std::getline(is, name, '=');
        std::getline(is, value);
        if (Options.count(name))
        {
            // The search reads the options, so stop it before changing one,
            // and restart it afterwards to continue with the new value
            bool thinking = stop();
            if (Options[name].get_type() == "check")
                value = value == "1" ? "true" : "false";
            if (&Options[name] == &Options["UCI_Variant"] && switch_build_for(value))
                return;
            Options[name] = value;
            if (Options["UCI_AnalyseMode"])
                go(analysisLimits);
            else if (thinking)
            {
                moveAfterSearch = true;
                go(limits);
            }
        }
    }
    else if (token == "analyze")
    {
        stop();
        Options["UCI_AnalyseMode"] = std::string("true");
        go(analysisLimits);
    }
    else if (token == "exit")
    {
        stop();
        Options["UCI_AnalyseMode"] = std::string("false");
    }
    else if (token == "undo" || token == "remove")
    {
        const size_t count    = token == "undo" ? 1 : 2;
        bool         thinking = stop();
        // Without enough moves the command is ignored, so continue the search then
        if (moveList.size() >= count)
        {
            for (size_t i = 0; i < count; ++i)
                undo_move();
            thinking = false;
        }
        if (Options["UCI_AnalyseMode"])
            go(analysisLimits);
        else if (thinking)
        {
            moveAfterSearch = true;
            go(limits);
        }
    }
    // Bughouse commands
    else if (token == "partner")
        Partner.parse_partner(is);
    else if (token == "ptell")
    {
        Partner.parse_ptell(is, pos);
        // play move requested by partner
        // Partner.moveRequested can only be set if search was successfully aborted
        if (moveAfterSearch && Partner.moveRequested)
        {
            assert(Threads.abort);
            stop();
            sync_cout << "move " << UCI::move(pos, Partner.moveRequested) << sync_endl;
            do_move(Partner.moveRequested);
            moveAfterSearch       = false;
            Partner.moveRequested = MOVE_NONE;
        }
    }
    else if (token == "holding")
    {
        // The command is ignored in variants without pieces in hand
        const bool hasHoldings = pos.fen().find(']') != std::string::npos;
        const bool thinking    = hasHoldings && stop();
        // holding [<white>] [<black>] <color><piece>
        std::string white_holdings, black_holdings;
        if (hasHoldings && std::getline(is, token, '[') && std::getline(is, white_holdings, ']')
            && std::getline(is, token, '[') && std::getline(is, black_holdings, ']'))
        {
            std::string fen;
            char        color, pieceType;
            // Use the obtained holding if available to avoid race conditions
            if (is >> color && is >> pieceType)
            {
                fen = pos.fen();
                fen.insert(fen.find(']'), 1,
                           toupper(color) == 'B' ? tolower(pieceType) : toupper(pieceType));
            }
            else
            {
                std::transform(black_holdings.begin(), black_holdings.end(), black_holdings.begin(),
                               ::tolower);
                fen = pos.fen(false, false, 0, white_holdings + black_holdings);
            }
            // The game continues, so keep its start
            const int ply = startPly;
            setboard(fen);
            startPly = ply;
        }
        // restart search
        if (thinking)
        {
            moveAfterSearch = true;
            go(limits);
        }
    }
    // Additional custom non-XBoard commands
    else if (token == "perft")
    {
        stop();
        Depth depth;
        is >> depth;
        perft(pos, depth);
    }
    else if (token == "d")
        sync_cout << pos << sync_endl;
    else if (token == "eval")
        mainEngine->trace_eval();
    // Move strings and unknown commands
    else
    {
        bool isMove = false;

        if (token == "usermove")
        {
            is >> token;
            isMove = true;
        }

        // Handle pondering
        if (Threads.main_manager()->ponder)
        {
            assert(moveList.size());
            // The ponder search starts before the GUI sends the clock after our last move.
            // The time management uses less than 90% of the clock, so the search can go on
            // if at least that much is left. Otherwise search again with the current clock.
            if (token == UCI::move(pos, moveList.back())
                && limits.time[pos.side_to_move()] >= ponderClock * 9 / 10)
            {
                // ponderhit
                moveAfterSearch                = true;
                Threads.main_manager()->ponder = false;
                return;
            }
        }
        stop(false);
        // The search might have finished and set a ponder move while we were
        // waiting for it. It is obsolete, since the position changes now.
        ponderMove = MOVE_NONE;

        // Apply move
        Move m;
        if ((m = UCI::to_move(pos, token)) != MOVE_NONE)
            do_move(m);
        else
            sync_cout << (isMove ? "Illegal move: " : "Error (unknown command): ") << token
                      << sync_endl;

        // Restart search if applicable
        if (Options["UCI_AnalyseMode"])
            go(analysisLimits);
        else if (pos.side_to_move() == playColor)
        {
            moveAfterSearch = true;
            go(limits);
        }
    }
}

}  // namespace XBoard

}  // namespace Stockfish
