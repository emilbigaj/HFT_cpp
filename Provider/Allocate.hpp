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

	// A client's request for a position in an instrument it already reads: the server makes its position, risk-limit and
	// working-risk rows and reads its orders on the instrument's CoreGroup. Sent on the admin channel and echoed back. A remote
	// desk's GUI sends it to the Local Mirror with the header id alone, as it sends AllocateInstrument.
	struct AllocatePosition final
	{
		Data::Header<AllocateType> Header = Data::Header<AllocateType>(AllocateType::Position);
		int32_t ClientId = -1;
		int32_t InstrumentHeaderId = -1;
		int32_t InstrumentId = -1;

		// The reply to this request when the server refuses it: InstrumentId -1, on which the client throws.
		AllocatePosition NewRefused() const { AllocatePosition refused = *this; refused.InstrumentId = -1; return refused; }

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
				"InstrumentHeaderId", &T::InstrumentHeaderId,
				"InstrumentId", &T::InstrumentId
			);
		};
	};
	static_assert(Tools::PlainOldData<AllocatePosition>);

	struct ControlAlgoStatus final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::AlgoStatus);
		int32_t ClientId = -1;
		int32_t StrategyId = -1;
		int32_t InstrumentId = -1;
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
				"ClientId", &T::ClientId,
				"StrategyId", &T::StrategyId,
				"InstrumentId", &T::InstrumentId,
				"AlgoStatus", &T::AlgoStatus
			);
		};
	};
	static_assert(Tools::PlainOldData<ControlAlgoStatus>);
	static_assert(sizeof(ControlAlgoStatus) == 17, "ControlAlgoStatus must be 17 bytes");

	// Operator request to change a risk limit: the firm's (StrategyId 0) or a strategy's. Sent on the instrument's CoreGroup
	// EXECUTION channel (not admin), so the CoreGroup thread - every RiskLimit row's sole writer - applies it. The server owns
	// every limit row and a client never sends one; the request carries only the config fields.
	struct ControlRiskLimit final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::RiskLimit);
		int32_t ClientId = -1;
		int32_t StrategyId = -1;   // the row edited: 0 the firm's, otherwise that strategy's
		int32_t InstrumentId = -1;
		int32_t MaxOrderQuantity = 0;
		int32_t MaxPositionQuantity = 0;
		int32_t MaxFillsPerSession = 0;

		// A limit row's limits for its instrument, with no client or strategy yet: the sender stamps those.
		static ControlRiskLimit FromRiskLimit(const Execution::RiskLimit& riskLimit)
		{
			ControlRiskLimit controlRiskLimit;
			controlRiskLimit.InstrumentId = riskLimit.InstrumentId;
			controlRiskLimit.MaxOrderQuantity = riskLimit.MaxOrderQuantity;
			controlRiskLimit.MaxPositionQuantity = riskLimit.MaxPositionQuantity;
			controlRiskLimit.MaxFillsPerSession = riskLimit.MaxFillsPerSession;
			return controlRiskLimit;
		}

		// These limits as an unstamped limit row for the instrument.
		Execution::RiskLimit NewRiskLimit() const
		{
			Execution::RiskLimit riskLimit(InstrumentId);
			riskLimit.MaxOrderQuantity = MaxOrderQuantity;
			riskLimit.MaxPositionQuantity = MaxPositionQuantity;
			riskLimit.MaxFillsPerSession = MaxFillsPerSession;
			return riskLimit;
		}

		// The same limits on the same row as a request, left waiting for an answer instead of applied.
		struct RiskLimitRequest NewRiskLimitRequest() const;   // defined below RiskLimitRequest

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = ControlRiskLimit;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"ClientId", &T::ClientId,
				"StrategyId", &T::StrategyId,
				"InstrumentId", &T::InstrumentId,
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

	// GUI -> server: asks for new limits (Requested), or answers the waiting ask with a copy of it (Approved, Denied). Sent on the
	// instrument's CoreGroup EXECUTION channel, like ControlRiskLimit. The server keeps one waiting ask per strategy and instrument in
	// <server>/RiskLimitRequests, a new ask replacing it, and applies an answer only to the ask it copies (see Spec.md).
	struct RiskLimitRequest final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::RiskLimitRequest);
		int32_t ClientId = -1;     // the GUI that sent it
		int32_t StrategyId = -1;   // the limit asked for: 0 the firm's, otherwise that strategy's
		RiskLimitRequestState State = RiskLimitRequestState::None;
		Execution::RiskLimit RiskLimit = Execution::RiskLimit(-1);   // the limits asked for: 0s and Timestamp MinValue until the server stamps it on arrival; an answer echoes that stamp

		// This GUI's answer to the request: a copy of it in the given state.
		RiskLimitRequest NewAnswer(RiskLimitRequestState state, int32_t clientId) const
		{
			RiskLimitRequest answer = *this;
			answer.State = state;
			answer.ClientId = clientId;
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
				"ClientId", &T::ClientId,
				"StrategyId", &T::StrategyId,
				"State", &T::State,
				"RiskLimit", &T::RiskLimit
			);
		};
	};
	static_assert(Tools::PlainOldData<RiskLimitRequest>);

	inline RiskLimitRequest ControlRiskLimit::NewRiskLimitRequest() const
	{
		RiskLimitRequest riskLimitRequest;
		riskLimitRequest.ClientId = ClientId;
		riskLimitRequest.StrategyId = StrategyId;
		riskLimitRequest.State = RiskLimitRequestState::Requested;
		riskLimitRequest.RiskLimit = NewRiskLimit();
		return riskLimitRequest;
	}
	static_assert(sizeof(Execution::RiskLimit) == 28);
	static_assert(sizeof(RiskLimitRequest) == 41 && offsetof(RiskLimitRequest, ClientId) == 4 && offsetof(RiskLimitRequest, StrategyId) == 8
		&& offsetof(RiskLimitRequest, State) == 12 && offsetof(RiskLimitRequest, RiskLimit) == 13);

	// Server workspace -> server request: moves Quantity of the from book's position into the to book at Price, as two Transfer fills;
	// the firm's row does not move (see Spec.md "Position transfer").
	struct ControlTransferPosition final
	{
		Data::Header<ControlType> Header = Data::Header<ControlType>(ControlType::TransferPosition);
		int32_t ClientId = -1;          // the requesting GUI's: each Transfer fill's order id carries it, so neither counts as an algo's
		int32_t InstrumentId = -1;
		int32_t FromStrategyId = -1;    // 0 the ServerStrategy
		int32_t ToStrategyId = -1;
		int32_t Quantity = 0;           // the part of the from book's position that moves, signed as that position
		double Price = Tools::NaN;      // C#'s double.NaN bits (0xFFF8...)

		// The Transfer fill that books quantity to this strategy at the transfer's price; both fills of a transfer share its FillId.
		Execution::Fill NewTransferFill(int32_t strategyId, int32_t quantity, Tools::Timestamp timestamp) const
		{
			Execution::Fill fill;
			fill.OrderHeader.OrderId = Execution::OrderId().ClientId(ClientId).StrategyId(strategyId).InstrumentId(InstrumentId);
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
				"ClientId", &T::ClientId,
				"InstrumentId", &T::InstrumentId,
				"FromStrategyId", &T::FromStrategyId,
				"ToStrategyId", &T::ToStrategyId,
				"Quantity", &T::Quantity,
				"Price", &T::Price
			);
		};
	};
	static_assert(Tools::PlainOldData<ControlTransferPosition>);
	static_assert(sizeof(ControlTransferPosition) == 32 && offsetof(ControlTransferPosition, Quantity) == 20 && offsetof(ControlTransferPosition, Price) == 24);
	static_assert(sizeof(ControlRiskLimit) == 28, "ControlRiskLimit must be 28 bytes");
	static_assert(offsetof(ControlRiskLimit, StrategyId) == 8 && offsetof(ControlRiskLimit, MaxFillsPerSession) == 24);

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
		Tools::String256 ServerName;   // 256 bytes since 2026-10-20 (was 128): names are full folder paths
		Tools::Timestamp Timestamp;   // unused since 2026-11-04 (was the simulation clock); kept for the layout
		int32_t InstrumentsCapacity = 4096;
		int32_t InstrumentsCount = 0;

		Tools::Bitset64 InstrumentIds = Tools::Bitset64();
		Tools::Bitset64 ClientIds = Tools::Bitset64();
		// Which CoreGroups (trading segments) exist => the per-socket channel layout. Channel index
		// == CoreGroupId: bit 0 = admin, bits 1..7 = execution. The client reads this at connect to
		// size its channels. WIRE FIELD — the C# side must mirror it byte-for-byte.
		Tools::Bitset64 CoreGroupIds = Tools::Bitset64();

		int32_t OrdersPerClient = 64;

		// Client sockets outlive their client process: a dropped client goes Detached instead of
		// being disposed, so the server keeps writing into its ring and the audit tap keeps reading.
		// WIRE FIELD — the C# side must mirror it byte-for-byte.
		bool Persistance = true;

		// WIRE FIELD, offset 301: the publishing server's process id, stamped by ServerContext::Connect; a new value means the server restarted.
		int32_t ServerProcessId = 0;

		int32_t OrdersCapacity() const
		{
			return OrdersPerClient * ClientIds.Length();
		}

		int32_t LocalPositionsCapacity() const
		{
			return InstrumentIds.Length() * ClientIds.Length();
		}

		struct glaze
		{
			using T = ServerHeader;
			static constexpr auto value = glz::object(
				"OrdersCapacity", glz::custom<glz::skip{}, &T::OrdersCapacity>,
				"LocalPositionsCapacity", glz::custom<glz::skip{}, &T::LocalPositionsCapacity>,
				"ServerName", &T::ServerName,
				"Timestamp", &T::Timestamp,
				"InstrumentsCapacity", &T::InstrumentsCapacity,
				"InstrumentsCount", &T::InstrumentsCount,
				"InstrumentIds", &T::InstrumentIds,
				"ClientIds", &T::ClientIds,
				"CoreGroupIds", &T::CoreGroupIds,
				"OrdersPerClient", &T::OrdersPerClient,
				"Persistance", &T::Persistance,
				"ServerProcessId", &T::ServerProcessId
			);
		};
	};
	static_assert(Tools::PlainOldData<ServerHeader>);
	// ServerProcessId is the newest wire field; C# asserts the same size at type-init.
	static_assert(sizeof(ServerHeader) == 305 && offsetof(ServerHeader, Persistance) == 300 && offsetof(ServerHeader, ServerProcessId) == 301);

	static_assert(offsetof(AllocateInstrument, ClientId) == 4
		&& offsetof(AllocateInstrument, InstrumentHeaderId) == 8
		&& offsetof(AllocateInstrument, InstrumentId) == 12
		&& offsetof(AllocateInstrument, ExchangeInstrumentId) == 16
		&& offsetof(AllocateInstrument, Symbol) == 20);
	static_assert(sizeof(Data::Header<AllocateType>) == 4);
	static_assert(sizeof(AllocatePosition) == sizeof(Data::Header<AllocateType>) + 12
		&& offsetof(AllocatePosition, ClientId) == sizeof(Data::Header<AllocateType>)
		&& offsetof(AllocatePosition, InstrumentHeaderId) == sizeof(Data::Header<AllocateType>) + 4
		&& offsetof(AllocatePosition, InstrumentId) == sizeof(Data::Header<AllocateType>) + 8);

#pragma pack(pop)
}