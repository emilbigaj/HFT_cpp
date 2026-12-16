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
#include <vector>

#include "Json.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"
#include "Venue.hpp"

namespace Data
{
	enum class Side : int8_t
	{
		Flat = 0,
		Buy = 1,
		Sell = -1,
	};
	// Who started a trade. Buy, Sell and None keep the +1, -1 and 0 the Trade message carried before this enum, which the C++
	// server sends too: never renumber (see Spec.md "Who started a trade").
	enum class AggressorSide : int8_t
	{
		Sell = -1,     // a seller hit the bids
		None = 0,      // no aggressor known
		Buy = 1,       // a buyer took the asks
		Auction = 2,   // an auction's uncross: both sides matched at once, no aggressor
		Hidden = 3,        // against liquidity the book never showed (a hidden or midpoint order): no displayed level was taken
		ImpliedBuy = 4,    // a buyer's lots that matched through implied liquidity: no outright level here was taken (see Spec.md "Implied trades")
		ImpliedSell = 5,   // a seller's lots that matched through implied liquidity: no outright level here was taken
		LegBuy = 6,        // a buyer in another book whose implied match took displayed asks here
		LegSell = 7,       // a seller in another book whose implied match took displayed bids here
	};

	struct AggressorSides
	{
		// The direction of an aggressor in this book, for order flow: +1 a buyer, -1 a seller, outright or implied; 0 none, auction,
		// hidden, and a leg (its aggressor was in another book, where it counts). Never what a trade took off the book: see TryGetTakenSide.
		static constexpr int32_t GetSign(AggressorSide aggressorSide)
		{
			return aggressorSide == AggressorSide::Buy || aggressorSide == AggressorSide::ImpliedBuy ? 1
				: aggressorSide == AggressorSide::Sell || aggressorSide == AggressorSide::ImpliedSell ? -1 : 0;
		}

		// The book side a trade took displayed lots from: the asks for a buy, the bids for a sell, here or through a leg. Returns
		// false for a trade that took none: implied, auction, hidden or unknown.
		static constexpr bool TryGetTakenSide(AggressorSide aggressorSide, Side& takenSide)
		{
			takenSide = aggressorSide == AggressorSide::Buy || aggressorSide == AggressorSide::LegBuy ? Side::Sell : Side::Buy;
			return aggressorSide == AggressorSide::Buy || aggressorSide == AggressorSide::Sell || aggressorSide == AggressorSide::LegBuy || aggressorSide == AggressorSide::LegSell;
		}

		// True for a seller, here, through other books or through a leg: its print rides a market-by-order message's ask array.
		static constexpr bool IsSeller(AggressorSide aggressorSide)
		{
			return aggressorSide == AggressorSide::Sell || aggressorSide == AggressorSide::ImpliedSell || aggressorSide == AggressorSide::LegSell;
		}
	};

	// dont ever edit this! TickHistory will break.
	// Values overlap OrderType's (10..20; GenericTick and PositionOrderState are both 20), so a tick must never reach a switch on an order record's first byte; none does: ticks live on instrument data rings and in tick history, which Logging never reads
	enum class TickType : uint8_t   // C#'s byte
	{
        Trade = 0,
        Quote = 1,
        MarketByPrice = 2,
        MarketByPriceSnapshot = 3,
        MarketByPriceUpdate = 4,
        MarketByPricePartialUpdate = 5,
        MarketByPriceDelta = 6,
        // 7 was Settlement, now GenericTickType::Settlement: never reuse
        MarketByOrder = 8,
        MarketByOrderSnapshot = 9,
        MarketByOrderUpdate = 10,
        MarketByOrderPartialUpdate = 11,
        MarketByOrderDelta = 12,
        GenericTick = 20,                        // a 64-byte Tick whose TickHeader.GenericTickType says what it holds; 20 was TradingStatus, whose records read as GenericTickType 0 (see Spec.md "Generic ticks")
	};

