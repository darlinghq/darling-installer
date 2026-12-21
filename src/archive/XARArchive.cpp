#include "XARArchive.h"
#include "xar.h"
#include <stdexcept>
#include <memory>
#include <cstring>
#include <zlib.h>
#include "be.h"
#include <iostream>
#include <sstream>
#include <algorithm>
#include <string>
#include "ArchivedFileReader.h"

XARArchive::XARArchive(std::shared_ptr<Reader> reader)
	: m_reader(reader), m_toc(nullptr)
{
	xar_header hdr;

	if (m_reader->read(&hdr, sizeof(hdr), 0) != sizeof(hdr) || be(hdr.magic) != XAR_HEADER_MAGIC)
		throw std::runtime_error("Not a XAR file");

	// Nothing is sized from the header before it is checked against the file
	const uint64_t headerSize = be(hdr.size), length = m_reader->length();
	const uint64_t tocLength = be(hdr.toc_length_compressed), xmlLength = be(hdr.toc_length_uncompressed);
	if (headerSize < sizeof(hdr) || headerSize > length || tocLength > length - headerSize
			|| tocLength > INT32_MAX || xmlLength > INT32_MAX)
		throw std::runtime_error("Damaged XAR file: bad header or table of contents length");

	std::unique_ptr<char[]> compressed(new char[tocLength]);
	if (m_reader->read(compressed.get(), tocLength, headerSize) != static_cast<int32_t>(tocLength))
		throw std::runtime_error("Damaged XAR file: cannot read the table of contents");

	const std::string xml = decompressTOC(compressed.get(), tocLength, xmlLength);
	compressed.reset();
	loadTOC(xml.data(), xml.size());

	m_heapStart = headerSize + tocLength;
}

XARArchive::~XARArchive()
{
	xmlXPathFreeContext(m_context);
	xmlFreeDoc(m_toc);
}

static std::vector<std::string> &split(const std::string &s, char delim, std::vector<std::string> &elems)
{
	std::stringstream ss(s);
	std::string item;
	while (std::getline(ss, item, delim))
		elems.push_back(item);

	return elems;
}

static std::vector<std::string> split(const std::string &s, char delim)
{
	std::vector<std::string> elems;
	split(s, delim, elems);
	return elems;
}

std::string XARArchive::xpathForPath(const std::string& path)
{
	std::vector<std::string> parts = split(path, '/');
	std::stringstream ss;
	
	if (parts.empty())
		return std::string();

	ss << "/xar/toc";

	for (std::string p : parts)
	{
		if (p.empty())
			continue;

		// libxml2 only supports XPath 1.0
		std::transform(p.begin(), p.end(), p.begin(), ::tolower);
		// TODO: escape file name
		ss << "/file[translate(name, 'ABCDEFGHIJKLMNOPQRSTUVWXYZ', 'abcdefghijklmnopqrstuvwxyz')='" << p << "']";
	}
	ss << "/data";
	
	return ss.str();
}

Reader* XARArchive::openFile(const std::string& path)
{
	xmlXPathObjectPtr xpathObj;
	Reader* retval = nullptr;
	std::string xpath;
	
	xpath = xpathForPath(path);
	
	if (xpath.empty())
		return nullptr;
	
	m_context->node = nullptr;

	xpathObj = xmlXPathEvalExpression((const xmlChar*) xpath.c_str(), m_context);
	std::unique_ptr<xmlXPathObject, void (*)(xmlXPathObjectPtr)> owner(xpathObj, xmlXPathFreeObject);
	if (xpathObj->nodesetval)
	{
		retval = openFile(xpathObj->nodesetval);
	}

	return retval;
}

bool XARArchive::containsFile(const std::string& path)
{
	std::string xpath;
	xmlXPathObjectPtr xpathObj;
	bool rv = false;

	xpath = xpathForPath(path);
	if (xpath.empty())
		return false;

	m_context->node = nullptr;

	xpathObj = xmlXPathEvalExpression((const xmlChar*) xpath.c_str(), m_context);
	if (xpathObj->nodesetval)
		rv = true;

	xmlXPathFreeObject(xpathObj);
	return rv;
}

