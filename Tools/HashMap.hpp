//BEGIN_FILE HFT/Tools/HashMap.hpp
#pragma once

#include <bit>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <vector>
#include "Tools.hpp"

namespace Tools
{
	// Open-addressing Robin Hood map, a port of C#'s Tools.HashMap<TKey, TValue> (Tools/Collections/HashMap.cs): the same mixed
	// hash, probing, back-shift delete and 0.80 load factor, so a key lands in the same slot on both sides. No allocation once
	// grown: Clear keeps the slots. Keys are integers (the C# map special-cases int, long and ulong the same way).
	template <typename TKey, typename TValue>
		requires std::is_integral_v<TKey>
	class HashMap
	{
	public:
		explicit HashMap(int32_t initialCapacity = 16, bool allowResize = true)
			: _allowResize(allowResize)
		{
			if (initialCapacity <= 0)
				throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'initialCapacity')");
			Allocate(static_cast<int32_t>(std::bit_ceil(static_cast<uint32_t>(initialCapacity < 4 ? 4 : initialCapacity))));
		}

		int32_t Count() const { return _count; }
		int32_t Capacity() const { return _cap; }

		bool TryAdd(TKey key, const TValue& value)
		{
			if (_count + 1 > _resizeThreshold)
				ResizeOrFail();
			int32_t finalIndex;
			return InsertOrUpdate(key, value, ComputeMixedHash(key), /*updateIfExists*/ false, finalIndex);
		}

		void AddOrUpdate(TKey key, const TValue& value)
		{
			if (_count + 1 > _resizeThreshold)
				ResizeOrFail();
			int32_t finalIndex;
			InsertOrUpdate(key, value, ComputeMixedHash(key), /*updateIfExists*/ true, finalIndex);
		}

		bool TryGetValue(TKey key, TValue& value) const
		{
			int32_t index = FindIndex(key, ComputeMixedHash(key));
			if (index < 0)
				return false;
			value = _values[static_cast<size_t>(index)];
			return true;
		}

		bool ContainsKey(TKey key) const
		{
			return FindIndex(key, ComputeMixedHash(key)) >= 0;
		}

		// C#'s indexer get: the value, or throws when the key is absent.
		const TValue& operator[](TKey key) const
		{
			int32_t index = FindIndex(key, ComputeMixedHash(key));
			if (index < 0)
				throw std::out_of_range("The given key was not present in the dictionary.");   // C#'s KeyNotFoundException
			return _values[static_cast<size_t>(index)];
		}

		bool TryRemove(TKey key, TValue& removed)
		{
			int32_t index = FindIndex(key, ComputeMixedHash(key));
			if (index < 0)
				return false;
			removed = _values[static_cast<size_t>(index)];
			BackshiftDelete(index);
			_count--;
			return true;
		}

		// The value's slot, added as TValue{} when absent. Valid until the next insert or remove on this map.
		TValue& GetOrAddRef(TKey key, bool& found)
		{
			if (_count + 1 > _resizeThreshold)
				ResizeOrFail();
			int32_t mixedHash = ComputeMixedHash(key);
			int32_t index = FindIndex(key, mixedHash);
			if (index >= 0)
			{
				found = true;
				return _values[static_cast<size_t>(index)];
			}
			if (_count + 1 > _resizeThreshold)
				ResizeOrFail();
			InsertOrUpdate(key, TValue{}, mixedHash, /*updateIfExists*/ false, index);
			found = false;
			return _values[static_cast<size_t>(index)];
		}

		// The value's slot, or nullptr when absent (C#'s TryGetValueRef with its NullRef).
		TValue* TryGetValueRef(TKey key)
		{
			int32_t index = FindIndex(key, ComputeMixedHash(key));
			return index >= 0 ? &_values[static_cast<size_t>(index)] : nullptr;
		}

		void Clear()
		{
			std::fill(_hashes.begin(), _hashes.end(), -1);
			_count = 0;
		}

		// Every key, in slot order, into keys (cleared first; its capacity is kept, so a reused vector allocates nothing).
		void CopyKeys(std::vector<TKey>& keys) const
		{
			keys.clear();
			for (int32_t i = 0; i < _cap; i++)
				if (_hashes[static_cast<size_t>(i)] >= 0)
					keys.push_back(_keys[static_cast<size_t>(i)]);
		}

	private:
		static int32_t MixHash(int32_t h)
		{
			// Why uint32_t: C#'s unchecked int arithmetic wraps, which is undefined for a signed int in C++
			uint32_t u = static_cast<uint32_t>(h);
			u ^= u >> 16;
			u *= static_cast<uint32_t>(-2048144789);
			u ^= u >> 13;
			u *= static_cast<uint32_t>(-1028477387);
			u ^= u >> 16;
			return static_cast<int32_t>(u & 0x7FFFFFFFu);
		}

		static int32_t ComputeMixedHash(TKey key)
		{
			if constexpr (sizeof(TKey) == 8)
			{
				uint64_t v = static_cast<uint64_t>(key);
				// C#: (int)(v ^ (v >> 32)); for long the shift is arithmetic
				uint64_t shifted = std::is_signed_v<TKey> ? static_cast<uint64_t>(static_cast<int64_t>(key) >> 32) : (v >> 32);
				return MixHash(static_cast<int32_t>(static_cast<uint32_t>(v ^ shifted)));
			}
			else
				return MixHash(static_cast<int32_t>(key));
		}

