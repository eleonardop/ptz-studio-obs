// PTZ Studio OBS - testes do lado OBS/Qt (fora do OBS: funções do OBS simuladas, Qt sem tela).
// Proteção de cena com a câmera no ar, painel (Home, botões de segurar, confirmação no ar, foco) e
// gravação das configurações. Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "plugin/config-store.hpp"
#include "plugin/plugin-state.hpp"
#include "plugin/ptz-dock.hpp"
#include "stubs.hpp"

#include <QAbstractButton>
#include <QCheckBox>
#include <QApplication>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QTest>
#include <QTimer>
#include <QToolButton>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

using namespace ptz;

static int g_fail = 0;
static void check(bool ok, const char *m)
{
	if (!ok)
		g_fail++;
	std::printf("  %s %s\n", ok ? "[ok]    " : "[FALHOU]", m);
}

// ---------------------------------------------------------------- câmera simulada
struct Cam {
	int fd = -1;
	std::thread th;
	std::atomic<bool> run{true};
	std::atomic<int> recalls{0}, homes{0}, moves{0}, stops{0};
	std::atomic<int> trackOns{0}, trackOffs{0}, lastGrade{-1};
	std::atomic<bool> tracking{false};
	std::atomic<double> lastRecallAt{0}, lastTrackOnAt{0};
	std::atomic<int> lastPT{0}; // 1 movimento, 2 parada
	std::mutex mu;
	std::vector<double> stopTimes;
	explicit Cam(int port)
	{
		fd = ::socket(AF_INET, SOCK_DGRAM, 0);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		::bind(fd, (sockaddr *)&a, sizeof a);
		th = std::thread([this] {
			while (run) {
				pollfd pf{fd, POLLIN, 0};
				if (::poll(&pf, 1, 20) <= 0)
					continue;
				uint8_t b[256];
				sockaddr_in fr{};
				socklen_t l = sizeof fr;
				auto n = ::recvfrom(fd, b, sizeof b, 0, (sockaddr *)&fr, &l);
				if (n <= 0)
					continue;
				auto reply = [&](std::vector<uint8_t> r) { ::sendto(fd, r.data(), r.size(), 0, (sockaddr *)&fr, l); };
				if (b[1] == 0x09) {
					if (n > 3 && b[3] == 0x47)
						reply({0x90, 0x50, 0x01, 0x00, 0x00, 0x00, 0xFF});
					else if (n > 4 && b[2] == 0x7E && b[3] == 0x11 && b[4] == 0x54)
						reply({0x90, 0x50, uint8_t(tracking ? 2 : 3), 0xFF});
					else
						reply({0x90, 0x50, 0, 1, 5, 0x10, 0, 1, 2, 0xFF});
					continue;
				}
				if (n == 6 && b[1] == 0x0A && b[2] == 0x11 && b[3] == 0x54) { // rastreamento por IA
					tracking = b[4] == 2;
					if (b[4] == 2) {
						trackOns++;
						lastTrackOnAt = monoNow();
					} else
						trackOffs++;
				}
				if (n == 6 && b[1] == 0x01 && b[2] == 0x06 && b[3] == 0x01) // velocidade do preset
					lastGrade = b[4];
				if (n == 7 && b[3] == 0x3F && b[4] == 0x02) {
					recalls++;
					lastRecallAt = monoNow();
				}
				if (n == 5 && b[2] == 0x06 && b[3] == 0x04)
					homes++;
				if (n == 9 && b[2] == 0x06 && b[3] == 0x01) {
					bool stop = b[6] == 3 && b[7] == 3;
					lastPT = stop ? 2 : 1;
					(stop ? stops : moves)++;
					if (stop) {
						std::lock_guard<std::mutex> g(mu);
						stopTimes.push_back(monoNow());
					}
				}
				reply({0x90, 0x41, 0xFF});
				reply({0x90, 0x51, 0xFF});
			}
		});
	}
	~Cam()
	{
		run = false;
		th.join();
		::close(fd);
	}
	double firstStopAfter(double t0)
	{
		std::lock_guard<std::mutex> g(mu);
		for (double t : stopTimes)
			if (t >= t0)
				return (t - t0) * 1000.0;
		return -1;
	}
};

