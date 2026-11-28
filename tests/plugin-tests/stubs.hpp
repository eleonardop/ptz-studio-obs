#pragma once
// Controle das fontes simuladas do OBS pelos testes.
namespace fake {
void addSource(const char *name, bool active);
void setActive(const char *name, bool active);
void renameSource(const char *from, const char *to); // dispara o sinal "source_rename" do OBS
} // namespace fake
