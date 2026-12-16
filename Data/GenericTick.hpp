//BEGIN_FILE HFT/Data/GenericTick.hpp
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "Json.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"
#include "Tick.hpp"
#include "Venue.hpp"

// Generic ticks (C# Data/GenericTick.cs, report 2026-10-12 P73, P79, P80): the exchange's statuses and statistics, each one 64-byte
// record on the instrument's data ring, TickType GenericTick (20) with TickHeader.GenericTickType saying which (see Spec.md
// "Generic ticks"). Every record is packed, 64 bytes, zeros in every byte not set.
namespace Data
{
	// An instrument's trading state: every state CME, the stock exchanges and options venues send, as they send it. What a state
	// allows is not here but in TradingRules, one row per venue (see Spec.md "Trading status"). 0-5 kept their numbers when the
	// list grew (2026-12-12; 3 was Auction). A file and wire value: never renumber.
	enum class TradingStatus : uint8_t
	{
		Unknown = 0,                  // nothing heard yet: CME UnknownorInvalid(20) / NoValue(255); allows nothing
		Open = 1,                     // continuous trading: CME ReadyToTrade(17), Databento Trading(7)
		Closed = 2,                   // CME Close(4), Databento Close(12)
		PreOpen = 3,                  // orders rest, nothing matches until the open: CME PreOpen(21), Databento PreOpen(1)
		Halted = 4,                   // CME TradingHalt(2), Databento Halt(8)
		AuctionNoCancel = 5,          // the pre-open's no-cancel window: new orders only, no change or cancel: CME and Databento event NoCancel
		Quoting = 6,                  // quotes but no trades: Databento Quoting(3)
		Paused = 7,                   // Databento Pause(9): Nasdaq's limit-up/limit-down pause
		Suspended = 8,                // Databento Suspend(10)
		PreCross = 9,                 // CME PreCross(24), Databento PreCross(2)
		Cross = 10,                   // CME Cross(25), Databento Cross(4)
		Rotation = 11,                // Databento Rotation(5): an options opening rotation
		NewPriceIndication = 12,      // CME NewPriceIndication(15), Databento NewPriceIndication(6)
		PreClose = 13,                // Databento PreClose(11)
		PostClose = 14,               // CME PostClose(26), Databento PostClose(13)
		NotAvailableForTrading = 15,  // CME NotAvailableForTrading(18), Databento NotAvailableForTrading(15)
	};

	// What a trading status means whatever the venue: bit n of each mask is the status n. Hot path: one shift and test, no allocation.
	struct TradingStatuses
	{
	private:
		// Why these: orders rest and nothing matches until an uncross
		static constexpr uint64_t s_auctionTradingStatuses = 1ULL << static_cast<int>(TradingStatus::PreOpen) | 1ULL << static_cast<int>(TradingStatus::AuctionNoCancel)
			| 1ULL << static_cast<int>(TradingStatus::Quoting) | 1ULL << static_cast<int>(TradingStatus::PreCross) | 1ULL << static_cast<int>(TradingStatus::Cross)
			| 1ULL << static_cast<int>(TradingStatus::Rotation) | 1ULL << static_cast<int>(TradingStatus::NewPriceIndication);
		// Why these: CME's three closed states, one Closed before 2026-12-12; entering one ends the session's day (see Spec.md "Trading status")
		static constexpr uint64_t s_closedTradingStatuses = 1ULL << static_cast<int>(TradingStatus::Closed) | 1ULL << static_cast<int>(TradingStatus::PostClose)
			| 1ULL << static_cast<int>(TradingStatus::NotAvailableForTrading);

	public:
		static constexpr bool IsAuction(TradingStatus tradingStatus) { return (s_auctionTradingStatuses >> (static_cast<uint8_t>(tradingStatus) & 63) & 1) != 0; }
		static constexpr bool IsClosed(TradingStatus tradingStatus) { return (s_closedTradingStatuses >> (static_cast<uint8_t>(tradingStatus) & 63) & 1) != 0; }
	};

