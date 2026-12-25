# Patch log

Newest first. Each entry says what changed, why, and what it broke or unblocked.

---

## A create only on its own position and never over another order's row; no subscribe inside a market-data callback (report 2026-10-12 §55, C# 5f9aa20, additions to P96 and P97)

On branch `position-ids` only, as the entry below. No layout change.

- `Provider/Position.hpp`: an algo's new order takes its sender's own position, whatever id it was built from. Before, S2 sending
  from an id of S1's was refused, and the refusal stopped S1.
- `Provider/RiskLayer.hpp`, `Provider/Server.hpp`, `Execution/Order.hpp` (`OrderRowNotOwned`): a slot past the position's rows is refused,
  and a create refused over its row writes nothing in it; the sender gets the reject alone. Before, it took over another strategy's
  live order, whose next fill threw and was not booked.
- `Provider/Client.hpp`: `GetInstrument` for a new contract throws inside a market-data callback. Before, it read the shared ring on, over
  the message being handled, and crashed. **Breaks:** a strategy that rolls inside a book or trade callback must do it from a timer.

---

## Positions have ids of their own, order rows belong to positions, one market-data ring per product group (report 2026-10-12 §54, C# f097416 P96 P97 P98, lockstep L22)

On branch `position-ids` only: it merges to main at the L22 cutover, with CME's side.

- `Execution/OrderIdAllocator.hpp`: an order id is `localArrayIndex 6 | positionId 18 | clientId 6 | isManual 1 |
  isServerPosition 1 | generation 32`. StrategyId, InstrumentId, GlobalIndex, IsAllocated and NoInstrumentId are gone: the
  position's row says the instrument and strategy (`Context::GetInstrumentId`, `GetStrategyId`).
- `Execution/Order.hpp`, `Provider/Allocate.hpp`, `Data/Instrument.hpp`: `PositionHeader`, `ServerHeader` (321 bytes, capacities and
  counts), `AllocatePosition` (360 bytes) and the four controls, `MarketDataChannelId`, `ProductGroupId` as int16.
- `Provider/Context.hpp`: two pools of positions, the server's and the strategies'; manual and algo order rows; the server's
  allocation of positions and order rows; `ResetStrategyPositions`. `DirectoriesRoot` can be set at startup, as C#'s.
- `Provider/Server.hpp`: `LoadAllocatedPositions`, `SavePosition` and the `AllocatePosition` event; close-out by block; one ring per
  product group and channel. The ServerStrategy has no rows and no socket.
- `Provider/Client.hpp`, `Position.hpp`: `GetPosition(instrumentId, orderRowCount = 8)`; order slots and acked seqs on the position;
  one ring reader per product group. `Tools/IdSet.hpp` is new.
