//BEGIN_FILE HFT/Data/Series.hpp
#pragma once

#include "Timestamp.hpp"
#include "Json.hpp"
#include <string>
#include <cstdint>

namespace Data
{
	enum class FileType : uint8_t
	{
		Log = 0,
		Audit = 1,
		Fill = 2,
		Position = 3,
		MarketByPrice = 4,
		Trade = 5,
		Point = 6,
		Pair = 7,
		Candle = 8,
		Histogram = 9,
		Alert = 10,
		Factor = 11,
		Mean = 12,
		StdDev = 13,
		Markout = 14,
		Correl = 15,
	};

	enum class Frequency : int32_t
	{
		Tick = 0,
		MS = 1,
		MS10 = 10,
		MS100 = 100,
		Second = 1000,
		Minute = 60000,
	};
}

// Second and Minute are past magic_enum's range: the names listed, so JSON and ToString write "Second" and "Minute" as C# does
template <>
inline constexpr auto Tools::EnumEntries<Data::Frequency> = std::array<std::pair<Data::Frequency, std::string_view>, 6>{ {
	{ Data::Frequency::Tick, "Tick" }, { Data::Frequency::MS, "MS" }, { Data::Frequency::MS10, "MS10" },
	{ Data::Frequency::MS100, "MS100" }, { Data::Frequency::Second, "Second" }, { Data::Frequency::Minute, "Minute" } } };

namespace Data
{

	struct Point
	{
		Tools::Timestamp Timestamp;
		double Value;

		Point(Tools::Timestamp timestamp, double value) : Timestamp(timestamp), Value(value)
		{
		}

		Point() : Timestamp(), Value(0)   // zeros, as C#'s new Point()
		{
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Point;
			static constexpr auto value = glz::object(
				"Timestamp", &T::Timestamp,
				"Value", &T::Value
			);
		};
	};

	struct Pair
	{
		Tools::Timestamp Timestamp;
		double First;
		double Second;

		Pair(Tools::Timestamp timestamp, double first, double second) : Timestamp(timestamp), First(first), Second(second)
		{
		}

		Pair() : Timestamp(), First(0), Second(0)   // zeros, as C#'s new Pair()
		{
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Pair;
			static constexpr auto value = glz::object(
				"Timestamp", &T::Timestamp,
				"First", &T::First,
				"Second", &T::Second
			);
		};
	};

	enum class FillType : uint8_t
	{
		Maker = 0,
		Taker = 1,
		Auction = 2,
		Transfer = 3,   // no trade: the server moved a position between two books (see Spec.md "Position transfer")
	};
}