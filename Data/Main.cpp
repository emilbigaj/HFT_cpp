#include "MarketByOrder.hpp"
#include "MarketByPriceFromOrders.hpp"
#include "Instrument.hpp"
#include <climits>
#include <cmath>
#include <tuple>
#include "MarketByPrice.hpp"
#include "Tick.hpp"
#include "Series.hpp"
#include "Symbology.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <iostream>
#include <map>
#include <new>
#include <random>
#include <unordered_map>
#include <vector>

// Minimal check harness: prints each failure, returns non-zero if any check failed.
static int32_t s_failures = 0;
#define CHECK(cond)                                                                              \
    do                                                                                           \
    {                                                                                            \
        if (!(cond))                                                                             \
        {                                                                                        \
            std::cout << "FAIL  " << #cond << "  (line " << __LINE__ << ")" << std::endl;        \
            ++s_failures;                                                                        \
        }                                                                                        \
    } while (0)

static int32_t SumLevels(const Data::SideByPrice64& side)
{
    int32_t sum = 0;
    Data::SideByPrice64::Enumerator enumerator = side.GetEnumerator();
    while (enumerator.MoveNext())
        sum += enumerator.Current().Quantity;
    return sum;
}

static void CheckQuantityInvariant(Data::Side sideValue, uint32_t seed)
{
    std::mt19937 rng(seed);
    Data::SideByPrice64 side(sideValue);
    int32_t center = 1000;
    int32_t delta;
    int32_t mismatches = 0;

    for (int32_t i = 0; i < 200000; i++)
    {
        int32_t roll = static_cast<int32_t>(rng() % 100);
        int32_t ticks;
        if (roll < 2)
            ticks = center + static_cast<int32_t>(rng() % 400) - 200;           // far re-anchors and far-worse drops
        else if (roll < 10)
            ticks = side.BestTicks() + (static_cast<int32_t>(sideValue) * static_cast<int32_t>(rng() % 70)); // better prices, aliased into the window
        else
            ticks = side.BestTicks() - (static_cast<int32_t>(sideValue) * static_cast<int32_t>(rng() % 70)); // worse, incl. evictions at the window edge

        if (roll == 0)
            center = ticks;

        int32_t quantity = (rng() % 3 == 0) ? 0 : static_cast<int32_t>(rng() % 50) + 1;
        side.TrySetQuantity(ticks, quantity, delta);

        if (side.Quantity() != SumLevels(side))
            mismatches++;
    }
    CHECK(mismatches == 0);
}


// ---------------------------------------------------------------------------------------------------------------------
// MarketByOrder: a port of C#'s MarketByOrderBookTest (fuzz against a naive reference model, then a snapshot round trip),
// plus every refusal and hook checked on its own.
// ---------------------------------------------------------------------------------------------------------------------

// The message text of what f throws, or "" when it does not throw.
template <typename F>
static std::string ThrownMessage(F&& f)
{
    try { f(); }
    catch (const std::exception& e) { return e.what(); }
    return "";
}

static std::vector<uint8_t> Snapshot(const Data::MarketByOrderBook& book)
{
    std::vector<uint8_t> bytes(static_cast<size_t>(book.SnapshotSizeOf()));
    book.CopyToSnapshot(7, bytes);
    return bytes;
}

static std::vector<uint8_t> PriceSnapshot(const Data::MarketByOrderBook& book, int32_t maxLevels = INT32_MAX)
{
    std::vector<uint8_t> bytes(static_cast<size_t>(book.MarketByPriceSizeOf(maxLevels)));
    book.CopyToMarketByPriceSnapshot(7, bytes, maxLevels);
    return bytes;
}

// A side's levels, best first, within 64 ticks of its best (C#'s MarketByOrderBookTest.Window)
static std::vector<Data::Level> Window(std::span<const Data::Level> levelsBestFirst)
{
    std::vector<Data::Level> window;
    for (const Data::Level& level : levelsBestFirst)
        if (std::abs(level.Ticks - levelsBestFirst[0].Ticks) < Data::SideByPrice64::Capacity)
            window.push_back(level);
    return window;
}

static std::vector<Data::Level> Levels(Data::SideByPrice64::Enumerator enumerator)
{
    std::vector<Data::Level> levels;
    while (enumerator.MoveNext())
        levels.push_back(enumerator.Current());
    return levels;
}

static bool LevelsEqual(const std::vector<Data::Level>& left, const std::vector<Data::Level>& right)
{
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](const Data::Level& a, const Data::Level& b) { return a.Ticks == b.Ticks && a.Quantity == b.Quantity; });
}

// The book's levels within 64 ticks of each side's best must be exactly the 64-tick book's, best first
static bool WindowMatches(const Data::MarketByOrderBook& book, const Data::MarketByPrice64& marketByPrice64)
{
    std::vector<uint8_t> fullDepthBytes = PriceSnapshot(book);
    const Data::MarketByPrice& fullDepth = *reinterpret_cast<const Data::MarketByPrice*>(fullDepthBytes.data());
    std::vector<Data::Level> expectedBids = Window(fullDepth.BidsAsSpan(std::span<const uint8_t>(fullDepthBytes)));
    std::vector<Data::Level> expectedAsks = Window(fullDepth.AsksAsSpan(std::span<const uint8_t>(fullDepthBytes)));
    return LevelsEqual(expectedBids, Levels(marketByPrice64.EnumerateBids())) && LevelsEqual(expectedAsks, Levels(marketByPrice64.EnumerateAsks()));
}

static std::vector<uint8_t> Message(Data::TickType tickType, const std::vector<Data::Order>& bids, const std::vector<Data::Order>& asks, int64_t exchangeNanos = 1000)
{
    std::vector<uint8_t> bytes(static_cast<size_t>(Data::MarketByOrder::SizeOf(static_cast<int32_t>(bids.size()), static_cast<int32_t>(asks.size()))));
    Data::MarketByOrder& mbo = *reinterpret_cast<Data::MarketByOrder*>(bytes.data());
    mbo = Data::MarketByOrder(tickType, 3, Tools::Timestamp(exchangeNanos), Tools::Timestamp(exchangeNanos + 1), Tools::Timestamp(exchangeNanos + 2), static_cast<int32_t>(bids.size()), static_cast<int32_t>(asks.size()));
    std::copy(bids.begin(), bids.end(), mbo.BidsAsSpan(std::span<uint8_t>(bytes)).begin());
    std::copy(asks.begin(), asks.end(), mbo.AsksAsSpan(std::span<uint8_t>(bytes)).begin());
    return bytes;
}

class MarketByOrderFuzz
{
    struct RefOrder { uint64_t Id; Data::Side Side; int32_t Ticks; int32_t Quantity; int64_t Seq; };

    std::mt19937_64 _random{ 1 };
    std::unordered_map<uint64_t, RefOrder> _reference;
    std::vector<uint64_t> _liveIds;
    std::unordered_map<uint64_t, size_t> _liveIndex;
    uint64_t _nextId = 1;
    int64_t _seq = 0;

    double NextDouble() { return std::uniform_real_distribution<double>(0.0, 1.0)(_random); }
    int32_t Next(int32_t lo, int32_t hiExclusive) { return std::uniform_int_distribution<int32_t>(lo, hiExclusive - 1)(_random); }
    uint64_t PickLiveId() { return _liveIds[static_cast<size_t>(Next(0, static_cast<int32_t>(_liveIds.size())))]; }

    void RemoveLiveId(uint64_t id)
    {
        size_t index = _liveIndex[id];
        uint64_t last = _liveIds.back();
        _liveIds[index] = last;
        _liveIndex[last] = index;
        _liveIds.pop_back();
        _liveIndex.erase(id);
    }

    Data::MarketByPrice64 _marketByPrice64;   // the converter's book

    // every event goes to the book and to the converter in lockstep
    void Apply(Data::MarketByOrderBook& book, Data::MarketByPriceFromOrders& byOrder, Data::Side side, const Data::Order& order)
    {
        book.Apply(side, order);
        Data::NoPriceLevelChanged noPriceLevelChanged;
        byOrder.ApplyOrders(side, std::span<const Data::Order>(&order, 1), _marketByPrice64, noPriceLevelChanged);
    }

    void Step(Data::MarketByOrderBook& book, Data::MarketByPriceFromOrders& byOrder)
    {
        double roll = NextDouble();
        if (_liveIds.size() < 50 || roll < 0.45)
        {
            uint64_t id = _nextId++;
            Data::Side side = NextDouble() < 0.5 ? Data::Side::Buy : Data::Side::Sell;
            int32_t ticks = Next(1000, 1101);
            int32_t quantity = Next(1, 1000);
            Apply(book, byOrder, side, Data::Order(id, Data::MarketByOrderAction::Add, side, ticks, quantity));
            _reference[id] = RefOrder{ id, side, ticks, quantity, ++_seq };
            _liveIndex[id] = _liveIds.size();
            _liveIds.push_back(id);
        }
        else if (roll < 0.70)
        {
            RefOrder& reference = _reference[PickLiveId()];
            double kind = NextDouble();
            if (kind < 0.5 && reference.Quantity > 1)
            {
                int32_t quantityReduced = Next(1, reference.Quantity);
                Apply(book, byOrder, reference.Side, Data::Order(reference.Id, Data::MarketByOrderAction::Reduce, reference.Side, reference.Ticks, quantityReduced));
                reference.Quantity -= quantityReduced;
            }
            else
            {
                int32_t newTicks = kind < 0.75 ? reference.Ticks : Next(1000, 1101);
                int32_t newQuantity = kind < 0.75 ? reference.Quantity + Next(1, 500) : reference.Quantity;
                Apply(book, byOrder, reference.Side, Data::Order(reference.Id, Data::MarketByOrderAction::Cancel, reference.Side, reference.Ticks, reference.Quantity));
                Apply(book, byOrder, reference.Side, Data::Order(reference.Id, Data::MarketByOrderAction::Add, reference.Side, newTicks, newQuantity));
                reference.Ticks = newTicks;
                reference.Quantity = newQuantity;
                reference.Seq = ++_seq;
            }
        }
        else if (roll < 0.90)
        {
            RefOrder reference = _reference[PickLiveId()];
            Apply(book, byOrder, reference.Side, Data::Order(reference.Id, Data::MarketByOrderAction::Cancel, reference.Side, reference.Ticks, reference.Quantity));
            RemoveLiveId(reference.Id);
            _reference.erase(reference.Id);
        }
        else
        {
            // a print: informational, must not mutate; a junk id on purpose
            Data::Side side = NextDouble() < 0.5 ? Data::Side::Buy : Data::Side::Sell;
            Apply(book, byOrder, side, Data::Order(_random() & 0xFFFFFFFFFFFFull, Data::MarketByOrderAction::Trade, side, Next(1000, 1101), Next(1, 100)));
        }
    }

    bool VerifySide(std::span<const Data::Order> actual, Data::Side side)
    {
        std::vector<RefOrder> expected;
        for (const auto& [id, reference] : _reference)
            if (reference.Side == side)
                expected.push_back(reference);
        std::sort(expected.begin(), expected.end(), [side](const RefOrder& a, const RefOrder& b)
        {
            int32_t ka = side == Data::Side::Buy ? -a.Ticks : a.Ticks, kb = side == Data::Side::Buy ? -b.Ticks : b.Ticks;
            return ka != kb ? ka < kb : a.Seq < b.Seq;
        });
        if (actual.size() != expected.size())
            return false;
        for (size_t i = 0; i < expected.size(); i++)
        {
            const Data::Order& order = actual[i];
            if (order.PriorityId() != expected[i].Id || order.Level.Ticks != expected[i].Ticks || order.Level.Quantity != expected[i].Quantity
                || order.OrderAction() != Data::MarketByOrderAction::Add || order.Side() != side)
                return false;
        }
        return true;
    }

public:
    int32_t Failures = 0;

