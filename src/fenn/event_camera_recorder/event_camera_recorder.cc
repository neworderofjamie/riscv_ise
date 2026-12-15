// Standard C++ includes
#include <fstream>
#include <random>
#include <tuple>
#include <thread>

// Standard C includes
#include <cassert>

// PLOG includes
#include <plog/Appenders/ConsoleAppender.h>
#include <plog/Formatters/TxtFormatter.h>

// Common includes
#include "third_party/CLI11.hpp"
#include "common/barrier.h"
#include "common/utils.h"

// FeNN common includes
#include "fenn/common/app_utils.h"
#include "fenn/common/device.h"
#include "fenn/common/device_control.h"
#include "fenn/common/downsampler.h"
#include "fenn/common/genx320_bias.h"
#include "fenn/common/logging.h"

// FeNN assembler includes
#include "fenn/assembler/assembler.h"
#include "fenn/assembler/assembler_utils.h"
#include "fenn/assembler/register_allocator.h"

using namespace FeNN;

namespace
{
constexpr size_t numCores = 2;


void deviceThread(const std::vector<uint32_t> &code, const std::vector<uint8_t> &scalarInitData,
                  uint32_t coreID, uint32_t timePtr, uint32_t eventBufferPtr, 
                  uint32_t bufferOverflowCountPtr, uint32_t readyFlagPtr,
                  ::Common::Barrier &barrier)
{
    LOGI << "Creating device (" << coreID << " / " << numCores << ")";
    FeNN::Common::Device device(coreID, numCores);
    volatile const uint32_t *wordData = reinterpret_cast<volatile uint32_t*>(device.getDataMemory());
    std::unique_ptr<FeNN::Common::DeviceControl> deviceControl;
    if(coreID == 0) {
        deviceControl = std::make_unique<FeNN::Common::DeviceControl>(numCores);

        // Set GenX320 bias to 'low'
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::Diff>(41);
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::DiffOff>(19);
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::DiffOn>(24);
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::FO>(19);
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::HPF>(0);
        deviceControl->getGenX320()->setBias<FeNN::Common::Bias::Refr>(0);

        // Most we can handle is 500KEvents/sec
        deviceControl->getGenX320()->enableERC(500000);

        // Configure downsampler to produce 32x32 events with 
        // seperate polarity and split evenly between cores
        deviceControl->getDownsampler()->setXScale(0.1);
        deviceControl->getDownsampler()->setYScale(0.1);
        deviceControl->getDownsampler()->setPolarityControl(true, true, false);
        deviceControl->getDownsampler()->setCoreRange(1024, 1024);
        
        LOGI << "Starting MIPI status: activate lanes = " << deviceControl->getMIPICSI2Receiver()->getActiveLanes() << " SLB full="<< deviceControl->getMIPICSI2Receiver()->isStreamLineBufferFull() << ", SPFNF=" << deviceControl->getMIPICSI2Receiver()->isShortPacketFIFONotempty() << ", SPFF=" << deviceControl->getMIPICSI2Receiver()->isShortPacketFIFOFull();
        LOGI << "Starting MIPI packet count: " << deviceControl->getMIPICSI2Receiver()->getPacketCount();
    }

    LOGI << "Resetting";
    // Put core into reset state
    barrier.wait();
    if(coreID == 0) {
        deviceControl->setEnabled(false);
    }
    
    LOGI << "Copying instructions (" << code.size() * sizeof(uint32_t) << " bytes)";
    device.uploadCode(code);
    
    LOGI << "Copying data (" << scalarInitData.size() << " bytes);";
    device.memcpyDataToDevice(0, scalarInitData.data(), scalarInitData.size());

    barrier.wait();
    LOGI << "Enabling";

    // Put core into running state and start streaming data from camera and 
    if(coreID == 0) {
        deviceControl->getGenX320()->startStreaming();
    }

    const size_t eventBufferBytes = ((4096 * 16) - eventBufferPtr);
    // While we can represent time
    std::vector<uint16_t> eventData;
    while(wordData[timePtr / 4] < 32752) {
        barrier.wait();

        LOGI << "Running " << readyFlagPtr;
        if(coreID == 0) {
            deviceControl->setEnabled(true);
        }

        // Wait until ready flag
        if(device.waitOnNonZero(0)) {
            LOGD_FENN_BACKEND << "Done";
        }
        else {
            const auto exceptionData = device.getExceptionData(4);
            LOGE_FENN_BACKEND << "Error running kernel cause:" << exceptionData.cause << ", PC:" << exceptionData.pc;
        }

        // Resize event data to make space for a new block of data
        const size_t eventDataStart = eventData.size();
        eventData.resize(eventData.size() + (eventBufferBytes / 2));
        device.memcpyDataFromDevice(reinterpret_cast<uint8_t*>(eventData.data() + eventDataStart),
                                    eventBufferPtr, eventBufferBytes);                                           
    }
        

    // Stop streaming data from camera and put core in disabled state
    barrier.wait();
    if(coreID == 0) {
        deviceControl->getGenX320()->stopStreaming();
        deviceControl->setEnabled(false);
        
        LOGI << "Ending MIPI status: activate lanes = " << deviceControl->getMIPICSI2Receiver()->getActiveLanes() << " SLB full="<< deviceControl->getMIPICSI2Receiver()->isStreamLineBufferFull() << ", SPFNF=" << deviceControl->getMIPICSI2Receiver()->isShortPacketFIFONotempty() << ", SPFF=" << deviceControl->getMIPICSI2Receiver()->isShortPacketFIFOFull();
        LOGI << "Ending MIPI packet count: " << deviceControl->getMIPICSI2Receiver()->getPacketCount();
    }
    LOGI << "Cores disabled";

    const uint32_t bufferOverflowCount = wordData[bufferOverflowCountPtr / 4];
    if(bufferOverflowCount > 0) {
        LOGW << bufferOverflowCount << " events overflowed buffer";
    }

    
    // Save event data
    std::ofstream eventFile("core_" + std::to_string(coreID) + "_events.bin", 
                            std::ios::out | std::ios_base::binary);
    eventFile.write(reinterpret_cast<char*>(eventData.data()), eventData.size() * sizeof(uint16_t));
}
}

