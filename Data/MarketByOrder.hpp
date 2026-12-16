//BEGIN_FILE HFT/Data/MarketByOrder.hpp
#pragma once

#include "HashMap.hpp"
#include "Json.hpp"
#include "Tick.hpp"
#include "Timestamp.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// A port of C#'s Data/MarketByOrder.cs: the same book, the same checks in the same order, the same messages, and the same
// state left behind when a check throws. Output is byte-identical to C#'s for the same input (tested side by side; see patch_log.md).
namespace Data
{
	// Full-depth order book keyed by PriorityId. Queue position is structural (list order), never numeric: PriorityId is an opaque
	// key (MDP3 priority or Databento order_id), so Add appends at the tail. A Reduce only shrinks quantity in place
	// (Level.Quantity = quantity reduced by) and keeps queue position; the converter emits increases and price changes as Cancel +
	// Add, so any other Reduce throws. Trade events do not mutate the book: feeds deliver the resting-side reduction as explicit
	// Reduce/Cancel.
	class MarketByOrderBook
	{
	private:
		// 24 bytes: ticks live on the price level (via PriceLevelIndex); side is implied by which map owns the level
		struct OrderNode
		{
			uint64_t PriorityId;
			int32_t Quantity;
			int32_t Prev;   // order node index within the level list, -1 = none; Next doubles as the free-list link
			int32_t Next;
			int32_t PriceLevelIndex;
		};

		struct PriceLevel
		{
			int32_t Ticks;
			int32_t Head;   // order node index, -1 = empty; doubles as the free-list link
			int32_t Tail;
			int32_t Count;
			int64_t Quantity;
		};

		std::vector<OrderNode> _orderNodes;
		int32_t _orderNodesUsed = 0;
		int32_t _freeOrderNode = -1;
		Tools::HashMap<uint64_t, int32_t> _byId;

		std::vector<PriceLevel> _priceLevels;
		int32_t _priceLevelsUsed = 0;
		int32_t _freePriceLevel = -1;
		Tools::HashMap<int32_t, int32_t> _bidLevels;   // ticks -> price level index
		Tools::HashMap<int32_t, int32_t> _askLevels;

		mutable std::vector<int32_t> _ticks;   // scratch for the sorted copies; kept, so a copy allocates nothing once warm

		int32_t _bidsCount = 0;
		int32_t _asksCount = 0;

	public:
		// Timestamps of the last applied wire message.
		Tools::Timestamp ExchangeTimestamp = Tools::Timestamp(0);
		Tools::Timestamp SendingTimestamp = Tools::Timestamp(0);
		Tools::Timestamp NicTimestamp = Tools::Timestamp(0);

		// Optional aggregation hook: (side, ticks, level total after mutation; 0 = level gone). Feed this to a MarketByPrice64.
		std::function<void(Data::Side, int32_t, int64_t)> PriceLevelChanged;

		explicit MarketByOrderBook(int32_t initialOrders = 1 << 16, int32_t initialLevels = 1 << 12)
			: _orderNodes(static_cast<size_t>(Tools::NextPowerOfTwo(initialOrders))),
			  _byId(initialOrders),
			  _priceLevels(static_cast<size_t>(Tools::NextPowerOfTwo(initialLevels))),
			  _bidLevels(initialLevels),
			  _askLevels(initialLevels)
		{
		}

		MarketByOrderBook(const MarketByOrderBook&) = delete;
		MarketByOrderBook& operator=(const MarketByOrderBook&) = delete;

		// Resting bid/ask order counts (not level counts).
		int32_t BidsCount() const { return _bidsCount; }
		int32_t AsksCount() const { return _asksCount; }
		int32_t BidLevelsCount() const { return _bidLevels.Count(); }
		int32_t AskLevelsCount() const { return _askLevels.Count(); }

		void Clear()
		{
			_orderNodesUsed = 0;
			_freeOrderNode = -1;
			_priceLevelsUsed = 0;
			_freePriceLevel = -1;
			_byId.Clear();
			_bidLevels.Clear();
			_askLevels.Clear();
			_bidsCount = 0;
			_asksCount = 0;
		}

