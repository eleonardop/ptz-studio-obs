/*
PTZ Studio OBS - controle de câmeras PTZ (VISCA) com joystick e movimento gradual
Copyright (C) 2026 eleonardop

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>

#include "plugin/plugin-state.hpp"
#include "plugin/ptz-dock.hpp"

#include <QApplication>
#include <QMainWindow>
#include <QTimer>

#include <string>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "pt-BR")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "PTZ Studio: controle de câmeras PTZ (VISCA) com joystick, movimento gradual e presets por cena.";
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return "PTZ Studio";
}

using namespace ptz;

namespace {

struct Hotkey {
	const char *id;
	const char *desc;
	int kind;  // 0 = segurar (HotkeyHold), 1 = ação, 2 = preset
	int value; // HotkeyHold, ação ou nº do preset
	obs_hotkey_id hid = OBS_INVALID_HOTKEY_ID;
};

enum { kHome = 1, kStop, kNextCam, kPrevCam, kOnePush, kAutoFocus, kVelPtMais, kVelPtMenos, kVelZoomMais, kVelZoomMenos, kAiToggle, kAiOff };

std::vector<Hotkey> &hotkeys()
{
	static std::vector<Hotkey> v;
	return v;
}

bool g_loaded = false;

void hotkeyCb(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *h = static_cast<Hotkey *>(data);
	if (!g_loaded)
		return;
	auto &e = PluginState::get().engine();
	if (h->kind == 0) {
		e.setHotkeyHold((HotkeyHold)h->value, pressed);
		return;
	}
	if (!pressed)
		return;
	if (h->kind == 2) {
		e.uiRecallPreset(h->value);
		return;
	}
	switch (h->value) {
	case kHome:
		e.uiHome();
		break;
	case kStop:
		e.uiStop();
		break;
	case kNextCam:
		e.cycleCamera(+1);
		break;
	case kPrevCam:
		e.cycleCamera(-1);
		break;
	case kOnePush:
		e.focusOnePush();
		break;
	case kAutoFocus:
		e.autoFocus(!e.autoFocusOn()); // o mesmo estado do botão AF do painel e do controle
		break;
	case kVelPtMais:
		e.adjustSpeed(false, 10);
		break;
	case kVelPtMenos:
		e.adjustSpeed(false, -10);
		break;
	case kVelZoomMais:
		e.adjustSpeed(true, 10);
		break;
	case kVelZoomMenos:
		e.adjustSpeed(true, -10);
		break;
	case kAiToggle:
		e.toggleTracking();
		break;
	case kAiOff:
		if (e.trackingOn(""))
			e.setTracking("", false);
		break;
	default:
		break;
	}
}

std::string hotkeysPath()
{
	char *p = obs_module_config_path("hotkeys.json");
	std::string s = p ? p : "";
	bfree(p);
	return s;
}

void registerHotkeys()
{
	auto &v = hotkeys();
	v.clear();
	auto hold = [&](const char *id, const char *d, HotkeyHold h) { v.push_back({id, d, 0, (int)h}); };
	hold("ptz_studio.pan_left", "PTZ Studio: Pan esquerda (segurar)", HotkeyHold::PanEsquerda);
	hold("ptz_studio.pan_right", "PTZ Studio: Pan direita (segurar)", HotkeyHold::PanDireita);
	hold("ptz_studio.tilt_up", "PTZ Studio: Tilt para cima (segurar)", HotkeyHold::TiltCima);
	hold("ptz_studio.tilt_down", "PTZ Studio: Tilt para baixo (segurar)", HotkeyHold::TiltBaixo);
	hold("ptz_studio.zoom_in", "PTZ Studio: Zoom aproximar (segurar)", HotkeyHold::ZoomAproximar);
	hold("ptz_studio.zoom_out", "PTZ Studio: Zoom afastar (segurar)", HotkeyHold::ZoomAfastar);
	hold("ptz_studio.focus_near", "PTZ Studio: Foco próximo (segurar)", HotkeyHold::FocoProximo);
	hold("ptz_studio.focus_far", "PTZ Studio: Foco distante (segurar)", HotkeyHold::FocoDistante);
	v.push_back({"ptz_studio.home", "PTZ Studio: Posição inicial (Home)", 1, kHome});
	v.push_back({"ptz_studio.stop", "PTZ Studio: Parar movimentos", 1, kStop});
	v.push_back({"ptz_studio.next_camera", "PTZ Studio: Próxima câmera", 1, kNextCam});
	v.push_back({"ptz_studio.prev_camera", "PTZ Studio: Câmera anterior", 1, kPrevCam});
	v.push_back({"ptz_studio.one_push", "PTZ Studio: Focar agora (1 toque)", 1, kOnePush});
	v.push_back({"ptz_studio.autofocus", "PTZ Studio: Alternar foco automático", 1, kAutoFocus});
	v.push_back({"ptz_studio.speed_pt_up", "PTZ Studio: Velocidade Pan/Tilt +10%", 1, kVelPtMais});
	v.push_back({"ptz_studio.speed_pt_down", "PTZ Studio: Velocidade Pan/Tilt −10%", 1, kVelPtMenos});
	v.push_back({"ptz_studio.speed_zoom_up", "PTZ Studio: Velocidade do zoom +10%", 1, kVelZoomMais});
	v.push_back({"ptz_studio.speed_zoom_down", "PTZ Studio: Velocidade do zoom −10%", 1, kVelZoomMenos});
	v.push_back({"ptz_studio.ai_toggle", "PTZ Studio: Rastreamento por IA (liga/desliga)", 1, kAiToggle});
	v.push_back({"ptz_studio.ai_off", "PTZ Studio: Desligar o rastreamento por IA", 1, kAiOff});
	static std::vector<std::string> ids, descs; // os textos precisam viver enquanto o OBS usar
	ids.clear();
	descs.clear();
	ids.reserve(16);
	descs.reserve(16);
	for (int i = 1; i <= 16; i++) {
		ids.push_back("ptz_studio.preset_" + std::to_string(i));
		descs.push_back("PTZ Studio: Acionar preset " + std::to_string(i));
	}
	for (int i = 0; i < 16; i++)
		v.push_back({ids[i].c_str(), descs[i].c_str(), 2, i + 1});

	obs_data_t *saved = obs_data_create_from_json_file_safe(hotkeysPath().c_str(), "bak");
	for (auto &h : v) {
		h.hid = obs_hotkey_register_frontend(h.id, h.desc, hotkeyCb, &h);
		if (saved) {
			obs_data_array_t *a = obs_data_get_array(saved, h.id);
			if (a) {
				obs_hotkey_load(h.hid, a);
				obs_data_array_release(a);
			}
		}
	}
	if (saved)
		obs_data_release(saved);
}

void saveHotkeys()
{
	obs_data_t *d = obs_data_create();
	for (auto &h : hotkeys()) {
		if (h.hid == OBS_INVALID_HOTKEY_ID)
			continue;
		obs_data_array_t *a = obs_hotkey_save(h.hid);
		obs_data_set_array(d, h.id, a);
		obs_data_array_release(a);
	}
	std::string path = hotkeysPath();
	obs_data_save_json_safe(d, path.c_str(), "tmp", "bak");
	obs_data_release(d);
}

// Atalho mudado em Configurações › Atalhos do OBS: grava logo (antes só ao fechar o OBS;
// se o OBS travasse, a mudança se perdia). O sinal chega com a trava dos atalhos do OBS segurada:
// aqui só se agenda a gravação na thread da tela, 1 s depois (junta várias mudanças seguidas).
bool isOurHotkey(obs_hotkey_id id)
{
	for (auto &h : hotkeys())
		if (h.hid == id)
			return true;
	return false;
}

void hotkeyBindingsChanged(void *, calldata_t *cd)
{
	auto *key = static_cast<obs_hotkey_t *>(calldata_ptr(cd, "key"));
	if (!key || !isOurHotkey(obs_hotkey_get_id(key)) || !qApp)
		return;
	QMetaObject::invokeMethod(
		qApp,
		[] {
			static QTimer *t = nullptr;
			if (!t) {
				t = new QTimer(qApp);
				t->setSingleShot(true);
				t->setInterval(1000);
				QObject::connect(t, &QTimer::timeout, [] {
					if (g_loaded)
						saveHotkeys();
				});
			}
			t->start();
		},
		Qt::QueuedConnection);
}

void unregisterHotkeys()
{
	for (auto &h : hotkeys()) {
		if (h.hid != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(h.hid);
		h.hid = OBS_INVALID_HOTKEY_ID;
	}
}

QString currentSceneName(bool preview)
{
	obs_source_t *s = preview ? obs_frontend_get_current_preview_scene() : obs_frontend_get_current_scene();
	QString name;
	if (s) {
		name = QString::fromUtf8(obs_source_get_name(s));
		obs_source_release(s);
	}
	return name;
}

void frontendEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		auto *dock = new PtzDock(main);
		if (!obs_frontend_add_dock_by_id("ptz-studio-obs-dock", "PTZ Studio", dock))
			obs_log(LOG_WARNING, "não foi possível criar o painel");
		auto *presets = new PtzPresetsDock(main);
		if (!obs_frontend_add_dock_by_id("ptz-studio-obs-presets", "PTZ Presets", presets))
			obs_log(LOG_WARNING, "não foi possível criar o painel de presets");
		PluginState::get().start(obs_frontend_get_main_window_handle());
		g_loaded = true;
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		if (g_loaded) {
			// "no ar" atualizado na hora da troca (não espera a verificação de reserva)
			PluginState::get().refreshLive();
			PluginState::get().onSceneChanged(false, currentSceneName(false),
							  obs_frontend_preview_program_mode_active());
		}
		break;
	case OBS_FRONTEND_EVENT_TRANSITION_STOPPED: // fim da transição: a cena anterior saiu do ar
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		if (g_loaded)
			PluginState::get().refreshLive();
		break;
	case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
		if (g_loaded && obs_frontend_preview_program_mode_active())
			PluginState::get().onSceneChanged(true, currentSceneName(true), true);
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		g_loaded = false;
		saveHotkeys();
		PluginState::get().shutdown();
		break;
	default:
		break;
	}
}

} // namespace

bool obs_module_load(void)
{
	char *cfg = obs_module_config_path("config.json");
	PluginState::get().load(QString::fromUtf8(cfg ? cfg : ""));
	bfree(cfg);
	registerHotkeys();
	signal_handler_connect(obs_get_signal_handler(), "hotkey_bindings_changed", hotkeyBindingsChanged, nullptr);
	PluginState::get().setPreviewSceneProvider([] {
		return obs_frontend_preview_program_mode_active() ? currentSceneName(true) : QString();
	});
	obs_frontend_add_event_callback(frontendEvent, nullptr);
	obs_frontend_add_tools_menu_item(
		"PTZ Studio – Configurações", [](void *) { openSettingsDialog(nullptr); }, nullptr);
	obs_log(LOG_INFO, "PTZ Studio carregado (versão %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	signal_handler_disconnect(obs_get_signal_handler(), "hotkey_bindings_changed", hotkeyBindingsChanged, nullptr);
	obs_frontend_remove_event_callback(frontendEvent, nullptr);
	g_loaded = false;
	PluginState::get().shutdown();
	unregisterHotkeys();
	obs_log(LOG_INFO, "PTZ Studio descarregado");
}
