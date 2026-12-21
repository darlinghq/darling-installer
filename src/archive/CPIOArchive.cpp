#include "CPIOArchive.h"
#include "cpio_odc.h"
#include "SubReader.h"
#include <cstring>
#include <memory>
#include <stdexcept>

CPIOArchive::CPIOArchive(std::shared_ptr<Reader> reader)
	: m_reader(reader), m_offset(0)
{
}

CPIOArchive::~CPIOArchive()
{
}

static void fail(const char* what)
{
	throw std::runtime_error(std::string("Damaged or unsupported cpio archive: ") + what);
}

// Header fields are fixed-width, zero-filled octal numbers
template <size_t N> static uint64_t fromoct(const char (&value)[N])
{
	uint64_t result = 0;

	for (char c : value)
	{
		if (c < '0' || c > '7')
			fail("non-octal header field");
		result = result * 8 + (c - '0');
	}
	return result;
}

bool CPIOArchive::next(std::string& name, struct stat& st, std::shared_ptr<Reader>& reader)
{
	cpio_odc_header hdr;
	std::unique_ptr<char[]> filename;
	int fnlen;

	// Only the trailer ends an archive; anything else that stops it is an error
	if (m_reader->read(&hdr, sizeof(hdr), m_offset) != sizeof(hdr))
		fail("it ends before the trailer");
	if (memcmp(hdr.c_magic, CPIO_ODC_MAGIC, 6) != 0)
		fail("bad header magic");

	memset(&st, 0, sizeof(st));

	st.st_dev = fromoct(hdr.c_dev);
	st.st_ino = fromoct(hdr.c_ino);
	st.st_mode = fromoct(hdr.c_mode);
	st.st_uid = fromoct(hdr.c_uid);
	st.st_gid = fromoct(hdr.c_gid);
	st.st_nlink = fromoct(hdr.c_nlink);
	st.st_rdev = fromoct(hdr.c_rdev);
	st.st_mtime = fromoct(hdr.c_mtime);
	st.st_size = fromoct(hdr.c_filesize);

	fnlen = fromoct(hdr.c_namesize);
	if (fnlen == 0)
		fail("empty name");
	filename.reset(new char[fnlen]);

	m_offset += sizeof(hdr);

	if (m_reader->read(filename.get(), fnlen, m_offset) != fnlen)
		fail("truncated name");
	if (filename[fnlen-1] != 0)
		fail("unterminated name");

	if (strcmp(filename.get(), "TRAILER!!!") == 0)
		return false;

	name = filename.get();
	m_offset += fnlen;

	reader.reset(new SubReader(m_reader, m_offset, st.st_size));

	m_offset += st.st_size;
	return true;
}

