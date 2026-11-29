// PTZ Studio OBS - interpretação do controle físico
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "input.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ptz {

double monoNow()
{
	using namespace std::chrono;
	return duration<double>(steady_clock::now().time_since_epoch()).count();
}

namespace interp {

double triggerAmount(double delta, bool plusSide, double rest)
{
	double travel = plusSide ? 1.0 - rest : rest;
	travel = std::max(0.2, std::min(1.0, travel));
	double a = (plusSide ? delta : -delta) / travel;
	return a < kAnalogFloor ? 0 : std::min(1.0, a);
}

InterpretedInput interpret(const InputSnapshot &s, const AxisMap &map, const std::array<double, 8> &rest,
			   const std::vector<int> &watched)
{
	InterpretedInput r;
	for (size_t i = 0; i < s.buttons.size(); i++)
		if (s.buttons[i])
			r.pressed.insert((int)i);

	if (s.pov >= 0) {
		int a = s.pov;
		if (a >= 31500 || a <= 4500)
			r.pressed.insert(vbtn::DpadUp);
		if (a >= 4500 && a <= 13500)
			r.pressed.insert(vbtn::DpadRight);
		if (a >= 13500 && a <= 22500)
			r.pressed.insert(vbtn::DpadDown);
		if (a >= 22500 && a <= 31500)
			r.pressed.insert(vbtn::DpadLeft);
	}

	for (int id : watched) {
		if (id < 2000 || id >= 4000)
			continue;
		int axis = id % 1000;
		if (axis < 0 || axis >= 8)
			continue;
		double rv = rest[axis];
		double delta = s.axes[axis] - rv;
		bool plus = id < 3000;
		if (plus ? delta > kAxisPressThreshold : delta < -kAxisPressThreshold)
			r.pressed.insert(id);
		double amount = triggerAmount(delta, plus, rv);
		if (amount > 0)
			r.analog[id] = amount;
	}

	auto norm = [&](int i) { return (i < 0 || i >= 8) ? 0.0 : (s.axes[i] - 0.5) * 2.0; };
	r.x = norm(map.panAxis);
	r.y = -norm(map.tiltAxis); // DirectInput: para cima = valor menor
	if (map.fullPanTilt && map.limitDiagonal) {
		double mag = std::sqrt(r.x * r.x + r.y * r.y);
		if (mag > 1) {
			r.x /= mag;
			r.y /= mag;
		}
	}
	r.z = std::max(-1.0, std::min(1.0, -norm(map.zoomAxis)));
	return r;
}

double centerTolerance(double deadzone)
{
	return std::max(kCenterFloor, deadzone);
}

bool sticksCentered(const InterpretedInput &in, const MotionSettings &m, const AxisMap &map)
{
	return std::fabs(in.x) <= centerTolerance(m.pan.deadzone) && std::fabs(in.y) <= centerTolerance(m.tilt.deadzone) &&
	       (map.zoomAxis < 0 || std::fabs(in.z) <= centerTolerance(m.zoom.deadzone));
}

} // namespace interp

void ButtonRouter::reset()
{
	prevActive_.clear();
	holdSince_.clear();
	holdFired_.clear();
	deferred_.clear();
	heldPan = heldTilt = heldZoom = heldFocus = heldBright = heldExposure = 0;
	heldZoomAnalog = 0;
	holdingAction = Action::Nenhuma;
	holdProgress = 0;
}

