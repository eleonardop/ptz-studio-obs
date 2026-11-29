// PTZ Studio OBS - testes de segurança do rastreamento por IA, das paradas (STOP), da velocidade do preset e do
// teste de recursos, com câmeras, página web e GameSir SIMULADOS (Linux). Vieram da auditoria da v1.2.0: cada
// cenário reproduz um problema encontrado nela e confere a correção da v1.2.1. Os cenários "a..." e "s1" vieram da
// auditoria da v1.2.1 e conferem a correção da v1.2.2; "j1" a "j7" são da v1.2.3 (joystick ativo/desativado) e
// "j8" e "j9" vieram da auditoria da v1.2.3 e conferem a correção da v1.2.4.
// Uso: ./ia-safety-test [cenário]. Compilar SEM src/platform/joystick-dinput.cpp (o GameSir simulado vem daqui).
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../src/core/engine.hpp"
#include "../src/core/features.hpp"
#include "../src/core/joystick.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ptz;
using namespace std::chrono_literals;

// ---------------------------------------------------------------- GameSir simulado
struct JoyState {
	std::atomic<bool> connected{false};
	std::atomic<double> x{0}, y{0};
	std::atomic<double> z{0}; // analógico direito (eixo 4 = zoom no mapeamento padrão)
	std::atomic<int> button{-1}; // botão apertado (-1 = nenhum)
	std::atomic<long long> polls{0};
	std::atomic<int> suspends{0};    // "Joystick desativado": quantas vezes o plug-in soltou o controle
	std::atomic<bool> held{false};   // o plug-in está com o controle aberto (leu desde a última soltura)
};
static JoyState g_js;
namespace ptz {
class AudJoy final : public Joystick {
public:
	void setWindow(void *) override {}
	void setPreferred(const std::string &) override {}
	bool poll(InputSnapshot &s) override
	{
		g_js.polls++;
		if (!g_js.connected)
			return false;
		g_js.held = true;
		s.buttons.assign(12, false);
		int b = g_js.button.load();
		if (b >= 0 && b < 12)
			s.buttons[b] = true;
		s.axes = {0.5 + 0.5 * g_js.x.load(), 0.5 - 0.5 * g_js.y.load(), 0.5, 0.5, 0.5 - 0.5 * g_js.z.load(), 0.5, 0.5, 0.5};
		s.pov = -1;
		return true;
	}
	bool connected() const override { return g_js.connected; }
	std::string name() const override { return "GameSir simulado"; }
	std::vector<std::string> deviceNames() override { return {}; }
	void shutdown() override {}
	void suspend() override
	{
		g_js.suspends++;
		g_js.held = false;
	}
};
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<AudJoy>();
}
} // namespace ptz

// ---------------------------------------------------------------- câmera simulada
enum class Trk { Nenhum, F54, FA3, AceitaTudo, F54SoLiga };
enum class Spd { Nenhum, F0601, Sony };

struct Pkt {
	double t;
	Bytes b;
	bool trackingAtRx; // a câmera estava rastreando quando o pacote chegou
};

struct Cam {
	int fd = -1;
	int port = 0;
	std::thread th;
	std::atomic<bool> run{true};
	std::atomic<bool> drop{false};        // rede fora: nada entra nem sai
	std::atomic<int> replyDelayMs{0};     // atraso de TODAS as respostas
	std::atomic<int> bufferSlots{0};      // >0: só N comandos em execução por vez; o resto recebe erro 03
	std::atomic<int> cmdExecMs{0};        // tempo que cada comando ocupa o buffer
	std::atomic<bool> aiMoves{true};      // rastreando: a câmera se move sozinha
	std::atomic<bool> keepLog{true};
	std::atomic<bool> silentUnknownInq{false}; // consulta desconhecida: não responde nada
	Trk track;
	Spd speed;
	bool positionInquiry;
	std::mutex mu;
	double pan = 0, tilt = 0, tp = 0, tt = 0, rate = 0;
	int zoom = 0x1000;
	int grade = 12, gradeSony[256];
	bool tracking = false;
	int driveP = 0, driveT = 0; // velocidade do comando contínuo em curso
	std::vector<Pkt> rx;
	struct Later {
		double at;
		Bytes d;
		sockaddr_in to;
	};
	std::deque<Later> later;
	std::deque<double> busyUntil;
	// contadores (para os testes longos: o log pode ficar desligado)
	std::atomic<long long> nRx{0}, nStopWhileTracking{0}, nDriveWhileTracking{0}, nTrackOn{0}, nTrackOff{0},
		nRecall{0}, nInq{0}, nErr03{0};

	Cam(int p, Trk t, Spd s = Spd::Nenhum, bool pos = true) : port(p), track(t), speed(s), positionInquiry(pos)
	{
		for (auto &g : gradeSony)
			g = 12;
		fd = ::socket(AF_INET, SOCK_DGRAM, 0);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(p);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		::bind(fd, (sockaddr *)&a, sizeof a);
		th = std::thread([this] { loop(); });
	}
	~Cam()
	{
		run = false;
		th.join();
		::close(fd);
	}
	static double presetPan(int slot) { return slot == 5 ? 3000 : slot * 100.0; }
	static double presetTilt(int slot) { return slot == 5 ? 800 : 0; }
	void moveTo(double p, double t, int g)
	{
		tp = p;
		tt = t;
		rate = g * 250.0;
		driveP = driveT = 0;
	}
	void step(double dt)
	{
		if (driveP || driveT) {
			pan += driveP * 40.0 * dt;
			tilt += driveT * 40.0 * dt;
			tp = pan;
			tt = tilt;
			return;
		}
		if (tracking && aiMoves) { // a IA segue alguém: pequena deriva
			pan += 30.0 * dt;
			tp = pan;
			tt = tilt;
			return;
		}
		auto go = [&](double &v, double target) {
			double d = target - v, m = rate * dt;
			v = std::fabs(d) <= m ? target : v + (d > 0 ? m : -m);
		};
		go(pan, tp);
		go(tilt, tt);
	}
	void queueReply(Bytes r, const sockaddr_in &to, double now)
	{
		int d = replyDelayMs;
		if (d <= 0) {
			::sendto(fd, r.data(), r.size(), 0, (const sockaddr *)&to, sizeof to);
			return;
		}
		later.push_back({now + d / 1000.0, std::move(r), to});
	}
	static bool isTrackOff(const Bytes &b)
	{
		return b.size() == 6 && b[1] == 0x0A && b[2] == 0x11 && ((b[3] == 0x54 && b[4] == 3) || (b[3] == 0xA3 && b[4] == 0));
	}
	static bool isTrackOn(const Bytes &b)
	{
		return b.size() == 6 && b[1] == 0x0A && b[2] == 0x11 && ((b[3] == 0x54 && b[4] == 2) || (b[3] == 0xA3 && b[4] == 1));
	}
	static bool isDrive(const Bytes &b)
	{
		return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01 && !(b[6] == 3 && b[7] == 3);
	}
	static bool isPtStop(const Bytes &b) { return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01 && b[6] == 3 && b[7] == 3; }
	static bool isZoomStop(const Bytes &b) { return b.size() == 6 && b[2] == 0x04 && b[3] == 0x07 && b[4] == 0x00; }
	static bool isFocusStop(const Bytes &b) { return b.size() == 6 && b[2] == 0x04 && b[3] == 0x08 && b[4] == 0x00; }
	static bool isAnyStop(const Bytes &b) { return isPtStop(b) || isZoomStop(b) || isFocusStop(b); }
	static bool isZoomMove(const Bytes &b) { return b.size() == 6 && b[2] == 0x04 && b[3] == 0x07 && b[4] != 0x00; }
	static bool isRecall(const Bytes &b) { return b.size() == 7 && b[2] == 0x04 && b[3] == 0x3F && b[4] == 0x02; }
	static bool isHome(const Bytes &b) { return b.size() == 5 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x04; }
	static bool isAbs(const Bytes &b) { return b.size() == 15 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x02; }
	static bool isSpeed(const Bytes &b)
	{
		return (b.size() == 6 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) ||
		       (b.size() == 8 && b[1] == 0x01 && b[2] == 0x7E && b[3] == 0x01 && b[4] == 0x0B);
	}
	void loop()
	{
		double last = monoNow();
		while (run) {
			double now = monoNow();
			{
				std::lock_guard<std::mutex> g(mu);
				step(now - last);
				while (!later.empty() && later.front().at <= now) {
					if (!drop)
						::sendto(fd, later.front().d.data(), later.front().d.size(), 0,
							 (const sockaddr *)&later.front().to, sizeof later.front().to);
					later.pop_front();
				}
				while (!busyUntil.empty() && busyUntil.front() <= now)
					busyUntil.pop_front();
			}
			last = now;
			pollfd pf{fd, POLLIN, 0};
			if (::poll(&pf, 1, 4) <= 0)
				continue;
			uint8_t b[256];
			sockaddr_in fr{};
			socklen_t l = sizeof fr;
			auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&fr, &l);
			if (n <= 0 || drop)
				continue;
			Bytes p(b, b + n);
			now = monoNow(); // hora real da chegada (o poll acima pode ter esperado)
			std::lock_guard<std::mutex> g(mu);
			nRx++;
			bool trk = tracking;
			if (keepLog)
				rx.push_back({now, p, trk});
			if (trk && isAnyStop(p))
				nStopWhileTracking++;
			if (trk && (isDrive(p) || isZoomMove(p)))
				nDriveWhileTracking++;
			auto reply = [&](Bytes r) { queueReply(std::move(r), fr, now); };
			auto ok = [&] {
				reply({0x90, 0x41, 0xFF});
				reply({0x90, 0x51, 0xFF});
			};
			auto syntax = [&] { reply({0x90, 0x60, 0x02, 0xFF}); };
			bool aceita = track == Trk::AceitaTudo;
			if (n >= 4 && b[1] == 0x09) { // consultas
				nInq++;
				if (b[2] == 0x00 && b[3] == 0x02)
					reply({0x90, 0x50, 0, 1, 5, 0x10, 0, 1, 2, 0xFF});
				else if (b[2] == 0x04 && b[3] == 0x47)
					reply({0x90, 0x50, uint8_t(zoom >> 12 & 15), uint8_t(zoom >> 8 & 15), uint8_t(zoom >> 4 & 15),
					       uint8_t(zoom & 15), 0xFF});
				else if (b[2] == 0x04 && b[3] == 0xA1)
					reply({0x90, 0x50, 0x00, 0x00, 0x03, 0x07, 0xFF});
				else if (b[2] == 0x06 && b[3] == 0x12 && positionInquiry) {
					auto w = [](double v) { return (uint16_t)(int16_t)std::lround(v); };
					uint16_t P = w(pan), T = w(tilt);
					reply({0x90, 0x50, uint8_t(P >> 12 & 15), uint8_t(P >> 8 & 15), uint8_t(P >> 4 & 15), uint8_t(P & 15),
					       uint8_t(T >> 12 & 15), uint8_t(T >> 8 & 15), uint8_t(T >> 4 & 15), uint8_t(T & 15), 0xFF});
				} else if (b[2] == 0x7E && b[3] == 0x11 && n > 4 && b[4] == 0x54 &&
					   (track == Trk::F54 || track == Trk::F54SoLiga))
					reply({0x90, 0x50, uint8_t(tracking ? 2 : 3), 0xFF});
				else if (!silentUnknownInq)
					syntax();
				continue;
			}
			// buffer de comandos da câmera (2 "sockets" no VISCA)
			if (bufferSlots > 0) {
				if ((int)busyUntil.size() >= bufferSlots) {
					nErr03++;
					reply({0x90, 0x60, 0x03, 0xFF});
					if (keepLog)
						rx.back().b.push_back(0xEE); // marca: recusado por buffer cheio
					continue;
				}
				busyUntil.push_back(now + cmdExecMs / 1000.0);
				std::sort(busyUntil.begin(), busyUntil.end());
			}
			if (n == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0x54) {
				if (track == Trk::F54 || (track == Trk::F54SoLiga && b[4] == 2)) {
					tracking = b[4] == 2;
					(tracking ? nTrackOn : nTrackOff)++;
					driveP = driveT = 0;
					ok();
				} else if (track == Trk::F54SoLiga || aceita)
					ok(); // "aceito", mas o desligar não faz nada
				else
					syntax();
				continue;
			}
			if (n == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0xA3) {
				if (track == Trk::FA3) {
					tracking = b[4] != 0;
					(tracking ? nTrackOn : nTrackOff)++;
					driveP = driveT = 0;
					ok();
				} else if (aceita)
					ok();
				else
					syntax();
				continue;
			}
			if (n == 6 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) { // velocidade 06 01
				if (speed == Spd::F0601) {
					grade = b[4];
					ok();
				} else if (aceita)
					ok();
				else
					syntax();
				continue;
			}
			if (n == 8 && b[1] == 0x01 && b[2] == 0x7E && b[3] == 0x01 && b[4] == 0x0B) {
				if (speed == Spd::Sony) {
					gradeSony[b[5]] = b[6];
					ok();
				} else if (aceita)
					ok();
				else
					syntax();
				continue;
			}
			if (isRecall(p)) {
				nRecall++;
				int s = b[5];
				int gr = speed == Spd::F0601 ? grade : speed == Spd::Sony ? gradeSony[s] : 12;
				tracking = tracking && false; // ir ao preset não desliga a IA em toda câmera: aqui desliga
				moveTo(presetPan(s), presetTilt(s), gr);
				ok();
				continue;
			}
			if (isHome(p)) {
				moveTo(0, 0, 24);
				ok();
				continue;
			}
			if (isAbs(p)) {
				auto w = [&](int i) { return (double)(int16_t)((b[i] << 12) | (b[i + 1] << 8) | (b[i + 2] << 4) | b[i + 3]); };
				moveTo(w(6), w(10), b[4]);
				ok();
				continue;
			}
			if (n == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) { // pan/tilt contínuo
				int dp = b[6] == 1 ? -1 : b[6] == 2 ? 1 : 0;
				int dt = b[7] == 1 ? 1 : b[7] == 2 ? -1 : 0;
				if (!tracking) { // rastreando, esta câmera ignora o comando manual
					driveP = dp;
					driveT = dt;
					tp = pan;
					tt = tilt;
				}
				ok();
				continue;
			}
			if (b[1] == 0x01 && (b[2] == 0x04 || b[2] == 0x06)) {
				ok();
				continue;
			}
			if (aceita)
				ok();
			else
				syntax();
		}
	}
	// ---- leitura segura
	void clear()
	{
		std::lock_guard<std::mutex> g(mu);
		rx.clear();
	}
	std::vector<Pkt> log()
	{
		std::lock_guard<std::mutex> g(mu);
		return rx;
	}
	int count(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		int n = 0;
		for (auto &p : rx)
			if (f(p.b))
				n++;
		return n;
	}
	int countWhileTracking(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		int n = 0;
		for (auto &p : rx)
			if (p.trackingAtRx && f(p.b))
				n++;
		return n;
	}
	int first(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (size_t i = 0; i < rx.size(); i++)
			if (f(rx[i].b))
				return (int)i;
		return -1;
	}
	double timeOf(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (auto &p : rx)
			if (f(p.b))
				return p.t;
		return -1;
	}
	double lastTimeOf(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (auto it = rx.rbegin(); it != rx.rend(); ++it)
			if (f(it->b))
				return it->t;
		return -1;
	}
	bool isTracking()
	{
		std::lock_guard<std::mutex> g(mu);
		return tracking;
	}
	void setTracking(bool on)
	{
		std::lock_guard<std::mutex> g(mu);
		tracking = on;
	}
	bool driving()
	{
		std::lock_guard<std::mutex> g(mu);
		return driveP || driveT;
	}
	double getPan()
	{
		std::lock_guard<std::mutex> g(mu);
		return pan;
	}
	double getTilt()
	{
		std::lock_guard<std::mutex> g(mu);
		return tilt;
	}
	int getGrade()
	{
		std::lock_guard<std::mutex> g(mu);
		return grade;
	}
	int getGradeSony(int s)
	{
		std::lock_guard<std::mutex> g(mu);
		return gradeSony[s];
	}
	bool moving()
	{
		std::lock_guard<std::mutex> g(mu);
		return driveP || driveT || std::fabs(tp - pan) > 0.5 || std::fabs(tt - tilt) > 0.5 || (tracking && aiMoves);
	}
	void reboot() // queda de energia: perde o rastreamento
	{
		std::lock_guard<std::mutex> g(mu);
		tracking = false;
		driveP = driveT = 0;
	}
};

