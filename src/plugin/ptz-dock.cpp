// PTZ Studio OBS - painel de controle (dock) e painel de presets
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#include "ptz-dock.hpp"
#include "config-store.hpp"
#include "plugin-state.hpp"

#include "../core/perf.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QInputDevice>
#include <QMainWindow>
#include <QMouseEvent>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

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

// Controle (joystick) desenhado: corpo com as duas pegadas, direcional à esquerda e dois botões à direita.
// Desativado: cinza e cortado por uma faixa.
QIcon gamepadIcon(const QColor &color, bool slashed)
{
	const int S = 64;
	QPixmap pm(S, S);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	QPainterPath body;
	body.moveTo(14, 20);
	body.cubicTo(20, 16, 44, 16, 50, 20);
	body.cubicTo(58, 25, 62, 44, 58, 50);
	body.cubicTo(54, 56, 47, 52, 42, 44);
	body.lineTo(22, 44);
	body.cubicTo(17, 52, 10, 56, 6, 50);
	body.cubicTo(2, 44, 6, 25, 14, 20);
	body.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPath(body);
	p.setCompositionMode(QPainter::CompositionMode_Clear);
	p.drawRect(15, 28, 12, 4); // direcional
	p.drawRect(19, 24, 4, 12);
	p.drawEllipse(QPointF(42, 27), 3, 3); // botões
	p.drawEllipse(QPointF(48, 33), 3, 3);
	if (slashed) {
		p.setCompositionMode(QPainter::CompositionMode_Clear);
		p.setPen(QPen(Qt::black, 11, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(QPointF(10, 10), QPointF(54, 54));
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		p.setPen(QPen(color, 5, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(QPointF(10, 10), QPointF(54, 54));
	}
	return QIcon(pm);
}

QToolButton *mkButton(const QString &text, const QString &tip, QWidget *parent, int minH = 24)
{
	auto *b = new QToolButton(parent);
	b->setText(text);
	b->setToolTip(tip);
	b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	b->setMinimumHeight(minH);
	b->setMinimumWidth(10);
	b->setFocusPolicy(Qt::NoFocus);
	return b;
}

QLabel *smallLabel(const QString &t, QWidget *parent)
{
	auto *l = new QLabel(t, parent);
	l->setStyleSheet("QLabel{color:palette(mid);font-size:8pt;border:none;background:transparent;}");
	return l;
}

const char *linkColor(LinkState s)
{
	switch (s) {
	case LinkState::Conectado:
		return "#2e7d32";
	case LinkState::Conectando:
		return "#f9a825";
	case LinkState::Erro:
		return "#ef6c00";
	case LinkState::Desconectado:
		return "#c62828";
	}
	return "#777";
}

} // namespace

bool askLiveConfirm(QWidget *parent, const QString &what)
{
	auto st = PluginState::get().engine().status();
	QString cam = st.cameraName.empty() ? QString("A câmera") : qs(st.cameraName);
	QString msg = st.live ? QString("%1 está no ar.\n\n%2 mesmo assim? A imagem da transmissão vai se mover.")
					.arg(cam, what)
			      : QString("O plug-in não sabe se %1 está no ar (escolha a \"Fonte no OBS\" em Configurações › "
					"Câmeras).\n\n%2 mesmo assim? Se ela estiver no ar, a imagem da transmissão vai se mover.")
					.arg(cam, what);
	auto r = QMessageBox::question(parent, st.live ? "Câmera no ar" : "Câmera talvez no ar", msg,
				       QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
	return r == QMessageBox::Yes;
}

// ================================================================ painel de controle

PtzDock::PtzDock(QWidget *parent) : QWidget(parent)
{
	setObjectName("PtzStudioDock");

	// câmeras (botões montados em rebuildCameras)
	camBox_ = new QWidget(this);
	camGrid_ = new QGridLayout(camBox_);
	camGrid_->setContentsMargins(0, 0, 0, 0);
	camGrid_->setSpacing(3);
	gear_ = new QToolButton(this);
	gear_->setText("⚙");
	gear_->setToolTip("Configurações do PTZ Studio");
	gear_->setFixedSize(30, 30);
	gear_->setFocusPolicy(Qt::NoFocus);
	connect(gear_, &QToolButton::clicked, this, [this] { openSettingsDialog(this); });
	// rastreamento por IA: botão pequeno ao lado da engrenagem (aparece conforme o teste de recursos)
	aiBtn_ = new QToolButton(this);
	aiBtn_->setText("IA");
	aiBtn_->setCheckable(true);
	aiBtn_->setFixedSize(30, 30);
	aiBtn_->setFocusPolicy(Qt::NoFocus);
	aiBtn_->setStyleSheet("QToolButton{font-weight:bold;font-size:8pt;}"
			      "QToolButton:checked{background:#7e57c2;color:white;border:1px solid #b39ddb;border-radius:3px;}");
	aiBtn_->hide();
	connect(aiBtn_, &QToolButton::clicked, this, &PtzDock::onAiClicked);
	// joystick ativo/desativado: só um ícone, ao lado do IA (o estado vem das configurações, em refresh)
	joyBtn_ = new QToolButton(this);
	joyBtn_->setFixedSize(30, 30);
	joyBtn_->setIconSize(QSize(22, 22));
	joyBtn_->setFocusPolicy(Qt::NoFocus);
	joyBtn_->setAutoRaise(false);
	connect(joyBtn_, &QToolButton::clicked, this, &PtzDock::onJoyClicked);

	// setas (Home no centro)
	arrowsBox_ = new QWidget(this);
	auto *grid = new QGridLayout(arrowsBox_);
	grid->setContentsMargins(0, 0, 0, 0);
	grid->setSpacing(3);
	static const int dirs[9][2] = {{-1, 1}, {0, 1}, {1, 1}, {-1, 0}, {0, 0}, {1, 0}, {-1, -1}, {0, -1}, {1, -1}};
	static const char *tips[9] = {"Cima e esquerda", "Cima", "Cima e direita", "Esquerda",
				      "Posição inicial (Home): segure meio segundo",
				      "Direita", "Baixo e esquerda", "Baixo", "Baixo e direita"};
	for (int i = 0; i < 9; i++) {
		auto *b = new QToolButton(arrowsBox_);
		b->setToolTip(QString::fromUtf8(tips[i]));
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		b->setMinimumSize(42, 40);
		b->setIconSize(QSize(21, 21));
		b->setFocusPolicy(Qt::NoFocus);
		arrows_[i] = b;
		grid->addWidget(b, i / 3, i % 3);
		int dx = dirs[i][0], dy = dirs[i][1];
		if (i == 4) {
			// Home no meio das setas: um clique sem querer não pode mandar a câmera embora. Só segurando.
			connect(b, &QToolButton::pressed, this, &PtzDock::homePressed);
			connect(b, &QToolButton::released, this, &PtzDock::homeReleased);
		} else {
			b->installEventFilter(this);
			connect(b, &QToolButton::pressed, this, [this, b, dx, dy] { startHold(b, HoldKind::Seta, dx, dy); });
			connect(b, &QToolButton::released, this, [this, b] { endHold(b); });
		}
	}
	homeTimer_.setInterval(50);
	connect(&homeTimer_, &QTimer::timeout, this, &PtzDock::homeTick);
	holdTimer_.setInterval(100);
	connect(&holdTimer_, &QTimer::timeout, this, &PtzDock::checkHolds);
	// janela do OBS perdeu o foco (Alt+Tab, aviso do Windows, outro programa): solta na hora
	connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
		if (st != Qt::ApplicationActive && !holds_.empty())
			dropHolds("A janela do OBS perdeu o foco: botão solto por segurança.");
	});

	// zoom
	zoomBox_ = new QWidget(this);
	auto *zv = new QVBoxLayout(zoomBox_);
	zv->setContentsMargins(0, 0, 0, 0);
	zv->setSpacing(3);
	zoomIn_ = mkButton("+", "Aproximar (segure)", zoomBox_, 36);
	zoomOut_ = mkButton("−", "Afastar (segure)", zoomBox_, 36);
	for (auto *b : {zoomIn_, zoomOut_}) {
		QFont f = b->font();
		f.setPointSize(f.pointSize() + 5);
		f.setBold(true);
		b->setFont(f);
		b->setMinimumWidth(40);
		b->setMaximumWidth(56);
	}
	for (auto *b : {zoomIn_, zoomOut_}) {
		b->installEventFilter(this);
		int dir = b == zoomIn_ ? 1 : -1;
		connect(b, &QToolButton::pressed, this, [this, b, dir] { startHold(b, HoldKind::Zoom, dir, 0); });
		connect(b, &QToolButton::released, this, [this, b] { endHold(b); });
	}
	zoomInfo_ = smallLabel("Z —", zoomBox_);
	zoomInfo_->setAlignment(Qt::AlignCenter);
	zoomInfo_->setToolTip("Posição do zoom lida da câmera (e a redução de velocidade de Pan/Tilt, se estiver agindo)");
	zv->addWidget(zoomIn_, 1);
	zv->addWidget(zoomOut_, 1);
	zv->addWidget(zoomInfo_);

	// velocidades + estado
	speedBox_ = new QWidget(this);
	auto *sv = new QVBoxLayout(speedBox_);
	sv->setContentsMargins(0, 0, 0, 0);
	sv->setSpacing(2);
	sv->addWidget(smallLabel("Velocidade", speedBox_));
	auto *sg = new QGridLayout();
	sg->setHorizontalSpacing(4);
	sg->setVerticalSpacing(2);
	ptSpeed_ = new QSlider(Qt::Horizontal, speedBox_);
	zoomSpeed_ = new QSlider(Qt::Horizontal, speedBox_);
	for (auto *s : {ptSpeed_, zoomSpeed_}) {
		s->setRange(1, 100);
		s->setFocusPolicy(Qt::NoFocus);
		s->setMinimumWidth(60);
	}
	ptSpeed_->setToolTip("Velocidade máxima de Pan/Tilt");
	zoomSpeed_->setToolTip("Velocidade do zoom (botões da tela, botões e gatilhos do controle, atalhos)");
	ptLbl_ = new QLabel(speedBox_);
	zoomLbl_ = new QLabel(speedBox_);
	ptLbl_->setMinimumWidth(34);
	zoomLbl_->setMinimumWidth(34);
	sg->addWidget(new QLabel("P/T", speedBox_), 0, 0);
	sg->addWidget(ptSpeed_, 0, 1);
	sg->addWidget(ptLbl_, 0, 2);
	sg->addWidget(new QLabel("Zoom", speedBox_), 1, 0);
	sg->addWidget(zoomSpeed_, 1, 1);
	sg->addWidget(zoomLbl_, 1, 2);
	// velocidade de ida ao preset (só aparece se a câmera aceitar o comando; ver o teste de recursos)
	presetSpeed_ = new QSlider(Qt::Horizontal, speedBox_);
	presetSpeed_->setRange(1, 100);
	presetSpeed_->setFocusPolicy(Qt::NoFocus);
	presetSpeed_->setMinimumWidth(60);
	presetSpeed_->setToolTip("Velocidade da câmera indo para um preset");
	presetLbl_ = new QLabel(speedBox_);
	presetLbl_->setMinimumWidth(34);
	presetName_ = new QLabel("Preset", speedBox_);
	sg->addWidget(presetName_, 2, 0);
	sg->addWidget(presetSpeed_, 2, 1);
	sg->addWidget(presetLbl_, 2, 2);
	sv->addLayout(sg);
	presetFollow_ = new QCheckBox("Preset na mesma velocidade do controle", speedBox_);
	presetFollow_->setFocusPolicy(Qt::NoFocus);
	presetFollow_->setStyleSheet("QCheckBox{font-size:8pt;}");
	presetFollow_->setToolTip("Marcado: o preset anda na velocidade do analógico todo inclinado (barra P/T) e fica "
				  "mais devagar no ar, se o limite estiver ligado");
	sv->addWidget(presetFollow_);
	for (QWidget *wd : std::initializer_list<QWidget *>{presetName_, presetSpeed_, presetLbl_, presetFollow_})
		wd->hide();
	status_ = smallLabel("", speedBox_);
	status_->setWordWrap(true);
	msg_ = new QLabel(speedBox_);
	msg_->setWordWrap(true);
	msg_->setStyleSheet("QLabel{color:#4aa3ff;font-size:8pt;}");
	warn_ = new QLabel(speedBox_);
	warn_->setWordWrap(true);
	warn_->setStyleSheet("QLabel{color:#ef6c00;font-size:8pt;}");
	warn_->hide();
	sv->addWidget(status_);
	sv->addWidget(warn_);
	sv->addWidget(msg_);
	speedApply_.setSingleShot(true);
	speedApply_.setInterval(250);
	connect(&speedApply_, &QTimer::timeout, this, &PtzDock::applySpeed);
	auto onSpeed = [this] {
		ptLbl_->setText(QString("%1%").arg(ptSpeed_->value()));
		zoomLbl_->setText(QString("%1%").arg(zoomSpeed_->value()));
		if (presetFollow_->isChecked() && presetSpeed_->value() != ptSpeed_->value()) {
			QSignalBlocker b(presetSpeed_);
			presetSpeed_->setValue(ptSpeed_->value()); // caixa marcada: a barra Preset acompanha a P/T
		}
		presetLbl_->setText(QString("%1%").arg(presetSpeed_->value()));
		if (!updating_)
			speedApply_.start();
	};
	connect(ptSpeed_, &QSlider::valueChanged, this, onSpeed);
	connect(zoomSpeed_, &QSlider::valueChanged, this, onSpeed);
	connect(presetSpeed_, &QSlider::valueChanged, this, onSpeed);
	connect(presetFollow_, &QCheckBox::toggled, this, [this] {
		if (updating_)
			return;
		applySpeed();
	});

	// foco e imagem: quadro separado, longe das velocidades (evita clique sem querer)
	imageBox_ = new QFrame(this);
	imageBox_->setObjectName("ptzImageBox");
	imageBox_->setStyleSheet("QFrame#ptzImageBox{border:1px solid rgba(128,128,140,110);border-radius:4px;"
				 "background:rgba(0,0,0,40);}");
	auto *ig = new QGridLayout(imageBox_);
	ig->setContentsMargins(4, 3, 4, 3);
	ig->setHorizontalSpacing(3);
	ig->setVerticalSpacing(3);
	focusNear_ = mkButton("−", "Foco mais perto (segure)", imageBox_);
	focusFar_ = mkButton("+", "Foco mais longe (segure)", imageBox_);
	afBtn_ = mkButton("AF", "Foco automático ligado/desligado", imageBox_);
	afBtn_->setCheckable(true);
	afBtn_->setChecked(true);
	afBtn_->setStyleSheet("QToolButton:checked{background:#2f6fde;color:white;}");
	onePush_ = mkButton("Focar", "Focar agora (1 toque)", imageBox_);
	brMinus_ = mkButton("☀−", "Brilho da imagem − (segure para repetir)", imageBox_);
	brPlus_ = mkButton("☀+", "Brilho da imagem + (segure para repetir)", imageBox_);
	exMinus_ = mkButton("E−", "Exposição − (segure para repetir)", imageBox_);
	exPlus_ = mkButton("E+", "Exposição + (segure para repetir)", imageBox_);
	ig->addWidget(smallLabel("Foco", imageBox_), 0, 0);
	ig->addWidget(focusNear_, 0, 1);
	ig->addWidget(focusFar_, 0, 2);
	ig->addWidget(afBtn_, 0, 3);
	ig->addWidget(onePush_, 0, 4);
	ig->addWidget(smallLabel("Imagem", imageBox_), 1, 0);
	ig->addWidget(brMinus_, 1, 1);
	ig->addWidget(brPlus_, 1, 2);
	ig->addWidget(exMinus_, 1, 3);
	ig->addWidget(exPlus_, 1, 4);
	for (auto *b : {focusNear_, focusFar_}) {
		b->installEventFilter(this);
		int dir = b == focusFar_ ? 1 : -1;
		connect(b, &QToolButton::pressed, this, [this, b, dir] { startHold(b, HoldKind::Foco, dir, 0); });
		connect(b, &QToolButton::released, this, [this, b] { endHold(b); });
	}
	connect(afBtn_, &QToolButton::toggled, this, [](bool on) { PluginState::get().engine().autoFocus(on); });
	connect(onePush_, &QToolButton::clicked, this, [this] {
		PluginState::get().engine().focusOnePush();
		QSignalBlocker b(afBtn_);
		afBtn_->setChecked(false);
	});
	for (auto *b : {brMinus_, brPlus_, exMinus_, exPlus_}) {
		b->setAutoRepeat(true);
		b->setAutoRepeatDelay(400);
		b->setAutoRepeatInterval(250);
	}
	connect(brMinus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(true, -1); });
	connect(brPlus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(true, 1); });
	connect(exMinus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(false, -1); });
	connect(exPlus_, &QToolButton::clicked, this, [] { PluginState::get().engine().imageStep(false, 1); });

	msgClear_.setSingleShot(true);
	msgClear_.setInterval(6000);
	connect(&msgClear_, &QTimer::timeout, msg_, &QLabel::clear);
	connect(&PluginState::get(), &PluginState::settingsChanged, this, &PtzDock::rebuild);

	buildIcons();
	rebuild();
	applyLayout(false);

	// 5 atualizações por segundo, só com o painel visível (hide/show ligam e desligam o timer).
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
	if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange) {
		buildIcons();
		joyShown_ = -1; // redesenha o ícone do joystick com as cores novas
	}
	QWidget::changeEvent(e);
}

