// PTZ Studio OBS - rede
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "net.hpp"
#include "input.hpp"
#include "perf.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
using socklen_t = int;
static constexpr intptr_t kInvalid = (intptr_t)INVALID_SOCKET;
static void closesock(intptr_t s)
{
	closesocket((SOCKET)s);
}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
static constexpr intptr_t kInvalid = -1;
static void closesock(intptr_t s)
{
	::close((int)s);
}
#endif

namespace ptz {

void netInit()
{
#ifdef _WIN32
	static bool done = false;
	if (!done) {
		WSADATA w;
		WSAStartup(MAKEWORD(2, 2), &w);
		done = true;
	}
#endif
}

bool parseIPv4(const std::string &ip)
{
	in_addr a{};
	return inet_pton(AF_INET, ip.c_str(), &a) == 1;
}

static bool makeAddr(const std::string &ip, int port, sockaddr_in &sa)
{
	std::memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	return inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) == 1;
}

UdpSocket::UdpSocket() : fd_(kInvalid) {}
UdpSocket::~UdpSocket()
{
	close();
}

bool UdpSocket::isOpen() const
{
	return fd_.load() != kInvalid;
}

bool UdpSocket::open(std::string &error)
{
	netInit();
	close();
	intptr_t s = (intptr_t)::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == kInvalid) {
		error = "não foi possível abrir o socket UDP";
		return false;
	}
#ifdef _WIN32
	// Sem isto, um ICMP "porta inalcançável" faz o PRÓXIMO envio/recepção falhar.
	BOOL off = FALSE;
	DWORD ret = 0;
	WSAIoctl((SOCKET)s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
#endif
	fd_.store(s);
	return true;
}

bool UdpSocket::connectTo(const std::string &ip, int port, std::string &error)
{
	sockaddr_in sa;
	if (!makeAddr(ip, port, sa)) {
		error = "endereço IP inválido: \"" + ip + "\" (use o formato 192.168.1.100)";
		return false;
	}
	if (::connect((decltype(::socket(0, 0, 0)))fd_.load(), (sockaddr *)&sa, sizeof sa) != 0) {
		error = "falha ao preparar o envio para " + ip;
		return false;
	}
	return true;
}

bool UdpSocket::send(const Bytes &d)
{
	std::lock_guard<std::mutex> g(sendMu_);
	intptr_t f = fd_.load();
	if (f == kInvalid)
		return false;
	auto n = ::send((decltype(::socket(0, 0, 0)))f, (const char *)d.data(), (int)d.size(), 0);
	return n == (decltype(n))d.size();
}

bool UdpSocket::sendTo(const Bytes &d, const std::string &ip, int port)
{
	sockaddr_in sa;
	std::lock_guard<std::mutex> g(sendMu_);
	intptr_t f = fd_.load();
	if (f == kInvalid || !makeAddr(ip, port, sa))
		return false;
	auto n = ::sendto((decltype(::socket(0, 0, 0)))f, (const char *)d.data(), (int)d.size(), 0, (sockaddr *)&sa,
			  sizeof sa);
	return n == (decltype(n))d.size();
}

int UdpSocket::receiveEx(Bytes &out, int timeoutMs, std::string *fromIp)
{
	intptr_t fd = fd_.load();
	if (fd == kInvalid)
		return -1;
#ifdef _WIN32
	fd_set rs;
	FD_ZERO(&rs);
	FD_SET((SOCKET)fd, &rs);
	timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
	int r = ::select(0, &rs, nullptr, nullptr, &tv);
	if (r == 0)
		return 0;
	if (r < 0)
		return -1;
#else
	pollfd p{(int)fd, POLLIN, 0};
	int r = ::poll(&p, 1, timeoutMs);
	if (r == 0)
		return 0;
	if (r < 0 || (p.revents & POLLNVAL))
		return -1;
	// POLLERR (ex.: "porta inalcançável") também precisa do recvfrom: é ele que limpa o erro pendente.
	// Sem isso o poll volta na hora para sempre e a thread gira sem parar.
#endif
	uint8_t buf[2048];
	sockaddr_in from{};
	socklen_t len = sizeof from;
	auto n = ::recvfrom((decltype(::socket(0, 0, 0)))fd, (char *)buf, sizeof buf, 0, (sockaddr *)&from, &len);
	if (n <= 0)
		return -1;
	out.assign(buf, buf + n);
	if (fromIp) {
		char s[INET_ADDRSTRLEN] = {0};
		inet_ntop(AF_INET, &from.sin_addr, s, sizeof s);
		*fromIp = s;
	}
	return 1;
}

