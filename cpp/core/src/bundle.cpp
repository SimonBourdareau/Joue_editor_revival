#include "joue/bundle.hpp"

#include <array>
#include <cstdint>
#include <stdexcept>

#include "joue/instrumentmodule.hpp"

namespace joue {
namespace {

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void put16(Bytes& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void put32(Bytes& out, std::uint32_t v) {
    put16(out, v & 0xFFFF);
    put16(out, v >> 16);
}

std::uint32_t get16(const Bytes& in, std::size_t at) {
    if (at + 2 > in.size()) throw std::runtime_error("The file is cut short.");
    return static_cast<std::uint32_t>(in[at]) | (static_cast<std::uint32_t>(in[at + 1]) << 8);
}

std::uint32_t get32(const Bytes& in, std::size_t at) { return get16(in, at) | (get16(in, at + 2) << 16); }

struct Entry {
    std::string name;
    Bytes data;
};

}  // namespace

bool looksLikeBundle(const Bytes& data) { return data.size() >= 4 && data[0] == 'P' && data[1] == 'K' && data[2] == 3 && data[3] == 4; }

Bytes writeBundle(const ModuleBundle& bundle) {
    std::vector<Entry> entries;
    entries.push_back({"layout.bin", bundle.layout});
    entries.push_back({"info.txt", Bytes(bundle.info.begin(), bundle.info.end())});
    if (!bundle.pdf.empty()) entries.push_back({"print.pdf", Bytes(bundle.pdf.begin(), bundle.pdf.end())});
    Bytes out, directory;
    for (const Entry& entry : entries) {
        std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        std::uint32_t crc = crc32(entry.data.data(), entry.data.size());
        std::uint32_t size = static_cast<std::uint32_t>(entry.data.size());
        put32(out, 0x04034B50u);
        put16(out, 20);
        put16(out, 0x0800);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0x21);
        put32(out, crc);
        put32(out, size);
        put32(out, size);
        put16(out, static_cast<std::uint32_t>(entry.name.size()));
        put16(out, 0);
        out.insert(out.end(), entry.name.begin(), entry.name.end());
        out.insert(out.end(), entry.data.begin(), entry.data.end());
        put32(directory, 0x02014B50u);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, 0x0800);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0x21);
        put32(directory, crc);
        put32(directory, size);
        put32(directory, size);
        put16(directory, static_cast<std::uint32_t>(entry.name.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, offset);
        directory.insert(directory.end(), entry.name.begin(), entry.name.end());
    }
    std::uint32_t directoryAt = static_cast<std::uint32_t>(out.size());
    out.insert(out.end(), directory.begin(), directory.end());
    put32(out, 0x06054B50u);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put32(out, static_cast<std::uint32_t>(directory.size()));
    put32(out, directoryAt);
    put16(out, 0);
    return out;
}

ModuleBundle readBundle(const Bytes& data) {
    if (!looksLikeBundle(data)) throw std::runtime_error("This is not a .jouemod file.");
    std::size_t end = 0;
    bool found = false;
    for (std::size_t at = data.size() >= 22 ? data.size() - 22 : 0; ; --at) {
        if (at + 4 <= data.size() && get32(data, at) == 0x06054B50u) {
            end = at;
            found = true;
            break;
        }
        if (at == 0 || data.size() - at > 65557) break;
    }
    if (!found) throw std::runtime_error("The file is cut short.");
    std::size_t count = get16(data, end + 10);
    std::size_t at = get32(data, end + 16);
    ModuleBundle bundle;
    bool haveLayout = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (get32(data, at) != 0x02014B50u) throw std::runtime_error("The file is damaged.");
        std::uint32_t method = get16(data, at + 10), crc = get32(data, at + 16), size = get32(data, at + 24);
        std::size_t nameLength = get16(data, at + 28), extraLength = get16(data, at + 30), commentLength = get16(data, at + 32);
        std::size_t local = get32(data, at + 42);
        if (at + 46 + nameLength > data.size()) throw std::runtime_error("The file is cut short.");
        std::string name(data.begin() + static_cast<std::ptrdiff_t>(at + 46), data.begin() + static_cast<std::ptrdiff_t>(at + 46 + nameLength));
        at += 46 + nameLength + extraLength + commentLength;
        if (name != "layout.bin" && name != "info.txt" && name != "print.pdf") continue;
        if (method != 0) throw std::runtime_error("The file is compressed: only files made by this program can be opened.");
        if (get32(data, local) != 0x04034B50u) throw std::runtime_error("The file is damaged.");
        std::size_t start = local + 30 + get16(data, local + 26) + get16(data, local + 28);
        if (start + size > data.size()) throw std::runtime_error("The file is cut short.");
        Bytes content(data.begin() + static_cast<std::ptrdiff_t>(start), data.begin() + static_cast<std::ptrdiff_t>(start + size));
        if (crc32(content.data(), content.size()) != crc) throw std::runtime_error("The file is damaged (checksum).");
        if (name == "layout.bin") {
            bundle.layout = content;
            haveLayout = true;
        } else if (name == "info.txt") {
            bundle.info.assign(content.begin(), content.end());
        } else {
            bundle.pdf.assign(content.begin(), content.end());
        }
    }
    if (!haveLayout) throw std::runtime_error("The file holds no layout.");
    return bundle;
}

bool isManufacturerLayout(const Bytes& layout) {
    if (layout.empty()) return false;
    const ModuleBindings* bindings = moduleBindings(layout[0]);
    return bindings && structureMatches(*bindings, layout);
}

}  // namespace joue
