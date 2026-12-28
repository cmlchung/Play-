#pragma once

#include <QDialog>
#include <QtWidgets/QListWidget>

#include "AppConfig.h"

class CPS2VM;

namespace Ui
{
	class SettingsDialog;
}

class SettingsDialog : public QDialog
{
	Q_OBJECT

public:
	enum GS_HANDLERS
	{
		OPENGL,
#ifdef HAS_GSH_VULKAN
		VULKAN,
#endif
		MAX_HANDLER
	};

	explicit SettingsDialog(QWidget* parent = nullptr, CPS2VM* virtualMachine = nullptr);
	~SettingsDialog();
	void LoadPreferences();

private slots:
	void changePage(QListWidgetItem* current, QListWidgetItem* previous);

	//General Page
	void on_comboBox_system_language_currentIndexChanged(int index);
	void on_checkBox_limitFrameRate_clicked(bool checked);
	void on_checkBox_showEECPUUsage_clicked(bool checked);
	void on_button_browseArcadeRomsDir_clicked();
	void on_checkBox_enableArcadeIOServer_clicked(bool checked);
	void on_lineEdit_arcadeIOServerPort_textChanged(const QString& value);
	void on_lineEdit_arcadeEthernetPort_textChanged(const QString& value);
	void on_lineEdit_arcadeEthernetTarget_textChanged(const QString& value);

	//Video Page
	void on_checkBox_widescreenOutput_clicked(bool checked);
	void on_checkBox_enable_gs_ram_reads_clicked(bool checked);
	void on_checkBox_force_bilinear_filtering_clicked(bool checked);
	void on_comboBox_gs_selection_currentIndexChanged(int index);
	void on_comboBox_vulkan_device_currentIndexChanged(int index);
	void on_comboBox_vulkan_present_mode_currentIndexChanged(int index);
	void on_comboBox_postprocess_mode_currentIndexChanged(int index);
	void on_checkBox_visual_enhancement_clicked(bool checked);
	void on_checkBox_hd_textures_clicked(bool checked);
	void on_button_vulkanDeviceInfo_clicked();
	void on_comboBox_presentation_mode_currentIndexChanged(int index);
	void on_comboBox_res_multiplyer_currentIndexChanged(int index);

	//Audio Page
	void on_checkBox_enable_audio_clicked(bool checked);
	void on_checkBox_mute_focus_lost_clicked(bool checked);
	void on_horizontalSlider_audio_volume_valueChanged(int value);
	void on_comboBox_audio_latency_currentIndexChanged(int index);
	void on_comboBox_audio_device_currentIndexChanged(int index);

private:
	Ui::SettingsDialog* ui;
	CPS2VM* m_virtualMachine = nullptr;
};
