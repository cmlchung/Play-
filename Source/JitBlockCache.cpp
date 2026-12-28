#include "JitBlockCache.h"
#include "AppConfig.h"
#include <cstdlib>
#include <cstring>

#if defined(_WIN32) && defined(_M_X64) && !defined(AOT_USE_CACHE)
#define PLAY_JIT_DISK_CACHE_SUPPORTED 1
#define NOMINMAX
#include <windows.h>
#include <intrin.h>
#include <share.h>
#endif

namespace
{
	constexpr uint32 CACHE_MAGIC = 0x4A435050;  // "PPCJ"
	constexpr uint32 CACHE_VERSION = 1;
	constexpr uint32 RECORD_MAGIC = 0x524B4C42; // "BLKR"
	constexpr uint32 RECORD_FOOTER = 0x444E4542; // "BEND"

#pragma pack(push, 1)
	struct CacheFileHeader
	{
		uint32 magic;
		uint32 version;
		uint32 peTimestamp;
		uint32 peSizeOfImage;
		uint32 peCheckSum;
		uint32 cpuFeatures;
	};

	struct RecordHeader
	{
		uint32 magic;
		uint64 hashLo;
		uint64 hashHi;
		uint32 blockSizeByte;
		uint32 category;
		uint32 addrTranslatorRva;
		uint64 extraFlags;
		uint32 codeSize;
		uint32 relocCount;
		uint32 linkNext;
		uint32 linkBranch;
	};
#pragma pack(pop)

#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	uint32 DetectCpuFeatures()
	{
		int info1[4] = {};
		int info7[4] = {};
		__cpuid(info1, 1);
		__cpuidex(info7, 7, 0);

		uint32 flags = 0;
		if(info1[2] & (1 << 9)) flags |= (1u << 0);  // SSSE3
		if(info1[2] & (1 << 19)) flags |= (1u << 1); // SSE4.1
		if((info1[2] & (1 << 27)) && (info1[2] & (1 << 28)))
		{
			unsigned long long xcr0 = _xgetbv(0);
			if((xcr0 & 0x6) == 0x6)
			{
				flags |= (1u << 2); // AVX
				if(info7[1] & (1 << 5)) flags |= (1u << 3); // AVX2
			}
		}
		return flags;
	}

	bool GetExecutablePeFingerprint(uintptr_t& outBase, uint32& outTimestamp, uint32& outSizeOfImage, uint32& outCheckSum)
	{
		HMODULE mod = GetModuleHandleW(nullptr);
		if(!mod) return false;
		auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
		if(dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
		auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(reinterpret_cast<const uint8*>(mod) + dos->e_lfanew);
		if(nt->Signature != IMAGE_NT_SIGNATURE) return false;
		outBase = reinterpret_cast<uintptr_t>(mod);
		outTimestamp = nt->FileHeader.TimeDateStamp;
		outSizeOfImage = nt->OptionalHeader.SizeOfImage;
		outCheckSum = nt->OptionalHeader.CheckSum;
		return true;
	}
#endif
}

CJitBlockCache& CJitBlockCache::GetInstance()
{
	static CJitBlockCache instance;
	return instance;
}

CJitBlockCache::CJitBlockCache()
{
	Initialize();
}

CJitBlockCache::~CJitBlockCache()
{
	std::lock_guard<std::mutex> lock(m_writeMutex);
	if(m_writeFile)
	{
		std::fflush(m_writeFile);
		std::fclose(m_writeFile);
		m_writeFile = nullptr;
	}
}

void CJitBlockCache::Initialize()
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	const char* env = std::getenv("PLAY_JIT_CACHE");
	if(env && env[0] == '0')
	{
		return;
	}

	uint32 peTimestamp = 0;
	uint32 peSizeOfImage = 0;
	uint32 peCheckSum = 0;
	if(!GetExecutablePeFingerprint(m_moduleBase, peTimestamp, peSizeOfImage, peCheckSum))
	{
		return;
	}
	m_moduleImageSize = peSizeOfImage;

