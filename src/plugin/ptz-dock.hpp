// PTZ Studio OBS - painel de controle (dock) e painel de presets
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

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
class QToolButton;

namespace ptz {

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
	QSlider *ptSpeed_ = nullptr, *zoomSpeed_ = nullptr;
	QLabel *ptLbl_ = nullptr, *zoomLbl_ = nullptr;
	QLabel *status_ = nullptr;
	QLabel *msg_ = nullptr;

	QFrame *imageBox_ = nullptr;
	QToolButton *focusNear_ = nullptr, *focusFar_ = nullptr, *afBtn_ = nullptr, *onePush_ = nullptr;
	QToolButton *brMinus_ = nullptr, *brPlus_ = nullptr, *exMinus_ = nullptr, *exPlus_ = nullptr;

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

} // namespace ptz
