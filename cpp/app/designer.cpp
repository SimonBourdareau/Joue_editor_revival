#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#endif
#include "designer.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <iterator>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_stdlib.h"
#include "blobdraw.hpp"
#include "joue/bundle.hpp"
#include "joue/moduleart.hpp"
#include "joue/printout.hpp"
#include "joue/i18n.hpp"
#include "joue/modulewrite.hpp"
#include "joue/moduleart.hpp"

using joue::i18n::tr;

namespace {

using joue::Box;

const std::uint8_t ToolTypes[] = {0, joue::element::Pad, joue::element::Key, joue::element::Strip, joue::element::String, joue::element::Area, joue::element::Button};
const char* ToolNames[] = {"Select", "Pad", "Key", "Strip", "String", "Area", "Button"};
const int KnownTypes[] = {1, 3, 5, 6, 7, 9, 10, 12, 14, 17, 22, 23, 24, 25, 27};

Box defaultSize(std::uint8_t type, int x, int y) {
    switch (type) {
        case joue::element::Key: return {x, y, 12, 60};
        case joue::element::Strip: return {x, y, 40, 8};
        case joue::element::String: return {x, y, 100, 9};
        case joue::element::Area: return {x, y, 30, 30};
        default: return {x, y, 14, 14};
    }
}

}  // namespace

void Designer::touchSelect(int index) {
    if (index >= 0 && index < static_cast<int>(design_.count()) && design_.hasBox(static_cast<std::size_t>(index))) pickOnly(index);
}

void Designer::clearPicks() {
    picked_.clear();
    selected_ = -1;
}

void Designer::pickOnly(int index) {
    picked_.clear();
    selected_ = index;
    if (index >= 0) picked_.push_back(index);
}

bool Designer::isPicked(int index) const { return std::find(picked_.begin(), picked_.end(), index) != picked_.end(); }

void Designer::addPick(int index) {
    if (index < 0) return;
    if (!isPicked(index)) {
        picked_.push_back(index);
        std::sort(picked_.begin(), picked_.end());
    }
    selected_ = index;
}

void Designer::togglePick(int index) {
    if (index < 0) return;
    auto it = std::find(picked_.begin(), picked_.end(), index);
    if (it == picked_.end()) {
        addPick(index);
        return;
    }
    picked_.erase(it);
    if (selected_ == index) selected_ = picked_.empty() ? -1 : picked_.back();
}

Designer::Snapshot Designer::snapshot() const { return {design_.toBytes(), design_.slots()}; }

void Designer::restore(const Snapshot& s) {
    design_ = joue::Design::fromBytes(s.data);
    design_.setSlots(s.slots);
    picked_.erase(std::remove_if(picked_.begin(), picked_.end(), [&](int i) { return i >= static_cast<int>(design_.count()) || !design_.hasBox(static_cast<std::size_t>(i)); }), picked_.end());
    if (selected_ >= static_cast<int>(design_.count()) || !isPicked(selected_)) selected_ = picked_.empty() ? -1 : picked_.back();
    scriptLoaded_ = false;
}

void Designer::pushUndo() {
    undo_.push_back(snapshot());
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
    dirty_ = true;
}

void Designer::undo() {
    if (undo_.empty()) return;
    redo_.push_back(snapshot());
    restore(undo_.back());
    undo_.pop_back();
    dirty_ = true;
}

void Designer::redo() {
    if (redo_.empty()) return;
    undo_.push_back(snapshot());
    restore(redo_.back());
    redo_.pop_back();
    dirty_ = true;
}

void Designer::newDesign(int slots) {
    design_ = joue::Design(slots);
    undo_.clear();
    redo_.clear();
    clearPicks();
    dirty_ = false;
    scriptLoaded_ = false;
    status_ = "New empty module on " + std::to_string(slots) + (slots == 1 ? " slot." : " slots.");
}

void Designer::newFromOriginal(int index) {
    const std::vector<joue::OriginalLayout>& originals = joue::originalLayouts();
    if (index < 0 || index >= static_cast<int>(originals.size())) return;
    design_ = joue::Design::fromBytes(originals[static_cast<std::size_t>(index)].bytes);
    path_.clear();
    undo_.clear();
    redo_.clear();
    clearPicks();
    dirty_ = false;
    scriptLoaded_ = false;
    status_ = "Opened an original layout: change it if you want, then write it to a tag.";
}

bool Designer::openFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        status_ = "Cannot open " + path;
        return false;
    }
    joue::Bytes bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    try {
        if (joue::looksLikeBundle(bytes)) bytes = joue::readBundle(bytes).layout;
        design_ = joue::Design::fromBytes(bytes);
    } catch (const std::exception& e) {
        status_ = std::string("Not a module blob: ") + e.what();
        return false;
    }
    path_ = path;
    undo_.clear();
    redo_.clear();
    clearPicks();
    dirty_ = false;
    scriptLoaded_ = false;
    status_ = "Opened " + path + " (" + std::to_string(bytes.size()) + " bytes, " + std::to_string(design_.count()) + " elements).";
    return true;
}

bool Designer::openBlob(const joue::Bytes& blob, const std::string& savePath, const std::string& source) {
    try {
        design_ = joue::Design::fromBytes(blob);
    } catch (const std::exception& e) {
        status_ = std::string("Not a module blob: ") + e.what();
        return false;
    }
    path_ = savePath;
    undo_.clear();
    redo_.clear();
    clearPicks();
    dirty_ = false;
    scriptLoaded_ = false;
    open = true;
    status_ = "Opened " + source + " (" + std::to_string(blob.size()) + " bytes, " + std::to_string(design_.count()) + " elements). Save writes " + savePath + ".";
    return true;
}

bool Designer::saveFile(const std::string& path) {
    for (const auto& line : design_.problems()) {
        if (line.rfind("Error", 0) == 0) {
            status_ = "Not saved: " + line;
            return false;
        }
    }
    if (std::filesystem::path(path).extension() == ".jouemod") return saveBundle(path);
    std::ofstream out(path, std::ios::binary);
    joue::Bytes bytes = design_.toBytes();
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        status_ = "Cannot write " + path;
        return false;
    }
    path_ = path;
    dirty_ = false;
    status_ = "Saved " + path + " (" + std::to_string(bytes.size()) + " bytes).";
    return true;
}

int Designer::snapTo(float value) const { return static_cast<int>(std::lround(value / static_cast<float>(snap_))) * snap_; }

void Designer::draw() {
    if (!open) return;
    float scale = ImGui::GetFontSize() / 15.0f;
    ImGui::SetNextWindowSize(ImVec2(1180 * scale, 760 * scale), ImGuiCond_FirstUseEver);
    std::string title = std::string(tr("Module designer")) + (dirty_ ? " *" : "") + "###designer";
    if (!ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_MenuBar)) {
        ImGui::End();
        return;
    }
    drawToolbar();
    ImGui::Separator();
    float inspectorWidth = 360.0f * scale;
    float spacing = ImGui::GetStyle().ItemSpacing.x;
    ImGui::BeginChild("designerCanvas", ImVec2(-(inspectorWidth + spacing), 0), ImGuiChildFlags_Borders);
    drawCanvas();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("designerInspector", ImVec2(0, 0));
    drawInspector();
    ImGui::EndChild();
    ImGui::End();
}

void Designer::drawNewItems() {
    for (int slots = 1; slots <= 3; ++slots) {
        char label[96];
        std::snprintf(label, sizeof label, slots == 1 ? tr("%d slot (%d mm)") : tr("%d slots (%d mm)"), slots, slots * 90);
        if (ImGui::MenuItem(label)) newDesign(slots);
    }
    ImGui::Separator();
    ImGui::TextDisabled("%s", tr("From an original:"));
    const std::vector<joue::OriginalLayout>& originals = joue::originalLayouts();
    for (int i = 0; i < static_cast<int>(originals.size()); ++i) {
        const joue::OriginalLayout& original = originals[static_cast<std::size_t>(i)];
        if (ImGui::MenuItem(original.name.c_str())) newFromOriginal(i);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(original.source.c_str()));
    }
    if (slotModule) {
        std::vector<joue::Bytes> seen;
        for (int slot = 1; slot <= 3; ++slot) {
            std::pair<bool, joue::Bytes> found = slotModule(slot);
            if (!found.first || found.second.empty() || std::find(seen.begin(), seen.end(), found.second) != seen.end()) continue;
            if (seen.empty()) {
                ImGui::Separator();
                ImGui::TextDisabled("%s", tr("From the instrument:"));
            }
            seen.push_back(found.second);
            std::string label = joue::moduleName(found.second[0]) + " (" + std::string(tr("slot")) + " " + std::to_string(slot) + ")";
            if (ImGui::MenuItem(label.c_str())) openBlob(found.second, "", "the module in slot " + std::to_string(slot));
        }
    }
    if (savedModules) {
        std::vector<std::pair<std::string, std::string>> saved = savedModules();
        if (!saved.empty()) {
            ImGui::Separator();
            ImGui::TextDisabled("%s", tr("From a saved module:"));
            for (const auto& entry : saved) {
                if (ImGui::MenuItem(entry.first.c_str()) && openFile(entry.second)) path_.clear();
            }
        }
    }
}

