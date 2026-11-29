// PTZ Studio OBS - janela de configurações
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "settings-dialog.hpp"
#include "config-store.hpp"
#include "plugin-state.hpp"
#include "ptz-dock.hpp"

#include "../core/controller.hpp"
#include "../core/features.hpp"
#include "../core/input.hpp"
#include "../core/net.hpp"

#include <obs-frontend-api.h>
#include <obs.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QFrame>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace ptz {

namespace {

const char *kAxisNames[] = {"X", "Y", "Z", "Rot X", "Rot Y", "Rot Z", "Slider 1", "Slider 2"};

void fillAxisCombo(QComboBox *c)
{
	c->addItem("(nenhum)", -1);
	for (int i = 0; i < 8; i++)
		c->addItem(QString("Eixo %1").arg(kAxisNames[i]), i);
}

void selectData(QComboBox *c, const QVariant &v)
{
	int i = c->findData(v);
	c->setCurrentIndex(i >= 0 ? i : 0);
}

QStringList obsVideoSources()
{
	QStringList out;
	obs_enum_sources(
		[](void *p, obs_source_t *src) {
			auto *list = static_cast<QStringList *>(p);
			if (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) {
				const char *n = obs_source_get_name(src);
				if (n && *n)
					list->append(QString::fromUtf8(n));
			}
			return true;
		},
		&out);
	out.sort(Qt::CaseInsensitive);
	return out;
}

QStringList obsSceneNames()
{
	QStringList out;
	char **names = obs_frontend_get_scene_names();
	if (names) {
		for (char **n = names; *n; n++)
			out.append(QString::fromUtf8(*n));
		bfree(names);
	}
	return out;
}

QString transportName(Transport t)
{
	return t == Transport::ViscaOverIp ? "VISCA over IP (cabeçalho Sony)" : "VISCA por UDP (puro)";
}

QSpinBox *spin(int lo, int hi, int v = 0, const QString &suffix = QString())
{
	auto *s = new QSpinBox();
	s->setRange(lo, hi);
	s->setValue(v);
	if (!suffix.isEmpty())
		s->setSuffix(suffix);
	return s;
}

QDoubleSpinBox *dspin(double lo, double hi, double step, int decimals, const QString &suffix = QString())
{
	auto *s = new QDoubleSpinBox();
	s->setRange(lo, hi);
	s->setSingleStep(step);
	s->setDecimals(decimals);
	if (!suffix.isEmpty())
		s->setSuffix(suffix);
	return s;
}

QLabel *hint(const QString &text)
{
	auto *l = new QLabel(text);
	l->setWordWrap(true);
	l->setStyleSheet("QLabel{color:palette(mid);}");
	return l;
}

} // namespace

SettingsDialog::SettingsDialog(QWidget *parent) : QDialog(parent)
{
	setWindowTitle("PTZ Studio – Configurações");
	setAttribute(Qt::WA_DeleteOnClose);
	resize(820, 640);
	s_ = PluginState::get().settings();

	auto *root = new QVBoxLayout(this);
	tabs_ = new QTabWidget(this);
	{
		auto *sc = new QScrollArea();
		sc->setWidgetResizable(true);
		sc->setFrameShape(QFrame::NoFrame);
		sc->setWidget(buildCameras());
		tabs_->addTab(sc, "Câmeras");
	}
	tabs_->addTab(buildController(), "Controle e mapeamento");
	tabs_->addTab(buildMotion(), "Movimento");
	tabs_->addTab(buildScenes(), "Cenas e ao vivo");
	root->addWidget(tabs_);

	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply, this);
	bb->button(QDialogButtonBox::Ok)->setText("OK");
	bb->button(QDialogButtonBox::Cancel)->setText("Cancelar");
	bb->button(QDialogButtonBox::Apply)->setText("Aplicar");
	connect(bb, &QDialogButtonBox::accepted, this, [this] {
		applyNow();
		accept();
	});
	connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(bb->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &SettingsDialog::applyNow);
	root->addWidget(bb);

	loadAll();
	inputTimer_.setInterval(50);
	connect(&inputTimer_, &QTimer::timeout, this, &SettingsDialog::pollInput);
	inputTimer_.start();
}

void SettingsDialog::showTab(int index)
{
	tabs_->setCurrentIndex(index);
}

void SettingsDialog::done(int r)
{
	inputTimer_.stop();
	QDialog::done(r);
}

void SettingsDialog::applyNow()
{
	storeAll();
	{
		// o painel pode ter mudado isto enquanto a janela estava aberta
		const Settings &cur = PluginState::get().settings();
		// presets: os da lista do painel valem; câmeras novas criadas aqui trazem os seus
		auto mine = s_.presetNames;
		s_.presetNames = cur.presetNames;
		for (auto &p : mine)
			if (!cur.findCamera(p.cameraId))
				s_.presetNames.push_back(p);
		if (s_.findCamera(cur.activeCameraId))
			s_.activeCameraId = cur.activeCameraId;
		// velocidade mudada pelo controle/atalho com a janela aberta: só troca se o campo foi mexido aqui
		if (s_.motion.panTiltSpeedPercent == loadedPt_)
			s_.motion.panTiltSpeedPercent = cur.motion.panTiltSpeedPercent;
		if (s_.motion.zoomSpeedPercent == loadedZoom_)
			s_.motion.zoomSpeedPercent = cur.motion.zoomSpeedPercent;
	}
	PluginState::get().apply(s_);
	s_ = PluginState::get().settings(); // já normalizado
	loadAll();
}

// ---------------------------------------------------------------- câmeras

