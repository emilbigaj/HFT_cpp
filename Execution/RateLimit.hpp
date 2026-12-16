//BEGIN_FILE HFT/Execution/RateLimit.hpp
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <cmath>
#include <limits>

#include "Clock.hpp"
#include "DateTime.hpp"
#include "Json.hpp"
#include "Order.hpp"
#include "Session.hpp"
#include "String.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"

namespace Execution
{
#pragma pack(push, 1)
	struct MessageEfficiencyTier
	{
		int32_t DailyRawMessages = 0;
		int32_t Benchmark = 0;

		// Applies once the day's raw messages pass its threshold; a tier of 0 is one the group does not have.
		bool IsApplied(int32_t rawMessages) const { return DailyRawMessages > 0 && rawMessages > DailyRawMessages; }

		// Within this tier: not applied, or the score per lot below its benchmark.
		bool IsWithin(int32_t rawMessages, double efficiency) const { return !IsApplied(rawMessages) || efficiency < Benchmark; }

		// How near this tier is to a breach, for display (1 = breached): once applied, the score's share of the benchmark; before that,
		// the raw messages' share of the threshold if the score is already at or over the benchmark, else 0. 0 for a tier of 0.
		double GetWarningRatio(int32_t rawMessages, double efficiency) const
		{
			if (DailyRawMessages <= 0) return 0;
			if (IsApplied(rawMessages)) return Benchmark <= 0 ? std::numeric_limits<double>::infinity() : efficiency / Benchmark;
			return efficiency >= Benchmark ? static_cast<double>(rawMessages) / DailyRawMessages : 0;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = MessageEfficiencyTier;
			static constexpr auto value = glz::object(
				"DailyRawMessages", &T::DailyRawMessages,
				"Benchmark", &T::Benchmark
			);
		};
	};
	static_assert(sizeof(MessageEfficiencyTier) == 8);

	// CME's message weights (C# CMEGetWeightedMessage). C#'s IsRegularTradingHours is its SessionManager's IsInSession: false
	// until Clock.Started runs Init (at construction, if the clock already runs), then set by Init and flipped only when the
	// open or close reminder Init scheduled fires. C++ has no SessionManager: false until the clock runs, as C#'s, then it asks
	// the session at the clock's now at each call. The two differ only between a session edge and the firing of its reminder.
	class CMEGetWeightedMessage final
	{
	public:
		Tools::Session RegularTradingHours{ "CME Message Efficiency Regular Trading Hours", Tools::Session::CME().TimeZone, Tools::TimeSpan::FromHours(7), Tools::TimeSpan::FromHours(16), true };

		bool IsRegularTradingHours() const
		{
			return Tools::Clock::IsRunning() && RegularTradingHours.Contains(Tools::Clock::UtcNow());
		}

		// The MEP's weight, and in emtWeightedMessage the EMT's (Excessive Messaging Threshold's): a new order 0, a cancel 3, an
		// amend 1, the MEP's x0.1 outside regular trading hours and for anything but a lead-month outright (see Spec.md).
		double GetWeightedMessage(OrderTargetAction orderTargetAction, bool isFrontMonthOutright, double& emtWeightedMessage) const
		{
			emtWeightedMessage = orderTargetAction == OrderTargetAction::Create ? 0 : orderTargetAction == OrderTargetAction::Cancel ? 3 : 1;
			return emtWeightedMessage * (IsRegularTradingHours() && isFrontMonthOutright ? 1 : 0.1);
		}
	};

	// One product group's CME messaging-efficiency day: a shared row in <server>/MessageEfficiency, indexed by
	// InstrumentState::ProductGroupId. The server claims and loads it at allocation, ends the day on Closed and posts it on
	// its audit channel; strategies count into it (Client: Send after a sent target, OnFill on a fill), the server never does.
	struct MessageEfficiency
	{
		Data::Header<OrderType> Header = Data::Header<OrderType>(OrderType::MessageEfficiency);   //  0, 4   the server posts the row itself on its audit channel
		Tools::DateTime TradeDate;                                                                 //  4, 8
		Tools::TimeSpan TradeTime;                                                                 // 12, 8
		MessageEfficiencyTier TierEMT;                                                             // 20, 8   CME's iLink session Excessive Messaging Threshold, judged on EMTWeightedMessages (was Tier0)
		MessageEfficiencyTier Tier1;                                                               // 28, 8
		MessageEfficiencyTier Tier2;                                                               // 36, 8
		MessageEfficiencyTier Tier3;                                                               // 44, 8
		Tools::String8 ProductGroupRoot;                                                           // 52, 8   the CME group these counts are for (tag 1151): ZC, SNVDA
		int32_t ProductGroupId = -1;                                                               // 60, 4
		int32_t RawMessages = 0;                                                                   // 64, 4
		double WeightedMessages = 0;                                                               // 68, 8
		double InverseQuantityTraded = 1;                                                          // 76, 8
		int32_t QuantityTraded = 0;                                                                // 84, 4
		double EMTWeightedMessages = 0;                                                            // 88, 8   the EMT's score: as WeightedMessages, without the overnight discount

