#pragma once

#include "Tools.hpp"
#include "Protocol.hpp"
#include "SharedMemory.hpp"
#include <atomic>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace Socket
{
	template <typename T> requires Tools::PlainOldData<T>
	class SharedArrayEntry final
	{
	private:
		Protocol::Header64* _headerPtr;
		Tools::Access _access;
		uint64_t _seq;

	public:
		inline uint8_t* GetEntryPtr() const
		{
			return reinterpret_cast<uint8_t*>(_headerPtr);
		}

		SharedArrayEntry(uint8_t* entryPtr, Tools::Access access) : _headerPtr(reinterpret_cast<Protocol::Header64*>(entryPtr)), _access(access), _seq(0) {}

		inline bool IsEmpty() const
		{
			return Protocol::ReadSequence(_headerPtr) == 0;
		}

		inline T* GetPtr() const
		{
			return Protocol::GetValuePointer<T>(GetEntryPtr());
		}

		template <typename TCast> requires Tools::PlainOldData<TCast>
		inline TCast* GetPtr() const
		{
			int32_t castSize = static_cast<int32_t>(sizeof(TCast));
			int32_t storedSize = static_cast<int32_t>(sizeof(T));

			if (castSize > storedSize)
				throw std::invalid_argument("Invalid cast: " + Tools::GetTypeName<TCast>() + " > " + Tools::GetTypeName<T>() + ".");

			return Protocol::GetValuePointer<TCast>(GetEntryPtr());
		}

		inline T& GetRef() const
		{
			if (_access == Tools::Access::Read)
				throw std::runtime_error("Readonly");

			return *GetPtr();
		}

		inline const T& GetReadonlyRef() const
		{
			return *GetPtr();
		}

		template <typename TCast> requires Tools::PlainOldData<TCast>
		inline TCast& GetRef() const
		{
			if (_access == Tools::Access::Read)
				throw std::runtime_error("Readonly");

			return *GetPtr<TCast>();
		}

		template <typename TCast> requires Tools::PlainOldData<TCast>
		inline const TCast& GetReadonlyRef() const
		{
			return *GetPtr<TCast>();
		}

		inline ReadStatus TryRead(T& value)
		{
			ReadStatus readStatus = Protocol::TryRead(_headerPtr, value, _seq);
			return readStatus;
		}

		// The row, as C#'s TryCopy takes it: false while it is unwritten or being written, and never a wait, so a writer that died
		// mid-write cannot hang the reader. The value is meaningless when false.
		inline bool TryCopy(T& value) const
		{
			value = T{};
			uint64_t seq = GetSeq();
			if (seq == 0ULL || Protocol::IsWriteInProgress(seq))
				return false;
			std::memcpy(static_cast<void*>(&value), GetPtr(), sizeof(T));
			std::atomic_thread_fence(std::memory_order_seq_cst);   // C#'s Thread.MemoryBarrier
			return GetSeq() == seq;
		}

		inline T Read()
		{
			// 1. Delegate to lock-free memory read
			T value;
			ReadStatus readStatus = Protocol::TryRead(_headerPtr, value, _seq);

			if (readStatus == ReadStatus::Empty)
				// 2. Throw if Slot was Empty
				throw std::runtime_error("Slot is empty.");

			return value;
		}

		inline void AcquireLock()
		{
			Protocol::AcquireLock(_headerPtr);
		}

		inline void ReleaseLock()
		{
			Protocol::ReleaseLock(_headerPtr);
		}

		inline void Write(const T& value)
		{
			// 1. Ensure caller has permission to write
			if (_access == Tools::Access::Read)
				throw std::runtime_error("Entry is read-only.");

			// 2. Execute memory block write 
			int32_t dstLen = Protocol::HeaderLength + static_cast<int32_t>(sizeof(T));
			Protocol::Write(value, _headerPtr, dstLen);
		}

		// Recovery write for a slot whose client process is confirmed dead (Server::TryCloseOutOrders):
		// bypasses the Read guard (mapping is RW, Read is only a tag) and re-bases the seqlock.
		inline void RecoveryWrite(const T& value)
		{
			int32_t dstLen = Protocol::HeaderLength + static_cast<int32_t>(sizeof(T));
			Protocol::RecoveryWrite(value, _headerPtr, dstLen);
		}

		inline uint64_t GetSeq() const
		{
			return Protocol::ReadSequence(_headerPtr);
		}

		inline bool IsNew() const
		{
			return Protocol::IsThisNewerThan(GetSeq(), _seq);
		}

		template <typename TCast> requires Tools::PlainOldData<TCast>
		inline SharedArrayEntry<TCast> Cast() const
		{
			return SharedArrayEntry<TCast>(GetEntryPtr(), _access);
		}
	};

	template <typename T> requires Tools::PlainOldData<T>
	class SharedArray final
	{
	public:
		const std::string Name;
		const int32_t Capacity;
		const Tools::Access Access;
        const int32_t TypeSize;
        const bool IsDense;

	private:
		int32_t _entryLength;
		std::vector<SharedArrayEntry<T>> _entries;
		Socket::SharedMemory _mmf;
		Socket::SharedMemoryView _view;
		uint8_t* _basePtr;

	public:
		SharedArray(const std::string& name, int32_t capacity, Tools::Access access, bool isDense = true)
        :
        Name(name),
        Capacity(capacity),
        Access(access),
        TypeSize(static_cast<int32_t>(sizeof(T))),
        IsDense(isDense)
		{
			// 1. Capacity Check
			if (capacity <= 0)
				throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'capacity')");
				
			// 2. Calculate Aligned Entry Size
			_entryLength = Protocol::GetAlignedEntryLength(sizeof(T));
			
			int64_t fileLength = static_cast<int64_t>(_entryLength) * capacity;
			if (fileLength > INT32_MAX)
				throw std::overflow_error("SharedArray(" + name + "): total length " + std::to_string(fileLength) + " exceeds int.MaxValue, the limit shared with C++.");

			// 3. Create or Open Backing Shared Memory and View
			int32_t totalLength = static_cast<int32_t>(fileLength);
			_mmf = Socket::SharedMemory::CreateOrOpen(name, totalLength);
			_view = _mmf.GetView(0, totalLength, access);
			_basePtr = _view.Ptr();

			// 4. Map Individual Entries to Memory Offsets
			_entries.reserve(static_cast<size_t>(capacity));
			for (int32_t i = 0; i < capacity; i++)
			{
				uint8_t* entryPtr = _basePtr + i * _entryLength;
				_entries.emplace_back(entryPtr, access);
			}

			// 5. Frame every row: a row edited only under the lock never gets one from Write, and TryRead/Read need it
			if (access == Tools::Access::Write)
				StampFrames();
		}

		~SharedArray()
		{
			Dispose();
		}

	private:
		// Frames each row (Protocol::Stamp) that a full Write has not.
		void StampFrames()
		{
			for (int32_t index = 0; index < Capacity; index++)
				Protocol::Stamp(reinterpret_cast<Protocol::Header64*>(_basePtr + static_cast<size_t>(index) * static_cast<size_t>(_entryLength)), TypeSize);
		}

	public:

		SharedArray(SharedArray&& other) noexcept = default;
		SharedArray& operator=(SharedArray&& other) noexcept = default;

		SharedArray(const SharedArray&) = delete;
		SharedArray& operator=(const SharedArray&) = delete;

		SharedArrayEntry<T>& operator[](int32_t index)
		{
			return GetEntry(index);
		}

		SharedArrayEntry<T>& GetEntry(int32_t index)
		{
			if (static_cast<uint32_t>(index) >= static_cast<uint32_t>(Capacity))
				throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'index')");
			return _entries[static_cast<size_t>(index)];
		}

		void Dispose()
		{
			_view.Dispose();
			_mmf.Dispose();
		}
	};
}