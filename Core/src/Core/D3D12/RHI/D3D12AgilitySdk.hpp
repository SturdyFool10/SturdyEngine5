#pragma once

#include <Core/D3D12/RHI/D3D12Common.hpp>

#include <string>

namespace SFT::D3D12 {

    using Microsoft::WRL::ComPtr;

    /// Whether this process runs D3D12 on Microsoft's Agility SDK runtime, and which.
    enum class AgilityState {
        /// The engine carries no runtime (the build did not bundle one, or this is not a build that can); D3D12 runs on the operating system's.
        NotBundled,
        /// The program exports `D3D12SDKVersion` (the usual way to opt in), so its choice stands and the engine adds nothing.
        ProgramSelected,
        /// `STURDY_D3D12_DISABLE_AGILITY` is set; the operating system's runtime is used.
        DisabledByEnvironment,
        /// The embedded Agility SDK runtime is in use; devices are created through its factory.
        Active,
        /// Setting it up failed (`summary` says where); the operating system's runtime is used.
        Failed,
    };

    struct AgilityStatus {
        AgilityState state = AgilityState::NotBundled;
        /// One line saying what the state is and, when it is not `Active`, why.
        std::string summary;
        /// The `D3D12_SDK_VERSION` in use when `Active`; 0 otherwise.
        unsigned sdk_version = 0;
    };

    /// Opts the process into the embedded Agility SDK runtime, once (the result is cached and logged; cheap and safe from any thread
    /// afterwards). Must run before the first D3D12 device is created. Shader Model 6.10 and the other things newer than the operating
    /// system's runtime need it. When it cannot be done the engine continues on the operating system's runtime.
    [[nodiscard]] AgilityStatus activate_agility_sdk();

    /// The device factory of the embedded runtime, or null when the operating system's runtime is in use.
    [[nodiscard]] ComPtr<ID3D12DeviceFactory> agility_device_factory();

    /// `D3D12CreateDevice`, through the Agility runtime's factory when that is active.
    [[nodiscard]] HRESULT create_d3d12_device(IUnknown *adapter, D3D_FEATURE_LEVEL minimum_feature_level, REFIID iid, void **device);

    /// `D3D12GetDebugInterface` for the runtime in use: the debug layer and DRED settings of the Agility runtime must come from its own
    /// factory, because the operating system's layer does not work with another runtime's core.
    template <class Interface>
    [[nodiscard]] HRESULT get_d3d12_configuration_interface(REFCLSID clsid, ComPtr<Interface> &out) {
        if (ComPtr<ID3D12DeviceFactory> factory = agility_device_factory()) {
            return factory->GetConfigurationInterface(clsid, IID_PPV_ARGS(&out));
        }
        return D3D12GetDebugInterface(IID_PPV_ARGS(&out));
    }

} // namespace SFT::D3D12
