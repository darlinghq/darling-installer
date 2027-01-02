/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#include "PackageSignature.h"
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/CMSDecoder.h>
#include <Security/SecCertificatePriv.h>
#include <Security/SecPolicyPriv.h>
#include <Security/Security.h>
#include <Security/SecTrustPriv.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <xar/xar.h>

// From libsecurity_utilities; exported, but in no header of the framework
extern "C" bool SecIsAppleTrustAnchor(SecCertificateRef certificate, uint32_t flags);

namespace
{
	struct XarCloser
	{
		void operator()(const struct __xar_t* x) const { xar_close(x); }
	};
	typedef std::unique_ptr<const struct __xar_t, XarCloser> Xar;

	// Owns a reference
	template <typename T> class Ref
	{
	public:
		Ref(T value = nullptr) : m_value(value) {}
		Ref(Ref&& other) : m_value(other.m_value) { other.m_value = nullptr; }
		~Ref() { if (m_value) CFRelease(m_value); }
		Ref(const Ref&) = delete;
		Ref& operator=(const Ref&) = delete;
		Ref& operator=(Ref&& other) { std::swap(m_value, other.m_value); return *this; }
		operator T() const { return m_value; }
		T* out() { return &m_value; }
	private:
		T m_value;
	};

	typedef std::string Bytes;

	struct Signer
	{
		Ref<CFMutableArrayRef> certificates; // the signer's first
		bool hasTimestamp = false;
		CFAbsoluteTime timestamp = 0;
	};
}

static Ref<CFMutableArrayRef> newArray()
{
	return CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
}

static bool hasKnownChecksum(xar_file_t file)
{
	const char* style = xar_attr_get(file, "data/archived-checksum", "style");
	const char* value = nullptr;

	return style && xar_prop_get(file, "data/archived-checksum", &value) == 0 && value && *value
			&& (strcmp(style, XAR_OPT_VAL_SHA1) == 0 || strcmp(style, XAR_OPT_VAL_SHA256) == 0
				|| strcmp(style, XAR_OPT_VAL_SHA512) == 0);
}

// Every file must match its checksum in the table of contents, which is what is signed. xar_verify() lets files without
// a checksum pass, so those are refused here.
static bool verifyFiles(const Xar& archive)
{
	xar_iter_t iterator = xar_iter_new();
	bool good = true;

	for (xar_file_t f = xar_file_first(archive.get(), iterator); f && good; f = xar_file_next(iterator))
	{
		const char* length = nullptr;
		if (xar_prop_get(f, "data/length", &length) != 0 || !length)
			continue;
		good = (strtoull(length, nullptr, 10) == 0 || hasKnownChecksum(f)) && xar_verify(archive.get(), f) == 0;
	}
	xar_iter_free(iterator);
	return good;
}

static Ref<SecTrustRef> evaluate(CFArrayRef certificates, SecPolicyRef policy, CFAbsoluteTime when, bool& trusted)
{
	Ref<SecTrustRef> trust;
	SecTrustResultType result = kSecTrustResultInvalid;
	Ref<CFDateRef> date = CFDateCreate(nullptr, when);

	trusted = false;
	if (!policy || SecTrustCreateWithCertificates(certificates, policy, trust.out()) != errSecSuccess)
		return trust;
	SecTrustSetVerifyDate(trust, date);
	// Looking at a package does not contact anyone
	SecTrustSetNetworkFetchAllowed(trust, false);
	if (SecTrustEvaluate(trust, &result) == errSecSuccess)
		trusted = result == kSecTrustResultUnspecified || result == kSecTrustResultProceed;
	return trust;
}

static bool isTrusted(CFArrayRef certificates, SecPolicyRef policy, CFAbsoluteTime when)
{
	bool trusted;
	evaluate(certificates, policy, when, trusted);
	return trusted;
}

static Ref<CFMutableArrayRef> keyInfoCertificates(xar_signature_t signature)
{
	Ref<CFMutableArrayRef> certificates = newArray();

	for (int32_t i = 0; i < xar_signature_get_x509certificate_count(signature); i++)
	{
		const uint8_t* bytes = nullptr;
		uint32_t length = 0;
		if (xar_signature_get_x509certificate_data(signature, i, &bytes, &length) != 0 || !bytes)
			continue;
		Ref<CFDataRef> data = CFDataCreate(nullptr, bytes, length);
		Ref<SecCertificateRef> certificate = SecCertificateCreateWithData(nullptr, data);
		if (certificate)
			CFArrayAppendValue(certificates, certificate);
	}
	return certificates;
}

