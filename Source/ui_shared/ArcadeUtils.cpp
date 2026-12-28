#include "ArcadeUtils.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#include <limits.h>
#endif
#include <nlohmann/json.hpp>
#include "string_format.h"
#include "DiskUtils.h"
#include "PathUtils.h"
#include "PtrStream.h"
#include "StdStreamUtils.h"
#include "PS2VM.h"
#include "PS2VM_Preferences.h"
#include "AppConfig.h"
#include "BootablesDbClient.h"
#include "BootablesProcesses.h"
#include "ArcadeDefinition.h"
#include "ee/EeExecutor.h"
#include "saves/McDumpReader.h"
#ifdef __ANDROID__
#include "android/AssetManager.h"
#include "android/AssetStream.h"
#include "android/ContentStream.h"
#include "android/ContentUtils.h"
#include "zip/ZipArchiveReader.h"
#endif

#include "arcadedrivers/NamcoSys246Driver.h"
#include "arcadedrivers/NamcoSys147Driver.h"

// clang-format off
static const std::pair<const char*, ARCADE_MACHINE_DEF::DRIVER> g_driverValues[] =
{
	{ "sys246", ARCADE_MACHINE_DEF::DRIVER::NAMCO_SYSTEM_246 },
	{ "sys147", ARCADE_MACHINE_DEF::DRIVER::NAMCO_SYSTEM_147 },
};

static const std::pair<const char*, PS2::CControllerInfo::BUTTON> g_buttonValues[] =
{
	{ "dpad_up", PS2::CControllerInfo::DPAD_UP },
	{ "dpad_down", PS2::CControllerInfo::DPAD_DOWN },
	{ "dpad_left", PS2::CControllerInfo::DPAD_LEFT },
	{ "dpad_right", PS2::CControllerInfo::DPAD_RIGHT },
	{ "select", PS2::CControllerInfo::SELECT },
	{ "start", PS2::CControllerInfo::START },
	{ "square", PS2::CControllerInfo::SQUARE },
	{ "triangle", PS2::CControllerInfo::TRIANGLE },
	{ "cross", PS2::CControllerInfo::CROSS },
	{ "circle", PS2::CControllerInfo::CIRCLE },
	{ "l1", PS2::CControllerInfo::L1 },
	{ "l2", PS2::CControllerInfo::L2 },
	{ "l3", PS2::CControllerInfo::L3 },
	{ "r1", PS2::CControllerInfo::R1 },
	{ "r2", PS2::CControllerInfo::R2 },
	{ "r3", PS2::CControllerInfo::R3 }
};

static const std::pair<const char*, ARCADE_MACHINE_DEF::INPUT_MODE> g_inputModeValues[] =
{
	{ "default", ARCADE_MACHINE_DEF::INPUT_MODE::DEFAULT },
	{ "lightgun", ARCADE_MACHINE_DEF::INPUT_MODE::LIGHTGUN },
	{ "drum", ARCADE_MACHINE_DEF::INPUT_MODE::DRUM },
	{ "drive", ARCADE_MACHINE_DEF::INPUT_MODE::DRIVE },
	{ "touch", ARCADE_MACHINE_DEF::INPUT_MODE::TOUCH },
};

static const std::pair<const char*, ARCADE_MACHINE_DEF::IO_MODE> g_ioModeValues[] =
{
	{ "default", ARCADE_MACHINE_DEF::IO_MODE::DEFAULT },
	{ "sys147_ai", ARCADE_MACHINE_DEF::IO_MODE::SYS147_AI },
};
// clang-format on

template <typename ValueType>
ValueType ParseEnumValue(const char* valueName, const std::pair<const char*, ValueType>* beginIterator, const std::pair<const char*, ValueType>* endIterator)
{
	auto valueIterator = std::find_if(beginIterator, endIterator,
	                                  [&](const auto& valuePair) { return strcmp(valuePair.first, valueName) == 0; });
	if(valueIterator == endIterator)
	{
		throw std::runtime_error(string_format("Unknown enum name '%s'.", valueName));
	}
	return valueIterator->second;
}

uint32 ParseHexStringValue(const std::string& value)
{
	uint32 result = 0;
	int scanCount = sscanf(value.c_str(), "0x%x", &result);
	assert(scanCount == 1);
	return result;
}

