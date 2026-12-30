#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#endif
#include "editor.hpp"

#include "about.hpp"
#include "fonts.hpp"
#include "logo.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <bitset>
#include <map>
#include <set>
#include <sstream>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_stdlib.h"
#include "joue/blob.hpp"
#include "joue/device.hpp"
#include "joue/blob.hpp"
#include "joue/moduleart.hpp"
#include "joue/settingsmeta.hpp"
#include "joue/compare.hpp"
#include "joue/i18n.hpp"
#include "joue/update.hpp"

using joue::i18n::tr;

namespace fs = std::filesystem;
using joue::Node;

namespace {

std::vector<Node*> kids(Node& node, const std::string& tag, const char* name = nullptr) {
    std::vector<Node*> out;
    for (auto& child : node.children) {
        if (child->tag == tag && (!name || child->name() == name)) out.push_back(child.get());
    }
    return out;
}

Node* kid(Node& node, const std::string& tag, const char* name) {
    auto found = kids(node, tag, name);
    return found.empty() ? nullptr : found.front();
}

std::string stringValue(Node& node, const char* name) {
    Node* entry = kid(node, "String", name);
    if (!entry) return {};
    const std::string* value = entry->attr("value");
    return value ? *value : std::string();
}

bool flag(Node& node, const char* name) { return stringValue(node, name) == "1"; }

void setString(Node& node, const char* name, const std::string& value) {
    Node* entry = kid(node, "String", name);
    if (!entry) {
        auto created = std::make_unique<Node>();
        created->tag = "String";
        created->attrs = {{"name", name}, {"value", value}};
        node.children.push_back(std::move(created));
        return;
    }
    entry->attrRef("value") = value;
}

std::vector<std::unique_ptr<Node>>& entriesOf(Node& owner) {
    if (owner.tag == "Array") return owner.children;
    Node* entries = kid(owner, "Array", "Entries");
    if (!entries) {
        auto created = std::make_unique<Node>();
        created->tag = "Array";
        created->attrs = {{"name", "Entries"}};
        owner.children.push_back(std::move(created));
        entries = owner.children.back().get();
    }
    return entries->children;
}

Node* moduleList(Node& root) { return kid(root, "Array", "ModuleList"); }

struct Location {
    std::vector<std::unique_ptr<Node>>* list = nullptr;
    std::size_t index = 0;
};

std::optional<Location> locate(Node& owner, const Node* target) {
    auto& list = entriesOf(owner);
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].get() == target) return Location{&list, i};
    }
    for (auto& node : list) {
        if (node->tag == "Folder") {
            if (auto found = locate(*node, target)) return found;
        }
    }
    return std::nullopt;
}

void walk(Node& node, const std::function<void(Node&)>& visit) {
    visit(node);
    for (auto& child : node.children) walk(*child, visit);
}

void unlock(Node& node) {
    walk(node, [](Node& n) {
        if ((n.tag == "String" || n.tag == "Setting") && n.name() == "ReadOnly") n.attrRef("value") = "0";
    });
}

bool parseRangeD(const std::string& text, double& low, double& high, bool& decimals) {
    std::size_t semicolon = text.find(';');
    if (semicolon == std::string::npos) return false;
    try {
        std::size_t used = 0;
        std::string a = text.substr(0, semicolon), b = text.substr(semicolon + 1);
        low = std::stod(a, &used);
        if (used != a.size()) return false;
        high = std::stod(b, &used);
        if (used != b.size()) return false;
        decimals = a.find('.') != std::string::npos || b.find('.') != std::string::npos;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool parseRange(const std::string& text, int& low, int& high) {
    std::size_t semicolon = text.find(';');
    if (semicolon == std::string::npos) return false;
    try {
        std::size_t used = 0;
        low = std::stoi(text.substr(0, semicolon), &used);
        if (used != semicolon) return false;
        std::string rest = text.substr(semicolon + 1);
        high = std::stoi(rest, &used);
        return used == rest.size();
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<int> pathTo(Node& owner, const Node* target) {
    std::vector<int> path;
    std::function<bool(Node&)> search = [&](Node& node) {
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            path.push_back(static_cast<int>(i));
            if (node.children[i].get() == target || search(*node.children[i])) return true;
            path.pop_back();
        }
        return false;
    };
    if (!target || !search(owner)) path.clear();
    return path;
}

Node* nodeAt(Node& root, const std::vector<int>& path) {
    if (path.empty()) return nullptr;
    Node* node = &root;
    for (int index : path) {
        if (index < 0 || static_cast<std::size_t>(index) >= node->children.size()) return nullptr;
        node = node->children[static_cast<std::size_t>(index)].get();
    }
    return node;
}

int intValue(Node& node, const char* name) {
    try {
        return std::stoi(stringValue(node, name));
    } catch (const std::exception&) {
        return 0;
    }
}

// A shape belongs to a selected element when the names match, or when the selection is a group such as ALL_KEYS.
bool belongsTo(const std::string& shapeName, const std::string& selected) {
    if (shapeName.empty() || selected.empty()) return false;
    if (shapeName == selected) return true;
    if (selected.rfind("ALL_", 0) == 0 && selected.size() > 5 && selected.back() == 'S') {
        std::string prefix = selected.substr(4, selected.size() - 5);
        return shapeName.rfind(prefix, 0) == 0;
    }
    return false;
}

std::vector<ImVec2> shapePoints(const joue::ModuleArt& art, const joue::Shape& shape, ImVec2 origin, float pixelsPerMm, bool mirror) {
    std::vector<ImVec2> points;
    for (std::size_t i = 0; i + 1 < shape.points.size(); i += 2) {
        float y = mirror ? art.heightMm - shape.points[i + 1] : shape.points[i + 1];
        points.push_back(origin + ImVec2(shape.points[i], y) * pixelsPerMm);
    }
    return points;
}

bool insidePolygon(const std::vector<ImVec2>& poly, ImVec2 p) {
    bool inside = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        if (((poly[i].y > p.y) != (poly[j].y > p.y)) && (p.x < (poly[j].x - poly[i].x) * (p.y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)) inside = !inside;
    }
    return inside;
}

float distanceToSegment(ImVec2 p, ImVec2 a, ImVec2 b) {
    ImVec2 ab = b - a, ap = p - a;
    float length2 = ab.x * ab.x + ab.y * ab.y;
    float t = length2 > 0 ? std::max(0.0f, std::min(1.0f, (ap.x * ab.x + ap.y * ab.y) / length2)) : 0.0f;
    ImVec2 d = a + ab * t - p;
    return std::sqrt(d.x * d.x + d.y * d.y);
}

// The topmost named shape under the mouse, or -1.
int hitShape(const joue::ModuleArt& art, ImVec2 origin, float pixelsPerMm, bool mirror, ImVec2 mouse) {
    for (int i = static_cast<int>(art.shapes.size()) - 1; i >= 0; --i) {
        const joue::Shape& shape = art.shapes[static_cast<std::size_t>(i)];
        if (shape.element.empty()) continue;
        if (shape.kind == joue::ShapeKind::Polygon) {
            auto points = shapePoints(art, shape, origin, pixelsPerMm, mirror);
            if (points.size() > 2 && insidePolygon(points, mouse)) return i;
        } else if (shape.kind == joue::ShapeKind::Polyline) {
            auto points = shapePoints(art, shape, origin, pixelsPerMm, mirror);
            float reach = std::max(4.0f, shape.width * pixelsPerMm);
            for (std::size_t k = 0; k + 1 < points.size(); ++k) {
                if (distanceToSegment(mouse, points[k], points[k + 1]) <= reach) return i;
            }
        } else {
            float y = mirror ? art.heightMm - shape.y - shape.h : shape.y;
            ImVec2 p0 = origin + ImVec2(shape.x, y) * pixelsPerMm;
            ImVec2 p1 = p0 + ImVec2(shape.w, shape.h) * pixelsPerMm;
            if (shape.kind == joue::ShapeKind::Ellipse) {
                ImVec2 c = (p0 + p1) * 0.5f, r = (p1 - p0) * 0.5f;
                float dx = (mouse.x - c.x) / r.x, dy = (mouse.y - c.y) / r.y;
                if (dx * dx + dy * dy <= 1.0f) return i;
            } else if (mouse.x >= p0.x && mouse.x <= p1.x && mouse.y >= p0.y && mouse.y <= p1.y) {
                return i;
            }
        }
    }
    return -1;
}

// Draws a module the way the original editors do: a dark outline, then every element in the module colour or dark.
// Shapes that belong to the selected or hovered element get a light outline.
void drawArt(ImDrawList* list, ImVec2 origin, float pixelsPerMm, int type, int colorId, bool mirror,
             const std::string& selected = std::string(), const std::string& hovered = std::string()) {
    joue::ModuleArt art = joue::moduleArt(type);
    joue::Rgb rgb = joue::moduleColor(colorId);
    ImU32 moduleColor = IM_COL32(rgb.r, rgb.g, rgb.b, 255);
    ImU32 dark = IM_COL32(51, 51, 51, 255);
    ImU32 outline = IM_COL32(29, 28, 33, 255);
    ImU32 selectColor = IM_COL32(15, 190, 255, 255);
    ImU32 hoverColor = IM_COL32(131, 239, 255, 200);
    ImVec2 size(art.widthMm * pixelsPerMm, art.heightMm * pixelsPerMm);
    list->AddRectFilled(origin, origin + size, outline, 4.5f * pixelsPerMm);
    if (!art.known) {
        ImVec2 inset(2.5f * pixelsPerMm, 2.5f * pixelsPerMm);
        list->AddRect(origin + inset, origin + size - inset, moduleColor, 3.0f * pixelsPerMm, 0, std::max(1.0f, 1.5f * pixelsPerMm));
        return;
    }
    auto drawOne = [&](const joue::Shape& shape, bool filled, ImU32 color, float thickness) {
        if (shape.kind == joue::ShapeKind::Polygon || shape.kind == joue::ShapeKind::Polyline) {
            std::vector<ImVec2> points = shapePoints(art, shape, origin, pixelsPerMm, mirror);
            if (points.size() < 2) return;
            if (shape.kind == joue::ShapeKind::Polygon) {
                if (filled) {
                    // The anti-aliased fill wants one winding order; mirroring flips it.
                    float area = 0.0f;
                    for (std::size_t i = 0; i < points.size(); ++i) {
                        const ImVec2& a = points[i];
                        const ImVec2& b = points[(i + 1) % points.size()];
                        area += a.x * b.y - b.x * a.y;
                    }
                    if (area < 0.0f) std::reverse(points.begin(), points.end());
                    list->AddConvexPolyFilled(points.data(), static_cast<int>(points.size()), color);
                } else {
                    list->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_Closed, thickness);
                }
            } else {
                list->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_None, filled ? std::max(1.0f, shape.width * pixelsPerMm) : thickness + std::max(1.0f, shape.width * pixelsPerMm));
            }
            return;
        }
        float y = mirror ? art.heightMm - shape.y - shape.h : shape.y;
        ImVec2 p0 = origin + ImVec2(shape.x, y) * pixelsPerMm;
        ImVec2 p1 = p0 + ImVec2(shape.w, shape.h) * pixelsPerMm;
        if (shape.kind == joue::ShapeKind::RoundRect && filled) {
            // A rectangle thinner than a pixel and a half (the frets in a small icon) is drawn as exactly one pixel on the pixel grid:
            // left as it is, one that covers no pixel centre would not be drawn at all, and which one depends on where it falls.
            float pixel = 1.0f / std::max(1.0f, ImGui::GetIO().DisplayFramebufferScale.x);
            auto onePixel = [&](float& a, float& b) {
                if (b - a < 1.5f * pixel) {
                    a = std::floor((a + b) * 0.5f / pixel) * pixel;
                    b = a + pixel;
                }
            };
            onePixel(p0.x, p1.x);
            onePixel(p0.y, p1.y);
        }
        if (shape.kind == joue::ShapeKind::RoundRect) {
            if (filled) list->AddRectFilled(p0, p1, color, shape.radius * pixelsPerMm);
            else list->AddRect(p0 - ImVec2(1, 1), p1 + ImVec2(1, 1), color, shape.radius * pixelsPerMm, 0, thickness);
        } else {
            if (filled) list->AddEllipseFilled((p0 + p1) * 0.5f, (p1 - p0) * 0.5f, color, 0.0f, 48);
            else list->AddEllipse((p0 + p1) * 0.5f, (p1 - p0) * 0.5f + ImVec2(1, 1), color, 0.0f, 48, thickness);
        }
    };
    for (const joue::Shape& shape : art.shapes) drawOne(shape, true, shape.fill == joue::ShapeFill::Module ? moduleColor : dark, 0.0f);
    for (const joue::Shape& shape : art.shapes) {
        if (belongsTo(shape.element, selected)) drawOne(shape, false, selectColor, 2.0f);
        else if (belongsTo(shape.element, hovered)) drawOne(shape, false, hoverColor, 1.5f);
    }
}

void drawLock(ImDrawList* list, ImVec2 origin, float size, ImU32 color) {
    float thickness = std::max(1.0f, size * 0.12f);
    ImVec2 center = origin + ImVec2(size * 0.5f, size * 0.42f);
    list->PathArcTo(center, size * 0.22f, 3.1415927f, 6.2831853f, 12);
    list->PathStroke(color, 0, thickness);
    list->AddLine(center + ImVec2(-size * 0.22f, 0), center + ImVec2(-size * 0.22f, size * 0.12f), color, thickness);
    list->AddLine(center + ImVec2(size * 0.22f, 0), center + ImVec2(size * 0.22f, size * 0.12f), color, thickness);
    list->AddRectFilled(origin + ImVec2(size * 0.2f, size * 0.5f), origin + ImVec2(size * 0.8f, size * 0.95f), color, size * 0.1f);
}

std::string timestamp() {
    auto now = std::chrono::system_clock::now();
    std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    char buffer[40];
    std::tm local = *std::localtime(&seconds);
    std::strftime(buffer, sizeof buffer, "%Y%m%d-%H%M%S", &local);
    char out[64];
    std::snprintf(out, sizeof out, "%s-%03d", buffer, static_cast<int>(millis));
    return out;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

struct FileKind {
    const char* label;
    const char* patterns;
};

#ifdef _WIN32
}  // namespace
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
namespace {

// Opens a file with the program the system uses for it (a PDF viewer for a PDF).
void openWithSystem(const std::string& path) { ShellExecuteA(nullptr, "open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

std::string utf8(const wchar_t* text) {
    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<std::size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

bool dialogsAvailable() { return true; }

std::wstring wide(const std::string& text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size > 0 ? size : 1), L'\0');
    if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), size);
    out.resize(out.empty() ? 0 : out.size() - 1);
    return out;
}

std::wstring dialogFilter(const std::vector<FileKind>& kinds, bool withAll) {
    std::wstring filter;
    for (const FileKind& kind : kinds) {
        filter += wide(kind.label) + L'\0';
        filter += wide(kind.patterns) + L'\0';
    }
    if (withAll) filter += std::wstring(L"All files") + L'\0' + L"*.*" + L'\0';
    filter += L'\0';
    return filter;
}

std::optional<std::string> chooseOpenFile(const std::vector<FileKind>& kinds) {
    wchar_t file[4096] = L"";
    std::wstring filter = dialogFilter(kinds, true);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof dialog;
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = file;
    dialog.nMaxFile = 4096;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) return std::nullopt;
    return utf8(file);
}

std::optional<std::string> chooseSaveFile(const std::vector<FileKind>& kinds, const std::string& defaultName) {
    wchar_t file[4096] = L"";
    std::wstring name = wide(defaultName);
    std::wcsncpy(file, name.c_str(), 4095);
    std::wstring filter = dialogFilter(kinds, false);
    std::wstring extension = wide(std::filesystem::path(defaultName).extension().string());
    if (!extension.empty() && extension[0] == L'.') extension.erase(0, 1);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof dialog;
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = file;
    dialog.nMaxFile = 4096;
    dialog.lpstrDefExt = extension.c_str();
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog)) return std::nullopt;
    return utf8(file);
}

#else
// Native file dialogs through the system's own helpers; returns nothing when cancelled or unavailable.
std::optional<std::string> runDialog(const std::string& command) {
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return std::nullopt;
    std::string out;
    char buffer[512];
    while (std::fgets(buffer, sizeof buffer, pipe)) out += buffer;
    int status = pclose(pipe);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (status != 0 || out.empty()) return std::nullopt;
    return out;
}

// Opens a file with the program the system uses for it (a PDF viewer for a PDF); the path is put between single quotes for the shell.
void openWithSystem(const std::string& path) {
    std::string quoted = "'";
    for (char c : path) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    quoted += "'";
#ifdef __APPLE__
    std::string command = "open " + quoted + " >/dev/null 2>&1 &";
#else
    std::string command = "xdg-open " + quoted + " >/dev/null 2>&1 &";
#endif
    if (std::system(command.c_str()) != 0) {
    }
}

bool dialogsAvailable() {
#ifdef __APPLE__
    return true;
#else
    return std::system("command -v zenity >/dev/null 2>&1") == 0;
#endif
}

std::string quotedForShell(const std::string& text) {
    std::string quoted = "'";
    for (char c : text) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return quoted + "'";
}

std::optional<std::string> chooseOpenFile(const std::vector<FileKind>& kinds) {
#ifdef __APPLE__
    std::string types;
    for (const FileKind& kind : kinds) {
        std::string patterns = kind.patterns;
        std::size_t at = 0;
        while ((at = patterns.find("*.", at)) != std::string::npos) {
            std::size_t end = patterns.find(';', at);
            std::string extension = patterns.substr(at + 2, end == std::string::npos ? std::string::npos : end - at - 2);
            types += (types.empty() ? "\"" : ", \"") + extension + "\"";
            at += 2;
        }
    }
    return runDialog("osascript -e 'POSIX path of (choose file with prompt \"" + std::string(kinds.empty() ? "Open" : kinds[0].label) + "\" of type {" + types + "})' 2>/dev/null");
#else
    std::string filters;
    for (const FileKind& kind : kinds) {
        std::string patterns = kind.patterns;
        for (char& c : patterns) {
            if (c == ';') c = ' ';
        }
        filters += " --file-filter=" + quotedForShell(std::string(kind.label) + " | " + patterns);
    }
    return runDialog("zenity --file-selection" + filters + " --file-filter='All files | *' 2>/dev/null");
#endif
}

std::optional<std::string> chooseSaveFile(const std::vector<FileKind>& kinds, const std::string& defaultName) {
#ifdef __APPLE__
    (void)kinds;
    return runDialog("osascript -e 'POSIX path of (choose file name with prompt \"Save as\" default name \"" + defaultName + "\")' 2>/dev/null");
#else
    std::string filters;
    for (const FileKind& kind : kinds) {
        std::string patterns = kind.patterns;
        for (char& c : patterns) {
            if (c == ';') c = ' ';
        }
        filters += " --file-filter=" + quotedForShell(std::string(kind.label) + " | " + patterns);
    }
    return runDialog("zenity --file-selection --save --confirm-overwrite --filename=" + quotedForShell(defaultName) + filters + " 2>/dev/null");
#endif
}
#endif

const std::vector<FileKind> LibraryFiles = {{"Joue library (*.xml)", "*.xml"}};
const std::vector<FileKind> LayoutFiles = {{"Module layout (*.bin, *.jouemod)", "*.bin;*.jouemod"}};
const std::vector<FileKind> LayoutSaveFiles = {{"Module layout (*.bin)", "*.bin"}, {"Shared module (*.jouemod)", "*.jouemod"}};
const std::vector<FileKind> BundleFiles = {{"Shared module (*.jouemod)", "*.jouemod"}};
const std::vector<FileKind> PdfFiles = {{"PDF (*.pdf)", "*.pdf"}};

