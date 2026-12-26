// engine.hpp — the agent runtime: sessions, the prompt loop, permissions,
// questions, subagents, undo/redo, compaction, titles, commands and events.
//
// One Engine per app. Every public method is thread-safe. Prompts run on a
// worker thread (platform::spawn_thread); the UI, the CLI and the HTTP server
// observe progress through events and read state with with_session().
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "agent.hpp"
#include "config.hpp"
#include "json.hpp"
#include "llm.hpp"
#include "mcp.hpp"
#include "session.hpp"
#include "tools/tool.hpp"

namespace oc {

class Automations;
namespace pty {
class Manager;
}

// Bus event, shaped like OpenCode's: {"type": "...", "properties": {...}}.
//   session.created / session.updated / session.deleted
//   session.status       {sessionID, status: idle|busy|retry, attempt, message, next}
//   session.error        {sessionID, error}
//   session.idle         {sessionID}
//   message.updated      {info: message without parts}
//   message.removed      {sessionID, messageID}
//   message.part.updated {part, sessionID, messageID}
//   message.part.delta   {sessionID, messageID, partID, field, delta}
//   permission.asked / permission.replied
//   question.asked / question.replied
//   todo.updated         {sessionID, todos}
//   automation.updated   {automation}
//   automation.deleted   {id}
//   file.edited          {file}
//   variant.updated      {sessionID, model, variant}   (/effort; "" = default)
//   session.diff         {sessionID}   (a file was put back as it was)
struct Event {
    std::string type;
    Json properties;
    Json to_json() const;
};

struct PermissionRequest {
    std::string id;
    std::string session_id, message_id, call_id, tool;
    std::string action;
    std::vector<std::string> resources;
    std::vector<std::string> always;
    std::string title;
    Json metadata;
    int64_t created = 0;
    Json to_json() const;
};

struct QuestionRequest {
    std::string id;
    std::string session_id, message_id, call_id;
    Json questions;   // [{question, header, options:[{label, description}], multiple}]
    int64_t created = 0;
    Json to_json() const;
};

struct SkillInfo {
    std::string name, description, path, dir;
};

struct CommandInfo {
    std::string name, description, template_text, agent, model, source;
    bool subtask = false;
    bool builtin = false;
    bool wants_args = false;        // an MCP prompt that needs its arguments
};

struct PromptInput {
    std::string session_id;
    std::string text;
    std::string agent;              // empty: the session's agent
    std::string model;              // provider/model; empty: agent/session/config
    std::string variant;            // model variant for this prompt (high, max...); empty: the one picked with /effort
    std::vector<Part> files;        // extra file parts (images, attachments)
    // The user message's id when the client chose it (OpenCode's prompt
    // id, so a retry finds the same message): "msg_" and letters, digits,
    // _ or -. Empty, or one the session already has: a new one.
    std::string message_id;
    bool synthetic = false;         // hidden in the UI
    // In the session's queue (Engine::queued): its id there, whether it joins
    // the running turn at the next step (steer), and whether it waits for
    // the user to send it again (parked: the turn before it was stopped).
    std::string queue_id;
    bool steer = false;
    bool parked = false;
};

class Engine {
public:
    Engine();
    ~Engine();

    // data_dir: virtual app folder (/switch/OpenCodeNX). project_dir: where
    // project config and AGENTS.md are looked up ("/" on the console).
    bool init(const std::string& data_dir, const std::string& project_dir, std::string* err = nullptr);
    // Before init: no saver thread; whoever owns the engine calls
    // saver_tick() a few times a second instead (the chat agent's main
    // loop, which has every thread it doesn't make to spare).
    void set_inline_saver(bool on) { inline_saver_ = on; }
    void saver_tick();
    void reload();   // config, agents, commands, skills
    // Reads the config files' "mcp" again and starts, restarts or stops
    // servers to match.
    void reload_mcp();

    Config& config() { return config_; }
    const AgentRegistry& agents() const { return agents_; }
    ToolRegistry& tools() { return tools_; }
    const std::string& data_dir() const { return data_dir_; }
    const std::string& project_dir() const { return project_dir_; }

