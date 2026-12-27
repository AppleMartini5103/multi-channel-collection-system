#pragma once

#include <cstddef>

#include "pipeline/StageContext.h"
#include "source/IVideoSource.h"

/**
 * @brief the capture thread of one channel: opens the source, then stamps one picture per common
 *        tick and puts it into the frame queue
 *
 * run() blocks on the source and on the tick: it is the body of a thread of its own. it ends when
 * a stop is requested or the source ends, and throws when the source cannot be used
 */
class CaptureStage {
public:
    /**
     * @param context shared by the stages of the run. must outlive this stage
     * @param source used by this stage only, from the thread that calls run(). must outlive this stage
     */
    CaptureStage(StageContext& context, size_t channel, IVideoSource& source);

    void run();

private:
    StageContext& _context;
    size_t _channel;
    IVideoSource& _source;
};
