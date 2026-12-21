// app_menus.cpp — the app's menus and dialogs (Settings, models, providers,
// Phone & PC, FTP, MTP, console control, tasks, homebrew, MCP, updates, the
// report for help...): built when they open, so this file is built for size
// (the Makefile's SIZE_OBJS); drawing and input stay in app.cpp.
#include "app.hpp"
#include "app_util.hpp"
#include "qrcodegen.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <set>

#include "core/http.hpp"
#include "core/nxsh.hpp"
#include "core/util.hpp"
#include "core/claude_oauth.hpp"
#include "core/console_ctl.hpp"
#include "core/miniapp.hpp"
#include "core/image.hpp"
#include "core/nro.hpp"
#include "platform/platform.hpp"
#include "server/server.hpp"
#include "server/ftp_server.hpp"
#include "core/mtp.hpp"
#include "core/updater.hpp"
#include "core/permission.hpp"
#include "core/report.hpp"
#include "core/runner.hpp"
#include "core/vfs.hpp"

namespace oc::ui {

// The panel behind the battery at the top right: the battery, then the
// console, its temperatures and clocks, storage, network and language.
void App::open_console_info() {
    ListModal l;
    l.title = "Battery & console";
    l.tag = "console";
    l.close_on_pick = false;
    auto header = [&](const std::string& t) {
        ListItem it;
        it.header = true;
        it.label = t;
        l.items.push_back(it);
    };
    auto row = [&](const std::string& k, const std::string& v) {
        if (v.empty()) return;
        ListItem it;
        it.note = true;
        it.label = k;
        it.detail = v;
        l.items.push_back(it);
    };
    header("Battery");
    auto bat = platform::battery_info();
    if (bat.empty()) row("Battery", "none here");
    for (const auto& [k, v] : bat) row(k, v);
    Json s = platform::system_info();
    header("Console");
    row("Model", s["console"].str());
    row("Firmware", s["firmware"].str());
    row("Atmosphère", s["atmosphere"].str());
    row("Running from", s["emummc"].str());
    row("OpenCodeNX runs in", s["mode"].str());
    row("OpenCodeNX's memory", s["memory"].str());
    row("Open for", open_for_);
    auto hw = platform::hardware_info();
    if (!hw.empty()) {
        header("Temperatures and clocks");
        for (const auto& [k, v] : hw) row(k, v);
    }
    header("Storage");
    if (s.has("sd_free")) row("SD card", s["sd_free"].str() + " free of " + s["sd_total"].str());
    row("System memory (NAND)", s["nand_user_free"].str().empty() ? "" : s["nand_user_free"].str() + " free");
    header("Network");
    row("Address", s["ip"].str());
    row("Connection", s["network"].str());
    if (s.has("language") || s.has("region")) {
        header("Language & region");
        row("Language", s["language"].str());
        row("Region", s["region"].str());
    }
    l.on_pick = [](const ListItem&) {};
    push_list(std::move(l));
}

void App::open_queue() {
    std::vector<PromptInput> q = sid_.empty() ? std::vector<PromptInput>() : eng_.queued(sid_);
    ListModal l;
    l.title = "Queued prompts";
    l.tag = "queue";
    bool working = busy_;
    for (size_t i = 0; i < q.size(); i++) {
        ListItem it;
        it.id = q[i].queue_id;
        std::string t = q[i].text;
        for (auto& c : t)
            if (c == '\n' || c == '\t') c = ' ';
        it.label = t.empty() ? std::to_string(q[i].files.size()) + " attachment(s)" : t;
        it.detail = q[i].steer && working ? "steering…" : std::to_string(i + 1) + " of " + std::to_string(q.size());
        l.items.push_back(it);
    }
    if (l.items.empty()) {
        ListItem it;
        it.note = true;
        it.label = "Nothing is queued.";
        l.items.push_back(it);
    }
    std::string sid = sid_;
    l.close_on_pick = false;
    auto close_queue = [this] {
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "queue") modals_.pop_back();
        dirty_ = true;
    };
    l.a_label = working ? "Steer" : "Send";
    l.on_pick = [this, sid](const ListItem& it) {
        if (it.id.empty()) return;
        eng_.queue_send(sid, it.id);
        follow_ = true;
        open_queue();
    };
    l.y_label = "Edit";
    l.on_y = [this, sid, close_queue](const ListItem& it) {
        PromptInput p;
        if (it.id.empty() || !eng_.queue_remove(sid, it.id, &p)) return;
        // Back in the prompt box, after what is there.
        std::string cur = trim(in_.text);
        in_.set(cur.empty() ? p.text : cur + "\n\n" + p.text);
        close_queue();
    };
    l.x_label = "Remove";
    l.on_x = [this, sid, close_queue](const ListItem& it) {
        if (it.id.empty()) return;
        eng_.queue_remove(sid, it.id);
        if (eng_.queued(sid).empty()) close_queue();
        else open_queue();
    };
    int n = (int)q.size();
    l.tick = [this, sid, n] {
        if ((int)eng_.queued(sid).size() != n && !modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "queue")
            open_queue();
    };
    push_list(std::move(l));
}

void App::run_slash(const std::string& line) {
    size_t sp = line.find_first_of(" \n");
    std::string name = line.substr(1, sp == std::string::npos ? std::string::npos : sp - 1);
    std::string args = sp == std::string::npos ? "" : trim(line.substr(sp + 1));
    auto& cfg = eng_.config();
    if (name == "new" || name == "clear") new_session();
    else if (name == "sessions" || name == "resume" || name == "continue") open_sessions();
    else if (name == "models" || name == "model") {
        if (!args.empty()) pick_model(args);
        else open_models();
    } else if (name == "agents" || name == "agent") {
        if (!args.empty() && eng_.agents().get(args)) {
            agent_ = args;
            if (!sid_.empty()) eng_.set_session_agent(sid_, args);
        } else open_agents();
    } else if (name == "undo") do_undo();
    else if (name == "redo") do_redo();
    else if (name == "compact" || name == "summarize") do_compact();
    else if (name == "export" || name == "share") do_export();
    else if (name == "rename") {
        if (!args.empty() && !sid_.empty()) eng_.rename_session(sid_, args);
        else rename_session();
    } else if (name == "theme" || name == "themes") {
        if (!args.empty()) set_theme(args);
        else open_themes();
    } else if (name == "connect" || name == "auth" || name == "login") open_connect(args);
    else if (name == "help") open_help();
    else if (name == "details") {
        cfg.show_details = !cfg.show_details;
        layout_gen_++;
        save_state();
    } else if (name == "thinking" && (args == "show" || args == "hide")) {
        cfg.show_thinking = args == "show";
        layout_gen_++;
        save_state();
    } else if (name == "effort" || name == "variants" || name == "variant" || name == "thinking") {
        // As in OpenCode: /variants, with /thinking and /effort as other names.
        // Showing the model's thinking is in the menu (+).
        if (!args.empty()) set_variant(args == "default" ? "" : args);
        else open_variants();
    } else if (name == "yolo" || name == "auto") {
        cfg.auto_approve = !cfg.auto_approve;
        save_state();
        toast(cfg.auto_approve ? "Auto-approve on" : "Auto-approve off", cfg.auto_approve ? th_->warning : th_->success);
    } else if (name == "commands") open_commands();
    else if (name == "open" || name == "folder" || name == "cd") {
        if (!args.empty()) {
            std::string p = vfs::normalize(cwd_, args);
            if (vfs::is_dir(p)) set_workspace(p);
            else if (vfs::is_file(p)) open_file(p);
            else toast("No such folder: " + args, th_->error);
        } else open_folder_picker();
    } else if (name == "files" || name == "explorer" || name == "tree") open_explorer();
    else if (name == "edit" || name == "editor") {
        if (!args.empty()) {
            // "/edit path" or "/edit path:12"
            std::string p = args;
            int line = 0;
            size_t c = p.rfind(':');
            if (c != std::string::npos && c + 1 < p.size() && isdigit((unsigned char)p[c + 1])) {
                line = atoi(p.c_str() + c + 1);
                p = p.substr(0, c);
            }
            std::string full = vfs::normalize(cwd_, p);
            if (!vfs::exists(full)) {
                // A new file.
                std::string err;
                if (!vfs::mkdirs(vfs::dirname(full), &err) || !vfs::write_file(full, "", false, &err)) {
                    toast(err, th_->error);
                    return;
                }
            }
            open_file(full, line);
        } else open_editor();
    } else if (name == "changes" || name == "diff") open_changes();
    else if (name == "tasks") open_tasks();
    else if (name == "exit" || name == "quit" || name == "q") quit_ = true;
    else {
        for (const auto& c : eng_.commands()) {
            if (c.name != name) continue;
            ensure_session();
            std::string err;
            if (!eng_.run_command(sid_, name, args, &err)) toast(err, th_->error);
            follow_ = true;
            return;
        }
        toast("Unknown command /" + name, th_->error);
    }
}

void App::open_palette() {
    ListModal l;
    l.title = "Commands";
    l.tag = "palette";
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto header = [](const std::string& label) {
        ListItem it;
        it.label = label;
        it.header = true;
        return it;
    };
    l.items = {header("Session"),
               item("new", "New session", "/new"),
               item("sessions", "Switch session", "Y  /sessions"),
               item("rename", "Rename session", "/rename"),
               item("undo", "Undo last message", "/undo"),
               item("redo", "Redo", "/redo"),
               item("compact", "Compact session", "/compact"),
               item("export", "Export to Markdown", "/export"),
               header("Files"),
               item("folder", "Open folder…", "/open"),
               item("explorer", "Explorer", "/files"),
               item("editor", tabs_.empty() ? "Editor" : "Editor (" + std::to_string(tabs_.size()) + " open)", "/edit"),
               item("changes", changed_files_ ? "Changes (" + std::to_string(changed_files_) + ")" : "Changes", "/changes"),
               item("tasks", running_tasks_ ? "Tasks (" + std::to_string(running_tasks_) + " running)" : "Tasks", "/tasks"),
               header("Agent"),
               item("models", "Switch model", "/models"),
               item("agents", "Switch agent", "L R  /agents"),
               item("variants", "Switch model variant", "/effort"),
               item("commands", "Run a command…", "/commands"),
               item("shell", "Run a shell command…", "!"),
               header("System"),
               item("connect", "Providers & API keys", "/connect"),
               item("themes", "Change theme", "/themes"),
               item("settings", "Settings", "+"),
               item("help", "Help", "-"),
               item("exit", "Exit OpenCodeNX", "/exit")};
    l.on_pick = [this](const ListItem& it) {
        const std::string& id = it.id;
        if (id == "new") new_session();
        else if (id == "sessions") open_sessions();
        else if (id == "rename") rename_session();
        else if (id == "undo") do_undo();
        else if (id == "redo") do_redo();
        else if (id == "compact") do_compact();
        else if (id == "export") do_export();
        else if (id == "folder") open_folder_picker();
        else if (id == "explorer") open_explorer();
        else if (id == "editor") open_editor();
        else if (id == "changes") open_changes();
        else if (id == "tasks") open_tasks();
        else if (id == "models") open_models();
        else if (id == "agents") open_agents();
        else if (id == "variants") open_variants();
        else if (id == "commands") open_commands();
        else if (id == "shell")
            ask_text("Shell command (runs on the console)", "", false, [this](const std::string& t) {
                if (!trim(t).empty()) send("!" + trim(t));
            });
        else if (id == "connect") open_connect();
        else if (id == "themes") open_themes();
        else if (id == "settings") open_settings();
        else if (id == "help") open_help();
        else if (id == "exit") quit_ = true;
    };
    push_list(std::move(l));
}