    // Prompts on a schedule (automation.hpp). Set up by init().
    Automations& automations() { return *automations_; }

    // Terminals the WebUI opens (OpenCode's /pty API, pty.hpp), made on first use.
    pty::Manager& terminals();

    // The config's MCP servers (mcp.hpp); their tools join the built-in ones.
    mcp::Manager& mcp() { return *mcp_; }
    // OpenCode plugins (plugins.cpp): the config's "plugin" list and the JS
    // files in <data>/plugin and .opencode/plugin, run by nxsh's node. Their
    // tools join the agent's; their hooks see the tool calls, permission
    // prompts, shell commands, model requests and every event.
    mcp::Manager& plugins() { return *plugins_; }
    // {status, error, plugins: [{name, spec, status, error, tools, hooks}]}
    Json plugin_status();
    // Whether a loaded plugin has the hook, and running it: output comes back
    // as the plugins changed it. false (err): a hook threw.
    bool plugin_has(const std::string& hook);
    bool plugin_hook(const std::string& hook, const Json& input, Json& output, std::string* err = nullptr);
    // Where the plugins' OpenCode client reaches this console's server.
    void set_local_server(const std::string& url, const std::string& key);
    // The tools an agent is offered in a session (built-in and MCP), after its
    // permission rules.
    std::vector<llm::ToolSpec> offered_tools(const std::string& session_id, const std::string& agent);

    // ── Events ──
    int subscribe(std::function<void(const Event&)> fn);
    void unsubscribe(int id);
    void emit(const std::string& type, Json properties);

    // ── Sessions ──
    std::string create_session(const std::string& parent_id = "", const std::string& title = "", const std::string& agent = "");
    std::vector<SessionSummary> list_sessions(bool include_children = false);
    // The same without reading the session folder (SessionStore::cached):
    // *fresh says whether list_sessions would answer the same.
    std::vector<SessionSummary> cached_sessions(bool include_children, bool* fresh);
    // Reads a chat into memory without holding up the rest of the engine
    // (every other call that needs it reads it with the engine locked, which
    // a long chat on an SD card makes seconds). For another thread than the
    // UI's; false: it doesn't open.
    bool preload(const std::string& id);
    bool in_memory(const std::string& id);
    bool has_session(const std::string& id);
    // A picture a tool returned (metadata.attachments[].blob), as the file
    // it was (PNG, JPEG...).
    bool picture(const std::string& blob, std::string& bytes);
    // Runs fn with the session locked (no copy). Returns false when unknown.
    bool with_session(const std::string& id, const std::function<void(const SessionInfo&)>& fn);
    bool session_copy(const std::string& id, SessionInfo& out);
    uint64_t session_version(const std::string& id);   // bumped on every change
    bool delete_session(const std::string& id);
    // Writes every session with unsaved changes now (on exit; tests).
    void flush_saves();
    // Before the app exits: stops every turn and background thread (waiting
    // up to timeout_ms) and saves everything. The destructor calls it too.
    void shutdown(int timeout_ms = 3000);