    void Verify(const Data::MarketByOrderBook& book, const Data::MarketByPriceFromOrders& byOrder)
    {
        std::vector<uint8_t> bytes = Snapshot(book);
        const Data::MarketByOrder& snapshot = *reinterpret_cast<const Data::MarketByOrder*>(bytes.data());
        if (!VerifySide(snapshot.BidsAsSpan(std::span<const uint8_t>(bytes)), Data::Side::Buy) || !VerifySide(snapshot.AsksAsSpan(std::span<const uint8_t>(bytes)), Data::Side::Sell))
            Failures++;
        // the converter's 64-tick book must hold exactly the book's levels within 64 ticks of each side's best
        if (!byOrder.IsValid() || !WindowMatches(book, _marketByPrice64))
            Failures++;
    }

    void Run(int32_t iterations, int32_t verifyEvery)
    {
        Data::MarketByOrderBook book(16, 4);   // tiny: forces pool and map growth
        Data::MarketByPriceFromOrders byOrder(64, 256);   // tiny: forces the far-price list
        for (int32_t i = 0; i < iterations; i++)
        {
            Step(book, byOrder);
            if (i % verifyEvery == 0)
                Verify(book, byOrder);
        }
        Verify(book, byOrder);

        // Snapshot -> Apply -> Snapshot is byte-identical; the snapshot also rebuilds the converter's book to the same window
        std::vector<uint8_t> bytes = Snapshot(book);
        Data::MarketByOrderBook copy;
        copy.Apply(bytes);
        if (Snapshot(copy) != bytes)
            Failures++;
        Data::MarketByPriceFromOrders copyByOrder;
        Data::MarketByPrice64 copyMarketByPrice64;
        copyByOrder.Apply(bytes, copyMarketByPrice64);
        if (!WindowMatches(book, copyMarketByPrice64))
            Failures++;
        std::cout << "MarketByOrder fuzz: " << iterations << " ops, final " << book.ToString() << std::endl;
    }
};

