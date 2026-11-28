// PTZ Studio OBS - testes de segurança do motor com câmeras e GameSir SIMULADOS (Linux).
// Cada cenário imprime a evidência e o veredito. Uso: ./engine-safety-test [nome-do-cenário]
// Compilar SEM src/platform/joystick-dinput.cpp (este arquivo traz o controle simulado).
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../src/core/engine.hpp"
#include "../src/core/joystick.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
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

// ---------------------------------------------------------------- GameSir simulado
static std::atomic<bool> g_joy{false};
static std::atomic<double> g_jx{0};
static std::atomic<int> g_failReads{0}; // as próximas N leituras falham (soluço)
namespace ptz {
class FakeJoy final : public Joystick {
public:
	void setWindow(void *) override {}
	void setPreferred(const std::string &) override {}
	bool poll(InputSnapshot &s) override
	{
		if (!g_joy)
			return false;
		if (g_failReads > 0) {
			g_failReads--;
			return false;
		}
		s.buttons.assign(12, false);
		s.axes = {0.5 + 0.5 * g_jx.load(), 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5};
		s.pov = -1;
		return true;
	}
	bool connected() const override { return g_joy; }
	std::string name() const override { return "GameSir simulado"; }
	std::vector<std::string> deviceNames() override { return {}; }
	void shutdown() override {}
};
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<FakeJoy>();
}
} // namespace ptz

// ---------------------------------------------------------------- câmera simulada (VISCA UDP puro)
struct Cam {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true}, drop{false};
	std::atomic<int> delayMs{0};      // atraso das respostas às consultas
	std::atomic<int> zoomDelayMs{-1}; // atraso só da consulta do zoom (-1 = igual às outras)
	std::atomic<int> ignoreRecalls{0}; // ignora (sem resposta) os próximos N "ir ao preset"
	std::mutex mu;
	std::vector<std::pair<double, Bytes>> rx;
	struct Later {
		double at;
		Bytes data;
		sockaddr_in to;
	};
	std::deque<Later> later; // respostas atrasadas: enviadas pela própria thread da câmera

	explicit Cam(int port)
	{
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
	void sendNow(const Bytes &r, const sockaddr_in &to)
	{
		::sendto(fd, r.data(), r.size(), 0, (const sockaddr *)&to, sizeof to);
	}
	void loop()
	{
		while (run) {
			{
				std::lock_guard<std::mutex> g(mu);
				double now = monoNow();
				while (!later.empty() && later.front().at <= now) {
					sendNow(later.front().data, later.front().to);
					later.pop_front();
				}
			}
			pollfd pf{fd, POLLIN, 0};
			if (::poll(&pf, 1, 5) <= 0)
				continue;
			uint8_t b[512];
			sockaddr_in fr{};
			socklen_t l = sizeof fr;
			auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&fr, &l);
			if (n <= 0 || drop)
				continue; // rede fora: nada chega à câmera
			Bytes pkt(b, b + n);
			std::lock_guard<std::mutex> g(mu);
			rx.emplace_back(monoNow(), pkt);
			if (n > 3 && b[1] == 0x09) { // consulta
				Bytes rep;
				int d = delayMs;
				if (b[3] == 0x47) { // posição do zoom = 0x2000
					rep = {0x90, 0x50, 0x02, 0x00, 0x00, 0x00, 0xFF};
					if (zoomDelayMs >= 0)
						d = zoomDelayMs;
				} else if (b[2] == 0x04 && b[3] == 0xA1) { // brilho = 0x37
					rep = {0x90, 0x50, 0x00, 0x00, 0x03, 0x07, 0xFF};
				} else { // versão
					rep = {0x90, 0x50, 0, 1, 5, 0x10, 0, 1, 2, 0xFF};
				}
				if (d > 0) {
					later.push_back({monoNow() + d / 1000.0, rep, fr});
					std::sort(later.begin(), later.end(), [](const Later &x, const Later &y) { return x.at < y.at; });
				} else
					sendNow(rep, fr);
				continue;
			}
			if (isRecall(pkt) && ignoreRecalls > 0) {
				ignoreRecalls--;
				continue;
			}
			sendNow({0x90, 0x41, 0xFF}, fr);
			sendNow({0x90, 0x51, 0xFF}, fr);
		}
	}
	void clear()
	{
		std::lock_guard<std::mutex> g(mu);
		rx.clear();
	}
	static bool isPT(const Bytes &b) { return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01; }
	static bool isStop(const Bytes &b) { return isPT(b) && b[6] == 3 && b[7] == 3; }
	static bool isRecall(const Bytes &b) { return b.size() == 7 && b[1] == 0x01 && b[3] == 0x3F && b[4] == 0x02; }
	static bool isHome(const Bytes &b) { return b.size() == 5 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x04; }
	int lastPT() // 0 nenhum, 1 movimento, 2 parada
	{
		std::lock_guard<std::mutex> g(mu);
		for (auto it = rx.rbegin(); it != rx.rend(); ++it)
			if (isPT(it->second))
				return isStop(it->second) ? 2 : 1;
		return 0;
	}
	double firstAfter(double t0, std::function<bool(const Bytes &)> f)
	{
		std::lock_guard<std::mutex> g(mu);
		for (auto &p : rx)
			if (p.first >= t0 && f(p.second))
				return (p.first - t0) * 1000;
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
};

