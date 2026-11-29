// PTZ Studio OBS - motor
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "engine.hpp"
#include "perf.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ptz {

static bool sameLink(const Camera &a, const Camera &b)
{
	return a.ip == b.ip && a.port == b.port && a.transport == b.transport && a.viscaAddress == b.viscaAddress &&
	       a.healthCheck == b.healthCheck;
}

Engine::Engine()
{
	ctl_ = std::make_unique<Controller>([this](const Bytes &b) { sendActive(b); });
	ctl_->setMessenger([this](const std::string &m) { post(m); });
	router_.setTrigger([this](Action a, int p) { handleAction(a, p); });
	settings_ = std::make_shared<Settings>(Settings::createDefault());
}

Engine::~Engine()
{
	stop();
}

void Engine::post(const std::string &m)
{
	std::lock_guard<std::mutex> g(mu_);
	msgs_.push_back(m);
	while (msgs_.size() > 50)
		msgs_.pop_front();
}

std::vector<std::string> Engine::takeMessages()
{
	std::lock_guard<std::mutex> g(mu_);
	std::vector<std::string> v(msgs_.begin(), msgs_.end());
	msgs_.clear();
	return v;
}

bool Engine::takeActiveCameraChanged(std::string &id)
{
	std::lock_guard<std::mutex> g(mu_);
	if (activeChanged_.empty())
		return false;
	id = activeChanged_;
	activeChanged_.clear();
	return true;
}

std::shared_ptr<const Settings> Engine::settings() const
{
	std::lock_guard<std::mutex> g(mu_);
	return settings_;
}

std::string Engine::activeId() const
{
	std::lock_guard<std::mutex> g(mu_);
	return activeId_;
}

std::shared_ptr<ViscaClient> Engine::activeClient()
{
	std::lock_guard<std::mutex> g(txMu_);
	return activeTx_;
}

void Engine::sendActive(const Bytes &b)
{
	auto c = activeClient();
	if (c)
		c->send(b);
}

void Engine::attachClient(const std::shared_ptr<ViscaClient> &c, const std::string &id)
{
	std::weak_ptr<ViscaClient> weak = c;
	c->setHandlers(
		[this, id](const Response &r) {
			bool active;
			{
				std::lock_guard<std::mutex> g(mu_);
				active = id == activeId_;
			}
			if (r.kind == ResponseKind::Ack) {
				std::lock_guard<std::mutex> g(bgMu_);
				ackCams_.insert(id);
			}
			if (active)
				ctl_->onResponse(r, monoNow());
			else
				onBackgroundResponse(id, r);
		},
		[this, id](LinkState st, const std::string &) {
			bool active;
			std::string name;
			{
				std::lock_guard<std::mutex> g(mu_);
				active = id == activeId_;
				if (auto cam = settings_->findCamera(id))
					name = cam->name;
				if (st == LinkState::Conectado)
					statusNext_[id] = 0; // lê o estado da IA logo que a câmera responde
				if (st == LinkState::Desconectado && trackKnown_.count(id)) {
					// a câmera pode ter reiniciado (perde a IA) ou mudado pelo controle remoto: o estado volta a ser
					// desconhecido (o formato 54 relê ao voltar; A3 e página web mostram "IA?")
					trackKnown_[id] = false;
					trackExpect_.erase(id);
				}
			}
			if (st == LinkState::Conectado) {
				{
					std::lock_guard<std::mutex> g(trackMu_);
					trackWake_ = true;
				}
				trackCv_.notify_all();
			}
			if (!active)
				return;
			if (st == LinkState::Desconectado) {
				ctl_->linkLost("comunicação com a câmera perdida");
				syncControllerTracking();
				ctl_->setZoomFraction(-1);
				post(name + ": sem resposta da câmera.");
			} else if (st == LinkState::Conectado) {
				ctl_->reassertStopIfIdle(monoNow());
				requestZoomRead(0);
			}
		});
}

void Engine::start(const Settings &s, void *nativeWindow)
{
	if (running_)
		return;
	netInit();
	hwnd_ = nativeWindow;
	running_ = true;
	startTime_ = monoNow();
	perf::reset();
	// conexões criadas antes da partida (configuração aplicada cedo) nunca foram abertas: recria todas
	std::map<std::string, std::shared_ptr<ViscaClient>> old;
	{
		std::lock_guard<std::mutex> g(mu_);
		old.swap(clients_);
	}
	for (auto &kv : old)
		kv.second->disconnect();
	applySettings(s);
	loopThread_ = std::thread([this] { loop(); });
	guardianThread_ = std::thread([this] { guardianLoop(); });
	workerThread_ = std::thread([this] { workerLoop(); });
	trackThread_ = std::thread([this] { trackLoop(); });
}

void Engine::stop()
{
	if (!running_)
		return;
	ctl_->stopAll("encerrando");
	running_ = false;
	wakeLoop();
	{
		std::lock_guard<std::mutex> g(workMu_);
	}
	workCv_.notify_all();
	if (loopThread_.joinable())
		loopThread_.join();
	if (guardianThread_.joinable())
		guardianThread_.join();
	if (workerThread_.joinable())
		workerThread_.join();
	{
		std::lock_guard<std::mutex> g(trackMu_);
	}
	trackCv_.notify_all();
	if (trackThread_.joinable())
		trackThread_.join();
	// paradas finais (o UDP não garante entrega)
	ctl_->stopAll("encerrando");
	std::map<std::string, std::shared_ptr<ViscaClient>> old;
	{
		std::lock_guard<std::mutex> g(mu_);
		old.swap(clients_);
	}
	{
		std::lock_guard<std::mutex> g(txMu_);
		activeTx_.reset();
	}
	for (auto &kv : old)
		kv.second->disconnect();
	old.clear();
	std::vector<std::thread> reapers;
	{
		std::lock_guard<std::mutex> g(reapMu_);
		reapers.swap(reapers_);
	}
	for (auto &t : reapers)
		if (t.joinable())
			t.join();
}

void Engine::applySettings(const Settings &in)
{
	std::lock_guard<std::recursive_mutex> ag(applyMu_);
	Settings s = in;
	s.normalize();
	auto ns = std::make_shared<const Settings>(s);
	std::vector<std::shared_ptr<ViscaClient>> toDrop;
	std::vector<std::pair<std::shared_ptr<ViscaClient>, Camera>> toConnect;
	std::string oldActive;
	std::shared_ptr<const Settings> old;
	{
		std::lock_guard<std::mutex> g(mu_);
		old = settings_;
		settings_ = ns;
		oldActive = activeId_;
		// câmeras removidas
		for (auto it = clients_.begin(); it != clients_.end();) {
			if (!ns->findCamera(it->first)) {
				toDrop.push_back(it->second);
				it = clients_.erase(it);
			} else
				++it;
		}
		for (auto &cam : ns->cameras) {
			auto it = clients_.find(cam.id);
			const Camera *prev = old ? old->findCamera(cam.id) : nullptr;
			if (it != clients_.end() && prev && sameLink(*prev, cam))
				continue;
			if (it != clients_.end()) {
				toDrop.push_back(it->second);
				clients_.erase(it);
			}
			auto c = std::make_shared<ViscaClient>();
			clients_[cam.id] = c;
			toConnect.emplace_back(c, cam);
		}
		activeId_ = ns->activeCamera() ? ns->activeCamera()->id : std::string();
	}
	bool activeChangedLink = false;
	for (auto &p : toConnect)
		if (p.second.id == activeId_)
			activeChangedLink = true;
	if (oldActive != activeId_ || activeChangedLink) {
		// a câmera que deixa de ser a ativa andando recebe o STOP agora e os reforços pela "despedida"
		// (antes os reforços iam para a nova câmera)
		bool wasMoving = ctl_->movingAny();
		auto oldClient = activeClient();
		ctl_->stopAll("troca de câmera"); // ainda vai para a câmera antiga
		// analógico ainda inclinado (troca de câmera ou "Aplicar configurações" que reconecta a ativa):
		// só volta a mover depois de passar pelo centro
		ctl_->holdUntilNeutral();
		const Camera *oc = old ? old->findCamera(oldActive) : nullptr;
		if (wasMoving && oldClient && oc) {
			Farewell f;
			f.client = oldClient;
			f.addr = oc->viscaAddress;
			f.start = monoNow();
			std::lock_guard<std::mutex> g(farewellMu_);
			farewellIn_.push_back(f);
		}
	}
	reapLater(std::move(toDrop));
	for (auto &p : toConnect) {
		attachClient(p.first, p.second.id);
		if (running_)
			p.first->connect(p.second);
	}
	{
		std::lock_guard<std::mutex> g(mu_);
		auto it = clients_.find(activeId_);
		std::lock_guard<std::mutex> g2(txMu_);
		activeTx_ = it != clients_.end() ? it->second : nullptr;
	}
	{
		// monitor de conexão: 3 s na câmera ativa; 10 s nas outras (só precisam estar prontas para presets de cena)
		std::lock_guard<std::mutex> g(mu_);
		for (auto &kv : clients_)
			kv.second->setHealthInterval(kv.first == activeId_ ? 3000 : 10000);
	}
	ctl_->setMotion(ns->motion);
	if (auto cam = ns->activeCamera())
		ctl_->setCamera(*cam);
	{
		std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
		std::lock_guard<std::mutex> g(mu_);
		auto prune = [&](auto &m) {
			for (auto it = m.begin(); it != m.end();) {
				const Camera *c = ns->findCamera(it->first);
				if (!c || c->trackCmd == TrackCmd::Nenhum)
					it = m.erase(it);
				else
					++it;
			}
		};
		prune(trackOn_);
		prune(trackKnown_);
		prune(trackExpect_);
		prune(statusFails_);
		// IA configurada agora (ou com outro comando): o estado dela ainda não é conhecido
		for (auto &cam : ns->cameras) {
			if (cam.trackCmd == TrackCmd::Nenhum)
				continue;
			const Camera *prev = old ? old->findCamera(cam.id) : nullptr;
			if (!trackKnown_.count(cam.id) || !prev || prev->trackCmd != cam.trackCmd) {
				trackKnown_[cam.id] = false;
				trackOn_[cam.id] = false;
				statusNext_[cam.id] = 0;
			}
		}
	}
	syncControllerTracking();
	// trocar de câmera é ação do operador nas duas: a IA agendada por uma cena para elas não vale mais
	// (as cenas não trocam a câmera ativa: só o painel, o controle e os atalhos)
	if (!oldActive.empty() && oldActive != activeId_) {
		cancelTrackAfter(oldActive, "você trocou de câmera");
		cancelTrackAfter(activeId_, "você trocou de câmera");
	}
	wakeLoop();
	{
		std::lock_guard<std::mutex> g(trackMu_);
		trackWake_ = true;
	}
	trackCv_.notify_all();
	if (oldActive != activeId_ || activeChangedLink) {
		brightness_ = -1;
		expCompOn_ = false;
		zoomMax_ = visca::kDefaultZoomTeleMax;
		brightAsked_ = false;
	}
}

