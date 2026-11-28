// PTZ Studio OBS - testes automáticos da lógica (sem câmera e sem controle reais)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../src/core/controller.hpp"
#include "../src/core/input.hpp"
#include "../src/core/motion.hpp"
#include "../src/core/settings.hpp"
#include "../src/core/visca.hpp"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace ptz;

static int g_fail = 0, g_count = 0;
#define CHECK(cond)                                                                   \
	do {                                                                          \
		g_count++;                                                            \
		if (!(cond)) {                                                        \
			g_fail++;                                                     \
			std::printf("  FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		}                                                                     \
	} while (0)

struct Test {
	const char *name;
	std::function<void()> fn;
};
static std::vector<Test> &tests()
{
	static std::vector<Test> t;
	return t;
}
struct Reg {
	Reg(const char *n, std::function<void()> f) { tests().push_back({n, f}); }
};
#define TEST(name) \
	static void name(); \
	static Reg reg_##name(#name, name); \
	static void name()

// ---------------------------------------------------------------- VISCA

TEST(visca_bytes_pan_tilt_zoom)
{
	Bytes left = visca::panTiltDrive(1, -5, 0);
	CHECK((left == Bytes{0x81, 0x01, 0x06, 0x01, 0x05, 0x01, 0x01, 0x03, 0xFF}));
	Bytes up = visca::panTiltDrive(1, 0, 3);
	CHECK(up[6] == 0x03 && up[7] == 0x01); // tilt para cima = 01
	Bytes down = visca::panTiltDrive(1, 0, -3);
	CHECK(down[7] == 0x02);
	CHECK((visca::panTiltStop(1) == Bytes{0x81, 0x01, 0x06, 0x01, 0x01, 0x01, 0x03, 0x03, 0xFF}));
	CHECK(visca::zoom(1, 8)[4] == 0x27);
	CHECK(visca::zoom(1, -1)[4] == 0x30);
	CHECK(visca::zoom(1, 0)[4] == 0x00);
	CHECK(visca::panTiltDrive(1, 99, 0)[4] == 0x18); // limitado ao máximo VISCA
	CHECK((visca::presetRecall(2, 5) == Bytes{0x82, 0x01, 0x04, 0x3F, 0x02, 0x05, 0xFF}));
}

TEST(visca_framing_and_parse)
{
	Bytes w = framing::wrap(Bytes{0x81, 0x09, 0x00, 0x02, 0xFF}, 7, PayloadType::Inquiry);
	CHECK(w.size() == 13 && w[0] == 0x01 && w[1] == 0x10 && w[3] == 5 && w[7] == 7);
	Response ack = Response::parse(Bytes{0x90, 0x41, 0xFF}, Transport::UdpPuro);
	CHECK(ack.kind == ResponseKind::Ack);
	Response done = Response::parse(Bytes{0x90, 0x51, 0xFF}, Transport::UdpPuro);
	CHECK(done.kind == ResponseKind::Conclusao);
	Response err = Response::parse(Bytes{0x90, 0x60, 0x02, 0xFF}, Transport::UdpPuro);
	CHECK(err.kind == ResponseKind::Erro && err.errorCode() == 0x02);
	int pos = 0;
	CHECK(visca::tryReadZoomPosition(Bytes{0x90, 0x50, 0x02, 0x00, 0x00, 0x00, 0xFF}, pos) && pos == 0x2000);
}

// ---------------------------------------------------------------- movimento

TEST(direcao_sem_diagonal_indesejada)
{
	MotionSettings m;
	auto r = axismath::applyDirectionRules(1.0, 0.2, m); // ~11 graus: horizontal puro
	CHECK(r.second == 0.0 && r.first == 1.0);
	r = axismath::applyDirectionRules(0.15, -1.0, m); // quase vertical
	CHECK(r.first == 0.0);
	r = axismath::applyDirectionRules(0.8, 0.8, m); // diagonal proposital
	CHECK(r.first != 0.0 && r.second != 0.0);
	m.lockSingleAxis = true;
	r = axismath::applyDirectionRules(0.8, 0.7, m);
	CHECK(r.second == 0.0);
}

TEST(zona_morta_e_curva)
{
	CHECK(axismath::deadzone(0.1, 0.12) == 0.0);
	CHECK(std::fabs(axismath::deadzone(1.0, 0.12) - 1.0) < 1e-9);
	CHECK(axismath::deadzone(-0.56, 0.12) < 0);
	CHECK(axismath::curve(0.5, Curve::Progressiva, 2.0) < 0.5); // começo suave
	AxisSettings a;
	a.minSpeed = 1;
	a.maxSpeed = 12;
	CHECK(std::fabs(axismath::targetSpeed(1.0, a) - 12) < 1e-9);
	CHECK(axismath::targetSpeed(0.3, a) < axismath::targetSpeed(0.9, a)); // proporcional à inclinação
}

TEST(reducao_com_zoom)
{
	CHECK(axismath::zoomSpeedFactor(-1, 25) == 1.0);
	CHECK(axismath::zoomSpeedFactor(0, 25) == 1.0);
	CHECK(std::fabs(axismath::zoomSpeedFactor(1, 25) - 0.25) < 1e-9);
	CHECK(axismath::zoomSpeedFactor(0.5, 25) > 0.25 && axismath::zoomSpeedFactor(0.5, 25) < 1);
}

// ---------------------------------------------------------------- controlador

struct Rig {
	std::vector<Bytes> sent;
	Controller c{[this](const Bytes &b) { sent.push_back(b); }};
	double t = 100;
	Rig()
	{
		Camera cam;
		cam.id = "c1";
		c.setCamera(cam);
		c.setMotion(MotionSettings());
		run(0, 0, 0, 3); // passa pelo neutro inicial
		sent.clear();
	}
	void run(double x, double y, double z, int ticks, Source src = Source::Fisico)
	{
		for (int i = 0; i < ticks; i++) {
			t += 0.016;
			c.setAnalog(src, x, y, z, t);
			c.tick(0.016, t);
		}
	}
	bool isPanTilt(const Bytes &b) const { return b.size() == 9 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01; }
	const Bytes *lastPanTilt() const
	{
		for (auto it = sent.rbegin(); it != sent.rend(); ++it)
			if (isPanTilt(*it))
				return &*it;
		return nullptr;
	}
	int countStops() const
	{
		int n = 0;
		for (auto &b : sent)
			if (isPanTilt(b) && b[6] == 0x03 && b[7] == 0x03)
				n++;
		return n;
	}
};

TEST(analogico_direita_move_e_para_ao_soltar)
{
	Rig r;
	r.run(1, 0, 0, 30);
	auto *p = r.lastPanTilt();
	CHECK(p && (*p)[6] == 0x02 && (*p)[7] == 0x03); // direita, sem tilt
	CHECK(r.c.sentPan() > 0 && r.c.sentTilt() == 0);
	r.sent.clear();
	r.run(0, 0, 0, 1);
	CHECK(r.countStops() >= 1); // parada imediata
	CHECK(r.c.sentPan() == 0);
	r.sent.clear();
	r.run(0, 0, 0, 400); // reforço da parada (UDP pode perder pacotes)
	CHECK(r.countStops() >= 5);
	CHECK(r.countStops() <= 8); // acaba sozinho
}

TEST(rampa_gradual_de_aceleracao)
{
	Rig r;
	r.run(1, 0, 0, 1);
	int first = r.c.sentPan();
	r.run(1, 0, 0, 60);
	int later = r.c.sentPan();
	CHECK(first >= 0 && later > first);
}

TEST(sem_inversao_vertical)
{
	Rig r;
	r.run(0, 1, 0, 30); // analógico para cima
	auto *p = r.lastPanTilt();
	CHECK(p && (*p)[7] == 0x01 && (*p)[6] == 0x03); // tilt para cima, sem pan
	Rig d;
	d.run(0, -1, 0, 30);
	p = d.lastPanTilt();
	CHECK(p && (*p)[7] == 0x02);
}

TEST(horizontal_com_desvio_nao_vira_diagonal)
{
	Rig r;
	r.run(0.9, 0.18, 0, 40);
	auto *p = r.lastPanTilt();
	CHECK(p && (*p)[6] == 0x02 && (*p)[7] == 0x03);
}

TEST(preset_ganha_do_analogico)
{
	Rig r;
	r.run(1, 0, 0, 20);
	r.c.recallPreset(3, r.t);
	r.sent.clear();
	r.run(1, 0, 0, 30); // analógico ainda inclinado
	CHECK(r.c.sentPan() == 0);
	for (auto &b : r.sent)
		CHECK(!(r.isPanTilt(b) && b[6] != 0x03)); // nenhum movimento manual
	r.run(0, 0, 0, 2);  // voltou ao centro
	r.run(1, 0, 0, 20); // agora volta a mover
	CHECK(r.c.sentPan() > 0);
}

TEST(watchdog_para_sem_entrada)
{
	Rig r;
	r.run(1, 0, 0, 20);
	CHECK(r.c.sentPan() > 0);
	for (int i = 0; i < 60; i++) { // 960 ms sem setAnalog
		r.t += 0.016;
		r.c.tick(0.016, r.t);
	}
	CHECK(r.c.sentPan() == 0);
}

TEST(guardiao_para_se_o_ciclo_travar)
{
	Rig r;
	r.run(1, 0, 0, 20);
	CHECK(r.c.sentPan() > 0);
	r.sent.clear();
	// o ciclo "travou": nenhum tick há 1 s
	bool tripped = r.c.guardianCheck(monoNow() + 1.0, 500);
	CHECK(tripped);
	CHECK(r.countStops() >= 2); // parada enviada fora do ciclo, repetida
	// ciclo saudável: não dispara
	Rig ok;
	ok.run(1, 0, 0, 5);
	CHECK(!ok.c.guardianCheck(monoNow(), 500));
}

TEST(ciclo_rapido_so_quando_necessario)
{
	Rig r;
	CHECK(!r.c.needsFastTick()); // parado e sem reforço pendente
	r.run(1, 0, 0, 10);
	CHECK(r.c.needsFastTick()); // movendo
	r.run(0, 0, 0, 1);
	CHECK(r.c.needsFastTick()); // reforço da parada em andamento
	r.run(0, 0, 0, 500);        // 8 s depois
	CHECK(!r.c.needsFastTick());
	r.c.recallPreset(2, r.t);
	CHECK(r.c.needsFastTick()); // esperando confirmação do preset
}

TEST(velocidade_menor_no_ar_e_com_zoom)
{
	Rig a;
	a.run(1, 0, 0, 80);
	int normal = a.c.sentPan();
	Rig b;
	b.c.setLiveFactor(0.5);
	b.run(1, 0, 0, 80);
	CHECK(b.c.sentPan() < normal);
	Rig z;
	z.c.setZoomFraction(1.0);
	z.run(1, 0, 0, 80);
	CHECK(z.c.sentPan() < normal && z.c.sentPan() >= 1);
}

TEST(tela_e_controle_nao_somam)
{
	Rig r;
	r.run(1, 0, 0, 40, Source::Fisico);
	int phys = r.c.sentPan();
	r.c.setAnalog(Source::Tela, 1, 0, 0, r.t); // tela também empurra para a direita
	r.run(1, 0, 0, 20, Source::Fisico);
	CHECK(r.c.sentPan() == phys); // não dobrou
}

// ---------------------------------------------------------------- controle físico

TEST(interpretacao_directinput)
{
	InputSnapshot s;
	s.axes[1] = 0.0; // Y no mínimo = analógico para cima
	std::array<double, 8> rest{};
	AxisMap map;
	map.zoomAxis = -1;
	auto in = interp::interpret(s, map, rest, {});
	CHECK(in.y > 0.99 && std::fabs(in.x) < 1e-9);
	s.pov = 9000;
	in = interp::interpret(s, map, rest, {});
	CHECK(in.pressed.count(vbtn::DpadRight) == 1);
	// gatilhos no eixo Z (repouso no meio): RT = Z−
	InputSnapshot t;
	t.axes[2] = 0.0;
	rest[2] = 0.5;
	in = interp::interpret(t, map, rest, {vbtn::axisMinus(2)});
	CHECK(in.pressed.count(vbtn::axisMinus(2)) == 1);
	CHECK(in.analog[vbtn::axisMinus(2)] > 0.99);
}

TEST(segurar_para_confirmar_home)
{
	ButtonRouter r;
	int fired = 0;
	r.setTrigger([&](Action a, int) {
		if (a == Action::Home)
			fired++;
	});
	std::vector<Binding> b(1);
	b[0].button = 3;
	b[0].action = Action::Home;
	std::set<int> down{3};
	r.update(down, b, 10.0, nullptr, 500);
	r.update(down, b, 10.2, nullptr, 500);
	CHECK(fired == 0); // toque curto não manda ao Home
	r.update(down, b, 10.6, nullptr, 500);
	CHECK(fired == 1);
	r.update(down, b, 11.0, nullptr, 500);
	CHECK(fired == 1); // uma vez só
}

TEST(gatilho_zoom_proporcional)
{
	ButtonRouter r;
	std::vector<Binding> b(1);
	b[0].button = vbtn::axisMinus(2);
	b[0].action = Action::ZoomAproximar;
	std::map<int, double> analog{{vbtn::axisMinus(2), 0.4}};
	r.update({}, b, 1.0, &analog, 500);
	CHECK(std::fabs(r.heldZoomAnalog - 0.4) < 1e-9);
	std::map<int, double> none;
	r.update({}, b, 1.1, &none, 500);
	CHECK(r.heldZoomAnalog == 0.0);
}

TEST(lista_de_presets)
{
	Settings s = Settings::createDefault();
	std::string cam = s.cameras[0].id;
	CHECK(s.presetsOf(cam).size() == 4); // câmera nova começa com 1..4
	CHECK(s.nextFreeSlot(cam) == 5);
	s.presetNames.push_back(PresetName{cam, 5, "Coral"});
	s.presetNames.push_back(PresetName{cam, 5, "repetido"});
	s.presetNames.push_back(PresetName{"camera-que-nao-existe", 1, "x"});
	s.normalize();
	CHECK(s.presetsOf(cam).size() == 5);    // repetido e órfão saem
	CHECK(s.presetName(cam, 5) == "Coral"); // o primeiro vale
	s.presetNames.erase(s.presetNames.begin() + 1); // tira o 2 da lista
	CHECK(s.nextFreeSlot(cam) == 2);               // o buraco é reaproveitado
	auto v = s.presetsOf(cam);
	CHECK(v.front().slot == 1 && v.back().slot == 5); // em ordem
	s.cameras[0].presetSlotMax = 5;
	s.presetNames.push_back(PresetName{cam, 2, ""});
	CHECK(s.nextFreeSlot(cam) == -1); // sem número livre dentro do limite da câmera
}

TEST(funcoes_de_velocidade_no_catalogo)
{
	CHECK(actionUsesParameter(Action::VelPanTiltMais));
	CHECK(actionUsesParameter(Action::DefinirVelZoom));
	// sem botão definido de fábrica: o usuário escolhe
	for (auto &b : Settings::defaultBindings())
		CHECK(b.action != Action::VelPanTiltMais && b.action != Action::VelPanTiltMenos &&
		      b.action != Action::VelZoomMais && b.action != Action::VelZoomMenos &&
		      b.action != Action::DefinirVelPanTilt && b.action != Action::DefinirVelZoom);
}

TEST(configuracao_normaliza)
{
	Settings s = Settings::createDefault();
	s.motion.panTiltSpeedPercent = 500;
	s.cameras[0].port = 0;
	s.activeCameraId = "nao-existe";
	s.normalize();
	CHECK(s.motion.panTiltSpeedPercent == 100);
	CHECK(s.cameras[0].port == 1);
	CHECK(s.activeCamera() == &s.cameras[0]);
}

int main()
{
	for (auto &t : tests()) {
		int before = g_fail;
		t.fn();
		std::printf("%s %s\n", g_fail == before ? "[ok]   " : "[FALHA]", t.name);
	}
	std::printf("\n%d verificações, %d falhas\n", g_count, g_fail);
	return g_fail ? 1 : 0;
}
