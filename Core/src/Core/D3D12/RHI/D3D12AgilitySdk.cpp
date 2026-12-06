#include <Core/D3D12/RHI/D3D12AgilitySdk.hpp>

#include <Core/BundledAgility.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <system_error>
#include <vector>

namespace SFT::D3D12 {

    namespace {

        namespace fs = std::filesystem;

        std::mutex &activation_mutex() {
            static auto *mutex = new std::mutex();
            return *mutex;
        }

        struct Activation {
            bool done = false;
            AgilityStatus status;
            ComPtr<ID3D12DeviceFactory> factory;
        };

        Activation &activation() {
            static auto *state = new Activation();
            return *state;
        }

        [[nodiscard]] std::string utf8(const fs::path &path) {
            const std::u8string text = path.u8string();
            return std::string{reinterpret_cast<const char *>(text.data()), text.size()};
        }

        [[nodiscard]] bool file_matches(const fs::path &path, std::span<const std::byte> bytes) {
            std::error_code ec;
            if (fs::file_size(path, ec) != bytes.size() || ec) {
                return false;
            }
            std::ifstream in{path, std::ios::binary};
            if (!in) {
                return false;
            }
            std::vector<char> existing(bytes.size());
            in.read(existing.data(), static_cast<std::streamsize>(existing.size()));
            return in && std::equal(existing.begin(), existing.end(), reinterpret_cast<const char *>(bytes.data()));
        }

        /// Writes `bytes` to `path` unless it already holds exactly them, beside and renamed over so a process starting at the same moment, or
        /// one killed half way through, never sees a truncated DLL (the same care `Slang::BundledDxc` takes).
        [[nodiscard]] bool write_verified(const fs::path &path, std::span<const std::byte> bytes, std::string &why) {
            if (file_matches(path, bytes)) {
                return true;
            }
            std::error_code ec;
            fs::path temporary = path;
            temporary += ".tmp" + std::to_string(GetCurrentProcessId());
            {
                std::ofstream out{temporary, std::ios::binary | std::ios::trunc};
                if (!out) {
                    why = std::format("could not create '{}' (is the folder writable?)", utf8(temporary));
                    return false;
                }
                out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                out.flush();
                if (!out) {
                    why = std::format("could not write {} bytes to '{}' (disk full?)", bytes.size(), utf8(temporary));
                    fs::remove(temporary, ec);
                    return false;
                }
            }
            fs::rename(temporary, path, ec);
            if (ec) {
                fs::remove(temporary, ec);
                if (file_matches(path, bytes)) {
                    return true;
                }
                why = std::format("could not move the written file into place as '{}', and what is there is not the embedded copy", utf8(path));
                return false;
            }
            return true;
        }

