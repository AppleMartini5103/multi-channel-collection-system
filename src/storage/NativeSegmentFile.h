#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "storage/ISegmentFile.h"

/**
 * @brief a segment file on the operating system's own file handle
 *
 * the handle is used directly, not through a stream: a failed write leaves no error state behind
 * that a later open would inherit, and the handle is what the flush to disk needs.
 *
 * sync() is fsync on POSIX and FlushFileBuffers on Windows. on POSIX the name of a new file is
 * content of its folder, so the first sync() of a file hands the folder to the disk as well
 */
class NativeSegmentFile final : public ISegmentFile {
public:
    NativeSegmentFile();
    ~NativeSegmentFile() override;

    NativeSegmentFile(const NativeSegmentFile&) = delete;
    NativeSegmentFile& operator=(const NativeSegmentFile&) = delete;

    bool open(const std::filesystem::path& path) override;
    bool write(const std::vector<uint8_t>& bytes) override;
    bool truncate(uint64_t length) override;
    bool sync() override;
    void close() override;

private:
    bool isOpen() const;

#ifdef _WIN32
    void* _handle;  // HANDLE. INVALID_HANDLE_VALUE while closed
#else
    int _descriptor;                   // -1 while closed
    std::filesystem::path _directory;  // the folder of the open file
    bool _isDirectorySynced;           // the name of the file reached the disk
#endif
};
