//BEGIN_FILE HFT/Provider/Server.hpp
#pragma once

#include "Bitset.hpp"
#include "Client.hpp"
#include "Context.hpp"
#include "Instrument.hpp"
#include "Loggable.hpp"
#include "OrderIdAllocator.hpp"
#include "Protocol.hpp"
#include "RiskLayer.hpp"
#include "SharedArray.hpp"
#include "Socket.hpp"
#include "Allocate.hpp"
#include "Order.hpp"
#include "Tick.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"
#include "SeqLock.hpp"
#include "InProcessSocket.hpp"
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <functional>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <array>
#include <atomic>

namespace Provider
{

// Server owns no latency: everything here happens the moment it is called. ServerSimulator
// wraps it and supplies the timing -
//
//   exchange -> latency queue -> ServerSimulator -> Server -> socket -> client
//   client   -> socket -> Server -> ServerSimulator -> latency queue -> exchange
//
// so the inbound exchange-facing methods (OnFill/OnOrderState/OnOrderRejected/OnMarketByPrice/
// OnTrade) are called on release from the queue, and the outbound callbacks (OrderTarget, Fill, ...)
// are where the simulator re-applies delay on the way out. In realtime the same methods are driven
// by the vendor session on the CoreGroup thread itself - one loop per segment runs ReadFromIlink()
// then ReadFromClients() - with no queue at either end and no separate RX thread.
class Server
{
public:
    const std::filesystem::path ServerName;
private:
    Socket::LetterBox<ServerHeader> _serverHeaderBox;
    Socket::ServerSocket _serverSocket;
    Provider::ServerContext _serverContext;
    Socket::ClientSocket _loggingServer;
    Socket::ClientSocket _audit;
    RiskLayer _riskLayer;
    Provider::LoggableManager _loggableManager;
    std::vector<std::unique_ptr<Socket::WriteOnlySocket>> _instrumentData;

    // One spinlock per CoreGroup (index == CoreGroupId; 0 = admin). Fixed array (not a vector):
    // ExecutionLock holds a std::atomic, which is non-movable so it can't live in a resizable vector.
    struct alignas(64) ExecutionLock { std::atomic<bool> Flag{false}; };

    // Guards WriteToExecution (return channel, S->C). The CoreGroup thread is the only writer today
    // (fills, states, rejects, positions); the lock stays as cheap insurance against a rare
    // off-thread writer on the same CCD, so the lock line stays CCD-resident.
    std::array<ExecutionLock, 8> _recvFromExchangeLocks;

    // Per-CoreGroup OrderTarget injection socket: the listen thread's close-out cancels EnqueueOrderTarget()
    // here, the ReadExecution(cg) thread reads and sends them, so it stays the sole order sender (see Spec.md "Socket close protocol").
    // unique_ptr: non-movable.
    std::array<std::unique_ptr<Socket::InProcessSocket<Execution::OrderTarget>>, 8> _orderTargetSockets;

    // Per CoreGroup: which clients trade it (= the clients ReadExecution(coreGroupId) polls). Set at position allocation
    // (admin thread) and when a client opens, cleared when it closes (listen thread); read on the CoreGroup threads =>
    // atomic ops. Indexed by CoreGroupId; a set bit is a clientId. One slot per channel.
    std::vector<Tools::Bitset64> _clientIdsByCoreGroupId;

    // A counter padded to a cache line, so nothing after it shares its line: a drain counter one thread writes must not share another's.
    struct alignas(64) PaddedCounter
    {
        std::atomic<int64_t> Value{ 0 };
    };

    // Drain handshake (see Spec.md "Client restart"): the listen thread bumps the request at each client close; each CoreGroup
    // thread, at the end of a pass, acknowledges the request it read, writing only when it moved.
    PaddedCounter _drainRequest;
    std::unique_ptr<PaddedCounter[]> _drainAcknowledgedByCoreGroupId;
    std::vector<int64_t> _drainRequestAtCloseByClientId;   // per client: the request issued at its close (listen thread only)

    bool _isDisposed = false;

public:
    Provider::ServerContext& Context()
    {
        return _serverContext;
    }
    Provider::LoggableManager& LoggableManager()
    {
        return _loggableManager;
    }

    // Whether a live server refuses to start without its CalendarPublisher; a backtest's ServerSimulator publishes itself (see Spec.md "Production calendar processes")
    static inline bool IsCalendarRequired = true;

    static inline const Provider::ServerHeader DefaultServerHeader =
    {
        .ServerName = Tools::String256("ServerName"),
        .Timestamp = Tools::Timestamp(0),
        .InstrumentsCapacity = 4096,
        .InstrumentsCount = 0,
        .InstrumentIds = Tools::Bitset64(),
        .ClientIds = Tools::Bitset64(),
        .CoreGroupIds = Tools::Bitset64(),
        .OrdersPerClient = 64,
        .Persistance = true,
    };

    std::function<void(const Execution::OrderTarget&)> OrderTarget;
    std::function<void(const Execution::OrderState&)> OrderState;
    std::function<void(const Execution::OrderRejected&, const std::string&)> OrderRejected;
    std::function<void(const Execution::Fill&)> Fill;


    std::function<void(const AllocateInstrument&)> AllocateInstrument;
    std::function<void(const Socket::SocketHeader&)> AllocateClient;

    std::function<void(int32_t)> ClientOpened;
    std::function<void(int32_t)> ClientClosed;



    Server(const ServerHeader& serverHeader)
    : ServerName(serverHeader.ServerName.ToString()),
      // Directories first, as C#: before the header box publishes and the shared arrays are built. Why the calendar before the header:
      // a live server without its calendar must not post a header for clients to attach to (see Spec.md "Production calendar processes")
      _serverHeaderBox((InitDirectories(), ThrowIfCalendarRequiredAndNotRunning(), ServerContext::Connect(serverHeader))),
      _serverSocket(ServerName.string(), serverHeader.ClientIds.Length()),
      _serverContext(ServerName, Tools::Access::Write),
      _loggingServer(ServerName.string() + ".server", _serverContext.LoggingServerName, {Socket::SocketChannel::ChannelLength}, {Socket::SocketChannel::ChannelLength}),
      _audit(ServerName.string() + ".audit", _serverContext.LoggingServerName, Socket::SocketChannel::ChannelLengths, {Socket::SocketChannel::ChannelLength}),
      _riskLayer(_serverContext, Execution::OrderRejectedSource::Server),
      _loggableManager()
    {
        // Before anything else: LoadClients() runs between construction and Connect(), and
        // CreateDetatchedClient() refuses to build a Detached socket while this is false.
        _serverSocket.Persistance = serverHeader.Persistance;

        _instrumentData.resize(static_cast<size_t>(serverHeader.InstrumentIds.Length()));
        // One slot per channel: channel index == CoreGroupId.
        _clientIdsByCoreGroupId.resize(static_cast<size_t>(Socket::SocketChannel::ChannelCount));
        _drainAcknowledgedByCoreGroupId = std::make_unique<PaddedCounter[]>(static_cast<size_t>(Socket::SocketChannel::ChannelCount));
        _drainRequestAtCloseByClientId.resize(static_cast<size_t>(serverHeader.ClientIds.Length()));

        // One OrderTarget injection socket per EXECUTION CoreGroup (admin carries none). Why every order slot: every client's close-out fits
        for (int32_t coreGroupId : serverHeader.CoreGroupIds)
            if (coreGroupId != Socket::SocketChannel::Admin)
                _orderTargetSockets[static_cast<size_t>(coreGroupId)] = std::make_unique<Socket::InProcessSocket<Execution::OrderTarget>>(
                    ServerName.string() + ".OrderTargets" + std::to_string(coreGroupId), serverHeader.OrdersCapacity());

        _serverSocket.AllocateClientId = [this](const Socket::SocketHeader& socketHeader) {
            return _serverContext.AllocateClientId(socketHeader); 
        };

        _serverSocket.DeallocateClient = [this](int32_t clientId) {
            return _serverContext.DeallocateClient(clientId);
        };

        _serverSocket.IsClientReady = [this](int32_t clientId) {
            return IsClientReady(clientId);
        };

        _serverSocket.ClientAllocated = [this](const Socket::SocketHeader& socketHeader) { 
            this->OnClientAllocated(socketHeader);
        };

        // never called with Persistance
        _serverSocket.ClientDeallocated = [this](const Socket::SocketHeader& socketHeader) { 
            this->OnClientDeallocated(socketHeader);
        };

        
        _serverSocket.ClientOpened = [this](int32_t clientId) { 
            this->OnClientOpened(clientId);
        };
        
        _serverSocket.ClientClosed = [this](int32_t clientId) { 
            this->OnClientClosed(clientId);
        };
        
        

        _loggingServer.Connect();
        _audit.Connect();

        // The ServerStrategy has no client, so it gets a socket of its own, Detached like a restored strategy's: the server's writes to
        // strategy 0's channel land in it, and Logging taps and files it under ServerStrategyName as it does a strategy's (see Spec.md
        // "Strategy 0"). Why not OnClientAllocated: its subscribers record real clients, and this one must never be reloaded as one.
        Socket::SocketHeader serverStrategySocketHeader(ServerName.string(), _serverContext.ServerStrategyName.string(), Socket::SocketChannel::ChannelLengths, Socket::SocketChannel::ChannelLengths, static_cast<int32_t>(getpid()));
        serverStrategySocketHeader.ClientId = Execution::OrderIdAllocator::ServerStrategyId;
        _serverSocket.CreateDetatchedClient(serverStrategySocketHeader);
        _loggingServer.Write(serverStrategySocketHeader);

    }

private:
    static inline const std::array<const char*, 7> s_subDirectories =
        { "Alerts", "Audit", "Fills", "Positions", "Series", "Clients", "Instruments" };

    void ThrowIfCalendarRequiredAndNotRunning() const
    {
        if (IsCalendarRequired && Tools::Clock::Mode() == Tools::ClockMode::Realtime)
            ServerContext::ThrowIfCalendarNotRunning(ServerName.string());
    }

    // Outside Realtime the server's own output directories are emptied, so a backtest starts from a
    // clean slate rather than replaying yesterday's clients, instruments, fills and positions.
    void InitDirectories()
    {
        // Before anything is deleted: a simulation run against a live server's name must throw here, not after wiping its files.
        ServerContext::ThrowIfInvalidServerName(ServerName);
        for (const char* subDirectory : s_subDirectories)
        {
            std::filesystem::path subDirectoryPath = ServerName / subDirectory;
            std::filesystem::create_directories(subDirectoryPath);

            if (Tools::Clock::Mode() == Tools::ClockMode::Realtime)
                continue;

            std::error_code error;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(subDirectoryPath, error))
            {
                if (entry.is_regular_file(error))
                    std::filesystem::remove(entry.path(), error);
            }
        }
    }

public:
    // Starts the listen thread. Call after LoadClients()/LoadInstruments() so the poll thread
    // cannot race them for the same clientId. Persistance comes from the ServerHeader, not here.
    void Connect()
    {
        _serverSocket.Listen();
    }

