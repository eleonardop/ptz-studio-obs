// PTZ Studio OBS - medição de desempenho do motor (Linux).
// Mede só as threads do plug-in (a câmera e o controle simulados ficam de fora):
// CPU (tempo de CPU por segundo, % de UM núcleo), despertares de thread por segundo,
// alocações de memória por segundo, pacotes enviados à câmera por segundo e memória residente.
// Os números absolutos são desta máquina; o que vale é a comparação antes/depois.
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../src/core/engine.hpp"
#include "../src/core/joystick.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <new>
#include <set>
#include <sstream>
#include <string>
#include <thread>

using namespace ptz;
using namespace std::chrono_literals;

// ---------------------------------------------------------------- contagem de alocações
static std::atomic<long long> g_allocs{0};
static thread_local bool t_ignore = false;
void *operator new(size_t n)
{
	if (!t_ignore)
		g_allocs.fetch_add(1, std::memory_order_relaxed);
	void *p = std::malloc(n ? n : 1);
	if (!p)
		throw std::bad_alloc();
	return p;
}
void operator delete(void *p) noexcept
{
	std::free(p);
}
void operator delete(void *p, size_t) noexcept
{
	std::free(p);
}

// ---------------------------------------------------------------- threads que NÃO são do plug-in
static std::mutex g_exMu;
static std::set<long> g_excluded;
static long gettid_()
{
	return (long)syscall(SYS_gettid);
}
static void excludeMe()
{
	t_ignore = true;
	std::lock_guard<std::mutex> g(g_exMu);
	g_excluded.insert(gettid_());
}

// ---------------------------------------------------------------- controle simulado
static std::atomic<bool> g_joyConnected{false};
static std::atomic<double> g_joyX{0};
namespace ptz {
class FakeJoy final : public Joystick {
public:
	void setWindow(void *) override {}
	void setPreferred(const std::string &) override {}
	bool poll(InputSnapshot &s) override
	{
		if (!g_joyConnected)
			return false;
		s.buttons.assign(12, false);
		s.axes = {0.5 + 0.5 * g_joyX.load(), 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5};
		s.pov = -1;
		return true;
	}
	bool connected() const override { return g_joyConnected; }
	std::string name() const override { return "Controller (GameSir Nova 2 Lite simulado)"; }
	std::vector<std::string> deviceNames() override
	{
		return g_joyConnected ? std::vector<std::string>{name()} : std::vector<std::string>{};
	}
	void shutdown() override {}
};
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<FakeJoy>();
}
} // namespace ptz

// ---------------------------------------------------------------- câmera simulada
struct FakeCam {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true};
	std::atomic<long long> rx{0};
	explicit FakeCam(int port)
	{
		fd = ::socket(AF_INET, SOCK_DGRAM, 0);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		::bind(fd, (sockaddr *)&a, sizeof a);
		th = std::thread([this] {
			excludeMe();
			while (run) {
				pollfd p{fd, POLLIN, 0};
				if (::poll(&p, 1, 100) <= 0)
					continue;
				uint8_t b[512];
				sockaddr_in from{};
				socklen_t l = sizeof from;
				auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&from, &l);
				if (n <= 0)
					continue;
				rx++;
				auto send = [&](std::initializer_list<uint8_t> v) {
					uint8_t o[16];
					int i = 0;
					for (auto x : v)
						o[i++] = x;
					::sendto(fd, o, i, 0, (sockaddr *)&from, l);
				};
				if (n > 3 && b[1] == 0x09) {
					if (b[3] == 0x47)
						send({0x90, 0x50, 0x01, 0x00, 0x00, 0x00, 0xFF});
					else if (b[3] == 0xA1)
						send({0x90, 0x50, 0x00, 0x00, 0x08, 0x00, 0xFF});
					else
						send({0x90, 0x50, 0, 1, 5, 0x10, 0, 1, 2, 0xFF});
				} else {
					send({0x90, 0x41, 0xFF});
					send({0x90, 0x51, 0xFF});
				}
			}
		});
	}
	~FakeCam()
	{
		run = false;
		th.join();
		::close(fd);
	}
};

// ---------------------------------------------------------------- leitura do /proc
struct ThreadSample {
	long long cpuNs = 0;
	long long wakeups = 0;
	std::string name;
};
static bool g_detail = false;
static std::map<long, ThreadSample> sampleThreads()
{
	std::map<long, ThreadSample> m;
	t_ignore = true;
	DIR *d = opendir("/proc/self/task");
	if (!d)
		return m;
	while (auto *e = readdir(d)) {
		if (e->d_name[0] == '.')
			continue;
		long tid = std::atol(e->d_name);
		ThreadSample s;
		std::ifstream ss(std::string("/proc/self/task/") + e->d_name + "/schedstat");
		ss >> s.cpuNs;
		std::ifstream cm(std::string("/proc/self/task/") + e->d_name + "/comm");
		std::getline(cm, s.name);
		std::ifstream st(std::string("/proc/self/task/") + e->d_name + "/status");
		std::string line;
		while (std::getline(st, line))
			if (line.rfind("voluntary_ctxt_switches:", 0) == 0)
				s.wakeups += std::atoll(line.c_str() + 24);
			else if (line.rfind("nonvoluntary_ctxt_switches:", 0) == 0)
				s.wakeups += std::atoll(line.c_str() + 27);
		m[tid] = s;
	}
	closedir(d);
	return m;
}
static double rssMb()
{
	std::ifstream st("/proc/self/status");
	std::string line;
	while (std::getline(st, line))
		if (line.rfind("VmRSS:", 0) == 0)
			return std::atof(line.c_str() + 6) / 1024.0;
	return 0;
}