		// [ MarketByOrder | bidOrders[] | askOrders[] ] wire message; Snapshot resets the book first.
		void Apply(std::span<const uint8_t> message)
		{
			const MarketByOrder& mbo = *reinterpret_cast<const MarketByOrder*>(message.data());

			TickType tickType = mbo.TickHeader.TickType;
			if (tickType == TickType::MarketByOrderSnapshot)
				Clear();
			else if (tickType != TickType::MarketByOrderUpdate)
				throw std::logic_error("MarketByOrderBook.Apply does not support TickType " + Tools::EnumName(tickType));

			ExchangeTimestamp = mbo.TickHeader.ExchangeTimestamp;
			SendingTimestamp = mbo.TickHeader.SendingTimestamp;
			NicTimestamp = mbo.TickHeader.NicTimestamp;

			for (const Order& order : mbo.BidsAsSpan(message))
				Apply(Side::Buy, order);
			for (const Order& order : mbo.AsksAsSpan(message))
				Apply(Side::Sell, order);
		}

		// Single event; side = maker side (which array the order rides in). A print is informational and ignored.
		void Apply(Data::Side side, const Order& order)
		{
			MarketByOrderAction action = order.OrderAction();
			if (order.IsPrint())
				return;

			if (order.Side() != Side::Flat && order.Side() != side)
				throw std::runtime_error("MarketByOrderBook.Apply side mismatch: packed " + Tools::EnumName(order.Side()) + ", applied as " + Tools::EnumName(side) + ", PriorityId " + std::to_string(order.PriorityId()));

			switch (action)
			{
				case MarketByOrderAction::Add:
					AddOrder(side, order);
					break;
				case MarketByOrderAction::Reduce:
					ReduceOrder(side, order);
					break;
				case MarketByOrderAction::Cancel:
					CancelOrder(side, order);
					break;
				default:
					throw std::logic_error("MarketByOrderBook.Apply unknown action " + Tools::EnumName(action));
			}
		}

		int32_t SnapshotSizeOf() const { return MarketByOrder::SizeOf(_bidsCount, _asksCount); }

		// Emit the resting book as a MarketByOrderSnapshot: bids best-to-worst, asks best-to-worst, head-to-tail within a level,
		// original PriorityIds preserved. dst must hold SnapshotSizeOf() bytes.
		MarketByOrder& CopyToSnapshot(int32_t instrumentId, std::span<uint8_t> dst) const
		{
			MarketByOrder& mbo = *reinterpret_cast<MarketByOrder*>(dst.data());
			mbo.TickHeader = Data::TickHeader{ .TickType = TickType::MarketByOrderSnapshot, .InstrumentId = instrumentId, .ExchangeTimestamp = ExchangeTimestamp, .SendingTimestamp = SendingTimestamp, .NicTimestamp = NicTimestamp };
			mbo.BidsCount = _bidsCount;
			mbo.AsksCount = _asksCount;

			CopySide(Side::Buy, _bidLevels, mbo.BidsAsSpan(dst));
			CopySide(Side::Sell, _askLevels, mbo.AsksAsSpan(dst));
			return mbo;
		}

		int32_t MarketByPriceSizeOf(int32_t maxLevelsPerSide) const
		{
			return MarketByPrice::SizeOf(std::min(BidLevelsCount(), maxLevelsPerSide), std::min(AskLevelsCount(), maxLevelsPerSide));
		}

		// Emit the aggregated book as a MarketByPriceSnapshot: best maxLevelsPerSide levels per side, best first.
		MarketByPrice& CopyToMarketByPriceSnapshot(int32_t instrumentId, std::span<uint8_t> dst, int32_t maxLevelsPerSide) const
		{
			MarketByPrice& mbp = *reinterpret_cast<MarketByPrice*>(dst.data());
			mbp.TickHeader = Data::TickHeader{ .TickType = TickType::MarketByPriceSnapshot, .InstrumentId = instrumentId, .ExchangeTimestamp = ExchangeTimestamp, .SendingTimestamp = SendingTimestamp, .NicTimestamp = NicTimestamp };
			mbp.BidsCount = std::min(BidLevelsCount(), maxLevelsPerSide);
			mbp.AsksCount = std::min(AskLevelsCount(), maxLevelsPerSide);

			CopySideLevels(Side::Buy, _bidLevels, mbp.BidsAsSpan(dst));
			CopySideLevels(Side::Sell, _askLevels, mbp.AsksAsSpan(dst));
			return mbp;
		}

