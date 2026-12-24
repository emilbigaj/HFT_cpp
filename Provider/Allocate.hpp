#pragma once

#include <cstdint>
#include <limits>
#include "../Tools/Json.hpp"
#include "../Tools/String.hpp"
#include "Bitset.hpp"
#include "Tools.hpp"
#include "Order.hpp"
#include "Timestamp.hpp"

namespace Provider
{
	enum class AllocateType : uint8_t
	{
		Client = 100,
		Instrument = 101,
		Position = 102,
	};

	enum class ControlType : uint8_t
	{
		AlgoStatus = 200,
		RiskLimit = 201,
		TransferPosition = 202,
		RiskLimitRequest = 203,
	};
}

// ControlType's values (200, 201) sit outside magic_enum's default [-128, 128) reflection range;
// without this the glaze enum meta sees an empty enumerator list and serialization fails to compile.
template <>
struct magic_enum::customize::enum_range<Provider::ControlType>
{
	static constexpr int min = 0;
	static constexpr int max = 255;
};

namespace Provider
{
	
#pragma pack(push, 1)
	struct AllocateClient final
	{
		Data::Header<AllocateType> Header = Data::Header<AllocateType>(AllocateType::Client);
		int32_t ClientId = 0;
		Tools::String256 ClientName;

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = AllocateClient;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"ClientId", &T::ClientId,
				"ClientName", &T::ClientName
			);
		};
	};
	static_assert(Tools::PlainOldData<AllocateClient>);



	struct AllocateInstrument final
	{
		Data::Header<AllocateType> Header = Data::Header<AllocateType>(AllocateType::Instrument);
		int32_t ClientId = -1;
		int32_t InstrumentHeaderId = -1;
		int32_t InstrumentId = -1;
		int32_t ExchangeInstrumentId = -1;
		Tools::String64 Symbol;

		// The reply to this request when the server refuses it: InstrumentId -1, on which the client throws.
		AllocateInstrument NewRefused() const { AllocateInstrument refused = *this; refused.InstrumentId = -1; return refused; }

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = AllocateInstrument;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"ClientId", &T::ClientId,
				"InstrumentHeaderId", &T::InstrumentHeaderId,
				"InstrumentId", &T::InstrumentId,
				"ExchangeInstrumentId", &T::ExchangeInstrumentId,
				"Symbol", &T::Symbol
			);
		};
	};
	static_assert(Tools::PlainOldData<AllocateInstrument>);

	// A client's request to trade a position in an instrument it already reads, and the server's reply with the position's ids: an algo
	// asks for its own strategy's, which the server makes the first time; a GUI for its principal's, or for any strategy's whose order
	// it cancels. Either way the server then reads the client's orders on the instrument's CoreGroup. Sent on the admin channel and
	// echoed back. The reply also tells Logging which symbol and strategy the position ids stand for, and the server keeps one line of
	// it per position in the week's file (see Spec.md "Two pools of positions"). A remote desk's GUI sends it to the Local Mirror with
	// the header id alone, as it sends AllocateInstrument.
	struct AllocatePosition final
	{
		Data::Header<AllocateType> Header = Data::Header<AllocateType>(AllocateType::Position);
		int32_t ClientId = -1;             // who asks
		int32_t StrategyId = -1;           // whose position: that strategy's client id, or 0 for the server's own
		int32_t InstrumentHeaderId = -1;
		int32_t InstrumentId = -1;
		int32_t OrderRowCount = Execution::OrderIdAllocator::DefaultOrdersPerPosition;   // the working orders it may have at once, 1 to 64, 0 for none yet; the reply says how many it has
		int32_t OrderRowStart = -1;        // the server's from here on
		int32_t StrategyPositionId = -1;   // -1 for the server's own position
		int32_t ServerPositionId = -1;
		int32_t ExchangeInstrumentId = -1;
		Tools::String64 Symbol;
		Tools::String256 StrategyName;     // the strategy's name, its directory's last part; the server's for its own positions

		// The reply to this request when the server refuses it: InstrumentId -1, on which the client throws.
		AllocatePosition NewRefused() const { AllocatePosition refused = *this; refused.InstrumentId = -1; return refused; }

		// A template order id of this position: no sender yet.
		Execution::OrderId NewOrderId() const { return Execution::OrderId().PositionId(StrategyPositionId < 0 ? ServerPositionId : StrategyPositionId).IsServerPosition(StrategyPositionId < 0); }

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = AllocatePosition;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"ClientId", &T::ClientId,
				"StrategyId", &T::StrategyId,
				"InstrumentHeaderId", &T::InstrumentHeaderId,
				"InstrumentId", &T::InstrumentId,
				"OrderRowCount", &T::OrderRowCount,
				"OrderRowStart", &T::OrderRowStart,
				"StrategyPositionId", &T::StrategyPositionId,
				"ServerPositionId", &T::ServerPositionId,
				"ExchangeInstrumentId", &T::ExchangeInstrumentId,
				"Symbol", &T::Symbol,
				"StrategyName", &T::StrategyName
			);
		};
	};
	static_assert(Tools::PlainOldData<AllocatePosition>);

	struct ControlAlgoStatus final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::AlgoStatus);
		Execution::OrderId OrderId;   // a template: the GUI that sent it and the position whose switch it turns; the server's position is the master switch
		Execution::AlgoStatus AlgoStatus = Execution::AlgoStatus::Stopped;

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = ControlAlgoStatus;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderId", &T::OrderId,
				"AlgoStatus", &T::AlgoStatus
			);
		};
	};
	static_assert(Tools::PlainOldData<ControlAlgoStatus>);
	static_assert(sizeof(ControlAlgoStatus) == 13 && offsetof(ControlAlgoStatus, OrderId) == 4 && offsetof(ControlAlgoStatus, AlgoStatus) == 12);

	// Operator request to change a risk limit: the firm's (a server position's) or a strategy's. Sent on the instrument's CoreGroup
	// EXECUTION channel (not admin), so the CoreGroup thread - every RiskLimit row's sole writer - applies it. The server owns
	// every limit row and a client never sends one; the request carries only the config fields.
	struct ControlRiskLimit final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::RiskLimit);
		Execution::OrderId OrderId;   // a template: the GUI that sent it and the position whose limit it edits; a server position's is the firm's
		int32_t MaxOrderQuantity = 0;
		int32_t MaxPositionQuantity = 0;
		int32_t MaxFillsPerSession = 0;

		// A limit row's limits for this position, from this sender.
		static ControlRiskLimit FromRiskLimit(const Execution::RiskLimit& riskLimit, Execution::OrderId orderId)
		{
			ControlRiskLimit controlRiskLimit;
			controlRiskLimit.OrderId = orderId;
			controlRiskLimit.MaxOrderQuantity = riskLimit.MaxOrderQuantity;
			controlRiskLimit.MaxPositionQuantity = riskLimit.MaxPositionQuantity;
			controlRiskLimit.MaxFillsPerSession = riskLimit.MaxFillsPerSession;
			return controlRiskLimit;
		}

		// These limits as an unstamped limit row for the position's instrument.
		Execution::RiskLimit NewRiskLimit(int32_t instrumentId) const
		{
			Execution::RiskLimit riskLimit(instrumentId);
			riskLimit.MaxOrderQuantity = MaxOrderQuantity;
			riskLimit.MaxPositionQuantity = MaxPositionQuantity;
			riskLimit.MaxFillsPerSession = MaxFillsPerSession;
			return riskLimit;
		}

		// The same limits on the same row as a request, left waiting for an answer instead of applied.
		struct RiskLimitRequest NewRiskLimitRequest(int32_t instrumentId) const;   // defined below RiskLimitRequest

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = ControlRiskLimit;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderId", &T::OrderId,
				"MaxOrderQuantity", &T::MaxOrderQuantity,
				"MaxPositionQuantity", &T::MaxPositionQuantity,
				"MaxFillsPerSession", &T::MaxFillsPerSession
			);
		};
	};
	static_assert(Tools::PlainOldData<ControlRiskLimit>);

	// Where a risk-limit request stands: asked for, then answered once (see Spec.md "Risk limit requests").
	enum class RiskLimitRequestState : uint8_t
	{
		None = 0,        // an empty row: nothing waiting
		Requested = 1,
		Approved = 2,
		Denied = 3,
	};

	// GUI -> server: asks for new limits on a server position, the firm's (Requested), or answers the waiting ask with a copy of it
	// (Approved, Denied). Sent on the instrument's CoreGroup EXECUTION channel, like ControlRiskLimit. The server keeps one waiting ask
	// per server position in <server>/ServerRiskLimitRequests, a new ask replacing it, and applies an answer only to the ask it copies (see Spec.md).
	struct RiskLimitRequest final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::RiskLimitRequest);
		Execution::OrderId OrderId;   // a template: the GUI that sent it and the server position whose limit it asks for
		RiskLimitRequestState State = RiskLimitRequestState::None;
		Execution::RiskLimit RiskLimit = Execution::RiskLimit(-1);   // the limits asked for: 0s and Timestamp MinValue until the server stamps it on arrival; an answer echoes that stamp

		// This GUI's answer to the request: a copy of it in the given state.
		RiskLimitRequest NewAnswer(RiskLimitRequestState state, Execution::OrderId orderId) const
		{
			RiskLimitRequest answer = *this;
			answer.State = state;
			answer.OrderId = orderId;
			return answer;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = RiskLimitRequest;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"OrderId", &T::OrderId,
				"State", &T::State,
				"RiskLimit", &T::RiskLimit
			);
		};
	};
	static_assert(Tools::PlainOldData<RiskLimitRequest>);

	inline RiskLimitRequest ControlRiskLimit::NewRiskLimitRequest(int32_t instrumentId) const
	{
		RiskLimitRequest riskLimitRequest;
		riskLimitRequest.OrderId = OrderId;
		riskLimitRequest.State = RiskLimitRequestState::Requested;
		riskLimitRequest.RiskLimit = NewRiskLimit(instrumentId);
		return riskLimitRequest;
	}
	static_assert(sizeof(Execution::RiskLimit) == 28);
	static_assert(sizeof(RiskLimitRequest) == 41 && offsetof(RiskLimitRequest, OrderId) == 4
		&& offsetof(RiskLimitRequest, State) == 12 && offsetof(RiskLimitRequest, RiskLimit) == 13);

	// Server workspace -> server request: moves Quantity of the from book's position into the to book at Price, as two Transfer fills;
	// the firm's row does not move, so a transfer from or to the ServerStrategy, whose book is what the firm holds beyond its strategies,
	// is one fill, in the other book (see Spec.md "Position transfer").
	struct ControlTransferPosition final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::TransferPosition);
		Execution::OrderId FromOrderId; // templates, one per book: the requesting GUI's client id and the book's position, the server's for the
		Execution::OrderId ToOrderId;   // ServerStrategy. Each Transfer fill carries its book's; IsManual, so it never counts as an algo's
		int32_t Quantity = 0;           // the part of the from book's position that moves, signed as that position
		double Price = Tools::NaN;      // C#'s double.NaN bits (0xFFF8...)

		// The Transfer fill that books quantity to this position at the transfer's price; both fills of a transfer share its FillId.
		Execution::Fill NewTransferFill(Execution::OrderId orderId, int32_t quantity, Tools::Timestamp timestamp) const
		{
			Execution::Fill fill;
			fill.OrderHeader.OrderId = orderId;
			fill.OrderHeader.ExchangeTimestamp = timestamp;
			fill.OrderHeader.NicTimestamp = timestamp;
			fill.FillId = static_cast<uint64_t>(timestamp.NanosSinceEpoch);
			fill.Price = Price;
			fill.Quantity = quantity;
			fill.FillType = Data::FillType::Transfer;
			return fill;
		}

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = ControlTransferPosition;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"FromOrderId", &T::FromOrderId,
				"ToOrderId", &T::ToOrderId,
				"Quantity", &T::Quantity,
				"Price", &T::Price
			);
		};
	};
	static_assert(Tools::PlainOldData<ControlTransferPosition>);
	static_assert(sizeof(ControlTransferPosition) == 32 && offsetof(ControlTransferPosition, FromOrderId) == 4 && offsetof(ControlTransferPosition, ToOrderId) == 12
		&& offsetof(ControlTransferPosition, Quantity) == 20 && offsetof(ControlTransferPosition, Price) == 24);
	static_assert(sizeof(ControlRiskLimit) == 24 && offsetof(ControlRiskLimit, OrderId) == 4 && offsetof(ControlRiskLimit, MaxOrderQuantity) == 12
		&& offsetof(ControlRiskLimit, MaxPositionQuantity) == 16 && offsetof(ControlRiskLimit, MaxFillsPerSession) == 20);

	// One row per CoreGroup in the server-written CoreGroups shared array (index == CoreGroupId):
	// the group's name and the cores its threads pin to. Loaded from <server>/CoreGroups/
	// <name>.coregroup - one static whole-file JSON each, NOT the appended-line form of .risklimit:
	// neither a CoreGroup nor a rate limit is amended at runtime.
	struct CoreGroup final
	{
		Tools::String16 CoreGroupName;    //  0, 16
		int32_t CoreGroupId = -1;         // 16, 4
		int32_t ServerCoreId = -1;        // 20, 4
		int32_t MarketDataCoreId = -1;    // 24, 4
		int32_t StrategyCoreId = -1;      // 28, 4
		int32_t ReservedCoreId = -1;      // 32, 4   could be a second server, strategy or market data core - depends on circumstances.

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = CoreGroup;
			static constexpr auto value = glz::object(
				"CoreGroupName", &T::CoreGroupName,
				"CoreGroupId", &T::CoreGroupId,
				"ServerCoreId", &T::ServerCoreId,
				"MarketDataCoreId", &T::MarketDataCoreId,
				"StrategyCoreId", &T::StrategyCoreId,
				"ReservedCoreId", &T::ReservedCoreId
			);
		};
	};
	static_assert(Tools::PlainOldData<CoreGroup>);
	static_assert(sizeof(CoreGroup) == 36, "CoreGroup must be 36 bytes");
	static_assert(offsetof(CoreGroup, CoreGroupId) == 16);
	static_assert(offsetof(CoreGroup, ReservedCoreId) == 32);

	// The live calendar's process, posted by CalendarPublisher in the letterbox <server>/CalendarHeader; a server that requires a
	// calendar refuses to start unless it names a live process (see Spec.md "Production calendar processes"). WIRE: 4 bytes, mirrored by the C++ server.
	struct CalendarHeader final
	{
		int32_t CalendarProcessId = 0;   // @0: CalendarPublisher's process id; 0 none
	};
	static_assert(Tools::PlainOldData<CalendarHeader> && sizeof(CalendarHeader) == 4);

	struct ServerHeader final
	{
		static constexpr int32_t s_defaultInstrumentIdsCapacity = 16'384;

		Tools::String256 ServerName;                 // @0: a full folder path

		// Each table's capacity, fixed while the server runs, and how many rows are in use: ids are handed out in order, so 0 to count - 1
		int32_t InstrumentsCapacity = 16'384;        // @256: the instruments it knows (InstrumentHeaders)
		int32_t InstrumentsCount = 0;                // @260
		int32_t InstrumentIdsCapacity = s_defaultInstrumentIdsCapacity;   // @264: the instruments in use: a client reads their data
		int32_t InstrumentIdsCount = 0;              // @268
		int32_t StrategyPositionsCapacity = 8'192;   // @272: over all strategies
		int32_t StrategyPositionsCount = 0;          // @276
		int32_t ServerPositionsCapacity = 8'192;     // @280: the server's own positions, one per instrument some strategy or server workspace trades
		int32_t ServerPositionsCount = 0;            // @284
		int32_t AlgoOrderRowsCapacity = 65'536;      // @288: the strategy positions' order blocks, 8 to 64 rows each
		int32_t AlgoOrderRowsCount = 0;              // @292
		int32_t ProductGroupsCapacity = 1'024;       // @296: message-efficiency rows

		Tools::Bitset64 ClientIds = Tools::Bitset64();      // @300
		// @308: which CoreGroups (trading segments) exist => who reads which channel. Channel index == CoreGroupId: bit 0 = admin, bits 1..7 = execution.
		Tools::Bitset64 CoreGroupIds = Tools::Bitset64();

		// Client sockets outlive their client process: a dropped client goes Detached instead of
		// being disposed, so the server keeps writing into its ring and the audit tap keeps reading.
		bool Persistance = true;                     // @316

		// The publishing server's process id, stamped by ServerContext::Connect; a new value means the server restarted.
		int32_t ServerProcessId = 0;                 // @317

		struct glaze
		{
			using T = ServerHeader;
			static constexpr auto value = glz::object(
				"ServerName", &T::ServerName,
				"InstrumentsCapacity", &T::InstrumentsCapacity,
				"InstrumentsCount", &T::InstrumentsCount,
				"InstrumentIdsCapacity", &T::InstrumentIdsCapacity,
				"InstrumentIdsCount", &T::InstrumentIdsCount,
				"StrategyPositionsCapacity", &T::StrategyPositionsCapacity,
				"StrategyPositionsCount", &T::StrategyPositionsCount,
				"ServerPositionsCapacity", &T::ServerPositionsCapacity,
				"ServerPositionsCount", &T::ServerPositionsCount,
				"AlgoOrderRowsCapacity", &T::AlgoOrderRowsCapacity,
				"AlgoOrderRowsCount", &T::AlgoOrderRowsCount,
				"ProductGroupsCapacity", &T::ProductGroupsCapacity,
				"ClientIds", &T::ClientIds,
				"CoreGroupIds", &T::CoreGroupIds,
				"Persistance", &T::Persistance,
				"ServerProcessId", &T::ServerProcessId
			);
		};
	};
	static_assert(Tools::PlainOldData<ServerHeader>);
	// The wire contract with C#, which asserts the same size at type-init.
	static_assert(sizeof(ServerHeader) == 321 && offsetof(ServerHeader, InstrumentsCapacity) == 256 && offsetof(ServerHeader, InstrumentsCount) == 260
		&& offsetof(ServerHeader, InstrumentIdsCapacity) == 264 && offsetof(ServerHeader, InstrumentIdsCount) == 268
		&& offsetof(ServerHeader, StrategyPositionsCapacity) == 272 && offsetof(ServerHeader, StrategyPositionsCount) == 276
		&& offsetof(ServerHeader, ServerPositionsCapacity) == 280 && offsetof(ServerHeader, ServerPositionsCount) == 284
		&& offsetof(ServerHeader, AlgoOrderRowsCapacity) == 288 && offsetof(ServerHeader, AlgoOrderRowsCount) == 292
		&& offsetof(ServerHeader, ProductGroupsCapacity) == 296 && offsetof(ServerHeader, ClientIds) == 300 && offsetof(ServerHeader, CoreGroupIds) == 308
		&& offsetof(ServerHeader, Persistance) == 316 && offsetof(ServerHeader, ServerProcessId) == 317);

	static_assert(offsetof(AllocateInstrument, ClientId) == 4
		&& offsetof(AllocateInstrument, InstrumentHeaderId) == 8
		&& offsetof(AllocateInstrument, InstrumentId) == 12
		&& offsetof(AllocateInstrument, ExchangeInstrumentId) == 16
		&& offsetof(AllocateInstrument, Symbol) == 20);
	static_assert(sizeof(Data::Header<AllocateType>) == 4);
	static_assert(sizeof(AllocatePosition) == 360 && offsetof(AllocatePosition, ClientId) == 4 && offsetof(AllocatePosition, StrategyId) == 8
		&& offsetof(AllocatePosition, InstrumentHeaderId) == 12 && offsetof(AllocatePosition, InstrumentId) == 16
		&& offsetof(AllocatePosition, OrderRowCount) == 20 && offsetof(AllocatePosition, OrderRowStart) == 24
		&& offsetof(AllocatePosition, StrategyPositionId) == 28 && offsetof(AllocatePosition, ServerPositionId) == 32
		&& offsetof(AllocatePosition, ExchangeInstrumentId) == 36 && offsetof(AllocatePosition, Symbol) == 40 && offsetof(AllocatePosition, StrategyName) == 104);

#pragma pack(pop)
}