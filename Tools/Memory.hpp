//BEGIN_FILE HFT/Tools/Memory.hpp
#pragma once

#include "Tools.hpp"
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef MAP_TYPE
#undef MAP_TYPE
#endif

namespace Tools
{
	// General-purpose flock-based named mutex. The lock file is /dev/shm/HFT_Lock_<name>;
	// flock(LOCK_EX) gives cross-process mutual exclusion for the life of the object. The
	// constructor is defined out-of-line below so it can reference Memory::Namespace /
	// Memory::LockInfix (Memory is declared after this class but uses MutexFlock).
	class MutexFlock
	{
		int _fd;
		std::string _path;

	public:
		explicit MutexFlock(const std::string& name);

		~MutexFlock()
		{
			if (_fd != -1)
			{
				flock(_fd, LOCK_UN);
				close(_fd);
			}
		}

		MutexFlock(const MutexFlock&) = delete;
		MutexFlock& operator=(const MutexFlock&) = delete;
	};

	// Page-backed memory region. Two flavours:
	//   * Anonymous    - MAP_PRIVATE | MAP_ANONYMOUS [| MAP_HUGETLB], no file, no name.
	//   * Named shared - backed by /dev/hugepages/HFT_<name> or /dev/shm/HFT_<name>,
	//                    MAP_SHARED [| MAP_HUGETLB], with a flock-refcount + orphan
	//                    reclaim lifecycle so huge pages return to the pool on exit.
	// Huge pages are selected automatically when the requested length >= HugePageLength.
	class Memory
	{
	public:
		// ---- constants (referenced as Tools::Memory::X, as C#'s Memory.X) ----

		// App-owned tag on every NAMED file we create — region files (HFT_<name>) and lock
		// files (HFT_Lock_<name>) — so a startup sweep can tell our segments apart from any
		// other process's in /dev/shm or /dev/hugepages. Anonymous mappings have no file.
		static constexpr int32_t HugePageLength = 2 * 1024 * 1024;   // default x86 huge page
		static constexpr int32_t SmallPageLength = 4 * 1024;
		static constexpr int32_t CacheLine = 64;
		static constexpr std::string_view Namespace = "HFT_";
		static constexpr std::string_view LockInfix = "Lock_";

		// Rounds `length` up to a multiple of `alignment` (which must be a power of two). The
		// single rounding primitive reused by ByteQueue, Protocol, and the factories below.
		// In int64, as C#'s long. Callers that accept arbitrary lengths (AlignLengthForPage) guard the upper bound once, on their cold
		// path, so the add can't overflow.
		[[nodiscard]] ALWAYS_INLINE static int64_t GetAlignedLength(int64_t length, int32_t alignment)
		{
			return (length + alignment - 1) & ~(static_cast<int64_t>(alignment) - 1);
		}

	private:
		int32_t _backingFileDescriptor;   // -1 for anonymous; holds the LOCK_SH of a named region (C#'s _backingFs)

	public:
		uint8_t* Ptr;
		int64_t Length;
		bool Huge;

		// Backing-file identity, kept so Dispose() can reclaim the file (named only).
		std::string Path;   // full path, e.g. /dev/hugepages/HFT_<name>; empty if anonymous
		std::string Name;   // sanitised logical name; keys the MutexFlock (HFT_Lock_<Name>)

		Memory() : _backingFileDescriptor(-1), Ptr(nullptr), Length(0), Huge(false) {}

		// ---- factories ----

		static Memory CreateAnonymous(int64_t length)
		{
			EnsureMLocked();
			bool useHugePages = length >= HugePageLength;
			length = AlignLengthForPage(length, useHugePages);

			int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE;
			if (useHugePages) flags |= MAP_HUGETLB;

			void* ptr = mmap(nullptr, static_cast<size_t>(length), PROT_READ | PROT_WRITE, flags, -1, 0);
			if (ptr == MAP_FAILED)
				throw std::runtime_error("Memory.CreateAnonymous: mmap failed (errno=" + std::to_string(errno) + "). Hugepage region size=" + std::to_string(length) + " bytes.");

			Memory memory;
			memory.Ptr = static_cast<uint8_t*>(ptr);
			memory.Length = length;
			memory.Huge = useHugePages;
			memory.WarmUp();
			return memory;
		}

