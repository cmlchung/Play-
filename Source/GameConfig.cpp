#include "GameConfig.h"
#include "xml/Node.h"
#include "xml/Parser.h"
#include "xml/FilteringNodeIterator.h"
#include "PathUtils.h"
#include "StdStreamUtils.h"
#ifdef __ANDROID__
#include "android/AssetStream.h"
#endif
#include "AppConfig.h"
#include "Log.h"
#include "PS2VM.h"
#include "PS2VM_Preferences.h"
#include "ee/EeExecutor.h"
#include "ee/VuExecutor.h"
#include <algorithm>
#include <cstring>

#define LOG_NAME "GameConfig"

#define GAMECONFIG_FILENAME "GameConfig.xml"

template <typename BlockKeyType>
static std::optional<BlockKeyType> ParseBlockKey(const char* blockKeyString)
{
	BlockKeyType blockKey;
	int parseCount = sscanf(blockKeyString, "%08X%08X%08X%08X;%d",
	                        &blockKey.first.nV[3], &blockKey.first.nV[2],
	                        &blockKey.first.nV[1], &blockKey.first.nV[0],
	                        &blockKey.second);
	if(parseCount == 5)
	{
		return std::optional<BlockKeyType>(blockKey);
	}
	else
	{
		return std::optional<BlockKeyType>();
	}
}

