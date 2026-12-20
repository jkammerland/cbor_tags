#pragma once

// The Microsoft ABI uses a vendor spelling for potentially overlapping members.
#if __has_cpp_attribute(msvc::no_unique_address)
#define CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#elif __has_cpp_attribute(no_unique_address)
#define CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS [[no_unique_address]]
#else
#define CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS
#endif
