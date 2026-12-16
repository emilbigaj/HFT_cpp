#pragma once

#include "Tools.hpp"
#include <algorithm>
#include <compare>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <glaze/glaze.hpp>
#include "Json.hpp"
#include <string>

namespace Tools
{
// High-performance fixed-size string wrapper for shared memory.
// Guaranteed to be trivially copyable and standard layout.
template <size_t N>
struct alignas(1) StringN
{
	uint8_t Chars[N];
	static constexpr size_t Capacity = N;



	// Default constructor: Zero-init
	StringN()
	{
		std::memset(Chars, 0, N);
	}

	// Construct from C++ string
	StringN(const std::string& s)
	{
		Set(s);
	}

	// Construct from C-string
	StringN(const char* s)
	{
		Set(s);
	}

	// C# FixedString.Set: a string longer than the capacity throws (ArgumentException) and leaves the content as it was;
	// one that fits is copied and the rest zeroed. A string of exactly N characters fills the buffer with no terminator.
	void Set(const std::string& s)
	{
		if (s.length() > N)
			throw std::invalid_argument("FixedString<" + std::to_string(N) + ">.Set can not fit " + s);

		std::memset(Chars, 0, N);
		std::memcpy(Chars, s.data(), s.length());
	}

	// A null pointer is C#'s null string: the content is zeroed.
	void Set(const char* s)
	{
		size_t len = s ? std::strlen(s) : 0;
		if (len > N)
			throw std::invalid_argument("FixedString<" + std::to_string(N) + ">.Set can not fit " + std::string(s));

		std::memset(Chars, 0, N);
		if (len > 0)
			std::memcpy(Chars, s, len);
	}

	// Conversion to std::string
	std::string ToString() const
	{
		// Find length up to N or first null
		size_t len = 0;
		while (len < N && Chars[len] != 0)
			len++;
		return std::string(reinterpret_cast<const char*>(Chars), len);
	}

	// Equality
	bool operator==(const StringN& other) const
	{
		return std::memcmp(Chars, other.Chars, N) == 0;
	}

	bool operator!=(const StringN& other) const
	{
		return !(*this == other);
	}

	// C#'s GetHashCode: FNV-1a over the bytes up to the first zero.
	int32_t GetHashCode() const
	{
		constexpr uint32_t Offset = 2166136261u;
		constexpr uint32_t Prime = 16777619u;
		uint32_t h = Offset;
		for (size_t i = 0; i < N && Chars[i] != 0; i++)
		{
			h ^= Chars[i];
			h *= Prime;
		}
		return static_cast<int32_t>(h);
	}

	// Ordering, and with it <, >, <= and >=. Fixed width and zero padded, so the bytes compare in
	// alphabetical order and a shorter string's padding sorts ahead of any character: "ES" before "ESZ".
	// C++ only (C# StringN has no ordering): CME's SecDef sorts its definitions by Exchange and Root with it.
	std::strong_ordering operator<=>(const StringN& other) const
	{
		return std::memcmp(Chars, other.Chars, N) <=> 0;
	}

	// Implicit string conversion for convenience
	operator std::string() const
	{
		return ToString();
	}


    struct glaze
    {
        using T = StringN<N>;
        using SetMethodPtr = void (T::*)(const std::string&);
        
        static constexpr auto value = Tools::JsonCustom<static_cast<SetMethodPtr>(&T::Set), &T::ToString>;
    };
};

static_assert(Tools::PlainOldData<StringN<4>>);

// Common Sizes matching C# definitions
using String4 = StringN<4>;
using String8 = StringN<8>;
using String16 = StringN<16>;
using String32 = StringN<32>;
using String64 = StringN<64>;
using String128 = StringN<128>;
using String256 = StringN<256>;
using String512 = StringN<512>;

static_assert(sizeof(String16) == 16 && sizeof(String128) == 128);
} // namespace Tools

template <size_t N>
struct std::hash<Tools::StringN<N>>
{
	size_t operator()(const Tools::StringN<N>& value) const noexcept
	{
		return static_cast<size_t>(static_cast<uint32_t>(value.GetHashCode()));
	}
};
