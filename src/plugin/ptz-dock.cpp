// PTZ Studio OBS - painel (dock) dentro do OBS
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "ptz-dock.hpp"
#include "config-store.hpp"
#include "plugin-state.hpp"

#include "../core/perf.hpp"

#include <QComboBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <QLineEdit>

#include <algorithm>
#include <cmath>

namespace ptz {

namespace {

// Seta desenhada (não depende de fonte): ângulo 0 = direita, 90 = cima.
QIcon arrowIcon(double angleDeg, const QColor &color)
{
	const int S = 64;
	QPixmap pm(S, S);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(S / 2.0, S / 2.0);
	p.rotate(-angleDeg);
	QPainterPath path;
	path.moveTo(22, 0);
	path.lineTo(2, -16);
	path.lineTo(2, -6);
	path.lineTo(-20, -6);
	path.lineTo(-20, 6);
	path.lineTo(2, 6);
	path.lineTo(2, 16);
	path.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPath(path);
	return QIcon(pm);
}

QIcon homeIcon(const QColor &color)
{
	const int S = 64;
	QPixmap pm(S, S);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	QPainterPath roof;
	roof.moveTo(32, 10);
	roof.lineTo(56, 32);
	roof.lineTo(8, 32);
	roof.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPath(roof);
	p.drawRect(16, 31, 32, 23);
	p.setCompositionMode(QPainter::CompositionMode_Clear);
	p.drawRect(28, 40, 9, 14);
	return QIcon(pm);
}

QToolButton *mkButton(const QString &text, const QString &tip, QWidget *parent)
{
	auto *b = new QToolButton(parent);
	b->setText(text);
	b->setToolTip(tip);
	b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	b->setMinimumHeight(28);
	b->setFocusPolicy(Qt::NoFocus);
	return b;
}

} // namespace

PtzDock::PtzDock(QWidget *parent) : QWidget(parent)
{
	setObjectName("PtzStudioDock");
	setMinimumWidth(240);
	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(6, 6, 6, 6);
	root->setSpacing(6);

	// câmera + estado
	auto *top = new QHBoxLayout();
	camCombo_ = new QComboBox(this);
	camCombo_->setToolTip("Câmera controlada agora");
	camCombo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	linkDot_ = new QLabel(this);
	linkDot_->setFixedSize(14, 14);
	liveBadge_ = new QLabel("NO AR", this);
	liveBadge_->setAlignment(Qt::AlignCenter);
	liveBadge_->setStyleSheet("QLabel{background:#d32f2f;color:white;font-weight:bold;border-radius:3px;padding:1px 6px;}");
	liveBadge_->setToolTip("A câmera controlada está na transmissão (fonte visível no Programa)");
	liveBadge_->hide();
	auto *gear = new QToolButton(this);
	gear->setText("⚙");
	gear->setToolTip("Configurações do PTZ Studio");
	gear->setFocusPolicy(Qt::NoFocus);
	connect(gear, &QToolButton::clicked, this, [this] { openSettingsDialog(this); });
	top->addWidget(linkDot_);
	top->addWidget(camCombo_, 1);
	top->addWidget(liveBadge_);
	top->addWidget(gear);
	root->addLayout(top);

	// setas + zoom
	auto *mid = new QHBoxLayout();
	auto *grid = new QGridLayout();
	grid->setSpacing(4);
	static const int dirs[9][2] = {{-1, 1}, {0, 1}, {1, 1}, {-1, 0}, {0, 0}, {1, 0}, {-1, -1}, {0, -1}, {1, -1}};
	static const char *tips[9] = {"Cima e esquerda", "Cima", "Cima e direita", "Esquerda", "Posição inicial (Home)",
				      "Direita", "Baixo e esquerda", "Baixo", "Baixo e direita"};
	for (int i = 0; i < 9; i++) {
		auto *b = new QToolButton(this);
		b->setToolTip(QString::fromUtf8(tips[i]));
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		b->setMinimumSize(40, 40);
		b->setIconSize(QSize(22, 22));
		b->setFocusPolicy(Qt::NoFocus);
		arrows_[i] = b;
		grid->addWidget(b, i / 3, i % 3);
		int dx = dirs[i][0], dy = dirs[i][1];
		if (i == 4) {
			connect(b, &QToolButton::clicked, this, [] { PluginState::get().engine().uiHome(); });
		} else {
			connect(b, &QToolButton::pressed, this,
				[dx, dy] { PluginState::get().engine().setUiArrow(dx, dy); });
			connect(b, &QToolButton::released, this, [] { PluginState::get().engine().setUiArrow(0, 0); });
		}
	}
	mid->addLayout(grid, 3);

	auto *zcol = new QVBoxLayout();
	zcol->setSpacing(4);
	auto *zl = new QLabel("Zoom", this);
	zl->setAlignment(Qt::AlignCenter);
	zoomIn_ = mkButton("+", "Aproximar (segure)", this);
	zoomOut_ = mkButton("−", "Afastar (segure)", this);
	for (auto *b : {zoomIn_, zoomOut_}) {
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		b->setMinimumSize(40, 40);
		QFont f = b->font();
		f.setPointSize(f.pointSize() + 6);
		f.setBold(true);
		b->setFont(f);
	}
	connect(zoomIn_, &QToolButton::pressed, this, [] { PluginState::get().engine().setUiZoom(1); });
	connect(zoomIn_, &QToolButton::released, this, [] { PluginState::get().engine().setUiZoom(0); });
	connect(zoomOut_, &QToolButton::pressed, this, [] { PluginState::get().engine().setUiZoom(-1); });
	connect(zoomOut_, &QToolButton::released, this, [] { PluginState::get().engine().setUiZoom(0); });
	zoomInfo_ = new QLabel("—", this);
	zoomInfo_->setAlignment(Qt::AlignCenter);
	zoomInfo_->setToolTip("Posição do zoom lida da câmera");
	zcol->addWidget(zl);
	zcol->addWidget(zoomIn_, 1);
	zcol->addWidget(zoomOut_, 1);
	zcol->addWidget(zoomInfo_);
	mid->addLayout(zcol, 1);
	root->addLayout(mid);

	// velocidades
	auto *spd = new QGridLayout();
	spd->setHorizontalSpacing(6);
	ptSpeed_ = new QSlider(Qt::Horizontal, this);
	zoomSpeed_ = new QSlider(Qt::Horizontal, this);
	for (auto *s : {ptSpeed_, zoomSpeed_}) {
		s->setRange(1, 100);
		s->setFocusPolicy(Qt::NoFocus);
	}
	ptLbl_ = new QLabel(this);
	zoomLbl_ = new QLabel(this);
	ptLbl_->setMinimumWidth(38);
	zoomLbl_->setMinimumWidth(38);
	spd->addWidget(new QLabel("Pan/Tilt", this), 0, 0);
	spd->addWidget(ptSpeed_, 0, 1);
	spd->addWidget(ptLbl_, 0, 2);
	spd->addWidget(new QLabel("Zoom", this), 1, 0);
	spd->addWidget(zoomSpeed_, 1, 1);
	spd->addWidget(zoomLbl_, 1, 2);
	root->addLayout(spd);
	speedApply_.setSingleShot(true);
	speedApply_.setInterval(250);
	connect(&speedApply_, &QTimer::timeout, this, &PtzDock::applySpeed);
	auto onSpeed = [this] {
		ptLbl_->setText(QString("%1%").arg(ptSpeed_->value()));
		zoomLbl_->setText(QString("%1%").arg(zoomSpeed_->value()));
		if (!updating_)
			speedApply_.start();
	};
	connect(ptSpeed_, &QSlider::valueChanged, this, onSpeed);
	connect(zoomSpeed_, &QSlider::valueChanged, this, onSpeed);

	// foco e imagem
	auto *fbox = new QHBoxLayout();
	fbox->setSpacing(3);
	focusNear_ = mkButton("Foco −", "Foco mais perto (segure)", this);
	focusFar_ = mkButton("Foco +", "Foco mais longe (segure)", this);
	afBtn_ = mkButton("AF", "Foco automático ligado/desligado", this);
	afBtn_->setCheckable(true);
	afBtn_->setStyleSheet("QToolButton:checked{background:#2f6fde;color:white;}");
	afBtn_->setChecked(true);
	onePush_ = mkButton("Focar", "Focar agora (1 toque)", this);
	connect(focusNear_, &QToolButton::pressed, this, [] { PluginState::get().engine().setUiFocus(-1); });
	connect(focusNear_, &QToolButton::released, this, [] { PluginState::get().engine().setUiFocus(0); });
	connect(focusFar_, &QToolButton::pressed, this, [] { PluginState::get().engine().setUiFocus(1); });
	connect(focusFar_, &QToolButton::released, this, [] { PluginState::get().engine().setUiFocus(0); });
	connect(afBtn_, &QToolButton::toggled, this, [](bool on) { PluginState::get().engine().autoFocus(on); });
	connect(onePush_, &QToolButton::clicked, this, [this] {
		PluginState::get().engine().focusOnePush();
		QSignalBlocker b(afBtn_);
		afBtn_->setChecked(false);
	});
	for (auto *b : {focusNear_, focusFar_, afBtn_, onePush_})
		fbox->addWidget(b);
	root->addLayout(fbox);

	auto *ibox = new QHBoxLayout();
	ibox->setSpacing(3);
	brMinus_ = mkButton("Brilho −", "Brilho da imagem − (segure para repetir)", this);
	brPlus_ = mkButton("Brilho +", "Brilho da imagem + (segure para repetir)", this);
	exMinus_ = mkButton("Exp −", "Exposição − (segure para repetir)", this);
	exPlus_ = mkButton("Exp +", "Exposição + (segure para repetir)", this);
	for (auto *b : {brMinus_, brPlus_, exMinus_, exPlus_}) {
		b->setAutoRepeat(true);
		b->setAutoRepeatDelay(400);
		b->setAutoRepeatInterval(250);
		ibox->addWidget(b);
	}
	connect(brMinus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(true, -1); });
	connect(brPlus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(true, 1); });
	connect(exMinus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(false, -1); });
	connect(exPlus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(false, 1); });
	root->addLayout(ibox);

	// presets
	auto *pbox = new QGroupBox("Presets", this);
	auto *pv = new QVBoxLayout(pbox);
	pv->setContentsMargins(4, 4, 4, 4);
	presetBox_ = new QWidget(pbox);
	presetGrid_ = new QGridLayout(presetBox_);
	presetGrid_->setContentsMargins(0, 0, 0, 0);
	presetGrid_->setSpacing(3);
	pv->addWidget(presetBox_);
	saveMode_ = mkButton("Gravar posição no próximo preset clicado", "Ligue e clique num preset para gravar nele a posição atual da câmera", pbox);
	saveMode_->setCheckable(true);
	saveMode_->setStyleSheet("QToolButton:checked{background:#c62828;color:white;}");
	pv->addWidget(saveMode_);
	root->addWidget(pbox);

	// estado
	status_ = new QLabel(this);
	status_->setWordWrap(true);
	msg_ = new QLabel(this);
	msg_->setWordWrap(true);
	msg_->setStyleSheet("QLabel{color:#4aa3ff;}");
	root->addWidget(status_);
	root->addWidget(msg_);
	root->addStretch(1);

	msgClear_.setSingleShot(true);
	msgClear_.setInterval(6000);
	connect(&msgClear_, &QTimer::timeout, msg_, &QLabel::clear);

	connect(camCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
		if (updating_ || idx < 0)
			return;
		Settings s = PluginState::get().settings();
		std::string id = ss(camCombo_->itemData(idx).toString());
		if (id == s.activeCameraId)
			return;
		releaseAll();
		s.activeCameraId = id;
		QTimer::singleShot(0, this, [s] { PluginState::get().apply(s); });
	});
	connect(&PluginState::get(), &PluginState::settingsChanged, this, &PtzDock::rebuild);

	buildIcons();
	rebuild();
	// 5 atualizações por segundo, só com o painel visível (hide/show ligam e desligam o timer).
	// Nada é redesenhado se o estado não mudou.
	timer_.setInterval(200);
	connect(&timer_, &QTimer::timeout, this, &PtzDock::refresh);
}

