#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeinfo>
#include <vector>
#include <unistd.h>
#include <magic_enum.hpp>

#include "LowLatency.hpp"
#include "Bitset.hpp"
#include "LetterBox.hpp"
#include "Protocol.hpp"
#include "SharedMemory.hpp"
#include "String.hpp"
#include "Timestamp.hpp"
#include "Application.hpp"
#include "AtomicEnum.hpp"
#include "Tools.hpp"
#include "Json.hpp"

namespace Socket
{
	class SocketChannel
	{
	public:
		static constexpr int32_t ChannelLength = Tools::Memory::HugePageLength;   // every channel, admin and execution alike, is one hugepage
		static constexpr int32_t ChannelCount = 8;                                // channel index == CoreGroupId: 0 admin, 1..7 execution; a SocketHeader holds at most 8 per direction
		static const int32_t Admin = 0;

		// The per-direction channel lengths of every ring on every server: one channel per possible CoreGroupId, whether the server has
		// that group or not. Why constant: a ring is mapped by its client, the server, Logging and the week's replay at different times,
		// and a layout computed from the server's groups was computed differently by each once a group was added mid-week (see Spec.md
		// "The ring's channel layout is constant"). Who reads which channel is decided by allocation, not by the layout.
		static inline const std::vector<int32_t> ChannelLengths = std::vector<int32_t>(static_cast<size_t>(ChannelCount), ChannelLength);

		// Broadcast ring of one product group's data on one exchange channel: one writer (the server's thread for that channel), many
		// readers (subscribed processes). Every instrument of the group shares it, spreads included, so a thousand of them cost one ring.
		// Named "{serverName}_{productGroupRoot}_{marketDataChannelId}_data"; Tools::Memory sanitizes the name (spaces/dashes are fine).
		// Its length holds over a second of the busiest group's worst recorded burst: a reader never notices being lapped (see Spec.md "One ring per product group").
		static constexpr int32_t MarketDataRingLength = 8 * Tools::Memory::HugePageLength;

		static std::string GetMarketDataRingName(const std::string& serverName, const std::string& productGroupRoot, int32_t marketDataChannelId)
		{
			return serverName + "_" + productGroupRoot + "_" + std::to_string(marketDataChannelId) + "_data";
		}
	};

	enum class ChannelDirection : int32_t
	{
		ClientToServer,
		ServerToClient
	};

	class SocketUtils
	{
	public:
		static std::string GetSocketName(const std::string& clientName, const std::string& serverName)
		{
			return "Socket_" + clientName + "_" + serverName;
		}

		static std::string GetChannelName(const std::string& socketName, int32_t channelId, ChannelDirection direction)
		{
			return socketName + "_" + Tools::EnumName(direction) + "_Channel_" + std::to_string(channelId);
		}
	};

	

#pragma pack(push, 1)
	struct SocketHeader
	{
		Tools::String256 ServerName;   // 256 bytes since 2026-10-20: names are full folder paths
		Tools::String256 ClientName;
		Tools::Timestamp Timestamp;
		int32_t ClientId = 0;   // 0 by default, as C#'s new SocketHeader() (initializers ignored); the constructor below makes it -1, as C#'s runs ClientId = -1
		int32_t ClientProcessId = 0;
		int32_t ClientToServerChannelCount = 0;
		int32_t ServerToClientChannelCount = 0;
		// Zeroed: the ctor fills only the first ChannelCount entries, and this header goes on the wire
		// and into the logs. Uninitialised tails are stack garbage that C#'s zero-init never matches.
		std::array<int32_t, 8> ClientToServerLengths{};
		std::array<int32_t, 8> ServerToClientLengths{};

		SocketHeader() = default;

		SocketHeader(const std::string& serverName, const std::string& clientName, const std::vector<int32_t>& clientToServerLengths, const std::vector<int32_t>& serverToClientLengths, int32_t clientProcessId)
		{
			ClientId = -1;
			ServerName = serverName;
			ClientName = clientName;
			Timestamp = Tools::Timestamp::UtcNow();
			ClientProcessId = clientProcessId;

			ClientToServerChannelCount = std::min(8, static_cast<int32_t>(clientToServerLengths.size()));
			for (int32_t i = 0; i < ClientToServerChannelCount; i++)
			{
				ClientToServerLengths[static_cast<size_t>(i)] = clientToServerLengths[static_cast<size_t>(i)];
			}

			ServerToClientChannelCount = std::min(8, static_cast<int32_t>(serverToClientLengths.size()));
			for (int32_t i = 0; i < ServerToClientChannelCount; i++)
			{
				ServerToClientLengths[static_cast<size_t>(i)] = serverToClientLengths[static_cast<size_t>(i)];
			}
		}

		inline std::string Name() const
		{
			return SocketUtils::GetSocketName(ClientName.ToString(), ServerName.ToString());
		}

		SharedMemory CreateOrOpenSharedMemory() const
		{
			int64_t length = 0;
			for (int32_t i = 0; i < ClientToServerChannelCount; i++)
			{
				length += ClientToServerLengths[static_cast<size_t>(i)];
			}
			for (int32_t i = 0; i < ServerToClientChannelCount; i++)
			{
				length += ServerToClientLengths[static_cast<size_t>(i)];
			}
			return SharedMemory::CreateOrOpen(Name(), length);
		}

        struct glaze
		{
			using T = SocketHeader;
			static constexpr auto value = glz::object(
				"Name", glz::custom<glz::skip{}, &T::Name>,
				"ServerName", &T::ServerName,
				"ClientName", &T::ClientName,
				"Timestamp", &T::Timestamp,
				"ClientId", &T::ClientId,
				"ClientProcessId", &T::ClientProcessId,
				"ClientToServerChannelCount", &T::ClientToServerChannelCount,
				"ServerToClientChannelCount", &T::ServerToClientChannelCount,
				"ClientToServerLengths", &T::ClientToServerLengths,
				"ServerToClientLengths", &T::ServerToClientLengths
			);
		};

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}
	};