void App::open_sessions() {
    ListModal l;
    l.title = "Sessions";
    l.tag = "sessions";
    ListItem nw;
    nw.id = "new";
    nw.label = "+ New session";
    l.items.push_back(nw);
    auto list = eng_.list_sessions(false);
    std::sort(list.begin(), list.end(), [](const SessionSummary& a, const SessionSummary& b) { return a.updated > b.updated; });
    int sel = 0;
    for (const auto& s : list) {
        ListItem it;
        it.id = s.id;
        it.label = s.title.empty() ? s.id : s.title;
        it.detail = relative_time(s.updated) + " · " + std::to_string(s.message_count) + " msg";
        if (eng_.busy(s.id)) {
            std::string act = eng_.activity(s.id);
            it.detail = (act.empty() ? std::string("working") : "working: " + shorten(act, 40)) + " · " + it.detail;
        }
        bool needs_you = waiting_.count(s.id) > 0;
        if (needs_you) it.detail = "needs you · " + it.detail;
        it.has_color = true;
        it.color = needs_you ? th_->warning : s.id == sid_ ? th_->primary : th_->border;
        if (s.id == sid_) sel = (int)l.items.size();
        l.items.push_back(it);
    }
    l.sel = sel;
    l.on_pick = [this](const ListItem& it) {
        if (it.id == "new") new_session();
        else open_session(it.id);
    };
    l.x_label = "Delete";
    l.on_x = [this](const ListItem& it) {
        if (it.id == "new") return;
        std::string id = it.id;
        confirm("Delete session?", "**" + it.label + "** and its history will be deleted.", [this, id] {
            eng_.delete_session(id);
            close_tab(id);
            if (id == sid_) new_session();
            open_sessions();
        });
    };
    l.y_label = "Rename";
    l.on_y = [this](const ListItem& it) {
        if (it.id == "new") return;
        std::string id = it.id;
        ask_text("Rename session", it.label, false, [this, id](const std::string& t) {
            if (!trim(t).empty()) eng_.rename_session(id, trim(t));
            open_sessions();
        });
    };
    push_list(std::move(l));
}

void App::pick_model(const std::string& ref) {
    auto& cfg = eng_.config();
    const ProviderInfo* p = nullptr;
    ModelInfo m;
    if (!cfg.resolve_model(ref, p, m)) {
        toast("Unknown model " + ref + " (use provider/model)", th_->error);
        return;
    }
    if (!p->supported() || m.api == "none") {
        toast((m.name.empty() ? m.id : m.name) + " uses an API OpenCodeNX can't speak on the console yet", th_->warning);
        return;
    }
    if (!p->usable(m)) {
        open_connect(p->id, ref);
        return;
    }
    if (!sid_.empty()) eng_.set_session_model(sid_, ref);
    cfg.remember_model(ref);
    save_state();
    model_ref_ = ref;
    layout_gen_++;
    toast("Model: " + (m.name.empty() ? m.id : m.name) + " (" + p->name + ")", th_->success);
}

// "200K · reasoning · vision · $3/$15" for a model row.
static std::string model_detail(const ModelInfo& m) {
    std::string d = fmt_tokens(m.context);
    if (m.reasoning) d += " · reasoning";
    if (m.images) d += " · vision";
    if (!m.free && (m.cost_input > 0 || m.cost_output > 0)) {
        char b[48];
        snprintf(b, sizeof b, " · $%.2f/$%.2f", m.cost_input, m.cost_output);
        d += b;
    }
    if (m.api == "none") d += " · not on the console yet";
    else if (m.status == "beta" || m.status == "alpha") d += " · " + m.status;
    return d;
}

void App::open_models() {
    ListModal l;
    l.title = "Models";
    l.tag = "models";
    const auto& cfg = eng_.config();
    std::string current = model_ref_;
    int sel = -1;
    std::set<std::string> shown;
    auto add = [&](const ProviderInfo& p, const ModelInfo& m, const std::string& detail) {
        ListItem it;
        it.id = p.id + "/" + m.id;
        it.label = m.name.empty() ? m.id : m.name;
        it.detail = detail;
        it.has_color = true;
        bool usable = p.usable(m) && m.api != "none";
        it.color = it.id == current ? th_->primary : usable ? th_->border : th_->element;
        if (m.free) it.badge = "Free";
        if (it.id == current && sel < 0) sel = (int)l.items.size();
        l.items.push_back(it);
    };
    auto header = [&](const std::string& label) {
        ListItem h;
        h.label = label;
        h.header = true;
        l.items.push_back(h);
    };
    if (!cfg.recent_models.empty()) {
        header("Recent");
        for (size_t i = 0; i < cfg.recent_models.size() && i < 5; i++) {
            const ProviderInfo* p = nullptr;
            ModelInfo m;
            if (!cfg.resolve_model(cfg.recent_models[i], p, m)) continue;
            add(*p, m, p->name);
        }
    }
    // Free models first, as OpenCode shows them: they work without a key.
    for (const auto& p : cfg.providers) {
        if (!p.keyless || !p.supported()) continue;
        bool any = false;
        for (const auto& m : p.models) {
            if (!cfg.listed(m)) continue;
            if (!m.free || m.api == "none") continue;
            if (!any) header("Free · " + p.name + (p.has_key() ? "" : " · no account needed"));
            any = true;
            add(p, m, model_detail(m));
        }
        if (any) shown.insert(p.id + "/free");
    }
    // Then every connected provider's models.
    for (const auto& p : cfg.providers) {
        if (!p.supported() || !(p.has_key() && (p.needs_key || p.id == "ollama" || p.id == "lmstudio"))) continue;
        header(p.name);
        for (const auto& m : p.models) {
            if (!cfg.listed(m)) continue;
            if (p.keyless && m.free && shown.count(p.id + "/free")) continue;
            add(p, m, model_detail(m));
        }
        ListItem c;
        c.id = "custom:" + p.id;
        c.label = "Other " + p.name + " model…";
        l.items.push_back(c);
        shown.insert(p.id);
    }
    // Everything else lives one level down.
    header("More");
    size_t total = 0;
    for (const auto& p : cfg.providers) total += p.models.size();
    ListItem all;
    all.id = "providers:";
    all.label = "All providers…";
    all.detail = std::to_string(cfg.providers.size()) + " providers · " + std::to_string(total) + " models";
    l.items.push_back(all);
    if (sel >= 0) l.sel = sel;
    l.on_pick = [this](const ListItem& it) {
        if (it.id == "providers:") {
            open_provider_browser();
            return;
        }
        if (starts_with(it.id, "custom:")) {
            std::string pid = it.id.substr(7);
            ask_text("Model id (as the provider's API names it)", "", false, [this, pid](const std::string& t) {
                if (!trim(t).empty()) pick_model(pid + "/" + trim(t));
            });
            return;
        }
        pick_model(it.id);
    };
    l.x_label = "Connect";
    l.on_x = [this](const ListItem& it) {
        std::string ref = starts_with(it.id, "custom:") ? it.id.substr(7) + "/" : it.id;
        size_t s = ref.find('/');
        if (s == std::string::npos || s == 0) return;
        open_connect(ref.substr(0, s));
    };
    push_list(std::move(l));
}

// Every provider in the catalog, then its models.
void App::open_provider_browser() {
    ListModal l;
    l.title = "All providers";
    l.tag = "providers";
    const auto& cfg = eng_.config();
    auto row = [&](const ProviderInfo& p) {
        ListItem it;
        it.id = p.id;
        it.label = p.name;
        size_t n = 0, free = 0;
        for (const auto& m : p.models) {
            if (!cfg.listed(m)) continue;
            n++;
            if (m.free) free++;
        }
        std::string d = std::to_string(n) + (n == 1 ? " model" : " models");
        if (free) d += " · " + std::to_string(free) + " free";
        if (!p.supported()) d += " · not on the console yet";
        else if (p.has_key() && p.needs_key) d += " · connected";
        it.detail = d;
        it.has_color = true;
        it.color = !p.supported() ? th_->element : p.has_key() && p.needs_key ? th_->success : th_->border;
        l.items.push_back(it);
    };
    ListItem h;
    h.header = true;
    h.label = "Connected";
    l.items.push_back(h);
    for (const auto& p : cfg.providers)
        if (p.supported() && p.has_key() && p.needs_key) row(p);
    h.label = "All";
    l.items.push_back(h);
    std::vector<const ProviderInfo*> rest;
    for (const auto& p : cfg.providers)
        if (!(p.supported() && p.has_key() && p.needs_key)) rest.push_back(&p);
    std::stable_sort(rest.begin(), rest.end(), [](const ProviderInfo* a, const ProviderInfo* b) {
        if (a->supported() != b->supported()) return a->supported();
        return to_lower(a->name) < to_lower(b->name);
    });
    for (const auto* p : rest) row(*p);
    l.on_pick = [this](const ListItem& it) { open_provider_models(it.id); };
    l.x_label = "Connect";
    l.on_x = [this](const ListItem& it) { open_connect(it.id); };
    push_list(std::move(l));
}