    template <typename T> requires Tools::PlainOldData<T>
    Series<T>& NewSeries(const std::string& name)
    {
        std::filesystem::path filePath = _serverContext.GetSeriesFilePath<T>(name);
        std::unique_ptr<Series<T>> series = std::make_unique<Series<T>>(filePath.string(), _serverContext.LoggingServerName);

        if (std::filesystem::exists(filePath) && Tools::Clock::Mode() == Tools::ClockMode::Realtime)
        {
            std::optional<std::string> json = Tools::ReadLastLine(filePath.string());
            if (json.has_value())
            {
                series->Value = Tools::Json::Deserialize<T>(json.value());
            }
        }

        Series<T>& seriesRef = *series;
        _loggableManager.OnLogging(std::move(series));

        return seriesRef;
    }


    // Writer API for the injection socket (derives cg from the instrument). The listen thread's close-out cancels call this
    // instead of sending; a full socket makes it wait for the CoreGroup thread to read (see Spec.md "The injection queue is the sockets' ring").
    void EnqueueOrderTarget(const Execution::OrderTarget& orderTarget)
    {
        Data::Instrument& instrument = _serverContext.GetInstrument(orderTarget.OrderHeader.OrderId.InstrumentId());
        _orderTargetSockets[static_cast<size_t>(instrument.Header().State.CoreGroupId)]->Write(orderTarget);
    }

    // Per-CoreGroup hot loop: ONE thread per CoreGroup runs ReadFromIlink() then this with its own
    // coreGroupId, so exchange fills/states/rejects and every connected client's targets and controls
    // for THIS segment apply on the same thread - every row the segment owns has exactly one writer.
    // One reader thread per (client, channel) => SPSC-safe; different segments touch different
    // ReadOnlySockets. It also drains the injection socket first (off-thread cancels).
    // Realtime: the caller wraps each call in try/catch -> AlertManager::OnException and keeps polling; an exception must never end the process.
    // Drains the injected targets and every client's channel for this CoreGroup. Returns true if it read anything.
    bool ReadExecution(int32_t coreGroupId)
    {
        bool isRead = false;

        // Drain injected OrderTargets first (off-thread cancels): sole reader, no lock
        Socket::InProcessSocket<Execution::OrderTarget>* orderTargetSocket = _orderTargetSockets[static_cast<size_t>(coreGroupId)].get();
        Execution::OrderTarget injectedOrderTarget;
        while (orderTargetSocket != nullptr && orderTargetSocket->TryRead(injectedOrderTarget))
        {
            SendServerOrderTarget(injectedOrderTarget);
            isRead = true;
        }

        Tools::Bitset64 clientIds = _clientIdsByCoreGroupId[static_cast<size_t>(coreGroupId)].AtomicLoad();
        std::span<const uint8_t> rdst;
        for(int32_t clientId : clientIds)
        {
            while (_serverSocket.TryRead(clientId, coreGroupId, rdst) == Socket::ReadStatus::New)
            {
                if (rdst.empty())
                    continue;
                isRead = true;

                uint8_t msgType = rdst[0];
                switch (msgType)
                {
                    case static_cast<uint8_t>(Execution::OrderType::OrderTarget):
                    {
                        const Execution::OrderTarget& orderTarget = AsRef<Execution::OrderTarget>(rdst);
                        OnOrderTarget(orderTarget);
                        break;
                    }
                    case static_cast<uint8_t>(Execution::OrderType::OrderRejected):
                    {
                        const Execution::OrderRejected& orderRejected = AsRef<Execution::OrderRejected>(rdst);
                        // A manual order is not the algo's: its refusal never stops the strategy it books to (see Spec.md).
                        if (orderRejected.OrderHeader.OrderId.IsAlgoOrder())
                            OnControlAlgoStatus(orderRejected.OrderHeader.OrderId.StrategyId(), orderRejected.OrderHeader.OrderId.InstrumentId(), Execution::AlgoStatus::Stopped);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::RiskLimit):
                    {
                        const Provider::ControlRiskLimit& controlRiskLimit = AsRef<Provider::ControlRiskLimit>(rdst);
                        OnControlRiskLimit(controlRiskLimit);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::RiskLimitRequest):
                    {
                        const Provider::RiskLimitRequest& riskLimitRequest = AsRef<Provider::RiskLimitRequest>(rdst);
                        OnRiskLimitRequest(riskLimitRequest);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::AlgoStatus):
                    {
                        const Provider::ControlAlgoStatus& controlAlgoStatus = AsRef<Provider::ControlAlgoStatus>(rdst);
                        OnControlAlgoStatus(controlAlgoStatus.StrategyId, controlAlgoStatus.InstrumentId, controlAlgoStatus.AlgoStatus);
                        // Why: a user's stop or reduce-only ends the algo's orders now, not on its next tick (a working order could still grow
                        // the position); the algo sends again what reduce-only allows; a reject's stop (above) leaves them to the algo
                        if (controlAlgoStatus.AlgoStatus != Execution::AlgoStatus::Live)
                            CancelAlgoOrders(controlAlgoStatus.StrategyId, controlAlgoStatus.InstrumentId);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::TransferPosition):
                    {
                        const Provider::ControlTransferPosition& controlTransferPosition = AsRef<Provider::ControlTransferPosition>(rdst);
                        OnControlTransferPosition(controlTransferPosition);
                        break;
                    }
                    case static_cast<uint8_t>(Execution::OrderType::PositionOrderTarget):
                    {
                        const Execution::PositionOrderTarget& positionOrderTarget = AsRef<Execution::PositionOrderTarget>(rdst);
                        OnPositionOrderTarget(positionOrderTarget);
                        break;
                    }
                    default:
                        break;
                }
            }
        }

        // One cached read per pass; a write only after a client closed: everything this pass read is now handled (see Spec.md)
        int64_t drainRequest = _drainRequest.Value.load(std::memory_order_acquire);
        if (drainRequest != _drainAcknowledgedByCoreGroupId[coreGroupId].Value.load(std::memory_order_relaxed))
            _drainAcknowledgedByCoreGroupId[coreGroupId].Value.store(drainRequest, std::memory_order_release);
        return isRead;
    }

    // Realtime: the caller wraps each call in try/catch -> AlertManager::OnException and keeps polling; an exception must never end the process.
    void ReadAdmin()
    {
        std::span<const uint8_t> rdst;
        for(int32_t clientId : _serverSocket.ClientIds())
        {
            while (_serverSocket.TryRead(clientId, Socket::SocketChannel::Admin, rdst) == Socket::ReadStatus::New)
            {
                if (rdst.empty())
                    continue;
                uint8_t msgType = rdst[0];
                switch (msgType)
                {
                    case static_cast<uint8_t>(AllocateType::Instrument):
                    {
                        Provider::AllocateInstrument allocateInstrument = AsRef<Provider::AllocateInstrument>(rdst);
                        // Why the catch: the client blocks on the reply, so a failed allocation still answers it, refused (see Spec.md "Refused allocation")
                        try { OnAllocateInstrument(clientId, allocateInstrument); }
                        catch (...) { WriteToAdmin(clientId, AsRef<Provider::AllocateInstrument>(rdst).NewRefused()); throw; }
                        break;
                    }
                    case static_cast<uint8_t>(AllocateType::Position):
                    {
                        Provider::AllocatePosition allocatePosition = AsRef<Provider::AllocatePosition>(rdst);
                        try { OnAllocatePosition(clientId, allocatePosition); }
                        catch (...) { WriteToAdmin(clientId, AsRef<Provider::AllocatePosition>(rdst).NewRefused()); throw; }
                        break;
                    }
                    default:
                        break;
                }
            }
        }
    }

    // CoreGroup thread only - the row's sole writer. Config fields in place under the seq bump; the working quantities live on
    // WorkingRisk, so an edit cannot rewind a reservation. Strategy 0's (a server workspace's) is the firm's limit. The server
    // never writes .risklimit files: Logging appends the row put on record.
    void OnControlRiskLimit(const Provider::ControlRiskLimit& controlRiskLimit)
    {
        SetRiskLimit(controlRiskLimit.StrategyId, controlRiskLimit.NewRiskLimit());
    }

    // CoreGroup thread only - the request row's sole writer. A request replaces the one waiting; an answer counts only for the request
    // it copies, and either answer clears the row, so it leaves every widget (see Spec.md "Risk limit requests").
    void OnRiskLimitRequest(const Provider::RiskLimitRequest& riskLimitRequest)
    {
        // Step 1: the request waiting on this strategy's row (strategy 0's asks for the firm's limit)
        int32_t strategyId = riskLimitRequest.StrategyId;
        Socket::SharedArrayEntry<Provider::RiskLimitRequest>& pendingEntry = _serverContext.GetRiskLimitRequest(strategyId, riskLimitRequest.RiskLimit.InstrumentId);
        const Provider::RiskLimitRequest& pending = pendingEntry.GetReadonlyRef();

        // Step 2: a request replaces whatever was waiting, stamped so an answer can name it
        if (riskLimitRequest.State == Provider::RiskLimitRequestState::Requested)
        {
            Provider::RiskLimitRequest stampedRequest = riskLimitRequest;
            stampedRequest.RiskLimit.Timestamp = Tools::Clock::UtcNow();
            pendingEntry.Write(stampedRequest);
            return;
        }

        // Step 3: an answer to a request since replaced or already answered changes nothing
        bool isAnswerToPending = pending.State == Provider::RiskLimitRequestState::Requested && pending.RiskLimit.Timestamp == riskLimitRequest.RiskLimit.Timestamp;
        if (!isAnswerToPending)
            return;

        // Step 4: approved applies the waiting limits as an edit does; either answer clears the row
        if (riskLimitRequest.State == Provider::RiskLimitRequestState::Approved)
        {
            Execution::RiskLimit limits = pending.RiskLimit;   // Why a copy: the row is cleared below
            SetRiskLimit(strategyId, limits);
        }
        pendingEntry.Write(Provider::RiskLimitRequest());
    }

private:
    // Sets a limit row's config fields from these limits and puts the row on record. CoreGroup thread only.
    void SetRiskLimit(int32_t strategyId, const Execution::RiskLimit& limits)
    {
        // Step 1: the row: the firm's for strategy 0, never a strategy's (the ServerStrategy's orders are manual, checked by the firm's alone)
        int32_t instrumentId = limits.InstrumentId;
        bool isServerRiskLimit = strategyId == Execution::OrderIdAllocator::ServerStrategyId;
        Socket::SharedArrayEntry<Execution::RiskLimit>& riskLimitEntry = isServerRiskLimit ? _serverContext.GetRiskLimit(instrumentId) : _serverContext.GetRiskLimit(strategyId, instrumentId);

        // Step 2: its config fields
        Execution::RiskLimit& riskLimit = riskLimitEntry.GetRef();
        riskLimitEntry.AcquireLock();
        riskLimit.MaxOrderQuantity = limits.MaxOrderQuantity;
        riskLimit.MaxPositionQuantity = limits.MaxPositionQuantity;
        riskLimit.MaxFillsPerSession = limits.MaxFillsPerSession;
        riskLimit.Timestamp = Tools::Clock::UtcNow();
        riskLimitEntry.ReleaseLock();

        // Step 3: on record, where its file is read back at allocation
        WriteToRecord(strategyId, _serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId, riskLimit);
    }

