#pragma once

#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cwt/fields.h"
#include "cbor_tags/detail/cbor_item_shape.h"
#include "cbor_tags/detail/cwt_codec.h"

#include <array>

namespace cbor::tags::cwt::detail {

// A binding keeps the caller's reference, even in a const map. Probe the
// argument that the codec receives when an optional field is present.
template <typename Self, typename Argument> consteval bool field_payload_is_item() {
    if constexpr (tags::detail::BoundEncoderOverride<Self, Argument>)
        return true;
    else
        return tags::detail::codec_payload_encodes_one_item<Self, Argument>();
}

template <typename Self, typename Value> consteval bool field_encodes_one_item() {
    if constexpr (field_optional<std::remove_cvref_t<Value>>)
        return field_payload_is_item<Self, decltype(*std::declval<Value>())>();
    else
        return field_payload_is_item<Self, Value>();
}

template <typename Encoder, typename Map> void encode_fields(Encoder &enc, const Map &map) {
    std::uint64_t size{};
    for_each_field(map, [&](const auto &binding) {
        using Value = std::remove_cvref_t<decltype(*binding.value)>;
        static_assert(field_encodes_one_item<Encoder, decltype(*binding.value)>(), "CWT field value must encode exactly one CBOR item");

        if constexpr (field_optional<Value>) {
            size += binding.value->has_value();
        } else {
            ++size;
        }
    });

    enc.encode(as_map{size});
    for_each_field(map, [&](const auto &binding) {
        using Binding = std::remove_cvref_t<decltype(binding)>;
        if constexpr (field_optional<std::remove_cvref_t<decltype(*binding.value)>>) {
            if (*binding.value) {
                enc.encode(Binding::label_value());
                enc.encode(**binding.value);
            }
        } else {
            enc.encode(Binding::label_value());
            enc.encode(*binding.value);
        }
    });
}

template <typename Value>
concept UnorderedFieldContainer = requires(const Value &current, Value &staged) {
    Value(typename Value::size_type{}, current.hash_function(), current.key_eq(), current.get_allocator());
    staged.max_load_factor(current.max_load_factor());
};

template <typename Value>
concept AllocatedOrderedFieldContainer = requires(const Value &current) { Value(current.key_comp(), current.get_allocator()); };

template <typename Value>
concept AssociativeFieldContainer =
    requires(const Value &current) { current.key_comp(); } || requires(const Value &current) { current.key_eq(); };

template <typename Value>
concept FixedCapacityFieldContainer = requires(const Value &current) {
    { current.full() } -> std::convertible_to<bool>;
    current.capacity();
};

// Fixed-capacity containers and associative containers whose storage cannot
// be reconstructed through their allocator keep the caller's destination.
template <typename Value>
concept ReplaceableFieldContainer = std::ranges::range<Value> && (IsString<Value> || IsRangeOfCborValues<Value>) && !IsView<Value> &&
                                    !IsFixedArray<Value> && !FixedCapacityFieldContainer<Value> && std::assignable_from<Value &, Value> &&
                                    (UnorderedFieldContainer<Value> || AllocatedOrderedFieldContainer<Value> ||
                                     (!AssociativeFieldContainer<Value> && std::default_initializable<Value>));

// Stage a replacement using the destination's container policies.
template <ReplaceableFieldContainer Value> Value empty_like(const Value &current) {
    if constexpr (UnorderedFieldContainer<Value>) {
        Value staged(0, current.hash_function(), current.key_eq(), current.get_allocator());
        staged.max_load_factor(current.max_load_factor());
        return staged;
    } else if constexpr (AllocatedOrderedFieldContainer<Value>) {
        return Value(current.key_comp(), current.get_allocator());
    } else {
        return tags::detail::make_decode_value_for<Value>(current);
    }
}

template <typename Decoder, typename Observer, typename ReadValue, typename... Bindings>
status_code decode_fields(Decoder &dec, field_map<Bindings...> &map, major_type major, std::byte info, Observer &&observe,
                          ReadValue &&read_value) try {
    std::array<bool, sizeof...(Bindings)> present{};
    seen_header_labels                    seen;

    const auto status = decode_map_entries(dec, major, info, [&](major_type key_major, std::byte key_info) {
        auto label = decode_header_label(dec, key_major, key_info);
        if (!label) {
            return label.error();
        }
        seen.add(*label);
        const auto observed = observe(*label);
        if (observed != status_code::success) {
            return observed;
        }

        bool        matched{};
        auto        result = status_code::success;
        std::size_t index{};
        for_each_field(map, [&](auto &binding) {
            using Binding = std::remove_cvref_t<decltype(binding)>;
            using Value   = std::remove_cvref_t<decltype(*binding.value)>;
            static_assert(field_encodes_one_item<Decoder, decltype(*binding.value)>(), "CWT field value must decode exactly one CBOR item");

            const auto expected_label = Binding::label_value();
            bool       same{};
            if constexpr (std::same_as<std::remove_cv_t<decltype(expected_label)>, integer>) {
                const auto *number = std::get_if<integer>(&*label);
                same               = number && *number == expected_label;
            } else {
                const auto *text = std::get_if<std::string>(&*label);
                same             = text && *text == expected_label;
            }
            if (same) {
                matched        = true;
                present[index] = true;
                if constexpr (field_optional<Value>) {
                    typename Value::value_type decoded{};
                    result = read_value(*label, decoded);
                    if (result == status_code::success) {
                        *binding.value = std::move(decoded);
                    }
                } else if constexpr (ReplaceableFieldContainer<Value>) {
                    // Ordinary variable-length containers accumulate entries.
                    auto decoded = empty_like(*binding.value);
                    result       = read_value(*label, decoded);
                    if (result == status_code::success) {
                        *binding.value = std::move(decoded);
                    }
                } else {
                    // Fixed storage and custom values use the bound destination.
                    result = read_value(*label, *binding.value);
                }
            }
            ++index;
        });
        if (!matched) {
            typename Decoder::encoded_item_view ignored;
            return dec.decode(ignored);
        }
        return result;
    });
    if (status != status_code::success) {
        return status;
    }
    if (seen.has_duplicates()) {
        return status_code::error;
    }

    bool        missing{};
    std::size_t index{};
    for_each_field(map, [&](auto &binding) {
        if constexpr (!field_optional<std::remove_cvref_t<decltype(*binding.value)>>) {
            missing |= !present[index];
        }
        ++index;
    });
    if (missing) {
        return status_code::error;
    }

    index = 0;
    for_each_field(map, [&](auto &binding) {
        if constexpr (field_optional<std::remove_cvref_t<decltype(*binding.value)>>) {
            if (!present[index]) {
                binding.value->reset();
            }
        }
        ++index;
    });
    return status_code::success;
} catch (const tags::detail::decode_status_exception &error) { return error.status; } catch (const tags::parse_incomplete_exception &) {
    return status_code::incomplete;
}

template <typename Decoder, typename Observer, typename... Bindings>
status_code decode_fields(Decoder &dec, field_map<Bindings...> &map, major_type major, std::byte info, Observer &&observe) {
    return decode_fields(dec, map, major, info, std::forward<Observer>(observe),
                         [&](const header_label &, auto &value) { return dec.decode(value); });
}

template <typename Decoder, typename... Bindings>
status_code decode_fields(Decoder &dec, field_map<Bindings...> &map, major_type major, std::byte info) {
    return decode_fields(dec, map, major, info, [](const header_label &) { return status_code::success; });
}

} // namespace cbor::tags::cwt::detail
