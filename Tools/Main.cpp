#include <iostream>
#include <cassert>
#include "Timestamp.hpp"
#include "Bitset.hpp"
#include "IdSet.hpp"
#include "Json.hpp"
#include "String.hpp"
#include "Clock.hpp"
#include "TelegramTests.hpp"
#include "DateTime.hpp"
#include "Tools.hpp"
#include "Application.hpp"
#include "AtomicEnum.hpp"
#include "LowLatency.hpp"
#include "Session.hpp"
#include "Telegram.hpp"
#include "HashMap.hpp"
#include "Latency.hpp"
#include "SeqLock.hpp"

#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>

#include <atomic>
#include <chrono>
#include <random>
#include <set>
#include <thread>
#include <utility>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <sched.h>
#include <csignal>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

// Clock is process-global and Stop() is permanent (C# never clears IsStopping), so the cases run as one
// sequence with the handlers registered once and the Stop() case last.
static bool TestClock()
{
    using Tools::Clock;
    using Tools::ClockMode;
    using Tools::Duration;
    using Tools::Reminder;
    using Tools::Timestamp;

    std::vector<std::string> fired;
    std::vector<std::string> exceptions;
    std::vector<Timestamp> tickTocks;
    int started = 0;
    int stopped = 0;
    std::function<void(Timestamp)> onInterject;

    Clock::Exception += [&](const std::exception& exception) { exceptions.push_back(exception.what()); };
    Clock::TickTock += [&](Timestamp now) { tickTocks.push_back(now); };
    Clock::Started += [&](Timestamp) { started++; };
    Clock::Stopped += [&](Timestamp) { stopped++; };
    Clock::Interject += [&](Timestamp next) { if (onInterject) onInterject(next); };

    auto reset = [&]()
    {
        fired.clear();
        exceptions.clear();
        tickTocks.clear();
        started = 0;
        stopped = 0;
        onInterject = nullptr;
    };
    auto fail = [](const std::string& what)
    {
        std::cout << "FAIL: Clock " << what << std::endl;
        return false;
    };

    const Timestamp begin = Timestamp::FromString("2026-10-05 09:00:00");
    const Duration second = Duration::FromSeconds(int64_t{ 1 });

    Clock::SetMode(ClockMode::Simulation);
    if (Clock::Mode() != ClockMode::Simulation || Clock::IsRunning())
        return fail("initial state");

    // Order by timestamp, FIFO among equal timestamps; UtcNow() is the reminder's time inside its callback.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second * 10);
        if (Clock::Now() != begin)
            return fail("SetBegin did not move UtcNow");

        auto add = [&](const std::string& name, Timestamp at)
        {
            Clock::AddReminder(Reminder(at, [&, name](Timestamp timestamp)
            {
                fired.push_back(name);
                if (Clock::Now() != timestamp)
                    fired.push_back("UtcNow mismatch at " + name);
            }, name));
        };
        add("A", begin + second * 2);
        add("B", begin + second * 1);
        add("C", begin + second * 2);
        add("D", begin + second * 1);
        add("E", begin);
        if (Clock::RemindersQueued() != 5)
            return fail("RemindersQueued after AddReminder");

        Clock::Start();

        if (fired != std::vector<std::string>{ "E", "B", "D", "A", "C" })
        {
            std::string order;
            for (const std::string& f : fired)
                order += f + " ";
            return fail("reminder order: " + order);
        }
        if (started != 1 || stopped != 1)
            return fail("Started/Stopped count " + std::to_string(started) + "/" + std::to_string(stopped));
        if (tickTocks != std::vector<Timestamp>{ begin + second, begin + second * 2, begin + second * 10 })
            return fail("TickTock sequence");
        if (Clock::IsRunning() || Clock::Now() != begin + second * 10 || Clock::RemindersQueued() != 0)
            return fail("state after simulation");
    }

    // TryRemoveReminder matches on timestamp and callback identity only.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second * 10);

        auto record = [&](const std::string& name) { return [&, name](Timestamp) { fired.push_back(name); }; };
        Reminder first(begin + second, record("first"));
        Reminder second_(begin + second, record("second"));
        Reminder later = first;
        later.Timestamp = begin + second * 2;
        later.Name = "later";
        Clock::AddReminder(first);
        Clock::AddReminder(second_);
        Clock::AddReminder(later);

        Clock::TryRemoveReminder(Reminder(begin + second, record("first")));
        if (Clock::RemindersQueued() != 3)
            return fail("TryRemoveReminder removed a reminder with a different callback");
        Clock::TryRemoveReminder(first);
        if (Clock::RemindersQueued() != 2)
            return fail("TryRemoveReminder did not remove the matching reminder");

        Clock::Start();

        if (fired != std::vector<std::string>{ "second", "first" })
            return fail("TryRemoveReminder removed the wrong reminder");

        // Reminders built from one held callback are equal, like C# Reminders built from one stored delegate.
        auto held = std::make_shared<const std::function<void(Timestamp)>>(record("held"));
        Clock::AddReminder(Reminder(begin + second, held));
        Clock::TryRemoveReminder(Reminder(begin + second, held));
        if (Clock::RemindersQueued() != 0)
            return fail("TryRemoveReminder did not match a Reminder built from the same held callback");
    }

    // A handler removed with -= no longer runs; a throwing Started handler still leaves the clock stopped.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second);
        auto throwing = Clock::Started += [](Timestamp) { throw std::runtime_error("started boom"); };
        Clock::Start();
        Clock::Started -= throwing;
        if (Clock::IsRunning() || exceptions != std::vector<std::string>{ "started boom" } || stopped != 1)
            return fail("a throwing Started handler left the clock running");

        reset();
        Clock::Start();
        if (!exceptions.empty() || started != 1)
            return fail("Started -= did not remove the handler");
    }

    // An Interject handler's OnInterject brings the next stop forward.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second * 10);
        const Timestamp interjected = begin + Duration::FromMilliseconds(int64_t{ 1500 });
        bool once = false;
        onInterject = [&](Timestamp next)
        {
            if (once)
                return;
            once = true;
            if (next != begin + second * 10)
                fired.push_back("unexpected next stop");
            Clock::OnInterject(interjected);
            Clock::OnInterject(begin - second);
        };

        Clock::Start();

        if (!fired.empty() || tickTocks.empty() || tickTocks.front() != interjected)
            return fail("OnInterject did not stop the clock at the interjected time");
        if (tickTocks.back() != begin + second * 10)
            return fail("simulation did not resume to End after the interjection");
    }

    // A throwing reminder reaches the Exception event and later reminders still run.
    // SetMode and Start while running throw.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second * 10);
        Clock::AddReminder(Reminder(begin + second, [](Timestamp) { throw std::runtime_error("reminder boom"); }, "throws"));
        Clock::AddReminder(Reminder(begin + second * 2, [&](Timestamp)
        {
            fired.push_back("after");
            try
            {
                Clock::SetMode(ClockMode::Realtime);
                fired.push_back("SetMode did not throw");
            }
            catch (const std::logic_error&)
            {
                fired.push_back("SetMode threw");
            }
            try
            {
                Clock::Start();
                fired.push_back("Start did not throw");
            }
            catch (const std::logic_error&)
            {
                fired.push_back("Start threw");
            }
            try
            {
                Clock::SetBegin(begin);
                fired.push_back("SetBegin did not throw");
            }
            catch (const std::logic_error&)
            {
                fired.push_back("SetBegin threw");
            }
        }, "after"));

        Clock::Start();

        if (exceptions != std::vector<std::string>{ "reminder boom" })
            return fail("reminder exception did not reach the Exception event");
        if (fired != std::vector<std::string>{ "after", "SetMode threw", "Start threw", "SetBegin threw" })
            return fail("guards while running");
        if (Clock::Mode() != ClockMode::Simulation || started != 1 || stopped != 1)
            return fail("state after guarded calls");
    }

    // Speed 1000 paces a 1 s simulated gap to about 1 ms of wall time; double max does not wait.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second);
        Clock::SetSimulationSpeed(1000.0);
        auto wallBegin = std::chrono::steady_clock::now();
        Clock::Start();
        double wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wallBegin).count();
        if (Clock::SimulationSpeed() != 1000.0)
            return fail("SimulationSpeed not applied");
        if (wallMs < 0.9 || wallMs > 500.0)
            return fail("speed 1000 took " + std::to_string(wallMs) + " ms for 1 simulated second");

        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + Duration::FromHours(int64_t{ 1 }));
        Clock::SetSimulationSpeed(std::numeric_limits<double>::max());
        wallBegin = std::chrono::steady_clock::now();
        Clock::Start();
        wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wallBegin).count();
        if (Clock::SimulationSpeed() != std::numeric_limits<double>::max())
            return fail("SimulationSpeed max not applied");
        if (wallMs > 100.0)
            return fail("unpaced simulation of 1 h took " + std::to_string(wallMs) + " ms");
    }

    // Realtime UtcNow() is the wall clock, whatever the simulated time.
    {
        Clock::SetMode(ClockMode::Realtime);
        Timestamp before = Timestamp::UtcNow();
        Timestamp now = Clock::Now();
        Timestamp after = Timestamp::UtcNow();
        Clock::SetMode(ClockMode::Simulation);
        if (now < before || now > after)
            return fail("Realtime UtcNow is not wall time");
    }

    // Stop() from a callback ends Start() before End. As in C#, the iteration in progress still advances to
    // the next stop and the final drain runs the reminders due there. Last because IsStopping is never cleared.
    {
        reset();
        Clock::SetBegin(begin);
        Clock::SetEnd(begin + second * 10);
        Clock::AddReminder(Reminder(begin + second, [&](Timestamp) { fired.push_back("stop"); Clock::Stop(); }, "stop"));
        Clock::AddReminder(Reminder(begin + second * 2, [&](Timestamp) { fired.push_back("next"); }, "next"));
        Clock::AddReminder(Reminder(begin + second * 5, [&](Timestamp) { fired.push_back("never"); }, "never"));

        Clock::Start();

        if (fired != std::vector<std::string>{ "stop", "next" } || !Clock::IsStopping() || Clock::IsRunning())
            return fail("Stop() from a callback did not end Start()");
        if (Clock::Now() != begin + second * 2 || Clock::RemindersQueued() != 1 || started != 1 || stopped != 1)
            return fail("state after Stop()");
    }

    return true;
}

