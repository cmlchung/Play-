#include "NamcoSys147Driver.h"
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

#include "iop/namco_sys147/Iop_NamcoNANDDevice.h"
#include "iop/namco_sys147/Iop_NamcoSys147.h"

void CNamcoSys147Driver::PrepareEnvironment(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	auto baseId = def.parent.empty() ? def.id : def.parent;
	fs::path arcadeRomPath = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);

	fs::path nandPath = arcadeRomPath / baseId / def.nandFileName;
	bool nandFound = fs::exists(nandPath);
#ifdef __ANDROID__
	if(!nandFound)
	{
		if(auto safPath = ArcadeUtils::FindAndroidArcadeRomFile(baseId, def.nandFileName); !safPath.empty())
		{
			nandPath = safPath;
			nandFound = true;
		}
		else if(fs::exists(arcadeRomPath / def.nandFileName))
		{
			nandPath = arcadeRomPath / def.nandFileName;
			nandFound = true;
		}
		else if(auto safFlatPath = ArcadeUtils::FindAndroidArcadeRomFile("", def.nandFileName); !safFlatPath.empty())
		{
			nandPath = safFlatPath;
			nandFound = true;
		}
	}
#endif
	if(!nandFound)
	{
		throw std::runtime_error(string_format("Failed to find '%s' in game's directory.", def.nandFileName.c_str()));
	}

	auto iopBios = dynamic_cast<CIopBios*>(virtualMachine->m_iop->m_bios.get());
	for(const auto& mount : def.nandMounts)
	{
		std::unique_ptr<Framework::CStream> nandStream;
#ifdef __ANDROID__
		if(Framework::Android::CContentUtils::IsContentPath(nandPath))
		{
			auto uri = Framework::Android::CContentUtils::BuildUriFromPath(nandPath);
			nandStream = std::make_unique<Framework::Android::CContentStream>(uri.c_str(), "r");
		}
		else
#endif
		{
			nandStream = std::make_unique<Framework::CStdStream>(nandPath.string().c_str(), "rb");
		}
		iopBios->GetIoman()->RegisterDevice(mount.first.c_str(), std::make_shared<Iop::Namco::CNamcoNANDDevice>(std::move(nandStream), mount.second));
	}

	{
		auto sys147Module = std::make_shared<Iop::Namco::CSys147>(*iopBios->GetSifman(), def.id);
		switch(def.ioMode)
		{
		case ARCADE_MACHINE_DEF::IO_MODE::SYS147_AI:
			sys147Module->SetIoMode(Iop::Namco::CSys147::IO_MODE::AI);
			break;
		default:
			assert(false);
			break;
		}
		iopBios->RegisterModule(sys147Module);
		iopBios->RegisterHleModuleReplacement("S147LINK", sys147Module);
		virtualMachine->m_pad->InsertListener(sys147Module.get());
		for(const auto& button : def.buttons)
		{
			sys147Module->SetButton(button.first, button.second.first, button.second.second);
		}
	}
}

void CNamcoSys147Driver::Launch(CPS2VM* virtualMachine, const ARCADE_MACHINE_DEF& def)
{
	virtualMachine->m_ee->m_os->BootFromVirtualPath(def.boot.c_str(), {});
}
