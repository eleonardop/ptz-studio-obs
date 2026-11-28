// PTZ Studio OBS - teste de recursos da câmera (ver features.hpp)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "features.hpp"
#include "input.hpp"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

namespace ptz {

namespace {

std::string fmtSec(double s)
{
	char b[32];
	std::snprintf(b, sizeof b, "%.1f s", s);
	std::string r = b;
	for (auto &ch : r)
		if (ch == '.')
			ch = ','; // vírgula decimal
	return r;
}

// Conexão própria para o teste (não mexe na conexão do painel) e coleta das respostas.
class Probe {
public:
	explicit Probe(const Camera &cam) : addr_(cam.viscaAddress)
	{
		Camera k = cam;
		k.healthCheck = false;
		c_.setHandlers(
			[this](const Response &r) {
				std::lock_guard<std::mutex> g(m_);
				rx_.push_back(r);
				cv_.notify_all();
			},
			nullptr);
		c_.connect(k);
	}
	~Probe() { c_.disconnect(); }

	struct Ex {
		int acks = 0, done = 0, err = -1;
		bool answered() const { return acks || done || err >= 0; }
	};

	// Envia um comando e junta as respostas dele (ACK, conclusão ou erro) por até ms.
	Ex command(const Bytes &b, int ms = 700)
	{
		{
			std::lock_guard<std::mutex> g(m_);
			rx_.clear();
		}
		long long seq = c_.sendCommand(b);
		Ex ex;
		auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		std::unique_lock<std::mutex> lk(m_);
		while (true) {
			bool more = cv_.wait_until(lk, end, [&] { return !rx_.empty(); });
			for (auto &r : rx_) {
				if (seq >= 0 && r.seq && *r.seq != (uint32_t)seq)
					continue;
				if (r.kind == ResponseKind::Ack)
					ex.acks++;
				else if (r.kind == ResponseKind::Conclusao)
					ex.done++;
				else if (r.kind == ResponseKind::Erro)
					ex.err = r.errorCode();
			}
			rx_.clear();
			if (!more || ex.done || ex.err >= 0)
				break;
		}
		return ex;
	}

	bool inquire(const Bytes &q, int ms, Bytes &out, std::function<bool(const Bytes &)> accept)
	{
		Response r;
		if (!c_.inquire(q, ms, r, std::move(accept)) || r.kind != ResponseKind::Inquerito)
			return false;
		out = r.payload;
		return true;
	}

	bool position(int &pan, int &tilt)
	{
		Bytes o;
		auto acc = [](const Bytes &b) {
			int x, y;
			return visca::tryReadPanTiltPosition(b, x, y);
		};
		return inquire(visca::panTiltPositionInquiry(addr_), 600, o, acc) && visca::tryReadPanTiltPosition(o, pan, tilt);
	}

	bool zoomPosition(int &z)
	{
		Bytes o;
		return inquire(visca::zoomPositionInquiry(addr_), 600, o, visca::isValueReply) &&
		       visca::tryReadZoomPosition(o, z);
	}

	bool trackState(bool &on)
	{
		Bytes o;
		auto acc = [](const Bytes &b) {
			bool x;
			return visca::tryReadTracking(b, x);
		};
		return inquire(visca::trackingInquiry(addr_), 600, o, acc) && visca::tryReadTracking(o, on);
	}

