#include <jni.h>
#include <cmath>
#include "MemStream.h"
#include "make_unique.h"
#include "xml/Writer.h"
#include "InputManager.h"
#include "../PH_Generic.h"
#include "../PS2VM.h"
#include "../VirtualPad.h"
#include "com_virtualapplications_play_InputManagerConstants.h"

//Checking that ids match on Java and C++ sides
#if 1
static_assert(com_virtualapplications_play_InputManagerConstants_ANALOG_LEFT_X == PS2::CControllerInfo::ANALOG_LEFT_X, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_ANALOG_LEFT_Y == PS2::CControllerInfo::ANALOG_LEFT_Y, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_ANALOG_RIGHT_X == PS2::CControllerInfo::ANALOG_RIGHT_X, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_ANALOG_RIGHT_Y == PS2::CControllerInfo::ANALOG_RIGHT_Y, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_UP == PS2::CControllerInfo::DPAD_UP, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_DOWN == PS2::CControllerInfo::DPAD_DOWN, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_LEFT == PS2::CControllerInfo::DPAD_LEFT, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_RIGHT == PS2::CControllerInfo::DPAD_RIGHT, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_SELECT == PS2::CControllerInfo::SELECT, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_START == PS2::CControllerInfo::START, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_SQUARE == PS2::CControllerInfo::SQUARE, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_TRIANGLE == PS2::CControllerInfo::TRIANGLE, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_CIRCLE == PS2::CControllerInfo::CIRCLE, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_CROSS == PS2::CControllerInfo::CROSS, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_L1 == PS2::CControllerInfo::L1, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_L2 == PS2::CControllerInfo::L2, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_L3 == PS2::CControllerInfo::L3, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_R1 == PS2::CControllerInfo::R1, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_R2 == PS2::CControllerInfo::R2, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_BUTTON_R3 == PS2::CControllerInfo::R3, "Input code mismatch");
static_assert(com_virtualapplications_play_InputManagerConstants_MAX == PS2::CControllerInfo::MAX_BUTTONS, "Input code mismatch");
#endif

extern CPS2VM* g_virtualMachine;

void CInputManager::UpdateDpadState(CPH_Generic* genericPad)
{
	const uint32 combined = m_rawButtonMask | m_stickDirMask;
	genericPad->SetButtonState(PS2::CControllerInfo::DPAD_UP,    (combined & (1u << PS2::CControllerInfo::DPAD_UP)) != 0);
	genericPad->SetButtonState(PS2::CControllerInfo::DPAD_DOWN,  (combined & (1u << PS2::CControllerInfo::DPAD_DOWN)) != 0);
	genericPad->SetButtonState(PS2::CControllerInfo::DPAD_LEFT,  (combined & (1u << PS2::CControllerInfo::DPAD_LEFT)) != 0);
	genericPad->SetButtonState(PS2::CControllerInfo::DPAD_RIGHT, (combined & (1u << PS2::CControllerInfo::DPAD_RIGHT)) != 0);
}

void CInputManager::SetButtonState(int buttonId, bool pressed)
{
	auto padHandler = g_virtualMachine->GetPadHandler();
	if(!padHandler) return;
	auto genericPad = static_cast<CPH_Generic*>(padHandler);

	if(buttonId < 0 || buttonId >= PS2::CControllerInfo::MAX_BUTTONS)
	{
		return;
	}

	switch(buttonId)
	{
	case PS2::CControllerInfo::DPAD_UP:
	case PS2::CControllerInfo::DPAD_DOWN:
	case PS2::CControllerInfo::DPAD_LEFT:
	case PS2::CControllerInfo::DPAD_RIGHT:
	{
		std::lock_guard<std::mutex> lock(m_buttonMutex);
		const uint32 bit = (1u << buttonId);
		if(pressed)
		{
			m_rawButtonMask |= bit;
		}
		else
		{
			m_rawButtonMask &= ~bit;
		}
		UpdateDpadState(genericPad);
		break;
	}
	case PS2::CControllerInfo::SQUARE:
	case PS2::CControllerInfo::TRIANGLE:
	case PS2::CControllerInfo::CIRCLE:
	case PS2::CControllerInfo::CROSS:
	case PS2::CControllerInfo::R1:
	case PS2::CControllerInfo::R2:
	case PS2::CControllerInfo::L2:
	{
		std::lock_guard<std::mutex> lock(m_buttonMutex);
		const uint32 bit = (1u << buttonId);
		if(pressed)
		{
			m_rawButtonMask |= bit;
		}
		else
		{
			m_rawButtonMask &= ~bit;
		}

		const bool rawSquare   = (m_rawButtonMask & (1u << PS2::CControllerInfo::SQUARE)) != 0;
		const bool rawTriangle = (m_rawButtonMask & (1u << PS2::CControllerInfo::TRIANGLE)) != 0;
		const bool rawCircle   = (m_rawButtonMask & (1u << PS2::CControllerInfo::CIRCLE)) != 0;
		const bool rawCross    = (m_rawButtonMask & (1u << PS2::CControllerInfo::CROSS)) != 0;
		const bool rawR1       = (m_rawButtonMask & (1u << PS2::CControllerInfo::R1)) != 0;
		const bool rawR2       = (m_rawButtonMask & (1u << PS2::CControllerInfo::R2)) != 0;
		const bool rawL2       = (m_rawButtonMask & (1u << PS2::CControllerInfo::L2)) != 0;

		// GSD Android mapping (JVS default: CROSS=Btn1 Beam, CIRCLE=Btn2 Melee, TRIANGLE=Btn3 Jump, SQUARE=Btn4 Target Lock):
		//   Square   -> Btn 1 (Beam / Replay Restart)
		//   Triangle -> Btn 2 (Melee)
		//   Cross    -> Btn 3 (Jump / Replay Pause)
		//   Circle   -> Btn 4 (Target Lock)
		//   R1       -> Btn 1 + Btn 2
		//   R2       -> Btn 2 + Btn 3
		//   L2       -> Btn 1 + Btn 3
		genericPad->SetButtonState(PS2::CControllerInfo::CROSS,    rawSquare || rawR1 || rawL2);
		genericPad->SetButtonState(PS2::CControllerInfo::CIRCLE,   rawTriangle || rawR1 || rawR2);
		genericPad->SetButtonState(PS2::CControllerInfo::TRIANGLE, rawCross || rawR2 || rawL2);
		genericPad->SetButtonState(PS2::CControllerInfo::SQUARE,   rawCircle);
		break;
	}
	default:
		genericPad->SetButtonState(buttonId, pressed);
		break;
	}
}