void PtzDock::hideEvent(QHideEvent *e)
{
	if (!holds_.empty())
		dropHolds(QString());
	releaseAll(); // painel escondido no meio de um clique: a câmera nunca fica andando
	homeTimer_.stop();
	timer_.stop(); // painel fechado/escondido atrás de outra aba: zero trabalho na tela do OBS
	QWidget::hideEvent(e);
}

void PtzDock::showEvent(QShowEvent *e)
{
	QWidget::showEvent(e);
	watchDock();
	decideLayout();
	refresh();
	timer_.start();
}

// Acompanha onde o dock do OBS está encaixado.
void PtzDock::watchDock()
{
	if (dockWatched_)
		return;
	auto *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock)
		return;
	dockWatched_ = true;
	connect(dock, &QDockWidget::dockLocationChanged, this,
		[this](Qt::DockWidgetArea) { QTimer::singleShot(0, this, &PtzDock::decideLayout); });
	connect(dock, &QDockWidget::topLevelChanged, this,
		[this](bool) { QTimer::singleShot(0, this, &PtzDock::decideLayout); });
}

// Encaixado em cima ou embaixo: deitado (horizontal). Nas laterais: em pé (vertical).
// Solto (flutuando): pela proporção da janela.
void PtzDock::decideLayout()
{
	auto *dock = qobject_cast<QDockWidget *>(parentWidget());
	auto *mw = dock ? qobject_cast<QMainWindow *>(dock->parentWidget()) : nullptr;
	if (dock && mw && !dock->isFloating()) {
		Qt::DockWidgetArea a = mw->dockWidgetArea(dock);
		if (a == Qt::TopDockWidgetArea || a == Qt::BottomDockWidgetArea)
			applyLayout(true);
		else if (a == Qt::LeftDockWidgetArea || a == Qt::RightDockWidgetArea)
			applyLayout(false);
		return;
	}
	int w = width(), h = std::max(1, height());
	if (horizontal_ && w < h * 1.15)
		applyLayout(false);
	else if (!horizontal_ && w > h * 1.6)
		applyLayout(true);
}

