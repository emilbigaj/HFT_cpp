//BEGIN_FILE HFT/Provider/Position.hpp
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include "Order.hpp"
#include "Instrument.hpp"
#include "Json.hpp"
#include "Bitset.hpp"
#include "Tick.hpp"
#include "Timestamp.hpp"

namespace Provider
{
    class Context; // Forward declare

    struct Profit
    {
        Tools::Timestamp Timestamp;
        double Total;
        double Floating;
        double Realized;
        int32_t Quantity;
        double AvgPrice;
        double MidPrice;

        Profit(Tools::Timestamp timestamp, double total, double floating, double realized, int32_t quantity, double avgPrice, double midPrice)
            : Timestamp(timestamp), Total(total), Floating(floating), Realized(realized), Quantity(quantity), AvgPrice(avgPrice), MidPrice(midPrice) {}

        std::string ToString() const
        {
            return Tools::Json::SerializeToLine(*this);
        }

        struct glaze
        {
            using T = Profit;
            static constexpr auto value = glz::object(
                "Timestamp", &T::Timestamp,
                "Total", &T::Total,
                "Floating", &T::Floating,
                "Realized", &T::Realized,
                "Quantity", &T::Quantity,
                "AvgPrice", &T::AvgPrice,
                "MidPrice", &T::MidPrice
            );
        };
    };

    class Position
    {
    private:
        Context& _context;
        Socket::SharedArrayEntry<Execution::PositionHeader> _headerEntry;
        Socket::SharedArrayEntry<Execution::AlgoState> _algoStateEntry;   // its algo's row; none (a null entry) for the server's own positions, which never take an order
        Execution::AlgoState _algoState;                                  // this process's copy of that row; only the strategy thread writes it
        int32_t _ackedSeqs[Execution::OrderIdAllocator::MaxOrdersPerPosition] = {};   // per order slot: the last seq whose ack the RiskLayer applied
        const Execution::OrderId _positionOrderId;                        // a template: the position, sent by its strategy

    public:
        Execution::AlgoStatus AlgoStatus() const { return _headerEntry.GetReadonlyRef().AlgoStatus; }

        // True while this strategy's algo may trade the position: neither its own switch nor the server's master is Stopped. Hot path: two
        // byte reads. The server's own position has no algo: its switch is the master itself.
        bool CanAlgoTrade() const;   // Implemented inline in Context.hpp: it asks the context

        Data::Instrument& Instrument;

        // A StrategyPositionId; the server's own positions' is a ServerPositionId (see Spec.md "Two pools of positions").
        int32_t PositionId() const { return _positionOrderId.PositionId(); }

        // How many working orders it may have at once: fixed for the week when the strategy first asked for the position (Client::GetPosition); 0 until then.
        int32_t OrderRowCount() const { return _headerEntry.GetReadonlyRef().OrderRowCount; }

        static constexpr std::string_view s_profitSeriesName = "Profit";       // a book's profit series; a root's and a contract's put their own name after it
        static constexpr std::string_view s_positionSeriesName = "Position";   // a root's and a contract's quantity series, followed by its name
        std::string ProfitSeriesName() const { return std::string(s_profitSeriesName) + " " + Instrument.ShortSymbol(); }       // its profit series, "Profit ES Dec26": its equity curve
        std::string PositionSeriesName() const { return std::string(s_positionSeriesName) + " " + Instrument.ShortSymbol(); }   // its quantity series, "Position ES Dec26"

        // ownClientId: the client whose context this is, -1 for the server's (C# reads it off the context's type).
        Position(Data::Instrument& instrument, Context& context, Execution::OrderId positionOrderId, int32_t ownClientId);   // Implemented inline in Context.hpp: it looks up its rows there

        // A template order id naming one of the position's order slots: IsOrderActive holds slots, and Context::GetOrderState and
        // GetOrderTarget take ids. Its generation is 0, so it equals no order's id.
        ALWAYS_INLINE Execution::OrderId GetOrderId(int32_t localArrayIndex) const { return Execution::OrderId(_positionOrderId).LocalArrayIndex(localArrayIndex); }

        // The template a Create of this strategy's algo starts from: the position and its strategy.
        Execution::OrderId NewOrderId() const { return _positionOrderId; }

        const Socket::SharedArrayEntry<Execution::PositionHeader>& PositionHeader() const { return _headerEntry; }

        Profit GetProfit(); // Implemented inline in Context.hpp: it stamps with Clock, declared there

        // --- One strategy run per ReadSocket pass (2026-09-14 report, C3) ---
        // Phase 1 keeps only the latest row; phase 2 raises once per pass with it. Two position
        // rows for one instrument in one pass (a fill's row and a status echo) raise once, with
        // the later row. Client-level Position (per message) and the fill path are unchanged.
        std::function<void(const Execution::PositionHeader&)> PositionChanged;

        void ApplyPositionHeader(const Execution::PositionHeader& positionHeader)
        {
            _lastPositionHeader = positionHeader;
        }

        void RaiseChanged()
        {
            if (PositionChanged)
                PositionChanged(_lastPositionHeader);
        }

