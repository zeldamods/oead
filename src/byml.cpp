/**
 * Copyright (C) 2020 leoetlino <leo@leolam.fr>
 *
 * This file is part of oead.
 *
 * oead is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * oead is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with oead.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <absl/algorithm/container.h>
#include <absl/container/flat_hash_map.h>
#include <absl/hash/hash.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <string_view>

#include <oead/byml.h>
#include <oead/util/align.h>
#include <oead/util/binary_reader.h>
#include <oead/util/bit_utils.h>
#include <oead/util/iterator_utils.h>
#include <oead/util/scope_guard.h>
#include <oead/util/variant_utils.h>

namespace oead {

namespace byml {

struct ResHeader {
  /// “BY” (big endian) or “YB” (little endian).
  std::array<char, 2> magic;
  /// Format version (1-4).
  u16 version;
  /// Offset to the key table, relative to start (usually 0x010)
  /// May be 0 if no hash nodes are used. Must be a string table node (0xc2).
  u32 key_table_offset;
  /// Offset to the string table, relative to start. May be 0 if no strings are used.
  /// Must be a string table node (0xc2).
  u32 string_table_offset;
  /// Offset to the root node, relative to start. May be 0 if the document is totally empty.
  /// Must be either an array node (0xc0) or a hash node (0xc1).
  u32 root_node_offset;
};
static_assert(sizeof(ResHeader) == 0x10);

enum class NodeType : u8 {
  Hash32 = 0x20,
  Hash64 = 0x21,
  OrderedHash32 = 0x30,
  OrderedHash64 = 0x31,
  String = 0xa0,
  Binary = 0xa1,
  AlignedBinary = 0xa2,
  Array = 0xc0,
  Hash = 0xc1,
  StringTable = 0xc2,
  PathTable = 0xc3,  // Unsupported
  OrderedHash = 0xc4,
  RelocatedStringTable = 0xc5,
  MonoTypedArray = 0xc8,
  Bool = 0xd0,
  Int = 0xd1,
  Float = 0xd2,
  UInt = 0xd3,
  Int64 = 0xd4,
  UInt64 = 0xd5,
  Double = 0xd6,
  Null = 0xff,
};

constexpr NodeType GetNodeType(Byml::Type type) {
  constexpr std::array map{
      NodeType::Null,          NodeType::String,        NodeType::Binary,
      NodeType::AlignedBinary, NodeType::Array,         NodeType::MonoTypedArray,
      NodeType::Hash,          NodeType::OrderedHash,   NodeType::Hash32,
      NodeType::Hash64,        NodeType::OrderedHash32, NodeType::OrderedHash64,
      NodeType::Bool,          NodeType::Int,           NodeType::Float,
      NodeType::UInt,          NodeType::Int64,         NodeType::UInt64,
      NodeType::Double,
  };
  return map[u8(type)];
}

constexpr Byml::Type GetBymlType(NodeType type) {
  switch (type) {
  case NodeType::Hash32:
    return Byml::Type::Hash32;
  case NodeType::Hash64:
    return Byml::Type::Hash64;
  case NodeType::OrderedHash32:
    return Byml::Type::OrderedHash32;
  case NodeType::OrderedHash64:
    return Byml::Type::OrderedHash64;
  case NodeType::String:
    return Byml::Type::String;
  case NodeType::Binary:
    return Byml::Type::Binary;
  case NodeType::AlignedBinary:
    return Byml::Type::AlignedBinary;
  case NodeType::Array:
    return Byml::Type::Array;
  case NodeType::Hash:
    return Byml::Type::Hash;
  case NodeType::OrderedHash:
    return Byml::Type::OrderedHash;
  case NodeType::MonoTypedArray:
    return Byml::Type::MonoTypedArray;
  case NodeType::Bool:
    return Byml::Type::Bool;
  case NodeType::Int:
    return Byml::Type::Int;
  case NodeType::Float:
    return Byml::Type::Float;
  case NodeType::UInt:
    return Byml::Type::UInt;
  case NodeType::Int64:
    return Byml::Type::Int64;
  case NodeType::UInt64:
    return Byml::Type::UInt64;
  case NodeType::Double:
    return Byml::Type::Double;
  case NodeType::Null:
    return Byml::Type::Null;
  default:
    throw InvalidDataError("Invalid node type");
  }
}

template <typename T = NodeType>
constexpr bool IsOrderedContainerType(T type) {
  return type == T::OrderedHash32 || type == T::OrderedHash64 || type == T::OrderedHash;
}

template <typename T = NodeType>
constexpr bool IsContainerType(T type) {
  return type == T::Array || type == T::MonoTypedArray || type == T::Hash || type == T::Hash32 ||
         type == T::Hash64 || IsOrderedContainerType(type);
}

template <typename T = NodeType>
constexpr bool IsLongType(T type) {
  return type == T::Int64 || type == T::UInt64 || type == T::Double;
}

template <typename T = NodeType>
constexpr bool IsBinaryType(T type) {
  return type == T::Binary || type == T::AlignedBinary;
}

template <typename T = NodeType>
constexpr bool IsNonInlineType(T type) {
  return IsContainerType(type) || IsLongType(type) || IsBinaryType(type);
}

constexpr bool IsValidVersion(int version) {
  return 1 <= version && version <= 10;
}

class StringTableParser {
public:
  StringTableParser() = default;
  StringTableParser(util::BinaryReader& reader, u32 offset) : m_offset{offset} {
    if (offset == 0)
      return;
    const auto type = reader.Read<NodeType>(offset);
    const auto num_entries = reader.ReadU24();
    if (!type || (*type != NodeType::StringTable && *type != NodeType::RelocatedStringTable) ||
        !num_entries)
      throw InvalidDataError("Invalid string table");
    if (*type == NodeType::RelocatedStringTable) {
      // The first string offset also locates the base that is added to every string offset.
      const auto first_offset = reader.Read<u32>();
      const auto base =
          first_offset ? reader.Read<u64>(size_t(offset) + *first_offset) : std::nullopt;
      if (!base)
        throw InvalidDataError("Invalid string table: failed to read base offset");
      m_is_relocated = true;
      m_base = *base;
    }
    m_size = *num_entries;
  }

  std::string GetString(util::BinaryReader& reader, u32 idx) const {
    if (idx >= m_size)
      throw std::out_of_range("Invalid string table entry index");

    const auto rel_offset = reader.Read<u32>(m_offset + 4 + 4 * idx);
    // Games read relocated strings up to their null terminator without using the next offset,
    // so it is not known whether these tables have an end offset.
    if (m_is_relocated) {
      if (!rel_offset)
        throw InvalidDataError("Invalid string table: failed to read offsets");
      return reader.ReadString(m_offset + m_base + *rel_offset);
    }

    // This is safe even for idx = N - 1 since the offset array has N+1 elements.
    const auto next_rel_offset = reader.Read<u32>();
    if (!rel_offset || !next_rel_offset)
      throw InvalidDataError("Invalid string table: failed to read offsets");
    if (*next_rel_offset < *rel_offset)
      throw InvalidDataError("Invalid string table: inconsistent offsets");

    const size_t max_len = *next_rel_offset - *rel_offset;
    const size_t str_offset = m_offset + m_base + *rel_offset;
    return reader.ReadString(str_offset, max_len);
  }

private:
  u32 m_offset = 0;
  u32 m_size = 0;
  bool m_is_relocated = false;
  u64 m_base = 0;
};

// Every reference to a shared container is loaded as a separate copy, so a few hundred bytes can
// expand into billions of nodes. Game files create under one node per byte.
constexpr size_t MaxNodesPerInputByte = 16;

class Parser {
public:
  Parser(std::span<const u8> data) {
    if (data.size() < sizeof(ResHeader))
      throw InvalidDataError("Invalid header");

    const bool is_big_endian = data[0] == 'B' && data[1] == 'Y';
    const bool is_little_endian = data[0] == 'Y' && data[1] == 'B';
    const auto endianness = is_big_endian ? util::Endianness::Big : util::Endianness::Little;
    if (!is_big_endian && !is_little_endian)
      throw InvalidDataError("Invalid magic");

    m_reader = {data, endianness};
    m_remaining_nodes = MaxNodesPerInputByte * data.size();

    const u16 version = *m_reader.Read<u16>(offsetof(ResHeader, version));
    if (!IsValidVersion(version))
      throw InvalidDataError("Unexpected version");

    m_hash_key_table =
        StringTableParser(m_reader, *m_reader.Read<u32>(offsetof(ResHeader, key_table_offset)));
    m_string_table =
        StringTableParser(m_reader, *m_reader.Read<u32>(offsetof(ResHeader, string_table_offset)));

    // In MK8 byamls, there is an extra offset to a path table here
    u32 root_node_offset = *m_reader.Read<u32>(offsetof(ResHeader, root_node_offset));
    size_t header_end = m_reader.Tell();
    if (root_node_offset != 0) {
      const auto type = m_reader.Read<NodeType>(root_node_offset);
      if (type == NodeType::PathTable)
        throw UnsupportedError("Path nodes unsupported");
    }

    m_root_node_offset = root_node_offset;
    m_reader.Seek(header_end);
  }

  Byml Parse() {
    if (m_root_node_offset == 0)
      return Byml::Null();
    return ParseRootNode(m_root_node_offset);
  }

private:
  std::span<const u8> ReadBinaryData(u32 header_offset, size_t header_size) {
    const auto size = m_reader.Read<u32>(header_offset);
    const size_t data_start = size_t(header_offset) + header_size;
    const size_t file_size = m_reader.span().size();
    if (!size || data_start > file_size || *size > file_size - data_start)
      throw InvalidDataError("Invalid value node: out-of-range binary data");
    return std::span<const u8>(m_reader.span()).subspan(data_start, *size);
  }

  Byml ParseValueNode(u32 offset, NodeType type) {
    const auto raw = m_reader.Read<u32>(offset);
    if (!raw)
      throw InvalidDataError("Invalid value node");

    const auto read_long_value = [this, raw] {
      const auto long_value = m_reader.Read<u64>(*raw);
      if (!long_value)
        throw InvalidDataError("Invalid value node: failed to read long value");
      return *long_value;
    };

    switch (type) {
    case NodeType::String:
      return Byml{m_string_table.GetString(m_reader, *raw)};
    case NodeType::Binary: {
      const auto data = ReadBinaryData(*raw, sizeof(u32));
      return Byml{std::vector<u8>(data.begin(), data.end())};
    }
    case NodeType::AlignedBinary: {
      const auto data = ReadBinaryData(*raw, 2 * sizeof(u32));
      const u32 align = m_reader.Read<u32>(*raw + sizeof(u32)).value();
      const size_t data_start = size_t(*raw) + 2 * sizeof(u32);
      if (align == 0 || data_start % align != 0)
        throw InvalidDataError("Invalid value node: binary data is not aligned properly");
      return Byml{Byml::AlignedBinary{{data.begin(), data.end()}, align}};
    }
    case NodeType::Bool:
      return *raw != 0;
    case NodeType::Int:
      return S32(*raw);
    case NodeType::Float:
      return F32(util::BitCast<f32>(*raw));
    case NodeType::UInt:
      return U32(*raw);
    case NodeType::Int64:
      return S64(read_long_value());
    case NodeType::UInt64:
      return U64(read_long_value());
    case NodeType::Double:
      return F64(util::BitCast<f64>(read_long_value()));
    case NodeType::Null:
      return Byml::Null();
    default:
      throw InvalidDataError("Invalid value node: unexpected type");
    }
  }

  Byml ParseContainerChildNode(u32 offset, NodeType type) {
    if (IsContainerType(type))
      return ParseContainerNode(m_reader.Read<u32>(offset).value());
    return ParseValueNode(offset, type);
  }

  std::vector<u32> ParseIndexOrder(u32 offset, u32 count) {
    const size_t index_size = count < 0x100   ? sizeof(u8) :
                              count < 0x10000 ? sizeof(u16) :
                                                sizeof(u32);
    m_reader.Seek(offset);
    std::vector<u32> indices(count);
    std::vector<bool> seen(count);
    for (u32 i = 0; i < count; ++i) {
      switch (index_size) {
      case sizeof(u8):
        indices[i] = m_reader.Read<u8>().value();
        break;
      case sizeof(u16):
        indices[i] = m_reader.Read<u16>().value();
        break;
      case sizeof(u32):
        indices[i] = m_reader.Read<u32>().value();
        break;
      }

      if (indices[i] >= count || seen[indices[i]])
        throw InvalidDataError("Invalid index remapping");
      seen[indices[i]] = true;
    }

    return indices;
  }

  template <typename T, bool Ordered>
  Byml ParseIntHashNode(u32 offset, u32 size) {
    using KeyType = T::key_type;
    T result;
    constexpr size_t entry_size = sizeof(KeyType) + 4;
    const u32 types_offset = offset + 4 + entry_size * size;
    if constexpr (Ordered) {
      const u32 index_offset = util::AlignUp(types_offset + sizeof(NodeType) * size, 4);
      const std::vector<u32> indices = ParseIndexOrder(index_offset, size);
      result.reserve(size);
      for (const auto index : indices) {
        const auto type = m_reader.Read<NodeType>(types_offset + index);
        const auto key = m_reader.Read<KeyType>(offset + 4 + entry_size * index);
        result.emplace(key.value(),
                       ParseContainerChildNode(offset + 4 + entry_size * index + sizeof(KeyType),
                                               type.value()));
      }
    } else {
      for (u32 i = 0; i < size; ++i) {
        const auto type = m_reader.Read<NodeType>(types_offset + i);
        const auto key = m_reader.Read<KeyType>(offset + 4 + entry_size * i);
        result.emplace(
            key.value(),
            ParseContainerChildNode(offset + 4 + entry_size * i + sizeof(KeyType), type.value()));
      }
    }
    return Byml{std::move(result)};
  }

  Byml ParseArrayNode(u32 offset, u32 size) {
    Byml::Array result;
    result.reserve(size);
    const u32 values_offset = util::AlignUp(offset + 4 + size, 4);
    for (u32 i = 0; i < size; ++i) {
      const auto type = m_reader.Read<NodeType>(offset + 4 + i);
      result.emplace_back(ParseContainerChildNode(values_offset + 4 * i, type.value()));
    }
    return Byml{std::move(result)};
  }

  Byml ParseMonoTypedArrayNode(u32 offset, u32 size) {
    Byml::MonoTypedArray result;
    result.elements.reserve(size);
    const u32 values_offset = util::AlignUp(offset + 4 + 1, 4);
    const auto type = m_reader.Read<NodeType>(offset + 4);
    result.type = GetBymlType(type.value());
    for (u32 i = 0; i < size; ++i) {
      result.elements.emplace_back(ParseContainerChildNode(values_offset + 4 * i, type.value()));
    }
    return Byml{std::move(result)};
  }

  template <bool Ordered>
  Byml ParseHashNode(u32 offset, u32 size) {
    using ResultType = std::conditional_t<Ordered, Byml::OrderedHash, Byml::Hash>;
    ResultType result;
    if constexpr (Ordered) {
      const auto index_offset = offset + 4 + 8 * size;
      const std::vector<u32> indices = ParseIndexOrder(index_offset, size);
      result.reserve(size);
      for (const auto index : indices) {
        const u32 entry_offset = offset + 4 + 8 * index;
        const auto name_idx = m_reader.ReadU24(entry_offset);
        const auto type = m_reader.Read<NodeType>(entry_offset + 3);
        result.emplace(m_hash_key_table.GetString(m_reader, name_idx.value()),
                       ParseContainerChildNode(entry_offset + 4, type.value()));
      }
    } else {
      for (u32 i = 0; i < size; ++i) {
        const u32 entry_offset = offset + 4 + 8 * i;
        const auto name_idx = m_reader.ReadU24(entry_offset);
        const auto type = m_reader.Read<NodeType>(entry_offset + 3);
        result.emplace(m_hash_key_table.GetString(m_reader, name_idx.value()),
                       ParseContainerChildNode(entry_offset + 4, type.value()));
      }
    }
    return Byml{std::move(result)};
  }

  Byml ParseContainerNode(u32 offset) {
    const auto type = m_reader.Read<NodeType>(offset);
    const auto num_entries = m_reader.ReadU24();
    if (!type || !num_entries)
      throw InvalidDataError("Invalid container node");

    if (absl::c_linear_search(m_container_path, offset))
      throw InvalidDataError("Invalid container node: refers to itself or to one of its ancestors");
    if (m_container_path.size() >= Byml::MaxNestingDepth)
      throw InvalidDataError("Invalid container node: nested too deeply");
    if (*num_entries > m_remaining_nodes)
      throw InvalidDataError("Invalid container node: too many nodes for the size of the document");
    m_remaining_nodes -= *num_entries;
    m_container_path.push_back(offset);
    util::ScopeGuard path_guard{[this] { m_container_path.pop_back(); }};

    switch (*type) {
    case NodeType::Hash32:
      return ParseIntHashNode<Byml::Hash32, false>(offset, *num_entries);
    case NodeType::Hash64:
      return ParseIntHashNode<Byml::Hash64, false>(offset, *num_entries);
    case NodeType::OrderedHash32:
      return ParseIntHashNode<Byml::OrderedHash32, true>(offset, *num_entries);
    case NodeType::OrderedHash64:
      return ParseIntHashNode<Byml::OrderedHash64, true>(offset, *num_entries);
    case NodeType::Array:
      return ParseArrayNode(offset, *num_entries);
    case NodeType::MonoTypedArray:
      return ParseMonoTypedArrayNode(offset, *num_entries);
    case NodeType::Hash:
      return ParseHashNode<false>(offset, *num_entries);
    case NodeType::OrderedHash:
      return ParseHashNode<true>(offset, *num_entries);
    default:
      throw InvalidDataError("Invalid container node: must be an array or a hash");
    }
  }

  Byml ParseRootNode(u32 offset) {
    const auto type = m_reader.Read<NodeType>(offset);
    if (!type)
      throw InvalidDataError("Invalid root node offset");

    if (IsContainerType(*type))
      return ParseContainerNode(offset);
    else
      return ParseValueNode(offset + sizeof(u32), *type);
  }

  util::BinaryReader m_reader;
  StringTableParser m_hash_key_table;
  StringTableParser m_string_table;
  u32 m_root_node_offset;
  std::vector<u32> m_container_path;
  size_t m_remaining_nodes;
};

template <typename Value, typename T>
std::vector<Value> SortMapKeys(const T& map) {
  std::vector<Value> keys;
  keys.reserve(map.size());
  for (const auto& [key, value] : map)
    keys.emplace_back(key);
  std::sort(keys.begin(), keys.end());
  return keys;
}

struct WriteContext {
  WriteContext(const Byml& root, util::Endianness endianness) : writer{endianness} {
    size_t num_non_inline_nodes = 0;
    const auto traverse = [&](auto self, const Byml& data) -> void {
      const Byml::Type type = data.GetType();
      if (IsNonInlineType(type))
        ++num_non_inline_nodes;
      switch (type) {
      case Byml::Type::String:
        string_table.Add(data.GetString());
        break;
      case Byml::Type::Array:
        for (const auto& value : data.GetArray())
          self(self, value);
        break;
      case Byml::Type::AlignedBinary:
        if (data.GetAlignedBinary().align == 0)
          throw InvalidDataError("Aligned binary with alignment of zero");
        break;
      case Byml::Type::MonoTypedArray: {
        const auto& array = data.GetMonoTypedArray();
        for (const auto& value : array.elements) {
          if (value.GetType() != array.type)
            throw TypeError("MonoTypedArray has non-matching element type");
          self(self, value);
        }
        break;
      }
      case Byml::Type::Hash:
        for (const auto& [key, value] : data.GetHash()) {
          hash_key_table.Add(key);
          self(self, value);
        }
        break;
      case Byml::Type::OrderedHash:
        for (const auto& [key, value] : data.GetOrderedHash()) {
          hash_key_table.Add(key);
          self(self, value);
        }
        break;
      case Byml::Type::Hash32:
        for (const auto& [key, value] : data.GetHash32())
          self(self, value);
        break;
      case Byml::Type::Hash64:
        for (const auto& [key, value] : data.GetHash64())
          self(self, value);
        break;
      case Byml::Type::OrderedHash32:
        for (const auto& [key, value] : data.GetOrderedHash32())
          self(self, value);
        break;
      case Byml::Type::OrderedHash64:
        for (const auto& [key, value] : data.GetOrderedHash64())
          self(self, value);
        break;
      default:
        break;
      }
    };
    traverse(traverse, root);
    non_inline_node_data.reserve(num_non_inline_nodes);
    hash_key_table.Build();
    string_table.Build();
  }

  void WriteValueNode(const Byml& data) {
    switch (data.GetType()) {
    case Byml::Type::Null:
      return writer.Write<u32>(0);
    case Byml::Type::String:
      return writer.Write<u32>(string_table.GetIndex(data.GetString()));
    case Byml::Type::Binary:
      writer.Write(static_cast<u32>(data.GetBinary().size()));
      writer.WriteBytes(data.GetBinary());
      return;
    case Byml::Type::AlignedBinary:
      writer.Seek(GetAlignedBinaryNodeOffset(data.GetAlignedBinary()));
      writer.Write(static_cast<u32>(data.GetAlignedBinary().data.size()));
      writer.Write(data.GetAlignedBinary().align);
      writer.WriteBytes(data.GetAlignedBinary().data);
      return;
    case Byml::Type::Bool:
      return writer.Write<u32>(data.GetBool());
    case Byml::Type::Int:
      return writer.Write(data.GetInt());
    case Byml::Type::Float:
      return writer.Write(data.GetFloat());
    case Byml::Type::UInt:
      return writer.Write(data.GetUInt());
    case Byml::Type::Int64:
      return writer.Write(data.GetInt64());
    case Byml::Type::UInt64:
      return writer.Write(data.GetUInt64());
    case Byml::Type::Double:
      return writer.Write(data.GetDouble());
    default:
      throw std::logic_error("Unexpected value node type");
    }
  }

  struct NonInlineNode {
    size_t offset_in_container;
    const Byml* data;
  };

  void WriteIndices(std::span<const u32> indices) {
    const size_t index_size = indices.size() < 0x100   ? sizeof(u8) :
                              indices.size() < 0x10000 ? sizeof(u16) :
                                                         sizeof(u32);
    for (const auto i : indices) {
      switch (index_size) {
      case sizeof(u8):
        writer.Write(static_cast<u8>(i));
        break;
      case sizeof(u16):
        writer.Write(static_cast<u16>(i));
        break;
      case sizeof(u32):
        writer.Write(static_cast<u32>(i));
        break;
      }
    }
  }

  void WriteContainerNode(const Byml& data) {
    std::vector<NonInlineNode> non_inline_nodes;

    const auto write_container_item = [&](const Byml& item) {
      if (IsNonInlineType(item.GetType())) {
        non_inline_nodes.push_back({writer.Tell(), &item});
        writer.Write<u32>(0);
      } else {
        WriteValueNode(item);
      }
    };

    const auto write_hash_container_node = [&]<NodeType Type>(const auto& hash) {
      writer.Write(Type);
      writer.WriteU24(hash.size());
      if constexpr (IsOrderedContainerType(Type)) {
        std::vector<u32> sorted(hash.size());
        std::iota(sorted.begin(), sorted.end(), 0);
        std::stable_sort(sorted.begin(), sorted.end(), [&](u32 lhs, u32 rhs) {
          return hash.values_container()[lhs].first < hash.values_container()[rhs].first;
        });
        std::vector<u32> indices(hash.size());
        for (const auto [index, i] : util::Enumerate(sorted)) {
          const auto& [key, value] = hash.values_container()[i];
          writer.Write(key);
          write_container_item(value);
          indices[i] = index;
        }
        for (const auto i : sorted) {
          const auto& [_, value] = hash.values_container()[i];
          writer.Write(GetNodeType(value.GetType()));
        }
        writer.AlignUp(4);
        WriteIndices(indices);
      } else {
        for (const auto& [key, value] : hash) {
          writer.Write(key);
          write_container_item(value);
        }
        for (const auto& [key, value] : hash) {
          writer.Write(GetNodeType(value.GetType()));
        }
      }
      writer.AlignUp(4);
    };

    switch (data.GetType()) {
    case Byml::Type::Array: {
      const auto& array = data.GetArray();
      writer.Write(NodeType::Array);
      writer.WriteU24(array.size());
      for (const auto& item : array)
        writer.Write(GetNodeType(item.GetType()));
      writer.AlignUp(4);
      for (const auto& item : array)
        write_container_item(item);
      break;
    }
    case Byml::Type::MonoTypedArray: {
      const auto& array = data.GetMonoTypedArray();
      writer.Write(NodeType::MonoTypedArray);
      writer.WriteU24(array.elements.size());
      writer.Write(GetNodeType(array.type));
      writer.AlignUp(4);
      for (const auto& item : array.elements)
        write_container_item(item);
      break;
    }
    case Byml::Type::Hash: {
      const auto& hash = data.GetHash();
      writer.Write(NodeType::Hash);
      writer.WriteU24(hash.size());
      for (const auto& [key, value] : hash) {
        const auto type = GetNodeType(value.GetType());
        writer.WriteU24(hash_key_table.GetIndex(key));
        writer.Write(type);
        write_container_item(value);
      }
      break;
    }
    case Byml::Type::OrderedHash: {
      const auto& hash = data.GetOrderedHash();
      writer.Write(NodeType::OrderedHash);
      writer.WriteU24(hash.size());
      std::vector<u32> sorted(hash.size());
      std::iota(sorted.begin(), sorted.end(), 0);
      std::stable_sort(sorted.begin(), sorted.end(), [&](u32 lhs, u32 rhs) {
        return hash.values_container()[lhs].first < hash.values_container()[rhs].first;
      });
      std::vector<u32> indices(hash.size());
      for (const auto [index, i] : util::Enumerate(sorted)) {
        const auto& [key, value] = hash.values_container()[i];
        const auto type = GetNodeType(value.GetType());
        writer.WriteU24(hash_key_table.GetIndex(key));
        writer.Write(type);
        write_container_item(value);
        indices[i] = index;
      }
      WriteIndices(indices);
      writer.AlignUp(4);
      break;
    }
    case Byml::Type::Hash32:
      write_hash_container_node.template operator()<NodeType::Hash32>(data.GetHash32());
      break;
    case Byml::Type::Hash64:
      write_hash_container_node.template operator()<NodeType::Hash64>(data.GetHash64());
      break;
    case Byml::Type::OrderedHash32:
      write_hash_container_node.template operator()<NodeType::OrderedHash32>(
          data.GetOrderedHash32());
      break;
    case Byml::Type::OrderedHash64:
      write_hash_container_node.template operator()<NodeType::OrderedHash64>(
          data.GetOrderedHash64());
      break;
    default:
      throw std::invalid_argument("Invalid container node type");
    }

    for (const NonInlineNode& node : non_inline_nodes) {
      const auto it = non_inline_node_data.find(*node.data);
      if (it != non_inline_node_data.end()) {
        // This node has already been written. Reuse its data.
        writer.RunAt(node.offset_in_container, [&](size_t) { writer.Write<u32>(it->second); });
      } else {
        const auto type = node.data->GetType();
        if (IsContainerType(type)) {
          // Unsure if necessary but a lot of other tools will break from
          // unaligned reads so compatiblity I guess
          writer.AlignUp(4);
        }
        const size_t offset = type != Byml::Type::AlignedBinary ?
                                  writer.Tell() :
                                  GetAlignedBinaryNodeOffset(node.data->GetAlignedBinary());
        writer.RunAt(node.offset_in_container, [&](size_t) { writer.Write<u32>(offset); });
        non_inline_node_data.emplace(*node.data, offset);
        if (IsContainerType(type))
          WriteContainerNode(*node.data);
        else
          WriteValueNode(*node.data);
      }
    }
  }

  /// The data follows an 8-byte header (u32 size and u32 alignment) that must itself be
  /// 4-byte aligned, so the data offset has to be a multiple of both 4 and the alignment.
  size_t GetAlignedBinaryNodeOffset(const Byml::AlignedBinary& binary) const {
    return util::AlignUp(writer.Tell() + 8, std::lcm(size_t(binary.align), size_t(4))) - 8;
  }

  void WriteRootNode(const Byml& data) {
    if (IsContainerType(data.GetType())) {
      WriteContainerNode(data);
    } else {
      const auto type = data.GetType();
      writer.Write(GetNodeType(type));
      writer.AlignUp(4);

      if (IsNonInlineType(type)) {
        const size_t offset = writer.Tell();
        writer.Write<u32>(0);

        if (type == Byml::Type::AlignedBinary) {
          const size_t value_offset = GetAlignedBinaryNodeOffset(data.GetAlignedBinary());
          writer.RunAt(offset, [&](size_t) { writer.Write<u32>(value_offset); });
        } else {
          if (IsLongType(type))
            writer.AlignUp(8);
          else
            writer.AlignUp(4);
          writer.WriteCurrentOffsetAt<u32>(offset);
        }
      }
      WriteValueNode(data);
    }
  }

  struct StringTable {
    explicit operator bool() const { return !sorted_strings.empty(); }
    size_t Size() const { return sorted_strings.size(); }
    void Add(std::string_view string) { map.emplace(string, 0); }
    u32 GetIndex(std::string_view string) const { return map.at(string); }

    /// Build the sorted vector of strings and sets indices in the map.
    void Build() {
      sorted_strings = SortMapKeys<std::string_view>(map);
      for (const auto& [i, key] : util::Enumerate(sorted_strings))
        map[key] = i;
    }

    // We use a hash map here to get fast insertions and fast lookups in hot paths,
    // and because we only need a sorted list of strings for two operations.
    absl::flat_hash_map<std::string_view, u32> map;
    std::vector<std::string_view> sorted_strings;
  };

  void WriteStringTable(const StringTable& table) {
    const size_t base = writer.Tell();
    writer.Write(NodeType::StringTable);
    writer.WriteU24(table.Size());

    // String offsets.
    const size_t offset_table_offset = writer.Tell();
    writer.Seek(writer.Tell() + sizeof(u32) * (table.Size() + 1));

    for (const auto& [i, string] : util::Enumerate(table.sorted_strings)) {
      writer.WriteCurrentOffsetAt<u32>(offset_table_offset + sizeof(u32) * i, base);
      writer.WriteCStr(string);
    }

    writer.WriteCurrentOffsetAt<u32>(offset_table_offset + sizeof(u32) * table.Size(), base);
    writer.AlignUp(4);
  }

  util::BinaryWriter writer;
  StringTable hash_key_table;
  StringTable string_table;
  absl::flat_hash_map<std::reference_wrapper<const Byml>, u32> non_inline_node_data;
};

}  // namespace byml

Byml Byml::FromBinary(std::span<const u8> data) {
  byml::Parser parser{data};
  return parser.Parse();
}

std::vector<u8> Byml::ToBinary(bool big_endian, int version) const {
  if (!byml::IsValidVersion(version))
    throw std::invalid_argument("Invalid version");

  byml::WriteContext ctx{*this, big_endian ? util::Endianness::Big : util::Endianness::Little};

  // Header
  ctx.writer.Write(ctx.writer.Endian() == util::Endianness::Big ? "BY" : "YB");
  ctx.writer.Write<u16>(version);
  ctx.writer.Write<u32>(0);  // Hash key table offset.
  ctx.writer.Write<u32>(0);  // String table offset.
  ctx.writer.Write<u32>(0);  // Root node offset.

  if (GetType() == Byml::Type::Null)
    return ctx.writer.Finalize();

  if (ctx.hash_key_table) {
    ctx.writer.WriteCurrentOffsetAt<u32>(offsetof(byml::ResHeader, key_table_offset));
    ctx.WriteStringTable(ctx.hash_key_table);
  }

  if (ctx.string_table) {
    ctx.writer.WriteCurrentOffsetAt<u32>(offsetof(byml::ResHeader, string_table_offset));
    ctx.WriteStringTable(ctx.string_table);
  }

  ctx.writer.WriteCurrentOffsetAt<u32>(offsetof(byml::ResHeader, root_node_offset));
  ctx.writer.AlignUp(4);
  ctx.WriteRootNode(*this);
  ctx.writer.AlignUp(4);
  return ctx.writer.Finalize();
}

Byml::Hash& Byml::GetHash() {
  return Get<Type::Hash>();
}

Byml::OrderedHash& Byml::GetOrderedHash() {
  return Get<Type::OrderedHash>();
}

Byml::Hash32& Byml::GetHash32() {
  return Get<Type::Hash32>();
}

Byml::Hash64& Byml::GetHash64() {
  return Get<Type::Hash64>();
}

Byml::OrderedHash32& Byml::GetOrderedHash32() {
  return Get<Type::OrderedHash32>();
}

Byml::OrderedHash64& Byml::GetOrderedHash64() {
  return Get<Type::OrderedHash64>();
}

Byml::Array& Byml::GetArray() {
  return Get<Type::Array>();
}

Byml::MonoTypedArray& Byml::GetMonoTypedArray() {
  return Get<Type::MonoTypedArray>();
}

Byml::String& Byml::GetString() {
  return Get<Type::String>();
}

std::vector<u8>& Byml::GetBinary() {
  return Get<Type::Binary>();
}

Byml::AlignedBinary& Byml::GetAlignedBinary() {
  return Get<Type::AlignedBinary>();
}

const Byml::Hash& Byml::GetHash() const {
  return Get<Type::Hash>();
}

const Byml::OrderedHash& Byml::GetOrderedHash() const {
  return Get<Type::OrderedHash>();
}

const Byml::Hash32& Byml::GetHash32() const {
  return Get<Type::Hash32>();
}

const Byml::Hash64& Byml::GetHash64() const {
  return Get<Type::Hash64>();
}

const Byml::OrderedHash32& Byml::GetOrderedHash32() const {
  return Get<Type::OrderedHash32>();
}

const Byml::OrderedHash64& Byml::GetOrderedHash64() const {
  return Get<Type::OrderedHash64>();
}

const Byml::Array& Byml::GetArray() const {
  return Get<Type::Array>();
}

const Byml::MonoTypedArray& Byml::GetMonoTypedArray() const {
  return Get<Type::MonoTypedArray>();
}

const Byml::String& Byml::GetString() const {
  return Get<Type::String>();
}

const std::vector<u8>& Byml::GetBinary() const {
  return Get<Type::Binary>();
}

const Byml::AlignedBinary& Byml::GetAlignedBinary() const {
  return Get<Type::AlignedBinary>();
}

bool Byml::GetBool() const {
  return Get<Type::Bool>();
}

s32 Byml::GetInt() const {
  switch (GetType()) {
  case Type::Int:
    return Get<Type::Int>();
  case Type::UInt:
    return s32(Get<Type::UInt>());
  default:
    throw TypeError("GetInt: expected Int or UInt");
  }
}

template <typename T>
static inline T CheckPositiveAndReturn(T value) {
  if (value >= 0)
    return value;
  throw TypeError("expected positive integer value");
}

u32 Byml::GetUInt() const {
  switch (GetType()) {
  case Type::UInt:
    return Get<Type::UInt>();
  case Type::Int:
    return CheckPositiveAndReturn(Get<Type::Int>());
  default:
    throw TypeError("GetUInt: expected Int or UInt value");
  }
}

f32 Byml::GetFloat() const {
  return Get<Type::Float>();
}

s64 Byml::GetInt64() const {
  switch (GetType()) {
  case Type::Int:
    return Get<Type::Int>();
  case Type::UInt:
    return s64(Get<Type::UInt>());
  case Type::Int64:
    return Get<Type::Int64>();
  default:
    throw TypeError("GetInt64: expected Int, UInt or Int64");
  }
}

u64 Byml::GetUInt64() const {
  switch (GetType()) {
  case Type::Int:
    return CheckPositiveAndReturn(Get<Type::Int>());
  case Type::UInt:
    return Get<Type::UInt>();
  case Type::UInt64:
    return Get<Type::UInt64>();
  case Type::Int64:
    return CheckPositiveAndReturn(Get<Type::Int64>());
  default:
    throw TypeError("GetUInt64: expected UInt or UInt64");
  }
}

f64 Byml::GetDouble() const {
  return Get<Type::Double>();
}

Byml::MonoTypedArray::MonoTypedArray(Array&& elements_, Type type_)
    : elements(std::move(elements_)), type(type_) {
  for (const auto& item : elements)
    if (item.GetType() != type)
      throw TypeError("MonoTypedArray has non-matching element type");
}

Byml::MonoTypedArray::MonoTypedArray(const Array& elements_, Type type_)
    : elements(elements_), type(type_) {
  for (const auto& item : elements)
    if (item.GetType() != type)
      throw TypeError("MonoTypedArray has non-matching element type");
}

}  // namespace oead
