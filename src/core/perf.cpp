// PTZ Studio OBS - diagnóstico de desempenho
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "perf.hpp"

#include <cstdio>
#include <map>
#include <mutex>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

namespace ptz {
namespace perf {

namespace {
struct Entry {
	double cpu = 0;
	int count = 0;
};
std::mutex g_mu;
std::map<std::string, Entry> g_threads;
double g_ui = 0;
} // namespace

void nameThread(const char *name)
{
#ifdef _WIN32
	using Fn = HRESULT(WINAPI *)(HANDLE, PCWSTR);
	static Fn fn = reinterpret_cast<Fn>(
		reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
	if (!fn)
		return;
	wchar_t w[64];
	int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64);
	if (n > 0)
		fn(GetCurrentThread(), w);
#else
	char b[16];
	std::snprintf(b, sizeof b, "%s", name);
	pthread_setname_np(pthread_self(), b);
#endif
}

double threadCpuSeconds()
{
#ifdef _WIN32
	FILETIME c, e, k, u;
	if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u))
		return 0;
	auto toS = [](const FILETIME &f) {
		return ((unsigned long long)f.dwHighDateTime << 32 | f.dwLowDateTime) / 1e7;
	};
	return toS(k) + toS(u);
#else
	timespec ts{};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

void record(const std::string &name, double cpuSeconds)
{
	std::lock_guard<std::mutex> g(g_mu);
	auto &e = g_threads[name];
	e.cpu += cpuSeconds;
	e.count++;
}

void addUiSeconds(double s)
{
	std::lock_guard<std::mutex> g(g_mu);
	g_ui += s;
}

void reset()
{
	std::lock_guard<std::mutex> g(g_mu);
	g_threads.clear();
	g_ui = 0;
}

std::string report(double up)
{
	std::lock_guard<std::mutex> g(g_mu);
	if (up <= 0)
		up = 1;
	std::string out;
	char b[200];
	double total = g_ui;
	for (auto &kv : g_threads) {
		std::snprintf(b, sizeof b, "  %-20s %8.3f s de CPU (%.4f%% de um núcleo)%s\n", kv.first.c_str(),
			      kv.second.cpu, kv.second.cpu / up * 100.0,
			      kv.second.count > 1 ? " [várias execuções]" : "");
		out += b;
		total += kv.second.cpu;
	}
	std::snprintf(b, sizeof b, "  %-20s %8.3f s de CPU (%.4f%% de um núcleo)\n", "painel (tela do OBS)", g_ui,
		      g_ui / up * 100.0);
	out += b;
	std::snprintf(b, sizeof b, "  TOTAL em %.0f s ligado: %.3f s de CPU = %.4f%% de um núcleo\n", up, total,
		      total / up * 100.0);
	out += b;
	return out;
}

} // namespace perf
} // namespace ptz
