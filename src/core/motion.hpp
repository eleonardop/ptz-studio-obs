// PTZ Studio OBS - processamento gradual do movimento (zona morta, curva, rampa, anti-diagonal)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "settings.hpp"

#include <utility>

namespace ptz {

namespace axismath {
double deadzone(double v, double dz);
double curve(double a, Curve c, double exponent);
double targetSpeed(double v, const AxisSettings &s);
// Evita que um pequeno desvio no eixo secundário vire movimento diagonal.
std::pair<double, double> applyDirectionRules(double x, double y, const MotionSettings &m);
// Quanto da velocidade de pan/tilt sobra com o zoom nesta posição (0 = aberto, 1 = máximo; <0 = desconhecida).
double zoomSpeedFactor(double fraction, int minPercent);
} // namespace axismath

class AxisChannel {
public:
	double current() const { return cur_; }
	void reset()
	{
		last_ = 0;
		cur_ = 0;
	}
	double filter(double v, const AxisSettings &s);
	double step(double target, double dt, const AxisSettings &s);

private:
	double last_ = 0;
	double cur_ = 0;
};

struct MotionOutput {
	double pan = 0, tilt = 0, zoom = 0;
};

class MotionProcessor {
public:
	void reset()
	{
		pan_.reset();
		tilt_.reset();
		zoom_.reset();
	}
	void resetZoom() { zoom_.reset(); }
	// x: direita +, y: cima +, z: aproximar +. Saída em unidades de velocidade com sinal.
	MotionOutput process(double x, double y, double z, double dt, const MotionSettings &m);

private:
	AxisChannel pan_, tilt_, zoom_;
};

} // namespace ptz
