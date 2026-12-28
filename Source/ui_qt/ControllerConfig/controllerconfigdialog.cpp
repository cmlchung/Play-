#include "controllerconfigdialog.h"
#include "ui_controllerconfigdialog.h"

#include <QRegularExpression>
#include <QLabel>
#include <QFile>
#include <QAbstractButton>
#include <QPushButton>
#include <QInputDialog>
#include <QShortcut>
#include <QMessageBox>
#include <QMenu>

#include "AppConfig.h"
#include "PreferenceDefs.h"
#include "PathUtils.h"
#include "inputbindingmodel.h"
#include "ControllerInfo.h"
#include "inputeventselectiondialog.h"
#include "QStringUtils.h"
#ifdef HAS_SDL3
#include "../InputProviderSDL.h"
#endif

#include "filesystem_def.h"
#include <iostream>
#include <cassert>

#define ANALOG_SENSITIVITY_MIN (0.75f)
#define ANALOG_SENSITIVITY_MAX (1.25f)
#define ANALOG_SENSITIVITY_SCALE (1000.f)

ControllerConfigDialog::ControllerConfigDialog(CInputBindingManager* inputBindingManager, CInputProviderQtKey* qtKeyInputProvider, CInputProviderQtMouse* qtMouseInputProvider, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::ControllerConfigDialog)
    , m_inputManager(inputBindingManager)
    , m_qtKeyInputProvider(qtKeyInputProvider)
    , m_qtMouseInputProvider(qtMouseInputProvider)
{
	ui->setupUi(this);

	m_padUiElements.push_back({ui->pad1TableView, ui->pad1AnalogSensitivitySlider, ui->pad1AnalogSensitivityValueLabel, ui->pad1hapticFeedbackComboBox});
	m_padUiElements.push_back({ui->pad2TableView, ui->pad2AnalogSensitivitySlider, ui->pad2AnalogSensitivityValueLabel, ui->pad2hapticFeedbackComboBox});
	m_padUiElements.push_back({ui->pad3TableView, ui->pad3AnalogSensitivitySlider, ui->pad3AnalogSensitivityValueLabel, ui->pad3hapticFeedbackComboBox});
	m_padUiElements.push_back({ui->pad4TableView, ui->pad4AnalogSensitivitySlider, ui->pad4AnalogSensitivityValueLabel, ui->pad4hapticFeedbackComboBox});

	for(uint32 padIndex = 0; padIndex < m_padUiElements.size(); padIndex++)
	{
		PrepareBindingsView(padIndex);

		const auto& uiElements = m_padUiElements[padIndex];

		uiElements.analogSensitivitySlider->setMinimum(ANALOG_SENSITIVITY_MIN * ANALOG_SENSITIVITY_SCALE);
		uiElements.analogSensitivitySlider->setMaximum(ANALOG_SENSITIVITY_MAX * ANALOG_SENSITIVITY_SCALE);
		uiElements.analogSensitivitySlider->setValue(m_inputManager->GetAnalogSensitivity(padIndex) * ANALOG_SENSITIVITY_SCALE);
		UpdateAnalogSensitivityValueLabel(padIndex);

		QShortcut* shortcut = new QShortcut(QKeySequence(Qt::Key_Delete), uiElements.bindingsView);
		connect(shortcut, SIGNAL(activated()), this, SLOT(bindingsViewDeleteItem()));

		QObject::connect(uiElements.analogSensitivitySlider, &QSlider::sliderMoved, this, [this, padIndex](int value) { analogSensitivityValueChanged(padIndex, value); });
		QObject::connect(uiElements.analogSensitivitySlider, &QSlider::valueChanged, this, [this, padIndex](int value) { analogSensitivityValueChanged(padIndex, value); });
		QObject::connect(uiElements.bindingsView, SIGNAL(doubleClicked(const QModelIndex&)), this, SLOT(bindingsViewDoubleClicked(const QModelIndex&)));

		QObject::connect(uiElements.hapticFeedbackComboBox, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged),
		                 [this, padIndex](int index) {
			                 m_hasUnsavedChanges = true;
			                 if(index <= 0 || static_cast<size_t>(index - 1) >= m_devices.size())
			                 {
				                 m_inputManager->SetMotorBinding(padIndex, {});
				                 return;
			                 }
			                 const auto& devInfo = m_devices[index - 1];
			                 auto targetBinding = BINDINGTARGET(devInfo.providerId, devInfo.deviceId, static_cast<uint32>(-1), BINDINGTARGET::KEYTYPE::MOTOR);
			                 m_inputManager->SetMotorBinding(padIndex, targetBinding);
			                 m_inputManager->GetMotorBinding(padIndex)->ProcessEvent(0, 1);
		                 });
	}
	RefreshHapticDevices();
	PrepareProfiles();
	m_hasUnsavedChanges = false;
}

