/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Gguf.cpp
 * PURPOSE:    Implementation for GGUF readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.Gguf.h"

#include <Mile.Json.h>
#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const std::uint64_t g_MaximumHeaderSize = 256ULL << 20;
    const std::uint64_t g_MaximumEntries = 1ULL << 18;
    const std::uint32_t g_MaximumArrayDepth = 16;

    struct ValueType
    {
        const char* Name;
        std::uint32_t Size;
    };

    // Indexed by gguf_metadata_value_type. Strings and arrays have a
    // variable length and are handled separately.
    const ValueType g_ValueTypes[] =
    {
        { "UINT8", 1 },
        { "INT8", 1 },
        { "UINT16", 2 },
        { "INT16", 2 },
        { "UINT32", 4 },
        { "INT32", 4 },
        { "FLOAT32", 4 },
        { "BOOL", 1 },
        { "STRING", 0 },
        { "ARRAY", 0 },
        { "UINT64", 8 },
        { "INT64", 8 },
        { "FLOAT64", 8 },
    };

    struct TensorType
    {
        const char* Name;
        std::uint32_t Elements;
        std::uint32_t Bytes;
    };

    // Indexed by ggml_type. Removed types retain their original slots.
    // https://github.com/ggml-org/ggml/blob/
    // d314a447da2df37401c19a97b6fa07d287fcf0ca/include/ggml.h
    // https://github.com/ggml-org/ggml/blob/
    // d314a447da2df37401c19a97b6fa07d287fcf0ca/src/ggml-common.h
    const TensorType g_TensorTypes[] =
    {
        { "F32", 1, 4 },
        { "F16", 1, 2 },
        { "Q4_0", 32, 18 },
        { "Q4_1", 32, 20 },
        {},
        {},
        { "Q5_0", 32, 22 },
        { "Q5_1", 32, 24 },
        { "Q8_0", 32, 34 },
        { "Q8_1", 32, 36 },
        { "Q2_K", 256, 84 },
        { "Q3_K", 256, 110 },
        { "Q4_K", 256, 144 },
        { "Q5_K", 256, 176 },
        { "Q6_K", 256, 210 },
        { "Q8_K", 256, 292 },
        { "IQ2_XXS", 256, 66 },
        { "IQ2_XS", 256, 74 },
        { "IQ3_XXS", 256, 98 },
        { "IQ1_S", 256, 50 },
        { "IQ4_NL", 32, 18 },
        { "IQ3_S", 256, 110 },
        { "IQ2_S", 256, 82 },
        { "IQ4_XS", 256, 136 },
        { "I8", 1, 1 },
        { "I16", 1, 2 },
        { "I32", 1, 4 },
        { "I64", 1, 8 },
        { "F64", 1, 8 },
        { "IQ1_M", 256, 56 },
        { "BF16", 1, 2 },
        {},
        {},
        {},
        { "TQ1_0", 256, 54 },
        { "TQ2_0", 256, 66 },
        {},
        {},
        {},
        { "MXFP4", 32, 17 },
        { "NVFP4", 64, 36 },
        { "Q1_0", 128, 18 },
        { "Q2_0", 64, 18 },
        { "F8_E4M3", 1, 1 },
    };

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveHeadersSize, VT_UI8 },
        { SevenZipArchiveBigEndian, VT_BOOL },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveOffset, VT_UI8 },
        { SevenZipArchiveCharacteristics, VT_BSTR },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct TensorItem
    {
        std::wstring Path;
        std::wstring Characteristics;
        std::uint64_t Offset = 0;
        std::uint64_t Size = 0;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Gguf : public Mile::ComObject<Gguf, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_HeaderSize = 0;
        bool m_BigEndian = false;
        std::uint64_t m_HeaderLimit = 0;
        std::uint64_t m_BufferOffset = 0;
        std::vector<std::uint8_t> m_HeaderBuffer;
        std::string m_Manifest;
        std::vector<TensorItem> m_Items;
        std::mutex m_Lock;

    private:

        std::uint8_t ReadUInt8(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(
            _In_ const void* BaseAddress)
        {
            return this->m_BigEndian
                ? ::MoMileFixedIntegerReadBigEndian16(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(
            _In_ const void* BaseAddress)
        {
            return this->m_BigEndian
                ? ::MoMileFixedIntegerReadBigEndian32(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return this->m_BigEndian
                ? ::MoMileFixedIntegerReadBigEndian64(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
        }

        HRESULT ReadFileStream(
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ std::size_t BytesToRead)
        {
            if (Offset > this->m_PhysicalSize ||
                BytesToRead > this->m_PhysicalSize - Offset)
            {
                return S_FALSE;
            }

            std::lock_guard<std::mutex> Guard(this->m_Lock);
            HRESULT hr = this->m_FileStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                return hr;
            }

            std::size_t TotalBytesRead = 0;
            hr = ::NanaZipCodecsReadInputStream(
                this->m_FileStream,
                Buffer,
                BytesToRead,
                &TotalBytesRead);
            if (S_OK != hr)
            {
                return hr;
            }
            return TotalBytesRead == BytesToRead ? S_OK : S_FALSE;
        }

        std::wstring GetTensorPath(
            std::string const& Name)
        {
            // A tensor name is a label, not a directory or a stream name.
            const char Hex[] = "0123456789ABCDEF";
            std::string Path = "tensors\\";
            for (std::size_t Index = 0; Index < Name.size(); ++Index)
            {
                std::uint8_t Code = static_cast<std::uint8_t>(Name[Index]);
                if (Code < ' ' ||
                    std::strchr("%/\\:*?\"<>|", Code) ||
                    (Index + 1 == Name.size() &&
                        (Code == '.' || Code == ' ')))
                {
                    Path += '%';
                    Path += Hex[Code >> 4];
                    Path += Hex[Code & 15];
                }
                else
                {
                    Path += Name[Index];
                }
            }
            return Mile::ToWideString(CP_UTF8, Path);
        }

        // Buffer consecutive length fields in tokenizer vocabularies. Only
        // read ahead over bytes known to belong to the remaining records.
        HRESULT ReadHeaderData(
            _Out_ PVOID Buffer,
            _In_ std::size_t Size,
            _In_ std::uint64_t MinimumSize = 0)
        {
            std::uint64_t Remaining = this->m_HeaderLimit - this->m_HeaderSize;
            if (Size > Remaining || MinimumSize > Remaining)
            {
                return S_FALSE;
            }
            PBYTE Output = static_cast<PBYTE>(Buffer);
            while (Size)
            {
                std::size_t Index = static_cast<std::size_t>(
                    this->m_HeaderSize - this->m_BufferOffset);
                if (Index >= this->m_HeaderBuffer.size())
                {
                    if (MinimumSize <= Size)
                    {
                        HRESULT hr = this->ReadFileStream(
                            this->m_HeaderSize,
                            Output,
                            Size);
                        if (S_OK == hr)
                        {
                            this->m_HeaderSize += Size;
                        }
                        return hr;
                    }
                    this->m_BufferOffset = this->m_HeaderSize;
                    this->m_HeaderBuffer.resize(static_cast<std::size_t>(
                        (std::min<std::uint64_t>)(MinimumSize, g_BufferSize)));
                    HRESULT hr = this->ReadFileStream(
                        this->m_BufferOffset,
                        this->m_HeaderBuffer.data(),
                        this->m_HeaderBuffer.size());
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Index = 0;
                }
                std::size_t Length = (std::min)(
                    Size,
                    this->m_HeaderBuffer.size() - Index);
                std::memcpy(
                    Output,
                    this->m_HeaderBuffer.data() + Index,
                    Length);
                Output += Length;
                Size -= Length;
                this->m_HeaderSize += Length;
                MinimumSize -= (std::min<std::uint64_t>)(MinimumSize, Length);
            }
            return S_OK;
        }

        HRESULT ReadString(
            std::string& Value,
            _In_ std::uint32_t MaximumLength,
            _In_ std::uint64_t MinimumSize)
        {
            std::uint64_t Length = 0;
            HRESULT hr = this->ReadHeaderData(&Length, 8, MinimumSize);
            if (S_OK != hr)
            {
                return hr;
            }
            Length = this->ReadUInt64(&Length);
            if (!Length || Length > MaximumLength)
            {
                return S_FALSE;
            }
            Value.resize(static_cast<std::size_t>(Length));
            hr = this->ReadHeaderData(Value.data(), Value.size());
            if (S_OK != hr)
            {
                return hr;
            }
            if (Value.find('\0') != std::string::npos ||
                !::MultiByteToWideChar(
                    CP_UTF8,
                    MB_ERR_INVALID_CHARS,
                    Value.data(),
                    static_cast<int>(Value.size()),
                    nullptr,
                    0))
            {
                return S_FALSE;
            }
            return S_OK;
        }

        // Keep large token and score arrays out of the generated index.
        // Record the element type, count and exact extent instead.
        HRESULT ReadArray(
            _In_ std::uint32_t Depth,
            nlohmann::json& Value)
        {
            if (Depth >= g_MaximumArrayDepth)
            {
                return S_FALSE;
            }
            std::uint8_t Header[12];
            HRESULT hr = this->ReadHeaderData(Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Type = this->ReadUInt32(Header);
            std::uint64_t Count = this->ReadUInt64(Header + 4);
            if (Type >= std::size(g_ValueTypes))
            {
                return S_FALSE;
            }
            std::uint64_t Start = this->m_HeaderSize;
            std::uint32_t Width = g_ValueTypes[Type].Size;
            if (Count > (this->m_HeaderLimit - Start) / (Width ? Width : 8))
            {
                return S_FALSE;
            }
            if (Width)
            {
                this->m_HeaderSize += Count * Width;
            }
            else if (Type == GGUF_METADATA_VALUE_TYPE_STRING)
            {
                for (std::uint64_t Index = 0; Index < Count; ++Index)
                {
                    std::uint64_t Size = 0;
                    hr = this->ReadHeaderData(&Size, 8, (Count - Index) * 8);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Size = this->ReadUInt64(&Size);
                    if (Size > this->m_HeaderLimit - this->m_HeaderSize)
                    {
                        return S_FALSE;
                    }
                    this->m_HeaderSize += Size;
                }
            }
            else
            {
                for (std::uint64_t Index = 0; Index < Count; ++Index)
                {
                    hr = this->ReadArray(Depth + 1, Value);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            if (!Depth)
            {
                Value["element_type"] = g_ValueTypes[Type].Name;
                Value["count"] = Count;
                Value["offset"] = Start;
                Value["size"] = this->m_HeaderSize - Start;
            }
            return S_OK;
        }

        HRESULT ReadValue(
            std::string const& Key,
            _In_ std::uint32_t Type,
            nlohmann::json& Value)
        {
            if (Type >= std::size(g_ValueTypes))
            {
                return S_FALSE;
            }
            if (Type == GGUF_METADATA_VALUE_TYPE_ARRAY)
            {
                return this->ReadArray(0, Value);
            }

            std::uint8_t Data[8];
            HRESULT hr = this->ReadHeaderData(
                Data,
                Type == GGUF_METADATA_VALUE_TYPE_STRING
                    ? 8
                    : g_ValueTypes[Type].Size);
            if (S_OK != hr)
            {
                return hr;
            }
            switch (Type)
            {
            case GGUF_METADATA_VALUE_TYPE_UINT8:
                Value = this->ReadUInt8(Data);
                break;
            case GGUF_METADATA_VALUE_TYPE_INT8:
                Value = static_cast<std::int8_t>(this->ReadUInt8(Data));
                break;
            case GGUF_METADATA_VALUE_TYPE_UINT16:
                Value = this->ReadUInt16(Data);
                break;
            case GGUF_METADATA_VALUE_TYPE_INT16:
                Value = static_cast<std::int16_t>(this->ReadUInt16(Data));
                break;
            case GGUF_METADATA_VALUE_TYPE_UINT32:
                Value = this->ReadUInt32(Data);
                break;
            case GGUF_METADATA_VALUE_TYPE_INT32:
                Value = static_cast<std::int32_t>(this->ReadUInt32(Data));
                break;
            case GGUF_METADATA_VALUE_TYPE_UINT64:
                Value = this->ReadUInt64(Data);
                break;
            case GGUF_METADATA_VALUE_TYPE_INT64:
                Value = static_cast<std::int64_t>(this->ReadUInt64(Data));
                break;
            case GGUF_METADATA_VALUE_TYPE_FLOAT32:
            {
                std::uint32_t Bits = this->ReadUInt32(Data);
                float Number;
                std::memcpy(&Number, &Bits, sizeof(Number));
                Value = Number;
                break;
            }
            case GGUF_METADATA_VALUE_TYPE_FLOAT64:
            {
                std::uint64_t Bits = this->ReadUInt64(Data);
                double Number;
                std::memcpy(&Number, &Bits, sizeof(Number));
                Value = Number;
                break;
            }
            case GGUF_METADATA_VALUE_TYPE_BOOL:
            {
                std::uint8_t Byte = this->ReadUInt8(Data);
                if (Byte > 1)
                {
                    return S_FALSE;
                }
                Value = static_cast<bool>(Byte);
                break;
            }
            case GGUF_METADATA_VALUE_TYPE_STRING:
            {
                std::uint64_t Size = this->ReadUInt64(Data);
                if (Size > this->m_HeaderLimit - this->m_HeaderSize)
                {
                    return S_FALSE;
                }
                // Preserve embedded JSON such as tokenizer.huggingface.json
                // verbatim, without its length prefix.
                bool IsJson = Key.size() >= 5 &&
                    !Key.compare(Key.size() - 5, 5, ".json");
                if (IsJson)
                {
                    TensorItem Item;
                    Item.Path = L"metadata\\" +
                        Mile::ToWideString(CP_UTF8, Key);
                    Item.Characteristics = L"JSON";
                    Item.Offset = this->m_HeaderSize;
                    Item.Size = Size;
                    this->m_Items.push_back(std::move(Item));
                }
                if (IsJson || Size > g_BufferSize)
                {
                    Value["offset"] = this->m_HeaderSize;
                    Value["size"] = Size;
                    this->m_HeaderSize += Size;
                    break;
                }
                std::string Text(static_cast<std::size_t>(Size), '\0');
                hr = this->ReadHeaderData(Text.data(), Text.size());
                if (S_OK != hr)
                {
                    return hr;
                }
                Value = std::move(Text);
                break;
            }
            default:
                return S_FALSE;
            }
            return S_OK;
        }

        HRESULT ReadTensor(
            _In_ std::uint64_t Remaining,
            nlohmann::json& Tensors)
        {
            std::string Name;
            HRESULT hr = this->ReadString(
                Name,
                GGUF_MAX_TENSOR_NAME_LENGTH,
                Remaining * 24);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Tensors.contains(Name))
            {
                return S_FALSE;
            }

            std::uint32_t Rank = 0;
            hr = this->ReadHeaderData(&Rank, sizeof(Rank));
            if (S_OK != hr)
            {
                return hr;
            }
            Rank = this->ReadUInt32(&Rank);
            if (Rank > GGUF_MAX_DIMENSIONS)
            {
                return S_FALSE;
            }
            std::uint8_t Fields[GGUF_MAX_DIMENSIONS * 8 + 12];
            hr = this->ReadHeaderData(Fields, Rank * 8 + 12);
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Type = this->ReadUInt32(Fields + Rank * 8);
            if (Type >= std::size(g_TensorTypes) || !g_TensorTypes[Type].Name)
            {
                return S_FALSE;
            }
            auto const& Block = g_TensorTypes[Type];
            std::uint64_t Row = Rank ? this->ReadUInt64(Fields) : 1;
            if (Row % Block.Elements)
            {
                return S_FALSE;
            }
            nlohmann::json Shape = nlohmann::json::array();
            std::uint64_t Elements = 1;
            for (std::uint32_t Index = 0; Index < Rank; ++Index)
            {
                std::uint64_t Size = this->ReadUInt64(Fields + Index * 8);
                if (Size > INT64_MAX || (Size && Elements > INT64_MAX / Size))
                {
                    return S_FALSE;
                }
                Elements *= Size;
                Shape.push_back(Size);
            }
            // Offsets include alignment gaps. A tensor's length does not.
            std::uint64_t Blocks = Elements / Block.Elements;
            if (Blocks > this->m_PhysicalSize / Block.Bytes)
            {
                return S_FALSE;
            }
            TensorItem Item;
            Item.Path = this->GetTensorPath(Name);
            Item.Characteristics = Mile::ToWideString(
                CP_UTF8,
                std::string(Block.Name) + " " + Shape.dump());
            Item.Offset = this->ReadUInt64(Fields + Rank * 8 + 4);
            Item.Size = Blocks * Block.Bytes;
            auto& Tensor = Tensors[Name];
            Tensor["type"] = Block.Name;
            Tensor["shape"] = std::move(Shape);
            Tensor["relative_offset"] = Item.Offset;
            Tensor["size"] = Item.Size;
            this->m_Items.push_back(std::move(Item));
            return S_OK;
        }

        HRESULT OpenImage(
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            gguf_header_t Header = {};
            HRESULT hr = this->ReadFileStream(0, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            if (std::memcmp(&Header.magic, GGUF_MAGIC, 4))
            {
                return S_FALSE;
            }
            // The magic is always literal. Version 3 added big-endian files.
            this->m_BigEndian = this->ReadUInt32(&Header.version) == 0x03000000;
            std::uint32_t Version = this->ReadUInt32(&Header.version);
            std::uint64_t Count = this->ReadUInt64(&Header.tensor_count);
            std::uint64_t Pairs = this->ReadUInt64(&Header.metadata_kv_count);
            this->m_HeaderSize = sizeof(Header);
            this->m_HeaderLimit = (std::min)(
                this->m_PhysicalSize,
                g_MaximumHeaderSize);
            if ((Version != 2 && Version != 3) ||
                Count > g_MaximumEntries ||
                Pairs > g_MaximumEntries ||
                Count * 24 + Pairs * 12 > this->m_HeaderLimit - sizeof(Header))
            {
                return S_FALSE;
            }

            // GGUF has a binary directory, not a JSON header. Offer a
            // generated index separately from any embedded JSON strings.
            this->m_Items.emplace_back();
            nlohmann::json Manifest;
            Manifest["format"] = "GGUF";
            Manifest["version"] = Version;
            Manifest["byte_order"] = this->m_BigEndian ? "big" : "little";
            auto& Metadata = Manifest["metadata"];
            Metadata = nlohmann::json::object();
            std::uint32_t Alignment = GGUF_DEFAULT_ALIGNMENT;
            for (std::uint64_t Index = 0; Index < Pairs; ++Index)
            {
                std::string Key;
                hr = this->ReadString(
                    Key,
                    GGUF_MAX_KEY_LENGTH,
                    (Pairs - Index) * 12 + Count * 24);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Metadata.contains(Key) ||
                    Key.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyz"
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") !=
                        std::string::npos)
                {
                    return S_FALSE;
                }
                std::uint32_t Type = 0;
                hr = this->ReadHeaderData(&Type, sizeof(Type));
                if (S_OK != hr)
                {
                    return hr;
                }
                Type = this->ReadUInt32(&Type);
                auto& Value = Metadata[Key];
                hr = this->ReadValue(Key, Type, Value);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Key == "general.alignment")
                {
                    if (Type != GGUF_METADATA_VALUE_TYPE_UINT32)
                    {
                        return S_FALSE;
                    }
                    Alignment = static_cast<std::uint32_t>(
                        Mile::Json::ToUInt64(Value));
                    if (!Alignment || Alignment % 8)
                    {
                        return S_FALSE;
                    }
                }
            }

            auto& Tensors = Manifest["tensors"];
            Tensors = nlohmann::json::object();
            std::size_t First = this->m_Items.size();
            for (std::uint64_t Index = 0; Index < Count; ++Index)
            {
                hr = this->ReadTensor(Count - Index, Tensors);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            this->m_HeaderBuffer.clear();
            if (Count)
            {
                this->m_HeaderSize +=
                    (Alignment - this->m_HeaderSize % Alignment) % Alignment;
            }
            if (this->m_HeaderSize > this->m_PhysicalSize)
            {
                return S_FALSE;
            }
            std::sort(
                this->m_Items.begin() + First,
                this->m_Items.end(),
                [](
                    TensorItem const& Left,
                    TensorItem const& Right)
                {
                    return std::tie(Left.Offset, Left.Size, Left.Path) <
                        std::tie(Right.Offset, Right.Size, Right.Path);
                });
            std::uint64_t End = this->m_HeaderSize;
            for (std::size_t Index = First;
                Index < this->m_Items.size();
                ++Index)
            {
                TensorItem& Item = this->m_Items[Index];
                if (Item.Offset % Alignment ||
                    Item.Offset > this->m_PhysicalSize - this->m_HeaderSize)
                {
                    return S_FALSE;
                }
                Item.Offset += this->m_HeaderSize;
                if (Item.Offset < End ||
                    Item.Size > this->m_PhysicalSize - Item.Offset)
                {
                    return S_FALSE;
                }
                End = Item.Offset + Item.Size;
            }

            Manifest["alignment"] = Alignment;
            Manifest["data_offset"] = this->m_HeaderSize;
            this->m_Manifest = Manifest.dump(
                2,
                ' ',
                false,
                nlohmann::json::error_handler_t::replace);
            TensorItem& Item = this->m_Items.front();
            Item.Path = L"manifest.generated.json";
            Item.Characteristics = L"JSON (generated)";
            Item.Size = this->m_Manifest.size();
            if (OpenCallback)
            {
                std::uint64_t Files = this->m_Items.size();
                return OpenCallback->SetCompleted(&Files, nullptr);
            }
            return S_OK;
        }

        HRESULT ExtractItemData(
            TensorItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            std::vector<std::uint8_t>& Buffer,
            _In_ std::uint64_t Completed,
            _Out_ PINT32 OutOperationResult)
        {
            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            std::uint64_t Position = 0;
            while (Position < Item.Size)
            {
                std::uint32_t Size = static_cast<std::uint32_t>(
                    (std::min)(Item.Size - Position, Buffer.size()));
                HRESULT hr = S_OK;
                if (!Item.Offset)
                {
                    std::memcpy(
                        Buffer.data(),
                        this->m_Manifest.data() + Position,
                        Size);
                }
                else
                {
                    hr = this->ReadFileStream(
                        Item.Offset + Position,
                        Buffer.data(),
                        Size);
                }
                if (FAILED(hr))
                {
                    return hr;
                }
                if (S_OK != hr)
                {
                    *OutOperationResult =
                        SevenZipExtractOperationResultDataError;
                    return S_OK;
                }
                if (OutputStream)
                {
                    std::uint32_t Written = 0;
                    while (Written < Size)
                    {
                        std::uint32_t Processed = 0;
                        hr = OutputStream->Write(
                            Buffer.data() + Written,
                            Size - Written,
                            &Processed);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        if (!Processed || Processed > Size - Written)
                        {
                            return E_FAIL;
                        }
                        Written += Processed;
                    }
                }
                Position += Size;
                if (Position < Item.Size)
                {
                    std::uint64_t Progress = Completed + (std::min)(
                        Position,
                        UINT64_MAX - Completed);
                    hr = ExtractCallback->SetCompleted(&Progress);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            return S_OK;
        }

    public:

        Gguf()
        {
        }

        virtual ~Gguf()
        {
            this->Close();
        }

        HRESULT STDMETHODCALLTYPE Open(
            _In_ IInStream* Stream,
            _In_opt_ const PUINT64 MaxCheckStartPosition,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            UNREFERENCED_PARAMETER(MaxCheckStartPosition);

            if (!Stream)
            {
                return E_INVALIDARG;
            }

            this->Close();

            std::uint64_t BundleSize = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &BundleSize);
            if (S_OK != hr)
            {
                return hr;
            }
            if (!BundleSize || BundleSize > INT64_MAX)
            {
                return S_FALSE;
            }

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();
            this->m_PhysicalSize = BundleSize;
            hr = this->OpenImage(OpenCallback);
            if (S_OK != hr)
            {
                this->Close();
                return hr;
            }

            this->m_IsInitialized = true;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Close()
        {
            this->m_IsInitialized = false;
            this->m_PhysicalSize = 0;
            this->m_HeaderSize = 0;
            this->m_BigEndian = false;
            this->m_HeaderLimit = 0;
            this->m_BufferOffset = 0;
            this->m_HeaderBuffer.clear();
            this->m_Manifest.clear();
            this->m_Items.clear();
            if (this->m_FileStream)
            {
                this->m_FileStream->Release();
                this->m_FileStream = nullptr;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfItems(
            _Out_ PUINT32 NumItems)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!NumItems)
            {
                return E_INVALIDARG;
            }

            *NumItems = static_cast<UINT32>(this->m_Items.size());
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetProperty(
            _In_ UINT32 Index,
            _In_ PROPID PropId,
            _Inout_ LPPROPVARIANT Value)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!Value)
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);
            if (!(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            TensorItem const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                Value->bstrVal = ::SysAllocStringLen(
                    Item.Path.data(),
                    static_cast<UINT>(Item.Path.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
            {
                Value->boolVal = VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            case SevenZipArchiveSize:
            {
                Value->uhVal.QuadPart = Item.Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.Offset ? Item.Size : 0;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveOffset:
            {
                if (Item.Offset)
                {
                    Value->uhVal.QuadPart = Item.Offset;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveCharacteristics:
            {
                Value->bstrVal = ::SysAllocString(Item.Characteristics.c_str());
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            default:
                break;
            }

            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Extract(
            _In_opt_ const PUINT32 Indices,
            _In_ UINT32 NumItems,
            _In_ BOOL TestMode,
            _In_ IArchiveExtractCallback* ExtractCallback)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!ExtractCallback)
            {
                return E_INVALIDARG;
            }

            const bool AllFilesMode = (static_cast<UINT32>(-1) == NumItems);
            if (AllFilesMode)
            {
                NumItems = static_cast<UINT32>(this->m_Items.size());
            }
            else if (NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            std::uint64_t TotalSize = 0;
            for (std::uint32_t Index = 0; Index < NumItems; ++Index)
            {
                std::uint32_t ActualIndex =
                    AllFilesMode ? Index : Indices[Index];
                if (!(ActualIndex < this->m_Items.size()))
                {
                    return E_INVALIDARG;
                }
                TensorItem const& Item = this->m_Items[ActualIndex];
                TotalSize += (std::min)(Item.Size, UINT64_MAX - TotalSize);
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (S_OK != hr)
            {
                return hr;
            }

            const std::int32_t AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            std::vector<std::uint8_t> Buffer(g_BufferSize);
            std::uint64_t Completed = 0;
            for (std::uint32_t Index = 0; Index < NumItems; ++Index)
            {
                std::uint32_t ActualIndex =
                    AllFilesMode ? Index : Indices[Index];
                TensorItem const& Item = this->m_Items[ActualIndex];

                hr = ExtractCallback->SetCompleted(&Completed);
                if (S_OK != hr)
                {
                    return hr;
                }

                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(
                    ActualIndex,
                    &OutputStream,
                    AskMode);
                std::uint64_t Start = Completed;
                Completed += (std::min)(Item.Size, UINT64_MAX - Completed);
                if (S_OK == hr && !OutputStream && !TestMode)
                {
                    continue;
                }

                std::int32_t OperationResult =
                    SevenZipExtractOperationResultSuccess;
                if (S_OK == hr)
                {
                    hr = ExtractCallback->PrepareOperation(AskMode);
                }
                if (S_OK == hr)
                {
                    hr = this->ExtractItemData(
                        Item,
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        Buffer,
                        Start,
                        &OperationResult);
                }
                if (OutputStream)
                {
                    OutputStream->Release();
                }
                if (S_OK != hr)
                {
                    return hr;
                }

                hr = ExtractCallback->SetOperationResult(OperationResult);
                if (S_OK != hr)
                {
                    return hr;
                }
            }

            return ExtractCallback->SetCompleted(&Completed);
        }

        HRESULT STDMETHODCALLTYPE GetArchiveProperty(
            _In_ PROPID PropId,
            _Inout_ LPPROPVARIANT Value)
        {
            if (!Value)
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);

            if (!this->m_IsInitialized)
            {
                return S_OK;
            }

            switch (PropId)
            {
            case SevenZipArchivePhysicalSize:
            {
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveHeadersSize:
            {
                Value->uhVal.QuadPart = this->m_HeaderSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveBigEndian:
            {
                Value->boolVal = this->m_BigEndian
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            default:
                break;
            }

            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfProperties(
            _Out_ PUINT32 NumProps)
        {
            if (!NumProps)
            {
                return E_INVALIDARG;
            }

            *NumProps = static_cast<UINT32>(g_PropertyItemsCount);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetPropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (!(Index < g_PropertyItemsCount))
            {
                return E_INVALIDARG;
            }
            if (!Name || !PropId || !VarType)
            {
                return E_INVALIDARG;
            }

            *Name = nullptr;
            *PropId = g_PropertyItems[Index].Property;
            *VarType = g_PropertyItems[Index].Type;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfArchiveProperties(
            _Out_ PUINT32 NumProps)
        {
            if (!NumProps)
            {
                return E_INVALIDARG;
            }

            *NumProps = static_cast<UINT32>(g_ArchivePropertyItemsCount);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetArchivePropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (!(Index < g_ArchivePropertyItemsCount))
            {
                return E_INVALIDARG;
            }
            if (!Name || !PropId || !VarType)
            {
                return E_INVALIDARG;
            }

            *Name = nullptr;
            *PropId = g_ArchivePropertyItems[Index].Property;
            *VarType = g_ArchivePropertyItems[Index].Type;
            return S_OK;
        }
    };

    IInArchive* CreateGguf()
    {
        return new Gguf();
    }
}