PtzDock::~PtzDock()
{
	releaseAll();
}

void PtzDock::buildIcons()
{
	QColor c = palette().color(QPalette::ButtonText);
	static const double ang[9] = {135, 90, 45, 180, 0, 0, 225, 270, 315};
	for (int i = 0; i < 9; i++)
		arrows_[i]->setIcon(i == 4 ? homeIcon(QColor(0x4a, 0xa3, 0xff)) : arrowIcon(ang[i], c));
}

void PtzDock::changeEvent(QEvent *e)
{
	if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)
		buildIcons();
	QWidget::changeEvent(e);
}

void PtzDock::hideEvent(QHideEvent *e)
{
	releaseAll(); // painel escondido no meio de um clique: a câmera nunca fica andando
	timer_.stop(); // painel fechado/escondido atrás de outra aba: zero trabalho na tela do OBS
	QWidget::hideEvent(e);
}

void PtzDock::showEvent(QShowEvent *e)
{
	QWidget::showEvent(e);
	refresh();
	timer_.start();
}

void PtzDock::releaseAll()
{
	auto &e = PluginState::get().engine();
	e.setUiArrow(0, 0);
	e.setUiZoom(0);
	e.setUiFocus(0);
}

void PtzDock::applySpeed()
{
	Settings s = PluginState::get().settings();
	if (s.motion.panTiltSpeedPercent == ptSpeed_->value() && s.motion.zoomSpeedPercent == zoomSpeed_->value())
		return;
	s.motion.panTiltSpeedPercent = ptSpeed_->value();
	s.motion.zoomSpeedPercent = zoomSpeed_->value();
	PluginState::get().apply(s);
}

