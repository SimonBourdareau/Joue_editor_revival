#pragma once
#include <string>

#include "joue/bytes.hpp"

namespace joue {

// A .jouemod file: a zip archive (entries stored, not compressed) with the layout of a module (layout.bin), a short description
// (info.txt) and, when there is one, the print of the layout (print.pdf).
struct ModuleBundle {
    Bytes layout;
    std::string info;
    std::string pdf;
};

bool looksLikeBundle(const Bytes& data);
Bytes writeBundle(const ModuleBundle& bundle);
// Throws std::runtime_error when the data is not a bundle of this program or has no layout.
ModuleBundle readBundle(const Bytes& data);

// True when the layout is a manufacturer's (its type is known and its records have the factory structure): such a layout is not put in a bundle.
bool isManufacturerLayout(const Bytes& layout);

}  // namespace joue