static void MarketByOrderTests()
{
    using Data::MarketByOrderAction;
    using Data::Order;
    using Data::Side;

    // Wire layout and packing, as C#'s
    CHECK(sizeof(Order) == 16 && sizeof(Data::MarketByOrder) == 40);
    {
        Order order(0x123456789ABCull, MarketByOrderAction::Cancel, Side::Sell, 1005, 7);
        uint64_t packed;
        std::memcpy(&packed, &order, 8);
        CHECK(packed == ((0x123456789ABCull << 16) | (2ull << 8) | 0xFFull));
        CHECK(order.PriorityId() == 0x123456789ABCull && order.OrderAction() == MarketByOrderAction::Cancel && order.Side() == Side::Sell);
        CHECK(Order(1ull << 50, MarketByOrderAction::Add, Side::Buy, 1, 1).PriorityId() == 0);   // the id is 48 bits
        CHECK(Order(9, MarketByOrderAction::OwnMakerTrade, Side::Buy, 1, 1).OwnFillQuantity() == 9 && Order(9, MarketByOrderAction::Trade, Side::Buy, 1, 1).OwnFillQuantity() == 0);
        CHECK(Order(9, MarketByOrderAction::Trade, Side::Buy, 4, 5).NewOwnTakerTrade().OrderAction() == MarketByOrderAction::OwnTakerTrade);
        CHECK(Order(9, MarketByOrderAction::Trade, Side::Sell, 4, 5).NewOwnMakerTrade(3).OwnFillQuantity() == 3);
        CHECK(Order(1, MarketByOrderAction::Trade, Side::Buy, 1, 1).IsPrint() && !Order(1, MarketByOrderAction::Reduce, Side::Buy, 1, 1).IsPrint());
        CHECK(ThrownMessage([] { Data::MarketByOrder(Data::TickType::MarketByOrder, 0, Tools::Timestamp(0), Tools::Timestamp(0), Tools::Timestamp(0), 0, 0); }) == "Invalid mboType: MarketByOrder");
    }

    // Queue order: Add appends at the tail; a Reduce keeps position; an increase (Cancel + Add) goes to the back
    {
        Data::MarketByOrderBook book;
        book.Apply(Side::Buy, Order(1, MarketByOrderAction::Add, Side::Buy, 100, 5));
        book.Apply(Side::Buy, Order(2, MarketByOrderAction::Add, Side::Buy, 100, 6));
        book.Apply(Side::Buy, Order(3, MarketByOrderAction::Add, Side::Flat, 101, 1));   // Flat is accepted
        book.Apply(Side::Buy, Order(1, MarketByOrderAction::Reduce, Side::Buy, 100, 2));
        std::vector<uint8_t> bytes = Snapshot(book);
        const Data::MarketByOrder& mbo = *reinterpret_cast<const Data::MarketByOrder*>(bytes.data());
        std::span<const Order> bids = mbo.BidsAsSpan(std::span<const uint8_t>(bytes));
        CHECK(bids.size() == 3 && bids[0].PriorityId() == 3 && bids[1].PriorityId() == 1 && bids[1].Level.Quantity == 3 && bids[2].PriorityId() == 2);
        book.Apply(Side::Buy, Order(1, MarketByOrderAction::Cancel, Side::Buy, 0, 0));   // Ticks 0: any price
        book.Apply(Side::Buy, Order(1, MarketByOrderAction::Add, Side::Buy, 100, 9));
        bytes = Snapshot(book);
        bids = reinterpret_cast<const Data::MarketByOrder*>(bytes.data())->BidsAsSpan(std::span<const uint8_t>(bytes));
        CHECK(bids[1].PriorityId() == 2 && bids[2].PriorityId() == 1);
        CHECK(book.BidsCount() == 3 && book.BidLevelsCount() == 2 && book.AsksCount() == 0);
        std::vector<uint8_t> top = PriceSnapshot(book, 1);
        const Data::MarketByPrice& mbp = *reinterpret_cast<const Data::MarketByPrice*>(top.data());
        CHECK(mbp.BidsCount == 1 && mbp.BidsAsSpan(std::span<const uint8_t>(top))[0].Ticks == 101 && mbp.TickHeader.TickType == Data::TickType::MarketByPriceSnapshot);
        CHECK(book.ToString() == "MarketByOrderBook Bids: 3 orders / 2 levels, Asks: 0 orders / 0 levels");
    }

    // PriceLevelChanged reports the level total after each change, 0 when it goes
    {
        Data::MarketByOrderBook book;
        std::vector<std::tuple<Side, int32_t, int64_t>> seen;
        book.PriceLevelChanged = [&seen](Side side, int32_t ticks, int64_t total) { seen.emplace_back(side, ticks, total); };
        book.Apply(Side::Sell, Order(1, MarketByOrderAction::Add, Side::Sell, 200, 4));
        book.Apply(Side::Sell, Order(2, MarketByOrderAction::Add, Side::Sell, 200, 3));
        book.Apply(Side::Sell, Order(1, MarketByOrderAction::Reduce, Side::Sell, 200, 1));
        book.Apply(Side::Sell, Order(1, MarketByOrderAction::Cancel, Side::Sell, 200, 3));
        book.Apply(Side::Sell, Order(2, MarketByOrderAction::Cancel, Side::Sell, 200, 3));
        book.Apply(Side::Sell, Order(5, MarketByOrderAction::Trade, Side::Sell, 200, 3));   // a print: no change, no call
        CHECK(seen.size() == 5);
        CHECK(seen[0] == std::make_tuple(Side::Sell, 200, int64_t(4)) && seen[1] == std::make_tuple(Side::Sell, 200, int64_t(7)) && seen[2] == std::make_tuple(Side::Sell, 200, int64_t(6))
            && seen[3] == std::make_tuple(Side::Sell, 200, int64_t(3)) && seen[4] == std::make_tuple(Side::Sell, 200, int64_t(0)));
        CHECK(book.AskLevelsCount() == 0 && book.AsksCount() == 0);
    }

    // Every refusal, with C#'s text
    {
        Data::MarketByOrderBook book;
        book.Apply(Side::Buy, Order(1, MarketByOrderAction::Add, Side::Buy, 100, 5));
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(2, MarketByOrderAction::Add, Side::Buy, 100, 0)); }) == "MarketByOrderBook.Add non-positive quantity 0, PriorityId 2");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Add, Side::Buy, 100, 1)); }) == "MarketByOrderBook.Add duplicate PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(9, MarketByOrderAction::Reduce, Side::Buy, 100, 1)); }) == "MarketByOrderBook.Reduce unknown PriorityId 9");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Reduce, Side::Buy, 100, 0)); }) == "MarketByOrderBook.Reduce non-positive quantity 0, PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Reduce, Side::Buy, 101, 1)); }) == "MarketByOrderBook.Reduce price change must arrive as Cancel + Add: booked 100, event 101, PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Reduce, Side::Buy, 100, 5)); }) == "MarketByOrderBook.Reduce must leave quantity resting: booked 5, reduced by 5, PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(9, MarketByOrderAction::Cancel, Side::Buy, 100, 1)); }) == "MarketByOrderBook.Cancel unknown PriorityId 9");
        CHECK(ThrownMessage([&] { book.Apply(Side::Sell, Order(1, MarketByOrderAction::Add, Side::Buy, 100, 1)); }) == "MarketByOrderBook.Apply side mismatch: packed Buy, applied as Sell, PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, static_cast<MarketByOrderAction>(7), Side::Buy, 100, 1)); }) == "MarketByOrderBook.Apply unknown action 7");
        CHECK(ThrownMessage([&] { book.Apply(Side::Flat, Order(3, MarketByOrderAction::Add, Side::Flat, 100, 1)); }) == "MarketByOrderBook invalid side Flat");
        CHECK(book.BidsCount() == 1 && Snapshot(book).size() == static_cast<size_t>(Data::MarketByOrder::SizeOf(1, 0)));   // nothing above changed the book
        // A cancel at the wrong price removes the id first and then throws, as C# does
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Cancel, Side::Buy, 101, 5)); }) == "MarketByOrderBook.Cancel ticks mismatch: booked 100, event 101, PriorityId 1");
        CHECK(ThrownMessage([&] { book.Apply(Side::Buy, Order(1, MarketByOrderAction::Cancel, Side::Buy, 100, 5)); }) == "MarketByOrderBook.Cancel unknown PriorityId 1");
        std::vector<uint8_t> partial = Message(Data::TickType::MarketByOrderPartialUpdate, {}, {});
        CHECK(ThrownMessage([&] { book.Apply(partial); }) == "MarketByOrderBook.Apply does not support TickType MarketByOrderPartialUpdate");

    }

    // The wire path: a snapshot rebuilds, an update applies bids then asks and stamps the times
    {
        Data::MarketByOrderBook book;
        book.Apply(Side::Buy, Order(99, MarketByOrderAction::Add, Side::Buy, 50, 1));
        std::vector<uint8_t> snapshot = Message(Data::TickType::MarketByOrderSnapshot, { Order(1, MarketByOrderAction::Add, Side::Buy, 100, 5) }, { Order(2, MarketByOrderAction::Add, Side::Sell, 102, 6) }, 5000);
        book.Apply(snapshot);
        CHECK(book.BidsCount() == 1 && book.ExchangeTimestamp == Tools::Timestamp(5000) && book.SendingTimestamp == Tools::Timestamp(5001) && book.NicTimestamp == Tools::Timestamp(5002));
        std::vector<uint8_t> update = Message(Data::TickType::MarketByOrderUpdate, { Order(3, MarketByOrderAction::Add, Side::Buy, 101, 2), Order(7, MarketByOrderAction::Trade, Side::Sell, 102, 1) }, { Order(2, MarketByOrderAction::Reduce, Side::Sell, 102, 1) }, 6000);
        book.Apply(update);
        CHECK(Snapshot(book).size() == static_cast<size_t>(Data::MarketByOrder::SizeOf(2, 1)));
    }

    // HashMap against std::unordered_map, through growth, removal and reuse
    {
        Tools::HashMap<uint64_t, int32_t> map(4);
        std::unordered_map<uint64_t, int32_t> reference;
        std::mt19937_64 rng(7);
        int32_t mismatches = 0;
        for (int32_t i = 0; i < 300000; i++)
        {
            uint64_t key = rng() % 5000;
            int32_t op = static_cast<int32_t>(rng() % 3);
            int32_t value = static_cast<int32_t>(rng() % 1000000);
            if (op == 0)
            {
                if (map.TryAdd(key, value) != reference.emplace(key, value).second) mismatches++;
            }
            else if (op == 1)
            {
                int32_t removed = 0;
                bool had = reference.count(key) != 0;
                if (map.TryRemove(key, removed) != had || (had && removed != reference[key])) mismatches++;
                reference.erase(key);
            }
            else
            {
                int32_t got = 0;
                bool had = reference.count(key) != 0;
                if (map.TryGetValue(key, got) != had || (had && got != reference[key])) mismatches++;
            }
            if (map.Count() != static_cast<int32_t>(reference.size())) mismatches++;
        }
        std::vector<uint64_t> keys;
        map.CopyKeys(keys);
        std::sort(keys.begin(), keys.end());
        std::vector<uint64_t> expected;
        for (const auto& [key, value] : reference) expected.push_back(key);
        std::sort(expected.begin(), expected.end());
        CHECK(mismatches == 0 && keys == expected);
    }

    MarketByOrderFuzz fuzz;
    fuzz.Run(100000, 1000);
    CHECK(fuzz.Failures == 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// MarketByPriceFromOrders (C# Data/MarketByPriceFromOrders.cs, P66): the refill, the far-price list, Reset, the snapshot in parts.
// ---------------------------------------------------------------------------------------------------------------------

struct RecordingReceiver
{
    std::vector<std::tuple<Data::Side, int32_t, int32_t>> Calls;
    void OnPriceLevelChanged(Data::Side side, int32_t ticks, int32_t quantity) { Calls.emplace_back(side, ticks, quantity); }
};

static void MarketByPriceFromOrdersTests()
{
    using Data::MarketByOrderAction;
    using Data::Order;
    using Data::Side;
    static_assert(Data::PriceLevelChanged<Data::NoPriceLevelChanged> && Data::PriceLevelChanged<RecordingReceiver>);

    // A one-message snapshot fills each side's best and the 63 ticks behind it; an emptied best refills the window from full depth
    {
        std::vector<Order> bids;
        for (int32_t ticks = 100; ticks >= 30; ticks--)
            bids.push_back(Order(static_cast<uint64_t>(ticks), MarketByOrderAction::Add, Side::Buy, ticks, ticks));
        std::vector<uint8_t> snapshot = Message(Data::TickType::MarketByOrderSnapshot, bids, { Order(1000, MarketByOrderAction::Add, Side::Sell, 105, 7) }, 5000);
        Data::MarketByPriceFromOrders converter;
        Data::MarketByPrice64 book;
        converter.Apply(snapshot, book);
        CHECK(converter.IsValid() && book.BidsCount() == 64 && book.Bids.BestTicks() == 100 && book.GetBidQuantity(37) == 37 && book.GetBidQuantity(36) == 0);
        CHECK(book.AsksCount() == 1 && book.ExchangeTimestamp == Tools::Timestamp(5000) && book.NicTimestamp == Tools::Timestamp(5002));
        CHECK(converter.GetQuantity(Side::Buy, 30) == 30 && converter.HasLevels(Side::Sell));

        RecordingReceiver receiver;
        std::vector<uint8_t> update = Message(Data::TickType::MarketByOrderUpdate, { Order(100, MarketByOrderAction::Cancel, Side::Buy, 100, 100) }, {}, 6000);
        converter.Apply(update, book, receiver);
        CHECK(book.Bids.BestTicks() == 99 && book.GetBidQuantity(36) == 36 && book.BidsCount() == 64);
        CHECK(receiver.Calls.size() == 2 && receiver.Calls[0] == std::make_tuple(Side::Buy, 100, 0) && receiver.Calls[1] == std::make_tuple(Side::Buy, 36, 36));

        // A level that only moves its total: one call, no refill
        receiver.Calls.clear();
        converter.Apply(Message(Data::TickType::MarketByOrderUpdate, { Order(99, MarketByOrderAction::Reduce, Side::Buy, 99, 9) }, {}), book, receiver);
        CHECK(receiver.Calls.size() == 1 && receiver.Calls[0] == std::make_tuple(Side::Buy, 99, 90) && book.GetBidQuantity(99) == 90);
    }

    // The best empties with nothing left in the old window: the next best comes from full depth, far behind
    {
        Data::MarketByPriceFromOrders converter;
        Data::MarketByPrice64 book;
        converter.Apply(Message(Data::TickType::MarketByOrderSnapshot, {}, { Order(1, MarketByOrderAction::Add, Side::Sell, 200, 5), Order(2, MarketByOrderAction::Add, Side::Sell, 400, 6), Order(3, MarketByOrderAction::Add, Side::Sell, 420, 2) }), book);
        CHECK(book.AsksCount() == 1 && book.Asks.BestTicks() == 200);
        RecordingReceiver receiver;
        converter.Apply(Message(Data::TickType::MarketByOrderUpdate, {}, { Order(1, MarketByOrderAction::Cancel, Side::Sell, 200, 5) }), book, receiver);
        CHECK(book.AsksCount() == 2 && book.Asks.BestTicks() == 400 && book.GetAskQuantity(420) == 2);
        CHECK(receiver.Calls.size() == 3 && receiver.Calls[1] == std::make_tuple(Side::Sell, 400, 6) && receiver.Calls[2] == std::make_tuple(Side::Sell, 420, 2));
    }

    // Far prices: the short list holds them; one too many, a level going negative or an unknown action resets the book
    {
        Data::MarketByPriceFromOrders converter(64, 2);
        Data::MarketByPrice64 book;
        Data::NoPriceLevelChanged none;
        auto apply = [&](Side side, Order order) { converter.ApplyOrders(side, std::span<const Order>(&order, 1), book, none); };
        apply(Side::Buy, Order(1, MarketByOrderAction::Add, Side::Buy, 1000, 3));   // anchors the window on 1000: [968, 1032)
        apply(Side::Buy, Order(2, MarketByOrderAction::Add, Side::Buy, 5000, 4));   // outside: the list
        apply(Side::Buy, Order(3, MarketByOrderAction::Add, Side::Buy, -5000, 5));  // outside: the list, now full
        CHECK(converter.IsValid() && converter.GetQuantity(Side::Buy, 5000) == 4 && converter.GetQuantity(Side::Buy, -5000) == 5 && book.Bids.BestTicks() == 5000);
        apply(Side::Buy, Order(2, MarketByOrderAction::Cancel, Side::Buy, 5000, 4));   // leaves the list; the best empties and refills from 1000
        CHECK(converter.IsValid() && book.Bids.BestTicks() == 1000 && converter.GetQuantity(Side::Buy, 5000) == 0);
        apply(Side::Buy, Order(4, MarketByOrderAction::Add, Side::Buy, 7000, 1));
        apply(Side::Buy, Order(5, MarketByOrderAction::Add, Side::Buy, 8000, 1));   // a third far price: no room
        CHECK(!converter.IsValid() && book.IsEmpty());
        apply(Side::Buy, Order(6, MarketByOrderAction::Add, Side::Buy, 1001, 1));   // not valid: nothing goes in until a snapshot
        CHECK(book.IsEmpty() && converter.GetQuantity(Side::Buy, 1001) == 0);

        Data::MarketByPriceFromOrders negative;
        Data::MarketByPrice64 negativeBook;
        negative.ApplyOrders(Side::Sell, std::span<const Order>(std::vector<Order>{ Order(1, MarketByOrderAction::Add, Side::Sell, 10, 2), Order(1, MarketByOrderAction::Cancel, Side::Sell, 10, 3) }), negativeBook, none);
        CHECK(!negative.IsValid() && negativeBook.IsEmpty() && negative.GetQuantity(Side::Sell, 10) == 2);   // the refused change left full depth as it was

        Data::MarketByPriceFromOrders unknown;
        Data::MarketByPrice64 unknownBook;
        Order prints[] = { Order(1, MarketByOrderAction::Trade, Side::Sell, 10, 2), Order(1, MarketByOrderAction::OwnTakerTrade, Side::Sell, 10, 2) };
        unknown.ApplyOrders(Side::Sell, std::span<const Order>(prints), unknownBook, none);
        CHECK(unknown.IsValid() && !unknown.HasLevels(Side::Sell));   // prints move nothing
        Order odd = Order(1, static_cast<MarketByOrderAction>(7), Side::Sell, 10, 2);
        unknown.ApplyOrders(Side::Sell, std::span<const Order>(&odd, 1), unknownBook, none);
        CHECK(!unknown.IsValid());

        Data::MarketByPriceFromOrders partial;
        Data::MarketByPrice64 partialBook;
        partial.Apply(Message(Data::TickType::MarketByOrderPartialUpdate, {}, {}), partialBook);
        CHECK(!partial.IsValid());
    }

    // The snapshot in parts equals the one-message snapshot; a spoiled one, or one a Reset interrupted, stays not valid
    {
        std::vector<Order> bids, asks;
        for (int32_t index = 0; index < 300; index++)
        {
            bids.push_back(Order(static_cast<uint64_t>(index + 1), MarketByOrderAction::Add, Side::Buy, 1000 - index % 90, 1 + index % 7));
            asks.push_back(Order(static_cast<uint64_t>(index + 1000), MarketByOrderAction::Add, Side::Sell, 1001 + index % 90, 1 + index % 5));
        }
        Data::MarketByPriceFromOrders whole;
        Data::MarketByPrice64 wholeBook;
        whole.Apply(Message(Data::TickType::MarketByOrderSnapshot, bids, asks, 7000), wholeBook);

        Data::MarketByPriceFromOrders parts;
        Data::MarketByPrice64 partsBook;
        parts.BeginSnapshot(partsBook, 1000, 1001);
        CHECK(!parts.IsValid());
        parts.AddSnapshotOrders(Side::Buy, std::span<const Order>(bids).subspan(0, 120));
        parts.AddSnapshotOrders(Side::Sell, std::span<const Order>(asks));
        parts.AddSnapshotOrders(Side::Buy, std::span<const Order>(bids).subspan(120));
        CHECK(!parts.IsValid() && partsBook.IsEmpty());
        parts.EndSnapshot(partsBook);
        CHECK(parts.IsValid() && LevelsEqual(Levels(wholeBook.EnumerateBids()), Levels(partsBook.EnumerateBids())) && LevelsEqual(Levels(wholeBook.EnumerateAsks()), Levels(partsBook.EnumerateAsks())));
        CHECK(wholeBook.BidsCount() == 64 && wholeBook.AsksCount() == 64);

        Data::MarketByPriceFromOrders spoiled(64, 1);
        Data::MarketByPrice64 spoiledBook;
        spoiled.BeginSnapshot(spoiledBook, 1000, std::nullopt);
        Order far[] = { Order(1, MarketByOrderAction::Add, Side::Buy, 9000, 1), Order(2, MarketByOrderAction::Add, Side::Buy, 9500, 1) };   // two far prices, room for one
        spoiled.AddSnapshotOrders(Side::Buy, std::span<const Order>(far));
        spoiled.EndSnapshot(spoiledBook);
        CHECK(!spoiled.IsValid() && spoiledBook.IsEmpty());

        Data::MarketByPriceFromOrders interrupted;
        Data::MarketByPrice64 interruptedBook;
        interrupted.BeginSnapshot(interruptedBook, std::nullopt, std::nullopt);
        interrupted.AddSnapshotOrders(Side::Buy, std::span<const Order>(bids));
        interrupted.Reset(interruptedBook);
        interrupted.EndSnapshot(interruptedBook);
        CHECK(!interrupted.IsValid() && interruptedBook.IsEmpty());
        interrupted.Apply(Message(Data::TickType::MarketByOrderSnapshot, bids, asks), interruptedBook);   // the next whole snapshot validates it
        CHECK(interrupted.IsValid() && interruptedBook.BidsCount() == 64);
    }

    // Extreme prices: the window's 64-bit clamp and C#'s wrapping arithmetic, with no signed overflow here
    {
        Data::MarketByPriceFromOrders converter;
        Data::MarketByPrice64 book;
        Data::NoPriceLevelChanged none;
        Order orders[] = { Order(1, MarketByOrderAction::Add, Side::Sell, INT_MAX, 1), Order(2, MarketByOrderAction::Add, Side::Sell, INT_MAX - 10, 2), Order(2, MarketByOrderAction::Cancel, Side::Sell, INT_MAX - 10, 2) };
        converter.ApplyOrders(Side::Sell, std::span<const Order>(orders), book, none);
        CHECK(converter.IsValid() && book.Asks.BestTicks() == INT_MAX && book.GetAskQuantity(INT_MAX) == 1);
        Order low[] = { Order(3, MarketByOrderAction::Add, Side::Buy, INT_MIN, 4), Order(4, MarketByOrderAction::Add, Side::Buy, INT_MIN + 3, 1), Order(4, MarketByOrderAction::Cancel, Side::Buy, INT_MIN + 3, 1) };
        converter.ApplyOrders(Side::Buy, std::span<const Order>(low), book, none);
        CHECK(converter.IsValid() && book.Bids.BestTicks() == INT_MIN && book.GetBidQuantity(INT_MIN) == 4);
    }

    // A side with levels at both ends of int32: the window stays inside int32, so walking to the next worse level ends. A window
    // centred with wrapping reached past INT32_MAX to INT32_MIN, sorted INT_MIN + 5 after INT_MAX - 10, and Fill and Refill cycled
    // between the two forever; and an edge 63 ticks past either end wrapped and let the far end into the book (C# P66 did both; report §29)
    {
        Data::MarketByPriceFromOrders converter(64, 4);
        Data::MarketByPrice64 book;
        converter.Apply(Message(Data::TickType::MarketByOrderSnapshot, { Order(3, MarketByOrderAction::Add, Side::Buy, INT_MIN + 10, 3), Order(4, MarketByOrderAction::Add, Side::Buy, INT_MAX - 5, 4) },
            { Order(1, MarketByOrderAction::Add, Side::Sell, INT_MAX - 10, 1), Order(2, MarketByOrderAction::Add, Side::Sell, INT_MIN + 5, 2) }), book);
        CHECK(converter.IsValid() && converter.GetQuantity(Side::Sell, INT_MAX - 10) == 1 && converter.GetQuantity(Side::Sell, INT_MIN + 5) == 2);
        CHECK(converter.GetQuantity(Side::Buy, INT_MIN + 10) == 3 && converter.GetQuantity(Side::Buy, INT_MAX - 5) == 4);
        CHECK(book.AsksCount() == 1 && book.Asks.BestTicks() == INT_MIN + 5 && book.BidsCount() == 1 && book.Bids.BestTicks() == INT_MAX - 5);   // Fill's edge is 64-bit: the far end is not in the window
        converter.Apply(Message(Data::TickType::MarketByOrderUpdate, { Order(4, MarketByOrderAction::Cancel, Side::Buy, INT_MAX - 5, 4) }, { Order(2, MarketByOrderAction::Cancel, Side::Sell, INT_MIN + 5, 2) }), book);
        CHECK(converter.IsValid() && converter.GetQuantity(Side::Sell, INT_MIN + 5) == 0 && converter.GetQuantity(Side::Buy, INT_MAX - 5) == 0);
        CHECK(book.AsksCount() == 1 && book.Asks.BestTicks() == INT_MAX - 10 && book.BidsCount() == 1 && book.Bids.BestTicks() == INT_MIN + 10);   // Refill reaches the far end

        Data::MarketByPriceFromOrders unanchored(64, 4);   // the first update anchors the window: at INT_MAX it ends at INT_MAX
        Data::MarketByPrice64 unanchoredBook;
        Data::NoPriceLevelChanged none;
        Order high[] = { Order(1, MarketByOrderAction::Add, Side::Sell, INT_MAX, 1), Order(2, MarketByOrderAction::Add, Side::Sell, INT_MAX - 63, 2), Order(3, MarketByOrderAction::Add, Side::Sell, INT_MIN, 3), Order(2, MarketByOrderAction::Cancel, Side::Sell, INT_MAX - 63, 2) };
        unanchored.ApplyOrders(Side::Sell, std::span<const Order>(high), unanchoredBook, none);
        CHECK(unanchored.IsValid() && unanchored.GetQuantity(Side::Sell, INT_MAX) == 1 && unanchored.GetQuantity(Side::Sell, INT_MIN) == 3);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Instruments (P57-P65): contract periods, names, the header layout, the decimal inverse, tick bands, fees.
// ---------------------------------------------------------------------------------------------------------------------

static void InstrumentTests()
{
    using Data::ContractPeriod;
    using Data::PeriodType;

    // ContractPeriod: text, short text, parse, order, JSON
    {
        CHECK(ContractPeriod(PeriodType::Month, 2027, 1).ToString() == "2027-01" && ContractPeriod(PeriodType::Month, 2027, 1).ToShortString() == "Jan27");
        CHECK(ContractPeriod(PeriodType::Day, 2026, 12, 10).ToString() == "2026-12-10" && ContractPeriod(PeriodType::Day, 2026, 12, 10).ToShortString() == "10Dec26");
        CHECK(ContractPeriod(PeriodType::Week, 2026, 12, 0, 1).ToString() == "2026-12w1" && ContractPeriod(PeriodType::Week, 2026, 12, 0, 1).ToShortString() == "Dec26w1");
        CHECK(ContractPeriod(PeriodType::Quarter, 2027, 1).ToString() == "2027-Q1" && ContractPeriod(PeriodType::Quarter, 2027, 4).ToShortString() == "Q2-27");
        for (const char* text : { "2027-01", "2026-12-10", "2026-12w1", "2027-Q3" })
            CHECK(ContractPeriod::FromString(text).ToString() == text);
        CHECK(ContractPeriod::FromString("2027-Q3").Month == 7);
        CHECK(ThrownMessage([] { ContractPeriod::FromString("2027-1"); }) == "ContractPeriod.FromString: '2027-1', must be yyyy-MM, yyyy-MM-dd, yyyy-MMwN or yyyy-QN");
        CHECK(ThrownMessage([] { ContractPeriod::FromString("2027-01-1"); }) == "ContractPeriod.FromString: '2027-01-1', must be yyyy-MM, yyyy-MM-dd, yyyy-MMwN or yyyy-QN");
        CHECK(ContractPeriod::FromString("2027-01") < ContractPeriod::FromString("2027-Q1") && ContractPeriod::FromString("2026-12w1") < ContractPeriod::FromString("2026-12-10"));
        CHECK(Tools::Json::SerializeToLine(ContractPeriod::FromString("2027-01")) == "\"2027-01\"" && Tools::Json::Deserialize<ContractPeriod>("\"2026-12w1\"") == ContractPeriod(PeriodType::Week, 2026, 12, 0, 1));
        CHECK(ContractPeriod().IsEmpty());
    }

    // Names, and every name parses back to itself
    {
        Data::FutureSymbology cl("XNYM", "CL", ContractPeriod::FromString("2027-01"));
        CHECK(cl.Symbol() == "Future XNYM CL 2027-01" && cl.ShortSymbol() == "CL Jan27" && cl.Product() == "Future XNYM CL");
        Data::OptionSymbology ew1("XCME", "EW1", ContractPeriod::FromString("2026-12w1"), Data::OptionType::Call, 2100);
        CHECK(ew1.Symbol() == "Option XCME EW1 2026-12w1 C2100" && ew1.ShortSymbol() == "EW1 Dec26w1 C2100");
        CHECK(Data::OptionSymbology::GetStrikeText(Data::OptionType::Put, 95.0625) == "P95.0625" && Data::OptionSymbology::GetStrikeText(Data::OptionType::Put, -5) == "P-5");
        CHECK(Data::OptionSymbology::GetStrikeText(Data::OptionType::Call, 0.1 + 0.2) == "C0.3" && Data::OptionSymbology::GetStrikeText(Data::OptionType::Call, 1.00000000004) == "C1");
        Data::StockSymbology abc("EQUS", "ABC", Tools::Timestamp::FromString("2027-03-15", "%Y-%m-%d"));
        CHECK(abc.Symbol() == "Stock EQUS ABC~2027-03-15" && abc.ShortSymbol() == "ABC" && abc.Root() == "ABC");
        CHECK(Data::ForexSymbology("BINANCE", Data::AssetPair::FromString("BTC-USDT")).Symbol() == "Forex BINANCE BTC-USDT");
        CHECK(Data::PerpetualSymbology("BINANCE", Data::AssetPair::FromString("BTC-USDT")).Symbol() == "Perpetual BINANCE BTC-USDT");
        CHECK(Data::IndexSymbology("XCME", "SPX").Symbol() == "Index XCME SPX");
        CHECK(ThrownMessage([] { Data::AssetPair::FromString("BTC-"); }) == "AssetPair.FromString: 'BTC-', must be <base>-<quote>");

        std::vector<std::unique_ptr<Data::Symbology>> legs;
        legs.push_back(std::make_unique<Data::FutureSymbology>("XCME", "ES", ContractPeriod::FromString("2026-12")));
        legs.push_back(std::make_unique<Data::FutureSymbology>("XCME", "ES", ContractPeriod::FromString("2027-03")));
        Data::SpreadSymbology calendar("XCME", "ES", std::move(legs), { 1, -1 });
        CHECK(calendar.Symbol() == "Spread XCME ES +2026-12 -2027-03" && calendar.ShortSymbol() == "ES +Dec26 -Mar27");
        std::vector<std::unique_ptr<Data::Symbology>> ratioLegs;
        ratioLegs.push_back(std::make_unique<Data::FutureSymbology>("XCBT", "NOB", ContractPeriod::FromString("2026-12")));
        ratioLegs.push_back(std::make_unique<Data::FutureSymbology>("XCBT", "ZB", ContractPeriod::FromString("2026-12")));
        Data::SpreadSymbology ratio("XCBT", "NOB", std::move(ratioLegs), { 1, -2 });
        CHECK(ratio.Symbol() == "Spread XCBT NOB +2026-12 -2 ZB 2026-12");

        for (const char* symbol : { "Future XNYM CL 2027-01", "Future XCBT TLD 2026-12-10", "Option XCME EW1 2026-12w1 C2100", "Option OPRA AAPL 2026-12-18 P95.0625",
                                    "Option XCME LO 2027-Q1 P-5", "Stock EQUS QQQ", "Stock EQUS ABC~2027-03-15", "Index XCME SPX", "Forex BINANCE BTC-USDT",
                                    "Perpetual BINANCE ETH-USDC", "Spread XCME ES +2026-12 -2027-03", "Spread XCBT NOB +2026-12 -2 ZB 2026-12", "Spread XCME ES +22026-07 -2026-09" })
            CHECK(Data::Symbology::FromString(symbol)->Symbol() == symbol);
        CHECK(Data::Symbology::FromString("spread XCME ES +22026-07 -2026-09")->Symbol() == "Spread XCME ES +22026-07 -2026-09");
        CHECK(dynamic_cast<Data::SpreadSymbology&>(*Data::Symbology::FromString("Spread XCME ES +22026-07 -2026-09")).Weights() == std::vector<int32_t>({ 2, -1 }));
        CHECK(ThrownMessage([] { Data::Symbology::FromString("Swap XCME X 1"); }) == "Symbology.FromString: 'Swap XCME X 1', type Swap has no name format");
    }

    // P83's row: the definition @0 holding the row's type, the type's own @64, the state @128, the type's state @200; zeros when new
    {
        Data::InstrumentHeader instrumentHeader;
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(&instrumentHeader);
        CHECK(std::all_of(raw, raw + 256, [](uint8_t byte) { return byte == 0; }));   // C#'s default row: no constructor, all zeros
        instrumentHeader.Definition = Data::InstrumentDefinition{};
        instrumentHeader.State = Data::InstrumentState{};
        CHECK(raw[0] == 50 && instrumentHeader.State.UpperTicksBound == INT32_MAX && instrumentHeader.State.LowerTicksBound == INT32_MIN && !instrumentHeader.State.IsImpliedMatching);
        instrumentHeader.Definition.InstrumentType = Data::InstrumentType::Future;
        instrumentHeader.Definition.Exchange = "XCME";
        instrumentHeader.Definition.Root = "ES";
        instrumentHeader.Definition.ProductGroupRoot = "SNVDA";
        instrumentHeader.Definition.PointValue = 50;
        Data::FutureHeader& future = instrumentHeader.AsFuture();
        future.Future.Contract = ContractPeriod::FromString("2026-12");
        future.IsFrontMonth = true;
        CHECK(instrumentHeader.Symbology()->Symbol() == "Future XCME ES 2026-12" && instrumentHeader.IsFrontMonthOutright());
        CHECK(ThrownMessage([&] { instrumentHeader.AsOption(); }) == "InstrumentHeader.As: the row is a Future, must be a Option");
        CHECK(raw[0] == 51 && raw[8] == 'X' && raw[16] == 'E' && std::memcmp(raw + 24, "SNVDA", 5) == 0 && raw[80] == static_cast<uint8_t>(future.Future.Contract.PeriodType) && raw[200] == 1);
        instrumentHeader.State.SetTickSize(0.25);
        instrumentHeader.State.InstrumentHeaderId = 7;
        CHECK(instrumentHeader.State.InverseTickSize == 4 && instrumentHeader.TickValue() == 12.5 && future.State.InstrumentHeaderId == 7);
        int32_t upperTicksBound;
        std::memcpy(&upperTicksBound, raw + 140, 4);
        double tickSize;
        std::memcpy(&tickSize, raw + 156, 8);
        CHECK(upperTicksBound == INT32_MAX && tickSize == 0.25);
        CHECK(Tools::Json::SerializeToLine(instrumentHeader.Definition).starts_with(R"({"InstrumentType":"Future","Currency":"USD")"));
        Data::InstrumentDefinition parsed = Tools::Json::Deserialize<Data::InstrumentDefinition>(R"({"InstrumentType":"Option","Root":"EW1","ProductGroupRoot":"SNVDA"})");
        CHECK(parsed.InstrumentType == Data::InstrumentType::Option && parsed.Header.Type == Data::InstrumentType::Option && parsed.ProductGroupRoot == "SNVDA");
    }

    // P83's tick bands: one row per rule, from its .tickrule file
    {
        Data::TickRule tickRule = Tools::Json::Deserialize<Data::TickRule>(R"({ "TickRuleType": "Rule17", "TickBands": [ { "FromTicks": -2147483648, "StepTicks": 2 }, { "FromTicks": -100, "StepTicks": 1 }, { "FromTicks": 101, "StepTicks": 2 } ] })");
        CHECK(tickRule.TickRuleType == Data::TickRuleType::Rule17 && tickRule.TickBands.size() == 3 && Data::TickRule::s_capacity == 256);
        Data::TickBands tickBands = Data::TickBands::FromBands(tickRule.TickBands);
        int32_t fromTicks;
        std::memcpy(&fromTicks, reinterpret_cast<const uint8_t*>(&tickBands) + 8, 4);
        CHECK(fromTicks == -100);
        CHECK(tickBands.GetStepTicks(-101) == 2 && tickBands.GetStepTicks(-100) == 1 && tickBands.GetStepTicks(100) == 1 && tickBands.GetStepTicks(101) == 2);
        CHECK(Data::TickBands{}.GetStepTicks(5) == 1 && Data::TickBands{}.IsEmpty());
        CHECK(ThrownMessage([] { Data::TickBands::FromBands(std::vector<Data::TickBand>{ { 5, 1 }, { 5, 2 } }); }) == "TickBands.FromBands: band 1 from 5 step 2, must start above the band before it with a step of 1 or more ticks; correct the rule's .tickrule file");
        CHECK(ThrownMessage([] { Data::TickBands::FromBands(std::vector<Data::TickBand>(9, Data::TickBand{ 1, 1 })); }) == "TickBands.FromBands: 9 bands, must be 8 or fewer; widen TickBands");
    }

    // The decimal inverse: exact where the inverse is exact in decimal
    {
        for (double tickSize : { 0.25, 0.01, 0.015625, 0.0001, 0.5, 5.0, 0.03125, 0.0025, 12.5, 0.0078125 })
            CHECK(Data::InverseAsDecimal(tickSize) == 1.0 / tickSize);
        CHECK(Data::InverseAsDecimal(0.000005) == 200000 && 1.0 / 0.000005 != 200000);   // why the decimal: 1.0 / x misses the grid here
        CHECK(Data::InverseAsDecimal(-0.25) == -4);
        CHECK(ThrownMessage([] { Data::InverseAsDecimal(0); }) == "Attempted to divide by zero.");
    }

    // The decimal inverse bit for bit as C# computes it, the bits from C#'s (double)(1.0m / (decimal)tickSize). Each size here
    // once came out one ULP off: .NET's 15 digits, its division and its decimal to double are not all correctly rounded
    {
        const std::pair<double, uint64_t> expected[] = {
            { 27, 0x3fa2f684bda12f68 }, { 0.082, 0x402863e7063e7064 }, { 0.599, 0x3ffab6103d8ae5ee }, { 2.99, 0x3fd5679941ed29f3 },
            { 8.4, 0x3fbe79e79e79e79e }, { -8.4, 0xbfbe79e79e79e79e }, { 4.51e-09, 0x41aa6ea5a40b5a41 }, { 4.61e-09, 0x41a9dbdd7764830d },
            { 9.21e-09, 0x4199e30d8407c869 }, { 3.51e-08, 0x417b2b92c7d7281d }, { 9.92e-08, 0x41633a30a5294a52 }, { 1.57e-07, 0x41584c24b01a16d5 },
            { 8.04e-06, 0x40fe5da1c051832f }, { 3.61e-05, 0x40db0d352f8330ef }, { 3.79e-05, 0x40d9c44e5a830a23 }, { 4.81e-05, 0x40d44d81549faad9 },
            { 0.000297, 0x40aa4e01b951e2b2 }, { 0.000988, 0x408fa12a7e720213 }, { 0.000999, 0x408f48020cd01480 }, { 0.00247, 0x40794dbb985b34db },
            { 0.00634, 0x4063b751908e21ea }, { 0.00804, 0x405f1832f1fd73e7 }, { 0.0747, 0x402ac6153f6677f2 }, { 6.41, 0x3fc3f80331ec07fc },
            { 8.29, 0x3fbee16da0452c28 }, { 9.27, 0x3fbb9dafe9e84011 }, { 268, 0x3f6e9131abf0b767 }, { 294, 0x3f6bdd2b899406f7 },
            { 353, 0x3f6734f0c541fe8c }, { 372, 0x3f66058160581605 }, { 387, 0x3f652aff56a8054a }, { 3770, 0x3f3162309e9ffba7 },
            { 7640, 0x3f2127f0fd0d2294 }, { 8210, 0x3f1fee0a1a513254 }, { 9390, 0x3f1bead80849b822 }, { 9800, 0x3f1abfd7e03c2fa5 },
            { 52600, 0x3ef3ef55ee2ae822 }, { 63200, 0x3ef097657e1ed980 }, { 66600, 0x3eef7d1ff3352b05 }, { 235000, 0x3ed1d91d3895f744 },
            { 408000, 0x3ec48f70b8667af5 }, { 447000, 0x3ec2c436c73ce510 },
            { 1.0 / 3, 0x4008000000000007 }, { 0.1 + 0.2, 0x400aaaaaaaaaaaab }, { 6e-29, 0x45c027e72f1f1281 }, { 0x1p96 - 0x1p43, 0 },   // not short decimals
        };
        for (auto [tickSize, bits] : expected)
            CHECK(std::bit_cast<uint64_t>(Data::InverseAsDecimal(tickSize)) == bits);
        for (double tickSize : { 1e-300, 5e-324, 4e-29, -0.0 })   // (decimal) makes these 0
            CHECK(ThrownMessage([tickSize] { Data::InverseAsDecimal(tickSize); }) == "Attempted to divide by zero.");
        for (double tickSize : { 0x1p96, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN() })
            CHECK(ThrownMessage([tickSize] { Data::InverseAsDecimal(tickSize); }) == "Value was either too large or too small for a Decimal.");
    }

    // A fee per contract or in basis points of one contract's dollar value (P63's 6E example)
    {
        Data::Fee perContract{ .Rate = 1.38, .FeeType = Data::FeeType::PerContract };
        Data::Fee basisPoints{ .Rate = 0.2, .FeeType = Data::FeeType::BasisPoints };
        CHECK(perContract.GetCost(123456) == 1.38);
        CHECK(std::fabs(3 * basisPoints.GetCost(1.0850 * 125000) - 8.1375) < 1e-9 && basisPoints.GetCost(-100) == basisPoints.GetCost(100));
        Data::Fees fees = Tools::Json::Deserialize<Data::Fees>(R"({ "Exchange": "XCME", "Root": "6E", "ClearingFee": { "Rate": 0.1 }, "ExchangeMakerFee": { "Rate": 0.2, "FeeType": "BasisPoints" }, "ExchangeTakerFee": { "Rate": 0.3, "FeeType": "PerContract" } })");
        CHECK(fees.Exchange == "XCME" && fees.Root == "6E" && fees.ClearingFee.FeeType == Data::FeeType::PerContract && fees.ExchangeMakerFee.FeeType == Data::FeeType::BasisPoints && fees.ExchangeTakerFee.Rate == 0.3);
    }

    // Trade's aggressor: the same byte, signed by GetSign, and only a buy or a sell takes displayed levels
    {
        CHECK(Data::AggressorSides::GetSign(Data::AggressorSide::Buy) == 1 && Data::AggressorSides::GetSign(Data::AggressorSide::Sell) == -1 && Data::AggressorSides::GetSign(Data::AggressorSide::Auction) == 0);
        Data::MarketByPrice64 book;
        int32_t delta;
        book.Asks.TrySetQuantity(100, 5, delta);
        std::vector<uint8_t> bytes(static_cast<size_t>(Data::Trade::SizeOf(1)));
        Data::Trade& trade = *reinterpret_cast<Data::Trade*>(bytes.data());
        trade = Data::Trade(3, Tools::Timestamp(1), Tools::Timestamp(2), Tools::Timestamp(3), Data::AggressorSide::Hidden, 1);
        trade.LevelsAsSpan(std::span<uint8_t>(bytes))[0] = Data::Level(100, 2);
        std::vector<uint8_t> deltaBytes(static_cast<size_t>(trade.SizeOfDelta()));
        CHECK(!book.OnTrade(trade, bytes, deltaBytes));
        trade.AggressorSide = Data::AggressorSide::Auction;
        CHECK(!book.OnTrade(trade, bytes, deltaBytes));
        trade.AggressorSide = Data::AggressorSide::Buy;
        CHECK(book.OnTrade(trade, bytes, deltaBytes));
        CHECK(bytes[32] == 1 && sizeof(Data::TickHeader) == 32 && offsetof(Data::TickHeader, Venue) == 1);
    }
}

// Generic ticks, the trading status and its rules (C# report 2026-10-12 P68-P80)
static void GenericTickTests()
{
    using Data::TradingStatus;

    // Layouts: every record 64 bytes, a statistic's header 48; HFT's own types at 100-103 (2026-12-13, were 200-203)
    {
        CHECK(sizeof(Data::Tick) == 64 && sizeof(Data::TradingStatusUpdate) == 64 && sizeof(Data::PriceLimitUpdate) == 64 && sizeof(Data::SettlementUpdate) == 64);
        CHECK(sizeof(Data::StatisticHeader) == 48 && offsetof(Data::TradingStatusUpdate, TradingStatusReason) == 38 && offsetof(Data::PriceLimitUpdate, Side) == 52);
        CHECK(static_cast<int>(Data::GenericTickType::ImpliedMatchingStatus) == 100 && static_cast<int>(Data::GenericTickType::ShortSaleStatus) == 101);
        CHECK(static_cast<int>(Data::GenericTickType::TradingSessionChange) == 102 && static_cast<int>(Data::GenericTickType::TickSize) == 103);
        CHECK(static_cast<int>(Data::TickType::GenericTick) == 20 && static_cast<int>(TradingStatus::PreOpen) == 3 && static_cast<int>(TradingStatus::NotAvailableForTrading) == 15);
    }

    // A status tick: the header names it, the record reads it, the JSON names both
    {
        Data::TradingStatusUpdate tradingStatusUpdate;
        tradingStatusUpdate.TickHeader = Data::TickHeader::NewGenericTick(Data::GenericTickType::TradingStatus, 7, Tools::Timestamp(1), Tools::Timestamp(2), Tools::Timestamp(3));
        tradingStatusUpdate.TradingStatus = TradingStatus::PreOpen;
        tradingStatusUpdate.TradingStatusReason = Data::TradingStatusReason::MarketWideHaltLevel1;
        const Data::Tick& tick = *reinterpret_cast<const Data::Tick*>(&tradingStatusUpdate);
        CHECK(tick.TickHeader.TickType == Data::TickType::GenericTick && tick.TickHeader.InstrumentId == 7 && tick.As<Data::TradingStatusUpdate>().TradingStatus == TradingStatus::PreOpen);
        std::string json = Tools::Json::SerializeToLine(tradingStatusUpdate);
        CHECK(json.find("\"GenericTickType\":\"TradingStatus\"") != std::string::npos && json.find("\"TradingStatus\":\"PreOpen\"") != std::string::npos);
        CHECK(json.find("\"TradingStatusReason\":\"MarketWideHaltLevel1\"") != std::string::npos);
        Data::TradingStatusUpdate readBack = Tools::Json::Deserialize<Data::TradingStatusUpdate>(json);
        CHECK(std::memcmp(&readBack, &tradingStatusUpdate, sizeof(readBack)) == 0 && readBack.IsSameStatus(tradingStatusUpdate));

        Data::ImpliedMatchingStatusUpdate impliedMatchingStatusUpdate;
        impliedMatchingStatusUpdate.TickHeader = Data::TickHeader::NewGenericTick(Data::GenericTickType::ImpliedMatchingStatus, 7, Tools::Timestamp(1), Tools::Timestamp(2), Tools::Timestamp(3));
        CHECK(Tools::Json::SerializeToLine(impliedMatchingStatusUpdate).find("\"GenericTickType\":\"ImpliedMatchingStatus\"") != std::string::npos);
    }

    // A statistic's flags in JSON as C#'s [Flags] enum writes them: "None", a name, or the names joined by ", ", lowest bit first
    {
        Data::SettlementUpdate settlementUpdate;
        settlementUpdate.StatisticHeader.TickHeader = Data::TickHeader::NewGenericTick(Data::GenericTickType::Settlement, 7, Tools::Timestamp(1), Tools::Timestamp(2), Tools::Timestamp(3));
        settlementUpdate.Price = 101.25;
        CHECK(Tools::Json::SerializeToLine(settlementUpdate).find("\"StatisticFlags\":\"None\"") != std::string::npos);
        settlementUpdate.StatisticHeader.StatisticFlags = static_cast<Data::StatisticFlags>(static_cast<uint8_t>(Data::StatisticFlags::Final) | static_cast<uint8_t>(Data::StatisticFlags::Actual));
        std::string json = Tools::Json::SerializeToLine(settlementUpdate);
        CHECK(json.find("\"StatisticFlags\":\"Final, Actual\"") != std::string::npos);
        Data::SettlementUpdate readBack = Tools::Json::Deserialize<Data::SettlementUpdate>(json);
        CHECK(std::memcmp(&readBack, &settlementUpdate, sizeof(readBack)) == 0);
    }

    // CME's rules (Venue Own), every status: S a new order, M a change, C a cancel; no other venue's row allows anything yet
    {
        const char* expected[] = { "---", "SMC", "---", "SMC", "--C", "S--", "---", "---", "---", "SMC", "SMC", "---", "SMC", "---", "---", "---" };
        const Data::TradingRules& cme = Data::TradingRules::s_tradingRulesByVenue[static_cast<uint8_t>(Data::Venue::Own)];
        for (int status = 0; status < 16; status++)
        {
            TradingStatus tradingStatus = static_cast<TradingStatus>(status);
            std::string actual = std::string(cme.CanSendOrder(tradingStatus) ? "S" : "-") + (cme.CanModifyOrder(tradingStatus) ? "M" : "-") + (cme.CanCancelOrder(tradingStatus) ? "C" : "-");
            CHECK(actual == expected[status]);
            for (int venue = 1; venue < 256; venue++)
            {
                const Data::TradingRules& other = Data::TradingRules::s_tradingRulesByVenue[static_cast<size_t>(venue)];
                if (other.CanSendOrder(tradingStatus) || other.CanModifyOrder(tradingStatus) || other.CanCancelOrder(tradingStatus))
                    CHECK(venue == 0);
            }
        }
        CHECK(cme.CanSendOrder(static_cast<TradingStatus>(65)) == cme.CanSendOrder(TradingStatus::Open));   // C#'s shift: the count & 63
        for (int status = 0; status < 16; status++)
        {
            TradingStatus tradingStatus = static_cast<TradingStatus>(status);
            bool isClosed = tradingStatus == TradingStatus::Closed || tradingStatus == TradingStatus::PostClose || tradingStatus == TradingStatus::NotAvailableForTrading;
            bool isAuction = tradingStatus == TradingStatus::PreOpen || tradingStatus == TradingStatus::AuctionNoCancel || tradingStatus == TradingStatus::Quoting
                || tradingStatus == TradingStatus::PreCross || tradingStatus == TradingStatus::Cross || tradingStatus == TradingStatus::Rotation || tradingStatus == TradingStatus::NewPriceIndication;
            CHECK(Data::TradingStatuses::IsClosed(tradingStatus) == isClosed && Data::TradingStatuses::IsAuction(tradingStatus) == isAuction);
        }
    }

    // AggressorSide: the sign counts who started a trade in this book; only a buy or a sell, here or through a leg, took displayed lots
    {
        using Data::AggressorSide;
        using Data::AggressorSides;
        struct Row { AggressorSide Side; int Sign; bool IsTaken; Data::Side TakenSide; bool IsSeller; };
        const Row rows[] = {
            { AggressorSide::Hidden, 0, false, Data::Side::Buy, false }, { AggressorSide::Buy, 1, true, Data::Side::Sell, false },
            { AggressorSide::Sell, -1, true, Data::Side::Buy, true }, { AggressorSide::Auction, 0, false, Data::Side::Buy, false },
            { AggressorSide::ImpliedBuy, 1, false, Data::Side::Buy, false }, { AggressorSide::ImpliedSell, -1, false, Data::Side::Buy, true },
            { AggressorSide::LegBuy, 0, true, Data::Side::Sell, false }, { AggressorSide::LegSell, 0, true, Data::Side::Buy, true },
        };
        for (const Row& row : rows)
        {
            Data::Side takenSide = Data::Side::Buy;
            bool isTaken = AggressorSides::TryGetTakenSide(row.Side, takenSide);
            CHECK(AggressorSides::GetSign(row.Side) == row.Sign && isTaken == row.IsTaken && AggressorSides::IsSeller(row.Side) == row.IsSeller);
            CHECK(!isTaken || takenSide == row.TakenSide);
        }
        CHECK(Data::Order::NewTrade(AggressorSide::LegSell, 100, 3).AggressorSide() == AggressorSide::LegSell);

        // A leg's trade moves the book, an implied one does not
        Data::MarketByPrice64 book;
        int32_t delta;
        book.Asks.TrySetQuantity(100, 5, delta);
        std::vector<uint8_t> bytes(static_cast<size_t>(Data::Trade::SizeOf(1)));
        Data::Trade& trade = *reinterpret_cast<Data::Trade*>(bytes.data());
        trade = Data::Trade(3, Tools::Timestamp(1), Tools::Timestamp(2), Tools::Timestamp(3), AggressorSide::ImpliedBuy, 1);
        trade.LevelsAsSpan(std::span<uint8_t>(bytes))[0] = Data::Level(100, 2);
        std::vector<uint8_t> deltaBytes(static_cast<size_t>(trade.SizeOfDelta()));
        CHECK(!book.OnTrade(trade, bytes, deltaBytes) && book.Asks.GetQuantity(100) == 5);
        trade.AggressorSide = AggressorSide::LegBuy;
        CHECK(book.OnTrade(trade, bytes, deltaBytes) && book.Asks.GetQuantity(100) == 3);
    }

    // A book message older than the book is refused and counted
    {
        Data::MarketByPrice64 book;
        std::vector<uint8_t> bytes(sizeof(Data::MarketByPrice));
        Data::MarketByPrice& marketByPrice = *reinterpret_cast<Data::MarketByPrice*>(bytes.data());
        marketByPrice.TickHeader.TickType = Data::TickType::MarketByPriceSnapshot;
        marketByPrice.TickHeader.ExchangeTimestamp = Tools::Timestamp(2000);
        CHECK(book.TrySet(bytes) && book.RefusedTickCount == 0);
        marketByPrice.TickHeader.ExchangeTimestamp = Tools::Timestamp(1000);
        CHECK(!book.TrySet(bytes) && book.RefusedTickCount == 1 && book.ExchangeTimestamp == Tools::Timestamp(2000));
    }

    // An instrument's band starts unbounded; implied matching starts off
    {
        Data::InstrumentState instrumentState;
        CHECK(instrumentState.UpperTicksBound == INT32_MAX && instrumentState.LowerTicksBound == INT32_MIN && !instrumentState.IsImpliedMatching);
        CHECK(128 + offsetof(Data::InstrumentState, IsImpliedMatching) == 139 && 128 + offsetof(Data::InstrumentState, UpperTicksBound) == 140 && 128 + offsetof(Data::InstrumentState, LowerTicksBound) == 144);
        CHECK(128 + offsetof(Data::InstrumentState, TradingStatusTimestamp) == 148 && 128 + offsetof(Data::InstrumentState, TickSize) == 156 && 128 + offsetof(Data::InstrumentState, ExchangeMakerFee) == 172 && 128 + offsetof(Data::InstrumentState, ClearingFee) == 190);
    }

    // P67-P80's smaller pieces: the calendar's currencies, and a moment's month
    {
        CHECK(Data::Currencies::FromString("CNY") == Data::Currency::CNY && Data::Currencies::FromString("All") == Data::Currency::All && static_cast<int>(Data::Currency::All) == 255);
        CHECK(Data::Currencies::FromString("INR") == Data::Currency::INR && static_cast<int>(Data::Currency::INR) == 19 && static_cast<int>(Data::Currency::TRY) == 26 && Data::Currencies::FromString("TRY") == Data::Currency::TRY);
        CHECK(Data::ContractPeriod::FromTimestamp(Tools::Timestamp::FromString("2026-12-09", "%Y-%m-%d")) == Data::ContractPeriod(Data::PeriodType::Month, 2026, 12));
        CHECK(Data::ContractPeriod::FromTimestamp(Tools::Timestamp::FromString("2026-12-09", "%Y-%m-%d")).ToString() == "2026-12");
    }
}

template <typename T>
static bool IsAllZero(const T& value)
{
    static const unsigned char zeros[sizeof(T)] = {};
    return std::memcmp(&value, zeros, sizeof(T)) == 0;
}

// The C# alignment of 2026-12-15: enums read as C#'s JsonStringEnumConverter (names in any case, numbers, "A, B" flags) and written as
// C#'s ToString; keys in any case; new T() all zeros for the headers C# gives no constructor; malformed values throw catchable exceptions.
static void CSharpAlignmentTests()
{
    // B3: enum names in any case, or numbers; written canonically
    CHECK(Tools::Json::Deserialize<Data::Side>("\"buy\"") == Data::Side::Buy);
    CHECK(Tools::Json::Deserialize<Data::Side>("\" Sell \"") == Data::Side::Sell);
    CHECK(Tools::Json::Deserialize<Data::Side>("1") == Data::Side::Buy);
    CHECK(Tools::Json::SerializeToLine(Data::Side::Sell) == "\"Sell\"");
    CHECK(!ThrownMessage([] { Tools::Json::Deserialize<Data::Side>("\"Long\""); }).empty());

    // B3: a tick rule file with lowercase keys and value
    {
        Data::TickRule rule = Tools::Json::Deserialize<Data::TickRule>("{\"tickruletype\":\"rule17\",\"tickbands\":[{\"fromticks\":-2147483648,\"stepticks\":1},{\"FROMTICKS\":101,\"StepTicks\":5}]}");
        CHECK(rule.TickRuleType == Data::TickRuleType::Rule17);
        CHECK(rule.TickBands.size() == 2 && rule.TickBands[0].FromTicks == INT32_MIN && rule.TickBands[1].FromTicks == 101 && rule.TickBands[1].StepTicks == 5);
        CHECK(Tools::Json::SerializeToLine(rule).rfind("{\"TickRuleType\":\"Rule17\",\"TickBands\":[{\"FromTicks\":", 0) == 0);
    }

    // B12: [Flags] read and written as C#: "Final, Actual"; an unnamed bit as the number
    CHECK(Tools::Json::Deserialize<Data::StatisticFlags>("\"Final, Actual\"") == static_cast<Data::StatisticFlags>(3));
    CHECK(Tools::Json::Deserialize<Data::StatisticFlags>("\"actual,final\"") == static_cast<Data::StatisticFlags>(3));
    CHECK(Tools::Json::Deserialize<Data::StatisticFlags>("3") == static_cast<Data::StatisticFlags>(3));
    CHECK(Tools::Json::SerializeToLine(static_cast<Data::StatisticFlags>(3)) == "\"Final, Actual\"");
    CHECK(Tools::Json::SerializeToLine(static_cast<Data::StatisticFlags>(16)) == "16");
    CHECK(Tools::Json::SerializeToLine(static_cast<Data::StatisticFlags>(17)) == "17");
    CHECK(Tools::EnumName(static_cast<Data::StatisticFlags>(0)) == "None");

    // B12: Frequency by C#'s names
    CHECK(Tools::Json::SerializeToLine(Data::Frequency::Second) == "\"Second\"" && Tools::Json::SerializeToLine(Data::Frequency::Minute) == "\"Minute\"");
    CHECK(Tools::Json::Deserialize<Data::Frequency>("\"minute\"") == Data::Frequency::Minute);

    // B1: TickType is C#'s byte
    static_assert(sizeof(Data::TickType) == 1 && std::is_same_v<std::underlying_type_t<Data::TickType>, uint8_t>);

    // B2: C#'s new T() is all zeros for the headers with no constructor
    CHECK(IsAllZero(Data::FutureHeader()));
    CHECK(IsAllZero(Data::OptionHeader()));
    CHECK(IsAllZero(Data::StockHeader()));
    CHECK(IsAllZero(Data::PerpetualHeader()));
    CHECK(IsAllZero(Data::LeggedHeader()));
    CHECK(IsAllZero(Data::LegHeader()));
    CHECK(IsAllZero(Data::InstrumentLeg()));

    // A10: a malformed contract period is an exception the caller catches, reading or writing
    CHECK(!ThrownMessage([] { Tools::Json::Deserialize<Data::ContractPeriod>("\"garbage\""); }).empty());
    CHECK(Tools::Json::Deserialize<Data::ContractPeriod>("\"2027-01\"").ToString() == "2027-01");
    {
        Data::ContractPeriod invalid;
        invalid.PeriodType = static_cast<Data::PeriodType>(9);
        invalid.Month = 1;
        CHECK(ThrownMessage([&] { Tools::Json::SerializeToLine(invalid); }).rfind("Serialization failed: ", 0) == 0);
    }
}

template <typename T>
concept HasToString = requires(const T& value) { value.ToString(); };

// The Data fixes of 2026-12-16: texts, throws and defaults as C# e2f1753's (strings from a C# probe of the same calls)
static void CSharpDataFixTests()
{
    // 1. MarketByPrice64::OnTrade: a level past the delta buffer throws as C#'s span write does
    {
        Data::MarketByPrice64 book;
        int32_t delta;
        book.TrySetBidQuantity(100, 5, delta);
        book.TrySetBidQuantity(99, 5, delta);
        std::vector<uint8_t> bytes(static_cast<size_t>(Data::Trade::SizeOf(2)));
        Data::Trade& trade = *reinterpret_cast<Data::Trade*>(bytes.data());
        trade = Data::Trade(1, Tools::Timestamp(10), Tools::Timestamp(10), Tools::Timestamp(10), Data::AggressorSide::Sell, 2);
        trade.LevelsAsSpan(std::span<uint8_t>(bytes))[0] = Data::Level(100, 1);
        trade.LevelsAsSpan(std::span<uint8_t>(bytes))[1] = Data::Level(99, 1);
        std::vector<uint8_t> deltaBytes(static_cast<size_t>(Data::MarketByPrice::SizeOf(1, 0)));
        CHECK(ThrownMessage([&] { book.OnTrade(trade, bytes, deltaBytes); }) == "Index was outside the bounds of the array.");
        CHECK(book.Bids.GetQuantity(100) == 5 && book.Bids.GetQuantity(99) == 5);   // unchanged: the throw comes before the book moves
    }

    // 2. MarketByPrice::SnapshotAsUpdate: C#'s text; dst is taken by value, as C#'s: the caller slices by the update's SizeOf
    {
        std::vector<uint8_t> past(static_cast<size_t>(Data::MarketByPrice::SizeOf(1, 1)));
        std::vector<uint8_t> future(static_cast<size_t>(Data::MarketByPrice::SizeOf(2, 1)));
        *reinterpret_cast<Data::MarketByPrice*>(past.data()) = Data::MarketByPrice(Data::TickType::MarketByPriceSnapshot, 1, Tools::Timestamp{}, Tools::Timestamp{}, Tools::Timestamp{}, 1, 1);
        *reinterpret_cast<Data::MarketByPrice*>(future.data()) = Data::MarketByPrice(Data::TickType::MarketByPriceSnapshot, 1, Tools::Timestamp{}, Tools::Timestamp{}, Tools::Timestamp{}, 2, 1);
        std::vector<uint8_t> dstBytes(static_cast<size_t>(Data::MarketByPrice::SizeOf(2, 1)));
        std::span<uint8_t> dst(dstBytes);
        CHECK(ThrownMessage([&] { Data::MarketByPrice::SnapshotAsUpdate(past, future, dst); }) == "Destination span too small: 64 < 80");
        std::vector<uint8_t> bigBytes(static_cast<size_t>(Data::MarketByPrice::SizeOf(3, 2)));
        std::span<uint8_t> big(bigBytes);
        const Data::MarketByPrice& update = Data::MarketByPrice::SnapshotAsUpdate(past, future, big);
        CHECK(big.size() == bigBytes.size());
        CHECK(&update == reinterpret_cast<Data::MarketByPrice*>(bigBytes.data()) && update.TickHeader.TickType == Data::TickType::MarketByPriceUpdate);
    }

    // 3. ToString texts
    {
        Data::MarketByPrice64 book;
        book.ExchangeTimestamp = Tools::Timestamp(2026, 12, 16, 9, 30, 0, 1, 2, 3);
        book.SendingTimestamp = Tools::Timestamp(2026, 12, 16, 9, 30, 1);
        book.NicTimestamp = Tools::Timestamp(2026, 12, 16, 9, 30, 2);
        CHECK(book.ToString() == "MarketByPrice64 2026-12-16 09:30:00.001_002_003 2026-12-16 09:30:02.000_000_000 BidsCount: 0 AsksCount: 0\n-\n");
        int32_t delta;
        book.TrySetBidQuantity(100, 5, delta);
        book.TrySetBidQuantity(99, 6, delta);
        book.TrySetAskQuantity(101, 7, delta);
        book.TrySetAskQuantity(103, 8, delta);
        CHECK(book.ToString() == "MarketByPrice64 2026-12-16 09:30:00.001_002_003 2026-12-16 09:30:02.000_000_000 BidsCount: 2 AsksCount: 2\n103 8 \n101 7 \n-\n100 5\n99 6");
        Data::MarketByPrice64 onlyAsks;
        onlyAsks.TrySetAskQuantity(101, 7, delta);
        CHECK(onlyAsks.ToString() == "MarketByPrice64 1970-01-01 00:00:00.000_000_000 1970-01-01 00:00:00.000_000_000 BidsCount: 0 AsksCount: 1\n101 7 \n-\n");
        Data::MarketByPrice64 onlyBids;
        onlyBids.TrySetBidQuantity(100, 5, delta);
        CHECK(onlyBids.ToString() == "MarketByPrice64 1970-01-01 00:00:00.000_000_000 1970-01-01 00:00:00.000_000_000 BidsCount: 1 AsksCount: 0\n-\n100 5");

        CHECK(Data::Level(100, -3).ToString() == "{\n  \"Ticks\": 100,\n  \"Quantity\": -3\n}");
        std::vector<Data::Level> levels{ Data::Level(1, 2), Data::Level(-3, 4) };
        CHECK(Data::MarketByPrice::ToString(levels) == "[(1, 2), (-3, 4)]");
        CHECK(Data::MarketByPrice::ToString(std::span<const Data::Level>()) == "[]");

        std::vector<uint8_t> mbpBytes(static_cast<size_t>(Data::MarketByPrice::SizeOf(2, 1)));
        Data::MarketByPrice& mbp = *reinterpret_cast<Data::MarketByPrice*>(mbpBytes.data());
        mbp = Data::MarketByPrice(Data::TickType::MarketByPriceUpdate, 7, Tools::Timestamp(2026, 12, 16, 9, 30, 0, 1, 2, 3), Tools::Timestamp(2026, 12, 16, 9, 30, 1), Tools::Timestamp(2026, 12, 16, 9, 30, 2), 2, 1);
        mbp.BidsAsSpan(std::span<uint8_t>(mbpBytes))[0] = Data::Level(100, 5);
        mbp.BidsAsSpan(std::span<uint8_t>(mbpBytes))[1] = Data::Level(99, 6);
        mbp.AsksAsSpan(std::span<uint8_t>(mbpBytes))[0] = Data::Level(101, 7);
        CHECK(mbp.ToString() == R"({
  "Header": {
    "TickType": "MarketByPriceUpdate",
    "Venue": "Own",
    "GenericTickType": "TradingStatus",
    "InstrumentId": 7,
    "ExchangeTimestamp": "2026-12-16 09:30:00.001_002_003",
    "SendingTimestamp": "2026-12-16 09:30:01.000_000_000",
    "NicTimestamp": "2026-12-16 09:30:02.000_000_000"
  },
  "BidsCount": 2,
  "AsksCount": 1,
  "Bids": [
    {
      "Ticks": 100,
      "Quantity": 5
    },
    {
      "Ticks": 99,
      "Quantity": 6
    }
  ],
  "Asks": [
    {
      "Ticks": 101,
      "Quantity": 7
    }
  ]
})");
        CHECK(mbp.BidsAsString() == "[(100, 5), (99, 6)]");
        std::vector<uint8_t> emptyBytes(static_cast<size_t>(Data::MarketByPrice::SizeOf(0, 0)));
        Data::MarketByPrice& empty = *reinterpret_cast<Data::MarketByPrice*>(emptyBytes.data());
        empty = Data::MarketByPrice(Data::TickType::MarketByPriceSnapshot, 0, Tools::Timestamp{}, Tools::Timestamp{}, Tools::Timestamp{}, 0, 0);
        CHECK(empty.ToString() == R"({
  "Header": {
    "TickType": "MarketByPriceSnapshot",
    "Venue": "Own",
    "GenericTickType": "TradingStatus",
    "InstrumentId": 0,
    "ExchangeTimestamp": "1970-01-01 00:00:00.000_000_000",
    "SendingTimestamp": "1970-01-01 00:00:00.000_000_000",
    "NicTimestamp": "1970-01-01 00:00:00.000_000_000"
  },
  "BidsCount": 0,
  "AsksCount": 0,
  "Bids": [],
  "Asks": []
})");

        Data::Quote quote(Data::Level(100, 1), Data::Level(102, 3), 0.5);
        CHECK(Tools::Json::Serialize(quote) == R"({
  "MicroPrice": 50.25,
  "MidPrice": 50.5,
  "ClampedMicroPrice": 50.375,
  "BidPrice": 50,
  "AskPrice": 51,
  "TickSize": 0.5,
  "Bid": {
    "Ticks": 100,
    "Quantity": 1
  },
  "Ask": {
    "Ticks": 102,
    "Quantity": 3
  }
})");
        Data::Quote quote2(Data::Level(100, 3), Data::Level(101, 1), 0.25);
        CHECK(quote2.ClampedMicroPrice() == 25.1875 && quote2.MidPrice() == 25.125);

        // C# prints these types' names: no ToString of their own here
        static_assert(!HasToString<Data::Quote>);
        static_assert(!HasToString<Data::Order>);
        static_assert(!HasToString<Data::MarketByOrder>);
        static_assert(!HasToString<Data::InstrumentState>);
    }

    // 4. Exception texts as .NET's
    {
        Data::SideByPrice64 side(Data::Side::Buy);
        CHECK(ThrownMessage([&] { side[0]; }) == "Index was outside the bounds of the array.");
        CHECK(ThrownMessage([] { Data::FutureSymbology(" ", "ES", Data::ContractPeriod::FromString("2026-12")); }) == "exchange is required (Parameter 'exchange')");
        CHECK(ThrownMessage([] { Data::FutureSymbology("XCME", "", Data::ContractPeriod::FromString("2026-12")); }) == "root is required (Parameter 'root')");
        CHECK(ThrownMessage([] { Data::Symbology::FromString(" "); }) == "symbol is required (Parameter 'symbol')");
        CHECK(ThrownMessage([] { Data::Currencies::FromString("XYZ"); }) == "Currencies.FromString: 'XYZ' is not a known currency; add it to the Currency enum and give it an .exchangerate file (Parameter 'currency')");
    }

    // 5. MarketByPrice64::IsCrossed
    {
        Data::MarketByPrice64 book;
        int32_t delta;
        CHECK(!book.IsCrossed());
        book.TrySetBidQuantity(100, 5, delta);
        CHECK(!book.IsCrossed());
        book.TrySetAskQuantity(101, 5, delta);
        CHECK(!book.IsCrossed());
        book.TrySetBidQuantity(101, 1, delta);
        CHECK(book.IsCrossed());
        book.TrySetAskQuantity(101, 0, delta);
        CHECK(!book.IsCrossed());
        book.TrySetAskQuantity(99, 2, delta);
        CHECK(book.IsCrossed());
    }

    // 7. Point() and Pair() are zeros, as C#'s new Point() and new Pair()
    {
        alignas(Data::Point) unsigned char pointBytes[sizeof(Data::Point)];
        std::memset(pointBytes, 0xFF, sizeof(pointBytes));
        Data::Point* point = new (pointBytes) Data::Point;
        CHECK(point->Timestamp.NanosSinceEpoch == 0 && point->Value == 0);
        CHECK(point->ToString() == "{\n  \"Timestamp\": \"1970-01-01 00:00:00.000_000_000\",\n  \"Value\": 0\n}");
        alignas(Data::Pair) unsigned char pairBytes[sizeof(Data::Pair)];
        std::memset(pairBytes, 0xFF, sizeof(pairBytes));
        Data::Pair* pair = new (pairBytes) Data::Pair;
        CHECK(pair->Timestamp.NanosSinceEpoch == 0 && pair->First == 0 && pair->Second == 0);
        CHECK(pair->ToString() == "{\n  \"Timestamp\": \"1970-01-01 00:00:00.000_000_000\",\n  \"First\": 0,\n  \"Second\": 0\n}");
    }
}

