//BEGIN_FILE HFT/Tools/Tools.hpp
#pragma once

#include <cmath>
#include <csignal>
#include <future>
#include <iostream>
#include <span>
#include <string>
#include <type_traits>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <optional> // Required for std::optional in C++20
#include <algorithm>
#include <bit>
#include <concepts>
#include <cstdint>
#include <limits>

#include <typeinfo>
#include <cxxabi.h>
#include <cstdlib>
#include <unistd.h>

#define ALWAYS_INLINE __attribute__((always_inline)) inline
#define NEVER_INLINE __attribute__((noinline))
#define COLD __attribute__((cold))
#define NORETURN __attribute__((noreturn))

namespace Tools
{
    inline void Join(std::thread& thread, std::chrono::milliseconds timeout)
    {
        if (thread.joinable())
        {
            auto future = std::async(std::launch::async, [&thread]() { thread.join(); });
            if (future.wait_for(timeout) == std::future_status::timeout)
            {
                thread.detach();
            }
        }
    }

    inline static std::string Sanitize(const std::string& input)
	{
		std::string result = input;
		for (char& c : result)
		{
			if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')
				continue;
			c = '_';
		}
		return result;
	}



    inline std::string GetTypeName(const std::type_info& info)
    {
        int status = -1;
        const char* mangledName = info.name();

        char* demangled = abi::__cxa_demangle(mangledName, nullptr, nullptr, &status);

        if (status == 0 && demangled != nullptr)
        {
            std::string fullName(demangled);
            std::free(demangled);

            size_t lastScope = fullName.find_last_of("::");
            if (lastScope != std::string::npos)
            {
                return fullName.substr(lastScope + 1);
            }

            return fullName;
        }

        return std::string(mangledName);
    }

    template <typename T>
    std::string GetTypeName()
    {
        return GetTypeName(typeid(T));
    }


    // C#'s double.NaN: 0xFFF8000000000000, the negative quiet NaN (x86's default NaN), not std::numeric_limits' 0x7FF8000000000000.
    // Store this wherever C# stores double.NaN into a shared or wire field, so the bytes match.
    inline constexpr double NaN = std::bit_cast<double>(0xFFF8000000000000ULL);

    // C#'s plain (int)/(long)/(uint)... cast of a double or float: .NET saturates, so NaN gives 0, a value past the type's range its
    // nearest bound, and any other value truncates toward zero. A static_cast there is undefined behaviour (x86 gives INT_MIN).
    template <std::integral I, std::floating_point F>
    constexpr I SaturatingCast(F value)
    {
        if (value != value)
            return 0;
        if (value <= static_cast<F>(std::numeric_limits<I>::min()))
            return std::numeric_limits<I>::min();
        if (value >= static_cast<F>(std::numeric_limits<I>::max()))
            return std::numeric_limits<I>::max();
        return static_cast<I>(value);
    }

    struct Nanouble {
        double value;
        
        Nanouble() : value(0.0) {}
        Nanouble(double v) : value(v) {} // Allows transparent assignment
        
        operator double() const { return value; } // Allows transparent reading/math
        Nanouble& operator=(double v) { value = v; return *this; }
    };


	inline bool IsProcessAlive(int32_t pid)
	{
		// kill(0|-n, 0) targets a process GROUP and succeeds, so a pid <= 0 would read as alive and the dead-client sweep would never close it.
		if (pid <= 0)
			return false;
		if (kill(pid, 0) == 0)
			return true;
		return errno != ESRCH;
	}

	enum class Access
	{
		Read,
		Write
	};

	template<typename T>
	concept ByteEnum = std::is_enum_v<T> && sizeof(std::underlying_type_t<T>) == 1;

	template<typename T>
	concept IntEnum = std::is_enum_v<T> && sizeof(std::underlying_type_t<T>) == 4;

	template <typename T>
	concept PlainOldData = std::is_trivially_copyable_v<T> && 
						   std::is_standard_layout_v<T> &&
						   !std::is_pointer_v<std::decay_t<T>> &&
						   !requires(std::decay_t<T>& t) { []<typename E, std::size_t S>(std::span<E, S>&){}(t); } &&
						   !requires(std::decay_t<T>& t) { []<typename C, typename Tr>(std::basic_string_view<C, Tr>&){}(t); };

	ALWAYS_INLINE void Print(const std::string &message)
	{
		std::cout << message;
	}

