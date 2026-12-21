#include "GzipReader.h"
#include <stdexcept>
#include <cstring>
#include "gzip.h"
#include "ArchivedFileReader.h"
#include "SubReader.h"
#include "be.h"

GzipReader::GzipReader(std::shared_ptr<Reader> reader)
{
	readHeader(reader);
}

GzipReader::~GzipReader()
{
}

bool GzipReader::isGzip(std::shared_ptr<Reader> reader)
{
	gzip_header hdr;
	
	if (reader->read(&hdr, sizeof(hdr), 0) != sizeof(hdr))
		return false;
	if (hdr.id1 != 0x1f || hdr.id2 != 0x8b)
		return false;
	
	return true;
}

void GzipReader::readHeader(std::shared_ptr<Reader> reader)
{
	gzip_header hdr;
	// uint16_t extraLen;
	// uint32_t inputPos;

	if (reader->read(&hdr, sizeof(hdr), 0) != sizeof(hdr))
		throw std::runtime_error("Cannot read gzip header");
	if (hdr.id1 != 0x1f || hdr.id2 != 0x8b)
		throw std::runtime_error("Invalid gzip header");

	/*
	inputPos = sizeof(hdr);

	if (hdr.flags & GZIP_FEXTRA)
	{
		if (reader->read(&extraLen, 2, inputPos) != 2)
			throw std::runtime_error("Read error");
		
		inputPos += 2 + le16toh(extraLen);
	}

	if (hdr.flags & GZIP_FNAME)
		skipString(reader, inputPos);

	if (hdr.flags & GZIP_FCOMMENT)
		skipString(reader, inputPos);

	if (hdr.flags & GZIP_FHCRC)
		inputPos += 2;
	*/
	
	// The length is not known up front: ISIZE (RFC 1952) is that of the last member
	// only, modulo 4 GiB. The data ends where inflate says it does.
	m_reader.reset(new ArchivedFileReader_Deflate(reader, INT64_MAX, true));
}

void GzipReader::skipString(std::shared_ptr<Reader> reader, uint32_t& inputPos)
{
	char c;

	do
	{
		if (reader->read(&c, 1, inputPos++) != 1)
			throw std::runtime_error("Read error");
	}
	while (c != 0);
}

int32_t GzipReader::read(void* buf, int32_t count, uint64_t offset)
{
	return m_reader->read(buf, count, offset);
}

// Costs a pass over the whole stream; reading does not need it
uint64_t GzipReader::length()
{
	if (m_length < 0)
	{
		char buffer[4096];
		uint64_t end = 0;
		int32_t rd;

		while ((rd = m_reader->read(buffer, sizeof(buffer), end)) > 0)
			end += rd;
		if (rd < 0)
			throw std::runtime_error("Read error");
		m_length = end;
	}
	return m_length;
}

