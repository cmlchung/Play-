#pragma once

#include "PadInterface.h"
#include <list>
#include <functional>

class CPadHandler
{
public:
	typedef std::function<CPadHandler*(void)> FactoryFunction;
	typedef std::list<CPadInterface*> ListenerList;

	CPadHandler() = default;
	virtual ~CPadHandler() = default;
	virtual void Update(uint8*) = 0;
	void InsertListener(CPadInterface*);
	bool HasListener(CPadInterface*) const;
	void RemoveAllListeners();
	const ListenerList& GetListeners() const { return m_interfaces; }

protected:
	ListenerList m_interfaces;
};
