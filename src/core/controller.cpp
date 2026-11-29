// PTZ Studio OBS - controlador
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "controller.hpp"
#include "input.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace ptz {

static double clampd(double v, double lo, double hi)
{
	return std::max(lo, std::min(hi, v));
}

static const double kStopSchedule[] = {0.030, 0.090, 0.250, 0.600, 1.200, 2.000, 3.500, 5.500};
static constexpr int kStopSteps = 8;
static constexpr double kUseThreshold = 0.02;

bool Controller::StopRepeat::due(double now)
{
	if (step >= kStopSteps)
		return false;
	if (!anchored) {
		at = now;
		anchored = true;
		return false;
	}
	if (now - at < kStopSchedule[step])
		return false;
	step++;
	return true;
}

Controller::Controller(Sender tx) : tx_(std::move(tx)) {}

void Controller::setMessenger(Messenger m)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	msg_ = std::move(m);
}

void Controller::setCamera(const Camera &cam)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	bool changed = cam.id != cam_.id || cam.ip != cam_.ip || cam.port != cam_.port ||
		       cam.viscaAddress != cam_.viscaAddress || cam.transport != cam_.transport;
	if (changed && (sentPan_ || sentTilt_ || sentZoom_ || sentFocus_))
		stopAllLocked("troca de câmera");
	cam_ = cam;
	addr_.store(cam.viscaAddress);
	if (changed) {
		motion_.reset();
		pend_.reset();
		saveWatch_.reset();
		travelUntil_ = -1e9;
		presetLatch_ = false;
		owner_.reset();
		requireNeutral_ = true; // a nova câmera só se move depois que as entradas voltarem ao centro
		zoomFraction_.store(-1);
		// os reforços da parada eram da câmera anterior (o motor os manda para ela): nada vai para a nova
		ptRep_.cancel();
		zoomRep_.cancel();
		focusRep_.cancel();
		holdForOff_ = false;
		offHoldAllowed_ = true;
		deferred_.clear();
		deferredPend_.reset();
		pendingReconnectStop_ = false;
	}
}

void Controller::setMotion(const MotionSettings &m)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	m_ = m;
}

void Controller::tx(const Bytes &b)
{
	if (tx_)
		tx_(b);
}

void Controller::say(const std::string &s)
{
	try {
		if (msg_)
			msg_(s);
	} catch (...) {
	}
}

void Controller::setAnalog(Source src, double x, double y, double z, double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (src == Source::Fisico) {
		px_ = x;
		py_ = y;
		pz_ = z;
		lastPhys_ = now;
	} else {
		ux_ = x;
		uy_ = y;
		uz_ = z;
		lastUi_ = now;
	}
}

void Controller::setDigital(int pan, int tilt, int zoom, int focus)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	digPan_ = pan;
	digTilt_ = tilt;
	digZoom_ = zoom;
	digFocus_ = focus;
}

void Controller::setTriggerZoom(double z)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	trigZoom_ = std::isnan(z) ? 0 : clampd(z, -1, 1);
}

void Controller::setUiFocus(int dir)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	uiFocus_ = dir > 0 ? 1 : dir < 0 ? -1 : 0;
}

void Controller::requestUiControl()
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	owner_ = Source::Tela;
	suppressPhysical_ = true;
}

bool Controller::isActive(double x, double y, double z) const
{
	return std::fabs(x) > std::max(kUseThreshold, m_.pan.deadzone) ||
	       std::fabs(y) > std::max(kUseThreshold, m_.tilt.deadzone) ||
	       std::fabs(z) > std::max(kUseThreshold, m_.zoom.deadzone);
}