// Chamado quando as configurações mudam. Só refaz o que realmente mudou: mexer na velocidade, por exemplo,
// não recria a lista de câmeras nem os botões de preset.
void PtzDock::rebuild()
{
	updating_ = true;
	const Settings &s = PluginState::get().settings();
	QString camSig;
	for (auto &c : s.cameras)
		camSig += qs(c.id) + '\x1f' + qs(c.name) + '\x1e';
	if (camSig != camSig_) {
		camSig_ = camSig;
		camCombo_->clear();
		for (auto &c : s.cameras)
			camCombo_->addItem(qs(c.name), qs(c.id));
	}
	int sel = camCombo_->findData(qs(s.activeCameraId));
	if (sel >= 0 && sel != camCombo_->currentIndex())
		camCombo_->setCurrentIndex(sel);
	if (ptSpeed_->value() != s.motion.panTiltSpeedPercent)
		ptSpeed_->setValue(s.motion.panTiltSpeedPercent);
	if (zoomSpeed_->value() != s.motion.zoomSpeedPercent)
		zoomSpeed_->setValue(s.motion.zoomSpeedPercent);
	ptLbl_->setText(QString("%1%").arg(ptSpeed_->value()));
	zoomLbl_->setText(QString("%1%").arg(zoomSpeed_->value()));
	updating_ = false;

	auto *cam = s.activeCamera();
	QString presetSig = QString("%1|%2|%3|").arg(cam ? qs(cam->id) : QString()).arg(s.presetButtons).arg(cam ? cam->presetSlotMax : 0);
	if (cam)
		for (int i = 1; i <= s.presetButtons; i++)
			presetSig += qs(s.presetName(cam->id, i)) + '\x1f';
	if (presetSig != presetSig_) {
		presetSig_ = presetSig;
		rebuildPresets();
	}
}

