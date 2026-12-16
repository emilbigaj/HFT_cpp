#pragma once

#include "MarketByPrice.hpp"
#include "Tick.hpp"
#include <algorithm>
#include <bit>
#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

// A port of C#'s Data/MarketByPriceFromOrders.cs (P66): the same arithmetic, the same order of writes, the same receiver calls, so the
// same book on both sides for the same feed (see Spec.md "Market by price from orders"). C#'s int arithmetic wraps where an extreme
// price would overflow; here it wraps the same way, through uint32_t, never signed overflow.
namespace Data
{
	// Receives each price level a MarketByPriceFromOrders writes: the level's new total, 0 when it empties. C#'s IPriceLevelChanged:
	// a struct with this member, passed as a template argument, so the call is resolved at compile time (no std::function, no
	// virtual call). It runs on the feed thread, inside Apply.
	template <typename T>
	concept PriceLevelChanged = requires(T& receiver, Data::Side side, int32_t ticks, int32_t quantity)
	{
		receiver.OnPriceLevelChanged(side, ticks, quantity);
	};

	// The receiver for a caller that only wants the book.
	struct NoPriceLevelChanged
	{
		void OnPriceLevelChanged(Data::Side, int32_t, int32_t) {}
	};

	namespace Wrapping
	{
		// C#'s unchecked int arithmetic: wraps on overflow, which a signed int in C++ must never do
		inline int32_t Add(int32_t left, int32_t right) { return static_cast<int32_t>(static_cast<uint32_t>(left) + static_cast<uint32_t>(right)); }
		inline int32_t Subtract(int32_t left, int32_t right) { return static_cast<int32_t>(static_cast<uint32_t>(left) - static_cast<uint32_t>(right)); }
		inline int32_t Multiply(int32_t left, int32_t right) { return static_cast<int32_t>(static_cast<uint32_t>(left) * static_cast<uint32_t>(right)); }
	}

	// One side of a market-by-order feed's full depth, by price: each level's total in a dense array over a window of ticks around an
	// anchor price, an occupancy bitmap that finds the next level in a few word reads, and a short list for the rare level outside the
	// window (see Spec.md "Market by price from orders"). Feed thread only; hot path: no allocation after construction, no exceptions.
	class PriceLevelsByTicks
	{
	public:
		static constexpr int32_t s_defaultWidth = 1 << 17;   // 131,072 ticks: at 65,536, NQ's asks near 35,000 ticks above its trades overflowed the far-price list (see Spec.md "Market by price from orders"); CME uses this default, no width of its own
		static constexpr int32_t s_defaultOutlierCapacity = 64;

		const Data::Side Side;

	private:
		int32_t _width;                     // a power of two, 64 or more
		std::vector<int32_t> _quantities;   // level total by offset from _baseTicks
		std::vector<uint64_t> _occupied;    // bit set where the total is above 0
		std::vector<Level> _outliers;       // levels outside the window, unordered
		int32_t _outlierCount = 0;
		int32_t _levelCount = 0;            // levels above 0, in the window and outside it
		int32_t _baseTicks = 0;             // the ticks of offset 0
		bool _isAnchored = false;           // false until the first level centres the window on itself

	public:
		bool IsEmpty() const { return _levelCount == 0; }

		explicit PriceLevelsByTicks(Data::Side side, int32_t width = s_defaultWidth, int32_t outlierCapacity = s_defaultOutlierCapacity)
			: Side(side), _width(width), _quantities(static_cast<size_t>(width)), _occupied(static_cast<size_t>(width / 64)), _outliers(static_cast<size_t>(outlierCapacity))
		{
		}

		// Empties the side and centres its window on these ticks; the first level centres it when anchorTicks is empty. Cold: a snapshot.
		void Clear(std::optional<int32_t> anchorTicks)
		{
			std::fill(_quantities.begin(), _quantities.end(), 0);
			std::fill(_occupied.begin(), _occupied.end(), 0);
			_outlierCount = 0;
			_levelCount = 0;
			_isAnchored = anchorTicks.has_value();
			_baseTicks = GetBaseTicks(anchorTicks.value_or(0));
		}

