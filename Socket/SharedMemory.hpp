//BEGIN_FILE HFT/Socket/SharedMemory.hpp
#pragma once

#include "Memory.hpp"   // Tools::Memory (resolves to Tools/Memory.hpp; Socket/Memory.hpp is now Protocol.hpp)
#include "Tools.hpp"    // Tools::Access
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>   // MAP_FAILED

namespace Socket
{
	// Window into a shared memory region. Holds only a pointer + length; the underlying mapping is owned by Tools::Memory and lives
	// for the life of the parent SharedMemory.
	struct SharedMemoryView
	{
	private:
		uint8_t* _ptr;
		int64_t _length;
		Tools::Access _access;
		bool _isDisposed = false;

	public:
		SharedMemoryView() : _ptr(nullptr), _length(0), _access(Tools::Access::Read), _isDisposed(true) {}

		SharedMemoryView(uint8_t* ptr, int64_t length, Tools::Access access) : _ptr(ptr), _length(length), _access(access), _isDisposed(false) {}

		uint8_t* Ptr() const
		{
			if (_isDisposed) throw std::runtime_error("ObjectDisposed");
			return _ptr;
		}

		int64_t Length() const { return _length; }

		Tools::Access Access() const { return _access; }

		bool IsDisposed() const { return _isDisposed; }

		void Dispose()
		{
			// The underlying mapping is owned by Tools::Memory (via SharedMemory). Disposing a view doesn't free anything, only
			// marks it logically unusable.
			if (_isDisposed) return;
			_isDisposed = true;
		}
	};

	// Named shared-memory region for the Socket layer. Thin adapter over Tools::Memory,
	// which owns page selection, the HFT_ namespace, warmup, and the flock-refcount /
	// orphan-reclaim lifecycle. This type just adds the windowed-view API the Socket
	// layer maps its channels through.
	struct SharedMemory
	{
		SharedMemory() = default;

		static SharedMemory CreateOrOpen(const std::string& name, int64_t length)
		{
			SharedMemory sharedMemory;
			sharedMemory._memory = Tools::Memory::CreateOrOpenShared(name, length);
			return sharedMemory;
		}

		// Crash backstop forwarded to the Tools lib; call once on startup, before opening
		// any shared memory.
		static void ReclaimOrphans(std::string_view prefix = Tools::Memory::Namespace)
		{
			Tools::Memory::ReclaimOrphans(prefix);
		}

		uint8_t* Ptr() const { return _memory.Ptr; }
		int64_t Length() const { return _memory.Length; }

		void Dispose() { _memory.Dispose(); }

		SharedMemoryView GetView(int64_t offset, int64_t length, Tools::Access access) const
		{
			if (_memory.Ptr == nullptr || _memory.Ptr == MAP_FAILED)
				throw std::runtime_error("SharedMemory ObjectDisposed");
			// The sum in int64, as C#'s long, so offset+length cannot overflow
			if (offset < 0 || length < 0 || offset + length > _memory.Length)
				throw std::out_of_range("SharedMemoryView out of bounds (offset=" + std::to_string(offset) + ", length=" + std::to_string(length) + ", region=" + std::to_string(_memory.Length) + ") (Parameter 'length')");
			return SharedMemoryView(_memory.Ptr + offset, length, access);
		}

		SharedMemory(const SharedMemory&) = delete;
		SharedMemory& operator=(const SharedMemory&) = delete;
		SharedMemory(SharedMemory&&) noexcept = default;
		SharedMemory& operator=(SharedMemory&&) noexcept = default;

	private:
		Tools::Memory _memory;
	};
}
//END_FILE HFT/Socket/SharedMemory.hpp
