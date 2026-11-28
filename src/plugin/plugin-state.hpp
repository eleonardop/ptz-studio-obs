// PTZ Studio OBS - estado do plug-in (configurações na thread da tela + motor)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "../core/engine.hpp"
#include "../core/settings.hpp"

#include <QObject>
#include <QString>
#include <QTimer>

#include <QByteArray>

#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace ptz {

class PluginState : public QObject {
	Q_OBJECT
public:
	static PluginState &get();
	static void destroy();

	Engine &engine() { return *engine_; }
	// Configurações atuais. Antes de devolver, copia o que o motor mudou sozinho
	// (velocidade ou câmera trocada pelo controle/atalho), para nenhuma tela trabalhar com valor velho.
	const Settings &settings();

	void load(const QString &configPath);
	void start(void *mainWindowHandle);
	void shutdown();

	// Troca as configurações (thread da tela), aplica no motor e grava em seguida.
	void apply(const Settings &s);
	void saveNow();

	// Chamados pelos eventos do OBS
	void onSceneChanged(bool preview, const QString &sceneName, bool studioMode);
	void refreshLive();

signals:
	void settingsChanged();

private:
	PluginState();
	void poll(); // ao vivo + câmera trocada pelo controle
	bool syncFromEngine();
	bool cameraLive(const std::string &cameraId) const;

	std::unique_ptr<Engine> engine_;
	Settings settings_;
	QString path_;
	QTimer saveTimer_;
	QTimer pollTimer_;
	bool started_ = false;
	std::set<std::string> lastLive_;
	// gravação em segundo plano
	std::thread writer_;
	std::mutex writeMu_;
	QByteArray pending_;
	bool hasPending_ = false;
	bool writerBusy_ = false;
};

} // namespace ptz
