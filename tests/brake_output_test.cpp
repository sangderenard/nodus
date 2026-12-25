// The actual brake, output and serial register rows, with independently delayed ports.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include "house/fabricator_output.h"
#include "house/records_cabinet.h"
#include <cmath>
#include <memory>

using namespace studio::machines;
using house_test::Ports;

template<class Settings>
void configure(ITool& row, const Settings& settings) {
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row.deserialize(in));
}

void reload_row(ITool& row) {
    MemoryOutputArchive saved;
    assert(row.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row.deserialize(in));
}

CabinetRecord certificate(const std::string& lot) {
    MillMaterial steel;
    steel.key = "a36";
    steel.form = "sheet";
    steel.supplier = "Mill-Supply";
    steel.composition = {{"Fe",0.},{"C",.0026}};
    steel.prop = {250,400,23,119,18,7850,200,0};
    steel.spread = {.06,.04,.08,.04,.15,.002,.01,0.};
    MillForm sheet{"a36","sheet"};
    assert(cabinet_put(sheet.details.form_key,"a36-blank-1.2x600"));
    assert(cabinet_put(sheet.details.grade,"ASTM A36"));
    sheet.details.dimensions = {.0012,.6,.6};
    StockArrival arrival{};
    arrival.quantity = 40;
    assert(cabinet_put(arrival.material,steel.key));
    assert(cabinet_put(arrival.heat,lot));
    assert(cabinet_put(arrival.batch,"delivery-1"));
    assert(cabinet_put(arrival.form_key,cabinet_text(sheet.details.form_key)));
    CabinetRecord r{};
    assert(mill_certificate(MillTable{{steel},{sheet}},arrival,r));
    return r;
}