	// What a GenericTick holds, in TickHeader.GenericTickType (@2); its record is the struct named after it with "Update". 0 is
	// TradingStatus, so every status record written before GenericTick (TickType 20, byte 2 zero) reads as one. 1 to 26 are
	// Databento's StatType, so a converter casts, except that its upper (17) and lower (18) price limits are one PriceLimit; the
	// StatTypes not listed are not kept and their numbers are never reused. HFT's own types start at 100 (moved from 200 on
	// 2026-12-13, before any file or live message held one). A file and wire value: never renumber (see Spec.md "Generic ticks").
	enum class GenericTickType : uint8_t
	{
		TradingStatus = 0,
		OpeningPrice = 1,
		IndicativeOpeningPrice = 2,
		Settlement = 3,
		ClearedVolume = 6,
		OpenInterest = 9,
		FixingPrice = 10,
		ClosePrice = 11,
		UncrossingPrice = 16,
		PriceLimit = 17,                // Databento's 17 and 18: PriceLimitUpdate.Side says which; 18 is never written
		// Not kept (2026-12-11): 4, 5, 7, 8 (computed from our own book and trades), 12, 13, 19, 21-23, Databento's 10001 and 10002;
		// (2026-12-12): 14, 15, 20, 24-26, which no CME or stock data we hold carries (see Spec.md "Generic ticks")
		ImpliedMatchingStatus = 100,    // Databento's status trading_event 3 and 4
		ShortSaleStatus = 101,          // Databento's status is_short_sell_restricted: Y AboveBestBidOnly, N Allowed, ~ Unknown
		TradingSessionChange = 102,     // Databento's status trading_event 2
		TickSize = 103,                 // Databento's definition min_price_increment, on a change and restated each day
	};
#pragma pack(push, 1)

	struct Level
	{
		int32_t Ticks;
		int32_t Quantity;

		bool operator==(const Level&) const = default;

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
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

    // 32 bytes
    struct TickHeader
	{
		Data::TickType TickType;
		Data::Venue Venue = Data::Venue::Own;   // @1: where it happened; Own (0) for every CME tick and every file written before venues
		Data::GenericTickType GenericTickType = Data::GenericTickType::TradingStatus;   // @2: what a GenericTick holds; 0 on every other TickType
		// Why: a plain byte, not a fixed buffer: a fixed buffer puts a stack-cookie check in every frame holding the struct
		uint8_t _reserved2 = 0;
		int32_t InstrumentId;
		Tools::Timestamp ExchangeTimestamp; // message was received by the Market Segment Gateway and had FIFO order handling applied
		Tools::Timestamp SendingTimestamp; // timestamp from the exchange - when did the exchange put the packet on the wire
		Tools::Timestamp NicTimestamp; // when did the packet arrive at the useres network card

		// The header of a generic tick of this type.
		static TickHeader NewGenericTick(Data::GenericTickType genericTickType, int32_t instrumentId, Tools::Timestamp exchangeTimestamp, Tools::Timestamp sendingTimestamp, Tools::Timestamp nicTimestamp, Data::Venue venue = Data::Venue::Own)
		{
			return TickHeader{ .TickType = Data::TickType::GenericTick, .Venue = venue, .GenericTickType = genericTickType, ._reserved2 = 0, .InstrumentId = instrumentId,
				.ExchangeTimestamp = exchangeTimestamp, .SendingTimestamp = sendingTimestamp, .NicTimestamp = nicTimestamp };
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}
		
		struct glaze
        {
            using T = TickHeader;
            static constexpr auto value = glz::object(
                "TickType", &T::TickType,
                "Venue", &T::Venue,
                "GenericTickType", &T::GenericTickType,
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

		Quote() = default;

		Quote(Level bid, Level ask, double tickSize)
		{
			Bid = bid;
			Ask = ask;
			TickSize = tickSize;
		}

		// Why int64_t: ticks x quantity passes int's 2.1 billion on a deep book
		double MicroPrice() const
		{
			return static_cast<double>(static_cast<int64_t>(Bid.Ticks) * Ask.Quantity + static_cast<int64_t>(Ask.Ticks) * Bid.Quantity) * TickSize / static_cast<double>(static_cast<int64_t>(Bid.Quantity) + Ask.Quantity);
		}

		double MidPrice() const
		{
			return (Bid.Ticks + Ask.Ticks) * 0.5 * TickSize;
		}

		double ClampedMicroPrice() const
		{
			double mid = (Bid.Ticks + Ask.Ticks) * 0.5 * TickSize;
			double spread = (Ask.Ticks - Bid.Ticks) * TickSize;
			double imbalance = (Bid.Quantity - Ask.Quantity) / static_cast<double>(Bid.Quantity + Ask.Quantity);
			return mid + imbalance * std::min(spread, TickSize) * 0.5;
		}

		double BidPrice() const
		{
			return Bid.Ticks * TickSize;
		}

		double AskPrice() const
		{
			return Ask.Ticks * TickSize;
		}

        struct glaze
        {
            using T = Quote;
            static constexpr auto value = glz::object(
                "MicroPrice", glz::custom<glz::skip{}, &T::MicroPrice>,
                "MidPrice", glz::custom<glz::skip{}, &T::MidPrice>,
                "ClampedMicroPrice", glz::custom<glz::skip{}, &T::ClampedMicroPrice>,
                "BidPrice", glz::custom<glz::skip{}, &T::BidPrice>,
                "AskPrice", glz::custom<glz::skip{}, &T::AskPrice>,
                "TickSize", &T::TickSize,
                "Bid", &T::Bid,
                "Ask", &T::Ask
            );
		};
	};

#pragma pack(pop)