		// Moves the level at these ticks by delta. Returns false, changing nothing, when the total would go negative or a new level
		// outside the window finds the outlier list full: the feed no longer describes this book.
		bool TryAdd(int32_t ticks, int32_t delta, int32_t& total)
		{
			// Step 1: the first level of an unanchored side centres the window on itself
			if (!_isAnchored)
			{
				_baseTicks = GetBaseTicks(ticks);
				_isAnchored = true;
			}

			// Step 2: inside the window, the array, its bit and the level count
			int32_t offset = 0;
			if (!TryGetOffset(ticks, offset))
				return TryAddOutlier(ticks, delta, total);
			int32_t& quantity = _quantities[static_cast<size_t>(offset)];
			total = Wrapping::Add(quantity, delta);
			if (total < 0)
				return false;
			_levelCount += (total > 0 ? 1 : 0) - (quantity > 0 ? 1 : 0);
			quantity = total;
			uint64_t& word = _occupied[static_cast<size_t>(offset >> 6)];
			uint64_t bit = 1ULL << (offset & 63);
			word = total > 0 ? word | bit : word & ~bit;
			return true;
		}

		// The total at these ticks, 0 where there is none.
		int32_t GetQuantity(int32_t ticks) const
		{
			int32_t offset = 0;
			if (TryGetOffset(ticks, offset))
				return _quantities[static_cast<size_t>(offset)];
			for (int32_t outlierIndex = 0; outlierIndex < _outlierCount; outlierIndex++)
				if (_outliers[static_cast<size_t>(outlierIndex)].Ticks == ticks)
					return _outliers[static_cast<size_t>(outlierIndex)].Quantity;
			return 0;
		}

		// The nearest level strictly worse than these ticks (lower for bids, higher for asks); false when the side has none.
		bool TryGetNextWorse(int32_t ticks, int32_t& nextTicks) const
		{
			// Step 1: the window, through the bitmap. Why 64-bit and clamped: an extreme price such as INT32_MAX would wrap the offset
			int32_t clampedOffset = static_cast<int32_t>(std::clamp(static_cast<int64_t>(ticks) - _baseTicks, int64_t{ -1 }, static_cast<int64_t>(_width)));
			int32_t offset = 0;
			bool isFound = Side == Data::Side::Buy ? TryFindBelow(clampedOffset, offset) : TryFindAbove(clampedOffset, offset);
			nextTicks = isFound ? _baseTicks + offset : 0;   // never wraps: the window lies inside int32 (GetBaseTicks)

			// Step 2: an outlier nearer than that
			for (int32_t outlierIndex = 0; outlierIndex < _outlierCount; outlierIndex++)
			{
				int32_t outlierTicks = _outliers[static_cast<size_t>(outlierIndex)].Ticks;
				bool isWorse = Side == Data::Side::Buy ? outlierTicks < ticks : outlierTicks > ticks;
				bool isNearer = !isFound || (Side == Data::Side::Buy ? outlierTicks > nextTicks : outlierTicks < nextTicks);
				if (isWorse && isNearer)
				{
					nextTicks = outlierTicks;
					isFound = true;
				}
			}
			return isFound;
		}

	private:
		// The window's first ticks, centred on these where it can be. Why clamped: a window reaching past INT32_MAX or INT32_MIN
		// would wrap, a level there would sort as better than the levels before it, and walking to the next worse level would cycle
		// forever. Clamped, every window offset is its ticks in order, and a price at either end of int32 is still centred within
		// half a window, or kept as an outlier.
		int32_t GetBaseTicks(int32_t anchorTicks) const
		{
			int64_t baseTicks = static_cast<int64_t>(anchorTicks) - _width / 2;
			return static_cast<int32_t>(std::clamp(baseTicks, static_cast<int64_t>(std::numeric_limits<int32_t>::min()), static_cast<int64_t>(std::numeric_limits<int32_t>::max()) - _width + 1));
		}

