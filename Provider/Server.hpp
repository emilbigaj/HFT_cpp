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
#include "ByteQueue.hpp"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

class Server
{
public:
    const std::filesystem::path ServerName;
private:
    const Socket::LetterBox<ServerHeader> _serverHeaderBox;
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

    // Guards WriteToExecution (return channel, S->C). One thread per CoreGroup runs both the
    // exchange reads and the client reads, so this is uncontended insurance, not mutual exclusion.
    std::array<ExecutionLock, 8> _recvFromExchangeLocks;

    // Guards the PRODUCER end of the injection queue below. Producers are the hub and the listen
    // thread's client-close cancels; the ReadExecution(cg) thread is the sole reader (SPSC read side).
    std::array<ExecutionLock, 8> _sendToExchangeLocks;

    // Per-CoreGroup OrderTarget injection queue: hub + listen-thread cancels EnqueueOrderTarget() here, the
    // ReadExecution(cg) thread drains and sends, so it stays the sole order sender. unique_ptr: non-movable.
    std::array<std::unique_ptr<Tools::ByteQueue>, 8> _orderTargetQueues;

    // Per CoreGroup: which clients trade it (= the clients ReadExecution(coreGroupId) polls). Set on the
    // admin thread at instrument allocation, read on the exec threads => atomic ops. Indexed by
    // CoreGroupId; a set bit is a clientId. Sized to highest CoreGroupId + 1 in the ctor.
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
    // A silent default: in the dispatchers hid a real bug on the C# side for weeks — a zeroed
    // Header::Type made every risk-limit edit a no-op with no reject and no log line. Counted, not
    // swallowed.
    uint64_t UnknownAdminMessages = 0;
    uint64_t UnknownExecutionMessages = 0;


    Provider::ServerContext& Context()
    {
        return _serverContext;
    }
    Provider::LoggableManager& LoggableManager()
    {
        return _loggableManager;
    }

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
      // Directories first, as C#: before the header box publishes and the shared arrays are built.
      _serverHeaderBox((InitDirectories(), ServerContext::Connect(serverHeader))),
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

        // One OrderTarget injection queue per EXECUTION CoreGroup (admin carries no order targets).
        for (int32_t coreGroupId : serverHeader.CoreGroupIds)
            if (coreGroupId != Socket::SocketChannel::Admin)
                _orderTargetQueues[static_cast<size_t>(coreGroupId)] = std::make_unique<Tools::ByteQueue>(Tools::Memory::SmallPageLength);

        // Rate-limit rows are no longer seeded here: ServerContext (write mode) loads each
        // CoreGroup's .coregroup file and its .ratelimit by name - New Release, Certification and
        // Production publish different limits, so the number is per server directory (see Spec.md).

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

    // Starts the listen thread. Call after LoadClients()/LoadInstruments() so the poll thread
    // cannot race them for the same clientId. Persistance comes from the ServerHeader, not here.
    void Connect()
    {
        _serverSocket.Listen();
    }

    template <typename T> requires Tools::PlainOldData<T>
    inline static std::filesystem::path GetSeriesFilePath(const std::filesystem::path& seriesDirectoryPath, const std::string& name)
    {
        std::string fileName = name + "." + Tools::GetTypeName<T>();
        return seriesDirectoryPath / fileName;
    }

