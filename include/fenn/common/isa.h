#pragma once

// Standard C++ includes
#include <tuple>

// Standard C include
#include <cassert>
#include <cstdint>

// Third-party includes
#include "enum.h"

// FeNN common includes
#include "fenn/common/fenn_common_export.h"

//----------------------------------------------------------------------------
// FeNN::Common
//----------------------------------------------------------------------------
namespace FeNN::Common
{
inline constexpr uint32_t mask(uint32_t n)
{
    assert (n <= 32);
    return n == 32 ? 0xffffffff : (1u << n) - 1;
}
// is x <= mask(n) ?
inline constexpr bool inBit(uint32_t x, uint32_t n)
{
    return x <= mask(n);
}

// is x a signed n-bit integer?
inline constexpr bool inSBit(int x, int n)
{
    assert(n < 32);
    return -(1 << (n-1)) <= x && x < (1 << (n-1));
}

inline constexpr bool isValidImm(size_t imm, uint32_t maskBit)
{
    const size_t M = mask(maskBit);
    return (imm < M || ~M <= imm) && (imm & 1) == 0;
}

// Quadrants different sorts of instructions live in
static constexpr uint32_t standardQuadrant = 0b11;
static constexpr uint32_t vectorQuadrant = 0b10;

// **YUCK** this really doesn't belong here - not ISA-related at all!
//static constexpr uint32_t bootAddress = 152;

// Standard RISC-V opcode 
enum class StandardOpCode : uint32_t
{
    LOAD    = 0b00000,
    STORE   = 0b01000,
    BRANCH  = 0b11000,
    JALR    = 0b11001,
    JAL     = 0b11011,
    OP_IMM  = 0b00100,
    OP      = 0b01100,
    LUI     = 0b01101,
    AUIPC   = 0b00101,
    SYSTEM  = 0b11100,
};

// FeNN opcodes
enum class VectorOpCode : uint32_t
{
    VSOP        = 0b00000,
    VLUI        = 0b00001,
    VTST        = 0b00010,
    VSEL        = 0b00011,
    VLOAD       = 0b00100,
    VSTORE      = 0b00101,
    VMOV        = 0b00110,
    VSPC        = 0b01000,
    VSOP_IMM    = 0b01001,
};

// Types of operations in each op-code
// **NOTE** uses Better Enums so they can be printed for debug/disassembly
BETTER_ENUM(LoadType, uint32_t, LB, LH, LW, LBU, LHU, INVALID)
BETTER_ENUM(StoreType, uint32_t, SB, SH, SW, INVALID)
BETTER_ENUM(BranchType, uint32_t, BEQ, BNE, BLT, BGE, BLTU, BGEU, INVALID)
BETTER_ENUM(OpImmType, uint32_t, ADDI, SLLI, CLZ, CTZ, CPOP, SEXT_B, SEXT_H, SLTI,
            SLTIU, XORI, SRLI, SRAI, ORI, ANDI, INVALID)
BETTER_ENUM(OpType, uint32_t, ADD, SUB, SLL, SLT, SLTU, XOR, SRL, SRA, OR, AND, 
            MUL, MAX, MAXU, MIN, MINU, SH1ADD, SH2ADD, SH3ADD, INVALID)
BETTER_ENUM(SystemType, uint32_t, ECALL, EBREAK, CSRRW, CSRRWI, CSRRS, 
            CSRRSI, CSRRC, CSRRCI, INVALID)

BETTER_ENUM(VOpType, uint32_t, VADD, VSUB, VAND, VSLL, VSRA, VMUL, VMUL_RS, VMUL_RN, INVALID)
BETTER_ENUM(VOpImmType, uint32_t, VSLLI, VSRAI, VSRAI_RS, VSRAI_RN, INVALID)
BETTER_ENUM(VTstType, uint32_t, VTEQ, VTNE, VTLT, VTGE, INVALID)
BETTER_ENUM(VMovType, uint32_t, VFILL, VEXTRACT, INVALID)
BETTER_ENUM(VLoadType, uint32_t, VLOAD, VLOAD_L, VLOAD_R0, VLOAD_R1, INVALID)
BETTER_ENUM(VStoreType, uint32_t, VSTORE, VSTORE_L, INVALID)
BETTER_ENUM(VSpcType, uint32_t, VRNG, VANDADD, INVALID)

inline uint32_t addQuadrant(StandardOpCode op)
{
    return (static_cast<uint32_t>(op) << 2) | standardQuadrant;
}

inline uint32_t addQuadrant(VectorOpCode op)
{
    return (static_cast<uint32_t>(op) << 2) | vectorQuadrant;
}

// Standard RISC-V registers
enum class Reg : uint32_t
{
    X0,
    X1,
    X2,
    X3,
    X4,
    X5,
    X6,
    X7,
    X8,
    X9,
    X10,
    X11,
    X12,
    X13,
    X14,
    X15,
    X16,
    X17,
    X18,
    X19,
    X20,
    X21,
    X22,
    X23,
    X24,
    X25,
    X26,
    X27,
    X28,
    X29,
    X30,
    X31,
};

enum class VReg : uint32_t
{
    V0,
    V1,
    V2,
    V3,
    V4,
    V5,
    V6,
    V7,
    V8,
    V9,
    V10,
    V11,
    V12,
    V13,
    V14,
    V15,
    V16,
    V17,
    V18,
    V19,
    V20,
    V21,
    V22,
    V23,
    V24,
    V25,
    V26,
    V27,
    V28,
    V29,
    V30,
    V31,
};

// Control and Status Register
enum class CSR : uint32_t 
{
    MSTATUS                     = 0x300,
    MISA                        = 0x301,
    MIE                         = 0x304,
    MTVEC                       = 0x305,
    MTVT                        = 0x307,
    MSTATUSH                    = 0x310,
    MCOUNTINHIBIT               = 0x320,
    MHPEVENT3                   = 0x323,
    // **TODO**
    MHPEVENT31                  = 0x33F,
    MSCRATCH                    = 0x340,
    MEPC                        = 0x341,
    MCAUSE                      = 0x342,
    MTVAL                       = 0x343,
    MIP                         = 0x344,
    