    // ── Model catalog ──
    // Downloads models.dev and OpenCode Zen's list in the background when the
    // copy is more than a day old (or always, with force). apply_catalog()
    // swaps the new one in once no agent is running; call it from the UI
    // loop. It returns true when the provider list changed.
    void start_catalog_refresh(bool force = false);
    bool apply_catalog();
    bool catalog_refreshing() const { return catalog_busy_.load(); }
    // The config's "references": [{name, path, description, hidden, source,
    // status, error}], and whether any is being downloaded.
    Json reference_list();
    bool references_busy() const { return remote_busy_.load(); }
    bool rename_session(const std::string& id, const std::string& title);
    // Out of the lists until it is written in again, or taken back.
    bool archive_session(const std::string& id, bool on);
    bool set_session_agent(const std::string& id, const std::string& agent);
    bool set_session_model(const std::string& id, const std::string& model);
    // Model variants (/effort, /variants, /thinking): the reasoning efforts the
    // session's model offers and the one picked for it ("" = the model's
    // default). The pick is remembered per model in state.json, as OpenCode
    // does, so it holds in every session using that model.
    struct VariantState {
        std::string model;                 // provider/model
        std::vector<std::string> ids;      // empty: the model's reasoning can't be changed
        std::string current;               // "" = default
        bool reasoning = false;            // the model reasons at all
    };
    VariantState session_variants(const std::string& session_id);
    // "" or "default" goes back to the model's default.
    bool set_session_variant(const std::string& session_id, const std::string& variant, std::string* err = nullptr);
    // Default, then each variant in turn (ctrl+t in OpenCode). Returns the new one.
    std::string cycle_session_variant(const std::string& session_id);
    bool set_session_cwd(const std::string& id, const std::string& cwd);
    // Opens a folder: new sessions start in it, it goes first in the recent
    // folders, and (with a session id) that session moves to it.
    bool open_folder(const std::string& path, const std::string& session_id = "", std::string* err = nullptr);
    std::string workspace() const;   // where new sessions start
    // Puts one file back as it was before the session changed it.
    bool revert_file(const std::string& session_id, const std::string& path, std::string* err = nullptr);
    // Copies a file to <data>/backups/ before someone changes it by hand
    // (the editor saving system data). Returns where the copy went, or "".
    std::string backup_file(const std::string& vpath);
    std::string fork_session(const std::string& id, const std::string& up_to_message_id = "");
    // As OpenCode forks from a message of yours: the copy ends before it.
    std::string fork_before(const std::string& id, const std::string& message_id);
    // OpenCode's /btw: answers a question from what the session knows, with
    // no tools run and nothing added to the chat. Works while the agent does.
    // `usage` and `cost` get what it took, which counts for the session.
    bool aside(const std::string& id, const std::string& question, std::string& answer, std::string* err = nullptr,
               llm::Usage* usage = nullptr, double* cost = nullptr);
    std::vector<std::string> children(const std::string& id);
    // The top-level session a session belongs to: itself, or the session
    // whose subagent it is (following parents). Its prompts show there.
    std::string root_session(const std::string& id);

    // ── Prompting ──
    // Queues a prompt; runs it on a worker thread. False if the session is
    // unknown. When the session is busy the prompt waits its turn.
    bool prompt(const PromptInput& in, std::string* err = nullptr);
    // Same, in the calling thread; returns the last assistant text.
    bool prompt_sync(const PromptInput& in, std::string* out_text = nullptr, std::string* err = nullptr);
    bool busy(const std::string& session_id);
    // Every session working now (its turn or a background worker), for the
    // event stream's heartbeat: a page that missed an event catches up.
    std::vector<std::string> busy_ids();
    // OpenCodeNX closing (or opening, for the chat agent) cuts the running
    // turns off. save_resume() writes the sessions working right now to
    // <data>/resume.json (false: none); whoever runs next calls
    // resume_saved(), which takes the file and tells each session to carry
    // on (a hidden prompt). Older than max_age_s: dropped. Returns how many.
    // why: "reboot" when the agent restarted the console; session: one to
    // carry on even when its turn has ended.
    // A turn the chat agent had no memory left for is noted apart
    // (resume-app.json): OpenCodeNX, with far more, carries it on when it
    // opens, up to a day later, if the session hasn't moved on.
    bool save_resume(const std::string& why = "", const std::string& session = "");
    // What closes OpenCodeNX now, told to the sessions carried on ("to open
    // /switch/x.nro, as you asked").
    void closing_for(const std::string& what) {
        std::lock_guard<std::recursive_mutex> lk(mu_);
        closing_for_ = what;
    }
    // An end without a word (closed from the HOME menu or Settings, a crash,
    // the power) runs none of that. So while turns run, whoever runs them
    // notes them as it goes, once a second at most: note_working() writes
    // <data>/resume-live.json with its process id and when, and removes it
    // when nothing runs. Once that process is gone, the sysmodule makes it
    // the note a clean exit leaves; taken with others_gone, which says so
    // (OpenCodeNX has its port: neither another one nor the chat agent
    // runs). A task that was carried on kMaxCarried times and cut off again
    // each time stays as it is: it may be what ends them.
    static constexpr int kMaxCarried = 2;
    void note_working(uint64_t pid);
    int resume_saved(int64_t max_age_s = 30 * 60, bool others_gone = false);
    // Stops the turn. Prompts queued behind it stay, parked, until the user
    // sends them again (queue_send) or removes them.
    void abort(const std::string& session_id);
    // The prompts waiting in a session's queue, in the order they will run
    // (OpenCode's queued prompts). Each change emits "session.queue".
    std::vector<PromptInput> queued(const std::string& session_id);
    // Takes a queued prompt out; `out` gets it (for "undo": back into the
    // prompt box). False if it already ran or isn't there.
    bool queue_remove(const std::string& session_id, const std::string& queue_id, PromptInput* out = nullptr);
    // Steer: while the agent works, the prompt joins the turn at its next
    // step; when the session is idle (a parked queue), the queue runs again,
    // starting with this prompt.
    bool queue_send(const std::string& session_id, const std::string& queue_id);
    // Puts the queue in this order (ids not listed keep their place at the end).
    bool queue_order(const std::string& session_id, const std::vector<std::string>& ids);
    void wait_idle(const std::string& session_id);
    // `!command`: runs nxsh directly and records the result in the session.
    bool run_shell(const std::string& session_id, const std::string& command, std::string* err = nullptr);
    // Custom or built-in template command (/init, /review, commands/*.md).
    bool run_command(const std::string& session_id, const std::string& name, const std::string& args, std::string* err = nullptr);
    std::vector<CommandInfo> commands() const;
    // Expands $ARGUMENTS, $1..$n, !`cmd` and @file in a command template.
    std::string expand_template(const std::string& tpl, const std::string& args, const std::string& cwd);

