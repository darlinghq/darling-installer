#include "ArchivedFileReader.h"
#include <algorithm>
#include <cassert>
#include <bzlib.h>
#include <cstring>
#include <memory>
#include <stdexcept>
#include "SubReader.h"

class ArchivedFileReader_Bzip2 : public SeekableArchivedFileReader
{
public:
	ArchivedFileReader_Bzip2(std::shared_ptr<Reader> reader, int64_t size);
	~ArchivedFileReader_Bzip2();
private:
	void restartDecoder() override;
	int32_t readNext(void* buf, int32_t count) override;
	bz_stream m_strm;
};

ArchivedFileReader::ArchivedFileReader(std::shared_ptr<Reader> reader, int64_t size)
	: m_reader(reader), m_uncompressedLength(size),
	m_lastReadEnd(0), m_compressedOffset(0)
{
	if (size < 0)
		throw std::runtime_error("Invalid uncompressed archive entry size");
}

ArchivedFileReader::~ArchivedFileReader()
{
}

uint64_t ArchivedFileReader::length()
{
	return m_uncompressedLength;
}

int32_t SeekableArchivedFileReader::read(void* buf, int32_t count, uint64_t offset)
{
	if (count < 0)
		return -1;
	if (count == 0 || offset >= length())
		return 0;

	// Readers layered above a compressed XAR entry may inspect its header and
	// footer before consuming it. Replay the codec on backward reads, and
	// discard bounded chunks on forward reads, without buffering the entry.
	if (offset < static_cast<uint64_t>(m_lastReadEnd))
	{
		restartDecoder();
		m_lastReadEnd = 0;
		m_compressedOffset = 0;
		m_finished = false;
	}
	char discarded[4096];
	while (static_cast<uint64_t>(m_lastReadEnd) < offset)
	{
		const int32_t skip = std::min<uint64_t>(offset - m_lastReadEnd, sizeof(discarded));
		const int32_t skipped = readNext(discarded, skip);
		if (skipped <= 0)
			return skipped;
		m_lastReadEnd += skipped;
	}
	count = std::min<uint64_t>(count, length() - offset);
	const int32_t read = readNext(buf, count);
	if (read > 0)
		m_lastReadEnd += read;
	return read;
}

Reader* ArchivedFileReader::create(const char* mimeType, std::shared_ptr<Reader> reader, int64_t length, int64_t offset, int64_t size)
{
	Reader* r = new SubReader(reader, offset, length);

	if (strcmp(mimeType, "application/octet-stream") == 0)
	{
		assert(length == size);
		return r;
	}
	else if (strcmp(mimeType, "application/x-gzip") == 0)
	{
		return new ArchivedFileReader_Deflate(std::shared_ptr<Reader>(r), size);
	}
	else if (strcmp(mimeType, "application/x-bzip2") == 0)
	{
		return new ArchivedFileReader_Bzip2(std::shared_ptr<Reader>(r), size);
	}
	else
	{
		delete r;
		return nullptr;
	}
}

ArchivedFileReader_Deflate::ArchivedFileReader_Deflate(std::shared_ptr<Reader> reader, int64_t size, bool gzip)
	: SeekableArchivedFileReader(reader, size), m_gzip(gzip)
{
	memset(&m_strm, 0, sizeof(m_strm));
	
	const int status = gzip ? inflateInit2(&m_strm, 16 + MAX_WBITS) : inflateInit(&m_strm);
	if (status != Z_OK)
		throw std::runtime_error("Cannot initialize gzip decoder");
}

ArchivedFileReader_Deflate::~ArchivedFileReader_Deflate()
{
	inflateEnd(&m_strm);
}

void ArchivedFileReader_Deflate::restartDecoder()
{
	if (inflateReset(&m_strm) != Z_OK)
		throw std::runtime_error("Cannot reset gzip decoder");
	m_strm.next_in = nullptr;
	m_strm.avail_in = 0;
}