		static constexpr float MaxLoad = 0.80f;

		std::vector<TKey> _keys;
		std::vector<TValue> _values;
		std::vector<int32_t> _hashes;   // -1 empty, >= 0 occupied
		int32_t _count = 0;
		int32_t _hashMask = 0;
		int32_t _cap = 0;
		int32_t _resizeThreshold = 0;
		bool _allowResize;

		void Allocate(int32_t capacity)
		{
			_keys.assign(static_cast<size_t>(capacity), TKey{});
			_values.assign(static_cast<size_t>(capacity), TValue{});
			_hashes.assign(static_cast<size_t>(capacity), -1);
			_cap = capacity;
			_hashMask = capacity - 1;
			_resizeThreshold = Tools::SaturatingCast<int32_t>(static_cast<float>(capacity) * MaxLoad);
			_count = 0;
		}

		// Robin Hood insert; finalIndex is where the caller's key landed, not the last displaced one.
		bool InsertOrUpdate(TKey key, TValue value, int32_t mixedHash, bool updateIfExists, int32_t& finalIndex)
		{
			int32_t mask = _hashMask;
			int32_t index = mixedHash & mask;
			int32_t dist = 0;
			TKey currKey = key;
			TValue currVal = value;
			int32_t currHash = mixedHash;
			int32_t insertionIndex = -1;

			while (true)
			{
				size_t slot = static_cast<size_t>(index);
				int32_t slotHash = _hashes[slot];
				if (slotHash == -1)
				{
					_keys[slot] = currKey;
					_values[slot] = currVal;
					_hashes[slot] = currHash;
					_count++;
					finalIndex = insertionIndex == -1 ? index : insertionIndex;
					return true;
				}
				if (insertionIndex == -1 && slotHash == currHash && _keys[slot] == currKey)
				{
					if (updateIfExists)
						_values[slot] = currVal;
					finalIndex = index;
					return false;
				}
				int32_t probeDist = (index - (slotHash & mask)) & mask;
				if (probeDist < dist)
				{
					std::swap(_keys[slot], currKey);
					std::swap(_values[slot], currVal);
					std::swap(_hashes[slot], currHash);
					dist = probeDist;
					if (insertionIndex == -1)
						insertionIndex = index;
				}
				index = (index + 1) & mask;
				dist++;
			}
		}

		int32_t FindIndex(TKey key, int32_t mixedHash) const
		{
			int32_t mask = _hashMask;
			int32_t index = mixedHash & mask;
			int32_t dist = 0;
			while (true)
			{
				int32_t slotHash = _hashes[static_cast<size_t>(index)];
				if (slotHash == -1)
					return -1;
				if (slotHash == mixedHash && _keys[static_cast<size_t>(index)] == key)
					return index;
				int32_t probeDist = (index - (slotHash & mask)) & mask;
				if (probeDist < dist)
					return -1;
				index = (index + 1) & mask;
				dist++;
			}
		}

		void BackshiftDelete(int32_t startIndex)
		{
			int32_t mask = _hashMask;
			int32_t index = startIndex;
			int32_t next = (index + 1) & mask;
			while (true)
			{
				int32_t slotHash = _hashes[static_cast<size_t>(next)];
				if (slotHash == -1)
					break;
				int32_t ideal = slotHash & mask;
				if (((next - ideal) & mask) == 0)
					break;
				_keys[static_cast<size_t>(index)] = _keys[static_cast<size_t>(next)];
				_values[static_cast<size_t>(index)] = _values[static_cast<size_t>(next)];
				_hashes[static_cast<size_t>(index)] = slotHash;
				index = next;
				next = (next + 1) & mask;
			}
			_hashes[static_cast<size_t>(index)] = -1;
		}

		void ResizeOrFail()
		{
			if (!_allowResize)
				throw std::runtime_error("HFT Map full");
			int32_t newCap = _cap << 1;
			if (newCap > (1 << 29))
				throw std::bad_alloc();
			ResizeTo(newCap);
		}

		void ResizeTo(int32_t newCapacity)
		{
			std::vector<TKey> oldKeys = std::move(_keys);
			std::vector<TValue> oldValues = std::move(_values);
			std::vector<int32_t> oldHashes = std::move(_hashes);
			int32_t oldCap = _cap;
			int32_t count = _count;
			Allocate(newCapacity);
			_count = count;

			for (int32_t i = 0; i < oldCap; i++)
			{
				if (oldHashes[static_cast<size_t>(i)] < 0)
					continue;
				TKey k = oldKeys[static_cast<size_t>(i)];
				TValue v = oldValues[static_cast<size_t>(i)];
				int32_t h = oldHashes[static_cast<size_t>(i)];
				int32_t index = h & _hashMask;
				int32_t dist = 0;
				while (true)
				{
					size_t slot = static_cast<size_t>(index);
					if (_hashes[slot] == -1)
					{
						_keys[slot] = k;
						_values[slot] = v;
						_hashes[slot] = h;
						break;
					}
					int32_t probe = (index - (_hashes[slot] & _hashMask)) & _hashMask;
					if (probe < dist)
					{
						std::swap(_keys[slot], k);
						std::swap(_values[slot], v);
						std::swap(_hashes[slot], h);
						dist = probe;
					}
					index = (index + 1) & _hashMask;
					dist++;
				}
			}
		}
	};
}
//END_FILE HFT/Tools/HashMap.hpp
