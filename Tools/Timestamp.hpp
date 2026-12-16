#pragma once

#include <cstdint>
#include <cmath>
#include <string>
#include <ctime>
#include <sstream>
#include <chrono>
#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <string_view>

#include <cstdio>
#include <stdexcept>
#include <ctime>
#include <time.h>
#include <glaze/glaze.hpp>
#include "Json.hpp"

namespace Tools
{
    // =============================== Constants ===============================

    struct Nanoseconds
    {
        static constexpr int64_t PerTick = 100;
        static constexpr int64_t PerMicrosecond = 1'000;
        static constexpr int64_t PerMillisecond = 1'000'000;
        static constexpr int64_t PerSecond = 1'000'000'000;
        static constexpr int64_t PerMinute = 60 * PerSecond;
        static constexpr int64_t PerHour = 60 * PerMinute;
        static constexpr int64_t PerDay = 24 * PerHour;
    };

    // =============================== Duration (ns-precision) ===============================

    struct Duration
    {
    public:
        int64_t TotalNanoseconds;

        static const Duration Zero;

        // Constructors
        Duration() : TotalNanoseconds(0) { }

    private:
        // As C#'s private Duration(long): from outside, a count of nanoseconds becomes a Duration through FromNanoseconds.
        explicit Duration(int64_t nanoseconds) : TotalNanoseconds(nanoseconds) { }

    public:
        // Factories (Integer)
        [[nodiscard]] static Duration FromNanoseconds(int64_t ns) { return Duration(ns); }
        [[nodiscard]] static Duration FromMicroseconds(int64_t us) { return Duration(us * Nanoseconds::PerMicrosecond); }
        [[nodiscard]] static Duration FromMilliseconds(int64_t ms) { return Duration(ms * Nanoseconds::PerMillisecond); }
        [[nodiscard]] static Duration FromSeconds(int64_t s) { return Duration(s * Nanoseconds::PerSecond); }
        [[nodiscard]] static Duration FromMinutes(int64_t m) { return Duration(m * Nanoseconds::PerMinute); }
        [[nodiscard]] static Duration FromHours(int64_t h) { return Duration(h * Nanoseconds::PerHour); }
        [[nodiscard]] static Duration FromDays(int64_t d) { return Duration(d * Nanoseconds::PerDay); }

        // Factories (Floating Point)
        [[nodiscard]] static Duration FromMilliseconds(double ms) { return Duration(Tools::SaturatingCast<int64_t>(ms * Nanoseconds::PerMillisecond)); }   // C#'s (long) cast saturates
        [[nodiscard]] static Duration FromSeconds(double s) { return Duration(Tools::SaturatingCast<int64_t>(s * Nanoseconds::PerSecond)); }

