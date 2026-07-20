#pragma once

#include <cstdint>

// ---------------------------------------------------------------------------
// ITCH-style message schema
//
// This is a simplified, fixed-width, POD ("plain old data") re-encoding of
// the message types found in NASDAQ TotalView-ITCH 5.0:
//   https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
//
// Real ITCH is a variable-length, big-endian binary protocol with dozens of
// message types. We keep only the subset needed to reconstruct a price-time
// priority order book and to drive a market-making strategy:
//
//   MsgType::Add      - new resting limit order            (ITCH 'A'/'F')
//   MsgType::Cancel    - reduce/cancel remaining size of an  (ITCH 'X'/'D')
//                        existing order
//   MsgType::Replace   - cancel-replace: old order id is     (ITCH 'U')
//                        removed, a new order id + price/qty
//                        is added at the back of its new
//                        price level's queue
//   MsgType::Execute   - existing resting order is filled    (ITCH 'E'/'C')
//                        (fully or partially) by an incoming
//                        aggressor; also emitted for the
//                        aggressor side as a synthetic trade
//   MsgType::Trade     - non-displayable trade (no book       (ITCH 'P')
//                        impact), included for completeness
//
// Every message is a fixed-size 32-byte struct (no padding surprises since
// we explicitly control field widths/order), which lets the replay loop
// treat a message log file as a flat, mmap-able array of records instead of
// having to parse a variable-length wire format. This is a deliberate
// deviation from the real ITCH wire format in exchange for hot-path
// performance -- seek/skip is O(1)*sizeof(Message) and there is no framing
// or endianness conversion at replay time.
//
// Prices are integer ticks (price * 10000, i.e. fixed-point with 4 decimal
// digits) to avoid floating point comparisons in the matching engine.
// Timestamps are nanoseconds since the start of the trading day.
// ---------------------------------------------------------------------------

namespace lob {

using OrderId = std::uint64_t;
using Price = std::int64_t;   // fixed point, 1 unit = 1e-4 currency units
using Qty = std::uint32_t;
using Timestamp = std::uint64_t; // nanoseconds since session start
using SymbolId = std::uint32_t;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

enum class MsgType : std::uint8_t {
    Add = 0,
    Cancel = 1,
    Replace = 2,
    Execute = 3,
    Trade = 4,
};

// 32-byte fixed-width POD message record.
#pragma pack(push, 1)
struct Message {
    Timestamp ts;        // 8 bytes - nanoseconds since session start
    OrderId order_id;    // 8 bytes - id referenced by Cancel/Replace/Execute
    OrderId new_order_id;// 8 bytes - Replace only: id of the replacement order
    Price price;         // 8 bytes - Add/Replace: limit price. Execute: fill price
    Qty qty;             // 4 bytes - Add/Replace: order size. Cancel: qty removed.
                          //           Execute: qty filled. Trade: qty traded.
    SymbolId symbol;     // 4 bytes
    MsgType type;         // 1 byte
    Side side;            // 1 byte - side of the resting order being referenced
    std::uint8_t _pad[6]{}; // pad to 48 bytes, keeps struct 8-byte aligned
};
#pragma pack(pop)

static_assert(sizeof(Message) == 48, "Message must stay a stable fixed-size POD record");

} // namespace lob
