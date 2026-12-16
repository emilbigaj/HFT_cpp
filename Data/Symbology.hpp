#pragma once

#include <string>
#include <memory>
#include <stdexcept>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <tuple>
#include <vector>

#include "Json.hpp"
#include "Timestamp.hpp"

namespace Data
{

// What an instrument is. A wire value in every instrument header: never renumber (see Spec.md "Instrument types").
enum class InstrumentType : uint8_t
{
    Instrument = 50,
    Future = 51,
    Option = 52,
    Swap = 53,       // kept free for interest-rate swaps
    Stock = 54,      // ETFs included
    Spread = 55,
    Forex = 56,      // a currency pair, fiat or crypto spot
    Index = 57,      // not tradable: an option's underlying, a final-settlement reference
    Perpetual = 58,  // a swap with no expiry and a funding schedule (crypto perpetuals)
};

// A put or a call; CME's tag 201 numbers.
enum class OptionType : uint8_t
{
    Put = 0,
    Call = 1,
};

// The period a contract covers, as the exchange lists it. A name's contract part writes it ("2027-01", "2027-01w3", "2027-01-20",
// "2027-Q1"), so a monthly, a weekly, a daily and a quarterly of one root never share a name. A wire value: never renumber.
enum class PeriodType : uint8_t
{
    Month = 0,
    Day = 1,       // a daily or weekly future named by its day (CME tag 200 yyyyMMdd), an OPRA option by its expiry
    Week = 2,      // a weekly option named by its week (CME tag 200 yyyyMMwN)
    Quarter = 3,   // a quarter delivered over (power, gas); Month holds the quarter's first month
};

static bool IsStringNullOrWhiteSpace(const std::string& str)
{
	if (str.empty())
		return true;

	for (char c : str)
	{
		if (!std::isspace(static_cast<unsigned char>(c)))
			return false;
	}

	return true;
}

static std::string InstrumentTypeToString(InstrumentType type)
{
	return Tools::EnumName(type);
}

// C#'s Enum.Parse<InstrumentType>(text, ignoreCase: true) for a name.
static InstrumentType ParseInstrumentType(const std::string& text)
{
	std::optional<InstrumentType> instrumentType = magic_enum::enum_cast<InstrumentType>(text, magic_enum::case_insensitive);
	if (!instrumentType)
		throw std::invalid_argument("Requested value '" + text + "' was not found.");
	return *instrumentType;
}

// C#'s int.Parse / short.Parse / byte.Parse of plain digits (invariant culture): throws on anything else.
template <typename TInteger>
static TInteger ParseDigits(std::string_view text, const char* what)
{
	TInteger value{};
	auto [end, errorCode] = std::from_chars(text.data(), text.data() + text.size(), value);
	if (text.empty() || errorCode != std::errc() || end != text.data() + text.size())
		throw std::invalid_argument(std::string(what) + ": '" + std::string(text) + "' is not a number");
	return value;
}

#pragma pack(push, 1)
// A contract's own period as the exchange names it (CME tag 200, MaturityMonthYear). Its text is a name's contract part and sorts in
// time order: "2026-12", "2026-12w1", "2026-12-10", "2027-Q1". Never the last trade date, which the exchange can move (see Spec.md
// "Names"). Where the exchange lists one instrument for a date, that is one contract, whatever cycle the date belongs to. 8 bytes.
// C# Data/Symbology.cs ContractPeriod; JSON is its name text ("2027-01"), as C#'s ContractPeriodJsonConverter writes it.
struct ContractPeriod
{
	Data::PeriodType PeriodType = Data::PeriodType::Month;   // @0
	int16_t Year = 0;                                       // @1
	uint8_t Month = 0;                                      // @3
	uint8_t Day = 0;                                        // @4
	uint8_t Week = 0;                                       // @5
	uint8_t _reserved[2] = {};                              // @6

	ContractPeriod() = default;
	ContractPeriod(Data::PeriodType periodType, int16_t year, uint8_t month, uint8_t day = 0, uint8_t week = 0)
		: PeriodType(periodType), Year(year), Month(month), Day(day), Week(week) {}

	bool IsEmpty() const { return Month == 0; }

