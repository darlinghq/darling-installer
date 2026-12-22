// Tests for how XARArchive reads the header and table of contents of a xar file
// (https://github.com/mackyle/xar/wiki/xarformat).
// Not part of the CMake build, like archive-reader.cpp. On the host:
//   g++ -std=c++11 -fsanitize=address -Isrc -Isrc/archive -I/usr/include/libxml2 tests/xar-toc.cpp \
//       src/archive/{XARArchive,ArchivedFileReader,SubReader}.cpp -lz -lbz2 -lxml2 -o xar-toc
// Arguments, if any, are xar files from another tool that must open and list their files.
// Run under a time limit: one case used to loop forever.
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/resource.h>
#include <zlib.h>

#include "MemoryReader.h"
#include "XARArchive.h"

static int failures;

static std::string number(uint64_t value, int bytes)
{
	std::string result;
	while (bytes--)
		result += static_cast<char>(value >> (8 * bytes));
	return result;
}

static std::string deflated(const std::string& text)
{
	uLongf size = compressBound(text.size());
	std::string result(size, '\0');
	if (compress2(reinterpret_cast<Bytef*>(&result[0]), &size,
	              reinterpret_cast<const Bytef*>(text.data()), text.size(), 9) != Z_OK)
		std::abort();
	result.resize(size);
	return result;
}

static const std::string toc = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><xar><toc><file id=\"1\">"
	"<name>a.txt</name><type>file</type><data><encoding style=\"application/octet-stream\"/>"
	"<length>5</length><offset>0</offset><size>5</size></data></file></toc></xar>";
static const std::string packed = deflated(toc);

static std::string xar(uint64_t compressed, uint64_t uncompressed, const std::string& body = packed,
                       unsigned headerSize = 28)
{
	std::string header = "xar!" + number(headerSize, 2) + number(1, 2) + number(compressed, 8) +
	                     number(uncompressed, 8) + number(0, 4);
	if (headerSize > header.size())
		header.resize(headerSize, '\0');
	return header + body + "alpha";
}

// A valid archive whose table of contents gives a.txt these values
static std::string entry(const std::string& length, const std::string& offset, const std::string& size)
{
	std::string changed = toc;
	changed.replace(changed.find("<length>5</length><offset>0</offset><size>5</size>"), 50,
	                "<length>" + length + "</length><offset>" + offset + "</offset><size>" + size + "</size>");
	const std::string body = deflated(changed);
	return xar(body.size(), changed.size(), body);
}

// Claims to be far longer than the data it holds
struct LongReader : public MemoryReader
{
	using MemoryReader::MemoryReader;
	uint64_t length() override { return 1ull << 40; }
};

// The contents of a.txt, or "error: ..." if the archive is rejected
static std::string open(std::shared_ptr<Reader> archive)
{
	try
	{
		XARArchive x(archive);
		std::unique_ptr<Reader> file(x.openFile("a.txt"));
		char data[5];
		if (!file || file->read(data, 5, 0) != 5)
			return "opened, a.txt unreadable";
		return std::string(data, 5);
	}
	catch (const std::runtime_error& e)
	{
		return std::string("error: ") + e.what();
	}
	catch (const std::exception& e)
	{
		return std::string("unexpected exception: ") + e.what();
	}
}

static void check(const char* label, const std::string& got, bool ok)
{
	std::cout << (ok ? "ok   " : "FAIL ") << label << ": " << got << std::endl;
	failures += !ok;
}

static std::string open(const std::string& archive)
{
	return open(std::make_shared<MemoryReader>(archive));
}

static void accepts(const char* label, const std::string& archive)
{
	const std::string got = open(archive);
	check(label, got, got == "alpha");
}

static void rejects(const char* label, const std::string& archive)
{
	const std::string got = open(archive);
	check(label, got, got.compare(0, 7, "error: ") == 0);
}

// for checks that a later error would also satisfy
static void rejectsAs(const char* label, const std::string& archive, const std::string& reason)
{
	const std::string got = open(archive);
	check(label, got, got == "error: " + reason);
}

