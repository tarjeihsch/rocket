#include "GraphicsGlobals.h"

DECLARE_STAT_GROUP(GPU, "GPU (3 frames late)");

MulticastDelegate<void(Frame&)> OnRecordFrame;
