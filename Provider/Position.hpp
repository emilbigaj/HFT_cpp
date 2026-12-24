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
        Socket::SharedArrayEntry<Execution::AlgoState> _algoStateEntry;   // this client's row for the position; none (a null entry) for a ServerContext's positions, which never take an order
        Execution::AlgoState _algoState;                                  // this client's copy of that row; only the strategy thread writes it
        // Who owns this book's order slots: the client's id, or strategy 0 for server-wide rows.
        // The header's OrderId is not a sound source of identity (template rows carry ids before
        // any allocation), so the owner is fixed at construction, matching C#.
        const int32_t _clientId;

    public:
        Execution::AlgoStatus AlgoStatus() const { return _headerEntry.GetReadonlyRef().AlgoStatus; }

        // True while this strategy's algo may trade the instrument: neither its own switch nor the server's master is Stopped. Hot path: two byte reads.
        bool CanAlgoTrade() const;   // Implemented inline in Context.hpp: it asks the context

        Data::Instrument& Instrument;

        static constexpr std::string_view s_profitSeriesName = "Profit";       // a book's profit series; a root's and a contract's put their own name after it
        static constexpr std::string_view s_positionSeriesName = "Position";   // a root's and a contract's quantity series, followed by its name
        std::string ProfitSeriesName() const { return std::string(s_profitSeriesName) + " " + Instrument.ShortSymbol(); }       // its profit series, "Profit ES Dec26": its equity curve
        std::string PositionSeriesName() const { return std::string(s_positionSeriesName) + " " + Instrument.ShortSymbol(); }   // its quantity series, "Position ES Dec26"

        Position(Data::Instrument& instrument, Context& context, int32_t clientId);   // Implemented inline in Context.hpp: it looks up its header there

    private:
        // Context keys order rows by OrderId; build one whose GlobalIndex is (clientId, localIndex).
        ALWAYS_INLINE Execution::OrderId GetOrderId(int32_t localOrderIndex) const
        {
            return Execution::OrderId().ClientId(_clientId).LocalIndex(localOrderIndex);
        }

    public:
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
        void OnOrderDone(int32_t localOrderIndex) { SetOrderActive(localOrderIndex, false); }

        void OnOrderActive(int32_t localOrderIndex) { SetOrderActive(localOrderIndex, true); }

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
        // Marks one order slot working or not and stores the slots into the row, so the widget sees an order the server has not
        // answered yet. Hot path, strategy thread: one bit and one 8-byte store; no allocation.
        ALWAYS_INLINE void SetOrderActive(int32_t localOrderIndex, bool isActive)
        {
            if (isActive)
                _algoState.IsOrderActive.Set(localOrderIndex);
            else
                _algoState.IsOrderActive.Clear(localOrderIndex);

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
        bool TryGetActiveLevel(int32_t localOrderIndex, Tools::Timestamp bookExchangeTimestamp, Data::Side& side, Data::Level& level);
    };
}

//END_FILE HFT/Provider/Position.hpp