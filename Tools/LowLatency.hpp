#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <vector>
#include <stdexcept>
#include <mutex>
#include <fstream>
#include <string>
#include <thread>
#include <cstdint>
#include <sched.h>
#include <pthread.h>
#include <unistd.h>
#include <csignal>
#include <iostream>
#include <functional>

namespace Tools
{

class LowLatency
{
private:
	inline static std::mutex s_lock;

	inline static const int32_t s_threadPriorityNormal = 0;
	inline static const int32_t s_schedFifo = 1;
	inline static const int32_t s_fifoMaxPriority = 99;

	// A failure is reported and the thread keeps its affinity: the process goes on.
	static void ApplyAffinityMask(uint64_t mask)
	{
		try
		{
			std::lock_guard<std::mutex> lock(s_lock);
			// Passing 0 as the first argument targets the calling thread; 8 bytes of mask, as C#'s ulong
			if (sched_setaffinity(0, sizeof(mask), reinterpret_cast<const cpu_set_t*>(&mask)) != 0)
				throw std::runtime_error("Failed to set affinity on Linux. Error: " + std::to_string(errno));
		}
		catch (const std::exception& ex)
		{
			std::cout << "LowLatency::ApplyAffinityMask(" << mask << ") Failed to set thread affinity" << std::endl << ex.what() << std::endl;
		}
	}

	static int32_t GetCoreCount()
	{
		try
		{
			std::ifstream file("/sys/devices/system/cpu/present");
			std::string content;

			if (std::getline(file, content))
			{
				const size_t dashPos = content.find('-');

				if (dashPos != std::string::npos)
				{
					const int32_t cores = std::stoi(content.substr(dashPos + 1)) + 1;

					return cores;
				}
			}
		}
		catch (const std::exception&)
		{
			return static_cast<int32_t>(std::thread::hardware_concurrency());
		}

		return static_cast<int32_t>(std::thread::hardware_concurrency());
	}

public:
	inline static std::vector<int32_t> HouseKeepingCores = { 0, 1, 2, 3 };

	inline static const int32_t CoreCount = GetCoreCount();

    static std::thread StartBackgroundThread(const std::string& name, const std::function<void()>& action)
    {
        // As C#: the new thread raises a flag once pinned, and the starter spins on it with a yield.
        std::atomic<int32_t> isStarted{ 0 };

        std::cout << "Starting background thread: " << name << std::endl;

        std::thread thread([action, &isStarted]()
        {
            PinCurrentThreadToCoreRange(HouseKeepingCores);
            SetThreadPriorityNormal();
            isStarted.store(1, std::memory_order_release);
            action();
        });
        // Set the thread name natively (Linux limits thread names to 15 chars + null terminator)
        pthread_setname_np(thread.native_handle(), name.substr(0, 15).c_str());
        while (isStarted.load(std::memory_order_acquire) == 0)
            std::this_thread::yield();

        return thread;
    }

    static void PinCurrentThreadToCoreRange(const std::vector<int32_t>& cores)
    {
        if (cores.empty())
            throw std::invalid_argument("Cores array cannot be null or empty. (Parameter 'cores')");

        uint64_t mask = 0;

        // Every core is checked before any is applied.
        for (int32_t core : cores)
        {
            if (core < 0 || core >= CoreCount)
                throw std::out_of_range("Invalid core index: " + std::to_string(core) + " (Parameter 'cores')");

            mask |= 1ULL << (core & 63);   // C#'s 1UL << core: the shift count is taken mod 64
        }

        ApplyAffinityMask(mask);
    }

	static void BlockInterruptSignalsCurrentThread()
	{
		sigset_t set;
		sigemptyset(&set);

		sigaddset(&set, SIGHUP);
		sigaddset(&set, SIGINT);
		sigaddset(&set, SIGQUIT);
		sigaddset(&set, SIGTERM);

		const int32_t result = pthread_sigmask(SIG_BLOCK, &set, nullptr);

		if (result != 0)
		{
			std::cout << "WARNING: Failed to set pthread_sigmask. Error: " << result << std::endl;
		}
	}

