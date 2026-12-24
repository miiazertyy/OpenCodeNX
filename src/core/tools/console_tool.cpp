// console_tool.cpp — the `console` tool: the console itself, through ocnxd
// (sysmodule/, core/console_ctl.hpp): the screen, a virtual controller, the
// running game's memory and cheats, and the games. Offered once console
// control is on (or, on a PC, set up in opencodenx.json).
#include <algorithm>
#include <chrono>
#include <thread>

#include "../console_ctl.hpp"
#include "../engine.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "../../platform/platform.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

const char* kInput[] = {"press", "stick", "touch", "swipe", "type", "key", "input", "release", "play", "controller"};
const char* kMemory[] = {"write", "freeze", "unfreeze", "pause", "resume"};
const char* kCheats[] = {"cheat_add", "cheat_toggle", "cheat_remove", "cheats_save"};

template <size_t N>
bool one_of(const std::string& a, const char* (&list)[N]) {
    for (const char* x : list)
        if (a == x) return true;
    return false;
}

std::string seq_name(const std::string& n) {
    std::string s;
    for (char c : n)
        if (isalnum((unsigned char)c) || c == '-' || c == '_') s += c;
    return s.substr(0, 64);
}

Json buttons_of(const Json& v) {
    if (v.is_array()) return v;
    Json a = Json::array();
    if (v.is_string()) a.push_back(v.str());
    return a;
}

std::string value_text(const Json& v) {
    if (v.is_string()) return v.str();
    if (v.is_number()) {
        double d = v.number();
        if (d == (double)(int64_t)d && d < 9e15 && d > -9e15) return std::to_string((int64_t)d);
        char b[48];
        snprintf(b, sizeof b, "%.9g", d);
        return b;
    }
    return v.dump();
}

