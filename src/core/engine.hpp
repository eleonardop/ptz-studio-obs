// PTZ Studio OBS - motor: ciclo de controle em thread própria, câmeras, controle físico, guardião
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "controller.hpp"
#include "input.hpp"
#include "joystick.hpp"
#include "net.hpp"
#include "settings.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace ptz {

struct EngineStatus {
	LinkState link = LinkState::Desconectado;
	std::string linkDetail;
	std::string cameraId;
	std::string cameraName;
	bool joystickConnected = false;
	std::string joystickName;
	std::string owner; // "controle", "tela" ou vazio
	std::string traveling;
	bool waitingNeutral = false;
	Action holdingAction = Action::Nenhuma;
	double holdProgress = 0;
	double zoomFraction = -1;
	double panTiltZoomFactor = 1;
	bool live = false;
	double rttMs = -1;
};

// Estado de cada câmera para os botões de câmera do painel
struct CameraLink {
	std::string id;
	LinkState link = LinkState::Desconectado;
	bool live = false;
};

struct InputView {
	bool connected = false;
	std::string name;
	std::array<double, 8> axes{};
	std::array<double, 8> rest{};
	std::set<int> pressed;
	int buttonCount = 0;
};

enum class HotkeyHold { PanEsquerda, PanDireita, TiltCima, TiltBaixo, ZoomAproximar, ZoomAfastar, FocoProximo, FocoDistante, Count };

class Engine {
public:
	Engine();
	~Engine();

	void start(const Settings &s, void *nativeWindow);
	void stop();

	void applySettings(const Settings &s); // reconecta câmeras alteradas
	std::shared_ptr<const Settings> settings() const;

	// Tela (dock)
	void setUiArrow(int dx, int dy);  // -1..1 cada (8 direções); 0,0 = soltar
	void setUiZoom(int dir);
	void setUiFocus(int dir);
	void uiRecallPreset(int slot);
	void uiSavePreset(int slot);
	void uiHome();
	void uiStop();
	void autoFocus(bool on);
	void focusOnePush();
	void imageStep(bool brightness, int dir); // um passo (botão da tela)
	void setActiveCamera(const std::string &id);
	void cycleCamera(int dir);
	// Velocidade pelo controle/atalho: delta em pontos (%), ou setTo > 0 para um valor exato.
	void adjustSpeed(bool zoom, int delta, int setTo = 0);

	// OBS
	void setHotkeyHold(HotkeyHold h, bool pressed);
	void recallPresetOn(const std::string &cameraId, int slot); // cenas: qualquer câmera
	void setLiveCameras(const std::set<std::string> &ids);

	EngineStatus status() const;
	std::vector<CameraLink> cameraLinks() const;
	// Verdadeiro uma vez depois que o motor mudou as configurações sozinho
	// (velocidade ou câmera ativa pelo controle/atalho): a tela deve copiar settings() e gravar.
	bool takeSettingsDirty();
	InputView inputView() const;
	std::vector<std::string> joystickDevices() const;
	std::vector<std::string> takeMessages();
	void notify(const std::string &m) { post(m); }
	// Resumo do tempo de CPU de cada thread (chamar depois de stop()).
	std::string perfReport() const;
	// Verdadeiro uma vez depois que o motor trocou a câmera ativa sozinho (controle/atalho).
	bool takeActiveCameraChanged(std::string &id);

private:
	void loop();
	void guardianLoop();
	void workerLoop();
	void handleAction(Action a, int prm);
	void post(const std::string &m);
	std::shared_ptr<ViscaClient> activeClient();
	void sendActive(const Bytes &b);
	void attachClient(const std::shared_ptr<ViscaClient> &c, const std::string &id);
	void imageHold(bool brightness, int dir, double now);
	void wakeLoop();
	void requestZoomRead(double fastSeconds);
	void reapLater(std::vector<std::shared_ptr<ViscaClient>> &&clients);

	mutable std::mutex mu_;
	std::shared_ptr<const Settings> settings_;
	std::map<std::string, std::shared_ptr<ViscaClient>> clients_;
	std::mutex txMu_;
	std::shared_ptr<ViscaClient> activeTx_;
	std::string activeId_;
	std::unique_ptr<Controller> ctl_;
	std::unique_ptr<Joystick> joy_;
	void *hwnd_ = nullptr;

	std::thread loopThread_, guardianThread_, workerThread_;
	std::atomic<bool> running_{false};

	ButtonRouter router_;
	RestTracker rest_;
	bool joyWasConnected_ = false;

	std::atomic<int> uiDx_{0}, uiDy_{0}, uiZoom_{0};

	// O ciclo de controle dorme até o próximo passo OU até ser acordado por um comando (tela, atalho, preset).
	std::mutex wakeMu_;
	std::condition_variable wakeCv_;
	bool wakeFlag_ = false;
	// thread de trabalho (leitura do zoom e do brilho): acorda só quando pedem ou no intervalo longo
	std::mutex workMu_;
	std::condition_variable workCv_;
	std::atomic<bool> zoomReadReq_{false};
	// conexões desligadas em segundo plano (o desligamento espera as threads delas terminarem)
	std::mutex reapMu_;
	std::vector<std::thread> reapers_;
	double startTime_ = 0;
	std::atomic<int> hk_[(int)HotkeyHold::Count] = {};

	std::set<std::string> live_;
	std::deque<std::string> msgs_;
	std::string activeChanged_;
	bool settingsDirty_ = false;

	mutable std::mutex viewMu_;
	InputView view_;
	// a leitura detalhada do controle só é copiada enquanto a janela de configurações estiver pedindo
	mutable std::atomic<double> viewWantedUntil_{0};
	std::atomic<bool> joyConnected_{false};
	std::string joyName_; // protegido por viewMu_; muda só ao conectar/desconectar
	// listas de eixos observados, recalculadas só quando as configurações mudam
	const Settings *watchFor_ = nullptr;
	std::vector<int> watched_, watchedAll_;
	InputSnapshot snap_;
	std::vector<std::string> devices_;
	std::atomic<Action> holdingAction_{Action::Nenhuma};
	std::atomic<double> holdProgress_{0};

	// imagem
	std::atomic<int> brightness_{-1}; // valor conhecido (0..255) ou -1
	std::atomic<bool> needBrightRead_{false};
	std::atomic<bool> expCompOn_{false};
	double lastImageStep_ = 0;
	bool autoFocusOn_ = true;
	bool brightAsked_ = false;

	// zoom
	std::atomic<double> fastZoomUntil_{0};
	int zoomMax_ = visca::kDefaultZoomTeleMax;
	int zoomFails_ = 0;
};

} // namespace ptz