struct Result {
	const char *name;
	double cpuPct, wakeups, allocs, packets, rss;
	int threads;
};

template <class F> static Result measure(const char *name, FakeCam *cam, double seconds, F during)
{
	auto a = sampleThreads();
	long long al0 = g_allocs.load();
	long long rx0 = cam ? cam->rx.load() : 0;
	auto t0 = std::chrono::steady_clock::now();
	auto end = t0 + std::chrono::duration<double>(seconds);
	while (std::chrono::steady_clock::now() < end) {
		during(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		std::this_thread::sleep_for(50ms);
	}
	double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	auto b = sampleThreads();
	long long al1 = g_allocs.load();
	Result r{name, 0, 0, 0, 0, rssMb(), 0};
	long self = gettid_();
	std::lock_guard<std::mutex> g(g_exMu);
	for (auto &kv : b) {
		if (kv.first == self || g_excluded.count(kv.first))
			continue;
		ThreadSample s0 = a.count(kv.first) ? a[kv.first] : ThreadSample{};
		r.cpuPct += (kv.second.cpuNs - s0.cpuNs) / 1e9 / el * 100.0;
		r.wakeups += (kv.second.wakeups - s0.wakeups) / el;
		if (g_detail)
			std::printf("   [%s] %-18s CPU %.3f%%  despertares/s %.1f\n", name, kv.second.name.c_str(),
				    (kv.second.cpuNs - s0.cpuNs) / 1e9 / el * 100.0, (kv.second.wakeups - s0.wakeups) / el);
		r.threads++;
	}
	r.allocs = (al1 - al0) / el;
	r.packets = cam ? (cam->rx.load() - rx0) / el : 0;
	return r;
}

int main(int argc, char **argv)
{
	excludeMe();
	double secs = argc > 1 ? std::atof(argv[1]) : 10.0;
	g_detail = argc > 2 && std::string(argv[2]) == "detalhe";
	std::vector<Result> out;
	auto settingsFor = [](int port) {
		Settings s = Settings::createDefault();
		s.cameras[0].ip = "127.0.0.1";
		s.cameras[0].port = port;
		return s;
	};

	{
		g_joyConnected = false;
		Engine e;
		e.start(settingsFor(15399), nullptr); // ninguém escuta nesta porta
		// ~7 s até declarar a câmera desconectada + 5,5 s de reforço da parada de segurança
		std::this_thread::sleep_for(15s);
		out.push_back(measure("Motor ligado, câmera não responde, sem controle", nullptr, secs, [](double) {}));
		e.stop();
	}
	{
		FakeCam cam(15360);
		Engine e;
		e.start(settingsFor(15360), nullptr);
		std::this_thread::sleep_for(9s); // passa do reforço da parada feito ao conectar (5,5 s)
		out.push_back(measure("Câmera conectada, parada, sem controle", &cam, secs, [](double) {}));
		g_joyConnected = true;
		std::this_thread::sleep_for(2s);
		out.push_back(measure("Câmera conectada + GameSir em repouso", &cam, secs, [](double) {}));
		out.push_back(measure("PTZ em movimento pelo GameSir", &cam, secs, [](double t) {
			g_joyX = (int(t / 2) % 2 == 0) ? 0.8 : -0.8;
		}));
		g_joyX = 0;
		g_joyConnected = false;
		std::this_thread::sleep_for(6s); // reforço da parada termina
		out.push_back(measure("PTZ em movimento pelas setas do painel", &cam, secs, [&](double t) {
			e.setUiArrow((int(t / 2) % 2 == 0) ? 1 : -1, 0);
		}));
		e.setUiArrow(0, 0);
		e.stop();
	}

	std::printf("\n%-48s %9s %11s %10s %9s %8s %8s\n", "Cenário", "CPU(1núc)", "Despert./s", "Aloc./s",
		    "Pacotes/s", "Threads", "RSS MB");
	for (auto &r : out)
		std::printf("%-48s %8.3f%% %11.0f %10.0f %9.1f %8d %8.1f\n", r.name, r.cpuPct, r.wakeups, r.allocs,
			    r.packets, r.threads, r.rss);
	return 0;
}
