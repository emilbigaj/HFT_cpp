//BEGIN_FILE HFT/Provider/Client.hpp
#pragma once

#include "Allocate.hpp"
#include "Bitset.hpp"
#include "Context.hpp"
#include "Instrument.hpp"
#include "Latency.hpp"
#include "Socket.hpp"
#include "Order.hpp"
#include "OrderIdAllocator.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"
#include <cstdint>
#include <cstring>
#include <functional>
#include <thread>
#include <chrono>
#include <span>
#include <vector>
#include "RiskLayer.hpp"


namespace Provider
{

class Client
{
public:
    const std::filesystem::path ClientName;
    const std::filesystem::path ServerName;

    uint64_t States = 0;
    uint64_t Rejections = 0;
    uint64_t Targets = 0;
private:
    Socket::ClientSocket _socket;
    Tools::Bitset64 _isOrderActive;
public:
    // A Create needs one of this client's 64 order slots; a slot frees only on its order's Done (a Create refused here never keeps one).
    bool HasFreeOrderSlot() const { return !_isOrderActive.IsFull(); }
private:
    // Per local slot: the last seq whose ack RiskLayer applied, so an echoed state is not applied twice.
    int32_t _ackedSeqs[64] = {};
    bool _isDisposed = false;

    // CoreGroupIds of the instruments this client has allocated => which execution channels ReadSocket drains.
    Tools::Bitset64 _coreGroupIds;
    Tools::Bitset64 _positionIds;   // the positions GetPosition has set up in this process; a position id is its instrument's id
    Execution::CMEGetWeightedMessage _cmeGetWeightedMessage;
    // Instruments touched in phase 1 of the current ReadSocket pass; phase 2 pops them (ascending
    // id, books before positions) and raises once per changed object on the final state.
    Tools::Bitset64 _dirtyBooks = Tools::Bitset64(0ULL);
    Tools::Bitset64 _dirtyPositions = Tools::Bitset64(0ULL);

    int32_t OnClientAllocated(const Provider::AllocateClient& allocate)
    {
        return allocate.ClientId;
    }

public:

    const int32_t ClientId;

private:
    // Once connected, the server holds this name's socket open and answers no second connect under it until it closes: a throw
    // later in construction must close it, or a retry in the same process is refused AlreadyConnected (see Spec.md "Remote workspaces").
    // Declared right after ClientId, so on such a throw it is destroyed before the socket and closes it.
    struct CloseOnThrow
    {
        Socket::ClientSocket& Owner;
        bool IsConstructed = false;

