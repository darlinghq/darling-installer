// Tests for GzipReader (RFC 1952).
// Not part of the CMake build, like archive-reader.cpp. On the host:
//   g++ -std=c++11 -O2 -Isrc -Isrc/archive tests/gzip-reader.cpp \
//       src/archive/{GzipReader,ArchivedFileReader,SubReader}.cpp -lz -lbz2 -o gzip-reader
// One case streams just over 4 GiB of zeros through memory; nothing is written to disk.
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <zlib.h>

#include "GzipReader.h"
#include "MemoryReader.h"

static int failures;

static void check(const std::string& label, bool ok, const std::string& detail = std::string())
{
	std::cout << (ok ? "ok   " : "FAIL ") << label << (detail.empty() ? "" : ": " + detail) << std::endl;
	failures += !ok;
}

// One member holding `zeros` zero bytes followed by `text`
static std::string member(const std::string& text, int level = 6, uint64_t zeros = 0)
{
	z_stream stream{};
	if (deflateInit2(&stream, level, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
		std::abort();
	std::string result, block(1 << 20, '\0');
	std::vector<char> out(1 << 16);
	int status = Z_OK;
	const auto feed = [&](const char* data, size_t size, int flush)
	{
		stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data));
		stream.avail_in = size;
		do
		{
			stream.next_out = reinterpret_cast<Bytef*>(out.data());
			stream.avail_out = out.size();
			status = deflate(&stream, flush);
			result.append(out.data(), out.size() - stream.avail_out);
		} while (stream.avail_out == 0);
	};
	while (zeros > 0)
	{
		const size_t n = std::min<uint64_t>(zeros, block.size());
		feed(block.data(), n, Z_NO_FLUSH);
		zeros -= n;
	}
	feed(text.data(), text.size(), Z_FINISH);
	if (status != Z_STREAM_END)
		std::abort();
	deflateEnd(&stream);
	return result;
}

// Everything up to the end of the data, or "error: ..."
static std::string readAll(const std::string& compressed)
{
	try
	{
		GzipReader gzip(std::make_shared<MemoryReader>(compressed));
		std::string result;
		char buffer[1000];
		int32_t n;
		while ((n = gzip.read(buffer, sizeof(buffer), result.size())) > 0)
			result.append(buffer, n);
		return n < 0 ? "error: read returned " + std::to_string(n) : result;
	}
	catch (const std::runtime_error& e)
	{
		return std::string("error: ") + e.what();
	}
}

static void reads(const std::string& label, const std::string& compressed, const std::string& expected)
{
	const std::string got = readAll(compressed);
	check(label, got == expected, got == expected ? "" :
	      std::to_string(got.size()) + " bytes instead of " + std::to_string(expected.size()));
}

static void rejects(const std::string& label, const std::string& compressed)
{
	const std::string got = readAll(compressed);
	const bool ok = got.compare(0, 7, "error: ") == 0;
	check(label, ok, ok ? got : "accepted, " + std::to_string(got.size()) + " bytes");
}

static std::string withSize(std::string compressed, uint32_t size)
{
	for (int i = 0; i < 4; i++)
		compressed[compressed.size() - 4 + i] = static_cast<char>(size >> (8 * i));
	return compressed;
}

static void larger4GiB()
{
	const uint64_t zeros = (1ull << 32) + 5000;
	const std::string marker = "end of the payload";
	const std::string compressed = member(marker, 1, zeros);
	const uint64_t total = zeros + marker.size();

	GzipReader gzip(std::make_shared<MemoryReader>(compressed));
	std::vector<char> buffer(1 << 16);
	std::string tail;
	uint64_t done = 0;
	int32_t n;
	while ((n = gzip.read(buffer.data(), buffer.size(), done)) > 0)
	{
		tail.append(buffer.data(), n);
		tail.erase(0, tail.size() - std::min(tail.size(), marker.size()));
		done += n;
	}
	check("more than 4 GiB is read to the end", done == total && tail == marker,
	      std::to_string(done) + " of " + std::to_string(total) + " bytes");
	const uint64_t length = gzip.length();
	check("more than 4 GiB has its full length", length == total, std::to_string(length));
}

int main()
try
{
	std::string text;
	for (int i = 0; i < 3000; i++)
		text += std::to_string(i) + " gzip test\n";
	const std::string one = member(text), two = member("second member\n");

	reads("one member", one, text);
	reads("empty member", member(""), "");
	reads("two members", one + two, text + "second member\n");
	reads("empty member in between", one + member("") + two, text + "second member\n");
	// the next member's magic in every position around the end of a 4096-byte input buffer
	bool straddle = true;
	// the first fill and the second
	for (size_t end : {4096, 8192})
		for (size_t size = end - 46; size <= end + 8; size++)
		{
			const std::string first(size, 'x');
			straddle = straddle && readAll(member(first, 0) + two) == first + "second member\n";
		}
	check("members around a buffer boundary", straddle);
	reads("zero padding after the last member", one + std::string(512, '\0'), text);
	reads("other bytes after the last member", one + "trailing bytes", text);
	reads("one byte after the last member", one + "\x1f", text);

	rejects("empty stream", "");
	rejects("cut in the header", one.substr(0, 6));
	rejects("cut in the data", one.substr(0, one.size() / 2));
	rejects("cut in the trailer", one.substr(0, one.size() - 3));
	rejects("second member cut", one + two.substr(0, two.size() - 3));
	std::string crc = one;
	crc[crc.size() - 8] ^= 1;
	rejects("bad CRC", crc);
	// A damaged ISIZE is not the 4 GiB case (that stream is valid, see below); these only
	// show that the end comes from inflate, which also checks the field.
	rejects("ISIZE too small", withSize(one, text.size() / 2));
	rejects("ISIZE too large", withSize(one, text.size() * 2));

	{
		GzipReader gzip(std::make_shared<MemoryReader>(one + two));
		const std::string all = text + "second member\n";
		const bool length = gzip.length() == all.size();
		std::string late(20, '\0'), early(20, '\0');
		const bool forward = gzip.read(&late[0], 20, all.size() - 20) == 20 && late == all.substr(all.size() - 20);
		const bool back = gzip.read(&early[0], 20, 0) == 20 && early == all.substr(0, 20);
		check("length, then seeking forwards and backwards", length && forward && back);
	}

	larger4GiB();
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
catch (const std::exception& error)
{
	std::cerr << error.what() << '\n';
	return EXIT_FAILURE;
}