// Nunca soma as duas entradas: quem saiu do centro primeiro comanda até voltar ao centro. Empate: o controle físico.
void Controller::pickInput(double &x, double &y, double &z)
{
	bool physical = isActive(px_, py_, pz_);
	bool ui = isActive(ux_, uy_, uz_);
	if (suppressPhysical_) {
		if (!physical)
			suppressPhysical_ = false;
		else
			physical = false;
	}
	if (owner_ == Source::Fisico && !physical)
		owner_.reset();
	if (owner_ == Source::Tela && !ui)
		owner_.reset();
	if (!owner_) {
		if (physical)
			owner_ = Source::Fisico;
		else if (ui)
			owner_ = Source::Tela;
	}
	x = y = z = 0;
	if (owner_ == Source::Tela) {
		x = ux_;
		y = uy_;
		z = uz_;
	} else if (owner_ == Source::Fisico) {
		x = px_;
		y = py_;
		z = pz_;
	}
}

int Controller::toInt(double speed, double level, int cameraMax)
{
	if (std::fabs(speed) < 0.5)
		return 0;
	int i = (int)std::max(1.0, std::round(std::fabs(speed) * level));
	int s = speed > 0 ? 1 : -1;
	return s * std::min(i, std::max(1, cameraMax));
}

void Controller::tick(double dt, double now)
{
	lastTick_.store(monoNow());
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (tripFlag_.exchange(0) == 1)
		consumeTrip();
	if (holdForOff_ && now >= holdUntil_) {
		holdForOff_ = false;
		flushDeferred();
		say("A página da câmera não confirmou que desligou o rastreamento: o comando voltou para você.");
	}
	servicePending(now);
	serviceSave(now);

	double ax, ay, az;
	pickInput(ax, ay, az);
	// A % do zoom é aplicada na velocidade de saída (como a de Pan/Tilt), nunca na entrada:
	// aplicada antes da zona morta, de 1% a 10% o zoom não andava.
	ax = clampd(ax + digPan_, -1, 1);
	ay = clampd(ay + digTilt_, -1, 1);
	az = clampd(az + digZoom_ + trigZoom_, -1, 1);
	int focus = std::max(-1, std::min(1, digFocus_ + uiFocus_));

	bool neutral = focus == 0 && !isActive(ax, ay, az);
	if (requireNeutral_ || presetLatch_) {
		if (neutral) {
			requireNeutral_ = false;
			presetLatch_ = false;
		} else {
			settle(now);
			return;
		}
	}

	// Vigia: a entrada que está comandando precisa ter sido confirmada nos últimos 600 ms.
	bool mv = sentPan_ || sentTilt_ || sentZoom_;
	double fresh = owner_ == Source::Tela	? lastUi_
		       : owner_ == Source::Fisico ? lastPhys_
						  : std::max(lastPhys_, lastUi_);
	if (mv && (now - fresh) * 1000.0 > kWatchdogMs) {
		safetyStopLocked(owner_ == Source::Tela ? "o painel parou de confirmar o botão (vigia)"
							: "sem atualização de entrada (vigia)");
		return;
	}

	// Gatilho de zoom solto: parar na hora, sem rampa.
	if (trigZoom_ != 0)
		trigZoomWasOn_ = true;
	else if (trigZoomWasOn_) {
		trigZoomWasOn_ = false;
		if (!isActive(0, 0, az))
			motion_.resetZoom();
	}

	MotionOutput o = motion_.process(ax, ay, az, dt, m_);
	double ptScale = clampd(m_.panTiltSpeedPercent, 1, 100) / 100.0;
	double zf = m_.reducePanTiltWithZoom ? axismath::zoomSpeedFactor(zoomFraction_.load(), m_.zoomReductionMinPercent)
					     : 1.0;
	zoomFactor_.store(zf);
	double live = clampd(liveFactor_.load(), 0.05, 1.0);
	ptScale *= zf * live;
	int pan = toInt(o.pan, ptScale, cam_.maxPanSpeed);
	int tilt = toInt(o.tilt, ptScale, cam_.maxTiltSpeed);
	double zpct = clampd(m_.zoomSpeedPercent, 1, 100) / 100.0;
	int zoom = toInt(o.zoom, zpct * live, cam_.maxZoomSpeed);

	applyPanTilt(pan, tilt, now);
	applyZoom(zoom, now);
	applyFocus(focus, now);
}

