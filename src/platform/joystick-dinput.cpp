// PTZ Studio OBS - controle físico pelo DirectInput 8 (Windows)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "../core/joystick.hpp"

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
#include <mutex>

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
			if (now - lastScan_ < 2.0)
				return false;
			lastScan_ = now;
			scanAndOpen();
			if (!dev_)
				return false;
		}
		HRESULT hr = dev_->Poll();
		if (FAILED(hr)) {
			hr = dev_->Acquire();
			if (FAILED(hr)) {
				if (++failCount_ > 30) // ~0,3 s seguidos sem conseguir ler: controle desligado
					release();
				return false;
			}
			dev_->Poll();
		}
		DIJOYSTATE2 st{};
		hr = dev_->GetDeviceState(sizeof st, &st);
		if (FAILED(hr)) {
			if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
				dev_->Acquire();
			if (++failCount_ > 30)
				release();
			return false;
		}
		failCount_ = 0;
		const LONG vals[8] = {st.lX, st.lY, st.lZ, st.lRx, st.lRy, st.lRz, st.rglSlider[0], st.rglSlider[1]};
		for (int i = 0; i < 8; i++)
			out.axes[i] = hasAxis_[i] ? std::clamp(vals[i] / 65535.0, 0.0, 1.0) : 0.5;
		out.buttons.assign((size_t)buttonCount_, false);
		for (int i = 0; i < buttonCount_ && i < 128; i++)
			out.buttons[i] = (st.rgbButtons[i] & 0x80) != 0;
		DWORD pov = st.rgdwPOV[0];
		out.pov = (povCount_ > 0 && LOWORD(pov) != 0xFFFF) ? (int)pov : -1;
		return true;
	}

	void shutdown() override
	{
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

	void scanAndOpen()
	{
		std::vector<DevInfo> list;
		di_->EnumDevices(DI8DEVCLASS_GAMECTRL, enumCb, &list, DIEDFL_ATTACHEDONLY);
		{
			std::lock_guard<std::mutex> g(listMu_);
			lastList_ = list;
		}
		if (list.empty())
			return;
		const DevInfo *pick = nullptr;
		if (!preferred_.empty())
			for (auto &d : list)
				if (containsNoCase(d.name, preferred_)) {
					pick = &d;
					break;
				}
		if (!pick)
			for (auto &d : list)
				if (containsNoCase(d.name, "GameSir")) {
					pick = &d;
					break;
				}
		if (!pick)
			pick = &list.front();
		open(*pick);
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
		failCount_ = 0;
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
	int failCount_ = 0;
	double lastScan_ = -100;
	std::string name_;
	std::string preferred_;
	bool wantSwitch_ = false;
	std::mutex listMu_;
	std::vector<DevInfo> lastList_;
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
};
} // namespace
std::unique_ptr<Joystick> createJoystick()
{
	return std::make_unique<NullJoystick>();
}
} // namespace ptz

#endif
