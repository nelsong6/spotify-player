// The home cast's calls to the OS, in spt's own OS file (kb c-world-app-os-files): a microsecond
// clock, Nagle off on the cast connection, and the audio outputs through WASAPI with Windows'
// device notices, as cpal played them. Off Windows there is no audio, and the outputs say so.
#ifndef SPT_CAST_OS_H
#define SPT_CAST_OS_H

#include "cast_output.h"
#include "platform/ipc.h"

// Microseconds on this PC's monotonic clock; only differences between its values mean anything.
int64_t spt_cast_now_us(void);
// Sends each write at once (TCP_NODELAY), so a time request isn't held back.
void spt_cast_nodelay(struct platform_stream s);
// The OS's outputs.
struct spt_cast_devices spt_cast_os_devices(struct allocator *a);

#endif