        ~CloseOnThrow()
        {
            if (IsConstructed)
                return;
            Owner.Close();
            Owner.Dispose();
        }
    } _closeOnThrow;

public:
    Provider::ClientContext ClientContext;

private:
    const int32_t _serverProcessId;   // the server this client connected to; a restarted server posts another

public:
    /// True while the server this client connected to is running and still owns the header; false once it has stopped or been
    /// replaced (see C# Spec.md "A strategy ends when its server goes").
    bool IsServerAlive() { return Tools::IsProcessAlive(_serverProcessId) && ClientContext.ServerHeader().GetReadonlyRef().ServerProcessId == _serverProcessId; }

private:
    // Bound to ClientContext: a client's WorkingRisks are its own rows; its OrderRisk rows live in the RiskLayer itself.
    Provider::RiskLayer _riskLayer;
    // Per-instrument broadcast ring readers (live deltas + trades), indexed by instrumentId.
    std::vector<std::unique_ptr<Socket::ReadOnlySocket>> _instrumentData;

public:
    std::function<void(const Execution::OrderRejected&)> OrderRejected;
    std::function<void(const Execution::OrderState&)> OrderState;
    std::function<void(const Execution::OrderTarget&)> OrderTarget;
    std::function<void(const Execution::Fill&)> Fill;
    std::function<void(const Execution::PositionHeader&)> PositionHeader;
    std::function<void(Data::Instrument&)> Instrument;

private:
    // Why: an algo starts each simulation run with an empty audit; a GUI never touches audit files (it can restart within a run) and
    // creates no folder before the server accepts its name: a desk's first try is refused RemoteDesk, its ClientContext makes the folder.
    // C++ models only C#'s AlgoClient. Runs before the socket is built, as C#'s. Returns the client's path for the socket.
    static const std::filesystem::path& WipeSimulationAudit(const std::filesystem::path& clientName)
    {
        std::filesystem::path auditDirectoryPath = Provider::Context::GetAuditDirectoryPath(clientName);
        if (Tools::Clock::Mode() == Tools::ClockMode::Simulation && std::filesystem::is_directory(auditDirectoryPath))
        {
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(auditDirectoryPath))
            {
                if (entry.is_regular_file())
                    std::filesystem::remove(entry.path());
            }
        }
        return clientName;
    }

public:
    Client(const std::string& clientName, const std::string& serverName)
        : ClientName(Provider::ClientContext::GetDirectoryPath(clientName)),
          ServerName(Provider::ServerContext::GetDirectoryPath(serverName)),
          // Channel 0 is admin; channels 1..7 are per-CoreGroupId execution channels, the same eight on every ring (see SocketChannel).
          _socket(WipeSimulationAudit(ClientName), ServerName, Socket::SocketChannel::ChannelLengths, Socket::SocketChannel::ChannelLengths),
          _isOrderActive(0ULL),
          ClientId(_socket.Connect()),
          _closeOnThrow{ _socket },
          ClientContext(ClientName, ServerName, Tools::Access::Write),
          _serverProcessId(ClientContext.ServerHeader().GetReadonlyRef().ServerProcessId),
          _riskLayer(ClientContext, Execution::OrderRejectedSource::Client)
    {
        _instrumentData.resize(static_cast<size_t>(ClientContext.ServerHeader().GetReadonlyRef().InstrumentIds.Length()));
        ExchangeTimestamp = Tools::Clock::UtcNow();
        NicTimestamp = Tools::Clock::UtcNow();

        // The server admitted this process only once every previous order was Done (Server::IsClientReady): skip what is queued for them.
        _socket.Recover();
        _closeOnThrow.IsConstructed = true;
    }

    // Blocking read of the admin channel (0) until a message arrives: the server's reply to an AllocateInstrument
    // (GetInstrument) or an AllocatePosition (GetPosition).
    std::span<const uint8_t> ReadAdmin()
    {
        std::span<const uint8_t> rdst;
        while (_socket.TryRead(Socket::SocketChannel::Admin, rdst) != Socket::ReadStatus::New)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return rdst;
    }

    // One strategy run per pass (2026-09-14 report): phase 1 folds everything queued into the
    // images and fires only per-message consumers; phase 2 raises once per changed object on the
    // final state - three deltas on one ring mean ONE QuoteChanged, not three, and never on a
    // state the next message in the same buffer had already superseded.
    void ReadSocket()
    {
        // Phase 1: fold, mark, no strategy callbacks. Execution channels drain UNBOUNDED - they
        // are low volume and are the truth for positions; a fill left behind would mean acting on
        // a stale position, which is worse than acting late.
        std::span<const uint8_t> rdst;
        Tools::Bitset64 coreGroupIds = _coreGroupIds;
        int32_t coreGroupId = 0;
        while (coreGroupIds.TryPopLowest(coreGroupId))
        {
            while (true)
            {
                {
                    Tools::Latency latency(Tools::CallId::ClientReadExecution);
                    if (_socket.TryRead(coreGroupId, rdst) != Socket::ReadStatus::New)
                    {
                        latency.Cancel();
                        break;
                    }
                }
                OnSocketMessage(rdst);
            }
        }

        Tools::Bitset64 instrumentIds = ClientContext.InstrumentIds();
        int32_t instrumentId = 0;
        while (instrumentIds.TryPopLowest(instrumentId))
        {
            PumpInstrumentData(instrumentId);
        }

        // Phase 2: once per changed object, books first then positions, ascending instrument id.
        int32_t dirtyInstrumentId = 0;
        while (_dirtyBooks.TryPopLowest(dirtyInstrumentId))
            ClientContext.GetInstrument(dirtyInstrumentId).RaiseChanged();
        while (_dirtyPositions.TryPopLowest(dirtyInstrumentId))
            ClientContext.GetPosition(dirtyInstrumentId).RaiseChanged();
    }