std::optional<std::string> chooseOpenFile() { return chooseOpenFile(LibraryFiles); }
std::optional<std::string> chooseSaveFile() { return chooseSaveFile(LibraryFiles, "library.xml"); }

}  // namespace

std::string findPresets() {
    std::string base = executableDirectory();
    const char* relatives[] = {"/presets", "/../Resources/presets", "/../share/joue-revival/presets", "/../presets", "/../../presets", "/../../../presets"};
    for (const char* relative : relatives) {
        fs::path candidate = fs::path(base + relative) / "factoryLibrary.xml";
        std::error_code ec;
        if (fs::exists(candidate, ec)) return fs::weakly_canonical(candidate, ec).string();
    }
    for (const char* directory : {"presets", "."}) {
        std::error_code ec;
        fs::path candidate = fs::path(directory) / "factoryLibrary.xml";
        if (fs::exists(candidate, ec)) return fs::absolute(candidate, ec).string();
    }
    return {};
}

Editor::Editor(EditorOptions options) : options_(std::move(options)) {
    fs::create_directories(options_.dataDir);
    libraryPath_ = (fs::path(options_.dataDir) / "library.xml").string();
    pendingElement_ = options_.element;
    if (dialogsAvailable()) {
        designer_.chooseOpen = [] { return chooseOpenFile(LayoutFiles); };
        designer_.chooseSave = [] { return chooseSaveFile(LayoutSaveFiles, "layout.bin"); };
        designer_.chooseShare = [] { return chooseSaveFile(BundleFiles, "layout.jouemod"); };
        designer_.choosePdf = [] { return chooseSaveFile(PdfFiles, "layout.pdf"); };
    }
    designer_.openExternally = [](const std::string& path) { openWithSystem(path); };
    designer_.canLoadTemporarily = [this] { return live_.open && live_.canLoadTemporarily() && !live_.playBoard(); };
    designer_.playBoard = [this] { return live_.open && live_.playBoard(); };
    designer_.newTagIn = [this](int slot) { return live_.open && live_.newTagIn(slot); };
    designer_.loadTemporarily = [this](const joue::Bytes& blob) { live_.requestTemporaryLoad(blob); };
    designer_.loadStatus = [this] { return live_.pushStatus(); };
    designer_.canWriteTag = [this] { return live_.open && live_.canWriteTag() && !live_.playBoard(); };
    designer_.writeTag = [this](int slot, const joue::Bytes& layout) { live_.requestWriteTag(slot, layout); };
    designer_.eraseTag = [this](int slot) { live_.requestEraseTag(slot); };
    designer_.slotModule = [this](int slot) {
        for (const LiveView::LiveModule& m : live_.modules()) {
            if (m.raw.empty()) continue;
            int span = std::max(1, joue::moduleSlots(m.raw[0]));
            if (m.slot <= slot && slot < m.slot + span) return std::make_pair(true, m.raw);
        }
        return std::make_pair(false, joue::Bytes());
    };
    designer_.savedModules = [this] { return savedModules(); };
    live_.onEdit = [this](int slot, const joue::Bytes& blob) { openModuleFromInstrument(slot, blob); };
    live_.mackieName = [this](const joue::Bytes& blob) { return mackiePresetFor(blob); };
    aboutPopup_ = options_.about;
    live_.safeGraphics = options_.safeGraphics;
    loadUiSettings();
    applyMixerSpeed();
    mixer_.setOptions(mixerOptions_);
    if (mixerSwapManual_) mixer_.setPairsSwapped(mixerSwapValue_);
    mixer_.setFaderMode(static_cast<joue::mixer::FaderMode>(mixerMode_));
    if (options_.noTouches) live_.listenToPlay = false;
    live_.setPlayHook([this](const joue::Bytes& message) { mixer_.fromSurface(message); });
    live_.open = true;  // the live instrument is part of the window; Hide in it or View > Live instrument closes it
    if (!options_.designer.empty()) {
        designer_.open = true;
        if (options_.designer != "new") designer_.openFile(options_.designer);
        designer_.selectElement(options_.designerElement);
    }
    if (!options_.library.empty()) {
        openFromPath(options_.library);
        dirty_ = false;
    } else if (fs::exists(libraryPath_)) {
        try {
            loadRoot(joue::parseLibrary(readFile(libraryPath_)), "Loaded your saved library.");
        } catch (const std::exception& error) {
            setStatus(std::string(libraryPath_) + " could not be read: " + error.what(), true);
        }
    } else {
        std::string presets = findPresets();
        if (!presets.empty()) {
            try {
                loadRoot(joue::parseLibrary(readFile(presets)), "Factory presets loaded. Save keeps them, with your changes, in your own library.");
            } catch (const std::exception& error) {
                setStatus(presets + " could not be read: " + error.what(), true);
            }
        }
    }
    if (root_ && !options_.select.empty()) {
        walk(*root_, [&](Node& n) {
            if (n.tag == "Module" && n.name() == options_.select) selected_ = &n;
        });
    }
}

std::string Editor::title() const { return std::string(about::AppName) + (dirty_ ? " *" : ""); }

void Editor::setStatus(const std::string& message, bool error) {
    status_ = joue::i18n::message(message);
    statusError_ = error;
}

std::string Editor::snapshot() const { return joue::serializeLibrary(*root_); }

void Editor::rebuildObserved() {
    observed_.clear();
    if (!root_) return;
    walk(*root_, [&](Node& n) {
        if (n.tag != "Setting" || n.name().empty()) return;
        const std::string* value = n.attr("value");
        int low = 0, high = 0;
        if (!value || parseRange(*value, low, high)) return;
        observed_[n.name()].insert(*value);
    });
}

// The Mackie presets are built in: the folder is made again at every start from the preset files that come with the program, right after
// the Play presets, open and locked (Duplicate makes an editable copy), so it always follows the version of the program.
void Editor::addMackieFolder() {
    if (!root_ || !moduleList(*root_)) return;
    std::string factory = findPresets();
    if (factory.empty()) return;
    fs::path directory = fs::path(factory).parent_path();
    std::vector<std::unique_ptr<Node>> modules;
    std::vector<MackiePreset> known;
    std::map<int, std::shared_ptr<Node>> references;
    try {
        std::unique_ptr<Node> factoryLibrary = joue::parseLibrary(readFile(factory));
        walk(*factoryLibrary, [&](Node& n) {
            if (n.tag != "Module") return;
            int type = std::atoi(stringValue(n, "Type").c_str());
            if (!references.count(type)) references[type] = std::shared_ptr<Node>(n.clone().release());
        });
    } catch (const std::exception&) {
    }
    for (const char* file : {"scaler-mixer.xml", "mackie-presets.xml"}) {
        fs::path path = directory / file;
        std::error_code ec;
        if (!fs::exists(path, ec)) continue;
        try {
            std::unique_ptr<Node> source = joue::parseLibrary(readFile(path.string()));
            walk(*source, [&](Node& n) {
                if (n.tag != "Module") return;
                std::unique_ptr<Node> copy = n.clone();
                setString(*copy, "ReadOnly", "1");
                MackiePreset preset;
                preset.type = std::atoi(stringValue(*copy, "Type").c_str());
                preset.name = n.name();
                const std::string untried = " (untried)";
                if (preset.name.size() > untried.size() && preset.name.compare(preset.name.size() - untried.size(), untried.size(), untried) == 0) preset.name.erase(preset.name.size() - untried.size());
                preset.node = copy->clone();
                auto reference = references.find(preset.type);
                if (reference != references.end()) preset.reference = reference->second;
                known.push_back(std::move(preset));
                modules.push_back(std::move(copy));
            });
        } catch (const std::exception&) {
        }
    }
    if (modules.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mackieMutex_);
        mackiePresets_ = std::move(known);
    }
    auto& top = entriesOf(*moduleList(*root_));
    for (std::size_t i = top.size(); i-- > 0;) {
        if (top[i]->tag == "Folder" && top[i]->name() == "Mackie presets") top.erase(top.begin() + static_cast<std::ptrdiff_t>(i));
    }
    auto folder = std::make_unique<Node>();
    folder->tag = "Folder";
    folder->attrs = {{"name", "Mackie presets"}};
    setString(*folder, "IsExpanded", "1");
    auto& inside = entriesOf(*folder);
    for (auto& module : modules) inside.push_back(std::move(module));
    std::size_t at = top.size();
    for (std::size_t i = 0; i < top.size(); ++i) {
        if (top[i]->tag == "Folder" && top[i]->name() == "Play Factory presets") at = i + 1;
    }
    top.insert(top.begin() + static_cast<std::ptrdiff_t>(at), std::move(folder));
}

namespace {

// A module made in the module designer whose pads all send Mackie Control notes is a Mackie Control module too.
std::pair<std::string, std::string> customMackieLayout(const joue::Bytes& blob) {
    try {
        joue::Design design = joue::Design::fromBytes(blob);
        int pads = 0;
        for (std::size_t k = 0; k < design.count(); ++k) {
            if (!design.hasBox(k)) continue;
            joue::ElementHeader h = design.header(k);
            if (h.type != joue::element::Pad) continue;
            int note = -1;
            for (const joue::FieldSpec& f : joue::bodyFields(h.type, h.version)) {
                if (std::string(f.name) == "Note") note = design.field(k, f);
            }
            if (note < 0 || joue::mixer::noteName(note).empty()) return {};
            ++pads;
        }
        if (pads > 0) return {"Custom Mackie Control layout", ""};
    } catch (const std::exception&) {
    }
    return {};
}

}  // namespace

// The name of the Mackie Control preset that a module's bytes carry: the settings in which that preset differs from the factory preset are there.
std::pair<std::string, std::string> Editor::mackiePresetFor(const joue::Bytes& blob) {
    if (blob.size() < 12) return {};
    const joue::ModuleBindings* bindings = joue::moduleBindings(blob[0]);
    if (!bindings) return customMackieLayout(blob);
    std::lock_guard<std::mutex> lock(mackieMutex_);
    std::pair<std::string, std::string> best;
    int bestAgree = 0, bestDisagree = 0;
    for (MackiePreset& preset : mackiePresets_) {
        if (preset.type != blob[0] || !preset.node || !preset.reference) continue;
        try {
            int agree = 0, disagree = 0;
            if (!joue::presetHolds(*bindings, blob, *preset.node, *preset.reference, &agree, &disagree)) continue;
            if (best.first.empty() || disagree < bestDisagree || (disagree == bestDisagree && agree > bestAgree)) {
                best = {preset.name, preset.reference->name()};
                bestAgree = agree;
                bestDisagree = disagree;
            }
        } catch (const std::exception&) {
        }
    }
    return best;
}

// What a bug report needs, as one text in English: the version, the device information, the detection log, the modules and Mackie Control.
std::string Editor::bugReportText() {
#if defined(_WIN32)
    const char* system = "Windows";
#elif defined(__APPLE__)
    const char* system = "macOS";
#else
    const char* system = "Linux";
#endif
    std::string text = std::string("Joue Revival ") + about::Version + " (" + system + "), language " + joue::i18n::languageCode(joue::i18n::language()) + "\n\n";
    text += "## Device information\n";
    std::vector<std::pair<std::string, std::string>> info = live_.deviceInfo();
    if (info.empty()) text += "(not read yet: View > Device information, then Read again)\n";
    for (const auto& line : info) text += line.first + ": " + line.second + "\n";
    text += "\n## Modules on the instrument\n";
    std::vector<LiveView::LiveModule> modules = live_.modules();
    if (modules.empty()) text += "(none detected)\n";
    for (const LiveView::LiveModule& m : modules) {
        if (m.raw.size() < 4) continue;
        text += "slot " + std::to_string(m.slot) + ": " + joue::moduleName(m.raw[0]) + ", type " + std::to_string(m.raw[0]) + ", version " + std::to_string(m.raw[1]) + ", " + std::to_string(m.raw.size()) + " bytes";
        std::pair<std::string, std::string> mackie = mackiePresetFor(m.raw);
        if (!mackie.first.empty()) text += ", Mackie Control: " + mackie.first;
        text += "\n";
    }
    text += "\n## Detection log\n";
    std::vector<std::string> log = live_.logLines();
    if (log.empty()) text += "(empty)\n";
    for (const std::string& line : log) text += line + "\n";
    MixerBridge::View view = mixer_.view();
    text += "\n## Mackie Control\n";
    text += std::string("switched on: ") + (mixer_.enabled ? "yes" : "no") + ", connected: " + (view.connected ? "yes" : "no") + ", pass-through: " + (mixerOptions_.passThrough ? "yes" : "no") + ", own port: " + (mixerVirtual_ ? "yes" : "no") + "\n";
    text += "received " + std::to_string(view.received) + ", sent " + std::to_string(view.sent) + ", from the DAW " + std::to_string(view.fromDaw) + "\n";
    std::size_t from = view.lines.size() > 40 ? view.lines.size() - 40 : 0;
    for (std::size_t i = from; i < view.lines.size(); ++i) text += view.lines[i].text + "\n";
    return text;
}

void Editor::copyBugReport() {
    ImGui::SetClipboardText(bugReportText().c_str());
    setStatus("Bug report copied to the clipboard: paste it in a GitHub issue.");
}

void Editor::loadRoot(std::unique_ptr<Node> root, const std::string& message, bool builtIns) {
    root_ = std::move(root);
    joue::lockFactoryPresets(*root_);
    if (builtIns) addMackieFolder();
    selected_ = nullptr;
    dirty_ = false;
    undo_.clear();
    redo_.clear();
    pending_.reset();
    lastSnapshot_ = snapshotState();
    rebuildObserved();
    setStatus(message);
}

void Editor::openFromPath(const std::string& path) {
    try {
        loadRoot(joue::parseLibrary(readFile(path)), "Opened " + fs::path(path).filename().string() + ". Use Save to keep it in your library.");
        dirty_ = true;
    } catch (const std::exception& error) {
        setStatus(error.what(), true);
    }
}

// Every save keeps the previous file as a timestamped backup, so no version is ever lost.
bool Editor::saveLibrary() {
    if (!root_) return false;
    try {
        std::string xml = snapshot();
        fs::path target = libraryPath_;
        std::string backupNote;
        if (fs::exists(target)) {
            fs::path backups = target.parent_path() / "backups";
            fs::create_directories(backups);
            fs::copy_file(target, backups / ("library-" + timestamp() + ".xml"));
            std::vector<fs::path> old;
            for (const auto& entry : fs::directory_iterator(backups)) {
                if (entry.path().filename().string().rfind("library-", 0) == 0) old.push_back(entry.path());
            }
            std::sort(old.begin(), old.end(), std::greater<>());
            for (std::size_t i = 200; i < old.size(); ++i) fs::remove(old[i]);
            backupNote = " (previous version kept in backups)";
        }
        fs::path temporary = target;
        temporary += ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary);
            out << xml;
            if (!out) throw std::runtime_error("Cannot write " + temporary.string());
        }
        fs::rename(temporary, target);
        dirty_ = false;
        setStatus("Saved to " + target.string() + backupNote);
        return true;
    } catch (const std::exception& error) {
        setStatus(error.what(), true);
        return false;
    }
}

namespace {

std::vector<std::unique_ptr<Node>> userEntries(Node& owner) {
    std::vector<std::unique_ptr<Node>> kept;
    for (auto& entry : entriesOf(owner)) {
        if (entry->tag == "Module") {
            if (!flag(*entry, "ReadOnly")) kept.push_back(entry->clone());
        } else if (entry->tag == "Folder") {
            std::vector<std::unique_ptr<Node>> inner = userEntries(*entry);
            if (inner.empty()) continue;
            std::unique_ptr<Node> folder = entry->clone();
            auto& list = entriesOf(*folder);
            list.clear();
            for (auto& item : inner) list.push_back(std::move(item));
            kept.push_back(std::move(folder));
        }
    }
    return kept;
}

int countModules(Node& owner) {
    int count = 0;
    for (auto& entry : entriesOf(owner)) {
        if (entry->tag == "Module") ++count;
        else if (entry->tag == "Folder") count += countModules(*entry);
    }
    return count;
}

int countModules(std::vector<std::unique_ptr<Node>>& items) {
    int count = 0;
    for (auto& item : items) count += item->tag == "Module" ? 1 : countModules(*item);
    return count;
}

std::string lowerAscii(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool matchesSearch(Node& node, const std::string& needle) {
    if (needle.empty()) return true;
    if (lowerAscii(node.name()).find(needle) != std::string::npos) return true;
    if (node.tag == "Module") return lowerAscii(joue::moduleName(intValue(node, "Type"))).find(needle) != std::string::npos;
    for (auto& entry : entriesOf(node)) {
        if ((entry->tag == "Folder" || entry->tag == "Module") && matchesSearch(*entry, needle)) return true;
    }
    return false;
}

bool anyEntryMatches(Node& owner, const std::string& needle) {
    for (auto& entry : entriesOf(owner)) {
        if ((entry->tag == "Folder" || entry->tag == "Module") && matchesSearch(*entry, needle)) return true;
    }
    return false;
}

}  // namespace

void Editor::importPresets(const std::string& path) {
    if (!root_ || !moduleList(*root_)) return;
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) throw std::runtime_error("Cannot read " + path);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::unique_ptr<Node> source = joue::parseLibrary(text);
        Node* sourceList = moduleList(*source);
        std::vector<std::unique_ptr<Node>> kept;
        if (sourceList) kept = userEntries(*sourceList);
        int count = countModules(kept);
        if (count == 0) {
            setStatus("No presets of yours were found in this file: the locked factory presets are not imported.", true);
            return;
        }
        std::string folderName = "Imported from " + std::filesystem::path(path).stem().string();
        beginStructural();
        auto folder = std::make_unique<Node>();
        folder->tag = "Folder";
        folder->attrs = {{"name", folderName}};
        setString(*folder, "IsExpanded", "1");
        Node* created = folder.get();
        entriesOf(*moduleList(*root_)).push_back(std::move(folder));
        auto& list = entriesOf(*created);
        for (auto& item : kept) list.push_back(std::move(item));
        selected_ = created;
        endStructural();
        setStatus("Imported " + std::to_string(count) + (count == 1 ? " preset" : " presets") + " into the folder " + folderName + ". Save keeps them.");
    } catch (const std::exception& error) {
        setStatus(error.what(), true);
    }
}

void Editor::exportMine(const std::string& path) {
    if (!root_ || !moduleList(*root_)) return;
    try {
        std::vector<std::unique_ptr<Node>> kept = userEntries(*moduleList(*root_));
        int count = countModules(kept);
        if (count == 0) {
            setStatus("You have no presets of your own to export: the locked factory presets are not exported.", true);
            return;
        }
        std::unique_ptr<Node> library = joue::emptyLibrary();
        Node* list = moduleList(*library);
        if (!list) throw std::runtime_error("Cannot build the library to export.");
        for (auto& item : kept) entriesOf(*list).push_back(std::move(item));
        std::ofstream out(path, std::ios::binary);
        out << joue::serializeLibrary(*library);
        if (!out) throw std::runtime_error("Cannot write " + path);
        setStatus("Exported " + std::to_string(count) + (count == 1 ? " preset" : " presets") + " to " + path);
    } catch (const std::exception& error) {
        setStatus(error.what(), true);
    }
}

void Editor::exportCopy(const std::string& path) {
    if (!root_) return;
    try {
        std::ofstream out(path, std::ios::binary);
        out << snapshot();
        if (!out) throw std::runtime_error("Cannot write " + path);
        setStatus("Exported a copy to " + path);
    } catch (const std::exception& error) {
        setStatus(error.what(), true);
    }
}

// ---- undo: snapshots of the serialized library; text edits are grouped until the field is released