Reader* XARArchive::openFile(xmlNodeSetPtr nodes)
{
	xmlXPathObjectPtr xpathObj;
	Reader* retval = nullptr;
	int64_t length, offset, size;

	if (!nodes->nodeNr)
		return nullptr;

	m_context->node = nodes->nodeTab[0];
	xpathObj = xmlXPathEvalExpression((const xmlChar*) "string(encoding/@style)", m_context);

	if (!xpathObj->stringval)
	{
		xmlXPathFreeObject(xpathObj);
		throw std::runtime_error("Missing encoding for file!");
	}

	length = extractXMLNumber(m_context, "string(length)");
	offset = extractXMLNumber(m_context, "string(offset)");
	size = extractXMLNumber(m_context, "string(size)");

	// The entry has to lie inside the heap, and data stored as it is has one length
	const int64_t heapLength = m_reader->length() - m_heapStart;
	if (offset < 0 || length < 0 || offset > heapLength || length > heapLength - offset
			|| (xmlStrcmp(xpathObj->stringval, (const xmlChar*) "application/octet-stream") == 0 && length != size))
	{
		xmlXPathFreeObject(xpathObj);
		throw std::runtime_error("Damaged XAR file: bad file entry");
	}

	retval = ArchivedFileReader::create((const char*) xpathObj->stringval, m_reader, length,
			m_heapStart + offset, size);

	xmlXPathFreeObject(xpathObj);
	return retval;
}

int64_t XARArchive::extractXMLNumber(xmlXPathContextPtr context, const char* query)
{
	xmlXPathObjectPtr xpathObj;
	int64_t rv = -1;

	xpathObj = xmlXPathEvalExpression((const xmlChar*) query, context);
	if (xpathObj && xpathObj->stringval)
		rv = std::stoll((const char*) xpathObj->stringval);

	xmlXPathFreeObject(xpathObj);
	return rv;
}

static std::string childText(xmlNodePtr node, const char* name)
{
	for (xmlNodePtr c = node->children; c != nullptr; c = c->next)
	{
		if (c->type == XML_ELEMENT_NODE && xmlStrcmp(c->name, (const xmlChar*) name) == 0)
		{
			xmlChar* text = xmlNodeGetContent(c);
			std::string rv = text ? (const char*) text : "";
			xmlFree(text);
			return rv;
		}
	}
	return std::string();
}

// The paths of all regular files in the archive
std::vector<std::string> XARArchive::listFiles()
{
	std::vector<std::string> rv;
	
	m_context->node = nullptr;
	xmlXPathObjectPtr obj = xmlXPathEvalExpression((const xmlChar*) "/xar/toc//file", m_context);
	
	for (int i = 0; obj != nullptr && obj->nodesetval != nullptr && i < obj->nodesetval->nodeNr; i++)
	{
		xmlNodePtr node = obj->nodesetval->nodeTab[i];
		
		if (childText(node, "type") != "file")
			continue;
		
		std::string path;
		for (xmlNodePtr n = node; n != nullptr && n->type == XML_ELEMENT_NODE && xmlStrcmp(n->name, (const xmlChar*) "file") == 0; n = n->parent)
			path = childText(n, "name") + (path.empty() ? "" : "/" + path);
		rv.push_back(path);
	}
	if (obj != nullptr)
		xmlXPathFreeObject(obj);
	return rv;
}

bool XARArchive::fileMode(const std::string& path, unsigned& mode)
{
	std::string xpath = xpathForPath(path);
	bool found = false;
	
	if (xpath.length() < 5)
		return false;
	// the path expression ends in /data; the mode is a sibling of it
	xpath = "string(" + xpath.substr(0, xpath.length() - 5) + "/mode)";
	
	m_context->node = nullptr;
	xmlXPathObjectPtr obj = xmlXPathEvalExpression((const xmlChar*) xpath.c_str(), m_context);
	if (obj != nullptr)
	{
		if (obj->stringval && *obj->stringval)
		{
			mode = (unsigned) strtoul((const char*) obj->stringval, nullptr, 8);
			found = true;
		}
		xmlXPathFreeObject(obj);
	}
	return found;
}

// Grows with the data that is really there, not with the length the header claims
std::string XARArchive::decompressTOC(const char* in, size_t inLength, size_t outLength)
{
	z_stream strm;
	std::string out;
	char chunk[4096];
	int ret;
	
	memset(&strm, 0, sizeof(strm));

	if (inflateInit(&strm) != Z_OK)
		throw std::runtime_error("inflateInit failed");

	strm.next_in = (Bytef*) in;
	strm.avail_in = inLength;

	// Any other status is final, including Z_NEED_DICT, which is positive
	do
	{
		strm.next_out = (Bytef*) chunk;
		strm.avail_out = sizeof(chunk);
		ret = inflate(&strm, Z_NO_FLUSH);
		out.append(chunk, sizeof(chunk) - strm.avail_out);
	}
	while (ret == Z_OK && out.size() <= outLength);

	inflateEnd(&strm);

	if (ret != Z_STREAM_END || out.size() != outLength)
		throw std::runtime_error("Damaged XAR file: cannot decompress the table of contents");

	return out;
}

void XARArchive::loadTOC(const char* in, size_t inLength)
{
	m_toc = xmlParseMemory(in, inLength);
	if (!m_toc)
		throw std::runtime_error("Invalid XML data");
	m_context = xmlXPathNewContext(m_toc);
	// std::cout << std::string(in, inLength) << std::endl;
}