    Data::Instrument& GetInstrument(int32_t instrumentHeaderId)
    {
        int32_t instrumentId = -1;
        if (ClientContext.TryGetInstrumentId(instrumentHeaderId, instrumentId) && _instrumentData[static_cast<size_t>(instrumentId)])
            return ClientContext.GetInstrument(instrumentId); // already attached + seeded

        // Legged header => onboard the legs first through this same entry (admin round-trip each,
        // if needed). The early-return above makes it exactly-once: rolling with a spread whose
        // leg is already traded onboards nothing twice. Header-based - the instrument may not
        // exist yet - and runs on the allocated-but-not-onboarded path too.
        if (ClientContext.GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef().Definition.InstrumentType == Data::InstrumentType::Spread)
        {
            Data::LeggedHeader leggedHeader = ClientContext.GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef().AsLegged();
            // Only a two-leg +1/-1 calendar is modelled (Spread builds its risk legs that way); refused here so the request never reaches the server.
            if (leggedHeader.LegCount != 2 || std::abs(leggedHeader.Leg0.Weight) != 1 || leggedHeader.Leg0.Weight != -leggedHeader.Leg1.Weight)
                throw std::logic_error("Spread " + std::to_string(instrumentHeaderId) + ": only a two-leg +1/-1 calendar is supported");
            for (const Data::LegHeader& legHeader : leggedHeader.Legs())
                GetInstrument(legHeader.InstrumentHeaderId);
        }

        if (!ClientContext.TryGetInstrumentId(instrumentHeaderId, instrumentId))
        {
            const Data::InstrumentHeader& instrumentHeader = ClientContext.GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef();
            Provider::AllocateInstrument allocateInstrument
            {
                .Header = Data::Header<Provider::AllocateType>(Provider::AllocateType::Instrument),
                .ClientId = ClientId,
                .InstrumentHeaderId = instrumentHeaderId,
                .InstrumentId = -1,
                .Symbol = instrumentHeader.Symbology()->ToString()
            };

            _socket.Write(Socket::SocketChannel::Admin, allocateInstrument);
            std::span<const uint8_t> rdst = ReadAdmin();

            allocateInstrument = *reinterpret_cast<const Provider::AllocateInstrument*>(rdst.data());
            instrumentId = allocateInstrument.InstrumentId;
            if (instrumentId < 0)
                throw std::logic_error("Client.GetInstrument: " + allocateInstrument.Symbol.ToString() + " refused by server " + ServerName.filename().string() + "; see the server's log for why");
        }

        return OnInstrumentAllocated(instrumentId);
    }

private:
    Data::Instrument& OnInstrumentAllocated(int32_t instrumentId)
    {
        Data::Instrument& instrument = ClientContext.GetInstrument(instrumentId);
        OpenInstrumentDataSocket(instrumentId, instrument.Symbol());
        if (Instrument)
            Instrument(instrument);
        return instrument;
    }

public:

    /// This client's position in an instrument it got with GetInstrument. The first time, the server allocates it (the position,
    /// risk-limit and working-risk rows, and the instrument's execution channel); until then the instrument is data only and an
    /// order on it is refused. A spread's legs first. Blocks on the admin echo: startup or a roll, never the hot path.
    Provider::Position& GetPosition(int32_t instrumentId)
    {
        if (_positionIds[instrumentId])
            return ClientContext.GetPosition(instrumentId);

        Data::Instrument& instrument = ClientContext.GetInstrument(instrumentId);
        if (instrument.Header().Definition.InstrumentType == Data::InstrumentType::Spread)
        {
            Data::LeggedHeader leggedHeader = ClientContext.GetInstrumentHeader(instrument.Header().State.InstrumentHeaderId).GetReadonlyRef().AsLegged();
            for (const Data::LegHeader& legHeader : leggedHeader.Legs())
                GetPosition(ClientContext.GetInstrumentHeader(legHeader.InstrumentHeaderId).GetReadonlyRef().State.InstrumentId);
        }

        if (!ClientContext.PositionIds()[instrumentId])
        {
            Provider::AllocatePosition allocatePosition;
            allocatePosition.ClientId = ClientId;
            allocatePosition.InstrumentHeaderId = instrument.Header().State.InstrumentHeaderId;
            allocatePosition.InstrumentId = instrumentId;
            _socket.Write(Socket::SocketChannel::Admin, allocatePosition);
            if (reinterpret_cast<const Provider::AllocatePosition*>(ReadAdmin().data())->InstrumentId < 0)
                throw std::logic_error("Client.GetPosition: " + instrument.Symbol() + " refused by server " + ServerName.filename().string() + "; see the server's log for why");
        }
        return OnPositionAllocated(instrument);
    }

private:
    Provider::Position& OnPositionAllocated(Data::Instrument& instrument)
    {
        int32_t instrumentId = instrument.InstrumentId;
        Provider::Position& position = ClientContext.GetPosition(instrumentId);
        _riskLayer.OnPosition(position, /*isAlgoClient*/ true);   // C++ models only C#'s AlgoClient
        _coreGroupIds.Set(instrument.Header().State.CoreGroupId);
        _positionIds.Set(instrumentId);
        return position;
    }

public:

    // Strategy: open the per-instrument ring, drain stale frames (protect against lapping), and seed
    // the replica from the server's authoritative book once (idempotent).
    virtual void OpenInstrumentDataSocket(int32_t instrumentId, const std::string& symbol)
    {
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            return; // already attached + seeded

        std::string name = Socket::SocketChannel::GetInstrumentDataName(ServerName.string(), symbol);
        _instrumentData[static_cast<size_t>(instrumentId)] = std::make_unique<Socket::ReadOnlySocket>(name, Socket::SharedMemory::CreateOrOpen(name, Socket::SocketChannel::InstrumentDataChannelLength));

        // Drain to protect against lapping, then seed our replica with a torn-safe copy of the server's book; live ring messages
        // apply on top. Why the loop: the server writes the ring inside the book row's lock (P54), so a message that arrived during
        // the copy may already be in it, and a delta applied twice is not refused (TrySet drops only an older ExchangeTimestamp, not
        // an equal one). So drain and copy again until none arrived (see Spec.md "A strategy's book starts exactly at the server's").
        Socket::ReadOnlySocket* reader = _instrumentData[static_cast<size_t>(instrumentId)].get();
        std::span<const uint8_t> bytes;
        Data::MarketByPrice64 snapshot;
        do
        {
            while (reader->TryRead(bytes) == Socket::ReadStatus::New) { }
            snapshot = ClientContext.GetMarketByPrice64(instrumentId).Read();   // the server's book (C# InstrumentFeed.Subscribe)
        } while (reader->TryRead(bytes) == Socket::ReadStatus::New);
        ClientContext.GetClientMarketByPrice64(instrumentId).Write(snapshot);
    }

    // A saturated ring must not keep phase 1 busy forever and starve the strategy: at most this
    // many records per ring per pass; what is left waits for the next pass, still coalesced.
    static constexpr int32_t MaxReadsPerInstrumentPerPass = 64;

    void PumpInstrumentData(int32_t instrumentId)
    {
        Socket::ReadOnlySocket* reader = _instrumentData[static_cast<size_t>(instrumentId)].get();
        if (reader == nullptr)
            return;

        std::span<const uint8_t> bytes;
        for (int32_t reads = 0; reads < MaxReadsPerInstrumentPerPass && reader->TryRead(bytes) == Socket::ReadStatus::New; reads++)
        {
            OnInstrumentData(instrumentId, bytes);
        }
    }

    void OnInstrumentData(int32_t instrumentId, std::span<const uint8_t> bytes)
    {
        if (bytes.empty())
            return;

        uint8_t type = bytes[0];
        switch (type)
        {
            case static_cast<uint8_t>(Data::TickType::MarketByPriceDelta):
            case static_cast<uint8_t>(Data::TickType::MarketByPriceSnapshot):
            case static_cast<uint8_t>(Data::TickType::MarketByPriceUpdate):
            {
                const Data::TickHeader& tickHeader = reinterpret_cast<const Data::MarketByPrice*>(bytes.data())->TickHeader;
                NicTimestamp = tickHeader.NicTimestamp;
                ExchangeTimestamp = tickHeader.ExchangeTimestamp;
                ApplyMarketByPrice(instrumentId, bytes);
                break;
            }
            case static_cast<uint8_t>(Data::TickType::Trade):
            {
                const Data::Trade& trade = *reinterpret_cast<const Data::Trade*>(bytes.data());
                OnTrade(instrumentId, trade, bytes);
                break;
            }
            case static_cast<uint8_t>(Data::TickType::GenericTick):
            {
                const Data::Tick& tick = *reinterpret_cast<const Data::Tick*>(bytes.data());
                // A status change reaches the RiskLayer through the instrument's TradingStatusUpdateEvent (RiskLayer::OnPosition)
                ClientContext.GetInstrument(instrumentId).OnGenericTick(tick);
                break;
            }
            default:
                throw std::runtime_error("Unknown instrument data type: " + std::to_string(type));
        }
    }

