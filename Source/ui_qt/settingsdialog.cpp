#include "settingsdialog.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <QFileDialog>
#include <QMessageBox>
#include "ui_settingsdialog.h"
#include "PS2VM.h"
#include "PS2VM_Preferences.h"
#include "PreferenceDefs.h"
#include "../gs/GSH_OpenGL/GSH_OpenGL.h"
#include "QStringUtils.h"

#ifdef HAS_SDL3_AUDIO
#include "sound/SH_SDL3/SH_SDL3.h"
#endif

#ifdef HAS_GSH_VULKAN
#include "gs/GSH_Vulkan/GSH_VulkanDeviceInfo.h"
Q_DECLARE_METATYPE(GSH_Vulkan::VULKAN_DEVICE);
#endif

SettingsDialog::SettingsDialog(QWidget* parent, CPS2VM* virtualMachine)
    : QDialog(parent)
    , ui(new Ui::SettingsDialog)
    , m_virtualMachine(virtualMachine)
{
	ui->setupUi(this);

	//Not needed, as it can be set in the ui editor, but left for ease of ui edit.
	ui->stackedWidget->setCurrentIndex(0);
	ui->checkBox_limitFrameRate->hide();

	ui->lineEdit_arcadeIOServerPort->setValidator(new QIntValidator(0, 65535, this));

	// this assert is to ensure no one adds an item to the combobox through qt creator by accident
	assert(ui->comboBox_gs_selection->count() == 0);
	assert(ui->comboBox_vulkan_device->count() == 0);

	ui->comboBox_gs_selection->blockSignals(true);
	ui->comboBox_vulkan_device->blockSignals(true);

	ui->comboBox_gs_selection->insertItem(SettingsDialog::GS_HANDLERS::OPENGL, "OpenGL");
#ifdef HAS_GSH_VULKAN
	auto devices = GSH_Vulkan::CDeviceInfo::GetInstance().GetAvailableDevices();
	if(!devices.empty())
	{
		ui->comboBox_gs_selection->insertItem(SettingsDialog::GS_HANDLERS::VULKAN, "Vulkan");
		auto selectedDevice = GSH_Vulkan::CDeviceInfo::GetInstance().GetSelectedDevice();
		for(const auto& device : devices)
		{
			ui->comboBox_vulkan_device->addItem(QString::fromUtf8(device.deviceName.c_str()), QVariant::fromValue(device));
			if(
			    (selectedDevice.deviceId == device.deviceId) &&
			    (selectedDevice.vendorId == device.vendorId))
			{
				auto selectedIndex = ui->comboBox_vulkan_device->count() - 1;
				ui->comboBox_vulkan_device->setCurrentIndex(selectedIndex);
			}
		}
	}
#else
	ui->button_vulkanDeviceInfo->hide();
#endif
	if(ui->comboBox_gs_selection->count() <= 1)
	{
		ui->gs_option_widget->hide();
	}

	ui->comboBox_vulkan_device->blockSignals(false);
	ui->comboBox_gs_selection->blockSignals(false);

	ui->comboBox_audio_device->blockSignals(true);
#ifdef HAS_SDL3_AUDIO
	ui->comboBox_audio_device->addItem(tr("System Default"), QString());
	const QString savedAudioDevice = QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_AUDIO_OUTPUT_DEVICE));
	bool savedDeviceFound = savedAudioDevice.isEmpty();
	for(const auto& deviceName : CSH_SDL3::GetPlaybackDevices())
	{
		const QString qName = QString::fromUtf8(deviceName.c_str());
		ui->comboBox_audio_device->addItem(qName, qName);
		if(qName == savedAudioDevice)
		{
			savedDeviceFound = true;
		}
	}
	if(!savedDeviceFound)
	{
		ui->comboBox_audio_device->addItem(savedAudioDevice + tr(" (Unavailable)"), savedAudioDevice);
	}
#else
	ui->audio_device_widget->hide();
#endif
	ui->comboBox_audio_device->blockSignals(false);

	LoadPreferences();
	connect(ui->listWidget, &QListWidget::currentItemChanged, this, &SettingsDialog::changePage);
}

SettingsDialog::~SettingsDialog()
{
	CAppConfig::GetInstance().Save();
	delete ui;
}

void SettingsDialog::changePage(QListWidgetItem* current, QListWidgetItem* previous)
{
	if(!current)
		current = previous;

	ui->stackedWidget->setCurrentIndex(ui->listWidget->row(current));
}