ControllerConfigDialog::~ControllerConfigDialog()
{
	delete ui;
}

void ControllerConfigDialog::PrepareBindingsView(uint32 padIndex)
{
	CInputBindingModel* model = new CInputBindingModel(this, m_inputManager, padIndex);
	model->setHeaderData(0, Qt::Orientation::Horizontal, QVariant("Button"), Qt::DisplayRole);
	model->setHeaderData(1, Qt::Orientation::Horizontal, QVariant("Binding Type"), Qt::DisplayRole);
	model->setHeaderData(2, Qt::Orientation::Horizontal, QVariant("Binding Value"), Qt::DisplayRole);
	assert(padIndex < m_padUiElements.size());
	auto bindingsView = m_padUiElements[padIndex].bindingsView;
	bindingsView->setModel(model);
	bindingsView->horizontalHeader()->setStretchLastSection(true);
	bindingsView->resizeColumnsToContents();
}

void ControllerConfigDialog::PrepareProfiles()
{
	std::string activeProfile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_PROFILE);

	ui->comboBox->blockSignals(true);
	ui->comboBox->clear();

	auto path = CInputConfig::GetProfilePath();
	if(fs::is_directory(path))
	{
		for(auto& entry : fs::directory_iterator(path))
		{
			auto profileName = Framework::PathUtils::GetNativeStringFromPath(entry.path().stem());
			ui->comboBox->addItem(profileName.c_str());
		}
	}

	auto index = ui->comboBox->findText(activeProfile.c_str());
	if(index < 0 && !activeProfile.empty())
	{
		ui->comboBox->addItem(activeProfile.c_str());
		index = ui->comboBox->findText(activeProfile.c_str());
	}
	if(index >= 0)
		ui->comboBox->setCurrentIndex(index);
	ui->delProfileButton->setEnabled(ui->comboBox->count() > 1);
	ui->comboBox->blockSignals(false);
}

void ControllerConfigDialog::RefreshHapticDevices()
{
	m_devices = m_inputManager->GetDevices();
	for(uint32 padIndex = 0; padIndex < m_padUiElements.size(); ++padIndex)
	{
		const auto& uiElements = m_padUiElements[padIndex];
		auto* combo = uiElements.hapticFeedbackComboBox;
		combo->blockSignals(true);
		combo->clear();
		combo->addItem("Disabled");

		auto motorBinding = m_inputManager->GetMotorBinding(padIndex);
		int selectedIdx = 0;
		for(size_t index = 0; index < m_devices.size(); ++index)
		{
			const auto& devInfo = m_devices[index];
			combo->addItem(devInfo.name.c_str());
			if(!motorBinding) continue;

			auto targetBinding = BINDINGTARGET(devInfo.providerId, devInfo.deviceId, static_cast<uint32>(-1), BINDINGTARGET::KEYTYPE::MOTOR);
			if(motorBinding->GetBindingTarget() == targetBinding)
			{
				selectedIdx = static_cast<int>(index) + 1;
			}
		}
		combo->setCurrentIndex(selectedIdx);
		combo->blockSignals(false);
	}
}

