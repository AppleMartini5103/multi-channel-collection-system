#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "encoder/IEncoder.h"
#include "model/DecodedPicture.h"

// one picture of one channel to encode
struct encode_job {
    size_t channel = 0;
    decoded_picture picture;
    uint64_t tick = 0;
    bool forceKeyframe = false;
};

/**
 * @brief encodes the pictures of one set at the same time, one thread per channel, and returns
 *        when all of them are done (fork-join, design 4.19)
 *
 * every encoder is used by its own thread only, which keeps the one-thread rule of IEncoder.
 * there is no queue: each thread has one slot for the job of the current set (P5).
 * encodeSet(), stop(), flush() and closeAll() are called from one thread, the encode stage
 */
class EncoderGroup {
public:
    /**
     * @param encoders one per channel, already open. the group owns them and starts one thread for each.
     *                 an empty entry is a channel the group has room for and no encoder yet (design 4.22)
     */
    explicit EncoderGroup(std::vector<std::unique_ptr<IEncoder>> encoders);
    ~EncoderGroup();

    EncoderGroup(const EncoderGroup&) = delete;
    EncoderGroup& operator=(const EncoderGroup&) = delete;

    // channels the group has room for, with or without an encoder
    size_t get_channel_count() const;
    bool hasEncoder(size_t channel) const;

    /**
     * @brief gives an empty channel its encoder and starts the thread for it. between two sets only
     * @param encoder already open
     * @return false when the channel does not exist or has an encoder, when there is no encoder, or after stop()
     */
    bool attach(size_t channel, std::unique_ptr<IEncoder> encoder);

    /**
     * @brief gives a channel up: ends its thread, takes what its encoder still holds, closes and
     *        destroys the encoder. between two sets only
     * @param output what the encoder held is appended
     * @return false when the channel has no encoder, or when the encoder failed to hand back what
     *         it held. the channel is given up in the second case all the same
     */
    bool detach(size_t channel, std::vector<encoded_packet>& output);

    /**
     * @brief encodes every job on the thread of its channel and waits until all are done
     * @param jobs at most one per channel. a channel without a job is left alone
     * @param outputs resized to one entry per channel and emptied; the packets of each channel
     * @return false when a job names a channel twice or one that does not exist (nothing is
     *         encoded then), when an encoder failed or threw, or after stop()
     */
    bool encodeSet(const std::vector<encode_job>& jobs, std::vector<std::vector<encoded_packet>>& outputs);

    /**
     * @brief ends the threads. the encoders may then be used from the calling thread
     */
    void stop();

    /**
     * @brief gives back what the encoder of the channel still holds. only after stop()
     */
    bool flush(size_t channel, std::vector<encoded_packet>& output);

    /**
     * @brief closes every encoder. only after stop(); does nothing before
     */
    void closeAll();

private:
    // seen: the sets handed out before the thread began. it waits for the next one
    void runWorker(size_t channel, uint64_t seen);

    std::vector<std::unique_ptr<IEncoder>> _encoders;

    std::mutex _mutex;
    std::condition_variable _workReady;  // a new set was handed out, or the group stops
    std::condition_variable _workDone;   // the last job of the set finished
    // all guarded by _mutex
    uint64_t _generation;                                // counts the sets handed out
    std::vector<const encode_job*> _assigned;            // per channel: the job of the current set, or nullptr
    std::vector<bool> _retiring;                         // per channel: its thread is to end (detach)
    std::vector<std::vector<encoded_packet>>* _outputs;  // of the current set. each thread writes its own entry
    size_t _pending;                                     // jobs of the current set that are not done yet
    bool _failed;                                        // a job of the current set failed
    bool _stopping;

    std::vector<std::thread> _threads;
    bool _stopped;  // used by the calling thread only
};
