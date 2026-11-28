// PTZ Studio OBS - estado do plug-in
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "plugin-state.hpp"
#include "config-store.hpp"

#include "../core/perf.hpp"

#include <QElapsedTimer>
#include <QStringList>

#include <obs.h>
#include <plugin-support.h>

#include <algorithm>
#include <set>

namespace ptz {

static PluginState *g_state = nullptr;

// Fonte renomeada no OBS (sinal global "source_rename", pode vir de qualquer thread):
// a câmera que usava o nome antigo passa a usar o novo, na thread da tela.
static void sourceRenameCb(void *data, calldata_t *cd)
{
	const char *nn = calldata_string(cd, "new_name");
	const char *pn = calldata_string(cd, "prev_name");
	if (!nn || !pn)
		return;
	QString to = QString::fromUtf8(nn), from = QString::fromUtf8(pn);
	auto *self = static_cast<PluginState *>(data);
	QMetaObject::invokeMethod(self, [self, from, to] { self->onSourceRenamed(from, to); }, Qt::QueuedConnection);
}

PluginState &PluginState::get()
{
	if (!g_state)
		g_state = new PluginState();
	return *g_state;
}

void PluginState::destroy()
{
	delete g_state;
	g_state = nullptr;
}

PluginState::PluginState() : engine_(std::make_unique<Engine>())
{
	saveTimer_.setSingleShot(true);
	saveTimer_.setInterval(2000); // junta várias mudanças seguidas (ex.: arrastar a velocidade) numa gravação só
	connect(&saveTimer_, &QTimer::timeout, this, &PluginState::saveNow);
	// Verificação de reserva (1 vez por segundo) do "no ar" e da câmera trocada pelo controle.
	// O caso principal (troca de cena/transição) é tratado na hora pelos eventos do OBS (refreshLive).
	pollTimer_.setInterval(1000);
	connect(&pollTimer_, &QTimer::timeout, this, &PluginState::poll);
}

void PluginState::load(const QString &configPath)
{
	path_ = configPath;
	QString warn;
	settings_ = loadSettingsFile(path_, &warn);
	if (!warn.isEmpty())
		obs_log(LOG_WARNING, "%s", warn.toUtf8().constData());
}

void PluginState::start(void *mainWindowHandle)
{
	if (started_)
		return;
	started_ = true;
	engine_->start(settings_, mainWindowHandle);
	liveSent_ = false;
	refreshLive(); // o motor já começa sabendo quais câmeras estão no ar (ou sem saber)
	pollTimer_.start();
	if (signal_handler_t *sh = obs_get_signal_handler()) {
		signal_handler_connect(sh, "source_rename", sourceRenameCb, this);
		renameHooked_ = true;
	}
	obs_log(LOG_INFO, "motor iniciado (%d câmera(s))", (int)settings_.cameras.size());
}

void PluginState::shutdown()
{
	pollTimer_.stop();
	if (renameHooked_) {
		if (signal_handler_t *sh = obs_get_signal_handler())
			signal_handler_disconnect(sh, "source_rename", sourceRenameCb, this);
		renameHooked_ = false;
	}
	{
		std::lock_guard<std::mutex> g(tasksMu_);
		for (auto &w : cancels_)
			if (auto c = w.lock())
				c->store(true); // teste de recursos em andamento: para logo
	}
	joinBackground(); // busca/teste de câmera em andamento termina antes (no máximo alguns segundos)
	if (saveTimer_.isActive()) {
		saveTimer_.stop();
		saveNow();
	}
	if (writer_.joinable())
		writer_.join(); // termina a gravação em andamento antes de o OBS fechar
	if (started_) {
		engine_->stop();
		started_ = false;
		std::string rep = engine_->perfReport();
		obs_log(LOG_INFO, "desempenho do PTZ Studio nesta sessão:\n%s", rep.c_str());
	}
}

void PluginState::apply(const Settings &in)
{
	// O controle e os atalhos também mudam a velocidade e a câmera ativa. Se quem chamou não mexeu nesses
	// campos (valor igual ao que a tela conhecia), vale o valor atual do motor: nada é desfeito sem querer.
	Settings base = settings_;
	syncFromEngine();
	Settings s = in;
	if (s.motion.panTiltSpeedPercent == base.motion.panTiltSpeedPercent)
		s.motion.panTiltSpeedPercent = settings_.motion.panTiltSpeedPercent;
	if (s.motion.zoomSpeedPercent == base.motion.zoomSpeedPercent)
		s.motion.zoomSpeedPercent = settings_.motion.zoomSpeedPercent;
	if (s.activeCameraId == base.activeCameraId && s.findCamera(settings_.activeCameraId))
		s.activeCameraId = settings_.activeCameraId;
	settings_ = s;
	settings_.normalize();
	engine_->applySettings(settings_);
	saveTimer_.start();
	if (started_) {
		lastLive_.clear(); // fonte de vídeo da câmera pode ter mudado
		liveSent_ = false;
		refreshLive();
	}
	emit settingsChanged();
}

// O arquivo é montado aqui (rápido) e gravado no disco numa thread à parte:
// a tela do OBS nunca espera o disco, mesmo durante a transmissão.
void PluginState::saveNow()
{
	if (path_.isEmpty())
		return;
	QByteArray data = settingsBytes(settings_);
	{
		std::lock_guard<std::mutex> g(writeMu_);
		pending_ = data;
		hasPending_ = true;
		if (writerBusy_)
			return; // a thread que já está gravando pega esta versão em seguida
		writerBusy_ = true;
	}
	if (writer_.joinable())
		writer_.join(); // a anterior já terminou (writerBusy_ estava falso)
	QString path = path_;
	writer_ = std::thread([this, path] {
		perf::ThreadScope ts("PTZ gravação");
		for (;;) {
			QByteArray d;
			{
				std::lock_guard<std::mutex> g(writeMu_);
				if (!hasPending_) {
					writerBusy_ = false;
					return;
				}
				d = pending_;
				hasPending_ = false;
			}
			QString err;
			if (!writeSettingsBytes(d, path, &err))
				obs_log(LOG_WARNING, "não foi possível gravar as configurações: %s", err.toUtf8().constData());
		}
	});
}

const Settings &PluginState::settings()
{
	if (syncFromEngine())
		QTimer::singleShot(0, this, [this] { emit settingsChanged(); });
	return settings_;
}

// Velocidade ou câmera ativa mudadas pelo controle/atalho: copia do motor e agenda a gravação.
bool PluginState::syncFromEngine()
{
	if (!started_ || !engine_->takeSettingsDirty())
		return false;
	settings_ = *engine_->settings();
	saveTimer_.start();
	return true;
}

void PluginState::poll()
{
	QElapsedTimer cost;
	cost.start();
	if (syncFromEngine())
		emit settingsChanged();
	refreshLive();
	perf::addUiSeconds(cost.nsecsElapsed() / 1e9);
}

LiveState PluginState::cameraLiveState(const std::string &cameraId) const
{
	const Camera *c = settings_.findCamera(cameraId);
	if (!c || c->obsSource.empty())
		return LiveState::Desconhecido;
	obs_source_t *src = obs_get_source_by_name(c->obsSource.c_str());
	if (!src)
		return LiveState::Desconhecido; // fonte apagada ou renomeada sem o plug-in saber
	bool live = obs_source_active(src);
	obs_source_release(src);
	return live ? LiveState::NoAr : LiveState::Fora;
}

// Quais câmeras estão no ar (fonte visível no Programa). Chamado nos eventos de cena/transição do OBS
// e pela verificação de reserva de 1 s; só avisa o motor quando algo muda.
void PluginState::refreshLive()
{
	std::set<std::string> live, unknown;
	std::map<std::string, LiveState> states;
	QStringList warn;
	std::set<std::string> previewCams; // câmeras com preset automático na Prévia
	if (settings_.scenePresetsEnabled)
		for (auto &sp : settings_.scenePresets)
			if (sp.onPreview)
				previewCams.insert(sp.cameraId);
	for (auto &c : settings_.cameras) {
		LiveState st = cameraLiveState(c.id);
		states[c.id] = st;
		if (st == LiveState::NoAr)
			live.insert(c.id);
		if (st != LiveState::Desconhecido)
			continue;
		unknown.insert(c.id); // sem saber se está no ar: o motor pede confirmação como se estivesse
		if (!c.obsSource.empty())
			warn << QString("A fonte \"%1\" da câmera %2 não existe no OBS.").arg(qs(c.obsSource), qs(c.name));
		else if (previewCams.count(c.id))
			warn << QString("%1: escolha a \"Fonte no OBS\" (sem ela, os presets na Prévia ficam bloqueados).")
					.arg(qs(c.name));
	}
	QString w = warn.join('\n');
	if (w != sourceWarning_) {
		sourceWarning_ = w;
		if (!w.isEmpty())
			obs_log(LOG_WARNING, "%s", w.toUtf8().constData());
	}
	if (live != lastLive_ || unknown != lastUnknown_ || !liveSent_) {
		lastLive_ = live;
		lastUnknown_ = unknown;
		liveSent_ = true;
		engine_->setLiveCameras(live, unknown);
	}
	retryPendingScenes(states);
}

// Presets de cena que esperavam a câmera sair do ar: enviados quando ela sai, se a cena ainda estiver na Prévia.
void PluginState::retryPendingScenes(const std::map<std::string, LiveState> &states)
{
	if (pendingScenes_.empty())
		return;
	std::string cur = previewScene_ ? ss(previewScene_()) : std::string();
	for (auto it = pendingScenes_.begin(); it != pendingScenes_.end();) {
		auto st = states.find(it->action.cameraId);
		LiveState ls = st == states.end() ? LiveState::Desconhecido : st->second;
		if (it->scene != cur || ls == LiveState::Desconhecido) {
			it = pendingScenes_.erase(it); // a Prévia mudou: este preset não vale mais
			continue;
		}
		if (ls == LiveState::Fora) {
			const Camera *cam = settings_.findCamera(it->action.cameraId);
			runSceneAction(it->action);
			engine_->notify("Cena \"" + it->scene + "\": " + (cam ? cam->name : std::string("câmera")) +
					" saiu do ar; " + describeSceneAction(it->action) + " enviado.");
			obs_log(LOG_INFO, "cena \"%s\": %s (depois de a câmera sair do ar)", it->scene.c_str(),
				describeSceneAction(it->action).c_str());
			it = pendingScenes_.erase(it);
			continue;
		}
		++it;
	}
}

void PluginState::onSceneChanged(bool preview, const QString &sceneName, bool studioMode)
{
	if (!settings_.scenePresetsEnabled || sceneName.isEmpty())
		return;
	std::string name = ss(sceneName);
	if (preview) {
		// outra cena entrou na Prévia: presets que esperavam pela anterior não valem mais
		for (auto it = pendingScenes_.begin(); it != pendingScenes_.end();)
			it = it->scene != name ? pendingScenes_.erase(it) : std::next(it);
	}
	for (auto &sp0 : settings_.scenePresets) {
		if (sp0.scene != name)
			continue;
		// "Prévia" só existe no Modo Estúdio; fora dele vale a troca do Programa.
		bool wantPreview = sp0.onPreview && studioMode;
		if (wantPreview != preview)
			continue;
		ScenePreset sp = sp0;
		if (sp.tracking == 2) {
			// desligar a IA é a direção segura: vai na hora, com a câmera no ar ou sem saber se está
			engine_->setTracking(sp.cameraId, false, Engine::Ask::Cena);
			obs_log(LOG_INFO, "cena \"%s\": desligar o rastreamento", name.c_str());
			sp.tracking = 0;
			if (sp.slot < 0)
				continue;
		}
		if (preview) {
			const Camera *cam = settings_.findCamera(sp.cameraId);
			std::string camName = cam ? cam->name : std::string("câmera");
			LiveState ls = cameraLiveState(sp.cameraId);
			if (ls == LiveState::NoAr) {
				// a câmera desta cena está no ar agora: mover mostraria o movimento na transmissão
				bool queued = false;
				for (auto &p : pendingScenes_)
					if (p.scene == name && p.action.cameraId == sp.cameraId) {
						p.action = sp;
						queued = true;
					}
				if (!queued)
					pendingScenes_.push_back(PendingScene{name, sp});
				engine_->notify("Cena \"" + name + "\": " + camName + " está no ar; " + describeSceneAction(sp) +
						" vai quando ela sair do ar.");
				continue;
			}
			if (ls == LiveState::Desconhecido) {
				// sem saber se a câmera está no ar, não arrisca mover a imagem da transmissão
				engine_->notify("Cena \"" + name + "\": " + describeSceneAction(sp) +
						" NÃO enviado. Escolha a \"Fonte no OBS\" de " + camName +
						" (Configurações › Câmeras) para o plug-in saber quando ela está no ar.");
				obs_log(LOG_WARNING, "cena \"%s\": %s bloqueado (fonte da câmera desconhecida)", name.c_str(),
					describeSceneAction(sp).c_str());
				continue;
			}
		}
		// no Programa a cena foi configurada para mover a câmera no ar: a IA depois do preset pode ligar no ar
		runSceneAction(sp, !preview);
		obs_log(LOG_INFO, "cena \"%s\": %s", name.c_str(), describeSceneAction(sp).c_str());
	}
}

// Preset e/ou rastreamento por IA de uma cena. "Desligar" vem antes do preset; "ligar" vem depois de a
// câmera chegar ao preset (ou na hora, se a cena não tem preset).
void PluginState::runSceneAction(const ScenePreset &sp, bool onProgram)
{
	if (sp.tracking == 2)
		engine_->setTracking(sp.cameraId, false, Engine::Ask::Cena);
	if (sp.slot >= 0)
		engine_->recallPresetOn(sp.cameraId, sp.slot, sp.tracking == 1, onProgram);
	else if (sp.tracking == 1)
		engine_->setTracking(sp.cameraId, true, Engine::Ask::Cena);
}

std::string PluginState::describeSceneAction(const ScenePreset &sp)
{
	std::string t = sp.tracking == 1 ? "ligar o rastreamento" : sp.tracking == 2 ? "desligar o rastreamento" : "";
	if (sp.slot < 0)
		return t.empty() ? std::string("nada") : t;
	std::string p = "o preset " + std::to_string(sp.slot);
	return t.empty() ? p : p + " (e " + t + ")";
}

std::shared_ptr<std::atomic<bool>> PluginState::newCancelToken()
{
	auto t = std::make_shared<std::atomic<bool>>(false);
	std::lock_guard<std::mutex> g(tasksMu_);
	cancels_.erase(std::remove_if(cancels_.begin(), cancels_.end(), [](const auto &w) { return w.expired(); }),
		       cancels_.end());
	cancels_.push_back(t);
	return t;
}

void PluginState::onSourceRenamed(const QString &from, const QString &to)
{
	std::string f = ss(from), t = ss(to);
	if (f.empty() || f == t)
		return;
	Settings s = settings();
	std::vector<std::string> names;
	for (auto &c : s.cameras)
		if (c.obsSource == f) {
			c.obsSource = t;
			names.push_back(c.name);
		}
	if (names.empty())
		return;
	apply(s);
	for (auto &n : names)
		engine_->notify("Fonte renomeada no OBS: " + n + " agora usa \"" + t + "\".");
	obs_log(LOG_INFO, "fonte \"%s\" renomeada para \"%s\": configuração da câmera atualizada", f.c_str(), t.c_str());
}

void PluginState::runInBackground(std::function<void()> fn)
{
	std::lock_guard<std::mutex> g(tasksMu_);
	for (auto it = tasks_.begin(); it != tasks_.end();) {
		if (it->done->load()) {
			if (it->th.joinable())
				it->th.join();
			it = tasks_.erase(it);
		} else
			++it;
	}
	Task t;
	t.done = std::make_shared<std::atomic<bool>>(false);
	auto done = t.done;
	t.th = std::thread([fn = std::move(fn), done] {
		try {
			fn();
		} catch (...) {
		}
		done->store(true);
	});
	tasks_.push_back(std::move(t));
}

void PluginState::joinBackground()
{
	std::vector<Task> tasks;
	{
		std::lock_guard<std::mutex> g(tasksMu_);
		tasks.swap(tasks_);
	}
	for (auto &t : tasks)
		if (t.th.joinable())
			t.th.join();
}

} // namespace ptz
