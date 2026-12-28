#include "NamcoSys246Driver.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#include <limits.h>
#endif
#include "string_format.h"
#include "AppConfig.h"
#include "PS2VM.h"
#include "PS2VM_Preferences.h"
#include "../ArcadeDefinition.h"
#include "../ArcadeUtils.h"
#ifdef __ANDROID__
#include "android/ContentStream.h"
#include "android/ContentUtils.h"
#endif

#include "PtrStream.h"
#include "StdStreamUtils.h"
#include "DiskUtils.h"
#include "hdd/HddDefs.h"
#include "hdd/ApaDefs.h"
#include "discimages/ChdImageStream.h"
#include "iop/ioman/McDumpDevice.h"
#include "iop/ioman/HardDiskDumpDevice.h"
#include "saves/McDumpReader.h"
#include "iop/namco_sys246/Iop_NamcoSys246.h"
#include "iop/namco_sys246/Iop_NamcoAcCdvd.h"
#include "iop/namco_sys246/Iop_NamcoAcAta.h"
#include "iop/namco_sys246/Iop_NamcoAcRam.h"
#include "iop/namco_sys246/Iop_NamcoPadMan.h"

void CNamcoSys246Driver::PrepareEnvironment(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
	auto baseId = def.parent.empty() ? def.id : def.parent;

	//Mount CDVD
	if(!def.explicitCdvdPath.empty() || !def.cdvdFileName.empty())
	{
		fs::path cdvdPath = !def.explicitCdvdPath.empty()
		                        ? def.explicitCdvdPath
		                        : LocateImageFile(def, def.cdvdFileName, true);

		//Try to create the optical media for sanity checks (will throw exceptions on errors).
		DiskUtils::CreateOpticalMediaFromPath(cdvdPath);

		CAppConfig::GetInstance().SetPreferencePath(PREF_PS2_CDROM0_PATH, cdvdPath);

		virtualMachine->CDROM0_SyncPath();
	}

	//Mount HDD
	if(!def.hddFileName.empty())
	{
		fs::path hddPath = LocateImageFile(def, def.hddFileName, false);

		std::unique_ptr<Framework::CStream> rawHddStream;
#ifdef __ANDROID__
		if(Framework::Android::CContentUtils::IsContentPath(hddPath))
		{
			auto uri = Framework::Android::CContentUtils::BuildUriFromPath(hddPath);
			rawHddStream = std::make_unique<Framework::Android::CContentStream>(uri.c_str(), "r");
		}
		else
#endif
		{
			rawHddStream = std::make_unique<Framework::CStdStream>(hddPath.string().c_str(), "rb");
		}
		auto imageStream = std::make_unique<CChdImageStream>(std::move(rawHddStream));
		if(imageStream->GetUnitSize() != Hdd::g_sectorSize)
		{
			throw std::runtime_error(string_format("Sector size mismatch in HDD image file ('%s'). Make sure the CHD file was created with the 'createhd' option.", def.hddFileName.c_str()));
		}

		auto iopBios = dynamic_cast<CIopBios*>(virtualMachine->m_iop->m_bios.get());

		Hdd::APA_HEADER apaHeader;
		imageStream->Read(&apaHeader, sizeof(Hdd::APA_HEADER));
		imageStream->Seek(0, Framework::STREAM_SEEK_SET);
		if(apaHeader.magic == Hdd::APA_HEADER_MAGIC)
		{
			auto device = std::make_shared<Iop::Ioman::CHardDiskDumpDevice>(std::move(imageStream));
			iopBios->GetIoman()->RegisterDevice("hdd0", device);
		}
		else
		{
			//This probably has a custom filesystem, so, register the AC ATA module for raw access
			auto acAtaModule = std::make_shared<Iop::Namco::CAcAta>(*iopBios, virtualMachine->m_iop->m_ram);
			acAtaModule->SetHddStream(std::move(imageStream));
			iopBios->RegisterModule(acAtaModule);
		}
	}

	//Override mc0 device with special device reading directly from zip file
	{
		auto mcDumpContents = ReadDongleData(def);
		auto device = std::make_shared<Iop::Ioman::CMcDumpDevice>(std::move(mcDumpContents));
		auto iopBios = dynamic_cast<CIopBios*>(virtualMachine->m_iop->m_bios.get());
		iopBios->GetIoman()->RegisterDevice("mc0", device);
		iopBios->GetIoman()->RegisterDevice("ac0", device);

		//Ridge Racer 5: Arcade Battle doesn't have any FILEIO in its IOPRP
		//Assuming that the BIOS image for arcade boards is version 2.0.5
		iopBios->SetDefaultImageVersion(2050);

		auto cdvdManModule = iopBios->GetCdvdman();
		if(def.ilinkId.has_value())
		{
			cdvdManModule->SetIlinkId(def.ilinkId.value());
		}

		auto acRam = std::make_shared<Iop::Namco::CAcRam>(*iopBios, virtualMachine->m_iop->m_ram);
		iopBios->RegisterModule(acRam);
		iopBios->RegisterHleModuleReplacement("Arcade_Ext._Memory", acRam);

		auto acCdvdModule = std::make_shared<Iop::Namco::CAcCdvd>(*iopBios->GetSifman(), *cdvdManModule, virtualMachine->m_iop->m_ram, *acRam.get());
		acCdvdModule->SetOpticalMedia(virtualMachine->m_cdrom0.get());
		iopBios->RegisterModule(acCdvdModule);
		iopBios->RegisterHleModuleReplacement("ATA/ATAPI_driver", acCdvdModule);
		iopBios->RegisterHleModuleReplacement("CD/DVD_Compatible", acCdvdModule);

		//Taiko no Tatsujin loads and use these, but we don't have a proper HLE
		//for PADMAN at the version that's provided by the SYS2x6 BIOS.
		//Using our current HLE PADMAN causes the game to crash due to differences in structure layouts.
		//Bloody Roar 3 also loads PADMAN and expects some response from it.
		//Just provide a dummy module instead to make sure loading succeeds.
		//Games rely on JVS for input anyways, so, it shouldn't be a problem if they can't use PADMAN.
		auto padManModule = std::make_shared<Iop::Namco::CPadMan>();
		iopBios->RegisterHleModuleReplacement("rom0:PADMAN", padManModule);
		iopBios->RegisterHleModuleReplacement("rom0:SIO2MAN", padManModule);

		{
			auto namcoArcadeModule = std::make_shared<Iop::Namco::CSys246>(*iopBios->GetSifman(), *iopBios->GetSifcmd(), *acRam, def.id);
			iopBios->RegisterModule(namcoArcadeModule);
			iopBios->RegisterHleModuleReplacement("rom0:DAEMON", namcoArcadeModule);
			virtualMachine->m_pad->InsertListener(namcoArcadeModule.get());
			for(const auto& buttonDefPair : def.buttons)
			{
				const auto& buttonPair = buttonDefPair.second;
				assert(buttonPair.first == -1);
				namcoArcadeModule->SetButton(buttonDefPair.first, buttonPair.second);
			}
			switch(def.inputMode)
			{
			case ARCADE_MACHINE_DEF::INPUT_MODE::LIGHTGUN:
				virtualMachine->SetGunListener(namcoArcadeModule.get());
				namcoArcadeModule->SetJvsMode(Iop::Namco::CSys246::JVS_MODE::LIGHTGUN);
				namcoArcadeModule->SetScreenPosXform(def.screenPosXform);
				break;
			case ARCADE_MACHINE_DEF::INPUT_MODE::DRUM:
				namcoArcadeModule->SetJvsMode(Iop::Namco::CSys246::JVS_MODE::DRUM);
				break;
			case ARCADE_MACHINE_DEF::INPUT_MODE::DRIVE:
				namcoArcadeModule->SetJvsMode(Iop::Namco::CSys246::JVS_MODE::DRIVE);
				break;
			case ARCADE_MACHINE_DEF::INPUT_MODE::TOUCH:
				virtualMachine->SetTouchListener(namcoArcadeModule.get());
				namcoArcadeModule->SetJvsMode(Iop::Namco::CSys246::JVS_MODE::TOUCH);
				namcoArcadeModule->SetScreenPosXform(def.screenPosXform);
				break;
			default:
				break;
			}

			if(!def.boardId.empty())
			{
				namcoArcadeModule->SetBoardId(def.boardId);
			}
		}
	}

	virtualMachine->SetEeFrequencyScale(def.eeFreqScaleNumerator, def.eeFreqScaleDenominator);
	if((def.eeFreqScaleNumerator != 1) || (def.eeFreqScaleDenominator != 1))
	{
		//Adjust SPU sampling rate with EE frequency scale. Not quite sure this is right.
		uint32 baseSamplingRate = Iop::Spu2::CCore::DEFAULT_BASE_SAMPLING_RATE * def.eeFreqScaleNumerator / def.eeFreqScaleDenominator;
		virtualMachine->m_iop->m_spu2.GetCore(0)->SetBaseSamplingRate(baseSamplingRate);
		virtualMachine->m_iop->m_spu2.GetCore(1)->SetBaseSamplingRate(baseSamplingRate);
	}
}