QWidget *SettingsDialog::buildCameras()
{
	auto *w = new QWidget();
	auto *h = new QHBoxLayout(w);

	auto *left = new QVBoxLayout();
	camList_ = new QListWidget(w);
	camList_->setMaximumWidth(220);
	left->addWidget(camList_, 1);
	auto *addB = new QPushButton("Adicionar câmera", w);
	auto *delB = new QPushButton("Remover", w);
	left->addWidget(addB);
	left->addWidget(delB);
	h->addLayout(left);

	auto *right = new QVBoxLayout();
	auto *form = new QFormLayout();
	camName_ = new QLineEdit(w);
	camIp_ = new QLineEdit(w);
	camIp_->setPlaceholderText("192.168.1.100");
	camPort_ = spin(1, 65535, 1259);
	camTransport_ = new QComboBox(w);
	camTransport_->addItem(transportName(Transport::UdpPuro), 0);
	camTransport_->addItem(transportName(Transport::ViscaOverIp), 1);
	camAddr_ = spin(1, 7, 1);
	camMaxPan_ = spin(1, visca::kMaxPanSpeed, 24);
	camMaxTilt_ = spin(1, visca::kMaxTiltSpeed, 20);
	camMaxZoom_ = spin(1, visca::kMaxZoomSpeed, 8);
	camPresetMax_ = spin(1, 254, 254);
	camInterval_ = spin(10, 500, 40, " ms");
	camHealth_ = new QCheckBox("Conferir a conexão a cada 3 s (recomendado)", w);
	camSource_ = new QComboBox(w);
	camSource_->setEditable(true);
	camSource_->setToolTip("Fonte de vídeo desta câmera no OBS. Usada para o aviso \"NO AR\".");
	form->addRow("Nome:", camName_);
	form->addRow("Endereço IP:", camIp_);
	form->addRow("Porta:", camPort_);
	form->addRow("Protocolo:", camTransport_);
	form->addRow("Endereço VISCA:", camAddr_);
	form->addRow("Velocidade máx. Pan (1–24):", camMaxPan_);
	form->addRow("Velocidade máx. Tilt (1–20):", camMaxTilt_);
	form->addRow("Velocidade máx. Zoom (1–8):", camMaxZoom_);
	form->addRow("Maior nº de preset aceito:", camPresetMax_);
	form->addRow("Intervalo entre comandos:", camInterval_);
	form->addRow("", camHealth_);
	form->addRow("Fonte no OBS (aviso no ar):", camSource_);
	right->addLayout(form);

	auto *tb = new QHBoxLayout();
	testBtn_ = new QPushButton("Descobrir porta e protocolo", w);
	testBtn_->setToolTip("Envia a consulta de versão VISCA em 1259 e 52381 (e na porta digitada), nos dois protocolos");
	searchBtn_ = new QPushButton("Procurar câmeras na rede", w);
	searchBtn_->setToolTip("Pergunta na rede local (ONVIF) quais câmeras existem e testa o VISCA em cada uma");
	tb->addWidget(testBtn_);
	tb->addWidget(searchBtn_);
	right->addLayout(tb);
	probeResult_ = new QLabel(w);
	probeResult_->setWordWrap(true);
	right->addWidget(probeResult_);
	found_ = new QListWidget(w);
	found_->setMaximumHeight(120);
	found_->hide();
	right->addWidget(found_);
	auto *useFound = new QPushButton("Adicionar a câmera encontrada", w);
	useFound->hide();
	right->addWidget(useFound);
	right->addWidget(hint("A porta 1259 é comum em câmeras PTZ genéricas como a LJ510-30X-N e a 52381 é o padrão "
			      "do VISCA over IP. Confirme sempre com \"Descobrir porta e protocolo\"."));

	// recursos que variam de fabricante: descobertos pelo teste (ou escolhidos à mão)
	auto *fg = new QGroupBox("Recursos da câmera (rastreamento por IA e velocidade do preset)", w);
	auto *ff = new QFormLayout(fg);
	camTrack_ = new QComboBox(fg);
	camTrack_->addItem("Não usar", (int)TrackCmd::Nenhum);
	camTrack_->addItem("VISCA 81 0A 11 54 (câmeras 4K)", (int)TrackCmd::Visca54);
	camTrack_->addItem("VISCA 81 0A 11 A3 (modelos antigos)", (int)TrackCmd::ViscaA3);
	camTrack_->addItem("Página web da câmera (HTTP)", (int)TrackCmd::Http);
	camHttpPort_ = spin(1, 65535, 80);
	camPresetSpeed_ = new QComboBox(fg);
	camPresetSpeed_->addItem("Não usar (a câmera decide)", (int)PresetSpeedCmd::Nenhum);
	camPresetSpeed_->addItem("VISCA 81 01 06 01", (int)PresetSpeedCmd::Visca0601);
	camPresetSpeed_->addItem("VISCA 81 01 7E 01 0B (Sony)", (int)PresetSpeedCmd::Sony7E);
	camPresetSpeed_->setToolTip("Escolha à mão só um formato que o teste comprovou nesta câmera: o 81 01 06 01 é "
				    "fora do padrão e começa igual ao comando de mover; numa câmera que não o conheça, "
				    "pode ser lido de outro jeito.");
	camTrack_->setToolTip("Escolha à mão só um formato que o teste comprovou nesta câmera. Pela página web, "
			      "se a página não responder, os movimentos manuais continuam, mas o plug-in não consegue "
			      "desligar a IA.");
	featSlot_ = spin(-1, 254, 1);
	featSlot_->setSpecialValueText("não medir");
	featSlot_->setToolTip("Preset usado para medir a velocidade: escolha um que fique longe do Home");
	ff->addRow("Rastreamento por IA:", camTrack_);
	ff->addRow("Porta da página web:", camHttpPort_);
	ff->addRow("Velocidade do preset:", camPresetSpeed_);
	ff->addRow("Preset para medir:", featSlot_);
	featBtn_ = new QPushButton("Testar recursos da câmera", fg);
	featBtn_->setToolTip("Descobre qual comando de rastreamento e de velocidade do preset esta câmera aceita. "
			     "A câmera se move (Home e o preset escolhido): só com ela fora do ar.");
	ff->addRow(featBtn_);
	featResult_ = new QLabel(fg);
	featResult_->setWordWrap(true);
	featResult_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	ff->addRow(featResult_);
	ff->addRow(hint("O teste tenta os formatos conhecidos e só marca um quando há prova: o estado lido da câmera, o "
			"tempo de viagem medido ou a sua resposta. Recurso que a câmera não aceita não aparece no painel."));
	right->addWidget(fg);
	right->addStretch(1);
	h->addLayout(right, 1);

	connect(featBtn_, &QPushButton::clicked, this, &SettingsDialog::testFeatures);

	connect(camList_, &QListWidget::currentRowChanged, this, [this](int row) {
		if (camIdx_ >= 0)
			storeCamera(camIdx_);
		loadCamera(row);
	});
	connect(camName_, &QLineEdit::textEdited, this, [this](const QString &t) {
		if (auto *it = camList_->currentItem())
			it->setText(t);
	});
	connect(addB, &QPushButton::clicked, this, [this] {
		if (camIdx_ >= 0)
			storeCamera(camIdx_);
		Camera c;
		c.id = newId();
		c.name = ss(QString("Câmera %1").arg(s_.cameras.size() + 1));
		s_.cameras.push_back(c);
		s_.seedPresets(c.id, 4);
		camIdx_ = -1;
		refreshCamList();
		camList_->setCurrentRow((int)s_.cameras.size() - 1);
	});
	connect(delB, &QPushButton::clicked, this, [this] {
		int r = camList_->currentRow();
		if (r < 0 || s_.cameras.size() <= 1) {
			QMessageBox::information(this, "Câmeras", "É preciso ter pelo menos uma câmera.");
			return;
		}
		auto res = QMessageBox::question(this, "Remover câmera",
						 QString("Remover \"%1\"?").arg(qs(s_.cameras[r].name)));
		if (res != QMessageBox::Yes)
			return;
		s_.cameras.erase(s_.cameras.begin() + r);
		camIdx_ = -1;
		refreshCamList();
		camList_->setCurrentRow(std::min(r, (int)s_.cameras.size() - 1));
	});
	connect(testBtn_, &QPushButton::clicked, this, &SettingsDialog::testCamera);
	connect(searchBtn_, &QPushButton::clicked, this, &SettingsDialog::searchCameras);
	connect(found_, &QListWidget::itemSelectionChanged, useFound, [this, useFound] {
		useFound->setVisible(found_->currentItem() != nullptr);
	});
	connect(useFound, &QPushButton::clicked, this, [this] {
		auto *it = found_->currentItem();
		if (!it)
			return;
		if (camIdx_ >= 0)
			storeCamera(camIdx_);
		Camera c;
		c.id = newId();
		c.name = ss(QString("Câmera %1").arg(s_.cameras.size() + 1));
		c.ip = ss(it->data(Qt::UserRole).toString());
		c.port = it->data(Qt::UserRole + 1).toInt();
		c.transport = it->data(Qt::UserRole + 2).toInt() == 1 ? Transport::ViscaOverIp : Transport::UdpPuro;
		s_.cameras.push_back(c);
		s_.seedPresets(c.id, 4);
		camIdx_ = -1;
		refreshCamList();
		camList_->setCurrentRow((int)s_.cameras.size() - 1);
		probeResult_->setText("Câmera adicionada. Clique em Aplicar ou OK para conectar.");
	});
	return w;
}

