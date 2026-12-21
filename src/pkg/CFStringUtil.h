#ifndef CFSTRINGUTIL_H
#define CFSTRINGUTIL_H
#include <CoreFoundation/CFString.h>
#include <string>

// UTF-8 bytes of str. False if not every character has a UTF-8 form, such as a lone surrogate.
inline bool cfStringToUtf8(CFStringRef str, std::string& out)
{
	const CFRange all = CFRangeMake(0, CFStringGetLength(str));
	CFIndex used = 0;
	
	out.resize(CFStringGetMaximumSizeForEncoding(all.length, kCFStringEncodingUTF8));
	const CFIndex converted = CFStringGetBytes(str, all, kCFStringEncodingUTF8, 0, false,
			reinterpret_cast<UInt8*>(&out[0]), out.size(), &used);
	out.resize(used);
	
	return converted == all.length;
}

#endif /* CFSTRINGUTIL_H */