void CNamcoSys246Driver::Launch(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	//Boot mc0:/BOOT (from def)
	virtualMachine->m_ee->m_os->BootFromVirtualPath(def.boot.c_str(), {"DANGLE"});
}

namespace
{
	std::string ToLowerAsciiStr(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(),
		               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	std::string ExtractBootFileName(const std::string& bootPath)
	{
		std::string name = bootPath;
		if(auto colonPos = name.rfind(':'); colonPos != std::string::npos)
		{
			name = name.substr(colonPos + 1);
		}
		while(!name.empty() && (name.front() == '/' || name.front() == '\\'))
		{
			name.erase(name.begin());
		}
		return name;
	}

	bool ReadRawFileBytes(const fs::path& filePath, std::vector<uint8>& outData)
	{
		try
		{
			std::unique_ptr<Framework::CStream> inputStream;
#ifdef __ANDROID__
			if(Framework::Android::CContentUtils::IsContentPath(filePath))
			{
				auto uri = Framework::Android::CContentUtils::BuildUriFromPath(filePath);
				inputStream = std::make_unique<Framework::Android::CContentStream>(uri.c_str(), "r");
			}
			else
#endif
			{
				if(!fs::exists(filePath) || !fs::is_regular_file(filePath))
				{
					return false;
				}
				inputStream = std::make_unique<Framework::CStdStream>(Framework::CreateInputStdStream(filePath.native()));
			}
			const uint64 fileSize = inputStream->GetLength();
			//PS2 memory card dongle dumps are ~8MB (8,650,752 bytes with ECC or 8,388,608 raw); cap at 64MB for safety
			if((fileSize < sizeof(CMcDumpReader::HEADER)) || (fileSize > (64ULL * 1024 * 1024)))
			{
				return false;
			}
			outData.resize(static_cast<size_t>(fileSize));
			const uint64 bytesRead = inputStream->Read(outData.data(), fileSize);
			if(bytesRead != fileSize)
			{
				outData.clear();
				return false;
			}
			return true;
		}
		catch(...)
		{
			outData.clear();
			return false;
		}
	}

	bool IsValidPs2DongleData(const std::vector<uint8>& data)
	{
		static constexpr const char kMcMagic[] = "Sony PS2 Memory Card Format ";
		if(data.size() < sizeof(CMcDumpReader::HEADER))
		{
			return false;
		}
		return std::memcmp(data.data(), kMcMagic, sizeof(kMcMagic) - 1) == 0;
	}

	bool DongleContainsBootFile(const std::vector<uint8>& data, const std::string& bootFileName)
	{
		if(bootFileName.empty() || !IsValidPs2DongleData(data))
		{
			return false;
		}
		try
		{
			Framework::CPtrStream ptrStream(data.data(), data.size());
			CMcDumpReader reader(ptrStream);
			auto rootDir = reader.ReadRootDirectory();
			const std::string targetLower = ToLowerAsciiStr(bootFileName);
			for(const auto& entry : rootDir)
			{
				if(entry.mode & CMcDumpReader::DF_DIRECTORY) continue;
				if(ToLowerAsciiStr(entry.name) == targetLower)
				{
					return true;
				}
			}
		}
		catch(...)
		{
		}
		return false;
	}

	std::vector<fs::path> CollectFilesByExtension(const fs::path& dirPath, const std::string& lowerExt)
	{
		std::vector<fs::path> matches;
		std::error_code ec;
		if(!fs::exists(dirPath, ec) || !fs::is_directory(dirPath, ec))
		{
			return matches;
		}
		for(const auto& entry : fs::directory_iterator(dirPath, ec))
		{
			if(ec) break;
			if(!entry.is_regular_file(ec)) continue;
			if(ToLowerAsciiStr(entry.path().extension().string()) == lowerExt)
			{
				matches.push_back(entry.path());
			}
		}
		std::sort(matches.begin(), matches.end());
		return matches;
	}

	fs::path GetExecutableDir()
	{
#ifdef _WIN32
		wchar_t buf[MAX_PATH * 4];
		DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
		if(len > 0 && len < std::size(buf))
		{
			return fs::path(buf).parent_path();
		}
#elif defined(__linux__) && !defined(__ANDROID__)
		char buf[PATH_MAX];
		ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
		if(len > 0)
		{
			buf[len] = '\0';
			return fs::path(buf).parent_path();
		}
#endif
		std::error_code ec;
		return fs::current_path(ec);
	}

	std::vector<fs::path> GetLocalAppDirs()
	{
		std::vector<fs::path> dirs;
#ifndef __ANDROID__
		auto addUnique = [&](const fs::path& p) {
			if(p.empty()) return;
			std::error_code ec;
			if(!fs::exists(p, ec) || !fs::is_directory(p, ec)) return;
			for(const auto& existing : dirs)
			{
				if(fs::equivalent(existing, p, ec) && !ec) return;
				if(existing == p) return;
			}
			dirs.push_back(p);
		};
		const fs::path exeDir = GetExecutableDir();
		addUnique(exeDir);
		std::error_code ec;
		addUnique(fs::current_path(ec));
#endif
		return dirs;
	}

	std::vector<fs::path> GetArcadeRomSearchRoots(const fs::path& primaryArcadeRomPath)
	{
		std::vector<fs::path> roots;
		auto addUnique = [&](const fs::path& p) {
			if(p.empty()) return;
			std::error_code ec;
			for(const auto& existing : roots)
			{
				if(existing == p) return;
				if(fs::exists(existing, ec) && fs::exists(p, ec) && fs::equivalent(existing, p, ec) && !ec) return;
			}
			roots.push_back(p);
		};
		addUnique(primaryArcadeRomPath);
		for(const auto& localDir : GetLocalAppDirs())
		{
			addUnique(localDir / "arcaderoms");
			addUnique(localDir);
		}
		return roots;
	}
}

std::vector<uint8> CNamcoSys246Driver::ReadDongleData(const ARCADE_MACHINE_DEF& def)
{
	if(!def.explicitDonglePath.empty())
	{
		std::vector<uint8> dongleData;
		if(ReadRawFileBytes(def.explicitDonglePath, dongleData) && IsValidPs2DongleData(dongleData))
		{
			return dongleData;
		}
		throw std::runtime_error(string_format("Failed to read PS2 dongle file '%s'.",
		                                       def.explicitDonglePath.string().c_str()));
	}

	struct DONGLE_SEARCH_INFO
	{
		std::string archiveFileName;
		std::string donglePath;
	};

	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
	const auto searchRoots = GetArcadeRomSearchRoots(arcadeRomPath);
	const auto localAppDirs = GetLocalAppDirs();

	std::vector<DONGLE_SEARCH_INFO> dongleSearchInfos;
	dongleSearchInfos.push_back({def.id + ".zip", def.dongleFileName});
	if(!def.parent.empty())
	{
		dongleSearchInfos.push_back({def.parent + ".zip", string_format("%s/%s", def.id.c_str(), def.dongleFileName.c_str())});
	}

	for(const auto& dongleSearchInfo : dongleSearchInfos)
	{
		std::vector<fs::path> candidatePaths;
		for(const auto& root : searchRoots)
		{
			candidatePaths.push_back(root / dongleSearchInfo.archiveFileName);
		}
#ifdef __ANDROID__
		if(auto safPath = ArcadeUtils::FindAndroidArcadeRomFile("", dongleSearchInfo.archiveFileName); !safPath.empty())
		{
			candidatePaths.push_back(safPath);
		}
#endif
		for(const auto& arcadeRomArchivePath : candidatePaths)
		{
			try
			{
				std::unique_ptr<Framework::CStream> inputStream;
#ifdef __ANDROID__
				if(Framework::Android::CContentUtils::IsContentPath(arcadeRomArchivePath))
				{
					auto uri = Framework::Android::CContentUtils::BuildUriFromPath(arcadeRomArchivePath);
					inputStream = std::make_unique<Framework::Android::CContentStream>(uri.c_str(), "r");
				}
				else
#endif
				{
					inputStream = std::make_unique<Framework::CStdStream>(Framework::CreateInputStdStream(arcadeRomArchivePath.native()));
				}
				Framework::CZipArchiveReader archiveReader(*inputStream);
				auto header = archiveReader.GetFileHeader(dongleSearchInfo.donglePath.c_str());
				if(!header)
				{
					continue;
				}
				auto fileStream = archiveReader.BeginReadFile(dongleSearchInfo.donglePath.c_str());
				std::vector<uint8> dongleData;
				dongleData.resize(header->uncompressedSize);
				fileStream->Read(dongleData.data(), header->uncompressedSize);
				return dongleData;
			}
			catch(...)
			{
				//Something went wrong, continue with next search path...
			}
		}
	}

	//Fallback: raw .ps2 memory card dongle (or uncompressed dongle file) in arcaderoms/<id>/, <id>.ps2, or Play.exe dir
	std::vector<fs::path> rawCandidates;
	std::vector<std::string> searchDirs;
	searchDirs.push_back(def.id);
	if(!def.parent.empty())
	{
		searchDirs.push_back(def.parent);
	}
	for(const auto& root : searchRoots)
	{
		for(const auto& dirName : searchDirs)
		{
			if(!def.dongleFileName.empty())
			{
				rawCandidates.push_back(root / dirName / def.dongleFileName);
			}
			rawCandidates.push_back(root / (dirName + ".ps2"));
			auto ps2Files = CollectFilesByExtension(root / dirName, ".ps2");
			rawCandidates.insert(rawCandidates.end(), ps2Files.begin(), ps2Files.end());
		}
	}
	//Also check flat files placed directly alongside Play.exe / CWD
	for(const auto& localDir : localAppDirs)
	{
		if(!def.dongleFileName.empty())
		{
			rawCandidates.push_back(localDir / def.dongleFileName);
		}
		auto flatPs2 = CollectFilesByExtension(localDir, ".ps2");
		rawCandidates.insert(rawCandidates.end(), flatPs2.begin(), flatPs2.end());
	}
#ifdef __ANDROID__
	for(const auto& dirName : searchDirs)
	{
		if(!def.dongleFileName.empty())
		{
			if(auto safRaw = ArcadeUtils::FindAndroidArcadeRomFile(dirName, def.dongleFileName); !safRaw.empty())
			{
				rawCandidates.push_back(safRaw);
			}
		}
		if(auto safNamedPs2 = ArcadeUtils::FindAndroidArcadeRomFile("", dirName + ".ps2"); !safNamedPs2.empty())
		{
			rawCandidates.push_back(safNamedPs2);
		}
		if(auto safPs2 = ArcadeUtils::FindAndroidArcadeRomFileByExtension(dirName, ".ps2"); !safPs2.empty())
		{
			rawCandidates.push_back(safPs2);
		}
	}
	if(auto safFlatPs2 = ArcadeUtils::FindAndroidArcadeRomFileByExtension("", ".ps2"); !safFlatPs2.empty())
	{
		rawCandidates.push_back(safFlatPs2);
	}
#endif

	const std::string bootFileName = ExtractBootFileName(def.boot);
	std::vector<uint8> fallbackValidDongle;
	for(const auto& rawPath : rawCandidates)
	{
		std::vector<uint8> candidateData;
		if(!ReadRawFileBytes(rawPath, candidateData) || !IsValidPs2DongleData(candidateData))
		{
			continue;
		}
		if(bootFileName.empty() || DongleContainsBootFile(candidateData, bootFileName))
		{
			return candidateData;
		}
		if(fallbackValidDongle.empty())
		{
			fallbackValidDongle = std::move(candidateData);
		}
	}
	if(!fallbackValidDongle.empty())
	{
		return fallbackValidDongle;
	}

	auto message = string_format("Failed to find file '%s' (or a .ps2 dongle) in archive(s)/folder(s):\n", def.dongleFileName.c_str());
	for(const auto& dongleSearchInfo : dongleSearchInfos)
	{
		message += string_format("- %s (%s)\n", dongleSearchInfo.archiveFileName.c_str(), dongleSearchInfo.donglePath.c_str());
	}
	message += string_format("- %s/*.ps2\n", def.id.c_str());
	throw std::runtime_error(message);
}

fs::path CNamcoSys246Driver::LocateImageFile(const ARCADE_MACHINE_DEF& def, const std::string& fileName, bool allowIsoFallback)
{
	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
	const auto searchRoots = GetArcadeRomSearchRoots(arcadeRomPath);
	const auto localAppDirs = GetLocalAppDirs();

	std::vector<std::string> imageSearchPaths;
	imageSearchPaths.push_back(def.id);
	if(!def.parent.empty())
	{
		imageSearchPaths.push_back(def.parent);
	}

	//1. Exact filename (e.g. gsd1dvd0.chd) in arcaderoms/<id>/, Play.exe dir/<id>/, or flat in Play.exe dir / CWD
	for(const auto& root : searchRoots)
	{
		for(const auto& imageSearchPath : imageSearchPaths)
		{
			fs::path imagePath = root / imageSearchPath / fileName;
			if(fs::exists(imagePath))
			{
				return imagePath;
			}
		}
	}
	for(const auto& localDir : localAppDirs)
	{
		fs::path flatImage = localDir / fileName;
		if(fs::exists(flatImage))
		{
			return flatImage;
		}
	}
#ifdef __ANDROID__
	for(const auto& imageSearchPath : imageSearchPaths)
	{
		if(auto safPath = ArcadeUtils::FindAndroidArcadeRomFile(imageSearchPath, fileName); !safPath.empty())
		{
			return safPath;
		}
	}
	if(fs::exists(arcadeRomPath / fileName))
	{
		return arcadeRomPath / fileName;
	}
	if(auto safFlatPath = ArcadeUtils::FindAndroidArcadeRomFile("", fileName); !safFlatPath.empty())
	{
		return safFlatPath;
	}
#endif

	//2. Fallback: accept .iso disc image in arcaderoms/<id>/, Play.exe dir/<id>/, or flat in Play.exe dir / CWD
	if(allowIsoFallback)
	{
		auto pickLargest = [](const std::vector<fs::path>& files) -> fs::path {
			std::error_code ec;
			auto bestIt = std::max_element(files.begin(), files.end(), [&](const fs::path& a, const fs::path& b) {
				return fs::file_size(a, ec) < fs::file_size(b, ec);
			});
			return *bestIt;
		};

		const std::string isoFileName = fs::path(fileName).stem().string() + ".iso";
		for(const auto& root : searchRoots)
		{
			for(const auto& imageSearchPath : imageSearchPaths)
			{
				fs::path exactIso = root / imageSearchPath / isoFileName;
				if(fs::exists(exactIso))
				{
					return exactIso;
				}
				auto isoFiles = CollectFilesByExtension(root / imageSearchPath, ".iso");
				if(!isoFiles.empty())
				{
					return pickLargest(isoFiles);
				}
			}
		}
		for(const auto& localDir : localAppDirs)
		{
			fs::path flatExactIso = localDir / isoFileName;
			if(fs::exists(flatExactIso))
			{
				return flatExactIso;
			}
			auto flatIsos = CollectFilesByExtension(localDir, ".iso");
			if(!flatIsos.empty())
			{
				return pickLargest(flatIsos);
			}
		}
#ifdef __ANDROID__
		for(const auto& imageSearchPath : imageSearchPaths)
		{
			if(auto safIso = ArcadeUtils::FindAndroidArcadeRomFile(imageSearchPath, isoFileName); !safIso.empty())
			{
				return safIso;
			}
			if(auto safAnyIso = ArcadeUtils::FindAndroidArcadeRomFileByExtension(imageSearchPath, ".iso"); !safAnyIso.empty())
			{
				return safAnyIso;
			}
		}
		if(fs::exists(arcadeRomPath / isoFileName))
		{
			return arcadeRomPath / isoFileName;
		}
		if(auto safFlatIso = ArcadeUtils::FindAndroidArcadeRomFile("", isoFileName); !safFlatIso.empty())
		{
			return safFlatIso;
		}
		if(auto safFlatAnyIso = ArcadeUtils::FindAndroidArcadeRomFileByExtension("", ".iso"); !safFlatAnyIso.empty())
		{
			return safFlatAnyIso;
		}
#endif
	}

	auto message = string_format("Failed to find file '%s'%s in location(s):\n",
	                             fileName.c_str(), allowIsoFallback ? " (or .iso)" : "");
	for(const auto& imageSearchPath : imageSearchPaths)
	{
		message += string_format("- %s\n", imageSearchPath.c_str());
	}
	throw std::runtime_error(message);
}
