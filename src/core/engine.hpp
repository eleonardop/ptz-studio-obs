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
	bool liveUnknown = false; // o plug-in não sabe se a câmera ativa está no ar (sem "Fonte no OBS")
	double rttMs = -1;
	bool tracking = false;             // rastreamento por IA ligado na câmera ativa
	bool trackingUnknown = false;      // estado da IA da câmera ativa ainda não conhecido (ao abrir, A3/HTTP)
	bool trackingPending = false;      // comando de IA enviado, esperando a câmera confirmar
	bool trackingScheduled = false;    // IA agendada por uma cena (liga quando a câmera chegar ao preset)
	bool trackingAvailable = false;    // a câmera ativa tem um comando de rastreamento que funciona
	bool presetSpeedAvailable = false; // a câmera ativa aceita velocidade de ida ao preset
	bool featuresTested = false;       // o teste de recursos já rodou na câmera ativa
};

// Estado de cada câmera para os botões de câmera do painel
struct CameraLink {
	std::string id;
	LinkState link = LinkState::Desconectado;
	bool live = false;
	bool tracking = false;
	bool trackingScheduled = false;
};

// Situação de uma câmera em relação ao Programa do OBS (informada pelo plug-in).
enum class LiveInfo { Fora, NoAr, Desconhecido };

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
	// Botão da tela segurado: o painel confirma a cada 100 ms; sem confirmação por este tempo, o motor solta sozinho.
	static constexpr double kUiLeaseSeconds = 0.6;
	// Leituras falhas do controle por menos que isto = soluço (Bluetooth/USB), não desconexão.
	static constexpr double kJoyGlitchSeconds = 0.15;
	// Controle/atalho com a câmera no ar e "pedir confirmação": repetir dentro deste tempo confirma.
	static constexpr double kLiveConfirmSeconds = 2.5;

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
	// Presets e Home passam pela proteção da câmera no ar:
	//   Normal = tela sem pergunta, controle ou atalho; Confirmado = o operador respondeu "Sim" na tela;
	//   Cena = preset automático de cena (tem a proteção própria: Prévia x Programa);
	//   Agendada = disparo atrasado de uma cena, já revalidado pelo motor (no ar ou desconhecido não dispara).
	enum class Ask { Normal, Confirmado, Cena, Agendada };
	bool uiRecallPreset(int slot, Ask ask = Ask::Normal);
	bool uiSavePreset(int slot);
	bool uiHome(Ask ask = Ask::Normal);
	// "Parar movimentos" (atalho do OBS e botão do GameSir): para a câmera ativa, desliga a IA dela, cancela a IA
	// agendada pelas cenas e o teste de recursos, e exige o analógico no centro antes de mover de novo.
	void uiStop();
	// Verdadeiro quando um preset, Home ou ligar a IA da câmera ativa precisa de confirmação agora
	// (no ar OU sem saber se está no ar, com "pedir confirmação").
	bool needsLiveConfirm() const;
	bool activeLive() const;
	LiveInfo liveInfo(const std::string &cameraId) const;
	void autoFocus(bool on);
	bool autoFocusOn() const { return autoFocusOn_.load(); }

	// Rastreamento por IA. cameraId vazio = câmera ativa. Ligar a câmera que está no ar passa pela proteção do ar
	// (Ask::Cena = cena automática, com a proteção própria). Desligar nunca é bloqueado.
	bool setTracking(const std::string &cameraId, bool on, Ask ask = Ask::Normal);
	bool toggleTracking(Ask ask = Ask::Normal);
	bool trackingOn(const std::string &cameraId) const;
	// Teste de recursos rodando nesta câmera: o motor não manda reforços automáticos de parada para ela, e
	// "Parar movimentos" cancela o teste (cancel).
	void setProbing(const std::string &cameraId, bool on, std::shared_ptr<std::atomic<bool>> cancel = nullptr);
	void focusOnePush();
	void imageStep(bool brightness, int dir); // um passo (botão da tela)
	void setActiveCamera(const std::string &id);
	void cycleCamera(int dir);
	// Velocidade pelo controle/atalho: delta em pontos (%), ou setTo > 0 para um valor exato.
	void adjustSpeed(bool zoom, int delta, int setTo = 0);

	// OBS
	void setHotkeyHold(HotkeyHold h, bool pressed);
	// trackAfter: liga o rastreamento por IA quando a câmera chegar ao preset (cenas)
	// allowLive: a cena dispara no Programa (configurada para mover no ar): a IA depois do preset pode ligar no ar.
	// Sem isso, a IA agendada não liga se a câmera tiver entrado no ar (ou ficado sem saber) durante a viagem.
	void recallPresetOn(const std::string &cameraId, int slot, bool trackAfter = false, bool allowLive = false); // cenas
	// Câmeras no ar e câmeras sem saber (fonte não escolhida, apagada). Sem a segunda lista: nenhuma desconhecida.
	void setLiveCameras(const std::set<std::string> &live, const std::set<std::string> &unknown = {});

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
	bool passLiveGuard(const std::string &key, const std::string &what, Ask ask);
	bool liveOrUnknownLocked(const std::string &id) const; // sob mu_
	std::string activeId() const;
	void cancelTrackAfter(const std::string &id, const std::string &why); // id vazio = todas
	void serviceFarewell(double now);
	void runHttpJobs();
	void pageAnswered(const std::string &camId);
	void pollTrackingStatus(const std::shared_ptr<const Settings> &s);
	void onBackgroundResponse(const std::string &id, const Response &r);
	void trackLoop();
	Bytes trackOffPacket(const Camera &cam) const;
	void syncControllerTracking();
	void serviceBackground(double now);
	bool backgroundPending();
	std::shared_ptr<ViscaClient> activeClient();
	void sendActive(const Bytes &b);
	void attachClient(const std::shared_ptr<ViscaClient> &c, const std::string &id);
	void imageHold(bool brightness, int dir, double now);
	void wakeLoop();
	void requestZoomRead(double fastSeconds);
	void reapLater(std::vector<std::shared_ptr<ViscaClient>> &&clients);

	mutable std::mutex mu_;
	// Ler-alterar-aplicar as configurações é uma operação só (tela, controle e atalhos nunca desfazem a mudança do outro).
	std::recursive_mutex applyMu_;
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

	std::atomic<int> uiDx_{0}, uiDy_{0}, uiZoom_{0}, uiFocus_{0};
	std::atomic<double> uiStamp_{0}; // última confirmação do painel de que o botão continua apertado
	double joyFailSince_ = 0;      // leituras falhas seguidas do controle (só na thread do ciclo)
	// "Joystick ativo/desativado" (só na thread do ciclo): -1 = ainda não lido; ao desativar, o controle é solto
	int joyWasEnabled_ = -1;
	double joySearchSince_ = 0;    // reativado e ainda sem controle: avisa se não aparecer
	bool joyNotFoundWarned_ = false;
	// Ao conectar (ou reativar): o analógico precisa passar pelo centro antes de mover, e um botão que já estava
	// apertado só vale depois de solto e apertado de novo (nada de valor antigo virando movimento)
	std::atomic<bool> joyNeedCenter_{false};
	std::set<int> joyHeldAtConnect_;

	// confirmação pelo controle/atalho com a câmera no ar
	std::mutex confirmMu_;
	std::string confirmKey_;
	double confirmUntil_ = 0;

	// presets de cena para câmeras que não são a ativa: confirmação e nova tentativa
	struct BgRecall {
		int slot = 0;
		Bytes pre; // velocidade do preset: vai de novo junto em cada nova tentativa
		Bytes packet;
		double sent = 0;
		int retries = 0;
		std::string name;
	};
	std::mutex bgMu_;
	std::map<std::string, BgRecall> bg_;
	std::set<std::string> ackCams_; // câmeras que já mandaram ACK (sabem confirmar)
	std::atomic<bool> bgBusy_{false};

	// rastreamento por IA (sob mu_)
	std::map<std::string, bool> trackOn_;
	std::map<std::string, bool> trackKnown_;   // falso = ainda não sabemos (ao abrir; comando que falhou)
	std::map<std::string, double> trackCmdAt_; // último comando nosso (a leitura do estado espera um pouco)
	struct TrackExpect {
		bool on = false;
		double until = 0;
		int resends = 0;
	};
	std::map<std::string, TrackExpect> trackExpect_; // comando esperando a confirmação lida da câmera (54)
	std::map<std::string, int> statusFails_;         // leituras de estado sem resposta seguidas
	std::map<std::string, double> statusNext_;       // próxima leitura de estado de cada câmera
	std::string probing_;
	std::shared_ptr<std::atomic<bool>> probeCancel_;
	// Ligar/desligar a IA e gravar o estado é uma operação só (botão, cena, leitura e operador ao mesmo tempo).
	std::recursive_mutex trackSetMu_;
	long long lastTakeovers_ = 0; // só na thread do ciclo
	// paradas de despedida: reforços do STOP para a câmera que deixou de ser a ativa andando
	struct Farewell {
		std::weak_ptr<ViscaClient> client;
		int addr = 1;
		double start = 0;
		int step = 0;
	};
	std::vector<Farewell> farewell_; // só na thread do ciclo (fila em farewellIn_)
	std::mutex farewellMu_;
	std::vector<Farewell> farewellIn_;
	// thread "PTZ rastreamento": leitura do estado, comandos pela página web e "ligar depois do preset"
	std::thread trackThread_;
	mutable std::mutex trackMu_;
	std::condition_variable trackCv_;
	bool trackWake_ = false; // configuração mudou ou "ligar depois do preset" pedido (sob trackMu_)
	struct HttpJob {
		std::string ip, path, camName;
		int port = 80;
		std::string camId;
		int kind = 0; // 0 = desligar, 1 = ligar, 2 = ler o estado
		bool announce = false; // pedido pelo botão, Parar ou cena: avisa o resultado quando a página responder
	};
	// câmeras cuja página web não respondeu ao último pedido (sob mu_): o movimento do operador não espera
	// mais pelo "desligar" e o aviso de falha sai uma vez só, até a página voltar a responder
	std::set<std::string> httpDown_;
	// câmeras cuja página aceitou o último pedido mas mostrou o estado oposto (sob mu_): o aviso sai uma vez
	std::set<std::string> httpDisobey_;
	// textos da página web depois de ligar e de desligar (aprendidos dos nossos comandos): a leitura periódica
	// compara com eles (sob trackMu_)
	struct HttpBodies {
		std::string on, off;
		double nextRead = 0;
	};
	std::map<std::string, HttpBodies> httpBodies_;
	std::deque<HttpJob> httpJobs_;
	struct TrackAfter {
		double start = 0, lastChange = 0;
		int pan = 0, tilt = 0;
		bool havePos = false;
		bool allowLive = false;
	};
	std::map<std::string, TrackAfter> trackAfter_;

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
	std::set<std::string> unknown_;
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
	std::atomic<bool> autoFocusOn_{true}; // um lugar só para o estado do foco (tela, controle e atalho)
	std::atomic<bool> brightAsked_{false};

	// zoom
	std::atomic<double> fastZoomUntil_{0};
	std::atomic<int> zoomMax_{visca::kDefaultZoomTeleMax};
	int zoomFails_ = 0;
	int inqWaitMs_ = 400; // espera das consultas (só na thread de trabalho)
};

} // namespace ptz
