#include "mainwindow.h"
#include "QStringUtils.h"
#include "settingsdialog.h"
#include "memorycardmanagerdialog.h"
#ifdef HAS_AMAZON_S3
#include "S3FileBrowser.h"
#endif
#include "ui_shared/ArcadeUtils.h"
#include "ui_shared/BootablesProcesses.h"
#include "ui_shared/StatsManager.h"
#include "QtUtils.h"

#include "openglwindow.h"
#include "GSH_OpenGLQt.h"

#ifdef HAS_GSH_VULKAN
#include "vulkanwindow.h"
#include "GSH_VulkanQt.h"
#include "gs/GSH_Vulkan/GSH_VulkanDeviceInfo.h"
#endif

#include <ctime>

#include <QApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QTimer>
#include <QWindow>
#include <QMessageBox>
#include <QStorageInfo>
#include <QtGlobal>
#include <QCheckBox>
#include <QFrame>
#include <QHideEvent>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QShortcut>
#include <QVBoxLayout>

#include "StdStreamUtils.h"
#include "string_format.h"

#ifdef _WIN32
#include "sound/SH_WaveOut/SH_WaveOut.h"
#ifdef HAS_SDL3_AUDIO
#include "sound/SH_SDL3/SH_SDL3.h"
#endif
#else
#include "sound/SH_OpenAL/SH_OpenAL.h"
#endif
#ifdef DEBUGGER_INCLUDED
#include "DebugSupport/DebugSupportSettings.h"
#include "DebugSupport/QtDebugger.h"
#include "DebugSupport/FrameDebugger/QtFramedebugger.h"
#include "ui_debugdockmenu.h"
#include "ui_debugmenu.h"
#endif
#include "input/PH_GenericInput.h"
#include "ui_shared/BootableUtils.h"
#include "PathUtils.h"
#include <zstd_zlibwrapper.h>

#include "CoverUtils.h"
#include "PreferenceDefs.h"
#include "PS2VM_Preferences.h"
#include "ScreenShotUtils.h"

#include "ui_mainwindow.h"
#include "vfsmanagerdialog.h"
#include "ControllerConfig/controllerconfigdialog.h"
#ifdef HAS_EMBEDDED_LOBBY
#include "Lobby/LobbyWidget.h"
#endif
#include "QBootablesView.h"

#ifdef __APPLE__
#include "macos/InputProviderMacOsHid.h"
#endif
#ifdef HAS_LIBEVDEV
#include "unix/InputProviderEvDev.h"
#endif
#if defined(WIN32) && !defined(HAS_SDL3)
#include "win32/InputProviderDirectInput.h"
#include "win32/InputProviderXInput.h"
#endif

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
	ArcadeUtils::RegisterArcadeMachines();

	ui->setupUi(this);
	buildResizeWindowMenu();

	RegisterPreferences();

	m_continuationChecker = new CContinuationChecker(this);

#ifdef PROFILE
	{
		m_profileStatsLabel = new QLabel(this);
		QFont courierFont("Courier");
		m_profileStatsLabel->setFont(courierFont);
		m_profileStatsLabel->setAlignment(Qt::AlignTop);
		ui->gridLayout->addWidget(m_profileStatsLabel, 0, 1);
	}
#endif

	m_pauseFocusLost = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_UI_PAUSEWHENFOCUSLOST);
	m_muteFocusLost = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_AUDIO_MUTEWHENFOCUSLOST);
	auto lastPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_CDROM0_PATH);
	std::error_code lastPathExistsErrorCode;
	if(fs::exists(lastPath, lastPathExistsErrorCode))
	{
		m_lastPath = lastPath.parent_path();
	}
	else
	{
		m_lastPath = QStringToPath(QDir::homePath());
	}

	CreateStatusBar();
	UpdateUI();
	SetupBootableView();

	//Add actions to window to make sure they can be activated with shortcuts in fullscreen mode.
	addAction(ui->actionPause_Resume);
	addAction(ui->actionToggleFullscreen);

#ifdef WIN32
	ui->actionToggleFullscreen->setShortcut(QKeySequence(Qt::ALT + Qt::Key_Return));
#endif

#ifdef HAS_AMAZON_S3
	ui->actionBoot_DiscImage_S3->setVisible(S3FileBrowser::IsAvailable());
#endif

	InitVirtualMachine();
	SetupGsHandler();
	SetupDebugger();
	SetupSpectateOverlay();

#ifdef HAS_EMBEDDED_LOBBY
	m_lobbyWidget = new LobbyWidget(this);
	ui->stackedWidget->addWidget(m_lobbyWidget);
	connect(m_lobbyWidget, &LobbyWidget::launchArcadeRequested, this, [this](const QString& gameId) {
		BootArcadeMachine(gameId.toStdString() + ".arcadedef");
		if(m_outputContainer)
		{
			ui->stackedWidget->setCurrentWidget(m_outputContainer);
		}
	});
	connect(m_lobbyWidget, &LobbyWidget::backToGamesRequested, this, [this]() {
		ui->stackedWidget->setCurrentWidget(ui->bootableView);
	});
	connect(m_lobbyWidget, &LobbyWidget::openSettingsRequested, this, [this]() {
		on_actionSettings_triggered();
		m_lobbyWidget->refreshRomStatus();
	});
	connect(m_lobbyWidget, &LobbyWidget::openControllerConfigRequested, this, [this]() {
		on_actionController_Manager_triggered();
	});
#else
	ui->actionGSD_Lobby->setVisible(false);
#endif

	m_onRunningStateChangeConnection = m_virtualMachine->OnRunningStateChange.Connect([&] {
		if(m_virtualMachine->GetStatus() == CVirtualMachine::RUNNING && m_outputContainer)
			ui->stackedWidget->setCurrentWidget(m_outputContainer);
	});

	if(qApp)
	{
		connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState) {
			UpdateAudioFocusMute();
		});
	}
	UpdateAudioFocusMute();
}

MainWindow::~MainWindow()
{
	if(m_spectateOverlay)
	{
		m_spectateOverlay->hide();
	}
#ifdef DEBUGGER_INCLUDED
	m_debugger.reset();
	m_frameDebugger.reset();
#endif
#ifdef HAS_EMBEDDED_LOBBY
	if(m_lobbyWidget)
	{
		m_lobbyWidget->disconnectLobby();
	}
#endif
	CAppConfig::GetInstance().Save();
	if(m_virtualMachine != nullptr)
	{
		m_virtualMachine->Pause();
#ifdef HAS_SDL3
		m_onGamepadConnectionChanged.reset();
		m_sdlInputProvider.reset();
#endif
		m_qtKeyInputProvider.reset();
		m_qtMouseInputProvider.reset();
		m_virtualMachine->DestroyPadHandler();
		m_virtualMachine->DestroyGSHandler();
		m_virtualMachine->DestroySoundHandler();
		m_audioOutputEnabled = false;
		m_virtualMachine->Destroy();
		delete m_virtualMachine;
		m_virtualMachine = nullptr;
	}
	delete ui;
#ifdef DEBUGGER_INCLUDED
	delete debugDockMenuUi;
	delete debugMenuUi;
#endif
}

void MainWindow::InitVirtualMachine()
{
	assert(!m_virtualMachine);

	m_virtualMachine = new CPS2VM();
	m_virtualMachine->Initialize();

	SetupSoundHandler();

	{
		m_virtualMachine->CreatePadHandler(CPH_GenericInput::GetFactoryFunction());
		auto padHandler = static_cast<CPH_GenericInput*>(m_virtualMachine->GetPadHandler());
		auto profile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_PROFILE);

		auto& bindingManager = padHandler->GetBindingManager();
#ifdef HAS_SDL3
		bindingManager.RegisterProviderAlias('xinp', CInputProviderSDL::PROVIDER_ID);
#endif
		bindingManager.Load(profile);

		//Create QtKeyInputProvider
		m_qtKeyInputProvider = std::make_shared<CInputProviderQtKey>();
		m_qtMouseInputProvider = std::make_shared<CInputProviderQtMouse>();
		bindingManager.RegisterInputProvider(m_qtKeyInputProvider);
		bindingManager.RegisterInputProvider(m_qtMouseInputProvider);
#ifdef HAS_SDL3
		m_sdlInputProvider = std::make_shared<CInputProviderSDL>();
		bindingManager.RegisterInputProvider(m_sdlInputProvider);
		HandleGamepadConnectionChange(m_sdlInputProvider->HasConnectedGamepad(), true);
		m_onGamepadConnectionChanged = m_sdlInputProvider->OnGamepadConnectionChanged.Connect(
		    [this](bool hasGamepad) {
			    QMetaObject::invokeMethod(
			        this,
			        [this, hasGamepad]() {
				        HandleGamepadConnectionChange(hasGamepad, false);
			        },
			        Qt::QueuedConnection);
		    });
#else
#ifdef __APPLE__
		bindingManager.RegisterInputProvider(std::make_shared<CInputProviderMacOsHid>());
#endif
#ifdef HAS_LIBEVDEV
		bindingManager.RegisterInputProvider(std::make_shared<CInputProviderEvDev>());
#endif
#ifdef WIN32
		bindingManager.RegisterInputProvider(std::make_shared<CInputProviderDirectInput>());
		bindingManager.RegisterInputProvider(std::make_shared<CInputProviderXInput>());
#endif
		if(!bindingManager.HasBindings())
		{
			ControllerConfigDialog::AutoConfigureKeyboard(0, &bindingManager);
		}
#endif
	}

	//OnExecutableChange might be called from another thread, we need to wrap it around a Qt signal
	m_OnExecutableChangeConnection = m_virtualMachine->m_ee->m_os->OnExecutableChange.Connect(std::bind(&MainWindow::EmitOnExecutableChange, this));
	connect(this, SIGNAL(onExecutableChange()), this, SLOT(HandleOnExecutableChange()));
}

