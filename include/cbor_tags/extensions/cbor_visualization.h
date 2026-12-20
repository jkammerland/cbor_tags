#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_traversal.h"
#include "cbor_tags/detail/visualization/annotation.h"
#include "cbor_tags/detail/visualization/cddl_schema.h"
#include "cbor_tags/detail/visualization/diagnostic.h"
#include "cbor_tags/detail/visualization/types.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>

namespace cbor::tags {

template <typename T> constexpr auto getName(const T &);
template <typename T> constexpr auto getName();

template <IsVariant Variant> constexpr auto getVariantNames() {
    return detail::with_variant_alternatives<Variant>([]<typename... Ts>() {
        std::string result;
        ((result += std::string(getName<Ts>()) + " / "), ...);
        return result.substr(0, result.empty() ? 0 : (result.size() - 3));
    });
}

template <IsVariant Variant> constexpr auto getVariantNames(const Variant &) { return getVariantNames<std::remove_cvref_t<Variant>>(); }

template <IsTag T> constexpr auto getTagDef(const T &t) {
    detail::check_class_tag_sources<T>();

    if constexpr (HasTagFreeFunction<T> || HasTagNonConstructible<T>) {
        return text::format("#6.{}", static_cast<std::uint64_t>(detail::get_major_6_tag_from_class(t)));
    } else {
        if constexpr (IsTuple<T>) {
            const auto tag = std::get<0>(t);
            return text::format("#6.{}", static_cast<std::uint64_t>(tag));
        } else {
            return text::format("#6.{}", static_cast<std::uint64_t>(t.cbor_tag));
        }
    }
}

template <typename T> constexpr auto getName(const T &) { return getName<std::remove_cvref_t<T>>(); }

template <typename T> constexpr auto getName() {
    if constexpr (IsUnsigned<T>) {
        return "uint";
    } else if constexpr (IsNegative<T>) {
        return "nint";
    } else if constexpr (IsSigned<T>) {
        return "int";
    } else if constexpr (IsTextString<T>) {
        return "tstr";
    } else if constexpr (IsBinaryString<T>) {
        return "bstr";
    } else if constexpr (IsArray<T>) {
        return "array";
    } else if constexpr (IsMap<T>) {
        return "map";
    } else if constexpr (IsTag<T>) {
        return detail::short_type_name<T>();
    } else if constexpr (IsSimple<T>) {
        if constexpr (IsBool<T>) {
            return "bool";
        } else if constexpr (IsFloat16<T>) {
            return "float16";
        } else if constexpr (IsFloat32<T>) {
            return "float32";
        } else if constexpr (IsFloat64<T>) {
            return "float64";
        } else if constexpr (IsNull<T>) {
            return "null";
        } else {
            return "simple";
        }
    } else {
        if constexpr (IsOptional<T>) {
            using value_type = typename T::value_type;
            static_assert(!smart_ptr::detail::has_pointer_null_wire_v<true, true, value_type>,
                          "CDDL std::optional<T> cannot contain a smart pointer null state because both empty states use CBOR null");
            auto name = getName<value_type>();
            return std::string(name) + " / null";
        } else if constexpr (detail::IsSmartPointer<T>) {
            using element_type = detail::smart_pointer_element_t<T>;
            static_assert(detail::is_supported_smart_pointer_v<T>,
                          "CDDL smart pointer support requires a structurally compatible unique or shared pointer, and T must be "
                          "non-const, non-void, and non-array");
            static_assert(std::default_initializable<element_type>,
                          "CDDL smart pointer support requires default-initializable pointee types because pointer decode constructs T");
            auto name = getName<element_type>();
            if constexpr (detail::IsSharedPointer<T>) {
                return "null / #6.28(" + std::string(name) + ") / #6.29(uint)";
            } else {
                static_assert(!detail::has_known_null_wire_v<element_type>,
                              "CDDL unique pointer cannot use T when T also has a CBOR null state");
                return std::string(name) + " / null";
            }
        } else if constexpr (IsVariant<T>) {
            return getVariantNames<T>();
        } else {
            return detail::short_type_name<T>();
        }
    }
}

namespace cddl {

template <typename T, typename OutputBuffer, typename Context = detail::CDDLContext>
auto schema_to(OutputBuffer &output_buffer, cddl::options options = {}, Context context = {}) {
    detail::reject_unavailable_cddl_array_field_labels(options);

    using value_type = std::remove_cvref_t<T>;
    return detail::cddl_schema_to_impl<value_type>(output_buffer, options, context);
}

} // namespace cddl

template <typename CborBuffer, typename OutputBuffer>
auto buffer_annotate(const CborBuffer &cbor_buffer, OutputBuffer &output_buffer, AnnotationOptions options = {}) {
    if (options.diagnostic_data) {
        throw std::runtime_error("Diagnostic data not supported");
    }
    if (cbor_buffer.empty()) {
        return;
    }
    if (options.mode == AnnotationMode::smart) {
        detail::buffer_annotate_smart(cbor_buffer, output_buffer, options);
        return;
    }

    detail::buffer_annotate_plain(cbor_buffer, output_buffer, options);
}

template <typename OutputBuffer> constexpr void cddl_prelude_to(OutputBuffer &buffer) {
    text::format_to(std::back_inserter(buffer), "any = #\n"
                                                "\n"
                                                "uint = #0\n"
                                                "nint = #1\n"
                                                "int = uint / nint\n"
                                                "\n"
                                                "bstr = #2\n"
                                                "bytes = bstr\n"
                                                "tstr = #3\n"
                                                "text = tstr\n"
                                                "\n"
                                                "tdate = #6.0(tstr)\n"
                                                "time = #6.1(number)\n"
                                                "number = int / float\n"
                                                "biguint = #6.2(bstr)\n"
                                                "bignint = #6.3(bstr)\n"
                                                "bigint = biguint / bignint\n"
                                                "integer = int / bigint\n"
                                                "unsigned = uint / biguint\n"
                                                "decfrac = #6.4([e10: int, m: integer])\n"
                                                "bigfloat = #6.5([e2: int, m: integer])\n"
                                                "eb64url = #6.21(any)\n"
                                                "eb64legacy = #6.22(any)\n"
                                                "eb16 = #6.23(any)\n"
                                                "encoded-cbor = #6.24(bstr)\n"
                                                "uri = #6.32(tstr)\n"
                                                "b64url = #6.33(tstr)\n"
                                                "b64legacy = #6.34(tstr)\n"
                                                "regexp = #6.35(tstr)\n"
                                                "mime-message = #6.36(tstr)\n"
                                                "cbor-any = #6.55799(any)\n"
                                                "\n"
                                                "float16 = #7.25\n"
                                                "float32 = #7.26\n"
                                                "float64 = #7.27\n"
                                                "float16-32 = float16 / float32\n"
                                                "float32-64 = float32 / float64\n"
                                                "float = float16-32 / float64\n"
                                                "\n"
                                                "false = #7.20\n"
                                                "true = #7.21\n"
                                                "bool = false / true\n"
                                                "nil = #7.22\n"
                                                "null = nil\n"
                                                "undefined = #7.23\n");
}

template <typename OutputBuffer, typename Decoder> struct diagnostic_visitor {
    OutputBuffer     &output_buffer;
    Decoder          &dec;
    DiagnosticOptions options;

    constexpr void check_depth() const {
        if (options.current_depth >= options.max_depth) {
            throw std::runtime_error("CBOR diagnostic nesting depth exceeded");
        }
    }

    constexpr DiagnosticOptions child_options() const {
        auto child = options;
        ++child.current_depth;
        return child;
    }

    template <typename Header> constexpr void render_indefinite_string() { (*this)(Header{.indefinite = true}); }

    template <typename T> constexpr void operator()(const T &arg) {
        detail::diagnostic_renderer<OutputBuffer> renderer{.output_buffer = output_buffer, .options = options};
        if constexpr (IsAnyHeader<T>) {
            renderer.render([&](auto &visitor, auto *failure) {
                return detail::walk_decoded_item(dec, arg, visitor, {.max_depth = std::numeric_limits<std::size_t>::max()}, failure);
            });
        } else {
            // Scalar visitors historically also support a decoder-free facade.
            renderer.scalar(arg);
        }
    }
};

template <typename OutputBuffer, typename Decoder>
auto make_diagnostic_visitor(OutputBuffer &output_buffer, Decoder &dec, DiagnosticOptions options) {
    return diagnostic_visitor<OutputBuffer, Decoder>{output_buffer, dec, options};
}

template <CborInputBuffer CborBuffer, typename OutputBuffer>
constexpr void buffer_diagnostic(const CborBuffer &buffer, OutputBuffer &output_buffer, DiagnosticOptions options = {}) {
    auto                                      dec = make_decoder(buffer);
    detail::diagnostic_renderer<OutputBuffer> renderer{.output_buffer = output_buffer, .options = options, .sequence = true};
    text::format_to(std::back_inserter(output_buffer), "{}", options.row_options.format_by_rows ? "[\n" : "[");
    while (!detail::decoder_at_end(dec)) {
        renderer.render([&](auto &visitor, auto *failure) {
            return detail::walk_item_status(dec, visitor, {.max_depth = std::numeric_limits<std::size_t>::max()}, failure);
        });
    }
    if (options.row_options.format_by_rows && renderer.emitted) {
        text::format_to(std::back_inserter(output_buffer), "\n");
    }
    text::format_to(std::back_inserter(output_buffer), "]");
}

} // namespace cbor::tags
