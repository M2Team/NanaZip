/*
 * PROJECT:    Mouri Internal Library Essentials
 * FILE:       Mile.Helpers.Portable.Base.Unstaged.h
 * PURPOSE:    Definition for unstaged portable essential helper functions
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef MILE_PORTABLE_HELPERS_BASE_UNSTAGED
#define MILE_PORTABLE_HELPERS_BASE_UNSTAGED

#include <Mile.Mobility.Portable.Types.h>

/**
 * @brief Decodes a LEB128-encoded value from the specified memory address.
 * @param BaseAddress The memory address to read. The caller must ensure that
 *                    the memory address is valid with at least
 *                    ((MaximumBits + 6) / 7) bytes of readable memory.
 * @param MaximumBits The maximum number of bits for the decoded value. This
 *                    must be between 1 and 64,
 * @param SignedMode If true, the value is treated as a signed integer; otherwise,
 *                   the value is treated as an unsigned integer.
 * @param OutputValue The memory address to store the decoded value. The caller
 *                    must ensure that the memory address is valid with at least
 *                    8 bytes of writable memory.
 * @return The number of processed bytes, or 0 if the decoding failed due to
 *         invalid parameters, overflow, or exceeding the maximum bits.
 */
MO_EXTERN_C MO_UINT8 MileDecodeLeb128(
    _Mo_In_ MO_CONSTANT_POINTER BaseAddress,
    _Mo_In_ MO_UINT8 MaximumBits,
    _Mo_In_ MO_BOOL SignedMode,
    _Mo_Out_ PMO_UINT64 OutputValue);

/**
 * @brief Updates a reflected CRC-32 using the polynomial 0xEDB88320.
 * @param InitialCrc The initial state or the result of the previous call.
 * @param Buffer The memory address of the bytes to process.
 * @param Size The number of bytes to process.
 * @return The updated state without a final XOR. If Size is zero, returns
 *         InitialCrc without reading Buffer.
 * @remarks For CRC-32/ISO-HDLC, start with MO_UINT32_MAX and complement the
 *          result once after processing the last buffer.
 */
MO_EXTERN_C MO_UINT32 MileComputeCrc32(
    _Mo_In_ MO_UINT32 InitialCrc,
    _Mo_In_ MO_CONSTANT_POINTER Buffer,
    _Mo_In_ MO_UINTN Size);

/**
 * @brief Converts a Unix timestamp to a Windows file time.
 * @param UnixTimeSeconds Whole seconds since January 1, 1970, UTC. Negative
 *                        values represent times before the Unix epoch.
 * @param UnixTimeNanoseconds Additional nanoseconds, truncated to 100 ns.
 * @return The number of 100-nanosecond intervals since January 1, 1601, UTC,
 *         or zero if the timestamp is out of range.
 */
MO_EXTERN_C MO_UINT64 MileConvertUnixTimeToFileTime(
    _Mo_In_ MO_INT64 UnixTimeSeconds,
    _Mo_In_ MO_UINT64 UnixTimeNanoseconds);

#endif // !MILE_PORTABLE_HELPERS_BASE_UNSTAGED