void App::open_provider_models(const std::string& pid) {
    const auto& cfg = eng_.config();
    const ProviderInfo* p = cfg.provider(pid);
    if (!p) return;
    if (!p->supported()) {
        toast(p->name + " uses its own API, which OpenCodeNX can't speak on the console yet", th_->warning);
        return;
    }
    ListModal l;
    l.title = p->name;
    l.tag = "provider_models";
    if (!p->has_key() && p->needs_key) {
        ListItem n;
        n.note = true;
        n.label = p->keyless ? "Free models work without a key; the rest need one (X to connect)."
                             : "Needs an API key: X to connect" + (p->env.empty() ? std::string() : " (or set " + p->env + ")") + ".";
        l.items.push_back(n);
    }
    for (const auto& m : p->models) {
        if (!cfg.listed(m)) continue;
        ListItem it;
        it.id = p->id + "/" + m.id;
        it.label = m.name.empty() ? m.id : m.name;
        it.detail = model_detail(m);
        it.has_color = true;
        it.color = it.id == model_ref_ ? th_->primary : p->usable(m) && m.api != "none" ? th_->border : th_->element;
        if (m.free) it.badge = "Free";
        if (it.id == model_ref_) l.sel = (int)l.items.size();
        l.items.push_back(it);
    }
    ListItem c;
    c.id = "custom:" + p->id;
    c.label = "Other " + p->name + " model…";
    l.items.push_back(c);
    l.on_pick = [this](const ListItem& it) {
        if (starts_with(it.id, "custom:")) {
            std::string id = it.id.substr(7);
            ask_text("Model id (as the provider's API names it)", "", false, [this, id](const std::string& t) {
                if (!trim(t).empty()) pick_model(id + "/" + trim(t));
            });
            return;
        }
        pick_model(it.id);
    };
    l.x_label = "Connect";
    l.on_x = [this, pid](const ListItem&) { open_connect(pid); };
    push_list(std::move(l));
}

void App::open_agents() {
    ListModal l;
    l.title = "Agents";
    l.tag = "agents";
    for (const AgentInfo* a : eng_.agents().primaries()) {
        if (a->hidden || a->disabled) continue;
        ListItem it;
        it.id = a->name;
        it.label = capitalize(a->name);
        it.detail = shorten(a->description, 70);
        it.has_color = true;
        it.color = agent_color(a->name);
        if (a->name == agent_) l.sel = (int)l.items.size();
        l.items.push_back(it);
    }
    l.on_pick = [this](const ListItem& it) {
        agent_ = it.id;
        if (!sid_.empty()) eng_.set_session_agent(sid_, it.id);
        layout_gen_++;
    };
    push_list(std::move(l));
}

// The footer's variants, worked out again only when something they depend on changes.
const Engine::VariantState& App::footer_variants() {
    std::string key = sid_ + "\n" + model_ref_ + "\n" + agent_ + "\n" + std::to_string(variants_gen_.load()) + "\n" +
                      std::to_string(layout_gen_);
    if (key != variants_key_) {
        variants_key_ = key;
        variants_ = eng_.session_variants(sid_);
    }
    return variants_;
}

void App::open_variants() {
    Engine::VariantState st = eng_.session_variants(sid_);
    if (st.ids.empty()) {
        toast(st.model.empty() ? "Pick a model first (/models)"
                               : "No variants available: the current model does not support any variants.",
              th_->muted);
        return;
    }
    ListModal l;
    l.title = "Select variant";
    l.tag = "variants";
    ListItem d;
    d.id = "default";
    d.label = "Default";
    d.detail = "what the model does on its own";
    l.items.push_back(d);
    for (const auto& id : st.ids) {
        ListItem it;
        it.id = id;
        it.label = id;
        if (id == st.current) l.sel = (int)l.items.size();
        l.items.push_back(it);
    }
    l.on_pick = [this](const ListItem& it) { set_variant(it.id == "default" ? "" : it.id); };
    push_list(std::move(l));
}

void App::set_variant(const std::string& id) {
    std::string err;
    if (!eng_.set_session_variant(sid_, id, &err)) {
        toast(err, th_->error);
        return;
    }
    layout_gen_++;
    toast(id.empty() ? "Variant: default" : "Variant: " + id, th_->success);
}

void App::cycle_variant() {
    Engine::VariantState st = eng_.session_variants(sid_);
    if (st.ids.empty()) {
        open_variants();   // says why
        return;
    }
    std::string next = eng_.cycle_session_variant(sid_);
    layout_gen_++;
    toast(next.empty() ? "Variant: default" : "Variant: " + next, th_->success);
}

void App::cycle_agent(int dir) {
    std::string next = eng_.agents().next_primary(agent_, dir);
    if (next == agent_) return;
    agent_ = next;
    if (!sid_.empty()) eng_.set_session_agent(sid_, next);
    const AgentInfo* a = eng_.agents().get(next);
    toast(capitalize(next) + (a && !a->description.empty() ? ": " + shorten(a->description, 80) : ""), agent_color(next));
}

void App::open_settings() {
    auto& cfg = eng_.config();
    ListModal l;
    l.title = "Menu";
    l.tag = "settings";
    l.close_on_pick = false;
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto onoff = [](bool b) { return std::string(b ? "on" : "off"); };
    ListItem h1;
    h1.label = "Settings";
    h1.header = true;
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", (int)std::lround(cfg.font_scale * 100));
    std::string srv = server_ && server_->running() ? server_->url() : "off";
    ListItem h2;
    h2.label = "OpenCodeNX " + std::string(kVersion);
    h2.header = true;
    auto servers = eng_.mcp().status();
    int up = 0;
    for (const auto& st : servers) up += st.status == "connected";
    std::string mcp_detail = servers.empty() ? "none" : std::to_string(up) + " of " + std::to_string(servers.size()) + " connected";
    std::string console_detail = vfs::is_file(std::string(console::kProgramDir) + "/flags/boot2.flag") ? "on" : "off";
    l.items = {h1,
               item("auto", "Auto-approve permissions", onoff(cfg.auto_approve)),
               item("expert", "Expert mode (auto-approve covers system data)", onoff(cfg.expert_mode)),
               item("thinking", "Show thinking", onoff(cfg.show_thinking)),
               item("details", "Show tool details (diffs, output)", onoff(cfg.show_details)),
               item("followup", "Follow-up messages", cfg.followup == "steer" ? "steer" : "queue"),
               item("language", "Language the agent answers in", cfg.language.empty() ? "auto" : cfg.language),
               item("perf", "Performance overlay", onoff(cfg.perf_overlay)),
               item("renderer", "Drawing", cfg.renderer == "cpu" ? "CPU (framebuffer)" : "GPU (SDL2)"),
               item("theme", "Theme", theme_label(th_->name)),
               item("font", "Text size", pct),
               item("keyboard", "Keyboard", cfg.keyboard == "nintendo" ? "Nintendo" : "built-in"),
               item("models", "Model", model_label(model_ref_)),
               item("connect", "Providers & API keys", ""),
               item("server", "Phone & PC (Web UI, QR code)", srv),
               item("ftp", "FTP server (SD card)", ftp::shared().running() ? ftp::shared().url() : "off"),
               item("mtp", "MTP over USB (SD card)", mtp::running() ? mtp::status() : "off"),
               item("mcp", "MCP servers", mcp_detail),
               item("console", "Console control (screen, controller, game memory)", console_detail),
               item("homebrew", "Homebrew", "every .nro on the SD card"),
               h2,
               item("update", "Updates", updater::state() == updater::State::UpdateAvailable ? updater::latest().version + " is out"
                                         : updater::state() == updater::State::Ready ? "ready to install" : ""),
               item("help", "Help & controls", "-"),
               item("report", "Report for help", "logs and crash reports in one zip"),
               item("about", "Data folder", eng_.data_dir()),
               item("exit", "Exit OpenCodeNX", "")};
    l.items[1].has_color = true;
    l.items[1].color = cfg.auto_approve ? th_->warning : th_->border;
    l.items[2].has_color = true;
    l.items[2].color = cfg.expert_mode ? th_->error : th_->border;
    l.on_pick = [this](const ListItem& it) {
        auto& c = eng_.config();
        const std::string& id = it.id;
        if (id == "auto") {
            c.auto_approve = !c.auto_approve;
            save_state();
        } else if (id == "expert") {
            c.expert_mode = !c.expert_mode;
            save_state();
            toast(c.expert_mode ? "Expert mode on: with auto-approve, system data is written without asking (still backed up)"
                                : "Expert mode off: system data always asks",
                  c.expert_mode ? th_->error : th_->success);
        } else if (id == "thinking") {
            c.show_thinking = !c.show_thinking;
            layout_gen_++;
            save_state();
        } else if (id == "details") {
            c.show_details = !c.show_details;
            layout_gen_++;
            save_state();
        } else if (id == "followup") {
            // Queue: a message sent while the agent works waits for the turn
            // to end. Steer: it joins the turn between two steps.
            c.followup = c.followup == "steer" ? "queue" : "steer";
            save_state();
            toast(c.followup == "steer" ? "Steer: a message sent while the agent works is read between two steps"
                                        : "Queue: a message sent while the agent works waits until it's done",
                  th_->info);
        } else if (id == "language") {
            open_languages();
            return;
        } else if (id == "perf") {
            c.perf_overlay = !c.perf_overlay;
            save_state();
        } else if (id == "renderer") {
            // Read at start: SDL2's window and the framebuffer can't share the screen.
            c.renderer = c.renderer == "cpu" ? "gpu" : "cpu";
            save_state();
            toast(std::string(c.renderer == "cpu" ? "CPU drawing" : "GPU drawing") + " starts the next time OpenCodeNX opens",
                  th_->info);
        } else if (id == "theme") {
            open_themes();
            return;
        } else if (id == "font") {
            const double steps[] = {0.8, 0.9, 1.0, 1.1, 1.25, 1.4};
            size_t k = 0;
            for (size_t i = 0; i < 6; i++)
                if (std::fabs(steps[i] - c.font_scale) < 0.01) k = (i + 1) % 6;
            c.font_scale = steps[k];
            apply_font_scale();
            save_state();
        } else if (id == "keyboard") {
            open_keyboard_settings();
            return;
        } else if (id == "models") {
            open_models();
            return;
        } else if (id == "connect") {
            open_connect();
            return;
        } else if (id == "server") {
            open_phone();
            return;
        } else if (id == "ftp") {
            open_ftp();
            return;
        } else if (id == "mtp") {
            open_mtp();
            return;
        } else if (id == "mcp") {
            open_mcp();
            return;
        } else if (id == "console") {
            open_console_control();
            return;
        } else if (id == "homebrew") {
            open_homebrew();
            return;
        } else if (id == "update") {
            open_update();
            return;
        } else if (id == "report") {
            open_report(true);
            return;
        } else if (id == "help") {
            modals_.pop_back();
            open_help();
            return;
        } else if (id == "about") {
            return;
        } else if (id == "exit") {
            quit_ = true;
            return;
        }
        open_settings();   // refresh the values in place
    };
    push_list(std::move(l));
}

