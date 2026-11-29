// PTZ Studio OBS - interface do controle físico (implementação DirectInput no Windows)
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "input.hpp"

#include <memory>
#include <string>
#include <vector>

namespace ptz {

class Joystick {
public:
	virtual ~Joystick() = default;
	// Chamado sempre na mesma thread (a do ciclo de controle).
	virtual void setWindow(void *nativeWindow) = 0;
	virtual void setPreferred(const std::string &name) = 0;
	// Lê o estado. Falso = nenhum controle conectado (ou leitura falhou).
	virtual bool poll(InputSnapshot &out) = 0;
	virtual bool connected() const = 0;
	virtual std::string name() const = 0;
	virtual std::vector<std::string> deviceNames() = 0;
	virtual void shutdown() = 0;
	// "Joystick desativado" no painel: solta o controle de verdade (fecha o dispositivo e o DirectInput do ciclo),
	// para outro programa usar o mesmo GameSir. A busca de controles (DirectInput) pode continuar viva, dormindo, sem
	// nenhum dispositivo aberto. Não espera nada (o ciclo de controle não para). O próximo poll() abre tudo de novo,
	// do zero (nenhum valor antigo é reaproveitado).
	virtual void suspend() { shutdown(); }
};

std::unique_ptr<Joystick> createJoystick();

} // namespace ptz
