#ifndef ARCHIVEDFILEREADER_H
#define ARCHIVEDFILEREADER_H
#include "Reader.h"
#include <memory>
#include <zlib.h>

class ArchivedFileReader : public Reader
{
protected:
	ArchivedFileReader(std::shared_ptr<Reader> reader, int64_t size);
	virtual ~ArchivedFileReader();
public:
	uint64_t length() override;
	static Reader* create(const char* mimeType, std::shared_ptr<Reader> reader, int64_t length, int64_t offset, int64_t size);
protected:
	std::shared_ptr<Reader> m_reader;
	int64_t m_uncompressedLength;
	int64_t m_lastReadEnd, m_compressedOffset;
	char m_buffer[4096];
};

class SeekableArchivedFileReader : public ArchivedFileReader
{
protected:
	using ArchivedFileReader::ArchivedFileReader;
	virtual void restartDecoder() = 0;
	virtual int32_t readNext(void* buf, int32_t count) = 0;
	bool m_finished = false;
public:
	int32_t read(void* buf, int32_t count, uint64_t offset) final;
};

class ArchivedFileReader_Deflate : public SeekableArchivedFileReader
{
public:
	ArchivedFileReader_Deflate(std::shared_ptr<Reader> reader, int64_t size, bool gzip = false);
	~ArchivedFileReader_Deflate();
private:
	void restartDecoder() override;
	int32_t readNext(void* buf, int32_t count) override;
	bool nextMemberFollows();
	z_stream m_strm;
	const bool m_gzip;
};

#endif

