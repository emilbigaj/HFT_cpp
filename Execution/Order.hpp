//BEGIN_FILE HFT/Execution/Order.hpp
#pragma once

#include <cstdint>
#include <cmath>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <magic_enum.hpp>

#include "OrderIdAllocator.hpp"
#include "Timestamp.hpp"
#include "Clock.hpp"
#include "Json.hpp"
#include "Tick.hpp"
#include "Bitset.hpp"
#include "Instrument.hpp"
#include "Series.hpp"

namespace Execution
{
	enum class OrderType : uint8_t
	{
		OrderState = 10,
		OrderTarget = 11,
		OrderRejected = 12,
		Fill = 13,
		Position = 14,
		AheadOfOrder = 15,
		RiskLimit = 16,
		WorkingRisk = 17,
		MessageEfficiency = 18,   // a MessageEfficiency row the server posts on its audit channel at a session's close and at shutdown
		PositionOrderTarget = 19, // a client's PositionOrderTarget, and the server's row of it
		PositionOrderState = 20,  // an algo's PositionOrderState row
		AlgoState = 21,           // an algo's AlgoState row; never on a channel
	};

	// What kind of order a PositionOrderTarget is. In the row: never renumber.
	enum class PositionOrderType : uint8_t
	{
		Pegged = 0,   // a ladder pegged to ReferencePriceType, one tick closer to it each CreepInterval
	};

	// What a Pegged order is pegged to. In the row: never renumber.
	enum class ReferencePriceType : uint8_t
	{
		Best = 0,   // the best price on the side the order trades
		Mid = 1,    // the mid, rounded away from crossing
	};

	// The strategy's label for what its algo is doing, which an algo may act on: indexes in the AlgoState row, at most 14 (16 until 2026-12-21). Never renumber.
	enum class AlgoBehaviour : uint8_t
	{
		Pull = 0,           // rests nothing, either side
		PullBids = 1,
		PullAsks = 2,
		PullExits = 3,      // rests nothing that reduces the position
		Widen = 4,          // quotes wider, both sides
		WidenBids = 5,
		WidenAsks = 6,
		WidenEntries = 7,   // quotes wider on what adds to the position
		WidenExits = 8,     // quotes wider on what reduces the position
		ReduceOnly = 9,     // trades only toward flat
		HedgeOnly = 10,     // trades only toward a flat net with its hedge
		Wait = 11,
		Creep = 12,         // steps toward its price a tick at a time
	};

	// Why a behaviour is on: bit positions in the AlgoState row, at most 32 (64 until 2026-12-21). Renumbered into groups on 2026-12-13: a reader on the
	// 2026-12-09 numbering names the reasons wrongly, so C# and C++ deploy together (report 2026-10-12 P75, L19). Never renumber.
	enum class AlgoBehaviourReason : uint8_t
	{
		// The strategy itself
		Initializing = 0,
		// The market
		InvalidQuote = 1,
		LiquidityGone = 2,
		VolatilitySpike = 3,
		BidAskForecast = 4,
		DailyPriceBands = 5,
		// The calendar
		SessionOpen = 6,
		SessionClose = 7,      // was EndOfSession
		WeekClose = 8,         // was EndOfWeek
		Holiday = 9,
		FlatBy = 10,
		// Scheduled events
		EconomicEvent = 11,
		ReportEvent = 12,
		EarningsEvent = 13,
		WeatherEvent = 14,
		// Risk
		DailyStopLoss = 15,
		// The roll. Why after risk: appended, not renumbered into the calendar group, so rows written before keep their meaning
		RollIn = 16,           // the contract is the one being rolled into: the position is moving onto it
		RollOut = 17,          // the contract is the one being rolled out of: the position is moving off it
	};

	enum class TimeInForce : uint8_t
	{
		Day = 0,
		GoodTillCancel = 1,
		ImmediateOrCancel = 2,
		FillOrKill = 3,
		OpeningAuction = 4,
		ClosingAuction = 5,
	};

	enum class OrderStateStatus : uint8_t
	{
		Done = 0,
		Active = 1,
	};

	// why are we pushing a new orderstate?
	enum class OrderStateReason : uint8_t
	{
		Unknown = 0,
		InFlight = 1,   // sent, not yet acked by the exchange (the server writes it; a walk shows it until the server answers)
		Acked = 2,
		Fill = 3,       // partial vs complete lives in OrderStateStatus: Fill+Active / Fill+Done
		Canceled = 4,   // here onwards -> Done unconditionally
		Rejected = 5,   // create rejected, not amend/cancel rejected
		Eliminated = 6,
	};

	enum class OrderRejectedReason : uint8_t
	{
		Unknown = 0,

		// ---- 00..09: Bad orderheader (Create-time validity) ----
		ClientIdNotValid       = 1,
		ClientIdNotAllocated   = 2,
		StrategyIdNotValid     = 3,
		StrategyIdNotAllocated = 4,
		InstrumentIdNotValid   = 5,
		InstrumentNotAllocated = 6,   // not set since 2026-12-03 (PositionNotAllocated is the stronger check); kept so an older record's reason 6 still has its name
		PositionNotAllocated   = 7,   // the strategy has no position in the instrument, whether or not it reads it: ask for one

		// ---- 10..19: Wrong Amend/Cancel orderheader (mismatch with existing) ----
		ClientIdIsWrong        = 10,
		StrategyIdIsWrong      = 11,
		InstrumentIdIsWrong    = 12,
		ClientOrderIdIsWrong   = 13,
		SeqIsWrong             = 14,

		// ---- 20..29: Bad orderprofile ----
		QuantityNotValid       = 20,
		PriceNotValid          = 21,
		SideNotValid           = 22,
		OrderTypeNotSupported  = 23, // order type/TIF itself rejected — change the order, don't resend

		// ---- 30..39: Sequencing / lifecycle: client misuse of the order slot ----
		ConnectionBroken          = 30,
		SeqOutOfOrder             = 31,
		ClientOrderIdOutOfOrder   = 32,
		CantAllocateClientOrderId = 33,
		OrderIndexIsBusy          = 34,
		OrderNotFound             = 35,
		DuplicateOrderId          = 36, // ClOrdID reuse / would overwrite a resting order

		// ---- 40..49: Discarded: intentional no-ops; system decided not to act, no alert ----
		StateIsDone            = 40,
		CreateIsActive         = 41,
		CancelIsActive         = 42,
		TargetIsActive         = 43,
		TargetIsStale          = 44,
		TooManyActiveTargets   = 45,
		AlgoIsStopped          = 46,   // was AlgoIsPaused
		NotInSessionInFlight   = 47,   // NotInSession within RiskLayer::NotInSessionInFlightWindow of the status change: sent before the change was known
		PositionNotReduced     = 48,   // a reduce-only switch is on and the order could grow the position or turn it over