void SettingsDialog::refreshCamList()
{
	QSignalBlocker b(camList_);
	camList_->clear();
	for (auto &c : s_.cameras)
		camList_->addItem(qs(c.name));
}

void SettingsDialog::loadCamera(int idx)
{
	camIdx_ = idx;
	bool ok = idx >= 0 && idx < (int)s_.cameras.size();
	for (QWidget *wd : std::initializer_list<QWidget *>{camName_, camIp_, camPort_, camTransport_, camAddr_, camMaxPan_,
							     camMaxTilt_, camMaxZoom_, camPresetMax_, camInterval_,
							     camHealth_, camSource_, testBtn_, camTrack_, camHttpPort_,
							     camPresetSpeed_, featSlot_})
		wd->setEnabled(ok);
	featBtn_->setEnabled(ok && !featCancel_);
	if (!ok)
		return;
	const Camera &c = s_.cameras[idx];
	camName_->setText(qs(c.name));
	camIp_->setText(qs(c.ip));
	camPort_->setValue(c.port);
	selectData(camTransport_, (int)c.transport);
	camAddr_->setValue(c.viscaAddress);
	camMaxPan_->setValue(c.maxPanSpeed);
	camMaxTilt_->setValue(c.maxTiltSpeed);
	camMaxZoom_->setValue(c.maxZoomSpeed);
	camPresetMax_->setValue(c.presetSlotMax);
	camInterval_->setValue(c.commandIntervalMs);
	camHealth_->setChecked(c.healthCheck);
	camSource_->clear();
	camSource_->addItem("");
	camSource_->addItems(obsVideoSources());
	camSource_->setCurrentText(qs(c.obsSource));
	probeResult_->clear();
	selectData(camTrack_, (int)c.trackCmd);
	camHttpPort_->setValue(c.httpPort);
	selectData(camPresetSpeed_, (int)c.presetSpeedCmd);
	int firstPreset = 1;
	for (auto &p : s_.presetNames)
		if (p.cameraId == c.id) {
			firstPreset = p.slot;
			break;
		}
	featSlot_->setValue(firstPreset);
	if (!featCancel_)
		featResult_->setText(c.featuresTested ? "Recursos já testados nesta câmera."
						      : "Recursos ainda não testados nesta câmera.");
}

void SettingsDialog::storeCamera(int idx)
{
	if (idx < 0 || idx >= (int)s_.cameras.size())
		return;
	Camera &c = s_.cameras[idx];
	c.name = ss(camName_->text().trimmed().isEmpty() ? QString("Câmera %1").arg(idx + 1) : camName_->text().trimmed());
	c.ip = ss(camIp_->text().trimmed());
	c.port = camPort_->value();
	c.transport = camTransport_->currentData().toInt() == 1 ? Transport::ViscaOverIp : Transport::UdpPuro;
	c.viscaAddress = camAddr_->value();
	c.maxPanSpeed = camMaxPan_->value();
	c.maxTiltSpeed = camMaxTilt_->value();
	c.maxZoomSpeed = camMaxZoom_->value();
	c.presetSlotMax = camPresetMax_->value();
	c.commandIntervalMs = camInterval_->value();
	c.healthCheck = camHealth_->isChecked();
	c.obsSource = ss(camSource_->currentText().trimmed());
	auto tc = (TrackCmd)camTrack_->currentData().toInt();
	auto pc = (PresetSpeedCmd)camPresetSpeed_->currentData().toInt();
	if (tc != c.trackCmd) { // escolhido à mão
		c.trackCmd = tc;
		c.trackStatus = tc == TrackCmd::Visca54;
	}
	c.presetSpeedCmd = pc;
	c.httpPort = camHttpPort_->value();
}

SettingsDialog::~SettingsDialog()
{
	if (featCancel_)
		featCancel_->store(true); // a janela fechou no meio do teste: ele para (e a câmera fica onde está)
}

// Teste de recursos: roda fora da tela (a câmera se move e pode levar até 1 minuto).
void SettingsDialog::testFeatures()
{
	if (featCancel_) { // segundo clique: parar
		featCancel_->store(true);
		featBtn_->setEnabled(false);
		return;
	}
	if (camIdx_ < 0 || camIdx_ >= (int)s_.cameras.size())
		return;
	storeCamera(camIdx_);
	Camera cam = s_.cameras[camIdx_];
	if (!parseIPv4(cam.ip)) {
		featResult_->setText("Digite um endereço IP válido antes de testar.");
		return;
	}
	LiveState ls = PluginState::get().cameraLiveState(cam.id);
	if (ls == LiveState::NoAr) {
		QMessageBox::warning(this, "Teste de recursos",
				     QString("%1 está no ar. O teste move a câmera: rode com ela fora do Programa.").arg(qs(cam.name)));
		return;
	}
	int slot = featSlot_->value();
	QString moves = slot >= 0 ? QString("A câmera vai se mover (Home e preset %1) por até 1 minuto e depois volta para "
					    "onde está.\n\nA velocidade de ida ao preset gravada na câmera vai ficar igual à da "
					    "barra Preset: a velocidade original não pode ser lida pela rede (anote a do menu da "
					    "câmera, se quiser voltar a ela).")
					    .arg(slot)
				  : QString("A câmera pode ligar o rastreamento por alguns segundos.");
	QString warn = ls == LiveState::Desconhecido
			       ? "Sem a \"Fonte no OBS\", o plug-in não sabe se esta câmera está no ar e NÃO consegue parar o "
				 "teste se ela entrar no ar. Confirme só se ela não estiver em nenhuma cena do Programa.\n\n"
			       : QString("Se a câmera entrar no ar durante o teste, ele para sozinho.\n\n");
	if (QMessageBox::question(this, "Teste de recursos",
				  warn + moves + "\n\nNão mexa na câmera durante o teste. Começar agora?") != QMessageBox::Yes)
		return;

	featCancel_ = PluginState::get().newCancelToken();
	featCamId_ = cam.id;
	featBtn_->setText("Parar teste");
	featResult_->setText("Testando...");
	QPointer<SettingsDialog> self(this);
	auto cancel = featCancel_;
	FeatureProbeOptions opt;
	opt.presetSlot = slot;
	opt.presetGradeAfter = Controller::presetGrade(s_.motion, cam, 1.0);
	opt.cancel = cancel.get();
	// antes de cada movimento: câmera no ar (ou que ficou sem fonte, se era conhecida) = parar o teste
	opt.mayMove = [camId = cam.id, known = ls == LiveState::Fora] {
		LiveInfo li = PluginState::get().engine().liveInfo(camId);
		return !(li == LiveInfo::NoAr || (known && li == LiveInfo::Desconhecido));
	};
	opt.progress = [self](const std::string &m) {
		QString t = qs(m);
		QMetaObject::invokeMethod(qApp, [self, t] {
			if (self)
				self->featResult_->setText(t);
		});
	};
	// pergunta Sim/Não na tela sem travar a saída do OBS. A espera desiste (e a pergunta sai da tela) se o teste
	// for parado OU se a câmera entrar no ar: antes a IA ficava ligada no ar até o operador responder.
	opt.ask = [self, cancel](const std::string &q, const std::function<bool()> &abort) {
		struct Box {
			std::mutex m;
			std::condition_variable cv;
			bool done = false, yes = false;
			QPointer<QMessageBox> mb; // só na thread da tela
		};
		auto box = std::make_shared<Box>();
		QString qq = qs(q);
		QMetaObject::invokeMethod(qApp, [self, box, qq] {
			auto *mb = new QMessageBox(QMessageBox::Question, "Teste de recursos", qq,
						   QMessageBox::Yes | QMessageBox::No, self ? (QWidget *)self.data() : nullptr);
			mb->setAttribute(Qt::WA_DeleteOnClose);
			box->mb = mb;
			QObject::connect(mb, &QMessageBox::finished, mb, [box, mb](int) {
				bool yes = mb->clickedButton() == mb->button(QMessageBox::Yes);
				{
					std::lock_guard<std::mutex> g(box->m);
					box->yes = yes;
					box->done = true;
				}
				box->cv.notify_all();
			});
			mb->open();
		});
		std::unique_lock<std::mutex> lk(box->m);
		while (!box->done) {
			if (cancel->load() || (abort && abort())) {
				QMetaObject::invokeMethod(qApp, [box] {
					if (box->mb)
						box->mb->reject(); // tira a pergunta da tela (a resposta não vale mais)
				});
				return false;
			}
			box->cv.wait_for(lk, std::chrono::milliseconds(200));
		}
		return box->yes;
	};
	std::string id = cam.id;
	PluginState::get().engine().setProbing(id, true, cancel); // "Parar movimentos" também interrompe o teste
	PluginState::get().runInBackground([self, cam, opt, id, cancel] {
		FeatureReport r = probeFeatures(cam, opt);
		QMetaObject::invokeMethod(qApp, [self, r, id, cancel] {
			PluginState::get().engine().setProbing(id, false);
			if (cancel->load() && !r.cancelled)
				return; // OBS fechando
			if (self) {
				self->applyFeatureReport(id, r);
				self->featCancel_.reset();
				self->featBtn_->setText("Testar recursos da câmera");
				self->featBtn_->setEnabled(true);
			} else {
				// janela fechada no meio do teste: grava o resultado assim mesmo
				Settings s = PluginState::get().settings();
				for (auto &c : s.cameras)
					if (c.id == id && !r.cancelled && r.reachable) {
						c.featuresTested = true;
						c.positionInquiry = r.positionInquiry;
						c.trackCmd = r.track;
						c.trackStatus = r.trackStatus;
						if (r.presetTested)
							c.presetSpeedCmd = r.presetSpeed;
					}
				PluginState::get().apply(s);
			}
		});
	});
}

