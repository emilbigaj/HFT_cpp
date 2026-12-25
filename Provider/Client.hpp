//BEGIN_FILE HFT/Provider/Client.hpp
#pragma once

#include "Allocate.hpp"
#include "Bitset.hpp"
#include "Context.hpp"
#include "IdSet.hpp"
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
    bool _isDisposed = false;

    // CoreGroupIds of the instruments this client has allocated => which execution channels ReadSocket drains.
    Tools::Bitset64 _coreGroupIds;
    Execution::CMEGetWeightedMessage _cmeGetWeightedMessage;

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
    Tools::IdSet _instrumentIds;           // the instruments GetInstrument has set up in this process: subscribed, their books seeded
    Tools::IdSet _positionInstrumentIds;   // the instruments GetPosition has set up a position in, in this process
    // Instruments touched in phase 1 of the current ReadSocket pass; phase 2 raises once per changed object on the final state.
    Tools::IdSet _dirtyInstrumentIds;
    Tools::IdSet _dirtyPositionInstrumentIds;
    bool _isInPass = false;                // true while the rings are read or the changed books raised, which is when strategies are called back (C# InstrumentFeed._isInPass)

    // One product group's broadcast ring, read once for all of the group's instruments subscribed here (C# InstrumentFeed.MarketDataRing).
    struct MarketDataRing
    {
        std::string Name;
        std::unique_ptr<Socket::ReadOnlySocket> ReadOnlySocket;
    };
    std::vector<MarketDataRing> _marketDataRings;   // the rings read here, one per product group (and exchange channel)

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
          ClientId(_socket.Connect()),
          _closeOnThrow{ _socket },
          ClientContext(ClientName, ServerName, Tools::Access::Write),
          _serverProcessId(ClientContext.ServerHeader().GetReadonlyRef().ServerProcessId),
          _riskLayer(ClientContext, Execution::OrderRejectedSource::Client),
          _instrumentIds(ClientContext.ServerHeader().GetReadonlyRef().InstrumentIdsCapacity),
          _positionInstrumentIds(ClientContext.ServerHeader().GetReadonlyRef().InstrumentIdsCapacity),
          _dirtyInstrumentIds(ClientContext.ServerHeader().GetReadonlyRef().InstrumentIdsCapacity),
          _dirtyPositionInstrumentIds(ClientContext.ServerHeader().GetReadonlyRef().InstrumentIdsCapacity)
    {
        ExchangeTimestamp = Tools::Clock::Now();
        NicTimestamp = Tools::Clock::Now();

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

        _isInPass = true;
        for (MarketDataRing& marketDataRing : _marketDataRings)
            ReadRing(*marketDataRing.ReadOnlySocket);

        // Phase 2: once per changed object, books first then positions, ascending instrument id.
        for (int32_t instrumentId : _dirtyInstrumentIds)
            ClientContext.GetInstrument(instrumentId).RaiseChanged();
        _dirtyInstrumentIds.ClearAll();
        _isInPass = false;
        for (int32_t instrumentId : _dirtyPositionInstrumentIds)
            ClientContext.GetPosition(instrumentId).RaiseChanged();
        _dirtyPositionInstrumentIds.ClearAll();
    }

    Data::Instrument& GetInstrument(int32_t instrumentHeaderId)
    {
        int32_t instrumentId = -1;
        if (ClientContext.TryGetInstrumentId(instrumentHeaderId, instrumentId) && _instrumentIds[instrumentId])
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
        Subscribe(instrumentId, instrument);
        if (Instrument)
            Instrument(instrument);
        return instrument;
    }

public:

    /// This strategy's position in an instrument it got with GetInstrument, with orderRowCount working orders at once (1 to 64). The
    /// first time, the server allocates it (its position, risk-limit and working-risk rows, its block of order rows, and the instrument's
    /// execution channel); until then the instrument is data only and an order on it is refused. A spread's legs first, each with as many;
    /// a leg that has a position already keeps what it has. Throws when the position was allocated with fewer: the number is fixed for
    /// the week (see Spec.md "Order rows"). Blocks on the admin echo: startup or a roll, never the hot path.
    Provider::Position& GetPosition(int32_t instrumentId, int32_t orderRowCount = Execution::OrderIdAllocator::DefaultOrdersPerPosition)
    {
        if (orderRowCount < 1 || orderRowCount > Execution::OrderIdAllocator::MaxOrdersPerPosition)
            throw std::out_of_range("Client.GetPosition: " + std::to_string(orderRowCount) + " order rows, must be 1 to " + std::to_string(Execution::OrderIdAllocator::MaxOrdersPerPosition) + "; ask for the most orders the position may have working at once (Parameter 'orderRowCount')");
        Provider::Position& position = GetPositionWithAnyOrderRowCount(instrumentId, orderRowCount);
        if (position.OrderRowCount() < orderRowCount)
            throw std::logic_error("Client.GetPosition: " + position.Instrument.Symbol() + " has " + std::to_string(position.OrderRowCount()) + " order rows, must have the " + std::to_string(orderRowCount) + " asked for; ask for it before a spread of it, or wait for the server's weekly reset");
        return position;
    }

