#pragma once

#include <string>
#include <functional>
#include <vector>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <iostream>
#include <atomic>
#include <thread>
#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <cerrno>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include "Tools.hpp"

namespace Tools
{
	class Application final
	{
	public:
		class ExitAction final
		{
		public:
			const std::string Name;
			const int Priority;

			ExitAction(const std::string& name, int priority, const std::function<void()>& action)
				: Name(name), Priority(priority), _action(std::make_shared<const std::function<void()>>(action)) {}

			// C#'s Action: null once cancelled.
			std::shared_ptr<const std::function<void()>> Action() const { return _action.load(std::memory_order_acquire); }
			bool IsCancelled() const { return Action() == nullptr; }

			// The owner already cleaned up: drop the action so this entry no longer keeps what it captured alive.
			// A short-lived owner (a writer per file per day) would otherwise be retained, with everything it holds,
			// for the life of the process.
			void Cancel() { _action.store(nullptr, std::memory_order_release); }

		private:
			std::atomic<std::shared_ptr<const std::function<void()>>> _action;
		};

	private:
		// Never destroyed: the signal thread and the atexit handler may use it while the statics are being destroyed.
		struct State
		{
			std::mutex Mutex;
			std::vector<std::shared_ptr<ExitAction>> Actions;   // in registration order (C#'s ConcurrentQueue)
			std::atomic<int> Exiting{ 0 };
			std::atomic<int> Signal{ 0 };   // the signal that started the chain; 0 for a normal exit

			// C#'s s_exited: set when the first caller's chain has finished.
			std::mutex ExitedMutex;
			std::condition_variable ExitedCondition;
			bool IsExited = false;
		};

		// The self-pipe: a handler writes the signal's number, the signal thread reads it. Constant-initialised ints, so the
		// handler touches nothing else.
		static inline int s_signalWriteFd = -1;
		static inline int s_signalReadFd = -1;
		static inline bool s_isHangUpHandled = false;
		static inline bool s_isInterruptHandled = false;
		static inline bool s_isQuitHandled = false;

		static State& GetState()
		{
			static State* s_state = new State();
			return *s_state;
		}

		// A process started under nohup inherits SIGHUP ignored and must keep running when the session drops.
		static bool IsHangUpIgnored()
		{
			return IsIgnored(SIGHUP);
		}

		// .NET leaves SIGINT and SIGQUIT alone when the process inherits them ignored (a background job of a script, measured
		// on .NET 10): Console.CancelKeyPress then never fires and the signal stays ignored.
		static bool IsIgnored(int signal)
		{
			struct sigaction action{};
			return sigaction(signal, nullptr, &action) == 0 && action.sa_handler == SIG_IGN;
		}

		// Async-signal-safe: only a write of the signal's number to the pipe, errno kept for the code it interrupted.
		static void OnSignal(int signal)
		{
			const int savedErrno = errno;
			const unsigned char number = static_cast<unsigned char>(signal);
			[[maybe_unused]] ssize_t written = write(s_signalWriteFd, &number, 1);
			errno = savedErrno;
		}

		// C#'s SIGTERM and SIGHUP handlers and CancelKeyPress (SIGINT and SIGQUIT, as .NET raises it). On its own thread, never
		// in signal context: the handler only wakes this thread through the pipe.
		static void WaitForSignal(cpu_set_t startupCores)
		{
			// The exit chain runs here (CmeServer.Stop among it): never on a pinned core or at SCHED_FIFO. Started during
			// static initialisation, before main can pin anything; set again as a defence. Errors are ignored.
			sched_param normal{};
			normal.sched_priority = 0;
			sched_setscheduler(0, SCHED_OTHER, &normal);
			sched_setaffinity(0, sizeof(startupCores), &startupCores);

			unsigned char number = 0;
			while (read(s_signalReadFd, &number, 1) != 1)
				continue;   // EINTR
			const int signal = number;

			if (signal == SIGTERM)
				std::cout << "Terminate Signal (SIGTERM) Captured. Shutting down..." << std::endl;
			else if (signal == SIGHUP)
				std::cout << "Hang-up Signal (SIGHUP) Captured. Shutting down..." << std::endl;
			else
				std::cout << "Terminal Signal (Ctrl+C) Captured. Shutting down..." << std::endl;   // SIGINT, or SIGQUIT (C#'s CancelKeyPress takes both)
			if (!RunExitChain(signal))
				return;   // a normal exit's chain was already running: it ends the process, with its own status

			// As C#'s handlers leaving Cancel false: the signal's default action ends the process (status 128 + signal).
			std::signal(signal, SIG_DFL);
			raise(signal);
			_exit(128 + signal);
		}

		static void Handle(int signal)
		{
			struct sigaction action{};
			action.sa_handler = &OnSignal;
			sigemptyset(&action.sa_mask);
			action.sa_flags = SA_RESTART;
			sigaction(signal, &action, nullptr);
		}

