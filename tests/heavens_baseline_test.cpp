#include "house/board_timing_card.h"
#include "house/heavens_clouds.h"
#include "house/heavens_ephemeris.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string>

using namespace studio::machines;

namespace {
struct Fields {
    std::map<std::string,std::vector<double>> values;
    ToolTableObject object{
        this,nullptr,
        [](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
            auto& values=static_cast<Fields*>(host)->values;
            const auto it=values.find(name);
            if (it==values.end()) return nullptr;
            *count=it->second.size();
            *storage="float64";
            return it->second.data();
        }
    };
    void add(const char* name,std::size_t size=1) { values.emplace(name,std::vector<double>(size)); }
    double& operator[](const char* name) { return values.at(name).front(); }
};

Fields ephemeris_fields() {
    Fields f;
    for (const auto* name:{"latitude_deg","longitude_deg","heading_deg","days","sun_x","sun_y","sun_z",
            "sun_elevation_deg","sun_azimuth_deg","sun_declination_deg","moon_x","moon_y","moon_z",
            "moon_elevation_deg","moon_azimuth_deg","moon_illuminated","local_sidereal_deg","ephemeris_ask",
            "ephemeris_cloud_cover","ephemeris_rain_mm_h","ephemeris_clock_seconds","ephemeris_clock_opportunity"}) f.add(name);
    return f;
}

Fields cloud_fields() {
    Fields f;
    const auto samples=CloudTexture::height*CloudTexture::width+1;
    for (const auto* name:{"noise","mu","mu_s","nu","transmittance","sun_transmittance","lit","ambient","cloud_near"})
        f.add(name,samples);
    for (const auto* name:{"cover","rain","heavens_cloud_request"}) f.add(name);
    return f;
}

void restore(ITool& destination,ITool& source) {
    MemoryOutputArchive saved;
    assert(source.serialize(saved));
    MemoryInputArchive archive(saved.bytes);
    assert(destination.deserialize(archive));
}

std::uint64_t scalar(double value) {
    const std::uint64_t shape[]{1};
    const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
    assert(tensor && nodus_tensor_write(tensor,0,&value,sizeof(value))==sizeof(value));
    return tensor;
}
}

