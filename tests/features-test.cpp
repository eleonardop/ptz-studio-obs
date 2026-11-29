// PTZ Studio OBS - testes do teste de recursos, do rastreamento por IA e da velocidade do preset,
// com câmeras SIMULADAS de vários tipos (Linux). Uso: ./features-test [nome-do-cenário]
// Compilar SEM src/platform/joystick-dinput.cpp (o controle simulado vem daqui).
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
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ptz;
using namespace std::chrono_literals;

static int g_fail = 0;
#define CHECK(c, msg)                                                          \
	do {                                                                   \
		bool ok_ = (c);                                                \
		if (!ok_)                                                      \
			g_fail++;                                              \
		std::printf("  %s %s\n", ok_ ? "[ok]    " : "[FALHOU]", msg); \
	} while (0)

namespace ptz {
class NoJoy final : public Joystick {
public:
	void setWindow(void *) override {}
	void setPreferred(const std::string &) override {}
	bool poll(InputSnapshot &) override { return false; }
	bool connected() const override { return false; }
	std::string name() const override { return ""; }
	std::vector<std::string> deviceNames() override { return {}; }
	void shutdown() override {}
};
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<NoJoy>();
}
} // namespace ptz

// ---------------------------------------------------------------- câmera simulada com posição
enum class TrackKind { Nenhum, Formato54, FormatoA3, AceitaTudo };
enum class SpeedKind { Nenhum, F0601, Sony };