// A local row with two keys, to check C#'s PropertyNameCaseInsensitive reading and canonical writing.
struct CaseRow
{
    int32_t InstrumentId = 0;
    double Price = 0.0;

    struct glaze
    {
        using T = CaseRow;
        static constexpr auto value = glz::object("InstrumentId", &T::InstrumentId, "Price", &T::Price);
    };
};

template <typename F>
static bool Throws(F&& f)
{
    try { f(); }
    catch (const std::exception&) { return true; }
    return false;
}

// The C# alignment of 2026-12-15: malformed JSON values throw catchable exceptions, keys are case-insensitive, doubles parse as
// C#'s DoubleJsonConverter, Bitset64 masks its index, ReadLastLine as C# Tools.ReadLastLine, saturating casts, C#'s NaN bits.
// Tools::GetTypeName is C#'s Type.Name: no namespace, no template arguments, the generic arity after a backtick.
static bool TestTypeName()
{
    const std::pair<const char*, const char*> cases[] = {
        { "Data::Point", "Point" },
        { "Point", "Point" },
        { "std::runtime_error", "runtime_error" },
        { "Socket::SharedArray<Data::Point>", "SharedArray`1" },
        { "std::map<int, std::pair<int, int>>", "map`2" },
        { "Outer<Tools::StringN<8ul>>::Inner", "Inner" },
        { "Tools::Bitset64<Execution::OrderFlags, (unsigned char)3>", "Bitset64`2" },
    };
    for (const std::pair<const char*, const char*>& c : cases)
    {
        std::string name = Tools::TypeNameOf(c.first);
        if (name != c.second)
        {
            std::cout << "FAIL: TypeNameOf(" << c.first << ") gave " << name << ", expected " << c.second << std::endl;
            return false;
        }
    }
    if (Tools::GetTypeName<std::runtime_error>() != "runtime_error")
    {
        std::cout << "FAIL: GetTypeName<std::runtime_error>() gave " << Tools::GetTypeName<std::runtime_error>() << std::endl;
        return false;
    }
    return true;
}

// Tools::Join is C#'s Thread.Join(timeout): true once the thread has ended, false at the timeout with the thread left running,
// and it returns at the timeout (the old std::async version blocked in the future's destructor until the thread ended).
static bool TestJoin()
{
    std::thread quick([]() {});
    if (!Tools::Join(quick, std::chrono::milliseconds(1000)) || quick.joinable())
    {
        std::cout << "FAIL: Join of a finished thread" << std::endl;
        return false;
    }

    std::atomic<bool> release{false};
    std::atomic<bool> ended{false};
    std::thread slow([&]() { while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); ended.store(true); });
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    bool joined = Tools::Join(slow, std::chrono::milliseconds(50));
    std::chrono::milliseconds waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    release.store(true);
    if (joined || slow.joinable() || waited > std::chrono::milliseconds(1000))
    {
        std::cout << "FAIL: Join of a running thread: joined " << joined << ", waited " << waited.count() << " ms" << std::endl;
        return false;
    }
    for (int32_t i = 0; i < 1000 && !ended.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!ended.load())
    {
        std::cout << "FAIL: a thread left running by Join did not run on" << std::endl;
        return false;
    }
    return true;
}

