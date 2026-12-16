#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <span>
#include <stdexcept>
#include <string>
#include "Memory.hpp"
#include "Tools.hpp"

namespace Socket
{
    enum class ReadStatus : uint8_t
    {
        New = 0,   // Data read successfully and is newer than last observed.
        Old = 1,   // Data read successfully but is stale.
        Empty = 2, // No data available.
        Closed = 3 // Channel is closed.
    };

    // Wire-format codec for the seqlock-protected slot and ring channels. Owns the Header64
    // layout, the magic / wrap-marker constants, and the publish/observe sequence protocol
    // shared with the C# client (Socket/Protocol.cs). Pure framing - no mapping, no I/O.
    class Protocol
    {
    public:
        static constexpr uint64_t s_ringWrapMarker = UINT64_MAX;
        static constexpr uint64_t s_magic = 0x4846542148465421ULL;

        static constexpr int32_t CacheLine = 64;
        static constexpr int32_t HeaderLength = CacheLine;

        struct alignas(CacheLine) Header64
        {
            std::atomic<uint64_t> Sequence; 
            std::atomic<uint64_t> Magic; 
            int32_t Length;
            int32_t ObjectType;
        };

        static_assert(sizeof(std::atomic<uint64_t>) == 8 && std::atomic<uint64_t>::is_always_lock_free);
        static_assert(sizeof(Header64) == 64);
        static_assert(offsetof(Header64, Magic) == 8);
        static_assert(offsetof(Header64, Length) == 16);
        static_assert(offsetof(Header64, ObjectType) == 20);

        static inline int32_t GetAlignedEntryLength(int32_t valueLength)
        {
            return (HeaderLength + valueLength + (CacheLine - 1)) & ~(CacheLine - 1);   // in int, as C#'s
        }

        template <typename T> requires Tools::PlainOldData<T>
        static inline T* GetValuePointer(uint8_t* slotPtr)
        {
            return reinterpret_cast<T*>(slotPtr + HeaderLength);
        }

        static inline bool IsThisNewerThan(uint64_t current, uint64_t other)
        {
            return current > other;
        }

        static inline bool IsWriteInProgress(uint64_t sequence)
        {
            return (sequence & 1ULL) != 0ULL;
        }

        // Resolves a cursor to the header the next entry lives at: bad magic or the wrap marker means
        // the writer moved on to start. One redirect rule, shared by the read, skip and probe paths.
        // The reference matters - the redirect has to reach the caller, because the length read and the
        // pointer advanced from must come from the same resolved header.
        static inline uint64_t ReadRingSeq(Header64*& srcHdr, uint8_t* start)
        {
            uint64_t seq = srcHdr->Sequence.load(std::memory_order_acquire);
            uint64_t magic = srcHdr->Magic.load(std::memory_order_acquire);
            if (magic != s_magic || seq == s_ringWrapMarker) [[unlikely]]
            {
                srcHdr = reinterpret_cast<Header64*>(start);
                seq = srcHdr->Sequence.load(std::memory_order_acquire);
            }
            return seq;
        }

        // -------- Lock primitives (slot path) --------

        static inline void AcquireLock(Header64* hdr)
        {
            uint64_t seq = hdr->Sequence.load(std::memory_order_acquire);
            hdr->Sequence.store(seq + 1ULL, std::memory_order_release);
        }

        static inline void ReleaseLock(Header64* hdr)
        {
            uint64_t seq = hdr->Sequence.load(std::memory_order_acquire);
            hdr->Sequence.store(seq + 1ULL, std::memory_order_release);
        }

        static inline uint64_t ReadSequence(Header64* hdr)
        {
            return hdr->Sequence.load(std::memory_order_acquire);
        }

        // -------- Frame stamp (slot path) --------

        // Writes the frame (Magic, Length) of a slot that lacks it; the Sequence is never touched, so an unwritten slot still reads
        // Empty and a live slot's lock counter does not move. Constant values: concurrent stampers and writers cannot disagree.
        static inline void Stamp(Header64* hdr, int32_t length)
        {
            if (hdr->Magic.load(std::memory_order_acquire) == s_magic && hdr->Length == length)
                return;
            hdr->Length = length;
            hdr->Magic.store(s_magic, std::memory_order_release);
        }

        // -------- Slot Write --------