        std::function<void(const Execution::Fill&)> Fill;

        void OnFill(const Execution::Fill& fill)
        {
            if (Fill)
                Fill(fill);
        }

    private:
        Execution::PositionHeader _lastPositionHeader;   // all zeros, as C#'s default(PositionHeader): set in the constructor

    public:
        // A Create needs one of the position's order slots; a slot frees only on its order's Done (a Create refused here never keeps one).
        bool HasFreeOrderSlot() const { return static_cast<uint32_t>(_algoState.IsOrderActive.LowestClear()) < static_cast<uint32_t>(OrderRowCount()); }

        // Makes the order's id one of this position's: its lowest free slot, with a new generation; false when all are in use. Hot path,
        // strategy thread: no allocation.
        ALWAYS_INLINE bool TryAllocateOrderId(Execution::OrderId& orderId)
        {
            orderId = _positionOrderId;   // Why: an id copied from another strategy's order would stop that strategy when refused (see Spec.md "Order ids")
            if (!Execution::OrderIdAllocator::TryAllocate(_algoState.IsOrderActive, OrderRowCount(), orderId))
                return false;
            _ackedSeqs[orderId.LocalArrayIndex()] = 0;
            return true;
        }

        // The Create went out: the widget sees the order from here, before the server has answered it.
        ALWAYS_INLINE void OnOrderActive() { StoreIsOrderActive(); }

        // The order ended, or its Create was refused here: its slot is free.
        ALWAYS_INLINE void OnOrderDone(int32_t localArrayIndex)
        {
            _algoState.IsOrderActive.Clear(localArrayIndex);
            StoreIsOrderActive();
        }

        // Whether the RiskLayer has yet to apply this state: a Done of a slot still in use, or an ack past the last one applied. An echo
        // repeats a Done or an ack this client already saw.
        ALWAYS_INLINE bool IsRiskEvent(const Execution::OrderState& orderState)
        {
            int32_t localArrayIndex = orderState.OrderHeader.OrderId.LocalArrayIndex();
            if (!_algoState.IsOrderActive[localArrayIndex])
                return false;
            if (orderState.OrderStateReason == Execution::OrderStateReason::Acked && orderState.OrderHeader.Seq > _ackedSeqs[localArrayIndex])
            {
                _ackedSeqs[localArrayIndex] = orderState.OrderHeader.Seq;
                return true;
            }
            return orderState.OrderStateStatus == Execution::OrderStateStatus::Done;
        }

        // Turns one behaviour on or off for one reason, and publishes the row when that changed it; returns isActive, so a rule reads as
        // one if (see Spec.md "Algo behaviours"). Hot path: a bit compare; on a change a Clock::Now and a row write. No allocation.
        bool SetBehaviour(Execution::AlgoBehaviour algoBehaviour, Execution::AlgoBehaviourReason algoBehaviourReason, bool isActive);   // Implemented inline in Context.hpp: it stamps with Clock

        // True while any reason holds this behaviour on. Hot path: one compare.
        ALWAYS_INLINE bool IsBehaviourActive(Execution::AlgoBehaviour algoBehaviour) const
        {
            return !_algoState.ReasonsByBehaviour[static_cast<size_t>(algoBehaviour)].IsEmpty();
        }

        Tools::Bitset64 IsOrderActive() const { return _algoState.IsOrderActive; }

    private:
        // Stores the order slots into the row. Hot path, strategy thread: one 8-byte store; no allocation.
        ALWAYS_INLINE void StoreIsOrderActive()
        {
            // Why in place, not a row write: one aligned 8-byte store, never seen torn (see Spec.md "Algo behaviours"); the row is
            // 64-aligned in its region and IsOrderActive @8, so the store is aligned, and atomic_ref makes the no-tear explicit.
            static_assert(offsetof(Execution::AlgoState, IsOrderActive) % 8 == 0);
            Execution::AlgoState& row = _algoStateEntry.GetRef();
            std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(&row) + offsetof(Execution::AlgoState, IsOrderActive)))
                .store(_algoState.IsOrderActive.Raw(), std::memory_order_relaxed);
        }

    public:

        // Our quote with our own resting orders taken out of the book; while the book and our order states describe different
        // moments it holds the last quote they agreed on (see Spec.md). False while the instrument is not open or a side is empty.
        bool TryGetQuote(Data::Quote& quote); // Implemented inline in Context.hpp to avoid circular references

    private:
        Data::Quote _reconciledQuote{};             // the last quote from a book that showed all our orders' latest states
        bool _isReconciledQuoteValid = false;       // false until the first such quote, and again at every close

        // One order's resting level as the book shows it (quantity 0 when it rests nowhere: an IOC or a Done order); false while
        // the exchange has not answered its latest target or the book has not caught up with its state.
        bool TryGetActiveLevel(int32_t localArrayIndex, Tools::Timestamp bookExchangeTimestamp, Data::Side& side, Data::Level& level);
    };
}

//END_FILE HFT/Provider/Position.hpp