	std::string ToString() const
	{
		switch (PeriodType)
		{
			case Data::PeriodType::Month:
				return std::format("{:04}-{:02}", Year, Month);
			case Data::PeriodType::Day:
				return std::format("{:04}-{:02}-{:02}", Year, Month, Day);
			case Data::PeriodType::Week:
				return std::format("{:04}-{:02}w{}", Year, Month, Week);
			case Data::PeriodType::Quarter:
				return std::format("{:04}-Q{}", Year, (Month - 1) / 3 + 1);
		}
		throw std::invalid_argument("ContractPeriod.ToString: period " + Tools::EnumName(PeriodType) + ", must be Month, Day, Week or Quarter");
	}

	// The period as a person reads it: "Jan27", "10Dec26", "Dec26w1", "Q1-27". Locale-free, as C#'s InvariantCulture.
	std::string ToShortString() const
	{
		static constexpr const char* s_months[] = { "", "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec", "" };
		if (Month < 1 || Month > 13)   // Why: C#'s GetAbbreviatedMonthName takes 1 to 13 (the 13th is empty) and throws otherwise
			throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'month')");
		std::string monthText = std::format("{}{:02}", s_months[Month], Year % 100);
		switch (PeriodType)
		{
			case Data::PeriodType::Day:
				return std::format("{:02}{}", Day, monthText);
			case Data::PeriodType::Week:
				return std::format("{}w{}", monthText, Week);
			case Data::PeriodType::Quarter:
				return std::format("Q{}-{:02}", (Month - 1) / 3 + 1, Year % 100);
			default:
				return monthText;
		}
	}

	// The contract part of a name: "yyyy-MM", "yyyy-MM-dd", "yyyy-MMwN" or "yyyy-QN". Throws on anything else.
	static ContractPeriod FromString(const std::string& text)
	{
		// Step 1: the year every form starts with
		std::string message = "ContractPeriod.FromString: '" + text + "', must be yyyy-MM, yyyy-MM-dd, yyyy-MMwN or yyyy-QN";
		if (text.length() < 7 || text[4] != '-')
			throw std::invalid_argument(message);
		int16_t year = ParseDigits<int16_t>(std::string_view(text).substr(0, 4), "ContractPeriod.FromString");

		// Step 2: a quarter, else a month and a day or a week, if any
		if (text.length() == 7 && text[5] == 'Q')
			return ContractPeriod(Data::PeriodType::Quarter, year, static_cast<uint8_t>((text[6] - '1') * 3 + 1));
		uint8_t month = ParseDigits<uint8_t>(std::string_view(text).substr(5, 2), "ContractPeriod.FromString");
		if (text.length() == 7)
			return ContractPeriod(Data::PeriodType::Month, year, month);
		if (text.length() == 10 && text[7] == '-')
			return ContractPeriod(Data::PeriodType::Day, year, month, ParseDigits<uint8_t>(std::string_view(text).substr(8, 2), "ContractPeriod.FromString"));
		if (text.length() == 9 && text[7] == 'w')
			return ContractPeriod(Data::PeriodType::Week, year, month, 0, static_cast<uint8_t>(text[8] - '0'));
		throw std::invalid_argument(message);
	}

	// The month a moment falls in, UTC, as a monthly contract period: 2026-12-09 is "2026-12".
	static ContractPeriod FromTimestamp(Tools::Timestamp timestamp)
	{
		std::chrono::year_month_day ymd{std::chrono::floor<std::chrono::days>(timestamp.ToChrono())};
		return ContractPeriod(Data::PeriodType::Month, static_cast<int16_t>(static_cast<int>(ymd.year())), static_cast<uint8_t>(static_cast<unsigned>(ymd.month())));
	}

	// Why the period last: a month and the quarter it starts both begin on the 1st; the shorter sorts first
	std::strong_ordering operator<=>(const ContractPeriod& other) const
	{
		return std::tuple(Year, Month, Day, Week, PeriodType) <=> std::tuple(other.Year, other.Month, other.Day, other.Week, other.PeriodType);
	}

	// C#'s record equality: the five fields, not the reserved bytes
	bool operator==(const ContractPeriod& other) const
	{
		return PeriodType == other.PeriodType && Year == other.Year && Month == other.Month && Day == other.Day && Week == other.Week;
	}

	void Set(const std::string& text) { *this = FromString(text); }

	struct glaze
	{
		using T = ContractPeriod;
		static constexpr auto value = Tools::JsonCustom<&T::Set, &T::ToString>;
	};
};
#pragma pack(pop)