bool UdpSocket::receive(Bytes &out, int timeoutMs, std::string *fromIp)
{
	return receiveEx(out, timeoutMs, fromIp) > 0;
}

void UdpSocket::close()
{
	std::lock_guard<std::mutex> g(sendMu_);
	intptr_t f = fd_.exchange(kInvalid);
	if (f != kInvalid)
		closesock(f);
}

const char *linkStateName(LinkState s)
{
	switch (s) {
	case LinkState::Desconectado:
		return "Desconectada";
	case LinkState::Conectando:
		return "Conectando";
	case LinkState::Conectado:
		return "Conectada";
	case LinkState::Erro:
		return "Erro de comunicação";
	}
	return "?";
}

// ---------------------------------------------------------------- ViscaClient

ViscaClient::ViscaClient() = default;

ViscaClient::~ViscaClient()
{
	disconnect();
}

void ViscaClient::setHandlers(ResponseHandler r, StateHandler s)
{
	std::lock_guard<std::mutex> g(mu_);
	onResponse_ = std::move(r);
	onState_ = std::move(s);
}

std::string ViscaClient::detail() const
{
	std::lock_guard<std::mutex> g(mu_);
	return detail_;
}

std::string ViscaClient::cameraId() const
{
	std::lock_guard<std::mutex> g(mu_);
	return cam_.id;
}

void ViscaClient::setState(LinkState s, const std::string &detail)
{
	StateHandler h;
	LinkState old;
	{
		std::lock_guard<std::mutex> g(mu_);
		old = state_.exchange(s);
		bool same = old == s && detail_ == detail;
		detail_ = detail;
		if (same)
			return;
		h = onState_;
	}
	if (h) {
		try {
			h(s, detail);
		} catch (...) {
		}
	}
}

bool ViscaClient::openSocket(std::string &err)
{
	auto s = std::make_shared<UdpSocket>();
	if (!s->open(err))
		return false;
	if (!s->connectTo(cam_.ip, cam_.port, err))
		return false;
	seq_ = 0;
	if (cam_.transport == Transport::ViscaOverIp)
		s->send(framing::resetSequence()); // câmera que guardou a sequência anterior ignoraria os comandos novos
	sock_ = s;
	return true;
}

void ViscaClient::connect(const Camera &cam)
{
	disconnect();
	std::string err;
	int gen;
	bool ok;
	{
		std::lock_guard<std::mutex> g(mu_);
		cam_ = cam;
		failures_ = 0;
		gen = ++gen_;
		ok = openSocket(err);
		if (ok)
			running_ = true;
	}
	if (!ok) {
		setState(LinkState::Erro, err);
		return;
	}
	setState(LinkState::Conectando, "Conectando a " + cam.ip + ":" + std::to_string(cam.port) + "...");
	std::shared_ptr<UdpSocket> s;
	{
		std::lock_guard<std::mutex> g(mu_);
		s = sock_;
	}
	recvThread_ = std::thread([this, s, gen] { recvLoop(s, gen); });
	healthThread_ = std::thread([this, gen] { healthLoop(gen); });
}

void ViscaClient::disconnect()
{
	running_ = false;
	++gen_;
	{
		std::lock_guard<std::mutex> g(stopMu_);
	}
	stopCv_.notify_all();
	inqCv_.notify_all();
	if (recvThread_.joinable())
		recvThread_.join();
	if (healthThread_.joinable())
		healthThread_.join();
	std::lock_guard<std::mutex> g(mu_);
	if (sock_)
		sock_->close();
	sock_.reset();
	state_ = LinkState::Desconectado;
	detail_ = "Sem conexão";
}