void MainWindow::SetOutputWindowSize()
{
	outputWindow_resized();
}

void MainWindow::SetupGsHandler()
{
	assert(m_virtualMachine);
	QWidget* newContainer = nullptr;
	switch(CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER))
	{
#ifdef HAS_GSH_VULKAN
	case SettingsDialog::GS_HANDLERS::VULKAN:
	{
		if(GSH_Vulkan::CDeviceInfo::GetInstance().HasAvailableDevices())
		{
			m_outputwindow = new VulkanWindow;
			newContainer = QWidget::createWindowContainer(m_outputwindow);
			m_outputwindow->create();
			m_virtualMachine->CreateGSHandler(CGSH_VulkanQt::GetFactoryFunction(m_outputwindow));
			break;
		}
		CAppConfig::GetInstance().SetPreferenceInteger(PREF_VIDEO_GS_HANDLER, SettingsDialog::GS_HANDLERS::OPENGL);
	}
	[[fallthrough]];
	case SettingsDialog::GS_HANDLERS::OPENGL:
#endif
	default:
	{
		m_outputwindow = new OpenGLWindow;
		newContainer = QWidget::createWindowContainer(m_outputwindow);
		m_outputwindow->create();
		m_virtualMachine->CreateGSHandler(CGSH_OpenGLQt::GetFactoryFunction(m_outputwindow));
	}
	}
	const bool wasShowingEmu = (m_outputContainer != nullptr && ui->stackedWidget->currentWidget() == m_outputContainer);
	if(m_outputContainer)
	{
		ui->stackedWidget->removeWidget(m_outputContainer);
		delete m_outputContainer;
		m_outputContainer = nullptr;
	}
	m_outputContainer = newContainer;
	ui->stackedWidget->insertWidget(1, m_outputContainer);
	if(wasShowingEmu)
	{
		ui->stackedWidget->setCurrentWidget(m_outputContainer);
	}

	connect(m_outputwindow, SIGNAL(heightChanged(int)), this, SLOT(outputWindow_resized()));
	connect(m_outputwindow, SIGNAL(widthChanged(int)), this, SLOT(outputWindow_resized()));

	connect(m_outputwindow, SIGNAL(keyUp(QKeyEvent*)), this, SLOT(keyReleaseEvent(QKeyEvent*)));
	connect(m_outputwindow, SIGNAL(keyDown(QKeyEvent*)), this, SLOT(keyPressEvent(QKeyEvent*)));

	connect(m_outputwindow, SIGNAL(focusOut(QFocusEvent*)), this, SLOT(focusOutEvent(QFocusEvent*)));
	connect(m_outputwindow, SIGNAL(focusIn(QFocusEvent*)), this, SLOT(focusInEvent(QFocusEvent*)));

	connect(m_outputwindow, SIGNAL(doubleClick(QMouseEvent*)), this, SLOT(outputWindow_doubleClickEvent(QMouseEvent*)));
	connect(m_outputwindow, SIGNAL(mouseMove(QMouseEvent*)), this, SLOT(outputWindow_mouseMoveEvent(QMouseEvent*)));
	connect(m_outputwindow, SIGNAL(mousePress(QMouseEvent*)), this, SLOT(outputWindow_mousePressEvent(QMouseEvent*)));
	connect(m_outputwindow, SIGNAL(mouseRelease(QMouseEvent*)), this, SLOT(outputWindow_mouseReleaseEvent(QMouseEvent*)));

	m_OnNewFrameConnection = m_virtualMachine->OnNewFrame.Connect(std::bind(&CStatsManager::OnNewFrame, &CStatsManager::GetInstance(), m_virtualMachine));
	m_OnGsNewFrameConnection = m_virtualMachine->m_ee->m_gs->OnNewFrame.Connect(std::bind(&CStatsManager::OnGsNewFrame, &CStatsManager::GetInstance(), std::placeholders::_1));
}

void MainWindow::SetupSoundHandler()
{
	assert(m_virtualMachine);
	bool audioEnabled = CAppConfig::GetInstance().GetPreferenceBoolean(PREFERENCE_AUDIO_ENABLEOUTPUT);
	std::string outputDevice = CAppConfig::GetInstance().GetPreferenceString(PREF_AUDIO_OUTPUT_DEVICE);
	int latencyPreset = CAppConfig::GetInstance().GetPreferenceInteger(PREF_AUDIO_LATENCY);
	if(audioEnabled)
	{
		const bool deviceChanged = (m_audioOutputDevice != outputDevice);
		if(!m_audioOutputEnabled || deviceChanged)
		{
			if(m_audioOutputEnabled)
			{
				m_virtualMachine->DestroySoundHandler();
				m_audioOutputEnabled = false;
			}
			try
			{
#ifdef _WIN32
#ifdef HAS_SDL3_AUDIO
				try
				{
					m_virtualMachine->CreateSoundHandler(CSH_SDL3::GetFactoryFunction(outputDevice, latencyPreset));
				}
				catch(const std::exception&)
				{
					m_virtualMachine->CreateSoundHandler(&CSH_WaveOut::HandlerFactory);
				}
#else
				m_virtualMachine->CreateSoundHandler(&CSH_WaveOut::HandlerFactory);
#endif
#else
				m_virtualMachine->CreateSoundHandler(&CSH_OpenAL::HandlerFactory);
#endif
				m_audioOutputEnabled = true;
				m_audioOutputDevice = outputDevice;
			}
			catch(const std::exception& ex)
			{
				m_msgLabel->setText(QString("Failed to create sound handler: %0").arg(QString::fromUtf8(ex.what())));
			}
		}
	}
	else
	{
		if(m_audioOutputEnabled)
		{
			m_virtualMachine->DestroySoundHandler();
			m_audioOutputEnabled = false;
		}
	}
	m_virtualMachine->ReloadAudioSettings();
	UpdateAudioFocusMute();
}

void MainWindow::UpdateAudioFocusMute()
{
	if(!m_virtualMachine) return;
	if(!m_muteFocusLost)
	{
		m_virtualMachine->SetAudioMuted(false);
		return;
	}
	const bool appFocused = (QGuiApplication::applicationState() == Qt::ApplicationActive) &&
	                        ((QApplication::activeWindow() != nullptr) ||
	                         isActiveWindow() ||
	                         (m_outputwindow && m_outputwindow->isActive()));
	m_virtualMachine->SetAudioMuted(!appFocused);
}

void MainWindow::outputWindow_resized()
{
	if(m_virtualMachine != nullptr && m_virtualMachine->m_ee != nullptr && m_virtualMachine->m_ee->m_gs != nullptr)
	{
		uint32 w = m_outputwindow->size().width(), h = m_outputwindow->size().height();

		qreal scale = 1.0;
#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
		scale = devicePixelRatioF();
#endif
		CGSHandler::PRESENTATION_PARAMS presentationParams;
		presentationParams.mode = static_cast<CGSHandler::PRESENTATION_MODE>(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_PRESENTATION_MODE));
		presentationParams.windowWidth = w * scale;
		presentationParams.windowHeight = h * scale;
		m_virtualMachine->m_ee->m_gs->SetPresentationParams(presentationParams);
		if(m_virtualMachine->GetStatus() == CVirtualMachine::PAUSED)
		{
			m_virtualMachine->m_ee->m_gs->Flip(CGSHandler::FLIP_FLAG_WAIT | CGSHandler::FLIP_FLAG_FORCE);
		}
	}
}

void MainWindow::on_actionBoot_DiscImage_triggered()
{
	QStringList filters;
	filters.push_back(QtUtils::GetDiscImageFormatsFilter());
	filters.push_back("All files (*)");

	QFileDialog dialog(this);
	dialog.setDirectory(PathToQString(m_lastPath));
	dialog.setFileMode(QFileDialog::ExistingFile);
	dialog.setNameFilters(filters);
	if(dialog.exec())
	{
		auto filePath = QStringToPath(dialog.selectedFiles().first());
		if(m_virtualMachine != nullptr)
		{
			try
			{
				LoadCDROM(filePath);
				BootCDROM();
			}
			catch(const std::exception& e)
			{
				QMessageBox messageBox;
				messageBox.critical(nullptr, "Error", e.what());
				messageBox.show();
			}
		}
	}
}

void MainWindow::on_actionBoot_DiscImage_S3_triggered()
{
#ifdef HAS_AMAZON_S3
	S3FileBrowser browser(this);
	if(browser.exec())
	{
		auto filePath = browser.GetSelectedPath();
		if(m_virtualMachine != nullptr)
		{
			try
			{
				LoadCDROM(filePath);
				BootCDROM();
			}
			catch(const std::exception& e)
			{
				QMessageBox messageBox;
				messageBox.critical(nullptr, "Error", e.what());
				messageBox.show();
			}
		}
	}
#endif
}

void MainWindow::on_actionBoot_cdrom0_triggered()
{
	try
	{
		BootCDROM();
	}
	catch(const std::exception& e)
	{
		QMessageBox messageBox;
		messageBox.critical(nullptr, "Error", e.what());
		messageBox.show();
	}
}

