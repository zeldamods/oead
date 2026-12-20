import struct

import oead


def test_truncate_str_table():
    data = bytes([
        0x59, 0x42, 0x0A, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 
        0xC1, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x00, 0x00, 0x00, 0x00, 0xC2, 0x01, 0x00, 0x00, 
        0x0C, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x66, 0x6F, 0x6F, 0x00, 0xC2, 0x01, 0x00, 0x00, 
        0x0C, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x62, 0x61, 0x72, 0x00,
    ])
    assert oead.byml.from_binary(data) == oead.byml.Hash({ "foo" : "bar" })
    parsed = oead.byml.from_binary(data[:-2])
    assert parsed.get("foo") == "ba"

def relocated_key_table_document(key_table):
    header = b"YB" + struct.pack("<HIII", 10, 0x10, 0, 0x10 + len(key_table))
    root = bytes([0xC1, 1, 0, 0, 0, 0, 0, 0xD1]) + struct.pack("<i", 5)
    return header + key_table + root


def test_relocated_str_table():
    # As in TotK's reader: the first string offset also points at the base, and each string is
    # at table + base + offset.
    key_table = bytes([0xC5, 1, 0, 0]) + struct.pack("<IIQ", 0xC, 0xE, 8) + b"a\0\0\0"
    data = relocated_key_table_document(key_table)
    assert oead.byml.from_binary(data) == oead.byml.Hash({"a": oead.S32(5)})


def test_relocated_str_table_without_end_offset():
    key_table = bytes([0xC5, 1, 0, 0]) + struct.pack("<IQ", 0x8, 8) + b"a\0\0\0"
    data = relocated_key_table_document(key_table)
    assert oead.byml.from_binary(data) == oead.byml.Hash({"a": oead.S32(5)})