	// What MarketByPrice::ToString serializes: the message with its levels (C# Data/Tick.cs MarketByPriceDump)
	struct MarketByPriceDump
	{
		Data::TickHeader Header;
		int32_t BidsCount = 0;
		int32_t AsksCount = 0;
		std::vector<Level> Bids;
		std::vector<Level> Asks;

		struct glaze
		{
			using T = MarketByPriceDump;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"BidsCount", &T::BidsCount,
				"AsksCount", &T::AsksCount,
				"Bids", &T::Bids,
				"Asks", &T::Asks
			);
		};
	};

#pragma pack(push, 1)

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

		MarketByPrice() = default;

		MarketByPrice(Data::TickType mbpType, int32_t instrumentId, Tools::Timestamp exchangeTimestamp, Tools::Timestamp sendingTimestamp, Tools::Timestamp nicTimestamp, int32_t bidsCount, int32_t asksCount)
		{
			if (!(mbpType == Data::TickType::MarketByPriceSnapshot || mbpType == Data::TickType::MarketByPriceUpdate || mbpType == Data::TickType::MarketByPricePartialUpdate || mbpType == Data::TickType::MarketByPriceDelta))
				throw std::invalid_argument("Invalid mbpType: " + Tools::EnumName(mbpType));
			TickHeader = Data::TickHeader{ .TickType = mbpType, .InstrumentId = instrumentId, .ExchangeTimestamp = exchangeTimestamp, .SendingTimestamp = sendingTimestamp, .NicTimestamp = nicTimestamp };
			BidsCount = bidsCount;
			AsksCount = asksCount;
		}

