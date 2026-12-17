#ifdef NDEBUG
#undef NDEBUG // Keep assert-based test checks active in Release configurations.
#endif

#include "../AtomicSaveFile.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
std::string Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    assert(input.good());
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(!input.bad());
    return bytes;
}
}  // namespace

int main() {
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("ootsplit-atomic-" + std::to_string(unique));
    std::filesystem::create_directories(dir);
    const auto file = dir / "file1.sav";

    {
        std::ofstream initial(file, std::ios::binary);
        initial << "old-save";
    }

    for (const auto point : {ootsplit::WriteFailurePoint::BEFORE_TEMP_WRITE,
                             ootsplit::WriteFailurePoint::AFTER_TEMP_SYNC,
                             ootsplit::WriteFailurePoint::BEFORE_REPLACE}) {
        const auto result = ootsplit::WriteFileAtomically(file, "not-committed", point);
        assert(result.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
        assert(Read(file) == "old-save");
    }

    for (const auto point : {ootsplit::WriteFailurePoint::AFTER_REPLACE,
                             ootsplit::WriteFailurePoint::BEFORE_DIRECTORY_SYNC,
                             ootsplit::WriteFailurePoint::BEFORE_READBACK,
                             ootsplit::WriteFailurePoint::READBACK_MISMATCH}) {
        const auto result = ootsplit::WriteFileAtomically(file, "indeterminate-save", point);
        assert(result.outcome == ootsplit::CommitOutcome::INDETERMINATE);
        assert(Read(file) == "indeterminate-save");
    }

    const auto committed = ootsplit::WriteFileAtomically(file, "committed-save");
    assert(committed.outcome == ootsplit::CommitOutcome::COMMITTED);
    assert(Read(file) == "committed-save");

    // Migration stages a current legacy image before attempting its split replacement.
    // A pre-replacement failure on the second step must leave the committed legacy image usable.
    const auto legacyStage = ootsplit::WriteFileAtomically(file, "latest-legacy-save");
    assert(legacyStage.outcome == ootsplit::CommitOutcome::COMMITTED);
    const auto splitFailure = ootsplit::WriteFileAtomically(
        file, "split-candidate", ootsplit::WriteFailurePoint::BEFORE_REPLACE);
    assert(splitFailure.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
    assert(Read(file) == "latest-legacy-save");

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(!ec);
    return 0;
}

