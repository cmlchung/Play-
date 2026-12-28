#include <jni.h>
#include "SettingsManager.h"
#include "NativeShared.h"
#include "AppConfig.h"

void CSettingsManager::Save()
{
	CAppConfig::GetInstance().Save();
}

void CSettingsManager::RegisterPreferenceBoolean(const std::string& name, bool value)
{
	CAppConfig::GetInstance().RegisterPreferenceBoolean(name.c_str(), value);
}

bool CSettingsManager::GetPreferenceBoolean(const std::string& name)
{
	return CAppConfig::GetInstance().GetPreferenceBoolean(name.c_str());
}

void CSettingsManager::SetPreferenceBoolean(const std::string& name, bool value)
{
	if(!CAppConfig::GetInstance().SetPreferenceBoolean(name.c_str(), value))
	{
		CAppConfig::GetInstance().RegisterPreferenceBoolean(name.c_str(), value);
	}
}

int CSettingsManager::GetPreferenceInteger(const std::string& name)
{
	return CAppConfig::GetInstance().GetPreferenceInteger(name.c_str());
}

void CSettingsManager::SetPreferenceInteger(const std::string& name, int value)
{
	if(!CAppConfig::GetInstance().SetPreferenceInteger(name.c_str(), value))
	{
		CAppConfig::GetInstance().RegisterPreferenceInteger(name.c_str(), value);
	}
}

std::string CSettingsManager::GetPreferenceString(const std::string& name)
{
	const char* val = CAppConfig::GetInstance().GetPreferenceString(name.c_str());
	return val ? std::string(val) : std::string();
}

void CSettingsManager::SetPreferenceString(const std::string& name, const std::string& value)
{
	if(!CAppConfig::GetInstance().SetPreferenceString(name.c_str(), value.c_str()))
	{
		CAppConfig::GetInstance().RegisterPreferenceString(name.c_str(), value.c_str());
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_SettingsManager_save(JNIEnv* env, jobject obj)
{
	CSettingsManager::GetInstance().Save();
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_SettingsManager_registerPreferenceBoolean(JNIEnv* env, jobject obj, jstring name, jboolean value)
{
	CSettingsManager::GetInstance().RegisterPreferenceBoolean(GetStringFromJstring(env, name), value == JNI_TRUE);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_virtualapplications_play_SettingsManager_getPreferenceBoolean(JNIEnv* env, jobject obj, jstring name)
{
	return CSettingsManager::GetInstance().GetPreferenceBoolean(GetStringFromJstring(env, name));
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_SettingsManager_setPreferenceBoolean(JNIEnv* env, jobject obj, jstring name, jboolean value)
{
	CSettingsManager::GetInstance().SetPreferenceBoolean(GetStringFromJstring(env, name), value == JNI_TRUE);
}

extern "C" JNIEXPORT jint JNICALL Java_com_virtualapplications_play_SettingsManager_getPreferenceInteger(JNIEnv* env, jobject obj, jstring name)
{
	return CSettingsManager::GetInstance().GetPreferenceInteger(GetStringFromJstring(env, name).c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_SettingsManager_setPreferenceInteger(JNIEnv* env, jobject obj, jstring name, jint value)
{
	CSettingsManager::GetInstance().SetPreferenceInteger(GetStringFromJstring(env, name).c_str(), value);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_virtualapplications_play_SettingsManager_getPreferenceString(JNIEnv* env, jobject obj, jstring name)
{
	auto val = CSettingsManager::GetInstance().GetPreferenceString(GetStringFromJstring(env, name));
	return env->NewStringUTF(val.c_str());
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_SettingsManager_setPreferenceString(JNIEnv* env, jobject obj, jstring name, jstring value)
{
	CSettingsManager::GetInstance().SetPreferenceString(GetStringFromJstring(env, name), GetStringFromJstring(env, value));
}
