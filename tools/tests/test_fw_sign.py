import subprocess, sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import fw_sign
from test_fw_image_desc import image

REPO = Path(__file__).resolve().parents[2]


def keypair(tmp_path, name="k", curve="prime256v1"):
    key = tmp_path / f"{name}.key.pem"
    pub = tmp_path / f"{name}.pub.pem"
    subprocess.run(["openssl", "ecparam", "-name", curve, "-genkey", "-noout", "-out", str(key)], check=True)
    subprocess.run(["openssl", "ec", "-in", str(key), "-pubout", "-out", str(pub)], check=True,
                   capture_output=True)
    return key, pub


def manifest(tmp_path, text='{"kit": "full"}\n'):
    p = tmp_path / "manifest.json"
    p.write_text(text)
    return p


def test_sign_round_trip(tmp_path):
    key, pub = keypair(tmp_path)
    m = manifest(tmp_path)
    sig = fw_sign.sign(m, key)
    assert sig[0] == 0x30 and len(sig) <= 72            # DER SEQUENCE, P-256 size
    assert fw_sign.verify(m, sig, pub)


def test_a_flipped_manifest_byte_fails(tmp_path):
    key, pub = keypair(tmp_path)
    m = manifest(tmp_path)
    sig = fw_sign.sign(m, key)
    data = bytearray(m.read_bytes())
    data[3] ^= 0x01
    m.write_bytes(bytes(data))
    assert not fw_sign.verify(m, sig, pub)


def test_another_key_fails(tmp_path):
    key, _ = keypair(tmp_path, "a")
    _, other = keypair(tmp_path, "b")
    m = manifest(tmp_path)
    assert not fw_sign.verify(m, fw_sign.sign(m, key), other)


def test_refuses_a_key_that_is_not_p256(tmp_path):
    key, _ = keypair(tmp_path, "big", curve="secp384r1")
    with pytest.raises(SystemExit, match="P-256"):
        fw_sign.sign(manifest(tmp_path), key)


def test_header_round_trip_and_verify(tmp_path):
    key, pub = keypair(tmp_path)
    der = fw_sign.public_der(pub)
    text = fw_sign.header_text([der])
    assert "#define FW_SIGN_KEY_COUNT 1" in text
    assert fw_sign.header_keys(text) == [der]
    header = tmp_path / "fw_sign_pubkey.h"
    header.write_text(text)
    m = manifest(tmp_path)
    assert fw_sign.verify_with_header(header, m, fw_sign.sign(m, key))
    other_key, _ = keypair(tmp_path, "other")
    assert not fw_sign.verify_with_header(header, m, fw_sign.sign(m, other_key))


def test_header_without_keys_and_with_too_many(tmp_path):
    text = fw_sign.header_text([])
    assert "#define FW_SIGN_KEY_COUNT 0" in text
    assert text.count("{nullptr, 0},") == 2
    assert fw_sign.header_keys(text) == []
    ders = [fw_sign.public_der(keypair(tmp_path, f"k{i}")[1]) for i in range(3)]
    with pytest.raises(SystemExit, match="at most 2"):
        fw_sign.header_text(ders)


def test_committed_header_matches_the_public_keys_in_config():
    # A header generated from any other key (a local test key, say) must
    # never reach a commit: release images would then trust that key.
    pems = sorted((REPO / "config" / "fw_signing").glob("*.pub.pem"))
    expected = fw_sign.header_text([fw_sign.public_der(p) for p in pems])
    assert (REPO / "components" / "crosspad-fw" / "fw_sign_pubkey.h").read_text() == expected


def _official(tmp_path, *pubs):
    header = tmp_path / "fw_sign_pubkey.h"
    header.write_text(fw_sign.header_text([fw_sign.public_der(p) for p in pubs]))
    return lambda data: fw_sign.image_is_official(header, data)


def test_an_image_signature_round_trip(tmp_path):
    key, pub = keypair(tmp_path)
    _, other = keypair(tmp_path, "other")
    plain = image()
    signed = fw_sign.sign_image(plain, key)
    assert signed[:len(plain)] == plain and len(signed) == len(plain) + fw_sign.SEAL_TRAILER.size
    assert fw_sign.sign_image(signed, key)[:len(plain)] == plain      # replaces, never stacks
    assert len(fw_sign.sign_image(signed, key)) == len(signed)
    assert _official(tmp_path, other, pub)(signed)
    assert not _official(tmp_path, pub)(plain)
    assert not _official(tmp_path, other)(signed)


def test_a_signature_moved_to_another_image_is_not_official(tmp_path):
    key, pub = keypair(tmp_path)
    signed = fw_sign.sign_image(image(), key)
    assert not _official(tmp_path, pub)(image(version=b"9.9.9") + signed[-fw_sign.SEAL_TRAILER.size:])


def test_a_manifest_signature_is_not_an_image_signature(tmp_path):
    key, pub = keypair(tmp_path)
    plain = image()
    digest_as_manifest = tmp_path / "manifest.json"
    digest_as_manifest.write_bytes(plain[-32:])
    raw = fw_sign._der_to_raw(fw_sign.sign(digest_as_manifest, key))
    trailer = fw_sign.SEAL_TRAILER.pack(fw_sign.SEAL_TRAILER_MAGIC, fw_sign.SEAL_TRAILER_VERSION, raw)
    assert not _official(tmp_path, pub)(plain + trailer)


@pytest.mark.parametrize("damage", ["magic", "no_hash", "flipped", "short"])
def test_only_a_whole_image_is_signed(tmp_path, damage):
    key, _ = keypair(tmp_path)
    data = bytearray(image())
    if damage == "magic":
        data[0] = 0
    elif damage == "no_hash":
        data[23] = 0
    elif damage == "flipped":
        data[0x40] ^= 1
    else:
        data = data[:-1]
    with pytest.raises(SystemExit):
        fw_sign.sign_image(bytes(data), key)


@pytest.mark.parametrize("r, s", [(1, 2), (0x80 << 248, 0x7F << 240), ((1 << 256) - 1, 0xFF)])
def test_signature_encodings_convert_both_ways(r, s):
    raw = r.to_bytes(32, "big") + s.to_bytes(32, "big")
    assert fw_sign._der_to_raw(fw_sign._raw_to_der(raw)) == raw


def test_the_layout_matches_the_firmware():
    text = (REPO / "components/crosspad-seal/include/seal_format.h").read_text()
    assert f"0x{fw_sign.SEAL_TRAILER_MAGIC:08x}u" in text
    assert f"#define SEAL_TRAILER_VERSION {fw_sign.SEAL_TRAILER_VERSION}u" in text
    assert f'#define SEAL_IMAGE_DOMAIN    "{fw_sign.SEAL_IMAGE_DOMAIN.decode()}"' in text
