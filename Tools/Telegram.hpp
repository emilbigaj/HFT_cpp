#pragma once

// TELEGRAM BOT CLIENT (C# Tools/Telegram.cs)
// Sends text to one Telegram chat from its own background thread, at most one message every 3 seconds.
// Cold path: it allocates and makes HTTP calls, so it lives in a process with no hot path (Logging); a trading
// process hands its text to Logging. https://core.telegram.org/bots/api#available-methods

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

#include <curl/curl.h>

#include "BlockingQueue.hpp"
#include "Json.hpp"
#include "Logger.hpp"
#include "LowLatency.hpp"
#include "Tools.hpp"

namespace Tools
{
	// One Telegram destination: a bot and the chat it writes to. Read from a .telegramconfig file (whole-file JSON) in a
	// server's or a strategy's Telegram folder, so the secrets stay OUT of source control.
	struct TelegramConfig
	{
		std::string ApiToken;
		std::string ChatId;
	};

	// <directoryPath>/Telegram/<channelName>.telegramconfig: one file per destination, named for its channel; the server's
	// "Alert" is the only one read today. C# has it as Provider.Context.GetTelegramFilePath (Provider/Context.cs:197); it is
	// here because nothing in C++ reads a Telegram config yet and Tools cannot see Provider.
	inline std::filesystem::path GetTelegramFilePath(const std::filesystem::path& directoryPath, const std::string& channelName)
	{
		return directoryPath / "Telegram" / (channelName + ".telegramconfig");
	}