struct Cam {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true};
	TrackKind track;
	SpeedKind speed;
	bool positionInquiry;
	std::mutex mu;
	// estado
	double pan = 0, tilt = 0, tp = 0, tt = 0, rate = 0; // posição, alvo, unidades/s
	int grade = 12, gradeSony[256];
	bool tracking = false;
	std::vector<std::pair<double, Bytes>> rx;

	Cam(int port, TrackKind t, SpeedKind s, bool pos = true) : track(t), speed(s), positionInquiry(pos)
	{
		for (auto &g : gradeSony)
			g = 12;
		fd = ::socket(AF_INET, SOCK_DGRAM, 0);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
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
	}
	void step(double dt)
	{
		auto go = [&](double &v, double target) {
			double d = target - v, m = rate * dt;
			v = std::fabs(d) <= m ? target : v + (d > 0 ? m : -m);
		};
		go(pan, tp);
		go(tilt, tt);
	}
	void loop()
	{
		double last = monoNow();
		while (run) {
			pollfd pf{fd, POLLIN, 0};
			int pr = ::poll(&pf, 1, 5);
			double now = monoNow();
			{
				std::lock_guard<std::mutex> g(mu);
				step(now - last);
			}
			last = now;
			if (pr <= 0)
				continue;
			uint8_t b[256];
			sockaddr_in fr{};
			socklen_t l = sizeof fr;
			auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&fr, &l);
			if (n <= 0)
				continue;
			Bytes p(b, b + n);
			std::lock_guard<std::mutex> g(mu);
			rx.emplace_back(now, p);
			auto reply = [&](Bytes r) { ::sendto(fd, r.data(), r.size(), 0, (sockaddr *)&fr, l); };
			auto ok = [&] {
				reply({0x90, 0x41, 0xFF});
				reply({0x90, 0x51, 0xFF});
			};
			auto syntax = [&] { reply({0x90, 0x60, 0x02, 0xFF}); };
			bool aceitaTudo = track == TrackKind::AceitaTudo;
			// consultas
			if (n >= 4 && b[1] == 0x09) {
				if (b[2] == 0x00 && b[3] == 0x02)
					reply({0x90, 0x50, 0, 1, 5, 0x10, 0, 1, 2, 0xFF});
				else if (b[2] == 0x04 && b[3] == 0x47)
					reply({0x90, 0x50, 0x01, 0x00, 0x00, 0x00, 0xFF});
				else if (b[2] == 0x06 && b[3] == 0x12 && positionInquiry) {
					auto w = [](double v) { return (uint16_t)(int16_t)std::lround(v); };
					uint16_t P = w(pan), T = w(tilt);
					reply({0x90, 0x50, uint8_t(P >> 12 & 15), uint8_t(P >> 8 & 15), uint8_t(P >> 4 & 15), uint8_t(P & 15),
					       uint8_t(T >> 12 & 15), uint8_t(T >> 8 & 15), uint8_t(T >> 4 & 15), uint8_t(T & 15), 0xFF});
				} else if (b[2] == 0x7E && b[3] == 0x11 && n > 4 && b[4] == 0x54 && track == TrackKind::Formato54)
					reply({0x90, 0x50, uint8_t(tracking ? 2 : 3), 0xFF});
				else
					syntax();
				continue;
			}
			// rastreamento
			if (n == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0x54) {
				if (track == TrackKind::Formato54) {
					tracking = b[4] == 2;
					ok();
				} else if (aceitaTudo)
					ok();
				else
					syntax();
				continue;
			}
			if (n == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0xA3) {
				if (track == TrackKind::FormatoA3) {
					tracking = b[4] != 0;
					ok();
				} else if (aceitaTudo)
					ok();
				else
					syntax();
				continue;
			}
			// velocidade do preset
			if (n == 6 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) {
				if (speed == SpeedKind::F0601) {
					grade = b[4];
					ok();
				} else if (aceitaTudo)
					ok();
				else
					syntax();
				continue;
			}
			if (n == 8 && b[1] == 0x01 && b[2] == 0x7E && b[3] == 0x01 && b[4] == 0x0B) {
				if (speed == SpeedKind::Sony) {
					gradeSony[b[5]] = b[6];
					ok();
				} else if (aceitaTudo)
					ok();
				else
					syntax();
				continue;
			}
			// movimento
			if (n == 7 && b[1] == 0x01 && b[2] == 0x04 && b[3] == 0x3F && b[4] == 0x02) {
				int s = b[5];
				int g = speed == SpeedKind::F0601 ? grade : speed == SpeedKind::Sony ? gradeSony[s] : 12;
				moveTo(presetPan(s), presetTilt(s), g);
				ok();
				continue;
			}
			if (n == 5 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x04) { // Home
				moveTo(0, 0, 24);
				ok();
				continue;
			}
			if (n == 15 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x02) { // posição absoluta
				auto w = [&](int i) { return (double)(int16_t)((b[i] << 12) | (b[i + 1] << 8) | (b[i + 2] << 4) | b[i + 3]); };
				moveTo(w(6), w(10), b[4]);
				ok();
				continue;
			}
			if (n == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) { // pan/tilt
				if (b[6] == 3 && b[7] == 3)
					moveTo(pan, tilt, 24);
				ok();
				continue;
			}
			if (b[1] == 0x01 && (b[2] == 0x04 || b[2] == 0x06)) { // zoom, foco, etc.
				ok();
				continue;
			}
			if (aceitaTudo)
				ok();
			else
				syntax();
		}
	}
	void clear()
	{
		std::lock_guard<std::mutex> g(mu);
		rx.clear();
	}
	int firstIndex(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (size_t i = 0; i < rx.size(); i++)
			if (f(rx[i].second))
				return (int)i;
		return -1;
	}
	int count(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		int n = 0;
		for (auto &p : rx)
			if (f(p.second))
				n++;
		return n;
	}
	double timeOf(std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (auto &p : rx)
			if (f(p.second))
				return p.first;
		return -1;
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
	bool isTracking()
	{
		std::lock_guard<std::mutex> g(mu);
		return tracking;
	}
	void setTrackingByRemote(bool on) // controle remoto (F3/F4) da própria câmera
	{
		std::lock_guard<std::mutex> g(mu);
		tracking = on;
	}
	static bool isTrackOff(const Bytes &b) { return b.size() == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0x54 && b[4] == 3; }
	static bool isTrackOn(const Bytes &b) { return b.size() == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0x54 && b[4] == 2; }
	static bool isDrive(const Bytes &b)
	{
		return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01 && !(b[6] == 3 && b[7] == 3);
	}
	static bool isPtStop(const Bytes &b) { return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01 && b[6] == 3 && b[7] == 3; }
	static bool isAnyStop(const Bytes &b)
	{
		return isPtStop(b) || (b.size() == 6 && b[2] == 0x04 && (b[3] == 0x07 || b[3] == 0x08) && b[4] == 0x00);
	}
	static bool isRecall(const Bytes &b) { return b.size() == 7 && b[3] == 0x3F && b[4] == 0x02; }
	static bool isSpeed0601(const Bytes &b) { return b.size() == 6 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01; }
};