void Engine::setActiveCamera(const std::string &id)
{
	std::lock_guard<std::recursive_mutex> ag(applyMu_);
	std::shared_ptr<const Settings> cur = settings();
	if (!cur->findCamera(id) || id == cur->activeCameraId)
		return;
	Settings s = *cur;
	s.activeCameraId = id;
	applySettings(s);
	if (auto cam = s.findCamera(id))
		post("Câmera ativa: " + cam->name);
}

void Engine::adjustSpeed(bool zoom, int delta, int setTo)
{
	std::lock_guard<std::recursive_mutex> ag(applyMu_);
	Settings s = *settings();
	int &v = zoom ? s.motion.zoomSpeedPercent : s.motion.panTiltSpeedPercent;
	int nv = setTo > 0 ? setTo : v + delta;
	nv = std::max(1, std::min(100, nv));
	const char *what = zoom ? "Velocidade do zoom: " : "Velocidade Pan/Tilt: ";
	if (nv == v) {
		post(std::string(what) + std::to_string(v) + "% (" + (nv >= 100 ? "no máximo" : nv <= 1 ? "no mínimo" : "sem mudança") + ")");
		return;
	}
	v = nv;
	applySettings(s);
	{
		std::lock_guard<std::mutex> g(mu_);
		settingsDirty_ = true;
	}
	post(std::string(what) + std::to_string(nv) + "%");
}

bool Engine::takeSettingsDirty()
{
	std::lock_guard<std::mutex> g(mu_);
	bool d = settingsDirty_;
	settingsDirty_ = false;
	return d;
}

std::vector<CameraLink> Engine::cameraLinks() const
{
	std::vector<CameraLink> out;
	std::unique_lock<std::mutex> g(mu_);
	for (auto &c : settings_->cameras) {
		CameraLink l;
		l.id = c.id;
		auto it = clients_.find(c.id);
		if (it != clients_.end())
			l.link = it->second->state();
		l.live = live_.count(c.id) > 0;
		auto t = trackOn_.find(c.id);
		l.tracking = t != trackOn_.end() && t->second;
		out.push_back(l);
	}
	g.unlock();
	std::lock_guard<std::mutex> g2(trackMu_);
	for (auto &l : out)
		l.trackingScheduled = trackAfter_.count(l.id) > 0;
	return out;
}

void Engine::cycleCamera(int dir)
{
	std::lock_guard<std::recursive_mutex> ag(applyMu_);
	auto s = settings();
	if (s->cameras.size() < 2)
		return;
	int n = (int)s->cameras.size();
	int idx = 0;
	for (int i = 0; i < n; i++)
		if (s->cameras[i].id == s->activeCameraId)
			idx = i;
	idx = ((idx + dir) % n + n) % n;
	std::string id = s->cameras[idx].id;
	setActiveCamera(id);
	std::lock_guard<std::mutex> g(mu_);
	activeChanged_ = id;
	settingsDirty_ = true;
}

// ---------------------------------------------------------------- tela e OBS

void Engine::setUiArrow(int dx, int dy)
{
	dx = std::max(-1, std::min(1, dx));
	dy = std::max(-1, std::min(1, dy));
	uiStamp_ = monoNow();
	uiDx_ = dx;
	uiDy_ = dy;
	if (dx || dy)
		ctl_->requestUiControl();
	wakeLoop();
}

void Engine::setUiZoom(int dir)
{
	uiStamp_ = monoNow();
	uiZoom_ = dir > 0 ? 1 : dir < 0 ? -1 : 0;
	if (dir)
		ctl_->requestUiControl();
	wakeLoop();
}

void Engine::setUiFocus(int dir)
{
	dir = dir > 0 ? 1 : dir < 0 ? -1 : 0;
	uiStamp_ = monoNow();
	uiFocus_ = dir;
	ctl_->setUiFocus(dir);
	wakeLoop();
}

bool Engine::activeLive() const
{
	std::lock_guard<std::mutex> g(mu_);
	return live_.count(activeId_) > 0;
}

bool Engine::liveOrUnknownLocked(const std::string &id) const
{
	return live_.count(id) > 0 || unknown_.count(id) > 0;
}

LiveInfo Engine::liveInfo(const std::string &cameraId) const
{
	std::lock_guard<std::mutex> g(mu_);
	const std::string &id = cameraId.empty() ? activeId_ : cameraId;
	if (live_.count(id))
		return LiveInfo::NoAr;
	if (unknown_.count(id))
		return LiveInfo::Desconhecido;
	return LiveInfo::Fora;
}

bool Engine::needsLiveConfirm() const
{
	bool lu;
	{
		std::lock_guard<std::mutex> g(mu_);
		lu = liveOrUnknownLocked(activeId_);
	}
	return lu && settings()->liveGuard == LiveGuard::Confirmar;
}

// Proteção da câmera no ar: preset, Home e ligar a IA movem a imagem da transmissão.
//   Permitir: passa. Bloquear: recusa (mesmo confirmado). Pedir confirmação: a tela pergunta antes
//   (Ask::Confirmado); pelo controle ou atalho, o mesmo comando repetido em até 2,5 s confirma.
//   Sem saber se a câmera está no ar (sem "Fonte no OBS"), vale como no ar.
bool Engine::passLiveGuard(const std::string &key, const std::string &what, Ask ask)
{
	LiveGuard mode = settings()->liveGuard;
	bool live, unknown;
	{
		std::lock_guard<std::mutex> g(mu_);
		live = live_.count(activeId_) > 0;
		unknown = !live && unknown_.count(activeId_) > 0;
	}
	if (ask == Ask::Cena || ask == Ask::Agendada || mode == LiveGuard::Permitir || (!live && !unknown))
		return true;
	std::string why = live ? "Câmera no ar: " : "Sem saber se a câmera está no ar (escolha a Fonte no OBS): ";
	if (mode == LiveGuard::Bloquear) {
		post(why + what + " bloqueado (Configurações › Cenas e ao vivo).");
		return false;
	}
	if (ask == Ask::Confirmado)
		return true;
	double now = monoNow();
	{
		std::lock_guard<std::mutex> g(confirmMu_);
		if (confirmKey_ == key && now < confirmUntil_) {
			confirmKey_.clear();
			return true;
		}
		confirmKey_ = key;
		confirmUntil_ = now + kLiveConfirmSeconds;
	}
	post(why + "repita em até 2 s para confirmar " + what + ".");
	return false;
}

bool Engine::uiRecallPreset(int slot, Ask ask)
{
	if (!passLiveGuard("preset " + std::to_string(slot), "o preset " + std::to_string(slot), ask))
		return false;
	if (ask != Ask::Cena && ask != Ask::Agendada)
		cancelTrackAfter(activeId(), "você mandou outro preset");
	if (ctl_->recallPreset(slot, monoNow())) {
		requestZoomRead(6);
		wakeLoop();
		post("Preset " + std::to_string(slot) + " acionado");
		return true;
	}
	return false;
}

bool Engine::uiSavePreset(int slot)
{
	auto c = activeClient();
	if (!c || c->state() != LinkState::Conectado) {
		post("A câmera não está conectada: o preset " + std::to_string(slot) + " NÃO foi gravado.");
		return false;
	}
	wakeLoop();
	// a mensagem "gravado" só aparece quando a câmera responder (Controller::serviceSave)
	return ctl_->savePreset(slot, monoNow());
}

bool Engine::uiHome(Ask ask)
{
	if (!passLiveGuard("home", "a ida ao Home", ask))
		return false;
	cancelTrackAfter(activeId(), "você mandou o Home");
	ctl_->home(monoNow());
	requestZoomRead(6);
	wakeLoop();
	post("Indo para a posição inicial (Home)");
	return true;
}

