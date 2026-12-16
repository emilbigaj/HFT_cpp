#pragma once

#include <atomic>
#include <cstdint>
#include <cassert>
#include <immintrin.h> // _mm_pause

// CRITICAL: This optimized implementation relies on the x86-64 TSO memory model.
#if !defined(__x86_64__) && !defined(_M_X64)
#error "CRITICAL: This code relies on x86-64 TSO memory model. It is unsafe on ARM64."
#endif

// Define macro if not available globally
#ifndef ALWAYS_INLINE
#if defined(_MSC_VER)
#define ALWAYS_INLINE __forceinline
#else
#define ALWAYS_INLINE __attribute__((always_inline)) inline
#endif
#endif

namespace Tools
{
	// ===============================================================
	// Reader: Stateless, static, zero-allocation
	// ===============================================================
	struct SeqLockReader final
	{
		ALWAYS_INLINE static uint64_t Read(const std::atomic<uint64_t>& sequence)
		{
			return sequence.load(std::memory_order_acquire);
		}

		ALWAYS_INLINE static bool IsWriteInProgress(uint64_t sequence)
		{
			return (sequence & 1UL) != 0UL;
		}

		ALWAYS_INLINE static bool IsStable(uint64_t sequence)
		{
			return (sequence & 1UL) == 0UL;
		}

		/// <summary>Spin until an even (stable) epoch is observed.</summary>
		ALWAYS_INLINE static uint64_t BeginRead(const std::atomic<uint64_t>& sequence)
		{
			while (true)
			{
				uint64_t snapshot = Read(sequence);
				if (IsStable(snapshot))
					return snapshot;

				_mm_pause();
			}
		}

		/// <summary>Validate that no writer intervened and post value is still even.</summary>
		ALWAYS_INLINE static bool Validate(uint64_t beforeSequence, uint64_t afterSequence)
		{
			return beforeSequence == afterSequence && IsStable(afterSequence);
		}

		/// <summary>Validate that no writer intervened and post value is still even.</summary>
		ALWAYS_INLINE static bool Validate(uint64_t beforeSequence, const std::atomic<uint64_t>& sequence)
		{
			// COMPILER BARRIER (Load-Load Fence):
			// Ensures Payload Reads (happening before this call) do not sink 
			// below the validation check.
			std::atomic_thread_fence(std::memory_order_acquire);

			uint64_t afterSequence = sequence.load(std::memory_order_relaxed);
			return beforeSequence == afterSequence && IsStable(afterSequence);
		}

		/// <summary>Acquire read then coerce to nearest even (mask off LSB) for diagnostics/metrics.</summary>
		ALWAYS_INLINE static uint64_t CurrentEven(const std::atomic<uint64_t>& sequence)
		{
			return Read(sequence) & ~1ULL;
		}

		// ---------- Pointer helpers ----------

		ALWAYS_INLINE static uint64_t Read(const std::atomic<uint64_t>* sequencePtr)
		{
			return Read(*sequencePtr);
		}

		ALWAYS_INLINE static uint64_t BeginRead(const std::atomic<uint64_t>* sequencePtr)
		{
			return BeginRead(*sequencePtr);
		}

		ALWAYS_INLINE static uint64_t CurrentEven(const std::atomic<uint64_t>* sequencePtr)
		{
			return CurrentEven(*sequencePtr);
		}
	};

	// ===============================================================
	// RAII: LockType's static AcquireLock and ReleaseLock on a sequence
	// ===============================================================

	template <typename LockType>
	class RAIILock final
	{
		std::atomic<uint64_t>* _seqPtr;

	public:
		explicit RAIILock(std::atomic<uint64_t>* seqPtr) : _seqPtr(seqPtr)
		{
			assert(_seqPtr != nullptr);
			LockType::AcquireLock(_seqPtr);
		}

		~RAIILock()
		{
			LockType::ReleaseLock(_seqPtr);
		}

		RAIILock(const RAIILock&) = delete;
		RAIILock& operator=(const RAIILock&) = delete;
		RAIILock(RAIILock&&) = delete;
		RAIILock& operator=(RAIILock&&) = delete;
	};

	// ===============================================================
	// Multi Writer (CAS-protected)
	// ===============================================================
	class MultiSeqLockWriter final
	{
		std::atomic<uint64_t> _sequence{ 0 };

	public:
		// The shared sequence word, for SeqLockReader. Read-only outside of Begin/End write sections.
		const std::atomic<uint64_t>& SeqRef() const { return _sequence; }

		// Instance API, as C#'s ISeqLockWriter
		void BeginWrite() { AcquireLock(&_sequence); }
		void EndWrite() { ReleaseLock(&_sequence); }
		void Reset() { Reset(&_sequence); }

		// ---------- Static Implementation ----------

        ALWAYS_INLINE static void AcquireLock(std::atomic<uint64_t>* sequencePtr)
		{
			// As C#: every failed attempt pauses, a lost CAS on an even value included.
			while (true)
			{
				uint64_t currentSeq = sequencePtr->load(std::memory_order_acquire);
				if ((currentSeq & 1UL) == 0UL && sequencePtr->compare_exchange_strong(currentSeq, currentSeq + 1UL, std::memory_order_seq_cst))
				{
					// acquired even -> odd; seq_cst, as C#'s Interlocked: a full fence
					return;
				}
				_mm_pause();
			}
		}

		ALWAYS_INLINE static void ReleaseLock(std::atomic<uint64_t>* sequencePtr)
		{
			// odd -> even; seq_cst, as C#'s Interlocked.Increment: a full fence
			sequencePtr->fetch_add(1, std::memory_order_seq_cst);
		}

		ALWAYS_INLINE static void Reset(std::atomic<uint64_t>* sequencePtr)
		{
			sequencePtr->store(0UL, std::memory_order_release);
		}
	};

    class RAIISpinLock final
	{
	private:
		std::atomic<bool>& _lock;

	public:
		explicit RAIISpinLock(std::atomic<bool>& lock) : _lock(lock)
		{
			while (true)
			{
				if (!_lock.exchange(true, std::memory_order_acquire))
				{
					return;
				}

				while (_lock.load(std::memory_order_relaxed))
				{
					_mm_pause();
				}
			}
		}

		~RAIISpinLock()
		{
			_lock.store(false, std::memory_order_release);
		}

		// CRITICAL: Prevent copying and moving to avoid premature lock release
		RAIISpinLock(const RAIISpinLock&) = delete;
		RAIISpinLock& operator=(const RAIISpinLock&) = delete;
		RAIISpinLock(RAIISpinLock&&) = delete;
		RAIISpinLock& operator=(RAIISpinLock&&) = delete;
	};

} // namespace Tools