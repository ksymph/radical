// Sprite -> external SpriteAtlas -> local and external textures, with overlapping path IDs.
#include "assets/assets.h"
#include "render/sprite.h"
#include "serialize/asset_db.h"
#include "serialized_fixture.h"
#include "test_assert.h"

using namespace radical;
using namespace radical::test::serialized;
using radical::test::expect;

namespace {
using Bytes = std::vector<uint8_t>;
constexpr int32_t atlas_id = 687078895;
constexpr int64_t local_id = -0x1234567800000042LL;

Bytes schema() {
    std::vector<NodeSpec> sprite = {{0, "Sprite", "Base", -1, 0}};
    std::vector<NodeSpec> atlas = {
        {0, "SpriteAtlas", "Base", -1, 0}, {1, "map", "m_RenderDataMap", -1, 0},
        {2, "Array", "Array", -1, 0}, {3, "int", "size", 4, 0}, {3, "pair", "data", -1, 0},
    };
    const std::vector<NodeSpec> tex = {
        {0, "Texture2D", "Base", -1, 0}, {1, "int", "m_Width", 4, 0}, {1, "int", "m_Height", 4, 0},
    };
    for (bool packed : {false, true}) {
        auto& nodes = packed ? atlas : sprite;
        const int depth = packed ? 4 : 1;
        auto node = [&](int level, const char* type, const char* name, int size = -1, uint32_t flags = 0) {
            nodes.push_back({uint8_t(depth + level), type, name, size, flags});
        };
        auto pptr = [&](int level, const char* name) {
            node(level, "PPtr", name, 12);
            node(level + 1, "int", "m_FileID", 4);
            node(level + 1, "SInt64", "m_PathID", 8);
        };
        node(0, "pair", packed ? "first" : "m_RenderDataKey");
        node(1, "GUID", "first", 16);
        for (auto name : {"data[0]", "data[1]", "data[2]", "data[3]"}) node(2, "unsigned int", name, 4);
        node(1, "SInt64", "second", 8);
        if (!packed) pptr(0, "m_SpriteAtlas");
        node(0, packed ? "SpriteAtlasData" : "SpriteRenderData", packed ? "second" : "m_RD");
        pptr(1, "texture");
        pptr(1, "alphaTexture");
        node(1, "unsigned int", "settingsRaw", 4);
        node(1, "vector", "secondaryTextures");
        node(2, "Array", "Array");
        node(3, "int", "size", 4);
        node(3, "SecondarySpriteTexture", "data");
        pptr(4, "texture");
        node(4, "string", "name");
        node(5, "Array", "Array", -1, 0x4000);
        node(6, "int", "size", 4);
        node(6, "char", "data", 1);
    }
    return build_schema({{28, "Texture2D", &tex}, {213, "Sprite", &sprite}, {atlas_id, "SpriteAtlas", &atlas}});
}

void key(Bytes& out, uint32_t last, int64_t id) {
    for (uint32_t v : {1u, 2u, 3u, last}) push_le32(out, v);
    push_le64(out, uint64_t(id));
}

void ref(Bytes& out, int file, int path) {
    push_le32(out, file);
    push_le64(out, path);
}

Bytes sprite(int texture, int64_t id = local_id, int atlas = 10) {
    Bytes out;
    key(out, 4, id);
    ref(out, 1, atlas);
    ref(out, 0, texture);
    ref(out, 0, 2);
    push_le32(out, 0);
    push_le32(out, 0);
    return out;
}

Bytes atlas() {
    Bytes out;
    push_le32(out, 3);
    auto entry = [&](uint32_t last, int64_t id, int texture) {
        key(out, last, id);
        ref(out, 0, texture);
        ref(out, 0, 2);
        push_le32(out, 3 | (4 << 2));  // packed, rectangle, Rotate90
        push_le32(out, 1);
        ref(out, 1, 1);
        push_unity_str(out, "_Normal");
    };
    entry(5, local_id, 2);                 // same ID, different GUID
    entry(4, local_id + (1LL << 32), 2);  // same GUID and low ID bits
    entry(4, local_id, 1);
    return out;
}
}  // namespace

int main() {
    test::TempDir tmp("radical_sprite_atlas_");
    auto root = tmp.path();
    Bytes tex;
    push_le32(tex, 64);
    push_le32(tex, 32);
    write_file(root / "6000.3.23f1.bin", schema());
    write_file(root / "globalgamemanagers", build_serialized_file({}));
    write_file(root / "sprites.assets", build_serialized_file({
        {1, 28, tex}, {2, 28, tex}, {11, 213, sprite(1)}, {12, 213, sprite(0)},
        {13, 213, sprite(0, local_id + 1)}, {14, 213, sprite(0, local_id, 1)}, {15, 213, sprite(0)},
    }, {"atlas.assets"}));
    write_file(root / "atlas.assets", build_serialized_file({
        {1, 28, tex}, {2, 28, tex}, {10, atlas_id, atlas()},
    }, {"secondary.assets"}));
    write_file(root / "secondary.assets", build_serialized_file({{1, 28, tex}}));
    expect(assets::open(root.string(), root.string()), "open synthetic data");
    auto& db = assets::db();
    auto* file = db.file("sprites.assets");
    auto load = [&](int path) { return fast_object_cast<render::Sprite>(assets::load(db.find(file, path))); };
    auto* direct = load(11);
    expect(direct && direct->texture && direct->texture->source.file == file && !direct->is_packed() &&
               !db.external_if_open(file, 1), "direct texture takes precedence without opening the atlas");
    auto* packed = load(12);
    auto* page = db.file("atlas.assets");
    expect(packed && packed->texture && packed->texture->source.file == page && packed->texture->source.path_id == 1 &&
               packed->is_packed() && packed->packing_rotation() == 4, "exact GUID and signed 64-bit ID select page");
    expect(packed && packed->alpha_texture && packed->alpha_texture->source.file == page &&
               packed->alpha_texture->source.path_id == 2, "split alpha uses atlas file");
    expect(packed && packed->secondary_textures.size() == 1 && packed->secondary_textures[0].name == "_Normal" &&
               packed->secondary_textures[0].texture->source.file == db.file("secondary.assets"),
           "secondary texture follows the atlas external table");
    for (int path : {13, 14}) {
        auto* missing = load(path);
        expect(missing && !missing->texture && !missing->is_packed() && missing->alpha_texture &&
                   missing->alpha_texture->source.file == file, "missing key or wrong atlas class retains sprite data");
    }
    const size_t cached = db.memory_stats().cached_objects;
    db.release_object_table(page);
    expect(db.memory_stats().cached_objects + 1 == cached, "file table release evicts the decoded atlas");
    expect(page && page->ensure_object_table(), "reload atlas object table");
    auto* again = load(15);
    expect(again && packed && again->texture == packed->texture && db.memory_stats().cached_objects == cached,
           "another sprite reloads atlas data after eviction");
    return test::summary("sprite_atlas");
}
