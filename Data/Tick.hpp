//BEGIN_FILE HFT/Data/Tick.hpp
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <span>
#include <sstream>
#include <cstring>
#include <iostream>

#include "Json.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"

namespace Data
{
	enum class Side : int8_t
	{
		Flat = 0,
		Buy = 1,
		Sell = -1,
	};
	enum class TickType : int8_t
	{
        Trade = 0,
        Quote = 1,
        MarketByPrice = 2,
        MarketByPriceSnapshot = 3,
        MarketByPriceUpdate = 4,
        MarketByPricePartialUpdate = 5,
        MarketByPriceDelta = 6,
        Settlement = 7,
        // 20, not 13: the audit's first-byte switch spans OrderType 10..16, so a tick that is
        // ever audited must not collide. (C# also holds 8..12 for MarketByOrder.)
        TradingStatus = 20,
	};

	// Coarse trading-session state, folded down from CME MDP 3.0 SecurityTradingStatus (tag 326).
	// JSON/glaze reflection is automatic via the generic glz::meta<T> enum specialization in
	// Json.hpp (serialized by name, e.g. "Open"), so no per-enum glaze block is required.
	enum class TradingStatus : uint8_t
	{
		Unknown = 0,   // uninitialized, CME UnknownorInvalid(20) / NoValue(255)
		Open,          // ReadyToTrade(17)
		Closed,        // Close(4), NotAvailableForTrading(18), PostClose(26)
		Auction,       // PreOpen(21), NewPriceIndication(15), PreCross(24), Cross(25)
		Halted,        // TradingHalt(2)
	};
#pragma pack(push, 1)

	struct Level
	{
		int32_t Ticks;
		int32_t Quantity;

		std::string ToString() const
		{
			std::stringstream ss;
			ss << "(" << Ticks << ", " << Quantity << ")";
			return ss.str();
		}
		
        struct glaze
        {
            using T = Level;
            static constexpr auto value = glz::object(
                "Ticks", &T::Ticks,
                "Quantity", &T::Quantity
            );
		};
    };

    struct TickHeader
	{
		Data::TickType TickType;
		int8_t Reserved[3] = {0, 0, 0};
		int32_t InstrumentId;
		Tools::Timestamp ExchangeTimestamp;
		Tools::Timestamp SendingTimestamp;
		Tools::Timestamp NicTimestamp;
		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}
		