    // Puts a server-owned row on record: strategy 0's (the server's) on the audit channel, Logging keeping it under <server>; any
    // other strategy's on its execution channel, Logging's tap keeping it under <strategy>. CoreGroup thread only.
    template<typename T>
    void WriteToRecord(int32_t strategyId, int32_t coreGroupId, const T& row)
    {
        if (strategyId == Execution::OrderIdAllocator::ServerStrategyId)
            WriteToAudit(coreGroupId, row);
        else
            WriteToExecution(strategyId, coreGroupId, row);
    }

public:

    // CoreGroup thread only (ReadExecution, Reject): the position row's sole writer alongside OnFill. A strategy's switch is its own
    // row; strategy 0's (a server workspace's) is the server row, the master switch every algo on the instrument also needs Live.
    void OnControlAlgoStatus(int32_t strategyId, int32_t instrumentId, Execution::AlgoStatus algoStatus)
    {
        // Step 1: the switch: the master is the server row, never a strategy's (the ServerStrategy has no algo of its own)
        bool isMasterSwitch = strategyId == Execution::OrderIdAllocator::ServerStrategyId;
        Socket::SharedArrayEntry<Execution::PositionHeader>& positionEntry = isMasterSwitch ? _serverContext.GetPositionHeader(instrumentId) : _serverContext.GetPositionHeader(strategyId, instrumentId);

        // Step 2: the row with its new status
        Tools::Timestamp now = Tools::Clock::UtcNow();
        Execution::PositionHeader positionHeader = positionEntry.GetReadonlyRef();
        positionHeader.OrderHeader.ExchangeTimestamp = now;
        positionHeader.OrderHeader.NicTimestamp = now;
        positionHeader.AlgoStatus = algoStatus;
        positionEntry.Write(positionHeader);

        // Step 3: on record as a fill's rows are
        WriteToRecord(strategyId, _serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId, positionHeader);
    }

    // CoreGroup thread only: the position rows' sole writer, as OnFill. Moves part of one book's position into another as two Transfer
    // fills at the request's price, both rows under both locks at once so no reader sees one book moved and the other not; the firm's
    // row, the exchange and every fill count stay as they were (see Spec.md "Position transfer"). A transfer the check refuses moves
    // nothing and is dropped silently: the dialog checks the same, so only a race gets here.
    void OnControlTransferPosition(const Provider::ControlTransferPosition& controlTransferPosition)
    {
        // Step 1: the dialog's own check, against the rows as they are now
        if (!_serverContext.CanTransferPosition(controlTransferPosition))
            return;

        // Step 2: one fill out of the from book, one into the to book, at one price and time
        Tools::Timestamp now = Tools::Clock::UtcNow();
        int32_t quantity = controlTransferPosition.Quantity;
        Execution::Fill fromFill = controlTransferPosition.NewTransferFill(controlTransferPosition.FromStrategyId, -quantity, now);
        Execution::Fill toFill = controlTransferPosition.NewTransferFill(controlTransferPosition.ToStrategyId, quantity, now);

        // Step 3: both rows under both locks, acquired from-to and released in reverse, as OnFill does with its two rows
        int32_t instrumentId = controlTransferPosition.InstrumentId;
        const Data::Instrument& instrument = _serverContext.GetInstrument(instrumentId);
        Socket::SharedArrayEntry<Execution::PositionHeader>& fromPositionEntry = _serverContext.GetPositionHeader(controlTransferPosition.FromStrategyId, instrumentId);
        Socket::SharedArrayEntry<Execution::PositionHeader>& toPositionEntry = _serverContext.GetPositionHeader(controlTransferPosition.ToStrategyId, instrumentId);
        fromPositionEntry.AcquireLock();
        toPositionEntry.AcquireLock();
        fromPositionEntry.GetRef().OnFill(fromFill, instrument);
        toPositionEntry.GetRef().OnFill(toFill, instrument);
        toPositionEntry.ReleaseLock();
        fromPositionEntry.ReleaseLock();

        // Step 4: each on record once both rows are consistent
        WriteTransferFill(fromFill);
        WriteTransferFill(toFill);
    }

private:
    // One Transfer fill on record as OnFill writes a fill: the fill and its book's row on the book's channel (where Logging's tap
    // files them, the ServerStrategy's included), the fill in the audit. Never the firm's row: the firm traded nothing.
    void WriteTransferFill(const Execution::Fill& fill)
    {
        int32_t strategyId = fill.OrderHeader.OrderId.StrategyId();
        int32_t instrumentId = fill.OrderHeader.OrderId.InstrumentId();
        int32_t coreGroupId = _serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId;
        WriteToExecution(strategyId, coreGroupId, fill);
        WriteToExecution(strategyId, coreGroupId, _serverContext.GetPositionHeader(strategyId, instrumentId).GetRef());
        WriteToAudit(coreGroupId, fill);
    }

public:

    // CoreGroup thread only: the position order target rows' sole writer. Numbers and stamps a client's target and writes it to its
    // position's row: one row per position, so a new one replaces the working one, and Done cancels it. Cold: a user's click.
    void OnPositionOrderTarget(const Execution::PositionOrderTarget& positionOrderTarget)
    {
        // Step 1: a target the algo could not work is dropped; the widget checks the same (see Spec.md "Position orders")
        if (!positionOrderTarget.IsValid())
            return;

        // Step 2: numbered past the row's revision and stamped as a position row is: the creep counts from here
        int32_t strategyId = positionOrderTarget.OrderHeader.OrderId.StrategyId();
        int32_t instrumentId = positionOrderTarget.OrderHeader.OrderId.InstrumentId();
        Socket::SharedArrayEntry<Execution::PositionOrderTarget>& positionOrderTargetEntry = _serverContext.GetPositionOrderTarget(strategyId, instrumentId);
        Tools::Timestamp now = Tools::Clock::UtcNow();
        Execution::PositionOrderTarget acceptedPositionOrderTarget = positionOrderTarget;
        acceptedPositionOrderTarget.OrderHeader.Seq = positionOrderTargetEntry.GetReadonlyRef().OrderHeader.Seq + 1;
        acceptedPositionOrderTarget.OrderHeader.ExchangeTimestamp = now;
        acceptedPositionOrderTarget.OrderHeader.NicTimestamp = now;

        // Step 3: the row, then on record as a switch's row is
        positionOrderTargetEntry.Write(acceptedPositionOrderTarget);
        WriteToRecord(strategyId, _serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId, acceptedPositionOrderTarget);
    }

private:
    // Cancels the working algo orders a user's stop or reduce-only governs: the master switch every strategy's on the instrument, a strategy's
    // switch that strategy's. Algo orders only: a manual order (a GUI's, the ServerStrategy's) is never touched. CoreGroup thread only.
    void CancelAlgoOrders(int32_t strategyId, int32_t instrumentId)
    {
        bool isMasterSwitch = strategyId == Execution::OrderIdAllocator::ServerStrategyId;
        _serverContext.EnumerateOrders(instrumentId, isMasterSwitch ? -1 : strategyId, -1, [this](const Execution::OrderState& orderState, const Execution::OrderTarget& orderTarget)
        {
            // Step 1: orders the server has and still works (an unread Create is refused AlgoIsStopped when it arrives), the algo's own only
            if (!orderState.OrderHeader.OrderId.IsAlgoOrder())
                return;

            // Step 2: a cancel numbered past the algo's own seqs, as a GUI's cancel of an algo order is (see Spec.md "Manual orders")
            Execution::OrderTarget cancelOrderTarget = orderState.NewCancel();
            cancelOrderTarget.OrderHeader.Seq = orderTarget.OrderHeader.Seq + Execution::OrderTarget::s_foreignCancelSeqJump;
            cancelOrderTarget.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();
            SendServerOrderTarget(cancelOrderTarget);
        });
    }

    // Sends a target the server itself originates (a gone client's close-out, a user's stop). CoreGroup thread only.
    // Why: in no audit otherwise; written before OnOrderTarget so the tap records it ahead of its reject or Done
    void SendServerOrderTarget(const Execution::OrderTarget& orderTarget)
    {
        WriteToExecution(orderTarget);
        OnOrderTarget(orderTarget);
    }

public:

    // Closes out a gone client's 64 order slots: cancels what is working, marks a Create the server never read Done, repairs a
    // row left mid-write. Returns true once nothing waits on the exchange (see Spec.md "Client restart"). Listen thread only.
    bool TryCloseOutOrders(int32_t clientId)
    {
        bool isClientDrained = IsClientDrained(clientId);
        bool isClosedOut = true;
        for (int32_t localIndex = 0; localIndex < Execution::OrderIdAllocator::OrdersPerClient; localIndex++)
        {
            // Step 1: working? The server's row decides once it is about this order, before that the client's row
            Execution::OrderId orderId = Execution::OrderId().ClientId(clientId).LocalIndex(localIndex);
            Socket::SharedArrayEntry<Execution::OrderTarget>& orderTargetEntry = _serverContext.GetOrderTarget(orderId);
            if (orderTargetEntry.IsEmpty())
                continue;
            Execution::OrderTarget orderTarget = orderTargetEntry.GetReadonlyRef();   // no seqlock: its writer, the client, is gone and may have died mid-write
            // TryRead waits out a write in progress: the CoreGroup thread may be writing this state right now, and a torn read can skip a live order
            Execution::OrderState orderState{};
            _serverContext.GetOrderState(orderId).TryRead(orderState);
            bool isSameOrder = orderState.OrderHeader.OrderId == orderTarget.OrderHeader.OrderId;
            // The target cannot decide once the state is this order's: this stamps it Active and nothing stamps it back
            bool isWorking = isSameOrder ? orderState.OrderStateStatus == Execution::OrderStateStatus::Active : orderTarget.OrderTargetStatus == Execution::OrderStateStatus::Active;
            bool isStuckInTornWrite = Socket::Protocol::IsWriteInProgress(orderTargetEntry.GetSeq());   // its writer, the client, is gone
            if (!isWorking && !isStuckInTornWrite)
                continue;

            // Step 2: stamp the cancel in, Active while the exchange may hold the order, and send it if working (see Spec.md)
            // Until the client is drained an unread Create may still be on its way out: Active + Cancel lets replay-on-ack cancel it
            bool isAwaitingExchange = isWorking && (isSameOrder || !isClientDrained);
            isClosedOut &= !isAwaitingExchange;
            orderTarget.OrderTargetStatus = isAwaitingExchange ? Execution::OrderStateStatus::Active : Execution::OrderStateStatus::Done;
            orderTarget.OrderTargetAction = Execution::OrderTargetAction::Cancel;
            orderTarget.OrderHeader.Seq += Execution::OrderTarget::s_foreignCancelSeqJump;
            orderTarget.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();
            orderTargetEntry.RecoveryWrite(orderTarget);
            // Only a working slot's cancel is sent: a torn idle row's id may name no instrument, and the lookup would throw
            if (isWorking)
                EnqueueOrderTarget(orderTarget);
        }
        return isClosedOut;
    }

private:
    // Ready once the client's previous process left nothing working; until then its orders are cancelled again (the cancel
    // on close can fail, e.g. while iLink is down). Asked only for a name no live process holds.
    bool IsClientReady(int32_t clientId)
    {
        return TryCloseOutOrders(clientId);
    }