	// What one venue allows in each trading status: bit n of each mask is the status n. One row per venue, so each exchange has its own
	// rules, kept in code and never in the files: a rule found wrong is fixed here and every recorded day replays with the fix (see
	// Spec.md "Trading status"). Hot path: one load, shift and test, no allocation.
	struct TradingRules
	{
		uint64_t CanSendOrderTradingStatuses = 0;     // a new order
		uint64_t CanModifyOrderTradingStatuses = 0;   // a Replace or a Reduce
		uint64_t CanCancelOrderTradingStatuses = 0;

		// Why "& 63": C#'s ulong shift masks its count so; C++ must not shift past the word. A status above 63 is out of contract:
		// every producer maps an unknown exchange state to Unknown (0), so none is written and no check is added (C#, 2026-12-14)
		constexpr bool CanSendOrder(TradingStatus tradingStatus) const { return IsSet(CanSendOrderTradingStatuses, tradingStatus); }
		constexpr bool CanModifyOrder(TradingStatus tradingStatus) const { return IsSet(CanModifyOrderTradingStatuses, tradingStatus); }
		constexpr bool CanCancelOrder(TradingStatus tradingStatus) const { return IsSet(CanCancelOrderTradingStatuses, tradingStatus); }

		// Why 256 rows: every byte a Venue can hold indexes in range, and a venue with no row allows nothing until its rules are checked
		// (defined below the struct: C++ needs the type complete first)
		static const std::array<TradingRules, 256> s_tradingRulesByVenue;

	private:
		// Every venue's rules: CME's (Own) as they were before 2026-12-12; the stock exchanges' rows are empty until checked.
		static constexpr std::array<TradingRules, 256> NewTradingRulesByVenue();

		static constexpr bool IsSet(uint64_t tradingStatuses, TradingStatus tradingStatus)
		{
			return (tradingStatuses >> (static_cast<uint8_t>(tradingStatus) & 63) & 1) != 0;
		}
	};

	constexpr std::array<TradingRules, 256> TradingRules::NewTradingRulesByVenue()
	{
		// Step 1: CME: anything in continuous trading and the auction states, a new order only in the no-cancel window, a cancel only in a halt
		constexpr uint64_t s_cmeCanModifyOrderTradingStatuses = 1ULL << static_cast<int>(TradingStatus::Open) | 1ULL << static_cast<int>(TradingStatus::PreOpen)
			| 1ULL << static_cast<int>(TradingStatus::PreCross) | 1ULL << static_cast<int>(TradingStatus::Cross) | 1ULL << static_cast<int>(TradingStatus::NewPriceIndication);
		std::array<TradingRules, 256> tradingRulesByVenue{};
		tradingRulesByVenue[static_cast<int>(Data::Venue::Own)] = TradingRules{
			.CanSendOrderTradingStatuses = s_cmeCanModifyOrderTradingStatuses | 1ULL << static_cast<int>(TradingStatus::AuctionNoCancel),
			.CanModifyOrderTradingStatuses = s_cmeCanModifyOrderTradingStatuses,
			.CanCancelOrderTradingStatuses = s_cmeCanModifyOrderTradingStatuses | 1ULL << static_cast<int>(TradingStatus::Halted),
		};
		return tradingRulesByVenue;
	}

	inline constexpr std::array<TradingRules, 256> TradingRules::s_tradingRulesByVenue = TradingRules::NewTradingRulesByVenue();

	// Why the status changed, a halt above all: Databento's StatusReason, as it comes. A file and wire value: never renumber.
	enum class TradingStatusReason : uint16_t
	{
		None = 0,
		Scheduled = 1,
		SurveillanceIntervention = 2,
		MarketEvent = 3,
		InstrumentActivation = 4,
		InstrumentExpiration = 5,
		RecoveryInProcess = 6,
		Regulatory = 10,
		Administrative = 11,
		NonCompliance = 12,
		FilingsNotCurrent = 13,
		SecTradingSuspension = 14,
		NewIssue = 15,
		IssueAvailable = 16,
		IssuesReviewed = 17,
		FilingRequirementsSatisfied = 18,
		NewsPending = 30,
		NewsReleased = 31,
		NewsAndResumptionTimes = 32,
		NewsNotForthcoming = 33,
		OrderImbalance = 40,
		LimitUpLimitDownPause = 50,
		Operational = 60,
		AdditionalInformationRequested = 70,
		MergerEffective = 80,
		Etf = 90,
		CorporateAction = 100,
		NewSecurityOffering = 110,
		MarketWideHaltLevel1 = 120,
		MarketWideHaltLevel2 = 121,
		MarketWideHaltLevel3 = 122,
		MarketWideHaltCarryover = 123,
		MarketWideHaltResumption = 124,
		QuotationNotAvailable = 130,
	};