        template <typename T> requires Tools::PlainOldData<T>
        static void Write(const T& obj, Header64* dstHdr, int32_t dstLen)
        {
            const uint8_t* srcObj = reinterpret_cast<const uint8_t*>(&obj);
            Write(srcObj, static_cast<int32_t>(sizeof(T)), dstHdr, dstLen);
        }

        static void Write(const uint8_t* srcObj, int32_t srcObjLen, Header64* dstHdr, int32_t dstLen)
        {
            // 1. Validate Available Space
            if (dstLen < HeaderLength)
                throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'dstLen')");

            uint8_t* dstObj = reinterpret_cast<uint8_t*>(dstHdr) + HeaderLength;
            int32_t dstObjLen = dstLen - HeaderLength;

            uint64_t seq = dstHdr->Sequence.load(std::memory_order_acquire);

            // 2. Acquire: even -> odd
            dstHdr->Sequence.store(seq + 1ULL, std::memory_order_release);

            // 3. Header metadata + payload copy
            dstHdr->Magic.store(s_magic, std::memory_order_release);
            dstHdr->Length = srcObjLen;
            Copy(srcObj, srcObjLen, dstObj, dstObjLen);

            // 4. Release: odd -> even (publish)
            dstHdr->Sequence.store(seq + 2ULL, std::memory_order_release);
        }

        // -------- Recovery Write (dead-client slot) --------

        template <typename T> requires Tools::PlainOldData<T>
        static void RecoveryWrite(const T& obj, Header64* dstHdr, int32_t dstLen)
        {
            RecoveryWrite(reinterpret_cast<const uint8_t*>(&obj), static_cast<int32_t>(sizeof(T)), dstHdr, dstLen);
        }

        // Like Write() but re-bases the seqlock instead of assuming an even start: a writer that died
        // mid-write can leave the sequence ODD. For recovering a slot whose original writer (a client
        // process) is confirmed dead - see Server.TryCloseOutOrders. evenBase = next even >= seq+1, so the
        // copy window is always odd (a concurrent reader sees odd -> retries, never tears) and the
        // published value is even and strictly greater than any prior publish (readers observe it New).
        static void RecoveryWrite(const uint8_t* srcObj, int32_t srcObjLen, Header64* dstHdr, int32_t dstLen)
        {
            if (dstLen < HeaderLength)
                throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'dstLen')");

            uint8_t* dstObj = reinterpret_cast<uint8_t*>(dstHdr) + HeaderLength;
            int32_t dstObjLen = dstLen - HeaderLength;

            // evenBase = next even >= seq+1: seq+1 when seq is odd (crash mid-write), seq when even.
            uint64_t seq = dstHdr->Sequence.load(std::memory_order_acquire);
            uint64_t evenBase = (seq + 1ULL) & ~1ULL;