		// Starts the next day once dateTime reaches the day's end; true when it did. The new day is today's if dateTime is
		// before today's TradeTime, else tomorrow's: a restart before the close must not skip that close.
		bool Reset(Tools::DateTime dateTime)
		{
			Tools::DateTime tradeDateTime = TradeDate.Add(TradeTime);
			if (dateTime >= tradeDateTime)
			{
				TradeDate = dateTime.Date();
				tradeDateTime = TradeDate.Add(TradeTime);
				if (dateTime >= tradeDateTime)
					TradeDate = TradeDate.AddDays(1);
				RawMessages = 0;
				WeightedMessages = 0;
				EMTWeightedMessages = 0;
				QuantityTraded = 0;
				InverseQuantityTraded = 1;
				return true;
			}
			return false;
		}

		double Efficiency() const
		{
			return WeightedMessages * InverseQuantityTraded;
		}

		double EMTEfficiency() const
		{
			return EMTWeightedMessages * InverseQuantityTraded;
		}

		void OnFill(int32_t quantity)
		{
			QuantityTraded += std::abs(quantity);
			InverseQuantityTraded = 1.0 / QuantityTraded;
		}

		// Whether one more message keeps the day within the EMT (TierEMT, EMT score) and the MEP tier it is in (Tier1-3, MEP score); a cancel always may.
		bool CanSend(OrderTargetAction orderTargetAction, bool isFrontMonthOutright, const CMEGetWeightedMessage& messageWeighter, int32_t& rawMessages, double& weightedMessages, double& emtWeightedMessages) const
		{
			rawMessages = RawMessages + 1;
			double emtWeightedMessage = 0;
			weightedMessages = WeightedMessages + messageWeighter.GetWeightedMessage(orderTargetAction, isFrontMonthOutright, emtWeightedMessage);
			emtWeightedMessages = EMTWeightedMessages + emtWeightedMessage;
			bool isWithinEMT = TierEMT.IsWithin(rawMessages, emtWeightedMessages * InverseQuantityTraded);
			bool isWithinMEP = GetMEPTier(rawMessages).IsWithin(rawMessages, weightedMessages * InverseQuantityTraded);
			return (isWithinEMT && isWithinMEP) || orderTargetAction == OrderTargetAction::Cancel;
		}

		// The MEP tier the day's raw messages fall in: the highest threshold passed (Tier1 has the highest), Tier3 below all.
		MessageEfficiencyTier GetMEPTier(int32_t rawMessages) const
		{
			return rawMessages > Tier1.DailyRawMessages ? Tier1 : rawMessages > Tier2.DailyRawMessages ? Tier2 : Tier3;
		}

		// How near the day is to an MEP breach, for display: the highest of Tier1-3's warning ratios.
		double GetMEPWarningRatio() const
		{
			return std::max(Tier1.GetWarningRatio(RawMessages, Efficiency()), std::max(Tier2.GetWarningRatio(RawMessages, Efficiency()), Tier3.GetWarningRatio(RawMessages, Efficiency())));
		}

		// Always sends, regardless of efficiency.
		bool Send(OrderTargetAction orderTargetAction, bool isFrontMonthOutright, const CMEGetWeightedMessage& messageWeighter)
		{
			int32_t rawMessages = 0;
			double weightedMessages = 0;
			double emtWeightedMessages = 0;
			bool canSend = CanSend(orderTargetAction, isFrontMonthOutright, messageWeighter, rawMessages, weightedMessages, emtWeightedMessages);
			RawMessages = rawMessages;
			WeightedMessages = weightedMessages;
			EMTWeightedMessages = emtWeightedMessages;
			return canSend;
		}

		// Permissive default (simulation): tiers so high every message is allowed.
		static MessageEfficiency GetMaxLimits(Tools::String8 productGroupRoot)
		{
			MessageEfficiency messageEfficiency;
			messageEfficiency.ProductGroupRoot = productGroupRoot;
			messageEfficiency.TierEMT = messageEfficiency.Tier1 = messageEfficiency.Tier2 = messageEfficiency.Tier3 = MessageEfficiencyTier{ .DailyRawMessages = INT32_MAX, .Benchmark = INT32_MAX };
			return messageEfficiency;
		}