    template <typename T> requires Tools::PlainOldData<T>
    Series<T>& NewSeries(const std::string& name)
    {
        std::filesystem::path filePath = GetSeriesFilePath<T>(_serverContext.SeriesDirectoryPath, name);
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


    // Producer API for the injection queue (derives cg from the instrument). Hub + listen-thread cancels call this
    // instead of sending; writers serialise on _sendToExchangeLocks, full queue spins (never drops).
    void EnqueueOrderTarget(const Execution::OrderTarget& orderTarget)
    {
        Data::Instrument& instrument = _serverContext.GetInstrument(orderTarget.OrderHeader.OrderId.InstrumentId());
        int32_t coreGroupId = instrument.Header().CoreGroupId;
        Tools::ByteQueue& queue = *_orderTargetQueues[static_cast<size_t>(coreGroupId)];
        Tools::RAIISpinLock lock(_sendToExchangeLocks[static_cast<size_t>(coreGroupId)].Flag);
        std::span<uint8_t> dst;
        while (!queue.TryEnqueue(static_cast<int32_t>(sizeof(Execution::OrderTarget)), dst))
            _mm_pause();
        std::memcpy(dst.data(), &orderTarget, sizeof(Execution::OrderTarget));
        queue.Commit();
    }

    // Per-CoreGroup hot poll: ONE thread per CoreGroup busy-polls this with its own coreGroupId,
    // reading every connected client's channel for THIS segment and dispatching its OrderTargets.
    // One reader thread per (client, channel) => SPSC-safe; different segments touch different
    // ReadOnlySockets. It also drains the injection queue first (hub cancels + RX replays).
    // Realtime: the caller wraps each call in try/catch -> AlertManager::OnException and keeps polling; an exception must never end the process.
    // Drains the injected targets and every client's channel for this CoreGroup. Returns true if it read anything.
    bool ReadExecution(int32_t coreGroupId)
    {
        bool isRead = false;

        // Drain injected OrderTargets first (hub cancels + RX replays): sole reader, no lock. Copy out
        // and Dequeue before sending so the slot frees ahead of a slow SendOrder.
        if (Tools::ByteQueue* injected = _orderTargetQueues[static_cast<size_t>(coreGroupId)].get())
        {
            std::span<const uint8_t> qsrc;
            while (injected->TryPeek(qsrc))
            {
                Execution::OrderTarget orderTarget = *reinterpret_cast<const Execution::OrderTarget*>(qsrc.data());
                injected->Dequeue();
                SendServerOrderTarget(orderTarget);
                isRead = true;
            }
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
                        const Execution::OrderTarget& orderTarget = *reinterpret_cast<const Execution::OrderTarget*>(rdst.data());
                        OnOrderTarget(orderTarget);
                        break;
                    }
                    case static_cast<uint8_t>(Execution::OrderType::OrderRejected):
                    {
                        const Execution::OrderRejected& orderRejected = *reinterpret_cast<const Execution::OrderRejected*>(rdst.data());
                        // A manual order is not the algo's: its refusal never pauses the strategy it books to.
                        if (orderRejected.OrderHeader.OrderId.IsAlgoOrder())
                            OnControlAlgoStatus(orderRejected.OrderHeader.OrderId.StrategyId(), orderRejected.OrderHeader.OrderId.InstrumentId(), Execution::AlgoStatus::Paused);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::RiskLimit):
                    {
                        const Provider::ControlRiskLimit& controlRiskLimit = *reinterpret_cast<const Provider::ControlRiskLimit*>(rdst.data());
                        OnControlRiskLimit(controlRiskLimit);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::AlgoStatus):
                    {
                        const Provider::ControlAlgoStatus& controlAlgoStatus = *reinterpret_cast<const Provider::ControlAlgoStatus*>(rdst.data());
                        OnControlAlgoStatus(controlAlgoStatus.StrategyId, controlAlgoStatus.InstrumentId, controlAlgoStatus.AlgoStatus);
                        // Why: a user's pause stops the algo's orders now, not on its next tick; a reject's pause (above) leaves them to the algo
                        if (controlAlgoStatus.AlgoStatus == Execution::AlgoStatus::Paused)
                            CancelAlgoOrders(controlAlgoStatus.StrategyId, controlAlgoStatus.InstrumentId);
                        break;
                    }
                    case static_cast<uint8_t>(Provider::ControlType::TransferPosition):
                    {
                        const Provider::ControlTransferPosition& controlTransferPosition = *reinterpret_cast<const Provider::ControlTransferPosition*>(rdst.data());
                        OnControlTransferPosition(controlTransferPosition);
                        break;
                    }
                    default:
                        UnknownExecutionMessages++;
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

    // CoreGroup thread only - the row's sole writer. Config fields in place under the seq bump; the working quantities live on
    // WorkingRisk, so an edit cannot rewind a reservation. Strategy 0's (a server workspace's) is the firm's limit. The server
    // never writes .risklimit files: Logging appends the row put on record.
    void OnControlRiskLimit(const Provider::ControlRiskLimit& controlRiskLimit)
    {
        // Step 1: the row: the firm's for strategy 0, never a strategy's (the ServerStrategy's orders are manual, checked by the firm's alone)
        int32_t strategyId = controlRiskLimit.StrategyId;
        bool isServerRiskLimit = strategyId == Execution::OrderIdAllocator::ServerStrategyId;
        Socket::SharedArrayEntry<Execution::RiskLimit>& riskLimitEntry = isServerRiskLimit ? _serverContext.GetRiskLimit(controlRiskLimit.InstrumentId) : _serverContext.GetRiskLimit(strategyId, controlRiskLimit.InstrumentId);

        // Step 2: its config fields
        Execution::RiskLimit& riskLimit = riskLimitEntry.GetRef();
        riskLimitEntry.AcquireLock();
        riskLimit.MaxOrderQuantity = controlRiskLimit.MaxOrderQuantity;
        riskLimit.MaxPositionQuantity = controlRiskLimit.MaxPositionQuantity;
        riskLimit.MaxFillsPerSession = controlRiskLimit.MaxFillsPerSession;
        riskLimit.Timestamp = Tools::Clock::UtcNow();
        riskLimitEntry.ReleaseLock();

        // Step 3: on record, where its file is read back at allocation
        WriteToRecord(strategyId, _serverContext.GetInstrument(controlRiskLimit.InstrumentId).Header().CoreGroupId, riskLimit);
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
        WriteToRecord(strategyId, _serverContext.GetInstrument(instrumentId).Header().CoreGroupId, positionHeader);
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
        double usdMultiplier = _serverContext.GetInstrument(instrumentId).UsdMultiplier();
        Socket::SharedArrayEntry<Execution::PositionHeader>& fromPositionEntry = _serverContext.GetPositionHeader(controlTransferPosition.FromStrategyId, instrumentId);
        Socket::SharedArrayEntry<Execution::PositionHeader>& toPositionEntry = _serverContext.GetPositionHeader(controlTransferPosition.ToStrategyId, instrumentId);
        fromPositionEntry.AcquireLock();
        toPositionEntry.AcquireLock();
        fromPositionEntry.GetRef().OnFill(fromFill, usdMultiplier);
        toPositionEntry.GetRef().OnFill(toFill, usdMultiplier);
        toPositionEntry.ReleaseLock();
        fromPositionEntry.ReleaseLock();

        // Step 4: each on record once both rows are consistent
        WriteTransferFill(fromFill);
        WriteTransferFill(toFill);
    }

    // One Transfer fill on record as OnFill writes a fill: the fill and its book's row on the book's channel (where Logging's tap
    // files them, the ServerStrategy's included), the fill in the audit. Never the firm's row: the firm traded nothing.
    void WriteTransferFill(const Execution::Fill& fill)
    {
        int32_t strategyId = fill.OrderHeader.OrderId.StrategyId();
        int32_t instrumentId = fill.OrderHeader.OrderId.InstrumentId();
        int32_t coreGroupId = _serverContext.GetInstrument(instrumentId).Header().CoreGroupId;
        WriteToExecution(strategyId, coreGroupId, fill);
        WriteToExecution(strategyId, coreGroupId, _serverContext.GetPositionHeader(strategyId, instrumentId).GetRef());
        WriteToAudit(coreGroupId, fill);
    }

    // Cancels the working algo orders a user's pause stops: the master switch every strategy's on the instrument, a strategy's
    // switch that strategy's. Algo orders only: a manual order (a GUI's, the ServerStrategy's) is never touched. CoreGroup thread only.
    void CancelAlgoOrders(int32_t strategyId, int32_t instrumentId)
    {
        bool isMasterSwitch = strategyId == Execution::OrderIdAllocator::ServerStrategyId;
        _serverContext.EnumerateOrders(instrumentId, isMasterSwitch ? -1 : strategyId, -1, [this](const Execution::OrderState& orderState, const Execution::OrderTarget& orderTarget)
        {
            // Step 1: orders the server has and still works (an unread Create is refused AlgoIsPaused when it arrives), the algo's own only
            if (!orderState.OrderHeader.OrderId.IsAlgoOrder())
                return;

            // Step 2: a cancel numbered past the algo's own seqs, as a GUI's cancel of an algo order is (see Spec.md "Manual orders")
            Execution::OrderTarget cancelOrderTarget = orderState.NewCancel();
            cancelOrderTarget.OrderHeader.Seq = orderTarget.OrderHeader.Seq + Execution::OrderTarget::s_foreignCancelSeqJump;
            cancelOrderTarget.OrderHeader.NicTimestamp = Tools::Clock::UtcNow();
            SendServerOrderTarget(cancelOrderTarget);
        });
    }

    // Sends a target the server itself originates (a gone client's close-out, a user's pause). CoreGroup thread only.
    // Why: in no audit otherwise; written before OnOrderTarget so the tap records it ahead of its reject or Done
    void SendServerOrderTarget(const Execution::OrderTarget& orderTarget)
    {
        WriteToExecution(orderTarget);
        OnOrderTarget(orderTarget);
    }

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
                        Provider::AllocateInstrument allocateInstrument = *reinterpret_cast<const Provider::AllocateInstrument*>(rdst.data());
                        OnAllocateInstrument(clientId, allocateInstrument);
                        break;
                    }
                    default:
                        // Controls (RiskLimit, AlgoStatus) travel on the CoreGroup EXECUTION channel
                        // now, so the CoreGroup thread - the rows' sole writer - applies them. The
                        // admin thread does allocation only.
                        UnknownAdminMessages++;
                        break;
                }
            }
        }
    }

    void OnInstrumentHeader(Data::InstrumentHeader256& instrumentHeader128)
    {
        _serverContext.OnInstrumentHeader(instrumentHeader128);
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
        // A manual order is not the algo's: its refusal is reported but never pauses the strategy it books to.
        if (orderRejected.OrderHeader.OrderId.IsAlgoOrder())
            OnControlAlgoStatus(orderRejected.OrderHeader.OrderId.StrategyId(), orderRejected.OrderHeader.OrderId.InstrumentId(), Execution::AlgoStatus::Paused);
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
            throw std::out_of_range("Server::AllocateInstrument: instrumentHeaderId out of range");
        }

        int32_t instrumentId = _serverContext.AllocateInstrument(allocateInstrument.InstrumentHeaderId);
        allocateInstrument.InstrumentId = instrumentId;

        Data::InstrumentHeader256& header256 = _serverContext.GetInstrumentHeader(allocateInstrument.InstrumentHeaderId).GetRef();
        allocateInstrument.Symbol = header256.Symbology()->ToString();
        allocateInstrument.ExchangeInstrumentId = header256.AsInstrumentHeader().ExchangeInstrumentId;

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
            throw std::out_of_range("Server::OnInstrumentAllocated: clientId out of range");
        }

        // Spread => legs: a spread's legs must exist BEFORE the spread - CreateInstrument resolves
        // them and throws otherwise. Each leg is fully client-allocated too (the client tracks leg
        // positions and fills), but only the SPREAD - the instrument the client asked for - echoes
        // an admin reply: the client's GetInstrument handshake reads exactly one. See Spec.md.
        const Data::InstrumentHeader256& header256 = _serverContext.GetInstrumentHeader(allocateInstrument.InstrumentHeaderId).GetReadonlyRef();
        if (header256.AsInstrumentHeader().InstrumentType == Data::InstrumentType::Spread)
        {
            Provider::AllocateInstrument allocateLegInstrument = allocateInstrument;
            Data::LeggedHeader leggedHeader = header256.AsLegged();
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

        // Strategy 0 is the ServerStrategy: it holds the union of every client's allocations, which is what
        // lets a server workspace trade anything anyone can see without a validator special-case. It gets
        // no core-group poll bit (no socket) and no admin echo (nobody listening). See Spec.md.
        if (clientId != Execution::OrderIdAllocator::ServerStrategyId)
            _serverContext.AllocateInstrument(Execution::OrderIdAllocator::ServerStrategyId, instrumentId);

        // Remember this client now trades the instrument's CoreGroup, so ReadExecution polls that channel.
        int32_t coreGroupId = _serverContext.GetInstrument(instrumentId).Header().CoreGroupId;
        _clientIdsByCoreGroupId[static_cast<size_t>(coreGroupId)].AtomicSet(clientId);

        if (writeAdminReply)
            WriteToAdmin(clientId, allocateInstrument);

        // After the work, not before: on entry InstrumentId is still -1 and Symbol is empty.
        std::cout << ServerName.string() << "::OnAllocateInstrument()\n" << allocateInstrument.ToString() << std::endl;

        if (AllocateInstrument)
            AllocateInstrument(allocateInstrument);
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
            throw std::out_of_range("Server::OnFill: unknown clientOrderId");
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
                throw std::out_of_range("Server::OnFill: fill does not belong to the order");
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
            _serverContext.GetPositionHeader(instrumentId).GetRef().OnFill(fill, instrument.UsdMultiplier());
            _serverContext.GetPositionHeader(strategyId, instrumentId).GetRef().OnFill(fill, instrument.UsdMultiplier());
            _riskLayer.OnFill(fill);
        }

        for (size_t i = fills.size(); i-- > 0; )
        {
            int32_t instrumentId = fills[i].OrderHeader.OrderId.InstrumentId();
            _serverContext.GetPositionHeader(strategyId, instrumentId).ReleaseLock();
            _serverContext.GetPositionHeader(instrumentId).ReleaseLock();
        }

        int32_t coreGroupId = _serverContext.GetInstrument(orderState.OrderHeader.OrderId.InstrumentId()).Header().CoreGroupId;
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

        entry.AcquireLock();
        entry.GetRef().OnTrade(trade, src, deltaSpan);
        entry.ReleaseLock();

        if (_instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(src.subspan(0, static_cast<size_t>(trade.SizeOf())));
    }

    // The lib primitive for CME SecurityStatus / secdef tag 1682 / snapshot status: the vendor
    // layer folds all three sources to this one call. The header byte store is the field's only
    // writer after load (no seq bump needed); the ring write is NOT thread-safe - call this on
    // the thread that already writes this instrument's ring, and emit on transitions only.
    void OnTradingStatusUpdate(const Data::TradingStatusUpdate& tradingStatusUpdate)
    {
        int32_t instrumentHeaderId = _serverContext.GetInstrumentHeaderIdByInstrumentId(tradingStatusUpdate.TickHeader.InstrumentId).GetReadonlyRef();
        Data::InstrumentHeader256& instrumentHeader = _serverContext.GetInstrumentHeader(instrumentHeaderId).GetRef();
        Data::InstrumentHeader& header = instrumentHeader.AsInstrumentHeader();
        if (header.TradingStatus != tradingStatusUpdate.TradingStatus)
        {
            // Why: the time before the status, so a reader that sees the new status sees its time (see Spec.md)
            header.TradingStatusTimestamp = tradingStatusUpdate.TickHeader.ExchangeTimestamp;
            std::atomic_ref<Data::TradingStatus>(header.TradingStatus).store(tradingStatusUpdate.TradingStatus, std::memory_order_release);
        }
        WriteToInstrumentData(tradingStatusUpdate);

        // The exchange closing the instrument ends its session: its product group's message-efficiency day and its fills count
        if (tradingStatusUpdate.TradingStatus == Data::TradingStatus::Closed)
        {
            EndMessageEfficiencyDay(header, tradingStatusUpdate);
            _riskLayer.OnSessionClosed(tradingStatusUpdate.TickHeader.InstrumentId);
        }
    }

    // Starts the next message-efficiency day of this instrument's product group; in Realtime the day that ended is posted on the
    // audit channel and Logging appends it to the group's file. CoreGroup thread: no I/O.
    void EndMessageEfficiencyDay(const Data::InstrumentHeader& instrumentHeader, const Data::TradingStatusUpdate& tradingStatusUpdate)
    {
        Execution::MessageEfficiency& messageEfficiency = _serverContext.GetMessageEfficiency(instrumentHeader.ProductGroupId).GetRef();
        Execution::MessageEfficiency endedMessageEfficiency = messageEfficiency;
        Tools::DateTime local = Tools::Session::CME().ConvertToLocal(tradingStatusUpdate.TickHeader.ExchangeTimestamp);
        // Why only on a change: every instrument of the group closes; the first ends the day, the rest find it already ended
        if (messageEfficiency.Reset(local) && Tools::Clock::Mode() == Tools::ClockMode::Realtime)
            WriteToAudit(instrumentHeader.CoreGroupId, endedMessageEfficiency);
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

    // Opens (once) the per-instrument broadcast ring this server writes market data to.
    void OpenInstrumentData(int32_t instrumentId, const std::string& symbol)
    {
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            return;
        std::string name = Socket::SocketChannel::GetInstrumentDataName(ServerName.string(), symbol);
        _instrumentData[static_cast<size_t>(instrumentId)] = std::make_unique<Socket::WriteOnlySocket>(name, Socket::SharedMemory::CreateOrOpen(name, Socket::SocketChannel::InstrumentDataChannelLength));
        _instrumentData[static_cast<size_t>(instrumentId)]->Recover();
    }

    // Broadcast a trade/settlement tick verbatim to the instrument's ring.
    template <typename T> requires Tools::PlainOldData<T>
    void WriteToInstrumentData(const T& tick)
    {
        int32_t instrumentId = tick.TickHeader.InstrumentId;
        if (_instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(tick);
    }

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

            std::span<uint8_t> futureSpan = src;

            deltaSpan = std::span<uint8_t>(updateBuffer, sizeof(updateBuffer));
            Data::MarketByPrice::SnapshotAsUpdate(pastSpan, futureSpan, deltaSpan); // shrinks deltaSpan to the update

            entry.AcquireLock();
            isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
            entry.ReleaseLock();
        }
        else if (marketByPrice.TickHeader.TickType == Data::TickType::MarketByPriceUpdate)
        {
            deltaSpan = src;

            entry.AcquireLock();
            isDeltas = mbp64.TrySetAsDeltas(deltaSpan);
            entry.ReleaseLock();
        }
        else if (marketByPrice.TickHeader.TickType == Data::TickType::MarketByPriceDelta)
        {
            deltaSpan = src;
            entry.AcquireLock();
            isDeltas = mbp64.TrySet(deltaSpan);
            entry.ReleaseLock();
        }

        if (!isDeltas)
            return;

        if (_instrumentData[static_cast<size_t>(instrumentId)])
            _instrumentData[static_cast<size_t>(instrumentId)]->Write(std::span<const uint8_t>(deltaSpan.data(), deltaSpan.size()));
    }

    // Canonical return-channel writer. EVERY write to a CoreGroup channel (fill, state, reject,
    // position) funnels through here so the per-CoreGroup spinlock serialises the segment's RX
    // thread (the near-constant holder) against the rare send/admin/cancel writer on the same CCD.
    // Without the lock on THIS (hot) path the rare concurrent reject would tear the SPSC ring.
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
        int32_t coreGroupId = _serverContext.GetInstrument(orderHeader.OrderId.InstrumentId()).Header().CoreGroupId;
        WriteToExecution(orderHeader.OrderId.ClientId(), coreGroupId, value);
    }

    // Per-CoreGroup audit: channelId == CoreGroupId (0 = admin). Each segment's RX thread owns its
    // own audit channel and admin owns channel 0, so every channel is single-writer => no lock and
    // no cross-CCD bounce on the fill path.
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

        // Why after the server socket: its admin thread, the admin channel's only other writer, has stopped
        if (Tools::Clock::Mode() == Tools::ClockMode::Realtime)
            PostMessageEfficiencies();
        _audit.Dispose();
        _loggingServer.Dispose();
        // _serverContext and _serverHeaderBox are RAII here; C# disposes them explicitly.
    }

    void LoadClients(const Tools::Timestamp date)
    {
        std::filesystem::path clientsFilePath = _serverContext.GetClientsFilePath(date);
        if (!std::filesystem::exists(clientsFilePath))
            return;
        std::ifstream clientsFile(clientsFilePath);
        std::string line;
        while (std::getline(clientsFile, line))
        {
            if (line.find_first_not_of(" \t\r\n") == std::string::npos)
                continue;

            Socket::SocketHeader socketHeader = Tools::Json::Deserialize<Socket::SocketHeader>(line);
            // Why the constant layout, not the record's: a record written before the layout was constant (2026-11-07) carries the
            // channels its server had then, and a ring built from it would not be the one its client maps (see Spec.md)
            socketHeader.SetChannelLengths(Socket::SocketChannel::ChannelLengths, Socket::SocketChannel::ChannelLengths);
            socketHeader.ClientId = _serverContext.AllocateClientId(socketHeader);
            // At startup a refused client is a broken clients file, not a connect to answer: stop loudly
            if (socketHeader.ClientId < 0)
                throw std::logic_error("Server.LoadClients: " + socketHeader.ClientName.ToString() + " refused: " + std::string(magic_enum::enum_name(static_cast<Socket::ConnectRefusal>(socketHeader.ClientId))) + ".");
            _serverSocket.CreateDetatchedClient(socketHeader);
            OnClientAllocated(socketHeader);
        }
    }

    void LoadInstruments(const Tools::Timestamp date)
    {
        std::filesystem::path instrumentsFilePath = _serverContext.GetInstrumentsFilePath(date);
        if (!std::filesystem::exists(instrumentsFilePath))
            return;
        std::ifstream instrumentsFile(instrumentsFilePath);
        std::string line;
        while (std::getline(instrumentsFile, line))
        {
            if (line.find_first_not_of(" \t\r\n") == std::string::npos)
                continue;

            Provider::AllocateInstrument allocateInstrument = Tools::Json::Deserialize<Provider::AllocateInstrument>(line);
            allocateInstrument.InstrumentHeaderId = _serverContext.GetInstrumentHeaderIdByExchangeInstrumentId(allocateInstrument.ExchangeInstrumentId);
            if (allocateInstrument.InstrumentHeaderId < 0)
            {
                std::cout << "Server::LoadInstruments: " << allocateInstrument.Symbol.ToString() << " (exchange instrument id "
                          << allocateInstrument.ExchangeInstrumentId << ") is no longer listed; not restored." << std::endl;
                continue;
            }
            // The full client path, not the server-only one: it restores the client and ServerStrategy
            // allocations and fires AllocateInstrument, which the CME adapter needs to rebuild routers
            // and market data for orders still working at the exchange after a restart.
            OnAllocateInstrument(allocateInstrument.ClientId, allocateInstrument);
        }
    }

    void SaveClient(const Socket::SocketHeader& socketHeader, const Tools::Timestamp date)
    {
        std::filesystem::path clientsFilePath = _serverContext.GetClientsFilePath(date);
        std::string line = Tools::Json::SerializeToLine(socketHeader);
        std::ofstream clientsFile(clientsFilePath, std::ios::app);
        clientsFile << line << std::endl;
    }

    void SaveInstrument(const Provider::AllocateInstrument& allocateInstrument, const Tools::Timestamp date)
    {
        std::filesystem::path instrumentsFilePath = _serverContext.GetInstrumentsFilePath(date);
        std::string line = Tools::Json::SerializeToLine(allocateInstrument);
        std::ofstream instrumentsFile(instrumentsFilePath, std::ios::app);
        instrumentsFile << line << std::endl;
    }

