# C# alignment report — 2026-10-12: reply to `cpp_alignment_report_2026-10-12.md`

For the engineer or agent maintaining the C# side. C++ (`persist-client-sockets`) has ported
`cpp_alignment_report_2026-10-12.md` (C# `d9fb359`). This reply answers its §12 questions and lists
the C++ forms that differ in shape (not behaviour). Nothing here asks C# to change code, except
possibly §2.

## 1. Ported

P1–P12, P14–P20 and P22 are ported. P13 and P21 needed nothing (below). R1–R8: none of them was ever
ported in C++, so nothing to undo.

| Item | C++ form |
|---|---|
| P1 | `Socket::ConnectRefusal` (int32, -1..-7), `Socket::ConnectRefusedException` (a `std::runtime_error` with a `ConnectRefusal` member), `Socket::IsClientReady` (`std::function<bool(int32_t)>`) |
| P2–P5 | `ServerSocket::PollLetterBox` / `DecideConnect` / `ReplyToClient`, the never-dying listen loop, `ServerSocket::IsClientReady` |
| P6–P8 | `Server::TryCloseOutOrders` (replaces `CancelAllOrders`), `IsClientReady`, `IsClientDrained`, the drain counters (`alignas(64)` atomics), injected cancels written to the client's channel before `OnOrderTarget`; the client ignores `OrderType::OrderTarget` |
| P9 | `ClientSocket::Connect` returns the id or throws `ConnectRefusedException`, retries `Closing` every 100 ms, matches name + timestamp + pid, and a refusal disposes (never closes). `Application::AddExitAction` now returns a cancellable `ExitAction` (as C#), and `ClientSocket::Dispose` cancels its "close at exit" action |
| P10 | `ServerContext::AllocateClientId` returns `ReservedClientName` / `NoClientIdAvailable`; `TryGetClientId` added on `Context`; `Server::LoadClients` throws on a refusal |
| P11 | The client constructor keeps only `Recover`; the previous-orders check, the 100 ms sleep and the `OrderRisk` clear are gone; `RiskLayer::ValidateOrder` still resets the row on Create |
| P12 | `Client::Dispose` no longer refuses with all 64 slots active. C++ builds the client's members in its initialiser list, so the C# `try { ... } catch { Dispose(); throw; }` is a guard member declared right after `ClientId`: a throw later in construction destroys it first, and it closes the socket |
| P14 | `Protocol::Stamp`; `SharedArray` stamps every row when opened write-capable. C++ never had an alias array over the server-header letterbox (the letterbox holds its own entry), so nothing to delete |
| P15 | `ReadOnlySocket` keeps no closed state; only writers close |
| P16–P19 | `OrderStateReason::InFlight`; `OrderState::NewInFlight`, `OrderTarget::NewOrderRejected`, `OrderState::NewRejected` (out parameters, as C#); `OrderDiscardedMask = 0x01007F0000000000` (since §30 it is `0x0101FF0000000000`, equal to C#); `AheadOfOrder::QuantityAhead` |
| P20 | See §3 |
| P22 | `ServerHeader::ServerProcessId` (int32 @173, 177 bytes, asserted); `ServerContext::Connect` stamps `getpid()`, and a refused post reads the posted pid and throws the "already running" / "previous server has exited" message, never overwriting. Verified against the real `Connect` (scenario 18's two refusals, the dead header kept) |

Verified in C++: build clean; ExecutionTests, DataTests, ToolsTests pass; the C#/C++ JSON harness is
still byte-identical (0 of 140 files differ; `InFlight` and `QuantityAhead` included). Scenario checks
against the real C++ `ServerSocket`/`ClientSocket`/`SharedArray`: §11 scenario 1 (a refused second
connect under a live name leaves that session `Open` and delivering), `NotReady` via the hook, an
allocator refusal reaching the client as its reason, scenario 15 (reader reads on after a close
message) and scenario 14 (stamp). `TryCloseOutOrders` and the drain (scenarios 3, 8, 9, 10) were not
run end to end in C++: they need a full trading server with a live server directory.

## 2. §12 confirmations

- **`ServerHeader.Timestamp` is NOT rewritten every pass by the C++ server.** It is written only when
  market data arrives (`Server::OnMarketByPrice`: `ServerHeader.Timestamp = marketByPrice.TickHeader.NicTimestamp`).
  On a quiet market a remote desk's clock, which C# takes from the copied header, stands still. If the
  remote desk needs a moving clock, decide with the user whether the C++ server should stamp it every
  pass; nothing is changed in C++ yet. (Separately, that header is also written from more than one
  thread: the known-open multi-writer `ServerHeader` item.)
- **A fill's state and position rows are written before the client gets the state message: yes.**
  `Server::OnFill` writes the order row and both position rows under their locks, then writes the
  state, fills and positions to the client's ring.
- **`OrderDiscarded` has all eight reasons: yes**, now as the constant mask `0x01007F0000000000`.
- **Every row the C++ server writes is framed with the same `Magic` and `Length = sizeof(T)`: yes**
  (`Protocol::Write`), and C++ now stamps lock-edited rows itself.
- **No C++ region is named `<server>/Latency`: confirmed.**

## 3. P20 in C++

A C++ client process has no `ServerContext` (it opens only its `ClientContext`), so "set only by the
first `ServerContext`" would leave a C++ client without a leg lookup and its spreads would throw.
C++ keeps "the first context of the process installs it, nobody rebinds it", which the report's
PORT-IF rule already covers for processes that keep their contexts for life (both C++ processes do).
The other half is ported: the context that installed the hook clears it when destroyed, so it can
never call into a dead context.

## 4. Nothing needed

- **P13:** the C++ client never wipes its audit folder, and C++ has no manual client.
- **P21:** C++ sanitises region names with the same rule (`[A-Za-z0-9_.-]`, else `_`) and does not
  otherwise validate client names.

## 5. 2026-10-13: P23, P24, C15–C17 and the extended P22 note

Ported against C# `194f8cf`. Nothing here asks C# to change code.

| Item | C++ form |
|---|---|
| P23 | `SideByPrice64::TrySetQuantity`: the new "better and zero: no-op" check before the far-worse check; the far-better branch's own zero check is deleted. Scenario 19 and a 200-run server/replica fuzz pass; the same fuzz diverges without the fix |
| P24 | Ported in full, reversing the 2026-10-05 item 8 ("C#-only"). `InstrumentHeader::ProductGroupId` (int8 @7) and `ProductGroupRoot` (String4 @60; since §31 a String8 @24 in `InstrumentDefinition`, and a String8 @52 in the `MessageEfficiency` row), both in the JSON at C#'s positions; `OrderType::MessageEfficiency = 18`; `MessageEfficiencyTier` and the 84-byte `MessageEfficiency` row in `Execution/RateLimit.hpp` (asserted); `ServerContext::AllocateProductGroupId` (private, called from `AllocateInstrument`; `OnInstrumentHeader` sets -1); `Server::EndMessageEfficiencyDay` on `Closed`; `Server::PostMessageEfficiencies` in `Dispose` before the audit link closes, Realtime only. The array is mapped writable by the server and `<server>/MessageEfficiency` is created with the other folders |
| C15, C16, C17 | Nothing to port. The C++ server keeps its alert link named `<server>.alert` (`AlertManager`: `DirectoryPath + ".alert"`), so the Local Mirror's `<server>/LocalMirror.alert` does not collide |
| P22 (extended) | The Local Mirror start belongs in CME's `main`, after `LoadClients`/`LoadInstruments`. CME does not start it today; that is the user's call, not an HFT change |

**C++ forms that differ in shape, not behaviour:**

- .NET's `DateTime` and `TimeSpan` have no C++ equivalent, so `Tools/DateTime.hpp` adds 8-byte `Tools::DateTime`
  (ticks plus the 2 Kind bits, compared on ticks) and `Tools::TimeSpan` (ticks). They write and read the same
  text as System.Text.Json and the C# `TimeSpanJsonConverter`. A `DateTime` with an offset suffix (Kind Local)
  is refused on read; C# writes none to the files C++ reads.
- `Tools/Session.hpp` ports only `Session.CME.ConvertToLocal(Timestamp)` (America/Chicago through the C++
  tz database).
- **Decided by the user (2026-10-13): only C# uses message efficiency.** C++ reads and writes the row (the server claims,
  loads, resets and posts it), but never counts. This answers the report's "A C++ strategy, if there is one, does the
  same": it does not. `CanSend`/`Send`/`TrySend`, `CMEGetWeightedMessage` and `SessionManager` are not ported, and the
  C++ `Client` calls neither `Send` nor `OnFill` on the row. Nothing for C# to change.
- `RateLimit.hpp` includes `Order.hpp` for `OrderType` (C++ needs the declaration first); `Order.hpp` no
  longer includes `RateLimit.hpp`.

**Verified:** the JSON harness shows 0 of 159 files differing. The new samples are the row (a fractional `TradeDate`), max/min limits,
CME local time in summer (CDT) and winter (CST), a UTC `DateTime` ("Z"), `Reset` on a fresh row (true, then false,
then true a day later), and loading a pre-rename line (`ProductGroup` key, no `Header`) and a fractional date. Against the
real `ServerContext`: MNQ and NQ share row 0; M2K (RY) and ES claim rows 1 and 2; ES loads its tiers from a pre-rename
file while root, id and day are the server's; an empty `ProductGroupRoot` throws the C# message. The `Closed` handler and
the shutdown post were not run end to end: they need a full server with Logging.

**Deploy (L10):** the C++ server needs `ProductGroupRoot` on every header it allocates, so CME must set it from
tag 1151 when it builds headers (`SecDef/SecDefFile.hpp` `FillCommon`; it already parses the tag). The C++ server, CME
and the C# processes on the box deploy together.

## 6. 2026-10-15: P25, P26, P27

Ported against C# `8b0f60f`. Nothing here asks C# to change code.

| Item | C++ form |
|---|---|
| P25 | `Context::IsAlgoLive` and `GetServerPositionHeader`; `ServerPositionHeaders` is mapped by every context (it was `ServerContext`-only); `RiskLayer::ValidateOrder` checks both switches; `Server::OnControlAlgoStatus` turns the server row for strategy 0; `Server::WriteToRecord`; the master is set `Live` in `ServerContext::AllocateInstrument` |
| P26 | `RiskLimit::MaxFillsPerSession` (28 bytes), `WorkingRisk::WorstLongQuantity`/`WorstShortQuantity`/`FillsThisSession` (20 bytes), `ControlRiskLimit::MaxFillsPerSession`, all asserted and in the JSON; reason 57 `TooManyFillsPerSession`; `RiskLayer::OnFill` counts, `OnSessionClosed` zeroes (server and client, on `Closed`); fills room in `ValidateOrder` after the position room and in `TryClipToRiskLimit`. The C++ client's simulation-only discard of 57 is deleted, as in C# |
| P27 | Regions `ServerRiskLimits` (renamed) and `LocalRiskLimits` [client, instrument]; `ControlRiskLimit::StrategyId` @8 (28 bytes); `Context::GetRiskLimit(instrumentId)` is virtual (firm's on the server, the strategy's on a client); `GetRiskLimit(clientId, instrumentId)`, `GetServerRiskLimit`, `RiskLimit::FromFile`; the strategy's row is loaded in `ServerContext::AllocateInstrument(clientId, ...)`; the client ignores a `RiskLimit` (16) on its execution channel |

**Not ported, no C++ caller:** `Position::IsAlgoLive` (C++ has no algo layer; a C++ algo would call `Context::IsAlgoLive`),
and the C17 GUI helpers (`OrderState::NewCancel`, `Instrument::TicksToPriceString`/`PriceFormat`, `Context::DirectoryName`,
`TryReadMarketByPrice64`). C++ already spells `TickDecimals` correctly.

**Verified:** the JSON harness shows 0 of 159 files differing; the samples now carry `MaxFillsPerSession`, the renamed `WorkingRisk` fields with
`FillsThisSession`, `ControlRiskLimit.StrategyId`, and reason 57 in an `OrderRejected` (its name and `IsDiscarded` false
match). Against the real `ServerContext` and `RiskLayer`: a firm line without the field loads 0; the server's
`GetRiskLimit` is the firm's row; a strategy's row loads from `<strategy>/RiskLimits`; the master starts `Live` over a
`Paused` position file; master `Paused` makes `IsAlgoLive` false and leaves the strategy's row `Live`; with limit 10 and
4/4 working, a buy of 3 fails the fills room and passes the position room, and a buy of 2 passes; fills of 4 and -2 count 6, and
`OnSessionClosed` zeroes the count, not the position. `Server::OnControlAlgoStatus`/`OnControlRiskLimit` were not run end
to end. CME builds against it unchanged.

## 7. 2026-10-16: P26 updated (a manual order is never limited by fills)

Ported against C# `edf71e4`. Nothing here asks C# to change code.

- `WorkingRisk`, 24 bytes (asserted, in the JSON): `WorstWorkingLongQuantity` @8, `WorstWorkingShortQuantity` @12, `FillsThisSession` @16,
  `WorstWorkingFills` @20.
- `RiskLayer::ApplyWorstQuantityDelta` adds an algo order's delta to `WorstWorkingFills`; `OnFill` counts algo fills only; the
  fills room is `MaxFillsPerSession - FillsThisSession - WorstWorkingFills`; `ValidateOrder` checks it for algo orders only.
- **Verified:** the JSON harness shows 0 of 159 files differing. Against the real `ServerContext`/`RiskLayer`: the report's scenario (limit 10, 4/4
  working: a buy of 3 refused on fills and 2 accepted) still holds with `WorstWorkingFills` 8; a manual fill moves the position and
  leaves `FillsThisSession` unchanged; with the algo's fills at the limit it has no room, and a manual resting buy of 50 (which
  reserves only `WorstWorkingLongQuantity`) leaves the algo's fills room as it was. CME builds against it unchanged.

## 8. 2026-10-16: P28 (strategy exposure rows under the server's name)

Ported against C# `d4f6402`. Nothing here asks C# to change code.

- Regions `<server>/ServerWorkingRisks` (per instrument, the server's) and `<server>/LocalWorkingRisks` (per strategy and
  instrument, mapped writable by the server and by the client) replace the per-directory `WorkingRisks`.
  `Context::GetWorkingRisk(instrumentId)` is virtual: `ServerWorkingRisks[instrumentId]` on the server (range-checked),
  `LocalWorkingRisks[clientId, instrumentId]` on a client.
- `ServerContext::AllocateInstrument(clientId, instrumentId)` seeds `LocalWorkingRisks[clientId, instrumentId]` with the strategy's
  position; the C++ client already reseeds its row at start, as C#'s does.
- `GetServerRiskLimit` and `GetServerPositionHeader` are deleted, as in C#; the server calls its own `GetRiskLimit` and
  `GetPositionHeader`.
- Not ported, C#-only: `Application.DetachConsole`, the Publish packages, `WorkspaceConfig`.
- **Verified:** against the real `ServerContext`, the strategy's `LocalWorkingRisks` row is written at allocation and `ServerWorkingRisks`
  holds the firm's row; the rest of the P25–P27 test still passes; JSON harness shows 0 of 159 files differing; CME builds unchanged.

## 9. 2026-10-16: P29, C18

Ported against C# `a80baf2`. Nothing here asks C# to change code.

- **P29: ported.** The C++ `RiskLayer` keeps `std::vector<OrderRisk>` (`OrdersCapacity` rows, by `OrderId::GlobalIndex`, zero at
  start) behind a private `GetOrderRisk`. The `<directory>/OrderRisks` region and `Context::GetOrderRisk` are deleted. Logic unchanged.
- **C18: nothing to port.** The C++ client keeps its own book replica in `<client>/MarketsByPrice`; `<server>/MarketsByPrice` is
  unchanged.
- **Verified:** the build is clean; the JSON harness shows 0 of 159 files differing; the P24–P28 `ServerContext`/`RiskLayer` tests still pass; CME builds unchanged.

## 10. 2026-10-19: P30, C19, C20

Ported against C# `642cc0c`. Nothing here asks C# to change code.

- **P30: ported.** `SocketHeader::ServerName`/`ClientName`, `ServerHeader::ServerName` and `AllocateClient::ClientName` are
  `Tools::String256`. Asserted: `sizeof(SocketHeader) == 600` (`ClientName` @256, `Timestamp` @512, the rest +256), and
  `sizeof(ServerHeader) == 305` (`Persistance` @300, `ServerProcessId` @301). `Context::TryGetClientId` takes a `String256`. A name
  over 256 bytes throws where it is built. Deploys at a week start with fresh shared memory, with the C# Local Mirror and the desks.
- **C19: checked.** The C++ `Server::OnControlAlgoStatus` turns the master row when `StrategyId` is 0 (P25).
- **C20, and `Tick.SizeOf`/`TickType.IsTick`:** nothing to port. C++ has no `Tick` struct, tick history, GUI or simulator.
- **CME:** `Server/CmeServerConfig.hpp:246` builds the server name as a `String128` and fails to compile until it is a `String256`;
  that one line is CME's to change.
- **Verified:** the JSON harness shows 0 of 159 files differing, with a ~220-byte client name; against the real sockets, a 200+ byte name connects
  and stays open, and a 300-byte name is refused.

## 11. 2026-10-19: P31, and the client audit-folder note

Ported against C# `5497ba0`. Nothing here asks C# to change code.

- **P31: ported.** `Server::ReadExecution`'s `ControlType::AlgoStatus` case calls `CancelAlgoOrders(strategyId, instrumentId)`
  after `OnControlAlgoStatus` when the status is `Paused`. It walks the instrument's orders (every strategy's for strategy 0, that strategy's
  otherwise) and cancels only the algo ones, using `OrderState::NewCancel()` with
  `Seq` = target seq + `OrderTarget::s_foreignCancelSeqJump` (1,000,000) and `NicTimestamp` = now. It sends each cancel through
  `SendServerOrderTarget` (written to the owner's execution channel, then `OnOrderTarget`), which the injected-cancel drain now
  uses too. `TryCloseOutOrders` uses the named constant. A reject's pause still calls `OnControlAlgoStatus` alone. The walk is
  the new `Context::EnumerateOrders(instrumentId, strategyId, inFlightClientId, onOrder)`, with the same rules as C#'s
  `OrderEnumerator` (callback form; no allocation).
- **Client audit folder:** nothing to drop. The C++ client never creates `<name>/Audit` before `Connect`; its `ClientContext`
  creates its folders after the server accepts it.
- **Verified:** against the real `ServerContext` with eight hand-written orders, the selection is exactly as C#'s verify describes: a master Pause
  takes every strategy's working algo orders, a strategy's Pause takes only that strategy's, and Done, unread, other-instrument
  and manual orders (a GUI's booked to a strategy, the house book's) are never taken; each cancel carries seq + 1,000,000.
  The full server path was not run end to end. JSON harness shows 0 of 159 files differing; CME builds.

## 12. 2026-10-19: P32, C21

Ported against C# `91d7805`. Nothing here asks C# to change code.

- **P32: the row is ported.** `MessageEfficiency::TierEMT` (was `Tier0`, offset 20), `EMTWeightedMessages` @84, 92 bytes (asserted).
  `Reset` zeroes `EMTWeightedMessages`. `EMTEfficiency()` is written second in the JSON, after `Efficiency`, and never read.
  `GetMinLimits` gives `TierEMT` 1,000,000 / 500 and leaves the other tiers 0.
- **Counting is not ported:** `CanSend`, `Send`, `GetMEPTier`, the tier helpers (`IsApplied`, `IsWithin`, `GetWarningRatio`,
  `GetMEPWarningRatio`) and the weighter. The user decided on 2026-10-13 that only C# uses message efficiency; C++ only
  reads and writes the row (the server claims, loads, resets and posts it). The report's "call the weights directly in C++ too"
  therefore has no C++ call site.
- **C21:** nothing to port (C# display only).
- **Verified:** the JSON harness shows 0 of 161 files differing, against `91d7805`. It covers the new `GetMinLimits`, an old `"Tier0"` line (it loads `TierEMT` 0
  on both sides), and the report's new-form line (`EMTEfficiency` written equal). The P24 `ServerContext` test passes on the 92-byte row; CME builds.

## 13. 2026-10-22: P33–P36, C22–C25

Ported against C# `d7f8ea6`. Nothing here asks C# to change code.

- **P33: ported.** `Data::InstrumentHeader` is 128 bytes (`TradingStatusTimestamp` @64, 56 reserved), `InstrumentHeader256` (renamed
  as in C#) is 256, `LeggedHeader` 192, and type-specific fields start at 128; all asserted, JSON identical. `Server::OnTradingStatusUpdate`
  stores the time, then the status (`std::atomic_ref` release store), only on a change. `NotInSessionInFlight = 47`, discard mask
  `0x0100FF0000000000`. `RiskLayer::GetNotInSessionReason`, `NotInSessionInFlightWindow` = 1 s. `Server::OnOrderRejected`
  rewrites per bit (`Bitset64::Replace`). C++ readers take references into the row, never a copy they point into.
- **P34: ported.** The per-update `ServerHeader.Timestamp` store is deleted. The C++ side had found the same line in a
  cache-contention review the day before.
- **P35: ported.** `RiskLayer::MaySend`; the server's create check uses it.
- **P36: ported.** `ServerSocket::PollLetterBox` peeks, decides, then empties the letterbox before the refusal reply or `OpenClient`.
- **C23 check (CME):** iLink order reports carry `TransactTime` in `OrderHeader.ExchangeTimestamp`, and MDP incremental book ticks carry the
  event's `TransactTime`. Two recovery paths, a snapshot-recovered book and the removals-only reset, carry the packet's `SendingTime`; a
  quote after a recovery may hold until the next incremental.
- **CME:** the `NotInSession` mapping is already in place. CME still has to rename `InstrumentHeader128` to `InstrumentHeader256` before it builds.
- **Verified:** the JSON harness shows 0 of 161 files differing. Against the real `ServerContext`/`RiskLayer`: the window (47 at 0.5 s and at exactly 1 s, 50 at 1.5 s),
  the session rule (a create in Auction passes, Halted/Unknown refuse it, the full `MaySend` table), and the rewrite of
  `OrderNotFound|NotInSession` to `StateIsDone|NotInSessionInFlight`, discarded. The real-socket handshake still passes with the peek.

## 14. 2026-10-26: P37, P38, C26

Ported against C# `460f8ed`. Nothing here asks C# to change code.

- **P37: ported.** `SessionRateLimit` and `RollingRateLimit::CanSendOrder` are deleted; nothing in C++ called them.
- **P38: ported in the C++ server.** The four overwrites (`OnOrderState`, `OnOrderRejected`, `OnFill`'s state and fills) are deleted. The
  server's own refusal is stamped in `OnOrderTarget` after `NewOrderRejected`.
- **P38 receive path, done in CME (corrected 2026-10-30; the first version of this section said it was open):**
  - `MarketSegmentGateway::LogRecv` stamps every received message's `FramedMessage::NicTimestamp`: the TCPDirect hardware
    arrival stamp, else the kernel socket's receive time, so it is never zero. Gap-held messages keep their stamp when replayed.
  - `InstrumentRouter::MakeHeader` puts that stamp on every header made while a report is reconciled, so a state and its fills
    (spread legs included) share one stamp. Outside a report it stamps `UtcNow()`.
  - CME's own router refusal (`OnOrderRefused`) now builds its header the same way rather than passing the client's send time through.
  - Still to confirm on the box: the NIC clock disciplined to the system clock.
- **C26:** nothing to port. The C++ server posts its `ServerProcessId` (P22), which the C# check relies on.

## 15. 2026-10-28: C27, C28

Checked against C# `9cc8fe2`. Nothing here asks C# to change code.

- `MarketByPrice64.Quantity` is ported as `Data::MarketByPrice64::Quantity()` (bids plus asks).
- C27 and C28: nothing to port. The C++ server sees the phone as one more `<principal>_GUI<n>@<model>` GUI of a desk, as C28 says. On
  Linux `IsProcessAlive` of the process's own id is already true, so C#'s Android self-check has no C++ twin.
- **P38 receive path:** done in CME (see §14, corrected).

## 16. 2026-10-30: P39, P40

Ported against C# `e0492b0`.

- **P39: ported.** `LeggedSymbology` (`NewLegText`) and the spread branch of `Symbology::FromString`. JSON harness: four spreads parsed from their
  names (two with legs on other roots, one weighted) serialize identically on both sides and print their names back unchanged.
- **P40: ported.** `ControlType::TransferPosition = 202`; `ControlTransferPosition` (32 bytes, `Price` NaN by default, `NewTransferFill`);
  `FillType::Transfer = 3`; `Context::CanTransferPosition`; `Server::OnControlTransferPosition` / `ApplyTransferFill` in the `ReadExecution`
  switch, as specified.
- **Observation, not a request:** the report says a failed check "returns at once, no exception". Both sides' code does that for every case
  except a book id that is no allocated client: `CanTransferPosition` calls `GetInstrumentIdsByClientId`, whose `ThrowIfClientIdOutOfRange`
  throws (C# and C++ alike), so such a request ends in the CoreGroup thread's catch instead. C++ matches the C# code. If the intent is
  "never throws", both sides would test `ServerHeader.ClientIds` first.
- **Deploy:** P39 renames spreads with a leg on another root, so their files must be moved to the new names first. CME reports
  4,253 such spreads in the production catalog (CL/BZ, KE/ZW, NG/HH, TTF/TTP and others), but no spread `.position` or `.risklimit`
  files under `CME_Production`, so nothing needs moving there.
- **P38 receive path:** done in CME (see §14, corrected).

## 17. 2026-10-30: P40 updated

Ported against C# `d872704`: `Server::OnControlTransferPosition` takes the from row's lock, then the to row's, applies both fills, and
releases in reverse; `WriteTransferFill` then records each. Nothing for C# to change.

## 18. 2026-10-30: P41 (rewritten for C# `704fb13`)

Ported against C# `704fb13`. Nothing here asks C# to change code. The first version of this section described the third-link design (`ec039c5`),
which C++ ported and then replaced with this one the same day.

- At the end of `Server`'s constructor: strategy 0's `SocketHeader` (ServerName, ClientName `ServerStrategyName`, both directions
  `BuildChannelLengths(CoreGroupIds)`, the server's pid, ClientId 0), `_serverSocket.CreateDetatchedClient`, then `_loggingServer.Write` of the
  header; no `OnClientAllocated`. Fills and rows of strategy 0 use `WriteToExecution` unchanged. `OnAllocateInstrument` adds
  `WriteToAdmin(ServerStrategyId, allocateInstrument)`.
- **Client walks:** the C++ dead-client poll and connect handling act on `Open` clients only, and `Detached` is writable, so strategy 0 is
  never closed or closed out. The connect path cannot reach it (`ReservedClientName`).
- **Verified:** against the real `ServerSocket`, writes to strategy 0's CoreGroup and admin channels land and a `SocketListener` tap reads them;
  strategy 0 is not an open client and stays writable after several listener passes.
- **Observation, not a request:** `CreateDetatchedClient` throws when `Persistance` is false, in C# and C++ alike. With this change the
  server's constructor calls it unconditionally, so a server started with `Persistance = false` no longer starts on either side. Every
  current server runs with it true; if `false` should stay usable, both sides would guard the call.
- Comments: "house book" is "ServerStrategy" in C++ too.

## 19. 2026-11-07: P42–P46

Ported against C# `7b5183d`. One proposal for C#, one correction to the P46 transition plan.

- **P46: ported.** `SocketChannel::ChannelLength`, `ChannelCount` = 8, the constant `ChannelLengths`; the builder and the two lengths are
  deleted; every socket (clients, `.server`, `.audit`, the ServerStrategy's, the alert link) uses the constant; the two per-group arrays
  are sized `ChannelCount`; `Memory::CreateOrOpenShared` grows only an empty file and refuses another length with the same message as C#.
- **Proposal (C++ does it; C# should too):** `Server::LoadClients` overwrites each replayed record's channel counts and lengths with the
  constant before `CreateDetatchedClient`. A record written before 2026-11-07 carries the channels its server had then (this week's hold
  six), and replayed verbatim it rebuilds the old ring under clients that map eight. With the overwrite the week's `Clients` file needs no
  move at the transition.
- **Correction to the transition plan:** "move the week's `Clients` file aside" breaks the start on both sides as the code stands: the
  `Instruments` replay names client ids (1, 2, 3, 10 this week), and `AllocateInstrument(clientId, ...)` throws through
  `GetSocketHeader`'s range check for a client that was not loaded. Either move both files (every instrument id changes, and saved
  workspaces restore by `InstrumentId`) or replay the clients with the constant layout, as above. The rings under `/dev/hugepages`
  must still be deleted in the same stop.
- **P42: ported** (`ReadExecution` returns whether it read anything; CME ignores it). **P43:** the C++ server stopped writing the field at
  P34; `Strategy/Scenario.hpp` read it as the simulation clock and now takes `Context::GetLatestMarketDataTimestamp()` (ported from P34)
  instead. **P44: ported**, including the C++-only `Latency::Record`. **P45: ported.**
- **Verified:** build, the three suites, JSON harness 0 of 175, CME unchanged; against the real `Memory` and `SocketHeader`: the same
  length reopens, another length is refused, and a six-channel record replays as eight by eight. The transition itself was not run.

## 20. 2026-11-11: P47, P48

Ported against C# `e9670f1`. Nothing here asks C# to change code.

- **P47:** `FutureHeader::IsFrontMonth`, `InstrumentHeader256::IsFrontMonthOutright()` (reads the Future overlay directly, not through
  the throwing `AsFuture()`), `Instrument::IsFrontMonthOutright()`. The weighting itself is not ported: C++ never counts message
  efficiency (2026-10-13). CME already stamps the flag from the lead months.
- **P48:** ported per `cpp_alignment_report_2026-11-12_currency.md` §7, steps 1 and 3–6. `Data/Currency.hpp` (enum, `ExchangeRate`,
  `Currencies`); `InstrumentHeader::Currency` @72; `<server>/ExchangeRates` (`double` × 16); `GetExchangeRate`; the startup seed and
  load; `ThrowIfExchangeRateIsNotValid` at startup and before the header lock in `AllocateInstrument`; `UsdMultiplier` in `GetValue`
  and at every `OnFill` site; `Position::GetProfit` marks a flat row at 0 with no quote. Step 2 (the header writer setting `Currency`)
  is CME's, and is not done yet. Step 7 (redeploy every Mirror end) applies.
- **Verified:** the JSON harness shows 0 of 181 files differing. Against the real `ServerContext`, every assertion of the currency report's §8 holds with
  the same figures (0.32258; $1.6129 and $2.50 a tick; $64.516 banked; the refusal and the server staying usable; the empty-file stop).

## 21. 2026-11-12: seven more currencies, rate array 32 rows (asked for by CME)

**C# should port this.** The header byte and the rate array both cross the Mirror, so the two sides must agree on every name, number and the capacity.

- `Data::Currency` gains `GBP = 7`, `CHF = 8`, `CAD = 9`, `AUD = 10`, `NZD = 11`, `MXN = 12`, `ZAR = 13`, appended after `NOK` with
  nothing renumbered. C# `Currency` needs the same seven, with the same names and numbers.
- The names are the ISO codes exactly as CME's secdef tag 15 spells them. CME reads the tag with `enum_cast`, writes a daily
  `<CUR>.exchangerate` for every value except USD and USc, and keeps any contract whose currency the enum does not name in the catalog only.
  About 218 served futures were held back that way (GBP 88, CHF 39, CAD 33, MXN 25, NZD 14, AUD 14, ZAR 5).
- **Layout: `Currencies::s_capacity` goes from 16 to 32.** C# should make the same change. 14 values would still fit in 16, but
  only 2 would be left for later currencies; 32 leaves 18, so the next ones need no layout change. `<server>/ExchangeRates` becomes
  `double` × 32 (4096 bytes instead of 2048), and the Mirror's layout hash changes, so every desk reinstalls once with this release.
  `CreateOrOpenShared` refuses to open a region of another length, so a server that already has a 16-row `ExchangeRates` region needs it
  deleted while stopped. Production has none yet (its CmeServer predates P48), so nothing has to move there.
- **Mixed-currency spreads** (e.g. NKD–NIY, tag 15 USD, legs USD and JPY): each leg's profit uses that leg's own currency. Fills post
  under the leg's `InstrumentId`, and `OnFill` takes that leg's `UsdMultiplier`. The spread's own rate row only has to be valid when it
  is allocated. No change; noted so C# can confirm it holds on its side too.

## 22. 2026-11-23: `MessageEfficiency.Reset` keeps today's close after a restart before it

**Done in C# (`28c47c6`, their P52).** The two are now the same, line for line. The user supplied this form:

```csharp
TradeDate = dateTime.Date;
tradeDateTime = TradeDate.Add(TradeTime);
if (dateTime >= tradeDateTime)
    TradeDate = TradeDate.AddDays(1);
```

- Before: `TradeDate = dateTime.Date().AddDays(1)`. A restart before `TradeTime` (16:00 CME) moved the day's end to tomorrow, so that
  day's close returned false and posted nothing. Production lost Fri 2026-11-20 this way: restarted at 08:30, and every group's
  `.messageefficiency` file stops at Nov 19.
- After: `TradeDate = dateTime.Date()`, plus one day only if `dateTime >= TradeDate.Add(TradeTime)`. The outer check still uses the old
  `TradeDate`, so a restart while the row is already today's stays false and keeps its counts.
- Known and accepted: a weekend restart before 16:00 labels the next row with that weekend date, and a server running through a weekend
  labels Monday's row Saturday. Counts and posting are correct in both cases; only the `TradeDate` label is off.
- Rows posted at shutdown were lost separately; C# fixed that in Logging (C36, `f2f4e55`), see §23.

## 23. 2026-11-23: P50, P51 ported (C# `f2f4e55`, `cpp_alignment_report_2026-11-24_socket_close.md`)

**Nothing for C# to change.** C++ `Socket/Socket.hpp` and `Socket/SharedMemory.hpp` now match `Socket/Socket.cs` and `Socket/SharedMemory.cs`.

- **P50:** `ReadOnlySocket::CloseForDeadWriter` (`SkipRing` from the ring's start, then `WriteToRing(CloseMessage)` there) and
  `Socket::CloseForDeadPeer` (it on every reader). `ServerSocket::CloseClient` calls it first, when
  `!Tools::IsProcessAlive(ClientProcessId)` and the client still has a socket; the status store and everything after it is unchanged.
  The server maps a client's client-to-server channels as views into one read-write region, so the write needs no new mapping.
- **P51:** `OpenClient` always calls `Recover()`. `Socket::Reset`, `ReadOnlySocket::Reset`, `WriteOnlySocket::Reset` and
  `SharedMemory::Clear` are deleted. Nothing else called them, in HFT or in CME.
- **C36:** not ported, as asked. The C++ trading server's `TryRead` keeps its status gate.
- **Verified:** HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A ring test against the real C++ `Protocol` covers two of
  §5's cases. For a writer killed half-way through a record, a reader spins on the odd record until `CloseForDeadWriter` runs; it then
  returns `Closed`, and the record is an even one-byte close message. For a clean exit, the reader reads data, the client's close
  message, the server's second close message, then nothing; a reconnect's `Recover` parks past both, and its first record is read.
  §5 steps 1 to 3 through a live `ServerSocket` (CoreGroup thread, cancels) and step 4 end to end are not run yet. Step 4 needs the
  C# Logging from `f2f4e55` deployed.

## 24. 2026-12-02: P53 ported (C# `ceb228c`); C37 noted (C# `7342009`)

**Nothing for C# to change.** One question for C#, at the end.

- **`Data::Trade`** (`Data/Tick.hpp`): packed, `[ TickHeader | Direction:int8 | LevelsCount:int32 | levels ]`. That's 37 bytes plus 8 per
  level, asserted (`Direction` @32, `LevelsCount` @33). It also has `SizeOf()`, `SizeOf(levelsCount)`, `SizeOfDelta()` and `LevelsAsSpan`.
  `Trade` moved below `MarketByPrice` in the file, because `SizeOfDelta` uses `MarketByPrice::SizeOf`. `s_deltaLevelsCapacity = 64` is
  asserted equal to `SideByPrice64::Capacity`. C++ has no `Tick` union or `IsTick`, so there is nothing to take `Trade` out of.
- **`MarketByPrice64::OnTrade(trade, src, deltaSpan)`**: C#'s three steps. One addition: the level loop stops at `deltaSpan`'s
  capacity. A well-formed trade can't reach it, because a price is named once and a side holds at most 64. It is there so a trade that
  names one price twice can't write past the stack buffer. C# has no such guard; C#'s `Span` indexing would throw there instead.
- **`Server::OnTrade(trade, src)`**: takes the instrument's book lock, applies `OnTrade`, releases the lock, then writes
  `src[0..trade.SizeOf())` to the instrument data ring. The delta is a fixed `Trade::s_maxSizeOfDelta` (552-byte) stack buffer, and it is
  not broadcast.
- **`Client`**, on a `Trade` message: sets its Nic and Exchange timestamps. It raises `Trade(trade, bytes)` (the callback now takes the
  bytes, as C#'s `TradeEvent` does), then applies `OnTrade` to its own book under the entry lock, as the client's other book paths do. If
  that returns true, it calls `Instrument::ApplyMarketByPriceDelta(delta, delta bytes)` and marks the book dirty.
- **Not ported:**
  - Tick history and the merge order (PORT-IF): C++ has no tick history.
  - The simulator: C# only.
- **C37 (Telegram), nothing to port.** C++ `Tools/Telegram.hpp` still reads `/mnt/S/Telegram.json`, but neither HFT nor CME calls it.
  The C++ server's alerts go over its `.alert` link to the C# Logging, as C37 says.
- **CME has to change for this. HFT can't do it, and this C++ change doesn't do it.** `MDP3/BookBuilder.hpp` builds one old
  `Data::Trade` per MDP3 trade entry (`trade.Level`), and `Server/CmeServer.hpp` calls `_server->OnTrade(trade)`. Both stop compiling
  against this HFT. CME must build one `Trade` per aggressor per matching event per packet, with one level per price, and call
  `OnTrade(trade, bytes)` before it applies that event's book message. Until it does, CME can't be built against this HFT.
- **Deploy:** this is a wire change on every instrument data ring, so these must change together: CmeServer, every C++ and C# strategy
  (`Client`), and anything else that reads the rings. A C# client built from `ceb228c` reads the running production CmeServer's 64-byte
  one-price `Trade` wrongly: it takes `Level.Ticks` as `Direction` and `LevelsCount`.
- **Verified:** HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A scratch test of `OnTrade` checks:
  - the layout;
  - a buyer taking two ask levels plus a price the book doesn't hold;
  - a seller hitting more than rests, floored at 0;
  - Direction 0, a trade naming only prices the book doesn't hold, and a trade older than the book, all refused;
  - a client copy following the same trades to the same book.

  Not run: a live server and client, or a recorded day. Those need CME's feed handler.
- **Question for C#:** does the C# Logging's tap on the instrument data rings (or anything else that records them) read `Trade`? If it
  does, it is part of the same lockstep.

## 25. 2026-12-03: P54, P55, P56 ported (C# `74dc65a`..`f0e69e1`)

**Nothing for C# to change in code.** One correction to C#'s report and one question, both at the end.

- **P54:** `Server::OnMarketByPrice` and `Server::OnTrade` write the ring message before the book row's `ReleaseLock`. A message that
  changes nothing is still not written, and a snapshot's diff is still worked out before the lock.
- **P55, the wire:** `AllocateType::Position = 102`; `AllocatePosition` (header, `ClientId`, `InstrumentHeaderId`, `InstrumentId`);
  `OrderRejectedReason::PositionNotAllocated = 7`, with `InstrumentNotAllocated = 6` kept and no longer set.
- **P55, the array:** `PositionIdsByClientId` (`Bitset64` per client id) is created right after `InstrumentIdsByClientId`. C++ names
  each shared array by its path and has no array ids or layout hash of its own, so nothing else moves on this side.
- **P55, the context:**
  - `ServerContext::AllocateInstrument(instrumentHeaderId)` no longer writes the server's risk-limit, position and working-risk rows.
  - `AllocatePosition(instrumentId)` writes them once; "already written" is strategy 0's bit.
  - `AllocatePosition(clientId, instrumentId)` allocates the instrument to the client first, then writes its rows and sets its bit.
  - `AllocateInstrument(clientId, instrumentId)` is the two instrument sets only.
  - `PositionIds()` is strategy 0's set on the server and the client's own set on a client.
  - A client's row in the new set is cleared with its instrument set (`AllocateClientId`, `DeallocateClient`).
- **P55, the server:** `ReadAdmin` handles `AllocateType::Position`. `OnAllocatePosition(clientId, allocatePosition)` does a spread's
  legs first with no reply, then the position, then echoes with `ClientId` set. The CoreGroup poll bit moved from the instrument to
  the position. `OnClientOpened` restores poll bits from the position set.
- **P55, the readers of "has a position":** `RiskLayer::ValidateInstrument` and `CanTransferPosition` read the new set.
- **P55, the C++ client (PORT-IF):** `Client::GetInstrument` sends `AllocatePosition` after its instrument is allocated and waits for the
  echo, for every instrument it gets. The C++ client trades what it reads; it has no read-only instruments.
- **P56:** `Server::LoadPositions()`, with `TryGetLoadableInstrumentHeaderId`, `GetServerName`, `AllocateDetachedClient` and
  `ServerContext::GetInstrumentHeaderIdBySymbol`, as C#'s. Two C++ details:
  - Folders and files are walked in sorted order, so client ids are given the same way at every start.
  - `IsGuiName` is on `Server`, because C++ has no `ManualClient`.

  As in C# `f0e69e1`, a stopped strategy's instrument is allocated **with** its admin reply (spread legs first, as for any client), so
  Logging's tap names that client's fill and position files from it rather than `UnknownSymbol_<id>`. The Detached client's rings exist
  (`CreateDetatchedClient`), as for a client restored by `LoadClients`, whose reply `LoadInstruments` already writes.

  `Provider/Main.cpp` calls it after `LoadInstruments` and before `Connect`. **CME's `CmeServer` startup has to call it too**; that is
  CME's code and is not changed here.
- **Not ported:** `Provider/InstrumentFeed.cs` and the client library's one-feed-per-process (C# only, as asked).
- **Verified:** HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A test against a real `ServerContext` under a
  throwaway Simulation name checks:
  - an instrument alone writes no position row and sets no position id;
  - the first position writes the server's row from its file (7 lots, forced Live), its working risk, the client's row and both bits;
  - a second `AllocatePosition` leaves the live row alone;
  - a position brings its instrument;
  - the transfer check and deallocation read the position set;
  - the symbol lookup, `IsGuiName` and `GetServerName`;
  - a position line carrying `"ServerName"` still loads.

  **Not run:** `LoadPositions` end to end, the admin round trip, and P54 under load. The C++ `Server` cannot be constructed in
  Simulation mode, and Realtime on this box is production.
- **Correction to C#'s report:** P55 says `AllocatePosition` is 13 bytes with a one-byte header. `Header<T>` is 4 bytes on both sides
  (`Size = 4` in C#, asserted in C++), so the message is 16 bytes: `ClientId` @4, `InstrumentHeaderId` @8, `InstrumentId` @12. C++
  asserts that.
- **Question for C#:** the C++ server calls `LoadInstruments` at every start, which C# does not, so a strategy that stays running
  through a server restart gets its instruments back. It does not get its positions back unless P56 takes them, and P56 takes only a
  position that is not flat and whose last line names the server. A flat strategy that was running before the restart then has every
  order refused with `PositionNotAllocated` until it is restarted. Should `LoadInstruments` restore the position with the instrument,
  or should position requests be saved and replayed as instrument requests are?

## 26. 2026-12-04: P57, P58 ported, and P49, which had been missed (C# `6ed75bc`)

- **P49 was never ported.** `InstrumentHeader` on the C++ side stopped at `Currency` @72 with 55 reserved bytes; `ExchangeFee`
  and `ClearingFee` were not there. They are now, at P57's offsets. No C++ code reads them, and nothing in the C++ server or CME
  writes them, so they read 0 as C# expects of an unstamped header. Until now a C# reader of a C++ header read the reserved bytes
  (zeroed by the default initialisers), so nothing was misread.
- **P57, the layout:** `double PointValue = 0` @32, and the moved offsets exactly as listed: `InverseTickSize` @40, `DisplayFactor` @48,
  `InstrumentHeaderId` @56, `InstrumentId` @60, `ExchangeInstrumentId` @64, `ProductGroupRoot` @68, `TradingStatusTimestamp` @72,
  `Currency` @80, `ExchangeFee` @81, `ClearingFee` @89, then 31 reserved bytes; still 128. Every offset is asserted, and
  `FutureHeader` is still 145 with `Multiplier` @128. `PointValue`, `ExchangeFee` and `ClearingFee` are in the glaze meta. `TickValue()`
  is a method, not a field.
- **P57, the instrument:** `Instrument::PointValue()`, read once in the `Future` constructor (1.0 otherwise); `UsdMultiplier()` is
  renamed `UsdPointValue()` and `GetValue` goes through it; `PositionHeader::OnFill(fill, usdPointValue)`; the server's two fill calls
  and the transfer pass `UsdPointValue()`. `Multiplier()` is unchanged and nothing in C++ uses it for money now.
- **P57, the refusal:** `ServerContext::ThrowIfPointValueIsNotValid(header)` (since §29 it is `ThrowIfNotPriceable`, as C#) beside the exchange-rate check, before the lock, with
  C#'s message.
- **P57, who writes it, an open item for CME:** the C++ server does not build headers; CME's `SecDef/SecDefFile.hpp` does, and today
  it sets `Multiplier` from tag 1147 and parses no tick value (tag 1146). **Until CME stamps `PointValue`, a CmeServer on this HFT
  refuses every future at allocation.** Where the numbers come from (tag 1146 / tick size, with your per-product table for the
  products Databento gets wrong) is the user's decision, as the report says; CME's code is not changed here.
- **P58:** `ControlType::RiskLimitRequest = 203`; `RiskLimitRequestState`; `RiskLimitRequest` (41 bytes, every offset asserted) with
  glaze; `ControlRiskLimit::NewRiskLimit()`. The array `<server>/RiskLimitRequests` (`LocalPositionsCapacity` rows) is created right
  after `LocalRiskLimits`; C++ names arrays by path and has no layout hash, so nothing else moves on this side.
  `ServerContext::GetRiskLimitRequest(strategyId, instrumentId)`; the one-argument form is not ported, since C++ `Context` has no
  own-strategy id and only C#'s widgets call it. The per-client position allocation writes a blank row right after the limit row.
  The execution switch hands 203 to `Server::OnRiskLimitRequest`, steps 1 to 4 as yours; `OnControlRiskLimit` and the approval share
  `SetRiskLimit(strategyId, limits)`. The approved limits are copied out of the row before it is cleared.
- **Not on the C++ side:** the widgets, `NewRiskLimitRequest`/`NewAnswer` (only a GUI sends one), the Mirror and Logging lines.
- **Verified:** HFT builds clean; ToolsTests, DataTests and ExecutionTests pass. A test against a real `ServerContext` under a throwaway
  Simulation name checks: every offset above and the 41-byte request; `OnFill` at point value 5 gives MZC 2 lots 450 → 453 = $30; a
  future with `PointValue` 0 is refused with the message and the next one allocates; `Multiplier` 500 and `PointValue` 5 side by side;
  `GetProfit` and `TickValue` for MZC and ES; a stale request left on a reused row is blanked by the position allocation.
  **Not run:** `OnRiskLimitRequest` itself (the C++ `Server` cannot be built in Simulation mode) and anything against CME.

## 27. 2026-12-04: a file-by-file interop audit of C++ (working tree) against C# `6ed75bc`

Both sides were read in full, area by area (Tools, Socket, Data, Execution, Provider state, Server/Client), and every layout was
measured with real compiles on both sides rather than read off. Cross-process tests ran under scratch names only.

**Matching, measured:**
- Every shared struct's size, offsets and default bytes: the 81 Data lines, the 16 Execution rows, the six control messages and
  `RiskLimitRequest`, `ServerHeader`, `SocketHeader` and `Header64`.
- Every enum value; every region name and length (20 arrays, ExchangeRates 32 rows, the 32 MB socket ring).
- Rings, `SharedArray`, `LetterBox` and the connect handshake, both directions between a C++ and a C# process, including wraparound,
  close, recover and refusals.
- A C# `ServerContext` reading everything a real C++ `ServerContext` wrote.
- Two 200,000-operation book streams (deltas, trades, snapshots) byte-identical after every operation; 3,000 symbols identical.
- JSON of every row, byte-identical, with each side reading the other's output; 610 real position, risk-limit and
  message-efficiency files read the same.
- `MessageEfficiency.Reset`, `RollingRateLimit` and the money maths, bit-identical (but see C++ item 3 below).

**Fixed on the C++ side:**
1. **The C++ client's book seed (P54's client half was missing).** `Client::OpenInstrumentDataSocket` emptied the ring and copied the
   server's book once. A message that arrived during the copy was in the copy and was then applied again: a delta of +5 showed 20
   where the server had 15, and the client kept a phantom 5 after the level was deleted. It now drains and copies until nothing
   arrived during the copy, as `InstrumentFeed.Subscribe`. Its comment also claimed `TrySet` drops a message with the seed's
   timestamp; it drops only an older one.
2. **`ClientContext::GetDirectoryPath` / `ServerContext::GetDirectoryPath` take the leaf** (`filename()`), as C#'s `Path.GetFileName`.
   A full path or a nested name used to be kept as given in C++ and re-rooted in C#. Leaf names and full paths in the current mode,
   which is every production name, are unchanged.

**For C# (proposals; none changes C++ until agreed):**
1. **Shared defect in the ring protocol, both languages, line for line: a writer killed inside the wrap branch leaves the ring
   unrecoverable for a reader parked at the old tail.**
   - The wrap branch zeroes the header after the new record, writes the record at `start`, and only then stamps the wrap marker at
     the old tail (C++ `Protocol.hpp` `WriteToRing` 3a-3c; C# `Protocol.cs` the same).
   - If the writer dies anywhere between 3a and 3c, the old tail still holds the zeroed sequence. A reader parked there reads Empty
     for ever and never reaches `start`.
   - `CloseForDeadWriter` (P50) walks from `start` with sequence 0. If the record at `start` is torn (odd), the walk stops at once and
     the close goes at `start` with sequence 2. The parked reader never sees it.
   - A reconnecting writer's `Recover` does the same and restarts at sequence 2. The server's reader, parked at the old tail with a
     last sequence S, reads nothing that client writes until its sequences pass S.
   - Reproduced in C++ and C#: the reader reads Empty after `CloseForDeadWriter` where it should read Closed, and Empty after the
     reconnected writer's first write where it should read New.
   - The window is one wrap write, so it is rare, but the failure is silent and lasting.
   - **A fix needs both sides at once, so C++ waits for C#'s design.** Two candidate parts:
     - (a) Stamp the wrap marker at the old tail before writing at `start`. The parked reader then reaches `start`.
     - (b) Let the recovering walk (`SkipRing` from `CloseForDeadWriter` and `Recover`) adopt a torn record's sequence. When it stops on
       an odd sequence q, the next write there uses q + 1, which is newer than anything a reader has seen.
2. **`OrderIdAllocator.MaxInstrumentId`.** C++ reserves 16383 as `NoInstrumentId`, so `MaxInstrumentId` is 16382. C# allows 16383.
   - This was recorded in C++ `csharp-handoff.md` §3.1 but never in this report, so it may never have reached you.
   - Unreachable at today's instrument counts.
3. **`Tools.ReadLastLine` and trailing blank lines.**
   - C++ skips blank and whitespace-only lines and returns the last record. C# returns the literal last line.
   - For `"A\n\n"`, C++ reads `A` and C# reads `""`.
   - A risk-limit, position or exchange-rate file with a trailing blank line therefore loads on a C++ server but throws in C#
     `FromFile` / `AllocatePosition` / `LoadPositions`.
   - Proposal: C# skips blank lines as C++ does. No real file ends this way today.
4. **`MutexFlock` opens the lock file without `O_CLOEXEC`** (`Memory.cs`; C++ passes it).
   - A child process started while the lock is held inherits it. If the C# parent then dies before `LOCK_UN`, every later
     `CreateOrOpenShared` of that region blocks, on both sides.
5. **Non-ASCII text.**
   - C# `FixedString.Set` stores the low byte of each UTF-16 character, and `Sanitize` works per character. C++ stores and sanitizes
     UTF-8 bytes.
   - `"café"` names a different region on each side, and an `é` written by C++ reads `??` in C#.
   - Every name in production is ASCII, so this is latent. Proposal: C# encodes UTF-8, or both refuse non-ASCII.
6. **`Context.Dispose` leaves `<server>/Latency` in `/dev/shm` on a C++-served box.**
   - C# never disposes `_latencies` or its hidden mappings, and C++ never maps that region.
   - Harmless until `Duration`'s row or the capacity changes, after which the old file is refused.
7. **Reminder, §20-era item still open:** C# `LoadClients` does not reset a loaded header's channel lengths. C++ does, with
   `SetChannelLengths`.

**For C++, not changed, the user's call:**
1. **FMA contraction in a Release build.**
   - `-O3 -march=native` with GCC's default `-ffp-contract=fast` fuses the two multiply-adds in `PositionHeader::OnFill`.
   - So a C++ Release server's `AvgPrice` and `RealizedProfit` differ from C#'s in the last bits: 2,071 of 2,400 fills, with a
     relative error of about 1e-12 after 400 fills.
   - Only one server computes a given row, so nothing breaks today.
   - `-ffp-contract=off` in the build that compiles `OnFill` (CME's, since HFT is header-only there) makes the result bit-identical.
2. **A malformed value in a JSON file aborts the C++ process; C# throws an exception it can catch.**
   - Examples are a bad timestamp or a symbol too long for its field.
   - glaze's read path is `noexcept`, and the `Timestamp` / `Duration` / `DateTime` / `StringN` setters throw, so the throw becomes
     `std::terminate`.
   - A hand-edited `.risklimit` or position file could therefore core-dump the C++ server at load.
3. **Default-constructed values differ** in `OrderState` (`Active` in C++, `Done` in C#), `OrderRejected.OrderRejectedSource`
   (`Server` / `Client`) and `RateLimit.RateLimitId` (-1 / 0, because a C# record struct's primary constructor skips the
   initializer).
   - Every construction site sets these fields explicitly, and an empty shared row is zero on both sides, so this is latent.

**Noted, no action:**
- The NaN marking a flat position or a transfer's default price differs in its sign bit; JSON is `"NaN"` on both sides.
- C++ glaze is case-sensitive and refuses an enum written as a number; C# accepts both. Both sides write canonical names.
- Indented JSON arrays of doubles differ in whitespace only.
- `Data::Frequency` (1000, 60000) is outside magic_enum's range, but no file carries it.
- The C++ `Client` does not count message efficiency, as decided on 2026-10-13 (§5, §12). Your P24 still says a C++ strategy does,
  so that text is stale.

## 28. 2026-12-05: `Data/MarketByOrder.cs` ported to C++ (asked for by the user: CME is to use it)

- **Ported, as C#'s at `6ed75bc`:**
  - `Data/Tick.hpp`: `TickType` 8 to 12, `MarketByOrderAction` 0 to 5, `Order` (16 bytes: side, action and 48-bit id packed in one
    `uint64`, then `Level` at 8; with `IsPrint`, `OwnFillQuantity`, `NewOwnTakerTrade` and `NewOwnMakerTrade`) and `MarketByOrder`
    (40 bytes, `BidsCount` @32, `AsksCount` @36, with C#'s type check in its constructor).
  - `Data/MarketByOrder.hpp`: `MarketByOrderBook`, `SideByPriceByOrder` and `MarketByPriceByOrder`. They have the same checks in the
    same order, the same messages, and leave the same state behind when a check throws.
  - `Tools/HashMap.hpp`: a port of `Tools.HashMap`, with the same mixed hash, Robin Hood probing, back-shift delete and 0.80 load,
    so every key sits in the same slot as in C#. `Tools::EnumName` prints an enum as C#'s interpolation does.
- **Not ported:** `TickHistory`'s reading and writing of MBO files, the simulator's use of the book, and `OwnOrderFilter`. Ask if
  CME needs the file format.
- **Tested side by side with your own `MarketByOrder.cs`**, built from this clone. One generator wrote the streams; a C# runner on
  `Data.dll` and a C++ runner applied each to the book and the aggregation, the aggregation through `ApplySnapshot` for a
  snapshot. After every message each runner printed both sides' error texts and hashes of the order snapshot, the full-depth and
  top-10 price snapshots of both, and every hook call. The outputs were diffed byte for byte.
  - Five valid streams of 100,000 messages: about 3,000 resting orders, 48-bit ids, a drifting price, 1 to 12 events per message,
    snapshots, Flat-packed adds and prints of all three kinds. Every line identical and no errors, at tiny and at default pool
    sizes.
  - Nine chaos streams of 100,000 messages, each with every invalid event mixed in: duplicate add, unknown cancel or reduce, a reduce
    to 0, a price change by reduce, a cancel at the wrong price, a side mismatch, zero and negative quantities, undefined actions,
    a cancel at price 0, and unsupported tick types. Every line identical, including about 32,000 book errors and 17,000
    aggregation errors per stream in 32 distinct texts.
  - JSON of `Order` and `MarketByOrder`, sizes, offsets and enum values: identical.
  - The `HashMap` slot order after 200,000 adds, removes and in-place updates, for three seeds: identical.
  - The C++ checks: your `MarketByOrderBookTest` ported into DataTests (100,000 operations against a reference model, a snapshot
    round trip), every refusal's text, both hooks, queue order and depth truncation. They pass at `-O0` and at
    `-O3 -march=native` with the project's warnings as errors, under libstdc++'s bounds checking, and under valgrind.
- **For C# (proposals, found by the test; C++ matches C# today and changes only with you):**
  1. **A Cancel at the wrong price corrupts the book for good.**
     - `CancelOrder` removes the id from `_byId`, then throws on the price mismatch, and leaves the node linked and counted.
     - A later Add of the same id succeeds, so the level holds two nodes with that id. From then on `CopyToSnapshot` writes past its
       buffer and throws `IndexOutOfRangeException` on every call. The chaos streams reach this.
     - Proposal: look the node up with `TryGetValue`, check the price, and only then `TryRemove`. The refusal then leaves the book as
       it was, as every other refusal does.
  2. **`MarketByPriceByOrder.ApplySnapshot` loses its hooks when the snapshot throws:** they are restored only on success.
     Proposal: `try`/`finally`.
  3. **A note on the contract, not a bug.** The book takes a Cancel at price 0 as "any price"; the aggregation cannot, because it has
     no ids, and refuses it as a level it does not own. A feed that drives `MarketByPriceByOrder`, as the simulator does, must
     always send the price.

## 29. 2026-12-05: P59 to P66 ported (C# `2a30e15`, `f678422`); one C# defect found and fixed in C++ (P66 hangs at extreme prices)

- **Ported, as C#'s at `f678422`:**
  - **P59, P63 fees** (`Data/Fees.hpp`, new): `FeeType`; `Fee`, 9 bytes packed, with `GetCost`; `Fees`, the whole of
    `<server>/Fees/<exchange> <root>.fees`. `ServerContext::GetFees` reads each product's file once, and `OnInstrumentHeader`
    stamps the three fees on every header of that product. With no file the fees are 0; a file naming another product throws,
    with C#'s message.
  - **P60 positions** (`Execution/Order.hpp`): `PositionHeader` is 128 bytes, with `ExchangeFees` @64 and `ClearingFees` @72.
    `OnFill(fill, instrument)` charges |quantity| × the fee unless the fill is a Transfer: the maker fee for a maker fill, the taker
    fee otherwise. The fees come out of `RealizedProfit` before the price profit is added. `Server.hpp` passes the instrument.
  - **P61, P64 instruments** (`Data/Instrument.hpp`, `Data/Symbology.hpp`, `Data/Venue.hpp`, new; `Data/Currency.hpp`):
    - Layouts: `InstrumentDefinition` (52 bytes @4) and the run-time half of `InstrumentHeader` at C#'s offsets. `FutureHeader` 161,
      `OptionHeader` 164, `StockHeader` 168, `PerpetualHeader` 176, `LeggedHeader` 184; `ForexHeader` is gone.
    - New types: `ContractPeriod`, `PeriodType`, `OptionType`, `SettlementType`, `ExerciseType`, `TickRuleType` and `Venue`; the
      `InstrumentType`s Index and Perpetual; the currencies USDT, USDC, BTC and ETH.
    - `SetTickSize` writes `InverseTickSize` as C#'s `(double)(1m / (decimal)tickSize)`, bit for bit, through an emulation of
      `decimal`. It is not `1.0 / tickSize`, which differs for 0.000005, 0.3, 0.07 and others.
    - Names: every type's name, short symbol and `FromString`, from the contract period, with C#'s messages.
    - The instrument classes Future, Option, Stock, Index, Forex and Perpetual. `Spread` takes its legs from the header's weights.
    - `ServerContext`:
      - `ThrowIfNotPriceable` requires a PointValue above 0 for every type except Spread and Index, and refuses inverse perpetuals.
      - `CreateInstrument` covers every type.
      - The Scenario lookup uses the Definition and `LastTradeTimestamp`.
  - **P62 trades** (`Data/Tick.hpp`, `Data/MarketByPrice.hpp`): `AggressorSide` replaces `Trade.Direction` in byte 32, and
    `OnTrade` takes levels only for Buy and Sell. `TickHeader` byte 1 and `OrderTarget`'s last byte are `Venue`.
  - **P65 tick bands:** `TickBand` and `TickBands`, 8 bands at byte 192 of every row, with `GetStepTicks`, `FromBands` (C#'s
    messages) and `Instrument::GetStepTicks`.
  - **P66 market by price from orders** (`Data/MarketByPriceFromOrders.hpp`, new): `PriceLevelsByTicks` and
    `MarketByPriceFromOrders`, with `Apply`, `ApplyOrders`, `BeginSnapshot`, `AddSnapshotOrders`, `EndSnapshot`, `Reset`,
    `IsValid`, `HasLevels` and `GetQuantity`.
    - The hook is a template argument, a struct with `OnPriceLevelChanged(Side, int32_t, int32_t)` (concept
      `Data::PriceLevelChanged`), so the call is resolved at compile time.
    - C#'s unchecked int arithmetic is emulated without signed overflow.
    - `Data/MarketByOrder.hpp` keeps `MarketByOrderBook`. `SideByPriceByOrder` and `MarketByPriceByOrder` are gone, as in C#.
- **Not ported (C# only):** `ProfitSeries`, the catalog (`InstrumentDetails`), the simulator, the widgets, TickHistory's file-name
  parsing, and `PriceFormat`/`TicksToPriceString`.
- **Tested side by side with your own code**, built from a clone at `f678422`:
  - **P66:** one generator wrote ten streams of 100,000 records: Apply, BeginSnapshot, AddSnapshotOrders in parts, EndSnapshot
    and Reset. Five were valid; five had 30 to 100% chaos (negative totals, unknown actions, far and extreme prices, interrupted
    snapshots). Widths were 64 to 65,536 and outlier lists 2 to 64. After every record, a C# runner on `Data.dll` and a C++ runner
    printed validity, a hash of the book, a hash of every hook call, the call count and both sides' level counts. The outputs were
    diffed byte for byte. All ten are identical, once both sides carry the fix below; without it, both hang on chaos stream 6.
  - **Instruments:** 26 names, valid and invalid, parsed and printed: Symbol, ShortSymbol, Product, Root, Ticker and type. Also
    15 strike texts, 29 tick sizes' `InverseTickSize` bits (among them 0.3, 0.07, 1/3, pi, 1e-7, 1e-28 and 7.9e28), seven
    contract periods with their bytes, and each header type's 256-byte row and JSON (Future with tick bands, Option, Stock,
    Perpetual, Forex, Index and Spread through `GetLegHeader`). Plus the bytes and JSON of `Trade`, `TickHeader`, `OrderTarget`
    and `PositionHeader`, and a `.fees` round trip.
    - All identical, except error wording where both sides refuse (a missing contract, a month of 0) and the NaN bit pattern of
      an unset `PositionHeader.AvgPrice`. C# writes `0xFFF8…` and C++ writes `0x7FF8…`; both read as NaN.
    - One C++ fix came from it: `Stock EQUS ABC~2027-3-15` parsed in C++. It now throws, as C#'s exact `yyyy-MM-dd` does.
  - The C++ checks: DataTests (P66 refill, hooks, outliers, snapshots in parts, Reset, extreme prices; every name, row byte, tick
    band and the inverse), ExecutionTests (C#'s ES, yen and 6E basis-point fee examples; the 128-byte position) and ToolsTests
    pass. The full build is clean.
- **For C# (must fix; C++ carries it already): `MarketByPriceFromOrders` can hang the feed thread forever.**
  - `PriceLevelsByTicks` centres its window with wrapping arithmetic. A window anchored within 32,768 ticks (half the default
    width) of `int.MaxValue` reaches past it, to `int.MinValue`.
  - A level there sorts after the levels before it. `TryGetNextWorse` from it computes a 64-bit offset of -1, finds the first
    level again, and `Fill` or `Refill` cycles between the two forever.
  - Repro: `new MarketByPriceFromOrders(64, 4)`, a snapshot with asks at `int.MaxValue - 10` and `int.MinValue + 5`. `EndSnapshot`
    never returns. Chaos stream 6 hit it after about 940 records, in both languages.
  - Fix (C++ has it; your clone, patched with it, matches C++ on all ten streams): keep the window inside int32 and compute
    offsets in 64-bit. Prices more than 32,768 ticks from either end are unchanged, so no real book changes.
    ```csharp
    private int GetBaseTicks(int anchorTicks) => (int)Math.Clamp((long)anchorTicks - _width / 2, int.MinValue, (long)int.MaxValue - _width + 1);
    // Clear:   _baseTicks = GetBaseTicks(anchorTicks ?? 0);
    // TryAdd:  _baseTicks = GetBaseTicks(ticks);   then   long longOffset = (long)ticks - _baseTicks; int offset = (int)longOffset;
    //          if (longOffset < 0 || longOffset >= _width) return TryAddOutlier(ticks, delta, out total);
    // GetQuantity: the same 64-bit offset, and if (longOffset >= 0 && longOffset < _width) return _quantities[offset];
    ```
    `TryGetNextWorse`'s `_baseTicks + offset` then never wraps, and every next level is strictly worse, so the walks end.
  - **Second half (found by you on 2026-12-06, reproduced here): the window edges in `Fill` and `Refill` wrap too.**
    - The hang fix alone leaves a wrong book: asks at `int.MaxValue - 10` and `int.MinValue + 5` give a best ask of
      `int.MaxValue - 10`, not `int.MinValue + 5`.
    - `edgeTicks = bestTicks + step * 63` wraps past either end, and `step * (edgeTicks - nextTicks)` then lets the far end in.
    - `Refill` has the same edge (`newEdgeTicks`), and its start, `step * Math.Max(step * (emptiedBestTicks + step * windowTicks),
      ...)`, wraps the same way.
    - Fix (C++ has it in both; your clone, patched with both, matches C++ on all ten streams):
    ```csharp
    // Fill
    long edgeTicks = (long)bestTicks + step * (SideByPrice64.Capacity - 1);
    // Refill
    long newEdgeTicks = (long)sideByPrice.BestTicks + step * windowTicks;
    int _ticks = (int)Math.Clamp(step * Math.Max(step * ((long)emptiedBestTicks + step * windowTicks), step * (long)sideByPrice.BestTicks), int.MinValue, int.MaxValue);
    // both loops keep: step * (edgeTicks - nextTicks) >= 0, now 64-bit
    ```
    - Clamping `Refill`'s start is safe: when the old edge is past either end of int32, no level is worse than the end.
    - DataTests checks the exact books: best ask `int.MinValue + 5` and best bid `int.MaxValue - 5` after the snapshot, and
      `int.MaxValue - 10` and `int.MinValue + 10` once both are cancelled and Refill reaches the far end.
- **Deploy notes:**
  - **Layouts change:** the instrument rows (InstrumentHeader, LeggedHeader 184) and the position rows (PositionHeader 128,
    so 128- and 192-byte rows). Delete the position regions while the server is stopped, and deploy C#, C++, the Mirror and
    CmeServer together.
  - **CmeServer** must be rebuilt against the new headers. It must fill the Definition and the type's Contract, call
    `SetTickSize`, write the tick bands, and stamp PointValue (`ThrowIfNotPriceable` refuses a 0).
  - **Names change** (for example, a future is now named by its contract month). The box's position, fill and risk-limit files
    named by symbol need renaming at deploy, together with C#'s.

## 30. 2026-12-12: P67 to P80 ported (C# `9cb016e`, `a38c7c7`), with your 2026-12-13 renumbering of HFT's generic tick types

- **Ported, as C#'s at `a38c7c7`:**
  - **P67 reduce-only switch** (`Execution/Order.hpp`, `Provider/Context.hpp`, `Provider/RiskLayer.hpp`, `Provider/Server.hpp`):
    - `AlgoStatus` is an enum class: Stopped 0 (was Paused), Live 1, ReduceOnly 2. JSON reads "Paused" as Stopped. A fresh row
      and a fresh ControlAlgoStatus are Stopped.
    - `CanAlgoTrade` (was `IsAlgoLive`) and `IsAlgoReduceOnly`.
    - `RiskRoom::Reduce` and `IsReduceOnly`, as C#'s. On the server, the master row decides; on a client, either switch does.
    - `PositionNotReduced` 48 is discarded, so the mask is `0x0101FF0000000000`. 46 is renamed `AlgoIsStopped`.
    - A reject stops the algo. The server cancels algo orders for any status but Live.
  - **P68, P71 aggressor sides** (`Data/Tick.hpp`, `Data/MarketByPrice.hpp`):
    - ImpliedBuy 4, ImpliedSell 5, LegBuy 6, LegSell 7, with `GetSign`, `TryGetTakenSide` and `IsSeller`.
    - `Order::NewTrade` and `Order::AggressorSide()` for prints.
    - `OnTrade` moves the book for Buy, Sell, LegBuy and LegSell only.
  - **P69:** `MarketByPrice64.RefusedTickCount` @664 (668 bytes), and `TryStamp`.
  - **P70:** already in C++ (§29).
  - **P72 position orders:**
    - `PositionOrderTarget` (type 19) and `PositionOrderState` (20), with `IsValid`, `IsConfirmedBy`, `IsReached` and
      `NewPositionOrderState`.
    - Regions `<server>/PositionOrderTargets` and `/PositionOrderStates`, reset at `AllocatePosition`.
    - `Server::OnPositionOrderTarget`. Clients ignore type 19 on their execution channel.
  - **P73 generic ticks** (`Data/GenericTick.hpp`, new):
    - Every record, at C#'s offsets: `Tick` with `As<T>()`, the status records (TradingStatus, ImpliedMatchingStatus,
      ShortSaleStatus, TickSize, TradingSessionChange), `StatisticHeader` (48 bytes) and the nine statistic records.
    - `StatisticFlags` is written in JSON as your `[Flags]` text ("None", "Final, Actual").
    - TickType 20 is GenericTick; 7 is retired; `TickHeader` byte 2 is `GenericTickType`.
    - `InstrumentHeader`: `IsImpliedMatching` @67, `UpperTicksBound` @68 and `LowerTicksBound` @72; the six fields after them
      move 4 bytes.
    - `Server::OnGenericTick` replaces `OnTradingStatusUpdate`. It changes the header first, then publishes the tick, and any
      closed state ends the session.
    - `Instrument::OnGenericTick` and `GenericTickChanged` replace `OnSettlement` and `SettlementChanged`. The client's
      RiskLayer starts its fills count again on any closed state.
  - **P74:** `AssetClass` on `FutureDefinition` @25 and `OptionDefinition` @27. `FlatByTimestamp` moves to `FutureDefinition`
    and is written first in its JSON, as your property is.
  - **P75:** `AlgoState` (type 21, 192 bytes) in region `<server>/AlgoStates`, reset at allocation. Also `AlgoBehaviour`,
    `AlgoBehaviourReason` (2026-12-13 numbering) and `BehavioursString`, written first in the JSON.
  - **P76, P78:** CME builder only; nothing in the library.
  - **P77:** `PriceLevelsByTicks::s_defaultWidth` = 1 << 17.
  - **P79 trading status:**
    - `TradingStatus` 0–15 (3 is PreOpen), and `TradingStatuses` (`IsAuction`, `IsClosed`).
    - `TradingRules` and `s_tradingRulesByVenue` (CME = Own). `RiskLayer` asks `MaySend(status, orderTarget.Venue, action)`.
    - `ShortSaleStatus` @168 in `StockHeader` (169 bytes).
  - **P80:** a TickSize tick moves the grid only when it differs, and throws for an instrument with tick bands.
  - **Smaller:** Currency CNY 18 and All 255; `ContractPeriod::FromTimestamp`.
- **Your 2026-12-13 change (not yet on `main`) is in C++:** ImpliedMatchingStatus 100, ShortSaleStatus 101,
  TradingSessionChange 102, TickSize 103. C++ never had 200–203 in a build that ran anywhere.
- **Not ported (C# only):** Algo (`NewTargets`, `Target`, `IsBehaviourActive`, `SetBehaviour`), the widget's
  `NewPositionOrderStatusText`, the simulator, the catalog's use of `ContractPeriod`, and Calendar.exe with the economic calendar.
- **Tested side by side with your own code,** built from a clone at `a38c7c7`:
  - The §29 program, extended, prints the bytes and JSON of:
    - every header type with the new fields (implied matching, the price band, `AssetClass`, `ShortSaleStatus`), and a default
      `InstrumentHeader`;
    - all 15 generic-tick records, read back through the `Tick` view, with every `StatisticFlags` combination written and read;
    - `PositionOrderTarget`, `PositionOrderState` (through `NewPositionOrderState`), `AlgoState` with three behaviours, and
      `PositionHeader` as ReduceOnly and as new (Stopped);
    - an `ExchangeRate` in CNY and in All.
  - It also prints every venue's `TradingRules` row for all 16 statuses, `IsAuction` and `IsClosed` for each status, the
    aggressor helpers for 0–7, `Currencies::FromString("All")` and `FromTimestamp`.
  - Everything is identical except:
    - byte 2 of the four HFT-own records (your clone has 200–203; I'll re-run once you push);
    - the two §29 differences: error wording where both sides refuse, and the NaN bit pattern of an unset `AvgPrice`.
  - The C++ checks pass:
    - DataTests, with new generic-tick tests: layouts, JSON, CME's rules for every status, the aggressor helpers, a leg's trade
      against an implied one, `RefusedTickCount`, the header defaults, the currencies and `FromTimestamp`.
    - ExecutionTests: `AlgoStatus` JSON including "Paused", the discarded mask, the new rows, `IsValid`, `IsConfirmedBy` and
      `BehavioursString`.
    - ToolsTests. The full build is clean.
- **For you (questions; C++ matches C# meanwhile and follows your answer):**
  1. **A status byte above 63.** `TradingRules.CanSendOrder` and the rest shift by the status, and a ulong shift masks its count,
     so status 65 reads as Open's bit (the same holds for `IsAuction` and `IsClosed`). C++ now does the same (`& 63`).
     - No such status is ever written. Still, rules that allow nothing for an unknown byte would be safer:
       `(uint)tradingStatus < 64 && (mask >> (int)tradingStatus & 1) != 0`.
  2. **The `GenericTickType` comment.** It lists Databento's StatTypes 101 and 102 as "not kept ... never reused", but your
     renumbering gives ShortSaleStatus and TradingSessionChange the numbers 101 and 102. Nothing was ever stored as Databento's
     101 or 102, so no data breaks. The comment should say those Databento values are not kept and are no HFT type. C++'s now
     says HFT's own types start at 100.
     - *Your reply (2026-12-12):* already fixed in your working tree. The values are Databento's 10001 and 10002, so C++'s
       "101, 102" is wrong too. It ships with the 100–103 push, and C++ follows then.
  3. **A row built through the 256-byte row has a price band of 0/0, not "none"** (found by ILink3 on 2026-12-12).
     - The `UpperTicksBound` and `LowerTicksBound` defaults (MaxValue and MinValue) run only when an `InstrumentHeader` itself
       is constructed (`new InstrumentHeader()`, C++ `InstrumentHeader{}`).
     - The row starts as zeros (C# `default` or `new InstrumentHeader256()`, C++ `InstrumentHeader256() : Raw{}`). A producer
       that fills the row's fields in place therefore gets a band at zero.
     - Nothing reads the band yet in either library, so nothing trades differently today. The first reader (a RiskLayer band
       check, or a chart) would refuse or misdraw every price.
     - CME now sets both bounds explicitly. The catalog, Databento and test fixtures do not.
     - *Your reply (2026-12-12), and the rule from now on:* C# is not affected.
       - Its one builder, `InstrumentDetails.NewInstrumentHeader256`, assigns `new InstrumentHeader() { ... }` into the zeroed
         row, so both bounds start as "no band".
       - Every row starts from an `InstrumentHeader` with its initializers (C++ `Data::InstrumentHeader{}`). A producer never
         fills a zeroed row's header in place.
       - No server backstop: a 0/0 band must be impossible to build, not repaired on arrival.
     - *Your user's ruling (2026-12-13): C++ is exactly C#, nothing more and nothing less.*
       - `InstrumentHeader` defaults the bounds to INT32_MAX and INT32_MIN; `InstrumentHeader256` defaults to all zeros.
       - Every row is built as `NewInstrumentHeader256` builds it:
         1. zero the row;
         2. assign a default-constructed `InstrumentHeader` with Definition, InstrumentHeaderId, InstrumentId = -1 and CoreGroupId;
         3. `SetTickSize`;
         4. the tick bands through `FromBands`;
         5. the type's own section.
       - No rule anywhere that 0/0 means "none". Tick bands, `GetStepTicks` and the `OnTickSizeUpdate` refusal are as in C#.
     - *C++, checked against `a38c7c7`:* it already matches.
       - The defaults are the same, and nothing treats 0/0 as "none".
       - `TickBands` is the same: capacity, order and step checks, messages and `GetStepTicks`. The only difference is the
         exception type, which can't be the same across the languages: `std::invalid_argument` against `InvalidDataException`.
       - The library builds no row: rows come from the producer through `OnInstrumentHeader`. Both test fixtures zero the row and
         assign `Data::InstrumentHeader{}` before setting fields.
       - C++ has no builder of its own, because your builder sits in the catalog, which C++ does not port.
       - The one C++ producer, CmeServer, confirmed the build order on 2026-12-13:
         - It zeroes the row and assigns `Data::InstrumentHeader{}` with the Definition, then calls `SetTickSize` and writes the
           type's section.
         - It never writes tick bands, so they stay empty: a fixed grid. No CME future or spread has a variable tick rule, and
           CME loads no options.
         - CoreGroupId is set when the row is committed. InstrumentHeaderId comes from `ServerContext::OnInstrumentHeader`, which
           is the same as C#'s, and InstrumentId stays -1.
         - `OnInstrumentHeader`'s error text now names `ServerContext.OnInstrumentHeader`, as C#'s does (it said `Server::`).
- **Your questions (1) to (4)** are about the CME server; ILink3 is answering them directly. **(5)** waits for the deploy.
- **Deploy notes:**
  - **Lockstep:** C#, C++, the Mirror and a rebuilt CmeServer (ILink3 is porting P73, P74, P79 and the trade split).
    - **P73:** TickType 20, `TickHeader` byte 2, the generic-tick records, and the `InstrumentHeader` shift after @67.
    - **P79:** the TradingStatus list.
    - **P75:** the AlgoBehaviourReason numbering.
    - **P69:** `MarketByPrice64` is 668 bytes.
    - **2026-12-13:** the 100–103 numbering. Push it before any deploy.
  - **Fresh shared memory:** stop the server, then delete the instrument-header and MarketByPrice64 regions. New regions:
    PositionOrderTargets, PositionOrderStates and AlgoStates.
  - **Position files:** those with `"AlgoStatus":"Paused"` still load, as Stopped.

## 31. 2026-12-14: P81 to P84 ported (C# `94a8148`), and your push of 100–103 checked

- **Ported, as C#'s at `94a8148`:**
  - **P83, the row in two halves** (`Data/Instrument.hpp`, `Provider/Context.hpp`, `Provider/Server.hpp`):
    - `InstrumentDefinition` is 64 bytes and holds the row's `Header<InstrumentType>` @0, so byte 0 is the real type. As in
      C#, `InstrumentType` reads and writes that header (a union in C++, a property in C#), and the JSON names it first.
      `ProductGroupRoot` is a String8 @24.
    - `InstrumentState` (72 bytes) is the old run-time half, at your offsets: the band @140/@144 of the row, `TickSize` @156,
      the fees @172/@181/@190.
    - The type definitions are 64 bytes each. `FutureHeader`, `OptionHeader`, `StockHeader`, `PerpetualHeader` and `LeggedHeader`
      are Definition @0, the type's own @64, State @128 and the type's state @200.
    - `InstrumentHeader256` is renamed `InstrumentHeader` (256 bytes, `Definition` and `State`, the `As*` views). Like your
      row, which has no constructor, a new one is all zeros.
    - `TickValue` moves to the row. `Instrument::GetStepTicks` is removed, as yours is.
    - **Tick bands:** a new `<server>/TickBands` array (256 × 64 bytes, indexed by `TickRuleType`), created last, after
      `ExchangeRates`. `TickRule` and `<server>/TickRules/<rule>.tickrule` are read at startup, as yours are, and
      `GetTickBands(rule)` gives a row. `OnTickSizeUpdate` refuses for any instrument on a tick rule.
    - `ServerContext::OnInstrumentHeader` takes the row read-only and publishes a copy, as yours does (it changed the caller's).
    - `MessageEfficiency.ProductGroupRoot` is a String8 @52, so the row is 96 bytes; `GetMaxLimits` and `GetMinLimits` take a
      String8.
  - **P81:** `PositionOrderTarget::GetTargetPositionQuantity(max)`, and `IsReached(position, max)` clipped to the limit.
  - **P84:** `Currency` INR 19 to TRY 26.
  - **Also:** `AlgoBehaviourReason` RollIn 16 and RollOut 17. The `GenericTickType` comment now names Databento's 10001 and
    10002. Two error texts now read as yours do: `Currencies.FromString` and `TickBands.FromBands` ("correct the rule's
    .tickrule file").
- **Your 100–103 renumbering is on `main` now,** so C++ and C# agree on every generic-tick record. Your §30 reply to question 2
  is now in place on both sides.
- **Not ported (C# only):**
  - P81's change to `Algo.Target` and P82's ids in `Algo.NewOrder`: C++ has no Algo. Strategies built on the C++ library
    that send position orders must follow P81 and P82 themselves.
  - `HolidayEvent` (Calendar.exe only), `Context.GetSeriesFilePath`, `Position`'s series names, the template server and
    `Scenario.CopyTemplateServer` (C41), and C39 and C40.
- **Tested side by side with your own code,** built from a clone at `94a8148`:
  - The program from §30, moved to the new row, prints the bytes and JSON of:
    - every type's row (future, option, stock, perpetual, forex and a two-leg spread) with every field set,
      `ProductGroupRoot` "SNVDA", and each view's JSON;
    - `TickBands` from bands, with `GetStepTicks`, `IsFrontMonthOutright` and `TickValue`;
    - a default `InstrumentState`, `InstrumentDefinition` and `InstrumentHeader`;
    - an `InstrumentDefinition` read from catalog JSON;
    - a `MessageEfficiency` row for SNVDA;
    - a `.tickrule` read back, with its bands row and `TickRule.s_capacity`.
  - It also prints the new currencies by name, `GetTargetPositionQuantity` and `IsReached` against a limit, and an
    `AlgoState` with RollIn and RollOut.
  - Every line is identical, including all four generic-tick records that differed in §30. The only differences are the
    known ones: error wording where both sides refuse, and the NaN bit pattern of an unset `AvgPrice`.
  - The C++ checks pass: DataTests (the new row and tick-rule tests), ExecutionTests (the clipped target, the roll's reasons,
    the 96-byte row) and ToolsTests. The full debug build is clean.
- **§30 question 1 (a status byte above 63) is settled.** *Your reply (2026-12-14):* keep `& 63`.
  - C#'s 64-bit shift uses only the count's low six bits, so C# already behaves this way.
  - A status above 63 is out of contract: every producer maps an unknown exchange state to Unknown (0), so none is ever
    written, and neither side adds a check. You've recorded it in Spec.md "Trading status".
  - C++'s comment in `Data/GenericTick.hpp` now says the same. No code changes.
- **The producer:**
  - CmeServer builds the `PriceLimitUpdate` records and the library applies them; ILink3 agreed on 2026-12-14. The record
    doesn't change.
  - CmeServer's row builder must move to the new names (`InstrumentHeader256` and `.Base` are gone; use `Definition` and
    `State`) before it builds against this. ILink3 has been told.
  - CmeServer writes no tick rules, so every row reads as a fixed grid, as your P83 says.
- **Deploy notes:**
  - **Lockstep:** L20 joins the P73/P79/P75 deploy. Every field of the row moves, `MessageEfficiency` is 96 bytes and
    `TickBands` is new, so the Mirror's layout hash changes.
  - **Fresh shared memory:** remove the old `InstrumentHeaders` and `MessageEfficiency` regions as well as those in §30. The
    `.messageefficiency` files are JSON and load unchanged.

## 32. 2026-12-15: P85 ported (C# `c7d0cc4`); C# `51002e9` and `7748e86` were docs only

- **Ported, as C#'s at `c7d0cc4`:**
  - `Provider/Allocate.hpp`: `CalendarHeader { int32 CalendarProcessId @0 }`, 4 bytes, packed.
  - `Provider/Context.hpp`: `ServerContext::Connect` first calls `ThrowIfCalendarNotRunning(serverName)`, only when the clock is
    Realtime and before the server header box is opened.
    - It opens `<server>/CalendarHeader` read-only (the region `…CalendarHeaderLetterBox`) and peeks it; an empty box reads 0.
    - It closes the box at once, then throws unless `Tools::IsProcessAlive(pid)`. A pid of 0 or less is not alive.
    - The text is yours: "ServerContext.ThrowIfCalendarNotRunning: <server> has no running Calendar (posted process <pid>),
      must have one; start Calendar <leaf> first, then the server." Yours is an `InvalidOperationException`; C++ throws a
      `std::runtime_error`, as the rest of `Connect` does.
- **Your check (create-or-open):** C++ keeps an existing region that a live process maps.
  - `Tools::Memory::CreateOrOpenShared` opens without truncating and grows only a new, empty file.
  - It first unlinks a region no process holds, so a crashed Calendar's box reads 0.
  - It throws on an existing region of another length.
  - So a `ServerHeader` that Calendar opened first is joined, not replaced.
- **Not ported:** `Calendar/Program.cs` (C# only).
- **Tested in scratch, under a throwaway server name** (not a production region):
  - An empty box, a dead pid and a box after its writer closed are refused with the text above.
  - The test's own pid passes.
  - A second `TryStore` on a box that is held is refused.
  - The region goes away with its last user.
  - The full debug build is clean. ProviderTests isn't run, as before: it needs a live server folder.
- **`51002e9`, `7748e86`:** documentation only (the price-limit sources, the deploy set, the `& 63` rule). Nothing to port, and
  nothing in them differs from C++.
- **Deploy:** in the L20 window. The box starts Calendar.exe first, then CmeServer, then the rest. This applies to every live
  server, CME_NewRelease included.
  - An offline test that starts a realtime server without Calendar.exe must post its own pid in the box first and keep the box
    open while the server starts.

## 33. 2026-12-16: C# `88e4170` and `182209f` ported; C43–C47 not ported; P86 waiting

- **`88e4170`, ported:** `Context::GetInstrumentHeaderByInstrumentId(instrumentId)` in `Provider/Context.hpp`. It is
  `GetInstrumentHeader(GetInstrumentHeaderIdByInstrumentId(id).GetReadonlyRef())`, and it throws if the id is out of range.
  - Used at the same three places as C#: `ServerContext::AllocatePosition(int)`, `Server::OnAllocatePosition` and
    `Server::OnGenericTick`.
  - Behaviour, wire and layout are unchanged.
- **`182209f`, `Tools/Bitset.cs` ported:** `Bitset64::With(index)`, `IsEmptyOrContains(index)` and `IsEmptyOrOverlaps(other)` in
  `Tools/Bitset.hpp`. An empty set means "any" to a filter. ToolsTests checks all three.
  - C++ never had `Bitset64<TEnum>`, so there is nothing to remove.
  - Your note said nothing to port in `182209f`. The plain `Bitset64` methods are in the shared Tools library, so C++ has them
    too, under the rule "C++ is exactly C#".
- **Not ported (C# only, as your section 8 says):**
  - C43–C47: CalendarDownloader, the calendar files on Z:, and the 64/128-byte calendar events.
  - The fifth ring `<server>/SessionEvents`, which the C++ server neither creates nor allocates.
  - The `SessionEvent` files' reader, which belongs to CmeServer in the CME repo.
  - Calendar, Widget and the template strategies.
- **P86, agreed but held:** `ThrowIfCalendarNotRunning` is already public in `Provider/Context.hpp`. The port only removes its
  call from `ServerContext::Connect`.
  - It lands with your built C# commit and ILink3's CmeServer `IsCalendarRequired` change, not before. Without that,
    a Production CmeServer could start with no calendar.
- **Checks:** the full debug build is clean. ToolsTests, DataTests and ExecutionTests pass.

## 34. 2026-12-16: the reconciliation (C++ audit against C# `182209f`), done as you ruled

Every item from the C++ side's findings, and your items 1–8, with what C++ now does. "As C#" means the C# code at `182209f` was
read and ported, not a report. The scope rule from the user: code the live production server does not use may be left out, but
code that is in C++ matches C#.

### A. Behaviour and regions

- **A1, done:** `Server::InitDirectories` no longer throws. In Simulation it empties the seven subfolders, as C#.
- **A2, done:** the per-client `<clientDir>/MarketsByPrice` region is gone. `_marketsByPrice` is `<server>/MarketsByPrice`
  (ServerAccess), as C#. The client's own books are in process memory (`ClientContext::GetClientMarketByPrice64`); the seed
  copies the server row into them, and trades and deltas update them.
- **A3, done:** `<server>/Latency` (`Duration` × `CoreGroupIds.Length`, ServerAccess) and `Context::GetLatency`.
- **A4, done:** the regions are created in C#'s order, so the creation order is again each array's id in the Mirror.
- **A5, done:** `LoadClients` keeps the record's own channel lengths (the `SetChannelLengths` call is gone).
- **A6 and A8, done together, as you asked:**
  - `Client::GetInstrument` allocates the instrument only. The new public `Client::GetPosition(instrumentId)` allocates the
    position (spread legs first) and, on the answer, calls `RiskLayer::OnPosition(position, isAlgoClient=true)`, as C#.
  - `RiskLayer::OnPosition` writes the working risk and subscribes to the instrument's `TradingStatusUpdateEvent`. The
    fills-this-session reset now runs only on a status change, and only for a client with a position. The reset on every
    trading-status tick is gone.
  - Call sites: `Strategy/Scenario.hpp` now calls `GetPosition` after `GetInstrument`. CME's `Tests/ServerTests.cpp:187` relies on
    the old behaviour and needs `client.GetPosition(instrumentId)`; that is ILink3's file and has not been changed here.
- **A7, done:** `Context::TryGetQuote(instrumentId, quote)` is ported. `Position::TryGetQuote` is now C#'s algorithm: IOC orders
  skipped, `OrderTarget::IsConfirmedBy`, the exchange-timestamp check, `SideByPrice64::TryGetBestLevelExcluding` and the held
  reconciled quote. `Position::GetProfit` goes through `Context::TryGetQuote`.
- **A9, done; this supersedes §27's decision and the old `RateLimit.hpp` comment:**
  - A C++ strategy now counts into the message-efficiency row, as C#. `Client::OnOrderTarget` calls
    `MessageEfficiency::Send(action, isFrontMonthOutright, CMEGetWeightedMessage)` when the target was sent.
    `Client::OnFill` calls `MessageEfficiency::OnFill(quantity)` unless the fill is a transfer.
  - Ported with it:
    - `MessageEfficiencyTier::IsApplied` and `IsWithin`;
    - `MessageEfficiency::CanSend`, `GetMEPTier` and `Send`;
    - `CMEGetWeightedMessage`, whose regular trading hours are 07:00–16:00 America/Chicago, closing for the weekend;
    - `Tools::Session` `Open`, `Close`, `DoesCloseForWeekend` and `Contains`.
  - C#'s `SessionManager` flips the RTH flag at open and close; C++ asks the session at the clock's now, which gives the same
    answer.
  - Cross-checked C# against C++ on the same inputs: 6,000 session points across a DST change, and 400 `Send`/`OnFill` steps,
    165 allowed and 235 refused. 0 differences.
- **A10, done:** a malformed JSON value throws a catchable exception, as C#, instead of terminating the process.
  - `Tools::JsonCustom` catches the setter's exception, and `Deserialize`/`Serialize` rethrow it.
  - Covered: String, Duration, Timestamp, TimeSpan, DateTime and ContractPeriod.
- **A11, done:** `Bitset64` masks every index with `& 63`, as C#. `Set(64)` sets bit 0 and `Set(-1)` sets bit 63.
- **A12, done:** on an mmap failure `Memory` closes the file, releasing the shared lock, before it throws.

### B. Values, parsing and defaults

- **B1, done:** `TickType` is `uint8_t`, as C#'s byte.
- **B2, done:** defaults are C#'s `new T()`:
  - The five type headers, `LegHeader` and `InstrumentLeg` are all zero.
  - `OrderStateStatus` defaults to Done, and `OrderRejectedSource` to Client.
  - `RiskLimit` and `AheadOfOrder` start with a zero header; their constructors stamp the type.
  - `SocketHeader.ClientId` is 0, but -1 from its constructor.
  - `RateLimit.RateLimitId` is 0 (the limits helpers and the loader set it).
  - Checked against CME: it never reads the status of an empty `OrderState` and always sets the reject source, so nothing changes
    there.
- **B3, done:** JSON property names and enum names are read in any case. Enums are also read as numbers and as `"A, B"`. Writing
  stays canonical. `"tickruletype":"rule17"` now reads as Rule17 with its bands.
- **B4, B6, B7, B10, B11: accepted residuals**, as you ruled. C++'s text parsing stays stricter than C#'s; `Timestamp::FromString`
  stays lenient; dates before 1970 and Feb 30 behave differently; `MaskBetween` clamps; StringN keeps UTF-8 bytes.
- **B5, done:** `ReadLastLine` is C#'s. A missing or empty file gives none, one final newline is stepped over, and "A\n\n" gives "".
  Not emulated: UTF-16 byte-order marks and the U+FFFD replacement of invalid UTF-8.
- **B8, done:** double-to-int casts saturate and NaN gives 0, as .NET 9 (`Tools::SaturatingCast`). It is used by the rounding
  helpers, `Duration` and `Clock`.
- **B9, done:** `GetNumberOfDecimalPlaces` has no cap, as C#; 1/4096 gives 12.
- **B12, done:** enums are written as C#'s `ToString` writes them:
  - `[Flags]` values as `"Final, Actual"` and `"PostOnly, ReduceOnly"`;
  - Frequency as `"Second"` and `"Minute"`;
  - an unnamed value as its number; AlgoStatus `5` as `"5"`.
  - AlgoStatus reads a string only, with "Paused" as Stopped.
  - Every `magic_enum::enum_name` in messages now goes through `Tools::EnumName`.
- **B13, done:** `Tools::NaN` has C#'s bits (`0xFFF8000000000000`). It is used for `PositionHeader.AvgPrice`,
  `ControlTransferPosition.Price`, the JSON `"NaN"`, and the profit and exchange-rate NaNs in `Provider/Context.hpp`.
- **B14, done:** `LoadPositions` and `GetPositionFilePaths` iterate in the directory's own order, unsorted, and a missing folder
  throws, as C#. `TryGetLoadableInstrumentHeaderId` dropped its own blank-line check. `GetServerName` throws on a line that does
  not parse. Its key lookup stays case-sensitive, as `JsonElement.TryGetProperty` is.
- **B15, done:** the `ClientContext` name checks run before the client-id lookup, and the empty check is `IsNullOrWhiteSpace`.
- **B16, done:** the name-prefix guard has no trailing "/", as C#. Empty leaves give the base path with no separator, as
  `Path.Combine(dir, "")`.
- **B17, done:** `ClientContext::DirectoriesPath()` includes the mode.
- **B18, done:**
  - The `cliCapacity > 64` throw and the CoreGroupId pre-check are gone.
  - The banner and `ThrowIfInvalidServerName` run first, and the folders are made before the regions open, as C#.
- **B19, done:** the `GetLegHeader` hook is installed by `ServerContext` only and reads the row through the seqlock.
- **B20 and B22: C++ kept, as you ruled.** C++ `EnqueueOrderTarget` spins when the queue is full, and `MutexFlock` keeps
  `O_CLOEXEC` and its EINTR retry. B20 is still a thread-safety bug in C#'s `Server.cs:203`, which resizes the queue while another
  thread reads it.
- **B21, done:** `AlertManager` is C#'s:
  - `OnException` queues the exception inside a catch-all, and `Alert` has `ToBytes`/`FromBytes`.
  - The directory path is optional, and the join waits at most 5 s.

### C. Missing on one side

- **C1–C9: not needed**, as you ruled; they are GUI, Mirror, algo or simulator features the live server does not use.
- **C10, done:** Telegram reads `<server>/Telegram/<channel>.telegramconfig` (`ApiToken`, `ChatId`), as C#: URL-encoded text,
  100 s timeout, 3 s between messages, 10 s dispose. `Tools/Telegram.example.json` is gone and `*.telegramconfig` is ignored by
  git.
  - Deploy: CME_Production already has `Telegram/Alert.telegramconfig`. CME_NewRelease needs its own copy to alert.
- **C11, done:** the C++-only extras are gone:
  - JSON null read as NaN: a null double now throws, as C#'s `DoubleJsonConverter`, and `""` reads as 0.
  - `Position::IsTradingSuspended` and the Client's `Trade` callback. A trade now goes to
    `Instrument::OnTrade`, with `TradeChanged`, as C#.
  - **Kept: `StringN::operator<=>`.** C# has no ordering, but CME's `SecDef/SecDefFile.hpp:140-142`, which CmeServer runs, sorts
    the definitions by `Exchange` and `Root` with it. Without it CME does not build.

### Your items 1–8

1. **InverseTickSize, done, bit-exact with .NET decimal:** `Data/Instrument.hpp` `InverseAsDecimal` is now a port of .NET 10's
   `decimal` arithmetic (`DotNetDecimal`: `VarDecFromR8`, `VarDecDiv` with `SearchScale`/`OverflowUnscale`/`Unscale`, and
   `VarR8FromDec`), giving the bits of C#'s `(double)(1.0m / (decimal)tickSize)`.
   - The old 1-ULP differences (682 of 13,501 sizes between 1e-9 and 1e6, e.g. 27) all came from skipping `Unscale`.
   - Checked against a C# probe on 2,960,795 inputs, specials and random bit patterns included: 0 differences. The
     `DivideByZeroException` and `OverflowException` cases throw the same messages.
   - DataTests hold the bits of 42 formerly differing sizes, and the exception messages.
2. **OrderIdAllocator: C++ kept** (`NoInstrumentId` 16383, `MaxInstrumentId` 16382). CME packs `NoInstrumentId` into the
   mass-cancel order-request id (`ILink3/BusinessLayer.hpp:92-97`). **C# adopts the C++ reservation (pending the user).** (Adopted: C# `e2f1753`, C51.)
3. **RiskLayer, done:** `catch (...)` added beside the typed catch, writing to stdout, as C#.
4. **IsGuiName, done:** `_GUI` is found with C#'s `LastIndexOf(startIndex)` semantics, and the suffix is read with `int.TryParse`
   semantics (`NumberStyles.Integer`: surrounding white space and a leading sign).
5. **OnTrade, done:** writes the whole `src`. CME passes exactly `trade.SizeOf()` bytes (`MDP3/BookBuilder.hpp:1441`).
6. **Texts, done:**
   - the "InstrumentIds is Full" message ends with `. InstrumentIds.Length: N`;
   - `OnClientOpened` prints `OnClientOpened: clientId N` and `Trades instrumentId X (Symbol)`.
7. **Stale comments, done:** `WriteToExecution`, `WriteToAudit` and the lock array now use C#'s wording ("The CoreGroup thread is
   the only writer today…").
   - **The `fills[0]` comment is kept, because it is what CME sends.** `ILink3/InstrumentRouter.hpp:393-407` builds a spread
     execution's fills as the spread's own fill first (its id, units and price: the volume view), then one per leg.
     `CmeServer.hpp:860-865` passes all of them to `Server::OnFill`.
   - **C#'s `OnFill` comment ("one per leg … for a spread") misses that first fill; please correct it on your side.**
8. **Stale report text, done:**
   - §1 notes that the mask is now `0x0101FF0000000000`.
   - §5 notes that `ProductGroupRoot` is now a String8: @24 in `InstrumentDefinition`, @52 in the `MessageEfficiency` row.
   - §26 notes that the check is now `ThrowIfNotPriceable`.

### Notes

- **P82:** nothing in C++ calls `TryClipToRiskLimit`.
- **D1 (a C# bug, yours to fix):** `new InstrumentDefinition { Root = "EW1" }` can keep stale bytes; `ProductGroupRoot` read "ES".
  It is used at `Data/InstrumentDetails.cs:275`.
- **P86** is still held for your built C# commit.
- **Checks:** the full debug build is clean with warnings as errors. ToolsTests, DataTests and ExecutionTests pass. CME was
  built against this tree in a scratch folder: clean.

## 35. 2026-12-16: two C++ bugs from the reconciliation fixed; series file names as C#; C# `0424384`, C49 and C50 noted

- **`Tools::Join` is C#'s `Thread.Join(timeout)`** (`Tools/Tools.hpp`). It is used by `ServerSocket::Stop`, like C#'s
  `_listenThread?.Join(500)`.
  - The old version had two bugs:
    - It detached the thread while a `std::async` task was still joining it, which is undefined behaviour.
    - The async future's destructor blocked until the thread ended, so the 500 ms timeout was never enforced.
  - Now a detached helper joins the thread and the caller waits on a promise. Join returns true once the thread has ended, and
    false at the timeout with the thread left running, as C#.
  - ToolsTests check both cases and that a thread left running runs on.
- **`Tools::GetTypeName` is C#'s `Type.Name`.**
  - The old `find_last_of("::")` cut template names apart, so alert text could show `Point>`.
  - Now it returns the name after the last top-level `::`, without template arguments and with the generic arity:
    - `Socket::SharedArray<Data::Point>` gives ``SharedArray`1``;
    - `Outer<int>::Inner` gives `Inner`.
- **Series file names are C#'s:**
  - `Context::GetSeriesFilePath<T>(seriesName)` gives `<Series>/<name>.<type name in lower case>`, as C#
    `Context.GetSeriesFilePath`. For example, "Latency FillWire Equity.point".
  - `Server::NewSeries` uses it. The C++ static `Server::GetSeriesFilePath` is gone; C# has no such helper.
  - CmeServer's latency series were written as `.Point`. Its next build writes `.point`. The 40 `.Point` files in
    CME_Production/Series stay as they are; renaming them to lower case keeps one file per series.
- **C# `0424384` (C48: test groups skipped by the Calendar's sessions, failing sources retried): C# only.** The Calendar is not
  in C++.
- **C49 (`StringN` zeroed by the constructor; fixes D1) and C50 (the server's injection queue is a seqlock ring): C# only.**
  - C++ `StringN` was already zero-initialised.
  - B20 stays as you ruled: C++ spins when its injection queue is full. C#'s ring now overwrites its oldest entry after a whole
    lap, and the close-out's retry sends it again. That is the one recorded difference.
- **Checks:**
  - The full debug build is clean; ToolsTests, DataTests and ExecutionTests pass.
  - CME builds against this tree in a scratch folder.

## 36. 2026-12-16: P86 ported (C# `e2f1753`); C51 matches

- **P86, as C#:**
  - `ServerContext::Connect` no longer checks for the calendar.
  - `Server::IsCalendarRequired` (static, default true) is new. When it is set and the clock is realtime, the `Server`
    constructor calls `ServerContext::ThrowIfCalendarNotRunning` after `InitDirectories` and before posting the header, as
    C#'s `Server` does.
  - The message names CalendarPublisher, and the comments now say CalendarPublisher instead of Calendar.
- **For CME:**
  - `Server/Main.cpp:74` runs its own check, controlled by `CmeServerConfig.IsCalendarRequired`, before building the server.
  - Because `Provider::Server` now checks too, a CmeServer whose settings say `false` must also set
    `Provider::Server::IsCalendarRequired = config.IsCalendarRequired;`. Otherwise the server still refuses to start in realtime.
  - Before this change, `Connect` refused unconditionally.
  - ILink3 has been told; CME's code is not changed here.
- **C51:** C# now reserves `NoInstrumentId` 16383 with `MaxInstrumentId` 16382, the same as C++. Nothing to port; item 2 of §34 is
  settled.
- **P87 (the cancel queue as an `InProcessSocket`): held.** The user chose that a full queue makes the writer wait rather than
  overwrite after a lap. It lands once C#'s amended spec is in, so both sides ship the same design.
- **Checks:** the full debug build is clean. ToolsTests, DataTests and ExecutionTests pass. CME builds against this tree in a
  scratch folder.

## 37. 2026-12-16: P87 ported (C# `980b609`, amended in `72565c1`): the cancel injection queue is an `InProcessSocket` that waits when full

- **`Socket/InProcessSocket.hpp`, new, as C#'s `Socket/InProcessSocket.cs` at `72565c1`:**
  - `InProcessSocket<T>` is the sockets' seqlocked ring over private, zeroed, 64-byte-aligned memory, through one
    `WriteOnlySocket` and one `ReadOnlySocket`.
  - The ring has `capacity + 2` entries. The last entry only ever holds the wrap marker, and each write clears the next entry's
    header.
  - `InProcessSocketCounts` is 192 bytes: `WriteLock` @64, `WrittenCount` @72, `ReadCount` @128 (values read).
  - `Write`: take the lock, sleep 1 ms while `WrittenCount - acquire(ReadCount) == capacity`, write, then release
    `WrittenCount + 1`.
  - `TryRead`: if `acquire(WrittenCount) == ReadCount`, return false without touching the ring. An entry that is not `New`
    returns false without advancing. Otherwise copy the value out and release `ReadCount + 1`.
  - No value is ever overwritten unread.
- **`Provider/Server.hpp`, as C# `Server.cs`:**
  - `_orderTargetSockets` has one socket per execution CoreGroup, `OrdersCapacity` entries, named
    `<ServerName>.OrderTargets<cg>`.
  - `EnqueueOrderTarget` writes to it; the listen thread's close-out cancels are the only writer.
  - `ReadExecution` drains it first on every pass.
  - `Dispose` frees the sockets after the server socket.
  - Removed: the `ByteQueue`, its `_sendToExchangeLocks` and the spin when full.
  - B20 is closed: a full queue waits, on both sides.
- **Checked:**
  - `SocketTests inprocess`, private memory only, release build.
  - Capacity 1024, 3 writers, 6,000,000 values, with the reader pausing 50 ms every 200,000: all read, 0 torn, 0 out of order.
  - Capacity 16, 60,000 values: all read.
  - An empty `TryRead` takes 0.50 ns (C# 0.37); one write plus read takes 13.4 ns (C# 13.7).
  - The full debug build is clean, and ToolsTests, DataTests and ExecutionTests pass. CME builds against this tree in a scratch
    folder.
- **C49 checked, no C++ change:**
  - C++ `StringN`'s only default constructor zeroes all its bytes, so every struct member holding one starts at zero.
  - No union holds a `StringN`.
  - C++ never had D1.

## 38. 2026-12-16: the full audit's Socket, Execution and Data items ported; the three sessions' decisions

The three sessions (HFT_csharp, HFT_cpp, ILink3) now settle misalignments among themselves, as the user ruled on 2026-12-16.
C# is the reference unless it is wrong; then C# changes first and C++ follows.

- **Socket:**
  - `ServerSocket::RequestClientId` empties the reply box into a scratch header, so the reply it returns is the one it matched.
  - `GetReadStatus`, `TryRead` and both `Write`s take `ClientSocket` once into a local, as C#'s local reference, so a close on
    the listen thread between two reads of the field can't turn the second into a null dereference.
  - `OpenClient` recovers the socket only when there is one.
  - `~ServerSocket` cancels its exit action and stops the listen thread: neither may run after the object is gone. (C# relies on
    the GC; this is the C++ equivalent.)
  - `SharedMemory::GetView` refuses a negative offset or length and sums in int64, as C#'s long.
  - `SocketHeader::CreateOrOpenSharedMemory` sums the channel lengths in int64. Until `Tools::Memory` lengths are int64 (agreed
    item 6 below), a sum past int32 is refused, not wrapped.
  - `SetChannelLengths` folded back into the constructor; `SocketListener::Header` renamed `SocketHeader`, as C#.
  - `LetterBox` move-assignment is deleted (it silently disposed and kept the old name).
  - Exception texts as C#: `Size mismatch: T (Nb) > data (Mb).`, `Invalid cast: TCast > T.`, `LetterBox 'x' is ReadOnly.`, the
    `(Parameter 'x')` suffixes, `.NET`'s out-of-range text for `SharedArray` capacity and index, `ServerSocket.CreateDetatchedClient`
    texts, the listen-loop print with the exception's type name.
- **Execution:**
  - `OrderIdAllocator`'s three range messages end with `(Parameter 'x')`.
  - `CMEGetWeightedMessage`'s comment says exactly where C++ asks the session per call and C#'s SessionManager flips on reminders.
  - New tests in `Execution/Main.cpp` for the allocator messages.
- **Data:**
  - `MarketByPrice::SnapshotAsUpdate` (the trade path) throws C#'s `Index was outside the bounds of the array.` when the
    levels would overrun the buffer, where C# throws on the span write; it no longer stops silently.
  - `MarketByPrice64::IsCrossed()`, as C#. CME's own copy in `OrderBuiltBooks.hpp` can switch to it.
  - `MarketByPrice64::ToString` and `MarketByPrice::ToString` print what C# prints (`MarketByPriceDump`, levels included).
    `Level::ToString` is JSON. Removed, as C# has none: `ToString` on `Quote`, `Order`, `MarketByOrder`, `InstrumentState`.
  - `Quote::ClampedMicroPrice`, as C#.
  - `Instrument::InstrumentId` reads the header row's id, as C#'s `Header.State.InstrumentId`.
    `MarketByPriceCopy` and `MarketByPriceSeq` are removed (C# has neither; nothing uses them).
  - `Series` `Point` and `Pair` default to zeros, as C#'s `new Point()`.
  - `(Parameter 'x')` on `Currencies::FromString` and the `Symbology` checks.
  - `CSharpDataFixTests` in `Data/Main.cpp` check each text against the output of a .NET probe.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME builds against this tree in a scratch
  folder.
- **Agreed by the three sessions (HFT_csharp's numbering), for the record:**
  - P88 (C# `43a5ca0`): MicroPrice in long, the `MarketByPrice(Delta)` constructor fix, `CopyToSnapshot(int, ref Span<byte>)`.
    C++ already did all three.
  - C# `dcf7ec0` adopts C++'s `Latency::Record(callId, Duration)`, public `GetTimestamp`,
    `LowLatency::GetCoresSharingLastLevelCache`, the flush clamp to `MaxRecords`, and `Telegram.Dispose` clearing the Logger.
  - C# `2e66e35`: the `_clientIdsByCoreGroupId` comment and other stale comments; C++ copies the wording.
  - Coming from C#: P89 (a refused allocation is echoed with an invalid InstrumentId and the client throws), P90 (pin and
    priority calls return bool; CME alerts on false), non-ASCII server and client names refused on both sides.
  - C++ next: `Tools::Memory` lengths to int64; delete the Strategy/Scenario toy harness; port `Client::IsServerAlive` and
    the simulation audit wipe.
  - Recorded difference: CTX-1 (per-client `Instrument`); no C++ client process is in production.

## 39. 2026-12-16: the full audit's Provider items ported (A18, A14, A23, A29)

- **Context:**
  - Messages that C# writes with `{GetType()}` say `Provider.ServerContext` or `Provider.ClientContext`, and `::` became `.`.
  - Doubles in messages print as .NET's `double.ToString()`: shortest round-trip, `E+XX`, `NaN`, `Infinity`, `-0`.
    22 cases are tested in `Execution/Main.cpp`.
  - `virtual Dispose()` unmaps every region in C#'s order, once. Afterwards every instrument id is refused rather than read.
    `ServerContext::Dispose` clears the leg lookup it installed first; `ClientContext::Dispose` disposes its local position headers.
  - `GetInstrumentHeaderIdBySymbol` reads each symbol through a `GetSymbol` that answers "?" when the read throws, as C#.
  - `PrintContext` and `EnsureConnected` print C#'s text. Access levels as C#.
  - `GetTelegramFilePath` removed (C# has none). ContextManager's `ServerContextInstance` is renamed `ServerContext`.
  - A23: `RootDirectoryPath` is renamed `DirectoriesRoot`, as C#. It stays a static const: C# lets a program set it at startup and only Mirror does; no C++ program does. CME's one use follows.
- **Server:**
  - A29: `Dispose` disposes the ServerContext and the server header box after the logging socket, as C#.
  - The `UnknownAdminMessages` and `UnknownExecutionMessages` counters are gone: an unknown message is ignored, as C#.
    This corrects §34, which said they were already gone.
  - `LoadClients` and `LoadInstruments` throw .NET's I/O messages when the file can't be opened or read.
    `SaveClient` and `SaveInstrument` append through `AppendAllLines` (O_APPEND, retry on EINTR) and throw the same way.
    .NET's IOException becomes `std::runtime_error`.
  - Messages say `Server.X`; the tick size prints as .NET does.
  - Access levels as C#.
  - A14: the `_clientIdsByCoreGroupId` comment is C# `2e66e35`'s word for word.
- **RiskLayer, Client, Position, Allocate:**
  - Access levels as C#. The RiskLayer exception print is `Exception in RiskLayer: {type}: {message}`.
  - `Client::Dispose` runs C#'s order: it clears each position's `TradingStatusUpdateEvent`, disposes the readers, closes and
    disposes the socket, then disposes the context.
  - The `Position` callback is renamed `PositionHeader`. `Profit::ToString` is JSON.
  - `CalendarHeader` has no glaze block; `ServerHeader.Timestamp` has C#'s comment.
- **Held, not ported:**
  - `ClientContext`'s empty-name message waits on the `(Parameter 'x')` sweep (A9).
  - `GetServerName`'s message can't match .NET's JsonException text.
  - Client's spread guard stays `std::logic_error`; C# throws NotImplementedException.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME builds in a scratch folder once its
  `ILink3Config.hpp:40` uses `DirectoriesRoot`.

## 40. 2026-12-16: P89 ported (C# `2af2b39`): a refused allocation is answered, and the client throws (A1)

- **`Provider/Server.hpp`:**
  - `ReadAdmin` wraps `OnAllocateInstrument` and `OnAllocatePosition`, each in a try/catch. On failure it writes the request as
    read from the channel back to that client, but with `InstrumentId = -1` (`NewRefused()`), then rethrows so the alert still
    fires.
  - `OnAllocateInstrument` writes its success reply last, after the console line and the `AllocateInstrument` callback, so a
    throw after the reply can't produce a second reply.
- **`Provider/Allocate.hpp`:** `AllocateInstrument::NewRefused()` and `AllocatePosition::NewRefused()`. The layout is unchanged.
- **`Provider/Client.hpp`:**
  - `GetInstrument` throws `Client.GetInstrument: <symbol> refused by server <server>; see the server's log for why` when the
    reply's InstrumentId is negative.
  - `GetPosition` reads its reply and throws `Client.GetPosition: ...` in the same case.
  - `<server>` is the last component of C++'s `ServerName`, a directory path, so the text names the server as C# does.
    `std::logic_error` stands in for InvalidOperationException.
- **Checked:** the debug build is clean, and ToolsTests, DataTests and ExecutionTests pass.
  - There's no C++ client process in production, so the client half is untested here.
  - The server half (CmeServer) is in ILink3's next battery.

## 41. 2026-12-16: the full audit's Tools items ported (A19, A5, A22, A27 C++ side, A28)

- **Application (rewritten as C#'s):**
  - The signals are taken by a sigaction handler that only writes the signal's number to a close-on-exec pipe.
    - A thread started during static initialisation, before main can pin anything, reads the pipe. It is reset to
      SCHED_OTHER with the startup affinity, so the exit chain (CmeServer.Stop among it) never runs pinned.
    - It prints C#'s text, runs `OnExit`, then re-raises the signal with its default action.
    - Exit codes are C#'s with `Cancel = false`: 130 on SIGINT, 143 on SIGTERM, 129 on SIGHUP. SIGHUP is left alone under nohup.
    - The signal mask is untouched, so children from posix_spawn and std::system block nothing (checked: SigBlk 0).
    - A child forked without exec gets the default actions back.
  - A second `OnExit` caller waits until the first caller's chain finishes (C#'s `s_exited`). `OnExit` returns void.
  - `std::atexit` runs the chain on a normal return from main (C#'s ProcessExit). CME's `Server/Main.cpp` calls `OnExit`
    after its wait loop, so `cmeServer` outlives its Stop.
  - Equal priorities run in registration order (stable sort). `Cancel` drops the captured action. Texts and the name check as C#.
  - The Clock's same-thread guard is gone, since no signal runs on the clock's thread any more.
- **LowLatency:** failures to set affinity or priority print C#'s text and carry on; `PinCurrentThreadToCoreRange` validates
  every core first (`Invalid core index: N (Parameter 'cores')`); `BackgroundCores` renamed `HouseKeepingCores`;
  `CurrentCoreId` deleted; `StartBackgroundThread` spins on an atomic flag.
- **Latency:** `ClientCallStack`/`ServerCallStack` deleted. A5: the flush passes `min(count, MaxRecords)`, as C# `dcf7ec0`. The
  one-record `Flush` helper is inlined into `Record`, as C#.
- **Bitset:** `AtomicSet`/`AtomicClear` are seq_cst. **AtomicEnum:** `Pack` casts through uint8_t.
- **Logger:**
  - The destructor cancels its exit action. `Dispose` waits on a condition variable and prints C#'s waiting line every second.
  - A failed open is retried on the next entry. Failure texts as C#, including .NET's FileStream open message.
- **Json:**
  - Number errors as .NET's ("Unexpected token X when parsing double.", "'x' is an invalid start of a value.").
  - A trailing comma is dropped only after a value.
  - `NullIfThrows` writes null and sets `JsonError`, so `Serialize` throws "Serialization failed: ...".
  - A28: `1e400` reads as infinity, as .NET's `GetDouble`; tests lock it in.
- **Session:** `CME()` is 17:00 to 16:00 and closes for the weekend, as C#.
- **Memory:**
  - Texts and the `Memory.` prefix as C#; a bad length gives .NET's out-of-range text.
  - `MutexFLock` renamed `MutexFlock`. Internals private.
  - Lengths are still int32; A6 widens them next.
- **String:** `Set` checks the length before it touches the string and throws C#'s text.
- **SeqLock:** instance `AcquireLock`/`ReleaseLock` renamed `BeginWrite`/`EndWrite`. Removed, as C# has none:
  `SingleSeqLockWriter`, `SeqPtr`, `SeqRef`, the strategy concept.
- **Telegram:** lengths and the 4000 split in UTF-16 code units. `ToText` prints bools, integers and doubles as .NET does.
- **Tools:**
  - `Access` is uint8_t. `NextPowerOfTwo` as C#. `ReadAllText` strips a BOM. `IntEnum` deleted.
  - `ReadLastLine` throws .NET's message for an existing file it can't open.
- **Timestamp:**
  - `Date` and `RoundUp` use `PositiveMod`, as C#; they differed for negative timestamps.
  - `Duration::FromString` parses C#'s default format strictly, with C#'s error texts; 42 cases come from C#'s own output.
- **Checked:**
  - The debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME builds in a scratch copy.
  - A scratch program ran SIGTERM, SIGINT and SIGHUP; nohup; a normal return; two concurrent `OnExit` calls; and SIGTERM with a
    pinned SCHED_FIFO main. Every exit code and order was as above.

## 42. 2026-12-16: P90 and P91 ported (C# `fd51fdb`, `e799857`, `3797903`): ASCII names; the pins report a refusal (A13, A2, A27)

- **P90, `Tools/Tools.hpp`:** `Sanitize` throws on any byte above 127.
  - The text is C#'s: `Tools.Sanitize: '<name>' holds non-ASCII '<char>', must be ASCII; rename the server, client or strategy
    (Parameter 'input')`.
  - `<char>` is the whole UTF-8 character, as C# prints the char.
  - C# replaced per UTF-16 character and C++ per UTF-8 byte, so a non-ASCII name keyed different regions on each side; now
    neither accepts one.
- **P90's SIGTERM half (A27)** is already in C++ (§41): SIGTERM runs the exit chain and exits 143.
- **P91 (as amended in `3797903`), `Tools/LowLatency.hpp`:**
  - `ApplyAffinityMask`, `SetThreadPriorityCritical`, `PinCurrentThreadToCore` (affinity && priority) and
    `PinCurrentThreadToCoreRange` return bool.
  - None throws on a refusal; each prints C#'s text and the thread runs on.
  - Out-of-range cores still throw, with .NET's text for `PinCurrentThreadToCore`.
  - CME alerts on false (ILink3).
- **Checked:** the debug build is clean; ToolsTests (new P90 and P91 cases), DataTests and ExecutionTests pass; CME builds in a
  scratch copy.
  - The refusal path can't be forced on this box: its CPU limit is an inherited affinity, not a cgroup cpuset, so any thread may
    widen it again.

## 43. 2026-12-16: the C++ Strategy/Scenario harness deleted (A8); Client.IsServerAlive and the simulation audit wipe ported (A16)

- **A8:** `Strategy/` (`Strategy.hpp`, `Scenario.hpp`, its `Main.cpp`, `Empty.cpp` and the `Strategy` target) is deleted.
  - It was a C++-only toy, not used in production and not linked by CME.
  - CME's `CMakeLists.txt:54` names the `Strategy` target in its EXCLUDE_FROM_ALL list and must drop it; ILink3 does that.
- **A16, `Provider/Client.hpp`, as C# `Provider/Client.cs` at `7d5624f`:**
  - `_serverProcessId` is read from the server header right after the ClientContext is built.
  - `IsServerAlive()` is true while that process lives and still owns the header.
  - In simulation, the client's `Audit` folder is emptied before the socket is built, with C#'s "Why" comment. C++ models
    only C#'s AlgoClient, so there is no type test.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass. In a scratch copy of CME, with line 54
  fixed, every default target builds, and so do CmeServerTests, OfflineTests and NewReleaseTests.

## 44. 2026-12-16: memory lengths are int64, as C#'s long (A6)

- `Tools/Memory.hpp`: `Memory::Length`, `GetAlignedLength`, `CreateAnonymous`, `CreateOrOpenShared` and `AlignLength`
  take and return int64. `AlignLength` refuses a length above `INT64_MAX - alignment`, as C#'s `long.MaxValue - alignment`.
  `HugePageLength` and `SmallPageLength` stay int, as C#'s `const int`.
- `Socket/SharedMemory.hpp`: `SharedMemoryView`'s length, `SharedMemory::CreateOrOpen`, `Length()` and `GetView` are int64.
- `Socket/Socket.hpp`: `SocketHeader::CreateOrOpenSharedMemory` passes its int64 sum on, as C#; the int32 refusal added in §38
  is gone.
- `Socket/Protocol.hpp`: `GetAlignedEntryLength` computes in int inline, as C#'s.
- `SharedArray` keeps its int32 limit with C#'s own text, as C# does.
- **Checked:** the debug build is clean; ToolsTests, DataTests, ExecutionTests and `SocketTests inprocess` pass; CME's default and
  test targets build in a scratch copy. CME stores no length in an int32 (`CmeServer.hpp:238` casts to size_t;
  `CmeLogger.hpp:81` takes `HugePageLength`, still int).

## 45. 2026-12-16: Telegram prints a value as C#'s ToString() does (A24)

- `Tools/Telegram.hpp`: `ToText`, what `Send` prints for each argument, as C#'s `string.Join` calling `ToString()`.
  - An enum prints its name (`Tools::EnumName`).
  - A type without its own `ToString()` prints its full type name, as C#'s default `Type.ToString()` ("Data.Quote").
    It used to print JSON.
- `Tools/Tools.hpp`: `GetFullTypeName`, the namespace and the name joined by '.'; a template shows its arity, as `GetTypeName`.
- **Checked:** the debug build is clean; ToolsTests (new cases), DataTests and ExecutionTests pass; CME builds in a scratch copy.

## 46. 2026-12-16: C#'s audit (`cpp_alignment_audit_2026-12-16.md`), Tools and Socket sections, worked through (A20, part 1)

Every finding in these sections is classified. The ones already fixed by §38–§45 are not repeated. Changed now, as C#:
- **Application:**
  - SIGQUIT is taken as C#'s CancelKeyPress (Ctrl+Break) and prints the Ctrl+C line.
  - A SIGINT or SIGQUIT inherited ignored stays ignored, as .NET does.
  - SIGTERM prints C#'s "Terminate Signal (SIGTERM) Captured. Shutting down...". A test re-runs the binary to check each signal.
- **AtomicEnum:** default constructor (word 0). **Bitset:** member order and comments.
- **Tools:**
  - `IsProcessAlive` is true for its own pid, as `ProcessId.IsAlive`.
  - `Types.hpp` and `ArrayList.hpp` deleted (C++-only, unused here and in CME).
- **Latency:** `enum class CallId` with C#'s values, and an `explicit Latency(CallId)` constructor. `MaxRecords` is private.
- **LetterBox:** a disposed box throws .NET's text: "Cannot access a disposed object.\nObject name: '<Name>'.".
- **LowLatency:** a background thread's full name is set before its body runs; pthread keeps its first 15 characters.
- **Protocol:**
  - `CacheLine` and `HeaderLength` constants.
  - `Header64` keeps `alignas(64)`, so its layout is unchanged.
  - Member order and section comments as C#; exception texts as .NET's.
- **SeqLock:**
  - `SeqLockReader::Validate(s0, s1)` and `CurrentEven`. `MultiSeqLockWriter::SeqRef()`, and its field loses `alignas(64)`;
    it lives only in process memory, never in a shared layout.
  - `AcquireLock` is C#'s loop (pause after every failed attempt); acquire and release are seq_cst, as C#'s Interlocked.
- **Session:** members and constructor in C#'s order.
- **SharedArray:** `TryCopy`.
- **Socket:**
  - `TryReadToEnd`. `ChannelDirection : int32_t`.
  - ClientSocket texts include the length; Connect's "No socket" is a logic_error.
  - Member order and comments as C#.
- **String:** `GetHashCode()` (FNV-1a to the first zero) and `std::hash`.
- **HashMap:** .NET texts; `MixHash`/`ComputeMixedHash` private. **ByteQueue:** comments (CME still uses it; kept).
- **Logger:**
  - The thread label is the thread's name, else "Thread-N".
  - Logging after Dispose prints C#'s InvalidOperationException text; the write loop survives any exception.
- **Telegram:** .NET's reason phrases in HTTP errors.
- **Timestamp:**
  - C#'s mismatch and blank-string texts.
  - Double overloads of `AddMilliseconds/Seconds/Minutes/Hours/Days`, so `AddSeconds(0.5)` adds 500 ms, as C#.

Can't match (language): Bitset's indexer setter, the .NET exception object and stack trace in texts, `Thread.IsBackground`,
C#'s delegate method names, ManagedThreadId numbers. Not applicable: Windows-only, GUI-only, Mirror-only and phone-only members.
B6 (C++ refuses timestamps before 1970) stays an accepted difference.

For C#, sent to HFT_csharp:
- `Application.Actions` should be private.
- Skip the SIGTERM registration when SIGTERM was inherited ignored. A .NET probe shows the registration fires anyway, runs the
  chain, and the process then keeps running.
- AtomicEnum.cs comments hold mojibake ("â€”").
- Logger should be sealed, with `LogQueue` and `WriteLoop` private.
- The Telegram Dispose comment says errors go to the console, but with a null Logger they are dropped.

**Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME's default and test targets build in a
scratch copy.

## 47. 2026-12-16: C#'s audit, Data, Execution and Provider sections, worked through (A20, part 2)

Every finding in these sections is classified. The ones already fixed by §38–§46 are not repeated. Changed now, as C#:
- **Data:**
  - GenericTick: eight named statistic structs replace the templates; `TradingRules::s_tradingRulesByVenue`;
    `TradingStatusBit` removed.
  - Instrument: `TryGetQuote` is C#'s two-step, with no spin. `MarketByPriceRef` is renamed `MarketByPrice()`; `Quote()` added;
    the id constructor parameter dropped; null-hook errors are logic_error.
  - MarketByOrder: `NextPowerOfTwo`.
  - MarketByPrice: `WorstTicks()`; `SideByPrice64::Clear` removed; comments.
  - Tick:
    - TickHeader's reserved byte is named as C#'s (same size and offset).
    - `MarketByPrice`'s validating constructor ("Invalid mbpType: ..."). `SnapshotAsUpdate` no longer shrinks `dst`.
      `Diff`, `DiffBids` and `DiffAsks` are public.
    - Quote's constructor.
    - DB-20: C#'s TickType and GenericTickType comments, the overlap wording of C# `7d5624f` and the "never edit" warning.
  - Quote's MicroPrice computes in int64. This corrects §38, which said C++ already had P88's.
  - Series: `Markout = 14`, `Correl = 15` (new FileType values only), `Data::FillType`. Symbology: `SymbolLeg` at namespace
    level, access levels as C#.
- **Execution:**
  - Order: `OrderRisk` fields private; `FillType` moved to Data. `Execution::FillType` remains as a `using` until CME's
    `InstrumentRouter.hpp:523` switches to `Data::FillType`.
  - OrderIdAllocator: constant order and comments.
  - RateLimit: `IsRegularTradingHours` is false before the clock runs, as C#. RateLimit's constructors and `==`; the
    GetWarningRatio functions; `BucketNanoseconds` private.
- **Provider:**
  - AlertManager:
    - An exception alert's text is formatted on the alert thread, in .NET's layout: "<Type>: <what>", each inner exception
      after " ---> " closed by "--- End of inner exception stack trace ---", then "   at <function> in <file>:line N".
    - An empty Message is omitted from the JSON, as C#'s null. Both levels catch everything.
    - The Alert's added fields are outside the wire layout.
  - Allocate: `ControlAlgoStatus` ToString; `NewRiskLimitRequest` and `NewAnswer`.
  - Client:
    - `HasFreeOrderSlot`; the OrderTarget and Instrument callbacks; `position.OnFill` before `Fill`.
    - The `Latency(CallId::ClientReadExecution)` probe around each execution read, cancelled on an empty read, as C#.
  - Position:
    - AlgoStatus, `CanAlgoTrade`, the series names, the Fill callback; constructor `(instrument, context, clientId)`;
      `Header()` renamed `PositionHeader()`.
    - The `Latency(CallId::PositionTryGetQuote)` probe.
  - Context: `GetInstrumentHeaderIdByExchangeInstrumentId` moves up to Context; comments; `(Parameter 'x')` texts.
    `GetTelegramFilePath` is restored, as C#'s `Context.GetTelegramFilePath`: §39 removed it wrongly.
  - RiskLayer: the instrument check uses `InstrumentIds().Length()`; comments.
  - Server:
    - Members in C#'s order; `IsGuiName` private.
    - Messages are read through `AsRef<T>`, which refuses a short message with .NET's text.
    - The server name is read as an optional string; .NET's white space in LoadClients; the class threading comment.

Can't match: a runtime-size `stackalloc` (CME uses `Trade::s_maxSizeOfDelta`); the Instrument enum's place (include cycle);
SessionManager's reminder-edge timing; the .NET exception object. Not applicable: algo-only, GUI-only and Mirror-only members.
Recorded: A15 (one book per client context).

For C#, sent and done in C# `547bd50`: the unused `serverHeader` in `RiskLayer.ValidateInstrument`.

**Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass (new CSharpAuditDataTests and RiskLayer
cases); CME's default and test targets build in a scratch copy.

## 48. 2026-12-16: a Ctrl+C stop always exits 130; Telegram failures go to the console (C# `547bd50`)

- **`Tools/Application.hpp`, the exit status race ILink3 found on the box:**
  - The bug: two Ctrl+C stops of CmeServer on `12de632` exited 1 and 130. After the signal-started chain, main's waiting
    `OnExit` returned, main returned 0 and ran exit(), racing the signal thread's re-raise.
  - Now, after a chain a signal started, a later `OnExit` caller never returns: it parks, and the signal thread alone ends the
    process with 128 + the signal.
  - If a normal exit's chain is already running when a signal arrives, the signal thread doesn't re-raise; the normal exit ends
    the process with its own status.
  - The test runs CmeServer's shape (wait for IsExiting, OnExit, return 0) ten times under SIGINT. All ten die by SIGINT. Against
    the old code the same test fails (exit 0, and status 2 after main had returned).
- **SIGTERM** stays registered unconditionally, as C# (P90 as amended: .NET replaces SIGTERM's disposition before Main, so C# can't
  see an inherited-ignored SIGTERM). SIGINT and SIGQUIT inherited ignored stay ignored, as .NET's CancelKeyPress.
- **`Tools/Telegram.hpp`, as C# `547bd50`:** a delivery failure with no Logger is printed to the console ("<Type>: <what>"),
  where it was dropped. A Logger that throws also falls back to the console.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME builds in a scratch copy.

## 49. 2026-12-16: the audit's last C++ items (MEM-6, MEM-7, S-SM-C1, Clock C1); FillType alias dropped; J4 recorded

- **MEM-6, `Tools/Memory.hpp`:** the orphan sweep skips directories, and only directories, as C#'s `Directory.EnumerateFiles`
  (d_type, or stat when the file system reports DT_UNKNOWN). A directory named `HFT_*` no longer gets a lock file.
- **MEM-7:** `AlignLength` is `AlignLengthForPage`; the descriptor is the private `_backingFileDescriptor`; the constants are in
  C#'s order.
- **S-SM-C1, `Socket/SharedMemory.hpp`:** C#'s class and Dispose comments on `SharedMemoryView`.
- **Clock C1:** `Clock::UtcNow()` is `Clock::Now()`, as C#'s `Clock.Now`, so it is no longer confused with
  `Timestamp::UtcNow()`, the wall clock. CME never called it.
- **`Execution/Order.hpp`:** the `Execution::FillType` alias is gone; CME uses `Data::FillType`.
- **J4, recorded difference:** C++ `OmitEmpty` leaves out an empty string where C# leaves out only null. The output differs only
  for a C# member holding "", which no alert sets.
- **C# confirmed (HFT_csharp, 40 runs on .NET 10):** C# has no exit status race. .NET's CancelKeyPress never lets Main's return
  beat the re-raise. The exit status 1 seen early on 2026-12-16 came from a stalled process that had to be killed.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass; CME's default and test targets build in a
  scratch copy.

## 50. 2026-12-16: the calendar check names its environment's CalendarPublisher (C# `a1a2365`, P92)

- **Ported:** `ServerContext::ThrowIfCalendarNotRunning` now gives C#'s text: "... start its environment's CalendarPublisher first
  (CalendarPublisher Production for CME_Production, NewRelease for CME_NewRelease), then the server." It throws `std::logic_error`,
  C#'s `InvalidOperationException`. CME doesn't catch this by type.
- **Nothing to port (C53):** the `CmeEnvironment` enum, session events filed per environment, `CalendarPublisher Production|NewRelease`
  and CalendarDownloader running hourly are C#-only (Calendar), and CME's reader is CME's own change (68ade25).
- **P-number note:** this is C#'s P92. The earlier "second signal forces exit" proposal, also called P92, was dropped as a band-aid
  (A30 was fixed at its root in C# `2c2e258`).
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass. ProviderTests isn't run, as before (§ line 970):
  it needs a live server folder.

## 51. 2026-12-17: PositionOrderTarget's reference and remaining quantity, and ControlRiskLimit.FromRiskLimit (C# `4d6733a`, P93)

- **Ported (P93, structure only):** `PositionOrderTarget::GetRemainingQuantity(position, maxPosition)` is the clipped target minus the
  position, and `IsReached` is now that equal to 0. `TryGetReferenceTicks(sign, marketByPrice64, referenceTicks)` gives our side's
  best price, or the mid rounded away from crossing (`(bid + ask + (sign > 0 ? 0 : 1)) >> 1`), and is false while that side is empty
  (both sides for Mid). C++ has no algo and no order widget, which are C#'s two callers. The method is mirrored so the struct
  matches C#'s.
- **Ported, not listed in the P93 message:** `ControlRiskLimit::FromRiskLimit(riskLimit)`, from the same commit's
  `Provider/Allocate.cs`. It copies the row's instrument and limits, and leaves the client and strategy for the sender to stamp.
  C++ has `ControlRiskLimit`, so it matches C#.
- **Nothing to port:** Mirror's zlib link, the desk widgets, DataGrid headers and Publish.ps1 are C#-only.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass, with new checks for GetRemainingQuantity and
  for TryGetReferenceTicks on Best, Mid (a buy rounds down, a sell rounds up) and one-sided books.

## 52. 2026-12-21: Bitset<T>; Bitset64, Bitset32, Bitset16 and Bitset8 are its widths (C# `6973364`, P94)

- **Ported (P94, structure only):** `Tools/Bitset.hpp` is `template <typename T> class Bitset` over an unsigned integer, with
  every member `Bitset64` had. `Bitset64`, `Bitset32`, `Bitset16` and `Bitset8` are `using` aliases for
  `Bitset<uint64_t>`, `<uint32_t>`, `<uint16_t>` and `<uint8_t>`, as C#'s global aliases (C# `f8f8558` moved them to
  `Tools/Bitset.props`; build files only, nothing to port).
- **Same behaviour at every width:** an index masks to the width, as C#'s `T.One << index` (`& 15` for 16 bits); results stay in T
  (C++ promotes 16- and 8-bit operands to int, so every result is cast back); GetNthSetBit is the 64-bit pdep for 64 bits and the
  32-bit pdep, zero-extended, for the rest; RotateRight wraps at the width; JSON is a bare number, as `BitsetJsonConverter<T>`;
  `GetTypeName<Bitset64>()` is "Bitset`1", as C#'s `typeof(Bitset64).Name`.
- **Atomics, same effect:** C# uses `Interlocked.Or/And` for 64 and 32 bits and a compare-exchange loop for 16 and 8 (Interlocked
  has no narrower Or). C++ uses `std::atomic_ref<T>::fetch_or/fetch_and` at every width: one atomic read-modify-write with a full
  fence, which is what C#'s loop achieves.
- **Not lockstep:** `Bitset64` is still one `uint64_t`, 8 bytes, 8-aligned, so no row, wire or shared-memory layout changes. The
  shrink of `AlgoState.ReasonsByBehaviour` to 16 × `Bitset32` isn't approved; it would come as its own P item.
- **Nothing to port:** the `Logging/LoggingServer.cs` comments are C#-only.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass, with new checks for the 32-, 16- and 8-bit
  widths (index masking, highest bit, all-bits tests, pdep, rotation, MaskBetween, ToBitString, atomics from four threads, JSON,
  type name). CME builds against it in a scratch copy.

## 53. 2026-12-24: AlgoState is 128 bytes, and holds the position's order slots (C# `7d9eee4`, P95, lockstep L21)

- **Ported (P95):** `AlgoState` (`OrderType` 21) is 128 bytes, packed, in two cache lines:

  | Offset | Field | Bytes |
  |---|---|---|
  | 0 | `Header<OrderType>` | 4 |
  | 4 | reserved | 4 |
  | 8 | `IsOrderActive`: `Bitset64`, the client's order slots working for this position | 8 |
  | 16 | reserved | 48 |
  | 64 | `Timestamp` (when a reason last changed) | 8 |
  | 72 | `ReasonsByBehaviour`: `std::array<Bitset32, 14>`, indexed by `AlgoBehaviour` | 56 |

  static_asserts pin the size and the three offsets. `AlgoBehaviour` is at most 14 and `AlgoBehaviourReason` at most 32; the
  values are unchanged. `BehavioursString` walks each set's bits, as C#.
- **The client's `Position` owns the row, as C#:** `_isOrderActive` is gone. The slots live in the position's copy of the row,
  and `OnOrderActive`/`OnOrderDone` store them into the row in place (an `std::atomic_ref<uint64_t>` relaxed store, one aligned
  8-byte store as C#'s, no seqlock write). `SetBehaviour` and `IsBehaviourActive` moved onto `Position`, as C#'s (C++ has no
  `Algo`). A `ServerContext`'s positions have no row, as C#'s: they never take an order.
- **The server:** unchanged code. It maps `<server>/AlgoStates` (64 + 128 = 192-byte entries, as C#) and resets a row at
  `AllocatePosition` with a fresh `AlgoState`.
- **JSON:** `IsOrderActive` follows `Header`; `ReasonsByBehaviour` is an array of 14 numbers.
- **Nothing to port:** the `Bitset<T>` indexer's narrow read through `uint` is a speed change with the same result; C++'s read
  already gives it. C#'s `Array14<T>` is `std::array` here. C# `0c667b8` (desk and phone self-update) is C#-only.
- **Lockstep (L21):** the `<server>/AlgoStates` entry goes from 256 to 192 bytes, so the C++ server deploys with C# `7d9eee4`, on
  fresh shared memory.
- **Checked:** the debug build is clean; ToolsTests, DataTests and ExecutionTests pass, with new checks for the offsets, the JSON
  (IsOrderActive and 14 sets) and a byte-for-byte JSON read-back. CME builds against it in a scratch copy.

## 54. 2026-12-24: position ids, order rows per position, one market-data ring per product group (C# `fd45387` and `f097416`, P96, P97, P98, lockstep L22)

**Where:** branch `position-ids`, not main. It merges at the L22 weekend cutover, together with CME's side (ILink3, branch
`position-ids` of CME). Main stays on P95 so CME's builds keep working.

- **P96, ids and structs:** `OrderId`, `PositionHeader`, `ServerHeader`, `AllocatePosition`, `ControlAlgoStatus`,
  `ControlRiskLimit`, `RiskLimitRequest` and `ControlTransferPosition` as P96 lists them, each pinned by static_asserts.
  `GetFirstGeneration` takes a `Timestamp`.
- **P96, tables:** the 26 tables in P96's order, by the `ServerHeader`'s capacities. `SharedArray` lost `isDense`, as C#'s.
- **P96, behaviour:** allocation (`Server::AllocatePositionRows`, `ServerContext::AllocateServerPosition`,
  `AllocateStrategyPosition`), the week's file, admission's reset, close-out by block, `OnFill`, the RiskLayer by position in its own
  pool, transfers from and to the ServerStrategy as one fill, and `EnumerateOrders` (manual rows, then each governed block).
- **P97:** one ring per product group and channel. The admin thread opens and recovers a ring, then stores its pointer with
  release order; the market-data thread loads it with acquire order, so it never writes to a ring that is not ready.
- **P98:** the `AllocatePosition` replies carry the symbol and strategy, each position made goes to the audit's admin channel, and
  `LoadPositions` reads `ServerName` at the top level of the line.

**Recorded differences (none in shared memory or on the wire):**

- C++ still has one market-data reader and one book per client, not C#'s one `InstrumentFeed` per process (P55, A15). So `Client`
  has the feed's `Subscribe`, `ReadToEnd` and per-ring read limit itself.
- `Context::HasInstrument` is not virtual: a field says whose context it is, which keeps the book path free of an indirect call.
- C++ has no ManualClient, Workspace, widgets, Mirror or `NewPositionOrderStatusText`, so their parts of P96 aren't here.
- `ClientContext`'s position table is plain memory, read by its strategy thread alone; C#'s may be read by several.

**Checked:**

- Every changed struct and message, filled with values and at its defaults, printed by both languages from the C# source at
  `f097416`: same size, same bytes, same JSON.
- **Real C# clients on the C++ server**, in shared memory: an `AlgoClient`, its `ManualClient` and a server workspace's.
  Allocation with 16 and 32 rows, a full block, a spread filling three positions, manual orders for the strategy and for the
  server, a transfer from the ServerStrategy, a limit edit, a request approved, a master stop, and books off one shared ring.
  22 of 22 checks, six runs of six.
- C++ clients on the C++ server: 85 checks. They include a leg fill from slot 40 of a spread whose leg has 8 rows; a strategy that
  goes with 40 orders working, is refused `NotReady` while they work and, once they are done, comes back stopped with a clean row; a restart that keeps
  every id from the week's file whoever asks first; and a loaded position that has no order rows until its strategy asks.
- The shared ring: 30 contracts subscribed while 60 were written flat out (about 400,000 messages a run). Every book's levels
  ended as the server's, in every run. With the re-check removed on purpose, half the runs ended with a wrong book.
- Debug and Release (-O3) builds are clean; ToolsTests, DataTests and ExecutionTests pass, with new checks for the ids and `IdSet`.
- CME's adapter (ILink3, CME branch `position-ids`, 5469796) builds against this branch and its offline tests pass; reported by ILink3.
- **Not run:** CME's adapter live, a C++ client on a C# server, Logging and the Mirror, and any latency measurement.

**For C# to look at (all three fixed by C# `5f9aa20` and ported, see §55; kept here as they were found):**

1. **A stray id stops the wrong algo.** `Client.Create` no longer stamps the strategy, so an order made from another strategy's
   `Position.NewOrderId()` keeps that position. It is refused `StrategyIdIsWrong`, but the reject carries the other position's id, so
   the server stops the other strategy's algo and leaves the one with the bug running (seen in the C++ rig: S2 sent on S1's
   position; S1 was stopped, S2 stayed Live). Before P96 the sender's own strategy was stopped.
2. **Subscribing from inside a Trade handler.** A ring's reader reuses one buffer. `InstrumentFeed.OnTrade` raises the instrument's
   trade event and then applies the same message to the book. If the handler calls `GetInstrument` for a new contract of the same
   group, `Subscribe` reads that ring to its end and overwrites the buffer, so the trade applied next is another message. Until P97
   each instrument had its own reader, so this could not happen. Found by reading the code, not reproduced.
3. **A Create outside its position's block overwrites another strategy's live order.** `Server.OnOrderTarget` writes the Create's
   InFlight state into the row its id names, whether or not the RiskLayer accepted it, and nothing checks the slot against
   `OrderRowCount` or the sender against the position first. Reproduced in C++: S1 holds rows 0-7 and S2 rows 8-15; a Create for S1's
   position on slot 8 is refused `OrderIndexIsBusy`, but S2's acked order in row 8 is gone from it, so S2's next fill would throw
   "unknown clientOrderId". The library's clients never send such an id (`TryAllocate` stays inside the block, and a stray
   position is refused before sending), so it takes a client with a bug of its own. Before P96 such a client could only spoil its own
   64 rows. The cure is to check the slot and the sender before the row is written.

## 55. 2026-12-25: a create only on its own position and never over another order's row, no subscribe inside a market-data callback (C# `5f9aa20`, additions to P96 and P97)

**Where:** branch `position-ids`, as §54. No layout, struct member or JSON change.

- **P96:** `Position::TryAllocateOrderId` first makes the id the position's own template, then takes the slot and generation.
- **P96:** `RiskLayer::ValidatePosition` refuses an algo's slot past its position's rows (`ClientOrderIdIsWrong`).
- **P96:** `OrderRejected::OrderRowNotOwned` (bits 11 and 13). `Server::OnOrderTarget` writes and publishes InFlight only for a create
  whose row is free, and answers a create refused over its row with `Reject` alone.
- **P97:** `Client::Subscribe` throws while the rings are read or the changed books raised (`_isInPass`), with C#'s message. It is
  on `Client` because C++ has no `InstrumentFeed` (§54). The loop over the rings is a plain one again: no callback can add one.

**Checked:**

- C#'s suggested tests, written in C++ and run on the code before and after. Before: 13 checks fail, and subscribing inside a trade
  callback crashes the process. After: 36 of 36, also with bounds and undefined-behaviour checks on (alignment excepted: the packed
  structs are unaligned on purpose).
- The rig of §54 (86 checks, its stray-id check now expecting the order on the sender's own position), the ring stress (30 of 30 books,
  three runs), and real C# clients built from `5f9aa20` on the C++ server (22 of 22, four runs).
- Debug and Release builds are clean; ToolsTests, DataTests and ExecutionTests pass in both.
- **Not run:** what §54 lists, and CME's build against this commit.

**C#'s question: a create that names no position.** The C++ server survives it, as long as its caller catches, which CME's
execution loop does. Six kinds were sent through a real socket, each followed by a good order: algo and manual, an unallocated position
and one past the table, a server position, and an algo id whose row number is another strategy's live row.

- Every one throws out of `ReadExecution` before any row is written: `ThrowIfInstrumentIdOutOfRange(-1)`, the array's index check when
  the position is past the table, or `Index was outside the bounds of the array` when the row it lands on is live.
- The bad message is consumed, the rest of the channel is read on the next call, and the good order went out every time.
- The sender gets no reject, and the only trace is the exception's alert. Left as it is, as in C#.