long long ViscaClient::sendRaw(const Bytes &payload, PayloadType type)
{
	std::shared_ptr<UdpSocket> s;
	Bytes data;
	long long seq = -1;
	{
		std::lock_guard<std::mutex> g(mu_);
		s = sock_;
		if (!s || !running_)
			return -1;
		if (cam_.transport == Transport::ViscaOverIp) {
			seq = seq_;
			data = framing::wrap(payload, seq_++, type);
		} else {
			data = payload;
		}
	}
	// Já desconectada: falha de envio é esperada e não muda o estado (senão ele ficaria alternando
	// Erro/Desconectada, repetindo a parada de segurança e o aviso no painel a cada volta).
	if (!s->send(data) && state_.load() != LinkState::Desconectado)
		setState(LinkState::Erro, "o envio para a câmera falhou");
	return seq;
}

void ViscaClient::send(const Bytes &payload)
{
	sendRaw(payload, PayloadType::Command);
}

void ViscaClient::handle(const Bytes &buf)
{
	Transport t;
	ResponseHandler h;
	{
		std::lock_guard<std::mutex> g(mu_);
		t = cam_.transport;
		h = onResponse_;
	}
	Response resp = Response::parse(buf, t);
	{
		std::lock_guard<std::mutex> g(inqMu_);
		if (inqActive_ && !inqDone_) {
			bool seqOk = !(inqSeq_ >= 0 && resp.seq && *resp.seq != (uint32_t)inqSeq_);
			bool accepted = false;
			if (seqOk) {
				if (resp.kind == ResponseKind::Inquerito)
					accepted = !inqAccept_ || inqAccept_(resp.payload);
				else if (resp.kind == ResponseKind::Erro) {
					uint8_t c = resp.errorCode();
					accepted = c == 0x01 || c == 0x02 || c == 0x41;
				}
			}
			if (accepted) {
				inqResult_ = resp;
				inqDone_ = true;
				inqCv_.notify_all();
			}
		}
	}
	failures_ = 0;
	lastRx_ = monoNow();
	if (state_.load() != LinkState::Conectado)
		setState(LinkState::Conectado, "Câmera respondendo");
	if (h) {
		try {
			h(resp);
		} catch (...) {
		}
	}
}

void ViscaClient::recvLoop(std::shared_ptr<UdpSocket> s, int gen)
{
	perf::ThreadScope ts("PTZ rede rx");
	auto pauseMs = [&](int ms) {
		std::unique_lock<std::mutex> sl(stopMu_);
		stopCv_.wait_for(sl, std::chrono::milliseconds(ms),
				 [&] { return !running_.load() || gen != gen_.load(); });
	};
	Bytes buf;
	buf.reserve(64);
	while (running_ && gen == gen_.load()) {
		std::shared_ptr<UdpSocket> cur;
		{
			std::lock_guard<std::mutex> g(mu_);
			cur = sock_;
		}
		if (!cur) {
			pauseMs(100);
			continue;
		}
		s = cur;
		// Espera bloqueada (sem gastar CPU) até chegar resposta; acorda a cada 500 ms só para ver se deve sair.
		int r = s->receiveEx(buf, 500);
		if (r > 0) {
			try {
				handle(buf);
			} catch (...) {
			}
		} else if (r < 0) {
			// Erro de rede (câmera desligada, cabo solto, socket trocado): não tentar de novo na hora.
			pauseMs(100);
		}
	}
}

bool ViscaClient::inquire(const Bytes &inquiry, int timeoutMs, Response &out, std::function<bool(const Bytes &)> accept)
{
	if (!running_)
		return false;
	std::lock_guard<std::mutex> gate(inqGate_);
	{
		std::lock_guard<std::mutex> g(inqMu_);
		inqActive_ = true;
		inqDone_ = false;
		inqAccept_ = std::move(accept);
		inqSeq_ = -1;
	}
	double asked = monoNow();
	long long seq = sendRaw(inquiry, PayloadType::Inquiry);
	std::unique_lock<std::mutex> lk(inqMu_);
	inqSeq_ = seq;
	bool ok = inqCv_.wait_for(lk, std::chrono::milliseconds(std::max(50, timeoutMs)),
				  [&] { return inqDone_ || !running_; }) &&
		  inqDone_;
	if (ok) {
		out = inqResult_;
		rtt_ = (monoNow() - asked) * 1000.0; // tempo de resposta real (o painel mostra)
	}
	inqActive_ = false;
	lk.unlock();
	if (!ok && running_) {
		// Resposta atrasada não pode ser confundida com a da próxima consulta. No VISCA over IP o número de
		// sequência separa as respostas; no UDP puro não há como saber de qual pergunta ela é: espera-se até
		// 1 s depois do envio, para a atrasada chegar sem ninguém esperando (e ser ignorada).
		Transport t;
		{
			std::lock_guard<std::mutex> g(mu_);
			t = cam_.transport;
		}
		int guard = t == Transport::UdpPuro ? std::max(120, 1000 - std::max(50, timeoutMs)) : 120;
		std::unique_lock<std::mutex> sl(stopMu_);
		stopCv_.wait_for(sl, std::chrono::milliseconds(guard), [&] { return !running_.load(); });
	}
	return ok;
}