void SettingsDialog::applyFeatureReport(const std::string &cameraId, const FeatureReport &r)
{
	QString txt;
	for (auto &l : r.lines)
		txt += (txt.isEmpty() ? "" : "\n") + qs(l);
	featResult_->setText(txt);
	if (r.cancelled || !r.reachable)
		return;
	auto upd = [&](Camera &c) {
		c.featuresTested = true;
		c.positionInquiry = r.positionInquiry;
		c.trackCmd = r.track;
		c.trackStatus = r.trackStatus;
		if (r.presetTested)
			c.presetSpeedCmd = r.presetSpeed;
	};
	for (int i = 0; i < (int)s_.cameras.size(); i++)
		if (s_.cameras[i].id == cameraId) {
			upd(s_.cameras[i]);
			if (i == camIdx_) {
				selectData(camTrack_, (int)s_.cameras[i].trackCmd);
				selectData(camPresetSpeed_, (int)s_.cameras[i].presetSpeedCmd);
			}
		}
	// vale já (o painel mostra ou esconde o botão IA e a barra Preset), sem esperar o OK
	Settings cur = PluginState::get().settings();
	for (auto &c : cur.cameras)
		if (c.id == cameraId)
			upd(c);
	PluginState::get().apply(cur);
}

void SettingsDialog::testCamera()
{
	QString ip = camIp_->text().trimmed();
	if (!parseIPv4(ss(ip))) {
		probeResult_->setText("Digite um endereço IP válido (ex.: 192.168.1.100).");
		return;
	}
	int addr = camAddr_->value();
	int extra = camPort_->value();
	testBtn_->setEnabled(false);
	probeResult_->setText("Testando " + ip + "...");
	QPointer<SettingsDialog> self(this);
	PluginState::get().runInBackground([self, ip, addr, extra] {
		auto res = discovery::probeCamera(ss(ip), addr, 700, extra);
		QMetaObject::invokeMethod(qApp, [self, res, ip] {
			if (!self)
				return;
			self->testBtn_->setEnabled(true);
			QString txt;
			const ProbeResult *best = nullptr;
			for (auto &r : res) {
				txt += QString("%1  porta %2, %3: %4\n")
					       .arg(r.responded ? "✔" : "✖")
					       .arg(r.port)
					       .arg(transportName(r.transport))
					       .arg(r.responded ? QString("respondeu (%1 ms)").arg((int)r.ms)
								: QString("sem resposta"));
				if (r.responded && (!best || r.ms < best->ms))
					best = &r;
			}
			if (best) {
				self->camPort_->setValue(best->port);
				selectData(self->camTransport_, (int)best->transport);
				txt += QString("\nAplicado: porta %1, %2. Clique em Aplicar para conectar.")
					       .arg(best->port)
					       .arg(transportName(best->transport));
			} else {
				txt += "\nNenhuma combinação respondeu. Confira o IP, se a câmera está ligada na mesma rede "
				       "e se o VISCA por IP está ativado no menu da câmera.";
			}
			self->probeResult_->setText(txt);
		});
	});
}

void SettingsDialog::searchCameras()
{
	searchBtn_->setEnabled(false);
	found_->clear();
	found_->show();
	probeResult_->setText("Procurando câmeras na rede (ONVIF)... isso leva alguns segundos.");
	QPointer<SettingsDialog> self(this);
	PluginState::get().runInBackground([self] {
		auto ips = discovery::onvifProbe(3000);
		std::vector<ProbeResult> hits;
		std::vector<std::string> silent;
		for (auto &ip : ips) {
			auto res = discovery::probeCamera(ip, 1, 500);
			bool any = false;
			for (auto &r : res)
				if (r.responded) {
					hits.push_back(r);
					any = true;
					break;
				}
			if (!any)
				silent.push_back(ip);
		}
		QMetaObject::invokeMethod(qApp, [self, ips, hits, silent] {
			if (!self)
				return;
			self->searchBtn_->setEnabled(true);
			for (auto &h : hits) {
				auto *it = new QListWidgetItem(QString("%1 — porta %2, %3 (%4 ms)")
								       .arg(qs(h.ip))
								       .arg(h.port)
								       .arg(transportName(h.transport))
								       .arg((int)h.ms));
				it->setData(Qt::UserRole, qs(h.ip));
				it->setData(Qt::UserRole + 1, h.port);
				it->setData(Qt::UserRole + 2, (int)h.transport);
				self->found_->addItem(it);
			}
			for (auto &ip : silent) {
				auto *it = new QListWidgetItem(
					QString("%1 — encontrada (ONVIF), mas não respondeu ao VISCA").arg(qs(ip)));
				it->setData(Qt::UserRole, qs(ip));
				it->setData(Qt::UserRole + 1, 1259);
				it->setData(Qt::UserRole + 2, 0);
				self->found_->addItem(it);
			}
			if (ips.empty())
				self->probeResult_->setText(
					"Nenhuma câmera respondeu à pesquisa ONVIF. Algumas câmeras não anunciam na rede "
					"ou o roteador bloqueia multicast: digite o IP e use \"Descobrir porta e protocolo\".");
			else
				self->probeResult_->setText(QString("%1 dispositivo(s) encontrado(s). Selecione um para adicionar.")
								    .arg(ips.size()));
		});
	});
}

