#pragma once

// COLD PROCESS LOGGER
// NOT ALLOWED ON THE HOT PATH

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>
#include <unistd.h>

#include <glaze/glaze.hpp>

#include "Application.hpp"
#include "BlockingQueue.hpp"
#include "Json.hpp"
#include "LowLatency.hpp"
#include "Timestamp.hpp"

namespace Tools
{
	// LogEntry's "Objects": C#'s converter writes each element with Utf8JsonWriter.WriteRawValue, which
	// never indents a raw value. Elements follow '[' and each other directly; only the closing bracket
	// of a non-empty array gets its own line.
	struct JsonRawValues
	{
		const std::vector<glz::raw_json>& Values;
	};
}

namespace glz::detail
{
	template <>
	struct to_json<Tools::JsonRawValues>
	{
		template <auto Opts>
		static void op(auto&& value, is_context auto&& ctx, auto&& b, auto&& ix) noexcept
		{
			dump<'['>(b, ix);
			for (size_t i = 0; i < value.Values.size(); i++)
			{
				if (i > 0)
					dump<','>(b, ix);
				dump_maybe_empty(value.Values[i].str, b, ix);
			}
			if constexpr (Opts.prettify)
			{
				if (!value.Values.empty())
					dump_newline_indent<Opts.indentation_char>(ctx.indentation_level, b, ix);
			}
			dump<']'>(b, ix);
		}
	};
}

namespace Tools
{
	// Mirror of the C# LogEntry. The payload objects are captured as deferred
	// serializer closures so the JSON formatting happens on the background writer
	// thread (entry.ToString()), not on the thread that called Log().
	//
	// NOTE: C# stored boxed object references and the GC kept them alive until the
	// worker serialized them. C++ has no GC, so each argument is copied into its
	// serializer closure at Log() time instead of held by reference.
	struct LogEntry
	{
		Tools::Timestamp Timestamp;
		std::string Thread;
		std::string Source;
		std::vector<std::function<std::string()>> Objects;

		// Scratch filled by ToString() on the writer thread: the deferred serializers are
		// invoked to produce raw JSON fragments, emitted verbatim like the C# converter's
		// writer.WriteRawValue(Json.Serialize(obj)). 'Objects' (the closures) is intentionally
		// absent from the meta, so glaze never inspects the std::function vector.
		mutable std::vector<glz::raw_json> JsonObjects;

		struct glaze
		{
			using T = LogEntry;
			static constexpr auto value = glz::object(
				"Timestamp", &T::Timestamp,
				"Thread", &T::Thread,
				"Source", &T::Source,
				"Objects", glz::custom<glz::skip{}, [](const T& entry) { return JsonRawValues{entry.JsonObjects}; }>
			);
		};

		// Pretty (multi-line) JSON, same shape as LogEntryJsonConverter. Runs on the writer
		// thread, so per-object serialization stays off the thread that called Log().
		std::string ToString() const
		{
			JsonObjects.clear();
			JsonObjects.reserve(Objects.size());

			for (const std::function<std::string()>& serializer : Objects)
				JsonObjects.emplace_back(glz::raw_json{serializer()});

			return Tools::Json::Serialize(*this);
		}
	};

	class Logger
	{
	public:
		bool ToConsole = false;
		bool ToFile = true;

		std::function<void(const std::exception&)> Exception;

		const std::filesystem::path DirectoryPath;

	private:
		Tools::Timestamp _date = Tools::Timestamp::MinValue;
		BlockingQueue<LogEntry> _logQueue;
		std::optional<std::thread> _workerThread;   // C# Thread? _workerThread: empty until Connect

		// C# ManualResetEvent _finished: set when WriteLoop() exits.
		bool _finished = false;
		std::mutex _finishedMutex;
		std::condition_variable _finishedSignal;
		std::atomic<int> _disposeCASLock{0};
		std::shared_ptr<Tools::Application::ExitAction> _exitAction;

	public:
		explicit Logger(const std::filesystem::path& directoryPath) : DirectoryPath(directoryPath)
		{
			std::filesystem::create_directories(DirectoryPath);

			// int::min priority => disposed last (Application sorts descending by priority).
			_exitAction = Tools::Application::AddExitAction("Dispose Logger " + DirectoryPath.string(),
				std::numeric_limits<int>::min(), [this]() { Dispose(); });

			Connect();
		}

		// C# never frees a Logger (the exit action's delegate keeps it alive); C++ does, so the action must not outlive it.
		~Logger()
		{
			_exitAction->Cancel();
			Dispose();
		}

		Logger(const Logger&) = delete;
		Logger& operator=(const Logger&) = delete;
		Logger(Logger&&) = delete;
		Logger& operator=(Logger&&) = delete;

		[[nodiscard]] Tools::Timestamp Date() const
		{
			return _date;
		}

		template <typename... Args>
		void Log(const std::string& source, Args&&... args)
		{
			LogEntry entry;
			entry.Timestamp = Tools::Timestamp::UtcNow();
			entry.Thread = GetCurrentThreadLabel();
			entry.Source = source;
			entry.Objects.reserve(sizeof...(Args));
			(entry.Objects.emplace_back(MakeSerializer(std::forward<Args>(args))), ...);

			if (!_logQueue.Add(std::move(entry)))
			{
				// Queue closed (CompleteAdding called): C#'s BlockingCollection.Add throws, and Log prints the entry and the
				// exception (its type and message; C++ has no stack trace).
				std::cout << "Logger::Log() Exception, failed to log:" << std::endl << entry.ToString() << std::endl
						  << "System.InvalidOperationException: The collection has been marked as complete with regards to additions." << std::endl;
			}
		}