void ApplyPatchesFromArcadeDefinition(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	for(const auto& patch : def.patches)
	{
		assert(patch.address < PS2::EE_RAM_SIZE);
		*reinterpret_cast<uint32*>(virtualMachine->m_ee->m_ram + patch.address) = patch.value;
	}
}

void ApplyIdleLoopBlocksFromArcadeDefinition(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	CEeExecutor::IdleLoopBlockMap idleLoopBlocks;
	for(const auto& idleLoopBlock : def.idleLoopBlocks)
	{
		idleLoopBlocks.insert(std::make_pair(idleLoopBlock, std::optional<CEeExecutor::CachedBlockKey>()));
	}

	auto eeExecutor = static_cast<CEeExecutor*>(virtualMachine->m_ee->m_EE.m_executor.get());
	eeExecutor->SetIdleLoopBlocks(std::move(idleLoopBlocks));
}

ARCADE_MACHINE_DEF ReadArcadeMachineDefinition(const fs::path& arcadeDefPath)
{
	auto parseButtons =
	    [](const nlohmann::json& buttonsObject) {
		    auto buttonMap = buttonsObject.get<std::map<std::string, std::string>>();
		    decltype(ARCADE_MACHINE_DEF::buttons) buttons;
		    for(const auto& buttonPair : buttonMap)
		    {
			    char* endPtr = nullptr;
			    const char* buttonNumber = buttonPair.first.c_str();
			    const char* buttonSelector = buttonPair.second.c_str();
			    int number = strtol(buttonPair.first.c_str(), &endPtr, 10);
			    if(endPtr == buttonPair.first.c_str())
			    {
				    throw std::runtime_error(string_format("Failed to parse button number '%s'.", buttonNumber));
			    }
			    //Accepted formats for buttonSelector
			    //- ${buttonName}
			    //- ${padIdx}:${buttonName}
			    std::string buttonName = buttonSelector;
			    int padIdx = -1;
			    if(auto colonPos = buttonName.find(':'); colonPos != std::string::npos)
			    {
				    padIdx = strtol(buttonName.c_str(), &endPtr, 10);
				    assert(endPtr == (buttonName.c_str() + colonPos));
				    buttonName = buttonName.substr(colonPos + 1);
			    }
			    auto buttonId = ParseEnumValue(buttonName.c_str(), std::begin(g_buttonValues), std::end(g_buttonValues));
			    auto selector = ARCADE_MACHINE_DEF::ButtonSelector{padIdx, buttonId};
			    buttons[number] = selector;
		    }
		    return buttons;
	    };

	auto parsePatches =
	    [](const nlohmann::json& patchesArray) {
		    std::vector<ARCADE_MACHINE_DEF::PATCH> patches;
		    for(const auto& jsonPatch : patchesArray)
		    {
			    ARCADE_MACHINE_DEF::PATCH patch;
			    if(!jsonPatch.contains("address") || !jsonPatch.contains("value")) continue;
			    patch.address = ParseHexStringValue(jsonPatch["address"]);
			    patch.value = ParseHexStringValue(jsonPatch["value"]);
			    patches.emplace_back(std::move(patch));
		    }
		    return patches;
	    };

	auto parseIdleLoopBlocks =
	    [](const nlohmann::json& idleLoopBlocksArray) {
		    std::vector<uint32> idleLoopBlocks;
		    for(const auto& jsonIdleLoopBlock : idleLoopBlocksArray)
		    {
			    uint32 address = ParseHexStringValue(jsonIdleLoopBlock);
			    idleLoopBlocks.emplace_back(address);
		    }
		    return idleLoopBlocks;
	    };

	auto defString =
	    [&arcadeDefPath]() {
		    try
		    {
#ifdef __ANDROID__
			    std::string assetPath = "arcadedefs/" + arcadeDefPath.filename().string();
			    Framework::Android::CAssetStream defStream(assetPath.c_str());
			    return defStream.ReadString();
#else
			    auto defStream = Framework::CreateInputStdStream(arcadeDefPath.native());
			    return defStream.ReadString();
#endif
		    }
		    catch(...)
		    {
			    throw std::runtime_error(string_format("Failed to read arcade definition file located at '%s'.",
			                                           arcadeDefPath.string().c_str()));
		    }
	    }();

	auto defJson = nlohmann::json::parse(defString);
	ARCADE_MACHINE_DEF def;
	def.id = defJson["id"];
	if(defJson.contains("parent"))
	{
		def.parent = defJson["parent"];
	}
	if(defJson.contains("driver"))
	{
		std::string driverName = defJson["driver"];
		def.driver = ParseEnumValue(driverName.c_str(), std::begin(g_driverValues), std::end(g_driverValues));
	}
	def.name = defJson["name"];
	if(defJson.contains("dongle"))
	{
		def.dongleFileName = defJson["dongle"]["name"];
	}
	if(defJson.contains("cdvd"))
	{
		def.cdvdFileName = defJson["cdvd"]["name"];
	}
	if(defJson.contains("hdd"))
	{
		def.hddFileName = defJson["hdd"]["name"];
	}
	if(defJson.contains("nand"))
	{
		def.nandFileName = defJson["nand"]["name"];
		if(defJson["nand"].contains("mounts"))
		{
			def.nandMounts = defJson["nand"]["mounts"].get<std::map<std::string, uint32>>();
		}
	}
	if(defJson.contains("buttons"))
	{
		def.buttons = parseButtons(defJson["buttons"]);
	}
	if(defJson.contains("ilinkId"))
	{
		def.ilinkId = defJson["ilinkId"];
	}
	if(defJson.contains("inputMode"))
	{
		std::string inputModeString = defJson["inputMode"];
		def.inputMode = ParseEnumValue(inputModeString.c_str(), std::begin(g_inputModeValues), std::end(g_inputModeValues));
	}
	if(defJson.contains("ioMode"))
	{
		std::string ioModeString = defJson["ioMode"];
		def.ioMode = ParseEnumValue(ioModeString.c_str(), std::begin(g_ioModeValues), std::end(g_ioModeValues));
	}
	if(defJson.contains("boardId"))
	{
		def.boardId = defJson["boardId"];
	}
	if(defJson.contains("screenPosXform"))
	{
		auto screenPosXformArray = defJson["screenPosXform"];
		if(screenPosXformArray.is_array() && (screenPosXformArray.size() >= 4))
		{
			for(int i = 0; i < 4; i++)
			{
				def.screenPosXform[i] = screenPosXformArray[i];
			}
		}
	}
	if(defJson.contains("eeFrequencyScale"))
	{
		auto eeFreqScaleArray = defJson["eeFrequencyScale"];
		if(eeFreqScaleArray.is_array() && (eeFreqScaleArray.size() >= 2))
		{
			def.eeFreqScaleNumerator = eeFreqScaleArray[0];
			def.eeFreqScaleDenominator = eeFreqScaleArray[1];
		}
	}
	def.boot = defJson["boot"];
	if(defJson.contains("patches"))
	{
		def.patches = parsePatches(defJson["patches"]);
	}
	if(defJson.contains("idleLoopBlocks"))
	{
		def.idleLoopBlocks = parseIdleLoopBlocks(defJson["idleLoopBlocks"]);
	}
	return def;
}

