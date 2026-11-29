// PTZ Studio OBS - painel de controle (dock) e painel de presets
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <string>
#include <vector>

class QFrame;
class QGridLayout;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSlider;
class QCheckBox;
class QToolButton;

namespace ptz {

struct Settings;

// Painel principal. Muda sozinho de formato:
//   horizontal (dock largo e baixo, na faixa de baixo do OBS) ou vertical (dock alto e estreito, na lateral).
class PtzDock : public QWidget {
	Q_OBJECT
public:
	explicit PtzDock(QWidget *parent = nullptr);
	~PtzDock() override;

protected:
	void hideEvent(QHideEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void changeEvent(QEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	bool eventFilter(QObject *o, QEvent *e) override;

private slots:
	void refresh();
	void rebuild();

private:
	struct CamButton {
		std::string id;
		QPushButton *button = nullptr;
		QLabel *dot = nullptr;
		QLabel *name = nullptr;
		QLabel *badge = nullptr;
		QLabel *aiBadge = nullptr; // "IA": esta câmera está rastreando (mostrado nas câmeras que não são a ativa)
		bool aiOn = false;
		QString style; // último estilo aplicado (evita refazer)
		QString dotColor;
		bool badgeOn = false;
		bool bold = false;
	};

	void buildIcons();
	void rebuildCameras();
	void placeCameras();
	void applyLayout(bool horizontal);
	void decideLayout();
	void watchDock();
	void releaseAll();
	void applySpeed();
	// Botões de segurar (setas, zoom, foco): o painel confirma ao motor a cada 100 ms que continuam
	// apertados e solta tudo sozinho se a janela perder o foco, se abrir uma janela por cima ou se o
	// botão do mouse já tiver sido solto.
	enum class HoldKind { Seta, Zoom, Foco };
	struct Hold {
		QToolButton *button = nullptr;
		HoldKind kind = HoldKind::Seta;
		int a = 0, b = 0;
		bool byMouse = false;
	};
	void startHold(QToolButton *b, HoldKind kind, int a, int bb);
	void endHold(QToolButton *b);
	void sendHold(const Hold &h);
	void checkHolds();
	void dropHolds(const QString &why);
	void homePressed();
	void homeReleased();
	void homeTick();
	void goHome();

	bool horizontal_ = false;
	bool layoutDone_ = false;
	bool dockWatched_ = false;

	QWidget *camBox_ = nullptr;
	QGridLayout *camGrid_ = nullptr;
	std::vector<CamButton> cams_;
	QToolButton *gear_ = nullptr;

	QWidget *arrowsBox_ = nullptr;
	QToolButton *arrows_[9] = {};
	QWidget *zoomBox_ = nullptr;
	QToolButton *zoomIn_ = nullptr, *zoomOut_ = nullptr;
	QLabel *zoomInfo_ = nullptr;

	QWidget *speedBox_ = nullptr;
	QSlider *ptSpeed_ = nullptr, *zoomSpeed_ = nullptr, *presetSpeed_ = nullptr;
	QLabel *ptLbl_ = nullptr, *zoomLbl_ = nullptr, *presetLbl_ = nullptr, *presetName_ = nullptr;
	QCheckBox *presetFollow_ = nullptr;
	QToolButton *aiBtn_ = nullptr; // rastreamento por IA da câmera ativa
	// Joystick ativo/desativado: desativado, o plug-in solta o GameSir para outro programa (PTZ Studio Windows)
	QToolButton *joyBtn_ = nullptr;
	int joyShown_ = -1; // estado desenhado no botão: 0 desativado, 1 ativo, 2 ativo sem controle encontrado
	void updateJoyButton(bool enabled, bool connected);
	void onAiClicked();
	void onJoyClicked();
	void syncPresetSpeedUi(const Settings &s);
	QLabel *status_ = nullptr;
	QLabel *msg_ = nullptr;

	QFrame *imageBox_ = nullptr;
	QToolButton *focusNear_ = nullptr, *focusFar_ = nullptr, *afBtn_ = nullptr, *onePush_ = nullptr;
	QToolButton *brMinus_ = nullptr, *brPlus_ = nullptr, *exMinus_ = nullptr, *exPlus_ = nullptr;

	std::vector<Hold> holds_;
	QTimer holdTimer_;
	bool nextPressByMouse_ = false;
	QTimer homeTimer_;
	QElapsedTimer homeClock_;
	bool homeFired_ = false;
	QLabel *warn_ = nullptr;

	QTimer timer_;
	QTimer msgClear_;
	QTimer speedApply_;
	bool updating_ = false;
	QString camSig_;
};

// Painel de presets: lista de texto. Um clique seleciona; duplo clique aciona.
class PtzPresetsDock : public QWidget {
	Q_OBJECT
public:
	explicit PtzPresetsDock(QWidget *parent = nullptr);

private slots:
	void rebuild();

private:
	int selectedSlot() const;
	void recall(int slot);
	void addNew();
	void saveSelected();
	void renameSelected();
	void removeSelected();
	void menu(const QPoint &pos);

	QLabel *title_ = nullptr;
	QListWidget *list_ = nullptr;
	QString sig_;
	int lastRecalled_ = -1;
	std::string lastCamera_;
};

void openSettingsDialog(QWidget *parent);
// Câmera no ar com "pedir confirmação": pergunta antes de mover a imagem da transmissão.
bool askLiveConfirm(QWidget *parent, const QString &what);

} // namespace ptz