void CInputManager::SetAxisState(int buttonId, float value)
{
	auto padHandler = g_virtualMachine->GetPadHandler();
	if(!padHandler) return;
	auto genericPad = static_cast<CPH_Generic*>(padHandler);

	genericPad->SetAxisState(buttonId, value);

	if(buttonId == PS2::CControllerInfo::ANALOG_LEFT_X || buttonId == PS2::CControllerInfo::ANALOG_LEFT_Y)
	{
		std::lock_guard<std::mutex> lock(m_buttonMutex);
		if(buttonId == PS2::CControllerInfo::ANALOG_LEFT_X)
		{
			m_leftStickX = value;
		}
		else
		{
			m_leftStickY = value;
		}

		static constexpr float DEADZONE = 0.25f;
		static constexpr float SECTOR_TAN = 0.41421356f; // tan(22.5 deg) for equal 8-way sectors

		uint32 dirMask = 0;
		const float x = m_leftStickX;
		const float y = m_leftStickY;
		if((x * x + y * y) >= (DEADZONE * DEADZONE))
		{
			const float ax = std::fabs(x);
			const float ay = std::fabs(y);
			if(ax > ay * SECTOR_TAN)
			{
				dirMask |= (x < 0.0f) ? (1u << PS2::CControllerInfo::DPAD_LEFT) : (1u << PS2::CControllerInfo::DPAD_RIGHT);
			}
			if(ay > ax * SECTOR_TAN)
			{
				dirMask |= (y < 0.0f) ? (1u << PS2::CControllerInfo::DPAD_UP) : (1u << PS2::CControllerInfo::DPAD_DOWN);
			}
		}

		if(dirMask != m_stickDirMask)
		{
			m_stickDirMask = dirMask;
			UpdateDpadState(genericPad);
		}
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_InputManager_setButtonState(JNIEnv* env, jobject obj, jint buttonId, jboolean pressed)
{
	CInputManager::GetInstance().SetButtonState(buttonId, (pressed == JNI_TRUE));
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_InputManager_setAxisState(JNIEnv* env, jobject obj, jint buttonId, jfloat value)
{
	CInputManager::GetInstance().SetAxisState(buttonId, value);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_virtualapplications_play_InputManager_getVirtualPadItems(JNIEnv* env, jobject obj, jfloat screenWidth, jfloat screenHeight)
{
	auto items = CVirtualPad::GetItems(screenWidth, screenHeight);
	auto documentNode = std::make_unique<Framework::Xml::CNode>("Document", true);
	for(const auto& item : items)
	{
		auto itemNode = std::make_unique<Framework::Xml::CNode>("Item", true);
		itemNode->InsertAttribute("isAnalog", item.isAnalog ? "true" : "false");
		itemNode->InsertAttribute("x1", std::to_string(item.x1).c_str());
		itemNode->InsertAttribute("y1", std::to_string(item.y1).c_str());
		itemNode->InsertAttribute("x2", std::to_string(item.x2).c_str());
		itemNode->InsertAttribute("y2", std::to_string(item.y2).c_str());
		itemNode->InsertAttribute("code0", std::to_string(item.code0).c_str());
		itemNode->InsertAttribute("code1", std::to_string(item.code1).c_str());
		itemNode->InsertAttribute("caption", item.caption.c_str());
		itemNode->InsertAttribute("imageName", item.imageName.c_str());
		documentNode->InsertNode(std::move(itemNode));
	}
	Framework::CMemStream outputStream;
	Framework::Xml::CWriter::WriteDocument(outputStream, documentNode.get());
	auto resultString = std::string(outputStream.GetBuffer(), outputStream.GetBuffer() + outputStream.GetSize());
	jstring result = env->NewStringUTF(resultString.c_str());
	return result;
}