void ControllerConfigDialog::UpdateAnalogSensitivityValueLabel(uint32 padIndex)
{
	assert(padIndex < m_padUiElements.size());
	float sensitivityValue = m_inputManager->GetAnalogSensitivity(padIndex);
	auto label = m_padUiElements[padIndex].analogSensitivityValueLabel;
	label->setText(QString("%1").arg(sensitivityValue, 0, 'f', 3));
}

void ControllerConfigDialog::on_buttonBox_clicked(QAbstractButton* button)
{
	if(button == ui->buttonBox->button(QDialogButtonBox::Ok))
	{
		m_inputManager->Save();
		CAppConfig::GetInstance().Save();
		m_hasUnsavedChanges = false;
	}
	else if(button == ui->buttonBox->button(QDialogButtonBox::Apply))
	{
		m_inputManager->Save();
		CAppConfig::GetInstance().Save();
		m_hasUnsavedChanges = false;
	}
	else if(button == ui->buttonBox->button(QDialogButtonBox::RestoreDefaults))
	{
		uint32 padIndex = ui->tabWidget->currentIndex();
		assert(padIndex < CInputBindingManager::MAX_PADS);
		AutoConfigureKeyboard(padIndex, m_inputManager);
		m_hasUnsavedChanges = true;
		RefreshHapticDevices();
		for(const auto& uiElements : m_padUiElements)
		{
			static_cast<CInputBindingModel*>(uiElements.bindingsView->model())->Refresh();
		}
	}
	else if(button == ui->buttonBox->button(QDialogButtonBox::Cancel))
	{
		m_inputManager->Reload();
		m_hasUnsavedChanges = false;
	}
}

void ControllerConfigDialog::bindingsViewDoubleClicked(const QModelIndex& index)
{
	uint32 padIndex = ui->tabWidget->currentIndex();
	assert(padIndex < CInputBindingManager::MAX_PADS);
	if(OpenBindConfigDialog(padIndex, index.row()) == QDialog::Accepted)
	{
		m_hasUnsavedChanges = true;
	}
	auto& bindingsView = m_padUiElements[padIndex].bindingsView;
	static_cast<CInputBindingModel*>(bindingsView->model())->RefreshRow(index);
}

void ControllerConfigDialog::bindingsViewDeleteItem()
{
	uint32 padIndex = ui->tabWidget->currentIndex();
	assert(padIndex < CInputBindingManager::MAX_PADS);
	auto& bindingsView = m_padUiElements[padIndex].bindingsView;
	QItemSelectionModel* selModel = bindingsView->selectionModel();
	auto selRows = selModel->selectedRows();
	if(selRows.empty())
	{
		return;
	}
	auto message = QString("Clear %1 binding(s)?").arg(selRows.size());
	auto result = QMessageBox::question(this, tr("Clear bindings"), message, QMessageBox::Ok, QMessageBox::Cancel);
	if(result == QMessageBox::Ok)
	{
		m_hasUnsavedChanges = true;
		for(const auto& selRow : selRows)
		{
			if(selRow.row() >= PS2::CControllerInfo::MAX_BUTTONS)
			{
				m_inputManager->ResetComboBinding(padIndex, CInputBindingModel::GetComboForRow(static_cast<uint32>(selRow.row() - PS2::CControllerInfo::MAX_BUTTONS)));
			}
			else
			{
				m_inputManager->ResetBinding(padIndex, CInputBindingModel::GetButtonForRow(static_cast<uint32>(selRow.row())));
			}
			static_cast<CInputBindingModel*>(bindingsView->model())->RefreshRow(selRow);
		}
	}
}

void ControllerConfigDialog::analogSensitivityValueChanged(uint32 padIndex, int value)
{
	float sensitivityValue = static_cast<float>(value) / ANALOG_SENSITIVITY_SCALE;
	assert(padIndex < CInputBindingManager::MAX_PADS);
	m_inputManager->SetAnalogSensitivity(padIndex, sensitivityValue);
	m_hasUnsavedChanges = true;
	UpdateAnalogSensitivityValueLabel(padIndex);
}

