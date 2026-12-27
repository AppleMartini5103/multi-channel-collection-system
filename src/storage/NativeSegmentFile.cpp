#include "storage/NativeSegmentFile.h"

#include <cerrno>

#include <algorithm>
#include <limits>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "util/log/Logger.h"

namespace {

#ifndef _WIN32
// rw-r--r--: the owner writes, everyone reads
constexpr mode_t FILE_MODE = 0644;
constexpr int CLOSED_DESCRIPTOR = -1;
#endif

}  // namespace

#ifdef _WIN32

NativeSegmentFile::NativeSegmentFile()
    : _handle(INVALID_HANDLE_VALUE) {
}

bool NativeSegmentFile::isOpen() const {
    return _handle != INVALID_HANDLE_VALUE;
}

bool NativeSegmentFile::open(const std::filesystem::path& path) {
    close();
    // readers may open the file while it is written, as a player or a copy tool does
    _handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
    return isOpen();
}

bool NativeSegmentFile::write(const std::vector<uint8_t>& bytes) {
    if (!isOpen()) {
        return false;
    }
    size_t done = 0;
    while (done < bytes.size()) {
        // one call takes a 32-bit count
        const size_t step = std::min(bytes.size() - done, static_cast<size_t>(std::numeric_limits<DWORD>::max()));
        DWORD written = 0;
        if (WriteFile(_handle, bytes.data() + done, static_cast<DWORD>(step), &written, nullptr) == 0 || written == 0) {
            return false;
        }
        done += written;
    }
    return true;
}

bool NativeSegmentFile::truncate(uint64_t length) {
    if (!isOpen() || length > static_cast<uint64_t>(std::numeric_limits<LONGLONG>::max())) {
        return false;
    }
    LARGE_INTEGER position;
    position.QuadPart = static_cast<LONGLONG>(length);
    return SetFilePointerEx(_handle, position, nullptr, FILE_BEGIN) != 0 && SetEndOfFile(_handle) != 0;
}

void NativeSegmentFile::close() {
    if (isOpen()) {
        CloseHandle(_handle);
        _handle = INVALID_HANDLE_VALUE;
    }
}

#else

NativeSegmentFile::NativeSegmentFile()
    : _descriptor(CLOSED_DESCRIPTOR) {
}

bool NativeSegmentFile::isOpen() const {
    return _descriptor != CLOSED_DESCRIPTOR;
}

bool NativeSegmentFile::open(const std::filesystem::path& path) {
    close();
    // O_CLOEXEC: a child process does not inherit the file
    _descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, FILE_MODE);
    return isOpen();
}

bool NativeSegmentFile::write(const std::vector<uint8_t>& bytes) {
    if (!isOpen()) {
        return false;
    }
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t written = ::write(_descriptor, bytes.data() + done, bytes.size() - done);
        if (written < 0 && errno == EINTR) {
            continue;  // a signal arrived before anything was written: the call is simply repeated
        }
        if (written <= 0) {
            return false;
        }
        done += static_cast<size_t>(written);
    }
    return true;
}

bool NativeSegmentFile::truncate(uint64_t length) {
    if (!isOpen() || length > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    const off_t end = static_cast<off_t>(length);
    return ::ftruncate(_descriptor, end) == 0 && ::lseek(_descriptor, end, SEEK_SET) == end;
}

void NativeSegmentFile::close() {
    if (isOpen()) {
        ::close(_descriptor);
        _descriptor = CLOSED_DESCRIPTOR;
    }
}

#endif

NativeSegmentFile::~NativeSegmentFile() {
    try {
        close();
    } catch (...) {
        reportDestructorFailure("NativeSegmentFile");
    }
}