void PtzDock::resizeEvent(QResizeEvent *e)
{
	QWidget::resizeEvent(e);
	auto *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock || dock->isFloating())
		QTimer::singleShot(0, this, &PtzDock::decideLayout); // solto: segue a proporção da janela
}

void PtzDock::applyLayout(bool horizontal)
{
	if (layoutDone_ && horizontal == horizontal_)
		return;
	horizontal_ = horizontal;
	layoutDone_ = true;
	delete layout(); // apaga só a arrumação; os botões continuam os mesmos

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(6, 4, 6, 6);
	root->setSpacing(4);
	auto *camRow = new QHBoxLayout();
	camRow->setSpacing(3);
	camRow->addWidget(camBox_, 1);
	camRow->addWidget(aiBtn_, 0, Qt::AlignTop);
	camRow->addWidget(joyBtn_, 0, Qt::AlignTop);
	camRow->addWidget(gear_, 0, Qt::AlignTop);
	root->addLayout(camRow);

	if (horizontal) {
		auto *body = new QHBoxLayout();
		body->setSpacing(6);
		body->addWidget(arrowsBox_, 3);
		body->addWidget(zoomBox_, 1);
		body->addSpacing(12);
		auto *col = new QVBoxLayout();
		col->setSpacing(2);
		col->addWidget(speedBox_);
		col->addStretch(1);
		col->addSpacing(8);
		col->addWidget(imageBox_);
		body->addLayout(col, 4);
		root->addLayout(body, 1);
	} else {
		root->addSpacing(4);
		auto *mid = new QHBoxLayout();
		mid->setSpacing(6);
		mid->addWidget(arrowsBox_, 3);
		mid->addWidget(zoomBox_, 1);
		root->addLayout(mid);
		root->addSpacing(6);
		root->addWidget(speedBox_);
		root->addSpacing(14);
		root->addWidget(imageBox_);
		root->addStretch(1);
	}
	placeCameras();
}

