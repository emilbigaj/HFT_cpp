#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <glaze/glaze.hpp>
#include <magic_enum.hpp>
#include "Tools.hpp"

namespace Tools
{
	// The message of the exception a JSON setter or converter threw on this thread. glaze reads and writes through noexcept
	// functions, where a throw would end the process; so they catch it, put its message here and stop the read or write with an
	// error code, and Json::Deserialize and Serialize throw it as a std::runtime_error the caller can catch, as C# throws.
	inline thread_local std::string JsonError;

	// Text as C# sees it (UTF-8 here, UTF-16 there); its white space helpers are in Tools.hpp.
	namespace Text
	{
		// Ordinal equality, or OrdinalIgnoreCase's for the ASCII letters (no other character folds to one)
		inline bool EqualsIgnoreCase(std::string_view a, std::string_view b)
		{
			if (a.size() != b.size())
				return false;
			for (size_t i = 0; i < a.size(); i++)
			{
				char x = a[i], y = b[i];
				if (x >= 'a' && x <= 'z') x = static_cast<char>(x - 32);
				if (y >= 'a' && y <= 'z') y = static_cast<char>(y - 32);
				if (x != y)
					return false;
			}
			return true;
		}

		// [+-]?[0-9]+ in the range of I, as C#'s integer parse reads it: nullopt for any other text; overflow is set when only
		// the range is wrong.
		template <std::integral I>
		std::optional<I> ParseInteger(std::string_view text, bool* overflow = nullptr)
		{
			bool negative = false;
			if (!text.empty() && (text[0] == '+' || text[0] == '-'))
			{
				negative = text[0] == '-';
				text.remove_prefix(1);
			}
			if (text.empty() || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
				return std::nullopt;
			uint64_t magnitude = 0;
			bool tooBig = false;
			for (char c : text)
			{
				uint64_t digit = static_cast<uint64_t>(c - '0');
				if (magnitude > (std::numeric_limits<uint64_t>::max() - digit) / 10)
					tooBig = true;
				else
					magnitude = magnitude * 10 + digit;
			}
			using U = std::make_unsigned_t<I>;
			// The largest magnitude each sign may have: a negative signed one reaches max + 1, a negative unsigned one only 0 ("-0")
			uint64_t limit = !negative ? static_cast<uint64_t>(std::numeric_limits<I>::max())
				: std::is_signed_v<I> ? static_cast<uint64_t>(std::numeric_limits<I>::max()) + 1 : 0;
			if (tooBig || magnitude > limit)
			{
				if (overflow)
					*overflow = true;
				return std::nullopt;
			}
			// Why through the unsigned type: negating the magnitude wraps to the two's complement value, -(max + 1) included
			U bits = static_cast<U>(magnitude);
			if (negative)
				bits = static_cast<U>(U{} - bits);
			return static_cast<I>(bits);
		}
	}

	// Every named value of an enum, smallest first. magic_enum's by default; specialize where its range (-128..127 unless
	// customized) misses values, as Data::Frequency's 1000 and 60000.
	template <typename E>
		requires std::is_enum_v<E>
	inline constexpr auto EnumEntries = magic_enum::enum_entries<E>();

	// True for an enum C# marks [Flags]: C# prints a combination as its names joined by ", ".
	template <typename E>
	inline constexpr bool IsFlagsEnum = false;

	// An enum's own JSON converter, as C#'s [JsonConverter] on an enum: specialize with static E Read(const std::string&), which
	// throws on bad text, and static std::string Write(E). Read only from a JSON string, written always as one.
	template <typename E>
	struct EnumJsonConverter;

	template <typename E>
	concept HasEnumJsonConverter = requires(const std::string& text, E value)
	{
		{ EnumJsonConverter<E>::Read(text) } -> std::same_as<E>;
		{ EnumJsonConverter<E>::Write(value) } -> std::convertible_to<std::string>;
	};

	namespace EnumDetail
	{
		template <typename E>
		using Unsigned = std::make_unsigned_t<std::underlying_type_t<E>>;

		template <typename E>
		constexpr uint64_t Bits(E value) { return static_cast<Unsigned<E>>(value); }

		template <typename E>
		constexpr E FromBits(uint64_t bits) { return static_cast<E>(static_cast<Unsigned<E>>(bits)); }

		template <typename E>
		std::optional<std::string_view> FindName(E value)
		{
			for (const auto& [entry, name] : EnumEntries<E>)
				if (entry == value)
					return name;
			return std::nullopt;
		}

		// The name, ordinal first, then OrdinalIgnoreCase's when ignoreCase
		template <typename E>
		std::optional<E> FindValue(std::string_view name, bool ignoreCase)
		{
			for (const auto& [entry, entryName] : EnumEntries<E>)
				if (entryName == name)
					return entry;
			if (ignoreCase)
				for (const auto& [entry, entryName] : EnumEntries<E>)
					if (Text::EqualsIgnoreCase(entryName, name))
						return entry;
			return std::nullopt;
		}

		// .NET's [Flags] text: names taken greedily from the largest value, written smallest first, joined by ", ". nullopt when
		// a bit has no name (then .NET prints the number); zero is the zero name or nothing.
		template <typename E>
		std::optional<std::string> FormatFlags(E value)
		{
			uint64_t remaining = Bits(value);
			constexpr auto& entries = EnumEntries<E>;
			if (remaining == 0)
			{
				for (const auto& [entry, name] : entries)
					if (Bits(entry) == 0)
						return std::string(name);
				return std::nullopt;
			}
			std::array<bool, entries.size()> used{};
			for (size_t i = entries.size(); i-- > 0;)
			{
				uint64_t bits = Bits(entries[i].first);
				if (bits != 0 && (remaining & bits) == bits)
				{
					remaining -= bits;
					used[i] = true;
				}
			}
			if (remaining != 0)
				return std::nullopt;
			std::string text;
			for (size_t i = 0; i < entries.size(); i++)
				if (used[i])
					text += (text.empty() ? "" : ", ") + std::string(entries[i].second);
			return text;
		}
	}

	// An enum as C#'s Enum.ToString() and string interpolation print it: its name; for a [Flags] enum the names of its bits
	// joined by ", "; else its number.
	template <typename E>
		requires std::is_enum_v<E>
	std::string EnumName(E value)
	{
		if (std::optional<std::string_view> name = EnumDetail::FindName(value))
			return std::string(*name);
		if constexpr (IsFlagsEnum<E>)
		{
			if (std::optional<std::string> text = EnumDetail::FormatFlags(value))
				return *text;
		}
		return std::to_string(static_cast<std::underlying_type_t<E>>(value) + 0);   // + 0: an int8_t/uint8_t prints as a number, not a char
	}

	// An enum in JSON as C#'s JsonStringEnumConverter writes it: the name, or the names for [Flags]; nullopt means the number.
	template <typename E>
		requires std::is_enum_v<E>
	std::optional<std::string> EnumJsonName(E value)
	{
		if (std::optional<std::string_view> name = EnumDetail::FindName(value))
			return std::string(*name);
		if constexpr (IsFlagsEnum<E>)
			return EnumDetail::FormatFlags(value);
		return std::nullopt;
	}

