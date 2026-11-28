// PTZ Studio OBS - diagnóstico de desempenho sem custo durante o uso:
// cada thread dá nome a si mesma (aparece no Process Explorer) e, ao terminar, registra o próprio tempo de CPU.
// O resumo vai para o log do OBS ao fechar.
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include <string>

namespace ptz {
namespace perf {

// Nomeia a thread atual (máx. 15 caracteres no Linux).
void nameThread(const char *name);
// Tempo de CPU (s) já gasto pela thread atual.
double threadCpuSeconds();
// Registra o tempo de CPU de uma thread que está terminando.
void record(const std::string &name, double cpuSeconds);
// Soma avulsa (ex.: tempo gasto pelo painel na thread da tela).
void addUiSeconds(double s);
// Resumo legível; uptimeSeconds = tempo em que o plug-in esteve ligado.
std::string report(double uptimeSeconds);
void reset();

// Registra automaticamente ao sair do escopo (use no início do corpo de cada thread).
struct ThreadScope {
	std::string name;
	explicit ThreadScope(const char *n) : name(n) { nameThread(n); }
	~ThreadScope() { record(name, threadCpuSeconds()); }
};

} // namespace perf
} // namespace ptz
