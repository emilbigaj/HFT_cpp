#include "RateLimit.hpp"
#include "Order.hpp"
#include "../Provider/Context.hpp"
#include <algorithm>
#include <cmath>
#include <new>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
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

// OrderRisk's count is private, as C#'s: read from its first word (the layout ExecutionTests checks word by word)
static size_t ActiveTargetsCount(const Execution::OrderRisk& orderRisk)
{
    uint16_t activeTargetsCount = 0;
    std::memcpy(&activeTargetsCount, &orderRisk, sizeof(activeTargetsCount));
    return activeTargetsCount;
}

int main()
{
    using Execution::OrderId;
    using Execution::OrderIdAllocator;

    // ---------------------------------------------------------------------
    // Struct sizes (wire contract; also compile-time static_asserts in the headers)
    // ---------------------------------------------------------------------
    CHECK(sizeof(Execution::OrderId) == 8);
    CHECK(sizeof(Execution::OrderHeader) == 28);
    CHECK(sizeof(Execution::OrderState) == 64);
    CHECK(sizeof(Execution::Fill) == 64);
    CHECK(offsetof(Execution::Fill, Price) == 40);
    CHECK(sizeof(Execution::OrderRejected) == 52);
    CHECK(sizeof(Execution::OrderTarget) == 52);
    CHECK(sizeof(Execution::PositionHeader) == 128);
    CHECK(sizeof(Execution::RiskLimit) == 28);
    CHECK(sizeof(Execution::WorkingRisk) == 24);
    CHECK(sizeof(Execution::OrderRisk) == 64);
    CHECK(Execution::OrderRisk::MaxActiveTargets == 29);
    CHECK(sizeof(Execution::AheadOfOrder) == 20);

    // ---------------------------------------------------------------------
    // Enum values and the discarded set (wire contract with C#)
    // ---------------------------------------------------------------------
    CHECK(static_cast<uint8_t>(Execution::OrderType::WorkingRisk) == 17);
    CHECK(static_cast<uint8_t>(Execution::OrderTargetAction::Create) == 0);
    CHECK(static_cast<uint8_t>(Execution::OrderTargetAction::Replace) == 1);
    CHECK(static_cast<uint8_t>(Execution::OrderTargetAction::Cancel) == 2);
    CHECK(static_cast<uint8_t>(Execution::OrderTargetAction::Reduce) == 3);
    CHECK(Execution::OrderRejected::OrderDiscarded.Raw() == 0x0101FF0000000000ULL); // bits 40..47, 48 (PositionNotReduced) and 56

    // ---------------------------------------------------------------------
    // OrderRisk against a reference model: an in-flight multiset capped at 29 plus the acked quantity
    // ---------------------------------------------------------------------
    {
        using Execution::OrderRisk;
        using Execution::OrderRejectedReason;

        std::mt19937 random(12345);
        for (int32_t run = 0; run < 400; run++) // 400 x 500 = 200k ops
        {
            OrderRisk orderRisk{};
            std::vector<int32_t> inFlight;
            int32_t acked = 0;
            for (int32_t op = 0; op < 500; op++)
            {
                int32_t quantity = std::uniform_int_distribution<int32_t>(1, 40)(random) * (random() % 2 ? 1 : -1);
                int32_t kind = static_cast<int32_t>(random() % 3);
                if (kind == 0)
                {
                    OrderRejectedReason reason = OrderRejectedReason::Unknown;
                    bool isAdded = orderRisk.TryAdd(quantity, reason);
                    bool isExpectedAdded = inFlight.size() < static_cast<size_t>(OrderRisk::MaxActiveTargets);
                    CHECK(isAdded == isExpectedAdded);
                    if (isExpectedAdded)
                        inFlight.push_back(std::abs(quantity));
                    else
                        CHECK(reason == OrderRejectedReason::TooManyActiveTargets);
                }
                else
                {
                    // Mostly retire a live entry, sometimes a stray quantity that was never reserved.
                    if (!inFlight.empty() && random() % 4 != 0)
                        quantity = inFlight[random() % inFlight.size()] * (random() % 2 ? 1 : -1);
                    auto it = std::find(inFlight.begin(), inFlight.end(), std::abs(quantity));
                    if (it != inFlight.end())
                        inFlight.erase(it);
                    if (kind == 1)
                    {
                        orderRisk.Ack(quantity);
                        acked = std::abs(quantity);
                    }
                    else
                    {
                        orderRisk.Reject(quantity);
                    }
                }

                int32_t worst = acked;
                for (int32_t q : inFlight)
                    worst = std::max(worst, q);
                CHECK(orderRisk.GetAbsWorstOrderQuantity() == worst);
                CHECK(ActiveTargetsCount(orderRisk) == inFlight.size());
                CHECK(orderRisk.IsFull() == (inFlight.size() == static_cast<size_t>(OrderRisk::MaxActiveTargets)));
            }
        }

        // The 30th add is refused.
        {
            OrderRisk orderRisk{};
            OrderRejectedReason reason = OrderRejectedReason::Unknown;
            for (int32_t i = 0; i < OrderRisk::MaxActiveTargets; i++)
                CHECK(orderRisk.TryAdd(i + 1, reason));
            CHECK(orderRisk.IsFull());
            CHECK(!orderRisk.TryAdd(1, reason));
            CHECK(reason == OrderRejectedReason::TooManyActiveTargets);
        }

        // Quantities outside 1..65535 are refused before the count is looked at.
        for (int32_t quantity : { 0, 65536, std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::min() })
        {
            OrderRisk orderRisk{};
            OrderRejectedReason reason = OrderRejectedReason::Unknown;
            CHECK(!orderRisk.TryAdd(quantity, reason));
            CHECK(reason == OrderRejectedReason::QuantityNotValid);
            CHECK(ActiveTargetsCount(orderRisk) == 0);
        }

        // A zeroed row reserves nothing.
        {
            OrderRisk orderRisk;
            std::memset(static_cast<void*>(&orderRisk), 0, sizeof(orderRisk));
            CHECK(orderRisk.GetAbsWorstOrderQuantity() == 0);
        }

        // Fixed vector, checked word by word: count, worst, acked, first in-flight entry.
        {
            OrderRisk orderRisk{};
            OrderRejectedReason reason = OrderRejectedReason::Unknown;
            CHECK(orderRisk.TryAdd(7, reason));
            CHECK(orderRisk.TryAdd(-9, reason));
            orderRisk.Ack(7);
            uint16_t words[32];
            std::memcpy(words, &orderRisk, sizeof(words));
            CHECK(words[0] == 1);
            CHECK(words[1] == 9);
            CHECK(words[2] == 7);
            CHECK(words[3] == 9);
            CHECK(orderRisk.GetAbsWorstOrderQuantity() == 9);
        }
    }

    // ---------------------------------------------------------------------
    // OrderProfile::IsReduceOf: strictly less quantity, same price and side
    // ---------------------------------------------------------------------
    {
        using Execution::OrderProfile;
        CHECK((OrderProfile{ 100, 3 }.IsReduceOf(OrderProfile{ 100, 5 })));
        CHECK((OrderProfile{ 100, -3 }.IsReduceOf(OrderProfile{ 100, -5 })));
        CHECK(!(OrderProfile{ 100, 5 }.IsReduceOf(OrderProfile{ 100, 5 })));
        CHECK(!(OrderProfile{ 101, 3 }.IsReduceOf(OrderProfile{ 100, 5 })));
        CHECK(!(OrderProfile{ 100, -3 }.IsReduceOf(OrderProfile{ 100, 5 })));
        CHECK(!(OrderProfile{ 100, 0 }.IsReduceOf(OrderProfile{ 100, 5 })));
    }

    // ---------------------------------------------------------------------
    // Bit-budget constants
    // ---------------------------------------------------------------------
    CHECK(OrderIdAllocator::OrdersPerClient == 64);
    CHECK(OrderIdAllocator::MaxClientId == 63);
    CHECK(OrderIdAllocator::MaxStrategyId == 63);
    CHECK(OrderIdAllocator::NoInstrumentId == 16383);   // the field's top value, reserved: names no instrument
    CHECK(OrderIdAllocator::MaxInstrumentId == 16382);   // so the highest allocatable instrument is one below it
    CHECK(OrderIdAllocator::IndexBits == 12);

    // The reserved value is never allocatable: range validation refuses it, so nothing can hand out an
    // id that would later read as "no instrument".
    {
        bool refusedReserved = false, acceptedHighest = true;
        try { OrderIdAllocator::ThrowIfInstrumentIdOutOfRange(OrderIdAllocator::NoInstrumentId); }
        catch (const std::out_of_range&) { refusedReserved = true; }
        try { OrderIdAllocator::ThrowIfInstrumentIdOutOfRange(OrderIdAllocator::MaxInstrumentId); }
        catch (const std::out_of_range&) { acceptedHighest = false; }
        CHECK(refusedReserved);
        CHECK(acceptedHighest);
    }

    // The range errors carry C#'s ArgumentOutOfRangeException message, its " (Parameter '...')" suffix included
    {
        std::string instrumentMessage, clientMessage, strategyMessage;
        try { OrderIdAllocator::ThrowIfInstrumentIdOutOfRange(16383); }
        catch (const std::out_of_range& exception) { instrumentMessage = exception.what(); }
        try { OrderIdAllocator::ThrowIfClientIdOutOfRange(-1); }
        catch (const std::out_of_range& exception) { clientMessage = exception.what(); }
        try { OrderIdAllocator::ThrowIfStrategyIdOutOfRange(64); }
        catch (const std::out_of_range& exception) { strategyMessage = exception.what(); }
        CHECK(instrumentMessage == "OrderIdAllocator::ThrowIfInstrumentIdOutOfRange(16383), instrumentId should not be greater than: 16382 (Parameter 'instrumentId')");
        CHECK(clientMessage == "OrderIdAllocator::ThrowIfClientIdOutOfRange(-1), clientId should not be greater than: 63 (Parameter 'clientId')");
        CHECK(strategyMessage == "OrderIdAllocator::ThrowIfStrategyIdOutOfRange(64), strategyId should not be greater than: 63 (Parameter 'strategyId')");
    }

    // ---------------------------------------------------------------------
    // Per-field set/get round-trips at corner values (0 and max per field, mixed)
    // ---------------------------------------------------------------------
    {
        OrderId id;
        CHECK(id.ClientOrderId == 0ULL);
        id.LocalIndex(63).ClientId(0).StrategyId(63).InstrumentId(0).Generation(0xFFFFFFFFu);
        CHECK(id.LocalIndex() == 63);
        CHECK(id.ClientId() == 0);
        CHECK(id.StrategyId() == 63);
        CHECK(id.InstrumentId() == 0);
        CHECK(id.Generation() == 0xFFFFFFFFu);
    }
    {
        OrderId id;
        id.LocalIndex(63).ClientId(63).StrategyId(63).InstrumentId(OrderIdAllocator::NoInstrumentId).Generation(0xFFFFFFFFu);
        CHECK(id.ClientOrderId == 0xFFFFFFFFFFFFFFFFULL); // every field at its top value fills the word exactly

        id.LocalIndex(0).ClientId(0).StrategyId(0).InstrumentId(0).Generation(0);
        CHECK(id.ClientOrderId == 0ULL);
    }

    // ---------------------------------------------------------------------
    // Setter isolation: writing one field never disturbs the others;
    // a value wider than its field wraps within the field only
    // ---------------------------------------------------------------------
    {
        OrderId id{0xFFFFFFFFFFFFFFFFULL};
        id.ClientId(0);
        CHECK(id.ClientId() == 0);
        CHECK(id.LocalIndex() == 63);
        CHECK(id.StrategyId() == 63);
        CHECK(id.InstrumentId() == OrderIdAllocator::NoInstrumentId);
        CHECK(id.Generation() == 0xFFFFFFFFu);

        id.ClientId(64 + 5); // 7 bits -> wraps to 5 within the 6-bit field
        CHECK(id.ClientId() == 5);
        CHECK(id.LocalIndex() == 63);   // low neighbour untouched
        CHECK(id.StrategyId() == 63);   // high neighbour untouched
    }

    // ---------------------------------------------------------------------
    // Template flow: build template -> stamp identity -> allocate
    // ---------------------------------------------------------------------
    {
        Tools::Bitset64 active(0ULL);

        OrderId a;
        a.ClientId(3).StrategyId(3).InstrumentId(777);
        CHECK(!a.IsAllocated()); // generation 0 == template
        CHECK(OrderIdAllocator::TryAllocate(active, a));
        CHECK(a.IsAllocated());
        CHECK(a.LocalIndex() == 0);
        CHECK(a.ClientId() == 3);
        CHECK(a.StrategyId() == 3);
        CHECK(a.InstrumentId() == 777); // caller's ids preserved
        CHECK(a.GlobalIndex() == OrderIdAllocator::ToGlobalIndex(3, 0));

        OrderId b;
        b.ClientId(3).StrategyId(3).InstrumentId(777);
        CHECK(OrderIdAllocator::TryAllocate(active, b));
        CHECK(b.LocalIndex() == 1);                              // lowest free slot
        CHECK(static_cast<uint64_t>(b) > static_cast<uint64_t>(a)); // monotonic raw-u64 ordering (generation in top 32 bits)

        // Reuse flow: re-activating a busy slot fails; free then re-activate returns the identical id
        OrderId aCopy = a;
        CHECK(!OrderIdAllocator::TryAllocate(active, aCopy)); // slot busy
        OrderIdAllocator::Free(active, a);
        CHECK(OrderIdAllocator::TryAllocate(active, aCopy)); // re-activate
        CHECK(aCopy == a);                                   // identical value back

        // Exhaustion: template left intact so the rejection can report its instrument
        Tools::Bitset64 full(0xFFFFFFFFFFFFFFFFULL);
        OrderId t;
        t.InstrumentId(42);
        CHECK(!OrderIdAllocator::TryAllocate(full, t));
        CHECK(!t.IsAllocated());
        CHECK(t.InstrumentId() == 42);
    }

    // ---------------------------------------------------------------------
    // u64 interop: implicit conversion round-trip, equality, ordering,
    // and derived accessors agree with the allocator decode functions
    // ---------------------------------------------------------------------
    {
        OrderId id;
        id.LocalIndex(9).ClientId(7).StrategyId(11).InstrumentId(1234).Generation(99);

        uint64_t raw = id;   // implicit OrderId -> u64
        OrderId round = raw; // implicit u64 -> OrderId
        CHECK(round == id);
        CHECK(raw == id.ClientOrderId);
        CHECK(id > 0);

        CHECK(OrderIdAllocator::GetLocalIndex(raw) == id.LocalIndex());
        CHECK(OrderIdAllocator::GetClientId(raw) == id.ClientId());
        CHECK(OrderIdAllocator::GetStrategyId(raw) == id.StrategyId());
        CHECK(OrderIdAllocator::GetInstrumentId(raw) == id.InstrumentId());
        CHECK(OrderIdAllocator::GetGlobalIndex(raw) == id.GlobalIndex());
        CHECK(OrderIdAllocator::GetGeneration(raw) == id.Generation());
    }

    // ---------------------------------------------------------------------
    // OrderHeader.OrderId decodes the packed id - reached explicitly, no header shortcuts
    // ---------------------------------------------------------------------
    {
        Execution::OrderHeader header{};
        header.Seq = 7;
        header.OrderId = OrderId().LocalIndex(9).ClientId(5).StrategyId(5).InstrumentId(300).Generation(1000);

        CHECK(header.OrderId.ClientId() == 5);
        CHECK(header.OrderId.StrategyId() == 5);
        CHECK(header.OrderId.InstrumentId() == 300);
        CHECK(header.OrderId.LocalIndex() == 9);
        CHECK(header.OrderId.GlobalIndex() == OrderIdAllocator::ToGlobalIndex(5, 9));
        CHECK(header.OrderId.IsAlgoOrder());

        // JSON: OrderId serializes as an object - ClientOrderId (raw, source of truth) + decoded props
        std::string json = Tools::Json::SerializeToLine(header);
        CHECK(json.find("\"ClientOrderId\":" + std::to_string(header.OrderId.ClientOrderId)) != std::string::npos);
        CHECK(json.find("\"ClientId\":5") != std::string::npos);       // decoded prop emitted for readability
        CHECK(json.find("\"InstrumentId\":300") != std::string::npos);
        CHECK(json.find("\"IsAllocated\":true") != std::string::npos);

        // Round-trip: read side takes only the raw ClientOrderId; the object reconstructs losslessly
        Execution::OrderHeader roundTrip = Tools::Json::Deserialize<Execution::OrderHeader>(json);
        CHECK(roundTrip.OrderId == header.OrderId);
        CHECK(roundTrip.Seq == header.Seq);
        CHECK(roundTrip.OrderId.ClientId() == 5);
        CHECK(roundTrip.OrderId.InstrumentId() == 300);
    }

    // ---------------------------------------------------------------------
    // OrderState carries ExchangeOrderId (moved off the header); JSON round-trip
    // ---------------------------------------------------------------------
    {
        Execution::OrderState state{};
        state.OrderHeader.OrderId = OrderId().ClientId(3).StrategyId(3).InstrumentId(88).Generation(5);
        state.ExchangeOrderId = 0xABCDEF0123456789ULL;

        std::string json = Tools::Json::SerializeToLine(state);
        Execution::OrderState roundTrip = Tools::Json::Deserialize<Execution::OrderState>(json);
        CHECK(roundTrip.ExchangeOrderId == state.ExchangeOrderId);
        CHECK(roundTrip.OrderHeader.OrderId == state.OrderHeader.OrderId);
    }

    // ---------------------------------------------------------------------
    // PositionHeader JSON round-trip (pre-existing smoke test, new layout)
    // ---------------------------------------------------------------------
    {
        Execution::PositionHeader positionHeader
        {
            .Header = Data::Header<Execution::OrderType>(Execution::OrderType::Position),
            .OrderHeader = {},
            .Quantity = 10,
            .AvgPrice = std::numeric_limits<double>::quiet_NaN(),
            .RealizedProfit = 0,
        };
        positionHeader.OrderHeader.OrderId = OrderId().ClientId(2).StrategyId(2).InstrumentId(55);

        std::string json = Tools::Json::Serialize(positionHeader);
        Execution::PositionHeader positionHeader2 = Tools::Json::Deserialize<Execution::PositionHeader>(json);
        CHECK(positionHeader2.OrderHeader.OrderId == positionHeader.OrderHeader.OrderId);
        CHECK(positionHeader2.Quantity == 10);
    }


    // Fees at each fill (P60, P63): C#'s own examples, through a Future over local rows
    {
        struct alignas(64) Row { uint8_t Bytes[64 + 704] = {}; };   // a row header and the largest value here (MarketByPrice64)
        auto newFuture = [](Row& headerRow, Row& bookRow, Row& rateRow, double pointValue, double usdRate, Data::Fee maker, Data::Fee taker, Data::Fee clearing)
        {
            Data::FutureHeader& header = *reinterpret_cast<Data::FutureHeader*>(headerRow.Bytes + 64);
            header.Definition = Data::InstrumentDefinition{};
            header.State = Data::InstrumentState{};
            header.Definition.InstrumentType = Data::InstrumentType::Future;
            header.Definition.Exchange = "XCME";
            header.Definition.Root = "ES";
            header.Definition.PointValue = pointValue;
            header.State.SetTickSize(0.25);
            header.State.ExchangeMakerFee = maker;
            header.State.ExchangeTakerFee = taker;
            header.State.ClearingFee = clearing;
            header.Future.Contract = Data::ContractPeriod::FromString("2026-12");
            *reinterpret_cast<double*>(rateRow.Bytes + 64) = usdRate;
            new (bookRow.Bytes + 64) Data::MarketByPrice64();
            return Data::Future(Socket::SharedArrayEntry<Data::FutureHeader>(headerRow.Bytes, Tools::Access::Write), Socket::SharedArrayEntry<Data::MarketByPrice64>(bookRow.Bytes, Tools::Access::Write), Socket::SharedArrayEntry<double>(rateRow.Bytes, Tools::Access::Write));
        };
        auto fill = [](double price, int32_t quantity, Data::FillType fillType)
        {
            Execution::Fill result;
            result.Price = price;
            result.Quantity = quantity;
            result.FillType = fillType;
            return result;
        };
        auto near = [](double a, double b) { return std::fabs(a - b) < 1e-9; };

        Row headerRow, bookRow, rateRow;
        Data::Future es = newFuture(headerRow, bookRow, rateRow, 50, 1, Data::Fee{ 0.40, Data::FeeType::PerContract }, Data::Fee{ 1.38, Data::FeeType::PerContract }, Data::Fee{ 0.25, Data::FeeType::PerContract });
        CHECK(es.Symbol() == "Future XCME ES 2026-12");
        Execution::PositionHeader position;
        position.OnFill(fill(6000, 2, Data::FillType::Maker), es);
        CHECK(near(position.ExchangeFees, 0.80) && near(position.ClearingFees, 0.50) && near(position.RealizedProfit, -1.30));
        position.OnFill(fill(6001, -2, Data::FillType::Taker), es);
        CHECK(near(position.ExchangeFees, 3.56) && near(position.ClearingFees, 1.00) && near(position.RealizedProfit, 95.44));
        position.OnFill(fill(6001, 3, Data::FillType::Transfer), es);
        CHECK(near(position.ExchangeFees, 3.56) && near(position.ClearingFees, 1.00) && near(position.RealizedProfit, 95.44) && position.Quantity == 3);
        position.OnFill(fill(6001, -3, Data::FillType::Auction), es);
        CHECK(near(position.ExchangeFees, 7.70) && near(position.ClearingFees, 1.75) && near(position.RealizedProfit, 90.55));

        Row yenHeaderRow, yenBookRow, yenRateRow;
        Data::Future yen = newFuture(yenHeaderRow, yenBookRow, yenRateRow, 500, 0.0064, Data::Fee{ -0.30, Data::FeeType::PerContract }, Data::Fee{ 0.95, Data::FeeType::PerContract }, Data::Fee{ 0.20, Data::FeeType::PerContract });
        Execution::PositionHeader yenPosition;
        yenPosition.OnFill(fill(50000, 1, Data::FillType::Maker), yen);
        CHECK(near(yenPosition.ExchangeFees, -0.30) && near(yenPosition.ClearingFees, 0.20) && near(yenPosition.RealizedProfit, 0.10));
        yenPosition.OnFill(fill(50010, -1, Data::FillType::Taker), yen);
        CHECK(near(yenPosition.ExchangeFees, 0.65) && near(yenPosition.ClearingFees, 0.40) && near(yenPosition.RealizedProfit, 30.95));

        Row eurHeaderRow, eurBookRow, eurRateRow;
        Data::Future eur = newFuture(eurHeaderRow, eurBookRow, eurRateRow, 125000, 1, Data::Fee{ 0.2, Data::FeeType::BasisPoints }, Data::Fee{ 0, Data::FeeType::PerContract }, Data::Fee{ 0, Data::FeeType::PerContract });
        Execution::PositionHeader eurPosition;
        eurPosition.OnFill(fill(1.0850, 3, Data::FillType::Maker), eur);
        CHECK(near(eurPosition.ExchangeFees, 8.1375) && near(eurPosition.RealizedProfit, -8.1375));

        // The fee totals survive a position line; a line without them reads 0
        Execution::PositionHeader restored = Tools::Json::Deserialize<Execution::PositionHeader>(Tools::Json::SerializeToLine(position));
        CHECK(near(restored.ExchangeFees, 7.70) && near(restored.ClearingFees, 1.75));
        CHECK(Tools::Json::Deserialize<Execution::PositionHeader>(R"({"Quantity":1})").ExchangeFees == 0);
    }

    // ---------------------------------------------------------------------
    // P67 reduce-only switch, P72 position orders, P75 algo behaviours (C# report 2026-10-12)
    // ---------------------------------------------------------------------
    {
        // AlgoStatus: Stopped is 0 and a fresh row's; "Paused" (records before 2026-12-07) reads as Stopped
        CHECK(static_cast<int>(Execution::AlgoStatus::Stopped) == 0 && static_cast<int>(Execution::AlgoStatus::Live) == 1 && static_cast<int>(Execution::AlgoStatus::ReduceOnly) == 2);
        Execution::PositionHeader position;
        CHECK(position.AlgoStatus == Execution::AlgoStatus::Stopped && Tools::Json::SerializeToLine(position).find("\"AlgoStatus\":\"Stopped\"") != std::string::npos);
        CHECK(Tools::Json::Deserialize<Execution::PositionHeader>(R"({"AlgoStatus":"Paused"})").AlgoStatus == Execution::AlgoStatus::Stopped);
        CHECK(Tools::Json::Deserialize<Execution::PositionHeader>(R"({"AlgoStatus":"ReduceOnly"})").AlgoStatus == Execution::AlgoStatus::ReduceOnly);
        CHECK(static_cast<int>(Execution::OrderRejectedReason::AlgoIsStopped) == 46 && static_cast<int>(Execution::OrderRejectedReason::PositionNotReduced) == 48);
        CHECK(Execution::OrderRejected::OrderDiscarded[static_cast<int32_t>(Execution::OrderRejectedReason::PositionNotReduced)]);

        // The new rows' types and sizes
        CHECK(static_cast<int>(Execution::OrderType::PositionOrderTarget) == 19 && static_cast<int>(Execution::OrderType::PositionOrderState) == 20 && static_cast<int>(Execution::OrderType::AlgoState) == 21);
        CHECK(sizeof(Execution::PositionOrderTarget) == 64 && sizeof(Execution::PositionOrderState) == 64 && sizeof(Execution::AlgoState) == 128);

        // A position order target: a cancel is always valid, a working one needs lots, an interval and a distance of 0 or more
        Execution::PositionOrderTarget positionOrderTarget;
        CHECK(positionOrderTarget.Header.Type == Execution::OrderType::PositionOrderTarget && positionOrderTarget.IsValid());
        positionOrderTarget.PositionOrderTargetStatus = Execution::OrderStateStatus::Active;
        CHECK(!positionOrderTarget.IsValid());
        positionOrderTarget.QuantityPerLevel = 2;
        positionOrderTarget.CreepInterval = Tools::Duration::FromSeconds(int64_t{1});
        CHECK(positionOrderTarget.IsValid());
        positionOrderTarget.TicksFrom = -1;
        CHECK(!positionOrderTarget.IsValid());
        positionOrderTarget.TicksFrom = 0;
        positionOrderTarget.TargetPositionQuantity = -3;
        positionOrderTarget.OrderHeader.Seq = 5;
        Execution::PositionOrderState positionOrderState;
        positionOrderState.OrderHeader.Seq = 4;
        CHECK(!positionOrderTarget.IsConfirmedBy(positionOrderState) && positionOrderTarget.IsReached(-3, 10) && !positionOrderTarget.IsReached(3, 10));
        // P81: the target within the strategy's position limit; one past it trades to the limit and ends there
        CHECK(positionOrderTarget.GetTargetPositionQuantity(2) == -2 && positionOrderTarget.IsReached(-2, 2) && !positionOrderTarget.IsReached(-3, 2) && positionOrderTarget.GetTargetPositionQuantity(0) == 0);
        // P93: the lots still to trade, signed, within the limit; IsReached is it at 0
        CHECK(positionOrderTarget.GetRemainingQuantity(1, 10) == -4 && positionOrderTarget.GetRemainingQuantity(-5, 2) == 3 && positionOrderTarget.GetRemainingQuantity(-3, 10) == 0);
        // P93: the reference a ladder pegs to: our side's best, or the mid rounded away from crossing; false while that side is empty
        {
            Data::MarketByPrice64 book;
            int32_t referenceTicks = -1;
            Execution::PositionOrderTarget reference;
            CHECK(!reference.TryGetReferenceTicks(1, book, referenceTicks) && referenceTicks == 0);
            int32_t delta = 0;
            CHECK(book.TrySetBidQuantity(100, 5, delta) && book.TrySetAskQuantity(103, 5, delta));
            CHECK(reference.TryGetReferenceTicks(1, book, referenceTicks) && referenceTicks == 100);
            CHECK(reference.TryGetReferenceTicks(-1, book, referenceTicks) && referenceTicks == 103);
            reference.ReferencePriceType = Execution::ReferencePriceType::Mid;
            CHECK(reference.TryGetReferenceTicks(1, book, referenceTicks) && referenceTicks == 101);    // (100 + 103) >> 1: a buy rounds down
            CHECK(reference.TryGetReferenceTicks(-1, book, referenceTicks) && referenceTicks == 102);   // (100 + 103 + 1) >> 1: a sell rounds up
            Data::MarketByPrice64 bidsOnly;
            CHECK(bidsOnly.TrySetBidQuantity(100, 5, delta) && !reference.TryGetReferenceTicks(1, bidsOnly, referenceTicks));   // Mid needs both sides
            reference.ReferencePriceType = Execution::ReferencePriceType::Best;
            CHECK(reference.TryGetReferenceTicks(1, bidsOnly, referenceTicks) && referenceTicks == 100 && !reference.TryGetReferenceTicks(-1, bidsOnly, referenceTicks));
        }
        positionOrderState.OrderHeader.Seq = 5;
        CHECK(positionOrderTarget.IsConfirmedBy(positionOrderState));
        Execution::PositionOrderTarget readBack = Tools::Json::Deserialize<Execution::PositionOrderTarget>(Tools::Json::SerializeToLine(positionOrderTarget));
        CHECK(std::memcmp(&readBack, &positionOrderTarget, sizeof(readBack)) == 0);

        // An algo's behaviours: each that is on with its reasons, in the JSON ahead of the row
        Execution::AlgoState algoState;
        CHECK(algoState.BehavioursString().empty());
        algoState.ReasonsByBehaviour[static_cast<size_t>(Execution::AlgoBehaviour::Pull)].Set(static_cast<int32_t>(Execution::AlgoBehaviourReason::InvalidQuote));
        algoState.ReasonsByBehaviour[static_cast<size_t>(Execution::AlgoBehaviour::WidenExits)].Set(static_cast<int32_t>(Execution::AlgoBehaviourReason::VolatilitySpike));
        algoState.ReasonsByBehaviour[static_cast<size_t>(Execution::AlgoBehaviour::WidenExits)].Set(static_cast<int32_t>(Execution::AlgoBehaviourReason::EconomicEvent));
        CHECK(algoState.BehavioursString() == "Pull(InvalidQuote) | WidenExits(VolatilitySpike, EconomicEvent)");
        CHECK(Tools::Json::SerializeToLine(algoState).rfind("{\"BehavioursString\":\"Pull(InvalidQuote) | WidenExits(VolatilitySpike, EconomicEvent)\"", 0) == 0);

        // The roll's reasons, appended after risk (2026-12-14)
        algoState.ReasonsByBehaviour[static_cast<size_t>(Execution::AlgoBehaviour::Pull)].Set(static_cast<int32_t>(Execution::AlgoBehaviourReason::RollOut));
        CHECK(static_cast<int>(Execution::AlgoBehaviourReason::RollIn) == 16 && static_cast<int>(Execution::AlgoBehaviourReason::RollOut) == 17);
        CHECK(algoState.BehavioursString() == "Pull(InvalidQuote, RollOut) | WidenExits(VolatilitySpike, EconomicEvent)");

        // P95: 128 bytes, the order slots @8 in the first line, the timestamp @64 and 14 x Bitset32 @72 in the second; the JSON
        // carries IsOrderActive and 14 sets, and reads back byte for byte
        CHECK(offsetof(Execution::AlgoState, IsOrderActive) == 8 && offsetof(Execution::AlgoState, Timestamp) == 64 && offsetof(Execution::AlgoState, ReasonsByBehaviour) == 72);
        CHECK(algoState.ReasonsByBehaviour.size() == 14 && sizeof(algoState.ReasonsByBehaviour) == 56);
        algoState.IsOrderActive.Set(3);
        algoState.ReasonsByBehaviour[static_cast<size_t>(Execution::AlgoBehaviour::Creep)].Set(31);
        std::string algoStateJson = Tools::Json::SerializeToLine(algoState);
        CHECK(algoStateJson.find("\"IsOrderActive\":8,") != std::string::npos && algoStateJson.find("\"ReasonsByBehaviour\":[131074,0,0,0,0,0,0,0,2056,0,0,0,2147483648,0]") != std::string::npos);
        Execution::AlgoState algoStateBack = Tools::Json::Deserialize<Execution::AlgoState>(algoStateJson);
        CHECK(std::memcmp(&algoStateBack, &algoState, sizeof(algoState)) == 0);
    }

    // P83: a product group's root is 8 characters, so the message-efficiency row is 96 bytes
    {
        Execution::MessageEfficiency messageEfficiency = Execution::MessageEfficiency::GetMinLimits(Tools::String8("SNVDA"));
        CHECK(sizeof(Execution::MessageEfficiency) == 96 && messageEfficiency.ProductGroupRoot == "SNVDA" && messageEfficiency.ProductGroupId == -1);
        Execution::MessageEfficiency readBack = Tools::Json::Deserialize<Execution::MessageEfficiency>(Tools::Json::SerializeToLine(messageEfficiency));
        CHECK(readBack.ProductGroupRoot == "SNVDA" && readBack.TierEMT.DailyRawMessages == messageEfficiency.TierEMT.DailyRawMessages);
    }

    // The C# alignment of 2026-12-15
    {
        // AlgoStatus as C#'s AlgoStatusJsonConverter: a name, "Paused" as Stopped; a number or an unknown name throws; unnamed writes its number
        CHECK(Tools::Json::Deserialize<Execution::AlgoStatus>("\"Paused\"") == Execution::AlgoStatus::Stopped);
        CHECK(Tools::Json::Deserialize<Execution::AlgoStatus>("\"ReduceOnly\"") == Execution::AlgoStatus::ReduceOnly);
        bool threw = false;
        try { Tools::Json::Deserialize<Execution::AlgoStatus>("2"); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
        threw = false;
        try { Tools::Json::Deserialize<Execution::AlgoStatus>("\"live\""); } catch (const std::exception&) { threw = true; }
        CHECK(threw);   // Enum.Parse is case-sensitive
        CHECK(Tools::Json::SerializeToLine(static_cast<Execution::AlgoStatus>(5)) == "\"5\"");
        CHECK(Tools::Json::SerializeToLine(Execution::AlgoStatus::Live) == "\"Live\"");

        // OrderFlags is [Flags]
        CHECK(Tools::Json::SerializeToLine(static_cast<Execution::OrderFlags>(3)) == "\"PostOnly, ReduceOnly\"");
        CHECK(Tools::Json::Deserialize<Execution::OrderFlags>("\"reduceonly, postonly\"") == static_cast<Execution::OrderFlags>(3));

        // C#'s new T(): enum fields zero, and a header zero where C# has no parameterless constructor
        CHECK(Execution::OrderState{}.OrderStateStatus == static_cast<Execution::OrderStateStatus>(0));
        CHECK(Execution::OrderRejected{}.OrderRejectedSource == static_cast<Execution::OrderRejectedSource>(0));
        Execution::RiskLimit riskLimit;
        CHECK(static_cast<int>(riskLimit.Header.Type) == 0 && riskLimit.InstrumentId == 0);
        Execution::RiskLimit riskLimitFor5(5);
        CHECK(riskLimitFor5.Header.Type == Execution::OrderType::RiskLimit && riskLimitFor5.InstrumentId == 5);
        Execution::AheadOfOrder aheadOfOrder;
        CHECK(static_cast<int>(aheadOfOrder.Header.Type) == 0);
        CHECK(Execution::AheadOfOrder(1, 2, 3).Header.Type == Execution::OrderType::AheadOfOrder);

        // B13: AvgPrice starts as C#'s double.NaN bits; a null double throws as C#'s DoubleJsonConverter
        Execution::PositionHeader positionHeader;
        double avgPrice = positionHeader.AvgPrice;
        uint64_t avgPriceBits;
        std::memcpy(&avgPriceBits, &avgPrice, sizeof(avgPriceBits));
        CHECK(avgPriceBits == 0xFFF8000000000000ULL);
        threw = false;
        try { Tools::Json::Deserialize<Execution::PositionHeader>("{\"AvgPrice\":null}"); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
        CHECK(Tools::Json::Deserialize<Execution::PositionHeader>("{\"avgprice\":\"12.5\",\"quantity\":3}").AvgPrice == 12.5);
    }

    // ---------------------------------------------------------------------
    // Provider's message helpers, as C#: a double as .NET's double.ToString() writes it, and {GetType()}'s full type name
    // ---------------------------------------------------------------------
    {
        CHECK(Provider::FormatDouble(0.0) == "0");
        CHECK(Provider::FormatDouble(-0.0) == "-0");
        CHECK(Provider::FormatDouble(1.0) == "1");
        CHECK(Provider::FormatDouble(-2.5) == "-2.5");
        CHECK(Provider::FormatDouble(0.5) == "0.5");
        CHECK(Provider::FormatDouble(0.1) == "0.1");
        CHECK(Provider::FormatDouble(123.45) == "123.45");
        CHECK(Provider::FormatDouble(0.25) == "0.25");
        CHECK(Provider::FormatDouble(1.0 / 3.0) == "0.3333333333333333");
        CHECK(Provider::FormatDouble(0.0001) == "0.0001");
        CHECK(Provider::FormatDouble(0.00001) == "1E-05");
        CHECK(Provider::FormatDouble(0.000012345) == "1.2345E-05");
        CHECK(Provider::FormatDouble(1e14) == "100000000000000");
        CHECK(Provider::FormatDouble(1e15) == "1E+15");
        CHECK(Provider::FormatDouble(1234567890123456.0) == "1234567890123456");
        CHECK(Provider::FormatDouble(12345678901234567890.0) == "1.2345678901234567E+19");
        CHECK(Provider::FormatDouble(1e100) == "1E+100");
        CHECK(Provider::FormatDouble(5e-324) == "5E-324");
        CHECK(Provider::FormatDouble(std::numeric_limits<double>::max()) == "1.7976931348623157E+308");
        CHECK(Provider::FormatDouble(std::numeric_limits<double>::quiet_NaN()) == "NaN");
        CHECK(Provider::FormatDouble(std::numeric_limits<double>::infinity()) == "Infinity");
        CHECK(Provider::FormatDouble(-std::numeric_limits<double>::infinity()) == "-Infinity");

        CHECK(Provider::GetFullTypeName(typeid(Provider::ServerContext)) == "Provider.ServerContext");
        CHECK(Provider::GetFullTypeName(typeid(Provider::ClientContext)) == "Provider.ClientContext");
    }

    // ---------------------------------------------------------------------
    // The C# audit of 2026-12-16, its Execution items as C# has them
    // ---------------------------------------------------------------------
    {
        // RL-3: C#'s record struct: (Duration, Limit) gives RateLimitId -1, new RateLimit() 0, and value equality
        Execution::RateLimit rateLimit(Tools::Duration::FromSeconds(static_cast<int64_t>(2)), 7);
        CHECK(rateLimit.RateLimitId == -1 && rateLimit.Limit == 7);
        CHECK(Execution::RateLimit().RateLimitId == 0);
        CHECK(Execution::RateLimit::GetMaxLimits(3).RateLimitId == 3 && Execution::RateLimit::GetMinLimits(4).Limit == 0);
        CHECK(rateLimit == Execution::RateLimit(Tools::Duration::FromSeconds(static_cast<int64_t>(2)), 7));
        CHECK(rateLimit != Execution::RateLimit::GetMinLimits(-1));

        // RL-2: the warning ratios, as C#'s
        Execution::MessageEfficiencyTier tier{ .DailyRawMessages = 100, .Benchmark = 4 };
        CHECK(Execution::MessageEfficiencyTier{}.GetWarningRatio(500, 9) == 0);
        CHECK(tier.GetWarningRatio(101, 2) == 0.5);
        CHECK(tier.GetWarningRatio(50, 4) == 0.5 && tier.GetWarningRatio(50, 3) == 0);
        CHECK(std::isinf(Execution::MessageEfficiencyTier{ .DailyRawMessages = 1, .Benchmark = 0 }.GetWarningRatio(2, 1)));
        Execution::MessageEfficiency messageEfficiency;
        messageEfficiency.Tier2 = tier;
        messageEfficiency.RawMessages = 101;
        messageEfficiency.WeightedMessages = 3;
        CHECK(messageEfficiency.GetMEPWarningRatio() == 0.75);

        // RL-1: no regular trading hours before the clock runs, as C#'s SessionManager before Clock.Started
        Execution::CMEGetWeightedMessage weighter;
        CHECK(Tools::Clock::IsRunning() || !weighter.IsRegularTradingHours());

        // OR-3: FillType is Data's, as C#'s
        static_assert(std::is_same_v<decltype(Execution::Fill{}.FillType), Data::FillType>);
    }

    if (s_failures == 0)
    {
        std::cout << "ExecutionTests PASSED" << std::endl;
        return 0;
    }

    std::cout << "ExecutionTests FAILED: " << s_failures << " check(s)" << std::endl;
    return 1;
}
