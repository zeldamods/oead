import struct

import pytest
import oead


MAX_NESTING_DEPTH = 256


def binary_document(body):
    return b"YB" + struct.pack("<HIII", 2, 0, 0, 0x10) + body


def array_header(num_entries):
    return bytes([0xC0]) + num_entries.to_bytes(3, "little")


def array_holding_array(child_offset):
    return array_header(1) + bytes([0xC0, 0, 0, 0]) + struct.pack("<I", child_offset)


def nested_arrays_document(depth):
    body = b""
    for i in range(depth - 1):
        body += array_holding_array(0x10 + 12 * (i + 1))
    body += array_header(0)
    return binary_document(body)


def test_array_containing_itself():
    data = binary_document(array_holding_array(0x10))
    with pytest.raises(oead.InvalidDataError, match="refers to itself or to one of its ancestors"):
        oead.byml.from_binary(data)


def test_array_containing_its_ancestor():
    data = binary_document(array_holding_array(0x1C) + array_holding_array(0x10))
    with pytest.raises(oead.InvalidDataError, match="refers to itself or to one of its ancestors"):
        oead.byml.from_binary(data)


def test_deeply_nested_binary():
    oead.byml.from_binary(nested_arrays_document(MAX_NESTING_DEPTH))
    with pytest.raises(oead.InvalidDataError, match="nested too deeply"):
        oead.byml.from_binary(nested_arrays_document(MAX_NESTING_DEPTH + 1))


def nested_arrays_text(depth):
    return "[" * depth + "]" * depth


def test_deeply_nested_text():
    oead.byml.from_text(nested_arrays_text(MAX_NESTING_DEPTH))
    with pytest.raises(oead.InvalidDataError, match="nested too deeply"):
        oead.byml.from_text(nested_arrays_text(MAX_NESTING_DEPTH + 1))


def fanned_out_document(levels):
    body = b""
    for i in range(levels):
        next_offset = 0x10 + 16 * (i + 1)
        body += array_header(2) + bytes([0xC0, 0xC0, 0, 0])
        body += struct.pack("<II", next_offset, next_offset)
    body += array_header(0)
    return binary_document(body)


def test_containers_shared_exponentially():
    with pytest.raises(oead.InvalidDataError, match="too many nodes"):
        oead.byml.from_binary(fanned_out_document(16))


def test_shared_containers():
    rail = oead.byml.Hash({"Translate": oead.byml.Array([oead.F32(0.0)] * 3)})
    for i in range(10):
        rail = oead.byml.Hash({
            "Links": oead.byml.Hash({"NextPoint": oead.byml.Array([rail])}),
            "Translate": oead.byml.Array([oead.F32(float(i))] * 3),
        })
    document = oead.byml.Hash({"Rails": oead.byml.Array([rail] * 50)})

    data = oead.byml.to_binary(document, False, 2)

    assert oead.byml.from_binary(data) == document


@pytest.mark.parametrize("text", ["- !u", "- !l", "- !ul", "!ul"])
def test_empty_tagged_integer(text):
    with pytest.raises(RuntimeError):
        oead.byml.from_text(text)


def test_invalid_utf8_string_to_text():
    data = bytearray(oead.byml.to_binary(oead.byml.Hash({
        "alpha": oead.S32(1),
        "beta": oead.S32(4),
        "mid": oead.S32(3),
        "zzzz": oead.S32(2),
    }), False, 2))
    i = data.find(b"zzzz")
    data[i:i + 4] = b"z\x80zz"
    document = oead.byml.from_binary(bytes(data))
    with pytest.raises(RuntimeError):
        oead.byml.to_text(document)
