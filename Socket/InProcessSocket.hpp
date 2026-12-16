#pragma once

#include "Socket.hpp"
#include "SeqLock.hpp"   // Tools::RAIISpinLock
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <string>

namespace Socket
{
	// InProcessSocket's lock and counts, each on its own cache line (C# InProcessSocketCounts, 192 bytes). Why the padding: the
	// reader reads WrittenCount every loop, so no neighbour's write may share its line.
	struct alignas(64) InProcessSocketCounts
	{
		uint8_t Padding0[64] = {};
		std::atomic<bool> WriteLock{ false };      // @64: writers only
		uint8_t Padding1[7] = {};
		std::atomic<int64_t> WrittenCount{ 0 };    // @72: values written; writers only, under WriteLock
		uint8_t Padding2[48] = {};
		std::atomic<int64_t> ReadCount{ 0 };       // @128: values read; the reader only, read by writers waiting for room
		uint8_t Padding3[56] = {};
	};
	static_assert(sizeof(InProcessSocketCounts) == 192);

	// Hands plain values from any thread of this process to one reader thread: the sockets' seqlocked ring (Protocol.hpp) over
	// private memory, so the reader takes a value only once it is written whole. Writers serialise on its spinlock; the reader
	// takes no lock and looks at the ring only when the written count moved. Write is cold, TryRead hot; neither allocates.
	// A writer waits while the ring is full, so no value is ever overwritten unread (see Spec.md "The injection queue is the sockets' ring").
	// C# Socket/InProcessSocket.cs.
	template <typename T> requires Tools::PlainOldData<T>
	class InProcessSocket
	{
	private:
		uint8_t* _ring;                  // zeroed, 64-byte aligned; freed by Dispose
		int64_t _capacity;               // values the ring holds; a writer waits while this many are unread
		WriteOnlySocket _writeOnlySocket;
		ReadOnlySocket _readOnlySocket;
		InProcessSocketCounts _socketCounts;
		bool _isDisposed = false;

		static uint8_t* AllocateRing(int32_t ringLength)
		{
			// Why zeroed: the ring reads a zero sequence as empty
			void* ring = std::aligned_alloc(static_cast<size_t>(Tools::Memory::CacheLine), static_cast<size_t>(ringLength));
			if (ring == nullptr)
				throw std::bad_alloc();
			std::memset(ring, 0, static_cast<size_t>(ringLength));
			return static_cast<uint8_t*>(ring);
		}

		// Why 2 spare entries: the ring's last entry only ever holds the wrap marker, and each write clears the next entry's header
		static int32_t GetRingLength(int32_t capacity)
		{
			return Protocol::GetAlignedEntryLength(static_cast<int32_t>(sizeof(T))) * (capacity + 2);
		}

	public:
		// A zeroed ring of capacity values.
		InProcessSocket(const std::string& name, int32_t capacity)
			: _ring(AllocateRing(GetRingLength(capacity))),
			  _capacity(capacity),
			  _writeOnlySocket(name, SharedMemoryView(_ring, GetRingLength(capacity), Tools::Access::Write)),
			  _readOnlySocket(name, SharedMemoryView(_ring, GetRingLength(capacity), Tools::Access::Read))
		{
		}

		InProcessSocket(const InProcessSocket&) = delete;
		InProcessSocket& operator=(const InProcessSocket&) = delete;

		~InProcessSocket()
		{
			Dispose();
		}

		// Writes the value and publishes it, serialised with the other writers; waits while the ring is full. Any thread of this process.
		void Write(const T& value)
		{
			// Step 1: take the writers' lock, then wait for room
			Tools::RAIISpinLock spinLock(_socketCounts.WriteLock);
			int64_t writtenCount = _socketCounts.WrittenCount.load(std::memory_order_relaxed);
			// Why sleep, not spin: the writer shares housekeeping cores; a full ring means the reader stopped, so speed gains nothing (see Spec.md)
			while (writtenCount - _socketCounts.ReadCount.load(std::memory_order_acquire) == _capacity)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));

			// Step 2: publish the value, then the count. Why after: the reader looks only once the count moves
			_writeOnlySocket.Write(value);
			_socketCounts.WrittenCount.store(writtenCount + 1, std::memory_order_release);
		}

		// Copies the next value out; false when none is waiting. The reader thread only.
		ALWAYS_INLINE bool TryRead(T& value)
		{
			// Step 1: everything written is read: skip the ring
			int64_t readCount = _socketCounts.ReadCount.load(std::memory_order_relaxed);
			if (_socketCounts.WrittenCount.load(std::memory_order_acquire) == readCount)
			{
				value = T{};
				return false;
			}

			// Step 2: the count moved only after the value was published, and no writer laps, so the next entry is it
			std::span<const uint8_t> rdst;
			if (_readOnlySocket.TryRead(rdst) != ReadStatus::New)
			{
				value = T{};
				return false;   // Why: cannot happen while no writer laps; retried next loop rather than reading a value that is not there
			}
			std::memcpy(&value, rdst.data(), sizeof(T));
			_socketCounts.ReadCount.store(readCount + 1, std::memory_order_release);   // Why per read: the writers wait on it
			return true;
		}

		// Frees the ring; the reader and every writer must have stopped.
		void Dispose()
		{
			if (_isDisposed)
				return;
			_isDisposed = true;
			_writeOnlySocket.Dispose();
			_readOnlySocket.Dispose();
			std::free(_ring);
			_ring = nullptr;
		}
	};
}