		// The message with its levels, which live behind the struct, as JSON (C#'s ToString)
		std::string ToString() const
		{
			const Level* bidsPtr = GetBidsPtr(this);
			const Level* asksPtr = GetAsksPtr(this);
			MarketByPriceDump dump
			{
				.Header = TickHeader,
				.BidsCount = BidsCount,
				.AsksCount = AsksCount,
				.Bids = std::vector<Level>(bidsPtr, bidsPtr + BidsCount),
				.Asks = std::vector<Level>(asksPtr, asksPtr + AsksCount)
			};
			return Tools::Json::Serialize(dump);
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
					
				sb << "(" << levels[static_cast<uint32_t>(i)].Ticks << ", " << levels[static_cast<uint32_t>(i)].Quantity << ")";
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


		static MarketByPrice& SnapshotAsUpdate(std::span<const uint8_t> past, std::span<const uint8_t> future, std::span<uint8_t> dst)
		{
			const MarketByPrice& pastMbp = *reinterpret_cast<const MarketByPrice*>(past.data());
			const MarketByPrice& futureMbp = *reinterpret_cast<const MarketByPrice*>(future.data());

			int32_t maxBidChanges = pastMbp.BidsCount + futureMbp.BidsCount;
			int32_t maxAskChanges = pastMbp.AsksCount + futureMbp.AsksCount;
			int32_t maxSize = SizeOf(maxBidChanges, maxAskChanges);
			
			if (static_cast<int32_t>(dst.size()) < maxSize)
				throw std::invalid_argument("Destination span too small: " + std::to_string(dst.size()) + " < " + std::to_string(maxSize));

			MarketByPrice& updateMbp = *reinterpret_cast<MarketByPrice*>(dst.data());
			updateMbp.TickHeader = Data::TickHeader
			{
				.TickType = TickType::MarketByPriceUpdate,
				.InstrumentId = futureMbp.TickHeader.InstrumentId,
				.ExchangeTimestamp = futureMbp.TickHeader.ExchangeTimestamp,
				.SendingTimestamp = futureMbp.TickHeader.SendingTimestamp,
				.NicTimestamp = futureMbp.TickHeader.NicTimestamp
			};

			std::span<const Level> pastBids = pastMbp.BidsAsSpan(past);
			std::span<const Level> pastAsks = pastMbp.AsksAsSpan(past);
			std::span<const Level> futureBids = futureMbp.BidsAsSpan(future);
			std::span<const Level> futureAsks = futureMbp.AsksAsSpan(future);

			// ---- BIDS ----
			// temporarily claim max space so BidsAsSpan(...) returns a big span
			updateMbp.BidsCount = maxBidChanges;
			int32_t bidsWritten = DiffBids(pastBids, futureBids, updateMbp.BidsAsSpan(dst));
			updateMbp.BidsCount = bidsWritten;   // final count

			// ---- ASKS ----
			// BidsCount is final now, so asks will start at the correct offset
			updateMbp.AsksCount = maxAskChanges;
			int32_t asksWritten = DiffAsks(pastAsks, futureAsks, updateMbp.AsksAsSpan(dst));
			updateMbp.AsksCount = asksWritten;   // final count

			return updateMbp;
		}

		static int32_t DiffBids(std::span<const Level> past, std::span<const Level> future, std::span<Level> dst)
		{
			return Diff(past, future, dst, false);
		}

		static int32_t DiffAsks(std::span<const Level> past, std::span<const Level> future, std::span<Level> dst)
		{
			return Diff(past, future, dst, true);
		}

		static int32_t Diff(std::span<const Level> past, std::span<const Level> future, std::span<Level> dst, bool isAsk)
		{
			size_t pastIndex = 0;
			size_t futureIndex = 0;
			size_t destinationIndex = 0;

			while (pastIndex < past.size() && futureIndex < future.size())
			{
				int32_t pastTicks = past[pastIndex].Ticks;
				int32_t futureTicks = future[futureIndex].Ticks;

				if (pastTicks == futureTicks)
				{
					if (past[pastIndex].Quantity != future[futureIndex].Quantity)
					{
						dst[destinationIndex] = future[futureIndex];
						destinationIndex++;
					}

					pastIndex++;
					futureIndex++;
				}
				else
				{
					bool isPastMissingInFuture = isAsk ? (pastTicks < futureTicks) : (pastTicks > futureTicks);

					if (isPastMissingInFuture)
					{
						dst[destinationIndex] = Level(pastTicks, 0);
						destinationIndex++;
						pastIndex++;
					}
					else
					{
						dst[destinationIndex] = future[futureIndex];
						destinationIndex++;
						futureIndex++;
					}
				}
			}

			while (futureIndex < future.size())
			{
				dst[destinationIndex] = future[futureIndex];
				destinationIndex++;
				futureIndex++;
			}

			while (pastIndex < past.size())
			{
				dst[destinationIndex] = Level(past[pastIndex].Ticks, 0);
				destinationIndex++;
				pastIndex++;
			}

			return static_cast<int32_t>(destinationIndex);
		}
	};

	// One matching event in one packet: every price one aggressor traded at, with the lots there, one level per price. So a Trade has
	// one aggressor (AggressorSide), one exchange timestamp and one NIC timestamp. A matching event too big for one packet comes in two
	// packets and is two Trades. The live feed sends a Trade ahead of the book message that tells the same change (see Spec.md
	// "A trade moves the book"). Variable length, like MarketByPrice:
	// [ TickHeader | AggressorSide:int8_t | LevelsCount:int32_t | levels[0..LevelsCount-1] ]
	struct Trade
	{
		Data::TickHeader TickHeader;
		Data::AggressorSide AggressorSide;   // who started it; only a Buy or a Sell took displayed levels
		int32_t LevelsCount;

		// The most levels a trade's change of the book can hold: one side's capacity (SideByPrice64::Capacity, asserted there)
		static constexpr int32_t s_deltaLevelsCapacity = 64;

		Trade() = default;
		Trade(int32_t instrumentId, Tools::Timestamp exchangeTimestamp, Tools::Timestamp sendingTimestamp, Tools::Timestamp nicTimestamp, Data::AggressorSide aggressorSide, int32_t levelsCount)
			: TickHeader{ .TickType = Data::TickType::Trade, .InstrumentId = instrumentId, .ExchangeTimestamp = exchangeTimestamp, .SendingTimestamp = sendingTimestamp, .NicTimestamp = nicTimestamp },
			  AggressorSide(aggressorSide), LevelsCount(levelsCount) {}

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
				"AggressorSide", &T::AggressorSide,
				"LevelsCount", &T::LevelsCount
			);
		};
	};

