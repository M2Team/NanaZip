/*
 * PROJECT:    Mouri Internal Library Essentials
 * FILE:       Mile.Helpers.Portable.Base.Unstaged.cpp
 * PURPOSE:    Implementation for unstaged portable essential helper functions
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "Mile.Helpers.Portable.Base.Unstaged.h"

MO_EXTERN_C MO_UINT8 MileDecodeLeb128(
    _Mo_In_ MO_CONSTANT_POINTER BaseAddress,
    _Mo_In_ MO_UINT8 MaximumBits,
    _Mo_In_ MO_BOOL SignedMode,
    _Mo_Out_ PMO_UINT64 OutputValue)
{
    if (!BaseAddress || MaximumBits < 1 || MaximumBits > 64 || !OutputValue)
    {
        // Invalid parameters.
        return 0;
    }
    *OutputValue = 0;

    if (1 == MaximumBits && SignedMode)
    {
        // Signed mode with 1 bit is not valid.
        return 0;
    }

    MO_UINT8 MaximumByteCount = (MaximumBits + 6) / 7;

    MO_UINT8 MaximumByteValidBits = MaximumBits % 7;
    if (MaximumByteValidBits == 0)
    {
        // If the maximum bits is a multiple of 7, we can use all 7 bits of the
        // last byte.
        MaximumByteValidBits = 7;
    }

    MO_UINT8 MaximumByteMask = (1 << MaximumByteValidBits) - 1;

    MO_CONST MO_UINT8* Base = reinterpret_cast<MO_CONST MO_UINT8*>(BaseAddress);

    MO_UINT64 Value = 0;
    MO_UINT8 Index = 0;
    MO_UINT8 Shift = 0;
    MO_UINT8 Byte = 0;
    for (;;)
    {
        if (!(Index < MaximumByteCount))
        {
            // Exceeded maximum bytes.
            return 0;
        }

        Byte = Base[Index++];
        Value |= static_cast<MO_UINT64>(Byte & 0x7F) << Shift;
        Shift += 7;
        if (!(Byte & 0x80))
        {
            // No more bytes.
            break;
        }
    }

    if (SignedMode)
    {
        if (Shift < MaximumBits)
        {
            // Sign extend, second-highest bit is the sign bit
            if (Byte & 0x40)
            {
                Value |= static_cast<MO_UINT64>(-1) << Shift;
            }
        }
        else
        {
            // Clear the top bits beyond MaximumBits.
            Value &= (static_cast<MO_UINT64>(1) << MaximumBits) - 1;

            MO_UINT8 SignBitMask = (1 << (MaximumByteValidBits - 1));
            MO_UINT8 TopBitsMask = ~MaximumByteMask;
            MO_UINT8 TopBitsValue = 0x7F - MaximumByteMask;

            MO_BOOL IsSignBitSet = (Byte & SignBitMask);
            MO_UINT8 TopBits = (Byte & TopBitsMask);
            if ((IsSignBitSet && TopBitsValue != TopBits) ||
                (!IsSignBitSet && 0 != TopBits))
            {
                // Overflow.
                return 0;
            }

            if (IsSignBitSet)
            {
                // Sign extend the value if the sign bit is set.
                if (Value & (static_cast<MO_UINT64>(1) << (MaximumBits - 1)))
                {
                    Value |= static_cast<MO_UINT64>(-1) << MaximumBits;
                }
            }
        }
    }
    else
    {
        if (!(Shift < MaximumBits))
        {
            if (Byte & ~MaximumByteMask)
            {
                // Overflow.
                return 0;
            }
        }
    }

    *OutputValue = Value;
    return Index;
}

MO_EXTERN_C MO_UINT32 MileComputeCrc32(
    _Mo_In_ MO_UINT32 InitialCrc,
    _Mo_In_ MO_CONSTANT_POINTER Buffer,
    _Mo_In_ MO_UINTN Size)
{
    static MO_CONST MO_UINT32 CrcTable[16] =
    {
        0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
        0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
        0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
    };

    MO_UINT32 Crc = InitialCrc;
    MO_CONST MO_UINT8* Data = static_cast<MO_CONST MO_UINT8*>(Buffer);
    for (MO_UINTN Index = 0; Index < Size; ++Index)
    {
        Crc ^= Data[Index];
        Crc = (Crc >> 4) ^ CrcTable[Crc & 0x0FU];
        Crc = (Crc >> 4) ^ CrcTable[Crc & 0x0FU];
    }
    return Crc;
}
