#pragma once
// The house's objects (bulletin object-register-2026-12-17): one table per class on the Objects canvas the Blueprint's
// interior design layer holds, beside the geometry it sources. Each class table's object holds every instance of the
// class as columns; its row takes orders from the machines that move its objects and announces only what changed, on
// the class's own cable. The layer's row holds the reference copy: each class's announcement makes a new one, and it
// goes on as a delta to the machines that need objects. Nobody edits the reference copy; it only hears its objects.
#include "row_settings.h"
#include "tool_api.h"
#include <cstdint>
#include <string>
#include <vector>

namespace studio::machines {
// An order addressed by identity: the object's class, its column there, the field (its index in the class), and the
// new value: the field's storage class's bytes, little end first (4 for an int32, 8 for an int64 or a handle).
struct ObjectOrder {
    std::uint32_t object_class{}, column{}, field{}, reserved{};
    std::uint64_t value{};
};
// A class's changes, on its row's output and on the board's: a U8 tensor holding this header, then `entries` runs,
// each an ObjectRun followed by its bytes. An offset is bytes from the start of the class's object, as its table
// class lays it out (table_object.h), so a receiver keeps the object without reading the class.
struct ObjectChanges { std::uint32_t object_class{}, entries{}; std::uint64_t object_bytes{}; };
struct ObjectRun { std::uint64_t offset{}, bytes{}; };
// A field of a class as the table lays it out. A fed field has an input of its own, named as the field: the machine that
// owns the object puts the field's whole value on it (a tensor whose bytes are the field's), as the heavens put the sky.
struct ObjectField { std::string name; std::uint64_t count{}, itemsize{}, offset{}; bool fed{}; };
// What the store adds to every class, after its parts: the picture an object shows (a tensor handle, which the
// receiver of the changes takes) and its revision, which moves with every new picture.
inline constexpr const char* object_texture_field = "@texture";
inline constexpr const char* object_texture_revision_field = "@texture_revision";

// A class table's row: 0 orders in (ObjectOrder), 1 changes out, then one input for each fed field, in field order. Its
// first turn sends the whole object.
// The row "object_class", made with no arguments: its settings are its class number, its fields and the object's bytes,
// in the row's own format (magic 'OCLS', version 1) for whoever lays the row.
struct ObjectClassSettings {
    std::uint32_t object_class{};
    std::uint64_t bytes{};
    std::vector<ObjectField> fields;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("OCLS"), 1)) return false;
        w(object_class)(bytes)(std::uint64_t(fields.size()));
        for (const auto& f : fields) w(f.name)(f.count)(f.itemsize)(f.offset)(std::uint8_t(f.fed ? 1 : 0));
        return w.ok;
    }
};
ITool* make_object_class_row();
// Object Library directory reads: 2 takes a query, 3 returns a rank-one U8 tensor with this reply header followed
// by entries in directory/field order. A refused or incomplete query has ready=0 and no entries.
struct ObjectInstanceQuery { std::uint64_t ticket{}; };
struct ObjectInstanceReply { std::uint64_t ticket{}; std::uint32_t ready{}, entries{}; };
struct ObjectInstanceOrdinal { std::uint32_t object_class{}, column{}, field{}; std::int32_t ordinal{}; };
static_assert(sizeof(ObjectInstanceQuery)==8 && sizeof(ObjectInstanceReply)==16 && sizeof(ObjectInstanceOrdinal)==16);

// The directory row: 0 legacy class changes in, 1 existing changes out, 2/3 query/reply, 4+class dedicated
// incoming change feeds when v2 settings declare schemas. Keep the row last in its table to use the full port range.
struct ObjectStoreSettings {
    std::uint32_t classes{};
    std::vector<ObjectClassSettings> instance_classes;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const bool instances = !instance_classes.empty();
        if ((instances && instance_classes.size()!=classes) ||
            !house::open_settings(w,house::magic("OSTO"),instances ? 2 : 1) || !w(classes).ok) return false;
        for (const auto& cls : instance_classes)
            if (!cls.serialize(out)) return false;
        return true;
    }
};
ITool* make_object_store_row();
} // namespace studio::machines