		// The offset of these ticks in the window; false outside it. 64-bit: the distance between two int32 ticks can exceed int32
		bool TryGetOffset(int32_t ticks, int32_t& offset) const
		{
			int64_t longOffset = static_cast<int64_t>(ticks) - _baseTicks;
			offset = static_cast<int32_t>(longOffset);
			return longOffset >= 0 && longOffset < _width;
		}

		// The highest occupied offset below this one
		bool TryFindBelow(int32_t offset, int32_t& foundOffset) const
		{
			int32_t index = std::min(offset, _width) - 1;
			foundOffset = 0;
			if (index < 0)
				return false;
			int32_t wordIndex = index >> 6;
			uint64_t bits = _occupied[static_cast<size_t>(wordIndex)] & (~0ULL >> (63 - (index & 63)));
			while (true)
			{
				if (bits != 0)
				{
					foundOffset = (wordIndex << 6) + 63 - std::countl_zero(bits);
					return true;
				}
				if (--wordIndex < 0)
					return false;
				bits = _occupied[static_cast<size_t>(wordIndex)];
			}
		}

		// The lowest occupied offset above this one
		bool TryFindAbove(int32_t offset, int32_t& foundOffset) const
		{
			int32_t index = std::max(offset, -1) + 1;
			foundOffset = 0;
			if (index >= _width)
				return false;
			int32_t wordIndex = index >> 6;
			uint64_t bits = _occupied[static_cast<size_t>(wordIndex)] & (~0ULL << (index & 63));
			while (true)
			{
				if (bits != 0)
				{
					foundOffset = (wordIndex << 6) + std::countr_zero(bits);
					return true;
				}
				if (++wordIndex == static_cast<int32_t>(_occupied.size()))
					return false;
				bits = _occupied[static_cast<size_t>(wordIndex)];
			}
		}

		// A level outside the window: found, added or removed in the short list
		bool TryAddOutlier(int32_t ticks, int32_t delta, int32_t& total)
		{
			// Step 1: a level already in the list moves, and leaves it when it empties
			for (int32_t outlierIndex = 0; outlierIndex < _outlierCount; outlierIndex++)
			{
				Level& outlier = _outliers[static_cast<size_t>(outlierIndex)];
				if (outlier.Ticks != ticks)
					continue;
				total = Wrapping::Add(outlier.Quantity, delta);
				if (total < 0)
					return false;
				if (total == 0)
				{
					outlier = _outliers[static_cast<size_t>(--_outlierCount)];
					_levelCount--;
				}
				else
					outlier = Level{ ticks, total };
				return true;
			}

			// Step 2: a new level joins it while there is room
			total = delta;
			if (delta < 0 || _outlierCount == static_cast<int32_t>(_outliers.size()))
				return false;
			_outliers[static_cast<size_t>(_outlierCount++)] = Level{ ticks, delta };
			_levelCount++;
			return true;
		}
	};

	// Turns a market-by-order feed into the MarketByPrice64 a strategy reads. Each order event moves its price level's total in full
	// depth, the 64-tick book takes the new total, and when the book's best level empties the levels its window now reaches are put
	// back from full depth: a book fed only the levels that change would miss them (see Spec.md "Market by price from orders"). Feed
	// thread only; hot path: no allocation, lock, delegate or exception per event (15 to 19 ns an event measured). A feed it cannot
	// apply (a level going negative, an unknown action, too many far prices) empties the book and marks it not valid until the next
	// snapshot, so a strategy never quotes off a wrong book; so does Reset, for a gap the feed handler sees. A snapshot comes in one
	// message or in parts (BeginSnapshot, AddSnapshotOrders, EndSnapshot), as CME's order-book snapshot feed sends it.
	class MarketByPriceFromOrders
	{
	private:
		PriceLevelsByTicks _bidLevels;
		PriceLevelsByTicks _askLevels;
		bool _isValid = true;           // false after an event it could not apply, a Reset, or while a snapshot loads, until a snapshot ends whole
		bool _isSnapshotWhole = false;  // true from BeginSnapshot until a part fails to go in or a Reset; EndSnapshot validates only a whole snapshot