		std::string ToString() const
		{
			return "MarketByOrderBook Bids: " + std::to_string(_bidsCount) + " orders / " + std::to_string(BidLevelsCount()) + " levels, Asks: " + std::to_string(_asksCount) + " orders / " + std::to_string(AskLevelsCount()) + " levels";
		}

	private:
		void AddOrder(Data::Side side, const Order& order)
		{
			int32_t quantity = order.Level.Quantity;
			if (quantity <= 0)
				throw std::runtime_error("MarketByOrderBook.Add non-positive quantity " + std::to_string(quantity) + ", PriorityId " + std::to_string(order.PriorityId()));

			int32_t orderNodeIndex = AllocOrderNode();
			if (!_byId.TryAdd(order.PriorityId(), orderNodeIndex))
			{
				FreeOrderNode(orderNodeIndex);
				throw std::runtime_error("MarketByOrderBook.Add duplicate PriorityId " + std::to_string(order.PriorityId()));
			}

			int32_t priceLevelIndex = GetOrCreatePriceLevel(side, order.Level.Ticks);
			_orderNodes[static_cast<size_t>(orderNodeIndex)] = OrderNode{ .PriorityId = order.PriorityId(), .Quantity = quantity, .Prev = -1, .Next = -1, .PriceLevelIndex = priceLevelIndex };
			AppendToTail(priceLevelIndex, orderNodeIndex);

			if (side == Side::Buy) _bidsCount++; else _asksCount++;
			if (PriceLevelChanged)
				PriceLevelChanged(side, order.Level.Ticks, _priceLevels[static_cast<size_t>(priceLevelIndex)].Quantity);
		}

		void ReduceOrder(Data::Side side, const Order& order)
		{
			int32_t orderNodeIndex = -1;
			if (!_byId.TryGetValue(order.PriorityId(), orderNodeIndex))
				throw std::runtime_error("MarketByOrderBook.Reduce unknown PriorityId " + std::to_string(order.PriorityId()));

			int32_t quantityReduced = order.Level.Quantity;
			if (quantityReduced <= 0)
				throw std::runtime_error("MarketByOrderBook.Reduce non-positive quantity " + std::to_string(quantityReduced) + ", PriorityId " + std::to_string(order.PriorityId()));

			OrderNode& orderNode = _orderNodes[static_cast<size_t>(orderNodeIndex)];
			PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(orderNode.PriceLevelIndex)];
			if (order.Level.Ticks != priceLevel.Ticks)
				throw std::runtime_error("MarketByOrderBook.Reduce price change must arrive as Cancel + Add: booked " + std::to_string(priceLevel.Ticks) + ", event " + std::to_string(order.Level.Ticks) + ", PriorityId " + std::to_string(order.PriorityId()));
			if (quantityReduced >= orderNode.Quantity)
				throw std::runtime_error("MarketByOrderBook.Reduce must leave quantity resting: booked " + std::to_string(orderNode.Quantity) + ", reduced by " + std::to_string(quantityReduced) + ", PriorityId " + std::to_string(order.PriorityId()));

			// a reduce keeps queue position
			orderNode.Quantity -= quantityReduced;
			priceLevel.Quantity -= quantityReduced;
			if (PriceLevelChanged)
				PriceLevelChanged(side, priceLevel.Ticks, priceLevel.Quantity);
		}

