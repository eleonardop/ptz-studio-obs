// PTZ Studio OBS - comandos e respostas VISCA (Sony), portados do PTZ Studio.
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace ptz {

// Recursos descobertos pelo "Testar recursos da câmera" (ou escolhidos à mão).
enum class TrackCmd { Nenhum = 0, Visca54 = 1, ViscaA3 = 2, Http = 3 };
enum class PresetSpeedCmd { Nenhum = 0, Visca0601 = 1, Sony7E = 2 };

using Bytes = std::vector<uint8_t>;

enum class Transport { UdpPuro = 0, ViscaOverIp = 1 };

enum class PayloadType : uint16_t { Command = 0x0100, Inquiry = 0x0110, Reply = 0x0111, Control = 0x0200 };

namespace framing {
Bytes wrap(const Bytes &payload, uint32_t seq, PayloadType type);
Bytes resetSequence();
std::optional<uint32_t> readSequence(const Bytes &data);
} // namespace framing

namespace visca {
constexpr int kMaxPanSpeed = 0x18;
constexpr int kMaxTiltSpeed = 0x14;
constexpr int kMaxZoomSpeed = 8; // 1..8 -> códigos 0..7
constexpr int kDefaultZoomTeleMax = 0x4000;

uint8_t header(int address);
// pan: negativo = esquerda, positivo = direita. tilt: positivo = cima. 0 = parar o eixo.
Bytes panTiltDrive(int address, int pan, int tilt, int maxPan = kMaxPanSpeed, int maxTilt = kMaxTiltSpeed);
Bytes panTiltStop(int address);
// speed: positivo = aproximar, negativo = afastar, 0 = parar (1..8)
Bytes zoom(int address, int speed, int max = kMaxZoomSpeed);
// dir: positivo = distante, negativo = próximo, 0 = parar
Bytes focus(int address, int dir);
Bytes autoFocus(int address, bool on);
Bytes focusOnePush(int address);
Bytes focusModeInquiry(int address);
Bytes presetSet(int address, int slot);
Bytes presetRecall(int address, int slot);
Bytes home(int address);

// Rastreamento por IA (câmeras SMTAV e parecidas). Dois formatos publicados pelo fabricante:
//   "4K":     8x 0A 11 54 02 FF liga / 03 desliga; estado: 8x 09 7E 11 54 FF -> y0 50 0p FF (2 ligado, 3 desligado)
//   "antigo": 8x 0A 11 A3 01 FF liga (pessoa) / 00 desliga
Bytes tracking(int address, TrackCmd cmd, bool on);
Bytes trackingInquiry(int address);
bool tryReadTracking(const Bytes &reply, bool &on);
// Velocidade de ida ao preset (grau 1..24):
//   8x 01 06 01 pp FF (PTZOptics e parecidas) | 8x 01 7E 01 0B pp qq FF (Sony: por preset, pp = nº, qq = grau)
Bytes presetSpeed(int address, PresetSpeedCmd cmd, int slot, int grade);
// Posição de pan/tilt: 8x 09 06 12 FF -> y0 50 0p 0p 0p 0p 0t 0t 0t 0t FF
Bytes panTiltPositionInquiry(int address);
bool tryReadPanTiltPosition(const Bytes &reply, int &pan, int &tilt);
// Ir para uma posição absoluta (para devolver a câmera onde estava depois do teste)
Bytes panTiltAbsolute(int address, int pan, int tilt, int speedPan = 0x18, int speedTilt = 0x14);
// Comando qualquer, sem sentido (para saber se a câmera responde "aceito" para tudo)
Bytes bogusCommand(int address);
Bytes versionInquiry(int address);
Bytes zoomPositionInquiry(int address);
Bytes zoomDirect(int address, int position); // 8x 01 04 47 0p 0q 0r 0s FF
bool tryReadZoomPosition(const Bytes &reply, int &position);

// Imagem: brilho = "ajuste de vídeo" (04 A1), exposição = compensação (04 3E/0E)
Bytes brightnessDirect(int address, int value);
Bytes brightnessInquiry(int address);
Bytes expCompPower(int address, bool on);
Bytes expCompStep(int address, int dir);

bool isValueReply(const Bytes &r);
bool tryReadValue(const Bytes &r, int &value);
bool tryReadOnOff(const Bytes &r, bool &on);
} // namespace visca

enum class ResponseKind { Desconhecida, Ack, Conclusao, Erro, Inquerito };

struct Response {
	ResponseKind kind = ResponseKind::Desconhecida;
	Bytes payload;
	std::optional<uint32_t> seq;
	static Response parse(const Bytes &data, Transport mode);
	uint8_t errorCode() const { return payload.size() >= 4 ? payload[2] : 0; }
};

} // namespace ptz