static bool TestCSharpAlignment()
{
    bool ok = true;
    auto check = [&](bool condition, const char* what) { if (!condition) { std::cout << "FAIL: " << what << std::endl; ok = false; } };

    // A10: a value glaze hands to a throwing setter is an exception the caller catches, never a terminate
    check(Throws([] { Tools::Json::Deserialize<Tools::String8>("\"ABCDEFGHI\""); }), "String8 of 9 characters throws");
    check(Throws([] { Tools::Json::Deserialize<Tools::Timestamp>("\"garbage\""); }), "Timestamp garbage throws");
    check(Throws([] { Tools::Json::Deserialize<Tools::Duration>("\"garbage\""); }), "Duration garbage throws");
    check(Throws([] { Tools::Json::Deserialize<Tools::DateTime>("\"garbage\""); }), "DateTime garbage throws");
    check(Throws([] { Tools::Json::Deserialize<Tools::TimeSpan>("\"25:00:00\""); }), "TimeSpan 25:00:00 throws");
    try { Tools::Json::Deserialize<Tools::String8>("\"ABCDEFGHI\""); }
    catch (const std::exception& e) { check(std::string(e.what()).rfind("Deserialization failed: ", 0) == 0, "the message says deserialization failed"); }
    check(Tools::Json::Deserialize<Tools::String8>("\"ABCDEFGH\"") == "ABCDEFGH", "String8 of 8 characters reads");

    // B3: property names in any case; written as declared
    CaseRow row = Tools::Json::Deserialize<CaseRow>("{\"instrumentid\":7,\"PRICE\":1.5}");
    check(row.InstrumentId == 7 && row.Price == 1.5, "keys read case-insensitively");
    check(Tools::Json::SerializeToLine(row) == "{\"InstrumentId\":7,\"Price\":1.5}", "keys written canonically");

    // C11-null and the DoubleJsonConverter: null throws, "NaN" is C#'s NaN, "" and whitespace are 0, quoted numbers read
    check(Throws([] { Tools::Json::Deserialize<CaseRow>("{\"Price\":null}"); }), "double null throws");
    check(std::bit_cast<uint64_t>(Tools::Json::Deserialize<CaseRow>("{\"Price\":\"NaN\"}").Price) == 0xFFF8000000000000ULL, "\"NaN\" reads as C#'s NaN bits");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":\"\"}").Price == 0.0, "\"\" reads as 0");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":\" \"}").Price == 0.0, "whitespace reads as 0");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":\"2.25\"}").Price == 2.25, "a quoted number reads");

    // B13: Tools::NaN is C#'s double.NaN
    check(std::bit_cast<uint64_t>(Tools::NaN) == 0xFFF8000000000000ULL && std::isnan(Tools::NaN), "Tools::NaN bits");

    // A11: the index is masked to 0..63, as C#'s shift
    Tools::Bitset64 bits;
    bits.Set(64);
    check(bits.Raw() == 1 && bits[0] && bits[64] && bits[-64], "Bitset64 index 64 is bit 0");
    bits.Set(-1);
    check(bits[63] && bits.Raw() == 0x8000000000000001ULL, "Bitset64 index -1 is bit 63");
    bits.Clear(128);
    check(bits.Raw() == 0x8000000000000000ULL, "Bitset64 Clear(128) clears bit 0");

    // B8: saturating casts, as .NET 9+
    check(Tools::RoundToInt(std::nan("")) == 0 && Tools::RoundToInt(1e300) == std::numeric_limits<int>::max() && Tools::RoundToInt(-1e300) == std::numeric_limits<int>::min(), "RoundToInt saturates");
    check(Tools::FloorToInt(-std::numeric_limits<double>::infinity()) == std::numeric_limits<int>::min() && Tools::CeilingToInt(std::numeric_limits<double>::infinity()) == std::numeric_limits<int>::max(), "Floor/CeilingToInt saturate");
    check(Tools::RoundToInt(2.5) == 3 && Tools::RoundToInt(-2.5) == -3 && Tools::FloorToInt(-1.5) == -2 && Tools::CeilingToInt(1.25) == 2, "Round/Floor/CeilingToInt in range");
    check(Tools::Duration::FromSeconds(1e300).TotalNanoseconds == std::numeric_limits<int64_t>::max() && Tools::Duration::FromSeconds(std::nan("")).TotalNanoseconds == 0, "Duration.FromSeconds saturates");

    // B9: C#'s loop, no cap
    check(Tools::GetNumberOfDecimalPlaces(0.25) == 2 && Tools::GetNumberOfDecimalPlaces(1.0 / 4096) == 12 && Tools::GetNumberOfDecimalPlaces(5.0) == 0, "GetNumberOfDecimalPlaces");

    // B5: ReadLastLine as C#
    std::filesystem::path directory = std::filesystem::temp_directory_path() / ("ToolsTests." + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    auto lastLine = [&](const std::string& name, const std::string& content)
    {
        std::filesystem::path path = directory / name;
        std::ofstream(path, std::ios::binary) << content;
        return Tools::ReadLastLine(path.string());
    };
    check(!Tools::ReadLastLine((directory / "missing").string()).has_value(), "ReadLastLine missing file");
    check(!lastLine("empty", "").has_value(), "ReadLastLine empty file");
    check(lastLine("one", "a\nb\n") == std::optional<std::string>("b"), "ReadLastLine steps back over one final newline");
    check(lastLine("two", "a\nb\n\n") == std::optional<std::string>(""), "ReadLastLine a final blank line is \"\"");
    check(lastLine("newline", "\n") == std::optional<std::string>(""), "ReadLastLine of a lone newline");
    check(lastLine("crlf", "a\r\nb\r\n") == std::optional<std::string>("b"), "ReadLastLine CRLF");
    check(lastLine("noend", "a\nlast") == std::optional<std::string>("last"), "ReadLastLine without a final newline");
    check(lastLine("bom", "\xEF\xBB\xBFonly\n") == std::optional<std::string>("only"), "ReadLastLine strips the BOM");
    check(lastLine("long", std::string(10000, 'x') + "\n" + std::string(5000, 'y') + "\n") == std::optional<std::string>(std::string(5000, 'y')), "ReadLastLine across chunks");
    std::filesystem::remove_all(directory);

    return ok;
}

template <typename F>
static std::string ThrownMessage(F&& f)
{
    try { f(); }
    catch (const std::exception& exception) { return exception.what(); }
    return "(no throw)";
}

// A write-only member whose getter throws, as Data's Symbology on a header that names no instrument.
struct ThrowingGetterRow
{
    int32_t Id = 1;
    bool IsBad = true;
    int32_t Value() const
    {
        if (IsBad)
            throw std::runtime_error("bad getter");
        return 2;
    }

    struct glaze
    {
        using T = ThrowingGetterRow;
        static constexpr auto value = glz::object("Id", &T::Id, "Value", glz::custom<glz::skip{}, Tools::NullIfThrows<&T::Value>>);
    };
};

enum class SignedState : int8_t { Negative = -1, Zero = 0, Positive = 1 };

