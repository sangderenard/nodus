// A stateful table's object (include/table_object.h).
#include "table_object.h"
#include "tool_api.h"

#include <cstring>
#include <iomanip>
#include <new>
#include <sstream>
#include <unordered_set>

namespace nodus {
namespace {
constexpr uint64_t kAlign = 64;
} // namespace

uint64_t table_storage_itemsize(const std::string& s) {
    if (s == "bool" || s == "uint8" || s == "int8") return 1;
    if (s == "int16" || s == "uint16" || s == "float16") return 2;
    if (s == "int32" || s == "uint32" || s == "float32") return 4;
    if (s == "int64" || s == "uint64" || s == "float64") return 8;
    return 0;
}

bool TableClass::same_layout(const TableClass& other) const {
    if (identity != other.identity || fields.size() != other.fields.size()) return false;
    for (size_t i = 0; i < fields.size(); ++i) {
        const auto& a = fields[i];
        const auto& b = other.fields[i];
        if (a.name != b.name || a.storage != b.storage || a.count != b.count) return false;
    }
    return true;
}

bool parse_table_class(const std::string& text, TableClass* out, std::string* error) {
    auto refuse = [&](int line, const std::string& why) {
        if (error) *error = "table class line " + std::to_string(line) + ": " + why;
        return false;
    };
    std::istringstream in(text);
    std::string line;
    int number = 0;
    TableClass cls;
    bool header = false, named = false;
    std::unordered_set<std::string> names;
    uint64_t offset = 0;
    while (std::getline(in, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::istringstream ss(line);
        std::string tag;
        ss >> tag;
        if (!header) {
            if (tag != "nodus.table-class.v1" || ss >> tag) return refuse(number, "expected nodus.table-class.v1");
            header = true;
        } else if (tag == "class") {
            std::string rest;
            if (named || !(ss >> std::quoted(cls.identity)) || cls.identity.empty() || ss >> rest)
                return refuse(number, "expected one class <identity>");
            named = true;
        } else if (tag == "field") {
            TableClassField f;
            std::string rest;
            if (!named) return refuse(number, "field before class");
            if (!(ss >> std::quoted(f.name) >> f.storage >> f.count) || ss >> rest)
                return refuse(number, "expected field <name> <storage> <count>");
            if (f.name.empty()) return refuse(number, "a field has a name");
            f.itemsize = table_storage_itemsize(f.storage);
            if (!f.itemsize) return refuse(number, "unknown storage class " + f.storage);
            if (f.count == 0) return refuse(number, "a field has at least one element");
            if (!names.insert(f.name).second) return refuse(number, "field " + f.name + " named twice");
            f.offset = offset;
            offset += (f.count * f.itemsize + kAlign - 1) / kAlign * kAlign;
            cls.fields.push_back(std::move(f));
        } else {
            return refuse(number, "unknown record " + tag);
        }
    }
    if (!header) return refuse(number, "empty document");
    if (!named) return refuse(number, "no class record");
    cls.bytes = offset;
    *out = std::move(cls);
    return true;
}

std::string serialize_table_class(const TableClass& cls) {
    std::ostringstream o;
    o << "nodus.table-class.v1\nclass ";
    if (cls.identity.find_first_of(" \t\"\\") != std::string::npos) o << std::quoted(cls.identity);
    else o << cls.identity;
    o << "\n";
    // A name with whitespace or a quote is written quoted; any other is written as it is.
    for (const auto& f : cls.fields) {
        o << "field ";
        if (f.name.find_first_of(" \t\"\\") != std::string::npos) o << std::quoted(f.name);
        else o << f.name;
        o << " " << f.storage << " " << f.count << "\n";
    }
    return o.str();
}

void TableObject::Free::operator()(std::byte* p) const {
    ::operator delete[](p, std::align_val_t(kAlign));
}

TableObject::TableObject(TableClass cls) : class_(std::move(cls)) {
    const size_t bytes = static_cast<size_t>(class_.bytes ? class_.bytes : kAlign);
    memory_.reset(static_cast<std::byte*>(::operator new[](bytes, std::align_val_t(kAlign))));
    std::memset(memory_.get(), 0, bytes);
}

TableObject::TableObject(const TableObject& other) : TableObject(other.class_) {
    std::memcpy(memory_.get(), other.memory_.get(), static_cast<size_t>(class_.bytes));
}

void* TableObject::field(const std::string& name, const TableClassField** out_field) {
    for (const auto& f : class_.fields) {
        if (f.name != name) continue;
        if (out_field) *out_field = &f;
        return memory_.get() + f.offset;
    }
    return nullptr;
}

ToolTableObject table_object_access(TableObject* object) {
    ToolTableObject out{};
    out.host = object;
    out.identity = [](void* host) -> const char* { return static_cast<TableObject*>(host)->table_class().identity.c_str(); };
    out.field = [](void* host, const char* name, uint64_t* out_count, const char** out_storage) -> void* {
        if (!host || !name) return nullptr;
        const TableClassField* f = nullptr;
        void* data = static_cast<TableObject*>(host)->field(name, &f);
        if (!data) return nullptr;
        if (out_count) *out_count = f->count;
        if (out_storage) *out_storage = f->storage.c_str();
        return data;
    };
    return out;
}

} // namespace nodus