void PtzDock::releaseAll()
{
	auto &e = PluginState::get().engine();
	e.setUiArrow(0, 0);
	e.setUiZoom(0);
	e.setUiFocus(0);
}

// Guarda se o clique que vai começar veio de um mouse de verdade (não de toque ou de caneta):
// só nesse caso o estado do botão do mouse serve para conferir se ele continua apertado.
bool PtzDock::eventFilter(QObject *o, QEvent *e)
{
	if (e->type() == QEvent::MouseButtonPress) {
		auto *me = static_cast<QMouseEvent *>(e);
		const QInputDevice *dev = me->device();
		nextPressByMouse_ = e->spontaneous() && me->button() == Qt::LeftButton &&
				    (!dev || dev->type() == QInputDevice::DeviceType::Mouse);
	}
	return QWidget::eventFilter(o, e);
}

void PtzDock::sendHold(const Hold &h)
{
	auto &e = PluginState::get().engine();
	switch (h.kind) {
	case HoldKind::Seta:
		e.setUiArrow(h.a, h.b);
		break;
	case HoldKind::Zoom:
		e.setUiZoom(h.a);
		break;
	case HoldKind::Foco:
		e.setUiFocus(h.a);
		break;
	}
}

void PtzDock::startHold(QToolButton *b, HoldKind kind, int a, int bb)
{
	holds_.erase(std::remove_if(holds_.begin(), holds_.end(), [b](const Hold &h) { return h.button == b; }),
		     holds_.end());
	Hold h;
	h.button = b;
	h.kind = kind;
	h.a = a;
	h.b = bb;
	h.byMouse = nextPressByMouse_;
	nextPressByMouse_ = false;
	holds_.push_back(h);
	sendHold(h);
	if (!holdTimer_.isActive())
		holdTimer_.start();
}

void PtzDock::endHold(QToolButton *b)
{
	HoldKind kind = HoldKind::Seta;
	bool found = false;
	for (auto it = holds_.begin(); it != holds_.end(); ++it)
		if (it->button == b) {
			kind = it->kind;
			found = true;
			holds_.erase(it);
			break;
		}
	auto &e = PluginState::get().engine();
	bool sameKindLeft = false;
	for (auto &h : holds_)
		if (h.kind == kind)
			sameKindLeft = true;
	if (!found || !sameKindLeft) {
		if (kind == HoldKind::Seta || !found)
			e.setUiArrow(0, 0);
		if (kind == HoldKind::Zoom || !found)
			e.setUiZoom(0);
		if (kind == HoldKind::Foco || !found)
			e.setUiFocus(0);
	}
	if (holds_.empty())
		holdTimer_.stop();
}

// A cada 100 ms com um botão apertado: confere que ele continua mesmo apertado e confirma ao motor.
void PtzDock::checkHolds()
{
	if (holds_.empty()) {
		holdTimer_.stop();
		return;
	}
	QString why;
	if (QGuiApplication::applicationState() != Qt::ApplicationActive)
		why = "A janela do OBS perdeu o foco: botão solto por segurança.";
	else if (QApplication::activeModalWidget() || QApplication::activePopupWidget())
		why = "Uma janela abriu por cima do painel: botão solto por segurança.";
	else if (!isVisible())
		why = QStringLiteral(" ");
	for (auto &h : holds_) {
		if (!why.isEmpty())
			break;
		if (!h.button->isDown())
			why = "Botão solto por segurança.";
		else if (h.byMouse && !(QGuiApplication::mouseButtons() & Qt::LeftButton))
			why = "O botão do mouse já estava solto: movimento parado por segurança.";
	}
	if (!why.isEmpty()) {
		dropHolds(why.trimmed());
		return;
	}
	for (auto &h : holds_)
		sendHold(h); // confirmação: sem ela por 0,6 s, o motor solta sozinho
}

void PtzDock::dropHolds(const QString &why)
{
	auto holds = holds_;
	holds_.clear();
	holdTimer_.stop();
	for (auto &h : holds)
		if (h.button)
			h.button->setDown(false); // o "soltar" que nunca chegou não vai mais fazer diferença
	releaseAll();
	if (!why.isEmpty()) {
		msg_->setText(why);
		msgClear_.start();
	}
}

// ---------------------------------------------------------------- Home (segurar)

void PtzDock::homePressed()
{
	homeFired_ = false;
	homeClock_.start();
	homeTimer_.start();
	homeTick();
}

void PtzDock::homeReleased()
{
	homeTimer_.stop();
	if (!homeFired_) {
		msg_->setText("Segure o botão Home por meio segundo para ir à posição inicial.");
		msgClear_.start();
	}
}

