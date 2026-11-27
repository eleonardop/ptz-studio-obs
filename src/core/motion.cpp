// PTZ Studio OBS - processamento gradual do movimento
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "motion.hpp"

#include <algorithm>
#include <cmath>

namespace ptz {

static double clampd(double v, double lo, double hi)
{
	return std::max(lo, std::min(hi, v));
}
static double sgn(double v)
{
	return v > 0 ? 1.0 : v < 0 ? -1.0 : 0.0;
}

namespace axismath {

double deadzone(double v, double dz)
{
	dz = clampd(dz, 0, 0.95);
	double a = std::fabs(v);
	if (a <= dz)
		return 0;
	return sgn(v) * std::min(1.0, (a - dz) / (1.0 - dz));
}

double curve(double a, Curve c, double exponent)
{
	a = clampd(a, 0, 1);
	exponent = clampd(exponent, 1.0, 6.0);
	switch (c) {
	case Curve::Linear:
		return a;
	case Curve::Progressiva:
		return std::pow(a, exponent);
	case Curve::Suave:
		return a * a * (3 - 2 * a);
	case Curve::Agressiva:
		return std::pow(a, 1.0 / exponent);
	}
	return a;
}

double targetSpeed(double v, const AxisSettings &s)
{
	double a = std::fabs(v);
	if (a <= 0)
		return 0;
	double c = curve(a, s.curve, s.curveExponent);
	int mn = std::max(1, s.minSpeed);
	int mx = std::max(mn, s.maxSpeed);
	return sgn(v) * (mn + (mx - mn) * c);
}

std::pair<double, double> applyDirectionRules(double x, double y, const MotionSettings &m)
{
	double ax = std::fabs(x), ay = std::fabs(y);
	if (ax == 0 || ay == 0)
		return {x, y};
	if (m.lockSingleAxis)
		return ax >= ay ? std::make_pair(x, 0.0) : std::make_pair(0.0, y);
	double tol = clampd(m.angularToleranceDeg, 0, 44);
	double tolH = std::min(44.0, tol * (m.priority == AxisPriority::Horizontal ? 2 : 1));
	double tolV = std::min(44.0, tol * (m.priority == AxisPriority::Vertical ? 2 : 1));
	double angle = std::atan2(ay, ax) * 180.0 / 3.14159265358979323846; // 0 = horizontal puro
	if (angle < tolH)
		return {x, 0.0};
	if (90.0 - angle < tolV)
		return {0.0, y};
	return {x, y};
}

double zoomSpeedFactor(double fraction, int minPercent)
{
	if (std::isnan(fraction) || fraction < 0)
		return 1.0;
	double mn = std::clamp(minPercent, 5, 100) / 100.0;
	double f = clampd(fraction, 0, 1);
	return 1.0 - (1.0 - mn) * std::pow(f, 1.5);
}

} // namespace axismath

double AxisChannel::filter(double v, const AxisSettings &s)
{
	if (v == 0) {
		last_ = 0;
		return 0; // neutro nunca é segurado pelo filtro
	}
	if (std::fabs(v - last_) < s.noiseThreshold)
		v = last_;
	else if (s.smoothing > 0)
		v = last_ + (v - last_) * (1 - clampd(s.smoothing, 0, 0.95));
	last_ = v;
	return v;
}

double AxisChannel::step(double target, double dt, const AxisSettings &s)
{
	if (target == 0 && !s.softStopOnRelease) {
		cur_ = 0;
		return 0;
	}
	// Inversão de sentido: desce até zero e só então sobe no sentido oposto (sem tranco).
	if (target != 0 && cur_ != 0 && sgn(target) != sgn(cur_)) {
		if (s.decelPerSecond <= 0) {
			cur_ = target;
			return cur_;
		}
		double down = s.decelPerSecond * dt;
		cur_ = std::fabs(cur_) <= down ? 0 : cur_ - sgn(cur_) * down;
		return cur_;
	}
	bool growing = cur_ == 0 || (sgn(target) == sgn(cur_) && std::fabs(target) > std::fabs(cur_));
	double rate = growing ? s.accelPerSecond : s.decelPerSecond;
	if (rate <= 0) {
		cur_ = target;
		return cur_;
	}
	double st = rate * dt;
	double diff = target - cur_;
	cur_ = std::fabs(diff) <= st ? target : cur_ + sgn(diff) * st;
	return cur_;
}

MotionOutput MotionProcessor::process(double x, double y, double z, double dt, const MotionSettings &m)
{
	x = clampd(x * m.pan.sensitivity, -1, 1);
	y = clampd(y * m.tilt.sensitivity, -1, 1);
	z = clampd(z * m.zoom.sensitivity, -1, 1);
	if (m.pan.invert)
		x = -x;
	if (m.tilt.invert)
		y = -y;
	if (m.zoom.invert)
		z = -z;

	x = axismath::deadzone(x, m.pan.deadzone);
	y = axismath::deadzone(y, m.tilt.deadzone);
	z = axismath::deadzone(z, m.zoom.deadzone);

	x = pan_.filter(x, m.pan);
	y = tilt_.filter(y, m.tilt);
	z = zoom_.filter(z, m.zoom);

	auto xy = axismath::applyDirectionRules(x, y, m);
	x = xy.first;
	y = xy.second;

	MotionOutput o;
	o.pan = pan_.step(axismath::targetSpeed(x, m.pan), dt, m.pan);
	o.tilt = tilt_.step(axismath::targetSpeed(y, m.tilt), dt, m.tilt);
	o.zoom = zoom_.step(axismath::targetSpeed(z, m.zoom), dt, m.zoom);
	return o;
}

} // namespace ptz