	CacheFileHeader expectedHeader{};
	expectedHeader.magic = CACHE_MAGIC;
	expectedHeader.version = CACHE_VERSION;
	expectedHeader.peTimestamp = peTimestamp;
	expectedHeader.peSizeOfImage = peSizeOfImage;
	expectedHeader.peCheckSum = peCheckSum;
	expectedHeader.cpuFeatures = DetectCpuFeatures();

	auto cachePath = CAppConfig::GetInstance().GetBasePath() / "jitcache.bin";
	auto pathStr = cachePath.wstring();

	bool headerValid = false;
	size_t validFileEnd = 0;

	if(FILE* rf = _wfsopen(pathStr.c_str(), L"rb", _SH_DENYNO))
	{
		_fseeki64(rf, 0, SEEK_END);
		int64 fileSize = _ftelli64(rf);
		_fseeki64(rf, 0, SEEK_SET);
		if(fileSize >= static_cast<int64>(sizeof(CacheFileHeader)) && fileSize <= (512LL * 1024LL * 1024LL))
		{
			m_loadedBlob.resize(static_cast<size_t>(fileSize));
			size_t readBytes = std::fread(m_loadedBlob.data(), 1, m_loadedBlob.size(), rf);
			m_loadedBlob.resize(readBytes);
			if(readBytes >= sizeof(CacheFileHeader))
			{
				CacheFileHeader diskHeader{};
				std::memcpy(&diskHeader, m_loadedBlob.data(), sizeof(diskHeader));
				if(std::memcmp(&diskHeader, &expectedHeader, sizeof(expectedHeader)) == 0)
				{
					headerValid = true;
					size_t pos = sizeof(CacheFileHeader);
					m_loadedMap.reserve(24576);
					while(pos + sizeof(RecordHeader) <= m_loadedBlob.size())
					{
						RecordHeader rh{};
						std::memcpy(&rh, m_loadedBlob.data() + pos, sizeof(rh));
						if(rh.magic != RECORD_MAGIC) break;
						if(rh.codeSize == 0 || rh.codeSize > (4u * 1024u * 1024u) || rh.relocCount > 65536u) break;

						size_t relocsBytes = static_cast<size_t>(rh.relocCount) * sizeof(Reloc);
						size_t recTotal = sizeof(RecordHeader) + relocsBytes + rh.codeSize + sizeof(uint32);
						if(pos + recTotal > m_loadedBlob.size()) break;

						uint32 footer = 0;
						std::memcpy(&footer, m_loadedBlob.data() + pos + recTotal - sizeof(uint32), sizeof(uint32));
						if(footer != RECORD_FOOTER) break;

						CacheKey key{rh.hashLo, rh.hashHi, rh.blockSizeByte, rh.category, rh.addrTranslatorRva, rh.extraFlags};
						LoadedEntry entry{};
						entry.relocsOffset = static_cast<uint32>(pos + sizeof(RecordHeader));
						entry.relocCount = rh.relocCount;
						entry.codeOffset = static_cast<uint32>(pos + sizeof(RecordHeader) + relocsBytes);
						entry.codeSize = rh.codeSize;
						entry.linkNext = rh.linkNext;
						entry.linkBranch = rh.linkBranch;
						m_loadedMap.emplace(key, entry);

						pos += recTotal;
					}
					validFileEnd = pos;
				}
				else
				{
					m_loadedBlob.clear();
				}
			}
		}
		std::fclose(rf);
	}

	// Open for appending with exclusive writer share so multiple Play.exe instances don't corrupt each other
	if(headerValid)
	{
		m_writeFile = _wfsopen(pathStr.c_str(), L"r+b", _SH_DENYWR);
		if(m_writeFile)
		{
			_fseeki64(m_writeFile, static_cast<int64>(validFileEnd), SEEK_SET);
		}
	}
	else
	{
		m_writeFile = _wfsopen(pathStr.c_str(), L"wb", _SH_DENYWR);
		if(m_writeFile)
		{
			std::fwrite(&expectedHeader, 1, sizeof(expectedHeader), m_writeFile);
			std::fflush(m_writeFile);
		}
	}