		// ---- 50..59: Risk and business limits ----
		NotInSession           = 50,
		PositionIsSuspended    = 51,
		QuantityExceedsRiskLimit   = 52,
		QuantityTooLarge           = 53,
		PositionExceedsRiskLimit   = 54,
		NotEnoughMargin        = 55,
		TooManyOrdersPerSecond = 56,
		TooManyFillsPerSession     = 57,   // the session's fills could pass RiskLimit::MaxFillsPerSession (was TooManyOrdersPerSession, never raised)
		MessageEfficiencyViolated  = 58,
		TooManyActiveOrders = 59,
		NotAuthorizedToTrade = 60, // entitlement/permission wall — stop retrying

		// ---- 60..69: System ----
		ExceptionThrownByRiskLayer = 63,
	};


	enum class OrderRejectedSource : uint8_t
	{
		Client = 0,
		Server = 1,
		Rival = 2,
		Exchange = 3,
	};

	enum class OrderTargetAction : uint8_t
	{
		Create = 0,
		Replace = 1,   // a new price or more quantity: loses queue priority (was Amend, same wire value)
		Cancel = 2,
		Reduce = 3,    // less quantity at the same price: keeps queue priority, never adds risk
	};
	static_assert(static_cast<uint8_t>(OrderTargetAction::Replace) == 1 && static_cast<uint8_t>(OrderTargetAction::Reduce) == 3);

	enum class OrderFlags : uint8_t
	{
		None = 0,
		PostOnly = 1 << 0,
		ReduceOnly = 1 << 1,
		Hidden = 1 << 2,
	};
}

// C#'s [Flags]: JSON and ToString write a combination as "PostOnly, ReduceOnly", an unnamed bit as the number
template <>
inline constexpr bool Tools::IsFlagsEnum<Execution::OrderFlags> = true;

