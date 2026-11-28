#include <obs.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
extern "C" {
const char *PLUGIN_NAME = "ptz-studio-obs";
const char *PLUGIN_VERSION = "1.0.0";
void obs_log(int, const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a); }
struct obs_source { std::string name; };
static obs_source srcs[3] = {{"Câmera PTZ"}, {"Câmera 2"}, {"Slides"}};
obs_source_t *obs_get_source_by_name(const char *n) { for (auto &s : srcs) if (s.name == n) return &s; return nullptr; }
bool obs_source_active(const obs_source_t *s) { return s == &srcs[0]; }
void obs_source_release(obs_source_t *) {}
const char *obs_source_get_name(const obs_source_t *s) { return s->name.c_str(); }
uint32_t obs_source_get_output_flags(const obs_source_t *) { return OBS_SOURCE_VIDEO; }
void obs_enum_sources(bool (*cb)(void *, obs_source_t *), void *p) { for (auto &s : srcs) cb(p, &s); }
void bfree(void *p) { free(p); }
static int g_sh = 0;
signal_handler_t *obs_get_signal_handler(void) { return (signal_handler_t *)&g_sh; }
void signal_handler_connect(signal_handler_t *, const char *, signal_callback_t, void *) {}
void signal_handler_disconnect(signal_handler_t *, const char *, signal_callback_t, void *) {}
bool calldata_get_string(const calldata_t *, const char *, const char **) { return false; }
char **obs_frontend_get_scene_names(void) {
  const char *n[] = {"Culto - Púlpito", "Louvor", "Avisos"};
  size_t total = 4 * sizeof(char *); for (auto s : n) total += strlen(s) + 1;
  char **out = (char **)malloc(total); char *buf = (char *)(out + 4);
  for (int i = 0; i < 3; i++) { strcpy(buf, n[i]); out[i] = buf; buf += strlen(n[i]) + 1; } out[3] = nullptr; return out;
}
}