    // A trade takes its lots off this process's own book exactly as the server took them off its book (see Spec.md "A trade moves the book").
    void OnTrade(int32_t instrumentId, const Data::Trade& trade, std::span<const uint8_t> bytes)
    {
        NicTimestamp = trade.TickHeader.NicTimestamp;
        ExchangeTimestamp = trade.TickHeader.ExchangeTimestamp;

        ClientContext.GetInstrument(instrumentId).OnTrade(trade, bytes);

        Socket::SharedArrayEntry<Data::MarketByPrice64>& entry = ClientContext.GetClientMarketByPrice64(instrumentId);
        alignas(Data::MarketByPrice) uint8_t deltaBuffer[Data::Trade::s_maxSizeOfDelta];
        std::span<uint8_t> deltaSpan(deltaBuffer, static_cast<size_t>(trade.SizeOfDelta()));

        entry.AcquireLock();
        bool isDeltas = entry.GetRef().OnTrade(trade, bytes, deltaSpan);
        entry.ReleaseLock();
        if (!isDeltas)
            return;

        const Data::MarketByPrice& delta = *reinterpret_cast<const Data::MarketByPrice*>(deltaSpan.data());
        ClientContext.GetInstrument(instrumentId).ApplyMarketByPriceDelta(delta, deltaSpan.subspan(0, static_cast<size_t>(delta.SizeOf())));
        _dirtyBooks.Set(instrumentId);
    }

    // Apply a delta/update/snapshot to our own replica under the seqlock; a stale tick or one that changes
    // no level stops here. The instrument then refreshes its quote and fires MarketByPriceDelta with the delta.
    void ApplyMarketByPrice(int32_t instrumentId, std::span<const uint8_t> bytes)
    {
        Socket::SharedArrayEntry<Data::MarketByPrice64>& entry = ClientContext.GetClientMarketByPrice64(instrumentId);
        Data::MarketByPrice64& mbp64 = entry.GetRef();
        const Data::MarketByPrice& mbp = *reinterpret_cast<const Data::MarketByPrice*>(bytes.data());

        Data::Instrument& instrument = ClientContext.GetInstrument(instrumentId);
        if (mbp.TickHeader.TickType == Data::TickType::MarketByPriceDelta)
        {
            std::span<const uint8_t> deltaSpan = bytes;

            entry.AcquireLock();
            bool isDeltas = mbp64.TrySet(deltaSpan);
            entry.ReleaseLock();
            if (!isDeltas)
                return;

            instrument.ApplyMarketByPriceDelta(mbp, deltaSpan);
            _dirtyBooks.Set(instrumentId);
        }
        else if (mbp.TickHeader.TickType == Data::TickType::MarketByPriceUpdate)
        {
            alignas(Data::MarketByPrice) uint8_t deltaBuffer[Socket::ReadOnlySocket::BufferSize];
            std::memcpy(deltaBuffer, bytes.data(), bytes.size());
            std::span<uint8_t> deltaSpan(deltaBuffer, bytes.size());

            entry.AcquireLock();
            bool isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
            entry.ReleaseLock();

            if (!isDeltas)
                return;

            const Data::MarketByPrice& delta = *reinterpret_cast<const Data::MarketByPrice*>(deltaSpan.data());
            instrument.ApplyMarketByPriceDelta(delta, deltaSpan);
            _dirtyBooks.Set(instrumentId);
        }
        else if (mbp.TickHeader.TickType == Data::TickType::MarketByPriceSnapshot)
        {
            alignas(Data::MarketByPrice) uint8_t pastBuffer[Data::MarketByPrice::SizeOf(64, 64)];
            alignas(Data::MarketByPrice) uint8_t updateBuffer[Data::MarketByPrice::SizeOf(128, 128)];
            std::span<uint8_t> pastSpan(pastBuffer, sizeof(pastBuffer));
            std::span<uint8_t> updateSpan(updateBuffer, sizeof(updateBuffer));

            mbp64.CopyToSnapshot(instrumentId, pastSpan);
            Data::MarketByPrice& update = Data::MarketByPrice::SnapshotAsUpdate(pastSpan, bytes, updateSpan);

            std::span<uint8_t> deltaSpan = updateSpan.subspan(0, static_cast<size_t>(update.SizeOf()));

            entry.AcquireLock();
            bool isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
            entry.ReleaseLock();

            if (!isDeltas)
                return;

            const Data::MarketByPrice& delta = *reinterpret_cast<const Data::MarketByPrice*>(deltaSpan.data());
            instrument.ApplyMarketByPriceDelta(delta, deltaSpan);
            _dirtyBooks.Set(instrumentId);
        }
    }

