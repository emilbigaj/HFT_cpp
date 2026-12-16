#pragma once

// TELEGRAM BOT CLIENT (C# Tools/Telegram.cs)
// Sends text to one Telegram chat from its own background thread, at most one message every 3 seconds.
// Cold path: it allocates and makes HTTP calls, so it lives in a process with no hot path (Logging); a trading
// process hands its text to Logging. https://core.telegram.org/bots/api#available-methods

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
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
#include <vector>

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
	// "Alert" is the only one read today. C# has it as Provider.Context.GetTelegramFilePath (Provider/Context.cs:197); C++
	// Provider::Context has none, so this Tools copy stands in for it (ToolsTests, which links Tools alone, calls it).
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

		// C#'s Logger { get; set; }: where delivery failures go; none (or a failing one) means the console.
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

	public:
		// C#'s object.ToString(): text as is, bool's "True"/"False", a number as C# prints it, a type's own ToString(),
		// an enum's name, otherwise its type's full name, as C#'s default ToString().
		template <typename T>
		static std::string ToText(T&& value)
		{
			using V = std::decay_t<T>;

			if constexpr (std::is_same_v<V, std::string>)
				return std::forward<T>(value);
			else if constexpr (std::is_convertible_v<V, std::string_view>)
				return std::string(std::string_view(value));
			else if constexpr (std::is_same_v<V, bool>)
				return value ? "True" : "False";
			else if constexpr (std::is_same_v<V, char>)
				return std::string(1, value);
			else if constexpr (std::is_integral_v<V>)
				return std::to_string(value);
			else if constexpr (std::is_floating_point_v<V>)
				return FloatToText(value);
			else if constexpr (std::is_enum_v<V>)
				return Tools::EnumName(value);
			else if constexpr (requires { { value.ToString() } -> std::convertible_to<std::string>; })
				return value.ToString();
			else
				return Tools::GetFullTypeName<V>();
		}

		// C#'s double.ToString() and float.ToString() (.NET Core 3.0 and later, current culture en-US): the shortest digits that
		// read back to the same value, in fixed notation unless the exponent is below -4 or at least 17 (9 for a float), then
		// d[.ddd]E+XX with at least two exponent digits. "-0" keeps its sign; the infinities are the culture's "∞" and "-∞".
		template <std::floating_point F>
		static std::string FloatToText(F value)
		{
			if (std::isnan(value))
				return "NaN";
			if (std::isinf(value))
				return value > 0 ? "\u221E" : "-\u221E";

			char buffer[64];
			const char* scientific = buffer;
			const char* end = std::to_chars(buffer, buffer + sizeof(buffer), std::fabs(value), std::chars_format::scientific).ptr;
			const char* e = std::find(scientific, end, 'e');
			std::string digits(1, scientific[0]);
			if (scientific + 1 < e && scientific[1] == '.')
				digits.append(scientific + 2, e);
			int exponent = 0;
			std::from_chars(e + (e[1] == '+' ? 2 : 1), end, exponent);
			while (digits.size() > 1 && digits.back() == '0')
				digits.pop_back();

			std::string text = std::signbit(value) ? "-" : "";
			constexpr int maxExponent = std::same_as<F, float> ? 9 : 17;
			if (exponent >= maxExponent || exponent < -4)
			{
				text += digits[0];
				if (digits.size() > 1)
					text += "." + digits.substr(1);
				const std::string exponentDigits = std::to_string(std::abs(exponent));
				text += std::string(exponent < 0 ? "E-" : "E+") + (exponentDigits.size() < 2 ? "0" : "") + exponentDigits;
			}
			else if (exponent < 0)
				text += "0." + std::string(static_cast<size_t>(-exponent - 1), '0') + digits;
			else if (static_cast<size_t>(exponent) + 1 >= digits.size())
				text += digits + std::string(static_cast<size_t>(exponent) + 1 - digits.size(), '0');
			else
				text += digits.substr(0, static_cast<size_t>(exponent) + 1) + "." + digits.substr(static_cast<size_t>(exponent) + 1);
			return text;
		}

	private:
		// A delivery failure to the Logger; with none, to the console, as C#'s (C# 547bd50). A Logger that throws: the caller prints.
		template <typename... Args>
		static void Log(State& state, const std::exception& exception, Args&&... args)
		{
			std::lock_guard<std::mutex> lock(state.LoggerMutex);
			if (state.Logger == nullptr)
				std::cout << Tools::GetTypeName(typeid(exception)) << ": " << exception.what() << std::endl;
			else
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
				try { Log(state, exception, std::string(exception.what())); }
				catch (...) { std::cout << Tools::GetTypeName(typeid(exception)) << ": " << exception.what() << std::endl; }
			}
		}

	public:
		// The bytes of the UTF-8 sequence its lead byte starts; 1 for a byte that starts none.
		static size_t SequenceLength(unsigned char lead)
		{
			return lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
		}

		// C#'s string.Length of UTF-8 text: one UTF-16 code unit per character, two for one past U+FFFF.
		static int32_t Utf16Length(std::string_view text)
		{
			int32_t length = 0;
			for (size_t i = 0; i < text.size(); i += SequenceLength(static_cast<unsigned char>(text[i])))
				length += SequenceLength(static_cast<unsigned char>(text[i])) == 4 ? 2 : 1;
			return length;
		}

		// C#'s split of an item longer than one message: MaxMessageLength UTF-16 code units a piece, the last piece the rest.
		// Whole characters only: one past U+FFFF that would straddle the limit opens the next piece (C# would split its
		// surrogate pair, which UTF-8 cannot carry).
		static std::vector<std::string> Split(std::string_view item)
		{
			std::vector<std::string> pieces;
			size_t index = 0;
			while (index < item.size())
			{
				size_t end = index;
				int32_t units = 0;
				while (end < item.size())
				{
					const size_t length = SequenceLength(static_cast<unsigned char>(item[end]));
					const int32_t characterUnits = length == 4 ? 2 : 1;
					if (units + characterUnits > MaxMessageLength)
						break;
					units += characterUnits;
					end = std::min(end + length, item.size());
				}
				pieces.emplace_back(item.substr(index, end - index));
				index = end;
			}
			return pieces;
		}

	private:
		static void AppendOrChunk(State& state, const std::string& baseAddress, std::string& builder, const std::string& item)
		{
			// Lengths in UTF-16 code units, as C#'s string.Length.
			// Fits in one message: flush pending if it won't co-pack, then append whole — never split an item that didn't need it.
			const int32_t itemLength = Utf16Length(item);
			if (itemLength <= MaxMessageLength)
			{
				const int32_t sepLen = builder.empty() ? 0 : Utf16Length(Separator);
				if (Utf16Length(builder) + sepLen + itemLength > MaxMessageLength)
					Flush(state, baseAddress, builder);

				if (!builder.empty())
					builder += Separator;
				builder += item;
				return;
			}

			// Item exceeds a single Telegram message: flush pending, then split across N full-sized messages.
			Flush(state, baseAddress, builder);
			const std::vector<std::string> pieces = Split(item);
			for (size_t i = 0; i < pieces.size(); i++)
			{
				builder += pieces[i];
				if (i + 1 < pieces.size())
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
				try { Log(state, exception, text, std::string(exception.what())); }
				catch (...) { std::cout << Tools::GetTypeName(typeid(exception)) << ": " << exception.what() << std::endl; }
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
			{
				// C#'s EnsureSuccessStatusCode: "<code> (<reason phrase>)", or the code alone when it has none.
				const std::string reasonPhrase = GetReasonPhrase(status);
				throw std::runtime_error("Response status code does not indicate success: " + std::to_string(status) + (reasonPhrase.empty() ? "" : " (" + reasonPhrase + ")") + ".");
			}
		}

		// .NET's HttpStatusDescription: the reason phrase EnsureSuccessStatusCode puts in its message; empty for a code it does not name.
		static std::string GetReasonPhrase(long status)
		{
			switch (status)
			{
				case 100: return "Continue";
				case 101: return "Switching Protocols";
				case 102: return "Processing";
				case 103: return "Early Hints";
				case 200: return "OK";
				case 201: return "Created";
				case 202: return "Accepted";
				case 203: return "Non-Authoritative Information";
				case 204: return "No Content";
				case 205: return "Reset Content";
				case 206: return "Partial Content";
				case 207: return "Multi-Status";
				case 208: return "Already Reported";
				case 226: return "IM Used";
				case 300: return "Multiple Choices";
				case 301: return "Moved Permanently";
				case 302: return "Found";
				case 303: return "See Other";
				case 304: return "Not Modified";
				case 305: return "Use Proxy";
				case 307: return "Temporary Redirect";
				case 308: return "Permanent Redirect";
				case 400: return "Bad Request";
				case 401: return "Unauthorized";
				case 402: return "Payment Required";
				case 403: return "Forbidden";
				case 404: return "Not Found";
				case 405: return "Method Not Allowed";
				case 406: return "Not Acceptable";
				case 407: return "Proxy Authentication Required";
				case 408: return "Request Timeout";
				case 409: return "Conflict";
				case 410: return "Gone";
				case 411: return "Length Required";
				case 412: return "Precondition Failed";
				case 413: return "Request Entity Too Large";
				case 414: return "Request-Uri Too Long";
				case 415: return "Unsupported Media Type";
				case 416: return "Requested Range Not Satisfiable";
				case 417: return "Expectation Failed";
				case 421: return "Misdirected Request";
				case 422: return "Unprocessable Entity";
				case 423: return "Locked";
				case 424: return "Failed Dependency";
				case 426: return "Upgrade Required";
				case 428: return "Precondition Required";
				case 429: return "Too Many Requests";
				case 431: return "Request Header Fields Too Large";
				case 451: return "Unavailable For Legal Reasons";
				case 500: return "Internal Server Error";
				case 501: return "Not Implemented";
				case 502: return "Bad Gateway";
				case 503: return "Service Unavailable";
				case 504: return "Gateway Timeout";
				case 505: return "Http Version Not Supported";
				case 506: return "Variant Also Negotiates";
				case 507: return "Insufficient Storage";
				case 508: return "Loop Detected";
				case 510: return "Not Extended";
				case 511: return "Network Authentication Required";
				default: return "";
			}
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