void ControllerConfigDialog::RefreshPadBindingsUi(uint32 padIndex)
{
	assert(padIndex < m_padUiElements.size());
	const auto& uiElements = m_padUiElements[padIndex];
	static_cast<CInputBindingModel*>(uiElements.bindingsView->model())->Refresh();
	RefreshHapticDevices();
}

void ControllerConfigDialog::on_ConfigAllButton_clicked()
{
	uint32 padIndex = ui->tabWidget->currentIndex();
	assert(padIndex < CInputBindingManager::MAX_PADS);
	for(uint32 buttonIndex = 0; buttonIndex < PS2::CControllerInfo::MAX_BUTTONS; ++buttonIndex)
	{
		if(!OpenBindConfigDialog(padIndex, buttonIndex))
		{
			break;
		}
		m_hasUnsavedChanges = true;
	}
}

void ControllerConfigDialog::on_autoMapButton_clicked()
{
	uint32 padIndex = ui->tabWidget->currentIndex();
	assert(padIndex < CInputBindingManager::MAX_PADS);

	QMenu menu(this);
#ifdef HAS_SDL3
	auto devices = m_inputManager->GetDevices();
	std::vector<DEVICEINFO> sdlDevices;
	for(const auto& dev : devices)
	{
		if(dev.providerId == CInputProviderSDL::PROVIDER_ID)
		{
			sdlDevices.push_back(dev);
		}
	}

	auto addPresetActions = [&](QMenu* targetMenu, uint32 deviceSlot) {
		QAction* gsdAction = targetMenu->addAction(tr("GSD Arcade Layout (Square=Beam, Triangle=Melee, Cross=Booster, Circle=Lock)"));
		connect(gsdAction, &QAction::triggered, this, [this, padIndex, deviceSlot]() {
			AutoConfigureGamepadGsd(padIndex, m_inputManager, deviceSlot);
			m_hasUnsavedChanges = true;
			RefreshPadBindingsUi(padIndex);
		});

		QAction* ps2Action = targetMenu->addAction(tr("Standard PS2 Layout"));
		connect(ps2Action, &QAction::triggered, this, [this, padIndex, deviceSlot]() {
			AutoConfigureGamepadPs2(padIndex, m_inputManager, deviceSlot);
			m_hasUnsavedChanges = true;
			RefreshPadBindingsUi(padIndex);
		});
	};

	if(sdlDevices.size() <= 1)
	{
		uint32 defaultSlot = sdlDevices.empty() ? padIndex : sdlDevices[0].deviceId[0];
		QString headerText = sdlDevices.empty()
		                         ? tr("Gamepad %1 (Plug-and-Play)").arg(defaultSlot + 1)
		                         : QString::fromStdString(sdlDevices[0].name);
		QAction* header = menu.addAction(headerText);
		header->setEnabled(false);
		addPresetActions(&menu, defaultSlot);
	}
	else
	{
		for(const auto& dev : sdlDevices)
		{
			QMenu* subMenu = menu.addMenu(QString::fromStdString(dev.name));
			addPresetActions(subMenu, dev.deviceId[0]);
		}
	}
	menu.addSeparator();
#endif

	QAction* kbAction = menu.addAction(tr("Keyboard Defaults"));
	connect(kbAction, &QAction::triggered, this, [this, padIndex]() {
		AutoConfigureKeyboard(padIndex, m_inputManager);
		m_hasUnsavedChanges = true;
		RefreshPadBindingsUi(padIndex);
	});

	menu.exec(ui->autoMapButton->mapToGlobal(QPoint(0, ui->autoMapButton->height())));
}