// The C# audit of 2026-12-16 (HFT_csharp cpp_alignment_audit_2026-12-16.md), its Data items as C# has them.
static void CSharpAuditDataTests()
{
    // GEN-1: eight named records, so a type name is C#'s
    CHECK(Tools::GetTypeName<Data::OpeningPriceUpdate>() == "OpeningPriceUpdate");
    CHECK(Tools::GetTypeName<Data::SettlementUpdate>() == "SettlementUpdate");
    CHECK(Tools::GetTypeName<Data::OpenInterestUpdate>() == "OpenInterestUpdate");
    static_assert(!std::is_same_v<Data::OpeningPriceUpdate, Data::ClosePriceUpdate>);
    static_assert(sizeof(Data::ClosePriceUpdate) == 64 && offsetof(Data::ClosePriceUpdate, Quantity) == 56);
    static_assert(sizeof(Data::FixingPriceUpdate) == 64 && sizeof(Data::ClearedVolumeUpdate) == 64 && sizeof(Data::IndicativeOpeningPriceUpdate) == 64 && sizeof(Data::UncrossingPriceUpdate) == 64);

    // GEN-2: the rules table is TradingRules' own, as C#'s TradingRules.s_tradingRulesByVenue
    CHECK(Data::TradingRules::s_tradingRulesByVenue[static_cast<uint8_t>(Data::Venue::Own)].CanCancelOrder(Data::TradingStatus::Halted));
    CHECK(!Data::TradingRules::s_tradingRulesByVenue[static_cast<uint8_t>(Data::Venue::Own)].CanSendOrder(Data::TradingStatus::Halted));

    // DB-7: MarketByPrice's constructor refuses a type that is no book message, with C#'s text
    CHECK(ThrownMessage([] { Data::MarketByPrice(Data::TickType::Trade, 1, Tools::Timestamp{}, Tools::Timestamp{}, Tools::Timestamp{}, 0, 0); }) == "Invalid mbpType: Trade");
    CHECK(ThrownMessage([] { Data::MarketByPrice(Data::TickType::MarketByPriceDelta, 1, Tools::Timestamp{}, Tools::Timestamp{}, Tools::Timestamp{}, 2, 3); }).empty());
    {
        Data::MarketByPrice mbp(Data::TickType::MarketByPriceSnapshot, 9, Tools::Timestamp(5), Tools::Timestamp(6), Tools::Timestamp(7), 2, 3);
        CHECK(mbp.TickHeader.InstrumentId == 9 && mbp.TickHeader.NicTimestamp == Tools::Timestamp(7) && mbp.BidsCount == 2 && mbp.AsksCount == 3);
    }

    // DB-10, A12: Quote(bid, ask, tickSize), and MicroPrice in 64 bits where ticks x quantity passes int32
    {
        Data::Quote quote(Data::Level(2000000, 2000), Data::Level(2000001, 2000), 1.0);
        CHECK(quote.TickSize == 1.0 && quote.Bid.Ticks == 2000000 && quote.Ask.Quantity == 2000);
        CHECK(quote.MicroPrice() == 2000000.5);
    }

    // DB-11: Level ==
    CHECK(Data::Level(1, 2) == Data::Level(1, 2) && Data::Level(1, 2) != Data::Level(1, 3));

    // DB-14: Diff is public and takes isAsk, as C#'s
    {
        std::vector<Data::Level> past{ Data::Level(100, 1), Data::Level(99, 2) };
        std::vector<Data::Level> future{ Data::Level(101, 4), Data::Level(99, 3) };
        std::vector<Data::Level> dst(4);
        int32_t written = Data::MarketByPrice::DiffBids(past, future, dst);
        CHECK(written == 3 && dst[0] == Data::Level(101, 4) && dst[1] == Data::Level(100, 0) && dst[2] == Data::Level(99, 3));
        CHECK(Data::MarketByPrice::Diff(past, future, dst, false) == 3);
    }

    // DB-2: WorstTicks, as C#'s: 0 on an empty side, else the worst active level's ticks
    {
        Data::MarketByPrice64 book;
        CHECK(book.Bids.WorstTicks() == 0);
        int32_t delta = 0;
        book.TrySetBidQuantity(100, 1, delta);
        book.TrySetBidQuantity(97, 1, delta);
        book.TrySetAskQuantity(101, 1, delta);
        book.TrySetAskQuantity(105, 1, delta);
        CHECK(book.Bids.WorstTicks() == 97 && book.Asks.WorstTicks() == 105);
    }

    // INS-5: C#'s NotSupportedException is std::logic_error on both InstrumentHeader paths
    {
        Data::InstrumentHeader header{};
        header.Definition.InstrumentType = static_cast<Data::InstrumentType>(200);
        bool isLogicError = false;
        try { header.Symbology(); } catch (const std::logic_error& exception) { isLogicError = std::string(exception.what()).starts_with("InstrumentHeader.Symbology: type "); }
        CHECK(isLogicError);
    }
}