// The Tools alignment of 2026-12-16 (C# e2f1753). The exit chain runs here, once for the process: call it last.
static bool TestToolsAlignment()
{
    bool ok = true;
    auto check = [&](bool condition, const std::string& what) { if (!condition) { std::cout << "FAIL: " << what << std::endl; ok = false; } };

    // 2: every core is checked before any is applied
    {
        cpu_set_t before, after;
        sched_getaffinity(0, sizeof(before), &before);
        check(ThrownMessage([] { Tools::LowLatency::PinCurrentThreadToCoreRange({ -1 }); }) == "Invalid core index: -1 (Parameter 'cores')", "core -1 refused");
        const int32_t past = Tools::LowLatency::CoreCount;
        check(ThrownMessage([past] { Tools::LowLatency::PinCurrentThreadToCoreRange({ 0, past }); }) == "Invalid core index: " + std::to_string(past) + " (Parameter 'cores')", "core past CoreCount refused");
        sched_getaffinity(0, sizeof(after), &after);
        check(CPU_EQUAL(&before, &after), "a refused core list changes no affinity");
        check(ThrownMessage([] { Tools::LowLatency::PinCurrentThreadToCoreRange({}); }) == "Cores array cannot be null or empty. (Parameter 'cores')", "empty core list refused");
    }

    // P91: the pins return false on a refusal and the thread runs on; out-of-range cores still throw
    {
        check(ThrownMessage([] { Tools::LowLatency::PinCurrentThreadToCore(-1); }) == "Specified argument was out of the range of valid values. (Parameter 'core')", "PinCurrentThreadToCore(-1) refused");
        cpu_set_t allowed;
        sched_getaffinity(0, sizeof(allowed), &allowed);
        // Why no refusal case: an inherited affinity can be widened by any thread, so only a cgroup cpuset makes the OS refuse,
        // and this box sets none
        bool isAllowedPinned = false;
        int32_t allowedCore = -1;
        for (int32_t core = 0; core < Tools::LowLatency::CoreCount && core < 64; core++)
            if (CPU_ISSET(core, &allowed)) { allowedCore = core; break; }
        std::thread([&isAllowedPinned, allowedCore] { isAllowedPinned = Tools::LowLatency::PinCurrentThreadToCoreRange({ allowedCore }); }).join();
        check(isAllowedPinned, "an allowed core is pinned: PinCurrentThreadToCoreRange returns true");
    }

    // P90: a non-ASCII name is refused, an ASCII one sanitised as before
    {
        check(Tools::Sanitize("CME Production/1") == "CME_Production_1", "ASCII name sanitised");
        check(ThrownMessage([] { Tools::Sanitize("Caf\xC3\xA9"); }) == "Tools.Sanitize: 'Caf\xC3\xA9' holds non-ASCII '\xC3\xA9', must be ASCII; rename the server, client or strategy (Parameter 'input')", "non-ASCII name refused with C#'s text");
    }

    // 3: AtomicSet / AtomicClear from several threads
    {
        Tools::Bitset64 bits;
        std::vector<std::thread> threads;
        for (int32_t t = 0; t < 4; t++)
            threads.emplace_back([&bits, t] { for (int32_t i = t; i < 64; i += 4) bits.AtomicSet(i); });
        for (std::thread& thread : threads)
            thread.join();
        check(bits.Raw() == ~0ULL, "AtomicSet from four threads sets every bit");
        threads.clear();
        for (int32_t t = 0; t < 4; t++)
            threads.emplace_back([&bits, t] { for (int32_t i = t; i < 64; i += 8) bits.AtomicClear(i); });
        for (std::thread& thread : threads)
            thread.join();
        check(bits.Raw() == 0xF0F0F0F0F0F0F0F0ULL, "AtomicClear from four threads clears its bits only");
    }

    // 4: a negative int8 state stays in the low byte
    {
        Tools::AtomicEnum<SignedState> state(SignedState::Negative);
        check(state.State() == SignedState::Negative && state.Epoch() == 0 && state.Load().Word == 0xFF, "AtomicEnum packs -1 as 0xFF");
        state.Store(SignedState::Negative);
        check(state.State() == SignedState::Negative && state.Epoch() == 1, "AtomicEnum Store keeps a negative state");
    }

    // 8: C#'s token kinds, and a comma with no value before it is an error
    check(ThrownMessage([] { Tools::Json::Deserialize<CaseRow>("{\"Price\":true}"); }).find("Unexpected token True when parsing double.") != std::string::npos, "double from true");
    check(ThrownMessage([] { Tools::Json::Deserialize<CaseRow>("{\"Price\":[]}"); }).find("Unexpected token StartArray when parsing double.") != std::string::npos, "double from []");
    check(ThrownMessage([] { Tools::Json::Deserialize<CaseRow>("{\"Price\":{}}"); }).find("Unexpected token StartObject when parsing double.") != std::string::npos, "double from {}");
    check(Throws([] { Tools::Json::Deserialize<std::vector<int>>("[,]"); }), "[,] throws");
    check(Throws([] { Tools::Json::Deserialize<CaseRow>("{,}"); }), "{,} throws");
    check(Throws([] { Tools::Json::Deserialize<std::vector<int>>("[1,,]"); }), "[1,,] throws");
    check(Tools::Json::Deserialize<std::vector<int>>("[1 , /* c */ ]") == std::vector<int>{ 1 }, "a trailing comma after a value is dropped");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":1.5,}").Price == 1.5, "a trailing comma in an object is dropped");
    // C (checked against .NET 10): a JSON number past double's range reads as an infinity, as Utf8JsonReader.GetDouble gives it; no throw
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":1e400}").Price == std::numeric_limits<double>::infinity(), "1e400 reads as Infinity, as C#");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":-1e400}").Price == -std::numeric_limits<double>::infinity(), "-1e400 reads as -Infinity, as C#");
    check(Tools::Json::Deserialize<CaseRow>("{\"Price\":1e-400}").Price == 0.0, "1e-400 reads as 0, as C#");

    // C: a getter that throws makes Serialize throw, as C#'s
    check(ThrownMessage([] { Tools::Json::Serialize(ThrowingGetterRow{}); }) == "Serialization failed: bad getter", "Serialize throws a getter's exception");
    check(ThrownMessage([] { Tools::Json::SerializeToLine(ThrowingGetterRow{}); }) == "Serialization failed: bad getter", "SerializeToLine throws a getter's exception");
    check(Tools::Json::SerializeToLine(ThrowingGetterRow{ .Id = 1, .IsBad = false }) == "{\"Id\":1,\"Value\":2}", "a getter that does not throw is written");

    // 9: CME's hours: Sunday 17:00 to Friday 16:00 Chicago, closed 16:00-17:00 each day
    check(Tools::Session::CME().Contains(Tools::Timestamp(2026, 12, 15, 15, 0, 0)), "CME open on Tuesday 2026-12-15 15:00 UTC");
    check(!Tools::Session::CME().Contains(Tools::Timestamp(2026, 12, 19, 15, 0, 0)), "CME closed on Saturday 2026-12-19 15:00 UTC");
    check(!Tools::Session::CME().Contains(Tools::Timestamp(2026, 12, 15, 22, 30, 0)), "CME closed on Tuesday 16:30 Chicago");

    // 11: a string too long throws C#'s text and leaves the content
    {
        Tools::String4 s("abc");
        check(ThrownMessage([&s] { s.Set(std::string("abcde")); }) == "FixedString<4>.Set can not fit abcde", "Set(std::string) text");
        check(ThrownMessage([&s] { s.Set("vwxyz"); }) == "FixedString<4>.Set can not fit vwxyz", "Set(const char*) text");
        check(s.ToString() == "abc", "a failed Set leaves the content");
        s.Set(static_cast<const char*>(nullptr));
        check(s.ToString().empty(), "Set(nullptr) clears");
        s.Set("wxyz");
        check(s.ToString() == "wxyz", "Set of exactly N characters");
    }

    // 13: 4000 UTF-16 code units a message, never inside a UTF-8 sequence
    {
        const std::string euro = "\xE2\x82\xAC";   // U+20AC: 3 bytes, 1 code unit
        const std::string grin = "\xF0\x9F\x98\x80";   // U+1F600: 4 bytes, 2 code units
        std::string euros;
        for (int32_t i = 0; i < 4001; i++)
            euros += euro;
        check(Tools::Telegram::Utf16Length(euros) == 4001 && Tools::Telegram::Utf16Length(grin) == 2, "Utf16Length");
        std::vector<std::string> pieces = Tools::Telegram::Split(euros);
        check(pieces.size() == 2 && pieces[0].size() == 4000 * 3 && pieces[1] == euro, "4001 euros split as 4000 + 1");
        std::string straddle = std::string(3999, 'a') + grin + "b";
        pieces = Tools::Telegram::Split(straddle);
        check(pieces.size() == 2 && pieces[0] == std::string(3999, 'a') && pieces[1] == grin + "b", "a surrogate pair at the limit opens the next piece");
        check(Tools::Telegram::Split(std::string(4000, 'x')).size() == 1 && Tools::Telegram::Split(std::string(8001, 'x')).size() == 3, "ASCII pieces");
        check(Tools::Telegram::ToText(true) == "True" && Tools::Telegram::ToText(false) == "False", "bool as C#");
        check(Tools::Telegram::ToText(42) == "42" && Tools::Telegram::ToText(int64_t(-7)) == "-7" && Tools::Telegram::ToText('x') == "x", "integers as C#");
        check(Tools::Telegram::ToText(SignedState::Negative) == "Negative", "an enum prints its name, as C#");
        check(Tools::Telegram::ToText(ThrowingGetterRow{}) == "ThrowingGetterRow", "a global type without ToString prints its name, as C#'s Type.ToString()");
        check(Tools::Telegram::ToText(std::pair<int, int>{ 1, 2 }) == "std.pair`2", "a namespaced template prints namespace.Name`arity");
        // Expected: C# (.NET 10, en-US) double.ToString() and float.ToString() of the same values
        const std::vector<std::pair<double, std::string>> doubles = {
            { 1.5, "1.5" }, { 0.1, "0.1" }, { 1e14, "100000000000000" }, { 1e16, "10000000000000000" }, { 1e17, "1E+17" },
            { 123456789012345680.0, "1.2345678901234568E+17" }, { 1234567890123456.7, "1234567890123456.8" }, { 0.0001, "0.0001" },
            { 0.00001, "1E-05" }, { 1.25e-5, "1.25E-05" }, { -1.5e-7, "-1.5E-07" }, { -0.0, "-0" }, { 3.0, "3" }, { 1.0 / 3, "0.3333333333333333" },
            { 2.5e-300, "2.5E-300" }, { 5e-324, "5E-324" }, { std::numeric_limits<double>::max(), "1.7976931348623157E+308" },
            { std::nan(""), "NaN" }, { std::numeric_limits<double>::infinity(), "\xE2\x88\x9E" }, { -std::numeric_limits<double>::infinity(), "-\xE2\x88\x9E" } };
        for (const auto& [value, expected] : doubles)
            check(Tools::Telegram::ToText(value) == expected, "double " + expected + " gave " + Tools::Telegram::ToText(value));
        const std::vector<std::pair<float, std::string>> floats = {
            { 1.5f, "1.5" }, { 1e7f, "10000000" }, { 123456789.0f, "123456790" }, { 1e9f, "1E+09" }, { 0.1f, "0.1" }, { 1e-5f, "1E-05" },
            { 0.00012f, "0.00012" }, { std::numeric_limits<float>::max(), "3.4028235E+38" } };
        for (const auto& [value, expected] : floats)
            check(Tools::Telegram::ToText(value) == expected, "float " + expected + " gave " + Tools::Telegram::ToText(value));
    }

    // 14: NextPowerOfTwo as C#; ReadAllText drops a BOM
    {
        const std::vector<std::pair<int32_t, int32_t>> powers = { { std::numeric_limits<int32_t>::min(), 1 }, { -5, 1 }, { 0, 1 }, { 1, 1 }, { 2, 2 }, { 3, 4 }, { 5, 8 },
            { 1024, 1024 }, { 1025, 2048 }, { 0x40000000, 0x40000000 }, { 0x40000001, 0x40000000 }, { std::numeric_limits<int32_t>::max(), 0x40000000 } };
        for (const auto& [value, expected] : powers)
            check(Tools::NextPowerOfTwo(value) == expected, "NextPowerOfTwo(" + std::to_string(value) + ") gave " + std::to_string(Tools::NextPowerOfTwo(value)));

        std::filesystem::path directory = std::filesystem::temp_directory_path() / ("ToolsTests.Alignment." + std::to_string(::getpid()));
        std::filesystem::create_directories(directory);
        auto write = [&](const std::string& name, const std::string& content)
        {
            std::ofstream(directory / name, std::ios::binary) << content;
            return directory / name;
        };
        check(Tools::ReadAllText(write("bom", "\xEF\xBB\xBF{}")) == "{}", "ReadAllText drops a BOM");
        check(Tools::ReadAllText(write("plain", "{}")) == "{}", "ReadAllText without a BOM");
        check(Tools::ReadAllText(write("inner", "a\xEF\xBB\xBF")) == "a\xEF\xBB\xBF", "ReadAllText keeps a BOM that is not first");

        // A: ReadLastLine: null for a missing file or a folder; an existing file it cannot open throws
        check(!Tools::ReadLastLine(directory.string()).has_value(), "ReadLastLine of a folder");
        std::filesystem::path locked = write("locked", "a\n");
        std::filesystem::permissions(locked, std::filesystem::perms::none);
        check(ThrownMessage([&locked] { Tools::ReadLastLine(locked.string()); }) == "Access to the path '" + locked.string() + "' is denied.", "ReadLastLine of an unreadable file throws");
        std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
        std::filesystem::remove_all(directory);
    }

    // D: Duration.FromString as C#'s (expected: C# Duration.FromString of the same text, .NET 10)
    {
        const std::vector<std::pair<std::string, int64_t>> valid = {
            { "0.00:00:00", 0 }, { "1.02:03:04", 93784000000000 }, { "1.02:03:04.5", 93784500000000 }, { "1.02:03:04.123_456_789", 93784123456789 },
            { "-1.02:03:04.000_000_001", -93784000000001 }, { "1.23:59:59", 172799000000000 }, { "01.00:00:01", 86401000000000 },
            { " 1.00:00:01 ", 86401000000000 }, { "\xC2\xA0" "1.00:00:01", 86401000000000 }, { "1.00:00:01.", 86401000000000 },
            { "1.00:00:01.1234567891", 86401123456789 }, { "1_0.00:00:01", 864001000000000 }, { "00000001.00:00:00", 86400000000000 },
            { "10675199.02:48:05", -477580800 }, { "10675199.02:48:05.999999999", 522419199 }, { "1.00:00:01.99999999999", 86401999999999 } };
        for (const auto& [text, nanoseconds] : valid)
        {
            std::string got;
            try { got = std::to_string(Tools::Duration::FromString(text).TotalNanoseconds); } catch (const std::exception& e) { got = e.what(); }
            check(got == std::to_string(nanoseconds), "Duration.FromString(" + text + ") gave " + got);
        }
        const std::vector<std::string> mismatched = { "0.1:2:3", "1x.00:00:01", "1.00:00:01x", "00:00:01", "1.24:00:00", "1.00:60:00", "1.00:00:60",
            "12345678.00:00:00", "123456789.00:00:00", "10675200.00:00:00", "+1.00:00:00", "1. 00:00:01", "--1.00:00:01", "-", "1.0:00:01",
            "1.000:00:01", "1.00:00:1", "1.00:00", "5.3", "1.00:00:01:02", "000000001.00:00:00", "10675199.02:48:06", "\xEF\xBC\x91.00:00:00" };
        for (const std::string& text : mismatched)
            check(ThrownMessage([&text] { Tools::Duration::FromString(text); }) == "Duration '" + text + "' does not match format '-d.hh:mm:ss.fff_fff_fff'", "Duration.FromString(" + text + ") refused");
        for (const std::string text : { "1.00:00:01.12a", "1.00:00:01.-1", "1.00:00:01.+5" })
            check(ThrownMessage([&text] { Tools::Duration::FromString(text); }) == "Invalid fractional nanoseconds", "Duration.FromString(" + text + ") fraction refused");
        check(ThrownMessage([] { Tools::Duration::FromString(""); }) == "Invalid duration string", "Duration.FromString empty");
        Tools::Duration duration = Tools::Duration::FromSeconds(int64_t(93784)) + Tools::Duration::FromNanoseconds(123456789);
        check(Tools::Duration::FromString(duration.ToString()) == duration, "Duration round trip");
    }

    // A20 (C# audit 2026-12-16, Tools items): the members and texts C++ lacked
    {
        Tools::AtomicEnum<SignedState> defaulted;
        check(defaulted.Load().Word == 0 && defaulted.State() == SignedState::Zero, "a default AtomicEnum holds word 0, as C#'s default struct");

        check(Tools::IsProcessAlive(static_cast<int32_t>(::getpid())) && !Tools::IsProcessAlive(0), "a process is alive to itself; 0 is no process");

        std::atomic<uint64_t> sequence{ 5 };
        check(Tools::SeqLockReader::CurrentEven(sequence) == 4 && Tools::SeqLockReader::CurrentEven(&sequence) == 4, "SeqLockReader.CurrentEven masks the low bit");
        check(Tools::SeqLockReader::Validate(uint64_t(4), uint64_t(4)) && !Tools::SeqLockReader::Validate(uint64_t(4), uint64_t(6)) && !Tools::SeqLockReader::Validate(uint64_t(5), uint64_t(5)), "SeqLockReader.Validate(s0, s1)");
        Tools::MultiSeqLockWriter writer;
        writer.BeginWrite();
        check(writer.SeqRef().load() == 1, "MultiSeqLockWriter.BeginWrite claims even -> odd");
        writer.EndWrite();
        check(writer.SeqRef().load() == 2 && sizeof(Tools::MultiSeqLockWriter) == 8, "MultiSeqLockWriter.EndWrite publishes; a plain 8-byte field, as C#");

        check(ThrownMessage([] { Tools::HashMap<int32_t, int32_t> map(0); }) == "Specified argument was out of the range of valid values. (Parameter 'initialCapacity')", "HashMap initialCapacity 0 text");
        check(ThrownMessage([] { Tools::HashMap<int32_t, int32_t> map(4); (void)map[7]; }) == "The given key was not present in the dictionary.", "HashMap missing key text");

        check(Tools::String8("ABC").GetHashCode() == 1552166763 && Tools::String8("ABC").GetHashCode() == Tools::String16("ABC").GetHashCode(), "StringN.GetHashCode is C#'s FNV-1a up to the first zero");

        Tools::Timestamp origin(2026, 12, 16);
        check(origin.AddSeconds(0.5) - origin == Tools::Duration::FromMilliseconds(int64_t(500)) && origin.AddSeconds(2) - origin == Tools::Duration::FromSeconds(int64_t(2)), "Timestamp.AddSeconds(double) adds the fraction; an int still adds whole seconds");
        check(origin.AddDays(-0.25) - origin == -Tools::Duration::FromHours(int64_t(6)) && origin.AddMilliseconds(1.5) - origin == Tools::Duration::FromMicroseconds(int64_t(1500)), "Timestamp.AddDays/AddMilliseconds(double)");
        check(ThrownMessage([] { Tools::Timestamp::FromString("garbage"); }) == "Timestamp 'garbage' does not match format '%Y-%m-%d %H:%M:%S'", "Timestamp mismatch text as C#'s");
        check(ThrownMessage([] { Tools::Json::Deserialize<Tools::Timestamp>("\" \""); }).find("Timestamp string is null or empty.") != std::string::npos, "Timestamp JSON white space text");
        check(ThrownMessage([] { Tools::Json::Deserialize<Tools::Duration>("\"\""); }).find("Duration string is null or empty.") != std::string::npos, "Duration JSON empty text");

        check(Tools::Telegram::ToText(SignedState::Negative) == "Negative", "Telegram.ToText of an enum is its name, as C#");

        check(Tools::LowLatency::GetCurrentThreadName().empty(), "the main thread has no name (C#'s null)");
        std::string backgroundName;
        std::thread background = Tools::LowLatency::StartBackgroundThread("A20 thread name longer than fifteen", [&backgroundName] { backgroundName = Tools::LowLatency::GetCurrentThreadName(); });
        background.join();
        check(backgroundName == "A20 thread name longer than fifteen", "StartBackgroundThread keeps the full name, as C#'s Thread.Name");

        Tools::Latency::OnFlush = nullptr;
        { Tools::Latency probe(Tools::CallId::ClientReadExecution); }
        check(static_cast<int32_t>(Tools::CallId::SeqLockEndWrite) == 607 && static_cast<int32_t>(Tools::CallId::MaxCallId) == 1024, "CallId values as C#");
    }

    // A20, Application: SIGQUIT is C#'s Ctrl+Break (CancelKeyPress), SIGTERM prints C#'s line, and a SIGINT inherited ignored stays
    // ignored, as .NET leaves it. Each case runs this binary again in its signal mode.
    {
        char exePath[4096] = {};
        const ssize_t exeLength = readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
        auto run = [&](std::vector<std::string> arguments, int signal, int32_t settleMilliseconds, std::string& output) -> int
        {
            int fds[2];
            if (exeLength <= 0 || pipe(fds) != 0)
                return -1;
            posix_spawn_file_actions_t actions;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
            posix_spawn_file_actions_addclose(&actions, fds[0]);
            std::vector<char*> argv;
            for (std::string& argument : arguments)
                argv.push_back(argument.data());
            argv.push_back(nullptr);
            pid_t child = -1;
            const int spawned = posix_spawn(&child, argv[0], &actions, nullptr, argv.data(), environ);
            posix_spawn_file_actions_destroy(&actions);
            close(fds[1]);
            if (spawned != 0)
            {
                close(fds[0]);
                return -1;
            }
            auto readSome = [&]() { char buffer[4096]; ssize_t n = read(fds[0], buffer, sizeof(buffer)); if (n > 0) output.append(buffer, static_cast<size_t>(n)); return n > 0; };
            while (output.find("ready") == std::string::npos && readSome())
                continue;
            kill(child, signal);
            if (settleMilliseconds > 0)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(settleMilliseconds));
                kill(child, SIGTERM);   // still alive: end it
            }
            while (readSome())
                continue;
            close(fds[0]);
            int status = 0;
            waitpid(child, &status, 0);
            return status;
        };
        const std::string self(exePath, exeLength > 0 ? static_cast<size_t>(exeLength) : 0);

        std::string output;
        int status = run({ self, "--signal-mode" }, SIGQUIT, 0, output);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGQUIT, "SIGQUIT ends the process by SIGQUIT after the chain, as .NET (131)");
        check(output.find("Terminal Signal (Ctrl+C) Captured. Shutting down...") != std::string::npos && output.find("signal-mode exit action ran") != std::string::npos, "SIGQUIT prints C#'s Ctrl+C line and runs the exit chain: " + output);

        output.clear();
        status = run({ self, "--signal-mode" }, SIGTERM, 0, output);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "SIGTERM ends the process by SIGTERM (143)");
        check(output.find("Terminate Signal (SIGTERM) Captured. Shutting down...") != std::string::npos && output.find("signal-mode exit action ran") != std::string::npos, "SIGTERM prints C#'s line and runs the exit chain: " + output);

        // CmeServer's main: wait for IsExiting, call OnExit, return 0. Its return must never race the signal thread's re-raise (ILink3
        // saw status 1 and 130 on two Ctrl+C stops): a post-signal OnExit caller parks, and the process always dies by the signal.
        bool isAlwaysSignalled = true;
        for (int32_t run_ = 0; run_ < 10; run_++)
        {
            output.clear();
            status = run({ self, "--signal-wait-mode" }, SIGINT, 0, output);
            if (!(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT) || output.find("main returned") != std::string::npos)
            {
                isAlwaysSignalled = false;
                std::cout << "run " << run_ << " status " << status << ": " << output << std::endl;
            }
        }
        check(isAlwaysSignalled, "a main that waits on OnExit after Ctrl+C never returns: the process dies by SIGINT (130), ten of ten");

        output.clear();
        status = run({ "/usr/bin/env", "--ignore-signal=INT", self, "--signal-mode" }, SIGINT, 300, output);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM && output.find("Terminal Signal") == std::string::npos, "a SIGINT inherited ignored stays ignored, as .NET: " + output);
    }

    // 1: the name check; equal priorities run in registration order; a cancelled action is released and skipped
    {
        check(ThrownMessage([] { Tools::Application::AddExitAction(" \t", [] {}); }) == "Name cannot be null or whitespace. (Parameter 'name')", "white space name refused");
        check(Throws([] { Tools::Application::AddExitAction("\xC2\xA0", [] {}); }), "a no-break space name refused (IsNullOrWhiteSpace)");
        std::vector<std::string> ran;
        std::shared_ptr<int> captured = std::make_shared<int>(0);
        for (const char* name : { "a", "b", "c", "d", "e" })
            Tools::Application::AddExitAction(name, 5, [&ran, name] { ran.push_back(name); });
        Tools::Application::AddExitAction("first", 6, [&ran] { ran.push_back("first"); });
        std::shared_ptr<Tools::Application::ExitAction> cancelled = Tools::Application::AddExitAction("cancelled", 5, [&ran, captured] { ran.push_back("cancelled"); });
        Tools::Application::AddExitAction("last", -1, [&ran] { ran.push_back("last"); });
        cancelled->Cancel();
        check(cancelled->IsCancelled() && captured.use_count() == 1, "Cancel releases the action");
        check(!Tools::Application::IsExiting(), "not exiting before OnExit");
        Tools::Application::OnExit();
        check(Tools::Application::IsExiting(), "exiting after OnExit");
        check(ran == std::vector<std::string>{ "first", "a", "b", "c", "d", "e", "last" }, "exit actions by priority, then registration order");
        Tools::Application::OnExit();
        check(ran.size() == 7, "a second OnExit runs nothing");
    }

    return ok;
}

