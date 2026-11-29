// PTZ Studio OBS - interpretação do controle físico (eixos, botões, gatilhos, segurar para confirmar)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "settings.hpp"

#include <array>
#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace ptz {

double monoNow(); // segundos, relógio monotônico

// Leitura bruta: eixos normalizados 0..1; POV em centésimos de grau (-1 = centro)
struct InputSnapshot {
	std::vector<bool> buttons;
	std::array<double, 8> axes{0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5};
	int pov = -1;
};

struct InterpretedInput {
	double x = 0, y = 0, z = 0; // direita +, cima +, aproximar +
	std::set<int> pressed;
	std::map<int, double> analog; // pressão 0..1 das entradas de eixo observadas (gatilhos)
};

namespace interp {
constexpr double kAxisPressThreshold = 0.35;
constexpr double kAnalogFloor = 0.03;
double triggerAmount(double delta, bool plusSide, double rest);
InterpretedInput interpret(const InputSnapshot &s, const AxisMap &map, const std::array<double, 8> &rest,
			   const std::vector<int> &watchedAxisInputs);
// Analógico "no centro" ao conectar ou reativar o controle: dentro da zona morta de cada eixo, com piso de 2%
// (o mesmo que o controlador usa para considerar a entrada parada). Sem o piso, zona morta 0% ou menor que a folga
// do analógico nunca reconhecia o centro e o GameSir não movia mais (auditoria da 1.2.3, M1).
constexpr double kCenterFloor = 0.02;
double centerTolerance(double deadzone);
bool sticksCentered(const InterpretedInput &in, const MotionSettings &m, const AxisMap &map);
} // namespace interp

class ButtonRouter {
public:
	using Trigger = std::function<void(Action, int)>;
	void setTrigger(Trigger t) { trigger_ = std::move(t); }
	void update(const std::set<int> &pressed, const std::vector<Binding> &bindings, double now,
		    const std::map<int, double> *analog, int holdMs);
	void reset();

	int heldPan = 0, heldTilt = 0, heldZoom = 0, heldFocus = 0, heldBright = 0, heldExposure = 0;
	double heldZoomAnalog = 0;
	Action holdingAction = Action::Nenhuma;
	double holdProgress = 0;

	static bool holdToConfirm(Action a) { return a == Action::Home || a == Action::SalvarPreset; }
	// Botão que também faz parte de uma combinação: a função dele sozinho espera este tempo
	// (ou o botão ser solto) para ter certeza de que o outro botão da combinação não vem logo depois.
	static constexpr double kComboWindow = 0.15;

private:
	using Key = std::tuple<int, int, int>;
	struct Deferred {
		Action action = Action::Nenhuma;
		int parameter = 0;
		double since = 0;
		bool untilRelease = false; // modificador: a função dele sozinho só vale ao soltar sem ter usado a combinação
	};
	Trigger trigger_;
	std::set<Key> prevActive_;
	std::map<Key, double> holdSince_;
	std::set<Key> holdFired_;
	std::map<int, Deferred> deferred_; // por botão
};

// Repouso dos eixos (gatilhos): gravado só depois que todos ficam parados um instante.
class RestTracker {
public:
	double stableSeconds = 0.3;
	double tolerance = 0.01;
	double jumpLimit = 0.25;

	std::array<double, 8> rest{0, 0, 0, 0, 0, 0, 0, 0};
	bool ready = false;
	bool warned = false;

	void reset()
	{
		ready = false;
		hasCand_ = false;
		warned = false;
	}
	void forgetHistory()
	{
		reset();
		hasLast_ = false;
	}
	bool offer(const std::array<double, 8> &axes, double now);

private:
	std::array<double, 8> cand_{};
	bool hasCand_ = false;
	double candSince_ = 0;
	std::array<double, 8> last_{};
	bool hasLast_ = false;
};

} // namespace ptz