void SettingsDialog::LoadPreferences()
{
	ui->comboBox_system_language->setCurrentIndex(CAppConfig::GetInstance().GetPreferenceInteger(PREF_SYSTEM_LANGUAGE));
	ui->checkBox_limitFrameRate->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_PS2_LIMIT_FRAMERATE));
	ui->checkBox_showEECPUUsage->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_UI_SHOWEECPUUSAGE));
	ui->edit_arcadeRoms_dir->setText(PathToQString(CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY)));
	ui->checkBox_enableArcadeIOServer->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_PS2_ARCADE_IO_SERVER_ENABLED));
	ui->lineEdit_arcadeIOServerPort->setText(QString::number(CAppConfig::GetInstance().GetPreferenceInteger(PREF_PS2_ARCADE_IO_SERVER_PORT)));
	int arcadeEthernetPort = CAppConfig::GetInstance().GetPreferenceInteger(PREF_PS2_ARCADE_ETHERNET_PORT);
	ui->lineEdit_arcadeEthernetPort->setText(arcadeEthernetPort > 0 ? QString::number(arcadeEthernetPort) : QString());
	ui->lineEdit_arcadeEthernetTarget->setText(QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET)));

	static constexpr int s_resolutionFactors[] = {1, 125, 150, 2, 3, 4, 8};
	int factor = CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR);
	int factor_index = 0;
	for(int i = 0; i < static_cast<int>(sizeof(s_resolutionFactors) / sizeof(s_resolutionFactors[0])); i++)
	{
		if(s_resolutionFactors[i] == factor)
		{
			factor_index = i;
			break;
		}
	}
	if(factor > 8 && factor != 125 && factor != 150)
	{
		factor_index = 6; // clamp legacy 16x -> 8x
	}
	ui->comboBox_res_multiplyer->setCurrentIndex(factor_index);
	ui->checkBox_widescreenOutput->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_WIDESCREEN));
	ui->checkBox_enable_gs_ram_reads->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_GS_RAM_READS_ENABLED));
	ui->checkBox_force_bilinear_filtering->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSH_OPENGL_FORCEBILINEARTEXTURES));
	ui->comboBox_gs_selection->setCurrentIndex(CAppConfig::GetInstance().GetPreferenceInteger(PREF_VIDEO_GS_HANDLER));
	ui->comboBox_vulkan_present_mode->setCurrentIndex(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_VULKAN_PRESENT_MODE));
	ui->comboBox_postprocess_mode->setCurrentIndex(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_POSTPROCESS_MODE));
	ui->checkBox_visual_enhancement->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_VISUAL_ENHANCEMENT));
	ui->checkBox_hd_textures->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_HD_TEXTURES));

	ui->checkBox_enable_audio->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREFERENCE_AUDIO_ENABLEOUTPUT));
	ui->checkBox_mute_focus_lost->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_AUDIO_MUTEWHENFOCUSLOST));

	const int audioVolume = std::clamp<int>(CAppConfig::GetInstance().GetPreferenceInteger(PREF_AUDIO_VOLUME), 0, 100);
	ui->horizontalSlider_audio_volume->blockSignals(true);
	ui->horizontalSlider_audio_volume->setValue(audioVolume);
	ui->horizontalSlider_audio_volume->blockSignals(false);
	ui->label_audio_volume_value->setText(QString("%1%").arg(audioVolume));

	const int audioLatency = std::clamp<int>(CAppConfig::GetInstance().GetPreferenceInteger(PREF_AUDIO_LATENCY), 0, 2);
	ui->comboBox_audio_latency->blockSignals(true);
	ui->comboBox_audio_latency->setCurrentIndex(audioLatency);
	ui->comboBox_audio_latency->blockSignals(false);

#ifdef HAS_SDL3_AUDIO
	const QString savedAudioDevice = QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_AUDIO_OUTPUT_DEVICE));
	int audioDeviceIndex = 0;
	for(int i = 0; i < ui->comboBox_audio_device->count(); i++)
	{
		if(ui->comboBox_audio_device->itemData(i).toString() == savedAudioDevice)
		{
			audioDeviceIndex = i;
			break;
		}
	}
	ui->comboBox_audio_device->blockSignals(true);
	ui->comboBox_audio_device->setCurrentIndex(audioDeviceIndex);
	ui->comboBox_audio_device->blockSignals(false);
#endif

	ui->comboBox_presentation_mode->setCurrentIndex(CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_PRESENTATION_MODE));
}

//General Page ---------------------------------

void SettingsDialog::on_comboBox_system_language_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_SYSTEM_LANGUAGE, index);
}

void SettingsDialog::on_checkBox_limitFrameRate_clicked(bool checked)
{
	(void)checked;
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_PS2_LIMIT_FRAMERATE, true);
}

void SettingsDialog::on_checkBox_showEECPUUsage_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_UI_SHOWEECPUUSAGE, checked);
}

