// Test driver for the trainer library (make trainer-lib), see tests/trainer_lib.sh
//   driver incr <variants.ini> <games> <plies> <variant>...
//   driver sym <variants.ini> <games> <plies> <variant>...
//   driver stream <variants.ini> <variant> <feature set> <files> <threads> <batch size> [cyclic]
//     (a cyclic stream is read for at most 100 batches)

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "trainer_lib.h"

int main(int argc, char** argv) {
    if (argc < 5)
        return 2;
    const std::string mode = argv[1];
    const char*       ini  = argv[2];

    if (mode == "incr" || mode == "sym")
    {
        const int                games = std::atoi(argv[3]), plies = std::atoi(argv[4]);
        std::vector<std::string> sets = {"GVN", "GVN^"};
        if (mode == "incr")
            for (const char* symmetry : {"mirrored", "tagged", "split"})
                for (int kb : {0, 1})
                    for (int flip : {0, 1, 2, 3})
                        for (const char* bucket : {"material", "fill"})
                            sets.push_back(std::string(kb ? "GVN^" : "GVN") + ":symmetry="
                                           + symmetry + ",king_buckets=" + std::to_string(kb)
                                           + ",flip=" + std::to_string(flip) + ",bucket=" + bucket);
        else
            for (int flip : {0, 1, 2, 3})
                sets.push_back("GVN:symmetry=mirrored,flip=" + std::to_string(flip));

        int errors = 0;
        for (int i = 5; i < argc; ++i)
        {
            if (!fsf_init(argv[i], i == 5 ? ini : ""))
            {
                std::printf("%s: %s\n", argv[i], fsf_last_error());
                errors++;
                continue;
            }
            for (const std::string& fs : sets)
            {
                // -1: options do not fit the variant, -2: not applicable, -3: not mirrored
                int e = mode == "incr" ? fsf_check_incremental(fs.c_str(), games, plies, i)
                                       : fsf_check_symmetry(fs.c_str(), games, plies, i);
                if (e > 0)
                {
                    std::printf("%s %s: %d errors\n", argv[i], fs.c_str(), e);
                    errors += e;
                }
            }
        }
        std::printf("%s: %d errors\n", mode.c_str(), errors);
        return errors != 0;
    }

    if (mode == "stream" && argc >= 8)
    {
        if (!fsf_init(argv[3], ini))
            return 2;
        const bool cyclic = argc >= 9 && std::string(argv[8]) == "cyclic";
        void*      stream = create_sparse_batch_stream(argv[4], std::atoi(argv[6]), argv[5],
                                                       std::atoi(argv[7]), cyclic, false, 0);
        if (!stream)
            return 2;
        long positions = 0, batches = 0;
        while (SparseBatch* batch =
                 (!cyclic || batches++ < 100) ? fetch_next_sparse_batch(stream) : nullptr)
        {
            for (int k = 0; k < batch->size * batch->max_active_features; ++k)
                if (batch->white[k] >= batch->num_inputs || batch->black[k] >= batch->num_inputs)
                    return 3;
            positions += batch->size;
            destroy_sparse_batch(batch);
        }
        destroy_sparse_batch_stream(stream);
        std::printf("%s: %ld positions\n", argv[5], positions);
        return 0;
    }
    return 2;
}
