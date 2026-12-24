#include <Core/Slang/ShaderCache.hpp>

#include <cstdlib>
#include <slang.h>
#include <Core/Slang/ShaderLibrary.hpp>

#pragma region Imports
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ios>
#include <memory>
#include <system_error>
#include <type_traits>
#pragma endregion

using std::ifstream;
using std::ios;
using std::make_shared;
using std::ofstream;
using std::filesystem::path;

namespace SFT::Core::Slang {

    namespace {


        // Bumped to 3 when SFT_EMULATE_PUSH_CONSTANTS started being defined for WGSL sessions, and
        // to 4 when a constant buffer's reflected size became its element's byte size rather than a
        // descriptor-slot count, to 5 when ShaderBindingRangeReflection gained second_binding
        // (the WGSL target's second descriptor range offset for a split combined-image-sampler),
        // to 6 when it gained image_format/access (needed to declare a WebGPU storage-texture
        // binding with the shader's real format/read-write mode instead of a hardcoded guess), and
        // to 7 when it gained is_comparison_sampler (WebGPU needs to know a Sampler binding is a
        // SamplerComparisonState to declare it as `sampler_comparison` rather than `sampler`), to 8
        // when it gained is_depth_texture (same reasoning, for texture_2d vs texture_depth_2d), and
        // to 9 when it gained is_multisampled_texture (same reasoning again, for texture_2d vs
        // texture_multisampled_2d / texture_depth_2d vs texture_depth_multisampled_2d).
        // All of these change what is cached without changing the source, the target, or anything
        // else the cache key mixes in, so older entries would otherwise be served as fresh.
        // 12: the engine's default optimization level became High for SPIR-V/DXIL (see effective_optimization in ShaderImpl.cpp).
        // 13: ShaderReflection::metal_slots.
        constexpr u32 shader_cache_format_version = 14;
        constexpr u32 shader_cache_magic = 0x53484341u;


        // Bumped alongside shader_cache_format_version: this cache also stores
        // ShaderBindingRangeReflection (see write_binding_range/read_binding_range) and, from v10,
        // ShaderTypeReflection::element_type.
        constexpr u32 shader_reflection_cache_format_version = 11;
        constexpr u32 shader_reflection_cache_magic = 0x53484352u;


        constexpr usize max_shader_cache_file_bytes = 128ull * 1024ull * 1024ull;
        constexpr u32 max_shader_cache_collection_items = 65'536;
        constexpr usize max_shader_reflection_nesting_depth = 64;

        [[nodiscard]] ShaderCacheResult<string> read_cache_file(const path &file_path) {
            const auto issue = [](ShaderCacheCode code, string message) {
                return std::unexpected(ShaderCacheIssue{code, std::move(message)});
            };
            std::error_code ec;
            const auto size = std::filesystem::file_size(file_path, ec);
            if (ec) {
                if (ec == std::errc::no_such_file_or_directory) {
                    return issue(ShaderCacheCode::Missing, "no cache entry '" + file_path.string() + "'");
                }
                return issue(ShaderCacheCode::Unreadable, "cannot stat '" + file_path.string() + "': " + ec.message());
            }
            if (size > max_shader_cache_file_bytes) {
                return issue(ShaderCacheCode::TooLarge, "'" + file_path.string() + "' is " + std::to_string(size) + " bytes, more than any entry the engine writes");
            }

            ifstream file(file_path, ios::binary);
            if (!file) {
                return issue(ShaderCacheCode::Unreadable, "cannot open '" + file_path.string() + "' for reading");
            }

            string contents(static_cast<usize>(size), '\0');
            if (!contents.empty() &&
                !file.read(contents.data(), static_cast<std::streamsize>(contents.size()))) {
                return issue(ShaderCacheCode::Truncated, "'" + file_path.string() + "' ended before its " + std::to_string(size) + " bytes");
            }
            return contents;
        }

        // --- Binary writer/reader: flat, no alignment padding, little-endian (this cache never
        // crosses machines/processes with different endianness — it's a same-build local artifact). ---

        class ByteWriter {
          public:
            /// Computes the write bytes required by the supplied values.
            ///
            /// @param data Data consumed or referenced by the operation.
            /// @param size Requested or available size for the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            void write_bytes(const void *data, usize size) {
                if (size == 0) {
                    return;
                }
                const auto *bytes = static_cast<const byte *>(data);
                buffer_.insert(buffer_.end(), bytes, bytes + size);
            }

            /// Writes the supplied data to the associated destination.
            ///
            /// @param value Value consumed by the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            template <typename T>
                requires std::is_trivially_copyable_v<T>
            void write(const T &value) {
                write_bytes(&value, sizeof(T));
            }