class ConsoleTool : public Tool {
public:
    std::string name() const override { return "console"; }
    std::string description() const override {
        return "Uses the console itself through the OpenCodeNX sysmodule (console control): sees the screen, presses buttons, "
               "moves the sticks, touches the screen and types like a player, reads and changes the running game's memory, manages cheats, "
               "and lists, starts and closes games. Actions: status; screen (a screenshot you see); press (buttons, ms), stick "
               "(stick, x and y from -1 to 1, up is +y, ms), touch (x, y on the 1280x720 screen; ms holds it, a long press), swipe (points, "
               "ms: how long the drag takes), type (text, into "
               "the system keyboard), key (Enter, Backspace, Escape, Tab, arrows), input (steps, a whole sequence), release (let go of everything), "
               "controller (enabled); record "
               "(seconds, name: the player's own controller and touches, saved for play), play (name), sequences; regions, read (address with "
               "size or type), write (address with type and value, or hex), search (type, value, cmp, where; new: true starts "
               "over), results, freeze (address, type, value), unfreeze, frozen, pause, resume; cheats, cheat_add (text in "
               "Atmosphere's format: [Name] then 8-digit hex words), cheat_toggle (id), cheat_remove (id), cheats_save (to "
               "Atmosphere's cheat file for the game); apps (the installed games and apps), launch (id, one that apps lists; user: who plays, a name from users or a number, by "
               "default whoever played last), users, close (the running game or app, the "
               "way a player does it: HOME, X, Close; force: true is for one that stays open after that, it ends at once and loses what it "
               "hasn't saved), remove (id and confirm, the same id). The HOME menu is one HOME press away, with "
               "the game or app left open; after homebrew that changed users, linked accounts, saves or settings, reboot with the power tool "
               "instead (the HOME menu crashes on data changed under it). When a game asks who is "
               "playing, the sysmodule picks the user for a game launch starts. look: true "
               "adds a screenshot after any action. Addresses are numbers or expressions: main+0x1234, heap+0x10, "
               "[main+0x5000]+0x30 (brackets read a pointer). Types: u8 s8 u16 s16 u32 s32 u64 s64 f32 f64. Search: eq ne gt lt "
               "ge le with a value, changed unchanged increased decreased against the last search, unknown to start from every "
               "value. Steps: {\"press\": \"A\", \"ms\": 100}, {\"hold\": [\"ZR\"]}, {\"release\": \"all\"}, {\"stick\": \"left\", "
               "\"x\": 0, \"y\": 1, \"ms\": 500}, {\"wait\": 200}, {\"touch\": [640, 360]}, {\"swipe\": [[100, 360], [900, 360]]}, "
               "{\"type\": \"text\"}, {\"key\": \"Enter\"}, {\"repeat\": 3, \"steps\": [...]}. Buttons: A B X Y L R ZL ZR PLUS "
               "MINUS UP DOWN LEFT RIGHT LSTICK RSTICK HOME CAPTURE. While OpenCodeNX's overlay is open on the console (the panel on "
               "the left in screenshots), presses, sticks, touches and keys go to the game behind it, and the panel shows what you "
               "do; overlay: true sends them to the panel itself. The virtual controller plugs itself in with your first press or "
               "stick move and unplugs itself when your turn ends; controller takes it in hand: enabled true keeps it plugged in between "
               "your turns (to play along as another player, up to 10 minutes after its last use), false unplugs it right away. Using any of this in online games can get the console banned "
               "from Nintendo's online services: keep to offline play.";
    }
    Json schema() const override {
        Json point = Json::object();
        point["type"] = "array";
        point["items"] = schema_number("x or y");
        Json step = Json::object();
        step["type"] = "object";
        step["description"] = "One input step";
        return schema_object(
            {{"action", schema_enum("What to do",
                                    {"status", "screen", "press", "stick", "touch", "swipe", "type", "key", "input", "release", "controller", "record",
                                     "play", "sequences", "regions", "read", "write", "search", "results", "freeze", "unfreeze", "frozen",
                                     "pause", "resume", "cheats", "cheat_add", "cheat_toggle", "cheat_remove", "cheats_save", "apps",
                                     "launch", "users", "close", "remove"})},
             {"buttons", schema_array("Buttons to press together (press)", schema_string("A button name"))},
             {"ms", schema_number("How long to hold, in ms (press 100, stick: until the next step)")},
             {"stick", schema_enum("Which stick", {"left", "right"})},
             {"x", schema_number("Stick: -1 to 1. Touch: 0 to 1279")},
             {"y", schema_number("Stick: -1 to 1 (up is 1). Touch: 0 to 719")},
             {"points", schema_array("Swipe: [x, y] points", point)},
             {"text", schema_string("type: the text. cheat_add: the cheats")},
             {"key", schema_string("key: Enter, Backspace, Escape, Tab, Space, Up, Down, Left, Right, F1-F12")},
             {"steps", schema_array("input: the steps", step)},
             {"seconds", schema_number("record: how long (default 5, max 60)")},
             {"name", schema_string("record/play: the sequence's name")},
             {"address", schema_string("A number or an expression (main+0x1234, [heap+0x10]+0x8)")},
             {"size", schema_number("read: bytes (max 65536)")},
             {"type", schema_string("u8 s8 u16 s16 u32 s32 u64 s64 f32 f64")},
             {"value", schema_string("A number (or 0x... hex)")},
             {"hex", schema_string("write: bytes as hex")},
             {"cmp", schema_string("search: eq ne gt lt ge le changed unchanged increased decreased unknown (default eq)")},
             {"where", schema_enum("search: which memory (default all writable)", {"all", "heap", "main", "alias"})},
             {"new", schema_bool("search: start a new search")},
             {"offset", schema_number("results: where to start")},
             {"limit", schema_number("results: how many (default 50)")},
             {"id", schema_string("cheat id, or a game's 16-digit id (launch, remove)")},
             {"confirm", schema_string("remove: the same id again")},
             {"user", schema_string("launch: who plays, a name from users or its number (default: whoever played last)")},
             {"enabled", schema_bool("controller: plugged in to stay, or unplugged. cheat_add: on at once (default true)")},
             {"overlay", schema_bool("Input for OpenCodeNX's overlay panel itself, while it's open (default: the game behind it)")},
             {"force", schema_bool("close: end it at once, for one that doesn't close the normal way (unsaved progress is lost)")},
             {"look", schema_bool("Add a screenshot after the action")},
             {"settle", schema_number("look: ms to wait before the screenshot (default 300)")}},
            {"action"});
    }
    bool offered(Engine& e) const override {
        console::Target t;
        std::string err;
        return console::target(e, t, err);
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str();
        if (a == "press") {
            std::string b;
            Json list = buttons_of(in["buttons"]);
            for (const auto& x : list.elements()) b += (b.empty() ? "" : "+") + x.str();
            return "console: press " + b;
        }
        if (a == "type") return "console: type \"" + in["text"].str().substr(0, 40) + "\"";
        if (a == "read" || a == "write" || a == "freeze") return "console: " + a + " " + in["address"].str();
        if (a == "search") return "console: search " + in["type"].str(in["new"].boolean() ? "u32" : "") + " " + in["cmp"].str("eq") + " " + value_text(in["value"]);
        if (a == "launch" || a == "remove") return "console: " + a + " " + in["id"].str();
        if (a == "controller") return std::string("console: ") + (in["enabled"].boolean(true) ? "plug in" : "unplug") + " the controller";
        return "console: " + a;
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        std::string a = in["action"].str();
        PermissionNeed n;
        n.action = "console";
        n.title = title(in);
        if (one_of(a, kInput)) n.resources = {"input"};
        else if (one_of(a, kMemory)) n.resources = {"memory"};
        else if (one_of(a, kCheats)) n.resources = {"cheats"};
        else if (a == "launch" || a == "close") {
            n.resources = {"apps"};
            if (a == "close" && in["force"].boolean(false)) {
                n.resources = {"end the running app"};
                n.title = "End the running game or app at once: what it hasn't saved is lost";
            }
        }
        else if (a == "remove") {
            n.resources = {"remove " + in["id"].str()};
            n.title = "Remove the game or app " + in["id"].str() + " and its data from the console";
            return {n};   // no "always" for this one
        } else return {};
        n.always = {n.resources[0]};
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        Engine& e = *ctx.engine;
        std::string a = in["action"].str();
        console::Target t;
        std::string err;
        if (!console::target(e, t, err)) return ToolResult::fail(err);
        t.cancel = ctx.cancel;   // the user stops a long sequence: the turn's end lets go of the controller
        if (one_of(a, kInput)) console::pad_used(ctx.session_id);
        ToolResult r = run(e, t, a, in, ctx.session_id);
        r.title = title(in);
        if (!r.error && in["look"].boolean() && a != "screen") {
            int settle = (int)std::clamp<int64_t>(in["settle"].integer(300), 0, 10000);
            std::this_thread::sleep_for(std::chrono::milliseconds(settle));
            look(t, r);
        }
        return r;
    }

private:
    static bool look(const console::Target& t, ToolResult& r) {
        console::Reply s = console::call(t, "GET", "/v1/screen.jpg");
        // Asked again when the console was busy with another picture (or its
        // sysmodule, an older one, short of memory for it).
        for (int i = 0; i < 4 && s.status == 503 && !(t.cancel && t.cancel->load()); i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400 << i));
            s = console::call(t, "GET", "/v1/screen.jpg");
        }
        if (!s.ok()) {
            r.output += (r.output.empty() ? "" : "\n") + std::string("(no screenshot: ") + s.message() + ")";
            return false;
        }
        r.images.push_back({"image/jpeg", base64_encode(s.body)});
        r.output += (r.output.empty() ? "" : "\n") + std::string("Screenshot attached (1280x720).");
        return true;
    }

    // Whether the app on that console's screen is this very program.
    static bool is_us(const console::Target& t, const Json& status) {
        return t.local && status["app"].is_object() && (uint64_t)status["app"]["pid"].number() == platform::process_id() && platform::process_id();
    }

    static ToolResult post(const console::Target& t, const std::string& path, const Json& body, console::Reply& rep) {
        rep = console::call(t, "POST", path, body.dump(), 180);
        if (!rep.ok()) return ToolResult::fail(rep.message());
        return ToolResult();
    }

    static ToolResult input(const console::Target& t, const std::string& who, const Json& steps, bool overlay) {
        Json body = Json::object();
        body["who"] = who;
        body["steps"] = steps;
        if (overlay) body["overlay"] = true;
        console::Reply rep;
        ToolResult r = post(t, "/v1/input", body, rep);
        if (r.error) return r;
        r.output = "Done in " + std::to_string((int64_t)rep.json["ms"].number()) + " ms.";
        if (!rep.json["held"].str().empty()) r.output += " Still held: " + rep.json["held"].str() + ".";
        return r;
    }

    ToolResult run(Engine& e, const console::Target& t, const std::string& a, const Json& in, const std::string& who) {
        console::Reply rep;
        Json body = Json::object();
        if (a == "status") {
            rep = console::call(t, "GET", "/v1/status");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            const Json& j = rep.json;
            ToolResult r;
            r.output = "Firmware " + j["firmware"].str() + (j["atmosphere"].boolean() ? " (Atmosphere)" : "") + ", OpenCodeNX sysmodule " + j["version"].str() +
                       (j["simulated"].boolean() ? " (a simulated console)" : "") + "\n";
            if (j["app"].is_object())
                r.output += "Running: " + j["app"]["name"].str("(unnamed)") + " " + j["app"]["program_id"].str() +
                            (j["app"]["version"].str().empty() ? "" : " v" + j["app"]["version"].str()) +
                            (j["app"]["build_id"].str().empty() ? "" : ", build " + j["app"]["build_id"].str()) +
                            (is_us(t, j) ? " (OpenCodeNX itself, where you run; it keeps working behind the HOME menu)" : "") + "\n";
            else r.output += "Running: nothing (the HOME menu)\n";
            r.output += std::string("Virtual controller: ") + (j["controller"].boolean() ? "plugged in" : "unplugged (your next press plugs it in)") +
                        (j["controller_for"].str().empty() ? "" : ", used by " + j["controller_for"].str()) + "\n";
            if (j["search"]["active"].boolean())
                r.output += "Memory search: " + value_text(j["search"]["count"]) + " " + j["search"]["type"].str() + " matches\n";
            r.metadata = j;
            return r;
        }
        if (a == "screen") {
            ToolResult r;
            if (!look(t, r)) return ToolResult::fail(r.output);
            return r;
        }
        if (a == "press") {
            Json s = Json::object();
            Json b = buttons_of(in["buttons"]);
            if (b.empty()) return ToolResult::fail("press needs buttons, like [\"A\"]");
            s["press"] = b;
            if (in["ms"].is_number()) s["ms"] = in["ms"];
            Json steps = Json::array();
            steps.push_back(s);
            return input(t, who, steps, in["overlay"].boolean(false));
        }
        if (a == "stick") {
            Json s = Json::object();
            s["stick"] = in["stick"].str("left");
            s["x"] = in["x"].number(0);
            s["y"] = in["y"].number(0);
            s["ms"] = in["ms"].is_number() ? in["ms"] : Json(300);
            Json steps = Json::array();
            steps.push_back(s);
            return input(t, who, steps, in["overlay"].boolean(false));
        }
        if (a == "touch" || a == "swipe") {
            Json s = Json::object();
            if (a == "touch") {
                Json p = Json::array();
                p.push_back(in["x"].number(640));
                p.push_back(in["y"].number(360));
                s["touch"] = p;
            } else s["swipe"] = in["points"];
            if (in["ms"].is_number()) s["ms"] = in["ms"];
            Json steps = Json::array();
            steps.push_back(s);
            return input(t, who, steps, in["overlay"].boolean(false));
        }
        if (a == "type" || a == "key") {
            Json s = Json::object();
            if (a == "type") s["type"] = in["text"].str();
            else s["key"] = in["key"].str();
            Json steps = Json::array();
            steps.push_back(s);
            return input(t, who, steps, in["overlay"].boolean(false));
        }
        if (a == "input") return input(t, who, in["steps"], in["overlay"].boolean(false));
        if (a == "release") {
            ToolResult r = post(t, "/v1/input/release", body, rep);
            if (!r.error) r.output = "Let go of everything; the virtual controller is unplugged.";
            return r;
        }
        if (a == "controller") {
            bool on = in["enabled"].boolean(true);
            body["who"] = who;
            body["state"] = on ? "on" : "off";
            ToolResult r = post(t, "/v1/input/controller", body, rep);
            if (r.error) return r;
            r.output = on ? "The virtual controller is plugged in and stays between your turns, up to 10 minutes after its last use."
                       : rep.json["controller"].boolean() ? "Done with the virtual controller; it stays plugged in for someone else who uses it."
                                                          : "The virtual controller is unplugged.";
            return r;
        }
        std::string seq_dir = e.data_dir() + "/console/sequences";
        if (a == "record") {
            body["seconds"] = std::clamp(in["seconds"].number(5), 0.5, 60.0);
            ToolResult r = post(t, "/v1/input/record", body, rep);
            if (r.error) return r;
            std::string n = seq_name(in["name"].str());
            Json steps = rep.json["steps"];
            r.output = "Recorded " + std::to_string(steps.size()) + " steps.";
            if (!n.empty()) {
                Json f = Json::object();
                f["steps"] = steps;
                vfs::mkdirs(seq_dir);
                vfs::write_file(seq_dir + "/" + n + ".json", f.dump(1) + "\n");
                r.output += " Saved as \"" + n + "\" (play it with action play).";
            }
            r.output += "\n" + steps.dump();
            return r;
        }
        if (a == "play") {
            std::string n = seq_name(in["name"].str()), text;
            Json f;
            if (n.empty() || !vfs::read_file(seq_dir + "/" + n + ".json", text) || !Json::parse(text, f))
                return ToolResult::fail("no sequence \"" + in["name"].str() + "\" (action sequences lists them)");
            return input(t, who, f["steps"], in["overlay"].boolean(false));
        }
        if (a == "sequences") {
            ToolResult r;
            std::vector<vfs::Entry> es;
            vfs::list_dir(seq_dir, es);
            for (auto& x : es)
                if (!x.is_dir && ends_with(x.name, ".json")) r.output += x.name.substr(0, x.name.size() - 5) + "\n";
            if (r.output.empty()) r.output = "No sequences yet (record makes one).";
            return r;
        }
        if (a == "regions") {
            rep = console::call(t, "GET", "/v1/memory/regions");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            const Json& p = rep.json["process"];
            ToolResult r;
            r.output = "Game " + p["program_id"].str() + ", build " + p["build_id"].str() + "\n";
            for (const char* k : {"main", "heap", "alias"})
                r.output += std::string(k) + ": " + p[k]["base"].str() + " (" + p[k]["size"].str() + " bytes)\n";
            r.output += "\nMapped memory:\n";
            for (const auto& g : rep.json["regions"].elements())
                r.output += g["base"].str() + "  " + g["size"].str() + "  " + g["perm"].str() + "  " + g["in"].str() + "\n";
            r.metadata = rep.json;
            return r;
        }
        if (a == "read") {
            body["address"] = in["address"];
            if (!in["type"].str().empty()) body["type"] = in["type"].str();
            else body["size"] = in["size"].is_number() ? in["size"] : Json(64);
            ToolResult r = post(t, "/v1/memory/read", body, rep);
            if (r.error) return r;
            if (rep.json.has("value")) {
                r.output = rep.json["address"].str() + " = " + value_text(rep.json["value"]) + " (" + rep.json["type"].str() + ", " + rep.json["hex"].str() + ")";
            } else {
                std::string h = rep.json["hex"].str();
                uint64_t base = strtoull(rep.json["address"].str().c_str(), nullptr, 16);
                for (size_t i = 0; i < h.size(); i += 32) {
                    char addr[24];
                    snprintf(addr, sizeof addr, "%010llx ", (unsigned long long)(base + i / 2));
                    r.output += addr;
                    for (size_t k = i; k < i + 32 && k < h.size(); k += 2) r.output += " " + h.substr(k, 2);
                    r.output += "\n";
                }
            }
            return r;
        }
        if (a == "write" || a == "freeze") {
            body["address"] = in["address"];
            if (!in["hex"].str().empty() && a == "write") body["hex"] = in["hex"].str();
            else {
                body["type"] = in["type"].str("u32");
                if (in.has("value")) body["value"] = in["value"];
            }
            ToolResult r = post(t, a == "write" ? "/v1/memory/write" : "/v1/memory/freeze", body, rep);
            if (r.error) return r;
            r.output = a == "write" ? "Wrote " + value_text(rep.json["bytes"]) + " bytes at " + rep.json["address"].str() + "."
                                    : "Froze " + rep.json["address"].str() + " at " + value_text(rep.json["value"]) + ".";
            return r;
        }
        if (a == "unfreeze") {
            body["address"] = in["address"];
            ToolResult r = post(t, "/v1/memory/unfreeze", body, rep);
            if (!r.error) r.output = "Unfroze " + in["address"].str() + ".";
            return r;
        }
        if (a == "frozen") {
            rep = console::call(t, "GET", "/v1/memory/frozen");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            ToolResult r;
            for (const auto& f : rep.json["frozen"].elements())
                r.output += f["address"].str() + "  " + value_text(f["width"]) + " bytes  " + f["value"].str() + "\n";
            if (r.output.empty()) r.output = "Nothing is frozen.";
            return r;
        }
        if (a == "pause" || a == "resume") {
            ToolResult r = post(t, "/v1/process/" + a, body, rep);
            if (!r.error) r.output = a == "pause" ? "The game is paused." : "The game runs again.";
            return r;
        }
        if (a == "search" || a == "results") {
            if (a == "search") {
                body["new"] = in["new"].boolean(false);
                if (!in["type"].str().empty()) body["type"] = in["type"].str();
                body["cmp"] = in["cmp"].str("eq");
                if (in.has("value")) body["value"] = in["value"];
                body["where"] = in["where"].str("all");
                ToolResult r = post(t, "/v1/memory/search", body, rep);
                if (r.error) return r;
            } else {
                std::string q = "?offset=" + std::to_string(in["offset"].integer(0)) + "&limit=" + std::to_string(in["limit"].integer(50));
                rep = console::call(t, "GET", "/v1/memory/results" + q);
                if (!rep.ok()) return ToolResult::fail(rep.message());
            }
            ToolResult r;
            r.output = value_text(rep.json["count"]) + " " + rep.json["type"].str() + " matches";
            if (!rep.json["note"].str().empty()) r.output += " (" + rep.json["note"].str() + ")";
            r.output += ".\n";
            for (const auto& m : rep.json["results"].elements())
                r.output += m["address"].str() + " = " + value_text(m["value"]) +
                            (m["previous"] != m["value"] ? " (was " + value_text(m["previous"]) + ")" : "") + "\n";
            if (rep.json["count"].number() > (double)rep.json["results"].size() && rep.json["results"].size())
                r.output += "(action results with offset lists more)\n";
            return r;
        }
        if (a == "cheats") {
            rep = console::call(t, "GET", "/v1/cheats");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            ToolResult r;
            for (const auto& c : rep.json["cheats"].elements())
                r.output += "#" + value_text(c["id"]) + " " + (c["enabled"].boolean() ? "[on]  " : "[off] ") + c["name"].str() + "\n";
            if (r.output.empty()) r.output = "No cheats loaded.\n";
            r.output += "Atmosphere's file for this game: " + rep.json["file"].str();
            return r;
        }
        if (a == "cheat_add") {
            body["text"] = in["text"].str();
            body["enabled"] = in["enabled"].boolean(true);
            ToolResult r = post(t, "/v1/cheats/add", body, rep);
            if (!r.error) r.output = "Added " + std::to_string(rep.json["ids"].size()) + " cheats: " + rep.json["ids"].dump() + ".";
            return r;
        }
        if (a == "cheat_toggle" || a == "cheat_remove") {
            body["id"] = (double)strtoll(in["id"].is_number() ? std::to_string((int64_t)in["id"].number()).c_str() : in["id"].str().c_str(), nullptr, 10);
            ToolResult r = post(t, a == "cheat_toggle" ? "/v1/cheats/toggle" : "/v1/cheats/remove", body, rep);
            if (!r.error) r.output = a == "cheat_toggle" ? "Toggled." : "Removed.";
            return r;
        }
        if (a == "cheats_save") {
            ToolResult r = post(t, "/v1/cheats/save", body, rep);
            if (!r.error) r.output = "Saved " + value_text(rep.json["cheats"]) + " cheats to " + rep.json["file"].str() + "; Atmosphere loads them when the game starts.";
            return r;
        }
        if (a == "apps") {
            rep = console::call(t, "GET", "/v1/apps");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            ToolResult r;
            for (const auto& g : rep.json["apps"].elements())
                r.output += g["id"].str() + "  " + g["name"].str() + (g["version"].str().empty() ? "" : " v" + g["version"].str()) + "\n";
            if (r.output.empty()) r.output = "No games or apps installed.";
            return r;
        }
        if (a == "users") {
            rep = console::call(t, "GET", "/v1/users");
            if (!rep.ok()) return ToolResult::fail(rep.message());
            ToolResult r;
            int i = 0;
            for (const auto& u : rep.json["users"].elements())
                r.output += std::to_string(i++) + "  " + u["name"].str() + (u["last"].boolean() ? "  (played last)" : "") + "\n";
            if (r.output.empty()) r.output = "The console has no users.";
            return r;
        }
        if (a == "close") {
            rep = console::call(t, "GET", "/v1/status");
            if (rep.ok() && is_us(t, rep.json))
                return ToolResult::fail("the app on the screen is OpenCodeNX itself, where you run: closing it ends your turn. For the HOME menu, "
                                        "press HOME: OpenCodeNX keeps working behind it.");
            bool force = in["force"].boolean(false);
            body["self"] = true;   // another OpenCodeNX than this one, if it is one
            if (force) body["force"] = true;
            ToolResult r = post(t, "/v1/apps/close", body, rep);
            if (!r.error) r.output = (force ? "Ended " : "Closed ") + rep.json["program_id"].str() + ".";
            else if (!force && rep.status == 400) r.output += ". Look at the screen; force: true ends it at once, and what it hasn't saved is lost.";
            return r;
        }
        if (a == "launch") {
            std::string id = in["id"].str();
            uint64_t v = strtoull(id.c_str(), nullptr, 16);
            if (id.size() != 16 || !v) return ToolResult::fail("id is the game's 16-digit id (action apps lists them)");
            // Only what is installed: the console closes OpenCodeNX for any
            // id, then can't start one of the system's own.
            rep = console::call(t, "GET", "/v1/apps");
            if (rep.ok()) {
                bool found = false;
                for (const auto& g : rep.json["apps"].elements()) found = found || strtoull(g["id"].str().c_str(), nullptr, 16) == v;
                if (!found)
                    return ToolResult::fail(id + (v < 0x0100000000010000ull ? " is part of the console's system, not a game or app"
                                                                            : " isn't installed on the console") +
                                            ". Action apps lists what launch starts.");
            }
            // The game may ask who is playing, and OpenCodeNX may be gone by
            // then: the sysmodule answers the user picker.
            Json pick = Json::object();
            if (in["user"].is_number() || !in["user"].str().empty()) pick["user"] = in["user"];
            std::string user;
            {
                console::Reply pr = console::call(t, "POST", "/v1/apps/pick_user", pick.dump());
                if (pr.ok()) user = pr.json["user"].str();
                else if (pr.status == 400) return ToolResult::fail(pr.message());
            }
            std::string picks = user.empty() ? "" : " If it asks who is playing, the sysmodule picks " + user + ".";
            if (!t.local)
                return ToolResult::fail("games start from the console's own OpenCodeNX; from here, press HOME and pick it with input steps." + picks);
            std::string err;
            if (!platform::launch_application(v, &err)) {
                console::call(t, "POST", "/v1/apps/pick_user", "{\"cancel\":true}");
                return ToolResult::fail("couldn't start " + id + ": " + err);
            }
            ToolResult r;
            r.output = "Starting " + id + "." + picks + " If OpenCodeNX runs as an app, it closes first; the OpenCodeNX sysmodule keeps working in the game.";
            return r;
        }
        if (a == "remove") {
            body["id"] = in["id"].str();
            body["confirm"] = in["confirm"].str();
            ToolResult r = post(t, "/v1/apps/remove", body, rep);
            if (!r.error) r.output = "Removed " + in["id"].str() + " and its data.";
            return r;
        }
        return ToolResult::fail("unknown action \"" + a + "\"");
    }
};

}  // namespace

void register_console_tool(ToolRegistry& reg) { reg.add(std::make_unique<ConsoleTool>()); }

}  // namespace oc