#pragma pack(pop)

	static_assert(sizeof(SocketHeader) == 600);
	static_assert(offsetof(SocketHeader, ClientName) == 256);
	static_assert(offsetof(SocketHeader, Timestamp) == 512);
	static_assert(offsetof(SocketHeader, ClientId) == 520);
	static_assert(offsetof(SocketHeader, ClientProcessId) == 524);
	static_assert(offsetof(SocketHeader, ClientToServerChannelCount) == 528);
	static_assert(offsetof(SocketHeader, ServerToClientChannelCount) == 532);
	static_assert(offsetof(SocketHeader, ClientToServerLengths) == 536);
	static_assert(offsetof(SocketHeader, ServerToClientLengths) == 568);
	static_assert(Tools::PlainOldData<SocketHeader>);

	// Renumbered to insert Closing (Closed 3->4). This lives only in ServerSocket's per-client
	// bookkeeping - it is never written to shared memory, so the renumber is not a wire change; keep
	// both sides (C++/C#) identical anyway.
	// Detached means: the socket exists and is writable, but no client process is attached.
	// Closing means: a reader saw the client's close and REQUESTED it; only the listen thread performs
	// transitions - see Spec.md "Socket close protocol".
	//
	//   Persistance = true                       Persistance = false
	//   Disposed --connect--> Open               Disposed --connect--> Open
	//   Open --close msg--> Closing              Open --close msg--> Closing
	//   Open|Closing --listen--> Detached        Open|Closing --listen--> Closed
	//   Detached --reconnect--> Open             Closed --1s--> Disposed
	//
	// Under Persistance, Closed and DisposeClient are never reached - so ClientDeallocated never fires
	// and the logging server's audit tap is never torn down (which is the point: the tap must survive
	// a client restart to catch the fills an iLink3 retransmit delivers while the client is away).
	enum class ClientStatus : uint8_t
	{
		Disposed = 0,
		Detached = 1,
		Open = 2,
		Closing = 3,
		Closed = 4
	};

	// Why a connect was refused: the reply's SocketHeader.ClientId, which is the client's id when 0 or more. Wire values: never renumber.
	enum class ConnectRefusal : int32_t
	{
		NoClientIdAvailable = -1,   // the allocators' existing "no id" return
		ServerError = -2,
		AlreadyConnected = -3,
		Closing = -4,               // the name's previous session is still closing: Connect asks again
		ReservedClientName = -5,
		NotReady = -6,              // the server's admission rule refused it for now (Server: orders a previous process left are still working)
		RemoteDesk = -7,            // a C# Remote Mirror, not a server; a C++ server never returns it
	};

	// The server's rule for whether a name no live process holds may connect now; false refuses it as NotReady.
	using IsClientReady = std::function<bool(int32_t clientId)>;

	// A connect the server refused, with its reason.
	class ConnectRefusedException final : public std::runtime_error
	{
	public:
		const Socket::ConnectRefusal ConnectRefusal;

		ConnectRefusedException(const std::string& message, Socket::ConnectRefusal connectRefusal) : std::runtime_error(message), ConnectRefusal(connectRefusal) {}
	};

	// Forward declaration of Socket to satisfy C++ scope for static constants
	class Socket;

	// Reads one ring. It keeps no "closed" state, deliberately: a close message in the ring ends the writer's session, not the
	// ring, so TryRead returns Closed for that one message and reads on after it, where a reconnect under the same name writes
	// its next session. Whoever owns a session decides what Closed means: the ServerSocket ends the client's session (its
	// reads are gated on the client being Open), and an audit tap records straight through (see Spec.md "A reader never latches closed").
	class ReadOnlySocket
	{
	public:
		static const int32_t BufferSize = 64 * 1024;
		const std::string Name;

	private:
		SharedMemoryView _view;
		std::optional<SharedMemory> _ownedMemory;
		uint8_t* _startPtr = nullptr;
		uint8_t* _readPtr = nullptr;
		uint8_t* _endPtr = nullptr;
		uint64_t _readSeq = 0;
		std::vector<uint8_t> _buffer;
		bool _isDisposed = false;

	public:
		ReadOnlySocket(std::string name, SharedMemoryView view) : Name(std::move(name)), _view(std::move(view))
		{
			_startPtr = _view.Ptr();
			_readPtr = _startPtr;
			_endPtr = _startPtr + _view.Length();
			_buffer.resize(BufferSize);
		}

		// Takes ownership of `memory`: maps the whole region read-only and disposes the SharedMemory
		// when this socket is disposed. Use this when the socket owns its backing region (e.g. a
		// product group's broadcast ring); use the view ctor when the region is owned elsewhere.
		ReadOnlySocket(std::string name, SharedMemory memory)
			: ReadOnlySocket(std::move(name), memory.GetView(0, memory.Length(), Tools::Access::Read))
		{
			_ownedMemory.emplace(std::move(memory));
		}

		inline bool IsDisposed() const
		{
			return _isDisposed;
		}

		inline int32_t Length() const
		{
			return static_cast<int32_t>(_endPtr - _startPtr);
		}

		// Attaches to a ring already in use: park at the head rather than replay the backlog.
		// The backlog is deliberately discarded - the client's authoritative state was never in the
		// ring. Server.OnFill/OnOrderState write PositionHeader and OrderState straight into the
		// SharedArray, ungated by client status, so those stay current the whole time a client is
		// Detached; only the notification is gated. Replaying would double-count anything a strategy
		// accumulates from Fill callbacks.
		inline void Recover()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");

			Protocol::SkipRing(_readPtr, _startPtr, _endPtr, _readSeq);
		}

		// Closed for a close message (that one read only: see the class comment), otherwise the ring's status.
		inline ReadStatus TryRead(std::span<const uint8_t>& rdst);

		// Closed for a close message (that one read only: see the class comment), otherwise the ring's status.
		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryRead(T& value);

		inline ReadStatus GetReadStatus()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");
			
			return Protocol::GetReadStatusFromRing(reinterpret_cast<Protocol::Header64*>(_readPtr), _startPtr, _endPtr, _readSeq);
		}

		// Ends this ring for a writer whose process is gone: writes the close message it could not, over a record it left half-written,
		// so no reader waits on that record for ever. Only once the writer is dead: a ring has one writer (see Spec.md "Socket close protocol").
		inline void CloseForDeadWriter();

		inline void Dispose()
		{
			if (_isDisposed)
				return;

			_isDisposed = true;
			_view.Dispose();
			if (_ownedMemory)
				_ownedMemory->Dispose();
			_startPtr = nullptr;
			_readPtr = nullptr;
			_endPtr = nullptr;
			_buffer.clear();
		}
	};

	class WriteOnlySocket
	{
	public:
		const std::string Name;

	private:
		SharedMemoryView _view;
		std::optional<SharedMemory> _ownedMemory;
		uint8_t* _startPtr = nullptr;
		uint8_t* _endPtr = nullptr;
		uint8_t* _writePtr = nullptr;
		uint64_t _writeSeq = 0;
		bool _isClosed = false;
		bool _isDisposed = false;

	public:
		WriteOnlySocket(std::string name, SharedMemoryView view) : Name(std::move(name)), _view(std::move(view))
		{
			_startPtr = _view.Ptr();
			_writePtr = _startPtr;
			_endPtr = _startPtr + _view.Length();
		}

		// Takes ownership of `memory`: maps the whole region writable and disposes the SharedMemory
		// when this socket is disposed. Use this when the socket owns its backing region (e.g. a
		// product group's broadcast ring); use the view ctor when the region is owned elsewhere.
		WriteOnlySocket(std::string name, SharedMemory memory)
			: WriteOnlySocket(std::move(name), memory.GetView(0, memory.Length(), Tools::Access::Write))
		{
			_ownedMemory.emplace(std::move(memory));
		}

		inline bool IsClosed() const
		{
			return _isClosed;
		}

		inline bool IsDisposed() const
		{
			return _isDisposed;
		}

		inline int32_t Length() const
		{
			return static_cast<int32_t>(_endPtr - _startPtr);
		}

		// Attaches to a ring already in use: resume the existing sequence space. Restarting at 0 makes
		// everything this writer publishes read as stale to any reader parked higher - permanently.
		// Also clears the _isClosed latch: a latched writer emits close messages instead of payloads.
		inline void Recover()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");

			Protocol::SkipRing(_writePtr, _startPtr, _endPtr, _writeSeq);
			_isClosed = false;
		}

		inline void Close();

		inline void Write(std::span<const uint8_t> src);

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(const T& value);

		inline void Dispose()
		{
			if (_isDisposed)
				return;
			
			_isDisposed = true;
			_view.Dispose();
			if (_ownedMemory)
				_ownedMemory->Dispose();
			_startPtr = nullptr;
			_writePtr = nullptr;
			_endPtr = nullptr;
		}
	};

	class Socket
	{
	public:
		static const uint8_t CloseMessageByte = 0;
		static inline const std::vector<uint8_t> CloseMessage = { CloseMessageByte };

		static inline bool IsCloseMessage(std::span<const uint8_t> bytes)
		{
			return bytes.size() == 1 && bytes[0] == CloseMessageByte;
		}

		const std::string Name;
		const int32_t ReadChannelCount;
		const int32_t WriteChannelCount;

	private:
		SharedMemory _sharedMemory;
		std::vector<std::unique_ptr<ReadOnlySocket>> _readOnlySockets;
		std::vector<std::unique_ptr<WriteOnlySocket>> _writeOnlySockets;
		bool _isDisposed = false;
		bool _isClosed = false;

	public:
		Socket(std::string name, SharedMemory sharedMemory, const std::vector<SharedMemoryView>& writeViews, const std::vector<SharedMemoryView>& readViews) : Name(std::move(name)), ReadChannelCount(static_cast<int32_t>(readViews.size())), WriteChannelCount(static_cast<int32_t>(writeViews.size())), _sharedMemory(std::move(sharedMemory))
		{
			_writeOnlySockets.resize(writeViews.size());
			_readOnlySockets.resize(readViews.size());

			// Recover() each sub-socket rather than assuming a virgin region. Nothing clears shared
			// memory any more, so a socket may be attaching to a ring that is already in use - by a
			// previous incarnation of this process, or by the peer that never went away. Reset() cannot
			// serve as the synchronisation mechanism: it clears the region and *one* side's cursors,
			// but the other side's cursors live in another process and are unreachable.
			for (size_t i = 0; i < writeViews.size(); i++)
			{
				if (!writeViews[i].IsDisposed())
				{
					_writeOnlySockets[i] = std::make_unique<WriteOnlySocket>(SocketUtils::GetChannelName(Name, static_cast<int32_t>(i), ChannelDirection::ServerToClient), writeViews[i]);
					_writeOnlySockets[i]->Recover();
				}
			}

			for (size_t i = 0; i < readViews.size(); i++)
			{
				if (!readViews[i].IsDisposed())
				{
					_readOnlySockets[i] = std::make_unique<ReadOnlySocket>(SocketUtils::GetChannelName(Name, static_cast<int32_t>(i), ChannelDirection::ClientToServer), readViews[i]);
					_readOnlySockets[i]->Recover();
				}
			}
		}

		inline bool IsDisposed() const
		{
			return _isDisposed;
		}

		inline bool IsClosed() const
		{
			return _isClosed;
		}

		inline int32_t GetReadChannelLength(int32_t channelId) const
		{
			if (HasReader(channelId))
				return _readOnlySockets[static_cast<size_t>(channelId)]->Length();
			return 0;
		}

		inline int32_t GetWriteChannelLength(int32_t channelId) const
		{
			if (HasWriter(channelId))
				return _writeOnlySockets[static_cast<size_t>(channelId)]->Length();
			return 0;
		}

		// Re-attach to a socket whose peer has restarted, keeping the ring. Same work the constructor
		// does: park every cursor at the head and drop the closed latch, so the dead incarnation's
		// close message cannot terminate the new one. Nothing clears a ring: its other end's cursors
		// live in another process, and an audit reader may still be walking it.
		inline void Recover()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");

			_isClosed = false;

			for (auto& writer : _writeOnlySockets)
			{
				if (writer)
					writer->Recover();
			}
			for (auto& reader : _readOnlySockets)
			{
				if (reader)
					reader->Recover();
			}
		}

		inline void Close()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");
			
			_isClosed = true;

			// Only the writers close: a close is a message to the other side; a reader keeps no closed state (see ReadOnlySocket)
			for (auto& writer : _writeOnlySockets)
			{
				if (writer)
					writer->Close();
			}
		}

		// Ends every ring this socket reads, for a peer whose process is gone (see ReadOnlySocket::CloseForDeadWriter).
		inline void CloseForDeadPeer()
		{
			if (_isDisposed)
				throw std::runtime_error("ObjectDisposedException");

			for (auto& reader : _readOnlySockets)
			{
				if (reader)
					reader->CloseForDeadWriter();
			}
		}

		inline void Dispose()
		{
			if (_isDisposed)
				return;
			
			_isDisposed = true;

			for (auto& reader : _readOnlySockets)
			{
				if (reader)
					reader->Dispose();
			}
			for (auto& writer : _writeOnlySockets)
			{
				if (writer)
					writer->Dispose();
			}
			_sharedMemory.Dispose();
		}

		inline bool HasReader(int32_t channelId) const
		{
			return channelId >= 0 && channelId < ReadChannelCount && _readOnlySockets[static_cast<size_t>(channelId)] != nullptr;
		}

		inline bool HasWriter(int32_t channelId) const
		{
			return channelId >= 0 && channelId < WriteChannelCount && _writeOnlySockets[static_cast<size_t>(channelId)] != nullptr;
		}

		inline void Write(int32_t channelId, std::span<const uint8_t> bytes)
		{
			if (HasWriter(channelId))
				_writeOnlySockets[static_cast<size_t>(channelId)]->Write(bytes);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(int32_t channelId, const T& value)
		{
			if (HasWriter(channelId))
				_writeOnlySockets[static_cast<size_t>(channelId)]->Write(value);
		}

		inline ReadStatus TryRead(int32_t channelId, std::span<const uint8_t>& bytes)
		{
			if (!HasReader(channelId))
			{
				bytes = {};
				return ReadStatus::Empty;
			}
			return _readOnlySockets[static_cast<size_t>(channelId)]->TryRead(bytes);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryRead(int32_t channelId, T& value)
		{
			if (!HasReader(channelId))
				return ReadStatus::Empty;
			return _readOnlySockets[static_cast<size_t>(channelId)]->TryRead(value);
		}

		inline ReadStatus GetReadStatus(int32_t channelId)
		{
			if (!HasReader(channelId))
				return ReadStatus::Empty;
			return _readOnlySockets[static_cast<size_t>(channelId)]->GetReadStatus();
		}
	};

	// Out-of-line implementations for delayed Socket references
	inline ReadStatus ReadOnlySocket::TryRead(std::span<const uint8_t>& rdst)
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");

		std::span<uint8_t> dst(_buffer);
		ReadStatus status = Protocol::TryReadFromRing(_readPtr, _startPtr, _endPtr, dst, rdst, _readSeq);

		// No latch: the close message ends the writer's session, not the ring; the next read continues after it
		return Socket::IsCloseMessage(rdst) ? ReadStatus::Closed : status;
	}

	template <typename T> requires Tools::PlainOldData<T>
	inline ReadStatus ReadOnlySocket::TryRead(T& value)
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");

		std::span<uint8_t> dst(reinterpret_cast<uint8_t*>(&value), sizeof(T));
		std::span<const uint8_t> rdst;
		ReadStatus status = Protocol::TryReadFromRing(_readPtr, _startPtr, _endPtr, dst, rdst, _readSeq);

		// No latch: the close message ends the writer's session, not the ring; the next read continues after it
		if (Socket::IsCloseMessage(rdst))
		{
			value = T();
			return ReadStatus::Closed;
		}

		if (status != ReadStatus::New)
			return status;

		if (rdst.size() != sizeof(T))
			throw std::runtime_error("Payload length mismatch.");

		return ReadStatus::New;
	}

	inline void ReadOnlySocket::CloseForDeadWriter()
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");

		// Step 1: find the ring's head as a restarting writer does; the walk stops at a record left half-written
		uint8_t* writePtr = _startPtr;
		uint64_t writeSeq = 0;
		Protocol::SkipRing(writePtr, _startPtr, _endPtr, writeSeq);

		// Step 2: write the close message there
		Protocol::WriteToRing(std::span<const uint8_t>(Socket::CloseMessage.data(), Socket::CloseMessage.size()), writePtr, _startPtr, _endPtr, writeSeq);
	}

	inline void WriteOnlySocket::Close()
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");
		if (_isClosed)
			return;
		
		_isClosed = true;
		Protocol::WriteToRing(std::span<const uint8_t>(Socket::CloseMessage.data(), Socket::CloseMessage.size()), _writePtr, _startPtr, _endPtr, _writeSeq);
	}

	inline void WriteOnlySocket::Write(std::span<const uint8_t> src)
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");
		if (_isClosed)
		{
			Protocol::WriteToRing(std::span<const uint8_t>(Socket::CloseMessage.data(), Socket::CloseMessage.size()), _writePtr, _startPtr, _endPtr, _writeSeq);
			return;
		}
		
		Protocol::WriteToRing(src, _writePtr, _startPtr, _endPtr, _writeSeq);
	}

	template <typename T> requires Tools::PlainOldData<T>
	inline void WriteOnlySocket::Write(const T& value)
	{
		if (_isDisposed)
			throw std::runtime_error("ObjectDisposedException");
		if (_isClosed)
			return;
		
		Protocol::WriteToRing(value, _writePtr, _startPtr, _endPtr, _writeSeq);
	}

	class SocketListener
	{
	public:
		const ::Socket::SocketHeader SocketHeader;
		const std::string ClientName;
		const std::string ServerName;
		const std::string Name;
		const int32_t ClientToServerChannelCount;
		const int32_t ServerToClientChannelCount;

	private:
		SharedMemory _sharedMemory;
		std::vector<std::unique_ptr<ReadOnlySocket>> _clientToServer;
		std::vector<std::unique_ptr<ReadOnlySocket>> _serverToClient;
		bool _isDisposed = false;

	public:
		SocketListener(const ::Socket::SocketHeader& header) : SocketHeader(header), ClientName(header.ClientName.ToString()), ServerName(header.ServerName.ToString()), Name(header.Name()), ClientToServerChannelCount(header.ClientToServerChannelCount), ServerToClientChannelCount(header.ServerToClientChannelCount)
		{
			_sharedMemory = SocketHeader.CreateOrOpenSharedMemory();
			_clientToServer.resize(static_cast<size_t>(ClientToServerChannelCount));
			_serverToClient.resize(static_cast<size_t>(ServerToClientChannelCount));

			int32_t offset = 0;
			for (int32_t i = 0; i < ClientToServerChannelCount; i++)
			{
				int32_t len = SocketHeader.ClientToServerLengths[static_cast<size_t>(i)];
				if (len > 0)
				{
					_clientToServer[static_cast<size_t>(i)] = std::make_unique<ReadOnlySocket>(SocketUtils::GetChannelName(Name, i, ChannelDirection::ClientToServer), _sharedMemory.GetView(offset, len, Tools::Access::Read));
					offset += len;
				}
			}

			for (int32_t i = 0; i < ServerToClientChannelCount; i++)
			{
				int32_t len = SocketHeader.ServerToClientLengths[static_cast<size_t>(i)];
				if (len > 0)
				{
					_serverToClient[static_cast<size_t>(i)] = std::make_unique<ReadOnlySocket>(SocketUtils::GetChannelName(Name, i, ChannelDirection::ServerToClient), _sharedMemory.GetView(offset, len, Tools::Access::Read));
					offset += len;
				}
			}
		}

		inline bool IsDisposed() const
		{
			return _isDisposed;
		}

		inline void Dispose()
		{
			if (_isDisposed)
				return;
			
			_isDisposed = true;

			for (int32_t i = 0; i < ClientToServerChannelCount; i++)
			{
				if (_clientToServer[static_cast<size_t>(i)])
					_clientToServer[static_cast<size_t>(i)]->Dispose();
			}
			for (int32_t i = 0; i < ServerToClientChannelCount; i++)
			{
				if (_serverToClient[static_cast<size_t>(i)])
					_serverToClient[static_cast<size_t>(i)]->Dispose();
			}

			_sharedMemory.Dispose();
		}

		inline bool HasClientToServerChannel(int32_t channelId) const
		{
			return channelId >= 0 && channelId < ClientToServerChannelCount && _clientToServer[static_cast<size_t>(channelId)] != nullptr;
		}

		inline bool HasServerToClientChannel(int32_t channelId) const
		{
			return channelId >= 0 && channelId < ServerToClientChannelCount && _serverToClient[static_cast<size_t>(channelId)] != nullptr;
		}

		inline ReadStatus GetServerToClientReadStatus(int32_t channelId) const
		{
			return HasServerToClientChannel(channelId) ? _serverToClient[static_cast<size_t>(channelId)]->GetReadStatus() : ReadStatus::Empty;
		}

		inline ReadStatus GetClientToServerReadStatus(int32_t channelId) const
		{
			return HasClientToServerChannel(channelId) ? _clientToServer[static_cast<size_t>(channelId)]->GetReadStatus() : ReadStatus::Empty;
		}

		inline ReadStatus TryReadServerToClient(int32_t channelId, std::span<const uint8_t>& bytes)
		{
			if (!HasServerToClientChannel(channelId))
			{
				bytes = {};
				return ReadStatus::Empty;
			}
			return _serverToClient[static_cast<size_t>(channelId)]->TryRead(bytes);
		}

		inline ReadStatus TryReadClientToServer(int32_t channelId, std::span<const uint8_t>& bytes)
		{
			if (!HasClientToServerChannel(channelId))
			{
				bytes = {};
				return ReadStatus::Empty;
			}
			return _clientToServer[static_cast<size_t>(channelId)]->TryRead(bytes);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryReadServerToClient(int32_t channelId, T& value)
		{
			if (!HasServerToClientChannel(channelId))
				return ReadStatus::Empty;
			return _serverToClient[static_cast<size_t>(channelId)]->TryRead(value);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryReadClientToServer(int32_t channelId, T& value)
		{
			if (!HasClientToServerChannel(channelId))
				return ReadStatus::Empty;
			return _clientToServer[static_cast<size_t>(channelId)]->TryRead(value);
		}
	};

	class ClientSocket
	{
	public:
		const std::string ClientName;
		const std::string ServerName;
		const std::string Name;
		const int32_t ClientToServerChannelCount;
		const int32_t ServerToClientChannelCount;

	private:
		SocketHeader _socketHeader;
		std::unique_ptr<Socket> _socket;
		std::shared_ptr<Tools::Application::ExitAction> _closeOnExit;

	public:
		ClientSocket(const std::string& clientName, const std::string& serverName, const std::vector<int32_t>& clientToServerLengths, const std::vector<int32_t>& serverToClientLengths) : ClientName(clientName), ServerName(serverName), Name(SocketUtils::GetSocketName(clientName, serverName)), ClientToServerChannelCount(static_cast<int32_t>(clientToServerLengths.size())), ServerToClientChannelCount(static_cast<int32_t>(serverToClientLengths.size()))
		{
			for (size_t i = 0; i < clientToServerLengths.size(); i++)
			{
				if (clientToServerLengths[i] > 0 && (clientToServerLengths[i] & 63) != 0)
					throw std::invalid_argument("ClientSocket ClientToServer length " + std::to_string(clientToServerLengths[i]) + " must be multiple of 64");
			}

			for (size_t i = 0; i < serverToClientLengths.size(); i++)
			{
				if (serverToClientLengths[i] > 0 && (serverToClientLengths[i] & 63) != 0)
					throw std::invalid_argument("ClientSocket ServerToClient length " + std::to_string(serverToClientLengths[i]) + " must be multiple of 64");
			}

			_socketHeader = SocketHeader(serverName, clientName, clientToServerLengths, serverToClientLengths, getpid());

			if (ClientToServerChannelCount > 8 || ServerToClientChannelCount > 8)
				throw std::invalid_argument("Max 8 channels");

			SharedMemory sharedMemory = _socketHeader.CreateOrOpenSharedMemory();

			std::vector<SharedMemoryView> clientToServer(static_cast<size_t>(ClientToServerChannelCount));
			std::vector<SharedMemoryView> serverToClient(static_cast<size_t>(ServerToClientChannelCount));

			int32_t offset = 0;
			for (int32_t i = 0; i < ClientToServerChannelCount; i++)
			{
				if (clientToServerLengths[static_cast<size_t>(i)] > 0)
				{
					clientToServer[static_cast<size_t>(i)] = sharedMemory.GetView(offset, clientToServerLengths[static_cast<size_t>(i)], Tools::Access::Write);
					offset += clientToServerLengths[static_cast<size_t>(i)];
				}
			}

			for (int32_t i = 0; i < ServerToClientChannelCount; i++)
			{
				if (serverToClientLengths[static_cast<size_t>(i)] > 0)
				{
					serverToClient[static_cast<size_t>(i)] = sharedMemory.GetView(offset, serverToClientLengths[static_cast<size_t>(i)], Tools::Access::Read);
					offset += serverToClientLengths[static_cast<size_t>(i)];
				}
			}

			_socket = std::make_unique<Socket>(Name, std::move(sharedMemory), std::move(clientToServer), std::move(serverToClient));
			_closeOnExit = Tools::Application::AddExitAction("Close ClientSocket " + Name, [this]() { Close(); });
		}

		// The exit action captures this: it must never run once the object is gone.
		~ClientSocket()
		{
			_closeOnExit->Cancel();
		}

		inline bool IsDisposed() const
		{
			return !_socket || _socket->IsDisposed();
		}

		inline bool IsClosed() const
		{
			return !_socket || _socket->IsClosed();
		}

		// Asks the server for this client's id; returns it, or throws naming the server's refusal. Waits while no server listens.
		inline int32_t Connect()
		{
			// Step 1: a closed socket cannot connect
			if (!_socket)
				throw std::logic_error("No socket");
			if (IsClosed())
				throw std::logic_error("ClientSocket.Connect: " + ClientName + " is closed.");

			// Step 2: ask until the answer is final. Closing settles within one listen pass (Persistance) or 1 s (without)
			LetterBox<SocketHeader> clientBox(ClientName, Tools::Access::Read);
			LetterBox<SocketHeader> serverBox(ServerName, Tools::Access::Write);
			int32_t clientId = RequestClientId(clientBox, serverBox);
			while (clientId == static_cast<int32_t>(ConnectRefusal::Closing))
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				clientId = RequestClientId(clientBox, serverBox);
			}

			// Step 3: refused: release without writing a close. These rings may carry a live process's session under this name
			if (clientId < 0)
			{
				Dispose();
				ConnectRefusal connectRefusal = static_cast<ConnectRefusal>(clientId);
				throw ConnectRefusedException("ClientSocket.Connect: server " + ServerName + " refused " + ClientName + ": " + Tools::EnumName(connectRefusal) + ".", connectRefusal);
			}
			std::cout << ClientName << ": Connected." << std::endl;
			return clientId;
		}

	private:
		// Posts one request under a fresh timestamp; returns the ClientId of the reply to it.
		int32_t RequestClientId(LetterBox<SocketHeader>& clientBox, LetterBox<SocketHeader>& serverBox)
		{
			// Step 1: stamp and post; the timestamp tells this request's reply from an earlier one's
			_socketHeader.Timestamp = Tools::Timestamp::UtcNow();
			while (!serverBox.TryStore(_socketHeader))
				std::this_thread::sleep_for(std::chrono::milliseconds(1));

			// Step 2: wait for the reply to this request: same name, timestamp and process
			Tools::Timestamp waitingSince = Tools::Timestamp::UtcNow();
			SocketHeader reply;
			while (true)
			{
				if (clientBox.TryPeek(reply) && reply.ClientName == _socketHeader.ClientName
					&& reply.Timestamp == _socketHeader.Timestamp && reply.ClientProcessId == _socketHeader.ClientProcessId)
				{
					SocketHeader emptied;
					clientBox.TryEmpty(emptied);
					return reply.ClientId;
				}
				Tools::Timestamp now = Tools::Timestamp::UtcNow();
				if ((now - waitingSince).GetTotalSeconds() > 3)
				{
					waitingSince = now;
					std::cout << ClientName << ": Waiting for server " << ServerName << "..." << std::endl;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}

	public:
		inline void Close()
		{
			if (_socket)
				_socket->Close();
		}

		inline void Dispose()
		{
			// Once released there is nothing to close at exit; the exit action would also throw on a disposed socket
			_closeOnExit->Cancel();
			if (_socket)
				_socket->Dispose();
		}

		// Park every cursor at the head of the ring: whatever is queued is skipped.
		inline void Recover()
		{
			_socket->Recover();
		}

		inline void Write(std::span<const uint8_t> src)
		{
			Write(0, src);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(const T& value)
		{
			Write(0, value);
		}

		inline void Write(int32_t channelId, std::span<const uint8_t> src)
		{
			_socket->Write(channelId, src);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(int32_t channelId, const T& value)
		{
			_socket->Write(channelId, value);
		}

		inline ReadStatus TryRead(std::span<const uint8_t>& rsrc)
		{
			return TryRead(0, rsrc);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryRead(T& value)
		{
			return TryRead(0, value);
		}

		inline ReadStatus TryRead(int32_t channelId, std::span<const uint8_t>& rsrc)
		{
			return _socket->TryRead(channelId, rsrc);
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline ReadStatus TryRead(int32_t channelId, T& value)
		{
			return _socket->TryRead(channelId, value);
		}

		inline ReadStatus GetReadStatus(int32_t channelId = 0)
		{
			return _socket->GetReadStatus(channelId);
		}
	};

	class ServerSocket
	{
	private:
		struct alignas(64) ClientHeader
		{
			// {status, epoch} in one word: readers request Open -> Closing with a CAS against the
			// snapshot they read the close under, so a reader that slept through a close+reconnect
			// cannot mark the NEW session Closing off the OLD session's evidence.
			Tools::AtomicEnum<ClientStatus> Status{ClientStatus::Disposed};
			std::atomic<int64_t> _closedTimestamp{Tools::Timestamp::MaxValue.NanosSinceEpoch};

			inline Tools::Timestamp GetClosedTimestamp() const
			{
				return Tools::Timestamp(_closedTimestamp.load(std::memory_order_acquire));
			}

			inline void SetClosedTimestamp(Tools::Timestamp value)
			{
				_closedTimestamp.store(value.NanosSinceEpoch, std::memory_order_release);
			}

			int32_t ClientProcessId{0};
			std::unique_ptr<Socket> ClientSocket;
		};

	public:
		// Client sockets outlive their client process. Set from ServerHeader.Persistance before Listen().
		bool Persistance = false;

		const int32_t Capacity;
		const std::string ServerName;

		// ClientAllocated means "a socket was created for this client" and fires once per socket.
		// ClientOpened/ClientClosed fire on every attach/detach. Anything that needs a live socket must
		// hang off ClientOpened: at ClientAllocated time the socket exists but no process is attached to it yet.
		std::function<void(const SocketHeader&)> ClientAllocated;
		std::function<void(const SocketHeader&)> ClientDeallocated;

		std::function<void(int32_t)> ClientOpened;
		std::function<void(int32_t)> ClientClosed;

		std::function<void(std::exception&)> Exception;
		std::function<int32_t(const SocketHeader&)> AllocateClientId;
		std::function<SocketHeader(int32_t)> DeallocateClient;
		// Unset means always ready; asked only when no live process holds the name (Detached or Disposed).
		::Socket::IsClientReady IsClientReady;

	private:
		LetterBox<SocketHeader> _letterBox;
		std::vector<SocketHeader> _clientSocketHeaders;
		std::unique_ptr<ClientHeader[]> _clientHeaders;
		Tools::Bitset64 _clientIds; // replace with IBitset so it can handle any capacity
		std::thread _listenThread;
		std::atomic<bool> _isRunning;
		std::shared_ptr<Tools::Application::ExitAction> _disposeOnExit;

	public:
		ServerSocket(std::string name, int32_t capacity) : Capacity(capacity), ServerName(std::move(name)), _letterBox(ServerName, Tools::Access::Write), _isRunning(false)
		{
			_clientSocketHeaders.resize(static_cast<size_t>(capacity));
			_clientHeaders = std::make_unique<ClientHeader[]>(static_cast<size_t>(capacity)); // runs field initializers automatically via make_unique
			
			AllocateClientId = [this](const SocketHeader& header) { return DefaultClientIdAllocator(header); };
			DeallocateClient = [this](int32_t id) { return DefaultClientDeallocator(id); };

			_disposeOnExit = Tools::Application::AddExitAction("Close ServerSocket " + ServerName, [this]() { Dispose(); });
		}

		// The exit action and the listen thread capture this: neither may run once the object is gone.
		~ServerSocket()
		{
			_disposeOnExit->Cancel();
			Stop();
		}

		// Only availalbe if the capacity is 64 or less, otherwise returns garbage.
		inline Tools::Bitset64 ClientIds() const
		{
			return Tools::Bitset64(_clientIds.AtomicLoad());
		}

		inline void Listen()
		{
			if (_isRunning)
				return;
			
			_isRunning = true;
			_listenThread = Tools::LowLatency::StartBackgroundThread(ServerName + ".Listen()", [this]()
			{
				while (_isRunning)
				{
					// One bad request or event handler must not end this thread; it is what notices every dead client and cancels its orders
					try
					{
						PollPids();
						PollLetterBox();
					}
					catch (std::exception& exception)
					{
						std::cout << ServerName << ".Listen: " << Tools::GetTypeName(typeid(exception)) << ": " << exception.what() << std::endl;
						if (Exception)
							Exception(exception);
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			});
		}

	private:
		int32_t DefaultClientIdAllocator(const SocketHeader& socketHeader)
		{
			for (size_t i = 0; i < _clientSocketHeaders.size(); i++)
			{
				if (_clientSocketHeaders[i].ClientName == socketHeader.ClientName)
					return static_cast<int32_t>(i);
			}

			if (_clientIds.IsFull())
				return -1;

			SocketHeader socketHeaderCopy = socketHeader;
			socketHeaderCopy.ClientId = _clientIds.LowestClear();
			_clientSocketHeaders[static_cast<size_t>(socketHeaderCopy.ClientId)] = socketHeaderCopy;

			return socketHeaderCopy.ClientId;
		}

		SocketHeader DefaultClientDeallocator(int32_t clientId)
		{
			SocketHeader socketHeader = _clientSocketHeaders[static_cast<size_t>(clientId)];
			_clientSocketHeaders[static_cast<size_t>(clientId)] = SocketHeader();
			return socketHeader;
		}

		void DisposeClient(int32_t clientId)
		{
			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];

			if (clientHeader.Status.State() != ClientStatus::Disposed)
			{
				SocketHeader socketHeader = DeallocateClient(clientId);

				if (ClientDeallocated)
					ClientDeallocated(socketHeader);

				std::cout << ServerName << ": " << socketHeader.ClientName.ToString() << " Disconnected id " << clientId << std::endl;

				clientHeader.Status.Store(ClientStatus::Disposed);

				if (clientHeader.ClientSocket)
					clientHeader.ClientSocket->Dispose();

				clientHeader.ClientSocket.reset();
			}
		}

	public:
		// Rebuilds a persisted client's socket at startup without a connecting process: it comes up
		// Detached, so the server can already write into its ring and the audit tap can already read.
		void CreateDetatchedClient(const SocketHeader& socketHeader)
		{
			if (!Persistance)
				throw std::logic_error("ServerSocket.CreateDetatchedClient: Persistance is disabled.");

			if (socketHeader.ClientId < 0 || socketHeader.ClientId >= Capacity)
				throw std::out_of_range("ServerSocket.CreateDetatchedClient: invalid clientId " + std::to_string(socketHeader.ClientId) + ". (Parameter 'socketHeader')");

			CreateClient(socketHeader);

			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(socketHeader.ClientId)];
			clientHeader.Status.Store(ClientStatus::Detached);
		}

	private:
		void CreateClient(const SocketHeader& socketHeader)
		{
			std::string socketName = socketHeader.Name();
			SharedMemory sharedMemory = socketHeader.CreateOrOpenSharedMemory();

			std::vector<SharedMemoryView> clientToServer(static_cast<size_t>(socketHeader.ClientToServerChannelCount));
			std::vector<SharedMemoryView> serverToClient(static_cast<size_t>(socketHeader.ServerToClientChannelCount));

			int32_t offset = 0;
			for (int32_t i = 0; i < socketHeader.ClientToServerChannelCount; i++)
			{
				int32_t len = socketHeader.ClientToServerLengths[static_cast<size_t>(i)];
				if (len > 0)
				{
					clientToServer[static_cast<size_t>(i)] = sharedMemory.GetView(offset, len, Tools::Access::Read);
				}
				offset += len;
			}

			for (int32_t i = 0; i < socketHeader.ServerToClientChannelCount; i++)
			{
				int32_t len = socketHeader.ServerToClientLengths[static_cast<size_t>(i)];
				if (len > 0)
				{
					serverToClient[static_cast<size_t>(i)] = sharedMemory.GetView(offset, len, Tools::Access::Write);
				}
				offset += len;
			}

			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(socketHeader.ClientId)];
			clientHeader.ClientSocket = std::make_unique<Socket>(socketName, std::move(sharedMemory), std::move(serverToClient), std::move(clientToServer));
		}


		void OpenClient(const SocketHeader& socketHeader)
		{
			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(socketHeader.ClientId)];

			// A reconnect re-enters here from Detached holding the PREVIOUS incarnation's cursors and
			// closed latch: the client wrote a close message into the ring on its way out, and that
			// byte outlives it. Unhandled, the server either reads it again and tears the new session
			// down, or - if it already consumed it - short-circuits every read on the latch and can
			// never accept this client again. The client side gets this for free by building a fresh
			// Socket, whose constructor recovers; the server reuses the object, so it must ask.
			if (clientHeader.ClientSocket)
				clientHeader.ClientSocket->Recover();

			clientHeader.SetClosedTimestamp(Tools::Timestamp::MaxValue);
			clientHeader.ClientProcessId = socketHeader.ClientProcessId;

			ReplyToClient(socketHeader);

			clientHeader.Status.Store(ClientStatus::Open);
			_clientIds.AtomicSet(socketHeader.ClientId);

			if (ClientOpened)
				ClientOpened(socketHeader.ClientId);

			std::cout << ServerName << ": " << socketHeader.ClientName.ToString() << " Connected id " << socketHeader.ClientId << std::endl;
		}

		void CloseClient(int32_t clientId)
		{
			_clientIds.AtomicClear(clientId);
			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];
			// Why: a dead process cannot end its own rings; ending them here completes a record it left half-written (see Spec.md)
			if (!Tools::IsProcessAlive(clientHeader.ClientProcessId) && clientHeader.ClientSocket)
				clientHeader.ClientSocket->CloseForDeadPeer();
			if (Persistance)
			{
				// Socket outlives the client process: the server keeps writing into its ring, so fills
				// the exchange retransmits while the client is away still land somewhere, and the audit
				// tap on the same region still sees them.
				clientHeader.Status.Store(ClientStatus::Detached);
			}
			else
			{
				clientHeader.SetClosedTimestamp(Tools::Timestamp::UtcNow());
				clientHeader.Status.Store(ClientStatus::Closed);
			}
			if (ClientClosed)
				ClientClosed(clientId);
			
			std::cout << ServerName << ": Closed id " << clientId << std::endl;
		}

		// Takes one connect request and answers it exactly once: the client's id, or a negative ConnectRefusal.
		void PollLetterBox()
		{
			// Step 1: read the request, left posted until it is answered. Why: a listener that dies deciding leaves it for the next one (see Spec.md)
			SocketHeader socketHeader;
			if (!_letterBox.TryPeek(socketHeader))
				return;
			std::string clientName = socketHeader.ClientName.ToString();
			std::cout << "ServerSocket::" << ServerName << ": Received connection request from " << clientName << std::endl;

			// Step 2: decide. A throw used to end the listen thread and leave the client waiting forever; it is answered too
			try
			{
				DecideConnect(socketHeader);
			}
			catch (std::exception& exception)
			{
				std::cout << "ServerSocket::" << ServerName << ": Client " << clientName << " connect failed: " << exception.what() << std::endl;
				if (Exception)
					Exception(exception);
				socketHeader.ClientId = static_cast<int32_t>(ConnectRefusal::ServerError);
			}

			// Step 3: emptied first, so no request is answered twice; a refused client is told why, an accepted one is attached and OpenClient sends its id
			SocketHeader postedRequest;
			_letterBox.TryEmpty(postedRequest);
			if (socketHeader.ClientId < 0)
			{
				std::cout << "ServerSocket::" << ServerName << ": Client " << clientName << " refused: " << Tools::EnumName(static_cast<ConnectRefusal>(socketHeader.ClientId)) << "." << std::endl;
				ReplyToClient(socketHeader);
				return;
			}
			OpenClient(socketHeader);
		}

		// Sets ClientId to the client's id, building its socket on its first attach, or to a negative ConnectRefusal.
		void DecideConnect(SocketHeader& socketHeader)
		{
			// Step 1: the name's id. A request never chooses its own id; one that did could take another client's slot
			socketHeader.ClientId = -1;
			socketHeader.ClientId = AllocateClientId(socketHeader);
			if (socketHeader.ClientId < 0)
				return;

			// Step 2: one process per name. A close is finished on this thread (PollPids); opening now would swallow it
			ClientStatus status = _clientHeaders[static_cast<size_t>(socketHeader.ClientId)].Status.State();
			if (status == ClientStatus::Open)
			{
				socketHeader.ClientId = static_cast<int32_t>(ConnectRefusal::AlreadyConnected);
				return;
			}
			if (status == ClientStatus::Closing || status == ClientStatus::Closed)
			{
				socketHeader.ClientId = static_cast<int32_t>(ConnectRefusal::Closing);
				return;
			}

			// Step 3: no live process holds the name; the server may still refuse it for now
			if (IsClientReady && !IsClientReady(socketHeader.ClientId))
			{
				socketHeader.ClientId = static_cast<int32_t>(ConnectRefusal::NotReady);
				return;
			}

			// Step 4: a first attach builds the socket, then announces it, as LoadClients does; a Detached client keeps its ring and read cursors
			if (status == ClientStatus::Disposed)
			{
				CreateClient(socketHeader);
				if (ClientAllocated)
					ClientAllocated(socketHeader);
			}
		}

		// Stores a reply in the client's letterbox, where Connect matches it to its request.
		static void ReplyToClient(const SocketHeader& socketHeader)
		{
			LetterBox<SocketHeader> clientBox(socketHeader.ClientName.ToString(), Tools::Access::Write);
			SocketHeader leftoverReply;
			while (!clientBox.TryStore(socketHeader))
			{
				// A client that died before reading its reply leaves it behind (Linux keeps the region), and this loop would spin
				// forever; only this thread stores here, so the box holds that reply or nothing
				if (clientBox.TryPeek(leftoverReply) && !Tools::IsProcessAlive(leftoverReply.ClientProcessId))
					clientBox.TryEmpty(leftoverReply);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}

		void PollPids()
		{
			Tools::Timestamp now = Tools::Timestamp::UtcNow();

			for (int32_t clientId = 0; clientId < Capacity; ++clientId)
			{
				ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];
				ClientStatus status = clientHeader.Status.State();

				// The listen thread owns every transition; readers only request Closing.
				if (status == ClientStatus::Closing)
				{
					CloseClient(clientId);
				}
				else if (status == ClientStatus::Open)
				{
					if (!Tools::IsProcessAlive(clientHeader.ClientProcessId))
					{
						CloseClient(clientId);
					}
				}
				else if (status == ClientStatus::Closed)
				{
					if ((now - clientHeader.GetClosedTimestamp()).GetTotalSeconds() > 1)
					{
						DisposeClient(clientId);
					}
				}
			}
		}

	public:
		inline void Stop()
		{
			if (_isRunning)
			{
				_isRunning = false;
				Tools::Join(_listenThread, std::chrono::milliseconds(500));
			}
		}

		inline void Dispose()
		{
			Stop();

			for (int32_t clientId = 0; clientId < Capacity; ++clientId)
			{
				DisposeClient(clientId);
			}

			_letterBox.Dispose();
		}

		inline ReadStatus GetReadStatus(int32_t clientId, int32_t channelId)
		{
			if (clientId < 0 || clientId >= Capacity)
				return ReadStatus::Empty;

			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];

			// The snapshot the close is read under is the snapshot the CAS must use: a fresh Load()
			// here or below would adopt a newer epoch and let stale evidence close a new session.
			Tools::AtomicEnum<ClientStatus>::Snapshot snapshot = clientHeader.Status.Load();

			if (snapshot.State() != ClientStatus::Open)
				return ReadStatus::Closed;

			try
			{
				// Taken once: the listen thread may reset ClientSocket between two reads of the field
				Socket* clientSocket = clientHeader.ClientSocket.get();
				if (clientSocket != nullptr && clientSocket->HasReader(channelId))
				{
					ReadStatus result = clientSocket->GetReadStatus(channelId);

					if (result == ReadStatus::Closed)
					{
						clientHeader.Status.TryTransition(snapshot, ClientStatus::Closing);
					}

					return result;
				}
			}
			catch (std::exception& exception)
			{
				if (Exception)
					Exception(exception);
			}

			return ReadStatus::Empty;
		}

		inline ReadStatus TryRead(int32_t clientId, int32_t channelId, std::span<const uint8_t>& rdst)
		{
			rdst = {};

			if (clientId < 0 || clientId >= Capacity)
				return ReadStatus::Empty;

			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];
			// Taken once, before the snapshot: the listen thread may reset ClientSocket between two reads of the field
			Socket* clientSocket = clientHeader.ClientSocket.get();

			// Same snapshot discipline as GetReadStatus; TryTransition replaces the old
			// recheck-then-store, which two threads could interleave into a double close.
			Tools::AtomicEnum<ClientStatus>::Snapshot snapshot = clientHeader.Status.Load();

			if (snapshot.State() != ClientStatus::Open || clientSocket == nullptr)
				return ReadStatus::Closed;

			try
			{
				if (!clientSocket->HasReader(channelId))
					return ReadStatus::Empty;

				ReadStatus result = clientSocket->TryRead(channelId, rdst);

				if (result == ReadStatus::Closed)
				{
					clientHeader.Status.TryTransition(snapshot, ClientStatus::Closing);
				}

				return result;
			}
			catch (std::exception& ex)
			{
				if (Exception)
					Exception(ex);
			}

			return ReadStatus::Empty;
		}

		inline ReadStatus TryRead(int32_t clientId, std::span<const uint8_t>& rdst)
		{
			return TryRead(clientId, 0, rdst);
		}

		// TryRead without the status check, for a reader that records everything written (Logging); a close message read while the client is
		// Open still requests the close. The caller stops reading before the ring is unmapped (see Spec.md "Socket close protocol").
		ReadStatus TryReadToEnd(int32_t clientId, int32_t channelId, std::span<const uint8_t>& rdst)
		{
			rdst = {};
			if (clientId < 0 || clientId >= Capacity)
				throw std::out_of_range("Index was outside the bounds of the array.");   // C# indexes the array unchecked
			ClientHeader& clientHeader = _clientHeaders[static_cast<size_t>(clientId)];
			Tools::AtomicEnum<ClientStatus>::Snapshot snapshot = clientHeader.Status.Load();
			Socket* clientSocket = clientHeader.ClientSocket.get();
			if (clientSocket == nullptr)
				return ReadStatus::Closed;

			ReadStatus result = clientSocket->TryRead(channelId, rdst);
			if (result == ReadStatus::Closed && snapshot.State() == ClientStatus::Open)
				clientHeader.Status.TryTransition(snapshot, ClientStatus::Closing);
			return result;
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(int32_t clientId, int32_t channelId, const T& value)
		{
			if (clientId < 0 || clientId >= Capacity)
				return;

			ClientHeader& client = _clientHeaders[static_cast<size_t>(clientId)];

			// Detached is writable: this is the change that lets the server buffer fills for a client
			// whose process is gone. Reads stay Open-only - nothing writes to a detached client's
			// inbound ring, and refusing to act on a dead client's last unread order target is
			// deliberate (TryCloseOutOrders is about to cancel it anyway).
			// Persistance keeps the <=1ms Closing window writable too - a fill landing there must not
			// vanish from the very ring persistence exists to preserve (Spec.md "Socket close protocol").
			ClientStatus status = client.Status.State();
			bool canWrite = status == ClientStatus::Open || status == ClientStatus::Detached || (Persistance && (status == ClientStatus::Closing));

			if (!canWrite)
				return;
			// Taken once: the listen thread may reset ClientSocket between two reads of the field
			Socket* clientSocket = client.ClientSocket.get();

			try
			{
				if (clientSocket != nullptr && clientSocket->HasWriter(channelId))
				{
					clientSocket->Write(channelId, value);
				}
			}
			catch (std::exception& ex)
			{
				if (Exception)
					Exception(ex);
			}
		}

		inline void Write(int32_t clientId, int32_t channelId, std::span<const uint8_t> src)
		{
			if (clientId < 0 || clientId >= Capacity)
				return;

			ClientHeader& client = _clientHeaders[static_cast<size_t>(clientId)];

			ClientStatus status = client.Status.State();
			bool canWrite = status == ClientStatus::Open || status == ClientStatus::Detached || (Persistance && (status == ClientStatus::Closing));

			if (!canWrite)
				return;
			// Taken once: the listen thread may reset ClientSocket between two reads of the field
			Socket* clientSocket = client.ClientSocket.get();

			try
			{
				if (clientSocket != nullptr && clientSocket->HasWriter(channelId))
				{
					clientSocket->Write(channelId, src);
				}
			}
			catch (std::exception& ex)
			{
				if (Exception)
					Exception(ex);
			}
		}

		template <typename T> requires Tools::PlainOldData<T>
		inline void Write(int32_t clientId, const T& value)
		{
			Write(clientId, 0, value);
		}

		inline void Write(int32_t clientId, std::span<const uint8_t> src)
		{
			Write(clientId, 0, src);
		}
	};
}