#pragma once

#include <cstdint>
#include <string>
#include "Bitset.hpp"
#include "Json.hpp"
#include "Timestamp.hpp"
#include "Tools.hpp"

namespace Execution
{
    struct OrderId;

    // This class is not thread-safe. Only one thread should ever use it.
    class OrderIdAllocator
    {
    public:

        // --- Configuration ---
        // 64-bit id layout (low -> high): localArrayIndex 6 | positionId 18 | clientId 6 | isManual 1 | isServerPosition 1 | generation 32
        // These bit widths are the wire contract with the C# implementation - change them in lockstep.
        static constexpr int32_t LocalArrayIndexBits = 6;
        static constexpr int32_t PositionBits = 18;
        static constexpr int32_t ClientBits = 6;
        static constexpr int32_t GenerationBits = 32;
        static constexpr int32_t MaxOrdersPerPosition = 1 << LocalArrayIndexBits;   // 64: an algo position's largest order block, and every manual client's
        static constexpr int32_t DefaultOrdersPerPosition = 8;                      // the order block of a position whose strategy asked for no number
        static constexpr int32_t MaxPositionsCapacity = 1 << PositionBits;          // 262,144: what an order id can name, per pool
        static constexpr int32_t MaxClientId = (1 << ClientBits) - 1;               // 63
        static constexpr int32_t ManualOrderRowsCapacity = (MaxClientId + 1) * MaxOrdersPerPosition;   // 4,096: every client id's block of manual orders

        // The ServerStrategy: the StrategyId of every order a server workspace sends. It is a RESERVED clientId:
        // ServerContext::Connect pre-sets bit 0 in ClientIds, so AllocateClientId never hands it to a connecting client. It
        // holds no strategy position: its book is the server's own, less every strategy's (see Spec.md "Two pools of positions").
        static constexpr int32_t ServerStrategyId = 0;

        // The generation a process started at this UTC time counts from: milliseconds since Sunday 00:00 UTC, times 4, plus 1.
        static constexpr uint64_t GetFirstGeneration(Tools::Timestamp utcNow)
        {
            constexpr int64_t millisecondsPerDay = 86'400'000;
            int64_t milliseconds = utcNow.NanosSinceEpoch / 1'000'000;
            int64_t days = milliseconds / millisecondsPerDay;
            int64_t dayOfWeek = (days + 4) % 7;   // 1970-01-01 was a Thursday; Sunday is 0
            return static_cast<uint64_t>(milliseconds - (days - dayOfWeek) * millisecondsPerDay) * 4ULL + 1ULL;
        }

    private:

        // 0 marks a template: a process started later in the week starts above every generation an earlier one used, unless it created
        // over 4,000 orders a second since its start (see Spec.md "Order ids").
        inline static uint64_t s_generation = GetFirstGeneration(Tools::Timestamp::UtcNow());

        OrderIdAllocator() = delete;

    public:

        // Pure slot/generation allocation: the position, the client and IsManual are already inside orderId (stamped by
        // Client::Create / packed by the caller). This method only assigns LocalArrayIndex + Generation, from the first
        // orderRowCount slots; identity validation is the caller's job. On exhaustion the template is left intact, so the rejection
        // can still report which position the create was for.
        static bool TryAllocate(Tools::Bitset64& isOrderActive, int32_t orderRowCount, OrderId& orderId); // defined below OrderId
    };

#pragma pack(push, 1)
    // Typed view over the packed 64-bit order id. ClientOrderId is the raw value; the rest is decoded from it: the order's slot, the
    // position it trades (a strategy's, or the server's own when IsServerPosition), who sent it and whether by hand. Which
    // instrument and strategy that position is, the position's row says: Context::GetInstrumentId and GetStrategyId (see Spec.md "Order ids").
    // Generation 0 marks a template: a position and a sender, not yet an order. Client::Create stamps the slot and the generation.
    // C#-property-style accessors: get = Field(), set = Field(value); setters return *this for chaining.
    // Implicit conversions to/from uint64_t keep the raw-u64 ecosystem (comparisons, ordering, dictionary keys) compiling; ordering
    // by raw value == allocation order, because Generation occupies the top 32 bits.
    struct OrderId
    {
        uint64_t ClientOrderId = 0;

    private:
        static constexpr int32_t s_positionShift = OrderIdAllocator::LocalArrayIndexBits;
        static constexpr int32_t s_clientShift = s_positionShift + OrderIdAllocator::PositionBits;
        static constexpr int32_t s_isManualShift = s_clientShift + OrderIdAllocator::ClientBits;
        static constexpr int32_t s_isServerPositionShift = s_isManualShift + 1;
        static constexpr int32_t s_generationShift = s_isServerPositionShift + 1;
        static_assert(s_generationShift + OrderIdAllocator::GenerationBits == 64);

        // Each mask is in place, as C#'s
        static constexpr uint64_t s_localArrayIndexMask = (1ULL << OrderIdAllocator::LocalArrayIndexBits) - 1ULL;
        static constexpr uint64_t s_positionMask = ((1ULL << OrderIdAllocator::PositionBits) - 1ULL) << s_positionShift;
        static constexpr uint64_t s_clientMask = ((1ULL << OrderIdAllocator::ClientBits) - 1ULL) << s_clientShift;
        static constexpr uint64_t s_generationMask = ((1ULL << OrderIdAllocator::GenerationBits) - 1ULL) << s_generationShift;

        // A value wider than its field wraps within the field only
        ALWAYS_INLINE OrderId& SetField(uint64_t mask, int32_t shift, uint32_t value)
        {
            ClientOrderId = (ClientOrderId & ~mask) | ((static_cast<uint64_t>(value) << shift) & mask);
            return *this;
        }

