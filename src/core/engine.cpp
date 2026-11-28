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
			if (active)
				ctl_->onResponse(r, monoNow());
		},
		[this, id](LinkState st, const std::string &) {
			bool active;
			std::string name;
			{
				std::lock_guard<std::mutex> g(mu_);
				active = id == activeId_;
				if (auto cam = settings_->findCamera(id))
					name = cam->name;
			}
			if (!active)
				return;
			if (st == LinkState::Desconectado) {
				ctl_->safetyStop("comunicação com a câmera perdida");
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
	if (oldActive != activeId_ || activeChangedLink)
		ctl_->stopAll("troca de câmera"); // ainda vai para a câmera antiga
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
	wakeLoop();
	if (oldActive != activeId_ || activeChangedLink) {
		brightness_ = -1;
		expCompOn_ = false;
		zoomMax_ = visca::kDefaultZoomTeleMax;
		brightAsked_ = false;
	}
}

void Engine::setActiveCamera(const std::string &id)
{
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
	std::lock_guard<std::mutex> g(mu_);
	for (auto &c : settings_->cameras) {
		CameraLink l;
		l.id = c.id;
		auto it = clients_.find(c.id);
		if (it != clients_.end())
			l.link = it->second->state();
		l.live = live_.count(c.id) > 0;
		out.push_back(l);
	}
	return out;
}

void Engine::cycleCamera(int dir)
{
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
	uiDx_ = dx;
	uiDy_ = dy;
	if (dx || dy)
		ctl_->requestUiControl();
	wakeLoop();
}

void Engine::setUiZoom(int dir)
{
	uiZoom_ = dir > 0 ? 1 : dir < 0 ? -1 : 0;
	if (dir)
		ctl_->requestUiControl();
	wakeLoop();
}

void Engine::setUiFocus(int dir)
{
	ctl_->setUiFocus(dir);
	wakeLoop();
}

void Engine::uiRecallPreset(int slot)
{
	if (ctl_->recallPreset(slot, monoNow())) {
		requestZoomRead(6);
		wakeLoop();
		post("Preset " + std::to_string(slot) + " acionado");
	}
}

void Engine::uiSavePreset(int slot)
{
	wakeLoop();
	if (ctl_->savePreset(slot, monoNow()))
		post("Preset " + std::to_string(slot) + " gravado na câmera");
}

void Engine::uiHome()
{
	ctl_->home(monoNow());
	requestZoomRead(6);
	wakeLoop();
	post("Indo para a posição inicial (Home)");
}

void Engine::uiStop()
{
	uiDx_ = uiDy_ = uiZoom_ = 0;
	ctl_->stopAll("parar");
	wakeLoop();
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
	if (autoFocusOn_) {
		// o foco de um toque só vale com o foco manual
		sendActive(visca::autoFocus(cam->viscaAddress, false));
		autoFocusOn_ = false;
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
			if (!brightAsked_) {
				brightAsked_ = true;
				post("Lendo o brilho atual da câmera...");
			}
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

void Engine::recallPresetOn(const std::string &cameraId, int slot)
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
	if (cameraId == active || cameraId.empty()) {
		uiRecallPreset(slot);
		return;
	}
	if (c)
		c->send(visca::presetRecall(addr, slot));
}

void Engine::setLiveCameras(const std::set<std::string> &ids)
{
	std::lock_guard<std::mutex> g(mu_);
	live_ = ids;
}

void Engine::handleAction(Action a, int prm)
{
	switch (a) {
	case Action::Parar:
		ctl_->stopAll("botão parar");
		post("Movimentos parados");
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
		autoFocus(!autoFocusOn_);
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
	st.waitingNeutral = ctl_->waitingNeutral();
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
		bool ok = s->joystickEnabled && joy_->poll(snap_);
		if (ok) {
			if (!joyWasConnected_) {
				rest_.reset();
				router_.reset();
				std::string n = joy_->name();
				{
					std::lock_guard<std::mutex> g(viewMu_);
					joyName_ = n;
				}
				joyConnected_ = true;
				post("Controle conectado: " + n);
			}
			rest_.offer(snap_.axes, now);
			const auto &watch = (rest_.ready && viewWanted) ? watchedAll_ : watched_;
			InterpretedInput in = interp::interpret(snap_, s->axisMap, rest_.rest, watch);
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
				post("Um gatilho parecia apertado quando o controle conectou; o repouso anterior foi mantido.");
			}
		} else {
			if (joyWasConnected_) {
				ctl_->setAnalog(Source::Fisico, 0, 0, 0, now);
				router_.reset();
				if (ctl_->moving())
					ctl_->safetyStop("controle desconectado");
				joyConnected_ = false;
				{
					std::lock_guard<std::mutex> g(viewMu_);
					joyName_.clear();
					view_.connected = false;
					view_.name.clear();
					view_.pressed.clear();
				}
				post("Controle desconectado");
			}
		}
		joyWasConnected_ = ok;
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
		int ux = uiDx_.load(), uy = uiDy_.load(), uz = uiZoom_.load();
		ctl_->setDigital(pan, tilt, zoom, focus);
		ctl_->setTriggerZoom(router_.heldZoomAnalog);
		ctl_->setAnalog(Source::Tela, ux, uy, uz, now);

		imageHold(true, router_.heldBright, now);
		imageHold(false, router_.heldExposure, now);

		bool live;
		{
			std::lock_guard<std::mutex> g(mu_);
			live = live_.count(activeId_) > 0;
		}
		ctl_->setLiveFactor(live && s->liveLimitSpeed ? s->liveSpeedPercent / 100.0 : 1.0);

		ctl_->tick(dt, now);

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

		bool busy = ctl_->needsFastTick() || joyActive || ux || uy || uz || pan || tilt || zoom || focus ||
			    router_.heldBright || router_.heldExposure || router_.holdingAction != Action::Nenhuma;
		double period = busy ? 0.010 : (ok ? 0.016 : 0.100);
		auto deadline = std::chrono::steady_clock::now() +
				std::chrono::microseconds((long long)((now + period - monoNow()) * 1e6));
		std::unique_lock<std::mutex> lk(wakeMu_);
		wakeCv_.wait_until(lk, deadline, [&] { return wakeFlag_ || !running_; });
		wakeFlag_ = false;
	}
	joy_->shutdown();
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
		if (needBrightRead_.exchange(false)) {
			Response r;
			int v = 0;
			if (c->inquire(visca::brightnessInquiry(cam->viscaAddress), 500, r, visca::isValueReply) &&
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
		if (c->inquire(visca::zoomPositionInquiry(cam->viscaAddress), 400, r, visca::isValueReply) &&
		    r.kind == ResponseKind::Inquerito && visca::tryReadZoomPosition(r.payload, pos)) {
			zoomFails_ = 0;
			if (pos > zoomMax_)
				zoomMax_ = pos;
			ctl_->setZoomFraction(std::max(0.0, std::min(1.0, pos / (double)zoomMax_)));
		} else if (++zoomFails_ >= 3) {
			ctl_->setZoomFraction(-1);
		}
	}
}

} // namespace ptz