void App::apply_font_scale() {
    int px = (int)std::lround(base_px_ * eng_.config().font_scale);
    g_.set_size(std::clamp(px, 10, 48));
    cache_.clear();
    layout_gen_++;
}

void App::set_theme(const std::string& name) {
    th_ = &theme_by_name(name);
    eng_.config().theme = th_->name;
    save_state();
    cache_.clear();
    layout_gen_++;
}

void App::open_themes() {
    ListModal l;
    l.title = "Themes";
    l.tag = "themes";
    for (const auto& t : themes()) {
        ListItem it;
        it.id = t.name;
        it.label = theme_label(t.name);
        it.has_color = true;
        it.color = t.primary;
        if (t.name == std::string(th_->name)) {
            it.detail = "current";
            l.sel = (int)l.items.size();
        }
        l.items.push_back(it);
    }
    l.on_pick = [this](const ListItem& it) {
        set_theme(it.id);
        // Refresh the menu underneath so it shows the new name.
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "settings") open_settings();
    };
    push_list(std::move(l));
}

// The language the agent answers in (the WebUI's Settings › General too).
void App::open_languages() {
    static const char* kLangs[] = {"English", "French", "German", "Spanish", "Italian", "Portuguese", "Brazilian Portuguese",
                                   "Dutch", "Polish", "Czech", "Swedish", "Danish", "Norwegian", "Finnish", "Greek", "Turkish",
                                   "Russian", "Ukrainian", "Arabic", "Hebrew", "Hindi", "Indonesian", "Vietnamese", "Thai",
                                   "Japanese", "Korean", "Simplified Chinese", "Traditional Chinese"};
    ListModal l;
    l.title = "Language the agent answers in";
    l.tag = "languages";
    const std::string& cur = eng_.config().language;
    ListItem a;
    a.id = "";
    a.label = "Auto";
    a.detail = "the one you write in";
    l.items.push_back(a);
    for (const char* n : kLangs) {
        ListItem it;
        it.id = n;
        it.label = n;
        if (cur == n) {
            it.detail = "current";
            l.sel = (int)l.items.size();
        }
        l.items.push_back(it);
    }
    if (cur.empty()) l.sel = 0;
    l.on_pick = [this](const ListItem& it) {
        eng_.config().language = it.id;
        save_state();
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "settings") open_settings();
    };
    push_list(std::move(l));
}

void App::open_connect(const std::string& provider, const std::string& then_model) {
    auto& cfg = eng_.config();
    auto ask_key = [this](const std::string& pid, const std::string& model) {
        const ProviderInfo* p = eng_.config().provider(pid);
        if (!p) {
            toast("Unknown provider " + pid, th_->error);
            return;
        }
        std::string title = "API key for " + p->name + (p->key_url.empty() ? "" : " (" + p->key_url + ")");
        ask_text(title, "", false, [this, pid, model](const std::string& t) {
            std::string key = trim(t);
            if (key.empty()) return;
            auto& c = eng_.config();
            std::string err;
            if (!c.set_api_key(pid, key, &err)) {
                toast("Could not save the key: " + err, th_->error);
                return;
            }
            const ProviderInfo* pp = c.provider(pid);
            toast("Connected " + (pp ? pp->name : pid), th_->success);
            if (!model.empty()) pick_model(model);
            else {
                // Use this provider when the current model has no key.
                const ProviderInfo* cur = nullptr;
                ModelInfo m;
                bool ok = c.resolve_model(model_ref_, cur, m) && cur->usable(m);
                if (!ok && pp && !pp->models.empty()) pick_model(pid + "/" + pp->models[0].id);
            }
            layout_gen_++;
            if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "connect") open_connect();
        }, true);
    };
    auto choose = [this, ask_key](const std::string& pid, const std::string& model) {
        const ProviderInfo* p = eng_.config().provider(pid);
        if (!p) {
            toast("Unknown provider " + pid, th_->error);
            return;
        }
        if (!p->claude_login) {
            ask_key(pid, model);
            return;
        }
        // Anthropic: log in with a claude.ai account (Pro/Max) or enter a key.
        ListModal l;
        l.title = p->name;
        l.tag = "claude_choice";
        ListItem cl;
        cl.id = "claude";
        cl.label = "Log in with claude.ai";
        cl.detail = "Uses your Claude Pro/Max subscription, no API key";
        cl.has_color = true;
        cl.color = th_->success;
        l.items.push_back(cl);
        if (server_) {
            ListItem ph;
            ph.id = "phone";
            ph.label = "Send the key from your phone";
            ph.detail = "scan a QR code";
            l.items.push_back(ph);
        }
        ListItem k;
        k.id = "key";
        k.label = "Enter an API key";
        k.detail = p->key_url.empty() ? "" : p->key_url;
        l.items.push_back(k);
        l.on_pick = [this, pid, model, ask_key](const ListItem& it) {
            if (it.id == "key") ask_key(pid, model);
            else if (it.id == "phone") open_phone_connect(pid, false);
            else start_claude_login(pid);
        };
        push_list(std::move(l));
    };
    if (!provider.empty()) {
        choose(provider, then_model);
        return;
    }
    ListModal l;
    l.title = "Providers & API keys";
    l.tag = "connect";
    auto row = [&](const ProviderInfo& p) {
        ListItem it;
        it.id = p.id;
        it.label = p.name;
        it.detail = !p.supported() ? "not on the console yet"
                    : !p.needs_key ? "no key needed"
                    : p.has_oauth() ? "connected (claude.ai login)"
                    : p.has_key() ? "connected"
                    : p.keyless ? "free models work now; add a key for the rest"
                    : (p.claude_login ? "add a key or log in with claude.ai" : "add a key");
        it.has_color = true;
        it.color = !p.supported() ? th_->element : !p.needs_key || p.has_key() ? th_->success : th_->border;
        l.items.push_back(it);
    };
    auto header = [&](const std::string& t) {
        ListItem h;
        h.header = true;
        h.label = t;
        l.items.push_back(h);
    };
    header("Popular");
    for (const auto& p : cfg.providers)
        if (p.preset) row(p);
    std::vector<const ProviderInfo*> rest;
    for (const auto& p : cfg.providers)
        if (!p.preset) rest.push_back(&p);
    std::stable_sort(rest.begin(), rest.end(), [](const ProviderInfo* a, const ProviderInfo* b) {
        if (a->supported() != b->supported()) return a->supported();
        return to_lower(a->name) < to_lower(b->name);
    });
    if (!rest.empty()) header("All providers (models.dev)");
    for (const auto* p : rest) row(*p);
    l.close_on_pick = false;
    l.on_pick = [this, choose, ask_key](const ListItem& it) {
        const ProviderInfo* p = eng_.config().provider(it.id);
        if (!p) {
            toast("Unknown provider " + it.id, th_->error);
            return;
        }
        if (!p->supported()) {
            toast(p->name + " uses its own API, which OpenCodeNX can't speak on the console yet", th_->warning);
            return;
        }
        if (p->claude_login) {
            choose(it.id, "");
            return;
        }
        if (!server_) {
            ask_key(it.id, "");
            return;
        }
        // How to connect: from the phone (nothing to type here) or typed.
        ListModal how;
        how.title = "Connect " + p->name;
        std::string pid = p->id;
        auto add = [&](const std::string& id, const std::string& label, const std::string& detail) {
            ListItem x;
            x.id = id;
            x.label = label;
            x.detail = detail;
            how.items.push_back(x);
        };
        if (pid == "openrouter") add("signin", "Sign in with OpenRouter on your phone", "no key to copy");
        add("phone", "Send the key from your phone", "scan a QR code");
        add("type", "Type the key here", "");
        if (!p->key_url.empty()) {
            ListItem n;
            n.note = true;
            n.label = "Keys:";
            n.detail = p->key_url;
            how.items.push_back(n);
        }
        how.on_pick = [this, pid, ask_key](const ListItem& x) {
            if (x.id == "type") ask_key(pid, "");
            else open_phone_connect(pid, x.id == "signin");
        };
        push_list(std::move(how));
    };
    l.x_label = "Remove key";
    l.on_x = [this](const ListItem& it) {
        std::string id = it.id;
        confirm("Remove the credential?", "The saved credential (API key or claude.ai login) for **" + it.label +
                "** will be deleted from auth.json.", [this, id] {
            eng_.config().remove_api_key(id);
            open_connect();
        });
    };
    push_list(std::move(l));
}

void App::start_claude_login(const std::string& pid) {
    if (claude_busy_) {
        toast("A claude.ai login is already in progress", th_->info);
        return;
    }
    const ProviderInfo* p = eng_.config().provider(pid);
    if (!p || !p->claude_login) {
        toast("This provider does not offer a claude.ai login", th_->error);
        return;
    }
    if (server_ && !server_->running()) {
        std::string err;
        if (!server_->start(eng_.config().server_port, eng_.config().server_password, &err)) {
            toast("Web UI: " + err, th_->error);
            return;
        }
    }
    std::string name = p->name;
    // The QR path needs no typing: the phone opens the authorize link and
    // pastes the code there, which is what actually avoids the code expiring
    // or being mistyped (the usual causes of "invalid_grant").
    ListModal l;
    l.title = "Log in with claude.ai";
    l.tag = "claude-login";
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    l.items = {note("1. Scan the code with your phone's camera."),
               note("2. On the phone, tap the link and sign in with your"),
               note("Claude account (Pro or Max)."),
               note("3. Copy the code the browser shows and paste it on the"),
               note("phone. Nothing to type on the Switch.")};
    if (server_ && server_->running()) l.items.push_back(note("Or open", server_->url()));
    ListItem paste;
    paste.id = "paste";
    paste.label = "I typed the link: paste the code here";
    l.items.push_back(paste);
    std::string extra = "connect=" + pid + "&claude=1";
    l.qr = [this, extra] { return server_ && server_->running() ? server_->pair_url(extra) : std::string(); };
    l.qr_caption = "Scan with your phone";
    l.on_pick = [this, pid](const ListItem& it) {
        if (it.id != "paste") return;
        // Fallback for a phone that cannot scan: the typed-link path.
        claude::LoginStart start = claude::begin_login();
        std::string body = "1. On a phone or PC, open:\n\n**" + start.url + "**\n\n"
            "2. Sign in with your Claude account (Pro or Max).\n"
            "3. The browser shows an authentication code. Paste it here — codes expire within about a minute, so be quick.";
        confirm("Log in with claude.ai (typed link)", body, [this, pid, start] {
            ask_text("Paste the code or address", "", false, [this, pid, start](const std::string& t) {
                std::string pasted = trim(t);
                if (pasted.empty()) return;
                claude_busy_ = true;
                toast("Logging in with claude.ai…", th_->info);
                platform::spawn_thread([this, pid, start, pasted] {
                    claude::Tokens tok;
                    std::string err;
                    bool ok = claude::complete_login(start, pasted, tok, &err);
                    if (ok) {
                        std::string serr;
                        ok = eng_.config().set_oauth(pid, tok.access, tok.refresh, tok.expires_at, &serr);
                        if (!ok) err = serr;
                    }
                    claude_busy_ = false;
                    const ProviderInfo* pp = eng_.config().provider(pid);
                    if (ok) {
                        toast("Connected " + (pp ? pp->name : pid) + " with your claude.ai account", th_->success);
                        layout_gen_++;
                    } else {
                        toast("claude.ai login failed: " + err, th_->error);
                    }
                });
            }, false);
        });
    };
    // The phone posts the code to the server: watch for the login to land.
    l.tick = [this, pid, name] {
        const ProviderInfo* cur = eng_.config().provider(pid);
        if (!cur || !cur->has_oauth()) return;
        if (!modals_.empty() && modals_.back().list.tag == "claude-login") modals_.pop_back();
        toast("Connected " + name + " with your claude.ai account", th_->success);
        const ProviderInfo* mp = nullptr;
        ModelInfo m;
        bool ok = eng_.config().resolve_model(model_ref_, mp, m) && mp->usable(m);
        if (!ok && !cur->models.empty()) pick_model(pid + "/" + cur->models[0].id);
        layout_gen_++;
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "connect") open_connect();
    };
    push_list(std::move(l));
}