void PtzDock::homeTick()
{
	if (!arrows_[4]->isDown() || QGuiApplication::applicationState() != Qt::ApplicationActive) {
		homeTimer_.stop();
		return;
	}
	int need = std::max(400, PluginState::get().settings().holdMs);
	qint64 ms = homeClock_.elapsed();
	if (ms >= need) {
		homeTimer_.stop();
		homeFired_ = true;
		goHome();
		return;
	}
	msg_->setText(QString("Segure: Home %1%").arg((int)(ms * 100 / need)));
	msgClear_.start();
}

void PtzDock::goHome()
{
	auto &e = PluginState::get().engine();
	Engine::Ask ask = Engine::Ask::Normal;
	if (e.needsLiveConfirm()) {
		arrows_[4]->setDown(false);
		if (!askLiveConfirm(this, "Ir para a posição inicial (Home)"))
			return;
		ask = Engine::Ask::Confirmado;
	}
	e.uiHome(ask);
}

void PtzDock::applySpeed()
{
	Settings s = PluginState::get().settings();
	bool follow = presetFollow_->isChecked();
	int preset = follow ? s.motion.presetSpeedPercent : presetSpeed_->value();
	if (s.motion.panTiltSpeedPercent == ptSpeed_->value() && s.motion.zoomSpeedPercent == zoomSpeed_->value() &&
	    s.motion.presetSpeedPercent == preset && s.motion.presetSpeedFollowsPanTilt == follow) {
		syncPresetSpeedUi(s);
		return;
	}
	s.motion.panTiltSpeedPercent = ptSpeed_->value();
	s.motion.zoomSpeedPercent = zoomSpeed_->value();
	s.motion.presetSpeedPercent = preset;
	s.motion.presetSpeedFollowsPanTilt = follow;
	PluginState::get().apply(s);
	syncPresetSpeedUi(s);
}

// Barra Preset: com a caixa marcada fica cinza e mostra o valor da barra P/T (é ele que vale).
void PtzDock::syncPresetSpeedUi(const Settings &s)
{
	bool wasUpdating = updating_;
	updating_ = true;
	bool follow = s.motion.presetSpeedFollowsPanTilt;
	if (presetFollow_->isChecked() != follow)
		presetFollow_->setChecked(follow);
	int v = follow ? ptSpeed_->value() : s.motion.presetSpeedPercent;
	if (!presetSpeed_->isSliderDown() && presetSpeed_->value() != v)
		presetSpeed_->setValue(v);
	presetSpeed_->setEnabled(!follow);
	presetLbl_->setText(QString("%1%").arg(presetSpeed_->value()));
	presetLbl_->setStyleSheet(follow ? "QLabel{color:palette(mid);}" : QString());
	updating_ = wasUpdating;
}

void PtzDock::onAiClicked()
{
	auto &e = PluginState::get().engine();
	auto st = e.status();
	if (!st.featuresTested && !st.trackingAvailable) {
		aiBtn_->setChecked(false);
		msg_->setText("Primeiro teste os recursos da câmera: Configurações › Câmeras › Testar recursos da câmera.");
		msgClear_.start();
		openSettingsDialog(this);
		return;
	}
	// estado desconhecido (ao abrir o OBS, câmeras sem leitura de estado): o 1º clique manda DESLIGAR
	bool unknown = st.trackingUnknown;
	bool on = !unknown && !e.trackingOn("");
	aiBtn_->setChecked(!on); // o estado real vem do motor (refresh)
	Engine::Ask ask = Engine::Ask::Normal;
	if (on && e.needsLiveConfirm()) {
		if (!askLiveConfirm(this, "Ligar o rastreamento por IA (a câmera passa a se mover sozinha)"))
			return;
		ask = Engine::Ask::Confirmado;
	}
	if (unknown)
		e.toggleTracking(ask);
	else
		e.setTracking("", on, ask);
	aiBtn_->setChecked(e.trackingOn(""));
}

void PtzDock::rebuildCameras()
{
	for (auto &c : cams_)
		c.button->deleteLater();
	cams_.clear();
	const Settings &s = PluginState::get().settings();
	for (auto &cam : s.cameras) {
		CamButton cb;
		cb.id = cam.id;
		cb.button = new QPushButton(camBox_);
		cb.button->setMinimumHeight(30);
		cb.button->setMinimumWidth(10);
		cb.button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		cb.button->setFocusPolicy(Qt::NoFocus);
		cb.button->setToolTip(QString("%1 – clique para controlar esta câmera").arg(qs(cam.name)));
		auto *bl = new QHBoxLayout(cb.button);
		bl->setContentsMargins(6, 1, 4, 1);
		bl->setSpacing(4);
		cb.dot = new QLabel(cb.button);
		cb.dot->setFixedSize(9, 9);
		cb.name = new QLabel(qs(cam.name), cb.button);
		cb.name->setStyleSheet("QLabel{background:transparent;}");
		cb.badge = new QLabel("AR", cb.button);
		cb.badge->setToolTip("No ar (fonte desta câmera no Programa)");
		cb.badge->setStyleSheet("QLabel{background:#d32f2f;color:white;font-weight:bold;border-radius:3px;"
					"padding:0 3px;font-size:7pt;}");
		cb.badge->hide();
		cb.aiBadge = new QLabel("IA", cb.button);
		cb.aiBadge->setToolTip("Esta câmera está com o rastreamento por IA ligado");
		cb.aiBadge->setStyleSheet("QLabel{background:#7e57c2;color:white;font-weight:bold;border-radius:3px;"
					  "padding:0 3px;font-size:7pt;}");
		cb.aiBadge->hide();
		bl->addWidget(cb.dot);
		bl->addWidget(cb.name, 1);
		bl->addWidget(cb.aiBadge);
		bl->addWidget(cb.badge);
		std::string id = cam.id;
		connect(cb.button, &QPushButton::clicked, this, [this, id] {
			Settings s = PluginState::get().settings();
			if (id == s.activeCameraId || !s.findCamera(id))
				return;
			releaseAll();
			s.activeCameraId = id;
			QTimer::singleShot(0, this, [s] { PluginState::get().apply(s); });
		});
		cams_.push_back(cb);
	}
	placeCameras();
}

void PtzDock::placeCameras()
{
	while (camGrid_->count() > 0)
		delete camGrid_->takeAt(0); // tira da grade sem apagar os botões
	int n = (int)cams_.size();
	int cols = horizontal_ ? std::max(1, n) : 2;
	for (int i = 0; i < n; i++)
		camGrid_->addWidget(cams_[i].button, i / cols, i % cols);
}