    // Every CoreGroup thread has finished a pass since the client's close: nothing it read from the client is still in flight.
    bool IsClientDrained(int32_t clientId)
    {
        for (int32_t coreGroupId : _serverContext.ServerHeader().GetReadonlyRef().CoreGroupIds)
        {
            if (coreGroupId != Socket::SocketChannel::Admin && _drainAcknowledgedByCoreGroupId[coreGroupId].Value.load(std::memory_order_acquire) < _drainRequestAtCloseByClientId[static_cast<size_t>(clientId)])
                return false;
        }
        return true;
    }

public:

    void OnInstrumentHeader(const Data::InstrumentHeader& instrumentHeader)
    {
        _serverContext.OnInstrumentHeader(instrumentHeader);
    }

    void OnQuantityAhead(Execution::OrderId clientOrderId, int32_t quantityAhead, int32_t quantityBehind)
    {
        Execution::OrderState& orderState = _serverContext.GetOrderState(clientOrderId).GetRef();
        if (orderState.OrderHeader.OrderId == clientOrderId)
        {
            // One 64-bit store, no lock (it would contend with OnOrderState): QuantityAhead @56 and QuantityBehind @60 are
            // adjacent and 8-aligned, so a reader never sees one updated without the other. Keep the two fields together.
            static_assert(offsetof(Execution::OrderState, QuantityAhead) % 8 == 0
                && offsetof(Execution::OrderState, QuantityBehind) == offsetof(Execution::OrderState, QuantityAhead) + 4);
            uint64_t packed = static_cast<uint32_t>(quantityAhead) | (static_cast<uint64_t>(static_cast<uint32_t>(quantityBehind)) << 32);
            std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(&orderState.QuantityAhead)).store(packed, std::memory_order_relaxed);
        }
    }

    // Keeps the state's NIC stamp: whoever received it from the exchange stamped it (see Spec.md "NIC timestamps")
    Execution::OrderState OnOrderState(Execution::OrderState& orderState)
    {
        Execution::OrderState& existingOrderState = WriteOrderState(orderState);
        WriteToExecution(existingOrderState);
        if (OrderState)
            OrderState(existingOrderState);
        return existingOrderState;
    }

private:
    // Row write + risk ledger ONLY - safe inside OnFill's position-lock envelope. The forward and
    // callback live in the public OnOrderState/OnFill, after every lock is released; calling the
    // public method from OnFill would send the state twice, from inside the lock.
    Execution::OrderState& WriteOrderState(Execution::OrderState& orderState)
    {
        Socket::SharedArrayEntry<Execution::OrderState>& orderStateEntry = _serverContext.GetOrderState(orderState.OrderHeader.OrderId);
        Socket::SharedArrayEntry<Execution::OrderTarget>& orderTargetEntry = _serverContext.GetOrderTarget(orderState.OrderHeader.OrderId);
        Execution::OrderState& existingOrderState = orderStateEntry.GetRef();
        const Execution::OrderTarget& existingOrderTarget = orderTargetEntry.GetReadonlyRef();
        bool isSeqInOrder = existingOrderState.OrderStateStatus == Execution::OrderStateStatus::Active && (orderState.OrderHeader.Seq >= existingOrderState.OrderHeader.Seq || orderState.OrderStateStatus == Execution::OrderStateStatus::Done);
        // handle case where exchange cancels order
        bool isSafeToOverwrite = existingOrderTarget.OrderHeader.OrderId == orderState.OrderHeader.OrderId && isSeqInOrder;
        
        if (isSafeToOverwrite)
        {
            int32_t quantityFilled = std::abs(existingOrderState.QuantityFilled) > std::abs(orderState.QuantityFilled) ? existingOrderState.QuantityFilled : orderState.QuantityFilled;
            orderStateEntry.AcquireLock();
            existingOrderState.OrderHeader.Seq = orderState.OrderHeader.Seq;
            existingOrderState.ExchangeOrderId = orderState.ExchangeOrderId;
            existingOrderState.OrderProfile = orderState.OrderProfile;
            existingOrderState.OrderStateStatus = orderState.OrderStateStatus;
            existingOrderState.OrderStateReason = orderState.OrderStateReason;
            existingOrderState.QuantityFilled = quantityFilled;
            existingOrderState.OrderHeader.ExchangeTimestamp = orderState.OrderHeader.ExchangeTimestamp;
            existingOrderState.OrderHeader.NicTimestamp = orderState.OrderHeader.NicTimestamp;
            orderStateEntry.ReleaseLock();
            _riskLayer.OnOrderState(existingOrderState);
        }
        return existingOrderState;
    }

public:

    // The entry point for every refused target, the server's own (OnOrderTarget) and the exchange's (see Spec.md).
    Execution::OrderRejected OnOrderRejected(Execution::OrderRejected& orderRejected, const std::string& message)
    {
        Socket::SharedArrayEntry<Execution::OrderState>& orderStateEntry = _serverContext.GetOrderState(orderRejected.OrderHeader.OrderId);
        Execution::OrderState& orderState = orderStateEntry.GetRef();

        // Why per reason: a refusal made only of races (a done order's OrderNotFound, an in-flight NotInSession) is discarded (see Spec.md)
        if (orderState.OrderStateStatus == Execution::OrderStateStatus::Done)
            orderRejected.OrderRejectedReasons.Replace(static_cast<int32_t>(Execution::OrderRejectedReason::OrderNotFound), static_cast<int32_t>(Execution::OrderRejectedReason::StateIsDone));
        Execution::OrderRejectedReason notInSessionReason = RiskLayer::GetNotInSessionReason(_serverContext.GetInstrument(orderRejected.OrderHeader.OrderId.InstrumentId()).Header());
        orderRejected.OrderRejectedReasons.Replace(static_cast<int32_t>(Execution::OrderRejectedReason::NotInSession), static_cast<int32_t>(notInSessionReason));

        if (orderState.OrderHeader.OrderId == orderRejected.OrderHeader.OrderId)
        {
            // A refused Create ends its order: the Done (which releases its risk) is published before the reject that explains it.
            if (orderRejected.OrderTargetAction == Execution::OrderTargetAction::Create)
            {
                Execution::OrderState rejectedState;
                orderState.NewRejected(orderRejected, rejectedState);
                OnOrderState(rejectedState);
            }
            _riskLayer.OnOrderRejected(orderRejected);
            Reject(orderRejected, message);
            return orderRejected;
        }
        else
        {
            return Execution::OrderRejected{};
        }
    }

    void Reject(const Execution::OrderRejected& orderRejected, const std::string& message)
    { 
        WriteToExecution(orderRejected);
        if (orderRejected.IsDiscarded())
            return;
        // A manual order is not the algo's: its refusal is reported but never stops the strategy it books to.
        if (orderRejected.OrderHeader.OrderId.IsAlgoOrder())
            OnControlAlgoStatus(orderRejected.OrderHeader.OrderId.StrategyId(), orderRejected.OrderHeader.OrderId.InstrumentId(), Execution::AlgoStatus::Stopped);
        if (OrderRejected)
            OrderRejected(orderRejected, message);
    }

    // comes from client so parameter is consistent with framework
    void OnOrderTarget(const Execution::OrderTarget& orderTarget)
    {
        Socket::SharedArrayEntry<Execution::OrderState>& orderStateEntry = _serverContext.GetOrderState(orderTarget.OrderHeader.OrderId);
        Execution::OrderState& orderState = orderStateEntry.GetRef();

        Tools::Bitset64 orderRejectedReasons{};

        bool isValid = _riskLayer.ValidateOrder(orderTarget, orderRejectedReasons);
        if (orderTarget.OrderTargetAction == Execution::OrderTargetAction::Create)
        {
            // InFlight is visible for the whole round trip to the venue; 0 would show every fresh
            // order at the front of the queue. Seed the best estimate the server has - its own book
            // quantity at the order's price on its side - read before the row lock; the ack replaces it.
            const Data::MarketByPrice64& mbp64 = _serverContext.GetMarketByPrice64(orderTarget.OrderHeader.OrderId.InstrumentId()).GetReadonlyRef();
            int32_t quantityAhead = orderTarget.OrderProfile.Side() == Data::Side::Buy ? mbp64.Bids.GetQuantity(orderTarget.OrderProfile.Ticks) : mbp64.Asks.GetQuantity(orderTarget.OrderProfile.Ticks);
            orderStateEntry.AcquireLock();
            Execution::OrderState::NewInFlight(orderTarget, orderState);
            orderState.QuantityAhead = quantityAhead;
            orderState.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();
            orderStateEntry.ReleaseLock();
            WriteToExecution(orderState);
        }
        if (isValid)
        {
            if(OrderTarget)
            {
                OrderTarget(orderTarget);
            }
        }
        else
		{
			Execution::OrderRejected orderRejected;
			orderTarget.NewOrderRejected(orderRejectedReasons, Execution::OrderRejectedSource::Server, orderRejected);
			orderRejected.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();   // Why: the server's own refusal is made now; the header it copied carries the client's send time
			OnOrderRejected(orderRejected, "Rejected by Server Risk Layer");
		}
    }

    int32_t OnAllocateInstrument(Provider::AllocateInstrument& allocateInstrument)
    {
        ServerHeader& serverHeader = _serverContext.ServerHeader().GetRef();
        if (allocateInstrument.InstrumentHeaderId >= serverHeader.InstrumentsCount)
        {
            throw std::out_of_range("Server.AllocateInstrument: instrumentHeaderId out of range (Parameter 'allocateInstrument')");
        }

        int32_t instrumentId = _serverContext.AllocateInstrument(allocateInstrument.InstrumentHeaderId);
        allocateInstrument.InstrumentId = instrumentId;

        Data::InstrumentHeader& instrumentHeader = _serverContext.GetInstrumentHeader(allocateInstrument.InstrumentHeaderId).GetRef();
        allocateInstrument.Symbol = instrumentHeader.Symbology()->ToString();
        allocateInstrument.ExchangeInstrumentId = instrumentHeader.Definition.ExchangeInstrumentId;

        if (_instrumentData[static_cast<size_t>(instrumentId)])
            return instrumentId; // already attached + seeded

        OpenInstrumentData(instrumentId, allocateInstrument.Symbol.ToString());

        WriteToAudit(Socket::SocketChannel::Admin, allocateInstrument);
        // Why: the ServerStrategy is allocated every instrument (OnAllocateInstrument below) but never asked, so it gets the admin reply a
        // strategy gets for its own request, from which Logging's tap names its fill and position files
        WriteToAdmin(Execution::OrderIdAllocator::ServerStrategyId, allocateInstrument);

        return instrumentId;
    }

    void OnAllocateInstrument(int32_t clientId, Provider::AllocateInstrument& allocateInstrument)
    {
        ServerHeader& serverHeader = _serverContext.ServerHeader().GetRef();
        if (clientId >= serverHeader.ClientIds.Length())
        {
            throw std::out_of_range("Server.OnInstrumentAllocated: clientId out of range (Parameter 'clientId')");
        }

        // Spread => legs: a spread's legs must exist BEFORE the spread - CreateInstrument resolves
        // them and throws otherwise. Each leg is fully client-allocated too (the client tracks leg
        // positions and fills), but only the SPREAD - the instrument the client asked for - echoes
        // an admin reply: the client's GetInstrument handshake reads exactly one. See Spec.md.
        const Data::InstrumentHeader& instrumentHeader = _serverContext.GetInstrumentHeader(allocateInstrument.InstrumentHeaderId).GetReadonlyRef();
        if (instrumentHeader.Definition.InstrumentType == Data::InstrumentType::Spread)
        {
            Provider::AllocateInstrument allocateLegInstrument = allocateInstrument;
            Data::LeggedHeader leggedHeader = instrumentHeader.AsLegged();
            for (const Data::LegHeader& legHeader : leggedHeader.Legs())
            {
                allocateLegInstrument.InstrumentHeaderId = legHeader.InstrumentHeaderId;
                OnAllocateInstrument(clientId, allocateLegInstrument, /*writeAdminReply*/ false);
            }
        }

        OnAllocateInstrument(clientId, allocateInstrument, /*writeAdminReply*/ true);
    }

