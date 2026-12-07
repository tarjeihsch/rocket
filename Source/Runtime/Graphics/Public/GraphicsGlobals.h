#pragma once

#include <Delegate.h>
#include <Stats.h>

#include "GraphicsTypes.h"

DECLARE_STAT_GROUP_EXTERN(GPU);

// Runs each frame, in the order the listeners were added, which is module boot order.
extern MulticastDelegate<void(Frame&)> OnRecordFrame;
