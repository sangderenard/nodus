// table_object.h -- a stateful table's object (owner design, 2026-12-10).
//
// A table may be given a representative class. It then holds one instance of that class -- its object -- and every
// row of the table reads and writes the object's fields by name: the rows share one namespace. The state belongs to
// the table, not to any row, so a row can be replaced (rows are hot-swappable modules) and the object stays.
//
// The class is the C-friendly object the Turing compiler lays out for a class from whatever language it came from
// (turing src/compiler/c_host_layout.py: each field a named column with its storage class and element count). It is
// carried as text, one record per line:
//
//   nodus.table-class.v1
//   class <identity>
//   field <name> <storage class> <count>
//
// A field's name may be quoted ("a name"), as a name with whitespace must be.
// Storage classes are Turing's C lane storage classes: bool uint8 int8 int16 uint16 int32 uint32 int64 uint64
// float16 float32 float64. Field names are unique; a malformed document is refused by line, never guessed at.
// The object is one block of memory, each field at its own 64-byte aligned offset, zeroed when the object is made.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tool_api.h"

namespace nodus {

struct TableClassField {
    std::string name;
    std::string storage;      // Turing's C lane storage class
    uint64_t count = 0;       // elements
    uint64_t itemsize = 0;    // bytes per element, from the storage class
    uint64_t offset = 0;      // bytes from the start of the object
};

struct TableClass {
    std::string identity;
    std::vector<TableClassField> fields;
    uint64_t bytes = 0;       // the object's size

    // Same identity and the same fields in the same order.
    bool same_layout(const TableClass& other) const;
};

// Parse a class document; on refusal returns false and names the line in *error.
bool parse_table_class(const std::string& text, TableClass* out, std::string* error);
std::string serialize_table_class(const TableClass& cls);
// Bytes per element of a storage class; 0 when it is not one.
uint64_t table_storage_itemsize(const std::string& storage);

class TableObject {
public:
    explicit TableObject(TableClass cls);
    // Borrow the existing laid-out object for the duration of a row call.
    // The host may be a running table or a fused group's held object. Its
    // representation is private. The field ABI proves the shared layout.
    static std::shared_ptr<TableObject> borrow(const TableClass& cls, const ToolTableObject* access) {
        if (!access || !access->host || !access->identity || !access->field || cls.fields.empty()) return {};
        const auto* name = access->identity(access->host);
        if (!name || cls.identity != name || cls.fields.front().offset != 0) return {};
        std::byte* base = nullptr;
        for (const auto& field : cls.fields) {
            uint64_t count = 0;
            const char* storage = nullptr;
            auto* data = static_cast<std::byte*>(access->field(access->host, field.name.c_str(), &count, &storage));
            if (!data || count != field.count || !storage || field.storage != storage) return {};
            if (!base) base = data;
            if (reinterpret_cast<uintptr_t>(data) != reinterpret_cast<uintptr_t>(base) + field.offset) return {};
        }
        // Only the view is ours. Keep the normal owning object's binary
        // layout and copy semantics, including in independently built rows.
        return {new TableObject(cls, base), [](TableObject* view) {
            view->memory_.release();
            delete view;
        }};
    }
    TableObject(const TableObject& other);              // a copy of the class and of every field's values
    TableObject& operator=(const TableObject&) = delete;

    const TableClass& table_class() const { return class_; }
    // The field's bytes, or null when the class declares no such field.
    void* field(const std::string& name, const TableClassField** out_field = nullptr);
    void* data() { return memory_.get(); }

private:
    TableObject(const TableClass& cls, std::byte* borrowed) : class_(cls), memory_(borrowed) {}
    struct Free { void operator()(std::byte* p) const; };
    TableClass class_;
    std::unique_ptr<std::byte, Free> memory_;
};

// The object as its table's rows see it (tool_api.h): its fields, by name.
ToolTableObject table_object_access(TableObject* object);

} // namespace nodus