	public:
		explicit MarketByPriceFromOrders(int32_t width = PriceLevelsByTicks::s_defaultWidth, int32_t outlierCapacity = PriceLevelsByTicks::s_defaultOutlierCapacity)
			: _bidLevels(Data::Side::Buy, width, outlierCapacity), _askLevels(Data::Side::Sell, width, outlierCapacity)
		{
		}

		// False after an event it could not apply, a Reset, or while a snapshot loads, until a snapshot ends whole.
		bool IsValid() const { return _isValid; }

		// True while this side has any level in full depth.
		bool HasLevels(Data::Side side) const { return !GetLevels(side).IsEmpty(); }

		// The full-depth total at these ticks, beyond the book's window too; 0 where there is none.
		int32_t GetQuantity(Data::Side side, int32_t ticks) const { return GetLevels(side).GetQuantity(ticks); }

		// Applies one [MarketByOrder | bids | asks] message to the book: a snapshot rebuilds it, an update moves its levels.
		void Apply(std::span<const uint8_t> message, MarketByPrice64& marketByPrice)
		{
			NoPriceLevelChanged noPriceLevelChanged;
			Apply(message, marketByPrice, noPriceLevelChanged);
		}

		// The same, telling the receiver every level an update writes; a snapshot tells nothing, the caller reads the rebuilt book.
		template <PriceLevelChanged TPriceLevelChanged>
		void Apply(std::span<const uint8_t> message, MarketByPrice64& marketByPrice, TPriceLevelChanged& priceLevelChanged)
		{
			// Step 1: a snapshot starts the book again; nothing else is applied while the book is not valid
			const MarketByOrder& marketByOrder = *reinterpret_cast<const MarketByOrder*>(message.data());
			if (marketByOrder.TickHeader.TickType == TickType::MarketByOrderSnapshot)
				ApplySnapshot(marketByOrder, message, marketByPrice);
			else if (marketByOrder.TickHeader.TickType != TickType::MarketByOrderUpdate)
				Reset(marketByPrice);
			else
			{
				// Step 2: each side's events, in feed order
				ApplyOrders(Data::Side::Buy, marketByOrder.BidsAsSpan(message), marketByPrice, priceLevelChanged);
				ApplyOrders(Data::Side::Sell, marketByOrder.AsksAsSpan(message), marketByPrice, priceLevelChanged);
			}

			// Step 3: the book's time is the message's
			marketByPrice.ExchangeTimestamp = marketByOrder.TickHeader.ExchangeTimestamp;
			marketByPrice.SendingTimestamp = marketByOrder.TickHeader.SendingTimestamp;
			marketByPrice.NicTimestamp = marketByOrder.TickHeader.NicTimestamp;
		}

		// One side's order events, in feed order: each level's new total in full depth, then in the book.
		template <PriceLevelChanged TPriceLevelChanged>
		void ApplyOrders(Data::Side side, std::span<const Order> orders, MarketByPrice64& marketByPrice, TPriceLevelChanged& priceLevelChanged)
		{
			PriceLevelsByTicks& levels = GetLevels(side);
			SideByPrice64& sideByPrice = side == Data::Side::Buy ? marketByPrice.Bids : marketByPrice.Asks;
			for (const Order& order : orders)
			{
				// Step 1: a print moves nothing, and a book that is not valid takes nothing until a snapshot
				if (order.IsPrint())
					continue;
				if (!_isValid)
					return;

				// Step 2: the level's change: an add puts lots on, a reduce or a cancel takes them off
				int32_t quantity = order.Level.Quantity;
				MarketByOrderAction action = order.OrderAction();
				int32_t delta = action == MarketByOrderAction::Add ? quantity
					: action == MarketByOrderAction::Reduce || action == MarketByOrderAction::Cancel ? Wrapping::Subtract(0, quantity)
					: 0;
				int32_t ticks = order.Level.Ticks;
				int32_t total = 0;
				if (delta == 0 || !levels.TryAdd(ticks, delta, total))
				{
					Reset(marketByPrice);
					return;
				}

				// Step 3: the book takes the total; when its best level empties, its window reaches further and is refilled
				bool isBest = !sideByPrice.IsEmpty() && ticks == sideByPrice.BestTicks();
				int32_t ignored = 0;
				sideByPrice.TrySetQuantity(ticks, total, ignored);
				priceLevelChanged.OnPriceLevelChanged(side, ticks, total);
				if (total == 0 && isBest)
					Refill(levels, sideByPrice, ticks, priceLevelChanged);
			}
		}