    // ── Permissions / questions ──
    std::vector<PermissionRequest> pending_permissions(const std::string& session_id = "");
    // reply: "once", "always" or "reject". message: feedback for the model.
    bool reply_permission(const std::string& id, const std::string& reply, const std::string& message = "");
    std::vector<QuestionRequest> pending_questions(const std::string& session_id = "");
    // answers: one array of selected labels (or free text) per question.
    bool reply_question(const std::string& id, const Json& answers);
    bool reject_question(const std::string& id);

    // ── History ──
    // Reverts the last user turn and every file it changed. prompt_text gets
    // the reverted prompt so the UI can put it back in the input box.
    bool undo(const std::string& session_id, std::string* err = nullptr, std::string* prompt_text = nullptr);
    bool redo(const std::string& session_id, std::string* err = nullptr);
    bool compact(const std::string& session_id, std::string* err = nullptr);
    bool compact_later(const std::string& session_id);   // on a thread of its own
    std::string export_markdown(const std::string& session_id);
    // What the session changed, one entry per file: from its state before the
    // session first touched it to now. Files back as they were are left out.
    struct FileDiff {
        std::string path;
        std::string status;           // "added", "modified" or "deleted"
        int added = 0, removed = 0;
        bool binary = false;          // or a folder, or too big to compare
        std::string patch;            // unified diff (when with_patch)
    };
    std::vector<FileDiff> session_diff(const std::string& session_id, bool with_patch = true);
    bool export_to_file(const std::string& session_id, std::string& vpath, std::string* err = nullptr);

    // ── Used by tools ──
    void mark_file_read(const std::string& session_id, const std::string& vpath);
    bool check_file_fresh(const std::string& session_id, const std::string& vpath, std::string& err);
    std::string tool_output_path(const std::string& call_id) const;
    bool set_todos(const std::string& session_id, const std::vector<Todo>& todos);
    std::vector<Todo> todos(const std::string& session_id);
    bool ask_question(ToolContext& ctx, const Json& questions, Json& answers, std::string* err);
    bool run_subagent(ToolContext& ctx, const std::string& agent, const std::string& description, const std::string& prompt,
                      std::string& child_id, std::string& output, std::string* err);
    std::vector<SkillInfo> skills() const;
    const SessionStore& sessions_store() const { return store_; }
    SessionStore::Stats stats(int64_t from) const { return store_.stats(from); }   // slow: off the UI thread

