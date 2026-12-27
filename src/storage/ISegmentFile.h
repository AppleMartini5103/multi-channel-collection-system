#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

/**
 * @brief the file one segment is written to
 *
 * the segment writer only sees this interface, so a test can make a write fail the way a full
 * disk does. calls block: use from the store thread only
 */
class ISegmentFile {
public:
    virtual ~ISegmentFile() = default;

    /**
     * @brief creates the file, replacing one of the same name
     * @return false when it could not be created
     */
    virtual bool open(const std::filesystem::path& path) = 0;

    /**
     * @return false when not every byte was written. the file may then hold a part of the bytes
     */
    virtual bool write(const std::vector<uint8_t>& bytes) = 0;

    /**
     * @brief cuts the file to this length, to drop the part of a write that failed
     */
    virtual bool truncate(uint64_t length) = 0;

    /**
     * @brief makes the operating system hand what was written to the disk, and waits for it
     * @return false when the disk did not confirm it
     */
    virtual bool sync() = 0;

    virtual void close() = 0;
};

using segment_file_factory_t = std::function<std::unique_ptr<ISegmentFile>()>;