void ApplyParentDefValues(ARCADE_MACHINE_DEF& def, const ARCADE_MACHINE_DEF& parentDef)
{
	if(def.nandFileName.empty())
	{
		def.nandFileName = parentDef.nandFileName;
	}
	if(def.nandMounts.empty())
	{
		def.nandMounts = parentDef.nandMounts;
	}
	if(def.buttons.empty())
	{
		def.buttons = parentDef.buttons;
	}
}

namespace
{
	std::string ToLowerAscii(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(),
		               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	bool DirContainsExtension(const fs::path& dirPath, const std::string& lowerExt)
	{
		std::error_code ec;
		if(!fs::exists(dirPath, ec) || !fs::is_directory(dirPath, ec))
		{
			return false;
		}
		for(const auto& entry : fs::directory_iterator(dirPath, ec))
		{
			if(ec) break;
			if(entry.is_regular_file(ec) && (ToLowerAscii(entry.path().extension().string()) == lowerExt))
			{
				return true;
			}
		}
		return false;
	}
}

#ifdef __ANDROID__
namespace
{
	struct ANDROID_ARCADE_ROM_ENTRY
	{
		std::string normalizedRelPath;
		std::string lowerFileName;
		std::string fileUri;
	};

	std::mutex g_androidArcadeRomMutex;
	std::vector<ANDROID_ARCADE_ROM_ENTRY> g_androidArcadeRomFiles;