	// C#'s WebUtility.UrlEncode: UTF-8 bytes; letters, digits and - _ . ! * ( ) kept, a space becomes '+', every other
	// byte %XX in upper-case hex.
	inline std::string UrlEncode(std::string_view text)
	{
		static constexpr char hex[] = "0123456789ABCDEF";
		std::string encoded;
		encoded.reserve(text.size() * 3);
		for (const char c : text)
		{
			const unsigned char byte = static_cast<unsigned char>(c);
			if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9')
				|| byte == '-' || byte == '_' || byte == '.' || byte == '!' || byte == '*' || byte == '(' || byte == ')')
				encoded += c;
			else if (byte == ' ')
				encoded += '+';
			else
			{
				encoded += '%';
				encoded += hex[byte >> 4];
				encoded += hex[byte & 0x0F];
			}
		}
		return encoded;
	}

	class Telegram
	{
	private:
		static constexpr const char* ApiBase = "https://api.telegram.org/";
		static constexpr int32_t MaxMessageLength = 4000;
		static constexpr std::chrono::seconds SendInterval{3};
		static constexpr std::chrono::seconds DisposeJoinTimeout{10};
		static constexpr long HttpTimeoutSeconds = 100;   // HttpClient.Timeout's default
		static constexpr long MaxAutomaticRedirections = 50;   // HttpClientHandler's default
		static inline const std::string Separator = "\n\n";   // Environment.NewLine twice; NewLine is "\n" on Linux

		// Everything the sending thread touches. The thread holds it too, so a thread left running by Dispose's 10-second
		// Join never touches a freed Telegram.
		struct State
		{
			std::string ChatId;
			CURL* Curl = nullptr;
			BlockingQueue<std::string> Queue;

			// C#'s Logger property. Guarded, so Dispose can take it from a thread it gave up on.
			std::mutex LoggerMutex;
			Tools::Logger* Logger = nullptr;

			// Join with a limit: the thread signals its exit, Dispose waits for the signal.
			std::mutex ExitMutex;
			std::condition_variable ExitCondition;
			bool IsExited = false;

			// Set after Dispose's Join: C#'s _http.Dispose() and _queue.Dispose(). A request in flight is aborted and
			// every later request or take throws, so a thread still running ends.
			std::atomic<bool> IsDisposed{false};

			~State()
			{
				if (Curl != nullptr)
					curl_easy_cleanup(Curl);
			}
		};

		std::shared_ptr<State> _state;
		std::thread _thread;
		std::atomic<bool> _disposed{false};

	public:
		// Reads the bot and the chat from configFilePath and starts the sending thread.
		// Throws if the file is missing, is not JSON, or names no bot or no chat.
		explicit Telegram(const std::filesystem::path& configFilePath)
		{
			TelegramConfig telegramConfig = Tools::Json::Deserialize<TelegramConfig>(Tools::ReadAllText(configFilePath));
			if (telegramConfig.ApiToken.empty() || telegramConfig.ChatId.empty())
				throw std::runtime_error("Telegram.Telegram(" + configFilePath.string() + "): ApiToken or ChatId is empty, both must be set; fill them in and restart Logging");

			EnsureCurlGlobalInit();

			_state = std::make_shared<State>();
			_state->ChatId = telegramConfig.ChatId;
			_state->Curl = curl_easy_init();
			if (_state->Curl == nullptr)
				throw std::runtime_error("Telegram.Telegram(" + configFilePath.string() + "): curl_easy_init failed");

			// HttpClient { BaseAddress = <ApiBase>bot<ApiToken>/ }, with HttpClient's defaults: 100-second timeout,
			// redirects followed (at most 50, never from https to http), the proxy from the environment.
			const std::string baseAddress = std::string(ApiBase) + "bot" + telegramConfig.ApiToken + "/";
			State* state = _state.get();
			curl_easy_setopt(state->Curl, CURLOPT_WRITEFUNCTION, &DiscardBody);
			curl_easy_setopt(state->Curl, CURLOPT_NOSIGNAL, 1L);
			curl_easy_setopt(state->Curl, CURLOPT_TIMEOUT, HttpTimeoutSeconds);
			curl_easy_setopt(state->Curl, CURLOPT_FOLLOWLOCATION, 1L);
			curl_easy_setopt(state->Curl, CURLOPT_MAXREDIRS, MaxAutomaticRedirections);
			curl_easy_setopt(state->Curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
			curl_easy_setopt(state->Curl, CURLOPT_NOPROGRESS, 0L);
			curl_easy_setopt(state->Curl, CURLOPT_XFERINFOFUNCTION, &AbortIfDisposed);
			curl_easy_setopt(state->Curl, CURLOPT_XFERINFODATA, state);

			std::shared_ptr<State> shared = _state;
			_thread = Tools::LowLatency::StartBackgroundThread("Telegram", [shared, baseAddress]()
			{
				ConsumeLoop(*shared, baseAddress);
				{
					std::lock_guard<std::mutex> lock(shared->ExitMutex);
					shared->IsExited = true;
				}
				shared->ExitCondition.notify_all();
			});
		}

		~Telegram()
		{
			Dispose();
		}

		Telegram(const Telegram&) = delete;
		Telegram& operator=(const Telegram&) = delete;
		Telegram(Telegram&&) = delete;
		Telegram& operator=(Telegram&&) = delete;

		// C#'s Logger { get; set; }: where delivery failures go; none means the console.
		Tools::Logger* GetLogger() const
		{
			std::lock_guard<std::mutex> lock(_state->LoggerMutex);
			return _state->Logger;
		}

		void SetLogger(Tools::Logger* logger)
		{
			std::lock_guard<std::mutex> lock(_state->LoggerMutex);
			_state->Logger = logger;
		}

		// The objects joined with newlines, queued for the sending thread (C#'s params object[]).
		template <typename... Args>
		void Send(Args&&... args)
		{
			if (_disposed.load(std::memory_order_acquire))
				return;
			try
			{
				_state->Queue.Add(Join(std::forward<Args>(args)...));
			}
			catch (...)
			{
			}
		}

		// The rest of the queue is sent for at most 10 seconds (C#'s Join(10 s)); a thread still running then is
		// left to end on its own: its request is aborted, and it stops at its next request or take.
		void Dispose()
		{
			if (_disposed.exchange(true))
				return;

			_state->Queue.CompleteAdding();

			bool isExited;
			{
				std::unique_lock<std::mutex> lock(_state->ExitMutex);
				isExited = _state->ExitCondition.wait_for(lock, DisposeJoinTimeout, [this] { return _state->IsExited; });
			}
			if (_thread.joinable())
			{
				if (isExited)
					_thread.join();
				else
					_thread.detach();
			}

			_state->IsDisposed.store(true, std::memory_order_release);
			// The owner's Logger may be gone once this returns; a thread still running reports to the console instead.
			SetLogger(nullptr);
		}

		// C#'s endpoint, relative to the bot's base address: sendMessage?chat_id=<chatId>&text=<url-encoded text>.
		// The chat id is not encoded.
		static std::string GetEndpoint(const std::string& chatId, std::string_view text)
		{
			return "sendMessage?chat_id=" + chatId + "&text=" + UrlEncode(text);
		}

	private:
		static void EnsureCurlGlobalInit()
		{
			static const bool ok = (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
			if (!ok)
				throw std::runtime_error("Telegram: curl_global_init failed");
		}

		template <typename... Args>
		static std::string Join(Args&&... args)
		{
			std::string joined;
			bool first = true;
			auto append = [&](auto&& value)
			{
				if (!first)
					joined += '\n';
				first = false;
				joined += ToText(std::forward<decltype(value)>(value));
			};
			(append(std::forward<Args>(args)), ...);
			return joined;
		}

		// C#'s object.ToString(): text as is, a type's own ToString(), otherwise its JSON.
		template <typename T>
		static std::string ToText(T&& value)
		{
			using V = std::decay_t<T>;

			if constexpr (std::is_same_v<V, std::string>)
				return std::forward<T>(value);
			else if constexpr (std::is_convertible_v<V, std::string_view>)
				return std::string(std::string_view(value));
			else if constexpr (requires { { value.ToString() } -> std::convertible_to<std::string>; })
				return value.ToString();
			else
				return Tools::Json::SerializeToLine(value);
		}

		template <typename... Args>
		static void Log(State& state, Args&&... args)
		{
			std::lock_guard<std::mutex> lock(state.LoggerMutex);
			if (state.Logger != nullptr)
				state.Logger->Log("Telegram", std::forward<Args>(args)...);
		}

		// C#'s BlockingCollection after Dispose: a take throws.
		static void ThrowIfDisposed(const State& state)
		{
			if (state.IsDisposed.load(std::memory_order_acquire))
				throw std::runtime_error("Telegram: the queue is disposed");
		}

		static void ConsumeLoop(State& state, const std::string& baseAddress)
		{
			std::string buffer;
			buffer.reserve(MaxMessageLength);
			try
			{
				std::string first;
				while (true)
				{
					ThrowIfDisposed(state);
					if (!state.Queue.Take(first))
						break;
					AppendOrChunk(state, baseAddress, buffer, first);

					std::string next;
					while (true)
					{
						ThrowIfDisposed(state);
						if (!state.Queue.TryTake(next))
							break;
						AppendOrChunk(state, baseAddress, buffer, next);
					}
					Flush(state, baseAddress, buffer);
				}
			}
			catch (const std::exception& exception)
			{
				try { Log(state, std::string(exception.what())); }
				catch (...) { std::cout << exception.what() << std::endl; }
			}
		}

		static void AppendOrChunk(State& state, const std::string& baseAddress, std::string& builder, const std::string& item)
		{
			// Fits in one message: flush pending if it won't co-pack, then append whole — never split an item that didn't need it.
			if (static_cast<int32_t>(item.size()) <= MaxMessageLength)
			{
				const int32_t sepLen = builder.empty() ? 0 : static_cast<int32_t>(Separator.size());
				if (static_cast<int32_t>(builder.size()) + sepLen + static_cast<int32_t>(item.size()) > MaxMessageLength)
					Flush(state, baseAddress, builder);

				if (!builder.empty())
					builder += Separator;
				builder += item;
				return;
			}

			// Item exceeds a single Telegram message: flush pending, then split across N full-sized messages.
			Flush(state, baseAddress, builder);
			size_t idx = 0;
			while (idx < item.size())
			{
				const size_t take = std::min(item.size() - idx, static_cast<size_t>(MaxMessageLength));
				builder.append(item, idx, take);
				idx += take;
				if (idx < item.size())
					Flush(state, baseAddress, builder);
			}
		}

		static void Flush(State& state, const std::string& baseAddress, std::string& builder)
		{
			if (builder.empty())
				return;

			std::string text = std::move(builder);
			builder.clear();

			try
			{
				Get(state, baseAddress + GetEndpoint(state.ChatId, text));
			}
			catch (const std::exception& exception)
			{
				try { Log(state, text, std::string(exception.what())); }
				catch (...) { std::cout << exception.what() << std::endl; }
			}

			std::this_thread::sleep_for(SendInterval);
		}

		// GET, then EnsureSuccessStatusCode: anything but 2xx throws.
		static void Get(State& state, const std::string& url)
		{
			if (state.IsDisposed.load(std::memory_order_acquire))
				throw std::runtime_error("Telegram: the HTTP client is disposed");

			curl_easy_setopt(state.Curl, CURLOPT_HTTPGET, 1L);
			curl_easy_setopt(state.Curl, CURLOPT_URL, url.c_str());

			const CURLcode code = curl_easy_perform(state.Curl);
			if (code != CURLE_OK)
				throw std::runtime_error(std::string("Telegram: request failed: ") + curl_easy_strerror(code));

			long status = 0;
			curl_easy_getinfo(state.Curl, CURLINFO_RESPONSE_CODE, &status);
			if (status < 200 || status > 299)
				throw std::runtime_error("Response status code does not indicate success: " + std::to_string(status) + ".");
		}

		static size_t DiscardBody(char*, size_t size, size_t nmemb, void*)
		{
			return size * nmemb;
		}

		// Non-zero aborts the transfer: C#'s _http.Dispose() cancels a request in flight.
		static int AbortIfDisposed(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
		{
			return static_cast<const State*>(clientp)->IsDisposed.load(std::memory_order_acquire) ? 1 : 0;
		}
	};
}