void App::open_commands() {
    ListModal l;
    l.title = "Commands";
    l.tag = "commands";
    for (const auto& c : eng_.commands()) {
        ListItem it;
        it.id = c.name;
        it.label = "/" + c.name;
        it.detail = shorten(c.description, 60);
        l.items.push_back(it);
    }
    if (l.items.empty()) {
        toast("No commands. Add Markdown files to " + eng_.data_dir() + "/commands", th_->info);
        return;
    }
    l.on_pick = [this](const ListItem& it) {
        std::string name = it.id;
        std::string tpl;
        for (const auto& c : eng_.commands())
            if (c.name == name) tpl = c.template_text;
        auto run = [this, name](const std::string& args) {
            ensure_session();
            std::string err;
            if (!eng_.run_command(sid_, name, args, &err)) toast(err, th_->error);
            follow_ = true;
        };
        if (contains(tpl, "$ARGUMENTS") || contains(tpl, "$1"))
            ask_text("/" + name + " arguments", "", false, run);
        else
            run("");
    };
    push_list(std::move(l));
}

static std::string ago(int64_t ms) {
    int64_t s = std::max<int64_t>(0, (now_ms() - ms) / 1000);
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + " min ago";
    if (s < 86400) return std::to_string(s / 3600) + " h ago";
    return std::to_string(s / 86400) + " days ago";
}

void App::open_ftp() {
    auto& cfg = eng_.config();
    auto& srv = ftp::shared();
    bool on = srv.running();
    ListModal l;
    l.title = "FTP server";
    l.tag = "ftp";
    l.close_on_pick = false;
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    l.items.push_back(item("toggle", "FTP server", on ? "on" : "off"));
    l.items.back().has_color = true;
    l.items.back().color = on ? th_->success : th_->border;
    if (on) {
        l.items.push_back(note("Address", srv.url()));
        int n = srv.clients();
        l.items.push_back(note("Connected", n == 0 ? "nobody yet" : std::to_string(n) + (n == 1 ? " client" : " clients")));
    }
    l.items.push_back(item("port", "Port", std::to_string(cfg.ftp_port)));
    l.items.push_back(item("user", "User name", cfg.ftp_user.empty() ? "any" : cfg.ftp_user));
    l.items.push_back(item("password", "Password", cfg.ftp_password.empty() ? "none" : "set"));
    l.items.back().has_color = true;
    l.items.back().color = cfg.ftp_password.empty() ? th_->warning : th_->success;
    l.items.push_back(note("FileZilla, WinSCP, Windows Explorer or Finder: type the address to open the SD card."));
    l.items.push_back(note(cfg.ftp_password.empty() ? "Without a password, anyone on this network can change the SD card."
                                                    : "Plain FTP: use it on a network you trust."));
    l.on_pick = [this](const ListItem& it) {
        auto& c = eng_.config();
        auto& srv = ftp::shared();
        auto restart = [this, &c, &srv] {
            if (!srv.running()) return;
            srv.stop();
            start_ftp();
        };
        if (it.id == "toggle") {
            if (srv.running()) {
                srv.stop();
                c.ftp_enabled = false;
            } else {
                c.ftp_enabled = true;
                start_ftp();
            }
            save_state();
        } else if (it.id == "port") {
            ask_text("FTP port (1-65535)", std::to_string(c.ftp_port), false, [this, restart](const std::string& t) {
                int p = atoi(trim(t).c_str());
                if (p < 1 || p > 65535) {
                    toast("A port is a number from 1 to 65535", th_->error);
                    return;
                }
                eng_.config().ftp_port = p;
                save_state();
                restart();
                open_ftp();
            });
            return;
        } else if (it.id == "user") {
            ask_text("FTP user name (empty: any)", c.ftp_user, false, [this, restart](const std::string& t) {
                eng_.config().ftp_user = trim(t);
                save_state();
                restart();
                open_ftp();
            });
            return;
        } else if (it.id == "password") {
            ask_text("FTP password (empty: none)", "", false, [this, restart](const std::string& t) {
                eng_.config().ftp_password = t;
                save_state();
                restart();
                open_ftp();
            }, true);
            return;
        }
        open_ftp();   // refresh the values in place
    };
    push_list(std::move(l));
}

bool App::start_ftp() {
    auto& c = eng_.config();
    ftp::Options o;
    o.port = c.ftp_port;
    o.user = c.ftp_user;
    o.password = c.ftp_password;
    std::string err;
    if (!ftp::shared().start(o, &err)) {
        toast("FTP: " + err, th_->error);
        return false;
    }
    return true;
}

void App::open_mtp() {
    bool on = mtp::running();
    ListModal l;
    l.title = "MTP over USB";
    l.tag = "mtp";
    l.close_on_pick = false;
    ListItem t;
    t.id = "toggle";
    t.label = "MTP over USB";
    t.detail = on ? "on" : "off";
    t.has_color = true;
    t.color = on ? th_->success : th_->border;
    l.items.push_back(t);
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    if (on) l.items.push_back(note("Status", mtp::status()));
    if (!mtp::supported()) l.items.push_back(note("This works on the console, with its USB-C port."));
    l.items.push_back(note("Connect the console to a PC with a USB-C cable: the SD card shows up as \"Nintendo Switch\"."));
    l.items.push_back(note("Windows and Linux open it like a phone; on a Mac use OpenMTP or Android File Transfer."));
    l.items.push_back(note("Docked, the USB-C port goes to the dock: use it in handheld mode."));
    l.on_pick = [this](const ListItem& it) {
        auto& c = eng_.config();
        if (it.id == "toggle") {
            if (mtp::running()) {
                mtp::stop();
                c.mtp_enabled = false;
            } else {
                std::string err;
                if (mtp::start(&err)) c.mtp_enabled = true;
                else toast("MTP: " + err, th_->error);
            }
            save_state();
        }
        open_mtp();   // refresh the values in place
    };
    push_list(std::move(l));
}

void App::open_phone() {
    if (!server_) {
        toast("The Web UI is not available in this build", th_->warning);
        return;
    }
    auto& cfg = eng_.config();
    bool on = server_->running();
    ListModal l;
    l.title = "Phone & PC";
    l.tag = "phone";
    l.close_on_pick = false;
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    l.items.push_back(item("server", "Web UI server", on ? "on" : "off"));
    l.items.back().has_color = true;
    l.items.back().color = on ? th_->success : th_->border;
    if (on) {
        l.items.push_back(note("Address", server_->url()));
        l.items.push_back(item("pairing", "Sign in by scanning the QR code", cfg.server_pairing ? "on" : "off (open to the network)"));
        l.items.back().has_color = true;
        l.items.back().color = cfg.server_pairing ? th_->success : th_->warning;
        // A PC pairs with the code even when browsers need no sign-in.
        l.items.push_back(note(server_->auth_required() ? "Code to type instead" : "Code for a PC", server_->pairing_code()));
        l.items.push_back(item("renew", "New code", "the old one stops working"));
        if (platform::is_switch()) {
            l.items.push_back(item("chat-closed", "Chat with OpenCodeNX closed", cfg.chat_when_closed ? "on" : "off"));
            l.items.back().has_color = true;
            l.items.back().color = cfg.chat_when_closed ? th_->success : th_->border;
        }
        if (!cfg.server_password.empty()) l.items.push_back(note("A password is set (server.password); it works too"));
        auto devs = server_->devices();
        ListItem hd;
        hd.header = true;
        hd.label = "Paired devices";
        l.items.push_back(hd);
        if (devs.empty()) l.items.push_back(note("None yet: scan the code with a phone's camera"));
        for (const auto& d : devs) l.items.push_back(item("dev:" + d.id, d.name, "seen " + ago(d.last_seen)));
        ListItem hp;
        hp.header = true;
        hp.label = "Paired PCs";
        l.items.push_back(hp);
        auto pcs = runner::hub().list();
        if (pcs.empty()) l.items.push_back(note("None yet. On a PC with OpenCodeNX:", "opencodenx runner " + server_->pairing_code()));
        for (const auto& p : pcs) l.items.push_back(item("pc:" + p.id, p.name, p.connected ? "connected · " + p.os : "seen " + ago(p.last_seen)));
        l.qr = [this] { return server_ && server_->running() ? server_->pair_url() : std::string(); };
        l.qr_caption = "Scan with your phone";
    }
    l.on_pick = [this](const ListItem& it) {
        auto& c = eng_.config();
        if (it.id == "server") {
            if (server_->running()) server_->stop();
            else {
                std::string err;
                if (!server_->start(c.server_port, c.server_password, &err)) toast("Web UI: " + err, th_->error);
            }
        } else if (it.id == "pairing") {
            if (c.server_pairing) {
                confirm("Open the Web UI to everyone?",
                        "Without sign-in, **anyone on this network** can use the agent, which can change files on the console.",
                        [this] {
                            eng_.config().server_pairing = false;
                            save_state();
                            open_phone();
                        });
                return;
            }
            c.server_pairing = true;
            save_state();
        } else if (it.id == "renew") {
            server_->renew_pairing_code();
        } else if (it.id == "chat-closed") {
            c.chat_when_closed = !c.chat_when_closed;
            save_state();
            toast(c.chat_when_closed ? "The WebUI keeps chatting while OpenCodeNX is closed"
                                     : "With OpenCodeNX closed, the WebUI shows the console page", th_->success);
        } else if (starts_with(it.id, "dev:")) {
            std::string id = it.id.substr(4);
            confirm("Remove " + it.label + "?", "That browser will have to scan the QR code again.", [this, id] {
                server_->remove_device(id);
                open_phone();
            });
            return;
        } else if (starts_with(it.id, "pc:")) {
            std::string id = it.id.substr(3);
            confirm("Remove " + it.label + "?", "The agent stops running commands there; the PC has to be paired again.", [this, id] {
                runner::hub().remove(id);
                open_phone();
            });
            return;
        }
        open_phone();
    };
    l.x_label = "Remove";
    l.on_x = [this](const ListItem& it) {
        if (starts_with(it.id, "dev:")) server_->remove_device(it.id.substr(4));
        else if (starts_with(it.id, "pc:")) runner::hub().remove(it.id.substr(3));
        else return;
        open_phone();
    };
    push_list(std::move(l));
}

