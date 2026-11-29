// PTZ Studio OBS - controle físico pelo DirectInput 8 (Windows)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../core/joystick.hpp"
#include "../core/perf.hpp"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace ptz {

namespace {

std::string narrow(const wchar_t *w)
{
	if (!w)
		return {};
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	if (n <= 1)
		return {};
	std::string s((size_t)n - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}

bool containsNoCase(const std::string &hay, const std::string &needle)
{
	auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
			      [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); });
	return it != hay.end();
}

struct DevInfo {
	GUID guid;
	std::string name;
};

BOOL CALLBACK enumCb(LPCDIDEVICEINSTANCEW inst, LPVOID ctx)
{
	auto *list = static_cast<std::vector<DevInfo> *>(ctx);
	list->push_back({inst->guidInstance, narrow(inst->tszInstanceName)});
	return DIENUM_CONTINUE;
}

const DWORD kAxisOffsets[8] = {DIJOFS_X,  DIJOFS_Y,  DIJOFS_Z,	 DIJOFS_RX,
			       DIJOFS_RY, DIJOFS_RZ, DIJOFS_SLIDER(0), DIJOFS_SLIDER(1)};

class DInputJoystick final : public Joystick {
public:
	~DInputJoystick() override { shutdown(); }

	void setWindow(void *hwnd) override { hwnd_ = (HWND)hwnd; }
	void setPreferred(const std::string &name) override
	{
		if (name != preferred_) {
			preferred_ = name;
			wantSwitch_ = true;
		}
	}

	bool connected() const override { return dev_ != nullptr; }
	std::string name() const override { return name_; }

	std::vector<std::string> deviceNames() override
	{
		std::vector<std::string> out;
		std::lock_guard<std::mutex> g(listMu_);
		for (auto &d : lastList_)
			out.push_back(d.name);
		return out;
	}

	bool poll(InputSnapshot &out) override
	{
		if (!init())
			return false;
		double now = seconds();
		if (dev_ && wantSwitch_ && !preferred_.empty() && !containsNoCase(name_, preferred_)) {
			release();
		}
		wantSwitch_ = false;
		if (!dev_) {
			// A busca (EnumDevices) é lenta e roda na thread "PTZ busca controle".
			// Aqui só abrimos o controle que ela encontrou: o ciclo de controle nunca fica parado esperando.
			DevInfo pick;
			bool have = false;
			{
				std::lock_guard<std::mutex> g(listMu_);
				if (pendingPick_) {
					pick = *pendingPick_;
					pendingPick_.reset();
					have = true;
				}
			}
			if (have)
				open(pick);
			if (!dev_) {
				if (now - lastScanRequest_ >= 2.0) {
					lastScanRequest_ = now;
					requestScan();
				}
				return false;
			}
		}
		HRESULT hr = dev_->Poll();
		if (FAILED(hr)) {
			if (hr == DIERR_UNPLUGGED) {
				release();
				return false;
			}
			hr = dev_->Acquire();
			if (FAILED(hr)) {
				lostFor(now);
				return false;
			}
			dev_->Poll();
		}
		DIJOYSTATE2 st{};
		hr = dev_->GetDeviceState(sizeof st, &st);
		if (FAILED(hr)) {
			if (hr == DIERR_UNPLUGGED) {
				release(); // controle desligado de verdade: o motor para na hora, sem esperar
				return false;
			}
			if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
				dev_->Acquire();
			lostFor(now);
			return false;
		}
		failSince_ = 0;
		const LONG vals[8] = {st.lX, st.lY, st.lZ, st.lRx, st.lRy, st.lRz, st.rglSlider[0], st.rglSlider[1]};
		for (int i = 0; i < 8; i++)
			out.axes[i] = hasAxis_[i] ? std::clamp(vals[i] / 65535.0, 0.0, 1.0) : 0.5;
		out.buttons.assign((size_t)buttonCount_, false); // reaproveita a memória do vetor entre leituras
		for (int i = 0; i < buttonCount_ && i < 128; i++)
			out.buttons[i] = (st.rgbButtons[i] & 0x80) != 0;
		DWORD pov = st.rgdwPOV[0];
		out.pov = (povCount_ > 0 && LOWORD(pov) != 0xFFFF) ? (int)pov : -1;
		return true;
	}