void MainWindow::on_actionBoot_ELF_triggered()
{
	QFileDialog dialog(this);
	dialog.setDirectory(PathToQString(m_lastPath));
	dialog.setFileMode(QFileDialog::ExistingFile);
	dialog.setNameFilter(tr("ELF files (*.elf)"));
	if(dialog.exec())
	{
		auto filePath = QStringToPath(dialog.selectedFiles().first());
		m_lastPath = filePath.parent_path();
		if(m_virtualMachine != nullptr)
		{
			try
			{
				BootElf(filePath);
			}
			catch(const std::exception& e)
			{
				QMessageBox messageBox;
				messageBox.critical(nullptr, "Error", e.what());
				messageBox.show();
			}
		}
	}
}

void MainWindow::BootElf(fs::path filePath)
{
	m_virtualMachine->Pause();
	m_virtualMachine->Reset();
	m_virtualMachine->m_ee->m_os->BootFromFile(filePath);
#ifndef DEBUGGER_INCLUDED
	m_virtualMachine->Resume();
#endif
	{
		TryRegisterBootable(filePath);
		TryUpdateLastBootedTime(filePath);
		m_lastOpenCommand = LastOpenCommand(BootType::ELF, filePath);
		UpdateUI();
	}
	m_msgLabel->setText(QString("Loaded executable '%1'.")
	                        .arg(m_virtualMachine->m_ee->m_os->GetExecutableName()));
}

void MainWindow::LoadCDROM(fs::path filePath)
{
	m_lastPath = filePath.parent_path();
	CAppConfig::GetInstance().SetPreferencePath(PREF_PS2_CDROM0_PATH, filePath);
}

void MainWindow::BootCDROM()
{
	auto filePath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_CDROM0_PATH);
	if(ArcadeUtils::TryBootIsoWithDongle(m_virtualMachine, filePath))
	{
		m_lastOpenCommand = LastOpenCommand(BootType::CD, filePath);
		UpdateUI();
		m_msgLabel->setText(QString("Loaded arcade disc '%1' with .ps2 dongle.")
		                        .arg(QString::fromStdString(filePath.filename().string())));
		return;
	}

	m_virtualMachine->Pause();
	m_virtualMachine->Reset();
	m_virtualMachine->m_ee->m_os->BootFromCDROM();
#ifndef DEBUGGER_INCLUDED
	m_virtualMachine->Resume();
#endif
	{
		TryRegisterBootable(filePath);
		TryUpdateLastBootedTime(filePath);
		m_lastOpenCommand = LastOpenCommand(BootType::CD, filePath);
		UpdateUI();
	}
	m_msgLabel->setText(QString("Loaded executable '%1' from cdrom0.")
	                        .arg(m_virtualMachine->m_ee->m_os->GetExecutableName()));
}

void MainWindow::BootArcadeMachine(fs::path arcadeDefPath)
{
	try
	{
		ArcadeUtils::BootArcadeMachine(m_virtualMachine, arcadeDefPath);
		m_lastOpenCommand = LastOpenCommand(BootType::ARCADE, arcadeDefPath);
		m_msgLabel->setText(QString("Started arcade machine '%1'.").arg(arcadeDefPath.filename().c_str()));
		UpdateUI();
	}
	catch(const std::exception& e)
	{
		QMessageBox messageBox;
		messageBox.critical(nullptr, "Error", e.what());
		messageBox.show();
	}
}

void MainWindow::on_actionExit_triggered()
{
	close();
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
	if(event->isAutoRepeat()) return;
	if((ui->stackedWidget->currentWidget() == m_outputContainer) && (event->key() != Qt::Key_Escape) && m_qtKeyInputProvider)
	{
		m_qtKeyInputProvider->OnKeyPress(event->key());
	}
}

void MainWindow::keyReleaseEvent(QKeyEvent* event)
{
	if(event->isAutoRepeat()) return;
	if(event->key() == Qt::Key_Escape)
	{
		if(isFullScreen())
		{
			on_actionToggleFullscreen_triggered();
		}
		return;
	}
	if((ui->stackedWidget->currentWidget() == m_outputContainer) && m_qtKeyInputProvider)
	{
		m_qtKeyInputProvider->OnKeyRelease(event->key());
	}
}

static QString FormatResolutionScaleLabel()
{
	const auto scale = DecodeResolutionScale(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR));
	if(scale.den == 4 && scale.num == 5)
	{
		return QString("1.25x");
	}
	if(scale.den == 2 && scale.num == 3)
	{
		return QString("1.5x");
	}
	return QString("%1x").arg(scale.num);
}

void MainWindow::CreateStatusBar()
{
	m_fpsLabel = new QLabel("");
	m_fpsLabel->setAlignment(Qt::AlignHCenter);
	m_fpsLabel->setMinimumSize(m_fpsLabel->sizeHint());
	m_fpsLabel->setContextMenuPolicy(Qt::CustomContextMenu);

	connect(m_fpsLabel, &QLabel::customContextMenuRequested, [&]() {
		auto value = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_PS2_LIMIT_FRAMERATE);
		CAppConfig::GetInstance().SetPreferenceBoolean(PREF_PS2_LIMIT_FRAMERATE, !value);
		if(m_virtualMachine)
		{
			m_virtualMachine->ReloadFrameRateLimit();
		}
	});

	m_scaleFactorLabel = new QLabel();
	m_scaleFactorLabel->setAlignment(Qt::AlignHCenter);
	m_scaleFactorLabel->setMinimumSize(m_scaleFactorLabel->sizeHint());
	m_scaleFactorLabel->setText(FormatResolutionScaleLabel());
	m_scaleFactorLabel->setContextMenuPolicy(Qt::CustomContextMenu);

	connect(m_scaleFactorLabel, &QLabel::customContextMenuRequested, [this](const QPoint& pos) {
		QMenu contextMenu(this);

		struct ScaleOption
		{
			int prefValue;
			const char* label;
		};
		static constexpr ScaleOption allFactors[] = {
		    {1, "1x"},
		    {125, "1.25x"},
		    {150, "1.5x"},
		    {2, "2x"},
		    {3, "3x"},
		    {4, "4x"},
		    {8, "8x"},
		};
		const auto curScale = DecodeResolutionScale(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR));
		int curPref = static_cast<int>(curScale.num);
		if(curScale.den == 4 && curScale.num == 5) curPref = 125;
		else if(curScale.den == 2 && curScale.num == 3) curPref = 150;

		for(const auto& opt : allFactors)
		{
			QAction* action = contextMenu.addAction(QString(opt.label));
			action->setCheckable(true);
			action->setChecked(curPref == opt.prefValue);

			int value = opt.prefValue;
			connect(action, &QAction::triggered, [this, value, curPref]() mutable {
				CAppConfig::GetInstance().SetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR, value);
				m_scaleFactorLabel->setText(FormatResolutionScaleLabel());

				if(m_virtualMachine && curPref != value)
				{
					outputWindow_resized();
					auto gsHandler = m_virtualMachine->GetGSHandler();
					if(gsHandler)
					{
						gsHandler->NotifyPreferencesChanged();
					}
				}
				curPref = value;
			});
		}

		contextMenu.exec(m_scaleFactorLabel->mapToGlobal(pos));
	});

	m_cpuUsageLabel = new QLabel("");
	m_cpuUsageLabel->setAlignment(Qt::AlignHCenter);
	m_cpuUsageLabel->setMinimumSize(m_cpuUsageLabel->sizeHint());

	m_msgLabel = new ElidedLabel();
	m_msgLabel->setAlignment(Qt::AlignLeft);
	QFontMetrics fm(m_msgLabel->font());
	m_msgLabel->setMinimumSize(fm.boundingRect("...").size());
	m_msgLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

	statusBar()->addWidget(m_msgLabel, 1);
	statusBar()->addWidget(m_fpsLabel);
	statusBar()->addWidget(m_cpuUsageLabel);
	statusBar()->addWidget(m_scaleFactorLabel);
#ifdef HAS_GSH_VULKAN
	if(GSH_Vulkan::CDeviceInfo::GetInstance().HasAvailableDevices())
	{
		m_gsLabel = new QLabel("");
		UpdateGSHandlerLabel();

		m_gsLabel->setAlignment(Qt::AlignHCenter);
		m_gsLabel->setMinimumSize(m_gsLabel->sizeHint());
		//QLabel have no click event, so we're using ContextMenu event aka rightClick to toggle GS
		m_gsLabel->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(m_gsLabel, &QLabel::customContextMenuRequested, [this]() {
			auto gs_index = CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER);
			gs_index = (gs_index + 1) % SettingsDialog::GS_HANDLERS::MAX_HANDLER;
			CAppConfig::GetInstance().SetPreferenceInteger(PREF_VIDEO_GS_HANDLER, gs_index);
			if(m_virtualMachine)
			{
				SetupGsHandler();
			}
			UpdateGSHandlerLabel();
			m_scaleFactorLabel->setText(FormatResolutionScaleLabel());
		});
		statusBar()->addWidget(m_gsLabel);
	}
#endif
	m_msgLabel->setText(QString("Play! v%1 - %2").arg(PLAY_VERSION).arg(__DATE__));

	m_fpsTimer = new QTimer(this);
	connect(m_fpsTimer, SIGNAL(timeout()), this, SLOT(updateStats()));
	m_fpsTimer->start(1000);

	UpdateCpuUsageLabel();
}