	bool ZipContainsFile(const fs::path& archivePath, const std::string& innerPath)
	{
		try
		{
			std::unique_ptr<Framework::CStream> inputStream;
			if(Framework::Android::CContentUtils::IsContentPath(archivePath))
			{
				auto uri = Framework::Android::CContentUtils::BuildUriFromPath(archivePath);
				inputStream = std::make_unique<Framework::Android::CContentStream>(uri.c_str(), "r");
			}
			else
			{
				inputStream = std::make_unique<Framework::CStdStream>(Framework::CreateInputStdStream(archivePath.native()));
			}
			Framework::CZipArchiveReader archiveReader(*inputStream);
			return archiveReader.GetFileHeader(innerPath.c_str()) != nullptr;
		}
		catch(...)
		{
			return false;
		}
	}

	bool IsArcadeMachineAvailableOnAndroid(const ARCADE_MACHINE_DEF& def)
	{
		fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);

		if(!def.dongleFileName.empty())
		{
			std::string zipName = def.id + ".zip";
			if(fs::exists(arcadeRomPath / zipName) || !ArcadeUtils::FindAndroidArcadeRomFile("", zipName).empty())
			{
				return true;
			}
			if(!def.parent.empty())
			{
				std::string parentZipName = def.parent + ".zip";
				std::string innerPath = string_format("%s/%s", def.id.c_str(), def.dongleFileName.c_str());
				fs::path parentZipPath = arcadeRomPath / parentZipName;
				if(!fs::exists(parentZipPath))
				{
					parentZipPath = ArcadeUtils::FindAndroidArcadeRomFile("", parentZipName);
				}
				if(!parentZipPath.empty() && ZipContainsFile(parentZipPath, innerPath))
				{
					return true;
				}
			}
			//Raw .ps2 dongle fallback (arcaderoms/<id>/*.ps2, <id>.ps2, or Android SAF .ps2)
			if(fs::exists(arcadeRomPath / (def.id + ".ps2")) ||
			   DirContainsExtension(arcadeRomPath / def.id, ".ps2") ||
			   !ArcadeUtils::FindAndroidArcadeRomFile("", def.id + ".ps2").empty() ||
			   !ArcadeUtils::FindAndroidArcadeRomFileByExtension(def.id, ".ps2").empty())
			{
				return true;
			}
			if(def.parent.empty() && !ArcadeUtils::FindAndroidArcadeRomFileByExtension("", ".ps2").empty())
			{
				return true;
			}
			return false;
		}

		if(!def.nandFileName.empty())
		{
			auto baseId = def.parent.empty() ? def.id : def.parent;
			if(fs::exists(arcadeRomPath / baseId / def.nandFileName) ||
			   !ArcadeUtils::FindAndroidArcadeRomFile(baseId, def.nandFileName).empty())
			{
				return true;
			}
			if(def.parent.empty() &&
			   (fs::exists(arcadeRomPath / def.nandFileName) ||
			    !ArcadeUtils::FindAndroidArcadeRomFile("", def.nandFileName).empty()))
			{
				return true;
			}
		}

		return false;
	}
}

void ArcadeUtils::ClearAndroidArcadeRomFiles()
{
	std::lock_guard<std::mutex> lock(g_androidArcadeRomMutex);
	g_androidArcadeRomFiles.clear();
}

void ArcadeUtils::RegisterAndroidArcadeRomFile(const std::string& relativePath, const std::string& fileUri)
{
	std::string normalized = ToLowerAscii(relativePath);
	std::replace(normalized.begin(), normalized.end(), '\\', '/');
	while(!normalized.empty() && normalized.front() == '/')
	{
		normalized.erase(normalized.begin());
	}
	std::string lowerFileName = normalized;
	if(auto slashPos = normalized.rfind('/'); slashPos != std::string::npos)
	{
		lowerFileName = normalized.substr(slashPos + 1);
	}

	std::lock_guard<std::mutex> lock(g_androidArcadeRomMutex);
	g_androidArcadeRomFiles.push_back({std::move(normalized), std::move(lowerFileName), fileUri});
}