	ALWAYS_INLINE void PrintLine(const std::string &message)
	{
		std::cout << message << std::endl;
	}

	// C#'s (int)(value + (value >= 0.0 ? 0.5 : -0.5)): saturating, so NaN gives 0
	ALWAYS_INLINE static int RoundToInt(double value)
	{
		return SaturatingCast<int>(value + (value >= 0.0 ? 0.5 : -0.5));
	}
	
	ALWAYS_INLINE static int FloorToInt(double value)
	{
		return SaturatingCast<int>(std::floor(value));
	}
	
	ALWAYS_INLINE static int CeilingToInt(double value)
	{
		return SaturatingCast<int>(std::ceil(value));
	}

	// C# Tools.GetNumberOfDecimalPlaces: until the fraction is exactly zero, no cap. It ends: each step doubles the fraction's lowest
	// set bit (x10 is x5 then x2, and a rounding only drops low bits), so after at most 1074 steps no fraction is left (1/4096 gives 12).
	ALWAYS_INLINE static int32_t GetNumberOfDecimalPlaces(double number)
	{
		number = std::abs(number);
		number -= std::trunc(number);
		int32_t decimalPlaces = 0;
		while (number > 0)
		{
			decimalPlaces++;
			number *= 10;
			number -= std::trunc(number);
		}
		return decimalPlaces;
	}

	// Whole file as one string, for the static-JSON configuration files (.coregroup, .ratelimit):
	// one document per file, never appended to, unlike the .risklimit line log. Throws if unreadable.
	ALWAYS_INLINE static std::string ReadAllText(const std::filesystem::path& filePath)
	{
		std::ifstream stream(filePath, std::ios::in | std::ios::binary);
		if (!stream.is_open())
			throw std::runtime_error("Tools::ReadAllText(" + filePath.string() + "), cannot open file");
		std::ostringstream buffer;
		buffer << stream.rdbuf();
		return buffer.str();
	}

	// C# Tools.ReadLastLine: null for a missing or empty file. Steps back over one final '\n', then to the '\n' before it, and reads
	// one line from there as StreamReader.ReadLine does: up to the first '\r' or '\n', a UTF-8 byte order mark at its start skipped.
	// So "A\n" gives "A", "A\n\n" gives "" and "\n" gives "": a blank or whitespace-only last line comes back as it is.
	ALWAYS_INLINE static std::optional<std::string> ReadLastLine(const std::string& filePath)
	{
		std::ifstream stream(filePath, std::ios::in | std::ios::binary | std::ios::ate);
		if (!stream.is_open())
			return std::nullopt;

		const std::streamoff length = stream.tellg();
		if (length <= 0)
			return std::nullopt;

		auto byteAt = [&stream](std::streamoff position) -> int
		{
			stream.seekg(position, std::ios::beg);
			return stream.get();
		};

		std::streamoff position = length - 1;
		if (byteAt(position) == '\n')
		{
			if (position == 0)
				return std::string();   // the file is just a newline
			position--;
		}

		// Back to the newline before the last line, a chunk at a time
		constexpr std::streamoff ChunkLength = 4096;
		char buffer[ChunkLength];
		std::streamoff end = position + 1;   // [start, end) still to scan
		std::streamoff lineStart = 0;
		while (end > 0)
		{
			std::streamoff start = std::max<std::streamoff>(0, end - ChunkLength);
			stream.seekg(start, std::ios::beg);
			stream.read(buffer, static_cast<std::streamsize>(end - start));
			std::streamoff i = end - start - 1;
			while (i >= 0 && buffer[i] != '\n')
				i--;
			if (i >= 0)
			{
				lineStart = start + i + 1;
				break;
			}
			end = start;
		}

		stream.clear();
		stream.seekg(lineStart, std::ios::beg);
		std::string line;
		char c;
		while (stream.get(c) && c != '\n' && c != '\r')
			line.push_back(c);
		if (line.starts_with("\xEF\xBB\xBF"))
			line.erase(0, 3);
		return line;
	}

	// Host (machine) name (C# Platform.Name). Linux-only; resolved once and cached.
	inline const std::string& MachineName()
	{
		static const std::string name = []
		{
			char buffer[256] = {};
			return gethostname(buffer, sizeof(buffer) - 1) == 0 ? std::string(buffer) : std::string("unknown");
		}();
		return name;
	}
}
//END_FILE HFT/Tools/Tools.hpp