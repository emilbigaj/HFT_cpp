//BEGIN_FILE HFT/Tools/Tools.hpp
#pragma once

#include <cmath>
#include <csignal>
#include <future>
#include <memory>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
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
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unistd.h>

#define ALWAYS_INLINE __attribute__((always_inline)) inline
#define NEVER_INLINE __attribute__((noinline))
#define COLD __attribute__((cold))
#define NORETURN __attribute__((noreturn))

namespace Tools
{
    // C#'s Thread.Join(timeout): waits at most timeout for the thread to end; true if it did. A thread still running is
    // left running, as in C#. The thread is handed to a detached helper that joins it, so nothing joins and detaches the
    // same std::thread at once, and a promise's future (unlike std::async's) never blocks in its destructor. Either way
    // the caller's std::thread is left empty, so its destructor is safe.
    inline bool Join(std::thread& thread, std::chrono::milliseconds timeout)
    {
        if (!thread.joinable())
            return true;
        std::shared_ptr<std::promise<void>> joined = std::make_shared<std::promise<void>>();
        std::future<void> future = joined->get_future();
        std::thread([owned = std::move(thread), joined]() mutable { owned.join(); joined->set_value(); }).detach();
        return future.wait_for(timeout) == std::future_status::ready;
    }

    // The UTF-8 character whose lead byte is at index, for a message (C# prints the char); a stray byte alone.
    inline std::string NonAsciiCharacterAt(const std::string& text, size_t index)
    {
        unsigned char lead = static_cast<unsigned char>(text[index]);
        size_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        return text.substr(index, std::min(length, text.size() - index));
    }

    // The name with every character but [A-Za-z0-9_-.] replaced by '_', as C#'s. Throws on a non-ASCII byte: C# replaces per
    // UTF-16 character and C++ per UTF-8 byte, so such a name would key different shared regions (C# P90, Spec.md "Names are ASCII").
    inline static std::string Sanitize(const std::string& input)
	{
		std::string result = input;
		for (char& c : result)
		{
			if (static_cast<unsigned char>(c) > 127)
				throw std::invalid_argument("Tools.Sanitize: '" + input + "' holds non-ASCII '" + NonAsciiCharacterAt(input, static_cast<size_t>(&c - result.data())) + "', must be ASCII; rename the server, client or strategy (Parameter 'input')");
			if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')
				continue;
			c = '_';
		}
		return result;
	}



    // C#'s Type.Name of a demangled C++ name: the name after the last "::" outside template arguments, and for a template
    // its argument count after a backtick ("Socket::SharedArray<Data::Point>" gives "SharedArray`1", "Data::Point" gives "Point").
    inline std::string TypeNameOf(const std::string& fullName)
    {
        // The last top-level segment: "Outer<int>::Inner" is Inner, as C#'s nested type's Name
        size_t segmentStart = 0;
        int32_t depth = 0;
        for (size_t i = 0; i < fullName.size(); ++i)
        {
            char c = fullName[i];
            if (c == '<' || c == '(' || c == '[')
                ++depth;
            else if (c == '>' || c == ')' || c == ']')
                --depth;
            else if (depth == 0 && c == ':' && i + 1 < fullName.size() && fullName[i + 1] == ':')
                segmentStart = ++i + 1;
        }
        std::string segment = fullName.substr(segmentStart);

        size_t templateStart = segment.find('<');
        if (templateStart == std::string::npos)
            return segment;
        int32_t argumentCount = 1;
        depth = 0;
        for (size_t i = templateStart; i < segment.size(); ++i)
        {
            char c = segment[i];
            if (c == '<' || c == '(' || c == '[')
                ++depth;
            else if (c == '>' || c == ')' || c == ']')
                --depth;
            else if (c == ',' && depth == 1)
                ++argumentCount;
        }
        return segment.substr(0, templateStart) + "`" + std::to_string(argumentCount);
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

            return TypeNameOf(fullName);
        }