    // ── Background tasks ──
    // Subagents started with the task tool's `background` and shell commands
    // started with the shell tool's. Each runs on a thread of its own while
    // the session goes on; when one ends, the session that started it gets a
    // <task-notification> prompt (unless task_wait or task_status already
    // gave it the result). Events: task.updated {task}.
    struct BgTask {
        std::string id;              // tsk_...
        std::string kind;            // "agent" or "shell"
        std::string session_id;      // the session that started it
        std::string child_session;   // agent: the subagent's session
        std::string agent;           // agent: which subagent
        std::string description;
        std::string command;         // shell: the script
        std::string cwd;             // shell: where it runs
        std::string log;             // shell: virtual path of its output
        std::string status = "running";   // running, completed, failed, cancelled
        std::string result;          // agent: its answer; shell: the end of its output
        std::string error;
        int exit_code = 0;
        int64_t started = 0, ended = 0;
        int64_t output_bytes = 0;    // shell: written to the log so far
        bool delivered = false;      // the starting session has seen the result
        Json to_json() const;
        std::string summary() const;   // what the model is told
    };
    bool start_task(ToolContext& ctx, const std::string& agent, const std::string& description, const std::string& prompt,
                    std::string child_id, BgTask& out, std::string* err);
    // timeout_ms: 0 for the default (1 hour); at most 24 hours.
    bool start_job(ToolContext& ctx, const std::string& command, const std::string& description, const std::string& cwd,
                   int64_t timeout_ms, BgTask& out, std::string* err);
    // Newest first; session_id "" for every session's.
    std::vector<BgTask> tasks(const std::string& session_id = "");
    bool task(const std::string& id, BgTask& out);
    // Waits up to timeout_ms for the task to end (or `cancel`). True when it
    // has ended. `claim`: the starting session waits for it (task_wait), so
    // it gets the result there instead of a notification.
    bool wait_task(const std::string& id, int64_t timeout_ms, const std::atomic<bool>* cancel = nullptr, bool claim = false);
    bool cancel_task(const std::string& id);
    // Marks the result as seen by the session, so no notification follows.
    void mark_task_delivered(const std::string& id);
    int running_tasks();
    // Any session working, or a background task running (the console stays
    // awake, and keeps running behind the HOME menu).
    bool working();
    // What a busy session is doing ("thinking", "writing", "shell: npm test",
    // "waiting for permission"); "" when idle. Events: session.activity.
    std::string activity(const std::string& session_id);

    bool model_supports_images(const std::string& session_id);
    // Rules for an agent: defaults, config, agent, then session approvals.
    Ruleset rules_for(const std::string& session_id, const std::string& agent);

    // Resolved model for a session (+ agent override).
    bool resolve(const std::string& session_id, const std::string& agent_override, const std::string& model_override,
                 const ProviderInfo*& provider, ModelInfo& model, std::string* err);

    std::string system_prompt(const SessionInfo& s, const AgentInfo& agent, const ModelInfo& model);

    // Asks (or answers from the rules) and blocks until the request is replied to.
    // "why" gets "rejected[: message]", "aborted" or the denying rule.
    bool check_permission(ToolContext& ctx, const std::string& tool, const PermissionNeed& need, std::string* why);

    // Keeps a file's current content before a change (for /undo); system
    // data is also copied to <data>/backups/.
    void record_snapshot(const std::string& session_id, const std::string& message_id, const std::string& vpath);
    // Only the newest `n` tool images go to the model (the chat agent's
    // few MB of memory); 0 for all of them.
    void set_history_images(int n) { history_images_ = n; }
    // Big chats read lean (SessionStore::Lean): for the chat agent, whose
    // memory is a few MB. A chat that fits within `budget` is read whole.
    void set_lean_loading(size_t cut, size_t budget) {
        lean_.cut = cut;
        lean_.budget = budget;
    }
    // Why a session whose file is there didn't open ("" when it did, or
    // when there is no such session).
    std::string load_error(const std::string& id);
    // Lines for the program's log (the chat agent's): a chat opened slowly
    // or lean, or not at all.
    std::function<void(const std::string&)> note;
private:
    std::vector<SessionSummary> merge_sessions(std::vector<SessionSummary> all, bool include_children);
    struct Waiter;
    struct SessionRt;

