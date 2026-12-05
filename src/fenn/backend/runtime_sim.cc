#include "fenn/backend/runtime_sim.h"

// Standard C++ includes
#include <stdexcept>

// Plog includes
#include <plog/Log.h>

// Common includes
#include "common/utils.h"

// Compiler frontend includes
#include "compiler_frontend/type.h"

// FeNN ISE includes
#include "fenn/ise/dma_controller_sim.h"
#include "fenn/ise/event_injector_sim.h"
#include "fenn/ise/riscv.h"
#include "fenn/ise/router_sim.h"
#include "fenn/ise/vector_processor.h"

// FeNN backend includes
#include "fenn/backend/memory_allocator.h"

using namespace FeNN;
using namespace FeNN::Backend;
using namespace CompilerFrontend;

//------------------------------------------------------------------------
// Anonymous namespace
//------------------------------------------------------------------------
namespace
{
//------------------------------------------------------------------------
// URAMArray
//------------------------------------------------------------------------
//! Class for managing arrays in URAM. Host memory lives in 
//! (uncached) DMA buffer and is transferred to FeNN using DMA controller
class URAMArray : public URAMArrayBase
{
public:
    URAMArray(const Type::ResolvedType &type, const std::vector<size_t> &shape,
              const std::vector<size_t> &strides, DeviceFeNNSim &device)
    :   URAMArrayBase(type, shape, strides), m_Device(device)
    {
        // Allocate if count is specified
        if(getSizeBytes() > 0) {
            // Allocate memory for host pointer, padding to match URAM padding
            // **NOTE** zero so padding around strides doesn't contain random values
            setHostPointer(new uint8_t[::Common::Utils::padSize(getSizeBytes(), 64)]());

            // Allocate URAM
            setURAMPointer(m_Device.get().getURAMAllocator().allocate(getSizeBytes()));
        }
    }
    virtual ~URAMArray()
    {
        if(getSizeBytes() > 0) {
            delete [] getHostPointer();
            setHostPointer(nullptr);
            setURAMPointer(std::nullopt);
        }
    }

    //------------------------------------------------------------------------
    // ArrayBase virtuals
    //------------------------------------------------------------------------
    //! Copy entire array to device
    virtual void pushToDevice() final override
    {
        // Copy correct number of int16_t from host pointer to vector data memory
        if(getSizeBytes() > 0) {
            auto &vectorDataMemory = m_Device.get().getRISCV().getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getVectorDataMemory();
            std::copy_n(getHostPointer<int16_t>(), getSizeBytes() / 2, 
                        vectorDataMemory.getData() + (getURAMPointer().value() / 2));
        }
    }

    //! Copy entire array from device
    virtual void pullFromDevice() final override
    {
        // Copy correct number of int16_t from vector data memory to host pointer
        if(getSizeBytes() > 0) {
            const auto &vectorDataMemory = m_Device.get().getRISCV().getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getVectorDataMemory();
            std::copy_n(vectorDataMemory.getData() + (getURAMPointer().value() / 2), getSizeBytes() / 2, 
                        getHostPointer<int16_t>());
        }
    }

private:
    std::reference_wrapper<DeviceFeNNSim> m_Device;
};

//------------------------------------------------------------------------
// BRAMArray
//------------------------------------------------------------------------
//! Class for managing arrays in BRAM. Host memory is allocated using standard
//! allocator and is transferred to FeNN using Device functionality
class BRAMArray : public FeNN::Backend::BRAMArrayBase
{
public:
    BRAMArray(const Type::ResolvedType &type, const std::vector<size_t> &shape,
              const std::vector<size_t> &strides, DeviceFeNNSim &device)
    :   BRAMArrayBase(type, shape, strides), m_Device(device)
    {
        // Allocate if count is specified
        if(getSizeBytes() > 0) {
            // Allocate memory for host pointer, padding to match BRAM padding
            // **NOTE** zero so padding around strides doesn't contain random values
            setHostPointer(new uint8_t[::Common::Utils::padSize(getSizeBytes(), 4)]());

            // Allocate BRAM
            setBRAMPointer(m_Device.get().getBRAMAllocator().allocate(getSizeBytes()));
        }
    }

    virtual ~BRAMArray()
    {
        if(getSizeBytes() > 0) {
            delete [] getHostPointer();
            setHostPointer(nullptr);
            setBRAMPointer(std::nullopt);
        }
    }