int main()
{
    std::cout << "Data Tests" << std::endl;

    // ---------------------------------------------------------------------
    // Wire layout
    // ---------------------------------------------------------------------
    CHECK(sizeof(Data::SideByPrice64) == 320);
    CHECK(sizeof(Data::MarketByPrice64) == 668 && offsetof(Data::MarketByPrice64, RefusedTickCount) == 664);

    // ---------------------------------------------------------------------
    // SideByPrice64::Quantity == sum of the enumerated levels after every TrySetQuantity
    // ---------------------------------------------------------------------
    for (uint32_t seed = 1; seed <= 4; seed++)
    {
        CheckQuantityInvariant(Data::Side::Buy, seed);
        CheckQuantityInvariant(Data::Side::Sell, seed);
    }

    {
        Data::SideByPrice64 bids(Data::Side::Buy);
        int32_t delta;
        bids.TrySetQuantity(100, 5, delta);
        bids.TrySetQuantity(99, 7, delta);
        CHECK(bids.Quantity() == 12);
        // better by exactly the capacity: the slot aliases the best level, which is overwritten
        bids.TrySetQuantity(164, 3, delta);
        CHECK(bids.Quantity() == SumLevels(bids));
        // far better: re-anchor, every other level dropped
        bids.TrySetQuantity(400, 9, delta);
        CHECK(bids.Quantity() == 9);
        CHECK(bids.Count() == 1);
        // far better zero and far worse: ignored
        CHECK(!bids.TrySetQuantity(1000, 0, delta));
        CHECK(!bids.TrySetQuantity(300, 4, delta));
        CHECK(bids.Quantity() == 9);
    }

    // ---------------------------------------------------------------------
    // MarketByPrice64::Clear rebuilds both sides (re-stamps Side, zeroes Quantity)
    // ---------------------------------------------------------------------
    {
        Data::MarketByPrice64 mbp;
        int32_t delta;
        mbp.TrySetBidQuantity(100, 5, delta);
        mbp.TrySetAskQuantity(101, 6, delta);
        std::memset(static_cast<void*>(&mbp.Bids), 0, sizeof(mbp.Bids));
        mbp.Clear();
        CHECK(mbp.Bids.Side() == Data::Side::Buy);
        CHECK(mbp.Asks.Side() == Data::Side::Sell);
        CHECK(mbp.Bids.Quantity() == 0);
        CHECK(mbp.Asks.Quantity() == 0);
        CHECK(mbp.IsEmpty());
    }

    // ---------------------------------------------------------------------
    // Quote::MicroPrice
    // ---------------------------------------------------------------------
    {
        Data::Quote quote(Data::Level(100, 1), Data::Level(102, 3), 0.5);
        CHECK(quote.MicroPrice() == (100 * 3 + 102 * 1) * 0.5 / 4);
    }

    // ---------------------------------------------------------------------
    // MarketByOrder (C# Data/MarketByOrder.cs)
    // ---------------------------------------------------------------------
    MarketByOrderTests();
    MarketByPriceFromOrdersTests();
    InstrumentTests();
    GenericTickTests();
    CSharpAlignmentTests();
    CSharpDataFixTests();
    CSharpAuditDataTests();

    if (s_failures != 0)
    {
        std::cout << s_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "All Data tests passed" << std::endl;
    return 0;
}
