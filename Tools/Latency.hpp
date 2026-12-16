//BEGIN_FILE HFT/Tools/Latency.hpp
#pragma once

#include <cstdint>
#include <algorithm>
#include <span>
#include <functional>
#include <chrono>
#include <array>
#include "Timestamp.hpp"

namespace Tools
{
	enum class CallId : int32_t
	{
		// --- Client Layer (0 - 99) ---
		ClientReadExecution = 0,
		ClientReadData = 1,
		ClientOnSocketMessage = 2,
		ClientOnMarketByPriceDelta = 3,
		ClientOnTrade = 4,
		ClientOnFill = 5,
		ClientOnOrderState = 6,
		ClientOnOrderRejected = 7,
		ClientOnOrderTarget = 8,
		ClientCreate = 9,
		ClientAmend = 10,
		ClientValidate = 11,
		ClientSend = 12,
		ClientWrite = 13,

		// --- Risk Layer (100 - 199) ---
		RiskLayerValidateOrder = 100,

		// --- Instrument Layer (200 - 299) ---
		InstrumentOnMarketByPrice = 200,
		InstrumentOnTrade = 201,
		InstrumentTryGetQuote = 202,
		InstrumentMarketByPriceCopy = 203,
		InstrumentGetProfit = 204,
		InstrumentGetSeq = 205,
		InstrumentIfMarketByPriceChanged = 206,

		// --- Position Layer (300 - 399) ---
		PositionTryGetQuote = 300,
		PositionGetActiveTargets = 301,
		PositionOnFill = 302,
		PositionOnOrderActive = 303,
		PositionOnOrderDone = 304,
		PositionCalculateProfit = 305,

		// --- Algo / Strategy Layer (400 - 499) ---
		AlgoExecute = 400,
		AlgoTarget = 401,
		AlgoAggregateTargets = 402,
		AlgoZipperMerge = 403,
		AlgoNewOrder = 404,
		AlgoNewAmend = 405,
		AlgoSend = 406,

		// --- Market Data / OrderBook (500 - 599) ---
		MarketByPriceTrySetBid = 500,
		MarketByPriceTrySetAsk = 501,
		MarketByPriceGetBid = 502,
		MarketByPriceGetAsk = 503,
		MarketByPriceCopyToSnapshot = 504,
		SideByPriceTrySetQuantity = 505,
		SideByPriceGetQuantity = 506,

		// --- Socket / IPC Memory (600 - 699) ---
		SocketTryRead = 600,
		SocketWrite = 601,
		MemoryTryRead = 602,
		MemoryWriteToRing = 603,
		SharedArrayRead = 604,
		SharedArrayWrite = 605,
		SeqLockBeginRead = 606,
		SeqLockEndWrite = 607,

		MaxCallId = 1024
	};

	struct LatencyRecord
	{
		int32_t CallId;
		int64_t StartTicks;
		int64_t ChildrenTicks;
		int64_t TotalTicks;

		[[nodiscard]] Tools::Duration ExclusiveDuration() const noexcept
		{
			return Tools::Duration::FromNanoseconds(std::max<int64_t>(0, TotalTicks - ChildrenTicks));
		}

		[[nodiscard]] Tools::Duration TotalDuration() const noexcept
		{
			return Tools::Duration::FromNanoseconds(TotalTicks);
		}

		[[nodiscard]] Tools::Duration ChildrenDuration() const noexcept
		{
			return Tools::Duration::FromNanoseconds(ChildrenTicks);
		}
	};

	// A zero-allocation, stack-only timer. Auto-flushes to subscribers when the root call finishes. Tracks both inclusive and
	// exclusive execution times.
	class Latency
	{
	private:
		static constexpr int32_t MaxRecords = 1024;

	public:
		static inline std::function<void(std::span<const LatencyRecord>)> OnFlush = nullptr;
		static constexpr double NanosPerTick = 1.0;

	private:
		static inline thread_local std::array<LatencyRecord, MaxRecords> s_records{};
		static inline thread_local int32_t s_count = 0;
		static inline thread_local int32_t s_stackDepth = 0;
		static inline thread_local int32_t s_currentParentIndex = -1;

		int32_t _recordIndex;
		int32_t _parentIndex;
		int64_t _startTicks;
		bool _isCanceled;

		static void FlushAndClear()
		{
			if (OnFlush && s_count > 0)
			{
				OnFlush(std::span<const LatencyRecord>(s_records.data(), static_cast<size_t>(std::min(s_count, MaxRecords))));   // Why min: probes past MaxRecords were counted but not stored
			}

			s_count = 0;
			s_currentParentIndex = -1;
		}

	public:
		Latency(const Latency&) = delete;
		Latency& operator=(const Latency&) = delete;
		Latency(Latency&&) = delete;
		Latency& operator=(Latency&&) = delete;

		explicit Latency(CallId callId) : Latency(static_cast<int32_t>(callId))
		{
		}

		explicit Latency(int32_t callId) : _recordIndex(-1), _parentIndex(s_currentParentIndex), _startTicks(0), _isCanceled(false)
		{
			if (!OnFlush)   // Why: a probe nobody listens to measures nothing; 47 million a day cost a C# backtest 0.9 s (C# patch_log.md 2026-11-04)
			{
				return;
			}

			_startTicks = GetTimestamp();

			_recordIndex = s_count++;
			s_stackDepth++;
			s_currentParentIndex = _recordIndex;

			if (_recordIndex < MaxRecords)
			{
				LatencyRecord& record = s_records[static_cast<size_t>(_recordIndex)];
				record.CallId = callId;
				record.StartTicks = _startTicks;
				record.ChildrenTicks = 0;
				record.TotalTicks = 0;
			}
		}

		// The probe clock, in Stopwatch ticks (NanosPerTick converts them).
        static inline int64_t GetTimestamp() noexcept
		{
			return std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now().time_since_epoch()
			).count();
		}

		// Hands OnFlush a duration measured elsewhere (e.g. from message timestamps) as one record of its own, apart from any open probe.
		static void Record(int32_t callId, Tools::Duration duration) noexcept
		{
			if (!OnFlush)
			{
				return;
			}

			LatencyRecord record{};
			record.CallId = callId;
			record.StartTicks = GetTimestamp();
			record.ChildrenTicks = 0;
			record.TotalTicks = duration.TotalNanoseconds;
			OnFlush(std::span<const LatencyRecord>(&record, 1));
		}

		void Cancel() noexcept
		{
			_isCanceled = true;
		}

		~Latency()
		{
			if (_recordIndex < 0)   // this probe was skipped: nothing to balance, whoever subscribed meanwhile
			{
				return;
			}

			s_stackDepth--;

			if (_recordIndex == s_currentParentIndex)
			{
				s_currentParentIndex = _parentIndex;
			}

			if (_isCanceled)
			{
				if (_recordIndex == s_count - 1)
				{
					s_count--;
				}

				if (s_stackDepth == 0)
				{
					FlushAndClear();
				}
				
				return;
			}

			int64_t endTicks = GetTimestamp();
			int64_t totalTicks = endTicks - _startTicks;

			if (_recordIndex < MaxRecords)
			{
				s_records[static_cast<size_t>(_recordIndex)].TotalTicks = totalTicks;

				if (_parentIndex >= 0 && _parentIndex < MaxRecords)
				{
					s_records[static_cast<size_t>(_parentIndex)].ChildrenTicks += totalTicks;
				}
			}

			if (s_stackDepth == 0)
			{
				FlushAndClear();
			}
		}
	};
}
//END_FILE HFT/Tools/Latency.hpp