void MainWindow::updateStats()
{
	auto unlockedFps = !CAppConfig::GetInstance().GetPreferenceBoolean(PREF_PS2_LIMIT_FRAMERATE);
	uint32 frames = CStatsManager::GetInstance().GetFrames();
	uint32 drawCalls = CStatsManager::GetInstance().GetDrawCalls();
	auto cpuUtilisation = CStatsManager::GetInstance().GetCpuUtilisationInfo();
	uint32 dcpf = (frames != 0) ? (drawCalls / frames) : 0;
#ifdef PROFILE
	m_profileStatsLabel->setText(QString::fromStdString(CStatsManager::GetInstance().GetProfilingInfo()));
#endif
	m_fpsLabel->setText(QString("%1%2 f/s, %3 dc/f").arg(frames).arg(unlockedFps ? " (U)" : "").arg(dcpf));

	auto eeUsageRatio = CStatsManager::ComputeCpuUsageRatio(cpuUtilisation.eeIdleTicks, cpuUtilisation.eeTotalTicks);
	m_cpuUsageLabel->setText(QString("EE CPU: %1%").arg(static_cast<int>(eeUsageRatio)));

	CStatsManager::GetInstance().ClearStats();
}

void MainWindow::on_actionSettings_triggered()
{
	auto gs_index = CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER);
	SettingsDialog sd(this, m_virtualMachine);
	sd.exec();
	m_muteFocusLost = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_AUDIO_MUTEWHENFOCUSLOST);
	SetupSoundHandler();
	if(m_scaleFactorLabel)
	{
		m_scaleFactorLabel->setText(FormatResolutionScaleLabel());
	}
	if(m_virtualMachine != nullptr)
	{
		m_virtualMachine->ReloadFrameRateLimit();
		m_virtualMachine->ReloadWidescreenPatch();
		UpdateCpuUsageLabel();
		auto new_gs_index = CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER);
		if(gs_index != new_gs_index)
		{
			SetupGsHandler();
		}
		else
		{
			outputWindow_resized();
			auto gsHandler = m_virtualMachine->GetGSHandler();
			if(gsHandler)
			{
				gsHandler->NotifyPreferencesChanged();
			}
		}
	}
	else
	{
		UpdateGSHandlerLabel();
	}
}

void MainWindow::SetupSaveLoadStateSlots()
{
	auto saveActions = ui->menuSave_States->actions();
	auto loadActions = ui->menuLoad_States->actions();

	for(const auto& actions : {saveActions, loadActions})
	{
		for(auto action : actions)
		{
			this->removeAction(action);
		}
	}

	bool enable = IsExecutableLoaded();
	ui->menuSave_States->clear();
	ui->menuLoad_States->clear();
	for(int i = 0; i < 10; i++)
	{
		QString info = enable ? GetSaveStateInfo(i) : "Empty";

		QAction* saveaction = new QAction(this);
		saveaction->setText(QString("Save Slot %1 - %2").arg(i).arg(info));
		saveaction->setEnabled(enable);
		saveaction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | (Qt::Key_0 + i)));
		ui->menuSave_States->addAction(saveaction);
		this->addAction(saveaction);

		QAction* loadaction = new QAction(this);
		loadaction->setText(QString("Load Slot %1 - %2").arg(i).arg(info));
		loadaction->setEnabled(enable);
		loadaction->setShortcut(QKeySequence(Qt::CTRL | (Qt::Key_0 + i)));
		ui->menuLoad_States->addAction(loadaction);
		this->addAction(loadaction);

		if(enable)
		{
			connect(saveaction, &QAction::triggered, std::bind(&MainWindow::saveState, this, i));
			connect(loadaction, &QAction::triggered, std::bind(&MainWindow::loadState, this, i));
		}
	}
}

void MainWindow::saveState(int stateSlot)
{
	auto stateFilePath = m_virtualMachine->GenerateStatePath(stateSlot);
	auto future = m_virtualMachine->SaveState(stateFilePath);
	m_continuationChecker->GetContinuationManager().Register(std::move(future),
	                                                         [this, stateSlot = stateSlot](const bool& succeeded) {
		                                                         if(succeeded)
		                                                         {
			                                                         m_msgLabel->setText(QString("Saved state to slot %1.").arg(stateSlot));
			                                                         QString datetime = GetSaveStateInfo(stateSlot);
			                                                         ui->menuSave_States->actions().at(stateSlot)->setText(QString("Save Slot %1 - %2").arg(stateSlot).arg(datetime));
			                                                         ui->menuLoad_States->actions().at(stateSlot)->setText(QString("Load Slot %1 - %2").arg(stateSlot).arg(datetime));
		                                                         }
		                                                         else
		                                                         {
			                                                         m_msgLabel->setText(QString("Error saving state to slot %1.").arg(stateSlot));
		                                                         }
	                                                         });
}

void MainWindow::loadState(int stateSlot)
{
	auto stateFilePath = m_virtualMachine->GenerateStatePath(stateSlot);
	auto future = m_virtualMachine->LoadState(stateFilePath);
	m_continuationChecker->GetContinuationManager().Register(std::move(future),
	                                                         [this, stateSlot = stateSlot](const bool& succeeded) {
		                                                         if(succeeded)
		                                                         {
			                                                         m_msgLabel->setText(QString("Loaded state from slot %1.").arg(stateSlot));
#ifndef DEBUGGER_INCLUDED
			                                                         m_virtualMachine->Resume();
#endif
		                                                         }
		                                                         else
		                                                         {
			                                                         m_msgLabel->setText(QString("Error loading state from slot %1.").arg(stateSlot));
		                                                         }
	                                                         });
}

QString MainWindow::GetSaveStateInfo(int stateSlot)
{
	auto stateFilePath = m_virtualMachine->GenerateStatePath(stateSlot);
	QFileInfo file(PathToQString(stateFilePath));
	if(file.exists() && file.isFile())
	{
		return file.lastModified().toString("hh:mm dd.MM.yyyy");
	}
	else
	{
		return "Empty";
	}
}

void MainWindow::on_actionPause_Resume_triggered()
{
	if(m_virtualMachine != nullptr)
	{
		if(m_virtualMachine->GetStatus() == CVirtualMachine::PAUSED)
		{
			m_msgLabel->setText("Virtual machine resumed.");
			m_virtualMachine->Resume();
		}
		else
		{
			m_msgLabel->setText("Virtual machine paused.");
			m_virtualMachine->Pause();
		}
	}
}

void MainWindow::closeEvent(QCloseEvent* event)
{
	//btnRes is the answer to the "Are you sure you want to exit?" question.
	auto resBtn = QMessageBox::Yes;

	if(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_UI_SHOWEXITCONFIRMATION))
	{
		auto message =
		    [this]() {
			    if(ui->bootablesView->IsProcessing())
			    {
				    return tr("Are you sure you want to exit?\nBootables are currently getting processed.\n");
			    }
			    else
			    {
				    return tr("Are you sure you want to exit?\nAny progress will be lost if not saved previously.\n");
			    }
		    }();

		QMessageBox messageBox;

		QCheckBox* showAgainCheckBox = new QCheckBox("Show this message next time", &messageBox);
		showAgainCheckBox->setChecked(true);

		messageBox.setWindowTitle("Close Confirmation");
		messageBox.setText(message);
		messageBox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
		messageBox.setDefaultButton(QMessageBox::Yes);
		messageBox.setIcon(QMessageBox::Question);
		messageBox.setCheckBox(showAgainCheckBox);
		resBtn = static_cast<QMessageBox::StandardButton>(messageBox.exec());

		CAppConfig::GetInstance().SetPreferenceBoolean(PREF_UI_SHOWEXITCONFIRMATION, showAgainCheckBox->isChecked());
	}

	if(resBtn != QMessageBox::Yes)
	{
		event->ignore();
	}
	else
	{
		event->accept();
		if(m_spectateOverlay)
		{
			m_spectateOverlay->hide();
		}
#ifdef DEBUGGER_INCLUDED
		m_debugger->close();
		m_frameDebugger->close();
#endif
		m_virtualMachine->Pause();
	}
}

void MainWindow::changeEvent(QEvent* event)
{
	if(event->type() == QEvent::WindowStateChange)
	{
		if(isFullScreen())
		{
			statusBar()->hide();
			menuBar()->hide();
			m_outputwindow->ShowFullScreenCursor();
			ui->actionToggleFullscreen->setChecked(true);
		}
		else
		{
			statusBar()->show();
			menuBar()->show();
			m_outputwindow->DismissFullScreenCursor();
			ui->actionToggleFullscreen->setChecked(false);
		}
		UpdateSpectateOverlay();
	}
	else if(event->type() == QEvent::ActivationChange)
	{
		UpdateAudioFocusMute();
	}
}

void MainWindow::moveEvent(QMoveEvent* event)
{
	QMainWindow::moveEvent(event);
	if(m_spectateOverlay && m_spectateOverlay->isVisible())
	{
		PositionSpectateOverlay();
	}
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
	QMainWindow::resizeEvent(event);
	if(m_spectateOverlay && m_spectateOverlay->isVisible())
	{
		PositionSpectateOverlay();
	}
}

void MainWindow::hideEvent(QHideEvent* event)
{
	QMainWindow::hideEvent(event);
	if(m_spectateOverlay)
	{
		m_spectateOverlay->hide();
	}
}