void ViscaClient::healthLoop(int gen)
{
	auto sleepFor = [&](int ms) {
		std::unique_lock<std::mutex> sl(stopMu_);
		return !stopCv_.wait_for(sl, std::chrono::milliseconds(ms),
					 [&] { return !running_.load() || gen != gen_.load(); });
	};
	perf::ThreadScope ts("PTZ rede saúde");
	if (!sleepFor(800))
		return;
	while (running_ && gen == gen_.load()) {
		int pause = healthIntervalMs_.load();
		Camera cam;
		{
			std::lock_guard<std::mutex> g(mu_);
			cam = cam_;
		}
		if (cam.healthCheck && state_.load() == LinkState::Conectado && monoNow() - lastRx_.load() < 2.5) {
			// a câmera respondeu há pouco (respostas de comandos/consultas): está viva, não precisa perguntar
		} else if (cam.healthCheck) {
			double start = monoNow();
			Response r;
			bool ok = inquire(visca::versionInquiry(cam.viscaAddress), 1200, r);
			if (ok)
				rtt_ = (monoNow() - start) * 1000.0;
			if (!ok && lastRx_.load() >= start)
				ok = true; // qualquer datagrama recebido prova que a câmera está viva
			if (gen != gen_.load())
				return;
			if (!ok) {
				int f = ++failures_;
				pause = 1500;
				if (f >= 2 && f % 2 == 0) {
					std::string err;
					std::lock_guard<std::mutex> g(mu_);
					// sem fechar à força: a thread de recepção ainda pode estar esperando nele;
					// o socket antigo fecha sozinho quando ela soltar a referência
					sock_.reset();
					openSocket(err); // o endereço local do PC pode ter mudado
				}
				if (f >= 3)
					setState(LinkState::Desconectado, "Sem resposta da câmera (tentando de novo...)");
				else
					setState(LinkState::Erro, "Sem resposta (" + std::to_string(f) + "/3)");
			}
		} else if (state_.load() == LinkState::Conectando) {
			setState(LinkState::Conectado, "Monitor de conexão desligado");
		}
		if (!sleepFor(pause))
			return;
	}
}

// ---------------------------------------------------------------- pesquisa

namespace discovery {

std::vector<std::string> onvifProbe(int timeoutMs)
{
	std::vector<std::string> ips;
	UdpSocket s;
	std::string err;
	if (!s.open(err))
		return ips;
	std::string probe =
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<e:Envelope xmlns:e=\"http://www.w3.org/2003/05/soap-envelope\" "
		"xmlns:w=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
		"xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
		"xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
		"<e:Header><w:MessageID>uuid:" +
		newId() + "-ptz-studio-obs</w:MessageID>"
			  "<w:To e:mustUnderstand=\"true\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To>"
			  "<w:Action e:mustUnderstand=\"true\">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe"
			  "</w:Action></e:Header>"
			  "<e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types></d:Probe></e:Body></e:Envelope>";
	Bytes data(probe.begin(), probe.end());
	s.sendTo(data, "239.255.255.250", 3702);
	std::set<std::string> seen;
	double end = monoNow() + timeoutMs / 1000.0;
	while (true) {
		int left = (int)((end - monoNow()) * 1000);
		if (left <= 0)
			break;
		Bytes buf;
		std::string from;
		int r = s.receiveEx(buf, left, &from);
		if (r > 0 && !from.empty() && seen.insert(from).second)
			ips.push_back(from);
		else if (r < 0)
			std::this_thread::sleep_for(std::chrono::milliseconds(50)); // erro de rede: não girar até o fim do prazo
	}
	return ips;
}

std::vector<ProbeResult> probeCamera(const std::string &ip, int viscaAddress, int timeoutMs, int extraPort)
{
	std::vector<int> ports = {1259, 52381};
	if (extraPort >= 1 && extraPort <= 65535 && std::find(ports.begin(), ports.end(), extraPort) == ports.end())
		ports.push_back(extraPort);
	std::vector<ProbeResult> out;
	for (int port : ports) {
		for (Transport t : {Transport::UdpPuro, Transport::ViscaOverIp}) {
			ProbeResult pr;
			pr.ip = ip;
			pr.port = port;
			pr.transport = t;
			UdpSocket s;
			std::string err;
			if (s.open(err) && s.connectTo(ip, port, err)) {
				Bytes payload = visca::versionInquiry(viscaAddress);
				Bytes data = t == Transport::ViscaOverIp ? framing::wrap(payload, 0, PayloadType::Inquiry)
									 : payload;
				double t0 = monoNow();
				s.send(data);
				Bytes r;
				double end = t0 + timeoutMs / 1000.0;
				while (true) {
					int left = (int)((end - monoNow()) * 1000);
					if (left <= 0 || !s.receive(r, left))
						break;
					if (Response::parse(r, t).kind != ResponseKind::Desconhecida) {
						pr.responded = true;
						pr.ms = (monoNow() - t0) * 1000.0;
						break;
					}
				}
			}
			out.push_back(pr);
		}
	}
	return out;
}

} // namespace discovery