fs::path ArcadeUtils::FindAndroidArcadeRomFile(const std::string& subDir, const std::string& fileName)
{
	std::string targetSubDir = ToLowerAscii(subDir);
	std::string targetFile = ToLowerAscii(fileName);
	std::lock_guard<std::mutex> lock(g_androidArcadeRomMutex);

	if(!targetSubDir.empty())
	{
		std::string exactSuffix = targetSubDir + "/" + targetFile;
		std::string nestedSuffix = "/" + exactSuffix;
		for(const auto& entry : g_androidArcadeRomFiles)
		{
			if(entry.normalizedRelPath == exactSuffix)
			{
				return fs::path(entry.fileUri);
			}
			if(entry.normalizedRelPath.size() > nestedSuffix.size() &&
			   entry.normalizedRelPath.compare(entry.normalizedRelPath.size() - nestedSuffix.size(), nestedSuffix.size(), nestedSuffix) == 0)
			{
				return fs::path(entry.fileUri);
			}
		}
		return fs::path();
	}

	for(const auto& entry : g_androidArcadeRomFiles)
	{
		if(entry.lowerFileName == targetFile)
		{
			return fs::path(entry.fileUri);
		}
	}
	return fs::path();
}

fs::path ArcadeUtils::FindAndroidArcadeRomFileByExtension(const std::string& subDir, const std::string& extension)
{
	std::string targetSubDir = ToLowerAscii(subDir);
	std::string targetExt = ToLowerAscii(extension);
	if(targetExt.empty())
	{
		return fs::path();
	}
	if(targetExt.front() != '.')
	{
		targetExt.insert(targetExt.begin(), '.');
	}
	std::lock_guard<std::mutex> lock(g_androidArcadeRomMutex);

	auto hasTargetExt = [&](const std::string& fileName) {
		return (fileName.size() > targetExt.size()) &&
		       (fileName.compare(fileName.size() - targetExt.size(), targetExt.size(), targetExt) == 0);
	};

	if(!targetSubDir.empty())
	{
		std::string prefix = targetSubDir + "/";
		std::string nested = "/" + targetSubDir + "/";
		for(const auto& entry : g_androidArcadeRomFiles)
		{
			if(!hasTargetExt(entry.lowerFileName)) continue;
			if(entry.normalizedRelPath.rfind(prefix, 0) == 0)
			{
				std::string remainder = entry.normalizedRelPath.substr(prefix.size());
				if(remainder.find('/') == std::string::npos)
				{
					return fs::path(entry.fileUri);
				}
			}
			auto pos = entry.normalizedRelPath.rfind(nested);
			if(pos != std::string::npos)
			{
				std::string remainder = entry.normalizedRelPath.substr(pos + nested.size());
				if(remainder.find('/') == std::string::npos)
				{
					return fs::path(entry.fileUri);
				}
			}
		}
		return fs::path();
	}

	for(const auto& entry : g_androidArcadeRomFiles)
	{
		if(hasTargetExt(entry.lowerFileName))
		{
			return fs::path(entry.fileUri);
		}
	}
	return fs::path();
}
#endif

bool ArcadeUtils::DoesArcadeDefExist(const fs::path& arcadeDefFilename)
{
#ifdef __ANDROID__
	auto assetManager = Framework::Android::CAssetManager::GetInstance().GetAssetManager();
	if(!assetManager)
	{
		return false;
	}
	std::string assetPath = "arcadedefs/" + arcadeDefFilename.filename().string();
	AAsset* asset = AAssetManager_open(assetManager, assetPath.c_str(), AASSET_MODE_UNKNOWN);
	if(!asset)
	{
		return false;
	}
	AAsset_close(asset);
	return true;
#else
	auto arcadeDefsPath = Framework::PathUtils::GetAppResourcesPath() / "arcadedefs";
	return fs::exists(arcadeDefsPath / arcadeDefFilename.filename());
#endif
}

