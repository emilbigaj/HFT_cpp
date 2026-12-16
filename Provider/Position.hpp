//BEGIN_FILE HFT/Provider/Position.hpp
#pragma once

#include <cmath>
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
        Tools::Bitset64 _isOrderActive;
        // Who owns this book's order slots: the client's id, or strategy 0 for server-wide rows.
        // The header's OrderId is not a sound source of identity (template rows carry ids before
        // any allocation), so the owner is fixed at construction, matching C#.
        const int32_t _clientId;

    public:
        Data::Instrument& Instrument;

        Position(Data::Instrument& instrument, Socket::SharedArrayEntry<Execution::PositionHeader> headerEntry, Context& context, int32_t clientId)
            : _context(context), _headerEntry(headerEntry), _isOrderActive(0), _clientId(clientId), Instrument(instrument)
        {
        }

    private:
        // Context keys order rows by OrderId; build one whose GlobalIndex is (clientId, localIndex).
        ALWAYS_INLINE Execution::OrderId GetOrderId(int32_t localOrderIndex) const
        {
            return Execution::OrderId().ClientId(_clientId).LocalIndex(localOrderIndex);
        }

    public:
        const Execution::PositionHeader& Header() { return _headerEntry.GetReadonlyRef(); }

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

    private:
        Execution::PositionHeader _lastPositionHeader = {};

    public:
        void OnOrderDone(int32_t localOrderIndex)
        {
            _isOrderActive.Clear(localOrderIndex);
        }

        void OnOrderActive(int32_t localOrderIndex)
        {
            _isOrderActive.Set(localOrderIndex);
        }

        Tools::Bitset64 IsOrderActive() const { return _isOrderActive; }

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