void Engine::uiStop()
{
	// "Parar" para tudo: IA agendada pelas cenas, teste de recursos, rastreamento da câmera ativa e movimento
	cancelTrackAfter("", "você apertou Parar");
	std::shared_ptr<std::atomic<bool>> probe;
	{
		std::lock_guard<std::mutex> g(mu_);
		probe = probeCancel_;
	}
	if (probe && !probe->exchange(true))
		post("Teste de recursos interrompido (Parar).");
	auto s = settings();
	std::string id = activeId();
	const Camera *cam = s->findCamera(id);
	auto c = activeClient();
	bool linked = c && c->state() == LinkState::Conectado;
	// a mensagem diz só o que aconteceu: "parados" com a IA ainda ligada (rede caída, página fora do ar)
	// ou com outra câmera rastreando levava o operador a achar que nada mais se movia
	std::string aiNote;
	if (cam && cam->trackCmd != TrackCmd::Nenhum && (trackingOn("") || ctl_->tracking() || ctl_->trackingUnknown())) {
		bool sent = setTracking("", false);
		if (!sent)
			aiNote = " ATENÇÃO: o rastreamento por IA NÃO foi desligado; a câmera pode continuar se movendo sozinha "
				 "(desligue pelo controle remoto).";
		else if (cam->trackCmd == TrackCmd::Http)
			aiNote = " O rastreamento por IA ainda está sendo desligado pela página da câmera (aguarde a confirmação).";
	}
	uiDx_ = uiDy_ = uiZoom_ = uiFocus_ = 0;
	ctl_->operatorStop();
	wakeLoop();
	std::string others;
	{
		std::lock_guard<std::mutex> g(mu_);
		for (auto &k : s->cameras) {
			if (k.id == id || k.trackCmd == TrackCmd::Nenhum)
				continue;
			auto t = trackOn_.find(k.id);
			if (t != trackOn_.end() && t->second)
				others += (others.empty() ? "" : ", ") + k.name;
		}
	}
	std::string name = cam ? cam->name : std::string("câmera");
	std::string msg = linked ? "Movimentos parados" + (s->cameras.size() > 1 ? " (" + name + ")" : std::string()) + "."
				 : "Sem conexão com a " + name + ": a parada NÃO chegou à câmera.";
	msg += aiNote;
	if (!others.empty())
		msg += " O rastreamento por IA continua ligado em: " + others + " (Parar vale só para a câmera ativa).";
	post(msg);
}

void Engine::autoFocus(bool on)
{
	auto s = settings();
	auto cam = s->activeCamera();
	if (!cam)
		return;
	autoFocusOn_ = on;
	sendActive(visca::autoFocus(cam->viscaAddress, on));
	post(on ? "Foco automático ligado" : "Foco manual");
}

void Engine::focusOnePush()
{
	auto s = settings();
	auto cam = s->activeCamera();
	if (!cam)
		return;
	if (autoFocusOn_.exchange(false)) {
		// o foco de um toque só vale com o foco manual
		sendActive(visca::autoFocus(cam->viscaAddress, false));
	}
	sendActive(visca::focusOnePush(cam->viscaAddress));
	post("Focando agora (1 toque)");
}

void Engine::imageStep(bool brightness, int dir)
{
	auto s = settings();
	auto cam = s->activeCamera();
	if (!cam || dir == 0)
		return;
	if (brightness) {
		int b = brightness_.load();
		if (b < 0) {
			needBrightRead_ = true;
			if (!brightAsked_.exchange(true))
				post("Lendo o brilho atual da câmera...");
			return;
		}
		b = std::max(0, std::min(255, b + dir * 8));
		brightness_ = b;
		sendActive(visca::brightnessDirect(cam->viscaAddress, b));
	} else {
		if (!expCompOn_) {
			sendActive(visca::expCompPower(cam->viscaAddress, true));
			expCompOn_ = true;
		}
		sendActive(visca::expCompStep(cam->viscaAddress, dir));
	}
}

void Engine::imageHold(bool brightness, int dir, double now)
{
	if (dir == 0)
		return;
	if (now - lastImageStep_ < 0.25)
		return;
	lastImageStep_ = now;
	imageStep(brightness, dir);
}

void Engine::setHotkeyHold(HotkeyHold h, bool pressed)
{
	int i = (int)h;
	if (i >= 0 && i < (int)HotkeyHold::Count)
		hk_[i] = pressed ? 1 : 0;
	wakeLoop();
}

void Engine::recallPresetOn(const std::string &cameraId, int slot, bool trackAfter, bool allowLive)
{
	std::shared_ptr<ViscaClient> c;
	std::string active;
	int addr = 1;
	{
		std::lock_guard<std::mutex> g(mu_);
		active = activeId_;
		auto it = clients_.find(cameraId);
		if (it != clients_.end())
			c = it->second;
		if (auto cam = settings_->findCamera(cameraId))
			addr = cam->viscaAddress;
	}
	std::string id = cameraId.empty() ? active : cameraId;
	if (!trackAfter)
		cancelTrackAfter(id, ""); // preset de outra cena sem IA: a IA agendada da cena anterior não vale mais
	auto scheduleTrack = [&] {
		if (!trackAfter)
			return;
		{
			std::lock_guard<std::mutex> g(trackMu_);
			TrackAfter t;
			t.start = t.lastChange = monoNow();
			t.allowLive = allowLive;
			trackAfter_[id] = t;
			trackWake_ = true;
		}
		trackCv_.notify_all();
	};
	if (id == active) {
		// presets de cena têm a proteção própria (Prévia x Programa)
		if (uiRecallPreset(slot, Ask::Cena))
			scheduleTrack();
		return;
	}
	auto s = settings();
	const Camera *cam = s->findCamera(id);
	std::string name = cam ? cam->name : std::string("Câmera");
	if (!c || c->state() != LinkState::Conectado) {
		post(name + " sem conexão: o preset " + std::to_string(slot) + " da cena não foi enviado.");
		return;
	}
	// rastreando (ou sem saber): desliga antes de mover (o preset não teria efeito com o rastreamento ligado)
	bool known = true;
	{
		std::lock_guard<std::mutex> g(mu_);
		auto k = trackKnown_.find(id);
		known = k == trackKnown_.end() || k->second;
	}
	if (cam && cam->trackCmd != TrackCmd::Nenhum && (trackingOn(id) || !known))
		setTracking(id, false, Ask::Cena);
	Bytes speedPkt;
	if (cam && cam->presetSpeedCmd != PresetSpeedCmd::Nenhum) {
		bool live;
		{
			std::lock_guard<std::mutex> g(mu_);
			live = liveOrUnknownLocked(id);
		}
		double lf = live && s->liveLimitSpeed ? s->liveSpeedPercent / 100.0 : 1.0;
		speedPkt = visca::presetSpeed(addr, cam->presetSpeedCmd, slot, Controller::presetGrade(s->motion, *cam, lf));
		c->send(speedPkt);
	}
	scheduleTrack();
	Bytes pkt = visca::presetRecall(addr, slot);
	{
		std::lock_guard<std::mutex> g(bgMu_);
		BgRecall b;
		b.slot = slot;
		b.pre = speedPkt;
		b.packet = pkt;
		b.sent = monoNow();
		b.name = name;
		bg_[cameraId] = b;
		bgBusy_ = true;
	}
	c->send(pkt);
	wakeLoop();
}

// Resposta de uma câmera que não é a ativa: confirma (ou recusa) o preset de cena enviado a ela.
void Engine::onBackgroundResponse(const std::string &id, const Response &r)
{
	std::string msg;
	{
		std::lock_guard<std::mutex> g(bgMu_);
		auto it = bg_.find(id);
		if (it == bg_.end())
			return;
		if (r.kind == ResponseKind::Ack || r.kind == ResponseKind::Conclusao) {
			bg_.erase(it);
		} else if (r.kind == ResponseKind::Erro && (r.errorCode() == 0x02 || r.errorCode() == 0x41)) {
			msg = it->second.name + " RECUSOU o preset " + std::to_string(it->second.slot) +
			      ". Confira se esse número existe nela.";
			bg_.erase(it);
		}
		bgBusy_ = !bg_.empty();
	}
	if (!msg.empty())
		post(msg);
}

bool Engine::backgroundPending()
{
	return bgBusy_.load();
}

// Sem confirmação em 300 ms: envia de novo (até 2 vezes). Repetir um preset é inofensivo.
void Engine::serviceBackground(double now)
{
	if (!bgBusy_.load())
		return;
	std::vector<std::pair<std::string, std::pair<Bytes, Bytes>>> resend;
	std::vector<std::string> msgs;
	{
		std::lock_guard<std::mutex> g(bgMu_);
		for (auto it = bg_.begin(); it != bg_.end();) {
			auto &b = it->second;
			if (now - b.sent < 0.3) {
				++it;
				continue;
			}
			if (b.retries < 2) {
				b.retries++;
				b.sent = now;
				resend.emplace_back(it->first, std::make_pair(b.pre, b.packet));
				++it;
				continue;
			}
			if (ackCams_.count(it->first))
				msgs.push_back("Sem confirmação de " + b.name + " para o preset " + std::to_string(b.slot) +
					       " da cena. Confira a câmera.");
			it = bg_.erase(it);
		}
		bgBusy_ = !bg_.empty();
	}
	for (auto &p : resend) {
		std::shared_ptr<ViscaClient> c;
		{
			std::lock_guard<std::mutex> g(mu_);
			auto it = clients_.find(p.first);
			if (it != clients_.end())
				c = it->second;
		}
		if (c) {
			if (!p.second.first.empty())
				c->send(p.second.first);
			c->send(p.second.second);
		}
	}
	for (auto &m : msgs)
		post(m);
}

void Engine::setLiveCameras(const std::set<std::string> &live, const std::set<std::string> &unknown)
{
	std::lock_guard<std::mutex> g(mu_);
	live_ = live;
	unknown_ = unknown;
}

