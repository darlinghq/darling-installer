#include "PbzxReader.h"
#include <cstring>
#include <stdexcept>
#include <algorithm>
#include "be.h"

PbzxReader::PbzxReader(std::shared_ptr<Reader> reader)
: ArchivedFileReader(reader, 0)
{
	if (!isPbzx(reader))
		throw std::runtime_error("Not a pbzx stream");
	
	if (reader->read(&m_lastFlags, sizeof(m_lastFlags), 4) != sizeof(m_lastFlags))
		throw std::runtime_error("Short read in PbzxReader ctor");
	
	m_lastFlags = be64toh(m_lastFlags);
	m_compressedOffset = 12;
	
	if (lzma_stream_decoder(&m_strm, UINT64_MAX, LZMA_CONCATENATED) != LZMA_OK)
		throw std::runtime_error("lzma init error");
}

PbzxReader::~PbzxReader()
{
	lzma_end(&m_strm);
}

bool PbzxReader::isPbzx(std::shared_ptr<Reader> reader)
{
	uint32_t magic;
	
	if (reader->read(&magic, sizeof(magic), 0) != sizeof(magic))
		return false;
	if (memcmp((char*) &magic, "pbzx", 4) != 0)
		return false;
	
	return true;
}

int32_t PbzxReader::read(void* buf, int32_t count, uint64_t offset)
{
	// Only forwards: what is skipped, such as the files of a payload that is listed, is decoded all the same
	if (offset < static_cast<uint64_t>(m_lastReadEnd))
		return -1;
	while (static_cast<uint64_t>(m_lastReadEnd) < offset)
	{
		char discarded[4096];
		const int32_t skipped = read(discarded, std::min<uint64_t>(sizeof(discarded), offset - m_lastReadEnd), m_lastReadEnd);
		if (skipped <= 0)
			return skipped;
	}
	
	uint32_t done = 0;

	m_strm.next_out = static_cast<uint8_t*>(buf);
	m_strm.avail_out = count;

	while (m_strm.avail_out > 0)
	{
		int status;
		
		if (m_storedRemaining)
		{
			// A chunk whose stored length equals its unpacked size is not compressed
			int32_t rd = m_reader->read(m_strm.next_out, std::min<uint64_t>(m_strm.avail_out, m_storedRemaining), m_compressedOffset);
			
			if (rd <= 0)
				throw std::runtime_error("Short read in PbzxReader");
			m_compressedOffset += rd;
			m_storedRemaining -= rd;
			m_strm.next_out += rd;
			m_strm.avail_out -= rd;
			continue;
		}
		
		if (!m_strm.avail_in)
		{
			if (!m_remainingRunLength)
			{
				// read the next run's header
				
				// The number at the start is the size of the chunks, 16 MB unless a writer chose another one
				if (m_compressedOffset == m_reader->length())
					break; // EOF
				
				if (m_reader->read(&m_lastFlags, sizeof(m_lastFlags), m_compressedOffset) != sizeof(m_lastFlags))
					throw std::runtime_error("Short read in PbzxReader");
				m_compressedOffset += sizeof(m_lastFlags);
				m_lastFlags = be64toh(m_lastFlags);
				
				if (m_reader->read(&m_remainingRunLength, sizeof(m_remainingRunLength), m_compressedOffset) != sizeof(m_remainingRunLength))
					throw std::runtime_error("Short read in PbzxReader");
				m_compressedOffset += sizeof(m_remainingRunLength);
				m_remainingRunLength = be64toh(m_remainingRunLength);
				
				if (m_remainingRunLength == m_lastFlags && m_remainingRunLength != 0)
				{
					m_storedRemaining = m_remainingRunLength;
					m_remainingRunLength = 0;
					continue;
				}
			}
			
			int32_t rd = m_reader->read(m_buffer, std::min<uint32_t>(sizeof(m_buffer), m_remainingRunLength), m_compressedOffset);
			
			if (rd <= 0)
				throw std::runtime_error("Short read in PbzxReader");
			m_compressedOffset += rd;
			m_remainingRunLength -= rd;
			
			m_strm.next_in = reinterpret_cast<const uint8_t*>(m_buffer);
			m_strm.avail_in = rd;
		}
		
		status = lzma_code(&m_strm, LZMA_RUN);
		if (status != LZMA_OK)
			throw std::runtime_error("lzma decompression error");
	}
	
	done = count - m_strm.avail_out;
	m_lastReadEnd += done;
	
	return done;
}