// ---------------------------------------------------------------- página web simulada (rastreamento por HTTP)
struct Web {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true};
	std::atomic<bool> tracking{false};
	std::atomic<int> hits{0};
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
				if (req.find("post_aimode&Single_Track") != std::string::npos)
					tracking = true;
				if (req.find("post_aimode&Off") != std::string::npos)
					tracking = false;
				std::string body = tracking ? "aimode=Single_Track" : "aimode=Off";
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

static Camera camAt(int port)
{
	Camera c;
	c.id = "cam-" + std::to_string(port);
	c.name = "Câmera " + std::to_string(port);
	c.ip = "127.0.0.1";
	c.port = port;
	return c;
}

static FeatureProbeOptions quickOpts(int slot, std::function<bool(const std::string &)> ask = nullptr)
{
	FeatureProbeOptions o;
	o.presetSlot = slot;
	if (ask)
		o.ask = [ask](const std::string &q, const std::function<bool()> &) { return ask(q); };
	o.settleMs = 300;
	o.maxTravelMs = 9000;
	return o;
}

static Settings engineSettings(std::vector<Camera> cams)
{
	Settings s = Settings::createDefault();
	s.cameras = cams;
	s.activeCameraId = cams[0].id;
	s.joystickEnabled = false;
	return s;
}

static void waitConnected(Engine &e, int ms = 4000)
{
	auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (e.status().link != LinkState::Conectado && std::chrono::steady_clock::now() < end)
		std::this_thread::sleep_for(20ms);
}

static bool hasMsg(const std::vector<std::string> &v, const char *part)
{
	for (auto &m : v)
		if (m.find(part) != std::string::npos)
			return true;
	return false;
}

static void printLines(const FeatureReport &r)
{
	for (auto &l : r.lines)
		std::printf("    > %s\n", l.c_str());
}