void Engine::handleAction(Action a, int prm)
{
	switch (a) {
	case Action::Parar:
		uiStop(); // o mesmo "Parar" do atalho: desliga a IA e cancela a agendada e o teste
		break;
	case Action::AcionarPreset:
		uiRecallPreset(prm);
		break;
	case Action::SalvarPreset:
		uiSavePreset(prm);
		break;
	case Action::Home:
		uiHome();
		break;
	case Action::AutoFoco:
		autoFocus(!autoFocusOn_.load());
		break;
	case Action::FocoUmToque:
		focusOnePush();
		break;
	case Action::ProximaCamera:
		cycleCamera(+1);
		break;
	case Action::CameraAnterior:
		cycleCamera(-1);
		break;
	case Action::VelPanTiltMais:
		adjustSpeed(false, prm > 0 ? prm : 10);
		break;
	case Action::VelPanTiltMenos:
		adjustSpeed(false, -(prm > 0 ? prm : 10));
		break;
	case Action::VelZoomMais:
		adjustSpeed(true, prm > 0 ? prm : 10);
		break;
	case Action::VelZoomMenos:
		adjustSpeed(true, -(prm > 0 ? prm : 10));
		break;
	case Action::DefinirVelPanTilt:
		if (prm > 0)
			adjustSpeed(false, 0, prm);
		break;
	case Action::DefinirVelZoom:
		if (prm > 0)
			adjustSpeed(true, 0, prm);
		break;
	case Action::RastreamentoIA:
		toggleTracking();
		break;
	default:
		break;
	}
}

// ---------------------------------------------------------------- estado

EngineStatus Engine::status() const
{
	EngineStatus st;
	std::shared_ptr<ViscaClient> c;
	{
		std::lock_guard<std::mutex> g(mu_);
		st.cameraId = activeId_;
		if (auto cam = settings_->findCamera(activeId_))
			st.cameraName = cam->name;
		auto it = clients_.find(activeId_);
		if (it != clients_.end())
			c = it->second;
		st.live = live_.count(activeId_) > 0;
		st.liveUnknown = !st.live && unknown_.count(activeId_) > 0;
		if (auto cam = settings_->findCamera(activeId_)) {
			st.trackingAvailable = cam->trackCmd != TrackCmd::Nenhum;
			st.presetSpeedAvailable = cam->presetSpeedCmd != PresetSpeedCmd::Nenhum;
			st.featuresTested = cam->featuresTested;
			auto k = trackKnown_.find(activeId_);
			st.trackingUnknown = st.trackingAvailable && k != trackKnown_.end() && !k->second;
		}
		auto t = trackOn_.find(activeId_);
		st.tracking = t != trackOn_.end() && t->second;
		st.trackingPending = trackExpect_.count(activeId_) > 0;
	}
	{
		std::lock_guard<std::mutex> g(trackMu_);
		st.trackingScheduled = trackAfter_.count(st.cameraId) > 0;
	}
	if (c) {
		st.link = c->state();
		st.linkDetail = c->detail();
		st.rttMs = c->lastRoundTripMs();
	}
	st.joystickConnected = joyConnected_.load();
	if (st.joystickConnected) {
		std::lock_guard<std::mutex> g(viewMu_);
		st.joystickName = joyName_;
	}
	auto own = ctl_->inControl();
	st.owner = !own ? "" : (*own == Source::Fisico ? "controle" : "tela");
	double now = monoNow();
	st.traveling = ctl_->traveling(now);
	st.waitingNeutral = ctl_->waitingNeutral() || joyNeedCenter_.load();
	st.zoomFraction = ctl_->zoomFraction();
	st.panTiltZoomFactor = ctl_->panTiltZoomFactor();
	st.holdingAction = holdingAction_.load();
	st.holdProgress = holdProgress_.load();
	return st;
}

InputView Engine::inputView() const
{
	viewWantedUntil_ = monoNow() + 1.0; // a janela de configurações está olhando: copiar a leitura detalhada
	std::lock_guard<std::mutex> g(viewMu_);
	return view_;
}

std::vector<std::string> Engine::joystickDevices() const
{
	viewWantedUntil_ = monoNow() + 1.0;
	std::lock_guard<std::mutex> g(viewMu_);
	return devices_;
}

// ---------------------------------------------------------------- threads

void Engine::wakeLoop()
{
	{
		std::lock_guard<std::mutex> g(wakeMu_);
		wakeFlag_ = true;
	}
	wakeCv_.notify_one();
}

void Engine::requestZoomRead(double fastSeconds)
{
	if (fastSeconds > 0) {
		double until = monoNow() + fastSeconds;
		if (until > fastZoomUntil_.load())
			fastZoomUntil_ = until;
	}
	zoomReadReq_ = true;
	{
		std::lock_guard<std::mutex> g(workMu_);
	}
	workCv_.notify_one();
}

void Engine::reapLater(std::vector<std::shared_ptr<ViscaClient>> &&clients)
{
	if (clients.empty())
		return;
	// O desligamento espera as threads da conexão terminarem (até ~0,5 s): nunca na thread da tela do OBS.
	std::lock_guard<std::mutex> g(reapMu_);
	reapers_.emplace_back([list = std::move(clients)]() mutable {
		perf::ThreadScope ts("PTZ desliga conexão");
		for (auto &c : list)
			c->disconnect();
		list.clear();
	});
}

std::string Engine::perfReport() const
{
	return perf::report(monoNow() - startTime_);
}

