/*
  Fairy-Stockfish, a UCI chess variant playing engine derived from Stockfish
  Copyright (C) 2018-2026 Fabian Fichter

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

// Shared library for the NNUE trainer (variant-nnue-pytorch). It reads training
// data in the format of training_data.h and computes the input features with the
// feature code of the engine, so that trainer and engine cannot disagree on them.
// The batch interface is compatible with the data loader of the trainer.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <deque>
#include <map>
#include <set>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../apiutil.h"
#include "../bitboard.h"
#include "../evaluate.h"
#include "../movegen.h"
#include "../nnue/features/generic_variant.h"
#include "../piece.h"
#include "../position.h"
#include "../psqt.h"
#include "../types.h"
#include "../uci.h"
#include "../variant.h"
#include "trainer_lib.h"
#include "training_data.h"

using namespace Stockfish;
using namespace Stockfish::Eval::NNUE::Features;
using Stockfish::Eval::NNUE::FeatureIndexList;

namespace {

const Variant* gVariant = nullptr;
std::string    gVariantName;
std::string    gLastError;

// A feature set as named by the trainer: "GVN" or "GVN^" (factorized),
// optionally followed by options, e.g. "GVN^:symmetry=split,king_buckets=1"
struct FeatureSet {
    std::shared_ptr<const GvnLayout> layout;
    bool                             factorized   = false;
    int                              numVirtual   = 0;  // Real and virtual features
    int                              maxFactors   = 0;  // Virtual features per real feature
    int                              maxActive    = 0;  // Per perspective, including factors
    int                              sharedOffset = -1;
    int                              piecesOffset = -1;
    std::string                      error;

    // The virtual features of a real feature
    int factors(int f, int* out) const {
        int n = 0;
        if (!factorized)
            return n;
        const GvnLayout& l     = *layout;
        const int        local = f % l.halfDimensions;
        if (sharedOffset >= 0)
            out[n++] = sharedOffset + local;
        if (piecesOffset >= 0)
        {
            int p = local - l.offset[GVN_PIECES];
            if (p >= 0 && p < int(l.pieces->dimensions))
                out[n++] = piecesOffset + p % l.pieces->pieceIndices;
        }
        return n;
    }
};

int parse_option(const std::string& key, const std::string& value) {
    if (key == "symmetry")
        return value == "mirrored" ? GVN_MIRRORED
             : value == "tagged"   ? GVN_TAGGED
             : value == "split"    ? GVN_SPLIT
                                   : std::atoi(value.c_str());
    if (key == "bucket")
        return value == "material" ? GVN_BUCKET_MATERIAL
             : value == "fill"     ? GVN_BUCKET_FILL
             : value == "none"     ? GVN_BUCKET_NONE
                                   : std::atoi(value.c_str());
    return std::atoi(value.c_str());
}

FeatureSet make_feature_set(const std::string& name) {
    FeatureSet fs;
    if (!gVariant)
    {
        fs.error = "fsf_init has not been called";
        return fs;
    }

    std::string base = name.substr(0, name.find(':'));
    if (base != "GVN" && base != "GVN^")
    {
        fs.error = "Unknown feature set " + base;
        return fs;
    }
    fs.factorized = base == "GVN^";

    GvnOptions o = GvnOptions::automatic(gVariant);
    if (name.find(':') != std::string::npos)
    {
        std::stringstream ss(name.substr(name.find(':') + 1));
        for (std::string item; std::getline(ss, item, ',');)
        {
            auto eq = item.find('=');
            if (eq == std::string::npos)
                continue;
            std::string key = item.substr(0, eq), value = item.substr(eq + 1);
            if (value == "auto")
                continue;
            int v = parse_option(key, value);
            if (key == "symmetry")
                o.symmetry = std::uint8_t(v);
            else if (key == "king_buckets")
                o.kingBuckets = std::uint8_t(v);
            else if (key == "bucket")
                o.bucket = std::uint8_t(v);
            else if (key == "flip")
                o.flip = std::uint8_t(v);
            else if (key != "l1")
            {
                fs.error = "Unknown option " + key;
                return fs;
            }
        }
    }

    fs.layout = GvnLayout::get(gVariant, o);
    if (!fs.layout)
    {
        fs.error = o.kingBuckets && !gVariant->nnueLayouts[NNUE_LAYOUT_KING].king
                   ? "king_buckets=1 needs exactly one king per side"
                   : "The options do not fit the variant";
        return fs;
    }

    const GvnLayout& l = *fs.layout;
    fs.numVirtual      = l.dimensions;
    if (fs.factorized)
    {
        if (l.options.symmetry == GVN_SPLIT)
        {
            fs.sharedOffset = fs.numVirtual;
            fs.numVirtual += l.halfDimensions;
            fs.maxFactors++;
        }
        if (l.options.kingBuckets)
        {
            fs.piecesOffset = fs.numVirtual;
            fs.numVirtual += l.pieces->pieceIndices;
            fs.maxFactors++;
        }
    }

    // Upper bound of active features of one perspective
    const Variant* v = gVariant;
    int real = l.squares + (v->nnueUsePockets ? v->nnueMaxPieces : 0) + 4 + 1 + 2 * l.checksDepth
             + (l.has(GVN_GATES) ? 2 * l.squares : 0) + (l.has(GVN_PROMOTED) ? l.squares : 0) + 8;
    real         = std::min(real, int(Eval::NNUE::MaxActiveFeatures));
    fs.maxActive = real * (1 + fs.maxFactors);
    return fs;
}

// Whether the features of a position fit the feature set. Positions of training
// data can be anything, e.g. with more pieces in hand than the network can encode.
bool fits(const FeatureSet& fs, const Position& pos) {
    const GvnLayout& l = *fs.layout;
    // The engine does not use the network where it is not applicable, e.g. during setup phases
    if (!pos.nnue_applicable() || !GenericVariant::applicable(pos, l))
        return false;
    if (pos.nnue_use_pockets())
    {
        const int pocketDepth = 2 * (l.variant->maxFile + 1);
        int       inHand      = 0;
        for (Color c : {WHITE, BLACK})
            for (PieceSet ps = pos.piece_types(); ps;)
            {
                int n = pos.count_in_hand(c, pop_lsb(ps));
                if (n > pocketDepth)
                    return false;
                inHand += std::max(n, 0);
            }
        if (inHand > l.variant->nnueMaxPieces)
            return false;
    }
    return true;
}

// The number of pieces in the pockets of a FEN. Position::set() expects
// less than SQUARE_NB pieces of a type in hand, which FEN validation does not check.
int pocket_size(const std::string& fen, const Variant* v) {
    const std::string board = fen.substr(0, fen.find(' '));
    std::size_t       start = board.find('[');
    if (start == std::string::npos && std::count(board.begin(), board.end(), '/') > v->maxRank)
        start = board.rfind('/');
    if (start == std::string::npos)
        return 0;
    return int(std::count_if(board.begin() + start, board.end(),
                             [](char c) { return std::isalpha(static_cast<unsigned char>(c)); }));
}

// Whether a FEN is valid for the variant. The validation rejects some valid castling
// rights and en passant squares (e.g. with several rooks or en passant squares), which
// Position::set() checks itself, so the other fields are validated without them.
bool valid_fen(const std::string& fen) {
    FEN::FenValidation result = FEN::validate_fen(fen, gVariant, gVariant->chess960);
    if (result != FEN::FEN_INVALID_CASTLING_INFO && result != FEN::FEN_INVALID_EN_PASSANT_SQ)
        return result == FEN::FEN_OK;

    std::istringstream       ss(fen);
    std::vector<std::string> fields;
    for (std::string token; ss >> token;)
        fields.push_back(token);
    if (fields.size() < 4)
        return false;
    fields[2] = fields[3] = "-";
    std::string stripped;
    for (const std::string& field : fields)
        stripped += field + " ";
    stripped.pop_back();
    return FEN::validate_fen(stripped, gVariant, gVariant->chess960) == FEN::FEN_OK;
}

// The position of a FEN, if it is valid for the variant and fits the feature set
bool set_position(const FeatureSet& fs, Position& pos, StateInfo& st, const std::string& fen) {
    if (pocket_size(fen, gVariant) > std::min(gVariant->nnueMaxPieces, SQUARE_NB - 1)
        || !valid_fen(fen))
        return false;
    pos.set(gVariant, fen, gVariant->chess960, &st, nullptr);
    return fits(fs, pos);
}

// Features of a position for one perspective, including the virtual ones.
// Returns -1 if there are more than max.
int fill_features(const FeatureSet& fs, const Position& pos, Color perspective, int* out, int max) {
    FeatureIndexList active;
    GenericVariant::append_active_indices(pos, *fs.layout, perspective, active);
    if (int(active.size()) * (1 + fs.maxFactors) > max)
        return -1;
    int n = 0;
    for (auto idx : active)
    {
        out[n++] = int(idx);
        n += fs.factors(int(idx), out + n);
    }
    return n;
}

// A batch that owns its arrays
struct OwnedBatch: SparseBatch {
    OwnedBatch(const FeatureSet& fs, int n) {
        num_inputs                = fs.numVirtual;
        size                      = 0;
        max_active_features       = fs.maxActive;
        is_white                  = new float[n];
        outcome                   = new float[n];
        score                     = new float[n];
        white                     = new int[std::size_t(n) * max_active_features];
        black                     = new int[std::size_t(n) * max_active_features];
        white_values              = new float[std::size_t(n) * max_active_features];
        black_values              = new float[std::size_t(n) * max_active_features];
        psqt_indices              = new int[n];
        layer_stack_indices       = new int[n];
        num_active_white_features = num_active_black_features = 0;
        std::fill_n(white, std::size_t(n) * max_active_features, -1);
        std::fill_n(black, std::size_t(n) * max_active_features, -1);
        std::fill_n(white_values, std::size_t(n) * max_active_features, 0.0f);
        std::fill_n(black_values, std::size_t(n) * max_active_features, 0.0f);
    }

    ~OwnedBatch() {
        delete[] is_white;
        delete[] outcome;
        delete[] score;
        delete[] white;
        delete[] black;
        delete[] white_values;
        delete[] black_values;
        delete[] psqt_indices;
        delete[] layer_stack_indices;
    }

    // Adds a position. Returns false if it does not fit the network.
    bool add(const FeatureSet& fs, const Position& pos, const Training::Record& r) {
        if (!fits(fs, pos) || r.result < -1 || r.result > 1)
            return false;
        const std::size_t offset = std::size_t(size) * max_active_features;
        int               nw = fill_features(fs, pos, WHITE, white + offset, max_active_features);
        int               nb = fill_features(fs, pos, BLACK, black + offset, max_active_features);
        if (nw < 0 || nb < 0)
        {
            std::fill_n(white + offset, max_active_features, -1);
            std::fill_n(black + offset, max_active_features, -1);
            return false;
        }
        std::fill_n(white_values + offset, nw, 1.0f);
        std::fill_n(black_values + offset, nb, 1.0f);
        num_active_white_features += nw;
        num_active_black_features += nb;
        is_white[size]     = pos.side_to_move() == WHITE ? 1.0f : 0.0f;
        outcome[size]      = (r.result + 1.0f) / 2.0f;
        score[size]        = r.score;
        psqt_indices[size] = layer_stack_indices[size] = GenericVariant::bucket(pos, *fs.layout);
        size++;
        return true;
    }
};

// Reads records from files and turns them into batches with worker threads
class BatchStream {
   public:
    BatchStream(FeatureSet                      featureSet,
                int                             concurrency,
                const std::vector<std::string>& files,
                int                             size,
                bool                            cycle,
                bool                            filter,
                int                             randomFenSkipping) :
        fs(std::move(featureSet)),
        filenames(files),
        batchSize(size),
        cyclic(cycle),
        filtered(filter),
        skipProbability(randomFenSkipping ? double(randomFenSkipping) / (randomFenSkipping + 1)
                                          : 0.0),
        maxQueued(2 * std::size_t(std::max(concurrency, 1)) + 2) {
        open_next_file();
        // Workers may finish and decrement runningWorkers while others are started
        const int n    = std::max(concurrency, 1);
        runningWorkers = n;
        workers.reserve(std::size_t(n));
        for (int i = 0; i < n; ++i)
            workers.emplace_back([this, i] { work(i); });
    }

    ~BatchStream() {
        {
            std::unique_lock<std::mutex> lock(mutex);
            stop = true;
        }
        batchesCV.notify_all();
        spaceCV.notify_all();
        for (auto& t : workers)
            t.join();
        for (auto* b : batches)
            delete b;
    }

    OwnedBatch* next() {
        std::unique_lock<std::mutex> lock(mutex);
        batchesCV.wait(lock, [&] { return !batches.empty() || runningWorkers == 0; });
        if (batches.empty())
            return nullptr;
        OwnedBatch* b = batches.front();
        batches.pop_front();
        spaceCV.notify_one();
        return b;
    }

   private:
    void open_next_file() {
        while (fileIndex < filenames.size())
        {
            if (reader.open(filenames[fileIndex++]))
            {
                auto it = reader.get_header().find("variant");
                if (it != reader.get_header().end() && it->second != gVariantName)
                    std::cerr << "Warning: " << filenames[fileIndex - 1] << " is for variant "
                              << it->second << ", not " << gVariantName << std::endl;
                return;
            }
            std::cerr << "Cannot read training data " << filenames[fileIndex - 1] << std::endl;
        }
    }

    // Reads the records of the next batch. Returns false at the end of the data.
    bool read_records(std::vector<Training::Record>& records, std::mt19937_64& rng) {
        std::lock_guard<std::mutex> lock(readMutex);
        std::bernoulli_distribution skip(skipProbability);
        records.clear();
        Training::Record r;
        int              wraps = 0;
        while (int(records.size()) < batchSize)
        {
            if (!reader.read(r))
            {
                if (fileIndex < filenames.size())
                    open_next_file();
                else if (cyclic && !filenames.empty() && wraps++ < 2)
                {
                    fileIndex = 0;
                    open_next_file();
                }
                else
                    return !records.empty();
                continue;
            }
            if ((r.flags & Training::FLAG_SKIP) || std::abs(r.score) >= VALUE_NONE
                || (skipProbability > 0 && skip(rng)))
                continue;
            // Wrap around again only while records are found, else all are skipped
            wraps = 0;
            records.push_back(r);
        }
        return true;
    }

    void work(int id) {
        std::mt19937_64               rng(std::random_device{}() + id);
        std::vector<Training::Record> records;
        Position                      pos;
        StateInfo                     st;
        int                           emptyBatches = 0;

        while (true)
        {
            {
                std::unique_lock<std::mutex> lock(mutex);
                spaceCV.wait(lock, [&] { return stop || batches.size() < maxQueued; });
                if (stop)
                    break;
            }
            if (!read_records(records, rng))
                break;

            auto* batch = new OwnedBatch(fs, int(records.size()));
            for (const auto& r : records)
            {
                if (!set_position(fs, pos, st, r.fen))
                    continue;
                if (filtered)
                {
                    if (pos.checkers())
                        continue;
                    if (!r.move.empty())
                    {
                        std::string move = r.move;
                        Move        m    = UCI::to_move(pos, move);
                        if (m != Move::none() && pos.capture(m))
                            continue;
                    }
                }
                batch->add(fs, pos, r);
            }
            if (batch->size == 0)
            {
                delete batch;
                // A cyclic stream would read forever if all positions are discarded
                if (cyclic && ++emptyBatches >= 1000)
                {
                    std::cerr << "No usable positions in the training data" << std::endl;
                    break;
                }
                continue;
            }
            emptyBatches = 0;

            std::unique_lock<std::mutex> lock(mutex);
            batches.push_back(batch);
            batchesCV.notify_one();
        }

        std::unique_lock<std::mutex> lock(mutex);
        runningWorkers--;
        batchesCV.notify_all();
    }

    FeatureSet               fs;
    std::vector<std::string> filenames;
    std::size_t              fileIndex = 0;
    Training::Reader         reader;
    int                      batchSize;
    bool                     cyclic;
    bool                     filtered;
    double                   skipProbability;
    const std::size_t        maxQueued;  // Not workers.size(), which changes while workers start

    std::mutex               mutex, readMutex;
    std::condition_variable  batchesCV, spaceCV;
    std::deque<OwnedBatch*>  batches;
    std::vector<std::thread> workers;
    int                      runningWorkers = 0;
    bool                     stop           = false;
};

bool initialized = false;

// The FEN of a position with swapped colors and the board transformed like
// the board of the black perspective (see GvnOptions::flip), or an empty
// string if the FEN has fields that are not supported.
std::string mirrored_fen(const std::string& fen, const Variant* v, int flip) {
    std::istringstream       ss(fen);
    std::vector<std::string> fields;
    for (std::string token; ss >> token;)
        fields.push_back(token);
    if (fields.size() < 2)
        return std::string();

    auto swap_case = [](char c) {
        return std::islower(static_cast<unsigned char>(c))
               ? char(std::toupper(static_cast<unsigned char>(c)))
               : char(std::tolower(static_cast<unsigned char>(c)));
    };

    // Board as tokens per rank, empty strings for empty squares
    std::string                           board = fields[0], pocket;
    std::vector<std::vector<std::string>> ranks(1);
    for (std::size_t i = 0; i < board.size(); ++i)
    {
        char c = board[i];
        if (c == '[')
        {
            pocket = board.substr(i);
            break;
        }
        if (c == '/')
            ranks.emplace_back();
        else if (std::isdigit(static_cast<unsigned char>(c)))
        {
            int n = 0;
            while (i < board.size() && std::isdigit(static_cast<unsigned char>(board[i])))
                n = 10 * n + (board[i++] - '0');
            --i;
            ranks.back().insert(ranks.back().end(), n, std::string());
        }
        else if (c == '+' && i + 1 < board.size())
            ranks.back().push_back(std::string(1, c) + swap_case(board[++i]));
        else if (c == '~' && !ranks.back().empty())
            ranks.back().back() += c;
        else
            ranks.back().push_back(std::string(1, swap_case(c)));
    }
    if (int(ranks.size()) != v->maxRank + 1)
        return std::string();
    if (flip == 1 || flip == 2)
        std::reverse(ranks.begin(), ranks.end());
    std::string result;
    for (auto& rank : ranks)
    {
        if (flip == 2 || flip == 3)
            std::reverse(rank.begin(), rank.end());
        int empty = 0;
        for (const auto& token : rank)
        {
            if (token.empty())
            {
                empty++;
                continue;
            }
            if (empty)
                result += std::to_string(empty);
            empty = 0;
            result += token;
        }
        if (empty)
            result += std::to_string(empty);
        result += '/';
    }
    result.pop_back();
    for (char c : pocket)
        result += std::isalpha(static_cast<unsigned char>(c)) ? swap_case(c) : c;

    result += fields[1] == "w" ? " b" : " w";

    // Castling rights, swapping the sides if the board is flipped horizontally
    if (fields.size() > 2)
    {
        std::string castling;
        for (char c : fields[2])
        {
            if (c != '-' && c != 'K' && c != 'Q' && c != 'k' && c != 'q')
                return std::string();
            if (c != '-' && (flip == 2 || flip == 3))
                c = c == 'K' ? 'Q' : c == 'Q' ? 'K' : c == 'k' ? 'q' : 'k';
            castling += c == '-' ? c : swap_case(c);
        }
        result += " " + castling;
    }

    // En passant square
    if (fields.size() > 3)
    {
        const std::string& ep = fields[3];
        if (ep != "-")
        {
            if (ep.size() < 2 || !std::isalpha(static_cast<unsigned char>(ep[0])))
                return std::string();
            File f = File(ep[0] - 'a');
            Rank r = Rank(std::atoi(ep.c_str() + 1) - 1);
            if (flip == 1 || flip == 2)
                r = Rank(v->maxRank - r);
            if (flip == 2 || flip == 3)
                f = File(v->maxFile - f);
            result += " " + std::string(1, char('a' + f)) + std::to_string(r + 1);
        }
        else
            result += " -";
    }

    // Check counts are swapped, other fields are kept
    for (std::size_t i = 4; i < fields.size(); ++i)
    {
        auto plus = fields[i].find('+');
        result += " "
                + (plus != std::string::npos
                     ? fields[i].substr(plus + 1) + "+" + fields[i].substr(0, plus)
                     : fields[i]);
    }
    return result;
}

}  // namespace

extern "C" {

// Initializes the engine tables and selects the variant. The variants file
// may be empty or the path of an ini file with additional variants.
FSF_EXPORT bool fsf_init(const char* variant, const char* variantsFile) {
    if (!initialized)
    {
        pieceMap.init();
        variants.init();
        UCI::init(Options);
        Bitboards::init();
        Position::init();
        // Make the positions report their changes for the incremental updates
        Eval::useNNUE = true;
        initialized   = true;
    }

    if (variantsFile && *variantsFile)
    {
        std::ifstream file(variantsFile);
        if (!file)
        {
            gLastError = std::string("Cannot open ") + variantsFile;
            return false;
        }
        variants.parse_istream<false>(file);
        UCI::reset_variant_cache();
    }

    auto it = variants.find(variant);
    if (it == variants.end())
    {
        gLastError = std::string("Unknown variant ") + variant;
        return false;
    }
    gVariant     = it->second;
    gVariantName = variant;
    UCI::init_variant(gVariant);
    PSQT::init(gVariant);
    return true;
}

FSF_EXPORT const char* fsf_last_error() { return gLastError.c_str(); }

// The description of a feature set as JSON, or nullptr if it is invalid
FSF_EXPORT const char* fsf_schema(const char* featureSet) {
    static thread_local std::string json;
    FeatureSet                      fs = make_feature_set(featureSet);
    if (!fs.layout)
    {
        gLastError = fs.error;
        return nullptr;
    }
    json = fs.layout->json();
    json.pop_back();  // Extend the object
    std::ostringstream ss;
    ss << json << ", \"variant\": \"" << gVariantName << "\""
       << ", \"factorized\": " << (fs.factorized ? "true" : "false")
       << ", \"num_real_features\": " << fs.layout->dimensions
       << ", \"num_virtual_features\": " << fs.numVirtual << ", \"max_factors\": " << fs.maxFactors
       << ", \"max_active_features\": " << fs.maxActive << "}";
    json = ss.str();
    return json.c_str();
}

// Fills the virtual features of each real feature, maxFactors per feature, -1 for none
FSF_EXPORT bool fsf_factor_table(const char* featureSet, int* out, int maxFactors) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout || maxFactors < fs.maxFactors)
        return false;
    int buffer[8];
    for (int f = 0; f < fs.layout->dimensions; ++f)
    {
        int n = fs.factors(f, buffer);
        for (int i = 0; i < maxFactors; ++i)
            out[std::size_t(f) * maxFactors + i] = i < n ? buffer[i] : -1;
    }
    return true;
}

// Fills the initial PSQT values (piece values) of the real features
FSF_EXPORT bool fsf_initial_psqt(const char* featureSet, float* out) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout)
        return false;
    std::vector<int> values = GenericVariant::initial_psqt(*fs.layout, PieceValue[MG]);
    std::copy(values.begin(), values.end(), out);
    return true;
}

// The features of a position, e.g. to compare the evaluation of the trainer with the engine
FSF_EXPORT bool fsf_position_features(const char* featureSet,
                                      const char* fen,
                                      int*        white,
                                      int*        numWhite,
                                      int*        black,
                                      int*        numBlack,
                                      int*        bucket,
                                      int*        whiteToMove) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout)
        return false;
    Position  pos;
    StateInfo st;
    if (!set_position(fs, pos, st, fen))
        return false;
    *numWhite = fill_features(fs, pos, WHITE, white, fs.maxActive);
    *numBlack = fill_features(fs, pos, BLACK, black, fs.maxActive);
    if (*numWhite < 0 || *numBlack < 0)
        return false;
    *bucket      = GenericVariant::bucket(pos, *fs.layout);
    *whiteToMove = pos.side_to_move() == WHITE;
    return true;
}

// The batch stream interface of the data loader of the trainer.
// The filename may list several files separated by ';'.
FSF_EXPORT void* create_sparse_batch_stream(const char* featureSet,
                                            int         concurrency,
                                            const char* filename,
                                            int         batchSize,
                                            bool        cyclic,
                                            bool        filtered,
                                            int         randomFenSkipping) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout)
    {
        std::cerr << "Invalid feature set " << featureSet << ": " << fs.error << std::endl;
        return nullptr;
    }
    std::vector<std::string> files;
    std::stringstream        ss(filename);
    for (std::string f; std::getline(ss, f, ';');)
        if (!f.empty())
            files.push_back(f);

    return new BatchStream(std::move(fs), concurrency, files, batchSize, cyclic, filtered,
                           randomFenSkipping);
}

FSF_EXPORT void destroy_sparse_batch_stream(void* stream) {
    delete static_cast<BatchStream*>(stream);
}

FSF_EXPORT SparseBatch* fetch_next_sparse_batch(void* stream) {
    return static_cast<BatchStream*>(stream)->next();
}

// Plays random games and checks that the incremental feature updates (forward,
// backward and from cached states) match the features computed from scratch.
// Returns the number of mismatches; details are printed to stderr.
FSF_EXPORT int fsf_check_incremental(const char* featureSet, int games, int plies, int seed) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout)
        return -1;
    const GvnLayout& l = *fs.layout;
    std::mt19937     rng(seed);
    int              errors = 0;

    auto active = [&](const Position& pos, Color c) {
        FeatureIndexList list;
        GenericVariant::append_active_indices(pos, l, c, list);
        std::multiset<int> m;
        for (auto i : list)
        {
            if (int(i) >= l.dimensions)
            {
                errors++;
                std::cerr << "Feature " << i << " out of range " << l.dimensions << " in "
                          << pos.fen() << std::endl;
            }
            m.insert(int(i));
        }
        return m;
    };
    // Features are added and removed linearly, so the order of changes does not matter
    auto apply = [](const std::multiset<int>& m, const FeatureIndexList& removed,
                    const FeatureIndexList& added, bool& ok) {
        std::map<int, int> counts;
        for (int i : m)
            counts[i]++;
        for (auto i : removed)
            counts[int(i)]--;
        for (auto i : added)
            counts[int(i)]++;
        std::multiset<int> result;
        for (auto [i, n] : counts)
        {
            if (n < 0)
                ok = false;
            for (int k = 0; k < n; ++k)
                result.insert(i);
        }
        return result;
    };

    for (int g = 0; g < games; ++g)
    {
        Position              pos;
        std::deque<StateInfo> states(1);
        pos.set(gVariant, gVariant->startFen, gVariant->chess960, &states.back(), nullptr);
        if (!GenericVariant::applicable(pos, l))
            return -2;

        // Cached states per perspective and king square
        std::map<std::pair<int, int>, std::pair<Eval::NNUE::PieceState, std::multiset<int>>> caches;

        for (int ply = 0; ply < plies; ++ply)
        {
            MoveList<LEGAL> moves(pos);
            if (!moves.size() || pos.is_immediate_game_end())
                break;
            Move m = *(moves.begin() + rng() % moves.size());

            std::multiset<int> before[COLOR_NB] = {active(pos, WHITE), active(pos, BLACK)};
            DirtyPiece         dp;
            states.emplace_back();
            pos.do_move(m, states.back(), pos.gives_check(m), dp);
            if (!GenericVariant::applicable(pos, l))
                break;

            // The training data stores FENs, so the position of the FEN must have the same features
            // and pass the validation of the training data
            Position  fenPos;
            StateInfo fenSt;
            fenPos.set(gVariant, pos.fen(), gVariant->chess960, &fenSt, nullptr);
            if (!valid_fen(pos.fen()))
            {
                errors++;
                std::cerr << "Invalid FEN " << pos.fen() << std::endl;
            }

            for (Color c : {WHITE, BLACK})
            {
                std::multiset<int> after = active(pos, c);
                if (active(fenPos, c) != after)
                {
                    errors++;
                    std::cerr << "FEN round trip mismatch, perspective " << c << " in " << pos.fen()
                              << std::endl;
                }
                if (!GenericVariant::requires_refresh(l, dp, c, pos))
                {
                    Square           ksq = GenericVariant::king_square(pos, l, c);
                    FeatureIndexList removed, added;
                    GenericVariant::append_changed_indices(l, ksq, dp, c, removed, added, pos);
                    bool ok = true;
                    if (apply(before[c], removed, added, ok) != after || !ok)
                    {
                        errors++;
                        std::cerr << "Forward update mismatch, perspective " << c << " after "
                                  << UCI::move(pos, m) << " in " << pos.fen() << std::endl;
                    }
                    ok = true;
                    if (apply(after, added, removed, ok) != before[c] || !ok)
                    {
                        errors++;
                        std::cerr << "Backward update mismatch, perspective " << c << " after "
                                  << UCI::move(pos, m) << " in " << pos.fen() << std::endl;
                    }
                }

                // The refresh from a cached state
                Square ksq   = GenericVariant::king_square(pos, l, c);
                auto   key   = std::make_pair(int(c), int(ksq));
                auto   found = caches.find(key);
                if (found == caches.end())
                {
                    Eval::NNUE::PieceState empty;
                    std::memset(&empty, 0, sizeof(empty));
                    found = caches.emplace(key, std::make_pair(empty, std::multiset<int>())).first;
                }
                FeatureIndexList removed, added;
                GenericVariant::append_changed_indices(pos, l, c, found->second.first, removed,
                                                       added);
                bool ok              = true;
                found->second.second = apply(found->second.second, removed, added, ok);
                if (found->second.second != after || !ok)
                {
                    errors++;
                    std::cerr << "Cache refresh mismatch, perspective " << c << " in " << pos.fen()
                              << std::endl;
                    found->second.second = after;
                }
            }
        }
    }
    return errors;
}

// Plays random games and checks for a feature set that shares the weights of both
// perspectives (mirrored) that the features of the white perspective are the
// features of the black perspective in the position with swapped colors. Returns
// the number of mismatches, -1 for an invalid and -3 for a feature set that is not mirrored.
FSF_EXPORT int fsf_check_symmetry(const char* featureSet, int games, int plies, int seed) {
    FeatureSet fs = make_feature_set(featureSet);
    if (!fs.layout)
        return -1;
    const GvnLayout& l = *fs.layout;
    if (l.options.symmetry != GVN_MIRRORED)
        return -3;
    std::mt19937 rng(seed);
    int          errors = 0;

    auto active = [&](const Position& pos, Color c) {
        FeatureIndexList list;
        GenericVariant::append_active_indices(pos, l, c, list);
        return std::multiset<int>(list.begin(), list.end());
    };

    for (int g = 0; g < games; ++g)
    {
        Position              pos;
        std::deque<StateInfo> states(1);
        pos.set(gVariant, gVariant->startFen, gVariant->chess960, &states.back(), nullptr);

        for (int ply = 0; ply < plies; ++ply)
        {
            const std::string fen  = pos.fen();
            const std::string mfen = mirrored_fen(fen, gVariant, l.options.flip);
            if (!mfen.empty()
                && FEN::validate_fen(mfen, gVariant, gVariant->chess960) == FEN::FEN_OK)
            {
                Position  mpos;
                StateInfo st;
                mpos.set(gVariant, mfen, gVariant->chess960, &st, nullptr);
                if (GenericVariant::applicable(pos, l) && GenericVariant::applicable(mpos, l)
                    && (active(pos, WHITE) != active(mpos, BLACK)
                        || active(pos, BLACK) != active(mpos, WHITE)
                        || GenericVariant::bucket(pos, l) != GenericVariant::bucket(mpos, l)))
                {
                    errors++;
                    std::cerr << "Symmetry mismatch in " << fen << " and " << mfen << std::endl;
                }
            }

            MoveList<LEGAL> moves(pos);
            if (!moves.size() || pos.is_immediate_game_end())
                break;
            Move m = *(moves.begin() + rng() % moves.size());
            states.emplace_back();
            pos.do_move(m, states.back());
        }
    }
    return errors;
}

FSF_EXPORT void destroy_sparse_batch(SparseBatch* batch) { delete static_cast<OwnedBatch*>(batch); }

}  // extern "C"