	static void PinCurrentThreadToCore(int32_t core)
	{
		if (core < 0 || core >= CoreCount)
		{
			throw std::out_of_range("core");
		}

		ApplyAffinityMask(1ULL << (core & 63));
		BlockInterruptSignalsCurrentThread();
		SetThreadPriorityCritical();
	}

	// The cores that share a last-level cache with this one — on an AMD part its core complex, four
	// cores and one cache slice; on an Intel part its socket. The threads of one pipeline belong on
	// one of these lists: every hand-off between them then stays in that cache instead of crossing
	// the interconnect. Empty when the kernel publishes no cache topology, so a caller checking an
	// allocation against it can tell "not on this complex" from "nothing to check against".
	static std::vector<int32_t> GetCoresSharingLastLevelCache(int32_t core)
	{
		// Step 1: Walk this core's cache levels and keep the list from the deepest one the kernel names.
		std::string sharedCoreList;
		int32_t deepestLevel = 0;
		for (int32_t index = 0; index < 16; ++index)
		{
			const std::string directoryPath = "/sys/devices/system/cpu/cpu" + std::to_string(core) + "/cache/index" + std::to_string(index) + "/";
			std::ifstream levelFile(directoryPath + "level");
			std::string level;
			if (!std::getline(levelFile, level))
				continue;

			std::ifstream sharedFile(directoryPath + "shared_cpu_list");
			std::string shared;
			if (!std::getline(sharedFile, shared))
				continue;

			const int32_t levelNumber = static_cast<int32_t>(std::strtol(level.c_str(), nullptr, 10));
			if (levelNumber <= deepestLevel)
				continue;

			deepestLevel = levelNumber;
			sharedCoreList = shared;
		}

		// Step 2: Expand what the kernel writes — comma-separated cores and dashed ranges, "8-11" or "0,2,4-5".
		std::vector<int32_t> cores;
		size_t at = 0;
		while (at < sharedCoreList.size())
		{
			const size_t comma = std::min(sharedCoreList.find(',', at), sharedCoreList.size());
			const std::string part = sharedCoreList.substr(at, comma - at);
			const size_t dash = part.find('-');
			const int32_t first = static_cast<int32_t>(std::strtol(part.c_str(), nullptr, 10));
			const int32_t last = dash == std::string::npos ? first : static_cast<int32_t>(std::strtol(part.c_str() + dash + 1, nullptr, 10));
			for (int32_t sharing = first; sharing <= last; ++sharing)
				cores.push_back(sharing);
			at = comma + 1;
		}
		return cores;
	}


	// A failure is reported and the thread keeps its priority: the process goes on.
	static void SetThreadPriorityCritical()
	{
		try
		{
			sched_param parameter{};
			parameter.sched_priority = s_fifoMaxPriority;

			if (sched_setscheduler(0, s_schedFifo, &parameter) != 0)
				throw std::runtime_error("Failed to set SCHED_FIFO priority on Linux. Error: " + std::to_string(errno) + ". Ensure you are running as root or have CAP_SYS_NICE.");
		}
		catch (const std::exception& ex)
		{
			std::cout << "LowLatency::SetThreadPriorityCritical() Failed to set thread priority to critical" << std::endl << ex.what() << std::endl;
		}
	}

	// Errors are ignored, as C#'s.
	static void SetThreadPriorityNormal()
	{
		sched_param parameter{};
		parameter.sched_priority = s_threadPriorityNormal;

		sched_setscheduler(0, SCHED_OTHER, &parameter);
	}

    static std::string GetCurrentThreadName()
    {
        // Linux thread names are limited to 16 bytes (15 characters + '\0')
        char buffer[16];
        
        int result = pthread_getname_np(pthread_self(), buffer, sizeof(buffer));

        if (result == 0)
            return std::string(buffer);

        return std::string();
    }
};
}