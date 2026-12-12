#pragma once

#include <string>

namespace brs::nvml {

struct Sensors {
    int temperature = -1;  // C
    int fanPercent = -1;
    int powerWatts = -1;
    int coreClockMhz = -1;
    int memClockMhz = -1;
};

// NVIDIA management library, loaded at runtime. Devices are addressed by PCI
// bus id ("0000:01:00.0") so CUDA and NVML numbering never get mixed up.
bool available();
bool readSensors(const std::string& pciBusId, Sensors& out);

// Overclocking (requires root). Each returns false and fills `err` when the
// driver refuses or the call is unavailable.
bool setPowerLimit(const std::string& pciBusId, int watts, std::string& err);
bool setLockedCoreClock(const std::string& pciBusId, int mhz, std::string& err);
bool setLockedMemClock(const std::string& pciBusId, int mhz, std::string& err);
bool setCoreOffset(const std::string& pciBusId, int mhz, std::string& err);
bool setMemOffset(const std::string& pciBusId, int mhz, std::string& err);
bool setFanSpeed(const std::string& pciBusId, int percent, std::string& err);
// Current core clock offset, and the range the driver accepts.
bool getCoreOffset(const std::string& pciBusId, int& mhz);
bool getCoreOffsetRange(const std::string& pciBusId, int& minMhz, int& maxMhz);
// Current memory clock offset, and the range the driver accepts.
bool getMemOffset(const std::string& pciBusId, int& mhz);
bool getMemOffsetRange(const std::string& pciBusId, int& minMhz, int& maxMhz);
// Puts one GPU back to driver-default clocks and automatic fan control.
void resetDevice(const std::string& pciBusId);
// Restores every setting changed above to its original value (clock locks and
// fan control to the driver defaults).
void resetAll();

}  // namespace brs::nvml
