"""journey360 360convert: the PS3 decryption the conversion needs, for the user's own purchase.

- the PKG's files (retail PKGs: AES-128-CTR under the public PS3 package key),
- the license's key from the .rap (rap_to_rif),
- NPDRM SELFs (EBOOT.BIN, the .sprx modules) to ELF,
- license-bound EDATs (Guard.txt.edat) to their plain bytes.

The algorithms are RPCS3's (Crypto/unpkg, unself, unedat, key_vault); the key material is the published PS3 key set.
Needs pycryptodome (AES, CMAC).
"""
import hashlib, struct, zlib

from Crypto.Cipher import AES
from Crypto.Hash import CMAC

PKG_KEY = bytes.fromhex("2e7b71d7c9c9a14ea3221f188828b8f8")
RAP_KEY = bytes.fromhex("869f7745c13fd890ccf29188e3cc3edf")
RAP_PBOX = bytes.fromhex("0c030604010b0f08020700050a0e0d09")
RAP_E1 = bytes.fromhex("a93e1fd67c55a329b75fdda62a95c7a5")
RAP_E2 = bytes.fromhex("67d45da3296d006a4e7c537bf5538c74")
NP_KLIC_KEY = bytes.fromhex("f2fbca7a75b04edc1390638ccdfdd1ee")
NP_KLIC_FREE = bytes.fromhex("72f990788f9cff745725f08e4c128387")
# NPDRM SELF keys by key revision (the SCE header's): Journey (NPUA80275) signs its EBOOT and modules with 0x16.
NPDRM_KEYS = {
    0x16: (bytes.fromhex("7910340483E419E55F0D33E4EA5410EEEC3AF47814667ECA2AA9D75602B14D4B"),
           bytes.fromhex("4AD981431B98DFD39B6388EDAD742A8E")),
}


def be32(b, o): return struct.unpack_from(">I", b, o)[0]
def be64(b, o): return struct.unpack_from(">Q", b, o)[0]


# ---- .rap -> the license (RIF) key -------------------------------------------------------------------------------
def rap_to_rif(rap: bytes) -> bytes:
    key = bytearray(AES.new(RAP_KEY, AES.MODE_ECB).decrypt(rap[:16]))
    for _ in range(5):
        for i in range(16):
            p = RAP_PBOX[i]
            key[p] ^= RAP_E1[p]
        for i in range(15, 0, -1):
            p, pp = RAP_PBOX[i], RAP_PBOX[i - 1]
            key[p] ^= key[pp]
        o = 0
        for i in range(16):
            p = RAP_PBOX[i]
            kc = (key[p] - o) & 0xFF
            ec2 = RAP_E2[p]
            if o != 1 or kc != 0xFF:
                o = 1 if kc < ec2 else 0
                key[p] = (kc - ec2) & 0xFF
            elif kc == 0xFF:
                key[p] = (kc - ec2) & 0xFF
            else:
                key[p] = kc
    return bytes(key)


# ---- NPDRM SELF -> ELF ------------------------------------------------------------------------------------------
class SelfError(Exception):
    pass


def self_info(s: bytes) -> dict:
    if s[:4] != b"SCE\0":
        raise SelfError("not a SELF")
    i = {"key_rev": struct.unpack_from(">H", s, 8)[0], "meta_off": be32(s, 12), "hdr_len": be64(s, 16)}
    (i["appinfo"], i["elf"], i["phdr"], i["shdr"], i["secinfo"], _, i["ctrl"], i["ctrl_size"]) = \
        struct.unpack_from(">8Q", s, 0x28)
    i["self_type"] = be32(s, i["appinfo"] + 12)
    i["license"] = None
    o, end = i["ctrl"], i["ctrl"] + i["ctrl_size"]
    while o < end:
        t, size = be32(s, o), be32(s, o + 4)
        if t == 3 and s[o + 0x10:o + 0x14] == b"NPD\0":
            i["license"] = be32(s, o + 0x18)
            i["content_id"] = s[o + 0x20:o + 0x50].rstrip(b"\0").decode("ascii", "replace")
        if not size:
            break
        o += size
    return i


def _meta_info(s: bytes, i: dict, rif_key: bytes, erk: bytes, riv: bytes) -> bytes:
    mi = s[i["meta_off"] + 0x20:i["meta_off"] + 0x60]
    if i["self_type"] == 8:   # NPDRM: a layer under the license's key first
        npdrm = NP_KLIC_FREE if i["license"] == 3 else rif_key
        k = AES.new(NP_KLIC_KEY, AES.MODE_ECB).decrypt(npdrm)
        mi = AES.new(k, AES.MODE_CBC, iv=bytes(16)).decrypt(mi)
    return AES.new(erk, AES.MODE_CBC, iv=riv).decrypt(mi)