void MainWindow::SetupSpectateOverlay()
{
	m_spectateOverlay = new QWidget(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
	m_spectateOverlay->setAttribute(Qt::WA_TranslucentBackground, true);
	m_spectateOverlay->setAttribute(Qt::WA_ShowWithoutActivating, true);
	m_spectateOverlay->setAttribute(Qt::WA_TransparentForMouseEvents, true);

	auto* rootLayout = new QVBoxLayout(m_spectateOverlay);
	rootLayout->setContentsMargins(0, 0, 0, 0);
	rootLayout->setSizeConstraint(QLayout::SetFixedSize);

	m_spectatePill = new QFrame(m_spectateOverlay);
	m_spectatePill->setObjectName(QStringLiteral("spectatePill"));
	m_spectatePill->setStyleSheet(QStringLiteral(
	    "#spectatePill {"
	    "  background-color: rgba(15, 23, 42, 192);"
	    "  border: 1px solid rgba(148, 163, 184, 90);"
	    "  border-radius: 10px;"
	    "}"));

	auto* pillLayout = new QVBoxLayout(m_spectatePill);
	pillLayout->setContentsMargins(14, 5, 14, 6);
	pillLayout->setSpacing(2);

	m_spectateStallLabel = new QLabel(m_spectatePill);
	m_spectateStallLabel->setAlignment(Qt::AlignCenter);
	m_spectateStallLabel->setTextFormat(Qt::RichText);
	m_spectateStallLabel->setWordWrap(false);
	m_spectateStallLabel->setStyleSheet(QStringLiteral("background: transparent; border: none; font-family: 'Segoe UI', sans-serif; font-size: 11px; color: #fde68a;"));
	m_spectateStallLabel->hide();
	pillLayout->addWidget(m_spectateStallLabel);

	m_spectateHeaderLabel = new QLabel(m_spectatePill);
	m_spectateHeaderLabel->setAlignment(Qt::AlignCenter);
	m_spectateHeaderLabel->setTextFormat(Qt::RichText);
	m_spectateHeaderLabel->setStyleSheet(QStringLiteral("background: transparent; border: none; font-family: 'Segoe UI', sans-serif; font-size: 11px; color: #f8fafc;"));
	pillLayout->addWidget(m_spectateHeaderLabel);

	m_spectateMatchLabel = new QLabel(m_spectatePill);
	m_spectateMatchLabel->setAlignment(Qt::AlignCenter);
	m_spectateMatchLabel->setTextFormat(Qt::RichText);
	m_spectateMatchLabel->setWordWrap(false);
	m_spectateMatchLabel->setStyleSheet(QStringLiteral("background: transparent; border: none; font-family: 'Segoe UI', sans-serif; font-size: 11px; color: #e2e8f0;"));
	pillLayout->addWidget(m_spectateMatchLabel);

	m_spectateInputRow = new QWidget(m_spectatePill);
	m_spectateInputRow->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
	auto* inputLayout = new QHBoxLayout(m_spectateInputRow);
	inputLayout->setContentsMargins(0, 3, 0, 0);
	inputLayout->setSpacing(5);
	inputLayout->setAlignment(Qt::AlignCenter);

	m_spectateInputDirLabel = new QLabel(QString::fromUtf8("\xE2\x80\xA2"), m_spectateInputRow);
	m_spectateInputDirLabel->setAlignment(Qt::AlignCenter);
	m_spectateInputDirLabel->setFixedSize(26, 20);
	inputLayout->addWidget(m_spectateInputDirLabel);

	static const char* kInputBtnNames[4] = {"1", "2", "3", "4"};
	for(int i = 0; i < 4; ++i)
	{
		auto* lbl = new QLabel(QLatin1String(kInputBtnNames[i]), m_spectateInputRow);
		lbl->setAlignment(Qt::AlignCenter);
		lbl->setFixedSize(22, 20);
		inputLayout->addWidget(lbl);
		m_spectateInputBtnLabels[i] = lbl;
	}
	m_spectateInputRow->hide();
	pillLayout->addWidget(m_spectateInputRow);

	rootLayout->addWidget(m_spectatePill);
	m_spectateOverlay->hide();

	m_spectateOverlayTimer = new QTimer(this);
	connect(m_spectateOverlayTimer, &QTimer::timeout, this, &MainWindow::UpdateSpectateOverlay);
	m_spectateOverlayTimer->start(150);
}

void MainWindow::PositionSpectateOverlay()
{
	if(!m_spectateOverlay || !m_outputContainer) return;
	const int maxW = qMax(360, m_outputContainer->width() - 180);
	m_spectateOverlay->setMaximumWidth(maxW);
	if(auto* lay = m_spectateOverlay->layout())
	{
		lay->activate();
	}
	const QSize sz = m_spectateOverlay->sizeHint();
	m_spectateOverlay->resize(sz);
	const QPoint topLeft = m_outputContainer->mapToGlobal(QPoint(0, 0));
	const int x = topLeft.x() + (m_outputContainer->width() - sz.width()) / 2;
	const int y = topLeft.y() + 8;
	m_spectateOverlay->move(x, y);
}

void MainWindow::UpdateSpectateOverlay()
{
	if(!m_spectateOverlay) return;

	const bool canShow = m_virtualMachine != nullptr &&
	                     m_outputContainer != nullptr &&
	                     isVisible() &&
	                     !isMinimized() &&
	                     ui->stackedWidget->currentWidget() == m_outputContainer;
	if(!canShow)
	{
		if(m_spectateFastPoll && m_spectateOverlayTimer)
		{
			m_spectateFastPoll = false;
			m_spectateOverlayTimer->setInterval(150);
		}
		if(m_spectateOverlay->isVisible()) m_spectateOverlay->hide();
		return;
	}

	const auto st = m_virtualMachine->GetPlayExtension().GetOverlayState();
	const bool showInputs = st.visible &&
	                        (st.mode == PlayOverlayState::Mode::Spectating ||
	                         (st.mode == PlayOverlayState::Mode::Replay && !st.replayEnded));
	if(showInputs != m_spectateFastPoll && m_spectateOverlayTimer)
	{
		m_spectateFastPoll = showInputs;
		m_spectateOverlayTimer->setInterval(showInputs ? 16 : 150);
	}
	if(!st.visible)
	{
		if(m_spectateOverlay->isVisible()) m_spectateOverlay->hide();
		return;
	}

	QString headerHtml;
	if(st.mode == PlayOverlayState::Mode::Spectating)
	{
		const QString viewingEsc = QString::fromUtf8(st.viewing.c_str()).toHtmlEscaped();
		headerHtml = QStringLiteral(
		                 "<span style='color:#4ade80;font-weight:700;'>&#9679; SPECTATING</span>"
		                 "&nbsp;&nbsp;<span style='color:#f8fafc;font-weight:700;'>Viewing: %1</span>"
		                 "&nbsp;&nbsp;<span style='color:#94a3b8;font-size:10px;'>&#9664;/&#9654; Switch</span>")
		                 .arg(viewingEsc);
	}
	else if(st.mode == PlayOverlayState::Mode::Replay)
	{
		if(st.replayEnded)
		{
			headerHtml = QStringLiteral(
			    "<span style='color:#60a5fa;font-weight:700;'>&#9679; REPLAY ENDED</span>"
			    "&nbsp;&nbsp;<span style='color:#cbd5e1;'>Btn 1 Restart</span>");
		}
		else
		{
			const QString viewingEsc = QString::fromUtf8(st.viewing.c_str()).toHtmlEscaped();
			const uint32 sp = st.replaySpeedPercent;
			QString speedLabel;
			if(sp % 100 == 0) speedLabel = QString("%1x").arg(sp / 100);
			else if(sp % 50 == 0) speedLabel = QString("%1.%2x").arg(sp / 100).arg((sp % 100) / 10);
			else speedLabel = QString("%1.%2x").arg(sp / 100).arg(sp % 100, 2, 10, QChar('0'));
			const char* speedColor = (sp < 100) ? "#38bdf8" : (sp > 100 ? "#fbbf24" : "#94a3b8");
			const char* speedWeight = (sp != 100) ? "700" : "400";
			const QString speedHtml = QStringLiteral("<span style='color:%1;font-weight:%2;'>&#9650;/&#9660; %3</span>")
			                              .arg(speedColor, speedWeight, speedLabel);
			const QString badgeHtml = st.replayPaused
			                              ? QStringLiteral("<span style='color:#fbbf24;font-weight:700;'>&#9679; PAUSED</span>")
			                              : QStringLiteral("<span style='color:#60a5fa;font-weight:700;'>&#9679; REPLAY</span>");
			const QString pauseHint = st.replayPaused ? QStringLiteral("Btn 3 Resume") : QStringLiteral("Btn 3 Pause");
			headerHtml = QStringLiteral(
			                 "%1"
			                 "&nbsp;&nbsp;<span style='color:#f8fafc;font-weight:700;'>Viewing: %2</span>"
			                 "&nbsp;&nbsp;<span style='color:#94a3b8;font-size:10px;'>&#9664;/&#9654; POV&nbsp;&nbsp;%3&nbsp;&nbsp;%4&nbsp;&nbsp;Btn 1 Restart</span>")
			                 .arg(badgeHtml, viewingEsc, speedHtml, pauseHint);
		}
	}
	else if(st.mode == PlayOverlayState::Mode::Standby)
	{
		headerHtml = QStringLiteral(
		    "<span style='color:#fbbf24;font-weight:700;'>&#9679; STANDBY QUEUE</span>"
		    "&nbsp;&nbsp;<span style='color:#cbd5e1;'>Waiting for next match...</span>");
	}

	QStringList matchParts;
	const QString blueEsc = QString::fromUtf8(st.teamBlue.c_str()).toHtmlEscaped();
	const QString redEsc = QString::fromUtf8(st.teamRed.c_str()).toHtmlEscaped();
	const QString nextEsc = QString::fromUtf8(st.nextUp.c_str()).toHtmlEscaped();

	if(!blueEsc.isEmpty() && !redEsc.isEmpty())
	{
		matchParts.append(QStringLiteral(
		                      "<span style='color:#7dd3fc;font-weight:600;'>%1</span>"
		                      "&nbsp;<span style='color:#94a3b8;'>vs</span>&nbsp;"
		                      "<span style='color:#fda4af;font-weight:600;'>%2</span>")
		                      .arg(blueEsc, redEsc));
	}
	else if(!blueEsc.isEmpty())
	{
		matchParts.append(QStringLiteral("<span style='color:#94a3b8;'>Playing:</span> <span style='color:#e2e8f0;font-weight:600;'>%1</span>").arg(blueEsc));
	}
	else if(!redEsc.isEmpty())
	{
		matchParts.append(QStringLiteral("<span style='color:#fda4af;font-weight:600;'>%1</span>").arg(redEsc));
	}

	if(!nextEsc.isEmpty())
	{
		matchParts.append(QStringLiteral("<span style='color:#94a3b8;'>Next:</span> <span style='color:#fde68a;font-weight:600;'>%1</span>").arg(nextEsc));
	}

	if(st.pingMs >= 0)
	{
		const char* pingColor = (st.pingMs >= 180) ? "#f87171" : (st.pingMs > 100 ? "#fbbf24" : "#4ade80");
		matchParts.append(QStringLiteral("<span style='color:%1;font-weight:700;'>%2ms</span>")
		                      .arg(QLatin1String(pingColor))
		                      .arg(st.pingMs));
	}

	QString stallHtml;
	if(st.stallActive && !st.stallText.empty())
	{
		const QString stallEsc = QString::fromUtf8(st.stallText.c_str()).toHtmlEscaped();
		stallHtml = QStringLiteral(
		                "<span style='color:#f59e0b;font-weight:700;'>&#9679;</span>&nbsp;"
		                "<span style='color:#fde68a;font-weight:700;'>%1</span>")
		                .arg(stallEsc);
	}

	const QString matchHtml = matchParts.join(QStringLiteral("&nbsp;&nbsp;<span style='color:#64748b;'>&#9474;</span>&nbsp;&nbsp;"));
	if(headerHtml.isEmpty() && matchHtml.isEmpty() && stallHtml.isEmpty())
	{
		if(m_spectateOverlay->isVisible()) m_spectateOverlay->hide();
		return;
	}
	if(st.stallActive != m_lastSpectateStallActive)
	{
		m_lastSpectateStallActive = st.stallActive;
		if(m_spectatePill)
		{
			m_spectatePill->setStyleSheet(st.stallActive
			                                  ? QStringLiteral(
			                                        "#spectatePill {"
			                                        "  background-color: rgba(30, 20, 10, 218);"
			                                        "  border: 1px solid rgba(245, 158, 11, 185);"
			                                        "  border-radius: 10px;"
			                                        "}")
			                                  : QStringLiteral(
			                                        "#spectatePill {"
			                                        "  background-color: rgba(15, 23, 42, 192);"
			                                        "  border: 1px solid rgba(148, 163, 184, 90);"
			                                        "  border-radius: 10px;"
			                                        "}"));
		}
	}
	const bool textChanged = (headerHtml != m_lastSpectateHeaderHtml ||
	                          matchHtml != m_lastSpectateMatchHtml ||
	                          stallHtml != m_lastSpectateStallHtml);
	if(textChanged)
	{
		m_lastSpectateHeaderHtml = headerHtml;
		m_lastSpectateMatchHtml = matchHtml;
		m_lastSpectateStallHtml = stallHtml;
		m_spectateStallLabel->setText(stallHtml);
		m_spectateStallLabel->setVisible(!stallHtml.isEmpty());
		m_spectateHeaderLabel->setText(headerHtml);
		m_spectateHeaderLabel->setVisible(!headerHtml.isEmpty());
		m_spectateMatchLabel->setText(matchHtml);
		m_spectateMatchLabel->setVisible(!matchHtml.isEmpty());
	}

	const bool inputVisChanged = (showInputs != m_lastSpectateInputVisible);
	if(m_spectateInputRow && inputVisChanged)
	{
		m_lastSpectateInputVisible = showInputs;
		m_spectateInputRow->setVisible(showInputs);
		m_lastSpectateInputMask = 0xFFFFFFFFu;
	}
	if(showInputs && m_spectateInputRow)
	{
		const uint32 mask = st.viewedInputMask & 0x00FFu;
		if(mask != m_lastSpectateInputMask)
		{
			m_lastSpectateInputMask = mask;
			// Input mask directions: Right=0x01, Left=0x02, Down=0x04, Up=0x08
			const bool r = (mask & 0x01u) != 0u;
			const bool l = (mask & 0x02u) != 0u;
			const bool d = (mask & 0x04u) != 0u;
			const bool u = (mask & 0x08u) != 0u;
			const int dx = (r ? 1 : 0) - (l ? 1 : 0);
			const int dy = (d ? 1 : 0) - (u ? 1 : 0);
			const char* dirGlyph = "\xE2\x80\xA2"; // •
			if(dx == 0 && dy < 0) dirGlyph = "\xE2\x86\x91";      // ↑
			else if(dx == 0 && dy > 0) dirGlyph = "\xE2\x86\x93"; // ↓
			else if(dx < 0 && dy == 0) dirGlyph = "\xE2\x86\x90"; // ←
			else if(dx > 0 && dy == 0) dirGlyph = "\xE2\x86\x92"; // →
			else if(dx < 0 && dy < 0) dirGlyph = "\xE2\x86\x96";  // ↖
			else if(dx > 0 && dy < 0) dirGlyph = "\xE2\x86\x97";  // ↗
			else if(dx < 0 && dy > 0) dirGlyph = "\xE2\x86\x99";  // ↙
			else if(dx > 0 && dy > 0) dirGlyph = "\xE2\x86\x98";  // ↘
			const bool dirActive = (dx != 0 || dy != 0);
			if(m_spectateInputDirLabel)
			{
				m_spectateInputDirLabel->setText(QString::fromUtf8(dirGlyph));
				m_spectateInputDirLabel->setStyleSheet(
				    dirActive
				        ? QStringLiteral("background-color: #38bdf8; color: #0f172a; border: 1px solid #7dd3fc; border-radius: 5px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 800;")
				        : QStringLiteral("background-color: rgba(30, 41, 59, 200); color: #64748b; border: 1px solid rgba(71, 85, 105, 160); border-radius: 5px; font-family: 'Segoe UI', sans-serif; font-size: 12px; font-weight: 700;"));
			}
			// Input mask buttons: 0x10=1, 0x20=2, 0x40=3, 0x80=4
			static const QString kActiveStyle = QStringLiteral(
			    "background-color: #38bdf8; color: #0f172a; border: 1px solid #7dd3fc; border-radius: 5px; font-family: 'Segoe UI', sans-serif; font-size: 11px; font-weight: 800;");
			static const QString kIdleStyle = QStringLiteral(
			    "background-color: rgba(30, 41, 59, 200); color: #64748b; border: 1px solid rgba(71, 85, 105, 160); border-radius: 5px; font-family: 'Segoe UI', sans-serif; font-size: 11px; font-weight: 700;");
			for(int i = 0; i < 4; ++i)
			{
				if(!m_spectateInputBtnLabels[i]) continue;
				const bool pressed = (mask & (0x10u << i)) != 0u;
				m_spectateInputBtnLabels[i]->setStyleSheet(pressed ? kActiveStyle : kIdleStyle);
			}
		}
	}

	const bool wasVisible = m_spectateOverlay->isVisible();
	if(!wasVisible)
	{
		m_spectateOverlay->show();
	}
	if(textChanged || inputVisChanged || !wasVisible)
	{
		PositionSpectateOverlay();
	}
}

void MainWindow::on_actionAbout_triggered()
{
	auto about = QString("Version %1 (Play! 0.77 base, %2)\nQt v%3 - zlib v%4")
	                 .arg(QString(PLAY_VERSION), __DATE__, QT_VERSION_STR, ZLIB_VERSION);
	QMessageBox::about(this, this->windowTitle(), about);
}

void MainWindow::EmitOnExecutableChange()
{
	emit onExecutableChange();
}

void MainWindow::HandleOnExecutableChange()
{
	UpdateUI();
	auto titleString = QString("Play! - [ %1 ] - %2").arg(m_virtualMachine->m_ee->m_os->GetExecutableName(), QString(PLAY_VERSION));
	setWindowTitle(titleString);
	ui->bootablesView->AsyncResetModel(true);
}

bool MainWindow::IsExecutableLoaded() const
{
	return (m_virtualMachine != nullptr ? (m_virtualMachine->m_ee->m_os->GetELF() != nullptr) : false);
}

void MainWindow::UpdateUI()
{
	ui->actionPause_when_focus_is_lost->setChecked(m_pauseFocusLost);
	ui->actionReset->setEnabled(!m_lastOpenCommand.path.empty());
	ui->actionPause_Resume->setEnabled(IsExecutableLoaded());
	SetOutputWindowSize();
	SetupSaveLoadStateSlots();
}

void MainWindow::UpdateCpuUsageLabel()
{
	bool visible = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_UI_SHOWEECPUUSAGE);
	m_cpuUsageLabel->setVisible(visible);
}