void Controller::applyPanTilt(int pan, int tilt, double now)
{
	int a = cam_.viscaAddress;
	if (pan == 0 && tilt == 0) {
		if (sentPan_ || sentTilt_) {
			tx(visca::panTiltStop(a));
			sentPan_ = 0;
			sentTilt_ = 0;
			lastPt_ = now;
			ptRep_.arm();
		} else if (ptRep_.due(now) && !noAutoStops()) {
			tx(visca::panTiltStop(a));
		}
		return;
	}
	if (!sentPan_ && !sentTilt_) {
		takeovers_++;
		if (tracking_ || trackUnknown_)
			dropTracking("você assumiu o comando", now);
	}
	if (holdForOff_)
		return; // rastreamento pela página web: espera ela confirmar o "desligar" (até 2 s)
	bool changed = pan != sentPan_ || tilt != sentTilt_;
	double since = (now - lastPt_) * 1000.0;
	if ((changed && since >= cam_.commandIntervalMs) || (!changed && since >= kKeepAliveMs)) {
		tx(visca::panTiltDrive(a, pan, tilt, cam_.maxPanSpeed, cam_.maxTiltSpeed));
		sentPan_ = pan;
		sentTilt_ = tilt;
		lastPt_ = now;
		ptRep_.cancel();
		pend_.reset();
		travelUntil_ = -1e9; // o operador assumiu: o preset deixa de ser reenviado
	}
}

void Controller::applyZoom(int zoom, double now)
{
	int a = cam_.viscaAddress;
	if (zoom == 0) {
		if (sentZoom_) {
			tx(visca::zoom(a, 0));
			sentZoom_ = 0;
			lastZoom_ = now;
			zoomRep_.arm();
		} else if (zoomRep_.due(now) && !noAutoStops()) {
			tx(visca::zoom(a, 0));
		}
		return;
	}
	if (!sentZoom_) {
		takeovers_++;
		if (tracking_ || trackUnknown_)
			dropTracking("você assumiu o comando", now);
	}
	if (holdForOff_)
		return;
	bool changed = zoom != sentZoom_;
	double since = (now - lastZoom_) * 1000.0;
	if ((changed && since >= cam_.commandIntervalMs) || (!changed && since >= kKeepAliveMs)) {
		tx(visca::zoom(a, zoom, cam_.maxZoomSpeed));
		sentZoom_ = zoom;
		lastZoom_ = now;
		zoomRep_.cancel();
		pend_.reset();
		travelUntil_ = -1e9;
	}
}

void Controller::applyFocus(int dir, double now)
{
	if (dir != 0 && sentFocus_ == 0)
		takeovers_++; // foco à mão também é ação do operador: cancela a IA agendada pela cena
	if (dir != sentFocus_) {
		tx(visca::focus(cam_.viscaAddress, dir));
		sentFocus_ = dir;
		if (dir == 0)
			focusRep_.arm();
		else
			focusRep_.cancel();
	} else if (dir == 0 && focusRep_.due(now) && !noAutoStops()) {
		tx(visca::focus(cam_.viscaAddress, 0));
	}
}

void Controller::settle(double now)
{
	if (noAutoStops())
		return; // a câmera está se movendo sozinha (rastreamento ou teste): parada automática atrapalharia
	int a = cam_.viscaAddress;
	if (ptRep_.due(now))
		tx(visca::panTiltStop(a));
	if (zoomRep_.due(now))
		tx(visca::zoom(a, 0));
	if (focusRep_.due(now))
		tx(visca::focus(a, 0));
}

void Controller::consumeTrip()
{
	motion_.reset();
	sentPan_ = sentTilt_ = sentZoom_ = sentFocus_ = 0;
	owner_.reset();
	requireNeutral_ = true;
	pend_.reset();
	ptRep_.arm();
	zoomRep_.arm();
	focusRep_.arm();
}