	static_assert(Tools::PlainOldData<Trade>);
	static_assert(sizeof(Trade) == 37);
	static_assert(offsetof(Trade, AggressorSide) == 32);
	static_assert(offsetof(Trade, LevelsCount) == 33);
	// What one market-by-order record does to the book (C# Data/Tick.cs MarketByOrderAction).
	enum class MarketByOrderAction : uint8_t
	{
		Add = 0,      // order added to this level
		Reduce = 1,   // order quantity reduced in place, keeps queue position; Level.Quantity = quantity reduced by. Increases and price changes arrive as Cancel + Add
		Cancel = 2,   // order removed from this level
		Trade = 3,
		// In memory only, never in a file: what C#'s OwnOrderFilter makes of the prints our own live orders took part in (see Spec.md "Own orders")
		OwnTakerTrade = 4,   // a print whose aggressor was our own order
		OwnMakerTrade = 5,   // a print some of whose lots filled our own resting orders: how many is in its priority id field, which a print does not use
	};

	// One market-by-order record, 16 bytes: byte 0 the side, byte 1 the action, bytes 2-7 the 48-bit priority id, then the Level.
	// The side is the aggressor's on a Trade, the maker's on Add, Reduce and Cancel.
	struct Order
	{
		// Read through PriorityId(), OrderAction() and Side(). Why public: a private member beside the public Level would make the
		// struct non-standard-layout, and it is copied as bytes.
		uint64_t _packedPriorityIdAndAction = 0;
		Data::Level Level{ 0, 0 };

		Order() = default;
		Order(uint64_t priorityId, MarketByOrderAction mboAction, Data::Side sideOfMaker, int32_t ticks, int32_t quantity)
			: _packedPriorityIdAndAction((priorityId << 16) | (static_cast<uint64_t>(mboAction) << 8) | static_cast<uint8_t>(sideOfMaker)),
			  Level{ ticks, quantity } {}

		uint64_t PriorityId() const { return _packedPriorityIdAndAction >> 16; }
		MarketByOrderAction OrderAction() const { return static_cast<MarketByOrderAction>((_packedPriorityIdAndAction >> 8) & 0xFF); }
		// Byte 0: the resting order's side for an add, a reduce or a cancel
		Data::Side Side() const { return static_cast<Data::Side>(static_cast<int8_t>(_packedPriorityIdAndAction & 0xFF)); }
		// Byte 0 again, for a print: who started it and whether it took levels in this book. A file before 2026-12-07 holds only Buy,
		// Sell and None, the same numbers its side byte had (see Spec.md "Implied trades"). Not in the JSON: Side already shows the byte
		Data::AggressorSide AggressorSide() const { return static_cast<Data::AggressorSide>(static_cast<int8_t>(_packedPriorityIdAndAction & 0xFF)); }

		// A print of this kind: lots at one price.
		static Order NewTrade(Data::AggressorSide aggressorSide, int32_t ticks, int32_t quantity)
		{
			Order order;
			order._packedPriorityIdAndAction = (static_cast<uint64_t>(MarketByOrderAction::Trade) << 8) | static_cast<uint8_t>(aggressorSide);
			order.Level = Data::Level{ ticks, quantity };
			return order;
		}

		// A print, as recorded or as C#'s OwnOrderFilter marked it: it says what traded and moves no order.
		bool IsPrint() const
		{
			MarketByOrderAction action = OrderAction();
			return action == MarketByOrderAction::Trade || action == MarketByOrderAction::OwnTakerTrade || action == MarketByOrderAction::OwnMakerTrade;
		}

		// How many of this print's lots filled our own resting live orders: 0 on anything but an OwnMakerTrade.
		int32_t OwnFillQuantity() const { return OrderAction() == MarketByOrderAction::OwnMakerTrade ? static_cast<int32_t>(PriorityId()) : 0; }

		// This print as one whose aggressor was our own live order.
		Order NewOwnTakerTrade() const { return Order(0, MarketByOrderAction::OwnTakerTrade, Side(), Level.Ticks, Level.Quantity); }

		// This print as one ownFillQuantity of whose lots filled our own resting live orders.
		Order NewOwnMakerTrade(int32_t ownFillQuantity) const { return Order(static_cast<uint64_t>(ownFillQuantity), MarketByOrderAction::OwnMakerTrade, Side(), Level.Ticks, Level.Quantity); }

