#ifndef READER_WALLCLOCK_H_
#define READER_WALLCLOCK_H_

#include <cstddef>

// Time of day for the on-screen clock. Kept by the board's PCF8563 RTC while
// the device is off and set from NTP whenever Wi-Fi is connected.
namespace wallclock {

// Call after Wi-Fi (esp_netif) is initialised.
void Init();

// "HH:MM" in local time (Kyiv); false while the time is unknown.
bool Format(char* out, size_t size);

// Minutes since the epoch, or -1 while the time is unknown.
long Minute();

}  // namespace wallclock

#endif  // READER_WALLCLOCK_H_