// ---------------------------------------------------------------- HTTP (página web da câmera)

namespace http {

using SockT = decltype(::socket(0, 0, 0));

static void setNonBlocking(intptr_t fd, bool on)
{
#ifdef _WIN32
	u_long v = on ? 1 : 0;
	ioctlsocket((SOCKET)fd, FIONBIO, &v);
#else
	int fl = fcntl((int)fd, F_GETFL, 0);
	fcntl((int)fd, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
#endif
}

// espera o socket ficar pronto para ler (write=false) ou escrever (write=true)
static bool waitReady(intptr_t fd, bool write, int ms)
{
	fd_set set;
	FD_ZERO(&set);
	FD_SET((SockT)fd, &set);
	timeval tv{ms / 1000, (ms % 1000) * 1000};
	int r = ::select((int)fd + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr, &tv);
	return r > 0;
}

int get(const std::string &ip, int port, const std::string &path, int timeoutMs, std::string *body)
{
	netInit();
	sockaddr_in sa{};
	if (!makeAddr(ip, port, sa))
		return -1;
	intptr_t fd = (intptr_t)::socket(AF_INET, SOCK_STREAM, 0);
	if (fd == kInvalid)
		return -1;
	auto start = std::chrono::steady_clock::now();
	auto left = [&] {
		auto el = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
		return std::max(0, timeoutMs - (int)el.count());
	};
	setNonBlocking(fd, true);
	::connect((SockT)fd, (sockaddr *)&sa, sizeof sa);
	if (!waitReady(fd, true, left())) {
		closesock(fd);
		return -1;
	}
	int soerr = 0;
	socklen_t len = sizeof soerr;
	getsockopt((SockT)fd, SOL_SOCKET, SO_ERROR, (char *)&soerr, &len);
	if (soerr != 0) {
		closesock(fd);
		return -1;
	}
	setNonBlocking(fd, false);
	std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + ip + "\r\nConnection: close\r\n\r\n";
	if (::send((SockT)fd, req.data(), (int)req.size(), 0) != (int)req.size()) {
		closesock(fd);
		return -1;
	}
	std::string resp;
	char buf[2048];
	while (left() > 0 && resp.size() < 65536) {
		if (!waitReady(fd, false, left()))
			break;
		auto n = ::recv((SockT)fd, buf, sizeof buf, 0);
		if (n <= 0)
			break;
		resp.append(buf, (size_t)n);
	}
	closesock(fd);
	// "HTTP/1.x 200 OK"
	if (resp.compare(0, 5, "HTTP/") != 0)
		return -1;
	auto sp = resp.find(' ');
	if (sp == std::string::npos)
		return -1;
	int code = std::atoi(resp.c_str() + sp + 1);
	if (body) {
		auto hdrEnd = resp.find("\r\n\r\n");
		*body = hdrEnd == std::string::npos ? std::string() : resp.substr(hdrEnd + 4);
	}
	return code;
}

} // namespace http

} // namespace ptz
