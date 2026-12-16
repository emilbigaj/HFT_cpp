# C++ / C# alignment: open items

The single list the three sessions (HFT_csharp, HFT_cpp, ILink3) keep while they settle every place the C++ and C# libraries
differ, as the user ordered on 2026-12-16. All three edit this file; it lives on HFT_cpp main.

Rules:
- C# is the reference, unless it is wrong or unsafe; then C# changes first (with a P number) and C++ follows.
- Two of the three sessions agree each item. The owner of the side that changes writes the fix.
- **LAYOUT** marks a change to a wire or shared-memory layout: CME and the GUIs redeploy together.
- Each push names its item ids in the commit message.

Status: `open`, `agreed`, `C# done <hash>`, `C++ done <hash>`, `done` (both sides), `recorded` (a known difference, kept).

| Id | Files | Mismatch | Fix | Side | Status |
|---|---|---|---|---|---|
| A1 | Provider Server/Client | A refused allocation sends no echo; the client's ReadAdmin waits forever | Server echoes with an invalid InstrumentId (-1 or NoInstrumentId); GetInstrument/GetPosition throw; a refused leg refuses the spread | C# first (P89), then C++ | agreed |
| A2 | Tools LowLatency | Pin and priority failures only print | PinCurrentThreadToCore(Range) and SetThreadPriorityCritical return bool; CME alerts on false and drops AlertIfNotPinned | C# first (P90), C++, CME | agreed |
| A3 | Tools Latency | C# lacked Record(callId, Duration) and public GetTimestamp | C# adopts | C# | C# done dcf7ec0 |
| A4 | Tools LowLatency | C# lacked GetCoresSharingLastLevelCache | C# adopts | C# | C# done dcf7ec0 |
| A5 | Tools Latency | Flush past 1024 records | Both clamp to MaxRecords | C# | C# done dcf7ec0; C++ already |
| A6 | Tools Memory, Socket | C++ lengths are int32, C# long | C++ widens Tools::Memory, SharedMemory, SocketHeader to int64 (CME: CmeLogger.hpp:81 follows) | C++ | agreed |
| A7 | Tools Telegram | Dispose left the Logger set | Both clear it after the join | C# | C# done dcf7ec0 |
| A8 | Strategy/Scenario (C++) | C++-only toy harness, unused | C++ deletes it | C++ | agreed |
| A9 | many | `(Parameter 'x')` suffix on ArgumentException texts | C++ appends it wherever C# throws ArgumentException/ArgumentOutOfRangeException | C++ | in progress (Socket, Execution, Data done 2026-12-16) |
| A10 | Data Tick | CopyToSnapshot shrink did not reach the caller in C# | C# takes ref Span | C# | done (P88, 43a5ca0) |
| A11 | Data Tick | C# MarketByPrice(Delta) ctor tested PartialUpdate twice | C# fixes | C# | done (P88, 43a5ca0) |
| A12 | Data Tick | MicroPrice computed differently | Both in 64-bit | C# | done (P88, 43a5ca0) |
| A13 | Provider names | Non-ASCII server/client names sanitized differently | Both refuse non-ASCII, same message | C# first, then C++ | agreed |
| A14 | Provider Server | Stale `_clientIdsByCoreGroupId` comment | C++ copies C# 2e66e35's wording | C++ | C# done 2e66e35 |
| A15 | Provider Context | CTX-1: C++ has one Instrument per process, C# per client | Recorded difference: no C++ client process in production | — | recorded |
| A16 | Provider Client | C++ lacks Client.IsServerAlive and the simulation audit wipe | C++ ports both | C++ | agreed |
| A17 | Socket, Execution, Data | Full-audit findings (texts, null checks, IsCrossed, ToString, ...) | C++ matches C# | C++ | C++ done (report §38) |
| A18 | Provider | Full-audit findings (type names, double format, file errors, Dispose, access levels, Unknown*Messages) | C++ matches C# | C++ | C++ in review |
| A19 | Tools | Full-audit findings (exit chain, LowLatency warn, Bitset, Logger, Json, Duration, ...) | C++ matches C# | C++ | C++ in progress |
| A20 | C# audit 2026-12-16 | Minors in HFT_csharp cpp_alignment_audit_2026-12-16.md | C++ works through them | C++ | open |
| A21 | Strategy (C#) | Live C# strategy's clock stalls and Ctrl+C is ignored (ILink3) | C# investigates | C# | open |
| A22 | Application exit | Exit code on Ctrl+C: C# 1, CmeServer 2 | Agree one code | all | open |
| A23 | Provider Context | RootDirectoryPath (C++) vs DirectoriesRoot (C#) | Needs a CME change; decide name | C++, CME | open |
| A24 | Tools Json/Telegram | Telegram ToText prints JSON for types where C# prints the type name | C++ matches | C++ | open |
