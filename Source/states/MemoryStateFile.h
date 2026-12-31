#pragma once

#include <vector>
#include "Types.h"
#include "zip/ZipFile.h"

class CMemoryStateFile : public Framework::CZipFile
{
public:
	class CScopedCopyMode
	{
	public:
		CScopedCopyMode();
		~CScopedCopyMode();
		CScopedCopyMode(const CScopedCopyMode&) = delete;
		CScopedCopyMode& operator=(const CScopedCopyMode&) = delete;
	private:
		bool m_prev = false;
	};

	CMemoryStateFile(const char*, const void*, size_t);
	virtual ~CMemoryStateFile() = default;

	void Write(Framework::CStream&) override;
	bool CanWriteInParallel() const override { return m_size >= (256u * 1024u); }
	const void* GetMemory() const { return m_ownedCopy.empty() ? m_memory : m_ownedCopy.data(); }
	size_t GetSize() const { return m_size; }

private:
	static thread_local bool s_copyMemory;
	const void* m_memory = nullptr;
	std::vector<uint8> m_ownedCopy;
	size_t m_size = 0;
};
