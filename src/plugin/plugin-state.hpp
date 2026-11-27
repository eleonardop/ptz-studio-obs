// PTZ Studio OBS - estado do plug-in (configurações na thread da tela + motor)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "../core/engine.hpp"
#include "../core/settings.hpp"

#include <QObject>
#include <QString>
#include <QTimer>

#include <memory>

namespace ptz {

class PluginState : public QObject {
	Q_OBJECT
public:
	static PluginState &get();
	static void destroy();

	Engine &engine() { return *engine_; }
	const Settings &settings() const { return settings_; }

	void load(const QString &configPath);
	void start(void *mainWindowHandle);
	void shutdown();

	// Troca as configurações (thread da tela), aplica no motor e grava em seguida.
	void apply(const Settings &s);
	void saveNow();

	// Chamados pelos eventos do OBS
	void onSceneChanged(bool preview, const QString &sceneName, bool studioMode);

signals:
	void settingsChanged();

private:
	PluginState();
	void poll(); // ao vivo + câmera trocada pelo controle
	bool cameraLive(const std::string &cameraId) const;

	std::unique_ptr<Engine> engine_;
	Settings settings_;
	QString path_;
	QTimer saveTimer_;
	QTimer pollTimer_;
	bool started_ = false;
};

} // namespace ptz
