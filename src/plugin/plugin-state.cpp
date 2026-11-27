// PTZ Studio OBS - estado do plug-in
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "plugin-state.hpp"
#include "config-store.hpp"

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
	saveTimer_.setInterval(800);
	connect(&saveTimer_, &QTimer::timeout, this, &PluginState::saveNow);
	pollTimer_.setInterval(250);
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
	if (started_) {
		engine_->stop();
		started_ = false;
	}
}

void PluginState::apply(const Settings &in)
{
	settings_ = in;
	settings_.normalize();
	engine_->applySettings(settings_);
	saveTimer_.start();
	emit settingsChanged();
}

void PluginState::saveNow()
{
	if (path_.isEmpty())
		return;
	QString err;
	if (!saveSettingsFile(settings_, path_, &err))
		obs_log(LOG_WARNING, "não foi possível gravar as configurações: %s", err.toUtf8().constData());
}

void PluginState::poll()
{
	// câmera trocada pelo controle ou atalho
	std::string id;
	if (engine_->takeActiveCameraChanged(id) && id != settings_.activeCameraId) {
		settings_.activeCameraId = id;
		saveTimer_.start();
		emit settingsChanged();
	}
	// quais câmeras estão no ar (fonte visível no Programa)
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
	engine_->setLiveCameras(live);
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