void ArcadeUtils::RegisterArcadeMachines()
{
#ifdef __ANDROID__
	auto assetManager = Framework::Android::CAssetManager::GetInstance().GetAssetManager();
	if(!assetManager)
	{
		return;
	}

	AAssetDir* assetDir = AAssetManager_openDir(assetManager, "arcadedefs");
	if(!assetDir)
	{
		return;
	}

	std::set<fs::path> inactiveArcadeDefs;
	{
		auto arcadeBootables = BootablesDb::CClient::GetInstance().GetBootables(BootablesDb::CClient::SORT_METHOD_ARCADE);
		for(const auto& bootable : arcadeBootables)
		{
			inactiveArcadeDefs.insert(bootable.path.filename());
		}
	}

	while(const char* fileName = AAssetDir_getNextFileName(assetDir))
	{
		fs::path arcadeDefFilename(fileName);
		if(arcadeDefFilename.extension() != ".arcadedef")
		{
			continue;
		}
		try
		{
			auto def = ReadArcadeMachineDefinition(arcadeDefFilename);
			if(!def.parent.empty())
			{
				auto parentDef = ReadArcadeMachineDefinition(fs::path(def.parent + ".arcadedef"));
				ApplyParentDefValues(def, parentDef);
			}
			if(!IsArcadeMachineAvailableOnAndroid(def))
			{
				continue;
			}
			inactiveArcadeDefs.erase(arcadeDefFilename);
			BootablesDb::CClient::GetInstance().RegisterBootable(arcadeDefFilename, "", "", BootableUtils::PS2_ARCADE);
			BootablesDb::CClient::GetInstance().SetTitle(arcadeDefFilename, def.name.c_str());
		}
		catch(const std::exception& exception)
		{
			printf("Warning: Failed to register arcade machine '%s': %s\r\n",
			       arcadeDefFilename.string().c_str(), exception.what());
		}
	}
	AAssetDir_close(assetDir);

	for(const auto& inactiveArcadeDef : inactiveArcadeDefs)
	{
		BootablesDb::CClient::GetInstance().UnregisterBootable(inactiveArcadeDef);
	}
#else
	auto arcadeDefsPath = Framework::PathUtils::GetAppResourcesPath() / "arcadedefs";
	if(!fs::exists(arcadeDefsPath))
	{
		return;
	}

	//This set is used to track inactive arcadedefs we might have in the database
	std::set<fs::path> inactiveArcadeDefs;

	//Collect all arcadedef files we have registered in the database
	{
		auto arcadeBootables = BootablesDb::CClient::GetInstance().GetBootables(BootablesDb::CClient::SORT_METHOD_ARCADE);
		for(const auto& bootable : arcadeBootables)
		{
			inactiveArcadeDefs.insert(bootable.path.filename());
		}
	}

	for(const auto& entry : fs::directory_iterator(arcadeDefsPath))
	{
		auto arcadeDefPath = entry.path();
		auto arcadeDefFilename = arcadeDefPath.filename();
		//Remove this arcadedef from the inactive set
		inactiveArcadeDefs.erase(arcadeDefFilename);
		try
		{
			auto def = ReadArcadeMachineDefinition(arcadeDefsPath / arcadeDefFilename);
			BootablesDb::CClient::GetInstance().RegisterBootable(arcadeDefFilename, "", "", BootableUtils::PS2_ARCADE);
			BootablesDb::CClient::GetInstance().SetTitle(arcadeDefFilename, def.name.c_str());
		}
		catch(const std::exception& exception)
		{
			printf("Warning: Failed to register arcade machine '%s': %s\r\n",
			       arcadeDefFilename.string().c_str(), exception.what());
		}
	}

	//Prune any remaining arcadedef
	for(const auto& inactiveArcadeDef : inactiveArcadeDefs)
	{
		BootablesDb::CClient::GetInstance().UnregisterBootable(inactiveArcadeDef);
	}
#endif
}

static CNamcoSys246Driver g_sys246Driver;
static CNamcoSys147Driver g_sys147Driver;
// clang-format off
static CArcadeDriver* g_drivers[] =
{
	nullptr,
	&g_sys246Driver,
	&g_sys147Driver,
};
// clang-format on

