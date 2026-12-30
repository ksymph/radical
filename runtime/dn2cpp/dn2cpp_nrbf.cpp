// Clean-room MS-NRBF BinaryFormatter runtime for Radical's dn2cpp AOT backend (MIT License).
// Implements the standard .NET Remoting Binary Format (MS-NRBF) wire protocol generically
// over RadicalBackend metadata tables and dn2cpp's object/array/GC runtime.
// Portable C++17: compiles cleanly on both Windows PC (MinGW GCC) and PS Vita (vitasdk ARMv7).
#include "dn2cpp_radical.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "../core/mutex.h"  // the bridge builds with runtime/dn2cpp on the include path only

namespace {

// ---------------------------------------------------------------------------
// MS-NRBF Wire Constants & Safety Limits
// ---------------------------------------------------------------------------

enum NrbfRecordType : uint8_t {
    kRecSerializedStreamHeader = 0,
    kRecClassWithId = 1,
    kRecSystemClassWithMembers = 2,
    kRecClassWithMembers = 3,
    kRecSystemClassWithMembersAndTypes = 4,
    kRecClassWithMembersAndTypes = 5,
    kRecBinaryObjectString = 6,
    kRecBinaryArray = 7,
    kRecMemberPrimitiveTyped = 8,
    kRecMemberReference = 9,
    kRecObjectNull = 10,
    kRecMessageEnd = 11,
    kRecBinaryLibrary = 12,
    kRecObjectNullMultiple256 = 13,
    kRecObjectNullMultiple = 14,
    kRecArraySinglePrimitive = 15,
    kRecArraySingleObject = 16,
    kRecArraySingleString = 17,
};

enum NrbfBinaryType : uint8_t {
    kBinPrimitive = 0,
    kBinString = 1,
    kBinObject = 2,
    kBinSystemClass = 3,
    kBinClass = 4,
    kBinObjectArray = 5,
    kBinStringArray = 6,
    kBinPrimitiveArray = 7,
};

enum NrbfPrimitiveType : uint8_t {
    kPrimNone = 0,
    kPrimBoolean = 1,
    kPrimByte = 2,
    kPrimChar = 3,
    kPrimDecimal = 5,
    kPrimDouble = 6,
    kPrimInt16 = 7,
    kPrimInt32 = 8,
    kPrimInt64 = 9,
    kPrimSByte = 10,
    kPrimSingle = 11,
    kPrimTimeSpan = 12,
    kPrimDateTime = 13,
    kPrimUInt16 = 14,
    kPrimUInt32 = 15,
    kPrimUInt64 = 16,
    kPrimNull = 17,
    kPrimString = 18,
};

enum NrbfBinaryArrayType : uint8_t {
    kArrSingle = 0,
    kArrJagged = 1,
    kArrRectangular = 2,
    kArrSingleOffset = 3,
    kArrJaggedOffset = 4,
    kArrRectangularOffset = 5,
};

constexpr int32_t kMaxObjectCount = 2 * 1024 * 1024;
constexpr int32_t kMaxArrayElements = 64 * 1024 * 1024;
constexpr uint32_t kMaxStringBytes = 64u * 1024u * 1024u;
constexpr int32_t kMaxArrayRank = 32;
constexpr int32_t kMaxMemberCount = 65536;
constexpr int32_t kMaxRecursionDepth = 256;
constexpr size_t kMaxStreamReadBytes = 256u * 1024u * 1024u;
constexpr int32_t kStreamChunkBytes = 16384;

constexpr int32_t kFieldAttrAccessMask = 0x0007;
constexpr int32_t kFieldAttrPrivate = 0x0001;
constexpr int32_t kFieldAttrPublic = 0x0006;
constexpr int32_t kFieldAttrStatic = 0x0010;
constexpr int32_t kFieldAttrLiteral = 0x0040;
constexpr int32_t kFieldAttrNotSerialized = 0x0080;
constexpr uint32_t kTypeAttrSerializable = 0x2000u;

[[noreturn]] void throw_serialization_error(const char* msg) {
    const RadicalModuleRegistration* reg = dn2cpp_radical_get_module_reg();
    const Dn2CppTypeInfo* ti = (reg && reg->serialization_exception_ti)
        ? reg->serialization_exception_ti
        : &dn2cpp_invalid_operation_exception_type;
    const char* text = msg ? msg : "BinaryFormatter serialization error.";
    Dn2CppString* s = dn2cpp_string_from_utf8(text, static_cast<int32_t>(std::strlen(text)));
    dn2cpp_throw(dn2cpp_exception_new(ti, s, nullptr));
}

[[noreturn]] void throw_serialization_error_str(const std::string& msg) {
    throw_serialization_error(msg.c_str());
}

// ---------------------------------------------------------------------------
// GC-Safe Root Pool
// Keeps all live managed objects reachable from a stack-anchored object[]
// so Boehm GC never collects objects held only in C++ std::vector / maps.
// ---------------------------------------------------------------------------

struct GcRootPool {
    Dn2CppArrayRef* arr = nullptr;
    int32_t count = 0;

    int32_t add(Dn2CppObject* obj) {
        if (!arr || count >= arr->length) {
            int32_t new_cap = (!arr || arr->length == 0) ? 64 : (arr->length * 2);
            if (new_cap <= count) new_cap = count + 64;
            Dn2CppType* obj_ty = dn2cpp_get_type_from_handle(&dn2cpp_object_type);
            auto* next = reinterpret_cast<Dn2CppArrayRef*>(dn2cpp_array_create_instance(obj_ty, &new_cap, 1));
            if (arr && count > 0) {
                dn2cpp_gc_write_barrier(next);  // before the stores (dn2cpp_gc_write_barrier)
                for (int32_t i = 0; i < count; ++i) {
                    next->data[i] = arr->data[i];
                }
            }
            arr = next;
        }
        int32_t idx = count++;
        dn2cpp_gc_write_barrier(&arr->data[idx]);
        arr->data[idx] = obj;
        return idx;
    }

    Dn2CppObject* get(int32_t idx) const {
        if (!arr || idx < 0 || idx >= count) return nullptr;
        return arr->data[idx];
    }