		static Memory CreateOrOpenShared(const std::string& name, int64_t length)
		{
			std::string lockName = Tools::Sanitize(name);
			// Region files are HFT_<lockName>; lock files are HFT_Lock_<lockName>. A region
			// whose sanitised name began with the lock infix would collide with a lock-file
			// path (and be skipped forever by the reclaim sweep), so reject it, before any mlock or alignment, as C#.
			if (lockName.rfind(std::string(LockInfix), 0) == 0)
				throw std::invalid_argument("Memory.CreateOrOpenShared: region name must not start with '" + std::string(LockInfix) + "' (reserved): " + name + " (Parameter 'name')");

			EnsureMLocked();
			bool useHugePages = length >= HugePageLength;
			length = AlignLengthForPage(length, useHugePages);

			std::string fileName = std::string(Namespace) + lockName;
			std::string fullPath = std::string(useHugePages ? "/dev/hugepages/" : "/dev/shm/") + fileName;

			// Drop a stale orphan left by a crashed previous owner so we map a clean inode.
			// Done under its own lock acquisition BEFORE we take `regionLock` below: re-locking
			// the same name within one process via flock would deadlock.
			TryUnlinkIfOrphan(fullPath, lockName);

			// Hold the region lock across open -> LOCK_SH -> mmap so a concurrent reclaim
			// cannot unlink the file between our create and our shared lock (which is what
			// would split two openers onto different inodes).
			MutexFlock regionLock(lockName);

			int fileDescriptor = open(fullPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
			if (fileDescriptor == -1)
				throw std::runtime_error("Memory.CreateOrOpenShared: open " + fullPath + " failed (errno=" + std::to_string(errno) + ")");

			struct stat fileStatus{};
			if (fstat(fileDescriptor, &fileStatus) == -1)
			{
				int error = errno; close(fileDescriptor);
				throw std::runtime_error("Memory.CreateOrOpenShared: fstat " + fullPath + " failed (errno=" + std::to_string(error) + ")");
			}
			// Why only a new file grows: an existing region of another length is another build's layout, and a mapping over it would
			// read every ring and row one offset off, silently (see Spec.md "The ring's channel layout is constant")
			if (fileStatus.st_size != 0 && fileStatus.st_size != static_cast<off_t>(length))
			{
				close(fileDescriptor);
				throw std::runtime_error("Memory.CreateOrOpenShared: " + fullPath + " is " + std::to_string(fileStatus.st_size) + " bytes, this build maps " + std::to_string(length)
					+ "; a region of another build holds the name: stop every process that maps it, delete the file, start again");
			}
			if (fileStatus.st_size == 0)
			{
				if (ftruncate(fileDescriptor, static_cast<off_t>(length)) == -1)
				{
					int error = errno; close(fileDescriptor);
					throw std::runtime_error("Memory.CreateOrOpenShared: ftruncate " + fullPath + " failed (errno=" + std::to_string(error) + ")");
				}
			}

			// LOCK_SH is the refcount the orphan-reclaim protocol relies on; a silent failure
			// would let a concurrent reclaim unlink this live region. Retry on EINTR, fail hard.
			int sharedLockResult;
			do { sharedLockResult = flock(fileDescriptor, LOCK_SH); } while (sharedLockResult == -1 && errno == EINTR);
			if (sharedLockResult == -1)
			{
				int error = errno; close(fileDescriptor);
				throw std::runtime_error("Memory.CreateOrOpenShared: LOCK_SH on " + fullPath + " failed (errno=" + std::to_string(error) + ")");
			}

			int flags = MAP_SHARED | MAP_POPULATE;
			if (useHugePages) flags |= MAP_HUGETLB;

			void* ptr = mmap(nullptr, static_cast<size_t>(length), PROT_READ | PROT_WRITE, flags, fileDescriptor, 0);
			if (ptr == MAP_FAILED)
			{
				// Close the fd, which drops our LOCK_SH, as C#'s catch disposes the FileStream: a leaked shared lock would keep the
				// orphan sweep from ever reclaiming the file
				int error = errno; close(fileDescriptor);
				throw std::runtime_error("Memory.CreateOrOpenShared: mmap " + fullPath + " failed (errno=" + std::to_string(error) + ")");
			}

			Memory memory;
			memory._backingFileDescriptor = fileDescriptor;
			memory.Ptr = static_cast<uint8_t*>(ptr);
			memory.Length = length;
			memory.Huge = useHugePages;
			memory.Path = std::move(fullPath);
			memory.Name = std::move(lockName);
			memory.WarmUp();
			return memory;
		}

		// ---- lifecycle ----

		// Faults every page in (and pins it to the local NUMA node) to keep the runtime
		// jitter-free. MADV_POPULATE_WRITE does it in one syscall; the fallback strides
		// one touch per page.
		void WarmUp()
		{
			if (Ptr == nullptr || Ptr == MAP_FAILED) return;

			if (madvise(Ptr, static_cast<size_t>(Length), MADV_POPULATE_WRITE) == 0)
				return;

			size_t stride = static_cast<size_t>(Huge ? HugePageLength : SmallPageLength);
			for (size_t offset = 0; offset < static_cast<size_t>(Length); offset += stride)
			{
				std::atomic_ref<int> atomicValue(*reinterpret_cast<int*>(Ptr + offset));
				int expected = atomicValue.load(std::memory_order_relaxed);
				while (!atomicValue.compare_exchange_weak(expected, expected, std::memory_order_release, std::memory_order_relaxed))
					continue;
			}
		}

		void Clear()
		{
			if (Ptr != nullptr && Ptr != MAP_FAILED)
				std::memset(Ptr, 0, static_cast<size_t>(Length));
		}

		// Releases this process's mapping and, for named regions, attempts to reclaim the
		// backing file. The reclaim is gated by an exclusive-lock probe, so only the LAST
		// holder unlinks; unlinking is what returns huge pages to the pool (munmap alone
		// never does, because the inode keeps the pages pinned).
		void Dispose()
		{
			if (Ptr == nullptr && _backingFileDescriptor == -1 && Path.empty())
				return;

			// Grab identity locally and blank the members so a second Dispose() is a no-op.
			std::string path;
			std::string name;
			path.swap(Path);
			name.swap(Name);

			// Drop our own mapping and our LOCK_SH. Closing the fd releases the shared lock,
			// and this MUST happen before the LOCK_EX probe: flock treats separate open
			// descriptions independently even within one process, so our own LOCK_SH would
			// otherwise block our own exclusive probe.
			if (Ptr && Ptr != MAP_FAILED) munmap(Ptr, static_cast<size_t>(Length));
			if (_backingFileDescriptor != -1) close(_backingFileDescriptor);
			Ptr = nullptr; _backingFileDescriptor = -1; Length = 0;

			if (path.empty()) return;   // anonymous -> nothing to reclaim

			// Best-effort: TryUnlinkIfOrphan takes the region lock (can throw via MutexFlock)
			// and only the last user wins the probe. Dispose() runs from the destructor, so
			// it must never throw.
			try
			{
				TryUnlinkIfOrphan(path, name);
			}
			catch (...)
			{
				// Swallow: reclaim is best-effort, the startup sweep is the backstop.
			}
		}

		~Memory() { Dispose(); }

		Memory(const Memory&) = delete;
		Memory& operator=(const Memory&) = delete;

		Memory(Memory&& other) noexcept
			: _backingFileDescriptor(other._backingFileDescriptor), Ptr(other.Ptr), Length(other.Length), Huge(other.Huge),
			  Path(std::move(other.Path)), Name(std::move(other.Name))
		{
			other._backingFileDescriptor = -1;
			other.Ptr = nullptr;
			other.Length = 0;
			other.Huge = false;
			other.Path.clear();
			other.Name.clear();
		}

		Memory& operator=(Memory&& other) noexcept
		{
			if (this != &other)
			{
				Dispose();
				_backingFileDescriptor = other._backingFileDescriptor;
				Ptr = other.Ptr;
				Length = other.Length;
				Huge = other.Huge;
				Path = std::move(other.Path);
				Name = std::move(other.Name);
				other._backingFileDescriptor = -1;
				other.Ptr = nullptr;
				other.Length = 0;
				other.Huge = false;
				other.Path.clear();
				other.Name.clear();
			}
			return *this;
		}

		// ---- naming + reclaim ----

		// Crash backstop. A process that dies without running Dispose() leaves its backing
		// file in place; the inode pins its pages out of the pool indefinitely. Call this
		// ONCE on startup, BEFORE opening any shared memory, to unlink every orphan no live
		// process still holds, across both the huge-page and small-page mounts. `prefix`
		// restricts the sweep to this app's region files (defaults to the HFT_ namespace).
		static void ReclaimOrphans(std::string_view prefix = Namespace)
		{
			ReclaimOrphansIn("/dev/hugepages", prefix);
			ReclaimOrphansIn("/dev/shm", prefix);
		}

	private:
		// Pins all current + future pages once per process. std::call_once makes the first
		// call win race-free and re-runs only if it threw, as C#'s run-once guard.
		// An unpinned process takes page faults of several ms on its hot path: a misconfigured memlock limit must stop it.
		static void EnsureMLocked()
		{
			static std::once_flag s_mlockOnce;
			std::call_once(s_mlockOnce, []()
			{
				if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
					throw std::logic_error("mlockall failed (errno=" + std::to_string(errno) + "). Check ulimits.");
				std::cout << "Tools.Memory: mlockall success." << std::endl;
			});
		}

		// Unlink `path` iff no process still maps the region — the inode is what pins the
		// pages, so unlink is what returns them to the pool. A file is an orphan iff we can
		// take LOCK_EX on it: every live mapper holds LOCK_SH for the life of its mapping,
		// so an exclusive lock proves there are no mappers. The MutexFlock serialises us
		// against a concurrent CreateOrOpenShared of the same name. Returns true iff this
		// call unlinked the file.
		static bool TryUnlinkIfOrphan(const std::string& path, const std::string& lockName)
		{
			MutexFlock regionLock(lockName);

			int fileDescriptor = open(path.c_str(), O_RDWR | O_CLOEXEC);
			if (fileDescriptor == -1)
				return false;   // already gone, or not openable -> nothing to reclaim

			bool unlinked = false;
			if (flock(fileDescriptor, LOCK_EX | LOCK_NB) == 0)   // no LOCK_SH holders -> no live mappers
			{
				unlink(path.c_str());                            // inode dropped -> pages return to pool
				flock(fileDescriptor, LOCK_UN);
				unlinked = true;
			}
			close(fileDescriptor);
			return unlinked;
		}

		// C#'s AlignLengthForPage. Cold path (region allocation): validate the caller-supplied length here — once —
		// so the rounded result always fits int64 and GetAlignedLength stays branchless.
		// Huge regions round to a whole 2 MB page, small regions to a cache line.
		static int64_t AlignLengthForPage(int64_t length, bool useHugePages)
		{
			int32_t alignment = useHugePages ? HugePageLength : CacheLine;
			if (length <= 0 || length > INT64_MAX - alignment)
				throw std::out_of_range("Specified argument was out of the range of valid values. (Parameter 'length')");
			return GetAlignedLength(length, alignment);
		}

		// Sweep one directory: probe-and-unlink every orphan whose name matches `prefix`.
		// Skips the lock files (HFT_Lock_*) — they must never be unlinked out from under a
		// live region's lock.
		static bool IsDirectory(const std::string& directory, const struct dirent& entry)
		{
			if (entry.d_type != DT_UNKNOWN)
				return entry.d_type == DT_DIR;
			struct stat status{};
			return stat((directory + "/" + entry.d_name).c_str(), &status) == 0 && S_ISDIR(status.st_mode);
		}

		static void ReclaimOrphansIn(const std::string& directory, std::string_view prefix)
		{
			DIR* directoryStream = opendir(directory.c_str());
			if (directoryStream == nullptr) return;

			std::string lockPrefix = std::string(Namespace) + std::string(LockInfix); // "HFT_Lock_"
			std::string namespacePrefix = std::string(Namespace);                      // "HFT_"
			std::string prefixString(prefix);

			struct dirent* entry;
			while ((entry = readdir(directoryStream)) != nullptr)
			{
				std::string fileName = entry->d_name;
				if (fileName == "." || fileName == "..") continue;
				if (IsDirectory(directory, *entry)) continue;                     // as C#'s Directory.EnumerateFiles, which skips only directories
				if (fileName.rfind(lockPrefix, 0) == 0) continue;                 // never our own locks
				if (!prefixString.empty() && fileName.rfind(prefixString, 0) != 0) continue;
				if (fileName.rfind(namespacePrefix, 0) != 0) continue;            // only HFT_ region files

				// Region file is Namespace + lockName, so strip the namespace to recover the
				// lock key CreateOrOpenShared / Dispose use for this region.
				std::string lockName = fileName.substr(namespacePrefix.size());
				try
				{
					TryUnlinkIfOrphan(directory + "/" + fileName, lockName);
				}
				catch (...)
				{
					continue;   // could not lock/inspect; skip and keep sweeping
				}
			}

			closedir(directoryStream);
		}
	};

	// Defined out-of-line so it can reference Memory::Namespace / Memory::LockInfix (Memory
	// is declared after MutexFlock but depends on it). Lock file: /dev/shm/HFT_Lock_<name>.
	inline MutexFlock::MutexFlock(const std::string& name) : _fd(-1)
	{
		_path = std::string("/dev/shm/") + std::string(Memory::Namespace) + std::string(Memory::LockInfix) + name;
		_fd = open(_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
		if (_fd == -1)
			throw std::runtime_error("MutexFlock: open " + _path + " failed (errno=" + std::to_string(errno) + ")");

		int lockResult;
		do { lockResult = flock(_fd, LOCK_EX); } while (lockResult == -1 && errno == EINTR);
		if (lockResult == -1)
		{
			int error = errno;
			close(_fd);
			throw std::runtime_error("MutexFlock: LOCK_EX on " + _path + " failed (errno=" + std::to_string(error) + ")");
		}
	}
}
//END_FILE HFT/Tools/Memory.hpp