private:
    void OnAllocateInstrument(int32_t clientId, Provider::AllocateInstrument& allocateInstrument, bool writeAdminReply)
    {
        int32_t instrumentId = OnAllocateInstrument(allocateInstrument);

        _serverContext.AllocateInstrument(clientId, instrumentId);

        // Strategy 0 is the ServerStrategy: it holds the union of every client's allocations (see Spec.md).
        if (clientId != Execution::OrderIdAllocator::ServerStrategyId)
            _serverContext.AllocateInstrument(Execution::OrderIdAllocator::ServerStrategyId, instrumentId);

        // After the work, not before: on entry InstrumentId is still -1 and Symbol is empty.
        std::cout << ServerName.string() << "::OnAllocateInstrument()\n" << allocateInstrument.ToString() << std::endl;

        if (AllocateInstrument)
            AllocateInstrument(allocateInstrument);

        // Why last: a step that throws after the reply would make ReadAdmin send a refusal as well, a second reply the client never reads
        if (writeAdminReply)
            WriteToAdmin(clientId, allocateInstrument);
    }

public:
    // A client's position in an instrument it already reads. A spread's legs first: the client tracks leg positions and
    // fills, and only the spread, the position the client asked for, echoes an admin reply (as OnAllocateInstrument).
    void OnAllocatePosition(int32_t clientId, Provider::AllocatePosition& allocatePosition)
    {
        int32_t instrumentId = allocatePosition.InstrumentId;
        _serverContext.ThrowIfInstrumentIdOutOfRange(instrumentId);
        const Data::InstrumentHeader& instrumentHeader = _serverContext.GetInstrumentHeaderByInstrumentId(instrumentId).GetReadonlyRef();
        if (instrumentHeader.Definition.InstrumentType == Data::InstrumentType::Spread)
        {
            Data::LeggedHeader leggedHeader = instrumentHeader.AsLegged();
            for (const Data::LegHeader& legHeader : leggedHeader.Legs())
                OnAllocatePosition(clientId, _serverContext.GetInstrumentHeader(legHeader.InstrumentHeaderId).GetReadonlyRef().State.InstrumentId);
        }

        OnAllocatePosition(clientId, instrumentId);
        allocatePosition.ClientId = clientId;
        WriteToAdmin(clientId, allocatePosition);
        std::cout << ServerName.string() << "::OnAllocatePosition()\n" << allocatePosition.ToString() << std::endl;
    }

private:
    void OnAllocatePosition(int32_t clientId, int32_t instrumentId)
    {
        // The server's own position rows first: the instrument's first position makes them
        _serverContext.AllocatePosition(instrumentId);
        _serverContext.AllocatePosition(clientId, instrumentId);

        // Strategy 0 is the ServerStrategy: it holds the union of every client's positions (see Spec.md).
        if (clientId != Execution::OrderIdAllocator::ServerStrategyId)
            _serverContext.AllocatePosition(Execution::OrderIdAllocator::ServerStrategyId, instrumentId);

        // Remember this client now trades the instrument's CoreGroup, so ReadExecution polls that channel.
        int32_t coreGroupId = _serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId;
        _clientIdsByCoreGroupId[static_cast<size_t>(coreGroupId)].AtomicSet(clientId);
    }

public:

    // One fill event is ONE atomic call: the OrderState plus a span of fills, in this order -
    // fills[0] = the order's own instrument (for a spread: spread id/units/price, volume
    // accounting only), then one fill per leg (order's OrderId with only InstrumentId rewritten,
    // quantity = spread qty x weight, Price = the leg price straight off the wire). An outright
    // ER is the same call with a 1-element span. Never route the state and its fills as two
    // independent calls - that split caused the live PositionExceedsRiskLimit incident.
    void OnFill(Execution::OrderState& orderState, std::span<Execution::Fill> fills)
    {
        const Execution::OrderState& existingOrderState = _serverContext.GetOrderState(orderState.OrderHeader.OrderId).GetReadonlyRef();

        if (existingOrderState.OrderHeader.OrderId != orderState.OrderHeader.OrderId)
        {
            throw std::out_of_range("Server.OnFill: unknown clientOrderId (Parameter 'orderState')");
        }

        // A resent fill (iLink PossRetransFlag) repeats a cumulative filled quantity the row already holds: drop it whole.
        if (std::abs(orderState.QuantityFilled) <= std::abs(existingOrderState.QuantityFilled))
            return;

        // Why no stamp here: the receiver gave the state and its fills one NIC stamp, which keeps ring order (state, fill, position) in the audit
        for (const Execution::Fill& fill : fills)
        {
            // Leg ids differ from the order's only in the InstrumentId bits, so GlobalIndex (client +
            // local slot) is the belongs-to-this-order check plain id equality can no longer be.
            if (fill.OrderHeader.OrderId.GlobalIndex() != orderState.OrderHeader.OrderId.GlobalIndex())
            {
                throw std::out_of_range("Server.OnFill: fill does not belong to the order (Parameter 'fills')");
            }
        }

        int32_t strategyId = orderState.OrderHeader.OrderId.StrategyId();

        // The fill is atomic - no torn orderstate/position reads by clients. Acquire in fills
        // order, server row before local row per instrument: single-writer makes this a mirror
        // convention, not deadlock avoidance. WriteOrderState, not OnOrderState: row write +
        // ledger only - the forwards and callbacks run after release below.
        for (const Execution::Fill& fill : fills)
        {
            int32_t instrumentId = fill.OrderHeader.OrderId.InstrumentId();
            _serverContext.GetPositionHeader(instrumentId).AcquireLock();
            _serverContext.GetPositionHeader(strategyId, instrumentId).AcquireLock();
        }

        WriteOrderState(orderState);

        for (const Execution::Fill& fill : fills)
        {
            int32_t instrumentId = fill.OrderHeader.OrderId.InstrumentId();
            Data::Instrument& instrument = _serverContext.GetInstrument(instrumentId);
            _serverContext.GetPositionHeader(instrumentId).GetRef().OnFill(fill, instrument);
            _serverContext.GetPositionHeader(strategyId, instrumentId).GetRef().OnFill(fill, instrument);
            _riskLayer.OnFill(fill);
        }

        for (size_t i = fills.size(); i-- > 0; )
        {
            int32_t instrumentId = fills[i].OrderHeader.OrderId.InstrumentId();
            _serverContext.GetPositionHeader(strategyId, instrumentId).ReleaseLock();
            _serverContext.GetPositionHeader(instrumentId).ReleaseLock();
        }

        int32_t coreGroupId = _serverContext.GetInstrument(orderState.OrderHeader.OrderId.InstrumentId()).Header().State.CoreGroupId;
        WriteToExecution(existingOrderState);
        for (const Execution::Fill& fill : fills)
        {
            WriteToExecution(strategyId, coreGroupId, fill);
            WriteToExecution(strategyId, coreGroupId, _serverContext.GetPositionHeader(strategyId, fill.OrderHeader.OrderId.InstrumentId()).GetRef());
        }

        for (const Execution::Fill& fill : fills)
        {
            WriteToAudit(coreGroupId, fill);
            WriteToAudit(coreGroupId, _serverContext.GetPositionHeader(fill.OrderHeader.OrderId.InstrumentId()).GetRef());
        }

        if (OrderState)
            OrderState(existingOrderState);
        if (Fill)
            for (const Execution::Fill& fill : fills)
                Fill(fill);
    }

    // The exchange sends a trade ahead of the book message that tells the same change: the book takes the trade's lots at once.
    // Only the trade is broadcast: a client takes the same lots off its own book the same way (see Spec.md "A trade moves the book").
    // src is the whole message, trade.SizeOf() bytes.
    void OnTrade(const Data::Trade& trade, std::span<const uint8_t> src)
    {
        int32_t instrumentId = trade.TickHeader.InstrumentId;

        Socket::SharedArrayEntry<Data::MarketByPrice64>& entry = _serverContext.GetMarketByPrice64(instrumentId);
        alignas(Data::MarketByPrice) uint8_t deltaBuffer[Data::Trade::s_maxSizeOfDelta];   // the levels' change, not broadcast: a client works it out from the trade
        std::span<uint8_t> deltaSpan(deltaBuffer, static_cast<size_t>(trade.SizeOfDelta()));

        // Why the ring write is inside the lock: a client copying the book never sees it changed with its message not yet on the ring (see Spec.md)
        entry.AcquireLock();
        entry.GetRef().OnTrade(trade, src, deltaSpan);
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(src);   // as C#: the caller's span is the trade (CME's is exactly trade.SizeOf())
        entry.ReleaseLock();
    }

    // Opens (once) the per-instrument broadcast ring this server writes market data to.
    void OpenInstrumentData(int32_t instrumentId, const std::string& symbol)
    {
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            return;
        std::string name = Socket::SocketChannel::GetInstrumentDataName(ServerName.string(), symbol);
        _instrumentData[static_cast<size_t>(instrumentId)] = std::make_unique<Socket::WriteOnlySocket>(name, Socket::SharedMemory::CreateOrOpen(name, Socket::SocketChannel::InstrumentDataChannelLength));
        _instrumentData[static_cast<size_t>(instrumentId)]->Recover();
    }

    // Broadcast a trade or a generic tick verbatim to the instrument's ring.
    template <typename T> requires Tools::PlainOldData<T>
    void WriteToInstrumentData(const T& tick)
    {
        int32_t instrumentId = tick.TickHeader.InstrumentId;
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(tick);
    }

