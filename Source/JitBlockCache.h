#pragma once

#include <cstdint>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <cstdio>
#include "Types.h"
#include "MemoryFunction.h"

class CJitBlockCache
{
public:
	struct CacheKey
	{
		uint64 hashLo = 0;
		uint64 hashHi = 0;
		uint32 blockSizeByte = 0;
		uint32 category = 0;
		uint32 addrTranslatorRva = 0;
		uint64 extraFlags = 0;

		bool operator==(const CacheKey& o) const
		{
			return hashLo == o.hashLo &&
			       hashHi == o.hashHi &&
			       blockSizeByte == o.blockSizeByte &&
			       category == o.category &&
			       addrTranslatorRva == o.addrTranslatorRva &&
			       extraFlags == o.extraFlags;
		}
	};

	struct CacheKeyHash
	{
		size_t operator()(const CacheKey& k) const noexcept
		{
			uint64 h = k.hashLo ^ (k.hashHi * 0x9E3779B97F4A7C15ULL);
			h ^= (static_cast<uint64>(k.blockSizeByte) << 32) | k.category;
			h ^= (static_cast<uint64>(k.addrTranslatorRva) * 0x94D049BB133111EBULL);
			h ^= k.extraFlags * 0xBF58476D1CE4E5B9ULL;
			return static_cast<size_t>(h ^ (h >> 33));
		}
	};

	struct Reloc
	{
		uint32 codeOffset;
		uint32 symbolRva;
	};

	struct PrecompiledBlock
	{
		CacheKey key;
		std::vector<uint8> code;
		std::vector<Reloc> relocs;
		uint32 linkNext = ~0u;
		uint32 linkBranch = ~0u;
	};

	static CJitBlockCache& GetInstance();

	bool IsEnabled() const { return m_enabled; }
	uintptr_t GetModuleBase() const { return m_moduleBase; }
	uint32 GetModuleImageSize() const { return m_moduleImageSize; }

	bool Contains(const CacheKey& key) const;
	bool TryLoad(const CacheKey& key, CMemoryFunction& outFunc, uint32& outLinkNext, uint32& outLinkBranch) const;
	void Store(const CacheKey& key, const void* code, uint32 codeSize,
	           const std::vector<Reloc>& relocs, uint32 linkNext, uint32 linkBranch);
	void StoreBatch(std::vector<PrecompiledBlock>& batch);

	void Flush();

private:
	CJitBlockCache();
	~CJitBlockCache();
	CJitBlockCache(const CJitBlockCache&) = delete;
	CJitBlockCache& operator=(const CJitBlockCache&) = delete;

	struct LoadedEntry
	{
		uint32 relocsOffset;
		uint32 relocCount;
		uint32 codeOffset;
		uint32 codeSize;
		uint32 linkNext;
		uint32 linkBranch;
	};

	void Initialize();
	void WriteRecordLocked(const CacheKey& key, const void* code, uint32 codeSize,
	                       const std::vector<Reloc>& relocs, uint32 linkNext, uint32 linkBranch);

	bool m_enabled = false;
	uintptr_t m_moduleBase = 0;
	uint32 m_moduleImageSize = 0;

	std::vector<uint8> m_loadedBlob;
	std::unordered_map<CacheKey, LoadedEntry, CacheKeyHash> m_loadedMap;

	mutable std::shared_mutex m_liveMutex;
	std::atomic<uint32> m_liveCount{0};
	std::vector<uint8> m_liveBlob;
	std::unordered_map<CacheKey, LoadedEntry, CacheKeyHash> m_liveMap;

	std::mutex m_writeMutex;
	std::unordered_set<CacheKey, CacheKeyHash> m_writtenKeys;
	FILE* m_writeFile = nullptr;
	size_t m_unflushedBytes = 0;
};