int main(int argc, char **argv)
{
	std::string only = argc > 1 ? argv[1] : "";
	auto want = [&](const char *t) { return only.empty() || only == t; };

	// ============================================================ teste de recursos (4 tipos de câmera)
	if (want("teste-4k")) {
		std::printf("\n[1] Câmera que aceita o formato 4K (11 54, com estado) e a velocidade 06 01\n");
		Cam cam(17001, TrackKind::Formato54, SpeedKind::F0601);
		int asked = 0;
		auto r = probeFeatures(camAt(17001), quickOpts(5, [&](const std::string &) {
						       asked++;
						       return true;
					       }));
		printLines(r);
		CHECK(r.track == TrackCmd::Visca54 && r.trackStatus, "rastreamento: formato 4K, confirmado pelo estado lido");
		CHECK(r.presetSpeed == PresetSpeedCmd::Visca0601, "velocidade do preset: 06 01, confirmada pelo movimento medido");
		CHECK(asked == 0, "nenhuma pergunta ao operador (provas automáticas)");
		CHECK(!cam.isTracking(), "o rastreamento ficou desligado no fim (como estava)");
		std::this_thread::sleep_for(1500ms);
		CHECK(std::fabs(cam.getPan()) < 5 && std::fabs(cam.getTilt()) < 5, "a câmera voltou para onde estava antes do teste");
	}

	if (want("teste-antigo")) {
		std::printf("\n[2] Câmera do formato antigo (11 A3, sem estado) e velocidade Sony (7E 01 0B)\n");
		Cam cam(17002, TrackKind::FormatoA3, SpeedKind::Sony);
		int asked = 0;
		auto r = probeFeatures(camAt(17002), quickOpts(5, [&](const std::string &) {
						       asked++;
						       return true; // o operador confirma que o rastreamento ligou
					       }));
		printLines(r);
		CHECK(r.track == TrackCmd::ViscaA3 && !r.trackStatus, "rastreamento: formato antigo, confirmado pelo operador");
		CHECK(asked == 2, "duas perguntas: ligou? e desligou? (não há estado para ler)");
		CHECK(r.presetSpeed == PresetSpeedCmd::Sony7E, "velocidade do preset: formato Sony, confirmada pelo movimento");
	}

	if (want("teste-nenhum")) {
		std::printf("\n[3] Câmera sem rastreamento e sem velocidade de preset\n");
		Cam cam(17003, TrackKind::Nenhum, SpeedKind::Nenhum);
		int asked = 0;
		auto r = probeFeatures(camAt(17003), quickOpts(5, [&](const std::string &) {
						       asked++;
						       return true;
					       }));
		printLines(r);
		CHECK(r.track == TrackCmd::Nenhum && r.presetSpeed == PresetSpeedCmd::Nenhum, "nenhum recurso marcado");
		CHECK(asked == 0, "nada perguntado: a câmera disse \"comando desconhecido\"");
	}

	if (want("teste-aceita-tudo")) {
		std::printf("\n[4] Câmera que responde \"aceito\" para tudo, mas não faz nada\n");
		Cam cam(17004, TrackKind::AceitaTudo, SpeedKind::Nenhum);
		int asked = 0;
		auto r = probeFeatures(camAt(17004), quickOpts(5, [&](const std::string &) {
						       asked++;
						       return false; // o operador vê que nada aconteceu
					       }));
		printLines(r);
		CHECK(r.acksEverything, "percebe que o \"aceito\" desta câmera não prova nada");
		CHECK(r.track == TrackCmd::Nenhum, "rastreamento NÃO marcado só pelo \"aceito\"");
		CHECK(r.presetSpeed == PresetSpeedCmd::Nenhum, "velocidade NÃO marcada: o movimento medido não mudou");
		CHECK(asked >= 1, "na dúvida, pergunta ao operador");
		auto r2 = probeFeatures(camAt(17004), quickOpts(-1, nullptr));
		CHECK(r2.track == TrackCmd::Nenhum, "sem ninguém para responder: continua não marcado");
	}

	if (want("teste-http")) {
		std::printf("\n[5] Rastreamento só pela página web da câmera\n");
		Cam cam(17005, TrackKind::Nenhum, SpeedKind::Nenhum);
		Web web(17085);
		Camera c = camAt(17005);
		c.httpPort = 17085;
		auto r = probeFeatures(c, quickOpts(-1, nullptr));
		printLines(r);
		CHECK(r.track == TrackCmd::Http, "rastreamento pela página web, confirmado pelo estado da página");
		CHECK(!web.tracking, "ficou desligado no fim");
	}

	if (want("teste-perto")) {
		std::printf("\n[6] Preset escolhido igual ao Home (não dá para medir)\n");
		Cam cam(17006, TrackKind::Nenhum, SpeedKind::F0601);
		auto r = probeFeatures(camAt(17006), quickOpts(0, nullptr)); // preset 0 = posição 0 = Home
		printLines(r);
		CHECK(r.presetSpeed == PresetSpeedCmd::Nenhum, "não marca sem medir");
		CHECK(std::any_of(r.lines.begin(), r.lines.end(),
				  [](const std::string &l) { return l.find("longe do Home") != std::string::npos; }),
		      "pede para escolher um preset longe do Home");
	}

	// ============================================================ rastreamento pelo motor
	if (want("ia-motor")) {
		std::printf("\n[7] Botão IA: ligar, mover pelas setas, presets, paradas automáticas\n");
		Cam cam(17011, TrackKind::Formato54, SpeedKind::Nenhum);
		Camera c = camAt(17011);
		c.trackCmd = TrackCmd::Visca54;
		c.trackStatus = true;
		Engine e;
		e.start(engineSettings({c}), nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(500ms);
		// movimento e soltar: o reforço de parada fica armado...
		e.setUiArrow(1, 0);
		std::this_thread::sleep_for(300ms);
		e.setUiArrow(0, 0);
		std::this_thread::sleep_for(150ms);
		e.takeMessages();
		cam.clear();
		CHECK(e.setTracking("", true), "ligar o rastreamento");
		std::this_thread::sleep_for(300ms);
		CHECK(cam.isTracking() && e.trackingOn("") && e.status().tracking, "a câmera rastreia e o painel sabe");
		std::this_thread::sleep_for(6000ms);
		CHECK(cam.count(Cam::isAnyStop) == 0, "nenhuma parada automática chegou à câmera rastreando (6 s)");
		// operador assume pelas setas
		cam.clear();
		e.setUiArrow(-1, 0);
		std::this_thread::sleep_for(300ms);
		int off = cam.firstIndex(Cam::isTrackOff), drive = cam.firstIndex(Cam::isDrive);
		CHECK(off >= 0 && drive >= 0 && off < drive, "a seta desliga o rastreamento ANTES do primeiro movimento");
		CHECK(!cam.isTracking() && !e.trackingOn(""), "rastreamento desligado");
		CHECK(hasMsg(e.takeMessages(), "você assumiu"), "o painel explica");
		e.setUiArrow(0, 0);
		std::this_thread::sleep_for(300ms);
		// preset com o rastreamento ligado: desliga antes
		CHECK(e.setTracking("", true), "ligar de novo");
		std::this_thread::sleep_for(200ms);
		cam.clear();
		CHECK(e.uiRecallPreset(3), "preset com o rastreamento ligado");
		std::this_thread::sleep_for(300ms);
		off = cam.firstIndex(Cam::isTrackOff);
		int rec = cam.firstIndex(Cam::isRecall);
		CHECK(off >= 0 && rec >= 0 && off < rec, "o preset desliga o rastreamento antes de mover");
		// controle remoto da câmera (F3/F4): o painel acompanha
		std::this_thread::sleep_for(2000ms);
		cam.setTrackingByRemote(true);
		std::this_thread::sleep_for(3000ms);
		CHECK(e.trackingOn(""), "ligado pelo controle remoto: o botão IA acende sozinho");
		cam.setTrackingByRemote(false);
		std::this_thread::sleep_for(3000ms);
		CHECK(!e.trackingOn(""), "desligado pelo controle remoto: o botão IA apaga sozinho");
		// Parar desliga o rastreamento
		e.setTracking("", true);
		std::this_thread::sleep_for(200ms);
		e.uiStop();
		std::this_thread::sleep_for(200ms);
		CHECK(!cam.isTracking(), "\"Parar movimentos\" desliga o rastreamento também");
		e.stop();
	}

	if (want("ia-no-ar")) {
		std::printf("\n[8] Ligar o rastreamento com a câmera no ar\n");
		Cam cam(17021, TrackKind::Formato54, SpeedKind::Nenhum);
		Camera c = camAt(17021);
		c.trackCmd = TrackCmd::Visca54;
		c.trackStatus = true;
		Engine e;
		e.start(engineSettings({c}), nullptr);
		waitConnected(e);
		e.setLiveCameras({c.id});
		e.takeMessages();
		CHECK(!e.setTracking("", true) && !cam.isTracking(), "1º aperto no controle: não liga, pede confirmação");
		CHECK(hasMsg(e.takeMessages(), "repita"), "mensagem: repita para confirmar");
		CHECK(e.setTracking("", true), "2º aperto em até 2 s: liga");
		std::this_thread::sleep_for(200ms);
		CHECK(cam.isTracking(), "a câmera rastreia");
		CHECK(e.setTracking("", false), "desligar no ar nunca é bloqueado");
		std::this_thread::sleep_for(200ms);
		CHECK(e.setTracking("", true, Engine::Ask::Confirmado), "confirmado na tela: liga direto");
		e.stop();
	}

	if (want("ia-troca")) {
		std::printf("\n[9] Trocar de câmera com a anterior rastreando\n");
		Cam a(17031, TrackKind::Formato54, SpeedKind::Nenhum), b(17032, TrackKind::Nenhum, SpeedKind::Nenhum);
		Camera ca = camAt(17031), cb = camAt(17032);
		ca.trackCmd = TrackCmd::Visca54;
		ca.trackStatus = true;
		Engine e;
		e.start(engineSettings({ca, cb}), nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(500ms);
		e.setTracking("", true);
		std::this_thread::sleep_for(300ms);
		a.clear();
		e.setActiveCamera(cb.id);
		std::this_thread::sleep_for(6500ms);
		CHECK(a.count(Cam::isAnyStop) == 0, "nenhuma parada foi para a câmera que continua rastreando");
		CHECK(a.isTracking() && e.trackingOn(ca.id), "ela continua rastreando (etiqueta IA no botão dela)");
		auto links = e.cameraLinks();
		CHECK(links.size() == 2 && links[0].tracking && !links[1].tracking, "o painel sabe qual câmera rastreia");
		e.stop();
		CHECK(a.count(Cam::isAnyStop) == 0, "fechar o OBS também não manda parada para ela");
	}

	if (want("ia-cena")) {
		std::printf("\n[10] Cena com preset + \"ligar o rastreamento\" (câmera que não é a ativa)\n");
		Cam a(17041, TrackKind::Nenhum, SpeedKind::Nenhum), b(17042, TrackKind::Formato54, SpeedKind::F0601);
		Camera ca = camAt(17041), cb = camAt(17042);
		cb.trackCmd = TrackCmd::Visca54;
		cb.trackStatus = true;
		cb.positionInquiry = true;
		cb.presetSpeedCmd = PresetSpeedCmd::Visca0601;
		Engine e;
		e.start(engineSettings({ca, cb}), nullptr);
		std::this_thread::sleep_for(1500ms);
		b.clear();
		double t0 = monoNow();
		e.recallPresetOn(cb.id, 5, true);
		std::this_thread::sleep_for(4000ms);
		double tOn = b.timeOf(Cam::isTrackOn);
		double arrive = 3000 / (b.getGrade() * 250.0); // tempo de viagem simulado
		std::printf("  preset em %.1f s de viagem; rastreamento ligado %.1f s depois do preset\n", arrive,
			    tOn > 0 ? tOn - t0 : -1);
		CHECK(b.count(Cam::isSpeed0601) >= 1 && b.firstIndex(Cam::isSpeed0601) < b.firstIndex(Cam::isRecall),
		      "a velocidade do preset vai antes do preset");
		CHECK(tOn > 0 && tOn - t0 >= arrive, "o rastreamento só liga depois de a câmera chegar ao preset");
		CHECK(b.isTracking() && e.trackingOn(cb.id), "rastreando");
		e.stop();
	}

	// ============================================================ velocidade do preset
	if (want("velocidade")) {
		std::printf("\n[11] Velocidade do preset: barra própria, \"mesma do controle\" e câmera no ar\n");
		MotionSettings m;
		Camera c;
		c.maxPanSpeed = 24;
		m.presetSpeedPercent = 50;
		CHECK(Controller::presetGrade(m, c, 1.0) == 12, "barra Preset em 50% = grau 12 de 24");
		m.presetSpeedPercent = 1;
		CHECK(Controller::presetGrade(m, c, 1.0) == 1, "1% nunca vira zero");
		m.presetSpeedFollowsPanTilt = true;
		m.pan.maxSpeed = 12;
		m.panTiltSpeedPercent = 65;
		CHECK(Controller::presetGrade(m, c, 1.0) == 8, "caixa marcada: analógico todo inclinado (12 × 65% = 8)");
		CHECK(Controller::presetGrade(m, c, 0.6) == 5, "no ar com limite de 60%: 8 × 60% = 5");
		m.panTiltSpeedPercent = 100;
		m.pan.maxSpeed = 24;
		CHECK(Controller::presetGrade(m, c, 1.0) == 24, "100% com o máximo do analógico em 24 = grau 24");

		Cam cam(17051, TrackKind::Nenhum, SpeedKind::F0601);
		Camera ce = camAt(17051);
		ce.presetSpeedCmd = PresetSpeedCmd::Visca0601;
		Settings s = engineSettings({ce});
		s.motion.presetSpeedFollowsPanTilt = true;
		s.motion.pan.maxSpeed = 12;
		s.motion.panTiltSpeedPercent = 65;
		Engine e;
		e.start(s, nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(300ms);
		cam.clear();
		e.uiRecallPreset(5);
		std::this_thread::sleep_for(300ms);
		CHECK(cam.getGrade() == 8, "preset pelo painel: a câmera recebeu grau 8 (o do analógico)");
		e.adjustSpeed(false, 0, 100); // barra P/T em 100% pelo controle
		std::this_thread::sleep_for(100ms);
		e.uiRecallPreset(4);
		std::this_thread::sleep_for(300ms);
		CHECK(cam.getGrade() == 12, "mudou a barra P/T: o próximo preset já segue (grau 12)");
		e.setLiveCameras({ce.id});
		std::this_thread::sleep_for(100ms);
		e.uiRecallPreset(5, Engine::Ask::Confirmado);
		std::this_thread::sleep_for(300ms);
		CHECK(cam.getGrade() == 7, "no ar com o limite de 60%: grau 7 (12 × 60%)");
		e.stop();
	}

	std::printf("\nRESULTADO: %d falha(s)\n", g_fail);
	return g_fail ? 1 : 0;
}
