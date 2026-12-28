#include "MemoryStateFile.h"
#include <cstring>

thread_local bool CMemoryStateFile::s_copyMemory = false;

CMemoryStateFile::CScopedCopyMode::CScopedCopyMode()
    : m_prev(s_copyMemory)
{
	s_copyMemory = true;
}

CMemoryStateFile::CScopedCopyMode::~CScopedCopyMode()
{
	s_copyMemory = m_prev;
}

CMemoryStateFile::CMemoryStateFile(const char* name, const void* memory, size_t size)
    : CZipFile(name)
    , m_memory(memory)
    , m_size(size)
{
	if(s_copyMemory && memory != nullptr && size > 0)
	{
		m_ownedCopy.resize(size);
		std::memcpy(m_ownedCopy.data(), memory, size);
		m_memory = m_ownedCopy.data();
	}
}

void CMemoryStateFile::Write(Framework::CStream& stream)
{
	stream.Write(m_ownedCopy.empty() ? m_memory : m_ownedCopy.data(), m_size);
}