		// Starts a snapshot sent in parts: empties full depth and the book, which stays not valid until EndSnapshot. Each side's array
		// centres on that side's best price as the caller knows it (CME's 10-level book), or on its first order when empty. Cold.
		void BeginSnapshot(MarketByPrice64& marketByPrice, std::optional<int32_t> bestBidTicks, std::optional<int32_t> bestAskTicks)
		{
			_bidLevels.Clear(bestBidTicks);
			_askLevels.Clear(bestAskTicks);
			Reset(marketByPrice);
			_isSnapshotWhole = true;
		}

		// One part of the snapshot: these resting orders of one side into full depth. A part that cannot go in spoils the snapshot.
		void AddSnapshotOrders(Data::Side side, std::span<const Order> orders)
		{
			if (_isSnapshotWhole && !TryAddAll(GetLevels(side), orders))
				_isSnapshotWhole = false;
		}

		// Ends the snapshot: the book takes each side's best level and the 63 ticks behind it, and becomes valid. A spoiled snapshot,
		// or one a Reset interrupted, leaves the book empty and not valid.
		void EndSnapshot(MarketByPrice64& marketByPrice)
		{
			if (!_isSnapshotWhole)
				return;
			Fill(_bidLevels, marketByPrice.Bids, std::numeric_limits<int32_t>::max());
			Fill(_askLevels, marketByPrice.Asks, std::numeric_limits<int32_t>::min());
			_isSnapshotWhole = false;
			_isValid = true;
		}

		// Empties the book and marks it not valid until the next snapshot ends whole: for an event it cannot apply, and for the feed
		// handler's packet gap, channel reset or failed check against the exchange's own book, so nothing quotes off a wrong book.
		void Reset(MarketByPrice64& marketByPrice)
		{
			_isValid = false;
			_isSnapshotWhole = false;
			marketByPrice.Clear();
		}

	private:
		// After the best level at these ticks emptied: every level between the old window's worst edge and the new one's goes back in
		template <PriceLevelChanged TPriceLevelChanged>
		static void Refill(const PriceLevelsByTicks& levels, SideByPrice64& sideByPrice, int32_t emptiedBestTicks, TPriceLevelChanged& priceLevelChanged)
		{
			// Step 1: the new best: the book's own, or the next level in full depth when nothing was left in the old window
			int32_t step = sideByPrice.Side() == Data::Side::Buy ? -1 : 1;   // towards worse prices
			int32_t windowTicks = SideByPrice64::Capacity - 1;
			int32_t ignored = 0;
			if (sideByPrice.IsEmpty())
			{
				int32_t nextBestTicks = 0;
				if (!levels.TryGetNextWorse(emptiedBestTicks, nextBestTicks))
					return;
				int32_t nextBestQuantity = levels.GetQuantity(nextBestTicks);
				sideByPrice.TrySetQuantity(nextBestTicks, nextBestQuantity, ignored);
				priceLevelChanged.OnPriceLevelChanged(levels.Side, nextBestTicks, nextBestQuantity);
			}

			// Step 2: the levels past the old window's edge, or past the new best, up to the new window's edge
			// Why 64-bit, the start clamped to int: an edge past int.MinValue or int.MaxValue would wrap and the walk would never end
			int64_t newEdgeTicks = static_cast<int64_t>(sideByPrice.BestTicks()) + step * windowTicks;
			int64_t oldEdgeTicks = static_cast<int64_t>(emptiedBestTicks) + step * windowTicks;
			int64_t startTicks = step * std::max(step * oldEdgeTicks, step * static_cast<int64_t>(sideByPrice.BestTicks()));
			int32_t ticks = static_cast<int32_t>(std::clamp(startTicks, static_cast<int64_t>(std::numeric_limits<int32_t>::min()), static_cast<int64_t>(std::numeric_limits<int32_t>::max())));
			int32_t nextTicks = 0;
			while (levels.TryGetNextWorse(ticks, nextTicks) && step * (newEdgeTicks - nextTicks) >= 0)
			{
				int32_t nextQuantity = levels.GetQuantity(nextTicks);
				sideByPrice.TrySetQuantity(nextTicks, nextQuantity, ignored);
				priceLevelChanged.OnPriceLevelChanged(levels.Side, nextTicks, nextQuantity);
				ticks = nextTicks;
			}
		}

