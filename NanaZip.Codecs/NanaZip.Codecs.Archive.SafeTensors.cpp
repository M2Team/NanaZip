/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.SafeTensors.cpp
 * PURPOSE:    Implementation for SafeTensors readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"

#include <Mile.Json.h>
#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;

    // https://huggingface.co/docs/safetensors/index
    // https://github.com/huggingface/safetensors/blob/
    // 9025f5588f16dc758926495092df9dd11c83f61d/safetensors/src/tensor.rs
    const std::uint64_t g_MaximumHeaderSize = 100000000;

    struct TensorType
    {
        const char* Name;
        std::uint32_t Bits;
    };

    const TensorType g_TensorTypes[] =
    {
        { "BOOL", 8 },
        { "F4", 4 },
        { "F6_E2M3", 6 },
        { "F6_E3M2", 6 },
        { "U8", 8 },
        { "I8", 8 },
        { "F8_E5M2", 8 },
        { "F8_E4M3", 8 },
        { "F8_E8M0", 8 },
        { "F8_E4M3FNUZ", 8 },
        { "F8_E5M2FNUZ", 8 },
        { "I16", 16 },
        { "U16", 16 },
        { "F16", 16 },
        { "BF16", 16 },
        { "I32", 32 },
        { "U32", 32 },
        { "F32", 32 },
        { "C64", 64 },
        { "F64", 64 },
        { "I64", 64 },
        { "U64", 64 },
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
    struct SafeTensors : public Mile::ComObject<SafeTensors, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_HeaderSize = 0;
        std::vector<TensorItem> m_Items;
        std::mutex m_Lock;

    private:

        std::uint8_t ReadUInt8(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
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
            if (Name.empty())
            {
                Path += "%empty";
            }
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

        bool ReadTensor(
            std::string const& Name,
            nlohmann::json const& Object)
        {
            if (Name == "__metadata__")
            {
                for (auto const& Value : Object)
                {
                    if (!Value.is_string())
                    {
                        return false;
                    }
                }
                return true;
            }

            std::string Type = Mile::Json::ToString(
                Mile::Json::GetSubKey(Object, "dtype"));
            std::uint64_t Bits = 0;
            for (auto const& Entry : g_TensorTypes)
            {
                if (Type == Entry.Name)
                {
                    Bits = Entry.Bits;
                    break;
                }
            }
            auto Shape = Object.find("shape");
            auto Offsets = Object.find("data_offsets");
            if (!Bits ||
                Shape == Object.end() ||
                !Shape->is_array() ||
                Offsets == Object.end() ||
                !Offsets->is_array() ||
                Offsets->size() != 2)
            {
                return false;
            }

            // A scalar has one element. A zero dimension makes the tensor
            // empty, but the product of the other dimensions must still fit.
            bool Empty = false;
            for (auto const& Dimension : *Shape)
            {
                std::uint64_t Size = Mile::Json::ToUInt64(
                    Dimension,
                    UINT64_MAX);
                if (!Size)
                {
                    Empty = true;
                    continue;
                }
                if (Size > UINT64_MAX / Bits)
                {
                    return false;
                }
                Bits *= Size;
            }
            if (Empty)
            {
                Bits = 0;
            }
            std::uint64_t Start = Mile::Json::ToUInt64(
                (*Offsets)[0],
                UINT64_MAX);
            std::uint64_t End = Mile::Json::ToUInt64(
                (*Offsets)[1],
                UINT64_MAX);
            if (Bits % 8 ||
                Start > End ||
                End > this->m_PhysicalSize - this->m_HeaderSize ||
                End - Start != Bits / 8)
            {
                return false;
            }

            TensorItem Item;
            Item.Path = this->GetTensorPath(Name);
            Item.Offset = this->m_HeaderSize + Start;
            Item.Size = End - Start;
            Item.Characteristics = Mile::ToWideString(
                CP_UTF8,
                Type + " " + Shape->dump());
            this->m_Items.push_back(std::move(Item));
            return true;
        }

        HRESULT OpenImage(
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            // The eight-byte length does not include itself. Keep the
            // original JSON, including its spaces, as a range of the file.
            std::uint8_t Prefix[9];
            HRESULT hr = this->ReadFileStream(0, Prefix, sizeof(Prefix));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint64_t Size = this->ReadUInt64(Prefix);
            if (this->ReadUInt8(Prefix + sizeof(Size)) != '{' ||
                Size < 2 ||
                Size > g_MaximumHeaderSize ||
                Size > this->m_PhysicalSize - 8)
            {
                return S_FALSE;
            }
            this->m_HeaderSize = 8 + Size;
            std::string Header(static_cast<std::size_t>(Size), '{');
            hr = this->ReadFileStream(
                sizeof(Prefix),
                Header.data() + 1,
                Header.size() - 1);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Header.find('\0') != std::string::npos)
            {
                return S_FALSE;
            }

            TensorItem Manifest;
            Manifest.Path = L"manifest.json";
            Manifest.Characteristics = L"JSON";
            Manifest.Offset = 8;
            Manifest.Size = Size;
            this->m_Items.push_back(std::move(Manifest));

            // Consume each tensor as its object closes. Do not keep the
            // entire JSON tree or silently overwrite duplicate keys.
            std::set<std::string> Names;
            std::string Name;
            std::size_t Fields = 0;
            bool Valid = true;
            using Event = nlohmann::json::parse_event_t;
            auto Callback = [&](
                _In_ int Depth,
                _In_ Event Action,
                nlohmann::json& Value)
            {
                if (!Valid)
                {
                    return false;
                }
                if (Action == Event::key)
                {
                    if (Depth == 1)
                    {
                        Name = Mile::Json::ToString(Value);
                        Valid = Names.insert(Name).second;
                        Fields = 0;
                    }
                    else
                    {
                        ++Fields;
                    }
                }
                else if (Action == Event::object_end && Depth == 1)
                {
                    Valid = Fields == Value.size() &&
                        this->ReadTensor(Name, Value);
                    return false;
                }
                else if ((Action == Event::object_start && Depth > 1) ||
                    (Action == Event::array_start && Depth != 2) ||
                    (Action == Event::value && Depth == 1))
                {
                    Valid = false;
                }
                return Valid;
            };
            auto Root = nlohmann::json::parse(Header, Callback, false);
            if (!Valid || !Root.is_object())
            {
                return S_FALSE;
            }

            // JSON key order need not match the byte order. Empty tensors
            // at a boundary precede the tensor that starts there.
            std::sort(
                this->m_Items.begin() + 1,
                this->m_Items.end(),
                [](
                    TensorItem const& Left,
                    TensorItem const& Right)
                {
                    return std::tie(Left.Offset, Left.Size, Left.Path) <
                        std::tie(Right.Offset, Right.Size, Right.Path);
                });
            std::uint64_t Offset = 8;
            for (auto const& Item : this->m_Items)
            {
                if (Item.Offset != Offset)
                {
                    return S_FALSE;
                }
                Offset += Item.Size;
            }
            if (Offset != this->m_PhysicalSize)
            {
                return S_FALSE;
            }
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
                HRESULT hr = this->ReadFileStream(
                    Item.Offset + Position,
                    Buffer.data(),
                    Size);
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

        SafeTensors()
        {
        }

        virtual ~SafeTensors()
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
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveOffset:
            {
                Value->uhVal.QuadPart = Item.Offset;
                Value->vt = VT_UI8;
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

    IInArchive* CreateSafeTensors()
    {
        return new SafeTensors();
    }
}