		// Realtime default for a group with no file: no MEP program (tiers of 0), and CME's EMT, which applies to every group.
		static MessageEfficiency GetMinLimits(Tools::String8 productGroupRoot)
		{
			MessageEfficiency messageEfficiency;
			messageEfficiency.ProductGroupRoot = productGroupRoot;
			messageEfficiency.TierEMT = MessageEfficiencyTier{ .DailyRawMessages = 1'000'000, .Benchmark = 500 };
			return messageEfficiency;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = MessageEfficiency;
			static constexpr auto value = glz::object(
				"Efficiency", glz::custom<glz::skip{}, &T::Efficiency>,
				"EMTEfficiency", glz::custom<glz::skip{}, &T::EMTEfficiency>,
				"Header", &T::Header,
				"TradeDate", &T::TradeDate,
				"TradeTime", &T::TradeTime,
				"TierEMT", &T::TierEMT,
				"Tier1", &T::Tier1,
				"Tier2", &T::Tier2,
				"Tier3", &T::Tier3,
				"ProductGroupRoot", &T::ProductGroupRoot,
				"ProductGroupId", &T::ProductGroupId,
				"RawMessages", &T::RawMessages,
				"WeightedMessages", &T::WeightedMessages,
				"InverseQuantityTraded", &T::InverseQuantityTraded,
				"QuantityTraded", &T::QuantityTraded,
				"EMTWeightedMessages", &T::EMTWeightedMessages
			);
		};
	};
	static_assert(Tools::PlainOldData<MessageEfficiency>);
	static_assert(sizeof(MessageEfficiency) == 96 && offsetof(MessageEfficiency, TradeDate) == 4 && offsetof(MessageEfficiency, TierEMT) == 20
		&& offsetof(MessageEfficiency, ProductGroupRoot) == 52 && offsetof(MessageEfficiency, ProductGroupId) == 60 && offsetof(MessageEfficiency, RawMessages) == 64
		&& offsetof(MessageEfficiency, WeightedMessages) == 68 && offsetof(MessageEfficiency, InverseQuantityTraded) == 76
		&& offsetof(MessageEfficiency, QuantityTraded) == 84 && offsetof(MessageEfficiency, EMTWeightedMessages) == 88,
		"MessageEfficiency must match the C# row (96 bytes)");

	struct RateLimit
	{
		Tools::Duration Duration = Tools::Duration::FromNanoseconds(0); //  0, 8
		int32_t Limit = 0;                                              //  8, 4
		int32_t RateLimitId = 0;                                        // 12, 4   0 as C#'s new RateLimit(); -1 from the (Duration, Limit) constructor, as C#'s

		RateLimit() = default;

		RateLimit(Tools::Duration duration, int32_t limit) : Duration(duration), Limit(limit), RateLimitId(-1)
		{
		}

		bool operator==(const RateLimit&) const = default;   // C#'s record struct

		// Unlimited in a 1 second window: only the 255-per-bucket burst cap remains (see Spec.md).
		static RateLimit GetMaxLimits(int32_t rateLimitId)
		{
			RateLimit rateLimit(Tools::Duration::FromSeconds(static_cast<int64_t>(1)), std::numeric_limits<int32_t>::max());
			rateLimit.RateLimitId = rateLimitId;
			return rateLimit;
		}

		static RateLimit GetMinLimits(int32_t rateLimitId)
		{
			RateLimit rateLimit(Tools::Duration::FromSeconds(static_cast<int64_t>(1)), 0);
			rateLimit.RateLimitId = rateLimitId;
			return rateLimit;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = RateLimit;
			static constexpr auto value = glz::object(
				"Duration", &T::Duration,
				"Limit", &T::Limit,
				"RateLimitId", &T::RateLimitId
			);
		};
	};
	static_assert(sizeof(RateLimit) == 16, "RateLimit must be 16 bytes");

	// A rolling-window throttle in 64 bytes, so it can live in a shared array and the GUI can read
	// it from another process. Exact send timestamps are replaced by BucketCount coarse buckets;
	// they span one bucket MORE than Duration, so the count covers a superset of the window and can
	// only over-state it, never under-state it. A bucket refuses at 255, which is the burst limit.
	// Total is the running sum of the buckets, so a send never loops over them (see Spec.md).
	struct RollingRateLimit
	{
		static constexpr int32_t BucketCount = 32;

		Execution::RateLimit RateLimit;   //  0, 16
		Tools::Timestamp BucketTimestamp; // 16, 8   start of the newest bucket
		int32_t BucketIndex = 0;          // 24, 4   newest bucket
		int32_t Total = 0;                // 28, 4   sum of Counts, kept as they change
		uint8_t Counts[BucketCount] = {}; // 32, 32
		                                  // = 64

		RollingRateLimit() = default;

		explicit RollingRateLimit(Execution::RateLimit rateLimit)
		{
			RateLimit = rateLimit;
			BucketTimestamp = Tools::Timestamp(0); // nanos 0: the first send rolls the whole ring forward
		}

