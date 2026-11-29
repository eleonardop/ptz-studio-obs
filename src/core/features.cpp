// PTZ Studio OBS - teste de recursos da câmera (ver features.hpp)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "features.hpp"
#include "input.hpp"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <algorithm>
#include <cstdio>
#include <map>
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

	void setWaits(int cmdMs, int inqMs)
	{
		cmdMs_ = cmdMs;
		inqMs_ = inqMs;
	}
	void send(const Bytes &b) { c_.send(b); }

	// Envia um comando e junta as respostas dele (ACK, conclusão ou erro) por até ms (0 = a espera padrão).
	Ex command(const Bytes &b, int ms = 0)
	{
		ms = std::max(ms, cmdMs_);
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
		ms = std::max(ms, inqMs_);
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
	int cmdMs_ = 700, inqMs_ = 0;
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
		int ms = (int)std::lround((monoNow() - t0) * 1000);
		line("A câmera respondeu em " + std::to_string(ms) + " ms.");
		// câmera lenta: as esperas acompanham o tempo de resposta (antes, 900 ms dava "nenhum formato funcionou")
		p.setWaits(std::clamp(ms * 3, 700, 3000), std::clamp(ms * 3, 600, 3000));
		if (ms > 400)
			line("A câmera responde devagar: as esperas do teste foram aumentadas. Se algo der \"não funcionou\", "
			     "teste de novo com a rede livre.");
	}

	// ---------------------------------------------------------------- parar quando pedir (ou a câmera entrar no ar)
	bool trackSent = false;     // ligamos o rastreamento em algum momento
	TrackCmd trackSentCmd = TrackCmd::Nenhum;
	bool moved = false;         // mandamos algum movimento (Home, preset, posição)
	bool stopSent = false;
	bool aiBackOn = false;      // a câmera rastreava antes do teste e voltou a rastrear (não mexer na posição)
	std::map<int, bool> speedTouched; // formatos de velocidade que a câmera aceitou (a velocidade dela mudou)
	auto halt = [&]() {
		if (cancelled())
			return true;
		if (opt.mayMove && !opt.mayMove()) {
			if (!rep.stoppedOnAir) {
				rep.stoppedOnAir = true;
				line("Teste interrompido: a câmera entrou no ar.");
			}
			return true;
		}
		return false;
	};
	const std::function<bool()> abortAsk = [&] { return halt(); };
	auto stopNow = [&]() {
		if (stopSent)
			return;
		stopSent = true;
		for (int i = 0; i < 2; i++) {
			p.send(visca::panTiltStop(a));
			p.send(visca::zoom(a, 0));
			sleepMs(40);
		}
		if (trackSent)
			p.send(visca::tracking(a, trackSentCmd, false));
	};
	// comando que a câmera pode recusar por estar ocupada (erro 03): tenta de novo uma vez
	auto commandBusy = [&](const Bytes &b, int ms = 0) {
		auto ex = p.command(b, ms);
		if (ex.err == 0x03) {
			sleepMs(300);
			ex = p.command(b, ms);
			if (ex.err == 0x03)
				rep.busy = true;
		}
		return ex;
	};

	// Câmera que responde "aceito" para qualquer coisa: a resposta não prova nada.
	{
		auto ex = p.command(visca::bogusCommand(a));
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
	if (opt.testTracking && !halt()) {
		bool s0 = false;
		bool hasStatus = p.trackState(s0);
		struct Cand {
			TrackCmd cmd;
			const char *name;
		} cands[] = {{TrackCmd::Visca54, "81 0A 11 54 (câmeras 4K)"}, {TrackCmd::ViscaA3, "81 0A 11 A3 (modelos antigos)"}};
		for (auto &c : cands) {
			if (halt())
				break;
			say(std::string("Testando o rastreamento: formato ") + c.name + "...");
			auto ex = commandBusy(visca::tracking(a, c.cmd, true));
			if (ex.err == 0x02 || ex.err == 0x03)
				continue; // "não conheço este comando" (ou ocupada duas vezes: avisado no fim)
			trackSent = true;
			trackSentCmd = c.cmd;
			bool ok = false, leftOn = false;
			std::string proof;
			if (hasStatus) {
				sleepMs(500);
				bool on = false;
				if (p.trackState(on) && on) {
					p.command(visca::tracking(a, c.cmd, false));
					sleepMs(400);
					bool off = true;
					if (p.trackState(off) && !off) {
						ok = true;
						proof = "confirmado pela própria câmera (ligou e desligou)";
					} else {
						// ligou e não desligou: tenta de novo antes de concluir
						p.command(visca::tracking(a, c.cmd, false));
						sleepMs(600);
						if (!(p.trackState(off) && !off))
							leftOn = true;
					}
				}
			} else if (opt.ask) {
				sleepMs(800);
				ok = !halt() && opt.ask("O rastreamento ligou? (aparece o aviso de rastreamento na imagem ou a câmera "
							 "começa a seguir alguém à frente dela)",
							 abortAsk);
				proof = "confirmado por você";
			}
			p.command(visca::tracking(a, c.cmd, false));
			if (ok && !hasStatus && opt.ask && !halt()) {
				sleepMs(600);
				if (!opt.ask("E agora, o rastreamento DESLIGOU? (a câmera parou de seguir e o aviso sumiu)", abortAsk)) {
					ok = false;
					leftOn = !halt(); // pergunta interrompida não é resposta "não desligou"
				}
			}
			if (leftOn) {
				rep.trackLeftOn = true;
				line(std::string("ATENÇÃO: a câmera ligou o rastreamento pelo comando ") + c.name +
				     " e NÃO desligou. Desligue pelo controle remoto da câmera (F4) antes de usar o painel.");
				break;
			}
			if (ok) {
				rep.track = c.cmd;
				rep.trackStatus = hasStatus && c.cmd == TrackCmd::Visca54;
				rep.trackProof = proof;
				line(std::string("Rastreamento por IA: comando ") + c.name + ", " + proof + ".");
				break;
			}
		}
		if (rep.track == TrackCmd::Nenhum && !rep.trackLeftOn && !halt()) {
			// reserva: página web da câmera. Prova: o texto muda ao ligar e VOLTA ao de antes ao desligar
			// (uma página que muda sozinha, com hora ou contador, não volta e não serve de prova).
			say("Testando o rastreamento pela página web da câmera...");
			std::string b0, b1, b2;
			int code = http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b0);
			// parado (ou no ar) durante a 1ª leitura: o "ligar" não sai (antes saía e a IA ficava ligada ~1 s)
			if (code == 200 && !halt()) {
				int c1 = http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?post_aimode&Single_Track", 1500);
				for (int i = 0; i < 6 && !halt(); i++)
					sleepMs(100);
				if (!halt())
					http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b1);
				// o "desligar" sai sempre (também se parou: é a direção segura)
				http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?post_aimode&Off", 1500);
				for (int i = 0; i < 6 && !halt(); i++)
					sleepMs(100);
				if (!halt())
					http::get(cam.ip, cam.httpPort, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b2);
				bool ok = false, autoProof = false;
				std::string proof;
				if (halt()) {
					// interrompido: sem conclusão
				} else if (c1 == 200 && !b1.empty() && b1 != b0 && b2 == b0) {
					ok = true;
					autoProof = true;
					proof = "confirmado pela página da câmera (o estado mudou e voltou)";
				} else if (c1 == 200 && opt.ask && !halt()) {
					ok = opt.ask("O rastreamento ligou e desligou? (o aviso de rastreamento apareceu na imagem e sumiu)",
						     abortAsk);
					proof = "confirmado por você";
				}
				if (ok) {
					rep.track = TrackCmd::Http;
					// prova automática = o texto da página muda com o estado: o painel pode conferir os comandos
					rep.trackStatus = autoProof;
					rep.trackProof = proof;
					line("Rastreamento por IA: pela página web da câmera, " + proof + ".");
				}
			}
		}
		if (rep.track == TrackCmd::Nenhum && !rep.trackLeftOn && !halt())
			line("Rastreamento por IA: nenhum formato funcionou nesta câmera. O botão IA não vai aparecer.");
		// devolve como estava
		if (hasStatus && s0 && rep.track != TrackCmd::Nenhum && rep.track != TrackCmd::Http && !halt()) {
			p.command(visca::tracking(a, rep.track, true));
			trackSent = false; // ligado de propósito (estava ligado antes)
			aiBackOn = true;
		} else if (rep.track != TrackCmd::Nenhum && (!hasStatus || rep.track == TrackCmd::Http) && !rep.trackStatus) {
			// sem como saber o estado de antes (sem leitura VISCA, ou só pela página confirmada por você)
			line("Esta câmera não informa o estado do rastreamento: se ele estava ligado antes do teste, ligue de "
			     "novo pelo botão IA.");
		}
		if (!rep.trackLeftOn && !(hasStatus && s0))
			trackSent = false; // já desligado pelo teste
	}

	// ---------------------------------------------------------------- velocidade do preset
	if (opt.presetSlot >= 0 && !halt()) {
		rep.presetTested = true;
		int slot = opt.presetSlot;
		auto waitStill = [&](int maxMs) {
			int lp = 0, lt = 0;
			if (!p.position(lp, lt))
				return;
			double lastChange = monoNow(), start = lastChange;
			while ((monoNow() - start) * 1000 < maxMs && !halt()) {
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
		// mede a viagem Home -> preset; devolve segundos (-1 = não andou; -2 = interrompido)
		auto travel = [&](const Bytes &speedCmd) -> double {
			if (halt())
				return -2;
			moved = true;
			p.command(visca::home(a), 400);
			waitStill(15000);
			if (halt())
				return -2;
			int p0 = 0, t0 = 0;
			p.position(p0, t0);
			if (!speedCmd.empty())
				p.command(speedCmd, 400);
			if (halt())
				return -2;
			double ts = monoNow();
			p.command(visca::presetRecall(a, slot), 300);
			int lp = p0, lt = t0;
			bool started = false, timedOut = false;
			double lastChange = ts;
			while (true) {
				if (halt())
					return -2;
				double el = (monoNow() - ts) * 1000;
				if (el > opt.maxTravelMs) {
					timedOut = true;
					break;
				}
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
			if (timedOut)
				return opt.maxTravelMs / 1000.0; // ainda andando: pelo menos isto
			return started ? lastChange - ts : -1.0;
		};
		struct Cand {
			PresetSpeedCmd cmd;
			const char *name;
		} cands[] = {{PresetSpeedCmd::Visca0601, "81 01 06 01"}, {PresetSpeedCmd::Sony7E, "81 01 7E 01 0B (Sony)"}};
		bool nearHome = false;
		if (rep.positionInquiry) {
			for (auto &c : cands) {
				if (halt())
					break;
				// formato que a câmera recusa nem precisa de medição
				auto ex = commandBusy(visca::presetSpeed(a, c.cmd, slot, 0x18), 600);
				if (ex.err == 0x02 || ex.err == 0x03)
					continue;
				speedTouched[(int)c.cmd] = true; // a velocidade dela pode ter mudado: devolvida no fim
				say(std::string("Medindo a ida ao preset ") + std::to_string(slot) + " no mais rápido (" + c.name + ")...");
				double fast = travel(visca::presetSpeed(a, c.cmd, slot, 0x18));
				if (fast == -2)
					break;
				if (fast < 0 || dist < 40) {
					nearHome = true;
					line("Velocidade do preset: a câmera não saiu do lugar indo do Home ao preset " +
					     std::to_string(slot) + ". Escolha um preset longe do Home e teste de novo.");
					break;
				}
				say(std::string("Medindo a ida ao preset ") + std::to_string(slot) + " devagar (" + c.name + ")...");
				double slow = travel(visca::presetSpeed(a, c.cmd, slot, 0x03));
				if (slow == -2)
					break;
				if (slow > fast * 1.8 + 0.3) {
					rep.presetSpeed = c.cmd;
					rep.presetProof = "medido: " + fmtSec(fast) + " no mais rápido e " +
							  (slow >= opt.maxTravelMs / 1000.0 ? "mais de " : "") + fmtSec(slow) +
							  " devagar";
					line(std::string("Velocidade do preset: comando ") + c.name + ", " + rep.presetProof + ".");
					break;
				}
			}
		} else if (opt.ask) {
			for (auto &c : cands) {
				if (halt())
					break;
				auto ex = commandBusy(visca::presetSpeed(a, c.cmd, slot, 0x18), 600);
				if (ex.err == 0x02 || ex.err == 0x03)
					continue;
				speedTouched[(int)c.cmd] = true;
				say("Olhe a câmera: ela vai ao preset " + std::to_string(slot) + " rápido e depois devagar...");
				bool stopped = false;
				const Bytes steps[] = {visca::home(a), visca::presetRecall(a, slot), visca::home(a)};
				for (auto &st : steps) {
					if (halt()) {
						stopped = true;
						break;
					}
					moved = true;
					p.command(st, 400);
					for (int i = 0; i < 50 && !halt(); i++)
						sleepMs(100);
				}
				if (stopped || halt())
					break;
				p.command(visca::presetSpeed(a, c.cmd, slot, 0x03), 600);
				p.command(visca::presetRecall(a, slot), 300);
				bool ok = opt.ask("A segunda ida ao preset " + std::to_string(slot) + " foi bem mais lenta que a primeira?",
						  abortAsk);
				if (ok) {
					rep.presetSpeed = c.cmd;
					rep.presetProof = "confirmado por você";
					line(std::string("Velocidade do preset: comando ") + c.name + ", confirmado por você.");
					break;
				}
			}
		}
		if (rep.presetSpeed == PresetSpeedCmd::Nenhum && !halt() && !nearHome)
			line("Velocidade do preset: nenhum formato mudou a velocidade. Ela continua sendo a do menu da câmera.");
	}

	// ---------------------------------------------------------------- fim: parar (se interrompido) e devolver
	bool stopped = halt();
	if (stopped)
		stopNow();
	// velocidade de preset: todo formato que a câmera aceitou fica com a velocidade da barra Preset (antes podia
	// ficar no máximo ou no mínimo do teste, e o plug-in nunca mais corrigia)
	for (auto &kv : speedTouched) {
		p.command(visca::presetSpeed(a, (PresetSpeedCmd)kv.first, opt.presetSlot, opt.presetGradeAfter), 600);
	}
	if (!speedTouched.empty())
		line("Alterado na câmera: velocidade de ida ao preset" +
		     std::string(rep.presetSpeed == PresetSpeedCmd::Sony7E ? " (preset " + std::to_string(opt.presetSlot) + ")" : "") +
		     " = " + std::to_string(opt.presetGradeAfter) + " de 24 (a da barra Preset).");
	// posição: volta para onde estava (também quando só o rastreamento mexeu nela), e confere
	if (!stopped && rep.positionInquiry && !aiBackOn && !rep.trackLeftOn && (moved || trackSent || opt.testTracking)) {
		int nowPan = 0, nowTilt = 0;
		bool away = p.position(nowPan, nowTilt) && (std::abs(nowPan - startPan) + std::abs(nowTilt - startTilt) > 2);
		if (moved || away) {
			say("Devolvendo a câmera para onde estava...");
			p.command(visca::panTiltAbsolute(a, startPan, startTilt), 400);
			if (startZoom >= 0)
				p.command(visca::zoomDirect(a, startZoom), 400);
			// confere (até 8 s)
			int x = 0, y = 0, last = -1;
			double t0 = monoNow(), still = t0;
			while (monoNow() - t0 < 8.0 && !halt()) {
				sleepMs(150);
				if (!p.position(x, y))
					continue;
				int d = std::abs(x - startPan) + std::abs(y - startTilt);
				if (d <= 2)
					break;
				if (d != last) {
					last = d;
					still = monoNow();
				} else if (monoNow() - still > 1.0)
					break; // parou longe
			}
			if (halt()) {
				stopNow();
			} else if (p.position(x, y)) {
				int d = std::abs(x - startPan) + std::abs(y - startTilt);
				line(d <= 2 ? "A câmera voltou para onde estava."
					    : "A câmera NÃO voltou exatamente para onde estava (diferença de " + std::to_string(d) +
						      " unidades). Confira o enquadramento.");
			}
		}
	} else if (!stopped && !rep.positionInquiry && (moved || trackSent)) {
		line("Esta câmera não informa a posição: confira o enquadramento depois do teste.");
	}
	if (rep.stoppedOnAir || cancelled()) {
		rep.cancelled = true;
		if (!rep.stoppedOnAir)
			line("Teste interrompido: a câmera foi parada onde estava.");
	}
	if (rep.busy)
		line("A câmera respondeu \"ocupada\" (erro 03) a algum comando: o resultado pode estar incompleto. Teste de novo.");
	return rep;
}

} // namespace ptz