int main() {
    BrakeWearSettings law;
    law.lot = "chassis-sheet-1";
    law.thickness = .0012;
    law.elongation = .23;
    law.elongation_spread = .08;
    law.wear_per_stroke = 1.e-10;
    law.bends = {{.079,.09,.0028},{.406,.09,.0028},{.034,.178,.0004},{.243,.178,.0004},{.451,.178,.0004}};
    FabricatorOutputSettings settings;
    settings.made_by = "clinical_lab/sheet_brake";
    settings.marking = "stroke-record";
    settings.products = {{"sheet/folded-case","Studio","folded-case","1",law.lot,"1"},
                         {"sheet/cracked-blank","Studio","cracked-blank","1",law.lot,"cracked-blank-1"}};
    settings.watches = {{"completed",0,"sheet/folded-case","fold"}};
    settings.bends_per_job = law.bends.size();
    settings.receives_blanks = true;
    settings.pickups.push_back({"fold","good",8});
    for (int n=1; n<=4; ++n)
        settings.pickups.push_back({"fold/crack-3-4-5/"+std::to_string(n),"panel-"+std::to_string(n),8+n});
    auto brake = std::unique_ptr<ITool>(make_brake_wear());
    auto output = std::unique_ptr<ITool>(make_fabricator_output());
    auto book = std::unique_ptr<ITool>(make_unit_register_row());
    configure(*brake,law);
    configure(*output,settings);
    struct Fields { double pos[5]{}, completed{}, available{}; } fields;
    ToolTableObject table{&fields,nullptr,[](void* host,const char* name,std::uint64_t* n,const char** type)->void* {
        auto& f = *static_cast<Fields*>(host);
        *type = "float64";
        if (!std::strcmp(name,"pos")) { *n=5; return f.pos; }
        if (!std::strcmp(name,"completed")) { *n=1; return &f.completed; }
        if (!std::strcmp(name,"available")) { *n=1; return &f.available; }
        return nullptr;
    }};
    Ports wear, out, reg;
    wear.available[0]=wear.available[2]=out.available[1]=reg.available[1]=reg.available[2]=true;
    out.run(*output,&table);
    for (const auto& bend : law.bends) {
        fields.pos[0]=bend.x;
        fields.pos[1]=bend.y;
        fields.pos[4]=1.5707963267948966;
        wear.run(*brake,&table);
        if (&bend==&law.bends.back()) reload_row(*brake); // four queued strokes, one still under load
        fields.pos[4]=0.;
        wear.run(*brake,&table);
    }
    ++fields.completed;
    out.run(*output,&table);
    assert(out.outputs[1].empty() && wear.outputs[0].empty() && wear.outputs[2].size()==2);
    wear.take<CabinetQuery>(2); // the reloaded row reacquires its certificate
    const auto query=wear.take<CabinetQuery>(2);
    assert(query.kind==cabinet_stock && query.by==std::uint32_t(QueryBy::lot) && cabinet_text(query.key)==law.lot);
    CabinetAnswer reply{};
    reply.ticket=query.ticket;
    reply.record=certificate(law.lot);
    wear.send(3,reply);
    reply.result=1;
    wear.send(3,reply);
    wear.run(*brake,&table);
    for (std::size_t i=1; i<=5; ++i) {
        const auto b=wear.take<BendRecord>(0);
        assert(b.station==i && b.stroke==i && b.wear>0. && b.elongation==reply.record.prop[2]/100.);
        assert(b.cracked==(i>=3) && (b.delivered_deg==0.)==(i>=3));
        out.send(6,b);
        out.run(*output,&table);
        if (i<5) assert(out.outputs[1].empty());
    }
    assert(out.outputs[1].empty());
    // A cut blank waits in the cutter while its wire is full, surviving a save.
    auto cutter = std::unique_ptr<ITool>(make_fabricator_output());
    FabricatorOutputSettings source;
    source.made_by = "clinical_lab/sheet_cutter";
    source.products = {{"sheet/cover-blank","Studio","cover-blank","1",law.lot,"1"}};
    source.forwards_blanks=true;
    configure(*cutter,source);
    Ports cut;
    cut.available[1]=cut.available[3]=true;
    FabricatorJobDone done{};
    assert(cabinet_put(done.product,"sheet/cover-blank"));
    cut.send(0,done);
    cut.run(*cutter);
    const auto blank_order=cut.take<UnitOrder>(1);
    cut.send(2,UnitReceipt{blank_order.ticket,0,735,"blank-735"});
    cut.run(*cutter);
    assert(cut.outputs[3].empty() && cut.outputs[7].empty());
    MemoryOutputArchive saved;
    assert(cutter->serialize(saved));
    MemoryInputArchive reload(saved.bytes);
    assert(cutter->deserialize(reload));
    cut.available[7]=true;
    cut.run(*cutter);
    const auto blank=cut.take<SheetBlank>(7);
    assert(blank.serial==735 && cabinet_text(blank.lot)==law.lot && cut.outputs[3].empty());
    reload_row(*output); // counted job still waiting for the blank
    assert(fields.available==0.);
    out.available[1]=false;
    auto incompatible=blank;
    incompatible.serial--;
    assert(cabinet_put(incompatible.lot,"other-heat"));
    out.send(8,incompatible);
    out.run(*output,&table);
    assert(fields.available==0. && out.outputs[1].empty());
    reload_row(*output); // incompatible physical stock survives saves but cannot authorize a fold
    auto relabelled=incompatible;
    assert(cabinet_put(relabelled.lot,law.lot));
    out.send(8,relabelled); // the registered serial already has immutable custody and lot
    out.run(*output,&table);
    assert(fields.available==0. && out.outputs[1].empty());
    out.send(8,blank);
    out.run(*output,&table);
    assert(fields.available==1.);
    reload_row(*output); // orders queued but none issued
    out.available[1]=true;
    out.run(*output,&table);
    assert(out.outputs[1].size()==4);
    reload_row(*output); // original tickets must still match
    out.run(*output,&table);
    assert(out.outputs[1].size()==4);
    for (int i=1; i<=4; ++i) {
        const auto order=out.take<UnitOrder>(1);
        assert(cabinet_text(order.object).find("/from-SN735/")!=std::string::npos);
        assert(cabinet_text(order.order).starts_with("crack-3-4-5/"+std::to_string(i)+":1-5:"));
        assert(cabinet_text(order.lot)==law.lot && cabinet_text(order.batch)=="1");
        reg.send(0,order);
    }
    reg.run(*book);
    for (int i=1; i<=4; ++i) {
        const auto filed=reg.take<CabinetRecordV1>(2);
        assert(filed.serial==i && cabinet_text(filed.model)=="cracked-blank");
        out.send(2,reg.take<UnitReceipt>(1));
    }
    out.run(*output,&table);
    assert(out.outputs[3].empty());
    out.available[3]=true;
    out.run(*output,&table);
    for (int i=1; i<=4; ++i) {
        const auto e=out.take<InventoryEdit>(3);
        assert(e.kind==InventoryEdit::release && e.index==8+i);
        assert(std::string(e.text.data())=="panel-"+std::to_string(i)+"\tStudio:cracked-blank:1:Lchassis-sheet-1:B1:SN"+std::to_string(i));
    }
    // A second, sound job cannot inherit the preceding job's broken lines.
    reload_row(*output);
    out.send(8,blank); // a duplicate delivery after filing cannot become a second blank
    out.run(*output,&table);
    assert(fields.available==1. && out.outputs[1].empty());
    for (int i=1; i<=5; ++i) { BendRecord b{}; b.stroke=5+i; b.station=i; out.send(6,b); }
    ++fields.completed;
    out.run(*output,&table);
    assert(out.outputs[1].empty());
    auto next=blank;
    next.serial++;
    out.send(8,next);
    out.run(*output,&table);
    assert(fields.available==2.);
    assert(out.outputs[1].size()==1 && cabinet_text(out.take<UnitOrder>(1).model)=="folded-case");
    // The nominal bend is at 50% across heats. Within one heat the measured ductility
    // controls both strokes. No second random draw may change the outcome.
    auto nominal = law;
    nominal.bends.clear();
    nominal.nose_radius = nominal.thickness * .5 * (1./nominal.elongation-1.);
    nominal.wear_per_stroke = 0.;
    int failures=0;
    for (int i=0; i<64; ++i) {
        nominal.lot="test-heat-"+std::to_string(i);
        configure(*brake,nominal);
        Ports p;
        p.available[0]=p.available[2]=true;
        p.run(*brake,&table);
        CabinetAnswer a{};
        a.ticket=p.take<CabinetQuery>(2).ticket;
        a.record=certificate(nominal.lot);
        p.send(3,a);
        const bool cut=a.record.prop[2]<=23.;
        failures+=cut;
        for (int j=0;j<2;++j) {
            fields.pos[4]=1.;
            p.run(*brake,&table);
            fields.pos[4]=0.;
            p.run(*brake,&table);
            const auto result=p.take<BendRecord>(0);
            assert(std::abs(result.crack_probability-.5)<1.e-12);
            assert(result.cracked==cut);
        }
    }
    assert(failures>0 && failures<64);
    // A same-heat certificate for a bar, or an incomplete sheet form, must not
    // authorize a formed part. The requested heat's complete sheet certificate does.
    configure(*brake,law);
    Ports forms;
    forms.available[0]=forms.available[2]=true;
    fields.pos[4]=1.;
    forms.run(*brake,&table);
    fields.pos[4]=0.;
    forms.run(*brake,&table);
    CabinetAnswer invalid{};
    invalid.ticket=forms.take<CabinetQuery>(2).ticket;
    invalid.record=certificate(law.lot);
    assert(cabinet_put(invalid.record.version,"flat-bar"));
    ToolStackContext rejected{};
    rejected.row_ports=&forms.access;
    rejected.object=&table;
    forms.send(3,invalid);
    brake->execute_stack(rejected);
    assert(!rejected.succeeded && forms.outputs[0].empty());
    invalid.record=certificate(law.lot);
    invalid.record.stock.dimensions[std::size_t(StockDimension::width)]=0.;
    forms.send(3,invalid);
    brake->execute_stack(rejected);
    assert(!rejected.succeeded && forms.outputs[0].empty());
    invalid.record=certificate(law.lot);
    forms.send(3,invalid);
    forms.run(*brake,&table);
    assert(forms.take<BendRecord>(0).thickness==law.thickness);
    // Actual sequential blank certificates gate the motion card. Wrong-form stock stays in custody;
    // two other heats of the same prepared form retain their own ductility, yield, lot and serial.
    auto selected_law=law;
    selected_law.version=5;
    selected_law.nose_radius=law.thickness*.5*(1./law.elongation-1.);
    selected_law.bends={{0.,0.,selected_law.nose_radius}};
    selected_law.stock={"a36","a36-blank-1.2x600","ASTM A36",.0012,.6,.6,250.};
    auto selected_settings=settings;
    selected_settings.certifies_blanks=true;
    selected_settings.bends_per_job=1;
    configure(*brake,selected_law);configure(*output,selected_settings);
    fields={};
    Ports selected, receipts;
    selected.available[0]=selected.available[2]=receipts.available[9]=receipts.available[1]=true;
    CabinetRecord weak, strong;
    for (int i=0;i<64&&(!weak.kind||!strong.kind);++i) {
        auto c=certificate("alternate-"+std::to_string(i));
        if (c.prop[2]<23.)weak=c;else if(c.prop[2]>23.)strong=c;
    }
    assert(weak.kind&&strong.kind);
    SheetBlank wrong_shape{801}, weak_blank{802}, strong_blank{803};
    assert(cabinet_put(wrong_shape.lot,"wrong-shape")&&cabinet_put(weak_blank.lot,cabinet_text(weak.lot))&&
           cabinet_put(strong_blank.lot,cabinet_text(strong.lot)));
    receipts.send(8,wrong_shape);receipts.send(8,weak_blank);receipts.send(8,strong_blank);
    receipts.run(*output,&table);
    assert(fields.available==0.);
    const auto select=[&](const SheetBlank& expected,CabinetRecord record) {
        const auto blank=receipts.take<SheetBlank>(9);
        assert(blank.serial==expected.serial&&cabinet_text(blank.lot)==cabinet_text(expected.lot));
        selected.send(4,blank);selected.run(*brake,&table);
        const auto order=selected.take<CabinetQuery>(2);
        assert(order.ticket==std::int64_t(blank.serial)&&cabinet_text(order.key)==cabinet_text(blank.lot));
        selected.send(3,CabinetAnswer{order.ticket,0,0,1,record});selected.run(*brake,&table);
    };
    auto wrong=certificate("wrong-shape");wrong.stock.dimensions[std::size_t(StockDimension::width)]=.5;
    select(wrong_shape,wrong);
    assert(selected.outputs[5].empty()&&fields.available==0.);
    reload_row(*brake); // certificate received but permission FIFO still blocked
    selected.available[5]=true;selected.run(*brake,&table);
    const auto refusal=selected.take<SheetCertificateReceipt>(5);
    assert(refusal.blank.serial==wrong_shape.serial&&!refusal.accepted);
    receipts.send(10,refusal);receipts.run(*output,&table);
    assert(fields.available==0.);
    double wear_before=0.;
    for (const auto& pair : {std::pair{weak_blank,weak},std::pair{strong_blank,strong}}) {
        select(pair.first,pair.second);
        const auto permission=selected.take<SheetCertificateReceipt>(5);
        assert(permission.accepted&&permission.blank.serial==pair.first.serial);
        receipts.send(10,permission);receipts.run(*output,&table);
        assert(fields.available==fields.completed+1.);
        reload_row(*output);reload_row(*brake);
        fields.pos[4]=1.5707963267948966;selected.run(*brake,&table);
        fields.pos[4]=0.;selected.run(*brake,&table);
        const auto bend=selected.take<BendRecord>(0);
        const auto expected_wear=wear_before+law.wear_per_stroke*pair.second.prop[0]/250.;
        assert(std::abs(bend.wear-expected_wear)<1.e-20&&bend.elongation==pair.second.prop[2]/100.);
        wear_before=bend.wear;
        assert(bool(bend.cracked)==(pair.second.prop[2]<23.));
        receipts.send(6,bend);++fields.completed;receipts.run(*output,&table);
        for (std::size_t i=0;i<(bend.cracked?2u:1u);++i) {
            const auto unit=receipts.take<UnitOrder>(1);
            assert(cabinet_text(unit.lot)==cabinet_text(pair.first.lot)&&
                cabinet_text(unit.object).find("/from-SN"+std::to_string(pair.first.serial)+"/")!=std::string::npos);
            assert(cabinet_text(unit.model)==(bend.cracked?"cracked-blank":"folded-case"));
        }
        receipts.run(*output,&table); // select the following physical blank only after the prior result
    }
    assert(fields.available==fields.completed&&receipts.outputs[9].empty());
    // Old saved brakes keep the packet width already declared by their wires.
    for (unsigned version : {1u,2u}) {
        law.version=version;
        configure(*brake,law);
        assert(brake->row_port_count()==2);
        fields.pos[4]=1.;
        wear.run(*brake,&table);
        fields.pos[4]=0.;
        wear.run(*brake,&table);
        assert(wear.outputs[0].front().size()==(version==1 ? legacy_bend_record_size : v2_bend_record_size));
        wear.outputs[0].pop_front();
    }
}
