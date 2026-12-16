#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <typeinfo>
#include <variant>
#include <vector>

#include "BlockingQueue.hpp"
#include "Json.hpp"
#include "LowLatency.hpp"
#include "Tools.hpp"

#include "Context.hpp"
#include "Instrument.hpp" // Data::Header<T>
#include "Order.hpp"      // Execution::OrderRejected
#include "Socket.hpp"

namespace Provider
{
	enum class AlertType : uint8_t
	{
		Exception = 0,
		OrderRejected = 1,
		ExchangeDead = 2,   // exchange disconnect
		InstrumentDead = 3, // no new data for instrument
		OrderDead = 4,      // order not acked within 1 second
	};

	struct Alert
	{
		Data::Header<AlertType> Header;
		Tools::Timestamp Timestamp; // Tools::Clock::UtcNow() (C#'s Clock.Now) at construction, on the raising thread

		// OrderRejected only; resolved by AlertManager (header path), carried on the wire as String64.
		std::string Symbol;

		// Typed payload (C#'s boxed `object?`). std::monostate = no object (message-only).
		// Each non-monostate alternative must be POD so its bytes go on the wire verbatim.
		std::variant<std::monostate, Execution::OrderRejected> Object;

		std::string Message;

		// C#'s Object holding the Exception. Held outside the wire/JSON layout, and rendered by ToBytes on the alert thread, as
		// C# renders exception.ToString() there. From inside the handler that caught it the live exception is held
		// (std::current_exception(): a refcount bump, no copy or slicing); from anywhere else its type, its what() and what it
		// nests are held, since a reference cannot be kept. Null and empty on other alerts.
		std::exception_ptr Exception;
		const std::type_info* ExceptionType = nullptr;
		std::string ExceptionWhat;
		std::exception_ptr InnerException;
		std::source_location Location;

		Alert() = default;

		// Message-only (e.g. pre-resolved text alerts).
		Alert(AlertType type, std::string message)
			: Header(type), Timestamp(Tools::Clock::UtcNow()), Object(std::monostate{}), Message(std::move(message)) {}

		// Object + message.
		template <typename T> requires Tools::PlainOldData<T>
		Alert(AlertType type, const T& object, std::string message)
			: Header(type), Timestamp(Tools::Clock::UtcNow()), Object(object), Message(std::move(message)) {}

		// Deferred-exception alert: its text is rendered by ToBytes from Exception + Location.
		Alert(std::exception_ptr exception, std::source_location location)
			: Header(AlertType::Exception), Timestamp(Tools::Clock::UtcNow()), Object(std::monostate{}),
			  Exception(std::move(exception)), Location(location) {}

		// Deferred-exception alert from outside the handler: its text is rendered by ToBytes from what is copied here.
		Alert(const std::exception& exception, std::source_location location)
			: Header(AlertType::Exception), Timestamp(Tools::Clock::UtcNow()), Object(std::monostate{}),
			  ExceptionType(&typeid(exception)), ExceptionWhat(exception.what()), Location(location)
		{
			if (const std::nested_exception* nested = dynamic_cast<const std::nested_exception*>(&exception))
				InnerException = nested->nested_ptr();
		}

		// ToString()/JSON includes Object (glaze writes the active alternative). An empty Symbol, a monostate Object and an
		// empty Message are C#'s nulls, so they are left out (an exception alert's Message is null in C#). On the wire it's the raw struct bytes
		// instead — the two representations are independent.
		struct glaze
		{
			using T = Alert;
			static constexpr auto value = glz::object(
				"Header", &T::Header,
				"Timestamp", &T::Timestamp,
				"Symbol", Tools::OmitEmpty<&T::Symbol>,
				"Object", Tools::OmitEmpty<&T::Object>,
				"Message", Tools::OmitEmpty<&T::Message>
			);
		};

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		// Wire: Header | Timestamp | [OrderRejected | String64 Symbol] | ASCII Message. Must match C# Alert.FromBytes/ToBytes
		// byte for byte: Logging and the GUI parse it.
		static Alert FromBytes(std::span<const uint8_t> rsrc)
		{
			Alert alert;
			Read(rsrc, alert.Header);
			Read(rsrc, alert.Timestamp);
			switch (alert.Header.Type)
			{
				case AlertType::OrderRejected:
				{
					Execution::OrderRejected orderRejected;
					Read(rsrc, orderRejected);
					alert.Object = orderRejected;
					Tools::String64 symbol;
					Read(rsrc, symbol);
					alert.Symbol = symbol.ToString();
					break;
				}
				default:
					break;
			}
			alert.Message = AsciiGetString(rsrc);
			return alert;
		}