void PtzDock::rebuildPresets()
{
	for (auto *b : presets_)
		b->deleteLater();
	presets_.clear();
	const Settings &s = PluginState::get().settings();
	auto *cam = s.activeCamera();
	int n = s.presetButtons;
	int maxSlot = cam ? cam->presetSlotMax : 254;
	for (int i = 0; i < n; i++) {
		int slot = i + 1;
		if (slot > maxSlot)
			break;
		QString name = cam ? qs(s.presetName(cam->id, slot)) : QString();
		auto *b = new QToolButton(presetBox_);
		b->setText(name.isEmpty() ? QString::number(slot) : QString("%1\n%2").arg(slot).arg(name.left(10)));
		b->setToolTip(name.isEmpty() ? QString("Preset %1 (clique: acionar; botão direito: opções)").arg(slot)
					     : QString("Preset %1 – %2").arg(slot).arg(name));
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		b->setMinimumHeight(name.isEmpty() ? 30 : 40);
		b->setFocusPolicy(Qt::NoFocus);
		b->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(b, &QToolButton::clicked, this, [this, slot] { presetClicked(slot); });
		connect(b, &QToolButton::customContextMenuRequested, this,
			[this, slot, b](const QPoint &p) { presetMenu(slot, b->mapToGlobal(p)); });
		presetGrid_->addWidget(b, i / 4, i % 4);
		presets_.push_back(b);
	}
}

void PtzDock::presetClicked(int slot)
{
	auto &e = PluginState::get().engine();
	if (saveMode_->isChecked()) {
		saveMode_->setChecked(false);
		auto r = QMessageBox::question(this, "Gravar preset",
					       QString("Gravar a posição atual da câmera no preset %1?").arg(slot));
		if (r == QMessageBox::Yes)
			e.uiSavePreset(slot);
		return;
	}
	e.uiRecallPreset(slot);
}

