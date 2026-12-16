#include <iostream>
#include <cassert>
#include "Timestamp.hpp"
#include "Bitset.hpp"
#include "Json.hpp"
#include "String.hpp"
#include "Clock.hpp"
#include "TelegramTests.hpp"
#include "DateTime.hpp"
#include "Tools.hpp"

#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>

#include <atomic>
#include <chrono>
#include <thread>
#include <utility>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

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
        if (Clock::UtcNow() != begin)
            return fail("SetBegin did not move UtcNow");

        auto add = [&](const std::string& name, Timestamp at)
        {
            Clock::AddReminder(Reminder(at, [&, name](Timestamp timestamp)
            {
                fired.push_back(name);
                if (Clock::UtcNow() != timestamp)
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
        if (Clock::IsRunning() || Clock::UtcNow() != begin + second * 10 || Clock::RemindersQueued() != 0)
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
        Timestamp now = Clock::UtcNow();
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
        if (Clock::UtcNow() != begin + second * 2 || Clock::RemindersQueued() != 1 || started != 1 || stopped != 1)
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

int main()
{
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

    std::cout << "ToolsTests passed." << std::endl;
    return 0;
}