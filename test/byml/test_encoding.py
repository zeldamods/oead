import codecs

import pytest
import oead


def test_round_trip():
    document = oead.byml.Hash({
        "ア": "α",
        "α": oead.byml.Array(["ア"]),
        "name": "ascii",
    })

    data = bytes(oead.byml.to_binary(document, big_endian=True, version=1, encoding="cp932"))

    assert "ア".encode("cp932") in data
    assert "ア".encode("utf-8") not in data
    assert oead.byml.from_binary(data, encoding="cp932") == document


def test_round_trip_v10_containers():
    strings = oead.byml.MonoTypedArray(oead.byml.Array(["α", "ア"]), oead.byml.Type.String)
    document = oead.byml.OrderedHash({
        "α": oead.byml.Hash32({1: "ア"}),
        "ア": oead.byml.Hash64({2: strings}),
        "name": oead.byml.OrderedHash32({3: oead.byml.OrderedHash64({4: "α"})}),
    })

    data = bytes(oead.byml.to_binary(document, big_endian=False, version=10, encoding="cp932"))

    assert "ア".encode("utf-8") not in data and "α".encode("utf-8") not in data
    loaded = oead.byml.from_binary(data, encoding="cp932")
    assert list(loaded.keys()) == ["α", "ア", "name"]
    assert oead.byml.to_text(loaded) == oead.byml.to_text(document)


def test_keys_sorted_by_encoded_bytes():
    # UTF-8 sorts α before ア; Shift-JIS sorts ア first.
    document = oead.byml.Hash({"α": oead.S32(1), "ア": oead.S32(2)})

    data = bytes(oead.byml.to_binary(document, big_endian=False, version=2, encoding="cp932"))

    assert data.find("ア".encode("cp932")) < data.find("α".encode("cp932"))


def test_reading_without_encoding_raises():
    document = oead.byml.Hash({"ア": oead.S32(1)})
    data = bytes(oead.byml.to_binary(document, big_endian=False, version=2, encoding="cp932"))

    loaded = oead.byml.from_binary(data)

    with pytest.raises(UnicodeDecodeError):
        list(loaded.keys())


def test_to_text_after_decoding():
    document = oead.byml.Hash({"ア": "α"})
    data = bytes(oead.byml.to_binary(document, big_endian=False, version=2, encoding="cp932"))

    text = oead.byml.to_text(oead.byml.from_binary(data, encoding="cp932"))

    assert "ア" in text and "α" in text


def test_keys_that_decode_to_the_same_text_are_rejected():
    data = bytearray(oead.byml.to_binary(
        oead.byml.Hash({"aa": oead.S32(1), "bb": oead.S32(2)}),
        big_endian=False,
        version=2,
    ))
    # Both decode to "≒" in cp932.
    i = data.find(b"aa")
    data[i:i + 2] = b"\x87\x90"
    i = data.find(b"bb")
    data[i:i + 2] = b"\x81\xe0"

    with pytest.raises(ValueError, match="identical"):
        oead.byml.from_binary(bytes(data), encoding="cp932")


def test_keys_that_encode_to_the_same_bytes_are_rejected():
    # Python's shift_jis codec encodes both to 0x5c.
    document = oead.byml.Hash({"\\": oead.S32(1), "¥": oead.S32(2)})

    with pytest.raises(ValueError, match="identical"):
        oead.byml.to_binary(document, big_endian=False, version=2, encoding="shift_jis")


@pytest.mark.parametrize("encoding", ["no-such-encoding", "hex", "rot13"])
def test_unknown_or_non_text_encoding_is_rejected(encoding):
    empty = oead.byml.Hash()
    data = bytes(oead.byml.to_binary(empty, big_endian=False, version=2))

    with pytest.raises(LookupError):
        oead.byml.to_binary(empty, big_endian=False, version=2, encoding=encoding)
    with pytest.raises(LookupError):
        oead.byml.from_binary(data, encoding=encoding)


def test_undecodable_string_raises():
    data = bytes(oead.byml.to_binary(oead.byml.Hash({"key": "α"}), big_endian=False, version=2))

    with pytest.raises(UnicodeDecodeError):
        oead.byml.from_binary(data, encoding="ascii")


def test_unencodable_string_raises_and_leaves_document_unchanged():
    document = oead.byml.Hash({"key": "α", "other": "é"})
    before = oead.byml.to_text(document)

    with pytest.raises(UnicodeEncodeError):
        oead.byml.to_binary(document, big_endian=False, version=2, encoding="shift_jis")

    assert oead.byml.to_text(document) == before


def test_encoding_with_zero_bytes_is_rejected():
    document = oead.byml.Hash({"key": "value"})

    with pytest.raises(ValueError, match="zero byte"):
        oead.byml.to_binary(document, big_endian=False, version=2, encoding="utf-16-le")


def test_document_stays_readable_while_codec_runs():
    document = oead.byml.Hash({"a": "x", "b": "y"})
    lengths_seen = []

    def encode(text, errors="strict"):
        lengths_seen.append(len(document))
        return text.encode("utf-8"), len(text)

    def decode(data, errors="strict"):
        return bytes(data).decode("utf-8"), len(data)

    def search(name):
        if name == "oead_test_spy":
            return codecs.CodecInfo(encode, decode, name="oead_test_spy")
        return None

    codecs.register(search)
    try:
        oead.byml.to_binary(document, big_endian=False, version=2, encoding="oead_test_spy")
    finally:
        codecs.unregister(search)

    assert lengths_seen and all(length == 2 for length in lengths_seen)