void Designer::drawToolbar() {
    float scale = ImGui::GetFontSize() / 15.0f;
    const char* pending = nullptr;
    bool can = canLoadTemporarily && canLoadTemporarily();
    bool tagReady = canWriteTag && canWriteTag();
    const char* deviceHint = nullptr;
    if (!can && playBoard && playBoard()) deviceHint = tr("This board is a Joué Play: its modules can be read but not changed. A Joué Pro is needed to change them.");
    else if (!can) deviceHint = tr("Needs the live instrument open and the Joue connected.");
    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu(tr("File"))) {
            if (ImGui::BeginMenu(tr("New"))) {
                drawNewItems();
                ImGui::EndMenu();
            }
            if (chooseOpen && ImGui::MenuItem(tr("Open..."))) {
                if (auto picked = chooseOpen()) openFile(*picked);
            }
            if (ImGui::MenuItem(tr("Save"), nullptr, false, !path_.empty())) saveFile(path_);
            if (chooseSave && ImGui::MenuItem(tr("Save as..."))) {
                if (auto picked = chooseSave()) saveFile(*picked);
            }
            if (chooseShare && ImGui::MenuItem(tr("Share as .jouemod..."))) {
                if (auto picked = chooseShare()) {
                    std::filesystem::path chosen(*picked);
                    if (chosen.extension() != ".jouemod") chosen.replace_extension(".jouemod");
                    std::string keep = path_;
                    if (!saveFile(chosen.string())) path_ = keep;
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("One file with the layout, a few lines about it and its print, to share. Not for a manufacturer's layout."));
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Print..."))) pending = "print";
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(tr("Print the layout at real size: a PDF with the page in exact millimetres, to print at 100 %%."));
            if (!chooseOpen || !chooseSave) {
                ImGui::Separator();
                ImGui::TextDisabled("%s", tr("File path:"));
                ImGui::SetNextItemWidth(330 * scale);
                ImGui::InputText(tr("##path"), &path_);
                if (ImGui::Button(tr("Open##pathopen"))) {
                    openFile(path_);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button(tr("Save##pathsave"))) {
                    saveFile(path_);
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("Device"))) {
            if (ImGui::MenuItem(tr("Play on the device (temporary)..."), nullptr, false, can)) pending = "temporary";
            if (ImGui::MenuItem(tr("Write to a tag..."), nullptr, false, tagReady)) pending = "write";
            if (ImGui::MenuItem(tr("Erase a tag..."), nullptr, false, tagReady)) pending = "erase";
            ImGui::MenuItem(tr("Send to module"), nullptr, false, false);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", tr("Sending from the designer is not in this version: use Edit on a module in the live window.\nThe file is a module blob, the data a module's tag holds."));
            }
            if (deviceHint) {
                ImGui::Separator();
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 300 * scale);
                ImGui::TextDisabled("%s", deviceHint);
                ImGui::PopTextWrapPos();
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }
    if (pending) {
        if (std::strcmp(pending, "print") == 0) {
            std::filesystem::path pdf(path_);
            pdf.replace_extension(".pdf");
            printPath_ = pdf.string();
            printStatus_.clear();
            ImGui::OpenPopup(tr("Print at real size##printdesign"));
        } else if (std::strcmp(pending, "temporary") == 0) {
            ImGui::OpenPopup(tr("Play on the device (temporary)##temporaryload"));
        } else if (std::strcmp(pending, "write") == 0) {
            tagConfirmed_ = false;
            ImGui::OpenPopup(tr("Write the layout to a blank tag##writetag"));
        } else {
            eraseConfirmed_ = false;
            ImGui::OpenPopup(tr("Erase a tag##erasetag"));
        }
    }
    drawPrintWindow();
    drawTagWindow();
    drawEraseWindow();
    if (ImGui::BeginPopupModal(tr("Play on the device (temporary)##temporaryload"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("Sends this layout to the Joué as a temporary module."));
        ImGui::BulletText("%s", tr("Nothing is written to a module."));
        ImGui::BulletText("%s", tr("It goes to slot 1 after power-up."));
        ImGui::BulletText("%s", tr("Lost at a reset, or when a module is inserted or removed."));
        ImGui::Spacing();
        bool badType = !joue::typeFitsLayout(design_.toBytes());
        bool bad = badType;
        for (const std::string& line : design_.problems()) bad = bad || line.rfind("Error", 0) == 0;
        ImGui::BeginDisabled(bad);
        if (ImGui::Button(tr("Send"))) {
            if (loadTemporarily) loadTemporarily(design_.toBytes());
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        if (bad) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", badType ? tr("This type does not fit the elements: choose Area. The layout is not sent to the board with it.") : tr("The layout has an error (see Check)."));
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::BeginDisabled(undo_.empty());
    if (ImGui::Button(tr("Undo"))) undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(redo_.empty());
    if (ImGui::Button(tr("Redo"))) redo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", "|");
    ImGui::SameLine();
    std::string name = path_.empty() ? std::string(tr("(not saved)")) : std::filesystem::path(path_).filename().string();
    ImGui::TextUnformatted(name.c_str());
    if (!path_.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", path_.c_str());
    std::string line = status_.empty() ? std::string() : joue::i18n::message(status_);
    std::string device = loadStatus ? loadStatus() : std::string();
    if (can && !device.empty()) line += (line.empty() ? "" : "   ·   ") + joue::i18n::message(device);
    if (!line.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", line.c_str());
        if (ImGui::IsItemHovered() && ImGui::CalcTextSize(line.c_str()).x > ImGui::GetContentRegionAvail().x) ImGui::SetTooltip("%s", line.c_str());
    }
}

void Designer::drawCanvas() {
    const bool mirror = joue::MirrorPictures;
    ImGuiIO& io = ImGui::GetIO();
    float width = static_cast<float>(design_.widthMm()), height = static_cast<float>(joue::Design::HeightMm);
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float margin = 6.0f;
    float ppm = std::max(1.0f, std::min(avail.x / (width + 2 * margin), avail.y / (height + 2 * margin)));
    ImVec2 origin = ImGui::GetCursorScreenPos() + ImVec2(margin * ppm, margin * ppm);
    ImGui::InvisibleButton("##surface", avail, ImGuiButtonFlags_MouseButtonLeft);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* list = ImGui::GetWindowDrawList();
    // ctrl, or cmd on a Mac where ctrl-click is a right click, adds to the picking
    const bool add = io.KeyCtrl || io.KeySuper;

    auto toScreenY = [&](float y) { return origin.y + (mirror ? (height - y) : y) * ppm; };
    auto toScreen = [&](float x, float y) { return ImVec2(origin.x + x * ppm, toScreenY(y)); };
    auto toMm = [&](ImVec2 p) { float y = (p.y - origin.y) / ppm; return ImVec2((p.x - origin.x) / ppm, mirror ? height - y : y); };
    auto rectOf = [&](const Box& b) {
        ImVec2 a = toScreen(static_cast<float>(b.x), static_cast<float>(b.y));
        ImVec2 c = toScreen(static_cast<float>(b.x + b.w), static_cast<float>(b.y + b.h));
        return ImVec4(std::min(a.x, c.x), std::min(a.y, c.y), std::max(a.x, c.x), std::max(a.y, c.y));
    };

    list->AddRectFilled(origin, origin + ImVec2(width * ppm, height * ppm), IM_COL32(29, 28, 33, 255), 4.5f * ppm);
    if (grid_) {
        for (int x = 10; x < design_.widthMm(); x += 10) {
            bool slotEdge = x % joue::Design::SlotWidthMm == 0;
            list->AddLine(toScreen(static_cast<float>(x), 0), toScreen(static_cast<float>(x), height), slotEdge ? IM_COL32(120, 120, 140, 160) : IM_COL32(60, 60, 70, 140), slotEdge ? 1.5f : 1.0f);
        }
        for (int y = 10; y < joue::Design::HeightMm; y += 10) list->AddLine(toScreen(0, static_cast<float>(y)), toScreen(width, static_cast<float>(y)), IM_COL32(60, 60, 70, 140));
    }

    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < design_.count(); ++i) {
        if (design_.hasBox(i)) order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return design_.header(a).layer < design_.header(b).layer; });
    drawDesign(list, design_, origin, ppm, mirror, 1.0f);

    // everything picked is outlined; the one the inspector shows also has its handles
    for (int index : picked_) {
        if (index < 0 || !design_.hasBox(static_cast<std::size_t>(index))) continue;
        ImVec4 r = rectOf(design_.box(static_cast<std::size_t>(index)));
        bool primary = index == selected_;
        list->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), IM_COL32(255, 255, 255, 45));
        list->AddRect(ImVec2(r.x, r.y), ImVec2(r.z, r.w), primary ? IM_COL32(15, 190, 255, 255) : IM_COL32(60, 220, 255, 255), 0.0f, 0, 2.0f);
    }
    if (picked_.size() > 1) {
        std::vector<std::size_t> indices(picked_.begin(), picked_.end());
        ImVec4 g = rectOf(design_.bounds(indices));
        list->AddRect(ImVec2(g.x - 3, g.y - 3), ImVec2(g.z + 3, g.w + 3), IM_COL32(255, 255, 255, 170), 0.0f, 0, 1.0f);
        const float mx = (g.x + g.z) * 0.5f, my = (g.y + g.w) * 0.5f;
        const ImVec2 spots[8] = {{g.x, g.y}, {mx, g.y}, {g.z, g.y}, {g.x, my}, {g.z, my}, {g.x, g.w}, {mx, g.w}, {g.z, g.w}};
        for (const ImVec2& spot : spots) list->AddRect(spot - ImVec2(4, 4), spot + ImVec2(4, 4), IM_COL32(255, 255, 255, 230), 0.0f, 0, 1.5f);
    }
    if (picked_.size() <= 1 && selected_ >= 0 && design_.hasBox(static_cast<std::size_t>(selected_))) {
        ImVec4 r = rectOf(design_.box(static_cast<std::size_t>(selected_)));
        for (int hnd = 0; hnd < 4; ++hnd) {
            ImVec2 p((hnd & 1) ? r.z : r.x, (hnd & 2) ? r.w : r.y);
            list->AddRectFilled(p - ImVec2(4, 4), p + ImVec2(4, 4), IM_COL32(15, 190, 255, 255));
        }
    }
    if (swapTarget_ >= 0 && swapTarget_ < static_cast<int>(design_.count()) && design_.hasBox(static_cast<std::size_t>(swapTarget_))) {
        // letting go now would swap the dragged element with this one
        ImVec4 r = rectOf(design_.box(static_cast<std::size_t>(swapTarget_)));
        list->AddRect(ImVec2(r.x - 2, r.y - 2), ImVec2(r.z + 2, r.w + 2), IM_COL32(70, 225, 100, 255), 0.0f, 0, 3.0f);
    }

    // pointer handling
    ImVec2 mouse = toMm(io.MousePos);
    struct Zone {
        int handle = -1;
        int axis = 0;
    };
    // a corner of the element the inspector shows stretches both ways
    auto zoneAt = [&]() -> Zone {
        if (selected_ < 0 || !design_.hasBox(static_cast<std::size_t>(selected_))) return {};
        Box b = design_.box(static_cast<std::size_t>(selected_));
        for (int hnd = 0; hnd < 4; ++hnd) {
            ImVec2 p = toScreen(static_cast<float>(b.x + ((hnd & 1) ? b.w : 0)), static_cast<float>(b.y + ((hnd & 2) ? b.h : 0)));
            if (std::fabs(io.MousePos.x - p.x) <= 7 && std::fabs(io.MousePos.y - p.y) <= 7) return {hnd, 0};
        }
        return {};
    };
    auto elementAt = [&](int skip) -> int {
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            if (static_cast<int>(*it) == skip || design_.blob().elements[*it].type() == joue::element::Glide) continue;
            Box b = design_.box(*it);
            if (mouse.x >= b.x && mouse.x <= b.x + b.w && mouse.y >= b.y && mouse.y <= b.y + b.h) return static_cast<int>(*it);
        }
        return -1;
    };
    struct Target {
        bool valid = false;
        bool group = false;
        int hit = -1;
        Box box{};
        int xEdge = 0;
        int yEdge = 0;
    };
    auto shiftTarget = [&]() -> Target {
        Target t;
        int hit = elementAt(-1);
        if (picked_.size() > 1) {
            std::vector<std::size_t> indices(picked_.begin(), picked_.end());
            Box gb = design_.bounds(indices);
            bool inside = mouse.x >= gb.x && mouse.x <= gb.x + gb.w && mouse.y >= gb.y && mouse.y <= gb.y + gb.h;
            if (inside && (hit < 0 || isPicked(hit))) {
                t.group = true;
                t.hit = hit;
                t.box = gb;
            }
        }
        if (!t.group) {
            if (hit < 0) return t;
            t.hit = hit;
            t.box = design_.box(static_cast<std::size_t>(hit));
        }
        auto side = [](float position, int origin, int size) {
            float f = (position - static_cast<float>(origin)) / static_cast<float>(std::max(1, size));
            return f < 0.3f ? -1 : (f > 0.7f ? 1 : 0);
        };
        t.valid = true;
        t.xEdge = side(mouse.x, t.box.x, t.box.w);
        t.yEdge = side(mouse.y, t.box.y, t.box.h);
        return t;
    };
    auto resizedBox = [&](Box start, int handle, int axis, float dx, float dy) {
        Box b = start;
        if (axis != 2) {
            if (handle & 1) b.w = snapTo(static_cast<float>(start.x + start.w) + dx) - start.x;
            else { b.x = snapTo(static_cast<float>(start.x) + dx); b.w = start.x + start.w - b.x; }
        }
        if (axis != 1) {
            if (handle & 2) b.h = snapTo(static_cast<float>(start.y + start.h) + dy) - start.y;
            else { b.y = snapTo(static_cast<float>(start.y) + dy); b.h = start.y + start.h - b.y; }
        }
        if (b.w < 2) { if (!(handle & 1)) b.x = start.x + start.w - 2; b.w = 2; }
        if (b.h < 2) { if (!(handle & 2)) b.y = start.y + start.h - 2; b.h = 2; }
        return b;
    };
    if (hovered && tool_ == 0 && drag_ == Drag::None) {
        auto diagonal = [&](int xDir, int yDir) {
            int screenY = mirror ? -yDir : yDir;
            return xDir * screenY > 0 ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW;
        };
        if (add) {
            if (elementAt(-1) >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        } else if (io.KeyShift) {
            Target t = shiftTarget();
            if (t.valid) {
                if (t.xEdge != 0 && t.yEdge != 0) ImGui::SetMouseCursor(diagonal(t.xEdge, t.yEdge));
                else if (t.xEdge != 0) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                else if (t.yEdge != 0) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                else ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }
        } else {
            Zone z = zoneAt();
            if (z.handle >= 0) ImGui::SetMouseCursor(diagonal((z.handle & 1) ? 1 : -1, (z.handle & 2) ? 1 : -1));
            else if (elementAt(-1) >= 0) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    if (ImGui::IsItemActivated()) {
        ctrlHit_ = -1;
        swapTarget_ = -1;
        travel_ = 0;
        dragAxis_ = 0;
        if (tool_ > 0 || (io.KeyAlt && !add)) {
            // a tool is chosen, or alt is held: the drag draws a new element
            int tool = tool_ > 0 ? tool_ : lastTool_;
            lastTool_ = tool;
            pushUndo();
            int x = std::max(0, snapTo(mouse.x)), y = std::max(0, snapTo(mouse.y));
            std::size_t index = design_.add(ToolTypes[tool], {x, y, 2, 2});
            if (index < design_.count()) {
                select(static_cast<int>(index));
                dragBox_ = design_.box(index);
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
                dragHandle_ = 3;
                drag_ = Drag::Resize;
                created_ = true;
            } else {
                status_ = "No room for another element (255 at most).";
                undo_.pop_back();
            }
        } else if (add) {
            int hit = elementAt(-1);
            if (hit >= 0) {
                ctrlWasPicked_ = isPicked(hit);
                ctrlHit_ = hit;
                if (!ctrlWasPicked_) addPick(hit);
                pushUndo();
                groupStart_.clear();
                for (int index : picked_) groupStart_.push_back(design_.box(static_cast<std::size_t>(index)));
                selected_ = hit;
                drag_ = Drag::Group;
                dragBox_ = design_.box(static_cast<std::size_t>(hit));
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            } else {
                drag_ = Drag::Band;
                bandAdd_ = true;
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            }
        } else if (io.KeyShift) {
            Target t = shiftTarget();
            if (t.valid && (t.xEdge != 0 || t.yEdge != 0)) {
                pushUndo();
                dragHandle_ = (t.xEdge > 0 ? 1 : 0) | (t.yEdge > 0 ? 2 : 0);
                dragAxis_ = (t.xEdge != 0 && t.yEdge != 0) ? 0 : (t.xEdge != 0 ? 1 : 2);
                dragBox_ = t.box;
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
                if (t.group) {
                    groupStart_.clear();
                    for (int index : picked_) groupStart_.push_back(design_.box(static_cast<std::size_t>(index)));
                    drag_ = Drag::GroupResize;
                } else {
                    select(t.hit);
                    drag_ = Drag::Resize;
                }
            } else if (t.valid) {
                pushUndo();
                if (t.group) {
                    groupStart_.clear();
                    for (int index : picked_) groupStart_.push_back(design_.box(static_cast<std::size_t>(index)));
                    selected_ = t.hit >= 0 ? t.hit : picked_.back();
                    drag_ = Drag::Group;
                } else {
                    select(t.hit);
                    drag_ = Drag::Move;
                }
                dragBox_ = design_.box(static_cast<std::size_t>(selected_));
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            } else {
                select(-1);
                drag_ = Drag::Band;
                bandAdd_ = false;
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            }
        } else {
            Zone z = zoneAt();
            if (z.handle >= 0) {
                pushUndo();
                drag_ = Drag::Resize;
                dragHandle_ = z.handle;
                dragAxis_ = 0;
                dragBox_ = design_.box(static_cast<std::size_t>(selected_));
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            } else {
                int hit = elementAt(-1);
                select(hit);
                if (hit >= 0) {
                    pushUndo();
                    drag_ = Drag::Move;
                    dragBox_ = design_.box(static_cast<std::size_t>(hit));
                } else {
                    drag_ = Drag::Band;
                    bandAdd_ = false;
                }
                dragStartX_ = mouse.x;
                dragStartY_ = mouse.y;
            }
        }
    }
    if (drag_ == Drag::Band && ImGui::IsItemActive()) {
        ImVec2 corner = toScreen(dragStartX_, dragStartY_);
        list->AddRectFilled(corner, io.MousePos, IM_COL32(60, 140, 255, 40));
        list->AddRect(corner, io.MousePos, IM_COL32(90, 170, 255, 220));
    } else if (drag_ == Drag::Group && ImGui::IsItemActive() && !picked_.empty() && groupStart_.size() == picked_.size()) {
        float dx = mouse.x - dragStartX_, dy = mouse.y - dragStartY_;
        travel_ = std::sqrt(dx * dx + dy * dy);
        int ddx = snapTo(static_cast<float>(dragBox_.x) + dx) - dragBox_.x, ddy = snapTo(static_cast<float>(dragBox_.y) + dy) - dragBox_.y;
        int minX = 1 << 20, minY = 1 << 20, maxX = -(1 << 20), maxY = -(1 << 20);
        for (const Box& b : groupStart_) {
            minX = std::min(minX, b.x);
            minY = std::min(minY, b.y);
            maxX = std::max(maxX, b.x + b.w);
            maxY = std::max(maxY, b.y + b.h);
        }
        // the group stops at the edge of the surface as one piece
        ddx = std::max(-minX, std::min(design_.widthMm() - maxX, ddx));
        ddy = std::max(-minY, std::min(joue::Design::HeightMm - maxY, ddy));
        for (std::size_t k = 0; k < picked_.size(); ++k) design_.setBox(static_cast<std::size_t>(picked_[k]), groupStart_[k]);
        std::vector<std::size_t> indices(picked_.begin(), picked_.end());
        design_.moveGroup(indices, ddx, ddy);
    } else if (drag_ == Drag::GroupResize && ImGui::IsItemActive() && !picked_.empty() && groupStart_.size() == picked_.size()) {
        float dx = mouse.x - dragStartX_, dy = mouse.y - dragStartY_;
        Box b = resizedBox(dragBox_, dragHandle_, dragAxis_, dx, dy);
        if (b.x < 0) { b.w += b.x; b.x = 0; }
        if (b.y < 0) { b.h += b.y; b.y = 0; }
        b.w = std::min(b.w, design_.widthMm() - b.x);
        b.h = std::min(b.h, joue::Design::HeightMm - b.y);
        for (std::size_t k = 0; k < picked_.size(); ++k) design_.setBox(static_cast<std::size_t>(picked_[k]), groupStart_[k]);
        std::vector<std::size_t> indices(picked_.begin(), picked_.end());
        design_.resizeGroup(indices, dragBox_, b);
    } else if ((drag_ == Drag::Move || drag_ == Drag::Resize) && ImGui::IsItemActive() && selected_ >= 0) {
        float dx = mouse.x - dragStartX_, dy = mouse.y - dragStartY_;
        Box b = dragBox_;
        if (drag_ == Drag::Move) {
            b.x = snapTo(static_cast<float>(dragBox_.x) + dx);
            b.y = snapTo(static_cast<float>(dragBox_.y) + dy);
            // a shift-drag that went far enough and is over another element would swap the two when let go
            travel_ = std::sqrt(dx * dx + dy * dy);
            swapTarget_ = (io.KeyShift && travel_ >= 8.0f) ? elementAt(selected_) : -1;
        } else if (created_) {
            // a new element spans from where the button went down to where the pointer is, whichever way it is dragged
            int x0 = snapTo(dragStartX_), y0 = snapTo(dragStartY_), x1 = snapTo(mouse.x), y1 = snapTo(mouse.y);
            b = {std::min(x0, x1), std::min(y0, y1), std::max(2, std::abs(x1 - x0)), std::max(2, std::abs(y1 - y0))};
        } else {
            b = resizedBox(dragBox_, dragHandle_, dragAxis_, dx, dy);
        }
        design_.setBox(static_cast<std::size_t>(selected_), b);
    }
    if (drag_ != Drag::None && !ImGui::IsItemActive()) {
        if (drag_ == Drag::Band && std::fabs(mouse.x - dragStartX_) + std::fabs(mouse.y - dragStartY_) >= 1.0f) {
            float x0 = std::min(dragStartX_, mouse.x), x1 = std::max(dragStartX_, mouse.x), y0 = std::min(dragStartY_, mouse.y), y1 = std::max(dragStartY_, mouse.y);
            if (!bandAdd_) clearPicks();
            for (std::size_t i : order) {
                if (design_.blob().elements[i].type() == joue::element::Glide) continue;
                Box b = design_.box(i);
                if (static_cast<float>(b.x) < x1 && static_cast<float>(b.x + b.w) > x0 && static_cast<float>(b.y) < y1 && static_cast<float>(b.y + b.h) > y0) addPick(static_cast<int>(i));
            }
        }
        if (drag_ == Drag::Group && ctrlHit_ >= 0) {
            if (travel_ < 1.0f) {
                if (ctrlWasPicked_) togglePick(ctrlHit_);
                if (!undo_.empty()) undo_.pop_back();
            }
            ctrlHit_ = -1;
        }
        if (drag_ == Drag::Move && swapTarget_ >= 0 && selected_ >= 0) {
            // let go over another element after a long enough shift-drag: the two trade places, each keeping its size and settings
            design_.setBox(static_cast<std::size_t>(selected_), dragBox_);
            if (design_.swapPositions(static_cast<std::size_t>(selected_), static_cast<std::size_t>(swapTarget_))) status_ = "Swapped the two elements.";
            else status_ = "Not swapped: one of them would reach off the surface.";
        }
        if (created_ && selected_ >= 0) {
            Box b = design_.box(static_cast<std::size_t>(selected_));
            if (b.w <= 4 && b.h <= 4) {
                joue::ElementHeader h = design_.header(static_cast<std::size_t>(selected_));
                design_.setBox(static_cast<std::size_t>(selected_), defaultSize(h.type, b.x, b.y));
            }
            tool_ = 0;
        }
        created_ = false;
        swapTarget_ = -1;
        drag_ = Drag::None;
    }

    // keys act while the pointer is over the surface or the window has the focus
    if ((hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows)) && !io.WantTextInput) {
        bool command = io.KeyCtrl || io.KeySuper;
        if (command && ImGui::IsKeyPressed(ImGuiKey_Z)) {
            if (io.KeyShift) redo(); else undo();
        } else if (command && ImGui::IsKeyPressed(ImGuiKey_A)) {
            clearPicks();
            for (std::size_t i : order) addPick(static_cast<int>(i));
            status_ = "Picked all " + std::to_string(picked_.size()) + (picked_.size() == 1 ? " element." : " elements.");
        } else if (command && ImGui::IsKeyPressed(ImGuiKey_C) && !picked_.empty()) {
            clipboard_.clear();
            for (int index : picked_) clipboard_.push_back(design_.blob().elements[static_cast<std::size_t>(index)]);
            pasteCount_ = 0;
            status_ = "Copied " + std::to_string(clipboard_.size()) + (clipboard_.size() == 1 ? " element." : " elements.");
        } else if (command && ImGui::IsKeyPressed(ImGuiKey_V) && !clipboard_.empty()) {
            pushUndo();
            ++pasteCount_;
            std::vector<int> added;
            for (const joue::ElementRecord& record : clipboard_) {
                std::size_t index = design_.paste(record, 4 * pasteCount_, 4 * pasteCount_);
                if (index < design_.count()) added.push_back(static_cast<int>(index));
            }
            if (added.empty()) {
                status_ = "No room for the pasted elements (255 at most).";
                undo_.pop_back();
            } else {
                clearPicks();
                for (int index : added) addPick(index);
            }
        } else if (command && ImGui::IsKeyPressed(ImGuiKey_D) && !picked_.empty()) {
            pushUndo();
            std::vector<int> copies;
            for (int index : std::vector<int>(picked_)) {
                std::size_t copy = design_.duplicate(static_cast<std::size_t>(index));
                if (copy < design_.count()) copies.push_back(static_cast<int>(copy));
            }
            if (copies.empty()) {
                undo_.pop_back();
            } else {
                clearPicks();
                for (int index : copies) addPick(index);
            }
        } else if ((ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) && !picked_.empty()) {
            pushUndo();
            std::vector<int> doomed(picked_);
            std::sort(doomed.rbegin(), doomed.rend());
            for (int index : doomed) design_.remove(static_cast<std::size_t>(index));
            clearPicks();
            scriptLoaded_ = false;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            tool_ = 0;
            clearPicks();
        } else if (!picked_.empty()) {
            int step = io.KeyShift ? 10 : 1;
            int dxm = (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ? step : 0) - (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ? step : 0);
            int dym = (ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? step : 0) - (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? step : 0);
            if (mirror) dym = -dym;
            if (dxm || dym) {
                pushUndo();
                std::vector<std::size_t> indices(picked_.begin(), picked_.end());
                if (!design_.moveGroup(indices, dxm, dym)) undo_.pop_back();
            }
        }
    }
}

std::string Designer::layoutPdf() const {
    joue::PrintOptions options;
    options.letter = printLetter_;
    options.labels = printLabels_;
    options.grid = printGrid_;
    options.marks = printMarks_;
    options.mirror = joue::MirrorPictures;
    options.title = std::filesystem::path(path_).filename().string();
    return joue::designToPdf(design_, options);
}

bool Designer::savePdf(const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        printStatus_ = "The file " + path + " cannot be written.";
        return false;
    }
    out << layoutPdf();
    out.close();
    printStatus_ = "Saved " + path;
    return true;
}