namespace Execution
{

#pragma pack(push, 1)
	// What the RiskLayer has applied for an instrument: its fills and worst-case working reservations.
	// Never persisted or audited; always written seq-bumped, so a reader and the TCP mirror see untorn rows.
	struct WorkingRisk
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::WorkingRisk); // the TCP mirror dispatches every row on its first byte
		int32_t Position = 0;
		// One aggregate per side: long signed positive, short signed negative. GetShortQuantityAllowance
		// and the position test both depend on that, so a delta added here must carry the order's sign.
		int32_t WorstWorkingLongQuantity = 0;    // >= 0: the most the working buys could still fill
		int32_t WorstWorkingShortQuantity = 0;   // <= 0: the most the working sells could still fill
		int32_t FillsThisSession = 0;            // >= 0: |fills| of algo orders, both sides, since the session opened (0 again at its Closed); manual fills never count
		int32_t WorstWorkingFills = 0;           // >= 0: the most the working algo orders, both sides, could still fill: the fills room's reservation

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = WorkingRisk;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"Position", &T::Position,
				"WorstWorkingLongQuantity", &T::WorstWorkingLongQuantity,
				"WorstWorkingShortQuantity", &T::WorstWorkingShortQuantity,
				"FillsThisSession", &T::FillsThisSession,
				"WorstWorkingFills", &T::WorstWorkingFills
			);
		};
	};

	static_assert(sizeof(WorkingRisk) == 24, "WorkingRisk must be 24 bytes");
	static_assert(offsetof(WorkingRisk, Position) == 4 && offsetof(WorkingRisk, WorstWorkingLongQuantity) == 8
		&& offsetof(WorkingRisk, WorstWorkingShortQuantity) == 12 && offsetof(WorkingRisk, FillsThisSession) == 16 && offsetof(WorkingRisk, WorstWorkingFills) == 20);
	static_assert(Tools::PlainOldData<WorkingRisk>, "WorkingRisk must be unmanaged");

	// Config, written on edits only: the firm's per instrument (ServerRiskLimits), checked by the server, and each strategy's
	// per instrument (StrategyRiskLimits), checked by that strategy's own RiskLayer. The live numbers are in WorkingRisk.
	struct RiskLimit
	{
        Data::Header<OrderType> Header{};   // zero by default, as C#'s new RiskLimit() (its only constructor takes the id): so is a file line with no "Header"
		int32_t InstrumentId = 0;
		Tools::Timestamp Timestamp = Tools::Timestamp::MinValue; // stamped by the server on apply
		int32_t MaxOrderQuantity = 0;
		int32_t MaxPositionQuantity = 0;
		int32_t MaxFillsPerSession = 0;

		RiskLimit() = default;
		explicit RiskLimit(int32_t instrumentId) : Header(OrderType::RiskLimit), InstrumentId(instrumentId) {}

		[[nodiscard]] int32_t GetLongQuantityAllowance(const WorkingRisk& workingRisk) const
		{
			return std::max(0, MaxPositionQuantity - workingRisk.Position - workingRisk.WorstWorkingLongQuantity);
		}

		[[nodiscard]] int32_t GetShortQuantityAllowance(const WorkingRisk& workingRisk) const
		{
			return std::min(0, -MaxPositionQuantity - workingRisk.Position - workingRisk.WorstWorkingShortQuantity);
		}

		static RiskLimit GetMaxLimits(int32_t instrumentId)
		{
			RiskLimit maxLimit(instrumentId);
			maxLimit.MaxOrderQuantity = std::numeric_limits<int32_t>::max();
			maxLimit.MaxPositionQuantity = std::numeric_limits<int32_t>::max();
			maxLimit.MaxFillsPerSession = std::numeric_limits<int32_t>::max();
			maxLimit.Timestamp = Tools::Clock::Now();
			return maxLimit;
		}

		static RiskLimit GetMinLimits(int32_t instrumentId)
		{
			RiskLimit minLimit(instrumentId);
			minLimit.MaxOrderQuantity = 0;
			minLimit.MaxPositionQuantity = 0;
			minLimit.MaxFillsPerSession = 0;
			minLimit.Timestamp = Tools::Clock::Now();
			return minLimit;
		}

		// The file's last saved limit, or with no file the mode's default: Max in a simulation, Min in realtime. Allocation only.
		static RiskLimit FromFile(const std::string& riskLimitPath, int32_t instrumentId)
		{
			std::optional<std::string> riskLimitLine = Tools::ReadLastLine(riskLimitPath);
			RiskLimit riskLimit = riskLimitLine ? Tools::Json::Deserialize<RiskLimit>(riskLimitLine.value()) : Tools::Clock::Mode() == Tools::ClockMode::Simulation ? GetMaxLimits(instrumentId) : GetMinLimits(instrumentId);
			riskLimit.InstrumentId = instrumentId;
			return riskLimit;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

        struct glaze
		{
			using T = RiskLimit;
			static constexpr auto value = glz::object(
                "Header", &T::Header,
				"InstrumentId", &T::InstrumentId,
				"Timestamp", &T::Timestamp,
				"MaxOrderQuantity", &T::MaxOrderQuantity,
				"MaxPositionQuantity", &T::MaxPositionQuantity,
				"MaxFillsPerSession", &T::MaxFillsPerSession
			);
		};
	};

	static_assert(sizeof(RiskLimit) == 28, "RiskLimit must be 28 bytes");

	// Per-order-slot reservation state, server-owned: the in-flight target quantities as a compact
	// scanned array with a cached max, so the worst case an order can still reach is the highest
	// live quantity rather than the last one sent — a pipelined amend 10 -> 3 -> 7 must reserve 10
	// until the 10 is retired. The scan is cheap because the in-flight count is one to three in
	// practice; measured within 1 ns of the old bitset over 1M lifecycles, and every SIMD layout
	// tried was 2x slower (narrow store + wide reload defeats store forwarding) — do NOT "optimise".
	struct OrderRisk
	{
		static constexpr int32_t MaxOrderQuantity = 65535;
		static constexpr int32_t MaxActiveTargets = 29;

	private:
		uint16_t _activeTargetsCount = 0;
		uint16_t _worstOrderQuantity = 0;                    // max over the active targets, 0 when there are none
		uint16_t _absAckedOrderQuantity = 0;                 // the exchange's acked quantity, 0 until the first ack
		uint16_t _absOrderQuantities[MaxActiveTargets] = {}; // one abs quantity per active target, indices [0, _activeTargetsCount)

		// Branchless abs. Returns INT32_MIN for INT32_MIN (no throw);
		// callers must range-check with an unsigned compare.
		ALWAYS_INLINE static int32_t Abs(int32_t v)
		{
			uint32_t m = static_cast<uint32_t>(v >> 31);
			return static_cast<int32_t>((static_cast<uint32_t>(v) ^ m) - m);
		}

	public:
		[[nodiscard]] ALWAYS_INLINE int32_t GetAbsWorstOrderQuantity() const
		{
			return std::max(static_cast<int32_t>(_absAckedOrderQuantity), static_cast<int32_t>(_worstOrderQuantity));
		}

		// TryAdd refuses another target once this many are in flight.
		[[nodiscard]] ALWAYS_INLINE bool IsFull() const
		{
			return _activeTargetsCount == MaxActiveTargets;
		}

		ALWAYS_INLINE bool TryAdd(int32_t orderQuantity, OrderRejectedReason& reason)
		{
			int32_t absOrderQuantity = Abs(orderQuantity);
			if (static_cast<uint32_t>(absOrderQuantity) > static_cast<uint32_t>(MaxOrderQuantity) || absOrderQuantity == 0)
			{
				reason = OrderRejectedReason::QuantityNotValid;
				return false;
			}

			int32_t activeTargetsCount = _activeTargetsCount;
			if (activeTargetsCount == MaxActiveTargets)
			{
				reason = OrderRejectedReason::TooManyActiveTargets;
				return false;
			}

			_absOrderQuantities[activeTargetsCount] = static_cast<uint16_t>(absOrderQuantity);
			_activeTargetsCount = static_cast<uint16_t>(activeTargetsCount + 1);
			_worstOrderQuantity = static_cast<uint16_t>(std::max(static_cast<int32_t>(_worstOrderQuantity), absOrderQuantity));

			reason = OrderRejectedReason::Unknown;
			return true;
		}

		ALWAYS_INLINE void Ack(int32_t orderQuantity)
		{
			Remove(orderQuantity);
			_absAckedOrderQuantity = static_cast<uint16_t>(Abs(orderQuantity));   // in range: every acked quantity passed TryAdd
		}

		ALWAYS_INLINE void Reject(int32_t orderQuantity) { Remove(orderQuantity); }

	private:
		ALWAYS_INLINE void Remove(int32_t orderQuantity)
		{
			int32_t absOrderQuantity = Abs(orderQuantity);
			if (static_cast<uint32_t>(absOrderQuantity) > static_cast<uint32_t>(MaxOrderQuantity))
				return;

			// Acks retire the oldest target, so the forward scan normally stops at index 0.
			int32_t activeTargetsCount = _activeTargetsCount;
			int32_t targetIndex = 0;
			while (targetIndex < activeTargetsCount && _absOrderQuantities[targetIndex] != absOrderQuantity)
				targetIndex++;
			if (targetIndex == activeTargetsCount)
				return;

			int32_t lastTargetIndex = activeTargetsCount - 1;
			_absOrderQuantities[targetIndex] = _absOrderQuantities[lastTargetIndex];
			_absOrderQuantities[lastTargetIndex] = 0;
			_activeTargetsCount = static_cast<uint16_t>(lastTargetIndex);

			if (absOrderQuantity != _worstOrderQuantity)
				return;

			int32_t worstOrderQuantity = 0;
			for (int32_t i = 0; i < lastTargetIndex; i++)
				worstOrderQuantity = std::max(worstOrderQuantity, static_cast<int32_t>(_absOrderQuantities[i]));
			_worstOrderQuantity = static_cast<uint16_t>(worstOrderQuantity);
		}
	};

	static_assert(sizeof(OrderRisk) == 64, "OrderRisk must be 64 bytes");
	static_assert(Tools::PlainOldData<OrderRisk>, "OrderRisk must be unmanaged");

	struct OrderProfile
	{
		int32_t Ticks = 0;
		int32_t Quantity = 0;

		Data::Side Side() const
		{
			return static_cast<Data::Side>(Sign());
		}

		int32_t Sign() const
		{
			return (Quantity > 0) - (Quantity < 0);
		}

		bool operator==(const OrderProfile& other) const
		{
			return Ticks == other.Ticks && Quantity == other.Quantity;
		}

		bool operator!=(const OrderProfile& other) const
		{
			return !(*this == other);
		}

		bool IsThisMoreAggressive(int32_t ticks) const
		{
			return (Ticks - ticks) * Sign() > 0;
		}

		bool IsThisCrossing(int32_t ticks) const
		{
			return (Ticks - ticks) * Sign() >= 0;
		}

		// Less quantity at the same price and side: keeps queue priority and can never add risk.
		[[nodiscard]] ALWAYS_INLINE bool IsReduceOf(const OrderProfile& orderProfile) const
		{
			return Ticks == orderProfile.Ticks && Sign() == orderProfile.Sign() && std::abs(Quantity) < std::abs(orderProfile.Quantity);
		}

		static OrderProfile Cancel()
		{
			return OrderProfile(0, 0);
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = OrderProfile;
			static constexpr auto value = glz::object(
				"Side", glz::custom<glz::skip{}, &T::Side>,
				"Sign", glz::custom<glz::skip{}, &T::Sign>,
				"Ticks", &T::Ticks,
				"Quantity", &T::Quantity
			);
		};
	};

	struct OrderHeader
	{
		int32_t Seq = 0;
		Execution::OrderId OrderId;
		Tools::Timestamp ExchangeTimestamp = Tools::Timestamp(0);
		Tools::Timestamp NicTimestamp = Tools::Timestamp(0);
		struct glaze
		{
			using T = OrderHeader;
			static constexpr auto value = glz::object(
				"Seq", &T::Seq,
				"OrderId", &T::OrderId,
				"ExchangeTimestamp", &T::ExchangeTimestamp,
				"NicTimestamp", &T::NicTimestamp
			);
		};
	};

	static_assert(sizeof(OrderHeader) == 28, "OrderHeader must be 28 bytes");
	static_assert(Tools::PlainOldData<OrderHeader>, "OrderHeader must be unmanaged");

	struct Fill
	{
		// 64 bytes; Price sits at offset 40 (4+28+8), naturally 8-aligned. Price is a PRICE, not
		// ticks: spread leg fills are assigned at increments finer than the leg's trading grid (CME
		// leg pricing), so a fill is a terminal price fact - never quantize it back to a grid,
		// never compare it for equality.
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::Fill);
		Execution::OrderHeader OrderHeader;
		uint64_t FillId = 0;
		double Price = 0.0;
		int32_t Quantity = 0; // signed: sells negative
		Data::FillType FillType = Data::FillType::Maker;
		uint8_t Reserved[11] = { 0 };

		ALWAYS_INLINE int32_t Sign() const { return (Quantity > 0) - (Quantity < 0); }
		ALWAYS_INLINE Data::Side Side() const { return static_cast<Data::Side>(Sign()); }

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Fill;
			static constexpr auto value = glz::object(
				"Side", glz::custom<glz::skip{}, &T::Side>,
				"Sign", glz::custom<glz::skip{}, &T::Sign>,
				"Header", &T::Header,
				"OrderHeader", &T::OrderHeader,
				"FillId", &T::FillId,
				"Price", &T::Price,
				"Quantity", &T::Quantity,
				"FillType", &T::FillType
			);
		};
	};

	static_assert(sizeof(Fill) == 64, "Fill must be 64 bytes");
	static_assert(offsetof(Fill, Price) == 40, "Fill::Price must be 8-aligned at offset 40");

	struct OrderRejected
    {
        Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::OrderRejected);
        Execution::OrderHeader OrderHeader;
        Execution::OrderTargetAction OrderTargetAction = Execution::OrderTargetAction::Create;
        Execution::OrderRejectedSource OrderRejectedSource{};   // Client (0) by default, as C#'s
        uint8_t Reserved[2] = {0};
        Execution::OrderProfile OrderProfile;
        Tools::Bitset64 OrderRejectedReasons;

        std::string ToString() const
        {
            return Tools::Json::Serialize(*this);
        }

        std::string OrderRejectedReasonsString() const
        {
            std::stringstream stringBuilder;
            bool isFirst = true;

            for (int32_t reasonIndex : OrderRejectedReasons)
            {
                if (!isFirst)
                    stringBuilder << "|";
                Execution::OrderRejectedReason reason = static_cast<Execution::OrderRejectedReason>(reasonIndex);
                stringBuilder << Tools::EnumName(reason);   // C#'s reason.ToString(): the number when it has no name
                isFirst = false;
            }

            return stringBuilder.str();
        }

		// StateIsDone 40, CreateIsActive 41, CancelIsActive 42, TargetIsActive 43, TargetIsStale 44, TooManyActiveTargets 45,
		// AlgoIsStopped 46, NotInSessionInFlight 47, PositionNotReduced 48, TooManyOrdersPerSecond 56: the same constant mask as C#.
		static constexpr uint64_t OrderDiscardedMask = 0x0101FF0000000000ULL;
		inline static const Tools::Bitset64 OrderDiscarded = Tools::Bitset64(OrderDiscardedMask);

		// The refusals of a create whose id names an order row that is not its sender's position's (see C# Spec.md "Order rows").
		static constexpr uint64_t OrderRowNotOwnedMask = 1ULL << static_cast<int32_t>(OrderRejectedReason::StrategyIdIsWrong) | 1ULL << static_cast<int32_t>(OrderRejectedReason::ClientOrderIdIsWrong);
		inline static const Tools::Bitset64 OrderRowNotOwned = Tools::Bitset64(OrderRowNotOwnedMask);

		[[nodiscard]] bool IsDiscarded() const
		{
			return !OrderRejectedReasons.IsEmpty() && OrderRejectedReasons.IsSubsetOf(OrderDiscarded);
		}

        // Moving this to the bottom allows the lambda to see OrderRejectedReasonsString
        struct glaze
        {
            using T = OrderRejected;
            static constexpr auto value = glz::object(
                "OrderRejectedReasonsString", glz::custom<glz::skip{}, &T::OrderRejectedReasonsString>,
                "IsDiscarded", glz::custom<glz::skip{}, &T::IsDiscarded>,
                "Header", &T::Header,
                "OrderHeader", &T::OrderHeader,
                "OrderTargetAction", &T::OrderTargetAction,
                "OrderRejectedSource", &T::OrderRejectedSource,
                "OrderProfile", &T::OrderProfile,
                "OrderRejectedReasons", &T::OrderRejectedReasons
            );
        };
    };

	static_assert(sizeof(OrderRejected) == 52, "OrderRejected must be 52 bytes");

	struct OrderTarget;

	struct OrderState
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::OrderState);
		Execution::OrderHeader OrderHeader;
		// The exchange's id for this order, assigned on ack; lets us match against the MarketByOrder
		// feed (queue position / own-order recognition). Lives on the state, not the header.
		uint64_t ExchangeOrderId = 0;
		Execution::OrderProfile OrderProfile;
		Execution::TimeInForce TimeInForce = Execution::TimeInForce::Day;
		Execution::OrderStateStatus OrderStateStatus{};   // Done (0) by default, as C#'s: NewInFlight makes it Active
		Execution::OrderStateReason OrderStateReason = Execution::OrderStateReason::Unknown;
		uint8_t Reserved[1] = { 0 };
		int32_t QuantityFilled = 0;
		int32_t QuantityAhead = 0;
		int32_t QuantityBehind = 0;  // same queue as QuantityAhead; only the simulator reports it

		int32_t WorkingQuantity() const
		{
			return OrderProfile.Quantity - QuantityFilled;
		}

		// The state of a Create the exchange has not acked yet: Active, InFlight, nothing filled, Seq 0.
		static void NewInFlight(const OrderTarget& orderTarget, OrderState& orderState);

		// The target that cancels this order: its header and profile, action Cancel.
		OrderTarget NewCancel() const;

		// This state ended by its Create's refusal: Done/Rejected, with the refused order's header and profile.
		void NewRejected(const OrderRejected& orderRejected, OrderState& rejectedState) const
		{
			rejectedState = *this;
			rejectedState.OrderHeader = orderRejected.OrderHeader;
			rejectedState.OrderProfile = orderRejected.OrderProfile;
			rejectedState.OrderStateStatus = Execution::OrderStateStatus::Done;
			rejectedState.OrderStateReason = Execution::OrderStateReason::Rejected;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = OrderState;
			static constexpr auto value = glz::object(
				"WorkingQuantity", glz::custom<glz::skip{}, &T::WorkingQuantity>,
				"Header", &T::Header,
				"OrderHeader", &T::OrderHeader,
				"ExchangeOrderId", &T::ExchangeOrderId,
				"OrderProfile", &T::OrderProfile,
				"TimeInForce", &T::TimeInForce,
				"OrderStateStatus", &T::OrderStateStatus,
				"OrderStateReason", &T::OrderStateReason,
				"QuantityFilled", &T::QuantityFilled,
				"QuantityAhead", &T::QuantityAhead,
				"QuantityBehind", &T::QuantityBehind
			);
		};
	};

	static_assert(sizeof(OrderState) == 64, "OrderState must be 64 bytes");

	struct AheadOfOrder
	{
		Data::Header<OrderType> Header{};   // zero by default, as C#'s new AheadOfOrder() (its only constructor takes arguments); the constructor stamps the type
        int32_t QuantityAhead = 0;
		uint64_t ClientOrderId = 0;
		int32_t QuantityBehind = 0;

		AheadOfOrder() = default;
		AheadOfOrder(uint64_t clientOrderId, int32_t quantityAhead, int32_t quantityBehind) : Header(OrderType::AheadOfOrder), QuantityAhead(quantityAhead), ClientOrderId(clientOrderId), QuantityBehind(quantityBehind) {}

		struct glaze
		{
			using T = AheadOfOrder;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"QuantityAhead", &T::QuantityAhead,
				"ClientOrderId", &T::ClientOrderId,
				"QuantityBehind", &T::QuantityBehind
			);
		};
	};

	static_assert(sizeof(AheadOfOrder) == 20, "AheadOfOrder must be 20 bytes");

	struct OrderTarget
	{
		static constexpr int32_t s_foreignCancelSeqJump = 1'000'000;   // a cancel sent by someone other than the order's owner jumps past the owner's own seqs

		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::OrderTarget);
		Execution::OrderHeader OrderHeader;
		Tools::Timestamp TriggerTimestamp;
		Execution::OrderProfile OrderProfile;
		Execution::TimeInForce TimeInForce = Execution::TimeInForce::Day;
		Execution::OrderTargetAction OrderTargetAction = Execution::OrderTargetAction::Create;
		Execution::OrderStateStatus OrderTargetStatus = Execution::OrderStateStatus::Active;

		/// True when the state is the latest word on this target: the target was answered, or the state has reached its seq (C# IsConfirmedBy).
		bool IsConfirmedBy(const OrderState& orderState) const
		{
			return OrderTargetStatus == OrderStateStatus::Done
				|| (orderState.OrderHeader.OrderId == OrderHeader.OrderId && orderState.OrderHeader.Seq >= OrderHeader.Seq);
		}
		Data::Venue Venue = Data::Venue::Own;   // where the order goes; Own (0) is the instrument's own exchange, every future's

		// The reject that refuses this target, for these reasons, from this source.
		void NewOrderRejected(Tools::Bitset64 orderRejectedReasons, OrderRejectedSource orderRejectedSource, OrderRejected& orderRejected) const
		{
			orderRejected = OrderRejected{};
			orderRejected.OrderHeader = OrderHeader;
			orderRejected.OrderTargetAction = OrderTargetAction;
			orderRejected.OrderRejectedSource = orderRejectedSource;
			orderRejected.OrderProfile = OrderProfile;
			orderRejected.OrderRejectedReasons = orderRejectedReasons;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = OrderTarget;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderHeader", &T::OrderHeader,
				"TriggerTimestamp", &T::TriggerTimestamp,
				"OrderProfile", &T::OrderProfile,
				"TimeInForce", &T::TimeInForce,
				"OrderTargetAction", &T::OrderTargetAction,
				"OrderTargetStatus", &T::OrderTargetStatus,
				"Venue", &T::Venue
			);
		};
	};

	static_assert(sizeof(OrderTarget) == 52 && offsetof(OrderTarget, Venue) == 51, "OrderTarget must be 52 bytes, Venue its last");

	inline void OrderState::NewInFlight(const OrderTarget& orderTarget, OrderState& orderState)
	{
		orderState = OrderState{};
		orderState.OrderHeader = orderTarget.OrderHeader;
		orderState.OrderHeader.Seq = 0;   // Seq 0 marks a new order the exchange has not acked
		orderState.OrderProfile = orderTarget.OrderProfile;
		orderState.TimeInForce = orderTarget.TimeInForce;
		orderState.OrderStateStatus = Execution::OrderStateStatus::Active;
		orderState.OrderStateReason = Execution::OrderStateReason::InFlight;
	}

	inline OrderTarget OrderState::NewCancel() const
	{
		OrderTarget cancelOrderTarget{};
		cancelOrderTarget.OrderHeader = OrderHeader;
		cancelOrderTarget.OrderProfile = OrderProfile;
		cancelOrderTarget.OrderTargetAction = Execution::OrderTargetAction::Cancel;
		return cancelOrderTarget;
	}