		// A snapshot in one message: the parts calls, centred on its own best prices
		void ApplySnapshot(const MarketByOrder& marketByOrder, std::span<const uint8_t> message, MarketByPrice64& marketByPrice)
		{
			std::span<const Order> bids = marketByOrder.BidsAsSpan(message);
			std::span<const Order> asks = marketByOrder.AsksAsSpan(message);
			BeginSnapshot(marketByPrice, GetBestTicks(bids, true), GetBestTicks(asks, false));
			AddSnapshotOrders(Data::Side::Buy, bids);
			AddSnapshotOrders(Data::Side::Sell, asks);
			EndSnapshot(marketByPrice);
		}

		// A snapshot side's resting orders into full depth; false when one cannot go in
		static bool TryAddAll(PriceLevelsByTicks& levels, std::span<const Order> orders)
		{
			int32_t ignored = 0;
			for (const Order& order : orders)
				if (!order.IsPrint() && !levels.TryAdd(order.Level.Ticks, order.Level.Quantity, ignored))
					return false;
			return true;
		}

		// The best level and every level within the book's window behind it, from full depth
		static void Fill(const PriceLevelsByTicks& levels, SideByPrice64& sideByPrice, int32_t betterThanEveryTicks)
		{
			int32_t bestTicks = 0;
			if (!levels.TryGetNextWorse(betterThanEveryTicks, bestTicks))
				return;
			int32_t step = sideByPrice.Side() == Data::Side::Buy ? -1 : 1;
			int64_t edgeTicks = static_cast<int64_t>(bestTicks) + step * (SideByPrice64::Capacity - 1);   // 64-bit, as Refill's
			int32_t ticks = bestTicks;
			int32_t ignored = 0;
			sideByPrice.TrySetQuantity(bestTicks, levels.GetQuantity(bestTicks), ignored);
			int32_t nextTicks = 0;
			while (levels.TryGetNextWorse(ticks, nextTicks) && step * (edgeTicks - nextTicks) >= 0)
			{
				sideByPrice.TrySetQuantity(nextTicks, levels.GetQuantity(nextTicks), ignored);
				ticks = nextTicks;
			}
		}

		// The best price among a snapshot side's orders; empty when it has none
		static std::optional<int32_t> GetBestTicks(std::span<const Order> orders, bool isBid)
		{
			std::optional<int32_t> bestTicks;
			for (const Order& order : orders)
			{
				bool isBetter = !bestTicks || (isBid ? order.Level.Ticks > *bestTicks : order.Level.Ticks < *bestTicks);
				if (!order.IsPrint() && isBetter)
					bestTicks = order.Level.Ticks;
			}
			return bestTicks;
		}

		PriceLevelsByTicks& GetLevels(Data::Side side) { return side == Data::Side::Buy ? _bidLevels : _askLevels; }
		const PriceLevelsByTicks& GetLevels(Data::Side side) const { return side == Data::Side::Buy ? _bidLevels : _askLevels; }
	};
}