// ---------------------------------------------------------------- controle

QWidget *SettingsDialog::buildController()
{
	auto *w = new QWidget();
	auto *v = new QVBoxLayout(w);

	auto *top = new QHBoxLayout();
	joyEnabled_ = new QCheckBox("Usar controle físico (joystick)", w);
	joyDevice_ = new QComboBox(w);
	joyDevice_->setEditable(true);
	joyDevice_->setToolTip("Controle preferido. Vazio = o primeiro GameSir encontrado (ou o primeiro controle).");
	top->addWidget(joyEnabled_);
	top->addWidget(new QLabel("Controle:", w));
	top->addWidget(joyDevice_, 1);
	v->addLayout(top);
	joyStatus_ = new QLabel(w);
	v->addWidget(joyStatus_);

	auto *live = new QGroupBox("Leitura ao vivo do controle", w);
	auto *lg = new QGridLayout(live);
	for (int i = 0; i < 8; i++) {
		auto *bar = new QProgressBar(live);
		bar->setRange(0, 1000);
		bar->setTextVisible(false);
		bar->setMaximumHeight(12);
		axisBars_[i] = bar;
		lg->addWidget(new QLabel(QString("Eixo %1").arg(kAxisNames[i]), live), i / 2, (i % 2) * 2);
		lg->addWidget(bar, i / 2, (i % 2) * 2 + 1);
	}
	joyPressed_ = new QLabel("Apertado agora: —", live);
	joyPressed_->setWordWrap(true);
	lg->addWidget(joyPressed_, 4, 0, 1, 4);
	v->addWidget(live);

	auto *ax = new QGroupBox("Analógicos", w);
	auto *af = new QGridLayout(ax);
	panAxis_ = new QComboBox(ax);
	tiltAxis_ = new QComboBox(ax);
	zoomAxis_ = new QComboBox(ax);
	fillAxisCombo(panAxis_);
	fillAxisCombo(tiltAxis_);
	fillAxisCombo(zoomAxis_);
	fullPanTilt_ = new QCheckBox("Pan/Tilt completo no mesmo analógico (diagonais permitidas)", ax);
	limitDiag_ = new QCheckBox("Limitar a diagonal à velocidade máxima", ax);
	holdMs_ = spin(0, 3000, 500, " ms");
	holdMs_->setToolTip("Home e Gravar preset no controle só disparam depois de segurar este tempo (0 = na hora)");
	af->addWidget(new QLabel("Pan (horizontal):", ax), 0, 0);
	af->addWidget(panAxis_, 0, 1);
	af->addWidget(new QLabel("Tilt (vertical):", ax), 0, 2);
	af->addWidget(tiltAxis_, 0, 3);
	af->addWidget(new QLabel("Zoom (analógico):", ax), 1, 0);
	af->addWidget(zoomAxis_, 1, 1);
	af->addWidget(new QLabel("Segurar para confirmar:", ax), 1, 2);
	af->addWidget(holdMs_, 1, 3);
	af->addWidget(fullPanTilt_, 2, 0, 1, 2);
	af->addWidget(limitDiag_, 2, 2, 1, 2);
	v->addWidget(ax);

	auto *mg = new QGroupBox("Mapeamento dos botões", w);
	auto *mv = new QVBoxLayout(mg);
	bindTable_ = new QTableWidget(0, 4, mg);
	bindTable_->setHorizontalHeaderLabels({"Entrada", "Combinação (segurar junto)", "Função", "Parâmetro"});
	bindTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	bindTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	bindTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
	bindTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
	bindTable_->setSelectionMode(QAbstractItemView::SingleSelection);
	bindTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	mv->addWidget(bindTable_, 1);
	auto *bb = new QHBoxLayout();
	auto *addRow = new QPushButton("Adicionar", mg);
	auto *delRow = new QPushButton("Remover", mg);
	auto *detect = new QPushButton("Detectar entrada", mg);
	auto *detectMod = new QPushButton("Detectar combinação", mg);
	auto *clearMod = new QPushButton("Sem combinação", mg);
	auto *defaults = new QPushButton("Restaurar sugestões", mg);
	for (auto *b : {addRow, delRow, detect, detectMod, clearMod, defaults})
		bb->addWidget(b);
	mv->addLayout(bb);
	detectLbl_ = new QLabel(mg);
	mv->addWidget(detectLbl_);
	mv->addWidget(hint("Para cada linha: selecione e clique em \"Detectar entrada\", depois aperte o botão no "
			   "controle. Gatilhos (LT/RT) aparecem como \"Eixo Z (+)\" e \"Eixo Z (−)\"; ligados a Zoom, a "
			   "velocidade acompanha a pressão do gatilho. Parâmetro: número do preset, ou % nas funções de "
			   "velocidade (passo de +/−, ou o valor exato em \"Definir velocidade\")."));
	v->addWidget(mg, 1);

	connect(addRow, &QPushButton::clicked, this, [this] {
		addBindingRow(Binding{});
		bindTable_->selectRow(bindTable_->rowCount() - 1);
	});
	connect(delRow, &QPushButton::clicked, this, [this] {
		int r = bindTable_->currentRow();
		if (r >= 0)
			bindTable_->removeRow(r);
	});
	auto startDetect = [this](bool modifier) {
		int r = bindTable_->currentRow();
		if (r < 0) {
			detectLbl_->setText("Selecione uma linha primeiro.");
			return;
		}
		InputView iv = PluginState::get().engine().inputView();
		if (!iv.connected) {
			detectLbl_->setText("Nenhum controle conectado.");
			return;
		}
		detectRow_ = r;
		detectModifier_ = modifier;
		detectBaseline_ = iv.pressed;
		detectUntil_ = monoNow() + 8;
		detectLbl_->setText(modifier ? "Aperte agora o botão que deve ser SEGURADO junto (8 s)..."
					     : "Aperte agora o botão ou gatilho no controle (8 s)...");
	};
	connect(detect, &QPushButton::clicked, this, [startDetect] { startDetect(false); });
	connect(detectMod, &QPushButton::clicked, this, [startDetect] { startDetect(true); });
	connect(clearMod, &QPushButton::clicked, this, [this] {
		int r = bindTable_->currentRow();
		if (r < 0)
			return;
		auto *it = bindTable_->item(r, 1);
		it->setData(Qt::UserRole, -1);
		it->setText("—");
	});
	connect(defaults, &QPushButton::clicked, this, [this] {
		auto res = QMessageBox::question(this, "Mapeamento", "Trocar o mapeamento atual pelas sugestões?");
		if (res != QMessageBox::Yes)
			return;
		bindTable_->setRowCount(0);
		for (auto &b : Settings::defaultBindings())
			addBindingRow(b);
	});
	return w;
}