		[[nodiscard]] std::filesystem::path GetFilePath(Tools::Timestamp timestamp) const
		{
			return DirectoryPath / (timestamp.ToDateString() + ".log");
		}

		void Dispose()
		{
			if (_disposeCASLock.exchange(1) == 1)
				return;

			_logQueue.CompleteAdding();

			if (!_workerThread)
				return;

			// C# while (!_finished.WaitOne(1000)): each wait ends as soon as the worker does.
			{
				std::unique_lock<std::mutex> lock(_finishedMutex);
				while (!_finishedSignal.wait_for(lock, std::chrono::milliseconds(1000), [this] { return _finished; }))
					std::cout << "Logger::" << DirectoryPath.string() << " Waiting for logger to close and dispose." << std::endl;
			}

			// C# Join(1000): the worker has finished, so this returns at once; a std::thread must be joined before it is destroyed.
			if (_workerThread->joinable())
				_workerThread->join();
		}

	private:
		// Captures a copy of the argument and returns a closure that serializes it
		// lazily on the writer thread. Character arrays / pointers are normalised to
		// std::string so we own the bytes; everything else must be glaze-serializable.
		// Indented even in a single-line entry: C# serializes each object with Json.Serialize.
		template <typename T>
		static std::function<std::string()> MakeSerializer(T&& value)
		{
			using V = std::decay_t<T>;

			if constexpr (std::is_same_v<V, std::string>)
			{
				return [v = std::string(std::forward<T>(value))]() { return Tools::Json::Serialize(v); };
			}
			else if constexpr (std::is_convertible_v<V, std::string_view>)
			{
				// string literals / const char*
				return [v = std::string(std::string_view(value))]() { return Tools::Json::Serialize(v); };
			}
			else
			{
				return [v = V(std::forward<T>(value))]() { return Tools::Json::Serialize(v); };
			}
		}

		// C#'s Thread.CurrentThread.Name ?? $"Thread-{ManagedThreadId}": the full name StartBackgroundThread gave the thread, else
		// a small process-wide number, 1 for the main thread as .NET's; the others are numbered as they first log.
		static std::string GetCurrentThreadLabel()
		{
			std::string name = Tools::LowLatency::GetCurrentThreadName();
			if (!name.empty())
				return name;

			static std::atomic<int32_t> s_lastThreadId{ 1 };
			thread_local const int32_t threadId = gettid() == getpid() ? 1 : s_lastThreadId.fetch_add(1, std::memory_order_relaxed) + 1;
			return "Thread-" + std::to_string(threadId);
		}

		void Connect()
		{
			if (_workerThread)
				return;

			_workerThread = Tools::LowLatency::StartBackgroundThread(
				"Logger " + DirectoryPath.string(), [this]() { WriteLoop(); });
		}

		void WriteLoop()
		{
			std::unique_ptr<std::ofstream> stream;

			auto closeFile = [&stream]()
			{
				if (stream)
				{
					try { stream->flush(); } catch (...) {}
					stream.reset();
				}
			};

			LogEntry entry;

			try
			{
				while (_logQueue.Take(entry))
				{
					try
					{
						if (!stream || entry.Timestamp.Date() != _date)
						{
							_date = entry.Timestamp.Date();
							closeFile();

							std::filesystem::create_directories(DirectoryPath);

							// Opened aside: after a failed open the stream stays null, as C#'s, so the next entry retries.
							std::unique_ptr<std::ofstream> opened = std::make_unique<std::ofstream>(
								GetFilePath(_date), std::ios::out | std::ios::app | std::ios::binary);
							const int openError = errno;

							if (!opened->is_open())
								throw std::runtime_error(Tools::GetOpenFailureMessage(GetFilePath(_date).string(), openError));
							stream = std::move(opened);
						}

						std::string line = entry.ToString();

						if (ToFile && stream)
						{
							*stream << line << '\n';
							stream->flush(); // AutoFlush = true
						}

						if (ToConsole)
							std::cout << line << std::endl;
					}
					catch (const std::exception& ex)
					{
						// C# prints {ex.Message}, then {ex}
						std::cout << "LOGGER ERROR: " << ex.what() << std::endl;
						std::cout << "LOGGER ERROR: " << ex.what() << std::endl;

						if (Exception)
							Exception(ex);
					}
					catch (...)
					{
						// C#'s catch (Exception) takes every throw and goes on with the next entry.
						std::cout << "LOGGER ERROR: Unknown exception" << std::endl;
						std::cout << "LOGGER ERROR: Unknown exception" << std::endl;
					}
				}
			}
			catch (...)
			{
				// Swallow: the cleanup below still closes the file and signals completion.
			}

			closeFile();
			{
				std::lock_guard<std::mutex> lock(_finishedMutex);
				_finished = true;
			}
			_finishedSignal.notify_all();
		}
	};
}
