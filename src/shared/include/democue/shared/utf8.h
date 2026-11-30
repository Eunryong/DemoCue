#pragma once

// UTF-8 and Unicode limits (RFC 3629) for the modules that walk UTF-8 text byte by byte.
namespace democue {

// A continuation byte is 10xxxxxx: its top two bits are kContinuationTag and it carries six bits.
inline constexpr char32_t kContinuationMask = 0xC0;
inline constexpr char32_t kContinuationTag = 0x80;
inline constexpr char32_t kContinuationPayload = 0x3F;
inline constexpr unsigned kContinuationShift = 6;

// UTF-16 surrogates are not scalar values, so UTF-8 must not encode them.
inline constexpr char32_t kSurrogateFirst = 0xD800;
inline constexpr char32_t kSurrogateLast = 0xDFFF;
inline constexpr char32_t kMaxCodePoint = 0x10FFFF;

}  // namespace democue