void SettingsDialog::addBindingRow(const Binding &b)
{
	int r = bindTable_->rowCount();
	bindTable_->insertRow(r);
	auto *in = new QTableWidgetItem(qs(vbtn::describe(b.button)));
	in->setData(Qt::UserRole, b.button);
	bindTable_->setItem(r, 0, in);
	auto *mod = new QTableWidgetItem(b.modifier >= 0 ? qs(vbtn::describe(b.modifier)) : QString("—"));
	mod->setData(Qt::UserRole, b.modifier);
	bindTable_->setItem(r, 1, mod);
	auto *act = new QComboBox(bindTable_);
	for (auto &ai : actionCatalog())
		act->addItem(QString::fromUtf8(ai.nome), (int)ai.action);
	selectData(act, (int)b.action);
	bindTable_->setCellWidget(r, 2, act);
	auto *prm = new QSpinBox(bindTable_);
	prm->setRange(0, 254);
	prm->setValue(b.parameter);
	prm->setEnabled(actionUsesParameter(b.action));
	bindTable_->setCellWidget(r, 3, prm);
	connect(act, QOverload<int>::of(&QComboBox::currentIndexChanged), prm,
		[act, prm](int) { prm->setEnabled(actionUsesParameter((Action)act->currentData().toInt())); });
}

void SettingsDialog::loadBindings()
{
	bindTable_->setRowCount(0);
	for (auto &b : s_.bindings)
		addBindingRow(b);
}

void SettingsDialog::storeBindings()
{
	s_.bindings.clear();
	for (int r = 0; r < bindTable_->rowCount(); r++) {
		Binding b;
		b.button = bindTable_->item(r, 0)->data(Qt::UserRole).toInt();
		b.modifier = bindTable_->item(r, 1)->data(Qt::UserRole).toInt();
		auto *act = qobject_cast<QComboBox *>(bindTable_->cellWidget(r, 2));
		auto *prm = qobject_cast<QSpinBox *>(bindTable_->cellWidget(r, 3));
		b.action = act ? (Action)act->currentData().toInt() : Action::Nenhuma;
		b.parameter = prm ? prm->value() : 0;
		if (b.button >= 0 && b.action != Action::Nenhuma)
			s_.bindings.push_back(b);
	}
}

void SettingsDialog::pollInput()
{
	if (!isVisible())
		return;
	auto &e = PluginState::get().engine();
	InputView iv = e.inputView();
	if (iv.connected)
		joyStatus_->setText(QString("Conectado: %1 (%2 botões)").arg(qs(iv.name)).arg(iv.buttonCount));
	else
		joyStatus_->setText(joyEnabled_->isChecked() ? "Nenhum controle encontrado. Ligue o GameSir (USB ou Bluetooth)."
							     : "Controle físico desligado.");
	for (int i = 0; i < 8; i++)
		axisBars_[i]->setValue(iv.connected ? (int)(iv.axes[i] * 1000) : 0);
	QStringList p;
	for (int id : iv.pressed)
		p << qs(vbtn::describe(id));
	joyPressed_->setText("Apertado agora: " + (p.isEmpty() ? QString("—") : p.join(", ")));

	if (joyDevice_->count() <= 1) {
		auto names = e.joystickDevices();
		if (!names.empty()) {
			QString cur = joyDevice_->currentText();
			QSignalBlocker b(joyDevice_);
			joyDevice_->clear();
			joyDevice_->addItem("");
			for (auto &n : names)
				joyDevice_->addItem(qs(n));
			joyDevice_->setCurrentText(cur);
		}
	}

	if (detectRow_ >= 0) {
		if (monoNow() > detectUntil_ || detectRow_ >= bindTable_->rowCount()) {
			detectRow_ = -1;
			detectLbl_->setText("Tempo esgotado: nada foi detectado.");
			return;
		}
		// solto desde o início: atualiza a referência
		for (auto it = detectBaseline_.begin(); it != detectBaseline_.end();)
			it = iv.pressed.count(*it) ? std::next(it) : detectBaseline_.erase(it);
		for (int id : iv.pressed) {
			if (detectBaseline_.count(id))
				continue;
			auto *it = bindTable_->item(detectRow_, detectModifier_ ? 1 : 0);
			it->setData(Qt::UserRole, id);
			it->setText(qs(vbtn::describe(id)));
			detectLbl_->setText(QString("Detectado: %1").arg(qs(vbtn::describe(id))));
			detectRow_ = -1;
			break;
		}
	}
}

// ---------------------------------------------------------------- movimento

QWidget *SettingsDialog::axisBox(const QString &title, AxisUi &ui, int hardMax)
{
	auto *g = new QGroupBox(title);
	auto *f = new QFormLayout(g);
	ui.invert = new QCheckBox("Inverter sentido", g);
	ui.sensitivity = dspin(0.1, 3.0, 0.05, 2, "×");
	ui.deadzone = spin(0, 90, 12, " %");
	ui.minSpeed = spin(1, hardMax, 1);
	ui.maxSpeed = spin(1, hardMax, hardMax);
	ui.curve = new QComboBox(g);
	ui.curve->addItem("Linear", 0);
	ui.curve->addItem("Progressiva", 1);
	ui.curve->addItem("Suave (S)", 2);
	ui.curve->addItem("Agressiva", 3);
	ui.curve->setToolTip("Progressiva: começo bem suave (ajuste fino). Linear: direta. Suave: em S. Agressiva: começo rápido.");
	ui.exponent = dspin(1.0, 6.0, 0.1, 1);
	ui.accel = dspin(0, 1000, 5, 0, " /s");
	ui.decel = dspin(0, 1000, 5, 0, " /s");
	ui.smoothing = spin(0, 95, 0, " %");
	ui.softStop = new QCheckBox("Parada suave ao soltar", g);
	for (QWidget *wd : std::initializer_list<QWidget *>{ui.sensitivity, ui.deadzone, ui.minSpeed, ui.maxSpeed, ui.curve,
							     ui.exponent, ui.accel, ui.decel, ui.smoothing})
		wd->setMaximumWidth(120);
	ui.accel->setToolTip("Quanto a velocidade sobe por segundo ao inclinar (0 = na hora). Menor = partida mais suave.");
	ui.decel->setToolTip("Quanto a velocidade desce por segundo (0 = na hora).");
	ui.softStop->setToolTip("Desligado (padrão): soltar o analógico para a câmera imediatamente.");
	f->addRow(ui.invert);
	f->addRow("Sensibilidade:", ui.sensitivity);
	f->addRow("Zona morta:", ui.deadzone);
	f->addRow(QString("Vel. mínima (1–%1):").arg(hardMax), ui.minSpeed);
	f->addRow(QString("Vel. máxima (1–%1):").arg(hardMax), ui.maxSpeed);
	f->addRow("Curva:", ui.curve);
	f->addRow("Intensidade:", ui.exponent);
	f->addRow("Aceleração:", ui.accel);
	f->addRow("Desaceleração:", ui.decel);
	f->addRow("Suavização:", ui.smoothing);
	ui.exponent->setToolTip("Intensidade da curva (1 = linear)");
	ui.smoothing->setToolTip("Suavização do analógico (filtra tremidas da mão)");
	f->addRow(ui.softStop);
	return g;
}

