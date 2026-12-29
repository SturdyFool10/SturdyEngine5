#include <RHI/Inventory.hpp>
#include <Foundation/Iter.hpp>

#include <algorithm>
#include <future>
#include <mutex>
#include <optional>

namespace SFT::RHI {

    namespace {

        /// Performs the snapshot adapter operation for `RHI` using the supplied arguments.
        ///
        /// @param adapter `adapter` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] GpuApiSupport snapshot_adapter(const RhiAdapter &adapter) {
            GpuApiSupport support{};
            support.adapter = adapter.info();
            support.supported_features = adapter.supported_features();
            support.feature_properties = adapter.feature_properties();
            support.limits = adapter.limits();
            support.supported_extensions.assign(adapter.supported_extensions().begin(), adapter.supported_extensions().end());
            support.queues.assign(adapter.queue_infos().begin(), adapter.queue_infos().end());
            return support;
        }

        /// Finds physical GPU in the available state.
        ///
        /// @param inventory `inventory` value used by the operation.
        /// @param adapter `adapter` value used by the operation.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] PhysicalGpu *find_physical_gpu(GpuInventory &inventory, const AdapterInfo &adapter) {
            if (!adapter.physical_device_id.empty()) {
                for (PhysicalGpu &gpu : inventory.gpus) {
                    if (gpu.physical_device_id == adapter.physical_device_id) {
                        return &gpu;
                    }
                }
                return nullptr;
            }