	m_enabled = true;
#endif
}

bool CJitBlockCache::Contains(const CacheKey& key) const
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	if(!m_enabled) return false;
	if(!m_loadedMap.empty() && m_loadedMap.find(key) != m_loadedMap.end()) return true;
	if(m_liveCount.load(std::memory_order_acquire) != 0)
	{
		std::shared_lock<std::shared_mutex> lock(m_liveMutex);
		if(m_liveMap.find(key) != m_liveMap.end()) return true;
	}
#endif
	return false;
}

bool CJitBlockCache::TryLoad(const CacheKey& key, CMemoryFunction& outFunc, uint32& outLinkNext, uint32& outLinkBranch) const
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	if(!m_enabled) return false;

	static thread_local std::vector<uint8> scratch;
	static thread_local std::vector<Reloc> scratchRelocs;

	bool found = false;
	uint32 codeSize = 0;
	uint32 linkNext = ~0u;
	uint32 linkBranch = ~0u;

	if(!m_loadedMap.empty())
	{
		auto it = m_loadedMap.find(key);
		if(it != m_loadedMap.end())
		{
			const auto& entry = it->second;
			codeSize = entry.codeSize;
			linkNext = entry.linkNext;
			linkBranch = entry.linkBranch;
			scratch.resize(codeSize);
			std::memcpy(scratch.data(), m_loadedBlob.data() + entry.codeOffset, codeSize);
			scratchRelocs.resize(entry.relocCount);
			if(entry.relocCount > 0)
			{
				std::memcpy(scratchRelocs.data(), m_loadedBlob.data() + entry.relocsOffset, entry.relocCount * sizeof(Reloc));
			}
			found = true;
		}
	}

	if(!found && m_liveCount.load(std::memory_order_acquire) != 0)
	{
		std::shared_lock<std::shared_mutex> lock(m_liveMutex);
		auto it = m_liveMap.find(key);
		if(it != m_liveMap.end())
		{
			const auto& entry = it->second;
			codeSize = entry.codeSize;
			linkNext = entry.linkNext;
			linkBranch = entry.linkBranch;
			scratch.resize(codeSize);
			std::memcpy(scratch.data(), m_liveBlob.data() + entry.codeOffset, codeSize);
			scratchRelocs.resize(entry.relocCount);
			if(entry.relocCount > 0)
			{
				std::memcpy(scratchRelocs.data(), m_liveBlob.data() + entry.relocsOffset, entry.relocCount * sizeof(Reloc));
			}
			found = true;
		}
	}

	if(!found) return false;

	for(const auto& r : scratchRelocs)
	{
		if(r.codeOffset + sizeof(uintptr_t) > codeSize || r.symbolRva >= m_moduleImageSize)
		{
			return false;
		}
		uintptr_t resolved = m_moduleBase + static_cast<uintptr_t>(r.symbolRva);
		std::memcpy(scratch.data() + r.codeOffset, &resolved, sizeof(resolved));
	}

	outFunc = CMemoryFunction(scratch.data(), codeSize);
	outLinkNext = linkNext;
	outLinkBranch = linkBranch;
	return true;
#else
	return false;
#endif
}