static_assert(sizeof(ContractPeriod) == 8);
static_assert(offsetof(ContractPeriod, Year) == 1 && offsetof(ContractPeriod, Month) == 3 && offsetof(ContractPeriod, Day) == 4 && offsetof(ContractPeriod, Week) == 5);
static_assert(Tools::PlainOldData<ContractPeriod>);

// An instrument's name: "<type> <exchange> <ticker>", unique, and the file name of everything recorded about it. Built from the
// instrument's identity, never from a date the exchange can move, so a name never changes (see Spec.md "Names").
class Symbology
{
private:
	Data::InstrumentType _instrumentType;
	std::string _exchange;
	std::string _root;
	std::string _ticker;
	std::string _symbol;   // unique, used for lookups: "{Type} {Exchange} {Ticker}"
	std::string _product;  // not unique: "{Type} {Exchange} {Root}"

protected:
	std::string _shortSymbol; // not unique; default = ticker, overridden by the types that shorten it

	Symbology(Data::InstrumentType instrumentType, const std::string& exchange, const std::string& root, const std::string& ticker) : _instrumentType(instrumentType), _exchange(exchange), _root(root), _ticker(ticker), _symbol(InstrumentTypeToString(instrumentType) + " " + exchange + " " + ticker), _product(InstrumentTypeToString(instrumentType) + " " + exchange + " " + root), _shortSymbol(ticker)
	{
		if (IsStringNullOrWhiteSpace(exchange))
			throw std::invalid_argument("exchange is required (Parameter 'exchange')");

		if (IsStringNullOrWhiteSpace(root))
			throw std::invalid_argument("root is required (Parameter 'root')");

		if (IsStringNullOrWhiteSpace(ticker))
			throw std::invalid_argument("ticker is required (Parameter 'ticker')");
	}

public:
	virtual ~Symbology() = default;

	Data::InstrumentType InstrumentType() const
	{
		return _instrumentType;
	}

	std::string Exchange() const
	{
		return _exchange;
	}

	std::string Root() const
	{
		return _root;
	}

	std::string Ticker() const
	{
		return _ticker;
	}

	std::string Symbol() const
	{
		return _symbol;
	}

	std::string Product() const
	{
		return _product;
	}

	std::string ShortSymbol() const
	{
		return _shortSymbol;
	}

	// The symbology a name stands for; throws on a name no type would write.
	static std::unique_ptr<Symbology> FromString(const std::string& symbol);

	virtual std::string ToString() const
	{
		return _symbol;
	}

	// C# serializes these get-only properties; JSON never builds a Symbology, so they are write-only.
	struct glaze
	{
		using T = Symbology;
		static constexpr auto value = glz::object(
			"InstrumentType", glz::custom<glz::skip{}, &T::InstrumentType>,
			"Exchange", glz::custom<glz::skip{}, &T::Exchange>,
			"Root", glz::custom<glz::skip{}, &T::Root>,
			"Ticker", glz::custom<glz::skip{}, &T::Ticker>,
			"Symbol", glz::custom<glz::skip{}, &T::Symbol>,
			"Product", glz::custom<glz::skip{}, &T::Product>,
			"ShortSymbol", glz::custom<glz::skip{}, &T::ShortSymbol>
		);
	};
};

// A future: "Future XNYM CL 2027-01", a daily or weekly one with its day, "Future XCBT TLD 2026-12-10".
class FutureSymbology final : public Symbology
{
	Data::ContractPeriod _contract;

public:
	FutureSymbology(const std::string& exchange, const std::string& root, Data::ContractPeriod contract)
		: Symbology(Data::InstrumentType::Future, exchange, root, root + " " + contract.ToString()), _contract(contract)
	{
		_shortSymbol = root + " " + contract.ToShortString();
	}

	Data::ContractPeriod Contract() const
	{
		return _contract;
	}

	// C# order: the derived class's properties first, its ShortSymbol override in its own place.
	struct glaze
	{
		using T = FutureSymbology;
		static constexpr auto value = glz::object(
			"Contract", glz::custom<glz::skip{}, &T::Contract>,
			"ShortSymbol", glz::custom<glz::skip{}, &T::ShortSymbol>,
			"InstrumentType", glz::custom<glz::skip{}, &T::InstrumentType>,
			"Exchange", glz::custom<glz::skip{}, &T::Exchange>,
			"Root", glz::custom<glz::skip{}, &T::Root>,
			"Ticker", glz::custom<glz::skip{}, &T::Ticker>,
			"Symbol", glz::custom<glz::skip{}, &T::Symbol>,
			"Product", glz::custom<glz::skip{}, &T::Product>
		);
	};
};