static void BootArcadeMachineDef(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	//Reset PS2VM
	virtualMachine->Pause();
	virtualMachine->Reset(PS2::EE_EXT_RAM_SIZE, PS2::IOP_EXT_RAM_SIZE);

	if(def.driver == ARCADE_MACHINE_DEF::DRIVER::UNKNOWN)
	{
		throw std::runtime_error("Arcade driver unspecified.");
	}

	auto driver = g_drivers[def.driver];
	driver->PrepareEnvironment(virtualMachine, def);
	driver->Launch(virtualMachine, def);

	ApplyPatchesFromArcadeDefinition(virtualMachine, def);
	ApplyIdleLoopBlocksFromArcadeDefinition(virtualMachine, def);

	virtualMachine->BeforeExecutableReloaded =
	    [def](CPS2VM* virtualMachine) {
		    auto driver = g_drivers[def.driver];
		    driver->PrepareEnvironment(virtualMachine, def);
	    };

	virtualMachine->AfterExecutableReloaded =
	    [def](CPS2VM* virtualMachine) {
		    ApplyPatchesFromArcadeDefinition(virtualMachine, def);
		    ApplyIdleLoopBlocksFromArcadeDefinition(virtualMachine, def);
	    };

#if !defined(DEBUGGER_INCLUDED) && !defined(__ANDROID__)
	virtualMachine->Resume();
#endif
}

void ArcadeUtils::BootArcadeMachine(CPS2VM* virtualMachine, const fs::path& arcadeDefFilename)
{
	auto arcadeDefsPath = Framework::PathUtils::GetAppResourcesPath() / "arcadedefs";
	auto def = ReadArcadeMachineDefinition(arcadeDefsPath / arcadeDefFilename);
	if(!def.parent.empty())
	{
		auto parentDefPath = arcadeDefsPath / (def.parent + ".arcadedef");
		auto parentDef = ReadArcadeMachineDefinition(parentDefPath);
		ApplyParentDefValues(def, parentDef);
	}

	BootArcadeMachineDef(virtualMachine, def);
	TryUpdateLastBootedTime(arcadeDefFilename);
}

