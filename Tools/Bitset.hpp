#pragma once

#include <atomic>
#include <concepts>
#include <cstdint>
#include <bit>
#include <limits>
#include <glaze/core/common.hpp>
#include <string>
#include <sstream>
#include <immintrin.h>

namespace Tools
{
    /// A fixed-width bitset over one unsigned integer: Bitset64, Bitset32, Bitset16 and Bitset8 are its four widths, named once
    /// below, as C#'s Bitset<T> and its global aliases in HFT.targets. Hot path: every member is a few instructions, no allocation
    /// (ToString and ToBitString excepted, which are cold). Share one across threads only through the Atomic members.
    template <typename T>
        requires std::unsigned_integral<T> && (!std::same_as<T, bool>)
    class Bitset
    {
    private:
        alignas(sizeof(T)) T _bits;

        // Every T result is cast back: a 16- or 8-bit operand is promoted to int, so ~ and << would otherwise leave T's width.
        static constexpr T AllBits = std::numeric_limits<T>::max();
        static constexpr int32_t BitLength = static_cast<int32_t>(sizeof(T) * 8);

    public:

        // ─────────────────────────────────────────────────────────────────────────
        // Construction
        // ─────────────────────────────────────────────────────────────────────────

        Bitset() : _bits(0)
        {
        }

        Bitset(T initial) : _bits(initial)
        {
        }

        T Raw() const
        {
            return _bits;
        }

        /// The number of bits: 64, 32, 16 or 8.
        int32_t Length() const
        {
            return BitLength;
        }

        void Raw(T value)
        {
            _bits = value;
        }

        // A bare JSON number, as C#'s BitsetJsonConverter<T> reads and writes it.
        struct glaze
        {
            static constexpr auto value = &Bitset::_bits;
        };

        // ─────────────────────────────────────────────────────────────────────────
        // Bit access
        // ─────────────────────────────────────────────────────────────────────────

        // Every shift by an index masks it to 0..Length-1, as C#'s T.One << index does (index & 63 for 64 bits, & 15 for 16):
        // 64 is bit 0 of a Bitset64, -1 its bit 63. Unmasked it would be undefined behaviour.
        static constexpr T Bit(int32_t index)
        {
            return static_cast<T>(T{1} << (index & (BitLength - 1)));
        }

        bool operator[](int32_t index) const
        {
            return (_bits & Bit(index)) != 0;
        }

        // ─────────────────────────────────────────────────────────────────────────
        // Mutations
        // ─────────────────────────────────────────────────────────────────────────

        T AtomicLoad() const
        {
            return std::atomic_ref<T>(const_cast<T&>(_bits)).load(std::memory_order_acquire);
        }

        // C# Interlocked.Or/And for 64 and 32 bits, a compare-exchange loop for 16 and 8 (Interlocked has no narrower Or); either
        // way one atomic read-modify-write with a full fence, which std::atomic_ref's fetch_or/fetch_and is at every width.
        void AtomicSet(int32_t index)
        {
            std::atomic_ref<T>(_bits).fetch_or(Bit(index), std::memory_order_seq_cst);
        }

        void AtomicClear(int32_t index)
        {
            std::atomic_ref<T>(_bits).fetch_and(static_cast<T>(~Bit(index)), std::memory_order_seq_cst);
        }

        void Set(int32_t index)
        {
            _bits |= Bit(index);
        }

        void Clear(int32_t index)
        {
            _bits &= static_cast<T>(~Bit(index));
        }

        // Moves a set bit: when fromIndex is set it is cleared and toIndex set; otherwise nothing changes.
        void Replace(int32_t fromIndex, int32_t toIndex)
        {
            T fromBit = Bit(fromIndex);
            if ((_bits & fromBit) == 0)
                return;
            _bits = static_cast<T>((_bits & static_cast<T>(~fromBit)) | Bit(toIndex));
        }

        void Toggle(int32_t index)
        {
            _bits ^= Bit(index);
        }

        void SetAll()
        {
            _bits = AllBits;
        }

        void ClearAll()
        {
            _bits = 0;
        }

        void Fill(bool value)
        {
            _bits = value ? AllBits : T{0};
        }

        // ─────────────────────────────────────────────────────────────────────────
        // Properties
        // ─────────────────────────────────────────────────────────────────────────

