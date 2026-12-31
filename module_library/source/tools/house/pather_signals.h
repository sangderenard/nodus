#pragma once
#include <array>
#include <cstdint>

namespace studio::navigation {
// Room and portal numbers are the traversal's module and edge ordinals.
struct Position {
    double x,y,z,height;
    double lift_height{};
    int lift_motion{};
    bool keyed{},aboard{},bottom{},top{},open{},live{};
};
struct ActorNavigation {
    Position position{};
    std::int32_t room{-1};
    std::uint32_t flags{}; // map_console::Flag; authoritative actor admission
    bool present{};
};
struct Query { std::uint64_t ticket; int room, entry, exit; };
struct Answer { std::uint64_t ticket; double metres; }; // negative if unreachable
// A decision selects an adjacent authored portal from the observed room.
// The result is a byte tensor: header followed by count XYZ triples of
// float64 foot positions. A caller executes the route through Walk / Collide.
struct JourneyRequest { std::uint64_t ticket; int room, portal; std::uint64_t source_node{}; };
// A separate native order for a scene click from a trusted panorama node.
// The pather resolves the ray to an authored face; the client supplies no destination. An order may instead name a machine
// of the house's object list (the package's photo_subject lines, in their order): `object` is its place there.
enum class ObjectSide : std::uint32_t { selected, opposite };
struct ObjectJourneyRequest {
    std::uint64_t ticket{},source_node{};
    std::int32_t room{-1};
    ObjectSide side{ObjectSide::selected};
    std::array<double,3> direction{};
    std::int32_t object{-1};
    std::uint32_t reserved{};
    bool operator==(const ObjectJourneyRequest&) const = default;
};
static_assert(sizeof(ObjectJourneyRequest)==56);
enum class JourneyAction : std::int32_t { blocked, approach_portal, approach_button, cancelled, approach_object, stationary_node, approach_node };
struct FpsDestination {
    std::uint64_t ticket{};
    std::int32_t room{-1}, object{-1};
};
static_assert(sizeof(FpsDestination)==16);
// Only the player controller supplies a seat and its current observation.
// The session distinguishes routes planned before a disconnect.
struct PlayerJourneySeat {
    std::array<char,64> identity{};
    std::uint64_t session{};
    bool operator==(const PlayerJourneySeat&) const = default;
};
struct PlayerJourneyRequest {
    PlayerJourneySeat seat{};
    FpsDestination destination{};
    Position position{};
};
struct JourneyHeader {
    std::uint64_t ticket{};
    int room{}, portal{}, destination_room{-1};
    JourneyAction action{JourneyAction::blocked};
    std::uint64_t count{};
    std::array<double,3> threshold{};
    std::array<double,3> departure_eye{};
    char object[128]{}; // native authored identity, only populated for an object journey
};
struct JourneyResult {
    std::uint64_t ticket{};
    std::int32_t room{}, portal{};
    std::uint32_t status{}; // 1 reached waypoint, 0 blocked
    JourneyAction action{};
    // The actual eye at completion, not the requested threshold. Retained
    // while the arrival's surrounding capture is outstanding.
    std::array<double,3> eye{};
    std::int32_t arrival_room{-1};
    std::uint32_t reserved{};
};
struct PlayerJourneyResult {
    PlayerJourneySeat seat{};
    JourneyResult result{};
};
// One lossless Resident wire carries observations and terminal receipts.
// Keeping the receipt attached to the observed pose preserves FIFO order.
struct ResidentNavigationReport {
    ActorNavigation actor{};
    JourneyResult result{};
    bool completed{};
};
// The Resident plan tensor starts with this discriminator. Its payload is
// either the existing JourneyHeader and XYZ array, or the actual HalSupply.
enum class ResidentJourneyKind : std::uint32_t { plan, supply };
struct JourneyTick {
    std::uint64_t ticket{};
    double seconds{}; // simulation interval represented by the recorded frame
    std::uint32_t cancel{}, reserved{};
};
inline constexpr double recorded_frame_seconds=1./25.;
struct Decision {
    std::int32_t portal{}, destination{};
    std::uint32_t available{};
    char name[44]{};
};
struct Decisions {
    std::int32_t room{-1}, count{};
    char name[44]{};
    std::array<Decision,32> exits{};
};
struct DecisionQuery { std::uint64_t ticket{}; std::int32_t room{-1}; std::uint32_t reserved{}; };
struct DecisionAnswer { std::uint64_t ticket{}; Decisions page{}; std::uint32_t reserved{}; };
static_assert(sizeof(DecisionQuery)==16 && sizeof(DecisionAnswer)==1856);
struct Destination { char name[36]{}; float metres{}; };
struct Sign {
    std::array<double,3> threshold{};
    char heading[44]{};
    std::array<Destination,3> onward{};
};
struct Signs {
    int count{};
    std::array<Sign,16> panels{};
};
// The PCB edge pins carry these records as 64-bit words.
static_assert(sizeof(Query)==24 && sizeof(Answer)==16 && sizeof(Signs)==385*8);
inline constexpr int raster_signs=42;
} // namespace studio::navigation
