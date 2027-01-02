#!/usr/bin/env python3
# Copyright (C) 2027 Lubos Dolezel
#
# Makes signed-packages.tar.gz for pkgutil-signature.sh and pkgutil-expand.sh: a small package, signed and damaged in many
# ways, one with a pbzx payload, and two whose file names lead out of the directory they are expanded into. The keys are made here and thrown away. Needs python3 and its "cryptography" module.
# The format of the signatures: xar.1 and the source of libxar for where they are and for the RSA one, RFC 5652 for the
# CMS one, whose content is the checksum of the table of contents, and RFC 3161 for the timestamp in it.
# Usage: make-signed-packages.py [output]
import base64, datetime, hashlib, io, lzma, os, re, struct, sys, tarfile, zlib
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa, utils
from cryptography.x509.oid import NameOID, ObjectIdentifier

DER = serialization.Encoding.DER
DEVELOPER_ID_INSTALLER = '1.2.840.113635.100.4.13'
SERVER_AUTH, TIME_STAMPING = '1.3.6.1.5.5.7.3.1', '1.3.6.1.5.5.7.3.8'
ALGORITHMS = {'sha1': (hashes.SHA1, 1, '1.3.14.3.2.26'), 'sha256': (hashes.SHA256, 3, '2.16.840.1.101.3.4.2.1'),
              'sha512': (hashes.SHA512, 4, '2.16.840.1.101.3.4.2.3')}


# Needs more than 32 bits
FAR = 1 << 32


def year(y):
    return datetime.datetime(y, 1, 1)


class Identity:
    def __init__(self, name, issuer=None, usage=None, start=2010, end=2120):
        self.key = rsa.generate_private_key(65537, 2048)
        self.name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name),
                               x509.NameAttribute(NameOID.ORGANIZATION_NAME, 'Darling')])
        issuer = issuer or self
        authority = usage is None
        builder = (x509.CertificateBuilder().subject_name(self.name).issuer_name(issuer.name)
                   .public_key(self.key.public_key()).serial_number(x509.random_serial_number())
                   .not_valid_before(year(start)).not_valid_after(year(end))
                   .add_extension(x509.BasicConstraints(authority, None), True)
                   .add_extension(x509.SubjectKeyIdentifier.from_public_key(self.key.public_key()), False)
                   .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(issuer.key.public_key()), False)
                   .add_extension(x509.KeyUsage(not authority, False, False, False, False, authority, authority, False, False), True))
        if usage:
            builder = builder.add_extension(x509.ExtendedKeyUsage([ObjectIdentifier(usage)]), True)
        self.certificate = builder.sign(issuer.key, hashes.SHA256())
        self.der = self.certificate.public_bytes(DER)


# --- DER (X.690) and CMS

