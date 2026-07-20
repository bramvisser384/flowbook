#pragma once

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "lob/messages.hpp"

namespace lob {

// On-disk container for a day's worth of messages: a tiny fixed header
// followed by a flat array of 48-byte Message records. No compression, no
// framing per-record -- the whole point is that replay can read the file
// (or mmap it) and treat it directly as `const Message*`.
#pragma pack(push, 1)
struct MessageLogHeader {
    char magic[4] = {'L', 'O', 'B', 'M'};
    std::uint32_t version = 1;
    SymbolId symbol = 0;
    std::uint64_t count = 0;
};
#pragma pack(pop)
static_assert(sizeof(MessageLogHeader) == 20, "keep header layout stable");

inline void write_message_log(const std::string& path, SymbolId symbol,
                               const std::vector<Message>& msgs) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("cannot open for write: " + path);
    MessageLogHeader hdr;
    hdr.symbol = symbol;
    hdr.count = msgs.size();
    std::fwrite(&hdr, sizeof(hdr), 1, f);
    if (!msgs.empty()) std::fwrite(msgs.data(), sizeof(Message), msgs.size(), f);
    std::fclose(f);
}

inline std::vector<Message> read_message_log(const std::string& path, SymbolId* symbol_out = nullptr) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open for read: " + path);
    MessageLogHeader hdr;
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1) {
        std::fclose(f);
        throw std::runtime_error("truncated header: " + path);
    }
    if (hdr.magic[0] != 'L' || hdr.magic[1] != 'O' || hdr.magic[2] != 'B' || hdr.magic[3] != 'M') {
        std::fclose(f);
        throw std::runtime_error("bad magic in: " + path);
    }
    std::vector<Message> msgs(hdr.count);
    if (hdr.count > 0) {
        std::size_t got = std::fread(msgs.data(), sizeof(Message), hdr.count, f);
        if (got != hdr.count) {
            std::fclose(f);
            throw std::runtime_error("truncated body: " + path);
        }
    }
    std::fclose(f);
    if (symbol_out) *symbol_out = hdr.symbol;
    return msgs;
}

} // namespace lob