private:
    // Whatever block of order rows the position was first given: what a spread's leg takes.
    Provider::Position& GetPositionWithAnyOrderRowCount(int32_t instrumentId, int32_t orderRowCount)
    {
        // Step 1: set up already in this process
        if (_positionInstrumentIds[instrumentId])
            return ClientContext.GetPosition(instrumentId);

        // Step 2: a spread's legs first
        Data::Instrument& instrument = ClientContext.GetInstrument(instrumentId);
        if (instrument.Header().Definition.InstrumentType == Data::InstrumentType::Spread)
        {
            Data::LeggedHeader leggedHeader = ClientContext.GetInstrumentHeader(instrument.Header().State.InstrumentHeaderId).GetReadonlyRef().AsLegged();
            for (const Data::LegHeader& legHeader : leggedHeader.Legs())
                GetPositionWithAnyOrderRowCount(ClientContext.GetInstrumentHeader(legHeader.InstrumentHeaderId).GetReadonlyRef().State.InstrumentId, orderRowCount);
        }

        // Step 3: the server's, then this process's
        AllocatePosition(ClientId, instrumentId, orderRowCount);
        Provider::Position& position = ClientContext.GetPosition(instrumentId);
        _riskLayer.OnPosition(position);
        _positionInstrumentIds.Set(instrumentId);
        return position;
    }

    // Asks the server for a strategy's position in an instrument and waits for its reply. Why every process asks, the position there
    // or not: the server reads this client's channel in the CoreGroup from then on, and Logging's tap learns the position's names from the reply.
    void AllocatePosition(int32_t strategyId, int32_t instrumentId, int32_t orderRowCount)
    {
        Data::Instrument& instrument = ClientContext.GetInstrument(instrumentId);
        Provider::AllocatePosition allocatePosition;
        allocatePosition.ClientId = ClientId;
        allocatePosition.StrategyId = strategyId;
        allocatePosition.InstrumentHeaderId = instrument.Header().State.InstrumentHeaderId;
        allocatePosition.InstrumentId = instrumentId;
        allocatePosition.OrderRowCount = orderRowCount;
        _socket.Write(Socket::SocketChannel::Admin, allocatePosition);
        if (reinterpret_cast<const Provider::AllocatePosition*>(ReadAdmin().data())->InstrumentId < 0)
            throw std::logic_error("Client.AllocatePosition: " + instrument.Symbol() + " refused by server " + ServerName.filename().string() + "; see the server's log for why");
        _coreGroupIds.Set(instrument.Header().State.CoreGroupId);
    }

    // Opens the instrument's product group's ring, unless another instrument of the group has, and seeds the client's book from the
    // server's (C# InstrumentFeed.Subscribe; C++ keeps one book and one reader per client, P55, A15). Startup, or between passes (a
    // timer); throws inside a market-data callback.
    void Subscribe(int32_t instrumentId, Data::Instrument& instrument)
    {
        // Why: it reads the ring on, over the message the callback was called for (see C# Spec.md "One ring per product group")
        if (_isInPass)
            throw std::logic_error("InstrumentFeed.Subscribe: " + instrument.Symbol() + " asked for inside a market-data callback, must be asked for at startup or from a timer; move the GetInstrument out of the callback");

        // Step 1: read here already
        if (_instrumentIds[instrumentId])
            return;

        // Step 2: its group's ring
        const Data::InstrumentDefinition& definition = instrument.Header().Definition;
        std::string name = Socket::SocketChannel::GetMarketDataRingName(ServerName.string(), definition.ProductGroupRoot.ToString(), definition.MarketDataChannelId);
        auto found = std::find_if(_marketDataRings.begin(), _marketDataRings.end(), [&name](const MarketDataRing& candidate) { return candidate.Name == name; });
        if (found == _marketDataRings.end())
            found = _marketDataRings.insert(_marketDataRings.end(), MarketDataRing{ name, std::make_unique<Socket::ReadOnlySocket>(name, Socket::SharedMemory::CreateOrOpen(name, Socket::SocketChannel::MarketDataRingLength)) });
        Socket::ReadOnlySocket& readOnlySocket = *found->ReadOnlySocket;

        // Step 3: the server's book, once every message it holds has been read past. Why the loop: the server writes the ring inside the
        // book row's lock (P54), so a message of this instrument that arrived during the copy may already be in it, and a delta applied
        // twice is not refused; so read on and copy again until none did. The group's other messages go to their books (see Spec.md
        // "A strategy's book starts exactly at the server's")
        ReadToEnd(readOnlySocket, instrumentId);
        Data::MarketByPrice64 snapshot;
        do
        {
            snapshot = ClientContext.GetMarketByPrice64(instrumentId).Read();
        } while (ReadToEnd(readOnlySocket, instrumentId));
        ClientContext.GetClientMarketByPrice64(instrumentId).Write(snapshot);
        _instrumentIds.Set(instrumentId);
    }

    // Reads a ring until nothing is queued, each message applied to its book if it is subscribed; true if one was for this instrument.
    bool ReadToEnd(Socket::ReadOnlySocket& readOnlySocket, int32_t instrumentId)
    {
        bool isInstrumentRead = false;
        std::span<const uint8_t> bytes;
        while (readOnlySocket.TryRead(bytes) == Socket::ReadStatus::New)
        {
            isInstrumentRead |= bytes.size() >= sizeof(Data::TickHeader) && reinterpret_cast<const Data::TickHeader*>(bytes.data())->InstrumentId == instrumentId;
            OnInstrumentData(bytes);
        }
        return isInstrumentRead;
    }

    // A saturated ring must not keep phase 1 busy forever and starve the strategy: at most this
    // many records per ring per pass; what is left waits for the next pass, still coalesced.
    static constexpr int32_t s_maximumReadsPerRingPerPass = 256;

    void ReadRing(Socket::ReadOnlySocket& readOnlySocket)
    {
        std::span<const uint8_t> bytes;
        for (int32_t reads = 0; reads < s_maximumReadsPerRingPerPass && readOnlySocket.TryRead(bytes) == Socket::ReadStatus::New; reads++)
            OnInstrumentData(bytes);
    }