	// Databento's stat_flags byte, stored as it comes on every statistic; CME sets it on a settlement (tag 731 SettlPriceType). Bits,
	// written in JSON as C#'s [Flags] enum is: "None", one name, the names joined by ", ", or the number when a bit has no name. A
	// file and wire value: never renumber.
	enum class StatisticFlags : uint8_t
	{
		None = 0,
		Final = 1,          // final, not preliminary
		Actual = 2,         // actual, not theoretical
		TradingTick = 4,    // rounded to the trading tick where it differs from the clearing tick
		Intraday = 8,       // an intraday settlement, before the official end-of-day one
	};
}

// C#'s [Flags]: JSON and ToString write a combination as "Final, Actual", an unnamed bit as the number
template <>
inline constexpr bool Tools::IsFlagsEnum<Data::StatisticFlags> = true;

namespace Data
{

	// Whether a stock may be sold short now (SEC Rule 201). A file and wire value: never renumber.
	enum class ShortSaleStatus : uint8_t
	{
		Unknown = 0,           // nothing heard yet: treat it as restricted
		Allowed = 1,
		AboveBestBidOnly = 2,  // restricted: a short sale only at a price above the national best bid
	};

#pragma pack(push, 1)

	// A generic tick: 64 bytes whose TickHeader.GenericTickType says which record they are. Read it as that record with As.
	struct Tick
	{
		Data::TickHeader TickHeader;
		uint8_t _reserved[32] = {};

