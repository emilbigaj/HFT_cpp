#pragma once

#include "Json.hpp"
#include "Currency.hpp"
#include "Fees.hpp"
#include "String.hpp"
#include "Timestamp.hpp"
#include "SharedArray.hpp"
#include "MarketByPrice.hpp"
#include "Tick.hpp"
#include "GenericTick.hpp"
#include "Tools.hpp"
#include "Symbology.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace Data
{

	#pragma pack(push, 1)
	template <typename T> requires Tools::ByteEnum<T>
	struct Header
	{
		T Type;
		uint8_t _reserved[3] = {0};

		Header(T type) : Type(type) {}
		Header() = default;

		struct glaze
		{
			static constexpr auto value = glz::object(
				"Type", &Header::Type
			);
		};
	};

	static_assert(sizeof(Header<InstrumentType>) == 4);

	// CoreGroup NAMES are no longer an enum here: the server names its groups in .coregroup files,
	// published in the CoreGroups shared array (see Provider::CoreGroup). InstrumentHeader.CoreGroupId
	// stays the numeric key.

	// TradingStatus lives in Tick.hpp now (it rides the instrument data ring as a tick).

	// What a contract trades in: CME's product complex (MDP3 tag 462 UnderlyingProduct), whose numbers these are, so a CME
	// definition's value is cast. CME files its crypto futures under Equity; write Unknown for CME's 255 or a missing tag. A wire
	// value: never renumber (see Spec.md "Asset class").
	enum class AssetClass : uint8_t
	{
		Unknown = 0,
		Agriculture = 2,      // grains, oilseeds, livestock, dairy, lumber
		Forex = 4,
		Equity = 5,           // equity indices, and CME's crypto futures
		Other = 12,           // freight, fertiliser, what CME has no complex for
		InterestRate = 14,
		Energy = 16,
		Metal = 17,
	};

	// How a contract settles at expiry. A wire value: never renumber.
	enum class SettlementType : uint8_t
	{
		Unknown = 0,
		Cash = 1,
		Physical = 2,
	};

	// When an option can be exercised; CME's tag 1194 numbers. A wire value: never renumber.
	enum class ExerciseType : uint8_t
	{
		European = 0,
		American = 1,
	};

	// CME's variable tick rule (tag 6350): which of CME's tick tables sets the grid by price. CME numbers them and gives no names,
	// so the names are the numbers: every value seen on 2025-11-24 and 2026-11-24 (1-4, 13-18). Only options and spreads use one;
	// every future is None. Databento's "none", 255, is written as None. A wire value: never renumber.
	enum class TickRuleType : uint8_t
	{
		None = 0,
		Rule1 = 1,
		Rule2 = 2,
		Rule3 = 3,
		Rule4 = 4,
		Rule13 = 13,
		Rule14 = 14,
		Rule15 = 15,
		Rule16 = 16,
		Rule17 = 17,   // ES options (114,573 instruments on 2026-11-24)
		Rule18 = 18,   // NQ options (35,778)
	};

	// C#'s (double)(1.0m / (decimal)tickSize), the inverse SetTickSize writes: exact in decimal, so RoundToTicks agrees with the
	// grid, and the same double on both sides. Steps as .NET does them: (decimal)double keeps 15 significant digits (here correctly
	// rounded, which .NET matches on every tick size a catalog holds); the division keeps as many digits as fit 96 bits at scale 28
	// or less, rounded half to even; decimal to double is .NET's VarR8FromDec, (low64 + high32 * 2^64) / 10^scale in doubles. Cold.
	__extension__ typedef unsigned __int128 UInt128;   // Why __extension__: -Wpedantic refuses __int128; a decimal's 96 bits need it

	inline double InverseAsDecimal(double value)
	{
		// Step 1: (decimal)value = mantissa x 10^exponent, the mantissa of at most 15 digits, at most 28 decimals
		if (!std::isfinite(value) || std::fabs(value) >= 7.9228162514264338e28)
			throw std::overflow_error("Value was either too large or too small for a Decimal.");
		char scientific[40];   // "d.ddddddddddddddde+XX": 15 significant digits, correctly rounded
		char* end = std::to_chars(scientific, scientific + sizeof(scientific), std::fabs(value), std::chars_format::scientific, 14).ptr;
		UInt128 mantissa = 0;
		for (int index = 0; index < 16; index++)
			if (scientific[index] != '.')
				mantissa = mantissa * 10 + static_cast<unsigned>(scientific[index] - '0');
		int exponent = 0;
		std::from_chars(scientific + 18, end, exponent);
		exponent = (scientific[17] == '-' ? -exponent : exponent) - 14;
		while (mantissa != 0 && mantissa % 10 == 0)
		{
			mantissa /= 10;
			exponent++;
		}
		if (exponent < -28)   // Why: a decimal holds 28 decimals at most; the digits past them round half to even
		{
			UInt128 divisor = 1;
			for (int index = exponent; index < -28; index++)
				divisor *= 10;
			UInt128 dropped = mantissa % divisor;
			mantissa /= divisor;
			exponent = -28;
			if (dropped * 2 > divisor || (dropped * 2 == divisor && (mantissa & 1) != 0))
				mantissa++;
		}
		if (mantissa == 0)
			throw std::domain_error("Attempted to divide by zero.");

		// Step 2: 1 / (mantissa x 10^exponent) as numerator / denominator, then digit by digit while the quotient fits 96 bits
		static constexpr UInt128 s_twoToThe96 = static_cast<UInt128>(1) << 96;
		UInt128 numerator = 1;
		UInt128 denominator = mantissa;
		for (int index = 0; index < -exponent; index++)
			numerator *= 10;
		for (int index = 0; index < exponent; index++)
			denominator *= 10;
		UInt128 quotient = numerator / denominator;
		UInt128 remainder = numerator % denominator;
		int scale = 0;
		while (remainder != 0 && scale < 28)
		{
			UInt128 nextQuotient = quotient * 10 + remainder * 10 / denominator;
			if (nextQuotient >= s_twoToThe96)
				break;
			quotient = nextQuotient;
			remainder = remainder * 10 % denominator;
			scale++;
		}
		if (remainder != 0 && (remainder * 2 > denominator || (remainder * 2 == denominator && (quotient & 1) != 0)))
			quotient++;
		if (quotient == s_twoToThe96)   // Why: rounding up overflowed 96 bits: one digit fewer, rounded again
		{
			UInt128 lastDigit = quotient % 10;
			quotient /= 10;
			scale--;
			if (lastDigit > 5 || (lastDigit == 5 && (quotient & 1) != 0))
				quotient++;
		}

		// Step 3: .NET's decimal to double
		static constexpr double s_doublePowers10[] = { 1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22, 1e23, 1e24, 1e25, 1e26, 1e27, 1e28 };
		double low64 = static_cast<double>(static_cast<uint64_t>(quotient));
		double high = static_cast<double>(static_cast<uint32_t>(quotient >> 64));
		double result = (low64 + high * 1.8446744073709552e+019) / s_doublePowers10[scale];
		return value < 0 ? -result : result;
	}

	// The facts every instrument has, owned by the catalog: the catalog record holds this struct and the header holds the same
	// struct, so each is defined once, and nothing that changes after listing, nothing the server stamps and nothing derived is in
	// it (see Spec.md "Instrument definitions"). 52 bytes. C# Data/Instrument.cs InstrumentDefinition.
	struct InstrumentDefinition
	{
		Data::InstrumentType InstrumentType{};   // @0
		Data::Currency Currency{};               // @1: what the contract is valued and paid in: a pair's quote, an inverse perpetual's base; USD when unstamped
		Data::TickRuleType TickRuleType{};       // @2: CME's variable tick rule; None for a fixed grid
		uint8_t _reserved0 = 0;                  // @3
		Tools::String8 Exchange;                 // @4: the MIC (XCME, XNYM), or a fixed code where there is none (EQUS, BINANCE)
		Tools::String8 Root;                     // @12: the product: ES, the option product EW1, a stock's ticker, an index's code, a pair BTC-USDT
		Tools::String4 ProductGroupRoot;         // @20: the group CME counts message efficiency under (MDP3 SecurityGroup, tag 1151)
		int32_t ExchangeInstrumentId = 0;        // @24: the venue's own id; reused across years, never a catalog key (-1 none)
		double PointValue = 0;                   // @28: what a price move of 1.0 is worth, in Currency, on one contract (ES 50, ZC 50, BTC-USDT 0.00001)
		double Multiplier = 0;                   // @36: one contract in its unit: 50 for ES, 5,000 bushels for ZC, 0.00001 BTC, 1,000,000 EUR, 1 share
		double DisplayFactor = 0;                // @44: CME's display factor (tag 9787), which the C++ CME server reads

		// The names a type with no definition of its own takes: an index's, and a pair's from its Root ("BTC-USDT")
		std::unique_ptr<Data::IndexSymbology> NewIndexSymbology() const
		{
			return std::make_unique<Data::IndexSymbology>(Exchange.ToString(), Root.ToString());
		}

		std::unique_ptr<Data::ForexSymbology> NewForexSymbology() const
		{
			return std::make_unique<Data::ForexSymbology>(Exchange.ToString(), Data::AssetPair::FromString(Root.ToString()));
		}

		struct glaze
		{
			using T = InstrumentDefinition;
			static constexpr auto value = glz::object(
				"InstrumentType", &T::InstrumentType,
				"Currency", &T::Currency,
				"TickRuleType", &T::TickRuleType,
				"Exchange", &T::Exchange,
				"Root", &T::Root,
				"ProductGroupRoot", &T::ProductGroupRoot,
				"ExchangeInstrumentId", &T::ExchangeInstrumentId,
				"PointValue", &T::PointValue,
				"Multiplier", &T::Multiplier,
				"DisplayFactor", &T::DisplayFactor
			);
		};
	};

	static_assert(sizeof(InstrumentDefinition) == 52);
	static_assert(offsetof(InstrumentDefinition, Exchange) == 4 && offsetof(InstrumentDefinition, Root) == 12 && offsetof(InstrumentDefinition, ProductGroupRoot) == 20);
	static_assert(offsetof(InstrumentDefinition, ExchangeInstrumentId) == 24 && offsetof(InstrumentDefinition, PointValue) == 28 && offsetof(InstrumentDefinition, Multiplier) == 36 && offsetof(InstrumentDefinition, DisplayFactor) == 44);

	// What every published header starts with: the catalog's definition, then the run time: what the server stamps (ids, CoreGroup,
	// trading status, fees, the price band) and the price grid now. A value that changes over a contract's life holds its current
	// value here: live, the C++ server sets the tick size and the front month from CME (see Spec.md "Instrument definitions").
	struct InstrumentHeader
	{
		Data::Header<Data::InstrumentType> Header = Data::Header<Data::InstrumentType>(Data::InstrumentType::Instrument);   // @0
		InstrumentDefinition Definition;            // @4: the catalog's, copied whole when the header is built
		int32_t InstrumentHeaderId = 0;             // @56: its row; the server's
		int32_t InstrumentId = 0;                   // @60: -1 until a client allocates it
		uint8_t CoreGroupId = 0;                    // @64
		Data::TradingStatus TradingStatus{};        // @65
		int8_t ProductGroupId = 0;                  // @66: its row in <server>/MessageEfficiency, set by the server at allocation; -1 until then
		bool IsImpliedMatching = false;             // @67: the exchange makes implied prices in this book now; false until the feed says. Server only
		int32_t UpperTicksBound = std::numeric_limits<int32_t>::max();   // @68: the exchange's daily price band now, in grid ticks: nothing trades above it; INT32_MAX none. Server only (see Spec.md "Generic ticks")
		int32_t LowerTicksBound = std::numeric_limits<int32_t>::min();   // @72: nothing trades below it; INT32_MIN none. Server only
		Tools::Timestamp TradingStatusTimestamp = Tools::Timestamp(0);   // @76: exchange time TradingStatus last changed; MinValue never. Server only, written before TradingStatus
		double TickSize = 0;                        // @84: the price grid now (see Spec.md "Prices and ticks")
		double InverseTickSize = 0;                 // @92: 1 / TickSize, written with it by SetTickSize only
		Fee ExchangeMakerFee;                       // @100: the exchange's fee when our order was the passive one. The server's Fees file
		Fee ExchangeTakerFee;                       // @109: the exchange's fee when our order took liquidity
		Fee ClearingFee;                            // @118: the clearing fee
		uint8_t _reserved1 = 0;                     // @127

		// Moves the price grid: TickSize and its inverse together, the inverse exact in decimal so RoundToTicks agrees with the grid.
		void SetTickSize(double tickSize)
		{
			TickSize = tickSize;
			InverseTickSize = InverseAsDecimal(tickSize);
		}

		// The grid tick nearest this price.
		int32_t RoundToTicks(double price) const { return static_cast<int32_t>(Tools::RoundToInt(price * InverseTickSize)); }

		// What one tick is worth, in Currency, at the tick size now (MZC 2.50, ES 12.50). Derived, never stored: a tick-size change would need it rescaled.
		double TickValue() const { return Definition.PointValue * TickSize; }

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = InstrumentHeader;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"Definition", &T::Definition,
				"InstrumentHeaderId", &T::InstrumentHeaderId,
				"InstrumentId", &T::InstrumentId,
				"CoreGroupId", &T::CoreGroupId,
				"TradingStatus", &T::TradingStatus,
				"ProductGroupId", &T::ProductGroupId,
				"IsImpliedMatching", &T::IsImpliedMatching,
				"UpperTicksBound", &T::UpperTicksBound,
				"LowerTicksBound", &T::LowerTicksBound,
				"TradingStatusTimestamp", &T::TradingStatusTimestamp,
				"TickSize", &T::TickSize,
				"InverseTickSize", &T::InverseTickSize,
				"ExchangeMakerFee", &T::ExchangeMakerFee,
				"ExchangeTakerFee", &T::ExchangeTakerFee,
				"ClearingFee", &T::ClearingFee
			);
		};
	};

	static_assert(sizeof(InstrumentHeader) == 128, "InstrumentHeader size must be 128 bytes");
	static_assert(offsetof(InstrumentHeader, Definition) == 4 && offsetof(InstrumentHeader, InstrumentHeaderId) == 56 && offsetof(InstrumentHeader, InstrumentId) == 60);
	static_assert(offsetof(InstrumentHeader, CoreGroupId) == 64 && offsetof(InstrumentHeader, TradingStatus) == 65 && offsetof(InstrumentHeader, ProductGroupId) == 66);
	static_assert(offsetof(InstrumentHeader, IsImpliedMatching) == 67 && offsetof(InstrumentHeader, UpperTicksBound) == 68 && offsetof(InstrumentHeader, LowerTicksBound) == 72);
	static_assert(offsetof(InstrumentHeader, TradingStatusTimestamp) == 76 && offsetof(InstrumentHeader, TickSize) == 84 && offsetof(InstrumentHeader, InverseTickSize) == 92);
	static_assert(offsetof(InstrumentHeader, ExchangeMakerFee) == 100 && offsetof(InstrumentHeader, ExchangeTakerFee) == 109 && offsetof(InstrumentHeader, ClearingFee) == 118);

	// A future's own facts, owned by the catalog. 32 bytes.
	struct FutureDefinition
	{
		Tools::Timestamp LastTradeTimestamp = Tools::Timestamp(0);       // @0: when it stops trading (CME event type 7); it can move, so it is never in the name
		Tools::Timestamp FirstPositionTimestamp = Tools::Timestamp(0);   // @8: the open of its first position (intention) day; MinValue when there is none (cash-settled)
		Data::ContractPeriod Contract;                                  // @16: its own period (CME tag 200): a month, or the day of a daily or weekly; the name's contract part
		Data::SettlementType SettlementType{};                          // @24
		Data::AssetClass AssetClass{};                                  // @25: what it trades in (CME tag 462)
		uint8_t _reserved0[6] = {};                                     // @26..@31

		// The last moment a market maker who never takes delivery may hold it: the first position day's open for a physical contract
		// (a long can be assigned delivery from then), else its last trade (see Spec.md "Flat by")
		Tools::Timestamp FlatByTimestamp() const
		{
			return FirstPositionTimestamp == Tools::Timestamp::MinValue || LastTradeTimestamp < FirstPositionTimestamp ? LastTradeTimestamp : FirstPositionTimestamp;
		}

		std::unique_ptr<Data::FutureSymbology> NewSymbology(const InstrumentDefinition& definition) const
		{
			return std::make_unique<Data::FutureSymbology>(definition.Exchange.ToString(), definition.Root.ToString(), Contract);
		}

		struct glaze
		{
			using T = FutureDefinition;
			static constexpr auto value = glz::object(
				"FlatByTimestamp", glz::custom<glz::skip{}, &T::FlatByTimestamp>,
				"LastTradeTimestamp", &T::LastTradeTimestamp,
				"FirstPositionTimestamp", &T::FirstPositionTimestamp,
				"Contract", &T::Contract,
				"SettlementType", &T::SettlementType,
				"AssetClass", &T::AssetClass
			);
		};
	};

	static_assert(sizeof(FutureDefinition) == 32 && offsetof(FutureDefinition, Contract) == 16 && offsetof(FutureDefinition, SettlementType) == 24 && offsetof(FutureDefinition, AssetClass) == 25);

	// An option's own facts, owned by the catalog. 32 bytes.
	struct OptionDefinition
	{
		double StrikePrice = 0;                                      // @0: exact, in the underlying's price units; may be negative
		Tools::Timestamp LastTradeTimestamp = Tools::Timestamp(0);   // @8: its expiry
		Data::ContractPeriod Contract;                              // @16: its own period (CME tag 200): a month, a week ("2026-12w1"), or an expiry day (OPRA)
		Data::OptionType OptionType{};                              // @24
		Data::ExerciseType ExerciseType{};                          // @25
		Data::SettlementType SettlementType{};                      // @26
		Data::AssetClass AssetClass{};                              // @27: CME tag 462, or its underlying's where CME gives none
		uint8_t _reserved0[4] = {};                                 // @28..@31

		std::unique_ptr<Data::OptionSymbology> NewSymbology(const InstrumentDefinition& definition) const
		{
			return std::make_unique<Data::OptionSymbology>(definition.Exchange.ToString(), definition.Root.ToString(), Contract, OptionType, StrikePrice);
		}

		struct glaze
		{
			using T = OptionDefinition;
			static constexpr auto value = glz::object(
				"StrikePrice", &T::StrikePrice,
				"LastTradeTimestamp", &T::LastTradeTimestamp,
				"Contract", &T::Contract,
				"OptionType", &T::OptionType,
				"ExerciseType", &T::ExerciseType,
				"SettlementType", &T::SettlementType,
				"AssetClass", &T::AssetClass
			);
		};
	};

	static_assert(sizeof(OptionDefinition) == 32 && offsetof(OptionDefinition, Contract) == 16 && offsetof(OptionDefinition, OptionType) == 24 && offsetof(OptionDefinition, SettlementType) == 26 && offsetof(OptionDefinition, AssetClass) == 27);

	// A stock's own facts, owned by the catalog. 40 bytes.
	struct StockDefinition
	{
		Tools::String16 Isin;                                 // @0: survives a ticker change; empty when the source has none
		Tools::String8 PrimaryExchange;                       // @16: the MIC of its primary exchange (XNAS, XNYS)
		Tools::Timestamp ListingDate = Tools::Timestamp(0);   // @24: set only on a ticker reused by a later company, and then part of its name; MinValue otherwise
		int32_t RoundLotSize = 0;                             // @32
		uint8_t _reserved0[4] = {};                           // @36..@39

		std::unique_ptr<Data::StockSymbology> NewSymbology(const InstrumentDefinition& definition) const
		{
			return std::make_unique<Data::StockSymbology>(definition.Exchange.ToString(), definition.Root.ToString(), ListingDate);
		}

		struct glaze
		{
			using T = StockDefinition;
			static constexpr auto value = glz::object(
				"Isin", &T::Isin,
				"PrimaryExchange", &T::PrimaryExchange,
				"ListingDate", &T::ListingDate,
				"RoundLotSize", &T::RoundLotSize
			);
		};
	};

	static_assert(sizeof(StockDefinition) == 40 && offsetof(StockDefinition, ListingDate) == 24 && offsetof(StockDefinition, RoundLotSize) == 32);

	// A perpetual swap's own facts, owned by the catalog: its pair is its Root, what it pays in its Currency. 16 bytes.
	struct PerpetualDefinition
	{
		Tools::Duration FundingInterval;   // @0: how often funding is paid (8 hours)
		bool IsInverse = false;            // @8: profit paid in the base asset, which is then Definition.Currency; not supported yet
		uint8_t _reserved0[7] = {};        // @9..@15

		std::unique_ptr<Data::PerpetualSymbology> NewSymbology(const InstrumentDefinition& definition) const
		{
			return std::make_unique<Data::PerpetualSymbology>(definition.Exchange.ToString(), Data::AssetPair::FromString(definition.Root.ToString()));
		}

		struct glaze
		{
			using T = PerpetualDefinition;
			static constexpr auto value = glz::object(
				"FundingInterval", &T::FundingInterval,
				"IsInverse", &T::IsInverse
			);
		};
	};

	static_assert(sizeof(PerpetualDefinition) == 16 && offsetof(PerpetualDefinition, IsInverse) == 8);

	// One band of a variable tick rule: from this price up (inclusive, in ticks of the instrument's grid) orders trade on this step.
	// An exclusive bound is the next grid price: CME's "P > 500" on a 5 grid is FromTicks 101. 8 bytes.
	struct TickBand
	{
		int32_t FromTicks = 0;   // @0: INT32_MIN for the lowest band
		int32_t StepTicks = 0;   // @4: the tradable step in grid ticks; 0 marks an unused slot

		struct glaze
		{
			using T = TickBand;
			static constexpr auto value = glz::object(
				"FromTicks", &T::FromTicks,
				"StepTicks", &T::StepTicks
			);
		};
	};

	// The current bands of an instrument's variable tick rule (CME tag 6350), lowest first: up to 8, since a rule's levels can
	// mirror around zero (CME rules 17 and 18 have four levels a side from 2026-06-28). They change over time, so they are run time:
	// dated TickBands entries in the catalog's schedule, applied by whoever runs the clock. Empty for a fixed grid. The last 64
	// bytes of every type's 256-byte row, after the longest type header (LeggedHeader, 184). Read on the hot path. Whoever publishes
	// a row writes all 64 bytes in that one row write.
	struct TickBands
	{
		static constexpr int32_t s_capacity = 8;
		static constexpr int32_t s_offset = 192;   // where every row holds them

		TickBand _bands[s_capacity] = {};

		// Every slot; the used ones end at the first StepTicks 0
		std::span<const TickBand, s_capacity> Bands() const { return std::span<const TickBand, s_capacity>(_bands); }

		bool IsEmpty() const { return _bands[0].StepTicks == 0; }

		// The tradable step at this price, in grid ticks: the last band starting at or below it, 1 for a fixed grid or a price below
		// every band. At most eight compares, no allocation.
		int32_t GetStepTicks(int32_t priceTicks) const
		{
			int32_t stepTicks = 1;
			for (const TickBand& tickBand : _bands)
			{
				if (tickBand.StepTicks == 0 || priceTicks < tickBand.FromTicks)
					break;
				stepTicks = tickBand.StepTicks;
			}
			return stepTicks;
		}

		// The bands as the catalog states them, checked: at most eight, ascending, every step at least one grid tick. Throws otherwise.
		static TickBands FromBands(std::span<const TickBand> tickBands)
		{
			// Step 1: the catalog's bands must fit and make sense
			if (tickBands.size() > static_cast<size_t>(s_capacity))
				throw std::invalid_argument("TickBands.FromBands: " + std::to_string(tickBands.size()) + " bands, must be " + std::to_string(s_capacity) + " or fewer; widen TickBands");
			for (size_t bandIndex = 0; bandIndex < tickBands.size(); bandIndex++)
			{
				bool isAscending = bandIndex == 0 || tickBands[bandIndex].FromTicks > tickBands[bandIndex - 1].FromTicks;
				if (!isAscending || tickBands[bandIndex].StepTicks < 1)
					throw std::invalid_argument("TickBands.FromBands: band " + std::to_string(bandIndex) + " from " + std::to_string(tickBands[bandIndex].FromTicks) + " step " + std::to_string(tickBands[bandIndex].StepTicks) + ", must start above the band before it with a step of 1 or more ticks; correct the catalog's TickBands entry");
			}

			// Step 2: copy them in, the rest of the slots left empty
			TickBands result;
			std::copy(tickBands.begin(), tickBands.end(), result._bands);
			return result;
		}
	};

	static_assert(sizeof(TickBands) == 64 && Tools::PlainOldData<TickBands>);

	struct InstrumentHeader256;

	// A future's row: 161 bytes.
	struct FutureHeader
	{
		Data::InstrumentHeader InstrumentHeader;   // @0
		FutureDefinition Future;                   // @128: the catalog's
		bool IsFrontMonth = false;                 // @160: the current value of the catalog's front-month timeline, applied by whoever runs the clock

		std::unique_ptr<Data::FutureSymbology> Symbology() const
		{
			return Future.NewSymbology(InstrumentHeader.Definition);
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = FutureHeader;
			static constexpr auto value = glz::object(
				"Symbology", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Symbology>>,
				"InstrumentHeader", &T::InstrumentHeader,
				"Future", &T::Future,
				"IsFrontMonth", &T::IsFrontMonth
			);
		};
	};

	static_assert(sizeof(FutureHeader) == 161 && offsetof(FutureHeader, Future) == 128 && offsetof(FutureHeader, IsFrontMonth) == 160);

	// An option's row: 164 bytes.
	struct OptionHeader
	{
		Data::InstrumentHeader InstrumentHeader;      // @0
		OptionDefinition Option;                      // @128: the catalog's
		int32_t UnderlyingInstrumentHeaderId = -1;    // @160: the underlying's row (a future, a stock or an index), resolved by name when the header is built; -1 none

		std::unique_ptr<Data::OptionSymbology> Symbology() const
		{
			return Option.NewSymbology(InstrumentHeader.Definition);
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = OptionHeader;
			static constexpr auto value = glz::object(
				"Symbology", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Symbology>>,
				"InstrumentHeader", &T::InstrumentHeader,
				"Option", &T::Option,
				"UnderlyingInstrumentHeaderId", &T::UnderlyingInstrumentHeaderId
			);
		};
	};

	static_assert(sizeof(OptionHeader) == 164 && offsetof(OptionHeader, UnderlyingInstrumentHeaderId) == 160);

	// A stock's row: 169 bytes.
	struct StockHeader
	{
		Data::InstrumentHeader InstrumentHeader;   // @0
		StockDefinition Stock;                     // @128: the catalog's
		Data::ShortSaleStatus ShortSaleStatus = Data::ShortSaleStatus::Unknown;   // @168: Unknown until the feed says (see Spec.md "Generic ticks"). Server only

		std::unique_ptr<Data::StockSymbology> Symbology() const
		{
			return Stock.NewSymbology(InstrumentHeader.Definition);
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = StockHeader;
			static constexpr auto value = glz::object(
				"Symbology", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Symbology>>,
				"InstrumentHeader", &T::InstrumentHeader,
				"Stock", &T::Stock,
				"ShortSaleStatus", &T::ShortSaleStatus
			);
		};
	};

	static_assert(sizeof(StockHeader) == 169 && offsetof(StockHeader, ShortSaleStatus) == 168);

	// A perpetual swap's row: 176 bytes.
	struct PerpetualHeader
	{
		Data::InstrumentHeader InstrumentHeader;                       // @0
		PerpetualDefinition Perpetual;                                 // @128: the catalog's
		double FundingRate = 0;                                        // @144: the current period's rate, from the feed
		Tools::Timestamp NextFundingTimestamp = Tools::Timestamp(0);   // @152: from the feed
		double MarkPrice = 0;                                          // @160: from the feed
		double IndexPrice = 0;                                         // @168: from the feed

		std::unique_ptr<Data::PerpetualSymbology> Symbology() const
		{
			return Perpetual.NewSymbology(InstrumentHeader.Definition);
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = PerpetualHeader;
			static constexpr auto value = glz::object(
				"Symbology", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Symbology>>,
				"InstrumentHeader", &T::InstrumentHeader,
				"Perpetual", &T::Perpetual,
				"FundingRate", &T::FundingRate,
				"NextFundingTimestamp", &T::NextFundingTimestamp,
				"MarkPrice", &T::MarkPrice,
				"IndexPrice", &T::IndexPrice
			);
		};
	};

	static_assert(sizeof(PerpetualHeader) == 176 && offsetof(PerpetualHeader, FundingRate) == 144 && offsetof(PerpetualHeader, IndexPrice) == 168);

	struct LegHeader
	{
		int32_t InstrumentHeaderId = -1; // sibling header id, NOT instrument id
		int32_t Weight = 0;              // the signed ratio: +1 and -1 for a calendar, +2 and -1 for a 2:1 ratio

		struct glaze
		{
			using T = LegHeader;
			static constexpr auto value = glz::object(
				"InstrumentHeaderId", &T::InstrumentHeaderId,
				"Weight", &T::Weight
			);
		};
	};
	static_assert(sizeof(LegHeader) == 8, "LegHeader must be 8 bytes");

	// A spread's row: 184 bytes. Legs may be on other roots, in ratios, and up to six; the catalog names them, the builder resolves
	// them to rows.
	struct LeggedHeader
	{
		Data::InstrumentHeader InstrumentHeader;   // @0
		int32_t LegCount = 0;                      // @128
		uint8_t _reserved0[4] = {};                // @132..@135
		LegHeader Leg0, Leg1, Leg2, Leg3, Leg4, Leg5;   // @136 → 184

		// Live legs, in the name's order. Clamped: LegCount comes from shared memory and a span constructor does no validation.
		std::span<const LegHeader> Legs() const
		{
			return { &Leg0, static_cast<size_t>(std::clamp(LegCount, 0, 6)) };
		}

		// Legs reference sibling headers by id; the context hooks this, like InstrumentDetails.GetLeg.
		static inline std::function<InstrumentHeader256(int32_t)> GetLegHeader;

		std::unique_ptr<Data::SpreadSymbology> Symbology() const;

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = LeggedHeader;
			static constexpr auto value = glz::object(
				"Symbology", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Symbology>>,
				"InstrumentHeader", &T::InstrumentHeader,
				"LegCount", &T::LegCount,
				"Leg0", &T::Leg0,
				"Leg1", &T::Leg1,
				"Leg2", &T::Leg2,
				"Leg3", &T::Leg3,
				"Leg4", &T::Leg4,
				"Leg5", &T::Leg5
			);
		};
	};

	static_assert(sizeof(LeggedHeader) == 184 && offsetof(LeggedHeader, LegCount) == 128 && offsetof(LeggedHeader, Leg0) == 136);

	// Why every accessor is const-safe: rows are read through readonly refs (see C#'s note on InstrumentHeader256)
	struct InstrumentHeader256
	{
		InstrumentHeader256() : Raw{}
		{
		}

		// Why an overlay member for the bands: they sit at the same offset in every type's row
		struct TickBandsOverlay
		{
			uint8_t _typeHeader[Data::TickBands::s_offset];
			Data::TickBands TickBands;
		};

		union {
			InstrumentHeader Base;
			FutureHeader Future;
			OptionHeader Option;
			StockHeader Stock;
			PerpetualHeader Perpetual;
			LeggedHeader Legged;
			TickBandsOverlay _tickBandsOverlay;
			uint8_t Raw[256];
		};

		InstrumentHeader& AsInstrumentHeader()
		{
			return Base;
		}

		const InstrumentHeader& AsInstrumentHeader() const
		{
			return Base;
		}

		// CME charges message efficiency's full weight only for a lead-month outright, a tenth for a back month and for every
		// spread (see Spec.md). Why not AsFuture: it throws for a spread, which is the common answer here, not an error.
		bool IsFrontMonthOutright() const
		{
			return Base.Definition.InstrumentType == InstrumentType::Future && Future.IsFrontMonth;
		}

		// The row's variable tick bands, the same 64 bytes for every type (see TickBands)
		Data::TickBands& TickBands() { return _tickBandsOverlay.TickBands; }
		const Data::TickBands& TickBands() const { return _tickBandsOverlay.TickBands; }

		// Overlay accessors are TYPE-GUARDED: a realtime context holds spreads and unfilled slots
		// too, and reading the wrong overlay is silent garbage, not an error, without the check.
		FutureHeader& AsFuture() { ThrowIfNot(Data::InstrumentType::Future); return Future; }
		const FutureHeader& AsFuture() const { ThrowIfNot(Data::InstrumentType::Future); return Future; }
		OptionHeader& AsOption() { ThrowIfNot(Data::InstrumentType::Option); return Option; }
		const OptionHeader& AsOption() const { ThrowIfNot(Data::InstrumentType::Option); return Option; }
		LeggedHeader& AsLegged() { ThrowIfNot(Data::InstrumentType::Spread); return Legged; }
		const LeggedHeader& AsLegged() const { ThrowIfNot(Data::InstrumentType::Spread); return Legged; }
		StockHeader& AsStock() { ThrowIfNot(Data::InstrumentType::Stock); return Stock; }
		const StockHeader& AsStock() const { ThrowIfNot(Data::InstrumentType::Stock); return Stock; }
		PerpetualHeader& AsPerpetual() { ThrowIfNot(Data::InstrumentType::Perpetual); return Perpetual; }
		const PerpetualHeader& AsPerpetual() const { ThrowIfNot(Data::InstrumentType::Perpetual); return Perpetual; }

		// The name its type's header writes; an Instrument has none.
		std::unique_ptr<Data::Symbology> Symbology() const
		{
			Data::InstrumentType instrumentType = Base.Definition.InstrumentType;
			switch (instrumentType)
			{
				case Data::InstrumentType::Future:
					return AsFuture().Symbology();
				case Data::InstrumentType::Option:
					return AsOption().Symbology();
				case Data::InstrumentType::Spread:
					return AsLegged().Symbology();
				case Data::InstrumentType::Stock:
					return AsStock().Symbology();
				case Data::InstrumentType::Perpetual:
					return AsPerpetual().Symbology();
				case Data::InstrumentType::Forex:
					return Base.Definition.NewForexSymbology();
				case Data::InstrumentType::Index:
					return Base.Definition.NewIndexSymbology();
				default:
					throw std::invalid_argument("InstrumentHeader256.Symbology: type " + Tools::EnumName(instrumentType) + " has no name");
			}
		}

	private:
		void ThrowIfNot(Data::InstrumentType instrumentType) const
		{
			if (Base.Definition.InstrumentType != instrumentType)
				throw std::logic_error("InstrumentHeader256.As: the row is a " + Tools::EnumName(Base.Definition.InstrumentType) + ", must be a " + Tools::EnumName(instrumentType));
		}
	};

	static_assert(sizeof(InstrumentHeader256) == 256, "InstrumentHeader256 size must be 256 bytes");
	static_assert(offsetof(InstrumentHeader256, _tickBandsOverlay) == 0 && offsetof(InstrumentHeader256::TickBandsOverlay, TickBands) == 192);
	static_assert(Tools::PlainOldData<InstrumentHeader256>, "InstrumentHeader256 must be POD");
	static_assert(sizeof(LeggedHeader) <= TickBands::s_offset && sizeof(PerpetualHeader) <= TickBands::s_offset, "every type's header ends before the tick bands");

	// Symbology built from the legs (signed-weight tokens), resolved through the GetLegHeader hook the context installs.
	inline std::unique_ptr<Data::SpreadSymbology> LeggedHeader::Symbology() const
	{
		if (!GetLegHeader)
			throw std::logic_error("LeggedHeader::Symbology: GetLegHeader hook is not installed.");

		std::vector<std::unique_ptr<Data::Symbology>> symbologies;
		std::vector<int32_t> weights;
		for (const LegHeader& legHeader : Legs())
		{
			symbologies.push_back(GetLegHeader(legHeader.InstrumentHeaderId).Symbology());
			weights.push_back(legHeader.Weight);
		}
		return std::make_unique<Data::SpreadSymbology>(InstrumentHeader.Definition.Exchange.ToString(), InstrumentHeader.Definition.Root.ToString(), std::move(symbologies), std::move(weights));
	}

	#pragma pack(pop)

	// A resolved leg for risk decomposition: instrument id + signed weight. 8 bytes, so a full
	// 6-leg view fits in one cache line; ids not Instrument refs - the risk loops only need the id.
	struct InstrumentLeg
	{
		int32_t InstrumentId = -1;
		int32_t Weight = 0;
	};

	class Instrument
	{
	protected:
		Socket::SharedArrayEntry<InstrumentHeader256> _headerEntry;
		Socket::SharedArrayEntry<MarketByPrice64> _mbpEntry;
		std::unique_ptr<Data::Symbology> _symbology;
		double _multiplier = 0;   // one contract in its unit: 5,000 bushels for ZC, 50 for ES, 0.00001 BTC
		double _pointValue = 0;   // what a price move of 1.0 is worth, in Currency (MZC 5, ES 50, ZN 1 000); a tick-size change never moves it
		// This instrument's currency's row in the server's ExchangeRates, handed over at construction: one load, no lookup, per fill.
		Socket::SharedArrayEntry<double> _exchangeRateEntry;

		Instrument(int32_t id, Socket::SharedArrayEntry<InstrumentHeader256> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry)
		: _headerEntry(headerEntry),
		  _mbpEntry(mbpEntry),
		  _exchangeRateEntry(exchangeRateEntry),
		  InstrumentId(id),
		  TickDecimals(Tools::GetNumberOfDecimalPlaces(TickSize()))
		{
			_legs = { InstrumentLeg{ id, 1 } };
			_quote.TickSize = TickSize();
			_symbology = headerEntry.GetReadonlyRef().Symbology();
			_multiplier = Header().Definition.Multiplier;
			_pointValue = Header().Definition.PointValue;   // Why at construction: profit reads it per fill, and it never changes for a contract
		}

		// Legs view for risk decomposition: an outright is its own single leg (weight +1); a
		// Spread overwrites with its resolved legs. Frozen at construction - header identity is
		// immutable, same invariant as the symbology.
		std::vector<InstrumentLeg> _legs;

	public:
		std::span<const InstrumentLeg> Legs() const { return _legs; }
		// > 1: every instrument is its own single leg (base ctor); legged means legs BEYOND itself.
		bool IsLegged() const { return _legs.size() > 1; }

		// Raised on TRANSITIONS only. The duplicate filter compares against this private mirror,
		// NOT the header row: the server writes the row before the tick reaches the ring, so a
		// row-based guard never fires. Header().TradingStatus stays the any-time read.
		std::function<void(const Data::TradingStatusUpdate&)> TradingStatusUpdateEvent;

		// --- One strategy run per ReadSocket pass (see Spec.md / 2026-09-14 report) ---
		// Phase 2 events: QuoteChanged fires on a NET change against the START of the pass (a
		// quote that moves and moves back within one pass is not a change); MarketByPriceChanged
		// fires once per pass for any touched book. Per-delta consumers stay in phase 1
		// (MarketByPriceDelta, with the delta the book was folded with).
		std::function<void()> QuoteChanged;
		std::function<void()> MarketByPriceChanged;
		std::function<void(const Data::MarketByPrice& delta, std::span<const uint8_t> bytes)> MarketByPriceDelta;
		std::function<void(const Data::Tick&)> GenericTickChanged;

		// A generic tick from the feed: a trading status first moves this instrument's own; every one then goes to GenericTickChanged.
		void OnGenericTick(const Data::Tick& tick)
		{
			if (tick.TickHeader.GenericTickType == Data::GenericTickType::TradingStatus)
				OnTradingStatusUpdate(tick.As<Data::TradingStatusUpdate>());
			if (GenericTickChanged)
				GenericTickChanged(tick);
		}

		// Phase 1 of a ReadSocket pass, per delta: fold into the image, fire only the per-delta consumers (see Spec.md).
		void ApplyMarketByPriceDelta(const Data::MarketByPrice& delta, std::span<const uint8_t> bytes)
		{
			if (!_isDirty)
			{
				_quoteAtPassStart = _quote;
				_isDirty = true;
			}
			const Data::MarketByPrice64& mbp64 = MarketByPriceRef();
			_quote.Bid = mbp64.BidsCount() > 0 ? mbp64.BestBid() : Level{};
			_quote.Ask = mbp64.AsksCount() > 0 ? mbp64.BestAsk() : Level{};
			_isQuoteValid = mbp64.BidsCount() > 0 && mbp64.AsksCount() > 0;
			if (MarketByPriceDelta)
				MarketByPriceDelta(delta, bytes);
		}

		// Phase 2, once per pass.
		void RaiseChanged()
		{
			_isDirty = false;
			bool quoteChanged = _quote.Bid.Ticks != _quoteAtPassStart.Bid.Ticks
				|| _quote.Bid.Quantity != _quoteAtPassStart.Bid.Quantity
				|| _quote.Ask.Ticks != _quoteAtPassStart.Ask.Ticks
				|| _quote.Ask.Quantity != _quoteAtPassStart.Ask.Quantity;
			if (quoteChanged && QuoteChanged)
				QuoteChanged();
			if (MarketByPriceChanged)
				MarketByPriceChanged();
		}

	private:
		void OnTradingStatusUpdate(const Data::TradingStatusUpdate& tradingStatusUpdate)
		{
			if (_tradingStatus != tradingStatusUpdate.TradingStatus)
			{
				_tradingStatus = tradingStatusUpdate.TradingStatus;
				if (TradingStatusUpdateEvent)
					TradingStatusUpdateEvent(tradingStatusUpdate);
			}
		}

	private:
		Data::TradingStatus _tradingStatus = Data::TradingStatus::Unknown;
		Data::Quote _quote = {};
		Data::Quote _quoteAtPassStart = {};
		bool _isDirty = false;
		bool _isQuoteValid = false;

	public:

		const int32_t InstrumentId;
		const int32_t TickDecimals;

		double Multiplier() const { return _multiplier; }
		double PointValue() const { return _pointValue; }

		Data::Symbology& Symbology() const { return *_symbology; }

		virtual ~Instrument() = default;

		const InstrumentHeader& Header() const
		{
			return _headerEntry.GetReadonlyRef().AsInstrumentHeader();
		}

		const InstrumentDefinition& Definition() const
		{
			return Header().Definition;
		}

		Data::InstrumentType InstrumentType() const
		{
			return Header().Definition.InstrumentType;
		}

		int32_t ProductGroupId() const
		{
			return Header().ProductGroupId;
		}

		MarketByPrice64 MarketByPriceCopy()
		{
			return _mbpEntry.Read();
		}

		uint64_t MarketByPriceSeq()
		{
			return _mbpEntry.GetSeq();
		}

		const MarketByPrice64& MarketByPriceRef()
		{
			return _mbpEntry.GetReadonlyRef();
		}

		double InverseTickSize() const
		{
			return Header().InverseTickSize;
		}

		double TickSize() const
		{
			return Header().TickSize;
		}

		std::string Symbol() const
		{
			return Symbology().Symbol();
		}

		std::string ShortSymbol() const
		{
			return Symbology().ShortSymbol();
		}

		std::string Exchange() const
		{
			return Symbology().Exchange();
		}

		std::string Root() const
		{
			return Symbology().Root();
		}

		double GetProfit(double buyPrice, double sellPrice, int32_t quantity) const
		{
			if (quantity == 0)
				return 0.0;

			return GetValue(sellPrice - buyPrice) * quantity;
		}

		// A price move of 1.0 in dollars: the point value times its currency's rate. The rate is read live, never cached: a GUI open for a
		// week must see a new rate, and every profit figure in the system is USD whatever the contract quotes in (see Spec.md).
		double UsdPointValue() const
		{
			return PointValue() * _exchangeRateEntry.GetReadonlyRef();
		}

		// The exchange fee for a fill of this type: the maker's for a passive fill, the taker's for every other (an auction fill pays
		// the taker's). Negative is a rebate. Why a template: FillType is Execution's, which includes this header.
		template <typename TFillType>
		const Fee& GetExchangeFee(TFillType fillType) const
		{
			return fillType == TFillType::Maker ? Header().ExchangeMakerFee : Header().ExchangeTakerFee;
		}

		// The tradable step at this price, in grid ticks: 1 on a fixed grid, the variable tick rule's band otherwise (see TickBands)
		int32_t GetStepTicks(int32_t priceTicks) const
		{
			return _headerEntry.GetReadonlyRef().TickBands().GetStepTicks(priceTicks);
		}

		// What CME's message-efficiency weight turns on: false for a spread and for a back month (see InstrumentHeader256).
		bool IsFrontMonthOutright() const
		{
			return _headerEntry.GetReadonlyRef().IsFrontMonthOutright();
		}

		double GetValue(double price) const
		{
			return price * UsdPointValue();
		}

		double TicksToPrice(int32_t ticks) const
		{
			return ticks * TickSize();
		}

		int32_t RoundToTicks(double price) const
		{
			return Tools::RoundToInt(price * InverseTickSize());
		}

		double RoundPrice(double price)
		{
			return RoundToTicks(price) * TickSize();
		}

		int32_t FloorToTicks(double price) const
		{
			return Tools::FloorToInt(price * InverseTickSize());
		}

		double FloorPrice(double price) const
		{
			return FloorToTicks(price) * TickSize();
		}

		int32_t CeilingToTicks(double price) const
		{
			return Tools::CeilingToInt(price * InverseTickSize());
		}

		double CeilingPrice(double price) const
		{
			return CeilingToTicks(price) * TickSize();
		}

		bool TryGetQuote(Quote& quote)
		{
			if (Header().TradingStatus != TradingStatus::Open)
			{
				quote = {};
				return false;
			}

			if (_isQuoteValid)
			{
				quote = _quote;
				return true;
			}

			while (true)
			{
				uint64_t seq0 = _mbpEntry.GetSeq();

				if (Socket::Protocol::IsWriteInProgress(seq0))
				{
					_mm_pause();
					continue;
				}

				const MarketByPrice64& mbp = MarketByPriceRef();

                // Session state IS the exchange's TradingStatus; Unknown counts as closed, so an
                // instrument whose status was never published has no quote (see Spec.md).
                if (Header().TradingStatus != TradingStatus::Open)
                {
                    quote = {};
                    return false;
                }

				if (mbp.BidsCount() == 0 || mbp.AsksCount() == 0)
				{
                    uint64_t seq1 = _mbpEntry.GetSeq();
                    if (seq0 == seq1)
                    {
                        quote = {};
                        return false;
                    }
					continue;
				}

				quote = Quote
				{
				   .TickSize = TickSize(),
				   .Bid = mbp.BestBid(),
				   .Ask = mbp.BestAsk(),
				};

				uint64_t seq1 = _mbpEntry.GetSeq();

				if (seq0 == seq1)
					return true;
			}
		}

		std::string ToString() const
		{
			return "Instrument " + std::to_string(InstrumentId) + " " + Symbology().ToString();
		}
	};

	// === FUTURE ===
	// A future: a contract month of a root. Its name is its contract month, which never moves; when it stops trading and when a
	// holder must be flat are dates on its header (see Spec.md "Instrument definitions"). Read on any thread; cold to build.
	class Future final : public Instrument
	{
	public:
		Future(int32_t id, Socket::SharedArrayEntry<Data::FutureHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader256>(), mbpEntry, exchangeRateEntry)
		{
		}

		const Data::FutureHeader& FutureHeader() const
		{
			return _headerEntry.GetReadonlyRef().AsFuture();
		}

		Data::ContractPeriod Contract() const { return FutureHeader().Future.Contract; }
		Tools::Timestamp LastTradeTimestamp() const { return FutureHeader().Future.LastTradeTimestamp; }
		Tools::Timestamp FirstPositionTimestamp() const { return FutureHeader().Future.FirstPositionTimestamp; }

		Tools::Timestamp FlatByTimestamp() const { return FutureHeader().Future.FlatByTimestamp(); }
	};

	// === OPTION ===
	// An option on a future, a stock or an index; its header names the underlying's row. Cold to build.
	class Option final : public Instrument
	{
	public:
		Option(int32_t id, Socket::SharedArrayEntry<Data::OptionHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader256>(), mbpEntry, exchangeRateEntry)
		{
		}

		const Data::OptionHeader& OptionHeader() const
		{
			return _headerEntry.GetReadonlyRef().AsOption();
		}

		Data::ContractPeriod Contract() const { return OptionHeader().Option.Contract; }
		Data::OptionType OptionType() const { return OptionHeader().Option.OptionType; }
		double StrikePrice() const { return OptionHeader().Option.StrikePrice; }
		Tools::Timestamp LastTradeTimestamp() const { return OptionHeader().Option.LastTradeTimestamp; }
	};

	// === STOCK ===
	// A stock: one instrument whatever venue it trades on; a tick or an order names its venue (see Spec.md "Venues"). Cold to build.
	class Stock final : public Instrument
	{
	public:
		Stock(int32_t id, Socket::SharedArrayEntry<Data::StockHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader256>(), mbpEntry, exchangeRateEntry)
		{
		}

		const Data::StockHeader& StockHeader() const
		{
			return _headerEntry.GetReadonlyRef().AsStock();
		}
	};

	// === INDEX ===
	// An index: prices only, never traded, so it has no point value. Cold to build.
	class Index final : public Instrument
	{
	public:
		Index(int32_t id, Socket::SharedArrayEntry<InstrumentHeader256> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry, mbpEntry, exchangeRateEntry)
		{
		}
	};

	// === FOREX ===
	// A currency pair, fiat or crypto spot: its pair is its Root ("BTC-USDT"), its quote its Currency. Cold to build.
	class Forex final : public Instrument
	{
	public:
		Forex(int32_t id, Socket::SharedArrayEntry<InstrumentHeader256> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry, mbpEntry, exchangeRateEntry)
		{
		}
	};

	// === PERPETUAL ===
	// A perpetual swap: a future that never expires and pays funding instead. Linear only; the server refuses an inverse one. Cold to build.
	class Perpetual final : public Instrument
	{
	public:
		Perpetual(int32_t id, Socket::SharedArrayEntry<Data::PerpetualHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader256>(), mbpEntry, exchangeRateEntry)
		{
		}

		const Data::PerpetualHeader& PerpetualHeader() const
		{
			return _headerEntry.GetReadonlyRef().AsPerpetual();
		}
	};

	// === SPREAD ===
	// A spread of up to six legs, in ratios and across roots; each leg is resolved to its instrument at construction. A spread is
	// imaginary: economically the position IS its legs, so risk, positions and P&L live on the legs. Cold to build.
	class Spread final : public Instrument
	{
	private:
		std::vector<const Instrument*> _legInstruments;   // in the legs' order; owned by the context, which outlives the spread

		const Instrument& FindLeg(bool isLong) const
		{
			for (size_t legIndex = 0; legIndex < _legs.size(); legIndex++)
				if (isLong ? _legs[legIndex].Weight > 0 : _legs[legIndex].Weight < 0)
					return *_legInstruments[legIndex];
			throw std::out_of_range("Index was outside the bounds of the array.");   // C#'s Array.FindIndex -1 as an index
		}

	public:
		Spread(int32_t id, Socket::SharedArrayEntry<Data::LeggedHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry, std::vector<const Instrument*> legInstruments) : Instrument(id, headerEntry.Cast<Data::InstrumentHeader256>(), mbpEntry, exchangeRateEntry), _legInstruments(std::move(legInstruments))
		{
			// Step 1: the legs as the risk loops read them, with the header's own weights
			std::span<const LegHeader> legHeaders = Legged().Legs();
			_legs.assign(legHeaders.size(), InstrumentLeg{});
			for (size_t legIndex = 0; legIndex < legHeaders.size(); legIndex++)
				_legs[legIndex] = InstrumentLeg{ _legInstruments.at(legIndex)->InstrumentId, legHeaders[legIndex].Weight };
		}

		std::span<const Instrument* const> LegInstruments() const
		{
			return _legInstruments;
		}

		// A two-leg spread's bought leg
		const Instrument& Long() const
		{
			return FindLeg(true);
		}

		// Its sold leg
		const Instrument& Short() const
		{
			return FindLeg(false);
		}

		const Data::LeggedHeader& Legged() const
		{
			return _headerEntry.GetReadonlyRef().AsLegged();
		}
	};
}
