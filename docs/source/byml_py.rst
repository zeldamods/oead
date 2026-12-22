#############
BYML (Python)
#############

.. include:: parts/py_common.rst
.. include:: parts/byml_common.rst

Quick usage
===========

* To read a BYML: :func:`oead.byml.from_binary`
* To write a BYML: :func:`oead.byml.to_binary`
* To read a YAML: :func:`oead.byml.from_text`
* To write a YAML: :func:`oead.byml.to_text`

.. code-block:: py

    import oead
    with open("ActorInfo.product.byml", "rb") as f:
       info = oead.Byml.from_binary(f.read())
    # info is a dict-like
    info["Actors"]
    # Array(...)
    info["Actors"][0]
    # Hash({'bugMask': Byml(S32(1)), ..., 'name': Byml('EnemyFortressMgrTag'), ...})
    info["Actors"][0]["name"]
    # 'EnemyFortressMgrTag'

Non-UTF-8 strings
=================

Some older games (e.g. Wii U titles) store BYML strings in Shift-JIS rather than UTF-8.
Pass the encoding when reading and writing such files:

.. code-block:: py

    stages = oead.byml.from_binary(data, encoding="cp932")
    # Strings and keys are now regular Python str and can also be converted to YAML.
    data = oead.byml.to_binary(stages, big_endian=True, version=1, encoding="cp932")

Without ``encoding``, strings are kept as stored: such a file still loads and saves unchanged,
but reading a string that is not valid UTF-8 raises ``UnicodeDecodeError``, and
:func:`oead.byml.to_text` raises ``RuntimeError``.

Errors raised when converting:

* ``LookupError``: unknown encoding, or a codec that is not a text encoding (e.g. ``"hex"``).
* ``UnicodeDecodeError`` / ``UnicodeEncodeError``: a string cannot be converted.
* ``ValueError``: two keys of a hash become identical after conversion, or an encoded string
  contains a zero byte (BYML strings end at the first zero byte, so UTF-16 and UTF-32 cannot be used).

Conversion is not always byte-exact: some cp932 characters have more than one byte code
(e.g. ``87 90`` and ``81 E0`` both mean "≒"), and writing always uses the same one.

Reference
=========

.. class:: oead.byml.Array

    Lightweight list-like object. Can be cast to a list.

.. class:: oead.byml.Hash

    Lightweight dict-like object with string keys. Can be cast to a dict.

.. class:: oead.byml.Hash32

    Lightweight dict-like object with u32 keys. Can be cast to a dict.

.. class:: oead.byml.Hash64

    Lightweight dict-like object with u64 keys. Can be cast to a dict.

.. class:: oead.byml.OrderedHash

    Like :class:`oead.byml.Hash`, but keeps insertion order.

.. class:: oead.byml.OrderedHash32

    Like :class:`oead.byml.Hash32`, but keeps insertion order.

.. class:: oead.byml.OrderedHash64

    Like :class:`oead.byml.Hash64`, but keeps insertion order.

.. class:: oead.byml.MonoTypedArray

    Array whose elements all have the type given by ``type`` (a :class:`oead.byml.Type`).
    Element types are checked when the array is constructed, parsed or serialized, but not
    when ``elements`` is modified.

.. class:: oead.byml.AlignedBinary

    Binary data (``data``) that is stored at an offset that is a multiple of ``alignment``.

The following unions can be used in type annotations and ``isinstance`` checks:

.. data:: oead.byml.Byml

    Anything that can be stored in a document or passed to the functions below: a
    :data:`oead.byml.Node`, or a ``bytes``, ``list`` or ``dict`` that is converted to one.

.. data:: oead.byml.Node

    Anything that can be read from a document: a :data:`oead.byml.ContainerNode` or a
    :data:`oead.byml.ValueNode`.

.. data:: oead.byml.ContainerNode

    An :data:`oead.byml.ArrayNode` or a :data:`oead.byml.HashNode`.

.. data:: oead.byml.ArrayNode

    :class:`oead.byml.Array` or :class:`oead.byml.MonoTypedArray`.

.. data:: oead.byml.HashNode

    Any of the hash types, ordered or not.

.. data:: oead.byml.ValueNode

    Any type that is not a container: ``None``, strings, binary data, booleans and numbers.

.. autofunction:: oead.byml.from_binary

    See also :cpp:type:`oead::Byml::FromBinary`

.. autofunction:: oead.byml.to_binary

    See also :cpp:type:`oead::Byml::ToBinary`

.. autofunction:: oead.byml.from_text

    See also :cpp:type:`oead::Byml::FromText`

.. autofunction:: oead.byml.to_text

    See also :cpp:type:`oead::Byml::ToText`

.. note:: The following getters mirror the behaviour of Nintendo's BYML library. Some of them will perform type conversions automatically. If value types are incorrect, a TypeError exception is thrown.

.. autofunction:: oead.byml.get_bool
.. autofunction:: oead.byml.get_double
.. autofunction:: oead.byml.get_float
.. autofunction:: oead.byml.get_int
.. autofunction:: oead.byml.get_int64
.. autofunction:: oead.byml.get_string
.. autofunction:: oead.byml.get_uint
.. autofunction:: oead.byml.get_uint64