private:

    static inline const std::array<const char*, 7> SubDirectories =
        { "Alerts", "Audit", "Fills", "Positions", "Series", "Clients", "Instruments" };

    // Outside Realtime the server's own output directories are emptied, so a backtest starts from a
    // clean slate rather than replaying yesterday's clients, instruments, fills and positions.
    void InitDirectories()
    {
        // Before anything is deleted: a simulation run against a live server's name must throw here, not after wiping its files.
        ServerContext::ThrowIfInvalidServerName(ServerName);
        for (const char* subDirectory : SubDirectories)
        {
            std::filesystem::path subDirectoryPath = ServerName / subDirectory;
            std::filesystem::create_directories(subDirectoryPath);

            if (Tools::Clock::Mode() == Tools::ClockMode::Realtime)
                continue;

            
            //Just in case we accidently run a simulation on live server
            throw std::runtime_error("Server::InitDirectories: Simulation on live server is not allowed. Please check the server name and run again.");
            std::error_code error;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(subDirectoryPath, error))
            {
                if (entry.is_regular_file(error))
                    std::filesystem::remove(entry.path(), error);
            }
            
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
        for (int32_t instrumentId : _serverContext.GetInstrumentIdsByClientId(clientId).GetReadonlyRef())
            _clientIdsByCoreGroupId[_serverContext.GetInstrument(instrumentId).Header().CoreGroupId].AtomicSet(clientId);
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