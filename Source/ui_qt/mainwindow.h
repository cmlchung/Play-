#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QLabel>
#include <QKeyEvent>
#include <QDir>

#include "AppConfig.h"
#include "PS2VM.h"
#include "ElidedLabel.h"
#include "ContinuationChecker.h"

#include "InputProviderQtKey.h"
#include "InputProviderQtMouse.h"
#ifdef HAS_SDL3
#include "InputProviderSDL.h"
#endif
#include "ScreenShotUtils.h"

namespace Ui
{
	class MainWindow;
}

class OutputWindow;
class ControllerConfigDialog;
#ifdef HAS_EMBEDDED_LOBBY
class LobbyWidget;
#endif

#ifdef DEBUGGER_INCLUDED
class QtDebugger;
class QtFramedebugger;

namespace Ui
{
	class DebugDockMenu;
	class DebugMenu;
}
#endif

class MainWindow : public QMainWindow
{
	Q_OBJECT

public:
	explicit MainWindow(QWidget* parent = nullptr);
	~MainWindow();

	void BootElf(fs::path);
	void BootCDROM();
	void LoadCDROM(fs::path filePath);
	void BootArcadeMachine(fs::path);
#ifdef HAS_EMBEDDED_LOBBY
	void ShowLobby();
#endif
	void loadState(int);

#ifdef DEBUGGER_INCLUDED
	void ShowMainWindow();
	void ShowDebugger();
	void ShowFrameDebugger();
	fs::path GetFrameDumpDirectoryPath();
	void DumpNextFrame();
	void ToggleGsDraw();
#endif

private:
	enum class BootType
	{
		CD,
		ELF,
		ARCADE,
	};

	struct LastOpenCommand
	{
		LastOpenCommand() = default;
		LastOpenCommand(BootType type, fs::path path)
		    : type(type)
		    , path(path)
		{
		}
		BootType type = BootType::CD;
		fs::path path;
	};

	void SetOutputWindowSize();
	void CreateStatusBar();
	void InitVirtualMachine();
	void SetupGsHandler();
	void SetupSoundHandler();
	void UpdateAudioFocusMute();
	void SetupSaveLoadStateSlots();
	QString GetSaveStateInfo(int);
	void EmitOnExecutableChange();
	bool IsExecutableLoaded() const;
	void UpdateUI();
	void UpdateCpuUsageLabel();
	void RegisterPreferences();
	void saveState(int);
	void buildResizeWindowMenu();
	void resizeWindow(unsigned int, unsigned int);
	void UpdateGSHandlerLabel();
	void SetupBootableView();
	void SetupDebugger();
	void SetupSpectateOverlay();
	void UpdateSpectateOverlay();
	void PositionSpectateOverlay();
#ifdef HAS_SDL3
	void HandleGamepadConnectionChange(bool hasGamepad, bool isStartup);
#endif

	Ui::MainWindow* ui = nullptr;

	OutputWindow* m_outputwindow = nullptr;
	QWidget* m_outputContainer = nullptr;
#ifdef HAS_EMBEDDED_LOBBY
	LobbyWidget* m_lobbyWidget = nullptr;
#endif
	QLabel* m_fpsLabel = nullptr;
	QLabel* m_scaleFactorLabel = nullptr;
	QLabel* m_cpuUsageLabel = nullptr;
	QLabel* m_gsLabel = nullptr;
#ifdef PROFILE
	QLabel* m_profileStatsLabel = nullptr;
#endif
	ElidedLabel* m_msgLabel = nullptr;
	QTimer* m_fpsTimer = nullptr;
	QWidget* m_spectateOverlay = nullptr;
	QFrame* m_spectatePill = nullptr;
	QLabel* m_spectateHeaderLabel = nullptr;
	QLabel* m_spectateMatchLabel = nullptr;
	QLabel* m_spectateStallLabel = nullptr;
	QWidget* m_spectateInputRow = nullptr;
	QLabel* m_spectateInputDirLabel = nullptr;
	QLabel* m_spectateInputBtnLabels[4] = {};
	QTimer* m_spectateOverlayTimer = nullptr;
	QString m_lastSpectateHeaderHtml;
	QString m_lastSpectateMatchHtml;
	QString m_lastSpectateStallHtml;
	bool m_lastSpectateStallActive = false;
	bool m_lastSpectateInputVisible = false;
	bool m_spectateFastPoll = false;
	uint32 m_lastSpectateInputMask = 0xFFFFFFFFu;
	CContinuationChecker* m_continuationChecker = nullptr;
	CPS2VM* m_virtualMachine = nullptr;
	bool m_deactivatePause = false;
	bool m_pauseFocusLost = true;
	bool m_muteFocusLost = true;
	bool m_audioOutputEnabled = false;
	std::string m_audioOutputDevice;
	std::shared_ptr<CInputProviderQtKey> m_qtKeyInputProvider;
	std::shared_ptr<CInputProviderQtMouse> m_qtMouseInputProvider;
#ifdef HAS_SDL3
	std::shared_ptr<CInputProviderSDL> m_sdlInputProvider;
	CInputProviderSDL::OnGamepadConnectionChangedConnection m_onGamepadConnectionChanged;
	ControllerConfigDialog* m_activeControllerDialog = nullptr;
#endif
	LastOpenCommand m_lastOpenCommand;
	fs::path m_lastPath;