	int addr() const { return addr_; }

private:
	int addr_;
	ViscaClient c_;
	std::mutex m_;
	std::condition_variable cv_;
	std::vector<Response> rx_;
};

void sleepMs(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

} // namespace

FeatureReport probeFeatures(const Camera &cam, const FeatureProbeOptions &opt)
{
	FeatureReport rep;
	auto say = [&](const std::string &s) {
		if (opt.progress)
			opt.progress(s);
	};
	auto cancelled = [&] { return opt.cancel && opt.cancel->load(); };
	auto line = [&](const std::string &s) { rep.lines.push_back(s); };

	say("Conectando à câmera...");
	Probe p(cam);
	int a = cam.viscaAddress;
	{
		Bytes o;
		double t0 = monoNow();
		if (!p.inquire(visca::versionInquiry(a), 1200, o, nullptr)) {
			sleepMs(300);
			if (!p.inquire(visca::versionInquiry(a), 1500, o, nullptr)) {
				line("A câmera não respondeu. Confira o IP, a porta e o protocolo (Descobrir porta e protocolo).");
				return rep;
			}
		}
		rep.reachable = true;
		line("A câmera respondeu em " + std::to_string((int)std::lround((monoNow() - t0) * 1000)) + " ms.");
	}

	// Câmera que responde "aceito" para qualquer coisa: a resposta não prova nada.
	{
		auto ex = p.command(visca::bogusCommand(a), 600);
		rep.acksEverything = (ex.acks || ex.done) && ex.err < 0;
		if (rep.acksEverything)
			line("Atenção: esta câmera responde \"aceito\" até para um comando sem sentido. As confirmações abaixo "
			     "vieram de outra prova (estado lido, movimento medido ou sua resposta).");
	}
	int startPan = 0, startTilt = 0, startZoom = -1;
	rep.positionInquiry = p.position(startPan, startTilt);
	if (!p.zoomPosition(startZoom))
		startZoom = -1;

	// ---------------------------------------------------------------- rastreamento por IA
	if (opt.testTracking && !cancelled()) {
		bool s0 = false;
		bool hasStatus = p.trackState(s0);
		struct Cand {
			TrackCmd cmd;
			const char *name;
		} cands[] = {{TrackCmd::Visca54, "81 0A 11 54 (câmeras 4K)"}, {TrackCmd::ViscaA3, "81 0A 11 A3 (modelos antigos)"}};
		for (auto &c : cands) {
			if (cancelled())
				break;
			say(std::string("Testando o rastreamento: formato ") + c.name + "...");
			auto ex = p.command(visca::tracking(a, c.cmd, true), 700);
			if (ex.err == 0x02 || ex.err == 0x03) {
				continue; // "não conheço este comando"
			}
			bool ok = false;
			std::string proof;
			if (hasStatus) {
				sleepMs(500);
				bool on = false;
				if (p.trackState(on) && on) {
					p.command(visca::tracking(a, c.cmd, false), 700);
					sleepMs(400);
					bool off = true;
					if (p.trackState(off) && !off) {
						ok = true;
						proof = "confirmado pela própria câmera (ligou e desligou)";
					}
				}
			} else if (opt.ask) {
				sleepMs(800);
				ok = opt.ask("O rastreamento ligou? (aparece o aviso de rastreamento na imagem ou a câmera começa a "
					     "seguir alguém à frente dela)");
				proof = "confirmado por você";
			}
			p.command(visca::tracking(a, c.cmd, false), 700);
			if (ok) {
				rep.track = c.cmd;
				rep.trackStatus = hasStatus && c.cmd == TrackCmd::Visca54;
				rep.trackProof = proof;
				line(std::string("Rastreamento por IA: comando ") + c.name + ", " + proof + ".");
				break;
			}
		}
		if (rep.track == TrackCmd::Nenhum && !cancelled()) {
			// reserva: página web da câmera
			say("Testando o rastreamento pela página web da câmera...");
			std::string b0, b1;
			int code = http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b0);
			if (code == 200) {
				int c1 = http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?post_aimode&Single_Track", 1500);
				sleepMs(600);
				http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b1);
				bool ok = false;
				std::string proof;
				if (c1 == 200 && !b1.empty() && b1 != b0) {
					ok = true;
					proof = "confirmado pela página da câmera (o estado mudou)";
				} else if (c1 == 200 && opt.ask) {
					ok = opt.ask("O rastreamento ligou? (aparece o aviso de rastreamento na imagem ou a câmera "
						     "começa a seguir alguém à frente dela)");
					proof = "confirmado por você";
				}
				http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?post_aimode&Off", 1500);
				if (ok) {
					rep.track = TrackCmd::Http;
					rep.trackProof = proof;
					line("Rastreamento por IA: pela página web da câmera, " + proof + ".");
				}
			}
		}
		if (rep.track == TrackCmd::Nenhum)
			line("Rastreamento por IA: nenhum formato funcionou nesta câmera. O botão IA não vai aparecer.");
		// devolve como estava
		if (hasStatus && s0 && rep.track != TrackCmd::Nenhum && rep.track != TrackCmd::Http)
			p.command(visca::tracking(a, rep.track, true), 700);
	}