    // The client's view of "now" on each clock, advanced by every inbound message it reacts to.
    // TriggerTimestamp on an outgoing target = NicTimestamp here (the NIC arrival time of the
    // message the target reacted to); OrderHeader.NicTimestamp = the send time.
    Tools::Timestamp ExchangeTimestamp = Tools::Timestamp(0);
    Tools::Timestamp NicTimestamp = Tools::Timestamp(0);

    bool OnOrderTarget(Execution::OrderTarget& orderTarget)
    {
        orderTarget.TriggerTimestamp = NicTimestamp;
        orderTarget.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();
        orderTarget.OrderHeader.ExchangeTimestamp = ExchangeTimestamp;

        bool sent = false;
        if (orderTarget.OrderTargetAction == Execution::OrderTargetAction::Create)
            sent = Create(orderTarget);
        else
            sent = Amend(orderTarget);
        if (sent)
        {
            Targets += 1ULL;
            // Strategies count into the server's row; the server never does (see Spec.md "The server owns message efficiency")
            Data::Instrument& instrument = ClientContext.GetInstrument(orderTarget.OrderHeader.OrderId.InstrumentId());
            ClientContext.GetMessageEfficiency(instrument.ProductGroupId()).GetRef().Send(orderTarget.OrderTargetAction, instrument.IsFrontMonthOutright(), _cmeGetWeightedMessage);
            if (OrderTarget)
                OrderTarget(orderTarget);
        }
        return sent;
    }

protected:
    bool Create(Execution::OrderTarget& orderTarget)
    {
        orderTarget.OrderHeader.Seq = 1;
        orderTarget.OrderTargetAction = Execution::OrderTargetAction::Create;

        // Sender-authority rule: anything created by this client carries this client's ids,
        // regardless of what the template claimed - spoof-proof by construction. For a legitimately
        // recovered own id the stamp is a no-op. (C++ clients are their own strategy.)
        Execution::OrderId& orderId = orderTarget.OrderHeader.OrderId;
        orderId.ClientId(ClientId);
        orderId.StrategyId(ClientId);

        if (!Execution::OrderIdAllocator::TryAllocate(_isOrderActive, orderId))
        {
            Tools::Bitset64 orderRejectedReasons;
            orderRejectedReasons.Set((int)Execution::OrderRejectedReason::CantAllocateClientOrderId);
            Reject(orderTarget, orderRejectedReasons, Execution::OrderRejectedSource::Client);
            return false;
        }
        int32_t localOrderIndex = orderTarget.OrderHeader.OrderId.LocalIndex();
        _ackedSeqs[localOrderIndex] = 0;

        if (Send(orderTarget))
        {
            ClientContext.GetPosition(orderTarget.OrderHeader.OrderId.InstrumentId()).OnOrderActive(localOrderIndex);
            return true;
        }
        else
        {
            Execution::OrderIdAllocator::Free(_isOrderActive, orderTarget.OrderHeader.OrderId);
            return false;
        }
    }

    bool Validate(Execution::OrderTarget& orderTarget, Tools::Bitset64& orderRejectedReasons)
    {
        bool isValid = _riskLayer.ValidateOrder(orderTarget, orderRejectedReasons);
        orderTarget.OrderTargetStatus = isValid ? Execution::OrderStateStatus::Active : Execution::OrderStateStatus::Done;
        return isValid;
    }

