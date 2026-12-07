// Copyright (C) 2026 Lubos Dolezel
#ifndef MEMORYREADER_H
#define MEMORYREADER_H
#include "Reader.h"
#include <algorithm>
#include <cstring>
#include <string>

// Reads from a string it keeps
class MemoryReader : public Reader
{
public:
	MemoryReader(std::string data) : m_data(std::move(data)) {}
	
	int32_t read(void* buf, int32_t count, uint64_t offset) override
	{
		if (offset >= m_data.length())
			return 0;
		count = std::min<uint64_t>(count, m_data.length() - offset);
		memcpy(buf, m_data.data() + offset, count);
		return count;
	}
	uint64_t length() override { return m_data.length(); }
private:
	std::string m_data;
};

#endif
