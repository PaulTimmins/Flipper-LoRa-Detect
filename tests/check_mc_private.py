"""Check the signed GPS-free advert and addressed private text independently."""
import ctypes as C
import hashlib
import hmac
import struct
import subprocess
import tempfile
from pathlib import Path
import sys

import numpy as np
from scipy import signal

from cryptography.hazmat.primitives.asymmetric import ed25519
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import lora_decode as phy


class Identity(C.Structure):
    _fields_ = [
        ("uid", C.c_uint8 * 12), ("node", C.c_uint32),
        ("mc_private", C.c_uint8 * 64), ("mc_public", C.c_uint8 * 32),
        ("mt_private", C.c_uint8 * 32), ("mt_public", C.c_uint8 * 32),
    ]


class Wave(C.Structure):
    _fields_ = [
        ("first", C.POINTER(C.c_uint8)), ("second", C.POINTER(C.c_uint8)),
        ("first_size", C.c_size_t), ("second_size", C.c_size_t),
        ("samples", C.c_uint32), ("position", C.c_uint32),
        ("quantum", C.c_uint), ("cancelled", C.c_void_p),
        ("context", C.c_void_p), ("extra", C.POINTER(C.c_uint8)),
        ("extra_size", C.c_size_t),
    ]


with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    stub = tmp / "bridge.c"
    stub.write_text('''
#include "payload.h"
#include "mc_private.h"
#include <string.h>
void randombytes(unsigned char* out, unsigned long long n) { memset(out, 0, n); }
int private_text(const unsigned char* packet, unsigned length,
                 const LoraIdentity* identity, const unsigned char* peer,
                 char* text) {
    LoraPayloadResult result = {0};
    result.status = LoraPayloadCrcOk;
    result.payload_complete = true;
    result.length = length;
    memcpy(result.data, packet, length);
    int ok = lora_mc_private_describe(&result, identity, peer);
    if(ok) memcpy(text, result.text, sizeof(result.text));
    return ok;
}
int private_ack(const unsigned char* packet, unsigned length,
                const LoraIdentity* identity, const unsigned char* peer,
                unsigned char ack[6]) {
    LoraPayloadResult result = {0};
    result.status = LoraPayloadCrcOk;
    result.payload_complete = true;
    result.length = length;
    memcpy(result.data, packet, length);
    if(!lora_mc_private_describe(&result, identity, peer)) return 0;
    memcpy(ack, result.private_ack, result.private_ack_len);
    return result.private_ack_len;
}
int receipt_hash(const unsigned char* packet, unsigned length,
                 const LoraIdentity* identity, const unsigned char* peer,
                 unsigned char hash[4]) {
    LoraPayloadResult result = {0};
    result.status = LoraPayloadCrcOk;
    result.payload_complete = true;
    result.length = length;
    memcpy(result.data, packet, length);
    if(!lora_mc_private_describe(&result, identity, peer) || !result.receipt_valid) return 0;
    memcpy(hash, result.receipt_hash, 4);
    return 1;
}
int plain_ack_hash(const unsigned char* packet, unsigned length, unsigned char hash[4]) {
    LoraPayloadResult result = {0};
    result.status = LoraPayloadCrcOk;
    result.payload_complete = true;
    result.length = length;
    memcpy(result.data, packet, length);
    return lora_mc_plain_ack_hash(&result, hash);
}
''')
    so = tmp / "private.so"
    subprocess.run([
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unterminated-string-initialization",
        "-I", str(ROOT / "app"), str(stub),
        *[str(ROOT / "app" / source) for source in (
            "mc_private.c", "mc_public.c", "protocol.c", "identity_name.c",
            "crypto/tweetnacl.c", "transmit_wave.c")],
        "-o", str(so),
    ], check=True)
    lib = C.CDLL(str(so))
    lib.lora_mc_advert_packet.restype = C.c_size_t
    lib.lora_mc_private_describe.restype = C.c_bool
    lib.private_text.restype = C.c_int
    seed = bytes(range(32))
    signing = ed25519.Ed25519PrivateKey.from_private_bytes(seed)
    own_public = signing.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    expanded = bytearray(hashlib.sha512(seed).digest())
    expanded[0] &= 248
    expanded[31] &= 63
    expanded[31] |= 64
    identity = Identity()
    identity.mc_private[:] = expanded
    identity.mc_public[:] = own_public
    output = (C.c_uint8 * 128)()
    length = lib.lora_mc_advert_packet(output, C.byref(identity), b"Flipper", 1791754245, 2)
    advert = bytes(output[:length])
    assert length == 110 and advert[:2] == b"\x11\x40"
    assert advert[102:] == b"\x81Flipper"
    signing.public_key().verify(advert[38:102], advert[2:38] + advert[102:])
    assert advert[34:38] == struct.pack("<I", 1791754245)
    # Slightly less than the current decoder object, leaving a safety margin.
    first, second = (C.c_uint8 * 16384)(), (C.c_uint8 * 24000)()
    wave = Wave(first, second, len(first), len(second), 0, 0, 0, None, None, None, 0)
    lib.lora_tx_waveform.restype = C.c_bool
    assert lib.lora_tx_waveform(C.byref(wave), output, length, False)
    assert wave.quantum == 2 and 0 < wave.samples * wave.quantum < 2_000_000
    packed = bytes(first) + bytes(second)
    levels = np.repeat(
        np.unpackbits(np.frombuffer(packed, dtype=np.uint8), bitorder="little")[:wave.samples],
        wave.quantum,
    ).astype(float)
    iq = signal.hilbert(signal.fftconvolve(
        levels, signal.firwin(513, [7000, 76500], pass_zero=False, fs=1_000_000), "same"))
    chips, period = 128, 2048
    start = int((32 + 4.25) * period)

    def symbol(i):
        t = np.arange(chips) * period / chips
        at = start + i * period + t
        value = np.interp(at, np.arange(len(iq)), iq.real) + 1j * np.interp(
            at, np.arange(len(iq)), iq.imag)
        reference = np.exp(-2j * np.pi * (10000 * t + 62500 * t * t / (2 * period)) / 1_000_000)
        return int(abs(np.fft.fft(value * reference)).argmax())

    header_symbols = [symbol(i) for i in range(8)]
    header = [phy.hamming_dec(c, 4)[0] for c in phy.deinterleave(
        [phy.gray(((x - 1) % chips) // 4) for x in header_symbols], 5, 8)]
    assert phy.header_check(header) == header[3] * 16 + header[4]
    assert header[0] * 16 + header[1] == length
    nibbles = header[5:]
    blocks = ((2 * (length + 2) + 6) // 7) * 5
    for i in range(0, blocks, 5):
        symbols = [symbol(8 + i + j) for j in range(5)]
        for codeword in phy.deinterleave([phy.gray((x - 1) % chips) for x in symbols], 7, 5):
            nibble, valid = phy.hamming_dec(codeword, 1)
            assert valid
            nibbles.append(nibble)
    recovered, crc = phy.assemble(nibbles, length, True)
    assert bytes(recovered) == advert and phy.lora_crc_ok(recovered, crc)
    for bad_width in (0, 4):
        assert not lib.lora_mc_advert_packet(output, C.byref(identity), b"Flipper", 1, bad_width)

    peer_signing = ed25519.Ed25519PrivateKey.from_private_bytes(bytes(range(32, 64)))
    peer_public = peer_signing.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    secret = (C.c_uint8 * 32)()
    assert not lib.lora_ed25519_exchange(secret, (C.c_uint8 * 32).from_buffer_copy(peer_public), identity.mc_private)
    # The independent X25519 exchange must agree with MeshCore's Ed25519 conversion.
    from cryptography.hazmat.primitives.asymmetric import x25519
    peer_scalar = bytearray(hashlib.sha512(bytes(range(32, 64))).digest()[:32])
    peer_scalar[0] &= 248
    peer_scalar[31] &= 63
    peer_scalar[31] |= 64
    expected = x25519.X25519PrivateKey.from_private_bytes(bytes(peer_scalar)).exchange(
        x25519.X25519PrivateKey.from_private_bytes(bytes(expanded[:32])).public_key())
    assert bytes(secret) == expected
    plain = struct.pack("<I", 1791754245) + b"\0Hello privately\0"
    plain += bytes(-len(plain) % 16)
    cipher = Cipher(algorithms.AES(expected[:16]), modes.ECB()).encryptor().update(plain)
    mac = hmac.digest(expected, cipher, "sha256")[:2]
    packet = bytes([0x0A, 0x40, own_public[0], peer_public[0]]) + mac + cipher
    text = C.create_string_buffer(240)
    assert lib.private_text((C.c_uint8 * len(packet)).from_buffer_copy(packet), len(packet),
                            C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public), text)
    assert text.value == b"Hello privately"
    ack = (C.c_uint8 * 6)()
    ack_len = lib.private_ack((C.c_uint8 * len(packet)).from_buffer_copy(packet), len(packet),
                              C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public), ack)
    expected_ack = hashlib.sha256(plain[:5 + len(b"Hello privately")] + peer_public).digest()[:4]
    assert ack_len == 6 and bytes(ack[:4]) == expected_ack and ack[4] == 0
    ack_packet = (C.c_uint8 * 8)()
    lib.lora_mc_ack_packet.restype = C.c_size_t
    assert lib.lora_mc_ack_packet(ack_packet, ack, ack_len, 2, 0x5A) == 8
    assert bytes(ack_packet) == b"\x0d\x40" + expected_ack + b"\x00\x5a"
    ack_wave = Wave(first, second, len(first), len(second))
    assert lib.lora_tx_waveform(C.byref(ack_wave), ack_packet, 8, False)
    outgoing = (C.c_uint8 * 128)()
    sent_hash = (C.c_uint8 * 4)()
    lib.lora_mc_direct_text_packet.restype = C.c_size_t
    dm_len = lib.lora_mc_direct_text_packet(
        outgoing, C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public),
        b"Hello from Flipper", 1791754246, 2, sent_hash)
    dm = bytes(outgoing[:dm_len])
    assert dm_len == 38 and dm[:4] == bytes([0x09, 0x40, peer_public[0], own_public[0]])
    assert hmac.digest(expected, dm[6:], "sha256")[:2] == dm[4:6]
    decrypted = Cipher(algorithms.AES(expected[:16]), modes.ECB()).decryptor().update(dm[6:])
    assert decrypted[:5] == struct.pack("<I", 1791754246) + b"\0"
    assert decrypted[5:23] == b"Hello from Flipper"
    assert decrypted[23:] == bytes(len(decrypted) - 23)
    assert bytes(sent_hash) == hashlib.sha256(
        decrypted[:23] + own_public).digest()[:4]
    path_clear = b"\x40\x03" + bytes(sent_hash) + bytes(10)
    path_cipher = Cipher(algorithms.AES(expected[:16]), modes.ECB()).encryptor().update(path_clear)
    path_packet = bytes([0x21, 0x40, own_public[0], peer_public[0]]) + \
        hmac.digest(expected, path_cipher, "sha256")[:2] + path_cipher
    received_hash = (C.c_uint8 * 4)()
    assert lib.receipt_hash((C.c_uint8 * len(path_packet)).from_buffer_copy(path_packet),
                            len(path_packet), C.byref(identity),
                            (C.c_uint8 * 32).from_buffer_copy(peer_public), received_hash)
    assert bytes(received_hash) == bytes(sent_hash)
    plain_ack = bytes([0x0D, 0x41, 0xCE, 0xAC]) + bytes(sent_hash) + b"\0\x42"
    assert lib.plain_ack_hash((C.c_uint8 * len(plain_ack)).from_buffer_copy(plain_ack),
                              len(plain_ack), received_hash)
    assert bytes(received_hash) == bytes(sent_hash)
    peer_identity = Identity()
    peer_expanded = bytearray(hashlib.sha512(bytes(range(32, 64))).digest())
    peer_expanded[0] &= 248
    peer_expanded[31] &= 63
    peer_expanded[31] |= 64
    peer_identity.mc_private[:] = peer_expanded
    peer_identity.mc_public[:] = peer_public
    assert lib.private_text((C.c_uint8 * dm_len).from_buffer_copy(dm), dm_len,
                            C.byref(peer_identity), (C.c_uint8 * 32).from_buffer_copy(own_public), text)
    assert text.value == b"Hello from Flipper"
    dm_wave = Wave(first, second, len(first), len(second))
    assert lib.lora_tx_waveform(C.byref(dm_wave), outgoing, dm_len, False)
    assert not lib.lora_mc_direct_text_packet(
        outgoing, C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public),
        b"", 1, 2, sent_hash)
    tampered = bytearray(packet)
    tampered[-1] ^= 1
    assert not lib.private_text((C.c_uint8 * len(packet)).from_buffer_copy(tampered), len(packet),
                                C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public), text)
    other = bytearray(packet)
    other[2] ^= 1
    assert not lib.private_text((C.c_uint8 * len(packet)).from_buffer_copy(other), len(packet),
                                C.byref(identity), (C.c_uint8 * 32).from_buffer_copy(peer_public), text)
    print("PASS private DM, expected ACK, authenticated path receipt, plain ACK and waveform")
