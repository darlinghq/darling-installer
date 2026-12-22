// Tests for CPIOArchive (POSIX "cpio interchange format", FreeBSD cpio(5) "odc").
// Not part of the CMake build, like archive-reader.cpp. On the host:
//   g++ -std=c++11 -fsanitize=address -Isrc/archive tests/cpio-reader.cpp src/archive/CPIOArchive.cpp src/archive/SubReader.cpp -o cpio-reader
// Arguments, if any, are odc archives from another tool that must read through to their trailer.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

#include "CPIOArchive.h"
#include "MemoryReader.h"

static int failures;

static std::string entry(const std::string& name, const std::string& data, unsigned mode = 0100644)
{
	char header[77];
	snprintf(header, sizeof(header), "070707%06o%06o%06o%06o%06o%06o%06o%011o%06o%011llo",
	         1u, 1u, mode, 0u, 0u, 1u, 0u, 0u, static_cast<unsigned>(name.size() + 1),
	         static_cast<unsigned long long>(data.size()));
	return header + name + '\0' + data;
}

// The entry names, or "error: ..." if the archive is rejected
static std::string list(const std::string& archive)
{
	CPIOArchive cpio(std::make_shared<MemoryReader>(archive));
	std::string name, result;
	std::shared_ptr<Reader> data;
	struct stat st;

	try
	{
		// bounded, so that a reader going backwards cannot hang the test
		for (int i = 0; i < 100000; i++)
		{
			if (!cpio.next(name, st, data))
				return result;
			result += name + " ";
		}
		return "error: endless";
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
	std::cout << (ok ? "ok   " : "FAIL ") << label << ": " << got << '\n';
	failures += !ok;
}

static void rejects(const char* label, const std::string& archive)
{
	const std::string got = list(archive);
	check(label, got, got.compare(0, 7, "error: ") == 0);
}

// for checks that another error would also satisfy
static void rejectsAs(const char* label, const std::string& archive, const std::string& reason)
{
	const std::string got = list(archive);
	check(label, got, got.find(reason) != std::string::npos);
}

// header field offsets
static std::string patch(std::string archive, size_t at, const std::string& text)
{
	return archive.replace(at, text.size(), text);
}

int main(int argc, char** argv)
{
	const std::string a = entry("a", "alpha"), b = entry("b", "bravo");
	const std::string end = entry("TRAILER!!!", "", 0);
	const size_t mtime = 48, namesize = 59, filesize = 65, header = 76;

	check("valid", list(a + b + end), list(a + b + end) == "a b ");
	check("padding after the trailer", list(a + end + std::string(400, '\0')), list(a + end + std::string(400, '\0')) == "a ");
	check("empty file and odd sizes", list(entry("e", "") + entry("odd", "1") + end), list(entry("e", "") + entry("odd", "1") + end) == "e odd ");

	rejects("empty stream", "");
	rejects("no trailer", a);
	rejects("cut in a header", a + b.substr(0, 40));
	rejects("cut in a name", a + b.substr(0, header + 1));
	rejects("cut in file data", a + b.substr(0, b.size() - 2));
	rejects("cut in the trailer", a + end.substr(0, end.size() - 2));
	rejects("bad magic", a + patch(b, 0, "0707XX") + end);
	rejects("newc magic", patch(a, 0, "070701") + end);
	rejectsAs("name size 0", patch(a, namesize, "000000") + end, "empty name");
	rejects("name size past the end", patch(a, namesize, "777777") + end);
	rejects("name size without NUL", patch(a, namesize, "000001") + end);
	rejects("negative file size", patch(a, filesize, "-0000000115") + end);
	rejects("signed name size", patch(a, namesize, "-00001") + end);
	rejects("non-octal file size", patch(a, filesize, "0000000000z") + end);
	rejects("decimal digit", patch(a, filesize, "00000000009") + end);
	rejects("no digits", patch(a, filesize, "           ") + end);
	// nothing else depends on the modification time, so only the digit check can object
	rejectsAs("digit 8", patch(a, mtime, "00000000008") + end, "non-octal");
	rejectsAs("digit 9", patch(a, mtime, "00000000009") + end, "non-octal");

	for (int i = 1; i < argc; i++)
	{
		std::ifstream in(argv[i], std::ios::binary);
		const std::string got = list(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
		check(argv[i], got, !got.empty() && got.find("error") == std::string::npos);
	}
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