QWidget *SettingsDialog::buildMotion()
{
	auto *inner = new QWidget();
	auto *v = new QVBoxLayout(inner);
	auto *row = new QHBoxLayout();
	row->addWidget(axisBox("Pan (horizontal)", pan_, visca::kMaxPanSpeed));
	row->addWidget(axisBox("Tilt (vertical)", tilt_, visca::kMaxTiltSpeed));
	row->addWidget(axisBox("Zoom", zoom_, visca::kMaxZoomSpeed));
	v->addLayout(row);

	auto *g = new QGroupBox("Evitar movimentos indevidos e velocidade", inner);
	auto *f = new QFormLayout(g);
	angTol_ = dspin(0, 44, 1, 0, "°");
	angTol_->setToolTip("Inclinações mais perto do horizontal/vertical que isto viram movimento num eixo só (sem "
			    "diagonal sem querer).");
	priority_ = new QComboBox(g);
	priority_->addItem("Nenhuma", 0);
	priority_->addItem("Horizontal (tolerância dobrada no Pan)", 1);
	priority_->addItem("Vertical (tolerância dobrada no Tilt)", 2);
	lockAxis_ = new QCheckBox("Mover só um eixo por vez (nunca diagonal)", g);
	ptPercent_ = spin(1, 100, 65, " %");
	zoomPercent_ = spin(1, 100, 60, " %");
	zoomPercent_->setToolTip("Velocidade do zoom em todos os comandos: botões do painel, botões e gatilhos do "
				 "controle e atalhos (os gatilhos continuam seguindo a pressão, dentro deste limite).");
	reduceZoom_ = new QCheckBox("Pan/Tilt mais lento conforme o zoom fecha", g);
	reduceMin_ = spin(5, 100, 25, " %");
	reduceMin_->setToolTip("Quanto da velocidade de Pan/Tilt sobra com o zoom no máximo.");
	f->addRow("Tolerância contra diagonal:", angTol_);
	f->addRow("Prioridade de eixo:", priority_);
	f->addRow(lockAxis_);
	f->addRow("Velocidade de Pan/Tilt:", ptPercent_);
	f->addRow("Velocidade de Zoom:", zoomPercent_);
	f->addRow(reduceZoom_);
	f->addRow("Velocidade no zoom máximo:", reduceMin_);
	v->addWidget(g);
	auto *reset = new QPushButton("Restaurar padrões de movimento", inner);
	connect(reset, &QPushButton::clicked, this, [this] {
		MotionSettings d;
		loadAxis(d.pan, pan_);
		loadAxis(d.tilt, tilt_);
		loadAxis(d.zoom, zoom_);
		angTol_->setValue(d.angularToleranceDeg);
		selectData(priority_, (int)d.priority);
		lockAxis_->setChecked(d.lockSingleAxis);
		ptPercent_->setValue(d.panTiltSpeedPercent);
		zoomPercent_->setValue(d.zoomSpeedPercent);
		reduceZoom_->setChecked(d.reducePanTiltWithZoom);
		reduceMin_->setValue(d.zoomReductionMinPercent);
	});
	v->addWidget(reset, 0, Qt::AlignLeft);
	v->addStretch(1);
	auto *sa = new QScrollArea();
	sa->setWidgetResizable(true);
	sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	sa->setFrameShape(QFrame::NoFrame);
	sa->setWidget(inner);
	return sa;
}

void SettingsDialog::loadAxis(const AxisSettings &a, AxisUi &ui)
{
	ui.invert->setChecked(a.invert);
	ui.sensitivity->setValue(a.sensitivity);
	ui.deadzone->setValue((int)std::lround(a.deadzone * 100));
	ui.minSpeed->setValue(a.minSpeed);
	ui.maxSpeed->setValue(a.maxSpeed);
	selectData(ui.curve, (int)a.curve);
	ui.exponent->setValue(a.curveExponent);
	ui.accel->setValue(a.accelPerSecond);
	ui.decel->setValue(a.decelPerSecond);
	ui.smoothing->setValue((int)std::lround(a.smoothing * 100));
	ui.softStop->setChecked(a.softStopOnRelease);
}

void SettingsDialog::storeAxis(AxisSettings &a, const AxisUi &ui)
{
	a.invert = ui.invert->isChecked();
	a.sensitivity = ui.sensitivity->value();
	a.deadzone = ui.deadzone->value() / 100.0;
	a.minSpeed = ui.minSpeed->value();
	a.maxSpeed = std::max(ui.minSpeed->value(), ui.maxSpeed->value());
	a.curve = (Curve)ui.curve->currentData().toInt();
	a.curveExponent = ui.exponent->value();
	a.accelPerSecond = ui.accel->value();
	a.decelPerSecond = ui.decel->value();
	a.smoothing = ui.smoothing->value() / 100.0;
	a.softStopOnRelease = ui.softStop->isChecked();
}

// ---------------------------------------------------------------- cenas e ao vivo

QWidget *SettingsDialog::buildScenes()
{
	auto *w = new QWidget();
	auto *v = new QVBoxLayout(w);
	auto *g = new QGroupBox("Preset ligado à cena", w);
	auto *gv = new QVBoxLayout(g);
	scenesEnabled_ = new QCheckBox("Ao trocar de cena no OBS, mandar a câmera para o preset escolhido", g);
	gv->addWidget(scenesEnabled_);
	sceneTable_ = new QTableWidget(0, 5, g);
	sceneTable_->setHorizontalHeaderLabels({"Cena", "Câmera", "Preset", "Rastreamento IA", "Quando"});
	sceneTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
	sceneTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
	sceneTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	sceneTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
	sceneTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
	sceneTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
	gv->addWidget(sceneTable_, 1);
	auto *bb = new QHBoxLayout();
	auto *add = new QPushButton("Adicionar cena", g);
	auto *del = new QPushButton("Remover", g);
	bb->addWidget(add);
	bb->addWidget(del);
	bb->addStretch(1);
	gv->addLayout(bb);
	gv->addWidget(hint("\"Na Prévia\" (recomendado, Modo Estúdio): a câmera se posiciona antes de a cena "
			   "ir ao ar. Se a câmera dessa cena já estiver no ar, o preset NÃO é enviado (para não mostrar o movimento). "
			   "Fora do Modo Estúdio, vale a troca do Programa. Rastreamento IA \"Ligar\": liga depois que a câmera "
			   "chega ao preset (Preset \"—\" = só o rastreamento). Só para câmeras com o rastreamento testado."));
	v->addWidget(g, 1);

	auto *lg = new QGroupBox("Câmera no ar", w);
	auto *lf = new QFormLayout(lg);
	liveWarn_ = new QCheckBox("Mostrar \"NO AR\" no painel quando a câmera controlada estiver na transmissão", lg);
	liveLimit_ = new QCheckBox("Limitar a velocidade enquanto a câmera estiver no ar", lg);
	livePercent_ = spin(10, 100, 60, " %");
	lf->addRow(liveWarn_);
	lf->addRow(liveLimit_);
	lf->addRow("Velocidade no ar:", livePercent_);
	liveGuard_ = new QComboBox(lg);
	liveGuard_->addItem("Pedir confirmação (recomendado)", (int)LiveGuard::Confirmar);
	liveGuard_->addItem("Bloquear", (int)LiveGuard::Bloquear);
	liveGuard_->addItem("Permitir sem perguntar", (int)LiveGuard::Permitir);
	liveGuard_->setToolTip("Preset e Home movem a imagem da transmissão. Pedir confirmação: na tela aparece uma "
			       "pergunta; no controle e nos atalhos, aperte o mesmo botão de novo em até 2 segundos.");
	lf->addRow("Presets e Home no ar:", liveGuard_);
	lf->addRow(hint("Para isto funcionar, escolha na aba Câmeras a \"Fonte no OBS\" de cada câmera. A câmera conta "
			"como no ar quando essa fonte aparece no Programa."));
	v->addWidget(lg);


	connect(add, &QPushButton::clicked, this, [this] {
		ScenePreset sp;
		sp.cameraId = s_.activeCameraId;
		addSceneRow(sp);
	});
	connect(del, &QPushButton::clicked, this, [this] {
		int r = sceneTable_->currentRow();
		if (r >= 0)
			sceneTable_->removeRow(r);
	});
	return w;
}