void Editor::markChanged() {
    changedThisFrame_ = true;
    dirty_ = true;
}

Editor::State Editor::snapshotState() const {
    State state;
    state.xml = snapshot();
    if (root_ && selected_) state.selection = pathTo(*root_, selected_);
    return state;
}

void Editor::flushPendingUndo() {
    if (!pending_ || !root_) return;
    undo_.push_back(*pending_);
    if (undo_.size() > 100) undo_.erase(undo_.begin());
    redo_.clear();
    pending_.reset();
    lastSnapshot_ = snapshotState();
}

void Editor::beginStructural() {
    flushPendingUndo();
    lastSnapshot_.selection = root_ && selected_ ? pathTo(*root_, selected_) : std::vector<int>();
}

void Editor::endStructural() {
    undo_.push_back(lastSnapshot_);
    if (undo_.size() > 100) undo_.erase(undo_.begin());
    redo_.clear();
    lastSnapshot_ = snapshotState();
    dirty_ = true;
}

void Editor::restore(const State& state) {
    root_ = joue::parseLibrary(state.xml);
    selected_ = nodeAt(*root_, state.selection);
    rebuildObserved();
    lastSnapshot_ = state;
    dirty_ = true;
}

void Editor::undo() {
    flushPendingUndo();
    if (undo_.empty() || !root_) return;
    redo_.push_back(snapshotState());
    State previous = undo_.back();
    undo_.pop_back();
    restore(previous);
}

void Editor::redo() {
    flushPendingUndo();
    if (redo_.empty() || !root_) return;
    undo_.push_back(snapshotState());
    State next = redo_.back();
    redo_.pop_back();
    restore(next);
}

// ---- library actions

void Editor::newFolder() {
    beginStructural();
    auto folder = std::make_unique<Node>();
    folder->tag = "Folder";
    folder->attrs = {{"name", "New folder"}};
    setString(*folder, "IsExpanded", "1");
    Node* target = selected_ && selected_->tag == "Folder" ? selected_ : moduleList(*root_);
    Node* created = folder.get();
    entriesOf(*target).push_back(std::move(folder));
    entriesOf(*created);
    selected_ = created;
    endStructural();
}

void Editor::duplicateSelected() {
    auto where = selected_ ? locate(*moduleList(*root_), selected_) : std::nullopt;
    if (!where) return;
    beginStructural();
    auto copy = selected_->clone();
    copy->attrRef("name") = selected_->name() + " copy";
    unlock(*copy);
    Node* created = copy.get();
    where->list->insert(where->list->begin() + static_cast<long>(where->index) + 1, std::move(copy));
    selected_ = created;
    endStructural();
}

void Editor::moveSelected(int direction) {
    auto where = selected_ ? locate(*moduleList(*root_), selected_) : std::nullopt;
    if (!where) return;
    long target = static_cast<long>(where->index) + direction;
    if (target < 0 || target >= static_cast<long>(where->list->size())) return;
    beginStructural();
    std::swap((*where->list)[where->index], (*where->list)[static_cast<std::size_t>(target)]);
    endStructural();
}

void Editor::deleteSelected() {
    auto where = selected_ ? locate(*moduleList(*root_), selected_) : std::nullopt;
    if (!where) return;
    if (joue::containsLockedModule(*selected_)) {
        setStatus("Locked factory presets cannot be deleted.", true);
        return;
    }
    beginStructural();
    where->list->erase(where->list->begin() + static_cast<long>(where->index));
    selected_ = nullptr;
    endStructural();
}

// ---- drawing

namespace {

// A disabled control is drawn in plain grey, not in the dimmed blue of the theme: the colours of the control are replaced while it is
// disabled. Begin and end come in pairs, like ImGui::BeginDisabled, which they call.
std::vector<bool>& greyStack() {
    static std::vector<bool> stack;
    return stack;
}

void beginGrey(bool disabled) {
    ImGui::BeginDisabled(disabled);
    greyStack().push_back(disabled);
    if (!disabled) return;
    const ImVec4 frame(0.20f, 0.20f, 0.20f, 1.0f), text(0.50f, 0.50f, 0.50f, 1.0f), mark(0.45f, 0.45f, 0.45f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, frame);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, frame);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, frame);
    ImGui::PushStyleColor(ImGuiCol_Button, frame);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, frame);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, frame);
    ImGui::PushStyleColor(ImGuiCol_CheckMark, mark);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, mark);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, mark);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.30f, 0.30f, 0.30f, 0.6f));
}

void endGrey() {
    bool disabled = !greyStack().empty() && greyStack().back();
    if (!greyStack().empty()) greyStack().pop_back();
    if (disabled) ImGui::PopStyleColor(11);
    ImGui::EndDisabled();
}

}  // namespace

bool Editor::editText(const char* id, std::string& value, bool disabled, float width) {
    beginGrey(disabled);
    if (width > 0) ImGui::SetNextItemWidth(width);
    bool changed = ImGui::InputText(id, &value);
    endGrey();
    if (changed) markChanged();
    return changed;
}

void Editor::draw() {
    applyTouchSelection();
    pollUpdateCheck();
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) helpOpen_ = true;
    if (quitRequested_) {
        if (dirty_) quitPopup_ = true;
        else quit_ = true;
        quitRequested_ = false;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin(tr("root"), nullptr, flags);
    ImGui::PopStyleVar();

    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S)) saveLibrary();
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
    else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z) && !ImGui::GetIO().WantTextInput) undo();

    drawMenuBar();
    autoBackup();

    float footer = ImGui::GetFrameHeightWithSpacing();
    float uiScale = ImGui::GetFontSize() / 15.0f;
    if (live_.open) {
        // the instrument sits in a panel above the columns; the strip under it is a handle to change its height
        if (liveHeight_ <= 0) liveHeight_ = 250.0f * uiScale;
        liveHeight_ = std::max(150.0f * uiScale, std::min(liveHeight_, ImGui::GetContentRegionAvail().y * 0.7f));
        live_.drawPanel(liveHeight_);
        ImVec2 handle = ImGui::GetCursorScreenPos();
        float handleWidth = ImGui::GetContentRegionAvail().x;
        ImGui::InvisibleButton("##instrumentsplit", ImVec2(handleWidth, 9.0f * uiScale));
        bool hot = ImGui::IsItemHovered(), dragging = ImGui::IsItemActive();
        if (dragging) liveHeight_ += ImGui::GetIO().MouseDelta.y;
        if (hot && ImGui::IsMouseDoubleClicked(0)) liveHeight_ = 250.0f * uiScale;
        if (hot || dragging) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            ImGui::SetTooltip("%s", tr("Drag up or down to change the height of the live instrument. Double-click for the usual height."));
        }
        ImU32 grip = dragging ? IM_COL32(150, 170, 220, 255) : hot ? IM_COL32(120, 135, 175, 255) : IM_COL32(75, 80, 95, 255);
        ImDrawList* list = ImGui::GetWindowDrawList();
        float cx = handle.x + handleWidth * 0.5f, cy = handle.y + 4.5f * uiScale;
        list->AddRectFilled(ImVec2(cx - 36.0f * uiScale, cy - 2.0f * uiScale), ImVec2(cx + 36.0f * uiScale, cy + 2.0f * uiScale), grip, 2.0f * uiScale);
        for (int k = -2; k <= 2; ++k) list->AddCircleFilled(ImVec2(cx + k * 9.0f * uiScale, cy), 1.1f * uiScale, IM_COL32(20, 20, 24, 255));
    }
    // one column: the buttons on top, which do not scroll, and under them the list, which does
    ImGui::BeginChild("treecolumn", ImVec2(340.0f * (ImGui::GetFontSize() / 15.0f), -footer), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawTreeToolbar();
    ImGui::BeginChild("tree", ImVec2(0, 0));
    drawTree();
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("content", ImVec2(0.0f, -footer), ImGuiChildFlags_Borders);
    drawContent();
    ImGui::EndChild();

    {
        // the message at the left, clipped so that it never runs under the version, which is at the right
        std::string version = std::string("v") + about::Version;
        float versionWidth = ImGui::CalcTextSize(version.c_str()).x;
        float windowWidth = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x;
        ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::PushClipRect(at, ImVec2(at.x + windowWidth - versionWidth - 24.0f * uiScale, at.y + ImGui::GetFontSize() * 2.0f), true);
        if (statusError_) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
        ImGui::TextUnformatted(((dirty_ ? "Unsaved changes. " : "") + status_).c_str());
        if (statusError_) ImGui::PopStyleColor();
        ImGui::PopClipRect();
        ImGui::SameLine(windowWidth - versionWidth);
        ImGui::TextDisabled("%s", version.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(tr("About %s"), about::AppName);
        if (ImGui::IsItemClicked()) aboutPopup_ = true;
    }

    drawPopups();
    drawAbout();
    drawDeviceInfoWindow();
    drawMixerWindow();
    drawHelp();
    drawComparePopup();
    ImGui::End();
    designer_.draw();

    // Group in-place edits: take the snapshot from before the first change and commit once the field is released.
    if (changedThisFrame_ && !pending_) {
        pending_ = lastSnapshot_;
        pending_->selection = root_ && selected_ ? pathTo(*root_, selected_) : std::vector<int>();
    }
    if (pending_ && !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(0)) flushPendingUndo();
    changedThisFrame_ = false;
}

// The layout of a module saved as a file of the data folder before anything is changed; the path, or nothing when it failed.
std::string Editor::backupLayout(int slot, const joue::Bytes& blob) {
    if (blob.empty()) return {};
    fs::path directory = fs::path(options_.dataDir) / "module-backups";
    std::error_code ignored;
    fs::create_directories(directory, ignored);
    std::string name = joue::moduleName(blob[0]);
    for (char& c : name) {
        if (c == ' ') c = '_';
    }
    std::string path = (directory / ("slot" + std::to_string(slot) + "-" + name + "-" + timestamp() + "-original.bin")).string();
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
    return out ? path : std::string();
}

// Every module the live window shows is saved once as a file (module-backups/saved), so that a worn tag can be written again to a new one.
void Editor::autoBackup() {
    for (const LiveView::LiveModule& m : live_.modules()) {
        if (m.raw.size() < joue::InstrumentHeader::Length) continue;
        std::uint64_t hash = 1469598103934665603ull;
        for (std::uint8_t b : m.raw) hash = (hash ^ b) * 1099511628211ull;
        if (!backedUp_.insert(hash).second) continue;
        fs::path directory = fs::path(options_.dataDir) / "module-backups" / "saved";
        std::error_code ignored;
        fs::create_directories(directory, ignored);
        std::string name = joue::moduleName(m.raw[0]);
        for (char& c : name) {
            if (c == ' ') c = '_';
        }
        char digits[24];
        std::snprintf(digits, sizeof digits, "%08x", static_cast<unsigned>(hash & 0xFFFFFFFFu));
        fs::path path = directory / (name + "-" + digits + ".bin");
        if (fs::exists(path, ignored)) continue;
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(m.raw.data()), static_cast<std::streamsize>(m.raw.size()));
    }
}

std::vector<std::pair<std::string, std::string>> Editor::savedModules() {
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    std::error_code ignored;
    for (const fs::directory_entry& entry : fs::directory_iterator(fs::path(options_.dataDir) / "module-backups" / "saved", ignored)) {
        if (entry.path().extension() == ".bin") files.emplace_back(entry.last_write_time(ignored), entry.path());
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& file : files) {
        if (out.size() >= 15) break;
        out.emplace_back(file.second.stem().string(), file.second.string());
    }
    return out;
}

// The module in a slot becomes a library module that looks like the factory preset of its type, filled with what the module holds.
// Its layout is saved as a file first, before anything is changed.
void Editor::openModuleFromInstrument(int slot, const joue::Bytes& blob) {
    if (!root_ || blob.size() < joue::InstrumentHeader::Length) return;
    int type = blob[0];
    std::string typeName = joue::moduleName(type);
    const joue::ModuleBindings* bindings = joue::moduleBindings(type);
    std::string backup = backupLayout(slot, blob);
    if (backup.empty()) {
        setStatus("The layout of the module could not be saved, so it is not opened.", true);
        return;
    }
    if (!bindings || !joue::structureMatches(*bindings, blob)) {
        std::string edited = backup;
        std::size_t at = edited.rfind("-original.bin");
        if (at != std::string::npos) edited.replace(at, 13, "-edited.bin");
        if (designer_.openBlob(blob, edited, "the layout of slot " + std::to_string(slot))) {
            setStatus("Slot " + std::to_string(slot) + ": opened in the module designer, as a custom layout. The original is saved as " + backup + "; Save writes " + edited + ".");
            return;
        }
    }
    if (!bindings) {
        setStatus("The settings of " + typeName + " modules cannot be read from a module yet. Its layout is saved as " + backup + ".", true);
        return;
    }
    if (!joue::structureMatches(*bindings, blob)) {
        setStatus("This " + typeName + " module does not have the records of the factory layout, so its settings cannot be shown. Its layout is saved as " + backup + ".", true);
        return;
    }
    Node* templateModule = nullptr;
    walk(*root_, [&](Node& n) {
        if (n.tag != "Module" || templateModule || links_.count(n.name())) return;
        Node* typeEntry = kid(n, "String", "Type");
        if (typeEntry && typeEntry->attr("value") && std::atoi(typeEntry->attr("value")->c_str()) == type) templateModule = &n;
    });
    if (!templateModule) {
        setStatus("The library has no " + typeName + " preset to show this module with. Open a library that holds the factory presets (File > Open...). Its layout is saved as " + backup + ".", true);
        return;
    }
    auto created = joue::moduleFromBlob(*templateModule, *bindings, blob);
    std::string name = "Slot " + std::to_string(slot) + ": " + typeName;
    created->attrRef("name") = name;
    InstrumentLink link;
    link.slot = slot;
    link.original = link.current = blob;
    link.backup = backup;
    link.bindings = bindings;
    link.initial = joue::collectValues(*created);
    link.bound = joue::boundSettings(*bindings);

    beginStructural();
    Node* list = moduleList(*root_);
    Node* folder = nullptr;
    for (auto& entry : entriesOf(*list)) {
        if (entry->tag == "Folder" && entry->name() == "From the instrument") folder = entry.get();
    }
    if (!folder) {
        auto made = std::make_unique<Node>();
        made->tag = "Folder";
        made->attrs = {{"name", "From the instrument"}};
        setString(*made, "IsExpanded", "1");
        folder = made.get();
        entriesOf(*list).push_back(std::move(made));
        entriesOf(*folder);
    }
    auto& entries = entriesOf(*folder);
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const std::unique_ptr<Node>& n) { return n->tag == "Module" && n->name() == name; }), entries.end());
    Node* shown = created.get();
    entries.push_back(std::move(created));
    selected_ = shown;
    endStructural();
    links_[name] = std::move(link);
    setStatus("Read slot " + std::to_string(slot) + ". The original layout is saved as " + backup + ".");
}

// What was edited is written into the blob that was read; the module is then filled again from the result, so that a group
// setting and the settings of its elements agree.
void Editor::pushLinked(Node& module, InstrumentLink& link, bool restore) {
    joue::Bytes edited = link.original;
    if (!restore) {
        joue::SettingValues now = joue::collectValues(module), changes;
        for (const auto& kv : now) {
            auto before = link.initial.find(kv.first);
            if (before == link.initial.end() || before->second != kv.second) changes[kv.first] = kv.second;
        }
        changes = joue::completeActionChanges(*link.bindings, now, changes);  // a new Action is written with the values that are shown
        edited = joue::encodeSettings(*link.bindings, link.current, changes);
        if (edited == link.current) {
            setStatus("Nothing to push: the settings that can be written are the same as on the module.");
            return;
        }
        std::string base = link.backup;
        std::size_t at = base.rfind("-original.bin");
        std::string copy = (at == std::string::npos ? base : base.substr(0, at)) + "-edited-" + timestamp() + ".bin";
        std::ofstream out(copy, std::ios::binary);
        out.write(reinterpret_cast<const char*>(edited.data()), static_cast<std::streamsize>(edited.size()));
        if (!out) {
            setStatus("Not pushed: the copy of the edited layout could not be saved as " + copy, true);
            return;
        }
        setStatus("The edited layout is saved as " + copy + " and is being written to slot " + std::to_string(link.slot) + ".");
    }
    beginStructural();
    joue::applyValues(module, joue::decodeSettings(*link.bindings, edited));
    endStructural();
    link.initial = joue::collectValues(module);
    link.current = edited;
    live_.requestPush(link.slot, link.original, edited);
}

// A library module (a preset from the file, or a module read earlier) is written into the module of the same type that is on the
// instrument: what the table covers is taken from the library module, the rest of the module stays as it is.
void Editor::uploadPreset(Node& module, int slot) {
    Node* typeEntry = kid(module, "String", "Type");
    int type = typeEntry && typeEntry->attr("value") ? std::atoi(typeEntry->attr("value")->c_str()) : 0;
    const joue::ModuleBindings* bindings = joue::moduleBindings(type);
    joue::Bytes base;
    for (const LiveView::LiveModule& m : live_.modules()) {
        if (m.slot == slot) base = m.raw;
    }
    if (!bindings || base.empty()) {
        setStatus("Nothing was uploaded: the module of slot " + std::to_string(slot) + " is not there any more.", true);
        return;
    }
    std::string why = joue::presetMismatch(module, base);
    if (!why.empty()) {
        setStatus(why, true);
        return;
    }
    joue::Bytes edited = joue::presetToBlob(*bindings, base, module);
    if (edited == base) {
        setStatus("Nothing to upload: the module in slot " + std::to_string(slot) + " already holds the settings of this preset.");
        return;
    }
    std::string backup = backupLayout(slot, base);
    if (backup.empty()) {
        setStatus("Not uploaded: the layout of the module could not be saved first.", true);
        return;
    }
    std::string copy = backup;
    std::size_t at = copy.rfind("-original.bin");
    copy = (at == std::string::npos ? copy : copy.substr(0, at)) + "-uploaded-" + timestamp() + ".bin";
    {
        std::ofstream out(copy, std::ios::binary);
        out.write(reinterpret_cast<const char*>(edited.data()), static_cast<std::streamsize>(edited.size()));
        if (!out) {
            setStatus("Not uploaded: the copy of the new layout could not be saved as " + copy, true);
            return;
        }
    }
    lastUpload_ = LastUpload{slot, base, backup};
    live_.requestPush(slot, base, edited);
    setStatus("Uploading to slot " + std::to_string(slot) + ". The previous layout is saved as " + backup + ".");
}