public:
    void OnInstrumentData(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < sizeof(Data::TickHeader))
            return;

        // Why first: most of a group's messages can be for contracts nobody here reads
        int32_t instrumentId = reinterpret_cast<const Data::TickHeader*>(bytes.data())->InstrumentId;
        if (!_instrumentIds[instrumentId])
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
        _dirtyInstrumentIds.Set(instrumentId);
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
            _dirtyInstrumentIds.Set(instrumentId);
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
            _dirtyInstrumentIds.Set(instrumentId);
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
            _dirtyInstrumentIds.Set(instrumentId);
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
        orderTarget.OrderHeader.NicTimestamp = Tools::Clock::Now();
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
            Data::Instrument& instrument = ClientContext.GetInstrument(ClientContext.GetInstrumentId(orderTarget.OrderHeader.OrderId));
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

        // Sender-authority rule: anything created by this client carries this client's id, regardless of what the template claimed -
        // spoof-proof by construction. The position is the caller's (Position::NewOrderId). C++ clients are algos: never IsManual.
        Execution::OrderId& orderId = orderTarget.OrderHeader.OrderId;
        orderId.ClientId(ClientId);
        orderId.IsManual(false);

        // An algo's order slots are its position's: each position has its own block (see Spec.md "Order rows").
        if (!GetPosition(orderId).TryAllocateOrderId(orderId))
        {
            Tools::Bitset64 orderRejectedReasons;
            orderRejectedReasons.Set((int)Execution::OrderRejectedReason::CantAllocateClientOrderId);
            Reject(orderTarget, orderRejectedReasons, Execution::OrderRejectedSource::Client);
            return false;
        }

        if (Send(orderTarget))
        {
            GetPosition(orderTarget.OrderHeader.OrderId).OnOrderActive();
            return true;
        }
        else
        {
            GetPosition(orderTarget.OrderHeader.OrderId).OnOrderDone(orderTarget.OrderHeader.OrderId.LocalArrayIndex());
            return false;
        }
    }

    ALWAYS_INLINE Provider::Position& GetPosition(Execution::OrderId orderId) { return ClientContext.GetPosition(ClientContext.GetInstrumentId(orderId)); }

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
            _socket.Write(ClientContext.GetCoreGroupId(orderTarget.OrderHeader.OrderId), orderTarget);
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

        _socket.Write(ClientContext.GetCoreGroupId(orderRejected.OrderHeader.OrderId), orderRejected);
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
            if (GetPosition(orderState.OrderHeader.OrderId).IsRiskEvent(orderState))
                _riskLayer.OnOrderState(orderState);

            if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
            {
                orderTarget.OrderTargetStatus = Execution::OrderStateStatus::Done;
                GetPosition(orderState.OrderHeader.OrderId).OnOrderDone(orderState.OrderHeader.OrderId.LocalArrayIndex());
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
        Provider::Position& position = GetPosition(fill.OrderHeader.OrderId);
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
        NicTimestamp = positionHeader.NicTimestamp;
        ExchangeTimestamp = positionHeader.ExchangeTimestamp;

        // Phase-1 apply: keep the latest row, raise once in phase 2. The client-level callback
        // below stays per-message (alert manager, widgets).
        int32_t instrumentId = positionHeader.InstrumentId;
        ClientContext.GetPosition(instrumentId).ApplyPositionHeader(positionHeader);
        _dirtyPositionInstrumentIds.Set(instrumentId);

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
        for (int32_t instrumentId : _positionInstrumentIds)
            ClientContext.GetInstrument(instrumentId).TradingStatusUpdateEvent = nullptr;

        for (MarketDataRing& marketDataRing : _marketDataRings)
            marketDataRing.ReadOnlySocket->Dispose();

        _socket.Close();
        _socket.Dispose();
        ClientContext.Dispose();
    }
};

}

//END_FILE HFT/Provider/Client.hpp