    void keep_alive() const {
        Dn2CppArrayRef* volatile sink = arr;
        (void)sink;
    }
};

// ---------------------------------------------------------------------------
// UTF-8 / UTF-16 Helpers (preserve embedded NULs and surrogate pairs)
// ---------------------------------------------------------------------------

std::string utf16_to_utf8(const char16_t* s, int32_t len) {
    std::string out;
    if (!s || len <= 0) return out;
    out.reserve(static_cast<size_t>(len));
    for (int32_t i = 0; i < len; ++i) {
        uint32_t cp = static_cast<uint16_t>(s[i]);
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < len) {
            uint32_t lo = static_cast<uint16_t>(s[i + 1]);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                ++i;
            }
        }
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

Dn2CppString* utf8_to_dn2cpp_string(const char* utf8, size_t len) {
    if (!utf8 || len == 0) {
        return dn2cpp_string_from_chars(u"", 0);
    }
    std::vector<char16_t> out;
    out.reserve(len);
    const auto* p = reinterpret_cast<const uint8_t*>(utf8);
    size_t i = 0;
    while (i < len) {
        uint32_t cp = 0;
        uint8_t c = p[i];
        if (c < 0x80u) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < len && (p[i + 1] & 0xC0u) == 0x80u) {
            cp = ((c & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < len && (p[i + 1] & 0xC0u) == 0x80u && (p[i + 2] & 0xC0u) == 0x80u) {
            cp = ((c & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < len && (p[i + 1] & 0xC0u) == 0x80u && (p[i + 2] & 0xC0u) == 0x80u &&
                   (p[i + 3] & 0xC0u) == 0x80u) {
            cp = ((c & 0x07u) << 18) | ((p[i + 1] & 0x3Fu) << 12) | ((p[i + 2] & 0x3Fu) << 6) | (p[i + 3] & 0x3Fu);
            i += 4;
        } else {
            cp = 0xFFFDu;
            i += 1;
        }
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char16_t>(cp));
        } else if (cp <= 0x10FFFFu) {
            cp -= 0x10000u;
            out.push_back(static_cast<char16_t>(0xD800u + (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00u + (cp & 0x3FFu)));
        } else {
            out.push_back(static_cast<char16_t>(0xFFFDu));
        }
    }
    return dn2cpp_string_from_chars(out.data(), static_cast<int32_t>(out.size()));
}

// ---------------------------------------------------------------------------
// Primitive Type Mapping Helpers
// ---------------------------------------------------------------------------

NrbfPrimitiveType prim_from_ti(const Dn2CppTypeInfo* ti) {
    if (!ti) return kPrimNone;
    if (ti == &dn2cpp_bool_type) return kPrimBoolean;
    if (ti == &dn2cpp_byte_type) return kPrimByte;
    if (ti == &dn2cpp_char_type) return kPrimChar;
    if (ti == &dn2cpp_decimal_type) return kPrimDecimal;
    if (ti == &dn2cpp_double_type) return kPrimDouble;
    if (ti == &dn2cpp_int16_type) return kPrimInt16;
    if (ti == &dn2cpp_int32_type) return kPrimInt32;
    if (ti == &dn2cpp_int64_type) return kPrimInt64;
    if (ti == &dn2cpp_sbyte_type) return kPrimSByte;
    if (ti == &dn2cpp_single_type) return kPrimSingle;
    if (ti == &dn2cpp_timespan_type) return kPrimTimeSpan;
    if (ti == &dn2cpp_datetime_type) return kPrimDateTime;
    if (ti == &dn2cpp_uint16_type) return kPrimUInt16;
    if (ti == &dn2cpp_uint32_type) return kPrimUInt32;
    if (ti == &dn2cpp_uint64_type) return kPrimUInt64;
    return kPrimNone;
}

NrbfPrimitiveType prim_from_type_enum(int32_t te) {
    switch (te) {
        case 0x02: return kPrimBoolean;
        case 0x03: return kPrimChar;
        case 0x04: return kPrimSByte;
        case 0x05: return kPrimByte;
        case 0x06: return kPrimInt16;
        case 0x07: return kPrimUInt16;
        case 0x08: return kPrimInt32;
        case 0x09: return kPrimUInt32;
        case 0x0a: return kPrimInt64;
        case 0x0b: return kPrimUInt64;
        case 0x0c: return kPrimSingle;
        case 0x0d: return kPrimDouble;
        default: return kPrimNone;
    }
}

NrbfPrimitiveType prim_from_clr_name(const std::string& name) {
    if (name == "System.Boolean") return kPrimBoolean;
    if (name == "System.Byte") return kPrimByte;
    if (name == "System.Char") return kPrimChar;
    if (name == "System.Decimal") return kPrimDecimal;
    if (name == "System.Double") return kPrimDouble;
    if (name == "System.Int16") return kPrimInt16;
    if (name == "System.Int32") return kPrimInt32;
    if (name == "System.Int64") return kPrimInt64;
    if (name == "System.SByte") return kPrimSByte;
    if (name == "System.Single") return kPrimSingle;
    if (name == "System.TimeSpan") return kPrimTimeSpan;
    if (name == "System.DateTime") return kPrimDateTime;
    if (name == "System.UInt16") return kPrimUInt16;
    if (name == "System.UInt32") return kPrimUInt32;
    if (name == "System.UInt64") return kPrimUInt64;
    return kPrimNone;
}

const Dn2CppTypeInfo* ti_from_prim(NrbfPrimitiveType p) {
    switch (p) {
        case kPrimBoolean: return &dn2cpp_bool_type;
        case kPrimByte: return &dn2cpp_byte_type;
        case kPrimChar: return &dn2cpp_char_type;
        case kPrimDecimal: return &dn2cpp_decimal_type;
        case kPrimDouble: return &dn2cpp_double_type;
        case kPrimInt16: return &dn2cpp_int16_type;
        case kPrimInt32: return &dn2cpp_int32_type;
        case kPrimInt64: return &dn2cpp_int64_type;
        case kPrimSByte: return &dn2cpp_sbyte_type;
        case kPrimSingle: return &dn2cpp_single_type;
        case kPrimTimeSpan: return &dn2cpp_timespan_type;
        case kPrimDateTime: return &dn2cpp_datetime_type;
        case kPrimUInt16: return &dn2cpp_uint16_type;
        case kPrimUInt32: return &dn2cpp_uint32_type;
        case kPrimUInt64: return &dn2cpp_uint64_type;
        case kPrimString: return &dn2cpp_string_type;
        default: return nullptr;
    }
}

const char* clr_name_from_prim(NrbfPrimitiveType p) {
    switch (p) {
        case kPrimBoolean: return "System.Boolean";
        case kPrimByte: return "System.Byte";
        case kPrimChar: return "System.Char";
        case kPrimDecimal: return "System.Decimal";
        case kPrimDouble: return "System.Double";
        case kPrimInt16: return "System.Int16";
        case kPrimInt32: return "System.Int32";
        case kPrimInt64: return "System.Int64";
        case kPrimSByte: return "System.SByte";
        case kPrimSingle: return "System.Single";
        case kPrimTimeSpan: return "System.TimeSpan";
        case kPrimDateTime: return "System.DateTime";
        case kPrimUInt16: return "System.UInt16";
        case kPrimUInt32: return "System.UInt32";
        case kPrimUInt64: return "System.UInt64";
        case kPrimString: return "System.String";
        default: return "System.Object";
    }
}

int32_t prim_storage_size(NrbfPrimitiveType p) {
    switch (p) {
        case kPrimBoolean:
        case kPrimByte:
        case kPrimSByte: return 1;
        case kPrimChar:
        case kPrimInt16:
        case kPrimUInt16: return 2;
        case kPrimInt32:
        case kPrimUInt32:
        case kPrimSingle: return 4;
        case kPrimInt64:
        case kPrimUInt64:
        case kPrimDouble:
        case kPrimTimeSpan:
        case kPrimDateTime: return 8;
        case kPrimDecimal: return static_cast<int32_t>(sizeof(Dn2CppDecimal));
        default: return 0;
    }
}

// Reads a boxed primitive's payload back to its packed NRBF representation. dn2cpp widens narrow
// primitives and narrow enums to a 4-byte int32_t in boxes.
void read_boxed_primitive(const Dn2CppObject* box, NrbfPrimitiveType p, void* out_raw) {
    const void* payload = reinterpret_cast<const uint8_t*>(box) + sizeof(Dn2CppObject);
    int32_t sz = prim_storage_size(p);
    if (sz < 4) {
        int32_t widened = 0;
        std::memcpy(&widened, payload, sizeof(widened));
        if (p == kPrimBoolean) {
            uint8_t v = widened != 0 ? 1u : 0u;
            std::memcpy(out_raw, &v, 1);
        } else if (p == kPrimByte) {
            uint8_t v = static_cast<uint8_t>(widened);
            std::memcpy(out_raw, &v, 1);
        } else if (p == kPrimSByte) {
            int8_t v = static_cast<int8_t>(widened);
            std::memcpy(out_raw, &v, 1);
        } else if (p == kPrimInt16) {
            int16_t v = static_cast<int16_t>(widened);
            std::memcpy(out_raw, &v, 2);
        } else {
            uint16_t v = static_cast<uint16_t>(widened);
            std::memcpy(out_raw, &v, 2);
        }
    } else {
        std::memcpy(out_raw, payload, static_cast<size_t>(sz));
    }
}

bool is_corelib_asm_name(const char* asm_name) {
    if (!asm_name || !*asm_name) return true;
    return std::strcmp(asm_name, "System.Private.CoreLib") == 0 ||
           std::strcmp(asm_name, "mscorlib") == 0 ||
           std::strcmp(asm_name, "netstandard") == 0 ||
           std::strcmp(asm_name, "System.Runtime") == 0;
}

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string normalize_short_asm(const std::string& raw) {
    size_t comma = raw.find(',');
    std::string s = trim_copy(comma == std::string::npos ? raw : raw.substr(0, comma));
    if (s.empty() || s == "System.Private.CoreLib" || s == "netstandard" || s == "System.Runtime") {
        return "mscorlib";
    }
    return s;
}

// Normalizes a CLR / MS-NRBF type name so mscorlib / System.Private.CoreLib and version/token
// suffixes inside generic arguments match regardless of producer runtime (.NET Framework, Mono, .NET 11).
std::string normalize_nrbf_type_name(const std::string& raw) {
    std::string s = trim_copy(raw);
    for (char& ch : s) {
        if (ch == '/') ch = '+';
    }
    // Check if there is a generic arg list `[[...]]` (not an array suffix `[]` / `[,]`).
    size_t open = s.find("[[");
    if (open == std::string::npos) {
        return s;
    }
    std::string out = s.substr(0, open);
    out.push_back('[');
    size_t i = open + 1;  // points at first '[' of first arg
    bool first_arg = true;
    while (i < s.size() && s[i] == '[') {
        size_t start = i + 1;
        int depth = 1;
        size_t j = start;
        while (j < s.size() && depth > 0) {
            if (s[j] == '[') ++depth;
            else if (s[j] == ']') --depth;
            if (depth > 0) ++j;
        }
        if (depth != 0) {
            return s;  // malformed; fall back to raw
        }
        std::string inner = s.substr(start, j - start);
        // Find top-level comma separating type name from assembly qualification.
        int bdepth = 0;
        size_t comma = std::string::npos;
        for (size_t k = 0; k < inner.size(); ++k) {
            if (inner[k] == '[') ++bdepth;
            else if (inner[k] == ']') --bdepth;
            else if (inner[k] == ',' && bdepth == 0) {
                comma = k;
                break;
            }
        }
        std::string arg_type = (comma == std::string::npos) ? inner : inner.substr(0, comma);
        std::string arg_asm = (comma == std::string::npos) ? "" : inner.substr(comma + 1);
        if (!first_arg) out.push_back(',');
        first_arg = false;
        out.push_back('[');
        out += normalize_nrbf_type_name(arg_type);
        if (!arg_asm.empty()) {
            out += ", ";
            out += normalize_short_asm(arg_asm);
        }
        out.push_back(']');

        i = j + 1;  // past closing ']' of this arg
        if (i < s.size() && s[i] == ',') ++i;
    }
    if (i < s.size() && s[i] == ']') {
        out.push_back(']');
        ++i;
    }
    if (i < s.size()) {
        out += s.substr(i);  // preserve trailing array suffix e.g. "[]"
    }
    return out;
}

const Dn2CppTypeInfo* resolve_td_ti(const RadicalTypeDesc* td) {
    if (!td) return nullptr;
    if (td->ti) return td->ti;
    if ((td->type_enum == 0x1d || td->type_enum == 0x14) && td->element_type) {
        const Dn2CppTypeInfo* elem_ti = resolve_td_ti(td->element_type);
        if (!elem_ti) return nullptr;
        int32_t rank = td->array_rank > 0 ? static_cast<int32_t>(td->array_rank) : 1;
        return (td->type_enum == 0x14) ? dn2cpp_mdarr_ti(elem_ti, rank) : dn2cpp_array_ti(elem_ti, 1, false);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Metadata Index (built once lazily from RadicalModuleRegistration)
// ---------------------------------------------------------------------------

struct SerialFieldInfo {
    const RadicalFieldDesc* desc = nullptr;
    const RadicalClassDesc* owner = nullptr;
    std::string wire_name;
    const Dn2CppTypeInfo* field_ti = nullptr;
    NrbfPrimitiveType prim = kPrimNone;
};

struct NrbfMetaIndex {
    radical::platform::Mutex mu;
    const RadicalModuleRegistration* built_for = nullptr;
    std::unordered_map<const Dn2CppTypeInfo*, const RadicalClassDesc*> by_ti;
    std::unordered_map<std::string, const RadicalClassDesc*> by_norm_name;
    std::unordered_map<std::string, const RadicalClassDesc*> by_asm_and_name;

    void ensure_built() {
        const RadicalModuleRegistration* reg = dn2cpp_radical_get_module_reg();
        std::lock_guard<radical::platform::Mutex> lk(mu);
        if (!reg || built_for == reg) return;
        by_ti.clear();
        by_norm_name.clear();
        by_asm_and_name.clear();
        for (uint32_t ai = 0; ai < reg->assembly_count; ++ai) {
            const RadicalAssemblyDesc* ad = reg->assemblies[ai];
            if (!ad) continue;
            std::string short_asm = normalize_short_asm(ad->assembly_name ? ad->assembly_name : "");
            for (uint32_t ci = 0; ci < ad->class_count; ++ci) {
                const RadicalClassDesc* cd = ad->classes[ci];
                if (!cd) continue;
                if (cd->ti) by_ti[cd->ti] = cd;
                const char* cname = (cd->clr_full_name && *cd->clr_full_name) ? cd->clr_full_name : cd->full_name;
                if (cname && *cname) {
                    std::string norm = normalize_nrbf_type_name(cname);
                    by_norm_name.emplace(norm, cd);
                    by_asm_and_name.emplace(short_asm + "|" + norm, cd);
                }
            }
        }
        built_for = reg;
    }

    const RadicalClassDesc* find_by_ti(const Dn2CppTypeInfo* ti) {
        if (!ti) return nullptr;
        ensure_built();
        std::lock_guard<radical::platform::Mutex> lk(mu);
        auto it = by_ti.find(ti);
        return (it != by_ti.end()) ? it->second : nullptr;
    }

    const RadicalClassDesc* find_by_name(const std::string& raw_name, const std::string& raw_asm) {
        ensure_built();
        std::string norm = normalize_nrbf_type_name(raw_name);
        std::string sasm = normalize_short_asm(raw_asm);
        std::lock_guard<radical::platform::Mutex> lk(mu);
        if (!sasm.empty()) {
            auto it = by_asm_and_name.find(sasm + "|" + norm);
            if (it != by_asm_and_name.end()) return it->second;
        }
        auto it2 = by_norm_name.find(norm);
        return (it2 != by_norm_name.end()) ? it2->second : nullptr;
    }

    const Dn2CppTypeInfo* resolve_type_info(const std::string& raw_name, const std::string& raw_asm) {
        std::string s = trim_copy(raw_name);
        if (s.empty()) return nullptr;
        // Handle trailing array brackets: T[], T[,], T[*], T[][]...
        if (s.back() == ']') {
            size_t lb = s.rfind('[');
            if (lb != std::string::npos && lb > 0 && s[lb - 1] != '[') {
                std::string suffix = s.substr(lb);
                bool is_array_suffix = true;
                int32_t rank = 1;
                bool non_sz = false;
                for (size_t i = 1; i + 1 < suffix.size(); ++i) {
                    if (suffix[i] == ',') {
                        ++rank;
                    } else if (suffix[i] == '*' && suffix.size() == 3) {
                        non_sz = true;
                    } else {
                        is_array_suffix = false;
                        break;
                    }
                }
                if (is_array_suffix) {
                    const Dn2CppTypeInfo* elem_ti = resolve_type_info(s.substr(0, lb), raw_asm);
                    if (!elem_ti) return nullptr;
                    if (rank > 1) return dn2cpp_mdarr_ti(elem_ti, rank);
                    return dn2cpp_array_ti(elem_ti, 1, non_sz);
                }
            }
        }
        if (s == "System.Object") return &dn2cpp_object_type;
        if (s == "System.String") return &dn2cpp_string_type;
        NrbfPrimitiveType p = prim_from_clr_name(s);
        if (p != kPrimNone) return ti_from_prim(p);
        const RadicalClassDesc* cd = find_by_name(s, raw_asm);
        return cd ? cd->ti : nullptr;
    }

    std::vector<SerialFieldInfo> collect_serial_fields(const RadicalClassDesc* cd) {
        std::vector<SerialFieldInfo> out;
        if (!cd) return out;

        auto make_sf = [](const RadicalFieldDesc* f, const RadicalClassDesc* owner, std::string wire_name) {
            SerialFieldInfo sf{};
            sf.desc = f;
            sf.owner = owner;
            sf.wire_name = std::move(wire_name);
            sf.field_ti = resolve_td_ti(f->type);
            sf.prim = sf.field_ti ? prim_from_ti(sf.field_ti)
                                  : (f->type ? prim_from_type_enum(f->type->type_enum) : kPrimNone);
            return sf;
        };

        auto is_serializable_field = [](const RadicalFieldDesc* f) {
            return (f->flags & (kFieldAttrStatic | kFieldAttrLiteral | kFieldAttrNotSerialized)) == 0 &&
                   f->offset != kRadicalInvalidFieldOffset;
        };

        // Collect the full ancestor chain (derived-to-base, excluding System.Object/ValueType/Enum).
        std::vector<const RadicalClassDesc*> chain;
        const RadicalClassDesc* cur = cd;
        int depth = 0;
        while (cur && depth < 64) {
            ++depth;
            if (cur->ti == &dn2cpp_object_type) break;
            if (cur->full_name &&
                (std::strcmp(cur->full_name, "System.Object") == 0 ||
                 std::strcmp(cur->full_name, "System.ValueType") == 0 ||
                 std::strcmp(cur->full_name, "System.Enum") == 0)) {
                break;
            }
            chain.push_back(cur);
            cur = cur->parent_ti ? find_by_ti(cur->parent_ti) : nullptr;
        }
        if (chain.empty()) return out;

        // Match .NET Framework FormatterServices.InternalGetSerializableMembers:
        // 1) Own fields of cd + all non-private inherited fields (bare names, derived-to-base).
        for (size_t ci = 0; ci < chain.size(); ++ci) {
            const RadicalClassDesc* c = chain[ci];
            for (uint32_t i = 0; i < c->field_count; ++i) {
                const RadicalFieldDesc* f = &c->fields[i];
                if (!is_serializable_field(f)) continue;
                bool is_private = ((f->flags & kFieldAttrAccessMask) == kFieldAttrPrivate);
                if (ci > 0 && is_private) continue;
                out.push_back(make_sf(f, c, f->name ? f->name : ""));
            }
        }

        // 2) Match FormatterServices.GetParentTypes: if ANY two parent types in chain[1..] share
        //    the same simple Name, EVERY parent type in chain[1..] uses FullName+; otherwise Name+.
        bool any_parent_name_collision = false;
        std::unordered_set<std::string> seen_parent_names;
        for (size_t pi = 1; pi < chain.size(); ++pi) {
            std::string sname = chain[pi]->name ? chain[pi]->name : "";
            if (!seen_parent_names.insert(sname).second) {
                any_parent_name_collision = true;
                break;
            }
        }
        for (size_t pi = 1; pi < chain.size(); ++pi) {
            const RadicalClassDesc* parent = chain[pi];
            std::string sname = parent->name ? parent->name : "";
            std::string prefix;
            if (any_parent_name_collision) {
                if (parent->clr_full_name && *parent->clr_full_name) {
                    prefix = parent->clr_full_name;
                } else if (parent->full_name && *parent->full_name) {
                    prefix = parent->full_name;
                    for (char& ch : prefix) {
                        if (ch == '/') ch = '+';
                    }
                } else {
                    prefix = sname;
                }
            } else {
                prefix = sname;
            }
            prefix.push_back('+');

            // parent.GetFields(Instance | NonPublic): parent's own non-public fields plus
            // non-private non-public fields from parent's ancestors.
            for (size_t ai = pi; ai < chain.size(); ++ai) {
                const RadicalClassDesc* anc = chain[ai];
                for (uint32_t i = 0; i < anc->field_count; ++i) {
                    const RadicalFieldDesc* f = &anc->fields[i];
                    if (!is_serializable_field(f)) continue;
                    int32_t acc = (f->flags & kFieldAttrAccessMask);
                    if (acc == kFieldAttrPublic) continue;
                    if (ai > pi && acc == kFieldAttrPrivate) continue;
                    std::string fname = f->name ? f->name : "";
                    out.push_back(make_sf(f, anc, prefix + fname));
                }
            }
        }
        return out;
    }
};

NrbfMetaIndex& meta_index() {
    static NrbfMetaIndex* idx = new NrbfMetaIndex();
    return *idx;
}

// ---------------------------------------------------------------------------
// Reflection metadata accessors for BCL types outside RadicalClassDesc
// ---------------------------------------------------------------------------

const Dn2CppTypeInfo* find_type_by_registry_name(const char* name) {
    if (!name || !*name) return nullptr;
    return dn2cpp_type_registry_find(name, static_cast<int32_t>(std::strlen(name)));
}

bool type_implements(const Dn2CppTypeInfo* ti, const char* interface_full_name) {
    if (!ti) return false;
    const Dn2CppTypeInfo* itf = find_type_by_registry_name(interface_full_name);
    return itf && dn2cpp_typeinfo_assignable(ti, itf) != 0;
}

bool find_reflection_method(const Dn2CppTypeInfo* start_ti, const char* name, int32_t argc,
                            Dn2CppMethodInfo* out) {
    if (!start_ti || !name) return false;
    for (const Dn2CppTypeInfo* cur = start_ti; cur; cur = cur->base) {
        Dn2CppTypeReflection refl = cur->reflection();
        if (!refl.methods || refl.methodCount <= 0) continue;
        for (int32_t i = 0; i < refl.methodCount; ++i) {
            const Dn2CppMethodInfo m = *refl.methods[i];
            if (!m.name || !m.invoker) continue;
            if (m.paramCount == argc && std::strcmp(m.name, name) == 0) {
                if (out) *out = m;
                return true;
            }
        }
    }
    return false;
}

bool find_reflection_ctor(const Dn2CppTypeInfo* ti, int32_t argc, const Dn2CppTypeInfo* p0,
                          const Dn2CppTypeInfo* p1, Dn2CppMethodInfo* out) {
    if (!ti) return false;
    Dn2CppTypeReflection refl = ti->reflection();
    if (!refl.ctors || refl.ctorCount <= 0) return false;
    bool have_fallback = false;
    Dn2CppMethodInfo fallback{};
    for (int32_t i = 0; i < refl.ctorCount; ++i) {
        const Dn2CppMethodInfo m = *refl.ctors[i];
        if (!m.invoker || m.paramCount != argc) continue;
        if (!have_fallback) {
            fallback = m;
            have_fallback = true;
        }
        if (!m.parameters) continue;
        bool ok = true;
        if (argc > 0 && p0 && m.parameters[0] && m.parameters[0]->paramType &&
            m.parameters[0]->paramType != p0) {
            ok = false;
        }
        if (argc > 1 && p1 && m.parameters[1] && m.parameters[1]->paramType &&
            m.parameters[1]->paramType != p1) {
            ok = false;
        }
        if (ok) {
            if (out) *out = m;
            return true;
        }
    }
    if (have_fallback) {
        if (out) *out = fallback;
        return true;
    }
    return false;
}

bool find_reflection_field(const Dn2CppTypeInfo* start_ti, const char* name, Dn2CppFieldInfo* out) {
    if (!start_ti || !name) return false;
    for (const Dn2CppTypeInfo* cur = start_ti; cur; cur = cur->base) {
        Dn2CppTypeReflection refl = cur->reflection();
        if (!refl.fields || refl.fieldCount <= 0) continue;
        for (int32_t i = 0; i < refl.fieldCount; ++i) {
            const Dn2CppFieldInfo f = *refl.fields[i];
            if (!f.name) continue;
            if (std::strcmp(f.name, name) == 0) {
                if (out) *out = f;
                return true;
            }
        }
    }
    return false;
}

Dn2CppObject* reflection_get_field(Dn2CppObject* obj, const char* name) {
    if (!obj || !obj->type) return nullptr;
    Dn2CppFieldInfo f{};
    if (!find_reflection_field(obj->type, name, &f) || !f.getter) return nullptr;
    return f.getter(obj);
}

int32_t read_boxed_i32(const Dn2CppObject* box, int32_t fallback) {
    if (!box) return fallback;
    int32_t v = fallback;
    std::memcpy(&v, reinterpret_cast<const uint8_t*>(box) + sizeof(Dn2CppObject), sizeof(v));
    return v;
}

using Dn2CppReflectionInvoker = Dn2CppObject* (*)(void* fn, Dn2CppObject* self, Dn2CppObject** args,
                                                  const Dn2CppTypeInfo* ret_ti);

Dn2CppObject* reflection_invoke(const Dn2CppMethodInfo* method, Dn2CppObject* self, Dn2CppObject** args,
                                const Dn2CppTypeInfo* ret_ti) {
    if (!method || !method->invoker || !method->fnPtr) {
        throw_serialization_error("Required serialization method has no compiled body in this build.");
    }
    return reinterpret_cast<Dn2CppReflectionInvoker>(method->invoker)(method->fnPtr, self, args, ret_ti);
}

// Holds the formatter's surrogate selector and StreamingContext for one Serialize/Deserialize call.
struct NrbfSurrogateContext {
    GcRootPool* roots = nullptr;
    Dn2CppObject* formatter = nullptr;
    Dn2CppObject* selector = nullptr;
    Dn2CppObject* context_box = nullptr;
    Dn2CppObject* converter = nullptr;
    bool active = false;
    std::unordered_map<const Dn2CppTypeInfo*, Dn2CppObject*> cache;

    void init(Dn2CppObject* bf, GcRootPool& pool) {
        roots = &pool;
        formatter = bf;

        int32_t state = 0x00FF;
        Dn2CppFieldInfo ctx_field{};
        bool have_ctx_field = bf && find_reflection_field(bf->type, "_context", &ctx_field);
        Dn2CppObject* ctx_obj = (have_ctx_field && ctx_field.getter) ? ctx_field.getter(bf) : nullptr;
        if (ctx_obj && ctx_obj->type) {
            Dn2CppObject* state_box = reflection_get_field(ctx_obj, "_state");
            if (state_box) state = read_boxed_i32(state_box, state);
        }
        const Dn2CppTypeInfo* scti = have_ctx_field ? ctx_field.fieldType
                                                     : find_type_by_registry_name("System.Runtime.Serialization.StreamingContext");
        if (!scti) {
            throw_serialization_error("Missing StreamingContext metadata for BinaryFormatter surrogates.");
        }
        size_t sz = scti->instanceSize > 0 ? static_cast<size_t>(scti->instanceSize) : 2 * sizeof(void*);
        std::vector<uint8_t> raw(sz, 0);
        context_box = dn2cpp_box_by_handle(scti, raw.data());
        Dn2CppFieldInfo state_field{};
        if (find_reflection_field(scti, "_state", &state_field) && state_field.setter) {
            int32_t st = state;
            Dn2CppObject* st_box = dn2cpp_box_by_handle(&dn2cpp_int32_type, &st);
            state_field.setter(context_box, st_box);
        }

        const Dn2CppTypeInfo* fcti =
            find_type_by_registry_name("System.Runtime.Serialization.FormatterConverter");
        if (!fcti) {
            throw_serialization_error("Missing FormatterConverter metadata for BinaryFormatter surrogates.");
        }
        Dn2CppMethodInfo fctor{};
        if (!find_reflection_ctor(fcti, 0, nullptr, nullptr, &fctor) &&
            !find_reflection_method(fcti, ".ctor", 0, &fctor)) {
            throw_serialization_error("FormatterConverter constructor has no compiled body in this build.");
        }
        size_t fsz = fcti->instanceSize > 0 ? static_cast<size_t>(fcti->instanceSize) : sizeof(Dn2CppObject);
        if (fsz < sizeof(Dn2CppObject)) fsz = sizeof(Dn2CppObject);
        converter = static_cast<Dn2CppObject*>(dn2cpp_alloc(fsz));
        converter->type = fcti;
        reflection_invoke(&fctor, converter, nullptr, nullptr);

        if (formatter) roots->add(formatter);
        Dn2CppObject* sel = bf ? reflection_get_field(bf, "_surrogates") : nullptr;
        if (sel) {
            selector = sel;
            roots->add(selector);
            active = true;
        }
        roots->add(context_box);
        roots->add(converter);
    }

    Dn2CppObject* new_serialization_info(const Dn2CppTypeInfo* obj_ti) const {
        if (!converter) {
            throw_serialization_error("No FormatterConverter available for SerializationInfo.");
        }
        const Dn2CppTypeInfo* siti =
            find_type_by_registry_name("System.Runtime.Serialization.SerializationInfo");
        if (!siti) {
            throw_serialization_error("Missing SerializationInfo metadata for BinaryFormatter surrogates.");
        }
        const Dn2CppTypeInfo* conv_ti =
            find_type_by_registry_name("System.Runtime.Serialization.IFormatterConverter");
        Dn2CppMethodInfo ctor{};
        if (!find_reflection_ctor(siti, 2, &dn2cpp_type_type, conv_ti, &ctor) &&
            !find_reflection_method(siti, ".ctor", 2, &ctor)) {
            throw_serialization_error("SerializationInfo constructor has no compiled body in this build.");
        }
        size_t sz = siti->instanceSize > 0 ? static_cast<size_t>(siti->instanceSize) : sizeof(Dn2CppObject);
        if (sz < sizeof(Dn2CppObject)) sz = sizeof(Dn2CppObject);
        auto* info = static_cast<Dn2CppObject*>(dn2cpp_alloc(sz));
        info->type = siti;
        Dn2CppObject* args[2];
        args[0] = reinterpret_cast<Dn2CppObject*>(dn2cpp_get_type_from_handle(obj_ti));
        args[1] = converter;
        reflection_invoke(&ctor, info, args, nullptr);
        return info;
    }

    Dn2CppObject* get(const Dn2CppTypeInfo* ti) {
        if (!active || !ti) return nullptr;
        auto it = cache.find(ti);
        if (it != cache.end()) return it->second;
        Dn2CppMethodInfo m{};
        if (!find_reflection_method(selector->type, "GetSurrogate", 3, &m)) {
            throw_serialization_error("SurrogateSelector.GetSurrogate has no compiled body in this build.");
        }
        Dn2CppObject* args[3];
        args[0] = reinterpret_cast<Dn2CppObject*>(dn2cpp_get_type_from_handle(ti));
        args[1] = context_box;
        Dn2CppObject* out_selector = nullptr;
        args[2] = reinterpret_cast<Dn2CppObject*>(&out_selector);
        Dn2CppObject* result = reflection_invoke(&m, selector, args, nullptr);
        cache.emplace(ti, result);
        return result;
    }
};

const char* class_assembly_name(const RadicalClassDesc* cd) {
    if (!cd) return nullptr;
    const RadicalModuleRegistration* reg = dn2cpp_radical_get_module_reg();
    if (!reg || cd->assembly_index >= reg->assembly_count) return nullptr;
    return reg->assemblies[cd->assembly_index]->assembly_name;
}

std::string clr_name_of_ti(const Dn2CppTypeInfo* ti, std::string* out_asm) {
    if (!ti) {
        if (out_asm) *out_asm = "mscorlib";
        return "System.Object";
    }
    if (ti == &dn2cpp_object_type) {
        if (out_asm) *out_asm = "mscorlib";
        return "System.Object";
    }
    if (ti == &dn2cpp_string_type) {
        if (out_asm) *out_asm = "mscorlib";
        return "System.String";
    }
    NrbfPrimitiveType p = prim_from_ti(ti);
    if (p != kPrimNone) {
        if (out_asm) *out_asm = "mscorlib";
        return clr_name_from_prim(p);
    }
    if ((ti->flags & DN2CPP_TF_ARRAY) != 0 && ti->elementType) {
        std::string elem_name = clr_name_of_ti(ti->elementType, out_asm);
        elem_name.push_back('[');
        int32_t rank = ti->arrayRank > 0 ? ti->arrayRank : 1;
        for (int32_t i = 1; i < rank; ++i) elem_name.push_back(',');
        elem_name.push_back(']');
        return elem_name;
    }
    const RadicalClassDesc* cd = meta_index().find_by_ti(ti);
    if (cd) {
        const char* asm_name = class_assembly_name(cd);
        if (out_asm) *out_asm = asm_name ? asm_name : "mscorlib";
        if (cd->clr_full_name && *cd->clr_full_name) return cd->clr_full_name;
        if (cd->full_name && *cd->full_name) {
            std::string s = cd->full_name;
            for (char& ch : s) {
                if (ch == '/') ch = '+';
            }
            return s;
        }
    }
    const Dn2CppTypeReflection refl = ti->reflection();
    const char* an = refl.assemblyName;
    if ((!an || !*an) && ti->genericDef) {
        const Dn2CppTypeReflection drefl = ti->genericDef->reflection();
        an = drefl.assemblyName;
    }
    if (out_asm) *out_asm = (an && *an) ? an : "mscorlib";
    if (Dn2CppString* full = dn2cpp_type_fullname(ti)) {
        std::string s = utf16_to_utf8(full->chars, full->length);
        if (!s.empty()) return s;
    }
    return ti->name ? ti->name : "System.Object";
}

NrbfPrimitiveType enum_underlying_prim(const RadicalClassDesc* cd) {
    if (!cd) return kPrimInt32;
    if (cd->enum_basetype) {
        NrbfPrimitiveType p = prim_from_type_enum(cd->enum_basetype->type_enum);
        if (p != kPrimNone) return p;
    }
    if (cd->ti && cd->ti->enum_underlying()) {
        NrbfPrimitiveType p = prim_from_ti(cd->ti->enum_underlying());
        if (p != kPrimNone) return p;
    }
    return kPrimInt32;
}

int32_t packed_elem_size(const Dn2CppTypeInfo* elem_ti) {
    if (!elem_ti) return static_cast<int32_t>(sizeof(Dn2CppObject*));
    if ((elem_ti->flags & DN2CPP_TF_VALUETYPE) == 0) {
        return static_cast<int32_t>(sizeof(Dn2CppObject*));
    }
    if ((elem_ti->flags & DN2CPP_TF_ENUM) != 0) {
        const Dn2CppTypeInfo* u = elem_ti->enum_underlying() ? elem_ti->enum_underlying() : &dn2cpp_int32_type;
        NrbfPrimitiveType p = prim_from_ti(u);
        return p != kPrimNone ? prim_storage_size(p) : 4;
    }
    NrbfPrimitiveType p = prim_from_ti(elem_ti);
    if (p != kPrimNone) return prim_storage_size(p);
    if (const RadicalClassDesc* cd = meta_index().find_by_ti(elem_ti)) {
        if (cd->value_size > 0) return cd->value_size;
    }
    return elem_ti->instanceSize > 0 ? elem_ti->instanceSize : 0;
}

struct NullableLayout {
    const RadicalClassDesc* cd = nullptr;
    size_t has_value_off = 0;  // relative to unboxed struct start
    size_t value_off = 0;      // relative to unboxed struct start
    const Dn2CppTypeInfo* value_ti = nullptr;
    NrbfPrimitiveType value_prim = kPrimNone;
};

bool get_nullable_layout(const Dn2CppTypeInfo* ti, NullableLayout* out) {
    if (!ti || (ti->flags & DN2CPP_TF_VALUETYPE) == 0) return false;
    const RadicalClassDesc* cd = meta_index().find_by_ti(ti);
    if (!cd || !cd->is_valuetype) return false;
    const char* cname = (cd->clr_full_name && *cd->clr_full_name) ? cd->clr_full_name : cd->full_name;
    if (!cname || std::strncmp(cname, "System.Nullable`1[", 18) != 0) return false;
    const RadicalFieldDesc* has_f = nullptr;
    const RadicalFieldDesc* val_f = nullptr;
    for (uint32_t i = 0; i < cd->field_count; ++i) {
        const RadicalFieldDesc* f = &cd->fields[i];
        if ((f->flags & (kFieldAttrStatic | kFieldAttrLiteral)) != 0) continue;
        if (f->offset == kRadicalInvalidFieldOffset || !f->name) continue;
        if (std::strcmp(f->name, "hasValue") == 0 || std::strcmp(f->name, "_hasValue") == 0) {
            has_f = f;
        } else if (std::strcmp(f->name, "value") == 0 || std::strcmp(f->name, "_value") == 0) {
            val_f = f;
        }
    }
    if (!has_f || !val_f) return false;
    if (has_f->offset < sizeof(Dn2CppObject) || val_f->offset < sizeof(Dn2CppObject)) return false;
    const Dn2CppTypeInfo* val_ti = resolve_td_ti(val_f->type);
    if (!val_ti) return false;
    if (out) {
        out->cd = cd;
        out->has_value_off = has_f->offset - sizeof(Dn2CppObject);
        out->value_off = val_f->offset - sizeof(Dn2CppObject);
        out->value_ti = val_ti;
        out->value_prim = prim_from_ti(val_ti);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Managed Stream Writer / Reader Wrappers
// ---------------------------------------------------------------------------

struct StreamWriter {
    Dn2CppObject* stream = nullptr;
    void (*write_fn)(Dn2CppObject*, Dn2CppArrayN*, int32_t, int32_t) = nullptr;
    Dn2CppArrayN* io_buf = nullptr;
    std::vector<uint8_t> buf;

    StreamWriter(Dn2CppObject* s, GcRootPool& roots) : stream(s) {
        const RadicalModuleRegistration* reg = dn2cpp_radical_get_module_reg();
        if (!reg || !reg->stream_write) {
            throw_serialization_error("System.IO.Stream.Write is not available in this build.");
        }
        write_fn = reg->stream_write;
        int32_t cap = kStreamChunkBytes;
        Dn2CppType* byte_ty = dn2cpp_get_type_from_handle(&dn2cpp_byte_type);
        io_buf = reinterpret_cast<Dn2CppArrayN*>(dn2cpp_array_create_instance(byte_ty, &cap, 1));
        roots.add(io_buf);
        buf.reserve(4096);
    }

    void flush() {
        size_t pos = 0;
        while (pos < buf.size()) {
            int32_t chunk = static_cast<int32_t>(std::min<size_t>(buf.size() - pos, static_cast<size_t>(io_buf->length)));
            std::memcpy(io_buf->data, buf.data() + pos, static_cast<size_t>(chunk));
            write_fn(stream, io_buf, 0, chunk);
            pos += static_cast<size_t>(chunk);
        }
        buf.clear();
    }

    void write_bytes(const void* data, size_t n) {
        if (n == 0) return;
        const auto* p = static_cast<const uint8_t*>(data);
        if (buf.size() + n >= static_cast<size_t>(kStreamChunkBytes) && !buf.empty()) {
            flush();
        }
        if (n >= static_cast<size_t>(kStreamChunkBytes)) {
            size_t pos = 0;
            while (pos < n) {
                int32_t chunk = static_cast<int32_t>(std::min<size_t>(n - pos, static_cast<size_t>(io_buf->length)));
                std::memcpy(io_buf->data, p + pos, static_cast<size_t>(chunk));
                write_fn(stream, io_buf, 0, chunk);
                pos += static_cast<size_t>(chunk);
            }
            return;
        }
        buf.insert(buf.end(), p, p + n);
    }

    void write_u8(uint8_t v) { buf.push_back(v); if (buf.size() >= static_cast<size_t>(kStreamChunkBytes)) flush(); }
    void write_i32(int32_t v) { write_bytes(&v, sizeof(v)); }

    void write_7bit_uint(uint32_t v) {
        while (v >= 0x80u) {
            write_u8(static_cast<uint8_t>((v & 0x7Fu) | 0x80u));
            v >>= 7;
        }
        write_u8(static_cast<uint8_t>(v));
    }

    void write_lps(const std::string& s) {
        if (s.size() > kMaxStringBytes) {
            throw_serialization_error("String exceeds maximum NRBF length.");
        }
        write_7bit_uint(static_cast<uint32_t>(s.size()));
        write_bytes(s.data(), s.size());
    }

    void write_char_utf8(char16_t ch) {
        uint32_t cp = static_cast<uint16_t>(ch);
        if (cp < 0x80u) {
            write_u8(static_cast<uint8_t>(cp));
        } else if (cp < 0x800u) {
            write_u8(static_cast<uint8_t>(0xC0u | (cp >> 6)));
            write_u8(static_cast<uint8_t>(0x80u | (cp & 0x3Fu)));
        } else {
            write_u8(static_cast<uint8_t>(0xE0u | (cp >> 12)));
            write_u8(static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu)));
            write_u8(static_cast<uint8_t>(0x80u | (cp & 0x3Fu)));
        }
    }

    void write_prim_value(NrbfPrimitiveType p, const void* ptr) {
        switch (p) {
            case kPrimBoolean: {
                uint8_t b = 0;
                std::memcpy(&b, ptr, 1);
                write_u8(b ? 1u : 0u);
                break;
            }
            case kPrimByte:
            case kPrimSByte:
                write_bytes(ptr, 1);
                break;
            case kPrimChar: {
                char16_t ch = 0;
                std::memcpy(&ch, ptr, 2);
                write_char_utf8(ch);
                break;
            }
            case kPrimInt16:
            case kPrimUInt16:
                write_bytes(ptr, 2);
                break;
            case kPrimInt32:
            case kPrimUInt32:
            case kPrimSingle:
                write_bytes(ptr, 4);
                break;
            case kPrimInt64:
            case kPrimUInt64:
            case kPrimDouble:
            case kPrimTimeSpan:
            case kPrimDateTime:
                write_bytes(ptr, 8);
                break;
            case kPrimDecimal: {
                Dn2CppDecimal dec{};
                std::memcpy(&dec, ptr, sizeof(dec));
                Dn2CppString* s = dn2cpp_decimal_format_c(dec, nullptr, dn2cpp_nfi_invariant());
                write_lps(s ? utf16_to_utf8(s->chars, s->length) : std::string("0"));
                break;
            }
            default:
                throw_serialization_error("Unsupported NRBF primitive type during serialization.");
        }
    }
};

struct StreamReader {
    Dn2CppObject* stream = nullptr;
    int32_t (*read_fn)(Dn2CppObject*, Dn2CppArrayN*, int32_t, int32_t) = nullptr;
    Dn2CppArrayN* io_buf = nullptr;
    size_t total_read = 0;

    StreamReader(Dn2CppObject* s, GcRootPool& roots) : stream(s) {
        const RadicalModuleRegistration* reg = dn2cpp_radical_get_module_reg();
        if (!reg || !reg->stream_read) {
            throw_serialization_error("System.IO.Stream.Read is not available in this build.");
        }
        read_fn = reg->stream_read;
        int32_t cap = kStreamChunkBytes;
        Dn2CppType* byte_ty = dn2cpp_get_type_from_handle(&dn2cpp_byte_type);
        io_buf = reinterpret_cast<Dn2CppArrayN*>(dn2cpp_array_create_instance(byte_ty, &cap, 1));
        roots.add(io_buf);
    }

    void read_exact(void* dst, size_t n) {
        if (n == 0) return;
        if (n > kMaxStreamReadBytes || total_read > kMaxStreamReadBytes - n) {
            throw_serialization_error("NRBF stream exceeds maximum allowed size.");
        }
        auto* out = static_cast<uint8_t*>(dst);
        size_t pos = 0;
        while (pos < n) {
            int32_t want = static_cast<int32_t>(std::min<size_t>(n - pos, static_cast<size_t>(io_buf->length)));
            int32_t got = read_fn(stream, io_buf, 0, want);
            if (got <= 0 || got > want) {
                throw_serialization_error("End of Stream encountered before parsing was completed.");
            }
            std::memcpy(out + pos, io_buf->data, static_cast<size_t>(got));
            pos += static_cast<size_t>(got);
            total_read += static_cast<size_t>(got);
        }
    }

    uint8_t read_u8() {
        uint8_t v = 0;
        read_exact(&v, 1);
        return v;
    }

    int32_t read_i32() {
        int32_t v = 0;
        read_exact(&v, 4);
        return v;
    }

    uint32_t read_7bit_uint() {
        uint32_t result = 0;
        int shift = 0;
        for (int i = 0; i < 5; ++i) {
            uint8_t b = read_u8();
            if (i == 4 && (b & 0xF0u) != 0) {
                throw_serialization_error("Invalid 7-bit encoded length in NRBF stream.");
            }
            result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0) return result;
            shift += 7;
        }
        throw_serialization_error("Invalid 7-bit encoded length in NRBF stream.");
    }

    std::string read_lps() {
        uint32_t len = read_7bit_uint();
        if (len > kMaxStringBytes) {
            throw_serialization_error("String length exceeds maximum allowed NRBF limit.");
        }
        std::string s(len, '\0');
        if (len > 0) read_exact(s.data(), len);
        return s;
    }

    char16_t read_char_utf8() {
        uint8_t b0 = read_u8();
        if (b0 < 0x80u) return static_cast<char16_t>(b0);
        if ((b0 & 0xE0u) == 0xC0u) {
            uint8_t b1 = read_u8();
            if ((b1 & 0xC0u) != 0x80u) throw_serialization_error("Invalid UTF-8 Char in NRBF stream.");
            return static_cast<char16_t>(((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu));
        }
        if ((b0 & 0xF0u) == 0xE0u) {
            uint8_t b1 = read_u8();
            uint8_t b2 = read_u8();
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                throw_serialization_error("Invalid UTF-8 Char in NRBF stream.");
            }
            return static_cast<char16_t>(((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu));
        }
        throw_serialization_error("Invalid UTF-8 Char in NRBF stream.");
    }

    // Reads a primitive value into a packed raw buffer (at least 16 bytes) or returns a Dn2CppString* for kPrimString.
    void read_prim_raw(NrbfPrimitiveType p, void* dst) {
        switch (p) {
            case kPrimBoolean: {
                uint8_t b = read_u8() ? 1u : 0u;
                std::memcpy(dst, &b, 1);
                break;
            }
            case kPrimByte:
            case kPrimSByte:
                read_exact(dst, 1);
                break;
            case kPrimChar: {
                char16_t ch = read_char_utf8();
                std::memcpy(dst, &ch, 2);
                break;
            }
            case kPrimInt16:
            case kPrimUInt16:
                read_exact(dst, 2);
                break;
            case kPrimInt32:
            case kPrimUInt32:
            case kPrimSingle:
                read_exact(dst, 4);
                break;
            case kPrimInt64:
            case kPrimUInt64:
            case kPrimDouble:
            case kPrimTimeSpan:
            case kPrimDateTime:
                read_exact(dst, 8);
                break;
            case kPrimDecimal: {
                std::string s = read_lps();
                Dn2CppString* ds = utf8_to_dn2cpp_string(s.data(), s.size());
                Dn2CppDecimal dec{};
                // NumberStyles.Number (0x6F) with InvariantCulture per MS-NRBF §2.1.1.7.
                if (dn2cpp_decimal_tryparse_styles_str(ds, 0x006F, dn2cpp_nfi_invariant(), &dec) == 0) {
                    throw_serialization_error("Invalid Decimal value in NRBF stream.");
                }
                std::memcpy(dst, &dec, sizeof(dec));
                break;
            }
            default:
                throw_serialization_error("Unsupported NRBF primitive type during deserialization.");
        }
    }

    void skip_prim(NrbfPrimitiveType p) {
        uint8_t scratch[16];
        if (p == kPrimString) {
            (void)read_lps();
        } else if (p == kPrimNull) {
            return;
        } else {
            read_prim_raw(p, scratch);
        }
    }
};

// ---------------------------------------------------------------------------
// MS-NRBF Serializer
// ---------------------------------------------------------------------------

struct NrbfSerializer {
    GcRootPool roots;
    StreamWriter w;
    int32_t next_id = 1;
    int32_t next_inline_id = -1;
    std::unordered_map<const Dn2CppObject*, int32_t> obj_to_id;
    std::unordered_map<std::string, int32_t> asm_to_lib_id;
    std::unordered_map<const RadicalClassDesc*, int32_t> class_meta_id;
    std::unordered_map<const Dn2CppTypeInfo*, int32_t> info_class_meta_id;
    std::deque<std::pair<int32_t, int32_t>> work_queue;  // (oid, root_idx)
    NrbfSurrogateContext surr;

    NrbfSerializer(Dn2CppObject* stream, Dn2CppObject* formatter) : w(stream, roots) {
        surr.init(formatter, roots);
    }

    int32_t alloc_id() {
        if (next_id >= kMaxObjectCount) {
            throw_serialization_error("Object graph exceeds maximum NRBF object count.");
        }
        return next_id++;
    }

    int32_t ensure_library(const std::string& asm_name) {
        if (is_corelib_asm_name(asm_name.c_str())) return 0;
        auto it = asm_to_lib_id.find(asm_name);
        if (it != asm_to_lib_id.end()) return it->second;
        int32_t lib_id = alloc_id();
        asm_to_lib_id[asm_name] = lib_id;
        w.write_u8(kRecBinaryLibrary);
        w.write_i32(lib_id);
        w.write_lps(asm_name + ", Version=0.0.0.0, Culture=neutral, PublicKeyToken=null");
        return lib_id;
    }

    int32_t assign_or_enqueue(Dn2CppObject* obj) {
        auto it = obj_to_id.find(obj);
        if (it != obj_to_id.end()) return it->second;
        int32_t oid = alloc_id();
        int32_t ridx = roots.add(obj);
        obj_to_id[obj] = oid;
        work_queue.emplace_back(oid, ridx);
        return oid;
    }

    void write_string_inline_or_ref(Dn2CppString* s) {
        if (!s) {
            w.write_u8(kRecObjectNull);
            return;
        }
        auto it = obj_to_id.find(s);
        if (it != obj_to_id.end()) {
            w.write_u8(kRecMemberReference);
            w.write_i32(it->second);
            return;
        }
        int32_t oid = alloc_id();
        roots.add(s);
        obj_to_id[s] = oid;
        w.write_u8(kRecBinaryObjectString);
        w.write_i32(oid);
        w.write_lps(utf16_to_utf8(s->chars, s->length));
    }

    void flush_nulls(int32_t& null_run) {
        if (null_run <= 0) return;
        if (null_run == 1) {
            w.write_u8(kRecObjectNull);
        } else if (null_run <= 255) {
            w.write_u8(kRecObjectNullMultiple256);
            w.write_u8(static_cast<uint8_t>(null_run));
        } else {
            w.write_u8(kRecObjectNullMultiple);
            w.write_i32(null_run);
        }
        null_run = 0;
    }

    struct TypeInfoWire {
        NrbfBinaryType btype = kBinObject;
        NrbfPrimitiveType prim = kPrimNone;
        std::string class_name;
        std::string asm_name;
    };

    TypeInfoWire describe_type_for_wire(const Dn2CppTypeInfo* ti, const RadicalTypeDesc* td) {
        TypeInfoWire tw{};
        if (!ti && td) ti = resolve_td_ti(td);
        if (ti == &dn2cpp_string_type || (td && td->type_enum == 0x0e)) {
            tw.btype = kBinString;
            return tw;
        }
        if (ti == &dn2cpp_object_type || (td && td->type_enum == 0x1c)) {
            tw.btype = kBinObject;
            return tw;
        }
        NrbfPrimitiveType p = ti ? prim_from_ti(ti) : (td ? prim_from_type_enum(td->type_enum) : kPrimNone);
        if (p != kPrimNone) {
            tw.btype = kBinPrimitive;
            tw.prim = p;
            return tw;
        }
        // Check SZArray (1D zero-based).
        bool is_sz = (ti && dn2cpp_is_sz_array(ti)) || (!ti && td && td->type_enum == 0x1d);
        if (is_sz) {
            const Dn2CppTypeInfo* elem_ti = ti ? ti->elementType : (td ? resolve_td_ti(td->element_type) : nullptr);
            if (elem_ti == &dn2cpp_object_type) {
                tw.btype = kBinObjectArray;
                return tw;
            }
            if (elem_ti == &dn2cpp_string_type) {
                tw.btype = kBinStringArray;
                return tw;
            }
            NrbfPrimitiveType ep = prim_from_ti(elem_ti);
            if (ep != kPrimNone) {
                tw.btype = kBinPrimitiveArray;
                tw.prim = ep;
                return tw;
            }
            std::string asm_name;
            std::string cname = clr_name_of_ti(ti, &asm_name);
            if (is_corelib_asm_name(asm_name.c_str())) {
                tw.btype = kBinSystemClass;
                tw.class_name = cname;
            } else {
                tw.btype = kBinClass;
                tw.class_name = cname;
                tw.asm_name = asm_name;
            }
            return tw;
        }
        // MDArray, Class, Struct, Enum, GenericInst
        std::string asm_name;
        std::string cname = clr_name_of_ti(ti, &asm_name);
        if (is_corelib_asm_name(asm_name.c_str())) {
            tw.btype = kBinSystemClass;
            tw.class_name = cname;
        } else {
            tw.btype = kBinClass;
            tw.class_name = cname;
            tw.asm_name = asm_name;
        }
        return tw;
    }

    void pre_emit_libraries_for_class(const RadicalClassDesc* cd, std::unordered_set<const RadicalClassDesc*>& visited,
                                      int depth) {
        if (!cd || depth > kMaxRecursionDepth || !visited.insert(cd).second) return;
        const char* asm_name = class_assembly_name(cd);
        if (asm_name && !is_corelib_asm_name(asm_name)) {
            ensure_library(asm_name);
        }
        if (cd->is_enum) return;
        auto fields = meta_index().collect_serial_fields(cd);
        for (const auto& sf : fields) {
            TypeInfoWire tw = describe_type_for_wire(sf.field_ti, sf.desc->type);
            if (tw.btype == kBinClass && !tw.asm_name.empty()) {
                ensure_library(tw.asm_name);
            }
            if (sf.field_ti && (sf.field_ti->flags & DN2CPP_TF_VALUETYPE) != 0 && sf.prim == kPrimNone) {
                NullableLayout nl{};
                if (get_nullable_layout(sf.field_ti, &nl)) {
                    if (nl.value_prim == kPrimNone) {
                        if (const RadicalClassDesc* vcd = meta_index().find_by_ti(nl.value_ti)) {
                            pre_emit_libraries_for_class(vcd, visited, depth + 1);
                        }
                    }
                } else if (const RadicalClassDesc* fcd = meta_index().find_by_ti(sf.field_ti)) {
                    pre_emit_libraries_for_class(fcd, visited, depth + 1);
                }
            }
        }
    }

    void write_additional_type_info(const TypeInfoWire& tw) {
        switch (tw.btype) {
            case kBinPrimitive:
            case kBinPrimitiveArray:
                w.write_u8(static_cast<uint8_t>(tw.prim));
                break;
            case kBinSystemClass:
                w.write_lps(tw.class_name);
                break;
            case kBinClass: {
                int32_t lib_id = ensure_library(tw.asm_name);
                w.write_lps(tw.class_name);
                w.write_i32(lib_id);
                break;
            }
            default:
                break;
        }
    }

    void write_object_slot(Dn2CppObject* val, int depth) {
        if (!val) {
            w.write_u8(kRecObjectNull);
            return;
        }
        if (val->type == &dn2cpp_string_type) {
            write_string_inline_or_ref(static_cast<Dn2CppString*>(val));
            return;
        }
        NrbfPrimitiveType p = prim_from_ti(val->type);
        if (p != kPrimNone) {
            w.write_u8(kRecMemberPrimitiveTyped);
            w.write_u8(static_cast<uint8_t>(p));
            uint8_t raw[16] = {};
            read_boxed_primitive(val, p, raw);
            w.write_prim_value(p, raw);
            return;
        }
        int32_t child_id = assign_or_enqueue(val);
        w.write_u8(kRecMemberReference);
        w.write_i32(child_id);
        (void)depth;
    }

    // Writes a class record whose members come from a populated SerializationInfo: the
    // common wire path for ISerializationSurrogate and ISerializable objects.
    void write_info_class_record(int32_t oid, const Dn2CppTypeInfo* ti, Dn2CppObject* info, int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("Object nesting exceeds maximum NRBF recursion depth.");
        }
        int32_t count = read_boxed_i32(reflection_get_field(info, "_count"), -1);
        if (count < 0 || count > kMaxMemberCount) {
            throw_serialization_error("Invalid SerializationInfo member count.");
        }
        Dn2CppObject* names_obj = reflection_get_field(info, "_names");
        Dn2CppObject* values_obj = reflection_get_field(info, "_values");
        Dn2CppObject* types_obj = reflection_get_field(info, "_types");
        if (count > 0 && (!names_obj || !values_obj || !types_obj)) {
            throw_serialization_error("SerializationInfo arrays are missing.");
        }
        auto* names = reinterpret_cast<Dn2CppArrayRef*>(names_obj);
        auto* values = reinterpret_cast<Dn2CppArrayRef*>(values_obj);
        auto* types = reinterpret_cast<Dn2CppArrayRef*>(types_obj);
        if (count > 0 && (names->length < count || values->length < count || types->length < count)) {
            throw_serialization_error("SerializationInfo member count exceeds its arrays.");
        }

        std::vector<std::string> entry_names;
        std::vector<Dn2CppObject*> entry_values;
        std::vector<TypeInfoWire> wire_types;
        entry_names.reserve(static_cast<size_t>(count));
        entry_values.reserve(static_cast<size_t>(count));
        wire_types.reserve(static_cast<size_t>(count));
        for (int32_t i = 0; i < count; ++i) {
            auto* ns = static_cast<Dn2CppString*>(names->data[i]);
            entry_names.push_back(ns ? utf16_to_utf8(ns->chars, ns->length) : std::string());
            Dn2CppObject* tobj = types->data[i];
            if (!tobj) {
                throw_serialization_error("SerializationInfo entry has no type.");
            }
            const Dn2CppTypeInfo* eti = dn2cpp_type_info_or_null(reinterpret_cast<const Dn2CppType*>(tobj));
            if (!eti) {
                throw_serialization_error("SerializationInfo entry type is not a runtime Type.");
            }
            entry_values.push_back(values->data[i]);
            wire_types.push_back(describe_type_for_wire(eti, nullptr));
        }

        std::string class_name;
        std::string asm_name;
        class_name = clr_name_of_ti(ti, &asm_name);
        bool is_sys = is_corelib_asm_name(asm_name.c_str());
        if (!is_sys) ensure_library(asm_name);
        for (const auto& tw : wire_types) {
            if (tw.btype == kBinClass && !tw.asm_name.empty()) ensure_library(tw.asm_name);
        }

        auto mit = info_class_meta_id.find(ti);
        if (mit != info_class_meta_id.end()) {
            w.write_u8(kRecClassWithId);
            w.write_i32(oid);
            w.write_i32(mit->second);
        } else {
            info_class_meta_id[ti] = oid;
            w.write_u8(is_sys ? kRecSystemClassWithMembersAndTypes : kRecClassWithMembersAndTypes);
            w.write_i32(oid);
            w.write_lps(class_name);
            w.write_i32(count);
            for (const auto& name : entry_names) w.write_lps(name);
            for (const auto& tw : wire_types) w.write_u8(static_cast<uint8_t>(tw.btype));
            for (const auto& tw : wire_types) write_additional_type_info(tw);
            if (!is_sys) w.write_i32(ensure_library(asm_name));
        }

        for (int32_t i = 0; i < count; ++i) {
            const TypeInfoWire& tw = wire_types[static_cast<size_t>(i)];
            Dn2CppObject* val = entry_values[static_cast<size_t>(i)];
            if (tw.btype == kBinPrimitive) {
                if (!val) {
                    throw_serialization_error("Null value for a primitive SerializationInfo entry.");
                }
                uint8_t raw[16] = {};
                read_boxed_primitive(val, tw.prim, raw);
                w.write_prim_value(tw.prim, raw);
            } else if (tw.btype == kBinString) {
                write_string_inline_or_ref(static_cast<Dn2CppString*>(val));
            } else if (tw.btype == kBinObject) {
                write_object_slot(val, depth + 1);
            } else if (!val) {
                w.write_u8(kRecObjectNull);
            } else {
                int32_t child_id = assign_or_enqueue(val);
                w.write_u8(kRecMemberReference);
                w.write_i32(child_id);
            }
        }
    }

    void write_surrogate_class_record(int32_t oid, Dn2CppObject* obj, Dn2CppObject* surrogate, int depth) {
        if (!obj || !obj->type || !surrogate || !surrogate->type) {
            throw_serialization_error("Invalid surrogate serialization target.");
        }
        const Dn2CppTypeInfo* ti = obj->type;
        Dn2CppMethodInfo gom{};
        if (!find_reflection_method(surrogate->type, "GetObjectData", 3, &gom)) {
            throw_serialization_error("ISerializationSurrogate.GetObjectData has no compiled body in this build.");
        }
        Dn2CppObject* info = surr.new_serialization_info(ti);
        roots.add(info);
        Dn2CppObject* args[3] = {obj, info, surr.context_box};
        reflection_invoke(&gom, surrogate, args, nullptr);
        write_info_class_record(oid, ti, info, depth);
    }

    void write_iserializable_class_record(int32_t oid, Dn2CppObject* obj, int depth) {
        if (!obj || !obj->type) {
            throw_serialization_error("Invalid ISerializable serialization target.");
        }
        const Dn2CppTypeInfo* ti = obj->type;
        Dn2CppMethodInfo god{};
        if (!find_reflection_method(ti, "GetObjectData", 2, &god)) {
            throw_serialization_error_str("ISerializable.GetObjectData has no compiled body for type '" +
                                          clr_name_of_ti(ti, nullptr) + "'.");
        }
        Dn2CppObject* info = surr.new_serialization_info(ti);
        roots.add(info);
        Dn2CppObject* args[2] = {info, surr.context_box};
        reflection_invoke(&god, obj, args, nullptr);
        write_info_class_record(oid, ti, info, depth);
    }

    // A reference type with no payload (e.g. a stateless BCL comparer whose closed generic
    // instantiation has no RadicalClassDesc) carries no members beyond its header.
    void write_empty_class_record(int32_t oid, const Dn2CppTypeInfo* ti) {
        std::string asm_name;
        std::string class_name = clr_name_of_ti(ti, &asm_name);
        bool is_sys = is_corelib_asm_name(asm_name.c_str());
        if (!is_sys) ensure_library(asm_name);
        auto mit = info_class_meta_id.find(ti);
        if (mit != info_class_meta_id.end()) {
            w.write_u8(kRecClassWithId);
            w.write_i32(oid);
            w.write_i32(mit->second);
            return;
        }
        info_class_meta_id[ti] = oid;
        w.write_u8(is_sys ? kRecSystemClassWithMembersAndTypes : kRecClassWithMembersAndTypes);
        w.write_i32(oid);
        w.write_lps(class_name);
        w.write_i32(0);
        if (!is_sys) w.write_i32(ensure_library(asm_name));
    }

    void write_class_record(int32_t oid, const RadicalClassDesc* cd, const uint8_t* data_ptr, bool is_boxed,
                            int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("Object nesting exceeds maximum NRBF recursion depth.");
        }
        if (!cd) {
            throw_serialization_error("Missing metadata for serialized object.");
        }
        if (!cd->is_enum && (cd->il_flags & kTypeAttrSerializable) == 0) {
            std::string name = cd->clr_full_name ? cd->clr_full_name : (cd->full_name ? cd->full_name : "unknown");
            throw_serialization_error_str("Type '" + name + "' is not marked as serializable.");
        }

        // Pre-emit any required BinaryLibrary records BEFORE starting a top-level class record.
        if (depth == 0) {
            std::unordered_set<const RadicalClassDesc*> vis;
            pre_emit_libraries_for_class(cd, vis, 0);
        }

        if (cd->is_enum) {
            NrbfPrimitiveType up = enum_underlying_prim(cd);
            auto mit = class_meta_id.find(cd);
            if (mit != class_meta_id.end()) {
                w.write_u8(kRecClassWithId);
                w.write_i32(oid);
                w.write_i32(mit->second);
            } else {
                class_meta_id[cd] = oid;
                const char* asm_name = class_assembly_name(cd);
                bool is_sys = is_corelib_asm_name(asm_name);
                w.write_u8(is_sys ? kRecSystemClassWithMembersAndTypes : kRecClassWithMembersAndTypes);
                w.write_i32(oid);
                w.write_lps(cd->clr_full_name ? cd->clr_full_name : (cd->full_name ? cd->full_name : ""));
                w.write_i32(1);
                w.write_lps("value__");
                w.write_u8(kBinPrimitive);
                w.write_u8(static_cast<uint8_t>(up));
                if (!is_sys) {
                    w.write_i32(ensure_library(asm_name ? asm_name : ""));
                }
            }
            if (is_boxed) {
                uint8_t raw[16] = {};
                read_boxed_primitive(reinterpret_cast<const Dn2CppObject*>(data_ptr), up, raw);
                w.write_prim_value(up, raw);
            } else {
                w.write_prim_value(up, data_ptr);
            }
            return;
        }

        auto fields = meta_index().collect_serial_fields(cd);
        std::vector<TypeInfoWire> wire_types;
        wire_types.reserve(fields.size());
        for (const auto& sf : fields) {
            wire_types.push_back(describe_type_for_wire(sf.field_ti, sf.desc->type));
        }

        auto mit = class_meta_id.find(cd);
        if (mit != class_meta_id.end()) {
            w.write_u8(kRecClassWithId);
            w.write_i32(oid);
            w.write_i32(mit->second);
        } else {
            class_meta_id[cd] = oid;
            const char* asm_name = class_assembly_name(cd);
            bool is_sys = is_corelib_asm_name(asm_name);
            w.write_u8(is_sys ? kRecSystemClassWithMembersAndTypes : kRecClassWithMembersAndTypes);
            w.write_i32(oid);
            w.write_lps(cd->clr_full_name ? cd->clr_full_name : (cd->full_name ? cd->full_name : ""));
            w.write_i32(static_cast<int32_t>(fields.size()));
            for (const auto& sf : fields) {
                w.write_lps(sf.wire_name);
            }
            for (const auto& tw : wire_types) {
                w.write_u8(static_cast<uint8_t>(tw.btype));
            }
            for (const auto& tw : wire_types) {
                write_additional_type_info(tw);
            }
            if (!is_sys) {
                w.write_i32(ensure_library(asm_name ? asm_name : ""));
            }
        }

        // Write member values in order.
        for (size_t i = 0; i < fields.size(); ++i) {
            const auto& sf = fields[i];
            const auto& tw = wire_types[i];
            // For inline (unboxed) structs, RadicalFieldDesc::offset includes sizeof(Dn2CppObject).
            if (!is_boxed && cd->is_valuetype && sf.desc->offset < sizeof(Dn2CppObject)) {
                throw_serialization_error("Invalid value-type field offset during NRBF serialization.");
            }
            size_t rel_off = (!is_boxed && cd->is_valuetype) ? (sf.desc->offset - sizeof(Dn2CppObject)) : sf.desc->offset;
            const uint8_t* field_ptr = data_ptr + rel_off;

            if (tw.btype == kBinPrimitive) {
                w.write_prim_value(tw.prim, field_ptr);
            } else if (tw.btype == kBinString) {
                Dn2CppString* s = nullptr;
                std::memcpy(&s, field_ptr, sizeof(s));
                write_string_inline_or_ref(s);
            } else if (tw.btype == kBinObject) {
                Dn2CppObject* o = nullptr;
                std::memcpy(&o, field_ptr, sizeof(o));
                write_object_slot(o, depth + 1);
            } else if (sf.field_ti && (sf.field_ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
                NullableLayout nl{};
                if (get_nullable_layout(sf.field_ti, &nl)) {
                    write_nullable_inline(nl, field_ptr, depth + 1);
                } else {
                    const RadicalClassDesc* fcd = meta_index().find_by_ti(sf.field_ti);
                    if (!fcd) {
                        throw_serialization_error_str(std::string("Missing metadata for value-type field '") + sf.wire_name + "'.");
                    }
                    if (surr.get(sf.field_ti)) {
                        Dn2CppObject* box = dn2cpp_box_by_handle(sf.field_ti, field_ptr);
                        int32_t child_id = assign_or_enqueue(box);
                        w.write_u8(kRecMemberReference);
                        w.write_i32(child_id);
                    } else {
                        int32_t inline_oid = next_inline_id--;
                        write_class_record(inline_oid, fcd, field_ptr, false, depth + 1);
                    }
                }
            } else {
                Dn2CppObject* o = nullptr;
                std::memcpy(&o, field_ptr, sizeof(o));
                if (!o) {
                    w.write_u8(kRecObjectNull);
                } else {
                    int32_t child_id = assign_or_enqueue(o);
                    w.write_u8(kRecMemberReference);
                    w.write_i32(child_id);
                }
            }
        }
    }

    void write_nullable_inline(const NullableLayout& nl, const uint8_t* slot_ptr, int depth) {
        uint8_t has_val = 0;
        std::memcpy(&has_val, slot_ptr + nl.has_value_off, 1);
        if (!has_val) {
            w.write_u8(kRecObjectNull);
            return;
        }
        const uint8_t* val_ptr = slot_ptr + nl.value_off;
        if (nl.value_prim != kPrimNone) {
            w.write_u8(kRecMemberPrimitiveTyped);
            w.write_u8(static_cast<uint8_t>(nl.value_prim));
            w.write_prim_value(nl.value_prim, val_ptr);
            return;
        }
        const RadicalClassDesc* vcd = meta_index().find_by_ti(nl.value_ti);
        if (!vcd) {
            throw_serialization_error("Missing metadata for Nullable<T> underlying value type.");
        }
        if (surr.get(nl.value_ti)) {
            Dn2CppObject* box = dn2cpp_box_by_handle(nl.value_ti, val_ptr);
            int32_t child_id = assign_or_enqueue(box);
            w.write_u8(kRecMemberReference);
            w.write_i32(child_id);
            return;
        }
        int32_t inline_oid = next_inline_id--;
        write_class_record(inline_oid, vcd, val_ptr, false, depth);
    }

    void write_boxed_primitive_root(int32_t oid, Dn2CppObject* obj, NrbfPrimitiveType p) {
        uint8_t raw[16] = {};
        read_boxed_primitive(obj, p, raw);
        w.write_u8(kRecSystemClassWithMembersAndTypes);
        w.write_i32(oid);
        w.write_lps(clr_name_from_prim(p));
        if (p == kPrimDateTime) {
            Dn2CppDateTime dt{};
            std::memcpy(&dt, raw, sizeof(dt));
            int64_t ticks = dt.ticks();
            uint64_t date_data = static_cast<uint64_t>(dt._dateData);
            w.write_i32(2);
            w.write_lps("ticks");
            w.write_lps("dateData");
            w.write_u8(kBinPrimitive);
            w.write_u8(kBinPrimitive);
            w.write_u8(kPrimInt64);
            w.write_u8(kPrimUInt64);
            w.write_bytes(&ticks, 8);
            w.write_bytes(&date_data, 8);
        } else if (p == kPrimTimeSpan) {
            w.write_i32(1);
            w.write_lps("_ticks");
            w.write_u8(kBinPrimitive);
            w.write_u8(kPrimInt64);
            w.write_bytes(raw, 8);
        } else if (p == kPrimDecimal) {
            Dn2CppDecimal dec{};
            std::memcpy(&dec, raw, sizeof(dec));
            int32_t flags = dec._flags;
            int32_t hi = static_cast<int32_t>(dec._hi32);
            int32_t lo = static_cast<int32_t>(dec._lo64 & 0xFFFFFFFFull);
            int32_t mid = static_cast<int32_t>(dec._lo64 >> 32);
            w.write_i32(4);
            w.write_lps("flags");
            w.write_lps("hi");
            w.write_lps("lo");
            w.write_lps("mid");
            w.write_u8(kBinPrimitive);
            w.write_u8(kBinPrimitive);
            w.write_u8(kBinPrimitive);
            w.write_u8(kBinPrimitive);
            w.write_u8(kPrimInt32);
            w.write_u8(kPrimInt32);
            w.write_u8(kPrimInt32);
            w.write_u8(kPrimInt32);
            w.write_i32(flags);
            w.write_i32(hi);
            w.write_i32(lo);
            w.write_i32(mid);
        } else {
            w.write_i32(1);
            w.write_lps("m_value");
            w.write_u8(kBinPrimitive);
            w.write_u8(static_cast<uint8_t>(p));
            w.write_prim_value(p, raw);
        }
    }

    void write_array_record(int32_t oid, Dn2CppObject* arr_obj) {
        const Dn2CppTypeInfo* ti = arr_obj->type;
        const Dn2CppTypeInfo* elem_ti = ti->elementType;
        if (!elem_ti) {
            throw_serialization_error("Array object has no element type metadata.");
        }

        if (dn2cpp_is_sz_array(ti)) {
            int32_t len = static_cast<Dn2CppArray*>(arr_obj)->length;
            const auto* data = static_cast<const uint8_t*>(dn2cpp_pinned_data_addr(arr_obj));

            NrbfPrimitiveType ep = prim_from_ti(elem_ti);
            if (ep != kPrimNone) {
                w.write_u8(kRecArraySinglePrimitive);
                w.write_i32(oid);
                w.write_i32(len);
                w.write_u8(static_cast<uint8_t>(ep));
                int32_t stride = prim_storage_size(ep);
                if (ep != kPrimChar && ep != kPrimDecimal && ep != kPrimBoolean) {
                    if (len > 0) w.write_bytes(data, static_cast<size_t>(len) * static_cast<size_t>(stride));
                } else {
                    for (int32_t i = 0; i < len; ++i) {
                        w.write_prim_value(ep, data + static_cast<size_t>(i) * static_cast<size_t>(stride));
                    }
                }
                return;
            }

            if (elem_ti == &dn2cpp_string_type) {
                w.write_u8(kRecArraySingleString);
                w.write_i32(oid);
                w.write_i32(len);
                auto* elems = reinterpret_cast<Dn2CppString* const*>(data);
                int32_t null_run = 0;
                for (int32_t i = 0; i < len; ++i) {
                    if (!elems[i]) {
                        ++null_run;
                    } else {
                        flush_nulls(null_run);
                        write_string_inline_or_ref(elems[i]);
                    }
                }
                flush_nulls(null_run);
                return;
            }

            if (elem_ti == &dn2cpp_object_type) {
                w.write_u8(kRecArraySingleObject);
                w.write_i32(oid);
                w.write_i32(len);
                auto* elems = reinterpret_cast<Dn2CppObject* const*>(data);
                int32_t null_run = 0;
                for (int32_t i = 0; i < len; ++i) {
                    if (!elems[i]) {
                        ++null_run;
                    } else {
                        flush_nulls(null_run);
                        write_object_slot(elems[i], 1);
                    }
                }
                flush_nulls(null_run);
                return;
            }

            // 1D SZArray of Class, Struct, Enum, or Jagged array (T[][]).
            TypeInfoWire etw = describe_type_for_wire(elem_ti, nullptr);
            if (etw.btype == kBinClass && !etw.asm_name.empty()) {
                ensure_library(etw.asm_name);
            }
            const RadicalClassDesc* elem_cd = ((elem_ti->flags & DN2CPP_TF_VALUETYPE) != 0)
                ? meta_index().find_by_ti(elem_ti)
                : nullptr;
            if (elem_cd) {
                std::unordered_set<const RadicalClassDesc*> vis;
                pre_emit_libraries_for_class(elem_cd, vis, 0);
            }

            uint8_t kind = ((elem_ti->flags & DN2CPP_TF_ARRAY) != 0) ? kArrJagged : kArrSingle;
            w.write_u8(kRecBinaryArray);
            w.write_i32(oid);
            w.write_u8(kind);
            w.write_i32(1);
            w.write_i32(len);
            w.write_u8(static_cast<uint8_t>(etw.btype));
            write_additional_type_info(etw);

            if ((elem_ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
                NullableLayout nl{};
                bool is_nullable = get_nullable_layout(elem_ti, &nl);
                if (!is_nullable && !elem_cd) {
                    throw_serialization_error("Missing metadata for value-type array element.");
                }
                int32_t stride = packed_elem_size(elem_ti);
                for (int32_t i = 0; i < len; ++i) {
                    const uint8_t* elem_ptr = data + static_cast<size_t>(i) * static_cast<size_t>(stride);
                    if (is_nullable) {
                        write_nullable_inline(nl, elem_ptr, 1);
                    } else if (surr.get(elem_ti)) {
                        Dn2CppObject* box = dn2cpp_box_by_handle(elem_ti, elem_ptr);
                        int32_t child_id = assign_or_enqueue(box);
                        w.write_u8(kRecMemberReference);
                        w.write_i32(child_id);
                    } else {
                        int32_t inline_oid = next_inline_id--;
                        write_class_record(inline_oid, elem_cd, elem_ptr, false, 1);
                    }
                }
            } else {
                auto* elems = reinterpret_cast<Dn2CppObject* const*>(data);
                int32_t null_run = 0;
                for (int32_t i = 0; i < len; ++i) {
                    if (!elems[i]) {
                        ++null_run;
                    } else {
                        flush_nulls(null_run);
                        int32_t child_id = assign_or_enqueue(elems[i]);
                        w.write_u8(kRecMemberReference);
                        w.write_i32(child_id);
                    }
                }
                flush_nulls(null_run);
            }
            return;
        }

        // Multi-dimensional or non-zero-lower-bound array (Dn2CppMDArray).
        auto* md = static_cast<Dn2CppMDArray*>(arr_obj);
        bool has_offset = false;
        for (int32_t d = 0; d < md->rank; ++d) {
            if (md->lowerBounds[d] != 0) {
                has_offset = true;
                break;
            }
        }
        uint8_t kind = kArrRectangular;
        if (md->rank > 1) {
            kind = has_offset ? kArrRectangularOffset : kArrRectangular;
        } else if ((elem_ti->flags & DN2CPP_TF_ARRAY) != 0) {
            kind = has_offset ? kArrJaggedOffset : kArrJagged;
        } else {
            kind = has_offset ? kArrSingleOffset : kArrSingle;
        }

        TypeInfoWire etw = describe_type_for_wire(elem_ti, nullptr);
        if (etw.btype == kBinClass && !etw.asm_name.empty()) {
            ensure_library(etw.asm_name);
        }
        NrbfPrimitiveType ep = prim_from_ti(elem_ti);
        const RadicalClassDesc* elem_cd = (ep == kPrimNone && (elem_ti->flags & DN2CPP_TF_VALUETYPE) != 0)
            ? meta_index().find_by_ti(elem_ti)
            : nullptr;
        if (elem_cd) {
            std::unordered_set<const RadicalClassDesc*> vis;
            pre_emit_libraries_for_class(elem_cd, vis, 0);
        }

        w.write_u8(kRecBinaryArray);
        w.write_i32(oid);
        w.write_u8(kind);
        w.write_i32(md->rank);
        for (int32_t d = 0; d < md->rank; ++d) w.write_i32(md->lengths[d]);
        if (has_offset) {
            for (int32_t d = 0; d < md->rank; ++d) w.write_i32(md->lowerBounds[d]);
        }
        w.write_u8(static_cast<uint8_t>(etw.btype));
        write_additional_type_info(etw);

        int32_t total = dn2cpp_md_total_length(md);
        const auto* data = reinterpret_cast<const uint8_t*>(md->data);
        if (ep != kPrimNone) {
            int32_t stride = md->elemSize;
            for (int32_t i = 0; i < total; ++i) {
                w.write_prim_value(ep, data + static_cast<size_t>(i) * static_cast<size_t>(stride));
            }
        } else if ((elem_ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
            NullableLayout nl{};
            bool is_nullable = get_nullable_layout(elem_ti, &nl);
            if (!is_nullable && !elem_cd) {
                throw_serialization_error("Missing metadata for multi-dimensional value-type array element.");
            }
            int32_t stride = md->elemSize;
            for (int32_t i = 0; i < total; ++i) {
                const uint8_t* elem_ptr = data + static_cast<size_t>(i) * static_cast<size_t>(stride);
                if (is_nullable) {
                    write_nullable_inline(nl, elem_ptr, 1);
                } else if (surr.get(elem_ti)) {
                    Dn2CppObject* box = dn2cpp_box_by_handle(elem_ti, elem_ptr);
                    int32_t child_id = assign_or_enqueue(box);
                    w.write_u8(kRecMemberReference);
                    w.write_i32(child_id);
                } else {
                    int32_t inline_oid = next_inline_id--;
                    write_class_record(inline_oid, elem_cd, elem_ptr, false, 1);
                }
            }
        } else if (elem_ti == &dn2cpp_string_type) {
            auto* elems = reinterpret_cast<Dn2CppString* const*>(data);
            int32_t null_run = 0;
            for (int32_t i = 0; i < total; ++i) {
                if (!elems[i]) {
                    ++null_run;
                } else {
                    flush_nulls(null_run);
                    write_string_inline_or_ref(elems[i]);
                }
            }
            flush_nulls(null_run);
        } else if (elem_ti == &dn2cpp_object_type) {
            auto* elems = reinterpret_cast<Dn2CppObject* const*>(data);
            int32_t null_run = 0;
            for (int32_t i = 0; i < total; ++i) {
                if (!elems[i]) {
                    ++null_run;
                } else {
                    flush_nulls(null_run);
                    write_object_slot(elems[i], 1);
                }
            }
            flush_nulls(null_run);
        } else {
            auto* elems = reinterpret_cast<Dn2CppObject* const*>(data);
            int32_t null_run = 0;
            for (int32_t i = 0; i < total; ++i) {
                if (!elems[i]) {
                    ++null_run;
                } else {
                    flush_nulls(null_run);
                    int32_t child_id = assign_or_enqueue(elems[i]);
                    w.write_u8(kRecMemberReference);
                    w.write_i32(child_id);
                }
            }
            flush_nulls(null_run);
        }
    }

    void serialize(Dn2CppObject* graph) {
        if (!graph) {
            dn2cpp_throw_argument_null_param("graph");
        }
        int32_t root_id = alloc_id();
        roots.add(graph);
        obj_to_id[graph] = root_id;

        // Header: rootId, headerId (-1), majorVersion (1), minorVersion (0).
        w.write_u8(kRecSerializedStreamHeader);
        w.write_i32(root_id);
        w.write_i32(-1);
        w.write_i32(1);
        w.write_i32(0);

        work_queue.emplace_back(root_id, roots.add(graph));
        while (!work_queue.empty()) {
            auto [oid, ridx] = work_queue.front();
            work_queue.pop_front();
            Dn2CppObject* obj = roots.get(ridx);
            if (!obj || !obj->type) continue;
            if ((obj->type->flags & DN2CPP_TF_ARRAY) != 0) {
                write_array_record(oid, obj);
            } else if (obj->type == &dn2cpp_string_type) {
                auto* s = static_cast<Dn2CppString*>(obj);
                w.write_u8(kRecBinaryObjectString);
                w.write_i32(oid);
                w.write_lps(utf16_to_utf8(s->chars, s->length));
            } else if (NrbfPrimitiveType bp = prim_from_ti(obj->type); bp != kPrimNone) {
                write_boxed_primitive_root(oid, obj, bp);
            } else if (Dn2CppObject* surrogate = surr.get(obj->type)) {
                write_surrogate_class_record(oid, obj, surrogate, 0);
            } else if ((obj->type->flags & DN2CPP_TF_VALUETYPE) == 0 &&
                       type_implements(obj->type, "System.Runtime.Serialization.ISerializable")) {
                write_iserializable_class_record(oid, obj, 0);
            } else {
                const RadicalClassDesc* cd = meta_index().find_by_ti(obj->type);
                if (!cd) {
                    int32_t isz = obj->type->instanceSize;
                    if ((obj->type->flags & DN2CPP_TF_VALUETYPE) == 0 && isz > 0 &&
                        isz <= static_cast<int32_t>(sizeof(Dn2CppObject))) {
                        write_empty_class_record(oid, obj->type);
                        continue;
                    }
                    std::string asm_name;
                    std::string type_name = clr_name_of_ti(obj->type, &asm_name);
                    throw_serialization_error_str("Missing metadata for serialized object of type '" + type_name +
                                                  "' from '" + asm_name + "'.");
                }
                write_class_record(oid, cd, reinterpret_cast<const uint8_t*>(obj), true, 0);
            }
        }

        w.write_u8(kRecMessageEnd);
        w.flush();
        roots.keep_alive();
    }
};

// ---------------------------------------------------------------------------
// MS-NRBF Deserializer
// ---------------------------------------------------------------------------

struct NrbfMemberSpec {
    std::string name;
    NrbfBinaryType btype = kBinObject;
    NrbfPrimitiveType prim = kPrimNone;
    std::string class_name;
    int32_t library_id = 0;
};

struct NrbfClassMeta {
    std::string class_name;
    int32_t library_id = 0;
    std::vector<NrbfMemberSpec> members;
    const RadicalClassDesc* resolved_cd = nullptr;
    const Dn2CppTypeInfo* resolved_ti = nullptr;
    NrbfPrimitiveType primitive_wrapper = kPrimNone;
};

struct PendingFixup {
    int32_t owner_root_idx = -1;
    uint8_t* slot_ptr = nullptr;
    int32_t ref_id = 0;
    const Dn2CppTypeInfo* expected_ti = nullptr;
    bool unbox_to_value = false;
    bool info_job = false;
};

struct PendingUnboxFixup {
    int32_t oid = 0;
    uint8_t* dst = nullptr;
    const Dn2CppTypeInfo* target_ti = nullptr;
};

struct PendingInfoObject {
    int32_t oid = 0;
    const Dn2CppTypeInfo* ti = nullptr;
    std::shared_ptr<NrbfClassMeta> meta;
    Dn2CppObject* placeholder = nullptr;
    Dn2CppObject* surrogate = nullptr;  // null: ISerializable object
    std::vector<Dn2CppObject*> values;
};

struct NrbfDeserializer {
    GcRootPool roots;
    StreamReader r;
    int32_t root_id = 0;
    std::unordered_map<int32_t, std::string> libraries;
    std::unordered_map<int32_t, std::shared_ptr<NrbfClassMeta>> class_metas;
    std::unordered_map<int32_t, int32_t> id_to_root;
    std::vector<PendingFixup> fixups;
    std::vector<PendingUnboxFixup> unbox_fixups;
    std::vector<std::unique_ptr<PendingInfoObject>> pending_info;
    NrbfSurrogateContext surr;

    NrbfDeserializer(Dn2CppObject* stream, Dn2CppObject* formatter) : r(stream, roots) {
        surr.init(formatter, roots);
    }

    // dn2cpp mints one stateless singleton per EqualityComparer<T>.Default, named
    // "System.Collections.Generic.DefaultEqualityComparer<Arg>". It is not a CLR type
    // reflection can look up, so recover the singleton from the interface instance instead.
    Dn2CppObject* try_default_equality_comparer(const std::string& class_name) {
        static const char kPrefix[] = "System.Collections.Generic.DefaultEqualityComparer<";
        size_t plen = sizeof(kPrefix) - 1;
        if (class_name.size() <= plen + 1 || class_name.compare(0, plen, kPrefix) != 0 ||
            class_name.back() != '>') {
            return nullptr;
        }
        std::string arg = class_name.substr(plen, class_name.size() - plen - 1);
        const char* arg_asm[] = {"mscorlib", "System.Private.CoreLib"};
        const Dn2CppTypeInfo* generic_itf = nullptr;
        for (const char* a : arg_asm) {
            std::string iface = "System.Collections.Generic.IEqualityComparer`1[[" + arg + ", " + a + "]]";
            Dn2CppString* name = utf8_to_dn2cpp_string(iface.data(), iface.size());
            if (Dn2CppType* t = dn2cpp_type_get_by_name(name, 0)) {
                generic_itf = dn2cpp_type_info_or_null(t);
                if (generic_itf) break;
            }
        }
        if (!generic_itf) return nullptr;
        const Dn2CppTypeInfo* nongeneric = find_type_by_registry_name("System.Collections.IEqualityComparer");
        return dn2cpp_default_equality_comparer(nullptr, generic_itf, nongeneric);
    }

    const Dn2CppTypeInfo* resolve_named_type(const std::string& class_name, const std::string& asm_name) {
        const std::string asm_short = asm_name.empty() ? std::string("mscorlib") : asm_name;
        if (const RadicalClassDesc* cd = meta_index().find_by_name(class_name, asm_short)) {
            if (cd->ti) return cd->ti;
        }
        if (const Dn2CppTypeInfo* ti = meta_index().resolve_type_info(class_name, asm_short)) return ti;
        if (std::strchr(class_name.c_str(), '[') || std::strchr(class_name.c_str(), '`')) {
            Dn2CppString* ns = utf8_to_dn2cpp_string(class_name.data(), class_name.size());
            if (Dn2CppType* t = dn2cpp_type_get_by_name(ns, 0)) {
                return dn2cpp_type_info_or_null(t);
            }
        }
        return nullptr;
    }

    void register_object(int32_t oid, Dn2CppObject* obj) {
        if (oid != 0 && id_to_root.find(oid) != id_to_root.end()) {
            throw_serialization_error("Duplicate NRBF object ID.");
        }
        if (static_cast<int32_t>(id_to_root.size()) >= kMaxObjectCount) {
            throw_serialization_error("NRBF stream exceeds maximum object count.");
        }
        int32_t ridx = roots.add(obj);
        id_to_root[oid] = ridx;
    }

    std::shared_ptr<NrbfClassMeta> read_and_register_class_meta(bool has_lib_id, int32_t& out_oid) {
        auto meta = std::make_shared<NrbfClassMeta>(read_class_meta(has_lib_id, out_oid));
        if (out_oid != 0 && class_metas.find(out_oid) != class_metas.end()) {
            throw_serialization_error("Duplicate NRBF class metadata ID.");
        }
        class_metas.emplace(out_oid, meta);
        return meta;
    }

    std::string library_name_for(int32_t lib_id) const {
        if (lib_id == 0) return "mscorlib";
        auto it = libraries.find(lib_id);
        return (it != libraries.end()) ? it->second : std::string();
    }

    void read_member_type_info(int32_t count, std::vector<NrbfMemberSpec>& members) {
        for (int32_t i = 0; i < count; ++i) {
            uint8_t bt = r.read_u8();
            if (bt > kBinPrimitiveArray) {
                throw_serialization_error("Invalid BinaryTypeEnumeration in NRBF stream.");
            }
            members[i].btype = static_cast<NrbfBinaryType>(bt);
        }
        for (int32_t i = 0; i < count; ++i) {
            auto& m = members[i];
            if (m.btype == kBinPrimitive || m.btype == kBinPrimitiveArray) {
                m.prim = static_cast<NrbfPrimitiveType>(r.read_u8());
            } else if (m.btype == kBinSystemClass) {
                m.class_name = r.read_lps();
                m.library_id = 0;
            } else if (m.btype == kBinClass) {
                m.class_name = r.read_lps();
                m.library_id = r.read_i32();
            }
        }
    }

    NrbfClassMeta read_class_meta(bool has_lib_id, int32_t& out_oid) {
        NrbfClassMeta meta{};
        out_oid = r.read_i32();
        meta.class_name = r.read_lps();
        int32_t count = r.read_i32();
        if (count < 0 || count > kMaxMemberCount) {
            throw_serialization_error("Invalid member count in NRBF class header.");
        }
        meta.members.resize(static_cast<size_t>(count));
        for (int32_t i = 0; i < count; ++i) {
            meta.members[i].name = r.read_lps();
        }
        read_member_type_info(count, meta.members);
        if (has_lib_id) {
            meta.library_id = r.read_i32();
        }
        std::string lib = library_name_for(meta.library_id);
        if (meta.library_id == 0 || is_corelib_asm_name(normalize_short_asm(lib).c_str())) {
            meta.primitive_wrapper = prim_from_clr_name(meta.class_name);
        }
        if (meta.primitive_wrapper == kPrimNone) {
            meta.resolved_cd = meta_index().find_by_name(meta.class_name, lib);
            if (meta.resolved_cd && meta.resolved_cd->ti) {
                meta.resolved_ti = meta.resolved_cd->ti;
            } else {
                meta.resolved_ti = resolve_named_type(meta.class_name, lib);
            }
        } else {
            meta.resolved_ti = ti_from_prim(meta.primitive_wrapper);
        }
        return meta;
    }

    static bool owner_matches_prefix(const RadicalClassDesc* cur, const std::string& wanted_owner) {
        if (!cur || wanted_owner.empty()) return true;
        if (cur->clr_full_name && wanted_owner == cur->clr_full_name) return true;
        if (cur->full_name) {
            std::string fn = cur->full_name;
            for (char& ch : fn) {
                if (ch == '/') ch = '+';
            }
            if (wanted_owner == fn) return true;
        }
        return cur->name && wanted_owner == cur->name;
    }

    static const RadicalFieldDesc* match_field(const RadicalClassDesc* cd, const std::string& wire_name,
                                               const std::unordered_set<const RadicalFieldDesc*>& assigned,
                                               const RadicalClassDesc** out_owner) {
        // Handle "BaseClassName+fieldName" and "Namespace.BaseClassName+fieldName" disambiguated
        // base-class member names while preserving strict owner identity:
        // - Bare names (Pass 1) match own fields of cd or non-private inherited fields (first unassigned).
        // - Qualified "Owner+field" (Pass 2) locates Owner in the hierarchy first:
        //     * if Owner declares `field`, return it iff unassigned (otherwise return nullptr so
        //       redundant Pass-2 entries NEVER leak into another ancestor's hidden private field);
        //     * otherwise search Owner's ancestors for non-private fields named `field` (matching
        //       Owner.GetFields(Instance | NonPublic)), returning the first match iff unassigned.
        size_t plus = wire_name.rfind('+');
        std::string wanted_owner;
        std::string wanted_field = wire_name;
        if (plus != std::string::npos) {
            wanted_owner = wire_name.substr(0, plus);
            wanted_field = wire_name.substr(plus + 1);
        }

        auto is_serializable_field = [](const RadicalFieldDesc* f) {
            return (f->flags & (kFieldAttrStatic | kFieldAttrLiteral | kFieldAttrNotSerialized)) == 0 &&
                   f->offset != kRadicalInvalidFieldOffset;
        };

        if (wanted_owner.empty()) {
            const RadicalClassDesc* cur = cd;
            int depth = 0;
            while (cur && depth < 64) {
                ++depth;
                if (cur->ti == &dn2cpp_object_type) break;
                for (uint32_t i = 0; i < cur->field_count; ++i) {
                    const RadicalFieldDesc* f = &cur->fields[i];
                    if (!is_serializable_field(f)) continue;
                    if (cur != cd && (f->flags & kFieldAttrAccessMask) == kFieldAttrPrivate) continue;
                    if (f->name && wanted_field == f->name && assigned.count(f) == 0) {
                        if (out_owner) *out_owner = cur;
                        return f;
                    }
                }
                cur = cur->parent_ti ? meta_index().find_by_ti(cur->parent_ti) : nullptr;
            }
            if (out_owner) *out_owner = nullptr;
            return nullptr;
        }

        const RadicalClassDesc* cur = cd;
        int depth = 0;
        while (cur && depth < 64) {
            ++depth;
            if (cur->ti == &dn2cpp_object_type) break;
            if (owner_matches_prefix(cur, wanted_owner)) {
                // 1) Check fields declared directly on Owner (including private).
                for (uint32_t i = 0; i < cur->field_count; ++i) {
                    const RadicalFieldDesc* f = &cur->fields[i];
                    if (!is_serializable_field(f)) continue;
                    if (f->name && wanted_field == f->name) {
                        if (assigned.count(f) != 0) {
                            if (out_owner) *out_owner = nullptr;
                            return nullptr;
                        }
                        if (out_owner) *out_owner = cur;
                        return f;
                    }
                }
                // 2) Check non-private fields inherited by Owner from its ancestors.
                const RadicalClassDesc* anc = cur->parent_ti ? meta_index().find_by_ti(cur->parent_ti) : nullptr;
                int adepth = depth;
                while (anc && adepth < 64) {
                    ++adepth;
                    if (anc->ti == &dn2cpp_object_type) break;
                    for (uint32_t i = 0; i < anc->field_count; ++i) {
                        const RadicalFieldDesc* f = &anc->fields[i];
                        if (!is_serializable_field(f)) continue;
                        if ((f->flags & kFieldAttrAccessMask) == kFieldAttrPrivate) continue;
                        if (f->name && wanted_field == f->name) {
                            if (assigned.count(f) != 0) {
                                if (out_owner) *out_owner = nullptr;
                                return nullptr;
                            }
                            if (out_owner) *out_owner = anc;
                            return f;
                        }
                    }
                    anc = anc->parent_ti ? meta_index().find_by_ti(anc->parent_ti) : nullptr;
                }
                if (out_owner) *out_owner = nullptr;
                return nullptr;
            }
            cur = cur->parent_ti ? meta_index().find_by_ti(cur->parent_ti) : nullptr;
        }
        if (out_owner) *out_owner = nullptr;
        return nullptr;
    }

    static void store_unboxed_value(const Dn2CppTypeInfo* target_ti, uint8_t* dst, Dn2CppObject* box) {
        if (!target_ti) {
            throw_serialization_error("Missing target type metadata while unboxing NRBF value-type.");
        }
        NullableLayout nl{};
        if (get_nullable_layout(target_ti, &nl)) {
            if (!box) {
                int32_t sz = packed_elem_size(target_ti);
                if (sz > 0) std::memset(dst, 0, static_cast<size_t>(sz));
                return;
            }
            if (box->type == target_ti) {
                int32_t sz = packed_elem_size(target_ti);
                if (sz > 0) {
                    dn2cpp_gc_write_barrier(dst);
                    std::memcpy(dst, reinterpret_cast<const uint8_t*>(box) + sizeof(Dn2CppObject),
                                static_cast<size_t>(sz));
                }
                return;
            }
            if (box->type == nl.value_ti) {
                store_unboxed_value(nl.value_ti, dst + nl.value_off, box);
                uint8_t one = 1u;
                std::memcpy(dst + nl.has_value_off, &one, 1);
                return;
            }
            throw_serialization_error("Type mismatch while unboxing into NRBF Nullable<T>.");
        }
        if (!box) {
            throw_serialization_error("Cannot unbox null into NRBF value-type slot.");
        }
        if (box->type != target_ti) {
            throw_serialization_error("Type mismatch while unboxing NRBF value-type.");
        }
        NrbfPrimitiveType p = prim_from_ti(target_ti);
        if (p == kPrimNone && (target_ti->flags & DN2CPP_TF_ENUM) != 0) {
            const Dn2CppTypeInfo* u = target_ti->enum_underlying() ? target_ti->enum_underlying() : &dn2cpp_int32_type;
            p = prim_from_ti(u);
        }
        if (p != kPrimNone) {
            uint8_t raw[16] = {};
            read_boxed_primitive(box, p, raw);
            std::memcpy(dst, raw, static_cast<size_t>(prim_storage_size(p)));
            return;
        }
        if ((target_ti->flags & DN2CPP_TF_VALUETYPE) == 0) {
            throw_serialization_error("Target slot is not a value type.");
        }
        int32_t sz = packed_elem_size(target_ti);
        if (sz > 0) {
            dn2cpp_gc_write_barrier(dst);
            std::memcpy(dst, reinterpret_cast<const uint8_t*>(box) + sizeof(Dn2CppObject), static_cast<size_t>(sz));
        }
    }

    Dn2CppObject* read_primitive_wrapper_object(int32_t oid, const NrbfClassMeta& meta, int depth) {
        NrbfPrimitiveType p = meta.primitive_wrapper;
        uint8_t raw[16] = {};
        int32_t dec_flags = 0, dec_hi = 0, dec_lo = 0, dec_mid = 0;
        int64_t dt_ticks = 0;
        uint64_t dt_data = 0;
        bool has_dt_data = false;

        for (const auto& m : meta.members) {
            if (m.btype != kBinPrimitive) {
                skip_record_value(depth + 1);
                continue;
            }
            if (p == kPrimDecimal) {
                int32_t v = 0;
                if (m.prim == kPrimInt32) r.read_prim_raw(kPrimInt32, &v);
                else r.skip_prim(m.prim);
                if (m.name == "flags") dec_flags = v;
                else if (m.name == "hi") dec_hi = v;
                else if (m.name == "lo") dec_lo = v;
                else if (m.name == "mid") dec_mid = v;
            } else if (p == kPrimDateTime) {
                if (m.name == "dateData" && m.prim == kPrimUInt64) {
                    r.read_prim_raw(kPrimUInt64, &dt_data);
                    has_dt_data = true;
                } else if (m.name == "ticks" && m.prim == kPrimInt64) {
                    r.read_prim_raw(kPrimInt64, &dt_ticks);
                } else {
                    r.skip_prim(m.prim);
                }
            } else if (p == kPrimTimeSpan && m.prim == kPrimInt64) {
                r.read_prim_raw(kPrimInt64, raw);
            } else if (m.prim == p) {
                r.read_prim_raw(p, raw);
            } else {
                r.skip_prim(m.prim);
            }
        }

        if (p == kPrimDecimal) {
            Dn2CppDecimal dec = dn2cpp_decimal_from_parts(dec_lo, dec_mid, dec_hi, (dec_flags < 0) ? 1 : 0,
                                                          (dec_flags >> 16) & 0xFF);
            std::memcpy(raw, &dec, sizeof(dec));
        } else if (p == kPrimDateTime) {
            Dn2CppDateTime dt{has_dt_data ? static_cast<int64_t>(dt_data) : dt_ticks};
            std::memcpy(raw, &dt, sizeof(dt));
        }

        const Dn2CppTypeInfo* ti = ti_from_prim(p);
        Dn2CppObject* box = dn2cpp_array_box_element(ti, raw, prim_storage_size(p), false);
        register_object(oid, box);
        return box;
    }

    const Dn2CppTypeInfo* member_type_for_spec(const NrbfMemberSpec& m) {
        switch (m.btype) {
            case kBinPrimitive:
                return ti_from_prim(m.prim);
            case kBinString:
                return &dn2cpp_string_type;
            case kBinObject:
                return &dn2cpp_object_type;
            case kBinSystemClass:
                return resolve_named_type(m.class_name, "mscorlib");
            case kBinClass:
                return resolve_named_type(m.class_name, library_name_for(m.library_id));
            case kBinObjectArray:
                return dn2cpp_array_ti(&dn2cpp_object_type, 1, false);
            case kBinStringArray:
                return dn2cpp_array_ti(&dn2cpp_string_type, 1, false);
            case kBinPrimitiveArray: {
                const Dn2CppTypeInfo* elem = ti_from_prim(m.prim);
                return elem ? dn2cpp_array_ti(elem, 1, false) : nullptr;
            }
            default:
                return nullptr;
        }
    }

    void read_member_value_into_slot(const NrbfMemberSpec& m, Dn2CppObject** slot, int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF stream exceeds maximum recursion depth.");
        }
        if (m.btype == kBinPrimitive) {
            uint8_t raw[16] = {};
            r.read_prim_raw(m.prim, raw);
            const Dn2CppTypeInfo* pti = ti_from_prim(m.prim);
            if (!pti) throw_serialization_error("Invalid primitive member type in SerializationInfo data.");
            Dn2CppObject* box = dn2cpp_array_box_element(pti, raw, prim_storage_size(m.prim), false);
            *slot = box;
            if (box) roots.add(box);
            return;
        }
        uint8_t rt = r.read_u8();
        while (rt == kRecBinaryLibrary) {
            int32_t lib_id = r.read_i32();
            libraries[lib_id] = r.read_lps();
            rt = r.read_u8();
        }
        if (rt == kRecObjectNull) {
            *slot = nullptr;
            return;
        }
        if (rt == kRecMemberReference) {
            int32_t ref_id = r.read_i32();
            fixups.push_back(PendingFixup{-1, reinterpret_cast<uint8_t*>(slot), ref_id, nullptr, false, true});
            return;
        }
        Dn2CppObject* value = read_record_after_tag(rt, depth + 1, false);
        *slot = value;
        if (value) roots.add(value);
    }

    // Sized value slots are allocated before reading so MemberReference fixups can target them
    // without being invalidated by vector growth; construction is deferred until every record
    // (including forward-referenced children) has been read.
    Dn2CppObject* begin_info_object(const std::shared_ptr<NrbfClassMeta>& meta_sp, int32_t oid,
                                    Dn2CppObject* surrogate, int depth) {
        const Dn2CppTypeInfo* ti = meta_sp->resolved_ti;
        if (!ti) {
            throw_serialization_error_str("Unable to resolve serialization type '" + meta_sp->class_name + "'.");
        }
        Dn2CppObject* placeholder = nullptr;
        if (surrogate && (ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
            size_t payload = ti->instanceSize > 0 ? static_cast<size_t>(ti->instanceSize) : 1u;
            std::vector<uint8_t> raw(payload, 0);
            placeholder = dn2cpp_box_by_handle(ti, raw.data());
        } else {
            size_t inst_sz = ti->instanceSize > 0 ? static_cast<size_t>(ti->instanceSize) : sizeof(Dn2CppObject);
            if (inst_sz < sizeof(Dn2CppObject)) inst_sz = sizeof(Dn2CppObject);
            placeholder = static_cast<Dn2CppObject*>(dn2cpp_alloc(inst_sz));
            placeholder->type = ti;
        }

        auto job = std::make_unique<PendingInfoObject>();
        PendingInfoObject* raw = job.get();
        raw->oid = oid;
        raw->ti = ti;
        raw->meta = meta_sp;
        raw->placeholder = placeholder;
        raw->surrogate = surrogate;
        raw->values.assign(meta_sp->members.size(), nullptr);
        pending_info.push_back(std::move(job));
        register_object(oid, placeholder);
        for (size_t i = 0; i < meta_sp->members.size(); ++i) {
            read_member_value_into_slot(meta_sp->members[i], &raw->values[i], depth + 1);
        }
        return placeholder;
    }

    void complete_info_object(PendingInfoObject& job) {
        const Dn2CppTypeInfo* ti = job.ti;
        Dn2CppObject* info = surr.new_serialization_info(ti);
        roots.add(info);
        Dn2CppMethodInfo add{};
        if (!find_reflection_method(info->type, "AddValue", 3, &add)) {
            throw_serialization_error("SerializationInfo.AddValue has no compiled body in this build.");
        }
        for (size_t i = 0; i < job.meta->members.size(); ++i) {
            const NrbfMemberSpec& m = job.meta->members[i];
            const Dn2CppTypeInfo* mti = member_type_for_spec(m);
            if (!mti) {
                throw_serialization_error_str("Unable to resolve SerializationInfo member type '" + m.class_name + "'.");
            }
            Dn2CppString* name_s = utf8_to_dn2cpp_string(m.name.data(), m.name.size());
            Dn2CppObject* args[3];
            args[0] = reinterpret_cast<Dn2CppObject*>(name_s);
            args[1] = job.values[i];
            args[2] = reinterpret_cast<Dn2CppObject*>(dn2cpp_get_type_from_handle(mti));
            reflection_invoke(&add, info, args, nullptr);
        }

        if (job.surrogate) {
            Dn2CppMethodInfo sod{};
            if (!find_reflection_method(job.surrogate->type, "SetObjectData", 4, &sod)) {
                throw_serialization_error("ISerializationSurrogate.SetObjectData has no compiled body in this build.");
            }
            Dn2CppObject* args[4] = {job.placeholder, info, surr.context_box, surr.selector};
            Dn2CppObject* replacement = reflection_invoke(&sod, job.surrogate, args, nullptr);
            Dn2CppObject* result = replacement ? replacement : job.placeholder;
            if (result != job.placeholder) {
                id_to_root[job.oid] = roots.add(result);
            }
            return;
        }

        const Dn2CppTypeInfo* siti =
            find_type_by_registry_name("System.Runtime.Serialization.SerializationInfo");
        const Dn2CppTypeInfo* scti =
            surr.context_box ? surr.context_box->type
                             : find_type_by_registry_name("System.Runtime.Serialization.StreamingContext");
        Dn2CppMethodInfo ctor{};
        if (!find_reflection_ctor(ti, 2, siti, scti, &ctor) &&
            !find_reflection_method(ti, ".ctor", 2, &ctor)) {
            throw_serialization_error_str("ISerializable constructor has no compiled body for type '" +
                                          clr_name_of_ti(ti, nullptr) + "'.");
        }
        Dn2CppObject* cargs[2] = {info, surr.context_box};
        reflection_invoke(&ctor, job.placeholder, cargs, nullptr);

        if (type_implements(ti, "System.Runtime.Serialization.IDeserializationCallback")) {
            Dn2CppMethodInfo od{};
            if (!find_reflection_method(ti, "OnDeserialization", 1, &od)) {
                throw_serialization_error_str("IDeserializationCallback.OnDeserialization has no compiled body for type '" +
                                              clr_name_of_ti(ti, nullptr) + "'.");
            }
            Dn2CppObject* oargs[1] = {nullptr};
            reflection_invoke(&od, job.placeholder, oargs, nullptr);
        }
    }

    void read_class_members_into(const NrbfClassMeta& meta, const RadicalClassDesc* cd, uint8_t* data_ptr,
                                 bool is_boxed, int32_t owner_root_idx, int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF object graph exceeds maximum recursion depth.");
        }
        std::unordered_set<const RadicalFieldDesc*> assigned;
        for (const auto& m : meta.members) {
            const RadicalClassDesc* fowner = nullptr;
            const RadicalFieldDesc* fd = cd ? match_field(cd, m.name, assigned, &fowner) : nullptr;
            if (!fd) {
                // Version-tolerant: skip extra/unknown fields cleanly.
                if (m.btype == kBinPrimitive) {
                    r.skip_prim(m.prim);
                } else {
                    skip_record_value(depth + 1);
                }
                continue;
            }
            assigned.insert(fd);

            if (!is_boxed && cd->is_valuetype && fd->offset < sizeof(Dn2CppObject)) {
                throw_serialization_error("Invalid value-type field offset during NRBF deserialization.");
            }
            size_t rel_off = (!is_boxed && cd->is_valuetype) ? (fd->offset - sizeof(Dn2CppObject)) : fd->offset;
            uint8_t* field_ptr = data_ptr + rel_off;
            const Dn2CppTypeInfo* field_ti = resolve_td_ti(fd->type);
            NrbfPrimitiveType fprim = field_ti ? prim_from_ti(field_ti)
                                               : (fd->type ? prim_from_type_enum(fd->type->type_enum) : kPrimNone);

            if (m.btype == kBinPrimitive) {
                uint8_t raw[16] = {};
                r.read_prim_raw(m.prim, raw);
                if (fprim == m.prim) {
                    std::memcpy(field_ptr, raw, static_cast<size_t>(prim_storage_size(fprim)));
                } else if (field_ti == &dn2cpp_object_type) {
                    Dn2CppObject* box = dn2cpp_array_box_element(ti_from_prim(m.prim), raw, prim_storage_size(m.prim),
                                                                 false);
                    dn2cpp_gc_write_barrier(field_ptr);
                    std::memcpy(field_ptr, &box, sizeof(box));
                } else if (field_ti && (field_ti->flags & DN2CPP_TF_ENUM) != 0) {
                    const RadicalClassDesc* ecd = meta_index().find_by_ti(field_ti);
                    if (ecd && enum_underlying_prim(ecd) == m.prim) {
                        std::memcpy(field_ptr, raw, static_cast<size_t>(prim_storage_size(m.prim)));
                    }
                }
                continue;
            }

            // Non-primitive member: read a single member record.
            if (field_ti && (field_ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
                read_value_record_into(field_ti, field_ptr, owner_root_idx, depth + 1);
            } else {
                read_ref_record_into(field_ti, field_ptr, owner_root_idx, depth + 1);
            }
        }
    }

    // Reads a single inline record into a value-type destination slot (struct or enum).
    void read_value_record_into(const Dn2CppTypeInfo* target_ti, uint8_t* dst, int32_t owner_root_idx, int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF stream exceeds maximum recursion depth.");
        }
        uint8_t rt = r.read_u8();
        while (rt == kRecBinaryLibrary) {
            int32_t lib_id = r.read_i32();
            libraries[lib_id] = r.read_lps();
            rt = r.read_u8();
        }
        if (rt == kRecObjectNull) {
            NullableLayout nl{};
            if (get_nullable_layout(target_ti, &nl)) {
                int32_t sz = packed_elem_size(target_ti);
                if (sz > 0) std::memset(dst, 0, static_cast<size_t>(sz));
            }
            return;
        }
        if (rt == kRecMemberReference) {
            int32_t ref_id = r.read_i32();
            fixups.push_back(PendingFixup{owner_root_idx, dst, ref_id, target_ti, true});
            return;
        }
        if (rt == kRecMemberPrimitiveTyped) {
            Dn2CppObject* box = read_record_after_tag(rt, depth + 1, false);
            store_unboxed_value(target_ti, dst, box);
            return;
        }
        if (rt == kRecClassWithMembersAndTypes || rt == kRecSystemClassWithMembersAndTypes || rt == kRecClassWithId) {
            int32_t oid = 0;
            std::shared_ptr<NrbfClassMeta> meta_sp;
            if (rt == kRecClassWithId) {
                oid = r.read_i32();
                int32_t meta_id = r.read_i32();
                auto it = class_metas.find(meta_id);
                if (it == class_metas.end()) {
                    throw_serialization_error("NRBF ClassWithId references unknown metadata id.");
                }
                meta_sp = it->second;
            } else {
                meta_sp = read_and_register_class_meta(rt == kRecClassWithMembersAndTypes, oid);
            }

            if (meta_sp->primitive_wrapper != kPrimNone) {
                Dn2CppObject* box = read_primitive_wrapper_object(oid, *meta_sp, depth + 1);
                store_unboxed_value(target_ti, dst, box);
                return;
            }
            if (meta_sp->resolved_ti) {
                if (Dn2CppObject* surrogate = surr.get(meta_sp->resolved_ti)) {
                    begin_info_object(meta_sp, oid, surrogate, depth + 1);
                    unbox_fixups.push_back(PendingUnboxFixup{oid, dst, target_ti});
                    return;
                }
            }

            NullableLayout nl{};
            bool target_is_nullable = get_nullable_layout(target_ti, &nl);
            const RadicalClassDesc* cd = meta_sp->resolved_cd;
            uint8_t* write_dst = dst;
            bool mark_nullable_has_value = false;
            if (target_is_nullable && cd && cd->ti == nl.value_ti && cd->is_valuetype) {
                write_dst = dst + nl.value_off;
                mark_nullable_has_value = true;
            } else if (!cd || !target_ti || cd->ti != target_ti || !cd->is_valuetype) {
                throw_serialization_error("Type mismatch in NRBF inline value-type record.");
            }
            if (cd->cctor_ensure) {
                cd->cctor_ensure();
            }

            if (cd->is_enum) {
                NrbfPrimitiveType up = enum_underlying_prim(cd);
                uint8_t raw[16] = {};
                bool got = false;
                for (const auto& m : meta_sp->members) {
                    if (m.btype == kBinPrimitive && m.name == "value__") {
                        if (m.prim != up) {
                            throw_serialization_error("Enum underlying type mismatch in NRBF stream.");
                        }
                        r.read_prim_raw(m.prim, raw);
                        std::memcpy(write_dst, raw, static_cast<size_t>(prim_storage_size(up)));
                        got = true;
                    } else if (m.btype == kBinPrimitive) {
                        r.skip_prim(m.prim);
                    } else {
                        skip_record_value(depth + 1);
                    }
                }
                if (mark_nullable_has_value) {
                    uint8_t one = 1u;
                    std::memcpy(dst + nl.has_value_off, &one, 1);
                }
                if (got && oid > 0) {
                    Dn2CppObject* box = dn2cpp_array_box_element(cd->ti, write_dst, prim_storage_size(up), false);
                    register_object(oid, box);
                }
                return;
            }

            read_class_members_into(*meta_sp, cd, write_dst, false, owner_root_idx, depth + 1);
            if (mark_nullable_has_value) {
                uint8_t one = 1u;
                std::memcpy(dst + nl.has_value_off, &one, 1);
            }
            if (oid > 0 && cd->ti) {
                Dn2CppObject* box = dn2cpp_array_box_element(cd->ti, write_dst, packed_elem_size(cd->ti), false);
                register_object(oid, box);
            }
            return;
        }
        throw_serialization_error("Unexpected NRBF record for value-type field.");
    }

    // Reads a single inline record into a reference slot (object/string/class/array).
    void read_ref_record_into(const Dn2CppTypeInfo* expected_ti, uint8_t* dst, int32_t owner_root_idx, int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF stream exceeds maximum recursion depth.");
        }
        uint8_t rt = r.read_u8();
        while (rt == kRecBinaryLibrary) {
            int32_t lib_id = r.read_i32();
            libraries[lib_id] = r.read_lps();
            rt = r.read_u8();
        }
        if (rt == kRecObjectNull) {
            Dn2CppObject* nul = nullptr;
            std::memcpy(dst, &nul, sizeof(nul));
            return;
        }
        if (rt == kRecMemberReference) {
            int32_t ref_id = r.read_i32();
            fixups.push_back(PendingFixup{owner_root_idx, dst, ref_id, expected_ti, false});
            return;
        }
        Dn2CppObject* obj = read_record_after_tag(rt, depth + 1, false);
        if (obj && expected_ti && expected_ti != &dn2cpp_object_type &&
            !dn2cpp_typeinfo_assignable(obj->type, expected_ti)) {
            throw_serialization_error("Type mismatch while reading NRBF reference.");
        }
        dn2cpp_gc_write_barrier(dst);
        std::memcpy(dst, &obj, sizeof(obj));
    }

    void skip_record_value(int depth) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF stream exceeds maximum recursion depth.");
        }
        uint8_t rt = r.read_u8();
        while (rt == kRecBinaryLibrary) {
            int32_t lib_id = r.read_i32();
            libraries[lib_id] = r.read_lps();
            rt = r.read_u8();
        }
        if (rt == kRecObjectNull) return;
        if (rt == kRecMemberReference) {
            (void)r.read_i32();
            return;
        }
        (void)read_record_after_tag(rt, depth + 1, true);
    }

    Dn2CppObject* read_class_object(uint8_t rt, int depth, bool allow_unresolved) {
        int32_t oid = 0;
        std::shared_ptr<NrbfClassMeta> meta_sp;
        if (rt == kRecClassWithId) {
            oid = r.read_i32();
            int32_t meta_id = r.read_i32();
            auto it = class_metas.find(meta_id);
            if (it == class_metas.end()) {
                throw_serialization_error("NRBF ClassWithId references unknown metadata id.");
            }
            meta_sp = it->second;
        } else {
            meta_sp = read_and_register_class_meta(rt == kRecClassWithMembersAndTypes, oid);
        }

        if (meta_sp->primitive_wrapper != kPrimNone) {
            return read_primitive_wrapper_object(oid, *meta_sp, depth);
        }
        if (meta_sp->resolved_ti) {
            if (Dn2CppObject* surrogate = surr.get(meta_sp->resolved_ti)) {
                return begin_info_object(meta_sp, oid, surrogate, depth);
            }
            if ((meta_sp->resolved_ti->flags & DN2CPP_TF_VALUETYPE) == 0 &&
                type_implements(meta_sp->resolved_ti, "System.Runtime.Serialization.ISerializable")) {
                return begin_info_object(meta_sp, oid, nullptr, depth);
            }
        }

        const RadicalClassDesc* cd = meta_sp->resolved_cd;
        if (!cd) {
            if (!allow_unresolved) {
                const Dn2CppTypeInfo* ti = meta_sp->resolved_ti;
                if (meta_sp->members.empty()) {
                    if (Dn2CppObject* eq = try_default_equality_comparer(meta_sp->class_name)) {
                        register_object(oid, eq);
                        return eq;
                    }
                    if (ti && (ti->flags & DN2CPP_TF_VALUETYPE) == 0) {
                        int32_t isz = ti->instanceSize;
                        if (isz < static_cast<int32_t>(sizeof(Dn2CppObject))) {
                            isz = static_cast<int32_t>(sizeof(Dn2CppObject));
                        }
                        auto* obj = static_cast<Dn2CppObject*>(dn2cpp_alloc(static_cast<size_t>(isz)));
                        obj->type = ti;
                        register_object(oid, obj);
                        return obj;
                    }
                }
                throw_serialization_error_str("Unable to resolve serialized type '" + meta_sp->class_name + "'.");
            }
            read_class_members_into(*meta_sp, nullptr, nullptr, false, -1, depth + 1);
            return nullptr;
        }

        // TypeAttributes.Interface (0x0020) | TypeAttributes.Abstract (0x0080)
        if ((cd->il_flags & (0x0020u | 0x0080u)) != 0) {
            throw_serialization_error_str("Cannot instantiate abstract or interface type '" + meta_sp->class_name + "'.");
        }
        if (cd->cctor_ensure) {
            cd->cctor_ensure();
        }

        if (cd->is_enum) {
            NrbfPrimitiveType up = enum_underlying_prim(cd);
            uint8_t raw[16] = {};
            for (const auto& m : meta_sp->members) {
                if (m.btype == kBinPrimitive && m.name == "value__") {
                    if (m.prim != up) {
                        throw_serialization_error("Enum underlying type mismatch in NRBF stream.");
                    }
                    r.read_prim_raw(m.prim, raw);
                } else if (m.btype == kBinPrimitive) {
                    r.skip_prim(m.prim);
                } else {
                    skip_record_value(depth + 1);
                }
            }
            Dn2CppObject* box = dn2cpp_array_box_element(cd->ti, raw, prim_storage_size(up), false);
            register_object(oid, box);
            return box;
        }

        size_t inst_sz = static_cast<size_t>(cd->instance_size);
        if (inst_sz < sizeof(Dn2CppObject)) inst_sz = sizeof(Dn2CppObject);
        auto* obj = static_cast<Dn2CppObject*>(dn2cpp_alloc(inst_sz));
        obj->type = cd->ti;
        register_object(oid, obj);
        int32_t owner_ridx = id_to_root[oid];
        read_class_members_into(*meta_sp, cd, reinterpret_cast<uint8_t*>(obj), true, owner_ridx, depth + 1);
        return obj;
    }

    void read_ref_array_elements(Dn2CppObject** elems, int32_t total, const Dn2CppTypeInfo* elem_ti,
                                 int32_t arr_root_idx, int depth) {
        int32_t idx = 0;
        while (idx < total) {
            uint8_t rt = r.read_u8();
            while (rt == kRecBinaryLibrary) {
                int32_t lib_id = r.read_i32();
                libraries[lib_id] = r.read_lps();
                rt = r.read_u8();
            }
            if (rt == kRecObjectNull) {
                elems[idx++] = nullptr;
            } else if (rt == kRecObjectNullMultiple256) {
                uint8_t cnt = r.read_u8();
                if (cnt == 0 || cnt > total - idx) {
                    throw_serialization_error("ObjectNullMultiple256 exceeds array bounds.");
                }
                for (uint8_t k = 0; k < cnt; ++k) elems[idx++] = nullptr;
            } else if (rt == kRecObjectNullMultiple) {
                int32_t cnt = r.read_i32();
                if (cnt <= 0 || cnt > total - idx) {
                    throw_serialization_error("ObjectNullMultiple exceeds array bounds.");
                }
                for (int32_t k = 0; k < cnt; ++k) elems[idx++] = nullptr;
            } else if (rt == kRecMemberReference) {
                int32_t ref_id = r.read_i32();
                fixups.push_back(
                    PendingFixup{arr_root_idx, reinterpret_cast<uint8_t*>(&elems[idx]), ref_id, elem_ti, false});
                ++idx;
            } else {
                Dn2CppObject* item = read_record_after_tag(rt, depth + 1, false);
                if (item && elem_ti && elem_ti != &dn2cpp_object_type &&
                    !dn2cpp_typeinfo_assignable(item->type, elem_ti)) {
                    throw_serialization_error("Type mismatch while reading NRBF array element.");
                }
                dn2cpp_gc_write_barrier(&elems[idx]);
                elems[idx] = item;
                ++idx;
            }
        }
    }

    Dn2CppObject* read_binary_array(int depth, bool allow_unresolved) {
        int32_t oid = r.read_i32();
        uint8_t kind = r.read_u8();
        if (kind > kArrRectangularOffset) {
            throw_serialization_error("Invalid BinaryArrayTypeEnumeration in NRBF stream.");
        }
        int32_t rank = r.read_i32();
        if (rank < 1 || rank > kMaxArrayRank) {
            throw_serialization_error("Invalid array rank in NRBF BinaryArray.");
        }
        int32_t lengths[kMaxArrayRank] = {};
        int32_t lower_bounds[kMaxArrayRank] = {};
        bool has_offsets = (kind == kArrSingleOffset || kind == kArrJaggedOffset || kind == kArrRectangularOffset);
        bool any_nonzero_offset = false;
        int64_t total64 = 1;
        for (int32_t d = 0; d < rank; ++d) {
            lengths[d] = r.read_i32();
            if (lengths[d] < 0) {
                throw_serialization_error("Negative array dimension in NRBF BinaryArray.");
            }
            if (total64 > 0 && lengths[d] > kMaxArrayElements / total64) {
                throw_serialization_error("Array size exceeds maximum NRBF element limit.");
            }
            total64 *= lengths[d];
        }
        if (has_offsets) {
            for (int32_t d = 0; d < rank; ++d) {
                lower_bounds[d] = r.read_i32();
                if (lower_bounds[d] != 0) any_nonzero_offset = true;
            }
        }

        uint8_t bt_raw = r.read_u8();
        if (bt_raw > kBinPrimitiveArray) {
            throw_serialization_error("Invalid element BinaryTypeEnumeration in NRBF BinaryArray.");
        }
        auto bt = static_cast<NrbfBinaryType>(bt_raw);
        NrbfPrimitiveType prim = kPrimNone;
        std::string cls_name;
        int32_t lib_id = 0;
        const Dn2CppTypeInfo* elem_ti = nullptr;

        switch (bt) {
            case kBinPrimitive:
                prim = static_cast<NrbfPrimitiveType>(r.read_u8());
                elem_ti = ti_from_prim(prim);
                break;
            case kBinString:
                elem_ti = &dn2cpp_string_type;
                break;
            case kBinObject:
                elem_ti = &dn2cpp_object_type;
                break;
            case kBinSystemClass:
                cls_name = r.read_lps();
                elem_ti = meta_index().resolve_type_info(cls_name, "mscorlib");
                break;
            case kBinClass:
                cls_name = r.read_lps();
                lib_id = r.read_i32();
                elem_ti = meta_index().resolve_type_info(cls_name, library_name_for(lib_id));
                break;
            case kBinObjectArray:
                elem_ti = dn2cpp_array_ti(&dn2cpp_object_type, 1, false);
                break;
            case kBinStringArray:
                elem_ti = dn2cpp_array_ti(&dn2cpp_string_type, 1, false);
                break;
            case kBinPrimitiveArray: {
                NrbfPrimitiveType ep = static_cast<NrbfPrimitiveType>(r.read_u8());
                const Dn2CppTypeInfo* inner_ti = ti_from_prim(ep);
                elem_ti = inner_ti ? dn2cpp_array_ti(inner_ti, 1, false) : nullptr;
                break;
            }
        }

        int32_t total = static_cast<int32_t>(total64);
        if (!elem_ti) {
            if (!allow_unresolved) {
                throw_serialization_error_str("Unable to resolve BinaryArray element type '" + cls_name + "'.");
            }
            if (bt == kBinPrimitive) {
                for (int32_t i = 0; i < total; ++i) r.skip_prim(prim);
            } else {
                int32_t idx = 0;
                while (idx < total) {
                    uint8_t rt = r.read_u8();
                    while (rt == kRecBinaryLibrary) {
                        int32_t lib_id = r.read_i32();
                        libraries[lib_id] = r.read_lps();
                        rt = r.read_u8();
                    }
                    if (rt == kRecObjectNull) {
                        ++idx;
                    } else if (rt == kRecObjectNullMultiple256) {
                        uint8_t cnt = r.read_u8();
                        if (cnt == 0 || cnt > total - idx) {
                            throw_serialization_error("ObjectNullMultiple256 exceeds unresolved array bounds.");
                        }
                        idx += cnt;
                    } else if (rt == kRecObjectNullMultiple) {
                        int32_t cnt = r.read_i32();
                        if (cnt <= 0 || cnt > total - idx) {
                            throw_serialization_error("ObjectNullMultiple exceeds unresolved array bounds.");
                        }
                        idx += cnt;
                    } else if (rt == kRecMemberReference) {
                        (void)r.read_i32();
                        ++idx;
                    } else {
                        (void)read_record_after_tag(rt, depth + 1, true);
                        ++idx;
                    }
                }
            }
            return nullptr;
        }

        Dn2CppObject* arr = nullptr;
        Dn2CppType* elem_type_obj = dn2cpp_get_type_from_handle(elem_ti);
        if (any_nonzero_offset) {
            Dn2CppType* i32_ty = dn2cpp_get_type_from_handle(&dn2cpp_int32_type);
            auto* len_arr = reinterpret_cast<Dn2CppArrayI4*>(dn2cpp_array_create_instance(i32_ty, &rank, 1));
            auto* lb_arr = reinterpret_cast<Dn2CppArrayI4*>(dn2cpp_array_create_instance(i32_ty, &rank, 1));
            roots.add(len_arr);
            roots.add(lb_arr);
            for (int32_t d = 0; d < rank; ++d) {
                len_arr->data[d] = lengths[d];
                lb_arr->data[d] = lower_bounds[d];
            }
            arr = dn2cpp_array_create_instance_lengths(elem_type_obj, len_arr, lb_arr, 1);
        } else {
            arr = dn2cpp_array_create_instance(elem_type_obj, lengths, rank);
        }
        register_object(oid, arr);
        int32_t arr_ridx = id_to_root[oid];

        auto* data = static_cast<uint8_t*>(dn2cpp_pinned_data_addr(arr));
        if (bt == kBinPrimitive) {
            int32_t stride = dn2cpp_is_md_array(arr->type) ? static_cast<Dn2CppMDArray*>(arr)->elemSize
                                                           : prim_storage_size(prim);
            for (int32_t i = 0; i < total; ++i) {
                r.read_prim_raw(prim, data + static_cast<size_t>(i) * static_cast<size_t>(stride));
            }
        } else if ((elem_ti->flags & DN2CPP_TF_VALUETYPE) != 0) {
            int32_t stride = dn2cpp_is_md_array(arr->type) ? static_cast<Dn2CppMDArray*>(arr)->elemSize
                                                           : packed_elem_size(elem_ti);
            for (int32_t i = 0; i < total; ++i) {
                read_value_record_into(elem_ti, data + static_cast<size_t>(i) * static_cast<size_t>(stride), arr_ridx,
                                       depth + 1);
            }
        } else {
            auto** elems = reinterpret_cast<Dn2CppObject**>(data);
            read_ref_array_elements(elems, total, elem_ti, arr_ridx, depth + 1);
        }
        return arr;
    }

    Dn2CppObject* read_record_after_tag(uint8_t rt, int depth, bool allow_unresolved) {
        if (depth > kMaxRecursionDepth) {
            throw_serialization_error("NRBF stream exceeds maximum recursion depth.");
        }
        switch (rt) {
            case kRecClassWithMembersAndTypes:
            case kRecSystemClassWithMembersAndTypes:
            case kRecClassWithId:
                return read_class_object(rt, depth, allow_unresolved);

            case kRecBinaryObjectString: {
                int32_t oid = r.read_i32();
                std::string s = r.read_lps();
                Dn2CppString* str = utf8_to_dn2cpp_string(s.data(), s.size());
                register_object(oid, str);
                return str;
            }

            case kRecMemberPrimitiveTyped: {
                auto p = static_cast<NrbfPrimitiveType>(r.read_u8());
                if (p == kPrimString) {
                    std::string s = r.read_lps();
                    return utf8_to_dn2cpp_string(s.data(), s.size());
                }
                if (p == kPrimNull) return nullptr;
                const Dn2CppTypeInfo* ti = ti_from_prim(p);
                if (!ti) throw_serialization_error("Invalid primitive type in MemberPrimitiveTyped.");
                uint8_t raw[16] = {};
                r.read_prim_raw(p, raw);
                return dn2cpp_array_box_element(ti, raw, prim_storage_size(p), false);
            }

            case kRecArraySinglePrimitive: {
                int32_t oid = r.read_i32();
                int32_t len = r.read_i32();
                auto p = static_cast<NrbfPrimitiveType>(r.read_u8());
                if (len < 0 || len > kMaxArrayElements) {
                    throw_serialization_error("Invalid ArraySinglePrimitive length in NRBF stream.");
                }
                const Dn2CppTypeInfo* ti = ti_from_prim(p);
                if (!ti) {
                    throw_serialization_error("Invalid primitive type in ArraySinglePrimitive.");
                }
                Dn2CppObject* arr = dn2cpp_array_create_instance(dn2cpp_get_type_from_handle(ti), &len, 1);
                register_object(oid, arr);
                auto* data = static_cast<uint8_t*>(dn2cpp_pinned_data_addr(arr));
                int32_t stride = prim_storage_size(p);
                if (p != kPrimChar && p != kPrimDecimal && p != kPrimBoolean) {
                    if (len > 0) r.read_exact(data, static_cast<size_t>(len) * static_cast<size_t>(stride));
                } else {
                    for (int32_t i = 0; i < len; ++i) {
                        r.read_prim_raw(p, data + static_cast<size_t>(i) * static_cast<size_t>(stride));
                    }
                }
                return arr;
            }

            case kRecArraySingleString: {
                int32_t oid = r.read_i32();
                int32_t len = r.read_i32();
                if (len < 0 || len > kMaxArrayElements) {
                    throw_serialization_error("Invalid ArraySingleString length in NRBF stream.");
                }
                Dn2CppObject* arr =
                    dn2cpp_array_create_instance(dn2cpp_get_type_from_handle(&dn2cpp_string_type), &len, 1);
                register_object(oid, arr);
                int32_t arr_ridx = id_to_root[oid];
                auto** elems = static_cast<Dn2CppObject**>(dn2cpp_pinned_data_addr(arr));
                read_ref_array_elements(elems, len, &dn2cpp_string_type, arr_ridx, depth + 1);
                return arr;
            }

            case kRecArraySingleObject: {
                int32_t oid = r.read_i32();
                int32_t len = r.read_i32();
                if (len < 0 || len > kMaxArrayElements) {
                    throw_serialization_error("Invalid ArraySingleObject length in NRBF stream.");
                }
                Dn2CppObject* arr =
                    dn2cpp_array_create_instance(dn2cpp_get_type_from_handle(&dn2cpp_object_type), &len, 1);
                register_object(oid, arr);
                int32_t arr_ridx = id_to_root[oid];
                auto** elems = static_cast<Dn2CppObject**>(dn2cpp_pinned_data_addr(arr));
                read_ref_array_elements(elems, len, &dn2cpp_object_type, arr_ridx, depth + 1);
                return arr;
            }

            case kRecBinaryArray:
                return read_binary_array(depth, allow_unresolved);

            case kRecObjectNull:
                return nullptr;

            default:
                throw_serialization_error("Unsupported or corrupt NRBF record type.");
        }
    }

    Dn2CppObject* deserialize() {
        uint8_t first = r.read_u8();
        if (first != kRecSerializedStreamHeader) {
            throw_serialization_error("Invalid NRBF stream header (expected SerializedStreamHeader).");
        }
        root_id = r.read_i32();
        (void)r.read_i32();  // headerId
        int32_t major = r.read_i32();
        int32_t minor = r.read_i32();
        if (major != 1 || minor != 0) {
            throw_serialization_error("Unsupported NRBF stream version.");
        }

        Dn2CppObject* first_obj = nullptr;
        while (true) {
            uint8_t rt = r.read_u8();
            if (rt == kRecMessageEnd) break;
            if (rt == kRecBinaryLibrary) {
                int32_t lib_id = r.read_i32();
                libraries[lib_id] = r.read_lps();
                continue;
            }
            Dn2CppObject* obj = read_record_after_tag(rt, 0, false);
            if (!first_obj && obj) first_obj = obj;
        }

        // Surrogate/ISerializable objects need their member values before SetObjectData or the
        // serialization constructor can run, so first fill those slots now that every record has an ID,
        // then construct every pending info object (which may replace an object mapping).
        for (const auto& fix : fixups) {
            if (!fix.info_job) continue;
            auto it = id_to_root.find(fix.ref_id);
            if (it == id_to_root.end()) {
                throw_serialization_error("NRBF stream contains unresolved object reference.");
            }
            Dn2CppObject* target = roots.get(it->second);
            std::memcpy(fix.slot_ptr, &target, sizeof(target));
        }
        for (auto& job : pending_info) complete_info_object(*job);
        for (const auto& uf : unbox_fixups) {
            auto it = id_to_root.find(uf.oid);
            if (it == id_to_root.end()) {
                throw_serialization_error("NRBF stream contains unresolved object reference.");
            }
            store_unboxed_value(uf.target_ti, uf.dst, roots.get(it->second));
        }

        // Resolve all deferred references in two passes: reference slots first so boxed structs
        // with forward reference fields are populated before any unbox copy runs.
        for (int pass = 0; pass < 2; ++pass) {
            bool want_unbox = (pass == 1);
            for (const auto& fix : fixups) {
                if (fix.info_job || fix.unbox_to_value != want_unbox) continue;
                auto it = id_to_root.find(fix.ref_id);
                if (it == id_to_root.end()) {
                    throw_serialization_error("NRBF stream contains unresolved object reference.");
                }
                Dn2CppObject* target = roots.get(it->second);
                if (fix.unbox_to_value) {
                    store_unboxed_value(fix.expected_ti, fix.slot_ptr, target);
                } else {
                    if (target && fix.expected_ti && fix.expected_ti != &dn2cpp_object_type &&
                        !dn2cpp_typeinfo_assignable(target->type, fix.expected_ti)) {
                        throw_serialization_error("Type mismatch while resolving NRBF reference.");
                    }
                    dn2cpp_gc_write_barrier(fix.slot_ptr);
                    std::memcpy(fix.slot_ptr, &target, sizeof(target));
                }
            }
        }

        Dn2CppObject* result = nullptr;
        if (root_id != 0) {
            auto it = id_to_root.find(root_id);
            if (it != id_to_root.end()) {
                result = roots.get(it->second);
            } else if (first_obj) {
                result = first_obj;
            } else {
                throw_serialization_error("NRBF stream missing root object.");
            }
        }
        roots.keep_alive();
        return result;
    }
};

}  // namespace

extern "C" {

RADICAL_DN2CPP_EXPORT void dn2cpp_radical_bf_serialize_ex(Dn2CppObject* formatter, Dn2CppObject* stream,
                                                          Dn2CppObject* graph) {
    if (!stream) dn2cpp_throw_argument_null_param("serializationStream");
    if (!graph) dn2cpp_throw_argument_null_param("graph");
    NrbfSerializer ser(stream, formatter);
    ser.serialize(graph);
}

RADICAL_DN2CPP_EXPORT Dn2CppObject* dn2cpp_radical_bf_deserialize_ex(Dn2CppObject* formatter, Dn2CppObject* stream) {
    if (!stream) dn2cpp_throw_argument_null_param("serializationStream");
    NrbfDeserializer de(stream, formatter);
    return de.deserialize();
}

RADICAL_DN2CPP_EXPORT void dn2cpp_radical_bf_serialize(Dn2CppObject* stream, Dn2CppObject* graph) {
    dn2cpp_radical_bf_serialize_ex(nullptr, stream, graph);
}

RADICAL_DN2CPP_EXPORT Dn2CppObject* dn2cpp_radical_bf_deserialize(Dn2CppObject* stream) {
    return dn2cpp_radical_bf_deserialize_ex(nullptr, stream);
}

}  // extern "C"
