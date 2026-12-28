#include <algorithm>
#include <cctype>
#include "../ui_shared/ArcadeUtils.h"
#include "../ui_shared/BootablesProcesses.h"
#include "../ui_shared/BootablesDbClient.h"
#include "ui_shared/BootableUtils.h"
#include "AppConfig.h"
#include "../PS2VM_Preferences.h"
#include "com_virtualapplications_play_Bootable.h"
#include "NativeShared.h"

void fullScan(JNIEnv* env, jobjectArray rootDirectories)
{
	auto rootDirectoryCount = env->GetArrayLength(rootDirectories);
	for(int i = 0; i < rootDirectoryCount; i++)
	{
		auto rootDirectoryString = static_cast<jstring>(env->GetObjectArrayElement(rootDirectories, i));
		auto rootDirectory = GetStringFromJstring(env, rootDirectoryString);
		ScanBootables(rootDirectory, true);
	}
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_BootablesInterop_scanBootables(JNIEnv* env, jclass clazz, jobjectArray rootDirectories)
{
	try
	{
		auto activeDirectories = GetActiveBootableDirectories();
		if(activeDirectories.empty())
		{
			fullScan(env, rootDirectories);
		}
		else
		{
			for(const auto& activeDirectory : activeDirectories)
			{
				ScanBootables(activeDirectory, false);
			}
		}
	}
	catch(const std::exception& exception)
	{
		Log_Error("Caught an exception: '%s'\r\n", exception.what());
	}
	FetchGameTitles();
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_BootablesInterop_fullScanBootables(JNIEnv* env, jclass clazz, jobjectArray rootDirectories)
{
	try
	{
		fullScan(env, rootDirectories);
	}
	catch(const std::exception& exception)
	{
		Log_Error("Caught an exception in fullScan: '%s'\r\n", exception.what());
	}
	FetchGameTitles();
}

extern "C" JNIEXPORT jobjectArray Java_com_virtualapplications_play_BootablesInterop_getBootables(JNIEnv* env, jclass clazz, jint sortedMethod)
{
	std::vector<BootablesDb::Bootable> bootables;

	try
	{
		bootables = BootablesDb::CClient::GetInstance().GetBootables(sortedMethod);
	}
	catch(const std::exception& exception)
	{
		Log_Error("Caught an exception in GetBootables: '%s'\r\n", exception.what());
	}

	const auto& bootableClassInfo = com::virtualapplications::play::Bootable_ClassInfo::GetInstance();
	auto bootablesJ = env->NewObjectArray(bootables.size(), bootableClassInfo.clazz, NULL);

	for(unsigned int i = 0; i < bootables.size(); i++)
	{
		env->PushLocalFrame(16);

		const auto& bootable = bootables[i];
		auto bootableJ = env->NewObject(bootableClassInfo.clazz, bootableClassInfo.init);

		jstring pathString = env->NewStringUTF(bootable.path.string().c_str());
		env->SetObjectField(bootableJ, bootableClassInfo.path, pathString);

		jstring titleString = env->NewStringUTF(bootable.title.c_str());
		env->SetObjectField(bootableJ, bootableClassInfo.title, titleString);

		jstring coverUrlString = env->NewStringUTF(bootable.coverUrl.c_str());
		env->SetObjectField(bootableJ, bootableClassInfo.coverUrl, coverUrlString);

		jstring discIdString = env->NewStringUTF(bootable.discId.c_str());
		env->SetObjectField(bootableJ, bootableClassInfo.discId, discIdString);

		jstring overviewString = env->NewStringUTF(bootable.overview.c_str());
		env->SetObjectField(bootableJ, bootableClassInfo.overview, overviewString);

		env->SetObjectArrayElement(bootablesJ, i, bootableJ);

		env->PopLocalFrame(NULL);
	}

	return bootablesJ;
}

extern "C" JNIEXPORT jboolean Java_com_virtualapplications_play_BootablesInterop_tryRegisterBootable(JNIEnv* env, jclass clazz, jstring bootablePathString)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	return TryRegisterBootable(bootablePath);
}

extern "C" JNIEXPORT void Java_com_virtualapplications_play_BootablesInterop_setLastBootedTime(JNIEnv* env, jclass clazz, jstring bootablePathString, jlong lastBootedTime)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	BootablesDb::CClient::GetInstance().SetLastBootedTime(bootablePath, lastBootedTime);
}

extern "C" JNIEXPORT jboolean Java_com_virtualapplications_play_BootablesInterop_IsBootableExecutablePath(JNIEnv* env, jclass clazz, jstring bootablePathString)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	return BootableUtils::IsBootableExecutablePath(bootablePath);
}