void SettingsDialog::on_button_browseArcadeRomsDir_clicked()
{
	auto prevDir = PathToQString(CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY));
	auto newDir = QFileDialog::getExistingDirectory(this, tr("Select Arcade ROMs Directory"), prevDir,
	                                                QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
	if(newDir.isEmpty())
	{
		return;
	}
	CAppConfig::GetInstance().SetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY, QStringToPath(newDir));
	ui->edit_arcadeRoms_dir->setText(newDir);
}

void SettingsDialog::on_checkBox_enableArcadeIOServer_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_PS2_ARCADE_IO_SERVER_ENABLED, checked);
}

void SettingsDialog::on_lineEdit_arcadeIOServerPort_textChanged(const QString& value)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_PS2_ARCADE_IO_SERVER_PORT, value.toInt());
}

void SettingsDialog::on_lineEdit_arcadeEthernetPort_textChanged(const QString& value)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_PS2_ARCADE_ETHERNET_PORT, value.trimmed().toInt());
}

void SettingsDialog::on_lineEdit_arcadeEthernetTarget_textChanged(const QString& value)
{
	CAppConfig::GetInstance().SetPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET, value.trimmed().toUtf8().constData());
}

//Video Page ---------------------------------

void SettingsDialog::on_checkBox_widescreenOutput_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_CGSHANDLER_WIDESCREEN, checked);
}

void SettingsDialog::on_checkBox_enable_gs_ram_reads_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_CGSHANDLER_GS_RAM_READS_ENABLED, checked);
}

void SettingsDialog::on_checkBox_force_bilinear_filtering_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_CGSH_OPENGL_FORCEBILINEARTEXTURES, checked);
}

void SettingsDialog::on_comboBox_gs_selection_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_VIDEO_GS_HANDLER, index);
}

void SettingsDialog::on_comboBox_vulkan_device_currentIndexChanged(int index)
{
#if HAS_GSH_VULKAN
	auto deviceVariant = ui->comboBox_vulkan_device->itemData(index);
	auto device = deviceVariant.value<GSH_Vulkan::VULKAN_DEVICE>();
	GSH_Vulkan::CDeviceInfo::GetInstance().SetSelectedDevice(device);
#endif
}

void SettingsDialog::on_comboBox_vulkan_present_mode_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_CGSHANDLER_VULKAN_PRESENT_MODE, index);
}

void SettingsDialog::on_comboBox_postprocess_mode_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_CGSHANDLER_POSTPROCESS_MODE, index);
}

void SettingsDialog::on_checkBox_visual_enhancement_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_CGSHANDLER_VISUAL_ENHANCEMENT, checked);
}

void SettingsDialog::on_checkBox_hd_textures_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_CGSHANDLER_HD_TEXTURES, checked);
}

void SettingsDialog::on_button_vulkanDeviceInfo_clicked()
{
#if HAS_GSH_VULKAN
	auto log = GSH_Vulkan::CDeviceInfo::GetInstance().GetLog();
	QMessageBox::information(this, "Vulkan Device Info", log.c_str());
#endif
}

void SettingsDialog::on_comboBox_presentation_mode_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_CGSHANDLER_PRESENTATION_MODE, index);
}

void SettingsDialog::on_comboBox_res_multiplyer_currentIndexChanged(int index)
{
	static constexpr int s_resolutionFactors[] = {1, 125, 150, 2, 3, 4, 8};
	constexpr int count = static_cast<int>(sizeof(s_resolutionFactors) / sizeof(s_resolutionFactors[0]));
	if(index < 0 || index >= count) index = 0;
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR, s_resolutionFactors[index]);
}

//Audio Page ---------------------------------

void SettingsDialog::on_checkBox_enable_audio_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREFERENCE_AUDIO_ENABLEOUTPUT, checked);
}

void SettingsDialog::on_checkBox_mute_focus_lost_clicked(bool checked)
{
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_AUDIO_MUTEWHENFOCUSLOST, checked);
}

void SettingsDialog::on_horizontalSlider_audio_volume_valueChanged(int value)
{
	value = std::clamp<int>(value, 0, 100);
	ui->label_audio_volume_value->setText(QString("%1%").arg(value));
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_AUDIO_VOLUME, value);
	if(m_virtualMachine)
	{
		m_virtualMachine->SetAudioVolume(value);
	}
}

void SettingsDialog::on_comboBox_audio_latency_currentIndexChanged(int index)
{
	CAppConfig::GetInstance().SetPreferenceInteger(PREF_AUDIO_LATENCY, std::clamp<int>(index, 0, 2));
}

void SettingsDialog::on_comboBox_audio_device_currentIndexChanged(int index)
{
	const QString deviceName = ui->comboBox_audio_device->itemData(index).toString();
	CAppConfig::GetInstance().SetPreferenceString(PREF_AUDIO_OUTPUT_DEVICE, deviceName.toUtf8().constData());
}
