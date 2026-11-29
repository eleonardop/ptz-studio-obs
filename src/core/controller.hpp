// PTZ Studio OBS - controlador: entradas -> comandos VISCA, com as proteções do PTZ Studio
// (parada ao neutro, reforço da parada, watchdog, guardião, confirmação de preset, anti-repetição).
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "motion.hpp"
#include "settings.hpp"
#include "visca.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ptz {

enum class Source { Fisico, Tela };

class Controller {
public:
	static constexpr double kWatchdogMs = 600;
	static constexpr double kKeepAliveMs = 400;
	static constexpr double kTravelGraceSeconds = 10;

	using Sender = std::function<void(const Bytes &)>;
	using Messenger = std::function<void(const std::string &)>;

	explicit Controller(Sender tx);

	void setMessenger(Messenger m);
	void setCamera(const Camera &cam);  // para tudo antes de trocar de câmera
	void setMotion(const MotionSettings &m);

	// Entradas. "now" = quando essa entrada foi confirmada pela última vez (o vigia de 600 ms usa este horário).
	void setAnalog(Source src, double x, double y, double z, double now);
	void setDigital(int pan, int tilt, int zoom, int focus); // botões do controle + atalhos (zoom/pan com velocidade da tela)
	void setTriggerZoom(double z);                            // gatilhos analógicos -1..+1
	void setUiFocus(int dir);
	void requestUiControl(); // clique deliberado nas setas: a tela assume o comando

	// Ambiente
	void setZoomFraction(double f) { zoomFraction_.store(f); }
	double zoomFraction() const { return zoomFraction_.load(); }
	void setLiveFactor(double f) { liveFactor_.store(f); }

	// Rastreamento por IA na câmera ativa. Enquanto ligado (ou com o estado ainda desconhecido): nenhum
	// REFORÇO automático de parada vai para a câmera (atrapalharia o rastreamento) e o primeiro movimento do
	// operador (setas, analógico, zoom), um preset ou o Home desliga o rastreamento antes de mover.
	// Ligar com o operador movendo encerra antes o movimento dele (STOP do nosso próprio comando).
	void setTracking(bool on, const Bytes &offPacket, bool unknown = false);
	bool tracking() const { return tracking_.load(); }
	bool trackingUnknown() const { return trackUnknown_.load(); }
	// Câmera em que o operador acabou de desligar o rastreamento (vazio = nenhuma desde a última consulta).
	std::string takeTrackingDropped();
	// Quantas vezes o operador começou um movimento (o motor cancela a IA agendada quando muda).
	long long takeovers() const { return takeovers_.load(); }
	// Rastreamento pela página web: o primeiro movimento espera a página confirmar o "desligar" (até 2 s).
	void releaseHold();
	// Página web fora do ar: depois de um "desligar" que falhou, o movimento do operador NÃO espera mais
	// (sem isso, cada movimento ficava preso esperando uma página que não responde). Volta quando ela responder.
	void setOffHoldAllowed(bool allowed);
	// Teste de recursos rodando nesta câmera: sem reforços automáticos (cortariam a viagem medida).
	void setQuiet(bool on) { quiet_ = on; }

	// Velocidade de ida ao preset (grau 1..24 da câmera): a da barra Preset ou, com a caixa marcada, a do
	// analógico todo inclinado (barra P/T); com a câmera no ar e o limite ligado, reduzida do mesmo jeito.
	static int presetGrade(const MotionSettings &m, const Camera &c, double liveFactor);
	double panTiltZoomFactor() const { return zoomFactor_.load(); }

	void tick(double dt, double now);

	// Comandos
	bool recallPreset(int slot, double now);
	bool savePreset(int slot, double now);
	void home(double now);
	// Parada pedida pelo sistema (troca de câmera, fechar, configuração). O STOP do movimento que o plug-in
	// mandou sai SEMPRE; com a câmera rastreando ou em teste, sem reforços agendados.
	void stopAll(const std::string &reason);
	void safetyStop(const std::string &reason);
	// "Parar movimentos" (atalho, GameSir): STOP sempre, reforços e o analógico precisa voltar ao centro.
	void operatorStop();
	// O analógico (ou seta) ainda inclinado só volta a mover depois de passar pelo centro (reconexão da ativa).
	void holdUntilNeutral();
	// Conexão perdida: lembra se havia movimento nosso para mandar o STOP assim que ela voltar.
	void linkLost(const std::string &reason);
	void reassertStopIfIdle(double now);
	void onResponse(const Response &r, double now);

	// Guardião (thread própria): para a câmera se o ciclo travar com ela em movimento.
	bool guardianCheck(double nowMono, double limitMs);

