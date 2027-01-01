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

#include "boardsizes.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>

#include "uci.h"
#include "variant.h"

namespace Stockfish {

const BoardSizes::Build* otherBuild = nullptr;
std::string              switchVariant;

int board_size(const std::string& variant) {
    const auto it = variants.find(variant);
    return it == variants.end() ? 0
                                : std::max(int(it->second->maxFile), int(it->second->maxRank)) + 1;
}

bool switch_build_for(const std::string& variant) {
    if (!otherBuild)
        return false;

    // A configuration file can define a small variant with the name of a large one,
    // which is ignored by a build that knows the large one. Do the same here.
    const int  own = board_size(variant), others = otherBuild->board_size(variant);
    const bool isOther = IsLargeBoards ? own <= 8 && others : others > 8 || (!own && others);
    if (isOther)
        switchVariant = variant;
    return isOther;
}

std::vector<std::string> all_variants() {
    // The largeboards build knows all variants
    return !IsLargeBoards && otherBuild ? otherBuild->variants() : variants.get_keys();
}

template<bool DoCheck>
static void parse(const std::string& config) {
    // The messages about invalid configurations are left to the largeboards build
    const bool silent = otherBuild && !IsLargeBoards;
    if (silent)
        std::cerr.setstate(std::ios_base::failbit);

    std::istringstream ss(config);
    variants.parse_istream<DoCheck>(ss);

    if (silent)
        std::cerr.clear();
}

void load_own_variants(const std::string& config) {
    parse<false>(config);
    UCI::reset_variant_cache();
}

void check_own_variants(const std::string& config) { parse<true>(config); }

void load_variants(const std::string& config) {
    load_own_variants(config);
    if (otherBuild)
        otherBuild->load_variants(config);
}

void check_variants(const std::string& config) {
    if (otherBuild && !IsLargeBoards)
        otherBuild->check_variants(config);
    else
        check_own_variants(config);
}

std::string read_config(const std::string& path) {
    if (path.empty() || path == "<empty>")
        return "";
    std::ifstream file(path);
    if (!file.is_open())
        std::cerr << "Unable to open file " << path << std::endl;
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

}  // namespace Stockfish