// A .jouemod file: the layout, a few lines about it and its print, in one file to share. A manufacturer's layout is not put in one.
bool Designer::saveBundle(const std::string& path) {
    joue::Bytes bytes = design_.toBytes();
    if (joue::isManufacturerLayout(bytes)) {
        status_ = "Not saved: this is a manufacturer's layout, which is not shared in a .jouemod file. Change the module (its type, its elements) first.";
        return false;
    }
    joue::ModuleBundle bundle;
    bundle.layout = bytes;
    bundle.layout.resize(std::max<std::size_t>(bundle.layout.size(), joue::InstrumentHeader::Length));
    if (bundle.layout.size() > 7 && bundle.layout[7] == joue::RevivalMark) bundle.layout[7] = 0;
    bundle.info = "name: " + std::filesystem::path(path).stem().string() + "\ntype: " + joue::moduleName(bytes[0]) + "\nslots: " + std::to_string(design_.slots()) + "\nsize: " + std::to_string(bytes.size()) + " bytes\nmade with: Joue Revival " + JOUE_VERSION + "\n";
    bundle.pdf = layoutPdf();
    joue::Bytes file = joue::writeBundle(bundle);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    if (!out) {
        status_ = "Cannot write " + path;
        return false;
    }
    path_ = path;
    dirty_ = false;
    status_ = "Saved " + path;
    return true;
}