// A zlib stream of `size` zero bytes, built without holding them
static std::string deflatedZeros(size_t size)
{
	z_stream stream{};
	if (deflateInit(&stream, 9) != Z_OK)
		std::abort();
	std::string result, zeros(1 << 16, '\0'), out(1 << 16, '\0');
	int status = Z_OK;
	while (status != Z_STREAM_END)
	{
		if (!stream.avail_in && size)
		{
			stream.next_in = reinterpret_cast<Bytef*>(&zeros[0]);
			stream.avail_in = size < zeros.size() ? size : zeros.size();
			size -= stream.avail_in;
		}
		stream.next_out = reinterpret_cast<Bytef*>(&out[0]);
		stream.avail_out = out.size();
		status = deflate(&stream, size ? Z_NO_FLUSH : Z_FINISH);
		result.append(out, 0, out.size() - stream.avail_out);
	}
	deflateEnd(&stream);
	return result;
}

static long peakKilobytes()
{
	rusage usage;
	getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
	return usage.ru_maxrss / 1024; // bytes there
#else
	return usage.ru_maxrss;
#endif
}

int main(int argc, char** argv)
{
	const uint64_t c = packed.size(), u = toc.size();

	accepts("valid", xar(c, u));
	accepts("longer header", xar(c, u, packed, 64));

	const std::string lengths = "Damaged XAR file: bad header or table of contents length";
	rejectsAs("header one byte short", xar(c, u, packed, 27), lengths);
	rejectsAs("header longer than the file", xar(c, u).replace(4, 2, number(65535, 2)), lengths);
	rejectsAs("table of contents longer than the file", xar(c + 6, u), lengths);
	rejectsAs("uncompressed length over INT32_MAX", xar(c, 1ull << 31), lengths);
	const std::string huge = open(std::make_shared<LongReader>(xar(1ull << 31, u)));
	check("compressed length over INT32_MAX", huge, huge == "error: " + lengths);
	rejectsAs("header cut short", xar(c, u).substr(0, 20), "Not a XAR file");
	rejectsAs("magic alone", "xar!", "Not a XAR file");

	// inflating has to stop soon after the declared length
	{
		const std::string bomb = deflatedZeros(256 << 20);
		const std::string archive = xar(bomb.size(), 100, bomb);
		const long before = peakKilobytes();
		rejects("table of contents longer than declared", archive);
		const long grown = peakKilobytes() - before;
		check("memory follows the declared length", std::to_string(grown) + " kB more", grown < 64 * 1024);
	}

	rejects("compressed length past the end", xar(c + 6, u));
	rejects("compressed length 3 GB", xar(3000000000ull, u));
	rejects("compressed length 1 TB", xar(1ull << 40, u));
	rejects("compressed length wraps", xar(~0ull - 20, u));
	rejects("compressed length short", xar(c - 4, u));
	rejects("compressed length 0", xar(0, u));
	rejects("uncompressed length short", xar(c, u - 1));
	rejects("uncompressed length long", xar(c, u + 1));
	rejects("uncompressed length 1 TB", xar(c, 1ull << 40));
	rejects("uncompressed length wraps", xar(c, ~0ull));
	rejects("uncompressed length 0", xar(c, 0));
	rejects("header size short", xar(c, u, packed, 27));
	rejects("header size 0", xar(c, u, packed, 0));
	rejects("header size past the end", xar(c, u).replace(4, 2, number(65535, 2)));
	rejects("cut in the header", xar(c, u).substr(0, 20));
	rejects("magic only", "xar!");
	rejects("empty", "");
	rejects("cut in the table of contents", xar(c, u).substr(0, 28 + c / 2));
	// a zlib stream with FDICT set, which asks for a preset dictionary
	const std::string dictionary("\x78\x20\0\0\0\1\3\0", 8);
	rejects("table of contents wants a dictionary", xar(dictionary.size(), u, dictionary));

	rejects("entry size differs from length", entry("5", "0", "6"));
	rejects("entry offset before the heap", entry("5", "-5", "5"));
	rejects("entry offset past the end", entry("5", "1", "5"));
	rejects("entry offset wraps", entry("5", "9223372036854775807", "5"));
	rejects("entry length past the end", entry("6", "0", "6"));
	rejects("entry length negative", entry("-1", "0", "-1"));

	for (int i = 1; i < argc; i++)
	{
		try
		{
			std::ifstream in(argv[i], std::ios::binary);
			XARArchive x(std::make_shared<MemoryReader>(
			    std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>())));
			const auto files = x.listFiles();
			std::string names;
			for (const auto& f : files)
				names += f + " ";
			check(argv[i], names, !files.empty());
		}
		catch (const std::exception& e)
		{
			check(argv[i], e.what(), false);
		}
	}
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
