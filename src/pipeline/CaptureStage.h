#pragma once

#include <cstddef>
#include <cstdint>

#include "pipeline/StageContext.h"
#include "source/IVideoSource.h"

// how the coming of a channel into a running pipeline ended (design 4.22)
enum class channel_join_result {
    joined,  // the channel has its first tick: runJoined() captures from it on
    failed,  // the source could not be used. nothing was changed, the run goes on without the channel
    stopped  // the run is ending. nothing was changed
};

/**
 * @brief the capture thread of one channel: opens the source, then stamps one picture per common
 *        tick and puts it into the frame queue
 *
 * run() blocks on the source and on the tick: it is the body of a thread of its own. it ends when
 * a stop is requested, when the source ends, or when the channel leaves the run (design 4.22),
 * and throws when the source cannot be used.
 * a channel that comes while the run goes on calls join() and, when it has joined, runJoined()
 * on its thread instead
 */
class CaptureStage {
public:
    /**
     * @param context shared by the stages of the run. must outlive this stage
     * @param source used by this stage only, from the thread that calls run(). must outlive this stage
     */
    CaptureStage(StageContext& context, size_t channel, IVideoSource& source);

    void run();

    /**
     * @brief opens the source, takes its first picture and then asks for the first tick of the channel
     *
     * the other channels run on meanwhile: the channel count changes only once the picture is in
     * hand. a failure of the source is caught here and does not end the run
     */
    channel_join_result join();

    /**
     * @brief captures from the tick join() was given. only after join() answered joined
     */
    void runJoined();

private:
    /**
     * @brief one picture per tick until a stop, the end of the source, or the leaving of the channel
     * @param next the picture for the first tick, already read
     * @param firstTick no tick below this one is taken
     */
    void capture(video_read_result next, uint64_t firstTick);

    StageContext& _context;
    size_t _channel;
    IVideoSource& _source;
    // between join() and runJoined(), on the one thread that calls both
    video_read_result _joinedPicture;
    uint64_t _joinedTick;
};
