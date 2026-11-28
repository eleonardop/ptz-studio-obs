// PTZ Studio OBS - modelos de configuração (sem dependência de Qt/OBS)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "visca.hpp"

#include <map>
#include <string>
#include <vector>

namespace ptz {

enum class Curve { Linear = 0, Progressiva = 1, Suave = 2, Agressiva = 3 };
enum class AxisPriority { Nenhuma = 0, Horizontal = 1, Vertical = 2 };
// Presets e Home da câmera que está no ar (eles movem a imagem da transmissão).
enum class LiveGuard { Permitir = 0, Confirmar = 1, Bloquear = 2 };

enum class Action {
	Nenhuma = 0,
	PanEsquerda,
	PanDireita,
	TiltCima,
	TiltBaixo,
	ZoomAproximar,
	ZoomAfastar,
	FocoProximo,
	FocoDistante,
	Parar,
	SalvarPreset,
	AcionarPreset,
	Home,
	AutoFoco,
	FocoUmToque,
	BrilhoMais,
	BrilhoMenos,
	ExposicaoMais,
	ExposicaoMenos,
	ProximaCamera,
	CameraAnterior,
	VelPanTiltMais,     // parâmetro = passo em % (0 = 10)
	VelPanTiltMenos,
	VelZoomMais,
	VelZoomMenos,
	DefinirVelPanTilt,  // parâmetro = % exata
	DefinirVelZoom,
	RastreamentoIA,     // liga/desliga o rastreamento por IA da câmera ativa
	Count
};

struct ActionInfo {
	Action action;
	const char *nome; // UTF-8
	bool usaParametro;
};
const std::vector<ActionInfo> &actionCatalog();
const char *actionName(Action a);
bool actionUsesParameter(Action a);

struct Camera {
	std::string id; // identificador estável
	std::string name = "Câmera 1";
	std::string ip = "192.168.1.100";
	int port = 1259;
	Transport transport = Transport::UdpPuro;
	int viscaAddress = 1;
	int maxPanSpeed = 24;
	int maxTiltSpeed = 20;
	int maxZoomSpeed = 8;
	int commandIntervalMs = 40;
	int presetSlotMax = 254;
	bool healthCheck = true;
	// Nome da fonte de vídeo desta câmera no OBS (para o aviso "no ar"). Vazio = sem aviso.
	std::string obsSource;