#pragma pack(push, 1)
	struct PositionOrderState;

	// A position a client wants one strategy's algo to trade to: the user's from a GUI today. Numbered and written only by the server
	// (CoreGroup thread); read by the algo and the widget. One row per position, so one at a time (see Spec.md "Position orders").
	// 64 bytes, packed. C++ has no algo, so the ladder it works (C#'s NewTargets) is not here.
	struct PositionOrderTarget
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::PositionOrderTarget);   // @0: 4 bytes, the type in the first
		Execution::OrderHeader OrderHeader;                                     // @4: a template OrderId (sender, position); Seq +1 per accepted change and both timestamps = accepted at, by the server
		Execution::PositionOrderType PositionOrderType = Execution::PositionOrderType::Pegged;   // @32
		Execution::ReferencePriceType ReferencePriceType = Execution::ReferencePriceType::Best;  // @33
		Execution::OrderStateStatus PositionOrderTargetStatus = Execution::OrderStateStatus::Done;   // @34: Active: the algo works it; Done: none (a cancel writes Done)
		int32_t TargetPositionQuantity = 0;                                     // @35: signed
		int32_t QuantityPerLevel = 0;                                           // @39: lots per level, the last level holding the rest
		int32_t TicksFrom = 0;                                                  // @43: the nearest level's distance from the reference at acceptance
		Tools::Duration CreepInterval;                                          // @47: one tick closer each interval, counted from OrderHeader.NicTimestamp
		uint8_t _reserved[9] = {};                                              // @55..@63

		// True when the algo could work it: a cancel always; a working target needs lots per level, a creep interval and a distance of
		// 0 or more. The server drops any other.
		bool IsValid() const
		{
			return PositionOrderTargetStatus == Execution::OrderStateStatus::Done
				|| (QuantityPerLevel > 0 && CreepInterval.TotalNanoseconds > 0 && TicksFrom >= 0);
		}

		// True when the algo has seen this revision: the state has reached its seq.
		bool IsConfirmedBy(const PositionOrderState& positionOrderState) const;

		// The target within the strategy's position limit: one past it trades to the limit and ends there (see Spec.md "Position orders").
		int32_t GetTargetPositionQuantity(int32_t maxPositionQuantity) const { return std::clamp(TargetPositionQuantity, -maxPositionQuantity, maxPositionQuantity); }

		// The signed lots still to trade to the target within the limit: positive buys, negative sells, 0 at it.
		int32_t GetRemainingQuantity(int32_t positionQuantity, int32_t maxPositionQuantity) const { return GetTargetPositionQuantity(maxPositionQuantity) - positionQuantity; }

		// True once the position stands at the target within the limit: the order ends and the strategy trades again.
		bool IsReached(int32_t positionQuantity, int32_t maxPositionQuantity) const { return GetRemainingQuantity(positionQuantity, maxPositionQuantity) == 0; }

		// The reference a ladder on this side (sign +1 buys, -1 sells) pegs to: our side's best price, or the mid rounded away from
		// crossing; false while that side is empty. C#'s algo and order widget call it; C++ has neither, the method is mirrored (P93).
		bool TryGetReferenceTicks(int32_t sign, const Data::MarketByPrice64& marketByPrice64, int32_t& referenceTicks) const
		{
			const bool isMid = ReferencePriceType == Execution::ReferencePriceType::Mid;
			const bool hasReference = isMid ? marketByPrice64.BidsCount() > 0 && marketByPrice64.AsksCount() > 0
			                                : sign > 0 ? marketByPrice64.BidsCount() > 0 : marketByPrice64.AsksCount() > 0;
			if (!hasReference)
			{
				referenceTicks = 0;
				return false;
			}
			const int32_t bestBidTicks = marketByPrice64.BestBid().Ticks;
			const int32_t bestAskTicks = marketByPrice64.BestAsk().Ticks;
			referenceTicks = isMid ? (bestBidTicks + bestAskTicks + (sign > 0 ? 0 : 1)) >> 1 : sign > 0 ? bestBidTicks : bestAskTicks;
			return true;
		}

		// The algo's acknowledgement of this revision: its header, written now, with whether it still trades toward the target.
		void NewPositionOrderState(OrderStateStatus positionOrderStateStatus, Tools::Timestamp now, PositionOrderState& positionOrderState) const;

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = PositionOrderTarget;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderHeader", &T::OrderHeader,
				"PositionOrderType", &T::PositionOrderType,
				"ReferencePriceType", &T::ReferencePriceType,
				"PositionOrderTargetStatus", &T::PositionOrderTargetStatus,
				"TargetPositionQuantity", &T::TargetPositionQuantity,
				"QuantityPerLevel", &T::QuantityPerLevel,
				"TicksFrom", &T::TicksFrom,
				"CreepInterval", &T::CreepInterval
			);
		};
	};

	// The algo's acknowledgement of its position's PositionOrderTarget: the revision it saw and whether it is still trading toward it.
	// Written only by that strategy's algo (the server resets it at allocation). 64 bytes, packed.
	struct PositionOrderState
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::PositionOrderState);   // @0
		Execution::OrderHeader OrderHeader;                                     // @4: the target's, Seq the revision the algo saw; NicTimestamp = when the algo wrote it
		Execution::OrderStateStatus PositionOrderStateStatus = Execution::OrderStateStatus::Done;   // @32: Active while away from the target; Done at it
		uint8_t _reserved[31] = {};                                             // @33..@63

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = PositionOrderState;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderHeader", &T::OrderHeader,
				"PositionOrderStateStatus", &T::PositionOrderStateStatus
			);
		};
	};

	inline bool PositionOrderTarget::IsConfirmedBy(const PositionOrderState& positionOrderState) const { return positionOrderState.OrderHeader.Seq >= OrderHeader.Seq; }

	inline void PositionOrderTarget::NewPositionOrderState(OrderStateStatus positionOrderStateStatus, Tools::Timestamp now, PositionOrderState& positionOrderState) const
	{
		positionOrderState = PositionOrderState();
		positionOrderState.OrderHeader = OrderHeader;
		positionOrderState.OrderHeader.NicTimestamp = now;
		positionOrderState.PositionOrderStateStatus = positionOrderStateStatus;
	}

	// One strategy position's algo: its active orders, and what its algo is doing because the strategy's code said so, and why
	// (for each AlgoBehaviour, the reasons holding it on; several can hold at once, like a reject's reasons). Written only by that
	// strategy's Position, on the strategy thread, when an order starts or ends or a reason changes (the server resets it at
	// allocation); never on a channel (see Spec.md "Algo behaviours"). 128 bytes, packed: two cache lines, the orders in the first,
	// the behaviours and their timestamp (read together) in the second; 192 bytes with 16 x Bitset64 before 2026-12-21.
	struct AlgoState
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::AlgoState);   // @0
		uint8_t _reserved4[4] = {};                                             // @4..@7
		Tools::Bitset64 IsOrderActive;                                          // @8: the slots of the position's order block in use, set at Create, cleared at Done
		uint8_t _reserved16[48] = {};                                           // @16..@63
		Tools::Timestamp Timestamp;                                             // @64, the second line: when a reason last changed
		std::array<Tools::Bitset32, 14> ReasonsByBehaviour{};                   // @72: indexed by AlgoBehaviour, bit n = AlgoBehaviourReason n holds it on

		// "Pull(InvalidQuote) | WidenExits(VolatilitySpike, EconomicEvent)": each behaviour that is on, with its reasons; empty when
		// none is. Cold: for display and the JSON.
		std::string BehavioursString() const
		{
			std::string text;
			for (size_t behaviourIndex = 0; behaviourIndex < ReasonsByBehaviour.size(); behaviourIndex++)
			{
				Tools::Bitset32 reasons = ReasonsByBehaviour[behaviourIndex];
				if (reasons.IsEmpty())
					continue;
				std::string reasonNames;
				for (int32_t reasonIndex : reasons)
					reasonNames += (reasonNames.empty() ? "" : ", ") + Tools::EnumName(static_cast<AlgoBehaviourReason>(reasonIndex));
				text += (text.empty() ? "" : " | ") + Tools::EnumName(static_cast<AlgoBehaviour>(behaviourIndex)) + "(" + reasonNames + ")";
			}
			return text;
		}

		std::string ToString() const { return Tools::Json::Serialize(*this); }

		struct glaze
		{
			using T = AlgoState;
			static constexpr auto value = glz::object(
				"BehavioursString", glz::custom<glz::skip{}, &T::BehavioursString>,
				"Header", &T::Header,
				"IsOrderActive", &T::IsOrderActive,
				"Timestamp", &T::Timestamp,
				"ReasonsByBehaviour", &T::ReasonsByBehaviour
			);
		};
	};