		// Returns the bytes written; the Message is truncated to fit.
		int32_t ToBytes(std::span<uint8_t> dst) const
		{
			const size_t capacity = dst.size();
			Write(dst, Header);
			Write(dst, Timestamp);
			std::string message = Message;
			switch (Header.Type)
			{
				case AlertType::OrderRejected:
					if (const Execution::OrderRejected* orderRejected = std::get_if<Execution::OrderRejected>(&Object))
					{
						Write(dst, *orderRejected);
						Tools::String64 symbol(Symbol);
						Write(dst, symbol);
					}
					break;
				case AlertType::Exception:
					if (Exception)
						message = FormatException(Exception, Location); // rendered here, on the alert thread, not at OnException on the caller's
					else if (ExceptionType != nullptr)
						message = FormatException(*ExceptionType, ExceptionWhat, InnerException, Location);
					break;
				default:
					break;
			}
			if (!message.empty())
				dst = dst.subspan(AsciiGetBytes(message, dst));
			return static_cast<int32_t>(capacity - dst.size());
		}

	private:
		// MemoryMarshal.Read/Write: the span must hold the whole value, else ArgumentOutOfRangeException.
		template <typename T>
		static void Read(std::span<const uint8_t>& rsrc, T& value)
		{
			if (rsrc.size() < sizeof(T))
				throw std::out_of_range("Alert.FromBytes: " + std::to_string(rsrc.size()) + " bytes left, " + std::to_string(sizeof(T)) + " needed");
			std::memcpy(&value, rsrc.data(), sizeof(T));
			rsrc = rsrc.subspan(sizeof(T));
		}

		template <typename T>
		static void Write(std::span<uint8_t>& dst, const T& value)
		{
			if (dst.size() < sizeof(T))
				throw std::out_of_range("Alert.ToBytes: " + std::to_string(dst.size()) + " bytes left, " + std::to_string(sizeof(T)) + " needed");
			std::memcpy(dst.data(), &value, sizeof(T));
			dst = dst.subspan(sizeof(T));
		}

		// Encoding.ASCII.GetString: a byte above 0x7F becomes '?'.
		static std::string AsciiGetString(std::span<const uint8_t> rsrc)
		{
			std::string text(rsrc.size(), '\0');
			for (size_t i = 0; i < rsrc.size(); i++)
				text[i] = rsrc[i] <= 0x7F ? static_cast<char>(rsrc[i]) : '?';
			return text;
		}

		// Encoding.ASCII.GetBytes of message.AsSpan(0, Math.Min(message.Length, dst.Length)), on the UTF-8 text: one byte
		// per UTF-16 code unit of C#'s string, so a non-ASCII character is one '?' and one above U+FFFF (a surrogate pair)
		// two. Returns the bytes written.
		static size_t AsciiGetBytes(std::string_view message, std::span<uint8_t> dst)
		{
			size_t written = 0;
			auto put = [&](uint8_t byte)
			{
				if (written < dst.size())
					dst[written++] = byte;
			};
			for (size_t i = 0; i < message.size() && written < dst.size();)
			{
				const uint8_t lead = static_cast<uint8_t>(message[i]);
				size_t length = 1;
				if (lead >= 0xC0 && lead <= 0xDF)
					length = 2;
				else if (lead >= 0xE0 && lead <= 0xEF)
					length = 3;
				else if (lead >= 0xF0 && lead <= 0xF7)
					length = 4;
				// A truncated or malformed sequence stops at the first byte that does not continue it, as a decoder does.
				size_t taken = 1;
				while (taken < length && i + taken < message.size() && (static_cast<uint8_t>(message[i + taken]) & 0xC0) == 0x80)
					taken++;
				if (lead <= 0x7F)
					put(lead);
				else if (length == 4 && taken == 4)
				{
					put('?');
					put('?');
				}
				else
					put('?');
				i += taken;
			}
			return written;
		}

		// C#'s exception.ToString() as near as C++ has it: "<Type>: <what>", each nested exception after "\n ---> " and closed by
		// "\n   --- End of inner exception stack trace ---", then the one frame C++ knows, the caller's, as a .NET stack line.
		// The type is C++'s (std::runtime_error is "runtime_error"), and there is no stack trace beyond that frame.
		static std::string FormatException(std::exception_ptr exception, const std::source_location& location)
		{
			std::string out;
			AppendException(out, std::move(exception));
			AppendLocation(out, location);
			return out;
		}