bool Controller::guardianCheck(double nowMono, double limitMs)
{
	double last = lastTick_.load();
	if (last == 0)
		return false;
	if ((nowMono - last) * 1000.0 < limitMs)
		return false;
	bool mv = sentPan_ || sentTilt_ || sentZoom_ || sentFocus_;
	if (!mv && tripFlag_.load() == 0)
		return false;
	double lt = lastTrip_.load();
	if (lt != 0 && (nowMono - lt) < 1.5)
		return false;
	lastTrip_.store(nowMono);
	// Parada fora do ciclo normal, sem depender da trava do controlador.
	int a = addr_.load();
	for (int i = 0; i < 2; i++) {
		try {
			tx(visca::panTiltStop(a));
			tx(visca::zoom(a, 0));
			tx(visca::focus(a, 0));
		} catch (...) {
		}
		if (i == 0)
			std::this_thread::sleep_for(std::chrono::milliseconds(40));
	}
	tripFlag_.store(1);
	say("Parada de proteção: o ciclo de controle parou de responder");
	return true;
}

void Controller::reassertStopIfIdle(double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (pendingReconnectStop_) {
		// a conexão caiu com um movimento NOSSO em curso: o STOP sai assim que ela volta (sempre)
		pendingReconnectStop_ = false;
		int a = cam_.viscaAddress;
		tx(visca::panTiltStop(a));
		tx(visca::zoom(a, 0));
		tx(visca::focus(a, 0));
		if (noAutoStops()) {
			tx(visca::panTiltStop(a));
		} else {
			ptRep_.arm();
			zoomRep_.arm();
			focusRep_.arm();
		}
		return;
	}
	bool mv = sentPan_ || sentTilt_ || sentZoom_ || sentFocus_;
	if (mv || now < travelUntil_ || noAutoStops())
		return;
	int a = cam_.viscaAddress;
	tx(visca::panTiltStop(a));
	tx(visca::zoom(a, 0));
	tx(visca::focus(a, 0));
	ptRep_.arm();
	zoomRep_.arm();
	focusRep_.arm();
}

static std::string describeError(uint8_t code)
{
	switch (code) {
	case 0x02:
		return "erro de sintaxe";
	case 0x03:
		return "memória de comandos cheia";
	case 0x04:
		return "comando cancelado";
	case 0x05:
		return "sem comando para cancelar";
	case 0x41:
		return "comando não executável agora";
	default: {
		char b[16];
		std::snprintf(b, sizeof b, "erro 0x%02X", code);
		return b;
	}
	}
}

void Controller::onResponse(const Response &r, double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (r.kind == ResponseKind::Ack || r.kind == ResponseKind::Conclusao) {
		if (r.kind == ResponseKind::Ack) {
			ackSupported_ = true;
			if (pend_)
				pend_->acksSeen++;
		}
		if (saveWatch_ && now - saveWatch_->sent < 2)
			saveWatch_->answered = true;
	} else if (r.kind == ResponseKind::Erro) {
		uint8_t code = r.errorCode();
		if (code == 0x02 || code == 0x41) {
			if (saveWatch_ && now - saveWatch_->sent < 2) {
				int slot = saveWatch_->slot;
				saveWatch_.reset();
				say("A câmera RECUSOU gravar o preset " + std::to_string(slot) +
				    ". Confira se esse número existe nela.");
				return;
			}
			if (pend_ && now - pend_->sent < 2) {
				std::string what = pend_->name;
				pend_.reset();
				travelUntil_ = -1e9;
				say("A câmera RECUSOU " + what + ". Confira se esse número existe nela.");
				return;
			}
		}
		if (pend_ && (code == 0x03 || code == 0x05))
			pend_->rejected = true;
		if (code == 0x03 || code == 0x04 || code == 0x05)
			return;
		if (now - lastErrMsg_ < 10)
			return;
		lastErrMsg_ = now;
		say("A câmera recusou um comando: " + describeError(code) + ".");
	}
}

void Controller::servicePending(double now)
{
	if (!pend_)
		return;
	auto &p = *pend_;
	double age = (now - p.sent) * 1000.0;
	if (p.rejected) {
		if (age < 80)
			return;
		resend(p, now);
		return;
	}
	if (!ackSupported_) {
		if (age > 2000)
			pend_.reset();
		return;
	}
	if (p.acksSeen >= p.acksExpected) {
		pend_.reset();
		return;
	}
	if (age < 250)
		return;
	resend(p, now);
}