// Ciclo de controle. Frequência adaptativa, sem prejudicar suavidade nem parada:
//   * 100 Hz (10 ms) sempre que algo se move, a parada está sendo reforçada, um botão está apertado
//     ou a câmera ainda vai confirmar um preset;
//   * ~60 Hz (16 ms) com o controle conectado e parado (mesma cadência do PTZ Studio);
//   * sem controle e sem nada acontecendo: dorme até 100 ms, mas ACORDA NA HORA com qualquer comando
//     da tela, atalho ou preset (wakeLoop).
void Engine::loop()
{
	perf::ThreadScope ts("PTZ controle");
	joy_ = createJoystick();
	joy_->setWindow(hwnd_);
	double last = monoNow();
	double lastDevList = -100;
	std::string preferred;
	bool wasPanTilt = false, wasZoom = false;
	while (running_) {
		double now = monoNow();
		double dt = std::max(0.001, std::min(0.1, now - last));
		last = now;
		auto s = settings();
		bool viewWanted = now < viewWantedUntil_.load();

		if (s->joystickName != preferred) {
			preferred = s->joystickName;
			joy_->setPreferred(preferred);
		}
		if (watchFor_ != s.get()) {
			watchFor_ = s.get();
			watched_.clear();
			for (auto &b : s->bindings) {
				if (b.button >= 2000)
					watched_.push_back(b.button);
				if (b.modifier >= 2000)
					watched_.push_back(b.modifier);
			}
			watchedAll_ = watched_; // para a tela de mapeamento: todos os eixos nos dois sentidos
			for (int i = 0; i < 8; i++) {
				watchedAll_.push_back(vbtn::axisPlus(i));
				watchedAll_.push_back(vbtn::axisMinus(i));
			}
		}

		bool joyActive = false;
		// Joystick desativado pelo painel: o plug-in não lê o GameSir e o solta (DirectInput fechado) depois do
		// tick deste ciclo, que manda o STOP do movimento dele. IA, presets, setas e atalhos não mudam.
		bool joyOn = s->joystickEnabled;
		bool joyTurnedOff = !joyOn && joyWasEnabled_ == 1;
		if (joyOn && joyWasEnabled_ == 0) {
			joySearchSince_ = now;
			joyNotFoundWarned_ = false;
			post("Joystick ativado: o plug-in voltou a usar o GameSir.");
		}
		joyWasEnabled_ = joyOn ? 1 : 0;
		bool ok = joyOn && joy_->poll(snap_);
		// Soluço: uma ou poucas leituras falhas (Bluetooth/USB) com o controle ainda aberto não são desconexão.
		// O ciclo só pula a leitura (vale a última, no máximo 150 ms): sem tranco na imagem, sem parada de
		// segurança, sem esperar o analógico voltar ao centro e sem mensagens. Passou disso: desconectado.
		bool glitch = false;
		if (ok) {
			joyFailSince_ = 0;
		} else if (joyWasConnected_ && s->joystickEnabled && joy_->connected()) {
			if (joyFailSince_ == 0)
				joyFailSince_ = now;
			glitch = now - joyFailSince_ < kJoyGlitchSeconds;
		}
		if (glitch) {
			joyActive = true; // mantém a última leitura (o vigia de 600 ms continua valendo)
		} else if (ok) {
			bool fresh = !joyWasConnected_;
			if (fresh) {
				rest_.reset();
				router_.reset();
				std::string n = joy_->name();
				{
					std::lock_guard<std::mutex> g(viewMu_);
					joyName_ = n;
				}
				joyConnected_ = true;
				joySearchSince_ = 0;
				post("Controle conectado: " + n);
			}
			rest_.offer(snap_.axes, now);
			const auto &watch = (rest_.ready && viewWanted) ? watchedAll_ : watched_;
			InterpretedInput in = interp::interpret(snap_, s->axisMap, rest_.rest, watch);
			// recém-conectado (ou reativado): o que já estava inclinado ou apertado não vira comando
			// (centro = zona morta com piso de 2%, como no controlador)
			bool centered = interp::sticksCentered(in, s->motion, s->axisMap);
			if (fresh) {
				joyHeldAtConnect_ = in.pressed;
				joyNeedCenter_ = !centered;
				if (!centered)
					post("O analógico do controle estava inclinado: solte-o no centro para mover.");
			} else if (joyNeedCenter_ && centered && in.analog.empty()) {
				joyNeedCenter_ = false;
			}
			for (auto it = joyHeldAtConnect_.begin(); it != joyHeldAtConnect_.end();)
				it = in.pressed.count(*it) ? std::next(it) : joyHeldAtConnect_.erase(it);
			for (int b : joyHeldAtConnect_)
				in.pressed.erase(b);
			if (joyNeedCenter_) {
				in.x = in.y = in.z = 0;
				in.analog.clear();
			}
			if (viewWanted) {
				std::lock_guard<std::mutex> g(viewMu_);
				view_.connected = true;
				view_.name = joyName_;
				view_.axes = snap_.axes;
				view_.rest = rest_.rest;
				view_.pressed = in.pressed;
				view_.buttonCount = (int)snap_.buttons.size();
			}
			if (!rest_.ready) {
				// até o repouso ser gravado, nenhum "botão de eixo" dispara
				for (auto it = in.pressed.begin(); it != in.pressed.end();)
					it = *it >= 2000 ? in.pressed.erase(it) : std::next(it);
				in.analog.clear();
			} else if (viewWanted) {
				// eixos observados só por causa da tela de mapeamento não acionam funções
				for (auto it = in.pressed.begin(); it != in.pressed.end();)
					it = (*it >= 2000 && std::find(watched_.begin(), watched_.end(), *it) == watched_.end())
						     ? in.pressed.erase(it)
						     : std::next(it);
			}
			router_.update(in.pressed, s->bindings, now, &in.analog, s->holdMs);
			ctl_->setAnalog(Source::Fisico, in.x, in.y, in.z, now);
			// "ativo" = fora da zona morta (a folga natural do analógico não deixa o ciclo acelerado à toa)
			joyActive = !in.pressed.empty() || !in.analog.empty() ||
				    std::fabs(in.x) > s->motion.pan.deadzone * 0.8 ||
				    std::fabs(in.y) > s->motion.tilt.deadzone * 0.8 ||
				    (s->axisMap.zoomAxis >= 0 && std::fabs(in.z) > s->motion.zoom.deadzone * 0.8);
			if (rest_.warned) {
				rest_.warned = false;
				if (!joyNeedCenter_) // analógico inclinado ao conectar: o aviso de soltar no centro já saiu
					post("Um gatilho parecia apertado quando o controle conectou; o repouso anterior foi mantido.");
			}
		} else {
			if (joyWasConnected_ && !joyOn) {
				// desativado pelo operador: zera eixos, gatilhos e botões do GameSir. O controlador manda o STOP
				// do movimento dele neste mesmo ciclo (como ao soltar o analógico), sem mexer nas setas, atalhos,
				// presets ou IA.
				ctl_->setAnalog(Source::Fisico, 0, 0, 0, now);
				router_.reset();
				joyConnected_ = false;
				joyNeedCenter_ = false;
				joyHeldAtConnect_.clear();
				{
					std::lock_guard<std::mutex> g(viewMu_);
					joyName_.clear();
					view_.connected = false;
					view_.name.clear();
					view_.pressed.clear();
				}
			} else if (joyWasConnected_) {
				ctl_->setAnalog(Source::Fisico, 0, 0, 0, now);
				router_.reset();
				if (ctl_->moving())
					ctl_->safetyStop("controle desconectado");
				joyConnected_ = false;
				// a espera do centro e os botões guardados eram desta conexão: sem controle, o painel não pede
				// "Solte o analógico". Na volta, a 1ª leitura calcula tudo de novo (centro e botões apertados).
				joyNeedCenter_ = false;
				joyHeldAtConnect_.clear();
				{
					std::lock_guard<std::mutex> g(viewMu_);
					joyName_.clear();
					view_.connected = false;
					view_.name.clear();
					view_.pressed.clear();
				}
				post("Controle desconectado");
			}
			joyFailSince_ = 0;
		}
		joyWasConnected_ = ok || glitch;
		if (viewWanted && now - lastDevList > 3) {
			lastDevList = now;
			auto names = joy_->deviceNames();
			std::lock_guard<std::mutex> g(viewMu_);
			devices_ = names;
		}
		holdingAction_ = router_.holdingAction;
		holdProgress_ = router_.holdProgress;

		auto H = [&](HotkeyHold h) { return hk_[(int)h].load(); };
		auto c1 = [](int v) { return std::max(-1, std::min(1, v)); };
		int pan = c1(router_.heldPan + H(HotkeyHold::PanDireita) - H(HotkeyHold::PanEsquerda));
		int tilt = c1(router_.heldTilt + H(HotkeyHold::TiltCima) - H(HotkeyHold::TiltBaixo));
		int zoom = c1(router_.heldZoom + H(HotkeyHold::ZoomAproximar) - H(HotkeyHold::ZoomAfastar));
		int focus = c1(router_.heldFocus + H(HotkeyHold::FocoDistante) - H(HotkeyHold::FocoProximo));
		// Botões da tela: valem enquanto o painel confirma que continuam apertados (a cada 100 ms).
		// Lê a direção ANTES do carimbo (a tela grava o carimbo antes da direção).
		int ux = uiDx_.load(), uy = uiDy_.load(), uz = uiZoom_.load(), uf = uiFocus_.load();
		double uiAt = uiStamp_.load();
		if ((ux || uy || uz || uf) && now - uiAt > kUiLeaseSeconds) {
			if (uiStamp_.load() == uiAt) {
				uiDx_ = uiDy_ = uiZoom_ = uiFocus_ = 0;
				ctl_->setUiFocus(0);
				post("O painel parou de confirmar o botão apertado: movimento parado por segurança.");
			}
			ux = uy = uz = uf = 0;
		}
		ctl_->setDigital(pan, tilt, zoom, focus);
		ctl_->setTriggerZoom(router_.heldZoomAnalog);
		ctl_->setAnalog(Source::Tela, ux, uy, uz, (ux || uy || uz) ? uiAt : now);

		imageHold(true, router_.heldBright, now);
		imageHold(false, router_.heldExposure, now);
		serviceBackground(now);

		bool live;
		{
			std::lock_guard<std::mutex> g(mu_);
			live = liveOrUnknownLocked(activeId_); // sem saber se está no ar = no ar (também na velocidade)
		}
		ctl_->setLiveFactor(live && s->liveLimitSpeed ? s->liveSpeedPercent / 100.0 : 1.0);

		ctl_->tick(dt, now);
		if (joyTurnedOff) {
			// o STOP do movimento do GameSir já saiu no tick acima: agora o controle é solto de verdade
			joy_->suspend();
			post("Joystick desativado: o plug-in não usa mais o GameSir (livre para outro programa, como o PTZ "
			     "Studio Windows).");
		}
		if (joyOn && joySearchSince_ > 0 && !joyConnected_ && !joyNotFoundWarned_ && now - joySearchSince_ > 4.0) {
			joyNotFoundWarned_ = true;
			post("Joystick ativado, mas o GameSir não foi encontrado. Confira se ele está ligado e conectado; o "
			     "plug-in continua procurando (ou desative e ative de novo).");
		}
		std::string dropped = ctl_->takeTrackingDropped();
		if (!dropped.empty()) {
			// o operador assumiu (ou foi a um preset): o controlador já mandou o "desligar" por VISCA; pela página
			// web, o movimento dele espera o "desligar" ser confirmado (releaseHold)
			const Camera *cam = s->findCamera(dropped);
			{
				std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
				std::lock_guard<std::mutex> g(mu_);
				trackOn_[dropped] = false;
				trackKnown_[dropped] = true;
				trackCmdAt_[dropped] = now;
				if (cam && cam->trackCmd == TrackCmd::Visca54 && cam->trackStatus) {
					trackExpect_[dropped] = TrackExpect{false, now + 6, 0};
					statusNext_[dropped] = now + 1.6; // confere logo se a câmera desligou
				}
			}
			if (cam && cam->trackCmd == TrackCmd::Http) {
				{
					std::lock_guard<std::mutex> g(trackMu_);
					bool queued = false; // página lenta ou fora do ar: um "desligar" na fila basta
					for (auto &j : httpJobs_)
						queued = queued || (j.camId == cam->id && j.kind == 0);
					if (!queued)
						httpJobs_.push_back({cam->ip, "/cgi-bin/ptzctrl.cgi?post_aimode&Off", cam->name,
								     cam->httpPort, cam->id, 0});
				}
				trackCv_.notify_all();
			}
		}
		// o operador começou um movimento: a IA agendada por uma cena para esta câmera não vale mais
		long long tk = ctl_->takeovers();
		if (tk != lastTakeovers_) {
			lastTakeovers_ = tk;
			cancelTrackAfter(activeId(), "você assumiu o comando");
		}
		serviceFarewell(now);

		// leitura do zoom só quando faz diferença: enquanto o zoom anda e ao começar um movimento
		bool zoomNow = ctl_->sentZoom() != 0;
		bool ptNow = ctl_->sentPan() != 0 || ctl_->sentTilt() != 0;
		if (zoomNow)
			fastZoomUntil_ = now + 2;
		if (zoomNow && !wasZoom)
			requestZoomRead(2);
		if (ptNow && !wasPanTilt && s->motion.reducePanTiltWithZoom)
			requestZoomRead(0);
		wasZoom = zoomNow;
		wasPanTilt = ptNow;

		bool busy = ctl_->needsFastTick() || joyActive || ux || uy || uz || uf || pan || tilt || zoom || focus ||
			    router_.heldBright || router_.heldExposure || router_.holdingAction != Action::Nenhuma ||
			    backgroundPending() || !farewell_.empty();
		double period = busy ? 0.010 : (ok ? 0.016 : 0.100);
		auto deadline = std::chrono::steady_clock::now() +
				std::chrono::microseconds((long long)((now + period - monoNow()) * 1e6));
		std::unique_lock<std::mutex> lk(wakeMu_);
		wakeCv_.wait_until(lk, deadline, [&] { return wakeFlag_ || !running_; });
		wakeFlag_ = false;
	}
	joy_->shutdown();
}