	// A JSON string read into an enum as C#'s JsonStringEnumConverter reads it: white space trimmed; an integer in the
	// underlying type's range ("3", " +1 "); or names, any case, joined by commas and OR'd ("buy", "Final, Actual"), one
	// trailing comma allowed. nullopt when C# throws.
	template <typename E>
		requires std::is_enum_v<E>
	std::optional<E> EnumFromJsonString(std::string_view text)
	{
		std::string_view trimmed = Text::Trim(text);
		if (!trimmed.empty() && (trimmed[0] == '+' || trimmed[0] == '-' || (trimmed[0] >= '0' && trimmed[0] <= '9')))
		{
			std::string_view digits = trimmed.substr(trimmed[0] == '+' || trimmed[0] == '-' ? 1 : 0);
			if (!digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
			{
				std::optional<std::underlying_type_t<E>> number = Text::ParseInteger<std::underlying_type_t<E>>(trimmed);
				if (!number)
					return std::nullopt;
				return static_cast<E>(*number);
			}
		}
		if (trimmed.empty())
			return std::nullopt;
		uint64_t bits = 0;
		std::string_view rest = trimmed;
		do
		{
			size_t comma = rest.find(',');
			std::string_view name = Text::Trim(rest.substr(0, comma));
			rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
			std::optional<E> value = EnumDetail::FindValue<E>(name, true);
			if (!value)
				return std::nullopt;
			bits |= EnumDetail::Bits(*value);
		} while (!rest.empty());
		return EnumDetail::FromBits<E>(bits);
	}

	// C#'s Enum.Parse<E>(text): white space trimmed; an integer in the underlying type's range, or names, case-sensitive,
	// joined by commas and OR'd, no trailing comma. Throws with C#'s message where C# throws.
	template <typename E>
		requires std::is_enum_v<E>
	E EnumParse(std::string_view text)
	{
		using Underlying = std::underlying_type_t<E>;
		std::string_view value = Text::Trim(text);
		if (value.empty())
			throw std::invalid_argument("Must specify valid information for parsing in the string. (Parameter 'value')");
		if (value[0] == '+' || value[0] == '-' || (value[0] >= '0' && value[0] <= '9'))
		{
			bool overflow = false;
			if (std::optional<Underlying> number = Text::ParseInteger<Underlying>(value, &overflow))
				return static_cast<E>(*number);
			if (overflow)
				throw std::out_of_range("Value was either too large or too small for " + GetTypeName<E>() + "'s underlying type.");
		}
		uint64_t bits = 0;
		std::string_view rest = value;
		while (!rest.empty())
		{
			size_t comma = rest.find(',');
			if (comma == rest.size() - 1)
				throw std::invalid_argument("Requested value '" + std::string(text) + "' was not found.");
			std::string_view name = Text::Trim(rest.substr(0, comma));
			rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
			std::optional<E> named = EnumDetail::FindValue<E>(name, false);
			if (!named)
				throw std::invalid_argument("Requested value '" + std::string(text) + "' was not found.");
			bits |= EnumDetail::Bits(*named);
		}
		return EnumDetail::FromBits<E>(bits);
	}

	// Text exactly as C#'s Tools.Json writes it (System.Text.Json with its custom converters).
	namespace JsonText
	{
		// C#'s DoubleJsonConverter writes value.ToString("0.#############################"): .NET rounds to
		// 15 significant digits (7 for float), then half-up on those digits to at most 29 decimals, and
		// never uses an exponent. A negative value that rounds to zero keeps its sign ("-0"). NaN and the
		// infinities are JSON strings. Returns the length written; 352 bytes always suffice. MaxDecimals is the
		// count of '#' after the point: 10 gives C#'s ToString("0.##########") (OptionSymbology's strike).
		template <std::floating_point F, int MaxDecimals = 29>
		inline size_t FormatNumber(char* out, F value)
		{
			if (std::isnan(value))
			{
				std::memcpy(out, "\"NaN\"", 5);
				return 5;
			}
			if (std::isinf(value))
			{
				if (value > 0)
				{
					std::memcpy(out, "\"Infinity\"", 10);
					return 10;
				}
				std::memcpy(out, "\"-Infinity\"", 11);
				return 11;
			}

			constexpr int precision = std::same_as<F, float> ? 7 : 15;
			constexpr int maxDecimals = MaxDecimals;

			// "d.dddde+XX": precision significant digits, correctly rounded (ties to even, as .NET).
			char scientific[48];
			const char* end = std::to_chars(scientific, scientific + sizeof(scientific), std::fabs(value), std::chars_format::scientific, precision - 1).ptr;
			char digits[precision];
			digits[0] = scientific[0];
			std::memcpy(digits + 1, scientific + 2, precision - 1);
			const char* e = scientific + precision + 1;
			int exponent = 0;
			std::from_chars(e + 2, end, exponent);
			if (e[1] == '-')
				exponent = -exponent;

			int scale = exponent + 1; // digits before the decimal point
			int count = precision;
			int position = scale + maxDecimals;
			if (position < count)
			{
				if (position >= 0 && digits[position] >= '5')
				{
					int i = position;
					while (i > 0 && digits[i - 1] == '9')
						i--;
					if (i > 0)
						digits[i - 1]++;
					else
					{
						scale++;
						digits[0] = '1';
						i = 1;
					}
					count = i;
				}
				else
					count = std::max(position, 0);
			}
			while (count > 0 && digits[count - 1] == '0')
				count--;
			if (count == 0)
				scale = 0;

			char* p = out;
			if (std::signbit(value))
				*p++ = '-';
			if (scale <= 0)
				*p++ = '0';
			for (int i = 0; i < scale; i++)
				*p++ = i < count ? digits[i] : '0';
			if (count > scale)
			{
				*p++ = '.';
				for (int i = scale; i < 0; i++)
					*p++ = '0';
				for (int i = std::max(scale, 0); i < count; i++)
					*p++ = digits[i];
			}
			return static_cast<size_t>(p - out);
		}

		// BMP code points (from U+0080) that .NET 10's UnsafeRelaxedJsonEscaping still escapes: C1
		// controls, U+00A0, and every code point its Unicode tables treat as unassigned, formatting
		// or separator. Generated from the encoder itself; every supplementary code point is escaped too.
		inline constexpr std::array<std::array<uint16_t, 2>, 343> EscapedRanges = {{
			{0x0080, 0x00A0}, {0x0378, 0x0379}, {0x0380, 0x0383}, {0x038B, 0x038B}, {0x038D, 0x038D}, {0x03A2, 0x03A2}, {0x0530, 0x0530}, {0x0557, 0x0558},
			{0x058B, 0x058C}, {0x0590, 0x0590}, {0x05C8, 0x05CF}, {0x05EB, 0x05EE}, {0x05F5, 0x05FF}, {0x070E, 0x070E}, {0x074B, 0x074C}, {0x07B2, 0x07BF},
			{0x07FB, 0x07FC}, {0x082E, 0x082F}, {0x083F, 0x083F}, {0x085C, 0x085D}, {0x085F, 0x085F}, {0x086B, 0x086F}, {0x088F, 0x088F}, {0x0892, 0x0896},
			{0x0984, 0x0984}, {0x098D, 0x098E}, {0x0991, 0x0992}, {0x09A9, 0x09A9}, {0x09B1, 0x09B1}, {0x09B3, 0x09B5}, {0x09BA, 0x09BB}, {0x09C5, 0x09C6},
			{0x09C9, 0x09CA}, {0x09CF, 0x09D6}, {0x09D8, 0x09DB}, {0x09DE, 0x09DE}, {0x09E4, 0x09E5}, {0x09FF, 0x0A00}, {0x0A04, 0x0A04}, {0x0A0B, 0x0A0E},
			{0x0A11, 0x0A12}, {0x0A29, 0x0A29}, {0x0A31, 0x0A31}, {0x0A34, 0x0A34}, {0x0A37, 0x0A37}, {0x0A3A, 0x0A3B}, {0x0A3D, 0x0A3D}, {0x0A43, 0x0A46},
			{0x0A49, 0x0A4A}, {0x0A4E, 0x0A50}, {0x0A52, 0x0A58}, {0x0A5D, 0x0A5D}, {0x0A5F, 0x0A65}, {0x0A77, 0x0A80}, {0x0A84, 0x0A84}, {0x0A8E, 0x0A8E},
			{0x0A92, 0x0A92}, {0x0AA9, 0x0AA9}, {0x0AB1, 0x0AB1}, {0x0AB4, 0x0AB4}, {0x0ABA, 0x0ABB}, {0x0AC6, 0x0AC6}, {0x0ACA, 0x0ACA}, {0x0ACE, 0x0ACF},
			{0x0AD1, 0x0ADF}, {0x0AE4, 0x0AE5}, {0x0AF2, 0x0AF8}, {0x0B00, 0x0B00}, {0x0B04, 0x0B04}, {0x0B0D, 0x0B0E}, {0x0B11, 0x0B12}, {0x0B29, 0x0B29},
			{0x0B31, 0x0B31}, {0x0B34, 0x0B34}, {0x0B3A, 0x0B3B}, {0x0B45, 0x0B46}, {0x0B49, 0x0B4A}, {0x0B4E, 0x0B54}, {0x0B58, 0x0B5B}, {0x0B5E, 0x0B5E},
			{0x0B64, 0x0B65}, {0x0B78, 0x0B81}, {0x0B84, 0x0B84}, {0x0B8B, 0x0B8D}, {0x0B91, 0x0B91}, {0x0B96, 0x0B98}, {0x0B9B, 0x0B9B}, {0x0B9D, 0x0B9D},
			{0x0BA0, 0x0BA2}, {0x0BA5, 0x0BA7}, {0x0BAB, 0x0BAD}, {0x0BBA, 0x0BBD}, {0x0BC3, 0x0BC5}, {0x0BC9, 0x0BC9}, {0x0BCE, 0x0BCF}, {0x0BD1, 0x0BD6},
			{0x0BD8, 0x0BE5}, {0x0BFB, 0x0BFF}, {0x0C0D, 0x0C0D}, {0x0C11, 0x0C11}, {0x0C29, 0x0C29}, {0x0C3A, 0x0C3B}, {0x0C45, 0x0C45}, {0x0C49, 0x0C49},
			{0x0C4E, 0x0C54}, {0x0C57, 0x0C57}, {0x0C5B, 0x0C5C}, {0x0C5E, 0x0C5F}, {0x0C64, 0x0C65}, {0x0C70, 0x0C76}, {0x0C8D, 0x0C8D}, {0x0C91, 0x0C91},
			{0x0CA9, 0x0CA9}, {0x0CB4, 0x0CB4}, {0x0CBA, 0x0CBB}, {0x0CC5, 0x0CC5}, {0x0CC9, 0x0CC9}, {0x0CCE, 0x0CD4}, {0x0CD7, 0x0CDC}, {0x0CDF, 0x0CDF},
			{0x0CE4, 0x0CE5}, {0x0CF0, 0x0CF0}, {0x0CF4, 0x0CFF}, {0x0D0D, 0x0D0D}, {0x0D11, 0x0D11}, {0x0D45, 0x0D45}, {0x0D49, 0x0D49}, {0x0D50, 0x0D53},
			{0x0D64, 0x0D65}, {0x0D80, 0x0D80}, {0x0D84, 0x0D84}, {0x0D97, 0x0D99}, {0x0DB2, 0x0DB2}, {0x0DBC, 0x0DBC}, {0x0DBE, 0x0DBF}, {0x0DC7, 0x0DC9},
			{0x0DCB, 0x0DCE}, {0x0DD5, 0x0DD5}, {0x0DD7, 0x0DD7}, {0x0DE0, 0x0DE5}, {0x0DF0, 0x0DF1}, {0x0DF5, 0x0E00}, {0x0E3B, 0x0E3E}, {0x0E5C, 0x0E80},
			{0x0E83, 0x0E83}, {0x0E85, 0x0E85}, {0x0E8B, 0x0E8B}, {0x0EA4, 0x0EA4}, {0x0EA6, 0x0EA6}, {0x0EBE, 0x0EBF}, {0x0EC5, 0x0EC5}, {0x0EC7, 0x0EC7},
			{0x0ECF, 0x0ECF}, {0x0EDA, 0x0EDB}, {0x0EE0, 0x0EFF}, {0x0F48, 0x0F48}, {0x0F6D, 0x0F70}, {0x0F98, 0x0F98}, {0x0FBD, 0x0FBD}, {0x0FCD, 0x0FCD},
			{0x0FDB, 0x0FFF}, {0x10C6, 0x10C6}, {0x10C8, 0x10CC}, {0x10CE, 0x10CF}, {0x1249, 0x1249}, {0x124E, 0x124F}, {0x1257, 0x1257}, {0x1259, 0x1259},
			{0x125E, 0x125F}, {0x1289, 0x1289}, {0x128E, 0x128F}, {0x12B1, 0x12B1}, {0x12B6, 0x12B7}, {0x12BF, 0x12BF}, {0x12C1, 0x12C1}, {0x12C6, 0x12C7},
			{0x12D7, 0x12D7}, {0x1311, 0x1311}, {0x1316, 0x1317}, {0x135B, 0x135C}, {0x137D, 0x137F}, {0x139A, 0x139F}, {0x13F6, 0x13F7}, {0x13FE, 0x13FF},
			{0x1680, 0x1680}, {0x169D, 0x169F}, {0x16F9, 0x16FF}, {0x1716, 0x171E}, {0x1737, 0x173F}, {0x1754, 0x175F}, {0x176D, 0x176D}, {0x1771, 0x1771},
			{0x1774, 0x177F}, {0x17DE, 0x17DF}, {0x17EA, 0x17EF}, {0x17FA, 0x17FF}, {0x181A, 0x181F}, {0x1879, 0x187F}, {0x18AB, 0x18AF}, {0x18F6, 0x18FF},
			{0x191F, 0x191F}, {0x192C, 0x192F}, {0x193C, 0x193F}, {0x1941, 0x1943}, {0x196E, 0x196F}, {0x1975, 0x197F}, {0x19AC, 0x19AF}, {0x19CA, 0x19CF},
			{0x19DB, 0x19DD}, {0x1A1C, 0x1A1D}, {0x1A5F, 0x1A5F}, {0x1A7D, 0x1A7E}, {0x1A8A, 0x1A8F}, {0x1A9A, 0x1A9F}, {0x1AAE, 0x1AAF}, {0x1ACF, 0x1AFF},
			{0x1B4D, 0x1B4D}, {0x1BF4, 0x1BFB}, {0x1C38, 0x1C3A}, {0x1C4A, 0x1C4C}, {0x1C8B, 0x1C8F}, {0x1CBB, 0x1CBC}, {0x1CC8, 0x1CCF}, {0x1CFB, 0x1CFF},
			{0x1F16, 0x1F17}, {0x1F1E, 0x1F1F}, {0x1F46, 0x1F47}, {0x1F4E, 0x1F4F}, {0x1F58, 0x1F58}, {0x1F5A, 0x1F5A}, {0x1F5C, 0x1F5C}, {0x1F5E, 0x1F5E},
			{0x1F7E, 0x1F7F}, {0x1FB5, 0x1FB5}, {0x1FC5, 0x1FC5}, {0x1FD4, 0x1FD5}, {0x1FDC, 0x1FDC}, {0x1FF0, 0x1FF1}, {0x1FF5, 0x1FF5}, {0x1FFF, 0x200A},
			{0x2028, 0x2029}, {0x202F, 0x202F}, {0x205F, 0x205F}, {0x2065, 0x2065}, {0x2072, 0x2073}, {0x208F, 0x208F}, {0x209D, 0x209F}, {0x20C1, 0x20CF},
			{0x20F1, 0x20FF}, {0x218C, 0x218F}, {0x242A, 0x243F}, {0x244B, 0x245F}, {0x2B74, 0x2B75}, {0x2B96, 0x2B96}, {0x2CF4, 0x2CF8}, {0x2D26, 0x2D26},
			{0x2D28, 0x2D2C}, {0x2D2E, 0x2D2F}, {0x2D68, 0x2D6E}, {0x2D71, 0x2D7E}, {0x2D97, 0x2D9F}, {0x2DA7, 0x2DA7}, {0x2DAF, 0x2DAF}, {0x2DB7, 0x2DB7},
			{0x2DBF, 0x2DBF}, {0x2DC7, 0x2DC7}, {0x2DCF, 0x2DCF}, {0x2DD7, 0x2DD7}, {0x2DDF, 0x2DDF}, {0x2E5E, 0x2E7F}, {0x2E9A, 0x2E9A}, {0x2EF4, 0x2EFF},
			{0x2FD6, 0x2FEF}, {0x3000, 0x3000}, {0x3040, 0x3040}, {0x3097, 0x3098}, {0x3100, 0x3104}, {0x3130, 0x3130}, {0x318F, 0x318F}, {0x31E6, 0x31EE},
			{0x321F, 0x321F}, {0xA48D, 0xA48F}, {0xA4C7, 0xA4CF}, {0xA62C, 0xA63F}, {0xA6F8, 0xA6FF}, {0xA7CE, 0xA7CF}, {0xA7D2, 0xA7D2}, {0xA7D4, 0xA7D4},
			{0xA7DD, 0xA7F1}, {0xA82D, 0xA82F}, {0xA83A, 0xA83F}, {0xA878, 0xA87F}, {0xA8C6, 0xA8CD}, {0xA8DA, 0xA8DF}, {0xA954, 0xA95E}, {0xA97D, 0xA97F},
			{0xA9CE, 0xA9CE}, {0xA9DA, 0xA9DD}, {0xA9FF, 0xA9FF}, {0xAA37, 0xAA3F}, {0xAA4E, 0xAA4F}, {0xAA5A, 0xAA5B}, {0xAAC3, 0xAADA}, {0xAAF7, 0xAB00},
			{0xAB07, 0xAB08}, {0xAB0F, 0xAB10}, {0xAB17, 0xAB1F}, {0xAB27, 0xAB27}, {0xAB2F, 0xAB2F}, {0xAB6C, 0xAB6F}, {0xABEE, 0xABEF}, {0xABFA, 0xABFF},
			{0xD7A4, 0xD7AF}, {0xD7C7, 0xD7CA}, {0xD7FC, 0xD7FF}, {0xE000, 0xF8FF}, {0xFA6E, 0xFA6F}, {0xFADA, 0xFAFF}, {0xFB07, 0xFB12}, {0xFB18, 0xFB1C},
			{0xFB37, 0xFB37}, {0xFB3D, 0xFB3D}, {0xFB3F, 0xFB3F}, {0xFB42, 0xFB42}, {0xFB45, 0xFB45}, {0xFBC3, 0xFBD2}, {0xFD90, 0xFD91}, {0xFDC8, 0xFDCE},
			{0xFDD0, 0xFDEF}, {0xFE1A, 0xFE1F}, {0xFE53, 0xFE53}, {0xFE67, 0xFE67}, {0xFE6C, 0xFE6F}, {0xFE75, 0xFE75}, {0xFEFD, 0xFF00}, {0xFFBF, 0xFFC1},
			{0xFFC8, 0xFFC9}, {0xFFD0, 0xFFD1}, {0xFFD8, 0xFFD9}, {0xFFDD, 0xFFDF}, {0xFFE7, 0xFFE7}, {0xFFEF, 0xFFF8}, {0xFFFE, 0xFFFF},
		}};

		inline bool IsEscaped(uint32_t codePoint)
		{
			if (codePoint < 0x80)
				return codePoint < 0x20 || codePoint == '"' || codePoint == '\\' || codePoint == 0x7F;
			if (codePoint > 0xFFFF)
				return true;
			auto it = std::upper_bound(EscapedRanges.begin(), EscapedRanges.end(), codePoint,
				[](uint32_t value, const std::array<uint16_t, 2>& range) { return value < range[0]; });
			return it != EscapedRanges.begin() && codePoint <= (*(it - 1))[1];
		}

		inline char* WriteUnicodeEscape(char* p, uint32_t unit)
		{
			static constexpr char hex[] = "0123456789ABCDEF";
			*p++ = '\\';
			*p++ = 'u';
			*p++ = hex[(unit >> 12) & 0xF];
			*p++ = hex[(unit >> 8) & 0xF];
			*p++ = hex[(unit >> 4) & 0xF];
			*p++ = hex[unit & 0xF];
			return p;
		}

		// Length of the well-formed UTF-8 sequence at s (Unicode Table 3-7), or 0 with `length` set to
		// its maximal subpart, which C# decodes to a single U+FFFD.
		inline size_t DecodeUtf8(const unsigned char* s, size_t n, uint32_t& codePoint, size_t& length)
		{
			unsigned char b0 = s[0];
			size_t need;
			unsigned char lo = 0x80, hi = 0xBF;
			if (b0 >= 0xC2 && b0 <= 0xDF) { need = 1; codePoint = b0 & 0x1F; }
			else if (b0 >= 0xE0 && b0 <= 0xEF) { need = 2; codePoint = b0 & 0x0F; lo = b0 == 0xE0 ? 0xA0 : 0x80; hi = b0 == 0xED ? 0x9F : 0xBF; }
			else if (b0 >= 0xF0 && b0 <= 0xF4) { need = 3; codePoint = b0 & 0x07; lo = b0 == 0xF0 ? 0x90 : 0x80; hi = b0 == 0xF4 ? 0x8F : 0xBF; }
			else { length = 1; return 0; }

			length = 1;
			for (size_t i = 1; i <= need; i++)
			{
				if (i >= n || s[i] < lo || s[i] > hi)
					return 0;
				codePoint = (codePoint << 6) | (s[i] & 0x3F);
				lo = 0x80;
				hi = 0xBF;
				length = i + 1;
			}
			return length;
		}

		// Writes `text` as a quoted JSON string the way Utf8JsonWriter does with UnsafeRelaxedJsonEscaping.
		// Needs room for 2 + 12 * text.size() bytes at out. Invalid UTF-8 becomes U+FFFD, as C# decoding
		// the same bytes would produce.
		inline size_t WriteString(char* out, std::string_view text)
		{
			const auto* s = reinterpret_cast<const unsigned char*>(text.data());
			const size_t n = text.size();
			char* p = out;
			*p++ = '"';
			size_t i = 0;
			while (i < n)
			{
				unsigned char c = s[i];
				if (c >= 0x80)
				{
					uint32_t codePoint = 0;
					size_t length = 0;
					if (DecodeUtf8(s + i, n - i, codePoint, length) == 0)
					{
						std::memcpy(p, "\xEF\xBF\xBD", 3);
						p += 3;
					}
					else if (!IsEscaped(codePoint))
					{
						std::memcpy(p, s + i, length);
						p += length;
					}
					else if (codePoint > 0xFFFF)
					{
						p = WriteUnicodeEscape(p, 0xD800 + ((codePoint - 0x10000) >> 10));
						p = WriteUnicodeEscape(p, 0xDC00 + ((codePoint - 0x10000) & 0x3FF));
					}
					else
						p = WriteUnicodeEscape(p, codePoint);
					i += length;
					continue;
				}

				if (!IsEscaped(c))
					*p++ = static_cast<char>(c);
				else if (c == '"') { *p++ = '\\'; *p++ = '"'; }
				else if (c == '\\') { *p++ = '\\'; *p++ = '\\'; }
				else if (c == '\b') { *p++ = '\\'; *p++ = 'b'; }
				else if (c == '\t') { *p++ = '\\'; *p++ = 't'; }
				else if (c == '\n') { *p++ = '\\'; *p++ = 'n'; }
				else if (c == '\f') { *p++ = '\\'; *p++ = 'f'; }
				else if (c == '\r') { *p++ = '\\'; *p++ = 'r'; }
				else
					p = WriteUnicodeEscape(p, c);
				i++;
			}
			*p++ = '"';
			return static_cast<size_t>(p - out);
		}

		// Index of the first character at or after i that is neither JSON white space nor inside a // or /* */ comment.
		inline size_t SkipSpace(std::string_view json, size_t i)
		{
			while (i < json.size())
			{
				char c = json[i];
				if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
					i++;
				else if (c == '/' && i + 1 < json.size() && json[i + 1] == '/')
				{
					size_t end = json.find('\n', i + 2);
					i = end == std::string_view::npos ? json.size() : end + 1;
				}
				else if (c == '/' && i + 1 < json.size() && json[i + 1] == '*')
				{
					size_t end = json.find("*/", i + 2);
					i = end == std::string_view::npos ? json.size() : end + 2;
				}
				else
					break;
			}
			return i;
		}

		// C#'s double.Parse(text, NumberStyles.Float, CultureInfo.InvariantCulture) (float.Parse for float): ASCII white space
		// (0x09-0x0D, space) at either end, a sign, digits with at most one '.', an optional exponent; or "NaN" or "Infinity" in
		// any case, signed. Past the range it gives infinity or zero of the sign, as .NET Core 3.0 and later do; NaN is C#'s
		// double.NaN (Tools::NaN). nullopt where C# throws a FormatException.
		template <std::floating_point F>
		std::optional<F> ParseFloat(std::string_view text)
		{
			auto isWhite = [](char c) { return c == ' ' || (c >= 0x09 && c <= 0x0D); };
			while (!text.empty() && isWhite(text.front()))
				text.remove_prefix(1);
			while (!text.empty() && isWhite(text.back()))
				text.remove_suffix(1);
			bool negative = false;
			if (!text.empty() && (text[0] == '+' || text[0] == '-'))
			{
				negative = text[0] == '-';
				text.remove_prefix(1);
			}
			if (Text::EqualsIgnoreCase(text, "NaN"))
				return static_cast<F>(Tools::NaN);
			if (Text::EqualsIgnoreCase(text, "Infinity"))
				return negative ? -std::numeric_limits<F>::infinity() : std::numeric_limits<F>::infinity();

			auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
			size_t i = 0, digits = 0;
			int64_t magnitude = 0;   // the decimal exponent of the first significant digit, for a value out of range
			bool significant = false;
			int64_t integerDigits = 0, leadingFractionZeros = 0;
			for (; i < text.size() && isDigit(text[i]); i++, digits++)
			{
				if (significant || text[i] != '0')
				{
					significant = true;
					integerDigits++;
				}
			}
			if (i < text.size() && text[i] == '.')
			{
				for (i++; i < text.size() && isDigit(text[i]); i++, digits++)
				{
					if (!significant && text[i] == '0')
						leadingFractionZeros++;
					else
						significant = true;
				}
			}
			if (digits == 0)
				return std::nullopt;
			int64_t exponent = 0;
			if (i < text.size() && (text[i] == 'e' || text[i] == 'E'))
			{
				i++;
				bool negativeExponent = false;
				if (i < text.size() && (text[i] == '+' || text[i] == '-'))
					negativeExponent = text[i++] == '-';
				size_t exponentDigits = 0;
				for (; i < text.size() && isDigit(text[i]); i++, exponentDigits++)
					exponent = std::min<int64_t>(exponent * 10 + (text[i] - '0'), 1'000'000'000);
				if (exponentDigits == 0)
					return std::nullopt;
				if (negativeExponent)
					exponent = -exponent;
			}
			if (i != text.size())
				return std::nullopt;

			F value{};
			auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::general);
			if (error == std::errc::result_out_of_range)
			{
				magnitude = (integerDigits > 0 ? integerDigits - 1 : -(leadingFractionZeros + 1)) + exponent;
				value = magnitude >= 0 ? std::numeric_limits<F>::infinity() : F{};
			}
			else if (error != std::errc() || end != text.data() + text.size())
				return std::nullopt;
			return negative ? -value : value;
		}
	}

	// A member C# declares nullable (string?, object?): written only when it holds something, as
	// C#'s WhenWritingNull omits a null, and read in place. Empty string / std::monostate stand for null.
	template <class V>
	struct JsonOmitEmpty
	{
		V& Value;

		explicit operator bool() const
		{
			if constexpr (requires { Value.empty(); })
				return !Value.empty();
			else
				return !std::holds_alternative<std::monostate>(Value);
		}

		V& operator*() const
		{
			return Value;
		}
	};

	template <auto Member>
	inline constexpr auto OmitEmpty = [](auto&& self) { return JsonOmitEmpty<std::remove_reference_t<decltype(self.*Member)>>{self.*Member}; };

	// A getter for a write-only member that may throw. glaze's write ops are noexcept, so the exception would terminate; it
	// writes null in its place and leaves the message in JsonError, so Json::Serialize throws, as C#'s Serialize throws the
	// getter's exception.
	template <auto Getter>
	inline constexpr auto NullIfThrows = [](const auto& self)
	{
		decltype(std::invoke(Getter, self)) result{};
		try
		{
			result = std::invoke(Getter, self);
		}
		catch (const std::exception& exception)
		{
			if (JsonError.empty())
				JsonError = exception.what();
		}
		catch (...)
		{
			if (JsonError.empty())
				JsonError = "unknown exception";
		}
		return result;
	};

	// A type read and written as text by its own setter and getter, as a C# JsonConverter reads and writes it: what glz::custom
	// does, except that a setter or getter that throws stops the read or write with an error (its message in JsonError) instead
	// of ending the process. As a type's whole glaze value: static constexpr auto value = Tools::JsonCustom<&T::Set, &T::ToString>.
	template <typename T, auto Set, auto Get>
	struct JsonTextValue
	{
		T& Value;
	};

	template <auto Set, auto Get>
	inline constexpr auto JsonCustom = [](auto&& self) { return JsonTextValue<std::remove_reference_t<decltype(self)>, Set, Get>{ self }; };

	// C#'s PropertyNameCaseInsensitive: a key that names one of T's members in another case ("tickruletype"), or with escapes,
	// is rewritten to the member's own name before glaze reads, walking the text along T's members as glaze will; an exact
	// match wins over another case. Everything else is copied as it is. On text it cannot follow it gives up, and glaze reads
	// the original text and reports the error.
	namespace JsonKeys
	{
		struct Cursor
		{
			std::string_view In;
			size_t I = 0;
			std::string Out;
			bool Failed = false;

			char Peek() const { return I < In.size() ? In[I] : '\0'; }
		};

		inline void CopySpace(Cursor& c)
		{
			size_t end = JsonText::SkipSpace(c.In, c.I);
			c.Out.append(c.In.substr(c.I, end - c.I));
			c.I = end;
		}

		// One past the closing quote of the string starting at i, or npos
		inline size_t StringEnd(std::string_view in, size_t i)
		{
			for (i++; i < in.size(); i++)
			{
				if (in[i] == '\\')
					i++;
				else if (in[i] == '"')
					return i + 1;
			}
			return std::string_view::npos;
		}

		// Copies one value, of any shape, as it is
		inline void CopyValue(Cursor& c)
		{
			size_t i = c.I;
			char first = c.Peek();
			if (first == '"')
				i = StringEnd(c.In, i);
			else if (first == '{' || first == '[')
			{
				int depth = 0;
				while (i < c.In.size())
				{
					char ch = c.In[i];
					if (ch == '"')
					{
						i = StringEnd(c.In, i);
						continue;
					}
					if (ch == '/' && i + 1 < c.In.size() && (c.In[i + 1] == '/' || c.In[i + 1] == '*'))
					{
						i = JsonText::SkipSpace(c.In, i);
						continue;
					}
					i++;
					if (ch == '{' || ch == '[')
						depth++;
					else if ((ch == '}' || ch == ']') && --depth == 0)
						break;
				}
				if (depth != 0)
					i = std::string_view::npos;
			}
			else
				while (i < c.In.size() && std::string_view(",}] \t\r\n/").find(c.In[i]) == std::string_view::npos)
					i++;
			if (i == std::string_view::npos || i == c.I)
			{
				c.Failed = true;
				return;
			}
			c.Out.append(c.In.substr(c.I, i - c.I));
			c.I = i;
		}

		// A key's text as C# compares it: its escapes decoded
		inline std::string Unescape(std::string_view raw)
		{
			if (raw.find('\\') == std::string_view::npos)
				return std::string(raw);
			auto hex = [&](size_t at) -> int32_t
			{
				uint32_t unit = 0;
				if (at + 4 > raw.size() || std::from_chars(raw.data() + at, raw.data() + at + 4, unit, 16).ptr != raw.data() + at + 4)
					return -1;
				return static_cast<int32_t>(unit);
			};
			auto appendUtf8 = [](std::string& out, uint32_t cp)
			{
				if (cp < 0x80) out.push_back(static_cast<char>(cp));
				else if (cp < 0x800) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
				else if (cp < 0x10000) { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
				else { out.push_back(static_cast<char>(0xF0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
			};
			std::string out;
			for (size_t i = 0; i < raw.size(); i++)
			{
				if (raw[i] != '\\' || i + 1 >= raw.size())
				{
					out.push_back(raw[i]);
					continue;
				}
				char e = raw[++i];
				switch (e)
				{
				case 'b': out.push_back('\b'); break;
				case 'f': out.push_back('\f'); break;
				case 'n': out.push_back('\n'); break;
				case 'r': out.push_back('\r'); break;
				case 't': out.push_back('\t'); break;
				case 'u':
				{
					int32_t unit = hex(i + 1);
					if (unit < 0)
					{
						out.push_back(e);
						break;
					}
					i += 4;
					uint32_t cp = static_cast<uint32_t>(unit);
					if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < raw.size() + 1 && raw.substr(i + 1, 2) == "\\u")
					{
						int32_t low = hex(i + 3);
						if (low >= 0xDC00 && low <= 0xDFFF)
						{
							cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<uint32_t>(low) - 0xDC00);
							i += 6;
						}
					}
					appendUtf8(out, cp);
					break;
				}
				default: out.push_back(e); break;
				}
			}
			return out;
		}

		template <typename T>
		void Value(Cursor& c);

		template <typename T, size_t I>
		using MemberType = std::remove_cvref_t<typename glz::detail::glaze_tuple_element<I, glz::reflection_count<T>, T>::type>;

		template <typename T, size_t... I>
		void MemberValue(Cursor& c, size_t index, std::index_sequence<I...>)
		{
			(void)((index == I ? (Value<MemberType<T, I>>(c), true) : false) || ...);
		}

		template <typename T>
		void Object(Cursor& c)
		{
			constexpr size_t N = glz::reflection_count<T>;
			static constexpr std::array<std::string_view, N> keys = []<size_t... I>(std::index_sequence<I...>)
			{
				return std::array<std::string_view, N>{ std::string_view(glz::detail::key_name_v<I, T>)... };
			}(std::make_index_sequence<N>{});

			c.Out.push_back('{');
			c.I++;
			CopySpace(c);
			if (c.Peek() == '}')
			{
				c.Out.push_back('}');
				c.I++;
				return;
			}
			while (!c.Failed)
			{
				size_t keyEnd = c.Peek() == '"' ? StringEnd(c.In, c.I) : std::string_view::npos;
				if (keyEnd == std::string_view::npos)
				{
					c.Failed = true;
					return;
				}
				std::string key = Unescape(c.In.substr(c.I + 1, keyEnd - c.I - 2));
				size_t match = N;
				for (size_t k = 0; k < N && match == N; k++)
					if (keys[k] == key)
						match = k;
				for (size_t k = 0; k < N && match == N; k++)
					if (Text::EqualsIgnoreCase(keys[k], key))
						match = k;
				if (match < N)
				{
					c.Out.push_back('"');
					c.Out.append(keys[match]);
					c.Out.push_back('"');
				}
				else
					c.Out.append(c.In.substr(c.I, keyEnd - c.I));
				c.I = keyEnd;
				CopySpace(c);
				if (c.Peek() != ':')
				{
					c.Failed = true;
					return;
				}
				c.Out.push_back(':');
				c.I++;
				CopySpace(c);
				if (match < N)
					MemberValue<T>(c, match, std::make_index_sequence<N>{});
				else
					CopyValue(c);
				CopySpace(c);
				if (c.Peek() == ',')
				{
					c.Out.push_back(',');
					c.I++;
					CopySpace(c);
				}
				else if (c.Peek() == '}')
				{
					c.Out.push_back('}');
					c.I++;
					return;
				}
				else
					c.Failed = true;
			}
		}

		// A container's elements, or a map's values (its keys are data, not names: C# matches them as written)
		template <typename Element, bool Map>
		void Elements(Cursor& c)
		{
			char close = Map ? '}' : ']';
			c.Out.push_back(c.Peek());
			c.I++;
			CopySpace(c);
			if (c.Peek() == close)
			{
				c.Out.push_back(close);
				c.I++;
				return;
			}
			while (!c.Failed)
			{
				if constexpr (Map)
				{
					CopyValue(c);
					CopySpace(c);
					if (c.Peek() != ':')
					{
						c.Failed = true;
						return;
					}
					c.Out.push_back(':');
					c.I++;
					CopySpace(c);
				}
				Value<Element>(c);
				CopySpace(c);
				if (c.Peek() == ',')
				{
					c.Out.push_back(',');
					c.I++;
					CopySpace(c);
				}
				else if (c.Peek() == close)
				{
					c.Out.push_back(close);
					c.I++;
					return;
				}
				else
					c.Failed = true;
			}
		}

		template <typename T>
		struct OmitEmptyValue
		{
			using Type = void;
		};

		template <typename V>
		struct OmitEmptyValue<JsonOmitEmpty<V>>
		{
			using Type = V;
		};

		template <typename T>
		void Value(Cursor& c)
		{
			if (c.Failed)
				return;
			char first = c.Peek();
			if constexpr (!std::is_void_v<typename OmitEmptyValue<T>::Type>)
				Value<std::remove_cv_t<typename OmitEmptyValue<T>::Type>>(c);
			else if constexpr (glz::detail::str_t<T> || std::is_arithmetic_v<T> || std::is_enum_v<T>)
				CopyValue(c);
			else if constexpr (glz::detail::glaze_object_t<T> || glz::detail::reflectable<T>)
			{
				if (first == '{')
					Object<T>(c);
				else
					CopyValue(c);
			}
			else if constexpr (glz::detail::glaze_value_t<T>)
				Value<std::remove_cvref_t<decltype(glz::detail::get_member(std::declval<T&>(), glz::meta_wrapper_v<T>))>>(c);
			else if constexpr (glz::detail::readable_map_t<T>)
			{
				if (first == '{')
					Elements<typename T::mapped_type, true>(c);
				else
					CopyValue(c);
			}
			else if constexpr (glz::detail::nullable_t<T> && requires { typename T::element_type; })
			{
				if (first == 'n')
					CopyValue(c);
				else
					Value<std::remove_cv_t<typename T::element_type>>(c);
			}
			else if constexpr (glz::detail::nullable_t<T> && requires { typename T::value_type; })
			{
				if (first == 'n')
					CopyValue(c);
				else
					Value<std::remove_cv_t<typename T::value_type>>(c);
			}
			else if constexpr (glz::detail::readable_array_t<T>)
			{
				if (first == '[')
					Elements<std::remove_cvref_t<std::ranges::range_value_t<T>>, false>(c);
				else
					CopyValue(c);
			}
			else
				CopyValue(c);
		}

		// The text with T's keys in their own case, or the text as it is when it cannot follow it
		template <typename T>
		std::string Normalize(std::string text)
		{
			Cursor c;
			c.In = text;
			c.Out.reserve(text.size());
			CopySpace(c);
			Value<T>(c);
			if (c.Failed)
				return text;
			c.Out.append(c.In.substr(c.I));
			return c.Out;
		}
	}
}

namespace glz
{
	// Every enum is read and written as C#'s JsonStringEnumConverter does (Generator/Program.cs UseStringEnumConverter = true),
	// or through its own Tools::EnumJsonConverter, by from_json and to_json below; the enumerate keeps glaze's enum concept.
	template <class T> requires std::is_enum_v<T>
	struct meta<T>
	{
		static constexpr bool custom_read = true;
		static constexpr bool custom_write = true;
		static constexpr auto value = []<std::size_t... Is>(std::index_sequence<Is...>)
		{
			return glz::enumerate(magic_enum::enum_values<T>()[Is]...);
		}(std::make_index_sequence<magic_enum::enum_count<T>()>());
	};

	// Read and written as a plain double: the double reader and writer below handle NaN.
	template <>
	struct meta<Tools::Nanouble>
	{
		static constexpr auto value = &Tools::Nanouble::value;
	};

	namespace detail
	{
		template <std::floating_point F>
		struct floating_point_to_json
		{
			template <auto Opts, class B>
			static void op(auto&& value, is_context auto&&, B&& b, auto&& ix) noexcept
			{
				char text[352];
				const size_t n = Tools::JsonText::FormatNumber<F>(text, value);
				if constexpr (resizable<B>)
				{
					if (ix + n > b.size())
						b.resize((std::max)(b.size() * 2, ix + n));
				}
				std::memcpy(data_ptr(b) + ix, text, n);
				ix += n;
			}
		};

		// C#'s DoubleJsonConverter (FloatJsonConverter for float): a JSON number; or a string, which is 0 when empty or white
		// space and otherwise double.Parse's ("NaN", "Infinity", " 1.5 ", "+1e3", any case). Anything else, null included, is
		// an error, as C# throws "Unexpected token Null when parsing double".
		template <std::floating_point F>
		struct floating_point_from_json
		{
			template <auto Opts, class It>
			static void op(auto&& value, is_context auto&& ctx, It&& it, auto&& end) noexcept
			{
				if constexpr (!Opts.ws_handled)
				{
					GLZ_SKIP_WS;
				}

				if (*it == '"')
				{
					std::string text;
					read<json>::op<ws_handled<Opts>()>(text, ctx, it, end);
					if (bool(ctx.error)) [[unlikely]]
						return;
					if (Tools::Text::IsWhiteSpace(text))
					{
						value = F{};
						return;
					}
					std::optional<F> parsed = Tools::JsonText::ParseFloat<F>(text);
					if (!parsed) [[unlikely]]
					{
						Tools::JsonError = "The input string '" + text + "' was not in a correct format.";
						ctx.error = error_code::parse_number_failure;
						return;
					}
					value = *parsed;
				}
				else if (*it == '-' || (*it >= '0' && *it <= '9'))
				{
					// A JSON number, as Utf8JsonReader takes it: -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?
					auto start = it;
					auto digits = [&]
					{
						size_t n = 0;
						for (; *it >= '0' && *it <= '9'; ++it)
							n++;
						return n;
					};
					if (*it == '-')
						++it;
					bool valid = *it == '0' ? (++it, !(*it >= '0' && *it <= '9')) : digits() > 0;
					if (valid && *it == '.')
					{
						++it;
						valid = digits() > 0;
					}
					if (valid && (*it == 'e' || *it == 'E'))
					{
						++it;
						if (*it == '+' || *it == '-')
							++it;
						valid = digits() > 0;
					}
					std::optional<F> parsed = valid ? Tools::JsonText::ParseFloat<F>(std::string_view(&*start, static_cast<size_t>(it - start))) : std::nullopt;
					if (!parsed) [[unlikely]]
					{
						Tools::JsonError = "Invalid JSON number.";
						ctx.error = error_code::parse_number_failure;
						return;
					}
					value = *parsed;
				}
				else [[unlikely]]
				{
					// The C# reader's JsonTokenType at a value that is neither a number nor a string; anything else is not JSON.
					const char* token = *it == 'n' ? "Null" : *it == 't' ? "True" : *it == 'f' ? "False" : *it == '{' ? "StartObject" : *it == '[' ? "StartArray" : nullptr;
					if (token == nullptr)
						Tools::JsonError = std::string("'") + *it + "' is an invalid start of a value.";
					else
						Tools::JsonError = std::string("Unexpected token ") + token + " when parsing " + (std::same_as<F, float> ? "float." : "double.");
					ctx.error = error_code::parse_number_failure;
				}
			}
		};

		template <>
		struct to_json<double> : floating_point_to_json<double> {};
		template <>
		struct to_json<float> : floating_point_to_json<float> {};
		template <>
		struct from_json<double> : floating_point_from_json<double> {};
		template <>
		struct from_json<float> : floating_point_from_json<float> {};

		template <>
		struct to_json<std::string>
		{
			template <auto Opts, class B>
			static void op(auto&& value, is_context auto&&, B&& b, auto&& ix) noexcept
			{
				if constexpr (resizable<B>)
				{
					if (const size_t k = ix + 2 + 12 * value.size(); k > b.size())
						b.resize((std::max)(b.size() * 2, k));
				}
				ix += Tools::JsonText::WriteString(data_ptr(b) + ix, value);
			}
		};

		template <class V>
		struct to_json<Tools::JsonOmitEmpty<V>>
		{
			template <auto Opts>
			static void op(auto&& value, is_context auto&& ctx, auto&&... args) noexcept
			{
				write<json>::op<opt_false<Opts, &opts::write_unchecked>>(*value, ctx, args...);
			}
		};

		template <class V>
		struct from_json<Tools::JsonOmitEmpty<V>>
		{
			template <auto Opts>
			static void op(auto&& value, is_context auto&& ctx, auto&& it, auto&& end) noexcept
			{
				read<json>::op<Opts>(*value, ctx, it, end);
			}
		};

		template <class T, auto Set, auto Get>
		struct from_json<Tools::JsonTextValue<T, Set, Get>>
		{
			template <auto Opts>
			static void op(auto&& value, is_context auto&& ctx, auto&& it, auto&& end) noexcept
			{
				std::decay_t<std::tuple_element_t<0, typename inputs_as_tuple<decltype(Set)>::type>> input{};
				read<json>::op<Opts>(input, ctx, it, end);
				if (bool(ctx.error)) [[unlikely]]
					return;
				try
				{
					(value.Value.*Set)(input);
				}
				catch (const std::exception& exception)
				{
					Tools::JsonError = exception.what();
					ctx.error = error_code::syntax_error;
				}
				catch (...)
				{
					Tools::JsonError = "unknown exception";
					ctx.error = error_code::syntax_error;
				}
			}
		};

		template <class T, auto Set, auto Get>
		struct to_json<Tools::JsonTextValue<T, Set, Get>>
		{
			template <auto Opts, class... Args>
			static void op(auto&& value, is_context auto&& ctx, Args&&... args) noexcept
			{
				std::string text;
				try
				{
					text = (value.Value.*Get)();
				}
				catch (const std::exception& exception)
				{
					Tools::JsonError = exception.what();
					ctx.error = error_code::syntax_error;
					return;
				}
				catch (...)
				{
					Tools::JsonError = "unknown exception";
					ctx.error = error_code::syntax_error;
					return;
				}
				write<json>::op<Opts>(text, ctx, std::forward<Args>(args)...);
			}
		};

		// C#'s JsonStringEnumConverter (System.Text.Json 10) reading: a string as Tools::EnumFromJsonString takes it, or an
		// integer JSON number in the underlying type's range; anything else ("1.0", null, true) is an error. An enum with its own
		// EnumJsonConverter takes only a string, as C#'s converters call reader.GetString().
		template <class T>
			requires(std::is_enum_v<T> && custom_read<T>)
		struct from_json<T>
		{
			template <auto Opts>
			static void op(auto& value, is_context auto&& ctx, auto&& it, auto&& end) noexcept
			{
				if constexpr (!Opts.ws_handled)
				{
					GLZ_SKIP_WS;
				}
				auto fail = [&](std::string message)
				{
					Tools::JsonError = std::move(message);
					ctx.error = error_code::unexpected_enum;
				};
				const std::string notConverted = "The JSON value could not be converted to " + Tools::GetTypeName<T>() + ".";

				if (*it == '"')
				{
					std::string text;
					read<json>::op<ws_handled<Opts>()>(text, ctx, it, end);
					if (bool(ctx.error)) [[unlikely]]
						return;
					if constexpr (Tools::HasEnumJsonConverter<T>)
					{
						try
						{
							value = Tools::EnumJsonConverter<T>::Read(text);
						}
						catch (const std::exception& exception)
						{
							fail(exception.what());
						}
					}
					else if (std::optional<T> parsed = Tools::EnumFromJsonString<T>(text))
						value = *parsed;
					else
						fail(notConverted);
				}
				else if (!Tools::HasEnumJsonConverter<T> && (*it == '-' || (*it >= '0' && *it <= '9')))
				{
					auto start = it;
					if (*it == '-')
						++it;
					while (*it >= '0' && *it <= '9')
						++it;
					std::string_view number(&*start, static_cast<size_t>(it - start));
					std::string_view digits = number.substr(number[0] == '-' ? 1 : 0);
					if (digits.empty() || (digits.size() > 1 && digits[0] == '0'))
						return fail("Invalid JSON number.");
					if (*it == '.' || *it == 'e' || *it == 'E')
						return fail(notConverted);
					if (std::optional<std::underlying_type_t<T>> parsed = Tools::Text::ParseInteger<std::underlying_type_t<T>>(number))
						value = static_cast<T>(*parsed);
					else
						fail(notConverted);
				}
				else
					fail(notConverted);
			}
		};

		// C#'s JsonStringEnumConverter writing: the name, or for [Flags] the names joined by ", ", as a string; a value with no
		// such text as its number. An enum with its own EnumJsonConverter writes that converter's string.
		template <class T>
			requires(std::is_enum_v<T> && custom_write<T>)
		struct to_json<T>
		{
			template <auto Opts, class... Args>
			static void op(auto&& value, is_context auto&& ctx, Args&&... args) noexcept
			{
				if constexpr (Tools::HasEnumJsonConverter<T>)
					write<json>::op<Opts>(std::string(Tools::EnumJsonConverter<T>::Write(value)), ctx, std::forward<Args>(args)...);
				else if (std::optional<std::string> text = Tools::EnumJsonName(value))
					write<json>::op<Opts>(*text, ctx, std::forward<Args>(args)...);
				else
					write<json>::op<Opts>(static_cast<int64_t>(static_cast<std::underlying_type_t<T>>(value)), ctx, std::forward<Args>(args)...);
			}
		};
	}
}

namespace Tools
{
	class Json
	{
	public:
		// ---------------------------------------------------------------------
		// Serialization
		// ---------------------------------------------------------------------
		// Utf8JsonWriter's indented layout: 2 spaces, "key": value, one array element per line.
		template <typename T>
		static std::string Serialize(const T& obj)
		{
			static constexpr glz::opts writerOpts = glz::opts{
				.prettify = true,
				.indentation_width = 2,
			};

			std::string buffer;
			// The caller's JsonError is kept: a getter may serialize something itself in the middle of an outer write.
			std::string outerError = std::exchange(JsonError, std::string());
			glz::error_ctx ec = glz::write<writerOpts>(obj, buffer);
			std::string error = std::exchange(JsonError, std::move(outerError));

			// A getter that threw (NullIfThrows) leaves its message without failing glaze's write.
			if (ec || !error.empty())
			{
				throw std::runtime_error("Serialization failed" + (error.empty() ? std::string() : ": " + error));
			}

			return buffer;
		}

		template <typename T>
		static std::string SerializeToLine(const T& obj)
		{
			static constexpr glz::opts writerOpts = glz::opts{
				.prettify = false,
			};

			std::string buffer;
			// The caller's JsonError is kept: a getter may serialize something itself in the middle of an outer write.
			std::string outerError = std::exchange(JsonError, std::string());
			glz::error_ctx ec = glz::write<writerOpts>(obj, buffer);
			std::string error = std::exchange(JsonError, std::move(outerError));

			// A getter that threw (NullIfThrows) leaves its message without failing glaze's write.
			if (ec || !error.empty())
			{
				throw std::runtime_error("Serialization failed" + (error.empty() ? std::string() : ": " + error));
			}

			return buffer;
		}

		// ---------------------------------------------------------------------
		// Deserialization
		// ---------------------------------------------------------------------
		// Accepts // and /* */ comments and trailing commas, and keys in any case, as the C# reader does. A value its type cannot
		// take (a String8 of nine characters, a Timestamp "garbage", an unknown enum name, null for a double) throws a
		// std::runtime_error naming the problem, as C# throws.
		template <typename T>
		static T Deserialize(std::string_view jsonString)
		{
			T obj{};

			static constexpr glz::opts readerOpts = glz::opts{
				.comments = true,
				.error_on_unknown_keys = false,
			};

			std::string json = JsonKeys::Normalize<T>(RemoveTrailingCommas(jsonString));
			JsonError.clear();
			glz::error_ctx ec = glz::read<readerOpts>(obj, json);

			if (ec)
			{
				throw std::runtime_error("Deserialization failed: " + (JsonError.empty() ? std::string() : JsonError + " ") + glz::format_error(ec, json));
			}

			return obj;
		}

	private:
		// Drops a comma that follows a value and closes an object or array, as C#'s AllowTrailingCommas accepts; a comma with no
		// value before it ("[,]", "{,}", "[1,,]") stays, so the read fails as C#'s does.
		static std::string RemoveTrailingCommas(std::string_view json)
		{
			std::string result;
			result.reserve(json.size());
			char lastSignificant = '\0';   // the last character kept that is neither white space nor part of a comment
			size_t i = 0;
			while (i < json.size())
			{
				char c = json[i];
				if (c == '"')
				{
					size_t start = i++;
					while (i < json.size() && json[i] != '"')
						i += json[i] == '\\' ? 2 : 1;
					i = std::min(i + 1, json.size());
					result.append(json.substr(start, i - start));
					lastSignificant = '"';
				}
				else if (c == '/' && i + 1 < json.size() && (json[i + 1] == '/' || json[i + 1] == '*'))
				{
					size_t end = JsonText::SkipSpace(json, i);
					result.append(json.substr(i, end - i));
					i = end;
				}
				else
				{
					if (c == ',' && lastSignificant != '\0' && lastSignificant != '[' && lastSignificant != '{' && lastSignificant != ',' && lastSignificant != ':')
					{
						size_t next = JsonText::SkipSpace(json, i + 1);
						if (next < json.size() && (json[next] == '}' || json[next] == ']'))
						{
							i++;
							continue;
						}
					}
					result.push_back(c);
					if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
						lastSignificant = c;
					i++;
				}
			}
			return result;
		}
	};
}