    SessionRt* rt(const std::string& id);   // loads from disk; mu_ held
    SessionRt* adopt(const std::string& id, std::unique_ptr<SessionRt> r, size_t file_bytes, size_t log_bytes);
    void touch(SessionRt& r, bool save = true);
    void emit_session(const SessionInfo& s, const char* type = "session.updated");
    void emit_message(const SessionInfo& s, const MessageInfo& m);
    void emit_part(const SessionInfo& s, const MessageInfo& m, const Part& p);

    void worker(const std::string& session_id);
    bool run_loop(const std::string& session_id, std::string* err);
    // Adds the user's message (its @mentions read) to the session. `steer`:
    // it joins the running turn, between two steps.
    bool push_user_message(const std::string& session_id, const PromptInput& in, bool steer, std::string* err);
    bool run_turn(const std::string& session_id, const PromptInput& in, std::string* out_text, std::string* err);
    // A turn that threw (out of memory, most often in the chat agent): its
    // session goes back to idle with the reason in the chat.
    void turn_failed(const std::string& session_id, const std::string& what, bool out_of_memory);
    void end_turn(const std::string& session_id);
    bool step(const std::string& session_id, const AgentInfo& agent, const ProviderInfo& provider, const ModelInfo& model,
              int step_no, bool last_step, bool& keep_going, std::string* err);
    void execute_tool(const std::string& session_id, const std::string& message_id, const std::string& part_id,
                      const AgentInfo& agent, bool& halt);
    std::vector<llm::Message> build_history(const SessionInfo& s, const ProviderInfo& p, const ModelInfo& m);
    struct HistoryPlan;
    std::shared_ptr<HistoryPlan> history_plan(const SessionInfo& s, const ProviderInfo& p, const ModelInfo& m, int trim = 0);
    void history_unit(const SessionInfo& s, const HistoryPlan& h, size_t i, std::vector<llm::Message>& out);
    std::function<void(size_t i, std::vector<llm::Message>& out)> history_fn(const std::string& id, std::shared_ptr<HistoryPlan> plan);
    // The chat agent: keeps a chat within its budget in memory
    // (SessionStore::make_room), whatever it grew to; the files have it
    // whole. `less`: it ran short of memory, so the budget is halved first.
    // Says what went, for the log; false when nothing did.
    bool fit_chat(const std::string& id, bool less, std::string* what = nullptr);
    // Ends what a turn that ran out of memory left unfinished, so its loop
    // can go on from there.
    void close_unfinished(const std::string& id);
    // The chat agent's memory is for the chat it works in: the idle ones
    // whose files have all of them leave it, and are read again when
    // they're next needed. How many went.
    size_t let_go_idle(const std::string& keep);
    std::string closing_for_;
    // The sessions at work (a subagent's: its parent), and as last noted in
    // resume-live.json, with how often each was carried on after a cut.
    std::vector<std::string> at_work(const std::string& session = "");
    std::vector<std::string> noted_;
    int64_t noted_at_ = 0;
    std::map<std::string, int> carried_;
    void leave_to_app(const std::string& id);
    std::string fork_files(const std::string& id, const std::string& up_to);
    std::vector<llm::ToolSpec> tool_specs(const std::string& session_id, const AgentInfo& agent, const ModelInfo& m);
    void maybe_title(const std::string& session_id);
    bool summarize(const std::string& session_id, bool automatic, std::string* err);
    bool needs_compaction(const SessionInfo& s, const ModelInfo& m);
    void load_commands();
    void load_skills();
    std::string instructions_text(const SessionInfo& s);

