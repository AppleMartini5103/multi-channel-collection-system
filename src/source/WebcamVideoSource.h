#pragma once

#include <cstddef>
#include <cstdint>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "source/IVideoSource.h"

struct camera_request {
    int deviceIndex = 0;
    int width = 0;   // asked of the device; it may deliver another size
    int height = 0;  // asked of the device; it may deliver another size
    int fps = 0;     // asked of the device; it may deliver another rate
};

/**
 * @brief the camera behind WebcamVideoSource
 *
 * keeps the device library out of the source, so the source can be tested without a camera.
 * read() blocks until the device has the next picture
 */
class ICameraDevice {
public:
    virtual ~ICameraDevice() = default;

    /**
     * @return false when the device cannot be opened
     */
    virtual bool open(const camera_request& request) = 0;

    /**
     * @return the size and rate the device reports after open()
     */
    virtual video_source_info get_info() const = 0;

    /**
     * @param picture filled with one picture in I420 on success
     * @return false when the device delivered nothing
     */
    virtual bool read(decoded_picture& picture) = 0;

    virtual void close() = 0;
};

/**
 * @brief a camera through OpenCV VideoCapture (assignment 3.1)
 */
std::unique_ptr<ICameraDevice> makeOpenCvCameraDevice();

/**
 * @brief a camera through ccap (user decision 2026-12-06). chosen by capture.channels[].backend
 */
std::unique_ptr<ICameraDevice> makeCcapCameraDevice();

/**
 * @brief the device file of camera number index on Linux: /dev/video<index>. the ccap device opens
 * a camera by this path there, because ccap resolves a number through the name of the camera and
 * Linux gives the same name to a second device file that delivers no pictures (user decision
 * 2026-12-22)
 * @return nothing for a number below 0 or above 63
 */
std::optional<std::string> linuxCameraPath(int index);

/**
 * @brief the rows of a BGR picture as a device hands them out, as packed BGR from the top row down
 *
 * a device may pad every row up to a stride and may deliver the bottom row first. nothing the
 * device says is trusted (P3)
 * @param stride bytes from one row to the next, at least width * 3
 * @param bottomUp the first row of the data is the bottom row of the picture
 * @return nothing when the size is not positive, the stride is shorter than a row or the data is too short
 */
std::optional<std::vector<uint8_t>> packBgrRows(const uint8_t* data, size_t byteCount, size_t stride, int width,
                                                int height, bool bottomUp);

/**
 * @brief packed BGR, 3 bytes per pixel and no padding, to planar I420 through OpenCV
 * @return nothing when the size is not positive and even or the data is too short
 */
std::shared_ptr<const std::vector<uint8_t>> convertBgrToI420(const uint8_t* bgr, size_t byteCount, int width,
                                                             int height);

/**
 * @brief pictures from a camera of this computer (assignment overview: "notebook camera")
 *
 * what the device reports is not trusted (P3): the size has to be even and within the limit,
 * and every picture has to have the size the device announced. a picture that does not is a
 * failure of the source, which ends the run like any other source failure
 */
class WebcamVideoSource final : public IVideoSource {
public:
    WebcamVideoSource(const camera_request& request, std::unique_ptr<ICameraDevice> device);
    ~WebcamVideoSource() override;

    WebcamVideoSource(const WebcamVideoSource&) = delete;
    WebcamVideoSource& operator=(const WebcamVideoSource&) = delete;

    const char* get_name() const override;
    bool isLive() const override;
    bool open() override;
    std::optional<video_source_info> get_info() const override;
    video_read_result read() override;
    void close() override;

    /**
     * @return the pictures since the last open() that were byte for byte the one before (design
     *         4.14). call it from the thread that reads
     */
    uint64_t get_repeated_total() const;

private:
    camera_request _request;
    std::unique_ptr<ICameraDevice> _device;
    std::optional<video_source_info> _info;
    std::shared_ptr<const std::vector<uint8_t>> _lastPixels;
    uint64_t _repeatedTotal;
    std::chrono::steady_clock::time_point _lastRepeatLog;
};