std::vector<std::size_t> Designer::pickedIndices() const {
    std::vector<std::size_t> out;
    for (int i : picked_) {
        if (i >= 0 && i < static_cast<int>(design_.count()) && design_.hasBox(static_cast<std::size_t>(i))) out.push_back(static_cast<std::size_t>(i));
    }
    return out;
}

// Align, distribute, flip and repeat what is picked.
void Designer::drawArrange() {
    float scale = ImGui::GetFontSize() / 15.0f;
    const bool mirror = joue::MirrorPictures;
    std::vector<std::size_t> picked = pickedIndices();
    if (ImGui::Button(tr("Select all"))) {
        clearPicks();
        for (std::size_t i = 0; i < design_.count(); ++i) {
            if (design_.hasBox(i)) addPick(static_cast<int>(i));
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Picks every element (Ctrl+A)."));
    auto row = [&](const char* label, bool enabled, const std::vector<std::pair<const char*, std::function<void()>>>& buttons) {
        const float limit = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        ImGui::BeginDisabled(!enabled);
        ImGui::TextUnformatted(label);
        for (const auto& b : buttons) {
            float width = ImGui::CalcTextSize(b.first).x + ImGui::GetStyle().FramePadding.x * 2.0f;
            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= limit) ImGui::SameLine();
            if (ImGui::SmallButton(b.first)) {
                pushUndo();
                b.second();
                scriptLoaded_ = false;
            }
        }
        ImGui::EndDisabled();
    };
    row(tr("Align"), !picked.empty(), {{tr("Left"), [&] { design_.alignX(picked, joue::Edge::Low); }}, {tr("Centre"), [&] { design_.alignX(picked, joue::Edge::Centre); }}, {tr("Right"), [&] { design_.alignX(picked, joue::Edge::High); }},
                                  {tr("Top"), [&] { design_.alignY(picked, mirror ? joue::Edge::High : joue::Edge::Low); }}, {tr("Middle"), [&] { design_.alignY(picked, joue::Edge::Centre); }}, {tr("Bottom"), [&] { design_.alignY(picked, mirror ? joue::Edge::Low : joue::Edge::High); }}});
    row(tr("Distribute"), picked.size() >= 3, {{tr("Across"), [&] { design_.distributeX(picked); }}, {tr("Up and down"), [&] { design_.distributeY(picked); }}});
    row(tr("Flip"), !picked.empty(), {{tr("Left-right"), [&] { design_.flipX(picked); }}, {tr("Up-down"), [&] { design_.flipY(picked); }}});
    ImGui::BeginDisabled(picked.empty());
    if (ImGui::Button(tr("Repeat..."))) ImGui::OpenPopup("repeat");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Pick one or more elements first."));
    if (ImGui::BeginPopup("repeat")) {
        ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Copies"), &repeatCopies_);
        ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Across (mm)"), &repeatDx_);
        ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(mirror ? tr("Up (mm)") : tr("Down (mm)"), &repeatDy_);
        ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Note step"), &repeatNoteStep_);
        if (ImGui::Button(tr("Repeat"))) {
            pushUndo();
            std::vector<std::size_t> made = design_.repeat(picked, std::max(1, repeatCopies_), repeatDx_, repeatDy_, repeatNoteStep_);
            if (made.empty()) {
                status_ = "No copy fits: change the offset or the number.";
                undo_.pop_back();
            } else {
                clearPicks();
                for (std::size_t i : made) addPick(static_cast<int>(i));
                status_ = "Made " + std::to_string(made.size() / std::max<std::size_t>(1, picked.size())) + " copies.";
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// The window of "Print...": the layout as a PDF in real millimetres.
void Designer::drawPrintWindow() {
    float scale = ImGui::GetFontSize() / 15.0f;
    if (!ImGui::BeginPopupModal(tr("Print at real size##printdesign"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(tr("Saves a PDF in real millimetres."));
    ImGui::TextDisabled(tr("Print at 100 %% (actual size), not \"fit to page\"."));
    ImGui::TextDisabled("%s", tr("The bar on the sheet must measure 100 mm."));
    ImGui::Spacing();
    if (ImGui::RadioButton(tr("A4"), !printLetter_)) printLetter_ = false;
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("US Letter"), printLetter_)) printLetter_ = true;
    ImGui::Checkbox(tr("Note names"), &printLabels_);
    ImGui::Checkbox(tr("10 mm grid"), &printGrid_);
    ImGui::Checkbox(tr("Crop marks and scale bar"), &printMarks_);
    ImGui::SetNextItemWidth(430.0f * scale);
    ImGui::InputText(tr("##pdfpath"), &printPath_);
    if (choosePdf) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Browse..."))) {
            if (auto picked = choosePdf()) {
                std::filesystem::path chosen(*picked);
                if (chosen.extension() != ".pdf") chosen.replace_extension(".pdf");
                printPath_ = chosen.string();
            }
        }
    }
    joue::PrintOptions probe;
    probe.letter = printLetter_;
    double margin = joue::printPage(design_, probe).marginMm;
    if (margin < 8.0) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), tr("Only %.1f mm of margin: use A4."), margin);
    }
    ImGui::Spacing();
    if (ImGui::Button(tr("Save PDF"))) savePdf(printPath_);
    ImGui::SameLine();
    if (ImGui::Button(tr("Save PDF and open it"))) {
        if (savePdf(printPath_) && openExternally) openExternally(printPath_);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
    if (!printStatus_.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 520.0f * scale);
        ImGui::TextWrapped("%s", joue::i18n::message(printStatus_).c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndPopup();
}

// The window of "Write to a tag...": the layout goes to a blank NTAG216 lying in a slot, so that it can become a module of its own.
bool Designer::drawSlotState(int slot, bool erase) {
    const float scale = ImGui::GetFontSize() / 15.0f;
    const ImVec4 red(1.0f, 0.45f, 0.4f, 1.0f), green(0.45f, 0.85f, 0.5f, 1.0f), amber(0.95f, 0.8f, 0.4f, 1.0f);
    std::pair<bool, joue::Bytes> found = slotModule ? slotModule(slot) : std::make_pair(false, joue::Bytes());
    joue::TagKind kind = found.first ? joue::classifyTag(found.second) : joue::TagKind::Empty;
    std::string name = found.first && !found.second.empty() ? joue::moduleName(found.second[0]) : std::string();
    ImVec4 color = green;
    char line[512];
    bool allowed = false;
    if (kind == joue::TagKind::Empty) {
        color = erase ? amber : green;
        bool newTag = newTagIn && newTagIn(slot);
        if (newTag) std::snprintf(line, sizeof line, erase ? tr("Slot %d holds a new, blank tag: there is nothing to erase. Write to it directly with Write to a tag.") : tr("Slot %d holds a new, blank tag: it can be written."), slot);
        else std::snprintf(line, sizeof line, erase ? tr("Slot %d has no module: there is nothing to erase.") : tr("Slot %d has no module: a blank tag can be written here."), slot);
        allowed = !erase;
    } else if (kind == joue::TagKind::Manufacturer) {
        color = red;
        std::snprintf(line, sizeof line, erase ? tr("Slot %d holds a %s, a manufacturer's module. It is never erased: its layout could not be put back. To change its settings, use Edit on it in the live window.") : tr("Slot %d holds a %s, a manufacturer's module. It cannot be overwritten: its layout would be lost. Take it out to write a tag here."), slot, name.c_str());
    } else if (kind == joue::TagKind::Custom) {
        color = erase ? green : amber;
        if (found.first && joue::hasRevivalMark(found.second)) {
            std::snprintf(line, sizeof line, erase ? tr("Slot %d holds a %s written by Joué Revival. It can be erased: the tag is read twice first.") : tr("Slot %d holds a %s written by Joué Revival. It cannot be overwritten directly: erase it first with Erase a tag."), slot, name.c_str());
        } else {
            std::snprintf(line, sizeof line, erase ? tr("Slot %d holds a %s with a custom layout. It can be erased: the tag is read twice first.") : tr("Slot %d holds a %s with a custom layout. It cannot be overwritten directly: erase it first with Erase a tag."), slot, name.c_str());
        }
        allowed = erase;
    } else {
        color = red;
        std::snprintf(line, sizeof line, erase ? tr("Slot %d holds a layout that cannot be told from a manufacturer's. It is not erased, since it may be a manufacturer's.") : tr("Slot %d holds a layout that cannot be told from a manufacturer's. It cannot be overwritten: take it out to write a tag here."), slot);
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440.0f * scale);
    ImGui::TextColored(color, "%s", line);
    ImGui::PopTextWrapPos();
    return allowed;
}

void Designer::drawOutcome(const std::string& english) {
    const float scale = ImGui::GetFontSize() / 15.0f;
    const bool refused = english.rfind("Not ", 0) == 0 || english.rfind("The instrument did not", 0) == 0 || english.rfind("There is no layout", 0) == 0;
    const bool done = english.rfind("Written and read back", 0) == 0 || english.rfind("Erased:", 0) == 0;
    std::string shown = joue::i18n::message(english);
    ImGui::Separator();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440.0f * scale);
    std::size_t start = 0;
    bool first = true;
    while (start <= shown.size()) {
        std::size_t end = shown.find('\n', start);
        std::string part = shown.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (first && refused) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", part.c_str());
        else if (first && done) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), "%s", part.c_str());
        else ImGui::TextWrapped("%s", part.c_str());
        first = false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    ImGui::PopTextWrapPos();
}

void Designer::drawTagWindow() {
    if (!ImGui::BeginPopupModal(tr("Write the layout to a blank tag##writetag"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(tr("Writes this layout to a blank NTAG216 tag."));
    ImGui::BulletText("%s", tr("Lay the tag flat on the slot chosen below."));
    ImGui::BulletText("%s", tr("Take the other modules out of the other slots."));
    ImGui::BulletText("%s", tr("The tag must be blank."));
    ImGui::TextDisabled("%s", tr("Not tried on a real tag yet: try one first."));
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Slot"));
    for (int slot = 1; slot <= 3; ++slot) {
        ImGui::SameLine();
        if (ImGui::RadioButton(std::to_string(slot).c_str(), tagSlot_ == slot)) tagSlot_ = slot;
    }
    bool slotAllows = drawSlotState(tagSlot_, false);
    bool fits = true;
    if (design_.slots() >= 2) {
        int position = std::max(1, static_cast<int>(design_.blob().header.reserved0));
        int origin = tagSlot_ - position + 1;
        fits = origin >= 1 && origin + design_.slots() - 1 <= 3;
        char line[320];
        if (fits) {
            std::snprintf(line, sizeof line, tr("The tag is in slot %d: the module will sit on slots %d to %d."), tagSlot_, origin, origin + design_.slots() - 1);
            ImGui::TextDisabled("%s", line);
        } else {
            std::snprintf(line, sizeof line, tr("With tag position %d, a module of %d slots whose tag is in slot %d would start at slot %d: it does not fit. Choose another slot, or change the tag position of the module."), position, design_.slots(), tagSlot_, origin);
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", line);
        }
    }
    ImGui::Checkbox(tr("Mark the tag as written by Joué Revival (it can then be erased and written again)"), &markTag_);
    ImGui::TextDisabled("%s", tr("The mark is one byte of the module header. If the board or another editor does not accept it, untick it."));
    ImGui::Checkbox(tr("A blank tag is in this slot, and no module"), &tagConfirmed_);
    bool badType = !joue::typeFitsLayout(design_.toBytes());
    bool bad = badType;
    for (const std::string& line : design_.problems()) bad = bad || line.rfind("Error", 0) == 0;
    bool ready = canWriteTag && canWriteTag();
    ImGui::BeginDisabled(bad || !tagConfirmed_ || !ready || !slotAllows || !fits);
    if (ImGui::Button(tr("Write the tag"))) {
        if (writeTag) {
            joue::Bytes bytes = design_.toBytes();
            if (bytes.size() > 7) bytes[7] = markTag_ ? joue::RevivalMark : (bytes[7] == joue::RevivalMark ? 0 : bytes[7]);
            writeTag(tagSlot_, bytes);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
    if (badType) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", tr("This type does not fit the elements: choose Area. The layout is not sent to the board with it."));
    else if (bad) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", tr("The layout has an error (see Check)."));
    if (loadStatus && !loadStatus().empty()) drawOutcome(loadStatus());
    ImGui::EndPopup();
}

// The window of "Erase a tag...": a tag with a custom layout is blanked; a manufacturer's layout never is.
void Designer::drawEraseWindow() {
    if (!ImGui::BeginPopupModal(tr("Erase a tag##erasetag"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const ImVec4 red(1.0f, 0.35f, 0.3f, 1.0f);
    ImGui::TextColored(red, "%s", tr("This erases the tag in the chosen slot for good."));
    ImGui::TextColored(red, "%s", tr("A manufacturer layout is never erased."));
    ImGui::Spacing();
    ImGui::BulletText("%s", tr("Take the other modules out of the other slots."));
    ImGui::BulletText("%s", tr("The tag is read first; nothing is erased if it is doubtful."));
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Slot"));
    for (int slot = 1; slot <= 3; ++slot) {
        ImGui::SameLine();
        if (ImGui::RadioButton((std::to_string(slot) + "##erase").c_str(), eraseSlot_ == slot)) eraseSlot_ = slot;
    }
    bool slotAllows = drawSlotState(eraseSlot_, true);
    ImGui::Checkbox(tr("Erase the tag in this slot"), &eraseConfirmed_);
    bool ready = canWriteTag && canWriteTag();
    ImGui::BeginDisabled(!eraseConfirmed_ || !ready || !slotAllows);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.15f, 0.12f, 1.0f));
    if (ImGui::Button(tr("Erase the tag"))) {
        if (eraseTag) eraseTag(eraseSlot_);
        eraseConfirmed_ = false;
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
    if (loadStatus && !loadStatus().empty()) drawOutcome(loadStatus());
    ImGui::EndPopup();
}

void Designer::drawInspector() {
    float scale = ImGui::GetFontSize() / 15.0f;
    joue::InstrumentHeader& header = design_.blob().header;

    if (ImGui::CollapsingHeader(tr("Tools"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const float toolsLimit = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        for (int t = 0; t < 7; ++t) {
            if (t) {
                float width = ImGui::CalcTextSize(tr(ToolNames[t])).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= toolsLimit) ImGui::SameLine();
            }
            bool active = tool_ == t;
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.06f, 0.45f, 0.65f, 1.0f));
            if (ImGui::Button(tr(ToolNames[t]))) tool_ = t;
            if (active) ImGui::PopStyleColor();
        }
        if (tool_ == 0) {
            ImGui::TextDisabled("%s", tr("Click picks. Drag moves."));
            if (ImGui::TreeNode(tr("Mouse and keys"))) {
                ImGui::TextDisabled("%s", tr("Drag on an empty place picks what the rectangle covers."));
                ImGui::TextDisabled("%s", tr("Ctrl-click adds or removes a pick."));
                ImGui::TextDisabled("%s", tr("Ctrl-drag moves everything picked."));
                ImGui::TextDisabled("%s", tr("Shift-drag resizes: grab the side or corner of the element, or of the picked group."));
                ImGui::TextDisabled("%s", tr("Shift-drag from the middle onto another and let go: swap."));
                ImGui::TextDisabled("%s", tr("Alt-drag draws a new element."));
                ImGui::TextDisabled("%s", tr("Delete, Ctrl+D, Ctrl+C / V, arrows, Ctrl+A, Esc."));
                ImGui::TreePop();
            }
        } else {
            ImGui::TextDisabled("%s", tr("Drag on the surface to draw it."));
        }
        ImGui::SetNextItemWidth(70 * scale);
        if (ImGui::BeginCombo(tr("Snap"), (std::to_string(snap_) + " mm").c_str())) {
            for (int s : {1, 2, 5, 10}) if (ImGui::Selectable((std::to_string(s) + " mm").c_str(), snap_ == s)) snap_ = s;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::Checkbox(tr("Grid"), &grid_);
    }
    if (ImGui::CollapsingHeader(tr("Selected element"), ImGuiTreeNodeFlags_DefaultOpen)) {
        if (picked_.size() > 1) ImGui::TextDisabled(tr("%d elements are picked; what follows is the last one picked."), static_cast<int>(picked_.size()));
        if (selected_ >= 0 && design_.hasBox(static_cast<std::size_t>(selected_))) {
            std::size_t index = static_cast<std::size_t>(selected_);
            joue::ElementHeader h = design_.header(index);
            ImGui::Text(tr("%s %d (version %d)"), joue::i18n::text(joue::elementName(h.type)).c_str(), h.id, h.version);
            Box b = design_.box(index);
            int xywh[4] = {b.x, b.y, b.w, b.h};
            const char* labels[4] = {tr("X"), tr("Y"), tr("Width"), tr("Height")};
            bool moved = false;
            for (int k = 0; k < 4; ++k) {
                ImGui::SetNextItemWidth(70 * scale);
                if (ImGui::InputInt(labels[k], &xywh[k], 0, 0)) moved = true;
                if (ImGui::IsItemActivated()) pushUndo();
                if (k % 2 == 0) ImGui::SameLine();
            }
            if (moved) design_.setBox(index, {xywh[0], xywh[1], xywh[2], xywh[3]});
            int layer = h.layer, z = h.z, depth = h.depth, options = h.options;
            bool changed = false;
            ImGui::SetNextItemWidth(70 * scale); changed |= ImGui::InputInt(tr("Layer"), &layer, 0, 0); if (ImGui::IsItemActivated()) pushUndo(); ImGui::SameLine();
            ImGui::SetNextItemWidth(70 * scale); changed |= ImGui::InputInt(tr("Z"), &z, 0, 0); if (ImGui::IsItemActivated()) pushUndo();
            ImGui::SetNextItemWidth(70 * scale); changed |= ImGui::InputInt(tr("Depth"), &depth, 0, 0); if (ImGui::IsItemActivated()) pushUndo(); ImGui::SameLine();
            ImGui::SetNextItemWidth(90 * scale); changed |= ImGui::InputInt(tr("Options"), &options, 0, 0, ImGuiInputTextFlags_CharsHexadecimal); if (ImGui::IsItemActivated()) pushUndo();
            if (changed) {
                h.layer = static_cast<std::uint8_t>(std::max(0, std::min(255, layer)));
                h.z = static_cast<std::uint8_t>(std::max(0, std::min(255, z)));
                h.depth = static_cast<std::uint8_t>(std::max(0, std::min(255, depth)));
                h.options = static_cast<std::uint16_t>(std::max(0, std::min(65535, options)));
                design_.setHeader(index, h);
            }
            if (design_.hasButton(index)) {
                joue::ButtonSetting setting = design_.buttonSetting(index);
                static const joue::ButtonAction actions[12] = {joue::ButtonAction::Vibrato, joue::ButtonAction::ChannelSelection, joue::ButtonAction::Sustain, joue::ButtonAction::Bending, joue::ButtonAction::YControl, joue::ButtonAction::AftertouchChannel, joue::ButtonAction::AftertouchPolyphonic, joue::ButtonAction::Glissando, joue::ButtonAction::Fretless, joue::ButtonAction::OctaveDown, joue::ButtonAction::OctaveUp, joue::ButtonAction::Custom};
                const char* actionNames[12] = {tr("Vibrato on/off"), tr("Channel selection"), tr("Sustain on/off"), tr("Bending on/off"), tr("YControl on/off"), tr("Aftertouch on/off"), tr("Aftertouch on/off (polyphonic)"), tr("Glissando on/off"), tr("Fretless on/off"), tr("Octave down"), tr("Octave up"), tr("Custom command")};
                int current = 11;
                for (int a = 0; a < 12; ++a) {
                    if (actions[a] == setting.action) current = a;
                }
                ImGui::SetNextItemWidth(230 * scale);
                if (ImGui::BeginCombo(tr("Action"), actionNames[current])) {
                    for (int a = 0; a < 12; ++a) {
                        if (ImGui::Selectable(actionNames[a], a == current)) {
                            pushUndo();
                            joue::ButtonSetting next = setting;
                            next.action = actions[a];
                            if (next.action == joue::ButtonAction::Custom) next.command = design_.buttonCommand(index);
                            design_.setButtonSetting(index, next);
                        }
                    }
                    ImGui::EndCombo();
                }
                if (setting.action != joue::ButtonAction::Custom) {
                    char target[64];
                    std::snprintf(target, sizeof target, "%s", setting.target.c_str());
                    ImGui::SetNextItemWidth(110 * scale);
                    if (ImGui::InputText(tr("Target"), target, sizeof target)) {
                        joue::ButtonSetting next = setting;
                        next.target = target;
                        design_.setButtonSetting(index, next);
                    }
                    if (ImGui::IsItemActivated()) pushUndo();
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("*: every element. l3: the elements of layer 3. l{2,3}: layers 2 and 3. c6: the strings, c2: the pads, c5: the keys."));
                    if (setting.action == joue::ButtonAction::ChannelSelection) {
                        int channel = setting.value;
                        ImGui::SetNextItemWidth(90 * scale);
                        if (ImGui::InputInt(tr("Channel"), &channel, 1, 4)) {
                            joue::ButtonSetting next = setting;
                            next.value = std::max(1, std::min(16, channel));
                            design_.setButtonSetting(index, next);
                        }
                        if (ImGui::IsItemActivated()) pushUndo();
                    }
                } else {
                    char command[256];
                    std::snprintf(command, sizeof command, "%s", design_.buttonCommand(index).c_str());
                    ImGui::SetNextItemWidth(230 * scale);
                    if (ImGui::InputText(tr("Command"), command, sizeof command)) design_.setButtonCommand(index, command);
                    if (ImGui::IsItemActivated()) pushUndo();
                }
                ImGui::TextDisabled("%s %s", tr("Command:"), design_.buttonCommand(index).c_str());
            }
            if (design_.hasPressureRange(index)) {
                const char* names[3] = {tr("Low"), tr("High"), tr("Custom")};
                joue::PressureRange range = design_.pressureRange(index);
                ImGui::SetNextItemWidth(110 * scale);
                if (ImGui::BeginCombo(tr("Pressure range"), names[static_cast<int>(range)])) {
                    for (int r = 0; r < 2; ++r) {
                        if (ImGui::Selectable(names[r], static_cast<int>(range) == r)) {
                            pushUndo();
                            design_.setPressureRange(index, static_cast<joue::PressureRange>(r));
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            const bool yControlShown = design_.hasYControl(index);
            if (yControlShown) {
                joue::YControl y = design_.yControl(index);
                bool edited = ImGui::Checkbox(tr("Y Control"), &y.enabled);
                if (y.enabled) {
                    ImGui::SetNextItemWidth(90 * scale);
                    edited |= ImGui::InputInt(tr("CC number"), &y.cc, 1, 10);
                    ImGui::SetNextItemWidth(60 * scale);
                    edited |= ImGui::InputInt("##ylow", &y.low, 0, 0);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(60 * scale);
                    edited |= ImGui::InputInt(tr("Range"), &y.high, 0, 0);
                    const char* directions[2] = {tr("Natural"), tr("Inverted")};
                    ImGui::SetNextItemWidth(110 * scale);
                    if (ImGui::BeginCombo(tr("Direction"), directions[y.inverted ? 1 : 0])) {
                        for (int d = 0; d < 2; ++d) {
                            if (ImGui::Selectable(directions[d], (d == 1) == y.inverted)) {
                                y.inverted = d == 1;
                                edited = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                    const char* modes[2] = {tr("Absolute"), tr("Relative")};
                    ImGui::SetNextItemWidth(110 * scale);
                    if (ImGui::BeginCombo(tr("Mode"), modes[y.relative ? 1 : 0])) {
                        for (int m = 0; m < 2; ++m) {
                            if (ImGui::Selectable(modes[m], (m == 1) == y.relative)) {
                                y.relative = m == 1;
                                edited = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                }
                if (edited) {
                    pushUndo();
                    design_.setYControl(index, y);
                }
            }
            for (const joue::FieldSpec& f : joue::bodyFields(h.type, h.version)) {
                if (yControlShown && (std::string(f.name) == "Y min" || std::string(f.name) == "Y max" || std::string(f.name) == "Y control (CC)")) continue;
                int value = design_.field(index, f);
                ImGui::SetNextItemWidth(90 * scale);
                if (ImGui::InputInt(joue::i18n::text(f.name).c_str(), &value, 1, 10)) design_.setField(index, f, value);
                if (ImGui::IsItemActivated()) pushUndo();
                if (std::string(f.name) == "Note" || std::string(f.name) == "Note ") {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", joue::noteName(value).c_str());
                }
            }
            if (joue::bodyFields(h.type, h.version).empty() && !design_.hasButton(index)) ImGui::TextDisabled("%s", tr("The fields of this record are kept as they are."));
            if (ImGui::Button(tr("Duplicate"))) {
                pushUndo();
                std::size_t copy = design_.duplicate(index);
                if (copy < design_.count()) select(static_cast<int>(copy));
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Delete"))) {
                pushUndo();
                design_.remove(index);
                clearPicks();
                scriptLoaded_ = false;
            }
        } else {
            ImGui::TextDisabled("%s", tr("Nothing selected."));
        }
    }
    if (!joue::typeFitsLayout(design_.toBytes())) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    if (ImGui::CollapsingHeader(tr("Module"))) {
        int slots = design_.slots();
        ImGui::SetNextItemWidth(70 * scale);
        if (ImGui::InputInt(tr("Slots"), &slots, 1, 1)) {
            pushUndo();
            design_.setSlots(slots);
        }
        ImGui::SetNextItemWidth(190 * scale);
        std::string typeText = joue::isCustomModuleType(header.type) ? std::string(tr("Custom")) + " (" + std::to_string(header.type) + ")" : joue::moduleName(header.type);
        if (ImGui::BeginCombo(tr("Type"), typeText.c_str())) {
            joue::Bytes current = design_.toBytes();
            for (int t : KnownTypes) {
                if (!joue::typeFitsLayout(current, t) && header.type != t) continue;
                if (ImGui::Selectable(joue::moduleName(t).c_str(), header.type == t)) {
                    pushUndo();
                    header.type = static_cast<std::uint8_t>(t);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Your own layouts take Area. A manufacturer's type is offered only while the layout still has that module's elements (opened from an original or from the instrument): the board runs code of its own for some types, and a Scaler type on other elements makes it stop sending."));
        if (!joue::typeFitsLayout(design_.toBytes())) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
            ImGui::TextWrapped("%s", tr("This type does not fit the elements: choose Area. The layout is not sent to the board with it."));
            ImGui::PopStyleColor();
            if (ImGui::SmallButton(tr("Use Area"))) {
                pushUndo();
                header.type = 1;
            }
        }
        ImGui::SetNextItemWidth(70 * scale);
        int colorId = header.color;
        if (ImGui::InputInt(tr("Colour"), &colorId, 1, 1)) {
            colorId = std::max(1, std::min(19, colorId));
            pushUndo();
            header.color = static_cast<std::uint8_t>(colorId);
        }
        ImGui::SameLine();
        joue::Rgb rgb = joue::moduleColor(header.color);
        ImGui::ColorButton("##swatch", ImVec4(rgb.r / 255.0f, rgb.g / 255.0f, rgb.b / 255.0f, 1.0f), ImGuiColorEditFlags_NoTooltip, ImVec2(18 * scale, 18 * scale));
        bool mpe = (header.options & 0x01) != 0;
        if (ImGui::Checkbox(tr("MPE"), &mpe)) {
            pushUndo();
            header.options = static_cast<std::uint8_t>(mpe ? (header.options | 0x01) : (header.options & ~0x01));
        }
        ImGui::BeginDisabled(!mpe);
        {
            static const char* zones[3] = {"1-16", "1-8", "9-16"};
            int zone = design_.mpeChannels();
            ImGui::SetNextItemWidth(110 * scale);
            if (ImGui::BeginCombo(tr("MPE Channels"), zones[zone])) {
                for (int z = 0; z < 3; ++z) {
                    if (ImGui::Selectable(zones[z], zone == z)) {
                        pushUndo();
                        design_.setMpeChannels(z);
                    }
                }
                ImGui::EndCombo();
            }
        }
        ImGui::EndDisabled();
        {
            const char* names[3] = {tr("Low"), tr("High"), tr("Custom")};
            joue::PressureRange all = design_.pressureRangeOfAll();
            ImGui::SetNextItemWidth(110 * scale);
            if (ImGui::BeginCombo(tr("Pressure range"), names[static_cast<int>(all)])) {
                for (int r = 0; r < 2; ++r) {
                    if (ImGui::Selectable(names[r], static_cast<int>(all) == r)) {
                        pushUndo();
                        design_.setPressureRangeOfAll(static_cast<joue::PressureRange>(r));
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Sets the pressure range of every pad, key, string and area."));
        }
        {
            const char* names[3] = {tr("Off"), tr("Channel"), tr("Polyphonic")};
            int type = static_cast<int>(design_.aftertouch());
            ImGui::SetNextItemWidth(110 * scale);
            if (ImGui::BeginCombo(tr("Aftertouch"), names[type])) {
                for (int a = 0; a < 3; ++a) {
                    if (ImGui::Selectable(names[a], type == a)) {
                        pushUndo();
                        design_.setAftertouch(static_cast<joue::AftertouchType>(a));
                        scriptLoaded_ = false;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Written in the start-up script, for the elements it names."));
        }
        {
            bool vibrato = design_.vibrato();
            if (ImGui::Checkbox(tr("Vibrato"), &vibrato)) {
                pushUndo();
                design_.setVibrato(vibrato);
                scriptLoaded_ = false;
            }
            if (vibrato) {
                int value = design_.hasVibratoValue() ? design_.vibratoValue() : 1024;
                ImGui::SetNextItemWidth(180 * scale);
                if (ImGui::SliderInt(tr("Vibrato value"), &value, 0, 8192)) {
                    design_.setVibratoValue(value);
                    scriptLoaded_ = false;
                }
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Written in the start-up script, with the target of the other vibrato command, or for every element."));
            }
        }
        {
            bool hasGlide = design_.hasGlide();
            bool glissando = design_.glissando();
            static const int ranges[9] = {2, 3, 4, 5, 7, 12, 24, 48, 96};
            int range = design_.glissandoRange();
            if (hasGlide) {
                if (ImGui::Checkbox(tr("Glissando"), &glissando)) {
                    pushUndo();
                    design_.setGlissando(glissando);
                    scriptLoaded_ = false;
                }
                std::string current = joue::i18n::text(std::to_string(range) + " semitones");
                ImGui::SetNextItemWidth(150 * scale);
                if (ImGui::BeginCombo(tr("Glissando range"), current.c_str())) {
                    for (int r : ranges) {
                        if (ImGui::Selectable(joue::i18n::text(std::to_string(r) + " semitones").c_str(), r == range)) {
                            pushUndo();
                            design_.setGlissandoRange(r);
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            const float glideLimit = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            if (ImGui::Button(hasGlide ? tr("Update the glissando keys") : tr("Add glissando"))) {
                pushUndo();
                design_.addGlide(range > 0 ? range : 24);
                scriptLoaded_ = false;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Glissando needs a Glide element, which covers the pads and keys. Add glissando makes it; update it after adding keys."));
            if (hasGlide) {
                float width = ImGui::CalcTextSize(tr("Remove glissando")).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= glideLimit) ImGui::SameLine();
                if (ImGui::Button(tr("Remove glissando"))) {
                    pushUndo();
                    design_.removeGlide();
                    scriptLoaded_ = false;
                }
            }
        }
        if (ImGui::TreeNode(tr("Advanced"))) {
            int revision = header.revision, byteSix = header.reserved0;
            ImGui::SetNextItemWidth(70 * scale);
            if (ImGui::InputInt(tr("Revision"), &revision, 0, 0)) header.revision = static_cast<std::uint8_t>(std::max(0, std::min(255, revision)));
            if (ImGui::IsItemActivated()) pushUndo();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70 * scale);
            if (ImGui::InputInt(tr("Tag position"), &byteSix, 0, 0)) header.reserved0 = static_cast<std::uint8_t>(std::max(0, std::min(3, byteSix)));
            if (ImGui::IsItemActivated()) pushUndo();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Where the tag sits in the module, counted from 1 at the left (0 counts as 1). The board says the slot in which it reads the tag, and the module starts at that slot minus this number plus one. The Pro modules have 1 (the Pads and the Grand Fretboard say 0, which counts the same), the Play modules 3."));
            ImGui::Separator();
            if (!scriptLoaded_) {
                scriptText_ = design_.script();
                scriptLoaded_ = true;
            }
            bool hasScript = design_.hasScript();
            if (ImGui::Checkbox(tr("Start-up script"), &hasScript)) {
                pushUndo();
                if (hasScript) design_.setScript(scriptText_); else design_.removeScript();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("For experiments: the meaning of several parameter numbers is not known."));
            if (design_.hasScript()) {
                if (ImGui::InputText(tr("##script"), &scriptText_)) design_.setScript(scriptText_);
                if (ImGui::IsItemActivated()) pushUndo();
                ImGui::TextDisabled("%s", tr("Official examples: *.5=1024;  l3.5=1024;l3.2=1;c14.4=0;"));
            }
            ImGui::TreePop();
        }
    }
    if (ImGui::CollapsingHeader(tr("Generate"))) {
        if (ImGui::Button(tr("Pad grid..."))) ImGui::OpenPopup("padgrid");
        ImGui::SameLine();
        if (ImGui::Button(tr("Keyboard..."))) ImGui::OpenPopup("keyboard");
        if (ImGui::Button(tr("Isomorphic grid..."))) ImGui::OpenPopup("isogrid");
        ImGui::SameLine();
        if (ImGui::Button(tr("Fretboard..."))) ImGui::OpenPopup("fretboard");
        ImGui::SameLine();
        if (ImGui::Button(tr("Mackie Control..."))) ImGui::OpenPopup("mackiecontrol");
        if (ImGui::BeginPopup("mackiecontrol")) {
            ImGui::TextUnformatted(tr("Pads for Mackie Control, on channel 1 and at full velocity, as the buttons of a Mackie surface are."));
            const std::vector<joue::MackieLayout>& layouts = joue::mackieLayouts();
            for (int l = 0; l < static_cast<int>(layouts.size()); ++l) {
                if (ImGui::RadioButton(tr(layouts[static_cast<std::size_t>(l)].name), mackieLayout_ == l)) mackieLayout_ = l;
            }
            ImGui::TextDisabled("%s", tr("Faders are not made here: a strip of the designer sends a controller, and a Mackie fader is pitch bend. For faders use the Strips or Rounds preset."));
            if (ImGui::Button(tr("Add"))) {
                pushUndo();
                design_.addMackieLayout({4, 4, design_.widthMm() - 8, joue::Design::HeightMm - 8}, mackieLayout_);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("padgrid")) {
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Rows"), &gridRows_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Columns"), &gridColumns_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Gap (mm)"), &gridGap_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("First note"), &gridFirstNote_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Row step"), &gridRowStep_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Channel"), &gridChannel_);
            if (ImGui::Button(tr("Add"))) {
                pushUndo();
                design_.addPadGrid({4, 4, design_.widthMm() - 8, joue::Design::HeightMm - 8}, gridRows_, gridColumns_, gridGap_, gridFirstNote_, gridRowStep_, gridChannel_);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("keyboard")) {
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("White keys"), &keyboardWhite_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("First note"), &keyboardFirst_);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", joue::noteName(keyboardFirst_).c_str());
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Channel"), &keyboardChannel_);
            if (ImGui::Button(tr("Add"))) {
                pushUndo();
                design_.addKeyboard({2, 4, design_.widthMm() - 4, joue::Design::HeightMm - 8}, keyboardFirst_, keyboardWhite_, keyboardChannel_);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("isogrid")) {
            struct Preset { const char* name; int column, row; };
            static const Preset presets[] = {{"Fourths (like a Linnstrument)", 1, 5}, {"Fifths", 1, 7}, {"Major thirds", 1, 4}, {"Minor thirds", 1, 3}, {"Sequential (a row after the other)", 1, 0}, {"Custom", 0, 0}};
            ImGui::SetNextItemWidth(220 * scale);
            if (ImGui::BeginCombo(tr("Layout"), tr(presets[isoPreset_].name))) {
                for (int p = 0; p < 6; ++p) {
                    if (ImGui::Selectable(tr(presets[p].name), isoPreset_ == p)) {
                        isoPreset_ = p;
                        if (p < 5) {
                            isoColumnInterval_ = presets[p].column;
                            isoRowInterval_ = p == 4 ? isoColumns_ : presets[p].row;
                        }
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Rows"), &isoRows_);
            ImGui::SetNextItemWidth(90 * scale);
            if (ImGui::InputInt(tr("Columns"), &isoColumns_) && isoPreset_ == 4) isoRowInterval_ = isoColumns_;
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Gap (mm)"), &isoGap_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("First note"), &isoFirstNote_);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", joue::noteName(isoFirstNote_).c_str());
            if (isoPreset_ == 5) {
                ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Along a row"), &isoColumnInterval_);
                ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Up a row"), &isoRowInterval_);
            } else {
                ImGui::TextDisabled(tr("Along a row +%d, up a row +%d"), isoColumnInterval_, isoRowInterval_);
            }
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Channel"), &isoChannel_);
            ImGui::Checkbox(tr("Stagger the rows"), &isoStagger_);
            if (ImGui::Button(tr("Add"))) {
                pushUndo();
                std::size_t before = design_.count();
                design_.addIsomorphicGrid({4, 4, design_.widthMm() - 8, joue::Design::HeightMm - 8}, isoRows_, isoColumns_, isoGap_, isoFirstNote_, isoColumnInterval_, isoRowInterval_, isoChannel_, isoStagger_);
                if (design_.count() == before) { status_ = "The pads would be too small."; undo_.pop_back(); }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("fretboard")) {
            struct Tuning { const char* name; std::vector<int> notes; };
            static const std::vector<Tuning> tunings = {{"Guitar (E A D G B E)", {40, 45, 50, 55, 59, 64}}, {"Bass, 4 strings (E A D G)", {28, 33, 38, 43}}, {"Violin (G D A E)", {55, 62, 69, 76}}, {"Fourths (as the Grand Fretboard)", {36, 41, 46, 51, 55, 60}}, {"Custom", {}}};
            ImGui::SetNextItemWidth(240 * scale);
            if (ImGui::BeginCombo(tr("Tuning"), tr(tunings[static_cast<std::size_t>(fretPreset_)].name))) {
                for (int t = 0; t < static_cast<int>(tunings.size()); ++t) {
                    if (ImGui::Selectable(tr(tunings[static_cast<std::size_t>(t)].name), fretPreset_ == t)) fretPreset_ = t;
                }
                ImGui::EndCombo();
            }
            std::vector<int> notes = tunings[static_cast<std::size_t>(fretPreset_)].notes;
            if (notes.empty()) {
                ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Strings"), &fretStrings_);
                ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Lowest note"), &fretFirstNote_);
                ImGui::SameLine();
                ImGui::TextDisabled("%s", joue::noteName(fretFirstNote_).c_str());
                ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Between strings"), &fretInterval_);
                for (int k = 0; k < std::max(1, std::min(12, fretStrings_)); ++k) notes.push_back(fretFirstNote_ + k * fretInterval_);
            } else {
                std::string line = tr("Open strings:");
                for (int n : notes) line += " " + joue::noteName(n);
                ImGui::TextDisabled("%s", line.c_str());
            }
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Frets"), &fretFrets_);
            ImGui::SetNextItemWidth(90 * scale); ImGui::InputInt(tr("Channel"), &fretChannel_);
            if (ImGui::Button(tr("Add"))) {
                pushUndo();
                std::size_t before = design_.count();
                int right = design_.widthMm() - 26;
                design_.addFretboard({3, 8, std::max(10, right - 3), 74}, notes, fretFrets_, 2, fretChannel_);
                if (design_.count() == before) { status_ = "The strings would be too thin."; undo_.pop_back(); }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    if (ImGui::CollapsingHeader(tr("Arrange"))) drawArrange();
    int errors = 0;
    for (const std::string& line : design_.problems()) errors += line.rfind("Error", 0) == 0 ? 1 : 0;
    std::string checkLabel = errors ? std::string(tr("Check")) + " (" + std::to_string(errors) + " " + tr(errors == 1 ? "error" : "errors") + ")###check" : std::string(tr("Check")) + "###check";
    if (errors) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    if (ImGui::CollapsingHeader(checkLabel.c_str())) {
        joue::Bytes bytes = design_.toBytes();
        ImGui::Text(tr("%zu elements, %zu bytes"), design_.count(), bytes.size());
        for (const std::string& line : design_.problems()) {
            bool error = line.rfind("Error", 0) == 0;
            ImGui::PushStyleColor(ImGuiCol_Text, error ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.95f, 0.8f, 0.4f, 1.0f));
            ImGui::TextWrapped("%s", joue::i18n::message(line).c_str());
            ImGui::PopStyleColor();
        }
        if (ImGui::TreeNode(tr("Decoded blob"))) {
            for (const std::string& line : joue::describe(bytes)) ImGui::TextWrapped("%s", line.c_str());
            ImGui::TreePop();
        }
    }
}