void MainWindow::RegisterPreferences()
{
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREFERENCE_AUDIO_ENABLEOUTPUT, true);
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREF_AUDIO_MUTEWHENFOCUSLOST, true);
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREF_UI_PAUSEWHENFOCUSLOST, true);
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREF_UI_SHOWEECPUUSAGE, false);
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREF_UI_SHOWEXITCONFIRMATION, true);
#ifdef HAS_GSH_VULKAN
	auto defaultGsHandler = GSH_Vulkan::CDeviceInfo::GetInstance().HasAvailableDevices()
	                            ? SettingsDialog::GS_HANDLERS::VULKAN
	                            : SettingsDialog::GS_HANDLERS::OPENGL;
	CAppConfig::GetInstance().RegisterPreferenceInteger(PREF_VIDEO_GS_HANDLER, defaultGsHandler);
#else
	CAppConfig::GetInstance().RegisterPreferenceInteger(PREF_VIDEO_GS_HANDLER, SettingsDialog::GS_HANDLERS::OPENGL);
#endif
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_INPUT_PAD1_PROFILE, "default");
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_INPUT_PAD1_AUTO_GAMEPAD_PROFILE, "");
#ifdef HAS_EMBEDDED_LOBBY
	LobbyWidget::RegisterPreferences();
#endif
}

