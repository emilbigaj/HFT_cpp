//BEGIN_FILE HFT/Provider/RiskLayer.hpp
#pragma once

#include <vector>

#include "Context.hpp"
#include "Order.hpp"
#include "RateLimit.hpp"
#include "Bitset.hpp"
#include "Tools.hpp"
#include <cmath>
#include <limits>
#include <iostream>

namespace Provider
{
// Which room RiskLayer::GetAbsAllowedOrderQuantity measures on each leg.
enum class RiskRoom : uint8_t
{
    Position,   // up to the risk limit's MaxPositionQuantity
    Fills,      // up to the risk limit's MaxFillsPerSession, both sides; algo orders only
    Reduce,     // toward flat and no further: a reduce-only switch's
};


// This class is not thread safe. Only one thread should ever use it.
class RiskLayer
{
private:
    // The server's context on the server, the client's own on a client: the WorkingRisk and RiskLimit rows checked are its own pool's.
    Provider::Context& _context;
    const bool _isServer;
    Socket::SharedArray<Execution::PositionHeader>& _positionHeaders;
    Socket::SharedArray<Execution::RiskLimit>& _riskLimits;
    Socket::SharedArray<Execution::WorkingRisk>& _workingRisks;
    // Per order row (Context::GetOrderRow): its in-flight quantities and worst case. Only this RiskLayer reads or writes them and
    // no other process needs them, so they live here, not in shared memory; allocated at startup, zero = nothing in flight.
    std::vector<Execution::OrderRisk> _orderRisks;
    // CLIENT-side only: the high-water mark of this client's own allocations. Valid there because
    // validation runs at send time on one thread, so validation order IS allocation order. The
    // server must NOT run this check: ids come from one per-client counter but travel on per-core-
    // group rings read by different threads, so two same-instant creates on different instruments
    // can legitimately arrive out of allocation order — the old per-client vector rejected the
    // slower one (ClientOrderIdOutOfOrder) and stopped the algo, nondeterministically.
    Execution::OrderId _maxClientOrderId;
    Execution::OrderRejectedSource _orderRejectedSource;

public:
    RiskLayer(Provider::Context& context, Execution::OrderRejectedSource orderRejectedSource)
    : _context(context), _isServer(dynamic_cast<Provider::ServerContext*>(&context) != nullptr), _positionHeaders(*context._positionHeaders), _riskLimits(*context._riskLimits),
      _workingRisks(*context._workingRisks), _orderRisks(static_cast<size_t>(context.OrderRowsCapacity())), _orderRejectedSource(orderRejectedSource)
    {
    }

private:
    ALWAYS_INLINE Execution::OrderRisk& GetOrderRisk(Execution::OrderId orderId)
    {
        // Why at: C#'s array checks its bounds, and a stray id's row may name any
        return _orderRisks.at(static_cast<size_t>(static_cast<uint32_t>(_context.GetOrderRow(orderId))));
    }

    // The position in this RiskLayer's own pool that an order books to: on the server the server's position in the instrument, on a client the strategy's.
    ALWAYS_INLINE const Execution::PositionHeader& GetRiskPositionHeader(Execution::OrderId orderId)
    {
        int32_t positionId = _isServer && !orderId.IsServerPosition() ? _context.GetStrategyPositionHeader(orderId.PositionId()).GetReadonlyRef().ServerPositionId : orderId.PositionId();
        return _positionHeaders[positionId].GetReadonlyRef();
    }

    // Its id in that pool.
    ALWAYS_INLINE int32_t GetRiskPositionId(const Execution::PositionHeader& positionHeader) const { return _isServer ? positionHeader.ServerPositionId : positionHeader.StrategyPositionId; }

    // The position one leg of the instrument reserves on, in the same pool: the spread's row names them; an outright is its own single leg.
    ALWAYS_INLINE int32_t GetLegPositionId(const Execution::PositionHeader& positionHeader, const Data::Instrument& instrument, size_t legIndex) const
    {
        return instrument.IsLegged() ? positionHeader.LegPositionIds.at(legIndex) : GetRiskPositionId(positionHeader);
    }

public:

    // A Create's sender and position: a client the server knows, a position it handed out (whose instrument and strategy it knows
    // then too), and an algo only on its own strategy's.
    ALWAYS_INLINE Tools::Bitset64 ValidatePosition(Execution::OrderId orderId, Data::Venue venue)
    {
        Tools::Bitset64 orderRejectedReasons;
        if (!_context.IsPositionAllocated(orderId))
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::PositionNotAllocated));
            return orderRejectedReasons;
        }
        if (!_context.ServerHeader().GetReadonlyRef().ClientIds[orderId.ClientId()])
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ClientIdNotAllocated));

        const Execution::PositionHeader& positionHeader = _context.GetPositionHeader(orderId).GetReadonlyRef();
        if (orderId.IsAlgoOrder() && positionHeader.StrategyId != orderId.ClientId())
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::StrategyIdIsWrong));
        if (orderId.IsAlgoOrder() && orderId.LocalArrayIndex() >= positionHeader.OrderRowCount)   // Why: past its block is another position's row
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ClientOrderIdIsWrong));

        // Session state IS the exchange's TradingStatus; Unknown counts as closed. The server must
        // publish each instrument's status at startup or nothing trades (see Spec.md).
        Data::Instrument& instrument = _context.GetInstrument(positionHeader.InstrumentId);
        if (!MaySend(instrument.Header().State.TradingStatus, venue, Execution::OrderTargetAction::Create))
            orderRejectedReasons.Set(static_cast<int32_t>(GetNotInSessionReason(instrument.Header())));
        return orderRejectedReasons;
    }

    // Whether this venue in this status takes this action: its row of TradingRules (see Spec.md "Trading status").
    ALWAYS_INLINE static bool MaySend(Data::TradingStatus tradingStatus, Data::Venue venue, Execution::OrderTargetAction orderTargetAction)
    {
        const Data::TradingRules& tradingRules = Data::TradingRules::s_tradingRulesByVenue[static_cast<uint8_t>(venue)];
        switch (orderTargetAction)
        {
            case Execution::OrderTargetAction::Create:
                return tradingRules.CanSendOrder(tradingStatus);
            case Execution::OrderTargetAction::Cancel:
                return tradingRules.CanCancelOrder(tradingStatus);
            default:
                return tradingRules.CanModifyOrder(tradingStatus);   // Replace and Reduce
        }
    }

    // How long after an instrument's status changes a session refusal counts as an order sent before the change was known (see Spec.md).
    static inline Tools::Duration NotInSessionInFlightWindow = Tools::Duration::FromSeconds(int64_t{1});

    // The reason a session refusal of this instrument carries: in flight within the window of its last status change, else NotInSession.
    ALWAYS_INLINE static Execution::OrderRejectedReason GetNotInSessionReason(const Data::InstrumentHeader& instrumentHeader)
    {
        bool isWithinWindow = Tools::Clock::Now() - instrumentHeader.State.TradingStatusTimestamp <= NotInSessionInFlightWindow;
        return isWithinWindow ? Execution::OrderRejectedReason::NotInSessionInFlight : Execution::OrderRejectedReason::NotInSession;
    }

    ALWAYS_INLINE Tools::Bitset64 ValidateCreate(const Execution::OrderTarget& orderTarget, const Execution::OrderState& orderState)
    {
        Tools::Bitset64 orderRejectedReasons;
        if (orderTarget.OrderHeader.Seq != 1)
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::SeqOutOfOrder));
        }

        // Client side only - see _maxClientOrderId. The server keeps OrderIndexIsBusy and the
        // amend/cancel header checks; a duplicate create cannot reach it anyway (the ring is
        // read-once, Recover() skips the backlog, a restarted client seeds higher generations).
        if (_orderRejectedSource == Execution::OrderRejectedSource::Client)
        {
            if (orderTarget.OrderHeader.OrderId <= _maxClientOrderId)
            {
                orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ClientOrderIdOutOfOrder));
            }
            else
            {
                _maxClientOrderId = orderTarget.OrderHeader.OrderId;
            }
        }

        if (orderState.OrderStateStatus == Execution::OrderStateStatus::Active)
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::OrderIndexIsBusy));
        }
        return orderRejectedReasons;
    }

    ALWAYS_INLINE Tools::Bitset64 ValidateOrderHeader(const Execution::OrderHeader& stateOrderHeader, const Execution::OrderHeader& targetOrderHeader)
    {
        // NOTE: since the ids moved inside ClientOrderId, the per-field checks below are implied by
        // ClientOrderId equality - they can only fire together with ClientOrderIdIsWrong. Kept as
        // harmless belt-and-braces, matching the C# implementation.
        Tools::Bitset64 orderRejectedReasons;
        if (targetOrderHeader.OrderId.IsAlgoOrder() && stateOrderHeader.OrderId.ClientId() != targetOrderHeader.OrderId.ClientId())
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ClientIdIsWrong));
        }
        if (stateOrderHeader.OrderId != targetOrderHeader.OrderId)
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ClientOrderIdIsWrong));
        }
        // Why this reason: a manual slot reused for another position, which is another instrument or another strategy's
        if (!stateOrderHeader.OrderId.IsSamePosition(targetOrderHeader.OrderId))
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::InstrumentIdIsWrong));
        }
        return orderRejectedReasons;
    }