// An option: "Option XCME EW1 2026-12w1 C2100", "Option OPRA AAPL 2026-12-18 C200". The root is the option product (CME tag 6937),
// not the underlying's; the strike is written exactly, never rounded, and may be negative ("P-5").
class OptionSymbology final : public Symbology
{
	Data::ContractPeriod _contract;
	Data::OptionType _optionType;
	double _strikePrice;

public:
	OptionSymbology(const std::string& exchange, const std::string& root, Data::ContractPeriod contract, Data::OptionType optionType, double strikePrice)
		: Symbology(Data::InstrumentType::Option, exchange, root, root + " " + contract.ToString() + " " + GetStrikeText(optionType, strikePrice)), _contract(contract), _optionType(optionType), _strikePrice(strikePrice)
	{
		_shortSymbol = root + " " + contract.ToShortString() + " " + GetStrikeText(optionType, strikePrice);
	}

	Data::ContractPeriod Contract() const { return _contract; }
	Data::OptionType OptionType() const { return _optionType; }
	double StrikePrice() const { return _strikePrice; }

	// "C2100", "P95.0625", "P-5": the right's letter and the exact strike in the underlying's price units. C#'s
	// strikePrice.ToString("0.##########"): 15 significant digits, then at most 10 decimals.
	static std::string GetStrikeText(Data::OptionType optionType, double strikePrice)
	{
		char text[400];
		size_t length = Tools::JsonText::FormatNumber<double, 10>(text, strikePrice);
		return (optionType == Data::OptionType::Call ? "C" : "P") + std::string(text, length);
	}

	static std::unique_ptr<OptionSymbology> FromTicker(const std::string& exchange, const std::vector<std::string>& tickerTokens)
	{
		const std::string& strikeText = tickerTokens.at(2);
		Data::OptionType optionType;
		if (strikeText.at(0) == 'C')
			optionType = Data::OptionType::Call;
		else if (strikeText[0] == 'P')
			optionType = Data::OptionType::Put;
		else
			throw std::invalid_argument("OptionSymbology.FromTicker: '" + strikeText + "', must start with C or P");
		double strikePrice = 0;
		auto [end, errorCode] = std::from_chars(strikeText.data() + 1, strikeText.data() + strikeText.size(), strikePrice);
		if (strikeText.size() < 2 || errorCode != std::errc() || end != strikeText.data() + strikeText.size())
			throw std::invalid_argument("OptionSymbology.FromTicker: '" + strikeText + "' has no strike price");
		return std::make_unique<OptionSymbology>(exchange, tickerTokens.at(0), ContractPeriod::FromString(tickerTokens.at(1)), optionType, strikePrice);
	}

	struct glaze
	{
		using T = OptionSymbology;
		static constexpr auto value = glz::object(
			"Contract", glz::custom<glz::skip{}, &T::Contract>,
			"OptionType", glz::custom<glz::skip{}, &T::OptionType>,
			"StrikePrice", glz::custom<glz::skip{}, &T::StrikePrice>,
			"ShortSymbol", glz::custom<glz::skip{}, &T::ShortSymbol>,
			"InstrumentType", glz::custom<glz::skip{}, &T::InstrumentType>,
			"Exchange", glz::custom<glz::skip{}, &T::Exchange>,
			"Root", glz::custom<glz::skip{}, &T::Root>,
			"Ticker", glz::custom<glz::skip{}, &T::Ticker>,
			"Symbol", glz::custom<glz::skip{}, &T::Symbol>,
			"Product", glz::custom<glz::skip{}, &T::Product>
		);
	};
};

// A stock: "Stock EQUS QQQ", one instrument for every venue's book (see Spec.md "Venues"). A ticker reused by a later company in our
// catalog carries that company's listing date, "Stock EQUS ABC~2027-03-15"; the first company keeps the plain ticker.
class StockSymbology final : public Symbology
{
	Tools::Timestamp _listingDate;   // set only on a reused ticker; MinValue otherwise

public:
	StockSymbology(const std::string& exchange, const std::string& ticker, Tools::Timestamp listingDate)
		: Symbology(Data::InstrumentType::Stock, exchange, ticker, listingDate == Tools::Timestamp::MinValue ? ticker : ticker + "~" + listingDate.ToDateString()), _listingDate(listingDate)
	{
		_shortSymbol = ticker;
	}