    Config config_;
    AgentRegistry agents_;
    ToolRegistry tools_;
    SessionStore store_;
    int history_images_ = 0;   // 0: every image the tools returned goes to the model
    SessionStore::Lean lean_;
    std::map<std::string, std::string> load_errors_;   // mu_
    int64_t index_flushed_ = 0;   // write_pending (io_mu_)
    std::string data_dir_, project_dir_;
    std::vector<CommandInfo> commands_;
    std::vector<SkillInfo> skills_;

    mutable std::recursive_mutex mu_;
    std::condition_variable_any cv_;
    std::map<std::string, std::unique_ptr<SessionRt>> sessions_;
    std::vector<PermissionRequest> permissions_;
    std::map<std::string, std::string> permission_replies_;   // id -> reply
    std::map<std::string, std::string> permission_messages_;
    std::vector<QuestionRequest> questions_;
    std::map<std::string, Json> question_replies_;           // id -> answers (null = rejected)

    std::mutex sub_mu_;
    std::map<int, std::function<void(const Event&)>> subscribers_;
    int next_sub_ = 1;

    // Saving: changes mark a session; a saver thread serializes the marked
    // ones under mu_ and writes them after releasing it (at most twice a
    // second), so the UI never waits for the SD card.
    void saver_loop();
    // all: lean chats' too, however soon (stopping). False: short of memory
    // for some, which stay pending.
    bool write_pending(bool all = false);
    std::condition_variable_any save_cv_;
    std::mutex io_mu_;   // held while writing or removing session files
    bool saver_started_ = false, saver_stop_ = false, inline_saver_ = false;
    int64_t saver_last_ = 0;
    std::mutex saver_mu_;
    std::condition_variable saver_done_cv_;
    bool saver_done_ = false;
    std::atomic<bool> shut_down_{false};
    std::atomic<int> helpers_{0};   // title threads still running
    // Background tasks (engine_tasks.cpp).
    struct TaskRt;
    std::map<std::string, std::shared_ptr<TaskRt>> tasks_;   // under mu_
    std::set<std::string> bg_sessions_;                      // subagent sessions running in the background
    std::atomic<int> task_threads_{0};
    void finish_task(const std::shared_ptr<TaskRt>& t, const std::string& status, const std::string& result,
                     const std::string& error, int exit_code);
    void emit_task(const BgTask& t);
    void prune_tasks();
    void set_activity(const std::string& session_id, const std::string& activity);
    std::unique_ptr<Automations> automations_;
    std::unique_ptr<mcp::Manager> mcp_ = std::make_unique<mcp::Manager>();
    std::unique_ptr<mcp::Manager> plugins_ = std::make_unique<mcp::Manager>();
    std::mutex plugin_mu_;
    std::set<std::string> plugin_hooks_;   // under plugin_mu_
    std::atomic<bool> plugin_events_{false};
    std::string local_url_, local_key_;    // under plugin_mu_
    bool plugins_wired_ = false;
    void configure_plugins();
    void plugin_request_hooks(const std::string& session_id, const AgentInfo& agent, const ProviderInfo& provider,
                              const ModelInfo& model, llm::Request& req);
    std::mutex pty_mu_;
    std::unique_ptr<pty::Manager> ptys_;
    int64_t automations_tick_ = 0;
    std::atomic<bool> catalog_busy_{false}, catalog_cancel_{false};
    // references.cpp: what the config names on the web, kept up to date.
    std::atomic<bool> remote_busy_{false}, remote_cancel_{false}, remote_again_{false};
    std::atomic<int64_t> remote_next_{0};              // when to look again
    std::mutex remote_mu_;
    std::map<std::string, std::string> remote_errors_;   // under remote_mu_
    void refresh_remote();
    std::string references_text();
    std::string reference_path(const Reference& r) const;
    std::string instructions_cache(const std::string& url) const;
    std::string skills_cache(const std::string& url) const;
    std::mutex catalog_mu_;
    std::shared_ptr<const catalog::Data> catalog_pending_;
};

}  // namespace oc