		// The tick as the record its GenericTickType names; the caller has read the type.
		template <typename TGenericTick>
		const TGenericTick& As() const
		{
			static_assert(sizeof(TGenericTick) == 64);
			return *reinterpret_cast<const TGenericTick*>(this);
		}

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = Tick;
			static constexpr auto value = glz::object("TickHeader", &T::TickHeader);
		};
	};

	// ----- The exchange's status, from its status messages: each a TickHeader and its own fields -----

	// The exchange's trading status for one instrument, as it said it: the state and why; TickHeader.Venue says which exchange spoke.
	// What the state allows is TradingRules', never the record's. A record written before 2026-12-09 holds no reason (None) (see
	// Spec.md "Trading status"). 64 bytes; a file and wire record. Bytes 33-37 stay zero (the 2026-12-09 version's IsTrading, IsQuoting
	// and action were deleted on 2026-12-12: never send them).
	struct TradingStatusUpdate
	{
		Data::TickHeader TickHeader;                                                   // @0
		Data::TradingStatus TradingStatus = Data::TradingStatus::Unknown;              // @32: the state in effect; a source row that says no change keeps it and its reason
		uint8_t _reserved0[5] = {};                                                    // @33..@37
		Data::TradingStatusReason TradingStatusReason = Data::TradingStatusReason::None;   // @38
		uint8_t _reserved1[24] = {};                                                   // @40..@63

		// Whether this says what that says, the header aside: a day's restatement of an unchanged status does.
		bool IsSameStatus(const TradingStatusUpdate& tradingStatusUpdate) const
		{
			return TradingStatus == tradingStatusUpdate.TradingStatus && TradingStatusReason == tradingStatusUpdate.TradingStatusReason;
		}

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = TradingStatusUpdate;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"TradingStatus", &T::TradingStatus,
				"TradingStatusReason", &T::TradingStatusReason
			);
		};
	};

	// Whether the exchange makes implied prices in this instrument's book now; the server copies it to InstrumentState.IsImpliedMatching.
	struct ImpliedMatchingStatusUpdate
	{
		Data::TickHeader TickHeader;      // @0
		bool IsImpliedMatching = false;   // @32
		uint8_t _reserved[31] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = ImpliedMatchingStatusUpdate;
			static constexpr auto value = glz::object("TickHeader", &T::TickHeader, "IsImpliedMatching", &T::IsImpliedMatching);
		};
	};

	// Whether a stock may be sold short now; the server copies it to StockHeader.ShortSaleStatus. Stocks only, never from CME.
	struct ShortSaleStatusUpdate
	{
		Data::TickHeader TickHeader;                                                // @0
		Data::ShortSaleStatus ShortSaleStatus = Data::ShortSaleStatus::Unknown;     // @32
		uint8_t _reserved[31] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = ShortSaleStatusUpdate;
			static constexpr auto value = glz::object("TickHeader", &T::TickHeader, "ShortSaleStatus", &T::ShortSaleStatus);
		};
	};

	// The instrument's price grid from now on; the server moves InstrumentState.TickSize when it differs. Restated in each day's
	// 00:00 UTC block, so a backtest starting on any day has the grid in force (see Spec.md "Generic ticks"). 64 bytes; a file and
	// wire record.
	struct TickSizeUpdate
	{
		Data::TickHeader TickHeader;   // @0
		double TickSize = 0;           // @32
		uint8_t _reserved[24] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = TickSizeUpdate;
			static constexpr auto value = glz::object("TickHeader", &T::TickHeader, "TickSize", &T::TickSize);
		};
	};

	// The exchange began a new trading session, and its session statistics start again (CME's event ResetStatistics).
	struct TradingSessionChangeUpdate
	{
		Data::TickHeader TickHeader;   // @0
		uint8_t _reserved[32] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = TradingSessionChangeUpdate;
			static constexpr auto value = glz::object("TickHeader", &T::TickHeader);
		};
	};

	// ----- The exchange's statistics: each a StatisticHeader and its own values from @48 -----

	// What every exchange statistic carries: its TickHeader and Databento's fields common to all of them. A price the source leaves
	// undefined is NaN, a quantity INT64_MIN (see Spec.md "Generic ticks"). 48 bytes.
	struct StatisticHeader
	{
		Data::TickHeader TickHeader;                                         // @0: TickHeader::NewGenericTick
		Tools::Timestamp TradingDate;                                       // @32: the trading date it belongs to, at its UTC midnight (MDP3 tag 5796)
		Data::StatisticFlags StatisticFlags = Data::StatisticFlags::None;   // @40: tag 731 as bits
		bool IsDeleted = false;                                             // @41: the exchange withdrew it
		uint8_t _reserved[6] = {};                                          // @42..@47

		struct glaze
		{
			using T = StatisticHeader;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"TradingDate", &T::TradingDate,
				"StatisticFlags", &T::StatisticFlags,
				"IsDeleted", &T::IsDeleted
			);
		};
	};

	// The price of an instrument's first trade. 64 bytes; a file and wire record.
	struct OpeningPriceUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		int64_t Quantity = 0;                                        // @56: INT64_MIN when the venue gives none

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = OpeningPriceUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price, "Quantity", &T::Quantity);
		};
	};

	// The pre-open auction's indicated price, and the quantity that would match at it. 64 bytes; a file and wire record.
	struct IndicativeOpeningPriceUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		int64_t Quantity = 0;                                        // @56

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = IndicativeOpeningPriceUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price, "Quantity", &T::Quantity);
		};
	};

	// The exchange's settlement price for TradingDate; StatisticFlags say whether it is final and actual. 64 bytes; a file and
	// wire record.
	struct SettlementUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		uint8_t _reserved[8] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = SettlementUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price);
		};
	};

	// The contracts cleared on TradingDate. 64 bytes; a file and wire record.
	struct ClearedVolumeUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		int64_t Quantity = 0;                                        // @48
		uint8_t _reserved[8] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = ClearedVolumeUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Quantity", &T::Quantity);
		};
	};

	// The contracts open after TradingDate. 64 bytes; a file and wire record.
	struct OpenInterestUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		int64_t Quantity = 0;                                        // @48
		uint8_t _reserved[8] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = OpenInterestUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Quantity", &T::Quantity);
		};
	};

	// The volume-weighted average price over a fixing period. 64 bytes; a file and wire record.
	struct FixingPriceUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		uint8_t _reserved[8] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = FixingPriceUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price);
		};
	};

	// The session's last trade price, a stock's official close. 64 bytes; a file and wire record.
	struct ClosePriceUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		int64_t Quantity = 0;                                        // @56: INT64_MIN when the venue gives none

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = ClosePriceUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price, "Quantity", &T::Quantity);
		};
	};

	// An auction's uncrossing price, for an auction that is neither the official open nor the official close. 64 bytes; a file and
	// wire record.
	struct UncrossingPriceUpdate
	{
		Data::StatisticHeader StatisticHeader;                       // @0
		double Price = 0;                                            // @48
		int64_t Quantity = 0;                                        // @56: INT64_MIN when the venue gives none

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = UncrossingPriceUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Price", &T::Price, "Quantity", &T::Quantity);
		};
	};

	// One side of the exchange's daily price band; the server copies it to InstrumentState.UpperTicksBound or LowerTicksBound, and a
	// deleted limit leaves that side unbounded. A side CME sends with no price is sent as no bound: INT32_MAX upper, INT32_MIN lower.
	struct PriceLimitUpdate
	{
		Data::StatisticHeader StatisticHeader;   // @0
		int32_t Ticks = 0;                       // @48: the limit in grid ticks at the time (price × InverseTickSize, rounded)
		Data::Side Side = Data::Side::Flat;      // @52: Buy for the upper limit (nothing buys above it), Sell for the lower
		uint8_t _reserved[11] = {};

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = PriceLimitUpdate;
			static constexpr auto value = glz::object("StatisticHeader", &T::StatisticHeader, "Ticks", &T::Ticks, "Side", &T::Side);
		};
	};

