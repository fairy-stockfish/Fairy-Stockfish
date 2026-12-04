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

// C interface of the shared library for the NNUE trainer (make trainer-lib).
// Feature sets are named "GVN" or "GVN^" (factorized), optionally followed by
// options that override the automatic choice for the variant, e.g.
// "GVN^:symmetry=split,king_buckets=1,bucket=fill,flip=1".

#ifndef FSF_TRAINER_LIB_H_INCLUDED
#define FSF_TRAINER_LIB_H_INCLUDED

#if defined(_WIN32)
    #define FSF_EXPORT __declspec(dllexport)
#else
    #define FSF_EXPORT __attribute__((visibility("default")))
#endif

// A batch of positions. The feature arrays hold max_active_features entries
// per position, padded with index -1 and value 0.
struct SparseBatch {
    int    num_inputs;
    int    size;
    float* is_white;
    float* outcome;
    float* score;
    int    num_active_white_features;
    int    num_active_black_features;
    int    max_active_features;
    int*   white;
    int*   black;
    float* white_values;
    float* black_values;
    int*   psqt_indices;
    int*   layer_stack_indices;
};

extern "C" {

// Initializes the engine and selects the variant. variantsFile may be empty
// or the path of an ini file with variant definitions.
FSF_EXPORT bool        fsf_init(const char* variant, const char* variantsFile);
FSF_EXPORT const char* fsf_last_error();

// The description of the feature set as JSON, or nullptr if it is invalid
FSF_EXPORT const char* fsf_schema(const char* featureSet);

// For each real feature, the virtual features it is factorized into (-1 for none)
FSF_EXPORT bool fsf_factor_table(const char* featureSet, int* out, int maxFactors);

// The initial PSQT values of the real features
FSF_EXPORT bool fsf_initial_psqt(const char* featureSet, float* out);

// The active features of a position, including the virtual ones
FSF_EXPORT bool fsf_position_features(const char* featureSet,
                                      const char* fen,
                                      int*        white,
                                      int*        numWhite,
                                      int*        black,
                                      int*        numBlack,
                                      int*        bucket,
                                      int*        whiteToMove);

// Batches of training data. filename may list several files separated by ';'.
FSF_EXPORT void*        create_sparse_batch_stream(const char* featureSet,
                                                   int         concurrency,
                                                   const char* filename,
                                                   int         batchSize,
                                                   bool        cyclic,
                                                   bool        filtered,
                                                   int         randomFenSkipping);
FSF_EXPORT void         destroy_sparse_batch_stream(void* stream);
FSF_EXPORT SparseBatch* fetch_next_sparse_batch(void* stream);
FSF_EXPORT void         destroy_sparse_batch(SparseBatch* batch);

// Checks the incremental feature updates in random games, returns the number of errors
FSF_EXPORT int fsf_check_incremental(const char* featureSet, int games, int plies, int seed);

// Checks that the features of mirrored feature sets are the same for both
// perspectives in positions with swapped colors, returns the number of errors
FSF_EXPORT int fsf_check_symmetry(const char* featureSet, int games, int plies, int seed);
}

#endif  // #ifndef FSF_TRAINER_LIB_H_INCLUDED