private:
    // The single home of aggregate arithmetic - every hook and the validator commit go through it.
    // Aggregates are per LEG (an outright is its own single leg, weight +1). Applies an ORDER-unit
    // magnitude delta (negative = release) to each leg's side of exposure. legSide = orderSide *
    // sign(weight) - the sign is applied exactly ONCE, here; signing anywhere else squares it away
    // and drives the short aggregate positive (see Spec.md).
    ALWAYS_INLINE void ApplyWorstQuantityDelta(Execution::OrderId orderId, int32_t orderSideSign, int32_t magnitudeDelta)
    {
        if (magnitudeDelta == 0)
            return;

        const Execution::PositionHeader& positionHeader = GetRiskPositionHeader(orderId);
        Data::Instrument& instrument = _context.GetInstrument(positionHeader.InstrumentId);
        size_t legIndex = 0;
        for (const Data::InstrumentLeg& leg : instrument.Legs())
        {
            int32_t legSide = orderSideSign * ((leg.Weight > 0) - (leg.Weight < 0));
            int32_t legMagnitudeDelta = magnitudeDelta * std::abs(leg.Weight);
            // Seq-bumped (single writer: two release stores) so Read() sees an untorn row and the TCP mirror ships the change.
            Socket::SharedArrayEntry<Execution::WorkingRisk>& workingRiskEntry = _workingRisks[GetLegPositionId(positionHeader, instrument, legIndex++)];
            Execution::WorkingRisk& workingRisk = workingRiskEntry.GetRef();
            workingRiskEntry.AcquireLock();
            workingRisk.WorstWorkingLongQuantity += legSide > 0 ? legMagnitudeDelta : 0;
            workingRisk.WorstWorkingShortQuantity -= legSide < 0 ? legMagnitudeDelta : 0;
            workingRisk.WorstWorkingFills += orderId.IsAlgoOrder() ? legMagnitudeDelta : 0;
            workingRiskEntry.ReleaseLock();
        }
    }

