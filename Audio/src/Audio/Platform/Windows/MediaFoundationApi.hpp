#pragma once

// Media Foundation entry points resolved at run time. Windows "N" editions ship without the Media Feature Pack, so mfplat.dll and
// mfreadwrite.dll must not be import dependencies of the engine: with them linked, the whole program fails to start there. Looked
// up by name instead, a missing Media Foundation only means the OS decoder is unavailable (AAC/WMA report why).

#include <type_traits>

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

namespace SFT::Audio {

    struct MediaFoundationApi {
        HRESULT(WINAPI *startup)(ULONG, DWORD) = nullptr;
        HRESULT(WINAPI *create_media_type)(IMFMediaType **) = nullptr;
        HRESULT(WINAPI *create_memory_buffer)(DWORD, IMFMediaBuffer **) = nullptr;
        HRESULT(WINAPI *create_sample)(IMFSample **) = nullptr;
        HRESULT(WINAPI *create_byte_stream_on_stream)(IUnknown *, IMFByteStream **) = nullptr;
        HRESULT(WINAPI *create_source_reader_from_byte_stream)(IMFByteStream *, IMFAttributes *, IMFSourceReader **) = nullptr;
        HRESULT(WINAPI *create_sink_writer_from_url)(LPCWSTR, IMFByteStream *, IMFAttributes *, IMFSinkWriter **) = nullptr;
        bool ok = false;

        // The libraries stay loaded for the life of the process (the decoders hold COM objects from them).
        static const MediaFoundationApi &get() {
            static const MediaFoundationApi api = [] {
                MediaFoundationApi a;
                // System32 only, so a DLL planted next to the executable is never picked up.
                const HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                const HMODULE read_write = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (platform == nullptr || read_write == nullptr) return a;
                auto resolve = [](HMODULE module, const char *name, auto &out) { out = reinterpret_cast<std::remove_reference_t<decltype(out)>>(GetProcAddress(module, name)); };
                resolve(platform, "MFStartup", a.startup);
                resolve(platform, "MFCreateMediaType", a.create_media_type);
                resolve(platform, "MFCreateMemoryBuffer", a.create_memory_buffer);
                resolve(platform, "MFCreateSample", a.create_sample);
                resolve(platform, "MFCreateMFByteStreamOnStream", a.create_byte_stream_on_stream);
                resolve(read_write, "MFCreateSourceReaderFromByteStream", a.create_source_reader_from_byte_stream);
                resolve(read_write, "MFCreateSinkWriterFromURL", a.create_sink_writer_from_url);
                a.ok = a.startup && a.create_media_type && a.create_memory_buffer && a.create_sample && a.create_byte_stream_on_stream &&
                       a.create_source_reader_from_byte_stream && a.create_sink_writer_from_url;
                return a;
            }();
            return api;
        }
    };

} // namespace SFT::Audio