        /// The runtime takes the folder as a narrow string in the system code page. A path that does not survive that (a user name with
        /// characters outside the code page) is shortened to its 8.3 form, which is always plain ASCII; empty when neither works.
        [[nodiscard]] std::string runtime_path_argument(const fs::path &directory) {
            const auto narrow_exact = [](const std::wstring &wide) -> std::string {
                if (wide.empty()) {
                    return {};
                }
                BOOL used_default = FALSE;
                const int size = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, &used_default);
                if (size <= 0 || used_default != FALSE) {
                    return {};
                }
                std::string narrow(static_cast<size_t>(size), '\0');
                WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()), narrow.data(), size, nullptr, &used_default);
                return used_default != FALSE ? std::string{} : narrow;
            };
            if (std::string direct = narrow_exact(directory.wstring()); !direct.empty()) {
                return direct;
            }
            std::wstring buffer(32768, L'\0');
            const DWORD length = GetShortPathNameW(directory.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0 || length >= buffer.size()) {
                return {};
            }
            buffer.resize(length);
            return narrow_exact(buffer);
        }

        using GetInterfaceFunction = HRESULT(WINAPI *)(REFCLSID, REFIID, void **);

        [[nodiscard]] AgilityStatus activate_locked(ComPtr<ID3D12DeviceFactory> &factory_out) {
            AgilityStatus status;

            // A program that exports D3D12SDKVersion has chosen its own runtime; creating a second factory beside that would only conflict.
            if (GetProcAddress(GetModuleHandleW(nullptr), "D3D12SDKVersion") != nullptr) {
                status.state = AgilityState::ProgramSelected;
                status.summary = "the program selects the D3D12 runtime itself (it exports D3D12SDKVersion); the engine adds nothing";
                return status;
            }
            if (const char *disable = std::getenv("STURDY_D3D12_DISABLE_AGILITY"); disable != nullptr && *disable != '\0' && *disable != '0') {
                status.state = AgilityState::DisabledByEnvironment;
                status.summary = "STURDY_D3D12_DISABLE_AGILITY is set; using the operating system's D3D12 runtime";
                return status;
            }

            const Core::BundledAgility bundle = Core::bundled_agility();
            if (!bundle.available()) {
                status.state = AgilityState::NotBundled;
                status.summary = std::format("no Agility SDK runtime is embedded in this build ({}); using the operating system's D3D12 runtime",
                                             bundle.unavailable_reason.empty() ? std::string_view{"reason not recorded"} : bundle.unavailable_reason);
                return status;
            }

            const auto fail = [&](std::string message) {
                status.state = AgilityState::Failed;
                status.summary = std::move(message) + "; using the operating system's D3D12 runtime";
                return status;
            };

            std::error_code ec;
            const fs::path root = Foundation::cache_subdirectory("d3d12", fs::temp_directory_path(ec) / "sturdy-d3d12") / std::string{bundle.version};
            std::error_code create_error;
            fs::create_directories(root, create_error);
            if (create_error) {
                return fail(std::format("could not create the folder for the embedded Agility SDK runtime, '{}': {}", utf8(root), create_error.message()));
            }
            std::string why;
            if (!write_verified(root / "D3D12Core.dll", bundle.d3d12_core, why)) {
                return fail("could not write the embedded D3D12Core.dll: " + why);
            }
            // The debug layer of the Agility runtime sits beside its core; without it validation would have no layer that matches.
            if (!bundle.d3d12_sdk_layers.empty() && !write_verified(root / "d3d12SDKLayers.dll", bundle.d3d12_sdk_layers, why)) {
                Foundation::log_warn("D3D12: could not write the embedded d3d12SDKLayers.dll ({}); the debug layer will be unavailable on the Agility runtime.", why);
            }

            const std::string path_argument = runtime_path_argument(root);
            if (path_argument.empty()) {
                return fail(std::format("the folder '{}' cannot be given to the D3D12 runtime (it needs a path in the system code page, and neither the "
                                        "path nor its short form fits one)",
                                        utf8(root)));
            }

            // D3D12GetInterface is looked up at run time: it does not exist in a D3D12 runtime that predates SDK configuration, and a program
            // linked against it would then fail to start instead of falling back.
            const HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll") != nullptr ? GetModuleHandleW(L"d3d12.dll") : LoadLibraryW(L"d3d12.dll");
            const auto get_interface = d3d12 != nullptr ? reinterpret_cast<GetInterfaceFunction>(GetProcAddress(d3d12, "D3D12GetInterface")) : nullptr;
            if (get_interface == nullptr) {
                return fail("this Windows has no D3D12GetInterface, so the Agility SDK cannot be selected at run time");
            }
            ComPtr<ID3D12SDKConfiguration1> configuration;
            if (const HRESULT hr = get_interface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)); FAILED(hr)) {
                return fail(std::format("could not get the D3D12 SDK configuration interface ({})", hresult_name(hr)));
            }
            ComPtr<ID3D12DeviceFactory> factory;
            if (const HRESULT hr = configuration->CreateDeviceFactory(bundle.sdk_version, path_argument.c_str(), IID_PPV_ARGS(&factory)); FAILED(hr)) {
                return fail(std::format("the D3D12 runtime refused the embedded Agility SDK {} from '{}' ({}); Windows may be too old for it, or "
                                        "something blocked D3D12Core.dll",
                                        bundle.version, utf8(root), hresult_name(hr)));
            }

            factory_out = std::move(factory);
            status.state = AgilityState::Active;
            status.sdk_version = bundle.sdk_version;
            status.summary = std::format("using the embedded Agility SDK {} (D3D12_SDK_VERSION {}) from '{}'", bundle.version, bundle.sdk_version, utf8(root));
            return status;
        }

    } // namespace

    AgilityStatus activate_agility_sdk() {
        std::lock_guard lock{activation_mutex()};
        Activation &state = activation();
        if (!state.done) {
            state.status = activate_locked(state.factory);
            state.done = true;
            switch (state.status.state) {
                case AgilityState::Active:
                    Foundation::log_info("D3D12: {}.", state.status.summary);
                    break;
                case AgilityState::Failed:
                    Foundation::log_warn("D3D12: {}.", state.status.summary);
                    break;
                default:
                    Foundation::log_info("D3D12: {}.", state.status.summary);
                    break;
            }
        }
        return state.status;
    }

    ComPtr<ID3D12DeviceFactory> agility_device_factory() {
        std::lock_guard lock{activation_mutex()};
        return activation().factory;
    }

    HRESULT create_d3d12_device(IUnknown *adapter, D3D_FEATURE_LEVEL minimum_feature_level, REFIID iid, void **device) {
        if (ComPtr<ID3D12DeviceFactory> factory = agility_device_factory()) {
            return factory->CreateDevice(adapter, minimum_feature_level, iid, device);
        }
        return D3D12CreateDevice(adapter, minimum_feature_level, iid, device);
    }

} // namespace SFT::D3D12
