#pragma once

#include "pipeline/StageContext.h"

/**
 * @brief the store thread: writes the packets into the segment files of their channel and lists
 *        every closed file in the index
 *
 * run() blocks on the packet queue and on the disk: it is the body of a thread of its own. it
 * ends when the packet queue is closed and empty, and throws when the folder or the index of the
 * run cannot be made. a failed write of one channel does not end it (design 4.16)
 */
class StoreStage {
public:
    /**
     * @param context shared by the stages of the run. must outlive this stage
     */
    explicit StoreStage(StageContext& context);

    void run();

private:
    StageContext& _context;
};
