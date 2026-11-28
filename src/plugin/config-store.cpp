// PTZ Studio OBS - leitura e gravação das configurações (JSON)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "config-store.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>

namespace ptz {

static QJsonObject axisToJson(const AxisSettings &a)
{
	QJsonObject o;
	o["invert"] = a.invert;
	o["sensitivity"] = a.sensitivity;
	o["deadzone"] = a.deadzone;
	o["minSpeed"] = a.minSpeed;
	o["maxSpeed"] = a.maxSpeed;
	o["curve"] = (int)a.curve;
	o["curveExponent"] = a.curveExponent;
	o["accelPerSecond"] = a.accelPerSecond;
	o["decelPerSecond"] = a.decelPerSecond;
	o["smoothing"] = a.smoothing;
	o["noiseThreshold"] = a.noiseThreshold;
	o["softStopOnRelease"] = a.softStopOnRelease;
	return o;
}

static void axisFromJson(const QJsonObject &o, AxisSettings &a)
{
	a.invert = o.value("invert").toBool(a.invert);
	a.sensitivity = o.value("sensitivity").toDouble(a.sensitivity);
	a.deadzone = o.value("deadzone").toDouble(a.deadzone);
	a.minSpeed = o.value("minSpeed").toInt(a.minSpeed);
	a.maxSpeed = o.value("maxSpeed").toInt(a.maxSpeed);
	a.curve = (Curve)o.value("curve").toInt((int)a.curve);
	a.curveExponent = o.value("curveExponent").toDouble(a.curveExponent);
	a.accelPerSecond = o.value("accelPerSecond").toDouble(a.accelPerSecond);
	a.decelPerSecond = o.value("decelPerSecond").toDouble(a.decelPerSecond);
	a.smoothing = o.value("smoothing").toDouble(a.smoothing);
	a.noiseThreshold = o.value("noiseThreshold").toDouble(a.noiseThreshold);
	a.softStopOnRelease = o.value("softStopOnRelease").toBool(a.softStopOnRelease);
}

QJsonObject settingsToJson(const Settings &s)
{
	QJsonObject root;
	root["version"] = 1;
	QJsonArray cams;
	for (auto &c : s.cameras) {
		QJsonObject o;
		o["id"] = qs(c.id);
		o["name"] = qs(c.name);
		o["ip"] = qs(c.ip);
		o["port"] = c.port;
		o["transport"] = (int)c.transport;
		o["viscaAddress"] = c.viscaAddress;
		o["maxPanSpeed"] = c.maxPanSpeed;
		o["maxTiltSpeed"] = c.maxTiltSpeed;
		o["maxZoomSpeed"] = c.maxZoomSpeed;
		o["commandIntervalMs"] = c.commandIntervalMs;
		o["presetSlotMax"] = c.presetSlotMax;
		o["healthCheck"] = c.healthCheck;
		o["obsSource"] = qs(c.obsSource);
		o["trackCmd"] = (int)c.trackCmd;
		o["trackStatus"] = c.trackStatus;
		o["httpPort"] = c.httpPort;
		o["presetSpeedCmd"] = (int)c.presetSpeedCmd;
		o["positionInquiry"] = c.positionInquiry;
		o["featuresTested"] = c.featuresTested;
		cams.append(o);
	}
	root["cameras"] = cams;
	root["activeCameraId"] = qs(s.activeCameraId);

	QJsonObject m;
	m["pan"] = axisToJson(s.motion.pan);
	m["tilt"] = axisToJson(s.motion.tilt);
	m["zoom"] = axisToJson(s.motion.zoom);
	m["angularToleranceDeg"] = s.motion.angularToleranceDeg;
	m["priority"] = (int)s.motion.priority;
	m["lockSingleAxis"] = s.motion.lockSingleAxis;
	m["panTiltSpeedPercent"] = s.motion.panTiltSpeedPercent;
	m["zoomSpeedPercent"] = s.motion.zoomSpeedPercent;
	m["presetSpeedPercent"] = s.motion.presetSpeedPercent;
	m["presetSpeedFollowsPanTilt"] = s.motion.presetSpeedFollowsPanTilt;
	m["reducePanTiltWithZoom"] = s.motion.reducePanTiltWithZoom;
	m["zoomReductionMinPercent"] = s.motion.zoomReductionMinPercent;
	root["motion"] = m;

	QJsonObject am;
	am["panAxis"] = s.axisMap.panAxis;
	am["tiltAxis"] = s.axisMap.tiltAxis;
	am["zoomAxis"] = s.axisMap.zoomAxis;
	am["fullPanTilt"] = s.axisMap.fullPanTilt;
	am["limitDiagonal"] = s.axisMap.limitDiagonal;
	root["axisMap"] = am;

	QJsonArray binds;
	for (auto &b : s.bindings) {
		QJsonObject o;
		o["button"] = b.button;
		o["modifier"] = b.modifier;
		o["action"] = (int)b.action;
		o["parameter"] = b.parameter;
		binds.append(o);
	}
	root["bindings"] = binds;
	root["joystickName"] = qs(s.joystickName);
	root["joystickEnabled"] = s.joystickEnabled;
	root["holdMs"] = s.holdMs;

	QJsonArray names;
	for (auto &p : s.presetNames) {
		QJsonObject o;
		o["cameraId"] = qs(p.cameraId);
		o["slot"] = p.slot;
		o["name"] = qs(p.name);
		names.append(o);
	}
	root["presetNames"] = names;
	root["presetListVersion"] = 2; // presets como lista (v1.1)
	root["presetButtons"] = s.presetButtons;

	QJsonArray scenes;
	for (auto &sp : s.scenePresets) {
		QJsonObject o;
		o["scene"] = qs(sp.scene);
		o["cameraId"] = qs(sp.cameraId);
		o["slot"] = sp.slot;
		o["onPreview"] = sp.onPreview;
		o["tracking"] = sp.tracking;
		scenes.append(o);
	}
	root["scenePresets"] = scenes;
	root["scenePresetsEnabled"] = s.scenePresetsEnabled;
	root["liveWarning"] = s.liveWarning;
	root["liveLimitSpeed"] = s.liveLimitSpeed;
	root["liveSpeedPercent"] = s.liveSpeedPercent;
	root["liveGuard"] = (int)s.liveGuard;
	return root;
}

Settings settingsFromJson(const QJsonObject &root)
{
	Settings s;
	for (const auto &v : root.value("cameras").toArray()) {
		QJsonObject o = v.toObject();
		Camera c;
		c.id = ss(o.value("id").toString());
		c.name = ss(o.value("name").toString(qs(c.name)));
		c.ip = ss(o.value("ip").toString(qs(c.ip)));
		c.port = o.value("port").toInt(c.port);
		c.transport = o.value("transport").toInt(0) == 1 ? Transport::ViscaOverIp : Transport::UdpPuro;
		c.viscaAddress = o.value("viscaAddress").toInt(c.viscaAddress);
		c.maxPanSpeed = o.value("maxPanSpeed").toInt(c.maxPanSpeed);
		c.maxTiltSpeed = o.value("maxTiltSpeed").toInt(c.maxTiltSpeed);
		c.maxZoomSpeed = o.value("maxZoomSpeed").toInt(c.maxZoomSpeed);
		c.commandIntervalMs = o.value("commandIntervalMs").toInt(c.commandIntervalMs);
		c.presetSlotMax = o.value("presetSlotMax").toInt(c.presetSlotMax);
		c.healthCheck = o.value("healthCheck").toBool(c.healthCheck);
		c.obsSource = ss(o.value("obsSource").toString());
		c.trackCmd = (TrackCmd)o.value("trackCmd").toInt(0);
		c.trackStatus = o.value("trackStatus").toBool(false);
		c.httpPort = o.value("httpPort").toInt(80);
		c.presetSpeedCmd = (PresetSpeedCmd)o.value("presetSpeedCmd").toInt(0);
		c.positionInquiry = o.value("positionInquiry").toBool(false);
		c.featuresTested = o.value("featuresTested").toBool(false);
		s.cameras.push_back(c);
	}
	s.activeCameraId = ss(root.value("activeCameraId").toString());

	QJsonObject m = root.value("motion").toObject();
	axisFromJson(m.value("pan").toObject(), s.motion.pan);
	axisFromJson(m.value("tilt").toObject(), s.motion.tilt);
	axisFromJson(m.value("zoom").toObject(), s.motion.zoom);
	s.motion.angularToleranceDeg = m.value("angularToleranceDeg").toDouble(s.motion.angularToleranceDeg);
	s.motion.priority = (AxisPriority)std::max(0, std::min(2, m.value("priority").toInt(0)));
	s.motion.lockSingleAxis = m.value("lockSingleAxis").toBool(false);
	s.motion.panTiltSpeedPercent = m.value("panTiltSpeedPercent").toInt(s.motion.panTiltSpeedPercent);
	s.motion.zoomSpeedPercent = m.value("zoomSpeedPercent").toInt(s.motion.zoomSpeedPercent);
	s.motion.presetSpeedPercent = m.value("presetSpeedPercent").toInt(s.motion.presetSpeedPercent);
	s.motion.presetSpeedFollowsPanTilt = m.value("presetSpeedFollowsPanTilt").toBool(false);
	s.motion.reducePanTiltWithZoom = m.value("reducePanTiltWithZoom").toBool(s.motion.reducePanTiltWithZoom);
	s.motion.zoomReductionMinPercent = m.value("zoomReductionMinPercent").toInt(s.motion.zoomReductionMinPercent);

	QJsonObject am = root.value("axisMap").toObject();
	s.axisMap.panAxis = am.value("panAxis").toInt(s.axisMap.panAxis);
	s.axisMap.tiltAxis = am.value("tiltAxis").toInt(s.axisMap.tiltAxis);
	s.axisMap.zoomAxis = am.value("zoomAxis").toInt(s.axisMap.zoomAxis);
	s.axisMap.fullPanTilt = am.value("fullPanTilt").toBool(s.axisMap.fullPanTilt);
	s.axisMap.limitDiagonal = am.value("limitDiagonal").toBool(s.axisMap.limitDiagonal);

	if (root.contains("bindings")) {
		for (const auto &v : root.value("bindings").toArray()) {
			QJsonObject o = v.toObject();
			Binding b;
			b.button = o.value("button").toInt(-1);
			b.modifier = o.value("modifier").toInt(-1);
			b.action = (Action)o.value("action").toInt(0);
			b.parameter = o.value("parameter").toInt(0);
			s.bindings.push_back(b);
		}
	} else {
		s.bindings = Settings::defaultBindings();
	}
	s.joystickName = ss(root.value("joystickName").toString());
	s.joystickEnabled = root.value("joystickEnabled").toBool(true);
	s.holdMs = root.value("holdMs").toInt(s.holdMs);

	for (const auto &v : root.value("presetNames").toArray()) {
		QJsonObject o = v.toObject();
		PresetName p;
		p.cameraId = ss(o.value("cameraId").toString());
		p.slot = o.value("slot").toInt();
		p.name = ss(o.value("name").toString());
		s.presetNames.push_back(p);
	}
	s.presetButtons = root.value("presetButtons").toInt(s.presetButtons);
	if (root.value("presetListVersion").toInt(1) < 2) {
		// configuração da versão 1.0 (botões 1..N): vira uma lista com os mesmos números e nomes
		int n = std::max(4, std::min(32, s.presetButtons));
		for (auto &c : s.cameras)
			s.seedPresets(c.id, n);
	}
	for (const auto &v : root.value("scenePresets").toArray()) {
		QJsonObject o = v.toObject();
		ScenePreset sp;
		sp.scene = ss(o.value("scene").toString());
		sp.cameraId = ss(o.value("cameraId").toString());
		sp.slot = o.value("slot").toInt(1);
		sp.onPreview = o.value("onPreview").toBool(true);
		sp.tracking = o.value("tracking").toInt(0);
		if (!sp.scene.empty())
			s.scenePresets.push_back(sp);
	}
	s.scenePresetsEnabled = root.value("scenePresetsEnabled").toBool(true);
	s.liveWarning = root.value("liveWarning").toBool(true);
	s.liveLimitSpeed = root.value("liveLimitSpeed").toBool(true);
	s.liveSpeedPercent = root.value("liveSpeedPercent").toInt(s.liveSpeedPercent);
	s.liveGuard = (LiveGuard)root.value("liveGuard").toInt((int)s.liveGuard);
	s.normalize();
	return s;
}

QByteArray settingsBytes(const Settings &s)
{
	return QJsonDocument(settingsToJson(s)).toJson(QJsonDocument::Indented);
}

bool writeSettingsBytes(const QByteArray &data, const QString &path, QString *error)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	if (QFile::exists(path)) {
		QFile::remove(path + ".bak");
		QFile::copy(path, path + ".bak");
	}
	QSaveFile f(path);
	if (!f.open(QIODevice::WriteOnly)) {
		if (error)
			*error = f.errorString();
		return false;
	}
	f.write(data);
	if (!f.commit()) {
		if (error)
			*error = f.errorString();
		return false;
	}
	return true;
}

bool saveSettingsFile(const Settings &s, const QString &path, QString *error)
{
	return writeSettingsBytes(settingsBytes(s), path, error);
}

static bool tryLoad(const QString &path, Settings &out)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return false;
	QJsonParseError pe;
	auto doc = QJsonDocument::fromJson(f.readAll(), &pe);
	if (pe.error != QJsonParseError::NoError || !doc.isObject())
		return false;
	out = settingsFromJson(doc.object());
	return true;
}

Settings loadSettingsFile(const QString &path, QString *warning)
{
	Settings s;
	if (tryLoad(path, s))
		return s;
	bool mainExists = QFile::exists(path);
	// arquivo principal danificado OU ausente (apagado, antivírus, disco): a cópia de segurança vale nos dois casos
	if (tryLoad(path + ".bak", s)) {
		if (warning)
			*warning = mainExists
					   ? "O arquivo de configurações estava danificado; a cópia de segurança (.bak) foi usada."
					   : "O arquivo de configurações não foi encontrado; a cópia de segurança (.bak) foi usada.";
		return s;
	}
	if (mainExists && warning)
		*warning = "O arquivo de configurações estava danificado e não havia cópia de segurança; os padrões foram carregados.";
	return Settings::createDefault();
}

} // namespace ptz
