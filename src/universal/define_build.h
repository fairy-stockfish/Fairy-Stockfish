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

// DEFINE_BUILD(x) defines the function entry_x(), which initializes and runs the build x.
// With BOTH_BOARD_SIZES this also includes the build x_lb for large boards.

#ifndef DEFINE_BUILD_H_INCLUDED
#define DEFINE_BUILD_H_INCLUDED

#ifdef __APPLE__
    // We locate each arch's initializer pointer array at runtime via getsectiondata().
    // Example name is "_i_sse41_popcnt", baseline build is just "_i_". The names of the
    // builds for large boards start with "_l_", since the length is limited to 16.
    #include <string>
    #include <mach-o/getsect.h>

extern "C" const struct mach_header_64 _mh_execute_header;

static void run_initializers(std::string build) {
    std::string prefix = "_i_";
    if (build.size() > 3 && build.substr(build.size() - 3) == "_lb")
    {
        prefix = "_l_";
        build.resize(build.size() - 3);
    }
    if (build.substr(0, 6) == "x86_64")
        build = build.size() > 6 ? build.substr(7) : "";

    unsigned long size = 0;
    auto**        fns  = reinterpret_cast<void (**)()>(
      getsectiondata(&_mh_execute_header, "__DATA", (prefix + build).c_str(), &size));
    for (unsigned long i = 0; i < size / sizeof(*fns); i++)
        fns[i]();
}

    #define DECLARE_BUILD(x) \
        namespace Stockfish_##x { \
            extern int main(int argc, char* argv[]); \
        } \
        static void init_##x() { run_initializers(#x); }
#else
    #define DECLARE_BUILD(x) \
        namespace Stockfish_##x { \
            extern int main(int argc, char* argv[]); \
        } \
        extern "C" void (*__start_##x##_init[])(void); \
        extern "C" void (*__stop_##x##_init[])(void); \
        static void init_##x() { \
            unsigned count = __stop_##x##_init - __start_##x##_init; \
            for (unsigned i = 0; i < count; i++) \
                __start_##x##_init[i](); \
        }
#endif

#ifdef BOTH_BOARD_SIZES
    #include "../boardsizes.h"

    #define DEFINE_BUILD(x) \
        DECLARE_BUILD(x) \
        DECLARE_BUILD(x##_lb) \
        int entry_##x(int argc, char* argv[]) { \
            BoardSizes::Build *small = nullptr, *large = nullptr; \
            init_##x(); \
            init_##x##_lb(); \
            Stockfish_##x::main(BoardSizes::GetBuild, reinterpret_cast<char**>(&small)); \
            Stockfish_##x##_lb::main(BoardSizes::GetBuild, reinterpret_cast<char**>(&large)); \
            return BoardSizes::run(*small, *large, argc, argv); \
        }
#else
    #define DEFINE_BUILD(x) \
        DECLARE_BUILD(x) \
        int entry_##x(int argc, char* argv[]) { \
            init_##x(); \
            return Stockfish_##x::main(argc, argv); \
        }
#endif

#endif  // #ifndef DEFINE_BUILD_H_INCLUDED
