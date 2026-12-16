#pragma once

#include <chrono>
#include <string>

#include "DateTime.hpp"
#include "Timestamp.hpp"

namespace Tools
{
    // The part of C# Tools/Session.cs that C++ uses: a session's time zone, hours and weekend close, to turn a UTC timestamp
    // into the session's local time and tell whether the session is open. C# names the CME zone by its Windows id
    // "Central Standard Time"; it is America/Chicago.
    struct Session
    {
        bool DoesCloseForWeekend = false;
        std::string Name;
        const std::chrono::time_zone* TimeZone;
        TimeSpan Open{};
        TimeSpan Close{};

        Session(const std::string& name, const std::chrono::time_zone* timeZoneInfo, TimeSpan open, TimeSpan close, bool doesCloseForWeekend)
            : DoesCloseForWeekend(doesCloseForWeekend), Name(name), TimeZone(timeZoneInfo), Open(open), Close(close)
        {
        }

        static const Session& CME()
        {
            static const Session s_cme{ "CME", std::chrono::locate_zone("America/Chicago"), TimeSpan::FromHours(17), TimeSpan::FromHours(16), true };
            return s_cme;
        }

        // C# TimeZoneInfo.ConvertTime(timestamp.ToDateTime, Utc, TimeZone): local wall-clock time, Kind Unspecified.
        DateTime ConvertToLocal(Timestamp timestamp) const
        {
            std::chrono::sys_time<std::chrono::nanoseconds> utc{ std::chrono::nanoseconds{ timestamp.NanosSinceEpoch } };
            int64_t localNanoseconds = TimeZone->to_local(utc).time_since_epoch().count();
            return DateTime::FromTicks(DateTime::UnixEpochTicks + localNanoseconds / Nanoseconds::PerTick);
        }

        // C# Session.Contains(Timestamp): in session when the next close comes before the next open, in the session's local time.
        bool Contains(Timestamp timestamp) const
        {
            DateTime localTime = ConvertToLocal(timestamp);
            return GetNextClose(localTime) < GetNextOpen(localTime);
        }

    private:
        // .NET DayOfWeek, Sunday = 0: day 0 of the tick calendar (0001-01-01) was a Monday.
        static int32_t DayOfWeek(DateTime dateTime)
        {
            return static_cast<int32_t>((dateTime.Ticks() / TimeSpan::TicksPerDay + 1) % 7);
        }

        static constexpr int32_t Sunday = 0, Friday = 5, Saturday = 6;

        // C# Session.GetNextOpen(DateTime localTime)
        DateTime GetNextOpen(DateTime localTime) const
        {
            int64_t timeOfDay = localTime.Ticks() % TimeSpan::TicksPerDay;
            DateTime nextOpen = timeOfDay <= Open.Ticks ? localTime.Date().Add(Open) : localTime.Date().AddDays(1).Add(Open);
            if (DoesCloseForWeekend)
            {
                if (Open.Ticks < Close.Ticks)
                {
                    if (DayOfWeek(nextOpen) == Saturday)
                        nextOpen = nextOpen.AddDays(2);
                    else if (DayOfWeek(nextOpen) == Sunday)
                        nextOpen = nextOpen.AddDays(1);
                }
                else
                {
                    if (DayOfWeek(nextOpen) == Friday)
                        nextOpen = nextOpen.AddDays(2);
                    else if (DayOfWeek(nextOpen) == Saturday)
                        nextOpen = nextOpen.AddDays(1);
                }
            }
            return nextOpen;
        }

        // C# Session.GetNextClose(DateTime localTime)
        DateTime GetNextClose(DateTime localTime) const
        {
            int64_t timeOfDay = localTime.Ticks() % TimeSpan::TicksPerDay;
            DateTime nextClose = timeOfDay <= Close.Ticks ? localTime.Date().Add(Close) : localTime.Date().AddDays(1).Add(Close);
            if (DoesCloseForWeekend)
            {
                if (DayOfWeek(nextClose) == Saturday)
                    nextClose = nextClose.AddDays(2);
                else if (DayOfWeek(nextClose) == Sunday)
                    nextClose = nextClose.AddDays(1);
            }
            return nextClose;
        }
    };
}
