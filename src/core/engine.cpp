// PTZ Studio OBS - motor
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "engine.hpp"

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
	for (auto &c : toDrop)
		c->disconnect();
	toDrop.clear();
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
	ctl_->setMotion(ns->motion);
	if (auto cam = ns->activeCamera())
		ctl_->setCamera(*cam);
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
}

void Engine::setUiZoom(int dir)
{
	uiZoom_ = dir > 0 ? 1 : dir < 0 ? -1 : 0;
	if (dir)
		ctl_->requestUiControl();
}

void Engine::setUiFocus(int dir)
{
	ctl_->setUiFocus(dir);
}

void Engine::uiRecallPreset(int slot)
{
	if (ctl_->recallPreset(slot, monoNow())) {
		fastZoomUntil_ = monoNow() + 6;
		post("Preset " + std::to_string(slot) + " acionado");
	}
}

void Engine::uiSavePreset(int slot)
{
	if (ctl_->savePreset(slot, monoNow()))
		post("Preset " + std::to_string(slot) + " gravado na câmera");
}

void Engine::uiHome()
{
	ctl_->home(monoNow());
	fastZoomUntil_ = monoNow() + 6;
	post("Indo para a posição inicial (Home)");
}

void Engine::uiStop()
{
	uiDx_ = uiDy_ = uiZoom_ = 0;
	ctl_->stopAll("parar");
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
	{
		std::lock_guard<std::mutex> g(viewMu_);
		st.joystickConnected = view_.connected;
		st.joystickName = view_.name;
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
	std::lock_guard<std::mutex> g(viewMu_);
	return view_;
}

std::vector<std::string> Engine::joystickDevices() const
{
	std::lock_guard<std::mutex> g(viewMu_);
	return devices_;
}

// ---------------------------------------------------------------- threads

void Engine::loop()
{
	joy_ = createJoystick();
	joy_->setWindow(hwnd_);
	double last = monoNow();
	double lastDevList = -100;
	std::string preferred;
	while (running_) {
		double now = monoNow();
		double dt = std::max(0.001, std::min(0.1, now - last));
		last = now;
		auto s = settings();

		if (s->joystickName != preferred) {
			preferred = s->joystickName;
			joy_->setPreferred(preferred);
		}

		InputSnapshot snap;
		bool ok = s->joystickEnabled && joy_->poll(snap);
		if (ok) {
			if (!joyWasConnected_) {
				rest_.reset();
				router_.reset();
				post("Controle conectado: " + joy_->name());
			}
			rest_.offer(snap.axes, now);
			std::vector<int> watched;
			for (auto &b : s->bindings) {
				if (b.button >= 2000)
					watched.push_back(b.button);
				if (b.modifier >= 2000)
					watched.push_back(b.modifier);
			}
			// para a tela de mapeamento: todos os eixos nos dois sentidos
			std::vector<int> all = watched;
			for (int i = 0; i < 8; i++) {
				all.push_back(vbtn::axisPlus(i));
				all.push_back(vbtn::axisMinus(i));
			}
			InterpretedInput in = interp::interpret(snap, s->axisMap, rest_.rest, rest_.ready ? all : watched);
			std::set<int> forView = in.pressed;
			if (!rest_.ready) {
				// até o repouso ser gravado, nenhum "botão de eixo" dispara
				for (auto it = in.pressed.begin(); it != in.pressed.end();)
					it = *it >= 2000 ? in.pressed.erase(it) : std::next(it);
				in.analog.clear();
			}
			router_.update(in.pressed, s->bindings, now, &in.analog, s->holdMs);
			ctl_->setAnalog(Source::Fisico, in.x, in.y, in.z, now);
			{
				std::lock_guard<std::mutex> g(viewMu_);
				view_.connected = true;
				view_.name = joy_->name();
				view_.axes = snap.axes;
				view_.rest = rest_.rest;
				view_.pressed = forView;
				view_.buttonCount = (int)snap.buttons.size();
			}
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
				post("Controle desconectado");
			}
			std::lock_guard<std::mutex> g(viewMu_);
			view_.connected = false;
			view_.name.clear();
			view_.pressed.clear();
		}
		joyWasConnected_ = ok;
		if (now - lastDevList > 3) {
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
		ctl_->setDigital(pan, tilt, zoom, focus);
		ctl_->setTriggerZoom(router_.heldZoomAnalog);
		ctl_->setAnalog(Source::Tela, uiDx_.load(), uiDy_.load(), uiZoom_.load(), now);

		imageHold(true, router_.heldBright, now);
		imageHold(false, router_.heldExposure, now);

		bool live;
		{
			std::lock_guard<std::mutex> g(mu_);
			live = live_.count(activeId_) > 0;
		}
		ctl_->setLiveFactor(live && s->liveLimitSpeed ? s->liveSpeedPercent / 100.0 : 1.0);

		ctl_->tick(dt, now);
		if (ctl_->sentZoom() != 0)
			fastZoomUntil_ = now + 2;

		double next = now + 0.010;
		double wait = next - monoNow();
		if (wait > 0)
			std::this_thread::sleep_for(std::chrono::microseconds((long long)(wait * 1e6)));
	}
	joy_->shutdown();
}

void Engine::guardianLoop()
{
	while (running_) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		try {
			ctl_->guardianCheck(monoNow(), 500);
		} catch (...) {
		}
	}
}

void Engine::workerLoop()
{
	double nextZoom = 0;
	while (running_) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		auto c = activeClient();
		auto s = settings();
		auto cam = s->activeCamera();
		if (!c || !cam || c->state() != LinkState::Conectado)
			continue;
		double now = monoNow();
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
		}
		if (now < nextZoom)
			continue;
		nextZoom = now + (now < fastZoomUntil_.load() ? 0.15 : 0.6);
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