// Chamado quando as configurações mudam. Só refaz o que mudou de verdade.
void PtzDock::rebuild()
{
	const Settings &s = PluginState::get().settings();
	QString camSig;
	for (auto &c : s.cameras)
		camSig += qs(c.id) + '\x1f' + qs(c.name) + '\x1e';
	if (camSig != camSig_) {
		camSig_ = camSig;
		rebuildCameras();
	}
	updating_ = true;
	if (!ptSpeed_->isSliderDown() && ptSpeed_->value() != s.motion.panTiltSpeedPercent)
		ptSpeed_->setValue(s.motion.panTiltSpeedPercent);
	if (!zoomSpeed_->isSliderDown() && zoomSpeed_->value() != s.motion.zoomSpeedPercent)
		zoomSpeed_->setValue(s.motion.zoomSpeedPercent);
	ptLbl_->setText(QString("%1%").arg(ptSpeed_->value()));
	zoomLbl_->setText(QString("%1%").arg(zoomSpeed_->value()));
	syncPresetSpeedUi(s);
	updating_ = false;
	if (isVisible())
		refresh();
}

// Um clique alterna. A preferência é gravada na hora; o motor solta (ou volta a abrir) o GameSir no próximo ciclo.
void PtzDock::onJoyClicked()
{
	auto &ps = PluginState::get();
	Settings s = ps.settings();
	s.joystickEnabled = !s.joystickEnabled;
	ps.apply(s);
	ps.saveNow();
	updateJoyButton(s.joystickEnabled, false);
}

void PtzDock::updateJoyButton(bool enabled, bool connected)
{
	int state = !enabled ? 0 : connected ? 1 : 2;
	if (state == joyShown_)
		return;
	joyShown_ = state;
	QColor blue(0x4a, 0xa3, 0xff), gray = palette().color(QPalette::Disabled, QPalette::ButtonText);
	joyBtn_->setIcon(gamepadIcon(enabled ? blue : gray, !enabled));
	joyBtn_->setAccessibleName(enabled ? "Joystick ativo" : "Joystick desativado");
	joyBtn_->setToolTip(
		state == 0 ? "Joystick desativado: o plug-in não usa o GameSir (livre para o PTZ Studio Windows). "
			     "Clique para ativar."
		: state == 1 ? "Joystick ativo: o plug-in está usando o GameSir. Clique para desativar e deixar o "
			       "controle para outro programa."
			     : "Joystick ativo, mas o GameSir não foi encontrado (confira se está ligado). Clique para "
			       "desativar.");
	joyBtn_->setStyleSheet(enabled ? "QToolButton{border:1px solid #2f6fde;border-radius:3px;}"
				       : "QToolButton{border:1px dashed palette(mid);border-radius:3px;}");
}