static QString g_preview;

static void wait(int ms)
{
	QTest::qWait(ms);
}

static Settings base(const char *source)
{
	Settings s = PluginState::get().settings();
	s.cameras.resize(1);
	s.cameras[0].ip = "127.0.0.1";
	s.cameras[0].port = 16301;
	s.cameras[0].obsSource = source;
	s.cameras[0].name = "Câmera 1";
	s.joystickEnabled = false;
	s.scenePresets.clear();
	s.scenePresets.push_back({"Louvor", s.cameras[0].id, 2, true});
	s.scenePresetsEnabled = true;
	s.liveGuard = LiveGuard::Confirmar;
	return s;
}

static void testScenes(Cam &cam)
{
	auto &st = PluginState::get();
	std::printf("\n[A] Preset de cena na Prévia (Modo Estúdio) com a câmera no ar\n");
	struct Case {
		const char *src;
		bool live;
		const char *desc;
		bool sent;
	} cases[] = {
		{"Câmera PTZ", true, "fonte escolhida e câmera no Programa: NÃO envia", false},
		{"", true, "\"Fonte no OBS\" não escolhida: NÃO envia (na dúvida, está no ar)", false},
		{"Câmera PTZ (antigo)", true, "fonte com nome que não existe mais: NÃO envia", false},
		{"Câmera PTZ", false, "fonte escolhida e câmera fora do ar: envia", true},
	};
	for (auto &c : cases) {
		fake::setActive("Câmera PTZ", c.live);
		st.apply(base(c.src));
		st.refreshLive();
		g_preview = "Louvor";
		int before = cam.recalls;
		st.onSceneChanged(true, "Louvor", true);
		wait(400);
		check((cam.recalls > before) == c.sent, c.desc);
	}
	st.apply(base(""));
	st.refreshLive();
	check(!st.sourceWarning().isEmpty(), "sem fonte: o painel mostra um aviso para escolher a fonte");
	st.apply(base("Câmera PTZ"));
	st.refreshLive();
	check(st.sourceWarning().isEmpty(), "fonte certa: nenhum aviso");

	std::printf("\n[B] Preset bloqueado vai quando a câmera sai do ar (cena ainda na Prévia)\n");
	fake::setActive("Câmera PTZ", true);
	st.refreshLive();
	int before = cam.recalls;
	g_preview = "Louvor";
	st.onSceneChanged(true, "Louvor", true);
	wait(300);
	check(cam.recalls == before && st.pendingScenePresets() == 1, "câmera no ar: preset esperando");
	fake::setActive("Câmera PTZ", false); // outra câmera foi para o Programa
	st.refreshLive();
	wait(300);
	check(cam.recalls == before + 1 && st.pendingScenePresets() == 0, "câmera saiu do ar: preset enviado");
	fake::setActive("Câmera PTZ", true);
	st.refreshLive();
	st.onSceneChanged(true, "Louvor", true);
	g_preview = "Avisos";
	st.onSceneChanged(true, "Avisos", true); // a Prévia mudou de cena
	fake::setActive("Câmera PTZ", false);
	st.refreshLive();
	wait(300);
	check(cam.recalls == before + 1 && st.pendingScenePresets() == 0, "a Prévia mudou: o preset antigo não é mais enviado");

	std::printf("\n[C] Fonte renomeada no OBS\n");
	fake::renameSource("Câmera PTZ", "Câmera Púlpito");
	wait(100);
	check(st.settings().cameras[0].obsSource == "Câmera Púlpito", "a câmera passa a usar o novo nome sozinha");
	fake::renameSource("Câmera Púlpito", "Câmera PTZ");
	wait(100);
}

