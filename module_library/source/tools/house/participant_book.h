#pragma once
// One private in-game instrument per row. Only the authorizing Safe connects
// here. A client must never get a wire to these two inputs.
#include <array>
#include <cstdint>

struct ITool;
namespace studio::machines {
namespace participant {
using Amount = std::uint64_t;
using Owner = std::array<char,64>;  // the admitted Safe identity, NUL padded
// The Safe's compiled law represents integer cents exactly below 2^53.
inline constexpr Amount max_amount = (Amount{1} << 53) - 1;
enum Side : Amount { bid = 1, ask = 2, cancel = 3 };
struct Order {
    // Sequence is a durable, increasing number assigned by the shared Safe.
    // Hold is cents for a bid, owned lots for an ask. Cancellation sets
    // only sequence, side, target and owner.
    Amount sequence{}, side{}, lots{}, cents_per_lot{}, target{}, hold{};
    Owner owner{};
    bool operator==(const Order&) const = default;
};
enum EventKind : Amount {
    fill = 1, ready = 2, cancelled = 3, committed = 4, aborted = 5,
    invalid = 6, stale = 7, not_owned = 8, self_trade = 9, capacity = 10, overflow = 11
};
struct Event {
    // A fill names its resting maker. The price is the maker's limit.
    // Released is the incoming buyer's price improvement in cents, or
    // the unfilled hold released by a cancellation. Remaining is maker
    // lots on fill, taker lots on ready, and zero on cancellation.
    Amount sequence{}, kind{}, maker_sequence{}, lots{}, cents_per_lot{}, cents{}, released{}, remaining{};
    Owner owner{}, maker{};
    bool operator==(const Event&) const = default;
};
struct Decision {
    // 0 abort after durable release, 1 accept after durable settlement,
    // 2 replay the current proposal from the first fill after reconnect.
    Amount sequence{}, commit{};
};
static_assert(sizeof(Order) == 112 && sizeof(Event) == 192 && sizeof(Decision) == 16);
}
ITool* make_participant_book();
}  // namespace studio::machines