void MainWindow::focusOutEvent(QFocusEvent* event)
{
	UpdateAudioFocusMute();
	if(m_pauseFocusLost && m_virtualMachine->GetStatus() == CVirtualMachine::RUNNING)
	{
		if(!isActiveWindow() && !m_outputwindow->isActive())
		{
			if(m_virtualMachine != nullptr)
			{
				m_virtualMachine->Pause();
				m_deactivatePause = true;
			}
		}
	}
}
void MainWindow::focusInEvent(QFocusEvent* event)
{
	UpdateAudioFocusMute();
	if(m_pauseFocusLost && m_virtualMachine->GetStatus() == CVirtualMachine::PAUSED)
	{
		if(m_deactivatePause && (isActiveWindow() || m_outputwindow->isActive()))
		{
			if(m_virtualMachine != nullptr)
			{
				m_virtualMachine->Resume();
				m_deactivatePause = false;
			}
		}
	}
}

void MainWindow::outputWindow_doubleClickEvent(QMouseEvent* ev)
{
	if((!m_virtualMachine->HasGunListener() && !m_virtualMachine->HasTouchListener()) && (ev->button() == Qt::LeftButton))
	{
		on_actionToggleFullscreen_triggered();
	}
}

void MainWindow::outputWindow_mouseMoveEvent(QMouseEvent* ev)
{
	if(m_virtualMachine->HasGunListener())
	{
		auto gsHandler = m_virtualMachine->GetGSHandler();
		if(!gsHandler) return;
		qreal scale = 1.0;
#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
		scale = devicePixelRatioF();
#endif
		auto presentationViewport = gsHandler->GetPresentationViewport();
		float vpOfsX = static_cast<float>(presentationViewport.offsetX) / scale;
		float vpOfsY = static_cast<float>(presentationViewport.offsetY) / scale;
		float vpWidth = static_cast<float>(presentationViewport.width) / scale;
		float vpHeight = static_cast<float>(presentationViewport.height) / scale;
		float mouseX = ev->x();
		float mouseY = ev->y();
		mouseX -= vpOfsX;
		mouseY -= vpOfsY;
		mouseX = std::clamp<float>(mouseX, 0, vpWidth);
		mouseY = std::clamp<float>(mouseY, 0, vpHeight);
		m_virtualMachine->ReportGunPosition(
		    static_cast<float>(mouseX) / static_cast<float>(vpWidth),
		    static_cast<float>(mouseY) / static_cast<float>(vpHeight));
	}
}

void MainWindow::outputWindow_mousePressEvent(QMouseEvent* ev)
{
	m_qtMouseInputProvider->OnMousePress(ev->button());
	if(m_virtualMachine->HasTouchListener() && (ev->button() == Qt::LeftButton))
	{
		auto gsHandler = m_virtualMachine->GetGSHandler();
		if(!gsHandler) return;
		qreal scale = 1.0;
#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
		scale = devicePixelRatioF();
#endif
		auto presentationViewport = gsHandler->GetPresentationViewport();
		float vpOfsX = static_cast<float>(presentationViewport.offsetX) / scale;
		float vpOfsY = static_cast<float>(presentationViewport.offsetY) / scale;
		float vpWidth = static_cast<float>(presentationViewport.width) / scale;
		float vpHeight = static_cast<float>(presentationViewport.height) / scale;
		float mouseX = ev->x();
		float mouseY = ev->y();
		mouseX -= vpOfsX;
		mouseY -= vpOfsY;
		mouseX = std::clamp<float>(mouseX, 0, vpWidth);
		mouseY = std::clamp<float>(mouseY, 0, vpHeight);
		m_virtualMachine->ReportTouchPosition(
		    static_cast<float>(mouseX) / static_cast<float>(vpWidth),
		    static_cast<float>(mouseY) / static_cast<float>(vpHeight));
	}
}

void MainWindow::outputWindow_mouseReleaseEvent(QMouseEvent* ev)
{
	m_qtMouseInputProvider->OnMouseRelease(ev->button());
	if(m_virtualMachine->HasTouchListener())
	{
		m_virtualMachine->ReleaseScreenPosition();
	}
}

void MainWindow::on_actionToggleFullscreen_triggered()
{
	if(isFullScreen())
	{
		showNormal();
	}
	else
	{
		showFullScreen();
	}
}

void MainWindow::buildResizeWindowMenu()
{
	struct VIDEO_MODE
	{
		const char* name;
		unsigned int width;
		unsigned int height;
	};
	// clang-format off
	static const VIDEO_MODE videoModes[] =
	{
		{ "NTSC", 640, 448 },
		{ "PAL", 640, 512 },
		{ "HDTV (1080)", 1920, 1080 }
	};
	static const float scaleRatios[] =
	{
		0.5f,
		1.0f,
		2.0f
	};
	// clang-format on
	for(const auto& videoMode : videoModes)
	{
		auto videoModeDesc = QString("%1 - %2x%3").arg(videoMode.name).arg(videoMode.width).arg(videoMode.height);
		QMenu* videoModeMenu = ui->menuResizeWindow->addMenu(videoModeDesc);

		for(const auto& scaleRatio : scaleRatios)
		{
			QAction* scaleAction = new QAction(this);
			scaleAction->setText(QString("%1x").arg(scaleRatio));
			videoModeMenu->addAction(scaleAction);

			auto width = static_cast<uint32>(static_cast<float>(videoMode.width) * scaleRatio);
			auto height = static_cast<uint32>(static_cast<float>(videoMode.height) * scaleRatio);
			connect(scaleAction, &QAction::triggered, std::bind(&MainWindow::resizeWindow, this, width, height));
		}
	}
}

void MainWindow::resizeWindow(unsigned int width, unsigned int height)
{
	ui->centralWidget->resize(width, height);
	ui->centralWidget->setMinimumSize(width, height);
	adjustSize();
	ui->centralWidget->setMinimumSize(0, 0);
}

#ifdef DEBUGGER_INCLUDED

void MainWindow::ShowMainWindow()
{
	show();
	raise();
	activateWindow();
}

void MainWindow::ShowDebugger()
{
	m_debugger->showMaximized();
	m_debugger->raise();
	m_debugger->activateWindow();
}

void MainWindow::ShowFrameDebugger()
{
	m_frameDebugger->show();
	m_frameDebugger->raise();
	m_frameDebugger->activateWindow();
}

fs::path MainWindow::GetFrameDumpDirectoryPath()
{
	return CAppConfig::GetInstance().GetBasePath() / fs::path("framedumps/");
}

void MainWindow::DumpNextFrame()
{
	m_virtualMachine->m_ee->m_gs->TriggerFrameDump(
	    [&](const CFrameDump& frameDump) {
		    try
		    {
			    auto frameDumpDirectoryPath = GetFrameDumpDirectoryPath();
			    Framework::PathUtils::EnsurePathExists(frameDumpDirectoryPath);
			    for(unsigned int i = 0; i < UINT_MAX; i++)
			    {
				    auto frameDumpFileName = string_format("framedump_%08d.dmp.zip", i);
				    auto frameDumpPath = frameDumpDirectoryPath / fs::path(frameDumpFileName);
				    if(!fs::exists(frameDumpPath))
				    {
					    auto dumpStream = Framework::CreateOutputStdStream(frameDumpPath.native());
					    frameDump.Write(dumpStream);
					    m_msgLabel->setText(QString("Dumped frame to '%1'.").arg(frameDumpFileName.c_str()));
					    return;
				    }
			    }
		    }
		    catch(...)
		    {
		    }
		    m_msgLabel->setText(QString("Failed to dump frame."));
	    });
}

void MainWindow::ToggleGsDraw()
{
	auto gs = m_virtualMachine->GetGSHandler();
	if(gs == nullptr) return;
	bool newState = !gs->GetDrawEnabled();
	gs->SetDrawEnabled(newState);
	debugMenuUi->actionGsDrawEnabled->setChecked(newState);
	m_msgLabel->setText(newState ? QString("GS Draw Enabled") : QString("GS Draw Disabled"));
}

#endif

void MainWindow::on_actionPause_when_focus_is_lost_triggered(bool checked)
{
	m_pauseFocusLost = checked;
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_UI_PAUSEWHENFOCUSLOST, m_pauseFocusLost);
}

void MainWindow::on_actionReset_triggered()
{
	try
	{
		if(!m_lastOpenCommand.path.empty())
		{
			switch(m_lastOpenCommand.type)
			{
			case BootType::CD:
				BootCDROM();
				break;
			case BootType::ELF:
				BootElf(m_lastOpenCommand.path);
				break;
			case BootType::ARCADE:
				BootArcadeMachine(m_lastOpenCommand.path);
				break;
			default:
				assert(false);
				break;
			}
		}
	}
	catch(const std::exception& e)
	{
		QMessageBox messageBox;
		messageBox.critical(nullptr, "Error", e.what());
		messageBox.show();
	}
}