		void CancelOrder(Data::Side side, const Order& order)
		{
			int32_t orderNodeIndex = -1;
			if (!_byId.TryRemove(order.PriorityId(), orderNodeIndex))
				throw std::runtime_error("MarketByOrderBook.Cancel unknown PriorityId " + std::to_string(order.PriorityId()));

			// Why after the remove, as C#: a mismatch leaves the id gone from the map, the same state on both sides
			OrderNode& orderNode = _orderNodes[static_cast<size_t>(orderNodeIndex)];
			PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(orderNode.PriceLevelIndex)];
			if (order.Level.Ticks != 0 && order.Level.Ticks != priceLevel.Ticks)
				throw std::runtime_error("MarketByOrderBook.Cancel ticks mismatch: booked " + std::to_string(priceLevel.Ticks) + ", event " + std::to_string(order.Level.Ticks) + ", PriorityId " + std::to_string(order.PriorityId()));

			int32_t ticks = priceLevel.Ticks;
			int64_t remaining = UnlinkFromPriceLevel(side, orderNode);
			FreeOrderNode(orderNodeIndex);

			if (side == Side::Buy) _bidsCount--; else _asksCount--;
			if (PriceLevelChanged)
				PriceLevelChanged(side, ticks, remaining);
		}

		void SortedTicks(const Tools::HashMap<int32_t, int32_t>& levels) const
		{
			levels.CopyKeys(_ticks);
			std::sort(_ticks.begin(), _ticks.end());
		}

		void CopySide(Data::Side side, const Tools::HashMap<int32_t, int32_t>& levels, std::span<Order> dst) const
		{
			size_t written = 0;
			if (levels.Count() > 0)
			{
				SortedTicks(levels);
				// best first: bids descend from the highest price, asks ascend from the lowest
				size_t count = _ticks.size();
				for (size_t i = 0; i < count; i++)
				{
					int32_t priceLevelTicks = side == Side::Buy ? _ticks[count - 1 - i] : _ticks[i];
					const PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(levels[priceLevelTicks])];
					for (int32_t orderNodeIndex = priceLevel.Head; orderNodeIndex >= 0; orderNodeIndex = _orderNodes[static_cast<size_t>(orderNodeIndex)].Next)
					{
						const OrderNode& orderNode = _orderNodes[static_cast<size_t>(orderNodeIndex)];
						// Why the check before the write: a C# span write past its end throws (text as .NET's); here it would write past the buffer.
						// Reached only on a corrupt book: a Cancel at the wrong price leaves its node linked with its id gone (report §28)
						if (written >= dst.size())
							throw std::out_of_range("Index was outside the bounds of the array.");
						dst[written++] = Order(orderNode.PriorityId, MarketByOrderAction::Add, side, priceLevelTicks, orderNode.Quantity);
					}
				}
			}

			if (written != dst.size())
				throw std::runtime_error("MarketByOrderBook.CopySide wrote " + std::to_string(written) + " orders, expected " + std::to_string(dst.size()) + " (" + Tools::EnumName(side) + ")");
		}

		void CopySideLevels(Data::Side side, const Tools::HashMap<int32_t, int32_t>& levels, std::span<Level> dst) const
		{
			size_t written = 0;
			if (levels.Count() > 0)
			{
				SortedTicks(levels);
				// best first: bids descend from the highest price, asks ascend from the lowest
				size_t count = _ticks.size();
				for (size_t i = 0; i < count && written < dst.size(); i++)
				{
					int32_t priceLevelTicks = side == Side::Buy ? _ticks[count - 1 - i] : _ticks[i];
					const PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(levels[priceLevelTicks])];
					dst[written++] = Level{ priceLevelTicks, static_cast<int32_t>(priceLevel.Quantity) };
				}
			}

			if (written != dst.size())
				throw std::runtime_error("MarketByOrderBook.CopySideLevels wrote " + std::to_string(written) + " levels, expected " + std::to_string(dst.size()) + " (" + Tools::EnumName(side) + ")");
		}

		Tools::HashMap<int32_t, int32_t>& GetLevels(Data::Side side)
		{
			switch (side)
			{
				case Side::Buy: return _bidLevels;
				case Side::Sell: return _askLevels;
				default: throw std::invalid_argument("MarketByOrderBook invalid side " + Tools::EnumName(side));
			}
		}

		int32_t GetOrCreatePriceLevel(Data::Side side, int32_t ticks)
		{
			bool found = false;
			int32_t& slot = GetLevels(side).GetOrAddRef(ticks, found);
			if (found)
				return slot;

			int32_t priceLevelIndex = AllocPriceLevel();   // touches _priceLevels only; the map slot reference stays valid
			_priceLevels[static_cast<size_t>(priceLevelIndex)] = PriceLevel{ .Ticks = ticks, .Head = -1, .Tail = -1, .Count = 0, .Quantity = 0 };
			slot = priceLevelIndex;
			return priceLevelIndex;
		}

		void AppendToTail(int32_t priceLevelIndex, int32_t orderNodeIndex)
		{
			PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(priceLevelIndex)];
			OrderNode& orderNode = _orderNodes[static_cast<size_t>(orderNodeIndex)];
			orderNode.Prev = priceLevel.Tail;
			orderNode.Next = -1;
			if (priceLevel.Tail >= 0) _orderNodes[static_cast<size_t>(priceLevel.Tail)].Next = orderNodeIndex;
			else priceLevel.Head = orderNodeIndex;
			priceLevel.Tail = orderNodeIndex;
			priceLevel.Count++;
			priceLevel.Quantity += orderNode.Quantity;
		}

		// Returns the level's remaining quantity (0 when the level empties and is freed). Side comes from the event; a wrong side
		// throws here (map mismatch) or at the next snapshot (count drift).
		int64_t UnlinkFromPriceLevel(Data::Side side, OrderNode& orderNode)
		{
			PriceLevel& priceLevel = _priceLevels[static_cast<size_t>(orderNode.PriceLevelIndex)];
			if (orderNode.Prev >= 0) _orderNodes[static_cast<size_t>(orderNode.Prev)].Next = orderNode.Next;
			else priceLevel.Head = orderNode.Next;
			if (orderNode.Next >= 0) _orderNodes[static_cast<size_t>(orderNode.Next)].Prev = orderNode.Prev;
			else priceLevel.Tail = orderNode.Prev;

			priceLevel.Count--;
			priceLevel.Quantity -= orderNode.Quantity;

			if (priceLevel.Count == 0)
			{
				int32_t removedIndex = -1;
				if (!GetLevels(side).TryRemove(priceLevel.Ticks, removedIndex) || removedIndex != orderNode.PriceLevelIndex)
					throw std::runtime_error("MarketByOrderBook corrupt: " + Tools::EnumName(side) + " does not own level " + std::to_string(priceLevel.Ticks) + ", PriorityId " + std::to_string(orderNode.PriorityId));
				FreePriceLevel(orderNode.PriceLevelIndex);
				return 0;
			}
			return priceLevel.Quantity;
		}

		int32_t AllocOrderNode()
		{
			if (_freeOrderNode >= 0)
			{
				int32_t index = _freeOrderNode;
				_freeOrderNode = _orderNodes[static_cast<size_t>(index)].Next;
				return index;
			}
			if (_orderNodesUsed == static_cast<int32_t>(_orderNodes.size()))
				_orderNodes.resize(_orderNodes.size() << 1);
			return _orderNodesUsed++;
		}

		void FreeOrderNode(int32_t index)
		{
			_orderNodes[static_cast<size_t>(index)].Next = _freeOrderNode;
			_freeOrderNode = index;
		}

		int32_t AllocPriceLevel()
		{
			if (_freePriceLevel >= 0)
			{
				int32_t index = _freePriceLevel;
				_freePriceLevel = _priceLevels[static_cast<size_t>(index)].Head;
				return index;
			}
			if (_priceLevelsUsed == static_cast<int32_t>(_priceLevels.size()))
				_priceLevels.resize(_priceLevels.size() << 1);
			return _priceLevelsUsed++;
		}

		void FreePriceLevel(int32_t index)
		{
			_priceLevels[static_cast<size_t>(index)].Head = _freePriceLevel;
			_priceLevels[static_cast<size_t>(index)].Count = -1;
			_freePriceLevel = index;
		}
	};
}
//END_FILE HFT/Data/MarketByOrder.hpp
