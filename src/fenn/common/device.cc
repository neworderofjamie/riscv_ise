#include "fenn/common/device.h"

// Standard C++ includes
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>

// Standard C includes
#include <cassert>
#include <cstring>

// POSIX includes
#ifdef __linux__ 
    #include <fcntl.h>
    #include <unistd.h>
    #include <errno.h>
    #include <sys/mman.h>
#endif

// Common includes
#include "common/utils.h"

// FeNN common includes
#include "fenn/common/logging.h"

//----------------------------------------------------------------------------
// FeNN::Common::Device
//----------------------------------------------------------------------------
namespace FeNN::Common
{
Device::Device(int core, int numCores)
{
#ifdef __linux__ 
    const std::string targetNamePrefix = (numCores == 1) ? "" : ("core_" + std::to_string(core) + "_");
    LOGI_FENN_COMMON << "Creating Device for core  " << core << " / " << numCores;
    
    // Create UIO
    m_InstructionMemoryUIO = std::make_unique<UIO>(targetNamePrefix + "axi_bram_ctrl_instr");
    m_DataMemoryUIO = std::make_unique<UIO>(targetNamePrefix + "axi_bram_ctrl_data");

    // Create DMA controller
    m_DMAController = std::make_unique<DMAController>(targetNamePrefix + "dm_cmd_and_fsm");
#else
    throw std::runtime_error("Device interface only supports Linux");
#endif  // __linux__
}
//----------------------------------------------------------------------------
bool Device::waitOnNonZero(uint32_t address) const
{
    // Wait until address is non-zero
    assert((address % 4) == 0);
    const auto startTime = std::chrono::high_resolution_clock::now();
    bool timeout = false;
    volatile const uint32_t *data = reinterpret_cast<volatile const uint32_t*>(getDataMemory() + address);
    while(*data == 0 && !timeout){
        timeout =  ((std::chrono::high_resolution_clock::now() - startTime).count() > 10.0);
        //std::this_thread::sleep_for(std::chrono::microseconds{10});
    }

    // Return true if success
    return !timeout;//(*data == 1);
}
//----------------------------------------------------------------------------
Device::ExceptionData Device::getExceptionData(uint32_t address) const
{
    // Copy exception data off device
    ExceptionData exceptionData;
    memcpyDataFromDevice(reinterpret_cast<uint8_t*>(&exceptionData), 
                         address, sizeof(ExceptionData));
    return exceptionData;
}
//----------------------------------------------------------------------------
void Device::uploadCode(const std::vector<uint32_t> &code)
{
    // Check there is space
    if(code.size() > (m_InstructionMemoryUIO->getSize() / 4)) {
        throw std::runtime_error("Insufficient code memory (" + std::to_string(m_InstructionMemoryUIO->getSize()) + " bytes)");
    }

    // Copy via volatile pointer to ensure no dumbness
    volatile uint32_t *iMem = getInstructionMemory();
    for(uint32_t c : code) { 
        *iMem++ = c;
    }
}
//----------------------------------------------------------------------------
void Device::memcpyDataToDevice(size_t destinationOffset, const uint8_t *source, size_t count)
{
    // Check destination offset is valid
    if((destinationOffset + count) > m_DataMemoryUIO->getSize()) {
        throw std::runtime_error("Destination address out of range");
    }

    // Copy data from source to data memory
    volatile uint8_t *destination = getDataMemory() + destinationOffset;
    for(size_t i = 0; i < count; i++) {
        *destination++ = *source++;
    }
}
//----------------------------------------------------------------------------
void Device::memcpyDataFromDevice(uint8_t *destination, size_t sourceOffset, size_t count) const
{
    // Check source offset is valid
    if((sourceOffset + count) > m_DataMemoryUIO->getSize()) {
        throw std::runtime_error("Source address out of range");
    }

    // Copy data from source to data memory
    volatile const uint8_t *source = getDataMemory() + sourceOffset;
    for(size_t i = 0; i < count; i++) {
        *destination++ = *source++;
    }
}
//----------------------------------------------------------------------------
std::optional<unsigned int> Device::getSOCPower() const
{
    std::ifstream powerStream("/sys/class/hwmon/hwmon2/power1_input");
    if(powerStream.good()) {
        unsigned int power;
        powerStream >> power;
        return power;
    }
    else {
        return std::nullopt;
    }
}
}   // namespace FeNN::Common