            dstHdr->Sequence.store(evenBase + 1ULL, std::memory_order_release); // odd: write in progress
            dstHdr->Magic.store(s_magic, std::memory_order_release);
            dstHdr->Length = srcObjLen;
            Copy(srcObj, srcObjLen, dstObj, dstObjLen);
            dstHdr->Sequence.store(evenBase + 2ULL, std::memory_order_release); // even: published, > old
        }

        // -------- Slot Read --------

        static ReadStatus TryRead(Header64* srcHdr, std::span<uint8_t> dstObj, std::span<const uint8_t>& rdstObj, uint64_t& lastEvenSeq)
        {
            int32_t srcObjLen = 0;
            ReadStatus status = TryRead(srcHdr, dstObj.data(), static_cast<int32_t>(dstObj.size()), srcObjLen, lastEvenSeq);
            rdstObj = std::span<const uint8_t>(dstObj.data(), static_cast<size_t>(srcObjLen));
            return status;
        }

        template <typename T> requires Tools::PlainOldData<T>
        static ReadStatus TryRead(Header64* srcHdr, T& obj, uint64_t& lastEvenSeq)
        {
            int32_t sizeOfT = static_cast<int32_t>(sizeof(T));
            int32_t srcObjLen = 0;
            ReadStatus status = TryRead(srcHdr, reinterpret_cast<uint8_t*>(&obj), sizeOfT, srcObjLen, lastEvenSeq);

            if ((status == ReadStatus::New || status == ReadStatus::Old) && srcObjLen < sizeOfT)
                throw std::runtime_error("Size mismatch: " + Tools::GetTypeName<T>() + " (" + std::to_string(sizeOfT) + "b) > data (" + std::to_string(srcObjLen) + "b).");

            return status;
        }

        static ReadStatus TryRead(Header64* srcHdr, uint8_t* dstObj, int32_t dstObjLen, int32_t& srcObjLen, uint64_t& lastEvenSeq)
        {
            uint8_t* srcObj = reinterpret_cast<uint8_t*>(srcHdr) + HeaderLength;

            auto readSeq = [&]() -> uint64_t
            {
                uint64_t seq = srcHdr->Sequence.load(std::memory_order_acquire);
                uint64_t magic = srcHdr->Magic.load(std::memory_order_acquire);

                if (magic != s_magic) [[unlikely]]
                    return 0ULL;
                
                return seq;
            };

            while (true)
            {
                // 1. Read Initial Sequence
                uint64_t seq1 = readSeq();

                // 2. Check if empty
                if (seq1 == 0ULL)
                {
                    srcObjLen = 0;
                    return ReadStatus::Empty;
                }

                // 3. Spin if Write is in progress (Odd sequence)
                if (IsWriteInProgress(seq1))
                {
                    _mm_pause();
                    continue;
                }

                srcObjLen = srcHdr->Length;

                // 4. Pre-Copy Validation
                uint64_t seq2 = srcHdr->Sequence.load(std::memory_order_acquire);
                if (seq1 != seq2)
                    continue;

                // 5. Copy Payload Optimistically
                Copy(srcObj, srcObjLen, dstObj, dstObjLen);
                std::atomic_thread_fence(std::memory_order_acquire);
                
                // 6. Post-Copy Validation
                seq2 = srcHdr->Sequence.load(std::memory_order_acquire);
                if (seq1 == seq2)
                {
                    // 7. Commit and return status
                    if (IsThisNewerThan(seq2, lastEvenSeq))
                    {
                        lastEvenSeq = seq2;
                        return ReadStatus::New;
                    }
                    return ReadStatus::Old;
                }
            }
        }

        // -------- Ring Write --------

        static void WriteToRing(std::span<const uint8_t> srcObj, uint8_t*& dst, uint8_t* start, uint8_t* end, uint64_t& writerSeqEven)
        {
            WriteToRing(srcObj.data(), static_cast<int32_t>(srcObj.size()), dst, start, end, writerSeqEven);
        }

        template <typename T> requires Tools::PlainOldData<T>
        static void WriteToRing(const T& obj, uint8_t*& dst, uint8_t* start, uint8_t* end, uint64_t& writerSeqEven)
        {
            WriteToRing(reinterpret_cast<const uint8_t*>(&obj), static_cast<int32_t>(sizeof(T)), dst, start, end, writerSeqEven);
        }

        static void WriteToRing(const uint8_t* srcObj, int32_t srcObjLen, uint8_t*& dst, uint8_t* start, uint8_t* end, uint64_t& writerSeqEven)
        {
            // 1. Check ring alignment
            if (((uintptr_t)start & 63) != 0 || ((uintptr_t)end & 63) != 0)
                throw std::runtime_error("Ring alignment error.");

            auto writeSeq = [](Header64* hdr, uint64_t seq) -> void
            {
                hdr->Magic.store(s_magic, std::memory_order_release);
                hdr->Sequence.store(seq, std::memory_order_release);
            };

            // 2. Calculate Required Space
            int32_t ringSize = static_cast<int32_t>(end - start);
            int32_t alignedEntryLength = GetAlignedEntryLength(srcObjLen);

            if (alignedEntryLength >= ringSize)
                throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'ringSize')");

            int32_t remaining = static_cast<int32_t>(end - dst);
            int32_t require = alignedEntryLength + HeaderLength;

            // 3. Handle Ring Buffer Wrap-Around (if space is short)
            if (remaining < require)
            {
                // 3a. Pre-zero sequence at new start to mark it as empty
                Header64* nextStartHdr = reinterpret_cast<Header64*>(start + alignedEntryLength);
                writeSeq(nextStartHdr, 0ULL);

                // 3b. Write actual data payload at the start of the ring
                WriteToRing(srcObj, srcObjLen, reinterpret_cast<Header64*>(start), ringSize, writerSeqEven);

                // 3c. Stamp the wrap marker at the previous tail
                Header64* currentHdr = reinterpret_cast<Header64*>(dst);
                writeSeq(currentHdr, s_ringWrapMarker);

                dst = start + alignedEntryLength;
                return;
            }

            // 4. Handle Linear Write
            uint8_t* nextPos = dst + alignedEntryLength;
            
            // 4a. Pre-zero next sequence block
            Header64* nextHdr = reinterpret_cast<Header64*>(nextPos);
            writeSeq(nextHdr, 0ULL);

            // 4b. Write actual payload
            WriteToRing(srcObj, srcObjLen, reinterpret_cast<Header64*>(dst), remaining, writerSeqEven);

            // 4c. Advance pointer
            dst = nextPos;
            if (dst == end)
                dst = start;
        }

    private:
        static void WriteToRing(const uint8_t* srcObj, int32_t srcObjLen, Header64* dstHdr, int32_t dstLen, uint64_t& writerSeq)
        {
            // 1. Validate Available Space
            if (dstLen < HeaderLength)
                throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'dstLen')");

            uint8_t* dstObj = reinterpret_cast<uint8_t*>(dstHdr) + HeaderLength;
            int32_t dstObjLen = dstLen - HeaderLength;

            // 2. Acquire: even -> odd. Source of truth is the writer's monotonic cursor.
            dstHdr->Sequence.store(writerSeq + 1ULL, std::memory_order_release);

            // 3. Header metadata + payload copy
            dstHdr->Magic.store(s_magic, std::memory_order_release);
            dstHdr->Length = srcObjLen;
            Copy(srcObj, srcObjLen, dstObj, dstObjLen);

            // 4. Release: odd -> even (publish). Advance the caller's cursor.
            writerSeq += 2ULL;
            dstHdr->Sequence.store(writerSeq, std::memory_order_release);
        }

    public:
        // -------- Ring Read --------

        static ReadStatus TryReadFromRing(uint8_t*& src, uint8_t* start, uint8_t* end, std::span<uint8_t> dstObj, std::span<const uint8_t>& rdstObj, uint64_t& lastReadEvenSeq)
        {
            int32_t srcObjLen = 0;
            ReadStatus status = TryReadFromRing(src, start, end, dstObj.data(), static_cast<int32_t>(dstObj.size()), srcObjLen, lastReadEvenSeq);
            rdstObj = std::span<const uint8_t>(dstObj.data(), static_cast<size_t>(srcObjLen));
            return status;
        }

        static ReadStatus TryReadFromRing(uint8_t*& src, uint8_t* start, uint8_t* end, uint8_t* dstObj, int32_t dstObjLen, int32_t& srcObjLen, uint64_t& lastReadEvenSeq)
        {
            if (((uintptr_t)start & 63) != 0 || ((uintptr_t)end & 63) != 0)
                throw std::runtime_error("Ring alignment error.");

            Header64* srcHdr = reinterpret_cast<Header64*>(src);

            while (true)
            {
                // 1. Initial Read of Sequence
                uint64_t seq0 = ReadRingSeq(srcHdr, start);

                // 2. Spin while Writer is Active
                while (IsWriteInProgress(seq0))
                {
                    _mm_pause();
                    seq0 = ReadRingSeq(srcHdr, start);
                }

                // 3. Bail early if Stale or Empty
                if (!IsThisNewerThan(seq0, lastReadEvenSeq))
                {
                    srcObjLen = 0;
                    return ReadStatus::Empty;
                }

                int32_t len = srcHdr->Length;

                // 4. Pre-Copy Validation
                uint64_t seq1 = ReadRingSeq(srcHdr, start);
                if (seq0 != seq1)
                    continue;

                // 5. Copy Data Optimistically
                Copy(reinterpret_cast<uint8_t*>(srcHdr) + HeaderLength, len, dstObj, dstObjLen);
                std::atomic_thread_fence(std::memory_order_acquire);

                // 6. Post-Copy Validation
                uint64_t seq2 = ReadRingSeq(srcHdr, start);
                if (seq0 != seq2)
                    continue;

                // 7. Commit Read and Advance Pointers
                lastReadEvenSeq = seq0;
                srcObjLen = len;

                src = reinterpret_cast<uint8_t*>(srcHdr);
                src += GetAlignedEntryLength(srcObjLen);

                if (src == end)
                    src = start;

                return ReadStatus::New;
            }
        }

        // -------- Ring Skip --------

        // Walks the cursor to the writer's head without copying, so it needs no buffer and never writes
        // to the ring (a listener mapped to the same region is undisturbed). Used by Recover() when a
        // socket attaches to a ring already in use: the writer resumes the existing sequence space
        // instead of restarting at 0 (a restart makes everything it publishes read as stale to a reader
        // parked higher - permanently), and the reader parks at the head instead of replaying a backlog.
        static void SkipRing(uint8_t*& src, uint8_t* start, uint8_t* end, uint64_t& lastReadEvenSeq)
        {
            if (((uintptr_t)start & 63) != 0 || ((uintptr_t)end & 63) != 0)
                throw std::runtime_error("Ring alignment error.");

            const int32_t ringSize = static_cast<int32_t>(end - start);

            while (true)
            {
                // 1. Resolve Cursor (loop-local, so length and advance share one header)
                Header64* srcHdr = reinterpret_cast<Header64*>(src);
                uint64_t seq = ReadRingSeq(srcHdr, start);

                // 2. Stop at the Head. Deliberately no spin, unlike TryReadFromRing: a writer that died
                //    mid-write leaves an odd sequence nobody will ever complete, and crash recovery is
                //    precisely when that exists. Spinning there would hang forever.
                if (IsWriteInProgress(seq) || !IsThisNewerThan(seq, lastReadEvenSeq))
                    return;

                int32_t len = srcHdr->Length;

                // 3. Validation: a writer touching this settled entry means we reached the head
                if (seq != srcHdr->Sequence.load(std::memory_order_acquire))
                    return;

                // 4. Range-check the Length. TryReadFromRing gets this bound for free from Copy(); with
                //    no copy here a torn header would walk us out of the ring.
                if (len < 0 || len > ringSize)
                    return;

                int32_t alignedEntryLength = GetAlignedEntryLength(len);
                if (alignedEntryLength > static_cast<int32_t>(end - reinterpret_cast<uint8_t*>(srcHdr)))
                    return;

                // 5. Commit Skip and Advance Pointers. Sequences rise strictly by 2, so a full lap
                //    always meets an entry that is no longer newer - this terminates.
                lastReadEvenSeq = seq;

                src = reinterpret_cast<uint8_t*>(srcHdr) + alignedEntryLength;
                if (src == end)
                    src = start;
            }
        }

        // -------- Status probes --------

        // Bad magic is not an entry (uninitialised, or never written), so it probes Empty like a zero
        // sequence does. Must match TryRead's readSeq: the probe is the logging server's scheduling
        // signal, and either direction of disagreement is permanent because neither side ever advances.
        static ReadStatus GetReadStatus(Header64* srcHdr, uint64_t lastEvenSeq)
        {
            uint64_t seq = srcHdr->Sequence.load(std::memory_order_acquire);
            uint64_t magic = srcHdr->Magic.load(std::memory_order_acquire);

            if (magic != s_magic || seq == 0ULL)
                return ReadStatus::Empty;

            return IsThisNewerThan(seq, lastEvenSeq) ? ReadStatus::New : ReadStatus::Old;
        }

        // Must resolve the cursor exactly as the read path does, or probe and read disagree about
        // where the next entry is - and neither ever advances to correct it.
        static ReadStatus GetReadStatusFromRing(Header64* srcHdr, uint8_t* start, uint8_t* end, uint64_t lastEvenSeq)
        {
            if (((uintptr_t)start & 63) != 0 || ((uintptr_t)end & 63) != 0)
                throw std::runtime_error("Ring alignment error.");

            ReadRingSeq(srcHdr, start);   // resolves srcHdr; GetReadStatus re-reads the sequence

            return GetReadStatus(srcHdr, lastEvenSeq) == ReadStatus::New ? ReadStatus::New : ReadStatus::Empty;
        }

        // -------- Internal --------

    private:
        static inline void Copy(const uint8_t* srcObj, int32_t srcObjLen, uint8_t* dstObj, int32_t dstObjLen)
        {
            if (srcObjLen > dstObjLen || srcObjLen < 0) [[unlikely]]
                throw std::out_of_range("Protocol.Copy Failed (Parameter 'dstObjLen')");
            std::memcpy(dstObj, srcObj, static_cast<size_t>(srcObjLen));
        }
    };
}