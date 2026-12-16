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
#include <cstring>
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
	// published in the CoreGroups shared array (see Provider::CoreGroup). InstrumentState.CoreGroupId
	// stays the numeric key.

	// TradingStatus lives in GenericTick.hpp now (it rides the instrument data ring as a generic tick).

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

	// C#'s decimal, as far as InverseAsDecimal needs it: Mantissa / 10^Scale with a 96-bit mantissa and a scale of 0 to 28. Each
	// step ports .NET 10's own code (dotnet/runtime, System.Private.CoreLib/src/System/Decimal.DecCalc.cs), not the exact
	// arithmetic it approximates, so the double at the end is C#'s bit for bit. Cold: instrument setup only.
	__extension__ typedef unsigned __int128 UInt128;   // Why __extension__: -Wpedantic refuses __int128; a decimal's 96 bits need it

	struct DotNetDecimal
	{
		UInt128 Mantissa = 0;   // below 2^96
		int32_t Scale = 0;      // 0 to 28 decimals
		bool IsNegative = false;

		static constexpr int32_t s_maxScale = 28;   // DEC_SCALE_MAX
		static constexpr UInt128 s_twoToThe96 = static_cast<UInt128>(1) << 96;
		static constexpr uint64_t s_powers10[] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000, 10000000000, 100000000000, 1000000000000, 10000000000000, 100000000000000 };
		static constexpr double s_doublePowers10[] = { 1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22, 1e23, 1e24, 1e25, 1e26, 1e27, 1e28 };   // DoublePowers10, as far as a scale goes

		[[noreturn]] static void ThrowOverflow()
		{
			throw std::overflow_error("Value was either too large or too small for a Decimal.");
		}

		// (decimal)value, .NET's VarDecFromR8: 15 significant digits, found by scaling in doubles (a rounded multiply by a
		// rounded power of 10), so not always the correctly rounded 15 digits; then trailing zeros out, never below scale 0.
		static DotNetDecimal FromDouble(double value)
		{
			uint64_t bits;
			std::memcpy(&bits, &value, sizeof(bits));
			int32_t exponent = static_cast<int32_t>((bits >> 52) & 0x7FF) - 1022;   // GetExponent - DBLBIAS: value < 2^exponent
			if (exponent < -94)   // Why: below 2^-95 even 10^28 cannot lift it to 0.5; zeros and subnormals land here, unsigned
				return {};
			if (exponent > 96)    // 2^96 and up, infinities and NaNs
				ThrowOverflow();
			double scaled = std::fabs(value);
			int32_t power = 14 - ((exponent * 19728) >> 16);   // 14 - floor(exponent * log10(2)), 19728 = log10(2) * 2^16
			if (power >= 0)
			{
				power = std::min(power, s_maxScale);
				scaled *= s_doublePowers10[power];
			}
			else if (power != -1 || scaled >= 1e15)
				scaled /= s_doublePowers10[-power];
			else
				power = 0;
			if (scaled < 1e14 && power < s_maxScale)
			{
				scaled *= 10;
				power++;
			}
			uint64_t mantissa = static_cast<uint64_t>(scaled);   // Math.Round: to the nearest integer, half to even
			double fraction = scaled - static_cast<double>(mantissa);
			if (fraction > 0.5 || (fraction == 0.5 && (mantissa & 1) != 0))
				mantissa++;
			if (mantissa == 0)
				return {};
			if (power < 0)   // 10^15 or more: an integer at scale 0
			{
				UInt128 integer = static_cast<UInt128>(mantissa) * s_powers10[-power];
				if (integer >= s_twoToThe96)   // UInt64x64To128's check; nothing below 2^96 reaches it
					ThrowOverflow();
				return { integer, 0, value < 0 };
			}
			int32_t removable = std::min(power, 14);   // Why 8, 4, 2 then 1, once each: .NET's order, which can stop short of zero
			for (int32_t digits : { 8, 4, 2, 1 })
				if (removable >= digits && mantissa % s_powers10[digits] == 0)
				{
					mantissa /= s_powers10[digits];
					power -= digits;
					removable -= digits;
				}
			return { mantissa, power, value < 0 };
		}

		// SearchScale: the most digits, 9 at most and never past scale 28, the quotient can take and still fit 96 bits. .NET
		// searches a table on the quotient's top 32 bits; the answer is this one.
		static int32_t SearchScale(UInt128 quotient, int32_t scale)
		{
			int32_t digits = std::min(9, s_maxScale - scale);
			while (digits > 0 && quotient * s_powers10[digits] >= s_twoToThe96)
				digits--;
			if (digits < 9 && digits + scale < 0)   // Why not at 9: .NET returns 9 before its check, and the next pass makes up the rest
				ThrowOverflow();
			return digits;
		}

		// OverflowUnscale: the quotient passed 96 bits, so one digit fewer, rounded half to even with the remainder as sticky bit.
		static int32_t OverflowUnscale(UInt128& quotient, int32_t scale, bool sticky)
		{
			if (--scale < 0)
				ThrowOverflow();
			UInt128 lastDigit = quotient % 10;
			quotient /= 10;
			if (lastDigit > 5 || (lastDigit == 5 && (sticky || (quotient & 1) != 0)))
				quotient++;
			return scale;
		}

		// dividend / divisor, .NET's VarDecDiv: the quotient at scale dividend.Scale - divisor.Scale, then up to 9 digits at a
		// time while it is inexact, fits 96 bits and is short of scale 28; the last digit rounded half to even. A quotient that was
		// ever inexact loses its trailing zeros (Unscale); an exact one keeps its scale.
		static DotNetDecimal Divide(DotNetDecimal dividend, DotNetDecimal divisor)
		{
			if (divisor.Mantissa == 0)
				throw std::domain_error("Attempted to divide by zero.");
			int32_t scale = dividend.Scale - divisor.Scale;
			UInt128 quotient = dividend.Mantissa / divisor.Mantissa;
			UInt128 remainder = dividend.Mantissa % divisor.Mantissa;
			bool unscale = false;
			while (true)
			{
				int32_t digits;
				if (remainder == 0)
				{
					if (scale >= 0)
						break;
					digits = std::min(9, -scale);   // exact, but below scale 0: up to it
				}
				else
				{
					unscale = true;
					if (scale == s_maxScale || (digits = SearchScale(quotient, scale)) == 0)
					{
						if (remainder * 2 > divisor.Mantissa || (remainder * 2 == divisor.Mantissa && (quotient & 1) != 0))
							if (++quotient == s_twoToThe96)
								scale = OverflowUnscale(quotient, scale, true);
						break;
					}
				}
				scale += digits;
				quotient *= s_powers10[digits];
				if (quotient >= s_twoToThe96)   // IncreaseScale
					ThrowOverflow();
				remainder *= s_powers10[digits];
				quotient += remainder / divisor.Mantissa;
				remainder %= divisor.Mantissa;
				if (quotient >= s_twoToThe96)   // Add32To96 carried out of 96 bits
				{
					scale = OverflowUnscale(quotient, scale, remainder != 0);
					break;
				}
			}
			if (unscale)
			{
				while (scale >= 8 && quotient % s_powers10[8] == 0)
				{
					quotient /= s_powers10[8];
					scale -= 8;
				}
				for (int32_t digits : { 4, 2, 1 })
					if (scale >= digits && quotient % s_powers10[digits] == 0)
					{
						quotient /= s_powers10[digits];
						scale -= digits;
					}
			}
			return { quotient, scale, dividend.IsNegative != divisor.IsNegative };
		}

		// (double)decimal, .NET's VarR8FromDec: (low 64 bits + high 32 bits * 2^64) / 10^Scale in doubles, two roundings, so not
		// always the double nearest the decimal.
		double ToDouble() const
		{
			double result = (static_cast<double>(static_cast<uint64_t>(Mantissa)) + static_cast<double>(static_cast<uint32_t>(Mantissa >> 64)) * 1.8446744073709552e+019) / s_doublePowers10[Scale];
			return IsNegative ? -result : result;
		}
	};

	// C#'s (double)(1.0m / (decimal)tickSize), the inverse SetTickSize writes: exact in decimal, so RoundToTicks agrees with the
	// grid, and the same double on both sides, exceptions included (OverflowException as std::overflow_error, DivideByZeroException
	// as std::domain_error).
	inline double InverseAsDecimal(double value)
	{
		static constexpr DotNetDecimal s_one = { 10, 1, false };   // 1.0m: C# keeps the literal's one decimal
		return DotNetDecimal::Divide(s_one, DotNetDecimal::FromDouble(value)).ToDouble();
	}

	// The facts every instrument has, owned by the catalog: the catalog record holds this struct and the row holds the same struct
	// as its first 64 bytes, so each is defined once, and nothing that changes after listing, nothing the server stamps and nothing
	// derived is in it (see Spec.md "Instrument definitions"). Its first byte is the row's type. 64 bytes. C# Data/Instrument.cs
	// InstrumentDefinition.
	struct InstrumentDefinition
	{
		// @0: the type; the file's "InstrumentType". Why a union: C# reads the header's type through an InstrumentType property
		union
		{
			Data::Header<Data::InstrumentType> Header = Data::Header<Data::InstrumentType>(Data::InstrumentType::Instrument);
			Data::InstrumentType InstrumentType;
		};
		Data::Currency Currency{};               // @4: what the contract is valued and paid in: a pair's quote, an inverse perpetual's base; USD when unstamped
		Data::TickRuleType TickRuleType{};       // @5: CME's variable tick rule, whose bands the server's TickBands holds; None for a fixed grid
		uint8_t _reserved0[2] = {};              // @6..@7
		Tools::String8 Exchange;                 // @8: the MIC (XCME, XNYM), or a fixed code where there is none (EQUS, BINANCE)
		Tools::String8 Root;                     // @16: the product: ES, the option product EW1, a stock's ticker, an index's code, a pair BTC-USDT
		Tools::String8 ProductGroupRoot;         // @24: the group CME counts message efficiency under (MDP3 SecurityGroup, tag 1151): ZC, SNVDA
		int32_t ExchangeInstrumentId = 0;        // @32: the venue's own id; reused across years, never a catalog key (-1 none)
		uint8_t _reserved1[4] = {};              // @36..@39
		double PointValue = 0;                   // @40: what a price move of 1.0 is worth, in Currency, on one contract (ES 50, ZC 50, BTC-USDT 0.00001)
		double Multiplier = 0;                   // @48: one contract in its unit: 50 for ES, 5,000 bushels for ZC, 0.00001 BTC, 1,000,000 EUR, 1 share
		double DisplayFactor = 0;                // @56: CME's display factor (tag 9787), which the C++ CME server reads; ends @63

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

	static_assert(sizeof(InstrumentDefinition) == 64 && offsetof(InstrumentDefinition, Currency) == 4 && offsetof(InstrumentDefinition, TickRuleType) == 5);
	static_assert(offsetof(InstrumentDefinition, Exchange) == 8 && offsetof(InstrumentDefinition, Root) == 16 && offsetof(InstrumentDefinition, ProductGroupRoot) == 24);
	static_assert(offsetof(InstrumentDefinition, ExchangeInstrumentId) == 32 && offsetof(InstrumentDefinition, PointValue) == 40 && offsetof(InstrumentDefinition, Multiplier) == 48 && offsetof(InstrumentDefinition, DisplayFactor) == 56);

	// What the server allocates or the feed moves on every row, @128: its ids, CoreGroup, trading status and price band, the price
	// grid now and the fees. A value that changes over a contract's life holds its current value here: the tick size from a TickSize
	// generic tick (the catalog has the listing value); live, the C++ server sets it from CME. Each type's own run-time fields follow
	// it @200 (see Spec.md "Instrument rows"). 72 bytes. C# Data/Instrument.cs InstrumentState.
	struct InstrumentState
	{
		int32_t InstrumentHeaderId = 0;             // @0 (row @128): its row; the server's
		int32_t InstrumentId = 0;                   // @4: -1 until a client allocates it
		uint8_t CoreGroupId = 0;                    // @8
		Data::TradingStatus TradingStatus{};        // @9
		int8_t ProductGroupId = 0;                  // @10: its row in <server>/MessageEfficiency, set by the server at allocation; -1 until then
		bool IsImpliedMatching = false;             // @11: the exchange makes implied prices in this book now; false until the feed says. Server only
		int32_t UpperTicksBound = std::numeric_limits<int32_t>::max();   // @12: the exchange's daily price band now, in grid ticks: nothing trades above it; INT32_MAX none. Server only (see Spec.md "Generic ticks")
		int32_t LowerTicksBound = std::numeric_limits<int32_t>::min();   // @16: nothing trades below it; INT32_MIN none. Server only
		Tools::Timestamp TradingStatusTimestamp = Tools::Timestamp(0);   // @20: exchange time TradingStatus last changed; MinValue never. Server only, written before TradingStatus
		double TickSize = 0;                        // @28: the price grid now: the catalog's listing value, moved by a TickSize generic tick (see Spec.md "No schedule")
		double InverseTickSize = 0;                 // @36: 1 / TickSize, written with it by SetTickSize only
		Fee ExchangeMakerFee;                       // @44: the exchange's fee when our order was the passive one. The server's Fees file
		Fee ExchangeTakerFee;                       // @53: the exchange's fee when our order took liquidity
		Fee ClearingFee;                            // @62: the clearing fee; ends @70
		uint8_t _reserved0 = 0;                     // @71

		// Moves the price grid: TickSize and its inverse together, the inverse exact in decimal so RoundToTicks agrees with the grid.
		void SetTickSize(double tickSize)
		{
			TickSize = tickSize;
			InverseTickSize = InverseAsDecimal(tickSize);
		}

		// The grid tick nearest this price.
		int32_t RoundToTicks(double price) const { return static_cast<int32_t>(Tools::RoundToInt(price * InverseTickSize)); }

		struct glaze
		{
			using T = InstrumentState;
			static constexpr auto value = glz::object(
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

	static_assert(sizeof(InstrumentState) == 72, "InstrumentState size must be 72 bytes");
	static_assert(offsetof(InstrumentState, InstrumentId) == 4 && offsetof(InstrumentState, CoreGroupId) == 8 && offsetof(InstrumentState, TradingStatus) == 9 && offsetof(InstrumentState, ProductGroupId) == 10);
	static_assert(offsetof(InstrumentState, IsImpliedMatching) == 11 && offsetof(InstrumentState, UpperTicksBound) == 12 && offsetof(InstrumentState, LowerTicksBound) == 16);
	static_assert(offsetof(InstrumentState, TradingStatusTimestamp) == 20 && offsetof(InstrumentState, TickSize) == 28 && offsetof(InstrumentState, InverseTickSize) == 36);
	static_assert(offsetof(InstrumentState, ExchangeMakerFee) == 44 && offsetof(InstrumentState, ExchangeTakerFee) == 53 && offsetof(InstrumentState, ClearingFee) == 62);

	// A future's own facts, owned by the catalog. 64 bytes: every type's own definition takes the row's @64-@127.
	struct FutureDefinition
	{
		Tools::Timestamp LastTradeTimestamp = Tools::Timestamp(0);       // @0: when it stops trading (CME event type 7); it can move, so it is never in the name
		Tools::Timestamp FirstPositionTimestamp = Tools::Timestamp(0);   // @8: the open of its first position (intention) day; MinValue when there is none (cash-settled)
		Data::ContractPeriod Contract;                                  // @16: its own period (CME tag 200): a month, or the day of a daily or weekly; the name's contract part
		Data::SettlementType SettlementType{};                          // @24
		Data::AssetClass AssetClass{};                                  // @25: what it trades in (CME tag 462)
		uint8_t _reserved0[38] = {};                                    // @26..@63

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

	static_assert(sizeof(FutureDefinition) == 64 && offsetof(FutureDefinition, Contract) == 16 && offsetof(FutureDefinition, SettlementType) == 24 && offsetof(FutureDefinition, AssetClass) == 25);

	// An option's own facts, owned by the catalog. 64 bytes.
	struct OptionDefinition
	{
		double StrikePrice = 0;                                      // @0: exact, in the underlying's price units; may be negative
		Tools::Timestamp LastTradeTimestamp = Tools::Timestamp(0);   // @8: its expiry
		Data::ContractPeriod Contract;                              // @16: its own period (CME tag 200): a month, a week ("2026-12w1"), or an expiry day (OPRA)
		Data::OptionType OptionType{};                              // @24
		Data::ExerciseType ExerciseType{};                          // @25
		Data::SettlementType SettlementType{};                      // @26
		Data::AssetClass AssetClass{};                              // @27: CME tag 462, or its underlying's where CME gives none
		uint8_t _reserved0[36] = {};                                // @28..@63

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

	static_assert(sizeof(OptionDefinition) == 64 && offsetof(OptionDefinition, Contract) == 16 && offsetof(OptionDefinition, OptionType) == 24 && offsetof(OptionDefinition, SettlementType) == 26 && offsetof(OptionDefinition, AssetClass) == 27);

	// A stock's own facts, owned by the catalog. 64 bytes.
	struct StockDefinition
	{
		Tools::String16 Isin;                                 // @0: survives a ticker change; empty when the source has none
		Tools::String8 PrimaryExchange;                       // @16: the MIC of its primary exchange (XNAS, XNYS)
		Tools::Timestamp ListingDate = Tools::Timestamp(0);   // @24: set only on a ticker reused by a later company, and then part of its name; MinValue otherwise
		int32_t RoundLotSize = 0;                             // @32
		uint8_t _reserved0[28] = {};                          // @36..@63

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

	static_assert(sizeof(StockDefinition) == 64 && offsetof(StockDefinition, ListingDate) == 24 && offsetof(StockDefinition, RoundLotSize) == 32);

	// A perpetual swap's own facts, owned by the catalog: its pair is its Root, what it pays in its Currency. 64 bytes.
	struct PerpetualDefinition
	{
		Tools::Duration FundingInterval;   // @0: how often funding is paid (8 hours)
		bool IsInverse = false;            // @8: profit paid in the base asset, which is then Definition.Currency; not supported yet
		uint8_t _reserved0[55] = {};       // @9..@63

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

	static_assert(sizeof(PerpetualDefinition) == 64 && offsetof(PerpetualDefinition, IsInverse) == 8);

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

	// One variable tick rule's bands as its file states them: <server>/TickRules/<rule>.tickrule, static JSON the server loads at
	// startup (see Spec.md "Tick bands"). Cold path. C# Data/Instrument.cs TickRule.
	struct TickRule
	{
		static constexpr int32_t s_capacity = 256;   // the server's TickBands rows: one per TickRuleType value

		Data::TickRuleType TickRuleType{};
		std::vector<TickBand> TickBands;   // lowest first, in grid ticks of the rule's finest step

		struct glaze
		{
			using T = TickRule;
			static constexpr auto value = glz::object(
				"TickRuleType", &T::TickRuleType,
				"TickBands", &T::TickBands
			);
		};
	};

	// The bands of a variable tick rule (CME tag 6350), lowest first: up to 8, since a rule's levels can mirror around zero (CME
	// rules 17 and 18 have four levels a side from 2026-06-28). One per rule, shared by every instrument on it: the server's
	// TickBands, indexed by TickRuleType (see Spec.md "Tick bands"). Empty for a fixed grid. Read on the hot path.
	struct TickBands
	{
		static constexpr int32_t s_capacity = 8;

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

		// The bands as a rule's file states them, checked: at most eight, ascending, every step at least one grid tick. Throws otherwise.
		static TickBands FromBands(std::span<const TickBand> tickBands)
		{
			// Step 1: the file's bands must fit and make sense
			if (tickBands.size() > static_cast<size_t>(s_capacity))
				throw std::invalid_argument("TickBands.FromBands: " + std::to_string(tickBands.size()) + " bands, must be " + std::to_string(s_capacity) + " or fewer; widen TickBands");
			for (size_t bandIndex = 0; bandIndex < tickBands.size(); bandIndex++)
			{
				bool isAscending = bandIndex == 0 || tickBands[bandIndex].FromTicks > tickBands[bandIndex - 1].FromTicks;
				if (!isAscending || tickBands[bandIndex].StepTicks < 1)
					throw std::invalid_argument("TickBands.FromBands: band " + std::to_string(bandIndex) + " from " + std::to_string(tickBands[bandIndex].FromTicks) + " step " + std::to_string(tickBands[bandIndex].StepTicks) + ", must start above the band before it with a step of 1 or more ticks; correct the rule's .tickrule file");
			}

			// Step 2: copy them in, the rest of the slots left empty
			TickBands result;
			std::copy(tickBands.begin(), tickBands.end(), result._bands);
			return result;
		}
	};

	static_assert(sizeof(TickBands) == 64 && Tools::PlainOldData<TickBands>);

	struct InstrumentHeader;

	// A future's row: 201 bytes of the 256.
	struct FutureHeader
	{
		InstrumentDefinition Definition;   // @0
		FutureDefinition Future;           // @64: the catalog's
		InstrumentState State;             // @128
		bool IsFrontMonth = false;         // @200: live from CME's lead-month list

		// Why zeros: C#'s FutureHeader has no constructor, so its new() is all zeros, its definition's type and its band's bounds included
		FutureHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(FutureHeader));
		}

		std::unique_ptr<Data::FutureSymbology> Symbology() const
		{
			return Future.NewSymbology(Definition);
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
				"Definition", &T::Definition,
				"Future", &T::Future,
				"State", &T::State,
				"IsFrontMonth", &T::IsFrontMonth
			);
		};
	};

	static_assert(sizeof(FutureHeader) == 201 && offsetof(FutureHeader, Future) == 64 && offsetof(FutureHeader, State) == 128 && offsetof(FutureHeader, IsFrontMonth) == 200);

	// An option's row: 204 bytes of the 256.
	struct OptionHeader
	{
		InstrumentDefinition Definition;              // @0
		OptionDefinition Option;                      // @64: the catalog's
		InstrumentState State;                        // @128
		int32_t UnderlyingInstrumentHeaderId = 0;     // @200: the underlying's row (a future, a stock or an index), resolved by name when the row is built; -1 none

		// Why zeros: C#'s OptionHeader has no constructor, so its new() is all zeros, its definition's type and its band's bounds included
		OptionHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(OptionHeader));
		}

		std::unique_ptr<Data::OptionSymbology> Symbology() const
		{
			return Option.NewSymbology(Definition);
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
				"Definition", &T::Definition,
				"Option", &T::Option,
				"State", &T::State,
				"UnderlyingInstrumentHeaderId", &T::UnderlyingInstrumentHeaderId
			);
		};
	};

	static_assert(sizeof(OptionHeader) == 204 && offsetof(OptionHeader, Option) == 64 && offsetof(OptionHeader, State) == 128 && offsetof(OptionHeader, UnderlyingInstrumentHeaderId) == 200);

	// A stock's row: 201 bytes of the 256.
	struct StockHeader
	{
		InstrumentDefinition Definition;   // @0
		StockDefinition Stock;             // @64: the catalog's
		InstrumentState State;             // @128
		Data::ShortSaleStatus ShortSaleStatus = Data::ShortSaleStatus::Unknown;   // @200: Unknown until the feed says (see Spec.md "Generic ticks"). Server only

		// Why zeros: C#'s StockHeader has no constructor, so its new() is all zeros, its definition's type and its band's bounds included
		StockHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(StockHeader));
		}

		std::unique_ptr<Data::StockSymbology> Symbology() const
		{
			return Stock.NewSymbology(Definition);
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
				"Definition", &T::Definition,
				"Stock", &T::Stock,
				"State", &T::State,
				"ShortSaleStatus", &T::ShortSaleStatus
			);
		};
	};

	static_assert(sizeof(StockHeader) == 201 && offsetof(StockHeader, Stock) == 64 && offsetof(StockHeader, State) == 128 && offsetof(StockHeader, ShortSaleStatus) == 200);

	// A perpetual swap's row: 232 bytes of the 256.
	struct PerpetualHeader
	{
		InstrumentDefinition Definition;                               // @0
		PerpetualDefinition Perpetual;                                 // @64: the catalog's
		InstrumentState State;                                         // @128
		double FundingRate = 0;                                        // @200: the current period's rate, from the feed
		Tools::Timestamp NextFundingTimestamp = Tools::Timestamp(0);   // @208: from the feed
		double MarkPrice = 0;                                          // @216: from the feed
		double IndexPrice = 0;                                         // @224: from the feed

		// Why zeros: C#'s PerpetualHeader has no constructor, so its new() is all zeros, its definition's type and its band's bounds included
		PerpetualHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(PerpetualHeader));
		}

		std::unique_ptr<Data::PerpetualSymbology> Symbology() const
		{
			return Perpetual.NewSymbology(Definition);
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
				"Definition", &T::Definition,
				"Perpetual", &T::Perpetual,
				"State", &T::State,
				"FundingRate", &T::FundingRate,
				"NextFundingTimestamp", &T::NextFundingTimestamp,
				"MarkPrice", &T::MarkPrice,
				"IndexPrice", &T::IndexPrice
			);
		};
	};

	static_assert(sizeof(PerpetualHeader) == 232 && offsetof(PerpetualHeader, State) == 128 && offsetof(PerpetualHeader, FundingRate) == 200 && offsetof(PerpetualHeader, IndexPrice) == 224);

	struct LegHeader
	{
		int32_t InstrumentHeaderId = 0;  // sibling header id, NOT instrument id; 0 by default, as C#'s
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

	// A spread's row: 200 bytes of the 256. Legs may be on other roots, in ratios, and up to six; the catalog names them, the
	// builder resolves them to rows, and they are the spread's own definition @64.
	struct LeggedHeader
	{
		InstrumentDefinition Definition;                // @0
		int32_t LegCount = 0;                           // @64
		uint8_t _reserved0[4] = {};                     // @68..@71
		LegHeader Leg0, Leg1, Leg2, Leg3, Leg4, Leg5;   // @72..@119
		uint8_t _reserved1[8] = {};                     // @120..@127
		InstrumentState State;                          // @128

		// Why zeros: C#'s LeggedHeader has no constructor, so its new() is all zeros, its definition's type and its band's bounds included
		LeggedHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(LeggedHeader));
		}

		// Live legs, in the name's order. Clamped: LegCount comes from shared memory and a span constructor does no validation.
		std::span<const LegHeader> Legs() const
		{
			return { &Leg0, static_cast<size_t>(std::clamp(LegCount, 0, 6)) };
		}

		// Legs reference sibling headers by id; the context hooks this.
		static inline std::function<InstrumentHeader(int32_t)> GetLegHeader;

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
				"Definition", &T::Definition,
				"LegCount", &T::LegCount,
				"Leg0", &T::Leg0,
				"Leg1", &T::Leg1,
				"Leg2", &T::Leg2,
				"Leg3", &T::Leg3,
				"Leg4", &T::Leg4,
				"Leg5", &T::Leg5,
				"State", &T::State
			);
		};
	};

	static_assert(sizeof(LeggedHeader) == 200 && offsetof(LeggedHeader, LegCount) == 64 && offsetof(LeggedHeader, Leg0) == 72 && offsetof(LeggedHeader, Leg5) == 112 && offsetof(LeggedHeader, State) == 128);

	// One instrument's row in <server>/InstrumentHeaders, 256 bytes: its first half is what the catalog fixes (the definition @0,
	// its type's own @64), its second what the server allocates or the feed moves (InstrumentState @128, its type's own @200), so a
	// reader knows from where a field sits whether it can change (see Spec.md "Instrument rows"). Its type's fields are read through
	// the As* views. All zeros when default-built, as C#'s default row. C# Data/Instrument.cs InstrumentHeader.
	// Why every accessor is const-safe: rows are read through readonly refs (see C#'s note on InstrumentHeader)
	struct InstrumentHeader
	{
		InstrumentDefinition Definition;      // @0: the catalog's, copied whole when the row is built; @64-@127 the type's own
		uint8_t _typeDefinition[64];          // @64: read through the As* views
		InstrumentState State;                // @128: @200-@255 the type's own
		uint8_t _typeState[56];               // @200: read through the As* views

		// Why zeros: C#'s row has no constructor, so a new one is all zeros, its definition's type and its band's bounds included
		InstrumentHeader()
		{
			std::memset(static_cast<void*>(this), 0, sizeof(InstrumentHeader));
		}

		// What one tick is worth, in Currency, at the tick size now (MZC 2.50, ES 12.50). Derived, never stored: PointValue and TickSize are the facts.
		double TickValue() const { return Definition.PointValue * State.TickSize; }

		// CME charges message efficiency's full weight only for a lead-month outright, a tenth for a back month and for every
		// spread (see Spec.md). Why not AsFuture: it throws for a spread, which is the common answer here, not an error.
		bool IsFrontMonthOutright() const
		{
			return Definition.InstrumentType == InstrumentType::Future && reinterpret_cast<const FutureHeader*>(this)->IsFrontMonth;
		}

		// Type-guarded views: a realtime context holds spreads and unfilled slots too, and reading the wrong view is silent garbage,
		// not an error, without the check. Why reinterpret_cast: C#'s Unsafe.As; the build has -fno-strict-aliasing.
		FutureHeader& AsFuture() { return As<FutureHeader>(Data::InstrumentType::Future); }
		const FutureHeader& AsFuture() const { return As<FutureHeader>(Data::InstrumentType::Future); }
		OptionHeader& AsOption() { return As<OptionHeader>(Data::InstrumentType::Option); }
		const OptionHeader& AsOption() const { return As<OptionHeader>(Data::InstrumentType::Option); }
		LeggedHeader& AsLegged() { return As<LeggedHeader>(Data::InstrumentType::Spread); }
		const LeggedHeader& AsLegged() const { return As<LeggedHeader>(Data::InstrumentType::Spread); }
		StockHeader& AsStock() { return As<StockHeader>(Data::InstrumentType::Stock); }
		const StockHeader& AsStock() const { return As<StockHeader>(Data::InstrumentType::Stock); }
		PerpetualHeader& AsPerpetual() { return As<PerpetualHeader>(Data::InstrumentType::Perpetual); }
		const PerpetualHeader& AsPerpetual() const { return As<PerpetualHeader>(Data::InstrumentType::Perpetual); }

		// The name its type's header writes; an Instrument has none.
		std::unique_ptr<Data::Symbology> Symbology() const
		{
			Data::InstrumentType instrumentType = Definition.InstrumentType;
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
					return Definition.NewForexSymbology();
				case Data::InstrumentType::Index:
					return Definition.NewIndexSymbology();
				default:
					throw std::invalid_argument("InstrumentHeader.Symbology: type " + Tools::EnumName(instrumentType) + " has no name");
			}
		}

		struct glaze
		{
			using T = InstrumentHeader;
			static constexpr auto value = glz::object(
				"Definition", &T::Definition,
				"State", &T::State
			);
		};

	private:
		template <typename THeader>
		THeader& As(Data::InstrumentType instrumentType)
		{
			ThrowIfNot(instrumentType);
			return *reinterpret_cast<THeader*>(this);
		}

		template <typename THeader>
		const THeader& As(Data::InstrumentType instrumentType) const
		{
			ThrowIfNot(instrumentType);
			return *reinterpret_cast<const THeader*>(this);
		}

		void ThrowIfNot(Data::InstrumentType instrumentType) const
		{
			if (Definition.InstrumentType != instrumentType)
				throw std::logic_error("InstrumentHeader.As: the row is a " + Tools::EnumName(Definition.InstrumentType) + ", must be a " + Tools::EnumName(instrumentType));
		}
	};

	static_assert(sizeof(InstrumentHeader) == 256 && offsetof(InstrumentHeader, State) == 128, "InstrumentHeader: 256 bytes, the state @128");
	static_assert(std::is_trivially_copyable_v<InstrumentHeader> && std::is_standard_layout_v<InstrumentHeader>, "InstrumentHeader must be POD");
	static_assert(sizeof(LeggedHeader) <= 256 && sizeof(PerpetualHeader) <= 256 && sizeof(OptionHeader) <= 256, "every type's row fits the 256");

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
		return std::make_unique<Data::SpreadSymbology>(Definition.Exchange.ToString(), Definition.Root.ToString(), std::move(symbologies), std::move(weights));
	}

	#pragma pack(pop)

	// A resolved leg for risk decomposition: instrument id + signed weight. 8 bytes, so a full
	// 6-leg view fits in one cache line; ids not Instrument refs - the risk loops only need the id.
	struct InstrumentLeg
	{
		int32_t InstrumentId = 0;   // 0 by default, as C#'s record struct
		int32_t Weight = 0;
	};

	class Instrument
	{
	protected:
		Socket::SharedArrayEntry<InstrumentHeader> _headerEntry;
		Socket::SharedArrayEntry<MarketByPrice64> _mbpEntry;
		std::unique_ptr<Data::Symbology> _symbology;
		double _multiplier = 0;   // one contract in its unit: 5,000 bushels for ZC, 50 for ES, 0.00001 BTC
		double _pointValue = 0;   // what a price move of 1.0 is worth, in Currency (MZC 5, ES 50, ZN 1 000); a tick-size change never moves it
		// This instrument's currency's row in the server's ExchangeRates, handed over at construction: one load, no lookup, per fill.
		Socket::SharedArrayEntry<double> _exchangeRateEntry;

		// Why id is unused: InstrumentId reads the header's, as C#'s, whose constructor takes no id; every caller passes the header's own
		Instrument([[maybe_unused]] int32_t id, Socket::SharedArrayEntry<InstrumentHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry)
		: _headerEntry(headerEntry),
		  _mbpEntry(mbpEntry),
		  _exchangeRateEntry(exchangeRateEntry),
		  InstrumentId(headerEntry.GetReadonlyRef().State.InstrumentId),
		  TickDecimals(Tools::GetNumberOfDecimalPlaces(TickSize()))
		{
			_legs = { InstrumentLeg{ InstrumentId, 1 } };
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

		// A trade from the feed, with its message's bytes (which hold its levels), before it moves this process's book (C# TradeChanged).
		std::function<void(const Data::Trade&, std::span<const uint8_t>)> TradeChanged;

		void OnTrade(const Data::Trade& trade, std::span<const uint8_t> bytes)
		{
			if (TradeChanged)
				TradeChanged(trade, bytes);
		}

		// Raised on TRANSITIONS only. The duplicate filter compares against this private mirror,
		// NOT the header row: the server writes the row before the tick reaches the ring, so a
		// row-based guard never fires. Header().State.TradingStatus stays the any-time read.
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

		// Live from the header row, as C#'s Header.State.InstrumentId: a reference into the shared row, so every read sees the row
		const int32_t& InstrumentId;
		const int32_t TickDecimals;

		double Multiplier() const { return _multiplier; }
		double PointValue() const { return _pointValue; }

		Data::Symbology& Symbology() const { return *_symbology; }

		virtual ~Instrument() = default;

		const InstrumentHeader& Header() const
		{
			return _headerEntry.GetReadonlyRef();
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
			return Header().State.ProductGroupId;
		}

		const MarketByPrice64& MarketByPriceRef()
		{
			return _mbpEntry.GetReadonlyRef();
		}

		double InverseTickSize() const
		{
			return Header().State.InverseTickSize;
		}

		double TickSize() const
		{
			return Header().State.TickSize;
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
			return fillType == TFillType::Maker ? Header().State.ExchangeMakerFee : Header().State.ExchangeTakerFee;
		}

		// What CME's message-efficiency weight turns on: false for a spread and for a back month (see InstrumentHeader).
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

		// The quote this book shows (this process's own or a copy of the server's); false while the instrument is not open or either side is empty.
		bool TryGetQuote(const MarketByPrice64& marketByPrice, Quote& quote)
		{
			bool isQuotable = Header().State.TradingStatus == TradingStatus::Open && marketByPrice.BidsCount() > 0 && marketByPrice.AsksCount() > 0;
			quote = isQuotable ? Quote{ .TickSize = TickSize(), .Bid = marketByPrice.BestBid(), .Ask = marketByPrice.BestAsk() } : Quote{};
			return isQuotable;
		}

		bool TryGetQuote(Quote& quote)
		{
			if (Header().State.TradingStatus != TradingStatus::Open)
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
                if (Header().State.TradingStatus != TradingStatus::Open)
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
		Future(int32_t id, Socket::SharedArrayEntry<Data::FutureHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader>(), mbpEntry, exchangeRateEntry)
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
		Option(int32_t id, Socket::SharedArrayEntry<Data::OptionHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader>(), mbpEntry, exchangeRateEntry)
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
		Stock(int32_t id, Socket::SharedArrayEntry<Data::StockHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader>(), mbpEntry, exchangeRateEntry)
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
		Index(int32_t id, Socket::SharedArrayEntry<InstrumentHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry, mbpEntry, exchangeRateEntry)
		{
		}
	};

	// === FOREX ===
	// A currency pair, fiat or crypto spot: its pair is its Root ("BTC-USDT"), its quote its Currency. Cold to build.
	class Forex final : public Instrument
	{
	public:
		Forex(int32_t id, Socket::SharedArrayEntry<InstrumentHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry, mbpEntry, exchangeRateEntry)
		{
		}
	};

	// === PERPETUAL ===
	// A perpetual swap: a future that never expires and pays funding instead. Linear only; the server refuses an inverse one. Cold to build.
	class Perpetual final : public Instrument
	{
	public:
		Perpetual(int32_t id, Socket::SharedArrayEntry<Data::PerpetualHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry) : Instrument(id, headerEntry.Cast<InstrumentHeader>(), mbpEntry, exchangeRateEntry)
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
		Spread(int32_t id, Socket::SharedArrayEntry<Data::LeggedHeader> headerEntry, Socket::SharedArrayEntry<MarketByPrice64> mbpEntry, Socket::SharedArrayEntry<double> exchangeRateEntry, std::vector<const Instrument*> legInstruments) : Instrument(id, headerEntry.Cast<Data::InstrumentHeader>(), mbpEntry, exchangeRateEntry), _legInstruments(std::move(legInstruments))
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