		static std::string FormatException(const std::type_info& type, std::string_view what, std::exception_ptr innerException, const std::source_location& location)
		{
			std::string out;
			AppendException(out, type, what, std::move(innerException));
			AppendLocation(out, location);
			return out;
		}

		static void AppendLocation(std::string& out, const std::source_location& location)
		{
			out += "\n   at ";
			out += location.function_name();
			out += " in ";
			out += location.file_name();
			out += ":line ";
			out += std::to_string(location.line());
		}

		static void AppendException(std::string& out, std::exception_ptr exception)
		{
			try
			{
				std::rethrow_exception(std::move(exception));
			}
			catch (const std::exception& e)
			{
				const std::nested_exception* nested = dynamic_cast<const std::nested_exception*>(&e);
				AppendException(out, typeid(e), e.what(), nested != nullptr ? nested->nested_ptr() : nullptr);
			}
			catch (...)
			{
				out += "<non-std exception>";
			}
		}

		static void AppendException(std::string& out, const std::type_info& type, std::string_view what, std::exception_ptr innerException)
		{
			out += Tools::GetTypeName(type);
			if (!what.empty())
			{
				out += ": ";
				out += what;
			}
			if (innerException)
			{
				out += "\n ---> ";
				AppendException(out, std::move(innerException));
				out += "\n   --- End of inner exception stack trace ---";
			}
		}
	};

	class AlertManager
	{
	public:
		const std::string MachineName;
		Provider::Context& Context;

	private:
		static constexpr std::chrono::seconds DisposeJoinTimeout{5};

		// Everything the alert thread touches. The thread holds it too, so a thread left running by Dispose's 5-second
		// Join never touches a freed AlertManager.
		struct State
		{
			Provider::Context& Context;
			std::unique_ptr<Socket::ClientSocket> Logger;
			Tools::BlockingQueue<Alert> Queue;
			std::array<uint8_t, 64 * 1024> Buffer{};

			// Join with a limit: the thread signals its exit, Dispose waits for the signal. A thread Dispose gave up
			// on (IsAbandoned) releases the logger itself, after its last Write, never under it.
			std::mutex ExitMutex;
			std::condition_variable ExitCondition;
			bool IsExited = false;
			std::atomic<bool> IsAbandoned{false};

			explicit State(Provider::Context& context) : Context(context) {}
		};

		std::shared_ptr<State> _state;
		std::thread _thread;
		std::atomic<bool> _disposed{false};

	public:
		// Alerts go to Logging as "<directoryPath>.alert" (default: the context's own folder); a second process on the same
		// context needs its own, since Logging holds one connection per name.
		explicit AlertManager(Provider::Context& context, const std::optional<std::filesystem::path>& directoryPath = std::nullopt)
			: MachineName(Tools::MachineName()), Context(context), _state(std::make_shared<State>(context))
		{
			_state->Logger = std::make_unique<Socket::ClientSocket>(
				(directoryPath ? *directoryPath : Context.DirectoryPath).string() + ".alert",
				Context.LoggingServerName,
				std::vector<int32_t>{Socket::SocketChannel::ChannelLength},
				std::vector<int32_t>{Socket::SocketChannel::ChannelLength});
			_state->Logger->Connect();

			// NOTE: C#'s TaskScheduler.UnobservedTaskException hook has no analogue here (no task
			// scheduler); callers invoke OnException()/OnOrderRejected() directly.
			std::shared_ptr<State> state = _state;
			_thread = Tools::LowLatency::StartBackgroundThread("AlertManager", [state]()
			{
				ConsumeLoop(*state);
				bool isAbandoned;
				{
					std::lock_guard<std::mutex> lock(state->ExitMutex);
					state->IsExited = true;
					isAbandoned = state->IsAbandoned.load(std::memory_order_acquire);
				}
				state->ExitCondition.notify_all();
				if (isAbandoned)
				{
					try { state->Logger->Dispose(); } catch (...) { }
				}
			});
		}

		~AlertManager()
		{
			Dispose();
		}

		AlertManager(const AlertManager&) = delete;
		AlertManager& operator=(const AlertManager&) = delete;
		AlertManager(AlertManager&&) = delete;
		AlertManager& operator=(AlertManager&&) = delete;