private:
    // Moves the instrument's status; the exchange closing it ends its session: its product group's message-efficiency day and its fills count (see Spec.md)
    void OnTradingStatusUpdate(Data::InstrumentState& instrumentState, const Data::TradingStatusUpdate& tradingStatusUpdate)
    {
        if (instrumentState.TradingStatus != tradingStatusUpdate.TradingStatus)
        {
            // Why: the time before the status, so a reader that sees the new status sees its time (see Spec.md)
            instrumentState.TradingStatusTimestamp = tradingStatusUpdate.TickHeader.ExchangeTimestamp;
            std::atomic_ref<Data::TradingStatus>(instrumentState.TradingStatus).store(tradingStatusUpdate.TradingStatus, std::memory_order_release);
        }
        if (Data::TradingStatuses::IsClosed(tradingStatusUpdate.TradingStatus))
        {
            EndMessageEfficiencyDay(instrumentState, tradingStatusUpdate);
            _riskLayer.OnSessionClosed(tradingStatusUpdate.TickHeader.InstrumentId);
        }
    }

    // Moves one side of the price band; a deleted limit leaves that side unbounded
    static void OnPriceLimitUpdate(Data::InstrumentState& instrumentState, const Data::PriceLimitUpdate& priceLimitUpdate)
    {
        bool isUpperPriceLimit = priceLimitUpdate.Side == Data::Side::Buy;
        int32_t& ticksBound = isUpperPriceLimit ? instrumentState.UpperTicksBound : instrumentState.LowerTicksBound;
        int32_t unboundedTicks = isUpperPriceLimit ? std::numeric_limits<int32_t>::max() : std::numeric_limits<int32_t>::min();
        std::atomic_ref<int32_t>(ticksBound).store(priceLimitUpdate.StatisticHeader.IsDeleted ? unboundedTicks : priceLimitUpdate.Ticks, std::memory_order_release);
    }

    // Moves the price grid when the tick says a new one; a day's restatement of the same grid changes nothing
    static void OnTickSizeUpdate(Data::InstrumentHeader& instrumentHeader, const Data::TickSizeUpdate& tickSizeUpdate)
    {
        if (instrumentHeader.State.TickSize == tickSizeUpdate.TickSize)
            return;
        // Why refused: a variable-tick instrument's grid is its rule's finest step and its rule's bands are counted in it (see Spec.md "Tick bands")
        if (instrumentHeader.Definition.TickRuleType != Data::TickRuleType::None)
            throw std::runtime_error(std::format("Server.OnTickSizeUpdate: tick size {} for instrument {}, which is on tick rule {}, must not happen; the converter must not write one", FormatDouble(tickSizeUpdate.TickSize), tickSizeUpdate.TickHeader.InstrumentId, Tools::EnumName(instrumentHeader.Definition.TickRuleType)));
        instrumentHeader.State.SetTickSize(tickSizeUpdate.TickSize);
    }

public:
    /// Publishes a generic tick; one that changes the instrument's header changes it first, so a reader that sees the tick sees
    /// its header (see Spec.md "Generic ticks"). The lib primitive for CME SecurityStatus / secdef tag 1682 / snapshot status
    /// and every statistic: the vendor layer folds its sources to this one call. The header stores are their fields' only
    /// writers after load (no seq bump needed); the ring write is NOT thread-safe - call this on the thread that already
    /// writes this instrument's ring.
    void OnGenericTick(const Data::Tick& tick)
    {
        // Step 1: the instrument's header
        Data::InstrumentHeader& instrumentHeader = _serverContext.GetInstrumentHeaderByInstrumentId(tick.TickHeader.InstrumentId).GetRef();

        // Step 2: what the tick changes in it
        switch (tick.TickHeader.GenericTickType)
        {
            case Data::GenericTickType::TradingStatus:
                OnTradingStatusUpdate(instrumentHeader.State, tick.As<Data::TradingStatusUpdate>());
                break;
            case Data::GenericTickType::PriceLimit:
                OnPriceLimitUpdate(instrumentHeader.State, tick.As<Data::PriceLimitUpdate>());
                break;
            case Data::GenericTickType::ImpliedMatchingStatus:
                std::atomic_ref<bool>(instrumentHeader.State.IsImpliedMatching).store(tick.As<Data::ImpliedMatchingStatusUpdate>().IsImpliedMatching, std::memory_order_release);
                break;
            case Data::GenericTickType::ShortSaleStatus:
                std::atomic_ref<Data::ShortSaleStatus>(instrumentHeader.AsStock().ShortSaleStatus).store(tick.As<Data::ShortSaleStatusUpdate>().ShortSaleStatus, std::memory_order_release);
                break;
            case Data::GenericTickType::TickSize:
                OnTickSizeUpdate(instrumentHeader, tick.As<Data::TickSizeUpdate>());
                break;
            default:
                break;
        }

        // Step 3: to the instrument's subscribers
        WriteToInstrumentData(tick);
    }

private:
    // Starts the next message-efficiency day of this instrument's product group; in Realtime the day that ended is posted on the
    // audit channel and Logging appends it to the group's file. CoreGroup thread: no I/O.
    void EndMessageEfficiencyDay(const Data::InstrumentState& instrumentState, const Data::TradingStatusUpdate& tradingStatusUpdate)
    {
        Execution::MessageEfficiency& messageEfficiency = _serverContext.GetMessageEfficiency(instrumentState.ProductGroupId).GetRef();
        Execution::MessageEfficiency endedMessageEfficiency = messageEfficiency;
        Tools::DateTime local = Tools::Session::CME().ConvertToLocal(tradingStatusUpdate.TickHeader.ExchangeTimestamp);
        // Why only on a change: every instrument of the group closes; the first ends the day, the rest find it already ended
        if (messageEfficiency.Reset(local) && Tools::Clock::Mode() == Tools::ClockMode::Realtime)
            WriteToAudit(instrumentState.CoreGroupId, endedMessageEfficiency);
    }

    // Posts every product group's message-efficiency row on the audit channel at shutdown; Logging appends each to its group's file,
    // read back when the group is next allocated. Call before the audit link closes: Logging drains it on close.
    void PostMessageEfficiencies()
    {
        int32_t productGroupCount = _serverContext.ServerHeader().GetReadonlyRef().InstrumentIds.Length();
        for (int32_t productGroupId = 0; productGroupId < productGroupCount; productGroupId++)
        {
            Socket::SharedArrayEntry<Execution::MessageEfficiency>& messageEfficiencyEntry = _serverContext.GetMessageEfficiency(productGroupId);
            if (messageEfficiencyEntry.IsEmpty())
                return;
            // Why a plain read: a strategy that died mid-write would make a seqlocked read spin for ever and hang the close
            WriteToAudit(Socket::SocketChannel::Admin, messageEfficiencyEntry.GetReadonlyRef());
        }
    }

