/**
 * @file fuzz_standalone_main.cpp
 * @brief Standalone corpus runner for LLVMFuzzerTestOneInput targets.
 *
 * Allows running any libFuzzer target against seed files or directories
 * without requiring libFuzzer runtime linkage (e.g. AppleClang, GCC, MSVC,
 * or AFL++ persistent/file-based harnesses).
 */

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

namespace {

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const auto size = file.tellg();
    if (size <= 0) {
        return {};
    }
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(buf.data()), size);
    return buf;
}

void run_input(const std::vector<uint8_t>& data) {
    LLVMFuzzerTestOneInput(data.data(), data.size());
}

void run_deterministic_mutations(const std::vector<uint8_t>& seed) {
    // Empty input
    const uint8_t empty = 0;
    LLVMFuzzerTestOneInput(&empty, 0);

    if (seed.empty()) {
        return;
    }

    // Truncations at boundary points
    for (size_t cut : {size_t{1}, size_t{2}, size_t{3}, size_t{4}, size_t{8},
                       seed.size() / 2, seed.size() - 1}) {
        if (cut > 0 && cut < seed.size()) {
            LLVMFuzzerTestOneInput(seed.data(), cut);
        }
    }

    // Single-byte mutations across the seed
    std::vector<uint8_t> mutated = seed;
    const size_t stride = std::max<size_t>(1, seed.size() / 16);
    for (size_t i = 0; i < seed.size(); i += stride) {
        const uint8_t orig = mutated[i];
        for (uint8_t val : {uint8_t{0x00}, uint8_t{0x0B}, uint8_t{0x0D},
                            uint8_t{0x1C}, uint8_t{0x7C}, uint8_t{0xFF}}) {
            mutated[i] = val;
            run_input(mutated);
        }
        mutated[i] = orig;
    }
}

}  // namespace

int main(int argc, char** argv) {
    size_t files_executed = 0;

    if (argc < 2) {
        // Basic smoke run with empty and minimal inputs
        const uint8_t empty = 0;
        LLVMFuzzerTestOneInput(&empty, 0);
        const std::string minimal = "MSH|^~\\&|A|B|C|D|20260101||ADT^A01|1|P|2.5\r";
        LLVMFuzzerTestOneInput(reinterpret_cast<const uint8_t*>(minimal.data()),
                               minimal.size());
        std::cout << "fuzz_standalone: smoke check passed (no corpus args)\n";
        return 0;
    }

    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path target(argv[i]);
        if (!std::filesystem::exists(target)) {
            std::cerr << "fuzz_standalone: path not found: " << target << "\n";
            return 1;
        }

        if (std::filesystem::is_directory(target)) {
            for (const auto& entry :
                 std::filesystem::recursive_directory_iterator(target)) {
                if (!entry.is_regular_file()) {
                    continue;
                }
                auto data = read_file(entry.path());
                run_input(data);
                run_deterministic_mutations(data);
                ++files_executed;
            }
        } else if (std::filesystem::is_regular_file(target)) {
            auto data = read_file(target);
            run_input(data);
            run_deterministic_mutations(data);
            ++files_executed;
        }
    }

    std::cout << "fuzz_standalone: executed " << files_executed
              << " corpus file(s) with mutations\n";
    return 0;
}
