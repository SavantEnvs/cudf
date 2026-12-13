// Fuzz the libcudf regex compiler (strings/regex/regcomp.cpp + the Glushkov builder) through
// the public cudf::strings::regex_program::create API. Compilation is host-only; nothing here
// runs a GPU kernel. Byte 0 selects the regex_flags and capture_groups; the rest is the pattern.
#include <cudf/strings/regex/flags.hpp>
#include <cudf/strings/regex/regex_program.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>

using namespace cudf::strings;

// Precondition: the pattern is UTF-8. regcomp.cpp converts it with string_to_char32_vector, whose
// contract is "@param pattern Regular expression encoded with UTF-8."
// (cpp/src/strings/regex/regcomp.cpp:72), and libcudf strings are UTF-8 only
// (cpp/doxygen/unicode.md:3). This check keeps to that contract: every character is a lead byte
// followed by its full set of continuation bytes, using the same width rule as
// cudf::strings::detail::bytes_in_utf8_byte. Nothing else is filtered: any valid UTF-8 pattern,
// including ones that crash the parser, goes to regex_program::create.
static bool well_formed_utf8(uint8_t const* p, size_t n)
{
  size_t i = 0;
  while (i < n) {
    uint8_t const b = p[i];
    size_t const w  = 1 + ((b & 0xF0) == 0xF0) + ((b & 0xE0) == 0xE0) + ((b & 0xC0) == 0xC0) -
                     ((b & 0xC0) == 0x80);
    if (w == 0 || w > n - i) { return false; }
    for (size_t k = 1; k < w; ++k) {
      if ((p[i + k] & 0xC0) != 0x80) { return false; }
    }
    i += w;
  }
  return true;
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
  if (size < 1) { return -1; }
  uint32_t f = 0;
  if (data[0] & 1) f |= regex_flags::IGNORECASE;
  if (data[0] & 2) f |= regex_flags::MULTILINE;
  if (data[0] & 4) f |= regex_flags::DOTALL;
  if (data[0] & 8) f |= regex_flags::ASCII;
  if (data[0] & 16) f |= regex_flags::EXT_NEWLINE;
  auto const capture = (data[0] & 32) ? capture_groups::NON_CAPTURE : capture_groups::EXTRACT;
  if (!well_formed_utf8(data + 1, size - 1)) { return -1; }
  std::string_view pattern(reinterpret_cast<char const*>(data + 1), size - 1);
  try {
    auto prog = regex_program::create(pattern, static_cast<regex_flags>(f), capture);
    (void)prog->instructions_count();
    (void)prog->groups_count();
    (void)prog->get_literal_fast_path();
  } catch (std::exception const&) {
    // Invalid patterns throw cudf::logic_error.
  }
  return 0;
}
