#include "fenn/ise/vector_processor.h"

// Standard C++ includes
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <limits>

// FeNN common includes
#include "fenn/common/logging.h"

using namespace FeNN;
using namespace FeNN::ISE;

//----------------------------------------------------------------------------
// Anonymous namespace
//----------------------------------------------------------------------------
namespace
{
inline int16_t saturate(int val, size_t &saturateCount) 
{
    if(val < (int)std::numeric_limits<int16_t>::min()) {
        saturateCount++;
        return (int)std::numeric_limits<int16_t>::min();
    }
    else if(val > (int)std::numeric_limits<int16_t>::max()) {
        saturateCount++;
        return (int)std::numeric_limits<int16_t>::max();
    }
    else {
        return val;
    }
}

static inline uint16_t rol(uint16_t x, uint16_t k)
{
    return (x << k) | (x >> ((sizeof(x) * 8) - k));
}

template<typename F>
Vector binaryOp(const Vector &val, const Vector &val2, size_t *saturateCount, F func)
{
    Vector result;
    if(saturateCount) {
        std::transform(val.cbegin(), val.cend(), val2.cbegin(), result.begin(), 
                       [func, saturateCount](int16_t a, int16_t b)
                       {
                           return saturate(func(a, b), *saturateCount);
                       });
    }
    else {
        std::transform(val.cbegin(), val.cend(), val2.cbegin(), result.begin(), 
                       func);
    }
    return result;
}

template<typename F>
Vector unaryOp(const Vector &val, size_t *saturateCount, F func)
{
    Vector result;
    if(saturateCount) {
        std::transform(val.cbegin(), val.cend(), result.begin(), 
                       [func, saturateCount](int16_t a)
                       {
                           return saturate(func(a), *saturateCount); 
                       });
    }
    else {
        std::transform(val.cbegin(), val.cend(), result.begin(), 
                       func);
    }
    return result;
}

template<typename F>
uint32_t maskOp(const Vector &val, const Vector &val2, F func)
{
    uint32_t mask = 0;
    for(size_t i = 0; i < 32; i++) {
        if(func(val[i], val2[i])) {
            mask |= (1 << i);
        }
        
    }
    return mask;
}

}