		// Queues the exception for the alert thread, which renders its text. Called from the catch handler that caught
		// it, the exception is held (a refcount bump); otherwise its type, what() and nested exception are copied, since a
		// reference cannot be kept. Never throws.
		void OnException(const std::exception& exception, std::source_location location = std::source_location::current())
		{
			if (_disposed.load(std::memory_order_acquire))
				return;
			try
			{
				std::exception_ptr current = std::current_exception();
				if (IsSameException(current, exception))
					_state->Queue.Add(Alert(std::move(current), location));
				else
					_state->Queue.Add(Alert(exception, location));
			}
			catch (...)
			{
			}
		}

		void OnOrderRejected(const Execution::OrderRejected& orderRejected, const std::string& message)
		{
			if (_disposed.load(std::memory_order_acquire))
				return;
			try
			{
				_state->Queue.Add(Alert(AlertType::OrderRejected, orderRejected, message));
			}
			catch (...)
			{
			}
		}

		// The rest of the queue is written for at most 5 seconds (C#'s Join(5 s)); a thread still running then is left
		// to end on its own: it stops at its next take and releases the logger when it does.
		void Dispose()
		{
			if (_disposed.exchange(true))
				return;

			_state->Queue.CompleteAdding();

			bool isExited;
			{
				std::unique_lock<std::mutex> lock(_state->ExitMutex);
				isExited = _state->ExitCondition.wait_for(lock, DisposeJoinTimeout, [this] { return _state->IsExited; });
				if (!isExited)
					_state->IsAbandoned.store(true, std::memory_order_release);
			}

			if (isExited)
			{
				if (_thread.joinable())
					_thread.join();
				_state->Logger->Dispose();
			}
			else if (_thread.joinable())
				_thread.detach();
		}

	private:
		// True if `current` is `exception` itself: the caller is in the handler that caught it.
		static bool IsSameException(const std::exception_ptr& current, const std::exception& exception)
		{
			if (!current)
				return false;
			try
			{
				std::rethrow_exception(current);
			}
			catch (const std::exception& caught)
			{
				return &caught == &exception;
			}
			catch (...)
			{
				return false;
			}
		}

		static void ConsumeLoop(State& state)
		{
			try
			{
				Alert alert;
				while (true)
				{
					// C#'s _queue.Dispose() after a Join that timed out: the next take throws and ends the loop.
					if (state.IsAbandoned.load(std::memory_order_acquire))
						throw std::runtime_error("the queue is disposed");
					if (!state.Queue.Take(alert))
						break;

					try
					{
						WriteToSocket(state, alert);
					}
					catch (const std::exception& exception)
					{
						std::cout << "AlertManager.WriteToSocket() failed. Payload:\n"
								  << alert.Message << "\nCause:\n" << exception.what() << std::endl;
					}
					catch (...)   // C#'s catch (Exception) takes every throw; one from a foreign library must not end the thread
					{
						std::cout << "AlertManager.WriteToSocket() failed. Payload:\n"
								  << alert.Message << "\nCause:\nunknown exception" << std::endl;
					}
				}
			}
			catch (const std::exception& exception)
			{
				std::cout << "AlertManager.ConsumeLoop() crashed: " << exception.what() << std::endl;
			}
			catch (...)
			{
				std::cout << "AlertManager.ConsumeLoop() crashed: unknown exception" << std::endl;
			}
		}

		static void WriteToSocket(State& state, Alert alert)
		{
			if (const Execution::OrderRejected* orderRejected = std::get_if<Execution::OrderRejected>(&alert.Object))
				alert.Symbol = GetSymbol(state.Context, orderRejected->OrderHeader.OrderId.InstrumentId());
			const int32_t length = alert.ToBytes(state.Buffer);
			state.Logger->Write(std::span<const uint8_t>(state.Buffer.data(), static_cast<size_t>(length)));
		}

		// Header path, not GetInstrument: no lazy Instrument creation from this thread; a rejection
		// may name an instrument this client never allocated.
		static std::string GetSymbol(Provider::Context& context, int32_t instrumentId)
		{
			try
			{
				int32_t instrumentHeaderId = context.GetInstrumentHeaderIdByInstrumentId(instrumentId).Read();
				return context.GetInstrumentHeader(instrumentHeaderId).GetReadonlyRef().Symbology()->Symbol();
			}
			catch (...)
			{
				return "UnknownSymbol_" + std::to_string(instrumentId);
			}
		}
	};
}