void PtzDock::refresh()
{
	if (window() && window()->isMinimized())
		return; // OBS minimizado: ninguém está vendo
	QElapsedTimer cost;
	cost.start();
	auto &e = PluginState::get().engine();
	const Settings &s = PluginState::get().settings(); // traz mudanças feitas pelo controle (velocidade, câmera)
	EngineStatus st = e.status();

	// botões de câmera: só mexe no que mudou
	auto links = e.cameraLinks();
	for (auto &cb : cams_) {
		LinkState link = LinkState::Desconectado;
		bool live = false, tracking = false, scheduled = false;
		for (auto &l : links)
			if (l.id == cb.id) {
				link = l.link;
				live = l.live;
				tracking = l.tracking;
				scheduled = l.trackingScheduled;
			}
		bool active = cb.id == st.cameraId;
		bool ai = (tracking || scheduled) && !active; // a ativa já mostra no botão IA
		QString aiText = tracking ? "IA" : "IA…";
		if (ai != cb.aiOn || (ai && cb.aiBadge->text() != aiText)) {
			cb.aiOn = ai;
			cb.aiBadge->setText(aiText);
			cb.aiBadge->setToolTip(tracking ? "Esta câmera está com o rastreamento por IA ligado"
							: "IA agendada por uma cena: liga quando a câmera chegar ao preset");
			cb.aiBadge->setVisible(ai);
		}
		bool showLive = live && s.liveWarning;
		QString style = active ? "QPushButton{background:#2f6fde;border:1px solid #6d9cff;border-radius:4px;}"
			      : showLive ? "QPushButton{border:2px solid #d32f2f;border-radius:4px;}"
					 : QString();
		if (style != cb.style) {
			cb.style = style;
			cb.button->setStyleSheet(style);
		}
		QString dot = linkColor(link);
		if (dot != cb.dotColor) {
			cb.dotColor = dot;
			cb.dot->setStyleSheet(QString("QLabel{background:%1;border-radius:4px;}").arg(dot));
			cb.dot->setToolTip(QString::fromUtf8(linkStateName(link)));
		}
		if (showLive != cb.badgeOn) {
			cb.badgeOn = showLive;
			cb.badge->setVisible(showLive);
		}
		bool off = link == LinkState::Desconectado;
		if (active != cb.bold || cb.name->property("off").toBool() != off) {
			cb.bold = active;
			cb.name->setProperty("off", off);
			cb.name->setStyleSheet(QString("QLabel{background:transparent;font-weight:%1;color:%2;}")
						       .arg(active ? "bold" : "normal")
						       .arg(active ? "white" : off ? "#9a9aa4" : "palette(button-text)"));
		}
	}

	QString line = QString::fromUtf8(linkStateName(st.link));
	if (st.link == LinkState::Conectado && st.rttMs >= 0)
		line += QString(" (%1 ms)").arg((int)std::lround(st.rttMs));
	line += " · ";
	line += st.joystickConnected ? qs(st.joystickName).left(24)
				     : (s.joystickEnabled ? "Controle não encontrado" : "Joystick desativado");
	if (!st.traveling.empty())
		line += QString("\nIndo para %1...").arg(qs(st.traveling));
	else if (st.waitingNeutral && st.link == LinkState::Conectado)
		line += "\nSolte o analógico para mover de novo";
	if (st.holdingAction != Action::Nenhuma)
		line += QString("\nSegure: %1 %2%")
				.arg(QString::fromUtf8(actionName(st.holdingAction)))
				.arg((int)(st.holdProgress * 100));
	if ((st.live || st.liveUnknown) && s.liveLimitSpeed)
		line += QString("\n%1: velocidade limitada a %2%")
				.arg(st.live ? "No ar" : "Sem saber se está no ar")
				.arg(s.liveSpeedPercent);
	if (st.tracking)
		line += st.trackingPending ? "\nRastreamento por IA: esperando a câmera confirmar" : "\nRastreamento por IA ligado";
	else if (st.trackingScheduled)
		line += "\nIA agendada: liga quando a câmera chegar ao preset";
	else if (st.trackingUnknown)
		line += "\nEstado da IA desconhecido (IA? desliga)";
	if ((st.live || st.liveUnknown) && s.liveGuard != LiveGuard::Permitir)
		line += QString("\n%1: presets, Home e IA %2")
				.arg(st.live ? "No ar" : "Sem saber se está no ar")
				.arg(s.liveGuard == LiveGuard::Confirmar ? "pedem confirmação" : "bloqueados");
	if (line != status_->text())
		status_->setText(line);
	QString w = PluginState::get().sourceWarning();
	if (w != warn_->text()) {
		warn_->setText(w);
		warn_->setVisible(!w.isEmpty());
	}
	updateJoyButton(s.joystickEnabled, st.joystickConnected);
	// botão IA e barra Preset: aparecem conforme o que a câmera ativa aceita (teste de recursos)
	bool showAi = st.trackingAvailable || !st.featuresTested;
	if (aiBtn_->isVisible() != showAi)
		aiBtn_->setVisible(showAi);
	if (aiBtn_->isChecked() != st.tracking)
		aiBtn_->setChecked(st.tracking);
	// IA = ligado/desligado; IA… = agendada pela cena; IA? = estado desconhecido; borda tracejada = esperando confirmar
	QString aiText = st.trackingUnknown ? "IA?" : (!st.tracking && st.trackingScheduled) ? "IA…" : "IA";
	if (aiBtn_->text() != aiText)
		aiBtn_->setText(aiText);
	QString aiTip = !st.trackingAvailable ? "Rastreamento por IA: teste antes os recursos da câmera (Configurações › Câmeras)"
			: st.trackingUnknown  ? "Estado do rastreamento desconhecido: clique para DESLIGAR (depois, clique de novo para ligar)"
			: st.tracking	      ? (st.trackingPending ? "Rastreamento por IA ligado, esperando a câmera confirmar: clique para desligar"
								    : "Rastreamento por IA ligado: clique para desligar")
			: st.trackingScheduled ? "IA agendada por uma cena: liga quando a câmera chegar ao preset. Clique para ligar já"
					       : "Rastreamento por IA: clique para ligar";
	if (aiBtn_->toolTip() != aiTip) {
		aiBtn_->setToolTip(aiTip);
		bool dashed = st.trackingPending || st.trackingScheduled || st.trackingUnknown;
		aiBtn_->setStyleSheet(
			st.trackingAvailable
				? QString("QToolButton{font-weight:bold;font-size:8pt;%1}QToolButton:checked{background:#7e57c2;"
					  "color:white;border:1px %2 #b39ddb;border-radius:3px;}")
					  .arg(dashed ? "border:1px dashed #9575cd;border-radius:3px;" : "")
					  .arg(dashed ? "dashed" : "solid")
				: "QToolButton{font-weight:bold;font-size:8pt;color:palette(mid);border:1px dashed "
				  "palette(mid);border-radius:3px;}");
	}
	bool showPreset = st.presetSpeedAvailable;
	if (presetSpeed_->isVisibleTo(this) != showPreset)
		for (QWidget *wd : std::initializer_list<QWidget *>{presetName_, presetSpeed_, presetLbl_, presetFollow_})
			wd->setVisible(showPreset);
	if (showPreset && presetFollow_->isChecked() && presetSpeed_->value() != ptSpeed_->value())
		syncPresetSpeedUi(s);

	// foco automático: o estado vem do motor (o controle e os atalhos também mudam)
	bool af = e.autoFocusOn();
	if (afBtn_->isChecked() != af) {
		QSignalBlocker b(afBtn_);
		afBtn_->setChecked(af);
	}

	QString z = "Z —";
	if (st.zoomFraction >= 0) {
		z = QString("Z %1%").arg((int)std::lround(st.zoomFraction * 100));
		if (s.motion.reducePanTiltWithZoom && st.panTiltZoomFactor < 0.995)
			z += QString("\nP/T ×%1").arg(st.panTiltZoomFactor, 0, 'f', 2);
	}
	if (z != zoomInfo_->text())
		zoomInfo_->setText(z);

	auto msgs = e.takeMessages();
	if (!msgs.empty()) {
		msg_->setText(qs(msgs.back()));
		msgClear_.start();
	}
	perf::addUiSeconds(cost.nsecsElapsed() / 1e9);
}

// ================================================================ painel de presets

PtzPresetsDock::PtzPresetsDock(QWidget *parent) : QWidget(parent)
{
	setObjectName("PtzStudioPresets");
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(6, 4, 6, 6);
	v->setSpacing(3);
	title_ = smallLabel("", this);
	v->addWidget(title_);
	list_ = new QListWidget(this);
	list_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored); // acompanha a altura dos outros docks
	list_->setMinimumHeight(60);
	list_->setSelectionMode(QAbstractItemView::SingleSelection);
	list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	list_->setContextMenuPolicy(Qt::CustomContextMenu);
	list_->setStyleSheet("QListWidget::item{padding:3px 4px;}");
	list_->setToolTip("Duplo clique: acionar o preset. Um clique: selecionar (para gravar, renomear ou tirar da "
			  "lista). Botão direito: opções.");
	v->addWidget(list_, 1);
	auto *bar = new QHBoxLayout();
	bar->setSpacing(3);
	auto *add = mkButton("+ Novo", "Cria um preset no próximo número livre, com a posição atual da câmera", this, 24);
	auto *save = mkButton("Gravar", "Grava a posição atual da câmera no preset selecionado", this, 24);
	auto *ren = mkButton("Renomear", "Renomeia o preset selecionado", this, 24);
	auto *del = mkButton("−", "Tira o preset selecionado da lista", this, 24);
	del->setMaximumWidth(28);
	bar->addWidget(add);
	bar->addWidget(save);
	bar->addWidget(ren);
	bar->addWidget(del);
	v->addLayout(bar);

	auto updateButtons = [this, save, ren, del] {
		bool sel = selectedSlot() >= 0;
		save->setEnabled(sel);
		ren->setEnabled(sel);
		del->setEnabled(sel);
	};
	connect(list_, &QListWidget::itemSelectionChanged, this, updateButtons);
	connect(list_, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *it) { recall(it->data(Qt::UserRole).toInt()); });
	connect(list_, &QListWidget::customContextMenuRequested, this, &PtzPresetsDock::menu);
	connect(add, &QToolButton::clicked, this, &PtzPresetsDock::addNew);
	connect(save, &QToolButton::clicked, this, &PtzPresetsDock::saveSelected);
	connect(ren, &QToolButton::clicked, this, &PtzPresetsDock::renameSelected);
	connect(del, &QToolButton::clicked, this, &PtzPresetsDock::removeSelected);
	connect(&PluginState::get(), &PluginState::settingsChanged, this, &PtzPresetsDock::rebuild);
	rebuild();
	updateButtons();
}