void SettingsDialog::addSceneRow(const ScenePreset &sp)
{
	int r = sceneTable_->rowCount();
	sceneTable_->insertRow(r);
	auto *scene = new QComboBox(sceneTable_);
	scene->setEditable(true);
	scene->addItems(obsSceneNames());
	scene->setCurrentText(qs(sp.scene));
	sceneTable_->setCellWidget(r, 0, scene);
	auto *cam = new QComboBox(sceneTable_);
	for (auto &c : s_.cameras)
		cam->addItem(qs(c.name), qs(c.id));
	selectData(cam, qs(sp.cameraId));
	sceneTable_->setCellWidget(r, 1, cam);
	auto *slot = new QSpinBox(sceneTable_);
	slot->setRange(-1, 254);
	slot->setSpecialValueText("—");
	slot->setValue(sp.slot);
	sceneTable_->setCellWidget(r, 2, slot);
	auto *track = new QComboBox(sceneTable_);
	track->addItem("—", 0);
	track->addItem("Ligar", 1);
	track->addItem("Desligar", 2);
	selectData(track, sp.tracking);
	sceneTable_->setCellWidget(r, 3, track);
	auto *when = new QComboBox(sceneTable_);
	when->addItem("Na Prévia", 1);
	when->addItem("No Programa", 0);
	selectData(when, sp.onPreview ? 1 : 0);
	sceneTable_->setCellWidget(r, 4, when);
}

void SettingsDialog::loadScenes()
{
	sceneTable_->setRowCount(0);
	for (auto &sp : s_.scenePresets)
		addSceneRow(sp);
}

void SettingsDialog::storeScenes()
{
	s_.scenePresets.clear();
	for (int r = 0; r < sceneTable_->rowCount(); r++) {
		auto *scene = qobject_cast<QComboBox *>(sceneTable_->cellWidget(r, 0));
		auto *cam = qobject_cast<QComboBox *>(sceneTable_->cellWidget(r, 1));
		auto *slot = qobject_cast<QSpinBox *>(sceneTable_->cellWidget(r, 2));
		auto *track = qobject_cast<QComboBox *>(sceneTable_->cellWidget(r, 3));
		auto *when = qobject_cast<QComboBox *>(sceneTable_->cellWidget(r, 4));
		if (!scene || !cam || !slot || !when || !track)
			continue;
		ScenePreset sp;
		sp.scene = ss(scene->currentText().trimmed());
		sp.cameraId = ss(cam->currentData().toString());
		sp.slot = slot->value();
		sp.onPreview = when->currentData().toInt() == 1;
		sp.tracking = track->currentData().toInt();
		if (!sp.scene.empty())
			s_.scenePresets.push_back(sp);
	}
}

// ---------------------------------------------------------------- carregar / guardar tudo

void SettingsDialog::loadAll()
{
	camIdx_ = -1;
	refreshCamList();
	int active = 0;
	for (size_t i = 0; i < s_.cameras.size(); i++)
		if (s_.cameras[i].id == s_.activeCameraId)
			active = (int)i;
	camList_->setCurrentRow(active);
	loadCamera(active);

	joyEnabled_->setChecked(s_.joystickEnabled);
	joyLoaded_ = s_.joystickEnabled;
	joyDevice_->clear();
	joyDevice_->addItem("");
	for (auto &n : PluginState::get().engine().joystickDevices())
		joyDevice_->addItem(qs(n));
	joyDevice_->setCurrentText(qs(s_.joystickName));
	selectData(panAxis_, s_.axisMap.panAxis);
	selectData(tiltAxis_, s_.axisMap.tiltAxis);
	selectData(zoomAxis_, s_.axisMap.zoomAxis);
	fullPanTilt_->setChecked(s_.axisMap.fullPanTilt);
	limitDiag_->setChecked(s_.axisMap.limitDiagonal);
	holdMs_->setValue(s_.holdMs);
	loadBindings();

	loadAxis(s_.motion.pan, pan_);
	loadAxis(s_.motion.tilt, tilt_);
	loadAxis(s_.motion.zoom, zoom_);
	angTol_->setValue(s_.motion.angularToleranceDeg);
	selectData(priority_, (int)s_.motion.priority);
	lockAxis_->setChecked(s_.motion.lockSingleAxis);
	ptPercent_->setValue(s_.motion.panTiltSpeedPercent);
	zoomPercent_->setValue(s_.motion.zoomSpeedPercent);
	loadedPt_ = s_.motion.panTiltSpeedPercent;
	loadedZoom_ = s_.motion.zoomSpeedPercent;
	reduceZoom_->setChecked(s_.motion.reducePanTiltWithZoom);
	reduceMin_->setValue(s_.motion.zoomReductionMinPercent);

	scenesEnabled_->setChecked(s_.scenePresetsEnabled);
	loadScenes();
	liveWarn_->setChecked(s_.liveWarning);
	liveLimit_->setChecked(s_.liveLimitSpeed);
	livePercent_->setValue(s_.liveSpeedPercent);
	selectData(liveGuard_, (int)s_.liveGuard);
}

void SettingsDialog::storeAll()
{
	storeCamera(camIdx_);
	// a caixa só vale se foi mexida aqui; senão, fica o estado atual do botão de joystick do painel
	s_.joystickEnabled = joyEnabled_->isChecked() != joyLoaded_ ? joyEnabled_->isChecked()
								    : PluginState::get().settings().joystickEnabled;
	joyLoaded_ = s_.joystickEnabled;
	if (joyEnabled_->isChecked() != s_.joystickEnabled)
		joyEnabled_->setChecked(s_.joystickEnabled);
	s_.joystickName = ss(joyDevice_->currentText().trimmed());
	s_.axisMap.panAxis = panAxis_->currentData().toInt();
	s_.axisMap.tiltAxis = tiltAxis_->currentData().toInt();
	s_.axisMap.zoomAxis = zoomAxis_->currentData().toInt();
	s_.axisMap.fullPanTilt = fullPanTilt_->isChecked();
	s_.axisMap.limitDiagonal = limitDiag_->isChecked();
	s_.holdMs = holdMs_->value();
	storeBindings();

	storeAxis(s_.motion.pan, pan_);
	storeAxis(s_.motion.tilt, tilt_);
	storeAxis(s_.motion.zoom, zoom_);
	s_.motion.angularToleranceDeg = angTol_->value();
	s_.motion.priority = (AxisPriority)priority_->currentData().toInt();
	s_.motion.lockSingleAxis = lockAxis_->isChecked();
	s_.motion.panTiltSpeedPercent = ptPercent_->value();
	s_.motion.zoomSpeedPercent = zoomPercent_->value();
	s_.motion.reducePanTiltWithZoom = reduceZoom_->isChecked();
	s_.motion.zoomReductionMinPercent = reduceMin_->value();

	s_.scenePresetsEnabled = scenesEnabled_->isChecked();
	storeScenes();
	s_.liveWarning = liveWarn_->isChecked();
	s_.liveLimitSpeed = liveLimit_->isChecked();
	s_.liveSpeedPercent = livePercent_->value();
	s_.liveGuard = (LiveGuard)liveGuard_->currentData().toInt();
}

// ---------------------------------------------------------------- abrir

void openSettingsDialog(QWidget *parent)
{
	static QPointer<SettingsDialog> dlg;
	if (dlg) {
		dlg->raise();
		dlg->activateWindow();
		return;
	}
	QWidget *p = parent ? parent->window() : nullptr;
	dlg = new SettingsDialog(p);
	dlg->show();
}

} // namespace ptz