void Controller::resend(Pending &p, double now)
{
	if (p.retries >= 2) {
		std::string n = p.name;
		pend_.reset();
		say("Sem confirmação da câmera para " + n + ". Confira a câmera e tente de novo.");
		return;
	}
	p.retries++;
	p.sent = now;
	p.acksSeen = 0;
	p.acksExpected = p.pre.empty() ? 1 : 2;
	p.rejected = false;
	if (!p.pre.empty())
		tx(p.pre); // a velocidade vai de novo junto: sem ela, o preset iria na velocidade gravada na câmera
	tx(p.packet);
}

void Controller::stopAll(const std::string &reason)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	stopAllLocked(reason);
}

void Controller::operatorStop()
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	stopAllLocked("parar", true);
	requireNeutral_ = true; // analógico ainda inclinado não volta a mover: precisa passar pelo centro
}

void Controller::linkLost(const std::string &reason)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (sentPan_ || sentTilt_ || sentZoom_ || sentFocus_)
		pendingReconnectStop_ = true;
	safetyStopLocked(reason);
}

void Controller::safetyStop(const std::string &reason)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	safetyStopLocked(reason);
}

// Três tipos de parada (ver RELATORIO, v1.2.1):
//  1. fim de um movimento que o plug-in mandou: sai SEMPRE, mesmo com rastreamento ou teste;
//  2. reforços automáticos (repetições): só sem rastreamento, sem teste e com o estado da IA conhecido;
//  3. "Parar movimentos" (explicitStop): sai sempre.
// Devolve verdadeiro se mandou STOP.
bool Controller::stopAllLocked(const std::string &reason, bool explicitStop)
{
	(void)reason;
	bool was = sentPan_ || sentTilt_ || sentZoom_ || sentFocus_;
	px_ = py_ = pz_ = 0;
	ux_ = uy_ = uz_ = 0;
	owner_.reset();
	suppressPhysical_ = false;
	presetLatch_ = false;
	uiFocus_ = 0;
	travelUntil_ = -1e9;
	pend_.reset();
	motion_.reset();
	sentPan_ = sentTilt_ = sentZoom_ = sentFocus_ = 0;
	holdForOff_ = false;
	deferred_.clear();
	deferredPend_.reset();
	bool quietCam = noAutoStops();
	if (!was && !explicitStop && quietCam) {
		// a câmera se move sozinha (rastreamento ou teste) e nada nosso está em movimento: nenhuma parada
		ptRep_.cancel();
		zoomRep_.cancel();
		focusRep_.cancel();
		return false;
	}
	int a = cam_.viscaAddress;
	tx(visca::panTiltStop(a));
	tx(visca::zoom(a, 0));
	tx(visca::focus(a, 0));
	if (quietCam) {
		tx(visca::panTiltStop(a)); // repetição imediata (UDP); sem reforço agendado
		ptRep_.cancel();
		zoomRep_.cancel();
		focusRep_.cancel();
	} else {
		ptRep_.arm();
		zoomRep_.arm();
		focusRep_.arm();
	}
	return true;
}

void Controller::safetyStopLocked(const std::string &reason)
{
	bool sent = stopAllLocked(reason);
	requireNeutral_ = true;
	if (!sent)
		return; // nada nosso em movimento e a câmera segue o rastreamento (ou o teste)
	if (!noAutoStops())
		tx(visca::panTiltStop(cam_.viscaAddress)); // repetição deliberada: UDP não garante entrega
	say("Parada de segurança: " + reason);
}

bool Controller::savePreset(int slot, double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	int mx = std::clamp(cam_.presetSlotMax, 0, 254);
	if (slot < 0 || slot > mx) {
		say("O preset " + std::to_string(slot) + " está fora da faixa desta câmera (0 a " + std::to_string(mx) +
		    "). Nada foi gravado.");
		return false;
	}
	tx(visca::presetSet(cam_.viscaAddress, slot));
	SaveWatch w;
	w.slot = slot;
	w.sent = now;
	saveWatch_ = w;
	return true;
}