int32_t ArchivedFileReader_Deflate::readNext(void* buf, int32_t count)
{
	if (m_finished)
		return 0;

	m_strm.next_out = (Bytef*) buf;
	m_strm.avail_out = count;

	while (m_strm.avail_out > 0)
	{
		int status;

		if (!m_strm.avail_in)
		{
			int32_t rd = m_reader->read(m_buffer, sizeof(m_buffer), m_compressedOffset);
			if (rd <= 0)
				throw std::runtime_error("Truncated compressed archive entry");
			m_compressedOffset += rd;
			m_strm.next_in = (Bytef*) m_buffer;
			m_strm.avail_in = rd;
		}

		status = inflate(&m_strm, Z_NO_FLUSH);
		if (status < 0)
			throw std::runtime_error("inflate error");
		else if (status == Z_STREAM_END)
		{
			if (m_gzip && nextMemberFollows())
			{
				// keeps the input that is already buffered
				if (inflateReset(&m_strm) != Z_OK)
					throw std::runtime_error("Cannot reset gzip decoder");
				continue;
			}
			m_finished = true;
			break;
		}
	}

	return count - m_strm.avail_out;
}

// A gzip file is a series of members (RFC 1952, 2.2). Bytes after a member that do
// not start another one are ignored, as gzip(1) does. Never reads backwards, which
// would replay a compressed reader underneath.
bool ArchivedFileReader_Deflate::nextMemberFollows()
{
	if (m_strm.avail_in < 2)
	{
		if (m_strm.avail_in)
			m_buffer[0] = *m_strm.next_in;
		const int32_t rd = m_reader->read(m_buffer + m_strm.avail_in, sizeof(m_buffer) - m_strm.avail_in,
				m_compressedOffset);
		if (rd < 0)
			throw std::runtime_error("Cannot read compressed archive entry");
		m_compressedOffset += rd;
		m_strm.next_in = (Bytef*) m_buffer;
		m_strm.avail_in += rd;
	}
	return m_strm.avail_in >= 2 && m_strm.next_in[0] == 0x1f && m_strm.next_in[1] == 0x8b;
}

ArchivedFileReader_Bzip2::ArchivedFileReader_Bzip2(std::shared_ptr<Reader> reader, int64_t size)
	: SeekableArchivedFileReader(reader, size)
{
	memset(&m_strm, 0, sizeof(m_strm));
	if (BZ2_bzDecompressInit(&m_strm, 0, 0) != BZ_OK)
		throw std::runtime_error("Cannot initialize bzip2 decoder");
}

ArchivedFileReader_Bzip2::~ArchivedFileReader_Bzip2()
{
	BZ2_bzDecompressEnd(&m_strm);
}

void ArchivedFileReader_Bzip2::restartDecoder()
{
	BZ2_bzDecompressEnd(&m_strm);
	memset(&m_strm, 0, sizeof(m_strm));
	if (BZ2_bzDecompressInit(&m_strm, 0, 0) != BZ_OK)
		throw std::runtime_error("Cannot reset bzip2 decoder");
}

int32_t ArchivedFileReader_Bzip2::readNext(void* buf, int32_t count)
{
	if (m_finished)
		return 0;

	m_strm.next_out = (char*) buf;
	m_strm.avail_out = count;

	while (m_strm.avail_out > 0)
	{
		int status;

		if (!m_strm.avail_in)
		{
			int32_t rd = m_reader->read(m_buffer, sizeof(m_buffer), m_compressedOffset);
			if (rd <= 0)
				throw std::runtime_error("Truncated compressed archive entry");
			m_compressedOffset += rd;
			m_strm.next_in = m_buffer;
			m_strm.avail_in = rd;
		}

		status = BZ2_bzDecompress(&m_strm);
		if (status < 0)
			throw std::runtime_error("bunzip2 error");
		else if (status == BZ_STREAM_END)
		{
			m_finished = true;
			break;
		}
	}

	return count - m_strm.avail_out;
}

