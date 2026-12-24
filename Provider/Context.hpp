//BEGIN_FILE HFT/Provider/Context.hpp
#pragma once

#include "Latency.hpp"
#include "OrderIdAllocator.hpp"
#include "Order.hpp"
#include "RateLimit.hpp"

#include "SeqLock.hpp"
#include "Socket.hpp"
#include "SharedArray.hpp"
#include "Instrument.hpp"
#include "Bitset.hpp"
#include "Position.hpp"
#include <filesystem>
#include "Allocate.hpp"
#include "Timestamp.hpp"
#include "Clock.hpp"
#include "Session.hpp"
#include "Tools.hpp"
#include <cstdint>
#include <cmath>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <unistd.h>
#include <string>
#include <memory>
#include <vector>
#include <unordered_map>
#include <map>
#include <utility>
#include <mutex>
#include <charconv>
#include <typeinfo>
#include "MarketByPrice.hpp"

namespace Provider
{

// C#'s Type.ToString() of a Provider type, what a message's {GetType()} prints: the namespace and the class, "Provider.ServerContext".
inline std::string GetFullTypeName(const std::type_info& typeInfo)
{
	return "Provider." + Tools::GetTypeName(typeInfo);
}

// C#'s double.ToString() (.NET Core 3.0 and later, invariant culture), what a message's {value} prints for a double: the shortest
// digits that read back as the same double; scientific notation once the decimal point is more than max(15, digits) places right
// of the first digit or more than 4 places left of it, as "1E+16" or "1E-05"; "NaN", "Infinity", "-Infinity"; "-0" for negative zero.
inline std::string FormatDouble(double value)
{
	// Step 1: the names .NET gives the values that have no digits
	if (std::isnan(value))
		return "NaN";
	if (std::isinf(value))
		return value > 0 ? "Infinity" : "-Infinity";
	std::string text = std::signbit(value) ? "-" : "";
	if (value == 0)
		return text + "0";

	// Step 2: the shortest round-trip digits and the decimal exponent of the first one ("d.ddde+XX")
	char buffer[32];
	std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), std::abs(value), std::chars_format::scientific);
	std::string_view scientific(buffer, static_cast<size_t>(result.ptr - buffer));
	size_t exponentIndex = scientific.find('e');
	std::string digits;
	for (char c : scientific.substr(0, exponentIndex))
		if (c != '.')
			digits += c;
	int32_t exponent = 0;
	std::string_view exponentText = scientific.substr(exponentIndex + 1);
	std::from_chars(exponentText.data() + (exponentText.front() == '+' ? 1 : 0), exponentText.data() + exponentText.size(), exponent);

	// Step 3: .NET's general format ('G', FormatGeneral): the point's place, Scale, decides between plain and scientific
	int32_t digitsCount = static_cast<int32_t>(digits.size());
	int32_t scale = exponent + 1;
	if (scale > std::max(digitsCount, 15) || scale < -3)
	{
		text += digits[0];
		if (digitsCount > 1)
			text += "." + digits.substr(1);
		std::string exponentDigits = std::to_string(std::abs(exponent));
		return text + (exponent < 0 ? "E-" : "E+") + (exponentDigits.size() < 2 ? "0" : "") + exponentDigits;
	}
	if (scale <= 0)
		return text + "0." + std::string(static_cast<size_t>(-scale), '0') + digits;
	if (scale >= digitsCount)
		return text + digits + std::string(static_cast<size_t>(scale - digitsCount), '0');
	return text + digits.substr(0, static_cast<size_t>(scale)) + "." + digits.substr(static_cast<size_t>(scale));
}

class ContextManager; // Forward declaration

class Context
{
public:
	// Root of every server and strategy directory: /mnt/S (C#'s S:\ on Windows). C# lets a program set it at startup (only
	// Mirror does); no C++ program does, so it is const here.
	static inline const std::filesystem::path DirectoriesRoot = "/mnt/S";

	// Every context, server or client, checks this before any shared memory is opened: a server lives under
	// Servers/<ClockMode>/, so a simulation never attaches to a live server or the reverse.
	static inline void ThrowIfInvalidServerName(const std::filesystem::path& serverName)
	{
		// As C#'s GetDirectoryPath(""): Path.Combine(DirectoriesPath, "") adds no separator
		std::string modeStr = Tools::Clock::Mode() == Tools::ClockMode::Simulation ? "Simulation" : "Realtime";
		std::filesystem::path validDirectoryPath = DirectoriesRoot / "Servers" / modeStr;
		if (!serverName.string().starts_with(validDirectoryPath.string()))
			throw std::invalid_argument("ServerContext.ThrowIfInvalidServerName(" + serverName.string() + "), serverName is invalid, must start with: " + validDirectoryPath.string());
	}

	const std::filesystem::path ServerName;
	const std::filesystem::path LoggingServerName;
	const std::filesystem::path DirectoryPath;

	const Tools::Access ServerAccess;
	const Tools::Access ClientAccess;

	static std::filesystem::path GetAlertsFilePath(const std::filesystem::path& directoryPath, Tools::Timestamp date)
	{
		std::string fileName = date.ToDateString() + ".alert";
		return GetAlertsDirectoryPath(directoryPath) / fileName;
	}

	static std::filesystem::path GetAlertsDirectoryPath(const std::filesystem::path& directoryPath)
	{
		return directoryPath / "Alerts";
	}

	static std::filesystem::path GetPositionFilePath(const std::filesystem::path& directoryPath, const std::string& symbol)
	{
		return GetPositionsDirectoryPath(directoryPath) / (symbol + ".position");
	}

	static std::filesystem::path GetPositionsDirectoryPath(const std::filesystem::path& directoryPath)
	{
		return directoryPath / "Positions";
	}

	static std::filesystem::path GetFillsFilePath(const std::filesystem::path& directoryPath, const std::string& symbol)
	{
		return directoryPath / "Fills" / (symbol + ".fill");
	}

	static std::filesystem::path GetAuditFilePath(const std::filesystem::path& directoryPath, Tools::Timestamp date)
	{
		std::string fileName = date.ToDateString() + ".audit";
		return GetAuditDirectoryPath(directoryPath) / fileName;
	}

	static std::filesystem::path GetAuditDirectoryPath(const std::filesystem::path& directoryPath)
	{
		return directoryPath / "Audit";
	}

	static std::filesystem::path GetWorkspacesDirectoryPath(const std::filesystem::path& directoryPath)
	{
		return directoryPath / "Workspaces";
	}

	static std::filesystem::path GetWorkspaceFilePath(const std::filesystem::path& directoryPath, const std::string& workspaceName)
	{
		return GetWorkspacesDirectoryPath(directoryPath) / (workspaceName + ".workspace");
	}

	static std::filesystem::path GetRiskLimitsFilePath(const std::filesystem::path& directoryPath, const std::string& symbol)
	{
		return directoryPath / "RiskLimits" / (symbol + ".risklimit");
	}

	static std::filesystem::path GetMessageEfficiencyFilePath(const std::filesystem::path& directoryPath, const std::string& productGroupRoot)
	{
		return directoryPath / "MessageEfficiency" / (productGroupRoot + ".messageefficiency");
	}

	static std::filesystem::path GetRateLimitFilePath(const std::filesystem::path& directoryPath, const std::string& coreGroupName)
	{
		return directoryPath / "RateLimits" / (coreGroupName + ".ratelimit");
	}

	static std::filesystem::path GetExchangeRateFilePath(const std::filesystem::path& directoryPath, Data::Currency currency)
	{
		return directoryPath / "ExchangeRates" / (Tools::EnumName(currency) + ".exchangerate");
	}

	// One file per product: every expiry and spread of an exchange's root pays the same fees.
	static std::filesystem::path GetFeesFilePath(const std::filesystem::path& directoryPath, const std::string& exchange, const std::string& root)
	{
		return directoryPath / "Fees" / (exchange + " " + root + ".fees");
	}

	static std::filesystem::path GetCoreGroupFilePath(const std::filesystem::path& directoryPath, const std::string& coreGroupName)
	{
		return directoryPath / "CoreGroups" / (coreGroupName + ".coregroup");
	}

	// One file per destination, named for its channel: the server's "Alert" is the only one read today (see Spec.md). Tools/Telegram.hpp
	// has the same path for ToolsTests, which cannot include this header.
	static std::filesystem::path GetTelegramFilePath(const std::filesystem::path& directoryPath, const std::string& channelName)
	{
		return directoryPath / "Telegram" / (channelName + ".telegramconfig");
	}

