#pragma once

#include <bit>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>
#include "Tools.hpp"

namespace Tools
{
    /// A set of small ids (instrument ids) of any capacity, walked in id order: a Bitset64 for more than 64 ids. Three levels of 64-bit
    /// words, each bit of a level saying whether the word below it has any, so a walk of a few ids among thousands reads a few words.
    /// One thread only. Hot path: a client's changed books, every pass; allocates in its constructor only. C# Tools/Collections/IdSet.cs.
    class IdSet
    {
    public:
        static constexpr int32_t s_maximumCapacity = 64 * 64 * 64;   // 262,144: one top word

    private:
        std::vector<uint64_t> _idWords;        // bit id % 64 of word id / 64: the id is in the set
        std::vector<uint64_t> _summaryWords;   // bit w % 64 of word w / 64: _idWords[w] is not 0
        uint64_t _topWord = 0;                 // bit s: _summaryWords[s] is not 0

        static int32_t ThrowIfCapacityOutOfRange(int32_t capacity)
        {
            if (static_cast<uint32_t>(capacity) - 1U >= static_cast<uint32_t>(s_maximumCapacity))
                throw std::out_of_range("IdSet.IdSet: " + std::to_string(capacity) + ", must be 1 to " + std::to_string(s_maximumCapacity) + " (Parameter 'capacity')");
            return capacity;
        }

        // C#'s arrays check their bounds: an id past the capacity throws rather than writing past the words.
        ALWAYS_INLINE size_t GetWordIndex(int32_t id) const
        {
            size_t wordIndex = static_cast<size_t>(static_cast<uint32_t>(id >> 6));
            if (wordIndex >= _idWords.size()) [[unlikely]]
                throw std::out_of_range("Index was outside the bounds of the array.");
            return wordIndex;
        }

    public:
        explicit IdSet(int32_t capacity)
            : _idWords(static_cast<size_t>((ThrowIfCapacityOutOfRange(capacity) + 63) >> 6)), _summaryWords((_idWords.size() + 63) >> 6)
        {
        }

        bool IsEmpty() const { return _topWord == 0; }

        /// True when the id is in the set; false for an id past its capacity.
        ALWAYS_INLINE bool operator[](int32_t id) const
        {
            size_t wordIndex = static_cast<size_t>(static_cast<uint32_t>(id >> 6));
            return wordIndex < _idWords.size() && ((_idWords[wordIndex] >> (id & 63)) & 1ULL) != 0;
        }

        /// True when the set is empty, which a filter reads as "any", or holds the id.
        bool IsEmptyOrContains(int32_t id) const { return IsEmpty() || (*this)[id]; }

        ALWAYS_INLINE void Set(int32_t id)
        {
            size_t wordIndex = GetWordIndex(id);
            size_t summaryIndex = wordIndex >> 6;
            _idWords[wordIndex] |= 1ULL << (id & 63);
            _summaryWords[summaryIndex] |= 1ULL << (wordIndex & 63);
            _topWord |= 1ULL << summaryIndex;
        }

        ALWAYS_INLINE void Clear(int32_t id)
        {
            size_t wordIndex = GetWordIndex(id);
            size_t summaryIndex = wordIndex >> 6;
            if ((_idWords[wordIndex] &= ~(1ULL << (id & 63))) != 0)
                return;
            if ((_summaryWords[summaryIndex] &= ~(1ULL << (wordIndex & 63))) != 0)
                return;
            _topWord &= ~(1ULL << summaryIndex);
        }

        /// Empties the set, touching only the words in use.
        void ClearAll()
        {
            while (_topWord != 0)
            {
                size_t summaryIndex = static_cast<size_t>(std::countr_zero(_topWord));
                for (uint64_t summaryWord = _summaryWords[summaryIndex]; summaryWord != 0; summaryWord &= summaryWord - 1)
                    _idWords[(summaryIndex << 6) + static_cast<size_t>(std::countr_zero(summaryWord))] = 0;
                _summaryWords[summaryIndex] = 0;
                _topWord &= _topWord - 1;
            }
        }

        /// Walks the ids in order. The id just returned may be cleared during the walk; an id set during it may or may not be seen.
        class IdSetEnumerator
        {
        private:
            const IdSet* _idSet = nullptr;
            uint64_t _topWord = 0;       // what is left to walk of each level
            uint64_t _summaryWord = 0;
            uint64_t _idWord = 0;
            size_t _summaryIndex = 0;
            size_t _wordIndex = 0;
            int32_t _current = -1;       // -1: past the last id

        public:
            IdSetEnumerator() = default;

            explicit IdSetEnumerator(const IdSet& idSet) : _idSet(&idSet), _topWord(idSet._topWord) { ++*this; }

            int32_t operator*() const { return _current; }

            IdSetEnumerator& operator++()
            {
                while (_idWord == 0)
                {
                    while (_summaryWord == 0)
                    {
                        if (_topWord == 0)
                        {
                            _current = -1;
                            return *this;
                        }
                        _summaryIndex = static_cast<size_t>(std::countr_zero(_topWord));
                        _topWord &= _topWord - 1;
                        _summaryWord = _idSet->_summaryWords[_summaryIndex];
                    }
                    _wordIndex = (_summaryIndex << 6) + static_cast<size_t>(std::countr_zero(_summaryWord));
                    _summaryWord &= _summaryWord - 1;
                    _idWord = _idSet->_idWords[_wordIndex];
                }
                _current = static_cast<int32_t>((_wordIndex << 6) + static_cast<size_t>(std::countr_zero(_idWord)));
                _idWord &= _idWord - 1;
                return *this;
            }

            bool operator!=(const IdSetEnumerator& other) const { return _current != other._current; }
        };

        IdSetEnumerator begin() const { return IdSetEnumerator(*this); }
        IdSetEnumerator end() const { return IdSetEnumerator(); }
    };
}