		// Messages sent in the window ending at timestamp, rounded UP to a bucket boundary. Safe
		// from a reader in another process: it mutates nothing and decays at the reader's own clock.
		[[nodiscard]] int32_t GetCount(Tools::Timestamp timestamp) const
		{
			// Step 1: how many whole buckets have passed since the writer last rolled
			int64_t elapsedNanoseconds = timestamp.NanosSinceEpoch - BucketTimestamp.NanosSinceEpoch;
			int64_t expiredBuckets = elapsedNanoseconds <= 0 ? 0 : elapsedNanoseconds / BucketNanoseconds();

			// Step 2: the whole ring has aged out, nothing is in the window
			if (expiredBuckets >= BucketCount)
				return 0;

			// Step 3: start from the running total, which covers every bucket as of that last roll
			int32_t count = Total;

			// Step 4: take off the oldest buckets that have expired since, usually none
			for (int64_t offset = BucketCount - expiredBuckets; offset < BucketCount; offset++)
			{
				int32_t bucketIndex = BucketIndex - static_cast<int32_t>(offset);
				if (bucketIndex < 0)
					bucketIndex += BucketCount;
				count -= Counts[bucketIndex];
			}
			return count;
		}

		bool TrySendOrder(Tools::Timestamp timestamp)
		{
			// Step 1: roll the ring up to now, so nothing in it is expired and Total is the count
			Advance(timestamp);

			// Step 2: the window is full
			if (Total >= RateLimit.Limit)
				return false;

			// Step 3: the newest bucket is at its burst cap; refuse rather than wrap
			uint8_t& count = Counts[BucketIndex];
			if (count == UINT8_MAX)
				return false;

			// Step 4: record the send in the newest bucket and in the running total
			count++;
			Total++;
			return true;
		}

		// Counts a send that goes out regardless of the limit, a cancel; the bucket still stops at 255 rather than wrapping.
		void SendOrder(Tools::Timestamp timestamp)
		{
			// Step 1: roll the ring up to now, so nothing in it is expired and Total is the count
			Advance(timestamp);

			// Step 2: the newest bucket is at its burst cap; leave the count rather than wrap
			uint8_t& count = Counts[BucketIndex];
			if (count == UINT8_MAX)
				return;

			// Step 3: record the send in the newest bucket and in the running total
			count++;
			Total++;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = RollingRateLimit;
			static constexpr auto value = glz::object(
				"RateLimit", &T::RateLimit,
				"BucketTimestamp", &T::BucketTimestamp,
				"BucketIndex", &T::BucketIndex,
				"Total", &T::Total,
				"Counts", &T::Counts
			);
		};

	private:
		// BucketCount-1, not BucketCount: the buckets then span Duration + one bucket, which is what keeps the count conservative.
		ALWAYS_INLINE int64_t BucketNanoseconds() const
		{
			return RateLimit.Duration.TotalNanoseconds / (BucketCount - 1);
		}

		// Rolls the newest bucket forward to timestamp, zeroing every bucket it passes.
		void Advance(Tools::Timestamp timestamp)
		{
			// Step 1: still inside the newest bucket, nothing to roll; this is the common case
			int64_t bucketNanoseconds = BucketNanoseconds();
			int64_t elapsedNanoseconds = timestamp.NanosSinceEpoch - BucketTimestamp.NanosSinceEpoch;
			if (elapsedNanoseconds < bucketNanoseconds)
				return;

			// Step 2: a whole ring's worth has passed, start again from empty at this timestamp
			int64_t steps = elapsedNanoseconds / bucketNanoseconds;
			if (steps >= BucketCount)
			{
				std::memset(Counts, 0, sizeof(Counts));
				Total = 0;
				BucketIndex = 0;
				BucketTimestamp = timestamp;
				return;
			}

			// Step 3: step the newest bucket forward, zeroing each bucket it lands on and taking it off Total
			for (int64_t step = 0; step < steps; step++)
			{
				BucketIndex = BucketIndex + 1 < BucketCount ? BucketIndex + 1 : 0;
				Total -= Counts[BucketIndex];
				Counts[BucketIndex] = 0;
			}

			// Step 4: the newest bucket starts on the boundary the steps carried it to, not at
			// timestamp, so buckets stay aligned
			BucketTimestamp = BucketTimestamp + Tools::Duration::FromNanoseconds(steps * bucketNanoseconds);
		}
	};
	static_assert(sizeof(RollingRateLimit) == 64, "RollingRateLimit must be 64 bytes");
	static_assert(offsetof(RollingRateLimit, BucketTimestamp) == 16 && offsetof(RollingRateLimit, BucketIndex) == 24
		&& offsetof(RollingRateLimit, Total) == 28 && offsetof(RollingRateLimit, Counts) == 32);
	static_assert(Tools::PlainOldData<RollingRateLimit>, "RollingRateLimit must be unmanaged");
#pragma pack(pop)
}
//END_FILE HFT/Execution/RateLimit.hpp