            // No stable device identifier. Vulkan and D3D12 always have one (a device UUID or an
            // adapter LUID), but WebGPU deliberately exposes neither -- it reports only the PCI
            // vendor/device IDs and a name. Without a fallback the same physical GPU would appear
            // once per backend, which defeats the point of an inventory keyed on physical GPUs.
            //
            // Matching on vendor/device/name alone would be wrong: two identical cards share all
            // three. So a candidate only matches if it does not already list this adapter's
            // backend. Two identical cards found by one backend still produce two entries (the
            // first already has that backend, so the second cannot merge into it), and each is then
            // matched in turn by the next backend.
            for (PhysicalGpu &gpu : inventory.gpus) {
                const bool same_device = gpu.name == adapter.name &&
                                         !gpu.api_support.empty() &&
                                         gpu.api_support.front().adapter.vendor_id == adapter.vendor_id &&
                                         gpu.api_support.front().adapter.device_id == adapter.device_id;
                if (!same_device) {
                    continue;
                }
                const bool backend_already_listed = Foundation::iter(gpu.api_support).any(
                    [&adapter](const GpuApiSupport &support) {
                        return support.adapter.backend == adapter.backend;
                    });
                if (!backend_already_listed) {
                    return &gpu;
                }
            }
            return nullptr;
        }

        /// Adds one adapter's snapshot to the inventory, merging it into the physical GPU it belongs to.
        ///
        /// @param inventory `inventory` value used by the operation.
        /// @param support The snapshot of one backend's view of the adapter.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void add_support(GpuInventory &inventory, GpuApiSupport support) {
            PhysicalGpu *gpu = find_physical_gpu(inventory, support.adapter);
            if (gpu == nullptr) {
                PhysicalGpu discovered{};
                discovered.name = support.adapter.name;
                discovered.vendor = support.adapter.vendor;
                discovered.device_type = support.adapter.device_type;
                discovered.vendor_id = support.adapter.vendor_id;
                discovered.device_id = support.adapter.device_id;
                discovered.physical_device_id = support.adapter.physical_device_id;
                inventory.gpus.push_back(std::move(discovered));
                gpu = &inventory.gpus.back();
            } else if ((gpu->device_type == DeviceType::Emulated || gpu->device_type == DeviceType::Other) &&
                     support.adapter.device_type != DeviceType::Emulated && support.adapter.device_type != DeviceType::Other) {
                // The physical GPU is the hardware, not how one API reaches it: a translation layer (MoltenVK, Dozen) reports Emulated for the
                // same GPU another API classifies natively, so a native classification replaces an emulated or unknown one.
                gpu->device_type = support.adapter.device_type;
            }
            gpu->api_support.push_back(std::move(support));
        }

        /// What one backend found: its adapters as plain data (the instance that made them is gone by the time this is returned), or why it found none.
        struct BackendDiscovery {
            std::optional<BackendDiscoveryFailure> failure;
            vector<GpuApiSupport> supports;
        };

        /// Whether discovering `backend` goes through the system's Vulkan loader: the native backend does, and so does WebGPU (Dawn's Vulkan backend).
        [[nodiscard]] constexpr bool uses_vulkan_loader(BackendType backend) noexcept {
            return backend == BackendType::Vulkan || backend == BackendType::WebGpu;
        }

        /// Held while a backend that uses the Vulkan loader is discovered. The loader loads and negotiates with the same driver for each of them, and
        /// drivers do not all survive that from two threads at once: NVIDIA's `vk_icdNegotiateLoaderICDInterfaceVersion` calls a null pointer when
        /// a second thread enters it during its first-time setup. Process-wide, since separate listings can overlap too (`begin_early_gpu_discovery`).
        std::mutex g_vulkan_loader_mutex;

        /// Creates `registration`'s instance, lists its adapters and snapshots them. Backends can run at the same time, except that those sharing the
        /// Vulkan loader take turns (`g_vulkan_loader_mutex`).
        [[nodiscard]] BackendDiscovery discover_backend(const BackendRegistry &registry, const BackendRegistration &registration,
                                                        const InstanceDesc &instance_desc) {
            // Declared before the instance, so it is still held while the instance is destroyed (which unloads the driver).
            std::unique_lock<std::mutex> loader_lock{g_vulkan_loader_mutex, std::defer_lock};
            if (uses_vulkan_loader(registration.backend)) {
                loader_lock.lock();
            }
            BackendDiscovery found{};
            const Foundation::Stopwatch stopwatch;
            RhiExpected<unique_ptr<RhiInstance>> instance = registry.create_instance(registration.backend, instance_desc);
            const auto created = stopwatch.elapsed_human();
            if (!instance) {
                found.failure = BackendDiscoveryFailure{.backend = registration.backend, .message = instance.error().message};
                return found;
            }
            RhiExpected<vector<unique_ptr<RhiAdapter>>> adapters = (*instance)->enumerate_adapters();
            if (!adapters) {
                found.failure = BackendDiscoveryFailure{.backend = registration.backend, .message = adapters.error().message};
                return found;
            }
            for (const unique_ptr<RhiAdapter> &adapter : *adapters) {
                if (adapter != nullptr) {
                    found.supports.push_back(snapshot_adapter(*adapter));
                }
            }
            Foundation::log_trace("GPU discovery through {}: instance in {}, {} adapter(s) listed after {}.", backend_type_name(registration.backend), created,
                                  found.supports.size(), stopwatch.elapsed_human());
            return found;
        }

    } // namespace

    /// Enumerates GPU inventory using the supplied arguments and current state.
    ///
    /// @param registry `registry` value used by the operation.
    /// @param instance_desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    GpuInventory enumerate_gpu_inventory(const BackendRegistry &registry, const InstanceDesc &instance_desc) {
        // Every backend but the last is discovered on its own thread (creating an instance and listing adapters takes milliseconds for each; those
        // that share the Vulkan loader take turns, see `discover_backend`); the last runs here. The results are merged in registration order, so the inventory is the same as
        // when they ran one after another.
        const span<const BackendRegistration> backends = registry.backends();
        vector<std::future<BackendDiscovery>> pending;
        if (!backends.empty()) {
            pending.reserve(backends.size() - 1);
        }
        for (usize index = 0; index + 1 < backends.size(); ++index) {
            const BackendRegistration &registration = backends[index];
            pending.push_back(std::async(std::launch::async, [&registry, &registration, &instance_desc] {
                return discover_backend(registry, registration, instance_desc);
            }));
        }
        vector<BackendDiscovery> results;
        results.reserve(backends.size());
        if (!backends.empty()) {
            BackendDiscovery last = discover_backend(registry, backends.back(), instance_desc);
            for (std::future<BackendDiscovery> &future : pending) {
                results.push_back(future.get());
            }
            results.push_back(std::move(last));
        }
        GpuInventory inventory{};
        for (BackendDiscovery &found : results) {
            if (found.failure.has_value()) {
                inventory.failures.push_back(std::move(*found.failure));
                continue;
            }
            for (GpuApiSupport &support : found.supports) {
                add_support(inventory, std::move(support));
            }
        }
        return inventory;
    }

} // namespace SFT::RHI
