/// C ABI for the parts of the reflection registry that sit beside field and method access: enums, attributes and the display-name overlays,
/// and reading objects back from bytes or JSON. Everything forwards to `TypeRegistry` and `Document.hpp`/`Serialize.hpp`; this layer addresses
/// types and fields by id (the registry's handles are looked up per call) and turns text into the ABI's string-output convention.

#include <Foundation/Foundation.hpp>
#include <Reflection/Reflection.hpp>

#include <cstring>
#include <span>
#include <string_view>

#include <FFI/AbiSupport.hpp>

namespace {

    using SFT::Foundation::UString;
    using SFT::Reflection::Attribute;
    using SFT::Reflection::AttributeValue;
    using SFT::Reflection::EnumInfo;
    using SFT::Reflection::TypeId;
    using SFT::Reflection::TypeInfo;
    using SFT::Reflection::TypeRegistry;

    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] TypeId to_type_id(SturdyReflectionId id) noexcept { return TypeId{.hash = {.high = id.high, .low = id.low}}; }
    [[nodiscard]] SturdyReflectionId to_reflection_id(TypeId id) noexcept { return SturdyReflectionId{.high = id.hash.high, .low = id.hash.low}; }

    [[nodiscard]] SturdyResult resolve_type(SturdyReflectionId type, const TypeInfo **out) noexcept {
        *out = TypeRegistry::instance().find(to_type_id(type));
        return *out != nullptr ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "no reflected type is registered under that id");
    }

    [[nodiscard]] SturdyResult resolve_enum(SturdyReflectionId type, const EnumInfo **out) noexcept {
        *out = TypeRegistry::instance().find_enum(to_type_id(type));
        return *out != nullptr ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "no reflected enum is registered under that id");
    }

    /// Writes `text` out when the caller supplied a buffer or wants the length; both null means the caller does not want it.
    [[nodiscard]] SturdyResult put_text(const UString &text, char *buffer, std::size_t capacity, std::size_t *out_length) noexcept {
        if (buffer == nullptr && out_length == nullptr) {
            return STURDY_OK;
        }
        return copy_string_out(text.cpp_string_view(), buffer, capacity, out_length);
    }

    [[nodiscard]] SturdyReflectionAttribute convert(const AttributeValue &value) noexcept {
        SturdyReflectionAttribute out{};
        if (const auto *flag = std::get_if<bool>(&value)) {
            out.kind = STURDY_REFLECTION_ATTRIBUTE_BOOL;
            out.bool_value = *flag ? STURDY_TRUE : STURDY_FALSE;
        } else if (const auto *integer = std::get_if<SFT::i64>(&value)) {
            out.kind = STURDY_REFLECTION_ATTRIBUTE_INT;
            out.int_value = *integer;
        } else if (const auto *real = std::get_if<SFT::f64>(&value)) {
            out.kind = STURDY_REFLECTION_ATTRIBUTE_FLOAT;
            out.float_value = *real;
        } else {
            out.kind = STURDY_REFLECTION_ATTRIBUTE_STRING;
        }
        return out;
    }

    /// The registry's overlay handles, resolved from a type id (and field id).
    [[nodiscard]] SturdyResult resolve_type_handle(SturdyReflectionId type, SFT::Reflection::TypeHandle *out) noexcept {
        *out = TypeRegistry::instance().handle_for(to_type_id(type));
        return out->index != SFT::Reflection::TypeHandle::invalid_index ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "no reflected type is registered under that id");
    }

    [[nodiscard]] SturdyResult resolve_field_handle(SturdyReflectionId type, SturdyReflectionId field, SFT::Reflection::FieldHandle *out) noexcept {
        SFT::Reflection::TypeHandle owner;
        if (const SturdyResult resolved = resolve_type_handle(type, &owner); resolved != STURDY_OK) {
            return resolved;
        }
        *out = TypeRegistry::instance().field_handle(owner, to_type_id(field));
        return TypeRegistry::instance().resolve(*out) != nullptr ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "no such field on that type");
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_reflection_find_enum(const char *name, SturdyReflectionId *out_enum) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_enum == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and output pointer must not be null");
        }
        const EnumInfo *found = TypeRegistry::instance().find_enum(SFT::Foundation::ustr{std::string_view{name}});
        if (found == nullptr) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "no reflected enum is registered under that name");
        }
        *out_enum = to_reflection_id(found->key);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_info(SturdyReflectionId enum_type, SturdyReflectionEnumInfo *out_info) {
    return guarded([&]() -> SturdyResult {
        const EnumInfo *found = nullptr;
        if (out_info == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        if (const SturdyResult resolved = resolve_enum(enum_type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        out_info->size = static_cast<uint32_t>(found->size);
        out_info->align = static_cast<uint32_t>(found->align);
        out_info->enumerator_count = static_cast<uint32_t>(found->enumerators.size());
        out_info->underlying_type = to_reflection_id(found->underlying_type);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_name(SturdyReflectionId enum_type, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const EnumInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_enum(enum_type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        return put_text(found->canonical_name, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_enumerator(SturdyReflectionId enum_type, uint32_t index, int64_t *out_value, char *name, size_t capacity,
                                                               size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        const EnumInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_enum(enum_type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        if (index >= found->enumerators.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "enumerator index is past enumerator_count");
        }
        if (out_value != nullptr) {
            *out_value = found->enumerators[index].value;
        }
        return put_text(found->enumerators[index].name, name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_value_of(SturdyReflectionId enum_type, const char *name, int64_t *out_value) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_value == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and output pointer must not be null");
        }
        const EnumInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_enum(enum_type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        const auto *enumerator = found->find_enumerator(std::string_view{name});
        if (enumerator == nullptr) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the enum has no enumerator with that name");
        }
        *out_value = enumerator->value;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_name_of(SturdyReflectionId enum_type, int64_t value, char *name, size_t capacity, size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        const EnumInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_enum(enum_type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        const auto *enumerator = found->find_enumerator(value);
        if (enumerator == nullptr) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the enum has no enumerator with that value");
        }
        return put_text(enumerator->name, name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_register_enum(const char *canonical_name, uint32_t size, uint32_t align, const SturdyReflectionEnumerator *enumerators,
                                                             uint32_t enumerator_count, SturdyReflectionId *out_enum) {
    return guarded([&]() -> SturdyResult {
        if (canonical_name == nullptr || canonical_name[0] == '\0' || out_enum == nullptr || (enumerators == nullptr && enumerator_count != 0)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a name, an output pointer and (for a non-empty enum) the enumerators are required");
        }
        if (size == 0 || size > 8 || align == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "size must be 1 to 8 bytes and align at least 1");
        }
        if (TypeRegistry::instance().find_enum(TypeId::from_name(std::string_view{canonical_name})) != nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "an enum is already registered under that name");
        }
        EnumInfo info;
        info.key = TypeId::from_name(std::string_view{canonical_name});
        info.canonical_name = UString{canonical_name};
        info.size = size;
        info.align = align;
        for (uint32_t i = 0; i < enumerator_count; ++i) {
            if (enumerators[i].name == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "an enumerator has no name");
            }
            info.enumerators.push_back(SFT::Reflection::EnumeratorInfo{.name = UString{enumerators[i].name}, .value = enumerators[i].value, .attributes = {}});
        }
        const auto registered = TypeRegistry::instance().register_enum(std::move(info));
        if (!registered) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, registered.error().message.cpp_string().c_str());
        }
        *out_enum = to_reflection_id(*registered);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_unregister_enum(SturdyReflectionId enum_type) {
    return guarded([&]() -> SturdyResult {
        if (!TypeRegistry::instance().unregister_enum(to_type_id(enum_type))) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "no reflected enum is registered under that id");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_type_attribute_count(SturdyReflectionId type, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        *out_count = static_cast<uint32_t>(TypeRegistry::instance().effective_type_attributes(handle).size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_type_attribute(SturdyReflectionId type, uint32_t index, SturdyReflectionAttribute *out_attribute, char *name,
                                                              size_t name_capacity, size_t *out_name_length, char *text, size_t text_capacity,
                                                              size_t *out_text_length) {
    return guarded([&]() -> SturdyResult {
        if (out_attribute == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        const std::vector<Attribute> attributes = TypeRegistry::instance().effective_type_attributes(handle);
        if (index >= attributes.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "attribute index is past the attribute count");
        }
        const Attribute &attribute = attributes[index];
        *out_attribute = convert(attribute.value);
        if (const SturdyResult written = put_text(attribute.name, name, name_capacity, out_name_length); written != STURDY_OK) {
            return written;
        }
        if (const auto *string = std::get_if<UString>(&attribute.value)) {
            return put_text(*string, text, text_capacity, out_text_length);
        }
        return put_text(UString{}, text, text_capacity, out_text_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_add_type_attribute(SturdyReflectionId type, const char *name, SturdyReflectionAttribute value, const char *text) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        AttributeValue converted;
        switch (value.kind) {
        case STURDY_REFLECTION_ATTRIBUTE_BOOL: converted = value.bool_value != STURDY_FALSE; break;
        case STURDY_REFLECTION_ATTRIBUTE_INT: converted = static_cast<SFT::i64>(value.int_value); break;
        case STURDY_REFLECTION_ATTRIBUTE_FLOAT: converted = static_cast<SFT::f64>(value.float_value); break;
        case STURDY_REFLECTION_ATTRIBUTE_STRING:
            if (text == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a string attribute needs its text");
            }
            converted = UString{text};
            break;
        default: return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown attribute kind");
        }
        if (!TypeRegistry::instance().add_type_attribute_override(handle, SFT::Reflection::Detail::make_attribute(std::string_view{name}, std::move(converted)))) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the type was unregistered");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_set_type_name_override(SturdyReflectionId type, const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return TypeRegistry::instance().set_type_name_override(handle, UString{name}) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the type was unregistered");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_effective_type_name(SturdyReflectionId type, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return put_text(TypeRegistry::instance().effective_type_name(handle), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_clear_type_overlay(SturdyReflectionId type) {
    return guarded([&]() -> SturdyResult {
        SFT::Reflection::TypeHandle handle;
        if (const SturdyResult resolved = resolve_type_handle(type, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return TypeRegistry::instance().clear_type_overlay(handle) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the type was unregistered");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_set_field_name_override(SturdyReflectionId type, SturdyReflectionId field, const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        SFT::Reflection::FieldHandle handle;
        if (const SturdyResult resolved = resolve_field_handle(type, field, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return TypeRegistry::instance().set_field_name_override(handle, UString{name}) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the field was unregistered");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_effective_field_name(SturdyReflectionId type, SturdyReflectionId field, char *buffer, size_t capacity,
                                                                    size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Reflection::FieldHandle handle;
        if (const SturdyResult resolved = resolve_field_handle(type, field, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return put_text(TypeRegistry::instance().effective_field_name(handle), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_clear_field_overlay(SturdyReflectionId type, SturdyReflectionId field) {
    return guarded([&]() -> SturdyResult {
        SFT::Reflection::FieldHandle handle;
        if (const SturdyResult resolved = resolve_field_handle(type, field, &handle); resolved != STURDY_OK) {
            return resolved;
        }
        return TypeRegistry::instance().clear_field_overlay(handle) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the field was unregistered");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_deserialize(SturdyReflectionId type, void *object, const uint8_t *bytes, size_t length, size_t *out_consumed) {
    return guarded([&]() -> SturdyResult {
        if (object == nullptr || (bytes == nullptr && length != 0)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "object and bytes must not be null");
        }
        const TypeInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_type(type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        SFT::usize consumed = 0;
        const auto read = SFT::Reflection::deserialize_from_bytes(*found, object, std::span<const std::byte>{reinterpret_cast<const std::byte *>(bytes), length}, consumed);
        if (!read) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, read.error().message.cpp_string().c_str());
        }
        if (out_consumed != nullptr) {
            *out_consumed = consumed;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_reflection_from_json(SturdyReflectionId type, void *object, const char *json, size_t length) {
    return guarded([&]() -> SturdyResult {
        if (object == nullptr || json == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "object and json must not be null");
        }
        const TypeInfo *found = nullptr;
        if (const SturdyResult resolved = resolve_type(type, &found); resolved != STURDY_OK) {
            return resolved;
        }
        const auto parsed = SFT::Reflection::parse_json(std::string_view{json, length});
        if (!parsed) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, parsed.error().message.cpp_string().c_str());
        }
        const auto applied = SFT::Reflection::from_document(*found, object, *parsed);
        if (!applied) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, applied.error().message.cpp_string().c_str());
        }
        return STURDY_OK;
    });
}

} // extern "C"
