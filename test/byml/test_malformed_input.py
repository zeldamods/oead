import struct

import pytest
import oead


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