public:
    void OnMarketByPrice(const Data::MarketByPrice& marketByPrice, std::span<uint8_t> src)
    {
        int32_t instrumentId = marketByPrice.TickHeader.InstrumentId;
        Socket::SharedArrayEntry<Data::MarketByPrice64>& entry = _serverContext.GetMarketByPrice64(instrumentId);
        Data::MarketByPrice64& mbp64 = entry.GetRef();

        // Snapshot->update conversion writes here. Must outlive the Write() below, since deltaSpan
        // points into it on the snapshot path, so it lives at function scope (not inside the branch).
        // Worst case the diff touches book + snapshot levels = up to 128 per side.
        alignas(Data::MarketByPrice) uint8_t updateBuffer[Data::MarketByPrice::SizeOf(128, 128)];
        std::span<uint8_t> deltaSpan;
        bool isDeltas = false;

        if (marketByPrice.TickHeader.TickType == Data::TickType::MarketByPriceSnapshot)
        {
            alignas(Data::MarketByPrice) uint8_t pastBuffer[Data::MarketByPrice::SizeOf(64, 64)];
            std::span<uint8_t> pastSpan(pastBuffer, sizeof(pastBuffer));
            mbp64.CopyToSnapshot(instrumentId, pastSpan);

            Data::MarketByPrice& update = Data::MarketByPrice::SnapshotAsUpdate(pastSpan, src, std::span<uint8_t>(updateBuffer, sizeof(updateBuffer)));
            deltaSpan = std::span<uint8_t>(updateBuffer, static_cast<size_t>(update.SizeOf()));

            entry.AcquireLock();
            isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
        }
        else if (marketByPrice.TickHeader.TickType == Data::TickType::MarketByPriceUpdate)
        {
            deltaSpan = src;

            entry.AcquireLock();
            isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
        }
        else if (marketByPrice.TickHeader.TickType == Data::TickType::MarketByPriceDelta)
        {
            deltaSpan = src;
            entry.AcquireLock();
            isDeltas = mbp64.TrySet(deltaSpan);
        }
        else
            return;

        // Why the ring write is inside the lock: a client copying the book never sees it changed with its message not yet on the ring (see Spec.md)
        if (isDeltas && _instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(std::span<const uint8_t>(deltaSpan.data(), deltaSpan.size()));
        entry.ReleaseLock();
    }

    // Canonical return-channel writer. EVERY write to a CoreGroup channel (fill, state, reject,
    // position) funnels through here. The CoreGroup thread is the only writer today; the
    // per-CoreGroup spinlock stays so a rare off-thread writer on the same CCD can never tear the
    // SPSC ring, and an uncontended lock costs nothing on this (hot) path.
    template <typename T> requires Tools::PlainOldData<T>
    void WriteToExecution(int32_t clientId, int32_t coreGroupId, const T& value)
    {
        Tools::RAIISpinLock lock(_recvFromExchangeLocks[static_cast<size_t>(coreGroupId)].Flag);
        _serverSocket.Write(clientId, coreGroupId, value);
    }

    // Convenience overload for the order/admin/reject paths: derive (clientId, CoreGroupId) from the
    // message's OrderHeader, then funnel through the locked writer above.
    template <typename T> requires Tools::PlainOldData<T>
    void WriteToExecution(const T& value)
    {
        const Execution::OrderHeader& orderHeader = value.OrderHeader;
        int32_t coreGroupId = _serverContext.GetInstrument(orderHeader.OrderId.InstrumentId()).Header().State.CoreGroupId;
        WriteToExecution(orderHeader.OrderId.ClientId(), coreGroupId, value);
    }

    // Per-CoreGroup audit: channelId == CoreGroupId (0 = admin). Each CoreGroup thread owns its own
    // audit channel and admin owns channel 0, so every channel is single-writer => no lock and no
    // cross-CCD bounce on the fill path.
    template <typename T> requires Tools::PlainOldData<T>
    void WriteToAudit(int32_t channelId, const T& value)
    {
        _audit.Write(channelId, value);
    }

    template <typename T> requires Tools::PlainOldData<T>
    void WriteToAdmin(int32_t clientId, const T& value)
    {
        _serverSocket.Write(clientId, Socket::SocketChannel::Admin, value);
    }

    void Stop()
    {
        _serverSocket.Stop();
    }

    void Dispose()
    {
        if (_isDisposed)
            return;
        _isDisposed = true;

        _serverSocket.Dispose();

        for (std::unique_ptr<Socket::WriteOnlySocket>& instrumentData : _instrumentData)
        {
            if (instrumentData)
                instrumentData->Dispose();
        }

        // Why after the server socket: its listen thread, the injection sockets' writer, has stopped
        for (std::unique_ptr<Socket::InProcessSocket<Execution::OrderTarget>>& orderTargetSocket : _orderTargetSockets)
        {
            if (orderTargetSocket)
                orderTargetSocket->Dispose();
        }

        // Why after the server socket: its admin thread, the admin channel's only other writer, has stopped
        if (Tools::Clock::Mode() == Tools::ClockMode::Realtime)
            PostMessageEfficiencies();
        _audit.Dispose();
        _loggingServer.Dispose();
        _serverContext.Dispose();
        _serverHeaderBox.Dispose();
    }

    void LoadClients(const Tools::Timestamp date)
    {
        std::filesystem::path clientsFilePath = _serverContext.GetClientsFilePath(date);
        if (!std::filesystem::exists(clientsFilePath))
            return;
        std::ifstream clientsFile(clientsFilePath);
        if (!clientsFile.is_open())
        {
            int errorNumber = errno;
            ThrowIoException(errorNumber, clientsFilePath, /*isDirectory*/ !std::filesystem::exists(clientsFilePath.parent_path()));
        }
        std::string line;
        while (std::getline(clientsFile, line))
        {
            if (Tools::Text::IsWhiteSpace(line))
                continue;

            Socket::SocketHeader socketHeader = Tools::Json::Deserialize<Socket::SocketHeader>(line);
            socketHeader.ClientId = _serverContext.AllocateClientId(socketHeader);
            // At startup a refused client is a broken clients file, not a connect to answer: stop loudly
            if (socketHeader.ClientId < 0)
                throw std::logic_error("Server.LoadClients: " + socketHeader.ClientName.ToString() + " refused: " + Tools::EnumName(static_cast<Socket::ConnectRefusal>(socketHeader.ClientId)) + ".");
            _serverSocket.CreateDetatchedClient(socketHeader);
            OnClientAllocated(socketHeader);
        }
        if (clientsFile.bad())
            ThrowIoException(errno, clientsFilePath, /*isDirectory*/ false);
    }

    void LoadInstruments(const Tools::Timestamp date)
    {
        std::filesystem::path instrumentsFilePath = _serverContext.GetInstrumentsFilePath(date);
        if (!std::filesystem::exists(instrumentsFilePath))
            return;
        std::ifstream instrumentsFile(instrumentsFilePath);
        if (!instrumentsFile.is_open())
        {
            int errorNumber = errno;
            ThrowIoException(errorNumber, instrumentsFilePath, /*isDirectory*/ !std::filesystem::exists(instrumentsFilePath.parent_path()));
        }
        std::string line;
        while (std::getline(instrumentsFile, line))
        {
            if (Tools::Text::IsWhiteSpace(line))
                continue;

            Provider::AllocateInstrument allocateInstrument = Tools::Json::Deserialize<Provider::AllocateInstrument>(line);
            allocateInstrument.InstrumentHeaderId = _serverContext.GetInstrumentHeaderIdByExchangeInstrumentId(allocateInstrument.ExchangeInstrumentId);
            if (allocateInstrument.InstrumentHeaderId < 0)
            {
                std::cout << "Server.LoadInstruments: " << allocateInstrument.Symbol.ToString() << " (exchange instrument id "
                          << allocateInstrument.ExchangeInstrumentId << ") is no longer listed; not restored." << std::endl;
                continue;
            }
            // The full client path, not the server-only one: it restores the client and ServerStrategy
            // allocations and fires AllocateInstrument, which the CME adapter needs to rebuild routers
            // and market data for orders still working at the exchange after a restart.
            OnAllocateInstrument(allocateInstrument.ClientId, allocateInstrument);
        }
        if (instrumentsFile.bad())
            ThrowIoException(errno, instrumentsFilePath, /*isDirectory*/ false);
    }

    // At startup, loads every position this server holds that is not flat, whether or not anyone asks for it: its own (the
    // instrument, the server's rows and strategy 0's) and each strategy's whose last position line this server wrote (the
    // strategy's name is given a client id with no process behind it), so a workspace shows the positions and can trade them
    // out (see Spec.md "A position the server holds is always loaded"). Call once the instrument headers are published and
    // before Connect(). Throws, after loading the rest, if a file names an instrument that is not listed.
    void LoadPositions()
    {
        std::vector<std::string> unlistedSymbols;

        // Step 1: the server's own positions (the instrument, then the server's rows and strategy 0's)
        for (const std::filesystem::path& positionFilePath : GetPositionFilePaths(ServerContext::GetPositionsDirectoryPath(_serverContext.DirectoryPath)))
        {
            int32_t instrumentHeaderId = -1;
            if (!TryGetLoadableInstrumentHeaderId(positionFilePath, /*isServerNameRequired*/ false, unlistedSymbols, instrumentHeaderId))
                continue;
            Provider::AllocateInstrument allocateInstrument;
            allocateInstrument.InstrumentHeaderId = instrumentHeaderId;
            allocateInstrument.ClientId = Execution::OrderIdAllocator::ServerStrategyId;
            OnAllocateInstrument(Execution::OrderIdAllocator::ServerStrategyId, allocateInstrument, /*writeAdminReply*/ false);
            _serverContext.AllocatePosition(allocateInstrument.InstrumentId);
            _serverContext.AllocatePosition(Execution::OrderIdAllocator::ServerStrategyId, allocateInstrument.InstrumentId);
        }

        // Step 2: each strategy's positions that this server wrote. Why not strategy 0's folder or a GUI's: strategy 0 is loaded above, and a GUI books to its principal
        // As C#'s Directory.EnumerateDirectories: the directory's own order, and a missing Strategies folder throws
        for (const std::filesystem::directory_entry& clientEntry : std::filesystem::directory_iterator(ClientContext::DirectoriesPath()))
        {
            if (!clientEntry.is_directory())
                continue;
            const std::filesystem::path& clientName = clientEntry.path();
            std::filesystem::path positionsDirectoryPath = ServerContext::GetPositionsDirectoryPath(clientName);
            bool isStrategy = clientName.string() != _serverContext.ServerStrategyName.string() && !IsGuiName(clientName.string()) && std::filesystem::is_directory(positionsDirectoryPath);
            if (!isStrategy)
                continue;
            for (const std::filesystem::path& positionFilePath : GetPositionFilePaths(positionsDirectoryPath))
            {
                int32_t instrumentHeaderId = -1;
                if (!TryGetLoadableInstrumentHeaderId(positionFilePath, /*isServerNameRequired*/ true, unlistedSymbols, instrumentHeaderId))
                    continue;
                int32_t clientId = AllocateDetachedClient(clientName.string());
                Provider::AllocateInstrument allocateInstrument;
                allocateInstrument.InstrumentHeaderId = instrumentHeaderId;
                allocateInstrument.ClientId = clientId;
                // Why with its admin reply, though no process reads it: Logging's tap names the client's fill and position files from it
                OnAllocateInstrument(clientId, allocateInstrument);
                OnAllocatePosition(clientId, allocateInstrument.InstrumentId);
            }
        }

        if (!unlistedSymbols.empty())
        {
            std::string symbols;
            for (const std::string& symbol : unlistedSymbols)
                symbols += (symbols.empty() ? "" : ", ") + symbol;
            throw std::runtime_error("Server.LoadPositions: " + symbols + ", must be listed instruments: the server holds a position in each; flatten its position file if the contract has expired, or publish its instrument and restart");
        }
    }

private:
    // True for any GUI's name, beside the server ("<principal>_GUI<n>") or on a remote desk ("<principal>_GUI<n>@<machine>").
    // C#'s ManualClient.IsGuiName: C++ has no ManualClient, so it stays here, private.
    static bool IsGuiName(const std::string& clientName)
    {
        size_t machineIndex = clientName.rfind('@');
        int32_t guiNumber = 0;
        return GetGuiSuffixIndex(clientName, machineIndex != std::string::npos && machineIndex > 0 ? machineIndex : clientName.size(), guiNumber) > 0;
    }

    // Where the "_GUI<n>" that ends at nameEnd starts, with its n; -1 (n 0) when the name has none there (C# Client.GetGuiSuffixIndex).
    static int64_t GetGuiSuffixIndex(const std::string& name, size_t nameEnd, int32_t& guiNumber)
    {
        // C#'s LastIndexOf("_GUI", nameEnd - 1, Ordinal): the whole "_GUI" lies in [0, nameEnd)
        size_t suffixIndex = nameEnd >= 4 ? name.rfind("_GUI", nameEnd - 4) : std::string::npos;
        guiNumber = 0;
        bool isGuiSuffix = suffixIndex != std::string::npos && suffixIndex > 0 && TryParseInt32(std::string_view(name).substr(suffixIndex + 4, nameEnd - suffixIndex - 4), guiNumber);
        return isGuiSuffix ? static_cast<int64_t>(suffixIndex) : -1;
    }

    // .NET int.TryParse(span) with NumberStyles.Integer, invariant culture: optional white space around, an optional sign,
    // at least one digit, within Int32; trailing '\0's are allowed as .NET allows them. value is 0 on failure.
    static bool TryParseInt32(std::string_view text, int32_t& value)
    {
        auto isWhite = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
        value = 0;
        size_t i = 0;
        while (i < text.size() && isWhite(text[i]))
            i++;
        bool isNegative = false;
        if (i < text.size() && (text[i] == '+' || text[i] == '-'))
            isNegative = text[i++] == '-';
        size_t digitsStart = i;
        int64_t magnitude = 0;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9')
        {
            magnitude = magnitude * 10 + (text[i++] - '0');
            if (magnitude > 2147483648LL)
                return false;
        }
        if (i == digitsStart)
            return false;
        while (i < text.size() && isWhite(text[i]))
            i++;
        while (i < text.size() && text[i] == '\0')
            i++;
        if (i != text.size() || (!isNegative && magnitude > 2147483647LL))
            return false;
        value = static_cast<int32_t>(isNegative ? -magnitude : magnitude);
        return true;
    }

    // The *.position files of a Positions folder in the directory's own order, as C#'s Directory.EnumerateFiles; a missing folder throws.
    static std::vector<std::filesystem::path> GetPositionFilePaths(const std::filesystem::path& positionsDirectoryPath)
    {
        std::vector<std::filesystem::path> positionFilePaths;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(positionsDirectoryPath))
            if (entry.is_regular_file() && entry.path().extension() == ".position")
                positionFilePaths.push_back(entry.path());
        return positionFilePaths;
    }

    // The instrument of a position file that is to be loaded. False for an empty or flat file; for a strategy's file whose last line
    // another server wrote, or no server (a line from before 2026-12-04); and for a symbol that is not listed, which is added to unlistedSymbols.
    bool TryGetLoadableInstrumentHeaderId(const std::filesystem::path& positionFilePath, bool isServerNameRequired, std::vector<std::string>& unlistedSymbols, int32_t& instrumentHeaderId)
    {
        instrumentHeaderId = -1;
        std::optional<std::string> positionLine = Tools::ReadLastLine(positionFilePath.string());
        if (!positionLine || Tools::Json::Deserialize<Execution::PositionHeader>(positionLine.value()).Quantity == 0)
            return false;
        if (isServerNameRequired && GetServerName(positionLine.value()) != ServerName.string())
            return false;

        std::string symbol = positionFilePath.stem().string();
        instrumentHeaderId = _serverContext.GetInstrumentHeaderIdBySymbol(symbol);
        if (instrumentHeaderId < 0 && std::find(unlistedSymbols.begin(), unlistedSymbols.end(), symbol) == unlistedSymbols.end())
            unlistedSymbols.push_back(symbol);
        return instrumentHeaderId >= 0;
    }

    // The server that wrote a position line (Logging writes it into each line of a client's position files, as "ServerName" inside
    // "OrderHeader"), or "" when the line names none.
    static std::string GetServerName(const std::string& positionLine)
    {
        // Why optional: C#'s GetString() gives null for a JSON null, and ?? "" makes it ""; glaze refuses null into a std::string
        struct OrderHeaderServerName { std::optional<std::string> ServerName; };
        struct PositionLineServerName { OrderHeaderServerName OrderHeader; };
        PositionLineServerName positionLineServerName{};
        glz::error_ctx error = glz::read<glz::opts{ .error_on_unknown_keys = false }>(positionLineServerName, positionLine);
        // As C#'s JsonDocument.Parse / GetString: a line that does not parse this way throws
        if (error)
            throw std::runtime_error("Server.GetServerName: " + glz::format_error(error, positionLine));
        return positionLineServerName.OrderHeader.ServerName.value_or("");
    }

    // The id of the client of this name; one the server has not seen is created Detached, with no process behind it, as LoadClients creates a persisted one.
    int32_t AllocateDetachedClient(const std::string& clientName)
    {
        int32_t clientId = -1;
        if (_serverContext.TryGetClientId(Tools::String256(clientName), clientId))
            return clientId;

        Socket::SocketHeader socketHeader(ServerName.string(), clientName, Socket::SocketChannel::ChannelLengths, Socket::SocketChannel::ChannelLengths, /*clientProcessId*/ 0);
        socketHeader.ClientId = _serverContext.AllocateClientId(socketHeader);
        if (socketHeader.ClientId < 0)
            throw std::runtime_error("Server.AllocateDetachedClient: " + clientName + " refused: " + Tools::EnumName(static_cast<Socket::ConnectRefusal>(socketHeader.ClientId)) + ", must be given a client id to load its positions; free a client id and restart");
        _serverSocket.CreateDetatchedClient(socketHeader);
        OnClientAllocated(socketHeader);
        return socketHeader.ClientId;
    }