//----------------------------------------------------------------------------
// FeNN::ISE::VectorDataMemory
//----------------------------------------------------------------------------
namespace FeNN::ISE
{
VectorDataMemory::VectorDataMemory(size_t numHalfWords)
:   m_Data(numHalfWords, static_cast<int16_t>(0xDEAD))
{
}
//----------------------------------------------------------------------------
Vector VectorDataMemory::readVector(uint32_t addr) const
{
    if (addr & 63) {
        throw Exception(Exception::Cause::MISALIGNED_LOAD, addr);
    }

    const size_t startHalfWord = addr / 2;
    if ((startHalfWord + 32) > m_Data.size())  {
        throw Exception(Exception::Cause::FAULT_LOAD, addr);
    } 

    Vector vector;
    for(size_t i = 0; i < 32; i++) {
        vector[i] = m_Data[startHalfWord + i];
    }
    return vector;
}
//----------------------------------------------------------------------------
void VectorDataMemory::writeVector(uint32_t addr, const Vector &vector)
{
    if (addr & 63) {
        throw Exception(Exception::Cause::MISALIGNED_STORE, addr);
    }
    
    const size_t startHalfWord = addr / 2;
    if ((startHalfWord + 32) > m_Data.size())  {
        throw Exception(Exception::Cause::FAULT_STORE, addr);
    }

    for(size_t i = 0; i < 32; i++) {
        m_Data[startHalfWord + i] = vector[i];
    }
}
//----------------------------------------------------------------------------
void VectorDataMemory::setData(const std::vector<int16_t> &data)
{
    // Check we're not overflowing vector memory
    assert(data.size() <= m_Data.size());

    // Copy data
    std::copy(data.cbegin(), data.cend(), m_Data.begin());
}
//----------------------------------------------------------------------------
void VectorDataMemory::dump(const std::string &filename) const
{
    std::ofstream file(filename);
    for(size_t i = 0; i < m_Data.size(); i++) {
        file << std::hex << std::setw(4) << std::setfill('0') << m_Data[i];
        if((i % 32) == 31) {
            file << std::endl;
        }
        else {
            file << ", ";
        }
    }
}

//----------------------------------------------------------------------------
// FeNN::ISE::LaneLocalMemory
//----------------------------------------------------------------------------
LaneLocalMemory::LaneLocalMemory(size_t numEntries)
:   m_Data(numEntries, static_cast<int16_t>(0xDEAD))
{}
//----------------------------------------------------------------------------
int16_t LaneLocalMemory::read(uint32_t addr) const
{
    if (addr & 1) {
        throw Exception(Exception::Cause::MISALIGNED_LOAD, addr);
    }

    const size_t halfWordAddr = addr / 2;
    if (halfWordAddr >= m_Data.size())  {
        throw Exception(Exception::Cause::FAULT_LOAD, addr);
    }

    return m_Data[halfWordAddr];
}
//----------------------------------------------------------------------------
void LaneLocalMemory::write(uint32_t addr, int16_t data)
{
    if (addr & 1) {
        throw Exception(Exception::Cause::MISALIGNED_STORE, addr);
    }

    const size_t halfWordAddr = addr / 2;
    if (halfWordAddr >= m_Data.size())  {
        throw Exception(Exception::Cause::FAULT_STORE, addr);
    }

    m_Data[halfWordAddr] = data;
}
//----------------------------------------------------------------------------
void LaneLocalMemory::dump(const std::string &filename) const
{
    std::ofstream file(filename);
    for(int16_t d : m_Data) {
        file << std::hex << std::setw(4) << std::setfill('0') << d << std::endl;
    }
}

//----------------------------------------------------------------------------
// FeNN::ISE::VectorProcessor
//----------------------------------------------------------------------------
VectorProcessor::VectorProcessor(size_t vectorMemoryHalfWords, size_t laneLocalMemoryHalfWords)
:   m_VectorDataMemory(vectorMemoryHalfWords), m_VRegDelay{0}
{
    m_LaneLocalMemories.reserve(32);
    for(size_t i = 0; i < 32; i++) {
        m_LaneLocalMemories.emplace_back(laneLocalMemoryHalfWords);
    }
}
//------------------------------------------------------------------------
void VectorProcessor::tick()
{
    // Decrement delay counters
    for(auto &v : m_VRegDelay) {
        if(v > 0) {
            v--;
        }
    }
}
//------------------------------------------------------------------------
void VectorProcessor::executeInstruction(uint32_t inst, uint32_t (&reg)[32], 
                                         ScalarDataMemory&, uint32_t pc)
{
    using namespace Common;

    const auto opcode = static_cast<VectorOpCode>((inst & 0b1111100) >> 2);
    switch(opcode) {
    case VectorOpCode::VLOAD:
    {
        // If load is local
        const auto [imm, rs1, funct3, rd] = decodeIType(inst);
        const auto [type, local] = getVLoadType(funct3);
        if(local) {
            if(type == +VLoadType::VLOAD_L) {
                LOGV_FENN_ISE << "VLOADL " << rs1 << " " << imm;
                LOGV_FENN_ISE << "\t" << rd;

                // Read from each lane local memory into lane
                const auto &rs1Vec = readVReg(rs1);
                Vector rdVec = readVReg(rd);
                for(size_t i = 0; i < 32; i++) {
                    if(rs1Vec[i] >= 0) {
                        rdVec[i] = m_LaneLocalMemories[i].read((uint32_t)(rs1Vec[i] + imm));
                    }
                }
                writeVReg(rd, rdVec, 2);
            }
            else {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }
        }
        // Otherwise
        else {
            const uint32_t addr = reg[rs1] + imm;
            if(type == +VLoadType::VLOAD) {
                LOGV_FENN_ISE << "VLOADV " << rs1 << " " << imm;
                LOGV_FENN_ISE << "\t" << rd;
                writeVReg(rd, m_VectorDataMemory.readVector(addr), 2); 
            }
            // VLOADR0
            else if(type == +VLoadType::VLOAD_R0) {
                LOGV_FENN_ISE << "VLOADR0 " << rs1 << " " << imm;
                LOGV_FENN_ISE << "\t" << rd;
                m_S0 = m_VectorDataMemory.readVector(addr); 
            }
            // VLOADR1
            else if(type == +VLoadType::VLOAD_R1) {
                LOGV_FENN_ISE << "VLOADR1 " << rs1 << " " << imm;
                LOGV_FENN_ISE << "\t" << rd;
                m_S1 = m_VectorDataMemory.readVector(addr); 
            }
            else {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }
        }

        break;
    }

    case VectorOpCode::VLUI:
    {
        const auto [imm, rd] = decodeUType(inst);
        LOGV_FENN_ISE << "VLUI " << imm;
        LOGV_FENN_ISE << "\t" << rd;

        Vector rdVec;
        std::fill(rdVec.begin(), rdVec.end(), imm);
        writeVReg(rd, rdVec);
        break;
    }

    case VectorOpCode::VMOV:
    {
        const auto [imm, rs1, funct3, rd] = decodeIType(inst);
        const auto type = getVMovType(funct3);
        if(type == +VMovType::VFILL) {
            LOGV_FENN_ISE << "VFILL " << rs1;
            LOGV_FENN_ISE << "\t" << rd;
            const uint32_t val = reg[rs1];
            Vector rdVec;
            std::fill(rdVec.begin(), rdVec.end(), 
                      (int16_t)((val & 0x80000000) >> 16 | (val & 0x7FFF)));
            writeVReg(rd, rdVec);
        }
        // VEXTRACT
        else if(type == +VMovType::VEXTRACT) {
            LOGV_FENN_ISE << "VEXTRACT " << rs1;
            LOGV_FENN_ISE << "\t" << rd;
            if(imm < 0 || imm > 31) {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }
            // Sign extend to 32-bit
            const int32_t val = readVReg(rs1)[imm];
            reg[rd] = (uint32_t)val;
        }
        else {
            throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
        }
        break;
    }

    case VectorOpCode::VSPC:
    {
        const auto [funct7, rs2, rs1, funct3, rd] = decodeRType(inst);
        const auto type = getVSpcType(funct3);
        if(type == +VSpcType::VRNG) {
            if (rs1 != 0 || rs2 != 0 || funct7 != 0) {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }

            LOGV_FENN_ISE << "VRNG";
            LOGV_FENN_ISE << "\t" << rd;
            
            // Sample RNG
            const auto r = sampleRNG();

            // Shift down result to get 0,int16_max range
            // **NOTE** we do this rather than masking because
            // lowest bits of our generator has low linear complexity
            // **THINK** could barrel shift here. If there's time to barrel
            // shift after stochastic multiply, there is time here
            Vector rdVec;
            std::transform(r.cbegin(), r.cend(), rdVec.begin(), 
                           [](uint16_t a){ return (int16_t)(a >> 1); });
            writeVReg(rd, rdVec);
        }
        else if(type == +VSpcType::VANDADD) {
            // Extract fixed point and build mask
            const uint32_t fixedPoint = (funct7 & 0b1111);
            const uint16_t mask = (1 << fixedPoint) - 1;

            LOGV_FENN_ISE << "VANDADD " << rs1 << " " << rs2;
            const auto &val = readVReg(rs1);
            const int16_t val2 = reg[rs2];
            writeVReg(rd, 
                unaryOp(val, nullptr,
                        [mask, val2](int16_t a)
                        { 
                            return (a & mask) + val2; 
                        }));
        }
        else {
            throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
        }
        break;
    }

    case VectorOpCode::VSOP:
    {
        const auto [funct7, rs2, rs1, funct3, rd] = decodeRType(inst);
        writeVReg(rd, calcOpResult(inst, funct7, rs2, rs1, funct3, m_SaturationCount.at(pc / 4)));
        LOGV_FENN_ISE << "\t" << rd;
        break;
    }

    case VectorOpCode::VSOP_IMM:
    {
        const auto [imm, rs1, funct3, rd] = decodeIType(inst);
        writeVReg(rd, calcOpImmResult(inst, imm, rs1, funct3));
        LOGV_FENN_ISE << "\t" << rd;
        break;
    }

    case VectorOpCode::VSTORE:
    {
        const auto [imm, rs2, rs1, funct3] = decodeSType(inst);
        
        // If store is local
        const auto [type, local] = getVStoreType(funct3);
        if(local) {
            if(type == +VStoreType::VSTORE_L) {
                LOGV_FENN_ISE << "VSTOREL " << rs2 << " " << rs1 << " " << imm;

                // Write contents of rs2 to lane local address
                const auto &rs1Vec = readVReg(rs1);
                const auto &rs2Vec = readVReg(rs2);
                for(size_t i = 0; i < 32; i++) {
                    if(rs1Vec[i] >= 0) {
                        m_LaneLocalMemories[i].write((uint32_t)(rs1Vec[i] + imm), rs2Vec[i]);
                    }
                }
            }
            else {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }
        }
        // Otherwise
        else {
            if(type == +VStoreType::VSTORE) {
                const uint32_t addr = reg[rs1] + imm;

                LOGV_FENN_ISE << "VSTORE " << rs2 << " " << rs1 << " " << imm;
                
                m_VectorDataMemory.writeVector(addr, readVReg(rs2));
            }
            else {
                throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
            }
        }
        break;
    }
    
    case VectorOpCode::VSEL:
    {
        const auto [funct7, rs2, rs1, funct3, rd] = decodeRType(inst);
        LOGV_FENN_ISE << "VSEL " << rs1 << " " << rs2;
        LOGV_FENN_ISE << "\t" << rd;
        const uint32_t mask = reg[rs1];
        auto &oldRdVec = readVReg(rd);
        const auto &rs2Vec = readVReg(rs2);
        Vector newRdVec;
        for(size_t i = 0; i < 32; i++) {
            newRdVec[i] = (mask & (1 << i)) ? rs2Vec[i] : oldRdVec[i];
        }
        writeVReg(rd, newRdVec);
        break;
    }
    
    case VectorOpCode::VTST:
    {
        const auto [funct7, rs2, rs1, funct3, rd] = decodeRType(inst);
        const uint32_t val = calcTestResult(inst, rs2, rs1, funct3);
        LOGV_FENN_ISE << "\t" << rd;
        if (rd != 0) {
            reg[rd] = val;
        }
        break;
    }
    }
}
//------------------------------------------------------------------------
void VectorProcessor::setInstructions(const std::vector<uint32_t> &instructions)
{
    // Zero saturation count
    m_SaturationCount.assign(instructions.size(), 0);
}
//------------------------------------------------------------------------
void VectorProcessor::resetStats()
{
    // Zero saturation count
    m_SaturationCount.assign(m_SaturationCount.size(), 0);
}
//------------------------------------------------------------------------
void VectorProcessor::dumpRegisters() const
{
    // Dump standard register file
    std::cout << "Vector processor register file:" << std::endl;
    for(int i = 0; i < 32; i++) {
        std::cout << "\tv" << i << " = ";
        for(int j = 0; j < 32; j++) {
            std::cout << std::hex << std::setw(4) << std::setfill('0') << m_VReg[i][j] << ", ";
        }
        std::cout << std::endl;
    }
}
//------------------------------------------------------------------------
void VectorProcessor::dumpMemories(const std::string &prefix, size_t deviceIndex) const
{
    m_VectorDataMemory.dump(prefix + "vector_data_" + std::to_string(deviceIndex) + ".csv");

    for(size_t i = 0; i < m_LaneLocalMemories.size(); i++) {
        m_LaneLocalMemories[i].dump(prefix + "lane_local_data_" + std::to_string(deviceIndex) + "_" + std::to_string(i) + ".csv");
    }
}
//------------------------------------------------------------------------
size_t VectorProcessor::getNumInstructionsExecuted(const std::array<size_t, 32> &counts, Common::VectorOpCode opCode) const
{
    return counts[static_cast<uint32_t>(opCode)];
}
//------------------------------------------------------------------------
size_t VectorProcessor::getNumMemory(const std::array<size_t, 32> &counts) const
{
    using namespace Common;

    return (getNumInstructionsExecuted(counts, VectorOpCode::VLOAD)
            + getNumInstructionsExecuted(counts, VectorOpCode::VSTORE));
}
//------------------------------------------------------------------------
size_t VectorProcessor::getNumALU(const std::array<size_t, 32> &counts) const
{
    return getNumInstructionsExecuted(counts, Common::VectorOpCode::VSOP);
}
//------------------------------------------------------------------------
std::array<uint16_t, 32> VectorProcessor::sampleRNG()
{
    constexpr uint16_t a = 13;
    constexpr uint16_t b = 5;
    constexpr uint16_t c = 10;
    constexpr uint16_t d = 9;

    std::array<uint16_t, 32> result;
    for(size_t i = 0; i < 32; i++) {
        uint16_t s0 = (uint16_t)m_S0[i];
        uint16_t s1 = (uint16_t)m_S1[i];

        result[i] = (rol(s0 + s1, d) + s0);

        s1 ^= s0;
        s0 = rol(s0, a ) ^ s1 ^ (s1 << b);
        s1 = rol(s1, c);

        m_S0[i] = (int16_t)s0;
        m_S1[i] = (int16_t)s1;
    }

    return result;
}
//------------------------------------------------------------------------
Vector VectorProcessor::calcOpResult(uint32_t inst, uint32_t funct7, uint32_t rs2, uint32_t rs1, 
                                     uint32_t funct3, size_t &saturateCount)
{
    using namespace Common;

    const auto &val = readVReg(rs1);
    const auto &val2 = readVReg(rs2);

    // Split funct7 into mode and fixed point position
    const uint32_t fixedPoint = (funct7 & 0b1111);
    size_t *saturateCountPtr = ((funct7 >> 4) & 0b100) ? &saturateCount : nullptr;
    switch(getVOpType(funct7, funct3))
    {
    case VOpType::VADD:
    {
        LOGV_FENN_ISE << "VADD " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr, 
                        [](int16_t a, int16_t b){ return a + b; });
    }

    case VOpType::VSUB:
    {
        LOGV_FENN_ISE << "VSUB " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr,
                        [](int16_t a, int16_t b){ return a - b; });
    }