// ---------------------------------------------------------------- página web simulada
struct Web {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true};
	std::atomic<bool> tracking{false};
	std::atomic<int> hits{0};
	std::atomic<bool> dynamicBody{false}; // corpo muda a cada pedido (ex.: hora), sem rastreamento de verdade
	std::atomic<bool> ignoreCommands{false};
	std::atomic<int> delayMs{0};
	std::atomic<double> offAt{-1}; // quando a página desligou a IA
	explicit Web(int port)
	{
		fd = ::socket(AF_INET, SOCK_STREAM, 0);
		int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		::bind(fd, (sockaddr *)&a, sizeof a);
		::listen(fd, 8);
		th = std::thread([this] {
			int seq = 0;
			while (run) {
				pollfd pf{fd, POLLIN, 0};
				if (::poll(&pf, 1, 20) <= 0)
					continue;
				int c = ::accept(fd, nullptr, nullptr);
				if (c < 0)
					continue;
				char buf[1024];
				auto n = ::recv(c, buf, sizeof buf - 1, 0);
				std::string req(buf, n > 0 ? (size_t)n : 0);
				hits++;
				if (delayMs > 0)
					std::this_thread::sleep_for(std::chrono::milliseconds(delayMs.load()));
				if (!ignoreCommands) {
					if (req.find("post_aimode&Single_Track") != std::string::npos)
						tracking = true;
					if (req.find("post_aimode&Off") != std::string::npos) {
						tracking = false;
						offAt = monoNow();
					}
				}
				std::string body = tracking ? "aimode=Single_Track" : "aimode=Off";
				if (dynamicBody)
					body += "&t=" + std::to_string(++seq);
				std::string resp = "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\n" + body;
				::send(c, resp.data(), resp.size(), 0);
				::close(c);
			}
		});
	}
	~Web()
	{
		run = false;
		th.join();
		::close(fd);
	}
};

// ---------------------------------------------------------------- utilidades
inline Camera camAt(int port, Trk t = Trk::Nenhum)
{
	Camera c;
	c.id = "cam-" + std::to_string(port);
	c.name = "Cam" + std::to_string(port);
	c.ip = "127.0.0.1";
	c.port = port;
	if (t == Trk::F54) {
		c.trackCmd = TrackCmd::Visca54;
		c.trackStatus = true;
	} else if (t == Trk::FA3) {
		c.trackCmd = TrackCmd::ViscaA3;
		c.trackStatus = false;
	}
	c.featuresTested = true;
	c.positionInquiry = true;
	return c;
}
inline Settings settingsFor(std::vector<Camera> cams, bool joy = true)
{
	Settings s = Settings::createDefault();
	s.cameras = cams;
	s.activeCameraId = cams[0].id;
	s.joystickEnabled = joy;
	return s;
}
inline void waitLink(Engine &e, int ms = 4000)
{
	auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (e.status().link != LinkState::Conectado && std::chrono::steady_clock::now() < end)
		std::this_thread::sleep_for(20ms);
}
inline void sleepS(double s)
{
	std::this_thread::sleep_for(std::chrono::duration<double>(s));
}
inline bool hasMsg(const std::vector<std::string> &v, const char *part)
{
	for (auto &m : v)
		if (m.find(part) != std::string::npos)
			return true;
	return false;
}



static int g_bad = 0, g_good = 0;
#define EXPECT(c, msg)                                                                 \
	do {                                                                           \
		bool ok_ = (c);                                                        \
		(ok_ ? g_good : g_bad)++;                                              \
		std::printf("  %s %s\n", ok_ ? "[ok]    " : "[FALHOU]", msg);       \
	} while (0)
#define INFO(...)                          \
	do {                               \
		std::printf("    · ");         \
		std::printf(__VA_ARGS__);      \
		std::printf("\n");             \
	} while (0)

static void pressButton(int b, double secs = 0.15)
{
	g_js.button = b;
	sleepS(secs);
	g_js.button = -1;
}
static void dumpMsgs(const std::vector<std::string> &v)
{
	for (auto &m : v)
		INFO("mensagem: \"%s\"", m.c_str());
}
static int countAfter(Cam &c, double t, std::function<bool(const Bytes &)> f)
{
	int n = 0;
	for (auto &p : c.log())
		if (p.t >= t && f(p.b))
			n++;
	return n;
}
static double firstAfter(Cam &c, double t, std::function<bool(const Bytes &)> f)
{
	for (auto &p : c.log())
		if (p.t >= t && f(p.b))
			return p.t;
	return -1;
}

struct Rig {
	Cam A, B;
	Camera ca, cb;
	Engine e;
	Rig(int port, Trk ta = Trk::F54, Spd sa = Spd::Nenhum, bool joy = true)
		: A(port, ta, sa), B(port + 1, Trk::Nenhum), ca(camAt(port, ta)), cb(camAt(port + 1))
	{
		if (sa == Spd::F0601)
			ca.presetSpeedCmd = PresetSpeedCmd::Visca0601;
		g_js.connected = joy;
		g_js.x = 0;
		g_js.y = 0;
		g_js.z = 0;
		g_js.button = -1;
	}
	void start(std::function<void(Settings &)> tweak = nullptr)
	{
		Settings s = settingsFor({ca, cb});
		if (tweak)
			tweak(s);
		e.start(s, nullptr);
		waitLink(e);
		sleepS(1.6); // repouso do controle gravado
	}
	void aiOn()
	{
		e.setTracking(ca.id, true, Engine::Ask::Confirmado);
		sleepS(0.3);
	}
	~Rig()
	{
		e.stop();
		g_js.connected = false;
	}
};

