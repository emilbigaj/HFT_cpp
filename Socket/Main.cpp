
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>
#include <atomic>
#include <chrono>
#include <random>
#include <cstring>
#include <unistd.h>
#include <sys/wait.h>

#include "Socket.hpp"
#include "InProcessSocket.hpp"

using namespace Socket;
using namespace std::chrono_literals;

static const std::string ServerName = "TestServer";
static const int MaxClients = 64;

struct DataPacket
{
	uint64_t Timestamp;
	uint64_t Value;
};

void ClientProcess()
{
	std::random_device rd;
	std::mt19937 gen(rd());
	std::uniform_int_distribution<> dis(1, 10000);

	std::string clientName = "Client_" + std::to_string(getpid());
	
	try
	{
		ClientSocket client(clientName, ServerName, {}, {});
		
		// Random start delay
		std::this_thread::sleep_for(std::chrono::milliseconds(dis(gen) % 1000));
		
		client.Connect();

		// Life duration: 5 to 15 seconds
		auto lifeDuration = std::chrono::seconds(5 + (dis(gen) % 11));
		auto startTime = std::chrono::steady_clock::now();

		while (std::chrono::steady_clock::now() - startTime < lifeDuration)
		{
			DataPacket packet;
			ReadStatus status = client.TryRead(packet);
			
			if (status == ReadStatus::New)
			{
				// Echo back
				client.Write(packet);
			}
			else if (status == ReadStatus::Closed)
			{
				std::cout << clientName << ": Server closed connection." << std::endl;
				break;
			}
			else
			{
				// Wait a bit if nothing to read
				std::this_thread::sleep_for(1ms); // Spin/Yield
			}
		}
		
		client.Close();
		std::cout << clientName << ": Disconnecting normally." << std::endl;
	}
	catch (const std::exception& ex)
	{
		std::cerr << clientName << " Exception: " << ex.what() << std::endl;
	}
}

void WriterThread(ServerSocket* server, std::atomic<bool>* running)
{
	std::mt19937 gen(12345);
	std::uniform_int_distribution<uint64_t> dis;

	while (*running)
	{
		// Broadcast every ms
		auto start = std::chrono::steady_clock::now();
		
		for (int32_t i = 0; i < server->Capacity; ++i)
		{
			DataPacket pkt;
			pkt.Timestamp = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
			pkt.Value = dis(gen);
			
			// This is a bit inefficient if we have many empty slots but Capacity is small enough
			server->Write(i, pkt);
		}
		
		std::this_thread::sleep_until(start + 1ms);
	}
}

void ReaderThread(ServerSocket* server, int32_t clientId, std::atomic<bool>* running)
{
	// Dedication read thread for a client
	// We need to know when the client disconnects to stop this thread.
	// The SocketServer returns ReadStatus::Closed, which we can use.
	
	while (*running)
	{		
		std::span<const uint8_t> readSpan;
		ReadStatus status = server->TryRead(clientId, readSpan);
		
		if (status == ReadStatus::Closed)
		{
			// Client disconnected
			return;
		}
		
		if (status == ReadStatus::New)
		{
		   // We got data. In this test we just consume it.
		   // Maybe print stats occasionally?
		   // const DataPacket* p = reinterpret_cast<const DataPacket*>(readSpan.data());
		   // std::cout << "Server read echo from " << clientId << std::endl;
		}
		else
		{
			std::this_thread::sleep_for(1ms);
		}
	}
}

void ServerProcess(const char* exePath)
{
	try
	{
		std::cout << "Starting Server..." << std::endl;
		ServerSocket server(ServerName, MaxClients);
		std::atomic<bool> running{true};
		std::vector<std::thread> readers(MaxClients); 
		// Note: Using a vector of threads for potential readers.
		// But threads need to be joinable or detached. 
		// If we detach, we can't easily join them on exit. 
		// Better: Launch detached threads in Subscribed callback?
		
		server.ClientAllocated = [&](const ::Socket::SocketHeader& socketHeader)
        {
			std::thread([&, socketHeader]()
			{
				ReaderThread(&server, socketHeader.ClientId, &running);
			}).detach();
		};

		server.Listen();
		
		std::thread writer(WriterThread, &server, &running);
		
		// Client Spawner Logic (Orchestrator part of Server process for simplicity)
		std::thread spawner([&]()
		{
			 std::mt19937 gen(std::random_device{}());
			 std::uniform_int_distribution<> dis(500, 2000); // randomize spawn interval
			 
			 while (running)
			 {
				 // Spawn a client
				 pid_t pid = fork();
				 if (pid == 0)
				 {
					 // Child
					 execl(exePath, exePath, "client", nullptr);
					 exit(1); // Should not reach
				 }
				 else if (pid > 0)
				 {
					 // Parent - clean up zombies periodically?
					 // waitpid(-1, nullptr, WNOHANG);
				 }
				 
				 std::this_thread::sleep_for(std::chrono::milliseconds(dis(gen)));
			 }
		});
		
		// Main Server Loop - Handle cleanup of zombie processes
		while (true)
		{
			 int status;
			 while (waitpid(-1, &status, WNOHANG) > 0)
			 {
				 // Reaped a dead client
			 }
			 std::this_thread::sleep_for(100ms);
		}
		
		running = false;
		writer.join();
		spawner.join();
		server.Stop();
	}
	catch (std::exception& ex)
	{
		std::cerr << "Server Exception: " << ex.what() << std::endl;
	}
}

// InProcessSocket (C# Socket/InProcessSocket.cs): private memory only, so this mode touches no /dev/shm region.
// Writers on several threads, one reader: every value arrives whole, in each writer's order, and none is lost, because a full
// socket makes the writer wait. The reader pauses now and then so the writers do wait.
struct InProcessValue
{
	int64_t Writer = 0;
	int64_t Index = 0;
	int64_t Check = 0;
	uint8_t Fill[40] = {};
};