	Framework::CSignal<void()>::Connection m_OnExecutableChangeConnection;
	CPS2VM::NewFrameEvent::Connection m_OnNewFrameConnection;
	CGSHandler::NewFrameEvent::Connection m_OnGsNewFrameConnection;
	CScreenShotUtils::Connection m_screenShotCompleteConnection;
	CVirtualMachine::RunningStateChangeEvent::Connection m_onRunningStateChangeConnection;

#ifdef DEBUGGER_INCLUDED
	std::unique_ptr<QtDebugger> m_debugger;
	std::unique_ptr<QtFramedebugger> m_frameDebugger;
	Ui::DebugDockMenu* debugDockMenuUi = nullptr;
	Ui::DebugMenu* debugMenuUi = nullptr;
#endif

protected:
	void closeEvent(QCloseEvent*) Q_DECL_OVERRIDE;
	void changeEvent(QEvent*) Q_DECL_OVERRIDE;
	void moveEvent(QMoveEvent*) Q_DECL_OVERRIDE;
	void resizeEvent(QResizeEvent*) Q_DECL_OVERRIDE;
	void hideEvent(QHideEvent*) Q_DECL_OVERRIDE;

signals:
	void onExecutableChange();

public slots:
	void outputWindow_resized();
	void updateStats();

private slots:
	void on_actionBoot_DiscImage_triggered();
	void on_actionBoot_DiscImage_S3_triggered();
	void on_actionBoot_cdrom0_triggered();
	void on_actionBoot_ELF_triggered();
	void on_actionExit_triggered();
	void keyPressEvent(QKeyEvent*) Q_DECL_OVERRIDE;
	void keyReleaseEvent(QKeyEvent*) Q_DECL_OVERRIDE;
	void on_actionSettings_triggered();
	void on_actionPause_Resume_triggered();
	void on_actionAbout_triggered();
	void focusOutEvent(QFocusEvent*) Q_DECL_OVERRIDE;
	void focusInEvent(QFocusEvent*) Q_DECL_OVERRIDE;
	void outputWindow_doubleClickEvent(QMouseEvent*);
	void outputWindow_mouseMoveEvent(QMouseEvent*);
	void outputWindow_mousePressEvent(QMouseEvent*);
	void outputWindow_mouseReleaseEvent(QMouseEvent*);
	void on_actionPause_when_focus_is_lost_triggered(bool checked);
	void on_actionReset_triggered();
	void on_actionMemory_Card_Manager_triggered();
	void on_actionVFS_Manager_triggered();
	void on_actionController_Manager_triggered();
	void on_actionToggleFullscreen_triggered();
	void on_actionCapture_Screen_triggered();
	void HandleOnExecutableChange();
#ifdef HAS_EMBEDDED_LOBBY
	void on_actionGSD_Lobby_triggered();
#endif
	void on_actionList_Bootables_triggered();
};

#endif // MAINWINDOW_H