    public:
        OrderId() = default;
        constexpr OrderId(uint64_t value) : ClientOrderId(value) {}
        constexpr operator uint64_t() const { return ClientOrderId; }

        // --- Getters ---

        // The order's slot in its block of rows: its position's, or its client's for a manual order.
        ALWAYS_INLINE int32_t LocalArrayIndex() const { return static_cast<int32_t>(ClientOrderId & s_localArrayIndexMask); }

        // A StrategyPositionId, or a ServerPositionId when IsServerPosition.
        ALWAYS_INLINE int32_t PositionId() const { return static_cast<int32_t>((ClientOrderId & s_positionMask) >> s_positionShift); }

        // Who sent it: an algo's own strategy, or the GUI's client for a manual order.
        ALWAYS_INLINE int32_t ClientId() const { return static_cast<int32_t>((ClientOrderId & s_clientMask) >> s_clientShift); }

        ALWAYS_INLINE bool IsManual() const { return ((ClientOrderId >> s_isManualShift) & 1ULL) != 0; }

        // The server's own position: a server workspace's orders.
        ALWAYS_INLINE bool IsServerPosition() const { return ((ClientOrderId >> s_isServerPositionShift) & 1ULL) != 0; }

        ALWAYS_INLINE uint32_t Generation() const { return static_cast<uint32_t>(ClientOrderId >> s_generationShift); }

        // --- Setters ---

        ALWAYS_INLINE OrderId& LocalArrayIndex(int32_t localArrayIndex) { return SetField(s_localArrayIndexMask, 0, static_cast<uint32_t>(localArrayIndex)); }
        ALWAYS_INLINE OrderId& PositionId(int32_t positionId) { return SetField(s_positionMask, s_positionShift, static_cast<uint32_t>(positionId)); }
        ALWAYS_INLINE OrderId& ClientId(int32_t clientId) { return SetField(s_clientMask, s_clientShift, static_cast<uint32_t>(clientId)); }
        ALWAYS_INLINE OrderId& IsManual(bool isManual) { return SetField(1ULL << s_isManualShift, s_isManualShift, isManual ? 1U : 0U); }
        ALWAYS_INLINE OrderId& IsServerPosition(bool isServerPosition) { return SetField(1ULL << s_isServerPositionShift, s_isServerPositionShift, isServerPosition ? 1U : 0U); }
        ALWAYS_INLINE OrderId& Generation(uint32_t generation) { return SetField(s_generationMask, s_generationShift, generation); }

        // --- Derived ---

        ALWAYS_INLINE bool IsAlgoOrder() const { return !IsManual(); }

        // True when both ids name one position.
        ALWAYS_INLINE bool IsSamePosition(OrderId other) const { return ((ClientOrderId ^ other.ClientOrderId) & (s_positionMask | 1ULL << s_isServerPositionShift)) == 0; }

        // True when both ids name one order, whichever position each books to: a spread's leg fill carries its order's id with the leg's position in it.
        ALWAYS_INLINE bool IsSameOrder(OrderId other) const { return ((ClientOrderId ^ other.ClientOrderId) & ~s_positionMask) == 0; }

        // This order's id booked to one leg's position: what a spread's leg fill carries.
        ALWAYS_INLINE OrderId NewLegOrderId(int32_t legPositionId) const { return OrderId(*this).PositionId(legPositionId); }

        std::string ToString() const
        {
            return Tools::Json::Serialize(*this);
        }

        // Reads/writes as a JSON object, like every other struct in the project. ClientOrderId is the source
        // of truth on read; the decoded fields are emitted for readability and ignored on read (no-op
        // setters). Lambda getters (not &T::Field) because the accessors are get/set-overloaded. ClientOrderId
        // comes last because C# writes a struct's properties before its fields.
        struct glaze
        {
            using T = OrderId;
            static constexpr auto value = glz::object(
                "LocalArrayIndex",  glz::custom<[](T&, int32_t) {},  [](const auto& o) { return o.LocalArrayIndex(); }>,
                "PositionId",       glz::custom<[](T&, int32_t) {},  [](const auto& o) { return o.PositionId(); }>,
                "ClientId",         glz::custom<[](T&, int32_t) {},  [](const auto& o) { return o.ClientId(); }>,
                "IsManual",         glz::custom<[](T&, bool) {},     [](const auto& o) { return o.IsManual(); }>,
                "IsServerPosition", glz::custom<[](T&, bool) {},     [](const auto& o) { return o.IsServerPosition(); }>,
                "Generation",       glz::custom<[](T&, uint32_t) {}, [](const auto& o) { return o.Generation(); }>,
                "ClientOrderId", &T::ClientOrderId
            );
        };
    };
#pragma pack(pop)

    static_assert(sizeof(OrderId) == 8, "OrderId must be 8 bytes");
    static_assert(Tools::PlainOldData<OrderId>, "OrderId must be unmanaged");

    ALWAYS_INLINE bool OrderIdAllocator::TryAllocate(Tools::Bitset64& isOrderActive, int32_t orderRowCount, OrderId& orderId)
    {
        int32_t localArrayIndex = isOrderActive.LowestClear();
        if (static_cast<uint32_t>(localArrayIndex) >= static_cast<uint32_t>(orderRowCount))   // Why unsigned: LowestClear is -1 when all 64 are taken
            return false;

        isOrderActive.Set(localArrayIndex);
        orderId.LocalArrayIndex(localArrayIndex);
        orderId.Generation(static_cast<uint32_t>(s_generation++));
        return true;
    }
}