    //------------------------------------------------------------------------
    // ArrayBase virtuals
    //------------------------------------------------------------------------
    //! Copy entire array to device
    virtual void pushToDevice() final override
    {
        // Copy correct number of int16_t from host pointer to vector data memory
        if(getSizeBytes() > 0) {
            auto &scalarDataMemory = m_Device.get().getRISCV().getScalarDataMemory();
            std::copy_n(getHostPointer<uint8_t>(), getSizeBytes(), 
                        scalarDataMemory.getData() + getBRAMPointer().value());
        }
    }

    //! Copy entire array from device
    virtual void pullFromDevice() final override
    {
        // Copy correct number of int16_t from vector data memory to host pointer
        if(getSizeBytes() > 0) {
            const auto &scalarDataMemory = m_Device.get().getRISCV().getScalarDataMemory();
            std::copy_n(scalarDataMemory.getData() + getBRAMPointer().value(), getSizeBytes(),
                        getHostPointer<uint8_t>());
        }
    }

protected:
    //------------------------------------------------------------------------
    // Declared virtuals
    //------------------------------------------------------------------------
    virtual void readDevice(uint8_t *destPointer, size_t offsetBytes, size_t sizeBytes) const override final
    {
        if(getSizeBytes() > 0) {
            const auto &scalarDataMemory = m_Device.get().getRISCV().getScalarDataMemory();
            std::copy_n(scalarDataMemory.getData() + getBRAMPointer().value() + offsetBytes, 
                        sizeBytes, destPointer);
        }
    }

private:
    std::reference_wrapper<DeviceFeNNSim> m_Device;
};

//------------------------------------------------------------------------
// LLMArray
//------------------------------------------------------------------------
//! Class for managing arrays in lane-local memory.
class LLMArray : public FeNN::Backend::LLMArrayBase
{
public:
    LLMArray(const Type::ResolvedType &type, const std::vector<size_t> &shape,
             const std::vector<size_t> &strides, DeviceFeNNSim &device)
    :   LLMArrayBase(type, shape, strides), m_Device(device)
    {
        // Allocate if count is specified
        if(getSizeBytes() > 0) {
            // Allocate memory for host pointer
            setHostPointer(nullptr);

            // Allocate LLM
            setLLMPointer(m_Device.get().getLLMAllocator().allocate(getSizeBytes()));
        }
    }

    ~LLMArray()
    {
        if(getSizeBytes() > 0) {
            delete [] getHostPointer();
            setHostPointer(nullptr);
            setLLMPointer(std::nullopt);
        }
    }

    //------------------------------------------------------------------------
    // ArrayBase virtuals
    //------------------------------------------------------------------------
    //! Copy entire array to device
    virtual void pushToDevice() final override
    {
        LOGW_FENN_BACKEND << "Copying LLM buffers is implemented in simulation for convenience but is not possible on device";
        const size_t numRows = ::Common::Utils::ceilDivide(getSizeBytes(), 64);
        if(numRows > 0) {
            for(size_t l = 0; l < 32; l++) {
                auto &laneLocalMemory = m_Device.get().getRISCV().getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getLaneLocalMemory(l);    
                int16_t *llmPointer = laneLocalMemory.getData() + (getLLMPointer().value() / 2);
                for(size_t r = 0; r < numRows; r++) {
                    *llmPointer++ = getHostPointer<int16_t>()[(r * 32) + l];
                }
            }
        }
    }