static void ApplySe2LoadLockstepDelayPatch(CPS2VM& virtualMachine)
{
	const int configuredDelay = CAppConfig::GetInstance().GetPreferenceInteger(PREF_PS2_ARCADE_LOCKSTEP_DELAY);
	if(configuredDelay <= 0)
	{
		return;
	}

	const char* executableName = virtualMachine.m_ee->m_os->GetExecutableName();
	if(!executableName || strcmp(executableName, "SE2LOAD") != 0)
	{
		return;
	}

	auto* eeRam = virtualMachine.m_ee->m_ram;
	if(!eeRam)
	{
		return;
	}

	auto readWord = [eeRam](uint32 address) -> uint32 {
		return *reinterpret_cast<const uint32*>(eeRam + address);
	};
	auto writeWord = [eeRam](uint32 address, uint32 value) {
		*reinterpret_cast<uint32*>(eeRam + address) = value;
	};

	// Verify SE2LOAD netcode signatures before patching (compatible with gundzaft2, gundzaft2p, gundzaft2pf)
	if(readWord(0x002f5600) != 0x2489ffff ||
	   readWord(0x002f5650) != 0x03e00008 ||
	   readWord(0x002c6e6c) != 0x24040002 ||
	   readWord(0x002c6e78) != 0x24040005 ||
	   readWord(0x002f9110) != 0x2405000b ||
	   readWord(0x002fa4b8) != 0x10400004 ||
	   readWord(0x002fa4c4) != 0x0c0bf718 ||
	   readWord(0x002fdc70) != 0x804202bf ||
	   readWord(0x002fdc80) != 0x0c0bf704)
	{
		CLog::GetInstance().Warn(LOG_NAME, "SE2LOAD lockstep delay patch skipped: opcode signature mismatch.\r\n");
		return;
	}

	const uint32 delayFrames = static_cast<uint32>(std::clamp(configuredDelay, 1, 24));
	const uint32 cushionFrames = (delayFrames >= 10) ? 5u : 2u;
	const uint32 maxDelayFrames = static_cast<uint32>(std::min<uint32>(24u, delayFrames + cushionFrames));

	// 0x002f5600: Keep vanilla batch_size=2 (avoids doubling 4P AVETCP/IOP packet rate),
	// set target/min=delayFrames with upward auto-adjust cushion (+2f low ping, +5f high ping),
	// and clear the stall-frame input latch word at 0x000f4000 on session init.
	writeWord(0x002f5600, 0x3c030063);                    // lui   v1, 0x0063
	writeWord(0x002f5604, 0x24050002);                    // addiu a1, zero, 2  ; vanilla batch_size = 2
	writeWord(0x002f5608, 0x24060000 | delayFrames);      // addiu a2, zero, delayFrames
	writeWord(0x002f560c, 0x24070000 | maxDelayFrames);   // addiu a3, zero, maxDelayFrames
	writeWord(0x002f5610, 0xa06502bf);                    // sb    a1, 703(v1)  ; batch_size = 2
	writeWord(0x002f5614, 0xa06602c2);                    // sb    a2, 706(v1)  ; target_delay = D
	writeWord(0x002f5618, 0xa06702c3);                    // sb    a3, 707(v1)  ; hard_max_delay = min(24, D+cushion)
	writeWord(0x002f561c, 0xa06702c4);                    // sb    a3, 708(v1)  ; auto_max_delay = min(24, D+cushion)
	writeWord(0x002f5620, 0xa06602c5);                    // sb    a2, 709(v1)  ; auto_min_delay = D
	writeWord(0x002f5624, 0x3c08000f);                    // lui   t0, 0x000f
	writeWord(0x002f5628, 0xad004000);                    // sw    zero, 0x4000(t0) ; clear g_stallLatch
	writeWord(0x002f562c, 0x03e00008);                    // jr    ra
	writeWord(0x002f5630, 0xa06002f1);                    // sb    zero, 753(v1)

	// Clear writable latch word on separate 16 KB-aligned page (avoids JIT page-fault invalidation on 0x000f0000)
	writeWord(0x000f4000, 0x00000000);

	// 0x000f0000: State 6 VSync input hook:
	// - When stalled (can_produce == 0): latch newly pressed rising edges from 0x005e8b78 into 0x000f4000
	//   for both buttons and directions, clearing opposite directional axes (R<->L, D<->U) so flips never collide.
	// - When unstalled: run catch-up producer (up to 2 local inputs/VSync while local_lead < target_delay).
	writeWord(0x000f0000, 0x27bdfff0);                    // addiu sp, sp, -16
	writeWord(0x000f0004, 0xffbf0000);                    // sd    ra, 0(sp)
	writeWord(0x000f0008, 0x0c0bf708);                    // jal   0x002fdc20       ; can_produce()
	writeWord(0x000f000c, 0x00000000);                    // nop
	writeWord(0x000f0010, 0x14400011);                    // bne   v0, zero, 0x000f0058
	writeWord(0x000f0014, 0x00000000);                    // nop
	writeWord(0x000f0018, 0x3c08005f);                    // lui   t0, 0x005f
	writeWord(0x000f001c, 0x8d088b78);                    // lw    t0, -29832(t0)   ; 0x005e8b78 rising edges
	writeWord(0x000f0020, 0x3108ffff);                    // andi  t0, t0, 0xffff
	writeWord(0x000f0024, 0x11000014);                    // beq   t0, zero, 0x000f0078
	writeWord(0x000f0028, 0x3c0c000f);                    // lui   t4, 0x000f       ; delay slot
	writeWord(0x000f002c, 0x8d894000);                    // lw    t1, 0x4000(t4)   ; g_stallLatch
	writeWord(0x000f0030, 0x310a0005);                    // andi  t2, t0, 0x0005   ; Right(1) | Down(4)
	writeWord(0x000f0034, 0x000a5040);                    // sll   t2, t2, 1        ; -> Left(2) | Up(8)
	writeWord(0x000f0038, 0x310b000a);                    // andi  t3, t0, 0x000a   ; Left(2) | Up(8)
	writeWord(0x000f003c, 0x000b5842);                    // srl   t3, t3, 1        ; -> Right(1) | Down(4)
	writeWord(0x000f0040, 0x014b5025);                    // or    t2, t2, t3       ; opposite-dir mask
	writeWord(0x000f0044, 0x01405027);                    // nor   t2, t2, zero     ; ~opp
	writeWord(0x000f0048, 0x012a4824);                    // and   t1, t1, t2       ; clear opposite latched dir
	writeWord(0x000f004c, 0x01284825);                    // or    t1, t1, t0       ; merge rising edges
	writeWord(0x000f0050, 0x10000009);                    // beq   zero, zero, 0x000f0078
	writeWord(0x000f0054, 0xad894000);                    // sw    t1, 0x4000(t4)   ; delay slot: store latch
	writeWord(0x000f0058, 0x0c0bf718);                    // jal   0x002fdc60       ; produce #1
	writeWord(0x000f005c, 0x00000000);                    // nop
	writeWord(0x000f0060, 0x0c0bf708);                    // jal   0x002fdc20       ; still behind target_delay?
	writeWord(0x000f0064, 0x00000000);                    // nop
	writeWord(0x000f0068, 0x10400003);                    // beq   v0, zero, 0x000f0078
	writeWord(0x000f006c, 0x00000000);                    // nop
	writeWord(0x000f0070, 0x0c0bf718);                    // jal   0x002fdc60       ; produce #2 (catch-up)
	writeWord(0x000f0074, 0x00000000);                    // nop
	writeWord(0x000f0078, 0xdfbf0000);                    // ld    ra, 0(sp)
	writeWord(0x000f007c, 0x03e00008);                    // jr    ra
	writeWord(0x000f0080, 0x27bd0010);                    // addiu sp, sp, 16

	// 0x000f0088: read_pad_with_latch (called from 0x002fdc80):
	// Reads live pad 0x005e8b70 and merges any stall-latched taps (clearing latched dirs that oppose live held dirs),
	// then clears g_stallLatch so each tap is consumed exactly once.
	writeWord(0x000f0088, 0x3c02005f);                    // lui   v0, 0x005f
	writeWord(0x000f008c, 0x8c428b70);                    // lw    v0, -29840(v0)   ; 0x005e8b70 live pad
	writeWord(0x000f0090, 0x3c0c000f);                    // lui   t4, 0x000f
	writeWord(0x000f0094, 0x8d894000);                    // lw    t1, 0x4000(t4)   ; g_stallLatch
	writeWord(0x000f0098, 0x1120000a);                    // beq   t1, zero, 0x000f00c4
	writeWord(0x000f009c, 0x00000000);                    // nop
	writeWord(0x000f00a0, 0xad804000);                    // sw    zero, 0x4000(t4) ; consume latch
	writeWord(0x000f00a4, 0x304a0005);                    // andi  t2, v0, 0x0005   ; live Right | Down
	writeWord(0x000f00a8, 0x000a5040);                    // sll   t2, t2, 1        ; -> opp Left | Up
	writeWord(0x000f00ac, 0x304b000a);                    // andi  t3, v0, 0x000a   ; live Left | Up
	writeWord(0x000f00b0, 0x000b5842);                    // srl   t3, t3, 1        ; -> opp Right | Down
	writeWord(0x000f00b4, 0x014b5025);                    // or    t2, t2, t3       ; opp mask of live held dirs
	writeWord(0x000f00b8, 0x01405027);                    // nor   t2, t2, zero     ; ~opp
	writeWord(0x000f00bc, 0x012a4824);                    // and   t1, t1, t2       ; drop conflicting latched dir
	writeWord(0x000f00c0, 0x00491025);                    // or    v0, v0, t1       ; merge latched taps
	writeWord(0x000f00c4, 0x03e00008);                    // jr    ra
	writeWord(0x000f00c8, 0x00000000);                    // nop

	// Patch lobby-to-session target_delay (keeping batch_size=2), hard_max init, State 6 hook, pending cap, and pad reader
	writeWord(0x002c6e78, 0x24040000 | delayFrames);      // addiu a0, zero, D   (target_delay = D)
	writeWord(0x002f9110, 0x24050000 | maxDelayFrames);   // addiu a1, zero, max (hard_max_delay = min(24, D+cushion))
	writeWord(0x002fa4b8, 0x00000000);                    // nop                 (always invoke State 6 input hook)
	writeWord(0x002fa4c4, 0x0c03c000);                    // jal   0x000f0000    (stall-latch + catch-up producer)
	writeWord(0x002fdc70, 0x24020004);                    // addiu v0, zero, 4   (allow up to 4 entries/batch on startup catch-up)
	writeWord(0x002fdc80, 0x0c03c022);                    // jal   0x000f0088    (read_pad_with_latch)

	CLog::GetInstance().Print(LOG_NAME, "Applied SE2LOAD asymmetric lockstep delay patch (delay = %u..%u frames, batch = 2, stall input latch = on).\r\n", delayFrames, maxDelayFrames);
}

