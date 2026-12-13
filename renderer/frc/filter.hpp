#pragma once
#include <dshow.h>

namespace pfvr {
// Creates the frame interpolation filter. The caller owns the returned reference.
HRESULT createFilter(REFIID iid, void **out);
// Number of filter and pin objects still alive; used by DllCanUnloadNow.
long liveObjects();
} // namespace pfvr