public:
    ALWAYS_INLINE void OnOrderState(const Execution::OrderState& orderState)
    {
        // Expects the exchange to acknowledge before it trades: a marketable create or amend arrives as Acked,
        // then its fills. The Acked branch releases the old-to-new quantity change, the Done branch releases
        // the rest of what OrderRisk holds. An ack that rides inside a Fill or Done message is not seen here:
        // its quantity stays reserved until Done, which releases exactly what the order holds (see Spec.md
        // "Acceptance before trade").
        if (orderState.OrderStateReason == Execution::OrderStateReason::Acked)
        {
            Execution::OrderRisk& orderRisk = GetOrderRisk(orderState.OrderHeader.OrderId);
            Data::Side side = orderState.OrderProfile.Side();

            int32_t worstOrderQuantityBefore = orderRisk.GetAbsWorstOrderQuantity();
            orderRisk.Ack(orderState.OrderProfile.Quantity);
            int32_t worstOrderQuantityAfter = orderRisk.GetAbsWorstOrderQuantity();
            int32_t worstOrderQuantityDelta = worstOrderQuantityAfter - worstOrderQuantityBefore;

            ApplyWorstQuantityDelta(orderState.OrderHeader.OrderId, side == Data::Side::Buy ? 1 : -1, worstOrderQuantityDelta);
        }
        else if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
        {
            Execution::OrderRisk& orderRisk = GetOrderRisk(orderState.OrderHeader.OrderId);
            Data::Side side = orderState.OrderProfile.Side();

            int32_t worstOrderQuantity = orderRisk.GetAbsWorstOrderQuantity();
            int32_t released = worstOrderQuantity - std::abs(orderState.QuantityFilled);

            orderRisk = Execution::OrderRisk{};

            ApplyWorstQuantityDelta(orderState.OrderHeader.OrderId, side == Data::Side::Buy ? 1 : -1, -released);
        }
    }

    // Every fill moves Position; only an algo order's counts toward the session's fills, and only an outright fill of an order this RiskLayer reserved releases one.
    // Raw fill quantity, NOT a state delta: per-fill releases + the Done remainder telescope to
    // exactly the reserved worst, per leg. A leg fill IS an outright fill - its OrderId carries the
    // leg's position, whose single self-leg releases the leg's own reservation directly.
    ALWAYS_INLINE void OnFill(const Execution::Fill& fill, bool isReserved = true)
    {
        const Execution::PositionHeader& positionHeader = GetRiskPositionHeader(fill.OrderHeader.OrderId);
        Socket::SharedArrayEntry<Execution::WorkingRisk>& workingRiskEntry = _workingRisks[GetRiskPositionId(positionHeader)];
        Execution::WorkingRisk& workingRisk = workingRiskEntry.GetRef();
        workingRiskEntry.AcquireLock();
        workingRisk.Position += fill.Quantity;
        workingRisk.FillsThisSession += fill.OrderHeader.OrderId.IsAlgoOrder() ? std::abs(fill.Quantity) : 0;
        workingRiskEntry.ReleaseLock();

        // A legged instrument's own fill is accounting only (volume/position view on the spread row); risk lives on the
        // legs, so releasing it here would double-release the legs the leg fills already covered. Risk is an outright concept.
        if (!isReserved || _context.GetInstrument(positionHeader.InstrumentId).IsLegged())
            return;

        ApplyWorstQuantityDelta(fill.OrderHeader.OrderId, fill.Sign(), -std::abs(fill.Quantity));
    }

    ALWAYS_INLINE void OnOrderRejected(const Execution::OrderRejected& orderRejected)
    {
        // Nothing to release: a reject from this side never reserved anything here, and a cancel never reserves.
        if (orderRejected.OrderRejectedSource == _orderRejectedSource || orderRejected.OrderTargetAction == Execution::OrderTargetAction::Cancel)
            return;

        Execution::OrderRisk& orderRisk = GetOrderRisk(orderRejected.OrderHeader.OrderId);
        Data::Side side = orderRejected.OrderProfile.Side();

        int32_t worstOrderQuantityBefore = orderRisk.GetAbsWorstOrderQuantity();
        orderRisk.Reject(orderRejected.OrderProfile.Quantity);
        int32_t worstOrderQuantityAfter = orderRisk.GetAbsWorstOrderQuantity();
        int32_t worstOrderQuantityDelta = worstOrderQuantityAfter - worstOrderQuantityBefore;

        ApplyWorstQuantityDelta(orderRejected.OrderHeader.OrderId, side == Data::Side::Buy ? 1 : -1, worstOrderQuantityDelta);
    }

    // The largest |order quantity| (filled included) this order may carry and still pass one limit: its current worst plus the
    // room left on every leg, the position's, (algo orders only) the session's fills', where every working algo lot on both sides
    // may fill, or a reduce-only switch's, toward a flat position. Past the limit ValidateOrder lets it keep its worst (a cut always
    // passes); isWithinLimit cuts it back to what fits the limit instead, which the server always accepts (see Spec.md).
    ALWAYS_INLINE int32_t GetAbsAllowedOrderQuantity(const Execution::OrderTarget& orderTarget, RiskRoom riskRoom, bool isWithinLimit = false)
    {
        // A Create's row still holds the previous order's values until ValidateOrder resets it.
        int32_t worstOrderQuantity = orderTarget.OrderTargetAction == Execution::OrderTargetAction::Create ? 0
            : GetOrderRisk(orderTarget.OrderHeader.OrderId).GetAbsWorstOrderQuantity();
        int32_t sign = orderTarget.OrderProfile.Sign();
        int64_t absAllowedOrderQuantity = std::numeric_limits<int32_t>::max();

        const Execution::PositionHeader& positionHeader = GetRiskPositionHeader(orderTarget.OrderHeader.OrderId);
        Data::Instrument& instrument = _context.GetInstrument(positionHeader.InstrumentId);
        size_t legIndex = 0;
        for (const Data::InstrumentLeg& leg : instrument.Legs())
        {
            // legSide = orderSide * sign(weight), as in ApplyWorstQuantityDelta: a buy calendar reserves the back leg SHORT.
            int32_t legSide = sign * ((leg.Weight > 0) - (leg.Weight < 0));
            int32_t legPositionId = GetLegPositionId(positionHeader, instrument, legIndex++);
            const Execution::RiskLimit& riskLimit = _riskLimits[legPositionId].GetReadonlyRef();
            const Execution::WorkingRisk& workingRisk = _workingRisks[legPositionId].GetReadonlyRef();
            int64_t room = riskRoom == RiskRoom::Fills ? static_cast<int64_t>(riskLimit.MaxFillsPerSession) - workingRisk.FillsThisSession - workingRisk.WorstWorkingFills
                : riskRoom == RiskRoom::Position ? (legSide > 0 ? static_cast<int64_t>(riskLimit.MaxPositionQuantity) - workingRisk.Position - workingRisk.WorstWorkingLongQuantity
                    : static_cast<int64_t>(riskLimit.MaxPositionQuantity) + workingRisk.Position + workingRisk.WorstWorkingShortQuantity)
                : legSide > 0 ? static_cast<int64_t>(std::max(-workingRisk.Position, 0)) - workingRisk.WorstWorkingLongQuantity
                : static_cast<int64_t>(std::max(workingRisk.Position, 0)) + workingRisk.WorstWorkingShortQuantity;
            // Past the limit nothing may grow: keep the worst, or within the limit cut by the overshoot rounded up to whole orders.
            int64_t absWeight = std::abs(leg.Weight);
            int64_t roomOrderQuantity = room >= 0 ? room / absWeight : isWithinLimit ? -((absWeight - 1 - room) / absWeight) : 0;
            absAllowedOrderQuantity = std::min(absAllowedOrderQuantity, worstOrderQuantity + roomOrderQuantity);
        }
        return static_cast<int32_t>(absAllowedOrderQuantity);
    }

    // ValidateOrder's position, fills and reduce-only checks: what TryAdd would add must fit that room on every leg.
    ALWAYS_INLINE bool IsWithinRiskLimit(const Execution::OrderTarget& orderTarget, RiskRoom riskRoom)
    {
        return std::abs(orderTarget.OrderProfile.Quantity) <= GetAbsAllowedOrderQuantity(orderTarget, riskRoom);
    }