void MainWindow::on_actionMemory_Card_Manager_triggered()
{
	MemoryCardManagerDialog mcm(this);
	mcm.exec();
}

void MainWindow::on_actionVFS_Manager_triggered()
{
	VFSManagerDialog vfsmgr;
	vfsmgr.exec();
}

void MainWindow::on_actionController_Manager_triggered()
{
	auto padHandler = static_cast<CPH_GenericInput*>(m_virtualMachine->GetPadHandler());
	if(!padHandler) return;

	ControllerConfigDialog ccd(&padHandler->GetBindingManager(), m_qtKeyInputProvider.get(), m_qtMouseInputProvider.get(), this);
#ifdef HAS_SDL3
	m_activeControllerDialog = &ccd;
#endif
	ccd.exec();
#ifdef HAS_SDL3
	m_activeControllerDialog = nullptr;
#endif
}

#ifdef HAS_SDL3
void MainWindow::HandleGamepadConnectionChange(bool hasGamepad, bool isStartup)
{
	if(!m_virtualMachine) return;
	const std::string rawGamepadName = (hasGamepad && m_sdlInputProvider) ? m_sdlInputProvider->GetPrimaryGamepadName() : std::string();
	if(m_activeControllerDialog)
	{
		m_activeControllerDialog->HandleGamepadConnectionChange(hasGamepad, rawGamepadName);
		return;
	}
	auto padHandler = static_cast<CPH_GenericInput*>(m_virtualMachine->GetPadHandler());
	if(!padHandler) return;

	static constexpr const char* kDefaultProfile = "default";
	static constexpr const char* kLegacyControllerProfile = "Controller";

	auto& bindingManager = padHandler->GetBindingManager();
	std::string activeProfile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_PROFILE);
	std::string lastAutoProfile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_AUTO_GAMEPAD_PROFILE);
	const uint32 keyboardProviderId = m_qtKeyInputProvider ? m_qtKeyInputProvider->GetId() : 0;

	if(hasGamepad)
	{
		const std::string controllerProfile = CInputProviderSDL::SanitizeProfileName(rawGamepadName);
		const bool isKeyboardDefault =
		    (activeProfile == kDefaultProfile) &&
		    (!bindingManager.HasBindings() || bindingManager.UsesOnlyProvider(0, keyboardProviderId));
		const bool isOtherAutoProfile =
		    (activeProfile != controllerProfile) &&
		    ((!lastAutoProfile.empty() && activeProfile == lastAutoProfile) || activeProfile == kLegacyControllerProfile);

		if(isKeyboardDefault || isOtherAutoProfile)
		{
			// Ensure default.xml exists as a clean Keyboard fallback profile before switching.
			if(isKeyboardDefault && (!fs::exists(CInputConfig::GetProfile(kDefaultProfile)) || !bindingManager.HasBindings()))
			{
				ControllerConfigDialog::AutoConfigureKeyboard(0, &bindingManager);
				bindingManager.Save();
			}

			const bool hadControllerProfile = fs::exists(CInputConfig::GetProfile(controllerProfile));
			bindingManager.Load(controllerProfile.c_str());
			if(!hadControllerProfile || !bindingManager.HasBindings())
			{
				ControllerConfigDialog::AutoConfigureGamepadGsd(0, &bindingManager, 0);
				bindingManager.Save();
			}
			CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_PROFILE, controllerProfile.c_str());
			CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_AUTO_GAMEPAD_PROFILE, controllerProfile.c_str());
			if(m_msgLabel)
			{
				m_msgLabel->setText(QString("Gamepad detected - using %1 profile (GSD Layout)").arg(QString::fromStdString(controllerProfile)));
			}
		}
	}
	else
	{
		if((!lastAutoProfile.empty() && activeProfile == lastAutoProfile) || activeProfile == kLegacyControllerProfile)
		{
			bindingManager.Load(kDefaultProfile);
			if(!bindingManager.HasBindings())
			{
				ControllerConfigDialog::AutoConfigureKeyboard(0, &bindingManager);
			}
			CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_PROFILE, kDefaultProfile);
			if(!isStartup && m_msgLabel)
			{
				m_msgLabel->setText("Gamepad disconnected - switched to Keyboard (default) profile");
			}
		}
		else if(!bindingManager.HasBindings())
		{
			ControllerConfigDialog::AutoConfigureKeyboard(0, &bindingManager);
		}
	}
}
#endif

void MainWindow::on_actionCapture_Screen_triggered()
{
	m_screenShotCompleteConnection = CScreenShotUtils::TriggerGetScreenshot(m_virtualMachine,
	                                                                        [&](int res, const char* msg) -> void {
		                                                                        m_msgLabel->setText(msg);
	                                                                        });
}

#ifdef HAS_EMBEDDED_LOBBY
void MainWindow::ShowLobby()
{
	if(!m_lobbyWidget) return;
	if(m_virtualMachine && m_virtualMachine->GetStatus() == CVirtualMachine::RUNNING)
	{
		m_virtualMachine->Pause();
	}
	m_lobbyWidget->refreshRomStatus();
	ui->stackedWidget->setCurrentWidget(m_lobbyWidget);
}

void MainWindow::on_actionGSD_Lobby_triggered()
{
	if(m_lobbyWidget && ui->stackedWidget->currentWidget() == m_lobbyWidget)
	{
		ui->stackedWidget->setCurrentWidget(m_outputContainer ? m_outputContainer : ui->bootableView);
	}
	else
	{
		ShowLobby();
	}
}
#endif

void MainWindow::on_actionList_Bootables_triggered()
{
	if(ui->stackedWidget->currentWidget() == ui->bootableView)
	{
		if(m_outputContainer)
		{
			ui->stackedWidget->setCurrentWidget(m_outputContainer);
		}
	}
	else
	{
		ui->stackedWidget->setCurrentWidget(ui->bootableView);
	}
}

void MainWindow::UpdateGSHandlerLabel()
{
#if HAS_GSH_VULKAN
	if(m_gsLabel)
	{
		auto gs_index = CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER);
		switch(gs_index)
		{
		default:
		case SettingsDialog::GS_HANDLERS::OPENGL:
			m_gsLabel->setText("OpenGL");
			break;
		case SettingsDialog::GS_HANDLERS::VULKAN:
			m_gsLabel->setText("Vulkan");
			break;
		}
	}
#endif

	m_scaleFactorLabel->setText(FormatResolutionScaleLabel());
}

void MainWindow::SetupBootableView()
{
	auto showEmu = [this]() {
		if(m_outputContainer)
		{
			ui->stackedWidget->setCurrentWidget(m_outputContainer);
		}
	};
	QBootablesView* bootablesView = ui->bootablesView;

	bootablesView->AddMsgLabel(m_msgLabel);

	QBootablesView::BootCallback bootGameCallback = [&, showEmu](const BootablesDb::Bootable& bootable) {
		try
		{
			switch(bootable.bootableType)
			{
			case BootableUtils::PS2_DISC:
				LoadCDROM(bootable.path);
				BootCDROM();
				break;
			case BootableUtils::PS2_ELF:
				BootElf(bootable.path);
				break;
			case BootableUtils::PS2_ARCADE:
				BootArcadeMachine(bootable.path);
				break;
			default:
				QMessageBox messageBox;
				QString invalid("Invalid File Format.");
				messageBox.critical(this, this->windowTitle(), invalid);
				messageBox.show();
				break;
			}
			showEmu();
		}
		catch(const std::exception& e)
		{
			QMessageBox messageBox;
			messageBox.critical(nullptr, "Error", e.what());
			messageBox.show();
		}
	};
	bootablesView->SetupActions(bootGameCallback);
}

void MainWindow::SetupDebugger()
{
#ifdef DEBUGGER_INCLUDED
	CDebugSupportSettings::GetInstance().Initialize(&CAppConfig::GetInstance());

	m_debugger = std::make_unique<QtDebugger>(*m_virtualMachine);
	m_frameDebugger = std::make_unique<QtFramedebugger>();

	{
		auto debugMenu = new QMenu(this);
		debugMenuUi = new Ui::DebugMenu();
		debugMenuUi->setupUi(debugMenu);
		ui->menuBar->insertMenu(ui->menuHelp->menuAction(), debugMenu);

		connect(debugMenuUi->actionShowDebugger, &QAction::triggered, this, std::bind(&MainWindow::ShowDebugger, this));
		connect(debugMenuUi->actionShowFrameDebugger, &QAction::triggered, this, std::bind(&MainWindow::ShowFrameDebugger, this));
		connect(debugMenuUi->actionDumpNextFrame, &QAction::triggered, this, std::bind(&MainWindow::DumpNextFrame, this));
		connect(debugMenuUi->actionGsDrawEnabled, &QAction::triggered, this, std::bind(&MainWindow::ToggleGsDraw, this));
	}

#if defined(__APPLE__)
	{
		auto debugDockMenu = new QMenu(this);
		debugDockMenuUi = new Ui::DebugDockMenu();
		debugDockMenuUi->setupUi(debugDockMenu);

		connect(debugDockMenuUi->actionShowMainWindow, &QAction::triggered, this, std::bind(&MainWindow::ShowMainWindow, this));
		connect(debugDockMenuUi->actionShowDebugger, &QAction::triggered, this, std::bind(&MainWindow::ShowDebugger, this));
		connect(debugDockMenuUi->actionShowFrameDebugger, &QAction::triggered, this, std::bind(&MainWindow::ShowFrameDebugger, this));

		debugDockMenu->setAsDockMenu();
	}
#endif //defined(__APPLE__)

#endif //DEBUGGER_INCLUDED
}
