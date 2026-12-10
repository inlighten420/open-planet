// Geodrive Godot client - AGPL-3.0 (see LICENSE)
//
// What this game itself uses, for the overlay: its memory (Windows' private bytes for this process: everything it has
// allocated, Godot and the world's C++ pieces and caches, apart from other programs) and its share of the processor.

#include "process_memory.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#endif

std::string LibraryBuildMark()
{
	std::filesystem::path Library;
#ifdef _WIN32
	HMODULE Module = nullptr;
	wchar_t Path[1024];
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&LibraryBuildMark), &Module))
	{
		const DWORD Length = GetModuleFileNameW(Module, Path, 1024);
		if (Length > 0 && Length < 1024)
		{
			Library = std::filesystem::path(std::wstring(Path, Length));
		}
	}
#else
	Dl_info Info{};
	if (dladdr(reinterpret_cast<const void*>(&LibraryBuildMark), &Info) && Info.dli_fname)
	{
		Library = std::filesystem::path(Info.dli_fname);
	}
#endif
	std::error_code Failed;
	const auto Size = std::filesystem::file_size(Library, Failed);
	if (Library.empty() || Failed)
	{
		return std::string();
	}
	const auto Written = std::filesystem::last_write_time(Library, Failed);
	if (Failed)
	{
		return std::string();
	}
	return std::to_string(Size) + ":" + std::to_string(Written.time_since_epoch().count());
}

double ProcessMemoryBytes()
{
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS_EX Counters{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&Counters), sizeof(Counters)))
	{
		return double(Counters.PrivateUsage);
	}
#endif
	return 0.0;
}

double ProcessCpuPercent()
{
#ifdef _WIN32
	// the processor time this game used since the last call, over the time that passed times the processor's threads
	static double LastBusy = -1.0;
	static std::chrono::steady_clock::time_point LastTime;
	static double LastPercent = 0.0;
	FILETIME Created, Exited, Kernel, User;
	if (!GetProcessTimes(GetCurrentProcess(), &Created, &Exited, &Kernel, &User))
	{
		return 0.0;
	}
	auto Seconds = [](const FILETIME& Time) { return double((uint64_t(Time.dwHighDateTime) << 32) | Time.dwLowDateTime) * 1e-7; };
	const double Busy = Seconds(Kernel) + Seconds(User);
	const auto Now = std::chrono::steady_clock::now();
	if (LastBusy >= 0.0)
	{
		const double Passed = std::chrono::duration<double>(Now - LastTime).count();
		if (Passed < 0.25)
		{
			return LastPercent;	// (too soon to tell: the last reading)
		}
		const double Threads = double(std::max(1u, std::thread::hardware_concurrency()));
		LastPercent = 100.0 * (Busy - LastBusy) / (Passed * Threads);
	}
	LastBusy = Busy;
	LastTime = Now;
	return LastPercent;
#else
	return 0.0;
#endif
}

#ifdef _WIN32
#include <netlistmgr.h>
#pragma comment(lib, "ole32.lib")
#endif

int InternetCostFlags()
{
#ifdef _WIN32
	const HRESULT Init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);	// (S_FALSE / changed mode: COM is already up here)
	DWORD Cost = 0;
	INetworkCostManager* Manager = nullptr;
	if (SUCCEEDED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL, __uuidof(INetworkCostManager),
			reinterpret_cast<void**>(&Manager))) && Manager)
	{
		if (FAILED(Manager->GetCost(&Cost, nullptr)))
		{
			Cost = 0;
		}
		Manager->Release();
	}
	if (SUCCEEDED(Init))
	{
		CoUninitialize();
	}
	return static_cast<int>(Cost);
#else
	return 0;
#endif
}
