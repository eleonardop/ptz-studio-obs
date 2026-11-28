// PTZ Studio OBS - modelos de configuração
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "settings.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>

namespace ptz {

const std::vector<ActionInfo> &actionCatalog()
{
	static const std::vector<ActionInfo> all = {
		{Action::Nenhuma, "(sem função)", false},
		{Action::PanEsquerda, "Pan esquerda", false},
		{Action::PanDireita, "Pan direita", false},
		{Action::TiltCima, "Tilt para cima", false},
		{Action::TiltBaixo, "Tilt para baixo", false},
		{Action::ZoomAproximar, "Zoom aproximar", false},
		{Action::ZoomAfastar, "Zoom afastar", false},
		{Action::FocoProximo, "Foco próximo", false},
		{Action::FocoDistante, "Foco distante", false},
		{Action::Parar, "Parar movimentos", false},
		{Action::SalvarPreset, "Gravar preset (nº no parâmetro)", true},
		{Action::AcionarPreset, "Acionar preset (nº no parâmetro)", true},
		{Action::Home, "Posição inicial (Home)", false},
		{Action::AutoFoco, "Alternar foco automático", false},
		{Action::FocoUmToque, "Focar agora (1 toque)", false},
		{Action::BrilhoMais, "Brilho da imagem +", false},
		{Action::BrilhoMenos, "Brilho da imagem −", false},
		{Action::ExposicaoMais, "Exposição +", false},
		{Action::ExposicaoMenos, "Exposição −", false},
		{Action::ProximaCamera, "Próxima câmera", false},
		{Action::CameraAnterior, "Câmera anterior", false},
		{Action::VelPanTiltMais, "Velocidade Pan/Tilt + (passo % no parâmetro)", true},
		{Action::VelPanTiltMenos, "Velocidade Pan/Tilt − (passo % no parâmetro)", true},
		{Action::VelZoomMais, "Velocidade do zoom + (passo % no parâmetro)", true},
		{Action::VelZoomMenos, "Velocidade do zoom − (passo % no parâmetro)", true},
		{Action::DefinirVelPanTilt, "Definir velocidade Pan/Tilt (% no parâmetro)", true},
		{Action::DefinirVelZoom, "Definir velocidade do zoom (% no parâmetro)", true},
		{Action::RastreamentoIA, "Rastreamento por IA (liga/desliga)", false},
	};
	return all;
}

const char *actionName(Action a)
{
	for (auto &i : actionCatalog())
		if (i.action == a)
			return i.nome;
	return "?";
}

bool actionUsesParameter(Action a)
{
	for (auto &i : actionCatalog())
		if (i.action == a)
			return i.usaParametro;
	return false;
}

namespace vbtn {
static const char *kAxisNames[] = {"X", "Y", "Z", "Rot X", "Rot Y", "Rot Z", "Slider 1", "Slider 2"};
std::string describe(int id)
{
	char buf[64];
	if (id < 0)
		return "não detectado";
	if (id < 128) {
		// nomes do GameSir / Xbox no modo Windows (podem variar em outros controles)
		static const char *xb[] = {"A", "B", "X", "Y", "LB", "RB", "View", "Menu", "L3", "R3"};
		if (id < 10)
			std::snprintf(buf, sizeof buf, "Botão %d (%s)", id, xb[id]);
		else
			std::snprintf(buf, sizeof buf, "Botão %d", id);
		return buf;
	}
	switch (id) {
	case DpadUp:
		return "Direcional ↑";
	case DpadRight:
		return "Direcional →";
	case DpadDown:
		return "Direcional ↓";
	case DpadLeft:
		return "Direcional ←";
	default:
		break;
	}
	if (id == axisPlus(2))
		return "Eixo Z (+) · LT";
	if (id == axisMinus(2))
		return "Eixo Z (−) · RT";
	if (id >= 2000 && id < 3000) {
		std::snprintf(buf, sizeof buf, "Eixo %s (+)", kAxisNames[std::clamp(id - 2000, 0, 7)]);
		return buf;
	}
	if (id >= 3000 && id < 4000) {
		std::snprintf(buf, sizeof buf, "Eixo %s (−)", kAxisNames[std::clamp(id - 3000, 0, 7)]);
		return buf;
	}
	std::snprintf(buf, sizeof buf, "Entrada %d", id);
	return buf;
}
} // namespace vbtn

std::string newId()
{
	static std::mt19937_64 rng((uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count());
	char buf[20];
	std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)rng());
	return buf;
}