            /// Writes string to the associated destination.
            ///
            /// @param value Value consumed by the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            void write_string(string_view value) {
                write(static_cast<u32>(value.size()));
                write_bytes(value.data(), value.size());
            }

            /// Writes bytes vector to the associated destination.
            ///
            /// @param value Value consumed by the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            void write_bytes_vector(const vector<byte> &value) {
                write(static_cast<u32>(value.size()));
                if (!value.empty()) {
                    write_bytes(value.data(), value.size());
                }
            }

            /// Returns the current or globally available buffer value.
            ///
            /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
            /// @note This function does not throw exceptions.
            [[nodiscard]] const vector<byte> &buffer() const noexcept { return buffer_; }

          private:
            vector<byte> buffer_;
        };

        class ByteReader {
          public:
            /// Constructs a `ByteReader` from the supplied initialization values.
            ///
            /// @param data Data consumed or referenced by the operation.
            /// @param size Requested or available size for the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            ByteReader(const byte *data, usize size) : data_(data), size_(size) {}

            /// Returns the current or globally available ok value.
            ///
            /// @return Returns the boolean result of the operation.
            /// @note This function does not throw exceptions.
            [[nodiscard]] bool ok() const noexcept { return !failed_; }
            /// Returns the current or globally available remaining value.
            ///
            /// @return Returns the current remaining value.
            /// @note This function does not throw exceptions.
            [[nodiscard]] usize remaining() const noexcept { return failed_ ? 0 : size_ - offset_; }

            /// Performs the fail operation for `ByteReader` using the supplied arguments.
            ///
            /// @note This function does not throw exceptions.
            void fail() noexcept { failed_ = true; }

            /// Computes the read bytes required by the supplied values.
            ///
            /// @param out `out` value used by the operation.
            /// @param size Requested or available size for the operation.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            void read_bytes(void *out, usize size) {
                if (failed_ || size > remaining()) {
                    failed_ = true;
                    return;
                }
                std::memcpy(out, data_ + offset_, size);
                offset_ += size;
            }

            /// Reads the requested data from the associated source.
            ///
            /// @return Returns the current read value.
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            template <typename T>
                requires std::is_trivially_copyable_v<T>
            [[nodiscard]] T read() {
                T value{};
                read_bytes(&value, sizeof(T));
                return value;
            }

            /// Reads string from the associated source.
            ///
            /// @return Returns the current read string value.
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            [[nodiscard]] string read_string() {
                const u32 len = read<u32>();
                if (failed_ || len > remaining()) {
                    failed_ = true;
                    return {};
                }
                string value(reinterpret_cast<const char *>(data_ + offset_), len);
                offset_ += len;
                return value;
            }

            /// Reads bytes vector from the associated source.
            ///
            /// @return Returns the current read bytes vector value.
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            [[nodiscard]] vector<byte> read_bytes_vector() {
                const u32 len = read<u32>();
                if (failed_ || len > remaining()) {
                    failed_ = true;
                    return {};
                }
                vector<byte> value(len);
                if (len > 0) {
                    std::memcpy(value.data(), data_ + offset_, len);
                }
                offset_ += len;
                return value;
            }

          private:
            const byte *data_;
            usize size_;
            usize offset_ = 0;
            bool failed_ = false;
        };


        /// Writes type reflection to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_type_reflection(ByteWriter &w, const ShaderTypeReflection &type);
        /// Reads type reflection from the associated source.
        ///
        /// @param r `r` value used by the operation.
        /// @param depth Depth of the target extent.
        ///
        /// @return Returns shared ownership of the created object; it remains alive until the final shared owner releases it.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] shared_ptr<ShaderTypeReflection> read_type_reflection(ByteReader &r, usize depth = 0);

        /// Writes binding range to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param range Range of values to process.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_binding_range(ByteWriter &w, const ShaderBindingRangeReflection &range) {
            w.write(static_cast<u32>(range.type));
            w.write(static_cast<u32>(range.category));
            w.write(range.descriptor_set);
            w.write(range.descriptor_range_index);
            w.write(range.descriptor_range_count);
            w.write(range.binding);
            w.write(range.second_binding);
            w.write(range.count);
            w.write(range.image_format);
            w.write(static_cast<u32>(range.access));
            w.write(static_cast<u8>(range.is_comparison_sampler ? 1 : 0));
            w.write(static_cast<u8>(range.is_depth_texture ? 1 : 0));
            w.write(static_cast<u8>(range.is_multisampled_texture ? 1 : 0));
            w.write(static_cast<u8>(range.specializable ? 1 : 0));
        }

        /// Reads binding range from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderBindingRangeReflection read_binding_range(ByteReader &r) {
            ShaderBindingRangeReflection range{};
            range.type = static_cast<ShaderBindingType>(r.read<u32>());
            range.category = static_cast<ShaderParameterCategory>(r.read<u32>());
            range.descriptor_set = r.read<u32>();
            range.descriptor_range_index = r.read<u32>();
            range.descriptor_range_count = r.read<u32>();
            range.binding = r.read<u32>();
            range.second_binding = r.read<u32>();
            range.count = r.read<u32>();
            range.image_format = r.read<u32>();
            range.access = static_cast<ShaderResourceAccess>(r.read<u32>());
            range.is_comparison_sampler = r.read<u8>() != 0;
            range.is_depth_texture = r.read<u8>() != 0;
            range.is_multisampled_texture = r.read<u8>() != 0;
            range.specializable = r.read<u8>() != 0;
            return range;
        }

        /// Writes vector to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param items `items` value used by the operation.
        /// @param write_one `write_one` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        template <typename T, typename WriteOne>
        void write_vector(ByteWriter &w, const vector<T> &items, WriteOne write_one) {
            w.write(static_cast<u32>(items.size()));
            for (const T &item : items) {
                write_one(w, item);
            }
        }

        /// Returns the valid collection count for this `Slang`.
        ///
        /// @param r `r` value used by the operation.
        /// @param count Number of elements or operations to process.
        /// @param minimum_item_bytes `minimum_item_bytes` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] bool valid_collection_count(ByteReader &r, u32 count, usize minimum_item_bytes) {
            if (!r.ok() || count > max_shader_cache_collection_items || minimum_item_bytes == 0 ||
                static_cast<usize>(count) > r.remaining() / minimum_item_bytes) {
                r.fail();
                return false;
            }
            return true;
        }

        template <typename T, typename ReadOne>
        [[nodiscard]] vector<T> read_vector(ByteReader &r, usize minimum_item_bytes, ReadOne read_one) {
            const u32 count = r.read<u32>();
            vector<T> items;
            if (!valid_collection_count(r, count, minimum_item_bytes)) {
                return items;
            }
            items.reserve(count);
            for (u32 i = 0; i < count && r.ok(); ++i) {
                items.push_back(read_one(r));
            }
            return items;
        }

        /// Writes field to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param field `field` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_field(ByteWriter &w, const ShaderFieldReflection &field) {
            w.write_string(field.name);
            w.write(static_cast<u8>(field.type ? 1 : 0));
            if (field.type) {
                write_type_reflection(w, *field.type);
            }
            w.write(field.offset);
            w.write(field.size);
            w.write(field.stride);
        }

        /// Reads field from the associated source.
        ///
        /// @param r `r` value used by the operation.
        /// @param depth Depth of the target extent.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderFieldReflection read_field(ByteReader &r, usize depth) {
            ShaderFieldReflection field{};
            field.name = r.read_string();
            if (r.read<u8>() != 0) {
                field.type = read_type_reflection(r, depth);
            }
            field.offset = r.read<u64>();
            field.size = r.read<u64>();
            field.stride = r.read<u64>();
            return field;
        }

        /// Writes type reflection to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_type_reflection(ByteWriter &w, const ShaderTypeReflection &type) {
            w.write_string(type.name);
            w.write_string(type.full_name);
            w.write(static_cast<u32>(type.kind));
            w.write(static_cast<u32>(type.scalar_type));
            w.write(static_cast<u32>(type.resource_shape));
            w.write(static_cast<u32>(type.resource_access));
            w.write(static_cast<u32>(type.matrix_layout));
            w.write(type.row_count);
            w.write(type.column_count);
            w.write(type.element_count);
            w.write(type.size);
            w.write(type.stride);
            w.write(type.alignment);
            write_vector<ShaderFieldReflection>(w, type.fields, write_field);
            w.write(static_cast<u8>(type.element_type ? 1 : 0));
            if (type.element_type) {
                write_type_reflection(w, *type.element_type);
            }
            write_vector<ShaderBindingRangeReflection>(w, type.binding_ranges, write_binding_range);
        }

        /// Reads type reflection from the associated source.
        ///
        /// @param r `r` value used by the operation.
        /// @param depth Depth of the target extent.
        ///
        /// @return Returns shared ownership of the created object; it remains alive until the final shared owner releases it.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] shared_ptr<ShaderTypeReflection> read_type_reflection(ByteReader &r, usize depth) {
            if (!r.ok() || depth >= max_shader_reflection_nesting_depth) {
                r.fail();
                return {};
            }

            auto type = make_shared<ShaderTypeReflection>();
            type->name = r.read_string();
            type->full_name = r.read_string();
            type->kind = static_cast<ShaderTypeKind>(r.read<u32>());
            type->scalar_type = static_cast<ShaderScalarType>(r.read<u32>());
            type->resource_shape = static_cast<ShaderResourceShape>(r.read<u32>());
            type->resource_access = static_cast<ShaderResourceAccess>(r.read<u32>());
            type->matrix_layout = static_cast<ShaderMatrixLayout>(r.read<u32>());
            type->row_count = r.read<u32>();
            type->column_count = r.read<u32>();
            type->element_count = r.read<u64>();
            type->size = r.read<u64>();
            type->stride = r.read<u64>();
            type->alignment = r.read<i32>();
            type->fields = read_vector<ShaderFieldReflection>(
                r, sizeof(u32) + sizeof(u8) + sizeof(u64) * 3,
                [depth](ByteReader &reader) { return read_field(reader, depth + 1); });
            if (r.read<u8>() != 0) {
                type->element_type = read_type_reflection(r, depth + 1);
            }
            type->binding_ranges = read_vector<ShaderBindingRangeReflection>(
                r, sizeof(u32) * 10 + sizeof(u8) * 3, read_binding_range);
            return type;
        }

        /// Writes parameter to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param param `param` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_parameter(ByteWriter &w, const ShaderParameterReflection &param) {
            w.write_string(param.name);
            w.write(static_cast<u8>(param.type ? 1 : 0));
            if (param.type) {
                write_type_reflection(w, *param.type);
            }
            w.write(static_cast<u32>(param.category));
            w.write(static_cast<u32>(param.stage));
            w.write(param.binding);
            w.write(param.binding_space);
            w.write(param.offset);
            w.write(param.size);
            w.write(param.stride);
            w.write_string(param.semantic_name);
            w.write(param.semantic_index);
            w.write(static_cast<u32>(param.categories.size()));
            for (const ShaderParameterCategory category : param.categories) {
                w.write(static_cast<u32>(category));
            }
            write_vector<ShaderBindingRangeReflection>(w, param.binding_ranges, write_binding_range);
        }

        /// Reads parameter from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderParameterReflection read_parameter(ByteReader &r) {
            ShaderParameterReflection param{};
            param.name = r.read_string();
            if (r.read<u8>() != 0) {
                param.type = read_type_reflection(r);
            }
            param.category = static_cast<ShaderParameterCategory>(r.read<u32>());
            param.stage = static_cast<ShaderStage>(r.read<u32>());
            param.binding = r.read<u32>();
            param.binding_space = r.read<u32>();
            param.offset = r.read<u64>();
            param.size = r.read<u64>();
            param.stride = r.read<u64>();
            param.semantic_name = r.read_string();
            param.semantic_index = r.read<u32>();
            const u32 category_count = r.read<u32>();
            if (!valid_collection_count(r, category_count, sizeof(u32))) {
                return param;
            }
            param.categories.reserve(category_count);
            for (u32 i = 0; i < category_count && r.ok(); ++i) {
                param.categories.push_back(static_cast<ShaderParameterCategory>(r.read<u32>()));
            }
            param.binding_ranges = read_vector<ShaderBindingRangeReflection>(
                r, sizeof(u32) * 10 + sizeof(u8) * 3, read_binding_range);
            return param;
        }

        /// Writes descriptor range to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param range Range of values to process.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_descriptor_range(ByteWriter &w, const ShaderDescriptorRangeReflection &range) {
            w.write(static_cast<u32>(range.type));
            w.write(static_cast<u32>(range.category));
            w.write(range.binding);
            w.write(range.count);
        }

        /// Reads descriptor range from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderDescriptorRangeReflection read_descriptor_range(ByteReader &r) {
            ShaderDescriptorRangeReflection range{};
            range.type = static_cast<ShaderBindingType>(r.read<u32>());
            range.category = static_cast<ShaderParameterCategory>(r.read<u32>());
            range.binding = r.read<u32>();
            range.count = r.read<u32>();
            return range;
        }

        /// Writes descriptor set to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param set `set` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_descriptor_set(ByteWriter &w, const ShaderDescriptorSetReflection &set) {
            w.write(set.space);
            write_vector<ShaderDescriptorRangeReflection>(w, set.ranges, write_descriptor_range);
        }

        /// Reads descriptor set from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderDescriptorSetReflection read_descriptor_set(ByteReader &r) {
            ShaderDescriptorSetReflection set{};
            set.space = r.read<u32>();
            set.ranges = read_vector<ShaderDescriptorRangeReflection>(r, sizeof(u32) * 4, read_descriptor_range);
            return set;
        }

        /// Writes entry point to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param entry_point `entry_point` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_entry_point(ByteWriter &w, const ShaderEntryPointReflection &entry_point) {
            w.write_string(entry_point.name);
            w.write_string(entry_point.name_override);
            w.write(static_cast<u32>(entry_point.stage));
            w.write(entry_point.compute_thread_group_size[0]);
            w.write(entry_point.compute_thread_group_size[1]);
            w.write(entry_point.compute_thread_group_size[2]);
            w.write(entry_point.compute_wave_size);
            w.write(static_cast<u8>(entry_point.uses_sample_rate_input ? 1 : 0));
            w.write(static_cast<u8>(entry_point.has_default_constant_buffer ? 1 : 0));
            write_vector<ShaderParameterReflection>(w, entry_point.parameters, write_parameter);
            write_vector<ShaderParameterReflection>(w, entry_point.result_parameters, write_parameter);
        }

        /// Reads entry point from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderEntryPointReflection read_entry_point(ByteReader &r) {
            ShaderEntryPointReflection entry_point{};
            entry_point.name = r.read_string();
            entry_point.name_override = r.read_string();
            entry_point.stage = static_cast<ShaderStage>(r.read<u32>());
            entry_point.compute_thread_group_size[0] = r.read<u32>();
            entry_point.compute_thread_group_size[1] = r.read<u32>();
            entry_point.compute_thread_group_size[2] = r.read<u32>();
            entry_point.compute_wave_size = r.read<u32>();
            entry_point.uses_sample_rate_input = r.read<u8>() != 0;
            entry_point.has_default_constant_buffer = r.read<u8>() != 0;
            constexpr usize minimum_parameter_bytes = sizeof(u32) * 9 + sizeof(u64) * 3 + sizeof(u8);
            entry_point.parameters = read_vector<ShaderParameterReflection>(r, minimum_parameter_bytes, read_parameter);
            entry_point.result_parameters = read_vector<ShaderParameterReflection>(r, minimum_parameter_bytes, read_parameter);
            return entry_point;
        }

        /// Writes reflection to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param reflection `reflection` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_reflection(ByteWriter &w, const ShaderReflection &reflection) {
            write_vector<ShaderParameterReflection>(w, reflection.global_parameters, write_parameter);
            write_vector<ShaderEntryPointReflection>(w, reflection.entry_points, write_entry_point);
            write_vector<ShaderDescriptorSetReflection>(w, reflection.descriptor_sets, write_descriptor_set);
            w.write(static_cast<u32>(reflection.hashed_strings.size()));
            for (const UString &hashed_string : reflection.hashed_strings) {
                w.write_string(hashed_string.cpp_string());
            }
            w.write_string(reflection.json.cpp_string());
            w.write(reflection.global_constant_buffer_binding);
            w.write(reflection.global_constant_buffer_size);
            w.write(reflection.bindless_space_index);
            w.write(static_cast<u8>(reflection.metal_slots ? 1 : 0));
        }

        /// Reads reflection from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderReflection read_reflection(ByteReader &r) {
            ShaderReflection reflection{};
            constexpr usize minimum_parameter_bytes = sizeof(u32) * 9 + sizeof(u64) * 3 + sizeof(u8);
            constexpr usize minimum_entry_point_bytes = sizeof(u32) * 9 + sizeof(u8) * 2;
            reflection.global_parameters = read_vector<ShaderParameterReflection>(r, minimum_parameter_bytes, read_parameter);
            reflection.entry_points = read_vector<ShaderEntryPointReflection>(r, minimum_entry_point_bytes, read_entry_point);
            reflection.descriptor_sets = read_vector<ShaderDescriptorSetReflection>(r, sizeof(u32) * 2, read_descriptor_set);
            const u32 hashed_string_count = r.read<u32>();
            if (!valid_collection_count(r, hashed_string_count, sizeof(u32))) {
                return reflection;
            }
            reflection.hashed_strings.reserve(hashed_string_count);
            for (u32 i = 0; i < hashed_string_count && r.ok(); ++i) {
                reflection.hashed_strings.emplace_back(r.read_string());
            }
            reflection.json = UString{r.read_string()};
            reflection.global_constant_buffer_binding = r.read<u32>();
            reflection.global_constant_buffer_size = r.read<u64>();
            reflection.bindless_space_index = r.read<i32>();
            reflection.metal_slots = r.read<u8>() != 0;
            return reflection;
        }

        /// Writes target to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param target `target` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_target(ByteWriter &w, const ShaderTarget &target) {
            w.write(static_cast<u32>(target.format));
            w.write_string(target.profile);
        }

        /// Reads target from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderTarget read_target(ByteReader &r) {
            ShaderTarget target{};
            target.format = static_cast<ShaderTargetFormat>(r.read<u32>());
            target.profile = r.read_string();
            return target;
        }

        /// Retrieves or produces the write bytecode selected by the supplied arguments.
        ///
        /// @param w `w` value used by the operation.
        /// @param bytecode `bytecode` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_bytecode(ByteWriter &w, const ShaderBytecode &bytecode) {
            w.write(static_cast<u32>(bytecode.target));
            w.write_string(bytecode.profile);
            w.write_string(bytecode.entry_point);
            w.write_bytes_vector(bytecode.bytes);
        }

        /// Retrieves or produces the read bytecode selected by the supplied arguments.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderBytecode read_bytecode(ByteReader &r) {
            ShaderBytecode bytecode{};
            bytecode.target = static_cast<ShaderTargetFormat>(r.read<u32>());
            bytecode.profile = r.read_string();
            bytecode.entry_point = r.read_string();
            bytecode.bytes = r.read_bytes_vector();
            return bytecode;
        }

        /// Writes target artifact to the associated destination.
        ///
        /// @param w `w` value used by the operation.
        /// @param artifact `artifact` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void write_target_artifact(ByteWriter &w, const ShaderCacheTargetArtifact &artifact) {
            write_target(w, artifact.target);
            write_reflection(w, artifact.reflection);
            write_vector<ShaderBytecode>(w, artifact.bytecode, write_bytecode);
        }

        /// Reads target artifact from the associated source.
        ///
        /// @param r `r` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ShaderCacheTargetArtifact read_target_artifact(ByteReader &r) {
            ShaderCacheTargetArtifact artifact{};
            artifact.target = read_target(r);
            artifact.reflection = read_reflection(r);
            artifact.bytecode = read_vector<ShaderBytecode>(r, sizeof(u32) * 4, read_bytecode);
            return artifact;
        }

        /// Performs the cache file path operation for `Slang` using the supplied arguments.
        ///
        /// @param directory `directory` value used by the operation.
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] path cache_file_path(const path &directory, u64 key) {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(key));
            return directory / (string{hex} + ".sc");
        }

        /// Performs the reflection cache file path operation for `Slang` using the supplied arguments.
        ///
        /// @param directory `directory` value used by the operation.
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] path reflection_cache_file_path(const path &directory, u64 key) {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(key));
            return directory / (string{hex} + ".sr");
        }

    } // namespace

    /// Computes shader cache key using the supplied arguments and current state.
    ///
    /// @param module_name Name used to identify or label the target.
    /// @param source_text `source_text` value used by the operation.
    /// @param variant_canonical `variant_canonical` value used by the operation.
    /// @param options Configuration values controlling the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] u64 compute_shader_cache_key(
        string_view module_name,
        string_view source_text,
        string_view variant_canonical,
        const ShaderCompileOptions &options) noexcept {
        u64 value = 0xcbf29ce484222325ull;
        const auto mix_byte = [&value](u8 byte) { value = (value ^ byte) * 0x100000001b3ull; };
        const auto mix_text = [&](string_view text) {
            for (const char c : text) {
                mix_byte(static_cast<u8>(c));
            }
            mix_byte(0);
        };
        const auto mix_u32 = [&](u32 v) {
            for (int i = 0; i < 4; ++i) {
                mix_byte(static_cast<u8>((v >> (i * 8)) & 0xFFu));
            }
        };

        mix_u32(shader_cache_format_version);
        {
            const u64 override_fingerprint = shader_override_fingerprint();
            mix_u32(static_cast<u32>(override_fingerprint));
            mix_u32(static_cast<u32>(override_fingerprint >> 32));
        }
        mix_text(module_name);
        mix_text(source_text);
        mix_text(variant_canonical);


        mix_u32(static_cast<u32>(options.optimization));
        // The override that changes what `Default` means (see effective_optimization).
        if (const char *override_level = std::getenv("STURDY_SHADER_OPTIMIZATION")) {
            mix_text(override_level);
        }
        // What is generated depends on the Slang that generates it and on the targets it is asked for; an entry made by another Slang (an
        // engine update) or for other targets must not be served as this one.
        mix_text(spGetBuildTagString());
        for (const ShaderTarget &target : options.targets) {
            mix_u32(static_cast<u32>(target.format));
            mix_text(target.profile);
        }
        mix_byte(static_cast<u8>(options.allow_glsl_syntax ? 1 : 0));
        mix_byte(static_cast<u8>(options.skip_spirv_validation ? 1 : 0));
        mix_byte(static_cast<u8>(options.enable_effect_annotations ? 1 : 0));
        for (const string &search_path : options.search_paths) {
            mix_text(search_path);
        }
        for (const ShaderEntryPointRequest &entry_point : options.entry_points) {
            mix_text(entry_point.name);
            mix_u32(static_cast<u32>(entry_point.stage));
        }
        // Base-option macros (as opposed to ShaderVariantKey defines, which arrive through
        // `variant_canonical`) select code paths too. Leaving them out made every macro-configured base
        // compile of one module share a cache entry, so the first variant ever built was served for all
        // later ones (found wiring displacement: SFT_HF_ALGORITHM=0..4 all rendered identically).
        for (const ShaderMacro &macro : options.macros) {
            mix_text(macro.name);
            mix_text(macro.value);
        }
        return value;
    }

    void report_shader_cache_issue(const ShaderCacheIssue &issue, string_view operation, string_view what) {
        if (issue.routine()) {
            Foundation::log_debug("Shader cache: {} {}: {}", operation, what, issue.message);
            return;
        }
        SFT_LOG_WARN_THROTTLED(10000, "Shader cache: {} {} failed: {}. Shaders will be compiled instead; this costs startup time, nothing else.",
                               operation, what, issue.message);
    }

    namespace {

        [[nodiscard]] std::unexpected<ShaderCacheIssue> cache_issue(ShaderCacheCode code, string message) {
            return std::unexpected(ShaderCacheIssue{code, std::move(message)});
        }

        /// The one way entries are written: `write_body` fills the buffer, the result goes to `final_path` via a temporary file.
        template <typename WriteBody>
        [[nodiscard]] ShaderCacheResult<void> store_cache_file(const path &directory, const path &final_path, WriteBody &&write_body) {
            try {
                std::error_code ec;
                std::filesystem::create_directories(directory, ec);
                if (ec) {
                    return cache_issue(ShaderCacheCode::DirectoryFailed, "cannot create '" + directory.string() + "': " + ec.message());
                }

                ByteWriter w;
                write_body(w);
                if (w.buffer().size() > max_shader_cache_file_bytes) {
                    return cache_issue(ShaderCacheCode::TooLarge, "the entry for '" + final_path.string() + "' would be " +
                                                                      std::to_string(w.buffer().size()) + " bytes, over the limit of " +
                                                                      std::to_string(max_shader_cache_file_bytes));
                }

                path temp_path = final_path;
                temp_path += ".tmp";
                {
                    ofstream file(temp_path, ios::binary | ios::trunc);
                    if (!file) {
                        return cache_issue(ShaderCacheCode::WriteFailed, "cannot create '" + temp_path.string() + "' (is the folder writable?)");
                    }
                    file.write(reinterpret_cast<const char *>(w.buffer().data()), static_cast<std::streamsize>(w.buffer().size()));
                    file.flush();
                    if (!file) {
                        return cache_issue(ShaderCacheCode::WriteFailed, "cannot write " + std::to_string(w.buffer().size()) + " bytes to '" +
                                                                             temp_path.string() + "' (disk full?)");
                    }
                }
                std::filesystem::rename(temp_path, final_path, ec);
                if (ec) {
                    const string reason = ec.message();
                    std::filesystem::remove(temp_path, ec);
                    return cache_issue(ShaderCacheCode::ReplaceFailed, "cannot move '" + temp_path.string() + "' to '" + final_path.string() + "': " + reason);
                }
                return {};
            } catch (const std::exception &exception) {
                return cache_issue(ShaderCacheCode::Exception, string{"exception while storing '"} + final_path.string() + "': " + exception.what());
            } catch (...) {
                return cache_issue(ShaderCacheCode::Exception, "unknown exception while storing '" + final_path.string() + "'");
            }
        }

    } // namespace

    [[nodiscard]] ShaderCacheResult<ShaderCacheEntry> load_shader_cache_entry(
        const path &directory, u64 key) {
        const path file_path = cache_file_path(directory, key);
        try {
            auto contents = read_cache_file(file_path);
            if (!contents) {
                return std::unexpected(std::move(contents.error()));
            }
            if (contents->size() < sizeof(u32) * 2) {
                return cache_issue(ShaderCacheCode::Truncated, "'" + file_path.string() + "' is " + std::to_string(contents->size()) + " bytes, too short for a header");
            }

            ByteReader r(reinterpret_cast<const byte *>(contents->data()), contents->size());
            if (r.read<u32>() != shader_cache_magic) {
                return cache_issue(ShaderCacheCode::BadMagic, "'" + file_path.string() + "' is not a shader cache entry");
            }
            if (const u32 version = r.read<u32>(); version != shader_cache_format_version) {
                return cache_issue(ShaderCacheCode::VersionMismatch, "'" + file_path.string() + "' has format version " + std::to_string(version) +
                                                                         ", this build reads " + std::to_string(shader_cache_format_version));
            }

            ShaderCacheEntry entry{};
            entry.module_name = r.read_string();
            entry.artifacts = read_vector<ShaderCacheTargetArtifact>(
                r, sizeof(u32) * 2, read_target_artifact);
            if (!r.ok()) {
                return cache_issue(ShaderCacheCode::Corrupt, "'" + file_path.string() + "' does not parse (damaged, or written by a different build)");
            }
            return entry;
        } catch (const std::exception &exception) {
            return cache_issue(ShaderCacheCode::Exception, string{"exception while reading '"} + file_path.string() + "': " + exception.what());
        } catch (...) {
            return cache_issue(ShaderCacheCode::Exception, "unknown exception while reading '" + file_path.string() + "'");
        }
    }

    ShaderCacheResult<void> store_shader_cache_entry(
        const path &directory, u64 key, const ShaderCacheEntry &entry) {
        return store_cache_file(directory, cache_file_path(directory, key), [&entry](ByteWriter &w) {
            w.write(shader_cache_magic);
            w.write(shader_cache_format_version);
            w.write_string(entry.module_name);
            write_vector<ShaderCacheTargetArtifact>(w, entry.artifacts, write_target_artifact);
        });
    }

    [[nodiscard]] bool shader_cache_entry_is_fresh(
        const path &directory, u64 key, const path &shader_source_path) noexcept {
        std::error_code error;
        const std::filesystem::file_time_type cache_time =
            std::filesystem::last_write_time(cache_file_path(directory, key), error);
        if (error) {
            // No entry yet: the routine reason, not worth saying.
            return false;
        }
        const std::filesystem::file_time_type source_time =
            std::filesystem::last_write_time(shader_source_path, error);
        if (error) {
            Foundation::log_debug("Shader cache: cannot read the modification time of '{}' ({}); treating its cache entry as stale.",
                                  shader_source_path.string(), error.message());
            return false;
        }
        return cache_time >= source_time;
    }

    [[nodiscard]] ShaderCacheResult<ShaderReflection> load_shader_reflection_cache_entry(
        const path &directory, u64 key) {
        const path file_path = reflection_cache_file_path(directory, key);
        try {
            auto contents = read_cache_file(file_path);
            if (!contents) {
                return std::unexpected(std::move(contents.error()));
            }
            if (contents->size() < sizeof(u32) * 2) {
                return cache_issue(ShaderCacheCode::Truncated, "'" + file_path.string() + "' is " + std::to_string(contents->size()) + " bytes, too short for a header");
            }

            ByteReader r(reinterpret_cast<const byte *>(contents->data()), contents->size());
            if (r.read<u32>() != shader_reflection_cache_magic) {
                return cache_issue(ShaderCacheCode::BadMagic, "'" + file_path.string() + "' is not a shader reflection cache entry");
            }
            if (const u32 version = r.read<u32>(); version != shader_reflection_cache_format_version) {
                return cache_issue(ShaderCacheCode::VersionMismatch, "'" + file_path.string() + "' has format version " + std::to_string(version) +
                                                                         ", this build reads " + std::to_string(shader_reflection_cache_format_version));
            }

            ShaderReflection reflection = read_reflection(r);
            if (!r.ok()) {
                return cache_issue(ShaderCacheCode::Corrupt, "'" + file_path.string() + "' does not parse (damaged, or written by a different build)");
            }
            return reflection;
        } catch (const std::exception &exception) {
            return cache_issue(ShaderCacheCode::Exception, string{"exception while reading '"} + file_path.string() + "': " + exception.what());
        } catch (...) {
            return cache_issue(ShaderCacheCode::Exception, "unknown exception while reading '" + file_path.string() + "'");
        }
    }

    ShaderCacheResult<void> store_shader_reflection_cache_entry(
        const path &directory, u64 key, const ShaderReflection &reflection) {
        return store_cache_file(directory, reflection_cache_file_path(directory, key), [&reflection](ByteWriter &w) {
            w.write(shader_reflection_cache_magic);
            w.write(shader_reflection_cache_format_version);
            write_reflection(w, reflection);
        });
    }

} // namespace SFT::Core::Slang