void ControllerConfigDialog::AutoConfigureKeyboard(uint32 padIndex, CInputBindingManager* bindingManager)
{
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::START, CInputProviderQtKey::MakeBindingTarget(Qt::Key_Return));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::SELECT, CInputProviderQtKey::MakeBindingTarget(Qt::Key_Backspace));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::DPAD_LEFT, CInputProviderQtKey::MakeBindingTarget(Qt::Key_A));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::DPAD_RIGHT, CInputProviderQtKey::MakeBindingTarget(Qt::Key_D));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::DPAD_UP, CInputProviderQtKey::MakeBindingTarget(Qt::Key_W));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::DPAD_DOWN, CInputProviderQtKey::MakeBindingTarget(Qt::Key_S));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::SQUARE, CInputProviderQtKey::MakeBindingTarget(Qt::Key_J));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::CROSS, CInputProviderQtKey::MakeBindingTarget(Qt::Key_U));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::TRIANGLE, CInputProviderQtKey::MakeBindingTarget(Qt::Key_O));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::CIRCLE, CInputProviderQtKey::MakeBindingTarget(Qt::Key_I));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::L1, CInputProviderQtKey::MakeBindingTarget(Qt::Key_1));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::L2, CInputProviderQtKey::MakeBindingTarget(Qt::Key_2));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::L3, CInputProviderQtKey::MakeBindingTarget(Qt::Key_3));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::R1, CInputProviderQtKey::MakeBindingTarget(Qt::Key_8));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::R2, CInputProviderQtKey::MakeBindingTarget(Qt::Key_9));
	bindingManager->SetSimpleBinding(padIndex, PS2::CControllerInfo::R3, CInputProviderQtKey::MakeBindingTarget(Qt::Key_0));

	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::ANALOG_LEFT_X);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::ANALOG_LEFT_Y);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::ANALOG_RIGHT_X);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::ANALOG_RIGHT_Y);

	for(uint32 comboIndex = 0; comboIndex < CInputBindingManager::MAX_COMBO_BUTTONS; ++comboIndex)
	{
		bindingManager->ResetComboBinding(padIndex, comboIndex);
	}
	bindingManager->SetMotorBinding(padIndex, {});
}