#pragma pack(pop)

	static_assert(sizeof(PositionOrderTarget) == 64 && offsetof(PositionOrderTarget, OrderHeader) == 4 && offsetof(PositionOrderTarget, PositionOrderType) == 32);
	static_assert(offsetof(PositionOrderTarget, PositionOrderTargetStatus) == 34 && offsetof(PositionOrderTarget, TargetPositionQuantity) == 35);
	static_assert(offsetof(PositionOrderTarget, QuantityPerLevel) == 39 && offsetof(PositionOrderTarget, TicksFrom) == 43 && offsetof(PositionOrderTarget, CreepInterval) == 47);
	static_assert(sizeof(PositionOrderState) == 64 && offsetof(PositionOrderState, PositionOrderStateStatus) == 32);
	static_assert(sizeof(AlgoState) == 128 && offsetof(AlgoState, IsOrderActive) == 8 && offsetof(AlgoState, Timestamp) == 64 && offsetof(AlgoState, ReasonsByBehaviour) == 72);
	static_assert(Tools::PlainOldData<PositionOrderTarget> && Tools::PlainOldData<PositionOrderState> && Tools::PlainOldData<AlgoState>);

	// On the wire in ControlAlgoStatus and in the position row: never renumber.
	enum class AlgoStatus : uint8_t
	{
		Stopped = 0,      // named Paused before 2026-12-07; records with that name still load (Tools::EnumJsonConverter<AlgoStatus>)
		Live = 1,
		ReduceOnly = 2,   // the algo trades, but its RiskLayer refuses any order that could grow its position or turn it over (see Spec.md "Algo stop")
	};

}