// Reforços do STOP para a câmera que deixou de ser a ativa no meio de um movimento nosso (mesmo horário dos
// reforços normais; nunca vão para a nova câmera).
void Engine::serviceFarewell(double now)
{
	{
		std::lock_guard<std::mutex> g(farewellMu_);
		for (auto &f : farewellIn_)
			farewell_.push_back(f);
		farewellIn_.clear();
	}
	static const double sched[] = {0.09, 0.25, 0.6, 1.2, 2.0};
	for (auto it = farewell_.begin(); it != farewell_.end();) {
		auto c = it->client.lock();
		if (!c || it->step >= 5) {
			it = farewell_.erase(it);
			continue;
		}
		if (now - it->start >= sched[it->step]) {
			it->step++;
			c->send(visca::panTiltStop(it->addr));
			c->send(visca::zoom(it->addr, 0));
			c->send(visca::focus(it->addr, 0));
		}
		++it;
	}
}

void Engine::cancelTrackAfter(const std::string &id, const std::string &why)
{
	std::vector<std::string> gone;
	{
		std::lock_guard<std::mutex> g(trackMu_);
		for (auto it = trackAfter_.begin(); it != trackAfter_.end();) {
			if (id.empty() || it->first == id) {
				gone.push_back(it->first);
				it = trackAfter_.erase(it);
			} else
				++it;
		}
	}
	if (why.empty())
		return;
	auto s = settings();
	for (auto &g : gone) {
		const Camera *c = s->findCamera(g);
		post("IA agendada pela cena cancelada" + std::string(c ? " (" + c->name + ")" : "") + ": " + why + ".");
	}
}

void Engine::guardianLoop()
{
	// Mantido em 10 verificações por segundo de propósito: é a parada de proteção caso o ciclo trave.
	// Custo: só leituras atômicas; não envia nada enquanto o ciclo estiver saudável.
	perf::ThreadScope ts("PTZ guardião");
	while (running_) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		try {
			ctl_->guardianCheck(monoNow(), 500);
		} catch (...) {
		}
	}
}

// Leitura do zoom (para a redução de velocidade e o número no painel) e do brilho.
// Não fica perguntando à câmera o tempo todo: lê ao conectar, enquanto o zoom anda (a cada 150 ms),
// ao começar um movimento, depois de preset/Home e, fora isso, uma vez a cada 10 s.
void Engine::workerLoop()
{
	perf::ThreadScope ts("PTZ trabalho");
	double nextPeriodic = 0;
	double lastRead = 0;
	while (running_) {
		{
			std::unique_lock<std::mutex> lk(workMu_);
			double now = monoNow();
			bool fast = now < fastZoomUntil_.load();
			double due = fast ? lastRead + 0.15 : nextPeriodic;
			if (!zoomReadReq_ && !needBrightRead_ && now < due) {
				double wait = std::min(due - now, 10.0);
				workCv_.wait_for(lk, std::chrono::microseconds((long long)(wait * 1e6)),
						 [&] { return !running_ || zoomReadReq_ || needBrightRead_; });
			}
		}
		if (!running_)
			break;
		auto c = activeClient();
		auto s = settings();
		auto cam = s->activeCamera();
		double now = monoNow();
		if (!c || !cam || c->state() != LinkState::Conectado) {
			// sem conexão: nada para ler; volta a dormir (o pedido é refeito quando a câmera responder)
			zoomReadReq_ = false;
			if (needBrightRead_.exchange(false))
				post("A câmera não está conectada.");
			nextPeriodic = now + 10;
			continue;
		}
		// Câmera lenta: a espera acompanha o tempo de resposta (dobra a cada consulta sem resposta, até 1,5 s;
		// volta a 2,5× o tempo medido quando responde). Antes, com 600 ms de atraso o zoom nunca era lido.
		int waitMs = std::clamp(inqWaitMs_, 400, 1500);
		if (needBrightRead_.exchange(false)) {
			Response r;
			int v = 0;
			// brilho: 90 50 00 00 0p 0q FF (o formato do zoom tem números nas duas primeiras casas)
			auto isBrightness = [](const Bytes &b) { return visca::isValueReply(b) && b[2] == 0 && b[3] == 0; };
			if (c->inquire(visca::brightnessInquiry(cam->viscaAddress), std::max(500, waitMs), r, isBrightness) &&
			    r.kind == ResponseKind::Inquerito && visca::tryReadValue(r.payload, v)) {
				brightness_ = v;
				post("Brilho atual da câmera: " + std::to_string(v) + ". Segure o botão para ajustar.");
			} else {
				post("A câmera não informou o brilho (comando 04 A1). Use a exposição + / −.");
			}
			now = monoNow();
		}
		bool fast = now < fastZoomUntil_.load();
		bool due = zoomReadReq_.exchange(false) || (fast && now - lastRead >= 0.15) || now >= nextPeriodic;
		if (!due)
			continue;
		lastRead = now;
		nextPeriodic = now + 10;
		Response r;
		int pos = 0;
		double asked = monoNow();
		bool answered = c->inquire(visca::zoomPositionInquiry(cam->viscaAddress), waitMs, r, visca::isValueReply);
		if (answered)
			inqWaitMs_ = std::clamp((int)((monoNow() - asked) * 1000.0 * 2.5), 400, 1500);
		else
			inqWaitMs_ = std::min(1500, waitMs * 2);
		if (answered && r.kind == ResponseKind::Inquerito && visca::tryReadZoomPosition(r.payload, pos)) {
			zoomFails_ = 0;
			int mx = zoomMax_.load();
			if (pos > mx)
				zoomMax_ = mx = pos;
			ctl_->setZoomFraction(std::max(0.0, std::min(1.0, pos / (double)mx)));
		} else if (++zoomFails_ >= 3) {
			ctl_->setZoomFraction(-1);
		}
	}
}

// ---------------------------------------------------------------- rastreamento por IA

Bytes Engine::trackOffPacket(const Camera &cam) const
{
	if (cam.trackCmd == TrackCmd::Visca54 || cam.trackCmd == TrackCmd::ViscaA3)
		return visca::tracking(cam.viscaAddress, cam.trackCmd, false);
	return {}; // HTTP: o "desligar" vai pela thread do rastreamento
}

// O controlador segue a câmera ativa: diz a ele se ela está rastreando, se o estado é desconhecido e como desligar.
void Engine::syncControllerTracking()
{
	std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
	auto s = settings();
	std::string id, probing;
	bool on = false, known = true, pageDown = false;
	{
		std::lock_guard<std::mutex> g(mu_);
		id = activeId_;
		auto t = trackOn_.find(id);
		on = t != trackOn_.end() && t->second;
		auto k = trackKnown_.find(id);
		known = k == trackKnown_.end() || k->second;
		probing = probing_;
		pageDown = httpDown_.count(id) > 0;
	}
	const Camera *cam = s->findCamera(id);
	bool has = cam && cam->trackCmd != TrackCmd::Nenhum;
	ctl_->setOffHoldAllowed(!pageDown);
	ctl_->setTracking(on && has, cam ? trackOffPacket(*cam) : Bytes{}, has && !known);
	ctl_->setQuiet(!probing.empty() && probing == id);
}

bool Engine::trackingOn(const std::string &cameraId) const
{
	std::lock_guard<std::mutex> g(mu_);
	auto t = trackOn_.find(cameraId.empty() ? activeId_ : cameraId);
	return t != trackOn_.end() && t->second;
}

bool Engine::toggleTracking(Ask ask)
{
	std::string id;
	bool known = true;
	{
		std::lock_guard<std::mutex> g(mu_);
		id = activeId_;
		auto k = trackKnown_.find(id);
		known = k == trackKnown_.end() || k->second;
	}
	auto s = settings();
	const Camera *cam = s->findCamera(id);
	if (cam && cam->trackCmd != TrackCmd::Nenhum && !known) {
		// sem saber se a câmera rastreia: o primeiro aperto vai na direção segura
		bool r = setTracking("", false, ask);
		if (r)
			post("O estado do rastreamento desta câmera não era conhecido: foi enviado DESLIGAR. Aperte de novo para ligar.");
		return r;
	}
	return setTracking("", !trackingOn(""), ask);
}