static bool RunInProcessRace(int32_t capacity, int32_t writerCount, int64_t perWriter, int64_t pauseEvery)
{
	using namespace std::chrono_literals;
	Socket::InProcessSocket<InProcessValue> socket("Test.InProcess", capacity);
	std::atomic<bool> start{ false };
	std::vector<std::thread> writers;
	for (int32_t w = 0; w < writerCount; ++w)
	{
		writers.emplace_back([&, w]()
		{
			while (!start.load())
				std::this_thread::yield();
			for (int64_t i = 0; i < perWriter; ++i)
			{
				InProcessValue value{ w, i, (w + 1) * 1'000'003LL + i };
				std::memset(value.Fill, static_cast<int>(i & 0xFF), sizeof(value.Fill));
				socket.Write(value);
			}
		});
	}

	int64_t torn = 0;
	int64_t outOfOrder = 0;
	int64_t read = 0;
	std::vector<int64_t> last(static_cast<size_t>(writerCount), -1);
	const int64_t total = writerCount * perWriter;
	start.store(true);
	std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + 300s;
	while (read < total && std::chrono::steady_clock::now() < deadline)
	{
		InProcessValue value;
		if (!socket.TryRead(value))
			continue;
		++read;
		if (pauseEvery > 0 && read % pauseEvery == 0)
			std::this_thread::sleep_for(50ms);
		bool isWhole = value.Writer >= 0 && value.Writer < writerCount && value.Check == (value.Writer + 1) * 1'000'003LL + value.Index;
		for (uint8_t b : value.Fill)
			isWhole = isWhole && b == static_cast<uint8_t>(value.Index & 0xFF);
		if (!isWhole)
		{
			++torn;
			continue;
		}
		if (value.Index != last[static_cast<size_t>(value.Writer)] + 1)
			++outOfOrder;
		last[static_cast<size_t>(value.Writer)] = value.Index;
	}
	for (std::thread& writer : writers)
		writer.join();
	InProcessValue extra;
	bool isDrained = !socket.TryRead(extra);

	std::cout << "InProcessSocket capacity " << capacity << ": " << read << " read of " << total << ", torn " << torn
	          << ", out of order or skipped " << outOfOrder << std::endl;
	if (read != total || torn != 0 || outOfOrder != 0 || !isDrained)
	{
		std::cout << "FAIL: InProcessSocket lost, tore or reordered a value" << std::endl;
		return false;
	}
	return true;
}

static int InProcessSocketTests()
{
	{
		Socket::InProcessSocket<InProcessValue> socket("Test.InProcess", 4);
		InProcessValue value;
		if (socket.TryRead(value))
		{
			std::cout << "FAIL: an empty InProcessSocket read a value" << std::endl;
			return 1;
		}
		// Exactly capacity values fit without a reader
		for (int64_t i = 0; i < 4; ++i)
			socket.Write(InProcessValue{ 0, i, i * 7 });
		for (int64_t i = 0; i < 4; ++i)
		{
			if (!socket.TryRead(value) || value.Index != i || value.Check != i * 7)
			{
				std::cout << "FAIL: InProcessSocket order at " << i << std::endl;
				return 1;
			}
		}
		if (socket.TryRead(value))
		{
			std::cout << "FAIL: a drained InProcessSocket read a value" << std::endl;
			return 1;
		}
	}

	// C#'s two runs: a big ring with a reader that pauses, and a 16-value ring
	if (!RunInProcessRace(1024, 3, 2'000'000, 200'000) || !RunInProcessRace(16, 3, 20'000, 0))
		return 1;

	// The empty check: TryRead on a drained socket looks only at the counts (C# measures 0.37 ns).
	{
		Socket::InProcessSocket<InProcessValue> socket("Test.InProcess", 1024);
		const int64_t calls = 200'000'000;
		int64_t found = 0;
		InProcessValue value;
		std::chrono::steady_clock::time_point emptyStart = std::chrono::steady_clock::now();
		for (int64_t i = 0; i < calls; ++i)
			found += socket.TryRead(value) ? 1 : 0;
		double nanoseconds = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - emptyStart).count() / static_cast<double>(calls);
		std::cout << "InProcessSocket: empty TryRead " << nanoseconds << " ns" << std::endl;
		if (found != 0)
		{
			std::cout << "FAIL: an empty InProcessSocket read a value" << std::endl;
			return 1;
		}

		const int64_t pairs = 10'000'000;
		InProcessValue written{ 1, 2, 3 };
		std::chrono::steady_clock::time_point pairStart = std::chrono::steady_clock::now();
		for (int64_t i = 0; i < pairs; ++i)
		{
			socket.Write(written);
			found += socket.TryRead(value) ? 1 : 0;
		}
		nanoseconds = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - pairStart).count() / static_cast<double>(pairs);
		std::cout << "InProcessSocket: one write + read " << nanoseconds << " ns" << std::endl;
		if (found != pairs)
		{
			std::cout << "FAIL: InProcessSocket write + read lost a value" << std::endl;
			return 1;
		}
	}
	std::cout << "InProcessSocket tests passed." << std::endl;
	return 0;
}

int main(int argc, char* argv[])
{
	if (argc > 1 && std::string(argv[1]) == "inprocess")
		return InProcessSocketTests();
	if (argc > 1 && std::string(argv[1]) == "client")
	{
		ClientProcess();
	}
	else
	{
		// Server Mode
		ServerProcess(argv[0]);
	}
	return 0;
}