    virtual bool Send(Execution::OrderTarget& orderTarget)
    {
        Tools::Bitset64 orderRejectedReasons;
        if (Validate(orderTarget, orderRejectedReasons))
        {
            ClientContext.GetOrderTarget(orderTarget.OrderHeader.OrderId).Write(orderTarget);
            _socket.Write(ClientContext.GetInstrument(orderTarget.OrderHeader.OrderId.InstrumentId()).Header().State.CoreGroupId, orderTarget);
            return true;
        }
        else
        {
            Reject(orderTarget, orderRejectedReasons, Execution::OrderRejectedSource::Client);
            return false;
        }
    }

    virtual bool Amend(Execution::OrderTarget& orderTarget)
    {
        const Execution::OrderTarget existingOrderTarget = ClientContext.GetOrderTarget(orderTarget.OrderHeader.OrderId).GetReadonlyRef();

        if (existingOrderTarget.OrderHeader.OrderId != orderTarget.OrderHeader.OrderId) // ensure that orderTarget has not been re-allocated already
        {
            return false;
        }
        orderTarget.OrderHeader.Seq = std::max(existingOrderTarget.OrderHeader.Seq + 1, orderTarget.OrderHeader.Seq);

        return Send(orderTarget);
    }

    void Reject(const Execution::OrderTarget& orderTarget, Tools::Bitset64 orderRejectedReasons, Execution::OrderRejectedSource orderRejectedSource)
    {
        Execution::OrderRejected orderRejected;
        orderTarget.NewOrderRejected(orderRejectedReasons, orderRejectedSource, orderRejected);

        if (orderRejected.IsDiscarded())
            return;

        _socket.Write(ClientContext.GetInstrument(orderRejected.OrderHeader.OrderId.InstrumentId()).Header().State.CoreGroupId, orderRejected);
        if (OrderRejected) OrderRejected(orderRejected);
    }

private:

    void OnOrderRejected(const Execution::OrderRejected& orderRejected)
    {
        NicTimestamp = orderRejected.OrderHeader.NicTimestamp;
        ExchangeTimestamp = orderRejected.OrderHeader.ExchangeTimestamp;
        Execution::OrderTarget& orderTarget = ClientContext.GetOrderTarget(orderRejected.OrderHeader.OrderId).GetRef();
        bool isTargetDone = orderRejected.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId && orderTarget.OrderHeader.Seq == orderRejected.OrderHeader.Seq;
        if (isTargetDone)
            orderTarget.OrderTargetStatus = Execution::OrderStateStatus::Done;

        // RiskLayer releases what this client reserved for the order, discarded rejects included.
        if (orderRejected.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId && orderRejected.OrderHeader.OrderId.IsAlgoOrder())
            _riskLayer.OnOrderRejected(orderRejected);

        // Non-discarded rejections raise the event regardless of source, so exchange/server
        // rejections severe enough to stop the algo reach the alert layer too.
        if (orderRejected.IsDiscarded())
            return;

        if (OrderRejected)
            OrderRejected(orderRejected);
    }

    void OnOrderState(const Execution::OrderState& orderState)
    {
        NicTimestamp = orderState.OrderHeader.NicTimestamp;
        ExchangeTimestamp = orderState.OrderHeader.ExchangeTimestamp;
        Execution::OrderTarget& orderTarget = ClientContext.GetOrderTarget(orderState.OrderHeader.OrderId).GetRef();
        if (orderState.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId)
        {
            // RiskLayer applies only what the server applied: an echo repeats a Done or an ack this client already saw.
            int32_t localOrderIndex = orderState.OrderHeader.OrderId.LocalIndex();
            bool isRiskEvent = orderState.OrderHeader.OrderId.IsAlgoOrder() && _isOrderActive[localOrderIndex]
                && (orderState.OrderStateStatus == Execution::OrderStateStatus::Done
                    || (orderState.OrderStateReason == Execution::OrderStateReason::Acked && orderState.OrderHeader.Seq > _ackedSeqs[localOrderIndex]));
            if (isRiskEvent)
            {
                _riskLayer.OnOrderState(orderState);
                if (orderState.OrderStateReason == Execution::OrderStateReason::Acked)
                    _ackedSeqs[localOrderIndex] = orderState.OrderHeader.Seq;
            }

            if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
            {
                orderTarget.OrderTargetStatus = Execution::OrderStateStatus::Done;
                ClientContext.GetPosition(orderState.OrderHeader.OrderId.InstrumentId()).OnOrderDone(localOrderIndex);
                Execution::OrderIdAllocator::Free(_isOrderActive, orderState.OrderHeader.OrderId);
            }
            else if (orderState.OrderHeader.Seq >= orderTarget.OrderHeader.Seq)
            {
                orderTarget.OrderTargetStatus = Execution::OrderStateStatus::Done;
            }
        }

        if (OrderState)
            OrderState(orderState);
    }

