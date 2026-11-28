// PTZ Studio OBS - teste do motor contra uma câmera SIMULADA (UDP local).
// Não substitui o teste com a câmera real: só confere a rede, a conexão e o fluxo de comandos.
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../src/core/engine.hpp"
#include "../src/core/net.hpp"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <functional>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

using namespace ptz;
using namespace std::chrono_literals;

static int fails = 0;
#define CHECK(c)                                                          \
	do {                                                              \
		if (!(c)) {                                               \
			fails++;                                          \
			std::printf("  FALHOU linha %d: %s\n", __LINE__, #c); \
		} else                                                    \
			std::printf("  ok: %s\n", #c);                     \
	} while (0)

struct FakeCamera {
	UdpSocket sock;
	std::thread th;
	std::atomic<bool> run{true};
	std::mutex mu;
	std::vector<Bytes> rx;
	std::vector<double> rxAt;
	int port;

	explicit FakeCamera(int p) : port(p)
	{
		std::string err;
		sock.open(err);
		bindTo(p);
		th = std::thread([this] { loop(); });
	}
	~FakeCamera()
	{
		run = false;
		th.join();
	}
	void bindTo(int p);
	void loop()
	{
		while (run) {
			Bytes b;
			std::string from;
			if (!receiveFrom(b, from))
				continue;
			{
				std::lock_guard<std::mutex> g(mu);
				rx.push_back(b);
				rxAt.push_back(monoNow());
			}
			if (b.size() >= 3 && b[1] == 0x09) { // consulta
				if (b[2] == 0x04 && b[3] == 0x47)
					reply({0x90, 0x50, 0x01, 0x00, 0x00, 0x00, 0xFF}); // zoom 0x1000
				else
					reply({0x90, 0x50, 0x00, 0x01, 0x05, 0x10, 0x00, 0x01, 0x02, 0xFF}); // versão
			} else {
				reply({0x90, 0x41, 0xFF});
				reply({0x90, 0x51, 0xFF});
			}
		}
	}
	bool receiveFrom(Bytes &b, std::string &from);
	void reply(const Bytes &b);
	int count(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		int n = 0;
		for (auto &x : rx)
			if (f(x))
				n++;
		return n;
	}
	void clear()
	{
		std::lock_guard<std::mutex> g(mu);
		rx.clear();
		rxAt.clear();
	}
	// tempo (ms) entre t0 e o primeiro pacote que satisfaz f; -1 se não chegou
	double msUntil(double t0, std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (size_t i = 0; i < rx.size(); i++)
			if (rxAt[i] >= t0 && f(rx[i]))
				return (rxAt[i] - t0) * 1000.0;
		return -1;
	}
	int lastPeerPort = 0;
};

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#endif

// acesso ao descritor: o teste usa um socket próprio (POSIX) para escutar numa porta fixa
static int g_fd = -1;
static sockaddr_in g_peer{};
void FakeCamera::bindTo(int p)
{
	g_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(p);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	::bind(g_fd, (sockaddr *)&a, sizeof a);
}
bool FakeCamera::receiveFrom(Bytes &b, std::string &)
{
	pollfd pf{g_fd, POLLIN, 0};
	if (::poll(&pf, 1, 100) <= 0)
		return false;
	uint8_t buf[512];
	socklen_t l = sizeof g_peer;
	auto n = ::recvfrom(g_fd, buf, sizeof buf, 0, (sockaddr *)&g_peer, &l);
	if (n <= 0)
		return false;
	b.assign(buf, buf + n);
	return true;
}
void FakeCamera::reply(const Bytes &b)
{
	::sendto(g_fd, b.data(), b.size(), 0, (sockaddr *)&g_peer, sizeof g_peer);
}

static bool isDrive(const Bytes &b, uint8_t pd)
{
	return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01 && b[6] == pd;
}

int main()
{
	FakeCamera cam(15259);

	std::printf("Pesquisa de porta e protocolo:\n");
	auto res = discovery::probeCamera("127.0.0.1", 1, 300, 15259);
	bool found = false;
	for (auto &r : res)
		if (r.port == 15259 && r.transport == Transport::UdpPuro && r.responded)
			found = true;
	CHECK(found);

	Settings s = Settings::createDefault();
	s.cameras[0].ip = "127.0.0.1";
	s.cameras[0].port = 15259;
	s.joystickEnabled = false;
	Engine e;
	e.start(s, nullptr);
	std::this_thread::sleep_for(1500ms);
	std::printf("Conexão:\n");
	CHECK(e.status().link == LinkState::Conectado);

	std::printf("Seta da tela para a direita:\n");
	cam.clear();
	e.setUiArrow(1, 0);
	std::this_thread::sleep_for(400ms);
	CHECK(cam.count([](const Bytes &b) { return isDrive(b, 0x02); }) >= 2);
	CHECK(cam.count([](const Bytes &b) { return isDrive(b, 0x01); }) == 0);
	e.setUiArrow(0, 0);
	cam.clear();
	std::this_thread::sleep_for(800ms);
	CHECK(cam.count([](const Bytes &b) { return isDrive(b, 0x03) && b[7] == 0x03; }) >= 3); // parada + reforço
	CHECK(cam.count([](const Bytes &b) { return isDrive(b, 0x02); }) == 0);

	std::printf("Zoom lido da câmera:\n");
	std::this_thread::sleep_for(800ms);
	CHECK(e.status().zoomFraction > 0.2 && e.status().zoomFraction < 0.3);

	std::printf("Preset por cena:\n");
	cam.clear();
	e.recallPresetOn(s.cameras[0].id, 5);
	std::this_thread::sleep_for(200ms);
	CHECK(cam.count([](const Bytes &b) { return b.size() == 7 && b[3] == 0x3F && b[4] == 0x02 && b[5] == 5; }) == 1);

	std::printf("Velocidade pelo controle/atalho:\n");
	{
		int before = e.settings()->motion.panTiltSpeedPercent;
		e.takeSettingsDirty();
		e.adjustSpeed(false, 10);
		CHECK(e.settings()->motion.panTiltSpeedPercent == std::min(100, before + 10));
		CHECK(e.takeSettingsDirty()); // a tela fica sabendo para gravar
		e.adjustSpeed(false, 0, 30);
		CHECK(e.settings()->motion.panTiltSpeedPercent == 30);
		e.adjustSpeed(true, 500);
		CHECK(e.settings()->motion.zoomSpeedPercent == 100); // nunca passa de 100
		e.adjustSpeed(true, -500);
		CHECK(e.settings()->motion.zoomSpeedPercent == 1); // nem fica abaixo de 1
		e.adjustSpeed(false, 0, before);
	}

	// ---- o ciclo adaptativo não pode atrasar a partida nem a parada ----
	std::printf("Resposta com o ciclo em repouso (sem controle, ciclo dormindo):\n");
	std::this_thread::sleep_for(7s); // passa do reforço da parada: ciclo no modo mais lento
	double worstStart = 0, worstStop = 0;
	for (int i = 0; i < 5; i++) {
		cam.clear();
		double t0 = monoNow();
		e.setUiArrow(-1, 0);
		std::this_thread::sleep_for(300ms);
		double ms = cam.msUntil(t0, [](const Bytes &b) { return isDrive(b, 0x01); });
		worstStart = std::max(worstStart, ms < 0 ? 9999.0 : ms);
		double t1 = monoNow();
		e.setUiArrow(0, 0);
		std::this_thread::sleep_for(150ms);
		ms = cam.msUntil(t1, [](const Bytes &b) { return isDrive(b, 0x03) && b[7] == 0x03; });
		worstStop = std::max(worstStop, ms < 0 ? 9999.0 : ms);
		std::this_thread::sleep_for(6500ms); // volta ao repouso entre as tentativas
	}
	std::printf("  pior partida: %.1f ms, pior parada: %.1f ms\n", worstStart, worstStop);
	CHECK(worstStart < 40);
	CHECK(worstStop < 40);

	e.stop();

	// ---- câmera desligada / porta fechada: nenhuma thread pode ficar girando ----
	std::printf("Câmera que não responde (porta fechada) não pode consumir CPU:\n");
	{
		Settings off = Settings::createDefault();
		off.cameras[0].ip = "127.0.0.1";
		off.cameras[0].port = 15398; // ninguém escuta
		off.joystickEnabled = false;
		Engine e2;
		e2.start(off, nullptr);
		std::this_thread::sleep_for(3s);
		timespec a{}, b{};
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a);
		auto w0 = std::chrono::steady_clock::now();
		std::this_thread::sleep_for(4s);
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b);
		double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
		double cpu = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
		std::printf("  CPU do processo: %.2f%% de um núcleo\n", cpu / wall * 100);
		CHECK(cpu / wall < 0.05); // antes da correção: ~50%
		e2.stop();
	}

	std::printf("\n%s (%d falha(s))\n", fails ? "FALHOU" : "OK", fails);
	return fails ? 1 : 0;
}