	Tools::Timestamp ListingDate() const { return _listingDate; }

	static std::unique_ptr<StockSymbology> FromTicker(const std::string& exchange, const std::string& ticker)
	{
		std::size_t tildeIndex = ticker.find('~');
		if (tildeIndex == std::string::npos)
			return std::make_unique<StockSymbology>(exchange, ticker, Tools::Timestamp::MinValue);
		// Exactly yyyy-MM-dd, as C#'s ParseExact: a date written any other way would make a second name for the same stock
		std::string listingDateText = ticker.substr(tildeIndex + 1);
		Tools::Timestamp listingDate = Tools::Timestamp::FromString(listingDateText, "%Y-%m-%d");
		if (listingDate.ToDateString() != listingDateText)
			throw std::invalid_argument("Timestamp '" + listingDateText + "' does not match format 'yyyy-MM-dd'");
		return std::make_unique<StockSymbology>(exchange, ticker.substr(0, tildeIndex), listingDate);
	}

	struct glaze
	{
		using T = StockSymbology;
		static constexpr auto value = glz::object(
			"ListingDate", glz::custom<glz::skip{}, &T::ListingDate>,
			"ShortSymbol", glz::custom<glz::skip{}, &T::ShortSymbol>,
			"InstrumentType", glz::custom<glz::skip{}, &T::InstrumentType>,
			"Exchange", glz::custom<glz::skip{}, &T::Exchange>,
			"Root", glz::custom<glz::skip{}, &T::Root>,
			"Ticker", glz::custom<glz::skip{}, &T::Ticker>,
			"Symbol", glz::custom<glz::skip{}, &T::Symbol>,
			"Product", glz::custom<glz::skip{}, &T::Product>
		);
	};
};

// An index, not tradable: "Index XCME SPX".
class IndexSymbology final : public Symbology
{
public:
	IndexSymbology(const std::string& exchange, const std::string& code)
		: Symbology(Data::InstrumentType::Index, exchange, code, code)
	{
	}
};

// The base and quote asset of a pair, written "BTC-USDT".
struct AssetPair
{
	std::string BaseAsset;
	std::string QuoteAsset;

	std::string ToString() const
	{
		return BaseAsset + "-" + QuoteAsset;
	}

	static AssetPair FromString(const std::string& text)
	{
		std::size_t dashIndex = text.find('-');
		if (dashIndex == std::string::npos || dashIndex == 0 || dashIndex == text.length() - 1)
			throw std::invalid_argument("AssetPair.FromString: '" + text + "', must be <base>-<quote>");
		return AssetPair{ text.substr(0, dashIndex), text.substr(dashIndex + 1) };
	}

	bool operator==(const AssetPair&) const = default;
};

// A currency pair, fiat or crypto spot: "Forex BINANCE BTC-USDT".
class ForexSymbology final : public Symbology
{
public:
	ForexSymbology(const std::string& exchange, const AssetPair& assetPair)
		: Symbology(Data::InstrumentType::Forex, exchange, assetPair.ToString(), assetPair.ToString())
	{
	}
};

// A perpetual swap: "Perpetual BINANCE BTC-USDT". Crypto venues have no MIC: each has one fixed code, chosen once.
class PerpetualSymbology final : public Symbology
{
public:
	PerpetualSymbology(const std::string& exchange, const AssetPair& assetPair)
		: Symbology(Data::InstrumentType::Perpetual, exchange, assetPair.ToString(), assetPair.ToString())
	{
	}
};

struct SymbolLeg { std::string Symbol; int32_t Weight; bool operator==(const SymbolLeg&) const = default; };   // C#'s record struct

// Legged ticker: the root appears once, up front; a leg on it carries only its weight and contract ("+2026-12"), a leg on another
// root its own ticker after a space ("- ZQ 2028-04"). This string names shared-memory rings and .risklimit files, so it must match
// the C# LeggedSymbology byte-for-byte.
class LeggedSymbology : public Symbology
{
protected:
	std::vector<std::unique_ptr<Symbology>> _symbologies;
	std::vector<int32_t> _weights;

public:
	// Weight rendered as the leg-token sign: "+", "-", "+2"; negative weights carry their own '-'.
	static std::string GetSignedWeight(int32_t weight)
	{
		return weight == 1 ? "+" : weight == -1 ? "-" : weight > 1 ? "+" + std::to_string(weight) : std::to_string(weight);
	}