// The checksum of the table of contents and the signature over it. The checksum is the one computed when the archive was
// opened, not a copy from the place that the archive names for it.
static bool signedData(const Xar& archive, xar_signature_t signature, Bytes& digest, Bytes& value)
{
	uint8_t *data = nullptr, *signedBytes = nullptr;
	uint32_t length = 0, signedLength = 0;
	size_t computedLength = 0;
	std::unique_ptr<void, void (*)(void*)> computed(xar_get_toc_checksum(archive.get(), &computedLength), ::free);
	const bool good = xar_signature_copy_signed_data(signature, &data, &length, &signedBytes, &signedLength, nullptr) == 0
			&& computed && computedLength > 0;

	if (good)
	{
		digest.assign(static_cast<const char*>(computed.get()), computedLength);
		value.assign(reinterpret_cast<const char*>(signedBytes), signedLength);
	}
	::free(data);
	::free(signedBytes);
	return good && !value.empty();
}

// The "RSA" signature, over a SHA-1 checksum. macOS takes none over another checksum (observed black-box on 10.14.4,
// 26.7.3 and 27.3), such archives have a CMS signature.
static bool verifyRsa(const Xar& archive, xar_signature_t signature, Signer& signer)
{
	Bytes digest, value;

	signer.certificates = keyInfoCertificates(signature);
	if (CFArrayGetCount(signer.certificates) == 0 || !signedData(archive, signature, digest, value) || digest.size() != CC_SHA1_DIGEST_LENGTH)
		return false;
	Ref<SecKeyRef> key = SecCertificateCopyKey((SecCertificateRef) CFArrayGetValueAtIndex(signer.certificates, 0));
	if (!key)
		return false;
	Ref<CFDataRef> digestData = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(digest.data()), digest.size());
	Ref<CFDataRef> valueData = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(value.data()), value.size());
	return SecKeyVerifySignature(key, kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA1, digestData, valueData, nullptr);
}

// The room reserved for a CMS signature is usually larger than it is. Only a definite length (X.690, 8.1.3) says where
// the padding starts.
static size_t derLength(const Bytes& der)
{
	const uint8_t* p = reinterpret_cast<const uint8_t*>(der.data());

	if (der.size() < 2 || p[1] == 0x80)
		return der.size();
	size_t length = p[1], header = 2;
	if (length & 0x80)
	{
		const size_t count = length & 0x7f;
		if (count > 4 || der.size() < 2 + count)
			return der.size();
		length = 0;
		for (size_t i = 0; i < count; i++)
			length = length << 8 | p[2 + i];
		header += count;
	}
	return length <= der.size() - header ? header + length : der.size();
}

// A timestamp (RFC 3161) says that the signature existed while the certificate was still valid, if the authority that
// issued it is trusted
static void readTimestamp(CMSDecoderRef decoder, Signer& signer)
{
	Ref<SecPolicyRef> policy = SecPolicyCreateWithProperties(kSecPolicyAppleTimeStamping, nullptr);
	Ref<CFArrayRef> certificates;
	CFAbsoluteTime timestamp;

	if (!policy || CMSDecoderCopySignerTimestampWithPolicy(decoder, policy, 0, &timestamp) != errSecSuccess
			|| timestamp > CFAbsoluteTimeGetCurrent())
		return;
	if (CMSDecoderCopySignerTimestampCertificates(decoder, 0, certificates.out()) != errSecSuccess || !certificates
			|| CFArrayGetCount(certificates) == 0 || !isTrusted(certificates, policy, timestamp))
		return;
	signer.hasTimestamp = true;
	signer.timestamp = timestamp;
}