// "Gravado" só depois de a câmera responder; sem resposta, o operador fica sabendo que pode não ter gravado.
void Controller::serviceSave(double now)
{
	if (!saveWatch_)
		return;
	double age = now - saveWatch_->sent;
	std::string n = std::to_string(saveWatch_->slot);
	if (saveWatch_->answered && age >= 0.3) { // espera um instante: uma recusa (erro) chega logo depois do ACK
		saveWatch_.reset();
		say("Preset " + n + " gravado na câmera");
	} else if (age >= 1.5) {
		saveWatch_.reset();
		if (ackSupported_)
			say("A câmera não respondeu: o preset " + n + " pode NÃO ter sido gravado. Confira a conexão e grave de novo.");
		else
			say("Preset " + n + " enviado (esta câmera não confirma os comandos).");
	}
}

// O preset GANHA do analógico: se ele estiver inclinado, fica ignorado até voltar ao centro.
bool Controller::recallPreset(int slot, double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	int mx = std::clamp(cam_.presetSlotMax, 0, 254);
	if (slot < 0 || slot > mx) {
		say("O preset " + std::to_string(slot) + " está fora da faixa desta câmera (0 a " + std::to_string(mx) +
		    ").");
		return false;
	}
	if (tracking_ || trackUnknown_)
		dropTracking("indo ao preset", now);
	bool hold = holdForOff_;
	double holdUntil = holdUntil_;
	bool stops = stopAllLocked("antes de acionar preset");
	holdForOff_ = hold;
	holdUntil_ = holdUntil;
	bool speed = cam_.presetSpeedCmd != PresetSpeedCmd::Nenhum;
	Bytes speedPkt;
	if (speed)
		speedPkt = visca::presetSpeed(cam_.viscaAddress, cam_.presetSpeedCmd, slot,
					      presetGrade(m_, cam_, clampd(liveFactor_.load(), 0.05, 1.0)));
	Bytes pkt = visca::presetRecall(cam_.viscaAddress, slot);
	ptRep_.cancel();
	zoomRep_.cancel();
	focusRep_.cancel();
	presetLatch_ = true;
	Pending p;
	p.pre = speedPkt;
	p.packet = pkt;
	p.name = "o preset " + std::to_string(slot);
	p.sent = now;
	p.acksExpected = (stops ? 3 : 0) + (speed ? 1 : 0) + 1; // paradas + velocidade + o recall
	travelName_ = "preset " + std::to_string(slot);
	if (holdForOff_) { // rastreamento pela página web: o preset espera ela confirmar o "desligar"
		if (speed)
			deferred_.push_back(speedPkt);
		deferred_.push_back(pkt);
		p.acksExpected = (speed ? 1 : 0) + 1;
		deferredPend_ = p;
		return true;
	}
	if (speed)
		tx(speedPkt);
	tx(pkt);
	pend_ = p;
	travelUntil_ = now + kTravelGraceSeconds;
	return true;
}

void Controller::home(double now)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (tracking_ || trackUnknown_)
		dropTracking("indo ao Home", now);
	bool hold = holdForOff_;
	double holdUntil = holdUntil_;
	bool stops = stopAllLocked("antes de ir ao Home");
	holdForOff_ = hold;
	holdUntil_ = holdUntil;
	Bytes pkt = visca::home(cam_.viscaAddress);
	ptRep_.cancel();
	zoomRep_.cancel();
	focusRep_.cancel();
	presetLatch_ = true;
	Pending p;
	p.packet = pkt;
	p.name = "o Home";
	p.sent = now;
	p.acksExpected = (stops ? 3 : 0) + 1;
	travelName_ = "Home";
	if (holdForOff_) {
		deferred_.push_back(pkt);
		p.acksExpected = 1;
		deferredPend_ = p;
		return;
	}
	tx(pkt);
	pend_ = p;
	travelUntil_ = now + kTravelGraceSeconds;
}