void CGameConfig::ApplyGameConfig(CPS2VM& virtualMachine)
{
	ApplySe2LoadLockstepDelayPatch(virtualMachine);

	std::unique_ptr<Framework::Xml::CNode> document;
	try
	{
#ifdef __ANDROID__
		Framework::Android::CAssetStream inputStream(GAMECONFIG_FILENAME);
#else
		auto gameConfigPath = Framework::PathUtils::GetAppResourcesPath() / GAMECONFIG_FILENAME;
		Framework::CStdStream inputStream(Framework::CreateInputStdStream(gameConfigPath.native()));
#endif
		document = Framework::Xml::CParser::ParseDocument(inputStream);
		if(!document) return;
	}
	catch(const std::exception& exception)
	{
		CLog::GetInstance().Warn(LOG_NAME, "Failed to open game config file: %s.\r\n", exception.what());
		return;
	}

	auto gameConfigsNode = document->Select("GameConfigs");
	if(!gameConfigsNode)
	{
		return;
	}

	CEeExecutor::BlockFpRoundingModeMap blockFpRoundingModes;
	CEeExecutor::BlockFpUseAccurateAddSubSet blockFpUseAccurateAddSub;
	CEeExecutor::IdleLoopBlockMap idleLoopBlocks;
	CVuExecutor::BlockNoClampingSet blockNoClamping;

	const char* executableName = virtualMachine.m_ee->m_os->GetExecutableName();
	auto eeExecutor = static_cast<CEeExecutor*>(virtualMachine.m_ee->m_EE.m_executor.get());
	auto vu1Executor = static_cast<CVuExecutor*>(virtualMachine.m_ee->m_vpu1->GetContext().m_executor.get());
	auto eeRam = virtualMachine.m_ee->m_ram;

	for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigsNode, "GameConfig");
	    !itNode.IsEnd(); itNode++)
	{
		auto gameConfigNode = (*itNode);

		const char* executable = gameConfigNode->GetAttribute("Executable");
		if(!executable) continue;

		if(strcmp(executable, executableName)) continue;

		//Found the right executable, apply config

		for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigNode, "Patch");
		    !itNode.IsEnd(); itNode++)
		{
			auto patch = (*itNode);

			const char* addressString = patch->GetAttribute("Address");
			const char* valueString = patch->GetAttribute("Value");

			if(!addressString) continue;
			if(!valueString) continue;

			uint32 value = 0, address = 0;
			if(sscanf(addressString, "%x", &address) == 0) continue;
			if(sscanf(valueString, "%x", &value) == 0) continue;

			*reinterpret_cast<uint32*>(eeRam + address) = value;
		}

		for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigNode, "BlockFpRoundingMode");
		    !itNode.IsEnd(); itNode++)
		{
			auto node = (*itNode);

			const char* addressString = node->GetAttribute("Address");
			const char* modeString = node->GetAttribute("Mode");

			if(!addressString) continue;
			if(!modeString) continue;

			uint32 address = 0;
			auto roundingMode = Jitter::CJitter::ROUND_NEAREST;
			if(sscanf(addressString, "%x", &address) == 0) continue;

			if(!strcmp(modeString, "NEAREST"))
			{
				roundingMode = Jitter::CJitter::ROUND_NEAREST;
			}
			else if(!strcmp(modeString, "PLUSINFINITY"))
			{
				roundingMode = Jitter::CJitter::ROUND_PLUSINFINITY;
			}
			else if(!strcmp(modeString, "MINUSINFINITY"))
			{
				roundingMode = Jitter::CJitter::ROUND_MINUSINFINITY;
			}
			else if(!strcmp(modeString, "TRUNCATE"))
			{
				roundingMode = Jitter::CJitter::ROUND_TRUNCATE;
			}
			else
			{
				assert(false);
				continue;
			}

			blockFpRoundingModes.insert(std::make_pair(address, roundingMode));
		}

		for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigNode, "BlockFpUseAccurateAddSub");
		    !itNode.IsEnd(); itNode++)
		{
			auto node = (*itNode);

			const char* addressString = node->GetAttribute("Address");
			if(!addressString) continue;

			uint32 address = 0;
			if(sscanf(addressString, "%x", &address) == 0) continue;

			blockFpUseAccurateAddSub.insert(address);
		}

		for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigNode, "IdleLoopBlock");
		    !itNode.IsEnd(); itNode++)
		{
			auto node = (*itNode);

			const char* addressString = node->GetAttribute("Address");
			const char* checkBlockKeyString = node->GetAttribute("CheckBlockKey");

			if(!addressString) continue;

			uint32 address = 0;
			std::optional<CEeExecutor::CachedBlockKey> checkBlockKey;

			if(sscanf(addressString, "%x", &address) == 0) continue;
			if(checkBlockKeyString)
			{
				auto blockKey = ParseBlockKey<CEeExecutor::CachedBlockKey>(checkBlockKeyString);
				if(!blockKey.has_value())
				{
					continue;
				}
				checkBlockKey = blockKey.value();
			}

			idleLoopBlocks.insert(std::make_pair(address, checkBlockKey));
		}

		for(Framework::Xml::CFilteringNodeIterator itNode(gameConfigNode, "Vu1BlockNoClamping");
		    !itNode.IsEnd(); itNode++)
		{
			auto node = (*itNode);

			const char* blockKeyString = node->GetAttribute("BlockKey");
			if(!blockKeyString) continue;

			auto blockKey = ParseBlockKey<CVuExecutor::CachedBlockKey>(blockKeyString);
			if(blockKey.has_value())
			{
				blockNoClamping.insert(blockKey.value());
			}
		}

		eeExecutor->SetBlockFpRoundingModes(std::move(blockFpRoundingModes));
		eeExecutor->SetBlockFpUseAccurateAddSub(std::move(blockFpUseAccurateAddSub));
		eeExecutor->SetIdleLoopBlocks(std::move(idleLoopBlocks));

		vu1Executor->SetBlockNoClamping(std::move(blockNoClamping));

		break;
	}
}