std::vector<Binding> Settings::defaultBindings()
{
	// Botões do GameSir Nova 2 Lite no modo Windows (XInput lido pelo DirectInput):
	// 0=A 1=B 2=X 3=Y 4=LB 5=RB 6=View 7=Menu 8=L3 9=R3; gatilhos no eixo Z (LT = Z+, RT = Z−).
	// São sugestões: confirme em Configurações > Controle com o botão "Detectar".
	std::vector<Binding> b;
	auto add = [&](int button, Action a, int prm = 0) {
		Binding x;
		x.button = button;
		x.action = a;
		x.parameter = prm;
		b.push_back(x);
	};
	add(2, Action::Parar);
	add(3, Action::Home);
	add(4, Action::FocoProximo);
	add(5, Action::FocoDistante);
	add(0, Action::FocoUmToque);
	add(vbtn::DpadUp, Action::AcionarPreset, 1);
	add(vbtn::DpadRight, Action::AcionarPreset, 2);
	add(vbtn::DpadDown, Action::AcionarPreset, 3);
	add(vbtn::DpadLeft, Action::AcionarPreset, 4);
	add(vbtn::axisMinus(2), Action::ZoomAproximar); // RT
	add(vbtn::axisPlus(2), Action::ZoomAfastar);    // LT
	add(7, Action::ProximaCamera);
	return b;
}

Settings Settings::createDefault()
{
	Settings s;
	Camera c;
	c.id = newId();
	s.cameras.push_back(c);
	s.activeCameraId = c.id;
	s.bindings = defaultBindings();
	s.seedPresets(c.id, 4);
	return s;
}

static double clampd(double v, double lo, double hi)
{
	return std::max(lo, std::min(hi, v));
}

static void normAxis(AxisSettings &a, int hardMax)
{
	a.sensitivity = clampd(a.sensitivity, 0.1, 3.0);
	a.deadzone = clampd(a.deadzone, 0.0, 0.9);
	a.maxSpeed = std::clamp(a.maxSpeed, 1, hardMax);
	a.minSpeed = std::clamp(a.minSpeed, 1, a.maxSpeed);
	a.curveExponent = clampd(a.curveExponent, 1.0, 6.0);
	a.accelPerSecond = clampd(a.accelPerSecond, 0, 1000);
	a.decelPerSecond = clampd(a.decelPerSecond, 0, 1000);
	a.smoothing = clampd(a.smoothing, 0, 0.95);
	a.noiseThreshold = clampd(a.noiseThreshold, 0, 0.2);
	int c = (int)a.curve;
	if (c < 0 || c > 3)
		a.curve = Curve::Progressiva;
}