		static void Init()
		{
			GetState();

			// C#'s ProcessExit: a normal exit, or a return from main, runs the exit actions once.
			std::atexit([]() { OnExit(); });

			// The self-pipe; close-on-exec, so a spawned child never holds it. The signal mask is left alone, so a child
			// started with posix_spawn or std::system blocks nothing, and exec resets these handlers to the default.
			int fds[2];
			if (pipe2(fds, O_CLOEXEC) != 0)
				return;   // no handlers: the signals keep their default action
			s_signalReadFd = fds[0];
			s_signalWriteFd = fds[1];
			fcntl(s_signalWriteFd, F_SETFL, fcntl(s_signalWriteFd, F_GETFL) | O_NONBLOCK);   // a handler never blocks on a full pipe

			cpu_set_t startupCores;
			CPU_ZERO(&startupCores);
			sched_getaffinity(0, sizeof(startupCores), &startupCores);   // every CPU the process may use at startup
			std::thread(&WaitForSignal, startupCores).detach();

			s_isInterruptHandled = !IsIgnored(SIGINT);
			if (s_isInterruptHandled)
				Handle(SIGINT);
			s_isQuitHandled = !IsIgnored(SIGQUIT);
			if (s_isQuitHandled)
				Handle(SIGQUIT);
			Handle(SIGTERM);
			s_isHangUpHandled = !IsHangUpIgnored();
			if (s_isHangUpHandled)
				Handle(SIGHUP);

			// A forked child keeps the handlers and the pipe but has no signal thread: a signal to it would end up in the
			// parent's pipe and shut the parent down. It gets the default actions back (exec would reset them anyway).
			pthread_atfork(nullptr, nullptr, []()
			{
				if (s_isInterruptHandled)
					std::signal(SIGINT, SIG_DFL);
				if (s_isQuitHandled)
					std::signal(SIGQUIT, SIG_DFL);
				std::signal(SIGTERM, SIG_DFL);
				if (s_isHangUpHandled)
					std::signal(SIGHUP, SIG_DFL);
			});
		}

		struct AutoInit
		{
			AutoInit() { Application::Init(); }
		};
		static inline AutoInit s_autoInit;

	public:
		Application() = delete;

		static bool IsExiting()
		{
			return GetState().Exiting.load(std::memory_order_acquire) == 1;
		}

		// Adds an action that runs once on application exit. Cancel the returned action once it is no longer needed.
		static std::shared_ptr<ExitAction> AddExitAction(const std::string& name, const std::function<void()>& action)
		{
			return AddExitAction(name, 0, action);
		}

		// Higher priority runs earlier; equal priorities run in the order they were added.
		static std::shared_ptr<ExitAction> AddExitAction(const std::string& name, int priority, const std::function<void()>& action)
		{
			if (Tools::Text::IsWhiteSpace(name))
				throw std::invalid_argument("Name cannot be null or whitespace. (Parameter 'name')");

			if (!action)
				throw std::invalid_argument("Value cannot be null. (Parameter 'action')");

			std::shared_ptr<ExitAction> exitAction = std::make_shared<ExitAction>(name, priority, action);
			State& state = GetState();
			std::lock_guard<std::mutex> lock(state.Mutex);
			state.Actions.push_back(exitAction);
			return exitAction;
		}

		// Runs all exit actions exactly once. A later caller (the atexit handler after the main loop saw IsExiting and
		// returned, or a signal during the chain) blocks until the first caller's chain has finished. After a chain a signal
		// started, a later caller never returns: the signal thread alone ends the process, with 128 + the signal, so a main
		// that waits on OnExit and then returns 0 cannot race it to another exit status.
		static void OnExit()
		{
			RunExitChain(/*signal*/ 0);
		}

	private:
		// signal: the signal the signal thread took, 0 for any other caller. True for the caller that ran the chain, false for one
		// that waited for another's.
		static bool RunExitChain(int signal)
		{
			State& state = GetState();
			if (state.Exiting.exchange(1, std::memory_order_acq_rel) == 1)
			{
				{
					std::unique_lock<std::mutex> lock(state.ExitedMutex);
					state.ExitedCondition.wait(lock, [&state] { return state.IsExited; });
				}
				if (signal == 0 && state.Signal.load(std::memory_order_acquire) != 0)
				{
					while (true)
						pause();   // the signal thread is ending the process
				}
				return false;
			}
			// Set before any action runs, long before IsExited: a later caller reads it only after IsExited
			state.Signal.store(signal, std::memory_order_release);

			std::cout << "Application::OnExit() - Running cleanup actions..." << std::endl;

			std::vector<std::shared_ptr<ExitAction>> ordered;
			{
				std::lock_guard<std::mutex> lock(state.Mutex);
				ordered = state.Actions;
			}

			// C#'s OrderByDescending is stable: equal priorities keep their registration order.
			std::stable_sort(ordered.begin(), ordered.end(), [](const std::shared_ptr<ExitAction>& a, const std::shared_ptr<ExitAction>& b)
			{
				return a->Priority > b->Priority;
			});

			for (const std::shared_ptr<ExitAction>& act : ordered)
			{
				std::shared_ptr<const std::function<void()>> action = act->Action();
				if (action == nullptr)
					continue;   // cancelled: its owner already cleaned up
				try
				{
					std::cout << "Application::Executing exit action '" << act->Name << "' with priority " << act->Priority << "..." << std::endl;
					(*action)();
				}
				catch (const std::exception& ex)
				{
					std::cerr << "Exit action '" << act->Name << "' failed: " << ex.what() << std::endl;
				}
				catch (...)
				{
					std::cerr << "Exit action '" << act->Name << "' failed: Unknown exception" << std::endl;
				}
			}

			{
				std::lock_guard<std::mutex> lock(state.ExitedMutex);
				state.IsExited = true;
			}
			state.ExitedCondition.notify_all();
			return true;
		}
	};
}