extern "C" JNIEXPORT jboolean Java_com_virtualapplications_play_BootablesInterop_IsBootableArcadeDefPath(JNIEnv* env, jclass clazz, jstring bootablePathString)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	return BootableUtils::IsBootableArcadeDefPath(bootablePath);
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_BootablesInterop_clearArcadeRomFiles(JNIEnv* env, jclass clazz)
{
	ArcadeUtils::ClearAndroidArcadeRomFiles();
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_BootablesInterop_registerArcadeRomFile(JNIEnv* env, jclass clazz, jstring relativePathString, jstring fileUriString)
{
	auto relativePath = GetStringFromJstring(env, relativePathString);
	auto fileUri = GetStringFromJstring(env, fileUriString);
	ArcadeUtils::RegisterAndroidArcadeRomFile(relativePath, fileUri);
}

extern "C" JNIEXPORT void JNICALL Java_com_virtualapplications_play_BootablesInterop_registerArcadeMachines(JNIEnv* env, jclass clazz)
{
	try
	{
		ArcadeUtils::RegisterArcadeMachines();
	}
	catch(const std::exception& exception)
	{
		Log_Error("Caught an exception in registerArcadeMachines: '%s'\r\n", exception.what());
	}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_virtualapplications_play_BootablesInterop_findArcadeRomFile(JNIEnv* env, jclass clazz, jstring subDirString, jstring fileNameString)
{
	auto subDir = GetStringFromJstring(env, subDirString);
	auto fileName = GetStringFromJstring(env, fileNameString);

	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
	fs::path directPath = subDir.empty() ? (arcadeRomPath / fileName) : (arcadeRomPath / subDir / fileName);
	if(fs::exists(directPath))
	{
		return env->NewStringUTF(directPath.string().c_str());
	}

	auto safPath = ArcadeUtils::FindAndroidArcadeRomFile(subDir, fileName);
	if(!safPath.empty())
	{
		std::string safStr = safPath.string();
		if((safStr.rfind("content:/", 0) == 0) && (safStr.rfind("content://", 0) != 0))
		{
			safStr = "content://" + safStr.substr(9);
		}
		return env->NewStringUTF(safStr.c_str());
	}

	return env->NewStringUTF("");
}

extern "C" JNIEXPORT jstring JNICALL Java_com_virtualapplications_play_BootablesInterop_findArcadeRomFileByExtension(JNIEnv* env, jclass clazz, jstring subDirString, jstring extString)
{
	auto subDir = GetStringFromJstring(env, subDirString);
	auto ext = GetStringFromJstring(env, extString);
	std::string lowerExt = ext;
	std::transform(lowerExt.begin(), lowerExt.end(), lowerExt.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if(!lowerExt.empty() && lowerExt.front() != '.')
	{
		lowerExt.insert(lowerExt.begin(), '.');
	}

	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
	fs::path searchDir = subDir.empty() ? arcadeRomPath : (arcadeRomPath / subDir);
	std::error_code ec;
	if(!lowerExt.empty() && fs::exists(searchDir, ec) && fs::is_directory(searchDir, ec))
	{
		fs::path bestPath;
		uintmax_t bestSize = 0;
		for(const auto& entry : fs::directory_iterator(searchDir, ec))
		{
			if(ec) break;
			if(!entry.is_regular_file(ec)) continue;
			std::string curExt = entry.path().extension().string();
			std::transform(curExt.begin(), curExt.end(), curExt.begin(),
			               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if(curExt == lowerExt)
			{
				uintmax_t curSize = fs::file_size(entry.path(), ec);
				if(bestPath.empty() || curSize > bestSize)
				{
					bestPath = entry.path();
					bestSize = curSize;
				}
			}
		}
		if(!bestPath.empty())
		{
			return env->NewStringUTF(bestPath.string().c_str());
		}
	}

	auto safPath = ArcadeUtils::FindAndroidArcadeRomFileByExtension(subDir, lowerExt);
	if(!safPath.empty())
	{
		std::string safStr = safPath.string();
		if((safStr.rfind("content:/", 0) == 0) && (safStr.rfind("content://", 0) != 0))
		{
			safStr = "content://" + safStr.substr(9);
		}
		return env->NewStringUTF(safStr.c_str());
	}

	return env->NewStringUTF("");
}

extern "C" JNIEXPORT jboolean Java_com_virtualapplications_play_BootablesInterop_DoesBootableExist(JNIEnv* env, jclass clazz, jstring bootablePathString)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	return DoesBootableExist(bootablePath);
}

extern "C" JNIEXPORT void Java_com_virtualapplications_play_BootablesInterop_UnregisterBootable(JNIEnv* env, jclass clazz, jstring bootablePathString)
{
	auto bootablePath = fs::path(GetStringFromJstring(env, bootablePathString));
	BootablesDb::CClient::GetInstance().UnregisterBootable(bootablePath);
}

extern "C" JNIEXPORT void Java_com_virtualapplications_play_BootablesInterop_fetchGameTitles(JNIEnv* env, jclass clazz)
{
	FetchGameTitles();
}

extern "C" JNIEXPORT void Java_com_virtualapplications_play_BootablesInterop_PurgeInexistingFiles(JNIEnv* env, jclass clazz)
{
	PurgeInexistingFiles();
}
