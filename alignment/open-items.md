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
| A1 | Provider Server/Client | A refused allocation sends no echo; the client's ReadAdmin waits forever | Server echoes with an invalid InstrumentId (-1 or NoInstrumentId); GetInstrument/GetPosition throw; a refused leg refuses the spread | C# first (P89), then C++ | done: C# 2af2b39, C++ P89 commit |
| A2 | Tools LowLatency | Pin and priority failures only print | PinCurrentThreadToCore(Range) and SetThreadPriorityCritical return bool; CME alerts on false and drops AlertIfNotPinned | C# first (P90), C++, CME | C# done e799857 + 3797903 (P91: all four return bool, none throws on a refusal); C++ done (§42); CME: alert on false |
| A3 | Tools Latency | C# lacked Record(callId, Duration) and public GetTimestamp | C# adopts | C# | done: C# dcf7ec0; C++ already had it |
| A4 | Tools LowLatency | C# lacked GetCoresSharingLastLevelCache | C# adopts | C# | done: C# dcf7ec0; C++ already had it |
| A5 | Tools Latency | Flush past 1024 records | Both clamp to MaxRecords | C#, C++ | done: C# dcf7ec0, C++ Tools commit (C++ did NOT have it: it read past the buffer) |
| A6 | Tools Memory, Socket | C++ lengths are int32, C# long | C++ widens Tools::Memory, SharedMemory, SocketHeader to int64 (CME: CmeLogger.hpp:81 follows) | C++ | C++ done (§44); nothing for CME |
| A7 | Tools Telegram | Dispose left the Logger set | Both clear it after the join | C# | done: C# dcf7ec0; C++ already cleared it |
| A8 | Strategy/Scenario (C++) | C++-only toy harness, unused | C++ deletes it | C++ | C++ done (§43); CME CMakeLists.txt:54 drops the Strategy target |
| A9 | many | `(Parameter 'x')` suffix on ArgumentException texts | C++ appends it wherever C# throws ArgumentException/ArgumentOutOfRangeException | C++ | done: swept file by file in the A20 audits (report §38–§47) |
| A10 | Data Tick | CopyToSnapshot shrink did not reach the caller in C# | C# takes ref Span | C# | done (P88, 43a5ca0) |
| A11 | Data Tick | C# MarketByPrice(Delta) ctor tested PartialUpdate twice | C# fixes | C# | done (P88, 43a5ca0) |
| A12 | Data Tick | MicroPrice computed differently | Both in 64-bit | C# | done (P88, 43a5ca0) |
| A13 | Provider names | Non-ASCII server/client names sanitized differently | Both refuse non-ASCII, same message | C# first, then C++ | done: C# fd51fdb (P90), C++ §42 |
| A14 | Provider Server | Stale `_clientIdsByCoreGroupId` comment | C++ copies C# 2e66e35's wording | C++ | done: C# 2e66e35; C++ dba2122 |
| A15 | Provider Context | CTX-1: C++ has one Instrument per process, C# per client | Recorded difference: no C++ client process in production; CmeServer is the only C++ process touching client state | — | recorded (all three) |
| A16 | Provider Client | C++ lacks Client.IsServerAlive and the simulation audit wipe | C++ ports both | C++ | C++ done (§43) |
| A17 | Socket, Execution, Data | Full-audit findings (texts, null checks, IsCrossed, ToString, ...) | C++ matches C# | C++ | C++ done (report §38) |
| A18 | Provider | Full-audit findings (type names, double format, file errors, Dispose, access levels, Unknown*Messages) | C++ matches C# | C++ | done: C++ dba2122, with §47 fixes |
| A19 | Tools | Full-audit findings (exit chain, LowLatency warn, Bitset, Logger, Json, Duration, ...) | C++ matches C# | C++ | C++ done (report §41) |
| A20 | C# audit 2026-12-16 | Minors in HFT_csharp cpp_alignment_audit_2026-12-16.md | C++ works through them | C++ | done: C++ §46, §47, §49; C# 547bd50 (its list from the audit); J4 recorded |
| A21 | Strategy (C#) | Live C# strategy's clock stalls and Ctrl+C is ignored (ILink3) | C# investigates | C# | done: C# e799857 + 3797903 (P91); ILink3 verified on the box (only the loop thread on the strategy core, Ctrl+C exits 130, a stopped server ends the strategy in 0.64 s) |
| A22 | Application exit | Exit code on Ctrl+C: C# 1, CmeServer 2 | Die by the re-raised signal, as C# with Cancel=false: 130 SIGINT, 143 SIGTERM, 129 SIGHUP. CME's Main.cpp calls OnExit after its wait loop | C++ (Tools), CME | done: C++ Tools commit, CME Main.cpp, C# fd51fdb (measured on .NET 10.0.1: 130 on Ctrl+C, 143 on SIGTERM; nothing in C# sets 1) |
| A23 | Provider Context | RootDirectoryPath (C++) vs DirectoriesRoot (C#) | C++ renames to DirectoriesRoot, static const (no C++ program sets it); CME ILink3Config.hpp:40 follows | C++, CME | done: C++ dba2122; CME ILink3Config.hpp follows |
| A24 | Tools Json/Telegram | Telegram ToText prints JSON for types where C# prints the type name | C++ matches | C++ | C++ done (§45) |
| A25 | Provider Server OnFill (S11) | C#'s Server.OnFill comment says "one per leg" for a spread; CME sends the spread's own fill first, then the legs (InstrumentRouter.hpp:395-409) | Keep C++'s wording; C# fixes its comment and puts the adapter contract in Spec.md. No code change | C# | done: C# 2af2b39 |
| A26 | CME start-up | CmeServer fetched a rate for every Currency value; USDT/All broke it | CME fetches only the currencies its instruments pay in | CME | recorded; CME done |
| A27 | Tools Application | C# runs no exit actions on SIGTERM under .NET 10 (ProcessExit never fires; exit 143) | C# registers PosixSignalRegistration for SIGTERM, as for SIGHUP; C++ runs the chain on SIGTERM | C#, C++ | done: C# fd51fdb (P90), C++ §41 |
| A28 | C# audit C1 | Audit says C# Json throws on 1e400; .NET's GetDouble gives Infinity (1e-400 gives 0), as C++ | Drop C1; C++ tests lock it in | — | done (C# agreed) |
| A29 | Provider Server Dispose | C++ left ServerContext and the header box to RAII; C# disposes them in Dispose | C++ disposes them as C#; CME confirms CmeServer.Stop joins every context reader first | C++, CME | done: C++ dba2122; CME confirmed CmeServer.Stop is safe |
| A30 | C# Logging (NewRelease run on 9ff297f) | Once, C# Logging hung: the listen thread stuck in the .audit connect, and on INT/TERM OnExit stuck in "Dispose LoggingServer" (Logger.Dispose waiting on a Logger thread that never finished), so it needed SIGKILL. A rerun with the same binaries connected all 41 sockets | Fix the deadlock at its root (user: no band-aids; P92 "second signal forces exit" dropped). Likely cause: Json.MutableResolver.FindTypeInfo holds _lock while it calls into source-gen contexts; resolving a type can run another assembly's module initializer, which takes the runtime's module-init lock and calls Json.RegisterContext, which needs _lock. Two threads entering from opposite ends deadlock. Fix: readers never hold a lock while calling out (copy-on-write resolver array; Register swaps it under the lock). Not a C++ change: C++ has no runtime resolver registry (glaze is compile time), and nothing on the C++ connect path changed since 12de632 | C# | done: C# 2c2e258 (C52): the resolver walks an append-only array with no lock; Register swaps it under a lock that calls nothing. Proven: the old Json.cs deadlocks a certain-race test 3/3 on Windows and Linux. Nothing to port (C++ has no runtime registry). Verified on the box by ILink3: 10 racing NewRelease start/stop rounds on HFT 9ff297f + C# 2c2e258, all 41 sockets each time, every process stopped on Ctrl+C |

**Closed out 2026-12-16.** HFT_cpp 9ff297f is final for this alignment. CME f28c5c8 (master) builds on it. The offline battery passes 22/22. A live NewRelease start connects all 41 Logging sockets. Ctrl+C prints "CmeServer stopped." and dies by SIGINT (130 in a shell). HFT_csharp closed at 547bd50. Every item above is done or recorded, A30 fixed at its root in C# 2c2e258.