- **Breaks:** every process that maps the server's memory, CME's adapter, and position files written before the cutover (a
  strategy's file needs its last line written again with a top-level `ServerName`).

---

## AlgoState is 128 bytes, and holds the position's order slots (report 2026-10-12 §53, C# 7d9eee4 P95, lockstep L21)

- `Execution/Order.hpp`: `AlgoState` is two cache lines: `Header` @0, `IsOrderActive` @8 (`Bitset64`), 48 reserved, `Timestamp`
  @64, `ReasonsByBehaviour` @72 (14 × `Bitset32`, was 16 × `Bitset64`). `AlgoBehaviour` at most 14, `AlgoBehaviourReason` at most
  32; values unchanged. JSON gains `IsOrderActive`; `ReasonsByBehaviour` has 14 entries.
- `Provider/Position.hpp`: the order slots live in the client's copy of the row; Create and Done store them into the row in
  place (one aligned 8-byte store). `SetBehaviour` and `IsBehaviourActive` are on `Position`, as C#.
- **Breaks:** the `<server>/AlgoStates` entry goes from 256 to 192 bytes. The C++ server and every C# process that maps it deploy
  together (L21), on fresh shared memory.

---

## Bitset<T>: Bitset64, Bitset32, Bitset16 and Bitset8 are one template's widths (report 2026-10-12 §52, C# 6973364 P94)

- `Tools/Bitset.hpp`: `template <typename T> class Bitset` over an unsigned integer, with every member `Bitset64` had;
  `Bitset64`/`32`/`16`/`8` are `using` aliases for `Bitset<uint64_t/uint32_t/uint16_t/uint8_t>`, as C#'s global aliases.
  The index masks to the width, as C#'s `T.One << index`; GetNthSetBit uses 64-bit pdep, else 32-bit, as C#.
- `Bitset64` is still one `uint64_t`, 8 bytes, 8-aligned: no row, wire or shared-memory change. Nothing uses a narrow width yet.
- **Breaks:** nothing; code naming `Tools::Bitset64` compiles unchanged (CME's default and test targets build).

---

## PositionOrderTarget reference and remaining quantity; ControlRiskLimit.FromRiskLimit (report 2026-10-12 §51, C# 4d6733a P93)

- `Execution/Order.hpp`: `PositionOrderTarget::GetRemainingQuantity` and `TryGetReferenceTicks`, as C#; `IsReached` goes through
  `GetRemainingQuantity`. No behaviour change.
- `Provider/Allocate.hpp`: `ControlRiskLimit::FromRiskLimit`, as C#.
- **Breaks:** nothing; additions only.

---

## The calendar check names its environment's CalendarPublisher (report 2026-10-12 §50, C# a1a2365 P92)

- `Provider/Context.hpp`: `ThrowIfCalendarNotRunning` gives C#'s new text (Production for CME_Production, NewRelease for
  CME_NewRelease) and throws `std::logic_error`, as C#'s InvalidOperationException.
- **Breaks:** nothing; CME doesn't catch it by type or text.

---

## The audit's last C++ items; Clock::UtcNow is Clock::Now (report 2026-10-12 §49)

- `Tools/Memory.hpp`: the orphan sweep skips directories; names and constant order as C#.
- `Tools/Clock.hpp`: `Clock::UtcNow()` renamed `Clock::Now()`, as C#.
- `Execution/Order.hpp`: the `Execution::FillType` alias is gone.
- **Breaks:** code calling `Tools::Clock::UtcNow()` or `Execution::FillType`; CME calls neither.

---

## A Ctrl+C stop always exits 130; Telegram failures go to the console (report 2026-10-12 §48)

- `Tools/Application.hpp`: after a signal-started exit chain, a later `OnExit` caller never returns, so the signal thread alone
  ends the process with 128 + the signal. CmeServer's main used to race it: ILink3 saw exit status 1 on a Ctrl+C stop.
- `Tools/Telegram.hpp`: with no Logger, a delivery failure prints to the console, as C#.
- **Breaks:** nothing. After Ctrl+C, CmeServer no longer prints "CmeServer stopped." (main never returns); the exit status is
  always 130.

---

## C#'s audit, Data, Execution and Provider sections (report 2026-10-12 §47)

- Data, Execution, Provider: texts, member order, access levels, comments and small behaviours as C#. AlertManager formats
  exceptions as .NET does; Client and Position carry C#'s Latency probes; `FillType` moves to Data; `Context::GetTelegramFilePath`
  is back.
- **Breaks:** `Instrument::MarketByPriceRef` is `MarketByPrice()`, `Position::Header` is `PositionHeader`; CME uses neither.
  `Execution::FillType` stays as an alias until CME uses `Data::FillType`.

---

## C#'s audit, Tools and Socket sections (report 2026-10-12 §46)

- Tools and Socket: texts, member order, comments and small behaviours as C#. SIGQUIT and SIGTERM print C#'s lines; seqlock
  writes are seq_cst; Timestamp's `Add*` take doubles; `Types.hpp` and `ArrayList.hpp` are deleted.
- **Breaks:** nothing in CME (it builds).

---

## Telegram prints a value as C#'s ToString() does (report 2026-10-12 §45)

- `Tools/Telegram.hpp`: an enum prints its name; a type without `ToString()` prints its full type name instead of JSON.
- **Breaks:** nothing.

---

## Memory lengths are int64 (report 2026-10-12 §44)

- `Tools/Memory.hpp`, `Socket/SharedMemory.hpp`, `Socket/Socket.hpp`: region and view lengths are int64, as C#'s long.
- **Breaks:** code that stored `Memory::Length` or `SharedMemory::Length()` in an int32 no longer compiles under -Wconversion;
  CME has none.

---

## The Strategy/Scenario harness is deleted; Client.IsServerAlive and the simulation audit wipe (report 2026-10-12 §43)

- `Strategy/`: deleted; it was a C++-only toy nothing used.
- `Provider/Client.hpp`: `IsServerAlive()`, and an algo's audit folder emptied at the start of a simulation run, as C#.
- **Breaks:** CME's `CMakeLists.txt:54` must drop `Strategy` from its EXCLUDE_FROM_ALL list.

---

## Names must be ASCII; the pins report a refusal (C# `fd51fdb`, `e799857`, `3797903`, P90 and P91; report 2026-10-12 §42)

- `Tools/Tools.hpp`: `Sanitize` throws on a non-ASCII name, as C#; before, C# and C++ keyed such a name to different regions.
- `Tools/LowLatency.hpp`: `PinCurrentThreadToCore`, `PinCurrentThreadToCoreRange`, `SetThreadPriorityCritical` and
  `ApplyAffinityMask` return false, after printing why, when the OS refuses; the thread runs on.
- **Breaks:** a server, client or strategy with a non-ASCII name no longer starts (none exists).

---

## The full audit's Tools items; signals run the exit chain on an unpinned thread (report 2026-10-12 §41)

- `Tools/Application.hpp`: a signal writes to a pipe. A thread started before main reads it, runs the exit chain unpinned at
  SCHED_OTHER, then re-raises the signal: 130 on Ctrl+C, 143 on SIGTERM, as C#. A second OnExit caller waits for the chain;
  a normal return from main runs it too (atexit).
- `Tools/Latency.hpp`: the flush is clamped to MaxRecords; past 1024 nested probes it used to read past the buffer.
- LowLatency, Logger, Json, Session (CME hours), Memory, String, SeqLock, Telegram, Tools, Timestamp: texts and behaviour as C#.
- **Breaks:** CmeServer's exit code on Ctrl+C becomes 130 (was 2). `OnExit` returns void. CME's `Server/Main.cpp` must call
  `OnExit()` after its wait loop (ILink3 has). Renamed: `MutexFLock` is `MutexFlock`, `BackgroundCores` is `HouseKeepingCores`.

---

## A refused allocation is answered, and the client throws (C# `2af2b39`, P89; report 2026-10-12 §40)

- `Provider/Server.hpp`: a failed AllocateInstrument or AllocatePosition gets the request back with InstrumentId -1, then the
  exception goes on to the alert. The success reply is the last step, so a request is never answered twice.
- `Provider/Client.hpp`: GetInstrument and GetPosition throw "refused by server" on InstrumentId -1 instead of waiting forever.
- **Breaks:** nothing; the layout is unchanged.

---

## The full audit's Provider items; RootDirectoryPath is DirectoriesRoot (report 2026-10-12 §39)

- `Provider/Context.hpp`: type names and doubles in messages as .NET prints them; `Dispose` unmaps every region once, as C#;
  `RootDirectoryPath` renamed `DirectoriesRoot`; `GetTelegramFilePath` removed; access levels as C#.
- `Provider/Server.hpp`: `Dispose` disposes the context and the header box; the Unknown*Messages counters are gone; client and
  instrument files are read and appended with .NET's errors; access levels and messages as C#.
- `Provider/Client.hpp`, `RiskLayer.hpp`, `Position.hpp`, `Allocate.hpp`: access levels, `Dispose` order, the `PositionHeader`
  callback, texts as C#.
- **Breaks:** CME's `ILink3Config.hpp:40` must say `DirectoriesRoot` (ILink3 changes it). After `Server::Dispose` nothing may read
  through the server's context: its regions are unmapped.

---

## The full audit's Socket, Execution and Data items (report 2026-10-12 §38)

- `Socket`: `ServerSocket` takes each client socket once per call, null-checks it in `OpenClient`, cancels its exit action and
  stops its thread in its destructor; `GetView` and `SocketHeader` sum lengths in int64; exception texts as C#.
- `Data`: `SnapshotAsUpdate` throws instead of stopping when the levels overrun; `MarketByPrice64::IsCrossed`;
  `Quote::ClampedMicroPrice`; `ToString` texts as C#; `Instrument::InstrumentId` reads the header row; `Point` and `Pair` zeroed.
- `Execution`: `(Parameter 'x')` on the allocator messages; the rate-limit comment.
- **Breaks:** nothing in CME (it builds). Code that called `ToString` on `Quote`, `Order`, `MarketByOrder` or `InstrumentState`,
  or `Instrument::MarketByPriceCopy`/`MarketByPriceSeq`, no longer compiles; CME calls none of them.

---

## The cancel injection queue is an InProcessSocket that waits when full (C# `980b609` and `72565c1`, P87; report 2026-10-12 §37)

- `Socket/InProcessSocket.hpp`: `InProcessSocket<T>`, the sockets' seqlocked ring over private memory with `capacity + 2` entries.
  It keeps a written count and a read count: an empty read costs one load, and a full ring makes the writer sleep until the reader
  catches up.
- `Provider/Server.hpp`: the per-CoreGroup close-out cancel queue is an `InProcessSocket<OrderTarget>` with `OrdersCapacity`
  entries. The `ByteQueue` and its producer locks are gone. The CoreGroup thread can no longer take a half-written cancel.
- `Socket/Main.cpp`: `SocketTests inprocess`, a race test on private memory only: 6,000,000 values, every one read, 0 torn.
- **Breaks:** nothing.

---

## The server, not Connect, checks for the CalendarPublisher (C# `e2f1753`, P86; report 2026-10-12 §36)

- `Provider/Context.hpp`: `ServerContext::Connect` no longer calls `ThrowIfCalendarNotRunning`, and its message names
  CalendarPublisher.
- `Provider/Server.hpp`: `Server::IsCalendarRequired` (static, default true). In realtime the constructor checks before it posts
  the header.
- **Breaks:** a CmeServer configured with `IsCalendarRequired: false` must also set `Provider::Server::IsCalendarRequired`. Until
  it does, the server still refuses to start without a calendar, as it did before this change.

---

## Tools::Join and GetTypeName as C#; series file names in lower case (report 2026-10-12 §35)

- `Tools/Tools.hpp`:
  - `Join` waits at most its timeout and returns true when the thread ended (C#'s `Thread.Join(timeout)`). The old version
    detached a thread that was still being joined, and it blocked in the async future's destructor.
  - `GetTypeName` returns C#'s `Type.Name` (``SharedArray`1``); the old one cut template names apart.
- `Provider/Context.hpp`: `GetSeriesFilePath<T>(name)` returns `<name>.<type in lower case>`, as C#.
  `Provider/Server.hpp`: `NewSeries` uses it.
- **Breaks:** CmeServer's latency series files are now named `.point`, not `.Point`. Rename the existing files to keep one file
  per series.

---

## The reconciliation: C++ does what C# does (C++ audit against C# `182209f`; report 2026-10-12 §34)

- **Regions:** no per-client `MarketsByPrice` (client books live in process memory); `<server>/Latency` added; regions created in
  C#'s order (the Mirror ids). `LoadClients` keeps the record's channel lengths. Simulation empties the server folders again.
- **Client:** `GetInstrument` no longer allocates a position; `GetPosition(instrumentId)` does, and subscribes the fills-this-session
  reset to real status changes only. A strategy counts its messages and fills into message efficiency (`CMEGetWeightedMessage`,
  `Tools::Session::Contains`). `Position::TryGetQuote` is C#'s algorithm.
- **Values and JSON:** malformed values throw instead of terminating; names and enums read in any case; enums written as C#'s
  `ToString`; null doubles throw; C#'s NaN bits; saturating casts; `Bitset64` masks its index; C#'s `ReadLastLine`; C#'s `new T()`
  defaults; `TickType` is `uint8_t`; `GetNumberOfDecimalPlaces` uncapped.
- **InverseTickSize** is bit-exact with .NET decimal (2,960,795 inputs, 0 differences).
- **AlertManager and Telegram** are C#'s; Telegram reads `<server>/Telegram/<channel>.telegramconfig`.
- **Server details:** unsorted position loading, `IsGuiName` with `int.TryParse` semantics, `OnTrade` writes the whole span, C#'s
  texts and comments, `RiskLayer` `catch (...)`.
- **Breaks:**
  - CME `Tests/ServerTests.cpp:187` must call `client.GetPosition(instrumentId)`: `GetInstrument` alone no longer allocates
    the position. It still compiles.
  - A C++ strategy's `GetMarketByPrice64` is now the server's row; its own book is `GetClientMarketByPrice64`.
  - CME_NewRelease needs `Telegram/Alert.telegramconfig` to send alerts.
  - JSON lines that relied on C++'s old leniency, such as a null price, now throw.

---

## One name for the id-to-header lookup; Bitset64 filter helpers (C# `88e4170`, `182209f`; report 2026-10-12 §33)

- `Provider/Context.hpp`: `GetInstrumentHeaderByInstrumentId(instrumentId)`, now used by `ServerContext::AllocatePosition(int)`,
  `Server::OnAllocatePosition` and `Server::OnGenericTick` (`Provider/Server.hpp`). Behaviour is unchanged.
- `Tools/Bitset.hpp`: `Bitset64::With`, `IsEmptyOrContains` and `IsEmptyOrOverlaps`, as C#'s `Tools/Bitset.cs`. Tested in ToolsTests.
- Nothing ported from C43–C47 (the calendar is C# only). P86 is held until C# and CmeServer land it.
- **Breaks:** nothing.

---

## A live server refuses to start unless its Calendar is running (C# `c7d0cc4`, P85; report 2026-10-12 §32)

- `Provider/Allocate.hpp`: `CalendarHeader` (4 bytes), which Calendar.exe posts in `<server>/CalendarHeader`.
- `Provider/Context.hpp`: `ServerContext::Connect` calls `ThrowIfCalendarNotRunning` first, in realtime only. It reads the box,
  releases it, and refuses unless that process is alive.
- **Breaks:** every realtime server start, CME_NewRelease included, until Calendar.exe (C# `c7d0cc4` or later) runs first.
  Offline tests that start a realtime server must post their own pid in the box.

---

## The instrument row in two halves, tick bands per rule, 8-character product groups, the rest of the G20 (C# `94a8148`, P81-P84; report 2026-10-12 §31)

- **P83** `Data/Instrument.hpp`, `Provider/Context.hpp`, `Provider/Server.hpp`, `Provider/Client.hpp`, `Provider/RiskLayer.hpp`,
  `Strategy/Scenario.hpp`:
  - `InstrumentDefinition` (64 bytes, the row's type header @0, `ProductGroupRoot` String8 @24) and `InstrumentState` (72 bytes
    @128). Every type's row is Definition @0, its own @64, State @128 and its state @200.
  - `InstrumentHeader256` is renamed `InstrumentHeader`. The old 128-byte `InstrumentHeader` is gone: read
    `x.Definition.Y` or `x.State.Y`, and `instrument.Header().State.TickSize`.
  - `<server>/TickBands` (one 64-byte row per tick rule, created last) and `<server>/TickRules/*.tickrule`; the bands left the
    row. `Instrument::GetStepTicks` is removed.
  - `OnInstrumentHeader` takes the row read-only and publishes a copy.
- **P83** `Execution/RateLimit.hpp`: `MessageEfficiency.ProductGroupRoot` is a String8, so the row is 96 bytes.
- **P81** `Execution/Order.hpp`: `PositionOrderTarget::GetTargetPositionQuantity` and `IsReached(position, max)`.
- **P84** `Data/Currency.hpp`: INR 19 to TRY 26.
- **Also:** `AlgoBehaviourReason` RollIn and RollOut; the Databento 10001/10002 comment; the error texts of
  `Currencies.FromString` and `TickBands.FromBands`.
- **Breaks:**
  - CmeServer's build, until ILink3 moves it to `Definition` and `State`.
  - Every shared-memory reader of the old row (lockstep L20, fresh shared memory).

---

## Reduce-only switch, generic ticks and the full trading status, position orders, algo behaviours (C# `9cb016e`, `a38c7c7`, P67-P80; report 2026-10-12 §30)

- **P67** `Execution/Order.hpp`, `Provider/Context.hpp`, `Provider/RiskLayer.hpp`, `Provider/Server.hpp`:
  - `AlgoStatus` is Stopped/Live/ReduceOnly ("Paused" still loads as Stopped), with `CanAlgoTrade` and `IsAlgoReduceOnly`.
  - The RiskLayer's Reduce room refuses (`PositionNotReduced`, discarded) or clips what could grow the position.
  - The server cancels algo orders for any status but Live.
- **P68, P71** `Data/Tick.hpp`: `AggressorSide` ImpliedBuy, ImpliedSell, LegBuy and LegSell, with `GetSign`,
  `TryGetTakenSide` and `IsSeller`. `OnTrade` moves the book for Buy, Sell and the legs only.
- **P69** `Data/MarketByPrice.hpp`: `RefusedTickCount`, so `MarketByPrice64` is 668 bytes.
- **P72:** `PositionOrderTarget`, `PositionOrderState`, their regions, and `Server::OnPositionOrderTarget`.
- **P73, P80** `Data/GenericTick.hpp` (new):
  - Statuses and statistics as 64-byte generic ticks (TickType 20, `TickHeader.GenericTickType`).
  - `InstrumentHeader` gains implied matching and the price band at @67 to @75.
  - `Server::OnGenericTick` replaces `OnTradingStatusUpdate`; `Instrument::OnGenericTick` replaces `OnSettlement`.
  - HFT's own types are 100-103 (C#'s 2026-12-13 renumbering).
- **P74:** `AssetClass` on futures and options.
- **P75:** `AlgoState` and its region; `AlgoBehaviour` and `AlgoBehaviourReason`.
- **P77:** the default width is 1 << 17.
- **P79:**
  - `TradingStatus` 0-15 (3 is PreOpen); `TradingRules` per venue, which the RiskLayer asks with the order's venue.
  - Closed, PostClose and NotAvailableForTrading all end the session.
  - `ShortSaleStatus` on stocks.
- **Also:** Currency CNY and All; `ContractPeriod::FromTimestamp`.

Why: alignment with C# main. Tested side by side with C#'s own code:
- Every new record's bytes and JSON, every venue's rules for every status, and the aggressor helpers: identical. The only
  difference is the 100-103 type byte, which C# has not pushed yet.
- DataTests, ExecutionTests and ToolsTests pass, with new tests.

Breaks:
- `TickType::Settlement` and `TickType::TradingStatus` are gone, as are `Data::Settlement`, the old `TradingStatusUpdate`
  constructor, `TradingStatus::Auction`, `Server::OnTradingStatusUpdate`, `IsAlgoLive` and the unscoped `AlgoStatus`.
- The `InstrumentHeader`, `StockHeader` and `MarketByPrice64` layouts change. Deploy with C#, the Mirror and a rebuilt
  CmeServer on fresh shared memory.

---

## Instrument overhaul, fees, aggressor side, tick bands, market by price from orders (C# `2a30e15`, `f678422`, P59-P66; report 2026-10-12 §29)

- **P59, P63** `Data/Fees.hpp` (new), `Provider/Context.hpp`: each product's `<server>/Fees/<exchange> <root>.fees` (maker,
  taker and clearing fee, each per contract or in basis points), stamped on every header.
- **P60** `Execution/Order.hpp`, `Provider/Server.hpp`: `PositionHeader` is 128 bytes and banks each fill's exchange and clearing
  fees. They come out of `RealizedProfit`.
- **P61, P64** `Data/Instrument.hpp`, `Data/Symbology.hpp`, `Data/Venue.hpp` (new), `Data/Currency.hpp`:
  - The header becomes a Definition plus run-time fields. Each type has its own row (Future, Option, Stock, Perpetual, Legged),
    and Forex's is gone.
  - New: `ContractPeriod` and its names, Index and Perpetual, crypto currencies, `Venue`.
  - `SetTickSize` writes C#'s decimal inverse bit for bit.
  - `ThrowIfNotPriceable` replaces the PointValue check, and `CreateInstrument` covers every type.
- **P62** `Data/Tick.hpp`, `Data/MarketByPrice.hpp`: `Trade.AggressorSide` replaces `Direction`, in the same byte.
- **P65:** tick bands at byte 192 of every row.
- **P66** `Data/MarketByPriceFromOrders.hpp` (new): the 64-level book built from MDP3's order book. It has a template hook (no
  std::function), snapshots in parts, `Reset` and `IsValid`. `MarketByPriceByOrder` is gone, and `MarketByOrderBook` is kept.
- **Fix beyond C#:** the P66 window stays inside int32, and the window edges in `Fill` and `Refill` are 64-bit. In C# and in the
  first port, levels near both ends of int32 made `Fill` and `Refill` loop forever, or put the far end into the book as its
  best. C# has reproduced and agreed both; they are proposed in §29.
- **Fix to match C#:** a stock listing date must be exactly `yyyy-MM-dd`.

Why: alignment with C# main. Tested side by side with C#'s own code:
- Ten P66 streams of 100,000 records (five with chaos): identical after every record.
- Every name, strike, decimal inverse, row byte and JSON line for every header type: identical.
- DataTests, ExecutionTests and ToolsTests pass.

Breaks: every instrument and position row layout and every symbol name. Deploy with C#, the Mirror and a rebuilt CmeServer;
delete the position regions while the server is stopped, and rename the box's symbol-named files.

---

## Market by order in C++: `Data/MarketByOrder.hpp`, a port of C#'s `Data/MarketByOrder.cs` (report 2026-10-12 §28)

- `Data/Tick.hpp`: `TickType` 8..12, `MarketByOrderAction`, `Order` (16 bytes) and the `MarketByOrder` wire header (40 bytes), as C#'s.
- `Data/MarketByOrder.hpp`: `MarketByOrderBook` (full depth, queue order by arrival, keyed by priority id), `SideByPriceByOrder` and
  `MarketByPriceByOrder` (the queue-free aggregation to price levels), with C#'s checks, messages and hooks.
- `Tools/HashMap.hpp`: C#'s open-addressing map (no allocation once grown); `Tools::EnumName` in `Json.hpp`.
- `Data/Main.cpp`: C#'s `MarketByOrderBookTest` ported, plus every refusal, both hooks and a map fuzz.

Why: CME is to use it. Tested side by side with C#'s own code on 14 streams of 100,000 messages (5 valid, 9 with every invalid
event mixed in): identical after every message. Also identical: JSON, layout and the map's slot order. DataTests passes at -O0 and
-O3 -march=native, under bounds checking and under valgrind. Not ported: TickHistory's MBO file format, OwnOrderFilter and the
simulator. Two C# defects the test found (a wrong-price Cancel corrupts the book; ApplySnapshot loses its hooks on a throw) are
proposed in §28, and C++ matches C# until C# changes.

---

## Interop audit against C# `6ed75bc`; two C++ fixes (report 2026-10-12 §27)

- `Provider/Client.hpp`: `OpenInstrumentDataSocket` drains and copies the server's book until no message arrived during the copy,
  as C#'s `InstrumentFeed.Subscribe`. Before, a delta that arrived during the copy was applied twice and left a phantom quantity in
  the C++ strategy's book until it restarted.
- `Provider/Context.hpp`: `ClientContext::GetDirectoryPath` and `ServerContext::GetDirectoryPath` take the leaf name, as C#'s
  `Path.GetFileName`, so a full or nested name names the same folder on both sides.

The audit measured every shared layout, enum, region, ring exchange, JSON row and book stream on both sides; all match. Proposals
for C# are in §27, among them a ring-protocol defect both languages share: a writer killed inside a wrap write. That fix waits for
C#'s design, since both sides must change together.

---

## Profit is valued by PointValue; risk limit requests (C# `6ed75bc`, P57, P58, and the missed P49; report 2026-10-12 §26)

