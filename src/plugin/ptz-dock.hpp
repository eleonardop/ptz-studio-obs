// PTZ Studio OBS - painel (dock) dentro do OBS
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <vector>

class QComboBox;
class QGridLayout;
class QLabel;
class QSlider;
class QToolButton;

namespace ptz {

class PtzDock : public QWidget {
	Q_OBJECT
public:
	explicit PtzDock(QWidget *parent = nullptr);
	~PtzDock() override;

protected:
	void hideEvent(QHideEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void changeEvent(QEvent *e) override;

private slots:
	void refresh();
	void rebuild();

private:
	void buildIcons();
	void rebuildPresets();
	void presetClicked(int slot);
	void presetMenu(int slot, const QPoint &globalPos);
	void releaseAll();
	void applySpeed();

	QComboBox *camCombo_ = nullptr;
	QLabel *linkDot_ = nullptr;
	QLabel *liveBadge_ = nullptr;
	QToolButton *arrows_[9] = {};
	QToolButton *zoomIn_ = nullptr, *zoomOut_ = nullptr;
	QSlider *ptSpeed_ = nullptr, *zoomSpeed_ = nullptr;
	QLabel *ptLbl_ = nullptr, *zoomLbl_ = nullptr;
	QToolButton *focusNear_ = nullptr, *focusFar_ = nullptr, *afBtn_ = nullptr, *onePush_ = nullptr;
	QToolButton *brMinus_ = nullptr, *brPlus_ = nullptr, *exMinus_ = nullptr, *exPlus_ = nullptr;
	QWidget *presetBox_ = nullptr;
	QGridLayout *presetGrid_ = nullptr;
	std::vector<QToolButton *> presets_;
	QToolButton *saveMode_ = nullptr;
	QLabel *status_ = nullptr;
	QLabel *msg_ = nullptr;
	QLabel *zoomInfo_ = nullptr;
	QTimer timer_;
	QTimer msgClear_;
	QTimer speedApply_;
	bool updating_ = false;
	// últimos valores mostrados (para não redesenhar o que não mudou)
	QString dotColor_;
	QString camSig_;
	QString presetSig_;
};

void openSettingsDialog(QWidget *parent);

} // namespace ptz
