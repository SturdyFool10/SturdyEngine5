

#include <Core/D3D12/RHI/D3D12Device.hpp>

#pragma region Imports
#include <Core/D3D12/RHI/D3D12Convert.hpp>

#include <algorithm>
#include <cstring>
#include <utility>
#pragma endregion

#include <tracy/Tracy.hpp>

namespace SFT::D3D12 {

    /// Creates a query set from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiExpected<rhi::QuerySetHandle> D3D12Device::create_query_set(const rhi::QuerySetDesc &desc) {
        ZoneScopedN("D3D12Device::create_query_set");
        if (desc.count == 0) {
            return invalid_argument("create_query_set: count must be non-zero.");
        }

        QuerySetRecord record{};
        record.type = desc.type;
        record.count = desc.count;
        record.statistics = desc.statistics;

        const D3D12_QUERY_HEAP_DESC heap_desc{
            .Type = to_d3d12_query_heap_type(desc.type),
            .Count = desc.count,
            .NodeMask = 0,
        };
        if (const HRESULT hr = device_->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&record.heap)); FAILED(hr)) {
            return hresult_error(hr, "create_query_set (CreateQueryHeap)");
        }
        set_debug_name(record.heap.Get(), desc.label);

        record.readback_bytes = query_result_bytes(desc.type) * desc.count;
        const CD3DX12_HEAP_PROPERTIES readback_heap(D3D12_HEAP_TYPE_READBACK);
        const CD3DX12_RESOURCE_DESC readback_desc = CD3DX12_RESOURCE_DESC::Buffer(record.readback_bytes);
        if (const HRESULT hr = device_->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&record.readback));
            FAILED(hr)) {
            return hresult_error(hr, "create_query_set (readback CreateCommittedResource)");
        }
        set_debug_name(record.readback.Get(), "Sturdy query readback");
        record.lease = track_resource(record.readback.Get(), RHI::AllocationKind::Staging, false, "Sturdy query readback");
        if (desc.type == rhi::QueryType::Timestamp) {
            record.resolved_slots = std::make_unique<std::atomic<u8>[]>(desc.count);
            for (u32 slot = 0; slot < desc.count; ++slot) {
                record.resolved_slots[slot].store(0, std::memory_order_relaxed);
            }
        }

        return query_sets_.insert(std::move(record));
    }

    /// Destroys the query set identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void D3D12Device::destroy_query_set(rhi::QuerySetHandle handle) noexcept { query_sets_.erase(handle); }

    /// Resets query set to its baseline state.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void D3D12Device::reset_query_set(rhi::QuerySetHandle, u32, u32) noexcept {


    }

    /// Returns the query set results associated with this `D3D12`.
    ///
    /// @param query_set `query_set` value used by the operation.
    /// @param first First position or element included in the operation.
    /// @param count Number of elements or operations to process.
    /// @param dst Destination value or resource.
    /// @param stride `stride` value used by the operation.
    /// @param flags Flags controlling optional behavior.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiResult D3D12Device::get_query_set_results(rhi::QuerySetHandle query_set, u32 first, u32 count, span<std::byte> dst, u64 stride, rhi::QueryResultFlags flags) {
        ZoneScopedN("D3D12Device::get_query_set_results");
        QuerySetRecord *record = query_sets_.find(query_set);
        if (record == nullptr) {
            return invalid_argument("get_query_set_results: unknown query set handle.");
        }
        if (count == 0) {
            return {};
        }
        if (first + count > record->count) {
            return invalid_argument("get_query_set_results: the requested slot range exceeds the query set's size.");
        }
        if (!rhi::has_any(flags, rhi::QueryResultFlags::Result64Bit)) {


            return unsupported("get_query_set_results: D3D12 resolves query results as 64-bit values; "
                               "QueryResultFlags::Result64Bit is required.");
        }
        if (rhi::has_any(flags, rhi::QueryResultFlags::WithAvailability | rhi::QueryResultFlags::Partial)) {


            return unsupported("get_query_set_results: D3D12 supports neither an availability integer nor "
                               "partial query results.");
        }

        const u64 element_bytes = query_result_bytes(record->type);
        const u64 effective_stride = stride != 0 ? stride : element_bytes;
        if (dst.size() < effective_stride * (count - 1) + element_bytes) {
            return invalid_argument("get_query_set_results: the destination span is too small for the requested "
                                    "slot count and stride.");
        }


        // Fast path: every requested timestamp slot was resolved by the command list that wrote it, so the data is already in the readback
        // buffer and this is a Map and a copy, with no queue round trip. (The caller waits for the frame's fence first, exactly as it must
        // before vkGetQueryPoolResults on Vulkan.)
        bool already_resolved = record->resolved_slots != nullptr;
        for (u32 index = first; already_resolved && index < first + count; ++index) {
            already_resolved = record->resolved_slots[index].load(std::memory_order_acquire) != 0;
        }

        if (!already_resolved) {
            // Slow path: record a resolve, run it, and wait for it. Results land at the slot's own offset so both paths read the same place.
            auto command = acquire_command_buffer(rhi::QueueLane{rhi::QueueClass::Graphics, 0});
            if (!command) {
                return std::unexpected(command.error());
            }
            command->list->ResolveQueryData(record->heap.Get(),
                                            to_d3d12_query_type(record->type,
                                                                enabled_features_.has(rhi::Feature::PreciseOcclusionQueries)),
                                            first,
                                            count,
                                            record->readback.Get(),
                                            element_bytes * first);
            if (const HRESULT hr = command->list->Close(); FAILED(hr)) {
                return_command_buffer(std::move(*command));
                return hresult_error(hr, "get_query_set_results (Close)");
            }

            const rhi::RhiResult executed = execute_and_wait(command->list.Get(), rhi::QueueClass::Graphics);
            return_command_buffer(std::move(*command));
            if (!executed) {
                return executed;
            }
        }

        void *mapped = nullptr;
        const CD3DX12_RANGE read_range(static_cast<SIZE_T>(element_bytes * first), static_cast<SIZE_T>(element_bytes * (first + count)));
        if (const HRESULT hr = record->readback->Map(0, &read_range, &mapped); FAILED(hr)) {
            return hresult_error(hr, "get_query_set_results (Map)");
        }
        const auto *source = static_cast<const std::byte *>(mapped) + element_bytes * first;
        for (u32 index = 0; index < count; ++index) {
            std::memcpy(dst.data() + effective_stride * index, source + element_bytes * index, static_cast<usize>(element_bytes));
        }
        const CD3DX12_RANGE no_write(0, 0);
        record->readback->Unmap(0, &no_write);
        return {};
    }

} // namespace SFT::D3D12
