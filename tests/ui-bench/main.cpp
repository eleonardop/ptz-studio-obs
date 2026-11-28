// PTZ Studio OBS - medição do painel Qt (fora do OBS, plataforma "offscreen", funções do OBS simuladas).
// Mede a thread da tela (a mesma do OBS): CPU, repinturas por segundo e alocações por segundo,
// com o painel visível e escondido, com uma câmera simulada conectada.
#include "plugin/plugin-state.hpp"
#include "plugin/ptz-dock.hpp"
#include <QApplication>
#include <QDockWidget>
#include <QMainWindow>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <new>
#include <sys/syscall.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
using namespace ptz;

static std::atomic<long long> g_allocs{0};
static thread_local bool t_count = false;
void *operator new(size_t n) { if (t_count) g_allocs++; void *p = std::malloc(n ? n : 1); if (!p) throw std::bad_alloc(); return p; }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }

static long long threadCpuNs() {
  std::ifstream f("/proc/self/task/" + std::to_string((long)syscall(SYS_gettid)) + "/schedstat");
  long long ns = 0; f >> ns; return ns;
}
struct PaintCounter : QObject {
  long long n = 0;
  bool eventFilter(QObject *o, QEvent *e) override { if (e->type() == QEvent::Paint) n++; return QObject::eventFilter(o, e); }
};

int main(int argc, char **argv) {
  // câmera simulada
  std::thread([] {
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(15361);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); ::bind(fd, (sockaddr *)&a, sizeof a);
    for (;;) { uint8_t b[512]; sockaddr_in fr{}; socklen_t l = sizeof fr; auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&fr, &l);
      if (n > 3 && b[1] == 0x09) { uint8_t z[] = {0x90,0x50,1,0,0,0,0xFF}; uint8_t v[] = {0x90,0x50,0,1,5,0x10,0,1,2,0xFF};
        if (b[3] == 0x47) ::sendto(fd, z, sizeof z, 0, (sockaddr *)&fr, l); else ::sendto(fd, v, sizeof v, 0, (sockaddr *)&fr, l); }
      else if (n > 0) { uint8_t k[] = {0x90,0x41,0xFF}; ::sendto(fd, k, 3, 0, (sockaddr *)&fr, l); } }
  }).detach();

  QApplication app(argc, argv);
  double secs = argc > 1 ? std::atof(argv[1]) : 10;
  auto &st = PluginState::get();
  st.load("/tmp/ptz-uibench/config.json");
  Settings s = Settings::createDefault();
  s.cameras[0].ip = "127.0.0.1"; s.cameras[0].port = 15361; s.cameras[0].obsSource = "Câmera PTZ";
  s.joystickEnabled = false;
  st.apply(s); st.start(nullptr);
  QMainWindow mw; auto *dw = new QDockWidget("PTZ Studio", &mw); auto *dock = new PtzDock(dw); dw->setWidget(dock);
  mw.addDockWidget(Qt::LeftDockWidgetArea, dw); mw.resize(340, 800); mw.show();
  PaintCounter pc; app.installEventFilter(&pc);
  t_count = true;

  struct Phase { const char *name; double cpu, paints, allocs; };
  std::vector<Phase> res;
  auto run = [&](const char *name, std::function<void()> setup, std::function<void()> next) {
    setup();
    QTimer::singleShot(1500, [&, name, next] {
      long long c0 = threadCpuNs(), p0 = pc.n, a0 = g_allocs.load();
      QTimer::singleShot(int(secs * 1000), [&, name, next, c0, p0, a0] {
        res.push_back({name, (threadCpuNs() - c0) / 1e9 / secs * 100, (pc.n - p0) / secs, (g_allocs.load() - a0) / secs});
        next();
      });
    });
  };
  run("Painel visível, câmera parada", [] {}, [&] {
    run("Painel escondido", [&] { dw->hide(); }, [&] {
      run("Painel visível, enquanto a câmera se move (setas)", [&] { dw->show(); st.engine().setUiArrow(1, 0); }, [&] {
        st.engine().setUiArrow(0, 0);
        std::printf("\n%-52s %12s %12s %10s\n", "Thread da tela (OBS)", "CPU(1núc)", "Repinturas/s", "Aloc./s");
        for (auto &r : res) std::printf("%-52s %11.3f%% %12.1f %10.0f\n", r.name, r.cpu, r.paints, r.allocs);
        st.shutdown(); app.quit();
      });
    });
  });
  return app.exec();
}