	static std::filesystem::path GetLoggingServerDirectoryPath(const std::filesystem::path& directoryPath)
	{
		return directoryPath / "LoggingServer";
	}

protected:
	// The Strategies tree for the current clock mode. ClientContext::GetDirectoryPath is the public
	// spelling; it lives here because ServerContext is declared first and needs it for strategy 0.
	static std::filesystem::path GetStrategyDirectoryPath(const std::string& clientName)
	{
		std::string modeStr = Tools::Clock::Mode() == Tools::ClockMode::Simulation ? "Simulation" : "Realtime";
		// Why the leaf: as C#'s Path.GetFileName, so a full path or a nested name names the same folder on both sides;
		// an empty leaf adds no separator, as C#'s Path.Combine(DirectoriesPath, "")
		std::filesystem::path leaf = std::filesystem::path(clientName).filename();
		std::filesystem::path directoriesPath = DirectoriesRoot / "Strategies" / modeStr;
		return leaf.empty() ? directoriesPath : directoriesPath / leaf;
	}

public:
	const std::filesystem::path FillsDirectoryPath;
	const std::filesystem::path PositionsDirectoryPath;
	const std::filesystem::path AlertsDirectoryPath;
	const std::filesystem::path RiskLimitsDirectoryPath;
	const std::filesystem::path MessageEfficiencyDirectoryPath;
	const std::filesystem::path RateLimitsDirectoryPath;
	const std::filesystem::path CoreGroupsDirectoryPath;
	const std::filesystem::path ExchangeRatesDirectoryPath;
	const std::filesystem::path FeesDirectoryPath;
	const std::filesystem::path TickRulesDirectoryPath;
	const std::filesystem::path AuditDirectoryPath;
	const std::filesystem::path SeriesDirectoryPath;
	// The file a series of this name and item type is written to, in the Series directory: "Profit ES Dec26.point" (C# Context.GetSeriesFilePath).
	template <typename T>
	std::filesystem::path GetSeriesFilePath(const std::string& seriesName) const
	{
		std::string typeName = Tools::GetTypeName<T>();
		std::transform(typeName.begin(), typeName.end(), typeName.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return SeriesDirectoryPath / (seriesName + "." + typeName);
	}
	const std::filesystem::path WorkspaceDirectoryPath;

protected:

	// server
	Socket::LetterBox<Provider::ServerHeader> _serverHeaderBox;
	Socket::SharedArray<Socket::SocketHeader> _clientSocketHeaders;

	// instruments
	Socket::SharedArray<Data::InstrumentHeader> _instrumentHeaders;
	Socket::SharedArray<int32_t> _instrumentHeaderIdByInstrumentId;
	
	Socket::SharedArray<int32_t> _serverPositionIdByInstrumentId;   // -1 until the server holds a position in the instrument

	// subscriptions
	Socket::SharedArray<Tools::Bitset64> _clientIdsByInstrumentId;   // per instrument: the clients that read it
	// The server's book, which the server writes and every other process reads; a strategy's own book is in its process (_clientBooks)
	Socket::SharedArray<Data::MarketByPrice64> _marketsByPrice;

	// Declared, so created, in C#'s order: creation order is each array's id in the Mirror (C# Context.cs)
	// Positions, limits and exposure, in two pools: the server's by ServerPositionId, the strategies' by StrategyPositionId (see Spec.md "Two pools of positions")
	Socket::SharedArray<Execution::PositionHeader> _serverPositionHeaders;   // every strategy's fills summed; its AlgoStatus is the master switch
	Socket::SharedArray<Execution::PositionHeader> _strategyPositionHeaders;
	Socket::SharedArray<Execution::RiskLimit> _serverRiskLimits;             // the firm's limit, every order the server reads
	Socket::SharedArray<Execution::RiskLimit> _strategyRiskLimits;           // the strategy's limit, its own algo orders
	Socket::SharedArray<Provider::RiskLimitRequest> _serverRiskLimitRequests;   // the waiting request for new firm limits; the server's CoreGroup thread writes
	Socket::SharedArray<Execution::WorkingRisk> _serverWorkingRisks;         // every order on the instrument, written by the server's RiskLayer
	Socket::SharedArray<Execution::WorkingRisk> _strategyWorkingRisks;       // the strategy's own orders, written by its RiskLayer; under the server's name so the Mirror copies them to a remote desk

	// Orders: a manual order's row is in its client's block of 64, an algo order's in its position's block (see Spec.md "Order rows")
	Socket::SharedArray<Execution::OrderState> _manualOrderStates;
	Socket::SharedArray<Execution::OrderTarget> _manualOrderTargets;
	Socket::SharedArray<Execution::OrderState> _algoOrderStates;
	Socket::SharedArray<Execution::OrderTarget> _algoOrderTargets;

	// Each strategy position's algo, by StrategyPositionId (P72, P75): the server's CoreGroup thread writes the targets; the strategy's
	// algo writes the states and its behaviours, the server resetting each row at allocation and at a strategy's return.
	Socket::SharedArray<Execution::PositionOrderTarget> _positionOrderTargets;
	Socket::SharedArray<Execution::PositionOrderState> _positionOrderStates;
	Socket::SharedArray<Execution::AlgoState> _algoStates;

	// One row per product group (index == InstrumentState::ProductGroupId): the server claims, loads and ends each
	// group's day; strategies count into it.
	Socket::SharedArray<Execution::MessageEfficiency> _messageEfficiency;
	// One row per CoreGroup, server-written. RollingRateLimit today; another model would be a
	// different 64-byte view of the same row, cast by the caller (see Spec.md "Order rate limit").
	Socket::SharedArray<Execution::RollingRateLimit> _rateLimits;
	// One row per CoreGroup, server-written from its .coregroup file: the name and the core ids.
	Socket::SharedArray<Provider::CoreGroup> _coreGroups;
	// One row per CoreGroup's link; below 0: disconnected. The C# Mirror writes it.
	Socket::SharedArray<Tools::Duration> _latencies;
	// Per Currency: dollars for one of its units, server-written at startup.
	Socket::SharedArray<double> _exchangeRates;
	// Per TickRuleType: a rule's bands, shared by every instrument on it, server-written at startup.
	Socket::SharedArray<Data::TickBands> _tickBands;

	// A client's own book of one instrument, a framed row in this process's memory: what C# keeps as a field of each Instrument.
	struct ClientBook
	{
		alignas(Tools::Memory::CacheLine) uint8_t Bytes[static_cast<size_t>(Socket::Protocol::HeaderLength) + sizeof(Data::MarketByPrice64)] = {};
		Socket::SharedArrayEntry<Data::MarketByPrice64> Entry;

		ClientBook() : Entry(Bytes, Tools::Access::Write)
		{
			Socket::Protocol::Stamp(reinterpret_cast<Socket::Protocol::Header64*>(Bytes), static_cast<int32_t>(sizeof(Data::MarketByPrice64)));
		}
	};

	// Per instrument id: a client's own book, made with its Instrument; none in a server context, whose instruments read the server's
	// rows. C# keeps one Instrument, so one book, per process, shared by its client contexts (Spec.md "One feed per process"); C++
	// deliberately keeps one book per client context instead (P55, A15: recorded, not ported).
	std::vector<std::unique_ptr<ClientBook>> _clientBooks;

	// The client whose context this is, -1 for the server's: what HasInstrument tests (C# overrides it per context). Set by
	// ClientContext's constructor; a field rather than a virtual keeps the hot-path accessors free of an indirect call.
	int32_t _ownClientId = -1;
	const Provider::ServerHeader* _serverHeader = nullptr;   // the header box's value; an empty one once unmapped

	// This context's own pool, the one its RiskLayer moves and checks: the server's on the server, the strategies' on a client.
	// Set by each derived constructor.
	Socket::SharedArray<Execution::PositionHeader>* _positionHeaders = nullptr;
	Socket::SharedArray<Execution::RiskLimit>* _riskLimits = nullptr;
	Socket::SharedArray<Execution::WorkingRisk>* _workingRisks = nullptr;
	friend class RiskLayer;

	bool _isLegHeaderOwner = false;   // this context installed Data::LeggedHeader::GetLegHeader

	std::vector<std::unique_ptr<Data::Instrument>> _instruments;
	std::vector<std::unique_ptr<Position>> _positions;

protected:
	// typeName: the subclass's, as C#'s GetType().Name, for the banner
	Context(std::string_view typeName, const std::filesystem::path& serverName, const std::filesystem::path& directoryPath, Tools::Access serverAccess, Tools::Access clientAccess)
    :
    // First initialiser, ahead of every shared array: the banner, then a wrong-mode server name throws before anything is opened (as C#)
    ServerName((PrintContext(typeName, serverName, directoryPath, serverAccess, clientAccess), ThrowIfInvalidServerName(serverName), serverName)),
    LoggingServerName(GetLoggingServerDirectoryPath(ServerName)),
    DirectoryPath(directoryPath),
    ServerAccess(serverAccess),
    ClientAccess(clientAccess),
    FillsDirectoryPath(directoryPath / "Fills"),
    PositionsDirectoryPath(directoryPath / "Positions"),
    AlertsDirectoryPath(directoryPath / "Alerts"),
    RiskLimitsDirectoryPath(directoryPath / "RiskLimits"),
    MessageEfficiencyDirectoryPath(directoryPath / "MessageEfficiency"),
    RateLimitsDirectoryPath(directoryPath / "RateLimits"),
    CoreGroupsDirectoryPath(directoryPath / "CoreGroups"),
    ExchangeRatesDirectoryPath(directoryPath / "ExchangeRates"),
    FeesDirectoryPath(directoryPath / "Fees"),
    TickRulesDirectoryPath(directoryPath / "TickRules"),
    AuditDirectoryPath(GetAuditDirectoryPath(directoryPath)),
    SeriesDirectoryPath(directoryPath / "Series"),
    WorkspaceDirectoryPath(directoryPath / "Workspaces"),
    // As C#: the folders exist before the server header is opened, even when no server is running yet
    _serverHeaderBox((CreateDirectories(), serverName / "ServerHeader"), ServerAccess),
    // Creation order is each array's id in the Mirror (C# Context.cs); keep the declarations above in this order
    _clientSocketHeaders((EnsureConnected(), serverName / "ClientHeaders"), ServerHeader().GetReadonlyRef().ClientIds.Length(), ServerAccess),
    _instrumentHeaders(serverName / "InstrumentHeaders", ServerHeader().GetReadonlyRef().InstrumentsCapacity, ServerAccess),
    _instrumentHeaderIdByInstrumentId(serverName / "InstrumentHeaderIdByInstrumentId", ServerHeader().GetReadonlyRef().InstrumentIdsCapacity, ServerAccess),
    _serverPositionIdByInstrumentId(serverName / "ServerPositionIdByInstrumentId", ServerHeader().GetReadonlyRef().InstrumentIdsCapacity, ServerAccess),
    _clientIdsByInstrumentId(serverName / "ClientIdsByInstrumentId", ServerHeader().GetReadonlyRef().InstrumentIdsCapacity, ServerAccess),
    _marketsByPrice(serverName / "MarketsByPrice", ServerHeader().GetReadonlyRef().InstrumentIdsCapacity, ServerAccess),
    // Why every context maps the server's: its AlgoStatus is the master switch each algo checks
    _serverPositionHeaders(serverName / "ServerPositionHeaders", ServerHeader().GetReadonlyRef().ServerPositionsCapacity, ServerAccess),
    _strategyPositionHeaders(serverName / "StrategyPositionHeaders", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, ServerAccess),
    _serverRiskLimits(serverName / "ServerRiskLimits", ServerHeader().GetReadonlyRef().ServerPositionsCapacity, ServerAccess),
    // The server loads and edits every row, a strategy's RiskLayer reads its own
    _strategyRiskLimits(serverName / "StrategyRiskLimits", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, ServerAccess),
    _serverRiskLimitRequests(serverName / "ServerRiskLimitRequests", ServerHeader().GetReadonlyRef().ServerPositionsCapacity, ServerAccess),
    _serverWorkingRisks(serverName / "ServerWorkingRisks", ServerHeader().GetReadonlyRef().ServerPositionsCapacity, ServerAccess),
    // Why writable on both sides (this row, the two algo rows and message efficiency): the server resets each row at allocation, the strategy moves it
    _strategyWorkingRisks(serverName / "StrategyWorkingRisks", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, GetAlgoAccess()),
    _manualOrderStates(serverName / "ManualOrderStates", Execution::OrderIdAllocator::ManualOrderRowsCapacity, ServerAccess),
    _manualOrderTargets(serverName / "ManualOrderTargets", Execution::OrderIdAllocator::ManualOrderRowsCapacity, ClientAccess),
    _algoOrderStates(serverName / "AlgoOrderStates", ServerHeader().GetReadonlyRef().AlgoOrderRowsCapacity, ServerAccess),
    _algoOrderTargets(serverName / "AlgoOrderTargets", ServerHeader().GetReadonlyRef().AlgoOrderRowsCapacity, ClientAccess),
    _positionOrderTargets(serverName / "PositionOrderTargets", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, ServerAccess),
    _positionOrderStates(serverName / "PositionOrderStates", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, GetAlgoAccess()),
    _algoStates(serverName / "AlgoStates", ServerHeader().GetReadonlyRef().StrategyPositionsCapacity, GetAlgoAccess()),
    // The server claims, loads and ends each group's day; strategies count into it
    _messageEfficiency(serverName / "MessageEfficiency", ServerHeader().GetReadonlyRef().ProductGroupsCapacity, GetAlgoAccess()),
    _rateLimits(serverName / "RateLimits", ServerHeader().GetReadonlyRef().CoreGroupIds.Length(), ServerAccess),
    _coreGroups(serverName / "CoreGroups", ServerHeader().GetReadonlyRef().CoreGroupIds.Length(), ServerAccess),
    _latencies(serverName / "Latency", ServerHeader().GetReadonlyRef().CoreGroupIds.Length(), ServerAccess),
    // Dollars for one unit of each currency, by Currency value. The server loads it at startup; the Mirror copies it to every desk.
    _exchangeRates(serverName / "ExchangeRates", Data::Currencies::s_capacity, ServerAccess),
    // One row per tick rule, by TickRuleType: every instrument on a rule reads its bands here (see Spec.md "Tick bands")
    _tickBands(serverName / "TickBands", Data::TickRule::s_capacity, ServerAccess)
	{
		_serverHeader = &ServerHeader().GetReadonlyRef();
		_instruments.resize(static_cast<size_t>(_serverHeader->InstrumentIdsCapacity));
		_positions.resize(static_cast<size_t>(_serverHeader->InstrumentIdsCapacity));
	}

	// The rows the strategy moves and the server resets at allocation.
	Tools::Access GetAlgoAccess() const { return ServerAccess == Tools::Access::Write ? Tools::Access::Write : ClientAccess; }

	// C#'s Volatile.Read of a count: whoever sees a count sees the rows below it, which the server writes first.
	ALWAYS_INLINE static int32_t LoadCount(const int32_t& count) { return std::atomic_ref<int32_t>(const_cast<int32_t&>(count)).load(std::memory_order_acquire); }

	// C#'s first line: Console.WriteLine($"{GetType().Name}({serverName}, {directoryPath}, {serverAccess}, {clientAccess})")
	static void PrintContext(std::string_view typeName, const std::filesystem::path& serverName, const std::filesystem::path& directoryPath, Tools::Access serverAccess, Tools::Access clientAccess)
	{
		std::cout << typeName << "(" << serverName.string() << ", " << directoryPath.string() << ", "
		          << Tools::EnumName(serverAccess) << ", " << Tools::EnumName(clientAccess) << ")" << std::endl;
	}

	// As C#, in its order: every folder of this context's directory, before the server header is opened
	void CreateDirectories()
	{
		std::filesystem::create_directories(FillsDirectoryPath);
		std::filesystem::create_directories(PositionsDirectoryPath);
		std::filesystem::create_directories(RiskLimitsDirectoryPath);
		std::filesystem::create_directories(MessageEfficiencyDirectoryPath);
		std::filesystem::create_directories(RateLimitsDirectoryPath);
		std::filesystem::create_directories(CoreGroupsDirectoryPath);
		std::filesystem::create_directories(ExchangeRatesDirectoryPath);
		std::filesystem::create_directories(FeesDirectoryPath);
		std::filesystem::create_directories(TickRulesDirectoryPath);
		std::filesystem::create_directories(AlertsDirectoryPath);
		std::filesystem::create_directories(AuditDirectoryPath);
		std::filesystem::create_directories(SeriesDirectoryPath);
		std::filesystem::create_directories(WorkspaceDirectoryPath);
	}

	void EnsureConnected()
	{
		Provider::ServerHeader serverHeader;
		while (!_serverHeaderBox.TryPeek(serverHeader))
        {
            std::cout << "Context::EnsureConnected(" << ServerName.string() << ") failed to connect to server " << ServerName.string() << " ... will try again." << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
	}

public:
	// The context that installed the leg lookup clears it, so it never calls into a destroyed context (C# ServerContext.Dispose).
	virtual ~Context()
	{
		if (_isLegHeaderOwner)
			Data::LeggedHeader::GetLegHeader = nullptr;
	}

	// Unmaps the shared memory, as C#'s Context.Dispose and in its order; the rest is unmapped when the context is destroyed. Once
	// only. Nothing may read through the context afterwards.
	virtual void Dispose()
	{
		if (_isDisposed)
			return;
		_isDisposed = true;

		// Why: the instrument check reads the server header in place; once unmapped every id is refused instead
		_serverHeader = &s_emptyServerHeader;
		_instrumentHeaders.Dispose();
		_marketsByPrice.Dispose();
		_manualOrderStates.Dispose();
		_manualOrderTargets.Dispose();
		_algoOrderStates.Dispose();
		_algoOrderTargets.Dispose();
		_clientSocketHeaders.Dispose();
		_serverHeaderBox.Dispose();
		_instrumentHeaderIdByInstrumentId.Dispose();
		_serverPositionHeaders.Dispose();
		_serverRiskLimits.Dispose();
		_strategyRiskLimits.Dispose();
		_serverWorkingRisks.Dispose();
		_strategyWorkingRisks.Dispose();
	}

private:
	bool _isDisposed = false;
	static inline const Provider::ServerHeader s_emptyServerHeader{};

public:

	// A manual order's row is its client's block of 64; an algo order's is its position's block, which its position's row names.
	// Every context maps the same rows and the id alone names one, so no caller needs to know whose order it is (see Spec.md "Order rows").
	ALWAYS_INLINE Socket::SharedArrayEntry<Execution::OrderState>& GetOrderState(Execution::OrderId orderId)
	{
		return orderId.IsManual() ? _manualOrderStates[GetManualOrderRow(orderId)] : _algoOrderStates[GetAlgoOrderRow(orderId)];
	}

	ALWAYS_INLINE Socket::SharedArrayEntry<Execution::OrderTarget>& GetOrderTarget(Execution::OrderId orderId)
	{
		return orderId.IsManual() ? _manualOrderTargets[GetManualOrderRow(orderId)] : _algoOrderTargets[GetAlgoOrderRow(orderId)];
	}

	// One number per order row of either kind, the manual ones first: for a process's own array beside the shared rows.
	ALWAYS_INLINE int32_t GetOrderRow(Execution::OrderId orderId)
	{
		return orderId.IsManual() ? GetManualOrderRow(orderId) : Execution::OrderIdAllocator::ManualOrderRowsCapacity + GetAlgoOrderRow(orderId);
	}

	int32_t OrderRowsCapacity() const { return Execution::OrderIdAllocator::ManualOrderRowsCapacity + _serverHeader->AlgoOrderRowsCapacity; }

private:
	ALWAYS_INLINE static int32_t GetManualOrderRow(Execution::OrderId orderId) { return orderId.ClientId() * Execution::OrderIdAllocator::MaxOrdersPerPosition + orderId.LocalArrayIndex(); }

	ALWAYS_INLINE int32_t GetAlgoOrderRow(Execution::OrderId orderId) { return GetStrategyPositionHeader(orderId.PositionId()).GetReadonlyRef().OrderRowStart + orderId.LocalArrayIndex(); }

public:
	ALWAYS_INLINE Socket::SharedArrayEntry<Execution::PositionHeader>& GetStrategyPositionHeader(int32_t strategyPositionId) { return _strategyPositionHeaders[strategyPositionId]; }

	ALWAYS_INLINE Socket::SharedArrayEntry<Execution::PositionHeader>& GetServerPositionHeader(int32_t serverPositionId) { return _serverPositionHeaders[serverPositionId]; }

	// The position an order id names, a strategy's or the server's own.
	ALWAYS_INLINE Socket::SharedArrayEntry<Execution::PositionHeader>& GetPositionHeader(Execution::OrderId orderId)
	{
		return orderId.IsServerPosition() ? _serverPositionHeaders[orderId.PositionId()] : _strategyPositionHeaders[orderId.PositionId()];
	}

	// True when the id names a position this server run has handed out: any other id (a torn row's, another system's order) is no order of ours.
	ALWAYS_INLINE bool IsPositionAllocated(Execution::OrderId orderId)
	{
		Socket::SharedArray<Execution::PositionHeader>& positionHeaders = orderId.IsServerPosition() ? _serverPositionHeaders : _strategyPositionHeaders;
		return orderId.PositionId() < positionHeaders.Capacity && positionHeaders[orderId.PositionId()].GetReadonlyRef().IsAllocated();
	}

	// The instrument an order trades: what its position's row says; -1 when the id names no position.
	ALWAYS_INLINE int32_t GetInstrumentId(Execution::OrderId orderId)
	{
		// Why not IsPositionAllocated and then the row: this is asked several times per order message, and one look at the row answers both
		Socket::SharedArray<Execution::PositionHeader>& positionHeaders = orderId.IsServerPosition() ? _serverPositionHeaders : _strategyPositionHeaders;
		if (orderId.PositionId() >= positionHeaders.Capacity)
			return -1;
		const Execution::PositionHeader& positionHeader = positionHeaders[orderId.PositionId()].GetReadonlyRef();
		return positionHeader.IsAllocated() ? positionHeader.InstrumentId : -1;
	}

	// The CoreGroup whose thread and channel an order travels on: its instrument's.
	ALWAYS_INLINE int32_t GetCoreGroupId(Execution::OrderId orderId) { return GetInstrument(GetInstrumentId(orderId)).Header().State.CoreGroupId; }

	// The strategy an order books to: 0, the ServerStrategy, for the server's own position; -1 when the id names no position.
	ALWAYS_INLINE int32_t GetStrategyId(Execution::OrderId orderId) { return IsPositionAllocated(orderId) ? GetPositionHeader(orderId).GetReadonlyRef().StrategyId : -1; }

	// This context's own position in the instrument: the server's on the server, its strategy's on a client; -1 when it holds none.
	virtual int32_t GetPositionId(int32_t instrumentId) = 0;

private:
	ALWAYS_INLINE int32_t GetAllocatedPositionId(int32_t instrumentId)
	{
		int32_t positionId = GetPositionId(instrumentId);
		if (positionId < 0) [[unlikely]]
			ThrowPositionNotAllocated(instrumentId);
		return positionId;
	}

	[[noreturn]] NEVER_INLINE COLD void ThrowPositionNotAllocated(int32_t instrumentId) const
	{
		std::filesystem::path leaf = DirectoryPath.filename();
		throw std::out_of_range(Tools::GetTypeName(typeid(*this)) + ".GetAllocatedPositionId: " + std::to_string(instrumentId) + ", must be an instrument "
			+ (leaf.empty() ? DirectoryPath : leaf).string() + " holds a position in; get the position first (Client.GetPosition). (Parameter 'instrumentId')");
	}

public:
	// A template order id of this context's own position in the instrument, with no sender yet.
	Execution::OrderId NewOrderId(int32_t instrumentId) { return Execution::OrderId().PositionId(GetAllocatedPositionId(instrumentId)).IsServerPosition(_ownClientId < 0); }

	// This context's own position row, limit and exposure in the instrument: the firm's on the server, the strategy's on a client (see Spec.md "Two levels of risk limit").
	Socket::SharedArrayEntry<Execution::PositionHeader>& GetPositionHeader(int32_t instrumentId) { return (*_positionHeaders)[GetAllocatedPositionId(instrumentId)]; }
	Socket::SharedArrayEntry<Execution::RiskLimit>& GetRiskLimit(int32_t instrumentId) { return (*_riskLimits)[GetAllocatedPositionId(instrumentId)]; }
	Socket::SharedArrayEntry<Execution::WorkingRisk>& GetWorkingRisk(int32_t instrumentId) { return (*_workingRisks)[GetAllocatedPositionId(instrumentId)]; }

	// The limit of the position an order id names: the server loads and edits them; read-only on a client.
	Socket::SharedArrayEntry<Execution::RiskLimit>& GetRiskLimit(Execution::OrderId orderId)
	{
		return orderId.IsServerPosition() ? _serverRiskLimits[orderId.PositionId()] : _strategyRiskLimits[orderId.PositionId()];
	}

	// The waiting request for new firm limits on a server position: the server writes it, every context reads it.
	Socket::SharedArrayEntry<Provider::RiskLimitRequest>& GetRiskLimitRequest(int32_t serverPositionId) { return _serverRiskLimitRequests[serverPositionId]; }

	// A strategy position's order target: the server writes it, every context reads it.
	Socket::SharedArrayEntry<Execution::PositionOrderTarget>& GetPositionOrderTarget(int32_t strategyPositionId) { return _positionOrderTargets[strategyPositionId]; }

	// Its algo's acknowledgement of that target: the algo writes it, every context reads it.
	Socket::SharedArrayEntry<Execution::PositionOrderState>& GetPositionOrderState(int32_t strategyPositionId) { return _positionOrderStates[strategyPositionId]; }

	// Its algo's order slots, and its behaviours and their reasons: the algo writes it, every context reads it.
	Socket::SharedArrayEntry<Execution::AlgoState>& GetAlgoState(int32_t strategyPositionId) { return _algoStates[strategyPositionId]; }

	// Finds a strategy's position in an instrument among every strategy's; false when it has none. Cold path: one line read per position.
	bool TryGetStrategyPositionId(int32_t strategyId, int32_t instrumentId, int32_t& strategyPositionId)
	{
		int32_t strategyPositionsCount = LoadCount(_serverHeader->StrategyPositionsCount);
		for (strategyPositionId = 0; strategyPositionId < strategyPositionsCount; strategyPositionId++)
		{
			const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
			if (positionHeader.IsAllocated() && positionHeader.StrategyId == strategyId && positionHeader.InstrumentId == instrumentId)
				return true;
		}
		strategyPositionId = -1;
		return false;
	}

	// An algo may trade its position only while neither switch is Stopped: the position's own and the server's in the instrument, the
	// master switch a server workspace turns; ReduceOnly trades (see Spec.md "Algo stop"). Hot path: two plain byte reads, no allocation.
	ALWAYS_INLINE bool CanAlgoTrade(int32_t strategyPositionId)
	{
		const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
		return positionHeader.AlgoStatus != Execution::AlgoStatus::Stopped && GetServerPositionHeader(positionHeader.ServerPositionId).GetReadonlyRef().AlgoStatus != Execution::AlgoStatus::Stopped;
	}

	// True while either switch makes the position's algo reduce it only: what a client's RiskLayer applies. Hot path: two byte reads.
	ALWAYS_INLINE bool IsAlgoReduceOnly(int32_t strategyPositionId)
	{
		const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
		return positionHeader.AlgoStatus == Execution::AlgoStatus::ReduceOnly || GetServerPositionHeader(positionHeader.ServerPositionId).GetReadonlyRef().AlgoStatus == Execution::AlgoStatus::ReduceOnly;
	}

	// The lots a book holds: a strategy's position's, or, for the server's position, the ServerStrategy's: what the firm holds beyond
	// its strategies' (see Spec.md "Two pools of positions"). Cold path.
	int32_t GetBookQuantity(Execution::OrderId orderId)
	{
		int32_t quantity = GetPositionHeader(orderId).GetReadonlyRef().Quantity;
		if (!orderId.IsServerPosition())
			return quantity;
		int32_t strategyPositionsCount = LoadCount(_serverHeader->StrategyPositionsCount);
		for (int32_t strategyPositionId = 0; strategyPositionId < strategyPositionsCount; strategyPositionId++)
		{
			const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
			if (positionHeader.IsAllocated() && positionHeader.ServerPositionId == orderId.PositionId())
				quantity -= positionHeader.Quantity;
		}
		return quantity;
	}

	// True when the transfer may go ahead against the rows as they are now: the server enforces it and a server workspace's dialog
	// checks it before sending, so the two never disagree (see Spec.md "Position transfer"). Cold path.
	bool CanTransferPosition(const Provider::ControlTransferPosition& controlTransferPosition)
	{
		// Step 1: two books, both in one instrument
		Execution::OrderId fromOrderId = controlTransferPosition.FromOrderId;
		Execution::OrderId toOrderId = controlTransferPosition.ToOrderId;
		bool isOneInstrument = IsPositionAllocated(fromOrderId) && GetInstrumentId(fromOrderId) == GetInstrumentId(toOrderId);
		if (!isOneInstrument || fromOrderId.IsSamePosition(toOrderId))
			return false;

		// Step 2: part of the from book's position, on its side
		int32_t fromQuantity = GetBookQuantity(fromOrderId);
		int32_t quantity = controlTransferPosition.Quantity;
		auto sign = [](int32_t value) { return (value > 0) - (value < 0); };
		bool isPartOfPosition = quantity != 0 && sign(quantity) == sign(fromQuantity) && std::abs(quantity) <= std::abs(fromQuantity);
		if (!isPartOfPosition)
			return false;

		// Step 3: a price to book it at
		if (!std::isfinite(controlTransferPosition.Price))
			return false;

		// Step 4: no algo may trade either position meanwhile; the ServerStrategy has none
		bool canEitherAlgoTrade = (!fromOrderId.IsServerPosition() && CanAlgoTrade(fromOrderId.PositionId())) || (!toOrderId.IsServerPosition() && CanAlgoTrade(toOrderId.PositionId()));
		return !canEitherAlgoTrade;
	}

    virtual bool TryGetInstrumentId(int32_t instrumentHeaderId, int32_t& instrumentId) = 0;

	// Whether this context reads the instrument: every one in use on the server, those its client asked for on a client.
	ALWAYS_INLINE bool HasInstrument(int32_t instrumentId)
	{
		return static_cast<uint32_t>(instrumentId) < static_cast<uint32_t>(LoadCount(_serverHeader->InstrumentIdsCount))
			&& (_ownClientId < 0 || _clientIdsByInstrumentId[instrumentId].GetReadonlyRef()[_ownClientId]);
	}

	// Whether this context holds a position in the instrument: a client's own strategy's; the server's wherever any strategy or server workspace trades.
	bool HasPosition(int32_t instrumentId) { return HasInstrument(instrumentId) && GetPositionId(instrumentId) >= 0; }

	/// The ids of the instruments a context reads, or of those it holds a position in: walked in id order, or asked about one. A view of the
	/// shared rows, read as it is used, so it sees an instrument allocated since. Cold path: one row read per instrument in use.
	class InstrumentIdEnumerable
	{
	private:
		Context* _context;
		bool _isPositionRequired;
		int32_t _instrumentIdsCount;   // read once, so begin and end agree

	public:
		InstrumentIdEnumerable(Context& context, bool isPositionRequired) : _context(&context), _isPositionRequired(isPositionRequired), _instrumentIdsCount(LoadCount(context._serverHeader->InstrumentIdsCount)) {}

		bool operator[](int32_t instrumentId) const { return _isPositionRequired ? _context->HasPosition(instrumentId) : _context->HasInstrument(instrumentId); }

		class InstrumentIdEnumerator
		{
		private:
			const InstrumentIdEnumerable* _instrumentIds;
			int32_t _current;

		public:
			InstrumentIdEnumerator(const InstrumentIdEnumerable& instrumentIds, int32_t current) : _instrumentIds(&instrumentIds), _current(current) {}

			int32_t operator*() const { return _current; }

			InstrumentIdEnumerator& operator++()
			{
				while (++_current < _instrumentIds->_instrumentIdsCount && !(*_instrumentIds)[_current]) {}
				return *this;
			}

			bool operator!=(const InstrumentIdEnumerator& other) const { return _current != other._current; }
		};

		InstrumentIdEnumerator begin() const { return ++InstrumentIdEnumerator(*this, -1); }
		InstrumentIdEnumerator end() const { return InstrumentIdEnumerator(*this, _instrumentIdsCount); }
	};

	InstrumentIdEnumerable InstrumentIds() { return InstrumentIdEnumerable(*this, /*isPositionRequired*/ false); }
	InstrumentIdEnumerable PositionInstrumentIds() { return InstrumentIdEnumerable(*this, /*isPositionRequired*/ true); }

	// The strategy whose rows are this context's own: a client's id, or strategy 0 (the ServerStrategy) on the server.
	int32_t StrategyId() const { return _ownClientId < 0 ? Execution::OrderIdAllocator::ServerStrategyId : _ownClientId; }

	// Calls onOrder(state, target) for every working order, as C#'s EnumerateOrders walks them: the manual clients' rows first (unless
	// isManualIncluded is false), then each governed strategy position's block of algo order rows; optionally of one instrument (-1: all)
	// and booked to one strategy (-1: all). An order counts once the server's state row is about it and not Done; before that only a Create
	// of inFlightClientId that is still in flight counts (with an InFlight state), so another client's order shows once the server has it.
	template <typename OnOrder>
	void EnumerateOrders(int32_t instrumentId, int32_t strategyId, int32_t inFlightClientId, OnOrder&& onOrder, bool isManualIncluded = true)
	{
		int32_t strategyPositionsCount = LoadCount(_serverHeader->StrategyPositionsCount);
		Execution::OrderState orderState;
		Execution::OrderTarget orderTarget;

		// Step 1: the manual rows, each checked by its own order's position
		for (int32_t orderRow = 0; isManualIncluded && orderRow < Execution::OrderIdAllocator::ManualOrderRowsCapacity; orderRow++)
		{
			auto isGoverned = [&](Execution::OrderId orderId) { return (instrumentId == -1 || GetInstrumentId(orderId) == instrumentId) && (strategyId == -1 || GetStrategyId(orderId) == strategyId); };
			if (TryReadWorkingOrder(_manualOrderTargets[orderRow], _manualOrderStates[orderRow], inFlightClientId, isGoverned, orderState, orderTarget))
				onOrder(orderState, orderTarget);
		}

		// Step 2: each governed position's block
		for (int32_t strategyPositionId = 0; strategyPositionId < strategyPositionsCount; strategyPositionId++)
		{
			const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
			if (!positionHeader.IsAllocated() || (instrumentId != -1 && positionHeader.InstrumentId != instrumentId) || (strategyId != -1 && positionHeader.StrategyId != strategyId))
				continue;
			int32_t orderRowCount = GetOrderRowCount(positionHeader);
			int32_t orderRowStart = positionHeader.OrderRowStart;
			for (int32_t orderRow = orderRowStart; orderRow < orderRowStart + orderRowCount; orderRow++)
			{
				// Why no check of its own: an algo row's position was checked with its block
				if (TryReadWorkingOrder(_algoOrderTargets[orderRow], _algoOrderStates[orderRow], inFlightClientId, [](Execution::OrderId) { return true; }, orderState, orderTarget))
					onOrder(orderState, orderTarget);
			}
		}
	}

	// How many order rows the position has; the start of its block is readable once this is not 0 (the server writes the start first).
	ALWAYS_INLINE static int32_t GetOrderRowCount(const Execution::PositionHeader& positionHeader)
	{
		return std::atomic_ref<uint8_t>(const_cast<uint8_t&>(positionHeader.OrderRowCount)).load(std::memory_order_acquire);
	}

private:
	// One order row, copied out untorn; false when it holds no working order that isGoverned accepts (see EnumerateOrders).
	template <typename IsGoverned>
	static bool TryReadWorkingOrder(Socket::SharedArrayEntry<Execution::OrderTarget>& targetEntry, Socket::SharedArrayEntry<Execution::OrderState>& stateEntry, int32_t inFlightClientId, IsGoverned&& isGoverned,
		Execution::OrderState& currentState, Execution::OrderTarget& currentTarget)
	{
		// Why: by the target row: a Create the server has not answered yet has no state row in a fresh slot
		if (targetEntry.IsEmpty())
			return false;
		const Execution::OrderState& state = stateEntry.GetReadonlyRef();
		const Execution::OrderTarget& target = targetEntry.GetReadonlyRef();

		while (true)
		{
			uint64_t stateSeq0 = stateEntry.GetSeq();
			uint64_t targetSeq0 = targetEntry.GetSeq();

			// Why: skipped this walk, not retried: a live writer finishes in nanoseconds, but a row a dead client left mid-write would spin this forever
			if (Socket::Protocol::IsWriteInProgress(stateSeq0) || Socket::Protocol::IsWriteInProgress(targetSeq0))
				return false;

			Execution::OrderId orderId = target.OrderHeader.OrderId;
			if (orderId == Execution::OrderId() || !isGoverned(orderId))
				return false;

			// Why: until the server's row is about this order, the client's row says whether one is in flight
			bool isSameOrder = state.OrderHeader.OrderId == orderId;
			// Why: another client's order is listed only once the server has it: a cancel from here could otherwise reach the
			// server ahead of that client's Create and be dropped; this GUI's own orders follow its channel, so they show from the click
			bool isDone = isSameOrder ? state.OrderStateStatus == Execution::OrderStateStatus::Done
				: target.OrderTargetStatus != Execution::OrderStateStatus::Active || orderId.ClientId() != inFlightClientId;
			if (isDone)
			{
				if (stateSeq0 != stateEntry.GetSeq() || targetSeq0 != targetEntry.GetSeq())
					continue;
				return false;
			}

			currentTarget = target;
			if (isSameOrder)
				currentState = state;
			else
				Execution::OrderState::NewInFlight(currentTarget, currentState);

			if (stateSeq0 == stateEntry.GetSeq() && targetSeq0 == targetEntry.GetSeq())
				return true;
		}
	}

public:

	// The newest NIC time among this context's books: every instrument's for the server's context, the strategy's own for a
	// client's. Cold path (a Workspace's clock, each refresh; the simulation scenario's interject).
	Tools::Timestamp GetLatestMarketDataTimestamp()
	{
		Tools::Timestamp latestNicTimestamp = Tools::Timestamp::MinValue;
		for (int32_t instrumentId : InstrumentIds())
		{
			// Why the entry, not GetMarketByPrice64: an instrument freed since InstrumentIds was read would throw; its old time does no harm
			Tools::Timestamp nicTimestamp = _marketsByPrice[instrumentId].GetReadonlyRef().NicTimestamp;
			latestNicTimestamp = Tools::Timestamp::Max(nicTimestamp, latestNicTimestamp);
		}
		return latestNicTimestamp;
	}

	// One per Currency, server-written at startup: the dollars one of its units is worth, which every
	// instrument of that currency reads its profit through.
	Socket::SharedArrayEntry<double>& GetExchangeRate(Data::Currency currency)
	{
		return _exchangeRates[static_cast<int32_t>(currency)];
	}

	// One per tick rule, server-written at startup: the bands every instrument on the rule trades on; empty for a fixed grid.
	Socket::SharedArrayEntry<Data::TickBands>& GetTickBands(Data::TickRuleType tickRuleType)
	{
		return _tickBands[static_cast<int32_t>(tickRuleType)];
	}

	Socket::SharedArrayEntry<Execution::MessageEfficiency>& GetMessageEfficiency(int32_t productGroupId)
	{
		return _messageEfficiency[productGroupId];
	}

	// Finds a client by its exact name; false when no client has it.
	bool TryGetClientId(const Tools::String256& clientName, int32_t& clientId)
	{
		for (int32_t candidateClientId : ServerHeader().GetReadonlyRef().ClientIds)
		{
			if (!_clientSocketHeaders[candidateClientId].IsEmpty() && _clientSocketHeaders[candidateClientId].Read().ClientName == clientName)
			{
				clientId = candidateClientId;
				return true;
			}
		}
		clientId = -1;
		return false;
	}

	// One per CoreGroup, server-written. RollingRateLimit today; another model would be a different 64-byte view of the same row, cast by the caller (see Spec.md).
	Socket::SharedArrayEntry<Execution::RollingRateLimit>& GetRateLimit(int32_t coreGroupId)
	{
		return _rateLimits[coreGroupId];
	}

	// One per CoreGroup, server-written when it loads the CoreGroup's file: the name and the cores its threads pin to.
	Socket::SharedArrayEntry<Provider::CoreGroup>& GetCoreGroup(int32_t coreGroupId)
	{
		return _coreGroups[coreGroupId];
	}

	// Throws when no loaded CoreGroup has that name: a client asking for a group the server does not have is a setup error.
	int32_t GetCoreGroupId(const Tools::String16& coreGroupName)
	{
		for (int32_t coreGroupId : ServerHeader().GetReadonlyRef().CoreGroupIds)
		{
			Socket::SharedArrayEntry<Provider::CoreGroup>& coreGroupEntry = _coreGroups[coreGroupId];
			if (!coreGroupEntry.IsEmpty() && coreGroupEntry.GetReadonlyRef().CoreGroupName == coreGroupName)
				return coreGroupId;
		}
		throw std::runtime_error(GetFullTypeName(typeid(*this)) + ".GetCoreGroupId(" + coreGroupName.ToString() + "), no CoreGroup with that name in " + CoreGroupsDirectoryPath.string());
	}

	Socket::SharedArrayEntry<Data::MarketByPrice64>& GetMarketByPrice64(int32_t instrumentId)
	{
		ThrowIfInstrumentIdOutOfRange(instrumentId);
		return _marketsByPrice[instrumentId];
	}

	// The instrument's quote as this context sees it: in a strategy's own context (open for writing, the only one fed) its own
	// book; in any other (a GUI, the server) the server's book, read in place between two reads of the row's sequence (no copy).
	// False while there is no quote, or the server's row is unwritten, mid-write or changes under the read (C# Context.TryGetQuote).
	// Why no spin: a writer that died mid-write leaves the row odd forever; a caller just asks again on its next refresh.
	bool TryGetQuote(int32_t instrumentId, Data::Quote& quote)
	{
		if (ClientAccess == Tools::Access::Write)
			return GetInstrument(instrumentId).TryGetQuote(quote);
		Socket::SharedArrayEntry<Data::MarketByPrice64>& marketByPriceEntry = GetMarketByPrice64(instrumentId);
		uint64_t sequenceBefore = marketByPriceEntry.GetSeq();
		quote = Data::Quote{};
		if (sequenceBefore == 0ULL || Socket::Protocol::IsWriteInProgress(sequenceBefore))
			return false;
		bool isQuotable = GetInstrument(instrumentId).TryGetQuote(marketByPriceEntry.GetReadonlyRef(), quote);
		std::atomic_thread_fence(std::memory_order_seq_cst);   // Why: the field reads above must complete before the sequence is read again
		return isQuotable && marketByPriceEntry.GetSeq() == sequenceBefore;
	}

	// Per CoreGroup's link, written by the C# Mirror; below 0: disconnected (C# Context.GetLatency)
	Socket::SharedArrayEntry<Tools::Duration>& GetLatency(int32_t coreGroupId)
	{
		return _latencies[coreGroupId];
	}

	// Common shared memory accessors
	Socket::SharedArrayEntry<Data::InstrumentHeader>& GetInstrumentHeader(int32_t instrumentHeaderId)
	{
		ThrowIfInstrumentHeaderIdOutOfRange(instrumentHeaderId);
		return _instrumentHeaders[instrumentHeaderId];
	}

	// Startup-only reverse lookup for Server.LoadInstruments: the persisted record carries the
	// exchange's id, which is stable across sessions, whereas InstrumentHeaderId is just this run's
	// load order. Returns -1 when the contract is no longer listed, so the caller can skip it.
	int32_t GetInstrumentHeaderIdByExchangeInstrumentId(int32_t exchangeInstrumentId)
	{
		int32_t instrumentsCount = ServerHeader().GetReadonlyRef().InstrumentsCount;
		for (int32_t instrumentHeaderId = 0; instrumentHeaderId < instrumentsCount; instrumentHeaderId++)
		{
			if (_instrumentHeaders[instrumentHeaderId].GetReadonlyRef().Definition.ExchangeInstrumentId == exchangeInstrumentId)
				return instrumentHeaderId;
		}
		return -1;
	}

	Socket::SharedArrayEntry<int32_t>& GetInstrumentHeaderIdByInstrumentId(int32_t instrumentId)
	{
		ThrowIfInstrumentIdOutOfRange(instrumentId);
		return _instrumentHeaderIdByInstrumentId[instrumentId];
	}

	/// The header row of this instrument, through its slot in InstrumentHeaderIdByInstrumentId; throws if the id is out of range.
	Socket::SharedArrayEntry<Data::InstrumentHeader>& GetInstrumentHeaderByInstrumentId(int32_t instrumentId)
	{
		return GetInstrumentHeader(GetInstrumentHeaderIdByInstrumentId(instrumentId).GetReadonlyRef());
	}

	Socket::SharedArrayEntry<Provider::ServerHeader>& ServerHeader()
	{
		return _serverHeaderBox.GetEntry();
	}

	ALWAYS_INLINE Data::Instrument& GetInstrument(int32_t instrumentId)
	{
		// Why no check before the read but the bounds: an id is never taken back, so an instrument built once stays right
		std::unique_ptr<Data::Instrument>& instrument = _instruments[GetIndex(instrumentId, _instruments.size())];
		if (!instrument) [[unlikely]]
			CreateInstrument(instrumentId);
		return *instrument;
	}

	ALWAYS_INLINE Position& GetPosition(int32_t instrumentId)
	{
		std::unique_ptr<Position>& position = _positions[GetIndex(instrumentId, _positions.size())];
		if (!position) [[unlikely]]
			CreatePosition(instrumentId);
		return *position;
	}

private:
	// C#'s array index: past the bounds throws IndexOutOfRangeException.
	ALWAYS_INLINE static size_t GetIndex(int32_t instrumentId, size_t length)
	{
		if (static_cast<uint32_t>(instrumentId) >= length) [[unlikely]]
			throw std::out_of_range("Index was outside the bounds of the array.");
		return static_cast<size_t>(instrumentId);
	}

public:
	ALWAYS_INLINE void ThrowIfInstrumentIdOutOfRange(int32_t instrumentId)
	{
		if (!HasInstrument(instrumentId)) [[unlikely]]
		{
			throw std::out_of_range(GetFullTypeName(typeid(*this)) + ".ThrowIfInstrumentIdOutOfRange(" + std::to_string(instrumentId) + "), instrumentId has not been allocated. (Parameter 'instrumentId')");
		}
	}

	ALWAYS_INLINE void ThrowIfInstrumentHeaderIdOutOfRange(int32_t instrumentHeaderId)
	{
		int32_t maxCount = ServerHeader().GetReadonlyRef().InstrumentsCount;
		if (instrumentHeaderId < 0 || instrumentHeaderId >= maxCount) [[unlikely]]
		{
			throw std::out_of_range(GetFullTypeName(typeid(*this)) + ".ThrowIfInstrumentHeaderIdOutOfRange(" + std::to_string(instrumentHeaderId) + "), instrumentHeaderId should be less than: " + std::to_string(maxCount) + " (Parameter 'instrumentHeaderId')");
		}
	}

	ALWAYS_INLINE void ThrowIfClientIdOutOfRange(int32_t clientId)
	{
		if (!ServerHeader().GetReadonlyRef().ClientIds[clientId]) [[unlikely]]
		{
			throw std::out_of_range(GetFullTypeName(typeid(*this)) + ".ThrowIfClientIdOutOfRange(" + std::to_string(clientId) + "), clientId has not been allocated. (Parameter 'clientId')");
		}
	}

protected:
    std::atomic<bool> _lock{false};
	NEVER_INLINE void CreateInstrument(int32_t instrumentId)
	{
		ThrowIfInstrumentIdOutOfRange(instrumentId);

		// Materialize a spread's legs BEFORE taking the non-reentrant lock: the Spread branch
		// below resolves them via GetInstrument, which must hit the cache, not re-enter
		// CreateInstrument (self-deadlock; shipped and caught on the C# side). Value copy via
		// GetReadonlyRef - clients map headers read-only, GetRef would throw.
		int32_t instrumentHeaderId = GetInstrumentHeaderIdByInstrumentId(instrumentId).Read();
		if (GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef().Definition.InstrumentType == Data::InstrumentType::Spread)
		{
			Data::LeggedHeader leggedHeader = GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef().AsLegged();
			for (const Data::LegHeader& legHeader : leggedHeader.Legs())
				GetInstrument(GetInstrumentId(legHeader.InstrumentHeaderId));
		}

        Tools::RAIISpinLock lock(_lock);
        if (_instruments[static_cast<size_t>(instrumentId)])
            return;

		Socket::SharedArrayEntry<Data::InstrumentHeader>& instrumentHeaderEntry = GetInstrumentHeader(instrumentHeaderId);
		const Data::InstrumentDefinition definition = instrumentHeaderEntry.GetReadonlyRef().Definition;
		Socket::SharedArrayEntry<double>& exchangeRateEntry = GetExchangeRate(definition.Currency);

		// A client's instrument holds its own book, one per client context (C#: one per process, shared; P55, A15); a server's reads the server's row
		if (_ownClientId >= 0)
			_clientBooks[static_cast<size_t>(instrumentId)] = std::make_unique<ClientBook>();
		Socket::SharedArrayEntry<Data::MarketByPrice64>& mbpEntry = _ownClientId >= 0 ? _clientBooks[static_cast<size_t>(instrumentId)]->Entry : _marketsByPrice[instrumentId];
		std::unique_ptr<Data::Instrument> instrument = nullptr;

		switch (definition.InstrumentType)
		{
			case Data::InstrumentType::Future:
				instrument = std::make_unique<class Data::Future>(instrumentHeaderEntry.Cast<Data::FutureHeader>(), mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Option:
				instrument = std::make_unique<class Data::Option>(instrumentHeaderEntry.Cast<Data::OptionHeader>(), mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Stock:
				instrument = std::make_unique<class Data::Stock>(instrumentHeaderEntry.Cast<Data::StockHeader>(), mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Index:
				instrument = std::make_unique<class Data::Index>(instrumentHeaderEntry, mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Forex:
				instrument = std::make_unique<class Data::Forex>(instrumentHeaderEntry, mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Perpetual:
				instrument = std::make_unique<class Data::Perpetual>(instrumentHeaderEntry.Cast<Data::PerpetualHeader>(), mbpEntry, exchangeRateEntry);
				break;
			case Data::InstrumentType::Spread:
				instrument = std::make_unique<class Data::Spread>(instrumentHeaderEntry.Cast<Data::LeggedHeader>(), mbpEntry, exchangeRateEntry, GetLegInstruments(instrumentHeaderEntry.GetReadonlyRef().AsLegged()));
				break;
			default:
				throw std::runtime_error(GetFullTypeName(typeid(*this)) + ".CreateInstrument(" + std::to_string(instrumentId) + "), Unknown instrument type: " + std::to_string(static_cast<int32_t>(definition.InstrumentType)));
		}

		_instruments[static_cast<size_t>(instrumentId)] = std::move(instrument);
	}

	// A spread's legs' instruments, in the header's order; built before the lock (see CreateInstrument), so these hit the cache
	std::vector<const Data::Instrument*> GetLegInstruments(const Data::LeggedHeader& leggedHeader)
	{
		std::vector<const Data::Instrument*> legInstruments;
		for (const Data::LegHeader& legHeader : leggedHeader.Legs())
			legInstruments.push_back(&GetInstrument(GetInstrumentId(legHeader.InstrumentHeaderId)));
		return legInstruments;
	}

	NEVER_INLINE void CreatePosition(int32_t instrumentId)
	{
		Data::Instrument& instrument = GetInstrument(instrumentId);   // Why first: it takes the same lock
		Tools::RAIISpinLock lock(_lock);
		std::unique_ptr<Position>& position = _positions[static_cast<size_t>(instrumentId)];
		if (!position)
			position = std::make_unique<Position>(instrument, *this, NewOrderId(instrumentId), _ownClientId);
	}

    int32_t GetInstrumentId(int32_t instrumentHeaderId) 
    {
		ThrowIfInstrumentHeaderIdOutOfRange(instrumentHeaderId);
		const Data::InstrumentHeader& instrumentHeader = _instrumentHeaders[instrumentHeaderId].GetReadonlyRef();
		return instrumentHeader.State.InstrumentId;
	}
};

class ServerContext : public Context
{
public:

	// Server-only: the client and instrument allocations the server replays at startup. A client
	// context has neither, so these live here rather than on Context.
	const std::filesystem::path ClientsDirectoryPath;
	const std::filesystem::path InstrumentsDirectoryPath;

private:
	std::map<std::pair<std::string, std::string>, Data::Fees> _feesByExchangeAndRoot;   // each product's fees file, read once, at its first header (the publishing thread only)

public:

	// Startup-only reverse lookup for Server::LoadPositions: a position file is named after its instrument's symbol.
	// Returns -1 when no listed instrument has that symbol, so the caller can report it.
	int32_t GetInstrumentHeaderIdBySymbol(const std::string& symbol)
	{
		int32_t instrumentsCount = ServerHeader().GetReadonlyRef().InstrumentsCount;
		for (int32_t instrumentHeaderId = 0; instrumentHeaderId < instrumentsCount; instrumentHeaderId++)
		{
			if (GetSymbol(instrumentHeaderId) == symbol)
				return instrumentHeaderId;
		}
		return -1;
	}

private:
	// The header's symbol, read through its seqlock; "?" for a header with no symbology or one not written (C#'s
	// NewSymbolStrings, whose Symbol GetInstrumentHeaderIdBySymbol compares).
	std::string GetSymbol(int32_t instrumentHeaderId)
	{
		try
		{
			return GetInstrumentHeader(instrumentHeaderId).Read().Symbology()->Symbol();
		}
		catch (...)
		{
			return "?";   // Why: an instrument type with no Symbology (or an unwritten header) must never take down the caller
		}
	}

public:

	std::filesystem::path GetClientsFilePath(Tools::Timestamp date)
	{
		return ClientsDirectoryPath / (date.ToDateString() + ".allocateclient");
	}

	std::filesystem::path GetInstrumentsFilePath(Tools::Timestamp date)
	{
		return InstrumentsDirectoryPath / (date.ToDateString() + ".allocateinstrument");
	}

	// Beside the .position files, which hold what each position is worth: this one holds which position each id is, for the week.
	std::filesystem::path GetPositionsFilePath(Tools::Timestamp date)
	{
		return PositionsDirectoryPath / (date.ToDateString() + ".allocateposition");
	}


	ServerContext(const std::filesystem::path& serverName, Tools::Access access)
    : Context("ServerContext", serverName.string(), serverName, access, Tools::Access::Read),
      ClientsDirectoryPath(ServerName / "Clients"),
      InstrumentsDirectoryPath(ServerName / "Instruments"),
      ServerStrategyName(GetStrategyDirectoryPath(ServerName.filename().string()))
	{
		_positionHeaders = &_serverPositionHeaders;
		_riskLimits = &_serverRiskLimits;
		_workingRisks = &_serverWorkingRisks;

		// As C# (GetLegHeader ??= ...): a ServerContext installs the lookup, as it lives as long as its process; it reads through
		// the seqlock and throws on an empty row. SET ONCE: std::function assignment is not atomic.
		if (!Data::LeggedHeader::GetLegHeader)
		{
			Data::LeggedHeader::GetLegHeader = [this](int32_t instrumentHeaderId)
			{
				return GetInstrumentHeader(instrumentHeaderId).Read();
			};
			_isLegHeaderOwner = true;
		}

		std::filesystem::create_directories(ClientsDirectoryPath);
		std::filesystem::create_directories(InstrumentsDirectoryPath);

		// Write mode: the server names its CoreGroups in files, one static JSON CoreGroup each, and each group's rate
		// limit follows by name from its .ratelimit file, static JSON too; Max in simulation and Min in realtime without one, like .risklimit.
		// The channel and thread for an id were built from ServerHeader.CoreGroupIds, so a file outside that set is fatal.
		if (access == Tools::Access::Write)
		{
			const Provider::ServerHeader& serverHeader = ServerHeader().GetReadonlyRef();
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(CoreGroupsDirectoryPath))
			{
				if (!entry.is_regular_file() || entry.path().extension() != ".coregroup")
					continue;

				Provider::CoreGroup coreGroup = Tools::Json::Deserialize<Provider::CoreGroup>(Tools::ReadAllText(entry.path()));
				int32_t coreGroupId = coreGroup.CoreGroupId;
				if (!serverHeader.CoreGroupIds[coreGroupId])
					throw std::runtime_error(GetFullTypeName(typeid(*this)) + "(" + ServerName.string() + "), " + entry.path().string() + ": CoreGroupId " + std::to_string(coreGroupId) + " is not set in ServerHeader.CoreGroupIds");
				_coreGroups[coreGroupId].Write(coreGroup);

				std::filesystem::path rateLimitPath = GetRateLimitFilePath(DirectoryPath, coreGroup.CoreGroupName.ToString());
				Execution::RateLimit rateLimit = std::filesystem::exists(rateLimitPath)
					? Tools::Json::Deserialize<Execution::RateLimit>(Tools::ReadAllText(rateLimitPath))
					: (Tools::Clock::Mode() == Tools::ClockMode::Simulation ? Execution::RateLimit::GetMaxLimits(coreGroupId) : Execution::RateLimit::GetMinLimits(coreGroupId));
				rateLimit.RateLimitId = coreGroupId;
				_rateLimits[coreGroupId].Write(Execution::RollingRateLimit(rateLimit));
			}

			// USD and USc are conversions, not quotes: nothing fetches them, so they are not worth a daily file. A file still wins.
			_exchangeRates[static_cast<int32_t>(Data::Currency::USD)].Write(1.0);
			_exchangeRates[static_cast<int32_t>(Data::Currency::USc)].Write(0.01);

			// Dollars for one unit of every currency that has a file, its last line, as .risklimit is read. Why only the files
			// present: a box that trades no yen needs no yen file, and an instrument whose currency has none is refused at
			// allocation instead of being priced at zero. A replay values its yen at the file's newest rate (see Spec.md).
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(ExchangeRatesDirectoryPath))
			{
				if (!entry.is_regular_file() || entry.path().extension() != ".exchangerate")
					continue;
				Data::Currency currency = Data::Currencies::FromString(entry.path().stem().string());
				std::optional<std::string> exchangeRateLine = Tools::ReadLastLine(entry.path().string());
				double usdRate = exchangeRateLine ? Tools::Json::Deserialize<Data::ExchangeRate>(exchangeRateLine.value()).UsdRate : Tools::NaN;
				ThrowIfExchangeRateIsNotValid(currency, usdRate);
				_exchangeRates[static_cast<int32_t>(currency)].Write(usdRate);
			}

			// Every tick rule that has a file, one static JSON TickRule each; a rule with none is a fixed grid (see Spec.md "Tick bands")
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(TickRulesDirectoryPath))
			{
				if (!entry.is_regular_file() || entry.path().extension() != ".tickrule")
					continue;
				Data::TickRule tickRule = Tools::Json::Deserialize<Data::TickRule>(Tools::ReadAllText(entry.path()));
				_tickBands[static_cast<int32_t>(tickRule.TickRuleType)].Write(Data::TickBands::FromBands(tickRule.TickBands));
			}
		}
	}

private:
	// A currency's rate must exist and be positive: NaN means its file is empty, 0 means it has no file at all.
	// Why not on the read path: it is written once at startup and cannot change during the run (see Spec.md).
	static void ThrowIfExchangeRateIsNotValid(Data::Currency currency, double usdRate)
	{
		// Why not <= 0: every comparison against NaN is false, so a missing rate would walk straight past that test
		if (!(usdRate > 0))
			throw std::runtime_error("ServerContext.ThrowIfExchangeRateIsNotValid(" + Tools::EnumName(currency) + "): rate is " + FormatDouble(usdRate)
				+ ", must be greater than 0; add " + Tools::EnumName(currency) + ".exchangerate to the server's ExchangeRates folder and restart.");
	}

	// What the server can price: a point value above 0 for every traded type (0 means whoever built its header did not stamp it), and
	// a linear perpetual only. Why not a spread or an index: a spread's fills post to its legs, and an index is never traded.
	static void ThrowIfNotPriceable(const Data::InstrumentHeader& instrumentHeader)
	{
		const Data::InstrumentDefinition& definition = instrumentHeader.Definition;
		bool isPriced = definition.InstrumentType != Data::InstrumentType::Spread && definition.InstrumentType != Data::InstrumentType::Index;
		// Why not <= 0: NaN walks past that test
		if (isPriced && !(definition.PointValue > 0))
			throw std::runtime_error("ServerContext.ThrowIfNotPriceable(" + definition.Root.ToString() + "): PointValue is " + FormatDouble(definition.PointValue)
				+ ", must be greater than 0; rebuild its InstrumentDetails with a PointValue.");
		if (definition.InstrumentType == Data::InstrumentType::Perpetual && instrumentHeader.AsPerpetual().Perpetual.IsInverse)
			throw std::logic_error("ServerContext.ThrowIfNotPriceable(" + definition.Root.ToString() + "): an inverse perpetual pays profit in its base asset, which positions do not support yet; trade a linear one.");
	}

public:
	static inline std::filesystem::path DirectoriesPath()
	{
		return DirectoriesRoot / "Servers" / (Tools::Clock::Mode() == Tools::ClockMode::Simulation ? "Simulation" : "Realtime");
	}

	static inline std::filesystem::path GetDirectoryPath(const std::string& serverName)
	{
		// Why the leaf: as C#'s Path.GetFileName, so a full path or a nested name names the same folder on both sides;
		// an empty leaf adds no separator, as C#'s Path.Combine(DirectoriesPath, "")
		std::filesystem::path leaf = std::filesystem::path(serverName).filename();
		return leaf.empty() ? DirectoriesPath() : DirectoriesPath() / leaf;
	}

	// The ServerStrategy's name: the Strategies folder under the server's leaf name. No client may take it (AllocateClientId), so a
	// record's "Strategy" is never ambiguous (see Spec.md "Strategy 0").
	const std::filesystem::path ServerStrategyName;

	// Throws unless <server>/CalendarHeader names a live CalendarPublisher; a server that requires a calendar calls it before posting
	// its header. The box is released at once, so a restarted publisher finds it gone (see Spec.md "Production calendar processes"). Startup.
	static void ThrowIfCalendarNotRunning(const std::string& serverName)
	{
		Socket::LetterBox<Provider::CalendarHeader> calendarHeaderBox(std::filesystem::path(serverName) / "CalendarHeader", Tools::Access::Read);
		Provider::CalendarHeader calendarHeader;
		int32_t calendarProcessId = calendarHeaderBox.TryPeek(calendarHeader) ? calendarHeader.CalendarProcessId : 0;
		calendarHeaderBox.Dispose();
		if (!Tools::IsProcessAlive(calendarProcessId))
			throw std::logic_error("ServerContext.ThrowIfCalendarNotRunning: " + serverName + " has no running CalendarPublisher (posted process " + std::to_string(calendarProcessId)
				+ "), must have one; start its environment's CalendarPublisher first (CalendarPublisher Production for CME_Production, NewRelease for CME_NewRelease), then the server.");   // C#'s InvalidOperationException
	}

	static inline Socket::LetterBox<Provider::ServerHeader> Connect(const Provider::ServerHeader& serverHeader)
	{
        std::string serverNameStr = serverHeader.ServerName.ToString();
		// Path-joined, matching Context's _serverHeaderBox. Concatenating here names a different
		// region, and Context::EnsureConnected() then spins forever on a box nobody writes.
		Socket::LetterBox<Provider::ServerHeader> serverHeaderBox(std::filesystem::path(serverNameStr) / "ServerHeader", Tools::Access::Write);

		// Reserve the ServerStrategy before anyone can connect. AllocateClientId hands out
		// ClientIds.LowestClear(), so without this the FIRST client to attach takes id 0 and every
		// manual order from a server workspace would be attributed to it. Pre-setting the bit both
		// keeps it out of the allocator and makes the slot addressable — ThrowIfClientIdOutOfRange
		// and the RiskLayer's StrategyIdNotAllocated check each test this bit.
		Provider::ServerHeader reserved = serverHeader;
		reserved.ClientIds.Set(Execution::OrderIdAllocator::ServerStrategyId);
		reserved.ServerProcessId = static_cast<int32_t>(getpid());

		// Never overwrite a dead run's header: the server would start on that run's rows and rings (see Spec.md)
		if (!serverHeaderBox.TryStore(reserved))
		{
			int32_t previousServerProcessId = serverHeaderBox.GetEntry().GetReadonlyRef().ServerProcessId;
			serverHeaderBox.Dispose();
			throw std::runtime_error(Tools::IsProcessAlive(previousServerProcessId)
				? "ServerContext.Connect: " + serverNameStr + " is already running as process " + std::to_string(previousServerProcessId) + "; stop it before starting another"
				: "ServerContext.Connect: " + serverNameStr + "'s previous server (process " + std::to_string(previousServerProcessId) + ") has exited, but other processes still map its shared memory; stop its clients (Local Mirror, algos, Workspaces) and start again");
		}

		return serverHeaderBox;
	}

	// --- Global Implementations ---
	int32_t GetPositionId(int32_t instrumentId) override
	{
		return HasInstrument(instrumentId) ? LoadCount(_serverPositionIdByInstrumentId[instrumentId].GetReadonlyRef()) : -1;
	}

	// --- Specific Server Expositions ---
	const Socket::SharedArrayEntry<Socket::SocketHeader>& GetSocketHeader(int32_t clientId)
	{
		ThrowIfClientIdOutOfRange(clientId);
		return _clientSocketHeaders[clientId];
	}

	// The directory a client's books are filed under: its socket's name, or ServerStrategyName for strategy 0, which has no socket (see Spec.md).
	std::string GetClientName(int32_t clientId)
	{
		return clientId == Execution::OrderIdAllocator::ServerStrategyId ? ServerStrategyName.string() : GetSocketHeader(clientId).GetReadonlyRef().ClientName.ToString();
	}

    int32_t AllocateClientId(const Socket::SocketHeader& socketHeader)
    {       
        // The server's leaf name is reserved for strategy 0's directory — a client named after the
        // server would share the ServerStrategy's files. See Spec.md.
        if (socketHeader.ClientName == Tools::String256(ServerStrategyName.string()))
            return static_cast<int32_t>(Socket::ConnectRefusal::ReservedClientName);

        Socket::SharedArrayEntry<Provider::ServerHeader>& serverHeaderEntry = ServerHeader();
        Provider::ServerHeader& serverHeader = serverHeaderEntry.GetRef();
        Tools::Bitset64& clientIds = serverHeader.ClientIds;

        int32_t existingClientId = -1;
        if (TryGetClientId(socketHeader.ClientName, existingClientId))
            return existingClientId;
        int32_t clientId = socketHeader.ClientId < 0 ? clientIds.LowestClear() : socketHeader.ClientId;

        if (clientId < 0)
            return static_cast<int32_t>(Socket::ConnectRefusal::NoClientIdAvailable);

        serverHeaderEntry.AcquireLock();
        Socket::SocketHeader socketHeaderCopy = socketHeader;
        socketHeaderCopy.ClientId = clientId;
        _clientSocketHeaders[clientId].Write(socketHeaderCopy);
        serverHeader.ClientIds.Set(clientId);
        serverHeaderEntry.ReleaseLock();

        return clientId;
    }

    Socket::SocketHeader DeallocateClient(int32_t clientId)
    {
        for (int32_t instrumentId : InstrumentIds())
            _clientIdsByInstrumentId[instrumentId].GetRef().Clear(clientId);
        return _clientSocketHeaders[clientId].GetReadonlyRef();
    }

    bool TryGetInstrumentId(int32_t instrumentHeaderId, int32_t& instrumentId) override
	{
		instrumentId = GetInstrumentId(instrumentHeaderId);
		if (instrumentId < 0)
			return false;

		return true;
	}

    void OnInstrumentHeader(const Data::InstrumentHeader& instrumentHeader)
    {
        Socket::SharedArrayEntry<Provider::ServerHeader> serverHeaderEntry = ServerHeader();
        Provider::ServerHeader& serverHeader = serverHeaderEntry.GetRef();
        if (serverHeader.InstrumentsCount >= serverHeader.InstrumentsCapacity)
            throw std::out_of_range("ServerContext.OnInstrumentHeader: InstrumentsCount(" + std::to_string(serverHeader.InstrumentsCount) + ") >= InstrumentsCapacity(" + std::to_string(serverHeader.InstrumentsCapacity) + ") (Parameter 'InstrumentsCount')");

        Data::InstrumentHeader publishedInstrumentHeader = instrumentHeader;   // Why a copy: the caller's row is read-only here
        publishedInstrumentHeader.State.InstrumentId = -1;
        publishedInstrumentHeader.State.ProductGroupId = -1;
        publishedInstrumentHeader.State.InstrumentHeaderId = serverHeader.InstrumentsCount;
        const Data::Fees& fees = GetFees(publishedInstrumentHeader.Definition.Exchange, publishedInstrumentHeader.Definition.Root);
        publishedInstrumentHeader.State.ExchangeMakerFee = fees.ExchangeMakerFee;
        publishedInstrumentHeader.State.ExchangeTakerFee = fees.ExchangeTakerFee;
        publishedInstrumentHeader.State.ClearingFee = fees.ClearingFee;

        Socket::SharedArrayEntry<Data::InstrumentHeader> instrumentHeaderEntry = _instrumentHeaders[publishedInstrumentHeader.State.InstrumentHeaderId];
        instrumentHeaderEntry.Write(publishedInstrumentHeader);

        serverHeaderEntry.AcquireLock();
        serverHeader.InstrumentsCount++;
        serverHeaderEntry.ReleaseLock();
    }

private:
	// The product's fees from its file, read once and kept: every expiry and spread of an exchange's root shares them. No file
	// means no fees (0), as every header read before fees had files. Called as headers are published; cold path.
	const Data::Fees& GetFees(const Tools::String8& exchange, const Tools::String8& root)
	{
		// Step 1: already read for an earlier header of this product
		std::pair<std::string, std::string> key(exchange.ToString(), root.ToString());
		auto found = _feesByExchangeAndRoot.find(key);
		if (found != _feesByExchangeAndRoot.end())
			return found->second;

		// Step 2: its file, which must name the product it is filed under
		std::filesystem::path feesPath = GetFeesFilePath(DirectoryPath, key.first, key.second);
		Data::Fees fees = std::filesystem::exists(feesPath) ? Tools::Json::Deserialize<Data::Fees>(Tools::ReadAllText(feesPath)) : Data::Fees{ .Exchange = exchange, .Root = root, .ClearingFee = {}, .ExchangeMakerFee = {}, .ExchangeTakerFee = {} };
		if (fees.Exchange != exchange || fees.Root != root)
			throw std::runtime_error("ServerContext.GetFees: " + feesPath.string() + " names " + fees.Exchange.ToString() + " " + fees.Root.ToString() + ", must be " + key.first + " " + key.second + "; correct the file's Exchange and Root.");
		return _feesByExchangeAndRoot.emplace(key, fees).first->second;
	}

public:
	int32_t AllocateInstrument(int32_t instrumentHeaderId)
	{
		Socket::SharedArrayEntry<Provider::ServerHeader> serverHeaderEntry = ServerHeader();
		Provider::ServerHeader& serverHeader = serverHeaderEntry.GetRef();
		Data::InstrumentHeader& instrumentHeader = GetInstrumentHeader(instrumentHeaderId).GetRef();

		int32_t instrumentId = instrumentHeader.State.InstrumentId;
		if (instrumentId >= 0 && GetInstrumentHeaderIdByInstrumentId(instrumentId).GetReadonlyRef() == instrumentHeaderId)
		{
			return instrumentId;
		}

		if (serverHeader.InstrumentIdsCount >= serverHeader.InstrumentIdsCapacity)
			throw std::logic_error("ServerContext.AllocateInstrument: instrument " + std::to_string(serverHeader.InstrumentIdsCount) + ", must be below " + std::to_string(serverHeader.InstrumentIdsCapacity) + "; raise ServerHeader.InstrumentIdsCapacity and restart the server");
		// The server refuses an instrument it cannot price. Why before the lock: a throw past AcquireLock leaves the ServerHeader row odd for every reader
		ThrowIfExchangeRateIsNotValid(instrumentHeader.Definition.Currency, GetExchangeRate(instrumentHeader.Definition.Currency).GetReadonlyRef());
		ThrowIfNotPriceable(instrumentHeader);
		instrumentId = serverHeader.InstrumentIdsCount;
		int32_t productGroupId = AllocateProductGroupId(instrumentHeader);

		serverHeaderEntry.AcquireLock();

		_marketsByPrice[instrumentId].Write(Data::MarketByPrice64{});
		_clientIdsByInstrumentId[instrumentId].Write(Tools::Bitset64{});
		_instrumentHeaderIdByInstrumentId[instrumentId].Write(instrumentHeaderId);
		_serverPositionIdByInstrumentId[instrumentId].Write(-1);

		instrumentHeader.State.ProductGroupId = static_cast<int16_t>(productGroupId);   // Why it fits: ProductGroupsCapacity is 1,024
		instrumentHeader.State.InstrumentId = instrumentId;
		StoreCount(serverHeader.InstrumentIdsCount, instrumentId + 1);

		serverHeaderEntry.ReleaseLock();

		return instrumentId;
	}

private:
	// Returns the message-efficiency row of this instrument's product group, claiming the first empty row and loading the group's
	// file into it on the group's first instrument. Admin thread, at allocation only.
	int32_t AllocateProductGroupId(const Data::InstrumentHeader& instrumentHeader)
	{
		// Step 1: an instrument of a group already claimed shares its row
		Tools::String8 productGroupRoot = instrumentHeader.Definition.ProductGroupRoot;
		if (productGroupRoot.ToString().empty())
			throw std::runtime_error("ServerContext.AllocateProductGroupId: instrument header " + std::to_string(instrumentHeader.State.InstrumentHeaderId) + " (" + instrumentHeader.Definition.Root.ToString() + ") has no ProductGroupRoot, must have one; the feed or simulator that builds the header sets it");
		int32_t productGroupCount = _messageEfficiency.Capacity;
		int32_t productGroupId = 0;
		for (; productGroupId < productGroupCount && !_messageEfficiency[productGroupId].IsEmpty(); productGroupId++)
		{
			if (_messageEfficiency[productGroupId].GetReadonlyRef().ProductGroupRoot == productGroupRoot)
				return productGroupId;
		}
		if (productGroupId == productGroupCount)
			throw std::runtime_error("ServerContext.AllocateProductGroupId: " + productGroupRoot.ToString() + " needs a row, but all " + std::to_string(productGroupCount) + " are taken; raise ServerHeader.ProductGroupsCapacity and restart the server");

		// Step 2: the group's first instrument claims the next row and loads the group's last day from its file
		std::optional<std::string> messageEfficiencyLine = Tools::ReadLastLine(GetMessageEfficiencyFilePath(DirectoryPath, productGroupRoot.ToString()).string());
		Execution::MessageEfficiency messageEfficiency = messageEfficiencyLine ? Tools::Json::Deserialize<Execution::MessageEfficiency>(messageEfficiencyLine.value()) : Tools::Clock::Mode() == Tools::ClockMode::Simulation ? Execution::MessageEfficiency::GetMaxLimits(productGroupRoot) : Execution::MessageEfficiency::GetMinLimits(productGroupRoot);
		if (Tools::Clock::Mode() == Tools::ClockMode::Simulation)
			messageEfficiency.TradeDate = Tools::DateTime::MinValue();
		messageEfficiency.ProductGroupRoot = productGroupRoot;
		messageEfficiency.ProductGroupId = productGroupId;
		messageEfficiency.Reset(Tools::Session::CME().ConvertToLocal(Tools::Clock::Now()));
		_messageEfficiency.GetEntry(productGroupId).Write(messageEfficiency);
		return productGroupId;
	}

	// C#'s Volatile.Write of a count: after every row it counts is written.
	ALWAYS_INLINE static void StoreCount(int32_t& count, int32_t value) { std::atomic_ref<int32_t>(count).store(value, std::memory_order_release); }

	// A position row as its file last left it (an empty one without a file): what it holds and has made, not which position it was.
	static Execution::PositionHeader ReadPositionHeader(const std::string& directoryPath, const std::string& symbol)
	{
		std::optional<std::string> positionLine = Tools::ReadLastLine(GetPositionFilePath(directoryPath, symbol).string());
		return positionLine ? Tools::Json::Deserialize<Execution::PositionHeader>(positionLine.value()) : Execution::PositionHeader{};
	}

	// The next id of a pool, or the one the week's file names; throws when the pool is full.
	static int32_t GetNewPositionId(int32_t positionId, int32_t positionsCount, int32_t positionsCapacity, const std::string& poolName)
	{
		int32_t newPositionId = positionId >= 0 ? positionId : positionsCount;
		if (newPositionId >= std::min(positionsCapacity, Execution::OrderIdAllocator::MaxPositionsCapacity))
			throw std::logic_error("ServerContext.GetNewPositionId: " + poolName + " position " + std::to_string(newPositionId) + ", must be below " + std::to_string(positionsCapacity) + "; raise ServerHeader." + poolName + "PositionsCapacity and restart the server");
		return newPositionId;
	}

	// The positions of a spread's legs in one book, in its instrument's leg order; zeros for an outright. The server allocates them before
	// the spread's, so a missing one is a caller's mistake.
	std::array<int32_t, 6> GetLegPositionIds(int32_t strategyId, int32_t instrumentId)
	{
		std::array<int32_t, 6> legPositionIds{};
		const Data::InstrumentHeader& instrumentHeader = GetInstrumentHeaderByInstrumentId(instrumentId).GetReadonlyRef();
		if (instrumentHeader.Definition.InstrumentType != Data::InstrumentType::Spread)
			return legPositionIds;
		Data::LeggedHeader leggedHeader = instrumentHeader.AsLegged();
		size_t legIndex = 0;
		for (const Data::LegHeader& legHeader : leggedHeader.Legs())
		{
			int32_t legInstrumentId = Context::GetInstrumentId(legHeader.InstrumentHeaderId);
			int32_t legPositionId = GetPositionId(legInstrumentId);   // the server's own
			if (strategyId != Execution::OrderIdAllocator::ServerStrategyId)
				TryGetStrategyPositionId(strategyId, legInstrumentId, legPositionId);
			if (legPositionId < 0)
				throw std::logic_error("ServerContext.GetLegPositionIds: leg " + std::to_string(legIndex) + " (instrument " + std::to_string(legInstrumentId) + ") of spread " + std::to_string(instrumentId) + ", must have a position before the spread does; allocate a spread's legs first");
			legPositionIds.at(legIndex++) = legPositionId;
		}
		return legPositionIds;
	}

	// Moves one of the ServerHeader's row counts up, under its lock. Admin thread, the counts' only writer.
	void SetServerHeaderCount(int32_t& rowsCount, int32_t newRowsCount)
	{
		ServerHeader().AcquireLock();
		StoreCount(rowsCount, std::max(newRowsCount, rowsCount));
		ServerHeader().ReleaseLock();
	}

	// Hands out a position's block of order rows: the one the week's file names, or the next after every block handed out. Returns its
	// first row, 0 for a block of none. Admin thread.
	int32_t AllocateOrderRows(const Provider::AllocatePosition& allocatePosition)
	{
		int32_t orderRowCount = allocatePosition.OrderRowCount;
		if (orderRowCount == 0)
			return 0;
		Provider::ServerHeader& serverHeader = ServerHeader().GetRef();
		int32_t orderRowStart = allocatePosition.OrderRowStart >= 0 ? allocatePosition.OrderRowStart : serverHeader.AlgoOrderRowsCount;
		if (static_cast<uint32_t>(orderRowCount) > static_cast<uint32_t>(Execution::OrderIdAllocator::MaxOrdersPerPosition))
			throw std::out_of_range("ServerContext.AllocateOrderRows: " + std::to_string(orderRowCount) + " order rows, must be at most " + std::to_string(Execution::OrderIdAllocator::MaxOrdersPerPosition) + "; ask Client.GetPosition for a number in that range (Parameter 'allocatePosition')");
		if (orderRowStart > serverHeader.AlgoOrderRowsCapacity - orderRowCount)
			throw std::logic_error("ServerContext.AllocateOrderRows: order rows " + std::to_string(orderRowStart) + " to " + std::to_string(int64_t{ orderRowStart } + orderRowCount - 1) + ", must be below " + std::to_string(serverHeader.AlgoOrderRowsCapacity) + "; raise ServerHeader.AlgoOrderRowsCapacity and restart the server");
		SetServerHeaderCount(serverHeader.AlgoOrderRowsCount, orderRowStart + orderRowCount);
		return orderRowStart;
	}

	// A backtest has no operator to start its algos, and the RiskLayer refuses a stopped algo with AlgoIsStopped. Realtime is forced
	// Stopped rather than left to whatever a restored row said: a persisted Live would otherwise re-arm a strategy with nobody asking
	// for it. Enabling a strategy in production is a deliberate human act.
	static Execution::AlgoStatus AdmittedAlgoStatus() { return Tools::Clock::Mode() == Tools::ClockMode::Simulation ? Execution::AlgoStatus::Live : Execution::AlgoStatus::Stopped; }

public:
	// The server's own position in an instrument, made when the first strategy or server workspace takes one: the firm's risk limit and
	// the server's position row from its files, and its working-risk row. Once per instrument; an instrument that is only read has none.
	// Returns its ServerPositionId; serverPositionId asks for one (the week's file's), -1 for the next. Admin thread.
	int32_t AllocateServerPosition(int32_t instrumentId, int32_t serverPositionId = -1)
	{
		// Step 1: made already: the live row is fresher than its file
		int32_t existingPositionId = GetPositionId(instrumentId);
		if (existingPositionId >= 0)
			return existingPositionId;

		// Step 2: the row, from its file; which position it is, from here
		std::string symbol = GetInstrumentHeaderByInstrumentId(instrumentId).GetReadonlyRef().Symbology()->Symbol();
		Provider::ServerHeader& serverHeader = ServerHeader().GetRef();
		int32_t newPositionId = GetNewPositionId(serverPositionId, serverHeader.ServerPositionsCount, serverHeader.ServerPositionsCapacity, "Server");
		Execution::PositionHeader positionHeader = ReadPositionHeader(DirectoryPath.string(), symbol);
		positionHeader.StrategyPositionId = -1;
		positionHeader.ServerPositionId = newPositionId;
		positionHeader.InstrumentId = instrumentId;
		positionHeader.StrategyId = static_cast<uint8_t>(Execution::OrderIdAllocator::ServerStrategyId);
		// Why whatever the file says: the master switch is a kill switch, Live at every start until a server workspace stops it
		positionHeader.AlgoStatus = Execution::AlgoStatus::Live;
		positionHeader.OrderRowStart = 0;
		positionHeader.OrderRowCount = 0;
		positionHeader.LegPositionIds = GetLegPositionIds(Execution::OrderIdAllocator::ServerStrategyId, instrumentId);

		// Step 3: its rows, then the count and the instrument's entry, so whoever finds the position finds them written
		_serverRiskLimits[newPositionId].Write(Execution::RiskLimit::FromFile(GetRiskLimitsFilePath(DirectoryPath, symbol).string(), instrumentId));
		_serverRiskLimitRequests[newPositionId].Write(Provider::RiskLimitRequest());
		_serverWorkingRisks[newPositionId].Write(Execution::WorkingRisk{ .Position = positionHeader.Quantity });
		_serverPositionHeaders[newPositionId].Write(positionHeader);
		SetServerHeaderCount(serverHeader.ServerPositionsCount, newPositionId + 1);
		_serverPositionIdByInstrumentId[instrumentId].Write(newPositionId);
		return newPositionId;
	}

	// A strategy's position in an instrument it reads: its position row from its file, its working-risk and risk-limit rows and its block
	// of order rows. Once per strategy and instrument; asked again it returns the one there is. The block is the strategy's own first
	// ask's and then fixed for the week: a position the server loaded by itself (0 rows asked) has none until then. Returns its
	// StrategyPositionId. allocatePosition says whose, where and how many order rows, and, from the week's file, which ids. Admin thread.
	int32_t AllocateStrategyPosition(const Provider::AllocatePosition& allocatePosition)
	{
		// Step 1: made already: the live row is fresher than its file and may be mid-fill on the CoreGroup thread
		int32_t strategyId = allocatePosition.StrategyId;
		int32_t instrumentId = allocatePosition.InstrumentId;
		int32_t existingPositionId = -1;
		if (TryGetStrategyPositionId(strategyId, instrumentId, existingPositionId))
		{
			Execution::PositionHeader& existingPositionHeader = GetStrategyPositionHeader(existingPositionId).GetRef();
			if (existingPositionHeader.OrderRowCount == 0 && allocatePosition.OrderRowCount > 0)
			{
				// Why the start first: a reader that sees a count reads the rows it names
				StoreCount(existingPositionHeader.OrderRowStart, AllocateOrderRows(allocatePosition));
				std::atomic_ref<uint8_t>(existingPositionHeader.OrderRowCount).store(static_cast<uint8_t>(allocatePosition.OrderRowCount), std::memory_order_release);
			}
			return existingPositionId;
		}

		// Step 2: the server's own position in the instrument, which every fill of this one moves too
		int32_t serverPositionId = AllocateServerPosition(instrumentId, allocatePosition.ServerPositionId);

		// Step 3: the row, from its file; which position it is, from here
		std::string symbol = GetInstrumentHeaderByInstrumentId(instrumentId).GetReadonlyRef().Symbology()->Symbol();
		std::string clientName = GetClientName(strategyId);
		Provider::ServerHeader& serverHeader = ServerHeader().GetRef();
		int32_t newPositionId = GetNewPositionId(allocatePosition.StrategyPositionId, serverHeader.StrategyPositionsCount, serverHeader.StrategyPositionsCapacity, "Strategy");
		Execution::PositionHeader positionHeader = ReadPositionHeader(clientName, symbol);
		positionHeader.StrategyPositionId = newPositionId;
		positionHeader.ServerPositionId = serverPositionId;
		positionHeader.InstrumentId = instrumentId;
		positionHeader.StrategyId = static_cast<uint8_t>(strategyId);
		positionHeader.AlgoStatus = AdmittedAlgoStatus();
		positionHeader.OrderRowStart = AllocateOrderRows(allocatePosition);
		positionHeader.OrderRowCount = static_cast<uint8_t>(allocatePosition.OrderRowCount);
		positionHeader.LegPositionIds = GetLegPositionIds(strategyId, instrumentId);

		// Step 4: its rows, then the count, so whoever finds the position finds them written
		// Why the server seeds its exposure too: the row is then readable (a remote desk's Risk Limits) before the strategy first runs; the strategy reseeds it at its start
		_strategyWorkingRisks[newPositionId].Write(Execution::WorkingRisk{ .Position = positionHeader.Quantity });
		_strategyRiskLimits[newPositionId].Write(Execution::RiskLimit::FromFile(GetRiskLimitsFilePath(clientName, symbol).string(), instrumentId));
		_positionOrderTargets[newPositionId].Write(Execution::PositionOrderTarget());
		_positionOrderStates[newPositionId].Write(Execution::PositionOrderState());
		_algoStates[newPositionId].Write(Execution::AlgoState());
		_strategyPositionHeaders[newPositionId].Write(positionHeader);
		SetServerHeaderCount(serverHeader.StrategyPositionsCount, newPositionId + 1);
		return newPositionId;
	}

	// A strategy about to be admitted again starts as a new one does: on every position it holds, its algo's switch, behaviours and
	// position order start over; its quantity, price and profit stay. Called with no process behind the name and none of its orders
	// working, on the listen thread. Why under each row's lock: the CoreGroup thread may be booking a manual order's fill or a user's click.
	void ResetStrategyPositions(int32_t strategyId)
	{
		int32_t strategyPositionsCount = LoadCount(_serverHeader->StrategyPositionsCount);
		for (int32_t strategyPositionId = 0; strategyPositionId < strategyPositionsCount; strategyPositionId++)
		{
			Socket::SharedArrayEntry<Execution::PositionHeader>& positionHeaderEntry = GetStrategyPositionHeader(strategyPositionId);
			if (!positionHeaderEntry.GetReadonlyRef().IsAllocated() || positionHeaderEntry.GetReadonlyRef().StrategyId != strategyId)
				continue;
			positionHeaderEntry.AcquireLock();
			positionHeaderEntry.GetRef().AlgoStatus = AdmittedAlgoStatus();
			positionHeaderEntry.ReleaseLock();
			Socket::SharedArrayEntry<Execution::PositionOrderTarget>& positionOrderTargetEntry = GetPositionOrderTarget(strategyPositionId);
			positionOrderTargetEntry.AcquireLock();
			positionOrderTargetEntry.GetRef() = Execution::PositionOrderTarget();
			positionOrderTargetEntry.ReleaseLock();
			// Why RecoveryWrite: the strategy wrote these two and may have died mid-write
			GetPositionOrderState(strategyPositionId).RecoveryWrite(Execution::PositionOrderState());
			GetAlgoState(strategyPositionId).RecoveryWrite(Execution::AlgoState());
		}
	}

	// The client reads the instrument: it joins the instrument's clients. No position: that is asked for apart.
	void AllocateInstrument(int32_t clientId, int32_t instrumentId)
	{
		ThrowIfInstrumentIdOutOfRange(instrumentId);
		Socket::SharedArrayEntry<Tools::Bitset64>& clientIdsEntry = _clientIdsByInstrumentId[instrumentId];
		clientIdsEntry.AcquireLock();
		clientIdsEntry.GetRef().Set(clientId);
		clientIdsEntry.ReleaseLock();
	}

	void Dispose() override
	{
		// Why: a test that starts another server in this process takes the leg lookup over, never keeping a pointer into unmapped memory
		if (_isLegHeaderOwner)
		{
			Data::LeggedHeader::GetLegHeader = nullptr;
			_isLegHeaderOwner = false;
		}
		Context::Dispose();
	}
};

class ClientContext : public Context
{
public:
	std::string ClientName;
	const int32_t ClientId;

	// As C#, in its order: the name checks, then the id lookup
	ClientContext(const std::filesystem::path& clientName, const std::filesystem::path& serverName, Tools::Access access) 
        : Context("ClientContext", serverName.string(), clientName, Tools::Access::Read, access),
          ClientName((ThrowIfInvalidNames(clientName, serverName), clientName.string())),
          ClientId(GetClientIdFromMap(ClientName))
	{
		_ownClientId = ClientId;
		_positionHeaders = &_strategyPositionHeaders;
		_riskLimits = &_strategyRiskLimits;
		_workingRisks = &_strategyWorkingRisks;
		_clientBooks.resize(_instruments.size());
		_positionIdByInstrumentId.assign(_instruments.size(), -1);
	}

	// A client's own book for an instrument, this client context's (C#: Instrument.MarketByPrice, one per process; P55, A15); GetMarketByPrice64 is the server's
	Socket::SharedArrayEntry<Data::MarketByPrice64>& GetClientMarketByPrice64(int32_t instrumentId)
	{
		GetInstrument(instrumentId);   // Why: the book is made with its Instrument
		return _clientBooks[static_cast<size_t>(instrumentId)]->Entry;
	}

private:
	static void ThrowIfInvalidNames(const std::filesystem::path& clientName, const std::filesystem::path& serverName)
	{
		if (clientName.string().find(serverName.string()) != std::string::npos)
			ServerContext::ThrowIfInvalidServerName(clientName);
		else
			ThrowIfInvalidClientName(clientName);

		// As C#'s string.IsNullOrWhiteSpace
		if (clientName.string().find_first_not_of(" \t\n\v\f\r") == std::string::npos)
			throw std::invalid_argument("Provider.ClientContext.ClientContext(), Client name must be non-empty. (Parameter 'clientName')");
	}

public:

	static inline void ThrowIfInvalidClientName(const std::filesystem::path& clientName)
	{
		std::filesystem::path validDirectoryPath = GetDirectoryPath("");
		if (!clientName.string().starts_with(validDirectoryPath.string()))
			throw std::invalid_argument("ClientContext.ThrowIfInvalidClientName(" + clientName.string() + "), clientName is invalid, must start with: " + validDirectoryPath.string());
	}

	static inline std::filesystem::path DirectoriesPath()
	{
		return DirectoriesRoot / "Strategies" / (Tools::Clock::Mode() == Tools::ClockMode::Simulation ? "Simulation" : "Realtime");
	}

	static inline std::filesystem::path GetDirectoryPath(const std::string& clientName)
	{
		return GetStrategyDirectoryPath(clientName);
	}

private:
	int32_t GetClientIdFromMap(const std::string& clientName)
	{
		int32_t clientId = -1;
		if (TryGetClientId(Tools::String256(clientName), clientId))
			return clientId;
		throw std::runtime_error(GetFullTypeName(typeid(*this)) + ".GetClientIdFromMap(" + clientName + "), Client not connected to server '" + ServerName.string() + "'.");
	}

public:

	// --- Local Implementations ---
	int32_t GetPositionId(int32_t instrumentId) override
	{
		if (static_cast<uint32_t>(instrumentId) >= _positionIdByInstrumentId.size()) [[unlikely]]
			throw std::out_of_range("Index was outside the bounds of the array.");
		int32_t positionId = _positionIdByInstrumentId[static_cast<size_t>(instrumentId)];
		return positionId >= 0 ? positionId : ReadPositionId(instrumentId);
	}

private:
	std::vector<int32_t> _positionIdByInstrumentId;   // this strategy's position in each instrument as far as the rows have been read; -1 none seen
	int32_t _readStrategyPositionsCount = 0;          // the rows below it are all allocated and read into the table

	// Reads the strategy position rows handed out since the last call into the table: a position is never taken back, so a row is read
	// once. C#'s may race with itself (several threads share a context); a C++ client's context is its strategy thread's alone.
	NEVER_INLINE int32_t ReadPositionId(int32_t instrumentId)
	{
		int32_t strategyPositionsCount = LoadCount(_serverHeader->StrategyPositionsCount);
		bool isEveryRowAllocated = true;
		for (int32_t strategyPositionId = _readStrategyPositionsCount; strategyPositionId < strategyPositionsCount; strategyPositionId++)
		{
			const Execution::PositionHeader& positionHeader = GetStrategyPositionHeader(strategyPositionId).GetReadonlyRef();
			if (positionHeader.IsAllocated() && positionHeader.StrategyId == ClientId)
				_positionIdByInstrumentId.at(static_cast<size_t>(positionHeader.InstrumentId)) = strategyPositionId;
			// Why: on a remote desk the count arrives before the rows, so an unwritten one is read again next time
			isEveryRowAllocated &= positionHeader.IsAllocated();
			if (isEveryRowAllocated)
				_readStrategyPositionsCount = strategyPositionId + 1;
		}
		return _positionIdByInstrumentId[static_cast<size_t>(instrumentId)];
	}

public:
    bool TryGetInstrumentId(int32_t instrumentHeaderId, int32_t& instrumentId) override
	{
		instrumentId = GetInstrumentId(instrumentHeaderId);
		if (HasInstrument(instrumentId))
			return true;
		instrumentId = -1;
		return false;
	}

	void Dispose() override
	{
		_strategyPositionHeaders.Dispose();
		Context::Dispose();
	}
};

class ContextManager
{
private:
    static inline std::mutex s_lock;
    static inline std::unordered_map<std::string, std::unique_ptr<ClientContext>> s_clientContexts;

public:
    static inline std::filesystem::path ServerName;
    static inline std::unique_ptr<Provider::ServerContext> ServerContext;
    static inline bool IsInitialized = false;

    static void Initialize(const std::filesystem::path& serverName)
    {
        std::cout << "ContextManager::Initialize(" << serverName.string() << ")" << std::endl;

        std::lock_guard<std::mutex> lock(s_lock);
        if (!IsInitialized)
        {
            ServerName = serverName;
            ServerContext = std::make_unique<Provider::ServerContext>(serverName, Tools::Access::Read);
            IsInitialized = true;
        }
    }

    static ClientContext& GetClientContext(const std::filesystem::path& clientName)
    {
        std::lock_guard<std::mutex> lock(s_lock);
        auto it = s_clientContexts.find(clientName.string());
        if (it == s_clientContexts.end())
        {
            auto context = std::make_unique<ClientContext>(clientName, ServerName, Tools::Access::Read);
            ClientContext& ref = *context;
            s_clientContexts[clientName.string()] = std::move(context);
            return ref;
        }
        return *it->second;
    }

    static void Dispose()
    {
        std::lock_guard<std::mutex> lock(s_lock);
        if (IsInitialized)
        {
            s_clientContexts.clear();
            ServerContext.reset();
            IsInitialized = false;
        }
    }
};

// --- Inline definitions that need complete Context class definition ---

inline Position::Position(Data::Instrument& instrument, Context& context, Execution::OrderId positionOrderId, int32_t ownClientId)
	: _context(context), _headerEntry(context.GetPositionHeader(positionOrderId)),
	  _algoStateEntry(ownClientId >= 0 ? context.GetAlgoState(positionOrderId.PositionId()) : Socket::SharedArrayEntry<Execution::AlgoState>(nullptr, Tools::Access::Read)),
	  _positionOrderId(ownClientId >= 0 ? positionOrderId.ClientId(ownClientId) : positionOrderId), Instrument(instrument)
{
	std::memset(static_cast<void*>(&_lastPositionHeader), 0, sizeof(_lastPositionHeader));   // C#'s default skips the field initialisers
}

inline bool Position::SetBehaviour(Execution::AlgoBehaviour algoBehaviour, Execution::AlgoBehaviourReason algoBehaviourReason, bool isActive)
{
	// Step 1: nothing to do when the reason already reads so
	Tools::Bitset32& reasons = _algoState.ReasonsByBehaviour[static_cast<size_t>(algoBehaviour)];
	if (reasons[static_cast<int32_t>(algoBehaviourReason)] == isActive)
		return isActive;

	// Step 2: record the change and publish it for the AlgoWidget
	if (isActive)
		reasons.Set(static_cast<int32_t>(algoBehaviourReason));
	else
		reasons.Clear(static_cast<int32_t>(algoBehaviourReason));
	_algoState.Timestamp = Tools::Clock::Now();
	_algoStateEntry.Write(_algoState);
	return isActive;
}

inline bool Position::CanAlgoTrade() const
{
	return _positionOrderId.IsServerPosition() ? AlgoStatus() != Execution::AlgoStatus::Stopped : _context.CanAlgoTrade(PositionId());
}

inline Profit Position::GetProfit()
{
	if (_headerEntry.IsEmpty())
		return Profit(Tools::Clock::Now(), Tools::NaN, Tools::NaN, 0.0, 0, Tools::NaN, Tools::NaN);

	Execution::PositionHeader positionHeader = _headerEntry.Read();
	Data::Quote quote{};

	// No quote (the instrument is not Open, or a side is empty) marks at NaN, which GetProfit turns into 0 for a flat row: nothing to revalue.
	double midPrice = _context.TryGetQuote(Instrument.InstrumentId, quote) ? quote.MidPrice() : Tools::NaN;
	double floating = Instrument.GetProfit(positionHeader.AvgPrice, midPrice, positionHeader.Quantity);
	return Profit(Tools::Clock::Now(), floating + positionHeader.RealizedProfit, floating, positionHeader.RealizedProfit, positionHeader.Quantity, positionHeader.AvgPrice, midPrice);
}

inline bool Position::TryGetQuote(Data::Quote& quote)
{
	Tools::Latency latency(Tools::CallId::PositionTryGetQuote);

	// Step 1: no quote while the instrument is not open, and none held across a close
	const Data::MarketByPrice64& marketByPrice = Instrument.MarketByPrice();
	if (Instrument.Header().State.TradingStatus != Data::TradingStatus::Open)
	{
		_isReconciledQuoteValid = false;
		quote = Data::Quote{};
		return false;
	}

	// Step 2: our resting levels per side, while the book shows every order's latest state
	bool isBookCaughtUp = true;
	Tools::Bitset64 isOrderActive = _algoState.IsOrderActive;
	std::array<Data::Level, 64> userBids;
	std::array<Data::Level, 64> userAsks;
	size_t userBidsCount = 0;
	size_t userAsksCount = 0;
	while (isBookCaughtUp && !isOrderActive.IsEmpty())
	{
		int32_t localArrayIndex = 0;
		isOrderActive.TryPopLowest(localArrayIndex);
		Data::Side side = Data::Side::Buy;
		Data::Level level{};
		isBookCaughtUp = TryGetActiveLevel(localArrayIndex, marketByPrice.ExchangeTimestamp, side, level);
		if (level.Quantity == 0)
			continue;
		if (side == Data::Side::Buy)
			userBids[userBidsCount++] = level;
		else
			userAsks[userAsksCount++] = level;
	}

	// Step 3: a caught-up book gives a fresh quote; otherwise hold the last one
	if (isBookCaughtUp)
	{
		Data::Level bestBid{};
		Data::Level bestAsk{};
		bool hasBestBid = marketByPrice.Bids.TryGetBestLevelExcluding(std::span<const Data::Level>(userBids.data(), userBidsCount), bestBid);
		bool hasBestAsk = marketByPrice.Asks.TryGetBestLevelExcluding(std::span<const Data::Level>(userAsks.data(), userAsksCount), bestAsk);
		_isReconciledQuoteValid = hasBestBid && hasBestAsk;
		_reconciledQuote = _isReconciledQuoteValid ? Data::Quote(bestBid, bestAsk, Instrument.TickSize()) : Data::Quote{};
	}
	quote = _reconciledQuote;
	return _isReconciledQuoteValid;
}

inline bool Position::TryGetActiveLevel(int32_t localArrayIndex, Tools::Timestamp bookExchangeTimestamp, Data::Side& side, Data::Level& level)
{
	// Step 1: an IOC never rests
	Execution::OrderId orderId = GetOrderId(localArrayIndex);
	const Execution::OrderTarget& target = _context.GetOrderTarget(orderId).GetReadonlyRef();
	side = target.OrderProfile.Side();
	level = Data::Level{};
	if (target.TimeInForce == Execution::TimeInForce::ImmediateOrCancel)
		return true;

	// Step 2: read the state under its seqlock and compare its exchange time with the book's
	Socket::SharedArrayEntry<Execution::OrderState>& stateEntry = _context.GetOrderState(orderId);
	const Execution::OrderState& state = stateEntry.GetReadonlyRef();
	while (true)
	{
		uint64_t seq0 = stateEntry.GetSeq();
		if (Socket::Protocol::IsWriteInProgress(seq0))
		{
			_mm_pause();
			continue;
		}
		bool isStateInBook = target.IsConfirmedBy(state) && state.OrderHeader.ExchangeTimestamp <= bookExchangeTimestamp;
		bool isDone = state.OrderStateStatus == Execution::OrderStateStatus::Done;
		level = isDone ? Data::Level{} : Data::Level{ .Ticks = state.OrderProfile.Ticks, .Quantity = std::abs(state.WorkingQuantity()) };
		if (seq0 == stateEntry.GetSeq())
			return isStateInBook;
	}
}

}
//END_FILE HFT/Provider/Context.hpp