	// Solta o GameSir: Unacquire + Release do dispositivo e Release do DirectInput desta thread. A thread de busca
	// continua viva e dormindo, com o DirectInput dela (sem dispositivo aberto). Um pedido de busca que já estava na
	// fila ainda pode fazer UMA enumeração, que só lista os controles: abrir e adquirir só acontece em poll(), que o
	// motor não chama com o joystick desativado. Nada é esperado aqui, para o STOP do movimento e o ciclo de controle
	// nunca atrasarem.
	void suspend() override
	{
		release();
		if (di_) {
			di_->Release();
			di_ = nullptr;
		}
		initFailed_ = false; // ao reativar, tenta abrir o DirectInput de novo
		failSince_ = 0;
		wantSwitch_ = false;
		lastScanRequest_ = -100; // ao reativar, procura o controle na hora
		std::lock_guard<std::mutex> g(listMu_);
		pendingPick_.reset(); // escolha antiga: o próximo poll() espera uma busca nova
	}

	void shutdown() override
	{
		{
			std::lock_guard<std::mutex> g(scanMu_);
			scanStop_ = true;
		}
		scanCv_.notify_all();
		if (scanner_.joinable())
			scanner_.join();
		release();
		if (di_) {
			di_->Release();
			di_ = nullptr;
		}
	}

private:
	static double seconds()
	{
		using namespace std::chrono;
		return duration<double>(steady_clock::now().time_since_epoch()).count();
	}