// The "CMS" signature: a detached signature (RFC 5652) whose content is the checksum
static bool verifyCms(const Xar& archive, xar_signature_t signature, Signer& signer)
{
	Bytes digest, value;
	Ref<CMSDecoderRef> decoder;
	Ref<SecPolicyRef> policy = SecPolicyCreateBasicX509();
	Ref<SecTrustRef> trust;
	Ref<SecCertificateRef> leaf;
	Ref<CFArrayRef> embedded;
	CMSSignerStatus status = kCMSSignerUnsigned;
	size_t signers = 0;

	if (!signedData(archive, signature, digest, value) || CMSDecoderCreate(decoder.out()) != errSecSuccess)
		return false;
	Ref<CFDataRef> content = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(digest.data()), digest.size());
	if (CMSDecoderUpdateMessage(decoder, value.data(), derLength(value)) != errSecSuccess
			|| CMSDecoderSetDetachedContent(decoder, content) != errSecSuccess
			|| CMSDecoderFinalizeMessage(decoder) != errSecSuccess
			|| CMSDecoderGetNumSigners(decoder, &signers) != errSecSuccess || signers == 0
			|| CMSDecoderCopySignerStatus(decoder, 0, policy, false, &status, trust.out(), nullptr) != errSecSuccess
			|| status != kCMSSignerValid
			|| CMSDecoderCopySignerCert(decoder, 0, leaf.out()) != errSecSuccess || !leaf)
		return false;

	signer.certificates = newArray();
	CFArrayAppendValue(signer.certificates, leaf);
	if (CMSDecoderCopyAllCerts(decoder, embedded.out()) == errSecSuccess && embedded)
		CFArrayAppendArray(signer.certificates, embedded, CFRangeMake(0, CFArrayGetCount(embedded)));
	Ref<CFMutableArrayRef> others = keyInfoCertificates(signature);
	CFArrayAppendArray(signer.certificates, others, CFRangeMake(0, CFArrayGetCount(others)));
	readTimestamp(decoder, signer);
	return true;
}

static Bytes dataBytes(CFDataRef data)
{
	return Bytes(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), CFDataGetLength(data));
}

static PackageSignature::Certificate describe(SecCertificateRef certificate)
{
	PackageSignature::Certificate result;
	Ref<CFStringRef> summary = SecCertificateCopySubjectSummary(certificate);
	Ref<CFDataRef> data = SecCertificateCopyData(certificate);
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];

	if (summary)
	{
		std::string name(CFStringGetMaximumSizeForEncoding(CFStringGetLength(summary), kCFStringEncodingUTF8) + 1, '\0');
		if (CFStringGetCString(summary, &name[0], name.size(), kCFStringEncodingUTF8))
			result.name = name.c_str();
	}
	CC_SHA256(CFDataGetBytePtr(data), CFDataGetLength(data), digest);
	result.sha256.assign(reinterpret_cast<const char*>(digest), sizeof(digest));
	result.notBefore = SecCertificateNotValidBefore(certificate);
	result.notAfter = SecCertificateNotValidAfter(certificate);
	return result;
}

static bool containsOid(CFArrayRef usages, const char* oid, size_t length)
{
	for (CFIndex i = 0; usages && i < CFArrayGetCount(usages); i++)
	{
		if (dataBytes((CFDataRef) CFArrayGetValueAtIndex(usages, i)) == Bytes(oid, length))
			return true;
	}
	return false;
}

static bool hasUsage(SecCertificateRef certificate, const char* oid, size_t length)
{
	Ref<CFArrayRef> usages = SecCertificateCopyExtendedKeyUsage(certificate);
	return containsOid(usages, oid, length);
}

#define HAS_USAGE(certificate, oid) hasUsage(certificate, oid, sizeof(oid) - 1)
// 1.2.840.113635.100.4.13, the extended key usage of a Developer ID Installer certificate
static const char kDeveloperIdInstaller[] = "\x2a\x86\x48\x86\xf7\x63\x64\x04\x0d";
// 1.2.840.113635.100.4.9, of a Mac Installer Distribution certificate
static const char kMacAppStoreInstaller[] = "\x2a\x86\x48\x86\xf7\x63\x64\x04\x09";
// 1.3.6.1.5.5.7.3.3, code signing, and 2.5.29.37.0, any purpose (RFC 5280, 4.2.1.12)
static const char kCodeSigning[] = "\x2b\x06\x01\x05\x05\x07\x03\x03";
static const char kAnyUsage[] = "\x55\x1d\x25\x00";