int main(int argc, char** argv)
{
    int clockSpeedMhz = 166;
    plog::Severity logSeverity = plog::debug;
    
    CLI::App app{"Event camera recorder"};
    app.add_option_function<std::string>("-l,--log-level", 
                                         [&logSeverity](const std::string &l)
                                         {
                                             logSeverity = plog::severityFromString(l.c_str());
                                         });
    app.add_option("-c,--clock-speed", clockSpeedMhz, "What clock speed is the device running at [Mhz]?");

    CLI11_PARSE(app, argc, argv);
    
    plog::ConsoleAppender<plog::TxtFormatter> consoleAppender;
    ::Common::Logging::init(logSeverity, logSeverity, 
                            &consoleAppender, &consoleAppender);
    FeNN::Common::Logging::init(logSeverity, logSeverity, logSeverity, logSeverity, logSeverity,
                                &consoleAppender, &consoleAppender, &consoleAppender, &consoleAppender, &consoleAppender);

    // Create memory contents
    std::vector<uint8_t> scalarInitData;
    std::vector<int16_t> vectorInitData;

    // Allocate scalar arrays
    // **TODO** time should be initialised to 1 << 15
    const uint32_t readyFlagPtr = FeNN::Common::AppUtils::allocateScalarAndZero(4, scalarInitData);
    const uint32_t timePtr = FeNN::Common::AppUtils::allocateScalarAndZero(4, scalarInitData);
    const uint32_t bufferOverflowCountPtr = FeNN::Common::AppUtils::allocateScalarAndZero(4, scalarInitData);
    const uint32_t eventBufferPtr = FeNN::Common::AppUtils::allocateScalarAndZero((64 * 1024) - scalarInitData.size(), scalarInitData);

    // Generate code
    const auto code = Assembler::Utils::generateStandardKernel(
        false, readyFlagPtr,
        [=](Assembler::CodeGenerator &c, Assembler::VectorRegisterAllocator &vectorRegisterAllocator, 
            Assembler::ScalarRegisterAllocator &scalarRegisterAllocator)
        {
            ALLOCATE_SCALAR(STime);
            ALLOCATE_SCALAR(SEventBuffer);
            ALLOCATE_SCALAR(SEventBufferEnd);

            // Enable performance counters
            // **NOTE** on device, this takes a few cycles to make it through the pipeline so we do it well before we try and access counters
            c.csrw(FeNN::Common::CSR::MCOUNTINHIBIT, FeNN::Common::Reg::X0);

            // Start time at value stroed in memory
            c.lw(*STime, FeNN::Common::Reg::X0, timePtr);

            // Get start and end address of event buffer
            c.li(*SEventBuffer, eventBufferPtr);
            c.li(*SEventBufferEnd, (4096 * 16) - 2);

            /*addEvents:
                beq a0,a1,.eventLoopEnd     ; routerBufferStart != routerBufferEnd
                beq a2,a3,.eventLoopEnd     ; outputBufferStart != outputBufferEnd
                sh a4,0(a2)                 ; *outputBufferStart = time
                addi a2,a2,2                ; *outputBufferStart += 2
            .eventLoopStart
                beq a1,a0,.eventLoopEnd     ; If routerBufferStart == routerBufferEnd, goto eventLoopEnd
                beq a2,a3,.eventLoopEnd    ; If outputBufferStart == outputBufferEnd, goto eventLoopEnd
                lw a5,0(a0)                 ; event = *routerBufferStart
                addi a0,a0,4                ; routerBufferStart += 4    
                sh a5,0(a2)                 ; *outputBufferStart = event
                addi a2,a2,2                ; outputBufferStart += 2
                j .eventLoopStart
            .eventLoopEnd:
                ret*/
            auto timeLoop = c.L();
            {
                ALLOCATE_SCALAR(SLoopStartCycleLow);
                ALLOCATE_SCALAR(SLoopStartCycleHigh);

                // Wait for all events to be communicated
                // **NOTE** this is only necessary to swap buffers
                Assembler::Utils::generateRouterBarrier(c, scalarRegisterAllocator, numCores);

                // Read cycle count at start of loop
                c.csrr(*SLoopStartCycleLow, FeNN::Common::CSR::MCYCLE);
                c.csrr(*SLoopStartCycleHigh, FeNN::Common::CSR::MCYCLEH);

                {
                    // Get start and end of event buffer
                    ALLOCATE_SCALAR(SRouterEventBuffer);
                    ALLOCATE_SCALAR(SRouterEventBufferEnd);
                    c.csrr(*SRouterEventBuffer, FeNN::Common::CSR::SLAVE_EVENT_START_ADDRESS);
                    c.csrr(*SRouterEventBufferEnd, FeNN::Common::CSR::SLAVE_EVENT_END_ADDRESS);
                    
                    // If there's no events, go to end
                    auto eventLoopEnd = Assembler::createLabel();
                    c.beq(*SRouterEventBuffer, *SRouterEventBufferEnd, eventLoopEnd);
                    
                    // Write time to event buffer
                    // **NOTE check at end of timestep means this won't overflow
                    c.sh(*STime, *SEventBuffer);
                    c.addi(*SEventBuffer, *SEventBuffer, 2);

                    // Loop over router events
                    auto eventLoopStart = c.L();
                    {
                        ALLOCATE_SCALAR(SEvent);

                        // If there's no more events or we're out of buffer space, goto end
                        c.beq(*SRouterEventBuffer, *SRouterEventBufferEnd, eventLoopEnd);
                        c.beq(*SEventBuffer, *SEventBufferEnd, eventLoopEnd);

                        // Load event
                        c.lw(*SEvent, *SRouterEventBuffer);
                        c.addi(*SRouterEventBuffer, *SRouterEventBuffer, 4);
                        
                        // Write event to buffer
                        c.sh(*SEvent, *SEventBuffer);
                        c.addi(*SEventBuffer, *SEventBuffer, 2);
                        
                        c.j_(eventLoopStart);
                    }
                    
                    c.L(eventLoopEnd);
                }

                // Wait until 1ms of clock cycles has elapsed since start of loop
                Assembler::Utils::generateWaitElapsedCycles(c, scalarRegisterAllocator, 
                                                            *SLoopStartCycleLow, *SLoopStartCycleHigh, 
                                                            clockSpeedMhz * 100);

                // Increment time
                c.addi(*STime, *STime, 1);
                
                // If we still have event buffer space
                c.bne(*SEventBuffer, *SEventBufferEnd, timeLoop);
            }

            // Store buffer overflow count
            {
                ALLOCATE_SCALAR(STmp);
                c.csrr(*STmp, FeNN::Common::CSR::SLAVE_BUFFER_OVERFLOW_COUNT);
                c.sw(*STmp, FeNN::Common::Reg::X0, bufferOverflowCountPtr);
            }

            // Store end time
            c.sw(*STime, FeNN::Common::Reg::X0, timePtr);
        });

    // Dump to coe file
    FeNN::Common::AppUtils::dumpCOE("event_camera.coe", code);

    // Allocate vector with data for all cores
    std::vector<std::thread> threads(numCores);
    
    ::Common::Barrier barrier(numCores);
    // Loop through cores
    for(uint32_t i = 0; i < numCores; i++) {
        // Create thread
        threads[i] = std::thread(
            deviceThread, std::cref(code), std::cref(scalarInitData), i, 
            timePtr, eventBufferPtr, bufferOverflowCountPtr, readyFlagPtr, 
            std::ref(barrier));
        
        // Name thread
        ::Common::Utils::setThreadName(threads[i], "Core " + std::to_string(i));
    }

    // Join all threads
    for(auto &t : threads) {
        t.join();
    }
   
    return 0;

}