static Settings make(std::vector<int> ports)
{
	Settings s = Settings::createDefault();
	s.cameras.clear();
	for (size_t i = 0; i < ports.size(); i++) {
		Camera c;
		c.id = "cam" + std::to_string(i);
		c.name = "Cam " + std::to_string(i);
		c.ip = "127.0.0.1";
		c.port = ports[i];
		s.cameras.push_back(c);
	}
	s.activeCameraId = "cam0";
	s.joystickEnabled = true;
	return s;
}

static int countThreads(const char *prefix)
{
	int n = 0;
	DIR *d = opendir("/proc/self/task");
	while (auto *e = readdir(d)) {
		if (e->d_name[0] == '.')
			continue;
		std::ifstream f(std::string("/proc/self/task/") + e->d_name + "/comm");
		std::string name;
		std::getline(f, name);
		if (name.rfind(prefix, 0) == 0)
			n++;
	}
	closedir(d);
	return n;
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

int main(int argc, char **argv)
{
	std::string only = argc > 1 ? argv[1] : "";
	auto want = [&](const char *t) { return only.empty() || only == t; };

	if (want("fechar")) {
		std::printf("\n[1] OBS fechando com a câmera em movimento (seta segurada)\n");
		Cam cam(16001);
		Engine e;
		e.start(make({16001}), nullptr);
		waitConnected(e);
		e.setUiArrow(1, 0);
		std::this_thread::sleep_for(400ms);
		e.stop(); // o que o plug-in faz no evento EXIT do OBS
		std::this_thread::sleep_for(200ms);
		CHECK(cam.lastPT() == 2, "o último comando de pan/tilt que a câmera recebeu foi PARADA");
	}

	if (want("rede")) {
		std::printf("\n[2] Perda de rede durante o movimento\n");
		Cam cam(16002);
		Engine e;
		e.start(make({16002}), nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(7s); // passa do reforço de parada inicial
		e.setUiArrow(1, 0);
		std::this_thread::sleep_for(300ms);
		double tDrop = monoNow();
		cam.drop = true; // rede cai
		for (int i = 0; i < 15; i++) { // o painel continua confirmando o botão apertado
			e.setUiArrow(1, 0);
			std::this_thread::sleep_for(100ms);
		}
		e.setUiArrow(0, 0); // operador solta durante a queda: a parada se perde
		double detect = -1;
		for (int i = 0; i < 280; i++) { // até 14 s depois da queda (o critério é o CHECK abaixo)
			if (e.status().link == LinkState::Desconectado) {
				detect = monoNow() - tDrop;
				break;
			}
			std::this_thread::sleep_for(50ms);
		}
		std::printf("  queda declarada em %.1f s\n", detect);
		std::this_thread::sleep_for(1s);
		double tBack = monoNow();
		cam.drop = false; // rede volta
		std::this_thread::sleep_for(6s);
		double ms = cam.firstAfter(tBack, Cam::isStop);
		std::printf("  depois que a rede voltou, primeira PARADA em %.0f ms\n", ms);
		CHECK(detect > 0 && detect < 12, "queda detectada em menos de 12 s");
		CHECK(ms >= 0 && ms < 5000, "a câmera recebeu PARADA depois que a rede voltou");
		CHECK(cam.lastPT() == 2, "o último comando de pan/tilt é PARADA");
		e.stop();
	}

	if (want("controle")) {
		std::printf("\n[3] GameSir desconecta com a câmera em movimento\n");
		Cam cam(16003);
		g_joy = true;
		g_jx = 0;
		Engine e;
		e.start(make({16003}), nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(500ms);
		g_jx = 0.9;
		std::this_thread::sleep_for(600ms);
		double t0 = monoNow();
		g_joy = false; // controle some (bateria, Bluetooth)
		std::this_thread::sleep_for(300ms);
		double ms = cam.firstAfter(t0, Cam::isStop);
		std::printf("  parada %.1f ms depois da desconexão\n", ms);
		CHECK(ms >= 0 && ms < 50, "parada em menos de 50 ms");
		CHECK(cam.lastPT() == 2, "último comando = PARADA");
		e.stop();
		g_jx = 0;
	}

	if (want("solucos")) {
		std::printf("\n[4] Soluços do GameSir (leituras falhas) durante o movimento\n");
		Cam cam(16004);
		g_joy = true;
		g_jx = 0;
		Engine e;
		e.start(make({16004}), nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(600ms);
		e.takeMessages();
		g_jx = 0.9;
		std::this_thread::sleep_for(600ms);
		double t0 = monoNow();
		g_failReads = 1; // uma leitura falha (~10 ms)
		std::this_thread::sleep_for(400ms);
		g_failReads = 8; // ~80 ms seguidos
		std::this_thread::sleep_for(500ms);
		auto msgs = e.takeMessages();
		double stopMs = cam.firstAfter(t0, Cam::isStop);
		std::printf("  parada depois dos soluços: %s\n", stopMs < 0 ? "nenhuma" : "SIM");
		CHECK(!hasMsg(msgs, "desconectado") && !hasMsg(msgs, "Parada de segurança"),
		      "soluço de 10 ms e de 80 ms não viram desconexão nem parada de segurança");
		CHECK(stopMs < 0, "a imagem não dá tranco (nenhuma parada no meio do movimento)");
		CHECK(cam.lastPT() == 1, "o movimento continua");
		double t1 = monoNow();
		g_failReads = 1000000; // falha longa (controle ainda "aberto"): passa de 150 ms
		std::this_thread::sleep_for(500ms);
		double ms = cam.firstAfter(t1, Cam::isStop);
		std::printf("  falha longa: parada em %.0f ms\n", ms);
		CHECK(ms >= 0 && ms < 250, "falha longa vira desconexão e para em menos de 250 ms");
		g_failReads = 0;
		e.stop();
		g_jx = 0;
		g_joy = false;
	}

	if (want("atraso")) {
		std::printf("\n[5] Câmera respondendo devagar (600 ms) às consultas\n");
		Cam cam(16005);
		cam.delayMs = 600;
		Engine e;
		Settings s = make({16005});
		s.joystickEnabled = false;
		e.start(s, nullptr);
		std::this_thread::sleep_for(3s);
		for (int i = 0; i < 15; i++) { // zoom segurado na tela (o painel confirma a cada 100 ms)
			e.setUiZoom(1);
			std::this_thread::sleep_for(100ms);
		}
		e.setUiZoom(0);
		std::this_thread::sleep_for(2500ms);
		auto st = e.status();
		std::printf("  conexão: %s; zoom conhecido: %s; tempo de resposta mostrado: %.0f ms\n", linkStateName(st.link),
			    st.zoomFraction >= 0 ? "sim" : "NÃO", st.rttMs);
		CHECK(st.link == LinkState::Conectado, "conexão continua 'Conectada' com 600 ms de atraso");
		CHECK(st.zoomFraction > 0.45 && st.zoomFraction < 0.55, "posição do zoom lida certa (redução de velocidade funciona)");
		e.stop();
	}

	if (want("troca")) {
		std::printf("\n[6] Troca rápida de câmera (a cada 40 ms, por 3 s) com a seta segurada\n");
		Cam a(16011), b(16012), c(16013);
		Settings s = make({16011, 16012, 16013});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		std::this_thread::sleep_for(1500ms);
		e.setUiArrow(1, 0);
		for (int i = 0; i < 75; i++) {
			e.setActiveCamera("cam" + std::to_string(i % 3));
			e.setUiArrow(1, 0);
			std::this_thread::sleep_for(40ms);
		}
		e.setUiArrow(0, 0);
		std::this_thread::sleep_for(800ms);
		CHECK(a.lastPT() != 1 && b.lastPT() != 1 && c.lastPT() != 1, "nenhuma câmera ficou com MOVIMENTO como último comando");
		e.stop();
	}

	if (want("corrida")) {
		std::printf("\n[7] Tela alterando a câmera enquanto o controle muda a velocidade (150 vezes)\n");
		Cam a(16021), b(16022);
		Settings s = make({16021});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		std::this_thread::sleep_for(500ms);
		std::atomic<bool> go{true};
		int lostUi = 0;
		std::thread speed([&] {
			while (go) {
				e.adjustSpeed(false, 1);
				e.adjustSpeed(false, -1);
			}
		});
		for (int i = 0; i < 150; i++) {
			Settings x = *e.settings();
			x.cameras[0].port = (i % 2) ? 16022 : 16021;
			e.applySettings(x);
			std::this_thread::sleep_for(5ms);
			if (e.settings()->cameras[0].port != x.cameras[0].port)
				lostUi++;
		}
		go = false;
		speed.join();
		std::this_thread::sleep_for(4000ms); // conexões substituídas terminam
		int before = countThreads("PTZ rede");
		e.stop();
		std::this_thread::sleep_for(1500ms);
		int after = countThreads("PTZ rede");
		std::printf("  mudanças da tela desfeitas: %d de 150; threads de rede antes/depois: %d/%d\n", lostUi, before, after);
		CHECK(lostUi == 0, "nenhuma alteração da tela perdida");
		CHECK(before == 2, "só a conexão da câmera configurada (sem órfãs)");
		CHECK(after == 0, "nenhuma conexão órfã depois de parar o motor");
	}

	if (want("painel-travado")) {
		std::printf("\n[8] Seta da tela apertada e o painel para de confirmar (OBS travado, soltar perdido)\n");
		Cam cam(16031);
		Settings s = make({16031});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(500ms);
		e.takeMessages();
		e.setUiArrow(1, 0);
		std::this_thread::sleep_for(300ms);
		double t0 = monoNow(); // última confirmação foi há ~300 ms; nenhuma outra chega
		std::this_thread::sleep_for(900ms);
		double ms = cam.firstAfter(t0, Cam::isStop);
		std::printf("  parada %.0f ms depois (limite: 0,6 s sem confirmação)\n", ms + 300);
		CHECK(ms >= 0 && ms + 300 < 800, "a câmera parou sozinha em menos de 0,8 s");
		CHECK(hasMsg(e.takeMessages(), "parou de confirmar"), "o painel mostra o motivo");
		cam.clear();
		for (int i = 0; i < 8; i++) { // painel voltou e o botão continua apertado: confirma de novo
			e.setUiArrow(1, 0);
			std::this_thread::sleep_for(100ms);
		}
		CHECK(cam.lastPT() == 1, "com o painel confirmando de novo, o movimento volta");
		e.setUiArrow(0, 0);
		std::this_thread::sleep_for(300ms);
		CHECK(cam.lastPT() == 2, "soltar para");
		e.stop();
	}

	if (want("no-ar")) {
		std::printf("\n[9] Presets e Home com a câmera no ar\n");
		Cam cam(16041);
		Settings s = make({16041});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		waitConnected(e);
		std::this_thread::sleep_for(300ms);
		e.setLiveCameras({"cam0"});
		auto recalls = [&] { return cam.count(Cam::isRecall); };
		auto homes = [&] { return cam.count(Cam::isHome); };
		// Pedir confirmação (padrão)
		CHECK(e.needsLiveConfirm(), "câmera no ar + padrão: pede confirmação");
		CHECK(!e.uiRecallPreset(2) && recalls() == 0, "1º aperto no controle: não move, pede para repetir");
		CHECK(hasMsg(e.takeMessages(), "repita"), "mensagem: repita para confirmar");
		std::this_thread::sleep_for(300ms);
		CHECK(e.uiRecallPreset(2), "2º aperto em até 2 s: confirma");
		std::this_thread::sleep_for(200ms);
		CHECK(recalls() == 1, "preset enviado uma vez");
		CHECK(!e.uiHome() && homes() == 0, "Home: 1º aperto não move");
		std::this_thread::sleep_for(2600ms);
		CHECK(!e.uiHome() && homes() == 0, "Home: repetir depois de 2,5 s não vale (pede de novo)");
		CHECK(e.uiHome(Engine::Ask::Confirmado), "Home confirmado na tela");
		std::this_thread::sleep_for(200ms);
		CHECK(homes() == 1, "Home enviado");
		// preset de cena: tem a proteção própria (Prévia x Programa), não pede confirmação
		e.recallPresetOn("cam0", 3);
		std::this_thread::sleep_for(200ms);
		CHECK(recalls() == 2, "preset de cena para a câmera ativa passa");
		// Bloquear
		Settings b = *e.settings();
		b.liveGuard = LiveGuard::Bloquear;
		e.applySettings(b);
		CHECK(!e.uiRecallPreset(4) && !e.uiRecallPreset(4) && !e.uiRecallPreset(4, Engine::Ask::Confirmado),
		      "Bloquear: nem confirmado");
		CHECK(!e.uiHome(Engine::Ask::Confirmado), "Bloquear: Home também");
		e.recallPresetOn("cam0", 6);
		std::this_thread::sleep_for(200ms);
		CHECK(recalls() == 3, "Bloquear: preset de cena (proteção própria) continua valendo");
		// fora do ar: livre
		e.setLiveCameras({});
		CHECK(e.uiRecallPreset(4), "fora do ar: preset direto");
		std::this_thread::sleep_for(200ms);
		CHECK(recalls() == 4 && homes() == 1, "contagem final certa");
		e.stop();
	}

	if (want("gravar")) {
		std::printf("\n[10] Gravar preset com e sem câmera conectada\n");
		Settings s = make({16051});
		s.joystickEnabled = false;
		{
			Engine e; // ninguém na porta: câmera desconectada
			e.start(s, nullptr);
			std::this_thread::sleep_for(300ms);
			e.takeMessages();
			CHECK(!e.uiSavePreset(5), "sem conexão: recusa gravar");
			std::this_thread::sleep_for(2s);
			auto m = e.takeMessages();
			CHECK(hasMsg(m, "NÃO foi gravado") && !hasMsg(m, "gravado na câmera"), "avisa que NÃO gravou");
			e.stop();
		}
		{
			Cam cam(16051);
			Engine e;
			e.start(s, nullptr);
			waitConnected(e);
			std::this_thread::sleep_for(300ms);
			e.takeMessages();
			CHECK(e.uiSavePreset(5), "conectada: envia");
			std::this_thread::sleep_for(800ms);
			CHECK(hasMsg(e.takeMessages(), "Preset 5 gravado na câmera"), "'gravado' depois da resposta da câmera");
			e.stop();
		}
	}

	if (want("cena-outra-camera")) {
		std::printf("\n[11] Preset de cena para a câmera que não é a ativa\n");
		Cam a(16061), b(16062);
		Settings s = make({16061, 16062});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		std::this_thread::sleep_for(1500ms);
		e.recallPresetOn("cam1", 7); // a câmera aprende que confirma
		std::this_thread::sleep_for(500ms);
		b.clear();
		b.ignoreRecalls = 1; // o primeiro envio se perde
		e.recallPresetOn("cam1", 8);
		std::this_thread::sleep_for(1500ms);
		int n = b.count(Cam::isRecall);
		std::printf("  envios do preset 8: %d\n", n);
		CHECK(n == 2, "sem confirmação: enviado de novo (uma vez, porque a 2ª foi confirmada)");
		b.clear();
		b.ignoreRecalls = 100; // câmera não responde a nada
		e.takeMessages();
		e.recallPresetOn("cam1", 9);
		std::this_thread::sleep_for(1500ms);
		CHECK(b.count(Cam::isRecall) == 3, "sem resposta: 3 tentativas no total");
		CHECK(hasMsg(e.takeMessages(), "Sem confirmação"), "e o painel avisa");
		e.stop();
		Engine e2;
		Settings s2 = make({16061, 16069}); // cam1 sem ninguém escutando
		s2.joystickEnabled = false;
		e2.start(s2, nullptr);
		std::this_thread::sleep_for(500ms);
		e2.takeMessages();
		e2.recallPresetOn("cam1", 2);
		CHECK(hasMsg(e2.takeMessages(), "sem conexão"), "câmera desconectada: avisa que o preset não foi");
		e2.stop();
	}

	if (want("resposta-atrasada")) {
		std::printf("\n[12] UDP puro: resposta atrasada não pode valer para a pergunta seguinte\n");
		Cam cam(16071);
		cam.zoomDelayMs = 700; // o zoom responde tarde (depois do tempo de espera)...
		cam.delayMs = 300;     // ...e o brilho, pedido em seguida, demora 300 ms: a do zoom chega antes
		Camera c;
		c.id = "x";
		c.ip = "127.0.0.1";
		c.port = 16071;
		c.healthCheck = false;
		ViscaClient v;
		v.setHandlers(nullptr, nullptr);
		v.connect(c);
		std::this_thread::sleep_for(200ms);
		Response r;
		bool z = v.inquire(visca::zoomPositionInquiry(1), 400, r, visca::isValueReply);
		auto isBrightness = [](const Bytes &b) { return visca::isValueReply(b) && b[2] == 0 && b[3] == 0; };
		Response rb;
		bool okb = v.inquire(visca::brightnessInquiry(1), 500, rb, isBrightness);
		int val = -1;
		if (okb)
			visca::tryReadValue(rb.payload, val);
		std::printf("  zoom respondeu a tempo: %s; brilho lido: %d (certo = 55)\n", z ? "sim" : "não", val);
		CHECK(okb && val == 55, "o brilho lido é o do brilho, não a resposta atrasada do zoom");
		v.disconnect();
	}

	if (want("foco-imagem")) {
		std::printf("\n[13] Foco e brilho chamados ao mesmo tempo pela tela e pelo controle\n");
		Cam cam(16081);
		Settings s = make({16081});
		s.joystickEnabled = false;
		Engine e;
		e.start(s, nullptr);
		std::thread a([&] {
			for (int i = 0; i < 300; i++) {
				e.autoFocus(i % 2);
				e.imageStep(true, 1);
			}
		});
		std::thread b([&] {
			for (int i = 0; i < 300; i++) {
				e.focusOnePush();
				e.imageStep(true, -1);
			}
		});
		a.join();
		b.join();
		e.autoFocus(true);
		CHECK(e.autoFocusOn(), "estado do foco automático num lugar só (o ThreadSanitizer não acusa corrida)");
		e.stop();
	}

	std::printf("\nRESULTADO: %d falha(s)\n", g_fail);
	return g_fail ? 1 : 0;
}