void Editor::drawUploadPanel(Node& module) {
    Node* typeEntry = kid(module, "String", "Type");
    if (!typeEntry || !typeEntry->attr("value")) return;
    int type = std::atoi(typeEntry->attr("value")->c_str());
    const joue::ModuleBindings* bindings = joue::moduleBindings(type);
    if (!bindings) return;
    std::string typeName = joue::moduleName(type);
    ImGui::SeparatorText(tr("Upload to Joué"));
    ImGui::TextDisabled(tr("Sends the settings of this preset to a %s."), typeName.c_str());
    std::vector<int> slots;
    std::string detected, reason;
    if (live_.open) {
        for (const LiveView::LiveModule& m : live_.modules()) {
            if (m.raw.empty()) continue;
            detected += std::string(detected.empty() ? "" : ", ") + tr("slot") + " " + std::to_string(m.slot) + " " + joue::moduleName(m.raw[0]);
            std::string why = joue::presetMismatch(module, m.raw);
            if (why.empty()) slots.push_back(m.slot);
            else if (m.raw[0] == type && reason.empty()) reason = why;  // the right type, but not the right version, revision or layout
        }
    }
    bool busy = live_.pushBusy();
    bool playBoard = live_.open && live_.playBoard();
    beginGrey(slots.empty() || busy || playBoard);
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (i > 0) ImGui::SameLine();
        char uploadLabel[128];
        std::snprintf(uploadLabel, sizeof uploadLabel, tr("Upload to Joué (slot %d)..."), slots[i]);
        if (ImGui::Button(uploadLabel)) {
            uploadSlot_ = slots[i];
            ImGui::OpenPopup(tr("Upload to the Joué##uploadconfirm"));
        }
    }
    if (slots.empty()) ImGui::Button(tr("Upload to Joué..."));
    endGrey();
    if (playBoard) ImGui::TextWrapped("%s", tr("This board is a Joué Play: its modules can be read but not changed. A Joué Pro is needed to change them."));
    if (!slots.empty()) {
        ImGui::SameLine();
        char compareLabel[128];
        std::snprintf(compareLabel, sizeof compareLabel, tr("Compare with slot %d..."), slots[0]);
        if (ImGui::Button(compareLabel)) {
            joue::Bytes inSlot;
            for (const LiveView::LiveModule& m : live_.modules()) {
                if (m.slot == slots[0]) inSlot = m.raw;
            }
            compareLines_.clear();
            if (!inSlot.empty()) compareLines_ = joue::describeChanges(*bindings, inSlot, joue::presetChanges(*bindings, inSlot, module));
            char title[160];
            std::snprintf(title, sizeof title, tr("Compare with the module in slot %d"), slots[0]);
            compareTitle_ = title;
            compareChoices_.clear();
            compareFirst_ = nullptr;
            compareChoice_ = -1;
            compareReady_ = true;
            comparePopup_ = true;
        }
    }
    if (slots.empty()) {
        ImGui::SameLine();
        if (!live_.open) ImGui::TextDisabled("%s", tr("Open the live instrument."));
        else if (!reason.empty()) ImGui::TextWrapped("%s", reason.c_str());
        else ImGui::TextDisabled(tr("No %s found%s%s."), typeName.c_str(), detected.empty() ? "" : tr(" - found: "), detected.c_str());
    }
    if (lastUpload_ && live_.open && live_.canPush(lastUpload_->slot)) {
        ImGui::TextDisabled(tr("Last upload: slot %d."), lastUpload_->slot);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(tr("The previous layout is saved as %s."), lastUpload_->backup.c_str());
        if (ImGui::Button(tr("Restore the previous layout..."))) ImGui::OpenPopup(tr("Restore the previous layout##restoreupload"));
    }
    std::string result = joue::i18n::message(live_.pushStatus());
    if (!result.empty()) ImGui::TextWrapped("%s", result.c_str());
    if (ImGui::BeginPopupModal(tr("Upload to the Joué##uploadconfirm"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        float scale = ImGui::GetFontSize() / 15.0f;
        joue::Bytes base;
        for (const LiveView::LiveModule& m : live_.modules()) {
            if (m.slot == uploadSlot_) base = m.raw;
        }
        std::string why = base.empty() ? "The module is not there any more. Nothing is written." : joue::presetMismatch(module, base);
        ImGui::Text(tr("Upload \"%s\" to slot %d?"), module.name().c_str(), uploadSlot_);
        ImGui::Spacing();
        if (why.empty()) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), "%s", tr("This preset fits the module."));
        else ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", joue::i18n::message(why).c_str());
        std::vector<std::string> lines;
        if (why.empty()) lines = joue::describeChanges(*bindings, base, joue::presetChanges(*bindings, base, module));
        if (why.empty()) {
            ImGui::Spacing();
            if (lines.empty()) {
                ImGui::TextUnformatted(tr("Nothing to change: the module has these settings."));
            } else {
                ImGui::Text(lines.size() == 1 ? tr("%zu setting will change:") : tr("%zu settings will change:"), lines.size());
                ImGui::BeginChild("uploadchanges", ImVec2(560.0f * scale, std::min<float>(lines.size(), 9.0f) * ImGui::GetTextLineHeightWithSpacing() + 8.0f * scale), ImGuiChildFlags_Borders);
                for (const std::string& line : lines) ImGui::TextUnformatted(line.c_str());
                ImGui::EndChild();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("%s", tr("The previous layout is saved first; Restore brings it back."));
        }
        ImGui::Spacing();
        beginGrey(!why.empty() || lines.empty());
        if (ImGui::Button(tr("Upload"))) {
            uploadPreset(module, uploadSlot_);
            ImGui::CloseCurrentPopup();
        }
        endGrey();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal(tr("Restore the previous layout##restoreupload"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("Write the previous layout back to slot %d?"), lastUpload_ ? lastUpload_->slot : 0);
        ImGui::Spacing();
        if (ImGui::Button(tr("Restore")) && lastUpload_) {
            live_.requestPush(lastUpload_->slot, lastUpload_->original, lastUpload_->original);
            setStatus("Restoring the previous layout of slot " + std::to_string(lastUpload_->slot) + ".");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void Editor::drawInstrumentPanel(Node& module, InstrumentLink& link) {
    ImGui::SeparatorText(tr("On the instrument"));
    ImGui::TextDisabled(tr("Read from slot %d; the original is saved."), link.slot);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(tr("Saved as %s."), link.backup.c_str());
    bool busy = live_.pushBusy();
    bool can = live_.open && live_.canPush(link.slot) && !busy;
    beginGrey(!can);
    if (ImGui::Button(tr("Upload to Joué..."))) ImGui::OpenPopup(tr("Upload the changes##pushconfirm"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Restore the original..."))) ImGui::OpenPopup(tr("Restore the original##restoreconfirm"));
    endGrey();
    ImGui::SameLine();
    if (ImGui::Button(tr("Revert my edits"))) {
        beginStructural();
        joue::applyValues(module, joue::decodeSettings(*link.bindings, link.current));
        endStructural();
        link.initial = joue::collectValues(module);
    }
    if (!can && !busy) ImGui::TextDisabled("%s", tr("Needs the live instrument open, with this module in it."));
    std::string result = joue::i18n::message(live_.pushStatus());
    if (!result.empty()) ImGui::TextWrapped("%s", result.c_str());
    if (ImGui::BeginPopupModal(tr("Upload the changes##pushconfirm"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("Upload the changes to the %s in slot %d?"), joue::moduleName(link.original.empty() ? 0 : link.original[0]).c_str(), link.slot);
        ImGui::Spacing();
        ImGui::TextDisabled("%s", tr("Only the settings you changed are written."));
        ImGui::TextDisabled("%s", tr("The original is saved; Restore the original brings it back."));
        ImGui::Spacing();
        if (ImGui::Button(tr("Upload"))) {
            pushLinked(module, link, false);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal(tr("Restore the original##restoreconfirm"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("Write the original layout back to slot %d?"), link.slot);
        ImGui::Spacing();
        ImGui::TextDisabled(tr("The layout as it was read (%zu bytes)."), link.original.size());
        ImGui::Spacing();
        if (ImGui::Button(tr("Restore"))) {
            pushLinked(module, link, true);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// The few choices that are kept from one start to the next, one per line in the data folder.
void Editor::loadUiSettings() {
    std::ifstream in(fs::path(options_.dataDir) / "ui.txt");
    std::string line;
    bool virtualSeen = false, virtualValue = true, legacyPorts = false;
    while (std::getline(in, line)) {
        if (line == "listenToPlay=0") live_.listenToPlay = false;
        if (line == "listenToPlay=1") live_.listenToPlay = true;
        if (line == "mixerAuto=0") mixerAuto_ = false;
        if (line == "mixerAuto=1") mixerAuto_ = true;
        if (line == "mixerAutoOpen=0") mixerAutoOpen_ = false;
        if (line == "mixerAutoOpen=1") mixerAutoOpen_ = true;
        if (line.rfind("mixerBank=", 0) == 0) mixerOptions_.bankStep = line.substr(10) == "1" ? joue::mixer::BankStep::Bank : joue::mixer::BankStep::Channel;
        if (line.rfind("mixerBubble=", 0) == 0) {
            int value = std::atoi(line.substr(12).c_str());
            if (value >= 0 && value <= 4) mixerOptions_.bubbleSideways = static_cast<joue::mixer::BubbleSideways>(value);
        }
        if (line.rfind("mixerVertical=", 0) == 0) {
            int value = std::atoi(line.substr(14).c_str());
            if (value >= 0 && value <= 3) mixerOptions_.bubbleVertical = static_cast<joue::mixer::BubbleVertical>(value);
        }
        if (line == "mixerLayout=1") mixerOptions_.keyLayout = joue::mixer::KeyLayout::Selects;
        if (line == "mixerLayout=0") mixerOptions_.keyLayout = joue::mixer::KeyLayout::Functions;
        if (line.rfind("mixerMode=", 0) == 0) mixerMode_ = std::max(0, std::min(2, std::atoi(line.substr(10).c_str())));
        if (line == "mixerVirtual=1" || line == "mixerVirtual=0") {
            virtualSeen = true;
            virtualValue = line == "mixerVirtual=1";
        }
        if (line.rfind("mixerKeys=", 0) == 0) mixerOptions_.rightKeys = line.substr(10) == "1" ? joue::mixer::RightKeys::Select : joue::mixer::RightKeys::Move;
        if (line.rfind("mixerDead=", 0) == 0) mixerOptions_.deadZone = std::max(8, std::min(50, std::atoi(line.substr(10).c_str())));
        if (line.rfind("mixerSpeed=", 0) == 0) mixerSpeed_ = std::max(0, std::min(2, std::atoi(line.substr(11).c_str())));
        if (line == "mixerPass=1") mixerOptions_.passThrough = true;
        if (line == "mixerSwap=1" || line == "mixerSwap=0") {
            mixerSwapManual_ = true;
            mixerSwapValue_ = line == "mixerSwap=1";
        }
        if (line == "mixerFaders=1") mixerOptions_.faders = joue::mixer::Faders::Sixteen;
        if (line == "mixerFaders=0") mixerOptions_.faders = joue::mixer::Faders::Eight;
        if (line == "mixerExtFirst=1") mixerOptions_.extenderFirst = true;
        if (line == "mixerExtFirst=0") mixerOptions_.extenderFirst = false;
        if (line.rfind("mixerOut2=", 0) == 0) mixerOut2Name_ = line.substr(10);
        if (line.rfind("mixerIn2=", 0) == 0) mixerIn2Name_ = line.substr(9);
        if (line.rfind("mixerOut=", 0) == 0) {
            mixerOutName_ = line.substr(9);
            legacyPorts = true;
        }
        if (line.rfind("mixerIn=", 0) == 0) mixerInName_ = line.substr(8);
        if (line == "touchSelect=0") touchSelect_ = false;
        if (line == "touchSelect=1") touchSelect_ = true;
        if (line == "welcome=1") welcomeSeen_ = true;
        if (line == "checkUpdates=0") checkUpdates_ = false;
        if (line.rfind("updateChecked=", 0) == 0) lastUpdateCheck_ = std::atoll(line.c_str() + 14);
        if (line.rfind("language=", 0) == 0) {
            joue::i18n::setLanguage(joue::i18n::languageFromCode(line.substr(9)));
            languageChosen_ = true;
        }
    }
    mixerVirtual_ = virtualSeen ? virtualValue : !legacyPorts;
    if (!options_.language.empty()) joue::i18n::setLanguage(joue::i18n::languageFromCode(options_.language));
    else if (!languageChosen_) joue::i18n::setLanguage(joue::i18n::detectSystemLanguage());
    if (!welcomeSeen_ && options_.library.empty() && options_.designer.empty() && !options_.about && !options_.noUpdateCheck) helpOpen_ = true;
}

void Editor::saveUiSettings() const {
    try {
        fs::create_directories(options_.dataDir);
        std::ofstream out(fs::path(options_.dataDir) / "ui.txt");
        out << "listenToPlay=" << (live_.listenToPlay ? 1 : 0) << "\n";
        out << "mixerAuto=" << (mixerAuto_ ? 1 : 0) << "\n";
        out << "mixerAutoOpen=" << (mixerAutoOpen_ ? 1 : 0) << "\n";
        out << "mixerBubble=" << static_cast<int>(mixerOptions_.bubbleSideways) << "\n";
        out << "mixerBank=" << static_cast<int>(mixerOptions_.bankStep) << "\n";
        out << "mixerVertical=" << static_cast<int>(mixerOptions_.bubbleVertical) << "\n";
        out << "mixerKeys=" << static_cast<int>(mixerOptions_.rightKeys) << "\n";
        out << "mixerDead=" << mixerOptions_.deadZone << "\n";
        out << "mixerSpeed=" << mixerSpeed_ << "\n";
        out << "mixerLayout=" << static_cast<int>(mixerOptions_.keyLayout) << "\n";
        out << "mixerMode=" << mixerMode_ << "\n";
        out << "mixerVirtual=" << (mixerVirtual_ ? 1 : 0) << "\n";
        out << "mixerFaders=" << static_cast<int>(mixerOptions_.faders) << "\n";
        out << "mixerPass=" << (mixerOptions_.passThrough ? 1 : 0) << "\n";
        if (mixerSwapManual_) out << "mixerSwap=" << (mixerSwapValue_ ? 1 : 0) << "\n";
        out << "mixerExtFirst=" << (mixerOptions_.extenderFirst ? 1 : 0) << "\n";
        if (!mixerOut2Name_.empty()) out << "mixerOut2=" << mixerOut2Name_ << "\n";
        if (!mixerIn2Name_.empty()) out << "mixerIn2=" << mixerIn2Name_ << "\n";
        if (!mixerOutName_.empty()) out << "mixerOut=" << mixerOutName_ << "\n";
        if (!mixerInName_.empty()) out << "mixerIn=" << mixerInName_ << "\n";
        out << "touchSelect=" << (touchSelect_ ? 1 : 0) << "\n";
        out << "welcome=" << (welcomeSeen_ ? 1 : 0) << "\n";
        out << "checkUpdates=" << (checkUpdates_ ? 1 : 0) << "\n";
        out << "updateChecked=" << lastUpdateCheck_ << "\n";
        if (languageChosen_) out << "language=" << joue::i18n::languageCode(joue::i18n::language()) << "\n";
    } catch (const std::exception&) {
    }
}

// A finger on the instrument selects the element in the editor, as a click on it would: in the module that is open when it is of the
// type of the module touched, and in the designer when the temporary layout is touched.
void Editor::applyTouchSelection() {
    auto touched = live_.takeTouched();
    if (!touched || !touchSelect_) return;
    if (touched->temporary) {
        if (designer_.open) designer_.touchSelect(static_cast<int>(touched->record));
        return;
    }
    if (!selected_ || selected_->tag != "Module") return;
    std::string name = joue::touchedElementName(*selected_, touched->type, touched->record);
    if (name.empty()) return;
    selectedShape_ = name;
    selectedElement_ = joue::elementForShape(*selected_, name);
}

void Editor::setGraphicsInfo(const std::string& info) {
    graphicsInfo_ = info;
    std::string lower = info;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    graphicsSoftware_ = false;
    for (const char* word : {"gdi generic", "llvmpipe", "softpipe", "software", "microsoft basic", "d3d12", "swiftshader", "vmware", "virtualbox", "svga3d", "virgl", "parallels"}) {
        if (lower.find(word) != std::string::npos) graphicsSoftware_ = true;
    }
    try {
        fs::create_directories(options_.dataDir);
        std::ofstream out(fs::path(options_.dataDir) / "graphics.log");
        out << about::AppName << " " << about::Version << (options_.safeGraphics ? " (safe graphics)" : "") << "\n" << info << "\n";
        if (graphicsSoftware_) out << "Software, translated or virtual OpenGL detected.\n";
    } catch (const std::exception&) {
    }
}

std::string findDocument(const std::string& name) {
    std::string base = executableDirectory();
    const char* relatives[] = {"", "/docs", "/..", "/../docs", "/../..", "/../../docs", "/../../.."};
    for (const char* relative : relatives) {
        fs::path candidate = fs::path(base + relative) / name;
        std::error_code ec;
        if (fs::exists(candidate, ec)) return fs::weakly_canonical(candidate, ec).string();
    }
    for (const char* directory : {".", "docs"}) {
        std::error_code ec;
        if (fs::exists(fs::path(directory) / name, ec)) return fs::absolute(fs::path(directory) / name, ec).string();
    }
    return {};
}

void Editor::openGuide(int which) {
    bool french = joue::i18n::language() == joue::i18n::Language::French;
    const char* base = which == 1 ? "module-designer" : (which == 2 ? "mixer-bridge" : "user-guide");
    std::string name = std::string(base) + (french ? ".fr.md" : ".md");
    std::string path = findDocument(name);
    openExternal(path.empty() ? std::string("https://github.com/") + about::Repository + "/blob/main/docs/" + name : path);
}

void Editor::pollUpdateCheck() {
    if (!updateStarted_) {
        updateStarted_ = true;
        long long now = static_cast<long long>(std::time(nullptr));
        if (checkUpdates_ && !options_.noUpdateCheck && now - lastUpdateCheck_ > 86400) {
            update_.start(about::Repository);
            lastUpdateCheck_ = now;
            saveUiSettings();
        }
    }
    bool ok = false;
    std::string tag, url;
    if (!update_.takeResult(ok, tag, url)) return;
    if (ok && joue::isNewerVersion(tag, about::Version)) {
        updateTag_ = tag;
        updateUrl_ = url;
    } else if (updateManual_) {
        setStatus(ok ? "You have the latest version." : "Could not check for updates.", !ok);
    }
    updateManual_ = false;
}

void Editor::applyMixerSpeed() {
    const double delays[3] = {900.0, 700.0, 500.0};
    const double repeats[3] = {700.0, 500.0, 300.0};
    mixerOptions_.repeatDelayMs = delays[mixerSpeed_];
    mixerOptions_.repeatMs = repeats[mixerSpeed_];
}

void Editor::refreshMixerPorts() {
    mixerPortsRead_ = true;
    try {
        mixerPorts_ = joue::listEndpoints();
        mixerPortsProblem_.clear();
    } catch (const std::exception& error) {
        mixerPorts_.clear();
        mixerPortsProblem_ = error.what();
    }
}

bool Editor::connectMixerPorts(std::string& problem) {
    if (mixerVirtual_) return mixer_.connectVirtual("Joue Mackie", mixerOptions_.faders == joue::mixer::Faders::Sixteen ? "Joue Mackie 2" : "", problem);

    if (!mixerPortsRead_) refreshMixerPorts();
    const joue::EndpointInfo* toDaw = nullptr;
    const joue::EndpointInfo* fromDaw = nullptr;
    for (const joue::EndpointInfo& port : mixerPorts_) {
        if (!port.isSource && port.displayName == mixerOutName_) toDaw = &port;
        if (port.isSource && port.displayName == mixerInName_) fromDaw = &port;
    }
    if (!toDaw || !fromDaw) {
        problem = "Choose the port to send to and the port to listen to.";
        return false;
    }
    const joue::EndpointInfo* toExtender = nullptr;
    const joue::EndpointInfo* fromExtender = nullptr;
    if (mixerOptions_.faders == joue::mixer::Faders::Sixteen) {
        for (const joue::EndpointInfo& port : mixerPorts_) {
            if (!port.isSource && port.displayName == mixerOut2Name_) toExtender = &port;
            if (port.isSource && port.displayName == mixerIn2Name_) fromExtender = &port;
        }
        if (!toExtender || !fromExtender) {
            problem = "Choose the two ports of the second unit as well.";
            return false;
        }
    }
    return mixer_.connect(*toDaw, *fromDaw, toExtender, fromExtender, problem);
}

namespace {

std::string surfaceLabel(int note) {
    std::string text = joue::mixer::noteName(note);
    if (text.empty()) return "#" + std::to_string(note);
    auto replace = [&](const std::string& from, const std::string& to) {
        std::size_t at = text.find(from);
        if (at != std::string::npos) text.replace(at, from.size(), to);
    };
    replace("record arm", "arm");
    replace("fast forward", "ff");
    replace("channel left", "ch <");
    replace("channel right", "ch >");
    replace("bank left", "bank <");
    replace("bank right", "bank >");
    replace("cursor ", "");
    for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

bool surfaceLamp(int note, const joue::mixer::SurfaceState& host) {
    if (note >= 0 && note < 8) return host.record[static_cast<std::size_t>(note)];
    if (note >= 8 && note < 16) return host.solo[static_cast<std::size_t>(note - 8)];
    if (note >= 16 && note < 24) return host.mute[static_cast<std::size_t>(note - 16)];
    if (note >= 24 && note < 32) return host.select[static_cast<std::size_t>(note - 24)];
    if (note == 94) return host.play;
    if (note == 93) return host.stop;
    if (note == 95) return host.recording;
    return false;
}

}  // namespace

// The Mackie Control window for modules that already send Mackie Control messages: the module itself, each control with what it does, lit when
// it is pressed and with the lamps and the faders of the DAW.
void Editor::drawMackieSurfaces(const MixerBridge::View& view, const std::vector<LiveView::MackieSurface>& surfaces, float scale) {
    static const std::set<std::string> tried = {"Mackie Control: Matrix", "Mackie Control: Grand Clavier", "Mackie Control: Scaler"};
    const ImVec4 amber(1.0f, 0.72f, 0.3f, 1.0f);
    for (const LiveView::MackieSurface& surface : surfaces) {
        ImGui::TextUnformatted(surface.preset.c_str());
        if (!surface.original.empty() && !tried.count(surface.preset)) {
            ImGui::SameLine();
            ImGui::TextColored(amber, "%s", tr("not tried yet on a real module"));
        }
    }
    ImGui::TextDisabled("%s", tr("The Mackie Control messages that the module sends are passed on to the DAW unchanged; the lamps are the DAW's."));
    ImDrawList* list = ImGui::GetWindowDrawList();
    float room = ImGui::GetContentRegionAvail().x - 8.0f * scale;
    float ppm = std::min(room / (3.0f * joue::SlotWidthMm), 3.4f * scale);
    ImVec2 origin = ImGui::GetCursorScreenPos() + ImVec2(0.0f, 4.0f * scale);
    for (const LiveView::MackieSurface& surface : surfaces) {
        const joue::PlacedModule& placed = surface.placed;
        auto setting = [&](const std::string& scope, const std::string& key) -> const std::string* {
            auto it = surface.settings.find({scope, key});
            return it == surface.settings.end() ? nullptr : &it->second;
        };
        ImVec2 corner = origin + ImVec2(static_cast<float>(placed.firstSlot - 1) * joue::SlotWidthMm * ppm, 0.0f);
        ImVec2 end = corner + ImVec2(static_cast<float>(placed.slots) * joue::SlotWidthMm * ppm, joue::SurfaceHeightMm * ppm);
        list->AddRectFilled(corner, end, IM_COL32(20, 20, 24, 255), 4.0f);
        list->AddRect(corner, end, IM_COL32(120, 120, 126, 255), 4.0f);
        std::vector<std::size_t> order(surface.design.count());
        for (std::size_t k = 0; k < order.size(); ++k) order[k] = k;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) { return surface.design.header(x).layer < surface.design.header(y).layer; });
        for (std::size_t k : order) {
            if (!surface.design.hasBox(k)) continue;
            joue::ElementHeader h = surface.design.header(k);
            if (h.type == joue::element::Glide) continue;
            // the pictures are drawn flipped top to bottom, as everywhere in the program: the keys are nearest to the player
            float top = joue::MirrorPictures ? joue::SurfaceHeightMm - static_cast<float>(h.y + h.height) : static_cast<float>(h.y);
            ImVec2 a = corner + ImVec2(static_cast<float>(h.x) * ppm, top * ppm);
            ImVec2 b = a + ImVec2(static_cast<float>(h.width) * ppm, static_cast<float>(h.height) * ppm);
            std::string name = k < surface.names.size() ? surface.names[k] : std::string();
            int note = -1, fader = -1;
            if (!name.empty()) {
                const std::string* function = setting(name, "Function");
                if (function && *function == "Note") {
                    if (const std::string* value = setting(name, "Note")) note = std::atoi(value->c_str());
                } else if (function && *function == "Pitchbend") {
                    if (const std::string* value = setting(name, "PitchbendChannel")) fader = std::atoi(value->c_str()) - 1;
                }
            }
            bool isKey = surface.keys > 0 && h.id >= 1 && h.id <= surface.keys && (h.type == joue::element::Pad || h.type == joue::element::Key);
            if (note < 0 && fader < 0 && isKey) {
                if (const std::string* base = setting("ALL_KEYS", "Note")) note = std::atoi(base->c_str()) + h.id - 1;
            }
            // a module the program has no description of (one made in the designer) is read from its own pads
            if (note < 0 && fader < 0 && surface.settings.empty() && k < surface.notes.size() && surface.notes[k] >= 0) note = surface.notes[k];
            bool jog = false;
            if (h.type == joue::element::Strip && !name.empty()) {
                const std::string* cc = setting(name, "CC");
                jog = cc && std::atoi(cc->c_str()) == joue::mixer::Layout().stripCc;
            }
            bool off = note >= 0 && note < 128 && view.options.blockedNotes[static_cast<std::size_t>(note)];
            if (off) note = -1;
            bool known = note >= 0 || jog || (fader >= 0 && fader <= joue::mixer::StripCount);
            bool down = (note >= 0 && note < 128 && view.snapshot.notesDown[static_cast<std::size_t>(note)]) || (jog && view.snapshot.stripActive);
            bool lamp = note >= 0 && surfaceLamp(note, view.host);
            ImU32 fill = down ? IM_COL32(110, 170, 235, 255) : (lamp ? IM_COL32(205, 170, 50, 255) : (known ? IM_COL32(46, 52, 68, 255) : IM_COL32(30, 30, 34, 255)));
            if (h.type == joue::element::Area || h.type == joue::element::Round) {
                ImVec2 centre((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
                float radius = std::min(b.x - a.x, b.y - a.y) * 0.5f;
                list->AddCircleFilled(centre, radius, fill, 32);
                list->AddCircle(centre, radius, IM_COL32(120, 120, 126, 255), 32);
            } else {
                list->AddRectFilled(a, b, fill, 3.0f);
                list->AddRect(a, b, IM_COL32(120, 120, 126, 255), 3.0f);
            }
            if (fader >= 0 && fader <= joue::mixer::StripCount) {
                float level = static_cast<float>(view.snapshot.fader[static_cast<std::size_t>(fader)]) / 16383.0f;
                float top = b.y - 2.0f - level * (b.y - a.y - 4.0f);
                if (h.type == joue::element::Area || h.type == joue::element::Round) {
                    // a round control fills like a glass: the level is the part of the circle below it
                    list->PushClipRect(ImVec2(a.x, top), ImVec2(b.x, b.y), true);
                    list->AddCircleFilled(ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), std::min(b.x - a.x, b.y - a.y) * 0.5f - 2.0f, IM_COL32(80, 130, 180, 255), 32);
                    list->PopClipRect();
                } else {
                    list->AddRectFilled(ImVec2(a.x + 2.0f, top), ImVec2(b.x - 2.0f, b.y - 2.0f), IM_COL32(80, 130, 180, 255), 2.0f);
                }
                int reported = view.host.fader[static_cast<std::size_t>(fader)];
                if (view.host.faderKnown[static_cast<std::size_t>(fader)]) {
                    float y = b.y - 2.0f - static_cast<float>(reported) / 16383.0f * (b.y - a.y - 4.0f);
                    list->AddLine(ImVec2(a.x - 2.0f, y), ImVec2(b.x + 2.0f, y), IM_COL32(255, 190, 70, 255), 2.0f);
                }
            }
            std::string label = jog ? std::string("JOG") : (note >= 0 ? surfaceLabel(note) : (fader >= 0 ? "FADER " + std::to_string(fader + 1) : std::string()));
            if (label.empty()) continue;
            ImVec2 size = ImGui::CalcTextSize(label.c_str());
            float width = b.x - a.x;
            ImU32 colour = down ? IM_COL32(0, 0, 0, 255) : IM_COL32(225, 225, 230, 255);
            // a white key of a keyboard is labelled at its front end, where no black key covers it; a label wider than its control is made smaller
            bool front = isKey && h.layer <= 2;
            std::size_t space = label.find(' ');
            bool split = size.x > width - 2.0f && space != std::string::npos;
            std::string first = split ? label.substr(0, space) : label, second = split ? label.substr(space + 1) : std::string();
            float widest = std::max(ImGui::CalcTextSize(first.c_str()).x, second.empty() ? 0.0f : ImGui::CalcTextSize(second.c_str()).x);
            float factor = widest > width - 2.0f ? std::max(0.6f, (width - 2.0f) / widest) : 1.0f;
            float fontSize = ImGui::GetFontSize() * factor;
            float lineHeight = ImGui::GetTextLineHeight() * factor;
            float lines = split ? 2.0f : 1.0f;
            float middle = front ? b.y - 5.0f * scale - lines * lineHeight * 0.5f : (a.y + b.y) * 0.5f;
            if (fader >= 0) middle = a.y + 3.0f * scale + lineHeight * 0.5f;
            auto put = [&](const std::string& text, float centreY) {
                ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
                list->AddText(ImGui::GetFont(), fontSize, ImVec2((a.x + b.x) * 0.5f - extent.x * 0.5f, centreY - extent.y * 0.5f), colour, text.c_str());
            };
            if (split) {
                put(first, middle - lineHeight * 0.5f);
                put(second, middle + lineHeight * 0.5f);
            } else {
                put(first, middle);
            }
        }
    }
    ImGui::Dummy(ImVec2(3.0f * joue::SlotWidthMm * ppm, joue::SurfaceHeightMm * ppm + 10.0f * scale));
    ImGui::Text(tr("Received %llu, sent %llu."), view.received, view.sent);
}

void Editor::drawMixerScaler(const MixerBridge::View& view, float scale) {
    const bool mixerModule = live_.mixerModulePresent();
    (void)mixerModule;
    ImDrawList* list = ImGui::GetWindowDrawList();
    int shownStrips = std::min(joue::mixer::MaxStrips, view.shownStrips);
    const bool narrow = shownStrips > 9;
    const float width = (narrow ? 24.0f : 34.0f) * scale, height = 130.0f * scale, gap = (narrow ? 9.0f : 16.0f) * scale;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    for (int column = 0; column <= shownStrips; ++column) {
        bool master = column == 0;
        int i = master ? joue::mixer::MasterSlot : column - 1;
        int key = master ? joue::mixer::MasterKey : joue::mixer::FirstFaderKey + i;
        int unit = master ? 0 : ((i / joue::mixer::StripCount) ^ ((view.options.faders == joue::mixer::Faders::Sixteen && view.options.extenderFirst) ? 1 : 0));
        std::size_t strip = static_cast<std::size_t>(master ? joue::mixer::MasterFader : i % joue::mixer::StripCount);
        const joue::mixer::SurfaceState& hostState = unit == 0 ? view.host : view.extender;
        ImVec2 a = origin + ImVec2(static_cast<float>(column) * (width + gap) + (master ? 0.0f : gap), 22.0f * scale);
        ImVec2 b = a + ImVec2(width, height);
        bool touched = view.snapshot.touched[static_cast<std::size_t>(key)];
        list->AddRectFilled(a, b, IM_COL32(28, 28, 32, 255), 3.0f);
        float level = static_cast<float>(view.snapshot.fader[static_cast<std::size_t>(i)]) / 16383.0f;
        list->AddRectFilled(ImVec2(a.x + 2.0f, b.y - 2.0f - level * (height - 4.0f)), ImVec2(b.x - 2.0f, b.y - 2.0f), touched ? IM_COL32(120, 200, 255, 255) : IM_COL32(80, 130, 180, 255), 2.0f);
        list->AddRect(a, b, touched ? IM_COL32(255, 255, 255, 255) : IM_COL32(120, 120, 126, 255), 3.0f, 0, touched ? 2.0f : 1.0f);
        int hostFader = hostState.fader[strip];
        if (hostFader > 0) {
            float y = b.y - 2.0f - (static_cast<float>(hostFader) / 16383.0f) * (height - 4.0f);
            list->AddLine(ImVec2(a.x - 3.0f, y), ImVec2(b.x + 3.0f, y), IM_COL32(255, 190, 70, 255), 2.0f);
        }
        std::string name = master ? std::string(tr("Master")) : hostState.names[strip];
        if (name.empty()) name = std::to_string(i + 1);
        if (narrow && name.size() > 4) name.resize(4);
        list->AddText(ImVec2(a.x, a.y - 18.0f * scale), IM_COL32(200, 200, 205, 255), name.c_str());
        if (!master) {
            bool eight = view.options.faders == joue::mixer::Faders::Eight;
            bool selectKey = eight && i < (view.options.rightKeys == joue::mixer::RightKeys::Move ? 6 : 8) && view.snapshot.touched[static_cast<std::size_t>(joue::mixer::FirstSelectKey + i)];
            bool selected = selectKey || hostState.select[strip];
            ImVec2 centre(a.x + width * 0.5f, b.y + 14.0f * scale);
            list->AddCircleFilled(centre, 6.0f * scale, selected ? IM_COL32(255, 220, 90, 255) : IM_COL32(50, 50, 56, 255));
            list->AddCircle(centre, 6.0f * scale, IM_COL32(120, 120, 126, 255));
            int meter = hostState.meter[strip];
            if (meter > 0) list->AddRectFilled(ImVec2(b.x + 2.0f, b.y - static_cast<float>(meter) / 14.0f * height), ImVec2(b.x + 5.0f * scale, b.y), IM_COL32(110, 220, 110, 255));
            struct Lamp {
                const char* letter;
                bool on;
                ImU32 colour;
            };
            std::array<Lamp, 3> lamps{{{"R", hostState.record[strip], IM_COL32(235, 70, 60, 255)}, {"S", hostState.solo[strip], IM_COL32(240, 200, 60, 255)}, {"M", hostState.mute[strip], IM_COL32(70, 140, 235, 255)}}};
            const float lampSize = narrow ? 8.0f * scale : 11.0f * scale;
            for (std::size_t k = 0; k < lamps.size(); ++k) {
                ImVec2 la(a.x + 0.5f * scale + static_cast<float>(k) * (lampSize + 1.0f * scale), b.y + 28.0f * scale);
                ImVec2 lb = la + ImVec2(lampSize, lampSize);
                list->AddRectFilled(la, lb, lamps[k].on ? lamps[k].colour : IM_COL32(40, 40, 46, 255), 2.0f);
                list->AddRect(la, lb, IM_COL32(100, 100, 106, 255), 2.0f);
                if (!narrow) list->AddText(la + ImVec2(2.5f * scale, -1.5f * scale), lamps[k].on ? IM_COL32(0, 0, 0, 255) : IM_COL32(130, 130, 136, 255), lamps[k].letter);
            }
            if (!narrow) {
                std::string value = hostState.bottomLine.substr(strip * 7, 7);
                list->AddText(ImVec2(a.x - 3.0f * scale, b.y + 44.0f * scale), IM_COL32(190, 190, 120, 255), value.c_str());
            }
        }
    }
    float rowEnd = height + 70.0f * scale;
    ImGui::Dummy(ImVec2(static_cast<float>(shownStrips + 1) * (width + gap) + gap, rowEnd));
    {
        ImDrawList* keyList = ImGui::GetWindowDrawList();
        ImVec2 start = ImGui::GetCursorScreenPos();
        const float keyWidth = 40.0f * scale, keyHeight = 38.0f * scale, keyGap = 4.0f * scale;
        const bool functions = view.options.faders == joue::mixer::Faders::Eight && view.options.keyLayout == joue::mixer::KeyLayout::Functions;
        const bool sixteen = view.options.faders == joue::mixer::Faders::Sixteen;
        static const char* faderLabels[8] = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8"};
        static const char* selectLabels[8] = {"SEL1", "SEL2", "SEL3", "SEL4", "SEL5", "SEL6", "SEL7", "SEL8"};
        static const char* topFunctions[8] = {"FINE", "SHIFT", "STOP", "REW", "FF", "SOLO", "MUTE", "ARM"};
        static const char* bottomFunctions[8] = {"", "", "LOOP", "PNCH", "UNDO", "REDO", "MODE", "CLIK"};
        for (int k = 0; k < joue::mixer::KeyCount; ++k) {
            std::string top, bottom;
            if (k == 0) top = "MSTR";
            else if (sixteen || k < joue::mixer::FirstSelectKey) top = sixteen ? std::to_string(k) : faderLabels[k - 1];
            else if (functions) {
                top = topFunctions[k - joue::mixer::FirstSelectKey];
                bottom = bottomFunctions[k - joue::mixer::FirstSelectKey];
            } else if (k < joue::mixer::MoveLeftKey || view.options.rightKeys == joue::mixer::RightKeys::Select) top = selectLabels[k - joue::mixer::FirstSelectKey];
            else top = k == joue::mixer::MoveLeftKey ? "<" : ">";
            ImVec2 a(start.x + static_cast<float>(k) * (keyWidth + keyGap), start.y);
            ImVec2 b = a + ImVec2(keyWidth, keyHeight);
            bool down = view.snapshot.touched[static_cast<std::size_t>(k)];
            bool latched = (functions && ((k == joue::mixer::FineKey && view.snapshot.fine) || (k == joue::mixer::ShiftKey && view.snapshot.shift)));
            keyList->AddRectFilled(a, b, down || latched ? IM_COL32(70, 120, 180, 255) : IM_COL32(32, 32, 38, 255), 3.0f);
            keyList->AddRect(a, b, IM_COL32(120, 120, 126, 255), 3.0f);
            bool shifted = functions && view.snapshot.shift && k >= joue::mixer::FirstFunctionKey;
            keyList->AddText(ImVec2(a.x + 3.0f * scale, a.y + 3.0f * scale), shifted ? IM_COL32(110, 110, 116, 255) : IM_COL32(225, 225, 230, 255), top.c_str());
            if (!bottom.empty()) keyList->AddText(ImVec2(a.x + 3.0f * scale, a.y + keyHeight * 0.5f), shifted ? IM_COL32(255, 220, 120, 255) : IM_COL32(150, 150, 120, 255), bottom.c_str());
        }
        ImGui::Dummy(ImVec2(static_cast<float>(joue::mixer::KeyCount) * (keyWidth + keyGap), keyHeight + 6.0f * scale));
    }

    ImVec2 pad = ImGui::GetCursorScreenPos();
    float side = 90.0f * scale;
    ImVec2 box0 = pad, box1 = pad + ImVec2(side, side);
    list->AddRectFilled(box0, box1, IM_COL32(28, 28, 32, 255), 3.0f);
    float zone = static_cast<float>(view.options.deadZone) / 127.0f * side;
    ImVec2 centre = box0 + ImVec2(side * 0.5f, side * 0.5f);
    list->AddRect(centre - ImVec2(zone, zone), centre + ImVec2(zone, zone), IM_COL32(90, 90, 96, 255));
    list->AddRect(box0, box1, IM_COL32(120, 120, 126, 255), 3.0f);
    ImVec2 dot = box0 + ImVec2(static_cast<float>(view.snapshot.bubbleX) / 127.0f * side, (1.0f - static_cast<float>(view.snapshot.bubbleY) / 127.0f) * side);
    list->AddCircleFilled(dot, 5.0f * scale, view.snapshot.bubbleActive ? IM_COL32(255, 220, 90, 255) : IM_COL32(110, 110, 116, 255));
    ImGui::Dummy(ImVec2(side, side));
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", tr("The two buttons on the right of the Scaler: play and record. Its - and + buttons change the octave: do not press them."));
    ImGui::PopStyleColor();
    ImGui::TextColored(view.snapshot.playHeld || view.host.play ? ImVec4(0.5f, 1.0f, 0.5f, 1.0f) : ImVec4(0.6f, 0.6f, 0.62f, 1.0f), "%s", tr("Play"));
    ImGui::SameLine();
    ImGui::TextColored(view.snapshot.recordHeld || view.host.recording ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.6f, 0.62f, 1.0f), "%s", tr("Record"));
    ImGui::Text(tr("Received %llu, sent %llu."), view.received, view.sent);
    ImGui::Text(tr("From the DAW: %llu messages."), view.fromDaw);
    if (mixerOptions_.faders == joue::mixer::Faders::Sixteen) {
        ImGui::Text(tr("Second unit: %llu sent, %llu received."), view.sentExtender, view.fromExtender);
        const ImVec4 amber(1.0f, 0.72f, 0.3f, 1.0f);
        if (!view.connected && (mixerOut2Name_.empty() || mixerIn2Name_.empty())) {
            ImGui::TextColored(amber, "%s", tr("Choose the two ports of the second unit as well, then Connect."));
        } else if (view.connected && view.connectedForMs > 4000.0) {
            if (view.fromDaw == 0) ImGui::TextColored(amber, "%s", tr("Nothing has come from the first unit since the connection: in the DAW, check that it uses the first pair of ports."));
            if (view.fromExtender == 0) ImGui::TextColored(amber, "%s", tr("Nothing has come from the second unit since the connection: in the DAW, check that the extender uses the second pair of ports."));
        }
        if (!view.host.names[0].empty() && view.host.names[0] == view.extender.names[0] && view.host.names[1] == view.extender.names[1]) ImGui::TextColored(amber, "%s", tr("Both units show the same tracks: in the DAW the second unit must follow the first, not mirror it."));
    }
    ImGui::EndGroup();
    bool changed = false;
    if (ImGui::CollapsingHeader(tr("Settings"))) {
        {
            int sideways = static_cast<int>(mixerOptions_.bubbleSideways);
            const char* modes[5] = {tr("select the previous or next track"), tr("move one channel"), tr("move one bank"), tr("nothing"), tr("the pan of the selected track")};
            ImGui::TextUnformatted(tr("Bubble, left and right:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(260.0f * scale);
            if (ImGui::BeginCombo("##bubblesideways", modes[sideways])) {
                for (int m = 0; m < 5; ++m) {
                    if (ImGui::Selectable(modes[m], m == sideways)) {
                        mixerOptions_.bubbleSideways = static_cast<joue::mixer::BubbleSideways>(m);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            int vertical = static_cast<int>(mixerOptions_.bubbleVertical);
            const char* verticals[4] = {tr("the cursor up and down"), tr("nothing"), tr("one bank (up: the previous)"), tr("one track (up: the previous)")};
            ImGui::TextUnformatted(tr("Bubble, up and down:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(260.0f * scale);
            if (ImGui::BeginCombo("##bubblevertical", verticals[vertical])) {
                for (int m = 0; m < 4; ++m) {
                    if (ImGui::Selectable(verticals[m], m == vertical)) {
                        mixerOptions_.bubbleVertical = static_cast<joue::mixer::BubbleVertical>(m);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(180.0f * scale);
            if (ImGui::SliderInt(tr("how far to push the bubble"), &mixerOptions_.deadZone, 10, 50)) changed = true;
            const char* speeds[3] = {tr("slow"), tr("normal"), tr("fast")};
            ImGui::TextUnformatted(tr("Bubble, repeat:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f * scale);
            if (ImGui::BeginCombo("##bubblespeed", speeds[mixerSpeed_])) {
                for (int m = 0; m < 3; ++m) {
                    if (ImGui::Selectable(speeds[m], m == mixerSpeed_)) {
                        mixerSpeed_ = m;
                        applyMixerSpeed();
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
        }
        ImGui::Text("%s: %s", tr("Strip"), view.snapshot.stripActive ? tr("moving the jog") : tr("idle"));
        {
            int faders = static_cast<int>(mixerOptions_.faders);
            const char* counts[2] = {tr("8 faders (one Mackie unit)"), tr("16 faders (two Mackie units)")};
            ImGui::TextUnformatted(tr("Faders:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(260.0f * scale);
            if (ImGui::BeginCombo("##faders", counts[faders])) {
                for (int m = 0; m < 2; ++m) {
                    if (ImGui::Selectable(counts[m], m == faders)) {
                        mixerOptions_.faders = static_cast<joue::mixer::Faders>(m);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (mixerOptions_.faders == joue::mixer::Faders::Sixteen && ImGui::Checkbox(tr("The second unit holds the first eight tracks"), &mixerOptions_.extenderFirst)) changed = true;
            if (mixerOptions_.faders == joue::mixer::Faders::Sixteen) {
                bool swapped = view.pairsSwapped;
                if (ImGui::Checkbox(tr("The DAW's main unit is on the second pair of ports"), &swapped)) {
                    mixer_.setPairsSwapped(swapped);
                    mixerSwapManual_ = true;
                    mixerSwapValue_ = swapped;
                    saveUiSettings();
                }
                auto who = [&](int id) {
                    if (id == 0) return std::string(tr("nothing yet"));
                    if (id == 0x14) return std::string(tr("the main unit"));
                    if (id == 0x15) return std::string(tr("the extender"));
                    char hex[16];
                    std::snprintf(hex, sizeof hex, "0x%02X", id);
                    return std::string(hex);
                };
                if (view.connected) ImGui::TextDisabled("%s: %s. %s: %s.", tr("First pair of ports, the DAW says"), who(view.deviceOnFirstPair).c_str(), tr("second pair"), who(view.deviceOnSecondPair).c_str());
            }
            if (ImGui::Checkbox(tr("Pass the module's messages through unchanged (for the Mackie presets of the other modules)"), &mixerOptions_.passThrough)) changed = true;
        }
        if (mixerOptions_.faders == joue::mixer::Faders::Eight) {
            int layout = static_cast<int>(mixerOptions_.keyLayout);
            const char* layouts[2] = {tr("functions (fine, shift, stop, rewind, solo, mute, arm...)"), tr("track selects and moving keys")};
            ImGui::TextUnformatted(tr("The eight keys on the right:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(380.0f * scale);
            if (ImGui::BeginCombo("##keylayout", layouts[layout])) {
                for (int m = 0; m < 2; ++m) {
                    if (ImGui::Selectable(layouts[m], m == layout)) {
                        mixerOptions_.keyLayout = static_cast<joue::mixer::KeyLayout>(m);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            int faderMode = static_cast<int>(view.snapshot.faderMode);
            const char* modeNames[3] = {tr("absolute"), tr("relative"), tr("hybrid")};
            ImGui::TextUnformatted(tr("Fader mode:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(130.0f * scale);
            if (ImGui::BeginCombo("##fadermode", modeNames[faderMode])) {
                for (int m = 0; m < 3; ++m) {
                    if (ImGui::Selectable(modeNames[m], m == faderMode)) {
                        mixer_.setFaderMode(static_cast<joue::mixer::FaderMode>(m));
                        mixerMode_ = m;
                        saveUiSettings();
                    }
                }
                ImGui::EndCombo();
            }
            if (faderMode != mixerMode_) {
                mixerMode_ = faderMode;
                saveUiSettings();
            }
            ImGui::TextDisabled("%s", tr("Absolute: the fader goes where the finger is. Relative: it starts from the DAW's value and follows the movement. Hybrid: it waits until the finger reaches the DAW's value."));
            int finePercent = static_cast<int>(mixerOptions_.fineGain * 100.0 + 0.5);
            ImGui::SetNextItemWidth(180.0f * scale);
            if (ImGui::SliderInt(tr("how much a fader moves while fine is held (%)"), &finePercent, 5, 100)) {
                mixerOptions_.fineGain = static_cast<double>(finePercent) / 100.0;
                changed = true;
            }
            if (mixerOptions_.keyLayout == joue::mixer::KeyLayout::Selects) {
                int keys = static_cast<int>(mixerOptions_.rightKeys);
                const char* choices[2] = {tr("move the faders (- and +)"), tr("select tracks 7 and 8")};
                ImGui::TextUnformatted(tr("The two keys on the right:"));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(230.0f * scale);
                if (ImGui::BeginCombo("##rightkeys", choices[keys])) {
                    for (int m = 0; m < 2; ++m) {
                        if (ImGui::Selectable(choices[m], m == keys)) {
                            mixerOptions_.rightKeys = static_cast<joue::mixer::RightKeys>(m);
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            int step = static_cast<int>(mixerOptions_.bankStep);
            const char* steps[2] = {tr("move one track"), tr("move one bank")};
            ImGui::TextUnformatted(tr("Moving the faders:"));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(160.0f * scale);
            if (ImGui::BeginCombo("##bankstep", steps[step])) {
                for (int m = 0; m < 2; ++m) {
                    if (ImGui::Selectable(steps[m], m == step)) {
                        mixerOptions_.bankStep = static_cast<joue::mixer::BankStep>(m);
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
        }
    }
    if (changed) {
        mixer_.setOptions(mixerOptions_);
        saveUiSettings();
    }

}

void Editor::drawMixerWindow() {
    bool mixerModule = live_.mixerModulePresent();
    bool mackieModule = live_.mackieModulePresent();
    {
        // the keys of the keyboards that Mackie Control switches off: arm 1 and arm 5, which do not suit every track, and select 1
        std::bitset<128> wanted;
        for (const std::string& name : live_.mackiePresetNames()) {
            if (name == "Mackie Control: Grand Clavier" || name == "Mackie Control: Play Piano") {
                wanted.set(0);
                wanted.set(4);
                wanted.set(24);
            }
        }
        if (wanted != mixerOptions_.blockedNotes) {
            mixerOptions_.blockedNotes = wanted;
            mixer_.setOptions(mixerOptions_);
        }
    }
    if (mackieModule != mixerPresentSeen_) {
        mixerPresentSeen_ = mackieModule;
        if (mixerAuto_) {
            if (mackieModule) {
                mixerOptions_.passThrough = !mixerModule;
                mixer_.setOptions(mixerOptions_);
                mixer_.enabled = true;
                mixerSwitchedOn_ = true;
                if (mixerAutoOpen_) mixerOpen_ = true;
                if (!mixer_.connected() && (mixerVirtual_ || (!mixerOutName_.empty() && !mixerInName_.empty()))) {
                    mixerConnectProblem_.clear();
                    connectMixerPorts(mixerConnectProblem_);
                }
            } else if (mixerSwitchedOn_) {
                mixer_.enabled = false;
                mixerSwitchedOn_ = false;
            }
        }
    }
    if (!mixerOpen_) return;
    const float scale = ImGui::GetFontSize() / 15.0f;
    ImGui::SetNextWindowSize(ImVec2(780.0f * scale, 640.0f * scale), ImGuiCond_FirstUseEver);
    std::string title = std::string(tr("Mackie Control")) + "###mixer";
    if (!ImGui::Begin(title.c_str(), &mixerOpen_)) {
        ImGui::End();
        return;
    }
    bool enabled = mixer_.enabled;
    MixerBridge::View view = mixer_.view();
    if (ImGui::Checkbox(tr("Translate"), &enabled)) mixer_.enabled = enabled;
    ImGui::SameLine();
    ImGui::TextDisabled("%s", "|");
    ImGui::SameLine();
    if (view.connected) ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "%s: %s", tr("Connected"), view.connection.c_str());
    else ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.62f, 1.0f), "%s", tr("Not connected to the DAW"));
    ImGui::SameLine();
    if (view.connected) {
        if (ImGui::SmallButton(tr("Disconnect"))) mixer_.disconnect();
    } else {
        if (ImGui::SmallButton(tr("Connect"))) {
            mixerConnectProblem_.clear();
            connectMixerPorts(mixerConnectProblem_);
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", "|");
    ImGui::SameLine();
    ImGui::TextColored(mackieModule ? ImVec4(0.5f, 1.0f, 0.5f, 1.0f) : ImVec4(0.6f, 0.6f, 0.62f, 1.0f), "%s", mackieModule ? tr("Mackie module on the instrument") : tr("No Mackie module on the instrument"));
    if (!live_.listenToPlay) ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.3f, 1.0f), "%s", tr("Needs View > Listen to the Play port (touches) switched on."));
    if (!mixerConnectProblem_.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", joue::i18n::message(mixerConnectProblem_).c_str());
    if (!view.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", view.problem.c_str());
    if (!mixerPortsProblem_.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", mixerPortsProblem_.c_str());
    ImGui::Separator();

    std::vector<LiveView::MackieSurface> surfaces = live_.mackieSurfaces();
    if (!mixerModule && !surfaces.empty()) drawMackieSurfaces(view, surfaces, scale);
    else drawMixerScaler(view, scale);
    ImGui::Spacing();

    static bool wasConnected = true;
    if (wasConnected != view.connected) ImGui::SetNextItemOpen(!view.connected, ImGuiCond_Always);
    wasConnected = view.connected;
    if (ImGui::CollapsingHeader(tr("Connection to the DAW"))) {
        if (!mixerPortsRead_) refreshMixerPorts();
        auto portCombo = [&](const char* label, bool sources, std::string& chosen) {
            ImGui::SetNextItemWidth(380.0f * scale);
            if (ImGui::BeginCombo(label, chosen.empty() ? tr("(none)") : chosen.c_str())) {
                for (const joue::EndpointInfo& port : mixerPorts_) {
                    if (port.isSource != sources) continue;
                    if (ImGui::Selectable(port.displayName.c_str(), port.displayName == chosen)) {
                        chosen = port.displayName;
                        saveUiSettings();
                    }
                }
                ImGui::EndCombo();
            }
        };
        ImGui::BeginDisabled(view.connected);
        if (ImGui::RadioButton(tr("The program creates its own port"), mixerVirtual_)) {
            mixerVirtual_ = true;
            saveUiSettings();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton(tr("Use ports that already exist (loopMIDI, IAC...)"), !mixerVirtual_)) {
            mixerVirtual_ = false;
            saveUiSettings();
        }
        if (!mixerVirtual_) {
            portCombo(tr("Send to"), false, mixerOutName_);
            portCombo(tr("Listen to"), true, mixerInName_);
            if (mixerOptions_.faders == joue::mixer::Faders::Sixteen) {
                portCombo(tr("Send to (second unit)"), false, mixerOut2Name_);
                portCombo(tr("Listen to (second unit)"), true, mixerIn2Name_);
            }
        }
        ImGui::EndDisabled();
        if (mixerVirtual_) {
            std::string why;
            if (joue::virtualPortsAvailable(why)) {
                ImGui::TextWrapped("%s", tr("In the DAW choose the MIDI port \"Joue Mackie\" (and \"Joue Mackie 2\" for a second unit) as both the input and the output of the Mackie Control."));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.3f, 1.0f));
                ImGui::TextWrapped("%s", tr(why.c_str()));
                ImGui::PopStyleColor();
                if (ImGui::SmallButton(tr("Get loopMIDI"))) openWithSystem("https://www.tobias-erichsen.de/software/loopmidi.html");
            }
        }
        if (ImGui::Button(tr("Refresh the ports"))) refreshMixerPorts();
        if (!mixerVirtual_) ImGui::TextWrapped("%s", tr("The DAW's Mackie Control must use the same two ports the other way round: what the program sends to is the DAW's input, and what it listens to is the DAW's output. On Windows make two ports with loopMIDI, on macOS use the IAC driver."));
        if (ImGui::Checkbox(tr("Switch on by itself when a Mackie Control module is put on the instrument"), &mixerAuto_)) saveUiSettings();
        if (ImGui::Checkbox(tr("and open this window"), &mixerAutoOpen_)) saveUiSettings();
    }
    if (ImGui::CollapsingHeader(tr("Try a command on the DAW"))) {
        struct Test {
            const char* label;
            int note;
        };
        const Test tests[] = {{"Bank <", 46}, {"Bank >", 47}, {"Channel <", 48}, {"Channel >", 49}, {"Up", 96}, {"Down", 97}, {"Select 1", 24}, {"Select 2", 25}, {"Play", 94}, {"Stop", 93}, {"Record", 95}};
        ImGui::BeginDisabled(!view.connected);
        for (std::size_t t = 0; t < sizeof tests / sizeof tests[0]; ++t) {
            if (t > 0) ImGui::SameLine();
            ImGui::PushID(static_cast<int>(t));
            if (ImGui::SmallButton(tests[t].label)) mixer_.press(tests[t].note);
            ImGui::PopID();
        }
        if (mixerOptions_.faders == joue::mixer::Faders::Sixteen) {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Select 1 (second unit)"))) mixer_.press(24, 1);
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Select 2 (second unit)"))) mixer_.press(25, 1);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("First track"))) mixer_.goToFirstTrack();
        ImGui::EndDisabled();
    }
    if (ImGui::CollapsingHeader(tr("Message log"))) {
        bool paused = mixer_.paused;
        if (ImGui::Checkbox(tr("Pause the log"), &paused)) mixer_.paused = paused;
        ImGui::SameLine();
        bool incoming = mixer_.showIncoming;
        if (ImGui::Checkbox(tr("Show incoming messages"), &incoming)) mixer_.showIncoming = incoming;
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Clear"))) mixer_.clearLog();
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Copy the log"))) {
            std::string text;
            for (const MixerBridge::Line& line : view.lines) {
                const char* who = line.kind == MixerBridge::Kind::ToDaw ? "to the DAW" : (line.kind == MixerBridge::Kind::FromDaw ? "from the DAW" : (line.kind == MixerBridge::Kind::ToExtender ? "to the second unit" : (line.kind == MixerBridge::Kind::FromExtender ? "from the second unit" : (line.kind == MixerBridge::Kind::FromScaler ? "from the Scaler" : "note"))));
                text += std::string(who) + "  " + line.text + "\n";
            }
            ImGui::SetClipboardText(text.c_str());
        }
        ImGui::BeginChild("##mixerlog", ImVec2(0.0f, 220.0f * scale), true);
        for (const MixerBridge::Line& line : view.lines) {
            std::string text = joue::i18n::message(line.text);
            if (line.kind == MixerBridge::Kind::Note) {
                ImGui::TextColored(ImVec4(0.95f, 0.95f, 0.95f, 1.0f), "%s", text.c_str());
            } else if (line.kind == MixerBridge::Kind::ToDaw) {
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "%s  %s", tr("to the DAW"), text.c_str());
            } else if (line.kind == MixerBridge::Kind::FromDaw) {
                ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.45f, 1.0f), "%s  %s", tr("from the DAW"), text.c_str());
            } else if (line.kind == MixerBridge::Kind::ToExtender) {
                ImGui::TextColored(ImVec4(0.45f, 0.8f, 0.95f, 1.0f), "%s  %s", tr("to the second unit"), text.c_str());
            } else if (line.kind == MixerBridge::Kind::FromExtender) {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.35f, 1.0f), "%s  %s", tr("from the second unit"), text.c_str());
            } else {
                ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.68f, 1.0f), "%s  %s", tr("from the Scaler"), text.c_str());
            }
        }
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
    }
    ImGui::End();
}

void Editor::drawDeviceInfoWindow() {
    if (!deviceInfoOpen_) return;
    const float scale = ImGui::GetFontSize() / 15.0f;
    ImGui::SetNextWindowSize(ImVec2(620.0f * scale, 440.0f * scale), ImGuiCond_FirstUseEver);
    std::string title = std::string(tr("Device information")) + "###deviceinfo";
    if (!ImGui::Begin(title.c_str(), &deviceInfoOpen_)) {
        ImGui::End();
        return;
    }
    std::vector<std::pair<std::string, std::string>> lines = live_.deviceInfo();
    bool busy = live_.deviceInfoBusy();
    bool can = live_.canWriteTag();
    ImGui::BeginDisabled(!can || busy);
    if (ImGui::Button(tr("Read again"))) live_.requestDeviceInfo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(lines.empty());
    if (ImGui::Button(tr("Copy"))) {
#if defined(_WIN32)
        const char* system = "Windows";
#elif defined(__APPLE__)
        const char* system = "macOS";
#else
        const char* system = "Linux";
#endif
        std::string text = std::string("Joue Revival ") + about::Version + " (" + system + ")\n";
        for (const auto& line : lines) text += line.first + ": " + line.second + "\n";
        ImGui::SetClipboardText(text.c_str());
        setStatus("Copied to the clipboard.");
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("The text is copied in English, for support."));
    ImGui::SameLine();
    if (busy) ImGui::TextDisabled("%s", tr("Reading..."));
    else if (!can && lines.empty()) ImGui::TextDisabled("%s", tr("Connect the Joué first."));
    ImGui::Separator();
    if (ImGui::BeginTable("deviceinfo", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, 200.0f * scale);
        ImGui::TableSetupColumn("value");
        auto row = [&](const std::string& label, const std::string& value) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(joue::i18n::message(label).c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextWrapped("%s", joue::i18n::message(value).c_str());
        };
        row("Program", std::string("Joué Revival ") + about::Version);
        for (const auto& line : lines) row(line.first, line.second);
        ImGui::EndTable();
    }
    ImGui::End();
}

void Editor::drawHelp() {
    if (!helpOpen_) return;
    const float scale = ImGui::GetFontSize() / 15.0f;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->GetCenter().x, viewport->GetCenter().y), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    std::string title = std::string(welcomeSeen_ ? tr("Quick start") : tr("Welcome")) + "###quickstart";
    if (!ImGui::Begin(title.c_str(), &helpOpen_, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 520.0f * scale);
    if (!welcomeSeen_) {
        ImGui::TextWrapped("%s", tr("Joué Revival edits the libraries of the original Joué Editor, shows the instrument live, and has a module designer."));
        ImGui::Spacing();
    }
    const char* steps[6] = {tr("Quit the original Joué Editor: it holds the instrument's MIDI ports."),
                            tr("Connect the Joué by USB. The Live instrument panel says Connected and shows the modules."),
                            tr("The factory presets load by themselves the first time. File > Open... opens another library, and Save keeps your own."),
                            tr("Click a preset on the left, then an element in its picture: its settings are on the right."),
                            tr("Edit opens a module of the instrument as a copy; Upload to Joué writes only what you changed."),
                            tr("File > Module designer draws new layouts: print them, try them, write them to a blank tag.")};
    for (int i = 0; i < 6; ++i) ImGui::TextWrapped("%d. %s", i + 1, steps[i]);
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Press F1 to see this again."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (ImGui::Button(tr("User guide"))) openGuide(false);
    ImGui::SameLine();
    if (ImGui::Button(tr("Open library file..."))) {
        if (dialogsAvailable()) {
            if (auto path = chooseOpenFile()) openFromPath(*path);
        } else {
            openPathPopup_ = true;
        }
        helpOpen_ = false;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Close"))) helpOpen_ = false;
    bool showAtStart = !welcomeSeen_;
    if (ImGui::Checkbox(tr("Show this window at start"), &showAtStart)) {
        welcomeSeen_ = !showAtStart;
        saveUiSettings();
    }
    ImGui::End();
    if (!helpOpen_ && !welcomeSeen_) {
        welcomeSeen_ = true;
        saveUiSettings();
    }
}

void Editor::drawComparePopup() {
    if (comparePopup_) {
        ImGui::OpenPopup("###compare");
        comparePopup_ = false;
    }
    const float scale = ImGui::GetFontSize() / 15.0f;
    std::string title = compareTitle_ + "###compare";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    if (compareFirst_) {
        ImGui::TextDisabled(tr("%s compared with:"), compareFirst_->name().c_str());
        const std::string current = compareChoice_ >= 0 && compareChoice_ < static_cast<int>(compareChoices_.size()) ? compareChoices_[static_cast<std::size_t>(compareChoice_)]->name() : std::string(tr("Choose a preset"));
        ImGui::SetNextItemWidth(300.0f * scale);
        if (ImGui::BeginCombo("##comparewith", current.c_str())) {
            for (int i = 0; i < static_cast<int>(compareChoices_.size()); ++i) {
                if (ImGui::Selectable((compareChoices_[static_cast<std::size_t>(i)]->name() + "##" + std::to_string(i)).c_str(), i == compareChoice_)) {
                    compareChoice_ = i;
                    compareLines_ = joue::compareModules(*compareFirst_, *compareChoices_[static_cast<std::size_t>(i)]);
                    compareReady_ = true;
                }
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextDisabled("%s", tr("What an upload would change. Nothing is written."));
    }
    if (compareReady_) {
        ImGui::Spacing();
        if (compareLines_.empty()) {
            ImGui::TextUnformatted(tr("No difference."));
        } else {
            ImGui::Text(compareLines_.size() == 1 ? tr("%zu difference:") : tr("%zu differences:"), compareLines_.size());
            ImGui::BeginChild("comparelines", ImVec2(640.0f * scale, std::min<float>(static_cast<float>(compareLines_.size()), 14.0f) * ImGui::GetTextLineHeightWithSpacing() + 8.0f * scale), ImGuiChildFlags_Borders);
            for (const std::string& line : compareLines_) ImGui::TextUnformatted(joue::i18n::message(line).c_str());
            ImGui::EndChild();
        }
    }
    ImGui::Spacing();
    if (ImGui::Button(tr("Close"))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::drawAbout() {
    if (aboutPopup_) {
        ImGui::OpenPopup(tr("About"));
        aboutPopup_ = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(tr("About"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    float scale = ImGui::GetFontSize() / 15.0f;
    if (logo_.id != 0) {
        ImGui::Image(static_cast<ImTextureID>(logo_.id), ImVec2(104.0f * scale, 104.0f * scale));
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    if (Fonts::heading) {
        ImGui::PushFont(Fonts::heading);
        ImGui::TextUnformatted(about::AppName);
        ImGui::PopFont();
    } else {
        ImGui::SetWindowFontScale(1.7f);
        ImGui::TextUnformatted(about::AppName);
        ImGui::SetWindowFontScale(1.0f);
    }
    ImGui::Text(tr("Version %s"), about::Version);
    ImGui::Text(tr("Author: %s"), about::Author);
    ImGui::Text(tr("Licence: %s, with no warranty."), about::Licence);
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("An independent editor for the Joué instrument,"));
    ImGui::TextDisabled("%s", tr("for Windows, macOS and Linux."));
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Based on the reverse engineering of:"));
    ImGui::BulletText("%s", tr("the Joué Editor for Windows (decompiled .NET code);"));
    ImGui::BulletText("%s", tr("the Joué Editor for macOS (Objective-C code, run in an emulator to measure what it does);"));
    ImGui::BulletText("%s", tr("the firmware of the Joué board (versions 1.11 and 1.13, ARM code);"));
    ImGui::BulletText("%s", tr("the open source J-Play application (GPL-3), for the protocol and the module formats."));
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Built with Dear ImGui, GLFW, pugixml and stb_image."));
    if (!graphicsInfo_.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 640.0f * scale);
        ImGui::TextDisabled(tr("Graphics: %s"), graphicsInfo_.c_str());
        if (graphicsSoftware_ && !options_.safeGraphics) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "%s", tr("This computer draws with software, translated or virtual OpenGL. If some areas are drawn black, start the program with --safe-graphics (the Windows folder has a shortcut for it)."));
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::TextDisabled("%s", tr("Joué is a trademark of its owner. This program is independent: it is not made, endorsed or supported by Joué."));
    ImGui::Spacing();
    if (ImGui::Button(tr("Close"), ImVec2(120.0f * scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::drawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (logo_.id == 0) {
        LogoImage logo = logoPng(256);
        logo_ = createTexture(logo.data, logo.size);
    }
    if (logo_.id != 0) {
        // the logo in the corner; a click opens the About window
        float side = ImGui::GetFrameHeight() - 4.0f * (ImGui::GetFontSize() / 15.0f);
        ImGui::Image(static_cast<ImTextureID>(logo_.id), ImVec2(side, side));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(tr("About %s"), about::AppName);
        if (ImGui::IsItemClicked()) aboutPopup_ = true;
    }
    if (ImGui::BeginMenu(tr("File"))) {
        if (ImGui::MenuItem(tr("New library"))) { loadRoot(joue::emptyLibrary(), "New empty library.", false); dirty_ = true; }
        if (ImGui::MenuItem(tr("Open..."))) {
            if (dialogsAvailable()) {
                if (auto path = chooseOpenFile()) openFromPath(*path);
            } else {
                openPathPopup_ = true;
            }
        }
        if (ImGui::MenuItem(tr("Open from path..."))) openPathPopup_ = true;
        if (ImGui::MenuItem(tr("Open the factory presets"))) {
            std::string presets = findPresets();
            if (presets.empty()) setStatus("The factory presets were not found next to the program.", true);
            else openFromPath(presets);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Module designer..."))) designer_.open = true;
        if (ImGui::MenuItem(tr("Live instrument"), nullptr, &live_.open)) {}
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Save"), "Ctrl+S", false, root_ != nullptr)) saveLibrary();
        if (ImGui::MenuItem(tr("Export a copy..."), nullptr, false, root_ != nullptr)) {
            if (dialogsAvailable()) {
                if (auto path = chooseSaveFile()) exportCopy(*path);
            } else {
                exportPopup_ = true;
            }
        }
        if (ImGui::MenuItem(tr("Import presets..."), nullptr, false, root_ != nullptr)) {
            if (dialogsAvailable()) {
                if (auto path = chooseOpenFile()) importPresets(*path);
            } else {
                importPopup_ = true;
            }
        }
        if (ImGui::MenuItem(tr("Export my presets..."), nullptr, false, root_ != nullptr)) {
            if (dialogsAvailable()) {
                if (auto path = chooseSaveFile()) exportMine(*path);
            } else {
                exportMinePopup_ = true;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Quit"))) quitRequested_ = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Edit"))) {
        if (ImGui::MenuItem(tr("Undo"), "Ctrl+Z", false, !undo_.empty() || pending_)) undo();
        if (ImGui::MenuItem(tr("Redo"), "Shift+Ctrl+Z", false, !redo_.empty())) redo();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("View"))) {
        if (ImGui::MenuItem(tr("Device information..."))) {
            deviceInfoOpen_ = true;
            live_.requestDeviceInfo();
        }
        ImGui::MenuItem(tr("Mackie Control..."), nullptr, &mixerOpen_);
        ImGui::MenuItem(tr("Module designer"), nullptr, &designer_.open);
        ImGui::MenuItem(tr("Live instrument"), nullptr, &live_.open);
        if (ImGui::BeginMenu("Language / Langue")) {
            bool english = joue::i18n::language() == joue::i18n::Language::English;
            if (ImGui::MenuItem("English", nullptr, english) && !english) {
                joue::i18n::setLanguage(joue::i18n::Language::English);
                languageChosen_ = true;
                saveUiSettings();
            }
            if (ImGui::MenuItem("Français", nullptr, !english) && english) {
                joue::i18n::setLanguage(joue::i18n::Language::French);
                languageChosen_ = true;
                saveUiSettings();
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Touch to select"), nullptr, &touchSelect_)) saveUiSettings();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A finger on the instrument selects that element in the open module."));
        bool listen = live_.listenToPlay;
        if (ImGui::MenuItem(tr("Listen to the Play port (touches)"), nullptr, &listen)) {
            live_.listenToPlay = listen;
            saveUiSettings();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Help"))) {
        if (ImGui::MenuItem(tr("Quick start"), "F1")) helpOpen_ = true;
        if (ImGui::MenuItem(tr("User guide"))) openGuide(false);
        if (ImGui::MenuItem(tr("Module designer guide"))) openGuide(1);
        if (ImGui::MenuItem(tr("Mackie Control guide"))) openGuide(2);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Check for updates at start"), nullptr, &checkUpdates_)) saveUiSettings();
        if (ImGui::MenuItem(tr("Check now"))) {
            updateManual_ = true;
            update_.start(about::Repository);
        }
        if (ImGui::MenuItem(tr("Releases page"))) openExternal(std::string("https://github.com/") + about::Repository + "/releases");
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Copy a bug report"))) copyBugReport();
        if (ImGui::MenuItem(tr("Report a bug..."))) openExternal(std::string("https://github.com/") + about::Repository + "/issues/new?template=bug_report.md");
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem(tr("About"))) aboutPopup_ = true;
    if (!updateTag_.empty()) {
        char notice[160];
        std::snprintf(notice, sizeof notice, tr("Version %s is available"), updateTag_.c_str());
        float width = ImGui::CalcTextSize(notice).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - width - 24.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.85f, 0.5f, 1.0f));
        if (ImGui::SmallButton(notice)) openExternal(updateUrl_.empty() ? std::string("https://github.com/") + about::Repository + "/releases" : updateUrl_);
        ImGui::PopStyleColor();
    }
    ImGui::EndMenuBar();
}

// The buttons of the library list stay where they are when the list scrolls.
void Editor::drawTreeToolbar() {
    if (!root_ || !moduleList(*root_)) return;
    bool has = selected_ != nullptr;
    bool protectedItem = has && joue::containsLockedModule(*selected_);
    // the buttons go on to a second line when the next one does not fit (French labels are longer)
    const float limit = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    auto sameLineIfFits = [&](const char* nextLabel) {
        float width = ImGui::CalcTextSize(nextLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= limit) ImGui::SameLine();
    };
    if (ImGui::Button(tr("New folder"))) newFolder();
    sameLineIfFits(tr("Duplicate"));
    beginGrey(!has);
    if (ImGui::Button(tr("Duplicate"))) duplicateSelected();
    sameLineIfFits(tr("Up"));
    if (ImGui::Button(tr("Up"))) moveSelected(-1);
    sameLineIfFits(tr("Down"));
    if (ImGui::Button(tr("Down"))) moveSelected(1);
    endGrey();
    sameLineIfFits(tr("Delete"));
    beginGrey(!has || protectedItem);
    if (ImGui::Button(tr("Delete"))) deletePopup_ = true;
    endGrey();
    if (protectedItem && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Locked factory presets cannot be deleted."));
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##presetsearch", tr("Search presets"), &searchText_);
    searchNeedle_ = lowerAscii(searchText_);
    ImGui::Separator();
}

void Editor::drawTree() {
    if (!root_ || !moduleList(*root_)) {
        ImGui::TextDisabled("%s", tr("No library loaded."));
        return;
    }
    if (!searchNeedle_.empty() && !anyEntryMatches(*moduleList(*root_), searchNeedle_)) {
        ImGui::TextDisabled("%s", tr("No preset matches the search."));
        return;
    }
    drawEntries(*moduleList(*root_));
}

void Editor::drawEntries(Node& owner) {
    auto& list = entriesOf(owner);
    for (auto& entry : list) {
        Node* node = entry.get();
        if (node->tag != "Folder" && node->tag != "Module") continue;
        if (!searchNeedle_.empty() && !matchesSearch(*node, searchNeedle_)) continue;
        ImGui::PushID(node);
        bool isFolder = node->tag == "Folder";
        std::string label = node->name().empty() ? "(unnamed)" : node->name();
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
        if (node == selected_) flags |= ImGuiTreeNodeFlags_Selected;
        if (isFolder) {
            bool expanded = flag(*node, "IsExpanded");
            bool searching = !searchNeedle_.empty();
            ImGui::SetNextItemOpen(searching ? true : expanded, ImGuiCond_Always);
            bool open = ImGui::TreeNodeEx(label.c_str(), flags);
            if (!searching && open != expanded) {
                setString(*node, "IsExpanded", open ? "1" : "0");
                dirty_ = true;
            }
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) selected_ = node;
            if (open) {
                drawEntries(*node);
                ImGui::TreePop();
            }
        } else {
            float scale = ImGui::GetFontSize() / 15.0f;
            float thumbnailHeight = 40.0f * scale;
            float rowHeight = thumbnailHeight + 8.0f * scale;
            ImVec2 rowPos = ImGui::GetCursorScreenPos();
            float rowWidth = ImGui::GetContentRegionAvail().x;
            if (ImGui::Selectable(tr("##row"), node == selected_, 0, ImVec2(0, rowHeight))) selected_ = node;
            ImDrawList* list = ImGui::GetWindowDrawList();
            float pictureX = rowPos.x + std::max(rowWidth - 150.0f * scale, rowWidth * 0.45f);
            list->PushClipRect(rowPos, ImVec2(pictureX - 4.0f * scale, rowPos.y + rowHeight), true);
            list->AddText(ImVec2(rowPos.x + 6.0f * scale, rowPos.y + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
            list->PopClipRect();
            float pixelsPerMm = thumbnailHeight / 90.0f;
            drawArt(list, ImVec2(pictureX, rowPos.y + 4.0f * scale), pixelsPerMm, intValue(*node, "Type"), intValue(*node, "Color"), joue::MirrorPictures);
            if (flag(*node, "ReadOnly")) drawLock(list, ImVec2(rowPos.x + rowWidth - 22.0f * scale, rowPos.y + (rowHeight - 16.0f * scale) * 0.5f), 16.0f * scale, IM_COL32(190, 190, 190, 255));
        }
        ImGui::PopID();
    }
}

void Editor::drawContent() {
    if (!root_) {
        ImGui::SeparatorText(tr("Welcome"));
        ImGui::TextWrapped("%s", tr("Open a library file, or start an empty one."));
        ImGui::Spacing();
        if (ImGui::Button(tr("Open library file..."))) {
            if (dialogsAvailable()) {
                if (auto path = chooseOpenFile()) openFromPath(*path);
            } else {
                openPathPopup_ = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("New empty library"))) { loadRoot(joue::emptyLibrary(), "New empty library.", false); dirty_ = true; }
        return;
    }
    if (!selected_) {
        ImGui::TextDisabled("%s", tr("Select a module or folder on the left."));
        return;
    }
    ImGui::PushID(selected_);
    if (selected_->tag == "Folder") {
        ImGui::SeparatorText(tr("Folder"));
        std::string name = selected_->name();
        ImGui::TextUnformatted(tr("Name"));
        ImGui::SameLine(110);
        if (editText("##name", name, false, 260)) selected_->attrRef("name") = name;
    } else {
        drawModule(*selected_);
    }
    ImGui::PopID();
}

namespace {

// Grey title bar like the panels of the original application.
void drawBar(const char* text) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFrameHeight() * 0.9f;
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(p, p + ImVec2(w, h), IM_COL32(122, 128, 130, 255));
    ImVec2 size = ImGui::CalcTextSize(text);
    list->AddText(p + ImVec2((w - size.x) * 0.5f, (h - size.y) * 0.5f), IM_COL32(24, 24, 24, 255), text);
    ImGui::Dummy(ImVec2(w, h + 4.0f));
}

// Current value of a setting by name inside a module or element, searching nested settings too.
std::string valueIn(Node& owner, const std::string& name) {
    std::string found;
    bool done = false;
    std::function<void(Node&)> search = [&](Node& node) {
        for (auto& child : node.children) {
            if (done) return;
            if (child->tag == "Setting" && child->name() == name) {
                const std::string* v = child->attr("value");
                found = v ? *v : std::string();
                done = true;
                return;
            }
            search(*child);
        }
    };
    for (Node* array : kids(owner, "Array", "SettingsList")) search(*array);
    return found;
}

// 1, 2 or 3 for a per-axis setting such as ChannelX, ModeY or RangeZ, else 0.
int axisOf(const std::string& name) {
    if (name.size() < 2 || !std::islower(static_cast<unsigned char>(name[name.size() - 2]))) return 0;
    switch (name.back()) {
        case 'X': return 1;
        case 'Y': return 2;
        case 'Z': return 3;
        default: return 0;
    }
}

bool hasAxisSettings(const Node& node) {
    for (const auto& child : node.children) {
        if (child->tag == "Setting" && axisOf(child->name()) != 0) return true;
        if (hasAxisSettings(*child)) return true;
    }
    return false;
}

bool contains(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

}  // namespace

// Applies the program's dynamic rules for the setting being drawn; returns whether any rule fired.
bool Editor::ruleFlags(const std::string& settingName, bool& hidden, bool& disabled) {
    const auto* rules = joue::moduleRules(ctxType_);
    if (!rules || !ctxModule_) return false;
    bool fired = false;
    for (const joue::SettingRule& r : *rules) {
        if (r.targetName != settingName) continue;
        bool applies = false;
        if (r.targetScope == "M") applies = ctxScope_ == "M";
        else if (r.targetScope == "E*") applies = ctxScope_ != "M";
        else if (r.targetScope == ".") applies = ctxScope_ != "M" && contains(r.sourceScope, ctxScope_);
        else applies = contains(r.targetElements, ctxScope_);
        if (!applies) continue;
        std::string current;
        if (r.sourceScope.size() == 1 && r.sourceScope[0] == "M") current = valueIn(*ctxModule_, r.sourceName);
        else if (ctxElement_ && contains(r.sourceScope, ctxScope_)) current = valueIn(*ctxElement_, r.sourceName);
        else continue;
        if (current == r.value) {
            hidden = r.hidden;
            disabled = r.disabled || r.readOnly;
            fired = true;
        }
    }
    return fired;
}

void Editor::drawLeftOfModule(Node& module, bool locked, float width) {
    float scale = ImGui::GetFontSize() / 15.0f;
    if (activeLink_) drawInstrumentPanel(module, links_[module.name()]);
    else drawUploadPanel(module);
    int type = intValue(module, "Type");
    if (locked) {
        ImGui::TextColored(ImVec4(0.75f, 0.65f, 1.0f, 1.0f), "%s", tr("Locked factory preset."));
        ImGui::SameLine();
        if (ImGui::Button(tr("Unlock to edit"))) {
            beginStructural();
            unlock(module);
            endStructural();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("or Duplicate it to keep the original."));
    }
    std::string name = module.name();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("Name"));
    ImGui::SameLine(70.0f * scale);
    if (editText("##name", name, locked, 260.0f * scale)) module.attrRef("name") = name;
    ImGui::SameLine();
    if (ImGui::Button(tr("Compare..."))) {
        compareFirst_ = &module;
        compareChoices_.clear();
        std::function<void(Node&)> collect = [&](Node& n) {
            if (n.tag == "Module") {
                if (&n != &module) compareChoices_.push_back(&n);
                return;
            }
            for (auto& c : n.children) collect(*c);
        };
        collect(*root_);
        compareChoice_ = -1;
        compareLines_.clear();
        compareReady_ = false;
        compareTitle_ = tr("Compare with another preset");
        comparePopup_ = true;
    }
    ImGui::Spacing();

    joue::ModuleArt art = joue::moduleArt(type);
    float height = 150.0f * scale;
    float pixelsPerMm = std::min(height / art.heightMm, (width - 8.0f * scale) / art.widthMm);
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##picture", ImVec2(art.widthMm * pixelsPerMm, art.heightMm * pixelsPerMm));
    bool hovered = ImGui::IsItemHovered();
    int hit = hovered ? hitShape(art, origin, pixelsPerMm, joue::MirrorPictures, ImGui::GetMousePos()) : -1;
    std::string hoverName = hit >= 0 ? art.shapes[static_cast<std::size_t>(hit)].element : std::string();
    std::string highlight = selectedShape_.empty() ? selectedElement_ : selectedShape_;
    drawArt(ImGui::GetWindowDrawList(), origin, pixelsPerMm, type, intValue(module, "Color"), joue::MirrorPictures, highlight, hoverName);
    if (hit >= 0) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("%s", hoverName.c_str());
        if (ImGui::IsItemClicked(0)) {
            selectedShape_ = hoverName;
            selectedElement_ = hoverName;
            // a key or a pad is edited on its own or through its group, as the original application does it (see elementForShape)
            selectedElement_ = joue::elementForShape(module, hoverName);
        }
    }
    if (!selectedShape_.empty()) ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), tr("Selected: %s"), selectedShape_.c_str());
    else ImGui::TextDisabled("%s", tr("Click an element in the picture to edit its MIDI mapping."));
    if (!art.known) ImGui::TextDisabled("%s", tr("Picture not drawn yet for this module type."));
    ImGui::Spacing();

    if (ImGui::TreeNodeEx(tr("Details"), ImGuiTreeNodeFlags_SpanAvailWidth)) {
        for (const char* key : {"Type", "Version", "Revision", "Color", "Options"}) {
            Node* entry = kid(module, "String", key);
            if (!entry) continue;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(key);
            ImGui::SameLine(110);
            ImGui::PushID(key);
            std::string value = entry->attr("value") ? *entry->attr("value") : std::string();
            if (editText("##value", value, locked, 120)) entry->attrRef("value") = value;
            ImGui::PopID();
        }
        ImGui::TreePop();
    }

    Node* elementList = kid(module, "Array", "ElementList");
    std::vector<Node*> elements;
    if (elementList) {
        for (auto& child : elementList->children) {
            if (child->tag == "Element") elements.push_back(child.get());
        }
    }
    if (ImGui::TreeNodeEx((std::string(tr("All elements")) + " (" + std::to_string(elements.size()) + ")").c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
        for (Node* element : elements) {
            ImGui::PushID(element);
            bool isSelected = element->name() == selectedElement_;
            if (ImGui::Selectable(element->name().c_str(), isSelected)) {
                selectedElement_ = element->name();
                selectedShape_ = element->name();
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
}

void Editor::drawRightOfModule(Node& module, bool locked) {
    int type = intValue(module, "Type");
    ctxModule_ = &module;
    ctxType_ = type;
    ctxScope_ = "M";
    ctxElement_ = nullptr;
    drawBar(tr("SETTINGS"));
    for (Node* array : kids(module, "Array", "SettingsList")) drawSettings(*array, locked, joue::moduleSettingsMeta(type), std::string());
    ImGui::Spacing();
    drawBar(tr("MIDI MAPPING"));
    Node* list = kid(module, "Array", "ElementList");
    Node* element = nullptr;
    if (list) {
        for (auto& child : list->children) {
            if (child->tag == "Element" && child->name() == selectedElement_) element = child.get();
        }
    }
    if (!element) {
        ImGui::TextDisabled("%s", tr("Select an element in the picture."));
        return;
    }
    ImGui::TextUnformatted(element->name().c_str());
    ImGui::Spacing();
    ctxScope_ = element->name();
    ctxElement_ = element;
    const auto* meta = joue::elementSettingsMeta(type, element->name());
    if (hasAxisSettings(*element)) {
        ImGui::TextDisabled("%s", tr("Axis"));
        ImGui::SameLine();
        ImGui::RadioButton(tr("All"), &axisFilter_, 0);
        ImGui::SameLine();
        ImGui::RadioButton(tr("X"), &axisFilter_, 1);
        ImGui::SameLine();
        ImGui::RadioButton(tr("Y"), &axisFilter_, 2);
        ImGui::SameLine();
        ImGui::RadioButton(tr("Z"), &axisFilter_, 3);
    } else {
        axisFilter_ = 0;
    }
    for (Node* array : kids(*element, "Array", "SettingsList")) drawSettings(*array, locked, meta, std::string());
    ctxScope_ = "M";
    ctxElement_ = nullptr;
}

void Editor::drawModule(Node& module) {
    bool locked = flag(module, "ReadOnly");
    auto link = links_.find(module.name());
    activeLink_ = link == links_.end() ? nullptr : &link->second;
    if (selectionOwner_ != &module) {
        selectionOwner_ = &module;
        selectedElement_.clear();
        selectedShape_.clear();
        if (!pendingElement_.empty()) {
            selectedElement_ = selectedShape_ = pendingElement_;
            pendingElement_.clear();
        }
    }
    {
        // ticking or unticking Custom mapping changes what a selected key edits: its own settings, or those of the group
        std::string expertNow = joue::collectValues(module)[{"M", "Expert"}];
        if (lastExpertModule_ != &module) {
            lastExpertModule_ = &module;
            lastExpert_ = expertNow;
        } else if (expertNow != lastExpert_) {
            lastExpert_ = expertNow;
            if (!selectedShape_.empty()) selectedElement_ = joue::elementForShape(module, selectedShape_);
        }
    }
    float scale = ImGui::GetFontSize() / 15.0f;
    float available = ImGui::GetContentRegionAvail().x;
    float rightWidth = 400.0f * scale;
    float spacing = ImGui::GetStyle().ItemSpacing.x;
    if (available > 760.0f * scale) {
        float leftWidth = available - rightWidth - spacing;
        ImGui::BeginChild("moduleLeft", ImVec2(leftWidth, 0));
        drawLeftOfModule(module, locked, leftWidth);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("moduleRight", ImVec2(0, 0));
        drawRightOfModule(module, locked);
        ImGui::EndChild();
    } else {
        drawLeftOfModule(module, locked, available);
        ImGui::Spacing();
        drawRightOfModule(module, locked);
    }
    activeLink_ = nullptr;
}

// Whether drawSettings would draw anything for these settings: a group (the advanced settings) with nothing to show is not drawn.
bool Editor::anyVisibleSetting(Node& array, const std::vector<joue::SettingMeta>* meta, const std::string& parentValue) {
    for (auto& child : array.children) {
        if (child->tag != "Setting") continue;
        Node& setting = *child;
        const joue::SettingMeta* m = meta ? joue::findSettingMeta(*meta, setting.name()) : nullptr;
        if (m && !joue::shownFor(*m, parentValue)) continue;
        bool hidden = m && m->baseHidden;
        bool disabled = false;
        if (m) ruleFlags(setting.name(), hidden, disabled);
        bool category = m && m->type == joue::settingtype::Category;
        if (activeLink_ && !category && !activeLink_->bound.count({ctxScope_, setting.name()})) continue;
        if (hidden) continue;
        if (axisFilter_ != 0 && axisOf(setting.name()) != 0 && axisOf(setting.name()) != axisFilter_) continue;
        if (!category) return true;
        const std::string* current = setting.attr("value");
        for (auto& sub : setting.children) {
            if (sub->tag == "Array" && anyVisibleSetting(*sub, &m->children, current ? *current : std::string())) return true;
        }
    }
    return false;
}

void Editor::drawSettings(Node& array, bool locked, const std::vector<joue::SettingMeta>* meta, const std::string& parentValue) {
    for (auto& child : array.children) {
        if (child->tag != "Setting") continue;
        Node& setting = *child;
        const joue::SettingMeta* m = meta ? joue::findSettingMeta(*meta, setting.name()) : nullptr;
        // a setting that the original application hides for the parent's current value is not shown
        if (m && !joue::shownFor(*m, parentValue)) continue;
        bool hidden = m && m->baseHidden;
        bool disabled = m && (m->baseDisabled || m->baseReadOnly);
        if (m) ruleFlags(setting.name(), hidden, disabled);
        // a module read from the device shows only the settings that can be written into it; nothing is shown greyed out
        if (activeLink_ && !(m && m->type == joue::settingtype::Category) && !activeLink_->bound.count({ctxScope_, setting.name()})) continue;
        if (hidden) continue;
        if (axisFilter_ != 0 && axisOf(setting.name()) != 0 && axisOf(setting.name()) != axisFilter_) continue;
        ImGui::PushID(&setting);
        std::string title = joue::i18n::text(m && !m->title.empty() ? m->title : setting.name());
        const std::string* current = setting.attr("value");
        if (m && m->type == joue::settingtype::Category) {
            bool any = false;
            for (auto& sub : setting.children) {
                if (sub->tag == "Array" && anyVisibleSetting(*sub, &m->children, current ? *current : std::string())) any = true;
            }
            if (!any) {
                ImGui::PopID();
                continue;
            }
            bool open = ImGui::TreeNodeEx(title.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
            if (open) {
                for (auto& sub : setting.children) {
                    if (sub->tag == "Array") drawSettings(*sub, locked, &m->children, current ? *current : std::string());
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
            continue;
        }
        float start = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", title.c_str());
        ImGui::SameLine(start + 150.0f * (ImGui::GetFontSize() / 15.0f));
        drawValue(setting, locked || disabled, m);
        for (auto& sub : setting.children) {
            if (sub->tag == "Array") {
                ImGui::Indent(20.0f);
                drawSettings(*sub, locked, m ? &m->children : nullptr, current ? *current : std::string());
                ImGui::Unindent(20.0f);
            }
        }
        ImGui::PopID();
    }
}

void Editor::drawValue(Node& setting, bool locked, const joue::SettingMeta* meta) {
    std::string& value = setting.attrRef("value");
    double dLow = 0, dHigh = 0;
    bool decimals = false;
    bool isRange = parseRangeD(value, dLow, dHigh, decimals);
    beginGrey(locked);
    if (meta && meta->type == joue::settingtype::Combobox && !meta->values.empty()) {
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("##combo", joue::i18n::text(joue::fieldFor(*meta, value)).c_str())) {
            for (std::size_t i = 0; i < meta->values.size(); ++i) {
                bool selected = meta->values[i] == value;
                std::string label = joue::i18n::text(i < meta->fields.size() ? meta->fields[i] : meta->values[i]);
                if (label.compare(0, 2, "--") == 0) {
                    ImGui::TextDisabled("%s", label.c_str());
                    continue;
                }
                if (ImGui::Selectable(label.c_str(), selected)) {
                    value = meta->values[i];
                    markChanged();
                }
            }
            ImGui::EndCombo();
        }
    } else if (meta && meta->type == joue::settingtype::Checkbox) {
        bool checked = value == "1";
        if (ImGui::Checkbox(tr("##check"), &checked)) {
            value = checked ? "1" : "0";
            markChanged();
        }
    } else if (isRange && meta && meta->type == joue::settingtype::Slider) {
        // a slider keeps a placeholder before its value ("-10000;1024"): only the value is shown, from 0 to the limit
        int shown = static_cast<int>(dHigh), limit = meta->hasLimitMax ? meta->limitMax : 127;
        ImGui::SetNextItemWidth(220);
        if (ImGui::SliderInt(tr("##slider"), &shown, 0, limit)) {
            char buffer[96];
            std::snprintf(buffer, sizeof buffer, decimals ? "%.6f;%.6f" : "%.0f;%.0f", dLow, static_cast<double>(shown));
            value = buffer;
            markChanged();
        }
    } else if (isRange && !decimals && meta && meta->type == joue::settingtype::DoubleSlider && meta->hasLimitMax) {
        int lo = static_cast<int>(dLow), hi = static_cast<int>(dHigh);
        ImGui::SetNextItemWidth(180);
        if (ImGui::DragIntRange2("##range", &lo, &hi, 1.0f, meta->hasLimitMin ? meta->limitMin : 0, meta->limitMax)) {
            value = std::to_string(lo) + ";" + std::to_string(hi);
            markChanged();
        }
    } else if (isRange) {
        bool changed = false;
        ImGui::SetNextItemWidth(90);
        changed |= ImGui::InputDouble(tr("##low"), &dLow, 0, 0, decimals ? "%.6f" : "%.0f");
        ImGui::SameLine();
        ImGui::TextUnformatted(tr("to"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        changed |= ImGui::InputDouble(tr("##high"), &dHigh, 0, 0, decimals ? "%.6f" : "%.0f");
        if (changed) {
            if (meta && meta->hasLimitMax) { dLow = std::min<double>(dLow, meta->limitMax); dHigh = std::min<double>(dHigh, meta->limitMax); }
            if (meta && meta->hasLimitMin) { dLow = std::max<double>(dLow, meta->limitMin); dHigh = std::max<double>(dHigh, meta->limitMin); }
            char buffer[96];
            if (decimals) std::snprintf(buffer, sizeof buffer, "%.6f;%.6f", dLow, dHigh);
            else std::snprintf(buffer, sizeof buffer, "%.0f;%.0f", dLow, dHigh);
            value = buffer;
            markChanged();
        }
    } else {
        auto seen = observed_.find(setting.name());
        bool boolean = !meta && seen != observed_.end() && !seen->second.empty() &&
                       std::all_of(seen->second.begin(), seen->second.end(), [](const std::string& v) { return v == "0" || v == "1"; });
        if (boolean) {
            bool checked = value == "1";
            if (ImGui::Checkbox(tr("##check"), &checked)) {
                value = checked ? "1" : "0";
                markChanged();
            }
        } else {
            ImGui::SetNextItemWidth(220);
            if (ImGui::InputText(tr("##text"), &value)) markChanged();
            if (!meta && seen != observed_.end() && seen->second.size() > 1) {
                ImGui::SameLine(0, 2);
                if (ImGui::ArrowButton("##more", ImGuiDir_Down)) ImGui::OpenPopup("suggestions");
                if (ImGui::BeginPopup("suggestions")) {
                    for (const std::string& option : seen->second) {
                        if (ImGui::Selectable(option.c_str())) {
                            value = option;
                            markChanged();
                        }
                    }
                    ImGui::EndPopup();
                }
            }
        }
    }
    endGrey();
}

void Editor::drawPopups() {
    if (openPathPopup_) { ImGui::OpenPopup(tr("Open library")); openPathPopup_ = false; }
    if (exportPopup_) { ImGui::OpenPopup(tr("Export a copy")); exportPopup_ = false; }
    if (importPopup_) { pathInput_.clear(); ImGui::OpenPopup(tr("Import presets")); importPopup_ = false; }
    if (exportMinePopup_) { ImGui::OpenPopup(tr("Export my presets")); exportMinePopup_ = false; }
    if (deletePopup_) { ImGui::OpenPopup(tr("Delete")); deletePopup_ = false; }
    if (quitPopup_) { ImGui::OpenPopup(tr("Unsaved changes")); quitPopup_ = false; }

    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Open library"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("Path of a library.xml file:"));
        ImGui::SetNextItemWidth(520);
        ImGui::InputText(tr("##path"), &pathInput_);
        if (ImGui::Button(tr("Open"))) { openFromPath(pathInput_); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Import presets"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("Path of a library file with the presets to add:"));
        ImGui::SetNextItemWidth(520);
        ImGui::InputText(tr("##importpath"), &pathInput_);
        if (ImGui::Button(tr("Import"))) { importPresets(pathInput_); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Export my presets"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("Write my presets (not the locked factory presets) to:"));
        ImGui::SetNextItemWidth(520);
        ImGui::InputText(tr("##exportmine"), &pathInput_);
        if (ImGui::Button(tr("Export"))) { exportMine(pathInput_); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Export a copy"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("Write a copy of the library to:"));
        ImGui::SetNextItemWidth(520);
        ImGui::InputText(tr("##export"), &pathInput_);
        if (ImGui::Button(tr("Export"))) { exportCopy(pathInput_); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Delete"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("Delete \"%s\"? Your previous saved version stays in the backups folder."), selected_ ? selected_->name().c_str() : "this item");
        if (ImGui::Button(tr("Delete"))) { deleteSelected(); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr("Unsaved changes"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(tr("You have unsaved changes."));
        if (ImGui::Button(tr("Save and quit"))) { if (saveLibrary()) quit_ = true; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Quit without saving"))) { quit_ = true; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