		struct glaze
        {
            using T = TickHeader;
            static constexpr auto value = glz::object(
                "TickType", &T::TickType,
                "InstrumentId", &T::InstrumentId,
                "ExchangeTimestamp", &T::ExchangeTimestamp,
				"SendingTimestamp", &T::SendingTimestamp,
                "NicTimestamp", &T::NicTimestamp
            );
		};
	};


	struct Quote
	{
		double TickSize;
		Level Bid;
		Level Ask;

		double MicroPrice() const
		{
			return (Bid.Ticks * Ask.Quantity + Ask.Ticks * Bid.Quantity) * TickSize / (Bid.Quantity + Ask.Quantity);
		}

		double MidPrice() const
		{
			return (Bid.Ticks + Ask.Ticks) * 0.5 * TickSize;
		}

		double BidPrice() const
		{
			return Bid.Ticks * TickSize;
		}

		double AskPrice() const
		{
			return Ask.Ticks * TickSize;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}
		
        struct glaze
        {
            using T = Quote;
            static constexpr auto value = glz::object(
                "MicroPrice", glz::custom<glz::skip{}, &T::MicroPrice>,
                "MidPrice", glz::custom<glz::skip{}, &T::MidPrice>,
                "BidPrice", glz::custom<glz::skip{}, &T::BidPrice>,
                "AskPrice", glz::custom<glz::skip{}, &T::AskPrice>,
                "TickSize", &T::TickSize,
                "Bid", &T::Bid,
                "Ask", &T::Ask
            );
		};
	};

	struct Settlement
	{
		Data::TickHeader TickHeader;
		double Price;
		uint8_t _reserved[64 - sizeof(Data::TickHeader) - sizeof(double)] = {};

		Settlement() = default;
		Settlement(int32_t instrumentId, Tools::Timestamp timestamp, double price)
			: TickHeader{ .TickType = Data::TickType::Settlement, .InstrumentId = instrumentId, .ExchangeTimestamp = timestamp, .SendingTimestamp = timestamp, .NicTimestamp = timestamp }, Price(price) {}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Settlement;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"Price", &T::Price
			);
		};
	};

	static_assert(Tools::PlainOldData<Settlement>);
	static_assert(sizeof(Settlement) == 64);
	static_assert(offsetof(Settlement, Price) == 32);

	// Trading-status transition for one instrument, broadcast on its data ring. The convenience
	// ctor stamps ONE timestamp into all three header clocks - that is the simulator's shortcut,
	// not the contract: the live path fills exchange/sending/NIC from the SecurityStatus message.
	struct TradingStatusUpdate
	{
		Data::TickHeader TickHeader;
		Data::TradingStatus TradingStatus;
		uint8_t _pad[64 - sizeof(Data::TickHeader) - sizeof(Data::TradingStatus)] = {};

		TradingStatusUpdate() = default;

		TradingStatusUpdate(int32_t instrumentId, Tools::Timestamp timestamp, Data::TradingStatus tradingStatus)
		{
			TickHeader.TickType = Data::TickType::TradingStatus;
			TickHeader.InstrumentId = instrumentId;
			TickHeader.ExchangeTimestamp = timestamp;
			TickHeader.SendingTimestamp = timestamp;
			TickHeader.NicTimestamp = timestamp;
			TradingStatus = tradingStatus;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = TradingStatusUpdate;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"TradingStatus", &T::TradingStatus
			);
		};
	};

	static_assert(Tools::PlainOldData<TradingStatusUpdate>);
	static_assert(sizeof(TradingStatusUpdate) == 64, "TradingStatusUpdate must be 64 bytes");
	static_assert(offsetof(TradingStatusUpdate, TradingStatus) == 32);

	/// <summary>
	/// Market-by-Price wire message: header + counts + trailing Level arrays (bids then asks).
	/// Layout:
	/// [ TickHeader | BidsCount:int32_t | AsksCount:int32_t | bids[0..BidsCount-1] | asks[0..AsksCount-1] ]
	/// </summary>
	struct MarketByPrice
	{
		Data::TickHeader TickHeader;
		int32_t BidsCount;
		int32_t AsksCount;
		std::string ToString() const
		{
            return Tools::Json::Serialize(*this);
		}
		
        

        // The levels live behind the struct, so the getters read past it, as C#'s do.
        struct glaze
        {
            static std::string BidsAsString(const MarketByPrice& mbp)
            {
                return mbp.BidsAsString();
            }

            static std::string AsksAsString(const MarketByPrice& mbp)
            {
                return mbp.AsksAsString();
            }

            using T = MarketByPrice;
            static constexpr auto value = glz::object(
                "BidsAsString", glz::custom<glz::skip{}, &BidsAsString>,
                "AsksAsString", glz::custom<glz::skip{}, &AsksAsString>,
                "TickHeader", &T::TickHeader,
                "BidsCount", &T::BidsCount,
                "AsksCount", &T::AsksCount
            );
	    };
// ----- Pointer helpers (unsafe equivalence) -----

		static Level* GetBidsPtr(MarketByPrice* mbpPtr)
		{
			return reinterpret_cast<Level*>(reinterpret_cast<int8_t*>(mbpPtr) + sizeof(MarketByPrice));
		}

		static const Level* GetBidsPtr(const MarketByPrice* mbpPtr)
		{
			return reinterpret_cast<const Level*>(reinterpret_cast<const int8_t*>(mbpPtr) + sizeof(MarketByPrice));
		}

		static Level* GetAsksPtr(MarketByPrice* mbpPtr)
		{
			return GetBidsPtr(mbpPtr) + mbpPtr->BidsCount;
		}

		static const Level* GetAsksPtr(const MarketByPrice* mbpPtr)
		{
			return GetBidsPtr(mbpPtr) + mbpPtr->BidsCount;
		}

		std::string BidsAsString() const
		{
			const Level* bidsPtr = GetBidsPtr(this);
			std::span<const Level> bids(bidsPtr, static_cast<uint32_t>(BidsCount));
			return ToString(bids);
		}

		std::string AsksAsString() const
		{
			const Level* asksPtr = GetAsksPtr(this);
			std::span<const Level> asks(asksPtr, static_cast<uint32_t>(AsksCount));
			return ToString(asks);
		}

		static std::string ToString(std::span<const Level> levels)
		{
			std::stringstream sb;
			sb << "[";
			
			int32_t count = static_cast<int32_t>(levels.size());
			for (int32_t i = 0; i < count; i++)
			{
				if (i > 0) 
					sb << ", ";
					
				sb << levels[static_cast<uint32_t>(i)].ToString();
			}
			
			sb << "]";
			return sb.str();
		}

		// ----- Size helpers -----

		int32_t SizeOf() const
		{
			return SizeOf(BidsCount, AsksCount);
		}

		int32_t SizeOfLevels() const
		{
			return (BidsCount + AsksCount) * static_cast<int32_t>(sizeof(Level));
		}

		static constexpr int32_t SizeOf(int32_t bidsCount, int32_t asksCount)
		{
			return static_cast<int32_t>(sizeof(MarketByPrice) + static_cast<size_t>(bidsCount + asksCount) * sizeof(Level));
		}

		// ===== Instance Span-based accessors =====

		/// <summary>Span over bids stored immediately after the header.</summary>
		std::span<Level> BidsAsSpan(std::span<uint8_t> src)
		{
			int32_t headerBytes = static_cast<int32_t>(sizeof(MarketByPrice));
			return std::span<Level>(reinterpret_cast<Level*>(src.data() + headerBytes), static_cast<uint32_t>(BidsCount));
		}

		std::span<const Level> BidsAsSpan(std::span<const uint8_t> src) const
		{
			int32_t headerBytes = static_cast<int32_t>(sizeof(MarketByPrice));
			return std::span<const Level>(reinterpret_cast<const Level*>(src.data() + headerBytes), static_cast<uint32_t>(BidsCount));
		}

		/// <summary>Span over asks stored after the bids block.</summary>
		std::span<Level> AsksAsSpan(std::span<uint8_t> src)
		{
			int32_t headerBytes = static_cast<int32_t>(sizeof(MarketByPrice));
			int32_t levelBytes = static_cast<int32_t>(sizeof(Level));
			int32_t bidsBytes = BidsCount * levelBytes;
			
			return std::span<Level>(reinterpret_cast<Level*>(src.data() + headerBytes + bidsBytes), static_cast<uint32_t>(AsksCount));
		}

		std::span<const Level> AsksAsSpan(std::span<const uint8_t> src) const
		{
			int32_t headerBytes = static_cast<int32_t>(sizeof(MarketByPrice));
			int32_t levelBytes = static_cast<int32_t>(sizeof(Level));
			int32_t bidsBytes = BidsCount * levelBytes;
			return std::span<const Level>(reinterpret_cast<const Level*>(src.data() + headerBytes + bidsBytes), static_cast<uint32_t>(AsksCount));
		}


		static MarketByPrice& SnapshotAsUpdate(std::span<const uint8_t> past, std::span<const uint8_t> future, std::span<uint8_t>& dst)
		{
			const MarketByPrice& pastMbp = *reinterpret_cast<const MarketByPrice*>(past.data());
			const MarketByPrice& futureMbp = *reinterpret_cast<const MarketByPrice*>(future.data());

			int32_t maxBidChanges = pastMbp.BidsCount + futureMbp.BidsCount;
			int32_t maxAskChanges = pastMbp.AsksCount + futureMbp.AsksCount;
			int32_t maxSize = SizeOf(maxBidChanges, maxAskChanges);
			
			if (static_cast<int32_t>(dst.size()) < maxSize)
				throw std::invalid_argument("Destination span too small");

			MarketByPrice& updateMbp = *reinterpret_cast<MarketByPrice*>(dst.data());
			updateMbp = MarketByPrice
			{
				.TickHeader = Data::TickHeader
                {
					.TickType = TickType::MarketByPriceUpdate,
					.InstrumentId = futureMbp.TickHeader.InstrumentId,
					.ExchangeTimestamp = futureMbp.TickHeader.ExchangeTimestamp,
					.SendingTimestamp = futureMbp.TickHeader.SendingTimestamp,
					.NicTimestamp = futureMbp.TickHeader.NicTimestamp
				},
				.BidsCount = 0,
				.AsksCount = 0
			};

			std::span<const Level> pastBids = pastMbp.BidsAsSpan(past);
			std::span<const Level> pastAsks = pastMbp.AsksAsSpan(past);
			std::span<const Level> futureBids = futureMbp.BidsAsSpan(future);
			std::span<const Level> futureAsks = futureMbp.AsksAsSpan(future);

			updateMbp.BidsCount = maxBidChanges;
			std::span<Level> dstBids = updateMbp.BidsAsSpan(dst);
			
			int32_t bidsWritten = DiffBids(pastBids, futureBids, dstBids);
			updateMbp.BidsCount = bidsWritten;

			updateMbp.AsksCount = maxAskChanges;
			std::span<Level> dstAsks = updateMbp.AsksAsSpan(dst);

			int32_t asksWritten = DiffAsks(pastAsks, futureAsks, dstAsks);
			updateMbp.AsksCount = asksWritten;

            dst = dst.subspan(0, static_cast<size_t>(updateMbp.SizeOf()));
			return updateMbp;
		}

	private:
		template <bool IsAsks>
		static int32_t Diff(std::span<const Level> past, std::span<const Level> future, std::span<Level> update)
		{
			uint32_t iPast = 0;
			uint32_t iFuture = 0;
			uint32_t iUpdate = 0;

			uint32_t pastLen = static_cast<uint32_t>(past.size());
			uint32_t futureLen = static_cast<uint32_t>(future.size());

			while (iPast < pastLen && iFuture < futureLen)
			{
				int32_t pastTicks = past[iPast].Ticks;
				int32_t futureTicks = future[iFuture].Ticks;

				if (pastTicks == futureTicks)
				{
					int32_t pastQty = past[iPast].Quantity;
					int32_t futureQty = future[iFuture].Quantity;
					
					if (pastQty != futureQty)
						update[iUpdate++] = future[iFuture];
						
					iPast++;
					iFuture++;
				}
				else
				{
					bool isPastMissingInFuture = false;
					
					if constexpr (IsAsks)
						isPastMissingInFuture = futureTicks > pastTicks;
					else
						isPastMissingInFuture = futureTicks < pastTicks;
						
					if (isPastMissingInFuture)
					{
						update[iUpdate++] = Level { .Ticks = pastTicks, .Quantity = 0 };
						iPast++;
					}
					else
					{
						update[iUpdate++] = future[iFuture];
						iFuture++;
					}
				}
			}

			while (iFuture < futureLen)
			{
				update[iUpdate++] = future[iFuture];
				iFuture++;
			}

			while (iPast < pastLen)
			{
				int32_t removedTicks = past[iPast].Ticks;
				update[iUpdate++] = Level { .Ticks = removedTicks, .Quantity = 0 };
				iPast++;
			}

			return static_cast<int32_t>(iUpdate);
		}

		static int32_t DiffBids(std::span<const Level> pastBids, std::span<const Level> futureBids, std::span<Level> dst)
		{
			return Diff<false>(pastBids, futureBids, dst);
		}

		static int32_t DiffAsks(std::span<const Level> pastAsks, std::span<const Level> futureAsks, std::span<Level> dst)
		{
			return Diff<true>(pastAsks, futureAsks, dst);
		}
	};

	// One matching event in one packet: every price one aggressor traded at, with the lots there, one level per price. So a Trade has
	// one aggressor (Direction), one exchange timestamp and one NIC timestamp. A matching event too big for one packet comes in two
	// packets and is two Trades. The live feed sends a Trade ahead of the book message that tells the same change (see Spec.md
	// "A trade moves the book"). Variable length, like MarketByPrice:
	// [ TickHeader | Direction:int8_t | LevelsCount:int32_t | levels[0..LevelsCount-1] ]
	struct Trade
	{
		Data::TickHeader TickHeader;
		int8_t Direction;      // the aggressor's side: +1 a buyer took asks, -1 a seller hit bids, 0 no aggressor
		int32_t LevelsCount;

		// The most levels a trade's change of the book can hold: one side's capacity (SideByPrice64::Capacity, asserted there)
		static constexpr int32_t s_deltaLevelsCapacity = 64;

		Trade() = default;
		Trade(int32_t instrumentId, Tools::Timestamp exchangeTimestamp, Tools::Timestamp sendingTimestamp, Tools::Timestamp nicTimestamp, int8_t direction, int32_t levelsCount)
			: TickHeader{ .TickType = Data::TickType::Trade, .InstrumentId = instrumentId, .ExchangeTimestamp = exchangeTimestamp, .SendingTimestamp = sendingTimestamp, .NicTimestamp = nicTimestamp },
			  Direction(direction), LevelsCount(levelsCount) {}

		int32_t SizeOf() const
		{
			return SizeOf(LevelsCount);
		}

		static constexpr int32_t SizeOf(int32_t levelsCount)
		{
			return static_cast<int32_t>(sizeof(Trade) + static_cast<size_t>(levelsCount) * sizeof(Level));
		}

		// The most bytes the change of this trade's levels takes as a book message: a level is written only where the book holds one,
		// so never more than one side holds
		int32_t SizeOfDelta() const
		{
			return MarketByPrice::SizeOf(std::min(LevelsCount, s_deltaLevelsCapacity), 0);
		}

		static constexpr int32_t s_maxSizeOfDelta = MarketByPrice::SizeOf(s_deltaLevelsCapacity, 0);

		std::span<Level> LevelsAsSpan(std::span<uint8_t> src) const
		{
			return std::span<Level>(reinterpret_cast<Level*>(src.data() + sizeof(Trade)), static_cast<size_t>(LevelsCount));
		}

		std::span<const Level> LevelsAsSpan(std::span<const uint8_t> src) const
		{
			return std::span<const Level>(reinterpret_cast<const Level*>(src.data() + sizeof(Trade)), static_cast<size_t>(LevelsCount));
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Trade;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"Direction", &T::Direction,
				"LevelsCount", &T::LevelsCount
			);
		};
	};

	static_assert(Tools::PlainOldData<Trade>);
	static_assert(sizeof(Trade) == 37);
	static_assert(offsetof(Trade, Direction) == 32);
	static_assert(offsetof(Trade, LevelsCount) == 33);
#pragma pack(pop)
}

//END_FILE HFT/Data/Tick.hpp