private:
    // An algo order that may only take its position toward flat. Why the copies differ: a client's room is its strategy's own position,
    // which either switch reduces; the server's is the firm's, which only the master governs (see Spec.md "Algo stop"). Hot path: byte reads.
    ALWAYS_INLINE bool IsReduceOnly(const Execution::OrderTarget& orderTarget)
    {
        Execution::OrderId orderId = orderTarget.OrderHeader.OrderId;
        return orderId.IsAlgoOrder() && (_orderRejectedSource == Execution::OrderRejectedSource::Server
            ? GetRiskPositionHeader(orderId).AlgoStatus == Execution::AlgoStatus::ReduceOnly
            : _context.IsAlgoReduceOnly(orderId.PositionId()));
    }

public:
    // An algo client took a position: its working risk starts from the position it holds, and its fills count starts again at each
    // close of the instrument. A GUI's client holds none. Startup.
    void OnPosition(Provider::Position& position)
    {
        // RiskLayer starts from this strategy's own position, every process: the region can outlive one (the GUI maps it).
        int32_t instrumentId = position.Instrument.InstrumentId;
        _context.GetWorkingRisk(instrumentId).Write(Execution::WorkingRisk{ .Position = _context.GetPositionHeader(instrumentId).GetReadonlyRef().Quantity });

        // The instrument raises it only when its status changes (Instrument::OnTradingStatusUpdate). One slot, not C#'s multicast
        // event: only RiskLayer sets it (C# strategies add their own handlers; C++ has none), and Client clears it on Dispose
        position.Instrument.TradingStatusUpdateEvent = [this](const Data::TradingStatusUpdate& tradingStatusUpdate) { OnTradingStatusUpdate(tradingStatusUpdate); };
    }

    // An algo client's subscription to each of its instruments' status: as on the server, the close starts its fills count again.
    void OnTradingStatusUpdate(const Data::TradingStatusUpdate& tradingStatusUpdate)
    {
        if (Data::TradingStatuses::IsClosed(tradingStatusUpdate.TradingStatus))
            OnSessionClosed(tradingStatusUpdate.TickHeader.InstrumentId);
    }

    // The instrument's session closed: its fills count starts again, as message efficiency's day does. The WorkingRisk row's writer only.
    void OnSessionClosed(int32_t instrumentId)
    {
        int32_t positionId = _context.GetPositionId(instrumentId);
        if (positionId < 0)
            return;   // an instrument only read: no position, no count
        Socket::SharedArrayEntry<Execution::WorkingRisk>& workingRiskEntry = _workingRisks[positionId];
        workingRiskEntry.AcquireLock();
        workingRiskEntry.GetRef().FillsThisSession = 0;
        workingRiskEntry.ReleaseLock();
    }

    // Lowers a create or amend to the largest quantity within the limits, which ValidateOrder accepts here and on the server
    // whatever the server has read since; false when nothing workable fits.
    bool TryClipToRiskLimit(Execution::OrderTarget& orderTarget)
    {
        Execution::OrderId orderId = orderTarget.OrderHeader.OrderId;
        // An amend with 29 targets already in flight would be refused (TooManyActiveTargets): nothing fits until an ack frees one.
        if (orderTarget.OrderTargetAction != Execution::OrderTargetAction::Create && GetOrderRisk(orderId).IsFull())
            return false;
        const Execution::OrderState& orderState = _context.GetOrderState(orderId).GetReadonlyRef();
        int32_t absQuantityFilled = orderTarget.OrderTargetAction != Execution::OrderTargetAction::Create && orderState.OrderHeader.OrderId == orderId ? std::abs(orderState.QuantityFilled) : 0;

        // Position room, TryAdd's cap, and the per-order limit ValidateOrder applies to the working quantity on each leg.
        int64_t absAllowedOrderQuantity = std::min<int64_t>(std::min(GetAbsAllowedOrderQuantity(orderTarget, RiskRoom::Position, true), GetAbsAllowedOrderQuantity(orderTarget, RiskRoom::Fills, true)), Execution::OrderRisk::MaxOrderQuantity);
        if (IsReduceOnly(orderTarget))
            absAllowedOrderQuantity = std::min<int64_t>(absAllowedOrderQuantity, GetAbsAllowedOrderQuantity(orderTarget, RiskRoom::Reduce, true));
        const Execution::PositionHeader& positionHeader = GetRiskPositionHeader(orderId);
        Data::Instrument& instrument = _context.GetInstrument(positionHeader.InstrumentId);
        size_t legIndex = 0;
        for (const Data::InstrumentLeg& leg : instrument.Legs())
            absAllowedOrderQuantity = std::min<int64_t>(absAllowedOrderQuantity, absQuantityFilled + static_cast<int64_t>(_riskLimits[GetLegPositionId(positionHeader, instrument, legIndex++)].GetReadonlyRef().MaxOrderQuantity) / std::abs(leg.Weight));

        // Nothing left to work: an amend down to the filled quantity would be a cancel.
        if (absAllowedOrderQuantity <= absQuantityFilled)
            return false;
        if (std::abs(orderTarget.OrderProfile.Quantity) > absAllowedOrderQuantity)
            orderTarget.OrderProfile.Quantity = orderTarget.OrderProfile.Sign() * static_cast<int32_t>(absAllowedOrderQuantity);
        return true;
    }

    ALWAYS_INLINE bool ValidateOrder(const Execution::OrderTarget& orderTarget, Tools::Bitset64& orderRejectedReasons)
    {
        orderRejectedReasons.ClearAll();
        try
        {
            // 1. The order's rows
            Execution::OrderId orderId = orderTarget.OrderHeader.OrderId;
            const Execution::OrderTarget& existingTarget = _context.GetOrderTarget(orderId).GetReadonlyRef();
            const Execution::OrderState& orderState = _context.GetOrderState(orderId).GetReadonlyRef();

            // 3. Validate Creation Logic
            if (orderTarget.OrderTargetAction == Execution::OrderTargetAction::Create) // check slot is vacant
            {
                orderRejectedReasons = ValidatePosition(orderId, orderTarget.Venue);
                if (!orderRejectedReasons.IsEmpty())
                {
                    return false;
                }

                orderRejectedReasons = ValidateCreate(orderTarget, orderState);
                if (!orderRejectedReasons.IsEmpty())
                {
                    return false;
                }
            }
            else
            {
                bool isReduceOrReplace = orderTarget.OrderTargetAction == Execution::OrderTargetAction::Replace || orderTarget.OrderTargetAction == Execution::OrderTargetAction::Reduce;

                if (_orderRejectedSource == Execution::OrderRejectedSource::Server)
                {
                    orderRejectedReasons = ValidateOrderHeader(orderState.OrderHeader, orderTarget.OrderHeader);
                    if (!orderRejectedReasons.IsEmpty())
                    {
                        return false;
                    }

                    if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::StateIsDone));

                    if (isReduceOrReplace && orderState.OrderHeader.Seq + 1 == orderTarget.OrderHeader.Seq && orderState.OrderProfile == orderTarget.OrderProfile)
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TargetIsActive));

                    if (existingTarget.OrderHeader.Seq > orderTarget.OrderHeader.Seq)
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TargetIsStale));

                    if (isReduceOrReplace && orderState.OrderProfile.Side() != orderTarget.OrderProfile.Side())
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::SideNotValid));
                }

                if (_orderRejectedSource == Execution::OrderRejectedSource::Client)
                {
                    orderRejectedReasons = ValidateOrderHeader(existingTarget.OrderHeader, orderTarget.OrderHeader);
                    if (!orderRejectedReasons.IsEmpty())
                    {
                        return false;
                    }

                    if (orderState.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId) // state == target ??
                    {
                        if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
                            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::StateIsDone));
                        if (isReduceOrReplace && existingTarget.OrderTargetStatus == Execution::OrderStateStatus::Done && orderState.OrderProfile == orderTarget.OrderProfile)
                            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TargetIsActive));
                    }

                    if (existingTarget.OrderHeader.Seq >= orderTarget.OrderHeader.Seq)
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::SeqOutOfOrder));

                    if (existingTarget.OrderTargetStatus == Execution::OrderStateStatus::Active) // lastTarget = newTarget ??
                    {
                        if (isReduceOrReplace && existingTarget.OrderProfile == orderTarget.OrderProfile)
                            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TargetIsActive));

                        // An in-flight amend whose total is at or below the reported fills leaves the
                        // venue nothing to work (CME leaves-0 semantics): it will be CANCELLED, not
                        // rejected, so follow-ups must bounce here instead of chasing a dead order.
                        // The generation guard is essential - on a recycled slot with a create in
                        // flight, the state row still holds the PREVIOUS order's fills, which must
                        // not condemn the new order.
                        bool existingTargetWillCancel = existingTarget.OrderHeader.OrderId == orderState.OrderHeader.OrderId
                            && existingTarget.OrderProfile.Sign() * (existingTarget.OrderProfile.Quantity - orderState.QuantityFilled) <= 0;
                        if (existingTarget.OrderTargetAction == Execution::OrderTargetAction::Cancel || existingTargetWillCancel)
                            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::CancelIsActive));
                    }

                    if (isReduceOrReplace && existingTarget.OrderProfile.Side() != orderTarget.OrderProfile.Side())
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::SideNotValid));
                }
            }

            // Why both switches: the strategy's own, and the server's master for the instrument (see Spec.md "Algo stop")
            bool isCancel = orderTarget.OrderTargetAction == Execution::OrderTargetAction::Cancel;
            if (!isCancel && orderId.IsAlgoOrder() && !_context.CanAlgoTrade(orderId.PositionId()))
            {
                orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::AlgoIsStopped));
                return false;
            }

            // The client checks only its own algo orders: a manual order's position sits on another strategy's row.
            if (_orderRejectedSource == Execution::OrderRejectedSource::Client && !orderId.IsAlgoOrder())
                return orderRejectedReasons.IsEmpty();

            if (!orderRejectedReasons.IsEmpty())
                return false;

            const Execution::PositionHeader& positionHeader = GetRiskPositionHeader(orderId);
            Data::Instrument& instrument = _context.GetInstrument(positionHeader.InstrumentId);

            // Order-entry throttle, one rolling window per CoreGroup (a CoreGroup maps to an iLink
            // session, which is the scope CME throttles). One combined window sized at the tighter
            // line can never breach either exchange line, and what it costs is create and amend
            // throughput while cancels are flying. Plain ref, no seq bump - the CoreGroup thread
            // owns the row.
            if (_orderRejectedSource == Execution::OrderRejectedSource::Server)
            {
                Execution::RollingRateLimit& rollingRateLimit = _context.GetRateLimit(instrument.Header().State.CoreGroupId).GetRef();

                // A cancel, or a reduce that really is one against the order's current state, is counted but never refused:
                // both only take risk off. A reduce that can't be verified (one behind an unacked replace) is throttled like any amend.
                bool isReduce = orderTarget.OrderTargetAction == Execution::OrderTargetAction::Reduce && orderTarget.OrderProfile.IsReduceOf(orderState.OrderProfile);
                if (isCancel || isReduce)
                {
                    rollingRateLimit.SendOrder(Tools::Clock::Now());
                }
                else if (!rollingRateLimit.TrySendOrder(Tools::Clock::Now()))
                {
                    orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TooManyOrdersPerSecond));
                    return false;
                }
            }

            // 10. RISK LIMITS - per LEG (an outright is the 1-leg degenerate case).
            // Only check risk on Create, Replace or Reduce
            if (!isCancel)
            {

                int32_t quantityFilled = orderState.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId ? orderState.QuantityFilled : 0;
                int32_t workingQuantity = orderTarget.OrderProfile.Quantity - quantityFilled;

                // Why first: a reduce-only refusal is discarded, so an order the switch stops never stops its algo for another reason
                if (IsReduceOnly(orderTarget) && !IsWithinRiskLimit(orderTarget, RiskRoom::Reduce))
                {
                    orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::PositionNotReduced));
                    return false;
                }

                // Max order quantity per leg, in LEG units - before TryAdd, so rejects need no back-out.
                size_t legIndex = 0;
                for (const Data::InstrumentLeg& leg : instrument.Legs())
                {
                    if (std::abs(workingQuantity * leg.Weight) > _riskLimits[GetLegPositionId(positionHeader, instrument, legIndex++)].GetReadonlyRef().MaxOrderQuantity)
                    {
                        orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::QuantityExceedsRiskLimit));
                        return false;
                    }
                }

                // Phase 1 - pure: check every leg, write nothing.
                if (!IsWithinRiskLimit(orderTarget, RiskRoom::Position))
                {
                    orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::PositionExceedsRiskLimit));
                    return false;
                }
                // Why algo only: a manual order is how an operator exits an algo that used up the fills, so it must never be refused for them
                if (orderTarget.OrderHeader.OrderId.IsAlgoOrder() && !IsWithinRiskLimit(orderTarget, RiskRoom::Fills))
                {
                    orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::TooManyFillsPerSession));
                    return false;
                }

                Execution::OrderRisk& orderRisk = GetOrderRisk(orderTarget.OrderHeader.OrderId);

                // A slot's row may hold a previous order's, or a previous process's: a Create always starts it empty.
                if (orderTarget.OrderTargetAction == Execution::OrderTargetAction::Create)
                    orderRisk = Execution::OrderRisk{};

                // Phase 2 - commit through the same arithmetic the release hooks use. Single-writer:
                // nothing can change between the phases, so check-then-apply is atomic by ownership.
                int32_t worstOrderQuantityBefore = orderRisk.GetAbsWorstOrderQuantity();
                Execution::OrderRejectedReason reason = Execution::OrderRejectedReason::Unknown;
                if (!orderRisk.TryAdd(orderTarget.OrderProfile.Quantity, reason))
                {
                    orderRejectedReasons.Set(static_cast<int32_t>(reason));
                    return false;
                }
                int32_t worstMagnitudeDelta = orderRisk.GetAbsWorstOrderQuantity() - worstOrderQuantityBefore;
                ApplyWorstQuantityDelta(orderTarget.OrderHeader.OrderId, orderTarget.OrderProfile.Sign(), worstMagnitudeDelta);
            }
        }
        // As C#'s catch (Exception): every throw refuses the order, and is printed to stdout
        catch (const std::exception& ex)
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ExceptionThrownByRiskLayer));
            std::cout << "Exception in RiskLayer: " << Tools::GetTypeName(typeid(ex)) << ": " << ex.what() << std::endl;
        }
        catch (...)
        {
            orderRejectedReasons.Set(static_cast<int32_t>(Execution::OrderRejectedReason::ExceptionThrownByRiskLayer));
            std::cout << "Exception in RiskLayer: unknown exception" << std::endl;
        }

        return orderRejectedReasons.IsEmpty();
    }
};

}