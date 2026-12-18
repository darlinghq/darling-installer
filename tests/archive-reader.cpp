#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <bzlib.h>
#include <zlib.h>
#include "ArchivedFileReader.h"
#include "GzipReader.h"
#include "MemoryReader.h"

static void require(bool ok, const char* message)
{
	if (!ok)
		throw std::runtime_error(message);
}

static std::string gzip(const std::string& text)
{
	z_stream stream{};
	require(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS,
	                     8, Z_DEFAULT_STRATEGY) == Z_OK, "initialize fixture compressor");
	std::string data(deflateBound(&stream, text.size()), '\0');
	stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(text.data()));
	stream.avail_in = text.size();
	stream.next_out = reinterpret_cast<Bytef*>(&data[0]);
	stream.avail_out = data.size();
	const int result = deflate(&stream, Z_FINISH);
	data.resize(stream.total_out);
	deflateEnd(&stream);
	require(result == Z_STREAM_END, "produce fixture");
	return data;
}

static void checkNested(const char* encoding, std::string compressed,
                        size_t gzipSize, const std::string& expected)
{
	const auto encodedSize = compressed.size();
	auto packed = std::make_shared<MemoryReader>(std::move(compressed));
	std::shared_ptr<Reader> entry(ArchivedFileReader::create(
	    encoding, packed, encodedSize, 0, gzipSize));
	require(entry && GzipReader::isGzip(entry), "read gzip magic in compressed entry");
	GzipReader payload(entry);
	require(payload.length() == expected.size(), "read nested gzip footer");
	std::string suffix(73, '\0');
	const auto offset = expected.size() - suffix.size();
	require(payload.read(&suffix[0], suffix.size(), offset) == static_cast<int>(suffix.size()) &&
	        suffix == expected.substr(offset), "seek ahead in nested payload");
	std::string actual(expected.size(), '\0');
	require(payload.read(&actual[0], actual.size(), 0) == static_cast<int>(actual.size()) &&
	        actual == expected, "rewind and read nested payload");
}

int main()
try
{
	std::string payload;
	for (unsigned i = 0; i < 4000; ++i)
		payload += std::to_string(i) + " Darling archive test\n";
	const auto inner = gzip(payload);
	uLongf zsize = compressBound(inner.size());
	std::string deflated(zsize, '\0');
	require(compress2(reinterpret_cast<Bytef*>(&deflated[0]), &zsize,
	                  reinterpret_cast<const Bytef*>(inner.data()), inner.size(),
	                  Z_DEFAULT_COMPRESSION) == Z_OK, "wrap gzip with deflate");
	deflated.resize(zsize);
	checkNested("application/x-gzip", std::move(deflated), inner.size(), payload);

	unsigned int bzsize = inner.size() + inner.size() / 100 + 600;
	std::string bzipped(bzsize, '\0');
	require(BZ2_bzBuffToBuffCompress(&bzipped[0], &bzsize, const_cast<char*>(inner.data()),
	                                inner.size(), 9, 0, 30) == BZ_OK, "wrap gzip with bzip2");
	bzipped.resize(bzsize);
	checkNested("application/x-bzip2", std::move(bzipped), inner.size(), payload);
	std::cout << "Compressed XAR entry offset reads and nested gzip passed\n";
}
catch (const std::exception& error)
{
	std::cerr << error.what() << '\n';
	return EXIT_FAILURE;
}