    //! Copy entire array from device
    virtual void pullFromDevice() final override
    {
        LOGW_FENN_BACKEND << "Copying LLM buffers is implemented in simulation for convenience but is not possible on device";
            
        const size_t numRows = ::Common::Utils::ceilDivide(getSizeBytes(), 64);
        if(numRows > 0) {
            for(size_t l = 0; l < 32; l++) {
                const auto &laneLocalMemory = m_Device.get().getRISCV().getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getLaneLocalMemory(l);    
                const int16_t *llmPointer = laneLocalMemory.getData() + (getLLMPointer().value() / 2);
                for(size_t r = 0; r < numRows; r++) {
                    getHostPointer<int16_t>()[(r * 32) + l] = *llmPointer++;
                }
            }
        }
    }

private:
    std::reference_wrapper<DeviceFeNNSim> m_Device;
};

//------------------------------------------------------------------------
// DRAMArray
//------------------------------------------------------------------------
//! Class for managing arrays in DRAM. 
class DRAMArray : public DRAMArrayBase
{
public:
    DRAMArray(const Type::ResolvedType &type, const std::vector<size_t> &shape,
              const std::vector<size_t> &strides, DeviceFeNNSim &device)
    :   DRAMArrayBase(type, shape, strides), m_Device(device)
    {
        // Allocate if count is specified
        if(getSizeBytes() > 0) {
            // Allocate block of DMA buffer
            const size_t offset = m_Device.get().getDMABufferAllocator().allocate(getSizeBytes());

            // Add to virtual address of DMA buffer data to get host pointer
            // **NOTE** because simulated DMA buffer storage is provided by std::vector, this is pre-zeroed
            setHostPointer(m_Device.get().getDMAController()->getData() + offset);

            // Use directly as device pointer
            // **NOTE** simulated DMA controller has a physical address of 0
            setDRAMPointer(offset);
        }
    }
    
    virtual ~DRAMArray()
    {
        if(getSizeBytes() > 0) {
            // **NOTE** no memory is owned by array so just invalidate
            setHostPointer(nullptr);
            setDRAMPointer(std::nullopt);
        }
    }

    //------------------------------------------------------------------------
    // ArrayBase virtuals
    //------------------------------------------------------------------------
    //! Copy entire array to device
    virtual void pushToDevice() final override
    {
    }

    //! Copy entire array from device
    virtual void pullFromDevice() final override
    {
    }

private:
    std::reference_wrapper<DeviceFeNNSim> m_Device;
};
}

//----------------------------------------------------------------------------
// FeNN::Backend::DeviceFeNNSim
//----------------------------------------------------------------------------
namespace FeNN::Backend
{
DeviceFeNNSim::DeviceFeNNSim(size_t deviceIndex, Runtime &runtime, 
                             ISE::SharedBusSim &sharedBus)
:   DeviceFeNN(deviceIndex, runtime), m_RISCV(deviceIndex), m_DMABufferAllocator(runtime.getDMABufferSize())
{
    m_RISCV.addCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant);

    // Create simulated DMA controller
    m_DMAController = std::make_unique<ISE::DMAControllerSim>(
        m_RISCV.getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getVectorDataMemory(),
        runtime.getDMABufferSize());
    m_RISCV.setDMAController(m_DMAController.get());

    // Create simulated DMA controller
    m_Router = std::make_unique<ISE::RouterSim>(sharedBus, m_RISCV.getSpikeDataMemory(), deviceIndex);
    m_RISCV.setRouter(m_Router.get());
}
//----------------------------------------------------------------------------
void DeviceFeNNSim::loadKernel(std::shared_ptr<const Frontend::Kernel> kernel)
{
    // Get kernel code from runtime and load into ISE's instruction memory
    getRISCV().setInstructions(getRuntime().getKernelCode(kernel));
}
//----------------------------------------------------------------------------
void DeviceFeNNSim::runCurrentKernel()
{
    // Reset program counter and run
    m_RISCV.setPC(0);
    m_RISCV.run();
}
//----------------------------------------------------------------------------
std::unique_ptr<URAMArrayBase> DeviceFeNNSim::createURAMArray(const Type::ResolvedType &type, 
                                                              const std::vector<size_t> &shape,
                                                              const std::vector<size_t> &strides)
{
    return std::make_unique<::URAMArray>(type, shape, strides, *this);
}
//----------------------------------------------------------------------------
std::unique_ptr<BRAMArrayBase> DeviceFeNNSim::createBRAMArray(const Type::ResolvedType &type,
                                                              const std::vector<size_t> &shape,
                                                              const std::vector<size_t> &strides)
{
    return std::make_unique<::BRAMArray>(type, shape, strides, *this);
}
//----------------------------------------------------------------------------
std::unique_ptr<LLMArrayBase> DeviceFeNNSim::createLLMArray(const Type::ResolvedType &type,
                                                            const std::vector<size_t> &shape,
                                                            const std::vector<size_t> &strides)
{
    return std::make_unique<::LLMArray>(type, shape, strides, *this);
}
//----------------------------------------------------------------------------
std::unique_ptr<DRAMArrayBase> DeviceFeNNSim::createDRAMArray(const Type::ResolvedType &type,
                                                              const std::vector<size_t> &shape,
                                                              const std::vector<size_t> &strides)
{
    return std::make_unique<::DRAMArray>(type, shape, strides, *this);
}
//----------------------------------------------------------------------------
uint32_t DeviceFeNNSim::getSlaveBufferOverflow() const
{
    return m_Router->readReg(ISE::RouterSim::Register::SLAVE_BUFFER_OVERFLOW_COUNT);
}