void Settings::normalize()
{
	if (cameras.empty()) {
		Camera c;
		c.id = newId();
		cameras.push_back(c);
	}
	for (auto &c : cameras) {
		if (c.id.empty())
			c.id = newId();
		c.port = std::clamp(c.port, 1, 65535);
		c.viscaAddress = std::clamp(c.viscaAddress, 1, 7);
		c.maxPanSpeed = std::clamp(c.maxPanSpeed, 1, visca::kMaxPanSpeed);
		c.maxTiltSpeed = std::clamp(c.maxTiltSpeed, 1, visca::kMaxTiltSpeed);
		c.maxZoomSpeed = std::clamp(c.maxZoomSpeed, 1, visca::kMaxZoomSpeed);
		c.commandIntervalMs = std::clamp(c.commandIntervalMs, 10, 500);
		c.presetSlotMax = std::clamp(c.presetSlotMax, 1, 254);
	}
	if (!findCamera(activeCameraId))
		activeCameraId = cameras.front().id;
	normAxis(motion.pan, visca::kMaxPanSpeed);
	normAxis(motion.tilt, visca::kMaxTiltSpeed);
	normAxis(motion.zoom, visca::kMaxZoomSpeed);
	motion.angularToleranceDeg = clampd(motion.angularToleranceDeg, 0, 44);
	motion.panTiltSpeedPercent = std::clamp(motion.panTiltSpeedPercent, 1, 100);
	motion.zoomSpeedPercent = std::clamp(motion.zoomSpeedPercent, 1, 100);
	motion.zoomReductionMinPercent = std::clamp(motion.zoomReductionMinPercent, 5, 100);
	axisMap.panAxis = std::clamp(axisMap.panAxis, -1, 7);
	axisMap.tiltAxis = std::clamp(axisMap.tiltAxis, -1, 7);
	axisMap.zoomAxis = std::clamp(axisMap.zoomAxis, -1, 7);
	bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
				      [](const Binding &b) {
					      int a = (int)b.action;
					      return b.button < 0 || a <= 0 || a >= (int)Action::Count;
				      }),
		       bindings.end());
	presetButtons = std::clamp(presetButtons, 4, 32);
	// lista de presets: números válidos, sem repetição, só de câmeras que existem
	{
		std::vector<PresetName> clean;
		for (auto &p : presetNames) {
			const Camera *c = findCamera(p.cameraId);
			if (!c || p.slot < 0 || p.slot > 254)
				continue;
			bool dup = false;
			for (auto &q : clean)
				if (q.cameraId == p.cameraId && q.slot == p.slot)
					dup = true;
			if (!dup)
				clean.push_back(p);
		}
		presetNames.swap(clean);
	}
	liveSpeedPercent = std::clamp(liveSpeedPercent, 10, 100);
	motion.presetSpeedPercent = std::clamp(motion.presetSpeedPercent, 1, 100);
	for (auto &c : cameras) {
		if ((int)c.trackCmd < 0 || (int)c.trackCmd > 3)
			c.trackCmd = TrackCmd::Nenhum;
		if ((int)c.presetSpeedCmd < 0 || (int)c.presetSpeedCmd > 2)
			c.presetSpeedCmd = PresetSpeedCmd::Nenhum;
		c.httpPort = std::clamp(c.httpPort, 1, 65535);
	}
	for (auto &sp : scenePresets) {
		sp.slot = std::clamp(sp.slot, -1, 254);
		sp.tracking = std::clamp(sp.tracking, 0, 2);
	}
	// cena sem preset e sem rastreamento não faz nada
	scenePresets.erase(std::remove_if(scenePresets.begin(), scenePresets.end(),
					  [](const ScenePreset &sp) { return sp.slot < 0 && sp.tracking == 0; }),
			   scenePresets.end());
	if ((int)liveGuard < 0 || (int)liveGuard > 2)
		liveGuard = LiveGuard::Confirmar;
	holdMs = std::clamp(holdMs, 0, 3000);
}

const Camera *Settings::findCamera(const std::string &id) const
{
	for (auto &c : cameras)
		if (c.id == id)
			return &c;
	return nullptr;
}

const Camera *Settings::activeCamera() const
{
	auto c = findCamera(activeCameraId);
	return c ? c : (cameras.empty() ? nullptr : &cameras.front());
}

std::vector<PresetName> Settings::presetsOf(const std::string &cameraId) const
{
	std::vector<PresetName> v;
	for (auto &p : presetNames)
		if (p.cameraId == cameraId)
			v.push_back(p);
	std::sort(v.begin(), v.end(), [](const PresetName &a, const PresetName &b) { return a.slot < b.slot; });
	return v;
}

bool Settings::hasPreset(const std::string &cameraId, int slot) const
{
	for (auto &p : presetNames)
		if (p.cameraId == cameraId && p.slot == slot)
			return true;
	return false;
}

int Settings::nextFreeSlot(const std::string &cameraId) const
{
	const Camera *c = findCamera(cameraId);
	int mx = c ? c->presetSlotMax : 254;
	for (int i = 1; i <= mx; i++)
		if (!hasPreset(cameraId, i))
			return i;
	return -1;
}

void Settings::seedPresets(const std::string &cameraId, int n)
{
	for (int i = 1; i <= n; i++)
		if (!hasPreset(cameraId, i))
			presetNames.push_back(PresetName{cameraId, i, ""});
}

std::string Settings::presetName(const std::string &cameraId, int slot) const
{
	for (auto &p : presetNames)
		if (p.cameraId == cameraId && p.slot == slot)
			return p.name;
	return {};
}

} // namespace ptz