// Console control: ocnxd, the sysmodule the console tool talks to.
void App::open_console_control(bool refresh) {
    // The state is read off the UI thread: a sysmodule that doesn't answer
    // takes seconds to say so. The list comes back when it is read.
    if (refresh && !console_reading_.exchange(true)) {
        int gen = console_gen_;
        platform::spawn_thread([this, gen] {
            Json st = console::state(eng_);
            {
                std::lock_guard<std::mutex> g(console_mu_);
                console_st_ = st;
                console_have_ = true;
            }
            console_reading_ = false;
            if (console_gen_ == gen) console_gen_++;
            dirty_ = true;
        });
    }
    Json st;
    bool have;
    {
        std::lock_guard<std::mutex> g(console_mu_);
        st = console_st_;
        have = console_have_;
    }
    ListModal l;
    l.title = "Console control";
    l.tag = "console";
    l.close_on_pick = false;
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto colored = [](ListItem it, uint32_t c) {
        it.has_color = true;
        it.color = c;
        return it;
    };
    bool on = st["enabled"].boolean() && st["boot"].boolean();
    bool running = st["running"].boolean();
    std::string problem = st["problem"].str();
    std::string state = console_busy_ ? "working…" : !have ? "checking…" : !on ? "off" : running ? "on" : problem.empty() ? "starting" : "not answering";
    l.items.push_back(colored(item("on", "Console control", state), !have || console_busy_ ? th_->border : !on ? th_->border : running ? th_->success : th_->error));
    l.items.push_back(item("lan", "Also from the local network", st["lan"].boolean() ? "on" : "off"));
    if (on) {
        l.items.push_back(item("token", "Token for a PC", st["token"].str()));
        if (st["lan"].boolean())
            l.items.push_back(item("addr", "Address", platform::local_ip() + ":" + std::to_string((int)st["port"].integer(console::kPort))));
    }
    if (have && on) {
        std::string b = st["build"].str();
        l.items.push_back(item("sysmodule", "Sysmodule", running ? (b.empty() ? "running" : "build " + b) : "not answering"));
        if (!running && !console_busy_) l.items.push_back(item("restart", "Restart the sysmodule", ""));
        l.items.push_back(item("overlay", "In-game overlay", st["overlay_loader"].boolean() ? "in the Tesla or Ultrahand menu" : "needs nx-ovlloader"));
    }
    ListItem warn;
    warn.note = true;
    warn.label = "Online games can get the console banned";
    l.items.push_back(warn);
    int gen = console_gen_;
    l.tick = [this, gen] {
        if (console_gen_ != gen && !modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "console")
            open_console_control(false);
    };
    l.on_pick = [this, on, st, problem](const ListItem& it) {
        if (it.id == "token") {
            toast("Token: " + st["token"].str(), th_->info);
            return;
        }
        if (it.id == "sysmodule") {
            toast(st["running"].boolean() ? "Sysmodule " + st["build"].str() + ", this app " + st["app_build"].str()
                                          : problem.empty() ? std::string("The sysmodule isn't answering yet") : problem,
                  st["running"].boolean() ? th_->info : th_->error);
            return;
        }
        if (it.id == "overlay") {
            toast(st["overlay_loader"].boolean() ? "In a game, the overlay menu has OpenCodeNX: the agent, cheats and macros"
                                                 : "The overlay is in /switch/.overlays: it needs nx-ovlloader with Tesla or Ultrahand",
                  th_->info);
            return;
        }
        if (it.id == "restart" && !console_busy_) {
            console_busy_ = true;
            console_gen_++;
            platform::spawn_thread([this] {
                std::string err;
                if (console::restart(eng_, err)) toast("The sysmodule is running", th_->success);
                else toast("The sysmodule " + err, th_->error);
                Json now = console::state(eng_);
                {
                    std::lock_guard<std::mutex> g(console_mu_);
                    console_st_ = now;
                    console_have_ = true;
                }
                console_busy_ = false;
                console_gen_++;
                dirty_ = true;
            });
            return;
        }
        if ((it.id != "on" && it.id != "lan") || console_busy_) return;
        bool enable = it.id == "on" ? !on : on;
        bool lan = it.id == "lan" ? !st["lan"].boolean() : st["lan"].boolean();
        if (it.id == "lan" && !on) {
            // Only the setting; it applies when console control is turned on.
            Json c = Json::object();
            std::string text;
            if (vfs::read_file(eng_.data_dir() + "/console-control.json", text)) Json::parse(text, c);
            c["lan"] = lan;
            if (!c.has("enabled")) c["enabled"] = false;
            vfs::write_file(eng_.data_dir() + "/console-control.json", c.dump(2) + "\n");
            console_gen_++;
            return;
        }
        console_busy_ = true;
        console_gen_++;
        platform::spawn_thread([this, enable, lan] {
            std::string err;
            bool ok = enable ? console::enable(eng_, lan, err) : console::disable(eng_, err);
            if (!ok) toast(err, th_->error);
            else toast(enable ? "Console control is on" : "Console control is off", th_->success);
            Json now = console::state(eng_);
            {
                std::lock_guard<std::mutex> g(console_mu_);
                console_st_ = now;
                console_have_ = true;
            }
            console_busy_ = false;
            console_gen_++;
            dirty_ = true;
        });
    };
    push_list(std::move(l));
}

void App::open_tasks() {
    ListModal l;
    l.title = "Tasks";
    l.tag = "tasks";
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto dur = [](int64_t ms) {
        int64_t s = std::max<int64_t>(0, ms / 1000);
        return s < 60 ? std::to_string(s) + "s" : s < 3600 ? std::to_string(s / 60) + "m " + std::to_string(s % 60) + "s"
                                                           : std::to_string(s / 3600) + "h " + std::to_string(s / 60 % 60) + "m";
    };
    auto list = eng_.tasks();
    std::string here = sid_.empty() ? std::string() : eng_.root_session(sid_);
    // This session's first.
    std::stable_sort(list.begin(), list.end(), [&](const Engine::BgTask& a, const Engine::BgTask& b) {
        return (a.session_id == here) > (b.session_id == here);
    });
    int64_t now = now_ms();
    if (list.empty()) {
        l.items.push_back(note("No background tasks yet"));
        l.items.push_back(note("Subagents and long commands the agent"));
        l.items.push_back(note("starts in the background show up here"));
    }
    for (const auto& t : list) {
        ListItem it;
        it.id = "task:" + t.id;
        it.label = t.description;
        std::string d = t.kind == "agent" ? "@" + t.agent : "shell";
        d += t.status == "running" ? " · running" : t.status == "completed" ? " · done" : t.status == "failed" ? " · failed" : " · stopped";
        d += " · " + dur((t.ended ? t.ended : now) - t.started);
        if (t.kind == "shell" && t.status != "running") d += " · exit " + std::to_string(t.exit_code);
        if (t.session_id != here) {
            std::string title;
            eng_.with_session(t.session_id, [&](const SessionInfo& si) { title = si.title; });
            d += " · " + shorten(title.empty() ? std::string("Untitled") : title, 30);
        }
        it.detail = d;
        it.has_color = true;
        it.color = t.status == "running" ? th_->primary : t.status == "completed" ? th_->success : t.status == "failed" ? th_->error : th_->border;
        l.items.push_back(it);
    }
    if (!list.empty()) l.items.push_back(note("A opens a subagent's session or a command's output"));
    l.on_pick = [this](const ListItem& it) {
        if (!starts_with(it.id, "task:")) return;
        Engine::BgTask t;
        if (!eng_.task(it.id.substr(5), t)) return;
        if (t.kind == "agent") open_session(t.child_session);
        else open_file(t.log);
    };
    if (!list.empty()) l.x_label = "Stop";
    l.on_x = [this](const ListItem& it) {
        if (!starts_with(it.id, "task:")) return;
        if (eng_.cancel_task(it.id.substr(5))) toast("Stopping it…", th_->muted);
        else toast("It already ended", th_->muted);
        open_tasks();
    };
    tasks_drawn_ = frame_ms_;
    push_list(std::move(l));
}

void App::open_homebrew() {
    ListModal l;
    l.title = "Homebrew";
    l.tag = "homebrew";
    l.icons = true;
    // A changed .nro (built again, updated) gets its new icon.
    for (auto& [k, id] : icons_) g_.drop_image(id);
    icons_.clear();
    struct Row { ListItem it; std::string key; };
    std::vector<Row> rows;
    for (const auto& p : find_nros()) {
        NroInfo info;
        if (!read_nro_info(p, info)) continue;
        ListItem it;
        it.id = "nro:" + p;
        it.icon = p;
        it.label = info.name;
        std::string d = info.version.empty() ? "" : "v" + info.version;
        if (!info.author.empty()) d += (d.empty() ? "" : " · ") + info.author;
        it.detail = d + (d.empty() ? "" : " · ") + p;
        if (!nro_source_dir(p).empty()) it.badge = "made here";
        rows.push_back({it, to_lower(info.name)});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.key < b.key; });
    for (auto& r : rows) l.items.push_back(std::move(r.it));
    int n = (int)rows.size();
    ListItem note;
    note.note = true;
    note.label = n ? "A opens one: OpenCodeNX closes and the app starts" : "No .nro files in /switch yet";
    l.items.push_back(note);
    ListItem more;
    more.note = true;
    more.label = "Ask the agent for a new one: \"make me a homebrew app that…\"";
    l.items.push_back(more);
    l.on_pick = [this](const ListItem& it) {
        if (!starts_with(it.id, "nro:")) return;
        std::string path = it.id.substr(4), name = it.label;
        bool back = miniapp::carries_app(path);
        confirm("Open " + name + "?",
                "OpenCodeNX closes and " + name + " starts. " +
                    (back ? std::string("When it quits, you come back here.") : std::string("When it quits, the homebrew menu opens.")),
                [this, path] {
                    std::string err;
                    if (!miniapp::launch(path, &err)) toast("Cannot open it: " + err, th_->error);
                });
    };
    push_list(std::move(l));
}