bool Engine::setTracking(const std::string &cameraId, bool on, Ask ask)
{
	std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
	auto s = settings();
	std::string id, active;
	std::shared_ptr<ViscaClient> c;
	{
		std::lock_guard<std::mutex> g(mu_);
		active = activeId_;
		id = cameraId.empty() ? activeId_ : cameraId;
		auto it = clients_.find(id);
		if (it != clients_.end())
			c = it->second;
	}
	const Camera *cam = s->findCamera(id);
	if (!cam)
		return false;
	if (cam->trackCmd == TrackCmd::Nenhum) {
		post(cam->name + ": rastreamento por IA não configurado (Configurações › Câmeras › Testar recursos da câmera).");
		return false;
	}
	bool isActive = id == active;
	if (on && isActive && !passLiveGuard("ia", "ligar o rastreamento", ask))
		return false;
	if (cam->trackCmd != TrackCmd::Http && (!c || c->state() != LinkState::Conectado)) {
		post(cam->name + " sem conexão: o rastreamento não foi " + (on ? "ligado." : "desligado."));
		return false;
	}
	// o pedido manual (ou de cena) substitui a IA agendada desta câmera
	{
		std::lock_guard<std::mutex> g(trackMu_);
		trackAfter_.erase(id);
	}
	if (on && isActive) {
		// o operador estava movendo: o movimento dele termina ANTES de a câmera começar a se mover sozinha
		if (ctl_->movingAny())
			ctl_->stopAll("rastreamento");
		uiDx_ = uiDy_ = uiZoom_ = uiFocus_ = 0;
	}
	double now = monoNow();
	bool viaPage = cam->trackCmd == TrackCmd::Http;
	if (viaPage) {
		{
			std::lock_guard<std::mutex> g(trackMu_);
			httpJobs_.push_back({cam->ip,
					     on ? "/cgi-bin/ptzctrl.cgi?post_aimode&Single_Track" : "/cgi-bin/ptzctrl.cgi?post_aimode&Off",
					     cam->name, cam->httpPort, cam->id, on ? 1 : 0, true});
		}
		trackCv_.notify_all();
	} else {
		c->send(visca::tracking(cam->viscaAddress, cam->trackCmd, on));
	}
	{
		std::lock_guard<std::mutex> g(mu_);
		trackOn_[id] = on;
		trackKnown_[id] = true;
		trackCmdAt_[id] = now;
		// formato 54 com estado: o comando só vale como confirmado quando a leitura bater (reenvia uma vez)
		if (cam->trackCmd == TrackCmd::Visca54 && cam->trackStatus) {
			trackExpect_[id] = TrackExpect{on, now + 6, 0};
			statusNext_[id] = now + 1.6;
		} else {
			trackExpect_.erase(id);
		}
	}
	if (isActive)
		ctl_->setTracking(on, trackOffPacket(*cam), false);
	wakeLoop();
	{
		std::lock_guard<std::mutex> g(trackMu_);
		trackWake_ = true;
	}
	trackCv_.notify_all();
	if (viaPage) // o resultado só aparece quando a página responder (antes dizia "desligado" sem saber)
		post(std::string(on ? "Ligando" : "Desligando") + " o rastreamento por IA pela página da " + cam->name +
		     "...");
	else
		post(std::string("Rastreamento por IA ") + (on ? "ligado" : "desligado") +
		     (isActive ? "" : " (" + cam->name + ")") +
		     (on && isActive ? ". Mexer nas setas ou no controle desliga." : "."));
	return true;
}

void Engine::setProbing(const std::string &cameraId, bool on, std::shared_ptr<std::atomic<bool>> cancel)
{
	{
		std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
		std::lock_guard<std::mutex> g(mu_);
		std::string was = probing_;
		probing_ = on ? cameraId : std::string();
		probeCancel_ = on ? cancel : nullptr;
		// o teste liga e desliga a IA da câmera: no fim, o estado volta a ser lido (ou fica desconhecido)
		const std::string &id = on ? cameraId : was;
		if (!id.empty() && trackKnown_.count(id)) {
			trackKnown_[id] = false;
			trackExpect_.erase(id);
			statusNext_[id] = on ? monoNow() + 3600 : 0;
		}
	}
	syncControllerTracking();
	{
		std::lock_guard<std::mutex> g(trackMu_);
		trackWake_ = true;
	}
	trackCv_.notify_all();
}

// A página web respondeu: o movimento do operador volta a esperar o "desligar" dela (até 2 s).
void Engine::pageAnswered(const std::string &camId)
{
	bool was, isActive;
	{
		std::lock_guard<std::mutex> g(mu_);
		was = httpDown_.erase(camId) > 0;
		isActive = camId == activeId_;
	}
	if (was && isActive)
		ctl_->setOffHoldAllowed(true);
}

// Comandos e leituras pela página web da câmera (podem demorar: fora do ciclo de controle).
void Engine::runHttpJobs()
{
	std::deque<HttpJob> jobs;
	{
		std::lock_guard<std::mutex> g(trackMu_);
		jobs.swap(httpJobs_);
	}
	for (auto &j : jobs) {
		std::string body;
		if (j.kind == 2) { // leitura periódica: só vale se bater com um texto aprendido dos nossos comandos
			int code = http::get(j.ip, j.port, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &body);
			if (code != 200)
				continue;
			pageAnswered(j.camId);
			int state = -1;
			{
				std::lock_guard<std::mutex> g(trackMu_);
				auto &b = httpBodies_[j.camId];
				if (!b.on.empty() && body == b.on)
					state = 1;
				else if (!b.off.empty() && body == b.off)
					state = 0;
			}
			if (state < 0)
				continue;
			bool changed = false, isActive = false, wasKnown = true;
			Bytes off;
			{
				std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
				std::lock_guard<std::mutex> g(mu_);
				auto ct = trackCmdAt_.find(j.camId);
				if (ct != trackCmdAt_.end() && monoNow() - ct->second < 2.0)
					continue; // um comando nosso saiu enquanto a leitura estava no ar
				bool was = trackOn_.count(j.camId) && trackOn_[j.camId];
				auto k = trackKnown_.find(j.camId);
				wasKnown = k == trackKnown_.end() || k->second;
				changed = was != (state == 1) || !wasKnown;
				trackOn_[j.camId] = state == 1;
				trackKnown_[j.camId] = true;
				isActive = j.camId == activeId_;
			}
			if (changed && isActive)
				syncControllerTracking();
			if (changed && wasKnown)
				post("Rastreamento por IA " + std::string(state == 1 ? "ligado" : "desligado") + " na " + j.camName +
				     " (pelo controle remoto ou pela câmera).");
			continue;
		}
		int code = http::get(j.ip, j.port, j.path, 2000);
		bool ok = code == 200;
		bool isActive, firstFail = false;
		{
			std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
			std::lock_guard<std::mutex> g(mu_);
			isActive = j.camId == activeId_;
			if (!ok) {
				if (j.kind == 1) {
					trackOn_[j.camId] = false; // não ligou: o painel não pode mostrar "ligado"
				} else {
					trackKnown_[j.camId] = false; // pode ter continuado ligado
				}
				firstFail = httpDown_.insert(j.camId).second;
			}
		}
		if (!ok) {
			// o aviso sai na 1ª falha (ou quando o operador pediu): antes repetia a cada movimento
			if (firstFail || j.announce)
				post(j.camName +
				     (j.kind == 1 ? ": a página da câmera não respondeu; o rastreamento NÃO foi ligado."
						  : ": a página da câmera não respondeu; não dá para saber se o rastreamento desligou. "
						    "Os movimentos manuais continuam funcionando; se a câmera seguir alguém sozinha, "
						    "desligue pelo controle remoto."));
			if (isActive)
				syncControllerTracking(); // também libera o movimento: ele não espera mais pela página
		} else {
			pageAnswered(j.camId);
		}
		if (j.kind == 0 && isActive)
			ctl_->releaseHold(); // o movimento do operador esperava o "desligar"
		if (!ok)
			continue;
		// Confere o estado pela página e aprende o texto dela neste estado (a leitura periódica compara com ele).
		// "Resposta 200" só quer dizer que a página aceitou o pedido: ela só CONFIRMA quando o texto bate com o
		// estado pedido, e só DESMENTE quando os dois textos já são conhecidos, diferentes, e ela mostra o oposto.
		std::string b;
		int verdict = 0; // 1 = confirmado; 0 = sem como conferir; -1 = a página mostra o estado oposto
		// o teste de recursos provou que o texto da página muda com o estado (prova automática): basta conhecer o
		// texto do outro estado para desmentir
		bool showsState = false;
		{
			auto cs = settings();
			const Camera *pc = cs->findCamera(j.camId);
			showsState = pc && pc->trackStatus;
		}
		if (http::get(j.ip, j.port, "/cgi-bin/ptzctrl.cgi?get_aimode", 1500, &b) == 200) {
			std::lock_guard<std::mutex> g(trackMu_);
			auto &hb = httpBodies_[j.camId];
			std::string &mine = j.kind == 1 ? hb.on : hb.off;
			const std::string &other = j.kind == 1 ? hb.off : hb.on;
			bool bothKnown = !hb.on.empty() && !hb.off.empty() && hb.on != hb.off;
			if ((bothKnown || (showsState && !other.empty())) && b == other) {
				verdict = -1; // não aprende: o texto continua sendo o do outro estado
			} else {
				if (bothKnown && b == mine)
					verdict = 1;
				mine = b;
			}
		}
		bool firstDisobey = false;
		{
			std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
			std::lock_guard<std::mutex> g(mu_);
			if (verdict < 0) {
				if (j.kind == 1)
					trackOn_[j.camId] = false;
				else
					trackKnown_[j.camId] = false; // IA?: nenhum reforço de parada; o próximo movimento tenta de novo
				firstDisobey = httpDisobey_.insert(j.camId).second;
			} else if (verdict > 0) {
				httpDisobey_.erase(j.camId);
			}
		}
		if (verdict < 0) {
			if (isActive)
				syncControllerTracking();
			if (firstDisobey || j.announce) // uma vez (não a cada movimento)
				post(j.camName +
				     (j.kind == 1 ? ": a página aceitou o pedido, mas mostra o rastreamento DESLIGADO (não ligou)."
						  : ": a página aceitou o pedido, mas mostra o rastreamento AINDA LIGADO. Se a câmera "
						    "seguir alguém sozinha, desligue pelo controle remoto."));
		} else if (j.announce) {
			post("Rastreamento por IA " + std::string(j.kind == 1 ? "ligado" : "desligado") + " (" + j.camName +
			     (verdict > 0 ? ", confirmado pela página da câmera)" : ": a página aceitou o comando)") +
			     (j.kind == 1 && isActive ? ". Mexer nas setas ou no controle desliga." : "."));
		}
	}
}