	// Estado
	int sentPan() const { return sentPan_.load(); }
	int sentTilt() const { return sentTilt_.load(); }
	int sentZoom() const { return sentZoom_.load(); }
	bool moving() const { return sentPan_ || sentTilt_ || sentZoom_; }
	bool movingAny() const { return sentPan_ || sentTilt_ || sentZoom_ || sentFocus_; }
	// Precisa de ciclo rápido: em movimento, reforçando a parada ou esperando confirmação da câmera.
	bool needsFastTick() const;
	bool waitingNeutral() const;
	std::string traveling(double now) const;
	std::optional<Source> inControl() const;

private:
	struct StopRepeat {
		int step = 99;
		bool anchored = false;
		double at = 0;
		void arm()
		{
			step = 0;
			anchored = false;
		}
		void cancel() { step = 99; }
		bool due(double now);
	};
	struct Pending {
		Bytes pre; // enviado junto antes do pacote (velocidade do preset): a nova tentativa manda os dois
		Bytes packet;
		std::string name;
		double sent = 0;
		int retries = 0;
		int acksSeen = 0;
		int acksExpected = 1;
		bool rejected = false;
	};

	void tx(const Bytes &b);
	void say(const std::string &s);
	bool isActive(double x, double y, double z) const;
	void pickInput(double &x, double &y, double &z);
	void applyPanTilt(int pan, int tilt, double now);
	void applyZoom(int zoom, double now);
	void applyFocus(int dir, double now);
	void settle(double now);
	bool stopAllLocked(const std::string &reason, bool explicitStop = false);
	void safetyStopLocked(const std::string &reason);
	void flushDeferred();
	void servicePending(double now);
	void resend(Pending &p, double now);
	void consumeTrip();
	static int toInt(double speed, double level, int cameraMax);

	mutable std::recursive_mutex mu_;
	Sender tx_;
	Messenger msg_;
	Camera cam_;
	MotionSettings m_;
	MotionProcessor motion_;

	double px_ = 0, py_ = 0, pz_ = 0;
	double ux_ = 0, uy_ = 0, uz_ = 0;
	std::optional<Source> owner_;
	bool suppressPhysical_ = false;
	int digPan_ = 0, digTilt_ = 0, digZoom_ = 0, digFocus_ = 0, uiFocus_ = 0;
	double trigZoom_ = 0;
	bool trigZoomWasOn_ = false;
	double lastPhys_ = -1e9, lastUi_ = -1e9; // última confirmação de cada entrada (vigia)
	std::atomic<int> sentPan_{0}, sentTilt_{0}, sentZoom_{0}, sentFocus_{0};
	StopRepeat ptRep_, zoomRep_, focusRep_;
	double lastPt_ = -1e9, lastZoom_ = -1e9;
	bool requireNeutral_ = false;
	bool presetLatch_ = false;
	std::string travelName_;
	double travelUntil_ = -1e9;
	std::optional<Pending> pend_;
	bool ackSupported_ = false;
	struct SaveWatch {
		int slot = 0;
		double sent = 0;
		bool answered = false; // a câmera respondeu (ACK ou conclusão) depois de receber a gravação
	};
	std::optional<SaveWatch> saveWatch_;
	void serviceSave(double now);
	double lastErrMsg_ = -1e9;

	std::atomic<double> zoomFraction_{-1};
	std::atomic<double> zoomFactor_{1};
	std::atomic<double> liveFactor_{1};
	std::atomic<bool> tracking_{false};
	std::atomic<bool> trackUnknown_{false}; // estado da IA da câmera ativa ainda não lido
	std::atomic<bool> quiet_{false};
	std::atomic<long long> takeovers_{0};
	std::string trackDroppedId_; // sob mu_
	// reforços automáticos (repetições, parada ao reconectar) ficam de fora com a câmera rastreando, em teste
	// ou com o estado da IA desconhecido; o STOP de um movimento que NÓS mandamos nunca fica de fora
	bool noAutoStops() const { return tracking_.load() || quiet_.load() || trackUnknown_.load(); }
	Bytes trackOff_;
	void dropTracking(const char *why, double now);
	bool holdForOff_ = false; // esperando a página web desligar a IA antes do 1º movimento
	bool offHoldAllowed_ = true; // falso: a página falhou no último "desligar" e o movimento não espera
	double holdUntil_ = -1e9;
	std::vector<Bytes> deferred_; // preset/Home esperando o "desligar" pela página web
	std::optional<Pending> deferredPend_;
	bool pendingReconnectStop_ = false;

	std::atomic<int> addr_{1};
	std::atomic<double> lastTick_{0};
	std::atomic<int> tripFlag_{0};
	std::atomic<double> lastTrip_{0};
};

} // namespace ptz
