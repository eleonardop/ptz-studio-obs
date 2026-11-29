// PTZ Studio OBS - janela de configurações
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
#pragma once

#include "../core/features.hpp"
#include "../core/settings.hpp"

#include <QDialog>
#include <QTimer>

#include <array>
#include <atomic>
#include <memory>
#include <set>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTabWidget;

namespace ptz {

class SettingsDialog : public QDialog {
	Q_OBJECT
public:
	explicit SettingsDialog(QWidget *parent = nullptr);
	~SettingsDialog() override; // fecha a janela = interrompe o teste de recursos (a câmera para onde está)

	void showTab(int index);

protected:
	void done(int r) override;

private:
	struct AxisUi {
		QCheckBox *invert;
		QDoubleSpinBox *sensitivity;
		QSpinBox *deadzone;
		QSpinBox *minSpeed;
		QSpinBox *maxSpeed;
		QComboBox *curve;
		QDoubleSpinBox *exponent;
		QDoubleSpinBox *accel;
		QDoubleSpinBox *decel;
		QSpinBox *smoothing;
		QCheckBox *softStop;
	};

	QWidget *buildCameras();
	QWidget *buildController();
	QWidget *buildMotion();
	QWidget *buildScenes();
	QWidget *axisBox(const QString &title, AxisUi &ui, int hardMax);

	void loadAll();
	void storeAll();
	void loadCamera(int idx);
	void storeCamera(int idx);
	void refreshCamList();
	void loadBindings();
	void storeBindings();
	void addBindingRow(const Binding &b);
	void loadAxis(const AxisSettings &a, AxisUi &ui);
	void storeAxis(AxisSettings &a, const AxisUi &ui);
	void loadScenes();
	void storeScenes();
	void addSceneRow(const ScenePreset &sp);
	void pollInput();
	void applyNow();

	void testCamera();
	void searchCameras();
	void testFeatures();
	void applyFeatureReport(const std::string &cameraId, const FeatureReport &r);

	Settings s_;
	QTabWidget *tabs_ = nullptr;

	// câmeras
	QListWidget *camList_ = nullptr;
	int camIdx_ = -1;
	QLineEdit *camName_ = nullptr, *camIp_ = nullptr;
	QSpinBox *camPort_ = nullptr, *camAddr_ = nullptr, *camMaxPan_ = nullptr, *camMaxTilt_ = nullptr,
		 *camMaxZoom_ = nullptr, *camPresetMax_ = nullptr, *camInterval_ = nullptr;
	QComboBox *camTransport_ = nullptr, *camSource_ = nullptr;
	QCheckBox *camHealth_ = nullptr;
	QLabel *probeResult_ = nullptr;
	QListWidget *found_ = nullptr;
	QPushButton *testBtn_ = nullptr, *searchBtn_ = nullptr;
	// recursos da câmera (rastreamento por IA e velocidade do preset)
	QComboBox *camTrack_ = nullptr, *camPresetSpeed_ = nullptr;
	QSpinBox *camHttpPort_ = nullptr, *featSlot_ = nullptr;
	QPushButton *featBtn_ = nullptr;
	QLabel *featResult_ = nullptr;
	std::shared_ptr<std::atomic<bool>> featCancel_;
	std::string featCamId_;

	// controle
	QCheckBox *joyEnabled_ = nullptr;
	bool joyLoaded_ = true; // valor ao abrir: sem mexer na caixa, vale o do botão do painel (pode ter mudado)
	QComboBox *joyDevice_ = nullptr;
	QLabel *joyStatus_ = nullptr;
	QLabel *joyPressed_ = nullptr;
	std::array<QProgressBar *, 8> axisBars_{};
	QComboBox *panAxis_ = nullptr, *tiltAxis_ = nullptr, *zoomAxis_ = nullptr;
	QCheckBox *fullPanTilt_ = nullptr, *limitDiag_ = nullptr;
	QSpinBox *holdMs_ = nullptr;
	QTableWidget *bindTable_ = nullptr;
	QLabel *detectLbl_ = nullptr;
	int detectRow_ = -1;
	bool detectModifier_ = false;
	std::set<int> detectBaseline_;
	double detectUntil_ = 0;
	QTimer inputTimer_;

	// movimento
	AxisUi pan_{}, tilt_{}, zoom_{};
	QDoubleSpinBox *angTol_ = nullptr;
	QComboBox *priority_ = nullptr;
	QCheckBox *lockAxis_ = nullptr;
	QSpinBox *ptPercent_ = nullptr, *zoomPercent_ = nullptr;
	int loadedPt_ = -1, loadedZoom_ = -1; // valores mostrados ao abrir (o controle pode mudar enquanto a janela está aberta)
	QCheckBox *reduceZoom_ = nullptr;
	QSpinBox *reduceMin_ = nullptr;

	// cenas e ao vivo
	QCheckBox *scenesEnabled_ = nullptr;
	QTableWidget *sceneTable_ = nullptr;
	QCheckBox *liveWarn_ = nullptr, *liveLimit_ = nullptr;
	QSpinBox *livePercent_ = nullptr;
	QComboBox *liveGuard_ = nullptr;
};

} // namespace ptz