- **P57** (`Data/Instrument.hpp`, `Execution/Order.hpp`, `Provider/Context.hpp`, `Provider/Server.hpp`): `InstrumentHeader` gains
  `PointValue` @32, what a price move of 1.0 is worth in the contract's currency, and every field after `TickSize` moves by 8; still 128
  bytes. Profit goes through `UsdPointValue()` (was `UsdMultiplier()`); `Multiplier` stays the contract size. Grains, livestock and
  treasuries were 100× too big. Allocation refuses a future whose `PointValue` is not > 0.
- **P49** (missed in November): `ExchangeFee` @81 and `ClearingFee` @89 added at P57's offsets. Inert: nothing writes or reads them.
- **P58** (`Provider/Allocate.hpp`, `Provider/Context.hpp`, `Provider/Server.hpp`): `ControlType::RiskLimitRequest = 203`, the 41-byte
  `RiskLimitRequest`, a new shared array `<server>/RiskLimitRequests`. A workspace asks for limits, a workspace approves or denies; the
  server keeps one waiting ask per strategy and instrument and applies an answer only to the ask it copies.

**Wire and deploy:** every `InstrumentHeader` offset after `TickSize` moves and a shared array is added. C#, C++, CME and every
Mirror end go out together.
**For CME, blocking:** CME's secdef builder must set `PointValue`. Until it does, a CmeServer built on this refuses every future.
Where the numbers come from is the user's decision.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; the layout, the profit, the refusal and the request row pass
against a real `ServerContext` under a throwaway Simulation name. `OnRiskLimitRequest` is not run.

---

## An instrument and a position are two requests; the server loads its positions at startup (C# `f0e69e1`, P54, P55, P56, report 2026-10-12 §25)

- **P54** (`Provider/Server.hpp`): the ring message is written inside the book row's lock, on the book path and the trade path, so a
  client copying the book never holds a change whose message is not yet on the ring.
- **P55**:
  - `AllocateType::Position = 102`, the 16-byte `AllocatePosition` admin message, `OrderRejectedReason::PositionNotAllocated = 7`.
  - A new shared array, `PositionIdsByClientId`.
  - Allocating an instrument is now its id, book row, header fields, product group, ring and the two instrument sets.
  - The position, risk-limit and working-risk rows and the CoreGroup poll bit are made by `AllocatePosition`: the server's own rows
    on an instrument's first position, then the client's, then strategy 0's.
  - The order check, the transfer check and `OnClientOpened` read the position set.
  - The C++ `Client` asks for a position for every instrument it gets.
- **P56**: `Server::LoadPositions()` loads the server's own non-flat positions, then those of each stopped strategy whose last
  position line names this server. Such a strategy is given a Detached client id. The call throws after loading the rest if a file
  names an unlisted symbol. The strategy's instrument is allocated with its admin reply (C# `f0e69e1`): Logging's tap names the
  client's fill and position files from it, and without it they were written as `UnknownSymbol_<id>`.

**Wire and deploy:** a new admin message and a new shared array. The server, both Mirror ends and every client go out together. A C#
client built after P55 waits for ever on a server without it.
**For CME:** `CmeServer` must call `LoadPositions()` at startup, after the headers are published and before `Connect()`.
**Open:** a flat strategy that stays running through a server restart gets its instruments back from `LoadInstruments` but not its
position, so its orders are refused with `PositionNotAllocated` until it restarts (asked in the report).

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; the allocation rules pass against a real `ServerContext`
under a throwaway Simulation name. `LoadPositions` end to end and the admin round trip are not run.

---

## A trade moves the book; `Trade` is one message with levels (C# `ceb228c`, P53, report 2026-10-12 §24)

- `Data/Tick.hpp`: `Trade` is variable length, `[ TickHeader | Direction | LevelsCount | levels ]`, 37 + 8n bytes. The 64-byte one-price
  form is gone.
- `Data/MarketByPrice.hpp`: `MarketByPrice64::OnTrade` takes the traded lots off the resting side's levels the book holds, as one
  book update through `TrySetAsDeltas`. It refuses a trade that has no aggressor, names no held price, or is older than the book.
- `Provider/Server.hpp`: `OnTrade(trade, src)` applies the trade to the server's book under its lock, then broadcasts only the trade.
- `Provider/Client.hpp`: a `Trade` message raises `Trade(trade, bytes)`, then moves the client's own book the same way and hands the
  change on as a book delta. `Strategy/Strategy.hpp` takes the new callback signature.

**Wire:** instrument data rings. CmeServer, every C++ and C# client, and every other ring reader change together.
**Breaks the CME build:** `MDP3/BookBuilder.hpp` and `Server/CmeServer.hpp` use the old `Trade` and `OnTrade(trade)`. CME must
build one `Trade` per aggressor per matching event, with one level per price, before the event's book message.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A scratch `OnTrade` test passes on layout, both sides, the
floor at 0, the three refusals, and a client copy matching the server's book. Not run live.

---

## A dead client's rings are ended before it is closed; a connect always recovers (C# `f2f4e55`, P50, P51, report 2026-10-12 §23)

- **P50** (`Socket/Socket.hpp`): a process killed in the middle of a ring write leaves an odd sequence that never completes, and
  `TryReadFromRing` spins on it for ever. That would hang the server's CoreGroup thread on that strategy's order targets, along with every
  strategy it serves. `ServerSocket::CloseClient` now ends a dead client's rings first (`Socket::CloseForDeadPeer`, which runs
  `ReadOnlySocket::CloseForDeadWriter` on each reader). Each one walks to the head with `SkipRing` and writes a close message over the
  half-written record. Only for a dead process: a ring has one writer.
- **P51:** `OpenClient` calls `Recover()` whether or not `Persistance` is set (the server runs with it, so nothing changes). `Reset` on
  `Socket`, `ReadOnlySocket` and `WriteOnlySocket`, and `SharedMemory::Clear`, are deleted; nothing called them.

**Wire:** none; the layout hash is unchanged, so no lockstep deploy is needed. Rows the server posts at stop now reach the
`.messageefficiency` files once the C# Logging from `f2f4e55` is deployed (C36, C# only).

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A ring test against the real `Protocol` shows a reader stuck on a
torn record released with `Closed`, and a clean exit followed by a reconnect. SocketTests hangs with or without this change.

---

## `MessageEfficiency::Reset` keeps today's close after a restart before it (report 2026-10-12 §22)

- `Execution/RateLimit.hpp`: the new `TradeDate` is today's when `dateTime` is before today's `TradeTime`, else tomorrow's.
  Before, it was always tomorrow's, so a restart at Fri 2026-11-20 08:30 put the day's end at Sat 16:00. Friday's close then returned
  false, and no group posted that day's row. C# has the same three lines (`28c47c6`, their P52).

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. Replaying the production MS row through the real `Reset`
(restart Fri 08:30, then the 16:00 close) now posts.

---

## Seven more currencies; the rate array is 32 rows (asked for by CME, report 2026-10-12 §21)

- `Data::Currency` gains GBP 7, CHF 8, CAD 9, AUD 10, NZD 11, MXN 12, ZAR 13, named exactly as CME's secdef tag 15 spells them.
  CME downloads a rate for every value and had been keeping about 218 futures in these currencies out of trading.
- `Currencies::s_capacity` goes from 16 to 32: `<server>/ExchangeRates` is `double` × 32 (4096 bytes), with room for 18 more currencies.

**Wire:** the Mirror's layout hash changes, so every Mirror end deploys together, and C# needs the same names, numbers and capacity.
A server with an existing 16-row `ExchangeRates` region must have it deleted while stopped, because `CreateOrOpenShared` refuses another length.
Production has none yet.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; every name round-trips through `Currencies::FromString`.

---

## Lead-month flag; every profit figure is USD (C# `7f79988`..`e9670f1`, report 2026-10-12 P47, P48 and `cpp_alignment_report_2026-11-12_currency.md`)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §20. Nothing for C# to change.

- **P47** (`Data/Instrument.hpp`): `FutureHeader::IsFrontMonth` (1 byte after `MaturityDate`, inside the 256-byte overlay, in the JSON;
  already added in the tree when this round started). `InstrumentHeader256::IsFrontMonthOutright()` reads the Future overlay without
  `AsFuture()` (a spread is an answer, not an error), and `Instrument::IsFrontMonthOutright()` wraps it. The weighting itself
  (`CMEGetWeightedMessage`, `CanSend`/`Send`) is counting, which stays C#-only (2026-10-13 decision), so it has no C++ change.
- **P48** (WIRE: layout hash changes; Mirror ends deploy together):
  - New `Data/Currency.hpp`: `Currency` (USD 0, USc 1, JPY 2, EUR 3, CNH 4, SEK 5, NOK 6), the `ExchangeRate` file line, `Currencies::s_capacity`
    (16) and `FromString` (throws on an unknown name).
  - `InstrumentHeader::Currency` at offset 72 (reserved 56 → 55; asserted), in the JSON after `TradingStatusTimestamp`.
  - `Context`: `<server>/ExchangeRates` (`double` × 16), the `ExchangeRates` folder, `GetExchangeRateFilePath`, `GetExchangeRate(currency)`.
    `CreateInstrument` hands each instrument its currency's row.
  - `ServerContext` (write mode): seeds USD 1.0 and USc 0.01, then loads each `*.exchangerate` file's last line;
    `ThrowIfExchangeRateIsNotValid` (`!(rate > 0)`, so NaN fails) at startup and in `AllocateInstrument` before the header lock.
  - `Instrument::UsdMultiplier()` (multiplier × the live rate row); `GetValue` goes through it; `Server::OnFill` and the position transfer
    pass it to `PositionHeader::OnFill` (parameter renamed `usdMultiplier`).
  - `Position::GetProfit`: with no quote the mark is NaN and `GetProfit` gives 0 for a flat row, as C# `ff74822`.

**CME:** the header builder must set `Currency` from the catalog (a spread from its legs). Until then every instrument reads USD, so do not
allocate NIY, MNI, TPY, ECF, CNH, ENK, ESK on the C++ server yet. `IsFrontMonth` is already set by CME (`CmeServer.hpp:661`, `:695`).
The grains stay at 100× (the catalog labels them USD), as C# says; the fix belongs in the import.

Verified: HFT and CME build clean; ToolsTests, DataTests and ExecutionTests pass. The JSON harness shows 0 of 181 files differing, with `Currency` on
the header, `IsFrontMonth` on the future and three `ExchangeRate` samples. Against the real `ServerContext`, C#'s own verification
repeats exactly:
- USD/USc seed with no files;
- MNI with no JPY rate is refused and the next allocation succeeds;
- the last of two JPY lines wins (0.0064516);
- MNI's USD multiplier is 0.32258 (a tick $1.6129) and MNK's is unchanged at $2.50 a tick;
- a 2-lot MNI round turn over 100 points banks $64.516;
- an empty JPY file stops the start;
- `IsFrontMonthOutright` follows the flag.

All earlier scenario tests pass.

---

## Every ring has eight channels per direction; a region of another length is refused (C# `178e57a`+`7b5183d`, report 2026-10-12 P42-P46)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §19. One proposal for C# (the replay), one correction to the
transition plan.

The 2026-11-06 incident on the box (the ARB desk's MGC limit never applied; Crypto_Testing blind to its acks and cancelling its own
orders): Metals (CoreGroup 6) added mid-week, the server restarted, and every ring was then held by the server as five channels per
direction (from the week's `Clients` records) while every reconnecting client mapped six (from the live `CoreGroupIds`): the client's
channel 6 was the server's first reply channel, and its replies read one channel off.

- **P46** (WIRE in the sense of the ring files; `SocketHeader` unchanged):
  - `SocketChannel::ChannelLength` (one hugepage), `ChannelCount` (8) and the constant `ChannelLengths`; `AdminChannelLength`,
    `ExecutionChannelLength` and `BuildChannelLengths` are deleted. Every socket uses the constant: a client's (the server-header
    peek `ReadServerChannelLengths` is gone), the `.server` and `.audit` links, the ServerStrategy's (P41), the alert link.
  - `Server`: `_clientIdsByCoreGroupId` and `_drainAcknowledgedByCoreGroupId` are sized `ChannelCount`.
  - `Memory::CreateOrOpenShared`: only an empty file is grown; an existing file of another length throws, naming both lengths and
    the cure. Before, it grew a smaller file silently, which is how the two layouts shared one region.
  - **C++ goes one step further than C# (proposed for C#):** `Server::LoadClients` overwrites each replayed record's channel counts
    and lengths with the constant (`SocketHeader::SetChannelLengths`, new). A record written before 2026-11-07 carries the
    channels its server had then; replayed verbatim it would rebuild the old ring under the new clients. With this the week's
    `Clients` file need not be moved aside at the transition, which matters because moving it breaks the `Instruments` replay:
    every instrument record names a client id, and `AllocateInstrument(clientId, ...)` throws for a client not loaded, on both sides.