#pragma pack(pop)

	static_assert(sizeof(Tick) == 64 && Tools::PlainOldData<Tick>);
	static_assert(sizeof(TradingStatusUpdate) == 64 && offsetof(TradingStatusUpdate, TradingStatus) == 32 && offsetof(TradingStatusUpdate, TradingStatusReason) == 38);
	static_assert(sizeof(ImpliedMatchingStatusUpdate) == 64 && offsetof(ImpliedMatchingStatusUpdate, IsImpliedMatching) == 32);
	static_assert(sizeof(ShortSaleStatusUpdate) == 64 && offsetof(ShortSaleStatusUpdate, ShortSaleStatus) == 32);
	static_assert(sizeof(TickSizeUpdate) == 64 && offsetof(TickSizeUpdate, TickSize) == 32);
	static_assert(sizeof(TradingSessionChangeUpdate) == 64);
	static_assert(sizeof(StatisticHeader) == 48 && offsetof(StatisticHeader, TradingDate) == 32 && offsetof(StatisticHeader, StatisticFlags) == 40 && offsetof(StatisticHeader, IsDeleted) == 41);
	static_assert(sizeof(OpeningPriceUpdate) == 64 && offsetof(OpeningPriceUpdate, Price) == 48 && offsetof(OpeningPriceUpdate, Quantity) == 56);
	static_assert(sizeof(SettlementUpdate) == 64 && offsetof(SettlementUpdate, Price) == 48);
	static_assert(sizeof(OpenInterestUpdate) == 64 && offsetof(OpenInterestUpdate, Quantity) == 48);
	static_assert(sizeof(PriceLimitUpdate) == 64 && offsetof(PriceLimitUpdate, Ticks) == 48 && offsetof(PriceLimitUpdate, Side) == 52);
	static_assert(Tools::PlainOldData<TradingStatusUpdate> && Tools::PlainOldData<PriceLimitUpdate> && Tools::PlainOldData<SettlementUpdate>);
}

// TradingStatusReason (up to 130) sits outside magic_enum's default [-128, 128) reflection range; GenericTickType (up to 103) fits it
template <>
struct magic_enum::customize::enum_range<Data::TradingStatusReason>
{
	static constexpr int min = 0;
	static constexpr int max = 255;
};
//END_FILE HFT/Data/GenericTick.hpp