	// ---------------------------------------------------------------- velocidade do preset
	if (opt.presetSlot >= 0 && !cancelled()) {
		rep.presetTested = true;
		int slot = opt.presetSlot;
		// mede a viagem Home -> preset; devolve segundos (-1 = não andou / não deu para medir)
		auto waitStill = [&](int maxMs) {
			int lp = 0, lt = 0;
			if (!p.position(lp, lt))
				return;
			double lastChange = monoNow(), start = lastChange;
			while ((monoNow() - start) * 1000 < maxMs && !cancelled()) {
				sleepMs(100);
				int x, y;
				if (!p.position(x, y))
					continue;
				if (x != lp || y != lt) {
					lp = x;
					lt = y;
					lastChange = monoNow();
				} else if ((monoNow() - lastChange) * 1000 >= opt.settleMs)
					return;
			}
		};
		int dist = 0;
		auto travel = [&](const Bytes &speedCmd) -> double {
			p.command(visca::home(a), 400);
			waitStill(15000);
			int p0 = 0, t0 = 0;
			p.position(p0, t0);
			if (!speedCmd.empty())
				p.command(speedCmd, 400);
			double ts = monoNow();
			p.command(visca::presetRecall(a, slot), 300);
			int lp = p0, lt = t0;
			bool started = false;
			double lastChange = ts;
			while (!cancelled()) {
				double el = (monoNow() - ts) * 1000;
				if (el > opt.maxTravelMs)
					return opt.maxTravelMs / 1000.0; // ainda andando: pelo menos isto
				sleepMs(80);
				int x, y;
				if (!p.position(x, y))
					continue;
				if (x != lp || y != lt) {
					lp = x;
					lt = y;
					lastChange = monoNow();
					started = true;
				} else if (started && (monoNow() - lastChange) * 1000 >= opt.settleMs)
					break;
				else if (!started && el > 3000)
					break; // não saiu do lugar
			}
			dist = std::abs(lp - p0) + std::abs(lt - t0);
			return started ? lastChange - ts : -1.0;
		};
		struct Cand {
			PresetSpeedCmd cmd;
			const char *name;
		} cands[] = {{PresetSpeedCmd::Visca0601, "81 01 06 01"}, {PresetSpeedCmd::Sony7E, "81 01 7E 01 0B (Sony)"}};
		if (rep.positionInquiry) {
			for (auto &c : cands) {
				if (cancelled())
					break;
				// formato que a câmera recusa nem precisa de medição
				auto ex = p.command(visca::presetSpeed(a, c.cmd, slot, 0x18), 600);
				if (ex.err == 0x02 || ex.err == 0x03)
					continue;
				say(std::string("Medindo a ida ao preset ") + std::to_string(slot) + " no mais rápido (" + c.name + ")...");
				double fast = travel(visca::presetSpeed(a, c.cmd, slot, 0x18));
				if (fast < 0 || dist < 40) {
					line("Velocidade do preset: a câmera não saiu do lugar indo do Home ao preset " +
					     std::to_string(slot) + ". Escolha um preset longe do Home e teste de novo.");
					break;
				}
				say(std::string("Medindo a ida ao preset ") + std::to_string(slot) + " devagar (" + c.name + ")...");
				double slow = travel(visca::presetSpeed(a, c.cmd, slot, 0x03));
				if (slow > fast * 1.8 + 0.3) {
					rep.presetSpeed = c.cmd;
					rep.presetProof = "medido: " + fmtSec(fast) + " no mais rápido e " +
							  (slow >= opt.maxTravelMs / 1000.0 ? "mais de " : "") + fmtSec(slow) +
							  " devagar";
					line(std::string("Velocidade do preset: comando ") + c.name + ", " + rep.presetProof + ".");
					p.command(visca::presetSpeed(a, c.cmd, slot, opt.presetGradeAfter), 600);
					break;
				}
			}
		} else if (opt.ask) {
			for (auto &c : cands) {
				if (cancelled())
					break;
				auto ex = p.command(visca::presetSpeed(a, c.cmd, slot, 0x18), 600);
				if (ex.err == 0x02 || ex.err == 0x03)
					continue;
				say("Olhe a câmera: ela vai ao preset " + std::to_string(slot) + " rápido e depois devagar...");
				p.command(visca::home(a), 400);
				sleepMs(5000);
				p.command(visca::presetRecall(a, slot), 300);
				sleepMs(5000);
				p.command(visca::home(a), 400);
				sleepMs(5000);
				p.command(visca::presetSpeed(a, c.cmd, slot, 0x03), 600);
				p.command(visca::presetRecall(a, slot), 300);
				bool ok = opt.ask("A segunda ida ao preset " + std::to_string(slot) + " foi bem mais lenta que a primeira?");
				if (ok) {
					rep.presetSpeed = c.cmd;
					rep.presetProof = "confirmado por você";
					line(std::string("Velocidade do preset: comando ") + c.name + ", confirmado por você.");
					p.command(visca::presetSpeed(a, c.cmd, slot, opt.presetGradeAfter), 600);
					break;
				}
			}
		}
		if (rep.presetSpeed == PresetSpeedCmd::Nenhum && !cancelled() &&
		    (rep.lines.empty() || rep.lines.back().find("longe do Home") == std::string::npos))
			line("Velocidade do preset: nenhum formato mudou a velocidade. Ela continua sendo a do menu da câmera.");
		// devolve a câmera para onde estava
		if (rep.positionInquiry) {
			p.command(visca::panTiltAbsolute(a, startPan, startTilt), 400);
			if (startZoom >= 0)
				p.command(visca::zoomDirect(a, startZoom), 400);
		}
	}
	if (cancelled()) {
		rep.cancelled = true;
		line("Teste interrompido.");
	}
	return rep;
}

} // namespace ptz