- **P42:** `ReadExecution` returns true if it read anything (the injected drain or a client message). CME's call ignores it.
- **P43 / P34:** `Context::GetLatestMarketDataTimestamp` is ported (the newest book NIC time among the context's instruments), and
  `Strategy/Scenario.hpp` takes the simulation clock from it instead of `ServerHeader.Timestamp`, which no server writes any more.
- **P44:** `Latency::Enabled` is deleted; a probe constructs as a no-op while `OnFlush` has no subscriber, and the destructor keys
  off the probe's own skipped state. The C++-only `Latency::Record` is gated the same way.
- **P45:** `ServerContext::GetClientName(clientId)`; the allocation seed uses it.

**Transition on the box, once** (as C# says, with the one correction): stop every process that maps the rings (GUIs and strategies,
the Mirror, Logging, then the server), delete the rings under `/dev/hugepages` (`HFT_Socket_*`), keep the week's `Clients` and
`Instruments` files, start again with the C# and C++ builds of this change together. Rings are 32 MB (were 20 or 24). A mixed pair
refuses the other's rings by the new check, which is the intended loud failure.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; the JSON harness shows 0 of 175 files differing. CME builds unchanged (86 targets).
Scenario tests pass, including the ServerStrategy ring (now the 32 MB layout) and, new, against the real `Memory`/`SocketHeader`:
- the constant is eight hugepages per direction, channel 1 included;
- the same length reopens a region, another length is refused with the message;
- a six-channel record replays as eight by eight.

---

## ServerStrategy gets a socket of its own (C# `704fb13`, report 2026-10-12 P41 redesigned; "house book" renamed ServerStrategy)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §18 (rewritten). One observation, no change asked.

Replaces the previous entry's design. That one had a third Logging link (`_houseBookAudit`) and `WriteToBook`; both are removed.
- **P41** (`Provider/Server.hpp`): at the end of the constructor, after `.server` and `.audit` connect, the server builds strategy 0's
  `SocketHeader`:
  - ClientName `ServerStrategyName`;
  - both directions `BuildChannelLengths(CoreGroupIds)`;
  - the server's pid, ClientId 0.

  It creates the socket Detached (`CreateDetatchedClient`) and writes the header to the `.server` link so Logging taps it, but does not call
  `OnClientAllocated` (never saved or reloaded as a client). Strategy 0's fills and rows go to its execution channel through `WriteToExecution`
  again, and `OnAllocateInstrument` sends it the `AllocateInstrument` admin reply (`WriteToAdmin(ServerStrategyId, ...)`).
- **Client walks checked:** the listener's dead-client poll and connect handling act on `Open` clients only, and `Detached` stays
  writable, so strategy 0 is never closed or closed out. Its name is refused to connecting clients (`ReservedClientName`).
- Comments: "house book" renamed "ServerStrategy" (12 places), as in C#.

Verified: HFT and CME build clean; ToolsTests, DataTests and ExecutionTests pass; the JSON harness shows 0 of 175 files differing. Against the real
`ServerSocket`, all 4 checks pass:
- the server's writes to strategy 0's CoreGroup channel and its admin reply land, and a `SocketListener` tap (what Logging opens)
  reads them;
- strategy 0 is not an open client;
- after several listener passes it is still writable.

Earlier scenario tests pass. The full server with Logging was not run end to end.

---

## The house book's fills and position rows are filed (C# `ec039c5`, report 2026-10-12 P41)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §18. Nothing for C# to change.

- **P41** (`Provider/Server.hpp`):
  - A third Logging link, `_houseBookAudit`, named `<ServerStrategyName>.audit` with `.audit`'s channel lengths. It connects and
    disposes alongside `.audit`.
  - The new `WriteToBook` sends a book's own fill and position row to this link (channel = CoreGroupId) for strategy 0, and to its
    execution channel otherwise. `OnFill` and `WriteTransferFill` use it.
  - `OnAllocateInstrument` also writes the `AllocateInstrument` record to the link's admin channel.
  - Before, strategy 0's records went to a channel nobody reads. Its position file was never written, so the house book started flat
    at every server start.

Verified: HFT and CME build clean (80 targets); ToolsTests, DataTests and ExecutionTests pass. Not run end to end: it needs a full server
with the C# Logging server, which files the new link.

---

## Position transfer moves both books under both locks (C# `d872704`, report 2026-10-12 P40 updated)

- `Server::OnControlTransferPosition` locks the from row, then the to row, applies both Transfer fills, and unlocks in reverse, so no
  reader sees one book moved and the other not. Then the new `WriteTransferFill` puts each on record (it replaces `ApplyTransferFill`).

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; the JSON harness shows 0 of 175 files differing; the P40 test passes (13 checks).

---

## Spread names keep a foreign leg's root; position transfer between books (C# `e0492b0`, report 2026-10-12 P39, P40)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §16. One observation for C#, no change asked.

- **P39** (`Data/Symbology.hpp`): `LeggedSymbology` names a leg on the spread's own root as before ("+2026-10-30"). It names a leg on
  another root by its signed weight, a space, then its own ticker or short symbol ("- ZQ 2028-04-30", "-3 5YY Oct26"); see `NewLegText`.
  `Symbology::FromString` for a spread reads a token shorter than 11 characters as a leg on another root, followed by its root and its date.
- **P40** (WIRE, lockstep with the C# desks and Logging):
  - `ControlType::TransferPosition = 202` and `Provider::ControlTransferPosition`: 32 bytes (asserted), with `Price` defaulting to NaN and
    `NewTransferFill`. `Execution::FillType::Transfer = 3`.
  - `Context::CanTransferPosition`.
  - `Server`: a `ReadExecution` case, `OnControlTransferPosition`, and `ApplyTransferFill`. Each fill goes on its book's row under the
    lock, then to its channel and the audit; never the firm's row, the RiskLayer or iLink.
  - The C++ client counts no message efficiency, so the C# client's skip has no twin.

**Before deploying P39:** a spread with a leg on another root is renamed. Move its `.risklimit`/`.position` files from the old name to
the new one, or they are not read.

Verified: HFT and CME build clean (CME has the user's `InstrumentHeader256` rename); ToolsTests, DataTests and ExecutionTests pass. The JSON harness shows 0 of 175 files
differing, with new samples: four spreads parsed from their names (two with legs on other roots, one weighted; each prints its name back
unchanged, short symbols `SR1 +Apr28 - ZQ Apr28` and `10Y +Oct26 -3 5YY Oct26`), `ControlTransferPosition` (set, and the default with NaN)
and a Transfer fill. Against the real `ServerContext`, all 13 `CanTransferPosition` checks pass:
- part of the position, the whole of it, too much, the wrong side, zero, no price, the same book, a book without the instrument;
- a live algo, and the same algo after the master pauses it;
- an unallocated book throws, as in C#;
- applied, the transfer leaves 6/4 with the firm's row untouched, and both fills are Transfer with one FillId and are not algo orders.

`Server::OnControlTransferPosition` itself was not run end to end.

---

## MarketByPrice64::Quantity (C# `6d670b0`..`9cc8fe2`, report 2026-10-12 C27, C28)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §15. Nothing for C# to change.

- `Data::MarketByPrice64::Quantity()` = `Bids.Quantity() + Asks.Quantity()`, as C#'s new `MarketByPrice64.Quantity`.
- C27 (the Local Mirror's single 100 ms publish cadence, the desk relay) and C28 (the phone app, `Memory.IsInProcess`, and the
  ARM64/Android guards in `Pause`, `ProcessId.IsAlive`, `Application`, `FileSystemPath.OSType`, `Platform.Name`) are C#-only.
  `IsProcessAlive(getpid())` is already true on Linux, so C#'s self-check needs no C++ twin.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass; the JSON harness shows 0 of 161 files differing against C# `9cc8fe2`.
(The scratchpad C# clone again came out of the pull with 78 working-tree files deleted; restored from the commit.)

---

## The server keeps an exchange message's NIC stamp; dead rate-limit code deleted (C# `460f8ed`, report 2026-10-12 P37, P38, C26)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §14. Nothing for C# to change.

- **P37** (`Execution/RateLimit.hpp`): `SessionRateLimit` and `RollingRateLimit::CanSendOrder` are deleted (nothing called them);
  `TrySendOrder` and `GetCount` are unchanged.
- **P38** (`Provider/Server.hpp`): the `Clock::UtcNow()` stores into `OrderHeader.NicTimestamp` are deleted in `OnOrderState`,
  `OnOrderRejected`, and `OnFill` (the state and each fill). The server's own refusal in `OnOrderTarget` is stamped right after
  `NewOrderRejected`, so a refused Create's Done (built from the reject) takes it too. The stamps on what the server makes
  itself (InFlight state, injected and pause cancels, close-out cancels, position rows) are unchanged.
- **C26:** C#-only; it relies on P22, already ported.

**CME arrival stamps: done in CME (corrected 2026-10-30).** When this entry was written the gateway did not yet set
`FramedMessage::NicTimestamp`. CME's tree now does: `MarketSegmentGateway::LogRecv` sets the hardware stamp, else the receive time;
`InstrumentRouter::MakeHeader` stamps every header with it; CME's own router refusal builds a fresh header. Verified read-only in `~/cpp/CME`.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass, and the JSON harness shows 0 of 161 files differing. The handshake, pid and
P24–P33 scenario tests pass. The stamp paths were not run end to end (they need a full server with the CME router).

---

## 256-byte instrument rows, in-flight session refusals, one session rule, no per-tick header write (C# `89e13d1`+`d7f8ea6`, report 2026-10-12 P33-P36, C22-C25)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §13. Nothing for C# to change.

- **P33** (WIRE, lockstep L14, fresh shared memory):
  - `Data::InstrumentHeader` is 128 bytes: `Tools::Timestamp TradingStatusTimestamp` at 64, then 56 reserved bytes (in the JSON, last).
  - `InstrumentHeader128` is renamed `InstrumentHeader256` (256-byte union, `Raw[256]`), as in C#. `FutureHeader`/`ForexHeader` fields
    start at 128, and `LeggedHeader` is 192 bytes (asserted).
  - `Server::OnTradingStatusUpdate` writes the time, then the status with a release store, and only when the status changes.
  - New `OrderRejectedReason::NotInSessionInFlight = 47`, added to the discard mask, which becomes `0x0100FF0000000000`.
  - `RiskLayer::GetNotInSessionReason` returns 47 within `NotInSessionInFlightWindow` (1 s) of the change.
  - `Server::OnOrderRejected` rewrites each bit on its own with the new `Bitset64::Replace`: a done order's `OrderNotFound` becomes
    `StateIsDone`, and `NotInSession` becomes the window's reason.
- **P34:** `Server::OnMarketByPrice` no longer writes `ServerHeader.Timestamp`. That was the cache line every risk check reads,
  found in the 2026-10-20 cache-contention review.
- **P35:** `RiskLayer::MaySend(status, action)`: Open and Auction allow anything, Halted a cancel only, Closed and Unknown nothing. `ValidateInstrument`
  uses it for the create check, so a create in `Auction` is no longer refused.
- **P36:** `ServerSocket::PollLetterBox` peeks the request, decides, and empties the letterbox just before replying.
- **C22–C25:** C#-only.
- C23 checked in CME (read-only): iLink reports stamp `ExchangeTimestamp` from `TransactTime`, and MDP incremental ticks from the event's
  `TransactTime`. Snapshot recovery and the removals-only reset stamp the packet `SendingTime`.

**CME must rename** `InstrumentHeader128` to `InstrumentHeader256`: 31 uses, including the `SecDef::SecDef::InstrumentHeader128` member
(`SecDef/SecDefFile.hpp` 18, `Tests/SecDefTests.cpp` 5, `Server/CmeServer.hpp` 2, one each in `Cert/CertOrders.hpp`, `Tests/Mdp3BookTests.cpp`,
`Tests/Mdp3LatencyTests.cpp`, `Tests/OrderTests.cpp`, `Tests/RouterTests.cpp`, `Tests/ServerTests.cpp`). It doesn't build until then. Not done here.
CME already maps closed-market rejects (1003, 2130, 7024, 7027) to `NotInSession`, so the P33 rewrite fires live.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass (the discard-mask check is updated). The JSON harness shows 0 of 161 files differing,
with `TradingStatusTimestamp` in the sample. Against the real `ServerContext`/`RiskLayer`, all 11 P33–P35 checks pass:
- the 256-byte row;
- Closed 0.5 s or exactly 1 s ago gives 47, and 1.5 s ago gives 50;
- Auction and Open pass, and Halted and Unknown refuse a create;
- the full `MaySend` table;
- `OrderNotFound|NotInSession` becomes `StateIsDone|NotInSessionInFlight` and is discarded;
- `Replace` with a clear source bit changes nothing.

The real-socket handshake (P36) and the P24–P31 tests pass. `Server::OnTradingStatusUpdate` and `OnOrderRejected` were not run end to end.

---

## Message efficiency: the EMT tier (C# `45492da`, `d72578d`, `91d7805`; report 2026-10-12 P32, C21)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §12. Nothing for C# to change.

- **P32** (`Execution/RateLimit.hpp`, WIRE, lockstep L13): the `MessageEfficiency` row changes.
  - `Tier0` is renamed `TierEMT` (offset 20, JSON key `"TierEMT"`).
  - New `double EMTWeightedMessages` at offset 84, so the row grows from 84 to 92 bytes (asserted). `Reset` zeroes it.
  - New computed `EMTEfficiency()`, written to the JSON second and never read.
  - `GetMinLimits` (the realtime no-file default) is now `TierEMT` 1,000,000 / 500 with the other tiers 0 (was all 0).
- Per the user's 2026-10-13 decision, C++ only reads and writes the row and never counts. So the counting and display
  helpers (`CanSend`/`Send`, `GetMEPTier`, `MessageEfficiencyTier::IsApplied`/`IsWithin`/`GetWarningRatio`, `GetMEPWarningRatio`,
  the weighter) are not ported.
- **C21** (the widget's colours): C#-only.

Deploy: the C++ server, every C# process on the box and the desks together with fresh shared memory. Copy the rebuilt
`MessageEfficiency` files (the new `"TierEMT"` form) to the box first; a file still saying `"Tier0"` loads the EMT off.

Verified: HFT and CME build clean; ToolsTests, DataTests and ExecutionTests pass. The JSON harness shows 0 of 161 files differing, against C# `91d7805`,
with three new samples:
- `GetMinLimits` with the EMT default;
- an old `"Tier0":{900000,400}` line, which loads `TierEMT` 0 on both sides;
- the report's new-form line with `EMTWeightedMessages` 412.5, which writes `EMTEfficiency` 103.125.

The P24 server test still passes on the 92-byte row, as do the P25–P31 tests.

---

## A user's Pause cancels the algo orders it stops (C# `5497ba0`, report 2026-10-12 P31)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §11. Nothing for C# to change.

- **P31** (`Server.hpp`): when a `ControlAlgoStatus` asks for `Paused`, `ReadExecution` now calls the new `CancelAlgoOrders`
  after `OnControlAlgoStatus`.
  - Which orders: the working orders on the instrument (every strategy's for the master, that strategy's otherwise), and
    of those only algo orders. Manual orders are never cancelled.
  - The cancel: `OrderState::NewCancel()` with `Seq` = the owner's target seq + `OrderTarget::s_foreignCancelSeqJump`,
    sent by the new `SendServerOrderTarget` (written to the owner's execution channel, then `OnOrderTarget`).
  - The injected-cancel drain uses `SendServerOrderTarget` too, and `TryCloseOutOrders` uses the named constant.
  - A reject's auto-pause still cancels nothing.
- New `Context::EnumerateOrders(instrumentId, strategyId, inFlightClientId, onOrder)`, with the same rules as C#'s order
  walk (a torn row is skipped, the server's state row decides, an in-flight Create counts only for `inFlightClientId`). Also
  new: `OrderState::NewCancel`, and `OrderTarget::s_foreignCancelSeqJump` = 1,000,000.
- The client-constructor audit-folder note needs nothing: the C++ client never creates its audit folder before connecting.

Verified: HFT and CME build clean (CME with the user's own `String256` edit). ToolsTests, DataTests and ExecutionTests pass, and the JSON harness
shows 0 of 159 files differing. Against the real `ServerContext`, with eight hand-written orders, `CancelAlgoOrders`' selection matches C#:
- a master Pause picks A's two working algo orders and B's;
- A's Pause picks A's only;
- a Done order, an unread Create, another instrument's order, a GUI's order booked to A and the house book's order are never picked;
- each cancel carries seq + 1,000,000.

The `Server` path itself (control → cancel → `OnOrderTarget`) was not run end to end; it needs a full server. The earlier handshake, pid,
P24 and P25–P28 tests pass.

---

## Names are 256 bytes (C# `8cf5c1b`+`642cc0c`, report 2026-10-12 P30, C19, C20)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §10. Nothing for C# to change.

- **P30** (WIRE, lockstep at a week start with fresh shared memory): name fields become `Tools::String256`.
  - `SocketHeader::ServerName`/`ClientName` (`Socket.hpp`): the header grows to 600 bytes (was 344), and every later offset moves by +256.
  - `ServerHeader::ServerName` (`Allocate.hpp`): `Persistance` moves to 300 and `ServerProcessId` to 301, `sizeof` 305 (was 177).
  - `AllocateClient::ClientName`.
  - `Context::TryGetClientId` takes a `String256`, and the reserved-name check and `GetClientIdFromMap` build one.
  - A name past 256 bytes throws where it is built (`StringN`, as before).
- **C19 checked:** `Server::OnControlAlgoStatus` turns the master row for strategy 0 (P25). No change.
- **C20, and C#'s `Tick.SizeOf`/`TickType.IsTick`:** C#-only. C++ has no `Tick` struct or tick history.

**CME must change one line** (it no longer builds without it): `Server/CmeServerConfig.hpp:246` builds `serverHeader.ServerName`
with `Tools::String128(...)`, and it must be `Tools::String256(...)`. Not done: CME is never edited from here.

Verified: HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. The JSON harness shows 0 of 159 files differing, with a client name of about 220 bytes.
Against the real sockets, a 200+ byte client name connects and its session is open, a 300-byte name is refused, and the rest of the
handshake scenarios still pass. The `ServerContext::Connect` pid checks and the P24–P28 tests pass.

---

## OrderRisk rows leave shared memory (C# `5556885`..`a80baf2`, report 2026-10-12 P29, C18)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §9. Nothing for C# to change.

- **P29 ported** (optional in the report, done for parity). `RiskLayer` owns `std::vector<OrderRisk>` sized
  `OrdersCapacity`, indexed by `OrderId::GlobalIndex`, zero at start, behind a private `GetOrderRisk`. The
  `<directory>/OrderRisks` region and `Context::GetOrderRisk` are deleted. No other process ever read the region (nor did CME).
- **C18** (a C# strategy's book is a field of its `Instrument`): nothing to port. The C++ client keeps its replica in
  `<client>/MarketsByPrice`, and `<server>/MarketsByPrice` is unchanged.
- The C# array-id regrouping is C#-only (C++ has no array ids).

Verified: HFT and CME build clean (CME unchanged). ToolsTests, DataTests and ExecutionTests pass, and the JSON harness shows 0 of 159 files differing.
The `ServerContext`/`RiskLayer` test (17 checks) and the P24 test pass.

---

## Strategy exposure rows under the server's name (C# `d4f6402`, report 2026-10-12 P28)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §8. Nothing for C# to change.

- **P28** (`Context.hpp`, WIRE, L11): the per-directory `WorkingRisks` region is replaced by two regions under the server's name.
  - `<server>/ServerWorkingRisks` (per instrument) is the server's.
  - `<server>/LocalWorkingRisks` (per strategy and instrument, writable by the server and each strategy) is new.
  - `GetWorkingRisk(instrumentId)` is now virtual: the server's row on the server, the strategy's own on a client.
  - `ServerContext::AllocateInstrument(clientId, ...)` seeds the strategy's row from its position. The C++ client already
    reseeds it at start.
- **No "Server" getters**, as C#: `GetServerRiskLimit` and `GetServerPositionHeader` are deleted. The server uses its own
  `GetRiskLimit(instrumentId)` and `GetPositionHeader(instrumentId)`.
- Not ported (C#-only): `Application.DetachConsole`, the risk desk publish package, Workspace config.

Verified: HFT and CME build clean (CME unchanged). ToolsTests, DataTests and ExecutionTests pass, and the JSON harness shows 0 of 159 files differing.
The real `ServerContext`/`RiskLayer` test now has 17 checks, all passing. The P28 ones: the strategy's `LocalWorkingRisks` row is seeded at allocation, and
`ServerWorkingRisks` holds the firm's row.

---

## A manual order is never limited by fills (C# `f6b4f52`+`edf71e4`, report 2026-10-12 P26 updated)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §7. Nothing for C# to change.

- `WorkingRisk` (WIRE, L11): `WorstLongQuantity`/`WorstShortQuantity` are renamed `WorstWorkingLongQuantity`/`WorstWorkingShortQuantity`,
  and `WorstWorkingFills` (@20) is new, so the row grows to 24 bytes.
- `RiskLayer` (`RiskLayer.hpp`):
  - `ApplyWorstQuantityDelta` adds an algo order's delta to `WorstWorkingFills`.
  - `OnFill` counts only algo fills into `FillsThisSession`.
  - The fills room is `MaxFillsPerSession - FillsThisSession - WorstWorkingFills`.
  - `ValidateOrder` checks the fills room for algo orders only.

  An operator's manual exit is never refused 57, its fills never count, and its working lots take no fills room.

Verified: HFT and CME build clean (CME unchanged); ToolsTests, DataTests and ExecutionTests pass (the size check updated to 24). The JSON
harness shows 0 of 159 files differing. The `ServerContext`/`RiskLayer` test now has 14 checks, all passing. The new ones: a manual fill moves the
position but not the count; with the algo at the limit there is no room; a manual resting buy of 50 takes no fills room.
(The scratchpad C# clone was corrupted by this pull, with the working tree missing files; re-cloned, same commit `edf71e4`.)

---

## Master algo switch, max fills per session, strategy risk limits (C# `9f8328f`+`8b0f60f`, report 2026-10-12 P25-P27)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §6. Nothing for C# to change.

- **P25, the master algo switch** (`Context.hpp`, `RiskLayer.hpp`, `Server.hpp`):
  - `ServerPositionHeaders` moves from `ServerContext` to every context, so clients map it read-only.
  - New `Context::GetServerPositionHeader` and `Context::IsAlgoLive(strategyId, instrumentId)`: an algo order needs both its
    own row and the server row `Live`. `RiskLayer::ValidateOrder` checks both, on the server and the client.
  - `Server::OnControlAlgoStatus` with strategy 0 turns the server row; with any other strategy, that strategy's row, as
    before. Both are put on record through the new `WriteToRecord`: strategy 0's row on the audit channel, any other
    strategy's on its execution channel.
  - `ServerContext::AllocateInstrument` sets the server row `Live` at every start, whatever the file says.
- **P26, max fills per session** (WIRE, L11):
  - Layouts: `RiskLimit` gains `MaxFillsPerSession` (28 bytes); `WorkingRisk` renames `Worst*WorkingQuantity` to
    `Worst*Quantity` and gains `FillsThisSession` (20 bytes); `ControlRiskLimit` gains the field.
  - Reason 57 is renamed `TooManyFillsPerSession`.
  - `RiskLayer::OnFill` counts |quantity|, and `OnSessionClosed` zeroes the count. The server and client both call it
    on `Closed`.
  - `GetAbsAllowedOrderQuantity` takes `isFillsRoom`. `ValidateOrder` checks the fills room after the position room,
    and `TryClipToRiskLimit` takes the smaller of the two.
  - **Deleted the client's simulation-only discard of reason 57** (`Client::IsDiscarded`). C# deleted it too; the server and
    client now use `OrderRejected::IsDiscarded()` alone.
  - `RiskLimit::FromFile` added.
- **P27, strategy risk limits** (WIRE, L11):
  - Regions: `RiskLimits` is renamed `ServerRiskLimits`, and `LocalRiskLimits` [client, instrument] is new.
  - `ControlRiskLimit` gains `StrategyId` (28 bytes).
  - `Context::GetRiskLimit(instrumentId)` is now virtual: the firm's row on the server, the strategy's on a client.
    `GetRiskLimit(clientId, instrumentId)` and `GetServerRiskLimit` are added.
  - `ServerContext::AllocateInstrument(clientId, ...)` loads the strategy's row from `<strategy>/RiskLimits/<symbol>.risklimit`.
  - `Server::OnControlRiskLimit` edits the firm's row for strategy 0 and otherwise the strategy's, then puts it on record.
  - The client ignores a `RiskLimit` on its execution channel.
- Not ported (C#-only, no C++ caller): `Position::IsAlgoLive` (C++ has no algo layer), and the GUI helpers
  (`OrderState::NewCancel`, `TicksToPriceString`/`PriceFormat`, `Context::DirectoryName`, `TryReadMarketByPrice64`).

**Before trading on a realtime server** (L11): a firm `.risklimit` line written before today loads `MaxFillsPerSession` 0, which
refuses every order. Each strategy with no `<strategy>/RiskLimits/<symbol>.risklimit` gets Min limits, so its own RiskLayer
refuses every algo order. Set both first.

Deploy: the C++ server, CME rebuilt, and every C# process on the box together (L11; L10 still applies).

Verified: HFT and CME build clean (CME needs no change for this set). ExecutionTests (two size checks updated to 28/20), DataTests and
ToolsTests pass. The JSON harness shows 0 of 159 files differing, with the new fields and reason 57's name. Against the real
`ServerContext` and `RiskLayer`, all 11 checks pass:
- a pre-field firm line loads 0;
- the server reads the firm's row, and the strategy's row loads from its own folder;
- the master starts `Live` over a `Paused` file, and pausing it stops the algo without touching its own switch;
- with limit 10 and 4/4 working, a buy of 3 is refused on fills room and a buy of 2 passes;
- fills count both sides, and `Closed` zeroes the count but not the position.

`Server::OnControlAlgoStatus`/`OnControlRiskLimit` were not run end to end (they need a full server).

---

## Better-price delete, server-owned message efficiency (C# `a7accf1`..`194f8cf`, report 2026-10-12 P23, P24)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` §5. Nothing for C# to change.

- **P23** (`Data/MarketByPrice.hpp`): `SideByPrice64::TrySetQuantity` ignores a delete of a price better
  than the best. It used to clear the worse level sharing that ring slot and report delta 0, so the
  server's book lost the level while every client kept it. Before the fix, a fuzz of a server book
  against a replica fed its deltas diverged; after it, 200 runs stay identical, and scenario 19 passes.
- **P24, message efficiency moves to the server** (WIRE, lockstep with C#, L10). This reverses
  the 2026-10-05 item 8 decision ("C#-only"): the user chose the full port.
  - `InstrumentHeader`: `int8 ProductGroupId` at offset 7 (was reserved) and `String4 ProductGroupRoot`
    at offset 60 (was reserved); both added to the JSON.
  - `OrderType::MessageEfficiency = 18`.
  - `Execution/RateLimit.hpp`: `MessageEfficiencyTier` and the 84-byte `MessageEfficiency` row (header,
    `Reset`, `Efficiency`, `OnFill`, `GetMaxLimits`/`GetMinLimits`). `CanSend`/`Send`/`TrySend` are not
    ported: the user decided only C# uses message efficiency, and C++ only reads and writes the row (never counts).
    `RateLimit.hpp` now includes `Order.hpp` (for `OrderType`) instead of the reverse, as in C#; `Context.hpp`
    and `RiskLayer.hpp` include it directly.
  - New `Tools/DateTime.hpp`: `Tools::DateTime` and `Tools::TimeSpan`, 8-byte types wire-compatible with
    .NET, with System.Text.Json's text forms.
  - New `Tools/Session.hpp`: `Session::CME().ConvertToLocal(Timestamp)`, the America/Chicago conversion
    C#'s `Session.CME` does. Only that part of C#'s `Session` is ported.
  - `Context`: maps `<server>/MessageEfficiency`, writable by the server, and creates the
    `MessageEfficiency` folder. It adds `GetMessageEfficiency` and `GetMessageEfficiencyFilePath`.
    `ServerContext::OnInstrumentHeader` sets `ProductGroupId = -1`, and `AllocateInstrument` sets it from
    `AllocateProductGroupId`. That shares a group's row or claims and loads the next one, and **throws
    when the header has no `ProductGroupRoot`**.
  - `Server`: a `Closed` status ends the group's day (`EndMessageEfficiencyDay`; in Realtime, the ended row
    goes on the audit channel). `Dispose` posts every row in Realtime before the audit link closes.
  - `Instrument::ProductGroupId()` reads the header.

**CME must set `ProductGroupRoot`** before this server can allocate an instrument:
`SecDef/SecDefFile.hpp` `FillCommon`, `header.ProductGroupRoot = Tools::String4(p.SecurityGroup);` (tag 1151,
already parsed). A group longer than 4 characters throws there (`StringN` refuses to cut). Not done:
CME is never edited from here.

Deploy: the C++ server, CME rebuilt with the line above, and every C# process on the box together (L10).

Verified: HFT and CME build clean; ExecutionTests, DataTests and ToolsTests pass. The JSON harness shows 0 of 159
files differing, with new samples: the row, max/min limits, CME local time in summer and winter, a UTC `DateTime`,
`Reset` (true, false, then true a day later), and loading an old-format line (with `ProductGroup` and no `Header`)
and a line with a fractional date. Against the real `ServerContext`, MNQ and NQ share row 0, M2K (RY) and ES claim
rows 1 and 2, ES loads its tiers from an old-format file, the day runs to tomorrow in CME local time, and an empty
root throws. The `Closed` handler and the shutdown post were not run end to end (they need a full server with
Logging).

---

## Connect handshake, restart admission on the server, close-out of a gone client (C# `0d47822`+`d9fb359`+`b7136e8`, report 2026-10-12)

**FOR C# CLAUDE:** reply in `csharp_alignment_report_2026-10-12.md` (§12 confirmations; note the
C++ server does NOT rewrite `ServerHeader.Timestamp` every pass).

Ported `cpp_alignment_report_2026-10-12.md` P1–P12, P14–P20 (P13, P21: nothing to do; R1–R8 were
never ported):
- **Handshake** (`Socket.hpp`): `ConnectRefusal` -1..-7, `ConnectRefusedException`, `IsClientReady`.
  The server answers every connect exactly once (`PollLetterBox` + `DecideConnect`, a request's own
  `ClientId` ignored, `Closing`/`Closed` refused, socket built before `ClientAllocated`),
  `ReplyToClient` empties a dead client's leftover reply, the listen loop catches and keeps going.
  `ClientSocket::Connect` returns the id or throws the refusal, retries `Closing`, matches name +
  timestamp + pid, and a refusal disposes without closing (a refused process must not end the live
  session under its name). `Application::AddExitAction` returns a cancellable `ExitAction`;
  `ClientSocket::Dispose` and its destructor cancel the "close at exit" action.
- **Allocation** (`Context.hpp`, `Server.hpp`): `AllocateClientId` returns `ReservedClientName` /
  `NoClientIdAvailable` instead of throwing (a throw killed the listen thread); `TryGetClientId`;
  `LoadClients` throws on a refusal.
- **Restart admission moves to the server** (`Server.hpp`, `Client.hpp`): `CancelAllOrders` is now
  `TryCloseOutOrders` (one walk; "working" decided by the state row once it is this order's; an unread
  Create stamped Done once every CoreGroup thread has passed since the close — the new drain
  handshake; a torn idle target row repaired). `IsClientReady = TryCloseOutOrders`, so a restart is
  refused `NotReady` while a previous order still works, and its cancels are re-sent. The server writes
  each injected cancel to the client's channel (audit); clients ignore `OrderTarget` there. **The
  client constructor's previous-orders check, 100 ms sleep and `OrderRisk` clear are removed** (the
  item-2 change of 2026-10-05, superseded by C#); `Recover` stays. `Client::Dispose` no longer refuses
  with 64 active slots; a throw after `Connect` closes the socket (guard member).
- **Shared memory** (`Protocol.hpp`, `SharedArray.hpp`): `Protocol::Stamp`; write-capable arrays
  frame every row, so lock-edited rows (order states, positions) read through `TryRead`. Ring readers
  no longer latch closed.
- **Order rows** (`Order.hpp`): `OrderStateReason::PendingNew` → `InFlight` (audit JSON writes the
  name: lockstep with C#), builders `NewInFlight` / `NewOrderRejected` / `NewRejected`, constant
  `OrderDiscardedMask`, `AheadOfOrder::Quantity` → `QuantityAhead`.
- **Leg lookup** (`Context.hpp`): the context that installed `LeggedHeader::GetLegHeader` clears it on
  destruction (C++ clients have no `ServerContext`, so "first context wins" is kept).
- **P22, `ServerHeader.ServerProcessId`** (`Allocate.hpp`, `Context.hpp`): new int32 at offset 173,
  header 173 → 177 bytes (WIRE, lockstep with every C# process). `ServerContext::Connect` stamps
  `getpid()` when it posts the header. A refused post never overwrites the old header: it reads the
  posted pid and throws "already running as process <pid>" when that process is alive, otherwise
  "previous server (process <pid>) has exited, but other processes still map its shared memory".
  Verified against the real `Connect`: the posted id is this process's, a second post under a live
  server and a post over a dead run's header both throw their message, and the dead header is kept.

Deploy: in lockstep with C# (connect handshake, `InFlight`); the server before any client that drops
its startup check. CME needs nothing new from this set beyond the six lines already listed.

Verified: build clean; ExecutionTests, DataTests, ToolsTests pass; JSON harness 0 of 140 differ.
Scenario program against the real sockets: second connect under a live name refused
`AlreadyConnected` with the live session still `Open` and delivering, `NotReady` via the hook, an
allocator refusal delivered as its reason, a reader reading on after a close message, and the stamp
(lock-edited row reads `New`, unwritten row `Empty`, a second opener leaves the sequence alone).
`TryCloseOutOrders` / drain not run end to end (needs a full server with a live directory).

---

## Second shutdown signal no longer aborts the cleanup (2026-10-05)

Found on New Release: `timeout` signals both the program and its process group, so SIGINT arrived twice;
the second landed on another thread, `OnExit` returned at once and the handler called `std::exit`,
killing the process mid-cleanup (no cancel-all, no Terminate on segments 68/74). A double Ctrl+C did
the same. `Tools/Application.hpp`: the signal handler now ignores a signal while a shutdown is running,
and `OnExit` returns whether this caller claimed the shutdown, so two simultaneous signals cannot both
reach `std::exit`. The handler never waits (that deadlocked against `CmeServer::Stop`'s joins in
`4c487be`). C# already blocks a second `OnExit` until the first finishes, so the outcome matches; nothing
for C#. Verified with a program whose exit action takes 500 ms, two SIGINTs to its process group 100 ms
apart: the old handler exited before the action finished, the new one completes it.

---

## C++/C# review, item by item (2026-10-05) — see `csharp_alignment_report_2026-10-05.md`

**FOR C# CLAUDE:** read `csharp_alignment_report_2026-10-05.md` (repo root, branch
`persist-client-sockets` — `main` is stale). Its table lists all 28 reviewed items; §1–§7 are the
changes **C# must implement**: restart replay through the client path (§1), client startup refusal +
100 ms + backlog skip (§2), `mlockall` failure throws (§3), SIGHUP honours `nohup` (§4), server-name
check before `InitDirectories` deletes (§5), `SharedArray` > `int.MaxValue` throws (§6), two `Clock`
bugs (§7). Already done in C#: `ProcessId.IsAlive` pid ≤ 0 guard (`8a8bffc`).

Each item was reviewed with the user one at a time, C++ and C# code side by side. C++ changes:

- **Client startup** (`Client.hpp`, `Socket.hpp`): the constructor refuses to start if any of the
  client's 64 order slots is Active, clears the Done slots' `OrderRisk`, sleeps 100 ms, then
  `_socket.Recover()` skips every queued message (new `ClientSocket::Recover` passthrough). The
  per-instrument check at allocation is gone; allocation only seeds `WorkingRisk`.
- **Refused targets** (`Server.hpp`): `OnOrderTarget` always writes and publishes the PendingNew row
  and routes every refusal through `OnOrderRejected`; a refused Create's Done copies the order row and
  takes the reject's header and profile (keeps `ExchangeOrderId`) — matches C# as supplied by the user.
- **Server name validated before anything is opened or deleted** (`Context.hpp`, `Server.hpp`):
  `ThrowIfInvalidServerName` is a static on the base `Context` and runs in its first initialiser for
  every context; `Server::InitDirectories` calls it first, so a simulation against a live server's name
  throws before any file is deleted. The C++-only "no simulation on this server" throw is kept.
- **`RiskLayer::TryClipToRiskLimit`** ported verbatim (unused until a C++ Algo layer exists).
- **Clock** (new `Tools/Clock.hpp`, `Tools/Event.hpp`, `Tools/LockedPriorityQueue.hpp`): full port of
  C# `Tools/Clock.cs` (reminders, events, `Start`/`Stop`, `Begin`/`End`, `OnInterject`,
  `SimulationSpeed`, simulation/realtime loops, "Stop Clock" exit action). `Provider::Clock` deleted;
  every user moved to `Tools::Clock` (`Clock::UtcNow()`, `Mode()`/`SetMode()` throwing while running).
  `RiskLimit::GetMaxLimits/GetMinLimits(instrumentId)` stamp `Clock::UtcNow()` themselves, as C#.
  The sample `Strategy/Scenario.hpp` drives time through the Clock like C# `Program.cs`. Two C# Clock
  bugs fixed here and handed to C# (report §7).
- **Market-by-price** (`Client.hpp`, `Instrument.hpp`, `Strategy.hpp`): C#'s Delta/Update/Snapshot
  branches with stale ticks dropped; the per-delta event is now `Instrument::MarketByPriceDelta(delta,
  bytes)` as in C#, replacing the C++-only `Client::MarketByPrice` callback.
- **JSON is byte-identical to C#** (`Json.hpp`, `Logger.hpp`, metas across Data/Execution/Provider/
  Socket): 2-space indent, .NET number format (15 significant digits, no exponent, NaN/Infinity as
  strings), .NET string escaping, C# computed properties written (never read), C# key order. Proven by
  a C#/C++ harness over 140 files (scratchpad `jsonparity/run.sh`); C++ still reads old C++ and C#
  output. Doubles are now written with 15 significant digits, as C# writes them.
- **`RateLimit` / `RollingRateLimit`** moved from `Order.hpp` into `Execution/RateLimit.hpp` next to
  `SessionRateLimit`, as in C#. `Settlement` gained C#'s constructor.
- Renames: `Clock::GetUtcNow` → `Clock::UtcNow`, `_allocatedInstrumentIds` → `_instrumentIds`.

**CME repo (`~/cpp/CME`, not touched) needs these updates to build against this tree:**
`Server/CmeServer.hpp:268` (`OnQuantityAhead` third argument `quantityBehind`, 0 live),
`Server/CmeServer.hpp:685`, `ILink3/InstrumentRouter.hpp:387`, `Tests/RouterTests.cpp:136`
(`OrderTargetAction::Amend` → `Replace`, `Reduce` takes the modify path), `Server/Main.cpp:40` and
`Tests/ServerTests.cpp:61` (`Provider::Clock::Mode = …` → `Tools::Clock::SetMode(…)`). Since the server
now publishes the Done for a refused Create, the router's own post-reject Done is a duplicate.

Verified: build clean (no warnings); ExecutionTests, DataTests, ToolsTests (with new Clock tests) pass;
JSON harness 0 of 140 files differ.

---

## Regressions in `4c487be`, fixed

Found by a post-commit regression hunt (each finding upheld by two independent refutation
attempts). All came from changes beyond the 2026-10-04 report:
- **`IsProcessAlive` lost its `pid <= 0` guard** (copied from C#): `kill(0, 0)` targets the process
  group and succeeds, so a client slot with pid 0 never closed and its orders were never
  cancelled. Guard restored. **C# has the same bug** (`ProcessId.IsAlive_Linux`) — add the guard there.
- **`LoadInstruments` replayed through the server-only `OnAllocateInstrument`** (C# parity): after a
  restart no client/house-book allocation and no `AllocateInstrument` callback, so the CME adapter
  built no routers or market data — fills for orders still working at CME were dropped as
  "unrouted" and cancels never left. Restored to the client path.
- **Signal handling rewrite** (second caller waited on the first exit chain, plus OnExit via atexit):
  a second Ctrl+C/SIGTERM/SIGHUP during shutdown deadlocked a signal-handling background thread
  against `CmeServer::Stop`'s join. Reverted `Application.hpp`, `Logger.hpp` and the socket exit
  actions to the previous code; SIGHUP is now handled like SIGINT unless inherited as ignored
  (`nohup`).
- **`MLock` stopped throwing** (C# parity): a host without the memlock ulimit would trade unpinned.
  Throwing restored.

Not changed (C# design, flagged to the user): the client-side position check measures the
strategy's own position against the server-wide `MaxPositionQuantity`, so with offsetting books it
can refuse (and pause) what the server would accept; the startup `WorkingRisk` seed can double-count
a fill that lands between socket connect and seed (report §4.6 accepted residual).

---

## Client-side risk copy, RiskLimit/WorkingRisk split, Reduce, duplicate-fill drop (C# `fdae2ab` + `8f229aa`, report 2026-10-04)

**FOR C# CLAUDE — read this first.** The report's §0 "Baseline" and §1.9 claims about the C++ tree
(no `RiskLimit.Timestamp`, no `OrderTarget.TimeInForce`, no `TimeInForce::Day = 0`, discard set
missing 45) and its C++ line numbers were taken from branch `main`, which is still the initial
commit. All C++ alignment work lives on **`persist-client-sockets`**; diff against that branch.
Two "already handed off" items were in fact NOT yet ported and are done here: `SideByPrice64.Quantity`
and SIGHUP. C++ has no TCP mirror (the mirror is C#-only and numbers arrays by its own C# creation
order), so the missing C++ `MessageEfficiency` array does not shift mirror ids.

WIRE (deploy in lockstep with C#): `RiskLimit` 24 B (Worst* removed); new `WorkingRisk` 16 B,
`OrderType::WorkingRisk = 17`; `OrderRisk` still 64 B but `AbsAckedOrderQuantity@4`,
`AbsOrderQuantities[29]@6`, `MaxActiveTargets = 29`, zero-arg `GetAbsWorstOrderQuantity()`;
`OrderTargetAction {Create 0, Replace 1, Cancel 2, Reduce 3}`; `OrderProfile::IsReduceOf`;
`OrderState` 64 B with `QuantityBehind@60` (2026-09-26 item); `AheadOfOrder` 20 B;
`SideByPrice64.Quantity@17` (320 B kept), `MarketByPrice64` pack 1 / 664 B; new `Settlement` 64 B
tick. Shared arrays: `<dir>/WorkingRisks` (new, last base array), `<dir>/OrderRisks` now per
context, base-array creation order matches C#. Static asserts for every size/offset above.

RiskLayer runs on server AND client over its own context (`RiskLayer(Context&, source)`): server-
only early returns removed; `ApplyWorstWorkingQuantityDelta` seq-bumps `WorkingRisk`;
`GetAbsAllowedOrderQuantity` (int64, floor for negative room) + `IsWithinRiskLimit` check-then-
commit; rate limit counts Cancel and a true `Reduce` (IsReduceOf vs STATE row) without refusing;
`OnOrderState(state)` one-arg; `OnFill(fill, isReserved)` moves `WorkingRisk.Position` for every
fill and releases only non-legged; `OnOrderRejected` ignores own-source and Cancel.
`TryClipToRiskLimit` not ported (Algo-only).

Server: resent fills dropped whole (`|reported filled| <= |row filled|`, before any stamp/lock);
a manual order's reject never pauses (both sites); `RiskLayer::OnFill` for every fill; refused
Create publishes Done/Rejected through `OnOrderState` BEFORE the reject (`8f229aa`);
`OnQuantityAhead(id, ahead, behind)` one 64-bit atomic_ref store; every timestamp via the
sim-aware `Clock::GetUtcNow()`; `InitDirectories` before `Connect`; `LoadInstruments` replays
server-side only. Read-loop try/catch lives in the vendor loops (CME `CmeServer` already wraps
them in `TryCatch`). The C++-only "Simulation on live server" guard is kept deliberately.

Client: echo gate (`_ackedSeqs[64]`), `OnFill(fill, own ClientId)`, reject release before the
discard check, `IsDiscarded` with the sim-only TooManyOrdersPerSession (57) carve-out (C++ had
56 — wrong), spread-shape refusal (two-leg ±1 only) before onboarding, startup refusal on a
previous process's Active order + `OrderRisk` clear + `WorkingRisk` seed from own position;
`ApplyMarketByPrice` follows the C# Delta/Update/Snapshot branches. `Strategy::Amend` sends
Reduce when `IsReduceOf` the active profile, else Replace. Simulation algos allocate Live.

Tools/Socket parity: SIGHUP handled; Bitset64 JSON is a bare number; JSON accepts comments and
trailing commas; `StringN::Set` throws on overflow (no silent truncation); `Timestamp::FromString`
fallback formats; `MLock` reports instead of throwing; sockets/logger cancel their exit actions
in their destructors (C++-only: OnExit now also runs from atexit). Stale duplicate
`Execution/RateLimit.hpp` structs deleted.

CME adapter (`~/cpp/CME`, uncommitted there): router sends only the reject for a refused Create
(three sites: `ExecutionReportReject`, `OnRequestRefused`, `OnOrderRefused`); a refused modify
echoes the request's own action; `Reduce` already encodes as `NewReplace` (iLink modify, never a
default/throw branch); queue tracker passes `QuantityBehind = 0` (no queue model on a live
session); reject re-arm accepts Replace|Reduce.

Not ported (C#-only or decision items): MessageEfficiency array/structs (pre-existing gap, no C++
consumer); `TryClipToRiskLimit`; Algo/ActiveTarget/simulator/widgets.

Verified: build clean; ExecutionTests (incl. §6.2 OrderRisk differential test, 29-slot cap,
QuantityNotValid edge cases, fixed vector [1,9,7,9]), DataTests (200k-step book property test),
ToolsTests pass; CME adapter builds against the new headers and its unit tests pass. Five
independent reviewers (wire, risk, server, client, completeness) re-diffed against C#; one JSON
key regression found and fixed.

---

## Session state is the exchange's TradingStatus; Alert carries a Timestamp (C# `9155763`, 2026-09-24)

**TradingStatus gate**: C# deleted `Instrument.SessionManager`/`IsInSession`; ours was a
`return true` stub, so this side goes from "always in session" to the real gate. The three call
sites now test `Header().TradingStatus == Open`: `RiskLayer::ValidateOrder` rejects a create
`NotInSession` otherwise, and `Instrument::TryGetQuote` + the position quote return empty.
**Unknown counts as closed**: an instrument whose status was never published neither trades nor
quotes, so the C++ CME server MUST publish each instrument's status from the snapshot /
SecurityStatus at startup via `OnTradingStatusUpdate` (2026-09-10 report T1-T5) - this gate makes
that a hard requirement, not a display nicety.

**Alert wire** (`Provider/AlertManager.hpp`): now `Header | Timestamp | [OrderRejected | String64
Symbol] | Message`, matching C# `Alert.ToBytes/FromBytes` byte for byte (the GUI parses it).
`Timestamp` = sim-aware `Clock::GetUtcNow()` at construction on the raising thread. The
`String64 Symbol` after an OrderRejected was ALSO missing here (pre-existing divergence - our
port predated it); resolved on the alert thread via the header path (`GetSymbol`), never
`GetInstrument` (no lazy Instrument creation from that thread; a rejection may name an
instrument this client never allocated), `UnknownSymbol_<id>` when the lookup fails. glaze meta
gains Timestamp + Symbol to match C# JSON.

Not portable: `Clock.SimulationSpeed` pacing-break (C++ Provider::Clock has no pacing loop),
MessageEfficiency day-end rewire (no MessageEfficiency array here yet), simulator
SessionManagerByExchange + workspace speed drop-down (C#-only).

Verified: build clean, ExecutionTests + DataTests pass.

---

## CoreGroups from files, cancels never throttled, PendingNew queue seed (C# `a8fd70f`+`868467c`+`e5b8bfc`, 2026-09-23)

Three C# commits in one alignment; the ladder-layout commit (`bdd921f`) is widget-only.

**Cancels counted but never refused** (`a8fd70f`): `RollingRateLimit::SendOrder` rolls the ring
and counts like `TrySendOrder` but skips the Limit check (bucket byte still stops at 255);
`ValidateOrder` routes a Cancel through it and everything else through `TrySendOrder`. A cancel
is the message that reduces risk - found when a pause could not cancel the algo's own orders with
the limit set to 10. What the combined window now costs is create/amend throughput while cancels
fly, not cancel throughput.

**New shared array `CoreGroups`** (`868467c`): region `<server>/CoreGroups`, created directly
after `RateLimits` (array-id order for the mirror), `CoreGroupIds.Length()` rows of
`Provider::CoreGroup` - 36 B: `String16 CoreGroupName@0`, int32 `CoreGroupId@16`,
`ServerCoreId@20`, `MarketDataCoreId@24`, `StrategyCoreId@28`, `ReservedCoreId@32`, all ids -1
unset (offsets asserted). The `Data::CoreGroupId` naming enum is DELETED - each server names its
groups in `<server>/CoreGroups/<name>.coregroup` files (static whole-file pretty JSON, NOT the
appended-line `.risklimit` form; `Tools::ReadAllText` added for these). A ServerContext opened
for WRITE loads every such file into the row at its id - out-of-set OR out-of-range id throws
(C#'s indexer is bounds-checked; folding the range into the same throw keeps the loud fail
without Bitset64's UB shift) - then that group's rate limit from `RateLimits/<name>.ratelimit`
(whole-file JSON `RateLimit`, `Duration` in the canonical underscored string form both sides
already share), else `GetMaxLimits` (1 s, int32 max) in simulation / `GetMinLimits` (1 s, 0) in
realtime, id = CoreGroupId. `CMEOrderEntry` is DELETED and the Server-ctor seeding loop with it:
New Release, Certification and Production publish different limits, so the number is per server
directory. `Context::GetCoreGroup(id)` + `GetCoreGroupId(String16)` (scans set bits, throws when
absent) added; a realtime strategy pins to the row's `StrategyCoreId` - our sim-only Scenario has
no pinning path, so only the accessors port. `EnumerateCoreGroups` skipped like
`EnumerateRateLimits` (C# widget-only). NOTE the flip: a realtime CoreGroup with no `.ratelimit`
file now has Limit 0 - every non-cancel refused until configured - and a CoreGroup with no
`.coregroup` file has an unwritten (all-zero) rate-limit row; the C++ CME server must ship its
`.coregroup` files. C#'s Json resolver index-walk fix is System.Text.Json-specific, nothing to
port.

**PendingNew carries a provisional QuantityAhead** (`e5b8bfc` / report addendum): the Create
branch seeds `QuantityAhead` with the server's own `MarketByPrice64` quantity at the order's
price on its side (Bids for a buy, Asks for a sell), read before the order-row lock; 0 showed
every fresh order at the front of the queue for the whole round trip. The ack overwrites it;
`OnQuantityAhead` unchanged. The simulated-queue publish narrowing in the same commit is
simulator-only.

Verified: build clean, ExecutionTests + DataTests pass; property test (400k interleaved
SendOrder/TrySendOrder ops): SendOrder never refused, window count includes cancels and tightens
creates, Total == sum(Counts) throughout, burst cap holds at 255 without wrap; C#-canonical
`.ratelimit`/`.coregroup` JSON parse and round-trip, absent fields keep -1.

---

## Session contracts the risk layer depends on (C# `1eef81a`+`91afdcf` / report 2026-09-22)

No wire or shape changes; the C++ code was already conformant. C# shipped a
reconcile-on-any-quantity-change `OnOrderState` (`1eef81a`) and reverted it the same day
(`91afdcf`): correct, but it hid the sequence violation. Final form is the two-branch
Acked / else-if Done we already have - byte-identical arithmetic verified against `91afdcf` -
plus a comment stating the contract, now mirrored here. Their leak (12 of 1,316 amend-fills-
on-arrival left 10 long / 20 short reserved forever) was a SIMULATOR bug: it matched first
and acked only the remainder. `ServerSimulator.Enqueue` now acks before `Take` trades; C++
has no simulator, nothing to port.

Two contracts recorded for whoever writes the C++ CME session/adapter (no such code in this
repo yet):
- **Acceptance before trade**: deliver states in execution-report order; never coalesce an
  ack into a fill/cancel/elimination, never reorder a fill ahead of the ack of the version it
  references (sequence on tag 2422 `OrderRequestID`); on recovery replay acks before fills;
  if a venue ever coalesces, synthesise the `Acked` in the adapter - do NOT add tolerance to
  `RiskLayer`.
- **In-Flight Mitigation always on**: log on with tag 9768 = 1 and assert it in the logon
  response; `QuantityFilled` == CME `CumQty`, cumulative across every cancel/replace. Our
  `WriteOrderState` keeps `max(stored, reported)` only as a stale-message guard (already so),
  never to bridge a CumQty reset - a non-IFM reset passed through would over-release the Done
  remainder and silently drop fills from the position ledger.

Day-end audit check (both sides): every order's reserve/ack/fill/done ledger nets to zero,
and no fill carries a quantity differing from the last acked quantity for that order.

---

## Order rate limit (C# `b8b6252`, 2026-09-22)

New shared array `<server>/RateLimits`: `CoreGroupIds.Length()` (64) rows of `RollingRateLimit`,
64 bytes, index == CoreGroupId, server-written. `RateLimit` (16 B: Duration int64 nanos @0, Limit
@8, RateLimitId @12) + 32 byte-buckets each `Duration/31` wide, so the 32 span one bucket MORE than
the window and the count only ever over-states - the safe direction for a throttle. `Total` keeps
the bucket sum so a send is one compare; a bucket refuses at 255 (the burst cap). The server writes
the CME default - **3 s / 500, under the reject line on the stricter reading of CME's window** -
into every CoreGroup row at construction: unlike every other limit, zero blocks everything and
unlimited protects nothing, so the default is the exchange's own number and a live session is
protected before anyone configures it. `RiskLayer::ValidateOrder` throttles server-side per
CoreGroup (a CoreGroup maps to an iLink session, the scope CME throttles), cancels included - one
combined window sized at the tighter line can never breach either exchange line - rejecting
`TooManyOrdersPerSecond` (56, already aligned). Plain ref, no seq bump: the CoreGroup thread owns
the row; readers derive Count at their own clock with `GetCount`, which mutates nothing (a
published integer would freeze the moment the algo stops sending). `CoreGroupId` names enum added
to Data (OS 0, Reserved 1, SandP500 2, Equity 3, Forex 4, Crypto 5).

Verified with a 500k-op property test: no true window ever exceeds Limit, the bucketed count never
under-states the exact window, Total == sum of buckets throughout, burst cap refuses at 255.
Erratum for C#: Spec.md's "400 in 3 seconds" prose is stale - `RateLimit.CMEOrderEntry` is 500.
A C++ server creates and owns the region, so a C# GUI's Rate Limits widget reads it directly.
No EnumerateRateLimits on this side yet (its only consumer is the C# widget).

---

## Single-writer server rows (C# `c7d97d3` / report 2026-09-10)

Controls move to the CoreGroup EXECUTION channel: `ControlRiskLimit` (NEW, 20 B, `ControlType::
RiskLimit = 201`) and `ControlAlgoStatus` are handled by `ReadExecution` - the thread that owns
every row they touch - and `ReadAdmin` does allocation only. `OnRiskLimit`/`SaveRiskLimit` are
DELETED: the server never writes `.risklimit` files (the logging server's audit writer appends the
posted row), and `OnControlRiskLimit` sets only the two maxima + Timestamp in place, so an operator
edit can no longer race a reservation or rewind the working quantities. WIRE: `RiskLimit` is 32 B
(`StrategyId` removed - limits are server-wide); `OrderTarget` is 52 B with `TriggerTimestamp` at
offset 32 (converged with our C++-first change; C# defined the semantics: TriggerTimestamp = NIC
arrival of the message the target reacted to, `OrderHeader.NicTimestamp` = send time). Lockstep
deploy for both arrays. The client now tracks its two clocks off every inbound message and stamps
targets accordingly; fill events share ONE NicTimestamp across the state and its fills so the
audit keeps ring order. `Context::AllocateInstrument(clientId, instrumentId)` is idempotent - a
second allocation leaves the live local position row untouched (it used to re-read the file and
force Paused from the admin thread against a row mid-fill). Server `TargetIsActive` is Amend-only:
a Cancel always equals the acked profile, so the no-op check refused every first cancel (69/69 in
the 2026-09-08 live run). The stale "vendor RX thread" comments are corrected: one thread per
CoreGroup runs exchange reads + client reads; the seq bumps are single-writer correctness, not
locks. Note: `ControlType`'s 200/201 sit outside magic_enum's default reflection range - the
`enum_range` specialization in Allocate.hpp is load-bearing for serialization.

Mirrors the convention in the C# repo's `patch_log.md`. The two libraries talk through shared memory
as separate processes, so an entry here that changes a wire struct, an enum value, a region name or a
ring protocol rule needs a matching entry there.

---

## MaturityType is deleted (C# `6d5ef46`, amendment 2026-09-08)

The type letter in symbols broke lexical-order == maturity-order: every `M`-file sorted before any
`Q`-file, so first-match selectors returned an August monthly when a June quarterly existed.
`MaturityDate` alone identifies a contract (verified across all 187,087 catalog files, zero
collisions), so the concept is gone, not worked around.

New formats: future ticker `"ES 2025-12-15"`; spread legs `"+2025-12-15"`, weight magnitude
between sign and date (`"+22026-07-31"` = weight 2). **Leg-token grammar: the date is the
fixed-width LAST 10 chars; digits between sign and date are the magnitude** - a left-to-right scan
eats the year as the weight now that no letter delimits them (shipped in C#, caught). NO legacy
tolerance here (divergence from C#, deliberate): a maturity token is parsed blindly as a date, so
a lettered future token fails loudly in Timestamp::FromString - migrate the catalog, don't limp.
(A lettered SPREAD leg still parses on both sides: the fixed-width grammar drops the letter into
the ignored magnitude zone - structural, identical to C#.) ShortSymbol is now `"ES Dec25"`.

Deleted: the enum, `FutureHeader.MaturityType` (tail byte after MaturityDate - no other offsets
moved; glaze drops the key), `Future::MaturityType()`, `Spread::Long/ShortMaturityType()`.
Round-trips verified: future, calendar, weighted butterfly, legacy-letter input.

**Deploy note:** symbol-named state on the live server (`.position`/`.risklimit`/`.fill` files)
must be renamed at deploy with the C# migration regexes: token `[DWMQY](?=\d{4}-\d{2}-\d{2})` -> ""
in names and contents, and the JSON line `"MaturityType": ...` removed. Collision-check first.

---

## The spread vertical (C# `2e1ddfa` / report 2026-09-08)

A spread is imaginary: risk, positions and P&L live on the outright legs; the spread instrument
keeps its book, its order flow, and a volume-accounting row. Ported from C#, which is live in sim.

**WIRE (lockstep deploy): `Fill` is 64 bytes with `double Price` at offset 40** — CME assigns leg
fills at increments finer than the trading grid, so a fill is a terminal price fact, never ticks.
`OrderProfile` left the struct; consumers use `fill.Quantity`/`fill.Price`/`fill.Sign()`. Old fill
JSON no longer parses — rotate live `Fills/` and audit files at deploy.

**`LeggedHeader` replaces `SpreadHeader`** in the 128-byte overlay: `LegCount` + six
`{InstrumentHeaderId, Weight}` legs; `AsLegged()` (type-guarded, as are `AsFuture`/`AsForex` now).
Spread symbology builds from the legs, signed-weight tokens, root once:
`"Spread XCME ES +M2025-12-15 -M2026-03-15"` — this string names data rings and `.risklimit`
files, so `LeggedSymbology` matches C# byte-for-byte (round-trip verified).

**Per-leg risk**: `ApplyWorstWorkingQuantityDelta(orderId, sideSign, magnitudeDelta)` is the single
home of aggregate arithmetic; every hook is a one-liner through it and the validator commits through
the same code. Validation: max-order per leg in leg units before TryAdd; phase-1 pure per-leg
position check routed by legDelta's own sign (a buy calendar reserves the back leg SHORT); phase-2
commit. `OnFill` releases the raw fill quantity — per-fill releases + the Done remainder telescope
to exactly the reserved worst, per leg.

**`Server::OnFill(OrderState&, span<Fill>)`**: one atomic event — state + spread accounting fill +
one fill per leg, all position rows locked in fills order (server row then local, released in
reverse), risk released only for non-legged instruments (a spread's own fill is volume accounting;
releasing it would double-release the legs). Vendor contract: one ExecutionReport = one call;
fills[0] = the order's own instrument; leg fills copy the OrderId and rewrite only InstrumentId.

**Allocation unions**: the server allocates a spread's legs first (full client path, no admin echo —
the GetInstrument handshake is one-request-one-reply); the client onboards legs recursively through
GetInstrument (exactly-once via the data-ring early-return); `Context::CreateInstrument`
materializes legs BEFORE its non-reentrant spinlock (self-deadlock, shipped and caught in C#).
`Spread` is not a `Future` any more — no multiplier, no maturity of its own; ±1 calendar weights
only, anything wider throws at construction.

---

## `OrderRisk::MaxOrderQuantity` is the limit, not the bound

C# renamed and re-based this constant after the first port: `MaxOrderQuantity = 55`, the largest
quantity a single order may carry, tested with `> MaxOrderQuantity`. C++ had it as `56`, an exclusive
array bound tested with `>=`.

Both accept exactly 1..55, so nothing was ever misjudged — but the constant is public on both sides
and reads as a limit, so anyone using `OrderRisk::MaxOrderQuantity` as the answer to "how large may an
order be" got 56 in C++ and 55 in C#. The counts array now sizes itself `MaxOrderQuantity + 1` to keep
index 55 addressable and the struct on one cache line; `sizeof` stays 64 and the offsets are unchanged,
so this is not a wire change. `Remove` is private, as in C#.

---

## `3fa223d` — Adopt the C# risk model

The C# side is ahead on risk and its structs are the reference. Six wire-visible changes taking C++
to byte-for-byte agreement, all confirmed by compiling and dumping offsets rather than by eye.

**`RiskLimit` 52 → 36 bytes.** Drops `MaxOrdersPerSession`/`MaxOrdersPerSecond` — rate limits are
enforced nowhere in either language — and gains `WorstLongWorkingQuantity`/`WorstShortWorkingQuantity`,
the reserved exposure held per instrument, signed so long is positive and short negative. Both sides
already agreed through offset 28; they now agree at every offset.

The glaze meta previously omitted `Timestamp` and `StrategyId`, so neither survived the
`<symbol>.risklimit` round-trip: a strategy-scoped limit silently became server-wide on the next
restart. All eight fields are in the meta now.

**`OrderStateReason`.** Why a state is being published; `Filled` onwards is terminal. It occupies
byte 50 of `OrderState`, which was the first reserved byte, so the struct stays 60 bytes — the kind
of drift a `sizeof` assert can never catch.

**`OrderRejectedReason` renumbered from 45 up** to match C#: `TooManyActiveTargets` enters at 45,
`QuantityExceedsRiskLimit`/`PositionExceedsRiskLimit` split the old `QuantityTooLarge`/
`PositionTooLarge`, `ExceptionThrownByRiskLayer` moves to 63. These are bit positions in a
`Bitset64`, so before this a rejection crossing the language boundary decoded as a *different reason*.

**`OrderRisk` (64 B), new.** Counts how many unacked targets are live at each absolute quantity, so a
slot's worst case is the highest live quantity rather than the last one sent — a pipelined amend
10 → 3 → 7 keeps reserving 10 until the 10 retires. `Context` gains `<serverName>/OrderRisks`,
server-owned, keyed by `OrderId::GlobalIndex`.

**`RiskLayer` reserves on send, releases only on an exchange-originated event.** `OnOrderState`
retires an ack and releases on `Done` rather than on a reason match, so a cancel carrying a label the
switch doesn't know cannot leak its reservation permanently. `OnFill` converts reservation into
position. `OnOrderRejected` retires exactly the target the exchange named. `Server` calls all three at
the same points C# does.

Two fixes carried across that were not asked for but are load-bearing:

- `ValidateOrder` returns before taking any mutable ref when the source is not `Server`. A client maps
  those arrays read-only, so without it every client order comes back `ExceptionThrownByRiskLayer` —
  the first open item in the C# patch log, which this port would otherwise have inherited.
- `OnRiskLimit` preserves the live working quantities instead of the sender's copy. The GUI
  read-modify-writes the whole struct, so an operator edit would rewind the ledger to whenever the
  dialog opened.

**Known divergence.** C# `RiskLimit.GetMaxLimits`/`GetMinLimits` stamp `Clock.Now`; C++ `Clock` lives
in `Provider` and `RiskLimit` in `Execution`, so the factories cannot reach it. `Timestamp` is left at
`MinValue` rather than reaching for `Timestamp::UtcNow()`, which would reintroduce the
wall-clock-in-a-backtest bug the C# patch log records fixing. Moving `Clock` to `Tools`, as C# has it,
would close this properly.

---

## `a7b2717` — Match the C# wire structs, and key instruments by exchange id

`Order.hpp` did not compile: `TimeInForce` was declared twice, once matching the C# values (`Day = 0`)
and once with the old numbering.

Three structs had the right size but the wrong field order, which no `sizeof` assertion can catch.
`Fill` had `FillType` and its padding ahead of `FillId` and `OrderProfile`, so C# would have read the
fill id out of the padding. `OrderState` and `OrderTarget` were missing `TimeInForce` entirely and
spent the byte on reserved padding instead.

`OrderTargetAction`/`OrderTargetStatus` had no default initializers, so a default-constructed
`OrderTarget` left them indeterminate.

Separately, `AllocateInstrument` carries `ExchangeInstrumentId` and `LoadInstruments` resolves the
header id through it. A header id is only an instrument's index in the definition file the catalog was
built from, so it moves whenever that file is republished and can name a different contract on the
next run — the venue's id stays with the contract for its life. An instrument no longer listed is
reported and skipped rather than restored onto whatever now occupies its old slot.

---

## `29cae32` · `9495980` · `4d756e2` · `8b41693`

- **`ServerContext` owns `ClientsDirectoryPath`/`InstrumentsDirectoryPath`.** Both were rebuilt inline
  on every call and neither was ever created. `SaveClient`/`SaveInstrument` open their stream in append
  mode, which fails silently when the parent directory is missing, so the first save wrote nothing and
  `LoadClients` then found no file. Also replaced the exchange-id lookup map with a scan of the
  instrument headers — the map was a second copy of shared-memory state and could drift from it.
- **Top instrument id reserved as `NoInstrumentId`.** An id carrying no instrument had to borrow a real
  value, and 0 is a real instrument. Reserving the top of the *field* rather than the top of today's
  allocation keeps the sentinel meaningful as the allocated space grows.
- **Risk limits accepted over the admin channel** — write to shared memory, forward to the owning
  strategy, append to the per-symbol `.risklimit` file that `ServerContext::AllocateInstrument` reads
  back at startup.
- **`GetCoresSharingLastLevelCache`** reads the kernel cache topology so a pipeline's threads can share
  one complex; **`StringN` gains `<=>`**.

---

## `6cfc873` — Path-join the remaining shared-memory region names

Three sites named the `ServerHeader` letterbox and two still concatenated, so `ServerContext::Connect`
published into one region while `Context::_serverHeaderBox` read a different, empty one.
`EnsureConnected()` then spun forever on a box nobody writes, hanging both the `Server` and `Client`
constructors. `Client::_serverMarketsByPrice` had the same mismatch against `Context::_marketsByPrice`.

Mismatched names never error — `CreateOrOpen` just makes the second region — so the symptom is a hang
or an empty read a long way from the cause. Grep every region-name construction site at once.

---

## `35dbd24` — Persist client sockets across client restarts

A client socket was disposed a second after its process died, and `ServerSocket::Write` dropped
anything addressed to a non-`Open` client. So a fill arriving before the client reconnected was lost
from the client *and* from its audit, since the logging server taps the same region. That is exactly
the iLink3 retransmit window.

Client sockets now outlive their client process: a dropped client goes `Detached` rather than
`Closed → Disposed`, the socket stays mapped and writable, and reconnect reuses it. Gated by
`ServerHeader::Persistance` (wire field, default true).

**Nothing clears shared memory any more.** `Reset()` cannot work as a synchronisation mechanism: it
clears the region and *one* side's cursors, but the peer's live in another process and are
unreachable. Both sides recover instead — `Protocol::SkipRing` walks the ring to the writer's head, so
a writer resumes the existing sequence space rather than restarting at 0 (which reads as stale
forever to anyone parked higher) and a reader parks at the head rather than replaying a backlog it
must not re-apply.

The reader skipping the backlog is deliberate: `Fill` is an event and re-delivering it double-counts,
whereas the client's authoritative state is the `OrderState`/`PositionHeader` arrays, which the server
updates regardless of client liveness. The buffering exists so the **audit tap** sees the fills.

`Protocol::ReadRingSeq` factors out the wrap/magic redirect so the read, skip and probe paths resolve a
cursor identically; `GetReadStatus` checks magic to match. A probe that disagreed with the read would
spin or strand a channel permanently, since neither side advances to correct it.

**Contract for strategies:** treat `Position::Header()` as the truth for position and P&L, never an
accumulator fed by `Fill` callbacks. Fills landing while a strategy is down are real, are in the audit,
are already in the header, and will never arrive as callbacks.

---

## Open / known incomplete

- **Nothing here has been executed.** `Provider/Main.cpp` has no run loop — it calls `Connect()` and
  returns — so neither the fresh-start nor the reload path has run. Everything is verified by reading
  and by compiled offset dumps.
- **`DefaultServerHeader.ServerName` is `"ServerName"`**, which `ServerContext::ThrowIfInvalidServerName`
  rejects; it needs the full `/mnt/S/Servers/<Mode>/<name>` path.
- **No geometry check on socket re-attach.** A client reconnecting with different channel lengths (e.g.
  `CoreGroupIds` changed between runs) leaves the existing views pointing at wrong offsets.
- **`Persistance = false` is untested** and `OpenClient` still calls `Reset()` on that path, clearing
  the region after the client already recovered its cursors — leaving the client deaf. Deliberate.
- **A server restart while a client is still running fails at construction**: `ServerContext::Connect`
  throws when the `ServerHeader` letterbox is non-empty, and that region survives while any client maps
  it. Pre-existing, but it is the scenario persistence is aimed at.
- **`Clock` lives in `Provider`, not `Tools`**, so `Execution` cannot stamp simulation time — see the
  known divergence under `3fa223d`.
- **`csharp-handoff.md` is written for the opposite direction** (C++ → C#) and predates the risk-model
  port. Treat this log as current where the two disagree.