    MCYCLE                      = 0xB00,
    MINSTRET                    = 0xB02,
    MHPMCOUNTER3                = 0xB03,
    // **TODO**
    MHPMCOUNTER31               = 0xB1F,
    MCYCLEH                     = 0xB80,
    MINSTRETH                   = 0xB82,
    MHPMCOUNTERH3               = 0xB83,
    // **TODO**
    MHPMCOUNTERH31              = 0xB9F,

    MVENDORID                   = 0xF11,
    MARCHID                     = 0xF12,
    MIMPID                      = 0xF13,
    MHARTID                     = 0xF14,
    MCONFIGPTRID                = 0xF15,

    // DMA controller CSRs
    MM2S_SRC_ADDR               = 0xBC0,
    MM2S_DST_ADDR               = 0xBC1,
    MM2S_COUNT                  = 0xBC2,
    MM2S_CONTROL                = 0xBC3,
    S2MM_SRC_ADDR               = 0xBD0,
    S2MM_DST_ADDR               = 0xBD1,
    S2MM_COUNT                  = 0xBD2,
    S2MM_CONTROL                = 0xBD3,

    MM2S_STATUS                 = 0xFC0,
    S2MM_STATUS                 = 0xFD0,

    // Router CSRs
    MASTER_EVENT_ID_BASE        = 0xBE0,
    MASTER_EVENT_BITFIELD       = 0xBE1,
    MASTER_SEND_BARRIER         = 0xBE2,
    SLAVE_BARRIER_COUNT         = 0xBF0,