public:
    void SaveClient(const Socket::SocketHeader& socketHeader, const Tools::Timestamp date)
    {
        std::filesystem::path clientsFilePath = _serverContext.GetClientsFilePath(date);
        std::string line = Tools::Json::SerializeToLine(socketHeader);
        AppendAllLines(clientsFilePath, line);
    }

    void SaveInstrument(const Provider::AllocateInstrument& allocateInstrument, const Tools::Timestamp date)
    {
        std::filesystem::path instrumentsFilePath = _serverContext.GetInstrumentsFilePath(date);
        std::string line = Tools::Json::SerializeToLine(allocateInstrument);
        AppendAllLines(instrumentsFilePath, line);
    }

private:
    // .NET's File.AppendAllLines with one line: the line and a newline appended, the file created if missing; throws as .NET does when
    // the file cannot be opened or written.
    static void AppendAllLines(const std::filesystem::path& filePath, const std::string& line)
    {
        int fileDescriptor = ::open(filePath.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
        if (fileDescriptor < 0)
            ThrowIoException(errno, filePath, /*isDirectory*/ true);   // Why the directory: with O_CREAT only a missing directory gives ENOENT
        std::string text = line + "\n";
        size_t writtenLength = 0;
        while (writtenLength < text.size())
        {
            ssize_t length = ::write(fileDescriptor, text.data() + writtenLength, text.size() - writtenLength);
            if (length < 0 && errno == EINTR)
                continue;
            if (length < 0)
            {
                int errorNumber = errno;
                ::close(fileDescriptor);
                ThrowIoException(errorNumber, filePath, /*isDirectory*/ false);
            }
            writtenLength += static_cast<size_t>(length);
        }
        ::close(fileDescriptor);
    }

    // C#'s MemoryMarshal.AsRef<T>(span) / Read<T>(span): a message shorter than T throws, so it is never acted on with fields read past its end
    template <typename T>
    static const T& AsRef(std::span<const uint8_t> span)
    {
        if (span.size() < sizeof(T))
            throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'length')");
        return *reinterpret_cast<const T*>(span.data());
    }

    // The exception .NET raises for a failed file call with this errno (Interop.GetExceptionForIoErrno), with its message; isDirectory
    // blames a missing directory rather than a missing file, as .NET does when it creates the file or its directory is gone.
    [[noreturn]] static void ThrowIoException(int errorNumber, const std::filesystem::path& filePath, bool isDirectory)
    {
        std::string path = filePath.string();
        switch (errorNumber)
        {
            case ENOENT:
                throw std::runtime_error(isDirectory ? "Could not find a part of the path '" + path + "'." : "Could not find file '" + path + "'.");
            case EACCES:
            case EBADF:
            case EPERM:
                throw std::runtime_error("Access to the path '" + path + "' is denied.");
            case ENAMETOOLONG:
                throw std::runtime_error("The path '" + path + "' is too long, or a component of the specified path is too long.");
            default:
                throw std::runtime_error(std::string(std::strerror(errorNumber)) + " : '" + path + "'");
        }
    }

    void OnClientAllocated(const Socket::SocketHeader& socketHeader)
    {
        std::cout << ServerName.string() << "::OnClientAllocated()\n" << socketHeader.ToString() << std::endl;

        // this is the open signal for the logger
        _loggingServer.Write(socketHeader);
        if(AllocateClient)
            AllocateClient(socketHeader);
    }

    // Fired by the listen thread only (exactly-once per close - see Spec.md "Socket close
    // protocol"), which is what lets the cross-segment TryCloseOutOrders and bitset clearing live
    // here instead of a hub-side PollDisconnects.
    void OnClientClosed(int32_t clientId)
    {
        // A full fence: a CoreGroup thread that reads the new request also sees the client Detached
        _drainRequestAtCloseByClientId[static_cast<size_t>(clientId)] = _drainRequest.Value.fetch_add(1, std::memory_order_seq_cst) + 1;
        TryCloseOutOrders(clientId);

        int32_t coreGroupsIdsCount = static_cast<int32_t>(_clientIdsByCoreGroupId.size());
        for(int32_t coreGroupId = 0; coreGroupId < coreGroupsIdsCount; coreGroupId++)
        {
            _clientIdsByCoreGroupId[static_cast<size_t>(coreGroupId)].AtomicClear(clientId);
        }

        if(ClientClosed)
            ClientClosed(clientId);
    }

    void OnClientOpened(int32_t clientId)
    {
        std::cout << "OnClientOpened: clientId " << clientId << std::endl;
        for (int32_t instrumentId : _serverContext.GetPositionIdsByClientId(clientId).GetReadonlyRef())
        {
            _clientIdsByCoreGroupId[_serverContext.GetInstrument(instrumentId).Header().State.CoreGroupId].AtomicSet(clientId);
            std::cout << "Trades instrumentId " << instrumentId << " (" << _serverContext.GetInstrument(instrumentId).Symbol() << ")" << std::endl;
        }
    }

    void OnClientDeallocated(const Socket::SocketHeader& socketHeader)
    {
        Socket::SocketHeader clientSocketHeaderCopy = socketHeader;
        clientSocketHeaderCopy.ClientToServerChannelCount = 0;
        clientSocketHeaderCopy.ServerToClientChannelCount = 0;
         // this is the close signal for logger
        _loggingServer.Write(clientSocketHeaderCopy);
    }
};

}
//END_FILE HFT/Provider/Server.hpp