#ifdef HAS_SDL3
void ControllerConfigDialog::AutoConfigureGamepadGsd(uint32 padIndex, CInputBindingManager* bindingManager, uint32 deviceSlot)
{
	using K = CInputProviderSDL::KEYID;
	auto bind = [&](PS2::CControllerInfo::BUTTON btn, K key) {
		bindingManager->SetSimpleBinding(padIndex, btn, CInputProviderSDL::MakeBindingTarget(deviceSlot, key));
	};

	bind(PS2::CControllerInfo::START, K::KEYID_START);
	bind(PS2::CControllerInfo::SELECT, K::KEYID_BACK);
	bind(PS2::CControllerInfo::DPAD_UP, K::KEYID_DPAD_UP);
	bind(PS2::CControllerInfo::DPAD_DOWN, K::KEYID_DPAD_DOWN);
	bind(PS2::CControllerInfo::DPAD_LEFT, K::KEYID_DPAD_LEFT);
	bind(PS2::CControllerInfo::DPAD_RIGHT, K::KEYID_DPAD_RIGHT);

	// GSD Arcade mapping (JVS: CROSS=Beam, CIRCLE=Melee, TRIANGLE=Booster, SQUARE=Lock):
	//   Square/X   -> Beam (CROSS)
	//   Triangle/Y -> Melee (CIRCLE)
	//   Cross/A    -> Booster (TRIANGLE)
	//   Circle/B   -> Target Lock (SQUARE)
	bind(PS2::CControllerInfo::CROSS, K::KEYID_WEST);
	bind(PS2::CControllerInfo::CIRCLE, K::KEYID_NORTH);
	bind(PS2::CControllerInfo::TRIANGLE, K::KEYID_SOUTH);
	bind(PS2::CControllerInfo::SQUARE, K::KEYID_EAST);

	bind(PS2::CControllerInfo::L1, K::KEYID_LSHOULDER);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::L2);
	bind(PS2::CControllerInfo::L3, K::KEYID_LTHUMB);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::R1);
	bindingManager->ResetBinding(padIndex, PS2::CControllerInfo::R2);
	bind(PS2::CControllerInfo::R3, K::KEYID_RTHUMB);

	bind(PS2::CControllerInfo::ANALOG_LEFT_X, K::KEYID_LTHUMB_X);
	bind(PS2::CControllerInfo::ANALOG_LEFT_Y, K::KEYID_LTHUMB_Y);
	bind(PS2::CControllerInfo::ANALOG_RIGHT_X, K::KEYID_RTHUMB_X);
	bind(PS2::CControllerInfo::ANALOG_RIGHT_Y, K::KEYID_RTHUMB_Y);

	for(uint32 comboIndex = 0; comboIndex < CInputBindingManager::MAX_COMBO_BUTTONS; ++comboIndex)
	{
		bindingManager->ResetComboBinding(padIndex, comboIndex);
	}
	// Combos matching Play! GSD Android:
	//   R1/RB -> Beam + Melee   (CROSS + CIRCLE)
	//   R2/RT -> Melee + Booster (TRIANGLE + CIRCLE)
	//   L2/LT -> Beam + Booster  (CROSS + TRIANGLE)
	bindingManager->SetComboSimpleBinding(padIndex, CInputBindingManager::COMBO_CROSS_CIRCLE,
	                                      CInputProviderSDL::MakeBindingTarget(deviceSlot, K::KEYID_RSHOULDER));
	bindingManager->SetComboSimpleBinding(padIndex, CInputBindingManager::COMBO_TRIANGLE_CIRCLE,
	                                      CInputProviderSDL::MakeBindingTarget(deviceSlot, K::KEYID_RTRIGGER));
	bindingManager->SetComboSimpleBinding(padIndex, CInputBindingManager::COMBO_CROSS_TRIANGLE,
	                                      CInputProviderSDL::MakeBindingTarget(deviceSlot, K::KEYID_LTRIGGER));

	bindingManager->SetMotorBinding(padIndex, CInputProviderSDL::MakeMotorTarget(deviceSlot));
}

void ControllerConfigDialog::AutoConfigureGamepadPs2(uint32 padIndex, CInputBindingManager* bindingManager, uint32 deviceSlot)
{
	using K = CInputProviderSDL::KEYID;
	auto bind = [&](PS2::CControllerInfo::BUTTON btn, K key) {
		bindingManager->SetSimpleBinding(padIndex, btn, CInputProviderSDL::MakeBindingTarget(deviceSlot, key));
	};

	bind(PS2::CControllerInfo::START, K::KEYID_START);
	bind(PS2::CControllerInfo::SELECT, K::KEYID_BACK);
	bind(PS2::CControllerInfo::DPAD_UP, K::KEYID_DPAD_UP);
	bind(PS2::CControllerInfo::DPAD_DOWN, K::KEYID_DPAD_DOWN);
	bind(PS2::CControllerInfo::DPAD_LEFT, K::KEYID_DPAD_LEFT);
	bind(PS2::CControllerInfo::DPAD_RIGHT, K::KEYID_DPAD_RIGHT);

	bind(PS2::CControllerInfo::CROSS, K::KEYID_SOUTH);
	bind(PS2::CControllerInfo::CIRCLE, K::KEYID_EAST);
	bind(PS2::CControllerInfo::SQUARE, K::KEYID_WEST);
	bind(PS2::CControllerInfo::TRIANGLE, K::KEYID_NORTH);

	bind(PS2::CControllerInfo::L1, K::KEYID_LSHOULDER);
	bind(PS2::CControllerInfo::L2, K::KEYID_LTRIGGER);
	bind(PS2::CControllerInfo::L3, K::KEYID_LTHUMB);
	bind(PS2::CControllerInfo::R1, K::KEYID_RSHOULDER);
	bind(PS2::CControllerInfo::R2, K::KEYID_RTRIGGER);
	bind(PS2::CControllerInfo::R3, K::KEYID_RTHUMB);

	bind(PS2::CControllerInfo::ANALOG_LEFT_X, K::KEYID_LTHUMB_X);
	bind(PS2::CControllerInfo::ANALOG_LEFT_Y, K::KEYID_LTHUMB_Y);
	bind(PS2::CControllerInfo::ANALOG_RIGHT_X, K::KEYID_RTHUMB_X);
	bind(PS2::CControllerInfo::ANALOG_RIGHT_Y, K::KEYID_RTHUMB_Y);

	for(uint32 comboIndex = 0; comboIndex < CInputBindingManager::MAX_COMBO_BUTTONS; ++comboIndex)
	{
		bindingManager->ResetComboBinding(padIndex, comboIndex);
	}

	bindingManager->SetMotorBinding(padIndex, CInputProviderSDL::MakeMotorTarget(deviceSlot));
}