    SLAVE_EVENT_START_ADDRESS   = 0xFF0,  
    SLAVE_EVENT_END_ADDRESS     = 0xFF1,
    SLAVE_BUFFER_OVERFLOW_COUNT = 0xFF2,
};

// funct7 rs2 rs1 funct3 rd
inline std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t> decodeRType(uint32_t inst)
{
    const uint32_t funct7 = inst >> 25;
    const uint32_t rs2 = (inst >> 20) & 0x1f;
    const uint32_t rs1 = (inst >> 15) & 0x1f;
    const uint32_t funct3 = (inst >> 12) & 7;
    const uint32_t rd = (inst >> 7) & 0x1f;
    return std::make_tuple(funct7, rs2, rs1, funct3, rd);
}

// imm[11:0] rs1 funct3 rd
template<typename I = int32_t>
inline std::tuple<I, uint32_t, uint32_t, uint32_t> decodeIType(uint32_t inst)
{
    const I imm = (I)inst >> 20;
    const uint32_t rs1 = (inst >> 15) & 0x1f;
    const uint32_t funct3 = (inst >> 12) & 7;
    const uint32_t rd = (inst >> 7) & 0x1f;
    return std::make_tuple(imm, rs1, funct3, rd);
}

inline std::tuple<int32_t, uint32_t, uint32_t, uint32_t> decodeSType(uint32_t inst)
{
    const uint32_t rs2 = (inst >> 20) & 0x1f;
    const uint32_t rs1 = (inst >> 15) & 0x1f;
    const uint32_t funct3 = (inst >> 12) & 7;
    const int32_t imm = ((((inst >> 7) & 0x1f) | ((inst >> (25 - 5)) & 0xfe0)) << 20) >> 20;

    return std::make_tuple(imm, rs2, rs1, funct3);
}

// imm[12] imm[10:5] rs2 rs1 funct3 imm[4:1] imm[11]
inline std::tuple<int32_t, uint32_t, uint32_t, uint32_t> decodeBType(uint32_t inst)
{
    int32_t imm = ((inst >> (31 - 12)) & (1 << 12)) |
                  ((inst >> (25 - 5)) & 0x7e0) |
                  ((inst >> (8 - 1)) & 0x1e) |
                  ((inst << (11 - 7)) & (1 << 11));
    imm = (imm << 19) >> 19;

    const uint32_t rs2 = (inst >> 20) & 0x1f;
    const uint32_t rs1 = (inst >> 15) & 0x1f;
    const uint32_t funct3 = (inst >> 12) & 7;
    return std::make_tuple(imm, rs2, rs1, funct3);
}

// imm[31:12] rd
inline std::tuple<int32_t, uint32_t> decodeUType(uint32_t inst)
{
    const int32_t imm =  (int32_t)inst >> 12;
    const uint32_t rd = (inst >> 7) & 0x1f;
    return std::make_tuple(imm, rd);
}

inline std::tuple<int32_t, uint32_t> decodeJType(uint32_t inst)
{
    int32_t imm = ((inst >> (31 - 20)) & (1 << 20)) |
            ((inst >> (21 - 1)) & 0x7fe) |
            ((inst >> (20 - 11)) & (1 << 11)) |
            (inst & 0xff000);
    imm = (imm << 11) >> 11;

    const uint32_t rd = (inst >> 7) & 0x1f;
    return std::make_tuple(imm, rd);
}

FENN_COMMON_EXPORT LoadType getLoadType(uint32_t funct3);

FENN_COMMON_EXPORT StoreType getStoreType(uint32_t funct3);

FENN_COMMON_EXPORT BranchType getBranchType(uint32_t funct3);

FENN_COMMON_EXPORT OpImmType getOpImmType(int32_t imm, uint32_t funct3);

FENN_COMMON_EXPORT OpType getOpType(int32_t funct7, uint32_t funct3);

FENN_COMMON_EXPORT SystemType getSystemType(int32_t imm, uint32_t funct3);

FENN_COMMON_EXPORT VOpType getVOpType(uint32_t funct7, uint32_t funct3);

FENN_COMMON_EXPORT VOpImmType getVOpImmType(int32_t imm, uint32_t funct3);

FENN_COMMON_EXPORT VTstType getVTstType(uint32_t funct3);

FENN_COMMON_EXPORT VMovType getVMovType(uint32_t funct3);

FENN_COMMON_EXPORT std::tuple<VLoadType, bool> getVLoadType(uint32_t funct3);

FENN_COMMON_EXPORT std::tuple<VStoreType, bool> getVStoreType(uint32_t funct3);

FENN_COMMON_EXPORT VSpcType getVSpcType(uint32_t funct3);

template<size_t N>
class Bit {
public:
    Bit(uint32_t v) : v(v)
    {
        assert(inBit(v, N));
    }
    
    template<size_t M>
    Bit(Bit<M> b) : Bit(b.operator uint32_t())
    {
    }
    
    Bit(StandardOpCode s) : Bit(addQuadrant(s))
    {
    }
    
    Bit(VectorOpCode s) : Bit(addQuadrant(s))
    {
    }
    
    Bit(Reg r) : Bit(static_cast<uint32_t>(r))
    {
    }
    
    Bit(VReg v) : Bit(static_cast<uint32_t>(v))
    {
    }
    
    Bit(CSR csr) : Bit(static_cast<uint32_t>(csr))
    {
    }

    operator uint32_t() const{ return v; }
private:
    uint32_t v;
};
}   // FeNN::Common