bool ArcadeUtils::TryBootIsoWithDongle(CPS2VM* virtualMachine, const fs::path& isoPath)
{
	std::error_code ec;
	const std::string extLower = ToLowerAscii(isoPath.extension().string());
	if((extLower != ".iso") && (extLower != ".chd"))
	{
		return false;
	}
	if(!fs::exists(isoPath, ec) || !fs::is_regular_file(isoPath, ec))
	{
		return false;
	}

	//Collect sibling .ps2 files in the disc's folder (and fall back to Play.exe dir / CWD)
	std::vector<fs::path> ps2SearchDirs;
	auto addDirUnique = [&](const fs::path& p) {
		if(p.empty()) return;
		std::error_code dec;
		if(!fs::exists(p, dec) || !fs::is_directory(p, dec)) return;
		for(const auto& existing : ps2SearchDirs)
		{
			if(existing == p) return;
			if(fs::equivalent(existing, p, dec) && !dec) return;
		}
		ps2SearchDirs.push_back(p);
	};
	fs::path parentDir = isoPath.parent_path();
	addDirUnique(parentDir);
#ifdef _WIN32
	{
		wchar_t buf[MAX_PATH * 4];
		DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
		if(len > 0 && len < std::size(buf))
		{
			addDirUnique(fs::path(buf).parent_path());
		}
	}
#elif defined(__linux__) && !defined(__ANDROID__)
	{
		char buf[PATH_MAX];
		ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
		if(len > 0)
		{
			buf[len] = '\0';
			addDirUnique(fs::path(buf).parent_path());
		}
	}
#endif
	addDirUnique(fs::current_path(ec));

	std::vector<fs::path> ps2Files;
	for(const auto& dir : ps2SearchDirs)
	{
		for(const auto& entry : fs::directory_iterator(dir, ec))
		{
			if(ec) break;
			if(entry.is_regular_file(ec) && (ToLowerAscii(entry.path().extension().string()) == ".ps2"))
			{
				ps2Files.push_back(entry.path());
			}
		}
		if(!ps2Files.empty())
		{
			break;
		}
	}
	if(ps2Files.empty())
	{
		return false;
	}
	std::sort(ps2Files.begin(), ps2Files.end());

	//Do not hijack retail PS2 console ISOs that contain SYSTEM.CNF
	try
	{
		auto opticalMedia = DiskUtils::CreateOpticalMediaFromPath(isoPath);
		auto fileSystem = opticalMedia->GetFileSystem();
		if(fileSystem && fileSystem->Open("SYSTEM.CNF"))
		{
			return false;
		}
	}
	catch(...)
	{
		return false;
	}

	//Parse valid PS2 Memory Card dongles in the sibling folder and extract their root filenames
	static constexpr const char kMcMagic[] = "Sony PS2 Memory Card Format ";
	struct PS2_DONGLE_CANDIDATE
	{
		fs::path path;
		std::set<std::string> rootFilesLower;
	};
	std::vector<PS2_DONGLE_CANDIDATE> dongles;
	for(const auto& ps2Path : ps2Files)
	{
		try
		{
			auto stream = Framework::CreateInputStdStream(ps2Path.native());
			const uint64 len = stream.GetLength();
			if((len < sizeof(CMcDumpReader::HEADER)) || (len > (64ULL * 1024 * 1024))) continue;
			std::vector<uint8> data(static_cast<size_t>(len));
			if(stream.Read(data.data(), len) != len) continue;
			if(std::memcmp(data.data(), kMcMagic, sizeof(kMcMagic) - 1) != 0) continue;

			Framework::CPtrStream ptrStream(data.data(), data.size());
			CMcDumpReader reader(ptrStream);
			auto rootDir = reader.ReadRootDirectory();
			PS2_DONGLE_CANDIDATE cand;
			cand.path = ps2Path;
			for(const auto& dirEntry : rootDir)
			{
				if(dirEntry.mode & CMcDumpReader::DF_DIRECTORY) continue;
				cand.rootFilesLower.insert(ToLowerAscii(dirEntry.name));
			}
			if(!cand.rootFilesLower.empty())
			{
				dongles.push_back(std::move(cand));
			}
		}
		catch(...)
		{
		}
	}
	if(dongles.empty())
	{
		return false;
	}

	//Match against known sys246 arcade definitions by boot executable (e.g. ac0:SE2LOAD)
	auto arcadeDefsPath = Framework::PathUtils::GetAppResourcesPath() / "arcadedefs";
	if(!fs::exists(arcadeDefsPath, ec) || !fs::is_directory(arcadeDefsPath, ec))
	{
		return false;
	}

	const std::string contextHint = ToLowerAscii(parentDir.filename().string() + " " + isoPath.filename().string());
	bool foundMatch = false;
	ARCADE_MACHINE_DEF bestDef;
	fs::path bestDonglePath;
	int bestScore = -1;

	for(const auto& entry : fs::directory_iterator(arcadeDefsPath, ec))
	{
		if(ec) break;
		if(!entry.is_regular_file(ec) || (entry.path().extension() != ".arcadedef")) continue;
		try
		{
			auto def = ReadArcadeMachineDefinition(entry.path());
			if(!def.parent.empty())
			{
				auto parentDefPath = arcadeDefsPath / (def.parent + ".arcadedef");
				if(fs::exists(parentDefPath, ec))
				{
					ApplyParentDefValues(def, ReadArcadeMachineDefinition(parentDefPath));
				}
			}
			if((def.driver != ARCADE_MACHINE_DEF::DRIVER::NAMCO_SYSTEM_246) || def.boot.empty())
			{
				continue;
			}
			std::string bootFile = def.boot;
			if(auto colonPos = bootFile.rfind(':'); colonPos != std::string::npos)
			{
				bootFile = bootFile.substr(colonPos + 1);
			}
			while(!bootFile.empty() && (bootFile.front() == '/' || bootFile.front() == '\\'))
			{
				bootFile.erase(bootFile.begin());
			}
			const std::string bootLower = ToLowerAscii(bootFile);
			if(bootLower.empty()) continue;

			for(const auto& dongle : dongles)
			{
				if(dongle.rootFilesLower.find(bootLower) == dongle.rootFilesLower.end()) continue;
				const std::string idLower = ToLowerAscii(def.id);
				const std::string dongleHint = contextHint + " " + ToLowerAscii(dongle.path.filename().string());
				int score = 100 - static_cast<int>(idLower.size());
				if(dongleHint.find(idLower) != std::string::npos)
				{
					score = 1000 + static_cast<int>(idLower.size());
				}
				if(!foundMatch || (score > bestScore))
				{
					foundMatch = true;
					bestScore = score;
					bestDef = std::move(def);
					bestDonglePath = dongle.path;
				}
			}
		}
		catch(...)
		{
		}
	}

	if(!foundMatch)
	{
		return false;
	}

	bestDef.explicitCdvdPath = isoPath;
	bestDef.explicitDonglePath = bestDonglePath;
	BootArcadeMachineDef(virtualMachine, bestDef);
	return true;
}