	// Rastreamento por IA: comando aceito pela câmera; trackStatus = ela informa se está ligado (81 09 7E 11 54 FF)
	TrackCmd trackCmd = TrackCmd::Nenhum;
	bool trackStatus = false;
	int httpPort = 80; // página web da câmera (rastreamento por HTTP)
	// Velocidade de ida ao preset: comando aceito pela câmera
	PresetSpeedCmd presetSpeedCmd = PresetSpeedCmd::Nenhum;
	bool positionInquiry = false; // a câmera informa a posição de pan/tilt (81 09 06 12 FF)
	bool featuresTested = false;  // o teste de recursos já rodou nesta câmera
};

struct AxisSettings {
	bool invert = false;
	double sensitivity = 1.0;
	double deadzone = 0.12;
	int minSpeed = 1;
	int maxSpeed = 12;
	Curve curve = Curve::Progressiva;
	double curveExponent = 2.0;
	double accelPerSecond = 40;  // unidades de velocidade por segundo, 0 = instantâneo
	double decelPerSecond = 120; // idem
	double smoothing = 0.0;
	double noiseThreshold = 0.01;
	bool softStopOnRelease = false;
};

struct MotionSettings {
	AxisSettings pan;
	AxisSettings tilt;
	AxisSettings zoom;
	double angularToleranceDeg = 18;
	AxisPriority priority = AxisPriority::Nenhuma;
	bool lockSingleAxis = false;
	int panTiltSpeedPercent = 65; // 1..100
	int presetSpeedPercent = 50;  // 1..100: velocidade de ida ao preset (se a câmera aceitar)
	bool presetSpeedFollowsPanTilt = false; // preset na mesma velocidade do controle (analógico todo inclinado)
	int zoomSpeedPercent = 60;    // 1..100 (todo comando de zoom: tela, botões, gatilhos e atalhos)
	bool reducePanTiltWithZoom = true;
	int zoomReductionMinPercent = 25; // 5..100
	MotionSettings()
	{
		pan.maxSpeed = 12;
		tilt.maxSpeed = 10;
		zoom.maxSpeed = 5;
		zoom.deadzone = 0.10;
	}
};

// Índices de eixo DirectInput: 0=X 1=Y 2=Z 3=RotX 4=RotY 5=RotZ 6=Slider1 7=Slider2; -1 = nenhum
struct AxisMap {
	int panAxis = 0;
	int tiltAxis = 1;
	int zoomAxis = 4;
	bool fullPanTilt = true;  // um analógico comanda pan e tilt juntos (diagonais incluídas)
	bool limitDiagonal = true; // limita o vetor ao raio 1
};

// Identificadores de entrada do controle: 0..127 botões; 1000..1003 direcional (cima, direita, baixo, esquerda);
// 2000+eixo = eixo para o lado positivo; 3000+eixo = lado negativo (gatilhos).
namespace vbtn {
constexpr int DpadUp = 1000, DpadRight = 1001, DpadDown = 1002, DpadLeft = 1003;
inline int axisPlus(int axis)
{
	return 2000 + axis;
}
inline int axisMinus(int axis)
{
	return 3000 + axis;
}
std::string describe(int id);
} // namespace vbtn

struct Binding {
	int button = -1;
	int modifier = -1;
	Action action = Action::Nenhuma;
	int parameter = 0;
};

struct ScenePreset {
	std::string scene;    // nome da cena no OBS
	std::string cameraId; // câmera
	int slot = 1;         // preset (-1 = nenhum: só o rastreamento)
	bool onPreview = true; // verdadeiro: ao entrar na Prévia (Modo Estúdio). Falso: ao entrar no Programa
	int tracking = 0;      // rastreamento por IA: 0 = não mexe, 1 = ligar (depois do preset), 2 = desligar
};

// Um preset da lista de uma câmera (o nome pode ficar vazio: aparece como "Preset N").
struct PresetName {
	std::string cameraId;
	int slot = 0;
	std::string name;
};

struct Settings {
	std::vector<Camera> cameras;
	std::string activeCameraId;
	MotionSettings motion;
	AxisMap axisMap;
	std::vector<Binding> bindings;
	std::string joystickName; // controle preferido (vazio = primeiro GameSir, senão o primeiro)
	bool joystickEnabled = true;
	std::vector<PresetName> presetNames; // lista de presets de cada câmera
	int presetButtons = 12;              // só para migrar configurações da versão 1.0 (12 botões)
	std::vector<ScenePreset> scenePresets;
	bool scenePresetsEnabled = true;
	bool liveWarning = true;
	bool liveLimitSpeed = true;
	int liveSpeedPercent = 60; // 10..100: velocidade de pan/tilt/zoom que sobra com a câmera no ar
	LiveGuard liveGuard = LiveGuard::Confirmar; // presets e Home com a câmera no ar
	int holdMs = 500;          // botões do controle "segurar para confirmar" (Home, gravar preset)

	static Settings createDefault();
	void normalize();
	const Camera *activeCamera() const;
	const Camera *findCamera(const std::string &id) const;
	std::string presetName(const std::string &cameraId, int slot) const;
	// Presets da câmera em ordem de número.
	std::vector<PresetName> presetsOf(const std::string &cameraId) const;
	bool hasPreset(const std::string &cameraId, int slot) const;
	// Menor número livre a partir de 1 (dentro do limite da câmera); -1 se não houver.
	int nextFreeSlot(const std::string &cameraId) const;
	// Cria os presets 1..n para uma câmera nova.
	void seedPresets(const std::string &cameraId, int n);
	static std::vector<Binding> defaultBindings();
};

std::string newId();

} // namespace ptz