	static std::string GetLegsTicker(const std::string& root, const std::vector<SymbolLeg>& legs)
	{
		std::string result = root + " ";
		for (size_t i = 0; i < legs.size(); i++)
			result += GetSignedWeight(legs[i].Weight) + legs[i].Symbol + (i + 1 < legs.size() ? " " : "");
		return result;
	}

private:
	// A leg in its spread's name: its contract alone on the spread's own root ("2028-04"), after a space with its root on another (" ZQ 2028-04").
	static std::string NewLegText(const std::string& root, const Symbology& legSymbology, std::string legText)
	{
		if (legSymbology.Root() != root)
			return " " + legText;
		// C#'s legText.Replace(root + " ", "")
		std::string rootAndSpace = root + " ";
		for (std::size_t position = legText.find(rootAndSpace); position != std::string::npos; position = legText.find(rootAndSpace, position))
			legText.erase(position, rootAndSpace.length());
		return legText;
	}

	// Why: C#'s Select(...).ToList() in the base-constructor call
	static std::vector<SymbolLeg> ToLegs(const std::string& root, const std::vector<std::unique_ptr<Symbology>>& symbologies, const std::vector<int32_t>& weights, bool shortForm)
	{
		std::vector<SymbolLeg> legs;
		for (size_t i = 0; i < symbologies.size(); i++)
			legs.push_back({ NewLegText(root, *symbologies[i], shortForm ? symbologies[i]->ShortSymbol() : symbologies[i]->Ticker()), weights[i] });
		return legs;
	}

public:
	LeggedSymbology(Data::InstrumentType instrumentType, const std::string& exchange, const std::string& root, std::vector<std::unique_ptr<Symbology>> symbologies, std::vector<int32_t> weights)
	: Symbology(instrumentType, exchange, root, GetLegsTicker(root, ToLegs(root, symbologies, weights, false)))
	{
		_shortSymbol = GetLegsTicker(root, ToLegs(root, symbologies, weights, true));
		_symbologies = std::move(symbologies);
		_weights = std::move(weights);
	}

	const std::vector<std::unique_ptr<Symbology>>& Symbologies() const { return _symbologies; }
	const std::vector<int32_t>& Weights() const { return _weights; }

	// Legs are written as plain Symbology, like C#'s List<Symbology>. SpreadSymbology inherits this.
	struct glaze
	{
		using T = LeggedSymbology;
		static constexpr auto value = glz::object(
			"Symbologies", glz::custom<glz::skip{}, &T::Symbologies>,
			"Weights", glz::custom<glz::skip{}, &T::Weights>,
			"ShortSymbol", glz::custom<glz::skip{}, &T::ShortSymbol>,
			"InstrumentType", glz::custom<glz::skip{}, &T::InstrumentType>,
			"Exchange", glz::custom<glz::skip{}, &T::Exchange>,
			"Root", glz::custom<glz::skip{}, &T::Root>,
			"Ticker", glz::custom<glz::skip{}, &T::Ticker>,
			"Symbol", glz::custom<glz::skip{}, &T::Symbol>,
			"Product", glz::custom<glz::skip{}, &T::Product>
		);
	};
};

// A spread of futures: "Spread XCME ES +2026-12 -2027-03", a ratio leg "Spread XCBT NOB +2026-12 -2 ZB 2026-12". Legs in contract
// order, then by root; a leg's weight is its signed ratio.
class SpreadSymbology final : public LeggedSymbology
{
public:
	SpreadSymbology(const std::string& exchange, const std::string& root, std::vector<std::unique_ptr<Symbology>> symbologies, std::vector<int32_t> weights)
	: LeggedSymbology(Data::InstrumentType::Spread, exchange, root, std::move(symbologies), std::move(weights))
	{
	}