void ControllerConfigDialog::HandleGamepadConnectionChange(bool hasGamepad, const std::string& gamepadName)
{
	static constexpr const char* kDefaultProfile = "default";
	static constexpr const char* kLegacyControllerProfile = "Controller";

	if(!m_hasUnsavedChanges)
	{
		std::string activeProfile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_PROFILE);
		std::string lastAutoProfile = CAppConfig::GetInstance().GetPreferenceString(PREF_INPUT_PAD1_AUTO_GAMEPAD_PROFILE);
		const uint32 keyboardProviderId = m_qtKeyInputProvider ? m_qtKeyInputProvider->GetId() : 0;

		if(hasGamepad)
		{
			const std::string controllerProfile = CInputProviderSDL::SanitizeProfileName(gamepadName);
			const bool isKeyboardDefault =
			    (activeProfile == kDefaultProfile) &&
			    (!m_inputManager->HasBindings() || m_inputManager->UsesOnlyProvider(0, keyboardProviderId));
			const bool isOtherAutoProfile =
			    (activeProfile != controllerProfile) &&
			    ((!lastAutoProfile.empty() && activeProfile == lastAutoProfile) || activeProfile == kLegacyControllerProfile);

			if(isKeyboardDefault || isOtherAutoProfile)
			{
				if(isKeyboardDefault && (!fs::exists(CInputConfig::GetProfile(kDefaultProfile)) || !m_inputManager->HasBindings()))
				{
					AutoConfigureKeyboard(0, m_inputManager);
					m_inputManager->Save();
				}
				const bool hadControllerProfile = fs::exists(CInputConfig::GetProfile(controllerProfile));
				m_inputManager->Load(controllerProfile.c_str());
				if(!hadControllerProfile || !m_inputManager->HasBindings())
				{
					AutoConfigureGamepadGsd(0, m_inputManager, 0);
					m_inputManager->Save();
				}
				CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_PROFILE, controllerProfile.c_str());
				CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_AUTO_GAMEPAD_PROFILE, controllerProfile.c_str());
				PrepareProfiles();
			}
		}
		else if((!lastAutoProfile.empty() && activeProfile == lastAutoProfile) || activeProfile == kLegacyControllerProfile)
		{
			m_inputManager->Load(kDefaultProfile);
			if(!m_inputManager->HasBindings())
			{
				AutoConfigureKeyboard(0, m_inputManager);
			}
			CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_PROFILE, kDefaultProfile);
			PrepareProfiles();
		}
	}

	RefreshHapticDevices();
	for(uint32 padIndex = 0; padIndex < m_padUiElements.size(); ++padIndex)
	{
		const auto& uiElements = m_padUiElements[padIndex];
		static_cast<CInputBindingModel*>(uiElements.bindingsView->model())->Refresh();
		uiElements.analogSensitivitySlider->blockSignals(true);
		uiElements.analogSensitivitySlider->setValue(m_inputManager->GetAnalogSensitivity(padIndex) * ANALOG_SENSITIVITY_SCALE);
		uiElements.analogSensitivitySlider->blockSignals(false);
		UpdateAnalogSensitivityValueLabel(padIndex);
	}
}
#endif

