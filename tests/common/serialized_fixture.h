// Minimal synthetic RTTS and format-17 serialized files for asset loader tests.
#pragma once

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace radical::test::serialized {

inline void push_be32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(uint8_t(x >> 24));
    v.push_back(uint8_t(x >> 16));
    v.push_back(uint8_t(x >> 8));
    v.push_back(uint8_t(x));
}

inline void push_le16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(uint8_t(x));
    v.push_back(uint8_t(x >> 8));
}

inline void push_le32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(uint8_t(x));
    v.push_back(uint8_t(x >> 8));
    v.push_back(uint8_t(x >> 16));
    v.push_back(uint8_t(x >> 24));
}

inline void push_le64(std::vector<uint8_t>& v, uint64_t x) {
    push_le32(v, uint32_t(x));
    push_le32(v, uint32_t(x >> 32));
}

inline void push_rtts_str(std::vector<uint8_t>& v, const std::string& s) {
    push_le32(v, uint32_t(s.size()));
    v.insert(v.end(), s.begin(), s.end());
}

inline void push_unity_str(std::vector<uint8_t>& v, const std::string& s) {
    push_le32(v, uint32_t(s.size()));
    v.insert(v.end(), s.begin(), s.end());
    while (v.size() % 4) v.push_back(0);
}

struct NodeSpec {
    uint8_t level;
    const char* type;
    const char* name;
    int32_t byte_size;
    uint32_t meta_flag;
};

struct ClassDef {
    int32_t id;
    const char* name;
    const std::vector<NodeSpec>* nodes;
};

inline std::vector<uint8_t> build_schema(const std::vector<ClassDef>& classes) {
    std::vector<std::string> strings;
    std::unordered_map<std::string, uint32_t> str_idx;
    auto sid = [&](const std::string& s) -> uint32_t {
        auto it = str_idx.find(s);
        if (it != str_idx.end()) return it->second;
        uint32_t id = uint32_t(strings.size());
        strings.push_back(s);
        str_idx[s] = id;
        return id;
    };
    sid("");

    for (const auto& c : classes) {
        sid(c.name);
        for (const auto& n : *c.nodes) {
            sid(n.type);
            sid(n.name);
        }
    }

    std::vector<uint8_t> out;
    out.insert(out.end(), {'R', 'T', 'T', 'S'});
    push_le32(out, 1);
    push_rtts_str(out, "6000.3.23f1");
    push_rtts_str(out, "synthetic test schema");
    push_le32(out, uint32_t(strings.size()));
    for (const std::string& s : strings) push_rtts_str(out, s);
    push_le32(out, 0);
    push_le32(out, uint32_t(classes.size()));
    for (const auto& c : classes) {
        push_le32(out, uint32_t(c.id));
        push_le32(out, sid(c.name));
        push_le32(out, sid(""));
        push_le32(out, 0);
        push_le64(out, 0);
        push_le32(out, uint32_t(c.nodes->size()));
        for (const auto& n : *c.nodes) {
            out.push_back(n.level);
            out.push_back(0);
            push_le16(out, 1);
            push_le32(out, sid(n.type));
            push_le32(out, sid(n.name));
            push_le32(out, uint32_t(n.byte_size));
            push_le32(out, n.meta_flag);
        }
    }
    return out;
}

struct ObjSpec {
    int64_t path_id;
    int32_t class_id;
    std::vector<uint8_t> payload;
};

inline std::vector<uint8_t> build_serialized_file(const std::vector<ObjSpec>& objs,
                                                   const std::vector<std::string>& externals = {}) {
    std::vector<uint8_t> meta;
    const char* ver = "6000.3.23f1";
    meta.insert(meta.end(), ver, ver + std::strlen(ver) + 1);
    push_le32(meta, 5);
    meta.push_back(0);  // enable_type_tree = false (uses schema)
    push_le32(meta, uint32_t(objs.size()));
    for (const auto& o : objs) {
        push_le32(meta, uint32_t(o.class_id));
        meta.push_back(0);
        meta.push_back(0xFF);
        meta.push_back(0xFF);
        for (int i = 0; i < 16; i++) meta.push_back(0);
    }
    push_le32(meta, uint32_t(objs.size()));
    while (meta.size() % 4) meta.push_back(0);

    uint32_t rel_off = 0;
    std::vector<uint8_t> payload_blob;
    for (size_t i = 0; i < objs.size(); i++) {
        push_le64(meta, uint64_t(objs[i].path_id));
        push_le32(meta, rel_off);
        push_le32(meta, uint32_t(objs[i].payload.size()));
        push_le32(meta, uint32_t(i));
        payload_blob.insert(payload_blob.end(), objs[i].payload.begin(), objs[i].payload.end());
        rel_off += uint32_t(objs[i].payload.size());
    }
    push_le32(meta, 0);  // scripts
    push_le32(meta, uint32_t(externals.size()));
    for (const auto& path : externals) {
        meta.insert(meta.end(), 21, 0);  // empty name, GUID, type
        meta.insert(meta.end(), path.begin(), path.end());
        meta.push_back(0);
    }
    meta.push_back(0);   // user_info

    const uint32_t header_size = 20;
    const uint32_t data_offset = (header_size + uint32_t(meta.size()) + 15u) & ~15u;
    const uint32_t file_size = data_offset + uint32_t(payload_blob.size());

    std::vector<uint8_t> file;
    push_be32(file, uint32_t(meta.size()));
    push_be32(file, file_size);
    push_be32(file, 17);
    push_be32(file, data_offset);
    file.push_back(0);
    file.push_back(0);
    file.push_back(0);
    file.push_back(0);
    file.insert(file.end(), meta.begin(), meta.end());
    file.resize(data_offset, 0);
    file.insert(file.end(), payload_blob.begin(), payload_blob.end());
    return file;
}

inline void write_file(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

}  // namespace radical::test::serialized