        int32_t Count() const
        {
            return static_cast<int32_t>(std::popcount(_bits));
        }

        bool IsEmpty() const
        {
            return _bits == 0;
        }

        bool IsFull() const
        {
            return _bits == AllBits;
        }

        /// <summary>Lowest set bit index or −1 if empty.</summary>
        int32_t LowestSet() const
        {
            return _bits == 0 ? -1 : static_cast<int32_t>(std::countr_zero(_bits));
        }

        /// <summary>Highest set bit index or −1 if empty.</summary>
        int32_t HighestSet() const
        {
            return _bits == 0 ? -1 : BitLength - 1 - static_cast<int32_t>(std::countl_zero(_bits));
        }

        int32_t HighestClear() const
        {
            T inverted = static_cast<T>(~_bits);

            if (inverted == 0)
                return -1;

            return BitLength - 1 - static_cast<int32_t>(std::countl_zero(inverted));
        }

        int32_t LowestClear() const
        {
            T inverted = static_cast<T>(~_bits);

            if (inverted == 0)
                return -1;

            return static_cast<int32_t>(std::countr_zero(inverted));
        }

        // ─────────────────────────────────────────────────────────────────────────
        // Scanning / selection
        // ─────────────────────────────────────────────────────────────────────────

        void ClearAbove(int32_t maxIndexInclusive)
        {
            if (maxIndexInclusive >= BitLength - 1)
                return;

            if (maxIndexInclusive < 0)
            {
                _bits = 0;
                return;
            }

            T keepMask = static_cast<T>((T{1} << (maxIndexInclusive + 1)) - 1);
            _bits &= keepMask;
        }

        // C#'s, except that from and to are clamped to 0..Length-1: C# shifts by them unclamped (an accepted difference; the only
        // caller passes 0..63)
        static T MaskBetween(int32_t from, int32_t to)
        {
            if (from < 0)
                from = 0;

            if (to >= BitLength - 1)
                to = BitLength - 1;

            T upToTo = (to == BitLength - 1) ? AllBits : static_cast<T>((T{1} << (to + 1)) - 1);
            T fromOn = (from == 0) ? AllBits : static_cast<T>(~static_cast<T>((T{1} << from) - 1));

            return (from <= to) ? static_cast<T>(upToTo & fromOn) : static_cast<T>(fromOn | upToTo);
        }

        void ClearOutside(int32_t from, int32_t to)
        {
            T keepMask = MaskBetween(from, to);
            _bits &= keepMask;
        }

        void ClearBelow(int32_t minIndexInclusive)
        {
            if (minIndexInclusive <= 0)
                return;

            if (minIndexInclusive >= BitLength)
            {
                _bits = 0;
                return;
            }

            _bits &= static_cast<T>(~static_cast<T>((T{1} << minIndexInclusive) - 1));
        }

        int32_t FirstSet(int32_t from) const
        {
            if (from < 0 || from >= BitLength) return -1;
            T shifted = static_cast<T>(_bits >> from);
            return shifted == 0 ? -1 : from + static_cast<int32_t>(std::countr_zero(shifted));
        }

        Bitset RotateRight(int32_t count) const
        {
            return Bitset(std::rotr(_bits, count));
        }

        bool TryPopLowest(int32_t& index)
        {
            T b = _bits;
            if (b == 0) { index = -1; return false; }

            index = static_cast<int32_t>(std::countr_zero(b));
            _bits = static_cast<T>(b & (b - 1));
            return true;
        }

        bool TryPopHighest(int32_t& index)
        {
            T b = _bits;
            if (b == 0) { index = -1; return false; }

            index = BitLength - 1 - static_cast<int32_t>(std::countl_zero(b));
            _bits &= static_cast<T>(~Bit(index));
            return true;
        }

        // One pdep: the 64-bit form for 64 bits, the 32-bit form for the narrower widths, zero-extended, as C#.
        int32_t GetNthSetBit(int32_t n) const
        {
            if constexpr (sizeof(T) == 8)
                return static_cast<int32_t>(std::countr_zero(_pdep_u64(Bit(n), _bits)));
            else
                return static_cast<int32_t>(std::countr_zero(_pdep_u32(1U << (n & 31), static_cast<uint32_t>(_bits))));
        }