int PtzPresetsDock::selectedSlot() const
{
	auto items = list_->selectedItems();
	return items.isEmpty() ? -1 : items.front()->data(Qt::UserRole).toInt();
}

void PtzPresetsDock::rebuild()
{
	const Settings &s = PluginState::get().settings();
	const Camera *cam = s.activeCamera();
	std::string camId = cam ? cam->id : std::string();
	if (camId != lastCamera_) {
		lastCamera_ = camId;
		lastRecalled_ = -1;
	}
	auto presets = cam ? s.presetsOf(camId) : std::vector<PresetName>();
	QString sig = qs(camId) + QString("|%1|").arg(lastRecalled_);
	for (auto &p : presets)
		sig += QString::number(p.slot) + ':' + qs(p.name) + '\x1f';
	QString title = cam ? QString("Presets · %1").arg(qs(cam->name)) : QString("Presets");
	if (title != title_->text())
		title_->setText(title);
	if (sig == sig_)
		return;
	sig_ = sig;
	int keep = selectedSlot();
	{
	QSignalBlocker b(list_);
	list_->clear();
	for (auto &p : presets) {
		QString name = p.name.empty() ? QString("Preset %1").arg(p.slot) : qs(p.name);
		auto *it = new QListWidgetItem(QString("%1   %2").arg(p.slot, 2).arg(name), list_);
		it->setData(Qt::UserRole, p.slot);
		if (p.slot == lastRecalled_) {
			QFont f = it->font();
			f.setBold(true);
			it->setFont(f);
			it->setToolTip("Último preset acionado");
		}
		if (p.slot == keep)
			it->setSelected(true);
	}
	}
	emit list_->itemSelectionChanged(); // atualiza os botões Gravar/Renomear/−
}

void PtzPresetsDock::recall(int slot)
{
	auto &e = PluginState::get().engine();
	Engine::Ask ask = Engine::Ask::Normal;
	if (e.needsLiveConfirm()) {
		if (!askLiveConfirm(this, QString("Ir para o preset %1").arg(slot)))
			return;
		ask = Engine::Ask::Confirmado;
	}
	if (!e.uiRecallPreset(slot, ask))
		return;
	lastRecalled_ = slot;
	sig_.clear();
	rebuild();
}

void PtzPresetsDock::addNew()
{
	Settings s = PluginState::get().settings();
	const Camera *cam = s.activeCamera();
	if (!cam)
		return;
	int slot = s.nextFreeSlot(cam->id);
	if (slot < 0) {
		QMessageBox::information(this, "Presets", "Todos os números de preset desta câmera já estão na lista.");
		return;
	}
	bool ok = false;
	QString name = QInputDialog::getText(this, "Novo preset",
					     QString("A posição atual da câmera será gravada no preset %1.\nNome:").arg(slot),
					     QLineEdit::Normal, QString(), &ok);
	if (!ok)
		return;
	std::string camId = cam->id;
	s.presetNames.push_back(PresetName{camId, slot, ss(name.trimmed())});
	PluginState::get().apply(s);
	PluginState::get().engine().uiSavePreset(slot);
	for (int i = 0; i < list_->count(); i++)
		if (list_->item(i)->data(Qt::UserRole).toInt() == slot) {
			list_->setCurrentRow(i);
			list_->scrollToItem(list_->item(i));
		}
}

void PtzPresetsDock::saveSelected()
{
	int slot = selectedSlot();
	if (slot < 0)
		return;
	auto r = QMessageBox::question(this, "Gravar preset",
				       QString("Gravar a posição atual da câmera no preset %1?").arg(slot));
	if (r == QMessageBox::Yes)
		PluginState::get().engine().uiSavePreset(slot);
}

void PtzPresetsDock::renameSelected()
{
	int slot = selectedSlot();
	Settings s = PluginState::get().settings();
	const Camera *cam = s.activeCamera();
	if (slot < 0 || !cam)
		return;
	bool ok = false;
	QString cur = qs(s.presetName(cam->id, slot));
	QString name = QInputDialog::getText(this, "Renomear preset", QString("Nome do preset %1:").arg(slot),
					     QLineEdit::Normal, cur, &ok);
	if (!ok)
		return;
	for (auto &p : s.presetNames)
		if (p.cameraId == cam->id && p.slot == slot)
			p.name = ss(name.trimmed());
	PluginState::get().apply(s);
}

void PtzPresetsDock::removeSelected()
{
	int slot = selectedSlot();
	Settings s = PluginState::get().settings();
	const Camera *cam = s.activeCamera();
	if (slot < 0 || !cam)
		return;
	auto r = QMessageBox::question(this, "Tirar da lista",
				       QString("Tirar o preset %1 da lista?\n(A posição continua guardada na câmera.)").arg(slot));
	if (r != QMessageBox::Yes)
		return;
	std::string camId = cam->id;
	auto &v = s.presetNames;
	v.erase(std::remove_if(v.begin(), v.end(),
			       [&](const PresetName &p) { return p.cameraId == camId && p.slot == slot; }),
		v.end());
	PluginState::get().apply(s);
}

void PtzPresetsDock::menu(const QPoint &pos)
{
	auto *it = list_->itemAt(pos);
	QMenu m(this);
	QAction *aGo = nullptr, *aSave = nullptr, *aRen = nullptr, *aDel = nullptr;
	if (it) {
		list_->setCurrentItem(it);
		int slot = it->data(Qt::UserRole).toInt();
		aGo = m.addAction(QString("Acionar preset %1").arg(slot));
		aSave = m.addAction("Gravar a posição atual aqui...");
		aRen = m.addAction("Renomear...");
		aDel = m.addAction("Tirar da lista...");
		m.addSeparator();
	}
	auto *aNew = m.addAction("Novo preset...");
	auto *chosen = m.exec(list_->viewport()->mapToGlobal(pos));
	if (!chosen)
		return;
	if (chosen == aGo)
		recall(it->data(Qt::UserRole).toInt());
	else if (chosen == aSave)
		saveSelected();
	else if (chosen == aRen)
		renameSelected();
	else if (chosen == aDel)
		removeSelected();
	else if (chosen == aNew)
		addNew();
}

} // namespace ptz