	// Parses the legs: a same-root leg is one token, its signed weight then its contract ("+22026-07": weight 2, 2026-07, found from
	// the year, whose '-' is the first after the sign); a leg on another root is its signed weight alone, then its root and contract.
	static std::unique_ptr<SpreadSymbology> FromTicker(const std::string& exchange, const std::vector<std::string>& tickerTokens)
	{
		// Step 1: the spread's root, then each leg
		const std::string& root = tickerTokens.at(0);
		std::vector<std::unique_ptr<Symbology>> symbologies;
		std::vector<int32_t> weights;
		for (std::size_t tokenIndex = 1; tokenIndex < tickerTokens.size(); tokenIndex++)
		{
			// Step 2: the sign and the weight's digits; the contract, if the token has one, starts four characters before its first '-' after the sign
			const std::string& legToken = tickerTokens[tokenIndex];
			int32_t sign = legToken.at(0) == '-' ? -1 : 1;
			std::size_t dashIndex = legToken.find('-', 1);
			bool isSameRoot = dashIndex != std::string::npos;
			if (isSameRoot && dashIndex < 4)   // Why: C#'s dashIndex - 4 would be a negative index and throw
				throw std::out_of_range("SpreadSymbology.FromTicker: '" + legToken + "' has no contract");
			std::size_t contractStart = isSameRoot ? dashIndex - 4 : legToken.length();
			int32_t magnitude = contractStart > 1 ? ParseDigits<int32_t>(std::string_view(legToken).substr(1, contractStart - 1), "SpreadSymbology.FromTicker") : 1;
			std::string legRoot = isSameRoot ? root : tickerTokens.at(++tokenIndex);
			std::string contractText = isSameRoot ? legToken.substr(contractStart) : tickerTokens.at(++tokenIndex);
			symbologies.push_back(std::make_unique<FutureSymbology>(exchange, legRoot, ContractPeriod::FromString(contractText)));
			weights.push_back(sign * magnitude);
		}
		return std::make_unique<SpreadSymbology>(exchange, root, std::move(symbologies), std::move(weights));
	}
};

inline std::unique_ptr<Symbology> Symbology::FromString(const std::string& symbol)
{
	// Step 1: "<InstrumentType> <Exchange> <Ticker...>"
	if (IsStringNullOrWhiteSpace(symbol))
		throw std::invalid_argument("symbol is required (Parameter 'symbol')");
	std::size_t firstSpace = symbol.find(' ');
	std::size_t secondSpace = (firstSpace == std::string::npos) ? std::string::npos : symbol.find(' ', firstSpace + 1);
	if (firstSpace == std::string::npos || secondSpace == std::string::npos)
		throw std::invalid_argument("Symbology.FromString: '" + symbol + "', must be \"<InstrumentType> <Exchange> <Ticker>\"");
	Data::InstrumentType instrumentType = ParseInstrumentType(symbol.substr(0, firstSpace));
	std::string exchange = symbol.substr(firstSpace + 1, secondSpace - firstSpace - 1);
	std::string ticker = symbol.substr(secondSpace + 1);

	// C#'s ticker.Split(' '): every token, empty ones too
	std::vector<std::string> tickerTokens;
	for (std::size_t tokenStart = 0;;)
	{
		std::size_t tokenEnd = ticker.find(' ', tokenStart);
		tickerTokens.push_back(ticker.substr(tokenStart, tokenEnd == std::string::npos ? std::string::npos : tokenEnd - tokenStart));
		if (tokenEnd == std::string::npos)
			break;
		tokenStart = tokenEnd + 1;
	}

	// Step 2: the ticker, as each type writes it
	switch (instrumentType)
	{
		case Data::InstrumentType::Future:
			return std::make_unique<FutureSymbology>(exchange, tickerTokens.at(0), ContractPeriod::FromString(tickerTokens.at(1)));
		case Data::InstrumentType::Option:
			return OptionSymbology::FromTicker(exchange, tickerTokens);
		case Data::InstrumentType::Spread:
			return SpreadSymbology::FromTicker(exchange, tickerTokens);
		case Data::InstrumentType::Stock:
			return StockSymbology::FromTicker(exchange, ticker);
		case Data::InstrumentType::Index:
			return std::make_unique<IndexSymbology>(exchange, ticker);
		case Data::InstrumentType::Forex:
			return std::make_unique<ForexSymbology>(exchange, AssetPair::FromString(ticker));
		case Data::InstrumentType::Perpetual:
			return std::make_unique<PerpetualSymbology>(exchange, AssetPair::FromString(ticker));
		default:
			throw std::logic_error("Symbology.FromString: '" + symbol + "', type " + Tools::EnumName(instrumentType) + " has no name format");
	}
}

}
