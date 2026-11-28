// PTZ Studio OBS - comandos e respostas VISCA
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "visca.hpp"

#include <algorithm>
#include <cstdlib>

namespace ptz {

static int clampi(int v, int lo, int hi)
{
	return std::max(lo, std::min(hi, v));
}

namespace framing {
Bytes wrap(const Bytes &payload, uint32_t seq, PayloadType type)
{
	Bytes d(8 + payload.size());
	auto t = static_cast<uint16_t>(type);
	d[0] = uint8_t(t >> 8);
	d[1] = uint8_t(t & 0xFF);
	d[2] = uint8_t((payload.size() >> 8) & 0xFF);
	d[3] = uint8_t(payload.size() & 0xFF);
	d[4] = uint8_t(seq >> 24);
	d[5] = uint8_t(seq >> 16);
	d[6] = uint8_t(seq >> 8);
	d[7] = uint8_t(seq);
	std::copy(payload.begin(), payload.end(), d.begin() + 8);
	return d;
}

Bytes resetSequence()
{
	return wrap(Bytes{0x01}, 0, PayloadType::Control);
}

std::optional<uint32_t> readSequence(const Bytes &d)
{
	if (d.size() < 8)
		return std::nullopt;
	return (uint32_t(d[4]) << 24) | (uint32_t(d[5]) << 16) | (uint32_t(d[6]) << 8) | uint32_t(d[7]);
}
} // namespace framing

namespace visca {
uint8_t header(int address)
{
	return uint8_t(0x80 | clampi(address, 1, 7));
}

Bytes panTiltDrive(int address, int pan, int tilt, int maxPan, int maxTilt)
{
	int ps = clampi(std::abs(pan), 0, std::min(maxPan, kMaxPanSpeed));
	int ts = clampi(std::abs(tilt), 0, std::min(maxTilt, kMaxTiltSpeed));
	uint8_t pd = pan < 0 ? 0x01 : pan > 0 ? 0x02 : 0x03;
	uint8_t td = tilt > 0 ? 0x01 : tilt < 0 ? 0x02 : 0x03;
	return {header(address), 0x01, 0x06, 0x01, uint8_t(std::max(1, ps)), uint8_t(std::max(1, ts)), pd, td, 0xFF};
}

Bytes panTiltStop(int address)
{
	return panTiltDrive(address, 0, 0);
}

Bytes zoom(int address, int speed, int max)
{
	int s = clampi(std::abs(speed), 0, std::min(max, kMaxZoomSpeed));
	uint8_t code;
	if (speed == 0)
		code = 0x00;
	else if (speed > 0)
		code = uint8_t(0x20 | clampi(s - 1, 0, 7));
	else
		code = uint8_t(0x30 | clampi(s - 1, 0, 7));
	return {header(address), 0x01, 0x04, 0x07, code, 0xFF};
}

Bytes focus(int address, int dir)
{
	uint8_t code = dir > 0 ? 0x02 : dir < 0 ? 0x03 : 0x00;
	return {header(address), 0x01, 0x04, 0x08, code, 0xFF};
}

Bytes autoFocus(int address, bool on)
{
	return {header(address), 0x01, 0x04, 0x38, uint8_t(on ? 0x02 : 0x03), 0xFF};
}

Bytes focusOnePush(int address)
{
	return {header(address), 0x01, 0x04, 0x18, 0x01, 0xFF};
}

Bytes focusModeInquiry(int address)
{
	return {header(address), 0x09, 0x04, 0x38, 0xFF};
}

Bytes presetSet(int address, int slot)
{
	return {header(address), 0x01, 0x04, 0x3F, 0x01, uint8_t(clampi(slot, 0, 254)), 0xFF};
}

Bytes presetRecall(int address, int slot)
{
	return {header(address), 0x01, 0x04, 0x3F, 0x02, uint8_t(clampi(slot, 0, 254)), 0xFF};
}

Bytes home(int address)
{
	return {header(address), 0x01, 0x06, 0x04, 0xFF};
}

Bytes tracking(int address, TrackCmd cmd, bool on)
{
	if (cmd == TrackCmd::ViscaA3)
		return {header(address), 0x0A, 0x11, 0xA3, uint8_t(on ? 0x01 : 0x00), 0xFF};
	return {header(address), 0x0A, 0x11, 0x54, uint8_t(on ? 0x02 : 0x03), 0xFF};
}

Bytes trackingInquiry(int address)
{
	return {header(address), 0x09, 0x7E, 0x11, 0x54, 0xFF};
}

bool tryReadTracking(const Bytes &r, bool &on)
{
	if (r.size() != 4 || (r[0] & 0xF0) != 0x90 || r[1] != 0x50 || r[3] != 0xFF || (r[2] != 0x02 && r[2] != 0x03))
		return false;
	on = r[2] == 0x02;
	return true;
}

Bytes presetSpeed(int address, PresetSpeedCmd cmd, int slot, int grade)
{
	uint8_t g = uint8_t(clampi(grade, 1, 0x18));
	if (cmd == PresetSpeedCmd::Sony7E)
		return {header(address), 0x01, 0x7E, 0x01, 0x0B, uint8_t(clampi(slot, 0, 254)), g, 0xFF};
	return {header(address), 0x01, 0x06, 0x01, g, 0xFF};
}

Bytes panTiltPositionInquiry(int address)
{
	return {header(address), 0x09, 0x06, 0x12, 0xFF};
}

bool tryReadPanTiltPosition(const Bytes &r, int &pan, int &tilt)
{
	if (r.size() != 11 || (r[0] & 0xF0) != 0x90 || r[1] != 0x50 || r[10] != 0xFF)
		return false;
	for (int i = 2; i < 10; i++)
		if (r[i] > 0x0F)
			return false;
	auto word = [&](int i) { return (int16_t)((r[i] << 12) | (r[i + 1] << 8) | (r[i + 2] << 4) | r[i + 3]); };
	pan = word(2);
	tilt = word(6);
	return true;
}

Bytes panTiltAbsolute(int address, int pan, int tilt, int speedPan, int speedTilt)
{
	uint16_t p = (uint16_t)(int16_t)pan, t = (uint16_t)(int16_t)tilt;
	return {header(address), 0x01, 0x06, 0x02, uint8_t(clampi(speedPan, 1, 0x18)), uint8_t(clampi(speedTilt, 1, 0x14)),
		uint8_t((p >> 12) & 0xF), uint8_t((p >> 8) & 0xF), uint8_t((p >> 4) & 0xF), uint8_t(p & 0xF),
		uint8_t((t >> 12) & 0xF), uint8_t((t >> 8) & 0xF), uint8_t((t >> 4) & 0xF), uint8_t(t & 0xF), 0xFF};
}

Bytes zoomDirect(int address, int position)
{
	uint16_t z = (uint16_t)clampi(position, 0, 0xFFFF);
	return {header(address), 0x01, 0x04, 0x47, uint8_t((z >> 12) & 0xF), uint8_t((z >> 8) & 0xF),
		uint8_t((z >> 4) & 0xF), uint8_t(z & 0xF), 0xFF};
}

Bytes bogusCommand(int address)
{
	return {header(address), 0x01, 0x7F, 0x6E, 0x5D, 0xFF};
}

Bytes versionInquiry(int address)
{
	return {header(address), 0x09, 0x00, 0x02, 0xFF};
}

Bytes zoomPositionInquiry(int address)
{
	return {header(address), 0x09, 0x04, 0x47, 0xFF};
}

bool isValueReply(const Bytes &r)
{
	return r.size() == 7 && r[1] == 0x50 && r.back() == 0xFF;
}

bool tryReadZoomPosition(const Bytes &r, int &position)
{
	position = 0;
	if (!isValueReply(r))
		return false;
	for (int i = 2; i <= 5; i++)
		if (r[i] > 0x0F)
			return false;
	position = (r[2] << 12) | (r[3] << 8) | (r[4] << 4) | r[5];
	return true;
}

Bytes brightnessDirect(int address, int value)
{
	int v = clampi(value, 0, 255);
	return {header(address), 0x01, 0x04, 0xA1, 0x00, 0x00, uint8_t((v >> 4) & 0x0F), uint8_t(v & 0x0F), 0xFF};
}

Bytes brightnessInquiry(int address)
{
	return {header(address), 0x09, 0x04, 0xA1, 0xFF};
}

Bytes expCompPower(int address, bool on)
{
	return {header(address), 0x01, 0x04, 0x3E, uint8_t(on ? 0x02 : 0x03), 0xFF};
}

Bytes expCompStep(int address, int dir)
{
	return {header(address), 0x01, 0x04, 0x0E, uint8_t(dir > 0 ? 0x02 : dir < 0 ? 0x03 : 0x00), 0xFF};
}

bool tryReadValue(const Bytes &r, int &value)
{
	value = 0;
	if (r.size() < 7 || r[1] != 0x50 || r.back() != 0xFF)
		return false;
	value = ((r[4] & 0x0F) << 4) | (r[5] & 0x0F);
	return true;
}

bool tryReadOnOff(const Bytes &r, bool &on)
{
	on = false;
	if (r.size() < 4 || r[1] != 0x50 || r.back() != 0xFF)
		return false;
	if (r[2] == 0x02) {
		on = true;
		return true;
	}
	return r[2] == 0x03;
}
} // namespace visca

Response Response::parse(const Bytes &data, Transport mode)
{
	Response r;
	if (mode == Transport::ViscaOverIp && data.size() >= 8) {
		r.payload.assign(data.begin() + 8, data.end());
		r.seq = framing::readSequence(data);
	} else {
		r.payload = data;
	}
	const auto &p = r.payload;
	if (p.size() >= 3 && p[0] >= 0x90 && p.back() == 0xFF) {
		switch (p[1] >> 4) {
		case 4:
			r.kind = ResponseKind::Ack;
			break;
		case 5:
			r.kind = p.size() > 3 ? ResponseKind::Inquerito : ResponseKind::Conclusao;
			break;
		case 6:
			r.kind = ResponseKind::Erro;
			break;
		default:
			break;
		}
	}
	return r;
}

} // namespace ptz