void App::open_mcp() {
    ListModal l;
    l.title = "MCP servers";
    l.tag = "mcp";
    l.close_on_pick = false;
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto servers = eng_.mcp().status();
    if (servers.empty()) l.items.push_back(note("None yet"));
    for (const auto& st : servers) {
        ListItem it;
        it.id = "mcp:" + st.name;
        it.label = st.name;
        it.has_color = true;
        if (st.status == "connected") {
            it.detail = st.tools == 1 ? "1 tool" : std::to_string(st.tools) + " tools";
            it.color = th_->success;
        } else if (st.status == "failed") {
            it.detail = "failed: " + shorten(st.error, 60);
            it.color = th_->error;
        } else if (st.status == "connecting") {
            it.detail = "connecting";
            it.color = th_->warning;
        } else {
            it.detail = st.status == "disabled" ? "off" : st.status;
            it.color = th_->border;
        }
        l.items.push_back(it);
    }
    l.items.push_back(note("A to turn one on or off, X to reconnect it"));
    l.items.push_back(note("Add servers in the Web UI (Settings, Extensions) or in opencodenx.json's \"mcp\" section, as in OpenCode"));
    l.on_pick = [this](const ListItem& it) {
        if (!starts_with(it.id, "mcp:")) return;
        std::string name = it.id.substr(4);
        mcp::Status st;
        if (!eng_.mcp().status(name, st)) return;
        bool off = st.status == "disabled" || st.status == "disconnected" || st.status == "failed";
        // A server of opencodenx.json is turned on or off there; one from
        // another file only until the app restarts.
        auto& c = eng_.config();
        Json file;
        Config::read_config_file(c.config_path(), file);
        const Json* mm = file.find("mcp");
        const Json* entry = mm ? mm->find(name) : nullptr;
        if (entry && entry->is_object() && (st.status == "disabled" || !off)) {
            Json e = *entry;
            e["enabled"] = st.status == "disabled";
            std::string err;
            if (!c.save_config_value("mcp." + name, e, &err)) toast("opencodenx.json: " + err, th_->error);
            else eng_.reload_mcp();
        } else if (off) {
            eng_.mcp().connect(name);
        } else {
            eng_.mcp().disconnect(name);
        }
        open_mcp();
    };
    l.x_label = "Reconnect";
    l.on_x = [this](const ListItem& it) {
        if (!starts_with(it.id, "mcp:")) return;
        eng_.mcp().connect(it.id.substr(4));
        open_mcp();
    };
    push_list(std::move(l));
}

void App::open_update() {
    using updater::State;
    State us = updater::state();
    updater::Release r = updater::latest();
    ListModal l;
    l.title = "Updates";
    l.tag = "update";
    l.close_on_pick = false;
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto item = [](const std::string& id, const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    l.items.push_back(note("This copy", std::string(updater::current_version()) + (updater::is_dev_build() ? " (development build)" : "")));
    switch (us) {
        case State::Idle:
        case State::NoUpdate:
        case State::Error:
            if (us == State::NoUpdate) l.items.push_back(note("Latest release", r.version + " · you have it"));
            if (us == State::Error) l.items.push_back(note("Could not check:", updater::error()));
            l.items.push_back(item("check", "Check for updates"));
            if (us == State::NoUpdate && updater::is_dev_build() && !r.url.empty())
                l.items.push_back(item("download", "Install " + r.version + " over this development build"));
            break;
        case State::Checking:
            l.items.push_back(note("Checking GitHub for a new release…"));
            break;
        case State::UpdateAvailable:
            l.items.push_back(note("New release", r.version + (r.size ? " · " + human_bytes(r.size) : "")));
            if (!updater::error().empty()) l.items.push_back(note("Last try:", updater::error()));
            l.items.push_back(item("download", r.url.empty() ? "Update now (the build is still being attached)" : "Update now"));
            break;
        case State::Downloading: {
            int pct = (int)(updater::progress() * 100);
            l.items.push_back(note("Downloading " + r.version, std::to_string(pct) + "%"));
            l.items.push_back(item("cancel", "Cancel"));
            break;
        }
        case State::Ready:
            l.items.push_back(note(r.version + " is downloaded and checked."));
            l.items.push_back(item("restart", "Restart now"));
            l.items.push_back(note("Or keep working: it installs when you close OpenCodeNX."));
            break;
    }
    // The test: the whole way an update goes, without installing it.
    updater::TestReport t = updater::test_report();
    if (t.running || t.done) {
        ListItem h;
        h.header = true;
        h.label = "Test the update";
        l.items.push_back(h);
        for (const auto& s : t.steps) l.items.push_back(note((s.ok ? "✓ " : "✗ ") + s.text));
        if (t.running) {
            l.items.push_back(note(t.progress > 0 ? "Downloading the test copy" : "Testing…", t.progress > 0 ? std::to_string((int)(t.progress * 100)) + "%" : ""));
            l.items.push_back(item("cancel", "Stop the test"));
        }
        else l.items.push_back(note(t.ok ? "All good: an update would download and install." : "An update would not go through: see the ✗ above."));
    }
    if (!t.running && us != State::Checking && us != State::Downloading)
        l.items.push_back(item("test", t.done ? "Test again" : "Test the update", "downloads the latest release and checks it; installs nothing"));
    if (!r.notes.empty() && (us == State::UpdateAvailable || us == State::Downloading || us == State::Ready)) {
        ListItem h;
        h.header = true;
        h.label = "What's new in v" + r.version;
        l.items.push_back(h);
        int cols = std::max(30, (std::min(940, w_ - 120) - 80) / std::max(1, g_.width("m")));
        for (std::string line : split(replace_all(r.notes, "\r", ""), '\n', true)) {
            line = trim(line);
            if (starts_with(line, "#")) line = trim(line.substr(line.find_first_not_of('#')));
            if (starts_with(line, "* ") || starts_with(line, "- ")) line = "▪ " + line.substr(2);
            line = replace_all(line, "**", "");
            while ((int)line.size() > cols) {
                size_t cut = line.rfind(' ', (size_t)cols);
                if (cut == std::string::npos || cut < 10) cut = (size_t)cols;
                l.items.push_back(note(line.substr(0, cut)));
                line = "  " + trim(line.substr(cut));
            }
            l.items.push_back(note(line.empty() ? " " : line));
        }
    }
    if (t.running)
        l.items.erase(std::remove_if(l.items.begin(), l.items.end(), [](const ListItem& it) { return it.id == "check" || it.id == "download"; }),
                      l.items.end());
    l.on_pick = [this](const ListItem& it) {
        if (it.id == "check") updater::start_check();
        else if (it.id == "test") updater::start_test();
        else if (it.id == "download") updater::start_download();
        else if (it.id == "cancel") updater::cancel();
        else if (it.id == "restart") {
            updater::request_restart();
            quit_ = true;
            return;
        }
        open_update();
    };
    // Follow the download live.
    State shown = us;
    int shown_pct = us == State::Downloading ? (int)(updater::progress() * 100) : -1;
    size_t shown_steps = t.steps.size();
    int shown_test = t.running ? (int)(t.progress * 100) : -1;
    bool shown_done = t.done;
    l.tick = [this, shown, shown_pct, shown_steps, shown_test, shown_done] {
        State now = updater::state();
        updater::TestReport t = updater::test_report();
        if (now != shown || (now == State::Downloading && (int)(updater::progress() * 100) != shown_pct) ||
            t.steps.size() != shown_steps || t.done != shown_done || (t.running && (int)(t.progress * 100) != shown_test))
            open_update();
    };
    push_list(std::move(l));
}

// The report for help (core/report.hpp): every log and the console's newest
// crash reports in one zip on the SD card, made on a thread, and a QR code
// that downloads it on a phone (a link the WebUI's server takes for 15
// minutes without signing in).
void App::open_report(bool make) {
    if (make && report_state_ != 1) {
        report_state_ = 1;
        platform::spawn_thread([this] {
            report::Result r = report::make(eng_, "the app");
            {
                std::lock_guard<std::mutex> g(report_mu_);
                report_error_ = r.ok ? "" : r.error;
                report_size_ = r.size;
                report_files_ = r.files.size();
                report_link_.clear();
            }
            report_state_ = 2;
        });
    }
    ListModal l;
    l.title = "Report for help";
    l.tag = "report";
    l.close_on_pick = false;
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    int state = report_state_;
    if (state == 1) {
        l.items.push_back(note("Making the report…"));
    } else {
        std::lock_guard<std::mutex> g(report_mu_);
        if (!report_error_.empty()) {
            l.items.push_back(note("It couldn't be made:", report_error_));
        } else {
            l.items.push_back(note("Saved", eng_.data_dir() + "/logs/report.zip"));
            l.items.push_back(note("In it", human_bytes(report_size_) + " · " + std::to_string(report_files_) + " files"));
            l.items.push_back(note("Every log, the console's newest crash reports and"));
            l.items.push_back(note("its versions. No API keys and no chats."));
            if (server_ && server_->running()) {
                if (report_link_.empty()) report_link_ = server_->report_link();
                std::string link = report_link_;
                l.qr = [link] { return link; };
                l.qr_caption = "Scan to download it";
                l.items.push_back(note("Or on a PC: the WebUI's Settings › About."));
            } else {
                l.items.push_back(note("Turn on Phone & PC to download it on a phone,"));
                l.items.push_back(note("or copy it off the SD card."));
            }
        }
        ListItem again;
        again.id = "again";
        again.label = "Make it again";
        l.items.push_back(again);
    }
    l.on_pick = [this](const ListItem& it) {
        if (it.id == "again") open_report(true);
    };
    l.tick = [this, state] {
        if (report_state_ != state) open_report(false);
    };
    push_list(std::move(l));
}

// A QR code that opens the provider's page in the WebUI on the phone. The
// key (or the OpenRouter sign-in) arrives here and the dialog closes.
void App::open_phone_connect(const std::string& provider, bool openrouter_signin) {
    if (!server_) return;
    const ProviderInfo* p = eng_.config().provider(provider);
    if (!p) return;
    if (!server_->running()) {
        std::string err;
        if (!server_->start(eng_.config().server_port, eng_.config().server_password, &err)) {
            toast("Web UI: " + err, th_->error);
            return;
        }
    }
    std::string pid = p->id, name = p->name;
    bool had = p->has_key() && !p->api_key.empty();
    std::string before = p->api_key;
    ListModal l;
    l.title = openrouter_signin ? "Sign in with OpenRouter" : "Connect " + name + " from your phone";
    l.tag = "phone-connect";
    auto note = [](const std::string& label, const std::string& detail = "") {
        ListItem it;
        it.note = true;
        it.label = label;
        it.detail = detail;
        return it;
    };
    if (openrouter_signin) {
        l.items = {note("1. Scan the code with your phone's camera."), note("2. Sign in to OpenRouter and approve OpenCodeNX."),
                   note("3. OpenCodeNX gets its own key; nothing to copy."),
                   note("Usage is paid with your OpenRouter credits.")};
    } else {
        l.items = {note("1. Scan the code with your phone's camera."),
                   note("2. Open the key page from there and create a key."),
                   note("3. Paste it and press Save: it arrives here.")};
        if (!p->key_url.empty()) l.items.push_back(note("Keys:", p->key_url));
    }
    l.items.push_back(note("Or open", server_->url()));
    std::string extra = openrouter_signin ? "signin=openrouter" : "connect=" + pid;
    l.qr = [this, extra] { return server_ && server_->running() ? server_->pair_url(extra) : std::string(); };
    l.qr_caption = "Scan with your phone";
    l.tick = [this, pid, name, had, before] {
        const ProviderInfo* cur = eng_.config().provider(pid);
        if (!cur || cur->api_key.empty() || (had && cur->api_key == before)) return;
        if (!modals_.empty() && modals_.back().list.tag == "phone-connect") modals_.pop_back();
        if (!modals_.empty() && modals_.back().list.title == "Connect " + name) modals_.pop_back();
        toast("Connected " + name, th_->success);
        // Use this provider when the current model has no key.
        const ProviderInfo* mp = nullptr;
        ModelInfo m;
        bool ok = eng_.config().resolve_model(model_ref_, mp, m) && mp->usable(m);
        if (!ok && !cur->models.empty()) pick_model(pid + "/" + cur->models[0].id);
        layout_gen_++;
        if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "connect") open_connect();
    };
    push_list(std::move(l));
}

