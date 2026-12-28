#pragma once

#include <string>
#include "filesystem_def.h"

class CPS2VM;

namespace ArcadeUtils
{
	void RegisterArcadeMachines();
	void BootArcadeMachine(CPS2VM*, const fs::path&);
	bool TryBootIsoWithDongle(CPS2VM*, const fs::path&);
	bool DoesArcadeDefExist(const fs::path&);

#ifdef __ANDROID__
	void ClearAndroidArcadeRomFiles();
	void RegisterAndroidArcadeRomFile(const std::string& relativePath, const std::string& fileUri);
	fs::path FindAndroidArcadeRomFile(const std::string& subDir, const std::string& fileName);
	fs::path FindAndroidArcadeRomFileByExtension(const std::string& subDir, const std::string& extension);
#endif
}