int main(int argc, char **argv)
{
	std::string only = argc > 1 ? argv[1] : "";
	auto want = [&](const char *t) { return only.empty() || only == t; };

	// ======================================================== 1. IA ligada + GameSir desconectado
	if (want("p1-gamesir")) {
		std::printf("\n[P1] IA ligada + GameSir desconectado\n");
		Rig r(19000);
		r.start();
		r.aiOn();
		sleepS(6.5); // reforços antigos já acabaram
		r.A.clear();
		r.e.takeMessages();
		double t = monoNow();
		g_js.connected = false;
		sleepS(1.5);
		auto m = r.e.takeMessages();
		EXPECT(countAfter(r.A, t, Cam::isAnyStop) == 0, "operador parado: nenhum STOP foi para a câmera rastreando");
		EXPECT(r.A.isTracking() && r.e.trackingOn(r.ca.id), "a IA continua ligada (câmera e painel)");
		EXPECT(!hasMsg(m, "Parada de segurança"), "sem aviso falso de parada de segurança");
		dumpMsgs(m);
		// operador assumiu (IA desligou) e o GameSir cai no meio do movimento
		g_js.connected = true;
		sleepS(1.6);
		g_js.x = 0.8;
		sleepS(0.6);
		EXPECT(!r.A.isTracking(), "mexer no analógico desligou a IA");
		EXPECT(r.A.driving(), "a câmera anda pelo analógico");
		r.A.clear();
		t = monoNow();
		g_js.connected = false;
		sleepS(0.4);
		double ts = firstAfter(r.A, t, Cam::isPtStop);
		EXPECT(ts > 0 && ts - t < 0.25, "GameSir caiu no meio do movimento: STOP chegou em < 250 ms");
		INFO("STOP %.0f ms depois da queda", ts > 0 ? (ts - t) * 1000 : -1.0);
		EXPECT(!r.A.driving(), "a câmera parou");
		g_js.x = 0;
	}

	// ======================================================== 1b. botão Parar do GameSir com a IA ligada
	if (want("p1b-parar-gamesir")) {
		std::printf("\n[P1b] Botão \"Parar\" do GameSir (X) com a IA ligada\n");
		Rig r(19010);
		r.start();
		r.aiOn();
		sleepS(1);
		r.e.takeMessages();
		pressButton(2);
		sleepS(0.4);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(!r.A.isTracking(), "Parar do GameSir desliga a IA (como o Parar do painel)");
		EXPECT(!(hasMsg(m, "Movimentos parados") && r.A.isTracking()),
		       "não diz \"Movimentos parados\" com a câmera ainda se movendo sozinha");
		r.e.uiStop();
		sleepS(0.3);
		INFO("para comparar: Parar do painel -> câmera rastreando = %s", r.A.isTracking() ? "sim" : "não");
	}

	// ======================================================== 2. IA ligada + perda de rede (A-D)
	if (want("p2-rede")) {
		std::printf("\n[P2-A] Rede cai com a IA ligada; a câmera reinicia durante a queda (formato 54, com estado)\n");
		{
			Rig r(19020);
			r.start();
			r.aiOn();
			r.A.clear();
			r.A.drop = true;
			sleepS(12); // detector de queda (3 falhas seguidas)
			INFO("estado do link durante a queda: %d (2 = desconectado)", (int)r.e.status().link);
			r.A.reboot();
			r.A.drop = false;
			double t = monoNow();
			sleepS(6);
			auto m = r.e.takeMessages();
			dumpMsgs(m);
			EXPECT(countAfter(r.A, t, Cam::isAnyStop) == 0 || !r.A.isTracking(), "na volta, nenhum STOP para câmera rastreando");
			EXPECT(r.e.trackingOn(r.ca.id) == r.A.isTracking(), "na volta, o botão IA mostra o estado real da câmera");
			INFO("painel=%d câmera=%d", r.e.trackingOn(r.ca.id), r.A.isTracking());
		}
		std::printf("\n[P2-A'] Mesmo caso com câmera do formato antigo (A3, sem leitura de estado)\n");
		{
			Rig r(19030, Trk::FA3);
			r.start();
			r.aiOn();
			r.A.drop = true;
			sleepS(12);
			r.A.reboot();
			r.A.drop = false;
			sleepS(6);
			EXPECT(r.e.trackingOn(r.ca.id) == r.A.isTracking() || r.e.status().trackingUnknown,
			       "na volta, o botão IA mostra o estado real ou \"IA?\" (A3)");
			INFO("painel=%d câmera=%d (sem leitura de estado não há como corrigir)", r.e.trackingOn(r.ca.id), r.A.isTracking());
		}
		std::printf("\n[P2-C] Rede cai e o operador assume pelas setas ANTES de o plug-in perceber a queda\n");
		{
			Rig r(19040);
			r.start();
			r.aiOn();
			r.A.drop = true;
			sleepS(0.3);
			r.e.setUiArrow(1, 0);
			for (int i = 0; i < 8; i++) {
				sleepS(0.1);
				r.e.setUiArrow(1, 0);
			}
			r.e.setUiArrow(0, 0);
			INFO("logo depois: painel IA=%d câmera IA=%d (o \"desligar\" se perdeu)", r.e.trackingOn(r.ca.id), r.A.isTracking());
			sleepS(1.0);
			r.A.drop = false;
			r.A.clear();
			r.e.takeMessages();
			sleepS(6);
			auto m = r.e.takeMessages();
			dumpMsgs(m);
			INFO("6 s depois: painel IA=%d câmera IA=%d", r.e.trackingOn(r.ca.id), r.A.isTracking());
			EXPECT(r.e.trackingOn(r.ca.id) == r.A.isTracking(), "estado volta a bater com a câmera");
			EXPECT(!hasMsg(m, "pelo controle remoto") || !r.A.isTracking(),
			       "não atribui ao \"controle remoto\" um \"desligar\" que se perdeu na rede");
			EXPECT(!r.A.isTracking(), "no fim a IA está desligada, como o operador pediu (o \"desligar\" foi reenviado)");
			INFO("STOPs recebidos com a câmera rastreando: %d", r.A.countWhileTracking(Cam::isAnyStop));
		}
		std::printf("\n[P2-D] Rede cai e o operador liga a IA antes de o plug-in perceber a queda\n");
		{
			Rig r(19050);
			r.start();
			r.A.drop = true;
			sleepS(0.3);
			bool ok = r.e.setTracking(r.ca.id, true, Engine::Ask::Confirmado);
			INFO("setTracking devolveu %d; painel IA=%d câmera IA=%d", ok, r.e.trackingOn(r.ca.id), r.A.isTracking());
			EXPECT(!(ok && !r.A.isTracking() && r.e.trackingOn(r.ca.id) && !r.e.status().trackingPending),
			       "o painel não mostra IA ligada sem confirmação da câmera (mostra \"esperando confirmar\")");
			sleepS(2);
			r.A.drop = false;
			sleepS(6);
			INFO("depois da volta: painel IA=%d câmera IA=%d", r.e.trackingOn(r.ca.id), r.A.isTracking());
			EXPECT(r.e.trackingOn(r.ca.id) == r.A.isTracking(), "estado corrigido pela leitura (formato 54)");
		}
	}

	// ======================================================== 3. IA ligada + fechar o OBS / reabrir / crash
	if (want("p3-fechar")) {
		std::printf("\n[P3] IA ligada + fechar o OBS e abrir de novo\n");
		Cam A(19060, Trk::F54);
		Camera ca = camAt(19060, Trk::F54);
		{
			g_js.connected = false;
			Engine e;
			e.start(settingsFor({ca}, false), nullptr);
			waitLink(e);
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(0.5);
			A.clear();
			e.stop();
		}
		EXPECT(A.count(Cam::isAnyStop) == 0, "fechar: nenhum STOP para a câmera rastreando");
		INFO("depois de fechar: câmera rastreando = %s (decisão de projeto: a IA continua)", A.isTracking() ? "sim" : "não");
		A.clear();
		double t = monoNow();
		{
			Engine e;
			e.start(settingsFor({ca}, false), nullptr);
			waitLink(e);
			sleepS(0.3);
			bool early = e.trackingOn(ca.id);
			sleepS(4);
			INFO("ao reabrir: painel IA em 0,3 s = %d, em 4 s = %d; câmera = %d", early, e.trackingOn(ca.id), A.isTracking());
			int stops = A.countWhileTracking(Cam::isAnyStop);
			INFO("STOPs que chegaram à câmera rastreando ao reabrir: %d (primeiro em %.0f ms)", stops,
			     A.timeOf(Cam::isAnyStop) > 0 ? (A.timeOf(Cam::isAnyStop) - t) * 1000 : -1.0);
			EXPECT(stops == 0, "ao reabrir, nenhum STOP vai para a câmera que já rastreava");
			EXPECT(e.trackingOn(ca.id), "ao reabrir, o painel descobre que a IA está ligada (formato 54)");
			e.stop();
		}
		Cam A3(19061, Trk::FA3);
		Camera c3 = camAt(19061, Trk::FA3);
		A3.setTracking(true);
		{
			Engine e;
			e.start(settingsFor({c3}, false), nullptr);
			waitLink(e);
			sleepS(4);
			INFO("A3 rastreando ao abrir: painel IA = %d, STOPs com rastreamento = %d", e.trackingOn(c3.id),
			     A3.countWhileTracking(Cam::isAnyStop));
			EXPECT(e.trackingOn(c3.id) == A3.isTracking() || e.status().trackingUnknown,
			       "A3 (sem estado): o painel sabe que a câmera rastreia ou mostra \"IA?\"");
			e.stop();
		}
	}
	// ======================================================== 4/5. IA ligada + Home / preset
	if (want("p4-home")) {
		std::printf("\n[P4] IA ligada + Home\n");
		Rig r(19080);
		r.start();
		r.aiOn();
		r.A.clear();
		r.e.uiHome(Engine::Ask::Confirmado);
		sleepS(0.4);
		int off = r.A.first(Cam::isTrackOff), stop = r.A.first(Cam::isAnyStop), home = r.A.first(Cam::isHome);
		INFO("ordem: desligar IA=%d, primeiro STOP=%d, Home=%d", off, stop, home);
		EXPECT(off >= 0 && home > off && (stop < 0 || stop > off), "desliga a IA antes de qualquer STOP e do Home");
		EXPECT(r.A.countWhileTracking(Cam::isAnyStop) == 0, "nenhum STOP chegou com a câmera rastreando");
		EXPECT(!r.A.isTracking() && !r.e.trackingOn(r.ca.id), "IA desligada na câmera e no painel");
	}
	if (want("p5-preset")) {
		std::printf("\n[P5] IA ligada + preset (com velocidade de preset)\n");
		{
			Rig r(19090, Trk::F54, Spd::F0601);
			r.start();
			r.aiOn();
			r.A.clear();
			r.e.uiRecallPreset(3, Engine::Ask::Confirmado);
			sleepS(0.4);
			int off = r.A.first(Cam::isTrackOff), sp = r.A.first(Cam::isSpeed), rec = r.A.first(Cam::isRecall);
			INFO("ordem: desligar IA=%d, velocidade=%d, preset=%d; pacotes na rajada=%d", off, sp, rec,
			     (int)r.A.log().size());
			EXPECT(off >= 0 && sp > off && rec > sp, "desliga a IA, manda a velocidade e só então o preset");
			EXPECT(r.A.countWhileTracking(Cam::isAnyStop) == 0, "nenhum STOP com a câmera rastreando");
		}
		std::printf("\n[P5b] Mesmo preset numa câmera com buffer de 2 comandos (60 ms cada)\n");
		{
			Rig r(19095, Trk::F54, Spd::F0601);
			r.start([](Settings &s) { s.motion.presetSpeedPercent = 100; });
			r.aiOn();
			sleepS(0.3);
			r.A.bufferSlots = 2;
			r.A.cmdExecMs = 60;
			r.A.clear();
			int g0 = r.A.getGrade();
			r.e.uiRecallPreset(5, Engine::Ask::Confirmado);
			sleepS(1.5);
			auto l = r.A.log();
			int refused = 0;
			std::string seq;
			for (auto &p0 : l) {
				Pkt p = p0;
				bool rej = p.b.back() == 0xEE;
				if (rej)
					p.b.pop_back();
				refused += rej;
				const char *n = Cam::isTrackOff(p.b) ? "IAoff" : Cam::isPtStop(p.b) ? "STOPpt" : Cam::isZoomStop(p.b) ? "STOPz"
						: Cam::isFocusStop(p.b) ? "STOPf" : Cam::isSpeed(p.b) ? "VEL" : Cam::isRecall(p.b) ? "PRESET"
						: p.b.size() > 1 && p.b[1] == 0x09 ? "" : "outro";
				if (*n)
					seq += std::string(n) + (rej ? "(recusado) " : " ");
			}
			INFO("sequência: %s", seq.c_str());
			INFO("velocidade na câmera: antes %d, depois %d (pedida: %d)", g0, r.A.getGrade(),
			     Controller::presetGrade(r.e.settings()->motion, r.ca, 1.0));
			EXPECT(refused == 0 || r.A.getGrade() == Controller::presetGrade(r.e.settings()->motion, r.ca, 1.0),
			       "buffer cheio não faz o preset ir na velocidade errada");
			EXPECT((r.A.count(Cam::isRecall) >= 1 && std::fabs(r.A.getPan() - 3000) < 1) || r.A.moving(),
			       "o preset chegou à câmera (reenvio)");
		}
	}

	// ======================================================== 6. IA + no ar
	if (want("p6-no-ar")) {
		std::printf("\n[P6a] Cena com preset + \"ligar IA\"; a câmera entra no ar durante a viagem (proteção: Pedir confirmação)\n");
		{
			Rig r(19100, Trk::F54, Spd::Nenhum);
			r.start();
			r.A.clear();
			r.e.recallPresetOn(r.ca.id, 5, true); // cena na Prévia: câmera fora do ar
			sleepS(0.3);
			r.e.setLiveCameras({r.ca.id}); // operador corta para o Programa
			sleepS(4);
			auto m = r.e.takeMessages();
			dumpMsgs(m);
			EXPECT(!r.A.isTracking(), "IA NÃO liga sozinha com a câmera no ar sem confirmação");
		}
		std::printf("\n[P6b] Mesmo caso com a proteção em \"Bloquear\"\n");
		{
			Rig r(19105, Trk::F54, Spd::Nenhum);
			r.start([](Settings &s) { s.liveGuard = LiveGuard::Bloquear; });
			r.e.recallPresetOn(r.ca.id, 5, true);
			sleepS(0.3);
			r.e.setLiveCameras({r.ca.id});
			sleepS(4);
			EXPECT(!r.A.isTracking(), "\"Bloquear\": a IA não liga no ar");
			bool b = r.e.setTracking("", true, Engine::Ask::Confirmado);
			INFO("botão IA (confirmado) com \"Bloquear\" e câmera no ar: ligou=%d", b);
		}
		std::printf("\n[P6c] Câmera sem informação de no ar (engine recebe \"fora\"): IA liga sem confirmação\n");
		{
			Rig r(19108, Trk::F54, Spd::Nenhum);
			r.start();
			r.e.setLiveCameras({}, {r.ca.id}); // o plug-in informa: sem "Fonte no OBS"
			bool b = r.e.setTracking("", true, Engine::Ask::Normal);
			INFO("ligou na 1ª tentativa = %d (o plug-in só passa ao motor as câmeras com certeza no ar)", b);
			EXPECT(!b, "estado desconhecido tratado como \"no ar\" (pede confirmação)");
		}
	}

	// ======================================================== 7. IA + troca de câmera
	if (want("p7-troca")) {
		std::printf("\n[P7a] IA na A; operador troca para B e move B; GameSir cai\n");
		{
			Rig r(19110);
			r.start();
			r.aiOn();
			r.e.setActiveCamera(r.cb.id);
			sleepS(0.5);
			g_js.x = 0.8;
			sleepS(0.6);
			r.A.clear();
			r.B.clear();
			g_js.connected = false;
			sleepS(0.5);
			EXPECT(r.B.count(Cam::isPtStop) >= 1, "STOP foi para a B (a que se movia)");
			EXPECT(r.A.count(Cam::isAnyStop) == 0, "nenhum STOP foi para a A (rastreando)");
			EXPECT(r.A.isTracking(), "a A continua rastreando");
			g_js.x = 0;
		}
		std::printf("\n[P7b] Cena preset+IA na A; operador troca para B antes de a A chegar; a A entra no ar\n");
		{
			Rig r(19120);
			r.start();
			r.e.recallPresetOn(r.ca.id, 5, true);
			sleepS(0.2);
			r.e.setActiveCamera(r.cb.id);
			r.e.setLiveCameras({r.ca.id});
			sleepS(4);
			EXPECT(!r.A.isTracking(), "IA não liga na A (no ar, não ativa) sem confirmação");
			dumpMsgs(r.e.takeMessages());
		}
		std::printf("\n[P7c] Volta para a A rastreando com o analógico inclinado\n");
		{
			Rig r(19130);
			r.start();
			r.aiOn();
			r.e.setActiveCamera(r.cb.id);
			sleepS(0.3);
			g_js.x = 0.8;
			sleepS(0.5);
			r.A.clear();
			r.e.setActiveCamera(r.ca.id);
			sleepS(1.0);
			EXPECT(r.A.count(Cam::isDrive) == 0 && r.A.isTracking(), "analógico inclinado na troca: nada vai para a A");
			g_js.x = 0;
			sleepS(0.3);
			g_js.x = 0.8;
			sleepS(0.5);
			int off = r.A.first(Cam::isTrackOff), dr = r.A.first(Cam::isDrive);
			EXPECT(off >= 0 && dr > off, "depois de voltar ao centro, mexer desliga a IA antes de mover");
			g_js.x = 0;
		}
	}

	// ======================================================== 8. IA mudada por fora
	if (want("p8-externo")) {
		std::printf("\n[P8a] IA ligada pelo controle remoto da câmera enquanto o operador segura a seta\n");
		{
			Rig r(19140);
			r.start();
			g_js.x = 0.8;
			sleepS(0.6);
			r.A.setTracking(true); // controle remoto (a câmera mantém o último comando de movimento)
			r.A.clear();
			sleepS(3.0); // a leitura de estado (2 s) percebe
			INFO("painel IA=%d; comandos de movimento enquanto rastreando: %d", r.e.trackingOn(r.ca.id),
			     r.A.countWhileTracking(Cam::isDrive));
			double t = monoNow();
			g_js.x = 0;
			sleepS(0.5);
			int st = 0;
			for (auto &p : r.A.log())
				if (p.t >= t && p.trackingAtRx && Cam::isAnyStop(p.b))
					st++;
			EXPECT(st == 0, "ao soltar, nenhum STOP vai para a câmera que agora rastreia");
			INFO("STOPs ao soltar com a câmera rastreando: %d", st);
		}
		std::printf("\n[P8b] IA desligada pelo controle remoto: o botão acompanha\n");
		{
			Rig r(19150);
			r.start();
			r.aiOn();
			r.A.setTracking(false);
			sleepS(3);
			EXPECT(!r.e.trackingOn(r.ca.id), "o painel percebe (formato 54)");
		}
	}

	// ======================================================== IA "depois do preset" (cena) x operador
	if (want("ia-depois")) {
		struct Case {
			const char *name;
			std::function<void(Rig &)> act;
		} cases[] = {
			{"operador assume pelas setas e continua movendo por 13 s",
			 [](Rig &r) {
				 for (int i = 0; i < 130; i++) {
					 r.e.setUiArrow(1, 0);
					 sleepS(0.1);
				 }
			 }},
			{"operador aperta Parar (painel) durante a viagem",
			 [](Rig &r) {
				 r.e.uiStop();
				 sleepS(5);
			 }},
			{"operador aperta Parar (GameSir) durante a viagem",
			 [](Rig &) {
				 pressButton(2);
				 sleepS(5);
			 }},
			{"operador manda outro preset pelo painel",
			 [](Rig &r) {
				 r.e.uiRecallPreset(2, Engine::Ask::Confirmado);
				 sleepS(5);
			 }},
			{"operador manda Home",
			 [](Rig &r) {
				 r.e.uiHome(Engine::Ask::Confirmado);
				 sleepS(5);
			 }},
		};
		int port = 19200;
		for (auto &c : cases) {
			std::printf("\n[IA-depois] Cena com preset + \"ligar IA\" na câmera ativa; %s\n", c.name);
			Rig r(port, Trk::F54);
			port += 3;
			r.start();
			r.e.recallPresetOn(r.ca.id, 5, true);
			sleepS(0.5);
			double t = monoNow();
			c.act(r);
			double on = firstAfter(r.A, t, Cam::isTrackOn);
			if (on > 0)
				INFO("a IA ligou %.1f s depois da ação do operador", on - t);
			EXPECT(on < 0, "a IA NÃO liga depois que o operador interveio");
			r.e.setUiArrow(0, 0);
		}
	}

	// ======================================================== 9/10. teste de recursos
	if (want("p9-velocidade")) {
		std::printf("\n[P9a] Teste de recursos com preset perto do Home (câmera aceita 06 01)\n");
		{
			Cam c(19300, Trk::Nenhum, Spd::F0601);
			int g0 = c.getGrade();
			FeatureProbeOptions o;
			o.presetSlot = 0;
			o.settleMs = 300;
			o.maxTravelMs = 9000;
			o.presetGradeAfter = 12;
			auto rep = probeFeatures(camAt(19300), o);
			for (auto &l : rep.lines)
				INFO("%s", l.c_str());
			INFO("velocidade da câmera: antes %d, depois %d", g0, c.getGrade());
			EXPECT(c.getGrade() == g0, "a câmera volta com a velocidade de preset que tinha");
		}
		std::printf("\n[P9b] Medição sem prova (viagem lenta não ficou 1,8x mais demorada)\n");
		{
			Cam c(19301, Trk::Nenhum, Spd::F0601);
			int g0 = c.getGrade();
			FeatureProbeOptions o;
			o.presetSlot = 5;
			o.settleMs = 300;
			o.maxTravelMs = 600; // força o "não deu para provar"
			o.presetGradeAfter = 12;
			auto rep = probeFeatures(camAt(19301), o);
			for (auto &l : rep.lines)
				INFO("%s", l.c_str());
			INFO("resultado=%d; velocidade da câmera: antes %d, depois %d", (int)rep.presetSpeed, g0, c.getGrade());
			EXPECT(c.getGrade() == g0, "teste sem prova não deixa a câmera com a velocidade mínima");
		}
		std::printf("\n[P9c] \"Parar teste\" durante a viagem rápida\n");
		{
			Cam c(19302, Trk::Nenhum, Spd::F0601);
			std::atomic<bool> cancel{false};
			FeatureProbeOptions o;
			o.presetSlot = 5;
			o.settleMs = 300;
			o.maxTravelMs = 9000;
			o.presetGradeAfter = 12;
			o.cancel = &cancel;
			std::thread th([&] { probeFeatures(camAt(19302), o); });
			// espera a primeira ida ao preset começar
			for (int i = 0; i < 100 && c.count(Cam::isRecall) == 0; i++)
				sleepS(0.05);
			sleepS(0.1);
			double t = monoNow();
			cancel = true;
			th.join();
			int moves = countAfter(c, t, [](const Bytes &b) { return Cam::isAbs(b) || Cam::isHome(b) || Cam::isRecall(b); });
			int stops = countAfter(c, t, Cam::isAnyStop);
			INFO("depois do \"Parar teste\": %d comando(s) de movimento, %d STOP; velocidade %d", moves, stops, c.getGrade());
			EXPECT(moves == 0, "\"Parar teste\" não manda a câmera se mover de novo");
			EXPECT(stops >= 1, "\"Parar teste\" para a câmera");
		}
		std::printf("\n[P9d] Câmera fora da cena: velocidade + preset de cena (sem confirmação da velocidade)\n");
		{
			Cam a(19310, Trk::Nenhum), b(19311, Trk::Nenhum, Spd::F0601);
			Camera ca = camAt(19310), cb = camAt(19311);
			cb.presetSpeedCmd = PresetSpeedCmd::Visca0601;
			b.bufferSlots = 1;
			b.cmdExecMs = 40;
			g_js.connected = false;
			Engine e;
			Settings s9 = settingsFor({ca, cb}, false);
			s9.motion.presetSpeedPercent = 100;
			e.start(s9, nullptr);
			sleepS(1.5);
			b.clear();
			e.recallPresetOn(cb.id, 5, false);
			sleepS(1.5);
			std::string seq;
			for (auto p : b.log()) {
				bool rej = p.b.back() == 0xEE;
				if (rej)
					p.b.pop_back();
				if (Cam::isSpeed(p.b) || Cam::isRecall(p.b))
					seq += std::string(Cam::isSpeed(p.b) ? "VEL" : "PRESET") + (rej ? "(recusado) " : " ");
			}
			INFO("sequência na câmera de fora: %s; velocidade final %d (pedida %d)", seq.c_str(), b.getGrade(),
			     Controller::presetGrade(e.settings()->motion, cb, 1.0));
			EXPECT(b.getGrade() == Controller::presetGrade(e.settings()->motion, cb, 1.0),
			       "câmera ocupada: o preset de cena não vai na velocidade errada");
			e.stop();
		}
	}

	if (want("p10-teste-falha")) {
		auto run = [](const char *title, Cam *c, int port, int slot, std::function<bool(const std::string &)> ask,
			      std::function<void()> before = nullptr) {
			std::printf("\n[P10] %s\n", title);
			if (before)
				before();
			double p0 = c ? c->getPan() : 0;
			bool t0 = c ? c->isTracking() : false;
			int g0 = c ? c->getGrade() : 0;
			FeatureProbeOptions o;
			o.presetSlot = slot;
			o.settleMs = 300;
			o.maxTravelMs = 9000;
			o.presetGradeAfter = 12;
			if (ask)
				o.ask = [ask](const std::string &q, const std::function<bool()> &) { return ask(q); };
			double ts = monoNow();
			auto rep = probeFeatures(camAt(port), o);
			for (auto &l : rep.lines)
				INFO("%s", l.c_str());
			sleepS(1.2);
			INFO("duração %.1f s; resultado: alcançável=%d IA=%d estado=%d velocidade=%d", monoNow() - ts, rep.reachable,
			     (int)rep.track, rep.trackStatus, (int)rep.presetSpeed);
			if (c)
				INFO("câmera: pan %.0f -> %.0f; IA %d -> %d; velocidade %d -> %d", p0, c->getPan(), t0, c->isTracking(), g0,
				     c->getGrade());
			return rep;
		};
		{
			auto r = run("Câmera desligada (ninguém responde)", nullptr, 19400, 5, nullptr);
			EXPECT(!r.reachable && r.track == TrackCmd::Nenhum, "nada marcado; nada mudado");
		}
		{
			Cam c(19401, Trk::F54, Spd::F0601);
			c.replyDelayMs = 900;
			auto r = run("Câmera lenta (todas as respostas com 900 ms)", &c, 19401, 5, nullptr);
			EXPECT(r.track != TrackCmd::Visca54 || r.trackStatus, "lenta: não marca sem prova");
			EXPECT(!c.isTracking(), "lenta: a IA não ficou ligada no fim");
		}
		{
			Cam c(19402, Trk::F54, Spd::F0601);
			c.bufferSlots = 1;
			c.cmdExecMs = 900;
			auto r = run("Câmera ocupada (buffer cheio: erro 03)", &c, 19402, 5, nullptr);
			EXPECT(!c.isTracking(), "ocupada: a IA não ficou ligada no fim");
			INFO("IA dada como \"não suportada\" por erro 03 (buffer cheio): %s", r.track == TrackCmd::Nenhum ? "sim" : "não");
		}
		{
			Cam c(19403, Trk::F54SoLiga, Spd::Nenhum);
			auto r = run("Suporte parcial: liga a IA, mas o \"desligar\" não funciona", &c, 19403, -1, nullptr);
			EXPECT(!c.isTracking() || r.trackLeftOn, "parcial: o teste não deixa a câmera rastreando sem avisar");
			EXPECT(r.track == TrackCmd::Nenhum, "parcial: não marca como suportado");
		}
		{
			Cam c(19404, Trk::F54, Spd::Nenhum);
			c.aiMoves = false;
			auto r = run("Câmera que JÁ rastreava antes do teste (54)", &c, 19404, -1, nullptr, [&] { c.setTracking(true); });
			EXPECT(c.isTracking(), "54: volta rastreando como estava");
		}
		{
			Cam c(19405, Trk::FA3, Spd::Nenhum);
			c.aiMoves = false;
			auto r = run("Câmera que JÁ rastreava antes do teste (A3, sem estado)", &c, 19405, -1,
				     [](const std::string &) { return true; }, [&] { c.setTracking(true); });
			bool warned = std::any_of(r.lines.begin(), r.lines.end(),
						  [](const std::string &l) { return l.find("ligue de") != std::string::npos; });
			EXPECT(c.isTracking() || warned, "A3: volta rastreando como estava, ou avisa para religar");
		}
		{
			Cam c(19406, Trk::FA3, Spd::Nenhum);
			auto r = run("Só rastreamento (preset \"não medir\"), A3; operador demora 4 s para responder", &c, 19406, -1,
				     [](const std::string &) {
					     sleepS(4);
					     return true;
				     });
			EXPECT(std::fabs(c.getPan()) < 5, "a câmera volta para onde estava (a IA a moveu durante a pergunta)");
		}
		{
			Cam c(19407, Trk::Nenhum, Spd::Nenhum);
			Web w(19487);
			w.dynamicBody = true;
			w.ignoreCommands = true;
			Camera cc = camAt(19407);
			cc.httpPort = 19487;
			std::printf("\n[P10] Página web que muda a cada pedido (hora/contador), sem rastreamento de verdade\n");
			FeatureProbeOptions o;
			o.presetSlot = -1;
			auto rep = probeFeatures(cc, o);
			for (auto &l : rep.lines)
				INFO("%s", l.c_str());
			EXPECT(rep.track != TrackCmd::Http, "HTTP: corpo diferente sem a IA ligar não conta como prova");
		}
		{
			Cam a(19410, Trk::F54), b(19411, Trk::F54);
			std::printf("\n[P10] Duas câmeras: testar a B enquanto a A é a ativa (IA da A ligada)\n");
			Camera ca = camAt(19410, Trk::F54), cb = camAt(19411, Trk::F54);
			g_js.connected = false;
			Engine e;
			e.start(settingsFor({ca, cb}, false), nullptr);
			waitLink(e);
			sleepS(0.8);
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(0.3);
			e.takeMessages();
			a.clear();
			e.setProbing(cb.id, true);
			FeatureProbeOptions o;
			o.presetSlot = 5;
			o.settleMs = 300;
			o.maxTravelMs = 9000;
			auto rep = probeFeatures(cb, o);
			e.setProbing(cb.id, false);
			auto m = e.takeMessages();
			dumpMsgs(m);
			EXPECT(a.isTracking() && a.count(Cam::isAnyStop) == 0, "a A segue rastreando, sem STOP");
			EXPECT(!hasMsg(m, "pelo controle remoto"), "o teste da B não gera aviso falso de \"controle remoto\"");
			e.stop();
		}
	}

	// ======================================================== teste de recursos x Parar / no ar / GameSir
	if (want("sonda-parar")) {
		auto runProbe = [](Engine &e, const Camera &ca, std::shared_ptr<std::atomic<bool>> cancel, bool known) {
			FeatureProbeOptions o;
			o.presetSlot = 5;
			o.settleMs = 300;
			o.maxTravelMs = 9000;
			o.cancel = cancel.get();
			o.mayMove = [&e, id = ca.id, known] {
				LiveInfo li = e.liveInfo(id);
				return !(li == LiveInfo::NoAr || (known && li == LiveInfo::Desconhecido));
			};
			e.setProbing(ca.id, true, cancel);
			return std::thread([&e, ca, o] {
				probeFeatures(ca, o);
				e.setProbing(ca.id, false);
			});
		};
		{
			std::printf("\n[Sonda-a] Teste de recursos rodando na câmera ativa: Parar movimentos\n");
			Cam A(19500, Trk::F54, Spd::F0601);
			Camera ca = camAt(19500, Trk::F54);
			g_js.connected = true;
			Engine e;
			e.start(settingsFor({ca}), nullptr);
			waitLink(e);
			sleepS(1.6);
			auto cancel = std::make_shared<std::atomic<bool>>(false);
			auto th = runProbe(e, ca, cancel, true);
			for (int i = 0; i < 200 && A.count(Cam::isRecall) == 0; i++)
				sleepS(0.05);
			sleepS(0.05);
			double t = monoNow();
			e.uiStop();
			sleepS(1.0);
			int st = countAfter(A, t, Cam::isAnyStop);
			int mv = countAfter(A, t + 0.2, [](const Bytes &b) { return Cam::isHome(b) || Cam::isRecall(b) || Cam::isAbs(b); });
			INFO("Parar durante o teste: %d STOP(s); %d movimento(s) do teste depois; câmera ainda em movimento = %s", st, mv,
			     A.moving() ? "sim" : "não");
			EXPECT(st >= 1 && mv == 0, "Parar para a câmera e o teste");
			cancel->store(true);
			th.join();
			e.stop();
		}
		{
			std::printf("\n[Sonda-b] A câmera entra no ar durante o teste\n");
			Cam A(19502, Trk::F54, Spd::F0601);
			Camera ca = camAt(19502, Trk::F54);
			g_js.connected = false;
			Engine e;
			e.start(settingsFor({ca}, false), nullptr);
			waitLink(e);
			auto cancel = std::make_shared<std::atomic<bool>>(false);
			auto th = runProbe(e, ca, cancel, true);
			for (int i = 0; i < 200 && A.count(Cam::isRecall) == 0; i++)
				sleepS(0.05);
			double tl = monoNow();
			e.setLiveCameras({ca.id});
			sleepS(2.5);
			int after = countAfter(A, tl + 0.3, [](const Bytes &b) { return Cam::isHome(b) || Cam::isRecall(b) || Cam::isAbs(b); });
			int st = countAfter(A, tl, Cam::isAnyStop);
			INFO("depois de entrar no ar: %d movimento(s) do teste, %d STOP(s)", after, st);
			EXPECT(after == 0 && st >= 1, "o teste para sozinho (com STOP) quando a câmera entra no ar");
			cancel->store(true);
			th.join();
			e.stop();
		}
		{
			std::printf("\n[Sonda-c] Operador move durante o teste e o GameSir cai\n");
			Cam A(19504, Trk::F54, Spd::F0601);
			Camera ca = camAt(19504, Trk::F54);
			g_js.connected = true;
			Engine e;
			e.start(settingsFor({ca}), nullptr);
			waitLink(e);
			sleepS(1.6);
			auto cancel = std::make_shared<std::atomic<bool>>(false);
			auto th = runProbe(e, ca, cancel, true);
			sleepS(0.5);
			g_js.x = 0.8;
			sleepS(0.5);
			double tg = monoNow();
			g_js.connected = false;
			sleepS(0.4);
			int sg = countAfter(A, tg, Cam::isPtStop);
			INFO("GameSir caiu com o operador movendo durante o teste: %d STOP(s)", sg);
			EXPECT(sg >= 1, "queda do GameSir durante o teste manda STOP");
			g_js.x = 0;
			cancel->store(true);
			th.join();
			e.stop();
		}
	}

	// ======================================================== HTTP
	if (want("http")) {
		std::printf("\n[HTTP] Câmera com IA só pela página web: o operador assume\n");
		Cam A(19600, Trk::Nenhum);
		Web w(19680);
		w.delayMs = 700;
		Camera ca = camAt(19600);
		ca.trackCmd = TrackCmd::Http;
		ca.httpPort = 19680;
		g_js.connected = false;
		Engine e;
		e.start(settingsFor({ca}, false), nullptr);
		waitLink(e);
		e.setTracking(ca.id, true, Engine::Ask::Confirmado);
		sleepS(1.2);
		INFO("depois de ligar: página IA=%d painel=%d", (bool)w.tracking, e.trackingOn(ca.id));
		A.clear();
		double t = monoNow();
		e.setUiArrow(1, 0);
		double offAt = -1;
		for (int i = 0; i < 40; i++) {
			sleepS(0.05);
			e.setUiArrow(1, 0);
			if (offAt < 0 && !w.tracking)
				offAt = monoNow();
		}
		e.setUiArrow(0, 0);
		double dr = A.timeOf(Cam::isDrive);
		if (w.offAt > 0)
			offAt = w.offAt;
		INFO("primeiro comando de movimento %.0f ms depois; a página desligou a IA %.0f ms depois", (dr - t) * 1000,
		     offAt > 0 ? (offAt - t) * 1000 : -1.0);
		EXPECT(offAt > 0 && dr >= offAt, "HTTP: a IA desliga antes de o movimento manual começar");
		// página fora do ar: ligar
		std::printf("\n[HTTP] Página web fora do ar ao ligar\n");
		Camera cb = ca;
		cb.httpPort = 19681; // ninguém escuta
		Settings s = settingsFor({cb}, false);
		e.applySettings(s);
		sleepS(0.5);
		e.takeMessages();
		e.setTracking(cb.id, true, Engine::Ask::Confirmado);
		sleepS(2.8);
		auto m = e.takeMessages();
		dumpMsgs(m);
		INFO("painel IA=%d com a página fora do ar", e.trackingOn(cb.id));
		EXPECT(!e.trackingOn(cb.id), "o painel não fica \"IA ligada\" quando o comando falhou");
		e.stop();
	}

	// ======================================================== 12. corrida IA x manual
	if (want("p12-corrida")) {
		std::printf("\n[P12] Corrida: ligar IA, setas, analógico e controle remoto ao mesmo tempo (300 rodadas)\n");
		Rig r(19700);
		r.start();
		r.A.aiMoves = false;
		std::atomic<bool> go{true};
		std::thread remote([&] {
			int i = 0;
			while (go) {
				sleepS(0.37);
				if (++i % 5 == 0)
					r.A.setTracking(!r.A.isTracking());
			}
		});
		std::thread stick([&] {
			int i = 0;
			while (go) {
				g_js.x = (i++ % 3 == 0) ? 0.8 : 0.0;
				sleepS(0.07);
			}
			g_js.x = 0;
		});
		for (int i = 0; i < 300; i++) {
			if (i % 2 == 0)
				r.e.setTracking(r.ca.id, true, Engine::Ask::Confirmado);
			else
				r.e.setUiArrow(i % 4 == 1 ? 1 : 0, 0);
			sleepS(0.013 * (i % 7));
		}
		go = false;
		remote.join();
		stick.join();
		r.e.setUiArrow(0, 0);
		sleepS(3);
		int drv = r.A.countWhileTracking(Cam::isDrive), stp = r.A.countWhileTracking(Cam::isAnyStop);
		INFO("comandos de movimento manual que chegaram com a câmera rastreando: %d; STOPs com a câmera rastreando: %d", drv,
		     stp);
		INFO("fim: painel IA=%d câmera IA=%d", r.e.trackingOn(r.ca.id), r.A.isTracking());
		EXPECT(r.e.trackingOn(r.ca.id) == r.A.isTracking(), "depois da corrida, painel e câmera concordam (3 s)");
	}

	// ======================================================== auditoria da 1.2.1 (cenários A1 a A16, N01, S1 a S4)
	if (want("a1-troca-cancela-agendada")) {
		std::printf("\n[A1] IA agendada na A; o operador troca para a B e mexe na B (A fora do ar)\n");
		Rig r(19800);
		r.start();
		r.e.recallPresetOn(r.ca.id, 5, true);
		sleepS(0.2);
		r.e.setActiveCamera(r.cb.id);
		sleepS(0.4);
		g_js.x = 0.8;
		sleepS(1.0);
		g_js.x = 0;
		sleepS(4);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(!r.A.isTracking(), "trocar de câmera cancela a IA agendada da câmera anterior");
		EXPECT(hasMsg(m, "você trocou de câmera"), "o painel avisa que a IA agendada foi cancelada");
	}
	if (want("a2-foco-cancela-agendada")) {
		std::printf("\n[A2] IA agendada; o operador ajusta o foco à mão durante a viagem\n");
		Rig r(19810);
		r.start();
		r.e.recallPresetOn(r.ca.id, 5, true);
		sleepS(0.3);
		for (int i = 0; i < 10; i++) {
			r.e.setUiFocus(1);
			sleepS(0.1);
		}
		r.e.setUiFocus(0);
		sleepS(4);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(!r.A.isTracking(), "foco manual cancela a IA agendada");
	}
	if (want("a6-parar-sem-mentir")) {
		std::printf("\n[A6a] Parar com a IA ligada e a rede caída (a câmera continua rastreando)\n");
		{
			Rig r(19820);
			r.start();
			r.aiOn();
			sleepS(2.5);
			r.e.takeMessages();
			r.A.drop = true;
			sleepS(10); // o plug-in percebe a queda
			r.e.uiStop();
			sleepS(0.3);
			auto m = r.e.takeMessages();
			dumpMsgs(m);
			EXPECT(!(hasMsg(m, "Movimentos parados") && r.A.isTracking()),
			       "não diz \"Movimentos parados\" com a câmera ainda rastreando");
			EXPECT(hasMsg(m, "NÃO chegou") && hasMsg(m, "NÃO foi desligado"), "diz que a parada e o desligar não chegaram");
			r.A.drop = false;
		}
		std::printf("\n[A6b] Parar com a IA pela página web e a página travada\n");
		{
			Cam A(19824, Trk::Nenhum);
			Web w(19884);
			Camera ca = camAt(19824);
			ca.trackCmd = TrackCmd::Http;
			ca.httpPort = 19884;
			g_js.connected = false;
			Engine e;
			e.start(settingsFor({ca}, false), nullptr);
			waitLink(e);
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(1.5);
			w.ignoreCommands = true;
			w.delayMs = 2500; // a página não responde a tempo
			e.takeMessages();
			e.uiStop();
			sleepS(0.4);
			auto m = e.takeMessages();
			dumpMsgs(m);
			EXPECT(!hasMsg(m, "Rastreamento por IA desligado"), "não diz \"desligado\" antes de a página confirmar");
			EXPECT(hasMsg(m, "aguarde a confirmação"), "a mensagem do Parar diz que o desligar ainda depende da página");
			sleepS(3.5);
			m = e.takeMessages();
			dumpMsgs(m);
			EXPECT(hasMsg(m, "não respondeu"), "sem resposta da página: avisa que não dá para saber se desligou");
			w.delayMs = 0;
			e.stop();
		}
		std::printf("\n[A6c] Parar com a IA pela página web: a página responde 200, mas não desliga\n");
		for (int k = 0; k < 2; k++) {
			// k = 0: textos da página ainda não aprendidos (sem como conferir); k = 1: página que mostra o estado
			Cam A(19828 + k, Trk::Nenhum);
			Web w(19886 + k);
			Camera ca = camAt(19828 + k);
			ca.trackCmd = TrackCmd::Http;
			ca.httpPort = 19886 + k;
			ca.trackStatus = k == 1; // o teste de recursos provou que o texto muda com o estado
			g_js.connected = false;
			Engine e;
			e.start(settingsFor({ca}, false), nullptr);
			waitLink(e);
			if (k == 1) { // um ciclo ligar/desligar com a página obedecendo: o plug-in aprende os dois textos
				e.setTracking(ca.id, true, Engine::Ask::Confirmado);
				sleepS(0.8);
				e.setTracking(ca.id, false, Engine::Ask::Confirmado);
				sleepS(0.8);
			}
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(0.8);
			w.ignoreCommands = true; // daqui em diante a página aceita (200) e não obedece
			e.takeMessages();
			e.uiStop();
			sleepS(1.0);
			auto m = e.takeMessages();
			dumpMsgs(m);
			EXPECT(w.tracking, "(a página continua rastreando)");
			EXPECT(!hasMsg(m, "confirmado pela página"), "não diz \"confirmado\" com a página ainda rastreando");
			if (k == 1) {
				EXPECT(hasMsg(m, "AINDA LIGADO"), "página que mostra o estado: avisa que o rastreamento continua ligado");
				EXPECT(e.status().trackingUnknown, "o botão fica IA? (nenhum reforço de parada; o próximo movimento tenta de novo)");
			} else {
				EXPECT(hasMsg(m, "a página aceitou o comando"), "sem como conferir: diz só que a página aceitou");
			}
			e.stop();
		}
		std::printf("\n[S4] Parar com a IA ligada em outra câmera (não a ativa)\n");
		{
			Cam A(19826, Trk::F54), B(19827, Trk::Nenhum);
			Camera ca = camAt(19826, Trk::F54), cb = camAt(19827);
			g_js.connected = false;
			Engine e;
			Settings s = settingsFor({ca, cb}, false);
			e.start(s, nullptr);
			waitLink(e);
			sleepS(2.6);
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(0.5);
			e.setActiveCamera(cb.id);
			sleepS(1.0);
			e.takeMessages();
			e.uiStop();
			sleepS(0.3);
			auto m = e.takeMessages();
			dumpMsgs(m);
			EXPECT(A.isTracking(), "Parar vale para a câmera ativa: a IA da outra continua (como antes)");
			std::string other = "continua ligado em: " + ca.name;
			EXPECT(hasMsg(m, other.c_str()), "a mensagem diz em qual câmera o rastreamento continua ligado");
			e.stop();
		}
	}
	if (want("a7-velocidade-desconhecido")) {
		std::printf("\n[A7] Limite de velocidade \"no ar\": fora, no ar e sem saber se está no ar\n");
		int speeds[3] = {0, 0, 0};
		for (int k = 0; k < 3; k++) {
			Rig r(19830 + 2 * k);
			r.start([](Settings &s) {
				s.liveLimitSpeed = true;
				s.liveSpeedPercent = 30;
			});
			if (k == 1)
				r.e.setLiveCameras({r.ca.id});
			if (k == 2)
				r.e.setLiveCameras({}, {r.ca.id});
			r.A.clear();
			g_js.x = 1.0;
			sleepS(0.8);
			g_js.x = 0;
			sleepS(0.3);
			for (auto &p : r.A.log())
				if (Cam::isDrive(p.b))
					speeds[k] = std::max(speeds[k], (int)p.b[4]);
		}
		INFO("velocidade máxima do pan enviada: fora=%d, no ar=%d, sem saber=%d", speeds[0], speeds[1], speeds[2]);
		EXPECT(speeds[1] < speeds[0], "no ar: velocidade limitada");
		EXPECT(speeds[2] > 0 && speeds[2] <= speeds[1], "sem saber se está no ar: o mesmo limite do no ar");
	}
	if (want("a10-pergunta-no-ar")) {
		std::printf("\n[A10] Teste de recursos (A3, sem estado): a câmera entra no ar com a pergunta \"ligou?\" na tela\n");
		Cam A(19840, Trk::FA3);
		Camera ca = camAt(19840);
		g_js.connected = false;
		Engine e;
		e.start(settingsFor({ca}, false), nullptr);
		waitLink(e);
		auto cancel = std::make_shared<std::atomic<bool>>(false);
		FeatureProbeOptions o;
		o.presetSlot = -1;
		o.cancel = cancel.get();
		o.mayMove = [&e, id = ca.id] { return e.liveInfo(id) != LiveInfo::NoAr; };
		std::atomic<int> aborted{0};
		// como a janela: espera o operador (6 s), consultando "abort" a cada 200 ms
		o.ask = [&aborted](const std::string &, const std::function<bool()> &abort) {
			double t = monoNow();
			while (monoNow() - t < 6.0) {
				if (abort && abort()) {
					aborted++;
					return false;
				}
				sleepS(0.2);
			}
			return true;
		};
		e.setProbing(ca.id, true, cancel);
		FeatureReport rep;
		std::thread th([&] { rep = probeFeatures(ca, o); });
		for (int i = 0; i < 100 && !A.isTracking(); i++)
			sleepS(0.05);
		sleepS(0.8);
		double liveAt = monoNow();
		e.setLiveCameras({ca.id});
		double offAt = -1;
		for (int i = 0; i < 160 && offAt < 0; i++) {
			if (!A.isTracking())
				offAt = monoNow();
			sleepS(0.05);
		}
		th.join();
		e.setProbing(ca.id, false);
		for (auto &l : rep.lines)
			INFO("%s", l.c_str());
		INFO("a IA ficou ligada no ar por %.2f s", offAt > 0 ? offAt - liveAt : -1.0);
		EXPECT(offAt > 0 && offAt - liveAt < 0.6, "câmera no ar durante a pergunta: o teste desliga a IA em menos de 0,6 s");
		EXPECT(aborted == 1 && rep.stoppedOnAir, "a pergunta foi retirada e o teste parou por causa do no ar");
		EXPECT(!rep.trackLeftOn, "pergunta interrompida não vira \"ligou e não desligou\"");
		e.stop();
	}
	if (want("a11-http-fora-do-ar")) {
		std::printf("\n[A11/N01] IA pela página web, estado IA? e página fora do ar: o operador continua no comando\n");
		Cam A(19850, Trk::Nenhum);
		Camera ca = camAt(19850);
		ca.trackCmd = TrackCmd::Http;
		ca.httpPort = 19851; // ninguém escuta
		g_js.connected = false;
		Engine e;
		e.start(settingsFor({ca}, false), nullptr);
		waitLink(e);
		sleepS(0.5);
		A.clear();
		e.takeMessages();
		double t = monoNow();
		for (int i = 0; i < 40; i++) {
			e.setUiArrow(1, 0);
			sleepS(0.1);
		}
		e.setUiArrow(0, 0);
		sleepS(0.5);
		double d = firstAfter(A, t, Cam::isDrive);
		auto m = e.takeMessages();
		int fails = 0;
		for (auto &x : m)
			if (x.find("não respondeu") != std::string::npos)
				fails++;
		dumpMsgs(m);
		INFO("1º comando de movimento %.0f ms depois de apertar a seta; avisos de falha da página: %d",
		     d > 0 ? (d - t) * 1000 : -1.0, fails);
		EXPECT(d > 0 && d - t < 2.5, "o movimento sai (no máximo depois da espera de 2 s pelo \"desligar\")");
		EXPECT(A.count(Cam::isDrive) >= 10, "a seta segurada continua movendo a câmera");
		EXPECT(fails == 1, "o aviso de página fora do ar aparece uma vez (antes, dezenas)");
		EXPECT(!A.driving(), "ao soltar, a câmera para");
		// segunda vez: o movimento sai na hora (não espera mais a página)
		A.clear();
		t = monoNow();
		for (int i = 0; i < 5; i++) {
			e.setUiArrow(-1, 0);
			sleepS(0.1);
		}
		e.setUiArrow(0, 0);
		sleepS(0.4);
		d = firstAfter(A, t, Cam::isDrive);
		INFO("2º movimento: %.0f ms", d > 0 ? (d - t) * 1000 : -1.0);
		EXPECT(d > 0 && d - t < 0.3, "com a página fora do ar, o próximo movimento sai sem esperar");
		e.stop();
	}
	if (want("a11b-http-volta")) {
		std::printf("\n[A11b] Página web volta a responder: depois da 1ª resposta, o movimento volta a esperar o \"desligar\"\n");
		Cam A(19860, Trk::Nenhum);
		Camera ca = camAt(19860);
		ca.trackCmd = TrackCmd::Http;
		ca.httpPort = 19861;
		g_js.connected = false;
		Engine e;
		e.start(settingsFor({ca}, false), nullptr);
		waitLink(e);
		sleepS(0.5);
		for (int i = 0; i < 8; i++) { // página fora do ar: falha e libera
			e.setUiArrow(1, 0);
			sleepS(0.1);
		}
		e.setUiArrow(0, 0);
		sleepS(0.6);
		{
			Web w(19861); // a página volta
			w.tracking = true;
			sleepS(0.3);
			e.takeMessages();
			A.clear();
			double t = monoNow();
			for (int i = 0; i < 12; i++) {
				e.setUiArrow(1, 0);
				sleepS(0.1);
			}
			e.setUiArrow(0, 0);
			sleepS(0.5);
			double d = firstAfter(A, t, Cam::isDrive);
			dumpMsgs(e.takeMessages());
			double off = w.offAt.load();
			INFO("página desligou %.0f ms depois; 1º movimento %.0f ms depois", off > 0 ? (off - t) * 1000 : -1.0,
			     d > 0 ? (d - t) * 1000 : -1.0);
			EXPECT(!w.tracking, "a página recebeu o \"desligar\"");
			EXPECT(d > 0 && off > 0, "o movimento saiu");
			// a página respondeu: daqui em diante o 1º movimento volta a esperar o "desligar" (proteção do R12)
			e.setTracking(ca.id, true, Engine::Ask::Confirmado);
			sleepS(0.6);
			EXPECT(w.tracking, "ligada pela página");
			w.delayMs = 400;
			w.offAt = -1;
			A.clear();
			t = monoNow();
			for (int i = 0; i < 12; i++) {
				e.setUiArrow(1, 0);
				sleepS(0.1);
			}
			e.setUiArrow(0, 0);
			sleepS(0.5);
			d = firstAfter(A, t, Cam::isDrive);
			off = w.offAt.load();
			INFO("página desligou %.0f ms depois; 1º movimento %.0f ms depois", off > 0 ? (off - t) * 1000 : -1.0,
			     d > 0 ? (d - t) * 1000 : -1.0);
			EXPECT(off > 0 && d > off, "o movimento esperou a página desligar a IA");
			w.delayMs = 0;
		}
		e.stop();
	}
	if (want("a15-velocidade-original")) {
		std::printf("\n[A15/R06] Velocidade original da câmera (20) diferente da barra (12)\n");
		Cam c(19870, Trk::Nenhum, Spd::F0601);
		{
			std::lock_guard<std::mutex> g(c.mu);
			c.grade = 20;
		}
		FeatureProbeOptions o;
		o.presetSlot = 0; // perto do Home: não dá prova; mesmo assim a velocidade foi mexida
		o.settleMs = 300;
		o.maxTravelMs = 9000;
		o.presetGradeAfter = 12;
		auto rep = probeFeatures(camAt(19870), o);
		bool warned = false;
		for (auto &l : rep.lines) {
			INFO("%s", l.c_str());
			warned = warned || l.find("Alterado na câmera: velocidade") != std::string::npos;
		}
		INFO("velocidade da câmera: antes 20, depois %d", c.getGrade());
		EXPECT(c.getGrade() == 12, "termina com a velocidade da barra Preset (nem a máxima nem a mínima do teste)");
		EXPECT(warned, "o resultado avisa que a velocidade gravada na câmera mudou (a original não pode ser lida)");
	}
	if (want("a16-sonda-pagina-cancelada")) {
		std::printf("\n[A16] Teste pela página web cancelado durante a 1ª leitura: o \"ligar\" não sai\n");
		Cam c(19880, Trk::Nenhum);
		Web w(19881);
		w.delayMs = 700;
		Camera ca = camAt(19880);
		ca.httpPort = 19881;
		auto cancel = std::make_shared<std::atomic<bool>>(false);
		FeatureProbeOptions o;
		o.presetSlot = -1;
		o.cancel = cancel.get();
		std::atomic<bool> everOn{false};
		std::thread th([&] { probeFeatures(ca, o); });
		for (int i = 0; i < 200 && w.hits == 0; i++)
			sleepS(0.02);
		cancel->store(true); // a 1ª leitura da página está em andamento
		for (int i = 0; i < 100; i++) {
			everOn = everOn || w.tracking;
			sleepS(0.03);
		}
		th.join();
		INFO("pedidos à página: %d", w.hits.load());
		EXPECT(!everOn && !w.tracking, "cancelado: a página não recebeu o \"ligar\"");
	}
	if (want("s1-aplicar-com-analogico")) {
		std::printf("\n[S1] \"Aplicar configurações\" que reconecta a câmera ativa com o analógico inclinado\n");
		Rig r(19890);
		r.start();
		g_js.x = 0.8;
		sleepS(0.8);
		EXPECT(r.A.driving(), "a câmera anda pelo analógico");
		Settings s = *r.e.settings();
		s.cameras[0].healthCheck = !s.cameras[0].healthCheck; // muda a conexão: reconecta
		r.e.applySettings(s);
		waitLink(r.e);
		sleepS(1.5);
		bool moved = r.A.driving();
		INFO("depois de aplicar, com o analógico ainda inclinado: câmera andando = %s", moved ? "sim" : "não");
		EXPECT(!moved, "não volta a mover sem o analógico passar pelo centro");
		g_js.x = 0;
		sleepS(0.4);
		g_js.x = 0.8;
		sleepS(0.6);
		EXPECT(r.A.driving(), "depois de passar pelo centro, volta a mover");
		g_js.x = 0;
		sleepS(0.4);
	}

	// ======================================================== v1.2.3: joystick ativo/desativado (GameSir livre)
	auto setJoy = [](Engine &e, bool on) {
		Settings s = *e.settings();
		s.joystickEnabled = on;
		e.applySettings(s);
	};
	if (want("j1-desativar-em-movimento")) {
		std::printf("\n[J1] Desativar o joystick com o analógico movendo a câmera\n");
		Rig r(19900);
		r.start();
		g_js.x = 0.8;
		sleepS(0.6);
		EXPECT(r.A.driving(), "a câmera anda pelo analógico");
		r.e.takeMessages();
		int s0 = g_js.suspends;
		double t = monoNow();
		setJoy(r.e, false);
		sleepS(0.4);
		double ts = firstAfter(r.A, t, Cam::isPtStop);
		INFO("STOP %.0f ms depois de desativar", ts > 0 ? (ts - t) * 1000 : -1.0);
		EXPECT(ts > 0 && ts - t < 0.1, "o movimento do GameSir termina com STOP em menos de 100 ms");
		EXPECT(!r.A.driving(), "a câmera parou");
		EXPECT(g_js.suspends == s0 + 1 && !g_js.held, "o plug-in soltou o controle (DirectInput fechado)");
		long long p0 = g_js.polls;
		double t2 = monoNow();
		sleepS(1.5); // o analógico continua inclinado no controle (o outro programa está usando)
		EXPECT(g_js.polls == p0, "desativado: nenhuma leitura do controle");
		EXPECT(countAfter(r.A, t2, Cam::isDrive) == 0, "nenhum comando de movimento residual");
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(hasMsg(m, "Joystick desativado"), "o painel avisa que o joystick foi desativado");
		EXPECT(!hasMsg(m, "Parada de segurança") && !hasMsg(m, "Controle desconectado"),
		       "desativar não é tratado como queda do controle");
		EXPECT(!r.e.settings()->joystickEnabled, "a preferência ficou desativada");
		g_js.x = 0;
	}
	if (want("j2-desativado-sem-mexer-no-resto")) {
		std::printf("\n[J2] Joystick desativado: IA, setas do painel, atalhos e presets continuam iguais\n");
		Rig r(19910);
		r.start();
		r.aiOn();
		sleepS(2.0);
		r.A.clear();
		setJoy(r.e, false);
		sleepS(1.0);
		EXPECT(r.A.isTracking() && r.e.trackingOn(r.ca.id), "desativar o joystick não desliga a IA");
		EXPECT(r.A.countWhileTracking(Cam::isAnyStop) == 0, "nenhum STOP para a câmera rastreando");
		// setas do painel (mouse)
		r.A.clear();
		for (int i = 0; i < 6; i++) {
			r.e.setUiArrow(1, 0);
			sleepS(0.1);
		}
		EXPECT(r.A.driving(), "as setas do painel movem a câmera");
		r.e.setUiArrow(0, 0);
		sleepS(0.3);
		EXPECT(!r.A.driving(), "ao soltar a seta, a câmera para");
		// atalho do OBS (teclado)
		r.e.setHotkeyHold(HotkeyHold::PanDireita, true);
		sleepS(0.5);
		EXPECT(r.A.driving(), "o atalho de teclado move a câmera");
		r.e.setHotkeyHold(HotkeyHold::PanDireita, false);
		sleepS(0.3);
		EXPECT(!r.A.driving(), "ao soltar o atalho, a câmera para");
		// preset
		int rc = r.A.count(Cam::isRecall);
		r.e.uiRecallPreset(2, Engine::Ask::Confirmado);
		sleepS(0.4);
		EXPECT(r.A.count(Cam::isRecall) == rc + 1, "preset pelo painel funciona");
		r.e.uiStop();
		sleepS(0.3);
		EXPECT(!r.A.moving(), "Parar funciona com o joystick desativado");
	}
	if (want("j3-reativar-inclinado")) {
		std::printf("\n[J3] Reativar com o analógico inclinado (e um botão apertado)\n");
		Rig r(19920);
		r.start();
		setJoy(r.e, false);
		sleepS(0.5);
		g_js.x = 0.8;   // o outro programa usa o controle: o analógico está inclinado
		g_js.button = 2; // e o X (Parar) está apertado
		r.A.clear();
		r.e.takeMessages();
		setJoy(r.e, true);
		sleepS(1.5);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(r.A.count(Cam::isDrive) == 0 && !r.A.driving(), "analógico inclinado ao reativar: a câmera não se move");
		EXPECT(hasMsg(m, "solte-o no centro"), "o painel pede para soltar o analógico");
		EXPECT(r.e.status().waitingNeutral, "a linha de estado mostra \"Solte o analógico\"");
		EXPECT(!hasMsg(m, "Movimentos parados"), "o botão que já estava apertado não disparou");
		g_js.button = -1;
		g_js.x = 0;
		sleepS(0.3);
		EXPECT(!r.e.status().waitingNeutral, "analógico no centro: liberado");
		g_js.x = 0.8;
		sleepS(0.5);
		EXPECT(r.A.driving(), "depois do centro, o analógico move a câmera");
		g_js.x = 0;
		sleepS(0.3);
		pressButton(2);
		sleepS(0.3);
		EXPECT(hasMsg(r.e.takeMessages(), "Movimentos parados"), "o botão solto e apertado de novo funciona");
	}
	if (want("j4-reativar-centro")) {
		std::printf("\n[J4] Reativar com o analógico no centro\n");
		Rig r(19930);
		r.start();
		setJoy(r.e, false);
		sleepS(0.5);
		g_js.x = 0;
		setJoy(r.e, true);
		sleepS(1.0);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(hasMsg(m, "Joystick ativado") && hasMsg(m, "Controle conectado"), "reativado e conectado de novo");
		EXPECT(!r.e.status().waitingNeutral, "sem espera: o analógico já estava no centro");
		EXPECT(r.A.count(Cam::isDrive) == 0, "nenhum movimento sozinho ao reativar");
		g_js.x = 0.8;
		sleepS(0.5);
		EXPECT(r.A.driving(), "o analógico move a câmera");
		g_js.x = 0;
		sleepS(0.3);
		EXPECT(!r.A.driving(), "ao soltar, para");
	}
	if (want("j5-reativar-sem-controle")) {
		std::printf("\n[J5] Reativar com o GameSir indisponível (desligado ou com outro problema)\n");
		Rig r(19940);
		r.start();
		setJoy(r.e, false);
		sleepS(0.5);
		g_js.connected = false;
		r.e.takeMessages();
		setJoy(r.e, true);
		sleepS(5.0);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(hasMsg(m, "não foi encontrado"), "avisa que o GameSir não foi encontrado");
		EXPECT(r.e.settings()->joystickEnabled, "a preferência continua \"ativo\" (não muda sozinha)");
		EXPECT(r.A.count(Cam::isDrive) == 0, "nenhum movimento");
		g_js.connected = true; // o controle volta: o plug-in continua procurando
		sleepS(1.0);
		EXPECT(hasMsg(r.e.takeMessages(), "Controle conectado"), "quando o controle aparece, o plug-in volta a usá-lo");
	}
	if (want("j6-desconectar-reconectar")) {
		std::printf("\n[J6] Joystick ativo: GameSir desconecta no meio do movimento e volta inclinado\n");
		Rig r(19950);
		r.start();
		g_js.x = 0.8;
		sleepS(0.6);
		double t = monoNow();
		g_js.connected = false;
		sleepS(0.5);
		double ts = firstAfter(r.A, t, Cam::isPtStop);
		EXPECT(ts > 0 && ts - t < 0.3 && !r.A.driving(), "queda do controle: STOP (como na v1.2.2)");
		r.A.clear();
		g_js.connected = true; // volta com o analógico ainda inclinado
		sleepS(1.2);
		EXPECT(r.A.count(Cam::isDrive) == 0, "voltou inclinado: não move até passar pelo centro");
		g_js.x = 0;
		sleepS(0.3);
		g_js.x = 0.8;
		sleepS(0.5);
		EXPECT(r.A.driving(), "depois do centro, move");
		g_js.x = 0;
		sleepS(0.3);
	}
	if (want("j7-alternar-varias-vezes")) {
		std::printf("\n[J7] Ativar e desativar 20 vezes com o analógico mexendo\n");
		Rig r(19960);
		r.start();
		int s0 = g_js.suspends, badDrives = 0;
		for (int i = 0; i < 20; i++) {
			g_js.x = (i % 3) ? 0.7 : 0.0;
			setJoy(r.e, false);
			sleepS(0.25);
			double t = monoNow();
			sleepS(0.3);
			badDrives += countAfter(r.A, t, Cam::isDrive);
			if (r.A.driving())
				badDrives++;
			g_js.x = 0;
			setJoy(r.e, true);
			sleepS(0.4);
		}
		INFO("solturas do controle: %d; movimentos com o joystick desativado: %d", g_js.suspends - s0, badDrives);
		EXPECT(g_js.suspends - s0 == 20, "cada desativação soltou o controle");
		EXPECT(badDrives == 0, "nenhum movimento com o joystick desativado");
		EXPECT(!r.A.driving(), "a câmera terminou parada");
	}

	// ======================================================== v1.2.4: correções da auditoria da 1.2.3 (M1 e B2)
	if (want("j8-zona-morta-baixa")) {
		std::printf("\n[J8] Zona morta 0%% e 1%% (abaixo do piso de 2%%): o centro é reconhecido em Pan, Tilt e Zoom\n");
		const char *axisName[3] = {"Pan", "Tilt", "Zoom"};
		auto axisRef = [](int a) -> std::atomic<double> & { return a == 0 ? g_js.x : a == 1 ? g_js.y : g_js.z; };
		for (int axis = 0; axis < 3; axis++) {
			for (double dz : {0.0, 0.01}) {
				std::printf("  - %s, zona morta %.0f%%\n", axisName[axis], dz * 100);
				Rig r(19970 + axis * 4 + (dz > 0 ? 2 : 0));
				auto &v = axisRef(axis);
				v = 0.015; // folga natural do analógico (1,5%): dentro do piso de 2%
				r.start([dz](Settings &s) {
					s.motion.pan.deadzone = dz;
					s.motion.tilt.deadzone = dz;
					s.motion.zoom.deadzone = dz;
				});
				EXPECT(!r.e.status().waitingNeutral, "ao abrir o OBS: centro reconhecido (antes: \"Solte o analógico\" sem fim)");
				setJoy(r.e, false);
				sleepS(0.4);
				setJoy(r.e, true);
				sleepS(1.2);
				EXPECT(!r.e.status().waitingNeutral, "ao reativar: centro reconhecido");
				r.A.clear();
				v = 0.9;
				sleepS(0.7);
				bool moved = axis == 2 ? r.A.count(Cam::isZoomMove) > 0 : r.A.driving();
				v = 0.015;
				sleepS(0.4);
				EXPECT(moved, "o GameSir move a câmera (o eixo testado)");
				v = 0;
			}
		}
		std::printf("  - limites: zona morta 0%% com 3%% de inclinação; zona morta 5%% com 4%% e 6%%\n");
		Rig r(19984);
		r.start([](Settings &s) { s.motion.pan.deadzone = 0.0; });
		auto reactivateWith = [&](double x) {
			setJoy(r.e, false);
			sleepS(0.3);
			g_js.x = x;
			setJoy(r.e, true);
			sleepS(1.0);
			return r.e.status().waitingNeutral;
		};
		EXPECT(reactivateWith(0.03), "zona morta 0%, analógico a 3%: fora do piso de 2%, espera o centro");
		g_js.x = 0.019;
		sleepS(0.3);
		EXPECT(!r.e.status().waitingNeutral, "voltou para 1,9%: centro reconhecido");
		{
			Settings s = *r.e.settings();
			s.motion.pan.deadzone = 0.05; // acima do piso: vale a configuração
			r.e.applySettings(s);
		}
		EXPECT(!reactivateWith(0.04), "zona morta 5%, analógico a 4%: centro (respeita a configuração)");
		EXPECT(reactivateWith(0.06), "zona morta 5%, analógico a 6%: espera o centro");
		g_js.x = 0;
		sleepS(0.3);
		EXPECT(!r.e.status().waitingNeutral, "no centro: liberado");
	}
	if (want("j9-queda-esperando-centro")) {
		std::printf("\n[J9] GameSir cai enquanto o plug-in espera o centro (e com o X apertado)\n");
		Rig r(19990);
		r.start();
		setJoy(r.e, false);
		sleepS(0.3);
		g_js.x = 0.8;
		g_js.button = 2; // X (Parar) apertado
		setJoy(r.e, true);
		sleepS(1.2);
		EXPECT(r.e.status().waitingNeutral, "reativado inclinado: espera o centro");
		g_js.connected = false;
		sleepS(0.8);
		auto st = r.e.status();
		EXPECT(!st.joystickConnected && !st.waitingNeutral, "sem controle: o painel não pede \"Solte o analógico\"");
		r.A.clear();
		r.e.takeMessages();
		g_js.connected = true; // volta ainda inclinado e com o X apertado
		sleepS(1.2);
		auto m = r.e.takeMessages();
		dumpMsgs(m);
		EXPECT(r.e.status().waitingNeutral, "na volta: espera o centro de novo");
		EXPECT(r.A.count(Cam::isDrive) == 0, "na volta inclinado: nenhum movimento");
		EXPECT(!hasMsg(m, "Movimentos parados"), "o X que já estava apertado não disparou");
		g_js.button = -1;
		g_js.x = 0;
		sleepS(0.3);
		EXPECT(!r.e.status().waitingNeutral, "analógico no centro: liberado");
		g_js.x = 0.8;
		sleepS(0.5);
		EXPECT(r.A.driving(), "depois do centro, move");
		g_js.x = 0;
		sleepS(0.3);
		pressButton(2);
		sleepS(0.3);
		EXPECT(hasMsg(r.e.takeMessages(), "Movimentos parados"), "X solto e apertado de novo: funciona");
	}

	std::printf("\nRESULTADO: %d falha(s) (%d verificações)\n", g_bad, g_good + g_bad);
	return g_bad ? 1 : 0;
}
