#pragma once

#include "pipeline/PipelineTypes.h"
#include "pipeline/StageContext.h"

/**
 * @brief the encode thread: groups the frames by tick, lets only the sets through whose timestamps
 *        are within the tolerance, encodes them and puts the packets into the packet queue
 *
 * run() blocks on the frame queue and in the encoders: it is the body of a thread of its own. it
 * ends when the frame queue is closed and empty, and throws when an encoder fails
 */
class EncodeStage {
public:
    /**
     * @param context shared by the stages of the run. must outlive this stage
     * @param encoderFactory called once per channel from the thread that calls run()
     */
    EncodeStage(StageContext& context, encoder_factory_t encoderFactory);

    void run();

private:
    StageContext& _context;
    encoder_factory_t _encoderFactory;
};
