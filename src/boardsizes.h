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

#ifndef BOARDSIZES_H_INCLUDED
#define BOARDSIZES_H_INCLUDED

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// Interface between the 8x8 and the largeboards build in a binary with both board
// sizes (largeboards=both). Both builds always know all variants that they support,
// and the 8x8 build is used for all variants that fit on its board. If a variant is
// selected that belongs to the other build, the active build hands over the options and
// the state of the protocol, and the other build executes the same command again.
//
// This is outside of the namespace Stockfish, since it is shared by the two builds,
// which are compiled with different names of that namespace.
namespace BoardSizes {

// What the other build needs to continue
struct State {
    // The command to be executed (again), empty for a normal start of the engine
    std::string command;
    // The engine only executes this command, which was given as arguments
    bool oneShot = false;

    // The variant that is selected by the command
    std::string variant;

    int                                protocol = 0;
    std::map<std::string, std::string> options;

    // XBoard
    int          playColor = 2;  // COLOR_NB
    std::int64_t time[2] = {}, inc[2] = {}, movetime = 0;
    int          movestogo = 0, depth = 0;
};

struct Build {
    // Initializes the variants and options, which is all that the other build needs
    void (*init)(int argc, char* argv[], const Build* other);
    // Runs the engine. Returns true if the other build has to continue with the state.
    bool (*run)(int argc, char* argv[], State& state);
    void (*exit)();

    // The larger one of the number of files and ranks, 0 if the variant is unknown
    int (*board_size)(const std::string& variant);
    std::vector<std::string> (*variants)();
    // Reads the content of a variant configuration
    void (*load_variants)(const std::string& config);
    void (*check_variants)(const std::string& config);
};

// The function main of a build returns its interface if it is called with this
// number of arguments, since it is the only symbol that is visible from outside.
constexpr int GetBuild = -1;

// Runs the engine with both builds, starting with the 8x8 build
inline int run(const Build& small, const Build& large, int argc, char* argv[]) {
    large.init(argc, argv, &small);
    small.init(argc, argv, &large);

    State        state;
    const Build* active = &small;
    while (active->run(argc, argv, state))
        active = active == &small ? &large : &small;

    small.exit();
    large.exit();
    return 0;
}

}  // namespace BoardSizes

namespace Stockfish {

// The build with the other board size, nullptr in binaries with a single board size
extern const BoardSizes::Build* otherBuild;

#ifdef LARGEBOARDS
constexpr bool IsLargeBoards = true;
#else
constexpr bool IsLargeBoards = false;
#endif

// Whether the binary supports large boards, be it by this or the other build
inline bool supports_large_boards() { return IsLargeBoards || otherBuild; }

// Set to the variant if a command selected a variant of the other build
extern std::string switchVariant;

// Requests to continue with the other build if the variant belongs to it.
// Returns whether this is the case.
bool switch_build_for(const std::string& variant);

int board_size(const std::string& variant);

// Functions for the variants of this build
void load_own_variants(const std::string& config);
void check_own_variants(const std::string& config);

// Functions for the variants of both builds
std::vector<std::string> all_variants();
void                     load_variants(const std::string& config);
void                     check_variants(const std::string& config);

// Returns the content of a configuration file. Pipes can only be read once,
// so the builds share the content instead of the path.
std::string read_config(const std::string& path);

}  // namespace Stockfish

#endif  // #ifndef BOARDSIZES_H_INCLUDED