        // ─────────────────────────────────────────────────────────────────────────
        // Relations and operators
        // ─────────────────────────────────────────────────────────────────────────

        bool Overlaps(Bitset other) const { return (_bits & other._bits) != 0; }

        /// A copy with the bit at index set, for a set of enum values: Bitset64().With((int)Commodity::Corn).With((int)Commodity::Wheat).
        Bitset With(int32_t index) const { return Bitset(static_cast<T>(_bits | Bit(index))); }

        /// True when the set is empty (a filter's "any") or holds the bit at index.
        bool IsEmptyOrContains(int32_t index) const { return _bits == 0 || (_bits & Bit(index)) != 0; }

        /// True when the set is empty (a filter's "any") or shares a bit with other.
        bool IsEmptyOrOverlaps(Bitset other) const { return _bits == 0 || (_bits & other._bits) != 0; }

        bool IsSubsetOf(Bitset other) const { return (_bits & static_cast<T>(~other._bits)) == 0; }
        bool IsSupersetOf(Bitset other) const { return other.IsSubsetOf(*this); }

        Bitset operator&(Bitset b) const { return Bitset(static_cast<T>(_bits & b._bits)); }
        Bitset operator|(Bitset b) const { return Bitset(static_cast<T>(_bits | b._bits)); }
        Bitset operator^(Bitset b) const { return Bitset(static_cast<T>(_bits ^ b._bits)); }
        Bitset operator~() const { return Bitset(static_cast<T>(~_bits)); }
        bool operator==(Bitset b) const { return _bits == b._bits; }
        bool operator!=(Bitset b) const { return _bits != b._bits; }

        // ─────────────────────────────────────────────────────────────────────────
        // Enumeration
        // ─────────────────────────────────────────────────────────────────────────

        class Enumerator
        {
        private:
            T _remaining;
            int32_t _current;

        public:
            Enumerator(T bits) : _remaining(bits), _current(-1)
            {
                if (_remaining != 0)
                {
                    _current = static_cast<int32_t>(std::countr_zero(_remaining));
                }
            }

            // End iterator state
            Enumerator() : _remaining(0), _current(-1)
            {
            }

            int32_t operator*() const { return _current; }

            Enumerator& operator++()
            {
                if (_remaining != 0)
                {
                    // Clear the bit we just visited
                    _remaining = static_cast<T>(_remaining & (_remaining - 1));

                    if (_remaining != 0)
                    {
                        _current = static_cast<int32_t>(std::countr_zero(_remaining));
                    }
                    else
                    {
                        _current = -1;
                    }
                }
                return *this;
            }

            bool operator!=(const Enumerator& other) const
            {
                return _current != other._current;
            }
        };

        Enumerator begin() const { return Enumerator(_bits); }
        Enumerator end() const { return Enumerator(); }

        // ─────────────────────────────────────────────────────────────────────────
        // ToString
        // ─────────────────────────────────────────────────────────────────────────

        std::string ToString() const
        {
            T b = _bits;
            if (b == 0) return "[]";

            std::stringstream sb;
            sb << "[ ";

            bool first = true;
            while (b != 0)
            {
                int32_t i = static_cast<int32_t>(std::countr_zero(b));
                b = static_cast<T>(b & (b - 1));

                if (!first) sb << ", ";
                sb << i;
                first = false;
            }

            sb << " ]";
            return sb.str();
        }

        std::string ToBitString() const
        {
            std::stringstream sb;
            sb << '|';
            for (int32_t i = 0; i < BitLength; i++)
            {
                sb << ' ';
                sb << (((_bits >> i) & 1U) != 0U ? '1' : '0');
                sb << " |";
            }
            return sb.str();
        }
    };

    using Bitset64 = Bitset<uint64_t>;
    using Bitset32 = Bitset<uint32_t>;
    using Bitset16 = Bitset<uint16_t>;
    using Bitset8 = Bitset<uint8_t>;

    static_assert(sizeof(Bitset64) == 8 && alignof(Bitset64) == 8);
    static_assert(sizeof(Bitset32) == 4 && sizeof(Bitset16) == 2 && sizeof(Bitset8) == 1);
}