        return std::string(mangledName);
    }

    template <typename T>
    std::string GetTypeName()
    {
        return GetTypeName(typeid(T));
    }

    // C#'s object.ToString() for a type that does not override it, i.e. Type.ToString(): the namespace and the name joined by '.'
    // ("Data::Quote" gives "Data.Quote"); a template's arguments are dropped for its arity, as GetTypeName.
    inline std::string GetFullTypeName(const std::type_info& info)
    {
        int status = -1;
        char* demangled = abi::__cxa_demangle(info.name(), nullptr, nullptr, &status);
        if (status != 0 || demangled == nullptr)
            return std::string(info.name());
        std::string fullName(demangled);
        std::free(demangled);

        // The namespace: everything before the last top-level "::"
        size_t namespaceEnd = std::string::npos;
        int32_t depth = 0;
        for (size_t i = 0; i + 1 < fullName.size(); ++i)
        {
            char c = fullName[i];
            if (c == '<' || c == '(' || c == '[')
                ++depth;
            else if (c == '>' || c == ')' || c == ']')
                --depth;
            else if (depth == 0 && c == ':' && fullName[i + 1] == ':')
                namespaceEnd = i;
        }
        std::string prefix;
        if (namespaceEnd != std::string::npos)
        {
            prefix = fullName.substr(0, namespaceEnd);
            for (size_t position = prefix.find("::"); position != std::string::npos; position = prefix.find("::", position + 1))
                prefix.replace(position, 2, ".");
            prefix += ".";
        }
        return prefix + TypeNameOf(fullName);
    }

    template <typename T>
    std::string GetFullTypeName()
    {
        return GetFullTypeName(typeid(T));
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
		// 0 and below are not process ids: kill(0|-1, 0) targets a process group and would read as alive, so a client that never set its pid would never be closed (see Spec.md).
		if (pid <= 0)
			return false;
		// Why: a process is alive to itself: a phone's Mirror and GUI share one process, and Android is neither Windows nor Linux below
		if (pid == getpid())
			return true;
		if (kill(pid, 0) == 0)
			return true;
		return errno != ESRCH;
	}

	enum class Access : uint8_t
	{
		Read,
		Write
	};

	template<typename T>
	concept ByteEnum = std::is_enum_v<T> && sizeof(std::underlying_type_t<T>) == 1;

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
	// A UTF-8 byte order mark at its start is dropped, as C#'s File.ReadAllText drops it.
	ALWAYS_INLINE static std::string ReadAllText(const std::filesystem::path& filePath)
	{
		std::ifstream stream(filePath, std::ios::in | std::ios::binary);
		if (!stream.is_open())
			throw std::runtime_error("Tools::ReadAllText(" + filePath.string() + "), cannot open file");
		std::ostringstream buffer;
		buffer << stream.rdbuf();
		std::string text = buffer.str();
		if (text.starts_with("\xEF\xBB\xBF"))
			text.erase(0, 3);
		return text;
	}

	// C# Tools.NextPowerOfTwo(int): the smallest power of two at or above value; 1 for any value up to 1, and 0x40000000
	// for anything above it (so 0x7FFFFFFF gives 0x40000000), never a negative int.
	ALWAYS_INLINE static int32_t NextPowerOfTwo(int32_t value)
	{
		if (value <= 1)
			return 1;

		uint32_t u = static_cast<uint32_t>(value);
		int32_t lzc = std::countl_zero(u);
		uint32_t floor = 1u << (31 - lzc);
		if (floor == u)
			return static_cast<int32_t>(floor);

		uint32_t next = floor << 1;
		return next > 0x40000000u ? 0x40000000 : static_cast<int32_t>(next);
	}

	// The message of the exception .NET's FileStream throws when it cannot open path (errno error): UnauthorizedAccessException's
	// for a denied access, DirectoryNotFoundException's for a missing folder, otherwise IOException's "<error> : '<path>'".
	inline std::string GetOpenFailureMessage(const std::string& path, int error)
	{
		if (error == EACCES || error == EBADF || error == EPERM)
			return "Access to the path '" + path + "' is denied.";
		if (error == ENOENT)
			return "Could not find a part of the path '" + path + "'.";
		return std::string(std::strerror(error)) + " : '" + path + "'";
	}

	// C# Tools.ReadLastLine: null for a missing (File.Exists false: no such file, or a folder) or empty file; an existing file
	// that cannot be opened throws, as C#'s FileStream does. Steps back over one final '\n', then to the '\n' before it, and reads
	// one line from there as StreamReader.ReadLine does: up to the first '\r' or '\n', a UTF-8 byte order mark at its start skipped.
	// So "A\n" gives "A", "A\n\n" gives "" and "\n" gives "": a blank or whitespace-only last line comes back as it is.
	ALWAYS_INLINE static std::optional<std::string> ReadLastLine(const std::string& filePath)
	{
		std::error_code existsError;
		if (!std::filesystem::exists(filePath, existsError) || std::filesystem::is_directory(filePath, existsError))
			return std::nullopt;

		std::ifstream stream(filePath, std::ios::in | std::ios::binary | std::ios::ate);
		const int openError = errno;
		if (!stream.is_open())
			throw std::runtime_error(GetOpenFailureMessage(filePath, openError));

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

	// Text as C# sees it (UTF-8 here, UTF-16 there): the white space helpers, here so Application.hpp can use them without
	// Json.hpp; Json.hpp adds the rest of Text.
	namespace Text
	{
		// Length of the character C#'s char.IsWhiteSpace calls white space at s[i] (0x09-0x0D, space, U+0085, U+00A0, U+1680,
		// U+2000-U+200A, U+2028, U+2029, U+202F, U+205F, U+3000), or 0.
		inline size_t WhiteSpaceAt(std::string_view s, size_t i)
		{
			auto byte = [&](size_t k) { return i + k < s.size() ? static_cast<unsigned char>(s[i + k]) : 0u; };
			unsigned b0 = byte(0);
			if (b0 == ' ' || (b0 >= 0x09 && b0 <= 0x0D))
				return 1;
			if (b0 == 0xC2 && (byte(1) == 0x85 || byte(1) == 0xA0))
				return 2;
			if (b0 == 0xE1 && byte(1) == 0x9A && byte(2) == 0x80)
				return 3;
			if (b0 == 0xE2 && byte(1) == 0x80 && ((byte(2) >= 0x80 && byte(2) <= 0x8A) || byte(2) == 0xA8 || byte(2) == 0xA9 || byte(2) == 0xAF))
				return 3;
			if (b0 == 0xE2 && byte(1) == 0x81 && byte(2) == 0x9F)
				return 3;
			if (b0 == 0xE3 && byte(1) == 0x80 && byte(2) == 0x80)
				return 3;
			return 0;
		}

		// C#'s string.Trim(): white space off both ends
		inline std::string_view Trim(std::string_view s)
		{
			size_t start = 0;
			while (size_t n = WhiteSpaceAt(s, start))
				start += n;
			s.remove_prefix(start);
			while (!s.empty())
			{
				size_t n = 0;
				for (size_t k = 1; k <= 3 && k <= s.size() && n == 0; k++)
					if (WhiteSpaceAt(s, s.size() - k) == k)
						n = k;
				if (n == 0)
					break;
				s.remove_suffix(n);
			}
			return s;
		}

		// C#'s string.IsNullOrWhiteSpace
		inline bool IsWhiteSpace(std::string_view s)
		{
			return Trim(s).empty();
		}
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