void CJitBlockCache::WriteRecordLocked(const CacheKey& key, const void* code, uint32 codeSize,
                                       const std::vector<Reloc>& relocs, uint32 linkNext, uint32 linkBranch)
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	if(!m_writeFile || !code || codeSize == 0) return;
	if(m_loadedMap.find(key) != m_loadedMap.end()) return;
	if(!m_writtenKeys.insert(key).second) return;

	RecordHeader rh{};
	rh.magic = RECORD_MAGIC;
	rh.hashLo = key.hashLo;
	rh.hashHi = key.hashHi;
	rh.blockSizeByte = key.blockSizeByte;
	rh.category = key.category;
	rh.addrTranslatorRva = key.addrTranslatorRva;
	rh.extraFlags = key.extraFlags;
	rh.codeSize = codeSize;
	rh.relocCount = static_cast<uint32>(relocs.size());
	rh.linkNext = linkNext;
	rh.linkBranch = linkBranch;

	uint32 footer = RECORD_FOOTER;

	std::fwrite(&rh, 1, sizeof(rh), m_writeFile);
	if(!relocs.empty())
	{
		std::fwrite(relocs.data(), sizeof(Reloc), relocs.size(), m_writeFile);
	}
	std::fwrite(code, 1, codeSize, m_writeFile);
	std::fwrite(&footer, 1, sizeof(footer), m_writeFile);

	m_unflushedBytes += sizeof(rh) + relocs.size() * sizeof(Reloc) + codeSize + sizeof(footer);
	if(m_unflushedBytes >= (512u * 1024u))
	{
		std::fflush(m_writeFile);
		m_unflushedBytes = 0;
	}
#endif
}

void CJitBlockCache::Store(const CacheKey& key, const void* code, uint32 codeSize,
                           const std::vector<Reloc>& relocs, uint32 linkNext, uint32 linkBranch)
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	if(!m_enabled || !m_writeFile || !code || codeSize == 0) return;

	std::lock_guard<std::mutex> lock(m_writeMutex);
	WriteRecordLocked(key, code, codeSize, relocs, linkNext, linkBranch);
#endif
}

void CJitBlockCache::StoreBatch(std::vector<PrecompiledBlock>& batch)
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	if(!m_enabled || batch.empty()) return;

	std::vector<size_t> toWrite;
	toWrite.reserve(batch.size());

	{
		std::unique_lock<std::shared_mutex> lock(m_liveMutex);
		for(size_t i = 0; i < batch.size(); ++i)
		{
			const auto& b = batch[i];
			if(b.code.empty()) continue;
			if(m_loadedMap.find(b.key) != m_loadedMap.end()) continue;
			if(m_liveMap.find(b.key) != m_liveMap.end()) continue;

			size_t relocsBytes = b.relocs.size() * sizeof(Reloc);
			size_t needed = m_liveBlob.size() + relocsBytes + b.code.size();
			if(needed > (256u * 1024u * 1024u))
			{
				continue;
			}

			LoadedEntry entry{};
			entry.relocsOffset = static_cast<uint32>(m_liveBlob.size());
			entry.relocCount = static_cast<uint32>(b.relocs.size());
			if(relocsBytes > 0)
			{
				const auto* relocPtr = reinterpret_cast<const uint8*>(b.relocs.data());
				m_liveBlob.insert(m_liveBlob.end(), relocPtr, relocPtr + relocsBytes);
			}
			entry.codeOffset = static_cast<uint32>(m_liveBlob.size());
			entry.codeSize = static_cast<uint32>(b.code.size());
			m_liveBlob.insert(m_liveBlob.end(), b.code.begin(), b.code.end());
			entry.linkNext = b.linkNext;
			entry.linkBranch = b.linkBranch;

			m_liveMap.emplace(b.key, entry);
			toWrite.push_back(i);
		}
		if(!toWrite.empty())
		{
			m_liveCount.store(static_cast<uint32>(m_liveMap.size()), std::memory_order_release);
		}
	}

	if(!toWrite.empty() && m_writeFile)
	{
		std::lock_guard<std::mutex> lock(m_writeMutex);
		for(size_t idx : toWrite)
		{
			const auto& b = batch[idx];
			WriteRecordLocked(b.key, b.code.data(), static_cast<uint32>(b.code.size()), b.relocs, b.linkNext, b.linkBranch);
		}
	}
#endif
}

void CJitBlockCache::Flush()
{
#ifdef PLAY_JIT_DISK_CACHE_SUPPORTED
	std::lock_guard<std::mutex> lock(m_writeMutex);
	if(m_writeFile)
	{
		std::fflush(m_writeFile);
		m_unflushedBytes = 0;
	}
#endif
}