// Thread "PTZ rastreamento": dorme enquanto nenhuma câmera tem rastreamento configurado.
//  - lê o estado (81 09 7E 11 54 FF) a cada 2 s, logo ao conectar e logo depois dos nossos comandos (confirmação);
//  - comandos e leituras pela página web (podem demorar: fora do ciclo de controle);
//  - "ligar depois do preset" (cenas): espera a câmera parar, revê no ar e operador, e só então liga.
void Engine::trackLoop()
{
	perf::ThreadScope ts("PTZ rastreamento");
	while (running_) {
		auto s = settings();
		double now = monoNow();
		double wake = now + 3600.0;
		{
			std::lock_guard<std::mutex> g(mu_);
			for (auto &c : s->cameras) {
				if (c.trackCmd == TrackCmd::Visca54 && c.trackStatus) {
					auto n = statusNext_.find(c.id);
					wake = std::min(wake, n == statusNext_.end() ? now : n->second);
				}
			}
		}
		std::map<std::string, TrackAfter> afters;
		{
			std::unique_lock<std::mutex> lk(trackMu_);
			for (auto &c : s->cameras)
				if (c.trackCmd == TrackCmd::Http) {
					auto &b = httpBodies_[c.id];
					if (!b.on.empty() && !b.off.empty() && b.on != b.off)
						wake = std::min(wake, b.nextRead);
				}
			if (!trackAfter_.empty())
				wake = std::min(wake, now + 0.25);
			double wait = std::max(0.0, wake - now);
			if (httpJobs_.empty() && !trackWake_ && wait > 0)
				trackCv_.wait_for(lk, std::chrono::microseconds((long long)(wait * 1e6)),
						  [&] { return !running_ || !httpJobs_.empty() || trackWake_; });
			trackWake_ = false;
			afters = trackAfter_;
			// leituras periódicas da página web (só das câmeras cujos textos ligado/desligado já conhecemos)
			now = monoNow();
			for (auto &c : s->cameras) {
				if (c.trackCmd != TrackCmd::Http)
					continue;
				auto &b = httpBodies_[c.id];
				if (b.on.empty() || b.off.empty() || b.on == b.off || now < b.nextRead)
					continue;
				b.nextRead = now + 5.0;
				httpJobs_.push_back({c.ip, "", c.name, c.httpPort, c.id, 2});
			}
		}
		if (!running_)
			break;
		runHttpJobs();
		now = monoNow();
		// ligar o rastreamento quando a câmera chegar ao preset da cena
		for (auto &kv : afters) {
			const Camera *cam = s->findCamera(kv.first);
			std::shared_ptr<ViscaClient> c;
			{
				std::lock_guard<std::mutex> g(mu_);
				auto it = clients_.find(kv.first);
				if (it != clients_.end())
					c = it->second;
			}
			bool done = !cam || !c;
			bool fire = false;
			std::string giveUp;
			TrackAfter t = kv.second;
			if (!done && cam->positionInquiry && c->state() == LinkState::Conectado) {
				Response r;
				int p = 0, q = 0;
				auto acc = [](const Bytes &b) {
					int x, y;
					return visca::tryReadPanTiltPosition(b, x, y);
				};
				if (c->inquire(visca::panTiltPositionInquiry(cam->viscaAddress), 500, r, acc) &&
				    visca::tryReadPanTiltPosition(r.payload, p, q)) {
					now = monoNow();
					// "parada" = posição igual (±2 unidades) por 0,6 s
					if (!t.havePos || std::abs(p - t.pan) > 2 || std::abs(q - t.tilt) > 2) {
						t.havePos = true;
						t.pan = p;
						t.tilt = q;
						t.lastChange = now;
					} else if (now - t.lastChange >= 0.6 && now - t.start >= 0.5) {
						fire = true;
					}
				}
				if (!fire && now - t.start > 60) {
					done = true;
					giveUp = "a câmera não parou de se mover em 60 s";
				}
			} else if (!done) {
				fire = now - t.start >= 3.0;
			}
			{
				std::lock_guard<std::mutex> g(trackMu_);
				auto it = trackAfter_.find(kv.first);
				if (it == trackAfter_.end())
					continue; // cancelado (Parar, operador, outro preset, IA desligada)
				if (done || fire)
					trackAfter_.erase(it);
				else
					it->second = t;
			}
			if (!giveUp.empty())
				post(cam->name + ": a IA da cena NÃO foi ligada: " + giveUp + ".");
			if (!fire)
				continue;
			// revalida na hora de ligar: o pedido foi feito com a câmera fora do ar, mas o mundo pode ter mudado
			bool live, unknown, isActive;
			{
				std::lock_guard<std::mutex> g(mu_);
				live = live_.count(kv.first) > 0;
				unknown = !live && unknown_.count(kv.first) > 0;
				isActive = kv.first == activeId_;
			}
			if ((live || unknown) && s->liveGuard != LiveGuard::Permitir && !t.allowLive) {
				post(cam->name + ": a IA da cena NÃO foi ligada: a câmera " +
				     (live ? "entrou no ar" : "pode estar no ar (sem \"Fonte no OBS\")") +
				     ". Se quiser, ligue pelo botão IA (ele pede confirmação).");
				continue;
			}
			if (isActive && ctl_->movingAny()) {
				post(cam->name + ": a IA da cena NÃO foi ligada: você está movendo a câmera.");
				continue;
			}
			setTracking(kv.first, true, Ask::Agendada);
		}
		// estado lido da câmera (controle remoto F3/F4, página da câmera) e confirmação dos nossos comandos
		now = monoNow();
		for (auto &cam : s->cameras) {
			if (cam.trackCmd != TrackCmd::Visca54 || !cam.trackStatus)
				continue;
			std::shared_ptr<ViscaClient> c;
			double cmdAt = 0;
			bool due = false;
			{
				std::lock_guard<std::mutex> g(mu_);
				auto n = statusNext_.find(cam.id);
				due = n == statusNext_.end() || now >= n->second;
				auto it = clients_.find(cam.id);
				if (it != clients_.end())
					c = it->second;
				auto ct = trackCmdAt_.find(cam.id);
				if (ct != trackCmdAt_.end())
					cmdAt = ct->second;
				if (due) {
					if (!c || c->state() != LinkState::Conectado)
						statusNext_[cam.id] = now + 2.0; // a volta da conexão pede a leitura na hora
					else if (now - cmdAt < 1.5)
						statusNext_[cam.id] = cmdAt + 1.6;
				}
			}
			if (!due || !c || c->state() != LinkState::Conectado || now - cmdAt < 1.5)
				continue;
			Response r;
			bool on = false;
			auto acc = [](const Bytes &b) {
				bool x;
				return visca::tryReadTracking(b, x);
			};
			bool read = c->inquire(visca::trackingInquiry(cam.viscaAddress), 600, r, acc) &&
				    visca::tryReadTracking(r.payload, on);
			double after = monoNow();
			if (!read) {
				int fails;
				{
					std::lock_guard<std::mutex> g(mu_);
					fails = ++statusFails_[cam.id];
					// câmera que não informa o estado: lê bem menos (a leitura segura as outras consultas)
					statusNext_[cam.id] = after + (fails >= 3 ? 30.0 : 2.0);
				}
				if (fails == 3)
					post(cam.name + " não informa o estado do rastreamento: o botão IA pode não acompanhar o controle "
							"remoto (leitura a cada 30 s).");
				continue;
			}
			bool resend = false, notConfirmed = false, external = false, found = false, apply = false, isActive = false;
			bool expectOn = false;
			{
				std::lock_guard<std::recursive_mutex> tg(trackSetMu_);
				std::lock_guard<std::mutex> g(mu_);
				statusFails_[cam.id] = 0;
				statusNext_[cam.id] = after + 2.0;
				auto ct = trackCmdAt_.find(cam.id);
				if (ct != trackCmdAt_.end() && after - ct->second < 1.5)
					continue; // um comando nosso saiu enquanto a pergunta estava no ar
				bool was = trackOn_.count(cam.id) && trackOn_[cam.id];
				auto k = trackKnown_.find(cam.id);
				bool wasKnown = k == trackKnown_.end() || k->second;
				isActive = cam.id == activeId_;
				auto ex = trackExpect_.find(cam.id);
				if (ex != trackExpect_.end() && after < ex->second.until) {
					expectOn = ex->second.on;
					if (on == ex->second.on) {
						trackExpect_.erase(ex); // confirmado pela câmera
					} else if (ex->second.resends < 1 && !ex->second.on) {
						// o "desligar" pode ter se perdido: manda de novo (só o desligar: religar sozinho a IA que
						// alguém desligou pelo controle remoto moveria a câmera sem ninguém pedir)
						ex->second.resends++;
						resend = true;
						trackCmdAt_[cam.id] = after;
						statusNext_[cam.id] = after + 1.6;
					} else {
						trackExpect_.erase(ex);
						notConfirmed = true;
						apply = true;
					}
				} else {
					if (ex != trackExpect_.end())
						trackExpect_.erase(ex);
					apply = true;
					external = wasKnown && was != on;
					found = !wasKnown && on;
				}
				if (apply) {
					apply = was != on || !wasKnown;
					trackOn_[cam.id] = on;
					trackKnown_[cam.id] = true;
				}
			}
			if (resend) {
				c->send(visca::tracking(cam.viscaAddress, cam.trackCmd, expectOn));
				continue;
			}
			if (apply && isActive)
				syncControllerTracking();
			if (notConfirmed)
				post(cam.name + ": a câmera não confirmou o comando do rastreamento; nela ele está " +
				     (on ? "LIGADO." : "desligado."));
			else if (external)
				post("Rastreamento por IA " + std::string(on ? "ligado" : "desligado") + " na " + cam.name +
				     " (pelo controle remoto ou pela câmera).");
			else if (found)
				post(cam.name + ": o rastreamento por IA está ligado na câmera.");
		}
	}
}

} // namespace ptz