void ButtonRouter::update(const std::set<int> &now, const std::vector<Binding> &bindings, double clock,
			  const std::map<int, double> *analog, int holdMs)
{
	auto comboActive = [&](const Binding &b) {
		// Uma combinação ativa (modificador + botão) tem prioridade sobre o botão isolado.
		if (b.modifier >= 0)
			return false;
		for (auto &o : bindings)
			if (o.modifier >= 0 && o.button == b.button && o.action != Action::Nenhuma &&
			    now.count(o.modifier))
				return true;
		return false;
	};

	// Combinações (modificador + botão): a ordem em que os dois botões descem não pode mudar o resultado.
	auto isComboBase = [&](int button) {
		for (auto &o : bindings)
			if (o.modifier >= 0 && o.button == button && o.action != Action::Nenhuma)
				return true;
		return false;
	};
	auto isModifier = [&](int button) {
		for (auto &o : bindings)
			if (o.modifier == button && o.action != Action::Nenhuma)
				return true;
		return false;
	};
	auto instant = [](Action a) {
		switch (a) {
		case Action::PanEsquerda:
		case Action::PanDireita:
		case Action::TiltCima:
		case Action::TiltBaixo:
		case Action::ZoomAproximar:
		case Action::ZoomAfastar:
		case Action::FocoProximo:
		case Action::FocoDistante:
		case Action::BrilhoMais:
		case Action::BrilhoMenos:
		case Action::ExposicaoMais:
		case Action::ExposicaoMenos:
		case Action::Parar: // parar nunca espera
			return false;
		default:
			return !holdToConfirm(a);
		}
	};

	std::vector<const Binding *> active;
	double zoomAnalog = 0;
	for (auto &b : bindings) {
		if (b.action == Action::Nenhuma)
			continue;
		if (analog && b.button >= 2000 &&
		    (b.action == Action::ZoomAproximar || b.action == Action::ZoomAfastar)) {
			if (b.modifier >= 0 && !now.count(b.modifier))
				continue;
			if (comboActive(b))
				continue;
			auto it = analog->find(b.button);
			if (it != analog->end())
				zoomAnalog += (b.action == Action::ZoomAproximar ? 1 : -1) * it->second;
			continue;
		}
		if (!now.count(b.button))
			continue;
		if (b.modifier >= 0 && !now.count(b.modifier))
			continue;
		if (comboActive(b))
			continue;
		active.push_back(&b);
	}

	int pan = 0, tilt = 0, zoom = 0, focus = 0, bright = 0, expo = 0;
	double holdProg = 0;
	Action holdAct = Action::Nenhuma;
	std::set<Key> keys;
	for (auto *b : active) {
		Key key{b->button, b->modifier, (int)b->action};
		keys.insert(key);
		switch (b->action) {
		case Action::PanEsquerda:
			pan -= 1;
			break;
		case Action::PanDireita:
			pan += 1;
			break;
		case Action::TiltCima:
			tilt += 1;
			break;
		case Action::TiltBaixo:
			tilt -= 1;
			break;
		case Action::ZoomAproximar:
			zoom += 1;
			break;
		case Action::ZoomAfastar:
			zoom -= 1;
			break;
		case Action::FocoDistante:
			focus += 1;
			break;
		case Action::FocoProximo:
			focus -= 1;
			break;
		case Action::BrilhoMais:
			bright += 1;
			break;
		case Action::BrilhoMenos:
			bright -= 1;
			break;
		case Action::ExposicaoMais:
			expo += 1;
			break;
		case Action::ExposicaoMenos:
			expo -= 1;
			break;
		default:
			if (holdToConfirm(b->action) && holdMs > 0) {
				auto it = holdSince_.find(key);
				if (it == holdSince_.end())
					it = holdSince_.emplace(key, clock).first;
				double prog = (clock - it->second) * 1000.0 / std::max(1, holdMs);
				if (prog >= 1) {
					if (holdFired_.insert(key).second && trigger_)
						trigger_(b->action, b->parameter);
				} else if (prog > holdProg) {
					holdProg = prog;
					holdAct = b->action;
				}
			} else if (!prevActive_.count(key)) {
				bool mod = b->modifier < 0 && instant(b->action) && isModifier(b->button);
				bool base = b->modifier < 0 && instant(b->action) && isComboBase(b->button);
				if (b->modifier >= 0) {
					// a combinação venceu: os botões dela não disparam mais a função de botão sozinho
					deferred_.erase(b->button);
					deferred_.erase(b->modifier);
					if (trigger_)
						trigger_(b->action, b->parameter);
				} else if (mod || base) {
					Deferred d;
					d.action = b->action;
					d.parameter = b->parameter;
					d.since = clock;
					d.untilRelease = mod;
					deferred_[b->button] = d;
				} else if (trigger_) {
					trigger_(b->action, b->parameter);
				}
			}
			break;
		}
	}
	// funções de botão sozinho que estavam esperando: valem ao soltar ou depois da janela
	for (auto it = deferred_.begin(); it != deferred_.end();) {
		int button = it->first;
		bool comboNow = false;
		for (auto &o : bindings)
			if (o.modifier >= 0 && o.action != Action::Nenhuma && (o.button == button || o.modifier == button) &&
			    now.count(o.button) && now.count(o.modifier))
				comboNow = true;
		if (comboNow) {
			it = deferred_.erase(it);
			continue;
		}
		bool down = now.count(button) > 0;
		bool fire = !down || (!it->second.untilRelease && clock - it->second.since >= kComboWindow);
		if (fire) {
			Deferred d = it->second;
			it = deferred_.erase(it);
			if (trigger_)
				trigger_(d.action, d.parameter);
		} else
			++it;
	}
	for (auto it = holdSince_.begin(); it != holdSince_.end();) {
		if (!keys.count(it->first)) {
			holdFired_.erase(it->first);
			it = holdSince_.erase(it);
		} else
			++it;
	}
	prevActive_ = keys;
	holdProgress = holdProg;
	holdingAction = holdAct;
	auto c1 = [](int v) { return std::max(-1, std::min(1, v)); };
	heldPan = c1(pan);
	heldTilt = c1(tilt);
	heldZoom = c1(zoom);
	heldFocus = c1(focus);
	heldBright = c1(bright);
	heldExposure = c1(expo);
	heldZoomAnalog = std::max(-1.0, std::min(1.0, zoomAnalog));
}

static double maxDiff(const std::array<double, 8> &a, const std::array<double, 8> &b)
{
	double m = 0;
	for (size_t i = 0; i < a.size(); i++)
		m = std::max(m, std::fabs(a[i] - b[i]));
	return m;
}

bool RestTracker::offer(const std::array<double, 8> &axes, double now)
{
	if (ready)
		return true;
	if (!hasCand_ || maxDiff(cand_, axes) > tolerance) {
		cand_ = axes;
		hasCand_ = true;
		candSince_ = now;
		return false;
	}
	if (now - candSince_ < stableSeconds)
		return false;
	if (hasLast_ && maxDiff(last_, cand_) > jumpLimit) {
		rest = last_; // gatilho apertado ao conectar: mantém o repouso anterior
		warned = true;
	} else {
		rest = cand_;
		warned = false;
	}
	last_ = rest;
	hasLast_ = true;
	ready = true;
	return true;
}

} // namespace ptz
