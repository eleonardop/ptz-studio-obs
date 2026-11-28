// PTZ Studio OBS - rede: socket UDP, cliente VISCA com monitor de saúde, pesquisa de câmeras
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "settings.hpp"
#include "visca.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ptz {

void netInit(); // Winsock (sem efeito fora do Windows)

class UdpSocket {
public:
	UdpSocket();
	~UdpSocket();
	UdpSocket(const UdpSocket &) = delete;
	UdpSocket &operator=(const UdpSocket &) = delete;

	bool open(std::string &error);
	bool connectTo(const std::string &ip, int port, std::string &error);
	bool send(const Bytes &data);
	bool sendTo(const Bytes &data, const std::string &ip, int port);
	// Espera até timeoutMs por um datagrama. Devolve falso no tempo esgotado ou erro.
	bool receive(Bytes &out, int timeoutMs, std::string *fromIp = nullptr);
	// 1 = recebeu, 0 = tempo esgotado, -1 = erro (quem chama deve esperar antes de tentar de novo)
	int receiveEx(Bytes &out, int timeoutMs, std::string *fromIp = nullptr);
	void close();
	bool isOpen() const;

private:
	// fechar e enviar por threads diferentes (troca de câmera com uma leitura do zoom em curso): o fechamento espera
	// o envio terminar, e o envio nunca usa um número de socket já fechado (que o sistema poderia reaproveitar)
	std::atomic<intptr_t> fd_;
	std::mutex sendMu_;
};

bool parseIPv4(const std::string &ip);

enum class LinkState { Desconectado, Conectando, Conectado, Erro };
const char *linkStateName(LinkState s);

class ViscaClient {
public:
	using ResponseHandler = std::function<void(const Response &)>;
	using StateHandler = std::function<void(LinkState, const std::string &)>;

	ViscaClient();
	~ViscaClient();

	void setHandlers(ResponseHandler r, StateHandler s);
	void connect(const Camera &cam);
	void disconnect();
	void send(const Bytes &payload); // comando (thread-safe)
	// Comando com o número de sequência usado (VISCA over IP; -1 no UDP puro), para casar as respostas.
	long long sendCommand(const Bytes &payload) { return sendRaw(payload, PayloadType::Command); }
	// Consulta bloqueante (não chamar na thread da tela). accept = formato esperado da resposta.
	bool inquire(const Bytes &inquiry, int timeoutMs, Response &out,
		     std::function<bool(const Bytes &)> accept = nullptr);

	LinkState state() const { return state_.load(); }
	std::string detail() const;
	double lastRoundTripMs() const { return rtt_.load(); }
	std::string cameraId() const;
	// Intervalo do monitor de conexão: 3 s na câmera ativa, mais espaçado nas outras.
	void setHealthInterval(int ms) { healthIntervalMs_ = ms; }

private:
	void recvLoop(std::shared_ptr<UdpSocket> sock, int gen);
	void healthLoop(int gen);
	bool openSocket(std::string &err);
	long long sendRaw(const Bytes &payload, PayloadType type);
	void setState(LinkState s, const std::string &detail);
	void handle(const Bytes &buf);

	mutable std::mutex mu_;
	std::shared_ptr<UdpSocket> sock_;
	Camera cam_;
	uint32_t seq_ = 0;
	std::atomic<int> gen_{0};
	std::atomic<bool> running_{false};
	std::thread recvThread_, healthThread_;
	std::atomic<LinkState> state_{LinkState::Desconectado};
	std::string detail_ = "Sem conexão";
	std::atomic<double> rtt_{-1};
	std::atomic<double> lastRx_{0};
	std::atomic<int> failures_{0};
	std::atomic<int> healthIntervalMs_{3000};
	ResponseHandler onResponse_;
	StateHandler onState_;

	// consulta pendente (uma de cada vez)
	std::mutex inqGate_;
	std::mutex inqMu_;
	std::condition_variable inqCv_;
	bool inqActive_ = false;
	bool inqDone_ = false;
	long long inqSeq_ = -1;
	std::function<bool(const Bytes &)> inqAccept_;
	Response inqResult_;
	std::condition_variable stopCv_;
	std::mutex stopMu_;
};

struct ProbeResult {
	std::string ip;
	int port = 0;
	Transport transport = Transport::UdpPuro;
	bool responded = false;
	double ms = -1;
};

namespace http {
// GET simples (HTTP/1.0) com tempo limite. Devolve o código HTTP (200, 404...) ou -1 sem resposta.
int get(const std::string &ip, int port, const std::string &path, int timeoutMs, std::string *body = nullptr);
} // namespace http

namespace discovery {
// WS-Discovery (ONVIF): IPs que responderam na rede local.
std::vector<std::string> onvifProbe(int timeoutMs);
// Testa portas comuns (1259, 52381 e a informada) × UDP puro / VISCA over IP na câmera.
std::vector<ProbeResult> probeCamera(const std::string &ip, int viscaAddress, int timeoutMs, int extraPort = 0);
} // namespace discovery

} // namespace ptz