int main() {
    auto row=std::unique_ptr<ITool>(make_heavens_ephemeris_in());
    // A version-1 authored canvas still accepts its first wall-clock epoch.
    const EphemerisSetup original{{12.,40.,-75.},0.,.25,1.};
    MemoryOutputArchive old;
    house::Writer w{old};
    assert(house::open_settings(w,house::magic("HEPH"),1));
    assert(w(original.vane)(original.epoch_days)(original.period_s)(original.rated_sun_sine).ok);
    MemoryInputArchive old_settings(old.bytes);
    assert(row->deserialize(old_settings));

    auto fields=ephemeris_fields();
    fields.object.host=&fields;
    house_test::Ports pins;
    pins.send(2,NodusShellClock{946814400000000000ll,0}); // J2000 + 1 day
    pins.send(0,ClockSample{3600.,1.});
    pins.send(1,VaneSettings{21.,41.,-73.});
    pins.send(3,SkyWeather{.4,2.});
    pins.run(*row,&fields.object);
    const double expected_days=1.+3600./86400.;
    assert(fields["ephemeris_ask"]==1.);
    assert(std::abs(fields["days"]-expected_days)<1.e-8);

    auto reopened=std::unique_ptr<ITool>(make_heavens_ephemeris_in());
    restore(*reopened,*row);
    auto resumed=ephemeris_fields();
    resumed.object.host=&resumed;
    house_test::Ports next;
    next.send(2,NodusShellClock{946900800000000000ll,0}); // next day on reopening
    next.run(*reopened,&resumed.object);
    assert(resumed["ephemeris_ask"]==1. && resumed["days"]==fields["days"]);
    assert(resumed["heading_deg"]==21. && resumed["latitude_deg"]==41. && resumed["longitude_deg"]==-73.);
    assert(resumed["ephemeris_cloud_cover"]==.4 && resumed["ephemeris_rain_mm_h"]==2.);
    assert(resumed["ephemeris_clock_seconds"]==3600. && resumed["ephemeris_clock_opportunity"]==1.);
    resumed["ephemeris_ask"]=0.;
    next.send(0,ClockSample{0.,2.}); // deliberate move backwards on the existing clock input
    next.run(*reopened,&resumed.object);
    assert(resumed["ephemeris_ask"]==1. && std::abs(resumed["days"]-1.)<1.e-8);

    auto explicit_clock=std::unique_ptr<ITool>(make_heavens_ephemeris_in());
    auto sky_out=std::unique_ptr<ITool>(make_heavens_ephemeris_out());
    EphemerisSetup fixed_clock;
    fixed_clock.period_s=0.;
    MemoryOutputArchive fixed_settings;
    assert(fixed_clock.serialize(fixed_settings));
    MemoryInputArchive fixed_input(fixed_settings.bytes);
    assert(explicit_clock->deserialize(fixed_input));
    auto explicit_fields=ephemeris_fields(); explicit_fields.object.host=&explicit_fields;
    house_test::Ports command, reply;
    reply.available[0]=reply.available[4]=true;
    command.send(2,NodusShellClock{946814400000000000ll,0});
    command.send(0,ClockSample{0.,10.});
    command.run(*explicit_clock,&explicit_fields.object);
    reply.run(*sky_out,&explicit_fields.object);
    const auto initial=reply.take<EnvironmentReading>(4);
    assert(initial.clock.seconds==0. && initial.clock.opportunity==10. && initial.sky.days==reply.take<SkyState>(0).days);
    command.send(0,ClockSample{10.,std::numeric_limits<double>::quiet_NaN()});
    command.send(0,ClockSample{std::numeric_limits<double>::infinity(),11.});
    command.run(*explicit_clock,&explicit_fields.object);
    reply.run(*sky_out,&explicit_fields.object);
    assert(reply.outputs[4].empty());
    command.send(0,ClockSample{.1,12.});
    command.run(*explicit_clock,&explicit_fields.object);
    reply.available[0]=false; // hold the old evaluation while another change arrives
    reply.run(*sky_out,&explicit_fields.object);
    command.send(0,ClockSample{.2,13.});
    command.run(*explicit_clock,&explicit_fields.object);
    reply.available[0]=true;
    reply.run(*sky_out,&explicit_fields.object);
    const auto first=reply.take<EnvironmentReading>(4);
    assert(first.clock.seconds==.1 && first.clock.opportunity==12. && first.sky.days==reply.take<SkyState>(0).days);
    command.run(*explicit_clock,&explicit_fields.object);
    reply.run(*sky_out,&explicit_fields.object);
    const auto last=reply.take<EnvironmentReading>(4);
    assert(last.clock.seconds==.2 && last.clock.opportunity==13. && last.sky.days>first.sky.days);
    assert(last.sky.days==reply.take<SkyState>(0).days);
    command.run(*explicit_clock,&explicit_fields.object);
    reply.run(*sky_out,&explicit_fields.object);
    assert(reply.outputs[4].empty());

    {
        auto live=std::unique_ptr<ITool>(make_heavens_ephemeris_in());
        auto setup=fixed_clock;
        setup.follow_shell=true;
        MemoryOutputArchive settings;
        assert(setup.serialize(settings));
        MemoryInputArchive input(settings.bytes);
        assert(live->deserialize(input));
        auto clock_fields=ephemeris_fields();
        clock_fields.object.host=&clock_fields;
        house_test::Ports clock;
        clock.send(2,NodusShellClock{946814400000000000ll,0}); // J2000 + 1 day
        clock.run(*live,&clock_fields.object);
        assert(clock_fields["ephemeris_ask"]==1. && std::abs(clock_fields["days"]-1.)<1.e-8);
        clock_fields["ephemeris_ask"]=0.;
        clock.send(2,NodusShellClock{946814400010000000ll,10000000});
        clock.run(*live,&clock_fields.object);
        assert(clock_fields["ephemeris_ask"]==0.);
        clock.send(2,NodusShellClock{946836000000000000ll,21600000000000ll});
        clock.run(*live,&clock_fields.object);
        assert(clock_fields["ephemeris_ask"]==1. && std::abs(clock_fields["days"]-1.25)<1.e-8);
        clock_fields["ephemeris_ask"]=0.;
        clock.send(0,ClockSample{3600.,7.});
        clock.run(*live,&clock_fields.object);
        assert(clock_fields["ephemeris_ask"]==1. && std::abs(clock_fields["days"]-(1.+1./24.))<1.e-8);
        clock_fields["ephemeris_ask"]=0.;
        clock.send(2,NodusShellClock{946857600000000000ll,43200000000000ll});
        clock.run(*live,&clock_fields.object);
        assert(clock_fields["ephemeris_ask"]==0.);
    }

    auto clouds=std::unique_ptr<ITool>(make_heavens_clouds_in());
    auto cloud=cloud_fields();
    cloud.object.host=&cloud;
    house_test::Ports weather;
    SkyState sky{};
    sky.sun[1]=.5;
    weather.send(0,sky);
    weather.send(1,scalar(.6));
    weather.send(2,scalar(3.));
    weather.send(3,ClockSample{3600.,1.});
    weather.run(*clouds,&cloud.object);
    assert(cloud["cover"]==.6 && cloud["rain"]==3. && cloud["heavens_cloud_request"]==1.);
    auto reopened_clouds=std::unique_ptr<ITool>(make_heavens_clouds_in());
    restore(*reopened_clouds,*clouds);
    auto restored_cloud=cloud_fields();
    restored_cloud.object.host=&restored_cloud;
    house_test::Ports saved_weather;
    saved_weather.send(0,sky);
    saved_weather.run(*reopened_clouds,&restored_cloud.object);
    assert(restored_cloud["heavens_cloud_request"]==1.);
    assert(restored_cloud["cover"]==.6 && restored_cloud["rain"]==3.);
    assert(restored_cloud.values["noise"]==cloud.values["noise"]);
    restored_cloud["heavens_cloud_request"]=0.;
    saved_weather.send(3,ClockSample{0.,2.});
    saved_weather.run(*reopened_clouds,&restored_cloud.object);
    assert(restored_cloud["heavens_cloud_request"]==1.);
    assert(restored_cloud.values["noise"]!=cloud.values["noise"]);
    restored_cloud["heavens_cloud_request"]=0.;
    const auto previous_nu=restored_cloud.values["nu"];
    sky.sun[0]=.5; // same elevation, different azimuth
    saved_weather.send(0,sky);
    saved_weather.run(*reopened_clouds,&restored_cloud.object);
    assert(restored_cloud["heavens_cloud_request"]==1. && restored_cloud.values["nu"]!=previous_nu);
}