	bool init()
	{
		if (di_)
			return true;
		if (initFailed_)
			return false;
		HRESULT hr = DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
						(void **)&di_, nullptr);
		if (FAILED(hr)) {
			di_ = nullptr;
			initFailed_ = true;
			return false;
		}
		return true;
	}

	// Tempo (não contagem de leituras) sem conseguir ler: independe da frequência do ciclo.
	void lostFor(double now)
	{
		if (failSince_ == 0)
			failSince_ = now;
		else if (now - failSince_ > 0.3)
			release(); // ~0,3 s seguidos sem conseguir ler: controle desligado
	}

	void requestScan()
	{
		{
			std::lock_guard<std::mutex> g(scanMu_);
			scanRequested_ = true;
			scanPreferred_ = preferred_;
		}
		if (!scanner_.joinable())
			scanner_ = std::thread([this] { scanLoop(); });
		scanCv_.notify_all();
	}

	// Thread "PTZ busca controle": dorme parada (sem CPU) e só acorda quando o ciclo pede uma busca,
	// ou seja, apenas enquanto nenhum controle está conectado (no máximo a cada 2 s).
	void scanLoop()
	{
		perf::ThreadScope ts("PTZ busca controle");
		IDirectInput8W *di = nullptr; // instância própria desta thread, só para enumerar
		if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
					      (void **)&di, nullptr)))
			di = nullptr;
		for (;;) {
			std::string pref;
			{
				std::unique_lock<std::mutex> lk(scanMu_);
				scanCv_.wait(lk, [&] { return scanStop_ || scanRequested_; });
				if (scanStop_)
					break;
				scanRequested_ = false;
				pref = scanPreferred_;
			}
			if (!di)
				continue;
			std::vector<DevInfo> list;
			di->EnumDevices(DI8DEVCLASS_GAMECTRL, enumCb, &list, DIEDFL_ATTACHEDONLY);
			const DevInfo *pick = nullptr;
			if (!pref.empty())
				for (auto &d : list)
					if (containsNoCase(d.name, pref)) {
						pick = &d;
						break;
					}
			if (!pick)
				for (auto &d : list)
					if (containsNoCase(d.name, "GameSir")) {
						pick = &d;
						break;
					}
			if (!pick && !list.empty())
				pick = &list.front();
			std::lock_guard<std::mutex> g(listMu_);
			lastList_ = list;
			if (pick)
				pendingPick_ = *pick;
		}
		if (di)
			di->Release();
	}

	void open(const DevInfo &d)
	{
		IDirectInputDevice8W *dev = nullptr;
		if (FAILED(di_->CreateDevice(d.guid, &dev, nullptr)) || !dev)
			return;
		if (FAILED(dev->SetDataFormat(&c_dfDIJoystick2))) {
			dev->Release();
			return;
		}
		HWND w = hwnd_ ? hwnd_ : GetDesktopWindow();
		if (FAILED(dev->SetCooperativeLevel(w, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE)))
			dev->SetCooperativeLevel(GetDesktopWindow(), DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
		// buffer 0 (sem fila de eventos): só lemos o estado atual, nada se acumula na memória
		for (int i = 0; i < 8; i++) {
			DIPROPRANGE r{};
			r.diph.dwSize = sizeof r;
			r.diph.dwHeaderSize = sizeof r.diph;
			r.diph.dwObj = kAxisOffsets[i];
			r.diph.dwHow = DIPH_BYOFFSET;
			r.lMin = 0;
			r.lMax = 65535;
			hasAxis_[i] = SUCCEEDED(dev->SetProperty(DIPROP_RANGE, &r.diph));
			// sem zona morta do driver: a zona morta é a do perfil
			DIPROPDWORD dz{};
			dz.diph.dwSize = sizeof dz;
			dz.diph.dwHeaderSize = sizeof dz.diph;
			dz.diph.dwObj = kAxisOffsets[i];
			dz.diph.dwHow = DIPH_BYOFFSET;
			dz.dwData = 0;
			if (hasAxis_[i])
				dev->SetProperty(DIPROP_DEADZONE, &dz.diph);
		}
		DIDEVCAPS caps{};
		caps.dwSize = sizeof caps;
		if (SUCCEEDED(dev->GetCapabilities(&caps))) {
			buttonCount_ = std::min<int>((int)caps.dwButtons, 128);
			povCount_ = (int)caps.dwPOVs;
		} else {
			buttonCount_ = 32;
			povCount_ = 1;
		}
		dev->Acquire();
		dev_ = dev;
		name_ = d.name;
		failSince_ = 0;
	}

	void release()
	{
		if (dev_) {
			dev_->Unacquire();
			dev_->Release();
			dev_ = nullptr;
		}
		name_.clear();
	}

	IDirectInput8W *di_ = nullptr;
	IDirectInputDevice8W *dev_ = nullptr;
	HWND hwnd_ = nullptr;
	bool initFailed_ = false;
	bool hasAxis_[8] = {};
	int buttonCount_ = 0;
	int povCount_ = 0;
	double failSince_ = 0;
	double lastScanRequest_ = -100;
	std::string name_;
	std::string preferred_;
	bool wantSwitch_ = false;
	std::mutex listMu_;
	std::vector<DevInfo> lastList_;
	std::optional<DevInfo> pendingPick_;
	std::thread scanner_;
	std::mutex scanMu_;
	std::condition_variable scanCv_;
	bool scanRequested_ = false;
	bool scanStop_ = false;
	std::string scanPreferred_;
};

} // namespace

std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<DInputJoystick>();
}

} // namespace ptz

#else // fora do Windows: sem controle físico (só para compilar e testar a lógica)

namespace ptz {
namespace {
class NullJoystick final : public Joystick {
public:
	void setWindow(void *) override {}
	void setPreferred(const std::string &) override {}
	bool poll(InputSnapshot &) override { return false; }
	bool connected() const override { return false; }
	std::string name() const override { return {}; }
	std::vector<std::string> deviceNames() override { return {}; }
	void shutdown() override {}
	void suspend() override {}
};
} // namespace
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<NullJoystick>();
}
} // namespace ptz

#endif
