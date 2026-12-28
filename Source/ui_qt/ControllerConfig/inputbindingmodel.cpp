#include "inputbindingmodel.h"
#include "ControllerInfo.h"
#include "../input/InputBindingManager.h"

#define CONFIG_PREFIX ("input")
#define CONFIG_BINDING_TYPE ("bindingtype")

CInputBindingModel::CInputBindingModel(QObject* parent, CInputBindingManager* inputManager, uint32 padIndex)
    : QAbstractTableModel(parent)
    , m_inputManager(inputManager)
    , m_padIndex(padIndex)
{
}

int CInputBindingModel::rowCount(const QModelIndex& /*parent*/) const
{
	return PS2::CControllerInfo::MAX_BUTTONS + CInputBindingManager::MAX_COMBO_BUTTONS;
}

int CInputBindingModel::columnCount(const QModelIndex& /*parent*/) const
{
	return 3;
}

PS2::CControllerInfo::BUTTON CInputBindingModel::GetButtonForRow(uint32 row)
{
	switch(row)
	{
	case PS2::CControllerInfo::SQUARE:
		return PS2::CControllerInfo::CROSS;
	case PS2::CControllerInfo::TRIANGLE:
		return PS2::CControllerInfo::CIRCLE;
	case PS2::CControllerInfo::CIRCLE:
		return PS2::CControllerInfo::TRIANGLE;
	case PS2::CControllerInfo::CROSS:
		return PS2::CControllerInfo::SQUARE;
	default:
		return static_cast<PS2::CControllerInfo::BUTTON>(row);
	}
}

uint32 CInputBindingModel::GetComboForRow(uint32 comboRow)
{
	static constexpr uint32 kComboOrder[CInputBindingManager::MAX_COMBO_BUTTONS] = {
		CInputBindingManager::COMBO_CROSS_CIRCLE,           // BUTTON_1 + BUTTON_2
		CInputBindingManager::COMBO_CROSS_TRIANGLE,         // BUTTON_1 + BUTTON_3
		CInputBindingManager::COMBO_SQUARE_CROSS,           // BUTTON_1 + BUTTON_4
		CInputBindingManager::COMBO_TRIANGLE_CIRCLE,        // BUTTON_2 + BUTTON_3
		CInputBindingManager::COMBO_SQUARE_CIRCLE,          // BUTTON_2 + BUTTON_4
		CInputBindingManager::COMBO_SQUARE_TRIANGLE,        // BUTTON_3 + BUTTON_4
		CInputBindingManager::COMBO_CROSS_TRIANGLE_CIRCLE,  // BUTTON_1 + BUTTON_2 + BUTTON_3
		CInputBindingManager::COMBO_SQUARE_CROSS_CIRCLE,    // BUTTON_1 + BUTTON_2 + BUTTON_4
		CInputBindingManager::COMBO_SQUARE_CROSS_TRIANGLE,  // BUTTON_1 + BUTTON_3 + BUTTON_4
		CInputBindingManager::COMBO_SQUARE_TRIANGLE_CIRCLE, // BUTTON_2 + BUTTON_3 + BUTTON_4
	};
	return (comboRow < CInputBindingManager::MAX_COMBO_BUTTONS) ? kComboOrder[comboRow] : comboRow;
}

std::string CInputBindingModel::GetButtonDisplayName(PS2::CControllerInfo::BUTTON button)
{
	switch(button)
	{
	case PS2::CControllerInfo::CROSS:
		return "BUTTON_1";
	case PS2::CControllerInfo::CIRCLE:
		return "BUTTON_2";
	case PS2::CControllerInfo::TRIANGLE:
		return "BUTTON_3";
	case PS2::CControllerInfo::SQUARE:
		return "BUTTON_4";
	default:
	{
		std::string str(PS2::CControllerInfo::m_buttonName[button]);
		std::transform(str.begin(), str.end(), str.begin(), ::toupper);
		return str;
	}
	}
}

QVariant CInputBindingModel::data(const QModelIndex& index, int role) const
{
	if(role == Qt::DisplayRole)
	{
		const bool isCombo = (index.row() >= PS2::CControllerInfo::MAX_BUTTONS);
		const uint32 comboIndex = isCombo ? GetComboForRow(static_cast<uint32>(index.row() - PS2::CControllerInfo::MAX_BUTTONS)) : 0;
		const auto button = isCombo ? PS2::CControllerInfo::MAX_BUTTONS : GetButtonForRow(static_cast<uint32>(index.row()));
		auto binding = isCombo
		                   ? m_inputManager->GetComboBinding(m_padIndex, comboIndex)
		                   : m_inputManager->GetBinding(m_padIndex, button);
		switch(index.column())
		{
		case 0:
		{
			if(isCombo)
			{
				return QVariant(CInputBindingManager::GetComboButtonInfo(comboIndex).displayName);
			}
			return QVariant(GetButtonDisplayName(button).c_str());
		}
		break;
		case 1:
			return binding ? QVariant(binding->GetBindingTypeName()) : QVariant();
			break;
		case 2:
			return binding ? QVariant(binding->GetDescription(m_inputManager).c_str()) : QVariant();
			break;
		}
	}
	return QVariant();
}

bool CInputBindingModel::setHeaderData(int section, Qt::Orientation orientation, const QVariant& value, int role)
{
	if(orientation == Qt::Horizontal)
	{
		if(role == Qt::DisplayRole)
		{
			m_h_header.insert(section, value);
			return true;
		}
	}
	return QAbstractTableModel::setHeaderData(section, orientation, value, role);
}

QVariant CInputBindingModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	if(orientation == Qt::Horizontal)
	{
		if(role == Qt::DisplayRole)
		{
			if(section < m_h_header.size())
				return m_h_header.at(section);
		}
	}

	return QAbstractTableModel::headerData(section, orientation, role);
}

void CInputBindingModel::Refresh()
{
	QAbstractTableModel::layoutChanged();
}

void CInputBindingModel::RefreshRow(const QModelIndex& modelIndex)
{
	emit QAbstractTableModel::dataChanged(index(modelIndex.row(), 0), index(modelIndex.row(), columnCount()));
}
