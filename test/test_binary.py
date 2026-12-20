import struct

import pytest
import oead


def roundtrip(data):
    return oead.byml.from_binary(oead.byml.to_binary(data, False, 10))


def test_zero_aligned_binary():
    with pytest.raises(oead.InvalidDataError):
        oead.byml.to_binary(oead.byml.AlignedBinary(b"", oead.U32(0)), False, 10)


def test_zero_aligned_binary_in_container():
    data = oead.byml.Hash({"a": oead.byml.AlignedBinary(b"x", oead.U32(0))})
    with pytest.raises(oead.InvalidDataError):
        oead.byml.to_binary(data, False, 10)


def test_empty_binary_at_end_of_file():
    data = oead.byml.Hash({"a": oead.Bytes(b"")})
    assert roundtrip(data) == data


def test_empty_aligned_binary_at_end_of_file():
    data = oead.byml.Hash({"a": oead.byml.AlignedBinary(b"", oead.U32(4))})
    assert roundtrip(data) == data


def test_non_power_of_two_alignment():
    data = oead.byml.Hash({"a": oead.byml.AlignedBinary(b"abc", oead.U32(3))})
    assert roundtrip(data) == data


def test_binary_size_past_end_of_file():
    header = b"YB" + struct.pack("<HIII", 10, 0x10, 0, 0x20)
    key_table = bytes([0xC2, 1, 0, 0]) + struct.pack("<II", 0xC, 0xE) + b"a\0\0\0"
    root = bytes([0xC1, 1, 0, 0, 0, 0, 0, 0xA1]) + struct.pack("<I", 0x2C)
    for size in [5, 0xFFFFFFF0]:
        binary = struct.pack("<I", size) + b"zzzz"
        with pytest.raises(oead.InvalidDataError):
            oead.byml.from_binary(header + key_table + root + binary)


def test_alignment_must_fit_in_32_bits():
    binary = oead.byml.AlignedBinary()
    with pytest.raises(TypeError):
        binary.alignment = 2**32


def test_aligned_binary_text_data_must_be_binary():
    with pytest.raises(oead.InvalidDataError):
        oead.byml.from_text("!aligned_binary {Alignment: !u 4, Data: YWJj}")