def meta_key_ok(s: bytes, rif_key: bytes, erk: bytes, riv: bytes) -> bool:
    mi = _meta_info(s, self_info(s), rif_key, erk, riv)
    return mi[16:32] == bytes(16) and mi[48:64] == bytes(16)


def self_to_elf(s: bytes, rif_key: bytes, erk: bytes, riv: bytes) -> bytes:
    i = self_info(s)
    mi = _meta_info(s, i, rif_key, erk, riv)
    if mi[16:32] != bytes(16) or mi[48:64] != bytes(16):
        raise SelfError("wrong key for this SELF")
    start = i["meta_off"] + 0x60
    hdrs = s[start:i["hdr_len"]]
    hdrs = AES.new(mi[0:16], AES.MODE_CTR, nonce=b"", initial_value=mi[32:48]).decrypt(hdrs)
    n_sec, n_key = be32(hdrs, 12), be32(hdrs, 16)
    secs = [struct.unpack_from(">QQ8I", hdrs, 0x20 + k * 0x30) for k in range(n_sec)]
    kbase = 0x20 + n_sec * 0x30
    keys = [hdrs[kbase + k * 16:kbase + k * 16 + 16] for k in range(n_key)]
    eh = s[i["elf"]:i["elf"] + 64]
    phoff, shoff = be64(eh, 0x20), be64(eh, 0x28)
    phnum, shnum = struct.unpack_from(">H", eh, 0x38)[0], struct.unpack_from(">H", eh, 0x3C)[0]
    phdrs = s[i["phdr"]:i["phdr"] + phnum * 56]
    out = bytearray(eh)

    def put(off, b):
        if len(out) < off + len(b):
            out.extend(bytes(off + len(b) - len(out)))
        out[off:off + len(b)] = b

    put(phoff, phdrs)
    for (doff, dsize, typ, pidx, hashed, sha1_idx, enc, kidx, ividx, comp) in secs:
        if typ != 2:
            continue
        data = s[doff:doff + dsize]
        if enc == 3:
            data = AES.new(keys[kidx], AES.MODE_CTR, nonce=b"", initial_value=keys[ividx]).decrypt(data)
        if comp == 2:
            data = zlib.decompress(data)
        p_off = be64(phdrs, pidx * 56 + 8)
        put(p_off, data)
    if shoff and i["shdr"] and shnum:
        put(shoff, s[i["shdr"]:i["shdr"] + shnum * 64])
    return bytes(out)


def decrypt_self(s: bytes, rif_key: bytes) -> bytes:
    i = self_info(s)
    if i["key_rev"] not in NPDRM_KEYS:
        raise SelfError(f"no key for SELF key revision 0x{i['key_rev']:X} (this converter knows Journey NPUA80275)")
    erk, riv = NPDRM_KEYS[i["key_rev"]]
    return self_to_elf(s, rif_key, erk, riv)


# ---- PKG ----------------------------------------------------------------------------------------------------------
class PkgError(Exception):
    pass


class Pkg:
    """A finalized (retail) PS3 PKG: its items, read and decrypted on demand (AES-128-CTR, counter = riv + block)."""

    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(0xC0)
        if h[:4] != b"\x7fPKG":
            raise PkgError("not a PS3 .pkg file")
        if struct.unpack_from(">H", h, 4)[0] != 0x8000:
            raise PkgError("not a retail (finalized) package")
        self.item_count = be32(h, 0x14)
        self.data_off, self.data_size = be64(h, 0x20), be64(h, 0x28)
        self.content_id = h[0x30:0x60].rstrip(b"\0").decode("ascii", "replace")
        self.riv = int.from_bytes(h[0x70:0x80], "big")

    def read(self, off, size):
        """size bytes of the decrypted data area from off (relative to the data area)."""
        first = off & ~15
        self.f.seek(self.data_off + first)
        raw = self.f.read((off + size - first + 15) & ~15)
        ctr = ((self.riv + (first >> 4)) & ((1 << 128) - 1)).to_bytes(16, "big")
        dec = AES.new(PKG_KEY, AES.MODE_CTR, nonce=b"", initial_value=ctr).decrypt(raw)
        return dec[off - first:off - first + size]

    def items(self):
        table = self.read(0, self.item_count * 0x20)
        for k in range(self.item_count):
            name_off, name_size, d_off, d_size, flags = struct.unpack_from(">IIQQI", table, k * 0x20)
            name = self.read(name_off, name_size).decode("utf-8", "replace")
            yield name, d_off, d_size, (flags & 0xFF) == 4

    def extract(self, name_off, size, out_path, chunk=8 << 20, progress=None):
        with open(out_path, "wb") as o:
            done = 0
            while done < size:
                n = min(chunk, size - done)
                o.write(self.read(name_off + done, n))
                done += n
                if progress:
                    progress(n)