static void testPersistence()
{
	std::printf("\n[D] Arquivo de configurações\n");
	QString dir = QDir::tempPath() + "/ptz-plugin-tests";
	QDir().mkpath(dir);
	QString p = dir + "/config.json";
	QFile::remove(p);
	QFile::remove(p + ".bak");
	Settings s = Settings::createDefault();
	std::string cam = s.cameras[0].id;
	s.presetNames.push_back(PresetName{cam, 7, "Santa Ceia"});
	saveSettingsFile(s, p);
	saveSettingsFile(s, p); // a anterior vira .bak
	QFile::remove(p);
	QString w;
	Settings r = loadSettingsFile(p, &w);
	check(r.presetName(cam, 7) == "Santa Ceia" && !w.isEmpty(), "arquivo principal sumiu: recupera da cópia (.bak) e avisa");
	{
		QFile f(p);
		f.open(QIODevice::WriteOnly);
		f.write("{\"cameras\": [ {\"id\": ");
	}
	w.clear();
	r = loadSettingsFile(p, &w);
	check(r.presetName(cam, 7) == "Santa Ceia" && !w.isEmpty(), "arquivo principal danificado: recupera da cópia (.bak)");
	QFile::remove(p);
	QFile::remove(p + ".bak");
	w.clear();
	r = loadSettingsFile(p, &w);
	check(w.isEmpty(), "primeira instalação (nenhum arquivo): padrões, sem aviso");
	check(r.joystickEnabled, "primeira instalação: joystick ativo");
	{
		QFile f(p); // arquivo de uma versão antiga, sem a preferência do joystick
		f.open(QIODevice::WriteOnly);
		f.write("{\"cameras\": []}");
	}
	r = loadSettingsFile(p, &w);
	check(r.joystickEnabled, "arquivo antigo (sem a preferência): joystick ativo, como antes");
	QFile::remove(p);
}

static QToolButton *findTip(QWidget *root, const QString &startsWith)
{
	for (auto *b : root->findChildren<QToolButton *>())
		if (b->toolTip().startsWith(startsWith))
			return b;
	return nullptr;
}

static void answerNextDialog(QMessageBox::StandardButton which, int afterMs = 300)
{
	QTimer::singleShot(afterMs, [which] {
		if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
			if (auto *b = mb->button(which))
				b->click();
	});
}