//----------------------------------------------------------------------------
// FeNN::Backend::RuntimeSim
//----------------------------------------------------------------------------
RuntimeSim::RuntimeSim(const std::vector<std::shared_ptr<const Frontend::Kernel>> &kernels,
                       size_t numDevices, bool useDRAMForWeights, bool keepParamsInRegisters, 
                       Compiler::RoundingMode neuronUpdateRoundingMode, size_t dmaBufferSize,
                       const std::vector<uint32_t> &spikeInjectData)
:   Runtime(kernels, numDevices, true, useDRAMForWeights, keepParamsInRegisters, neuronUpdateRoundingMode, dmaBufferSize),
    m_SharedBus(spikeInjectData.empty() ? numDevices : (numDevices + 1)), m_SpikeInjectData(spikeInjectData)
{
}
//------------------------------------------------------------------------
RuntimeSim::~RuntimeSim()
{
    // Join spike injector thread
    if(m_SpikeInjectThread.joinable()) {
        m_SpikeInjectThread.join();
    }
}
//------------------------------------------------------------------------
std::vector<uint32_t> RuntimeSim::getSlaveBufferOverflow() const
{
    std::vector<uint32_t> values;
    values.reserve(getNumDevices());

    for(const auto &d : getDevices()) {
        values.push_back(static_cast<const DeviceFeNNSim*>(d.get())->getSlaveBufferOverflow());
    }

    return values;
}
//------------------------------------------------------------------------
std::vector<std::vector<size_t>> RuntimeSim::getSaturationCount() const
{
    std::vector<std::vector<size_t>> values;
    values.reserve(getNumDevices());

    for(const auto &d : getDevices()) {
        const auto &riscV = static_cast<const DeviceFeNNSim*>(d.get())->getRISCV();
        const auto &saturationCount = riscV.getCoprocessor<ISE::VectorProcessor>(FeNN::Common::vectorQuadrant)->getSaturationCount();
        values.emplace_back(saturationCount.cbegin(), saturationCount.cend());
    }

    return values;
}
//------------------------------------------------------------------------
void RuntimeSim::dumpMemories(const std::string &prefix) const
{
    for(const auto &d : getDevices()) {
        static_cast<const DeviceFeNNSim*>(d.get())->getRISCV().dumpMemories(prefix);
    }
}
//------------------------------------------------------------------------
std::unique_ptr<Frontend::DeviceBase> RuntimeSim::createDevice(size_t deviceIndex)
{
    return std::make_unique<DeviceFeNNSim>(deviceIndex, *this, m_SharedBus);
}
//------------------------------------------------------------------------
std::unique_ptr<Frontend::Runtime::Command> RuntimeSim::createRunCurrentKernelCommand() const
{
    return std::make_unique<RunCurrentKernelCommand>();
}
//------------------------------------------------------------------------
void RuntimeSim::allocatePostamble()
{
    // If there is any spike injection data, launch spike injection thread
    if(!m_SpikeInjectData.empty()) {
        LOGI_FENN_BACKEND << "Launching spike injection thread";
        m_SpikeInjectThread = std::thread(&RuntimeSim::spikeInjectThread, this);
        ::Common::Utils::setThreadName(m_SpikeInjectThread, "SpikeInject");
    }

    // Superclass
    Runtime::allocatePostamble();
}
//------------------------------------------------------------------------
void RuntimeSim::spikeInjectThread()
{
    // Create event injector
    ISE::EventInjectorSim eventInjector(m_SharedBus, m_SpikeInjectData, getNumDevices());

    // Keep ticking event injector until it runs out of data
    while(eventInjector.tick());
}
//------------------------------------------------------------------------
void RuntimeSim::resetSharedBus()
{
    m_SharedBus.reset(m_SpikeInjectData.empty() ? getNumDevices() : (getNumDevices() + 1));
}
}