// AlgoStatus in JSON, as C#'s AlgoStatusJsonConverter: read from a string only, "Paused" as Stopped (position files and audit lines
// written before 2026-12-07 name it so), else as Enum.Parse reads it (case-sensitive; "1" and "Live, ReduceOnly" too); written as
// value.ToString(), so an unnamed value is the string "5".
template <>
struct Tools::EnumJsonConverter<Execution::AlgoStatus>
{
	static Execution::AlgoStatus Read(const std::string& algoStatusName)
	{
		return algoStatusName == "Paused" ? Execution::AlgoStatus::Stopped : Tools::EnumParse<Execution::AlgoStatus>(algoStatusName);
	}

	static std::string Write(Execution::AlgoStatus algoStatus) { return Tools::EnumName(algoStatus); }
};

namespace Execution
{
	// One position: a strategy's in an instrument, or the server's own in it (every strategy's fills summed). The first cache line says
	// which it is and never changes after its allocation, AlgoStatus apart (a user's click), so every process reads it without waiting
	// for the core that books fills; the second is what a fill moves. Written by the server only: at allocation on its admin thread, then
	// on the instrument's CoreGroup thread. Hot path (see Spec.md "Two pools of positions").
	struct PositionHeader
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::Position);   // @0
		int32_t StrategyPositionId = -1;         // @4: its row in StrategyPositionHeaders; -1 for the server's own position
		int32_t ServerPositionId = -1;           // @8: the server's position in the same instrument (its own row, for the server's)
		int32_t InstrumentId = -1;               // @12
		uint8_t StrategyId = 0;                  // @16: whose book: the strategy's client id, 0 for the server's
		Execution::AlgoStatus AlgoStatus = Execution::AlgoStatus::Stopped;   // @17: the one field here that changes; the server's row holds the master switch
		uint8_t _reserved18[2] = {};             // @18..@19
		int32_t OrderRowStart = 0;               // @20: its block of algo order rows: the first,
		uint8_t OrderRowCount = 0;               // @24: and how many (8 unless the strategy asked for more), set once by the strategy's first ask; 0 until then, and for the server's
		uint8_t _reserved25[3] = {};             // @25..@27
		std::array<int32_t, 6> LegPositionIds{}; // @28: a spread's legs' positions, in its instrument's leg order, from the same pool as itself; zeros for an outright
		uint8_t _reserved52[12] = {};            // @52..@63
		Execution::OrderId OrderId;              // @64, the second line: the last fill's order
		Tools::Timestamp ExchangeTimestamp;      // @72: and its times; or a switch's
		Tools::Timestamp NicTimestamp;           // @80
		int32_t Quantity = 0;                    // @88
		int32_t QuantityTraded = 0;              // @92
		Tools::Nanouble AvgPrice = Tools::NaN;   // @96: C#'s double.NaN bits (0xFFF8...), as every NaN this row holds
		double RealizedProfit = 0.0;             // @104
		double ExchangeFees = 0;                 // @112: exchange fees paid on this book's fills, in dollars; negative is earned (rebates). Already taken out of RealizedProfit
		double ClearingFees = 0;                 // @120: clearing fees paid on this book's fills, in dollars. Already taken out of RealizedProfit

		// False for a row no position was ever written to. Why by the type byte: it is in the line that never changes, the row's sequence is not.
		ALWAYS_INLINE bool IsAllocated() const { return Header.Type == OrderType::Position; }

		// The tickSize parameter is gone: fill.Price is already a price (leg fills arrive at
		// increments finer than the trading grid, so ticks cannot represent them).
		// RealizedProfit is after fees: each fill takes its exchange and clearing fees, which are in dollars already, out of it and adds
		// them to the two totals. The price profit banks in dollars at the rate that applied at the fill, as the clearer sweeps the day's
		// yen: a realized figure never changes afterwards, so an audit line means the same tomorrow (see Spec.md).
		void OnFill(const Fill& fill, const Data::Instrument& instrument)
		{
			int32_t quantity = fill.Quantity;
			double price = fill.Price;
			OrderId = fill.OrderHeader.OrderId;
			ExchangeTimestamp = fill.OrderHeader.ExchangeTimestamp;
			NicTimestamp = fill.OrderHeader.NicTimestamp;

			int32_t oldQty = Quantity;
			int32_t newQty = oldQty + quantity;
			int32_t oldSide = (oldQty > 0) - (oldQty < 0);
			int32_t fillSide = (quantity > 0) - (quantity < 0);

			QuantityTraded += std::abs(quantity);
			// Why not a transfer: the server moved a position between two books, so nothing traded and nothing is charged
			if (fill.FillType != Data::FillType::Transfer)
			{
				double contractValue = instrument.GetValue(price);   // one contract's dollar value at the fill price: what a basis-point fee is charged on
				double exchangeFee = std::abs(quantity) * instrument.GetExchangeFee(fill.FillType).GetCost(contractValue);
				double clearingFee = std::abs(quantity) * instrument.Header().State.ClearingFee.GetCost(contractValue);
				ExchangeFees += exchangeFee;
				ClearingFees += clearingFee;
				RealizedProfit -= exchangeFee + clearingFee;
			}

			if (oldQty == 0 || oldSide == fillSide)
			{
				AvgPrice = (oldQty == 0) ?
					price : (AvgPrice * oldQty + price * quantity) / newQty;
			}
			else
			{
				int32_t closed = std::min(std::abs(oldQty), std::abs(quantity));
				double pnl = (price - AvgPrice) * closed * oldSide * instrument.UsdPointValue();
				RealizedProfit += pnl;

				if (newQty == 0)
				{
					AvgPrice = Tools::NaN;
				}
				else if (((newQty > 0) - (newQty < 0)) == oldSide)
				{
					// Partial close, side unchanged
				}
				else
				{
					AvgPrice = price;
				}
			}

			Quantity = newQty;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = PositionHeader;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"StrategyPositionId", &T::StrategyPositionId,
				"ServerPositionId", &T::ServerPositionId,
				"InstrumentId", &T::InstrumentId,
				"StrategyId", &T::StrategyId,
				"AlgoStatus", &T::AlgoStatus,
				"OrderRowStart", &T::OrderRowStart,
				"OrderRowCount", &T::OrderRowCount,
				"LegPositionIds", &T::LegPositionIds,
				"OrderId", &T::OrderId,
				"ExchangeTimestamp", &T::ExchangeTimestamp,
				"NicTimestamp", &T::NicTimestamp,
				"Quantity", &T::Quantity,
				"QuantityTraded", &T::QuantityTraded,
				"AvgPrice", &T::AvgPrice,
				"RealizedProfit", &T::RealizedProfit,
				"ExchangeFees", &T::ExchangeFees,
				"ClearingFees", &T::ClearingFees
			);
		};
	};

	static_assert(sizeof(PositionHeader) == 128, "PositionHeader must be 128 bytes");
	static_assert(offsetof(PositionHeader, StrategyPositionId) == 4 && offsetof(PositionHeader, ServerPositionId) == 8 && offsetof(PositionHeader, InstrumentId) == 12
		&& offsetof(PositionHeader, StrategyId) == 16 && offsetof(PositionHeader, AlgoStatus) == 17 && offsetof(PositionHeader, OrderRowStart) == 20
		&& offsetof(PositionHeader, OrderRowCount) == 24 && offsetof(PositionHeader, LegPositionIds) == 28);
	static_assert(offsetof(PositionHeader, OrderId) == 64 && offsetof(PositionHeader, ExchangeTimestamp) == 72 && offsetof(PositionHeader, NicTimestamp) == 80
		&& offsetof(PositionHeader, Quantity) == 88 && offsetof(PositionHeader, QuantityTraded) == 92 && offsetof(PositionHeader, AvgPrice) == 96
		&& offsetof(PositionHeader, RealizedProfit) == 104 && offsetof(PositionHeader, ExchangeFees) == 112 && offsetof(PositionHeader, ClearingFees) == 120);

	// Field offsets, not just sizes. Every divergence found against the C# side so far had the right
	// total size and the wrong field order, which sizeof alone cannot catch.
	static_assert(offsetof(OrderHeader, Seq) == 0 && offsetof(OrderHeader, OrderId) == 4
		&& offsetof(OrderHeader, ExchangeTimestamp) == 12 && offsetof(OrderHeader, NicTimestamp) == 20);
	static_assert(offsetof(RiskLimit, InstrumentId) == 4 && offsetof(RiskLimit, Timestamp) == 8
		&& offsetof(RiskLimit, MaxOrderQuantity) == 16
		&& offsetof(RiskLimit, MaxPositionQuantity) == 20 && offsetof(RiskLimit, MaxFillsPerSession) == 24);
	static_assert(offsetof(Fill, OrderHeader) == 4 && offsetof(Fill, FillId) == 32
		&& offsetof(Fill, Price) == 40 && offsetof(Fill, Quantity) == 48 && offsetof(Fill, FillType) == 52);
	static_assert(offsetof(OrderState, OrderHeader) == 4 && offsetof(OrderState, ExchangeOrderId) == 32
		&& offsetof(OrderState, OrderProfile) == 40 && offsetof(OrderState, TimeInForce) == 48
		&& offsetof(OrderState, OrderStateStatus) == 49 && offsetof(OrderState, OrderStateReason) == 50
		&& offsetof(OrderState, QuantityFilled) == 52 && offsetof(OrderState, QuantityAhead) == 56
		&& offsetof(OrderState, QuantityBehind) == 60);
	static_assert(offsetof(AheadOfOrder, QuantityAhead) == 4 && offsetof(AheadOfOrder, ClientOrderId) == 8
		&& offsetof(AheadOfOrder, QuantityBehind) == 16);
	static_assert(offsetof(OrderTarget, OrderHeader) == 4 && offsetof(OrderTarget, TriggerTimestamp) == 32
		&& offsetof(OrderTarget, OrderProfile) == 40 && offsetof(OrderTarget, TimeInForce) == 48
		&& offsetof(OrderTarget, OrderTargetAction) == 49 && offsetof(OrderTarget, OrderTargetStatus) == 50);
	static_assert(offsetof(OrderRejected, OrderHeader) == 4
		&& offsetof(OrderRejected, OrderTargetAction) == 32
		&& offsetof(OrderRejected, OrderRejectedSource) == 33
		&& offsetof(OrderRejected, OrderProfile) == 36
		&& offsetof(OrderRejected, OrderRejectedReasons) == 44);

#pragma pack(pop)
}
//END_FILE HFT/Execution/Order.hpp