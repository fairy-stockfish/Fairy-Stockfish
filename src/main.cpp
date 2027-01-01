/*
  Stockfish, a UCI chess playing engine derived from Glaurung 2.1
  Copyright (C) 2004-2026 The Stockfish developers (see AUTHORS file)

  Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <iostream>

#include "bitboard.h"
#include "boardsizes.h"
#include "endgame.h"
#include "engine.h"
#include "position.h"
#include "psqt.h"
#include "search.h"
#include "syzygy/tbprobe.h"
#include "thread.h"
#include "tt.h"
#include "uci.h"
#include "tune.h"

#include "piece.h"
#include "variant.h"
#include "xboard.h"


using namespace Stockfish;

// Initializes the variants and options
static void init_build(int argc, char* argv[], const BoardSizes::Build* other) {

    otherBuild = other;

    // The 8x8 build of a binary with both board sizes is the first one to run
    if (!other || !IsLargeBoards)
        std::cout << engine_info() << std::endl;

    pieceMap.init();
    variants.init();
    Bitboards::init_squares();
    CommandLine::init(argc, argv);
    UCI::init(Options);
    Tune::init(Options);
}

// Runs the engine until it exits or the build with the other board size has to continue
static bool run_build(int argc, char* argv[], BoardSizes::State& state) {

    static bool initialized = false;
    if (!initialized)
    {
        PSQT::init(variants.find(Options["UCI_Variant"])->second);
        Bitboards::init();
        Position::init();
        Bitbases::init();
        Endgames::init();
        initialized = true;
    }

    // Take over the settings before the engine starts, so that it directly uses them
    if (!state.command.empty())
    {
        CurrentProtocol = Protocol(state.protocol);
        for (const auto& [name, value] : state.options)
            Options[name].set_value(value);
        Options["UCI_Variant"].set_combo(all_variants());
        Options["UCI_Variant"].set_default(state.variant);
        start_logger(state.options["Debug Log File"], true);
    }

    bool switchBuild;
    {
        UCIEngine uci(argc, argv);
        if (std::string(Options["NumaPolicy"]) != "auto")
            uci.get_engine().set_numa_config_from_option(Options["NumaPolicy"]);

        switchBuild = uci.loop(state);

        Threads.destroy();
        delete XBoard::stateMachine;
        XBoard::stateMachine = nullptr;
        mainEngine           = nullptr;
    }

    // Leave the memory, the tablebase files and the log file to the other build
    if (switchBuild)
    {
        Threads.setupStates.reset();
        TT.release();
        Tablebases::init("");
        start_logger("");
    }
    return switchBuild;
}

static void exit_build() {
    variants.clear_all();
    pieceMap.clear_all();
}

#ifdef UNIVERSAL_BINARY
static BoardSizes::Build build = {
  init_build,        run_build,         exit_build, board_size, [] { return variants.get_keys(); },
  load_own_variants, check_own_variants};
#endif

#ifdef UNIVERSAL_BINARY
namespace Stockfish {

int main(int argc, char* argv[]);  // silence 'no previous declaration'

__attribute__((used))  // keep main alive
#endif

int main(int argc, char* argv[]) {

#ifdef UNIVERSAL_BINARY
    if (argc == BoardSizes::GetBuild)
    {
        *reinterpret_cast<BoardSizes::Build**>(argv) = &build;
        return 0;
    }
#endif

    BoardSizes::State state;
    init_build(argc, argv, nullptr);
    run_build(argc, argv, state);
    exit_build();
    return 0;
}

#ifdef UNIVERSAL_BINARY
}  // namespace Stockfish

    #ifdef UNIVERSAL_NEEDS_MAIN_SHIM
int main(int argc, char* argv[]) { return Stockfish::main(argc, argv); }
    #endif
#endif
