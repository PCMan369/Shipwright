#include "AtomicSaveFile.h"

#include <cstdio>
#include <cerrno>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#elif !defined(__SWITCH__) && !defined(__WIIU__)
#include <fcntl.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/fcntl.h>
#endif
#endif

namespace ootsplit {
namespace {

CommitResult NotCommitted(std::string detail) { return {CommitOutcome::NOT_COMMITTED, std::move(detail)}; }
CommitResult Indeterminate(std::string detail) { return {CommitOutcome::INDETERMINATE, std::move(detail)}; }

bool ReadBackMatches(const std::filesystem::path& path, const std::string& expected) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    const std::string actual((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return !input.bad() && actual == expected;
}

}  // namespace

CommitResult WriteFileAtomically(const std::filesystem::path& destination, const std::string& contents,
                                 WriteFailurePoint failurePoint) {
#if defined(__SWITCH__) || defined(__WIIU__)
    (void)destination;
    (void)contents;
    (void)failurePoint;
    return NotCommitted("atomic replacement is not implemented for Switch/Wii U in this checkpoint");
#else
    std::filesystem::path temporary = destination;
    temporary += ".temp";

    if (failurePoint == WriteFailurePoint::BEFORE_TEMP_WRITE) {
        return NotCommitted("injected failure before temporary-file write");
    }

#ifdef _WIN32
    FILE* file = _wfopen(temporary.c_str(), L"wb");
#else
    FILE* file = std::fopen(temporary.c_str(), "wb");
#endif
    if (file == nullptr) return NotCommitted("could not open temporary save file");

    bool ok = std::fwrite(contents.data(), 1, contents.size(), file) == contents.size() && std::fflush(file) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(file)) == 0;
#elif defined(__APPLE__) && defined(F_FULLFSYNC)
    const int fullSyncResult = ::fcntl(::fileno(file), F_FULLFSYNC);
    ok = ok && (fullSyncResult == 0 || ((errno == EINVAL || errno == ENOTSUP) && ::fsync(::fileno(file)) == 0));
#else
    ok = ok && ::fsync(::fileno(file)) == 0;
#endif
    if (failurePoint == WriteFailurePoint::AFTER_TEMP_SYNC) ok = false;
    const bool closeOk = std::fclose(file) == 0;
    ok = ok && closeOk;
    if (!ok) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        return NotCommitted("temporary save file write/flush/sync failed");
    }

    if (failurePoint == WriteFailurePoint::BEFORE_REPLACE) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        return NotCommitted("injected failure before atomic replacement");
    }

#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        return NotCommitted("MoveFileExW replacement failed");
    }
#else
    std::error_code replaceError;
    std::filesystem::rename(temporary, destination, replaceError);
    if (replaceError) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        return NotCommitted("atomic rename failed: " + replaceError.message());
    }
#endif

    if (failurePoint == WriteFailurePoint::AFTER_REPLACE) {
        return Indeterminate("replacement occurred; injected post-replacement failure");
    }

#ifndef _WIN32
    if (failurePoint == WriteFailurePoint::BEFORE_DIRECTORY_SYNC) {
        return Indeterminate("replacement occurred; injected parent-directory sync failure");
    }
    const std::filesystem::path parent = destination.has_parent_path() ? destination.parent_path() : ".";
    int directoryFd = ::open(parent.c_str(), O_RDONLY
#ifdef O_DIRECTORY
                             | O_DIRECTORY
#endif
    );
    if (directoryFd < 0) return Indeterminate("replacement occurred; parent directory could not be opened for sync");
    const int syncResult = ::fsync(directoryFd);
    const int closeResult = ::close(directoryFd);
    if (syncResult != 0 || closeResult != 0) {
        return Indeterminate("replacement occurred; parent-directory sync/close failed");
    }
#else
    if (failurePoint == WriteFailurePoint::BEFORE_DIRECTORY_SYNC) {
        // Windows uses MOVEFILE_WRITE_THROUGH; there is no parent-directory flush in this helper.
        return Indeterminate("replacement occurred; injected post-replacement failure");
    }
#endif

    if (failurePoint == WriteFailurePoint::BEFORE_READBACK) {
        return Indeterminate("replacement occurred; injected read-back failure");
    }
    if (failurePoint == WriteFailurePoint::READBACK_MISMATCH || !ReadBackMatches(destination, contents)) {
        return Indeterminate("replacement occurred; read-back did not match the committed bytes");
    }

    return {CommitOutcome::COMMITTED, "replacement, available sync steps and byte-for-byte read-back succeeded"};
#endif
}

}  // namespace ootsplit