    case VOpType::VAND:
    {
        LOGV_FENN_ISE << "VAND " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr,
                        [](int16_t a, int16_t b){ return a & b; });
    }

    case VOpType::VSLL:
    {
        LOGV_FENN_ISE << "VSLL " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr,
                        [](int16_t a, int16_t b){ return a << b; });
    }
    case VOpType::VSRA:
    {
        LOGV_FENN_ISE << "VSRA " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr,
                        [](int16_t a, int16_t b){ return a >> b; });
    }
    
    case VOpType::VMUL:
    {
        LOGV_FENN_ISE << "VMUL " << rs1 << " " << rs2;
        return binaryOp(val, val2, saturateCountPtr,
                        [fixedPoint](int16_t a, int16_t b)
                        {
                            return (a * b) >> fixedPoint; 
                        });
    }

    case VOpType::VMUL_RN:
    {
        LOGV_FENN_ISE << "VMUL_RN " << rs1 << " " << rs2;
        const int16_t half = 1 << (fixedPoint - 1);
        return binaryOp(val, val2, saturateCountPtr,
                        [half, fixedPoint](int16_t a, int16_t b)
                        {
                            auto product = (a * b) + half;
                            return product >> fixedPoint; 
                        });
    }

    case VOpType::VMUL_RS:
    {
        LOGV_FENN_ISE << "VMUL_RS " << rs1 << " " << rs2;
        // Sample from RNG
        const auto r = sampleRNG();

        // Mask out bits corresponding to fractional bits in our format
        Vector maskedStoch;
        const uint16_t mask = (1 << fixedPoint) - 1;
        std::transform(r.cbegin(), r.cend(), maskedStoch.begin(), 
                        [mask](uint16_t a){ return (int16_t)(a & mask); });

        Vector result;
        if(saturateCountPtr) {
            for(size_t i = 0; i < 32; i++) {
                auto product = (val[i] * val2[i]) + maskedStoch[i];
                result[i] = saturate(product >> fixedPoint, *saturateCountPtr);
            }
        }
        else {
            for(size_t i = 0; i < 32; i++) {
                auto product = (val[i] * val2[i]) + maskedStoch[i];
                result[i] = product >> fixedPoint;

            }
        }
        return result;
    }
     
    default:
    {
        throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
    }
    }
}
//------------------------------------------------------------------------
Vector VectorProcessor::calcOpImmResult(uint32_t inst, int32_t imm, uint32_t rs1, uint32_t funct3)
{
    using namespace Common;

    const auto &val = readVReg(rs1);

    // Extract shift from immediate
    const uint32_t shamt = imm & 0b1111;
    switch(getVOpImmType(imm, funct3))
    {
    case VOpImmType::VSLLI:
    {
        LOGV_FENN_ISE << "VSLLI " << rs1;
        return unaryOp(val, nullptr,
                       [shamt](int16_t a)
                       {
                           return a << shamt; 
                       });
    }
    
    case VOpImmType::VSRAI:
    {
        LOGV_FENN_ISE << "VSRAI " << rs1;
        return unaryOp(val, nullptr,
                        [shamt](int16_t a)
                        {
                            return a >> shamt; 
                        });
    }

    case VOpImmType::VSRAI_RN:
    {
        LOGV_FENN_ISE << "VSRAI_RN " << rs1;
        const int16_t half = 1 << (shamt - 1);
        return unaryOp(val, nullptr,
                       [half, shamt](int16_t a)
                       {
                           return (a + half) >> shamt; 
                       });
    }

    case VOpImmType::VSRAI_RS:
    {
        LOGV_FENN_ISE << "VSRAI_RS " << rs1;
        // Sample from RNG
        const auto r = sampleRNG();

        // Mask out bits corresponding to fractional bits in our format
        Vector maskedStoch;
        const uint16_t mask = (1 << shamt) - 1;
        std::transform(r.cbegin(), r.cend(), maskedStoch.begin(), 
                        [mask](uint16_t a){ return (int16_t)(a & mask); });

        return binaryOp(val, maskedStoch, nullptr,
                        [shamt](int16_t a, int16_t r)
                        {
                            return (a + r) >> shamt;
                        });
    }
     
    default:
    {
        throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
    }
    }
}
//------------------------------------------------------------------------
uint32_t VectorProcessor::calcTestResult(uint32_t inst, uint32_t rs2, uint32_t rs1, uint32_t funct3) const
{
    using namespace Common;

    const auto &val = readVReg(rs1);
    const auto &val2 = readVReg(rs2);
    
    switch(getVTstType(funct3))
    {
    case VTstType::VTEQ:
    {
        LOGV_FENN_ISE << "VTEQ " << rs1 << " " << rs2;
        return maskOp(val, val2, [](int16_t a, int16_t b){ return a == b; });
    }

    case VTstType::VTNE:
    {
        LOGV_FENN_ISE << "VTNE " << rs1 << " " << rs2;
        return maskOp(val, val2, [](int16_t a, int16_t b){ return a != b; });
    }
    case VTstType::VTLT:
    {
        LOGV_FENN_ISE << "VTLT " << rs1 << " " << rs2;
        return maskOp(val, val2, [](int16_t a, int16_t b){ return a < b; });
    }
    case VTstType::VTGE:
    {
        LOGV_FENN_ISE << "VTGE " << rs1 << " " << rs2;
        return maskOp(val, val2, [](int16_t a, int16_t b){ return a >= b; });
    }
    default:
    {
        throw Exception(Exception::Cause::ILLEGAL_INSTRUCTION, inst);
    }
    }
}
//------------------------------------------------------------------------
void VectorProcessor::writeVReg(size_t reg, const Vector &vector, uint32_t delay)
{
    m_VReg[reg] = vector;
    m_VRegDelay[reg] = delay;
}
//------------------------------------------------------------------------
const Vector &VectorProcessor::readVReg(size_t reg) const
{
    if(m_VRegDelay[reg] > 0) {
        throw Exception(Exception::Cause::RAW_HAZARD, reg);
    }

    return m_VReg[reg];
}
}   // namespace FeNN::ISE::