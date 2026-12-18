// generic_object_test.cpp
//
// A foreign class becomes a working C++ object without being compiled into a
// bespoke type and without passing through an SSA class table. The schema is
// the only thing that travels; behaviour is bound at the destination, and the
// same schema binds against different backends.
#include "generic_object.h"

#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

using namespace nodus::oop;

namespace {

int failures = 0;

bool check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "[OOP] FAILED: " << what << "\n";
        ++failures;
    }
    return condition;
}

// Document mode: a schema produced by a frontend (turing's ingestion capture,
// or any other producer) arrives as a file, and the SAME shell takes it on.
// Nothing in here knows which class is coming -- that is the proof: a class
// this binary has never heard of parses, binds, instantiates, and dispatches.
int run_schema_document(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!check(stream.good(), "open schema document: " + path)) return 1;
    std::ostringstream buffer;
    buffer << stream.rdbuf();

    ClassSchema schema;
    try {
        schema = parse_class_schema(buffer.str());
    } catch (const std::exception& parse_error) {
        check(false, std::string("parse schema document: ") + parse_error.what());
        return 1;
    }
    check(!schema.identity.empty(), "document declares a class identity");
    check(!schema.fields.empty() || !schema.methods.empty(),
          "document carries members, not just a name");

    ClassBinding binding(schema);
    // Bind every declared method to an implementation that records which
    // body reference the destination would dispatch into. The reference is
    // the destination's own tool/graph id -- behaviour is bound, not shipped.
    int dispatched = 0;
    std::string last_reference;
    for (const MethodSchema& method : schema.methods) {
        const std::string reference = method.body_reference;
        check(binding.bind(method.name,
                           [&dispatched, &last_reference, reference](
                               GenericObject&, const std::vector<SlotValue>&,
                               SlotValue* result, std::string*) {
                               ++dispatched;
                               last_reference = reference;
                               if (result) {
                                   result->kind = SlotKind::Scalar;
                                   result->scalar = 1.0;
                               }
                               return true;
                           }),
              "bind declared method " + method.name);
    }
    check(binding.unbound_methods().empty(), "every declared method bound");

    // Two instances, per-instance state on the first declared field.
    GenericObject first(binding), second(binding);
    if (!schema.fields.empty()) {
        // A field with a storage class is laid out in the object; one without keeps a handle slot.
        const std::string& field_name = schema.fields.front().name;
        const nodus::TableClassField* laid = nullptr;
        if (void* a = first.data(field_name, &laid)) {
            void* b = second.data(field_name);
            check(b != nullptr && a != b && first.field(field_name) == nullptr,
                  "laid-out field addressable per instance, and not a slot: " + field_name);
            std::memset(a, 0x11, laid->itemsize);
            std::memset(b, 0x22, laid->itemsize);
            check(static_cast<unsigned char*>(first.data(field_name))[0] == 0x11 &&
                  static_cast<unsigned char*>(second.data(field_name))[0] == 0x22,
                  "instances hold their own state");
        } else {
            SlotValue* x = first.field(field_name);
            SlotValue* y = second.field(field_name);
            check(x != nullptr && y != nullptr, "unlaid field keeps a slot: " + field_name);
            if (x && y) {
                x->kind = SlotKind::Scalar; x->scalar = 3.0;
                y->kind = SlotKind::Scalar; y->scalar = 10.0;
                check(first.field(field_name)->scalar == 3.0 &&
                      second.field(field_name)->scalar == 10.0,
                      "instances hold their own state");
            }
        }
    }

    // Every declared method dispatches through the object's own table.
    SlotValue out{};
    std::string error;
    for (const MethodSchema& method : schema.methods) {
        check(first.call(method.name, {}, &out, &error),
              "dispatch " + method.name + ": " + error);
    }
    check(dispatched == static_cast<int>(schema.methods.size()),
          "each method ran exactly once");

    if (failures) {
        std::cerr << "[OOP] " << failures << " failure(s) in document mode\n";
        return 1;
    }
    std::cout << "[OOP] OK: class '" << schema.identity << "' ("
              << schema.origin_language << ") from " << path << " -- "
              << schema.fields.size() << " field(s), " << schema.methods.size()
              << " method(s) -- lives as a C++ object; last dispatch bound to '"
              << last_reference << "'\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) return run_schema_document(argv[1]);
    // A class as it arrives: text, no compilation, no class table.
    const std::string document =
        "schema 1\n"
        "class Linear python\n"
        "base Module\n"
        "field W float32 0\n"
        "field b float32 1\n"
        "field frozen float32 2 readonly\n"
        "field history float64 3 count 8\n"
        "field origin unknown 4\n"
        "method forward abstract_tensor.matmul 1\n"
        "method reset abstract_tensor.neg 0\n";

    const ClassSchema schema = parse_class_schema(document);
    check(schema.identity == "Linear", "identity parsed");
    check(schema.origin_language == "python", "origin parsed");
    check(schema.bases.size() == 1 && schema.bases[0] == "Module", "base parsed");
    check(schema.fields.size() == 5, "five fields");
    check(schema.fields[3].count == 8, "count parsed");
    check(schema.fields[2].readonly, "readonly flag parsed");
    check(schema.methods.size() == 2, "two methods");
    check(schema.methods[0].body_reference == "abstract_tensor.matmul",
          "method names the implementation the destination owns");

    // Round trip: the text form is stable, so a schema survives being stored
    // and re-read without drifting.
    const ClassSchema reparsed = parse_class_schema(serialize_class_schema(schema));
    check(reparsed.identity == schema.identity, "round trip identity");
    check(reparsed.fields.size() == schema.fields.size(), "round trip fields");
    check(reparsed.fields[3].count == 8, "round trip count");
    check(reparsed.methods.size() == schema.methods.size(), "round trip methods");

    ClassBinding binding(schema);
    check(binding.slot_of("W") == 0 && binding.slot_of("b") == 1, "slots indexed");
    check(binding.slot_of("nope") == -1, "unknown field has no slot");
    check(binding.unbound_methods().size() == 2, "nothing bound yet");
    // The storage-class fields are laid out as a table class lays them out; the unknown one is named, not guessed.
    check(binding.table_class().fields.size() == 4 && binding.table_class().fields[3].count == 8 &&
          binding.table_class().fields[3].offset % 64 == 0, "fields laid out as a table class");
    check(binding.unlaid_fields().size() == 1 && binding.unlaid_fields()[0] == "origin",
          "a field with no storage class is named");

    // A method calling into whatever the destination decided implements it.
    // Two bindings of the SAME schema, standing for two backend groups: the
    // schema is backend-agnostic, the binding is where a target is chosen.
    int inmemory_calls = 0, eigen_calls = 0;
    binding.bind("forward", [&](GenericObject& self,
                                const std::vector<SlotValue>& args,
                                SlotValue* result, std::string* error) {
        ++inmemory_calls;
        const float* weight = static_cast<const float*>(self.data("W"));
        if (weight == nullptr) {
            if (error) *error = "W missing";
            return false;
        }
        if (args.size() != 1) {
            if (error) *error = "forward takes one argument";
            return false;
        }
        if (result) {
            result->kind = SlotKind::Scalar;
            result->scalar = double(*weight) * args[0].scalar;
        }
        return true;
    });
    check(binding.unbound_methods().size() == 1, "one method still unbound");

    // Refusing to bind a member the class never declared.
    check(!binding.bind("invented", [](GenericObject&, const std::vector<SlotValue>&,
                                       SlotValue*, std::string*) { return true; }),
          "a binder cannot invent members");

    // Instances: many objects, one binding.
    GenericObject a(binding), b(binding);
    *static_cast<float*>(a.data("W")) = 3.0f;
    *static_cast<float*>(b.data("W")) = 10.0f;
    check(*static_cast<float*>(a.data("W")) == 3.0f && *static_cast<float*>(b.data("W")) == 10.0f,
          "instances hold their own state");
    check(a.field("origin") != nullptr && a.field("W") == nullptr, "only the unlaid field is a slot");
    check(&a.binding() == &b.binding(), "instances share one class binding");

    // Dispatch is a lookup on the object, not a resolution of a name in source.
    SlotValue out{};
    std::string error;
    SlotValue argument{};
    argument.kind = SlotKind::Scalar;
    argument.scalar = 4.0;
    check(a.call("forward", {argument}, &out, &error), "dispatch succeeds: " + error);
    check(out.scalar == 12.0, "a.forward used a's own field");
    check(b.call("forward", {argument}, &out, &error), "second instance dispatches");
    check(out.scalar == 40.0, "b.forward used b's own field");
    check(inmemory_calls == 2, "the bound implementation ran twice");

    // Faults name themselves, and the two failure kinds are distinguished.
    check(!a.call("reset", {}, &out, &error), "declared-but-unbound refuses");
    check(error.find("not bound") != std::string::npos,
          "unbound method says so: " + error);
    check(!a.call("nonexistent", {}, &out, &error), "undeclared method refuses");
    check(error.find("declares no method") != std::string::npos,
          "undeclared method says so: " + error);

    // The same schema bound against a different target: only the binding
    // changes, the class and its instances are untouched.
    ClassBinding eigen_binding(schema);
    eigen_binding.bind("forward", [&](GenericObject& self,
                                      const std::vector<SlotValue>& args,
                                      SlotValue* result, std::string*) {
        ++eigen_calls;
        if (result) {
            result->kind = SlotKind::Scalar;
            result->scalar = double(*static_cast<float*>(self.data("W"))) * args[0].scalar + 1.0;
        }
        return true;
    });
    GenericObject c(eigen_binding);
    *static_cast<float*>(c.data("W")) = 3.0f;
    check(c.call("forward", {argument}, &out, &error), "second backend dispatches");
    check(out.scalar == 13.0 && eigen_calls == 1,
          "the same schema ran against a different implementation");

    // The Turing-passed object: a stateful table's class (nodus.table-class.v1). A generic object over the table's
    // own object reads and writes the very fields the table's rows share; its methods act on the machine's state.
    {
        nodus::TableClass cls;
        std::string why;
        check(nodus::parse_table_class("nodus.table-class.v1\nclass tone\nfield phase float64 1\n"
                                       "field output_next float64 4\n", &cls, &why), "table class parsed: " + why);
        auto table_object = std::make_shared<nodus::TableObject>(cls);
        const ClassSchema from_table = class_schema_from_table_class(cls);
        check(from_table.identity == "tone" && from_table.fields.size() == 2 && from_table.fields[1].count == 4 &&
              from_table.fields[1].type_name == "float64", "a table class is a schema");
        ClassSchema with_method = from_table;
        with_method.methods.push_back({"advance", "nodus.law.cpu.tone", 1, false});
        ClassBinding tone(with_method);
        check(tone.table_class().same_layout(cls), "the schema lays out as the table class");
        check(tone.bind("advance", [](GenericObject& self, const std::vector<SlotValue>& args, SlotValue*,
                                      std::string*) {
            *static_cast<double*>(self.data("phase")) += args.at(0).scalar;
            return true;
        }), "bind a method of the table's class");
        GenericObject over(tone, table_object);
        SlotValue step{};
        step.kind = SlotKind::Scalar;
        step.scalar = 0.25;
        std::string why_not;
        check(over.call("advance", {step}, nullptr, &why_not) && over.call("advance", {step}, nullptr, &why_not),
              "dispatch on the table's object: " + why_not);
        check(*static_cast<double*>(table_object->field("phase")) == 0.5,
              "the method wrote the table's own field, the one its rows share");
        nodus::TableClass other;
        nodus::parse_table_class("nodus.table-class.v1\nclass tone\nfield phase float64 2\n", &other, &why);
        bool refused = false;
        try { GenericObject wrong(tone, std::make_shared<nodus::TableObject>(other)); } catch (const std::exception&) { refused = true; }
        check(refused, "an object of another layout is refused");

        // A field named with whitespace is quoted, and reads and writes back the same.
        nodus::TableClass named;
        check(nodus::parse_table_class("nodus.table-class.v1\nclass av-receiver\nfield \"screen_AUDIO IN_top\" int32 3\n"
                                       "field case int32 3\n", &named, &why) &&
              named.fields.size() == 2 && named.fields[0].name == "screen_AUDIO IN_top", "a quoted field name: " + why);
        nodus::TableClass again;
        check(nodus::parse_table_class(nodus::serialize_table_class(named), &again, &why) && again.same_layout(named),
              "a quoted field name writes back the same");

        // Copies: an owned object's copy has its own fields with the same values; a view's copy views the same table.
        GenericObject owned(tone);
        *static_cast<double*>(owned.data("phase")) = 7.0;
        GenericObject owned_copy(owned);
        check(owned.owns_storage() && owned_copy.owns_storage() && owned_copy.data("phase") != owned.data("phase") &&
              *static_cast<double*>(owned_copy.data("phase")) == 7.0, "an owned object's copy has its own fields");
        *static_cast<double*>(owned_copy.data("phase")) = 8.0;
        check(*static_cast<double*>(owned.data("phase")) == 7.0, "writing the copy leaves the original");
        GenericObject view_copy(over);
        check(!over.owns_storage() && !view_copy.owns_storage() && view_copy.object() == table_object &&
              view_copy.data("phase") == table_object->field("phase"), "a view's copy views the same table");
        GenericObject assigned(tone);
        assigned = owned;
        check(assigned.owns_storage() && assigned.data("phase") != owned.data("phase") &&
              *static_cast<double*>(assigned.data("phase")) == 7.0, "assignment copies an owned object's fields");
        assigned = over;
        check(!assigned.owns_storage() && assigned.object() == table_object, "assignment of a view views the table");
        // A typed field's copy is its values; a handle slot is copied by value in both.
        ClassSchema with_slot = from_table;
        with_slot.fields.push_back({"label", "unknown", -1, 1, false});
        ClassBinding slotted(with_slot);
        GenericObject a1(slotted);
        a1.field("label")->kind = SlotKind::Scalar;
        a1.field("label")->scalar = 4.0;
        GenericObject a2(a1);
        a2.field("label")->scalar = 5.0;
        check(a1.field("label")->scalar == 4.0 && a2.field("label")->scalar == 5.0, "handle slots copy by value");
    }

    if (failures) {
        std::cerr << "[OOP] " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "[OOP] OK: a foreign class parsed, round-tripped, bound, and "
                 "dispatched as a C++ object -- one shell type, no per-class "
                 "codegen, no SSA class table, two backends from one schema\n";
    return 0;
}