int main(int argc, char** argv)
{
    // The A20 signal tests run this binary again in this mode: one exit action, then wait for the signal.
    if (argc > 1 && std::string(argv[1]) == "--signal-mode")
    {
        rlimit noCore{ 0, 0 };
        setrlimit(RLIMIT_CORE, &noCore);
        Tools::Application::AddExitAction("signal-mode", [] { std::cout << "signal-mode exit action ran" << std::endl; });
        std::cout << "ready" << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }

    // CmeServer's shape: the main loop waits for IsExiting, then OnExit, then returns 0.
    if (argc > 1 && std::string(argv[1]) == "--signal-wait-mode")
    {
        Tools::Application::AddExitAction("signal-wait-mode", [] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); });
        std::cout << "ready" << std::endl;
        while (!Tools::Application::IsExiting())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Tools::Application::OnExit();
        std::cout << "main returned" << std::endl;
        return 0;
    }

    auto now = Tools::Timestamp::UtcNow();
    std::cout << "Time is: " << now.ToString() << std::endl;

    // Bitset64 is a bare JSON number, as in C#.
    if (Tools::Json::SerializeToLine(Tools::Bitset64(7)) != "7" || Tools::Json::Deserialize<Tools::Bitset64>("7").Raw() != 7)
    {
        std::cout << "FAIL: Bitset64 JSON" << std::endl;
        return 1;
    }

    // With / IsEmptyOrContains / IsEmptyOrOverlaps: an empty set is a filter's "any" (C# 182209f).
    {
        Tools::Bitset64 empty;
        Tools::Bitset64 set = Tools::Bitset64().With(3).With(63);
        if (set.Raw() != ((1ULL << 3) | (1ULL << 63)) || empty.Raw() != 0
            || !empty.IsEmptyOrContains(5) || !set.IsEmptyOrContains(63) || set.IsEmptyOrContains(4)
            || !empty.IsEmptyOrOverlaps(Tools::Bitset64(1)) || !set.IsEmptyOrOverlaps(Tools::Bitset64(8)) || set.IsEmptyOrOverlaps(Tools::Bitset64(1)))
        {
            std::cout << "FAIL: Bitset64 With / IsEmptyOr*" << std::endl;
            return 1;
        }
    }

    // P94: Bitset<T> at the narrow widths, as C#'s Bitset<uint/ushort/byte>: the index masks to the width (T.One << index), the
    // highest bit and every all-bits test stay in T, pdep zero-extends, rotation wraps at the width, JSON is a bare number.
    {
        Tools::Bitset16 bits16;
        bits16.Set(16);
        bits16.Set(-1);
        Tools::Bitset8 bits8;
        bits8.SetAll();
        Tools::Bitset32 bits32 = Tools::Bitset32().With(0).With(5).With(31);
        int32_t popped = 0;
        Tools::Bitset16 rotated = Tools::Bitset16(1).RotateRight(1);
        Tools::Bitset8 atomic8;
        std::vector<std::thread> threads;
        for (int32_t t = 0; t < 4; t++)
            threads.emplace_back([&atomic8, t] { atomic8.AtomicSet(t); atomic8.AtomicSet(t + 4); });
        for (std::thread& thread : threads)
            thread.join();
        atomic8.AtomicClear(2);
        if (bits16.Raw() != 0x8001 || bits16.Length() != 16 || bits16.HighestSet() != 15 || bits16.LowestClear() != 1 || bits16.HighestClear() != 14
            || !bits8.IsFull() || bits8.Count() != 8 || bits8.HighestClear() != -1 || (~bits8).Raw() != 0 || !(~bits8).IsEmpty()
            || bits32.GetNthSetBit(1) != 5 || bits32.GetNthSetBit(2) != 31 || Tools::Bitset8(0b1010'0000).GetNthSetBit(1) != 7
            || !bits32.TryPopHighest(popped) || popped != 31 || bits32.ToString() != "[ 0, 5 ]"
            || rotated.Raw() != 0x8000 || Tools::Bitset16::MaskBetween(14, 1) != 0xC003 || Tools::Bitset8::MaskBetween(2, 5) != 0x3C
            || Tools::Bitset8(0x0F).ToBitString() != "| 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 |"
            || atomic8.Raw() != 0xFB || atomic8.AtomicLoad() != 0xFB
            || Tools::Json::SerializeToLine(Tools::Bitset8(200)) != "200" || Tools::Json::Deserialize<Tools::Bitset16>("40000").Raw() != 40000
            || Tools::GetTypeName<Tools::Bitset64>() != "Bitset`1")
        {
            std::cout << "FAIL: Bitset<T> narrow widths" << std::endl;
            return 1;
        }
    }

    // P96: IdSet, a Bitset64 for more than 64 ids: walked in order, against a std::set over random sets, clears and walks
    {
        bool isRight = true;
        Tools::IdSet idSet(Tools::IdSet::s_maximumCapacity);
        std::set<int32_t> expected;
        auto matches = [&idSet, &expected]
        {
            std::vector<int32_t> walked;
            for (int32_t id : idSet)
                walked.push_back(id);
            return walked == std::vector<int32_t>(expected.begin(), expected.end()) && idSet.IsEmpty() == expected.empty();
        };
        isRight &= idSet.IsEmpty() && matches() && idSet.IsEmptyOrContains(5);
        std::mt19937 random(1);
        for (int32_t step = 0; step < 20000; step++)
        {
            int32_t id = static_cast<int32_t>(random() % static_cast<uint32_t>(step % 3 == 0 ? Tools::IdSet::s_maximumCapacity : 300));
            if (random() % 2 == 0)
            {
                idSet.Set(id);
                expected.insert(id);
            }
            else
            {
                idSet.Clear(id);
                expected.erase(id);
            }
            isRight &= idSet[id] == expected.contains(id);
            if (step % 500 == 0)
                isRight &= matches();
        }
        for (int32_t id : { 0, 63, 64, 4095, 4096, 262143 })
        {
            idSet.Set(id);
            expected.insert(id);
        }
        isRight &= matches() && idSet[262143] && !idSet[262144] && !idSet[-1] && idSet.IsEmptyOrContains(64) && !idSet.IsEmptyOrContains(-1);
        for (int32_t id : idSet)   // the id just returned may be cleared during the walk
            idSet.Clear(id);
        isRight &= idSet.IsEmpty();
        idSet.Set(4097);
        idSet.ClearAll();
        expected.clear();
        isRight &= matches();

        int32_t thrownCount = 0;
        for (int32_t capacity : { 0, -1, Tools::IdSet::s_maximumCapacity + 1 })
            try { Tools::IdSet{ capacity }; } catch (const std::out_of_range&) { thrownCount++; }
        for (int32_t id : { 64, -1 })
            try { Tools::IdSet(64).Set(id); } catch (const std::out_of_range&) { thrownCount++; }
        if (!isRight || thrownCount != 5)
        {
            std::cout << "FAIL: IdSet" << std::endl;
            return 1;
        }
    }

    // Short formats after the caller's format fails; whitespace trimmed.
    Tools::Timestamp full = Tools::Timestamp::FromString("2026-10-04 09:30:00.123_456_789");
    Tools::Timestamp minute = Tools::Timestamp::FromString(" 2026-10-04 09:30 ");
    Tools::Timestamp date = Tools::Timestamp::FromString("2026-10-04");
    if (full.ToString() != "2026-10-04 09:30:00.123_456_789" || minute.ToString() != "2026-10-04 09:30:00.000_000_000" || date.ToString() != "2026-10-04 00:00:00.000_000_000")
    {
        std::cout << "FAIL: Timestamp FromString " << full.ToString() << " | " << minute.ToString() << " | " << date.ToString() << std::endl;
        return 1;
    }
    bool threw = false;
    try { Tools::Timestamp::FromString("2026-10-04 junk"); } catch (const std::exception&) { threw = true; }
    if (!threw)
    {
        std::cout << "FAIL: Timestamp FromString accepted trailing junk" << std::endl;
        return 1;
    }

    // Comments and trailing commas, as the C# reader accepts.
    std::vector<int> values = Tools::Json::Deserialize<std::vector<int>>("[1, /* c, */ 2, // x\n 3, ]");
    if (values != std::vector<int>{1, 2, 3} || Tools::Json::Deserialize<std::string>("\"a, ]\"") != "a, ]")
    {
        std::cout << "FAIL: Json comments / trailing commas" << std::endl;
        return 1;
    }

    threw = false;
    try { Tools::String4 s("abcde"); } catch (const std::exception&) { threw = true; }
    if (!threw)
    {
        std::cout << "FAIL: String4 accepted 5 chars" << std::endl;
        return 1;
    }

    if (!TestTelegram())
        return 1;

    if (!TestCSharpAlignment())
        return 1;

    if (!TestJoin())
        return 1;

    if (!TestTypeName())
        return 1;

    if (!TestClock())
        return 1;

    if (!TestToolsAlignment())
        return 1;

    std::cout << "ToolsTests passed." << std::endl;
    return 0;
}