int ControllerConfigDialog::OpenBindConfigDialog(uint32 padIndex, uint32 buttonIndex)
{
	InputEventSelectionDialog IESD(this);
	if(buttonIndex >= PS2::CControllerInfo::MAX_BUTTONS)
	{
		uint32 comboIndex = CInputBindingModel::GetComboForRow(buttonIndex - PS2::CControllerInfo::MAX_BUTTONS);
		const auto& comboInfo = CInputBindingManager::GetComboButtonInfo(comboIndex);
		IESD.SetupCombo(comboInfo.displayName, m_inputManager, m_qtKeyInputProvider, m_qtMouseInputProvider, padIndex, comboIndex);
	}
	else
	{
		auto button = CInputBindingModel::GetButtonForRow(buttonIndex);
		std::string buttonName = CInputBindingModel::GetButtonDisplayName(button);
		IESD.Setup(buttonName.c_str(), m_inputManager, m_qtKeyInputProvider, m_qtMouseInputProvider, padIndex, button);
	}
	auto res = IESD.exec();
	return res;
}

void ControllerConfigDialog::on_comboBox_currentIndexChanged(int index)
{
	ui->delProfileButton->setEnabled(ui->comboBox->count() > 1);

	auto profile = ui->comboBox->itemText(index).toStdString();
	m_inputManager->Save();
	m_inputManager->Load(profile.c_str());
	CAppConfig::GetInstance().SetPreferenceString(PREF_INPUT_PAD1_PROFILE, profile.c_str());

	for(int padIndex = 0; padIndex < m_padUiElements.size(); padIndex++)
	{
		const auto& uiElements = m_padUiElements[padIndex];
		static_cast<CInputBindingModel*>(uiElements.bindingsView->model())->Refresh();
		uiElements.analogSensitivitySlider->blockSignals(true);
		uiElements.analogSensitivitySlider->setValue(m_inputManager->GetAnalogSensitivity(padIndex) * ANALOG_SENSITIVITY_SCALE);
		uiElements.analogSensitivitySlider->blockSignals(false);
		UpdateAnalogSensitivityValueLabel(padIndex);
	}
	RefreshHapticDevices();
	m_hasUnsavedChanges = false;
}

void ControllerConfigDialog::on_addProfileButton_clicked()
{
	std::string profile_name;
	while(profile_name.empty())
	{
		bool ok_pressed = false;
		QString name = QInputDialog::getText(this, tr("Enter Profile Name"), tr("Only letters, numbers and dash characters allowed.\nProfile name:"),
		                                     QLineEdit::Normal, "", &ok_pressed);

		if(!ok_pressed)
			return;

		if(!name.isEmpty() && CInputConfig::IsValidProfileName(name.toStdString()))
			profile_name = name.toStdString();
	}

	{
		auto profile_path = CInputConfig::GetProfile(profile_name);
		if(!fs::exists(profile_path))
		{
			ui->comboBox->addItem(profile_name.c_str());
		}

		auto index = ui->comboBox->findText(profile_name.c_str());
		if(index >= 0)
			ui->comboBox->setCurrentIndex(index);

		//Set some defaults
		AutoConfigureKeyboard(0, m_inputManager);
	}
}

void ControllerConfigDialog::on_delProfileButton_clicked()
{
	auto name = ui->comboBox->currentText();
	std::string profile_name = name.toStdString();
	{
		auto profile_path = CInputConfig::GetProfile(profile_name);
		if(fs::exists(profile_path))
		{
			int index = ui->comboBox->currentIndex();
			ui->comboBox->removeItem(index);
			fs::remove(profile_path);
		}
	}
}
