// PTZ Studio OBS - estado do plug-in (configurações na thread da tela + motor)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "../core/engine.hpp"
#include "../core/settings.hpp"

#include <QObject>
#include <QString>
#include <QTimer>

#include <QByteArray>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ptz {

// "No ar" de uma câmera. Desconhecido = a "Fonte no OBS" não foi escolhida ou não existe:
// para os presets automáticos de cena isso conta como no ar (na dúvida, não mexe na câmera).
enum class LiveState { Fora, NoAr, Desconhecido };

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
	void onSourceRenamed(const QString &from, const QString &to);
	// Nome da cena na Prévia agora (Modo Estúdio); vazio fora dele. Fornecido pelo plug-in (e pelos testes).
	void setPreviewSceneProvider(std::function<QString()> f) { previewScene_ = std::move(f); }

	// Aviso para o painel quando a "Fonte no OBS" de alguma câmera falta (vazio = tudo certo).
	QString sourceWarning() const { return sourceWarning_; }
	LiveState cameraLiveState(const std::string &cameraId) const;
	// Presets de cena esperando a câmera sair do ar (para os testes e o painel).
	int pendingScenePresets() const { return (int)pendingScenes_.size(); }

	// Trabalho demorado fora da tela (busca e teste de câmeras). Termina antes de o OBS fechar.
	void runInBackground(std::function<void()> fn);
	// Sinal de "pare" para um trabalho em segundo plano: ligado pelo botão de parar ou quando o OBS fecha.
	std::shared_ptr<std::atomic<bool>> newCancelToken();

signals:
	void settingsChanged();

private:
	PluginState();
	void poll(); // ao vivo + câmera trocada pelo controle
	bool syncFromEngine();
	void retryPendingScenes(const std::map<std::string, LiveState> &states);
	void joinBackground();

	std::unique_ptr<Engine> engine_;
	Settings settings_;
	QString path_;
	QTimer saveTimer_;
	QTimer pollTimer_;
	bool started_ = false;
	std::set<std::string> lastLive_, lastUnknown_;
	bool liveSent_ = false;
	struct PendingScene {
		std::string scene;
		ScenePreset action; // preset e/ou rastreamento
	};
	void runSceneAction(const ScenePreset &sp, bool onProgram = false);
	static std::string describeSceneAction(const ScenePreset &sp);
	std::vector<PendingScene> pendingScenes_;
	std::function<QString()> previewScene_;
	QString sourceWarning_;
	bool renameHooked_ = false;
	struct Task {
		std::thread th;
		std::shared_ptr<std::atomic<bool>> done;
	};
	std::mutex tasksMu_;
	std::vector<Task> tasks_;
	std::vector<std::weak_ptr<std::atomic<bool>>> cancels_;
	// gravação em segundo plano
	std::thread writer_;
	std::mutex writeMu_;
	QByteArray pending_;
	bool hasPending_ = false;
	bool writerBusy_ = false;
};

} // namespace ptz