static void testDock(Cam &cam)
{
	auto &st = PluginState::get();
	fake::setActive("Câmera PTZ", false);
	st.apply(base("Câmera PTZ"));
	st.refreshLive();
	QMainWindow mw;
	auto *dw = new QDockWidget("PTZ Studio", &mw);
	auto *dock = new PtzDock(dw);
	dw->setWidget(dock);
	mw.addDockWidget(Qt::RightDockWidgetArea, dw);
	auto *pdw = new QDockWidget("PTZ Presets", &mw);
	auto *presets = new PtzPresetsDock(pdw);
	pdw->setWidget(presets);
	mw.addDockWidget(Qt::RightDockWidgetArea, pdw);
	mw.resize(900, 700);
	mw.show();
	QApplication::setActiveWindow(&mw);
	(void)QTest::qWaitForWindowExposed(&mw);
	wait(1500); // câmera conecta

	QToolButton *home = findTip(dock, "Posição inicial");
	QToolButton *right = findTip(dock, "Direita");
	QToolButton *af = nullptr;
	for (auto *b : dock->findChildren<QToolButton *>())
		if (b->text() == "AF")
			af = b;
	if (!home || !right || !af) {
		check(false, "botões do painel encontrados");
		return;
	}

	std::printf("\n[E] Home no centro das setas\n");
	int h0 = cam.homes;
	QTest::mouseClick(home, Qt::LeftButton);
	wait(400);
	check(cam.homes == h0, "um clique rápido NÃO manda a câmera ao Home");
	QTest::mousePress(home, Qt::LeftButton);
	wait(800);
	QTest::mouseRelease(home, Qt::LeftButton);
	wait(300);
	check(cam.homes == h0 + 1, "segurando meio segundo: vai ao Home (uma vez)");

	std::printf("\n[F] Seta segurada com o mouse\n");
	wait(600);
	int m0 = cam.moves;
	QTest::mousePress(right, Qt::LeftButton);
	wait(1500);
	check(cam.lastPT == 1 && cam.moves > m0, "segurando 1,5 s: continua andando (as confirmações chegam)");
	QTest::mouseRelease(right, Qt::LeftButton);
	wait(300);
	check(cam.lastPT == 2, "soltar: para");

	std::printf("\n[G] Seta segurada e a janela do OBS perde o foco (Alt+Tab, aviso do Windows)\n");
	QTest::mousePress(right, Qt::LeftButton);
	wait(400);
	double t0 = monoNow();
	emit qApp->applicationStateChanged(Qt::ApplicationInactive);
	wait(400);
	double ms = cam.firstStopAfter(t0);
	std::printf("  parada %.0f ms depois de perder o foco\n", ms);
	check(ms >= 0 && ms < 200 && cam.lastPT == 2, "a câmera para na hora");
	check(!right->isDown(), "o botão não fica preso apertado");
	QTest::mouseRelease(right, Qt::LeftButton);
	wait(200);

	std::printf("\n[H] Seta segurada e uma janela abre por cima do painel\n");
	QTest::mousePress(right, Qt::LeftButton);
	wait(400);
	t0 = monoNow();
	QMessageBox box(QMessageBox::Information, "Aviso", "Outra janela", QMessageBox::Ok, &mw);
	box.setModal(true);
	box.show();
	wait(400);
	ms = cam.firstStopAfter(t0);
	std::printf("  parada %.0f ms depois de a janela abrir\n", ms);
	check(ms >= 0 && ms < 300 && cam.lastPT == 2, "a câmera para");
	box.close();
	QTest::mouseRelease(right, Qt::LeftButton);
	wait(200);

	std::printf("\n[I] Seta segurada e a tela do OBS trava por 1,2 s\n");
	QTest::mousePress(right, Qt::LeftButton);
	wait(400);
	t0 = monoNow();
	std::this_thread::sleep_for(std::chrono::milliseconds(1200)); // thread da tela parada (nenhum evento)
	ms = cam.firstStopAfter(t0);
	std::printf("  parada %.0f ms depois de a tela travar\n", ms);
	check(ms >= 0 && ms < 800, "o motor para sozinho em menos de 0,8 s (sem confirmação do painel)");
	wait(600);
	check(cam.lastPT == 1, "a tela voltou e o botão continua apertado: volta a andar");
	QTest::mouseRelease(right, Qt::LeftButton);
	wait(300);
	check(cam.lastPT == 2, "soltar: para");

	std::printf("\n[J] Preset com a câmera no ar (pedir confirmação)\n");
	fake::setActive("Câmera PTZ", true);
	st.refreshLive();
	wait(300);
	auto *list = presets->findChild<QListWidget *>();
	QListWidgetItem *item = list ? list->item(0) : nullptr;
	if (!item) {
		check(false, "lista de presets com itens");
		return;
	}
	int r0 = cam.recalls;
	QRect rect = list->visualItemRect(item);
	answerNextDialog(QMessageBox::No);
	QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
	wait(600);
	check(cam.recalls == r0, "respondeu \"Não\": a câmera não se move");
	answerNextDialog(QMessageBox::Yes);
	QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
	wait(600);
	check(cam.recalls == r0 + 1, "respondeu \"Sim\": vai ao preset");
	fake::setActive("Câmera PTZ", false);
	st.refreshLive();

	std::printf("\n[K] Foco automático mudado pelo controle/atalho\n");
	st.engine().autoFocus(false);
	wait(500);
	check(!af->isChecked(), "o botão AF do painel acompanha (desligado)");
	st.engine().autoFocus(true);
	wait(500);
	check(af->isChecked(), "o botão AF do painel acompanha (ligado)");

	std::printf("\n[L] Botão IA (rastreamento) conforme o teste de recursos\n");
	QToolButton *ai = nullptr;
	for (auto *b : dock->findChildren<QToolButton *>())
		if (b->text() == "IA")
			ai = b;
	auto *presetFollow = dock->findChild<QCheckBox *>();
	if (!ai || !presetFollow) {
		check(false, "botão IA e caixa do preset encontrados");
		return;
	}
	auto setCam = [&](auto f) {
		Settings s = st.settings();
		f(s.cameras[0]);
		st.apply(s);
		wait(500);
	};
	setCam([](Camera &c) {
		c.featuresTested = false;
		c.trackCmd = TrackCmd::Nenhum;
		c.presetSpeedCmd = PresetSpeedCmd::Nenhum;
	});
	check(ai->isVisible() && ai->toolTip().contains("teste"), "câmera não testada: IA aparece apagado, pedindo o teste");
	check(!presetFollow->isVisible(), "barra Preset escondida (velocidade do preset não testada)");
	setCam([](Camera &c) { c.featuresTested = true; });
	check(!ai->isVisible(), "testada e sem rastreamento: o botão IA some");
	setCam([](Camera &c) {
		c.trackCmd = TrackCmd::Visca54;
		c.trackStatus = true;
		c.presetSpeedCmd = PresetSpeedCmd::Visca0601;
	});
	check(ai->isVisible() && !ai->isChecked(), "com rastreamento: botão IA aparece desligado");
	check(presetFollow->isVisible(), "com velocidade do preset: barra Preset e caixa aparecem");
	int on0 = cam.trackOns;
	QTest::mouseClick(ai, Qt::LeftButton);
	wait(500);
	check(cam.trackOns == on0 + 1 && ai->isChecked(), "clique: a câmera liga o rastreamento e o botão acende");
	int off0 = cam.trackOffs;
	QTest::mousePress(right, Qt::LeftButton);
	wait(400);
	QTest::mouseRelease(right, Qt::LeftButton);
	wait(500);
	check(cam.trackOffs == off0 + 1 && !ai->isChecked(), "seta apertada: o rastreamento desliga e o botão apaga");
	// o "desligar" do operador é conferido pela leitura (~1,6 s) e reenviado se a câmera ainda rastrear;
	// o controle remoto da câmera (F3) vem depois dessa conferência
	wait(2500);
	cam.tracking = true;
	wait(3000);
	check(ai->isChecked(), "ligado pelo controle remoto: o botão acende sozinho");
	QTest::mouseClick(ai, Qt::LeftButton);
	wait(500);
	check(!cam.tracking && !ai->isChecked(), "clique de novo: desliga");

	std::printf("\n[M] Velocidade do preset: barra própria e \"mesma do controle\"\n");
	{
		Settings s = st.settings();
		s.motion.presetSpeedPercent = 50;
		s.motion.presetSpeedFollowsPanTilt = false;
		s.motion.panTiltSpeedPercent = 65;
		s.motion.pan.maxSpeed = 12;
		st.apply(s);
		wait(400);
	}
	st.engine().uiRecallPreset(2);
	wait(300);
	check(cam.lastGrade == 12, "barra Preset em 50%: grau 12 enviado antes do preset");
	presetFollow->click();
	wait(800);
	check(st.settings().motion.presetSpeedFollowsPanTilt, "caixa marcada fica gravada");
	st.engine().uiRecallPreset(3);
	wait(300);
	check(cam.lastGrade == 8, "caixa marcada: grau do analógico todo inclinado (12 × 65% = 8)");
	presetFollow->click();
	wait(800);

	std::printf("\n[N] Cena no Programa com \"Ligar o rastreamento\" depois do preset\n");
	{
		Settings s = st.settings();
		s.cameras[0].positionInquiry = false; // sem leitura de posição: espera 3 s
		s.scenePresets.clear();
		s.scenePresets.push_back({"Pregação", s.cameras[0].id, 4, false, 1});
		st.apply(s);
		wait(300);
	}
	on0 = cam.trackOns;
	st.onSceneChanged(false, "Pregação", true);
	wait(4000);
	double gap = cam.lastTrackOnAt - cam.lastRecallAt;
	std::printf("  rastreamento ligado %.1f s depois do preset\n", gap);
	check(cam.trackOns == on0 + 1 && gap >= 2.5, "preset primeiro; o rastreamento liga depois de a câmera chegar");
	st.engine().setTracking("", false);
	wait(300);

	std::printf("\n[O] \"No ar\" que o plug-in passa ao motor, inclusive \"sem saber\" (R08)\n");
	std::string camId = st.settings().cameras[0].id;
	auto liveWith = [&](const char *src, bool live) {
		fake::setActive("Câmera PTZ", live);
		Settings s = st.settings();
		s.cameras[0].obsSource = src;
		st.apply(s);
		st.refreshLive();
		wait(200);
		return st.engine().liveInfo(camId);
	};
	check(liveWith("", false) == LiveInfo::Desconhecido, "sem \"Fonte no OBS\": o motor recebe \"sem saber\"");
	check(liveWith("Câmera PTZ (antigo)", false) == LiveInfo::Desconhecido, "fonte que não existe mais: \"sem saber\"");
	check(liveWith("Câmera PTZ", true) == LiveInfo::NoAr, "fonte no Programa: \"no ar\"");
	check(liveWith("Câmera PTZ", false) == LiveInfo::Fora, "fonte fora do Programa: \"fora do ar\"");

	std::printf("\n[P] Cena com \"Desligar o rastreamento\" e a câmera no ar (R17)\n");
	liveWith("Câmera PTZ", true);
	st.engine().setTracking("", true, Engine::Ask::Confirmado);
	wait(500);
	check(cam.tracking, "IA ligada com a câmera no ar (confirmado)");
	{
		Settings s = st.settings();
		s.scenePresets.clear();
		s.scenePresets.push_back({"Final", s.cameras[0].id, -1, true, 2}); // na Prévia: só desligar a IA
		st.apply(s);
		wait(200);
	}
	int offs0 = cam.trackOffs;
	g_preview = "Final";
	st.onSceneChanged(true, "Final", true);
	wait(300);
	check(cam.trackOffs == offs0 + 1 && !cam.tracking, "câmera no ar: o \"desligar\" da cena vai na hora");
	liveWith("Câmera PTZ", false);

	std::printf("\n[Q] Botão do joystick (ativo/desativado): um clique alterna e grava na hora\n");
	QToolButton *joy = nullptr;
	for (auto *b : dock->findChildren<QToolButton *>())
		if (b->accessibleName().startsWith("Joystick"))
			joy = b;
	if (!joy) {
		check(false, "botão do joystick encontrado");
		return;
	}
	QString stateFile = QDir::tempPath() + "/ptz-plugin-tests/state.json";
	check(joy->text().isEmpty() && !joy->icon().isNull(), "só um ícone, sem texto");
	check(joy->width() <= 30 && joy->height() <= 30, "do tamanho do botão IA (não aumenta o painel)");
	for (int k = 0; k < 2; k++) {
		bool before = st.settings().joystickEnabled;
		QTest::mouseClick(joy, Qt::LeftButton);
		wait(700);
		bool now = st.settings().joystickEnabled;
		check(now == !before, now ? "um clique ativa o joystick" : "um clique desativa o joystick");
		check(joy->accessibleName() == (now ? "Joystick ativo" : "Joystick desativado"), "o botão mostra o estado");
		check(loadSettingsFile(stateFile).joystickEnabled == now,
		      "gravado na hora: ao abrir o OBS de novo, o estado continua o mesmo");
		if (!now)
			check(joy->toolTip().contains("PTZ Studio Windows"), "desativado: a dica diz que o GameSir ficou livre");
	}
}

int main(int argc, char **argv)
{
	qputenv("QT_QPA_PLATFORM", "offscreen");
	QApplication app(argc, argv);
	fake::addSource("Câmera PTZ", false);
	fake::addSource("Slides", true);
	Cam cam(16301);
	auto &st = PluginState::get();
	QString dir = QDir::tempPath() + "/ptz-plugin-tests";
	QDir().mkpath(dir);
	QFile::remove(dir + "/state.json");
	st.load(dir + "/state.json");
	st.setPreviewSceneProvider([] { return g_preview; });
	st.apply(base("Câmera PTZ"));
	st.start(nullptr);
	wait(1200);

	testScenes(cam);
	testPersistence();
	testDock(cam);

	st.shutdown();
	std::printf("\nRESULTADO: %d falha(s)\n", g_fail);
	return g_fail ? 1 : 0;
}
