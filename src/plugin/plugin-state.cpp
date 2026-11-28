// PTZ Studio OBS - estado do plug-in
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "plugin-state.hpp"
#include "config-store.hpp"

#include "../core/perf.hpp"

#include <QElapsedTimer>

#include <obs.h>
#include <plugin-support.h>

#include <set>

namespace ptz {

static PluginState *g_state = nullptr;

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
	pollTimer_.start();
	obs_log(LOG_INFO, "motor iniciado (%d câmera(s))", (int)settings_.cameras.size());
}

void PluginState::shutdown()
{
	pollTimer_.stop();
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
	settings_ = in;
	settings_.normalize();
	engine_->applySettings(settings_);
	saveTimer_.start();
	if (started_) {
		lastLive_.clear(); // fonte de vídeo da câmera pode ter mudado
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

// Quais câmeras estão no ar (fonte visível no Programa). Chamado nos eventos de cena/transição do OBS
// e pela verificação de reserva de 1 s; só avisa o motor quando algo muda.
void PluginState::refreshLive()
{
	std::set<std::string> live;
	for (auto &c : settings_.cameras) {
		if (c.obsSource.empty())
			continue;
		obs_source_t *src = obs_get_source_by_name(c.obsSource.c_str());
		if (src) {
			if (obs_source_active(src))
				live.insert(c.id);
			obs_source_release(src);
		}
	}
	if (live != lastLive_) {
		lastLive_ = live;
		engine_->setLiveCameras(live);
	}
}

bool PluginState::cameraLive(const std::string &cameraId) const
{
	const Camera *c = settings_.findCamera(cameraId);
	if (!c || c->obsSource.empty())
		return false;
	bool live = false;
	obs_source_t *src = obs_get_source_by_name(c->obsSource.c_str());
	if (src) {
		live = obs_source_active(src);
		obs_source_release(src);
	}
	return live;
}

void PluginState::onSceneChanged(bool preview, const QString &sceneName, bool studioMode)
{
	if (!settings_.scenePresetsEnabled || sceneName.isEmpty())
		return;
	std::string name = ss(sceneName);
	for (auto &sp : settings_.scenePresets) {
		if (sp.scene != name)
			continue;
		// "Prévia" só existe no Modo Estúdio; fora dele vale a troca do Programa.
		bool wantPreview = sp.onPreview && studioMode;
		if (wantPreview != preview)
			continue;
		if (preview && cameraLive(sp.cameraId)) {
			// a câmera desta cena está no ar agora: mover mostraria o movimento na transmissão
			const Camera *cam = settings_.findCamera(sp.cameraId);
			engine_->notify("Cena \"" + name + "\": " + (cam ? cam->name : std::string("câmera")) +
					" está no ar; o preset " + std::to_string(sp.slot) + " não foi enviado.");
			continue;
		}
		engine_->recallPresetOn(sp.cameraId, sp.slot);
		obs_log(LOG_INFO, "cena \"%s\": preset %d", name.c_str(), sp.slot);
	}
}

} // namespace ptz