		struct glaze
		{
			static uint64_t GetPriorityId(const Order& order) { return order.PriorityId(); }
			static MarketByOrderAction GetOrderAction(const Order& order) { return order.OrderAction(); }
			static Data::Side GetSide(const Order& order) { return order.Side(); }

			using T = Order;
			static constexpr auto value = glz::object(
				"PriorityId", glz::custom<glz::skip{}, &GetPriorityId>,
				"OrderAction", glz::custom<glz::skip{}, &GetOrderAction>,
				"Side", glz::custom<glz::skip{}, &GetSide>,
				"Level", &T::Level
			);
		};
	};

	static_assert(Tools::PlainOldData<Order>);
	static_assert(sizeof(Order) == 16);
	static_assert(offsetof(Order, Level) == 8);

	// Market-by-order wire message, variable length:
	// [ TickHeader | BidsCount:int32_t | AsksCount:int32_t | bidOrders[0..BidsCount-1] | askOrders[0..AsksCount-1] ]
	struct MarketByOrder
	{
		Data::TickHeader TickHeader;
		int32_t BidsCount;
		int32_t AsksCount;

		MarketByOrder() = default;
		MarketByOrder(Data::TickType mboType, int32_t instrumentId, Tools::Timestamp exchangeTimestamp, Tools::Timestamp sendingTimestamp, Tools::Timestamp nicTimestamp, int32_t bidsCount, int32_t asksCount)
			: TickHeader{ .TickType = mboType, .InstrumentId = instrumentId, .ExchangeTimestamp = exchangeTimestamp, .SendingTimestamp = sendingTimestamp, .NicTimestamp = nicTimestamp },
			  BidsCount(bidsCount), AsksCount(asksCount)
		{
			if (!(mboType == Data::TickType::MarketByOrderSnapshot || mboType == Data::TickType::MarketByOrderUpdate || mboType == Data::TickType::MarketByOrderPartialUpdate || mboType == Data::TickType::MarketByOrderDelta))
				throw std::invalid_argument("Invalid mboType: " + Tools::EnumName(mboType));
		}

		int32_t SizeOf() const { return SizeOf(BidsCount, AsksCount); }

		int32_t SizeOfOrders() const { return (BidsCount + AsksCount) * static_cast<int32_t>(sizeof(Order)); }

		static constexpr int32_t SizeOf(int32_t bidsCount, int32_t asksCount)
		{
			return static_cast<int32_t>(sizeof(MarketByOrder) + static_cast<size_t>(bidsCount + asksCount) * sizeof(Order));
		}

		// Span over the bid orders stored immediately after the header.
		std::span<Order> BidsAsSpan(std::span<uint8_t> src) const
		{
			return std::span<Order>(reinterpret_cast<Order*>(src.data() + sizeof(MarketByOrder)), static_cast<size_t>(BidsCount));
		}

		std::span<const Order> BidsAsSpan(std::span<const uint8_t> src) const
		{
			return std::span<const Order>(reinterpret_cast<const Order*>(src.data() + sizeof(MarketByOrder)), static_cast<size_t>(BidsCount));
		}

		// Span over the ask orders stored after the bids block.
		std::span<Order> AsksAsSpan(std::span<uint8_t> src) const
		{
			return std::span<Order>(reinterpret_cast<Order*>(src.data() + sizeof(MarketByOrder) + static_cast<size_t>(BidsCount) * sizeof(Order)), static_cast<size_t>(AsksCount));
		}

		std::span<const Order> AsksAsSpan(std::span<const uint8_t> src) const
		{
			return std::span<const Order>(reinterpret_cast<const Order*>(src.data() + sizeof(MarketByOrder) + static_cast<size_t>(BidsCount) * sizeof(Order)), static_cast<size_t>(AsksCount));
		}

		struct glaze
		{
			using T = MarketByOrder;
			static constexpr auto value = glz::object(
				"TickHeader", &T::TickHeader,
				"BidsCount", &T::BidsCount,
				"AsksCount", &T::AsksCount
			);
		};
	};

	static_assert(Tools::PlainOldData<MarketByOrder>);
	static_assert(sizeof(MarketByOrder) == 40);
	static_assert(offsetof(MarketByOrder, BidsCount) == 32 && offsetof(MarketByOrder, AsksCount) == 36);
#pragma pack(pop)
}
//END_FILE HFT/Data/Tick.hpp