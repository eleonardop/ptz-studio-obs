// PTZ Studio OBS - leitura e gravação das configurações (JSON)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "../core/settings.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace ptz {

QJsonObject settingsToJson(const Settings &s);
Settings settingsFromJson(const QJsonObject &o);

QByteArray settingsBytes(const Settings &s);
// Grava bytes já prontos (pode ser chamada fora da thread da tela)
bool writeSettingsBytes(const QByteArray &data, const QString &path, QString *error = nullptr);
// Gravação atômica (arquivo temporário + troca) com cópia de segurança .bak
bool saveSettingsFile(const Settings &s, const QString &path, QString *error = nullptr);
Settings loadSettingsFile(const QString &path, QString *warning = nullptr);

inline QString qs(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}
inline std::string ss(const QString &s)
{
	return s.toUtf8().toStdString();
}

} // namespace ptz