    void OnFill(std::span<const uint8_t> rsrc)
    {
        const Execution::Fill& fill = *reinterpret_cast<const Execution::Fill*>(rsrc.data());
        NicTimestamp = fill.OrderHeader.NicTimestamp;
        ExchangeTimestamp = fill.OrderHeader.ExchangeTimestamp;
        // Every fill on this channel is this strategy's and moves its position; only this client's own orders were reserved here.
        _riskLayer.OnFill(fill, fill.OrderHeader.OrderId.ClientId() == ClientId);
        Provider::Position& position = ClientContext.GetPosition(fill.OrderHeader.OrderId.InstrumentId());
        int32_t productGroupId = position.Instrument.ProductGroupId();
        // Why not a transfer's: the server moved a position between books, the exchange traded nothing (see Spec.md "Position transfer")
        if (fill.FillType != Data::FillType::Transfer)
            ClientContext.GetMessageEfficiency(productGroupId).GetRef().OnFill(fill.Quantity);
        position.OnFill(fill);
        if (Fill)
            Fill(fill);
    }

    void OnPositionHeader(std::span<const uint8_t> rsrc)
    {
        const Execution::PositionHeader& positionHeader = *reinterpret_cast<const Execution::PositionHeader*>(rsrc.data());
        NicTimestamp = positionHeader.OrderHeader.NicTimestamp;
        ExchangeTimestamp = positionHeader.OrderHeader.ExchangeTimestamp;

        // Phase-1 apply: keep the latest row, raise once in phase 2. The client-level callback
        // below stays per-message (alert manager, widgets).
        int32_t instrumentId = positionHeader.OrderHeader.OrderId.InstrumentId();
        ClientContext.GetPosition(instrumentId).ApplyPositionHeader(positionHeader);
        _dirtyPositions.Set(instrumentId);

        if (PositionHeader)
            PositionHeader(positionHeader);
    }

    void OnSocketMessage(std::span<const uint8_t> rsrc)
    {
        uint8_t type = rsrc[0];

        switch (type)
        {
            case static_cast<uint8_t>(Execution::OrderType::OrderState):
            {
                States += 1;
                OnOrderState(*reinterpret_cast<const Execution::OrderState*>(rsrc.data()));
                break;
            }
            case static_cast<uint8_t>(Execution::OrderType::OrderRejected):
            {
                Rejections += 1;
                OnOrderRejected(*reinterpret_cast<const Execution::OrderRejected*>(rsrc.data()));
                break;
            }
            case static_cast<uint8_t>(Execution::OrderType::Fill):
            {
                OnFill(rsrc);
                break;
            }
            case static_cast<uint8_t>(Execution::OrderType::Position):
            {
                OnPositionHeader(rsrc);
                break;
            }
            case static_cast<uint8_t>(Execution::OrderType::OrderTarget):   // a cancel the server sent (a user's stop, or this client's previous process): recorded by the audit, nothing to apply
                break;
            case static_cast<uint8_t>(Execution::OrderType::RiskLimit):     // an edit of this strategy's limit, sent so the audit keeps its file: the row itself is in shared memory
                break;
            case static_cast<uint8_t>(Execution::OrderType::PositionOrderTarget):   // a target for this strategy's algo, sent so the audit keeps it: the algo reads the row in shared memory
                break;
            default:
                throw std::runtime_error("Unknown message type: " + std::to_string(type));
        }
    }

public:

    void Dispose()
    {
        if (_isDisposed)
            return;

        _isDisposed = true;
        // Why: the process's book outlives this client, so it must stop calling this client's RiskLayer
        for (int32_t instrumentId : _positionIds)
            ClientContext.GetInstrument(instrumentId).TradingStatusUpdateEvent = nullptr;

        for (std::unique_ptr<Socket::ReadOnlySocket>& reader : _instrumentData)
        {
            if (reader)
                reader->Dispose();
        }

        _socket.Close();
        _socket.Dispose();
        ClientContext.Dispose();
    }
};

}

//END_FILE HFT/Provider/Client.hpp