void App::open_help() {
    Modal m;
    m.kind = Kind::Help;
    modals_.push_back(std::move(m));
}

void App::do_undo() {
    if (sid_.empty()) return;
    if (busy_) {
        toast("Stop the agent first (B twice)", th_->warning);
        return;
    }
    std::string err, text;
    if (eng_.undo(sid_, &err, &text)) {
        in_.set(text);
        toast("Undid the last message and its file changes", th_->success);
    } else
        toast(err.empty() ? "Nothing to undo" : err, th_->warning);
}

void App::do_redo() {
    if (sid_.empty()) return;
    std::string err;
    if (eng_.redo(sid_, &err)) {
        in_.clear();
        toast("Redone", th_->success);
    } else
        toast(err.empty() ? "Nothing to redo" : err, th_->warning);
}

void App::do_compact() {
    if (sid_.empty() || busy_) return;
    std::string sid = sid_;
    toast("Compacting…", th_->info);
    platform::spawn_thread([this, sid] {
        std::string err;
        if (eng_.compact(sid, &err)) toast("Session compacted", th_->success);
        else toast("Compaction failed: " + err, th_->error);
    });
}

void App::do_export() {
    if (sid_.empty()) return;
    std::string path, err;
    if (eng_.export_to_file(sid_, path, &err)) toast("Exported to " + path, th_->success);
    else toast("Export failed: " + err, th_->error);
}

void App::rename_session() {
    if (sid_.empty()) return;
    std::string sid = sid_;
    ask_text("Rename session", title_, false, [this, sid](const std::string& t) {
        if (!trim(t).empty()) eng_.rename_session(sid, trim(t));
    });
}

void App::open_keyboard_settings() {
    auto& c = eng_.config();
    ListModal l;
    l.title = "Keyboard";
    l.tag = "keyboard";
    l.close_on_pick = false;
    auto item = [](const std::string& id, const std::string& label, const std::string& detail) {
        ListItem it;
        it.id = id;
        it.label = label;
        it.detail = detail;
        return it;
    };
    auto onoff = [](bool b) { return std::string(b ? "on" : "off"); };
    auto pct = [](double v) { return std::to_string((int)std::lround(v * 100)) + "%"; };
    std::vector<std::string> errs;
    auto custom = kb::load_custom(eng_.data_dir() + "/keyboards", &errs);
    std::string names;
    for (const auto& id : c.kb_layouts)
        if (const kb::Layout* L = kb::find_layout(id, custom)) names += (names.empty() ? "" : ", ") + L->name;
    std::string place = c.kb_place == "floating" ? "floating (drag its bar, or ZL + right stick)"
                        : c.kb_place == "split"  ? "split, for thumbs"
                        : c.kb_place == "left"   ? "one-handed, left"
                        : c.kb_place == "right"  ? "one-handed, right"
                                                 : "docked at the bottom";
    ListItem note;
    note.note = true;
    note.label = "Your own layouts: JSON files in " + eng_.data_dir() + "/keyboards. Snippets: " + eng_.data_dir() +
                 "/snippets.json, typed as ;name";
    l.items = {item("kind", "Keyboard", c.keyboard == "nintendo" ? "Nintendo (system)" : "OpenCodeNX (built-in)"),
               item("layouts", "Layouts", shorten(names, 48)),
               item("place", "Position", place),
               item("size", "Key size", pct(c.kb_scale)),
               item("opacity", "Opacity", pct(c.kb_opacity)),
               item("code", "Code keys (Tab, Esc, Ctrl, arrows, brackets)", onoff(c.kb_code_row)),
               item("suggest", "Suggestions", onoff(c.kb_suggest)),
               item("dual", "Dual-stick typing (each stick picks a key, L and R type)", onoff(c.kb_dual)),
               item("rumble", "Rumble on each key", onoff(c.kb_rumble)),
               item("try", "Try it", ""),
               note,
               item("reload", "Reload layouts from the SD card",
                    std::to_string(custom.size()) + " found" + (errs.empty() ? "" : ", " + std::to_string(errs.size()) + " with errors"))};
    l.on_pick = [this](const ListItem& it) {
        auto& c = eng_.config();
        const std::string& id = it.id;
        if (id == "kind") {
            c.keyboard = c.keyboard == "nintendo" ? "builtin" : "nintendo";
            if (c.keyboard == "nintendo") osk_.hide();
        } else if (id == "layouts") {
            open_keyboard_layouts();
            return;
        } else if (id == "place") {
            const char* order[] = {"docked", "floating", "split", "left", "right"};
            size_t k = 0;
            for (size_t i = 0; i < 5; i++)
                if (c.kb_place == order[i]) k = (i + 1) % 5;
            c.kb_place = order[k];
        } else if (id == "size") {
            const double steps[] = {0.8, 0.9, 1.0, 1.1, 1.25};
            size_t k = 0;
            for (size_t i = 0; i < 5; i++)
                if (std::fabs(steps[i] - c.kb_scale) < 0.01) k = (i + 1) % 5;
            c.kb_scale = steps[k];
        } else if (id == "opacity") {
            c.kb_opacity = c.kb_opacity > 0.95 ? 0.85 : c.kb_opacity > 0.8 ? 0.7 : 1.0;
        } else if (id == "code") {
            c.kb_code_row = !c.kb_code_row;
        } else if (id == "suggest") {
            c.kb_suggest = !c.kb_suggest;
        } else if (id == "dual") {
            c.kb_dual = !c.kb_dual;
        } else if (id == "rumble") {
            c.kb_rumble = !c.kb_rumble;
            if (c.kb_rumble) platform::haptic_click();
        } else if (id == "try") {
            ask_text("Try the keyboard", "", true, [](const std::string&) {});
            return;
        } else if (id == "reload") {
            std::vector<std::string> errs;
            auto custom = kb::load_custom(eng_.data_dir() + "/keyboards", &errs);
            if (!errs.empty()) toast(errs[0], th_->warning);
            else toast(std::to_string(custom.size()) + " layout" + (custom.size() == 1 ? "" : "s") + " loaded", th_->success);
        }
        apply_osk_settings();
        save_state();
        open_keyboard_settings();   // refresh in place
    };
    push_list(std::move(l));
}

void App::open_keyboard_layouts() {
    auto& c = eng_.config();
    ListModal l;
    l.title = "Keyboard layouts";
    l.tag = "kb-layouts";
    l.close_on_pick = false;
    std::vector<std::string> errs;
    auto custom = kb::load_custom(eng_.data_dir() + "/keyboards", &errs);
    std::vector<const kb::Layout*> all;
    for (const auto& L : custom) all.push_back(&L);
    for (const auto& L : kb::builtin_layouts())
        if (!kb::find_layout(L.id, custom) || kb::find_layout(L.id, custom) == &L) all.push_back(&L);
    ListItem note;
    note.note = true;
    note.label = "A turns a layout on or off · X makes it the first · + on the keyboard switches between them";
    l.items.push_back(note);
    for (const kb::Layout* L : all) {
        auto pos = std::find(c.kb_layouts.begin(), c.kb_layouts.end(), L->id);
        ListItem it;
        it.id = L->id;
        it.label = L->name;
        if (pos != c.kb_layouts.end()) {
            it.detail = pos == c.kb_layouts.begin() ? "on · first" : "on";
            it.has_color = true;
            it.color = th_->success;
        } else it.detail = "off";
        if (L->custom) it.badge = "Yours";
        l.items.push_back(it);
    }
    l.on_pick = [this](const ListItem& it) {
        auto& v = eng_.config().kb_layouts;
        auto pos = std::find(v.begin(), v.end(), it.id);
        if (pos != v.end()) {
            if (v.size() == 1) {
                toast("Keep at least one layout", th_->warning);
                return;
            }
            v.erase(pos);
        } else if (v.size() < 16) v.push_back(it.id);
        apply_osk_settings();
        save_state();
        open_keyboard_layouts();
    };
    l.on_x = [this](const ListItem& it) {
        auto& v = eng_.config().kb_layouts;
        auto pos = std::find(v.begin(), v.end(), it.id);
        if (pos != v.end()) v.erase(pos);
        v.insert(v.begin(), it.id);
        apply_osk_settings();
        save_state();
        open_keyboard_layouts();
    };
    l.x_label = "First";
    push_list(std::move(l));
}

}  // namespace oc::ui