        // Totals
        [[nodiscard]] double GetTotalMicroseconds() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerMicrosecond; }
        [[nodiscard]] double GetTotalMilliseconds() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerMillisecond; }
        [[nodiscard]] double GetTotalSeconds() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerSecond; }
        [[nodiscard]] double GetTotalMinutes() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerMinute; }
        [[nodiscard]] double GetTotalHours() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerHour; }
        [[nodiscard]] double GetTotalDays() const { return static_cast<double>(TotalNanoseconds) / Nanoseconds::PerDay; }

        // Component decomposition (Signed, because Duration can be negative)
        [[nodiscard]] int64_t Days() const { return TotalNanoseconds / Nanoseconds::PerDay; }
        [[nodiscard]] int32_t Hours() const
        {
            int64_t rem = TotalNanoseconds % Nanoseconds::PerDay;
            return static_cast<int32_t>(rem / Nanoseconds::PerHour);
        }
        [[nodiscard]] int32_t Minutes() const
        {
            int64_t rem = TotalNanoseconds % Nanoseconds::PerHour;
            return static_cast<int32_t>(rem / Nanoseconds::PerMinute);
        }
        [[nodiscard]] int32_t Seconds() const
        {
            int64_t rem = TotalNanoseconds % Nanoseconds::PerMinute;
            return static_cast<int32_t>(rem / Nanoseconds::PerSecond);
        }
        [[nodiscard]] int32_t Milliseconds() const
        {
            int64_t rem = TotalNanoseconds % Nanoseconds::PerSecond;
            return static_cast<int32_t>(rem / Nanoseconds::PerMillisecond);
        }
        [[nodiscard]] int32_t Microseconds() const
        {
            int64_t rem = TotalNanoseconds % Nanoseconds::PerMillisecond;
            return static_cast<int32_t>(rem / Nanoseconds::PerMicrosecond);
        }

        // Math
        [[nodiscard]] Duration Add(Duration other) const { return Duration(TotalNanoseconds + other.TotalNanoseconds); }
        [[nodiscard]] Duration Subtract(Duration other) const { return Duration(TotalNanoseconds - other.TotalNanoseconds); }
        [[nodiscard]] Duration Negate() const { return Duration(-TotalNanoseconds); }
        [[nodiscard]] Duration Abs() const { return Duration(TotalNanoseconds >= 0 ? TotalNanoseconds : -TotalNanoseconds); }

        // Scale
        [[nodiscard]] Duration Multiply(double factor) const { return Duration(Tools::SaturatingCast<int64_t>(static_cast<double>(TotalNanoseconds) * factor)); }
        [[nodiscard]] Duration Divide(double divisor) const { return Duration(Tools::SaturatingCast<int64_t>(static_cast<double>(TotalNanoseconds) / divisor)); }
        [[nodiscard]] double Divide(Duration other) const { return static_cast<double>(TotalNanoseconds) / static_cast<double>(other.TotalNanoseconds); }

        // Rounding
        [[nodiscard]] Duration RoundUp(int64_t quantumNanos) const
        {
            if (quantumNanos <= 0) return *this;
            int64_t r = TotalNanoseconds % quantumNanos;
            if (r == 0) return *this;
            if (r < 0) r += quantumNanos;
            return Duration(TotalNanoseconds + (quantumNanos - r));
        }

        // Operators
        friend bool operator==(Duration a, Duration b) { return a.TotalNanoseconds == b.TotalNanoseconds; }
        friend bool operator!=(Duration a, Duration b) { return a.TotalNanoseconds != b.TotalNanoseconds; }
        friend bool operator<(Duration a, Duration b) { return a.TotalNanoseconds < b.TotalNanoseconds; }
        friend bool operator<=(Duration a, Duration b) { return a.TotalNanoseconds <= b.TotalNanoseconds; }
        friend bool operator>(Duration a, Duration b) { return a.TotalNanoseconds > b.TotalNanoseconds; }
        friend bool operator>=(Duration a, Duration b) { return a.TotalNanoseconds >= b.TotalNanoseconds; }

        friend Duration operator+(Duration a, Duration b) { return Duration(a.TotalNanoseconds + b.TotalNanoseconds); }
        friend Duration operator-(Duration a, Duration b) { return Duration(a.TotalNanoseconds - b.TotalNanoseconds); }
        friend Duration operator-(Duration a) { return Duration(-a.TotalNanoseconds); }
        friend Duration operator*(Duration a, double f) { return a.Multiply(f); }
        friend Duration operator*(double f, Duration a) { return a.Multiply(f); }
        friend Duration operator/(Duration a, double d) { return a.Divide(d); }
        friend double operator/(Duration a, Duration b) { return a.Divide(b); }

        // Canonical form: "[-]d.HH:MM:SS.mmm_uuu_nnn"
        std::string ToString() const
        {
            using namespace std::chrono;
            nanoseconds total{TotalNanoseconds};
            bool negative = total.count() < 0;
            nanoseconds abs = negative ? -total : total;

            auto d = floor<days>(abs);
            hh_mm_ss hms{abs - d};
            int64_t sub = hms.subseconds().count();

            return std::format("{}{}.{:02}:{:02}:{:02}.{:03}_{:03}_{:03}",
                negative ? "-" : "",
                d.count(),
                hms.hours().count(),
                hms.minutes().count(),
                hms.seconds().count(),
                sub / 1'000'000,
                (sub / 1'000) % 1'000,
                sub % 1'000);
        }

        // C# Duration.FromString: "[-]d.hh:mm:ss[.fffffffff]", as C#'s TimeSpan.TryParseExact(@"d\.hh\:mm\:ss") reads it, then
        // the fraction. Underscores are dropped first (the canonical form groups the nanoseconds), and white space trimmed off
        // both ends. Days take 1 to 8 digits; hours, minutes and seconds exactly two, at most 23, 59 and 59; the whole input
        // must match, and the time may not pass TimeSpan.MaxValue. The fraction is the text after a '.' that follows the
        // last ':': its first 9 characters must be digits, read as nanoseconds; any more are ignored. As C#, ticks become
        // nanoseconds unchecked. Only C#'s default format is ported: any other throws std::invalid_argument.
        static Duration FromString(const std::string& input, const std::string& format = "-d.hh:mm:ss.fff_fff_fff")
        {
            if (format != "-d.hh:mm:ss.fff_fff_fff")
                throw std::invalid_argument("Duration.FromString: only the format '-d.hh:mm:ss.fff_fff_fff' is ported, not '" + format + "'");

            std::string cleaned = input;
            cleaned.erase(std::remove(cleaned.begin(), cleaned.end(), '_'), cleaned.end());
            std::string_view s = Tools::Text::Trim(cleaned);
            if (s.empty())
                throw std::runtime_error("Invalid duration string");

            const bool negative = s.front() == '-';
            if (negative)
                s.remove_prefix(1);

            // C#'s SplitOffFraction: the fraction follows the last '.', when that '.' comes after the last ':'
            std::string_view timePart = s;
            std::string_view fraction;
            const size_t lastColon = s.rfind(':');
            const size_t lastDot = s.rfind('.');
            if (lastDot != std::string_view::npos && (lastColon == std::string_view::npos || lastDot > lastColon))
            {
                fraction = s.substr(lastDot + 1);
                timePart = s.substr(0, lastDot);
            }

            const std::runtime_error mismatch("Duration '" + input + "' does not match format '" + format + "'");
            size_t at = 0;
            auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
            auto readTwoDigits = [&](int64_t maximum, int64_t& value)
            {
                if (at + 2 > timePart.size() || !isDigit(timePart[at]) || !isDigit(timePart[at + 1]))
                    return false;
                value = (timePart[at] - '0') * 10 + (timePart[at + 1] - '0');
                at += 2;
                return value <= maximum;
            };
            auto readSeparator = [&](char separator)
            {
                if (at >= timePart.size() || timePart[at] != separator)
                    return false;
                at++;
                return true;
            };

            int64_t days = 0;
            while (at < timePart.size() && isDigit(timePart[at]) && at < 8)
                days = days * 10 + (timePart[at++] - '0');
            int64_t hours = 0, minutes = 0, seconds = 0;
            if (at == 0 || !readSeparator('.') || !readTwoDigits(23, hours) || !readSeparator(':') || !readTwoDigits(59, minutes)
                || !readSeparator(':') || !readTwoDigits(59, seconds) || at != timePart.size())
                throw mismatch;

            constexpr int64_t ticksPerSecond = 10'000'000;
            const int64_t totalSeconds = ((days * 24 + hours) * 60 + minutes) * 60 + seconds;
            if (totalSeconds > std::numeric_limits<int64_t>::max() / ticksPerSecond)   // past TimeSpan.MaxValue
                throw mismatch;
            const int64_t ticks = totalSeconds * ticksPerSecond;

            uint64_t totalNanoseconds = static_cast<uint64_t>(ticks) * static_cast<uint64_t>(Nanoseconds::PerTick);   // C#'s unchecked long

            if (!fraction.empty())
            {
                if (fraction.size() > 9)
                    fraction = fraction.substr(0, 9);
                uint64_t nanoseconds = 0;
                for (char c : fraction)
                {
                    if (!isDigit(c))
                        throw std::runtime_error("Invalid fractional nanoseconds");
                    nanoseconds = nanoseconds * 10 + static_cast<uint64_t>(c - '0');
                }
                for (size_t i = fraction.size(); i < 9; i++)
                    nanoseconds *= 10;
                totalNanoseconds += nanoseconds;
            }

            return Duration(static_cast<int64_t>(negative ? 0 - totalNanoseconds : totalNanoseconds));
        }

        // C#'s DurationJsonConverter.Read: white space or nothing is refused before the parse.
        void Set(const std::string& input)
        {
            if (Tools::Text::IsWhiteSpace(input))
                throw std::runtime_error("Duration string is null or empty.");
            *this = FromString(input);
        }

        struct glaze
        {
            static constexpr auto value = Tools::JsonCustom<&Duration::Set, &Duration::ToString>;
        };
    };

    inline const Duration Duration::Zero = Duration(0);

    // =============================== Timestamp ===============================

    struct Timestamp
    {
    public:
        // Strictly number of nanoseconds since 1970-01-01 00:00:00 UTC. Must be >= 0.
        int64_t NanosSinceEpoch;

        static const Timestamp MaxValue;
        static const Timestamp MinValue;

    private:
        static int64_t PositiveMod(int64_t value, int64_t mod)
        {
            int64_t r = value % mod;
            return r < 0 ? r + mod : r;
        }

        static int64_t ToNanoseconds(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second, int32_t milliseconds, int32_t microseconds, int32_t nanoseconds)
        {
            if (year < 1970)
                throw std::runtime_error("Timestamp error: Date must be after 1970.");

            std::tm tm_val{};
            tm_val.tm_year = year - 1900;
            tm_val.tm_mon = month - 1;
            tm_val.tm_mday = day;
            tm_val.tm_hour = hour;
            tm_val.tm_min = minute;
            tm_val.tm_sec = second;

            time_t seconds = timegm(&tm_val);
            if (seconds < 0)
                throw std::runtime_error("Timestamp error: Invalid or pre-epoch date.");

            return static_cast<int64_t>(seconds) * Nanoseconds::PerSecond
                 + static_cast<int64_t>(milliseconds) * Nanoseconds::PerMillisecond
                 + static_cast<int64_t>(microseconds) * Nanoseconds::PerMicrosecond
                 + nanoseconds;
        }

    public:
        Timestamp() : NanosSinceEpoch(0) { }
        explicit Timestamp(int64_t nanosSinceEpoch) : NanosSinceEpoch(nanosSinceEpoch) 
        {
            if (nanosSinceEpoch < 0)
            {
                throw std::runtime_error("Timestamp error: Value cannot be before 1970 (negative).");
            }
        }

        // Date Parts Logic
        [[nodiscard]] Timestamp Date() const
        {
            int64_t r = PositiveMod(NanosSinceEpoch, Nanoseconds::PerDay);
            return Timestamp(NanosSinceEpoch - r);
        }

        // Constructor 1: Date Only
        Timestamp(int32_t year, int32_t month, int32_t day)
            : NanosSinceEpoch(ToNanoseconds(year, month, day, 0, 0, 0, 0, 0, 0))
        {
        }

        // Constructor 2: Date + Time
        Timestamp(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
            : NanosSinceEpoch(ToNanoseconds(year, month, day, hour, minute, second, 0, 0, 0))
        {
        }

        // Constructor 3: Full Precision
        Timestamp(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second, int32_t millisecond, int32_t microsecond, int32_t nanosecond)
            : NanosSinceEpoch(ToNanoseconds(year, month, day, hour, minute, second, millisecond, microsecond, nanosecond))
        {
        }

        // Arithmetic
        [[nodiscard]] Timestamp AddDuration(Duration duration) const { return Timestamp(NanosSinceEpoch + duration.TotalNanoseconds); }
        [[nodiscard]] Timestamp AddTicks(int64_t ticks) const { return Timestamp(NanosSinceEpoch + ticks * Nanoseconds::PerTick); }
        [[nodiscard]] Timestamp AddNanoseconds(int64_t ns) const { return Timestamp(NanosSinceEpoch + ns); }
        [[nodiscard]] Timestamp AddMicroseconds(int64_t us) const { return Timestamp(NanosSinceEpoch + us * Nanoseconds::PerMicrosecond); }
        [[nodiscard]] Timestamp AddMilliseconds(int64_t ms) const { return Timestamp(NanosSinceEpoch + ms * Nanoseconds::PerMillisecond); }
        [[nodiscard]] Timestamp AddSeconds(int64_t s) const { return Timestamp(NanosSinceEpoch + s * Nanoseconds::PerSecond); }
        [[nodiscard]] Timestamp AddMinutes(int64_t m) const { return Timestamp(NanosSinceEpoch + m * Nanoseconds::PerMinute); }
        [[nodiscard]] Timestamp AddHours(int64_t h) const { return Timestamp(NanosSinceEpoch + h * Nanoseconds::PerHour); }
        [[nodiscard]] Timestamp AddDays(int64_t d) const { return Timestamp(NanosSinceEpoch + d * Nanoseconds::PerDay); }

        // C#'s double overloads, (long)(x * unit): templates, so an integer still takes the overload above (C# prefers long to double)
        template <std::floating_point F> [[nodiscard]] Timestamp AddMilliseconds(F ms) const { return Timestamp(NanosSinceEpoch + SaturatingCast<int64_t>(static_cast<double>(ms) * Nanoseconds::PerMillisecond)); }
        template <std::floating_point F> [[nodiscard]] Timestamp AddSeconds(F s) const { return Timestamp(NanosSinceEpoch + SaturatingCast<int64_t>(static_cast<double>(s) * Nanoseconds::PerSecond)); }
        template <std::floating_point F> [[nodiscard]] Timestamp AddMinutes(F m) const { return Timestamp(NanosSinceEpoch + SaturatingCast<int64_t>(static_cast<double>(m) * Nanoseconds::PerMinute)); }
        template <std::floating_point F> [[nodiscard]] Timestamp AddHours(F h) const { return Timestamp(NanosSinceEpoch + SaturatingCast<int64_t>(static_cast<double>(h) * Nanoseconds::PerHour)); }
        template <std::floating_point F> [[nodiscard]] Timestamp AddDays(F d) const { return Timestamp(NanosSinceEpoch + SaturatingCast<int64_t>(static_cast<double>(d) * Nanoseconds::PerDay)); }

        // Rounding
        [[nodiscard]] Timestamp RoundUp(int64_t quantumNanos) const
        {
            if (quantumNanos <= 0) return *this;
            int64_t r = PositiveMod(NanosSinceEpoch, quantumNanos);
            return r == 0 ? *this : Timestamp(NanosSinceEpoch + (quantumNanos - r));
        }

        [[nodiscard]] Timestamp RoundUpMilliseconds(int32_t milliseconds) const { return RoundUp(milliseconds * Nanoseconds::PerMillisecond); }
        [[nodiscard]] Timestamp RoundUpSeconds(int32_t seconds) const { return RoundUp(seconds * Nanoseconds::PerSecond); }
        [[nodiscard]] Timestamp RoundUpMinutes(int32_t minutes) const { return RoundUp(minutes * Nanoseconds::PerMinute); }

        // Operators
        friend bool operator==(Timestamp a, Timestamp b) { return a.NanosSinceEpoch == b.NanosSinceEpoch; }
        friend bool operator!=(Timestamp a, Timestamp b) { return a.NanosSinceEpoch != b.NanosSinceEpoch; }
        friend bool operator<(Timestamp a, Timestamp b) { return a.NanosSinceEpoch < b.NanosSinceEpoch; }
        friend bool operator<=(Timestamp a, Timestamp b) { return a.NanosSinceEpoch <= b.NanosSinceEpoch; }
        friend bool operator>(Timestamp a, Timestamp b) { return a.NanosSinceEpoch > b.NanosSinceEpoch; }
        friend bool operator>=(Timestamp a, Timestamp b) { return a.NanosSinceEpoch >= b.NanosSinceEpoch; }

        friend Duration operator-(Timestamp a, Timestamp b) { return Duration::FromNanoseconds(a.NanosSinceEpoch - b.NanosSinceEpoch); }
        friend Timestamp operator+(Timestamp t, Duration d) { return Timestamp(t.NanosSinceEpoch + d.TotalNanoseconds); }
        friend Timestamp operator-(Timestamp t, Duration d) { return Timestamp(t.NanosSinceEpoch - d.TotalNanoseconds); }

        // Factories

        // PTP/GPS-aligned wall-clock time, read directly from CLOCK_REALTIME.
        //
        // With sfptpd (or ptp4l + phc2sys) running, the daemon steers the system
        // clock to the Solarflare PHC, which is itself disciplined to the roof GPS
        // grandmaster. CLOCK_REALTIME is UTC (leap-second offset already applied),
        // so it lines up with this 1970-UTC epoch. Do NOT use CLOCK_TAI here — the
        // PHC typically runs in TAI and would be off by the current leap offset (37s).
        //
        // Resolved via the vDSO (no syscall) on a TSC clocksource, so this is the
        // lean hot-path read.
        static Timestamp UtcNow()
        {
            struct timespec ts;
            ::clock_gettime(CLOCK_REALTIME, &ts);
            int64_t nanos = static_cast<int64_t>(ts.tv_sec) * Nanoseconds::PerSecond + ts.tv_nsec;
            if (nanos < 0) throw std::runtime_error("Timestamp error: System clock before 1970.");
            return Timestamp(nanos);
        }

        template <typename D>
        [[nodiscard]] static Timestamp FromChrono(std::chrono::sys_time<D> tp)
        {
            // floor (not duration_cast) so sub-ns-representable inputs truncate toward -inf
            int64_t ns = std::chrono::floor<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
            if (ns < 0)
                throw std::runtime_error("Timestamp error: Value cannot be before 1970 (negative).");
            return Timestamp(ns);
        }

        [[nodiscard]] std::chrono::sys_time<std::chrono::nanoseconds> ToChrono() const
        {
            return std::chrono::sys_time<std::chrono::nanoseconds>{
                std::chrono::nanoseconds{NanosSinceEpoch}};
        }


        [[nodiscard]] static Timestamp Min(Timestamp a, Timestamp b) { return a.NanosSinceEpoch <= b.NanosSinceEpoch ? a : b; }
        [[nodiscard]] static Timestamp Max(Timestamp a, Timestamp b) { return a.NanosSinceEpoch >= b.NanosSinceEpoch ? a : b; }

        // Formatting
        std::string ToString() const
        {
            using namespace std::chrono;
            sys_time<nanoseconds> tp{nanoseconds(NanosSinceEpoch)};
            auto dp = floor<days>(tp);
            year_month_day ymd{dp};
            hh_mm_ss hms{tp - dp};
            int64_t sub = hms.subseconds().count();

            return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03}_{:03}_{:03}",
                static_cast<int>(ymd.year()),
                static_cast<unsigned>(ymd.month()),
                static_cast<unsigned>(ymd.day()),
                hms.hours().count(),
                hms.minutes().count(),
                hms.seconds().count(),
                sub / 1'000'000,
                (sub / 1'000) % 1'000,
                sub % 1'000);
        }

        std::string ToDateString() const
        {
            using namespace std::chrono;
            year_month_day ymd{floor<days>(sys_time<nanoseconds>{nanoseconds(NanosSinceEpoch)})};
            return std::format("{:04}-{:02}-{:02}",
                static_cast<int>(ymd.year()),
                static_cast<unsigned>(ymd.month()),
                static_cast<unsigned>(ymd.day()));
        }

        static bool TryParse(const std::string& input, const std::string& format, std::chrono::sys_time<std::chrono::nanoseconds>& tp, bool exact)
        {
            std::istringstream iss(input);
            iss >> std::chrono::parse(format, tp);
            return !iss.fail() && (!exact || iss.peek() == std::char_traits<char>::eof());
        }

        // The format is a std::chrono::parse format ("%Y-%m-%d %H:%M:%S"), not C#'s .NET custom format ("yyyy-MM-dd HH:mm:ss"),
        // so a format written for one side does not work on the other. No caller passes one; all use the default.
        static Timestamp FromString(const std::string& input, const std::string& format = "%Y-%m-%d %H:%M:%S")
        {
            std::string cleaned = input;
            cleaned.erase(std::remove(cleaned.begin(), cleaned.end(), '_'), cleaned.end());
            size_t first = cleaned.find_first_not_of(" \t\n\r\f\v");
            size_t last = cleaned.find_last_not_of(" \t\n\r\f\v");
            cleaned = first == std::string::npos ? std::string() : cleaned.substr(first, last - first + 1);

            // The short formats are tried only after the caller's own format fails, so nothing that parses
            // today changes: a date alone means midnight, a time without seconds means :00.
            static constexpr std::array<const char*, 3> s_shortFormats = { "%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%Y-%m-%d" };

            std::chrono::sys_time<std::chrono::nanoseconds> tp;
            bool parsed = TryParse(cleaned, format, tp, false);
            for (size_t i = 0; !parsed && i < s_shortFormats.size(); i++)
                parsed = TryParse(cleaned, s_shortFormats[i], tp, true);
            if (!parsed)
                throw std::runtime_error("Timestamp '" + input + "' does not match format '" + format + "'");

            int64_t ns = tp.time_since_epoch().count();
            if (ns < 0)
                throw std::runtime_error("Timestamp parse error: Pre-epoch timestamp '" + input + "'");

            return Timestamp(ns);
        }

        // C#'s TimestampJsonConverter.Read: white space or nothing is refused before the parse.
        void Set(const std::string& input)
        {
            if (Tools::Text::IsWhiteSpace(input))
                throw std::runtime_error("Timestamp string is null or empty.");
            *this = FromString(input);
        }

        struct glaze
        {
            static constexpr auto value = Tools::JsonCustom<&Timestamp::Set, &Timestamp::ToString>;
        };
    };

    inline const Timestamp Timestamp::MaxValue = Timestamp(INT64_MAX);
    inline const Timestamp Timestamp::MinValue = Timestamp(0);

    static_assert(sizeof(Timestamp) == 8);
}