void PtzDock::presetMenu(int slot, const QPoint &globalPos)
{
	QMenu m(this);
	auto *aGo = m.addAction(QString("Acionar preset %1").arg(slot));
	auto *aSave = m.addAction("Gravar a posição atual aqui...");
	auto *aName = m.addAction("Renomear...");
	auto *chosen = m.exec(globalPos);
	auto &e = PluginState::get().engine();
	if (chosen == aGo) {
		e.uiRecallPreset(slot);
	} else if (chosen == aSave) {
		auto r = QMessageBox::question(this, "Gravar preset",
					       QString("Gravar a posição atual da câmera no preset %1?").arg(slot));
		if (r == QMessageBox::Yes)
			e.uiSavePreset(slot);
	} else if (chosen == aName) {
		Settings s = PluginState::get().settings();
		auto *cam = s.activeCamera();
		if (!cam)
			return;
		bool ok = false;
		QString cur = qs(s.presetName(cam->id, slot));
		QString name = QInputDialog::getText(this, "Renomear preset", QString("Nome do preset %1:").arg(slot),
						     QLineEdit::Normal, cur, &ok);
		if (!ok)
			return;
		std::string camId = cam->id;
		auto &v = s.presetNames;
		v.erase(std::remove_if(v.begin(), v.end(),
				       [&](const PresetName &p) { return p.cameraId == camId && p.slot == slot; }),
			v.end());
		if (!name.trimmed().isEmpty())
			v.push_back(PresetName{camId, slot, ss(name.trimmed())});
		PluginState::get().apply(s);
	}
}

void PtzDock::refresh()
{
	if (window() && window()->isMinimized())
		return; // OBS minimizado: ninguém está vendo
	QElapsedTimer cost;
	cost.start();
	auto &e = PluginState::get().engine();
	EngineStatus st = e.status();
	const Settings &s = PluginState::get().settings();
	// câmera trocada pelo controle/atalho: acompanha na lista sem reaplicar nada
	if (!st.cameraId.empty() && camCombo_->currentData().toString() != qs(st.cameraId)) {
		int i = camCombo_->findData(qs(st.cameraId));
		if (i >= 0) {
			updating_ = true;
			camCombo_->setCurrentIndex(i);
			updating_ = false;
		}
	}

	QString color = "#777";
	switch (st.link) {
	case LinkState::Conectado:
		color = "#2e7d32";
		break;
	case LinkState::Conectando:
		color = "#f9a825";
		break;
	case LinkState::Erro:
		color = "#ef6c00";
		break;
	case LinkState::Desconectado:
		color = "#c62828";
		break;
	}
	// setStyleSheet refaz o estilo do widget: só quando a cor muda de verdade
	if (color != dotColor_) {
		dotColor_ = color;
		linkDot_->setStyleSheet(QString("QLabel{background:%1;border-radius:7px;}").arg(color));
	}
	QString tip = QString("%1 – %2").arg(QString::fromUtf8(linkStateName(st.link))).arg(qs(st.linkDetail));
	if (tip != linkDot_->toolTip())
		linkDot_->setToolTip(tip);
	bool badge = s.liveWarning && st.live;
	if (badge != liveBadge_->isVisible())
		liveBadge_->setVisible(badge);

	QString line = QString::fromUtf8(linkStateName(st.link));
	if (st.link == LinkState::Conectado && st.rttMs >= 0)
		line += QString(" (%1 ms)").arg((int)std::lround(st.rttMs));
	line += " · ";
	line += st.joystickConnected ? QString("Controle: %1").arg(qs(st.joystickName))
				     : (s.joystickEnabled ? "Controle não encontrado" : "Controle desligado");
	if (!st.traveling.empty())
		line += QString("\nIndo para %1...").arg(qs(st.traveling));
	else if (st.waitingNeutral && st.link == LinkState::Conectado)
		line += "\nSolte o analógico (volte ao centro) para mover de novo";
	if (st.holdingAction != Action::Nenhuma)
		line += QString("\nSegure para confirmar: %1 %2%")
				.arg(QString::fromUtf8(actionName(st.holdingAction)))
				.arg((int)(st.holdProgress * 100));
	if (st.live && s.liveLimitSpeed)
		line += QString("\nNo ar: velocidade limitada a %1%").arg(s.liveSpeedPercent);
	if (line != status_->text())
		status_->setText(line);

	if (st.zoomFraction >= 0) {
		QString z = QString("%1%").arg((int)std::lround(st.zoomFraction * 100));
		if (s.motion.reducePanTiltWithZoom && st.panTiltZoomFactor < 0.995)
			z += QString("\nP/T ×%1").arg(st.panTiltZoomFactor, 0, 'f', 2);
		if (z != zoomInfo_->text())
			zoomInfo_->setText(z);
	} else if (zoomInfo_->text() != "—") {
		zoomInfo_->setText("—");
	}

	auto msgs = e.takeMessages();
	if (!msgs.empty()) {
		msg_->setText(qs(msgs.back()));
		msgClear_.start();
	}
	perf::addUiSeconds(cost.nsecsElapsed() / 1e9);
}

} // namespace ptz