// A certificate that says what it is for (RFC 5280, 4.2.1.3 and 4.2.1.12) is for nothing else: one of a web server has a
// trusted chain as well, and does not vouch for software.
static bool maySignPackages(SecCertificateRef certificate)
{
	Ref<CFArrayRef> usages = SecCertificateCopyExtendedKeyUsage(certificate);
	const SecKeyUsage usage = SecCertificateGetKeyUsage(certificate);

	if (usage != kSecKeyUsageUnspecified && !(usage & kSecKeyUsageDigitalSignature))
		return false;
	return !usages || CFArrayGetCount(usages) == 0
			|| HAS_USAGE(certificate, kDeveloperIdInstaller) || HAS_USAGE(certificate, kMacAppStoreInstaller)
			|| HAS_USAGE(certificate, kCodeSigning) || HAS_USAGE(certificate, kAnyUsage);
}

static void judge(const Signer& signer, PackageSignature& result)
{
	const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent(), when = signer.hasTimestamp ? signer.timestamp : now;
	SecCertificateRef leaf = (SecCertificateRef) CFArrayGetValueAtIndex(signer.certificates, 0), root = leaf;
	Ref<SecPolicyRef> basic = SecPolicyCreateBasicX509(), apple = SecPolicyCreateAppleSWUpdateSigning();
	bool trusted;
	Ref<SecTrustRef> trust = evaluate(signer.certificates, basic, when, trusted);

	result.hasTimestamp = signer.hasTimestamp;
	result.timestamp = signer.timestamp;
	for (CFIndex i = 0; trust && i < SecTrustGetCertificateCount(trust); i++)
	{
		root = SecTrustGetCertificateAtIndex(trust, i);
		result.chain.push_back(describe(root));
	}
	if (result.chain.empty())
		result.chain.push_back(describe(leaf));

	if (trusted && isTrusted(signer.certificates, apple, when))
	{
		result.trusted = true;
		result.status = "signed Apple Software";
	}
	else if (trusted && maySignPackages(leaf))
	{
		result.trusted = true;
		if (SecIsAppleTrustAnchor(root, 0) && HAS_USAGE(leaf, kDeveloperIdInstaller))
			result.status = "signed by a developer certificate issued by Apple for distribution";
		else
			result.status = "signed by a certificate trusted by macOS";
	}
	else
	{
		// Was there ever a time when this would have been trusted?
		const CFAbsoluteTime end = SecCertificateNotValidAfter(leaf);
		if (!trusted && end < now && (isTrusted(signer.certificates, apple, end - 1)
				|| (maySignPackages(leaf) && isTrusted(signer.certificates, basic, end - 1))))
			result.status = "signed by a certificate that has since expired";
		else
			result.status = "signed by untrusted certificate";
	}
}

PackageSignature PackageSignature::check(const std::string& path)
{
	PackageSignature result;
	struct stat st;

	if (::stat(path.c_str(), &st) != 0)
		throw std::runtime_error("Package does not exist: " + path);
	result.status = "no signature";
	// Packages that are directories cannot be signed
	if (S_ISDIR(st.st_mode))
		return result;

	// Checks the table of contents against its checksum
	Xar archive(xar_open(path.c_str(), READ));
	if (!archive)
		throw std::runtime_error("Could not open package: " + path);
	if (!verifyFiles(archive))
	{
		result.status = "package is invalid (checksum did not verify)";
		return result;
	}

	// An archive can have an RSA and a CMS signature. The CMS one is the newer form and decides when it is there.
	xar_signature_t rsa = nullptr, cms = nullptr;
	for (xar_signature_t s = xar_signature_first(archive.get()); s; s = xar_signature_next(s))
	{
		const char* type = xar_signature_type(s);
		if (type && strcmp(type, "CMS") == 0)
			cms = cms ? cms : s;
		else
			rsa = rsa ? rsa : s;
	}
	if (!rsa && !cms)
		return result;

	Signer signer;
	if (cms ? verifyCms(archive, cms, signer) : verifyRsa(archive, rsa, signer))
		judge(signer, result);
	else
		result.status = "invalid signature";
	return result;
}