def tlv(tag, *parts):
    body = b''.join(parts)
    n = len(body)
    length = bytes([n]) if n < 128 else bytes([0x80 | (n.bit_length() + 7) // 8]) + n.to_bytes((n.bit_length() + 7) // 8, 'big')
    return bytes([tag]) + length + body


def oid(text):
    numbers = [int(n) for n in text.split('.')]
    out = bytearray()
    for n in [numbers[0] * 40 + numbers[1]] + numbers[2:]:
        part = [n & 0x7f]
        while n > 0x7f:
            n >>= 7
            part.append(0x80 | n & 0x7f)
        out += bytes(reversed(part))
    return tlv(6, bytes(out))


def integer(n):
    return tlv(2, n.to_bytes(n.bit_length() // 8 + 1, 'big'))


def sequence(*parts):
    return tlv(0x30, *parts)


def algorithm(o):
    return sequence(oid(o), tlv(5))


SHA256_OID = ALGORITHMS['sha256'][2]


def cms(content_type, content, detached, signer, certificates, unsigned=None, extra=()):
    """A SignedData with one signer; unsigned(signature) gives the unsigned attributes."""
    attributes = tlv(0x31, *sorted([
        sequence(oid('1.2.840.113549.1.9.3'), tlv(0x31, oid(content_type))),
        sequence(oid('1.2.840.113549.1.9.4'), tlv(0x31, tlv(4, hashlib.sha256(content).digest()))), *extra], key=lambda a: (len(a), a)))
    signature = signer.key.sign(attributes, padding.PKCS1v15(), hashes.SHA256())
    info = [integer(1), sequence(signer.certificate.issuer.public_bytes(), integer(signer.certificate.serial_number)),
            algorithm(SHA256_OID), b'\xa0' + attributes[1:], algorithm('1.2.840.113549.1.1.1'), tlv(4, signature)]
    if unsigned:
        info.append(tlv(0xa1, unsigned(signature)))
    encapsulated = [oid(content_type)] + ([] if detached else [tlv(0xa0, tlv(4, content))])
    data = sequence(integer(1 if detached else 3), tlv(0x31, algorithm(SHA256_OID)), sequence(*encapsulated),
                    tlv(0xa0, *[c.der for c in certificates]), tlv(0x31, sequence(*info)))
    return sequence(oid('1.2.840.113549.1.7.2'), tlv(0xa0, data))


def timestamp(authority, certificates, when, over=None):
    """The unsigned attribute of a CMS signature with a timestamp token; over replaces what is stamped."""
    def attribute(signature):
        digest = hashlib.sha256(signature if over is None else over).digest()
        info = sequence(integer(1), oid('1.2.3.4.1'), sequence(algorithm(SHA256_OID), tlv(4, digest)), integer(4711),
                        tlv(0x18, when.strftime('%Y%m%d%H%M%SZ').encode()))
        signing_certificate = sequence(oid('1.2.840.113549.1.9.16.2.47'), tlv(0x31, sequence(sequence(sequence(
            tlv(4, hashlib.sha256(authority.der).digest()))))))
        token = cms('1.2.840.113549.1.9.16.1.4', info, False, authority, certificates, extra=[signing_certificate])
        return sequence(oid('1.2.840.113549.1.9.16.2.14'), tlv(0x31, token))
    return attribute


# --- The package

def archive(files, pack=True):
    out = b''
    for number, (name, mode, data) in enumerate(files + [('TRAILER!!!', 0, b'')]):
        out += b'070707%06o%06o%06o%06o%06o%06o%06o%011o%06o%011o' % (0, number, mode, 0, 0, 1, 0, 1700000000, len(name) + 1, len(data))
        out += name.encode() + b'\0' + data
    if not pack:
        return out
    packer = zlib.compressobj(9, zlib.DEFLATED, 31)
    return packer.compress(out) + packer.flush()


FILES = [
    ('PackageInfo', b'<pkg-info format-version="2" identifier="org.darlinghq.test.signed" version="1" install-location="/" auth="none"/>\n'),
    ('Payload', archive([('.', 0o40755, b''), ('./file', 0o100644, b'signed payload\n' * 20)])),
]


def pbzx(data, size):
    """Chunks of xz data, with their sizes in front; one that would not get smaller is stored."""
    chunks = [data[i:i + size] for i in range(0, len(data), size)]
    out = b'pbzx' + struct.pack('>Q', size)
    for chunk in chunks:
        packed = lzma.compress(chunk)
        packed = packed if len(packed) < len(chunk) else chunk
        out += struct.pack('>QQ', len(chunk), len(packed)) + packed
    return out


def write(name, signer=None, certificates=(), forms=('RSA',), checksum='sha1', edit=None, rehash=False, damage=None,
          key=None, over=None, unsigned=None, no_file_checksum=False, padded=6144, header=None, rename=None, files=FILES):
    hash_class, number, _ = ALGORITHMS[checksum]
    size = hash_class.digest_size
    forms = forms if signer else ()
    lengths = {'RSA': 256, 'CMS': padded}
    offset = size
    toc = '<checksum style="%s"><size>%d</size><offset>0</offset></checksum><creation-time>2027-01-02T00:00:00</creation-time>' % (checksum, size)
    for form in forms:
        keys = ''.join('<X509Certificate>%s</X509Certificate>' % base64.encodebytes(c.der).decode().strip() for c in certificates)
        element = 'signature' if form == 'RSA' else 'x-signature'
        toc += ('<%s style="%s"><offset>%d</offset><size>%d</size><KeyInfo xmlns="http://www.w3.org/2000/09/xmldsig#"><X509Data>'
                '%s</X509Data></KeyInfo></%s>' % (element, form, offset, lengths[form], keys, element))
        offset += lengths[form]
    heap, entries = b'', ''
    for index, (path, data) in enumerate(files):
        sums = '' if no_file_checksum else ''.join('<%s-checksum style="sha1">%s</%s-checksum>' % (k, hashlib.sha1(data).hexdigest(), k)
                                                   for k in ('archived', 'extracted'))
        entries += ('<file id="%d"><data><length>%d</length><offset>%d</offset><size>%d</size><encoding style="application/octet-stream"/>%s</data>'
                '<type>file</type><mode>0644</mode><name>%s</name></file>' % (index + 1, len(data), offset + len(heap), len(data), sums, path))
        heap += data
    toc += rename(entries) if rename else entries
    toc = '<?xml version="1.0" encoding="UTF-8"?>\n<xar><toc>%s</toc></xar>\n' % toc
    packed = zlib.compress(toc.encode())
    digest = hashlib.new(checksum, packed).digest()
    signatures = b''
    for form in forms:
        if form == 'RSA':
            value = (key or signer).key.sign(digest if over is None else over, padding.PKCS1v15(), utils.Prehashed(hash_class()))
        else:
            value = cms('1.2.840.113549.1.7.1', digest if over is None else over, True, signer, certificates, unsigned)
        if damage == form:
            value = value[:-1] + bytes([value[-1] ^ 1])  # the last byte of the signature itself
        assert len(value) <= lengths[form]
        signatures += value.ljust(lengths[form], b'\0')
    if edit:
        changed = edit(toc)
        assert changed != toc
        toc, packed = changed, zlib.compress(changed.encode())
        if rehash:
            digest = hashlib.new(checksum, packed).digest()
    if damage == 'payload':
        heap = heap[:-30] + bytes([heap[-30] ^ 0xff]) + heap[-29:]
    if damage == 'truncated':
        heap = heap[:-40]
    data = struct.pack('>4sHHQQI', b'xar!', 28, 1, len(packed), len(toc.encode()), number if header is None else header)
    return name + '.pkg', data + packed + digest + signatures + heap


def far_checksum(packages):
    """A script that puts the checksum of the changed table of contents of far-checksum.pkg where that says it is, 4 GB away."""
    package = dict(packages)['far-checksum.pkg']
    length = struct.unpack('>Q', package[8:16])[0]
    octal = ''.join('\\%03o' % b for b in hashlib.sha1(package[28:28 + length]).digest())
    return 'far-checksum.sh', ("printf '%s' | dd of=far-checksum.pkg bs=1 seek=%d conv=notrunc\n" % (octal, 28 + length + FAR)).encode()


def main():
    output = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'signed-packages.tar.gz')
    root, stranger = Identity('Darling Test Root'), Identity('Darling Test Stranger')
    inter = Identity('Darling Test Intermediate', root)
    leaf = Identity('Darling Test Installer', inter, DEVELOPER_ID_INSTALLER)
    expired = Identity('Darling Test Expired', inter, DEVELOPER_ID_INSTALLER, 2015, 2018)
    future = Identity('Darling Test Future', inter, DEVELOPER_ID_INSTALLER, 2100)
    server = Identity('Darling Test Server', inter, SERVER_AUTH)
    alone = Identity('Darling Test Alone', None, DEVELOPER_ID_INSTALLER)
    clock, other_clock = Identity('Darling Test Clock', root, TIME_STAMPING), Identity('Darling Test Other Clock', stranger, TIME_STAMPING)
    chain, old = [leaf, inter, root], [expired, inter, root]
    when = datetime.datetime(2017, 5, 6, 7, 8, 9)
    large = [('.', 0o40755, b''), ('./first', 0o100644, b'0123456789' * 20000), ('./second', 0o100644, os.urandom(70000)), ('./third', 0o100644, b'end\n')]
    both, mode = ('RSA', 'CMS'), lambda toc: toc.replace('<mode>0644</mode>', '<mode>0755</mode>', 1)
    stamp = timestamp(clock, [clock, root], when)

    packages = [
        write('unsigned'),
        write('unsigned-toc', edit=mode),
        write('unsigned-payload', damage='payload'),
        write('rsa', leaf, chain),
        write('both', leaf, chain, both),
        write('cms', leaf, chain, ('CMS',)),
        write('cms-sha256', leaf, chain, ('CMS',), 'sha256'),
        write('reordered', leaf, [leaf, root, inter]),
        write('leaf-only', leaf, [leaf]),
        write('alone', alone, [alone]),
        write('server', server, [server, inter, root]),
        write('expired', expired, old),
        write('future', future, [future, inter, root]),
        write('expired-stamped', expired, old, ('CMS',), unsigned=stamp),
        write('expired-stamped-late', expired, old, ('CMS',), unsigned=timestamp(clock, [clock, root], datetime.datetime(2019, 1, 1))),
        write('expired-stranger-stamp', expired, old, ('CMS',), unsigned=timestamp(other_clock, [other_clock, stranger], when)),
        write('expired-other-stamp', expired, old, ('CMS',), unsigned=timestamp(clock, [clock, root], when, over=b'something else')),
        write('no-certificates', leaf, []),
        write('rsa-sha256', leaf, chain, checksum='sha256'),
        write('wrong-key', leaf, chain, key=root),
        write('damaged-rsa', leaf, chain, damage='RSA'),
        write('damaged-cms', leaf, chain, both, damage='CMS'),
        write('other-cms', leaf, chain, both, over=b'x' * 20),
        write('toc', leaf, chain, both, edit=mode),
        write('toc-rehashed', leaf, chain, edit=mode, rehash=True),
        write('toc-rehashed-cms', leaf, chain, ('CMS',), edit=mode, rehash=True),
        write('no-toc-checksum', leaf, chain, edit=lambda toc: toc.replace('checksum style="sha1"', 'checksum style="none"', 1), header=0),
        write('payload', leaf, chain, both, damage='payload'),
        write('truncated', leaf, chain, damage='truncated'),
        write('no-file-checksums', leaf, chain, no_file_checksum=True),
        write('far-checksum', leaf, chain, edit=lambda toc: toc.replace('<offset>0</offset></checksum>', '<offset>%d</offset></checksum>' % FAR, 1)),
        write('pbzx', files=[FILES[0], ('Payload', pbzx(archive(large, False), 65536))]),
        write('truncated-no-checksums', no_file_checksum=True, damage='truncated'),
        write('name-climbs', rename=lambda entries: entries.replace('<name>Payload<', '<name>../climbed<')),
        write('name-through-link', rename=lambda entries: '<file id="9"><type>symlink</type><link type="directory">..</link><name>up</name>'
              + entries.replace('<name>Payload<', '<name>climbed<') + '</file>'),
    ]
    with tarfile.open(output, 'w:gz') as tar:
        for name, data in packages + [far_checksum(packages), ('root.pem', root.certificate.public_bytes(serialization.Encoding.PEM))]:
            entry = tarfile.TarInfo(name)
            entry.size, entry.mtime, entry.mode = len(data), 1700000000, 0o644
            tar.addfile(entry, io.BytesIO(data))


main()