bool Controller::needsFastTick() const
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	return sentPan_ || sentTilt_ || sentZoom_ || sentFocus_ || ptRep_.step < kStopSteps ||
	       zoomRep_.step < kStopSteps || focusRep_.step < kStopSteps || pend_.has_value() || saveWatch_.has_value() ||
	       holdForOff_;
}

bool Controller::waitingNeutral() const
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	return presetLatch_ || requireNeutral_;
}

std::string Controller::traveling(double now) const
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	return now < travelUntil_ ? travelName_ : std::string();
}

std::optional<Source> Controller::inControl() const
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	return owner_;
}

void Controller::setTracking(bool on, const Bytes &offPacket, bool unknown)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	trackOff_ = offPacket;
	if (on && !tracking_.load() && (sentPan_ || sentTilt_ || sentZoom_ || sentFocus_))
		stopAllLocked("rastreamento"); // ligou (por nós ou por fora) com o operador movendo: o movimento dele termina
	tracking_ = on;
	trackUnknown_ = !on && unknown;
	if (on) {
		holdForOff_ = false;
		deferred_.clear();
		deferredPend_.reset();
		requireNeutral_ = true; // analógico inclinado ao ligar não desliga na hora: precisa voltar ao centro antes
		// o operador não está movendo (ou acabou de parar): nada de reforço de parada daqui em diante
		ptRep_.cancel();
		zoomRep_.cancel();
		focusRep_.cancel();
		travelUntil_ = -1e9;
		pend_.reset();
	}
}

// Chamado com a trava segurada, antes do primeiro comando de movimento (ou do preset/Home).
// Estado desconhecido também manda o "desligar" (direção segura). Pela página web, o "desligar" vai pelo motor
// e o movimento espera a confirmação (releaseHold) por até 2 s.
void Controller::dropTracking(const char *why, double now)
{
	bool wasOn = tracking_.load(), unk = trackUnknown_.load();
	if (!wasOn && !unk)
		return;
	if (!trackOff_.empty()) {
		tx(trackOff_);
	} else if (offHoldAllowed_) {
		holdForOff_ = true;
		holdUntil_ = now + 2.0;
	} // página web fora do ar: o "desligar" vai de novo pelo motor, mas o movimento sai já
	tracking_ = false;
	trackUnknown_ = false;
	trackDroppedId_ = cam_.id;
	if (wasOn)
		say(std::string("Rastreamento por IA desligado: ") + why + ".");
}

std::string Controller::takeTrackingDropped()
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	std::string id;
	id.swap(trackDroppedId_);
	return id;
}

void Controller::setOffHoldAllowed(bool allowed)
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	offHoldAllowed_ = allowed;
	if (!allowed && holdForOff_) {
		holdForOff_ = false;
		flushDeferred();
	}
}

void Controller::holdUntilNeutral()
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	requireNeutral_ = true;
}

void Controller::releaseHold()
{
	std::lock_guard<std::recursive_mutex> g(mu_);
	if (!holdForOff_)
		return;
	holdForOff_ = false;
	flushDeferred();
}

void Controller::flushDeferred()
{
	for (auto &b : deferred_)
		tx(b);
	deferred_.clear();
	if (deferredPend_) {
		double now = monoNow();
		pend_ = deferredPend_;
		pend_->sent = now;
		deferredPend_.reset();
		travelUntil_ = now + kTravelGraceSeconds;
	}
}

int Controller::presetGrade(const MotionSettings &m, const Camera &c, double liveFactor)
{
	int camMax = std::clamp(c.maxPanSpeed, 1, visca::kMaxPanSpeed);
	double g = m.presetSpeedFollowsPanTilt ? m.pan.maxSpeed * clampd(m.panTiltSpeedPercent, 1, 100) / 100.0
					       : camMax * clampd(m.presetSpeedPercent, 1, 100) / 100.0;
	g *= clampd(liveFactor, 0.05, 1.0);
	return std::clamp((int)std::lround(g), 1, camMax);
}

} // namespace ptz
