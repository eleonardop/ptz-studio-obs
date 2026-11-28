// Funções do OBS simuladas para os testes: fontes com "no ar" controlado pelo teste e o sinal de renomear.
#include "stubs.hpp"

#include <obs.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct obs_source {
	std::string name;
	bool active = false;
};

static std::vector<obs_source *> &srcs()
{
	static std::vector<obs_source *> v;
	return v;
}
static signal_callback_t g_renameCb = nullptr;
static void *g_renameData = nullptr;
static int g_signalHandler = 0;

namespace fake {
void addSource(const char *name, bool active)
{
	auto *s = new obs_source;
	s->name = name;
	s->active = active;
	srcs().push_back(s);
}
void setActive(const char *name, bool active)
{
	for (auto *s : srcs())
		if (s->name == name)
			s->active = active;
}
void renameSource(const char *from, const char *to)
{
	for (auto *s : srcs())
		if (s->name == from)
			s->name = to;
	if (!g_renameCb)
		return;
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "prev_name", from);
	calldata_set_string(&cd, "new_name", to);
	g_renameCb(g_renameData, &cd);
	calldata_free(&cd);
}
} // namespace fake

extern "C" {
const char *PLUGIN_NAME = "ptz-studio-obs";
const char *PLUGIN_VERSION = "teste";
void obs_log(int, const char *f, ...)
{
	va_list a;
	va_start(a, f);
	std::fprintf(stderr, "    [log] ");
	std::vfprintf(stderr, f, a);
	std::fputc('\n', stderr);
	va_end(a);
}
obs_source_t *obs_get_source_by_name(const char *n)
{
	for (auto *s : srcs())
		if (s->name == n)
			return s;
	return nullptr;
}
bool obs_source_active(const obs_source_t *s)
{
	return s->active;
}
void obs_source_release(obs_source_t *) {}
const char *obs_source_get_name(const obs_source_t *s)
{
	return s->name.c_str();
}
uint32_t obs_source_get_output_flags(const obs_source_t *)
{
	return OBS_SOURCE_VIDEO;
}
void obs_enum_sources(bool (*cb)(void *, obs_source_t *), void *p)
{
	for (auto *s : srcs())
		cb(p, s);
}
void bfree(void *p)
{
	free(p);
}
void *bmalloc(size_t n)
{
	return malloc(n);
}
void *brealloc(void *p, size_t n)
{
	return realloc(p, n);
}
char **obs_frontend_get_scene_names(void)
{
	char **out = (char **)malloc(sizeof(char *));
	out[0] = nullptr;
	return out;
}
// calldata simplificado (só texto), suficiente para o sinal de renomear
static std::map<const calldata_t *, std::map<std::string, std::string>> g_cd;
void calldata_set_data(calldata_t *data, const char *name, const void *in, size_t size)
{
	g_cd[data][name] = in ? std::string((const char *)in, size ? size - 1 : 0) : std::string();
}
bool calldata_get_string(const calldata_t *data, const char *name, const char **str)
{
	auto &m = g_cd[data];
	auto it = m.find(name);
	if (it == m.end())
		return false;
	*str = it->second.c_str();
	return true;
}
signal_handler_t *obs_get_signal_handler(void)
{
	return (signal_handler_t *)&g_signalHandler;
}
void signal_handler_connect(signal_handler_t *, const char *signal, signal_callback_t cb, void *data)
{
	if (std::strcmp(signal, "source_rename") == 0) {
		g_renameCb = cb;
		g_renameData = data;
	}
}
void signal_handler_disconnect(signal_handler_t *, const char *signal, signal_callback_t, void *)
{
	if (std::strcmp(signal, "source_rename") == 0)
		g_renameCb = nullptr;
}
}
