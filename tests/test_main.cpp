// test_main.cpp — unit tests for the portable core (no network needed).
#include <cstdio>
#include <sys/resource.h>
#include <sys/wait.h>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <set>
#include <chrono>
#include <thread>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <mutex>
#include <sys/stat.h>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <regex>
#include <functional>
#include <type_traits>
#include <string>
#include <vector>

#include <zlib.h>
// Brotli's static tables as nxsh makes them (src/third_party/brotli/README.md)
#define OC_BROTLI_RUNTIME_TABLES 1
#include "third_party/brotli/c/common/dictionary.h"
#include "third_party/brotli/c/common/oc_tables_data.h"
#include "third_party/brotli/c/enc/dictionary_hash.h"
#include "third_party/brotli/c/enc/static_dict_lut.h"

#include "core/agent.hpp"
#include "core/console_ctl.hpp"
#include "core/automation.hpp"
#include "core/catalog.hpp"
#include "core/codec.hpp"
#include "core/ecma_regex.hpp"
#include "core/diff.hpp"
#include "core/claude_oauth.hpp"
#include "core/engine.hpp"
#include "core/leaked_calls.hpp"
#include "core/http.hpp"
#include "core/keyboard.hpp"
#include "core/syntax.hpp"
#include "core/i18n.hpp"
#include "core/lang.hpp"
#include "core/json.hpp"
#include "core/llm.hpp"
#include <brotli/encode.h>
#include "core/nxsh.hpp"
#include "core/nxsh_tty.hpp"
#include "core/pty.hpp"
#include "core/runner.hpp"
#include "core/permission.hpp"
#include "core/tools/tools_internal.hpp"
#include "core/util.hpp"
#include "core/variant.hpp"
#include "core/updater.hpp"
#include "core/vfs.hpp"
#include "core/zip.hpp"
#include "core/report.hpp"
#include <utime.h>
#include "core/miniapp.hpp"
#include "core/mtp.hpp"
#include "core/image.hpp"
#include "platform/platform.hpp"
#include "server/agentd.hpp"
#include "server/api_v2.hpp"
#include "server/server.hpp"
#include "server/ftp_server.hpp"
#ifndef __SWITCH__
#include "core/screenshot.hpp"
#endif
#include "ui/scroll.hpp"
#include "../sysmodule/source/backend_fake.hpp"
#include "../src/ui/qrcodegen.hpp"
#include "../overlay/source/ovl.hpp"
#include "../overlay/source/ovl_disk.hpp"
#include "../src/core/hekate.hpp"
#include "../devinstaller/source/devinstaller.hpp"
#include "../devinstaller/source/screen.hpp"

using namespace oc;

namespace oc::webui {
const unsigned char* data();
size_t size();
}  // namespace oc::webui

static int g_fail = 0, g_pass = 0;
static std::vector<std::pair<const char*, std::function<void()>>>& tests() {
    static std::vector<std::pair<const char*, std::function<void()>>> t;
    return t;
}
struct Reg {
    Reg(const char* n, std::function<void()> f) { tests().push_back({n, f}); }
};
#define TEST(name) static void name(); static Reg reg_##name(#name, name); static void name()
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { auto _a = (a); auto _b = (b); if (_a == _b) g_pass++; else { g_fail++; fprintf(stderr, "  FAIL %s:%d: %s == %s\n    got: [%s]\n    want: [%s]\n", __FILE__, __LINE__, #a, #b, to_s(_a).c_str(), to_s(_b).c_str()); } } while (0)

static std::string to_s(const std::string& s) { return s; }
static std::string to_s(const char* s) { return s; }
template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> && !std::is_same_v<T, bool>>>
static std::string to_s(T v) { return std::to_string(v); }
static std::string to_s(bool v) { return v ? "true" : "false"; }
static std::string to_s(Effect e) { return effect_name(e); }

static std::string sh(const std::string& script, int* code = nullptr) {
    nxsh::Options o;
    o.cwd = "/";
    o.env["HOME"] = "/switch/OpenCodeNX";
    nxsh::Result r = nxsh::run(script, o);
    if (code) *code = r.exit_code;
    return r.output;
}

// ───────────────────────────── JSON ─────────────────────────────

TEST(json_roundtrip) {
    Json j;
    std::string err;
    CHECK(Json::parse(R"({"a": 1, "b": [true, null, "x\né"], "c": {"d": 2.5}})", j, &err));
    CHECK_EQ(j["a"].integer(), 1LL);
    CHECK_EQ(j["b"][2].str(), std::string("x\n\xc3\xa9"));
    CHECK_EQ(j["c"]["d"].number(), 2.5);
    Json k;
    CHECK(Json::parse(j.dump(), k));
    CHECK(j == k);
    CHECK_EQ(Json::parse_or("[1,2,3]").size(), (size_t)3);
}

TEST(json_jsonc) {
    Json j;
    CHECK(Json::parse("{\n// comment\n\"a\": 1, /* block */ \"b\": [1,2,],\n}", j, nullptr, true));
    CHECK_EQ(j["b"].size(), (size_t)2);
    CHECK(!Json::parse("{\"a\": 1,}", j, nullptr, false));
}

TEST(json_order_and_merge) {
    Json a = Json::parse_or(R"({"z":1,"a":{"x":1,"y":2}})");
    Json b = Json::parse_or(R"({"a":{"y":3,"w":4},"n":5})");
    a.merge(b);
    CHECK_EQ(a.dump(), std::string(R"({"z":1,"a":{"x":1,"y":3,"w":4},"n":5})"));
}

// ───────────────────────────── util ─────────────────────────────

TEST(util_glob) {
    CHECK(glob_match("**/*.nro", "switch/app/app.nro"));
    CHECK(glob_match("**/*.nro", "app.nro"));
    CHECK(glob_match("*.{ini,json}", "system_settings.ini"));
    CHECK(!glob_match("*.ini", "dir/system_settings.ini"));
    CHECK(glob_match("atmosphere/contents/*/cheats/*.txt", "atmosphere/contents/0100000000010000/cheats/abc.txt"));
    CHECK(glob_match("file?.txt", "file1.txt"));
    CHECK(glob_match("[a-c]*", "beta"));
    CHECK(wildcard_match("rm *", "rm -rf /switch"));
    CHECK(wildcard_match("/atmosphere/*", "/atmosphere/config/x.ini"));
}

TEST(util_utf8_and_hash) {
    CHECK_EQ(utf8_truncate("h\xc3\xa9llo", 2), std::string("h"));
    CHECK(utf8_valid("Atmosph\xc3\xa8re"));
    CHECK(!utf8_valid("\xff\xfe"));
    CHECK_EQ(sha256_hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(md5_hex("abc"), std::string("900150983cd24fb0d6963f7d28e17f72"));
    CHECK_EQ(sha1_hex("abc"), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(sha1_hex(std::string(1000, 'a')), std::string("291e9a6c66994949b57ba5e650361e98fc36b1ba"));
    CHECK_EQ(sha512_hex("abc"), std::string("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
    CHECK_EQ(sha384_hex("abc"), std::string("cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                                            "8086072ba1e7cc2358baeca134c825a7"));
    CHECK_EQ(base64_decode(base64_encode("hello world!")), std::string("hello world!"));
    CHECK_EQ(human_bytes(1536), std::string("1.5 KB"));
}

TEST(vfs_normalize) {
    CHECK_EQ(vfs::normalize("/switch", "app/../x.nro"), std::string("/switch/x.nro"));
    CHECK_EQ(vfs::normalize("/", "sdmc:/atmosphere"), std::string("/atmosphere"));
    CHECK_EQ(vfs::normalize("/a/b", "/../../c"), std::string("/c"));
    CHECK_EQ(vfs::normalize("/", "~/sessions"), std::string("/switch/OpenCodeNX/sessions"));
}

// ───────────────────────────── nxsh ─────────────────────────────

TEST(nxsh_basics) {
    CHECK_EQ(sh("echo hello world"), std::string("hello world\n"));
    CHECK_EQ(sh("X=5; echo $((X * 2 + 1))"), std::string("11\n"));
    CHECK_EQ(sh("echo a b c | wc -w"), std::string("3\n"));
    CHECK_EQ(sh("false || echo ok && echo yes"), std::string("ok\nyes\n"));
    CHECK_EQ(sh("for i in 1 2 3; do echo -n $i; done; echo"), std::string("123\n"));
    CHECK_EQ(sh("if test 1 -eq 2; then echo a; elif [ x = x ]; then echo b; else echo c; fi"), std::string("b\n"));
    CHECK_EQ(sh("echo $(echo inner)"), std::string("inner\n"));
    CHECK_EQ(sh("echo \"${UNSET:-default}\""), std::string("default\n"));
    CHECK_EQ(sh("printf '%s-%d\\n' abc 42"), std::string("abc-42\n"));
    int code = 0;
    sh("exit 3", &code);
    CHECK_EQ(code, 3);
}

TEST(nxsh_files) {
    sh("rm -rf /t; mkdir -p /t/sub");
    CHECK_EQ(sh("cd /t && echo 'b\na\nc' > f.txt && sort f.txt | head -n 2"), std::string("a\nb\n"));
    CHECK_EQ(sh("cat /t/f.txt | grep -c ."), std::string("3\n"));
    CHECK_EQ(sh("echo x >> /t/f.txt; tail -n 1 /t/f.txt"), std::string("x\n"));
    CHECK_EQ(sh("sed -i 's/a/A/' /t/f.txt; grep A /t/f.txt"), std::string("A\n"));
    CHECK_EQ(sh("cp /t/f.txt /t/sub/g.txt && ls /t/sub"), std::string("g.txt\n"));
    CHECK_EQ(sh("find /t -name '*.txt' | sort"), std::string("/t/f.txt\n/t/sub/g.txt\n"));
    CHECK_EQ(sh("mv /t/sub/g.txt /t/h.txt; ls /t/sub | wc -l"), std::string("0\n"));
    CHECK_EQ(sh("i=0; while read line; do i=$((i+1)); done < /t/f.txt; echo $i"), std::string("4\n"));
    CHECK_EQ(sh("echo hi 2>&1 > /dev/null; echo done"), std::string("done\n"));
    sh("rm -rf /t");
    CHECK(!vfs::exists("/t"));
}

TEST(nxsh_analyze) {
    nxsh::Analysis a = nxsh::analyze("cat x | grep y > /tmp/out.txt && rm -rf /switch/old", "/");
    CHECK_EQ(a.commands.size(), (size_t)3);
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/tmp/out.txt") != a.write_paths.end());
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/switch/old") != a.write_paths.end());
    nxsh::Analysis b = nxsh::analyze("echo $(rm /x)", "/");
    CHECK(std::find(b.write_paths.begin(), b.write_paths.end(), "/x") != b.write_paths.end());
    // curl's files: -o (also inside -sSo and as -oFILE), -D, -c, and -O's name from the URL.
    auto writes = [](const std::string& cmd) {
        std::vector<std::string> w = nxsh::analyze(cmd, "/w").write_paths;
        std::sort(w.begin(), w.end());
        return join(w, " ");
    };
    CHECK_EQ(writes("wget https://x/f.zip"), std::string("/w/*"));
    CHECK_EQ(writes("wget -qO- https://x/ | jq . && wget -O /dev/null https://x/"), std::string());
    CHECK_EQ(writes("wget -nv -O got.bin https://x/f && wget --spider https://x/"), std::string("/w/got.bin"));
    CHECK_EQ(writes("wget -r -np -P mirror -o log.txt https://x/docs/"), std::string("/w/log.txt /w/mirror/*"));
    CHECK_EQ(writes("wget --directory-prefix=dl --output-document out https://x/a"), std::string("/w/out"));
    CHECK_EQ(writes("curl -sSo out.bin -H 'A: b' https://x/"), std::string("/w/out.bin"));
    CHECK_EQ(writes("curl -oa.txt -D h.txt -c jar https://x/"), std::string("/w/a.txt /w/h.txt /w/jar"));
    CHECK_EQ(writes("curl -sLO https://x/f.zip"), std::string("/w/*"));
    CHECK_EQ(writes("curl -s -o /dev/null -w '%{http_code}' https://x/ && curl -d @in.json https://x/"), std::string());
    CHECK_EQ(writes("curl --output-dir dl -O https://x/f"), std::string("/w/* /w/dl/*"));
}

TEST(nxsh_denied_write) {
    nxsh::Options o;
    o.cwd = "/";
    o.before_write = [](const std::string& p) {
        if (starts_with(p, "/protected")) throw nxsh::Denied{"no writes to " + p};
    };
    nxsh::Result r = nxsh::run("echo a > /ok.txt; echo b > /protected.txt; echo after", o);
    CHECK_EQ(r.exit_code, 126);
    CHECK(vfs::exists("/ok.txt"));
    CHECK(!vfs::exists("/protected.txt"));
    CHECK(r.output.find("after") == std::string::npos);
    vfs::remove_file("/ok.txt");
}

// ───────────────────────────── permissions ─────────────────────────────

TEST(permissions_last_match_wins) {
    Ruleset r = default_rules();
    CHECK_EQ(evaluate(r, "read", "/anything"), Effect::Allow);
    CHECK_EQ(evaluate(r, "edit", "/switch/app/config.ini"), Effect::Allow);
    CHECK_EQ(evaluate(r, "edit", "/atmosphere/config/system_settings.ini"), Effect::Ask);
    CHECK_EQ(evaluate(r, "shell", "ls -la"), Effect::Allow);
    CHECK_EQ(evaluate(r, "shell", "rm -rf /x"), Effect::Ask);
    CHECK_EQ(evaluate(r, "power", "reboot"), Effect::Ask);
    r.push_back({"edit", "/atmosphere/*", Effect::Allow});
    CHECK_EQ(evaluate(r, "edit", "/atmosphere/config/system_settings.ini"), Effect::Allow);
    r.push_back({"shell", "*", Effect::Deny});
    CHECK_EQ(evaluate_all(r, "shell", {"ls", "cat x"}), Effect::Deny);
    Ruleset p;
    parse_rules(Json::parse_or(R"({"edit": "deny", "shell": {"*": "ask", "ls *": "allow"}})"), p);
    CHECK_EQ(evaluate(p, "edit", "/x"), Effect::Deny);
    CHECK_EQ(evaluate(p, "shell", "ls -l"), Effect::Allow);
    CHECK_EQ(evaluate(p, "bash", "rm x"), Effect::Ask);
}

// ───────────────────────────── edit / patch / diff ─────────────────────────────

TEST(edit_matchers) {
    std::string out, err;
    std::string src = "[atmosphere]\n    enable_dns_mitm = u8!0x0\n    debugmode = u8!0x1\n";
    CHECK(apply_edit(src, "enable_dns_mitm = u8!0x0", "enable_dns_mitm = u8!0x1", false, out, err));
    CHECK(out.find("enable_dns_mitm = u8!0x1") != std::string::npos);
    // Indentation differs: the line-trimmed matcher finds it.
    CHECK(apply_edit(src, "enable_dns_mitm = u8!0x0\ndebugmode = u8!0x1", "x = 1", false, out, err));
    CHECK_EQ(out, std::string("[atmosphere]\nx = 1\n"));
    // Ambiguous.
    CHECK(!apply_edit("a\na\n", "a", "b", false, out, err));
    CHECK(apply_edit("a\na\n", "a", "b", true, out, err));
    CHECK_EQ(out, std::string("b\nb\n"));
    CHECK(!apply_edit("abc", "zzz", "y", false, out, err));
    CHECK(!apply_edit("abc", "abc", "abc", false, out, err));
}

TEST(patch_apply) {
    std::string text =
        "*** Begin Patch\n*** Update File: /x.ini\n@@ [section]\n key=1\n-old=2\n+new=3\n*** Add File: /y.txt\n+hello\n+world\n*** Delete File: /z\n*** End Patch\n";
    std::vector<PatchOp> ops;
    std::string err;
    CHECK(parse_patch(text, ops, err));
    CHECK_EQ(ops.size(), (size_t)3);
    CHECK_EQ(ops[1].content, std::string("hello\nworld\n"));
    std::string out;
    CHECK(apply_hunks("[section]\nkey=1\nold=2\nend\n", ops[0].hunks, out, err));
    CHECK_EQ(out, std::string("[section]\nkey=1\nnew=3\nend\n"));
}

TEST(diff_unified) {
    DiffStats st;
    std::string d = unified_diff("a\nb\nc\n", "a\nB\nc\nd\n", "x", "x", 3, &st);
    CHECK_EQ(st.added, 2);
    CHECK_EQ(st.removed, 1);
    CHECK(d.find("-b\n+B\n") != std::string::npos);
    CHECK_EQ(unified_diff("same", "same", "a", "b"), std::string(""));
}

// ───────────────────────────── html ─────────────────────────────

TEST(html_markdown) {
    std::string md = html_to_markdown(
        "<html><head><title>T</title><style>x{}</style></head><body><h1>Hello</h1><p>Some <b>bold</b> and <a href=\"/docs\">a link</a>.</p>"
        "<ul><li>one</li><li>two</li></ul><pre>code\n  here</pre><script>alert(1)</script></body></html>",
        "https://example.com/page");
    CHECK(md.find("# Hello") != std::string::npos);
    CHECK(md.find("**bold**") != std::string::npos);
    CHECK(md.find("[a link](https://example.com/docs)") != std::string::npos);
    CHECK(md.find("- one\n- two") != std::string::npos);
    CHECK(md.find("```\ncode\n  here\n```") != std::string::npos);
    CHECK(md.find("alert") == std::string::npos);
    CHECK_EQ(html_title("<title> A &amp; B </title>"), std::string("A & B"));
}

// ───────────────────────────── engine (offline) ─────────────────────────────

TEST(engine_tools_offline) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::string sid = e.create_session();
    CHECK(e.has_session(sid));
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = sid;
    ctx.agent = "build";
    std::vector<std::string> snaps;
    ctx.snapshot = [&](const std::string& p) { snaps.push_back(p); };
    Tool* write = e.tools().get("write");
    Tool* edit = e.tools().get("edit");
    Tool* read = e.tools().get("read");
    Tool* glob = e.tools().get("glob");
    Tool* grep = e.tools().get("grep");
    CHECK(write && edit && read && glob && grep);
    Json in = Json::object();
    in["filePath"] = "/test/a.ini";
    in["content"] = "[x]\nk = 1\n";
    ToolResult r = write->execute(in, ctx);
    CHECK(!r.error);
    CHECK_EQ(snaps.size(), (size_t)1);
    // Editing without reading after an outside change is refused.
    vfs::write_file("/test/b.ini", "v=1\n");
    Json ein = Json::object();
    ein["filePath"] = "/test/b.ini";
    ein["oldString"] = "v=1";
    ein["newString"] = "v=2";
    CHECK(edit->execute(ein, ctx).error);
    Json rin = Json::object();
    rin["filePath"] = "/test/b.ini";
    CHECK(read->execute(rin, ctx).output.find("v=1") != std::string::npos);
    CHECK(!edit->execute(ein, ctx).error);
    std::string data;
    vfs::read_file("/test/b.ini", data);
    CHECK_EQ(data, std::string("v=2\n"));
    Json gin = Json::object();
    gin["pattern"] = "*.ini";
    gin["path"] = "/test";
    CHECK(glob->execute(gin, ctx).output.find("/test/a.ini") != std::string::npos);
    Json grin = Json::object();
    grin["pattern"] = "k = \\d";
    grin["path"] = "/test";
    CHECK(grep->execute(grin, ctx).output.find("Line 2") != std::string::npos);
    // Permissions for a protected path.
    Json pin = Json::object();
    pin["filePath"] = "/atmosphere/config/system_settings.ini";
    pin["content"] = "x";
    auto needs = write->permissions(pin, ctx);
    CHECK_EQ(needs.size(), (size_t)1);
    CHECK_EQ(evaluate_all(e.rules_for(sid, "build"), needs[0].action, needs[0].resources), Effect::Ask);
    CHECK_EQ(evaluate_all(e.rules_for(sid, "plan"), needs[0].action, needs[0].resources), Effect::Deny);
    vfs::remove_tree("/test");
    CHECK(e.delete_session(sid));
}

// The prompts and tool descriptions say what the agent can do; limits live in
// the permission system and in error messages.
TEST(prompts_are_capability_first) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::vector<std::pair<std::string, std::string>> texts = {
        {"default prompt", default_system_prompt()}, {"plan prompt", plan_system_prompt()},
        {"explore prompt", explore_system_prompt()}, {"compaction prompt", compaction_system_prompt()}};
    for (const auto& t : e.tools().all()) texts.push_back({"tool " + t->name(), t->describe(e)});
    for (const AgentInfo* a : e.agents().subagents()) texts.push_back({"agent " + a->name, a->description});
    // Homebrew that changes accounts under the HOME menu: a restart, not HOME.
    CHECK(e.tools().get("power")->describe(e).find("Linkalho") != std::string::npos);
    CHECK(e.tools().get("console")->describe(e).find("reboot with the power tool") != std::string::npos);
    static const char* kBanned[] = {"can't", "cannot", "never ", "never;", "there is no", "not allowed", "refus", "forbidden",
                                    "must not", "do not modify", "is not possible"};
    for (const auto& t : texts) {
        std::string low = to_lower(t.second);
        for (const char* b : kBanned) {
            bool found = low.find(b) != std::string::npos;
            if (found) fprintf(stderr, "  %s says \"%s\"\n", t.first.c_str(), b);
            CHECK(!found);
        }
    }
}

TEST(system_data_tier) {
    CHECK(is_system_path("/Nintendo/Contents/registered/x"));
    CHECK(is_system_path("/emuMMC/RAW1/raw_based"));
    CHECK(is_system_path("/atmosphere/config/system_settings.ini"));
    CHECK(is_system_path("/boot.ini"));
    CHECK(!is_system_path("/NintendoX/a"));
    CHECK(!is_system_path("/switch/app.nro"));
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::string sid = e.create_session();
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = sid;
    ctx.agent = "build";
    ctx.message_id = "msg_test01";
    // Writing in /Nintendo goes through a prompt now instead of a refusal.
    vfs::write_file("/Nintendo/save.bin", "old");
    Json in = Json::object();
    in["filePath"] = "/Nintendo/save.bin";
    in["content"] = "new";
    Tool* write = e.tools().get("write");
    auto needs = write->permissions(in, ctx);
    CHECK_EQ(evaluate_all(e.rules_for(sid, "build"), needs[0].action, needs[0].resources), Effect::Ask);
    Json rin = Json::object();
    rin["filePath"] = "/Nintendo/save.bin";
    CHECK(!e.tools().get("read")->execute(rin, ctx).error);
    CHECK(!write->execute(in, ctx).error);
    std::string data;
    vfs::read_file("/Nintendo/save.bin", data);
    CHECK_EQ(data, std::string("new"));
    // Auto-approve skips system data unless Expert mode is on.
    e.config().auto_approve = true;
    e.config().expert_mode = false;
    PermissionNeed n = needs[0];
    std::atomic<int> result{-1};
    std::thread t([&] { std::string why; result = e.check_permission(ctx, "write", n, &why) ? 1 : 0; });
    std::vector<PermissionRequest> pend;
    for (int i = 0; i < 200 && pend.empty(); i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        pend = e.pending_permissions(sid);
    }
    CHECK_EQ(pend.size(), (size_t)1);
    if (!pend.empty()) {
        CHECK(pend[0].metadata["system"].boolean(false));
        e.reply_permission(pend[0].id, "once");
    }
    t.join();
    CHECK_EQ(result.load(), 1);
    // A normal path is still auto-approved.
    PermissionNeed shell_need;
    shell_need.action = "shell";
    shell_need.resources = {"rm /switch/old.nro"};
    std::string why;
    CHECK(e.check_permission(ctx, "shell", shell_need, &why));
    e.config().expert_mode = true;
    CHECK(e.check_permission(ctx, "write", n, &why));
    e.config().auto_approve = false;
    e.config().expert_mode = false;
    // System files are copied to backups/ before they change.
    vfs::write_file("/atmosphere/config/system_settings.ini", "[eupld]\n");
    e.record_snapshot(sid, "msg_test01", "/atmosphere/config/system_settings.ini");
    bool backed_up = false;
    vfs::walk("/switch/OpenCodeNX/backups", vfs::WalkOptions(), [&](const std::string& vp, const vfs::Entry& en) {
        if (!en.is_dir && ends_with(vp, "/atmosphere/config/system_settings.ini")) {
            std::string b;
            vfs::read_file(vp, b);
            backed_up = b == "[eupld]\n";
        }
        return true;
    });
    CHECK(backed_up);
    vfs::remove_tree("/Nintendo");
    vfs::remove_tree("/atmosphere");
    vfs::remove_tree("/switch/OpenCodeNX/backups");
    CHECK(e.delete_session(sid));
}

TEST(nxsh_scripts) {
    vfs::write_file("/t/s.sh", "#!/bin/bash\necho \"hi $1 ($#)\"\nexit 3\necho never\n");
    int code = 0;
    CHECK_EQ(sh("sh /t/s.sh you; echo after $?", &code), std::string("hi you (1)\nafter 3\n"));
    CHECK_EQ(sh("bash -c 'echo $0 $2' name a b"), std::string("name b\n"));
    CHECK_EQ(sh("cd /t && ./s.sh x | tr a-z A-Z"), std::string("HI X (1)\n"));
    vfs::write_file("/t/env.sh", "FOO=bar\n");
    CHECK_EQ(sh(". /t/env.sh; echo $FOO"), std::string("bar\n"));
    CHECK(sh("perl x.pl").find("Use python3, node (JavaScript) or lua") != std::string::npos);
    CHECK(sh("git --version").find("libgit2 1.9.7") != std::string::npos);
    CHECK(sh("rm -r /").find("--no-preserve-root") != std::string::npos);
    vfs::remove_tree("/t");
}

TEST(engine_undo_redo) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::string sid = e.create_session();
    vfs::write_file("/u.txt", "before\n");
    // Fake a turn: a user message, an assistant message, a snapshot, a change.
    {
        SessionInfo s;
        e.session_copy(sid, s);
    }
    // Use the shell path: run_shell records snapshots and a turn.
    std::string err;
    CHECK(e.run_shell(sid, "echo after > /u.txt; echo new > /n.txt", &err));
    std::string data;
    vfs::read_file("/u.txt", data);
    CHECK_EQ(data, std::string("after\n"));
    // The session's changes, as the WebUI's side panel shows them.
    auto diff = e.session_diff(sid);
    CHECK_EQ(diff.size(), (size_t)2);
    if (diff.size() == 2) {
        CHECK_EQ(diff[0].path, std::string("/u.txt"));
        CHECK_EQ(diff[0].status, std::string("modified"));
        CHECK_EQ(diff[0].added, 1);
        CHECK_EQ(diff[0].removed, 1);
        CHECK(diff[0].patch.find("-before\n+after\n") != std::string::npos);
        CHECK_EQ(diff[1].path, std::string("/n.txt"));
        CHECK_EQ(diff[1].status, std::string("added"));
        CHECK_EQ(diff[1].added, 1);
    }
    std::string prompt;
    CHECK(e.undo(sid, &err, &prompt));
    CHECK(e.session_diff(sid).empty());
    vfs::read_file("/u.txt", data);
    CHECK_EQ(data, std::string("before\n"));
    CHECK(!vfs::exists("/n.txt"));
    CHECK_EQ(prompt, std::string("!echo after > /u.txt; echo new > /n.txt"));
    CHECK(e.redo(sid, &err));
    vfs::read_file("/u.txt", data);
    CHECK_EQ(data, std::string("after\n"));
    CHECK(vfs::exists("/n.txt"));
    // One file put back on its own; the other change stays.
    CHECK(e.revert_file(sid, "/n.txt", &err));
    CHECK(!vfs::exists("/n.txt"));
    CHECK_EQ(e.session_diff(sid).size(), (size_t)1);
    CHECK(e.revert_file(sid, "/u.txt", &err));
    vfs::read_file("/u.txt", data);
    CHECK_EQ(data, std::string("before\n"));
    CHECK(e.session_diff(sid).empty());
    CHECK(!e.revert_file(sid, "/never.txt", &err));
    vfs::remove_file("/u.txt");
    e.delete_session(sid);

    // Folders: new sessions start in the one opened last.
    vfs::mkdirs("/proj/a");
    CHECK(!e.open_folder("/nope", "", &err));
    CHECK(e.open_folder("/proj/a", "", &err));
    CHECK(e.open_folder("/proj", "", &err));
    CHECK(e.open_folder("/proj/a", "", &err));
    CHECK_EQ(e.workspace(), std::string("/proj/a"));
    CHECK_EQ(e.config().recent_folders.size(), (size_t)2);
    CHECK_EQ(e.config().recent_folders[0], std::string("/proj/a"));
    std::string s2 = e.create_session();
    SessionInfo si;
    e.session_copy(s2, si);
    CHECK_EQ(si.cwd, std::string("/proj/a"));
    CHECK(e.open_folder("/proj", s2, &err));
    e.session_copy(s2, si);
    CHECK_EQ(si.cwd, std::string("/proj"));
    e.delete_session(s2);
    CHECK(e.open_folder("/", "", &err));
    e.config().recent_folders.clear();
    e.config().save_state(&err);
    vfs::remove_tree("/proj");
}

// Automations: "every day at 9:00" and friends, in a UTC+1 time zone.
// The automation tool: OpenCode's create, list, update, pause, resume, delete,
// with times as people write them.
TEST(automation_tool) {
    auto plus1 = [](int64_t) { return 3600; };
    const int64_t now = 1796628600000LL;   // Monday 2026-12-07 07:30 UTC, 08:30 local
    auto when = [&](const std::string& s) {
        Schedule sc;
        std::string err;
        if (!parse_when(s, now, plus1, sc, &err)) return std::string("no");
        if (sc.kind == "once") return "once +" + std::to_string((sc.at - now) / 60000);
        return sc.describe();
    };
    CHECK_EQ(when("in 20m"), std::string("once +20"));
    CHECK_EQ(when("in 2 hours"), std::string("once +120"));
    CHECK_EQ(when("every 30 minutes"), std::string("Every 30 minutes"));
    CHECK_EQ(when("every 2h"), std::string("Every 2 hours"));
    CHECK_EQ(when("every hour"), std::string("Every hour"));
    CHECK_EQ(when("hourly"), std::string("Every hour"));
    CHECK_EQ(when("hourly :15"), std::string("Every hour at :15"));
    CHECK_EQ(when("daily 09:00"), std::string("Every day at 09:00"));
    CHECK_EQ(when("every day at 9pm"), std::string("Every day at 21:00"));
    CHECK_EQ(when("Weekdays 7:30"), std::string("Weekdays at 07:30"));
    CHECK_EQ(when("mon,thu 18:30"), std::string("Every Mon, Thu at 18:30"));
    CHECK_EQ(when("every Monday and Friday at 8:05"), std::string("Every Mon, Fri at 08:05"));
    CHECK_EQ(when("weekends 10:00"), std::string("Weekends at 10:00"));
    CHECK_EQ(when("9:30"), std::string("once +60"));
    CHECK_EQ(when("08:00"), std::string("once +1410"));   // tomorrow
    CHECK_EQ(when("2026-12-07 18:30"), std::string("once +600"));
    CHECK_EQ(when("2026-12-07T18:30:00"), std::string("once +600"));
    for (const char* bad : {"", "soon", "in", "in a while", "every", "every blue moon", "daily", "daily 25:00", "9", "13pm", "mon", "xyz 09:00", "2026-12-07", "in 0m"})
        CHECK_EQ(when(bad), std::string("no"));

    vfs::remove_tree("/autool");
    vfs::mkdirs("/autool/data");
    vfs::mkdirs("/autool/work");
    Engine e;
    e.init("/autool/data", "/");
    e.automations().clock_ticks = false;
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session();
    ctx.agent = "build";
    ctx.cwd = "/autool/work";
    Tool* t = e.tools().get("automation");
    CHECK(t && t->offered(e));
    if (!t) return;
    auto run = [&](const std::string& in) { return t->execute(Json::parse_or(in), ctx); };
    ToolResult r = run(R"({"action": "list"})");
    CHECK(!r.error && contains(r.output, "No automations."));
    r = run(R"({"action": "create", "name": "Backup", "prompt": "Copy the saves to /backup", "when": "daily 09:00"})");
    CHECK(!r.error && starts_with(r.output, "Created: aut_") && contains(r.output, "Every day at 09:00 · active · next "));
    std::string id = r.metadata["id"].str();
    Automation a;
    CHECK(e.automations().get(id, a) && a.cwd == "/autool/work" && !a.same_session);
    r = run(R"({"action": "create", "prompt": "Ask how the cake went", "when": "in 20m", "session": "this"})");
    CHECK(!r.error);
    CHECK(e.automations().get(r.metadata["id"].str(), a) && a.same_session && a.session_id == ctx.session_id && a.name == "Ask how the cake went");
    r = run("{\"action\": \"update\", \"id\": \"" + id + "\", \"when\": \"weekdays 08:00\"}");
    CHECK(!r.error && contains(r.output, "Weekdays at 08:00"));
    r = run("{\"action\": \"pause\", \"id\": \"" + id + "\"}");
    CHECK(!r.error && contains(r.output, "· paused") && !contains(r.output, "· next "));
    r = run("{\"action\": \"resume\", \"id\": \"" + id + "\"}");
    CHECK(!r.error && contains(r.output, "· active · next "));
    CHECK(run("{\"action\": \"update\", \"id\": \"" + id + "\"}").error);
    CHECK(run(R"({"action": "create", "prompt": "x"})").error);
    CHECK(run(R"({"action": "create", "prompt": "x", "when": "whenever"})").error);
    CHECK(run(R"({"action": "create", "prompt": "x", "when": "in 5m", "model": "no/such"})").error);
    CHECK(run(R"({"action": "delete", "id": "aut_none"})").error);
    CHECK(!run("{\"action\": \"delete\", \"id\": \"" + id + "\"}").error && !e.automations().get(id, a));
    // Looking and pausing run freely; what makes something run asks.
    CHECK(t->permissions(Json::parse_or(R"({"action": "list"})"), ctx).empty());
    auto need = t->permissions(Json::parse_or(R"({"action": "create", "name": "Backup", "when": "daily 09:00"})"), ctx);
    CHECK(need.size() == 1 && need[0].action == "automation" && need[0].title == "Create the automation Backup (daily 09:00)");
    CHECK(evaluate(e.rules_for(ctx.session_id, "build"), "automation", "create") == Effect::Ask);
    // "automations": false turns the tool and the command off.
    bool command = false;
    for (const auto& c : e.commands()) command |= c.name == "automation";
    CHECK(command);
    e.config().automations = false;
    CHECK(!t->offered(e) && run(R"({"action": "list"})").error);
}

TEST(automation_schedules) {
    auto plus1 = [](int64_t) { return 3600; };
    const int64_t mon0730 = 1796628600000LL, mon0830 = 1796632200000LL;   // UTC, a Monday
    Schedule s;
    s.kind = "daily"; s.hour = 9; s.minute = 0;
    CHECK_EQ(s.next_after(mon0730, plus1), (int64_t)1796630400000LL);   // 09:00 local today
    CHECK_EQ(s.next_after(mon0830, plus1), (int64_t)1796716800000LL);   // past it: tomorrow
    CHECK_EQ(s.describe(), std::string("Every day at 09:00"));
    s.kind = "weekdays";
    CHECK_EQ(s.next_after(1796977800000LL, plus1), (int64_t)1797235200000LL);   // Friday → Monday
    CHECK_EQ(s.describe(), std::string("Weekdays at 09:00"));
    s.kind = "weekly"; s.days = {0, 6};
    CHECK_EQ(s.next_after(mon0730, plus1), (int64_t)1797062400000LL);   // Saturday
    CHECK_EQ(s.describe(), std::string("Weekends at 09:00"));
    s.days = {1, 5};
    CHECK_EQ(s.describe(), std::string("Every Mon, Fri at 09:00"));
    s.kind = "hourly"; s.minute = 15;
    CHECK_EQ(s.next_after(mon0730, plus1), (int64_t)1796631300000LL);   // 09:15 local
    CHECK_EQ(s.describe(), std::string("Every hour at :15"));
    s.kind = "interval"; s.every = 30;
    CHECK_EQ(s.next_after(mon0730, plus1), mon0730 + 30 * 60000);
    CHECK_EQ(s.describe(), std::string("Every 30 minutes"));
    s.every = 5;
    std::string err;
    CHECK(!s.valid(&err));
    s.kind = "once"; s.at = mon0730;
    CHECK_EQ(s.next_after(mon0830, plus1), (int64_t)0);
    s.kind = "weekly"; s.days.clear();
    CHECK(!s.valid(&err));

    // The list: created, changed, run, kept across restarts, removed.
    const std::string file = "/switch/OpenCodeNX/automations.json";
    vfs::remove_file(file);
    {
        Engine e;
        e.init("/switch/OpenCodeNX", "/");
        Automations& au = e.automations();
        au.offset = plus1;
        au.clock_ticks = false;
        Automation a;
        CHECK(!au.create(Json::parse_or(R"({"prompt":"  ","schedule":{"kind":"daily"}})"), a, &err, mon0730));
        CHECK(!au.create(Json::parse_or(R"({"prompt":"x","schedule":{"kind":"yearly"}})"), a, &err, mon0730));
        CHECK(au.create(Json::parse_or(R"({"prompt":"Check the SD card's free space\nand tell me","schedule":{"kind":"daily","hour":9,"minute":0}})"), a, &err, mon0730));
        CHECK_EQ(a.name, std::string("Check the SD card's free space"));
        CHECK_EQ(a.next_run, (int64_t)1796630400000LL);
        CHECK(au.update(a.id, Json::parse_or(R"({"status":"paused"})"), a, &err, mon0730));
        CHECK_EQ(a.next_run, (int64_t)0);
        au.tick(1796630400000LL + 1000);   // paused: nothing runs
        CHECK(au.get(a.id, a));
        CHECK_EQ(a.runs, 0);
        CHECK(au.update(a.id, Json::parse_or(R"({"status":"active"})"), a, &err, mon0730));
        // Due: it starts a session and plans tomorrow.
        size_t before = e.list_sessions().size();
        au.tick(1796630400000LL + 1000);
        CHECK(au.get(a.id, a));
        CHECK_EQ(a.runs, 1);
        CHECK_EQ(a.next_run, (int64_t)1796716800000LL);
        CHECK(!a.session_id.empty());
        CHECK_EQ(e.list_sessions().size(), before + 1);
        std::string sid;
        CHECK(au.run_now(a.id, &sid, &err, mon0830));
        CHECK(!sid.empty() && sid != a.session_id);
        for (auto& x : e.list_sessions()) e.abort(x.id);
        e.delete_session(a.session_id);
        e.delete_session(sid);
    }
    {
        Engine e;
        e.init("/switch/OpenCodeNX", "/");
        auto list = e.automations().list();
        CHECK_EQ(list.size(), (size_t)1);
        if (!list.empty()) {
            CHECK_EQ(list[0].runs, 2);
            CHECK(e.automations().remove(list[0].id));
        }
        CHECK(e.automations().list().empty());
    }
    vfs::remove_file(file);
}

TEST(keyboard_layouts) {
    using namespace oc::kb;
    CHECK(builtin_layouts().size() >= 18);
    const Layout* fr = find_layout("fr-azerty", {});
    CHECK(fr != nullptr);
    if (fr) {
        CHECK_EQ(fr->rows[0][0].out, std::string("a"));
        CHECK_EQ(fr->currency, std::string("€"));
    }
    const Layout* tr = find_layout("tr", {});
    CHECK(tr != nullptr);
    if (tr) {
        CHECK_EQ(tr->rows[0][7].typed(true), std::string("I"));    // ı → I
        CHECK_EQ(tr->rows[1][10].typed(true), std::string("İ"));   // i → İ
    }
    const Layout* ko = find_layout("ko", {});
    CHECK(ko && ko->compose == "hangul");
    if (ko) CHECK_EQ(ko->rows[0][0].typed(true), std::string("ㅃ"));
    CHECK(find_layout("nope", {}) == nullptr);
    auto sym = symbol_page(0, "£");
    CHECK_EQ(sym[1][6].out, std::string("£"));
    CHECK_EQ(sym[0].size(), (size_t)10);
    CHECK(!code_row().empty());

    // Every built-in layout: a unique id, 3 to 5 rows of at most 14 keys that
    // type something, with and without shift.
    std::vector<std::string> ids;
    for (const auto& L : builtin_layouts()) {
        CHECK(std::find(ids.begin(), ids.end(), L.id) == ids.end());
        ids.push_back(L.id);
        CHECK(!L.name.empty());
        CHECK(!L.space.empty());
        CHECK(L.rows.size() >= 3 && L.rows.size() <= 5);
        for (const auto& r : L.rows) {
            CHECK(!r.empty() && r.size() <= 14);
            for (const auto& k : r) {
                CHECK(!k.out.empty());
                CHECK(!k.typed(true).empty());
                if (L.compose == "hangul") CHECK_EQ(hangul_add("", k.out), k.out);   // every key is a letter that composes
            }
        }
        CHECK(find_layout(L.id, {}) == &L);
    }
    CHECK_EQ(layout_for_language("fr"), std::string("fr-azerty"));
    CHECK_EQ(layout_for_language("en-GB"), std::string("en-gb"));
    CHECK_EQ(layout_for_language("ja"), std::string("ja"));
    CHECK_EQ(layout_for_language("zh-CN"), std::string("en-us"));

    CHECK_EQ(upper("éàçñ"), std::string("ÉÀÇÑ"));
    CHECK_EQ(upper("straße"), std::string("STRAßE"));
    CHECK_EQ(upper("привет"), std::string("ПРИВЕТ"));
    CHECK_EQ(upper("ёґ"), std::string("ЁҐ"));
    CHECK_EQ(upper("ςάλφα"), std::string("ΣΆΛΦΑ"));
    CHECK_EQ(upper("łžő"), std::string("ŁŽŐ"));
    CHECK_EQ(upper("ㅂ1"), std::string("ㅂ1"));

    auto e = accents_for("e");
    CHECK(std::find(e.begin(), e.end(), "é") != e.end());
    auto E = accents_for("E");
    CHECK(std::find(E.begin(), E.end(), "É") != E.end());
    CHECK(accents_for("q").empty());

    Layout l;
    std::string err;
    Json j = Json::parse_or(R"({"id":"my-kb","name":"Mine","currency":"€","rows":["azer",[{"out":"q","more":["ǫ"]},"s",{"out":"ß","shift":"ẞ","w":1.5}]]})");
    CHECK(parse_layout(j, l, &err));
    CHECK_EQ(l.rows.size(), (size_t)2);
    CHECK_EQ(l.rows[1][0].more.size(), (size_t)1);
    CHECK_EQ(l.rows[1][2].typed(true), std::string("ẞ"));
    CHECK(l.custom);
    CHECK(!parse_layout(Json::parse_or(R"({"id":"bad id","rows":["a"]})"), l, &err));
    CHECK(!parse_layout(Json::parse_or(R"({"id":"x","rows":[]})"), l, &err));
    CHECK(!parse_layout(Json::parse_or(R"({"id":"x","compose":"emoji","rows":["a"]})"), l, &err));
    CHECK(!parse_layout(Json::parse_or(R"({"id":"x","rows":[[{"label":"?"}]]})"), l, &err));

    vfs::mkdirs("/switch/OpenCodeNX/keyboards");
    vfs::write_file_atomic("/switch/OpenCodeNX/keyboards/a.json", R"({"id":"fr-azerty","name":"Mon AZERTY","rows":["azertyuiop"]})");
    vfs::write_file_atomic("/switch/OpenCodeNX/keyboards/b.json", "{not json");
    vfs::write_file_atomic("/switch/OpenCodeNX/keyboards/c.txt", "ignored");
    std::vector<std::string> errs;
    auto custom = load_custom("/switch/OpenCodeNX/keyboards", &errs);
    CHECK_EQ(custom.size(), (size_t)1);
    CHECK_EQ(errs.size(), (size_t)1);
    const Layout* mine = find_layout("fr-azerty", custom);
    CHECK(mine && mine->name == "Mon AZERTY");   // a custom layout replaces a built-in one
}

TEST(keyboard_editor) {
    using namespace oc::kb;
    Editor e;
    e.insert("héllo");
    CHECK_EQ(e.cur, e.text.size());
    e.left();
    e.left();
    e.left();
    e.left();
    CHECK_EQ(e.cur, (size_t)1);   // after h; é is 2 bytes
    e.right();
    CHECK_EQ(e.cur, (size_t)3);
    e.backspace();
    CHECK_EQ(e.text, std::string("hllo"));
    e.insert("e");
    CHECK_EQ(e.text, std::string("hello"));
    e.end();
    e.insert(" world");
    e.word_left(true);
    CHECK_EQ(e.selected(), std::string("world"));
    e.insert("there");
    CHECK_EQ(e.text, std::string("hello there"));
    CHECK_EQ(e.word_before(), std::string("there"));
    e.replace_word("friend");
    CHECK_EQ(e.text, std::string("hello friend"));
    CHECK(e.undo());
    CHECK(e.text != "hello friend");
    CHECK(e.redo());
    CHECK_EQ(e.text, std::string("hello friend"));
    e.select_all();
    e.backspace();
    CHECK(e.empty());

    e.set("ab\ncdef\ng");
    e.move_to(6);   // cd|ef... column 3 on line 2 ("cde|f")
    e.up();
    CHECK_EQ(e.cur, (size_t)2);   // end of "ab"
    e.move_to(5);
    e.down();
    CHECK_EQ(e.cur, (size_t)9);   // end of "g"
    e.home();
    CHECK_EQ(e.cur, (size_t)8);
    e.set("say @src/ma");
    CHECK_EQ(e.word_before("/@."), std::string("@src/ma"));
    e.replace_word("@src/main.cpp", "/@.");
    CHECK_EQ(e.text, std::string("say @src/main.cpp"));
    e.set("x");
    e.move_to(0);
    e.del();
    CHECK(e.empty());
}

TEST(editor_changes) {
    using namespace oc::kb;
    Editor e;
    e.set("one\ntwo\nthree");
    uint64_t r = e.rev;
    CHECK_EQ(e.changed_from, (size_t)0);
    e.changed_from = Editor::npos;
    e.move_to(5);
    CHECK_EQ(e.rev, r);                      // moving isn't a change
    e.insert("X");
    CHECK(e.rev > r);
    CHECK_EQ(e.changed_from, (size_t)5);
    e.changed_from = Editor::npos;
    e.move_to(9);
    e.backspace();
    CHECK_EQ(e.changed_from, (size_t)8);
    e.changed_from = Editor::npos;
    e.undo();
    CHECK_EQ(e.changed_from, (size_t)0);
    // A big text keeps fewer undo steps (24 MB at most).
    Editor big;
    big.set(std::string(5u << 20, 'a'));
    for (int i = 0; i < 12; i++) {
        big.move_to(0);
        big.insert("b");
        big.undo();
        big.redo();   // each redo/undo pair makes a fresh snapshot below
    }
    int steps = 0;
    while (big.undo() && steps < 100) steps++;
    CHECK(steps >= 1 && steps <= 6);
}

TEST(syntax_colours) {
    using namespace oc::syntax;
    auto toks = [](const std::string& lang, const std::string& line, uint8_t st = 0, uint8_t* out_st = nullptr) {
        std::vector<Span> v;
        uint8_t o = oc::syntax::line(lang, line, st, v);
        if (out_st) *out_st = o;
        std::string r;
        for (const auto& s : v) {
            static const char* names[] = {"text", "kw", "type", "lit", "str", "num", "com", "key", "sec",
                                          "code", "emph", "link", "add", "del", "hunk", "meta"};
            r += std::string(names[(int)s.tok]) + ":" + line.substr(s.start, s.len) + " ";
        }
        return r;
    };
    CHECK_EQ(lang_for_path("/switch/a/config.json"), std::string("json"));
    CHECK_EQ(lang_for_path("/atmosphere/config/system_settings.ini"), std::string("ini"));
    CHECK_EQ(lang_for_path("/x/main.LUA"), std::string("lua"));
    CHECK_EQ(lang_for_path("/x/run", "#!/bin/sh"), std::string("shell"));
    CHECK_EQ(lang_for_path("/x/tool", "#!/usr/bin/env python3"), std::string("python"));
    CHECK_EQ(lang_for_path("/x/notes.txt"), std::string("text"));
    CHECK_EQ(lang_name("c"), std::string("C/C++"));
    CHECK_EQ(toks("json", R"(  "size": 16, "on": true, "name": "x")"),
             std::string(R"(key:"size" num:16 key:"on" lit:true key:"name" str:"x" )"));
    CHECK_EQ(toks("c", "#include <stdio.h>"), std::string("meta:#include str:<stdio.h> "));
    CHECK_EQ(toks("c", "int x = 0x1F; // hi"), std::string("type:int num:0x1F com:// hi "));
    uint8_t st = 0;
    CHECK_EQ(toks("c", "a /* open", 0, &st), std::string("com:/* open "));
    CHECK(st != 0);
    CHECK_EQ(toks("c", "still */ return 1;", st, &st), std::string("com:still */ kw:return num:1 "));
    CHECK_EQ(st, 0);
    CHECK_EQ(toks("lua", "local t = {} -- note"), std::string("kw:local com:-- note "));
    CHECK_EQ(toks("lua", "--[[ long", 0, &st), std::string("com:--[[ long "));
    CHECK(st != 0);
    CHECK_EQ(toks("lua", "comment ]] x = nil", st, &st), std::string("com:comment ]] lit:nil "));
    CHECK_EQ(toks("python", "def f(x): return None  # c"), std::string("kw:def kw:return lit:None com:# c "));
    CHECK_EQ(toks("python", "s = \"\"\"doc", 0, &st), std::string("str:\"\"\"doc "));
    CHECK(st != 0);
    CHECK_EQ(toks("python", "end\"\"\" + 1", st, &st), std::string("str:end\"\"\" num:1 "));
    CHECK_EQ(toks("js", "const s = `a ${b}`;"), std::string("kw:const str:`a ${b}` "));
    CHECK_EQ(toks("shell", "echo $HOME # x"), std::string("type:echo key:$HOME com:# x "));
    CHECK_EQ(toks("shell", "a#b"), std::string(""));   // # inside a word isn't a comment
    CHECK_EQ(toks("ini", "[usb]"), std::string("sec:[usb] "));
    CHECK_EQ(toks("ini", "usb30_force_enabled = u8!0x1 ; on"), std::string("key:usb30_force_enabled num:0x1 com:; on "));
    CHECK_EQ(toks("ini", "autoboot=0"), std::string("key:autoboot num:0 "));
    CHECK_EQ(toks("yaml", "name: \"Lumen\" # app"), std::string("key:name str:\"Lumen\" com:# app "));
    CHECK_EQ(toks("markdown", "# Title"), std::string("sec:# Title "));
    CHECK_EQ(toks("markdown", "- use `A` to **paint**"), std::string("meta:- code:`A` emph:**paint** "));
    CHECK_EQ(toks("markdown", "```lua", 0, &st), std::string("code:```lua "));
    CHECK_EQ(toks("markdown", "local x", st, &st), std::string("code:local x "));
    CHECK_EQ(toks("markdown", "```", st, &st), std::string("code:``` "));
    CHECK_EQ(st, 0);
    CHECK_EQ(toks("diff", "@@ -1,2 +1,3 @@"), std::string("hunk:@@ -1,2 +1,3 @@ "));
    CHECK_EQ(toks("diff", "+added"), std::string("add:+added "));
    CHECK_EQ(toks("diff", "--- a/x"), std::string("meta:--- a/x "));
    CHECK_EQ(toks("text", "anything \"here\""), std::string(""));
    // Nothing runs past the end of a line, whatever is in it.
    std::vector<Span> v;
    for (const char* lang : {"c", "js", "lua", "python", "shell", "json", "ini", "yaml", "markdown", "diff"})
        for (const char* l : {"\"", "'", "`", "/*", "--[[", "[[", "\"\"\"", "$", "${", "@", "#", "[", "0x", "1e", "**", "\\"}) {
            v.clear();
            oc::syntax::line(lang, l, 0, v);
            bool ok = true;
            for (const auto& sp : v) ok &= sp.start + sp.len <= strlen(l) && sp.len > 0;
            CHECK(ok);
        }
}

TEST(keyboard_compose) {
    using namespace oc::kb;
    CHECK_EQ(hangul_add("", "ㄱ"), std::string("ㄱ"));
    CHECK_EQ(hangul_add("ㄱ", "ㅏ"), std::string("가"));
    CHECK_EQ(hangul_add("가", "ㄴ"), std::string("간"));
    CHECK_EQ(hangul_add("간", "ㅏ"), std::string("가나"));
    CHECK_EQ(hangul_add("갈", "ㄱ"), std::string("갉"));
    CHECK_EQ(hangul_add("갉", "ㅏ"), std::string("갈가"));
    CHECK_EQ(hangul_add("고", "ㅏ"), std::string("과"));
    CHECK_EQ(hangul_add("가", "ㄸ"), std::string("가ㄸ"));   // not a final
    CHECK_EQ(hangul_add("a", "ㄱ"), std::string("aㄱ"));
    CHECK_EQ(hangul_remove("갉"), std::string("갈"));
    CHECK_EQ(hangul_remove("간"), std::string("가"));
    CHECK_EQ(hangul_remove("과"), std::string("고"));
    CHECK_EQ(hangul_remove("가"), std::string("ㄱ"));
    CHECK_EQ(hangul_remove("ㄱ"), std::string(""));

    Editor e;
    for (const char* j : {"ㅎ", "ㅏ", "ㄴ", "ㄱ", "ㅡ", "ㄹ"}) e.compose(j, "hangul", false);
    CHECK_EQ(e.text, std::string("한글"));
    e.compose_backspace("hangul");
    CHECK_EQ(e.text, std::string("한그"));
    e.compose_backspace("hangul");
    e.compose_backspace("hangul");
    CHECK_EQ(e.text, std::string("한"));

    std::string rest;
    CHECK_EQ(romaji_to_kana("ka", rest, false), std::string("か"));
    CHECK(rest.empty());
    CHECK_EQ(romaji_to_kana("k", rest, false), std::string(""));
    CHECK_EQ(rest, std::string("k"));
    CHECK_EQ(romaji_to_kana("kk", rest, false), std::string("っ"));
    CHECK_EQ(rest, std::string("k"));
    CHECK_EQ(romaji_to_kana("nt", rest, false), std::string("ん"));
    CHECK_EQ(rest, std::string("t"));
    CHECK_EQ(romaji_to_kana("shi", rest, true), std::string("シ"));
    Editor k;
    for (const char* c : {"n", "i", "h", "o", "n", "g", "o"}) k.compose(c, "kana", false);
    CHECK_EQ(k.text, std::string("にほんご"));
    k.clear();
    for (const char* c : {"t", "o", "k", "y", "o", "-"}) k.compose(c, "kana", true);
    CHECK_EQ(k.text, std::string("トキョー"));

    WordBank w;
    w.add_text("refactor the parser, then refactor the lexer and rerun the tests");
    auto c = w.complete("ref");
    CHECK(!c.empty() && c[0] == "refactor");
    CHECK_EQ(w.complete("Pa").size(), (size_t)1);
    CHECK_EQ(w.complete("Pa")[0], std::string("Parser"));
    CHECK(w.complete("").empty());
}

// Every log is in logs/: the ones an older version kept elsewhere move
// there when the app starts, folders made ahead of use go while empty, and
// the sysmodule's folder from before it was named OpenCodeNX goes.
TEST(logs_folder_and_tidy_data) {
    const std::string d = "/ltidy/data";
    vfs::remove_tree("/ltidy");
    CHECK(vfs::write_file(d + "/exit.log", "1 closing\n"));
    CHECK(vfs::write_file(d + "/server.log", "port 4096: open again\n"));
    CHECK(vfs::write_file(d + "/console-control.log", "It is running but doesn't answer\n"));
    CHECK(vfs::write_file(d + "/agentd/agentd.log", "chat on port 4096\n"));
    CHECK(vfs::write_file(d + "/sysmodule/web.log", "started\n"));
    CHECK(vfs::write_file(d + "/sysmodule/web.log.1", "older\n"));
    CHECK(vfs::write_file(d + "/overlay.log", "shown\n"));
    CHECK(vfs::write_file(d + "/logs/overlay.log", "newer overlay\n"));   // already there: the old one goes
    for (const char* sub : {"/plans", "/exports", "/cache", "/snapshots", "/tool-output"}) CHECK(vfs::mkdirs(d + sub));
    CHECK(vfs::write_file(d + "/apps/mine/main.lua", "print(1)\n"));   // not empty: it stays
    CHECK(vfs::write_file(d + "/ocnxd/search.bin", "x"));
    {
        Engine e;
        CHECK(e.init(d, "/"));
        e.shutdown();
    }
    std::string t;
    CHECK(vfs::read_file(d + "/logs/exit.log", t) && t == "1 closing\n");
    CHECK(vfs::read_file(d + "/logs/server.log", t) && contains(t, "open again"));
    CHECK(vfs::read_file(d + "/logs/console-control.log", t) && contains(t, "doesn't answer"));
    CHECK(vfs::read_file(d + "/logs/agentd.log", t) && contains(t, "chat on port"));
    CHECK(vfs::read_file(d + "/logs/sysmodule.log", t) && t == "started\n");
    CHECK(vfs::read_file(d + "/logs/sysmodule.log.1", t) && t == "older\n");
    CHECK(vfs::read_file(d + "/logs/overlay.log", t) && t == "newer overlay\n");
    for (const char* old : {"/exit.log", "/server.log", "/console-control.log", "/agentd/agentd.log", "/sysmodule/web.log",
                            "/sysmodule/web.log.1", "/overlay.log"})
        CHECK(!vfs::exists(d + old));
    for (const char* sub : {"/plans", "/exports", "/cache", "/snapshots", "/tool-output", "/ocnxd"}) CHECK(!vfs::exists(d + sub));
    CHECK(vfs::is_file(d + "/apps/mine/main.lua"));
    for (const char* sub : {"/sessions", "/agents", "/commands", "/skills", "/logs"}) CHECK(vfs::is_dir(d + sub));
    vfs::remove_tree("/ltidy");
}

TEST(session_index_and_saves) {
    const std::string dir = "/switch/OpenCodeNX/sessions";
    std::string sid;
    {
        Engine e;
        e.init("/switch/OpenCodeNX", "/");
        sid = e.create_session("", "Index test");
        CHECK(e.rename_session(sid, "Renamed in the background"));
        e.flush_saves();
        // Written compact, and the index knows it without reading the file.
        std::string text;
        CHECK(vfs::read_file(dir + "/" + sid + ".json", text));
        CHECK(text.find('\n') == std::string::npos);
        CHECK(contains(text, "Renamed in the background"));
        bool found = false;
        for (const auto& s : e.list_sessions())
            if (s.id == sid) found = s.title == "Renamed in the background";
        CHECK(found);
        CHECK(vfs::is_file(dir + "/sessions.index"));
    }
    // A fresh store reads the index; a file changed outside it is read again.
    SessionStore store;
    store.set_dir(dir);
    SessionInfo s;
    CHECK(store.load(sid, s));
    CHECK_EQ(s.title, std::string("Renamed in the background"));
    s.title = "Changed outside";
    s.messages.push_back(MessageInfo{});
    CHECK(vfs::write_file(dir + "/" + sid + ".json", s.to_json(true).dump(2)));
    bool changed = false;
    for (const auto& x : store.list())
        if (x.id == sid) changed = x.title == "Changed outside" && x.message_count == 1;
    CHECK(changed);
    // A removed file leaves the list and the index.
    CHECK(vfs::remove_file(dir + "/" + sid + ".json"));
    bool gone = true;
    for (const auto& x : store.list())
        if (x.id == sid) gone = false;
    CHECK(gone);
    std::string idx;
    vfs::read_file(dir + "/sessions.index", idx);
    CHECK(!contains(idx, sid));
    // Read in full once, the list comes from the index: the names alone show
    // a session added outside (read then) or removed; a file rewritten
    // outside is read again at the next full read (rescan, or kRescanMs).
    SessionInfo n;
    n.id = "ses_listed_from_names";
    n.title = "Copied in";
    n.created = n.updated = 1;
    CHECK(vfs::write_file(dir + "/" + n.id + ".json", n.to_json(true).dump()));
    auto title_of = [&](const std::string& id) {
        for (const auto& x : store.list())
            if (x.id == id) return x.title;
        return std::string("(not listed)");
    };
    CHECK_EQ(title_of(n.id), std::string("Copied in"));
    n.title = "Rewritten outside";
    CHECK(vfs::write_file(dir + "/" + n.id + ".json", n.to_json(true).dump(2)));
    CHECK_EQ(title_of(n.id), std::string("Copied in"));
    store.rescan();
    CHECK_EQ(title_of(n.id), std::string("Rewritten outside"));
    CHECK(vfs::remove_file(dir + "/" + n.id + ".json"));
    CHECK_EQ(title_of(n.id), std::string("(not listed)"));
    // Written through the store, it's listed as written without a full read.
    SessionInfo w;
    w.id = "ses_written_through";
    w.title = "Through the store";
    w.created = w.updated = 2;
    CHECK(store.save(w));
    CHECK_EQ(title_of(w.id), std::string("Through the store"));
    CHECK(store.remove(w.id));
    CHECK_EQ(title_of(w.id), std::string("(not listed)"));
}

// The console's Y shows the list at once from what the store knows (its
// index file, what it wrote since), without reading the folder: the folder
// is read off the UI thread, and *fresh says when that isn't needed.
TEST(session_list_cached) {
    const std::string dir = "/switch/OpenCodeNX/test-cached-list";
    vfs::remove_tree(dir);
    vfs::mkdirs(dir);
    {
        SessionStore st;
        st.set_dir(dir);
        for (int i = 0; i < 3; i++) {
            SessionInfo s;
            s.id = "ses_cached_" + std::to_string(i);
            s.title = "Chat " + std::to_string(i);
            s.created = s.updated = 10 + i;
            CHECK(st.save(s));
        }
        st.flush_index();
    }
    SessionStore store;
    store.set_dir(dir);
    // A session copied in: only a read of the folder finds it.
    SessionInfo c;
    c.id = "ses_cached_copied";
    c.title = "Copied in";
    c.created = c.updated = 50;
    CHECK(vfs::write_file(dir + "/" + c.id + ".json", c.to_json(true).dump()));
    bool fresh = true;
    auto quick = store.cached(&fresh);
    CHECK(!fresh);
    CHECK_EQ(quick.size(), (size_t)3);
    if (quick.size() == 3) CHECK_EQ(quick[0].title, std::string("Chat 2"));   // newest first
    auto full = store.list();
    CHECK_EQ(full.size(), (size_t)4);
    quick = store.cached(&fresh);
    CHECK(fresh);
    CHECK_EQ(quick.size(), (size_t)4);
    if (!quick.empty()) CHECK_EQ(quick[0].title, std::string("Copied in"));
    // Written through the store: listed at once.
    SessionInfo w;
    w.id = "ses_cached_new";
    w.title = "Just written";
    w.created = w.updated = 60;
    CHECK(store.save(w));
    quick = store.cached(&fresh);
    CHECK_EQ(quick.size(), (size_t)5);
    if (!quick.empty()) CHECK_EQ(quick[0].title, std::string("Just written"));
    // The engine's list on top of it: fresher titles of open sessions.
    {
        Engine e;
        e.init("/switch/OpenCodeNX/test-cached-engine", "/");
        std::string sid = e.create_session("", "Open here");
        bool f2 = false;
        bool found = false;
        for (const auto& s : e.cached_sessions(false, &f2))
            if (s.id == sid) found = s.title == "Open here";
        CHECK(found);
    }
    vfs::remove_tree(dir);
    vfs::remove_tree("/switch/OpenCodeNX/test-cached-engine");
}

// Asking whether a chat works doesn't read its file (the session list asks
// it of every chat), and preload reads one beside the rest of the engine.
TEST(session_preload) {
    const std::string data = "/switch/OpenCodeNX/test-preload";
    vfs::remove_tree(data);
    std::string a, b;
    {
        Engine e;
        e.init(data, "/");
        a = e.create_session("", "First");
        b = e.create_session("", "Second");
        CHECK(e.in_memory(a));
        e.flush_saves();
    }
    Engine e;
    e.init(data, "/");
    CHECK_EQ(e.list_sessions().size(), (size_t)2);
    CHECK(!e.busy(a) && !e.busy(b) && !e.busy("ses_none"));
    CHECK(!e.in_memory(a) && !e.in_memory(b));
    CHECK(e.preload(a));
    CHECK(e.in_memory(a) && !e.in_memory(b));
    SessionInfo s;
    CHECK(e.session_copy(a, s));
    CHECK_EQ(s.title, std::string("First"));
    // Loaded this way it is saved as any other.
    CHECK(e.rename_session(a, "First, renamed"));
    e.flush_saves();
    CHECK(e.preload(a));   // already there: what's in memory stays
    CHECK(e.session_copy(a, s));
    CHECK_EQ(s.title, std::string("First, renamed"));
    CHECK(!e.preload("ses_none") && !e.preload(""));
    // Opened from several threads at once: one chat, not several.
    std::vector<std::thread> ts;
    std::atomic<int> ok{0};
    for (int i = 0; i < 6; i++)
        ts.emplace_back([&, i] {
            SessionInfo c;
            if (i % 2 ? e.preload(b) : e.session_copy(b, c)) ok++;
        });
    for (auto& t : ts) t.join();
    CHECK_EQ(ok.load(), 6);
    CHECK(e.rename_session(b, "Second, renamed"));
    e.flush_saves();
    {
        Engine again;
        again.init(data, "/");
        CHECK(again.preload(a) && again.preload(b));
        CHECK(again.session_copy(a, s));
        CHECK_EQ(s.title, std::string("First, renamed"));
        CHECK(again.session_copy(b, s));
        CHECK_EQ(s.title, std::string("Second, renamed"));
    }
    vfs::remove_tree(data);
}

// Tool images live in files of their own: a session file with them inside
// is read a piece at a time (the chat agent has a few MB), its images move
// out, and the list never reads its messages.
TEST(session_blobs) {
    std::string root = "/switch/OpenCodeNX/test-blobs";
    vfs::remove_tree(root);
    std::string dir = root + "/sessions";
    vfs::mkdirs(dir);
    SessionStore store;
    store.set_dir(dir);
    std::string pic(300000, 'A');
    for (size_t i = 0; i < pic.size(); i += 7) pic[i] = 'x';
    pic += "/+==";
    SessionInfo s;
    s.id = "ses_blob";
    s.title = "Pictures";
    s.log_gen = 3;
    MessageInfo u;
    u.id = "msg_u";
    u.role = "user";
    Part fp;
    fp.id = "prt_f";
    fp.type = "file";
    fp.mime = "image/png";
    fp.path = "a.png";
    fp.data = std::string(9000, 'B');
    u.parts.push_back(fp);
    MessageInfo a;
    a.id = "msg_a";
    a.role = "assistant";
    Part tp;
    tp.id = "prt_t";
    tp.type = "tool";
    tp.tool = "console";
    tp.state.status = "completed";
    tp.state.output = "Screenshot attached";
    Json att = Json::array();
    att.push_back(Json::object().set("mime", "image/jpeg").set("data", pic));
    att.push_back(Json::object().set("mime", "image/png").set("data", "c21hbGw="));
    tp.state.metadata = Json::object();
    tp.state.metadata["attachments"] = att;
    a.parts.push_back(tp);
    s.messages = {u, a};
    // As an older app wrote it: the image inline, indented, with an escape.
    std::string text = s.to_json(true).dump(2);
    size_t at = text.find("/+==");
    CHECK(at != std::string::npos);
    text.replace(at, 1, "\\/");
    CHECK(vfs::write_file(dir + "/ses_blob.json", text));

    // Listed without reading the messages.
    bool listed = false;
    for (const auto& x : store.list())
        if (x.id == "ses_blob") listed = x.title == "Pictures" && x.message_count == 2;
    CHECK(listed);

    SessionInfo l;
    CHECK(store.load("ses_blob", l));
    CHECK(l.blobs_moved);
    CHECK_EQ(l.messages.size(), (size_t)2);
    CHECK_EQ(l.messages[0].parts[0].data.size(), (size_t)9000);   // the user's own picture stays
    const Json& atts = l.messages[1].parts[0].state.metadata["attachments"];
    CHECK_EQ(atts.size(), (size_t)2);
    std::string name = atts[0]["blob"].str();
    CHECK(!name.empty() && !atts[0].has("data"));
    CHECK_EQ(atts[1]["data"].str(), std::string("c21hbGw="));   // small: kept
    CHECK(vfs::is_file(root + "/blobs/" + name));
    std::string back;
    CHECK(store.get_blob(name, back));
    CHECK(back == pic);
    CHECK(!store.get_blob("ses_blob/../../auth.json", back));
    CHECK(!store.get_blob("../x/0123456789abcdef.b64", back));

    // Written again, the file is small and reads as is.
    CHECK(store.save(l));
    std::string small;
    CHECK(vfs::read_file(dir + "/ses_blob.json", small));
    CHECK(small.size() < 20000);
    SessionInfo l2;
    CHECK(store.load("ses_blob", l2));
    CHECK(!l2.blobs_moved);
    CHECK_EQ(l2.messages[1].parts[0].state.metadata["attachments"][0]["blob"].str(), name);

    // put_blob names a picture after what it holds.
    std::string n1, n2;
    CHECK(store.put_blob("ses_blob", "aGVsbG8=", n1));
    CHECK(store.put_blob("ses_blob", "aGVsbG8=", n2));
    CHECK_EQ(n1, n2);
    CHECK(store.get_blob(n1, back) && back == "aGVsbG8=");
    CHECK(!store.put_blob("../etc", "aGVsbG8=", n1));

    // A cut-short file doesn't open.
    CHECK(vfs::write_file(dir + "/ses_cut.json", text.substr(0, 200000)));
    SessionInfo cut;
    CHECK(!store.load("ses_cut", cut));

    // Removing the session takes its pictures.
    CHECK(store.remove("ses_blob"));
    CHECK(!vfs::exists(root + "/blobs/ses_blob"));

    // The engine writes a session again once it moved its pictures out.
    {
        Engine e;
        e.init(root, "/");
        CHECK(vfs::write_file(dir + "/ses_blob.json", text));
        SessionInfo c;
        CHECK(e.session_copy("ses_blob", c));
        e.flush_saves();
        std::string after;
        CHECK(vfs::read_file(dir + "/ses_blob.json", after));
        CHECK(after.size() < 20000 && contains(after, "\"blob\""));
        CHECK(!contains(after, "AAAAAAA"));
    }
    vfs::remove_tree(root);
}

TEST(session_log_replay) {
    std::string dir = "/switch/OpenCodeNX/test-log-sessions";
    vfs::remove_tree(dir);
    vfs::mkdirs(dir);
    SessionStore store;
    store.set_dir(dir);
    SessionInfo s;
    s.id = "ses_log";
    s.title = "Before";
    s.log_gen = 5;
    for (int i = 1; i <= 2; i++) {
        MessageInfo m;
        m.id = "msg_" + std::to_string(i);
        m.role = i == 1 ? "user" : "assistant";
        Part p;
        p.id = "prt_" + std::to_string(i);
        p.type = "text";
        p.text = "text " + std::to_string(i);
        m.parts.push_back(p);
        s.messages.push_back(m);
    }
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    SessionInfo head = s;
    head.title = "After";
    MessageInfo m2 = s.messages[1];
    m2.parts[0].text = "text 2, streamed further";
    MessageInfo m3 = s.messages[1];
    m3.id = "msg_3";
    m3.parts[0].text = "a new message";
    std::string lines = "{\"g\":5,\"s\":" + head.to_json(false, true).dump() + "}\n" +
                        "{\"g\":5,\"m\":" + m2.to_json().dump() + "}\n" +
                        "{\"g\":4,\"m\":" + m3.to_json().dump() + "}\n" +   // an older generation: skipped
                        "{\"g\":5,\"m\":" + m3.to_json().dump() + "}\n" +
                        "{\"g\":5,\"s\":{\"title\":\"cut sh";              // a crash mid-line
    CHECK(store.append(s.id, lines, SessionStore::summary(head)));
    SessionInfo back;
    CHECK(store.load(s.id, back));
    CHECK_EQ(back.title, std::string("After"));
    CHECK_EQ(back.messages.size(), (size_t)3);
    CHECK_EQ(back.messages[1].parts[0].text, std::string("text 2, streamed further"));
    CHECK_EQ(back.messages[2].parts[0].text, std::string("a new message"));
    // A full write folds the log in and removes it.
    back.log_gen = 6;
    CHECK(store.write(back.id, back.to_json(true).dump(), SessionStore::summary(back)));
    CHECK(!vfs::exists(dir + "/ses_log.log"));
    SessionInfo again;
    CHECK(store.load(s.id, again));
    CHECK_EQ(again.messages.size(), (size_t)3);
    CHECK_EQ(again.title, std::string("After"));
    // The API's session object doesn't show the bookkeeping.
    CHECK(!again.to_json(false).has("logGen"));
    vfs::remove_tree(dir);
}

// A chat read lean (the chat agent's few MB): the messages come one at a
// time, long texts keep their start and end around a note (cut on whole
// characters and escapes), long lists their first items, the redo list stays
// in the file, and past the budget the oldest messages are squeezed, then
// left out. The user's chat was too big for the agent's 8 MB.
TEST(session_lean) {
    std::string dir = "/switch/OpenCodeNX/test-lean-sessions";
    vfs::remove_tree(dir);
    vfs::mkdirs(dir);
    SessionStore store;
    store.set_dir(dir);
    SessionInfo s;
    s.id = "ses_lean";
    s.title = "Heavy";
    s.log_gen = 7;
    // Accents, quotes, backslashes, newlines and emoji everywhere a cut may fall.
    std::string tricky;
    for (int i = 0; i < 4000; i++) tricky += i % 7 == 0 ? "é\"\\\n" : i % 11 == 0 ? "😀" : i % 13 == 0 ? "\t" : "ab";
    std::string big_out;
    for (int i = 0; i < 3000; i++) big_out += "line " + std::to_string(i) + "\n";
    Json many = Json::array();
    for (int i = 0; i < 100; i++) many.push_back(Json::object().set("n", i));
    for (int i = 0; i < 40; i++) {
        MessageInfo u;
        u.id = "msg_" + std::to_string(1000 + 2 * i);
        u.role = "user";
        Part t;
        t.type = "text";
        t.text = i == 0 ? tricky : "step " + std::to_string(i);
        u.parts.push_back(t);
        if (i == 1) {
            Part f;
            f.type = "file";
            f.mime = "image/png";
            f.path = "a.png";
            f.data = std::string(20000, 'Q');
            u.parts.push_back(f);
        }
        s.messages.push_back(u);
        MessageInfo a;
        a.id = "msg_" + std::to_string(1001 + 2 * i);
        a.role = "assistant";
        Part r;
        r.type = "reasoning";
        r.text = i == 39 ? "short thought" : std::string(6000, 'r');
        r.signature = "sig" + std::to_string(i);
        a.parts.push_back(r);
        for (int k = 0; k < 8; k++) {
            Part p;
            p.type = "tool";
            p.tool = "bash";
            p.call_id = "c" + std::to_string(i * 8 + k);
            p.state.status = "completed";
            p.state.title = "ls";
            p.state.input = Json::object().set("command", "ls " + std::to_string(k));
            p.state.output = big_out;
            p.state.metadata = Json::object().set("items", many);
            a.parts.push_back(p);
        }
        s.messages.push_back(a);
    }
    RedoEntry re;
    re.messages.push_back(s.messages[0]);
    s.redo.push_back(re);
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    // The log: a message changed, one added, one removed ("d"), and a text
    // written with \u escapes and surrogate pairs.
    std::string esc;
    for (int i = 0; i < 3000; i++) esc += i % 3 ? "\\u00e9" : "\\ud83d\\ude00";
    std::string lines = "{\"g\":7,\"m\":{\"id\":\"msg_1078\",\"role\":\"user\",\"time\":{\"created\":1},\"parts\":[{\"type\":\"text\",\"text\":\"step 39, changed\"}]}}\n"
                        "{\"g\":7,\"m\":{\"id\":\"msg_2000\",\"role\":\"user\",\"time\":{\"created\":2},\"parts\":[{\"type\":\"text\",\"text\":\"" + esc + "\"}]}}\n"
                        "{\"g\":7,\"d\":\"msg_1076\"}\n"
                        "{\"g\":6,\"d\":\"msg_1074\"}\n";   // another generation: skipped
    CHECK(store.append(s.id, lines, SessionStore::summary(s)));
    std::string esc_text = Json::parse_or("\"" + esc + "\"").str();
    std::string file_before;
    CHECK(vfs::read_file(dir + "/ses_lean.json", file_before));

    // Read whole: everything as it was, the log applied.
    SessionInfo whole;
    CHECK(store.load(s.id, whole));
    CHECK(!whole.lean && whole.dropped == 0);
    CHECK_EQ(whole.messages.size(), (size_t)80);   // 80 + 1 added - 1 removed
    CHECK(whole.messages[0].parts[0].text == tricky && whole.messages[3].parts[1].state.output == big_out);
    CHECK(whole.messages[3].parts[1].state.metadata["items"].size() == 100 && whole.messages[2].parts[1].data.size() == 20000);
    CHECK(!whole.message("msg_1076") && whole.message("msg_1074") && whole.message("msg_1078")->parts[0].text == "step 39, changed");
    CHECK(whole.messages.back().parts[0].text == esc_text && whole.redo.size() == 1);

    // Lean, within 3 MB more of memory (whole, it takes about 6).
    auto heads_and_tails = [](const std::string& got, const std::string& was) {
        size_t note = got.find(SessionStore::kLeftOut);
        if (note == std::string::npos) return got == was;
        size_t open = got.rfind("\n\n[... ", note), close = got.find("]\n\n", note);
        if (open == std::string::npos || close == std::string::npos) return false;
        std::string head = got.substr(0, open), tail = got.substr(close + 3);
        return utf8_valid(got) && was.compare(0, head.size(), head) == 0 && head.size() > 500 &&
               was.size() >= tail.size() && was.compare(was.size() - tail.size(), tail.size(), tail) == 0 && tail.size() > 100;
    };
    fflush(nullptr);
    pid_t pid = fork();
    if (pid == 0) {
        long kb = 0;
        if (FILE* f = fopen("/proc/self/status", "r")) {
            char line[256];
            while (fgets(line, sizeof line, f))
                if (strncmp(line, "VmData:", 7) == 0) kb = atol(line + 7);
            fclose(f);
        }
        struct rlimit rl;
        rl.rlim_cur = rl.rlim_max = (rlim_t)(kb + 3072) * 1024;
        setrlimit(RLIMIT_DATA, &rl);
        int bad = 0;
        try {
            SessionStore::Lean ln;
            ln.cut = 4096;
            ln.budget = 1u << 20;
            SessionInfo l;
            if (!store.load(s.id, l, nullptr, &ln)) _exit(100);
            if (!l.lean || l.messages.size() + l.dropped != 80 || !l.redo.empty() || !l.redo_left_out) bad |= 1;
            if (l.to_json(false, true).has("redo") || SessionStore::summary(l).message_count != 80) bad |= 2;
            const MessageInfo& last = l.messages.back();
            if (last.id != "msg_2000" || !last.cut || !heads_and_tails(last.parts[0].text, esc_text)) bad |= 4;
            const MessageInfo* m39 = l.message("msg_1079");
            // The newest turns: cut to 4 KB, not squeezed; lists to 64 items.
            if (!m39 || !m39->cut || m39->parts[0].signature != "" || m39->parts[0].text != "short thought" ||
                !heads_and_tails(m39->parts[1].state.output, big_out) || m39->parts[1].state.metadata["items"].size() != 64)
                bad |= 8;
            if (!l.message("msg_1078") || l.message("msg_1078")->parts[0].text != "step 39, changed" || l.message("msg_1078")->cut) bad |= 16;
            // The oldest: squeezed or left out.
            if (l.dropped == 0 && l.message("msg_1000") && l.message("msg_1000")->parts[0].text.size() > 1000) bad |= 32;
            for (const auto& m : l.messages)
                for (const auto& p : m.parts)
                    if (!utf8_valid(p.text) || !utf8_valid(p.state.output) || (p.type == "file" && !p.data.empty())) bad |= 64;
            if (l.message("msg_1076")) bad |= 128;
            // A small budget: only the last user's turn is kept whole.
            ln.budget = 1;
            SessionInfo tiny;
            if (!store.load(s.id, tiny, nullptr, &ln) || tiny.messages.empty() || tiny.messages[0].role != "user" ||
                tiny.messages.size() + tiny.dropped != 80)
                bad |= 256;
        } catch (...) {
            _exit(101);
        }
        _exit(bad);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status)) printf("lean read: status %d, exit %d\n", status, WEXITSTATUS(status));
    std::string file_now;
    CHECK(vfs::read_file(dir + "/ses_lean.json", file_now) && file_now == file_before);
    vfs::remove_tree(dir);
}

TEST(engine_template) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    CHECK_EQ(e.expand_template("Fix $1 then $2: $ARGUMENTS", "a \"b c\"", "/"), std::string("Fix a then b c: a \"b c\""));
    CHECK_EQ(e.expand_template("Files: !`echo hi`", "", "/"), std::string("Files: hi"));
    bool has_init = false;
    for (const auto& c : e.commands()) has_init |= c.name == "init";
    CHECK(has_init);
}

// ───────────────────────────── scrolling ─────────────────────────────

TEST(scroll_stick_speed) {
    using oc::ui::stick_speed;
    CHECK_EQ(stick_speed(0.1f), 0.0f);
    CHECK_EQ(stick_speed(-0.14f), 0.0f);
    CHECK_EQ(stick_speed(1.0f), 1800.0f);
    CHECK_EQ(stick_speed(-1.0f), -1800.0f);
    // A half push is much slower than half speed (the curve), and is not zero.
    float half = stick_speed(0.5f);
    CHECK(half > 0.0f && half < 400.0f);
}

TEST(scroll_stick_steps_like_a_dpad) {
    oc::ui::StickStepper st;
    // Full push: a step at once, nothing until the first delay, then fast repeats.
    CHECK_EQ(st.update(1.0f, 0), 1);
    CHECK(!st.repeat);
    CHECK_EQ(st.update(1.0f, 100), 0);
    CHECK_EQ(st.update(1.0f, 340), 1);
    CHECK(st.repeat);
    int steps = 2;
    for (int64_t t = 356; t <= 2340; t += 16) steps += st.update(1.0f, t) != 0;
    // Two seconds of full push: about 4 to 15 rows a second, never one per frame.
    CHECK(steps >= 8 && steps <= 32);
    // Letting go stops it; pushing down steps the other way.
    CHECK_EQ(st.update(0.0f, 2400), 0);
    CHECK_EQ(st.update(-0.9f, 2420), -1);
    // A light push repeats more slowly than a full one.
    oc::ui::StickStepper a, b;
    int na = 0, nb = 0;
    for (int64_t t = 0; t <= 3000; t += 16) {
        na += a.update(0.5f, t) != 0;
        nb += b.update(1.0f, t) != 0;
    }
    CHECK(na < nb);
    // Below the threshold nothing happens.
    oc::ui::StickStepper c;
    int nc = 0;
    for (int64_t t = 0; t <= 1000; t += 16) nc += c.update(0.3f, t) != 0;
    CHECK_EQ(nc, 0);
}

TEST(scroll_follows_finger_and_flings) {
    oc::ui::Scroller sc;
    sc.set_max(2000);
    sc.to(500);
    CHECK(!sc.grab());
    sc.drag(50);   // finger down 50 px: content moves down, pos goes up the list
    CHECK_EQ(sc.pos, 450.0f);
    sc.drag(-120);
    CHECK_EQ(sc.pos, 570.0f);
    // A flick upward (finger moving up at 2000 px/s) keeps scrolling down, then stops.
    sc.release(-2000.0f);
    CHECK(sc.moving());
    float last = sc.pos;
    int frames = 0;
    while (sc.step(1.0f / 60.0f) && frames < 600) {
        CHECK(sc.pos >= last);
        last = sc.pos;
        frames++;
    }
    CHECK(frames < 600);
    CHECK(sc.pos > 570.0f + 500.0f && sc.pos <= 2000.0f);
    // Touching a moving list catches it.
    sc.to(1000);
    sc.release(3000.0f);
    sc.step(1.0f / 60.0f);
    CHECK(sc.grab());
    CHECK_EQ(sc.vel, 0.0f);
}

TEST(scroll_overscroll_springs_back) {
    oc::ui::Scroller sc;
    sc.set_max(300);
    sc.grab();
    sc.drag(100);   // pulling down at the top resists
    CHECK(sc.pos < 0.0f && sc.pos > -100.0f);
    sc.release(0);
    int frames = 0;
    while (sc.step(1.0f / 60.0f) && frames < 300) frames++;
    CHECK_EQ(sc.pos, 0.0f);
    // A fling past the end stops and settles at the end.
    sc.to(250);
    sc.release(-6000.0f);
    frames = 0;
    while (sc.step(1.0f / 60.0f) && frames < 600) frames++;
    CHECK_EQ(sc.pos, 300.0f);
    // reveal() keeps a row in view.
    sc.to(0);
    sc.reveal(280, 30, 100);
    CHECK_EQ(sc.pos, 210.0f);
}

TEST(scroll_finger_that_stopped_does_not_fling) {
    oc::ui::VelocityTracker vt;
    vt.reset(0);
    for (int t = 16; t <= 160; t += 16) vt.add(-40.0f, t);
    CHECK(vt.at_release(170) < -1000.0f);
    CHECK_EQ(vt.at_release(400), 0.0f);
}

// One HTTP request to the local server; returns the response body.
static std::string http_call(int port, const std::string& method, const std::string& path, const std::string& body,
                             const std::string& token = "", int* status = nullptr, std::string* head = nullptr) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (sockaddr*)&a, sizeof a) != 0) { close(fd); return ""; }
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Type: application/json\r\n" +
                      (token.empty() ? "" : "Authorization: Bearer " + token + "\r\n") +
                      "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    if (send(fd, req.data(), req.size(), 0) < 0) { close(fd); return ""; }
    std::string out;
    char buf[4096];
    for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, (size_t)n);
    close(fd);
    if (status) *status = out.size() > 12 ? atoi(out.c_str() + 9) : 0;
    size_t h = out.find("\r\n\r\n");
    if (head) *head = out.substr(0, h);
    return h == std::string::npos ? out : out.substr(h + 4);
}

// Pictures a tool gave back are kept in blobs/; the chat fetches them with
// the sign-in, as the image files they were. The file viewer gets pictures
// with their type too.
TEST(server_pictures) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(40, '\0') + "IEND";
    std::string jpg = std::string("\xFF\xD8\xFF\xE0", 4) + "JFIF tail";
    std::string bdir = "/switch/OpenCodeNX/blobs/ses_pictest";
    vfs::mkdirs(bdir);
    CHECK(vfs::write_file(bdir + "/00112233445566ff.b64", base64_encode(png)));
    CHECK(vfs::write_file(bdir + "/0011223344556600.b64", base64_encode(jpg)));
    CHECK(vfs::write_file("/switch/OpenCodeNX/test-pic.png", png));
    std::string out;
    CHECK(e.picture("ses_pictest/00112233445566ff.b64", out) && out == png);
    CHECK(!e.picture("ses_pictest/../../auth.json", out));
    Server srv(e);
    int port = 0;
    for (int p = 48801; p < 48821 && !port; p++)
        if (srv.start(p, "pw")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    std::string head;
    http_call(port, "GET", "/blob/ses_pictest/00112233445566ff.b64", "", "", &st);
    CHECK_EQ(st, 401);   // the sign-in first
    std::string body = http_call(port, "GET", "/blob/ses_pictest/00112233445566ff.b64", "", "pw", &st, &head);
    CHECK_EQ(st, 200);
    CHECK(body == png);
    CHECK(head.find("Content-Type: image/png") != std::string::npos);
    CHECK(head.find("max-age=31536000") != std::string::npos);
    CHECK(head.find("no-store") == std::string::npos);
    body = http_call(port, "GET", "/blob/ses_pictest/0011223344556600.b64", "", "pw", &st, &head);
    CHECK(st == 200 && body == jpg && head.find("Content-Type: image/jpeg") != std::string::npos);
    http_call(port, "GET", "/blob/ses_pictest/ffffffffffffffff.b64", "", "pw", &st);
    CHECK_EQ(st, 404);
    http_call(port, "GET", "/blob/..%2F..%2Fauth.json/0011223344556600.b64", "", "pw", &st);
    CHECK_EQ(st, 404);
    body = http_call(port, "GET", "/file?path=/switch/OpenCodeNX/test-pic.png", "", "pw", &st, &head);
    CHECK(st == 200 && body == png && head.find("Content-Type: image/png") != std::string::npos);
    srv.stop();
    vfs::remove_tree(bdir);
    vfs::remove_file("/switch/OpenCodeNX/test-pic.png");
}

// Browsers open connections ahead and leave them idle; with more of those
// than the server has threads, a request still gets its answer (it once got
// "too many connections").
TEST(server_idle_connections_wait) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47421; p < 47441 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    std::vector<int> idle;
    for (int i = 0; i < 20; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, (sockaddr*)&a, sizeof a) == 0) idle.push_back(fd);
        else close(fd);
    }
    CHECK_EQ(idle.size(), (size_t)20);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int st = 0;
    std::string page = http_call(port, "GET", "/", "", "", &st);
    CHECK_EQ(st, 200);
    // Several at once, more than its threads: each gets its answer.
    std::vector<std::thread> ts;
    std::atomic<int> ok{0};
    for (int i = 0; i < 16; i++)
        ts.emplace_back([&] {
            int s2 = 0;
            http_call(port, "GET", "/session", "", "", &s2);
            if (s2 == 200) ok++;
        });
    for (auto& t : ts) t.join();
    CHECK_EQ(ok.load(), 16);
    for (int fd : idle) close(fd);
    srv.stop();
}

// The app's and the chat agent's server: its port stops working when the
// console's network goes down or comes back (every accept() fails), and it
// opens it again instead of retrying forever (accept_health.hpp).
TEST(server_dead_port) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    std::mutex mu;
    std::vector<std::string> notes;
    srv.note = [&](const std::string& line) {
        std::lock_guard<std::mutex> g(mu);
        notes.push_back(line);
    };
    int port = 0;
    for (int p = 47451; p < 47471 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    http_call(port, "GET", "/", "", "", &st);
    CHECK_EQ(st, 200);
    srv.test_fail_accepts = -1;
    auto t0 = std::chrono::steady_clock::now();
    st = 0;
    http_call(port, "GET", "/", "", "", &st);   // let go of when the port is made again
    CHECK_EQ(st, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    st = 0;
    http_call(port, "GET", "/", "", "", &st);
    CHECK_EQ(st, 0);
    long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 3000);
    srv.test_fail_accepts = 0;
    for (int i = 0; i < 80 && st != 200; i++) {
        st = 0;
        http_call(port, "GET", "/", "", "", &st);
        if (st != 200) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 200);
    CHECK_EQ(srv.port(), port);
    // Out of sockets: it waits, and the connection gets its answer.
    srv.test_accept_errno = EMFILE;
    srv.test_fail_accepts = 12;
    st = 0;
    http_call(port, "GET", "/", "", "", &st);
    CHECK_EQ(st, 200);
    srv.stop();
    std::lock_guard<std::mutex> g(mu);
    auto count = [&](const std::string& what) {
        int n = 0;
        for (const auto& l : notes) n += contains(l, what) ? 1 : 0;
        return n;
    };
    std::string p = "port " + std::to_string(port) + ": ";
    CHECK(count(p + "every connection fails (Software caused connection abort, 5 in a row") >= 2);
    CHECK(count("so it is opened again in 1 s") >= 1);
    CHECK(count(p + "open again") >= 2);
    CHECK_EQ(count(p + "connections come in again ("), 2);
    CHECK_EQ(count(p + "couldn't accept a connection (Too many open files), 1 in a row"), 1);
    CHECK_EQ(count(p + "couldn't accept a connection (Too many open files), 10 in a row"), 1);
    CHECK_EQ(count(p + "connections come in again (12 had failed)"), 1);
    CHECK(notes.size() < 16);
}

// The reply routes must hand the engine the reply the client sent (a mutable
// request body once lost "reply" when the "response" fallback added a key).
TEST(server_permission_reply) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47391; p < 47411 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    std::string sid = e.create_session();
    struct Case { std::string route, body; bool ok; std::string why; };
    std::vector<Case> cases = {
        {"/permission/%s/reply", "{\"reply\":\"once\",\"message\":\"\"}", true, ""},
        {"/permission/%s/reply", "{\"reply\":\"reject\",\"message\":\"use the other file\"}", false, "rejected: use the other file"},
        {"/session/" + sid + "/permissions/%s", "{\"response\":\"once\"}", true, ""},
        {"/permission/%s/reply", "{\"reply\":\"always\"}", true, ""},
    };
    for (const auto& c : cases) {
        ToolContext ctx;
        ctx.engine = &e;
        ctx.session_id = sid;
        ctx.agent = "build";
        PermissionNeed need;
        need.action = "edit";
        need.resources = {"/atmosphere/config/system_settings.ini"};
        bool ok = false;
        std::string why;
        std::thread t([&] { ok = e.check_permission(ctx, "edit", need, &why); });
        std::string id;
        for (int i = 0; i < 200 && id.empty(); i++) {
            auto pend = e.pending_permissions(sid);
            if (!pend.empty()) id = pend[0].id;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!id.empty());
        std::string route = c.route;
        route.replace(route.find("%s"), 2, id);
        CHECK_EQ(http_call(port, "POST", route, c.body), std::string("true"));
        t.join();
        CHECK_EQ(ok, c.ok);
        CHECK_EQ(why, c.why);
    }
    // "always" was remembered for the session.
    CHECK_EQ(evaluate_all(e.rules_for(sid, "build"), "edit", {"/atmosphere/config/system_settings.ini"}), Effect::Allow);
    srv.stop();
    e.delete_session(sid);
}

// The console beyond the SD card: places under "/@", read-only ones, and
// save data committed after each write.
TEST(vfs_places) {
    std::string dir = vfs::root() + "_places";
    ::mkdir(dir.c_str(), 0777);
    auto fp = std::make_shared<vfs::FolderPlaces>(dir);
    CHECK(!vfs::is_place("/@nand/system"));   // no provider: a plain SD card path
    CHECK(!is_system_path("/@nand/system"));
    vfs::set_provider(fp);
    CHECK(vfs::is_place("/@nand/system") && vfs::is_place("/@"));
    CHECK(!vfs::is_place("/switch/@x"));
    CHECK(vfs::mkdirs("/@nand/system/Contents"));
    CHECK(vfs::mkdirs("/@nand/prodinfof"));
    CHECK(vfs::mkdirs("/@saves/Mia/Lumen [0100000000001234]"));
    fp->read_only = {"/@nand/prodinfof"};
    fp->journaled = {"/@saves/Mia/Lumen [0100000000001234]"};
    // "/@" lists the places, "/" doesn't.
    std::vector<vfs::Entry> list;
    CHECK(vfs::list_dir("/@", list));
    std::vector<std::string> names;
    for (const auto& e : list) names.push_back(e.name);
    CHECK_EQ(join(names, ","), std::string("nand,saves"));
    CHECK(vfs::list_dir("/", list));
    for (const auto& e : list) CHECK(e.name[0] != '@');
    CHECK(vfs::is_dir("/@") && vfs::is_dir("/@nand/system"));
    // Read and write.
    CHECK(vfs::write_file("/@nand/system/Contents/a.txt", "hello"));
    std::string data, err;
    CHECK(vfs::read_file("/@nand/system/Contents/a.txt", data) && data == "hello");
    CHECK(is_system_path("/@nand/system/Contents/a.txt"));
    CHECK_EQ(vfs::display("/@nand/system"), std::string("/@nand/system"));
    CHECK_EQ(vfs::display("/switch"), std::string("sdmc:/switch"));
    // Read-only places refuse every kind of write, and say why.
    CHECK(!vfs::write_file("/@nand/prodinfof/x.bin", "x", false, &err));
    CHECK(err.find("read-only") == 0);
    CHECK(!vfs::writable("/@nand/prodinfof/x.bin"));
    CHECK(!vfs::mkdirs("/@nand/prodinfof/d"));
    CHECK(!vfs::copy_file("/@nand/system/Contents/a.txt", "/@nand/prodinfof/a.txt"));
    CHECK(!vfs::exists("/@nand/prodinfof/x.bin"));
    // Save data: every change is committed.
    const std::string save = "/@saves/Mia/Lumen [0100000000001234]";
    CHECK(vfs::write_file_atomic(save + "/save.json", "{\"level\":3}"));
    CHECK(!vfs::exists(save + "/save.json.tmp"));
    CHECK_EQ(fp->commits(save), 1);
    CHECK(vfs::mkdirs(save + "/slots"));
    CHECK_EQ(fp->commits(save), 2);
    vfs::write_file("/vfs_places_src.txt", "from the SD card");
    CHECK(vfs::copy_file("/vfs_places_src.txt", save + "/slots/1.txt"));
    CHECK_EQ(fp->commits(save), 3);
    CHECK(vfs::rename("/vfs_places_src.txt", save + "/slots/2.txt"));
    CHECK(vfs::read_file(save + "/slots/2.txt", data) && data == "from the SD card");
    CHECK(!vfs::exists("/vfs_places_src.txt"));
    int before = fp->commits(save);
    CHECK(vfs::remove_tree(save + "/slots"));
    CHECK(fp->commits(save) > before);
    // System data rules: edits there ask first.
    CHECK_EQ(evaluate_all(default_rules(), "edit", {save + "/save.json"}), Effect::Ask);
    // The folder pickers offer them, with the warning.
    CHECK(console_places().size() >= 5);
    CHECK(places_warning().find("banned") != std::string::npos);
    CHECK(places_prompt("emuMMC").find("/@saves/<user>/<game [id]>") != std::string::npos);
    // Clean up.
    fp->read_only.clear();
    CHECK(vfs::remove_tree("/@nand"));
    CHECK(vfs::remove_tree("/@saves"));
    vfs::set_provider(nullptr);
    CHECK(console_places().empty());
    ::rmdir(dir.c_str());
}

// The WebUI follows the menus' language, and can change it for the app too.
TEST(webui_languages) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    e.config().menu_language = "en";
    Server srv(e);
    int port = 0;
    for (int p = 47671; p < 47691 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    CHECK_EQ(http_call(port, "GET", "/lang.js", "", "", &st), std::string("window.OC_LANG = {\"code\":\"en\",\"texts\":{}};\n"));
    CHECK_EQ(st, 200);
    int before = lang::changes;
    Json r = Json::parse_or(http_call(port, "PATCH", "/config", R"({"menu_language":"fr"})", "", &st));
    CHECK_EQ(st, 200);
    CHECK_EQ(r["menu_language"].str(), std::string("fr"));
    CHECK_EQ(e.config().menu_language, std::string("fr"));
    CHECK_EQ(lang::changes - before, 1);
    // The overlay's texts follow.
    std::string shared;
    CHECK(vfs::read_file("/switch/OpenCodeNX/console/language.txt", shared));
    CHECK(starts_with(shared, "fr\n"));
    std::string js = http_call(port, "GET", "/lang.js", "", "", &st);
    CHECK(starts_with(js, "window.OC_LANG = {\"code\":\"fr\""));
    Json t = Json::parse_or(js.substr(17, js.size() - 19));
    CHECK_EQ(t["texts"]["New session"].str(), std::string("Nouvelle session"));
    CHECK_EQ(t["texts"]["{0} files changed"].str(), std::string("{0} fichiers modifi\xC3\xA9s"));
    // The rest of the settings leaves it alone; a language nobody has doesn't pass.
    http_call(port, "PATCH", "/config", R"({"show_details":true})", "", &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(lang::changes - before, 1);
    http_call(port, "PATCH", "/config", R"({"menu_language":"xx"})", "", &st);
    CHECK_EQ(st, 400);
    CHECK_EQ(e.config().menu_language, std::string("fr"));
    Json c = Json::parse_or(http_call(port, "GET", "/config", "", "", &st));
    CHECK_EQ(c["menu_languages"].elements().size(), size_t(7));
    CHECK_EQ(c["menu_languages"][1][1].str(), std::string("Fran\xC3\xA7" "ais"));
    http_call(port, "PATCH", "/config", R"({"menu_language":""})", "", &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(e.config().menu_language, std::string());
}

// The WebUI's editor and file actions: save, new folder, rename, delete.
TEST(server_file_routes) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47451; p < 47471 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    std::mutex mu;
    std::vector<std::string> edited;
    int sub = e.subscribe([&](const Event& ev) {
        if (ev.type == "file.edited") { std::lock_guard<std::mutex> lk(mu); edited.push_back(ev.properties["file"].str()); }
    });
    vfs::remove_tree("/ftest");
    int st = 0;
    // Saving makes the folders it needs, and the file reads back the same.
    Json r = Json::parse_or(http_call(port, "PUT", "/file?path=/ftest/a/b.txt", "line one\nline two\n", "", &st));
    CHECK_EQ(st, 200);
    CHECK_EQ(r["size"].number(), 18.0);
    CHECK(!r.has("backup"));
    CHECK_EQ(http_call(port, "GET", "/file?path=/ftest/a/b.txt", "", "", &st), std::string("line one\nline two\n"));
    http_call(port, "PUT", "/file?path=/ftest/a", "x", "", &st);
    CHECK_EQ(st, 409);   // a folder
    // New folders.
    http_call(port, "POST", "/file/mkdir?path=/ftest/new", "", "", &st);
    CHECK_EQ(st, 200);
    CHECK(vfs::is_dir("/ftest/new"));
    http_call(port, "POST", "/file/mkdir?path=/ftest/new", "", "", &st);
    CHECK_EQ(st, 409);
    // Rename and move.
    http_call(port, "POST", "/file/move", "{\"from\":\"/ftest/a/b.txt\",\"to\":\"/ftest/new/c.txt\"}", "", &st);
    CHECK_EQ(st, 200);
    CHECK(!vfs::exists("/ftest/a/b.txt") && vfs::is_file("/ftest/new/c.txt"));
    http_call(port, "POST", "/file/move", "{\"from\":\"/ftest/a/b.txt\",\"to\":\"/ftest/z.txt\"}", "", &st);
    CHECK_EQ(st, 404);
    http_call(port, "PUT", "/file?path=/ftest/d.txt", "d", "", &st);
    http_call(port, "POST", "/file/move", "{\"from\":\"/ftest/d.txt\",\"to\":\"/ftest/new/c.txt\"}", "", &st);
    CHECK_EQ(st, 409);   // never over another file
    http_call(port, "POST", "/file/move", "{\"from\":\"/ftest\",\"to\":\"/ftest/new/in\"}", "", &st);
    CHECK_EQ(st, 400);
    http_call(port, "POST", "/file/move", "{\"from\":\"/switch\",\"to\":\"/sw2\"}", "", &st);
    CHECK_EQ(st, 400);   // holds the app's folder
    // Delete: files, folders, never the root or the app's folder.
    http_call(port, "DELETE", "/file?path=/ftest/d.txt", "", "", &st);
    CHECK_EQ(st, 200);
    CHECK(!vfs::exists("/ftest/d.txt"));
    http_call(port, "DELETE", "/file?path=/ftest/d.txt", "", "", &st);
    CHECK_EQ(st, 404);
    for (const char* p : {"/", "/switch", "/switch/OpenCodeNX"}) {
        http_call(port, "DELETE", std::string("/file?path=") + p, "", "", &st);
        CHECK_EQ(st, 400);
    }
    CHECK(vfs::is_dir("/switch/OpenCodeNX"));
    // System data keeps a copy of what it had.
    vfs::mkdirs("/atmosphere/config");
    bool had = vfs::is_file("/atmosphere/config/ftest.ini");
    vfs::write_file("/atmosphere/config/ftest.ini", "[a]\nb = 1\n");
    r = Json::parse_or(http_call(port, "PUT", "/file?path=/atmosphere/config/ftest.ini", "[a]\nb = 2\n", "", &st));
    CHECK_EQ(st, 200);
    std::string bk = r["backup"].str(), old;
    CHECK(bk.find("/switch/OpenCodeNX/backups/") == 0);
    CHECK(vfs::read_file(bk, old) && old == "[a]\nb = 1\n");
    (void)had;
    vfs::remove_file("/atmosphere/config/ftest.ini");
    vfs::remove_file(bk);
    http_call(port, "DELETE", "/file?path=/ftest", "", "", &st);
    CHECK_EQ(st, 200);
    CHECK(!vfs::exists("/ftest"));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(std::find(edited.begin(), edited.end(), "/ftest/a/b.txt") != edited.end());
        CHECK(std::find(edited.begin(), edited.end(), "/ftest/new/c.txt") != edited.end());
        CHECK(std::find(edited.begin(), edited.end(), "/ftest") != edited.end());
    }
    e.unsubscribe(sub);
    srv.stop();
}

// The Files tab colours what git says changed, and dims what it ignores.
TEST(server_file_status) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47481; p < 47501 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    vfs::remove_tree("/fstat");
    sh("mkdir -p /fstat/src && cd /fstat && git init -q && git config user.name t && git config user.email t@t"
       " && printf 'a\nb\nc\n' > src/a.txt && echo gone > old.txt && echo '*.log' > .gitignore"
       " && git add . && git commit -qm one"
       " && printf 'a\nB\nc\nd\n' > src/a.txt && rm old.txt && printf 'x\ny\n' > src/new.txt && echo l > run.log");
    int st = 0;
    Json r = Json::parse_or(http_call(port, "GET", "/file/status?path=/fstat/src", "", "", &st));
    CHECK_EQ(st, 200);
    std::string got;
    for (size_t i = 0; i < r.size(); i++)
        got += r[i]["path"].str() + " " + r[i]["status"].str() + " +" + std::to_string((int)r[i]["added"].number()) + " -" +
               std::to_string((int)r[i]["removed"].number()) + "\n";
    CHECK_EQ(got, std::string("/fstat/old.txt deleted +0 -1\n/fstat/src/a.txt modified +2 -1\n/fstat/src/new.txt added +2 -0\n"));
    // Outside a work tree: nothing.
    r = Json::parse_or(http_call(port, "GET", "/file/status?path=/switch", "", "", &st));
    CHECK_EQ(st, 200);
    CHECK_EQ(r.size(), (size_t)0);
    r = Json::parse_or(http_call(port, "GET", "/file/list?path=/fstat", "", "", &st));
    std::string ign;
    for (size_t i = 0; i < r.size(); i++)
        if (r[i]["ignored"].boolean()) ign += r[i]["name"].str() + " ";
    CHECK_EQ(ign, std::string("run.log "));
    vfs::remove_tree("/fstat");
    srv.stop();
}

// Scanning the QR code signs a browser in with a one-time code.
TEST(server_pairing) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = true;
    vfs::remove_file("/switch/OpenCodeNX/devices.json");
    Server srv(e);
    int port = 0;
    for (int p = 47421; p < 47441 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    http_call(port, "GET", "/session", "", "", &st);
    CHECK_EQ(st, 401);
    http_call(port, "GET", "/", "", "", &st);
    CHECK_EQ(st, 200);
    // The page's fonts are open to everyone too, and only from romfs:/web.
    std::string font = http_call(port, "GET", "/assets/inter.woff2", "", "", &st);
    CHECK_EQ(st, 200);
    CHECK(font.compare(0, 4, "wOF2") == 0);
    http_call(port, "GET", "/assets/..%2Fmodels.tsv.gz", "", "", &st);
    CHECK_EQ(st, 404);
    http_call(port, "GET", "/assets/.hidden", "", "", &st);
    CHECK_EQ(st, 404);
    http_call(port, "POST", "/pair", "{\"code\":\"AAAA-AAAA\"}", "", &st);
    CHECK_EQ(st, 403);
    std::string code = srv.pairing_code();
    CHECK_EQ(code.size(), (size_t)9);
    // OpenCode's own pairing link: OpenCode's phone app reads it, and a
    // browser that opens it lands on the WebUI with the code.
    {
        std::string base = srv.url();
        if (!base.empty() && base.back() == '/') base.pop_back();
        CHECK_EQ(srv.pair_url(), base + "/auth/connect/" + code);
        CHECK_EQ(srv.pair_url("connect=anthropic&claude=1"), base + "/auth/connect/" + code + "?connect=anthropic&claude=1");
    }
    std::string lower = to_lower(code.substr(0, 4)) + " " + code.substr(5);   // typed loosely
    Json r = Json::parse_or(http_call(port, "POST", "/pair", "{\"code\":\"" + lower + "\",\"name\":\"Phone\"}", "", &st), Json::object());
    CHECK_EQ(st, 200);
    std::string token = r["token"].str();
    CHECK_EQ(token.size(), (size_t)48);
    http_call(port, "GET", "/session", "", token, &st);
    CHECK_EQ(st, 200);
    {
        // The side panel's list of changes: none yet.
        std::string sid2 = e.create_session();
        CHECK_EQ(http_call(port, "GET", "/session/" + sid2 + "/diff", "", token, &st), std::string("[]"));
        CHECK_EQ(st, 200);
        http_call(port, "POST", "/session/" + sid2 + "/restore", "{\"file\":\"/x.txt\"}", token, &st);
        CHECK_EQ(st, 400);   // nothing to put back
        // Folders.
        Json f = Json::parse_or(http_call(port, "GET", "/folder", "", token, &st));
        CHECK_EQ(st, 200);
        CHECK(f["pinned"].is_array() && f["recent"].is_array());
        vfs::mkdirs("/wsp");
        http_call(port, "POST", "/folder", "{\"path\":\"/wsp\",\"sessionID\":\"" + sid2 + "\"}", token, &st);
        CHECK_EQ(st, 200);
        CHECK_EQ(e.workspace(), std::string("/wsp"));
        http_call(port, "POST", "/folder", "{\"path\":\"/no/such\"}", token, &st);
        CHECK_EQ(st, 400);
        e.open_folder("/");
        e.config().recent_folders.clear();
        vfs::remove_tree("/wsp");
        e.delete_session(sid2);
    }
    http_call(port, "POST", "/pair", "{\"code\":\"" + code + "\"}", "", &st);
    CHECK_EQ(st, 403);   // one use
    CHECK(srv.pairing_code() != code);
    auto devs = srv.devices();
    CHECK_EQ(devs.size(), (size_t)1);
    if (!devs.empty()) {
        CHECK_EQ(devs[0].name, std::string("Phone"));
        CHECK(devs[0].token_hash != token);
        // Kept across restarts.
        Server again(e);
        CHECK(again.token_valid(token));
        CHECK(srv.remove_device(devs[0].id));
    }
    http_call(port, "GET", "/session", "", token, &st);
    CHECK_EQ(st, 401);
    // Guessing renews the code.
    std::string c2 = srv.pairing_code();
    for (int i = 0; i < 5; i++) srv.pair("ZZZZ-ZZZZ", "x");
    CHECK(srv.pairing_code() != c2);
    // Allowed from the console: the browser asks, the console says yes.
    CHECK(Json::parse_or(http_call(port, "GET", "/pair", "", "", &st))["ask"].boolean(false));
    Json a = Json::parse_or(http_call(port, "POST", "/pair/ask", "{\"name\":\"Firefox on Windows\"}", "", &st), Json::object());
    CHECK(st == 200 && a["id"].str().size() == 32);
    std::string aid = a["id"].str();
    CHECK_EQ(Json::parse_or(http_call(port, "GET", "/pair/ask?id=" + aid, "", "", &st))["state"].str(), std::string("waiting"));
    Server::Ask shown;
    CHECK(srv.next_ask(shown) && shown.id == aid && shown.name == "Firefox on Windows" && shown.ip == "127.0.0.1");
    CHECK(!srv.next_ask(shown));   // shown once
    CHECK(srv.ask_waiting(aid));
    srv.answer_ask(aid, true);
    CHECK(!srv.ask_waiting(aid));
    Json got = Json::parse_or(http_call(port, "GET", "/pair/ask?id=" + aid, "", "", &st));
    CHECK(got["state"].str() == "allowed" && got["token"].str().size() == 48);
    http_call(port, "GET", "/session", "", got["token"].str(), &st);
    CHECK_EQ(st, 200);
    CHECK(!Json::parse_or(http_call(port, "GET", "/pair/ask?id=" + aid, "", "", &st))["token"].is_string());   // collected once
    // Denied, and unknown ids.
    std::string bid = Json::parse_or(http_call(port, "POST", "/pair/ask", "{}", "", &st))["id"].str();
    srv.answer_ask(bid, false);
    CHECK_EQ(Json::parse_or(http_call(port, "GET", "/pair/ask?id=" + bid, "", "", &st))["state"].str(), std::string("denied"));
    CHECK_EQ(Json::parse_or(http_call(port, "GET", "/pair/ask?id=nope", "", "", &st))["state"].str(), std::string("expired"));
    // Three waiting at most.
    for (int i = 0; i < 3; i++) http_call(port, "POST", "/pair/ask", "{}", "", &st);
    http_call(port, "POST", "/pair/ask", "{}", "", &st);
    CHECK_EQ(st, 429);
    srv.stop();
    vfs::remove_file("/switch/OpenCodeNX/devices.json");
}

// A PC paired with the console: the PC's side (runner_client.cpp) on a thread
// of its own, against a real server, with a workspace and a home of its own.
TEST(runner_pc) {
    using namespace oc::runner;
    // The crypto: both sides work out the same key; a wrong code doesn't.
    std::string a = x25519_private(), b = x25519_private();
    std::string pa = x25519_public(a), pb = x25519_public(b);
    CHECK_EQ(pa.size(), (size_t)32);
    CHECK(x25519_shared(a, pb) == x25519_shared(b, pa) && !x25519_shared(a, pb).empty());
    CHECK(x25519_shared(a, std::string(32, '\0')).empty());
    CHECK(pair_proof("abcd-1234", pa) == pair_proof("ABCD1234", pa));
    CHECK(pair_proof("ABCD1235", pa) != pair_proof("ABCD1234", pa));
    // RFC 7748's test vector (section 6.1).
    auto unhex = [](const std::string& h) { std::string s; for (size_t i = 0; i + 1 < h.size(); i += 2) s += (char)strtol(h.substr(i, 2).c_str(), nullptr, 16); return s; };
    CHECK_EQ(base64_encode(x25519_public(unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a"))),
             base64_encode(unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")));
    CHECK(ignored("node_modules", true, ignore_patterns("")) && !ignored("node_modules", false, ignore_patterns("")));
    CHECK(ignored("a/b/x.log", false, ignore_patterns("*.log\n# c\n/build/")) && ignored("build", true, ignore_patterns("/build/")));
    CHECK(!ignored("src/build", true, ignore_patterns("/build/")) && remote_dir("/proj/a/") == "proj/a");

    // The PC side calls `$OPENCODENX screenshot`: the opencodenx built next to these tests.
    {
        char self[4096];
        ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
        if (sl > 0) {
            self[sl] = 0;
            std::string me = self;
            setenv("OPENCODENX", (me.substr(0, me.rfind('/')) + "/opencodenx").c_str(), 1);
        }
    }
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = true;
    for (const auto& p : hub().list()) hub().remove(p.id);
    Server srv(e);
    int port = 0;
    for (int p = 47461; p < 47481 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    char tmpl[] = "/tmp/oc_runner_XXXXXX";
    std::string home = mkdtemp(tmpl) ? tmpl : "";
    CHECK(!home.empty());
    std::string old_home = getenv("HOME") ? getenv("HOME") : "";
    setenv("HOME", home.c_str(), 1);
    unsetenv("XDG_CONFIG_HOME");
    std::string ws = home + "/ws";
    int st = 0;
    // A wrong proof is refused, and doesn't pair anything.
    http_call(port, "POST", "/runner/pair", "{\"name\":\"x\",\"pub\":\"" + base64_encode(pa) + "\",\"proof\":\"" + base64_encode(std::string(32, 'x')) + "\"}", "", &st);
    CHECK_EQ(st, 403);
    CHECK(hub().list().empty());
    http_call(port, "GET", "/runner", "", "", &st);
    CHECK_EQ(st, 401);   // the list is for signed-in browsers

    std::atomic<bool> stop{false};
    int rc = -1;
    // The console's link (its QR code's, OpenCode's /auth/connect/CODE).
    std::string url = "http://127.0.0.1:" + std::to_string(port) + "/auth/connect/" + srv.pairing_code();
    std::thread pc([&] { rc = client_main({url, "--workspace", ws, "--name", "Desk"}, &stop); });
    for (int i = 0; i < 600 && !hub().connected(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(hub().connected());
    std::vector<Pc> pcs = hub().list();
    CHECK_EQ(pcs.size(), (size_t)1);
    if (pcs.size() == 1) {
        CHECK_EQ(pcs[0].name, std::string("Desk"));
        CHECK(pcs[0].connected && pcs[0].tools.has("bash") && pcs[0].workspace == ws);
    }
    std::string cfg;
    {
        std::ifstream f(home + "/.config/opencodenx/runner.json");
        std::stringstream ss;
        ss << f.rdbuf();
        cfg = ss.str();
        struct stat sb;
        CHECK(stat((home + "/.config/opencodenx/runner.json").c_str(), &sb) == 0 && (sb.st_mode & 077) == 0);
    }
    CHECK(cfg.find("\"key\"") != std::string::npos);
    http_call(port, "POST", "/runner/pair", "{}", "", &st);
    CHECK_EQ(st, 403);   // the code was used

    if (hub().connected()) {
        // A command: its output (stderr too), its exit code.
        std::string live;
        ExecResult x = hub().exec("", "echo hi; echo err >&2; exit 3", 10000, nullptr, [&](const std::string& s) { live += s; });
        CHECK_EQ(x.output, std::string("hi\nerr\n"));
        CHECK_EQ(live, x.output);
        CHECK_EQ(x.code, 3);
        CHECK(x.error.empty());
        int64_t t0 = now_ms();
        x = hub().exec("", "sleep 5", 400, nullptr, nullptr);
        CHECK(x.timed_out && now_ms() - t0 < 4000);
        t0 = now_ms();
        x = hub().exec("", "sleep 10", 60000, [&] { return now_ms() - t0 > 300; }, nullptr);
        CHECK(x.cancelled && now_ms() - t0 < 5000);
        x = hub().exec("../up", "true", 5000, nullptr, nullptr);
        CHECK(x.code != 0 && !x.error.empty());

        // A folder synced both ways around a command.
        vfs::remove_tree("/rproj");
        vfs::mkdirs("/rproj/sub");
        vfs::write_file("/rproj/a.txt", "one\n");
        vfs::write_file("/rproj/sub/b.txt", "bee\n");
        std::vector<std::string> changed;
        Hub::Run r;
        r.folder = r.dir = "/rproj";
        r.command = "cat a.txt; echo new > c.txt; rm sub/b.txt; echo two > a.txt; mkdir -p node_modules/m && echo 1 > node_modules/m/i.js";
        r.before_change = [&](const std::string& vp) { changed.push_back(vp); };
        hub().run(r);
        CHECK_EQ(r.exec.output, std::string("one\n"));
        CHECK_EQ(r.before.sent, 2);
        CHECK_EQ(r.after.fetched, 2);
        CHECK_EQ(r.after.deleted_here, 1);
        std::string s;
        CHECK(vfs::read_file("/rproj/c.txt", s) && s == "new\n");
        CHECK(vfs::read_file("/rproj/a.txt", s) && s == "two\n");
        CHECK(!vfs::exists("/rproj/sub/b.txt") && !vfs::exists("/rproj/node_modules"));
        CHECK(std::find(changed.begin(), changed.end(), "/rproj/sub/b.txt") != changed.end());
        CHECK(r.notes().find("After: 2 files back, 1 file deleted here.") != std::string::npos);
        // Changed again at once, keeping its size: the same second, so a hash tells.
        vfs::write_file("/rproj/a.txt", "TWO\n");
        r.command = "cat a.txt";
        hub().run(r);
        CHECK_EQ(r.exec.output, std::string("TWO\n"));
        CHECK_EQ(r.before.sent, 1);
        // Nothing changed: nothing goes over.
        hub().run(r);
        CHECK(r.before.summary().empty() && r.after.summary().empty());
        // Changed on both sides: the console's goes first, and it is told.
        vfs::write_file("/rproj/c.txt", "console\n");
        { std::ofstream f(ws + "/rproj/c.txt"); f << "pc\n"; }
        r.command = "cat c.txt";
        hub().run(r);
        CHECK_EQ(r.exec.output, std::string("console\n"));
        CHECK(r.before.conflicts.size() == 1 && r.notes().find("Changed on both sides") != std::string::npos);
        // .runnerignore keeps files where they are.
        vfs::write_file("/rproj/.runnerignore", "*.log\n");
        vfs::write_file("/rproj/x.log", "log\n");
        r.command = "test -e x.log && echo there || echo absent";
        hub().run(r);
        CHECK_EQ(r.exec.output, std::string("absent\n"));
        // The shell's runner command, and the tool is offered.
        nxsh::Options so;
        so.cwd = "/rproj";
        nxsh::Result nr = nxsh::run("runner 'echo $((6*7)) > out.txt; cat out.txt'", so);
        CHECK_EQ(nr.output, std::string("42\nAfter: 1 file back.\n"));   // the note on stderr
        CHECK(vfs::read_file("/rproj/out.txt", s) && s == "42\n");
        nr = nxsh::run("runner", so);
        CHECK(nr.output.find("Desk  connected") != std::string::npos);
        auto* tool = e.tools().get("runner");
        CHECK(tool && tool->offered(e));
        // A terminal on the PC: its size, its output and its exit status, and
        // the size it follows when the terminal changes.
        {
            std::string out, err;
            int calls = 0;
            Hub::Term t;
            t.keys = [](std::string&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                return true;
            };
            std::mutex out_mu;
            t.size = [&](int& rows, int& cols) {   // the terminal grows once the first size is printed
                std::lock_guard<std::mutex> lk(out_mu);
                bool later = ++calls > 1 && out.find("T2") != std::string::npos;
                rows = later ? 40 : 30;
                cols = later ? 120 : 100;
            };
            t.output = [&](const std::string& o) {
                std::lock_guard<std::mutex> lk(out_mu);
                out += o;
            };
            int code = hub().terminal("", "stty size; test -t 0 && echo T$((1+1)); sleep 0.5; stty size; exit 3", t, &err);
            CHECK_EQ(code, 3);
            CHECK(out.find("30 100\r\nT2\r\n40 120\r\n") != std::string::npos);
            // bash with nothing given, typed at.
            out.clear();
            std::vector<std::string> typed = {"echo X$((6*7))\r", "exit 5\r"};
            size_t next = 0;
            t.keys = [&](std::string& k) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (next < typed.size() && (next == 0 || out.find("X42") != std::string::npos)) k = typed[next++];
                return true;
            };
            code = hub().terminal("", "", t, &err);
            CHECK_EQ(code, 5);
            CHECK(out.find("X42") != std::string::npos);
            // Closing the terminal hangs up what runs there.
            int64_t t0 = now_ms();
            int64_t gone = t0 + 300;
            t.keys = [&](std::string&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                return now_ms() < gone;
            };
            code = hub().terminal("", "sleep 30", t, &err);
            CHECK(code == 129 && now_ms() - t0 < 5000);
            CHECK(hub().terminal("../up", "", t, &err) == -1 && err.find("not a folder") != std::string::npos);
        }
        // nxsh's runner -t: at a terminal only.
        nr = nxsh::run("runner -t", so);
        CHECK(nr.exit_code == 2 && nr.output.find("-t needs a terminal") != std::string::npos);
        {
            std::string seen;
            std::mutex sm;
            nxsh::Tty tty([&](const std::string& o) {
                std::lock_guard<std::mutex> lk(sm);
                seen += o;
            }, 24, 80);
            nxsh::Options to = so;
            to.tty = &tty;
            CHECK_EQ(nxsh::interactive(tty, to, "runner -t 'echo T$((2+3)) > t.txt; cat t.txt; exit 4'"), 4);
            CHECK(seen.find("T5\r\n") != std::string::npos && seen.find("After: 1 file back.") != std::string::npos);
            CHECK(vfs::read_file("/rproj/t.txt", s) && s == "T5\n");
        }
        // The WebUI's list.
        std::string token = srv.pair(srv.pairing_code(), "Browser");
        Json list = Json::parse_or(http_call(port, "GET", "/runner", "", token, &st));
        CHECK_EQ(st, 200);
        CHECK(list.size() == 1 && list[0]["connected"].boolean() && list[0]["name"].str() == "Desk");
        vfs::remove_tree("/rproj");

        // The browser tool's screenshots: Chrome on the PC draws the tab's URL
        // with the browser's cookies (where the PC has Chrome).
        Tool* bt = e.tools().get("browser");
        CHECK(bt != nullptr);
        if (bt && !pcs.empty() && pcs[0].tools.has("screenshot") && getenv("OPENCODENX") && access(getenv("OPENCODENX"), X_OK) == 0) {
            ToolContext bc;
            bc.engine = &e;
            bc.session_id = e.create_session();
            bc.agent = "build";
            bc.ask = [](const PermissionNeed&, std::string*) { return true; };
            std::string page = "http://127.0.0.1:" + std::to_string(port) + "/";
            ToolResult r = bt->execute(Json::parse_or(R"({"action": "open", "url": ")" + page + R"(", "format": "none"})"), bc);
            CHECK(!r.error);
            r = bt->execute(Json::parse_or(R"({"action": "screenshot"})"), bc);
            CHECK(!r.error && contains(r.output, "Chrome on Desk drew " + page + " with the browser's cookies; saved to /switch/OpenCodeNX/screenshots/browser-"));
            std::string png;
            CHECK(r.metadata.has("saved") && vfs::read_file(r.metadata["saved"].str(), png) && png.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0);
            // show: a window on the PC (headless here) that ends where `until` says.
            CHECK(pcs[0].tools.has("show"));
            setenv("OCNX_SHOW_HEADLESS", "1", 1);
            r = bt->execute(Json::parse_or(R"({"action": "show", "on": "pc", "until": "/", "timeout": 30})"), bc);
            unsetenv("OCNX_SHOW_HEADLESS");
            CHECK(!r.error && starts_with(r.output, "The page reached " + page + " in Chrome on Desk: " + page + ".\n0 cookies came back from Chrome on Desk into this browser.\n"));
            bt->execute(Json::parse_or(R"({"action": "close"})"), bc);
        }
    }

    // Removed on the console: the PC hears it isn't paired any more and stops.
    if (!pcs.empty()) CHECK(hub().remove(pcs[0].id));
    for (int i = 0; i < 100 && rc < 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_EQ(rc, 1);
    stop = true;
    pc.join();
    CHECK(!hub().connected());
    auto* tool = e.tools().get("runner");
    CHECK(tool && !tool->offered(e));
    srv.stop();
    setenv("HOME", old_home.c_str(), 1);
    std::filesystem::remove_all(home);
}


// The WebUI is one page inside the .nro (gzipped there, to about a quarter
// of this: 92 KB at 348 KB): keep it small.
TEST(webui_budget) {
    std::string page((const char*)webui::data(), webui::size());
    CHECK(page.size() > 10000);
    CHECK(page.size() < 400 * 1024);
    CHECK(page.find("/assets/inter.woff2") != std::string::npos);
    CHECK(page.find("Ask anything") != std::string::npos);
    // The chat's Markdown classes (code blocks .cb/.cbh) are styled only
    // under .md: a bare rule elsewhere squeezes every code block.
    for (const char* bare : {"\n.cb ", "\n.cb{", "\n.cb:", "\n.cbh "}) CHECK(page.find(bare) == std::string::npos);
}

TEST(updater_versions_and_releases) {
    using namespace oc::updater;
    CHECK(version_greater("0.2.0", "0.1.9"));
    CHECK(version_greater("v1.0", "0.9.9"));
    CHECK(version_greater("0.10.0", "0.9.0"));
    CHECK(!version_greater("0.2.0", "0.2.0"));
    CHECK(!version_greater("0.2.0-beta", "0.2.0"));
    CHECK(version_greater("0.0.1", "0.0.0-dev"));
    CHECK(version_greater("0.0.1", "dev-5959ce0"));   // CI's development builds
    CHECK(!version_greater("dev-5959ce0", "0.0.1"));
    Json j = Json::parse_or(R"({"tag_name":"v0.3.1","body":"## New\n* QR codes","draft":false,"prerelease":false,
        "assets":[{"name":"other.zip","browser_download_url":"https://x/o","size":5},
                  {"name":"OpenCodeNX.nro","browser_download_url":"https://x/n","size":24,
                   "digest":"sha256:ABCDEF"}]})", Json());
    Release r;
    CHECK(parse_release(j, r));
    CHECK_EQ(r.version, std::string("0.3.1"));
    CHECK_EQ(r.url, std::string("https://x/n"));
    CHECK_EQ(r.size, (uint64_t)24);
    CHECK_EQ(r.sha256, std::string("abcdef"));
    Json pre = j;
    pre["prerelease"] = true;
    CHECK(!parse_release(pre, r));
    CHECK(!parse_release(Json::parse_or(R"({"tag_name":"nightly"})", Json()), r));
    // A downloaded file must have the size, the hash and the NRO magic.
    std::string nro(0x10, '\0');
    nro += "NRO0";
    nro += std::string(4, 'x');
    vfs::write_file("/upd/a.nro", nro);
    Release ok;
    ok.size = nro.size();
    ok.sha256 = sha256_hex(nro);
    std::string why;
    CHECK(verify_download("/upd/a.nro", ok, &why));
    Release bad = ok;
    bad.sha256 = std::string(64, '0');
    CHECK(!verify_download("/upd/a.nro", bad, &why));
    CHECK(why.find("does not match") != std::string::npos);
    bad = ok;
    bad.size = 99;
    CHECK(!verify_download("/upd/a.nro", bad, &why));
    vfs::write_file("/upd/b.nro", std::string(24, 'z'));
    Release nomagic;
    CHECK(!verify_download("/upd/b.nro", nomagic, &why));
    vfs::remove_tree("/upd");
    set_self_path("\"sdmc:/switch/OpenCodeNX/OpenCodeNX.nro\"");
    CHECK_EQ(self_path(), std::string("/switch/OpenCodeNX/OpenCodeNX.nro"));
}

// A stand-in for GitHub: the release JSON and its NRO, with ranges. The first
// full download of /OpenCodeNX.nro stops after 100000 bytes, as a stalled
// Wi-Fi connection would, so the updater has to pick it up where it stopped.
struct FakeGithub {
    std::atomic<bool> stop{false};
    std::atomic<int> mode{0};   // 0 good, 1 wrong hash, 2 no release, 3 no asset
    std::atomic<int> nro_requests{0}, ranged{0};
    std::string nro, base;
};
static void serve_fake_github(int fd, FakeGithub* g) {
    while (!g->stop.load()) {
        int c = accept(fd, nullptr, nullptr);
        if (c < 0) break;
        std::string in;
        char buf[4096];
        while (in.find("\r\n\r\n") == std::string::npos) {
            ssize_t n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            in.append(buf, (size_t)n);
        }
        std::string head = in.substr(0, in.find("\r\n\r\n"));
        std::string path = head.substr(head.find(' ') + 1);
        path = path.substr(0, path.find(' '));
        std::string range;
        for (const auto& l : split_lines(head))
            if (to_lower(l.substr(0, l.find(':'))) == "range") range = trim(l.substr(l.find(':') + 1));
        std::string status = "200 OK", out, extra;
        if (path == "/repos/miiazertyy/OpenCodeNX/releases/latest") {
            if (g->mode == 2) status = "404 Not Found", out = "{}";
            else {
                std::string digest = g->mode == 1 ? std::string(64, 'a') : sha256_hex(g->nro);
                out = "{\"tag_name\":\"v99.0.0\",\"body\":\"new\",\"draft\":false,\"prerelease\":false,\"assets\":[";
                if (g->mode != 3)
                    out += "{\"name\":\"OpenCodeNX.nro\",\"browser_download_url\":\"" + g->base + "/OpenCodeNX.nro\",\"size\":" +
                           std::to_string(g->nro.size()) + ",\"digest\":\"sha256:" + digest + "\"}";
                out += "]}";
            }
        } else if (path == "/OpenCodeNX.nro") {
            size_t from = starts_with(range, "bytes=") ? (size_t)atol(range.c_str() + 6) : 0;
            if (from) g->ranged++;
            if (g->nro_requests++ == 0) {
                std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(g->nro.size()) + "\r\nConnection: close\r\n\r\n" +
                                   g->nro.substr(0, 100000);
                send(c, resp.data(), resp.size(), 0);
                close(c);
                continue;
            }
            if (from) status = "206 Partial Content", extra = "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(g->nro.size() - 1) + "/" + std::to_string(g->nro.size()) + "\r\n";
            out = g->nro.substr(from);
        } else status = "404 Not Found";
        std::string resp = "HTTP/1.1 " + status + "\r\n" + extra + "Content-Length: " + std::to_string(out.size()) + "\r\nConnection: close\r\n\r\n" + out;
        send(c, resp.data(), resp.size(), 0);
        close(c);
    }
}

TEST(updater_test_button) {
    using namespace oc::updater;
    http::global_init();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, port = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47830; p < 47880 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 8) == 0);
    FakeGithub g;
    g.base = "http://127.0.0.1:" + std::to_string(port);
    g.nro = std::string(0x10, '\0') + "NRO0";
    while (g.nro.size() < 300000) g.nro += (char)('a' + g.nro.size() % 23);
    std::thread th(serve_fake_github, fd, &g);
    set_api_base(g.base);
    vfs::mkdirs("/upd");
    vfs::write_file("/upd/OpenCodeNX.nro", "this copy");
    set_self_path("sdmc:/upd/OpenCodeNX.nro");
    auto run = [&] {
        start_test();
        TestReport t;
        for (int i = 0; i < 500; i++) {
            t = test_report();
            if (t.done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return t;
    };
    auto has = [](const TestReport& t, const std::string& text) {
        for (const auto& s : t.steps)
            if (contains(s.text, text)) return true;
        return false;
    };
    TestReport t = run();
    CHECK(t.done && t.ok && !t.running);
    CHECK_EQ(t.steps.size(), (size_t)5);
    for (const auto& s : t.steps) CHECK(s.ok);
    CHECK(has(t, "99.0.0 (newer than this copy)"));
    CHECK(has(t, "with its SHA-256"));
    CHECK(has(t, "Downloaded and checked"));
    CHECK_EQ(t.progress, 1.0f);
    // It was picked up where it stopped, not started over.
    CHECK_EQ(g.nro_requests.load(), 2);
    CHECK_EQ(g.ranged.load(), 1);
    // Nothing is left behind, and this copy is untouched.
    CHECK(!vfs::exists("/upd/OpenCodeNX.nro.test"));
    CHECK(!vfs::exists("/upd/OpenCodeNX.nro.test.part"));
    CHECK(!vfs::exists("/upd/OpenCodeNX.nro.test.old"));
    std::string self;
    CHECK(vfs::read_file("/upd/OpenCodeNX.nro", self) && self == "this copy");
    CHECK(status_json()["test"]["ok"].boolean());
    // A file that doesn't match GitHub's hash.
    g.mode = 1;
    t = run();
    CHECK(t.done && !t.ok);
    CHECK(has(t, "does not match the release"));
    CHECK(!t.steps.back().ok);
    CHECK(!vfs::exists("/upd/OpenCodeNX.nro.test.part"));
    // No release yet, and a release without the NRO.
    g.mode = 2;
    t = run();
    CHECK(!t.ok && has(t, "No release has been published yet"));
    CHECK_EQ(t.steps.size(), (size_t)1);
    g.mode = 3;
    t = run();
    CHECK(!t.ok && has(t, "has no OpenCodeNX.nro attached"));
    // The real thing: the same download, kept as the .new copy to install.
    g.mode = 0;
    g.nro_requests = 0;
    g.ranged = 0;
    start_check();
    for (int i = 0; i < 300 && state() == State::Checking; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(state() == State::UpdateAvailable);
    start_download();
    for (int i = 0; i < 500 && state() == State::Downloading; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(state() == State::Ready);
    CHECK_EQ(g.ranged.load(), 1);
    std::string got;
    CHECK(vfs::read_file("/upd/OpenCodeNX.nro.new", got, 1u << 20) && got == g.nro);
    CHECK(!vfs::exists("/upd/OpenCodeNX.nro.new.part"));
    g.stop = true;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    th.join();
    vfs::remove_tree("/upd");
    set_api_base("https://api.github.com");
    set_self_path("\"sdmc:/switch/OpenCodeNX/OpenCodeNX.nro\"");
}

// ───────────────────────── claude.ai login (OAuth) ─────────────────────────

TEST(claude_oauth_begin) {
    claude::LoginStart ls = claude::begin_login();
    CHECK_EQ(ls.verifier.size(), (size_t)64);
    // The state doubles as the PKCE verifier (the current OpenCode plugin's shape).
    CHECK_EQ(ls.state, ls.verifier);
    CHECK_EQ(ls.redirect_uri, std::string(claude::kCallbackUrl));
    CHECK(starts_with(ls.url, "https://claude.ai/oauth/authorize?"));
    CHECK(contains(ls.url, "client_id=" + oc::http::url_encode(claude::kClientId)));
    CHECK(contains(ls.url, "response_type=code"));
    CHECK(contains(ls.url, "code_challenge_method=S256"));
    CHECK(contains(ls.url, "state=" + ls.state));
    CHECK(contains(ls.url, "scope="));
    CHECK(!contains(ls.url, "org:create_api_key"));
    // The challenge must be base64url(SHA-256(verifier)).
    Sha256 sh;
    sh.update(ls.verifier.data(), ls.verifier.size());
    sh.hex();   // finalizes; sh.h now holds the digest
    std::string raw(32, '\0');
    for (int i = 0; i < 8; i++) {
        raw[i * 4] = (char)(sh.h[i] >> 24);
        raw[i * 4 + 1] = (char)(sh.h[i] >> 16);
        raw[i * 4 + 2] = (char)(sh.h[i] >> 8);
        raw[i * 4 + 3] = (char)sh.h[i];
    }
    std::string b64 = base64_encode(raw);
    while (!b64.empty() && b64.back() == '=') b64.pop_back();
    for (auto& ch : b64) {
        if (ch == '+') ch = '-';
        else if (ch == '/') ch = '_';
    }
    size_t p = ls.url.find("code_challenge=");
    CHECK(p != std::string::npos);
    std::string challenge = ls.url.substr(p + 15);
    size_t amp = challenge.find('&');
    if (amp != std::string::npos) challenge = challenge.substr(0, amp);
    CHECK_EQ(challenge, b64);
}

TEST(claude_oauth_parse) {
    std::string code, state;
    CHECK(claude::parse_pasted_code("https://platform.claude.com/oauth/code/callback?code=AAA123&state=ST", code, state));
    CHECK_EQ(code, std::string("AAA123"));
    CHECK_EQ(state, std::string("ST"));
    CHECK(claude::parse_pasted_code("code=BBB&state=ST2", code, state));
    CHECK_EQ(code, std::string("BBB"));
    CHECK_EQ(state, std::string("ST2"));
    CHECK(claude::parse_pasted_code("  CCC456  ", code, state));
    CHECK_EQ(code, std::string("CCC456"));
    CHECK_EQ(state, std::string(""));
    CHECK(claude::parse_pasted_code("DDD 0123456789abcdef0123456789abcdef", code, state));
    CHECK_EQ(code, std::string("DDD"));
    CHECK_EQ(state, std::string("0123456789abcdef0123456789abcdef"));
    CHECK(!claude::parse_pasted_code("   ", code, state));
    // state appears before code in a URL: code must still be found.
    CHECK(claude::parse_pasted_code("state=X&code=EEE", code, state));
    CHECK_EQ(code, std::string("EEE"));
    // Percent-encoding inside the pasted URL is decoded.
    CHECK(claude::parse_pasted_code("https://x/cb?code=AAA%2B%3D%3D&state=ST", code, state));
    CHECK_EQ(code, std::string("AAA+=="));
    // Whitespace (line-wrapped pastes) is dropped from the code.
    CHECK(claude::parse_pasted_code("AAA\n123 456", code, state));
    CHECK_EQ(code, std::string("AAA123456"));
    // A label like "Authentication code: ABC" yields just the code.
    CHECK(claude::parse_pasted_code("Authentication code: ABC789", code, state));
    CHECK_EQ(code, std::string("ABC789"));
    // A URL with no code param is rejected, not treated as the code itself.
    CHECK(!claude::parse_pasted_code("https://claude.ai/oauth/authorize?client_id=x", code, state));
    // A trailing fragment is dropped.
    CHECK(claude::parse_pasted_code("code=FFF#fragment", code, state));
    CHECK_EQ(code, std::string("FFF"));
}

TEST(claude_oauth_tool_names) {
    CHECK_EQ(claude::to_cc_tool_name("read"), std::string("Read"));
    CHECK_EQ(claude::to_cc_tool_name("shell"), std::string("Bash"));
    CHECK_EQ(claude::to_cc_tool_name("todowrite"), std::string("TodoWrite"));
    CHECK_EQ(claude::to_cc_tool_name("question"), std::string("AskUserQuestion"));
    CHECK_EQ(claude::to_cc_tool_name("sysinfo"), std::string("Sysinfo"));
    CHECK_EQ(claude::to_cc_tool_name(""), std::string(""));
    CHECK_EQ(claude::from_cc_tool_name("Read"), std::string("read"));
    CHECK_EQ(claude::from_cc_tool_name("Bash"), std::string("shell"));
    CHECK_EQ(claude::from_cc_tool_name("TodoWrite"), std::string("todowrite"));
    CHECK_EQ(claude::from_cc_tool_name("AskUserQuestion"), std::string("question"));
    CHECK_EQ(claude::from_cc_tool_name("Sysinfo"), std::string("sysinfo"));
    CHECK_EQ(claude::from_cc_tool_name(""), std::string(""));
    // Round-trips.
    for (const char* n : {"read", "write", "edit", "shell", "glob", "grep", "question", "todowrite",
                          "todoread", "task", "task_status", "task_wait", "task_cancel", "skill", "webfetch", "websearch", "http", "browser", "sysinfo", "power",
                          "homebrew", "appstore", "github_install", "titles", "console", "automation", "session"})
        CHECK_EQ(claude::from_cc_tool_name(claude::to_cc_tool_name(n)), std::string(n));
}

TEST(claude_oauth_sanitize) {
    std::string t = claude::sanitize_system_text(
        "You are OpenCodeNX, an AI agent that runs on a Switch.\n"
        "Here is some useful information about the environment you are running in:");
    CHECK(!contains(t, "You are OpenCodeNX, an AI agent"));
    CHECK(contains(t, "You are an AI agent"));
    CHECK(!contains(t, "useful information about the environment"));
    CHECK(contains(t, "Environment context you are running in:"));
}

TEST(claude_oauth_auth_json) {
    // set_oauth / remove_api_key round-trips through auth.json, and the
    // provider reports connected while the login exists.
    Config c;
    c.load("/switch/OpenCodeNX", "/");
    std::string err;
    CHECK(c.set_oauth("anthropic", "acc", "ref", 123456, &err));
    const ProviderInfo* p = c.provider("anthropic");
    CHECK(p != nullptr);
    CHECK(p->has_oauth());
    CHECK(p->has_key());
    Config c2;
    c2.load("/switch/OpenCodeNX", "/");
    const ProviderInfo* p2 = c2.provider("anthropic");
    CHECK(p2 != nullptr && p2->has_oauth());
    CHECK_EQ(p2->oauth_access, std::string("acc"));
    CHECK_EQ(p2->oauth_refresh, std::string("ref"));
    CHECK_EQ(p2->oauth_expires, 123456LL);
    c2.remove_api_key("anthropic");
    CHECK(!c2.provider("anthropic")->has_oauth());
}

TEST(claude_oauth_server_flow) {
    // The WebUI endpoints hand out an authorize URL and reject a completion
    // with no login pending (the real exchange needs the network).
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47411; p < 47431 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    std::string begin = http_call(port, "POST", "/auth/anthropic/claude", "{}");
    CHECK(contains(begin, "claude.ai/oauth/authorize"));
    CHECK(contains(begin, "\"url\""));
    // Completing with no login pending (this provider never started one)
    // must not touch the network.
    CHECK(contains(http_call(port, "POST", "/auth/google/claude/complete", "{\"code\":\"x\"}"), "no login in progress"));
    CHECK(contains(http_call(port, "POST", "/auth/deepseek/claude", "{}"), "does not offer"));
    srv.stop();
}


// ─────────────────────────────── model catalog ───────────────────────────────

static const char* kModelsDevSample = R"({
  "deepseek": {"id": "deepseek", "name": "DeepSeek", "npm": "@ai-sdk/openai-compatible", "api": "https://api.deepseek.com",
    "env": ["DEEPSEEK_API_KEY"], "doc": "https://api-docs.deepseek.com",
    "models": {"deepseek-chat": {"id": "deepseek-chat", "name": "DeepSeek Chat", "tool_call": true, "reasoning": false,
      "limit": {"context": 128000, "output": 8192}, "cost": {"input": 0.28, "output": 0.42, "cache_read": 0.028}}}},
  "anthropic": {"id": "anthropic", "name": "Anthropic", "npm": "@ai-sdk/anthropic", "env": ["ANTHROPIC_API_KEY"],
    "models": {"claude-x": {"id": "claude-x", "name": "Claude X", "attachment": true, "reasoning": true,
      "limit": {"context": 200000, "output": 64000}, "cost": {"input": 3, "output": 15}}}},
  "google": {"id": "google", "name": "Google", "npm": "@ai-sdk/google", "env": ["GOOGLE_API_KEY", "GEMINI_API_KEY"],
    "models": {"gemini-x": {"id": "gemini-x", "name": "Gemini X", "modalities": {"input": ["text", "image"], "output": ["text"]},
      "limit": {"context": 1000000, "output": 65536}},
      "imagen": {"id": "imagen", "name": "Imagen", "modalities": {"input": ["text"], "output": ["image"]}}}},
  "amazon-bedrock": {"id": "amazon-bedrock", "name": "Amazon Bedrock", "npm": "@ai-sdk/amazon-bedrock", "env": ["AWS_ACCESS_KEY_ID"],
    "models": {"m": {"id": "m", "name": "M"}}},
  "opencode": {"id": "opencode", "name": "OpenCode", "npm": "@ai-sdk/openai-compatible", "api": "https://opencode.ai/inference/openai/v1",
    "env": ["OPENCODE_API_KEY"], "models": {
      "big-pickle": {"id": "big-pickle", "name": "Big Pickle", "cost": {"input": 0, "output": 0}, "limit": {"context": 200000, "output": 32000}},
      "gpt-x": {"id": "gpt-x", "name": "GPT X", "cost": {"input": 1, "output": 8},
        "provider": {"npm": "@ai-sdk/openai", "api": "https://opencode.ai/inference/openai/v1"}},
      "old-free": {"id": "old-free", "name": "Old Free", "status": "deprecated", "cost": {"input": 0, "output": 0}}}}
})";

static const char* kZenSample = R"({"object": "list", "data": [
  {"id": "gpt-x", "name": "GPT X", "type": "chat", "limit": {"context": 400000, "output": 128000},
   "cost": {"text": {"input": {"price": 1.25, "cache": {"read": 0.125}}, "output": {"price": 10}}},
   "capabilities": {"tools": {"supported": true}, "reasoning": {"supported": true}},
   "api": {"responses": {"base_url": "https://opencode.ai/inference/openai/v1"}}, "recommended_api": "responses"},
  {"id": "tinsel-free", "name": "Tinsel Free", "type": "chat", "limit": {"context": 1000000, "output": 32000},
   "cost": {"text": {"input": {"price": 0}, "output": {"price": 0}}}, "modalities": {"input": ["text", "image"]},
   "api": {"chat-completions": {"base_url": "https://opencode.ai/inference/openai/v1"}}, "recommended_api": "chat-completions"},
  {"id": "claude-z", "name": "Claude Z", "type": "chat",
   "cost": {"text": {"input": {"price": 3}, "output": {"price": 15}}},
   "api": {"messages": {"base_url": "https://opencode.ai/inference/anthropic/v1"}}, "recommended_api": "messages"},
  {"id": "gem-z", "name": "Gem Z", "type": "chat", "api": {"interactions": {"base_url": "https://opencode.ai/inference/google/v1beta"}},
   "recommended_api": "interactions"},
  {"id": "embed", "name": "Embed", "type": "embedding"}
]})";

TEST(catalog_models_dev) {
    catalog::Data d;
    std::string err;
    CHECK(catalog::parse_models_dev(kModelsDevSample, d, &err));
    CHECK_EQ(d.providers.size(), (size_t)5);
    const catalog::Provider* ds = d.provider("deepseek");
    CHECK(ds && ds->api == "openai" && ds->base_url == "https://api.deepseek.com" && ds->env == "DEEPSEEK_API_KEY");
    CHECK(ds && ds->models.size() == 1 && ds->models[0].cost_input == 0.28 && ds->models[0].context == 128000 && !ds->models[0].free);
    const catalog::Provider* an = d.provider("anthropic");
    CHECK(an && an->api == "anthropic" && an->base_url == "https://api.anthropic.com" && an->models[0].images && an->models[0].reasoning);
    // Gemini through its OpenAI-compatible endpoint; image generators are left out.
    const catalog::Provider* g = d.provider("google");
    CHECK(g && g->api == "openai" && contains(g->base_url, "generativelanguage.googleapis.com"));
    CHECK(g && g->models.size() == 1 && g->models[0].images);
    const catalog::Provider* br = d.provider("amazon-bedrock");
    CHECK(br && !br->supported());
    const catalog::Provider* oc = d.provider("opencode");
    CHECK(oc && oc->models.size() == 3);
    const catalog::Model* gx = nullptr;
    for (const auto& m : oc->models)
        if (m.id == "gpt-x") gx = &m;
    CHECK(gx && gx->api == "openai-responses");   // OpenAI's own SDK on an OpenAI-compatible provider
    CHECK(oc && oc->models[0].free);
    // The compact form keeps everything, gzipped or not.
    std::string text = catalog::encode(d), gz, back_text;
    CHECK(zip::gzip(text, gz) && zip::gunzip(gz, back_text) && back_text == text);
    catalog::Data back;
    CHECK(catalog::decode(text, back, &err));
    CHECK_EQ(back.model_count(), d.model_count());
    CHECK(back.provider("opencode") && back.provider("opencode")->models[1].api == oc->models[1].api);
    CHECK(back.provider("deepseek") && back.provider("deepseek")->models[0].cost_cache_read == 0.028);
    CHECK(!catalog::decode("hello", back));
}

TEST(catalog_zen_live_list) {
    catalog::Data d;
    catalog::parse_models_dev(kModelsDevSample, d);
    std::vector<catalog::Model> zen;
    CHECK(catalog::parse_zen(kZenSample, zen));
    CHECK_EQ(zen.size(), (size_t)4);   // the embedding model is not a chat model
    catalog::apply_zen(d, zen, 1234);
    const catalog::Provider* oc = d.provider("opencode");
    CHECK(oc && oc->models.size() == 4 && d.zen_ms == 1234);
    // Free first; models Zen no longer serves are gone.
    CHECK(oc && oc->models[0].id == "tinsel-free" && oc->models[0].free && oc->models[0].images);
    bool old = false;
    for (const auto& m : oc->models) {
        if (m.id == "old-free" || m.id == "big-pickle") old = true;
        if (m.id == "gpt-x") CHECK(m.api == "openai-responses" && m.cost_output == 10 && m.reasoning && m.base_url.empty());
        if (m.id == "claude-z") CHECK(m.api == "anthropic" && m.base_url == "https://opencode.ai/inference/anthropic/v1");
        if (m.id == "gem-z") CHECK(m.api == "none");
    }
    CHECK(!old);
}

TEST(catalog_merged_into_providers) {
    // The built-in copy (romfs/models.tsv.gz) is merged into the presets.
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    const Config& c = e.config();
    CHECK(c.catalog != nullptr);
    if (!c.catalog) return;
    CHECK(c.providers.size() > 300);
    size_t models = 0;
    for (const auto& p : c.providers) models += p.models.size();
    CHECK(models > 5000);
    const ProviderInfo* oc = c.provider("opencode");
    CHECK(oc && oc->name == "OpenCode Zen" && oc->keyless && oc->preset);
    int free = 0;
    for (const auto& m : oc->models)
        if (m.free) {
            free++;
            CHECK(oc->usable(m));   // no key needed
        }
    CHECK(free > 0);
    // Presets keep their ids and keys; unsupported providers stay listed.
    CHECK(c.provider("together") && !c.provider("togetherai"));
    const ProviderInfo* br = c.provider("amazon-bedrock");
    CHECK(br && !br->supported());
    // Nothing deprecated unless asked for.
    // Deprecated models stay known but are not listed; preset models the
    // catalog dropped (deepseek-chat) are kept.
    bool any_deprecated = false, listed_deprecated = false;
    for (const auto& p : c.providers)
        for (const auto& m : p.models) {
            any_deprecated |= m.deprecated();
            listed_deprecated |= m.deprecated() && c.listed(m);
        }
    CHECK(any_deprecated && !listed_deprecated);
    const ProviderInfo* ds = c.provider("deepseek");
    CHECK(ds && ds->model("deepseek-chat") && ds->model("deepseek-chat")->name == "DeepSeek Chat");
    // A paid model of a keyless provider still needs a key.
    for (const auto& m : oc->models)
        if (!m.free && oc->api_key.empty()) { CHECK(!oc->usable(m)); break; }
    // state.json keeps only models added by hand.
    std::string st;
    CHECK(c.save_state());
    vfs::read_file(c.state_path(), st);
    CHECK(st.size() < 4096);
}

// A one-shot HTTP server that answers with a canned body and keeps the request.
struct OneShotServer {
    int fd = -1, port = 0;
    std::string request, response;
    std::thread th;
    bool start(const std::string& resp) {
        response = resp;
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (int p = 47600; p < 47650; p++) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd, (sockaddr*)&a, sizeof a) == 0) { port = p; break; }
        }
        if (!port || listen(fd, 1) != 0) return false;
        th = std::thread([this] {
            int c = accept(fd, nullptr, nullptr);
            if (c < 0) return;
            char buf[8192];
            size_t want = std::string::npos;
            while (request.size() < want) {
                ssize_t n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                request.append(buf, (size_t)n);
                size_t h = request.find("\r\n\r\n");
                if (h != std::string::npos && want == std::string::npos) {
                    size_t cl = to_lower(request).find("content-length:");
                    want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(request.c_str() + cl + 15));
                }
            }
            std::string out = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\nContent-Length: " +
                              std::to_string(response.size()) + "\r\n\r\n" + response;
            if (send(c, out.data(), out.size(), 0) < 0) {}
            close(c);
        });
        return true;
    }
    ~OneShotServer() {
        if (th.joinable()) th.join();
        if (fd >= 0) close(fd);
    }
};

// Model providers refuse a request with one byte that is not UTF-8 ("invalid
// unicode code point"), and every later turn of that session with it: what
// the JSON writer puts out is always valid UTF-8.
TEST(json_always_valid_utf8) {
    struct Case { std::string in, out; };
    const std::string bad = "\xEF\xBF\xBD";
    const Case cases[] = {
        {"plain \xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80", "plain \xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80"},   // é € 😀 kept
        {"a\xFF" "b", "a" + bad + "b"},                    // not a lead byte
        {"\xC0\x80", bad + bad},                          // overlong NUL
        {"\xE0\x80\xAF", bad + bad + bad},                // overlong '/'
        {"\xED\xA0\x80", bad + bad + bad},                // a surrogate, in UTF-8
        {"\xF4\x90\x80\x80", bad + bad + bad + bad},      // past U+10FFFF
        {"cut \xE2\x82", "cut " + bad + bad},             // a character cut in half
        {"\x80 lone", bad + " lone"},
        {std::string("nul\0x", 5), std::string("nul\\u0000x")},
    };
    for (const auto& c : cases) {
        std::string d = Json(c.in).dump();
        CHECK(utf8_valid(d));
        CHECK_EQ(d, "\"" + c.out + "\"");
    }
    std::string bin;
    for (int i = 0; i < 4096; i++) bin += (char)((i * 7919) & 255);
    Json j = Json::object().set("k", bin).set(bin, [&] { Json a = Json::array(); a.push_back(bin); return a; }());
    CHECK(utf8_valid(j.dump()) && utf8_valid(j.dump(2)));
    CHECK(utf8_valid(json_quote(bin)));
    CHECK(utf8_valid(utf8_sanitize(bin)) && utf8_valid(utf8_sanitize("\xED\xA0\x80")));

    // A tool's binary output (a log, a save) on its way to each API.
    for (const char* api : {"openai", "openai-responses", "anthropic"}) {
        OneShotServer srv;
        CHECK(srv.start("data: [DONE]\n\n"));
        llm::ProviderConfig pc;
        pc.api = api;
        pc.base_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1";
        pc.api_key = "public";
        auto prov = llm::make_provider(pc);
        llm::Request req;
        req.model = "m";
        req.system = "s";
        llm::Message u;
        u.role = llm::Role::User;
        u.text = "read the log \xFF";
        req.messages.push_back(u);
        llm::Message a;
        a.role = llm::Role::Assistant;
        a.tool_calls.push_back({"call_1", "bash", "{\"command\":\"cat log\xC0\"}"});
        req.messages.push_back(a);
        llm::Message t;
        t.role = llm::Role::Tool;
        t.tool_call_id = "call_1";
        t.text = "SaltyNX " + bin;
        req.messages.push_back(t);
        llm::Callbacks cb;
        prov->chat(req, cb, nullptr);
        if (srv.th.joinable()) srv.th.join();
        size_t h = srv.request.find("\r\n\r\n");
        CHECK(h != std::string::npos);
        std::string body = h == std::string::npos ? "" : srv.request.substr(h + 4);
        CHECK(body.size() > 4096 && utf8_valid(body));
        if (!utf8_valid(body)) printf("  %s: the request body is not UTF-8\n", api);
    }
}

// Accepts one connection and answers `count` requests on it (keep-alive).
static void serve_keepalive(int fd, int count, std::vector<std::string>* paths) {
    int c = accept(fd, nullptr, nullptr);
    if (c < 0) return;
    std::string in;
    char buf[4096];
    for (int i = 0; i < count; i++) {
        size_t h;
        while ((h = in.find("\r\n\r\n")) == std::string::npos) {
            ssize_t n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) { close(c); return; }
            in.append(buf, (size_t)n);
        }
        size_t sp = in.find(' ');
        paths->push_back(in.substr(sp + 1, in.find(' ', sp + 1) - sp - 1));
        in.erase(0, h + 4);
        std::string body = "reply " + std::to_string(i + 1);
        std::string out = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        if (send(c, out.data(), out.size(), 0) < 0) break;
    }
    // Wait for the client to hang up, so a third connection would not be accepted.
    while (recv(c, buf, sizeof buf, 0) > 0) {}
    close(c);
}

// A small server for the http tool: one request per connection.
static void serve_http_tool(int fd, std::atomic<bool>* stop) {
    while (!stop->load()) {
        int c = accept(fd, nullptr, nullptr);
        if (c < 0) break;
        std::string in;
        char buf[4096];
        size_t need = std::string::npos;
        while (true) {
            size_t h = in.find("\r\n\r\n");
            if (h != std::string::npos && need == std::string::npos) {
                need = h + 4;
                std::string lower = to_lower(in.substr(0, h));
                size_t cl = lower.find("content-length:");
                if (cl != std::string::npos) need += (size_t)atol(lower.c_str() + cl + 15);
            }
            if (need != std::string::npos && in.size() >= need) break;
            ssize_t n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            in.append(buf, (size_t)n);
        }
        size_t h = in.find("\r\n\r\n");
        std::string head = h == std::string::npos ? in : in.substr(0, h), body = h == std::string::npos ? "" : in.substr(h + 4);
        std::string method = head.substr(0, head.find(' '));
        std::string path = head.substr(method.size() + 1, head.find(' ', method.size() + 1) - method.size() - 1);
        auto hdr = [&](const std::string& name) {
            for (const auto& l : split_lines(head))
                if (to_lower(l.substr(0, l.find(':'))) == name) return trim(l.substr(l.find(':') + 1));
            return std::string();
        };
        std::string status = "200 OK", extra, out, type = "text/plain";
        if (path == "/login" && contains(body, "user=ann")) status = "302 Found", extra = "Location: /home\r\nSet-Cookie: sid=s3cret; Path=/\r\n";
        else if (path == "/login") status = "401 Unauthorized", out = "who?";
        else if (path == "/home") out = "home cookie=" + hdr("cookie");
        else if (path == "/see-other") status = "303 See Other", extra = "Location: /echo\r\n";
        else if (path == "/temp") status = "307 Temporary Redirect", extra = "Location: /echo\r\n";
        else if (path == "/file.bin") type = "application/octet-stream", out = std::string("\0\1bin", 5);
        else if (path == "/missing") status = "404 Not Found", out = "nope";
        else if (path == "/big" || path == "/cut") {
            // 100000 bytes with ranges; /cut drops the connection after 40000.
            std::string data(100000, 'x');
            for (size_t i = 0; i < data.size(); i++) data[i] = (char)('a' + i % 26);
            std::string range = hdr("range");
            size_t from = starts_with(range, "bytes=") ? (size_t)atol(range.c_str() + 6) : 0;
            type = "application/octet-stream", extra = "ETag: \"v1\"\r\n";
            if (from >= data.size()) status = "416 Range Not Satisfiable", extra += "Content-Range: bytes */100000\r\n";
            else if (from) status = "206 Partial Content", extra += "Content-Range: bytes " + std::to_string(from) + "-99999/100000\r\n", out = data.substr(from);
            else out = data;
            if (path == "/cut" && !from) {
                std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n" + extra +
                                   "Content-Length: 100000\r\nConnection: close\r\n\r\n" + data.substr(0, 40000);
                send(c, resp.data(), resp.size(), 0);
                close(c);
                continue;
            }
        }
        else out = method + " ct=" + hdr("content-type") + " auth=" + hdr("authorization") + " x=" + hdr("x-token") + " body=" + body;
        std::string resp = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\n" + extra + "Content-Length: " + std::to_string(out.size()) +
                           "\r\nConnection: close\r\n\r\n" + out;
        send(c, resp.data(), resp.size(), 0);
        close(c);
    }
}

TEST(http_tool_sessions) {
    http::global_init();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, port = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47710; p < 47760 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 8) == 0);
    std::atomic<bool> stop{false};
    std::thread th(serve_http_tool, fd, &stop);
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session();
    ctx.agent = "build";
    Tool* t = e.tools().get("http");
    CHECK(t != nullptr);
    if (!t) { stop = true; shutdown(fd, SHUT_RDWR); close(fd); th.join(); return; }
    auto call = [&](const std::string& json) {
        Json in = Json::parse_or(json);
        in["url"] = base + in["url"].str();
        return t->execute(in, ctx);
    };
    // A login: the form is posted, the 302 is followed with GET and the cookie it set.
    ToolResult r = call(R"({"url": "/login", "form": {"user": "ann"}, "session": "t1", "clear_session": true})");
    CHECK(!r.error);
    CHECK(starts_with(r.output, "HTTP/1.1 200 OK\nRedirects: 302 " + base + "/home\n"));
    CHECK(contains(r.output, "\n\nhome cookie=sid=s3cret\n[session t1: 1 cookie]\n"));
    CHECK_EQ(r.metadata["method"].str(), std::string("GET"));
    CHECK_EQ(r.metadata["status"].integer(), (int64_t)200);
    // The next call, and any after a restart, read the session from the SD card.
    std::string jar;
    CHECK(vfs::read_file("/switch/OpenCodeNX/web-sessions/t1.cookies", jar));
    CHECK(starts_with(jar, "# Netscape HTTP Cookie File\n") && contains(jar, "\tsid\ts3cret\n"));
    CHECK(contains(call(R"({"url": "/home", "session": "t1"})").output, "home cookie=sid=s3cret"));
    CHECK(ends_with(call(R"({"url": "/home"})").output, "\n\nhome cookie="));
    CHECK(contains(call(R"({"url": "/login", "form": {"user": "bob"}})").output, "HTTP/1.1 401 Unauthorized\n"));
    CHECK(contains(call(R"({"url": "/login", "form": {"user": "ann"}, "follow_redirects": false})").output, "HTTP/1.1 302 Found\n"));
    // Session headers stay until dropped.
    CHECK(contains(call(R"({"url": "/echo", "session": "t1", "session_headers": {"X-Token": "abc"}})").output, " x=abc "));
    CHECK(contains(call(R"({"url": "/echo", "session": "t1"})").output, "GET ct= auth= x=abc body="));
    CHECK(contains(call(R"({"url": "/echo", "session": "t1", "session_headers": {"X-Token": ""}})").output, " x= "));
    CHECK(contains(e.tools().get("http")->describe(e), "Saved sessions: t1."));
    // Bodies.
    CHECK(contains(call(R"({"url": "/echo", "json": {"a": 1}})").output, "POST ct=application/json auth= x= body={\"a\":1}"));
    CHECK(contains(call(R"({"url": "/echo", "method": "patch", "body": "raw"})").output, "PATCH ct=application/x-www-form-urlencoded auth= x= body=raw"));
    CHECK(contains(call(R"({"url": "/echo", "auth": "u:p"})").output, " auth=Basic dTpw "));
    CHECK(contains(call(R"({"url": "/echo", "headers": {"Content-Type": "text/csv"}, "form": {"a b": "c&d"}})").output, "POST ct=text/csv auth= x= body=a%20b=c%26d"));
    // Redirects as browsers take them: 303 turns PUT into GET, 307 keeps POST and its body.
    r = call(R"({"url": "/see-other", "method": "PUT", "body": "x"})");
    CHECK(contains(r.output, "Redirects: 303 " + base + "/echo\n") && ends_with(r.output, "GET ct= auth= x= body="));
    CHECK(contains(call(R"({"url": "/temp", "body": "k=v"})").output, "POST ct=application/x-www-form-urlencoded auth= x= body=k=v"));
    // Uploads.
    CHECK(vfs::write_file("/test/up.txt", "hello up"));
    r = call(R"({"url": "/echo", "form": {"n": "1"}, "files": [{"field": "f", "path": "/test/up.txt"}]})");
    CHECK(contains(r.output, "POST ct=multipart/form-data; boundary=----OpenCodeNX"));
    CHECK(contains(r.output, "Content-Disposition: form-data; name=\"n\"\r\n\r\n1\r\n"));
    CHECK(contains(r.output, "Content-Disposition: form-data; name=\"f\"; filename=\"up.txt\"\r\nContent-Type: text/plain\r\n\r\nhello up\r\n"));
    CHECK(contains(call(R"({"url": "/echo", "method": "PUT", "body_file": "/test/up.txt"})").output, "PUT ct=text/plain auth= x= body=hello up"));
    // Downloads, and binary bodies.
    r = call(R"({"url": "/file.bin", "save_to": "/test/dl/"})");
    std::string got;
    CHECK(vfs::read_file("/test/dl/file.bin", got) && got == std::string("\0\1bin", 5));
    CHECK(contains(r.output, "Saved 5 B to /test/dl/file.bin"));
    CHECK(!vfs::exists("/test/dl/file.bin.part"));
    // A download cut part way keeps its part; the same call resumes it with a range.
    std::string whole(100000, 'x');
    for (size_t i = 0; i < whole.size(); i++) whole[i] = (char)('a' + i % 26);
    std::vector<Json> updates;
    ctx.update = [&](const std::string&, const Json& md) { updates.push_back(md); };
    r = call(R"({"url": "/cut", "save_to": "/test/dl/cut.bin"})");
    CHECK(contains(r.output, "(Not saved yet: 39.1 KB of 97.7 KB are kept in /test/dl/cut.bin.part; the same call resumes the download.)"));
    CHECK(vfs::read_file("/test/dl/cut.bin.part", got) && got == whole.substr(0, 40000) && !vfs::exists("/test/dl/cut.bin"));
    CHECK(vfs::read_file("/test/dl/cut.bin.part.tag", got) && got == "\"v1\"");
    r = call(R"({"url": "/cut", "save_to": "/test/dl/cut.bin"})");
    CHECK(contains(r.output, "HTTP/1.1 206 Partial Content\n") && contains(r.output, "Saved 97.7 KB to /test/dl/cut.bin (resumed after 39.1 KB)"));
    CHECK(vfs::read_file("/test/dl/cut.bin", got) && got == whole);
    CHECK(!vfs::exists("/test/dl/cut.bin.part") && !vfs::exists("/test/dl/cut.bin.part.tag"));
    // A part that was whole already; resume false starts over.
    CHECK(vfs::write_file("/test/dl/big.bin.part", whole));
    CHECK(contains(call(R"({"url": "/big", "save_to": "/test/dl/big.bin"})").output, "(the earlier download was already complete)"));
    CHECK(vfs::read_file("/test/dl/big.bin", got) && got == whole);
    CHECK(vfs::write_file("/test/dl/big.bin.part", "zzz"));
    CHECK(contains(call(R"({"url": "/big", "save_to": "/test/dl/big.bin", "resume": false})").output, "Saved 97.7 KB to /test/dl/big.bin\n"));
    CHECK(vfs::read_file("/test/dl/big.bin", got) && got == whole);
    CHECK(!updates.empty() && updates.back()["progress"]["done"].number() > 0);
    ctx.update = nullptr;
    r = call(R"({"url": "/missing", "save_to": "/test/dl/missing.txt"})");
    CHECK(contains(r.output, "(Not saved: the status is 404.)\nnope") && !vfs::exists("/test/dl/missing.txt"));
    CHECK(contains(call(R"({"url": "/file.bin"})").output, "(A binary body of 5 B; give save_to to keep it.)"));
    CHECK(call(R"({"url": "/echo", "session": "../x"})").error);
    // Permissions: reading is webfetch; posting is webfetch_post, which asks by default.
    auto need = [&](const std::string& json) { return t->permissions(Json::parse_or(json), ctx); };
    auto n = need(R"({"url": "https://api.example.com/v1/x"})");
    CHECK(n.size() == 1 && n[0].action == "webfetch" && n[0].always[0] == "https://api.example.com/*");
    n = need(R"({"url": "https://api.example.com/v1/x", "json": {}, "save_to": "/test/o.json"})");
    CHECK(n.size() == 2 && n[0].action == "webfetch_post" && n[0].title == "POST https://api.example.com/v1/x" && n[1].action == "edit");
    CHECK_EQ(evaluate(default_rules(), "webfetch_post", "https://x/"), Effect::Ask);
    CHECK_EQ(evaluate(default_rules(), "webfetch", "https://x/"), Effect::Allow);
    stop = true;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    th.join();
}

// A small site for the browser tool: pages with scripts, a login form, a
// module, a page that opens a new tab.
static void serve_browser_site(int fd, std::atomic<bool>* stop) {
    while (!stop->load()) {
        int c = accept(fd, nullptr, nullptr);
        if (c < 0) break;
        std::string in;
        char buf[4096];
        size_t need = std::string::npos;
        while (true) {
            size_t h = in.find("\r\n\r\n");
            if (h != std::string::npos && need == std::string::npos) {
                need = h + 4;
                std::string lower = to_lower(in.substr(0, h));
                size_t cl = lower.find("content-length:");
                if (cl != std::string::npos) need += (size_t)atol(lower.c_str() + cl + 15);
            }
            if (need != std::string::npos && in.size() >= need) break;
            ssize_t n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            in.append(buf, (size_t)n);
        }
        size_t h = in.find("\r\n\r\n");
        std::string head = h == std::string::npos ? in : in.substr(0, h), body = h == std::string::npos ? "" : in.substr(h + 4);
        if (head.find(' ') == std::string::npos) {   // a connection that sent nothing (a browser's spare one)
            close(c);
            continue;
        }
        std::string method = head.substr(0, head.find(' '));
        std::string path = head.substr(method.size() + 1, head.find(' ', method.size() + 1) - method.size() - 1);
        std::string cookie;
        for (const auto& l : split_lines(head))
            if (to_lower(l.substr(0, l.find(':'))) == "cookie") cookie = trim(l.substr(l.find(':') + 1));
        std::string status = "200 OK", extra, out, type = "text/html; charset=utf-8";
        if (path == "/") {
            out = "<!doctype html><title>Shop</title><link rel=stylesheet href=/s.css><script src=/app.js defer></script>"
                  "<h1>Welcome</h1><a href=/account>My account</a> <a href=/new target=_blank>Elsewhere</a>"
                  "<div id=list>Loading</div><button id=more>Load more</button><p class=gone>Hidden</p>"
                  "<form action=/search><input name=q aria-label=Search><button>Go</button></form>"
                  "<script>console.log('inline', document.readyState)</script>";
        } else if (path == "/s.css") {
            type = "text/css", out = ".gone { display: none }";
        } else if (path == "/app.js") {
            type = "text/javascript";
            out = "fetch('/api').then(r => r.json()).then(a => { list.textContent = a.join(', '); });"
                  "more.onclick = () => setTimeout(() => { list.insertAdjacentHTML('beforeend', '<p>Extra</p>'); localStorage.n = 1; }, 400);";
        } else if (path == "/api") {
            type = "application/json", out = "[\"Apple\",\"Pear\"]";
        } else if (path == "/account") {
            if (contains(cookie, "user=")) out = "<title>Account</title><h1>Hello " + cookie.substr(cookie.find("user=") + 5) + "</h1>";
            else status = "302 Found", extra = "Location: /login\r\n";
        } else if (path == "/login" && method == "POST") {
            if (contains(body, "password=hunter2")) status = "303 See Other", extra = "Location: /account\r\nSet-Cookie: user=ann; Path=/; HttpOnly\r\n";
            else out = "<title>Login</title><p>Wrong password</p>";
        } else if (path == "/login") {
            out = "<title>Login</title><form method=post><label>Email <input name=email></label>"
                  "<label>Password <input name=password type=password></label><button>Sign in</button></form>";
        } else if (path.rfind("/search", 0) == 0) {
            out = "<title>Search</title><p>Results for " + path.substr(path.find('=') + 1) + "</p>";
        } else if (path == "/new") {
            out = "<title>New</title><p>A new tab</p>";
        } else if (path == "/handoff") {   // a sign-in the user does in Chrome
            out = "<title>Sign in</title><script>document.cookie = 'seen=chrome; path=/';"
                  "setTimeout(() => location.href = '/account', 300)</script>";
        } else if (path == "/mod") {
            out = "<title>Mod</title><div id=o>none</div><script type=module>import { x } from './m.js'; o.textContent = x;"
                  "if (confirm('Go?')) console.log('ok'); setTimeout(() => document.body.append('Late'), 3000);</script>";
        } else if (path == "/m.js") {
            type = "text/javascript", out = "export const x = 'from a module';";
        } else {
            status = "404 Not Found", out = "<title>Not found</title>";
        }
        std::string resp = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\n" + extra + "Content-Length: " + std::to_string(out.size()) +
                           "\r\nConnection: close\r\n\r\n" + out;
        send(c, resp.data(), resp.size(), 0);
        close(c);
    }
}

TEST(browser_tool_site) {
    http::global_init();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, port = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47760; p < 47810 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 16) == 0);
    std::atomic<bool> stop{false};
    std::thread th(serve_browser_site, fd, &stop);
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session();
    ctx.agent = "build";
    std::vector<std::string> asked;
    ctx.ask = [&](const PermissionNeed& n, std::string*) { asked.push_back(n.action + " " + n.resources[0]); return true; };
    Tool* t = e.tools().get("browser");
    CHECK(t != nullptr);
    if (!t) { stop = true; shutdown(fd, SHUT_RDWR); close(fd); th.join(); return; }
    auto call = [&](const std::string& json) {
        Json in = Json::parse_or(json);
        if (in.has("url")) in["url"] = base + in["url"].str();
        return t->execute(in, ctx);
    };
    // The page with its stylesheet, a deferred script and what it fetched.
    ToolResult r = call(R"({"action": "open", "url": "/"})");
    CHECK(!r.error);
    CHECK(starts_with(r.output, "Page: Shop\nURL: " + base + "/\n\n# Welcome\n\n[My account](/account){e1} [Elsewhere](/new){e2}\nApple, Pear\n{e3 button \"Load more\"}"));
    CHECK(!contains(r.output, "Hidden"));
    CHECK(contains(r.output, "{e4 textbox \"Search\"} {e5 button \"Go\"}"));
    CHECK(contains(r.output, "\nConsole:\ninline loading\n"));
    // A click whose effect comes later, on the page's clock.
    r = call(R"({"action": "click", "target": "e3"})");
    CHECK(starts_with(r.output, "Clicked e3.\nPage: Shop\n") && contains(r.output, "Apple, Pear\n\nExtra"));
    // A redirect to a login form, the form sent, a 303 with an HttpOnly cookie.
    r = call(R"({"action": "click", "target": "text=My account"})");
    CHECK(contains(r.output, "Page: Login\nURL: " + base + "/login\n"));
    CHECK(contains(r.output, "{e6 textbox \"Email\"} {e7 password \"Password\"} {e8 button \"Sign in\"}"));
    call(R"({"action": "type", "target": "label=Email", "text": "ann@example.com"})");
    r = call(R"({"action": "type", "target": "e7", "text": "hunter2", "submit": true})");
    CHECK(contains(r.output, "Page: Account\n") && contains(r.output, "# Hello ann"));
    CHECK(std::find(asked.begin(), asked.end(), "webfetch_post " + base + "/login") != asked.end());
    r = call(R"({"action": "eval", "script": "document.cookie + '|' + localStorage.n + '|' + history.length"})");
    CHECK(starts_with(r.output, "Result: |1|3\n"));
    // History.
    r = call(R"({"action": "back"})");
    CHECK(contains(r.output, "Page: Login\n"));
    r = call(R"({"action": "back"})");
    CHECK(contains(r.output, "Page: Shop\n"));
    r = call(R"({"action": "forward"})");
    CHECK(contains(r.output, "Page: Login\n"));
    // A GET form, and a link that opens a new tab.
    call(R"({"action": "open", "url": "/"})");
    r = call(R"({"action": "type", "target": "label=Search", "text": "plums", "submit": true})");
    CHECK(contains(r.output, "Page: Search\n") && contains(r.output, "Results for plums"));
    call(R"({"action": "back"})");
    r = call(R"({"action": "snapshot", "format": "none"})");
    CHECK(contains(r.output, "Page: Shop\n"));
    r = call(R"({"action": "click", "target": "text=Elsewhere"})");
    CHECK(contains(r.output, "Page: New\n") && contains(r.output, "Tab 2 of 2 open"));
    CHECK(contains(call(R"({"action": "tabs"})").output, "2. New — " + base + "/new  [current]"));
    r = call(R"({"action": "close_tab", "tab": 2})");
    CHECK(contains(r.output, "Closed tab 2.\nPage: Shop\n"));
    // Modules, dialogs, a timer that a wait outlasts, and await in eval.
    r = call(R"({"action": "open", "url": "/mod"})");
    CHECK(contains(r.output, "from a module") && contains(r.output, "\nDialogs:\nconfirm: \"Go?\" (answered OK)\n"));
    CHECK(contains(r.output, "\nConsole:\nok\n"));
    r = call(R"({"action": "wait", "text": "Late"})");
    CHECK(starts_with(r.output, "Found \"Late\".\n"));
    r = call(R"({"action": "eval", "script": "await new Promise(r => setTimeout(r, 50)); return [1, 2]"})");
    CHECK(starts_with(r.output, "Result: [1, 2]\n"));
    // Errors say what to do.
    r = call(R"({"action": "click", "target": "e99"})");
    CHECK(r.error && contains(r.output, "no element e99"));
    r = call(R"({"action": "open", "url": "/nothing"})");
    CHECK(contains(r.output, "Status: 404\n"));
#ifndef __SWITCH__
    // show: a page the user works in, in Chrome (headless here); its cookies
    // come back and the tab goes on from where it ended.
    if (!screenshot::find_chrome().empty()) {
        setenv("OCNX_SHOW_HEADLESS", "1", 1);
        r = call(R"({"action": "show", "url": "/handoff", "until": "/account", "timeout": 30})");   // until: from the page's origin
        CHECK(!r.error);
        // The signed-in cookie (HttpOnly) went to Chrome and came back with the page's own.
        CHECK(starts_with(r.output, "The page reached " + base + "/account in Chrome: " + base + "/account.\n2 cookies came back from Chrome into this browser.\n"));
        CHECK(contains(r.output, "Page: Account\nURL: " + base + "/account\n") && contains(r.output, "# Hello ann"));
        CHECK_EQ(r.metadata["ended"].str(), "until");
        CHECK(starts_with(call(R"({"action": "eval", "script": "document.cookie"})").output, "Result: seen=chrome\n"));
        // Without until it lasts until the user closes it, or the timeout.
        r = call(R"({"action": "show", "timeout": 10})");
        CHECK(!r.error && starts_with(r.output, "The page was open in Chrome for 10 s; it is closed now.\n"));
        unsetenv("OCNX_SHOW_HEADLESS");
    }
#endif
    r = call(R"({"action": "show", "url": "/handoff", "on": "console"})");
    CHECK(r.error && contains(r.output, "The console's browser did not open: the web applet is the Nintendo Switch's own browser"));
    CHECK(contains(call(R"({"action": "close"})").output, "The browser is closed"));
    CHECK(call(R"({"action": "snapshot"})").error);
    stop = true;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    th.join();
}

TEST(http_reuses_connections) {
    http::global_init();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, port = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47650; p < 47700 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 4) == 0);
    std::vector<std::string> paths;
    std::thread th(serve_keepalive, fd, 2, &paths);
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    http::Request a;
    a.url = base + "/one";
    a.timeout_sec = 5;
    http::Response r1 = http::perform(a);
    http::Request b = a;
    b.url = base + "/two";
    http::Response r2 = http::perform(b);   // only answered if it reuses the first connection
    CHECK(r1.ok() && r1.body == "reply 1");
    CHECK(r2.ok() && r2.body == "reply 2");
    CHECK(r1.new_connections == 1 && r2.new_connections == 0);
    shutdown(fd, SHUT_RDWR);
    close(fd);
    // The client keeps the connection open in its cache; the server thread
    // ends once curl closes it at cleanup, or after the listening socket goes.
    th.detach();
    CHECK(paths.size() >= 1 && paths[0] == "/one");
}

TEST(responses_api_stream) {
    std::string sse =
        "event: response.created\ndata: {\"type\":\"response.created\",\"response\":{\"id\":\"r1\"}}\n\n"
        "event: response.reasoning_summary_text.delta\ndata: {\"type\":\"response.reasoning_summary_text.delta\",\"delta\":\"Thinking\"}\n\n"
        "event: response.output_text.delta\ndata: {\"type\":\"response.output_text.delta\",\"delta\":\"Hello\"}\n\n"
        "event: response.output_text.delta\ndata: {\"type\":\"response.output_text.delta\",\"delta\":\" there\"}\n\n"
        "event: response.output_item.added\ndata: {\"type\":\"response.output_item.added\",\"output_index\":2,\"item\":{\"type\":\"function_call\",\"id\":\"fc_1\",\"call_id\":\"call_9\",\"name\":\"read\",\"arguments\":\"\"}}\n\n"
        "event: response.function_call_arguments.delta\ndata: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":2,\"delta\":\"{\\\"path\\\":\"}\n\n"
        "event: response.function_call_arguments.delta\ndata: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":2,\"delta\":\"\\\"/a\\\"}\"}\n\n"
        "event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":2,\"item\":{\"type\":\"function_call\",\"call_id\":\"call_9\",\"name\":\"read\",\"arguments\":\"{\\\"path\\\":\\\"/a\\\"}\"}}\n\n"
        "event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"usage\":{\"input_tokens\":120,\"output_tokens\":30,\"input_tokens_details\":{\"cached_tokens\":100},\"output_tokens_details\":{\"reasoning_tokens\":12}}}}\n\n";
    OneShotServer srv;
    CHECK(srv.start(sse));
    llm::ProviderConfig pc;
    pc.api = "openai-responses";
    pc.base_url = "http://127.0.0.1:" + std::to_string(srv.port) + "/v1";
    pc.api_key = "public";
    auto prov = llm::make_provider(pc);
    llm::Request req;
    req.model = "tinsel-free";
    req.system = "Be brief.";
    llm::Message u;
    u.role = llm::Role::User;
    u.text = "hi";
    req.messages.push_back(u);
    llm::Message a;
    a.role = llm::Role::Assistant;
    a.text = "Earlier answer";
    a.tool_calls.push_back({"call_1", "list", "{}"});
    req.messages.push_back(a);
    llm::Message t;
    t.role = llm::Role::Tool;
    t.tool_call_id = "call_1";
    t.text = "a.txt";
    req.messages.push_back(t);
    req.tools.push_back({"read", "Read a file", Json::parse_or("{\"type\":\"object\"}")});
    req.max_tokens = 1000;
    std::string streamed;
    int tool_starts = 0;
    llm::Callbacks cb;
    cb.on_text = [&](const std::string& d) { streamed += d; };
    cb.on_tool_start = [&](int, const std::string&, const std::string&) { tool_starts++; };
    llm::Result r = prov->chat(req, cb, nullptr);
    CHECK(r.ok());
    CHECK_EQ(r.text, std::string("Hello there"));
    CHECK_EQ(streamed, std::string("Hello there"));
    CHECK_EQ(r.reasoning, std::string("Thinking"));
    CHECK(r.tool_calls.size() == 1 && r.tool_calls[0].id == "call_9" && r.tool_calls[0].name == "read" &&
          r.tool_calls[0].arguments == "{\"path\":\"/a\"}");
    CHECK_EQ(tool_starts, 1);
    CHECK_EQ(r.finish_reason, std::string("tool_calls"));
    CHECK(r.usage.input == 120 && r.usage.output == 30 && r.usage.cache_read == 100 && r.usage.reasoning == 12);
    // The request: POST /v1/responses, the "public" key, instructions, items.
    CHECK(contains(srv.request, "POST /v1/responses "));
    CHECK(contains(srv.request, "Authorization: Bearer public"));
    size_t h = srv.request.find("\r\n\r\n");
    Json body = Json::parse_or(h == std::string::npos ? "" : srv.request.substr(h + 4));
    CHECK_EQ(body["instructions"].str(), std::string("Be brief."));
    CHECK(body["stream"].boolean() && !body["store"].boolean(true));
    CHECK_EQ(body["max_output_tokens"].integer(), (int64_t)1000);
    const Json& in = body["input"];
    CHECK(in.size() == 4);
    CHECK_EQ(in[0]["content"][0]["type"].str(), std::string("input_text"));
    CHECK_EQ(in[1]["role"].str(), std::string("assistant"));
    CHECK(in[2]["type"].str() == "function_call" && in[2]["call_id"].str() == "call_1");
    CHECK(in[3]["type"].str() == "function_call_output" && in[3]["output"].str() == "a.txt");
    CHECK(body["tools"][0]["name"].str() == "read" && body["tools"][0]["type"].str() == "function");
}

// A model server that answers each request with the next reply, and calls
// `hook` with the request's number before it answers.
struct ScriptedLlm {
    int fd = -1, port = 0;
    std::vector<std::string> replies, bodies;
    std::function<void(size_t)> hook;
    std::thread th;
    bool start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (int p = 47720; p < 47760 && !port; p++) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
        }
        if (!port || listen(fd, 4) != 0) return false;
        th = std::thread([this] {
            for (size_t k = 0; k < replies.size(); k++) {
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) return;
                std::string req;
                char buf[8192];
                size_t want = std::string::npos;
                while (req.size() < want) {
                    ssize_t n = recv(c, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, (size_t)n);
                    size_t h = req.find("\r\n\r\n");
                    if (h != std::string::npos && want == std::string::npos) {
                        size_t cl = to_lower(req).find("content-length:");
                        want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
                    }
                }
                size_t h = req.find("\r\n\r\n");
                std::string body = h == std::string::npos ? "" : req.substr(h + 4), reply;
                if (contains(body, "Write a title for a conversation")) {
                    // The session's title, asked in the background: not one of the steps.
                    reply = "data: {\"choices\":[{\"delta\":{\"content\":\"A title\"},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
                    k--;
                } else {
                    bodies.push_back(body);
                    if (hook) hook(k);
                    reply = replies[k];
                }
                std::string out = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\nContent-Length: " +
                                  std::to_string(reply.size()) + "\r\n\r\n" + reply;
                if (send(c, out.data(), out.size(), 0) < 0) {}
                close(c);
            }
        });
        return true;
    }
    ~ScriptedLlm() {
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
        if (th.joinable()) th.join();
        if (fd >= 0) close(fd);
    }
};

// The chat agent with a chat too big to read whole: it reads it lean,
// answers in it, undoes, redoes and copies it, and only adds to its files;
// OpenCodeNX then reads all of it, the agent's turn included, and folds the
// log into the file. A chat that doesn't open says why instead of "no such
// session".
TEST(engine_lean_chat) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm llm;
    llm.replies = {text_reply("Done on the console"), text_reply("Done on the console")};
    CHECK(llm.start());
    const std::string data = "/lean/data";
    vfs::remove_tree("/lean");
    vfs::mkdirs(data + "/sessions");
    vfs::write_file(data + "/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    SessionStore store;
    store.set_dir(data + "/sessions");
    SessionInfo s;
    s.id = "ses_big";
    s.title = "Big";
    s.title_generated = true;   // no title asked in the background, after the engine has gone
    s.model = "fake/m";
    s.cwd = "/lean";
    s.log_gen = 9;
    std::string out(20000, 'o');
    for (int i = 0; i < 30; i++) {
        MessageInfo u;
        u.id = "msg_" + std::to_string(100 + 2 * i);
        u.role = "user";
        Part t;
        t.type = "text";
        t.text = "step " + std::to_string(i);
        u.parts.push_back(t);
        s.messages.push_back(u);
        MessageInfo a = u;
        a.id = "msg_" + std::to_string(101 + 2 * i);
        a.role = "assistant";
        a.model = "fake/m";
        a.parts[0].text = "did " + std::to_string(i);
        Part p;
        p.type = "tool";
        p.tool = "read";
        p.call_id = "c" + std::to_string(i);
        p.state.status = "completed";
        p.state.output = out;
        a.parts.push_back(p);
        s.messages.push_back(a);
    }
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    vfs::write_file(data + "/sessions/ses_broken.json", "{\"id\":\"ses_broken\",\"messages\":[{\"id\":");
    std::string file_before;
    CHECK(vfs::read_file(data + "/sessions/ses_big.json", file_before));
    std::vector<std::string> notes;
    std::mutex nmu;
    {
        Engine e;
        e.set_lean_loading(4096, 256 * 1024);
        e.note = [&](const std::string& l) {
            std::lock_guard<std::mutex> g(nmu);
            notes.push_back(l);
        };
        e.init(data, "/lean");
        e.config().auto_approve = true;
        e.config().auto_compact = false;
        e.config().server_pairing = false;
        Server srv(e);
        int port = 0;
        for (int p = 47801; p < 47821 && !port; p++)
            if (srv.start(p, "")) port = p;
        CHECK(port != 0);
        // Short of memory as the first answer comes: the old messages are
        // squeezed in memory and the call made again.
        std::atomic<bool> short_once{true};
        e.subscribe([&](const Event& ev) {
            if (ev.type == "message.part.delta" && short_once.exchange(false)) throw std::bad_alloc();
        });
        PromptInput in;
        in.session_id = "ses_big";
        in.text = "carry on";
        std::string err;
        CHECK(e.prompt(in, &err));
        e.wait_idle("ses_big");
        SessionInfo si;
        CHECK(e.session_copy("ses_big", si));
        auto count = [](const SessionInfo& x) { return SessionStore::summary(x).message_count; };   // those left out of memory too
        CHECK(si.lean && count(si) == 62 && si.messages.back().plain_text() == "Done on the console");
        CHECK(si.messages.back().parts.size() == 1 && si.messages.back().error.empty());
        // What it sent the model: the old outputs cut short, with the note;
        // the second time, squeezed more.
        CHECK(llm.bodies.size() == 2 && contains(llm.bodies[0], "left out here to fit") && llm.bodies[0].size() < 200000);
        CHECK(llm.bodies.size() == 2 && llm.bodies[1].size() < llm.bodies[0].size() && contains(llm.bodies[1], "carry on"));
        CHECK(e.undo("ses_big", &err) && e.session_copy("ses_big", si) && count(si) == 60);
        CHECK(e.redo("ses_big", &err) && e.session_copy("ses_big", si) && count(si) == 62);
        // A copy has all of it, up to the message asked for.
        std::string copy = e.fork_session("ses_big", "msg_103");
        CHECK(!copy.empty());
        e.flush_saves();
        SessionInfo c;
        CHECK(store.load(copy, c) && c.id == copy && c.title == "Big (fork)" && c.messages.size() == 4);
        CHECK(c.messages.size() == 4 && c.messages[3].parts.size() == 2 && c.messages[3].parts[1].state.output == out);
        int status = 0;
        std::string body = http_call(port, "GET", "/session/ses_broken", "", "", &status);
        CHECK(status == 503 && contains(body, "didn't open") && contains(body, "open OpenCodeNX"));
        body = http_call(port, "GET", "/session/ses_none", "", "", &status);
        CHECK(status == 404);
        srv.stop();
        e.shutdown();
    }
    {
        std::lock_guard<std::mutex> g(nmu);
        bool lean_said = false, broken_said = false, squeezed_said = false;
        for (const auto& l : notes) {
            lean_said = lean_said || (contains(l, "chat ses_big opened") && contains(l, "read lean") && contains(l, "; heap "));
            broken_said = broken_said || contains(l, "chat ses_broken didn't open");
            squeezed_said = squeezed_said || (contains(l, "short of memory at model call 1: the chat takes ") && contains(l, "old messages squeezed"));
        }
        CHECK(lean_said && broken_said && squeezed_said);
    }
    // The file as it was; the log has the turn, and nothing cut short.
    std::string file_now, log;
    CHECK(vfs::read_file(data + "/sessions/ses_big.json", file_now) && file_now == file_before);
    CHECK(vfs::read_file(data + "/sessions/ses_big.log", log) && contains(log, "carry on") && contains(log, "Done on the console"));
    CHECK(!contains(log, "left out here"));
    // OpenCodeNX reads it all, the agent's turn at the end.
    SessionInfo whole;
    CHECK(store.load("ses_big", whole));
    CHECK(!whole.lean && whole.messages.size() == 62 && whole.messages[1].parts[1].state.output == out);
    CHECK(whole.messages[60].plain_text() == "carry on" && whole.messages[61].plain_text() == "Done on the console");
    // A log longer than the file is folded into it as OpenCodeNX opens it.
    std::string pad;
    for (int i = 0; i < 30; i++) pad += "{\"g\":9,\"m\":" + whole.messages[61].to_json().dump() + "}\n";
    pad += "{\"g\":9,\"m\":{\"id\":\"msg_x\",\"role\":\"user\",\"parts\":[{\"type\":\"text\",\"text\":\"" + std::string(700000, 'p') + "\"}]}}\n";
    CHECK(store.append("ses_big", pad, SessionStore::summary(whole)));
    {
        Engine app;
        app.init(data, "/lean");
        CHECK(app.has_session("ses_big"));
        app.flush_saves();
        app.shutdown();
    }
    CHECK(!vfs::exists(data + "/sessions/ses_big.log"));
    SessionInfo folded;
    CHECK(store.load("ses_big", folded) && folded.messages.size() == 63 && folded.messages.back().id == "msg_x");
    vfs::remove_tree("/lean");
}

// The chat agent never gives up on a chat for its length: one long turn
// whose tools read far more than its memory holds, memory running out as an
// answer comes, as a tool runs and between two steps, a file from before
// the log. The answer comes, the memory stays within the budget, and the
// files have every word.
TEST(engine_short_of_memory) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    auto read_call = [](int i) {
        return "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_" + std::to_string(i) +
               "\",\"function\":{\"name\":\"read\",\"arguments\":\"{\\\"filePath\\\":\\\"/som/f" + std::to_string(i) + ".txt\\\"}\"}}]}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    };
    const int kReads = 14;
    ScriptedLlm llm;
    for (int i = 0; i < kReads; i++) llm.replies.push_back(read_call(i));
    llm.replies.insert(llm.replies.begin() + 5, text_reply("lost on the way"));   // cut off: asked again
    llm.replies.push_back(text_reply("All read"));
    CHECK(llm.start());
    const std::string data = "/som/data";
    vfs::remove_tree("/som");
    vfs::mkdirs(data + "/sessions");
    vfs::write_file(data + "/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    auto mark = [](int i) { return "middle of file " + std::to_string(i) + "."; };
    for (int i = 0; i < kReads; i++) {
        std::string t;
        for (int l = 0; l < 600; l++) t += l == 300 ? mark(i) + "\n" : "line " + std::to_string(l) + " of a file that is read whole, padded\n";
        vfs::write_file("/som/f" + std::to_string(i) + ".txt", t);
    }
    // A chat written before the log, too long for the budget.
    SessionStore store;
    store.set_dir(data + "/sessions");
    SessionInfo s;
    s.id = "ses_old";
    s.title = "Old";
    s.title_generated = true;
    s.model = "fake/m";
    s.cwd = "/som";
    for (int i = 0; i < 40; i++) {
        MessageInfo m;
        m.id = "msg_" + std::to_string(100 + i);
        m.role = i % 2 ? "assistant" : "user";
        m.completed = 1;
        Part t;
        t.type = "text";
        t.text = "old " + std::to_string(i) + " " + std::string(5000, 'w');
        m.parts.push_back(t);
        s.messages.push_back(m);
    }
    CHECK(s.log_gen == 0 && store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    // Another chat, open in the overlay meanwhile.
    s.id = "ses_seen";
    s.log_gen = 5;
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    const size_t kBudget = 64 * 1024;
    size_t most = 0, seen_most = 0;
    std::vector<std::string> notes;
    {
        Engine e;
        e.set_lean_loading(4096, kBudget);
        e.note = [&](const std::string& l) { notes.push_back(l); };
        e.init(data, "/som");
        e.config().auto_approve = true;
        e.config().auto_compact = false;
        std::atomic<int> deltas{0}, tools{0}, steps{0};
        e.subscribe([&](const Event& ev) {
            if (ev.type == "message.part.delta" && ++deltas == 1) throw std::bad_alloc();   // "lost on the way"
            if (ev.type == "message.part.updated" && ev.properties["part"]["state"]["status"].str() == "running" && ++tools == 9) throw std::bad_alloc();
            if (ev.type == "message.updated" && ++steps == 24) throw std::bad_alloc();
        });
        llm.hook = [&](size_t) {
            e.with_session("ses_old", [&](const SessionInfo& si) { most = std::max(most, SessionStore::memory(si.messages)); });
            e.with_session("ses_seen", [&](const SessionInfo& si) { seen_most = std::max(seen_most, SessionStore::memory(si.messages)); });
        };
        PromptInput in;
        in.session_id = "ses_old";
        in.text = "read them all";
        std::string err;
        CHECK(e.prompt(in, &err));
        if (!err.empty()) printf("prompt: %s\n", err.c_str());
        e.wait_idle("ses_old");
        SessionInfo si;
        CHECK(e.session_copy("ses_old", si));
        CHECK(si.lean && si.messages.back().plain_text() == "All read" && si.messages.back().error.empty());
        for (const auto& m : si.messages)
            if (!m.error.empty()) printf("error in the chat: %s\n", m.error.c_str());
        CHECK(deltas >= 1 && tools >= 9 && steps >= 24);
        e.shutdown();
    }
    CHECK(most > 0 && most < kBudget * 2);   // the newest answers stay whole beside the budget
    size_t biggest = 0;
    for (const auto& b : llm.bodies) {
        biggest = std::max(biggest, b.size());
        CHECK(contains(b, "read them all"));
    }
    if (most >= kBudget * 2 || biggest > 400000) printf("most %zu, biggest body %zu\n", most, biggest);
    bool said = false;
    for (const auto& n : notes) said = said || (contains(n, "short of memory in ses_old") && contains(n, "going on") && contains(n, "1 other chat let go"));
    CHECK(said);
    CHECK(seen_most > 0 && seen_most <= kBudget / 2);
    // Everything is in the files.
    SessionInfo whole;
    CHECK(store.load("ses_old", whole) && !whole.lean && whole.log_gen > 0);
    for (int i = 0; i < 40; i++) CHECK(whole.message("msg_" + std::to_string(100 + i)) && whole.message("msg_" + std::to_string(100 + i))->parts[0].text.size() > 5000);
    int found = 0;
    for (const auto& m : whole.messages)
        for (const auto& p : m.parts)
            for (int i = 0; i < kReads; i++)
                if (p.type == "tool" && contains(p.state.output, mark(i)) && !contains(p.state.output, SessionStore::kLeftOut)) found++;
    // Two of the reads were cut off by the memory running out (one as it
    // ran, one before it did), and made way for the next.
    CHECK(found >= kReads - 2);
    if (found < kReads - 2) printf("found %d of %d\n", found, kReads);
    vfs::remove_tree("/som");
}

// A model that takes less than the chat, the summary included: what it's
// sent is halved until it fits, with the user's message always in it.
TEST(engine_model_takes_less) {
    const std::string over = "data: {\"error\":{\"message\":\"This model's maximum context length is 1000 tokens\",\"code\":\"context_length_exceeded\"}}\n\n";
    ScriptedLlm llm;
    for (int i = 0; i < 1 + 5 + 2; i++) llm.replies.push_back(over);   // the call, five tries at a summary, two halvings
    llm.replies.push_back("data: {\"choices\":[{\"delta\":{\"content\":\"Fits now\"}}]}\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n");
    CHECK(llm.start());
    const std::string data = "/less/data";
    vfs::remove_tree("/less");
    vfs::mkdirs(data + "/sessions");
    vfs::write_file(data + "/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    SessionStore store;
    store.set_dir(data + "/sessions");
    SessionInfo s;
    s.id = "ses_less";
    s.title = "Less";
    s.title_generated = true;
    s.model = "fake/m";
    s.cwd = "/less";
    s.log_gen = 3;
    for (int i = 0; i < 64; i++) {
        MessageInfo m;
        m.id = "msg_" + std::to_string(100 + i);
        m.role = i % 2 ? "assistant" : "user";
        m.completed = 1;
        Part t;
        t.type = "text";
        t.text = "said " + std::to_string(i) + ". " + std::string(2000, 'w');
        m.parts.push_back(t);
        s.messages.push_back(m);
    }
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));
    {
        Engine e;
        e.init(data, "/less");
        e.config().auto_approve = true;
        PromptInput in;
        in.session_id = "ses_less";
        in.text = "and now this";
        std::string err;
        CHECK(e.prompt(in, &err));
        e.wait_idle("ses_less");
        SessionInfo si;
        CHECK(e.session_copy("ses_less", si) && si.messages.back().plain_text() == "Fits now" && si.messages.back().error.empty());
        e.shutdown();
    }
    CHECK_EQ(llm.bodies.size(), (size_t)9);
    if (llm.bodies.size() == 9) {
        CHECK(llm.bodies[5].size() < llm.bodies[1].size() / 4);   // the summary's, shorter each time
        CHECK(llm.bodies[6].size() < llm.bodies[0].size() && llm.bodies[7].size() < llm.bodies[6].size() && llm.bodies[8].size() < llm.bodies[7].size());
        for (int i : {0, 6, 7, 8}) CHECK(contains(llm.bodies[(size_t)i], "and now this"));
        CHECK(!contains(llm.bodies[8], "said 0.") && contains(llm.bodies[8], "said 63."));
    }
    vfs::remove_tree("/less");
}

// A POST with a big body (a chat with screenshots) goes without "Expect:
// 100-continue", and a server that answers only "100 Continue" gives a
// network error the providers retry, not "HTTP 100".
// A turn whose thread throws (out of memory, in the chat agent) ends: the
// session is idle again with the reason in the chat, and the next prompt
// gets its answer. It used to stay busy for good ("Working", Stop doing
// nothing, the next prompts waiting behind it).
TEST(engine_turn_that_throws_ends) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm llm;
    llm.replies = {text_reply("one"), text_reply("two"), text_reply("Answered")};
    CHECK(llm.start());
    const std::string data = "/throw/data";
    vfs::remove_tree("/throw");
    vfs::mkdirs(data + "/sessions");
    vfs::write_file(data + "/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    std::vector<std::string> notes;
    std::mutex nmu;
    {
        Engine e;
        e.note = [&](const std::string& l) {
            std::lock_guard<std::mutex> g(nmu);
            notes.push_back(l);
        };
        e.init(data, "/throw");
        e.config().auto_approve = true;
        e.config().auto_compact = false;
        std::string id = e.create_session();
        std::atomic<int> mode{0};   // 1: out of memory, 2: another error, then nothing
        std::atomic<int> errors{0};
        e.subscribe([&](const Event& ev) {
            if (ev.type == "session.error" && ev.properties["sessionID"].str() == id) errors++;
            if (ev.type != "message.part.delta") return;
            int m = mode.exchange(0);
            if (m == 1) throw std::bad_alloc();
            if (m == 2) throw std::runtime_error("boom");
        });
        auto turn = [&](const std::string& text) {
            PromptInput in;
            in.session_id = id;
            in.text = text;
            std::string err;
            CHECK(e.prompt(in, &err));
            for (int i = 0; i < 500 && e.busy(id); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            CHECK(!e.busy(id));
            e.wait_idle(id);
            SessionInfo s;
            CHECK(e.session_copy(id, s));
            return s.messages.empty() ? MessageInfo() : s.messages.back();
        };
        mode = 1;
        MessageInfo m = turn("first");
        CHECK(m.role == "assistant" && m.completed > 0 && m.finish == "error");
        CHECK_EQ(m.error, std::string("Not enough memory for this turn: send a message to go on."));
        mode = 2;
        m = turn("second");
        CHECK_EQ(m.error, std::string("The turn stopped on an error: boom"));
        m = turn("third");
        CHECK(m.error.empty() && m.plain_text() == "Answered");
        CHECK_EQ(errors.load(), 2);
        e.shutdown();
    }
    std::lock_guard<std::mutex> g(nmu);
    std::string all;
    for (const auto& l : notes) all += l + "\n";
    CHECK(contains(all, "failed: out of memory (model call 1: reading its answer); heap ") &&
          contains(all, "failed: boom (model call 1: reading its answer)"));
    CHECK(contains(all, "model call 1 (fake/m, ") && contains(all, " KB sent after ") && contains(all, "answered in "));
    CHECK(contains(all, " ended after "));
    vfs::remove_tree("/throw");
}

// A model request's text: written at its exact size, and the OpenAI list
// of messages put in place one at a time reads as the whole list did.
TEST(llm_request_body_sized) {
    Json j = Json::object();
    j["a"] = "plain";
    j["b"] = std::string("quote \" back \\ nl \n tab \t ctl \x01 \x1f bell \b ff \f");
    j["c"] = "é ü 日本 🎉";
    j["d"] = std::string("bad \xff\xfe utf8");
    j["e"] = Json::array();
    j["e"].push_back(1);
    j["e"].push_back(-2.5);
    j["e"].push_back(1e300);
    j["e"].push_back(0.1);
    j["e"].push_back(nullptr);
    j["e"].push_back(true);
    j["e"].push_back(false);
    j["f"] = Json::object();
    j["g"] = Json::array();
    j["h"]["nested"]["k\"ey"] = 12345678901234.0;
    CHECK_EQ(j.dump_size(), j.dump().size());
    CHECK_EQ(Json().dump_size(), (size_t)4);

    ScriptedLlm llm;
    llm.replies = {"data: {\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"};
    CHECK(llm.start());
    llm::ProviderConfig pc;
    pc.id = "fake";
    pc.api = "openai-compatible";
    pc.base_url = "http://127.0.0.1:" + std::to_string(llm.port) + "/v1";
    auto p = llm::make_provider(pc);
    llm::Request req;
    req.model = "m";
    req.system = "You are \"here\".";
    for (int i = 0; i < 5; i++) {
        llm::Message u;
        u.role = llm::Role::User;
        u.text = "ask " + std::to_string(i) + " \x01oc:messages\x01";
        req.messages.push_back(u);
        llm::Message a;
        a.role = llm::Role::Assistant;
        a.text = "answer " + std::to_string(i);
        req.messages.push_back(a);
    }
    llm::ToolSpec t;
    t.name = "read";
    t.description = "Reads";
    t.parameters = Json::object().set("type", "object");
    req.tools.push_back(t);
    llm::Callbacks cb;
    llm::Result r = p->chat(req, cb, nullptr);
    CHECK(r.ok() && r.text == "ok");
    CHECK_EQ(llm.bodies.size(), (size_t)1);
    Json b;
    CHECK(Json::parse(llm.bodies[0], b, nullptr, false));
    std::vector<std::string> keys;
    for (const auto& m : b.items()) keys.push_back(m.first);
    CHECK(keys.size() >= 4 && keys[0] == "model" && keys[1] == "messages" && keys[2] == "stream");
    CHECK_EQ(b["messages"].size(), (size_t)11);
    CHECK(b["messages"][0]["role"].str() == "system" && b["messages"][0]["content"].str() == "You are \"here\".");
    CHECK(b["messages"][1]["content"].str() == "ask 0 \x01oc:messages\x01" && b["messages"][10]["content"].str() == "answer 4");
    CHECK(b["tools"][0]["function"]["name"].str() == "read");
    // The Responses API's input items, the same way.
    ScriptedLlm rl;
    rl.replies = {"data: {\"type\":\"response.output_text.delta\",\"delta\":\"ok\"}\n\n"
                  "data: {\"type\":\"response.completed\",\"response\":{}}\n\n"};
    CHECK(rl.start());
    pc.api = "openai-responses";
    pc.base_url = "http://127.0.0.1:" + std::to_string(rl.port) + "/v1";
    llm::ToolCall tc;
    tc.id = "call_1";
    tc.name = "read";
    tc.arguments = "{\"filePath\":\"a\"}";
    req.messages[9].tool_calls.push_back(tc);
    llm::Message out;
    out.role = llm::Role::Tool;
    out.tool_call_id = "call_1";
    out.text = "file text";
    req.messages.push_back(out);
    r = llm::make_provider(pc)->chat(req, cb, nullptr);
    CHECK_EQ(rl.bodies.size(), (size_t)1);
    CHECK(Json::parse(rl.bodies[0], b, nullptr, false));
    keys.clear();
    for (const auto& m : b.items()) keys.push_back(m.first);
    CHECK(keys.size() >= 4 && keys[0] == "model" && keys[1] == "instructions" && keys[2] == "input" && keys[3] == "stream");
    CHECK_EQ(b["input"].size(), (size_t)12);
    CHECK(b["input"][0]["content"][0]["text"].str() == "ask 0 \x01oc:messages\x01");
    CHECK(b["input"][10]["type"].str() == "function_call" && b["input"][10]["call_id"].str() == "call_1");
    CHECK(b["input"][11]["type"].str() == "function_call_output" && b["input"][11]["output"].str() == "file text");
}

TEST(http_no_expect_100) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), port = 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47780; p < 47800 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 4) == 0);
    std::string heads;
    size_t got = 0;
    std::thread th([&] {
        for (int k = 0; k < 2; k++) {
            int c = accept(fd, nullptr, nullptr);
            if (c < 0) return;
            std::string req;
            char buf[65536];
            size_t want = std::string::npos;
            while (req.size() < want) {
                ssize_t n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                req.append(buf, (size_t)n);
                size_t h = req.find("\r\n\r\n");
                if (h != std::string::npos && want == std::string::npos) {
                    if (k == 1) break;   // the second: headers only, then 100 and gone
                    size_t cl = to_lower(req).find("content-length:");
                    want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
                }
            }
            std::string out;
            if (k == 0) {
                heads = to_lower(req.substr(0, req.find("\r\n\r\n")));
                got = req.size() - req.find("\r\n\r\n") - 4;
                out = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
            } else {
                out = "HTTP/1.1 100 Continue\r\n\r\n";
            }
            if (send(c, out.data(), out.size(), 0) < 0) {}
            close(c);
        }
    });
    http::Request req;
    req.url = "http://127.0.0.1:" + std::to_string(port) + "/v1/chat";
    req.method = "POST";
    req.body.assign(2 << 20, 'x');
    req.timeout_sec = 20;
    http::Response r = http::perform(req);
    CHECK(r.ok());
    CHECK_EQ(r.body, std::string("ok"));
    CHECK(!contains(heads, "expect"));
    CHECK_EQ(got, (size_t)(2 << 20));
    req.body = "{}";
    r = http::perform(req);
    CHECK(!r.ok());
    CHECK_EQ(r.status, 0L);
    CHECK(contains(r.error, "100 Continue"));
    shutdown(fd, SHUT_RDWR);
    th.join();
    close(fd);
}

// A body written while it goes (a long chat's model request, never whole in
// memory): its pieces arrive as one body of its size, written again from the
// start after a redirect; written short, spaces make up the size; written
// long, the request stops with the reason; what a piece throws (out of
// memory) comes out of perform.
TEST(http_body_written_while_it_goes) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), port = 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    for (int p = 47660; p < 47690 && !port; p++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
    }
    CHECK(port && listen(fd, 8) == 0);
    std::vector<std::string> bodies, paths;
    std::mutex mu;
    std::thread th([&] {
        while (true) {
            int c = accept(fd, nullptr, nullptr);
            if (c < 0) return;
            std::string req;
            char buf[65536];
            size_t want = std::string::npos;
            while (req.size() < want) {
                ssize_t n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                req.append(buf, (size_t)n);
                size_t h = req.find("\r\n\r\n");
                if (h != std::string::npos && want == std::string::npos) {
                    size_t cl = to_lower(req).find("content-length:");
                    want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
                }
            }
            size_t h = req.find("\r\n\r\n");
            std::string path = req.substr(req.find(' ') + 1, req.find(' ', req.find(' ') + 1) - req.find(' ') - 1);
            {
                std::lock_guard<std::mutex> g(mu);
                paths.push_back(path);
                bodies.push_back(h == std::string::npos ? "" : req.substr(h + 4));
            }
            std::string out = path == "/moved" ? "HTTP/1.1 307 Temporary Redirect\r\nLocation: /here\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                                               : "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
            if (send(c, out.data(), out.size(), MSG_NOSIGNAL) < 0) {}
            close(c);
        }
    });
    std::string big(70000, 'b');
    std::vector<std::string> pieces = {"{\"a\":[", "1,", big.substr(0, 30000), big.substr(30000), "]}"};
    size_t total = 0;
    for (const auto& p : pieces) total += p.size();
    auto request = [&](const std::string& path, size_t size) {
        http::Request req;
        req.url = "http://127.0.0.1:" + std::to_string(port) + path;
        req.method = "POST";
        req.timeout_sec = 20;
        req.body_size = size;
        req.body_piece = [&](size_t i, std::string& out) {
            if (i >= pieces.size()) return false;
            out += pieces[i];
            return true;
        };
        return http::perform(req);
    };
    std::string whole;
    for (const auto& p : pieces) whole += p;
    http::Response r = request("/here", total);
    CHECK(r.ok() && r.body == "ok");
    r = request("/moved", total);   // POSTed again where it points, from the start
    CHECK(r.ok() && r.body == "ok");
    r = request("/short", total + 5);
    CHECK(r.ok());
    {
        std::lock_guard<std::mutex> g(mu);
        CHECK_EQ(paths.size(), (size_t)4);
        CHECK(bodies.size() == 4 && bodies[0] == whole && bodies[1] == whole && bodies[2] == whole);
        CHECK(paths.size() == 4 && paths[1] == "/moved" && paths[2] == "/here");
        CHECK(bodies.size() == 4 && bodies[3] == whole + "     ");
    }
    r = request("/long", total - 3);
    CHECK(!r.ok() && contains(r.error, "longer than its size"));
    http::Request req;
    req.url = "http://127.0.0.1:" + std::to_string(port) + "/throws";
    req.method = "POST";
    req.timeout_sec = 20;
    req.body_size = 100;
    req.body_piece = [](size_t i, std::string& out) -> bool {
        if (i) throw std::bad_alloc();
        out = "{";
        return true;
    };
    bool threw = false;
    try {
        http::perform(req);
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    CHECK(threw);
    shutdown(fd, SHUT_RDWR);
    th.join();
    close(fd);
}

// A prompt sent while the agent works: "queue" runs it after the turn,
// "steer" adds it between two steps, so the next call sees it.
TEST(engine_followup_queue_and_steer) {
    const std::string tool_reply =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"read\","
        "\"arguments\":\"{\\\"filePath\\\":\\\"/fup/a.txt\\\"}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    for (std::string mode : {"queue", "steer"}) {
        ScriptedLlm srv;
        srv.replies = {tool_reply, text_reply("first done"), text_reply("second done")};
        if (mode == "steer") srv.replies.pop_back();
        CHECK(srv.start());
        vfs::mkdirs("/fup/data");
        vfs::write_file("/fup/a.txt", "hello\n");
        vfs::write_file("/fup/data/opencodenx.json",
                        "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                            std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
        Engine e;
        e.init("/fup/data", "/fup");
        e.config().followup = mode;
        e.config().language = mode == "steer" ? "French" : "";   // and the language picked in the settings
        e.config().auto_approve = true;
        e.config().auto_compact = false;
        std::string sid = e.create_session();
        e.set_session_cwd(sid, "/fup");
        CHECK(e.set_session_model(sid, "fake/m"));
        // The follow-up arrives while the first call is answered.
        srv.hook = [&](size_t k) {
            if (k != 0) return;
            PromptInput f;
            f.session_id = sid;
            f.text = "and then the other one";
            e.prompt(f);
        };
        PromptInput in;
        in.session_id = sid;
        in.text = "read a.txt";
        std::string err;
        CHECK(e.prompt(in, &err));
        e.wait_idle(sid);
        std::string roles;
        SessionInfo si;
        e.session_copy(sid, si);
        for (const auto& m : si.messages) roles += m.role[0];
        if (mode == "queue") {
            CHECK_EQ(srv.bodies.size(), (size_t)3);
            CHECK_EQ(roles, std::string("uaaua"));   // each step is a message
            CHECK(srv.bodies.size() == 3 && !contains(srv.bodies[1], "the other one") && contains(srv.bodies[2], "the other one"));
            CHECK(!contains(srv.bodies[0], "# Language"));
        } else {
            CHECK_EQ(srv.bodies.size(), (size_t)2);
            CHECK_EQ(roles, std::string("uaua"));
            CHECK(srv.bodies.size() == 2 && contains(srv.bodies[1], "the other one") && contains(srv.bodies[1], "hello"));
            CHECK(contains(srv.bodies[0], "Always answer the user in French"));
        }
        vfs::remove_tree("/fup");
    }
}

// A tool call the model wrote as text (DeepSeek's DSML, its older special
// tokens, <tool_call>): taken out of the answer and run.
TEST(leaked_tool_calls) {
    std::vector<llm::ToolSpec> tools(2);
    tools[0].name = "shell";
    tools[0].parameters = Json::object();
    tools[0].parameters["properties"]["command"]["type"] = "string";
    tools[0].parameters["properties"]["timeout"]["type"] = "number";
    tools[1].name = "read";
    const std::string B = "\xEF\xBD\x9C";   // ｜
    // As in the screenshot: a shell call after some text.
    std::string t = "Searching the log.\n\n<" + B + "DSML" + B + "function_calls>\n<" + B + "DSML" + B + "invoke name=\"shell\">\n<" + B +
                    "DSML" + B + "parameter name=\"command\" string=\"true\">grep -i '4097|web\\.log' \"$T\" | head -12</" + B + "DSML" + B +
                    "parameter>\n<" + B + "DSML" + B + "parameter name=\"timeout\" string=\"false\">30</" + B + "DSML" + B + "parameter>\n</" +
                    B + "DSML" + B + "invoke>\n</" + B + "DSML" + B + "function_calls>";
    std::vector<llm::ToolCall> calls;
    std::string text = t;
    CHECK(llm::extract_leaked_calls(text, calls, tools));
    CHECK_EQ(text, std::string("Searching the log."));
    CHECK_EQ(calls.size(), (size_t)1);
    Json a;
    CHECK(calls.size() == 1 && calls[0].name == "shell" && Json::parse(calls[0].arguments, a));
    CHECK_EQ(a["command"].str(), std::string("grep -i '4097|web\\.log' \"$T\" | head -12"));
    CHECK(a["timeout"].is_number() && a["timeout"].integer() == 30);
    // ASCII bars, two calls, no string attribute (the schema decides).
    text = "<|DSML|function_calls><|DSML|invoke name=\"shell\"><|DSML|parameter name=\"command\">42</|DSML|parameter></|DSML|invoke>"
           "<|DSML|invoke name=\"read\"><|DSML|parameter name=\"limit\">5</|DSML|parameter></|DSML|invoke></|DSML|function_calls>";
    calls.clear();
    CHECK(llm::extract_leaked_calls(text, calls, tools));
    CHECK(text.empty());
    CHECK(calls.size() == 2 && Json::parse(calls[0].arguments, a) && a["command"].is_string() && a["command"].str() == "42");
    CHECK(calls.size() == 2 && calls[1].name == "read" && Json::parse(calls[1].arguments, a) && a["limit"].integer() == 5);
    // DeepSeek V4's form, as in a later screenshot: two bars on each side
    // (any symbol, spaced or not), "calls", and string="true" on every
    // parameter; and bars that are other symbols (│, ∣, ︱).
    for (const std::string& bar : std::vector<std::string>{B + B, "| |", " " + B + " " + B + " ", std::string("\xE2\x94\x82"), std::string("\xE2\x88\xA3\xE2\x88\xA3"),
                                   std::string("\xEF\xB8\xB1")}) {
        auto tg = [&](const std::string& name) { return "<" + bar + "DSML" + bar + name; };
        auto cl = [&](const std::string& name) { return "</" + bar + "DSML" + bar + name + ">"; };
        std::string v4 = tg("calls>") + "\n" + tg("invoke name=\"shell\">") + "\n" + tg("parameter name=\"command\" string=\"true\">") +
                         "cd /tmp && curl -s \"https://x/am_types.h\" -o a.h; grep -n -A45 \"enum class AppletId\" a.h | head -60" + cl("parameter") + "\n" +
                         tg("parameter name=\"description\" string=\"true\">") + "Read the mapping" + cl("parameter") + "\n" + cl("invoke") + "\n" + cl("calls");
        text = v4;
        calls.clear();
        CHECK(llm::extract_leaked_calls(text, calls, tools));
        CHECK(text.empty());
        CHECK(calls.size() == 1 && Json::parse(calls[0].arguments, a) && a["description"].str() == "Read the mapping");
        CHECK(calls.size() == 1 && a["command"].str().find("| head -60") != std::string::npos);
        for (size_t step : {1u, 2u, 5u}) {
            llm::LeakFilter f;
            std::string shown;
            for (size_t i = 0; i < v4.size(); i += step) shown += f.feed(v4.substr(i, step));
            CHECK_EQ(shown, std::string());
            CHECK(f.saw_markup());
        }
    }
    // DeepSeek's older tokens, both shapes.
    const std::string L = "\xE2\x96\x81";   // ▁
    auto tok = [&](const std::string& w) {
        std::string o = "<" + B;
        for (char c : w) o += c == '_' ? L : std::string(1, c);
        return o + B + ">";
    };
    text = "ok " + tok("tool_calls_begin") + tok("tool_call_begin") + "shell" + tok("tool_sep") + "{\"command\":\"ls\"}" + tok("tool_call_end") +
           tok("tool_call_begin") + "function" + tok("tool_sep") + "read\n```json\n{\"filePath\":\"a\"}\n```" + tok("tool_call_end") +
           tok("tool_calls_end");
    calls.clear();
    CHECK(llm::extract_leaked_calls(text, calls, tools));
    CHECK_EQ(text, std::string("ok"));
    CHECK(calls.size() == 2 && calls[0].name == "shell" && calls[0].arguments == "{\"command\":\"ls\"}");
    CHECK(calls.size() == 2 && calls[1].name == "read" && calls[1].arguments == "{\"filePath\":\"a\"}");
    // <tool_call>{...}</tool_call>
    text = "<tool_call>\n{\"name\": \"shell\", \"arguments\": {\"command\": \"pwd\"}}\n</tool_call>";
    calls.clear();
    CHECK(llm::extract_leaked_calls(text, calls, tools));
    CHECK(calls.size() == 1 && Json::parse(calls[0].arguments, a) && a["command"].str() == "pwd");
    // Not calls: a tool it doesn't have, a call cut off, markup only talked about.
    text = "<" + B + "DSML" + B + "invoke name=\"rm_everything\"></" + B + "DSML" + B + "invoke>";
    calls.clear();
    CHECK(!llm::extract_leaked_calls(text, calls, tools));
    text = t.substr(0, t.size() - 60);
    CHECK(!llm::extract_leaked_calls(text, calls, tools));
    text = "In HTML, a < b and <div> are fine.";
    CHECK(!llm::extract_leaked_calls(text, calls, tools));
    // Streaming: the markup never shows, and text with '<' in it all does.
    for (const std::string& whole : {t, std::string("a < b, <div>x</div> and <|tool"), std::string("end <")}) {
        for (size_t step : {1u, 3u, 7u}) {
            llm::LeakFilter f;
            std::string shown;
            for (size_t i = 0; i < whole.size(); i += step) shown += f.feed(whole.substr(i, step));
            if (whole == t) {
                CHECK_EQ(shown, std::string("Searching the log.\n\n"));
                CHECK(f.saw_markup());
            } else {
                CHECK(!f.saw_markup());
                shown += f.flush();
                CHECK_EQ(shown, whole);
            }
        }
    }
}

// A whole turn: DeepSeek streams a DSML call as text; the read runs and the
// answer goes on, and the markup never reaches the screen.
// "compaction": {"buffer": "50%"}: the chat is summed up when half the
// model's window is used, well before what the model's own limits ask.
TEST(engine_compaction_buffer) {
    auto say = [](const std::string& t, int used) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}],\"usage\":{\"prompt_tokens\":" + std::to_string(used) +
               ",\"completion_tokens\":10}}\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    for (const char* buffer : {"", "\"50%\"", "40000", "2000000"}) {
        ScriptedLlm llm;
        llm.replies = {say("First.", 60000), say("A summary of it.", 100), say("More.", 100)};
        CHECK(llm.start());
        vfs::remove_tree("/cbuf");
        vfs::mkdirs("/cbuf/data");
        vfs::write_file("/cbuf/data/opencodenx.json",
                        "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" + std::to_string(llm.port) +
                            "/v1\"}, \"models\": {\"m\": {\"limit\": {\"context\": 100000, \"output\": 1000}}}}}, \"model\": \"fake/m\"" +
                            (*buffer ? ", \"compaction\": {\"buffer\": " + std::string(buffer) + "}" : "") + "}");
        Engine e;
        e.init("/cbuf/data", "/");
        std::string sid = e.create_session(), err;
        PromptInput in;
        in.session_id = sid;
        in.text = "hello";
        CHECK(e.prompt(in, &err));
        e.wait_idle(sid);
        in.text = "and then?";   // summed up before the next answer
        CHECK(e.prompt(in, &err));
        e.wait_idle(sid);
        bool summed = false;
        e.with_session(sid, [&](const SessionInfo& s) {
            for (const auto& m : s.messages) summed |= m.summary;
        });
        // 60,010 of 100,000: over with half kept free, and with 40,000 tokens.
        CHECK_EQ(summed, std::string(buffer) == "\"50%\"" || std::string(buffer) == "40000");
    }
}

TEST(engine_runs_leaked_tool_calls) {
    const std::string B = "\xEF\xBD\x9C";
    std::string content = "Let me look.\n\n<" + B + "DSML" + B + "function_calls>\n<" + B + "DSML" + B + "invoke name=\"read\">\n<" + B + "DSML" + B +
                          "parameter name=\"filePath\" string=\"true\">/lkc/a.txt</" + B + "DSML" + B + "parameter>\n</" + B + "DSML" + B +
                          "invoke>\n</" + B + "DSML" + B + "function_calls>";
    // Streamed a few characters at a time, as tokens come.
    std::string first;
    for (size_t i = 0; i < content.size();) {
        size_t j = i, n = 0;
        while (j < content.size() && n < 4) {
            j++;
            while (j < content.size() && ((unsigned char)content[j] & 0xC0) == 0x80) j++;
            n++;
        }
        first += "data: {\"choices\":[{\"delta\":{\"content\":" + Json(content.substr(i, j - i)).dump() + "}}]}\n\n";
        i = j;
    }
    first += "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    ScriptedLlm srv;
    srv.replies = {first,
                   "data: {\"choices\":[{\"delta\":{\"content\":\"It says hello.\"}}]}\n\n"
                   "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"};
    CHECK(srv.start());
    vfs::mkdirs("/lkc/data");
    vfs::write_file("/lkc/a.txt", "hello\n");
    vfs::write_file("/lkc/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/lkc/data", "/lkc");
    e.config().auto_approve = true;
    e.config().auto_compact = false;
    std::string sid = e.create_session();
    e.set_session_cwd(sid, "/lkc");
    CHECK(e.set_session_model(sid, "fake/m"));
    std::mutex mu;
    std::string deltas;
    int sub = e.subscribe([&](const Event& ev) {
        if (ev.type != "message.part.delta") return;
        std::lock_guard<std::mutex> g(mu);
        deltas += ev.properties["delta"].str();
    });
    PromptInput in;
    in.session_id = sid;
    in.text = "read a.txt";
    std::string err;
    CHECK(e.prompt(in, &err));
    e.wait_idle(sid);
    e.unsubscribe(sub);
    SessionInfo si;
    e.session_copy(sid, si);
    std::string roles, texts, tools;
    for (const auto& m : si.messages) {
        roles += m.role[0];
        for (const auto& p : m.parts) {
            if (p.type == "text") texts += p.text + "|";
            if (p.type == "tool") tools += p.tool + ":" + p.state.status + "|";
        }
    }
    CHECK_EQ(roles, std::string("uaa"));
    CHECK_EQ(tools, std::string("read:completed|"));
    CHECK_EQ(texts, std::string("read a.txt|Let me look.|It says hello.|"));
    CHECK(!contains(deltas, "DSML"));
    CHECK(srv.bodies.size() == 2 && contains(srv.bodies[1], "hello") && contains(srv.bodies[1], "tool_calls"));
    vfs::remove_tree("/lkc");
}

// /stats: each session's answers per day, kept so that only a session that
// changed is read again; what a fork copied counts once.
TEST(session_stats) {
    const int64_t day = 86400000, noon = 1767268800000;   // 2026-01-01 12:00 UTC
    CHECK_EQ(SessionStore::local_day(noon + 40 * day) - SessionStore::local_day(noon), 40);
    SessionStore st;
    st.set_dir("/stt/sessions");
    auto session = [&](const std::string& id, int64_t created, std::vector<int> days) {
        SessionInfo s;
        s.id = id;
        s.created = created;
        for (int d : days) {
            MessageInfo m;
            m.id = "msg_" + id + std::to_string(s.messages.size());
            m.role = "assistant";
            m.created = noon + d * day;
            m.tokens.input = 1000;
            m.tokens.output = 10;
            m.cost = 0.5;
            s.updated = m.created;
            s.messages.push_back(m);
            m.id += "u";
            m.role = "user";
            s.messages.push_back(m);
        }
        CHECK(st.save(s));
        return s;
    };
    session("ses_a", noon - day, {0, 1, 1, 2, 9});
    session("ses_fork", noon + 9 * day, {0, 1, 1, 2, 9, 10});
    session("ses_old", noon - 90 * day, {-90});
    SessionStore::Stats r = st.stats(noon - 3600000);
    CHECK_EQ(r.sessions, 2);
    CHECK_EQ(r.active_days, 5);
    CHECK_EQ(r.streak, 3);
    CHECK_EQ(r.tokens, (int64_t)(7 * 1010));
    CHECK(r.cost > 3.49 && r.cost < 3.51);
    CHECK_EQ(r.days[SessionStore::local_day(noon + day)], 2);
    CHECK(vfs::exists("/stt/sessions/sessions.stats"));
    r = st.stats(noon + 5 * day);   // from what was kept
    CHECK_EQ(r.active_days, 2);
    session("ses_a", noon - day, {0, 1, 1, 2, 3, 4, 5, 9});
    r = st.stats(noon - 3600000);
    CHECK_EQ(r.streak, 6);
    CHECK_EQ(st.list().size(), (size_t)3);
    vfs::remove_tree("/stt");
}

// /btw answers from the session's messages without adding to them, and a
// fork from a message of yours ends before it.
TEST(engine_aside_and_fork_before) {
    auto reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":" + Json(t).dump() + "}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm srv;
    srv.replies = {reply("It is 16 bytes."), reply("Written."), reply("Longer, by *0x10*."), reply("")};
    CHECK(srv.start());
    vfs::mkdirs("/asd/data/skills/saves");
    vfs::write_file("/asd/data/skills/saves/SKILL.md", "---\nname: saves\ndescription: Converts saves.\n---\nKeep a backup first.\n");
    vfs::write_file("/asd/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/asd/data", "/asd");
    e.config().auto_compact = false;
    std::string sid = e.create_session(), err;
    e.set_session_cwd(sid, "/asd");
    CHECK(e.set_session_model(sid, "fake/m"));
    for (const char* text : {"how long is the header?", "write the converter with @saves"}) {
        PromptInput in;
        in.session_id = sid;
        in.text = text;
        CHECK(e.prompt(in, &err));
        e.wait_idle(sid);
    }
    SessionInfo before, after;
    e.session_copy(sid, before);
    CHECK_EQ(before.messages.size(), (size_t)4);
    // A skill named with @ is loaded with the prompt.
    CHECK(srv.bodies.size() == 2 && contains(srv.bodies[1], "Keep a backup first.") && !contains(srv.bodies[0], "Keep a backup first."));

    std::string answer;
    CHECK(e.aside(sid, "Longer or shorter on the Switch?", answer, &err));
    CHECK_EQ(answer, std::string("Longer, by *0x10*."));
    e.session_copy(sid, after);
    CHECK_EQ(after.messages.size(), (size_t)4);
    CHECK(srv.bodies.size() == 3 && contains(srv.bodies[2], "It is 16 bytes.") && contains(srv.bodies[2], "Longer or shorter on the Switch?"));
    CHECK(!e.aside(sid, "And now?", answer, &err) && !err.empty());
    CHECK(!e.aside("ses_none", "And now?", answer, &err));

    std::string second = e.fork_before(sid, before.messages[2].id), first = e.fork_before(sid, before.messages[0].id);
    SessionInfo f;
    CHECK(e.session_copy(second, f));
    CHECK_EQ(f.messages.size(), (size_t)2);
    CHECK_EQ(f.model, std::string("fake/m"));
    CHECK(e.session_copy(first, f));
    CHECK_EQ(f.messages.size(), (size_t)0);
    CHECK_EQ(f.model, std::string("fake/m"));
    CHECK_EQ(f.cwd, std::string("/asd"));
    CHECK(e.fork_before(sid, "msg_none").empty());
    vfs::remove_tree("/asd");
}

// Markup the parser can't read (here cut off before its end): the turn
// goes on with a note asking the model to call the tool properly, instead
// of ending on the markup.
TEST(engine_nudges_unreadable_tool_markup) {
    auto reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":" + Json(t).dump() + "}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    const std::string V = "\xE2\x94\x82";   // │
    ScriptedLlm srv;
    srv.replies = {reply("<" + V + "DSML" + V + "calls>\n<" + V + "DSML" + V + "invoke name=\"shell\">\n<" + V + "DSML" + V +
                         "parameter name=\"command\" string=\"true\">ls"),
                   reply("Done.")};
    CHECK(srv.start());
    vfs::mkdirs("/lkn/data");
    vfs::write_file("/lkn/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/lkn/data", "/lkn");
    e.config().auto_approve = true;
    e.config().auto_compact = false;
    std::string sid = e.create_session();
    e.set_session_cwd(sid, "/lkn");
    CHECK(e.set_session_model(sid, "fake/m"));
    PromptInput in;
    in.session_id = sid;
    in.text = "list the files";
    std::string err;
    CHECK(e.prompt(in, &err));
    e.wait_idle(sid);
    CHECK_EQ(srv.bodies.size(), (size_t)2);
    CHECK(srv.bodies.size() == 2 && contains(srv.bodies[1], "tool-calling interface"));
    SessionInfo si;
    e.session_copy(sid, si);
    CHECK(!si.messages.empty() && si.messages.back().role == "assistant");
    CHECK(!si.messages.empty() && !si.messages.back().parts.empty() && si.messages.back().parts.back().text == "Done.");
    vfs::remove_tree("/lkn");
}

// The queue behind a running turn, as the WebUI and the console show it:
// ids, order, removing one (undo), Stop parking the rest, Send resuming them,
// and the "session.queue" events.
TEST(engine_queue_park_and_send) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm srv;
    srv.replies = {text_reply("one"), text_reply("three"), text_reply("four"), text_reply("five")};
    CHECK(srv.start());
    vfs::mkdirs("/qpk/data");
    vfs::write_file("/qpk/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/qpk/data", "/qpk");
    e.config().auto_compact = false;
    std::string sid = e.create_session();
    CHECK(e.set_session_model(sid, "fake/m"));
    std::mutex mu;
    std::vector<size_t> sizes;   // the queue's length in each event
    int sub = e.subscribe([&](const Event& ev) {
        if (ev.type != "session.queue") return;
        std::lock_guard<std::mutex> g(mu);
        sizes.push_back(ev.properties["items"].size());
    });
    auto ask = [&](const std::string& t) {
        PromptInput p;
        p.session_id = sid;
        p.text = t;
        e.prompt(p);
    };
    std::vector<PromptInput> seen;
    std::string removed;
    // While the first call is answered: three more wait; the order is
    // changed, one is taken back, and Stop parks the other two.
    srv.hook = [&](size_t k) {
        if (k != 0) return;
        ask("two");
        ask("three");
        ask("four");
        seen = e.queued(sid);
        std::vector<std::string> ids = {seen[2].queue_id, seen[0].queue_id};
        e.queue_order(sid, ids);
        PromptInput back;
        if (e.queue_remove(sid, seen[0].queue_id, &back)) removed = back.text;
        e.abort(sid);
    };
    ask("one");
    e.wait_idle(sid);
    CHECK_EQ(seen.size(), (size_t)3);
    CHECK(seen.size() == 3 && !seen[0].queue_id.empty() && seen[0].queue_id != seen[1].queue_id && seen[0].text == "two");
    CHECK_EQ(removed, std::string("two"));
    std::vector<PromptInput> parked = e.queued(sid);
    CHECK_EQ(parked.size(), (size_t)2);
    // Reordered: "four" first; both parked by Stop, nothing ran after it.
    CHECK(parked.size() == 2 && parked[0].text == "four" && parked[1].text == "three" && parked[0].parked && parked[1].parked);
    CHECK_EQ(srv.bodies.size(), (size_t)1);
    // A new prompt while they're parked runs at once, ahead of them.
    ask("five");
    e.wait_idle(sid);
    CHECK_EQ(e.queued(sid).size(), (size_t)2);
    // Send on "three": the queue runs again, "three" first, then "four".
    CHECK(e.queue_send(sid, parked[1].queue_id));
    e.wait_idle(sid);
    CHECK(e.queued(sid).empty());
    std::string users;
    SessionInfo si;
    e.session_copy(sid, si);
    for (const auto& m : si.messages)
        if (m.role == "user") users += m.plain_text() + ",";
    CHECK_EQ(users, std::string("one,five,three,four,"));
    CHECK(!e.queue_send(sid, parked[1].queue_id));   // already ran
    {
        std::lock_guard<std::mutex> g(mu);
        CHECK(!sizes.empty() && sizes.back() == 0);
    }
    e.unsubscribe(sub);
    vfs::remove_tree("/qpk");
}

// A turn cut off by OpenCodeNX closing carries on in whoever runs next (the
// chat agent, or the app opening again): save_resume() notes the sessions
// at work, resume_saved() tells them to carry on, once.
TEST(engine_resume_cut_off_turns) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm srv;
    srv.replies = {text_reply("working"), text_reply("carried on")};
    CHECK(srv.start());
    vfs::remove_tree("/rsm");
    vfs::mkdirs("/rsm/data");
    auto use = [](const ScriptedLlm& s) {
        vfs::write_file("/rsm/data/opencodenx.json",
                        "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                            std::to_string(s.port) + "/v1\"}, \"models\": {\"m\": {}}}}, \"model\": \"fake/m\"}");
    };
    use(srv);
    std::string sid;
    bool saved = false;
    {
        Engine e;
        e.init("/rsm/data", "/rsm");
        e.config().auto_compact = false;
        sid = e.create_session();
        CHECK(e.set_session_model(sid, "fake/m"));
        CHECK(!e.save_resume());   // nothing at work
        srv.hook = [&](size_t k) {
            if (k == 0) saved = e.save_resume();   // closing while the model answers
        };
        PromptInput p;
        p.session_id = sid;
        p.text = "do the task";
        e.prompt(p);
        e.wait_idle(sid);
        e.shutdown();
    }
    CHECK(saved);
    std::string text;
    CHECK(vfs::read_file("/rsm/data/resume.json", text));
    CHECK(contains(text, sid));
    {
        Engine e;
        e.init("/rsm/data", "/rsm");
        e.config().auto_compact = false;
        CHECK_EQ(e.resume_saved(), 1);
        e.wait_idle(sid);
        CHECK(!vfs::exists("/rsm/data/resume.json"));   // once
        CHECK_EQ(e.resume_saved(), 0);
        CHECK_EQ(srv.bodies.size(), (size_t)2);
        if (srv.bodies.size() == 2) {
            CHECK(contains(srv.bodies[1], "do the task"));
            CHECK(contains(srv.bodies[1], "Carry on with the task"));
        }
        SessionInfo si;
        CHECK(e.session_copy(sid, si));
        CHECK(!si.messages.empty() && si.messages.back().plain_text() == "carried on");
        // An old note is dropped.
        vfs::write_file("/rsm/data/resume.json", "{\"time\": 1000, \"sessions\": [\"" + sid + "\"]}");
        CHECK_EQ(e.resume_saved(), 0);
        CHECK(!vfs::exists("/rsm/data/resume.json"));
        e.shutdown();
    }
    // The chat agent, out of memory whatever it lets go of: it says so in the
    // chat, and OpenCodeNX (not the agent started again) carries it on.
    ScriptedLlm cut;
    cut.replies.assign(40, text_reply("cut"));
    CHECK(cut.start());
    use(cut);
    {
        Engine e;
        e.set_lean_loading(4096, 64 * 1024);
        e.init("/rsm/data", "/rsm");
        e.config().auto_compact = false;
        e.subscribe([&](const Event& ev) {
            if (ev.type == "message.part.delta") throw std::bad_alloc();
        });
        PromptInput p;
        p.session_id = sid;
        p.text = "one more thing";
        std::string err;
        CHECK(e.prompt(p, &err));
        e.wait_idle(sid);
        SessionInfo si;
        CHECK(e.session_copy(sid, si));
        CHECK(!si.messages.empty() && contains(si.messages.back().error, "OpenCodeNX carries it on when it opens"));
        CHECK(vfs::exists("/rsm/data/resume-app.json") && !vfs::exists("/rsm/data/resume.json"));
        CHECK_EQ(e.resume_saved(), 0);
        e.shutdown();
        CHECK(vfs::exists("/rsm/data/resume-app.json"));
    }
    ScriptedLlm app;
    app.replies = {text_reply("finished")};
    CHECK(app.start());
    use(app);
    {
        Engine e;
        e.init("/rsm/data", "/rsm");
        e.config().auto_compact = false;
        CHECK_EQ(e.resume_saved(), 1);
        e.wait_idle(sid);
        CHECK(!vfs::exists("/rsm/data/resume-app.json"));
        CHECK(app.bodies.size() == 1 && contains(app.bodies[0], "background chat agent"));
        SessionInfo si;
        CHECK(e.session_copy(sid, si));
        CHECK(!si.messages.empty() && si.messages.back().plain_text() == "finished");
        // Gone on since: nothing to carry on.
        vfs::write_file("/rsm/data/resume-app.json",
                        "{\"time\": " + std::to_string(time(nullptr)) + ", \"sessions\": [\"" + sid + "\"]}");
        CHECK_EQ(e.resume_saved(), 0);
        e.shutdown();
    }
    vfs::remove_tree("/rsm");
}

// Ended without a word (killed from the HOME menu or Settings, a crash, the
// power): the turn was noted as it ran (note_working), and whoever runs next
// carries it on, twice at most if it's cut off again each time.
TEST(engine_resume_killed_turns) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm srv;
    srv.replies = {text_reply("working"), text_reply("again"), text_reply("and again"), text_reply("no")};
    CHECK(srv.start());
    vfs::remove_tree("/rsk");
    vfs::mkdirs("/rsk/data");
    const std::string live = "/rsk/data/resume-live.json";
    vfs::write_file("/rsk/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {}}}}, \"model\": \"fake/m\"}");
    std::string sid, note;
    // The note as the turn runs, kept as if the process had ended there.
    auto turn = [&](Engine& e, const std::function<void()>& start) {
        note.clear();
        srv.hook = [&](size_t) {
            e.note_working(4242);
            vfs::read_file(live, note);
        };
        start();
        e.wait_idle(sid);
        for (int i = 0; i < 100 && e.working(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        e.note_working(4242);
        CHECK(!vfs::exists(live));   // it ended: nothing to carry on
    };
    {
        Engine e;
        e.init("/rsk/data", "/rsk");
        e.config().auto_compact = false;
        sid = e.create_session();
        CHECK(e.set_session_model(sid, "fake/m"));
        e.note_working(4242);
        CHECK(!vfs::exists(live));   // nothing at work
        turn(e, [&] {
            PromptInput p;
            p.session_id = sid;
            p.text = "do the task";
            e.prompt(p);
        });
        Json j = Json::parse_or(note);
        CHECK(j["pid"].integer(0) == 4242 && j["sessions"].size() == 1 && j["sessions"][0].str() == sid && j["tries"].size() == 0);
        // A clean exit leaves the other note instead.
        vfs::write_file(live, note);
        CHECK(!e.save_resume() && vfs::exists(live));   // not its own
        e.shutdown();
    }
    for (int k = 1; k <= 3; k++) {
        Engine e;
        e.init("/rsk/data", "/rsk");
        e.config().auto_compact = false;
        vfs::write_file(live, note);
        CHECK_EQ(e.resume_saved(), 0);   // it may run still
        CHECK(vfs::exists(live));
        // The second time, the console went off with it.
        if (k == 2) note = Json::parse_or(note).set("up", (int64_t)4000000000).dump(), vfs::write_file(live, note);
        if (k == 3) {
            CHECK_EQ(e.resume_saved(1800, true), 0);   // cut off twice since: it stays
            CHECK(!vfs::exists(live));
            e.shutdown();
            break;
        }
        turn(e, [&] {
            CHECK_EQ(e.resume_saved(1800, true), 1);
            CHECK_EQ(e.resume_saved(1800, true), 0);
        });
        CHECK_EQ(Json::parse_or(note)["tries"][sid].integer(0), (int64_t)k);
        CHECK(srv.bodies.size() == (size_t)k + 1 &&
              contains(srv.bodies.back(), k == 1 ? "was ended while you were working" : "The console went off or crashed"));
        e.shutdown();
    }
    srv.hook = nullptr;
    vfs::remove_tree("/rsk");
}

// The agent's restart through hekate: the entry Atmosphère boots from,
// hekate's payload set to boot it at once (Erista), its ini changed for one
// start (Mariko) and put back; the power tool carries the session on after.
TEST(power_reboot_through_hekate) {
    namespace hk = oc::hekate;
    const std::string ini =
        "[config]\nautoboot=0\nautoboot_list=0\nbootwait=3\n\n{--- Custom Firmware ---}\n"
        "[CFW (sysMMC)]\npkg3=atmosphere/package3\nemummc_force_disable=1\nicon=bootloader/res/icon_payload.bmp\n\n"
        "[CFW (emuMMC)]\npkg3=atmosphere/package3\nemummcforce=1\n\n"
        "[Stock (sysMMC)]\npkg3=atmosphere/package3\nstock=1\nemummc_force_disable=1\n\n"
        "# a comment\n[Lockpick]\npayload=bootloader/payloads/Lockpick_RCM.bin\n";
    int ab = -1;
    auto list = hk::entries(ini, &ab);
    CHECK_EQ(ab, 0);
    CHECK_EQ(list.size(), (size_t)4);
    CHECK(list[0].name == "CFW (sysMMC)" && list[0].index == 1 && list[0].cfw && list[0].sysmmc);
    CHECK(list[1].emummc && list[2].stock && !list[3].cfw && list[3].index == 4);
    CHECK_EQ(hk::pick(list, true, ab), 2);
    CHECK_EQ(hk::pick(list, false, ab), 1);
    // One entry for both, the autoboot one first; none at all.
    auto plain = hk::entries("[config]\nautoboot=2\n[Atmosphere]\nfss0=atmosphere/fusee-secondary.bin\n[Atmosphere 2]\nfss0=x\n", &ab);
    CHECK_EQ(ab, 2);
    CHECK_EQ(hk::pick(plain, true, ab), 2);
    CHECK_EQ(hk::pick(plain, false, 0), 1);
    CHECK_EQ(hk::pick(hk::entries("[Lockpick]\npayload=a.bin\n"), false, 0), 0);

    // The payload: hekate's magic, Atmosphère's size; boot storage at 0x94.
    std::string bin(0x1f000, '\x5a');
    memcpy(&bin[0x118], "ICTC", 4);
    CHECK(hk::is_payload(bin));
    CHECK(!hk::is_payload(std::string(0x1f000, '\x5a')) && !hk::is_payload(bin + std::string(0x6000, 0)));
    std::string set = hk::with_autoboot(bin, 2);
    CHECK(set.size() == bin.size() && set[0x94] == 1 && set[0x95] == 2 && set[0x96] == 0 && set[0x117] == 0);
    CHECK(set.substr(0, 0x94) == bin.substr(0, 0x94) && set.substr(0x118) == bin.substr(0x118));
    CHECK(hk::with_autoboot(bin, 0)[0x95] == 0);

    // The ini for one start: autoboot and autoboot_list changed in place,
    // added when missing, a [config] added when there's none.
    std::string one = hk::ini_with_autoboot(ini, 2);
    CHECK(contains(one, "[config]\nautoboot=2\nautoboot_list=0\nbootwait=3\n"));
    CHECK(one.substr(one.find("{---")) == ini.substr(ini.find("{---")));
    hk::entries(one, &ab);
    CHECK_EQ(ab, 2);
    std::string add = hk::ini_with_autoboot("[config]\nbootwait=1\n\n[CFW]\nfss0=x\n", 1);
    CHECK_EQ(add, std::string("[config]\nbootwait=1\nautoboot=1\nautoboot_list=0\n\n[CFW]\nfss0=x\n"));
    CHECK_EQ(hk::ini_with_autoboot("[config]\nautoboot=12\n[CFW]\nfss0=x\n", 1), std::string("[config]\nautoboot=1\nautoboot_list=0\n[CFW]\nfss0=x\n"));
    CHECK(hk::ini_with_autoboot("[CFW]\nfss0=x\n", 1).rfind("[config]\nautoboot=1\nautoboot_list=0\n\n[CFW]", 0) == 0);
    // Put back by whoever starts first.
    vfs::mkdirs("/hkt/bootloader");
    vfs::mkdirs("/hkt/switch/OpenCodeNX");
    vfs::write_file("/hkt/bootloader/hekate_ipl.ini", one);
    CHECK(!hk::restore_ini(vfs::real("/hkt")));
    vfs::write_file("/hkt/switch/OpenCodeNX/hekate_ipl.ini.restore", ini);
    CHECK(hk::restore_ini(vfs::real("/hkt")));
    std::string back;
    CHECK(vfs::read_file("/hkt/bootloader/hekate_ipl.ini", back) && back == ini);
    CHECK(!vfs::exists("/hkt/switch/OpenCodeNX/hekate_ipl.ini.restore"));
    vfs::remove_tree("/hkt");

    // The power tool: a session whose turn has ended still carries on after
    // the restart, told why.
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm srv;
    srv.replies = {text_reply("carried on")};
    CHECK(srv.start());
    vfs::remove_tree("/pwr");
    vfs::mkdirs("/pwr/data");
    vfs::write_file("/pwr/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {}}}}, \"model\": \"fake/m\"}");
    std::string sid;
    {
        Engine e;
        e.init("/pwr/data", "/pwr");
        e.config().auto_compact = false;
        sid = e.create_session();
        CHECK(e.set_session_model(sid, "fake/m"));
        Tool* power = e.tools().get("power");
        CHECK(power != nullptr);
        if (power) {
            Json in = Json::object();
            in["action"] = "reboot";
            CHECK(contains(power->describe(e), "hekate"));
            ToolContext ctx;
            ctx.engine = &e;
            ctx.session_id = sid;
            CHECK(power->permissions(in, ctx)[0].title == "Reboot the console (back into Atmosphère, past hekate's menu)");
            ToolResult r = power->execute(in, ctx);
            CHECK(!r.error && contains(r.output, "straight back into Atmosphère") && contains(r.output, "carries on"));
            in["into"] = "menu";
            CHECK(power->permissions(in, ctx)[0].title == "Reboot the console to hekate's menu");
        }
        for (int i = 0; i < 100 && !vfs::exists("/pwr/data/resume.json"); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::string text;
        CHECK(vfs::read_file("/pwr/data/resume.json", text) && contains(text, sid) && contains(text, "\"why\":\"reboot\""));
        e.shutdown();
    }
    {
        Engine e;
        e.init("/pwr/data", "/pwr");
        e.config().auto_compact = false;
        CHECK_EQ(e.resume_saved(), 1);
        e.wait_idle(sid);
        CHECK(srv.bodies.size() == 1 && contains(srv.bodies[0], "The console has restarted"));
        e.shutdown();
    }
    vfs::remove_tree("/pwr");
}

// A real tool call waits on its permission in its own session: the prompt
// belongs to that session, another session keeps working meanwhile, and the
// reply lets the first one go on.
TEST(engine_pending_permission_per_session) {
    const std::string write_reply =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"w1\",\"type\":\"function\",\"function\":{\"name\":\"write\","
        "\"arguments\":\"{\\\"filePath\\\":\\\"/atmosphere/config/oc_perm_test.ini\\\",\\\"content\\\":\\\"[a]\\\\nb = 1\\\\n\\\"}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm llm;
    llm.replies = {write_reply, text_reply("B is done"), text_reply("A is done")};
    CHECK(llm.start());
    vfs::mkdirs("/pp/data");
    vfs::remove_file("/atmosphere/config/oc_perm_test.ini");
    vfs::write_file("/pp/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/pp/data", "/pp");
    e.config().auto_approve = false;
    e.config().auto_compact = false;
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47761; p < 47781 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    std::string a = e.create_session(), b = e.create_session();
    CHECK(e.set_session_model(a, "fake/m") && e.set_session_model(b, "fake/m"));
    std::vector<std::string> asked;
    std::mutex mu;
    int sub = e.subscribe([&](const Event& ev) {
        std::lock_guard<std::mutex> lk(mu);
        if (ev.type == "permission.asked") asked.push_back(ev.properties["sessionID"].str());
    });
    PromptInput in;
    in.session_id = a;
    in.text = "set b to 1";
    CHECK(e.prompt(in));
    std::string id;
    for (int i = 0; i < 500 && id.empty(); i++) {
        auto pend = e.pending_permissions(a);
        if (!pend.empty()) id = pend[0].id;
        else std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(!id.empty());
    // The prompt is A's: B has none, the API names A, and A is busy.
    CHECK(e.pending_permissions(b).empty());
    auto pa = e.pending_permissions(a);
    CHECK(pa.size() == 1 && pa[0].tool == "write" && pa[0].action == "edit" && !pa[0].call_id.empty());
    if (port) {
        Json all = Json::parse_or(http_call(port, "GET", "/permission", ""));
        CHECK(all.size() == 1 && all[0]["sessionID"].str() == a && all[0]["id"].str() == id);
    }
    CHECK(e.busy(a) && !e.busy(b));
    {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(asked.size() == 1 && asked[0] == a);
    }
    // B works while A waits.
    PromptInput ib;
    ib.session_id = b;
    ib.text = "hello";
    std::string out, err;
    CHECK(e.prompt_sync(ib, &out, &err));
    CHECK_EQ(out, std::string("B is done"));
    CHECK(!vfs::exists("/atmosphere/config/oc_perm_test.ini"));
    CHECK_EQ(e.pending_permissions(a).size(), (size_t)1);
    // Replying to it lets A write the file and finish.
    if (port) CHECK_EQ(http_call(port, "POST", "/permission/" + id + "/reply", "{\"reply\":\"once\"}"), std::string("true"));
    else e.reply_permission(id, "once", "");
    e.wait_idle(a);
    std::string got;
    CHECK(vfs::read_file("/atmosphere/config/oc_perm_test.ini", got) && got == "[a]\nb = 1\n");
    SessionInfo sa, sb;
    e.session_copy(a, sa);
    e.session_copy(b, sb);
    CHECK(sa.last_assistant() && sa.last_assistant()->plain_text() == "A is done");
    CHECK(sb.messages.size() == 2);
    CHECK(e.pending_permissions().empty());
    // The second call carries the tool's result, and nothing from B.
    CHECK(llm.bodies.size() == 3 && !contains(llm.bodies[2], "hello") && contains(llm.bodies[2], "w1"));
    e.unsubscribe(sub);
    srv.stop();
    vfs::remove_file("/atmosphere/config/oc_perm_test.ini");
    vfs::remove_tree("/pp");
}

// A model server that answers every request on a thread of its own, so a
// session and its background subagents can be answered at the same time.
// pick(body) gives the reply and how long to wait before it.
struct ConcurrentLlm {
    int fd = -1, port = 0;
    std::mutex mu;
    std::vector<std::string> bodies;
    std::function<std::pair<std::string, int>(const std::string&)> pick;
    std::thread th;
    std::vector<std::thread> conns;
    std::atomic<bool> stop{false};
    bool start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (int p = 47891; p < 47911 && !port; p++) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
        }
        if (!port || listen(fd, 8) != 0) return false;
        th = std::thread([this] {
            while (!stop) {
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) return;
                std::lock_guard<std::mutex> lk(mu);
                conns.emplace_back([this, c] {
                    std::string req;
                    char buf[8192];
                    size_t want = std::string::npos;
                    while (req.size() < want) {
                        ssize_t n = recv(c, buf, sizeof buf, 0);
                        if (n <= 0) break;
                        req.append(buf, (size_t)n);
                        size_t h = req.find("\r\n\r\n");
                        if (h != std::string::npos && want == std::string::npos) {
                            size_t cl = to_lower(req).find("content-length:");
                            want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
                        }
                    }
                    size_t h = req.find("\r\n\r\n");
                    std::string body = h == std::string::npos ? "" : req.substr(h + 4);
                    std::pair<std::string, int> r;
                    if (contains(body, "Write a title for a conversation"))
                        r.first = "data: {\"choices\":[{\"delta\":{\"content\":\"A title\"},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
                    else {
                        {
                            std::lock_guard<std::mutex> lk2(mu);
                            bodies.push_back(body);
                        }
                        r = pick(body);
                    }
                    if (r.second > 0) std::this_thread::sleep_for(std::chrono::milliseconds(r.second));
                    std::string out = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\nContent-Length: " +
                                      std::to_string(r.first.size()) + "\r\n\r\n" + r.first;
                    if (send(c, out.data(), out.size(), MSG_NOSIGNAL) < 0) {}
                    close(c);
                });
            }
        });
        return true;
    }
    size_t count() {
        std::lock_guard<std::mutex> lk(mu);
        return bodies.size();
    }
    ~ConcurrentLlm() {
        stop = true;
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
        if (th.joinable()) th.join();
        for (auto& t : conns) t.join();
        if (fd >= 0) close(fd);
    }
};

// Background tasks: a shell job writes its log and is waited for; another is
// stopped; a background subagent runs beside its parent, outlives the
// parent's abort, and its answer comes back as a <task-notification> turn.
TEST(engine_background_tasks) {
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    const std::string task_call =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"t1\",\"type\":\"function\",\"function\":{\"name\":\"task\","
        "\"arguments\":\"{\\\"description\\\":\\\"count things\\\",\\\"prompt\\\":\\\"CHILD-PROMPT\\\",\\\"subagent_type\\\":\\\"general\\\","
        "\\\"background\\\":true}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    ConcurrentLlm llm;
    llm.pick = [&](const std::string& body) -> std::pair<std::string, int> {
        if (!contains(body, "PARENT-PROMPT")) return {text_reply("the child says 42"), 1500};   // the subagent, slowly
        if (contains(body, "the child says 42")) return {text_reply("got 42"), 0};
        if (contains(body, "Started in the background as task")) return {text_reply("started it"), 0};
        return {task_call, 0};
    };
    CHECK(llm.start());
    vfs::mkdirs("/bgt/data");
    vfs::write_file("/bgt/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/bgt/data", "/bgt");
    e.config().auto_approve = true;
    e.config().auto_compact = false;
    std::string sid = e.create_session();
    CHECK(e.set_session_model(sid, "fake/m"));
    e.set_session_cwd(sid, "/bgt");
    std::vector<std::string> events;
    std::mutex mu;
    int sub = e.subscribe([&](const Event& ev) {
        std::lock_guard<std::mutex> lk(mu);
        if (ev.type == "task.updated") events.push_back(ev.properties["task"]["status"].str());
        if (ev.type == "session.activity" && ev.properties["sessionID"].str() == sid) events.push_back("activity:" + ev.properties["activity"].str());
    });

    // A shell job, waited for: its log has everything, and no notification follows.
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = sid;
    ctx.cwd = "/bgt";
    ctx.agent = "build";
    Tool* shell = e.tools().get("shell");
    Json in = Json::object();
    in["command"] = "echo one; sleep 1; echo two > out.txt; cat out.txt";
    in["description"] = "two lines";
    in["background"] = true;
    ToolResult r = shell->execute(in, ctx);
    CHECK(!r.error && contains(r.output, "Started in the background as task tsk_"));
    std::string id = r.metadata["task"].str();
    CHECK(e.busy(sid) == false && e.running_tasks() == 1);
    Engine::BgTask t;
    CHECK(e.task(id, t) && t.status == "running" && t.kind == "shell" && t.log == "/bgt/data/jobs/" + id + ".log");
    Json w = Json::object();
    w["id"] = id;
    r = e.tools().get("task_wait")->execute(w, ctx);
    CHECK(contains(r.output, "completed") && contains(r.output, "Exit code: 0") && contains(r.output, "one\ntwo"));
    std::string log;
    CHECK(vfs::read_file(t.log, log) && log == "one\ntwo\n");
    CHECK(e.task(id, t) && t.delivered && t.output_bytes == 8);
    // A job that runs on is stopped; a failing one says so.
    in["command"] = "sleep 30";
    r = shell->execute(in, ctx);
    std::string long_id = r.metadata["task"].str();
    in["command"] = "sleep 2; echo oops; exit 3";
    r = shell->execute(in, ctx);
    std::string bad_id = r.metadata["task"].str();
    w["id"] = long_id;
    r = e.tools().get("task_cancel")->execute(w, ctx);
    CHECK(contains(r.output, "Stopped.") && contains(r.output, "cancelled"));
    w["id"] = bad_id;
    r = e.tools().get("task_wait")->execute(w, ctx);
    CHECK(contains(r.output, "failed") && contains(r.output, "Exit code: 3") && contains(r.output, "oops"));
    r = e.tools().get("task_status")->execute(Json::object(), ctx);
    CHECK(contains(r.output, long_id + "  cancelled") && contains(r.output, bad_id + "  failed") && contains(r.output, id + "  completed"));
    CHECK_EQ(e.tasks(sid).size(), (size_t)3);
    CHECK(e.running_tasks() == 0 && !e.busy(sid));

    // A background subagent beside its parent.
    PromptInput p;
    p.session_id = sid;
    p.text = "PARENT-PROMPT";
    CHECK(e.prompt(p));
    std::string child;
    for (int i = 0; i < 300; i++) {
        auto list = e.tasks(sid);
        if (!list.empty() && list[0].kind == "agent") { child = list[0].child_session; id = list[0].id; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(!child.empty());
    // The parent's turn ends while the child still works; stopping the
    // parent leaves the child running.
    for (int i = 0; i < 300 && e.activity(sid) != "" ; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(e.task(id, t) && t.status == "running" && e.busy(child));
    e.abort(sid);
    CHECK(e.wait_task(id, 10000));
    CHECK(e.task(id, t) && t.status == "completed" && t.result == "the child says 42" && t.session_id == sid);
    // Its answer comes back as a turn of the parent's own.
    for (int i = 0; i < 500 && llm.count() < 4; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    e.wait_idle(sid);
    SessionInfo si;
    e.session_copy(sid, si);
    CHECK(si.last_assistant() && si.last_assistant()->plain_text() == "got 42");
    bool note = false;
    for (const auto& m : si.messages)
        for (const auto& pt : m.parts)
            if (m.role == "user" && m.synthetic && contains(pt.text, "<task-notification>") && contains(pt.text, "the child says 42")) note = true;
    CHECK(note);
    CHECK_EQ(llm.count(), (size_t)4);
    {
        std::lock_guard<std::mutex> lk(mu);
        std::string all = join(events, ",");
        CHECK(contains(all, "running") && contains(all, "completed") && contains(all, "cancelled") && contains(all, "failed"));
        CHECK(contains(all, "activity:thinking") && contains(all, "activity:task: count things") && contains(all, "activity:writing"));
        CHECK(events.back() == "activity:");
    }
    e.unsubscribe(sub);
    e.shutdown();
    vfs::remove_tree("/bgt");
}

TEST(responses_api_failure) {
    OneShotServer srv;
    CHECK(srv.start("data: {\"type\":\"response.failed\",\"response\":{\"error\":{\"message\":\"Free usage limit reached\"}}}\n\n"));
    llm::ProviderConfig pc;
    pc.api = "openai-responses";
    pc.base_url = "http://127.0.0.1:" + std::to_string(srv.port);
    auto prov = llm::make_provider(pc);
    llm::Request req;
    req.model = "x";
    llm::Message u;
    u.role = llm::Role::User;
    u.text = "hi";
    req.messages.push_back(u);
    llm::Result r = prov->chat(req, {}, nullptr);
    CHECK(!r.ok() && contains(r.error, "Free usage limit") && r.finish_reason == "error");
}

#ifdef OC_SOURCE_DIR
// Where it means the app or the project, the name is written "OpenCode".
// Lowercase is only for ids and names that must stay so: "opencode" in
// quotes (the provider and theme ids), JS keys (opencode: ...), file names
// (opencode.json, .opencode/), web addresses (opencode.ai), package names
// (opencode-...), env variables (OPENCODE_...) and OpenCodeNX's own names.
static std::vector<std::string> lowercase_name_uses(const std::string& text) {
    std::vector<std::string> bad;
    auto word = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
    size_t pos = 0;
    int line = 1;
    size_t counted = 0;
    while ((pos = text.find("opencode", pos)) != std::string::npos) {
        char before = pos ? text[pos - 1] : ' ';
        char after = pos + 8 < text.size() ? text[pos + 8] : ' ';
        // "opencode-anthropic-oauth" is a package name; "opencode-style" is prose.
        bool prose_hyphen = after == '-' && text.compare(pos + 9, 5, "style") == 0;
        bool ok = !prose_hyphen && (word(before) || word(after) || before == '.' || before == '/' || before == '-' ||
                                    after == '.' || after == '-' || after == '/' || (before == '"' && after == '"') ||
                                    after == ':' || before == '`');
        if (!ok) {
            line += (int)std::count(text.begin() + (long)counted, text.begin() + (long)pos, '\n');
            counted = pos;
            size_t ls = text.rfind('\n', pos);
            ls = ls == std::string::npos ? 0 : ls + 1;
            size_t le = text.find('\n', pos);
            bad.push_back(std::to_string(line) + ": " + text.substr(ls, std::min<size_t>(le - ls, 120)));
        }
        pos += 8;
    }
    return bad;
}

// A script that nests deeper than the stack allows stops with an error.
// ─────────────────────────────── model variants (/effort) ───────────────────────────────

static ModelInfo vmodel(const std::string& id, bool reasoning, std::vector<std::string> efforts, bool toggle = false, bool budget = false,
                        int64_t bmin = -1, int64_t bmax = -1, bool known = true) {
    ModelInfo m;
    m.id = id;
    m.name = id;
    m.output = 64000;
    m.reasoning = reasoning;
    m.reasoning_options.known = known;
    m.reasoning_options.efforts = std::move(efforts);
    m.reasoning_options.toggle = toggle;
    m.reasoning_options.budget = budget;
    m.reasoning_options.budget_min = bmin;
    m.reasoning_options.budget_max = bmax;
    return m;
}

static ProviderInfo vprovider(const std::string& id, const std::string& api, const std::string& npm = "") {
    ProviderInfo p;
    p.id = id;
    p.api = api;
    p.npm = npm;
    return p;
}

static std::string ids_of(const std::vector<Variant>& v) { return join(variant_ids(v), ","); }

TEST(model_variants_per_protocol) {
    ProviderInfo an = vprovider("anthropic", "anthropic", "@ai-sdk/anthropic");
    // Current Claude: adaptive thinking and an effort, no way to switch it off.
    auto v = model_variants(an, vmodel("claude-opus-5-5", true, {"low", "medium", "high", "xhigh", "max"}));
    CHECK_EQ(ids_of(v), std::string("low,medium,high,xhigh,max"));
    const Variant* hi = find_variant(v, "high");
    CHECK(hi && hi->thinking == "adaptive" && hi->effort == "high" && hi->budget == 0);
    // On and off as well: "none" comes first and turns thinking off.
    v = model_variants(an, vmodel("claude-opus-4-8", true, {"low", "medium", "high", "xhigh", "max"}, true));
    CHECK_EQ(ids_of(v), std::string("none,low,medium,high,xhigh,max"));
    CHECK(find_variant(v, "none") && find_variant(v, "none")->thinking == "disabled" && find_variant(v, "none")->effort.empty());
    // Fable always thinks: never "none", even if listed.
    v = model_variants(an, vmodel("claude-fable-5", true, {"none", "low", "max"}, true));
    CHECK_EQ(ids_of(v), std::string("low,max"));
    // Opus 4.5 thinks with a budget and takes an effort too.
    v = model_variants(an, vmodel("claude-opus-4-5-20251101", true, {"low", "medium", "high"}, true, true, 1024));
    CHECK_EQ(ids_of(v), std::string("none,low,medium,high"));
    hi = find_variant(v, "high");
    CHECK(hi && hi->thinking == "enabled" && hi->budget == 16000 && hi->effort == "high");
    // Haiku 4.5: on/off and a budget → none, high (half) and max (under 32k).
    v = model_variants(an, vmodel("claude-haiku-4-5", true, {}, true, true, 1024));
    CHECK_EQ(ids_of(v), std::string("none,high,max"));
    CHECK(find_variant(v, "high") && find_variant(v, "high")->budget == 16000 && find_variant(v, "high")->thinking == "enabled");
    CHECK(find_variant(v, "max") && find_variant(v, "max")->budget == 31999);
    // A Claude the catalog doesn't describe: guessed from its name.
    v = model_variants(an, vmodel("claude-3-7-sonnet-20250219", true, {}, false, false, -1, -1, false));
    CHECK_EQ(ids_of(v), std::string("high,max"));
    v = model_variants(an, vmodel("claude-opus-4-20250514", true, {}, false, false, -1, -1, false));
    CHECK_EQ(ids_of(v), std::string("high,max"));
    v = model_variants(an, vmodel("claude-sonnet-4-6", true, {}, false, false, -1, -1, false));
    CHECK_EQ(ids_of(v), std::string("low,medium,high,max"));
    // Models that don't reason, or say nothing can change, have none.
    CHECK(model_variants(an, vmodel("claude-x", false, {}, false, false, -1, -1, false)).empty());
    CHECK(model_variants(an, vmodel("big-pickle", true, {})).empty());

    // Chat Completions: reasoning_effort with the catalog's levels.
    ProviderInfo oa = vprovider("openai", "openai", "@ai-sdk/openai");
    v = model_variants(oa, vmodel("gpt-5.1", true, {"none", "low", "medium", "high"}));
    CHECK_EQ(ids_of(v), std::string("none,low,medium,high"));
    CHECK(find_variant(v, "none") && find_variant(v, "none")->effort == "none" && find_variant(v, "none")->thinking.empty());
    // Toggles and budgets mean nothing to Chat Completions.
    ProviderInfo ds = vprovider("deepseek", "openai", "@ai-sdk/openai-compatible");
    CHECK_EQ(ids_of(model_variants(ds, vmodel("deepseek-v4-flash", true, {"low", "high", "max"}, true))), std::string("low,high,max"));
    CHECK(model_variants(ds, vmodel("qwen-x", true, {}, true)).empty());
    // The Responses API, OpenAI's usual levels when the catalog says nothing.
    ProviderInfo zen = vprovider("opencode", "openai", "@ai-sdk/openai-compatible");
    ModelInfo gx = vmodel("gpt-x", true, {}, false, false, -1, -1, false);
    gx.api = "openai-responses";
    CHECK_EQ(ids_of(model_variants(zen, gx)), std::string("none,minimal,low,medium,high,xhigh"));
    // OpenRouter: its own reasoning object, nothing in reasoning_effort.
    ProviderInfo orr = vprovider("openrouter", "openai", "@openrouter/ai-sdk-provider");
    v = model_variants(orr, vmodel("openai/gpt-5", true, {"minimal", "low", "medium", "high"}));
    hi = find_variant(v, "high");
    CHECK(hi && hi->effort.empty() && hi->body["reasoning"]["effort"].str() == "high");
    v = model_variants(orr, vmodel("google/gemini-2.5-pro-preview", true, {}, false, true, 128, 32768));
    CHECK_EQ(ids_of(v), std::string("high,max"));
    CHECK(find_variant(v, "max") && find_variant(v, "max")->body["reasoning"]["max_tokens"].integer() == 32768);
    // Gemini through Google's OpenAI-compatible endpoint: efforts stand for budgets.
    ProviderInfo go = vprovider("google", "openai", "@ai-sdk/google");
    CHECK_EQ(ids_of(model_variants(go, vmodel("gemini-2.5-flash", true, {}, true, true, 0, 24576))), std::string("none,low,medium,high"));
    // A protocol the console doesn't speak has none.
    ModelInfo nope = vmodel("gem-z", true, {"low", "high"});
    nope.api = "none";
    CHECK(model_variants(zen, nope).empty());
}

TEST(model_variants_config_and_cycle) {
    ProviderInfo oa = vprovider("openai", "openai", "@ai-sdk/openai");
    ModelInfo m = vmodel("gpt-5.1", true, {"none", "low", "medium", "high"});
    // OpenCode's config shape: hide one, change one, add one.
    m.variants = Json::parse_or(R"({"none": {"disabled": true}, "low": {"reasoningEffort": "minimal"},
        "deep": {"reasoningEffort": "high", "verbosity": "low", "textVerbosity": "low"}})");
    auto v = model_variants(oa, m);
    CHECK_EQ(ids_of(v), std::string("low,medium,high,deep"));
    CHECK(find_variant(v, "low") && find_variant(v, "low")->effort == "minimal");
    const Variant* deep = find_variant(v, "deep");
    CHECK(deep && deep->effort == "high" && deep->body["verbosity"].str() == "low" && !deep->body.has("textVerbosity"));
    // Default, then each in turn, then the default again.
    CHECK_EQ(cycle_variant(v, ""), std::string("low"));
    CHECK_EQ(cycle_variant(v, "low"), std::string("medium"));
    CHECK_EQ(cycle_variant(v, "deep"), std::string(""));
    CHECK_EQ(cycle_variant(v, "gone"), std::string(""));
    CHECK_EQ(cycle_variant({}, ""), std::string(""));
    // The pick wins; else the config's effort; else nothing.
    Variant out;
    CHECK(pick_variant(oa, m, "medium", "high", out) && out.id == "medium" && out.effort == "medium");
    CHECK(pick_variant(oa, m, "", "high", out) && out.id == "high");
    CHECK(pick_variant(oa, m, "bogus", "", out) == false);
    CHECK(pick_variant(oa, m, "", "", out) == false);
    // An effort the config names that isn't a variant is still sent, spelled
    // the way the protocol wants it.
    CHECK(pick_variant(oa, m, "", "xhigh", out) && out.effort == "xhigh");
    ProviderInfo an = vprovider("anthropic", "anthropic");
    CHECK(pick_variant(an, vmodel("claude-3-7-sonnet", true, {}), "", "medium", out) && out.thinking == "enabled" && out.budget == 8192);
    CHECK(pick_variant(an, vmodel("claude-opus-5-5", true, {}), "", "high", out) && out.thinking == "adaptive" && out.effort == "high");
    // Applying one fills the request and merges its body fields.
    llm::Request req;
    req.extra_body = Json::parse_or(R"({"top_k": 3})");
    apply_variant(*deep, req);
    CHECK(req.reasoning_effort == "high" && req.extra_body["top_k"].integer() == 3 && req.extra_body["verbosity"].str() == "low");
}

TEST(catalog_reasoning_options) {
    static const char* sample = R"({"anthropic": {"id": "anthropic", "name": "Anthropic", "npm": "@ai-sdk/anthropic", "models": {
      "claude-a": {"id": "claude-a", "name": "A", "reasoning": true,
        "reasoning_options": [{"type": "toggle"}, {"type": "effort", "values": ["default", "low", "high"]}, {"type": "budget_tokens", "min": 1024}]},
      "claude-b": {"id": "claude-b", "name": "B", "reasoning": true, "reasoning_options": []},
      "claude-c": {"id": "claude-c", "name": "C", "reasoning": false}}}})";
    catalog::Data d;
    CHECK(catalog::parse_models_dev(sample, d));
    const catalog::Provider* p = d.provider("anthropic");
    CHECK(p && p->models.size() == 3);
    if (!p || p->models.size() != 3) return;
    const catalog::Reasoning& a = p->models[0].reasoning_options;
    CHECK(a.known && a.toggle && a.budget && a.budget_min == 1024 && a.budget_max == -1);
    CHECK_EQ(join(a.efforts, ","), std::string("low,high"));   // "default" is not a level
    CHECK(p->models[1].reasoning_options.known && p->models[1].reasoning_options.efforts.empty());
    CHECK(!p->models[2].reasoning_options.known);
    // The compact form keeps all three cases.
    std::string text = catalog::encode(d);
    CHECK(starts_with(text, "OCCAT\t2\t"));
    catalog::Data back;
    CHECK(catalog::decode(text, back));
    const catalog::Provider* bp = back.provider("anthropic");
    CHECK(bp && bp->models.size() == 3);
    if (bp && bp->models.size() == 3) {
        const catalog::Reasoning& b = bp->models[0].reasoning_options;
        CHECK(b.known && b.toggle && b.budget && b.budget_min == 1024 && b.budget_max == -1 && join(b.efforts, ",") == "low,high");
        CHECK(bp->models[1].reasoning_options.known && bp->models[1].reasoning_options.efforts.empty());
        CHECK(!bp->models[2].reasoning_options.known);
    }
    // A version 1 file (no reasoning field) still reads.
    CHECK(catalog::decode("OCCAT\t1\t5\t6\nP\tx\tX\topenai\t\t\t\t\nM\tm\t\t1\t1\t0\t0\t0\t0\tr\t\t\t\n", back));
    CHECK(back.provider("x") && back.provider("x")->models.size() == 1 && !back.provider("x")->models[0].reasoning_options.known);
    // Zen's capabilities.reasoning.
    std::vector<catalog::Model> zen;
    CHECK(catalog::parse_zen(R"({"data": [
      {"id": "k", "capabilities": {"reasoning": {"supported": true, "toggle": true, "effort": ["low", "high", "max"]}},
       "api": {"chat-completions": {"base_url": "u"}}},
      {"id": "h", "capabilities": {"reasoning": {"supported": true, "budget": {"min": 1024}}}, "api": {"messages": {"base_url": "u"}}},
      {"id": "p", "capabilities": {"reasoning": {"supported": true}}, "api": {"chat-completions": {"base_url": "u"}}}]})", zen));
    CHECK(zen.size() == 3);
    if (zen.size() == 3) {
        CHECK(zen[0].reasoning_options.toggle && join(zen[0].reasoning_options.efforts, ",") == "low,high,max");
        CHECK(zen[1].reasoning_options.budget && zen[1].reasoning_options.budget_min == 1024);
        CHECK(zen[2].reasoning_options.known && zen[2].reasoning_options.efforts.empty() && !zen[2].reasoning_options.toggle);
    }
}

static Json anthropic_body_for(const llm::Request& req) {
    std::string sse =
        "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":5,\"output_tokens\":1}}}\n\n"
        "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
        "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"ok\"}}\n\n"
        "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":2}}\n\n"
        "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
    OneShotServer srv;
    if (!srv.start(sse)) return Json();
    llm::ProviderConfig pc;
    pc.api = "anthropic";
    pc.base_url = "http://127.0.0.1:" + std::to_string(srv.port);
    pc.api_key = "k";
    auto prov = llm::make_provider(pc);
    llm::Result r = prov->chat(req, llm::Callbacks(), nullptr);
    CHECK(r.ok() && r.text == "ok");
    if (srv.th.joinable()) srv.th.join();
    size_t h = srv.request.find("\r\n\r\n");
    return Json::parse_or(h == std::string::npos ? "" : srv.request.substr(h + 4));
}

TEST(anthropic_reasoning_request) {
    llm::Request req;
    req.model = "claude-opus-5-5";
    llm::Message u;
    u.role = llm::Role::User;
    u.text = "hi";
    req.messages.push_back(u);
    req.max_tokens = 8000;
    req.temperature = 0.5;
    // Adaptive thinking with an effort: no budget, no temperature.
    Variant v;
    v.thinking = "adaptive";
    v.effort = "high";
    apply_variant(v, req);
    Json b = anthropic_body_for(req);
    CHECK_EQ(b["thinking"]["type"].str(), std::string("adaptive"));
    CHECK_EQ(b["thinking"]["display"].str(), std::string("summarized"));
    CHECK(!b["thinking"].has("budget_tokens"));
    CHECK_EQ(b["output_config"]["effort"].str(), std::string("high"));
    CHECK(!b.has("temperature"));
    CHECK_EQ(b["max_tokens"].integer(), (int64_t)8000);
    // A budget above max_tokens raises max_tokens.
    v = Variant();
    v.thinking = "enabled";
    v.budget = 16000;
    apply_variant(v, req);
    b = anthropic_body_for(req);
    CHECK(b["thinking"]["type"].str() == "enabled" && b["thinking"]["budget_tokens"].integer() == 16000);
    CHECK(b["max_tokens"].integer() > 16000);
    CHECK(!b.has("output_config") && !b.has("temperature"));
    // Thinking off: the temperature comes back.
    v = Variant();
    v.thinking = "disabled";
    apply_variant(v, req);
    b = anthropic_body_for(req);
    CHECK(b["thinking"]["type"].str() == "disabled" && !b.has("output_config"));
    CHECK(b["temperature"].number() == 0.5);
    // Nothing picked: no thinking field at all.
    apply_variant(Variant(), req);
    b = anthropic_body_for(req);
    CHECK(!b.has("thinking") && !b.has("output_config"));
}

TEST(engine_effort_command) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::string sid = e.create_session();
    // Opus 5.5 from the built-in catalog.
    CHECK(e.set_session_model(sid, "anthropic/claude-opus-5-5"));
    Engine::VariantState st = e.session_variants(sid);
    CHECK_EQ(st.model, std::string("anthropic/claude-opus-5-5"));
    CHECK(std::find(st.ids.begin(), st.ids.end(), "high") != st.ids.end());
    CHECK(std::find(st.ids.begin(), st.ids.end(), "none") == st.ids.end());
    CHECK(st.current.empty());
    std::vector<std::string> seen;
    int sub = e.subscribe([&](const Event& ev) {
        if (ev.type == "variant.updated") seen.push_back(ev.properties["variant"].str());
    });
    std::string err;
    CHECK(e.set_session_variant(sid, "high", &err));
    CHECK_EQ(e.session_variants(sid).current, std::string("high"));
    CHECK(!e.set_session_variant(sid, "bogus", &err));
    CHECK(contains(err, "Pick one of: default, low"));
    // Remembered per model, in state.json: a new engine sees it.
    {
        Engine e2;
        e2.init("/switch/OpenCodeNX", "/");
        e2.config().model_variants.count("anthropic/claude-opus-5-5");
        CHECK_EQ(e2.config().model_variants["anthropic/claude-opus-5-5"], std::string("high"));
    }
    // The cycle: high → xhigh → max → default.
    CHECK_EQ(e.cycle_session_variant(sid), std::string("xhigh"));
    CHECK_EQ(e.cycle_session_variant(sid), std::string("max"));
    CHECK_EQ(e.cycle_session_variant(sid), std::string(""));
    CHECK(e.session_variants(sid).current.empty());
    CHECK(seen.size() == 4 && seen[0] == "high" && seen[3].empty());
    e.unsubscribe(sub);
    // A model that doesn't reason says so.
    CHECK(e.set_session_model(sid, "deepseek/deepseek-chat"));
    if (e.session_variants(sid).ids.empty()) {
        CHECK(!e.set_session_variant(sid, "high", &err));
        CHECK(contains(err, "deepseek"));
    }
    CHECK(e.set_session_variant(sid, "default", &err));
    // The HTTP API: GET and POST /variant.
    e.config().server_pairing = false;
    CHECK(e.set_session_model(sid, "anthropic/claude-opus-5-5"));
    Server srv(e);
    int port = 0;
    for (int p = 47451; p < 47471 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (port) {
        Json g = Json::parse_or(http_call(port, "GET", "/variant?session=" + sid, ""));
        CHECK(g["model"].str() == "anthropic/claude-opus-5-5" && g["variants"].size() >= 3 && g["current"].str().empty());
        Json p = Json::parse_or(http_call(port, "POST", "/variant", "{\"session\":\"" + sid + "\",\"variant\":\"low\"}"));
        CHECK_EQ(p["current"].str(), std::string("low"));
        int status = 0;
        http_call(port, "POST", "/variant", "{\"session\":\"" + sid + "\",\"variant\":\"nope\"}", "", &status);
        CHECK_EQ(status, 400);
        Json cfg = Json::parse_or(http_call(port, "GET", "/config", ""));
        CHECK_EQ(cfg["model_variants"]["anthropic/claude-opus-5-5"].str(), std::string("low"));
        Json prov = Json::parse_or(http_call(port, "GET", "/provider/anthropic", ""));
        std::string dump = prov.dump();
        CHECK(contains(dump, "\"variants\":{\"low\":{\"reasoningEffort\":\"low\""));
        srv.stop();
    }
    CHECK(e.set_session_variant(sid, "", &err));
    CHECK(e.config().model_variants.count("anthropic/claude-opus-5-5") == 0);
    // OpenCode's "provider/model#variant" resolves to the model.
    const ProviderInfo* rp = nullptr;
    ModelInfo rm;
    CHECK(e.config().resolve_model("anthropic/claude-opus-5-5#max", rp, rm) && rm.id == "claude-opus-5-5");
    CHECK(e.set_session_model(sid, "anthropic/claude-opus-5-5#max"));
    rm = ModelInfo();
    e.resolve(sid, "", "", rp, rm, &err);   // fails without an Anthropic key, after filling in the model
    CHECK_EQ(rm.reasoning_effort, std::string("max"));
}

TEST(prompts_belong_to_their_session) {
    // A sub-agent's prompt shows in the session that started it; a prompt from
    // any other session stays there.
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    std::string top = e.create_session();
    std::string child = e.create_session(top, "explore");
    std::string grandchild = e.create_session(child, "deeper");
    std::string other = e.create_session();
    CHECK_EQ(e.root_session(top), top);
    CHECK_EQ(e.root_session(child), top);
    CHECK_EQ(e.root_session(grandchild), top);
    CHECK_EQ(e.root_session(other), other);
    CHECK(e.root_session(other) != e.root_session(child));
    // Unknown ids are their own root, so nothing claims them by mistake.
    CHECK_EQ(e.root_session("ses_missing"), std::string("ses_missing"));
    CHECK_EQ(e.root_session(""), std::string(""));
}

TEST(nxsh_stack_guard) {
    nxsh::Options o;
    o.cwd = "/";
    o.stack_size = 448 * 1024;   // run here, with 256 KB for the script
    auto r = nxsh::run("f() { f $(( $1 + 1 )); }; f 0; echo never", o);
    CHECK(r.output.find("maximum function nesting level") != std::string::npos ||
          r.output.find("nests too deeply") != std::string::npos);
    CHECK(r.output.find("never") == std::string::npos || r.output.find("maximum function") != std::string::npos);
    // The default runs on a 1 MB thread of its own: 99 nested calls fit.
    CHECK_EQ(sh("f() { if (( $1 < 99 )); then f $(( $1 + 1 )); else echo deep $1; fi; }; f 0"), std::string("deep 99\n"));
    std::string nest;
    for (int i = 0; i < 400; i++) nest += "{ ";
    nest += "echo x; ";
    for (int i = 0; i < 400; i++) nest += "} ";
    CHECK(sh(nest).find("nested too deeply") != std::string::npos);
}

// Commands the host doesn't have, so tests/shell can't compare them.
TEST(codecs) {
    // Every compressor this build has: a round trip, two streams in a row,
    // and the decoder's errors.
    std::string text;
    for (int i = 0; i < 20000; i++) text += "line " + std::to_string(i * 7919 % 10007) + "\n";
    for (codec::Kind k : {codec::Kind::Gzip, codec::Kind::Bzip2, codec::Kind::Xz, codec::Kind::Lzma, codec::Kind::Zstd}) {
        if (!codec::available(k)) continue;
        std::string packed;
        auto enc = codec::encoder(k, codec::kDefault, [&](const char* p, size_t n) { packed.append(p, n); return true; }, "a.txt", 1700000000);
        CHECK(enc->err.empty());
        for (size_t i = 0; i < text.size(); i += 777) CHECK(enc->feed(text.data() + i, std::min<size_t>(777, text.size() - i)));
        CHECK(enc->finish());
        CHECK(packed.size() < text.size() / 3);
        CHECK(codec::sniff(packed.data(), packed.size()) == k);
        std::string twice = packed + (k == codec::Kind::Lzma ? std::string() : packed), out;
        auto dec = codec::decoder(k, [&](const char* p, size_t n) { out.append(p, n); return true; });
        for (size_t i = 0; i < twice.size(); i += 1000) CHECK(dec->feed(twice.data() + i, std::min<size_t>(1000, twice.size() - i)));
        CHECK(dec->finish());
        CHECK(out == (k == codec::Kind::Lzma ? text : text + text));
        CHECK(!dec->garbage);
        if (k == codec::Kind::Gzip) {
            CHECK_EQ(dec->orig_name, std::string("a.txt"));
            CHECK(dec->orig_mtime == 1700000000);
        }
        // Cut short: an error at the end, never a silent success.
        std::string cut = packed.substr(0, packed.size() / 2), junk;
        auto d2 = codec::decoder(k, [&](const char* p, size_t n) { junk.append(p, n); return true; });
        bool ok = d2->feed(cut.data(), cut.size()) && d2->finish();
        CHECK(!ok);
        CHECK(!d2->err.empty());
    }
    // gzip: garbage after the last stream is noticed, zeros are not.
    std::string gz;
    CHECK(zip::gzip("hello\n", gz));
    for (auto& tail : {std::string("\0\0\0", 3), std::string("junk")}) {
        std::string data = gz + tail, out;
        auto dec = codec::decoder(codec::Kind::Gzip, [&](const char* p, size_t n) { out.append(p, n); return true; });
        CHECK(dec->feed(data.data(), data.size()) && dec->finish());
        CHECK_EQ(out, std::string("hello\n"));
        CHECK(dec->garbage == (tail == "junk"));
    }
    std::string sink;
    auto bad = codec::decoder(codec::Kind::Gzip, [&](const char* p, size_t n) { sink.append(p, n); return true; });
    CHECK(!bad->feed("not gzip at all", 15));
    CHECK_EQ(bad->err, std::string("not in gzip format"));
    // compress (.Z): "TOBEORNOTTOBEORTOBEORNOT", as gzip -d reads it.
    const unsigned char z[] = {0x1f, 0x9d, 0x90, 0x54, 0x9e, 0x08, 0x29, 0xf2, 0x44, 0x8a, 0x93,
                               0x27, 0x54, 0x02, 0x0e, 0x2c, 0xa8, 0x90, 0xa0, 0x41, 0x84};
    std::string zout;
    auto lzw = codec::decoder(codec::Kind::Compress, [&](const char* p, size_t n) { zout.append(p, n); return true; });
    CHECK(lzw->feed((const char*)z, sizeof z) && lzw->finish());
    CHECK_EQ(zout, std::string("TOBEORNOTTOBEORTOBEORNOT"));
}

TEST(nxsh_text_commands) {
    CHECK_EQ(sh("printf 'a bb ccc\\ndddd e f\\n' | column -t"), std::string("a     bb  ccc\ndddd  e   f\n"));
    CHECK_EQ(sh("printf 'a,b\\ncc,d\\n' | column -t -s, -o '|'"), std::string("a |b\ncc|d\n"));
    CHECK_EQ(sh("seq 1 6 | column -c 24"), std::string("1\t3\t5\n2\t4\t6\n"));
    CHECK_EQ(sh("seq 1 6 | column -c 24 -x"), std::string("1\t2\t3\n4\t5\t6\n"));
    CHECK_EQ(sh("seq 1 6 | column -c 20"), std::string("1\t4\n2\t5\n3\t6\n"));
    CHECK_EQ(sh("echo hi | hexdump -C"), std::string("00000000  68 69 0a                                          |hi.|\n00000003\n"));
    CHECK_EQ(sh("echo hi | hexdump"), std::string("0000000 6968 000a\n0000003\n"));
    CHECK_EQ(sh("echo hi | xxd"), std::string("00000000: 6869 0a                                  hi.\n"));
    CHECK_EQ(sh("echo hi | xxd -p"), std::string("68690a\n"));
    CHECK_EQ(sh("echo 68690a | xxd -r -p"), std::string("hi\n"));
    CHECK_EQ(sh("echo hello | xxd | xxd -r"), std::string("hello\n"));
    CHECK_EQ(sh("printf 'ab' | xxd -i"), std::string("  0x61, 0x62\n"));
    CHECK_EQ(sh("echo hi | xxd -b"), std::string("00000000: 01101000 01101001 00001010                             hi.\n"));
    CHECK_EQ(sh("printf 'a\\tb\\001\\n' | cat -A"), std::string("a^Ib^A$\n"));
    CHECK_EQ(sh("printf 'a\\n\\n\\n\\nb\\n' | cat -s -n"), std::string("     1\ta\n     2\t\n     3\tb\n"));
    CHECK_EQ(sh("yes | wc -l"), std::string("524288\n"));
}

TEST(nxsh_system_commands) {
    sh("rm -rf /t; mkdir -p /t/d && printf abc > /t/f && touch -d '2024-01-02 03:04:05' /t/f");
    std::string l = sh("cd /t && ls -l");
    CHECK(l.find("total ") == 0);
    CHECK(l.find("-rw-r--r-- 1 switch switch    3 ") != std::string::npos);
    CHECK(l.find("drwxr-xr-x 2 switch switch 4096 ") != std::string::npos);
    CHECK(l.find("Jan  2  2024 f\n") != std::string::npos);
    CHECK_EQ(sh("cd /t && ls -F"), std::string("d/\nf\n"));
    CHECK(sh("stat /t/f").find("Access: (0644/-rw-r--r--)  Uid: ( 1000/  switch)") != std::string::npos);
    CHECK_EQ(sh("timeout 0.2 sleep 5; echo $?"), std::string("124\n"));
    CHECK_EQ(sh("timeout 5 echo fast; echo $?"), std::string("fast\n0\n"));
    CHECK_EQ(sh("timeout 0.1 sleep 1; echo next"), std::string("next\n"));
    CHECK_EQ(sh("id"), std::string("uid=1000(switch) gid=1000(switch) groups=1000(switch)\n"));
    CHECK_EQ(sh("id -un; whoami"), std::string("switch\nswitch\n"));
    CHECK_EQ(sh("uname -s; uname -o"), std::string("Horizon\nHorizon\n"));
    CHECK(atoi(sh("nproc").c_str()) >= 1);
    CHECK(sh("ps").find("nxsh") != std::string::npos);
    CHECK(sh("free -m").find("Mem:") != std::string::npos);
    CHECK(sh("uptime").find(" up ") != std::string::npos);
    CHECK_EQ(sh("date -u -d @0"), std::string("Thu Jan  1 00:00:00 UTC 1970\n"));
    // A weekday after a date moves to it, as current GNU date does (older
    // ones ignored it, so this isn't in tests/shell/dates.sh).
    CHECK_EQ(sh("date -u -d '2023-11-14 friday' +%F"), std::string("2023-11-17\n"));
    CHECK_EQ(sh("date -u -d '2023-11-14 next tuesday' +%F"), std::string("2023-11-21\n"));
    CHECK_EQ(sh("date -u -d '2023-11-14 last tuesday' +%F"), std::string("2023-11-07\n"));
    CHECK_EQ(sh("date -u -d '2023-11-14 tuesday' +%F"), std::string("2023-11-14\n"));
    CHECK_EQ(sh("echo x | xargs -t echo 2>&1"), std::string("echo x\nx\n"));
    sh("rm -rf /t");
}

// Every script in tests/shell runs in nxsh and in the host's real bash, each
// in a fresh folder, and must print the same thing.
// What tests/shell/patch.sh can't check: GNU patch 2.8 changed it.
TEST(nxsh_sed) {
    sh("rm -rf /sd; mkdir -p /sd && cd /sd && printf 'one\\ntwo\\nthree\\n' > f && printf 'x' > g");
    // Hold space, N/P/D, branches, the last line without a newline.
    CHECK_EQ(sh("cd /sd && sed '1!G;h;$!d' f"), std::string("three\ntwo\none\n"));
    CHECK_EQ(sh("cd /sd && sed ':a;N;$!ba;s/\\n/,/g' f"), std::string("one,two,three\n"));
    CHECK_EQ(sh("cd /sd && sed '$!N;P;D' f g"), std::string("one\ntwo\nthree\nx"));
    CHECK_EQ(sh("cd /sd && sed -n '/two/,$p;$=' f"), std::string("two\nthree\n3\n"));
    CHECK_EQ(sh("echo 'hello world' | sed -E 's/(\\w+) (\\w+)/\\u\\2 \\U\\1/'"), std::string("World HELLO\n"));
    CHECK_EQ(sh("echo baaac | sed 's/a*/x/g'"), std::string("xbxcx\n"));
    CHECK_EQ(sh("printf 'a\\tb\\n' | sed -n l"), std::string("a\\tb$\n"));
    // In place, with a backup; w files; errors and their statuses.
    CHECK_EQ(sh("cd /sd && cp f h && sed -i.bak '2d;w out' h && cat h h.bak out"),
             std::string("one\nthree\none\ntwo\nthree\none\nthree\n"));
    CHECK_EQ(sh("sed 's/a/b' 2>&1; echo $?"), std::string("sed: -e expression #1, char 5: unterminated `s' command\n1\n"));
    CHECK_EQ(sh("sed p /sd/none 2>&1; echo $?"), std::string("sed: can't read /sd/none: No such file or directory\n2\n"));
    CHECK_EQ(sh("sed 2q5 /sd/f; echo $?"), std::string("one\ntwo\n5\n"));
    sh("rm -rf /sd");
    // sed -i in every spelling writes the files it is given (and only those).
    for (const char* cmd : {"sed -i s/a/b/ /w/a", "sed -ni.bak p /w/a", "sed --in-place=.o -e p /w/a", "sed -e p -i /w/a",
                            "sed -E -f s.sed -i /w/a"}) {
        nxsh::Analysis a = nxsh::analyze(cmd, "/");
        CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/w/a") != a.write_paths.end());
        CHECK_EQ(a.write_paths.size(), (size_t)1);
    }
    CHECK(nxsh::analyze("sed -n -l 5 p /w/a", "/").write_paths.empty());
}

TEST(nxsh_grep) {
    sh("rm -rf /gr; mkdir -p /gr/t/sub && cd /gr && printf 'one\\ntwo\\nthree\\nfour\\n' > f && printf 'abcd ab\\nfoobar\\nfoo bar\\n' > w"
       " && echo hi > t/a.txt && echo hi > t/sub/b.log");
    // Leftmost-longest, as GNU grep (std::regex would print ab).
    CHECK_EQ(sh("cd /gr && grep -oE 'ab|abcd' w"), std::string("abcd\nab\n"));
    CHECK_EQ(sh("cd /gr && grep -w foo w"), std::string("foo bar\n"));
    CHECK_EQ(sh("cd /gr && grep -c -v o f"), std::string("1\n"));
    // Context, the group separator, -m with trailing context.
    CHECK_EQ(sh("cd /gr && grep -A0 -e one -e three f"), std::string("one\n--\nthree\n"));
    CHECK_EQ(sh("cd /gr && grep -n -m1 -A2 . f"), std::string("1:one\n2-two\n3-three\n"));
    // Binary files: quiet, then one message.
    CHECK_EQ(sh("printf 'x\\0\\ny\\n' | grep y 2>&1; echo $?"), std::string("grep: (standard input): binary file matches\n0\n"));
    // -r with --include; errors and statuses.
    CHECK_EQ(sh("cd /gr && grep -r --include='*.log' hi t"), std::string("t/sub/b.log:hi\n"));
    CHECK_EQ(sh("cd /gr/t && grep -rl hi"), std::string("a.txt\nsub/b.log\n"));
    CHECK_EQ(sh("grep x /gr/none 2>&1; echo $?"), std::string("grep: /gr/none: No such file or directory\n2\n"));
    CHECK_EQ(sh("grep '\\(' /gr/f 2>&1; echo $?"), std::string("grep: Unmatched ( or \\(\n2\n"));
    CHECK_EQ(sh("grep -E '*o' /gr/f 2>&1 | head -1"), std::string("grep: warning: * at start of expression\n"));
    CHECK_EQ(sh("grep --in x 2>&1; echo $?"),
             std::string("grep: option '--in' is ambiguous; possibilities: '--include' '--initial-tab' '--invert-match'\n"
                         "Usage: grep [OPTION]... PATTERNS [FILE]...\nTry 'grep --help' for more information.\n2\n"));
    // -P: lookahead, \K, a leading lookbehind.
    CHECK_EQ(sh("cd /gr && grep -oP 'foo\\Kbar' w"), std::string("bar\n"));
    CHECK_EQ(sh("cd /gr && grep -oP '(?<=foo )\\w+' w"), std::string("bar\n"));
    CHECK_EQ(sh("echo version=1.2.3 | grep -oP 'version=\\K[\\d.]+'"), std::string("1.2.3\n"));
    sh("rm -rf /gr");
}

TEST(nxsh_expr_regex) {
    // GNU expr: POSIX basic syntax, the longest match at the start (Ubuntu's
    // Rust expr, which CI's bash runs, prints 1 here).
    CHECK_EQ(sh("expr ab : 'a\\|ab'"), std::string("2\n"));
    CHECK_EQ(sh("expr xyz : y; echo $?"), std::string("0\n1\n"));
    CHECK_EQ(sh("expr foo.c : '\\(.*\\)\\.c'"), std::string("foo\n"));
}

// node's crypto, on Mbed TLS and JavaScript: each value is host Node 22's.
TEST(nxsh_node_crypto) {
    CHECK_EQ(sh(R"~(node -e '
        const c = require("crypto"), h = (a, d) => c.createHash(a).update(d).digest("hex").slice(0, 16);
        console.log(h("sha256", "abc"), h("sha3-256", "abc"), h("ripemd160", "abc"), h("blake2b512", "abc"), h("sm3", "abc"),
          h("sha512-256", "abc"), c.createHash("shake256", { outputLength: 100 }).update("x").digest("hex").slice(0, 16))
        console.log(c.createHmac("sha512", "key").update("abc").digest("hex").slice(0, 16),
          c.pbkdf2Sync("pw", "salt", 1000, 32, "sha256").toString("hex").slice(0, 16),
          Buffer.from(c.hkdfSync("sha256", "key", "salt", "info", 42)).toString("hex").slice(0, 16),
          c.scryptSync("pw", "salt", 32, { N: 1024 }).toString("hex").slice(0, 16), c.getHashes().length)')~"),
             std::string("ba7816bf8f01cfea 3a985da74fe225b2 8eb208f7e05d987a ba80a53f981c4d0d 66c7f0f462eeedd9 53048e2681941ef9 c851121abe809597\n"
                         "3926a207c8c42b0c 0a38253555ce37f5 9ca0d662557439e3 9f1f8695838e682c 52\n"));
    // Ciphers: block modes, AEADs with their tags, and Node's errors.
    CHECK_EQ(sh(R"~(node -e '
        const c = require("crypto"), key = Buffer.alloc(32, 1), iv = Buffer.alloc(16, 2), out = [];
        for (const a of ["aes-256-cbc", "aes-256-cfb8", "des-ede3-cbc", "chacha20"]) {
          const i = c.getCipherInfo(a), k = key.subarray(0, i.keyLength), v = iv.subarray(0, i.ivLength);
          const e = c.createCipheriv(a, k, v), ct = Buffer.concat([e.update("hello world, this is a test"), e.final()]);
          const d = c.createDecipheriv(a, k, v); out.push(ct.toString("hex").slice(0, 12) + (Buffer.concat([d.update(ct), d.final()]) + "").length) }
        for (const a of ["aes-256-gcm", "aes-128-ccm", "chacha20-poly1305"]) {
          const k = key.subarray(0, c.getCipherInfo(a).keyLength), v = iv.subarray(0, 12), o = { authTagLength: 16 };
          const e = c.createCipheriv(a, k, v, o); e.setAAD(Buffer.from("aad"), { plaintextLength: 5 });
          const ct = Buffer.concat([e.update("hello"), e.final()]); out.push(ct.toString("hex") + e.getAuthTag().toString("hex").slice(0, 8)) }
        try { const d = c.createDecipheriv("aes-128-gcm", key.subarray(0, 16), iv.subarray(0, 12)); d.setAuthTag(Buffer.alloc(16)); d.update("x"); d.final() } catch (e) { out.push(e.message) }
        try { c.createCipheriv("aes-128-cbc", key, iv) } catch (e) { out.push(e.code) }
        console.log(out.join(" "))')~"),
             std::string("9a4ea772fafa27 0a585cc24d3c27 4dfc79f8e17f27 78812770013127 6fb3a52525fdf96a2a 397d4536d6ecc0b407 8e799e42e2e34d2dcd "
                         "Unsupported state or unable to authenticate data ERR_CRYPTO_INVALID_KEYLEN\n"));
    // ARIA, Camellia, SM4, AES-OCB and the CMS key wrap; and OpenSSL's own
    // error stacks for keys its ASN.1 decoder or key decoders turn down.
    CHECK_EQ(sh(R"~(node -e '
        const c = require("crypto"), key = Buffer.alloc(32, 3), iv = Buffer.alloc(16, 4), out = [];
        for (const a of ["aria-256-gcm", "camellia-128-cbc", "sm4-ctr", "aes-128-cbc-hmac-sha256", "id-smime-alg-CMS3DESwrap"]) {
          const i = c.getCipherInfo(a), k = key.subarray(0, i.keyLength), v = iv.subarray(0, i.ivLength || 0);
          const e = c.createCipheriv(a, k, i.ivLength ? v : null), ct = Buffer.concat([e.update(Buffer.alloc(32, 5)), e.final()]);
          out.push(a === "id-smime-alg-CMS3DESwrap" ? ct.length : ct.toString("hex").slice(0, 12)) }
        const e = c.createCipheriv("aes-128-ocb", key.subarray(0, 16), iv.subarray(0, 12), { authTagLength: 12 }); e.setAAD(Buffer.from("a"));
        out.push(Buffer.concat([e.update("hello ocb"), e.final()]).toString("hex") + e.getAuthTag().toString("hex").slice(0, 8), c.getCiphers().length)
        const pem = (l, h) => `-----BEGIN ${l}-----\n${Buffer.from(h, "hex").toString("base64")}\n-----END ${l}-----\n`;
        for (const [l, h] of [["EC PRIVATE KEY", "300b0201010401aaa00306012a"], ["PRIVATE KEY", "3010020100300506032b6570040404020000"], ["PRIVATE KEY", "3010020102300506032b6570040404020000"]]) {
          try { c.createPrivateKey(pem(l, h)) } catch (err) { out.push(err.opensslErrorStack.map((s) => s.split(":")[1]).join("/")) } }
        console.log(out.join(" "))')~"),
             std::string("a7ccc9a26da6 c8c4907fb636 89a87c69c41d b0ea4ac0d25c 48 41281419ac73f54072ad85dd0c 134 "
                         "0688010A/0688010A/068000A8/08080010/08000077/08000081/1E08010C 08000066/1E08010C 06800064/1E08010C\n"));
    // EC keys on other curves through PEM and DER (DER of any type takes
    // any key, as OpenSSL's decoders do), and DER keys that don't read.
    CHECK_EQ(sh(R"~(node -e '
        const c = require("crypto"), out = [];
        for (const crv of ["secp256k1", "brainpoolP256r1", "prime256v1"]) { const k = c.generateKeyPairSync("ec", { namedCurve: crv }).privateKey;
          out.push(c.createPrivateKey(k.export({ type: "pkcs8", format: "pem" })).equals(k) && c.createPrivateKey({ key: k.export({ type: "sec1", format: "der" }), format: "der", type: "pkcs1" }).equals(k)) }
        for (const [h, type] of [["3003020000", "sec1"], ["3003020000", "pkcs8"], ["308105", "pkcs8"]]) {
          try { c.createPrivateKey({ key: Buffer.from(h, "hex"), format: "der", type }) } catch (err) { out.push(err.code + ":" + err.opensslErrorStack.map((s) => s.split(":")[1]).join("/")) } }
        console.log(out.join(" "))')~"),
             std::string("true true true ERR_OSSL_UNSUPPORTED:0688010A/068000DE/0688010A/0688010A/06800066/0680007B/0688010A/068000DE/1E08010C "
                         "ERR_OSSL_ASN1_ILLEGAL_ZERO_CONTENT:0688010A/068000DE ERR_OSSL_ASN1_NOT_ENOUGH_DATA:0680008E\n"));
    // Keys: Ed25519 and X25519 from fixed secrets, RSA of an odd size, PEM
    // encrypted with a passphrase, JWK, and OpenSSL's error for garbage.
    CHECK_EQ(sh(R"~(node -e '
        const c = require("crypto"), jwk = (crv, n) => c.createPrivateKey({ key: { kty: "OKP", crv, d: Buffer.alloc(32, n).toString("base64url"), x: "" }, format: "jwk" });
        const ed = jwk("Ed25519", 5), a = jwk("X25519", 1), b = jwk("X25519", 2);
        console.log(c.sign(null, Buffer.from("abc"), ed).toString("hex").slice(0, 16), c.createPublicKey(ed).export({ format: "jwk" }).x,
          c.diffieHellman({ privateKey: a, publicKey: c.createPublicKey(b) }).toString("hex").slice(0, 16))
        const { privateKey, publicKey } = c.generateKeyPairSync("rsa", { modulusLength: 777 });
        const pem = privateKey.export({ type: "pkcs8", format: "pem", cipher: "aes-256-cbc", passphrase: "pw" });
        const back = c.createPrivateKey({ key: pem, passphrase: "pw" }), s = c.sign("sha256", Buffer.from("m"), back);
        console.log(privateKey.asymmetricKeyDetails.modulusLength, back.equals(privateKey), c.verify("sha256", Buffer.from("m"), publicKey, s),
          c.privateDecrypt(privateKey, c.publicEncrypt(publicKey, Buffer.from("hi"))) + "", pem.split("\n")[0])
        const e = c.createECDH("prime256v1"); e.setPrivateKey(Buffer.alloc(32, 9));
        console.log(e.getPublicKey("hex", "compressed").slice(0, 16), c.createHash("sha256").update(c.getDiffieHellman("modp2").getPrime()).digest("hex").slice(0, 16))
        try { c.createPrivateKey("garbage") } catch (err) { console.log(err.message, err.code) }')~"),
             std::string("6a2d7f916ccfb723 bnoc3Smwt4_ROvTFWY_v9O8qlxZuPKby5Pv8zYBQW_E 2ed76ab549b1e73c\n"
                         "777 true true hi -----BEGIN ENCRYPTED PRIVATE KEY-----\n"
                         "027135fa4fd93a09 3f35a3f5f6c4376a\n"
                         "error:1E08010C:DECODER routines::unsupported ERR_OSSL_UNSUPPORTED\n"));
    // X509Certificate, and Web Crypto.
    CHECK_EQ(sh(R"~(node -e '
        const x = new (require("crypto").X509Certificate)("-----BEGIN CERTIFICATE-----\nMIIC1zCCAn2gAwIBAgIUIaeuPL9pf1nqhqKHRWKe1KYBlY4wCgYIKoZIzj0EAwIw\ncjELMAkGA1UEBhMCRlIxDDAKBgNVBAgMA0lsZTERMA8GA1UECgwIT3JnLCBJbmMx\nCjAIBgNVBAsMAUExCjAIBgNVBAsMAUIxFDASBgNVBAMMC2V4YW1wbGUuY29tMRQw\nEgYJKoZIhvcNAQkBFgVhQGIuYzAeFw0yNjEyMDkwNjAxMTZaFw0yNzAxMDgwNjAx\nMTZaMHIxCzAJBgNVBAYTAkZSMQwwCgYDVQQIDANJbGUxETAPBgNVBAoMCE9yZywg\nSW5jMQowCAYDVQQLDAFBMQowCAYDVQQLDAFCMRQwEgYDVQQDDAtleGFtcGxlLmNv\nbTEUMBIGCSqGSIb3DQEJARYFYUBiLmMwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNC\nAAR76U/zts4RZB+WHgbh1S8C3zdSTrTcRSHQ9kHdj+WJc89tfKuPsPrwC556nLDu\nXXyvnlKjSvp05JaboXNgOvpXo4HwMIHtMB0GA1UdDgQWBBQ47c0ABVvVSf356ypL\n9KJmrHf3tzAfBgNVHSMEGDAWgBQ47c0ABVvVSf356ypL9KJmrHf3tzAPBgNVHRMB\nAf8EBTADAQH/MDcGA1UdEQQwMC6CC2V4YW1wbGUuY29tgggqLmV4Lm9yZ4cECgAA\nAYEFeEB5LnqGCGh0dHA6Ly91MB0GA1UdJQQWMBQGCCsGAQUFBwMBBggrBgEFBQcD\nAjBCBggrBgEFBQcBAQQ2MDQwGQYIKwYBBQUHMAGGDWh0dHA6Ly9vY3NwLngwFwYI\nKwYBBQUHMAKGC2h0dHA6Ly9jYS54MAoGCCqGSM49BAMCA0gAMEUCIQDLUfrFOcFL\n4Sc6xghQMfw+WrLsOYTyCo9mLbrVy4HV0wIgDA8hUBVGy3XWmqRuG5+XeHKIjLNq\nlsGUjJbPqHOl1ms=\n-----END CERTIFICATE-----\n");
        console.log(JSON.stringify(x.subject), x.fingerprint256.slice(0, 20), x.subjectAltName, x.checkHost("a.ex.org"), x.checkIP("10.0.0.1"), x.verify(x.publicKey))')~"),
             std::string("\"C=FR\\nST=Ile\\nO=Org\\\\, Inc\\nOU=A\\nOU=B\\nCN=example.com\\nemailAddress=a@b.c\" E2:4E:E2:4A:9D:E9:F3 "
                         "DNS:example.com, DNS:*.ex.org, IP Address:10.0.0.1, email:x@y.z, URI:http://u *.ex.org 10.0.0.1 true\n"));
    CHECK_EQ(sh(R"~(node -e '
        const { subtle } = crypto, data = new TextEncoder().encode("hello webcrypto"), hx = (b) => Buffer.from(b).toString("hex");
        (async () => {
          const k = await subtle.importKey("raw", new Uint8Array(32).fill(7), "AES-GCM", true, ["encrypt", "decrypt"]);
          const ct = await subtle.encrypt({ name: "AES-GCM", iv: new Uint8Array(12).fill(2), additionalData: data, tagLength: 96 }, k, data);
          const p = await subtle.generateKey({ name: "ECDSA", namedCurve: "P-384" }, true, ["sign", "verify"]);
          const s = await subtle.sign({ name: "ECDSA", hash: "SHA-256" }, p.privateKey, data);
          console.log(hx(await subtle.digest("SHA-256", data)).slice(0, 16), hx(ct).slice(0, 16), await subtle.verify({ name: "ECDSA", hash: "SHA-256" }, p.publicKey, s, data),
            s.byteLength, (await subtle.exportKey("jwk", p.privateKey)).crv)
        })()')~"),
             std::string("627f136ef4dea4c7 72d1856b34cbc242 true 96 P-384\n"));
}

// Brotli: the static tables nxsh makes at first use are Brotli's own (the
// CRC-32 that oc_pack.py took from Brotli's sources), and node's zlib gives
// what Node 22 (Brotli 1.1.0) gives, byte for byte.
TEST(nxsh_node_brotli) {
    const BrotliDictionary* d = BrotliGetDictionary();
    auto crc = [](const void* p, size_t n) { return (unsigned long)crc32(0, (const Bytef*)p, (uInt)n); };
    CHECK(d->data != nullptr);
    if (d->data) CHECK_EQ(crc(d->data, d->data_size), (unsigned long)OC_BROTLI_CRC_DICTIONARY);
    CHECK_EQ(crc(kStaticDictionaryHashWords, sizeof(kStaticDictionaryHashWords)), (unsigned long)OC_BROTLI_CRC_HASH_WORDS);
    CHECK_EQ(crc(kStaticDictionaryHashLengths, sizeof(kStaticDictionaryHashLengths)), (unsigned long)OC_BROTLI_CRC_HASH_LENGTHS);
    CHECK_EQ(crc(kStaticDictionaryBuckets, sizeof(kStaticDictionaryBuckets)), (unsigned long)OC_BROTLI_CRC_BUCKETS);
    CHECK_EQ(crc(kStaticDictionaryWords, sizeof(kStaticDictionaryWords)), (unsigned long)OC_BROTLI_CRC_WORDS);
    CHECK_EQ(sh("node -e '\n" R"~(const zlib = require("zlib");
const crypto = require("crypto");
const C = zlib.constants;
const text = Buffer.from(Array.from({ length: 400 }, (_, i) => "The quick brown fox " + (i * 7919 % 1000) + " jumps over the lazy dog. <div class=\"x\">Hello</div>\n").join(""));
const h = (b) => crypto.createHash("sha256").update(b).digest("hex").slice(0, 16);
const out = [];
for (let q = 0; q <= 11; q++) {
  const c = zlib.brotliCompressSync(text, { params: { [C.BROTLI_PARAM_QUALITY]: q } });
  out.push(q + " " + c.length + " " + h(c) + " " + zlib.brotliDecompressSync(c).equals(text));
}
const t = zlib.brotliCompressSync(text, { params: { [C.BROTLI_PARAM_MODE]: C.BROTLI_MODE_TEXT, [C.BROTLI_PARAM_LGWIN]: 16, [C.BROTLI_PARAM_QUALITY]: 9, [C.BROTLI_PARAM_SIZE_HINT]: text.length } });
out.push("text " + t.length + " " + h(t));
const lw = zlib.brotliCompressSync(text, { params: { [C.BROTLI_PARAM_LARGE_WINDOW]: true, [C.BROTLI_PARAM_LGWIN]: 26, [C.BROTLI_PARAM_QUALITY]: 5 } });
out.push("large " + lw.length + " " + h(lw) + " " + zlib.brotliDecompressSync(lw, { params: { [C.BROTLI_DECODER_PARAM_LARGE_WINDOW]: 1 } }).length);
try { zlib.brotliDecompressSync(lw) } catch (e) { out.push(e.code + " " + e.errno + " " + e.message) }
out.push(zlib.brotliCompressSync("").toString("hex") + " " + zlib.brotliCompressSync("hello hello hello hello").toString("hex"));
for (const x of ["ffffffff", "8f", "3b00", "0b0080780300"]) {
  try { out.push(x + " " + zlib.brotliDecompressSync(Buffer.from(x, "hex")).toString("hex")) } catch (e) { out.push(x + " " + e.code + " " + e.errno + " " + e.message) }
}
try { zlib.brotliDecompressSync(text, { params: { 2: 1 } }) } catch (e) { out.push(e.name + " " + e.code + " " + e.message) }
try { zlib.brotliCompressSync(text, { params: { 9: 1 } }) } catch (e) { out.push(e.name + " " + e.code + " " + e.message) }
try { zlib.brotliCompressSync(text, { params: { 1: "x" } }) } catch (e) { out.push(e.name + " " + e.code) }
// a stream: flushes, then reset (which drops the parameters, as Node does)
const s = zlib.createBrotliCompress({ params: { [C.BROTLI_PARAM_QUALITY]: 4 } });
const parts = [];
s.on("data", (d) => parts.push(d));
s.write(text.subarray(0, 1000));
s.flush(() => {
  out.push("flushed " + parts.length + " " + h(Buffer.concat(parts)));
  s.end(text.subarray(1000), () => {});
});
s.on("end", () => {
  const all = Buffer.concat(parts);
  out.push("stream " + all.length + " " + h(all) + " " + zlib.brotliDecompressSync(all).equals(text));
  const r = zlib.createBrotliCompress({ params: { [C.BROTLI_PARAM_QUALITY]: 1 } });
  r.reset();
  const rp = [];
  r.on("data", (d) => rp.push(d));
  r.on("end", () => {
    out.push("reset " + Buffer.concat(rp).equals(zlib.brotliCompressSync(text)));
    zlib.brotliCompress(text, (e, c) => {
      zlib.brotliDecompress(c, (e2, d) => {
        out.push("async " + c.length + " " + d.equals(text));
        zlib.brotliDecompress(Buffer.from("ffffffff", "hex"), (e3) => {
          out.push("async " + e3.code + " " + e3.errno + " " + Object.keys(e3).join(","));
          const d = zlib.createBrotliDecompress();
          const got = [];
          d.on("data", (x) => got.push(x));
          d.on("end", () => {
            out.push("chunks " + Buffer.concat(got).equals(text));
            console.log(out.join("\n"));
          });
          for (let i = 0; i < c.length; i += 7) d.write(c.subarray(i, i + 7));
          d.end();
        });
      });
    });
  });
  r.end(text);
});)~" "'"),
             std::string(R"~(0 1956 35a0ce3a300c0d36 true
1 964 d5b82155f3af3b3d true
2 774 4347c5f3504f9053 true
3 779 2957ed204b5f4620 true
4 773 da05e8907ffce25a true
5 751 e52ccdef4d99c334 true
6 751 e52ccdef4d99c334 true
7 769 2cae1a6bd9e54c1a true
8 769 2cae1a6bd9e54c1a true
9 766 9787927236e1fe5e true
10 766 513f7cddfdeafd15 true
11 797 3c449a2f7a26b94e true
text 765 8691b82147d7705a
large 753 a58fad4d48b83fa7 30353
ERR__ERROR_FORMAT_WINDOW_BITS -13 Decompression failed
3b 1b1600f88d946ede445586966c206f214f1ce038
ffffffff ERR__ERROR_FORMAT_PADDING_2 -15 Decompression failed
8f Z_BUF_ERROR -5 unexpected end of file
3b00 
0b0080780300 78
Error ERR_ZLIB_INITIALIZATION_FAILED Initialization failed
RangeError ERR_BROTLI_INVALID_PARAM 9 is not a valid Brotli parameter
TypeError ERR_INVALID_ARG_TYPE
flushed 1 115134e2d2d5da24
stream 764 4976670514a591f3 true
reset true
async 797 true
async ERR__ERROR_FORMAT_PADDING_2 -15 errno,code
chunks true
)~"));
}

// Intl for English: NumberFormat (every style, notation, range and part
// as ICU writes them), PluralRules, tag canonicalization with CLDR's
// aliases and supportedValuesOf, against Node 22's output.
TEST(nxsh_node_intl) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [];
const nf = (o, v, l) => new Intl.NumberFormat(l || "en", o).format(v);
out.push([nf({}, 1234567.891), nf({ style: "percent", maximumFractionDigits: 1 }, 0.12345), nf({ style: "currency", currency: "EUR" }, -1234.5), nf({ style: "currency", currency: "JPY", currencyDisplay: "name" }, 1), nf({ style: "currency", currency: "USD", currencySign: "accounting" }, -5), nf({ style: "currency", currency: "CHF", currencyDisplay: "code" }, 3)].join(" | "));
out.push([nf({ style: "unit", unit: "kilometer-per-hour", unitDisplay: "long" }, 1), nf({ style: "unit", unit: "mile-per-gallon" }, 2.5), nf({ notation: "compact" }, 1234567), nf({ notation: "compact", compactDisplay: "long" }, 1500), nf({ notation: "engineering" }, 0.000123), nf({ maximumSignificantDigits: 2, roundingMode: "ceil" }, 1.21), nf({ useGrouping: "min2" }, 1234), nf({}, 12345678901234567890n), nf({}, "1e-7")].join(" | "));
out.push([nf({ style: "currency", currency: "USD" }, -12.5, "en-u-nu-arab"), nf({ style: "percent" }, 0.5, "en-u-nu-arabext"), nf({}, 1234.5, "en-u-nu-thai"), nf({ signDisplay: "exceptZero" }, 0)].join(" | "));
const r = new Intl.NumberFormat("en", { style: "currency", currency: "USD", currencyDisplay: "code" });
out.push([r.formatRange(1, 2), r.formatRange(-1, 2), r.formatRange(3, 3), new Intl.NumberFormat("en", { notation: "compact" }).formatRange(1000, 2000), new Intl.NumberFormat("en", { style: "unit", unit: "kilometer", unitDisplay: "long" }).formatRange(1, 5)].join(" | "));
out.push(r.formatRangeToParts(1, 2).map((p) => p.type + ":" + p.source + ":" + p.value).join(","));
out.push(new Intl.NumberFormat("en", { style: "unit", unit: "percent-per-second" }).formatToParts(-1.5).map((p) => p.type + ":" + p.value).join(","));
const pr = new Intl.PluralRules("en"), po = new Intl.PluralRules("en", { type: "ordinal" });
out.push([0, 1, 2, 3, 11, 21, 22, 23, 1.5].map((n) => pr.select(n) + "/" + po.select(n)).join(" "));
out.push(JSON.stringify(Intl.getCanonicalLocales(["EN-us", "iw", "sh-RS", "sgn-GR", "en-SU", "uk-SU", "art-lojban", "en-u-ca-islamicc-ks-primary", "EN-latn-US-POSIX", "en-u-tz-japan", "en-u-rg-cn11"])));
for (const t of ["en_US", "en-u", "x-private"]) try { Intl.getCanonicalLocales(t) } catch (e) { out.push(e.name + ": " + e.message) }
out.push(["calendar", "collation", "currency", "numberingSystem", "timeZone", "unit"].map((k) => Intl.supportedValuesOf(k).length).join(" "));
out.push(JSON.stringify(new Intl.NumberFormat("en-US", { style: "currency", currency: "usd", notation: "scientific" }).resolvedOptions()));
out.push([(1234.5).toLocaleString(), (5n).toLocaleString("en", { style: "percent" }), Intl.NumberFormat.length, Object.prototype.toString.call(Intl)].join(" | "));
try { new Intl.NumberFormat("en", { style: "unit", unit: "parsec" }) } catch (e) { out.push(e.name + ": " + e.message) }
try { new Intl.PluralRules("en").select(1n) } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));)~" "'"),
             std::string(R"~(1,234,567.891 | 12.3% | -€1,234.50 | 1 Japanese yen | ($5.00) | CHF 3.00
1 kilometer per hour | 2.5 mpg | 1.2M | 1.5 thousand | 123E-6 | 1.3 | 1234 | 12,345,678,901,234,567,890 | 0
؜-١٢٫٥٠ $ | ۵۰٪ | ๑,๒๓๔.๕ | 0
USD 1.00–2.00 | -USD 1.00 – USD 2.00 | ~USD 3.00 | 1K – 2K | 1–5 kilometers
currency:shared:USD,literal:startRange: ,integer:startRange:1,decimal:startRange:.,fraction:shared:00,literal:endRange:–,integer:endRange:2,decimal:endRange:.,fraction:shared:00
minusSign:-,integer:1,decimal:.,fraction:5,unit:%
other/other one/one other/two other/few other/other other/one other/two other/few other/other
["en-US","he","sr-Latn-RS","gss","en-RU","uk-UA","jbo","en-u-ca-islamic-civil-ks-level1","en-Latn-US-u-va-posix","en-u-tz-jptyo","en-u-rg-cnbj"]
RangeError: Incorrect locale information provided
RangeError: Invalid language tag: en-u
RangeError: Incorrect locale information provided
18 12 162 78 418 45
{"locale":"en-US","numberingSystem":"latn","style":"currency","currency":"USD","currencyDisplay":"symbol","currencySign":"standard","minimumIntegerDigits":1,"minimumFractionDigits":2,"maximumFractionDigits":2,"useGrouping":"auto","notation":"scientific","signDisplay":"auto","roundingIncrement":1,"roundingMode":"halfExpand","roundingPriority":"auto","trailingZeroDisplay":"auto"}
1,234.5 | 500% | 0 | [object Intl]
RangeError: Invalid unit argument for Intl.NumberFormat() 'parsec'
TypeError: Cannot convert a BigInt value to a number
)~"));
}

// Intl.DateTimeFormat and Date's local time, as Node 22 gives them (TZ set
// in nxsh's environment: Date follows it to the second).
TEST(nxsh_node_intl_dtf) {
    CHECK_EQ(sh("TZ=Europe/Paris node -e '\n" R"~(const out = [], d = Date.UTC(2024, 2, 10, 9, 5, 7, 89);
const f = (o, l) => new Intl.DateTimeFormat(l || "en", { timeZone: "America/New_York", ...o });
out.push([f({}).format(d), f({ dateStyle: "full", timeStyle: "long" }).format(d), f({ dateStyle: "medium", timeStyle: "short", timeZone: "Asia/Kolkata" }).format(d), f({ weekday: "short", month: "long", day: "numeric", hour: "2-digit", minute: "2-digit", hourCycle: "h23" }).format(d)].join(" | "));
out.push([f({ year: "2-digit", month: "narrow", era: "short", timeZoneName: "longGeneric" }).format(d), f({ hour: "numeric", dayPeriod: "long", timeZone: "Europe/London" }).format(d), f({ second: "numeric", fractionalSecondDigits: 2 }).format(d), f({ timeStyle: "full", timeZone: "+05:30" }).format(d), f({ timeStyle: "short" }, "en-u-hc-h11-nu-arab").format(d)].join(" | "));
out.push(f({ dateStyle: "long", timeStyle: "medium" }).formatToParts(d).map((p) => p.type + ":" + p.value).join(","));
const r = f({ month: "short", day: "numeric", hour: "numeric", minute: "numeric" });
out.push([r.formatRange(d, d + 3600e3), r.formatRange(d, d + 40 * 86400e3), f({ year: "numeric", month: "long" }).formatRange(d, d + 400 * 86400e3), f({ dateStyle: "short" }).formatRange(d, d + 1000)].join(" | "));
out.push(r.formatRangeToParts(d, d + 7200e3).map((p) => p.type + ":" + p.source[0] + ":" + p.value).join(","));
out.push(JSON.stringify(f({ hour12: false, timeStyle: "short" }, "en-US-u-hc-h12").resolvedOptions()));
out.push(JSON.stringify(f({ weekday: "long", hour: "numeric", timeZone: "etc/gmt+5" }).resolvedOptions()));
out.push([new Date(d).toLocaleString("en-US", { timeZone: "Australia/Lord_Howe" }), new Date(d).toLocaleDateString(undefined, { timeZone: "Pacific/Chatham", month: "long" }), new Date(d).toLocaleTimeString("en", { timeZone: "UTC", timeZoneName: "short" }), new Date(-1e14).toLocaleString("en", { timeZone: "Europe/Paris", timeZoneName: "long" }), new Date(2.5e14).toLocaleString("en", { timeZone: "America/Denver", timeZoneName: "longGeneric" })].join(" | "));
out.push([new Date(d).toString(), new Date(Date.UTC(1900, 0, 1)).toTimeString(), new Date(NaN).toLocaleString(), f({}).format().length > 7, typeof Intl.DateTimeFormat().format(), Intl.DateTimeFormat.supportedLocalesOf(["en-US", "en-u-hc-h23"]).join()].join(" | "));
for (const g of [() => f({ timeZone: "Mars/Base" }), () => f({ dateStyle: "short", hour: "numeric" }), () => f({}).format(1e20), () => new Date(d).toLocaleDateString("en", { timeStyle: "short" }), () => Intl.DateTimeFormat.prototype.resolvedOptions.call(5)])
  try { g(); out.push("no error") } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));
process.env.TZ = "America/Detroit";
console.log([new Date(1800, 0, 1).getTime(), new Date(Date.UTC(1800, 0, 1)).getTimezoneOffset(), new Date(2024, 2, 10, 2, 30).toString(), new Date(2024, 10, 3, 1, 30).toString(), new Date(1960, 3, 20).toString()].join(" | "));)~" "'"),
             std::string(R"~(3/10/2024 | Sunday, March 10, 2024 at 5:05:07 AM EDT | Mar 10, 2024, 2:35 PM | Sun, March 10 at 05:05
M 24 AD, Eastern Time | 9 in the morning | 7.08 | 2:35:07 PM GMT+05:30 | ٥:٠٥ AM
month:March,literal: ,day:10,literal:, ,year:2024,literal: at ,hour:5,literal::,minute:05,literal::,second:07,literal: ,dayPeriod:AM
Mar 10, 5:05 – 6:05 AM | Mar 10, 5:05 AM – Apr 19, 5:05 AM | March 2024 – April 2025 | 3/10/24
month:s:Mar,literal:s: ,day:s:10,literal:s:, ,hour:s:5,literal:s::,minute:s:05,literal:s: – ,hour:e:7,literal:e::,minute:e:05,literal:s: ,dayPeriod:s:AM
{"locale":"en-US","calendar":"gregory","numberingSystem":"latn","timeZone":"America/New_York","hourCycle":"h23","hour12":false,"timeStyle":"short"}
{"locale":"en","calendar":"gregory","numberingSystem":"latn","timeZone":"Etc/GMT+5","hourCycle":"h12","hour12":true,"weekday":"long","hour":"numeric"}
3/10/2024, 8:05:07 PM | March | 9:05:07 AM UTC | 2/15/1200, 2:22:41 PM GMT+00:09:21 | 3/8/9892, 5:26:40 AM Mountain Time
Sun Mar 10 2024 10:05:07 GMT+0100 (Central European Standard Time) | 00:09:21 GMT+0009 (Central European Standard Time) | Invalid Date | true | string | en-US,en-u-hc-h23
RangeError: Invalid time zone specified: Mars/Base
TypeError: Invalid option : option
RangeError: Invalid time value
TypeError: Invalid option : timeStyle
TypeError: Method Intl.DateTimeFormat.prototype.resolvedOptions called on incompatible receiver 5
-5364642469000 | 332 | Sun Mar 10 2024 03:30:00 GMT-0400 (Eastern Daylight Time) | Sun Nov 03 2024 01:30:00 GMT-0400 (Eastern Daylight Time) | Wed Apr 20 1960 00:00:00 GMT-0500 (Eastern Daylight Time)
)~"));
}

// Intl.Collator and localeCompare: the root collation order, as Node 22 sorts.
TEST(nxsh_node_intl_collator) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [], C = (o) => new Intl.Collator("en", o).compare;
const words = ["résumé", "resume", "Resume", "résume", "re-sume", "re sume", "RESUME", "rèsumé", "ñu", "nu", "Nu", "ñ", "n", "æon", "aeon", "Æon", "straße", "strasse", "Strasse", "file10", "file2", "file02", "File1", "ǅx", "dzx", "Dzx", "ıi", "Ii", "İi", "€5", "$5", "5", "½", "①", "Ⅸ", "9", "", " ", "-", "_", "ab", "Ωmega", "omega", "Ωμέγα", "яблоко", "Яблоко", "ёж", "еж", "😀", "😃", "a😀", "ｆｕｌｌ", "full", "ﬁle", "file"];
for (const o of [{}, { sensitivity: "base" }, { sensitivity: "accent" }, { sensitivity: "case" }, { numeric: true }, { caseFirst: "upper" }, { ignorePunctuation: true }])
  out.push(words.slice().sort(C(o)).join("|"));
out.push(["a".localeCompare("B"), "a".localeCompare("á", undefined, { sensitivity: "base" }), "Z".localeCompare("a", "en-u-kf-upper"), "10".localeCompare("9", "en-u-kn"), "x".localeCompare(), String.prototype.localeCompare.length].join(" "));
out.push(JSON.stringify(new Intl.Collator("en-US-u-kn-kf-lower", { sensitivity: "accent", usage: "search" }).resolvedOptions()));
out.push(JSON.stringify(Intl.Collator().resolvedOptions()) + " " + Intl.Collator.length + " " + new Intl.Collator().compare.length + " " + Object.prototype.toString.call(new Intl.Collator()));
for (const f of [() => new Intl.Collator("en", { usage: "x" }), () => new Intl.Collator("en", { collation: "!" }), () => Intl.Collator.prototype.resolvedOptions.call(1), () => String.prototype.localeCompare.call(undefined, "a")])
  try { f(); out.push("no error") } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));)~" "'"),
             std::string(R"~(| |_|-|😀|😃|$5|€5|①|½|5|9|a😀|ab|aeon|æon|Æon|dzx|Dzx|ǅx|file|ﬁle|file02|File1|file10|file2|full|ｆｕｌｌ|Ii|İi|Ⅸ|ıi|n|ñ|nu|Nu|ñu|omega|re sume|re-sume|resume|Resume|RESUME|résume|résumé|rèsumé|strasse|Strasse|straße|Ωmega|Ωμέγα|еж|ёж|яблоко|Яблоко
| |_|-|😀|😃|$5|€5|①|½|5|9|a😀|ab|æon|aeon|Æon|ǅx|dzx|Dzx|ﬁle|file|file02|File1|file10|file2|ｆｕｌｌ|full|Ii|İi|Ⅸ|ıi|ñ|n|ñu|nu|Nu|omega|re sume|re-sume|résumé|resume|Resume|résume|RESUME|rèsumé|straße|strasse|Strasse|Ωmega|Ωμέγα|ёж|еж|яблоко|Яблоко
| |_|-|😀|😃|$5|€5|①|½|5|9|a😀|ab|aeon|æon|Æon|dzx|Dzx|ǅx|ﬁle|file|file02|File1|file10|file2|ｆｕｌｌ|full|Ii|İi|Ⅸ|ıi|n|ñ|nu|Nu|ñu|omega|re sume|re-sume|resume|Resume|RESUME|résume|résumé|rèsumé|strasse|Strasse|straße|Ωmega|Ωμέγα|еж|ёж|яблоко|Яблоко
| |_|-|😀|😃|$5|€5|①|½|5|9|a😀|ab|æon|aeon|Æon|dzx|ǅx|Dzx|ﬁle|file|file02|File1|file10|file2|ｆｕｌｌ|full|Ii|İi|Ⅸ|ıi|ñ|n|ñu|nu|Nu|omega|re sume|re-sume|résumé|resume|résume|rèsumé|Resume|RESUME|straße|strasse|Strasse|Ωmega|Ωμέγα|ёж|еж|яблоко|Яблоко
| |_|-|😀|😃|$5|€5|5|9|①|½|a😀|ab|aeon|æon|Æon|dzx|Dzx|ǅx|file|ﬁle|File1|file2|file02|file10|full|ｆｕｌｌ|Ii|İi|Ⅸ|ıi|n|ñ|nu|Nu|ñu|omega|re sume|re-sume|resume|Resume|RESUME|résume|résumé|rèsumé|strasse|Strasse|straße|Ωmega|Ωμέγα|еж|ёж|яблоко|Яблоко
| |_|-|😀|😃|$5|€5|①|½|5|9|a😀|ab|aeon|Æon|æon|Dzx|dzx|ǅx|file|ﬁle|file02|File1|file10|file2|full|ｆｕｌｌ|Ii|İi|Ⅸ|ıi|n|ñ|Nu|nu|ñu|omega|re sume|re-sume|RESUME|Resume|resume|résume|résumé|rèsumé|Strasse|strasse|straße|Ωmega|Ωμέγα|еж|ёж|Яблоко|яблоко
| |-|_|😀|😃|$5|€5|①|½|5|9|a😀|ab|aeon|æon|Æon|dzx|Dzx|ǅx|file|ﬁle|file02|File1|file10|file2|full|ｆｕｌｌ|Ii|İi|Ⅸ|ıi|n|ñ|nu|Nu|ñu|omega|resume|re-sume|re sume|Resume|RESUME|résume|résumé|rèsumé|strasse|Strasse|straße|Ωmega|Ωμέγα|еж|ёж|яблоко|Яблоко
-1 0 1 1 1 1
{"locale":"en-US-u-kf-lower-kn","usage":"search","sensitivity":"accent","ignorePunctuation":false,"collation":"default","numeric":true,"caseFirst":"lower"}
{"locale":"en-US","usage":"sort","sensitivity":"variant","ignorePunctuation":false,"collation":"default","numeric":false,"caseFirst":"false"} 0 2 [object Intl.Collator]
RangeError: Value x out of range for Intl.Collator options property usage
RangeError: Invalid collation : !
TypeError: Method Intl.Collator.prototype.resolvedOptions called on incompatible receiver 1
TypeError: String.prototype.localeCompare called on null or undefined
)~"));
}

TEST(nxsh_node_intl_segmenter) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [], S = (g, s) => [...new Intl.Segmenter("en", { granularity: g }).segment(s)].map((x) => x.segment + (x.isWordLike ? "*" : "")).join("|");
out.push(S("word", "Hello, world! It\u0027s 3.14 and 1,000 e-mail a_b x.y 😀👍🏽 🇫🇷 can\u0027t ア カタカナ 한국어 שָׁלוֹם״א"));
out.push(JSON.stringify(S("grapheme", "e\u0301🇫🇷🇩🇪👨\u200d👩\u200d👧क्षि\r\nx\u1100\u1161\u11a8")));
out.push(S("sentence", "Hello world. This is Mr. Smith! Is it? Yes... \"Quoted.\" Next one.\nNew para. e.g. this etc. 3.14 is pi."));
const segs = new Intl.Segmenter(undefined, { granularity: "word" }).segment("ab cd");
out.push(JSON.stringify(segs.containing(3)) + " " + segs.containing(5) + " " + JSON.stringify(segs.containing(-0.5)) + " " + JSON.stringify(new Intl.Segmenter().resolvedOptions()));
const it = segs[Symbol.iterator]();
out.push(JSON.stringify(it.next()) + " " + Object.prototype.toString.call(it) + " " + Object.prototype.toString.call(segs) + " " + typeof it[Symbol.iterator] + " " + Intl.Segmenter.length);
for (const f of [() => Intl.Segmenter(), () => new Intl.Segmenter("en", { granularity: "line" }), () => new Intl.Segmenter("en", null), () => Intl.Segmenter.prototype.segment.call({}, "x"), () => segs.containing.call({}, 1)])
  try { f(); out.push("no error") } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));)~" "'"),
             std::string(R"~(Hello*|,| |world*|!| |It's*| |3.14*| |and*| |1,000*| |e*|-|mail*| |a_b*| |x.y*| |😀|👍🏽| |🇫🇷| |can't*| |ア*| |カタカナ*| |한국어*| |שָׁלוֹם״א*
"é|🇫🇷|🇩🇪|👨‍👩‍👧|क्षि|\r\n|x|각"
Hello world. |This is Mr. |Smith! |Is it? |Yes... |"Quoted." |Next one.
|New para. e.g. this etc. |3.14 is pi.
{"segment":"cd","index":3,"input":"ab cd","isWordLike":true} undefined {"segment":"ab","index":0,"input":"ab cd","isWordLike":true} {"locale":"en-US","granularity":"grapheme"}
{"value":{"segment":"ab","index":0,"input":"ab cd","isWordLike":true},"done":false} [object Segmenter String Iterator] [object Object] function 0
TypeError: Constructor Intl.Segmenter requires 'new'
RangeError: Value line out of range for Intl.Segmenter options property granularity
TypeError: invalid_argument
TypeError: Method Intl.Segmenter.prototype.segment called on incompatible receiver #<Object>
TypeError: Method %Segments.prototype%.containing called on incompatible receiver #<Object>
)~"));
}

TEST(nxsh_node_intl_lists_and_relative_time) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [];
for (const type of ["conjunction", "disjunction", "unit"]) for (const style of ["long", "short", "narrow"])
  out.push(type + " " + style + ": " + new Intl.ListFormat("en", { type, style }).format(["A", "B", "C"]) + " / " + new Intl.ListFormat("en", { type, style }).format(["A", "B"]));
out.push(JSON.stringify(new Intl.ListFormat().formatToParts(["x", "y", "z"])) + " " + JSON.stringify(new Intl.ListFormat().resolvedOptions()));
for (const style of ["long", "short", "narrow"]) for (const numeric of ["always", "auto"]) {
  const f = new Intl.RelativeTimeFormat("en", { style, numeric });
  out.push(style + " " + numeric + ": " + [[-1, "day"], [0, "day"], [1, "days"], [-0, "second"], [2, "quarter"], [-3.5, "month"], [1234.5, "hour"], [-1, "year"], [1, "week"], [0, "minute"]].map(([v, u]) => f.format(v, u)).join(", "));
}
out.push(JSON.stringify(new Intl.RelativeTimeFormat("en-u-nu-thai").formatToParts(-1234.5, "days")) + " " + JSON.stringify(new Intl.RelativeTimeFormat().resolvedOptions()));
for (const f of [() => Intl.ListFormat(), () => new Intl.ListFormat().format([1]), () => new Intl.ListFormat().format(5), () => new Intl.RelativeTimeFormat().format(1, "decade"), () => new Intl.RelativeTimeFormat().format(NaN, "day"), () => new Intl.RelativeTimeFormat("en", { numeric: "x" })])
  try { f(); out.push("no error") } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));)~" "'"),
             std::string(R"~(conjunction long: A, B, and C / A and B
conjunction short: A, B, & C / A & B
conjunction narrow: A, B, C / A, B
disjunction long: A, B, or C / A or B
disjunction short: A, B, or C / A or B
disjunction narrow: A, B, or C / A or B
unit long: A, B, C / A, B
unit short: A, B, C / A, B
unit narrow: A B C / A B
[{"type":"element","value":"x"},{"type":"literal","value":", "},{"type":"element","value":"y"},{"type":"literal","value":", and "},{"type":"element","value":"z"}] {"locale":"en-US","type":"conjunction","style":"long"}
long always: 1 day ago, in 0 days, in 1 day, 0 seconds ago, in 2 quarters, 3.5 months ago, in 1,234.5 hours, 1 year ago, in 1 week, in 0 minutes
long auto: yesterday, today, tomorrow, now, in 2 quarters, 3.5 months ago, in 1,234.5 hours, last year, next week, this minute
short always: 1 day ago, in 0 days, in 1 day, 0 sec. ago, in 2 qtrs., 3.5 mo. ago, in 1,234.5 hr., 1 yr. ago, in 1 wk., in 0 min.
short auto: yesterday, today, tomorrow, now, in 2 qtrs., 3.5 mo. ago, in 1,234.5 hr., last yr., next wk., this minute
narrow always: 1d ago, in 0d, in 1d, 0s ago, in 2q, 3.5mo ago, in 1,234.5h, 1y ago, in 1w, in 0m
narrow auto: yesterday, today, tomorrow, now, in 2q, 3.5mo ago, in 1,234.5h, last yr., next wk., this minute
[{"type":"integer","value":"๑","unit":"day"},{"type":"group","value":",","unit":"day"},{"type":"integer","value":"๒๓๔","unit":"day"},{"type":"decimal","value":".","unit":"day"},{"type":"fraction","value":"๕","unit":"day"},{"type":"literal","value":" days ago"}] {"locale":"en-US","style":"long","numeric":"always","numberingSystem":"latn"}
TypeError: Constructor Intl.ListFormat requires 'new'
TypeError: Iterable yielded 1 which is not a string
TypeError: number 5 is not iterable (cannot read property Symbol(Symbol.iterator))
RangeError: Invalid unit argument for Intl.RelativeTimeFormat.prototype.format() 'decade'
RangeError: Value need to be finite number for Intl.RelativeTimeFormat.prototype.format()
RangeError: Value x out of range for Intl.RelativeTimeFormat options property numeric
)~"));
}

TEST(nxsh_node_intl_locale) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [];
for (const t of ["en", "en-GB", "fr-CA", "zh-TW", "zh-Hant", "sr-ME", "und", "und-FR", "und-Cyrl", "ar-EG", "fa", "ja-JP-u-ca-japanese-hc-h11", "de-DE-1996-u-co-phonebk-x-a", "und-Latn-RU", "sh", "iw-IL", "en-u-fw-mon-rg-gbzzzz", "pa-Arab", "xx-FR"]) {
  const l = new Intl.Locale(t);
  out.push([t, String(l), String(l.maximize()), String(l.minimize()), l.language, l.script, l.region, l.baseName, l.calendar, l.hourCycle, l.numeric, l.calendars, l.collations, l.hourCycles, l.numberingSystems, l.textInfo.direction, JSON.stringify(l.weekInfo), (l.timeZones || []).join("+")].join(" "));
}
out.push(String(new Intl.Locale("en", { region: "gb", script: "latn", calendar: "islamicc", numeric: true, caseFirst: "upper", hourCycle: "h23", numberingSystem: "arab", collation: "emoji" })));
out.push(String(new Intl.Locale(new Intl.Locale("fr-CA"), { language: "iw" })) + " " + Intl.getCanonicalLocales(new Intl.Locale("EN-us")) + " " + new Intl.NumberFormat(new Intl.Locale("en-u-nu-thai")).format(12) + " " + Object.prototype.toString.call(new Intl.Locale("en")) + " " + Intl.Locale.length);
for (const f of [() => Intl.Locale("en"), () => new Intl.Locale(), () => new Intl.Locale(""), () => new Intl.Locale("en", { region: "1" }), () => new Intl.Locale("en", { hourCycle: "h25" }), () => Intl.Locale.prototype.maximize.call({})])
  try { f(); out.push("no error") } catch (e) { out.push(e.name + ": " + e.message) }
console.log(out.join("\n"));)~" "'"),
             std::string(R"~(en en en-Latn-US en en   en   false gregory emoji,eor h12 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} 
en-GB en-GB en-Latn-GB en-GB en  GB en-GB   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} Europe/London
fr-CA fr-CA fr-Latn-CA fr-CA fr  CA fr-CA   false gregory emoji,eor h23 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} America/Blanc-Sablon+America/Cambridge_Bay+America/Coral_Harbour+America/Creston+America/Dawson+America/Dawson_Creek+America/Edmonton+America/Fort_Nelson+America/Glace_Bay+America/Goose_Bay+America/Halifax+America/Inuvik+America/Iqaluit+America/Moncton+America/Rankin_Inlet+America/Regina+America/Resolute+America/St_Johns+America/Swift_Current+America/Toronto+America/Vancouver+America/Whitehorse+America/Winnipeg
zh-TW zh-TW zh-Hant-TW zh-TW zh  TW zh-TW   false gregory,roc,chinese emoji,eor,pinyin,stroke,unihan,zhuyin h12 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} Asia/Taipei
zh-Hant zh-Hant zh-Hant-TW zh-TW zh Hant  zh-Hant   false gregory,roc,chinese emoji,eor,pinyin,stroke,unihan,zhuyin h12 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} 
sr-ME sr-ME sr-Latn-ME sr-ME sr  ME sr-ME   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":1} Europe/Podgorica
und und en-Latn-US en    und   false gregory emoji,eor h12 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} 
und-FR und-FR fr-Latn-FR fr   FR und-FR   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} Europe/Paris
und-Cyrl und-Cyrl ru-Cyrl-RU ru  Cyrl  und-Cyrl   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} 
ar-EG ar-EG ar-Arab-EG ar ar  EG ar-EG   false gregory,coptic,islamic,islamic-civil,islamic-tbla compat,emoji,eor h12 arab rtl {"firstDay":6,"weekend":[5,6],"minimalDays":1} Africa/Cairo
fa fa fa-Arab-IR fa fa   fa   false persian,gregory,islamic,islamic-civil,islamic-tbla emoji,eor h23 arabext rtl {"firstDay":6,"weekend":[5],"minimalDays":1} 
ja-JP-u-ca-japanese-hc-h11 ja-JP-u-ca-japanese-hc-h11 ja-Jpan-JP-u-ca-japanese-hc-h11 ja-u-ca-japanese-hc-h11 ja  JP ja-JP japanese h11 false japanese emoji,eor,unihan h11 latn ltr {"firstDay":7,"weekend":[6,7],"minimalDays":1} Asia/Tokyo
de-DE-1996-u-co-phonebk-x-a de-DE-1996-u-co-phonebk-x-a de-Latn-DE-1996-u-co-phonebk-x-a de-1996-u-co-phonebk-x-a de  DE de-DE-1996   false gregory phonebk h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} Europe/Berlin+Europe/Busingen
und-Latn-RU und-Latn-RU krl-Latn-RU krl  Latn RU und-Latn-RU   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} Asia/Anadyr+Asia/Barnaul+Asia/Chita+Asia/Irkutsk+Asia/Kamchatka+Asia/Khandyga+Asia/Krasnoyarsk+Asia/Magadan+Asia/Novokuznetsk+Asia/Novosibirsk+Asia/Omsk+Asia/Sakhalin+Asia/Srednekolymsk+Asia/Tomsk+Asia/Ust-Nera+Asia/Vladivostok+Asia/Yakutsk+Asia/Yekaterinburg+Europe/Astrakhan+Europe/Kaliningrad+Europe/Kirov+Europe/Moscow+Europe/Samara+Europe/Saratov+Europe/Ulyanovsk+Europe/Volgograd
sh sr-Latn sr-Latn-RS sr-Latn sr Latn  sr-Latn   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":1} 
iw-IL he-IL he-Hebr-IL he he  IL he-IL   false gregory,hebrew,islamic,islamic-civil,islamic-tbla emoji,eor h23 latn rtl {"firstDay":7,"weekend":[5,6],"minimalDays":1} Asia/Jerusalem
en-u-fw-mon-rg-gbzzzz en-u-fw-mon-rg-gbzzzz en-Latn-US-u-fw-mon-rg-gbzzzz en-u-fw-mon-rg-gbzzzz en   en   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} 
pa-Arab pa-Arab pa-Arab-PK pa-PK pa Arab  pa-Arab   false gregory,islamic,islamic-civil,islamic-tbla emoji,eor h12 arabext rtl {"firstDay":7,"weekend":[6,7],"minimalDays":1} 
xx-FR xx-FR xx-FR xx-FR xx  FR xx-FR   false gregory emoji,eor h23 latn ltr {"firstDay":1,"weekend":[6,7],"minimalDays":4} Europe/Paris
en-Latn-GB-u-ca-islamic-civil-co-emoji-hc-h23-kf-upper-kn-nu-arab
he-CA en-US ๑๒ [object Intl.Locale] 1
TypeError: Constructor Intl.Locale requires 'new'
TypeError: First argument to Intl.Locale constructor can't be empty or missing
RangeError: First argument to Intl.Locale constructor can't be empty or missing
RangeError: Incorrect locale information provided
RangeError: Value h25 out of range for locale options property hourCycle
TypeError: Method Intl.Locale.prototype.maximize called on incompatible receiver #<Object>
)~"));
}

TEST(nxsh_node_wasm) {
    CHECK_EQ(sh("node -e '\n" R"~(const out = [];
const leb = (n) => { const o = []; do { let b = n & 0x7f; n >>>= 7; if (n) b |= 0x80; o.push(b); } while (n); return o; };
const vec = (xs) => [...leb(xs.length), ...xs.flat()];
const sec = (id, b) => [id, ...leb(b.length), ...b];
const name = (s) => [s.length, ...[...s].map((c) => c.charCodeAt(0))];
const I32 = 0x7f, I64 = 0x7e, F64 = 0x7c, EXT = 0x6f;
function mod(o) {
  const b = [0, 0x61, 0x73, 0x6d, 1, 0, 0, 0];
  if (o.types) b.push(...sec(1, vec(o.types.map(([p, r]) => [0x60, ...vec(p), ...vec(r)]))));
  if (o.imports) b.push(...sec(2, vec(o.imports.map(([m, n, d]) => [...name(m), ...name(n), ...d]))));
  if (o.funcs) b.push(...sec(3, vec(o.funcs.map((f) => leb(f.type)))));
  if (o.tables) b.push(...sec(4, vec(o.tables)));
  if (o.mems) b.push(...sec(5, vec(o.mems)));
  if (o.tags) b.push(...sec(13, vec(o.tags)));
  if (o.globals) b.push(...sec(6, vec(o.globals)));
  if (o.exports) b.push(...sec(7, vec(o.exports.map(([n, k, i]) => [...name(n), k, i]))));
  if (o.elems) b.push(...sec(9, vec(o.elems)));
  if (o.funcs) b.push(...sec(10, vec(o.funcs.map((f) => { const c = [0, ...f.code, 0x0b]; return [...leb(c.length), ...c]; }))));
  if (o.datas) b.push(...sec(11, vec(o.datas)));
  return new Uint8Array(b);
}
const W = WebAssembly;
const t = (label, f) => { try { const r = f(); out.push(label + " " + (typeof r === "bigint" ? r + "n" : String(r))); } catch (e) { out.push(label + " " + e.name + ": " + e.message); } };
const m = new W.Module(mod({
  types: [[[I32, I32], [I32]], [[I64], [I64]], [[I32], []], [[], [I32, F64]], [[EXT], [EXT]]],
  imports: [["env", "log", [0, 2]]],
  funcs: [{ type: 0, code: [0x20, 0, 0x20, 1, 0x6a] }, { type: 1, code: [0x20, 0, 0x42, 3, 0x7e] },
    { type: 0, code: [0x20, 0, 0x20, 1, 0x6d] }, { type: 2, code: [0x20, 0, 0x10, 0] }, { type: 3, code: [0x41, 7, 0x44, 0, 0, 0, 0, 0, 0, 0xf8, 0x3f] },
    { type: 4, code: [0x20, 0] }, { type: 0, code: [0x00] }],
  tables: [[0x70, 0, 2]], mems: [[1, 1, 3]], globals: [[I32, 1, 0x41, 5, 0x0b]],
  exports: [["add", 0, 1], ["mul3", 0, 2], ["div", 0, 3], ["call", 0, 4], ["two", 0, 5], ["id", 0, 6], ["boom", 0, 7], ["mem", 2, 0], ["tab", 1, 0], ["g", 3, 0]],
  elems: [[0, 0x41, 0, 0x0b, ...vec([[1], [3]])]],
  datas: [[0, 0x41, 8, 0x0b, ...vec([[104], [105]])]],
}));
t("imports", () => JSON.stringify(W.Module.imports(m)));
t("exports", () => W.Module.exports(m).map((e) => e.name + ":" + e.kind).join(","));
const logged = [];
const inst = new W.Instance(m, { env: { log: (x) => logged.push(x) } });
const e = inst.exports;
t("add", () => e.add(2, 40) + " " + e.add("5", 1.9) + " " + e.add(2147483647, 1));
t("mul3", () => e.mul3(-5n) + "n " + e.mul3(2n ** 63n));
t("mul3 number", () => e.mul3(5));
t("call", () => (e.call(9), logged.join()));
t("two", () => JSON.stringify(e.two()));
t("id", () => { const o = {}; return e.id(o) === o && Object.is(e.id(-0), -0) && e.id(null) === null; });
t("div", () => e.div(7, 2));
t("div0", () => e.div(1, 0));
t("overflow", () => e.div(-2147483648, -1));
t("boom", () => { try { e.boom(); } catch (x) { return (x instanceof W.RuntimeError) + " " + x.message; } });
t("names", () => [e.add.name, e.add.length, e.add === inst.exports.add, Object.isFrozen(e), Object.getPrototypeOf(e)].join(" "));
t("table", () => [e.tab.length, e.tab.get(0) === e.add, e.tab.get(1) === e.div, e.tab.get(1)(6, 3)].join(" "));
t("table oob", () => e.tab.get(5));
const b = e.mem.buffer;
t("memory", () => [b.byteLength, String.fromCharCode(...new Uint8Array(b, 8, 2)), e.mem.grow(1), b.byteLength, e.mem.buffer.byteLength].join(" "));
t("memory max", () => e.mem.grow(5));
t("global", () => { e.g.value = 12; return e.g.value + " " + e.g; });
t("link", () => new W.Instance(m, { env: { log: 5 } }));
t("link2", () => new W.Instance(m, {}));
t("compile", () => new W.Module(new Uint8Array([0, 0x61, 0x73, 0x6d, 2, 0, 0, 0])));
t("validate", () => W.validate(mod({})) + " " + W.validate(new Uint8Array(4)));
const tag = new W.Tag({ parameters: ["i32", "externref"] });
const ex = new W.Exception(tag, [42, "x"]);
t("exception", () => [ex.is(tag), ex.getArg(tag, 0), ex.getArg(tag, 1), ex instanceof Error, Object.prototype.toString.call(ex)].join(" "));
t("rethrow", () => { const i = new W.Instance(new W.Module(mod({ types: [[[], []]], imports: [["m", "f", [0, 0]]], funcs: [{ type: 0, code: [0x10, 0] }], exports: [["f", 0, 1]] })), { m: { f() { throw ex; } } }); try { i.exports.f(); } catch (x) { return x.is(tag) + " " + x.getArg(tag, 0); } });
t("js error through wasm", () => { const err = new Error("mine"); const i = new W.Instance(new W.Module(mod({ types: [[[], []]], imports: [["m", "f", [0, 0]]], funcs: [{ type: 0, code: [0x10, 0] }], exports: [["f", 0, 1]] })), { m: { f() { throw err; } } }); try { i.exports.f(); } catch (x) { return x === err; } });
t("ctor", () => W.Memory({ initial: 1 }));
t("tostring", () => [Object.prototype.toString.call(W), Object.prototype.toString.call(e.mem), Object.keys(W).join()].join(" "));
W.instantiate(mod({ types: [[[], [I32]]], funcs: [{ type: 0, code: [0x41, 9] }], exports: [["n", 0, 0]] })).then(({ module, instance }) => {
  out.push("async " + (module instanceof W.Module) + " " + instance.exports.n());
  console.log(out.join("\n"));
});)~" "'"),
             std::string(R"~(imports [{"module":"env","name":"log","kind":"function"}]
exports add:function,mul3:function,div:function,call:function,two:function,id:function,boom:function,mem:memory,tab:table,g:global
add 42 6 -2147483648
mul3 -15n -9223372036854775808
mul3 number TypeError: Cannot convert 5 to a BigInt
call 9
two [7,1.5]
id true
div 3
div0 RuntimeError: divide by zero
overflow RuntimeError: divide result unrepresentable
boom true unreachable
names 1 2 true true 
table 2 true true 2
table oob RangeError: WebAssembly.Table.get(): invalid index 5 into funcref table of size 2
memory 65536 hi 1 0 131072
memory max RangeError: WebAssembly.Memory.grow(): Maximum memory size exceeded
global 12 12
link LinkError: WebAssembly.Instance(): Import #0 module="env" function="log": function import requires a callable
link2 TypeError: WebAssembly.Instance(): Import #0 module="env": module is not an object or function
compile CompileError: WebAssembly.Module(): expected version 01 00 00 00, found 02 00 00 00 @+4
validate true false
exception true 42 x false [object WebAssembly.Exception]
rethrow true 42
js error through wasm true
ctor TypeError: WebAssembly.Memory(): WebAssembly.Memory must be invoked with 'new'
tostring [object WebAssembly] [object WebAssembly.Memory] compile,validate,instantiate,compileStreaming,instantiateStreaming
async true 9
)~"));
}

TEST(nxsh_node_wasi) {
    CHECK_EQ(sh("node --no-warnings -e '\n" R"~(const { WASI } = require("wasi");
const leb = (n) => { const o = []; do { let b = n & 0x7f; n >>>= 7; if (n) b |= 0x80; o.push(b); } while (n); return o; };
const vec = (xs) => [...leb(xs.length), ...xs.flat()];
const sec = (id, b) => [id, ...leb(b.length), ...b];
const name = (s) => [s.length, ...[...s].map((c) => c.charCodeAt(0))];
const I32 = 0x7f, P = "wasi_snapshot_preview1";
const code = [0x41, 1, 0x41, 0, 0x41, 1, 0x41, 8, 0x10, 0, 0x1a, 0x41, 32, 0x41, 36, 0x10, 1, 0x1a, 0x41, 32, 0x28, 2, 0, 0x10, 2];
const body = [0, ...code, 0x0b];
const bytes = new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
  ...sec(1, vec([[0x60, ...vec([I32, I32, I32, I32]), ...vec([I32])], [0x60, ...vec([I32, I32]), ...vec([I32])], [0x60, ...vec([I32]), 0], [0x60, 0, 0]])),
  ...sec(2, vec([[...name(P), ...name("fd_write"), 0, 0], [...name(P), ...name("args_sizes_get"), 0, 1], [...name(P), ...name("proc_exit"), 0, 2]])),
  ...sec(3, vec([[3]])), ...sec(5, vec([[0, 1]])),
  ...sec(7, vec([[...name("memory"), 2, 0], [...name("_start"), 0, 3]])),
  ...sec(10, vec([[...leb(body.length), ...body]])),
  ...sec(11, vec([[0, 0x41, 0, 0x0b, ...vec([[16], [0], [0], [0], [6], [0], [0], [0]])], [0, 0x41, 16, 0x0b, ...vec([..."hello\n"].map((c) => [c.charCodeAt(0)]))]])),
]);
const wasi = new WASI({ version: "preview1", args: ["a", "b", "c"] });
const instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), wasi.getImportObject());
console.log("exit", wasi.start(instance));
try { wasi.start(instance); } catch (e) { console.log(e.code, e.message); }
try { new WASI({ version: "preview1" }).start({ exports: { _start() {} } }); } catch (e) { console.log(e.code, e.message); }
const w = new WASI({ version: "unstable" });
console.log(Object.keys(w.getImportObject()), Object.keys(w.wasiImport).length, w.wasiImport.fd_write.name, w.wasiImport.fd_write.length, w.wasiImport.proc_exit.name);)~" "'"),
             std::string(R"~(hello
exit 3
ERR_WASI_ALREADY_STARTED WASI instance has already started
ERR_INVALID_ARG_TYPE "instance.exports.memory" property must be a WebAssembly.Memory object
[ 'wasi_unstable' ] 46 bound fd_write 4 bound wasiReturnOnProcExit
)~"));
}

// Workers: each on a thread of its own, with messages, ports sent between
// threads, SharedArrayBuffers, Atomics.wait and notify, uncaught errors,
// terminate() and BroadcastChannel (expected: host Node 22's output).
TEST(nxsh_node_worker) {
    CHECK_EQ(sh("node -e '\n" R"~(const { Worker, MessageChannel, BroadcastChannel, receiveMessageOnPort } = require("worker_threads");
const once = (e, ev) => new Promise((r) => e.once(ev, r));
const sab = new SharedArrayBuffer(8);
const ia = new Int32Array(sab);
const code = `
const { parentPort, workerData, threadId, isMainThread } = require("worker_threads");
Atomics.store(new Int32Array(workerData.sab), 0, 7);
console.log("worker says hi", isMainThread);
parentPort.postMessage({ threadId, n: workerData.n * 2, map: new Map([[1, "a"]]) });
parentPort.once("message", ({ port }) => { port.postMessage("via port"); port.close(); });
`;
(async () => {
  const w = new Worker(code, { eval: true, workerData: { sab, n: 21 }, argv: ["a"] });
  const exited = once(w, "exit");
  console.log(await once(w, "message"));
  const { port1, port2 } = new MessageChannel();
  w.postMessage({ port: port2 }, [port2]);
  console.log(await once(port1, "message"));
  console.log("exit", await exited, Atomics.load(ia, 0), w.threadId);
  const e = new Worker("const x = 1;\nthrow Object.assign(new RangeError(\"bad\"), { code: \"E_BAD\" })", { eval: true });
  e.on("error", (err) => console.log(err.name, err.message, err.code, err.stack.split("\n").slice(0, 3)));
  console.log("exit", await once(e, "exit"));
  const t = new Worker("Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0)", { eval: true });
  await once(t, "online");
  console.log("terminated", await t.terminate(), t.threadId);
  const s = new Int32Array(new SharedArrayBuffer(4));
  const { port1: a, port2: b } = new MessageChannel();
  const sy = new Worker("const { workerData: { b, s } } = require(\"worker_threads\"); b.postMessage([1, 2n]); Atomics.store(s, 0, 1); Atomics.notify(s, 0)", { eval: true, workerData: { b, s }, transferList: [b] });
  console.log(Atomics.wait(s, 0, 0, 5000) !== "timed-out", receiveMessageOnPort(a));
  await once(sy, "exit");
  const bc = new BroadcastChannel("ch");
  const got = new Promise((r) => bc.addEventListener("message", r, { once: true }));
  new Worker("const c = new BroadcastChannel(\"ch\"); c.postMessage({ hi: 1 }); c.close()", { eval: true }).on("exit", () => {});
  console.log((await got).data);
  bc.close();
  try { new Worker("x.js"); } catch (err) { console.log(err.code); }
  try { new Worker("1", { eval: true, workerData: Symbol() }); } catch (err) { console.log(err.name, err.message); }
})();
)~" "'"), std::string(R"~(worker says hi false
{ threadId: 1, n: 42, map: Map(1) { 1 => 'a' } }
via port
exit 0 7 -1
RangeError bad E_BAD [
  '[worker eval]:2',
  'throw Object.assign(new RangeError("bad"), { code: "E_BAD" })',
  '^'
]
exit 1
terminated 1 -1
true { message: [ 1, 2n ] }
{ hi: 1 }
ERR_WORKER_PATH
DataCloneError Symbol() could not be cloned.
)~"));
}

// tls: the Finished messages, the signature algorithms a server shares with
// its client (OpenSSL's names), a server's TLS 1.3 sessions ('newSession'),
// and a session of a version the client no longer allows left out.
TEST(nxsh_node_tls_handshake_details) {
    CHECK_EQ(sh("node -e '\n" R"~(const tls = require("tls");
const key = `-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgpt+JtDDmTRrz6txg
D2h6t3pwO9AkLVz8iukTgFLQMpChRANCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+
W2/VvLuJnxGXQc5op240yUGYMh5jtb5EoUYtL+CBnpWrvMA5fDEghCSb
-----END PRIVATE KEY-----`, cert = `-----BEGIN CERTIFICATE-----
MIIBmzCCAUGgAwIBAgIUCEu88S7pqPu/BhUB+pa/RMzBYLAwCgYIKoZIzj0EAwIw
FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwOTA1MDY1N1oYDzIxMjYxMTE1
MDUwNjU3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+W2/VvLuJnxGXQc5op240yUGY
Mh5jtb5EoUYtL+CBnpWrvMA5fDEghCSbo28wbTAdBgNVHQ4EFgQUA6AO5aXivNtN
G1qVNzt6nWXYH9AwHwYDVR0jBBgwFoAUA6AO5aXivNtNG1qVNzt6nWXYH9AwDwYD
VR0TAQH/BAUwAwEB/zAaBgNVHREEEzARgglsb2NhbGhvc3SHBH8AAAEwCgYIKoZI
zj0EAwIDSAAwRQIgUUXuIOejiFve+PlEw4pUVnKtzp7IPFwy9wvzDRfVkF0CIQCF
zUCok8YvMVIrJ5uYA0I9WGZ6bZt+D5hXR6ydDoqSfw==
-----END CERTIFICATE-----`;
const out = [];
const sessions = new Map();
const server = tls.createServer({ key, cert });
server.on("newSession", (id, data, cb) => { out.push("newSession " + id.length + " " + (data.length > 0)); sessions.set(id.toString("hex"), data); cb(); });
server.on("resumeSession", (id, cb) => cb(null, sessions.get(id.toString("hex")) || null));
let peer;
server.on("secureConnection", (s) => {
  out.push("server " + s.getFinished().length + " " + s.getPeerFinished().length + " " + s.isSessionReused() + " " + s.getSharedSigalgs().join());
  peer = s;
  s.end("hi");
});
server.listen(0, () => {
  const port = server.address().port;
  const c = tls.connect({ port, ca: cert, servername: "localhost" }, () => {
    out.push("client " + c.getFinished().length + " " + c.getSharedSigalgs().length);
  });
  let session;
  c.on("session", (s) => { session = s; });
  c.on("data", () => {});
  c.on("end", () => {
    out.push("same " + c.getFinished().equals(peer.getPeerFinished()) + " " + c.getPeerFinished().equals(peer.getFinished()));
    const c2 = tls.connect({ port, ca: cert, servername: "localhost", session, maxVersion: "TLSv1.2" }, () => {
      out.push("tls12 " + c2.getFinished().length + " " + c2.getPeerFinished().length);
    });
    c2.on("data", () => {});
    c2.on("end", () => {
      const c3 = tls.connect({ port, ca: cert, servername: "localhost", session }, () => out.push("resumed " + c3.isSessionReused()));
      c3.on("data", () => {});
      c3.on("end", () => setTimeout(() => { server.close(); console.log(out.join("\n")); }, 50));
    });
  });
});)~" "'"),
             std::string(R"~(client 48 0
server 48 48 false ECDSA+SHA256,ECDSA+SHA384,ECDSA+SHA512,RSA-PSS+SHA512,RSA-PSS+SHA384,RSA-PSS+SHA256,RSA+SHA512,RSA+SHA384,RSA+SHA256
newSession 32 true
newSession 32 true
same true true
server 12 12 false ECDSA+SHA256,ECDSA+SHA384,ECDSA+SHA512,RSA+SHA512,RSA+SHA384,RSA+SHA256
tls12 12 12
resumed true
server 48 48 true 
)~"));
}

// crypto: Ed448 (RFC 8032's test vector for a one-byte message).
TEST(nxsh_node_crypto_ed448) {
    CHECK_EQ(sh("node -e '\n" R"~(const crypto = require("crypto");
const seed = Buffer.from("c4eab05d357007c632f3dbb48489924d552b08fe0c353a0d4a1f00acda2c463afbea67c5e8d2877c5e3bc397a659949ef8021e954e0a12274e", "hex");
const key = crypto.createPrivateKey({ key: Buffer.concat([Buffer.from("3047020100300506032b6571043b0439", "hex"), seed]), format: "der", type: "pkcs8" });
const pub = crypto.createPublicKey(key);
console.log(pub.export({ format: "jwk" }).x);
const msg = Buffer.from("03", "hex");
const sig = crypto.sign(null, msg, key);
console.log(sig.toString("hex"));
console.log(crypto.verify(null, msg, pub, sig), crypto.verify(null, Buffer.from("04", "hex"), pub, sig), crypto.verify(null, msg, pub, sig.subarray(1)));
const { publicKey, privateKey } = crypto.generateKeyPairSync("ed448");
const s = crypto.sign(null, Buffer.from("hi"), privateKey);
console.log(s.length, crypto.verify(null, Buffer.from("hi"), publicKey, s), privateKey.asymmetricKeyType);)~" "'"),
             std::string(R"~(Q7oo9DDN_0Vq5TFUX37NCsg0pV2TWMA3K_oMbGeYwIZq6gHrAHQoArhDjqTLghacI1FgYntMOpSA
26b8f91727bd62897af15e41eb43c377efb9c610d48f2335cb0bd0087810f4352541b143c4b981b7e18f62de8ccdf633fc1bf037ab7cd779805e0dbcc0aae1cbcee1afb2e027df36bc04dcecbf154336c19f0af7e0a6472905e799f1953d2a0ff3348ab21aa4adafd1d234441cf807c03a00
true false false
114 true ed448
)~"));
}

// crypto: the curves OpenSSL has and Mbed TLS has not (binary ones with a
// trinomial, a pentanomial and an even degree, small prime ones, brainpool
// twists), and compressed points on secp224k1 and P-224 (as WTLS 12): ECDH,
// ECDSA and keys against host Node's numbers.
TEST(nxsh_node_crypto_more_curves) {
    CHECK_EQ(sh("node -e '\n" R"~(const crypto = require("crypto");
const H = (h) => Buffer.from(h, "hex");
const v = {
  "secp112r1": ["98d72af562ed8636488588298001", "03a3ab24df8b51b439dab59aea409d", "3032301006072a8648ce3d020106052b81040006031e00043f42eef2c5301d3f78c1b6198715196fc98e19d89e0bcae9e05f65a1", "3021020e60218871940a4b125eabb5d08227020f00c268261d65398f2c0c4bce5d4945"],
  "sect163k1": ["0113c4a6c81a08c01ff92c715847ad9ffc6da8487c", "0302e018ea8fee5d158d648e762d17a1f51a3b78a78a", "3040301006072a8648ce3d020106052b81040001032c0004009e8348d83ffc76d0234b76278ae4fd1a989553a7020c82151f2936e094e821c120b5ce567c070866c1", "302e021500f0cdd0b88427405e79ecdaa9390454a65cb68a9c021501c2bdf966bb97827e6bc38c8f665c26daf14d6e21"],
  "c2pnb176v1": ["52eedb3786f40a41ee85923fda26884aa846055b", "026e025a1cd7aba6b3d81d71347d501f6c4f4d01150a62", "3045301306072a8648ce3d020106082a8648ce3d030004032e00046ac33ca10df161e04eb3563b7d980691169f51976693492ea794dae41cf00dd406fbcc1fd0e3ec22e8919aa8", "302d021415e271b0ee35e1e365462d63bff2308ea73f8a57021500c0276524944f9b8c08ae8116b149c286ae3c8a9f"],
  "c2tnb191v1": ["33972ca463574a95903033581310059bc8860be8b8bd6a67", "026b466058eee149f3686ad7e1878d79517f816920c1917831", "3049301306072a8648ce3d020106082a8648ce3d030005033200044fa9786ccab35fd13d1cb38c7562ada753b07fc4421ba83d6a5023b65f945e37bb54622a7acde072b32d16a58bc31def", "30340218345d425687749853910de35cb10676c39795aa3327c6a916021812eb44d5bd4ccd644961f02be1e3af2c7bf3547178be516f"],
  "secp224k1": ["9e15f999b4df49a8f08f376d489680a7bee360999f23f30a3e98b7", "0266d7244bb662b74d31fe655775114385b9224936c32577cc1251cba1", "304e301006072a8648ce3d020106052b81040020033a0004edc7808577bb7234dd5e5d3d63886d118340a29b7d76fb35b6220dd1d0e5ce52bad9c0bcc31c1492fdc6bf33731e9e124c32f099e55c89f1", "303c021c3652a003c069d96614ac9aa41deecf7018601ff07717f116b155ab5e021c1961f559349ae39681c131316c709fb1dbf9406e7e924a8733d8807a"],
  "wap-wsg-idm-ecid-wtls12": ["01e631261b766667c04fdd49762bade856e32cd2a4d23911f07bb1c4", "034f7bc4238e075303f6ee74ab5c124f736016838b33398f1535db58a0", "304e301006072a8648ce3d02010605672b01040c033a0004cb09e70bc9a3b94d9c7f0984de9bd377d8b4c05ba1e8ce30d6f4337b26c0cc05bb05c7c415ead0b6b9764a9f0e20ffe9d88776bfce7d90da", "303d021c6e0dd2de29caa9095c90f419f1b682def0235224f366ce5f3de695b6021d00a0da089b933dbfd7f19aa4662a46a4bb3ac0a3761dfac4349bfa23df"],
  "brainpoolP160t1": ["3f592c979fae3a2b68c2500cfbc33b9b85393d29", "02cb085a35df9ab670ce964620e3fb4c60309c8bea", "3042301406072a8648ce3d020106092b2403030208010102032a0004b0b3ef3ba409c99640fda96291f08f6bfb6b117e5456a0fc8179f04fe43f3205b98e35927d725692", "302c0214258f3b681fdaa2c172baff6b3286417e263a6abe02145805243eebbe50314b7a1bdabeaa7515a88b06ad"],
};
for (const [name, [d, peer, spki, sig]] of Object.entries(v)) {
  const x = crypto.createECDH(name);
  x.setPrivateKey(d, "hex");
  const pub = crypto.createPublicKey({ key: H(spki), format: "der", type: "spki" });
  const k = crypto.generateKeyPairSync("ec", { namedCurve: name });
  const s = crypto.sign("sha384", Buffer.from("m"), k.privateKey);
  console.log(name, x.getPublicKey("hex", "compressed"), x.getPublicKey("hex", "hybrid").slice(0, 4), x.computeSecret(peer, "hex", "hex"),
    crypto.verify("sha256", Buffer.from("the message"), pub, H(sig)), crypto.verify("sha384", Buffer.from("m"), k.publicKey, s),
    pub.asymmetricKeyDetails.namedCurve, crypto.createPublicKey(k.privateKey).export({ format: "der", type: "spki" }).length);
}
console.log(crypto.getCurves().length, crypto.getCurves().includes("sect571r1"));
try { crypto.generateKeyPairSync("ec", { namedCurve: "Oakley-EC2N-3" }).publicKey.export({ format: "der", type: "spki" }); } catch (e) { console.log(e.code); }
console.log(crypto.generateKeyPairSync("ec", { namedCurve: "K-163" }).privateKey.asymmetricKeyDetails.namedCurve);)~" "'"),
             std::string(R"~(secp112r1 0203334a89f066b7ef31e90a9c0ff1 0603 4122e77b7b4086d6eb3ef0aac72c true true secp112r1 52
sect163k1 03043a11661d6d0f393fa8bb5d463545f10317cc3302 0704 01e593217c183a6a58c0ff7673558c81de404bf410 true true sect163k1 66
c2pnb176v1 035c644fbabe739a4b969486dbb94899aa91ecbf7f57a7 075c fa6d0d11c8876896d55d2aeb16bf1e4377543f1c88e1 true true c2pnb176v1 71
c2tnb191v1 0358eb8b277f93e0cc5b6fb792213be9fa7d9ffd8076d684b1 0758 35426bf6f0167232c51278d7d1f37fde4ff93c771633444f true true c2tnb191v1 75
secp224k1 0354c0a4a7b3013e1c92b0b4cfbeffbb083e0bce453cac87433831cfa8 0754 4ad7b42097a53191d7da9a50c5d7650fce636d71c4fdd4af86dd3796 true true secp224k1 80
wap-wsg-idm-ecid-wtls12 03116d7600afd26998a9393aad3bbc0a54bd930ef60f0647be07d0d8e8 0711 029ed20480789372fd486db773ba99b5d4fe708b74345788867cafc7 true true wap-wsg-idm-ecid-wtls12 80
brainpoolP160t1 029bd6709baf21a019ee0e767a261580d7660971d5 069b 857ad813c5ff893d55d345ae0789224762d399b2 true true brainpoolP160t1 68
82 true
ERR_OSSL_MISSING_OID
sect163k1
)~"));
}

TEST(nxsh_node) {
    CHECK_EQ(sh(R"~(node -e 'console.log(1 + 1, typeof require("tls").connect, typeof require("https").get)')~"),
             std::string("2 function function\n"));
    // vm: contexts of their own, and a timeout no try/catch stops.
    CHECK_EQ(sh(R"~(node -e '
        const vm = require("vm"); const c = vm.createContext({ a: 1 });
        vm.runInContext("var b = a + 1; function f() { return b * 2 }", c);
        let t; try { vm.runInNewContext("for (;;) try { for (;;); } catch {}", {}, { timeout: 20 }) } catch (e) { t = e.code }
        console.log(c.b, c.f(), vm.runInNewContext("[]") instanceof Array, t)')~"),
             std::string("2 4 false ERR_SCRIPT_EXECUTION_TIMEOUT\n"));
    // v8's wire format, byte for byte; AsyncLocalStorage across timers,
    // awaits and ticks; a domain catching a timer's throw.
    CHECK_EQ(sh(R"~(node -e '
        const v8 = require("v8");
        console.log(v8.serialize({ a: [1, 2], s: "\u20ac" }).toString("hex"), v8.deserialize(v8.serialize(new Map([[1, 2n]]))).get(1))')~"),
             std::string("ff0f6f2201614102490249042400022201736302ac207b02 2n\n"));
    CHECK_EQ(sh(R"~(node -e '
        const { AsyncLocalStorage } = require("async_hooks"); const als = new AsyncLocalStorage(); const out = [];
        als.run(7, () => { setTimeout(async () => { out.push(als.getStore()); await null; out.push(als.getStore());
          process.nextTick(() => { out.push(als.getStore()); console.log(out.join(), als.getStore()) }) }, 1) });
        out.push(String(als.getStore()))')~"),
             std::string("undefined,7,7,7 7\n"));
    CHECK_EQ(sh(R"~(node -e '
        const d = require("domain").create(); d.on("error", (e) => console.log("caught", e.message));
        d.run(() => setTimeout(() => { throw new Error("late") }, 1))')~"),
             std::string("caught late\n"));
    // Ports in one thread: messages from the loop, a moved buffer, a moved port.
    CHECK_EQ(sh(R"~(node -e '
        const { MessageChannel, receiveMessageOnPort } = require("worker_threads");
        const a = new MessageChannel(), b = new MessageChannel(), buf = new ArrayBuffer(4);
        a.port2.on("message", (m) => { m.port.once("message", (x) => { console.log(m.n, buf.byteLength, x); a.port2.close(); m.port.close(); }); });
        a.port1.postMessage({ n: 1, buf, port: b.port1 }, [buf, b.port1]);
        b.port2.postMessage("moved");
        const c = new MessageChannel(); c.port1.postMessage([2]); console.log(receiveMessageOnPort(c.port2).message[0], receiveMessageOnPort(c.port2))')~"),
             std::string("2 undefined\n1 0 moved\n"));
    // node -i: Node's REPL on what stdin gives, multi-line input and errors included.
    CHECK_EQ(sh("printf 'let a = {x: 1}\\nfunction f() {\\nreturn a.x + 1\\n}\\nf()\\nthrow new Error(\"no\")\\n_\\n' | node -i | cat"),
             std::string("Welcome to Node.js v22.23.5.\nType \".help\" for more information.\n"
                         "> undefined\n> ... ... undefined\n> 2\n> Uncaught Error: no\n> 2\n> "));
    // process.exit() in a promise job ends the program, not the promise.
    CHECK_EQ(sh(R"~(node -e 'Promise.resolve().then(() => { console.log("bye"); process.exit(3) }).catch(() => console.log("caught"))'; echo $?)~"),
             std::string("bye\n3\n"));
    CHECK_EQ(sh(R"~(node -e '
        const h2 = require("http2"), util = require("util"), m = require("module");
        console.log(h2.getPackedSettings({ enablePush: false, maxConcurrentStreams: 5 }).toString("hex"), JSON.stringify(util.diff("abc", "abd")),
          typeof m._resolveLookupPaths, m._nodeModulePaths("/a/b").length, require("cluster").isPrimary, require("wasi").WASI.name)' 2>/dev/null)~"),
             std::string("000200000000000300000005 [[0,\"a\"],[0,\"b\"],[1,\"c\"],[-1,\"d\"]] function 3 true WASI\n"));
    // WebSocket: undici's client over http's upgrade, against a server written here.
    CHECK_EQ(sh("node -e '\n" R"~(const http = require("http"), crypto = require("crypto");
const srv = http.createServer().on("upgrade", (req, s) => {
  const k = crypto.createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  s.write("HTTP/1.1 101 OK\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + k + "\r\n\r\n");
  s.on("data", (d) => {
    const m = Buffer.from(d.subarray(6).map((b, i) => b ^ d[2 + (i & 3)]));
    if ((d[0] & 15) === 8) s.end(Buffer.concat([Buffer.from([0x88, m.length]), m]));
    else s.write(Buffer.concat([Buffer.from([0x81, m.length]), Buffer.from(m.toString().toUpperCase())]));
  });
}).listen(0, () => {
  const ws = new WebSocket("ws://127.0.0.1:" + srv.address().port);
  ws.onopen = () => ws.send("hi");
  ws.onmessage = (e) => { console.log(e.data, ws.readyState); ws.close(4000, "done"); };
  ws.onclose = (e) => { console.log(e.code, e.reason, e.wasClean, ws.readyState); srv.close(); };
  const bad = new WebSocket("ws://127.0.0.1:1");
  bad.onerror = (e) => console.log(e.message);
  try { new WebSocket("ftp://x") } catch (e) { console.log(e.name, e.message) }
});)~" "'"),
             std::string("SyntaxError Expected a ws: or wss: protocol, got ftp:\n"
                         "Received network error or non-101 status code.\nHI 1\n4000 done true 3\n"));
    // A class called without new is named as V8 names it: from its source.
    CHECK_EQ(sh(R"~(node -e 'class A {}; Object.defineProperty(A, "name", { value: "Z" }); try { A() } catch (e) { console.log(e.message) }')~"),
             std::string("Class constructor A cannot be invoked without 'new'\n"));
    CHECK_EQ(sh(R"~(node -e 'const z = require("zlib"); console.log(z.gunzipSync(z.gzipSync("hi")).toString())')~"),
             std::string("hi\n"));
    // A server and a client on the console's sockets, in one script.
    CHECK_EQ(sh(R"~(node -e '
const http = require("http");
const srv = http.createServer((q, r) => r.end(q.method + " " + q.url));
srv.listen(0, "127.0.0.1", () => {
  http.get({ port: srv.address().port, host: "127.0.0.1", path: "/x?y=1" }, (res) => {
    let b = ""; res.on("data", (c) => b += c);
    res.on("end", () => { console.log(res.statusCode, b); srv.close(); });
  });
});')~"),
             std::string("200 GET /x?y=1\n"));
    // http2 on nghttp2: streams, a big body each way, trailers, a push,
    // a reset, a ping; then the compat API and the errors.
    CHECK_EQ(sh("node -e '\n" R"~(const h2 = require("http2");
const out = [];
const srv = h2.createServer();
srv.on("stream", (s, h) => {
  if (h[":path"] === "/echo") { const c = []; s.on("data", (d) => c.push(d)); s.on("end", () => { const b = Buffer.concat(c); s.respond({ ":status": 200 }); s.end(b.length + ":" + b.subarray(0, 3)); }); return; }
  if (h[":path"] === "/tr") { s.respond({ ":status": 200 }, { waitForTrailers: true }); s.on("wantTrailers", () => s.sendTrailers({ "x-t": "done" })); s.end("body"); return; }
  if (h[":path"] === "/push") { s.pushStream({ ":path": "/p.css" }, (e, p) => { p.respond({ ":status": 200 }); p.end("css"); s.respond({ ":status": 200 }); s.end("main"); }); return; }
  if (h[":path"] === "/rst") { s.on("error", (e) => out.push("srv " + e.code)); s.close(h2.constants.NGHTTP2_INTERNAL_ERROR); return; }
  s.respond({ ":status": 201, "x-a": h["x-a"] }); s.end("hello " + h[":method"]);
});
srv.listen(0, async () => {
  const c = h2.connect("http://127.0.0.1:" + srv.address().port);
  const req = (h, body) => new Promise((ok) => {
    const r = c.request(h); let b = "", hd, tr;
    r.on("response", (x) => hd = x); r.on("trailers", (x) => tr = x);
    r.on("data", (d) => b += d); r.on("error", (e) => out.push(e.code));
    r.on("close", () => ok([hd && hd[":status"], hd && hd["x-a"], b, tr && tr["x-t"], r.rstCode]));
    if (body) r.end(body); else r.end();
  });
  c.on("stream", (p, h) => { let b = ""; p.on("data", (d) => b += d); p.on("end", () => out.push("push " + h[":path"] + " " + b)); });
  out.push(JSON.stringify(await req({ ":path": "/", "x-a": "1" })));
  out.push(JSON.stringify(await req({ ":path": "/echo", ":method": "POST" }, Buffer.alloc(300000, "abc"))));
  out.push(JSON.stringify(await req({ ":path": "/tr" })));
  out.push(JSON.stringify(await req({ ":path": "/push" })));
  out.push(JSON.stringify(await req({ ":path": "/rst" })));
  c.ping(Buffer.from("12345678"), (e, ms, p) => {
    out.push("ping " + p);
    c.close(() => srv.close(() => console.log(out.join("\n"))));
  });
});)~" "'"),
             std::string("[201,\"1\",\"hello GET\",null,0]\n"
                         "[200,null,\"300000:abc\",null,0]\n"
                         "[200,null,\"body\",\"done\",0]\n"
                         "[200,null,\"main\",null,0]\n"
                         "push /p.css css\n"
                         "srv ERR_HTTP2_STREAM_ERROR\n"
                         "ERR_HTTP2_STREAM_ERROR\n"
                         "[null,null,\"\",null,2]\n"
                         "ping 12345678\n"));
    CHECK_EQ(sh("node -e '\n" R"~(const h2 = require("http2");
const srv = h2.createServer((req, res) => {
  res.setHeader("x-m", req.method); res.writeHead(202, { "content-type": "text/plain" });
  res.end(req.url + " " + req.httpVersion + " " + req.headers["user-agent"]);
});
srv.listen(0, () => {
  const c = h2.connect("http://localhost:" + srv.address().port, () => {
    try { c.request({ ":path": "/", "connection": "x" }) } catch (e) { console.log(e.code) }
    const r = c.request({ ":path": "/a?b", "user-agent": "t" });
    r.setEncoding("utf8"); let b = "";
    r.on("response", (h) => console.log(h[":status"], h["x-m"], h["content-type"]));
    r.on("data", (d) => b += d);
    r.on("end", () => {
      console.log(b, c.state.streamCount === undefined, typeof c.remoteSettings.initialWindowSize, c.alpnProtocol, c.encrypted);
      c.close(); srv.close();
      h2.connect("http://127.0.0.1:1").on("error", (e) => console.log(e.code, e.syscall));
    });
  });
});)~" "'"),
             std::string("ERR_HTTP2_INVALID_CONNECTION_HEADERS\n"
                         "202 GET text/plain\n"
                         "/a?b 2.0 t true number h2c false\n"
                         "ECONNREFUSED connect\n"));
    // tls on Mbed TLS: a server and a client with ALPN, https, http2 over TLS
    // (h2), the handshake's errors as OpenSSL words them, a session resumed.
    CHECK_EQ(sh("node -e '\n" R"~(const tls = require("tls"), https = require("https"), h2 = require("http2");
const key = `-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgpt+JtDDmTRrz6txg
D2h6t3pwO9AkLVz8iukTgFLQMpChRANCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+
W2/VvLuJnxGXQc5op240yUGYMh5jtb5EoUYtL+CBnpWrvMA5fDEghCSb
-----END PRIVATE KEY-----`, cert = `-----BEGIN CERTIFICATE-----
MIIBmzCCAUGgAwIBAgIUCEu88S7pqPu/BhUB+pa/RMzBYLAwCgYIKoZIzj0EAwIw
FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwOTA1MDY1N1oYDzIxMjYxMTE1
MDUwNjU3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+W2/VvLuJnxGXQc5op240yUGY
Mh5jtb5EoUYtL+CBnpWrvMA5fDEghCSbo28wbTAdBgNVHQ4EFgQUA6AO5aXivNtN
G1qVNzt6nWXYH9AwHwYDVR0jBBgwFoAUA6AO5aXivNtNG1qVNzt6nWXYH9AwDwYD
VR0TAQH/BAUwAwEB/zAaBgNVHREEEzARgglsb2NhbGhvc3SHBH8AAAEwCgYIKoZI
zj0EAwIDSAAwRQIgUUXuIOejiFve+PlEw4pUVnKtzp7IPFwy9wvzDRfVkF0CIQCF
zUCok8YvMVIrJ5uYA0I9WGZ6bZt+D5hXR6ydDoqSfw==
-----END CERTIFICATE-----`;
const out = [];
const once = (srv, fn) => new Promise((done) => srv.listen(0, () => fn(srv.address().port, () => { srv.close(); done(); })));
(async () => {
  await once(tls.createServer({ key, cert, ALPNProtocols: ["h2", "x"] }, (s) => s.on("data", (d) => s.end("re:" + d))), (port, done) => {
    const c = tls.connect({ port, host: "127.0.0.1", servername: "localhost", ca: cert, ALPNProtocols: ["x"] }, () => {
      out.push([c.authorized, c.getProtocol(), c.alpnProtocol, c.getCipher().name].join(" "));
      c.write("hi");
    });
    c.on("data", (d) => out.push(String(d)));
    c.on("close", done);
  });
  await once(https.createServer({ key, cert }, (req, res) => res.end(req.method + " " + req.url)), (port, done) => {
    https.get({ port, host: "127.0.0.1", servername: "localhost", ca: cert, path: "/a?b" }, (res) => {
      let b = ""; res.on("data", (d) => b += d); res.on("end", () => { out.push(res.statusCode + " " + b); done(); });
    });
  });
  await once(h2.createSecureServer({ key, cert }, (req, res) => res.end("h" + req.httpVersion + " " + req.url)), (port, done) => {
    const c = h2.connect("https://localhost:" + port, { ca: cert });
    const r = c.request({ ":path": "/x" });
    let b = ""; r.on("data", (d) => b += d);
    r.on("end", () => { out.push(c.alpnProtocol + " " + b); c.close(); done(); });
  });
  for (const [name, so, co] of [["alpn", { ALPNProtocols: ["h2"] }, { ALPNProtocols: ["x"], ca: cert }], ["trust", {}, {}], ["name", {}, { ca: cert, servername: "other" }]]) {
    await once(tls.createServer({ key, cert, ...so }).on("tlsClientError", (e) => out.push(name + " srv " + e.code)), (port, done) => {
      const c = tls.connect({ port, host: "127.0.0.1", servername: "localhost", ...co });
      c.on("error", (e) => out.push(name + " cli " + e.code));
      c.on("close", () => setTimeout(done, 20));
    });
  }
  await once(tls.createServer({ key, cert }, (s) => s.end("x")), (port, done) => {
    let sess;
    const c1 = tls.connect({ port, host: "127.0.0.1", servername: "localhost", ca: cert });
    c1.on("session", (s) => sess = s); c1.resume();
    c1.on("close", () => {
      const c2 = tls.connect({ port, host: "127.0.0.1", servername: "localhost", ca: cert, session: sess }, () => out.push("resumed " + c2.isSessionReused()));
      c2.resume(); c2.on("close", done);
    });
  });
  console.log(out.join("\n"));
})();)~" "'"),
             std::string("true TLSv1.3 x TLS_AES_256_GCM_SHA384\n"
                         "re:hi\n"
                         "200 GET /a?b\n"
                         "h2 h2.0 /x\n"
                         "alpn srv ERR_SSL_NO_APPLICATION_PROTOCOL\n"
                         "alpn cli ERR_SSL_TLSV1_ALERT_NO_APPLICATION_PROTOCOL\n"
                         "trust cli DEPTH_ZERO_SELF_SIGNED_CERT\n"
                         "trust srv ECONNRESET\n"
                         "name cli ERR_TLS_CERT_ALTNAME_INVALID\n"
                         "name srv ECONNRESET\n"
                         "resumed true\n"));
    // Node streams to web streams and back (stream's toWeb()/fromWeb()),
    // CompressionStream on zlib, and the web globals Node 22 has.
    CHECK_EQ(sh("node -e '\n" R"~(const { Readable, Writable, Duplex, PassThrough } = require("stream");
(async () => {
  const out = [];
  const rs = Readable.toWeb(Readable.from(["a", "b"]));
  for await (const c of rs) out.push(String(c));
  const r2 = Readable.fromWeb(new ReadableStream({ start(c) { c.enqueue("x"); c.close(); } }), { encoding: "utf8" });
  for await (const c of r2) out.push(c);
  const got = [];
  const w = Writable.toWeb(new Writable({ write(c, e, cb) { got.push(String(c)); cb(); } })).getWriter();
  await w.write("p"); await w.close(); out.push(got.join());
  const { readable, writable } = Duplex.toWeb(new PassThrough());
  const ww = writable.getWriter(); ww.write(new TextEncoder().encode("dup")); ww.close();
  for await (const c of readable) out.push(Buffer.from(c).toString());
  const gz = await new Response(new Blob(["zip me"]).stream().pipeThrough(new CompressionStream("gzip"))).arrayBuffer();
  out.push(require("zlib").gunzipSync(Buffer.from(gz)).toString());
  out.push(await new Response(new Blob([gz]).stream().pipeThrough(new DecompressionStream("gzip"))).text());
  out.push(navigator instanceof Navigator, performance instanceof Performance, typeof ReadableByteStreamController,
    typeof InternalError, typeof Float16Array);
  console.log(out.join(" "));
})();)~" "'"),
             std::string("a b x p dup zip me zip me true true function undefined undefined\n"));
    if (vfs::is_file("romfs:/js/node/bootstrap.js")) {
        // A build without python3 carries Node's library gzipped (the
        // Makefile's romfs rule), a module inflated when it is required.
        // The packs of the others: CI runs these tests on them.
        namespace fs = std::filesystem;
        std::string orig = vfs::romfs();
        fs::path tmp = fs::temp_directory_path() / ("oc-romfs-" + std::to_string(getpid()));
        fs::create_directories(tmp);
        fs::copy(orig + "/js", tmp / "js", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        std::string cmd = "gzip -9 -n -f '" + (tmp / "js/node").string() + "'/*.js";
        CHECK_EQ(std::system(cmd.c_str()), 0);
        CHECK(!fs::exists(tmp / "js/node/bootstrap.js"));
        vfs::set_romfs(tmp.string());
        std::string out = sh(R"~(node -e 'console.log(require("http").STATUS_CODES[404])')~");
        vfs::set_romfs(orig);
        fs::remove_all(tmp);
        CHECK_EQ(out, std::string("Not Found\n"));
    }
    {
        // TypeScript as Node 22 runs it (types stripped as amaro does), and
        // syntax errors printed as V8 prints them.
        const std::string d = "/tmp/oc-ts";
        sh("mkdir -p " + d);
        auto put = [&](const char* name, const char* text) {
            sh("cat > " + d + "/" + name + " <<'OC_EOF'\n" + text + "OC_EOF\n");
        };
        put("a.ts", "const n: number = 2;\ninterface I { x: string }\nconsole.log(n * 3 as number);\n");
        put("m.ts", "export const v: number = 5;\n");
        put("m2.mjs", "export const w = 7;\n");
        put("b.mts", "import { v } from \"./m.ts\";\nconst t: string = \"ok\";\nconsole.log(v, t);\n");
        put("c.cts", "module.exports = { c: 3 as number };\n");
        put("bad.ts", "let a: string = \"s\";\nenum E { A }\n");
        put("s1.js", "let a = 1;\nlet b = \"x\" \"y\";\n");
        put("s6.js", "if (x) {\n");
        put("s26.js", "const {k} = {k: 1};\nconst {j};\n");
        put("s22.js", "break;\n");
        put("req.js", "require(\"./s1.js\");\n");
        put("m1.mjs", "let x = ;\n");
        auto run = [&](const std::string& cmd) { return sh("cd '" + d + "' && " + cmd + " 2>&1"); };
        auto at = [&](std::string s) {
            for (size_t i; (i = s.find("@D")) != std::string::npos;) s.replace(i, 2, d);
            return s;
        };
        const std::string cjsMain =
            "    at wrapSafe (node:internal/modules/cjs/loader:1713:18)\n"
            "    at Module._compile (node:internal/modules/cjs/loader:1755:20)\n"
            "    at Object..js (node:internal/modules/cjs/loader:1913:10)\n"
            "    at Module.load (node:internal/modules/cjs/loader:1505:32)\n"
            "    at Function._load (node:internal/modules/cjs/loader:1309:12)\n"
            "    at wrapModuleLoad (node:internal/modules/cjs/loader:254:19)\n";
        const std::string mainTail =
            "    at Function.executeUserEntryPoint [as runMain] (node:internal/modules/run_main:171:5)\n"
            "    at node:internal/main/run_main_module:36:49\n\nNode.js v22.23.5\n";
        CHECK_EQ(run("node a.ts"), std::string("6\n"));
        CHECK_EQ(run("node b.mts"), std::string("5 ok\n"));
        // require() of TypeScript and of ES modules (require(esm), as Node 22.12+)
        CHECK_EQ(run(R"~(node -e 'console.log(require("./c.cts").c, require("./m.ts").v, require("./m2.mjs").w)')~"),
                 std::string("3 5 7\n"));
        CHECK_EQ(run("node bad.ts"), at("@D/bad.ts:2\nlet a: string = \"s\";\nenum E { A }\n^^^^^^^^^^^^\n\n"
            "SyntaxError [ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX]: TypeScript enum is not supported in strip-only mode\n"
            "    at parseTypeScript (node:internal/modules/typescript:63:40)\n"
            "    at processTypeScriptCode (node:internal/modules/typescript:133:42)\n"
            "    at stripTypeScriptModuleTypes (node:internal/modules/typescript:163:10)\n"
            "    at Module._compile (node:internal/modules/cjs/loader:1733:15)\n"
            "    at Object..js (node:internal/modules/cjs/loader:1913:10)\n"
            "    at Module.load (node:internal/modules/cjs/loader:1505:32)\n"
            "    at Function._load (node:internal/modules/cjs/loader:1309:12)\n"
            "    at wrapModuleLoad (node:internal/modules/cjs/loader:254:19)\n"
            "    at Function.executeUserEntryPoint [as runMain] (node:internal/modules/run_main:171:5)\n"
            "    at node:internal/main/run_main_module:36:49 {\n  code: 'ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX'\n}\n\nNode.js v22.23.5\n"));
        // -e: code that does not compile is tried as TypeScript; swc's message
        // goes under the arrow when it is no TypeScript either.
        CHECK_EQ(run("node -e 'let x: number = ;'"), std::string("[eval]:1\nlet x: number = ;\n     ^\nExpression expected\n\n"
            "SyntaxError: Unexpected token ':'\n"
            "    at makeContextifyScript (node:internal/vm:185:14)\n"
            "    at compileScript (node:internal/process/execution:383:10)\n"
            "    at evalTypeScript (node:internal/process/execution:256:22)\n"
            "    at node:internal/main/eval_string:74:3\n\nNode.js v22.23.5\n"));
        CHECK_EQ(run("node -e 'let n: number = 4; console.log(n)'"), std::string("4\n"));
        CHECK_EQ(run("node --input-type=module-typescript -e 'const n: number = 1; console.log(n, typeof require)'"),
                 std::string("1 undefined\n"));
        CHECK_EQ(sh(R"~(node -e 'console.log(require("module").stripTypeScriptTypes("let a: T = 1"))' 2>/dev/null)~"),
                 std::string("let a    = 1\n"));
        CHECK_EQ(run("node -p 'process.features.typescript + Object.keys(require.extensions)'"),
                 std::string("strip.js,.json,.node\n"));
        CHECK_EQ(run(R"~(node -p 'process.nextTick(() => console.log("tick")); 5')~"), std::string("tick\n5\n"));
        // --check reads TypeScript as JavaScript, as Node 22 does
        CHECK_EQ(run("node --check bad.ts"), at("@D/bad.ts:1\nlet a: string = \"s\";\n     ^\n\nSyntaxError: Unexpected token ':'\n"
            "    at wrapSafe (node:internal/modules/cjs/loader:1713:18)\n"
            "    at checkSyntax (node:internal/main/check_syntax:78:3)\n\nNode.js v22.23.5\n"));
        CHECK_EQ(run("node --check m.ts; echo $?"), std::string("0\n"));
        // Syntax errors: the token underlined, V8's places and words, Node's frames.
        CHECK_EQ(run("node s1.js"), at("@D/s1.js:2\nlet b = \"x\" \"y\";\n            ^^^\n\nSyntaxError: Unexpected string\n") + cjsMain + mainTail);
        CHECK_EQ(run("node s6.js"), at("@D/s6.js:2\n\n\n\nSyntaxError: Unexpected end of input\n") + cjsMain + mainTail);
        CHECK_EQ(run("node s26.js"), at("@D/s26.js:2\nconst {j};\n      ^^^\n\nSyntaxError: Missing initializer in destructuring declaration\n") + cjsMain + mainTail);
        CHECK_EQ(run("node s22.js"), at("@D/s22.js:1\nbreak;\n^^^^^\n\nSyntaxError: Illegal break statement\n") + cjsMain + mainTail);
        CHECK_EQ(run("node req.js"), at("@D/s1.js:2\nlet b = \"x\" \"y\";\n            ^^^\n\nSyntaxError: Unexpected string\n") + cjsMain +
            at("    at Module.require (node:internal/modules/cjs/loader:1527:12)\n"
               "    at require (node:internal/modules/helpers:147:16)\n"
               "    at Object.<anonymous> (@D/req.js:1:1)\n\nNode.js v22.23.5\n"));
        CHECK_EQ(run("node m1.mjs"), at("file://@D/m1.mjs:1\nlet x = ;\n        ^\n\nSyntaxError: Unexpected token ';'\n"
            "    at compileSourceTextModule (node:internal/modules/esm/utils:346:16)\n"
            "    at ModuleLoader.moduleStrategy (node:internal/modules/esm/translators:110:18)\n"
            "    at #translate (node:internal/modules/esm/loader:559:20)\n"
            "    at afterLoad (node:internal/modules/esm/loader:612:29)\n"
            "    at ModuleLoader.loadAndTranslate (node:internal/modules/esm/loader:617:12)\n"
            "    at #createModuleJob (node:internal/modules/esm/loader:640:36)\n"
            "    at #getJobFromResolveResult (node:internal/modules/esm/loader:353:34)\n"
            "    at ModuleLoader.getModuleJobForImport (node:internal/modules/esm/loader:321:41)\n"
            "    at async onImport.tracePromise.__proto__ (node:internal/modules/esm/loader:680:25)\n\nNode.js v22.23.5\n"));
        sh("rm -r " + d);
    }
    {
        // dgram on native UDP sockets, and dns.resolve*() asking a DNS server
        // made with dgram and net (every record type, TCP after a truncated
        // reply, the errors), both as Node prints them.
        const std::string d = "/tmp/oc-dns";
        sh("mkdir -p " + d);
        sh("cat > " + d + "/dg.js <<'OC_EOF'\n" R"OCJS(const dgram = require('dgram');
const a = dgram.createSocket('udp4'), b = dgram.createSocket({ type: 'udp4' });
a.on('message', (m, ri) => {
  console.log('a got', m.toString(), ri.family, ri.address, ri.size, ri.port === b.address().port);
  if (m.toString() === 'two') {
    console.log(b.remoteAddress().port === a.address().port, b.setTTL(9), a.getRecvBufferSize() > 0);
    const c = dgram.createSocket('udp4');
    c.on('error', (e) => { console.log('c', e.code, e.syscall); c.close(); a.close(); b.close(); });
    c.bind(a.address().port, '127.0.0.1');
  }
});
a.on('listening', () => console.log('listening', a.address().address, typeof a.address().port));
a.on('close', () => console.log('a closed'));
a.bind(0, '127.0.0.1', () => {
  b.send('one', a.address().port, '127.0.0.1', (err, n) => {
    console.log('sent', err, n);
    b.connect(a.address().port, '127.0.0.1', () => b.send(Buffer.from('two')));
  });
  try { b.send('x', 'no', '127.0.0.1'); } catch (e) { console.log(e.code); }
});
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/dns.js <<'OC_EOF'\n" R"OCJS(const dgram = require('dgram'), net = require('net'), dns = require('dns');
const name = (n) => Buffer.from([...n.split('.').filter(Boolean).flatMap((l) => [l.length, ...Buffer.from(l)]), 0]);
const u16 = (v) => Buffer.from([v >> 8, v & 255]);
const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32BE(v >>> 0); return b; };
const str = (s) => Buffer.concat([Buffer.from([Buffer.byteLength(s, 'latin1')]), Buffer.from(s, 'latin1')]);
const rr = (n, t, ttl, d) => Buffer.concat([name(n), u16(t), u16(1), u32(ttl), u16(d.length), d]);
const ip4 = (s) => Buffer.from(s.split('.').map(Number));
const v6 = Buffer.from('20010db8000000000000000000000001', 'hex');
function answer(m, tcp) {
  let o = 12; const ls = [];
  while (m[o]) { ls.push(m.toString('latin1', o + 1, o + 1 + m[o])); o += m[o] + 1; }
  const q = m.subarray(12, o + 5), qn = ls.join('.');
  let rc = 0, flags = 0x8180, an = [];
  const soa = Buffer.concat([name('ns1.t'), name('h.t'), u32(7), u32(3600), u32(0x80000001), u32(9), u32(60)]);
  switch (ls[0]) {
    case 'a': an = [rr(qn, 1, 300, ip4('1.2.3.4')), rr(qn, 1, 200, ip4('5.6.7.8'))]; break;
    case 'chain': an = [rr(qn, 5, 50, name('mid.t')), rr('mid.t', 5, 40, name('end.t')), rr('end.t', 1, 600, ip4('9.9.9.9')), rr('end.t', 28, 30, v6)]; break;
    case 'mx': an = [rr(qn, 15, 1, Buffer.concat([u16(10), name('m1.t')])), rr(qn, 5, 1, name('x.t'))]; break;
    case 'txt': an = [rr(qn, 16, 1, Buffer.concat([str('v=spf1'), str('two')])), rr(qn, 16, 1, str('caf\xe9\x00n'))]; break;
    case 'srv': an = [rr(qn, 33, 1, Buffer.concat([u16(1), u16(2), u16(5269), name('x.t')]))]; break;
    case 'naptr': an = [rr(qn, 35, 1, Buffer.concat([u16(100), u16(10), str('S'), str('SIP+D2U'), str(''), name('_sip.t')]))]; break;
    case 'soa': an = [rr(qn, 6, 1, soa)]; break;
    case 'caa': an = [rr(qn, 257, 1, Buffer.concat([Buffer.from([128, 5]), Buffer.from('issueca.t')]))]; break;
    case 'tlsa': an = [rr(qn, 5, 1, name('t.t')), rr(qn, 52, 1, Buffer.from([3, 1, 1, 0xde, 0xad]))]; break;
    case 'ns': an = [rr(qn, 2, 1, name('ns1.t')), rr(qn, 2, 1, name('ns2.t'))]; break;
    case 'any': an = [rr(qn, 1, 5, ip4('1.1.1.1')), rr(qn, 28, 6, v6), rr(qn, 15, 7, Buffer.concat([u16(5), name('mx.t')])), rr(qn, 2, 8, name('ns.t')),
      rr(qn, 16, 9, str('hi')), rr(qn, 12, 1, name('p.t')), rr(qn, 6, 1, soa), rr(qn, 52, 1, Buffer.from([1, 2, 3, 4]))]; break;
    case 'esc': an = [rr(qn, 5, 1, Buffer.from([3, 0x61, 0x2e, 0x62, 2, 0x20, 0x07, 0]))]; break;
    case 'big': if (!tcp) flags |= 0x200; else an = Array.from({ length: 40 }, (_, i) => rr(qn, 1, 1, ip4(`10.0.0.${i}`))); break;
    case 'bad': return Buffer.concat([m.subarray(0, 2), u16(flags), u16(1), u16(1), u16(0), u16(0), q, Buffer.from([1, 2, 3])]);
    case 'slow': return null;
    case 'servfail': rc = 2; break;
    case 'empty': break;
    default: rc = 3;
  }
  return Buffer.concat([m.subarray(0, 2), u16(flags | rc), u16(1), u16(an.length), u16(0), u16(0), q, ...an]);
}
const udp = dgram.createSocket('udp4');
udp.on('message', (m, ri) => { const a = answer(m, false); if (a) udp.send(a, ri.port, ri.address); });
const tcp = net.createServer((s) => s.on('data', (d) => { const a = answer(d.subarray(2), true); s.end(Buffer.concat([u16(a.length), a])); }));
udp.bind(0, '127.0.0.1', () => tcp.listen(udp.address().port, '127.0.0.1', async () => {
  const r = new dns.promises.Resolver({ timeout: 100, tries: 1 });
  r.setServers([`127.0.0.1:${udp.address().port}`]);
  const j = (v) => JSON.stringify(v, (k, x) => (x instanceof ArrayBuffer ? [...new Uint8Array(x)] : x));
  const show = (l, p) => p.then((v) => console.log(l, j(v)), (e) => console.log(l, e.message));
  await show('a', r.resolve4('a.t', { ttl: true }));
  await show('chain', Promise.all([r.resolve4('chain.t', { ttl: true }), r.resolve6('chain.t'), r.resolveCname('chain.t')]));
  await show('mx', r.resolveMx('mx.t'));
  await show('txt', r.resolveTxt('txt.t'));
  await show('srv', r.resolveSrv('srv.t'));
  await show('naptr', r.resolveNaptr('naptr.t'));
  await show('soa', r.resolveSoa('soa.t'));
  await show('caa', r.resolveCaa('caa.t'));
  await show('tlsa', r.resolveTlsa('tlsa.t'));
  await show('ns', r.resolve('ns.t', 'NS'));
  await show('any', r.resolveAny('any.t'));
  await show('esc', r.resolveCname('esc.t'));
  await show('big', r.resolve4('big.t').then((v) => [v.length, v[39]]));
  for (const h of ['nx', 'servfail', 'empty', 'bad', 'slow', 'a..b']) await show(h, r.resolve4(h + '.t'));
  const c = new dns.Resolver(); c.setServers([`127.0.0.1:${udp.address().port}`]);
  c.resolveNs('slow.t', (e) => console.log('cancel', e.code));
  try { c.setServers(['1.1.1.1']); } catch (e) { console.log(e.message); }
  c.cancel();
  udp.close(); tcp.close();
}));
)OCJS" "OC_EOF\n");
        CHECK_EQ(sh("cd " + d + " && node dg.js 2>&1"), std::string(R"OCJS(listening 127.0.0.1 number
ERR_SOCKET_BAD_PORT
sent null 3
a got one IPv4 127.0.0.1 3 true
a got two IPv4 127.0.0.1 3 true
true 9 true
c EADDRINUSE bind
a closed
)OCJS"));
        CHECK_EQ(sh("cd " + d + " && node dns.js 2>&1"), std::string(R"OCJS(a [{"address":"1.2.3.4","ttl":300},{"address":"5.6.7.8","ttl":200}]
chain [[{"address":"9.9.9.9","ttl":40}],["2001:db8::1"],["mid.t"]]
mx [{"exchange":"m1.t","priority":10}]
txt [["v=spf1","two"],["café\u0000n"]]
srv [{"name":"x.t","port":5269,"priority":1,"weight":2}]
naptr [{"flags":"S","service":"SIP+D2U","regexp":"","replacement":"_sip.t","order":100,"preference":10}]
soa {"nsname":"ns1.t","hostmaster":"h.t","serial":7,"refresh":3600,"retry":-2147483647,"expire":9,"minttl":60}
caa [{"critical":128,"issue":"ca.t"}]
tlsa [null,{"certUsage":3,"selector":1,"match":1,"data":[222,173]}]
ns ["ns1.t","ns2.t"]
any [{"address":"1.1.1.1","ttl":5,"type":"A"},{"address":"2001:db8::1","ttl":6,"type":"AAAA"},{"exchange":"mx.t","priority":5,"type":"MX"},{"value":"ns.t","type":"NS"},{"entries":["hi"],"type":"TXT"},{"value":"p.t","type":"PTR"},{"nsname":"ns1.t","hostmaster":"h.t","serial":7,"refresh":3600,"retry":-2147483647,"expire":9,"minttl":60,"type":"SOA"},null,null,null,null,null,null,null,{"certUsage":1,"selector":2,"match":3,"data":[4]}]
esc ["a\\.b. \\007"]
big [40,"10.0.0.39"]
nx queryA ENOTFOUND nx.t
servfail queryA ESERVFAIL servfail.t
empty queryA ENODATA empty.t
bad queryA EBADRESP bad.t
slow queryA ETIMEOUT slow.t
a..b queryA EBADNAME a..b.t
c-ares failed to set servers: "There are pending queries." [[ '1.1.1.1' ]]
cancel ECANCELLED
)OCJS"));
        CHECK_EQ(sh(R"~(node -e 'const r = new (require("dns").Resolver)(); r.setServers(["127.0.0.1", "[::1]:5353"]); console.log(r.getServers().join())')~"),
                 std::string("127.0.0.1,[::1]:5353\n"));
        sh("rm -r " + d);
    }
    {
        // module.registerHooks(): resolve and load hooks for require() and
        // import, as Node 22 runs them; import.meta, and imports with a query.
        const std::string d = "/tmp/oc-hooks";
        sh("mkdir -p " + d + " && touch " + d + "/boom.mjs");
        sh("cat > " + d + "/dep.js <<'OC_EOF'\n" R"OCJS(module.exports = { dep: 'original' };
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/esm.mjs <<'OC_EOF'\n" R"OCJS(export const where = 'esm file';
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/ts.ts <<'OC_EOF'\n" R"OCJS(const n: number = 41; module.exports = n + 1;
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/main.js <<'OC_EOF'\n" R"OCJS(const { registerHooks } = require('module');
const seen = [];
const h1 = registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === 'virtual:greet') return { url: 'virtual:greet', shortCircuit: true, format: 'commonjs' };
    if (specifier === 'virtual:esm') return { url: 'virtual:esm', shortCircuit: true, format: 'module' };
    if (specifier === 'alias-dep') return nextResolve('./dep.js', context);
    const r = nextResolve(specifier, context);
    seen.push(['resolve', specifier, r.url.replace(/^file:\/\/.*\//, 'file:///…/'), r.format, typeof context.parentURL, context.conditions.join()]);
    return r;
  },
  load(url, context, nextLoad) {
    if (url === 'virtual:greet') return { format: 'commonjs', source: 'module.exports = "hello from a hook"', shortCircuit: true };
    if (url === 'virtual:esm') return { format: 'module', source: 'export default 7; export const x = 1;', shortCircuit: true };
    const r = nextLoad(url, context);
    seen.push(['load', url.replace(/^file:\/\/.*\//, 'file:///…/'), r.format, typeof r.source, context.format]);
    if (url.endsWith('dep.js')) return { ...r, source: String(r.source).replace('original', 'patched') };
    return r;
  },
});
console.log(require('./dep.js'), require('alias-dep') === require('./dep.js'));
console.log(require('virtual:greet'));
console.log(require('./ts.ts'));
console.log(require('node:path').sep, require('os') === require('node:os'));
console.log(require('./esm.mjs').where);
console.log(typeof h1.deregister, Object.isFrozen(h1));
for (const s of seen) console.log(JSON.stringify(s));
seen.length = 0;
import('virtual:esm').then((ns) => {
  console.log('esm', ns.default, ns.x);
  return import('./esm.mjs?q=1');
}).then((ns) => {
  console.log('esm2', ns.where);
  for (const s of seen) console.log(JSON.stringify(s));
  h1.deregister();
  try { require('virtual:greet2'); } catch (e) { console.log(e.code); }
  // short-circuit errors and bad results
  const h2 = registerHooks({ resolve(s, c, next) { if (s === 'bad1') return { url: 'x:y' }; if (s === 'bad2') return { url: 5, shortCircuit: true }; return next(s, c); } });
  for (const s of ['bad1', 'bad2']) try { require(s); } catch (e) { console.log(e.code, e.message); }
  h2.deregister();
  const h3 = registerHooks({ load(u, c, next) { if (u.endsWith('esm.mjs')) return { format: 'module', source: 5, shortCircuit: true }; return next(u, c); } });
  try { require('./esm.mjs'); } catch (e) { console.log('cached-or', e.code); }
  h3.deregister();
  try { registerHooks({ resolve: 5 }); } catch (e) { console.log(e.code, e.message); }
  const h4 = registerHooks({ load(u, c, next) { if (u === 'node:fs') return { format: 'commonjs', source: 'module.exports = "fake fs"', shortCircuit: true }; return next(u, c); } });
  console.log(require('fs'));
  h4.deregister();
  console.log(typeof require('fs').readFileSync);
});
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/data.json <<'OC_EOF'\n" R"OCJS({ "a": 1 }
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/lib.cjs <<'OC_EOF'\n" R"OCJS(module.exports = { fromCjs: true, n: 1 };
)OCJS" "OC_EOF\n");
        sh("cat > " + d + "/emain.mjs <<'OC_EOF'\n" R"OCJS(import { registerHooks } from 'node:module';
const log = [];
registerHooks({
  resolve(spec, ctx, next) {
    if (spec === 'my:config') return { url: 'my:config', format: 'json', shortCircuit: true };
    if (spec === 'fs-alias') return next('node:fs', ctx);
    const r = next(spec, ctx);
    log.push(`resolve ${spec} -> ${r.url.replace(/^file:\/\/.*\//, '')} ${r.format}`);
    return r;
  },
  load(url, ctx, next) {
    if (url === 'my:config') return { format: 'json', source: '{"answer": 42}', shortCircuit: true };
    const r = next(url, ctx);
    log.push(`load ${url.replace(/^file:\/\/.*\//, '')} ${r.format} ${r.source === null ? 'null' : r.source.constructor.name} ${ctx.format}`);
    if (url.endsWith('lib.cjs')) return { format: 'commonjs', source: 'module.exports = { fromHook: 1 };' };
    if (url.endsWith('.mjs')) return { ...r, source: String(r.source).replace('esm file', 'esm, hooked') };
    return r;
  },
});
const cfg = await import('my:config');
const fs = await import('fs-alias');
const lib = await import('./lib.cjs');
const esm = await import('./esm.mjs');
const json = await import('./data.json', { with: { type: 'json' } });
console.log(cfg.default, typeof fs.readFileSync, lib.default, esm.where, json.default);
console.log(import.meta.resolve('./esm.mjs').replace(/^file:\/\/.*\//, ''));
for (const l of log) console.log(l);
registerHooks({ load(url, ctx, next) { if (url.endsWith('boom.mjs')) throw new Error('hook failed'); return next(url, ctx); } });
try { await import('./boom.mjs'); } catch (e) { console.log(e.message); }
try { await import('unknown:thing'); } catch (e) { console.log(e.code, e.message); }
)OCJS" "OC_EOF\n");
        CHECK_EQ(sh("cd " + d + " && node main.js 2>&1"), std::string(R"OCJS({ dep: 'patched' } true
hello from a hook
42
/ true
esm file
function true
["resolve","./dep.js","file:///…/dep.js",null,"string","require,node,node-addons,module-sync"]
["load","file:///…/dep.js",null,"string",null]
["resolve","./ts.ts","file:///…/ts.ts",null,"string","require,node,node-addons,module-sync"]
["load","file:///…/ts.ts","typescript","string","typescript"]
["resolve","node:path","node:path",null,"string","require,node,node-addons,module-sync"]
["load","node:path","builtin","object","builtin"]
["resolve","os","node:os",null,"string","require,node,node-addons,module-sync"]
["load","node:os","builtin","object","builtin"]
["resolve","node:os","node:os",null,"string","require,node,node-addons,module-sync"]
["load","node:os","builtin","object","builtin"]
["resolve","./esm.mjs","file:///…/esm.mjs",null,"string","require,node,node-addons,module-sync"]
["load","file:///…/esm.mjs","module","string","module"]
esm 7 1
esm2 esm file
["resolve","./esm.mjs?q=1","file:///…/esm.mjs?q=1","module","string","node,import,module-sync,node-addons"]
["load","file:///…/esm.mjs?q=1","module","object","module"]
MODULE_NOT_FOUND
ERR_INVALID_RETURN_PROPERTY_VALUE Expected true to be returned for the "shortCircuit" from the "resolve" hook but got undefined.
ERR_INVALID_RETURN_PROPERTY_VALUE Expected a URL string to be returned for the "url" from the "resolve" hook but got type number (5).
ERR_INVALID_ARG_TYPE The "hooks.resolve" property must be of type function. Received type number (5)
fake fs
undefined
)OCJS"));
        CHECK_EQ(sh("cd " + d + " && node emain.mjs 2>&1"), std::string(R"OCJS({ answer: 42 } function { fromHook: 1 } esm, hooked { a: 1 }
esm.mjs
load node:fs builtin null undefined
resolve ./lib.cjs -> lib.cjs commonjs
load lib.cjs commonjs Buffer commonjs
resolve ./esm.mjs -> esm.mjs module
load esm.mjs module Buffer module
resolve ./data.json -> data.json json
load data.json json Buffer json
resolve ./esm.mjs -> esm.mjs module
hook failed
ERR_UNSUPPORTED_ESM_URL_SCHEME Only URLs with a scheme in: file, data, and node are supported by the default ESM loader. Received protocol 'unknown:'
)OCJS"));
        CHECK_EQ(sh("cd " + d + R"~( && node --input-type=module -e 'console.log(import.meta.main, import.meta.url.endsWith("[eval1]")); const m = await import("./esm.mjs?v=2#x"); console.log(m.where)')~"),
                 std::string(R"OCJS(true true
esm file
)OCJS"));
        sh("rm -r " + d);
        // _stream_wrap (JSStreamSocket over a JS stream) and process warnings, as Node 22's.
        const std::string w = "/tmp/oc-wrap";
        sh("mkdir -p " + w);
        sh("cat > " + w + "/sw1.js <<'OC_EOF'\n" R"OCJS(const { Duplex } = require('stream');
const StreamWrap = require('_stream_wrap');
const log = [];
process.on('warning', (w) => console.log('warning', w.name, w.code, w.message));
// A duplex that answers what is written to it in capitals.
const inner = new Duplex({
  read() {},
  write(chunk, enc, cb) { log.push('inner write ' + chunk); this.push(String(chunk).toUpperCase()); cb(); },
  final(cb) { log.push('inner final'); this.push(null); cb(); },
});
const w = new StreamWrap(inner);
console.log(w instanceof require('net').Socket, w._handle.getProviderType(), typeof w._handle.getAsyncId(),
  StreamWrap.StreamWrap === StreamWrap, w.readable, w.writable, w.connecting, w.remoteAddress);
w.setEncoding('utf8');
w.on('data', (d) => console.log('data', JSON.stringify(d)));
w.on('end', () => console.log('end'));
w.on('finish', () => console.log('finish'));
w.on('close', (e) => console.log('close', e, log, w.destroyed));
w.write('hello ');
w.write(Buffer.from('world'));
w.cork(); w.write('a'); w.write('b', 'latin1'); w.uncork();
w.end('!', () => console.log('end cb', w.bytesWritten, w.bytesRead));
console.log('sync', w.writableLength, w.bytesWritten);
)OCJS" "OC_EOF\n");
        sh("cat > " + w + "/sw2.js <<'OC_EOF'\n" R"OCJS(// Errors: a string from the inner stream, an inner error, and destroy.
const { Duplex, PassThrough } = require('stream');
const StreamWrap = require('_stream_wrap');
process.removeAllListeners('warning');
const a = new PassThrough();
const wa = new StreamWrap(a);
wa.on('error', (e) => console.log('a error', e.code, e.message));
wa.on('close', () => console.log('a close'));
a.setEncoding('utf8');
a.write('text');

const b = new Duplex({ read() {}, write(c, e, cb) { cb(new Error('nope')); } });
const wb = new StreamWrap(b);
wb.on('error', (e) => console.log('b error', e.message));
wb.on('close', (h) => console.log('b close', h, b.destroyed));
wb.write('x', (err) => console.log('b write cb', err && err.code, err && err.message));

const c = new PassThrough();
const wc = new StreamWrap(c);
wc.on('close', () => console.log('c close', c.destroyed));
c.on('close', () => console.log('c inner close'));
wc.write('pending');
wc.destroy();
console.log('c sync', wc.destroyed);

// Inner stream ends first: the wrapper ends too.
const d = new PassThrough();
const wd = new StreamWrap(d);
wd.on('data', (x) => console.log('d data', String(x)));
wd.on('end', () => { console.log('d end'); wd.end(); });
wd.on('close', () => console.log('d close'));
d.end('bye');
)OCJS" "OC_EOF\n");
        sh("cat > " + w + "/sw3.js <<'OC_EOF'\n" R"OCJS(// http over a wrapped duplex pair: a client and a server with no sockets.
const http = require('http');
const { duplexPair } = require('stream');
const StreamWrap = require('_stream_wrap');
process.removeAllListeners('warning');
const server = http.createServer((req, res) => {
  let body = '';
  req.on('data', (c) => body += c);
  req.on('end', () => res.end(`${req.method} ${req.url} ${body}`));
});
const [cs, ss] = duplexPair();
server.emit('connection', new StreamWrap(ss));
const req = http.request({ method: 'POST', path: '/p', createConnection: () => new StreamWrap(cs), headers: { connection: 'close' } }, (res) => {
  console.log(res.statusCode, res.headers['content-length']);
  res.setEncoding('utf8');
  res.on('data', (d) => console.log('body', d));
  res.on('end', () => console.log('res end'));
});
req.end('payload');
)OCJS" "OC_EOF\n");
        sh("cat > " + w + "/wn.js <<'OC_EOF'\n" R"OCJS(const out = [];
process.on('warning', (w) => out.push([w.name, w.code, w.message, w.detail, typeof w.stack]));
process.emitWarning('plain');
process.emitWarning('typed', 'CustomWarning');
process.emitWarning('coded', 'CustomWarning', 'C1');
process.emitWarning('opts', { type: 'T2', code: 'C2', detail: 'more' });
process.emitWarning(new Error('an error'));
function f() { process.emitWarning('ctor', f); }
f();
for (const bad of [[5], ['x', 5], ['x', 'T', 5], [null]]) {
  try { process.emitWarning(...bad); } catch (e) { console.log(e.code, e.message); }
}
console.log(process.listenerCount('warning'));
setTimeout(() => console.log(out), 10);
)OCJS" "OC_EOF\n");
        CHECK_EQ(sh("cd " + w + " && node sw1.js 2>&1 | sed \"s/node:[0-9]*/node:PID/\""),
                 std::string(R"OCJS(true 19 number true true true false undefined
sync 14 14
(node:PID) [DEP0125] DeprecationWarning: The _stream_wrap module is deprecated.
(Use `node --trace-deprecation ...` to show where the warning was created)
warning DeprecationWarning DEP0125 The _stream_wrap module is deprecated.
data "HELLO "
data "WORLD"
data "A"
data "B"
data "!"
end
end cb 14 14
finish
close false [
  'inner write hello ',
  'inner write world',
  'inner write a',
  'inner write b',
  'inner write !',
  'inner final'
] true
)OCJS"));
        CHECK_EQ(sh("cd " + w + " && node sw2.js 2>&1 | sed \"s/node:[0-9]*/node:PID/\""),
                 std::string(R"OCJS(a error ERR_STREAM_WRAP Stream has StringDecoder set or is in objectMode
c sync true
d data bye
c inner close
b error nope
d end
c close true
b write cb EPIPE write EPIPE
b close false true
d close
)OCJS"));
        CHECK_EQ(sh("cd " + w + " && node sw3.js 2>&1 | sed \"s/node:[0-9]*/node:PID/\""),
                 std::string(R"OCJS(200 15
body POST /p payload
res end
)OCJS"));
        CHECK_EQ(sh("cd " + w + " && node wn.js 2>&1 | sed \"s/node:[0-9]*/node:PID/\""),
                 std::string(R"OCJS(ERR_INVALID_ARG_TYPE The "warning" argument must be of type string or an instance of Error. Received type number (5)
ERR_INVALID_ARG_TYPE The "type" argument must be of type string. Received type number (5)
ERR_INVALID_ARG_TYPE The "code" argument must be of type string. Received type number (5)
ERR_INVALID_ARG_TYPE The "warning" argument must be of type string or an instance of Error. Received null
2
(node:PID) Warning: plain
(Use `node --trace-warnings ...` to show where the warning was created)
(node:PID) CustomWarning: typed
(node:PID) [C1] CustomWarning: coded
(node:PID) [C2] T2: opts
more
(node:PID) Error: an error
(node:PID) Warning: ctor
[
  [ 'Warning', undefined, 'plain', undefined, 'string' ],
  [ 'CustomWarning', undefined, 'typed', undefined, 'string' ],
  [ 'CustomWarning', 'C1', 'coded', undefined, 'string' ],
  [ 'T2', 'C2', 'opts', 'more', 'string' ],
  [ 'Error', undefined, 'an error', undefined, 'string' ],
  [ 'Warning', undefined, 'ctor', undefined, 'string' ]
]
)OCJS"));
        CHECK_EQ(sh("cd " + w + " && node --disable-warning C2 --disable-warning=DeprecationWarning wn.js 2>&1 | sed \"s/node:[0-9]*/node:PID/\""),
                 std::string(R"OCJS(ERR_INVALID_ARG_TYPE The "warning" argument must be of type string or an instance of Error. Received type number (5)
ERR_INVALID_ARG_TYPE The "type" argument must be of type string. Received type number (5)
ERR_INVALID_ARG_TYPE The "code" argument must be of type string. Received type number (5)
ERR_INVALID_ARG_TYPE The "warning" argument must be of type string or an instance of Error. Received null
2
(node:PID) Warning: plain
(Use `node --trace-warnings ...` to show where the warning was created)
(node:PID) CustomWarning: typed
(node:PID) [C1] CustomWarning: coded
(node:PID) Error: an error
(node:PID) Warning: ctor
[
  [ 'Warning', undefined, 'plain', undefined, 'string' ],
  [ 'CustomWarning', undefined, 'typed', undefined, 'string' ],
  [ 'CustomWarning', 'C1', 'coded', undefined, 'string' ],
  [ 'T2', 'C2', 'opts', 'more', 'string' ],
  [ 'Error', undefined, 'an error', undefined, 'string' ],
  [ 'Warning', undefined, 'ctor', undefined, 'string' ]
]
)OCJS"));
        CHECK_EQ(sh(R"~(node --no-warnings -e "process.emitWarning('x'); setTimeout(() => console.log(process.listenerCount('warning'), process.noProcessWarnings))" 2>&1; NODE_NO_WARNINGS=1 node -e "process.emitWarning('x'); console.log(process.listenerCount('warning'))" 2>&1; node --trace-warnings -e "process.emitWarning('x')" 2>&1 | sed -n 2p)~"),
                 std::string("0 true\n0\n    at [eval]:1:9\n"));
        sh("rm -r " + w);
        // ES module syntax in CommonJS (Node's warning), and names declared again, as V8 marks them.
        const std::string y = "/tmp/oc-syn";
        sh("mkdir -p " + y + "/p");
        sh("cat > " + y + "/x.mjs <<'OC_EOF'\n" R"OCJS(export const a = 1;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/a.cjs <<'OC_EOF'\n" R"OCJS(const require = 1;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/b.cjs <<'OC_EOF'\n" R"OCJS(await 1;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/c.cjs <<'OC_EOF'\n" R"OCJS(console.log(import.meta.url);
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/e.cjs <<'OC_EOF'\n" R"OCJS(import x from "y";
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/p/package.json <<'OC_EOF'\n" R"OCJS({"type":"commonjs"}
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/p/f.js <<'OC_EOF'\n" R"OCJS(export default 1;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r6.js <<'OC_EOF'\n" R"OCJS(let abcdef; let abcdef;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r9.js <<'OC_EOF'\n" R"OCJS(try {} catch (err) { let err; }
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r10.js <<'OC_EOF'\n" R"OCJS(let fn; function fn() {}
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r5.js <<'OC_EOF'\n" R"OCJS(class A {}; class A {}
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r12.mjs <<'OC_EOF'\n" R"OCJS(import {a} from "./x.mjs"; let a;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r14.mjs <<'OC_EOF'\n" R"OCJS(import {a} from "./nope.mjs"; let a;
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r16.mjs <<'OC_EOF'\n" R"OCJS(import {a} from "./x.mjs"; function a() {}
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r17.mjs <<'OC_EOF'\n" R"OCJS(import {a} from "./x.mjs"; { let a = 2; console.log(a); }
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r22.mjs <<'OC_EOF'\n" R"OCJS(var q;
import * as q from "./x.mjs";
)OCJS" "OC_EOF\n");
        sh("cat > " + y + "/r21.mjs <<'OC_EOF'\n" R"OCJS(let q;
import {a as q} from "./x.mjs";
)OCJS" "OC_EOF\n");
        CHECK_EQ(sh("cd " + y + R"~( && for f in a.cjs b.cjs c.cjs e.cjs p/f.js r6.js r9.js r10.js r5.js r12.mjs r14.mjs r16.mjs r17.mjs r22.mjs r21.mjs; do node $f 2>&1 | grep -v '^    at \|^$\|^Node.js' | sed 's/node:[0-9]*/node:PID/'; done; node -e "let fn; function fn() {}" 2>&1 | grep -v '^    at \|^$\|^Node.js')~"),
                 std::string(R"OCJS((node:PID) Warning: Failed to load the ES module: /tmp/oc-syn/a.cjs. Make sure to set "type": "module" in the nearest package.json file or use the .mjs extension.
(Use `node --trace-warnings ...` to show where the warning was created)
/tmp/oc-syn/a.cjs:1
const require = 1;
      ^
SyntaxError: Identifier 'require' has already been declared
(node:PID) Warning: Failed to load the ES module: /tmp/oc-syn/b.cjs. Make sure to set "type": "module" in the nearest package.json file or use the .mjs extension.
(Use `node --trace-warnings ...` to show where the warning was created)
/tmp/oc-syn/b.cjs:1
await 1;
^^^^^
SyntaxError: await is only valid in async functions and the top level bodies of modules
(node:PID) Warning: Failed to load the ES module: /tmp/oc-syn/c.cjs. Make sure to set "type": "module" in the nearest package.json file or use the .mjs extension.
(Use `node --trace-warnings ...` to show where the warning was created)
/tmp/oc-syn/c.cjs:1
console.log(import.meta.url);
                   ^^^^
SyntaxError: Cannot use 'import.meta' outside a module
(node:PID) Warning: Failed to load the ES module: /tmp/oc-syn/e.cjs. Make sure to set "type": "module" in the nearest package.json file or use the .mjs extension.
(Use `node --trace-warnings ...` to show where the warning was created)
/tmp/oc-syn/e.cjs:1
import x from "y";
^^^^^^
SyntaxError: Cannot use import statement outside a module
(node:PID) Warning: Failed to load the ES module: /tmp/oc-syn/p/f.js. Make sure to set "type": "module" in the nearest package.json file or use the .mjs extension.
(Use `node --trace-warnings ...` to show where the warning was created)
/tmp/oc-syn/p/f.js:1
export default 1;
^^^^^^
SyntaxError: Unexpected token 'export'
/tmp/oc-syn/r6.js:1
let abcdef; let abcdef;
                ^
SyntaxError: Identifier 'abcdef' has already been declared
/tmp/oc-syn/r9.js:1
try {} catch (err) { let err; }
                         ^^^
SyntaxError: Identifier 'err' has already been declared
/tmp/oc-syn/r10.js:1
let fn; function fn() {}
        ^
SyntaxError: Identifier 'fn' has already been declared
/tmp/oc-syn/r5.js:1
class A {}; class A {}
            ^^^^^^^^^^
SyntaxError: Identifier 'A' has already been declared
file:///tmp/oc-syn/r12.mjs:1
import {a} from "./x.mjs"; let a;
                               ^
SyntaxError: Identifier 'a' has already been declared
file:///tmp/oc-syn/r14.mjs:1
import {a} from "./nope.mjs"; let a;
                                  ^
SyntaxError: Identifier 'a' has already been declared
file:///tmp/oc-syn/r16.mjs:1
import {a} from "./x.mjs"; function a() {}
                           ^
SyntaxError: Identifier 'a' has already been declared
2
file:///tmp/oc-syn/r22.mjs:2
import * as q from "./x.mjs";
^^^^^^^^^^^^^
SyntaxError: Identifier 'q' has already been declared
file:///tmp/oc-syn/r21.mjs:2
import {a as q} from "./x.mjs";
             ^
SyntaxError: Identifier 'q' has already been declared
[eval]:1
let fn; function fn() {}
        ^
SyntaxError: Identifier 'fn' has already been declared
)OCJS"));
        sh("rm -r " + y);
    }
}

TEST(nxsh_lua) {
    sh("rm -rf /lu; mkdir -p /lu");
    CHECK_EQ(sh(R"~(lua -e 'print(1 + 1, _VERSION)')~"), std::string("2\tLua 5.4\n"));
    // stdin and files go through the shell and the SD card's paths.
    CHECK_EQ(sh(R"~(cd /lu && echo hi | lua -e 'local f = io.open("o", "w") f:write(io.read("l"):upper()) f:close()' && cat o)~"),
             std::string("HI"));
    // Commands run in nxsh, and Lua can run Lua there.
    CHECK_EQ(sh(R"~(lua -e 'os.execute([[lua -e "print(6 * 7)"]])')~"), std::string("42\n"));
    CHECK_EQ(sh(R"~(lua -e 'print(io.popen("echo a | tr a b"):read("l"))')~"), std::string("b\n"));
    // os.exit returns to the shell with its status; finalizers are skipped unless asked.
    int code = 0;
    CHECK_EQ(sh(R"~(lua -e 'setmetatable({}, {__gc = function() print("gc") end}) os.exit(7)')~", &code), std::string(""));
    CHECK_EQ(code, 7);
    // A run can't take all the memory.
    CHECK_EQ(sh(R"~(lua -e 'local t = {} for i = 1, 1e9 do t[i] = ("x"):rep(1000) .. i end' 2>&1; echo $?)~"),
             std::string("lua: not enough memory\n1\n"));
    {
        // A loop that never ends stops at the time limit, even inside pcall.
        nxsh::Options o;
        o.cwd = "/";
        o.timeout_ms = 300;
        auto t0 = std::chrono::steady_clock::now();
        nxsh::Result r = nxsh::run(R"~(lua -e 'while true do pcall(function() while true do end end) end')~", o);
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(r.timed_out);
        CHECK(secs < 10);
    }
    {
        // A write the user refuses stops the script, as in the shell.
        nxsh::Options o;
        o.cwd = "/lu";
        o.before_write = [](const std::string& p) {
            if (starts_with(p, "/lu/protected")) throw nxsh::Denied{"no writes to " + p};
        };
        nxsh::Result r = nxsh::run(R"~(lua -e 'io.open("protected.txt", "w") print("still here")'; echo after)~", o);
        CHECK_EQ(r.exit_code, 126);
        CHECK(!vfs::exists("/lu/protected.txt"));
        CHECK(r.output.find("still here") == std::string::npos);
        CHECK(r.output.find("after") == std::string::npos);
    }
    {
        // Two sessions at once: each run's state is its own.
        std::string a, b;
        auto job = [](std::string* out, int n) {
            nxsh::Options o;
            o.cwd = "/";
            *out = nxsh::run("lua -e 'local s = 0 for i = 1, " + std::to_string(n) + " do s = s + i end io.write(s)'", o).output;
        };
        std::thread t1(job, &a, 3000000), t2(job, &b, 2000000);
        t1.join();
        t2.join();
        CHECK_EQ(a, std::string("4500001500000"));
        CHECK_EQ(b, std::string("2000001000000"));
    }
    sh("rm -rf /lu");
}

// The NRO carries CPython after its assets (tools/nro_python.py): python3
// asks before unpacking it, and --runtime install takes it from there.
TEST(ftp_server) {
    // The FTP server of + > FTP server, driven by hand: sign-in, folders,
    // a passive upload and download, resume, rename and delete.
    sh("rm -rf /ftpt; mkdir -p /ftpt/d && printf hello > /ftpt/d/a.txt");
    ftp::Server srv;
    ftp::Options fo;
    fo.port = 0;
    fo.user = "nx";
    fo.password = "pw";
    fo.root = "/ftpt";
    std::string err;
    CHECK(srv.start(fo, &err));
    CHECK(srv.port() > 0);
    auto dial = [](int port) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a {};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, (struct sockaddr*)&a, sizeof a) != 0) {
            close(fd);
            return -1;
        }
        struct timeval tv = {5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        return fd;
    };
    int c = dial(srv.port());
    CHECK(c >= 0);
    std::string buf;
    auto line = [&]() {
        for (;;) {
            size_t nl = buf.find("\r\n");
            if (nl != std::string::npos) {
                std::string l = buf.substr(0, nl);
                buf.erase(0, nl + 2);
                return l;
            }
            char b[512];
            ssize_t n = recv(c, b, sizeof b, 0);
            if (n <= 0) return std::string("EOF");
            buf.append(b, (size_t)n);
        }
    };
    auto cmd = [&](const std::string& s) {
        std::string x = s + "\r\n";
        send(c, x.data(), x.size(), 0);
        return line();
    };
    auto pasv = [&]() {
        std::string r = cmd("EPSV");
        size_t a = r.find("|||");
        return a == std::string::npos ? -1 : dial(atoi(r.c_str() + a + 3));
    };
    auto drain = [](int fd) {
        std::string o;
        char b[4096];
        ssize_t n;
        while ((n = recv(fd, b, sizeof b, 0)) > 0) o.append(b, (size_t)n);
        close(fd);
        return o;
    };
    CHECK_EQ(line(), std::string("220 OpenCodeNX FTP server ready."));
    CHECK_EQ(cmd("LIST").substr(0, 3), std::string("530"));
    CHECK_EQ(cmd("USER nx").substr(0, 3), std::string("331"));
    CHECK_EQ(cmd("PASS nope").substr(0, 3), std::string("530"));
    CHECK_EQ(cmd("USER nx").substr(0, 3), std::string("331"));
    CHECK_EQ(cmd("PASS pw"), std::string("230 Signed in."));
    CHECK_EQ(cmd("CWD d"), std::string("250 Folder changed to /d."));
    CHECK_EQ(cmd("PWD"), std::string("257 \"/d\" is the current folder."));
    CHECK_EQ(cmd("SIZE a.txt"), std::string("213 5"));
    CHECK_EQ(cmd("CWD ../../.."), std::string("250 Folder changed to /."));
    // A listing, then an upload.
    int d = pasv();
    CHECK(d >= 0);
    CHECK_EQ(cmd("NLST d").substr(0, 3), std::string("150"));
    CHECK_EQ(drain(d), std::string("a.txt\r\n"));
    CHECK_EQ(line(), std::string("226 Transfer complete."));
    d = pasv();
    CHECK_EQ(cmd("STOR d/up.bin").substr(0, 3), std::string("150"));
    send(d, "0123456789", 10, 0);
    close(d);
    CHECK_EQ(line(), std::string("226 Transfer complete."));
    std::string got;
    CHECK(vfs::read_file("/ftpt/d/up.bin", got) && got == "0123456789");
    // A download from an offset.
    CHECK_EQ(cmd("REST 6"), std::string("350 Restarting at 6."));
    d = pasv();
    CHECK_EQ(cmd("RETR d/up.bin").substr(0, 3), std::string("150"));
    CHECK_EQ(drain(d), std::string("6789"));
    CHECK_EQ(line(), std::string("226 Transfer complete."));
    CHECK_EQ(cmd("RNFR d/up.bin").substr(0, 3), std::string("350"));
    CHECK_EQ(cmd("RNTO d/moved.bin"), std::string("250 Renamed."));
    CHECK(vfs::is_file("/ftpt/d/moved.bin"));
    CHECK_EQ(cmd("DELE d/moved.bin"), std::string("250 Deleted."));
    CHECK_EQ(cmd("MKD \"q\""), std::string("257 \"/\"\"q\"\"\" created."));
    CHECK_EQ(cmd("RMD \"q\""), std::string("250 Folder removed."));
    CHECK_EQ(cmd("RETR nothing").substr(0, 3), std::string("550"));
    CHECK_EQ(cmd("MDTM d/a.txt").size(), (size_t)18);
    CHECK_EQ(cmd("QUIT"), std::string("221 Goodbye."));
    close(c);
    // Stopping closes what is still open.
    c = dial(srv.port());
    CHECK(c >= 0);
    buf.clear();
    CHECK_EQ(line().substr(0, 3), std::string("220"));
    int64_t t0 = now_ms();
    srv.stop();
    CHECK(!srv.running());
    CHECK(now_ms() - t0 < 2500);
    CHECK_EQ(line(), std::string("EOF"));
    close(c);
}

// A USB link in memory for MTP: 512-byte packets, the device's transfers
// at most `buf` bytes, a zero-length packet after a whole-packet transfer.
struct FakeUsb : mtp::Transport {
    std::vector<uint8_t> b;
    std::deque<std::string> in;     // the PC's transfers
    std::vector<std::string> out;   // the device's transfers
    explicit FakeUsb(size_t buf) : b(buf) {}
    uint8_t* buffer() override { return b.data(); }
    size_t buffer_size() const override { return b.size(); }
    size_t packet_size() const override { return 512; }
    long read() override {
        if (in.empty()) return -1;
        std::string& t = in.front();
        size_t n = std::min(t.size(), b.size());
        memcpy(b.data(), t.data(), n);
        if (n == t.size()) in.pop_front();
        else t.erase(0, n);
        return (long)n;
    }
    bool write(size_t n) override {
        out.push_back(std::string((const char*)b.data(), n));
        return true;
    }
    void send(const std::string& t) {
        in.push_back(t);
        if (!t.empty() && t.size() % 512 == 0) in.push_back("");
    }
};

static std::string mtp_le(uint64_t v, int n) {
    std::string s;
    for (int i = 0; i < n; i++) s += (char)((v >> (8 * i)) & 0xff);
    return s;
}
static uint32_t mtp_u32(const std::string& s, size_t at) {
    return (uint32_t)(uint8_t)s[at] | ((uint32_t)(uint8_t)s[at + 1] << 8) | ((uint32_t)(uint8_t)s[at + 2] << 16) |
           ((uint32_t)(uint8_t)s[at + 3] << 24);
}
static std::string mtp_str(const std::string& a) {
    std::string s(1, (char)(a.size() + 1));
    for (char c : a) s += mtp_le((uint8_t)c, 2);
    return s + mtp_le(0, 2);
}

TEST(mtp_responder) {
    sh("rm -rf /mtpt; mkdir -p /mtpt/d && printf hello > /mtpt/a.txt && head -c 3000 /dev/zero | tr '\\0' x > /mtpt/d/big.bin"
       " && head -c 500 /dev/zero | tr '\\0' y > /mtpt/d/even.bin");
    FakeUsb usb(1024);
    mtp::Responder r(usb, "/mtpt", "Test Switch");
    uint32_t tid = 0;
    // Runs one operation: its data phase (if any) and response.
    struct Res {
        uint16_t code = 0;
        std::vector<uint32_t> params;
        std::string data;
        size_t data_transfers = 0;
        bool zlp = false;
    };
    auto op = [&](uint16_t code, std::vector<uint32_t> params, const std::string* payload = nullptr) {
        tid++;
        std::string c = mtp_le(12 + 4 * params.size(), 4) + mtp_le(1, 2) + mtp_le(code, 2) + mtp_le(tid, 4);
        for (uint32_t p : params) c += mtp_le(p, 4);
        usb.send(c);
        if (payload) usb.send(mtp_le(12 + payload->size(), 4) + mtp_le(2, 2) + mtp_le(code, 2) + mtp_le(tid, 4) + *payload);
        usb.out.clear();
        while (!usb.in.empty() && r.step()) {
        }
        Res res;
        size_t i = 0;
        if (!usb.out.empty() && usb.out[0].size() >= 6 && usb.out[0][4] == 2) {
            std::string all;
            for (; i < usb.out.size(); i++) {
                all += usb.out[i];
                res.data_transfers++;
                if (usb.out[i].size() % 512 != 0) {
                    i++;
                    break;
                }
                if (usb.out[i].empty()) {
                    res.zlp = true;
                    i++;
                    break;
                }
            }
            res.data = all.substr(12);
            CHECK_EQ((size_t)mtp_u32(all, 0), all.size());
        }
        if (i < usb.out.size()) {
            const std::string& rsp = usb.out[i];
            res.code = (uint16_t)((uint8_t)rsp[6] | ((uint8_t)rsp[7] << 8));
            CHECK_EQ(mtp_u32(rsp, 8), tid);
            for (size_t at = 12; at + 4 <= rsp.size(); at += 4) res.params.push_back(mtp_u32(rsp, at));
        }
        return res;
    };
    auto handles = [](const std::string& d) {
        std::vector<uint32_t> h;
        for (uint32_t i = 0; i < mtp_u32(d, 0); i++) h.push_back(mtp_u32(d, 4 + 4 * i));
        return h;
    };
    auto info_name = [](const std::string& d) {
        std::string n;
        size_t len = (uint8_t)d[52];
        for (size_t k = 0; k + 1 < len; k++) n += d[53 + 2 * k];
        return n;
    };

    Res x = op(0x1001, {});
    CHECK_EQ(x.code, (uint16_t)0x2001);
    CHECK(x.data.find(std::string("m\0i\0c\0r\0o\0s\0o\0f\0t", 17)) != std::string::npos);
    CHECK_EQ(op(0x1004, {}).code, (uint16_t)0x2003);   // no session yet
    CHECK_EQ(op(0x1002, {1}).code, (uint16_t)0x2001);
    x = op(0x1004, {});
    CHECK(handles(x.data) == std::vector<uint32_t>{0x10001});
    x = op(0x1005, {0x10001});
    CHECK_EQ(x.code, (uint16_t)0x2001);
    CHECK_EQ(op(0x1005, {7}).code, (uint16_t)0x2008);
    // The top folder: a.txt and d.
    x = op(0x1007, {0x10001, 0, 0xFFFFFFFF});
    auto top = handles(x.data);
    CHECK_EQ(top.size(), (size_t)2);
    x = op(0x1008, {top[0]});
    CHECK_EQ(info_name(x.data), std::string("a.txt"));
    CHECK_EQ(mtp_u32(x.data, 8), (uint32_t)5);
    x = op(0x1008, {top[1]});
    CHECK_EQ(info_name(x.data), std::string("d"));
    CHECK_EQ((int)(uint8_t)x.data[4] | ((uint8_t)x.data[5] << 8), 0x3001);
    x = op(0x1009, {top[0]});
    CHECK_EQ(x.data, std::string("hello"));
    CHECK_EQ(x.code, (uint16_t)0x2001);
    // Inside d: a file over several transfers, and one ending on a packet.
    x = op(0x1007, {0x10001, 0, top[1]});
    auto in_d = handles(x.data);
    CHECK_EQ(in_d.size(), (size_t)2);
    x = op(0x1009, {in_d[0]});
    CHECK_EQ(x.data, std::string(3000, 'x'));
    CHECK_EQ(x.data_transfers, (size_t)3);
    CHECK(!x.zlp);
    x = op(0x1009, {in_d[1]});
    CHECK_EQ(x.data, std::string(500, 'y'));
    CHECK(x.zlp);
    x = op(0x101B, {in_d[0], 2990, 100});
    CHECK_EQ(x.data, std::string(10, 'x'));
    CHECK(x.params == std::vector<uint32_t>{10});
    // Upload into d: the info, then the data over several transfers.
    std::string info = mtp_le(0x10001, 4) + mtp_le(0x3000, 2) + mtp_le(0, 2) + mtp_le(2000, 4) + std::string(26, '\0') +
                       mtp_le(top[1], 4) + mtp_le(0, 2) + mtp_le(0, 4) + mtp_le(0, 4) + mtp_str("new.bin") + mtp_str("") +
                       mtp_str("") + mtp_str("");
    x = op(0x100C, {0x10001, top[1]}, &info);
    CHECK_EQ(x.code, (uint16_t)0x2001);
    CHECK_EQ(x.params.size(), (size_t)3);
    uint32_t nh = x.params.size() == 3 ? x.params[2] : 0;
    std::string body;
    for (int i = 0; i < 2000; i++) body += (char)('a' + i % 26);
    x = op(0x100D, {}, &body);
    CHECK_EQ(x.code, (uint16_t)0x2001);
    std::string got;
    CHECK(vfs::read_file("/mtpt/d/new.bin", got) && got == body);
    // Rename, move to the top, copy back, delete.
    std::string nn = mtp_str("renamed.bin");
    CHECK_EQ(op(0x9804, {nh, 0xDC07}, &nn).code, (uint16_t)0x2001);
    CHECK(vfs::is_file("/mtpt/d/renamed.bin") && !vfs::exists("/mtpt/d/new.bin"));
    CHECK_EQ(op(0x1019, {nh, 0x10001, 0xFFFFFFFF}).code, (uint16_t)0x2001);
    CHECK(vfs::is_file("/mtpt/renamed.bin"));
    x = op(0x1009, {nh});
    CHECK_EQ(x.data, body);
    x = op(0x101A, {nh, 0x10001, top[1]});
    CHECK_EQ(x.code, (uint16_t)0x2001);
    CHECK(vfs::is_file("/mtpt/d/renamed.bin"));
    CHECK_EQ(op(0x100B, {nh, 0}).code, (uint16_t)0x2001);
    CHECK(!vfs::exists("/mtpt/renamed.bin"));
    CHECK_EQ(op(0x1008, {nh}).code, (uint16_t)0x2009);
    // A new folder, then the properties of what's in the top folder.
    std::string finfo = mtp_le(0x10001, 4) + mtp_le(0x3001, 2) + mtp_le(0, 2) + mtp_le(0, 4) + std::string(26, '\0') +
                        mtp_le(0, 4) + mtp_le(1, 2) + mtp_le(0, 4) + mtp_le(0, 4) + mtp_str("New folder") + mtp_str("") +
                        mtp_str("") + mtp_str("");
    CHECK_EQ(op(0x100C, {0x10001, 0xFFFFFFFF}, &finfo).code, (uint16_t)0x2001);
    CHECK(vfs::is_dir("/mtpt/New folder"));
    x = op(0x9805, {0xFFFFFFFF, 0, 0xDC07, 0, 1});
    CHECK_EQ(x.code, (uint16_t)0x2001);
    CHECK_EQ(mtp_u32(x.data, 0), (uint32_t)3);
    x = op(0x9801, {0x3000});
    CHECK_EQ(x.code, (uint16_t)0x2001);
    x = op(0x9803, {top[0], 0xDC04});
    CHECK_EQ(x.data, mtp_le(5, 8));
    CHECK_EQ(op(0x9999, {}).code, (uint16_t)0x2005);
    // A name that would leave the folder.
    std::string bad = mtp_le(0x10001, 4) + mtp_le(0x3000, 2) + mtp_le(0, 2) + mtp_le(1, 4) + std::string(26, '\0') +
                      mtp_le(0, 4) + mtp_le(0, 2) + mtp_le(0, 4) + mtp_le(0, 4) + mtp_str("../x") + mtp_str("") +
                      mtp_str("") + mtp_str("");
    CHECK_EQ(op(0x100C, {0x10001, 0xFFFFFFFF}, &bad).code, (uint16_t)0x201D);
    CHECK_EQ(op(0x1003, {}).code, (uint16_t)0x2001);
}

TEST(platform_live_threads) {
    // Threads from spawn_thread are counted until they return, so the console
    // can wait for all of them before going back to the homebrew menu. (Other
    // tests may leave threads of their own winding down: count from here.)
    int base = platform::live_threads();
    std::atomic<bool> go{false};
    for (int i = 0; i < 3; i++)
        platform::spawn_thread([&go] {
            while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }, 64 * 1024);
    CHECK(platform::live_threads() >= 3);
    CHECK(platform::live_threads() <= base + 3);
    CHECK(!platform::wait_threads(50));
    go = true;
    int64_t until = now_ms() + 5000;
    while (platform::live_threads() > base && now_ms() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(platform::live_threads() <= base);
    std::atomic<bool> ran{false};
    CHECK(platform::try_spawn_thread([&ran] { ran = true; }, 64 * 1024));
    until = now_ms() + 5000;
    while (!ran.load() && now_ms() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(ran.load());
}

TEST(python_bundled) {
    sh("rm -rf /pyb /switch/OpenCodeNX/python; mkdir -p /pyb/python/lib && cd /pyb && printf '\\0asm\\1\\0\\0\\0' > python/python.wasm"
       " && echo 3.15.9 > python/VERSION && : > python/lib/python315.zip && zip -qr pw.zip python");
    std::string zipb;
    CHECK(vfs::read_file("/pyb/pw.zip", zipb) && !zipb.empty());
    auto le64 = [](uint64_t v) {
        std::string s;
        for (int i = 0; i < 8; i++) s += (char)((v >> (8 * i)) & 0xff);
        return s;
    };
    std::string nro(0x80, '\0');
    nro.replace(0x10, 4, "NRO0");
    nro += "ASET and the rest";
    const std::string self = updater::self_path();
    CHECK(vfs::write_file(self, nro + zipb + le64(3u << 20) + le64(zipb.size()) + "OCNXPY01"));
    // No one to ask (a script): it says how to install it.
    int code = 0;
    std::string out = sh("python3 -c 1", &code);
    CHECK_EQ(code, 1);
    CHECK(contains(out, "python3: Python isn't installed yet: `python3 --runtime install` unpacks it from the app ("));
    CHECK(!vfs::exists("/switch/OpenCodeNX/python/python.wasm"));
    // The session's prompt: no, then yes.
    std::string asked;
    bool answer = false;
    nxsh::Options o;
    o.cwd = "/";
    o.env["HOME"] = "/switch/OpenCodeNX";
    o.confirm = [&](const std::string& what, const std::string& title) {
        asked = what + "|" + title;
        return answer;
    };
    nxsh::Result r = nxsh::run("python3 -c 1", o);
    CHECK_EQ(r.exit_code, 1);
    CHECK(starts_with(asked, "python|Install Python 3: unpack it from the app onto the SD card ("));
    CHECK(!vfs::exists("/switch/OpenCodeNX/python/python.wasm"));
    answer = true;
    r = nxsh::run("python3 -c 1", o);
    CHECK(contains(r.output, "python3: unpacking Python from the app...\n"));
    CHECK_EQ(sh("python3 --runtime version"), std::string("CPython 3.15.9 for WASI in /switch/OpenCodeNX/python\n"));
    CHECK(!vfs::exists("/switch/OpenCodeNX/tmp/python-wasi.zip"));
    // Removed, then installed again from the app without a prompt.
    sh("python3 --runtime remove");
    CHECK(!vfs::exists("/switch/OpenCodeNX/python"));
    CHECK_EQ(sh("python3 --runtime install"), std::string("CPython 3.15.9 installed in /switch/OpenCodeNX/python\n"));
    // A newer app's runtime is offered over it, once.
    CHECK(vfs::write_file(self, nro + zipb + le64(4u << 20) + le64(zipb.size()) + "OCNXPY01"));
    asked.clear();
    answer = false;
    r = nxsh::run("python3 -c 1", o);
    CHECK(starts_with(asked, "python|Update Python 3: unpack it from the app onto the SD card ("));
    CHECK(contains(r.output, "python3: keeping the Python installed (`python3 --runtime install` updates it)\n"));
    asked.clear();
    nxsh::run("python3 -c 1", o);
    CHECK(asked.empty());
    sh("rm -r /pyb /switch/OpenCodeNX/python");
    vfs::remove_file(self);
}

TEST(nxsh_tcc) {
    sh("rm -rf /tc; mkdir -p /tc/inc");
    auto put = [](const std::string& vp, const std::string& text) { vfs::write_file(vp, text); };
    // A program runs in memory with its arguments; main's value is the status.
    put("/tc/hello.c",
        "#include <stdio.h>\n#include <math.h>\n"
        "int main(int argc, char **argv) {\n"
        "  printf(\"%s %d %s %.3f\\n\", argv[0], argc, argv[1], sqrt(2.0));\n"
        "  unsigned long long u = 18446744073709551615ULL; long double ld = 1.5L * 3;\n"
        "  printf(\"%.0f %.2Lf\\n\", (double)u, ld);\n  return 3;\n}\n");
    int code = 0;
    CHECK_EQ(sh("cd /tc && tcc -run hello.c x", &code), std::string("hello.c 2 x 1.414\n18446744073709551616 4.50\n"));
    CHECK_EQ(code, 3);
    // stdin, files on the SD card from the shell's folder, the environment, system().
    put("/tc/io.c",
        "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <errno.h>\n"
        "int main(void) {\n"
        "  char line[64]; fgets(line, sizeof line, stdin);\n"
        "  FILE *f = fopen(\"out.txt\", \"w\"); fprintf(f, \"got %s\", line); fclose(f);\n"
        "  if (!fopen(\"missing/x\", \"r\")) printf(\"%d %s\\n\", errno == ENOENT, strerror(errno));\n"
        "  printf(\"%s\\n\", getenv(\"GREETING\")); fflush(stdout);\n"
        "  int st = system(\"cat out.txt; exit 4\");\n"
        "  printf(\"%d\\n\", st >> 8); return 0;\n}\n");
    CHECK_EQ(sh("cd /tc && export GREETING=hi && echo hello | tcc -run io.c"),
             std::string("1 No such file or directory\nhi\ngot hello\n4\n"));
    // exit() runs atexit's functions and ends the program, not the app; abort() is 134.
    put("/tc/ex.c",
        "#include <stdio.h>\n#include <stdlib.h>\n#include <assert.h>\n"
        "static void bye(void) { puts(\"bye\"); }\n"
        "int main(int argc, char **argv) {\n"
        "  atexit(bye);\n  if (argc > 1) assert(argc == 1);\n  exit(7);\n}\n");
    CHECK_EQ(sh("cd /tc && tcc -run ex.c; echo $?"), std::string("bye\n7\n"));
    CHECK_EQ(sh("cd /tc && tcc -run ex.c a 2>&1; echo $?"),
             std::string("ex.c: ex.c:7: main: Assertion `argc == 1' failed.\n134\n"));
    // Varargs, setjmp, qsort's callbacks and struct values cross into the C library.
    put("/tc/lib.c",
        "#include <stdio.h>\n#include <stdlib.h>\n#include <stdarg.h>\n#include <setjmp.h>\n#include <time.h>\n"
        "static jmp_buf jb;\n"
        "static double sum(int n, ...) { va_list ap; va_start(ap, n); double s = 0;\n"
        "  while (n--) s += va_arg(ap, double); va_end(ap); return s; }\n"
        "static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }\n"
        "int main(void) {\n"
        "  int a[] = {5, 3, 9, 1}; qsort(a, 4, sizeof *a, cmp);\n"
        "  div_t d = div(17, 5);\n"
        "  int j = setjmp(jb); if (!j) longjmp(jb, 6);\n"
        "  time_t t = 86400L * 365; char buf[32];\n"
        "  strftime(buf, sizeof buf, \"%Y-%m-%d\", gmtime(&t));\n"
        "  printf(\"%.1f %d%d%d%d %d,%d %d %s\\n\", sum(3, 0.5, 1.5, 2.0), a[0], a[1], a[2], a[3], d.quot, d.rem, j, buf);\n"
        "  char *big = malloc((size_t)1 << 40); printf(\"%s\\n\", big ? \"big\" : \"no memory\");\n"
        "  return 0;\n}\n");
    CHECK_EQ(sh("cd /tc && tcc -run lib.c"), std::string("4.0 1359 3,2 6 1971-01-01\nno memory\n"));
    // Errors as tcc prints them; -c, -I, -D and -E; the source from stdin.
    put("/tc/bad.c", "int main(void) { int x = ; }\n");
    CHECK_EQ(sh("cd /tc && tcc -run bad.c 2>&1; echo $?"), std::string("bad.c:1: error: expression expected before ';'\n1\n"));
    put("/tc/inc/answer.h", "#define ANSWER 42\n");
    put("/tc/util.c", "int twice(int x) { return x * 2; }\n");
    put("/tc/m.c", "#include <stdio.h>\n#include \"answer.h\"\nint twice(int);\n"
                   "int main(void) { printf(\"%d %d %s\\n\", ANSWER, twice(21), NAME); return 0; }\n");
    CHECK_EQ(sh("cd /tc && tcc -c util.c && tcc -Iinc '-DNAME=\"nx\"' util.o -run m.c"), std::string("42 42 nx\n"));
    CHECK(vfs::is_file("/tc/util.o"));
    CHECK_EQ(sh("cd /tc && tcc -run m.c 2>&1; echo $?"), std::string("m.c:2: error: include file 'answer.h' not found\n1\n"));
    CHECK_EQ(sh("cd /tc && tcc -E -P -Iinc -DNAME=1 m.c | tail -n 1"),
             std::string("int main(void) { printf(\"%d %d %s\\n\", 42, twice(21), 1); return 0; }\n"));
    CHECK_EQ(sh("echo 'int main(void) { return 9; }' | tcc -run -; echo $?"), std::string("9\n"));
    CHECK_EQ(sh("cd /tc && tcc m.c 2>&1; echo $?"),
             std::string("tcc: error: the console runs C programs in memory: use -run (or -c for an object file)\n1\n"));
    CHECK(sh("tcc -v").find("tcc version 0.9.28rc (") == 0);
    // The headers are in the data folder, for the agent to read.
    CHECK(vfs::is_file("/switch/OpenCodeNX/tcc/include/stdio.h"));
    CHECK(vfs::is_file("/switch/OpenCodeNX/tcc/include/errno.h"));
    {
        // A program that never ends stops at the time limit when it calls the C library.
        put("/tc/loop.c", "#include <stdio.h>\nint main(void) { for (;;) putchar('x'); }\n");
        nxsh::Options o;
        o.cwd = "/tc";
        o.timeout_ms = 300;
        auto t0 = std::chrono::steady_clock::now();
        nxsh::Result r = nxsh::run("tcc -run loop.c > /dev/null", o);
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(r.timed_out);
        CHECK(secs < 10);
    }
    {
        // A write the user refuses stops the program, as in the shell.
        put("/tc/w.c", "#include <stdio.h>\nint main(void) { fopen(\"protected.txt\", \"w\"); puts(\"still here\"); return 0; }\n");
        nxsh::Options o;
        o.cwd = "/tc";
        o.before_write = [](const std::string& p) {
            if (starts_with(p, "/tc/protected")) throw nxsh::Denied{"no writes to " + p};
        };
        nxsh::Result r = nxsh::run("tcc -run w.c; echo after", o);
        CHECK_EQ(r.exit_code, 126);
        CHECK(!vfs::exists("/tc/protected.txt"));
        CHECK(r.output.find("still here") == std::string::npos);
        CHECK(r.output.find("after") == std::string::npos);
    }
    {
        // Two sessions at once: each program is its own.
        put("/tc/sum.c", "#include <stdio.h>\n#include <stdlib.h>\n"
                         "int main(int c, char **v) { long n = atol(v[1]), s = 0; for (long i = 1; i <= n; i++) s += i; printf(\"%ld\", s); return 0; }\n");
        std::string a, b;
        auto job = [](std::string* out, const char* n) {
            nxsh::Options o;
            o.cwd = "/tc";
            *out = nxsh::run(std::string("tcc -run sum.c ") + n, o).output;
        };
        std::thread t1(job, &a, "3000000"), t2(job, &b, "2000000");
        t1.join();
        t2.join();
        CHECK_EQ(a, std::string("4500001500000"));
        CHECK_EQ(b, std::string("2000001000000"));
    }
}

TEST(nxsh_patch) {
    sh("rm -rf /pt; mkdir -p /pt && cd /pt && seq 1 5 > k && printf -- '--- k\\n+++ k\\n@@ -1,3 +1,3 @@\\n 1\\n-2\\n+TWO\\n 3\\n' > k.diff");
    // A file named on the command line that isn't there: the hunks fail and
    // the backup is skipped (2.7 stopped with "Can't reopen file").
    CHECK_EQ(sh("cd /pt && patch nothere k.diff 2>&1; echo rc=$?; ls"),
             std::string("patching file nothere\nHunk #1 FAILED at 1.\nCannot stat file nothere, skipping backup\n"
                         "1 out of 1 hunk FAILED -- saving rejects to file nothere.rej\nrc=1\nk\nk.diff\nnothere.rej\n"));
    CHECK_EQ(sh("cd /pt && patch -s k k.diff; cat k | tr '\\n' ' '"), std::string("1 TWO 3 4 5 "));
    CHECK_EQ(sh("cd /pt && patch --verbose -R k k.diff | grep -c Plan"), std::string("0\n"));
    CHECK_EQ(sh("patch --version"), std::string("patch (nxsh) works like GNU patch 2.8\n"));
    // The same file twice, the second time failing: 2.8 backs a file up once
    // per run, and this run wrote it already, so no t.orig.
    CHECK_EQ(sh("cd /pt && seq 1 6 > t && printf -- '--- t\\n+++ t\\n@@ -1,2 +1,2 @@\\n-1\\n+one\\n 2\\n--- t\\n+++ t\\n"
                "@@ -5,2 +5,2 @@\\n 5\\n-7\\n+six\\n' | patch >/dev/null; echo rc=$?; ls t*"),
             std::string("rc=1\nt\nt.rej\n"));
}

TEST(nxsh_bc) {
    // What the comparison with GNU bc can't show: history (GNU's readline
    // build), random() before any seed, read() at the end of the input
    // (GNU waits forever), and the version.
    CHECK_EQ(sh("printf 'history\\nhistory=5;history\\nrandom()\\nrandom()\\n' | bc"),
             std::string("-1\n5\n1804289383\n846930886\n"));
    CHECK_EQ(sh("printf 'x = read(); x + 1\\ny = read(); y\\nhalt\\n' > /tmp/r.bc; printf '41\\n' | bc /tmp/r.bc"),
             std::string("42\n0\n"));
    CHECK_EQ(sh("printf '1+1\\n' | bc -l; bc --version | head -1"), std::string("2\nbc (nxsh) works like GNU bc 1.08.2\n"));
    CHECK(sh("echo warranty | bc").find("GNU General Public License") != std::string::npos);
    CHECK_EQ(sh("printf '2^64\\n' | bc -i | tail -1"), std::string("18446744073709551616\n"));
}

TEST(nxsh_dc) {
    auto run = [](const std::string& cmd) { return sh(cmd + " 2>&1"); };
    CHECK_EQ(run("dc -e '2 3+p 10k 2v p [d1-d1<F*]sF 20lFxp'"), std::string("5\n1.4142135623\n2432902008176640000\n"));
    CHECK_EQ(run("dc -e '16o 255p 2o 10p c 1 2 3 4 5 3R f'"), std::string("FF\n1010\n11\n101\n100\n10\n1\n"));
    // Registers are stacks, each level with its own array.
    CHECK_EQ(run("dc -e '1 0:a 0Sa 2 0:a 0;a p La p 0;a p'"), std::string("2\n0\n1\n"));
    // q leaves two levels of macros; Q as many as it is told.
    CHECK_EQ(run("dc -e '[[1p q 2p]x 3p]x 4p' -e '[[[3Q]x 1p]x 2p]x 3p'"), std::string("1\n4\n3\n"));
    CHECK_EQ(run("echo '1 2+p q 5p' | dc; echo $?"), std::string("3\n1\n"));
    // A message goes out at once; what is not flushed yet comes after it.
    CHECK_EQ(run("dc -e 'g x'"), std::string("dc: dc: stack empty\n'g' (0147) unimplemented\n"));
    CHECK_EQ(run("printf '5\\n' | dc -e '[?]x p'"), std::string("5\n"));
    CHECK_EQ(run("DC_LINE_LENGTH=10 dc -e '2 40^p'"), std::string("109951162\\\n7776\n"));
    // A deep macro (not a tail call) doesn't use up the stack.
    CHECK_EQ(run("dc -e '[d1-d0<a+]sa 20000 lax p'"), std::string("200010000\n"));
    CHECK_EQ(run("dc --version | head -1"), std::string("dc (nxsh) works like GNU dc 1.4.1\n"));
}

TEST(nxsh_nc) {
    auto run = [](const std::string& cmd) { return sh(cmd + " 2>&1"); };
    CHECK_EQ(run("nc; echo $?").substr(0, 6), std::string("usage:"));
    CHECK_EQ(run("nc -z -l 1; echo $?"), std::string("nc: cannot use -z and -l\n1\n"));
    CHECK_EQ(run("nc -k 1.2.3.4 1; echo $?"), std::string("nc: must use -l with -k\n1\n"));
    CHECK_EQ(run("nc -l; echo $?"), std::string("nc: missing port number\n1\n"));
    CHECK_EQ(run("nc -zv 127.0.0.1 foo; echo $?"), std::string("nc: port number invalid: foo\n1\n"));
    CHECK_EQ(run("nc -U /x; echo $?"), std::string("nc: UNIX domain sockets are not available here\n1\n"));
    // A loopback round trip: the listener prints what the client sends.
    CHECK_EQ(run("{ sleep 0.3; echo hello | nc -N 127.0.0.1 29171; } & nc -l 127.0.0.1 29171; wait"),
             std::string("hello\n"));
    // Nothing listens on port 1: -z reports the refused connection.
    CHECK_EQ(run("nc -zv 127.0.0.1 1; echo $?"),
             std::string("nc: connect to 127.0.0.1 port 1 (tcp) failed: Connection refused\n1\n"));
}

TEST(nxsh_jobs_layout) {
    // bash 5.3's columns: the state padded to 27 (5.2 padded to 24).
    CHECK_EQ(sh("sleep 0.5 & false & sleep 0.2; jobs; jobs -l | sed -E 's/ +[0-9]+ / PID /'; wait"),
             std::string("[1]-  Running                    sleep 0.5 &\n"
                         "[2]+  Exit 1                     false\n"
                         "[1]+ PID Running                    sleep 0.5 &\n"));
}

TEST(nxsh_serve) {
    auto run = [](const std::string& cmd) { return sh(cmd + " 2>&1"); };
    // argparse's messages, as Python's http.server prints them.
    const std::string usage =
        "usage: serve [-h] [--cgi] [-b ADDRESS] [-d DIRECTORY] [-p VERSION]\n"
        "             [--tls-cert PATH] [--tls-key PATH] [--tls-password-file PATH]\n"
        "             [port]\n";
    CHECK_EQ(run("serve x; echo $?"), usage + "serve: error: argument port: invalid int value: 'x'\n2\n");
    CHECK_EQ(run("serve 1 2; echo $?"), usage + "serve: error: unrecognized arguments: 2\n2\n");
    CHECK_EQ(run("serve -b; echo $?"), usage + "serve: error: argument -b/--bind: expected one argument\n2\n");
    CHECK_EQ(run("serve --tls 1; echo $?"),
             usage + "serve: error: ambiguous option: --tls could match --tls-cert, --tls-key, --tls-password-file\n2\n");
    CHECK_EQ(run("serve --cgi=1; echo $?"), usage + "serve: error: argument --cgi: ignored explicit argument '1'\n2\n");
    CHECK_EQ(run("serve --tls-key k; echo $?"), usage + "serve: error: --tls-key requires --tls-cert to be set\n2\n");
    CHECK_EQ(run("serve -h x | sed -n '1p;5p'"), usage.substr(0, usage.find('\n') + 1) + "positional arguments:\n");
    CHECK_EQ(run("serve --tls-cert c; echo $?"), std::string("serve: [Errno 2] No such file or directory: 'c'\n1\n"));
    CHECK_EQ(run("serve --tls-cert c --tls-password-file p; echo $?"),
             usage + "serve: error: Failed to read TLS password file: [Errno 2] No such file or directory: 'p'\n2\n");
    CHECK_EQ(run("serve 70000; echo $?"), std::string("serve: port must be 0-65535.\n1\n"));
    // A round trip on loopback; after kill the server says nothing more.
    CHECK_EQ(run("mkdir -p /srv && echo hi > /srv/f.txt; serve -b 127.0.0.1 -d /srv 29191 > /srv.log 2> /srv.err &"
                 " sleep 0.3; printf 'GET /f.txt HTTP/1.0\\r\\n\\r\\n' | nc -N 127.0.0.1 29191 | tail -n 1;"
                 " kill %1; wait; cat /srv.log; sed 's/\\[.*\\]/[D]/' /srv.err; rm -r /srv /srv.log /srv.err"),
             std::string("hi\nServing HTTP on 127.0.0.1 port 29191 (http://127.0.0.1:29191/) ...\n"
                         "127.0.0.1 - - [D] \"GET /f.txt HTTP/1.0\" 200 -\n"));
    // HTTPS on Mbed TLS (--tls-cert): node's https as the client, ALPN's
    // http/1.1, and plain HTTP on the port dropped without a word.
    const std::string key =
        "-----BEGIN PRIVATE KEY-----\n"
        "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgpt+JtDDmTRrz6txg\n"
        "D2h6t3pwO9AkLVz8iukTgFLQMpChRANCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+\n"
        "W2/VvLuJnxGXQc5op240yUGYMh5jtb5EoUYtL+CBnpWrvMA5fDEghCSb\n"
        "-----END PRIVATE KEY-----\n";
    const std::string cert =
        "-----BEGIN CERTIFICATE-----\n"
        "MIIBmzCCAUGgAwIBAgIUCEu88S7pqPu/BhUB+pa/RMzBYLAwCgYIKoZIzj0EAwIw\n"
        "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwOTA1MDY1N1oYDzIxMjYxMTE1\n"
        "MDUwNjU3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO\n"
        "PQMBBwNCAATh2/rpwFKhMUlkJc1lxjrJlbretX3+W2/VvLuJnxGXQc5op240yUGY\n"
        "Mh5jtb5EoUYtL+CBnpWrvMA5fDEghCSbo28wbTAdBgNVHQ4EFgQUA6AO5aXivNtN\n"
        "G1qVNzt6nWXYH9AwHwYDVR0jBBgwFoAUA6AO5aXivNtNG1qVNzt6nWXYH9AwDwYD\n"
        "VR0TAQH/BAUwAwEB/zAaBgNVHREEEzARgglsb2NhbGhvc3SHBH8AAAEwCgYIKoZI\n"
        "zj0EAwIDSAAwRQIgUUXuIOejiFve+PlEw4pUVnKtzp7IPFwy9wvzDRfVkF0CIQCF\n"
        "zUCok8YvMVIrJ5uYA0I9WGZ6bZt+D5hXR6ydDoqSfw==\n"
        "-----END CERTIFICATE-----\n";
    CHECK_EQ(run("mkdir -p /srv && echo hi > /srv/f.txt && cat > /srv/k.pem <<'E'\n" + key + "E\ncat > /srv/c.pem <<'E'\n" +
                 cert + "E\n"
                 "serve -b 127.0.0.1 -d /srv --tls-cert /srv/c.pem --tls-key /srv/k.pem 29193 > /srv.log 2> /srv.err &"
                 " sleep 0.3; printf 'GET /f.txt HTTP/1.0\\r\\n\\r\\n' | nc -N 127.0.0.1 29193; echo \"plain: $?\";"
                 " node -e 'require(\"https\").get({port: 29193, host: \"127.0.0.1\", servername: \"localhost\","
                 " ca: require(\"fs\").readFileSync(\"/srv/c.pem\"), path: \"/f.txt\", ALPNProtocols: [\"h2\", \"http/1.1\"]},"
                 " (r) => r.on(\"data\", (d) => console.log(r.statusCode, r.socket.alpnProtocol, String(d).trim())))';"
                 " kill %1; wait; cat /srv.log; sed 's/\\[.*\\]/[D]/' /srv.err; rm -r /srv /srv.log /srv.err"),
             std::string("plain: 0\n200 http/1.1 hi\n"
                         "Serving HTTPS on 127.0.0.1 port 29193 (https://127.0.0.1:29193/) ...\n"
                         "127.0.0.1 - - [D] \"GET /f.txt HTTP/1.1\" 200 -\n"));
}

TEST(nxsh_tcping_watch) {
    auto run = [](const std::string& cmd) { return sh(cmd + " 2>&1"); };
    auto mask = [](std::string s) {
        s = std::regex_replace(s, std::regex("time=[0-9.]+ ms"), "time=T ms");
        s = std::regex_replace(s, std::regex("time [0-9]+ms"), "time Tms");
        s = std::regex_replace(s, std::regex("= [0-9./]+ ms"), "= R ms");
        return s;
    };
    // tcping: an open port, a closed one, and its errors.
    CHECK_EQ(mask(run("mkdir -p /tcp; serve -b 127.0.0.1 -d /tcp 29192 > /dev/null 2>&1 & sleep 0.3;"
                      " tcping -c 2 -i 0.1 127.0.0.1 29192; echo \"st=$?\"; kill %1; wait; rm -r /tcp")),
             std::string("TCPING 127.0.0.1 (127.0.0.1) port 29192\n"
                         "port 29192 open on 127.0.0.1: tcp_seq=1 time=T ms\n"
                         "port 29192 open on 127.0.0.1: tcp_seq=2 time=T ms\n\n"
                         "--- 127.0.0.1 tcping statistics ---\n"
                         "2 probes sent, 2 open, 0 closed, 0 unanswered, time Tms\n"
                         "rtt min/avg/max/mdev = R ms\nst=0\n"));
    CHECK_EQ(mask(run("tcping -c 1 -p 1 127.0.0.1; echo \"st=$?\"")),
             std::string("TCPING 127.0.0.1 (127.0.0.1) port 1\n"
                         "port 1 closed on 127.0.0.1: tcp_seq=1 time=T ms\n\n"
                         "--- 127.0.0.1 tcping statistics ---\n"
                         "1 probes sent, 0 open, 1 closed, 0 unanswered, time Tms\n\nst=1\n"));
    CHECK(contains(run("tcping; echo \"st=$?\""), "tcping [options] <destination> [port]"));
    CHECK(contains(run("tcping 127.0.0.1 99999; echo \"st=$?\""),
                   "tcping: invalid port: '99999': out of range: 1 <= value <= 65535\nst=1"));
    CHECK(contains(run("tcping -c 1 nosuch.invalid; echo \"st=$?\""), "st=2"));

    // watch: each screen that changes, its exits (-g, -q, -e), -x and the title.
    CHECK_EQ(run("mkdir -p /wt && cd /wt && rm -f wc; watch -t -n 0.1 -g 'n=$(cat wc 2>/dev/null || echo 0); echo $((n+1)) > wc;"
                 " [ $n -lt 2 ] && echo low || echo high'; echo \"st=$?\"; cd / && rm -r /wt"),
             std::string("low\n\nhigh\nst=0\n"));
    CHECK_EQ(run("watch -t -n 0.1 -q 1 echo same; echo \"st=$?\""), std::string("same\nst=0\n"));
    CHECK_EQ(run("watch -t -n 0.1 -e 'echo out; false'; echo \"st=$?\""),
             std::string("out\ncommand exit with a non-zero status, press a key to exit\nst=8\n"));
    // A screen that doesn't end its last line gets one, so the next starts on its own.
    CHECK_EQ(run("watch -t -x -n 0.1 -q 0 printf '%s|' 'a b' c; echo \"st=$?\""), std::string("a b|c|\nst=0\n"));
    CHECK_EQ(run("watch -t -n 0.1 -q 0 'echo err >&2'"), std::string("err\n"));
    std::string titled = run("COLUMNS=60 watch -n 0.1 -q 0 echo x");
    CHECK(starts_with(titled, "Every 0.1s: echo x"));
    CHECK(std::regex_search(titled, std::regex(": [A-Z][a-z]{2} [A-Z][a-z]{2} [ 0-9]{2} [0-9:]{8} [0-9]{4}\n\nx\n$")));
    CHECK_EQ(titled.find('\n'), (size_t)59);   // the date ends a column short of the edge, as in watch
    CHECK(contains(run("watch; echo \"st=$?\""), " watch [options] command\n"));
    CHECK_EQ(run("watch -n abc true; echo \"st=$?\""), std::string("watch: failed to parse argument: 'abc'\nst=1\n"));
    CHECK(starts_with(run("watch --bogus true"), "watch: unrecognized option '--bogus'\n"));
}

TEST(nxsh_wget_bar) {
    // At a terminal, with --progress=bar or with -q --show-progress, wget
    // draws Wget's bar (redrawn with \r) instead of its dots.
    vfs::mkdirs("/wgetbar/s");
    vfs::write_file("/wgetbar/s/f.bin", std::string(300000, 'x'));
    nxsh::Options o;
    o.cwd = "/wgetbar";
    const std::string script =
        "serve -b 127.0.0.1 -d s 29561 > /dev/null 2>&1 & S=$!\n"
        "for i in $(seq 50); do nc -z 127.0.0.1 29561 2>/dev/null && break; sleep 0.1; done\n"
        "wget --progress=bar --limit-rate=1m -O got.bin http://127.0.0.1:29561/f.bin 2>&1 | tr '\\r' '\\n' > bar.txt\n"
        "grep -q '^got.bin  *100%\\[=*>]  *293K' bar.txt && echo bar\n"
        "grep -c '\\.\\.\\.\\.' bar.txt\n"
        "wget -q --show-progress -O got2.bin http://127.0.0.1:29561/f.bin 2>&1 | tr '\\r' '\\n' | grep -q '^got2.bin  *100%\\[' && echo shown\n"
        "wget -q -O got3.bin http://127.0.0.1:29561/f.bin 2>&1 | wc -c\n"
        "kill $S; wait $S\n"
        "cmp got.bin s/f.bin && cmp got2.bin s/f.bin && echo same\n";
    nxsh::Result r = nxsh::run(script, o);
    CHECK_EQ(r.output, std::string("bar\n0\nshown\n0\nsame\n"));
}

TEST(nxsh_bash_compat) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(OC_SOURCE_DIR) / "tests" / "shell";
    if (!fs::is_directory(dir) || system("bash -c true >/dev/null 2>&1") != 0) return;
    std::vector<fs::path> scripts;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".sh") scripts.push_back(e.path());
    std::sort(scripts.begin(), scripts.end());
    const char* only = getenv("OC_SHELL_TEST");
    int ran = 0, skipped = 0;
    for (const auto& p : scripts) {
        const std::string name = p.filename().string();
        if (only && *only && name.find(only) == std::string::npos) continue;
        std::ifstream in(p, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        // "# needs: dc" — a script that compares with a tool this machine
        // lacks is skipped (CI installs them all). "# skip-unless: CMD" skips
        // it when CMD fails here, e.g. when the tool is an older version.
        std::string missing;
        {
            std::istringstream hdr(ss.str());
            std::string l;
            while (std::getline(hdr, l) && l.rfind("#", 0) == 0) {
                if (l.rfind("# skip-unless:", 0) == 0) {
                    const std::string check = l.substr(14);
                    setenv("OC_SKIP_CHECK", check.c_str(), 1);
                    if (system("env -i PATH=/usr/bin:/bin OC_SKIP_CHECK=\"$OC_SKIP_CHECK\" "
                               "bash -c 'eval \"$OC_SKIP_CHECK\"' >/dev/null 2>&1") != 0)
                        missing += " (" + check.substr(check.find_first_not_of(' ')) + ")";
                    continue;
                }
                if (l.rfind("# needs:", 0) != 0) continue;
                std::istringstream tools(l.substr(8));
                std::string t;
                while (tools >> t)
                    if (system(("env -i PATH=/usr/bin:/bin bash -c 'command -v " + t + "' >/dev/null 2>&1").c_str()) != 0)
                        missing += " " + t;
            }
        }
        if (!missing.empty()) {
            printf("  skip tests/shell/%s (not here:%s)\n", name.c_str(), missing.c_str());
            skipped++;
            continue;
        }
        const std::string cmd = "bash " + name + " 2>/dev/null; echo \"[exit $?]\"";
        const std::string nx_dir = "/bashcompat/nx_" + p.stem().string();
        const std::string real_dir = "/bashcompat/real_" + p.stem().string();
        vfs::write_file(nx_dir + "/" + name, ss.str());
        vfs::write_file(real_dir + "/" + name, ss.str());
        nxsh::Options o;
        o.cwd = nx_dir;
        o.env["HOME"] = "/switch/OpenCodeNX";
        const std::string got = nxsh::run(cmd, o).output;
        std::string want;
        const std::string full = "cd '" + vfs::real(real_dir) + "' && env -i PATH=/usr/bin:/bin LC_ALL=C HOME=/tmp bash -c '" +
                                 "bash " + name + " 2>/dev/null; echo \"[exit $?]\"' 2>/dev/null";
        if (FILE* f = popen(full.c_str(), "r")) {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) want.append(buf, n);
            pclose(f);
        }
        ran++;
        if (got == want) {
            g_pass++;
            continue;
        }
        g_fail++;
        // Show the first lines that differ.
        std::istringstream a(got), b(want);
        std::string la, lb;
        int line = 0, shown = 0;
        printf("  FAIL tests/shell/%s differs from bash:\n", name.c_str());
        while (shown < 6) {
            bool ga = (bool)std::getline(a, la), gb = (bool)std::getline(b, lb);
            if (!ga && !gb) break;
            line++;
            if (ga && gb && la == lb) continue;
            printf("    line %d\n      nxsh: %s\n      bash: %s\n", line, ga ? la.c_str() : "<end>", gb ? lb.c_str() : "<end>");
            shown++;
        }
    }
    CHECK(ran + skipped > 0);
    vfs::remove_tree("/bashcompat");
}

// ─── SSH (what needs no server: keys, config, known_hosts, errors) ───────────

TEST(nxsh_ssh_keygen) {
    vfs::remove_tree("/sshk");
    vfs::mkdirs("/sshk");
    int code = -1;
    std::string out = sh("ssh-keygen -t ed25519 -f /sshk/k -N '' -C test", &code);
    CHECK_EQ(code, 0);
    CHECK(starts_with(out, "Generating public/private ed25519 key pair.\nYour identification has been saved in /sshk/k\n"
                           "Your public key has been saved in /sshk/k.pub\nThe key fingerprint is:\nSHA256:"));
    CHECK(contains(out, "The key's randomart image is:\n+--[ED25519 256]--+\n"));
    CHECK(ends_with(out, "+----[SHA256]-----+\n"));
    std::string priv, pub;
    vfs::read_file("/sshk/k", priv);
    vfs::read_file("/sshk/k.pub", pub);
    CHECK(starts_with(priv, "-----BEGIN OPENSSH PRIVATE KEY-----\n"));
    CHECK(ends_with(priv, "-----END OPENSSH PRIVATE KEY-----\n"));
    CHECK(starts_with(pub, "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI"));
    CHECK(ends_with(pub, " test\n"));
    // -y gives the public key back; -l the fingerprint, from either file.
    CHECK_EQ(sh("ssh-keygen -y -f /sshk/k"), pub);
    std::string fp = sh("ssh-keygen -l -f /sshk/k.pub");
    CHECK(starts_with(fp, "256 SHA256:"));
    CHECK(ends_with(fp, " test (ED25519)\n"));
    CHECK_EQ(sh("ssh-keygen -l -f /sshk/k"), fp);
    CHECK(contains(out, "\n" + fp.substr(4, fp.find(' ', 4) - 4) + " test\n"));
    CHECK(starts_with(sh("ssh-keygen -l -E md5 -f /sshk/k.pub"), "256 MD5:"));
    // -c and -p, then the passphrase is needed.
    CHECK_EQ(sh("ssh-keygen -c -C newc -f /sshk/k"), std::string("Old comment: test\nComment 'newc' applied\n"));
    CHECK_EQ(sh("ssh-keygen -p -N secret -f /sshk/k"),
             std::string("Key has comment 'newc'\nYour identification has been saved with the new passphrase.\n"));
    CHECK_EQ(sh("ssh-keygen -y -P wrong -f /sshk/k; echo st=$?"),
             std::string("Load key \"/sshk/k\": incorrect passphrase supplied to decrypt private key\nst=255\n"));
    CHECK_EQ(sh("ssh-keygen -y -P secret -f /sshk/k"), pub.substr(0, pub.rfind(' ')) + " newc\n");
    CHECK(ends_with(sh("echo secret | ssh-keygen -y -f /sshk/k"), "Enter passphrase for \"/sshk/k\": " + pub.substr(0, pub.rfind(' ')) + " newc\n"));
    CHECK_EQ(sh("ssh-keygen -l -f /sshk/k"), fp.substr(0, fp.find(" test ")) + " newc (ED25519)\n");
    CHECK_EQ(sh("ssh-keygen -p -P secret -N '' -f /sshk/k >/dev/null; ssh-keygen -y -f /sshk/k"), pub.substr(0, pub.rfind(' ')) + " newc\n");
    // ECDSA and RSA (RSA with a passphrase).
    CHECK_EQ(sh("ssh-keygen -q -t ecdsa -b 521 -f /sshk/e -N ''; echo st=$?"), std::string("st=0\n"));
    std::string efp = sh("ssh-keygen -l -f /sshk/e");
    CHECK(starts_with(efp, "521 SHA256:"));
    CHECK(ends_with(efp, " switch@nxsh-host (ECDSA)\n"));
    CHECK(starts_with(sh("ssh-keygen -y -f /sshk/e"), "ecdsa-sha2-nistp521 AAAAE2VjZHNhLXNoYTItbmlzdHA1MjE"));
    CHECK_EQ(sh("ssh-keygen -q -t rsa -b 1024 -f /sshk/r -N pw -C r; echo st=$?"), std::string("st=0\n"));
    CHECK(starts_with(sh("ssh-keygen -l -f /sshk/r.pub"), "1024 SHA256:"));
    CHECK(starts_with(sh("ssh-keygen -y -P pw -f /sshk/r"), "ssh-rsa AAAAB3NzaC1yc2EAAAADAQAB"));
    // Errors and questions, as OpenSSH's.
    CHECK_EQ(sh("ssh-keygen -t rsa -b 512 -f /sshk/x -N ''; echo st=$?"), std::string("Invalid RSA key length: minimum is 1024 bits\nst=255\n"));
    CHECK_EQ(sh("ssh-keygen -t ecdsa -b 300 -f /sshk/x -N ''; echo st=$?"),
             std::string("Invalid ECDSA key length: valid lengths are 256, 384 or 521 bits\nst=255\n"));
    CHECK_EQ(sh("ssh-keygen -t foo; echo st=$?"), std::string("unknown key type foo\nst=255\n"));
    CHECK_EQ(sh("ssh-keygen -l -f /sshk/none; echo st=$?"), std::string("ssh-keygen: /sshk/none: No such file or directory\nst=255\n"));
    CHECK_EQ(sh("ssh-keygen -l -f /sshk/r.pub -E sha1; echo st=$?"), std::string("Invalid hash algorithm \"sha1\"\nst=255\n"));
    CHECK_EQ(sh("echo n | ssh-keygen -q -t ed25519 -f /sshk/k -N ''; echo st=$?"), std::string("/sshk/k already exists.\nOverwrite (y/n)? st=1\n"));
    CHECK_EQ(sh("printf 'a\\nb\\n' | ssh-keygen -q -t ed25519 -f /sshk/p; echo st=$?"),
             std::string("Enter passphrase for \"/sshk/p\" (empty for no passphrase): Enter same passphrase again: "
                         "Passphrases do not match.  Try again.\nst=1\n"));
    // A known key: its fingerprints and pictures as OpenSSH draws them.
    vfs::write_file("/sshk/fx.pub", "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILDJ+78LkbGxfHll7/ddU7w0BNbmnqhsHmEzyZQp1+1i test\n");
    CHECK_EQ(sh("ssh-keygen -l -f /sshk/fx.pub"), std::string("256 SHA256:4tEmkLo0QHPoEYIiK6txVcvXs1cW6utMdYrDRaf4diQ test (ED25519)\n"));
    CHECK_EQ(sh("ssh-keygen -B -f /sshk/fx.pub"), std::string("256 xivil-kynav-gedig-mohas-bicod-hezir-midys-tibuh-hypud-pecin-myxux test (ED25519)\n"));
    CHECK_EQ(sh("ssh-keygen -lv -E md5 -f /sshk/fx.pub"),
             std::string("256 MD5:78:31:ed:7f:58:b2:dc:5a:c1:6c:2c:e6:ce:9d:ea:8b test (ED25519)\n"
                         "+--[ED25519 256]--+\n|                 |\n|         .       |\n|        o .      |\n"
                         "|       . +   +   |\n|      . S . + B  |\n|       .   = O . |\n|            * +  |\n"
                         "|           + = . |\n|          E.Boo  |\n+------[MD5]------+\n"));
    // -e and -i: RFC 4716 and back.
    std::string rfc = sh("ssh-keygen -e -f /sshk/fx.pub");
    CHECK_EQ(rfc, std::string("---- BEGIN SSH2 PUBLIC KEY ----\nComment: \"256-bit ED25519, converted by switch@nxsh-host from OpenSSH\"\n"
                              "AAAAC3NzaC1lZDI1NTE5AAAAILDJ+78LkbGxfHll7/ddU7w0BNbmnqhsHmEzyZQp1+1i\n---- END SSH2 PUBLIC KEY ----\n"));
    vfs::write_file("/sshk/fx.rfc", rfc);
    CHECK_EQ(sh("ssh-keygen -i -f /sshk/fx.rfc"), std::string("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILDJ+78LkbGxfHll7/ddU7w0BNbmnqhsHmEzyZQp1+1i\n"));
    vfs::remove_tree("/sshk");
}

TEST(nxsh_ssh_known_hosts) {
    vfs::remove_tree("/skh");
    vfs::mkdirs("/skh");
    const std::string key = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILDJ+78LkbGxfHll7/ddU7w0BNbmnqhsHmEzyZQp1+1i";
    vfs::write_file("/skh/kh", "a.example " + key + "\n[b.example]:2222 " + key + "\n*.wild.example " + key + "\n");
    CHECK_EQ(sh("ssh-keygen -F a.example -f /skh/kh"), "# Host a.example found: line 1 \na.example " + key + "\n");
    // "[host]:port" is a name, not a bracket expression.
    CHECK_EQ(sh("ssh-keygen -F '[b.example]:2222' -f /skh/kh"), "# Host [b.example]:2222 found: line 2 \n[b.example]:2222 " + key + "\n");
    CHECK_EQ(sh("ssh-keygen -F '[b.example]:2223' -f /skh/kh; echo st=$?"), std::string("st=1\n"));
    CHECK_EQ(sh("ssh-keygen -F x.wild.example -f /skh/kh | tail -1"), "*.wild.example " + key + "\n");
    CHECK_EQ(sh("ssh-keygen -F zz -f /skh/kh; echo st=$?"), std::string("st=1\n"));
    CHECK_EQ(sh("ssh-keygen -lF a.example -f /skh/kh"),
             std::string("# Host a.example found: line 1 \na.example ED25519 SHA256:4tEmkLo0QHPoEYIiK6txVcvXs1cW6utMdYrDRaf4diQ\n"));
    CHECK_EQ(sh("cp /skh/kh /skh/kh2; ssh-keygen -R a.example -f /skh/kh2"),
             std::string("# Host a.example found: line 1\n/skh/kh2 updated.\nOriginal contents retained as /skh/kh2.old\n"));
    std::string t;
    vfs::read_file("/skh/kh2", t);
    CHECK_EQ(t, "[b.example]:2222 " + key + "\n*.wild.example " + key + "\n");
    CHECK_EQ(sh("ssh-keygen -R zz -f /skh/kh2; echo st=$?"), std::string("Host zz not found in /skh/kh2\nst=0\n"));
    CHECK_EQ(sh("cp /skh/kh /skh/kh3; ssh-keygen -H -f /skh/kh3"),
             std::string("/skh/kh3 updated.\nOriginal contents retained as /skh/kh3.old\n"
                         "WARNING: /skh/kh3.old contains unhashed entries\nDelete this file to ensure privacy of hostnames\n"));
    vfs::read_file("/skh/kh3", t);
    CHECK(starts_with(t, "|1|"));
    CHECK(contains(t, "\n*.wild.example " + key + "\n"));   // patterns can't be hashed
    CHECK(starts_with(sh("ssh-keygen -F a.example -f /skh/kh3"), "# Host a.example found: line 1 \n|1|"));
    CHECK(starts_with(sh("ssh-keygen -F '[b.example]:2222' -f /skh/kh3"), "# Host [b.example]:2222 found: line 2 \n|1|"));
    CHECK_EQ(sh("ssh-keygen -F a.example -H -f /skh/kh | tail -1 | cut -c1-3"), std::string("|1|\n"));
    vfs::remove_tree("/skh");
}

TEST(nxsh_git_local) {
    // Output byte for byte as git 2.43 prints it (commit ids too: fixed dates).
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nmkdir -p /gt; cd /gt\n";
    CHECK_EQ(sh(pre + R"GIT(git init -q
printf 'one\ntwo\nthree\n' > a.txt; git add a.txt; git commit -m base
git checkout -q -b side; printf 'one\n2\nthree\n' > a.txt; git commit -qam digit
git checkout -q master; printf 'one\nTWO\nthree\n' > a.txt; echo k > k.txt; git add k.txt; git commit -qam upper
git merge side; echo rc=$?
echo local >> k.txt
git status --short; git diff; git diff --stat
git checkout --theirs a.txt; git diff a.txt
git merge --abort; git status --short
git stash; git stash list; git stash pop -q; git status -s
git log --oneline --all
)GIT"), std::string(R"GIT([master (root-commit) 07b05bb] base
 1 file changed, 3 insertions(+)
 create mode 100644 a.txt
Auto-merging a.txt
CONFLICT (content): Merge conflict in a.txt
Automatic merge failed; fix conflicts and then commit the result.
rc=1
UU a.txt
 M k.txt
diff --cc a.txt
index ddc897f,f04eb26..0000000
--- a/a.txt
+++ b/a.txt
@@@ -1,3 -1,3 +1,7 @@@
  one
++<<<<<<< HEAD
 +TWO
++=======
+ 2
++>>>>>>> side
  three
diff --git a/k.txt b/k.txt
index b68fde2..967c233 100644
--- a/k.txt
+++ b/k.txt
@@ -1 +1,2 @@
 k
+local
 a.txt | Unmerged
 a.txt | 4 ++++
 k.txt | 1 +
 2 files changed, 5 insertions(+)
Updated 1 path from the index
diff --cc a.txt
index ddc897f,f04eb26..0000000
--- a/a.txt
+++ b/a.txt
 M k.txt
Saved working directory and index state WIP on master: e5a5161 upper
stash@{0}: WIP on master: e5a5161 upper
 M k.txt
e5a5161 upper
57cdecf digit
07b05bb base
)GIT"));
    // Permission checks: reading writes nothing; the rest writes the repository.
    vfs::mkdirs("/gt/.git");
    vfs::mkdirs("/gt/sub");
    nxsh::Analysis a = nxsh::analyze("git status && git log --oneline | head && git -C /gt diff", "/gt/sub");
    CHECK(a.write_paths.empty());
    CHECK(!a.network);
    a = nxsh::analyze("git commit -am x", "/gt/sub");
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/gt/*") != a.write_paths.end());
    CHECK(!a.network);
    a = nxsh::analyze("git clone https://example.org/me/proj.git", "/w");
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/w/proj/*") != a.write_paths.end());
    CHECK(a.network);
    a = nxsh::analyze("git config --global user.name me", "/");
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/switch/OpenCodeNX/.gitconfig") != a.write_paths.end());
    CHECK(nxsh::analyze("git push", "/gt").network);
    vfs::remove_tree("/gt");
    vfs::remove_file("/switch/OpenCodeNX/.gitconfig");
}

TEST(nxsh_git_remote) {
    // Two clones of a bare repository: output as git 2.43 prints it (the
    // merge's id differs from git's only because git's message names its
    // own folder).
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nmkdir -p /gw; cd /gw\n";
    CHECK_EQ(sh(pre + R"GIT(git init -q --bare hub.git; git clone -q hub.git a; cd a; echo 1 > f; git add f; git commit -q -m one; git push -u origin master
cd ..; git clone hub.git b; cd a; echo 2 >> f; git commit -q -am two; git tag v1; git push --tags; git push; cd ../b
echo b > g; git add g; git commit -q -m bside; git push; echo "rc=$?"
git fetch; git status -sb; git pull --no-rebase -q; git cat-file -p HEAD; git push; git ls-remote --heads origin; git remote -v
)GIT"), std::string(R"GIT(warning: You appear to have cloned an empty repository.
To /gw/hub.git
 * [new branch]      master -> master
branch 'master' set up to track 'origin/master'.
Cloning into 'b'...
done.
To /gw/hub.git
 * [new tag]         v1 -> v1
To /gw/hub.git
   3d102fb..239ad92  master -> master
To /gw/hub.git
 ! [rejected]        master -> master (fetch first)
error: failed to push some refs to '/gw/hub.git'
hint: Updates were rejected because the remote contains work that you do not
hint: have locally. This is usually caused by another repository pushing to
hint: the same ref. If you want to integrate the remote changes, use
hint: 'git pull' before pushing again.
hint: See the 'Note about fast-forwards' in 'git push --help' for details.
rc=1
From /gw/hub
   3d102fb..239ad92  master     -> origin/master
 * [new tag]         v1         -> v1
## master...origin/master [ahead 1, behind 1]
tree 42270757d6de1d4c5353cc64e58b520c80627585
parent f53c2ba665a193ee9292cc55adda9d0b11177ddc
parent 239ad92f0d2a6cb201d405c377d5976dfafdcd45
author Ada Lovelace <ada@example.com> 1796115600 +0100
committer Ada Lovelace <ada@example.com> 1796115600 +0100

Merge branch 'master' of /gw/hub
To /gw/hub.git
   239ad92..2cd10ce  master -> master
2cd10cea8cbc79f16581cfb015b7b040750c36e8	refs/heads/master
origin	/gw/hub.git (fetch)
origin	/gw/hub.git (push)
)GIT"));
    vfs::remove_tree("/gw");
    vfs::remove_file("/switch/OpenCodeNX/.gitconfig");
}

TEST(nxsh_git_rebase) {
    // git rebase as git 2.43 runs it: a plain rebase, a conflict (status
    // while stopped, --continue), -i with squash and reword from the
    // editors, --autostash ("^M" is a carriage return, "$" ends a line).
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Rebasing (1/3)^MRebasing (2/3)^MRebasing (3/3)^M^M                                                                                ^MSuccessfully rebased and updated refs/heads/topic.$
* 673b778 t3$
* f43bc89 t2$
* 60dbe58 t1$
* 3b9a926 m1$
* ab284a4 base$
Current branch topic is up to date.$
Rebasing (1/3)^MRebasing (2/3)^MAuto-merging f3$
CONFLICT (add/add): Merge conflict in f3$
error: could not apply f43bc89... t2$
hint: Resolve all conflicts manually, mark them as resolved with$
hint: "git add/rm <conflicted_files>", then run "git rebase --continue".$
hint: You can instead skip this commit: run "git rebase --skip".$
hint: To abort and get back to the state before "git rebase", run "git rebase --abort".$
Could not apply f43bc89... t2$
rc=1$
interactive rebase in progress; onto 327b1ec$
Last commands done (2 commands done):$
   pick 60dbe58 t1$
   pick f43bc89 t2$
Next command to do (1 remaining command):$
   pick 673b778 t3$
  (use "git rebase --edit-todo" to view and edit)$
You are currently rebasing branch 'topic' on '327b1ec'.$
  (fix conflicts and then run "git rebase --continue")$
  (use "git rebase --skip" to skip this patch)$
  (use "git rebase --abort" to check out the original branch)$
$
Unmerged paths:$
  (use "git restore --staged <file>..." to unstage)$
  (use "git add <file>..." to mark resolution)$
	both added:      f3$
$
no changes added to commit (use "git add" and/or "git commit -a")$
[detached HEAD 41f7a16] t2$
 1 file changed, 1 insertion(+), 1 deletion(-)$
Rebasing (3/3)^M^M                                                                                ^MSuccessfully rebased and updated refs/heads/topic.$
rc=0$
Rebasing (2/4)^M[detached HEAD 4ea2cd2] cx$
 Date: Tue Dec 1 10:00:00 2026 +0100$
 2 files changed, 2 insertions(+)$
 create mode 100644 f2$
 create mode 100644 f3$
Rebasing (3/4)^M[detached HEAD 4843558] t2!$
 Date: Tue Dec 1 10:00:00 2026 +0100$
 1 file changed, 1 insertion(+), 1 deletion(-)$
Rebasing (4/4)^M^M                                                                                ^MSuccessfully rebased and updated refs/heads/topic.$
t3|$
t2!|$
cx|t1$
$
Created autostash: 241ff24$
Current branch topic is up to date, rebase forced.$
Rebasing (1/1)^MApplied autostash.$
^M                                                                                ^MSuccessfully rebased and updated refs/heads/topic.$
dirty$
f4990b3 HEAD@{0}: rebase (finish): returning to refs/heads/topic$
f4990b3 HEAD@{1}: rebase (pick): t3$
4843558 HEAD@{2}: rebase (start): checkout HEAD~1$
f4990b3 HEAD@{3}: rebase (finish): returning to refs/heads/topic$
)GIT";
    for (size_t p; (p = want.find("^M")) != std::string::npos;) want.replace(p, 2, "\r");
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic
git rebase master; git log --oneline --graph -5; git rebase master
git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic
git rebase c1; echo rc=$?; git status; echo R > f3; git add f3; GIT_EDITOR=true git rebase --continue; echo rc=$?
GIT_SEQUENCE_EDITOR="sed -i -e 2s/^pick/squash/ -e 3s/^pick/reword/" GIT_EDITOR="sed -i 1s/\$/!/" git rebase -i master; git log --format='%s|%b' -3
echo dirty > f2; git rebase --autostash -f HEAD~1; cat f2; git reflog -4
)GIT"), want);
}

TEST(nxsh_git_archive) {
    // git archive as git 2.43 writes it: tar, tgz and zip byte for byte
    // (hashes), prefixes, pathspecs, export-subst and export-ignore, extra
    // files, tar.umask, --mtime and errors; and add --chmod ("$" ends a line).
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(100755 587be6b4c3f93f93c489c0111bba5596147a26cb 0	d/e/c$
835fa3337c6b214b$
12fff24e8ccf1dcd$
97d21be0828e63f6$
12fff24e8ccf1dcd$
drwxrwxr-x root/root         0 2026-12-01 09:00 p/$
drwxrwxr-x root/root         0 2026-12-01 09:00 p/d/$
-rw-rw-r-- root/root         5 2026-12-01 09:00 p/d/b$
drwxrwxr-x root/root         0 2026-12-01 09:00 p/d/e/$
-rwxrwxr-x root/root         2 2026-12-01 09:00 p/d/e/c$
a$
big$
d/$
d/b$
d/e/$
d/e/c$
Archive:  ../o.zip$
Zip file size: 1188 bytes, number of entries: 6$
-rw----     0.0 fat        3 tx stor 26-Dec-01 09:00 a$
-rw----     0.0 fat     1092 tx defN 26-Dec-01 09:00 big$
drwx---     0.0 fat        0 bx stor 26-Dec-01 09:00 d/$
-rw----     0.0 fat        5 bx stor 26-Dec-01 09:00 d/b$
drwx---     0.0 fat        0 bx stor 26-Dec-01 09:00 d/e/$
-rwxr-xr-x  2.3 unx        2 tx stor 26-Dec-01 09:00 d/e/c$
6 files, 1102 bytes uncompressed, 526 bytes compressed:  52.3%$
.gitattributes$
a$
d/$
d/b$
d/e/$
d/e/c$
subst$
35466adc872710b96d1cf64319a17693048d2a42 attrs$
drwxrwxr-x root/root         0 2026-12-01 09:00 q/$
-rw-rw-r-- root/root         3 2026-12-01 09:00 q/a$
-rw-rw-r-- root/root         5 2026-12-01 09:00 v.txt$
fatal: pathspec 'nope' did not match any files$
rc=128$
fatal: Unknown archive format 'x'$
rc=128$
fatal: Argument not supported for format 'tar': -7$
rc=128$
drwxr-xr-x root/root         0 2001-09-09 01:46 d/$
-rw-r--r-- root/root         5 2001-09-09 01:46 d/b$
drwxr-xr-x root/root         0 2001-09-09 01:46 d/e/$
-rw-r--r-- root/root         2 2001-09-09 01:46 d/e/c$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(git init -q r; cd r; mkdir -p d/e; echo hi > a; printf "bin\0x" > d/b; echo x > d/e/c; seq 1 300 > big
git add .; git add --chmod=+x d/e/c; git ls-files -s d/e/c; git commit -qm m
h() { sha256sum | cut -c1-16; }
git archive HEAD | h; git archive --format=zip HEAD | h; git archive --format=tgz HEAD | h; git archive --format=zip -9 HEAD | h
git archive --prefix=p/ HEAD d | tar tvf -; git archive HEAD^{tree} | tar tf -
git archive -o ../o.zip HEAD; unzip -Z ../o.zip
echo '$Format:%H %s$' > subst; printf 'subst export-subst\nbig export-ignore\n' > .gitattributes; git add .; git commit -qm attrs
git archive HEAD | tar tf -; git archive HEAD subst | tar xOf - subst
git archive --add-virtual-file=v.txt:hello --prefix=q/ HEAD a | tar tvf -
git archive HEAD nope; echo rc=$?; git archive --format=x HEAD; echo rc=$?; git archive -7 HEAD; echo rc=$?
git -c tar.umask=022 archive --mtime=@1000000000 HEAD d | tar tvf -
)GIT"), want);
}

TEST(nxsh_git_submodule) {
    // git submodule as git 2.43 runs it: add, status, update --remote,
    // summary, foreach, deinit, update --init, clone --recurse-submodules;
    // submodules in status, diff --submodule, mv and rm ("$" ends a line).
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Cloning into '/gw/r/sub'...$
done.$
 6ab57f9d383f41b742cb07a5757f135773d85d28 s2 (heads/master)$
 6ab57f9d383f41b742cb07a5757f135773d85d28 sub (heads/master)$
[submodule "sub"]$
	path = sub$
	url = ../sub$
[submodule "s2"]$
	path = s2$
	url = ../sub$
gitdir: ../.git/modules/sub$
/gw/sub$
From /gw/sub$
   6ab57f9..5c31a05  master     -> origin/master$
Submodule path 'sub': checked out '5c31a050f7669d3de13a65866cd714c82697487b'$
 M sub$
Submodule sub 6ab57f9..5c31a05:$
  > s3$
* sub 6ab57f9...5c31a05 (1):$
  > s3$
$
On branch master$
Changes not staged for commit:$
  (use "git add <file>..." to update what will be committed)$
  (use "git restore <file>..." to discard changes in working directory)$
  (commit or discard the untracked or modified content in submodules)$
	modified:   sub (new commits, modified content, untracked content)$
$
no changes added to commit (use "git add" and/or "git commit -a")$
1 .M SCMU 16$
Submodule sub contains modified content$
Submodule sub 6ab57f9..5c31a05:$
diff --git a/sub/n b/sub/n$
new file mode 100644$
index 0000000..8ba3a16$
--- /dev/null$
+++ b/sub/n$
@@ -0,0 +1 @@$
+n$
diff --git a/sub/s b/sub/s$
index b478595..6dc7df6 100644$
--- a/sub/s$
+++ b/sub/s$
@@ -1 +1,2 @@$
 s$
+x$
diff --git a/sub b/sub$
index 6ab57f9..5c31a05 160000$
--- a/sub$
+++ b/sub$
@@ -1 +1 @@$
-Subproject commit 6ab57f9d383f41b742cb07a5757f135773d85d28$
+Subproject commit 5c31a050f7669d3de13a65866cd714c82697487b-dirty$
Entering 's2'$
s2 s2 s2$
Entering 'sub'$
sub sub sub$
M  .gitmodules$
R  s2 -> moved$
gitdir: ../.git/modules/s2$
 6ab57f9d383f41b742cb07a5757f135773d85d28 moved (heads/master)$
 5c31a050f7669d3de13a65866cd714c82697487b sub (remotes/origin/HEAD)$
Cleared directory 'moved'$
Submodule 's2' (../sub) unregistered for path 'moved'$
0$
warning: could not look up configuration 'remote.origin.url'. Assuming this repository is its own authoritative upstream.$
Submodule 's2' (/gw/sub) registered for path 'moved'$
Submodule path 'moved': checked out '6ab57f9d383f41b742cb07a5757f135773d85d28'$
 6ab57f9d383f41b742cb07a5757f135773d85d28 moved (heads/master)$
 6ab57f9d383f41b742cb07a5757f135773d85d28 moved (6ab57f9)$
 5c31a050f7669d3de13a65866cd714c82697487b sub (heads/master)$
M  .gitmodules$
D  sub$
s2$
sub$
 6ab57f9d383f41b742cb07a5757f135773d85d28 moved (heads/master)$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a
git submodule add ../sub 2>&1; git submodule add -q ../sub s2; git commit -qm add; git submodule status
cat .gitmodules; cat sub/.git; git config submodule.sub.url
(cd ../sub; echo n > n; git add n; git commit -qm s3)
git submodule update --remote sub; git status -s; git diff --submodule=log; git submodule summary
echo x >> sub/s; echo u > sub/u; git status; git status --porcelain=v2 | cut -c1-12
git diff --submodule=diff; git diff
git -C sub checkout -q -- s; rm sub/u; git commit -qam up
git submodule foreach 'echo $name $sm_path $displaypath'
git mv s2 moved; git status -s; cat moved/.git; git commit -qm mv; git submodule status
git submodule deinit moved; ls moved | wc -l; git submodule update --init moved 2>&1; git submodule status moved
cd ..; git clone -q --recurse-submodules r c 2>&1; git -C c submodule status
cd r; git rm -q sub; git status -s; ls .git/modules; git submodule status
)GIT"), want);
}

TEST(nxsh_git_octopus) {
    // git merge with several branches (git's octopus: the conflicts only on
    // the last one, then committed), rebase -r redoing an octopus merge and
    // rebase --update-refs, as git 2.43 does them ("$" ends a line).
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Trying simple merge with b1$
Trying simple merge with b2$
Trying simple merge with b3$
Merge made by the 'octopus' strategy.$
 m  | 2 +-$
 x1 | 1 +$
 x2 | 1 +$
 x3 | 1 +$
 4 files changed, 4 insertions(+), 1 deletion(-)$
 create mode 100644 x1$
 create mode 100644 x2$
 create mode 100644 x3$
*---.   771bb9f Merge branches 'b1', 'b2' and 'b3'$
|\ \ \  $
| | | * 88362f2 m3$
| | | * fd4afef x3$
| | * | ae438fe x2$
| | |/  $
| * / ff86690 x1$
| |/  $
* / 8c293f8 y$
|/  $
* 23ddebb m$
* 7de9c12 a$
771bb9f HEAD@{0}: merge b1 b2 b3: Merge made by the 'octopus' strategy.$
Trying simple merge with b1$
Trying simple merge with b3$
Trying simple merge with c2$
Simple merge did not work, trying automatic merge.$
Auto-merging m$
ERROR: content conflict in m$
fatal: merge program failed$
Automatic merge failed; fix conflicts and then commit the result.$
rc=1$
UU m$
A  x1$
A  x3$
ff86690858da0b63170ea7ff00e87a0e197d0afd$
88362f2f849a3f22cd280434b000802c991f0522$
68651159c35812fed733eb916a8b3778787c7b65$
Merge branches 'b1', 'b3' and 'c2' into t1$
$
# Conflicts:$
#	m$
[t1 fb9390c] Merge branches 'b1', 'b3' and 'c2' into t1$
Merge branches 'b1', 'b3' and 'c2' into t1|8c293f87c44e72399c8036ee6f4c95ab2ca9e59c ff86690858da0b63170ea7ff00e87a0e197d0afd 88362f2f849a3f22cd280434b000802c991f0522 68651159c35812fed733eb916a8b3778787c7b65$
Trying simple merge with c2$
Trying simple merge with b3$
Simple merge did not work, trying automatic merge.$
Auto-merging m$
ERROR: content conflict in m$
fatal: merge program failed$
Automated merge did not work.$
Should not be doing an octopus.$
Merge with strategy octopus failed.$
rc=2$
Trying simple merge with ff86690858da0b63170ea7ff00e87a0e197d0afd$
Trying simple merge with ae438fe084d35c3c5465588242b78c465073af86$
Trying simple merge with 88362f2f849a3f22cd280434b000802c991f0522$
Merge made by the 'octopus' strategy.$
Successfully rebased and updated refs/heads/t3.$
*---.   8ce84f7 Merge branches 'b1', 'b2' and 'b3'$
|\ \ \  $
| | | * 88362f2 m3$
| | | * fd4afef x3$
| | * | ae438fe x2$
| | |/  $
| * / ff86690 x1$
| |/  $
* | 31a8a14 u$
* | 8c293f8 y$
|/  $
Successfully rebased and updated refs/heads/st.$
Updated the following refs with --update-refs:$
	refs/heads/mid$
d19303a (HEAD -> st) s2$
b0489bb (mid) s1$
31a8a14 (up) u$
8c293f8 (t2) y$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q r; cd r; c a; printf '1\n2\n3\n' > m; git add m; git commit -qm m
git branch b1; git branch b2; git branch b3
git checkout -q b1; c x1; git checkout -q b2; c x2; git checkout -q b3; c x3; sed -i s/3/three/ m; git commit -qam m3
git checkout -q -b c2 master; sed -i s/3/THREE/ m; git commit -qam m3b; git checkout -q master; c y
git merge b1 b2 b3 2>&1; git log --graph --oneline; git reflog -1
git checkout -q -b t1 master~1; git merge b1 b3 c2 2>&1; echo rc=$?; git status --short; cat .git/MERGE_HEAD; cat .git/MERGE_MSG
echo y > m; git add m; git commit --no-edit; git log -1 --format='%s|%P'
git checkout -q -b t2 master~1; git merge c2 b3 b1 2>&1; echo rc=$?; git status --short
git checkout -q -b up master~1; c u
git checkout -q -b t3 master; git rebase -r up 2>&1 | tr '\r' '\n' | grep -v '^Rebasing\|^ *$'; git log --graph --oneline -7
git checkout -q -b st up~1; c s1; git branch mid; c s2; git rebase --update-refs up 2>&1 | tr '\r' '\n' | grep -v '^Rebasing\|^ *$'; git log --oneline --decorate -4
)GIT"), want);
}

TEST(nxsh_git_graph) {
    // log --graph (an octopus merge), colors, --parents/--source: as git
    // 2.43 prints them ("^[" stands for ESC; "$" ends each line, to keep
    // the spaces before it).
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(*-.   7adf892 (HEAD -> master, tag: v1) octo$
|\ \  $
* \ \   110a2b0 Merge branch 'b'$
|\ \ \  $
| | |/  $
| |/|   $
| * | 378d6b8 (b) b1$
* | |   a9a919a Merge branch 'a'$
|\ \ \  $
| |/ /  $
|/| |   $
| * | c72a86b (a) a1$
| |/  $
* / 8342fc8 m1$
|/  $
* ab284a4 base$
*^[[33m-^[[m^[[33m.^[[m   ^[[33m7adf892^[[m^[[33m (^[[m^[[1;36mHEAD^[[m^[[33m -> ^[[m^[[1;32mmaster^[[m^[[33m, ^[[m^[[1;33mtag: ^[[m^[[1;33mv1^[[m^[[33m)^[[m octo$
^[[31m|^[[m^[[32m\^[[m ^[[33m\^[[m  $
* ^[[32m\^[[m ^[[33m\^[[m   ^[[33m110a2b0^[[m Merge branch 'b'$
^[[34m|^[[m^[[33m\^[[m ^[[32m\^[[m ^[[33m\^[[m  $
^[[34m|^[[m ^[[33m|^[[m ^[[32m|^[[m^[[33m/^[[m  $
^[[34m|^[[m ^[[33m|^[[m^[[33m/^[[m^[[32m|^[[m   $
^[[34m|^[[m * ^[[32m|^[[m ^[[33m378d6b8^[[m^[[33m (^[[m^[[1;32mb^[[m^[[33m)^[[m b1$
 f1 | 3 ^[[32m++^[[m^[[31m-^[[m$
 1 file changed, 2 insertions(+), 1 deletion(-)$
$
^[[1mdiff --git a/f1 b/f1^[[m$
^[[1mindex df967b9..2adf5b3 100644^[[m$
^[[1m--- a/f1^[[m$
^[[1m+++ b/f1^[[m$
^[[36m@@ -1 +1,2 @@^[[m$
^[[31m-base^[[m$
^[[32m+^[[m^[[32mx^[[m^[[41m ^[[m$
^[[32m+^[[m	^[[32my^[[m$
c72a86b ab284a4	a a1$
ab284a4	a base$
)GIT";
    for (size_t p; (p = want.find("^[")) != std::string::npos;) want.replace(p, 2, "\033");
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; git checkout -q -b a; c a1; git checkout -q master; c m1
git checkout -q -b b; c b1; git checkout -q master; git merge -q --no-edit a; git merge -q --no-edit b
C=$(git commit-tree HEAD^{tree} -p HEAD -p a~1 -p b -m octo); git reset -q --hard $C; git tag v1
git log --graph --oneline --decorate --all
git log --graph --color --format='%C(auto)%h%d %s' -3
printf 'x \n\ty\n' > f1; git diff --color --stat --patch
git log --oneline --parents --source -2 a
)GIT"), want);
}

TEST(nxsh_git_for_each_ref) {
    // git for-each-ref as git 2.43 prints it: atoms, sorting (version:),
    // %(if)/%(align), --shell quoting, trailers, upstream/push, filters,
    // errors; and git branch/tag --sort/--format ("$" ends each line).
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(hint: You have created a nested tag. The object referred to by your new tag is$
hint: already a tag. If you meant to tag the object that it points to, use:$
hint: $
hint: 	git tag -f v2.0-rc1 v1.10^{}$
hint: Disable this message with "git config advice.nestedTag false"$
5b5382b48cd696836204813f0efdbf20640d5122 commit	refs/heads/master$
45de5aa0f1e48354cbd6acffab905de9a0885d63 commit	refs/heads/topic$
5b5382b48cd696836204813f0efdbf20640d5122 commit	refs/remotes/origin/HEAD$
5b5382b48cd696836204813f0efdbf20640d5122 commit	refs/remotes/origin/master$
ab284a4d55a231f7df122b6f95185ceaaceb6c65 commit	refs/remotes/origin/side$
917f00e4d5f928e26f76395e758076b436ec9503 commit	refs/remotes/origin/topic$
ab284a4d55a231f7df122b6f95185ceaaceb6c65 commit	refs/tags/v1.0$
d9f7d1f7e4a6b2710527d629c60df128eed9ae95 tag	refs/tags/v1.10$
010191d7f1c569c9a173dc6fdf3a393eec84cf24 tag	refs/tags/v2.0-rc1$
master commit 5b5382b origin/master  origin/master$
topic commit 45de5aa origin/side [ahead 2] $
v2.0-rc1 tag Ada Lovelace nested$
v1.10 commit Ada Lovelace release$
v1.0   base$
master      |$
topic       |$
none refs/remotes$
none refs/remotes$
none refs/remotes$
none refs/remotes$
n='master' s='second'$
Ada <ada@example.com>$
|Body line.$
$
Signed-off-by: Ada <ada@example.com>$
Fixes: #12$
|*$
refs/heads/master /gw/r$
refs/remotes/origin/HEAD $
error: malformed object name side$
fatal: unknown field name: bogus$
rc=128$
error: malformed format string %(refname$
usage: git for-each-ref [<options>] [<pattern>]$
   or: git for-each-ref [--points-at <object>]$
   or: git for-each-ref [--merged [<commit>]] [--no-merged [<commit>]]$
   or: git for-each-ref [--contains [<commit>]] [--no-contains [<commit>]]$
$
    -s, --[no-]shell      quote placeholders suitably for shells$
    -p, --[no-]perl       quote placeholders suitably for perl$
    --[no-]python         quote placeholders suitably for python$
    --[no-]tcl            quote placeholders suitably for Tcl$
    --[no-]omit-empty     do not output a newline after empty formatted refs$
$
    --[no-]count <n>      show only <n> matched refs$
    --[no-]format <format>$
                          format to use for the output$
    --[no-]color[=<when>] respect format colors$
    --[no-]exclude <pattern>$
                          exclude refs which match pattern$
    --[no-]sort <key>     field name to sort on$
    --[no-]points-at <object>$
                          print only refs which points at the given object$
    --merged <commit>     print only refs that are merged$
    --no-merged <commit>  print only refs that are not merged$
    --contains <commit>   print only refs which contain the commit$
    --no-contains <commit>$
                          print only refs which don't contain the commit$
    --[no-]ignore-case    sorting and filtering are case insensitive$
    --[no-]stdin          read reference patterns from stdin$
$
rc=129$
topic$
master$
v1.0            base$
v1.10           release$
v2.0-rc1        nested$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q up; cd up; c base; git commit -q --allow-empty -m 'second

Body line.

Signed-off-by: Ada <ada@example.com>
Fixes: #12'; git tag v1.0 HEAD~1; git tag -a -m 'release' v1.10; git tag -a -m 'nested' v2.0-rc1 v1.10; git branch side HEAD~1; cd ..
git clone -q up r; cd r; git checkout -q -b topic origin/side; c t1; git push -q origin topic 2>/dev/null; c t2; git checkout -q master
git for-each-ref
git for-each-ref --format='%(refname:short) %(objecttype) %(objectname:short) %(upstream:short) %(upstream:track) %(push:short)' refs/heads
git for-each-ref --sort=-version:refname --format='%(refname:lstrip=2) %(*objecttype) %(taggername) %(contents:subject)' refs/tags
git for-each-ref --format='%(if)%(upstream)%(then)%(align:12)%(refname:short)%(end)|%(else)none %(refname:rstrip=-2)%(end)' refs/heads refs/remotes
git for-each-ref --shell --format='n=%(refname:short) s=%(subject)' refs/heads/master
git for-each-ref --format='%(trailers:key=Signed-off-by,valueonly)|%(contents:body)|%(HEAD)' refs/heads/master
git for-each-ref --count=2 --sort=refname --points-at=HEAD --format='%(refname) %(worktreepath)'
git for-each-ref --merged=topic --no-contains=side --format='%(refname:short)'
git for-each-ref --format='%(bogus)'; echo rc=$?
git for-each-ref --format='%(refname'; echo rc=$?
git branch --sort=-refname --format='%(refname:short)'
git tag --sort=version:refname -n1
)GIT"), want);
}

TEST(nxsh_git_worktree) {
    // git worktree as git 2.43 runs it: add (new, existing, detached,
    // refused), list (plain, porcelain, -v), lock, remove, move, prune; a
    // commit in a linked work tree, git branch's "+ " and -vv path, and
    // checkout/branch -d refusing a branch another work tree has.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Preparing worktree (new branch 'wt')$
HEAD is now at b72bb6c second$
Preparing worktree (new branch 'nb')$
HEAD is now at ab284a4 base$
Preparing worktree (detached HEAD b72bb6c)$
HEAD is now at b72bb6c second$
rc=0$
Preparing worktree (checking out 'side')$
HEAD is now at b72bb6c second$
Preparing worktree (checking out 'side')$
fatal: 'side' is already used by worktree at '/gw/w4'$
rc=128$
/gw/r   b72bb6c [master]$
/gw/w2  ab284a4 [nb]$
/gw/w3  b72bb6c (detached HEAD)$
/gw/w4  b72bb6c [side]$
/gw/wt  b72bb6c [wt]$
worktree /gw/r$
HEAD b72bb6c03540503d8d45078e3f3314e63436d4ea$
branch refs/heads/master$
$
worktree /gw/w2$
HEAD ab284a4d55a231f7df122b6f95185ceaaceb6c65$
branch refs/heads/nb$
$
* master b72bb6c second$
+ nb     ab284a4 (/gw/w2) base$
+ side   b72bb6c (/gw/w4) second$
+ wt     b72bb6c (/gw/wt) second$
fatal: 'nb' is already used by worktree at '/gw/w2'$
rc=128$
/gw/w2  ab284a4 [nb]$
	locked: on a stick$
fatal: cannot remove a locked working tree, lock reason: on a stick$
use 'remove -f -f' to override or unlock first$
rc=128$
fatal: 'w2' contains modified or untracked files, use --force to delete it$
rc=128$
/gw/r    b72bb6c [master]$
/gw/w3b  b72bb6c (detached HEAD)$
/gw/w4   b72bb6c [side] prunable$
/gw/wt   b72bb6c [wt]$
Removing worktrees/w4: gitdir file points to non-existent location$
/gw/r/.git/worktrees/wt$
/gw/r/.git$
/gw/wt$
+ master$
  nb$
  side$
* wt$
error: cannot delete branch 'wt' used by worktree at '/gw/wt'$
rc=1$
error: need a subcommand$
usage: git worktree add [-f] [--detach] [--checkout] [--lock [--reason <string>]]$
                        [--orphan] [(-b | -B) <new-branch>] <path> [<commit-ish>]$
   or: git worktree list [-v | --porcelain [-z]]$
   or: git worktree lock [--reason <string>] <worktree>$
   or: git worktree move <worktree> <new-path>$
   or: git worktree prune [-n] [-v] [--expire <expire>]$
   or: git worktree remove [-f] <worktree>$
   or: git worktree repair [<path>...]$
   or: git worktree unlock <worktree>$
$
rc=129$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; c second; git branch side
git worktree add ../wt; git worktree add -b nb ../w2 HEAD~1; git worktree add --detach ../w3; echo rc=$?
git worktree add ../w4 side; git worktree add ../w5 side; echo rc=$?
git worktree list; git worktree list --porcelain | head -8
git branch -vv; git checkout -q nb; echo rc=$?
git worktree lock --reason "on a stick" w2; git worktree list -v | grep -A1 w2; git worktree remove w2; echo rc=$?
git worktree unlock w2; echo x > ../w2/new; git worktree remove w2; echo rc=$?; git worktree remove --force w2
git worktree move w3 ../w3b; rm -r ../w4; git worktree list; git worktree prune -v
cd ../wt; c inwt; git rev-parse --git-dir --git-common-dir --show-toplevel; git branch; cd ../r; git branch -d wt; echo rc=$?
git worktree; echo rc=$?
)GIT"), want);
}

TEST(nxsh_git_bisect) {
    // git bisect as git 2.43 runs it: start, good/bad, skip (git's step away
    // from a skipped commit), log, reset, terms of your own, run, and what
    // git branch and git status say during a bisect.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Bisecting: 3 revisions left to test after this (roughly 2 steps)$
[85f91350b2c7adc4ad5ce133639db0dfe6b68725] c5$
* (no branch, bisect started on master)$
  master$
HEAD detached at 85f9135$
You are currently bisecting, started from branch 'master'.$
  (use "git bisect reset" to get back to the original branch)$
Bisecting: 3 revisions left to test after this (roughly 2 steps)$
[4b4cd087289a692bef7cb0be2353e299769327e8] c3$
Bisecting: 3 revisions left to test after this (roughly 2 steps)$
[254dd04ce79f30dc4010078163fcc840cee29305] c6$
Bisecting: 1 revision left to test after this (roughly 1 step)$
[3c4a260c56b9dfb88ade7caef3fe8e5b85875508] c7$
3c4a260c56b9dfb88ade7caef3fe8e5b85875508 is the first bad commit$
commit 3c4a260c56b9dfb88ade7caef3fe8e5b85875508$
Author: Ada Lovelace <ada@example.com>$
Date:   Tue Dec 1 10:07:00 2026 +0100$
$
    c7$
$
 f   | 2 +-$
 log | 1 +$
 2 files changed, 2 insertions(+), 1 deletion(-)$
rc=0$
git bisect good 254dd04ce79f30dc4010078163fcc840cee29305$
# bad: [3c4a260c56b9dfb88ade7caef3fe8e5b85875508] c7$
git bisect bad 3c4a260c56b9dfb88ade7caef3fe8e5b85875508$
# first bad commit: [3c4a260c56b9dfb88ade7caef3fe8e5b85875508] c7$
Previous HEAD position was 3c4a260 c7$
Switched to branch 'master'$
Bisecting: 3 revisions left to test after this (roughly 2 steps)$
[85f91350b2c7adc4ad5ce133639db0dfe6b68725] c5$
running 'sh' '-c' 'grep -q c6 log && exit 1; exit 0'$
Bisecting: 1 revision left to test after this (roughly 1 step)$
[3c4a260c56b9dfb88ade7caef3fe8e5b85875508] c7$
running 'sh' '-c' 'grep -q c6 log && exit 1; exit 0'$
Bisecting: 0 revisions left to test after this (roughly 0 steps)$
[254dd04ce79f30dc4010078163fcc840cee29305] c6$
running 'sh' '-c' 'grep -q c6 log && exit 1; exit 0'$
254dd04ce79f30dc4010078163fcc840cee29305 is the first slow commit$
commit 254dd04ce79f30dc4010078163fcc840cee29305$
Author: Ada Lovelace <ada@example.com>$
Date:   Tue Dec 1 10:06:00 2026 +0100$
$
    c6$
$
 f   | 2 +-$
 log | 1 +$
 2 files changed, 2 insertions(+), 1 deletion(-)$
bisect found first bad commit$
rc=0$
Your current terms are fast for the old state$
and slow for the new state.$
Previous HEAD position was 254dd04 c6$
Switched to branch 'master'$
You need to start by "git bisect start"$
$
rc=1$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> log; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
git init -q r; cd r; for i in 1 2 3 4 5 6 7 8 9; do c "c$i"; done
git bisect start HEAD HEAD~8; git branch; git status | head -3
git bisect skip; git bisect skip; git bisect good; git bisect bad; echo rc=$?
git bisect log | tail -4; git bisect reset
git bisect start --term-old=fast --term-new=slow HEAD HEAD~8
git bisect run sh -c 'grep -q c6 log && exit 1; exit 0'; echo rc=$?
git bisect terms; git bisect reset
git bisect foo; echo rc=$?
)GIT"), want);
}

TEST(nxsh_git_notes) {
    // git notes as git 2.43 keeps them: the notes commits (same hashes),
    // append, the notes git log prints and %N, a union merge, copy and remove.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(error: Cannot add notes. Found existing notes for object 137149c285c414add8b222671224c5f82ea41b94. Use '-f' to overwrite existing notes$
rc=1$
401c01d826b37d606025e490c65215938f94fdfc 137149c285c414add8b222671224c5f82ea41b94$
234496b1caf2c7682b8441f9b866a7e2420d9748 8837e5aa92b5bd68593531d9000435db8df9fb90$
163306d54bb291480527f78c024d81bbea5ab3ec$
137149c two$
Notes:$
    first$
    $
    second$
$
8837e5a one$
Notes:$
    third$
$
[first$
$
second$
]$
Concatenating local and remote notes for 137149c285c414add8b222671224c5f82ea41b94$
first$
$
second$
$
o$
error: Cannot copy notes. Found existing notes for object 137149c285c414add8b222671224c5f82ea41b94. Use '-f' to overwrite existing notes$
Removing note for object HEAD$
Removing note for object HEAD~1$
0$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
git init -q r; cd r; c one; c two
git notes add -m "first" -m "second"; git notes add -m x; echo rc=$?
git notes append -m third HEAD~1; git notes list; git rev-parse refs/notes/commits
git log --oneline --notes; git log -1 --format='[%N]'
git notes --ref other add -m o HEAD; git notes merge -s union other; git notes show
git notes copy HEAD~1 HEAD; git notes remove HEAD HEAD~1; git notes list | wc -l
)GIT"), want);
}

TEST(nxsh_git_am) {
    // git am as git 2.43 does it: the commits it makes (same hashes, with
    // the signoff), a patch that fails and git's messages, --skip, --abort.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(Applying: two$
Applying: three$
56756d8426d867906ac8e6b44f912b009fe4c398 Ada Lovelace 2026-12-01 10:03:00 +0100$
three$
$
Signed-off-by: Ada Lovelace <ada@example.com>$
$
acd0685778c5834bdb57d1d87f306968582ecf5a Ada Lovelace 2026-12-01 10:02:00 +0100$
two$
$
Signed-off-by: Ada Lovelace <ada@example.com>$
$
error: patch failed: f:1$
error: f: patch does not apply$
hint: Use 'git am --show-current-patch=diff' to see the failed patch$
Applying: two$
Patch failed at 0001 two$
When you have resolved this problem, run "git am --continue".$
If you prefer to skip this patch, run "git am --skip" instead.$
To restore the original branch and stop patching, run "git am --abort".$
rc=128$
rc=0$
fatal: Resolve operation not in progress, we are not resuming.$
eb66d09 other$
9a517be one$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "a\n$n\n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
git init -q r; cd r; c one; c "[x] two"; c three
git format-patch -q -2 -o ../p; git reset -q --hard HEAD~2
git am -s ../p/*; git log -2 --format='%H %an %ad%n%B' --date=iso
git reset -q --hard HEAD~2; c other
git am ../p/0001*; echo rc=$?; git am --skip; echo rc=$?
git am -3 --abort; git log --oneline | cat
)GIT"), want);
}

TEST(nxsh_git_gc) {
    // The housekeeping commands as git 2.43 runs them: pack-refs, the
    // counts before and after gc, what fsck finds and --lost-found.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(9f03ae3c51fca12dc09021a73863a08c6306b2d3$
# pack-refs with: peeled fully-peeled sorted $
9ed41b5d003ad585c8cf4bfde5b452c74bf848c6 refs/heads/master$
999e9c5ca3990d4981b98a3db31826b4e4857f5a refs/tags/v1$
count: 11$
in-pack: 0$
packs: 0$
prune-packable: 0$
garbage: 0$
dangling tree 9f03ae3c51fca12dc09021a73863a08c6306b2d3$
rc=0$
count: 0$
in-pack: 9$
packs: 1$
prune-packable: 0$
garbage: 0$
rc=0$
dangling commit 9ed41b5d003ad585c8cf4bfde5b452c74bf848c6$
rc=0$
9ed41b5d003ad585c8cf4bfde5b452c74bf848c6$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "a\n$n\n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
git init -q r; cd r; c one; c two; git tag v1; c three
echo lost > l; git add l; git write-tree; git rm -q --cached l; rm l
git pack-refs --all; cat .git/packed-refs; ls .git/refs/tags
git count-objects -v | grep -v size
git fsck; echo rc=$?
git gc -q --prune=now; git count-objects -v | grep -v size
git fsck --unreachable; echo rc=$?
git reset -q --hard HEAD~1; git reflog expire --expire-unreachable=now --all; git prune -n
git fsck --lost-found; echo rc=$?; ls .git/lost-found/commit
)GIT"), want);
}

TEST(nxsh_git_rebase_apply) {
    // git rebase --apply as git 2.43 runs it (git am's patches, a 3-way
    // stop, --continue) and describe with --exclude and --match.
    setenv("TZ", "UTC", 1);
    tzset();
    std::string pre =
        "export GIT_AUTHOR_DATE=\"2026-12-01T10:00:00+0100\" GIT_COMMITTER_DATE=\"2026-12-01T10:00:00+0100\"\n"
        "git config --global user.name \"Ada Lovelace\"; git config --global user.email ada@example.com\n"
        "git config --global init.defaultBranch master\nexport TERM=dumb\nrm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw\n";
    std::string want = R"GIT(v1-1-g89e9800$
First, rewinding head to replay your work on top of it...$
Applying: t1$
Applying: change b$
Using index info to reconstruct a base tree...$
M	f$
Falling back to patching base and 3-way merge...$
Auto-merging f$
CONFLICT (content): Merge conflict in f$
error: Failed to merge in the changes.$
hint: Use 'git am --show-current-patch=diff' to see the failed patch$
Patch failed at 0002 change b$
Resolve all conflicts manually, mark them as resolved with$
"git add/rm <conflicted_files>", then run "git rebase --continue".$
You can instead skip this commit: run "git rebase --skip".$
To abort and get back to the state before "git rebase", run "git rebase --abort".$
rc=1$
UU f$
A  n3$
* (no branch, rebasing topic)$
Applying: change b$
rc=0$
84167d1 change b$
079b51e t1$
89e9800 b to X$
97316a4 base$
84167d1 HEAD@{0}: rebase (finish): returning to refs/heads/topic$
)GIT";
    for (size_t p; (p = want.find("$\n")) != std::string::npos;) want.erase(p, 1);
    CHECK_EQ(sh(pre + R"GIT(n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "a\n$2\nc\n" > f; echo $n > n$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
git init -q r; cd r; c base b; git tag -a -m one v1
git checkout -q -b topic; c t1 b; c "change b" B
git checkout -q master; c "b to X" X; git tag v2
git describe --tags --exclude v2 --match 'v*'
git checkout -q topic; git rebase --apply master; echo rc=$?
git status --short; git branch | head -1
printf "a\nXB\nc\n" > f; git add f; git rebase --continue; echo rc=$?
git log --format='%h %s' | cat
git reflog -1 | cat
)GIT"), want);
}

TEST(nxsh_ssh_config_and_errors) {
    vfs::mkdirs("/switch/OpenCodeNX/.ssh");
    vfs::write_file("/switch/OpenCodeNX/.ssh/config",
                    "Host dev\n  HostName dev.example.org\n  User alice\n  Port 2200\n  IdentityFile ~/.ssh/dev_key\n"
                    "Host *.example.org dev\n  User bob\n  Compression yes\nMatch host dev.example.org\n  ServerAliveInterval 30\n"
                    "Host *\n  Port 22\n  ConnectTimeout 5\n");
    std::string g = sh("ssh -G dev");
    CHECK(starts_with(g, "host dev\n"));
    for (const char* line : {"\nhostname dev.example.org\n", "\nuser alice\n", "\nport 2200\n", "\ncompression yes\n",
                             "\nconnecttimeout 5\n", "\nidentityfile ~/.ssh/dev_key\n", "\nserveraliveinterval 30\n"})
        CHECK(contains(g, line));
    g = sh("ssh -G -o User=carol -p 9 dev");
    CHECK(contains(g, "\nuser carol\n"));
    CHECK(contains(g, "\nport 9\n"));
    CHECK_EQ(sh("ssh -G -o Bogus=1 x; echo st=$?"), std::string("command-line line 0: Bad configuration option: bogus\nst=255\n"));
    vfs::write_file("/switch/OpenCodeNX/.ssh/config", "Host x\n  Foo bar\n");
    CHECK_EQ(sh("ssh -G x; echo st=$?"), std::string("/switch/OpenCodeNX/.ssh/config: line 2: Bad configuration option: foo\n"
                                                     "/switch/OpenCodeNX/.ssh/config: terminating, 1 bad configuration options\nst=255\n"));
    vfs::remove_file("/switch/OpenCodeNX/.ssh/config");
    CHECK(starts_with(sh("ssh -V"), "OpenCodeNX ssh, libssh2 1.11.1, Mbed TLS 3."));
    CHECK(starts_with(sh("ssh; echo st=$?"), "usage: ssh [-46AaCfGgKkMNnqsTtVvXxYy]"));
    CHECK(ends_with(sh("ssh; echo st=$?"), "\nst=255\n"));
    CHECK(contains(sh("ssh -Q cipher"), "\nchacha20-poly1305@openssh.com\n") || starts_with(sh("ssh -Q cipher"), "chacha20-poly1305@openssh.com\n"));
    CHECK(contains(sh("ssh -Q kex"), "curve25519-sha256\n"));
    // A closed port: OpenSSH's message and 255.
    CHECK_EQ(sh("ssh -p 1 127.0.0.1 true; echo st=$?"), std::string("ssh: connect to host 127.0.0.1 port 1: Connection refused\nst=255\n"));
    // Jump hosts and proxies: the first jump host is connected to first;
    // a ProxyCommand that isn't a stdio forward or a proxy client can't run.
    CHECK_EQ(sh("ssh -J 127.0.0.1:1 host true; echo st=$?"), std::string("ssh: connect to host 127.0.0.1 port 1: Connection refused\nst=255\n"));
    // As OpenSSH with OpenBSD's nc: a refused connection says nothing more.
    CHECK_EQ(sh("ssh -o 'ProxyCommand=nc 127.0.0.1 1' host true; echo st=$?"),
             std::string("Connection closed by UNKNOWN port 65535\nst=255\n"));
    CHECK_EQ(sh("ssh -o 'ProxyCommand=nc -X 5 -x 127.0.0.1:1 %h %p' host true; echo st=$?"),
             std::string("Connection closed by UNKNOWN port 65535\nst=255\n"));
    CHECK_EQ(sh("ssh -o 'ProxyCommand=/usr/bin/proxytunnel -p x:1 -d %h:%p' host true; echo st=$?"),
             std::string("ssh: ProxyCommand \"/usr/bin/proxytunnel -p x:1 -d host:22\" can't run on the console: it takes ssh -W, "
                         "nc, ncat, netcat, connect-proxy and socat commands\n"
                         "Connection closed by UNKNOWN port 65535\nst=255\n"));
    CHECK_EQ(sh("ssh -W nowhere host; echo st=$?"), std::string("Bad stdio forwarding specification 'nowhere'\nst=255\n"));
    // Whichever of ProxyJump and ProxyCommand comes first wins.
    CHECK(contains(sh("ssh -G -J a -o ProxyCommand=nc x"), "\nproxyjump a\n"));
    CHECK(!contains(sh("ssh -G -J a -o ProxyCommand=nc x"), "proxycommand"));
    CHECK(starts_with(sh("scp; echo st=$?"), "usage: scp [-346ABCOpqRrsTv]"));
    CHECK(starts_with(sh("sftp; echo st=$?"), "usage: sftp [-46AaCfNpqrv]"));
    CHECK(starts_with(sh("sshpass; echo st=$?"), "Usage: sshpass [-f|-d|-p|-e[env_var]] [-hV] command parameters\n"));
    // scp between local files copies them here.
    vfs::write_file("/scp_a.txt", "local copy\n");
    CHECK_EQ(sh("scp /scp_a.txt /scp_b.txt && cat /scp_b.txt"), std::string("local copy\n"));
    vfs::remove_file("/scp_a.txt");
    vfs::remove_file("/scp_b.txt");
    // Permission checks see the network and what gets written.
    nxsh::Analysis a = nxsh::analyze("scp host:/x /dl/", "/");
    CHECK(a.network);
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/dl") != a.write_paths.end());
    a = nxsh::analyze("sshpass -p pw rm /y", "/");
    CHECK(a.network);
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/y") != a.write_paths.end());
    a = nxsh::analyze("ssh-keygen -t ed25519 -f /k -N ''", "/");
    CHECK(std::find(a.write_paths.begin(), a.write_paths.end(), "/k.pub") != a.write_paths.end());
    CHECK(!a.network);
    CHECK(nxsh::analyze("ssh-keyscan host", "/").network);
}

// -L, -R and -D as OpenSSH 9.6 reads them (ssh -G prints what it made of them).
TEST(nxsh_ssh_forward_specs) {
    auto g = [](const std::string& opts) { return sh("ssh -G " + opts + " x; echo st=$?"); };
    CHECK(contains(g("-L 8000:h:22"), "\nlocalforward 8000 [h]:22\n"));
    CHECK(contains(g("-L 1.2.3.4:8000:h:22"), "\nlocalforward [1.2.3.4]:8000 [h]:22\n"));
    CHECK(contains(g("-L '*:8000:h:22'"), "\nlocalforward [*]:8000 [h]:22\n"));
    CHECK(contains(g("-L :8000:h:22"), "\nlocalforward []:8000 [h]:22\n"));
    CHECK(contains(g("-L [::1]:8000:[fe80::1]:22"), "\nlocalforward [::1]:8000 [fe80::1]:22\n"));
    CHECK(contains(g("-L 8000:h:ssh"), "\nlocalforward 8000 [h]:22\n"));
    CHECK(contains(g("-L 08000:h:22"), "\nlocalforward 8000 [h]:22\n"));
    CHECK(contains(g("-L h:8000:h2:22"), "\nlocalforward [h]:8000 [h2]:22\n"));
    CHECK(contains(g("-R 8000"), "\nremoteforward 8000 [socks]:0\n"));
    CHECK(contains(g("-R 0"), "\nremoteforward 0 [socks]:0\n"));
    CHECK(contains(g("-R 1.2.3.4:8000"), "\nremoteforward [1.2.3.4]:8000 [socks]:0\n"));
    CHECK(contains(g("-R 0:h:22"), "\nremoteforward 0 [h]:22\n"));
    CHECK(contains(g("-D 1080"), "\ndynamicforward 1080\n"));
    CHECK(contains(g("-D [::1]:1080"), "\ndynamicforward [::1]:1080\n"));
    CHECK(contains(g("-o 'LocalForward=8000 h:22'"), "\nlocalforward 8000 [h]:22\n"));
    CHECK(contains(g("-o DynamicForward=1080"), "\ndynamicforward 1080\n"));
    CHECK(contains(g("-o RemoteForward=8000"), "\nremoteforward 8000 [socks]:0\n"));
    CHECK(!contains(g("-o ClearAllForwardings=yes -L 9000:a:1"), "localforward"));
    for (const char* bad : {"8000", "0:h:22", "8000:h:0", "70000:h:22", "8000:h", "8000:h:22:x", "8000:h:22:x:y", "-1:h:22",
                            "[h:8000:x:22"})
        CHECK_EQ(g(std::string("-L '") + bad + "'"), "Bad local forwarding specification '" + std::string(bad) + "'\nst=255\n");
    CHECK_EQ(g("-D 0"), std::string("Bad dynamic forwarding specification '0'\nst=255\n"));
    CHECK_EQ(g("-D 1080:h"), std::string("Bad dynamic forwarding specification '1080:h'\nst=255\n"));
    CHECK_EQ(g("-R 8000:h:0"), std::string("Bad remote forwarding specification '8000:h:0'\nst=255\n"));
    CHECK_EQ(g("-o LocalForward=8000"), std::string("command-line line 0: Missing target argument.\nst=255\n"));
    CHECK_EQ(g("-o LocalForward=8000:h:22"), std::string("command-line line 0: Missing target argument.\nst=255\n"));
    CHECK_EQ(g("-o DynamicForward=x"), std::string("command-line line 0: Bad forwarding specification.\nst=255\n"));
    CHECK(contains(g("-L 8000:/tmp/s"), "is not supported on the console"));
    // The config file's forms, and OpenSSH's messages for bad ones.
    vfs::mkdirs("/switch/OpenCodeNX/.ssh");
    const std::string cfg = "/switch/OpenCodeNX/.ssh/config";
    auto conf = [&](const std::string& line) {
        vfs::write_file(cfg, "Host x\n  " + line + "\n");
        return sh("ssh -G x; echo st=$?");
    };
    CHECK(contains(conf("LocalForward 1.2.3.4:8000 h:22"), "\nlocalforward [1.2.3.4]:8000 [h]:22\n"));
    CHECK(contains(conf("RemoteForward 8000"), "\nremoteforward 8000 [socks]:0\n"));
    CHECK(contains(conf("DynamicForward localhost:1080"), "\ndynamicforward [localhost]:1080\n"));
    CHECK_EQ(conf("LocalForward 8000:h:22"),
             cfg + " line 2: Missing target argument.\n" + cfg + ": terminating, 1 bad configuration options\nst=255\n");
    CHECK_EQ(conf("LocalForward 0 h:22"),
             cfg + " line 2: Bad forwarding specification.\n" + cfg + ": terminating, 1 bad configuration options\nst=255\n");
    CHECK_EQ(conf("RemoteForward 8000 x"),
             cfg + " line 2: Bad forwarding specification.\n" + cfg + ": terminating, 1 bad configuration options\nst=255\n");
    CHECK_EQ(conf("DynamicForward 1080 x"), cfg + " line 2: keyword dynamicforward extra arguments at end of line\n" + cfg +
                                                ": terminating, 1 bad configuration options\nst=255\n");
    vfs::remove_file(cfg);
    // -f needs something to do in the background.
    CHECK_EQ(sh("ssh -f x; echo st=$?"), std::string("Cannot fork into background without a command to execute.\nst=255\n"));
    CHECK_EQ(sh("ssh -o ForkAfterAuthentication=yes x; echo st=$?"),
             std::string("Cannot fork into background without a command to execute.\nst=255\n"));
}

// ssh-agent and ssh-add, with OpenSSH 9.6's messages; -T has each key sign
// and checks the signature.
// The romfs files the NRO carries packed: as they are, Brotli or gzip.
TEST(zip_bundled_files) {
    std::string text;
    for (int i = 0; i < 2000; i++) text += "line " + std::to_string(i) + ": the quick brown fox\n";
    size_t n = BrotliEncoderMaxCompressedSize(text.size());
    std::string br(n, '\0');
    CHECK(BrotliEncoderCompress(11, 22, BROTLI_MODE_TEXT, text.size(), (const uint8_t*)text.data(), &n, (uint8_t*)&br[0]));
    br.resize(n);
    std::string back;
    CHECK(zip::unbrotli(br, back) && back == text);
    CHECK(!zip::unbrotli(br.substr(0, br.size() / 2), back));
    CHECK(!zip::unbrotli(br, back, 1000));
    std::string gz;
    CHECK(zip::gzip(text, gz));
    vfs::mkdirs("/bundled");
    CHECK(vfs::write_file("/bundled/a.js.br", br));
    CHECK(vfs::write_file("/bundled/b.js.gz", gz));
    CHECK(vfs::write_file("/bundled/c.js", "plain"));
    CHECK(vfs::write_file("/bundled/c.js.br", br));
    CHECK(zip::read_bundled("/bundled/a.js", back) && back == text);
    CHECK(zip::read_bundled("/bundled/b.js", back) && back == text);
    CHECK(zip::read_bundled("/bundled/c.js", back) && back == "plain");
    CHECK(!zip::read_bundled("/bundled/d.js", back));
    for (const char* f : {"a.js.br", "b.js.gz", "c.js", "c.js.br"}) vfs::remove_file(std::string("/bundled/") + f);

    // node runs from a romfs packed as the NRO's is: only .js.br files.
    char tmpl[] = "/tmp/oc_romfs_XXXXXX";
    const char* dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    std::filesystem::path src = std::filesystem::path(OC_SOURCE_DIR) / "romfs/js/node";
    std::filesystem::create_directories(std::filesystem::path(dir) / "js/node");
    int packed = 0;
    for (auto& e : std::filesystem::directory_iterator(src)) {
        if (e.path().extension() != ".js") continue;
        std::ifstream in(e.path(), std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        std::string js = ss.str();
        size_t m = BrotliEncoderMaxCompressedSize(js.size());
        std::string out(m, '\0');
        if (!BrotliEncoderCompress(5, 22, BROTLI_MODE_TEXT, js.size(), (const uint8_t*)js.data(), &m, (uint8_t*)&out[0])) continue;
        out.resize(m);
        std::ofstream(std::filesystem::path(dir) / "js/node" / (e.path().filename().string() + ".br"), std::ios::binary) << out;
        packed++;
    }
    CHECK(packed > 100);
    vfs::set_romfs(dir);
    CHECK_EQ(sh("node -e 'console.log(require(\"util\").format(\"%s=%d\", \"a\", 1), require(\"path\").join(\"x\", \"y\"))'"),
             std::string("a=1 x/y\n"));
    vfs::set_romfs(OC_SOURCE_DIR "/romfs");
    std::filesystem::remove_all(dir);
}

// ─────────────────────── The terminal and the interactive shell ───────────────────────

// What a terminal shows, without the escapes that move the cursor or colour.
static std::string tty_plain(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= 0x40 && s[i] <= 0x7e)) i++;
            continue;
        }
        if (s[i] == '\r') continue;
        o += s[i];
    }
    return o;
}

struct TtyRig {
    std::mutex m;
    std::string out;
    nxsh::Tty tty{[this](const std::string& s) { std::lock_guard<std::mutex> l(m); out += s; }};
    std::string seen() { std::lock_guard<std::mutex> l(m); return out; }
    bool wait_for(const std::string& text, int ms = 5000) {
        for (int i = 0; i < ms / 10; i++) {
            if (tty_plain(seen()).find(text) != std::string::npos) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
};

TEST(nxsh_tty_line_editing) {
    TtyRig r;
    std::vector<std::string> hist = {"echo first", "echo second"};
    nxsh::Tty::LineOpts lo;
    lo.history = &hist;
    std::string line;
    // Typing, ^A, ^K, the arrows, a word rubbed out with ^W.
    r.tty.input("world\x01hello \x05!\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("hello world!"));
    r.tty.input("abc def\x17xyz\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("abc xyz"));
    r.tty.input("one two\x01\x0b" "three\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("three"));
    // Up twice walks back through the history; down comes forward again.
    r.tty.input("\x1b[A\x1b[A\x1b[B\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("echo second"));
    // ^R finds a line by what it holds.
    r.tty.input("\x12" "fir\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("echo first"));
    // Left, then a character put in the middle; Delete.
    r.tty.input("ac\x1b[Db\x1b[3~\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("ab"));
    // A password isn't shown.
    nxsh::Tty::LineOpts hidden;
    hidden.echo = false;
    r.out.clear();
    r.tty.input("s3cret\n");
    CHECK(r.tty.read_line("Password: ", line, hidden));
    CHECK_EQ(line, std::string("s3cret"));
    CHECK_EQ(tty_plain(r.seen()), std::string("Password: \n"));
    // ^C typed while nothing reads the keys stops what runs and drops the
    // typeahead; typed at a line being read, it gives an empty line.
    r.tty.interrupted = false;
    r.tty.input("abc\x03");
    CHECK(r.tty.interrupted.load());
    r.tty.interrupted = false;
    r.tty.input("ok\n");
    CHECK(r.tty.read_line("$ ", line, lo));
    CHECK_EQ(line, std::string("ok"));
    bool intr = false, done = false;
    r.out.clear();
    std::thread rl([&] { done = r.tty.read_line("$ ", line, lo, &intr); });
    CHECK(r.wait_for("$ "));
    r.tty.input("abc\x03");
    rl.join();
    CHECK(done);
    CHECK(intr);
    CHECK_EQ(line, std::string());
    CHECK(!r.tty.interrupted.load());
    r.tty.input("\x04");
    CHECK(!r.tty.read_line("$ ", line, lo));
    // Cooked output turns \n into \r\n; raw sends it as it is.
    r.out.clear();
    r.tty.write("a\nb");
    r.tty.set_raw(true);
    r.tty.write("c\nd");
    r.tty.set_raw(false);
    CHECK_EQ(r.seen(), std::string("a\r\nbc\nd"));
    r.tty.resize(30, 100);
    CHECK_EQ(r.tty.rows(), 30);
    CHECK_EQ(r.tty.cols(), 100);
    // read -n takes characters as they come.
    std::string got;
    r.tty.input("xyz");
    CHECK(r.tty.read_chars(2, '\n', true, got));
    CHECK_EQ(got, std::string("xy"));
}

TEST(nxsh_tty_interactive_shell) {
    vfs::mkdirs("/switch/OpenCodeNX");
    vfs::write_file("/switch/OpenCodeNX/.bashrc", "PS1='$ '\nalias hi='echo hello from bashrc'\n");
    vfs::remove_file("/switch/OpenCodeNX/.bash_history");
    TtyRig r;
    nxsh::Options o;
    o.cwd = "/";
    o.env["HOME"] = "/switch/OpenCodeNX";
    int code = -1;
    std::thread t([&] { code = nxsh::interactive(r.tty, o); });
    r.tty.input("hi\n");
    CHECK(r.wait_for("hello from bashrc\n$ "));
    // A line that goes on: PS2.
    r.tty.input("for i in 1 2\ndo echo n=$i\ndone\n");
    CHECK(r.wait_for("> do echo n=$i\n> done\nn=1\nn=2\n"));
    // $? stays across lines; the up arrow runs a line again.
    r.tty.input("false\necho st=$?\n\x1b[A\n");
    CHECK(r.wait_for("st=1\n"));
    CHECK(r.wait_for("echo st=$?\nst=0\n"));
    // read asks at the terminal.
    r.tty.input("read -p 'Name? ' n; echo \"got $n\"\nbob\n");
    CHECK(r.wait_for("Name? bob\ngot bob\n"));
    // The terminal's size, as stty and tput see it, and after a resize.
    r.tty.resize(30, 100);
    r.tty.input("stty size; tput cols; echo $COLUMNS; tty\n");
    CHECK(r.wait_for("30 100\n100\n100\n/dev/pts/0\n"));
    // ^C stops the command running, and the shell carries on.
    auto t0 = std::chrono::steady_clock::now();
    r.tty.input("echo sleeping; sleep 20; echo not-reached\n");
    CHECK(r.wait_for("sleeping\n"));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    r.tty.input("\x03");
    r.tty.input("echo after\n");
    CHECK(r.wait_for("^C\n$ echo after\nafter\n"));
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
    CHECK(tty_plain(r.seen()).find("\nnot-reached") == std::string::npos);
    // A background job: its number and pid, then Done before a later prompt.
    r.tty.input("sleep 0.05 &\nsleep 0.3\n");
    CHECK(r.wait_for("$ sleep 0.05 &\n[1] "));
    CHECK(r.wait_for("$ sleep 0.3\n[1]+  Done                       sleep 0.05\n$ "));
    // exit, with its status, and the history kept for next time.
    r.tty.input("exit 3\n");
    t.join();
    CHECK_EQ(code, 3);
    CHECK(tty_plain(r.seen()).find("$ exit 3\nexit\n") != std::string::npos);
    std::string hist;
    CHECK(vfs::read_file("/switch/OpenCodeNX/.bash_history", hist));
    CHECK(hist.find("echo st=$?\n") != std::string::npos);
    CHECK(hist.find("exit 3\n") != std::string::npos);

    // ^D at an empty prompt leaves with the last status.
    TtyRig r2;
    std::thread t2([&] { code = nxsh::interactive(r2.tty, o); });
    r2.tty.input("(exit 6)\n\x04");
    t2.join();
    CHECK_EQ(code, 6);
    // As bash 5.2 does: the prompt left as it is, and exit below it.
    CHECK(tty_plain(r2.seen()).find("(exit 6)\n$ \nexit\n") != std::string::npos);
    // One command, as bash -c.
    TtyRig r3;
    CHECK_EQ(nxsh::interactive(r3.tty, o, "echo once; exit 2"), 2);
    CHECK_EQ(tty_plain(r3.seen()), std::string("once\n"));
    vfs::remove_file("/switch/OpenCodeNX/.bashrc");
    vfs::remove_file("/switch/OpenCodeNX/.bash_history");
}

TEST(nxsh_stty_tput) {
    CHECK_EQ(sh("stty size; echo st=$?"), std::string("stty: 'standard input': Inappropriate ioctl for device\nst=1\n"));
    CHECK_EQ(sh("TERM=xterm-256color; tput setaf 1; tput setaf 12; tput setab 200; tput sgr0; tput cup 4 9; tput colors"),
             std::string("\033[31m\033[94m\033[48;5;200m\033(B\033[m\033[5;10H256\n"));
    CHECK_EQ(sh("tput -T dumb cols; tput -T dumb lines; tput -T dumb colors; tput -T dumb bold; echo st=$?; tput -T dumb clear; echo st=$?"),
             std::string("80\n-1\n-1\nst=1\nst=2\n"));
    CHECK_EQ(sh("tput -T xterm-256color nosuch; echo st=$?; tput -T foo cols; echo st=$?; TERM= tput cols; echo st=$?"),
             std::string("tput: unknown terminfo capability 'nosuch'\nst=4\ntput: unknown terminal \"foo\"\nst=3\n"
                         "tput: No value for $TERM and no -T specified\nst=2\n"));
    // Nothing to clear without a terminal.
    CHECK_EQ(sh("clear; reset; echo done"), std::string("done\n"));
}

// ── WASI (nxsh_wasi.cpp), with modules put together byte by byte ──

namespace wasmb {
std::string uleb(uint64_t v) {
    std::string o;
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        o += (char)(v ? b | 0x80 : b);
    } while (v);
    return o;
}
std::string sleb(int64_t v) {
    std::string o;
    while (true) {
        uint8_t b = v & 0x7f;
        v >>= 7;
        bool done = (v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40));
        o += (char)(done ? b : b | 0x80);
        if (done) return o;
    }
}
std::string name(const std::string& s) { return uleb(s.size()) + s; }
std::string section(int id, const std::string& body) { return std::string(1, (char)id) + uleb(body.size()) + body; }
// "iiii:i": i32 and (I) i64 parameters, then the results.
std::string functype(const std::string& sig) {
    size_t colon = sig.find(':');
    std::string p = sig.substr(0, colon), r = sig.substr(colon + 1), o = "\x60";
    auto types = [](const std::string& t) {
        std::string v = uleb(t.size());
        for (char ch : t) v += (char)(ch == 'I' ? 0x7e : 0x7f);
        return v;
    };
    return o + types(p) + types(r);
}
std::string i32(int32_t v) { return "\x41" + sleb(v); }
std::string i64(int64_t v) { return "\x42" + sleb(v); }
std::string call(uint32_t f) { return "\x10" + uleb(f); }
std::string load(uint32_t off = 0) { return std::string("\x28\x02", 2) + uleb(off); }
std::string store(uint32_t off = 0) { return std::string("\x36\x02", 2) + uleb(off); }
const std::string drop = "\x1a";
std::string le32(uint32_t v) { return std::string((const char*)&v, 4); }
// A module importing WASI functions (name, signature) in this order, with a
// memory, data at fixed places and _start's code.
std::string module(const std::vector<std::pair<std::string, std::string>>& imports, const std::string& code,
                   const std::vector<std::pair<uint32_t, std::string>>& data) {
    std::string types = uleb(imports.size() + 1), imps = uleb(imports.size());
    for (size_t i = 0; i < imports.size(); i++) {
        types += functype(imports[i].second);
        imps += name("wasi_snapshot_preview1") + name(imports[i].first) + std::string(1, '\0') + uleb(i);
    }
    types += functype(":");
    std::string funcs = uleb(1) + uleb(imports.size());
    std::string mem = uleb(1) + std::string(1, '\0') + uleb(1);
    std::string exps = uleb(2) + name("memory") + std::string("\x02\x00", 2) + name("_start") + std::string(1, '\0') + uleb(imports.size());
    std::string body = uleb(0) + code + "\x0b";
    std::string codes = uleb(1) + uleb(body.size()) + body;
    std::string ds = uleb(data.size());
    for (auto& d : data) ds += std::string(1, '\0') + i32((int32_t)d.first) + "\x0b" + name(d.second);
    return std::string("\0asm\x01\0\0\0", 8) + section(1, types) + section(2, imps) + section(3, funcs) + section(5, mem) +
           section(7, exps) + section(10, codes) + section(11, ds);
}
// A module with threads (wasi-threads): it imports a shared memory (1 to 4
// pages), proc_exit and thread-spawn (functions 0 and 1), and exports
// _start (2) and wasi_thread_start (3), whose code each has one i32 local
// after its parameters.
std::string atomic(uint8_t op, uint32_t off = 0) { return std::string("\xfe", 1) + (char)op + std::string(1, '\x02') + uleb(off); }
std::string threads_module(const std::string& start, const std::string& thread) {
    std::string types = uleb(4) + functype("i:") + functype("i:i") + functype(":") + functype("ii:");
    std::string imps = uleb(3) + name("env") + name("memory") + std::string("\x02\x03", 2) + uleb(1) + uleb(4) +
                       name("wasi_snapshot_preview1") + name("proc_exit") + std::string(1, '\0') + uleb(0) +
                       name("wasi") + name("thread-spawn") + std::string(1, '\0') + uleb(1);
    std::string funcs = uleb(2) + uleb(2) + uleb(3);
    std::string exps = uleb(2) + name("_start") + std::string(1, '\0') + uleb(2) + name("wasi_thread_start") +
                       std::string(1, '\0') + uleb(3);
    std::string b1 = uleb(1) + uleb(1) + "\x7f" + start + "\x0b", b2 = uleb(1) + uleb(1) + "\x7f" + thread + "\x0b";
    std::string codes = uleb(2) + uleb(b1.size()) + b1 + uleb(b2.size()) + b2;
    return std::string("\0asm\x01\0\0\0", 8) + section(1, types) + section(2, imps) + section(3, funcs) +
           section(7, exps) + section(10, codes);
}
}  // namespace wasmb

TEST(nxsh_wasi_threads) {
    using namespace wasmb;
    vfs::mkdirs("/wt");
    const std::string block = "\x02\x40", loop = "\x03\x40", end = "\x0b";
    auto get = [](int n) { return "\x20" + uleb(n); };
    auto set = [](int n) { return "\x21" + uleb(n); };
    // Three threads each add 1 to [0] a thousand times, then 1 to [4] and
    // notify it; _start waits on [4] until it is 3 and exits with [0] / 100.
    std::string spawn3;
    for (int i = 0; i < 3; i++) spawn3 += i32(i) + call(1) + i32(0) + "\x4c" + "\x04\x40" + i32(1) + call(0) + end;
    std::string wait3 = block + loop + i32(4) + atomic(0x10) + "\x22" + uleb(0) + i32(3) + "\x46" + "\x0d" + uleb(1) +
                        i32(4) + get(0) + i64(-1) + atomic(0x01) + drop + "\x0c" + uleb(0) + end + end;
    std::string count = block + loop + get(2) + i32(1000) + "\x4e" + "\x0d" + uleb(1) + i32(0) + i32(1) + atomic(0x1e) +
                        drop + get(2) + i32(1) + "\x6a" + set(2) + "\x0c" + uleb(0) + end + end + i32(4) + i32(1) +
                        atomic(0x1e) + drop + i32(4) + i32(1) + atomic(0x00) + drop;
    CHECK(vfs::write_file("/wt/th1.wasm", threads_module(spawn3 + wait3 + i32(0) + atomic(0x10) + i32(100) + "\x6e" + call(0), count)));
    CHECK_EQ(sh("cd /wt && for i in 1 2 3; do wasi th1.wasm; echo st=$?; done"), std::string("st=30\nst=30\nst=30\n"));
    // A thread's trap ends them all, _start waiting too.
    CHECK(vfs::write_file("/wt/th2.wasm", threads_module(spawn3 + wait3, std::string(1, '\0'))));
    std::string out = sh("cd /wt && wasi th2.wasm; echo st=$?");
    CHECK(out.find("wasi: th2.wasm: [trap] unreachable") == 0);
    CHECK(out.find("st=134\n") != std::string::npos);
    // proc_exit in a thread is the program's exit.
    CHECK(vfs::write_file("/wt/th3.wasm", threads_module(spawn3 + wait3, i32(9) + call(0))));
    CHECK_EQ(sh("cd /wt && wasi th3.wasm; echo st=$?"), std::string("st=9\n"));
    // Threads that never end stop when _start returns, and with the time limit.
    std::string spin = loop + "\x0c" + uleb(0) + end;
    CHECK(vfs::write_file("/wt/th4.wasm", threads_module(spawn3, spin)));
    CHECK_EQ(sh("cd /wt && wasi th4.wasm; echo st=$?"), std::string("st=0\n"));
    CHECK(vfs::write_file("/wt/th5.wasm", threads_module(spawn3 + wait3, spin)));
    nxsh::Options o;
    o.cwd = "/wt";
    o.timeout_ms = 300;
    auto t0 = std::chrono::steady_clock::now();
    nxsh::Result r = nxsh::run("wasi th5.wasm; echo st=$?", o);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.timed_out);
    CHECK(ms < 3000);
}

TEST(nxsh_wasi_programs) {
    using namespace wasmb;
    vfs::mkdirs("/wt");
    // Its arguments to stdout, NULs between them, then "hello"; argc as its
    // exit status.
    std::string t1 = module({{"fd_write", "iiii:i"}, {"proc_exit", "i:"}, {"args_sizes_get", "ii:i"}, {"args_get", "ii:i"}},
                            i32(200) + i32(204) + call(2) + drop + i32(300) + i32(400) + call(3) + drop +
                            i32(0) + i32(400) + store() + i32(0) + i32(204) + load() + store(4) +
                            i32(1) + i32(0) + i32(1) + i32(100) + call(0) + drop +
                            i32(1) + i32(8) + i32(1) + i32(100) + call(0) + drop +
                            i32(200) + load() + call(1),
                            {{8, le32(16) + le32(6)}, {16, "hello\n"}});
    CHECK(vfs::write_file("/wt/t1.wasm", t1));
    CHECK_EQ(sh("cd /wt && wasi t1.wasm a 'b c' > o.txt; echo st=$?; tr '\\0' '|' < o.txt"),
             std::string("st=3\nt1.wasm|a|b c|hello\n"));
    // What comes on stdin, to stdout and to out.txt (opened under fd 3).
    std::string t2 = module({{"fd_read", "iiii:i"}, {"fd_write", "iiii:i"}, {"path_open", "iiiiiIIii:i"}, {"fd_close", "i:i"}},
                            i32(0) + i32(0) + i32(1) + i32(100) + call(0) + drop +
                            i32(0) + i32(100) + load() + store(4) +
                            i32(1) + i32(0) + i32(1) + i32(104) + call(1) + drop +
                            i32(3) + i32(0) + i32(50) + i32(7) + i32(9) + i64(66) + i64(0) + i32(0) + i32(108) + call(2) + drop +
                            i32(108) + load() + i32(0) + i32(1) + i32(104) + call(1) + drop +
                            i32(108) + load() + call(3) + drop,
                            {{0, le32(1000) + le32(64)}, {50, "out.txt"}});
    CHECK(vfs::write_file("/wt/t2.wasm", t2));
    CHECK_EQ(sh("cd / && printf 'abc\\n' | wasi /wt/t2.wasm; cat /out.txt"), std::string("abc\nabc\n"));
    // --dir: the directory the guest sees as /.
    vfs::mkdirs("/wt/d");
    CHECK_EQ(sh("cd /wt && echo xyz | wasi --dir d::/ t2.wasm; cat d/out.txt"), std::string("xyz\nxyz\n"));
    // A trap, a file that isn't a module, and a loop stopped by the time limit.
    std::string t3 = module({{"proc_exit", "i:"}}, std::string(1, '\0'), {});
    CHECK(vfs::write_file("/wt/t3.wasm", t3));
    std::string out = sh("cd /wt && wasi t3.wasm; echo st=$?; wasi o.txt; echo st=$?");
    CHECK(out.find("wasi: t3.wasm: [trap] unreachable") == 0);
    CHECK(out.find("st=134\nwasi: o.txt: not a WebAssembly module\nst=1\n") != std::string::npos);
    std::string t4 = module({{"proc_exit", "i:"}}, std::string("\x03\x40\x0c\x00\x0b", 5), {});
    CHECK(vfs::write_file("/wt/t4.wasm", t4));
    nxsh::Options o;
    o.cwd = "/wt";
    o.timeout_ms = 300;
    auto t0 = std::chrono::steady_clock::now();
    nxsh::Result r = nxsh::run("wasi t4.wasm; echo st=$?", o);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.timed_out);
    CHECK(ms < 3000);
}

namespace oc::nxsh {
int pip_selftest_compare(const std::string& a, const std::string& b);
int pip_selftest_contains(const std::string& specs, const std::string& v, bool pre);
int pip_selftest_marker(const std::string& m, const std::string& extra);
std::string pip_selftest_normalize(const std::string& v);
}  // namespace oc::nxsh

TEST(pip_versions_specifiers_markers) {
    using namespace oc::nxsh;
    // PEP 440's order and spellings (as packaging has them).
    CHECK_EQ(pip_selftest_compare("1.0", "1.0.0"), 0);
    CHECK_EQ(pip_selftest_compare("1.0a1", "1.0"), -1);
    CHECK_EQ(pip_selftest_compare("1.0.dev1", "1.0a1"), -1);
    CHECK_EQ(pip_selftest_compare("1.0a1.dev1", "1.0a1"), -1);
    CHECK_EQ(pip_selftest_compare("1.0rc1", "1.0b2"), 1);
    CHECK_EQ(pip_selftest_compare("1.0", "1.0.post1"), -1);
    CHECK_EQ(pip_selftest_compare("1.0.post1.dev1", "1.0.post1"), -1);
    CHECK_EQ(pip_selftest_compare("1.0+local", "1.0"), 1);
    CHECK_EQ(pip_selftest_compare("1.0+abc", "1.0+1"), -1);
    CHECK_EQ(pip_selftest_compare("1!0.1", "2.0"), 1);
    CHECK_EQ(pip_selftest_compare("1.10", "1.9"), 1);
    CHECK_EQ(pip_selftest_normalize("1.0-1"), std::string("1.0.post1"));
    CHECK_EQ(pip_selftest_normalize("v1.0ALPHA2"), std::string("1.0a2"));
    CHECK_EQ(pip_selftest_normalize("1.0.0-preview.3"), std::string("1.0.0rc3"));
    CHECK_EQ(pip_selftest_normalize("1.0_dev7"), std::string("1.0.dev7"));
    CHECK_EQ(pip_selftest_normalize("1.0+Ubuntu-1"), std::string("1.0+ubuntu.1"));
    CHECK_EQ(pip_selftest_normalize("1.0-r4"), std::string("1.0.post4"));
    CHECK_EQ(pip_selftest_normalize("01.002"), std::string("1.2"));
    CHECK_EQ(pip_selftest_normalize("1.0x"), std::string(""));
    struct C {
        const char *spec, *v;
        bool pre;
        int want;
    };
    const C cs[] = {
        {"~=2.2", "2.3", false, 1},       {"~=2.2", "3.0", false, 0},        {"~=1.4.5", "1.4.9", false, 1},
        {"~=1.4.5", "1.5.0", false, 0},   {"==1.1.*", "1.1.5", false, 1},    {"==1.1.*", "1.2", false, 0},
        {"!=1.1.*", "1.2", false, 1},     {"<2", "2.0a1", true, 0},          {"<2.0a2", "2.0a1", false, 0},
        {">1.0", "1.0.post1", false, 0},  {">1.0", "1.0.1", false, 1},       {">=1.0,<2", "1.5", false, 1},
        {">=1.0,<2", "2.0", false, 0},    {"==1.0", "1.0+local", false, 1},  {"==1.0+local", "1.0", false, 0},
        {">=2.0rc1", "2.0rc2", false, 1}, {">=2.0", "2.1b1", false, 0},      {">=2.0", "2.1b1", true, 1},
        {"<=1.0", "1.0+x", false, 1},     {"===1.0", "1.0", false, 1},       {">1.0", "1.0+x", false, 0},
        {"", "3.0", false, 1},            {"==1.0.0", "1.0", false, 1},      {">=1.0 , < 3", "2", false, 1},
    };
    for (auto& c : cs) CHECK_EQ(pip_selftest_contains(c.spec, c.v, c.pre), c.want);
    // Markers, with CPython 3.15.3 on WASI.
    CHECK_EQ(pip_selftest_marker("python_version >= \"3.8\"", ""), 1);
    CHECK_EQ(pip_selftest_marker("python_version < '3.11'", ""), 0);
    CHECK_EQ(pip_selftest_marker("sys_platform == \"win32\"", ""), 0);
    CHECK_EQ(pip_selftest_marker("sys_platform == \"wasi\" and os_name == \"posix\"", ""), 1);
    CHECK_EQ(pip_selftest_marker("extra == \"Socks\"", "socks"), 1);
    CHECK_EQ(pip_selftest_marker("extra == \"socks\"", ""), 0);
    CHECK_EQ(pip_selftest_marker("platform_machine in \"x86_64 wasm32\"", ""), 1);
    CHECK_EQ(pip_selftest_marker("\"wasm\" not in platform_machine", ""), 0);
    CHECK_EQ(pip_selftest_marker("(python_version < \"3\" or implementation_name == \"cpython\") and platform_system != \"Windows\"", ""), 1);
    CHECK_EQ(pip_selftest_marker("python_full_version >= '3.15.0'", ""), 1);
    CHECK_EQ(pip_selftest_marker("os.name == 'posix'", ""), 1);
    CHECK_EQ(pip_selftest_marker("python_version >> '3'", ""), -1);
    CHECK_EQ(pip_selftest_marker("nonsense == '1'", ""), -1);
}

TEST(nxsh_pip) {
    // A runtime that is there as far as pip looks (nothing runs Python here).
    vfs::mkdirs("/switch/OpenCodeNX/python/lib");
    CHECK(vfs::write_file("/switch/OpenCodeNX/python/python.wasm", "\0asm"));
    CHECK(vfs::write_file("/switch/OpenCodeNX/python/VERSION", "3.15.3\n"));
    CHECK(vfs::write_file("/switch/OpenCodeNX/python/lib/python315.zip", ""));
    // Wheels, put together with zip.
    auto wheel = [](const std::string& name, const std::string& ver, const std::map<std::string, std::string>& files,
                    const std::string& meta_extra, const std::string& tag = "py3-none-any") {
        std::string dir = "/pw/src/" + name + "-" + ver, di = name + "-" + ver + ".dist-info";
        std::map<std::string, std::string> all = files;
        all[di + "/METADATA"] = "Metadata-Version: 2.1\nName: " + name + "\nVersion: " + ver + "\nSummary: " + name + " for tests\n" + meta_extra;
        all[di + "/WHEEL"] = "Wheel-Version: 1.0\nRoot-Is-Purelib: true\nTag: " + tag + "\n";
        std::string rec;
        for (auto& [p, d] : all) rec += p + ",,\n";
        if (!all.count(di + "/RECORD")) all[di + "/RECORD"] = rec + di + "/RECORD,,\n";
        for (auto& [p, d] : all) {
            vfs::mkdirs(vfs::dirname(dir + "/" + p));
            CHECK(vfs::write_file(dir + "/" + p, d));
        }
        sh("mkdir -p /pw/wheels && cd " + dir + " && zip -qr /pw/wheels/" + name + "-" + ver + "-" + tag + ".whl .");
    };
    wheel("alpha", "1.0", {{"alpha/__init__.py", "def main():\n    return 0\n"}},
          "Provides-Extra: fast\nRequires-Dist: beta>=2.0\nRequires-Dist: gamma; extra == 'fast'\n"
          "Requires-Dist: epsilon; python_version < '3.8'\nRequires-Dist: zeta; sys_platform == 'wasi'\n");
    CHECK(vfs::write_file("/pw/src/alpha-1.0/alpha-1.0.dist-info/entry_points.txt", "[console_scripts]\nalpha-cli = alpha:main\n"));
    sh("cd /pw/src/alpha-1.0 && zip -q /pw/wheels/alpha-1.0-py3-none-any.whl alpha-1.0.dist-info/entry_points.txt");
    wheel("beta", "1.0", {{"beta.py", "V = 1\n"}}, "");
    wheel("beta", "2.0", {{"beta.py", "V = 2\n"}}, "");
    wheel("beta", "2.1b1", {{"beta.py", "V = 3\n"}}, "");
    wheel("beta", "3.0", {{"beta.py", "V = 4\n"}}, "", "cp27-cp27mu-linux_x86_64");
    wheel("zeta", "0.1", {{"zeta/__init__.py", "Z = 1\n"}, {"zeta/sub/m.py", "M = 1\n"}}, "");
    wheel("bad", "1.0", {{"bad.py", "B = 1\n"}, {"bad-1.0.dist-info/RECORD", "bad.py,sha256=AAAA,6\n"}}, "");
    CHECK(vfs::write_file("/pw/wheels/gamma-0.5.tar.gz", "x"));

    CHECK_EQ(sh("cd /pw && pip install --no-index -f wheels alpha 2>&1; echo st=$?"),
             std::string("Looking in links: wheels\n"
                         "Processing ./wheels/alpha-1.0-py3-none-any.whl\n"
                         "Processing ./wheels/beta-2.0-py3-none-any.whl (from alpha)\n"
                         "Processing ./wheels/zeta-0.1-py3-none-any.whl (from alpha)\n"
                         "Installing collected packages: beta, zeta, alpha\n"
                         "Successfully installed alpha-1.0 beta-2.0 zeta-0.1\n"
                         "st=0\n"));
    const std::string site = "/switch/OpenCodeNX/python/lib/python3.15/site-packages";
    CHECK(vfs::is_file(site + "/zeta/sub/m.py"));
    CHECK(vfs::is_file(site + "/alpha-1.0.dist-info/REQUESTED"));
    CHECK(!vfs::exists(site + "/beta-2.0.dist-info/REQUESTED"));
    std::string inst;
    CHECK(vfs::read_file(site + "/alpha-1.0.dist-info/INSTALLER", inst) && inst == "nxsh\n");
    std::string rec;
    CHECK(vfs::read_file(site + "/alpha-1.0.dist-info/RECORD", rec));
    CHECK(contains(rec, "../../../bin/alpha-cli,sha256=") && contains(rec, "alpha/__init__.py,sha256=") &&
          contains(rec, "alpha-1.0.dist-info/RECORD,,\n"));
    std::string cli;
    CHECK(vfs::read_file("/switch/OpenCodeNX/python/bin/alpha-cli", cli) && starts_with(cli, "#!/usr/bin/env python3\n") &&
          contains(cli, "from alpha import main\n") && contains(cli, "sys.exit(main())"));
    CHECK_EQ(sh("pip list; pip freeze; pip show alpha | sed -n '1p;9,10p'; pip check"),
             std::string("Package Version\n------- -------\nalpha   1.0\nbeta    2.0\nzeta    0.1\n"
                         "alpha==1.0\nbeta==2.0\nzeta==0.1\n"
                         "Name: alpha\nRequires: beta, zeta\nRequired-by: \n"
                         "No broken requirements found.\n"));
    // Installed already; an extra brings what it asks for.
    CHECK_EQ(sh("cd /pw && pip install --no-index -f wheels 'beta>=1' 2>&1"),
             std::string("Looking in links: wheels\nRequirement already satisfied: beta>=1 in " + site + " (2.0)\n"));
    CHECK_EQ(sh("cd /pw && pip install --no-index -f wheels 'alpha[fast]' 2>&1; echo st=$?"),
             std::string("Looking in links: wheels\nRequirement already satisfied: alpha[fast] in " + site + " (1.0)\n"
                         "Requirement already satisfied: beta>=2.0 in " + site + " (from alpha[fast]) (2.0)\n"
                         "ERROR: Could not find a version that satisfies the requirement gamma (from versions: none)\n"
                         "ERROR: No matching distribution found for gamma\n"
                         "nxsh's pip installs pure-Python wheels (py3-none-any) only, and gamma has no such wheel for version 0.5 "
                         "(a source distribution needs building, or a wheel is for another system)\n"
                         "st=1\n"));
    // Pre-releases only when asked; versions that suit; wheels for elsewhere.
    CHECK_EQ(sh("cd /pw && pip install --no-index -f wheels -U --pre beta 2>&1 | tail -1; pip install --no-index -f wheels 'beta>3' 2>&1"),
             std::string("Successfully installed beta-2.1b1\n"
                         "Looking in links: wheels\n"
                         "ERROR: Could not find a version that satisfies the requirement beta>3 (from versions: 1.0, 2.0, 2.1b1)\n"
                         "ERROR: No matching distribution found for beta>3\n"
                         "nxsh's pip installs pure-Python wheels (py3-none-any) only, and beta has no such wheel for version 3.0 "
                         "(a source distribution needs building, or a wheel is for another system)\n"));
    // A wheel whose RECORD doesn't match leaves nothing behind.
    CHECK_EQ(sh("cd /pw && pip install -q --no-index -f wheels bad 2>&1; echo st=$?; pip list | grep -c bad"),
             std::string("ERROR: Could not install bad: the wheel's RECORD doesn't match bad.py\nst=1\n0\n"));
    CHECK(!vfs::exists(site + "/bad-1.0.dist-info"));
    // Uninstall, asked first.
    CHECK_EQ(sh("echo n | pip uninstall zeta; pip list | grep -c zeta"),
             std::string("Found existing installation: zeta 0.1\nUninstalling zeta-0.1:\n  Would remove:\n"
                         "    " + site + "/zeta-0.1.dist-info/*\n    " + site + "/zeta/*\nProceed (Y/n)? n\n1\n"));
    CHECK_EQ(sh("pip uninstall -y alpha zeta nothere 2>&1; echo st=$?; pip list"),
             std::string("Found existing installation: alpha 1.0\nUninstalling alpha-1.0:\n  Successfully uninstalled alpha-1.0\n"
                         "Found existing installation: zeta 0.1\nUninstalling zeta-0.1:\n  Successfully uninstalled zeta-0.1\n"
                         "WARNING: Skipping nothere as it is not installed.\nst=0\n"
                         "Package Version\n------- -------\nbeta    2.1b1\n"));
    CHECK(!vfs::exists(site + "/zeta") && !vfs::exists(site + "/alpha") && !vfs::exists("/switch/OpenCodeNX/python/bin/alpha-cli"));
    // An index page (PEP 503) from serve, with hashes; requirement files.
    std::string idx = "<!DOCTYPE html><html><body>\n";
    for (const char* f : {"beta-1.0-py3-none-any.whl", "beta-2.0-py3-none-any.whl", "zeta-0.1-py3-none-any.whl"}) {
        std::string d;
        CHECK(vfs::read_file(std::string("/pw/wheels/") + f, d));
        std::string sha = std::string(f).substr(0, 4) == "zeta" ? std::string(64, '0') : sha256_hex(d);
        idx += std::string("<a href=\"../../wheels/") + f + "#sha256=" + sha + "\" data-requires-python=\"&gt;=3.6\">" + f + "</a><br/>\n";
    }
    vfs::mkdirs("/pw/simple/beta");
    vfs::mkdirs("/pw/simple/zeta");
    CHECK(vfs::write_file("/pw/simple/beta/index.html", idx));
    CHECK(vfs::write_file("/pw/simple/zeta/index.html", idx));
    CHECK(vfs::write_file("/pw/req.txt", "# pinned\nbeta==1.0 \\\n  --hash=sha256:" + sha256_hex([] {
        std::string d;
        vfs::read_file("/pw/wheels/beta-1.0-py3-none-any.whl", d);
        return d;
    }()) + "\nzeta ; python_version < '3'\n"));
    CHECK_EQ(sh("cd /pw && serve -b 127.0.0.1 29197 > /dev/null 2>&1 & sleep 0.3; cd /pw;"
                "pip install -i http://127.0.0.1:29197/simple -r req.txt 2>&1;"
                "pip install -q -i http://127.0.0.1:29197/simple zeta 2>&1; echo st=$?;"
                "pip download -i http://127.0.0.1:29197/simple -d dl 'beta<2' 2>&1; ls dl; kill %1"),
             std::string("Looking in indexes: http://127.0.0.1:29197/simple\n"
                         "Collecting beta==1.0\n"
                         "  Downloading http://127.0.0.1:29197/wheels/beta-1.0-py3-none-any.whl (" + std::to_string([] {
                             std::string d;
                             vfs::read_file("/pw/wheels/beta-1.0-py3-none-any.whl", d);
                             return d.size();
                         }()) + " bytes)\n"
                         "Ignoring zeta: markers 'python_version < '3'' don't match your environment\n"
                         "Installing collected packages: beta\n"
                         "  Attempting uninstall: beta\n    Found existing installation: beta 2.1b1\n    Uninstalling beta-2.1b1:\n"
                         "      Successfully uninstalled beta-2.1b1\n"
                         "Successfully installed beta-1.0\n"
                         "ERROR: the file zeta-0.1-py3-none-any.whl doesn't match its sha256 on the index (expected " + std::string(64, '0') +
                         ", got " + [] {
                             std::string d;
                             vfs::read_file("/pw/wheels/zeta-0.1-py3-none-any.whl", d);
                             return sha256_hex(d);
                         }() + ")\nst=1\n"
                         "Looking in indexes: http://127.0.0.1:29197/simple\n"
                         "Collecting beta<2\n"
                         "  Downloading http://127.0.0.1:29197/wheels/beta-1.0-py3-none-any.whl (" + std::to_string([] {
                             std::string d;
                             vfs::read_file("/pw/wheels/beta-1.0-py3-none-any.whl", d);
                             return d.size();
                         }()) + " bytes)\n"
                         "Saved ./dl/beta-1.0-py3-none-any.whl\n"
                         "Successfully downloaded beta\n"
                         "beta-1.0-py3-none-any.whl\n"));
    // What pip can't do here, and what it says it is.
    CHECK_EQ(sh("cd /pw && pip install ./src 2>&1; pip install -e . 2>&1; pip wheel x 2>&1; echo st=$?"),
             std::string("ERROR: ./src: nxsh's pip installs wheels (.whl) only; it can't build a source tree or archive here\n"
                         "ERROR: editable installs (-e) need a source tree built here, and nxsh's pip installs wheels only\n"
                         "ERROR: unknown command \"wheel\" (nxsh's pip has install, download, uninstall, list, freeze, show, check and hash)\n"
                         "st=1\n"));
    CHECK(starts_with(sh("pip --version"), "pip (nxsh, OpenCodeNX "));
    CHECK(contains(sh("python3 -m pip --version"), " from " + site + " (python 3.15)\n"));
    CHECK_EQ(sh("pip hash /pw/wheels/gamma-0.5.tar.gz"),
             std::string("/pw/wheels/gamma-0.5.tar.gz:\n--hash=sha256:" + sha256_hex("x") + "\n"));
    sh("pip uninstall -qy beta; rm -r /pw /switch/OpenCodeNX/python");
}

TEST(pty_manager) {
    std::mutex m;
    std::vector<std::pair<std::string, Json>> events;
    auto has_event = [&](const std::string& type, const std::string& key, const Json& v) {
        for (int i = 0; i < 500; i++) {
            {
                std::lock_guard<std::mutex> l(m);
                for (auto& e : events)
                    if (e.first == type && (key.empty() || static_cast<const Json&>(e.second)[key] == v)) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    pty::Manager mgr([&](const std::string& type, Json p) { std::lock_guard<std::mutex> l(m); events.push_back({type, p}); }, "/");
    pty::Info info = mgr.create(Json::object());
    CHECK(info.running);
    CHECK_EQ(info.command, std::string("/bin/bash"));
    CHECK_EQ(info.title, "Terminal " + info.id.substr(info.id.size() - 4));
    CHECK(info.pid >= 4100);
    CHECK_EQ(mgr.list().size(), (size_t)1);
    CHECK(has_event("pty.created", "", Json()));
    Json j = info.to_json();
    CHECK_EQ(j["status"].str(), std::string("running"));
    CHECK_EQ(j["cwd"].str(), std::string("/"));

    std::mutex dm;
    std::string data, backlog;
    bool closed = false;
    int conn = mgr.connect(info.id, [&](const std::string& s) { std::lock_guard<std::mutex> l(dm); data += s; },
                           [&] { std::lock_guard<std::mutex> l(dm); closed = true; }, &backlog);
    CHECK(conn > 0);
    auto wait_data = [&](const std::string& text) {
        for (int i = 0; i < 500; i++) {
            {
                std::lock_guard<std::mutex> l(dm);
                if (tty_plain(backlog + data).find(text) != std::string::npos) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    mgr.input(info.id, "echo hi $((2+3)) \xc3\xa9\n");
    CHECK(wait_data("hi 5 \xc3\xa9\n"));
    Json up = Json::object();
    up["title"] = "build";
    Json size = Json::object();
    size["rows"] = 30;
    size["cols"] = 100;
    up["size"] = size;
    pty::Info after;
    CHECK(mgr.update(info.id, up, after));
    CHECK_EQ(after.title, std::string("build"));
    CHECK(has_event("pty.updated", "", Json()));
    mgr.input(info.id, "stty size\n");
    CHECK(wait_data("30 100\n"));
    // A page that connects later gets what was printed so far.
    std::string later;
    int conn2 = mgr.connect(info.id, [](const std::string&) {}, [] {}, &later);
    CHECK(tty_plain(later).find("hi 5") != std::string::npos);
    mgr.disconnect(info.id, conn2);
    mgr.input(info.id, "exit 4\n");
    CHECK(has_event("pty.exited", "exitCode", Json(4)));
    for (int i = 0; i < 200 && !closed; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(closed);
    pty::Info gone;
    CHECK(!mgr.get(info.id, gone));
    CHECK_EQ(mgr.list().size(), (size_t)0);
    CHECK_EQ(mgr.connect("nope", [](const std::string&) {}, [] {}, nullptr), 0);

    // A command that isn't a shell runs once.
    Json body = Json::object();
    body["command"] = "echo";
    Json args = Json::array();
    args.push_back("once");
    body["args"] = args;
    pty::Info one = mgr.create(body);
    CHECK(has_event("pty.exited", "id", Json(one.id)));
    // Deleting a terminal hangs it up.
    pty::Info two = mgr.create(Json::object());
    CHECK(mgr.remove(two.id));
    CHECK(has_event("pty.deleted", "id", Json(two.id)));
    CHECK(!mgr.remove(two.id));
    pty::Info three = mgr.create(Json::object());
    (void)three;
    CHECK(mgr.close(5000));
}

TEST(nxsh_ssh_agent) {
    vfs::mkdirs("/switch/OpenCodeNX/.ssh");
    for (const char* f : {"id_ed25519", "id_ed25519.pub", "eck", "eck.pub", "rsak", "rsak.pub"})
        vfs::remove_file(std::string("/switch/OpenCodeNX/.ssh/") + f);
    CHECK_EQ(sh("unset SSH_AUTH_SOCK; ssh-add -l; echo st=$?"),
             std::string("Could not open a connection to your authentication agent.\nst=2\n"));
    CHECK_EQ(sh("SSH_AUTH_SOCK=/nope ssh-add -l; echo st=$?"),
             std::string("Error connecting to agent: No such file or directory\nst=2\n"));
    std::string out = sh(
        "cd ~/.ssh && ssh-keygen -q -t ed25519 -N '' -C edkey -f id_ed25519 && "
        "ssh-keygen -q -t ecdsa -N pw -C eckey -f eck && ssh-keygen -q -t rsa -b 1024 -N '' -C rsakey -f rsak\n"
        "eval \"$(ssh-agent -s)\" >/dev/null\n"
        "ssh-add -l; echo st=$?\n"
        "ssh-add; echo st=$?\n"
        "echo pw | ssh-add eck; echo st=$?\n"
        "printf 'bad\\n' | ssh-add eck; echo st=$?\n"
        "ssh-add -t 1m rsak; echo st=$?\n"
        "ssh-add -l | sed 's/SHA256:[^ ]*/FP/'\n"
        "ssh-add -L | cut -d' ' -f1,3\n"
        "ssh-add -T id_ed25519.pub eck.pub rsak.pub; echo T=$?\n"
        "ssh-add -d rsak; ssh-add -d rsak; echo st=$?\n"
        "printf 'lk\\nlk\\n' | ssh-add -x; ssh-add -l; printf 'no\\n' | ssh-add -X; printf 'lk\\n' | ssh-add -X\n"
        "ssh-add -D\n"
        "ps | grep -c ssh-agent\n"
        "ssh-agent -k | sed 's/[0-9][0-9]*/N/'\n"
        "ssh-add -l; echo st=$?\n"
        "ssh-agent sh -c 'ssh-add -q ~/.ssh/id_ed25519; ssh-add -l | wc -l; exit 3'; echo st=$?\n");
    CHECK_EQ(out, std::string("The agent has no identities.\nst=1\n"
                              "Identity added: /switch/OpenCodeNX/.ssh/id_ed25519 (edkey)\nst=0\n"
                              "Enter passphrase for eck: Identity added: eck (eckey)\nst=0\n"
                              "Enter passphrase for eck: Bad passphrase, try again for eck: st=1\n"
                              "Identity added: rsak (rsakey)\nLifetime set to 60 seconds\nst=0\n"
                              "256 FP edkey (ED25519)\n256 FP eckey (ECDSA)\n1024 FP rsakey (RSA)\n"
                              "ssh-ed25519 edkey\necdsa-sha2-nistp256 eckey\nssh-rsa rsakey\n"
                              "T=0\n"
                              "Identity removed: rsak RSA (rsakey)\n"
                              "Could not remove identity \"rsak\": agent refused operation\nst=1\n"
                              "Enter lock password: Again: Agent locked.\nThe agent has no identities.\n"
                              "Enter lock password: Failed to unlock agent: agent refused operation\n"
                              "Enter lock password: Agent unlocked.\n"
                              "All identities removed.\n"
                              "1\n"
                              "unset SSH_AUTH_SOCK;\nunset SSH_AGENT_PID;\necho Agent pid N killed;\n"
                              "Error connecting to agent: No such file or directory\nst=2\n"
                              "1\nst=3\n"));
    CHECK_EQ(sh("ssh-agent -k; echo st=$?"), std::string("SSH_AGENT_PID not set, cannot kill agent\nst=1\n"));
    CHECK_EQ(sh("ssh-agent -t 5x; echo st=$?"), std::string("Invalid lifetime\nst=1\n"));
    // kill PID stops an agent too, and its socket goes.
    CHECK_EQ(sh("eval \"$(ssh-agent)\" >/dev/null; s=$SSH_AUTH_SOCK; kill $SSH_AGENT_PID; ssh-add -l; echo st=$?; "
                "test -e $s || echo gone"),
             std::string("Error connecting to agent: No such file or directory\nst=2\ngone\n"));
    for (const char* f : {"id_ed25519", "id_ed25519.pub", "eck", "eck.pub", "rsak", "rsak.pub"})
        vfs::remove_file(std::string("/switch/OpenCodeNX/.ssh/") + f);
}

// The WebUI and the sysmodule's console page are classic scripts, where a
// second `function x()` silently replaces the first everywhere (the answer
// footer once showed the background tasks' durations). Names stay unique.
TEST(web_pages_unique_functions) {
    namespace fs = std::filesystem;
    const fs::path root = OC_SOURCE_DIR;
    for (const fs::path& f : {root / "data" / "webui.html"}) {
        std::ifstream in(f, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(!text.empty());
        std::map<std::string, int> seen;
        for (const auto& line : split_lines(text)) {
            // Top level only: no indentation.
            const char* starts[] = {"function ", "async function "};
            for (const char* st : starts) {
                if (!starts_with(line, st)) continue;
                std::string name = line.substr(strlen(st));
                name = name.substr(0, name.find('('));
                if (++seen[name] == 2) {
                    fprintf(stderr, "  %s: function %s is declared twice\n", f.filename().c_str(), name.c_str());
                    CHECK(false);
                }
            }
        }
        CHECK(seen.size() > 3);
    }
}

TEST(name_written_opencode) {
    CHECK(lowercase_name_uses("like opencode does").size() == 1);
    CHECK(lowercase_name_uses("opencode's tools").size() == 1);
    CHECK(lowercase_name_uses("an opencode-style agent").size() == 1);
    CHECK(lowercase_name_uses("\"opencode\" opencode.json opencode.ai `opencode` opencodenx OPENCODE_API_KEY "
                              "THEMES.opencode { opencode: 1 } opencode-anthropic-oauth .opencode/").empty());
    namespace fs = std::filesystem;
    const fs::path root = OC_SOURCE_DIR;
    std::vector<fs::path> files = {root / "README.md", root / "data" / "webui.html"};
    for (const char* dir : {"src", "tests"})
        for (const auto& e : fs::recursive_directory_iterator(root / dir)) {
            auto ext = e.path().extension().string();
            if (e.is_regular_file() && (ext == ".cpp" || ext == ".hpp" || ext == ".h") &&
                e.path().filename() != "test_main.cpp" && e.path().string().find("qrcodegen") == std::string::npos)
                files.push_back(e.path());
        }
    int scanned = 0;
    for (const auto& f : files) {
        std::ifstream in(f, std::ios::binary);
        if (!in) continue;
        std::stringstream ss;
        ss << in.rdbuf();
        scanned++;
        for (const auto& b : lowercase_name_uses(ss.str())) {
            printf("  write \"OpenCode\": %s:%s\n", f.lexically_relative(root).string().c_str(), b.c_str());
            CHECK(false);
        }
    }
    CHECK(scanned > 20);
}
#endif

int main(int argc, char** argv) {
    char tmpl[] = "/tmp/oc_test_XXXXXX";
    const char* root = mkdtemp(tmpl);
    if (!root) return 2;
    vfs::set_root(root);
    vfs::set_home("/switch/OpenCodeNX");
    platform::init();
    std::string only = argc > 1 ? argv[1] : "";
    // "=a,b,c": those tests, in their usual order, in one process (to find
    // which one leaves something behind for another).
    std::set<std::string> several;
    if (only.size() > 1 && only[0] == '=' && only.find(',') != std::string::npos)
        for (const auto& n : split(only.substr(1), ',', false)) several.insert(n);
    for (auto& t : tests()) {
        // "=name" is that one test; the runner can then do several side by side.
        if (!several.empty() ? !several.count(t.first)
            : only.size() > 1 && only[0] == '=' ? only.substr(1) != t.first : std::string(t.first).find(only) == std::string::npos) continue;
        int before = g_fail;
        t.second();
        printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", t.first);
    }
    printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
    if (system((std::string("rm -rf ") + root).c_str()) != 0) {}
    return g_fail ? 1 : 0;
}

// ── MCP servers ──────────────────────────────────────────────────────────────

// An MCP server over HTTP: /mcp speaks Streamable HTTP (JSON answers, and an
// event stream with a ping for tools/call); /old is the older kind, an event
// stream on GET that names where to POST.
struct McpHttpServer {
    int fd = -1, port = 0;
    std::atomic<bool> stop{false};
    std::thread th;
    std::mutex mu;
    std::condition_variable cv;
    std::map<std::string, std::deque<std::string>> old_out;   // events for each GET stream of /old
    int next_sid = 7;
    std::vector<std::string> seen;     // "METHOD path method-or-answer session"
    int threads = 0;
    static std::string rpc_answer(const Json& m) {
        std::string meth = m["method"].str();
        Json r = Json::object();
        r["jsonrpc"] = "2.0";
        r["id"] = m["id"];
        if (meth == "initialize")
            r["result"] = Json::parse_or(R"({"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"web","version":"1"}})");
        else if (meth == "tools/list") {
            if (!m["params"].has("cursor"))
                r["result"] = Json::parse_or(R"({"tools":[{"name":"echo","description":"Echoes","inputSchema":{"type":"object","properties":{"text":{"type":"string"}}}}],"nextCursor":"p2"})");
            else
                r["result"] = Json::parse_or(R"({"tools":[{"name":"pic","inputSchema":{"type":"object"}}]})");
        } else if (meth == "tools/call" && m["params"]["name"].str() == "pic")
            r["result"] = Json::parse_or(R"({"content":[{"type":"text","text":"a dot"},{"type":"image","data":"iVBORw0KGgo=","mimeType":"image/png"}]})");
        else if (meth == "tools/call")
            r["result"] = Json::parse_or("{\"content\":[{\"type\":\"text\",\"text\":\"echo: " + m["params"]["arguments"]["text"].str() + "\"}]}");
        else
            r["error"] = Json::parse_or(R"({"code":-32601,"message":"unknown"})");
        return r.dump();
    }
    void serve(int c) {
        std::string req;
        char buf[8192];
        size_t want = std::string::npos;
        while (req.size() < want) {
            ssize_t n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            req.append(buf, (size_t)n);
            size_t h = req.find("\r\n\r\n");
            if (h != std::string::npos && want == std::string::npos) {
                size_t cl = to_lower(req.substr(0, h)).find("content-length:");
                want = h + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
            }
        }
        size_t h = req.find("\r\n\r\n");
        if (h == std::string::npos) { close(c); return; }
        std::string head = req.substr(0, h), body = req.substr(h + 4);
        std::string method = head.substr(0, head.find(' '));
        std::string path = head.substr(method.size() + 1, head.find(' ', method.size() + 1) - method.size() - 1);
        std::string session;
        for (const auto& l : split_lines(head))
            if (to_lower(l.substr(0, l.find(':'))) == "mcp-session-id") session = trim(l.substr(l.find(':') + 1));
        Json m = Json::parse_or(body);
        {
            std::lock_guard<std::mutex> lk(mu);
            seen.push_back(method + " " + path + " " + (m.has("method") ? m["method"].str() : m.has("result") ? "answer" : "") + " " + session);
        }
        auto reply = [&](const std::string& status, const std::string& type, const std::string& extra, const std::string& out) {
            std::string r = "HTTP/1.1 " + status + "\r\n" + (type.empty() ? "" : "Content-Type: " + type + "\r\n") + extra +
                            "Content-Length: " + std::to_string(out.size()) + "\r\nConnection: close\r\n\r\n" + out;
            if (send(c, r.data(), r.size(), 0) < 0) {}
        };
        if (path == "/mcp" && method == "POST") {
            std::string meth = m["method"].str();
            if (!m.has("id") || !m.has("method")) reply("202 Accepted", "", "", "");
            else if (meth == "initialize") reply("200 OK", "application/json", "Mcp-Session-Id: s-42\r\n", rpc_answer(m));
            else if (meth == "tools/call" && m["params"]["name"].str() == "echo") {
                // An event stream: the server pings first, then answers; it stays open after.
                std::string head2 = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n\r\n";
                std::string ev = "event: message\ndata: {\"jsonrpc\":\"2.0\",\"id\":99,\"method\":\"ping\"}\n\n"
                                 "event: message\ndata: " + rpc_answer(m) + "\n\n";
                if (send(c, head2.data(), head2.size(), 0) < 0 || send(c, ev.data(), ev.size(), 0) < 0) {}
                for (int i = 0; i < 50 && !stop; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            } else if (meth == "tools/list")
                reply("200 OK", "text/event-stream", "", "data: " + rpc_answer(m) + "\n\n");
            else
                reply("200 OK", "application/json", "", rpc_answer(m));
        } else if (path == "/old" && method == "POST") {
            reply("405 Method Not Allowed", "text/plain", "", "no");
        } else if (path == "/old" && method == "GET") {
            std::string sid;
            {
                std::lock_guard<std::mutex> lk(mu);
                sid = std::to_string(next_sid++);
            }
            std::string head2 = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\nevent: endpoint\ndata: /old/msg?sid=" + sid + "\n\n";
            bool gone = send(c, head2.data(), head2.size(), MSG_NOSIGNAL) < 0;
            while (!stop && !gone) {
                std::unique_lock<std::mutex> lk(mu);
                auto& q = old_out[sid];
                cv.wait_for(lk, std::chrono::milliseconds(100), [&] { return !q.empty() || stop; });
                while (!q.empty()) {
                    std::string ev = "event: message\ndata: " + q.front() + "\n\n";
                    q.pop_front();
                    lk.unlock();
                    if (send(c, ev.data(), ev.size(), MSG_NOSIGNAL) < 0) gone = true;
                    lk.lock();
                }
                // The client left: a read sees the end of the connection.
                char b;
                if (recv(c, &b, 1, MSG_DONTWAIT) == 0) gone = true;
            }
        } else if (starts_with(path, "/old/msg") && method == "POST") {
            reply("202 Accepted", "", "", "");
            if (m.has("id") && m.has("method")) {
                std::lock_guard<std::mutex> lk(mu);
                old_out[path.substr(path.find("sid=") + 4)].push_back(rpc_answer(m));
                cv.notify_all();
            }
        } else
            reply("404 Not Found", "text/plain", "", "no");
        close(c);
    }
    bool start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (int p = 47820; p < 47860 && !port; p++) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
        }
        if (!port || listen(fd, 16) != 0) return false;
        th = std::thread([this] {
            std::vector<std::thread> workers;
            while (!stop) {
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) break;
                workers.emplace_back([this, c] { serve(c); });
            }
            for (auto& w : workers) w.join();
        });
        return true;
    }
    ~McpHttpServer() {
        stop = true;
        cv.notify_all();
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
        if (th.joinable()) th.join();
        if (fd >= 0) close(fd);
    }
};

// OpenCode plugins: a plugin function with tools and hooks (in the data
// folder's plugin/), a Plugin.define in TypeScript (in .opencode/plugin/),
// and two the config names that can't load. A scripted turn calls their
// tools and the built-in ones the hooks change or stop.
TEST(plugins_tools_and_hooks) {
    vfs::mkdirs("/plg/data/plugin");
    vfs::mkdirs("/plg/.opencode/plugin");
    vfs::write_file("/plg/.env", "SECRET=1\n");
    vfs::write_file("/plg/data/plugin/hello.js", R"JS(import { tool } from "@opencode-ai/plugin";
export const Hello = async ({ directory, $ }) => {
  const events = [];
  return {
    tool: {
      greet: tool({
        description: "Greets someone",
        args: { name: tool.schema.string().describe("Who"), loud: tool.schema.boolean().optional() },
        async execute(args, ctx) {
          const s = `hello ${args.name} in ${ctx.directory} from ${ctx.sessionID ? "a session" : "nowhere"}`;
          return args.loud ? s.toUpperCase() : s;
        },
      }),
      seen: tool({ description: "Events seen", args: {}, async execute() { return events.join(","); } }),
      sh: tool({ description: "Runs echo", args: {}, async execute() { return (await $`echo ${"a b"}`.text()).trim(); } }),
    },
    "tool.execute.before": async (input, output) => {
      if (input.tool === "read" && String(output.args.filePath || "").endsWith(".env")) throw new Error("Do not read .env files");
      if (input.tool === "greet") output.args.name += "!";
    },
    "tool.execute.after": async (input, output) => { if (input.tool === "greet") output.output += " (checked)"; },
    "shell.env": async (input, output) => { output.env.PLUGIN_VAR = "from-plugin"; },
    "permission.ask": async (input, output) => { output.status = input.type === "webfetch" ? "deny" : "allow"; },
    "chat.params": async (input, output) => { output.temperature = 0.25; },
    "experimental.chat.system.transform": async (input, output) => { output.system.push("PLUGIN-SYSTEM-LINE"); },
    event: async ({ event }) => { if (event.type === "session.created") events.push(event.type); },
  };
};
)JS");
    vfs::write_file("/plg/.opencode/plugin/twice.ts", R"TS(import { Plugin } from "@opencode/plugin";
type In = { n: number };
export default Plugin.define({
  id: "twice",
  setup: async (ctx) => {
    await ctx.tool.transform((tools) => tools.add({
      name: "twice", description: "Doubles a number",
      input: { type: "object", properties: { n: { type: "number" } }, required: ["n"] },
      execute: async (input: In) => ({ output: { n: input.n * 2 }, content: String(input.n * 2) }),
    }));
    await ctx.session.hook("experimental.idle", async () => {});
  },
});
)TS");
    ScriptedLlm srv;
    auto call = [](int i, const std::string& id, const std::string& name, const std::string& args) {
        return "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":" + std::to_string(i) + ",\"id\":\"" + id +
               "\",\"type\":\"function\",\"function\":{\"name\":\"" + name + "\",\"arguments\":" + Json(args).dump() + "}}]}}]}\n\n";
    };
    srv.replies = {call(0, "c1", "greet", R"({"name":"Ann"})") + call(1, "c2", "read", R"({"filePath":"/plg/.env"})") +
                       call(2, "c3", "shell", R"({"command":"echo $PLUGIN_VAR","description":"show"})") + call(3, "c4", "twice", R"({"n":21})") +
                       call(4, "c5", "webfetch", R"({"url":"http://127.0.0.1:9/","format":"text"})") + call(5, "c6", "seen", "{}") +
                       call(6, "c7", "sh", "{}") +
                       "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n",
                   "data: {\"choices\":[{\"delta\":{\"content\":\"Done.\"}}]}\n\n"
                   "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"};
    CHECK(srv.start());
    vfs::write_file("/plg/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(srv.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\","
                        "\"plugin\": [\"./nothere.js\", \"opencode-no-such-plugin@1.2.3\"], \"permission\": {\"webfetch\": \"ask\"}}");
    Engine e;
    e.init("/plg/data", "/plg");
    e.config().auto_approve = false;
    e.config().auto_compact = false;
    e.plugins().wait_ready(120000);
    Json st = e.plugin_status();
    CHECK_EQ(st["status"].str(), std::string("connected"));
    std::map<std::string, Json> by;
    for (const auto& p : st["plugins"].elements()) by[p["name"].str()] = p;
    CHECK_EQ(by["hello"]["status"].str(), std::string("loaded"));
    CHECK_EQ(by["hello"]["tools"].dump(), std::string("[\"greet\",\"seen\",\"sh\"]"));
    CHECK(contains(by["hello"]["hooks"].dump(), "tool.execute.before") && contains(by["hello"]["hooks"].dump(), "event"));
    CHECK_EQ(by["twice"]["status"].str(), std::string("loaded"));
    CHECK(contains(by["twice"]["unused"].dump(), "session.experimental.idle"));
    CHECK(by["nothere"]["status"].str() == "failed" && contains(by["nothere"]["error"].str(), "doesn't exist"));
    CHECK(by["opencode-no-such-plugin@1.2.3"]["status"].str() == "failed" &&
          contains(by["opencode-no-such-plugin@1.2.3"]["error"].str(), "npm install opencode-no-such-plugin"));
    CHECK(e.plugin_has("tool.execute.before") && e.plugin_has("shell.env") && e.plugin_has("event") && !e.plugin_has("chat.message"));
    std::string sid = e.create_session();
    e.set_session_cwd(sid, "/plg");
    CHECK(e.set_session_model(sid, "fake/m"));
    std::string offered;
    for (const auto& t : e.offered_tools(sid, "build")) offered += t.name + " ";
    CHECK(contains(offered, " greet ") && contains(offered, " twice ") && contains(offered, " seen "));
    PromptInput in;
    in.session_id = sid;
    in.text = "use the plugins";
    std::string err;
    CHECK(e.prompt(in, &err));
    e.wait_idle(sid);
    SessionInfo si;
    e.session_copy(sid, si);
    std::map<std::string, Part> parts;
    for (const auto& m : si.messages)
        for (const auto& p : m.parts)
            if (p.type == "tool") parts[p.tool] = p;
    CHECK_EQ(parts["greet"].state.status, std::string("completed"));
    CHECK_EQ(parts["greet"].state.output, std::string("hello Ann! in /plg from a session (checked)"));
    CHECK_EQ(parts["greet"].state.input["name"].str(), std::string("Ann!"));
    CHECK(parts["read"].state.status == "error" && contains(parts["read"].state.error, "Do not read .env files"));
    CHECK(parts["shell"].state.status == "completed" && contains(parts["shell"].state.output, "from-plugin"));
    CHECK_EQ(parts["twice"].state.output, std::string("42"));
    CHECK(parts["webfetch"].state.status == "error" && contains(parts["webfetch"].state.error, "plugin denies webfetch"));
    CHECK_EQ(parts["seen"].state.output, std::string("session.created"));
    CHECK_EQ(parts["sh"].state.output, std::string("a b"));
    CHECK(srv.bodies.size() == 2 && contains(srv.bodies[0], "\"temperature\":0.25") && contains(srv.bodies[0], "PLUGIN-SYSTEM-LINE"));
    // Without plugins, no host runs.
    vfs::remove_file("/plg/data/plugin/hello.js");
    vfs::remove_file("/plg/.opencode/plugin/twice.ts");
    vfs::write_file("/plg/data/opencodenx.json", "{}");
    e.reload();
    CHECK_EQ(e.plugin_status()["status"].str(), std::string("none"));
    CHECK(!e.plugin_has("tool.execute.before"));
    e.shutdown(2000);
    vfs::remove_tree("/plg");
}

TEST(mcp_servers) {
    http::global_init();
    McpHttpServer web;
    CHECK(web.start());
    std::string base = "http://127.0.0.1:" + std::to_string(web.port);
    vfs::mkdirs("/mcpt/data");
    // A local server in node, run by nxsh (as on the console).
    vfs::write_file("/mcpt/srv.js",
                    "const rl = require('readline').createInterface({ input: process.stdin });\n"
                    "const send = m => process.stdout.write(JSON.stringify(m) + '\\n');\n"
                    "console.error('starting');\n"
                    "rl.on('line', line => {\n"
                    "  const m = JSON.parse(line);\n"
                    "  const ok = result => send({ jsonrpc: '2.0', id: m.id, result });\n"
                    "  if (m.method === 'initialize') ok({ protocolVersion: '2025-06-18', capabilities: { tools: {}, resources: {}, prompts: {} }, serverInfo: { name: 'jsnx' } });\n"
                    "  else if (m.method === 'resources/list') ok(m.params.cursor ? { resources: [{ uri: 'pic://dot', name: 'Dot', mimeType: 'image/png' }, { uri: 'ui://x', name: 'View' }] } : { resources: [{ uri: 'save://1', name: 'Save 1', description: 'The first save' }], nextCursor: 'n' });\n"
                    "  else if (m.method === 'resources/templates/list') ok({ resourceTemplates: [{ uriTemplate: 'save://{slot}', name: 'A save' }] });\n"
                    "  else if (m.method === 'resources/read' && m.params.uri === 'pic://dot') ok({ contents: [{ uri: 'pic://dot', mimeType: 'image/png', blob: 'iVBORw0KGgo=' }] });\n"
                    "  else if (m.method === 'resources/read') ok({ contents: [{ uri: m.params.uri, text: 'hearts: 7' }] });\n"
                    "  else if (m.method === 'prompts/list') ok({ prompts: [{ name: 'review it', description: 'Reviews a file', arguments: [{ name: 'file', required: true }, { name: 'how' }] }] });\n"
                    "  else if (m.method === 'prompts/get') ok({ messages: [{ role: 'user', content: { type: 'text', text: 'Review ' + m.params.arguments.file + ' ' + (m.params.arguments.how || '') } }] });\n"
                    "  else if (m.method === 'tools/list') send({ jsonrpc: '2.0', id: m.id, result: { tools: [{ name: 'upper', description: 'Upper-cases text', inputSchema: { type: 'object', properties: { text: { type: 'string' } } } }, { name: 'boom', inputSchema: { type: 'object' } }] } });\n"
                    "  else if (m.method === 'tools/call' && m.params.name === 'boom') process.exit(3);\n"
                    "  else if (m.method === 'tools/call') send({ jsonrpc: '2.0', id: m.id, result: { content: [{ type: 'text', text: String(m.params.arguments.text).toUpperCase() }] } });\n"
                    "});\n");
    std::string cfg = "{\"mcp\": {"
                      "\"js\": {\"type\": \"local\", \"command\": [\"node\", \"/mcpt/srv.js\"], \"nxsh\": true},"
                      "\"web\": {\"type\": \"remote\", \"url\": \"" + base + "/mcp\", \"headers\": {\"X-Key\": \"k\"}},"
                      "\"old\": {\"type\": \"remote\", \"url\": \"" + base + "/old\"},"
                      "\"off\": {\"type\": \"remote\", \"url\": \"" + base + "/mcp\", \"enabled\": false},"
                      "\"nothere\": {\"type\": \"local\", \"command\": [\"no-such-program-xyz\"]},"
                      "\"wrong\": {\"type\": \"remote\"}}}";
    vfs::write_file("/mcpt/data/opencodenx.json", cfg);
    Engine e;
    e.init("/mcpt/data", "/mcpt");
    e.mcp().wait_ready(30000);
    std::map<std::string, mcp::Status> st;
    for (const auto& s : e.mcp().status()) st[s.name] = s;
    CHECK_EQ(st["js"].status, "connected");
    CHECK_EQ(st["js"].server_name, "jsnx");
    CHECK_EQ(st["web"].status, "connected");
    CHECK_EQ(st["web"].tools, 2);   // two pages of tools
    CHECK_EQ(st["old"].status, "connected");
    CHECK_EQ(st["off"].status, "disabled");
    CHECK_EQ(st["nothere"].status, "failed");
    CHECK(contains(st["nothere"].error, "no-such-program-xyz"));
    CHECK(st["wrong"].status == "failed" && contains(st["wrong"].error, "needs an http(s) url"));
    std::set<std::string> ids;
    for (const auto& t : e.mcp().tools()) ids.insert(t.id);
    CHECK(ids.count("js_upper") && ids.count("web_echo") && ids.count("web_pic") && ids.count("old_echo"));
    // Calls, through the tool the engine makes for each.
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session();
    ctx.agent = "build";
    ctx.ask = [](const PermissionNeed&, std::string*) { return true; };
    auto call = [&](const std::string& id, const std::string& args) {
        mcp::ToolDef d;
        if (!e.mcp().find(id, d)) return ToolResult::fail("missing " + id);
        auto t = make_mcp_tool(e.mcp(), d);
        CHECK_EQ(t->permissions(Json::parse_or(args), ctx)[0].action, id);
        return t->execute(Json::parse_or(args), ctx);
    };
    ToolResult r = call("js_upper", R"({"text": "héllo"})");
    CHECK(!r.error && r.output == "HÉLLO");
    r = call("web_echo", R"({"text": "hi"})");
    CHECK(!r.error && r.output == "echo: hi");
    r = call("old_echo", R"({"text": "older"})");
    CHECK(!r.error && r.output == "echo: older");
    r = call("web_pic", "{}");
    CHECK(!r.error && starts_with(r.output, "a dot"));
    // Resources: listed over pages without the views, read as text or a picture.
    CHECK(e.mcp().has_resources());
    r = e.tools().get("list_mcp_resources")->execute(Json::object(), ctx);
    CHECK(!r.error && contains(r.output, "js  save://1  Save 1: The first save") && contains(r.output, "js  pic://dot  Dot (image/png)"));
    CHECK(contains(r.output, "js  template  save://{slot}  A save") && !contains(r.output, "ui://"));
    r = e.tools().get("list_mcp_resources")->execute(Json::parse_or(R"({"server": "web"})"), ctx);
    CHECK(r.error && contains(r.output, "offers no resources"));
    r = e.tools().get("read_mcp_resource")->execute(Json::parse_or(R"({"server": "js", "uri": "save://1"})"), ctx);
    CHECK(!r.error && r.output == "[Resource save://1]\nhearts: 7\n");
    r = e.tools().get("read_mcp_resource")->execute(Json::parse_or(R"({"server": "js", "uri": "pic://dot"})"), ctx);
    CHECK(!r.error && contains(r.output, "[Resource pic://dot (image/png)"));
    // Prompts are commands, /server:prompt, their arguments filled in order.
    bool command = false;
    for (const auto& c : e.commands())
        if (c.name == "js:review_it") command = c.source == "mcp" && c.wants_args && c.description == "Reviews a file";
    CHECK(command);
    auto prompts = e.mcp().prompts();
    CHECK_EQ(prompts.size(), (size_t)1);
    std::string text, why;
    CHECK(!prompts.empty() && e.mcp().prompt_text(prompts[0], {"/a.ini", "very", "fast"}, text, why));
    CHECK_EQ(text, std::string("Review /a.ini very fast"));
    CHECK(!prompts.empty() && !e.mcp().prompt_text(prompts[0], {}, text, why) && contains(why, "needs file"));
    // The Streamable HTTP server got its session id back, and the ping an answer.
    {
        std::lock_guard<std::mutex> lk(web.mu);
        bool session = false, ping = false;
        for (const auto& s : web.seen) {
            if (starts_with(s, "POST /mcp tools/call s-42")) session = true;
            if (s == "POST /mcp answer s-42") ping = true;
        }
        CHECK(session);
        for (int i = 0; i < 50 && !ping; i++) {
            web.mu.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            web.mu.lock();
            for (const auto& s : web.seen)
                if (s == "POST /mcp answer s-42") ping = true;
        }
        CHECK(ping);
    }
    // A local server that dies is started again for the next call.
    r = call("js_boom", "{}");
    CHECK(r.error && contains(r.output, "the server stopped"));
    r = call("js_upper", R"({"text": "again"})");
    CHECK(!r.error && r.output == "AGAIN");
    // The agent sees them: an OpenCode-style rule can hide one.
    vfs::write_file("/mcpt/data/opencodenx.json", cfg.substr(0, cfg.size() - 1) + ", \"permission\": {\"web_pic\": \"deny\"}}");
    e.reload();
    e.mcp().wait_ready(30000);
    std::string offered;
    for (const auto& s : e.offered_tools(ctx.session_id, "build")) offered += s.name + " ";
    CHECK(contains(offered, "js_upper ") && contains(offered, "web_echo ") && !contains(offered, "web_pic "));
    // Turned off, then removed.
    CHECK(e.mcp().disconnect("web"));
    CHECK(e.mcp().status("web", st["web"]) && st["web"].status == "disconnected");
    CHECK(!e.mcp().find("web_echo", *std::make_unique<mcp::ToolDef>()));
    CHECK(e.mcp().connect("web"));
    e.mcp().wait_ready(30000);
    CHECK(e.mcp().status("web", st["web"]) && st["web"].status == "connected");
    vfs::write_file("/mcpt/data/opencodenx.json", "{}");
    e.reload();
    CHECK(e.mcp().status().empty());
    e.shutdown();
    vfs::remove_tree("/mcpt");
}

// The session tool: the user's other chats, listed, searched, read, renamed,
// started, prompted and stopped.
TEST(session_tool) {
    CHECK_EQ(parse_utc("1970-01-02", false), (int64_t)86400000);
    CHECK_EQ(iso_time(parse_utc("2026-02-28T12:34:56Z", false)), std::string("2026-02-28T12:34:56Z"));
    CHECK_EQ(iso_time(parse_utc("2024-02-29", true)), std::string("2024-02-29T23:59:59Z"));
    CHECK_EQ(parse_utc("yesterday", false), (int64_t)0);
    CHECK(query_terms("Zelda  \"save File\" back*") == (std::vector<std::string>{"zelda", "save file", "back"}));
    vfs::remove_tree("/stool");
    vfs::mkdirs("/stool/data");
    vfs::mkdirs("/stool/games");
    Engine e;
    e.init("/stool/data", "/stool");
    auto chat = [&](const std::string& title, const std::string& parent, std::vector<std::string> texts) {
        SessionInfo s;
        s.id = e.create_session(parent, title);
        e.with_session(s.id, [&](const SessionInfo& x) { s = x; });
        for (size_t i = 0; i < texts.size(); i++) {
            MessageInfo m;
            m.id = new_id("msg");
            m.role = i % 2 ? "assistant" : "user";
            m.created = now_ms();
            Part p;
            p.id = new_id("prt");
            p.type = "text";
            p.text = texts[i];
            m.parts.push_back(p);
            s.messages.push_back(m);
        }
        e.flush_saves();
        CHECK(e.sessions_store().save(s));
        return s;
    };
    SessionInfo a = chat("Zelda mods", "", {"Back up my SAVE file\nplease", "The save file is in /JKSV.", "thanks", "You're welcome"});
    SessionInfo b = chat("Themes", "", {"Install a theme", "Done: the \"dark\" one"});
    SessionInfo sub = chat("Looks around", a.id, {"find the save file", "found it"});
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session("", "Now");
    ctx.agent = "build";
    ctx.cwd = "/stool";
    Tool* t = e.tools().get("session");
    CHECK(t != nullptr);
    if (!t) return;
    auto call = [&](const std::string& json) { return t->execute(Json::parse_or(json), ctx); };
    ToolResult r = call(R"({"action": "list"})");
    CHECK(!r.error && contains(r.output, a.id) && contains(r.output, b.id) && !contains(r.output, sub.id));
    CHECK(contains(r.output, "Now  · ") && contains(r.output, "· this session"));
    r = call(R"({"action": "list", "subagents": true, "limit": 1})");
    CHECK(contains(r.output, "(3 more"));
    r = call(R"({"action": "search", "query": "\"save file\" back"})");
    CHECK(!r.error && contains(r.output, "[" + a.messages[0].id + "] user") && !contains(r.output, a.messages[1].id) && !contains(r.output, b.id));
    r = call(R"({"action": "search", "query": "save"})");
    CHECK(contains(r.output, a.messages[1].id) && contains(r.output, sub.messages[0].id));   // the subagents' too
    r = call(R"({"action": "search", "query": "themes"})");
    CHECK(contains(r.output, b.id));   // by its title alone
    r = call(R"({"action": "search", "query": "nothing-like-this"})");
    CHECK(contains(r.output, "Nothing found"));
    r = call(R"({"action": "list", "until": "2020-01-01"})");
    CHECK(contains(r.output, "No sessions match"));
    CHECK(call(R"({"action": "list", "since": "soon"})").error);
    r = call("{\"action\": \"read\", \"id\": \"" + a.id + "\", \"limit\": 2}");
    CHECK(!r.error && contains(r.output, "messages 3-4 of 4") && contains(r.output, "You're welcome") && !contains(r.output, "JKSV"));
    CHECK(contains(r.output, "Older: message " + a.messages[2].id));
    r = call("{\"action\": \"read\", \"id\": \"" + a.id + "\", \"message\": \"" + a.messages[2].id + "\", \"direction\": \"before\", \"limit\": 2}");
    CHECK(contains(r.output, "messages 1-2 of 4") && contains(r.output, "Back up my SAVE file") && contains(r.output, "Newer: message " + a.messages[1].id));
    CHECK(call(R"({"action": "read", "id": "ses_none"})").error);
    r = call("{\"action\": \"rename\", \"title\": \"Later\"}");
    CHECK(!r.error);
    e.with_session(ctx.session_id, [&](const SessionInfo& s) { CHECK_EQ(s.title, std::string("Later")); });
    // Reading asks nothing; reaching another session does.
    CHECK(t->permissions(Json::parse_or(R"({"action": "search", "query": "x"})"), ctx).empty());
    auto need = t->permissions(Json::parse_or("{\"action\": \"interrupt\", \"id\": \"" + b.id + "\"}"), ctx);
    CHECK(need.size() == 1 && need[0].action == "session" && need[0].title == "Stop the session Themes");
    CHECK(evaluate(e.rules_for(ctx.session_id, "build"), "session", "create") == Effect::Ask);
    r = call(R"({"action": "create", "title": "Games", "directory": "games"})");
    CHECK(!r.error && contains(r.output, "in /stool/games"));
    std::string made = r.metadata["session_id"].str();
    e.with_session(made, [&](const SessionInfo& s) { CHECK(s.title == "Games" && s.cwd == "/stool/games" && s.agent == "build"); });
    CHECK(call(R"({"action": "create", "agent": "explore"})").error);
    CHECK(call(R"({"action": "create", "directory": "nowhere"})").error);
    r = call("{\"action\": \"interrupt\", \"id\": \"" + b.id + "\"}");
    CHECK(!r.error && contains(r.output, "wasn't working"));
    CHECK(call("{\"action\": \"prompt\", \"id\": \"" + ctx.session_id + "\", \"prompt\": \"x\"}").error);
    ctx.session_id = sub.id;   // a subagent keeps to its own session
    CHECK(call(R"({"action": "create"})").error);
    e.shutdown();
    vfs::remove_tree("/stool");
}

// JavaScript regular expressions on libregexp (grep -P, the grep tool, pip).
TEST(ecma_regex) {
    EcmaRegex re;
    std::string err;
    CHECK(re.compile("(\\w+)@(\\w+)\\.com", 0, err));
    CHECK_EQ(re.groups(), 2);
    std::vector<long> m;
    std::string s = "mail ann@site.com now";
    CHECK(re.search(s, &m));
    CHECK_EQ(m.size(), (size_t)6);
    CHECK_EQ(s.substr(m[0], m[1] - m[0]), "ann@site.com");
    CHECK_EQ(s.substr(m[4], m[5] - m[4]), "site");
    // Bytes stand for themselves: the pattern's UTF-8 matches the text's.
    CHECK(re.compile("caf\xc3\xa9+", 0, err));
    CHECK(re.search("un caf\xc3\xa9 noir"));
    CHECK(re.compile("^.{5}$", 0, err) && re.search("caf\xc3\xa9"));   // five bytes
    CHECK(!re.search("caf\xc3"));
    // Lookbehind sees the bytes before `from`; ^ holds only at 0.
    CHECK(re.compile("(?<=a)b", 0, err));
    CHECK(re.search("ab", 2, 1, &m) && m[0] == 1);
    CHECK(re.compile("^b", 0, err) && !re.search("ab", 2, 1));
    CHECK(re.compile("FOO", EcmaRegex::kIcase, err) && re.search("a foo"));
    CHECK(re.compile("a|ab", 0, err) && re.full_match("ab") && !re.full_match("abc"));
    CHECK(!re.compile("(", 0, err));
    CHECK_EQ(err, "expecting ')'");
    CHECK_EQ(ecma_quote("a.b*(c)"), "a\\.b\\*\\(c\\)");
    // A long line: libregexp backtracks on the heap, not the stack.
    CHECK(re.compile("^(a|b)*c", 0, err));
    std::string big(200000, 'a');
    CHECK(!re.search(big));
    CHECK(re.search(big + "c"));
    EcmaRegex moved = std::move(re);
    CHECK(moved.ok() && !re.ok() && moved.search("abc"));
}

// The WebUI's Extensions page: MCP servers listed, added, changed, turned off
// and removed in opencodenx.json, with secrets hidden.
// The Tasks panel's routes: the list, one task, a shell job's log from an
// offset, and stopping one.
TEST(server_task_routes) {
    vfs::mkdirs("/tsr/data");
    Engine e;
    e.init("/tsr/data", "/tsr");
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0;
    for (int p = 47911; p < 47931 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    std::string sid = e.create_session();
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = sid;
    ctx.cwd = "/tsr";
    Json in = Json::object();
    in["command"] = "printf 'abcdef'; sleep 30";
    in["description"] = "slow one";
    in["background"] = true;
    ToolResult r = e.tools().get("shell")->execute(in, ctx);
    std::string id = r.metadata["task"].str();
    CHECK(!id.empty());
    for (int i = 0; i < 300 && vfs::stat("/tsr/data/jobs/" + id + ".log").size < 6; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    int st = 0;
    Json l = Json::parse_or(http_call(port, "GET", "/task", "", "", &st));
    CHECK(st == 200 && l.size() == 1 && l[0]["id"].str() == id && l[0]["status"].str() == "running" && l[0]["kind"].str() == "shell");
    CHECK(Json::parse_or(http_call(port, "GET", "/task?sessionID=other", "")).size() == 0);
    Json one = Json::parse_or(http_call(port, "GET", "/task/" + id, "", "", &st));
    CHECK(st == 200 && one["description"].str() == "slow one" && one["sessionID"].str() == sid);
    CHECK_EQ(http_call(port, "GET", "/task/" + id + "/log", ""), std::string("abcdef"));
    CHECK_EQ(http_call(port, "GET", "/task/" + id + "/log?offset=4", ""), std::string("ef"));
    http_call(port, "GET", "/task/nope", "", "", &st);
    CHECK_EQ(st, 404);
    Json c = Json::parse_or(http_call(port, "POST", "/task/" + id + "/cancel", "", "", &st));
    CHECK(st == 200 && c["status"].str() == "cancelled");
    srv.stop();
    e.shutdown();
    vfs::remove_tree("/tsr");
}

// ocnxd, the console control sysmodule, on a pretend console.
// A game the agent starts asks who is playing after OpenCodeNX has closed:
// the sysmodule picks the user on the system's picker.
TEST(ocnxd_pick_user) {
    using namespace ocnxd;
    vfs::mkdirs("/ocp/switch/OpenCodeNX");
    std::string root = vfs::real("/ocp");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    auto call = [&](const std::string& m, const std::string& path, const std::string& body, int* code) {
        int st = 0;
        std::string type, out;
        srv.handle(m, path, "", body, st, type, out);
        *code = st;
        return Json::parse_or(out, Json());
    };
    auto presses = [&](const std::string& b) {
        int n = 0;
        for (const auto& ev : be.events())
            if (starts_with(ev.what, "pad " + b + " ")) n++;
        return n;
    };
    auto run = [&](int steps) {
        for (int i = 0; i < steps; i++) {
            srv.pick_step();
            be.sleep_ms(200);
        }
    };
    int st = 0;
    Json u = call("GET", "/v1/users", "", &st);
    CHECK(st == 200 && u["users"].size() == 3);
    CHECK(u["users"][1]["name"].str() == "Bo" && u["users"][1]["last"].boolean() && !u["users"][0]["last"].boolean());
    Json bad = call("POST", "/v1/apps/pick_user", R"({"user":"Zed"})", &st);
    CHECK(st == 400 && contains(bad["error"].str(), "(the users: Ann, Bo, Cy)"));
    call("POST", "/v1/apps/pick_user", R"({"user":7})", &st);
    CHECK_EQ(st, 400);
    // By default, whoever played last.
    Json arm = call("POST", "/v1/apps/pick_user", "{}", &st);
    CHECK(st == 200 && arm["armed"].boolean() && arm["user"].str() == "Bo" && arm["index"].integer() == 1);
    be.clear_events();
    run(5);   // the game is still starting: nothing to press
    CHECK(be.events().empty());
    be.open_picker(true);
    run(40);
    CHECK(!be.program_running(kPlayerSelect));
    CHECK_EQ(presses("LEFT"), 3);   // all the way left, then to Bo
    CHECK_EQ(presses("RIGHT"), 1);
    CHECK_EQ(presses("A"), 1);
    // Done: the next picker is the player's.
    run(2);
    be.clear_events();
    be.open_picker(true);
    run(20);
    CHECK(be.program_running(kPlayerSelect) && be.events().empty());
    be.open_picker(false);
    // By name (any case), within a time limit.
    arm = call("POST", "/v1/apps/pick_user", R"({"user":"cy","within_ms":5000})", &st);
    CHECK(st == 200 && arm["index"].integer() == 2 && arm["within_ms"].integer() == 5000);
    run(30);   // 6 s: the game didn't ask
    be.open_picker(true);
    run(20);
    CHECK(be.program_running(kPlayerSelect) && be.events().empty());
    be.open_picker(false);
    // By number, and called off.
    arm = call("POST", "/v1/apps/pick_user", R"({"user":0})", &st);
    CHECK(st == 200 && arm["user"].str() == "Ann");
    call("POST", "/v1/apps/pick_user", R"({"cancel":true})", &st);
    CHECK_EQ(st, 200);
    be.open_picker(true);
    run(20);
    CHECK(be.program_running(kPlayerSelect) && be.events().empty());
    be.open_picker(false);
    // A picker that ignores the first try gets two more, then is left alone.
    call("POST", "/v1/apps/pick_user", R"({"user":"Ann"})", &st);
    be.open_picker(true);
    srv.pick_step();
    be.sleep_ms(200);
    be.open_picker(true);   // reopened: as if the first A was lost
    run(60);
    CHECK(!be.program_running(kPlayerSelect));
    CHECK_EQ(presses("RIGHT"), 0);
    vfs::remove_tree("/ocp");
}

// Closing the running game: from the HOME menu, as a player does.
TEST(ocnxd_closes_apps) {
    using namespace ocnxd;
    vfs::mkdirs("/occl/switch/OpenCodeNX");
    std::string root = vfs::real("/occl");
    int st = 0;
    Json r;
    auto close = [&](FakeBackend& be, const std::string& body, const std::function<void(ocnxd::Server&)>& first = nullptr) {
        ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
        std::string type, out;
        if (first) first(srv);
        be.clear_events();
        srv.handle("POST", "/v1/apps/close", "", body, st, type, out);
        r = Json::parse_or(out, Json());
        uint64_t prog = 0, pid = 0;
        std::string e;
        be.running(prog, pid, e);
        return prog == 0;
    };
    auto did = [&](FakeBackend& be, const std::string& what) {
        int n = 0;
        for (const auto& ev : be.events()) n += starts_with(ev.what, what);
        return n;
    };
    {
        // On the screen: HOME, X, A, and the controller goes again.
        FakeBackend be;
        CHECK(close(be, "") && st == 200 && r["program_id"].str() == "0100000000010000");
        CHECK(did(be, "pad HOME ") == 1 && did(be, "pad X ") == 1 && did(be, "pad A ") == 1);
        CHECK(did(be, "closed from the HOME menu") == 1 && did(be, "killed") == 0 && be.game_presses == 0);
        CHECK(!be.pad_attached());
        CHECK(close(be, "") && st == 409);   // nothing runs now
    }
    {
        // Behind the HOME menu, its cursor anywhere: back to the game, then out.
        FakeBackend be;
        be.game_front = false;
        CHECK(close(be, "{}") && st == 200 && did(be, "pad HOME ") == 2 && be.game_presses == 0);
        FakeBackend in_settings;
        in_settings.game_front = false;
        in_settings.menu_elsewhere = true;
        CHECK(close(in_settings, "{}") && did(in_settings, "pad HOME ") == 3 && in_settings.game_presses == 0);
    }
    {
        // A console that doesn't say what's on the screen: a second try.
        FakeBackend be;
        be.menu_says = false;
        CHECK(close(be, "{}") && did(be, "pad HOME ") == 1 && be.game_presses == 0);
        FakeBackend behind;
        behind.menu_says = false;
        behind.game_front = false;
        CHECK(close(behind, "{}") && st == 200);
        FakeBackend stale;
        stale.menu_stale = true;
        CHECK(close(stale, "{}") && st == 200 && stale.game_presses == 0);
    }
    {
        // It stays open: said so, and only an explicit force ends it.
        FakeBackend be;
        be.app_stays = true;
        CHECK(!close(be, "{}") && st == 400 && contains(r["error"].str(), "still open"));
        CHECK(did(be, "killed") == 0 && !be.pad_attached());
        CHECK(close(be, R"({"force":true})") && st == 200 && did(be, "killed") == 1 && did(be, "pad ") == 0);
    }
    {
        // OpenCodeNX itself is on the screen: whoever asks has to mean it.
        FakeBackend be;
        auto here = [&](ocnxd::Server& srv) {
            std::string type, out;
            srv.handle("POST", "/v1/agent", "", R"({"url":"http://127.0.0.1:4096/","token":"t","name":"Switch","kind":"app","pid":85})", st, type, out);
        };
        CHECK(!close(be, "{}", here) && st == 409 && contains(r["error"].str(), "OpenCodeNX itself"));
        CHECK(!close(be, R"({"force":true})", here) && st == 409);
        CHECK(close(be, R"({"self":true})", here) && st == 200 && did(be, "killed") == 0);
    }
    vfs::remove_tree("/occl");
}

// The console's other sysmodules: what is there, its RAM, on and off.
// What the console refuses for a while: the virtual controller it dropped
// is plugged in again, and a screen it won't capture (or gives as one flat
// colour) is taken from its other stack of layers.
TEST(ocnxd_tries_again) {
    using namespace ocnxd;
    vfs::mkdirs("/octa/switch/OpenCodeNX");
    std::string root = vfs::real("/octa");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    int st = 0;
    std::string type, out;
    auto press = [&] {
        out.clear();
        srv.handle("POST", "/v1/input", "", "{\"who\":\"t\",\"keep_ms\":60000,\"steps\":[{\"press\":\"A\"}]}", st, type, out);
        return st;
    };
    CHECK_EQ(press(), 200);
    be.pad_dropped = true;
    be.clear_events();
    CHECK_EQ(press(), 200);
    std::string all;
    for (const auto& e : be.events()) all += e.what + ";";
    CHECK_EQ(all, std::string("detach;pad - 0 0 0 0;pad A 0 0 0 0;pad - 0 0 0 0;"));

    std::string flat = "\xff\xd8" + std::string(600, 'h'), drawn = flat;
    for (int i = 0; i < 6000; i++) flat += "\x28\xa2\x8a\x00";
    for (int i = 0; i < 6000; i++) drawn += std::to_string(i * 7919 % 10007);
    CHECK(jpeg_is_flat(flat.data(), flat.size()) && !jpeg_is_flat(drawn.data(), drawn.size()));
    CHECK(!jpeg_is_flat("", 0));
    std::string buf(PictureBuffer::kSize, '\0'), err;
    auto look = [&](bool overlays, bool careful = true) {
        size_t n = 0;
        err.clear();
        return take_picture(be, &buf[0], buf.size(), n, overlays, careful, err) ? buf.substr(0, n) : "no: " + err;
    };
    be.set_screen(drawn);
    be.set_plain_screen("");
    CHECK(look(false) == drawn && look(true) == drawn && look(false, false) == drawn);
    be.set_plain_screen(flat);
    CHECK(look(false) == drawn && look(false, false) == flat);
    be.set_screen(flat);
    be.set_plain_screen(drawn);
    CHECK(look(true) == drawn);
    be.set_plain_screen(flat + "x");
    CHECK(look(true) == flat && look(false) == flat + "x");   // the screen is black
    be.set_screen("");
    CHECK(look(true) == flat + "x");
    be.set_plain_screen("");
    CHECK(starts_with(look(false), "no: the screenshot failed (2206-0112, 0xe0ce): the console gives no picture of this screen."));
    vfs::remove_tree("/octa");
}

TEST(ocnxd_sysmodules) {
    using namespace ocnxd;
    vfs::mkdirs("/ocsm/switch/OpenCodeNX");
    std::string root = vfs::real("/ocsm");
    auto mod = [&](const std::string& id, const std::string& toolbox, bool boot) {
        std::string dir = "/ocsm/atmosphere/contents/" + id;
        vfs::mkdirs(dir + (boot ? "/flags" : ""));
        vfs::write_file(dir + "/exefs.nsp", "x");
        if (!toolbox.empty()) vfs::write_file(dir + "/toolbox.json", toolbox);
        if (boot) vfs::write_file(dir + "/flags/boot2.flag", "");
        return dir;
    };
    std::string ftpd = mod("420000000000000E", R"({"name":"sys-ftpd","tid":"420000000000000E","requires_reboot":false})", false);
    std::string mc = mod("010000000000BD00", R"({"name":"MissionControl","tid":"010000000000bd00","requires_reboot":true})", true);
    mod("00FF0000636C6BFF", "", true);          // no toolbox.json: changes at a restart
    mod("420000000000C0DE", R"({"name":"OpenCodeNX","requires_reboot":false})", true);
    mod("0100000000001000", "", false);         // the HOME menu, patched
    vfs::mkdirs("/ocsm/atmosphere/contents/0100ABCD00001000/romfs");   // a game's mod
    FakeBackend be;
    std::set<uint64_t> on = {0x010000000000BD00ull, 0x420000000000C0DEull};
    be.is_running = [&](uint64_t id) { return on.count(id) > 0; };
    be.on_start = [&](uint64_t id, std::string&) { on.insert(id); return true; };
    be.on_stop = [&](uint64_t id) { on.erase(id); };
    be.procs = {{0x010000000000BD00ull, 120, 3 << 20}, {0x420000000000C0DEull, 121, 2 << 20}, {0x0100000000001000ull, 90, 60 << 20}};
    be.sys_free = 12 << 20;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    int st = 0;
    auto call = [&](const std::string& m, const std::string& path, const std::string& query, const std::string& body) {
        std::string type, out;
        srv.handle(m, path, query, body, st, type, out);
        return Json::parse_or(out, Json());
    };
    Json r = call("GET", "/v1/sysmodules", "", "");
    CHECK(st == 200 && r["sysmodules"].size() == 4 && !r.has("processes"));
    auto by = [&](const std::string& id) {
        for (const auto& m : r["sysmodules"].elements())
            if (m["id"].str() == id) return m;
        return Json();
    };
    Json m = by("010000000000BD00");
    CHECK(m["name"].str() == "MissionControl" && m["boot"].boolean() && m["running"].boolean() && m["memory"].integer() == 3 << 20 && m["needs_restart"].boolean());
    m = by("420000000000000E");
    CHECK(!m["boot"].boolean(true) && !m["running"].boolean(true) && !m["needs_restart"].boolean(true));
    CHECK(by("420000000000C0DE")["ours"].boolean() && by("00FF0000636C6BFF")["needs_restart"].boolean());
    CHECK(r["system_free"].integer() == 12 << 20 && r["pools"].size() == 3 && r["pools"][2]["name"].str() == "system");
    {
        // The log says what is left of what they all share, and who takes
        // the most when it gets low; again only when it halves.
        auto log = [&] {
            std::string t;
            vfs::read_file("/ocsm/switch/OpenCodeNX/logs/sysmodule.log", t);
            return t;
        };
        auto lines = [&](const std::string& what) {
            int n = 0;
            std::string t = log();
            for (size_t i = 0; (i = t.find(what, i)) != std::string::npos; i++) n++;
            return n;
        };
        CHECK(srv.memory_step(true));
        CHECK(contains(log(), "limits: threads, events and IPC sessions unknown, 12.0 MB of memory free"));
        CHECK(contains(log(), "sysmodules: 2 running, 5.0 MB in all: MissionControl 3.0 MB, OpenCodeNX 2.0 MB"));
        be.sys_free = 9 << 20;
        CHECK(srv.memory_step(true));
        CHECK_EQ(lines("limits: "), 1);
        be.threads_left = 100;
        be.sys_free = 7 << 20;
        CHECK(srv.memory_step(true));
        CHECK_EQ(lines("limits: "), 2);
        CHECK_EQ(lines("sysmodules: "), 2);
        CHECK(contains(log(), "limits: 100 threads, 500 events and 500 IPC sessions left, 7.0 MB of memory free"));
        be.sys_free = 12 << 20;
        CHECK(srv.memory_step(true));
        be.sys_free = 7 << 20;
        CHECK(srv.memory_step(true));
        CHECK_EQ(lines("limits: "), 2);
        be.sys_free = 12 << 20;
        be.threads_left = -1;
    }
    r = call("GET", "/v1/sysmodules", "all=1", "");
    CHECK(r["processes"].size() == 3 && r["processes"][0]["id"].str() == "0100000000001000");
    // On and off again: now and at boot.
    r = call("POST", "/v1/sysmodules", "", R"({"id":"420000000000000E","on":true})");
    CHECK(st == 200 && r["running"].boolean() && r["boot"].boolean() && !r.has("needs_restart") && on.count(0x420000000000000Eull));
    CHECK(vfs::is_file(ftpd + "/flags/boot2.flag"));
    r = call("POST", "/v1/sysmodules", "", R"({"id":"420000000000000E","on":false})");
    CHECK(st == 200 && !r["running"].boolean(true) && !on.count(0x420000000000000Eull) && !vfs::is_file(ftpd + "/flags/boot2.flag"));
    // One that needs a restart isn't stopped now.
    r = call("POST", "/v1/sysmodules", "", R"({"id":"010000000000BD00","on":false})");
    CHECK(st == 200 && r["running"].boolean() && r["needs_restart"].boolean() && on.count(0x010000000000BD00ull) && !vfs::is_file(mc + "/flags/boot2.flag"));
    // No system memory left: it waits for the restart, and why is said.
    be.sys_free = 1 << 20;
    r = call("POST", "/v1/sysmodules", "", R"({"id":"420000000000000E","on":true})");
    CHECK(st == 200 && !r["running"].boolean(true) && contains(r["error_now"].str(), "system memory is free") && !on.count(0x420000000000000Eull));
    // OpenCodeNX's own, the console's own, games and unknown ones.
    for (const char* id : {"420000000000C0DE", "420000000000C0DF", "0100000000001000", "0100ABCD00001000", "4200000000000099"}) {
        call("POST", "/v1/sysmodules", "", std::string(R"({"id":")") + id + R"(","on":false})");
        CHECK_EQ(st, 400);
    }
    call("POST", "/v1/sysmodules", "", R"({"id":"420000000000000E"})");
    CHECK_EQ(st, 400);
    vfs::remove_tree("/ocsm");
}

TEST(ocnxd_server) {
    using namespace ocnxd;
    vfs::mkdirs("/ocx/switch/OpenCodeNX");
    std::string root = vfs::real("/ocx");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123";
    cfg.port = 0;
    std::string err;
    CHECK(srv.listen(cfg, err));
    int port = srv.port();
    std::thread th([&] { srv.serve(); });
    const std::string tok = cfg.token;
    int st = 0;
    auto call = [&](const std::string& m, const std::string& path, const std::string& body) {
        return Json::parse_or(http_call(port, m, path, body, tok, &st));
    };

    Json ping = Json::parse_or(http_call(port, "GET", "/v1/ping", "", "", &st));
    CHECK(st == 200 && ping["name"].str() == "OpenCodeNX");
    http_call(port, "GET", "/v1/status", "", "", &st);
    CHECK_EQ(st, 401);
    http_call(port, "GET", "/v1/status", "", "0123456789abcdef0124", &st);
    CHECK_EQ(st, 401);
    http_call(port, "GET", "/v1/status?token=" + tok, "", "", &st);
    CHECK_EQ(st, 200);
    Json s = call("GET", "/v1/status", "");
    CHECK(st == 200 && s["app"]["name"].str() == "Demo Quest" && s["app"]["build_id"].str() == "A0A1A2A3A4A5A6A7");
    CHECK_EQ(s["app"]["program_id"].str(), "0100000000010000");
    std::string jpg = http_call(port, "GET", "/v1/screen.jpg", "", tok, &st);
    CHECK(st == 200 && jpg.size() > 100 && (unsigned char)jpg[0] == 0xFF && (unsigned char)jpg[1] == 0xD8);
    http_call(port, "GET", "/v1/screen.jpg", "", "", &st);
    CHECK_EQ(st, 401);
    // Hardly any of the heap free: other requests wait, a screenshot doesn't
    // need it.
    be.set_heap(0x148000, 20 * 1024);
    http_call(port, "GET", "/v1/status", "", tok, &st);
    CHECK_EQ(st, 503);
    CHECK(http_call(port, "GET", "/v1/screen.jpg", "", tok, &st) == jpg && st == 200);
    be.set_heap(0, 0);
    // The report for help, sent from the SD card.
    http_call(port, "GET", "/v1/report.zip", "", "", &st);
    CHECK_EQ(st, 401);
    {
        std::string head;
        std::string zip = http_call(port, "GET", "/v1/report.zip", "", tok, &st, &head);
        CHECK(st == 200 && zip.compare(0, 2, "PK") == 0);
        CHECK(head.find("Content-Type: application/zip") != std::string::npos && head.find("filename=\"opencodenx-report") != std::string::npos);
        std::string saved;
        CHECK(vfs::read_file("/ocx/switch/OpenCodeNX/logs/report.zip", saved) && saved == zip);
        oc::zip::Reader z;
        CHECK(z.open("/ocx/switch/OpenCodeNX/logs/report.zip"));
        std::string t;
        CHECK(!z.entries().empty() && z.entries()[0].name == "report.txt" && z.read(z.entries()[0], t));
        CHECK(t.find("Made by: the sysmodule") != std::string::npos && t.find("Sysmodule status (GET /v1/status):") != std::string::npos &&
              t.find("Demo Quest") != std::string::npos);
    }

    // The controller.
    Json r = call("POST", "/v1/input", R"({"steps":[{"press":"A"},{"stick":"left","x":1,"y":-0.5,"ms":200},{"type":"Hi!"},{"touch":[100,200]},{"key":"Enter"},{"repeat":2,"steps":[{"press":["ZL","R"],"ms":50}]}]})");
    CHECK_EQ(st, 200);
    std::vector<std::string> ev;
    for (auto& e : be.events()) ev.push_back(e.what);
    // The controller is plugged in with nothing pressed first.
    std::vector<std::string> want = {
        "pad - 0 0 0 0", "pad A 0 0 0 0", "pad - 0 0 0 0", "pad - 32767 -16384 0 0", "pad - 0 0 0 0",
        "keys 2 11,225", "keys 0", "keys 0 12", "keys 0", "keys 2 30,225", "keys 0",
        "touch 100,200", "touch -", "keys 0 40", "keys 0",
        "pad R+ZL 0 0 0 0", "pad - 0 0 0 0", "pad R+ZL 0 0 0 0", "pad - 0 0 0 0"};
    CHECK(ev == want);
    if (ev != want) for (auto& e : ev) printf("  event: %s\n", e.c_str());
    CHECK(r["ms"].number() >= 500 + 100 + 60 + 200 + 160 * 1 + 100 + 60 + 80 + 220);
    be.clear_events();
    r = call("POST", "/v1/input", R"({"steps":[{"press":"A"},{"press":"Q"}]})");
    CHECK(st == 400 && r["error"].str().find("step 2: unknown button \"Q\"") == 0);
    CHECK(be.events().empty());
    r = call("POST", "/v1/input", R"({"steps":[{"swipe":[[10,10],[110,10]],"ms":64}]})");
    CHECK_EQ(st, 200);
    auto sw = be.events();
    CHECK(sw.size() >= 5 && sw.front().what == "touch 10,10" && sw[sw.size() - 2].what == "touch 110,10" && sw.back().what == "touch -");
    PadState a; a.buttons = BTN_A;
    PadState l; l.ly = 30000;
    be.set_player({{0, PadState()}, {100, a}, {300, PadState()}, {400, l}, {600, PadState()}});
    r = call("POST", "/v1/input/record", R"({"seconds":0.8})");
    CHECK_EQ(st, 200);
    std::string rec = r["steps"].dump();
    CHECK(rec.find(R"({"set":{"buttons":["A"]}})") != std::string::npos);
    CHECK(rec.find(R"("left":[0,30000])") != std::string::npos);
    CHECK(r["steps"][r["steps"].size() - 1].dump() == R"({"set":{}})");
    be.clear_events();
    // A recording plays back.
    call("POST", "/v1/input", "{\"steps\":" + r["steps"].dump() + "}");
    CHECK_EQ(st, 200);
    bool saw_a = false;
    for (auto& e : be.events()) if (e.what == "pad A 0 0 0 0") saw_a = true;
    CHECK(saw_a);
    call("POST", "/v1/input/release", "");
    CHECK(st == 200 && be.events().back().what == "detach");
    // The player's finger is recorded too: down, dragged, lifted.
    be.set_player({{0, PadState()}});
    be.set_player_touch({{0, {}}, {100, {{200, 300}}}, {200, {{202, 301}}}, {300, {{260, 300}}}, {400, {}}});
    r = call("POST", "/v1/input/record", R"({"seconds":0.6})");
    CHECK_EQ(st, 200);
    rec = r["steps"].dump();
    CHECK(rec.find(R"({"set":{"buttons":[],"touch":[200,300]}})") != std::string::npos);
    {
        // The recording is written as text: still one JSON object, steps first.
        std::string raw = http_call(port, "POST", "/v1/input/record", R"({"seconds":0.2})", tok, &st);
        CHECK(st == 200 && raw.compare(0, 10, "{\"steps\":[") == 0 && raw.size() > 20 &&
              raw.compare(raw.size() - 11, 11, ",\"ok\":true}") == 0);
    }
    CHECK(rec.find("[202,301]") == std::string::npos);   // under 4 pixels: the same touch
    CHECK(rec.find(R"("touch":[260,300])") != std::string::npos);
    be.clear_events();
    call("POST", "/v1/input", "{\"steps\":" + r["steps"].dump() + "}");
    CHECK_EQ(st, 200);
    std::vector<std::string> touches;
    for (auto& e : be.events())
        if (starts_with(e.what, "touch ")) touches.push_back(e.what);
    CHECK(touches.size() == 3 && touches[0] == "touch 200,300" && touches[1] == "touch 260,300" && touches[2] == "touch -");
    be.set_player_touch({});
    // Steps are read one at a time from the body's text, checked before
    // anything is pressed; bodies that nest too deep are turned away.
    be.clear_events();
    r = call("POST", "/v1/input", R"({"steps":[{"press":"A"}, {"press":"B"} , {"press":"NOPE"}], "x": [1, {"y": "]"}]})");
    CHECK(st == 400 && r["error"].str().find("step 3:") == 0);
    CHECK(be.events().empty());
    r = call("POST", "/v1/input", R"({"steps":[{"press":"A"},{"press":]}]})");
    CHECK(st == 400);
    r = call("POST", "/v1/input", R"({"steps":{"press":"A"}})");
    CHECK(st == 400 && r["error"].str() == "steps are a list");
    r = call("POST", "/v1/input", R"([1,2])");
    CHECK(st == 400 && r["error"].str() == "the body is a JSON object");
    {
        std::string deep = "{\"steps\":[{\"press\":\"A\",\"x\":";
        for (int k = 0; k < 40; k++) deep += "[";
        for (int k = 0; k < 40; k++) deep += "]";
        deep += "}]}";
        r = call("POST", "/v1/input", deep);
        CHECK(st == 400 && r["error"].str().find("over 32 deep") != std::string::npos);
    }
    r = call("POST", "/v1/input", R"({"steps":[{"press":"A","ms":10}, {"wait":5}]})");
    CHECK_EQ(st, 200);
    // Short of memory: a request is answered 503 instead of running it out.
    be.set_heap(1536 * 1024, 100 * 1024);
    r = call("GET", "/v1/status", "");
    CHECK(st == 503 && r["error"].str().find("short of memory") != std::string::npos);
    be.set_heap(1536 * 1024, 900 * 1024);
    r = call("GET", "/v1/status", "");
    CHECK_EQ(st, 200);
    be.set_heap(0, 0);
    call("POST", "/v1/input", R"({"steps":[{"set":{"touch":[5]}}]})");
    CHECK_EQ(st, 400);

    // Memory.
    r = call("GET", "/v1/memory/regions", "");
    CHECK(st == 200 && r["regions"].size() == 3 && r["regions"][2]["in"].str() == "heap" && r["regions"][0]["perm"].str() == "r-x");
    r = call("POST", "/v1/memory/read", R"({"address":"[main+0x5000]+0x30","type":"u32"})");
    CHECK(st == 200 && r["value"].number() == 100 && r["address"].str() == "0x20001230");
    r = call("POST", "/v1/memory/read", R"({"address":"heap+0x1230","size":4})");
    CHECK(st == 200 && r["hex"].str() == "64000000");
    r = call("POST", "/v1/memory/read", R"({"address":"nowhere+1","type":"u32"})");
    CHECK(st == 400 && r["error"].str().find("unknown base \"nowhere\"") != std::string::npos);
    r = call("POST", "/v1/memory/search", R"({"new":true,"type":"u32","value":100,"where":"heap"})");
    CHECK(st == 200 && r["count"].number() >= 1);
    be.game_tick();
    r = call("POST", "/v1/memory/search", R"({"value":93})");
    CHECK(st == 200 && r["count"].number() == 1 && r["results"][0]["address"].str() == "0x20001230");
    CHECK(r["results"][0]["value"].number() == 93 && r["results"][0]["previous"].number() == 93);
    r = call("POST", "/v1/memory/search", R"({"new":true,"type":"u32","cmp":"unknown","where":"heap"})");
    CHECK(st == 200 && r["count"].number() == 0x400000 / 4);
    be.game_tick();
    r = call("POST", "/v1/memory/search", R"({"cmp":"increased"})");
    CHECK(st == 200 && r["count"].number() == 1 && r["results"][0]["address"].str() == "0x20002000");
    r = call("POST", "/v1/memory/search", R"({"new":true,"type":"f32","value":1.5,"where":"heap"})");
    CHECK(st == 200 && r["count"].number() == 1 && r["results"][0]["address"].str() == "0x20003004" && r["results"][0]["value"].number() == 1.5);
    r = call("GET", "/v1/memory/results?offset=0&limit=5", "");
    CHECK(st == 200 && r["count"].number() == 1 && r["type"].str() == "f32");
    r = call("POST", "/v1/memory/write", R"({"address":"heap+0x1230","type":"u32","value":999})");
    CHECK_EQ(st, 200);
    r = call("POST", "/v1/memory/read", R"({"address":"heap+0x1230","type":"u32"})");
    CHECK(r["value"].number() == 999);
    r = call("POST", "/v1/memory/write", R"({"address":"heap+0x1230","type":"u8","value":300})");
    CHECK(st == 400 && r["error"].str() == "300 doesn't fit in u8");
    r = call("POST", "/v1/memory/write", R"({"address":"main+0x10","hex":"00"})");
    CHECK(st == 400 && r["error"].str().find("isn't writable") != std::string::npos);
    r = call("POST", "/v1/memory/freeze", R"({"address":"heap+0x1230","type":"u32","value":500})");
    CHECK(st == 200 && r["value"].number() == 500);
    be.game_tick();
    r = call("POST", "/v1/memory/read", R"({"address":"heap+0x1230","type":"u32"})");
    CHECK(r["value"].number() == 500);
    r = call("GET", "/v1/memory/frozen", "");
    CHECK(r["frozen"].size() == 1 && r["frozen"][0]["address"].str() == "0x20001230" && r["frozen"][0]["width"].number() == 4);
    call("POST", "/v1/memory/unfreeze", R"({"address":"0x20001230"})");
    CHECK_EQ(st, 200);
    call("POST", "/v1/process/pause", "");
    CHECK(st == 200 && be.events().back().what == "pause");

    // Cheats.
    r = call("POST", "/v1/cheats/add", R"({"text":"[Inf HP]\n04000000 00001230 000003E7\n\n[Fast]\r\n04000000 00003004 40000000\n"})");
    CHECK(st == 200 && r["ids"].size() == 2);
    r = call("POST", "/v1/cheats/add", R"({"text":"[Bad]\n0400 0000\n"})");
    CHECK(st == 400 && r["error"].str().find("line 2: cheat codes are 8-digit hex words") == 0);
    r = call("GET", "/v1/cheats", "");
    CHECK(st == 200 && r["cheats"].size() == 2 && r["cheats"][0]["name"].str() == "Inf HP" && r["cheats"][0]["enabled"].boolean());
    CHECK_EQ(r["file"].str(), "/atmosphere/contents/0100000000010000/cheats/A0A1A2A3A4A5A6A7.txt");
    call("POST", "/v1/cheats/toggle", "{\"id\":" + std::to_string((int)r["cheats"][1]["id"].number()) + "}");
    r = call("GET", "/v1/cheats", "");
    CHECK(!r["cheats"][1]["enabled"].boolean());
    r = call("POST", "/v1/cheats/save", "");
    CHECK(st == 200 && r["cheats"].number() == 2);
    std::string saved;
    vfs::read_file("/ocx/atmosphere/contents/0100000000010000/cheats/A0A1A2A3A4A5A6A7.txt", saved);
    CHECK_EQ(saved, std::string("[Inf HP]\n04000000 00001230 000003E7\n\n[Fast]\n04000000 00003004 40000000\n\n"));

    // Apps.
    r = call("GET", "/v1/apps", "");
    CHECK(st == 200 && r["apps"].size() == 2 && r["apps"][1]["name"].str() == "Puzzle Garden" && r["apps"][1]["id"].str() == "01000000000A0000");
    r = call("POST", "/v1/apps/remove", R"({"id":"01000000000A0000"})");
    CHECK(st == 400 && r["error"].str().find("confirm") != std::string::npos);
    call("POST", "/v1/apps/remove", R"({"id":"01000000000A0000","confirm":"01000000000A0000"})");
    CHECK_EQ(st, 200);
    CHECK(call("GET", "/v1/apps", "")["apps"].size() == 1);
    call("POST", "/v1/apps/close", "");
    CHECK_EQ(st, 200);
    s = call("GET", "/v1/status", "");
    CHECK(st == 200 && s["app"].is_null());
    r = call("POST", "/v1/memory/read", R"({"address":"heap","size":4})");
    CHECK(st == 409 && r["error"].str() == "no game is running");
    call("GET", "/v1/nothing", "");
    CHECK_EQ(st, 404);
    // A fixed set of threads serves every request: many requests leave no
    // threads behind (on the console each one counted against the system's
    // thread limit).
    auto threads = [] {
        std::string t;
        if (FILE* f = fopen("/proc/self/status", "rb")) {
            char b[4096];
            size_t n;
            while ((n = fread(b, 1, sizeof b, f)) > 0) t.append(b, n);
            fclose(f);
        }
        size_t at = t.find("Threads:");
        return at == std::string::npos ? -1 : atoi(t.c_str() + at + 8);
    };
    int before = threads();
    for (int i = 0; i < 40; i++) http_call(port, "GET", "/v1/ping", "", "", &st);
    CHECK(st == 200 && before > 0 && threads() == before);
    // The virtual controller is plugged in only while someone uses it.
    auto unplugged = [&] {
        for (int i = 0; i < 40 && be.pad_attached(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return !be.pad_attached();
    };
    auto stays = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return be.pad_attached();
    };
    call("POST", "/v1/input/release", "");
    CHECK(!be.pad_attached());
    // Touches, typing, a step that presses nothing and one that fails don't need it.
    be.clear_events();
    call("POST", "/v1/input", R"({"steps":[{"touch":[5,5]},{"type":"a"},{"set":{}},{"release":"all"},{"stick":"left","x":0,"y":0},{"set":{"touch":[9,9]}},{"set":{}}]})");
    CHECK(st == 200 && !be.pad_attached());
    for (auto& ev2 : be.events()) CHECK(!starts_with(ev2.what, "pad") && ev2.what != "detach");
    // Somebody who doesn't say who they are: 10 s after their last input.
    r = call("POST", "/v1/input", R"({"steps":[{"press":"B"}]})");
    CHECK(be.pad_attached() && r["controller"].boolean());
    r = call("GET", "/v1/status", "");
    CHECK(r["controller"].boolean() && r["controller_for"].str() == "a request");
    be.sleep_ms(9000);
    CHECK(stays());
    be.sleep_ms(1500);
    CHECK(unplugged());
    CHECK(!call("GET", "/v1/status", "").has("controller_for"));
    // ...and a button they hold stays held, as before.
    call("POST", "/v1/input", R"({"steps":[{"hold":"ZR"}]})");
    be.sleep_ms(60000);
    CHECK(stays());
    call("POST", "/v1/input", R"({"steps":[{"release":"all"}]})");
    be.sleep_ms(10500);
    CHECK(unplugged());
    // An agent's session: between its moves it stays, its turn's end
    // unplugs it at once and lets go of what it held.
    call("POST", "/v1/input", R"({"who":"ses_a","steps":[{"press":"A"},{"hold":"R"}]})");
    r = call("GET", "/v1/status", "");
    CHECK(r["controller_for"].str() == "the agent");
    be.sleep_ms(100000);
    CHECK(stays());
    be.clear_events();
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"done"})");
    CHECK(st == 200 && !r["controller"].boolean() && !be.pad_attached());
    CHECK(be.events().size() == 2 && be.events()[0].what == "pad - 0 0 0 0" && be.events()[1].what == "detach");
    // It turns to something else: a moment longer. It never says anything
    // again (its app was closed): three minutes.
    call("POST", "/v1/input", R"({"who":"ses_a","steps":[{"press":"A"}]})");
    call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"idle"})");
    be.sleep_ms(25000);
    CHECK(stays());
    be.sleep_ms(6000);
    CHECK(unplugged());
    call("POST", "/v1/input", R"({"who":"ses_a","steps":[{"press":"A"},{"hold":"R"}]})");
    be.sleep_ms(181000);
    CHECK(unplugged());
    // Two of them: it stays until the last one is done.
    call("POST", "/v1/input", R"({"who":"ses_a","steps":[{"press":"A"}]})");
    call("POST", "/v1/input", R"({"who":"ses_b","steps":[{"press":"B"}]})");
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"done"})");
    CHECK(r["controller"].boolean() && stays());
    r = call("POST", "/v1/input/controller", R"({"who":"ses_b","state":"done"})");
    CHECK(!r["controller"].boolean() && !be.pad_attached());
    // Asked to stay: plugged in with nothing pressed, across turns, until
    // it's told off or ten minutes unused.
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"on"})");
    CHECK(st == 200 && r["controller"].boolean());
    call("POST", "/v1/input", R"({"who":"ses_a","steps":[{"press":"A"}]})");
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"done"})");
    CHECK(r["controller"].boolean());
    be.sleep_ms(500000);
    CHECK(stays());
    be.sleep_ms(110000);
    CHECK(unplugged());
    call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"on"})");
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"off"})");
    CHECK(!r["controller"].boolean() && !be.pad_attached());
    r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"maybe"})");
    CHECK(st == 400 && r["error"].str() == "state is on, idle, done or off");
    // A long sequence stops when its session is done (the user stopped the
    // turn); somebody else's goes on.
    {
        std::atomic<int> code{0};
        std::string said;
        std::string many = R"({"who":"ses_a","steps":[{"repeat":1000,"steps":[)";
        for (int k = 0; k < 40; k++) many += R"({"repeat":1000,"steps":[{"press":"A","ms":20}]},)";
        many += R"({"wait":1}]}]})";
        std::thread t([&] {
            int s2 = 0;
            said = http_call(port, "POST", "/v1/input", many, tok, &s2);
            code = s2;
        });
        be.real_per_ms = 10;   // two minutes of presses take 12 s
        for (int i = 0; i < 100 && !be.pad_attached(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        call("POST", "/v1/input/controller", R"({"who":"ses_b","state":"done"})");
        CHECK(code == 0);
        r = call("POST", "/v1/input/controller", R"({"who":"ses_a","state":"done"})");
        CHECK(!r["controller"].boolean() && !be.pad_attached());
        t.join();
        be.real_per_ms = 0;
        CHECK(code == 409 && said.find("stopped") != std::string::npos);
    }
    srv.stop();
    th.join();
    vfs::remove_tree("/ocx");
}

// ocnxd follows console-control.json: off without a token, on when the app
// writes one, and off again with "enabled": false.
TEST(ocnxd_config) {
    using namespace ocnxd;
    vfs::mkdirs("/ocy/switch/OpenCodeNX");
    std::string root = vfs::real("/ocy");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    ocnxd::Config c;
    CHECK(!config_load(conf, c));
    vfs::write_file("/ocy/switch/OpenCodeNX/console-control.json", "{\"token\": \"short\"}");
    CHECK(!config_load(conf, c));
    int port = 0;
    for (int p = 47931; p < 47951 && !port; p++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
        close(fd);
    }
    CHECK(port != 0);
    std::string on = "{\"token\": \"abcdefabcdefabcdef12\", \"port\": " + std::to_string(port) + "}";
    vfs::write_file("/ocy/switch/OpenCodeNX/console-control.json", on);
    CHECK(config_load(conf, c) && c.port == port && !c.lan && c.token == "abcdefabcdefabcdef12");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    int st = 0;
    for (int i = 0; i < 100 && st != 200; i++) {
        http_call(port, "GET", "/v1/status", "", "abcdefabcdefabcdef12", &st);
        if (st != 200) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK_EQ(st, 200);
    vfs::write_file("/ocy/switch/OpenCodeNX/console-control.json", "{\"enabled\": false, \"token\": \"abcdefabcdefabcdef12\", \"port\": " + std::to_string(port) + "}");
    for (int i = 0; i < 80 && st != 0; i++) {
        http_call(port, "GET", "/v1/status", "", "abcdefabcdefabcdef12", &st);
        if (st != 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 0);   // nothing listens
    srv.stop();
    th.join();
    vfs::remove_tree("/ocy");
}

// The sysmodule never holds the Web UI's port: it only looks, every few
// seconds, whether OpenCodeNX answers there, to know when the app closed
// (and then carries a task on with the chat agent). Nothing answers there
// while the app is closed: the WebUI is the app's.
TEST(ocnxd_web) {
    using namespace ocnxd;
    vfs::mkdirs("/ocw/switch/OpenCodeNX");
    std::string root = vfs::real("/ocw");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48011), webp = free_port(48061);
    CHECK(api && webp);
    const std::string key = "abcdefabcdefabcdef12";
    vfs::write_file("/ocw/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + ", \"web\": {\"on\": true, \"port\": " + std::to_string(webp) + "}}");
    ocnxd::Config c;
    CHECK(config_load(conf, c) && c.web_port == webp);
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    for (int i = 0; i < 100 && !srv.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(srv.app_closed());
    int st = 0;
    http_call(webp, "GET", "/", "", "", &st);
    CHECK_EQ(st, 0);   // nothing listens there: the sysmodule only looked
    // The app opens: it asks for the port (nothing to give back), and takes it.
    Json r = Json::parse_or(http_call(api, "POST", "/v1/web/release", "", key, &st));
    CHECK(st == 200 && r["released"].boolean(false));
    CHECK(!srv.app_closed());
    int app_fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(app_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)webp);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    CHECK(bind(app_fd, (sockaddr*)&a, sizeof a) == 0 && listen(app_fd, 4) == 0);
    // It says it's closing while it still answers: the app is still there.
    http_call(api, "POST", "/v1/web/take", "", key, &st);
    CHECK_EQ(st, 200);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    CHECK(!srv.app_closed());
    // Gone: the sysmodule notices within a few seconds.
    close(app_fd);
    for (int i = 0; i < 80 && !srv.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(srv.app_closed());
    std::string log;
    vfs::read_file("/ocw/switch/OpenCodeNX/logs/sysmodule.log", log);
    CHECK(log.find("nothing answers, OpenCodeNX is closed") != std::string::npos);
    // Off in the settings: nothing is looked at.
    vfs::write_file("/ocw/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + ", \"web\": {\"on\": false, \"port\": " + std::to_string(webp) + "}}");
    for (int i = 0; i < 60 && srv.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!srv.app_closed());
    srv.stop();
    th.join();
    vfs::remove_tree("/ocw");
}
// When the console's network goes down or comes back (sleep, Wi-Fi), its
// listening sockets can be aborted: every accept() fails ("Software caused
// connection abort") until the socket is made again. The user's web.log had
// ten such lines a second and nothing else: the overlay's "The sessions
// didn't load". The sysmodule now opens the port again, waiting longer each
// time it keeps failing, and says so once.
TEST(accept_health) {
    oc::AcceptHealth h;
    CHECK_EQ((int)h.fail(EINTR), (int)oc::AcceptHealth::kRetry);
    CHECK_EQ(h.fails, 0);
    for (int i = 1; i < oc::AcceptHealth::kFailsToReopen; i++) CHECK_EQ((int)h.fail(ECONNABORTED), (int)oc::AcceptHealth::kRetry);
    CHECK_EQ((int)h.fail(ECONNABORTED), (int)oc::AcceptHealth::kReopen);
    std::vector<int> delays;
    for (int i = 0; i < 8; i++) delays.push_back(h.reopen_delay_ms());
    CHECK(delays == std::vector<int>({0, 1000, 2000, 5000, 10000, 30000, 30000, 30000}));
    CHECK_EQ(h.fails, 0);
    CHECK_EQ((int)h.fail(EMFILE), (int)oc::AcceptHealth::kWait);
    for (int i = 0; i < 20; i++) CHECK_EQ((int)h.fail(ENFILE), (int)oc::AcceptHealth::kWait);   // never made again for it
    CHECK_EQ(h.accepted(), (uint64_t)26);
    CHECK_EQ(h.fails, 0);
    CHECK_EQ(h.reopen_delay_ms(), 0);   // a connection came: the waits start again
    CHECK_EQ(h.accepted(), (uint64_t)0);
}

TEST(ocnxd_dead_port) {
    using namespace ocnxd;
    vfs::mkdirs("/ocdp/switch/OpenCodeNX");
    std::string root = vfs::real("/ocdp");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    std::string log_path = root + "/switch/OpenCodeNX/logs/sysmodule.log";
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48111), webp = free_port(48161);
    CHECK(api && webp);
    const std::string key = "abcdefabcdefabcdef34";
    vfs::write_file("/ocdp/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + ", \"web\": {\"on\": true, \"port\": " + std::to_string(webp) + "}}");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    int st = 0;
    auto status_until = [&](int port, const std::string& path, const std::string& tok, int want, int tries) {
        for (int i = 0; i < tries; i++) {
            st = 0;   // a connection refused leaves it as it was
            http_call(port, "GET", path, "", tok, &st);
            if (st == want) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    };
    CHECK(status_until(api, "/v1/status", key, 200, 100));
    auto read_log = [&] {
        std::string t;
        std::ifstream in(log_path, std::ios::binary);
        t.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return t;
    };
    auto count = [](const std::string& text, const std::string& what) {
        size_t n = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) n++;
        return n;
    };
    size_t lines_before = count(read_log(), "\n");

    // Every accept() fails: the port is closed and opened again, and a
    // connection waiting is let go of (not left hanging).
    be.fail_accepts = -1;
    auto t0 = std::chrono::steady_clock::now();
    http_call(api, "GET", "/v1/status", "", key, &st);
    CHECK_EQ(st, 0);
    long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 3000);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    http_call(api, "GET", "/v1/status", "", key, &st);   // the second time: opened again after 1 s
    CHECK_EQ(st, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    int failed = be.accepts_failed.load();
    CHECK(failed >= 10);
    // The network is back: the port answers again by itself.
    be.fail_accepts = 0;
    CHECK(status_until(api, "/v1/status", key, 200, 60));
    std::string log = read_log();
    CHECK(count(log, "control port: every connection fails (Software caused connection abort, 5 in a row") >= 2);
    CHECK(count(log, "so it is opened again in 1 s") >= 1);
    CHECK(count(log, "control port: open again") >= 2);
    CHECK(count(log, "control port: connections come in again (") == 1);
    CHECK(count(log, "couldn't accept a connection") == 0);
    CHECK(count(log, "nothing answers, OpenCodeNX is closed") == 1);   // said once
    size_t lines = count(log, "\n") - lines_before;
    CHECK(lines < 20);
    if (lines >= 20) printf("%s\n", log.c_str());

    // Out of sockets: the connection waits in the backlog and gets its
    // answer; the port isn't opened again for it, and the log says so twice.
    be.accept_errno = EMFILE;
    be.fail_accepts = 25;
    http_call(api, "GET", "/v1/status", "", key, &st);
    CHECK_EQ(st, 200);
    log = read_log();
    CHECK(count(log, "control port: couldn't accept a connection (Too many open files), 1 in a row: out of sockets, it waits") == 1);
    CHECK(count(log, "control port: couldn't accept a connection (Too many open files), 10 in a row") == 1);
    CHECK(count(log, "control port: connections come in again (25 had failed)") == 1);
    CHECK(count(log, "control port: open again") == 2 || count(log, "control port: open again") == 3);

    // OpenCodeNX has the port: the sysmodule sees it there, and sees it
    // gone soon after it closed (it never holds the port itself).
    std::string mine = "http://127.0.0.1:" + std::to_string(webp) + "/";
    be.sys_free = 100 << 20;
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));   // it has seen which app is on the screen
    http_call(api, "POST", "/v1/web/release", "{\"by\":\"agent\"}", key, &st);
    CHECK_EQ(st, 200);
    int app = socket(AF_INET, SOCK_STREAM, 0);
    {
        int one = 1;
        setsockopt(app, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)webp);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        CHECK(bind(app, (sockaddr*)&a, sizeof a) == 0 && listen(app, 4) == 0);
    }
    http_call(api, "POST", "/v1/agent", "{\"url\":\"" + mine + "\",\"name\":\"n\",\"pid\":85}", key, &st);
    CHECK_EQ(st, 200);
    http_call(api, "POST", "/v1/web/take", "{}", key, &st);   // it looks at once
    std::this_thread::sleep_for(std::chrono::milliseconds(3500));
    CHECK(!srv.app_closed() && count(read_log(), "OpenCodeNX (or its chat agent) answers there") == 1);
    std::string err;
    be.app_kill(err);
    close(app);
    for (int i = 0; i < 60 && !srv.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(srv.app_closed() && count(read_log(), "nothing answers, OpenCodeNX is closed") == 2);
    srv.stop();
    th.join();
    vfs::remove_tree("/ocdp");
}

// OpenCodeNX paused behind the HOME menu holds its port and answers nothing:
// the overlay asks the sysmodule to close it (by the process it said it is),
// only while it still doesn't answer, and never the chat agent.
// A chat agent that said it quit but whose process stayed (a thread
// waiting in a socket call kept it from ending, with its memory and
// threads; the console froze when a game started next): once nothing has
// answered on its port for 30 s, the sysmodule stops it.
TEST(ocnxd_stops_agent_left_behind) {
    using namespace ocnxd;
    vfs::remove_tree("/ocor");
    vfs::mkdirs("/ocor/switch/OpenCodeNX");
    std::string root = vfs::real("/ocor");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48411), webp = free_port(48461);
    CHECK(api && webp);
    const std::string key = "abcdefabcdefabcdef78";
    vfs::write_file("/ocor/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + ", \"web\": {\"on\": true, \"port\": " + std::to_string(webp) + "}}");
    FakeBackend be;
    std::atomic<bool> alive{true};
    std::atomic<int> stops{0};
    be.is_running = [&](uint64_t id) { return id == kChatAgent && alive.load(); };
    be.on_stop = [&](uint64_t id) {
        if (id != kChatAgent) return;
        stops++;
        alive = false;
    };
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    // Nothing answers on the WebUI's port: the agent has let go of it.
    for (int i = 0; i < 100 && !srv.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(srv.app_closed());
    std::this_thread::sleep_for(std::chrono::seconds(20));
    CHECK(alive.load() && stops == 0);   // not before 30 s
    for (int i = 0; i < 200 && alive.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!alive.load() && stops == 1);
    std::string log;
    vfs::read_file("/ocor/switch/OpenCodeNX/logs/sysmodule.log", log);
    CHECK(contains(log, "chat agent: still here 30 s after it stopped answering, so it was stopped"));
    srv.stop();
    th.join();
    vfs::remove_tree("/ocor");
}

TEST(ocnxd_agent_close) {
    using namespace ocnxd;
    vfs::mkdirs("/ocac/switch/OpenCodeNX");
    std::string root = vfs::real("/ocac");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48211), webp = free_port(48261);
    CHECK(api && webp);
    const std::string key = "abcdefabcdefabcdef56";
    vfs::write_file("/ocac/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + ", \"web\": {\"on\": true, \"port\": " + std::to_string(webp) + "}}");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    int st = 0;
    for (int i = 0; i < 100 && st != 200; i++) {
        st = 0;
        http_call(api, "GET", "/v1/status", "", key, &st);
        if (st != 200) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 200);
    // A paused program: it listens, and never takes a connection.
    auto listener = [](int port) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || listen(fd, 8) != 0) { close(fd); return -1; }
        return fd;
    };
    int paused_port = free_port(48311), awake_port = free_port(48361);
    int paused = listener(paused_port), awake = listener(awake_port);
    CHECK(paused >= 0 && awake >= 0);
    // One that answers whatever it's asked.
    std::atomic<bool> stop{false};
    std::thread answering([&] {
        while (!stop) {
            pollfd p = {awake, POLLIN, 0};
            if (poll(&p, 1, 50) != 1) continue;
            int c = accept(awake, nullptr, nullptr);
            if (c < 0) continue;
            char buf[512];
            recv(c, buf, sizeof buf, 0);
            const char* ok = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
            send(c, ok, strlen(ok), MSG_NOSIGNAL);
            close(c);
        }
    });
    auto say = [&](int port, const std::string& kind, int pid) {
        Json b = Json::object();
        b["url"] = "http://127.0.0.1:" + std::to_string(port) + "/";
        b["token"] = "tok";
        b["name"] = "Nintendo Switch";
        b["kind"] = kind;
        if (pid) b["pid"] = pid;
        if (kind == "app") b["pauses"] = true;
        http_call(api, "POST", "/v1/agent", b.dump(), key, &st);
        return st;
    };
    auto close_it = [&](int port) {
        Json b = Json::object();
        b["url"] = "http://127.0.0.1:" + std::to_string(port) + "/";
        return Json::parse_or(http_call(api, "POST", "/v1/agent/close", b.dump(), key, &st));
    };
    CHECK_EQ(say(awake_port, "app", 77), 200);
    CHECK_EQ(say(paused_port, "app", 4242), 200);
    Json agents = Json::parse_or(http_call(api, "GET", "/v1/agent", "", key, &st))["agents"];
    CHECK(agents.size() == 2 && agents[0]["kind"].str() == "app" && agents[0]["pid"].integer() == 4242 && agents[0]["pauses"].boolean(false));
    // Nothing there; one that answers; the chat agent, or one that didn't
    // say its process: left alone.
    Json r = close_it(48999);
    CHECK_EQ(st, 404);
    r = close_it(awake_port);
    CHECK_EQ(st, 409);
    CHECK(contains(r["error"].str(), "answers now"));
    CHECK_EQ(say(paused_port, "chat", 4242), 200);
    r = close_it(paused_port);
    CHECK_EQ(st, 400);
    CHECK_EQ(say(paused_port, "app", 0), 200);
    r = close_it(paused_port);
    CHECK_EQ(st, 400);
    CHECK(be.stopped_pids.empty());
    // The paused app: its process ends, it leaves the list, and the chat
    // agent is asked to start (here it isn't installed, and says so).
    CHECK_EQ(say(paused_port, "app", 4242), 200);
    r = close_it(paused_port);
    CHECK_EQ(st, 200);
    CHECK(r["closed"].boolean(false) && r["chat"].is_string());
    CHECK(be.stopped_pids.size() == 1 && be.stopped_pids[0] == 4242);
    agents = Json::parse_or(http_call(api, "GET", "/v1/agent", "", key, &st))["agents"];
    CHECK(agents.size() == 1 && agents[0]["pid"].integer() == 77);
    std::string log;
    for (int i = 0; i < 50 && !contains(log, "starting the chat agent in place"); i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        vfs::read_file("/ocac/switch/OpenCodeNX/logs/sysmodule.log", log);
    }
    CHECK(contains(log, "closed OpenCodeNX (process 4242): it was paused and answered nothing"));
    CHECK(contains(log, "starting the chat agent in place of the OpenCodeNX that was closed"));
    // One that runs as the console's application: closed from the HOME menu.
    CHECK_EQ(say(paused_port, "app", 0x55), 200);
    be.game_front = false;
    r = close_it(paused_port);
    CHECK(st == 200 && r["closed"].boolean(false));
    uint64_t prog = 1, pid = 1;
    std::string e2;
    for (int i = 0; i < 100 && prog; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        be.running(prog, pid, e2);
    }
    CHECK(prog == 0 && be.stopped_pids.size() == 1);
    stop = true;
    answering.join();
    close(paused);
    close(awake);
    srv.stop();
    th.join();
    vfs::remove_tree("/ocac");
}

// Console control is on by default; the sysmodule sees the app take the Web
// UI's port and let go of it, and never holds it.
TEST(console_shares_web_port) {
    using namespace ocnxd;
    vfs::mkdirs("/ocs/data");
    Engine e;
    e.init("/ocs/data", "/ocs");
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48111), webp = free_port(48161);
    e.config().server_port = webp;
    auto conf_text = [] {
        std::string t;
        vfs::read_file("/ocs/data/console-control.json", t);
        return t;
    };
    // The first start turns it on, with the Web UI's settings.
    console::startup(e);
    Json c = Json::parse_or(conf_text());
    CHECK(c["enabled"].boolean(false) && c["token"].str().size() == 32 && !c["lan"].boolean(true));
    CHECK(c["web"]["on"].boolean(false) && c["web"]["port"].integer() == webp && c["web"]["open"].is_null());
    c["port"] = api;
    vfs::write_file("/ocs/data/console-control.json", c.dump(2));
    // Turned off, it stays off.
    std::string err;
    CHECK(console::disable(e, err));
    console::startup(e);
    CHECK(!console::state(e)["enabled"].boolean(true));
    c["enabled"] = true;
    vfs::write_file("/ocs/data/console-control.json", c.dump(2));

    // Nothing answers on the port while the app is closed...
    FakeBackend be;
    ocnxd::Server sys(be, vfs::real("/ocs/data"), vfs::real("/ocs"));
    std::thread th([&] { sys.run(vfs::real("/ocs/data/console-control.json")); });
    for (int i = 0; i < 100 && !sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(sys.app_closed());
    int st = 0;
    http_call(webp, "GET", "/app", "", "", &st);
    CHECK_EQ(st, 0);
    {
        // ...the app opens on it at once...
        oc::Server app(e);
        CHECK(app.start(webp, "", &err));
        for (int i = 0; i < 100 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK_EQ(app.port(), webp);
        for (int i = 0; i < 40 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(!sys.app_closed());   // it said so at once
        http_call(webp, "GET", "/app", "", "", &st);
        CHECK_EQ(st, 401);   // the app's own Web UI: sign in
        app.stop();
    }
    // ...and the sysmodule sees it gone soon after it closes.
    for (int i = 0; i < 60 && !sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(sys.app_closed());
    {
        // Another program holds the port: the app takes the next free one,
        // and moves back once the usual one is free.
        int other = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(other, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)webp);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        CHECK(bind(other, (sockaddr*)&a, sizeof a) == 0 && listen(other, 4) == 0);
        oc::Server app(e);
        CHECK(app.start(webp, "", &err));
        for (int i = 0; i < 100 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(app.port() != webp && app.port() > webp && app.wanted_port() == webp && app.port() != console::kPort);
        http_call(app.port(), "GET", "/app", "", "", &st);
        CHECK_EQ(st, 401);
        close(other);
        for (int i = 0; i < 100 && app.port() != webp; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_EQ(app.port(), webp);
        http_call(webp, "GET", "/app", "", "", &st);
        CHECK_EQ(st, 401);
        app.stop();
    }
    sys.stop();
    th.join();
    vfs::remove_tree("/ocs");
    vfs::remove_tree("/atmosphere");
}

// Chat with the app closed: the overlay wakes the chat agent through the
// sysmodule, the agent takes the WebUI's port, the app opening stops it, and
// it goes by itself when nothing uses it.
TEST(chat_agent_handover) {
    using namespace ocnxd;
    vfs::mkdirs("/och/data");
    vfs::mkdirs("/och/atmosphere/contents/420000000000C0DF");
    vfs::write_file("/och/atmosphere/contents/420000000000C0DF/exefs.nsp", "nsp");
    Engine e;
    e.init("/och/data", "/och");
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48211), webp = free_port(48261);
    e.config().server_port = webp;
    e.config().server_pairing = false;
    console::startup(e);
    Json c = Json::parse_or([] { std::string t; vfs::read_file("/och/data/console-control.json", t); return t; }());
    CHECK(c["web"]["agent"].boolean(false));
    c["port"] = api;
    const std::string key = c["token"].str();
    vfs::write_file("/och/data/console-control.json", c.dump(2));

    // The pretend console runs the agent in a thread of this process.
    std::atomic<bool> agent_on{false}, agent_stop{false};
    std::atomic<int> starts{0};
    std::vector<std::thread> agents;
    std::mutex amu;
    FakeBackend be;
    be.on_start = [&](uint64_t id, std::string& err) {
        if (id != kChatAgent) { err = "no such program"; return false; }
        if (agent_on) return true;
        agent_on = true;
        agent_stop = false;
        starts++;
        std::lock_guard<std::mutex> g(amu);
        agents.emplace_back([&, webp] {
            agentd::Options o;
            o.data_dir = "/och/data";
            o.root = "/och";
            o.port = webp;
            o.idle_ms = starts == 1 ? 60000 : 1500;
            agentd::run(o, &agent_stop);
            agent_on = false;
        });
        return true;
    };
    be.on_stop = [&](uint64_t) { agent_stop = true; };
    be.is_running = [&](uint64_t id) { return id == kChatAgent && agent_on.load(); };
    ocnxd::Server sys(be, vfs::real("/och/data"), vfs::real("/och"));
    std::thread th([&] { sys.run(vfs::real("/och/data/console-control.json")); });
    for (int i = 0; i < 100 && !sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(sys.app_closed());
    auto closed_again = [&] {
        for (int i = 0; i < 80 && !sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return sys.app_closed();
    };
    auto start_chat = [&] {
        int s2 = 0;
        return Json::parse_or(http_call(api, "POST", "/v1/agent/start", "{}", key, &s2))["chat"].str();
    };

    // The chat agent doesn't start by itself (it takes memory games need),
    // only when the overlay asks...
    int st = 0;
    std::string body = http_call(api, "GET", "/v1/agent", "", key, &st);
    CHECK_EQ(st, 200);
    CHECK_EQ(Json::parse_or(body)["chat"].str(), std::string("stopped"));
    CHECK_EQ(starts.load(), 0);
    CHECK_EQ(start_chat(), std::string("starting"));
    CHECK_EQ(starts.load(), 1);
    // ...and a moment later the agent answers there (the WebUI's own sign-in).
    for (int i = 0; i < 100; i++) {
        http_call(webp, "GET", "/app", "", "", &st);
        if (st == 401) break;   // nothing while it starts
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 401);
    for (int i = 0; i < 80 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!sys.app_closed());
    std::string again = start_chat();   // asked again: nothing more
    CHECK(again == "starting" || again == "running");
    CHECK_EQ(starts.load(), 1);
    std::string log;
    vfs::read_file("/och/data/logs/agentd.log", log);
    CHECK(log.find("chat on port " + std::to_string(webp)) != std::string::npos);

    // The app opens: the agent saves and goes, and the app gets the port.
    {
        std::string err;
        oc::Server app(e);
        CHECK(app.start(webp, "", &err));
        for (int i = 0; i < 100 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK_EQ(app.port(), webp);
        CHECK(!agent_on.load());
        vfs::read_file("/och/data/logs/agentd.log", log);
        CHECK(log.find("quit: OpenCodeNX is opening") != std::string::npos);
        app.stop();
    }
    std::string wlog;
    vfs::read_file("/och/data/logs/sysmodule.log", wlog);
    CHECK(wlog.find("chat agent: stopped, OpenCodeNX is opening") != std::string::npos);

    // The app closed: nothing answers on the port; the overlay's polls
    // don't wake the agent, its ask does, and with nothing sent to it
    // (reading doesn't count) it gives the port back.
    CHECK(closed_again());
    for (int i = 0; i < 5; i++) http_call(api, "GET", "/v1/agent", "", key, &st);
    CHECK_EQ(starts.load(), 1);
    start_chat();
    for (int i = 0; i < 100; i++) {
        http_call(webp, "GET", "/app", "", "", &st);
        if (st == 401) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 401);
    CHECK_EQ(starts.load(), 2);
    for (int i = 0; i < 80 && agent_on.load(); i++) {
        http_call(webp, "GET", "/app", "", "", &st);   // a page still open
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(!agent_on.load());
    vfs::read_file("/och/data/logs/agentd.log", log);
    CHECK(log.find("quit: unused for 1 s") != std::string::npos);
    CHECK(closed_again());

    // The app closes in the middle of a task (it wrote resume.json): once
    // nothing answers on the port, the sysmodule starts the chat agent to
    // carry it on, and the agent takes the note.
    {
        std::string err;
        oc::Server app(e);
        CHECK(app.start(webp, "", &err));
        for (int i = 0; i < 100 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        vfs::write_file("/och/data/resume.json",
                        "{\"time\": " + std::to_string((long long)time(nullptr)) + ", \"sessions\": [\"ses_gone\"]}");
        app.stop();
    }
    for (int i = 0; i < 150 && starts.load() < 3; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_EQ(starts.load(), 3);
    for (int i = 0; i < 100 && vfs::exists("/och/data/resume.json"); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!vfs::exists("/och/data/resume.json"));
    vfs::read_file("/och/data/logs/sysmodule.log", wlog);
    CHECK(contains(wlog, "a task was running when OpenCodeNX closed: starting the chat agent to carry it on"));
    for (int i = 0; i < 80 && agent_on.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!agent_on.load());   // nothing it could carry on: it goes when unused
    CHECK(closed_again());

    // Killed in the middle of a task: the note it kept as it ran does the
    // same, once its process is gone.
    {
        std::string err;
        oc::Server app(e);
        CHECK(app.start(webp, "", &err));
        for (int i = 0; i < 100 && sys.app_closed(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        be.alive_pid = 77;
        vfs::write_file("/och/data/resume-live.json", "{\"time\": " + std::to_string((long long)time(nullptr)) +
                                                          ", \"up\": 0, \"pid\": 77, \"sessions\": [\"ses_gone\"], \"tries\": {}}");
        app.stop();
    }
    CHECK(closed_again());
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    CHECK_EQ(starts.load(), 3);   // still running
    CHECK(vfs::exists("/och/data/resume-live.json"));
    be.alive_pid = 0;
    for (int i = 0; i < 100 && starts.load() < 4; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_EQ(starts.load(), 4);
    CHECK(!vfs::exists("/och/data/resume-live.json"));
    for (int i = 0; i < 100 && vfs::exists("/och/data/resume.json"); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!vfs::exists("/och/data/resume.json"));
    vfs::read_file("/och/data/logs/sysmodule.log", wlog);
    CHECK(contains(wlog, "OpenCodeNX was ended in the middle of a task: starting the chat agent to carry it on"));
    for (int i = 0; i < 80 && agent_on.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!agent_on.load() && closed_again());

    // Without 20 MB of system memory free, the overlay's ask doesn't start
    // it (the console would load 3.5 MB of it before it could check for
    // itself).
    be.sys_free = 15 << 20;
    CHECK(contains(start_chat(), "not enough system memory for the chat: 15 MB free, and it needs 20 MB"));
    CHECK_EQ(starts.load(), 4);
    be.sys_free = -1;

    // Turned off in the app: nothing starts.
    e.config().chat_when_closed = false;
    console::sync_web(e);
    std::string state;
    for (int i = 0; i < 40; i++) {
        state = Json::parse_or(http_call(api, "GET", "/v1/agent", "", key, &st))["chat"].str();
        if (state == "off") break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(state, std::string("off"));
    CHECK_EQ(start_chat(), std::string("off"));
    CHECK_EQ(starts.load(), 4);

    agent_stop = true;
    sys.stop();
    th.join();
    for (auto& t : agents) t.join();
    vfs::remove_tree("/och");
}

// The memory every sysmodule shares never runs out because of OpenCodeNX:
// at 0, system services and Atmosphere's fatal handler fail and the console
// crashes, and with a sysmodule starting at boot, it crashes at every start.
TEST(ocnxd_memory_guard) {
    using namespace ocnxd;
    const std::string root = "/omg";
    vfs::remove_tree(root);
    vfs::mkdirs(root + "/data/sysmodule");
    const std::string flag = root + "/atmosphere/contents/420000000000C0DE/flags/boot2.flag";
    vfs::mkdirs(vfs::dirname(flag));
    vfs::write_file(flag, "");
    const std::string data = vfs::real(root + "/data"), sd = vfs::real(root);
    auto guard = [&] {
        std::string t;
        vfs::read_file(root + "/data/sysmodule/boot-guard", t);
        return t;
    };
    FakeBackend be;
    // Started at boot three times in a row, never running long: the fourth
    // time it turns itself off.
    be.uptime = 30000;
    for (int i = 1; i <= 3; i++) {
        ocnxd::Server sys(be, data, sd);
        std::thread th([&] { sys.run(data + "/console-control.json"); });
        for (int k = 0; k < 100 && guard() != std::to_string(i); k++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(guard(), std::to_string(i));
        sys.stop();
        th.join();
    }
    {
        ocnxd::Server sys(be, data, sd);
        sys.run(data + "/console-control.json");   // returns at once
    }
    CHECK(!vfs::exists(flag));
    std::string off;
    CHECK(vfs::read_file(root + "/data/sysmodule/disabled.txt", off));
    CHECK(contains(off, "restarted 3 times") && contains(off, "Restart the sysmodule"));
    CHECK_EQ(guard(), std::string("0"));
    // Started by the app later (the console on for an hour): not counted;
    // started at boot and then running 3 minutes: the count starts again.
    be.uptime = 3600000;
    {
        ocnxd::Server sys(be, data, sd);
        std::thread th([&] { sys.run(data + "/console-control.json"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        sys.stop();
        th.join();
    }
    CHECK_EQ(guard(), std::string("0"));
    be.uptime = 30000;
    {
        ocnxd::Server sys(be, data, sd);
        std::thread th([&] { sys.run(data + "/console-control.json"); });
        for (int k = 0; k < 100 && guard() != "1"; k++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(guard(), std::string("1"));
        be.sleep_ms((int)kHealthyMs + 1000);
        sys.memory_step();
        CHECK_EQ(guard(), std::string("0"));
        sys.stop();
        th.join();
    }
    be.uptime = 3600000;

    // Under 3 MB free as it starts: it ends at once, saying why.
    be.sys_free = 2 << 20;
    {
        ocnxd::Server sys(be, data, sd);
        sys.run(data + "/console-control.json");
    }
    std::string why;
    CHECK(vfs::read_file(root + "/data/sysmodule/stopped.txt", why));
    CHECK(contains(why, "only 2.0 MB of system memory free"));

    // Under 6 MB with the chat agent running: the agent is stopped.
    std::atomic<bool> agent_on{true};
    std::atomic<int> stops{0};
    be.is_running = [&](uint64_t id) { return id == kChatAgent && agent_on.load(); };
    be.on_stop = [&](uint64_t id) {
        if (id == kChatAgent) {
            agent_on = false;
            stops++;
        }
    };
    be.sys_free = 5 << 20;
    {
        ocnxd::Server sys(be, data, sd);
        CHECK(sys.memory_step());
        CHECK(!agent_on.load());
        CHECK_EQ(stops.load(), 1);
        int st = 0;
        std::string type, out;
        sys.handle("GET", "/v1/agent", "", "", st, type, out);
        CHECK(contains(Json::parse_or(out)["chat"].str(), "the console needed its memory back (5.0 MB free)"));
    }
    // Plenty of memory but few threads left for the system: the agent is
    // stopped too, and it isn't started again while that lasts.
    be.sys_free = 64 << 20;
    agent_on = true;
    be.threads_left = 3;
    {
        ocnxd::Server sys(be, data, sd);
        CHECK(sys.memory_step(true));
        CHECK(!agent_on.load());
        CHECK_EQ(stops.load(), 2);
        int st = 0;
        std::string type, out;
        sys.handle("GET", "/v1/agent", "", "", st, type, out);
        CHECK(contains(Json::parse_or(out)["chat"].str(), "short of threads"));
        std::string log;
        CHECK(vfs::read_file(root + "/data/logs/sysmodule.log", log));
        CHECK(contains(log, "limits: 3 threads, 500 events and 500 IPC sessions left, 64.0 MB of memory free"));
    }
    // 27 threads left, as a console with several sysmodules has at the HOME
    // menu: the agent runs and is left alone.
    agent_on = true;
    be.threads_left = 27;
    {
        ocnxd::Server sys(be, data, sd);
        CHECK(sys.memory_step(true));
        CHECK(agent_on.load());
        CHECK_EQ(stops.load(), 2);
    }
    agent_on = false;
    be.threads_left = -1;
    be.sys_free = 5 << 20;
    // With 5 MB and nothing to stop, the sysmodule stays. Once running, it
    // stays at 2.5 MB too (its own memory never grows), and ends only under
    // 1 MB for 5 checks in a row.
    {
        ocnxd::Server sys(be, data, sd);
        CHECK(sys.memory_step(true));
        be.sys_free = (2 << 20) + 512 * 1024;
        for (int i = 0; i < 10; i++) CHECK(sys.memory_step(true));
        be.sys_free = 512 * 1024;
        for (int i = 0; i < 4; i++) CHECK(sys.memory_step(true));
        be.sys_free = 2 << 20;   // a moment with more starts the count again
        CHECK(sys.memory_step(true));
        be.sys_free = 512 * 1024;
        for (int i = 0; i < 4; i++) CHECK(sys.memory_step(true));
        CHECK(!sys.memory_step(true));
        std::string why;
        CHECK(vfs::read_file(root + "/data/sysmodule/stopped.txt", why));
        CHECK(contains(why, "under 1.0 MB of system memory free for 5 seconds"));
    }
    // Starting with 2.5 MB free, it doesn't run.
    be.sys_free = (2 << 20) + 512 * 1024;
    {
        ocnxd::Server sys(be, data, sd);
        CHECK(!sys.memory_step(true));
    }
    be.sys_free = -1;
    vfs::remove_tree(root);
}

// The chat agent quits by itself when the system's memory runs low.
TEST(chat_agent_low_memory) {
    vfs::remove_tree("/ocl");
    vfs::mkdirs("/ocl/data/agentd");
    int port = 0;
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(fd, (sockaddr*)&a, sizeof a);
        socklen_t al = sizeof a;
        getsockname(fd, (sockaddr*)&a, &al);
        port = ntohs(a.sin_port);
        close(fd);
    }
    agentd::Options o;
    o.data_dir = "/ocl/data";
    o.root = "/ocl";
    o.port = port;
    o.system_free = [](uint64_t& f) {
        f = 4ull << 20;
        return true;
    };
    auto t0 = std::chrono::steady_clock::now();
    CHECK_EQ(agentd::run(o), 0);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
    std::string log, err;
    vfs::read_file("/ocl/data/logs/agentd.log", log);
    CHECK(contains(log, "quit: the console needed its memory back (4.0 MB free)"));
    CHECK(vfs::read_file("/ocl/data/agentd/error.txt", err) && contains(err, "stopped: the console needed its memory back"));
    vfs::remove_tree("/ocl");
}

// The console tool and console control, against ocnxd on a pretend console.
// The app's requests to the sysmodule on the console say how far they got.
TEST(console_call_says_where_it_stopped) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(ls, (sockaddr*)&a, sizeof a) == 0 && listen(ls, 4) == 0);
    socklen_t al = sizeof a;
    getsockname(ls, (sockaddr*)&a, &al);
    console::Target t;
    t.local = true;
    t.host = "127.0.0.1";
    t.port = ntohs(a.sin_port);
    t.base = "http://127.0.0.1:" + std::to_string(t.port);
    std::string where = "127.0.0.1:" + std::to_string(t.port);
    // Accepted, then nothing: no answer in the time given.
    std::atomic<int> mode{0};
    std::thread th([&] {
        for (int i = 0; i < 3; i++) {
            int fd = accept(ls, nullptr, nullptr);
            if (fd < 0) return;
            char buf[4096];
            if (mode == 0) {
                recv(fd, buf, sizeof buf, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            } else if (mode == 1) {
                recv(fd, buf, sizeof buf, 0);
            } else {
                std::string got;
                while (got.find("\r\n\r\n") == std::string::npos) {
                    ssize_t n = recv(fd, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    got.append(buf, (size_t)n);
                }
                std::string body = got.find("GET /v1/ping HTTP/1.0\r\n") == 0 && got.find("Authorization: Bearer tok\r\n") != std::string::npos
                                       ? "{\"ok\":true,\"version\":\"9\"}" : "{}";
                std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                                   "\r\nConnection: close\r\n\r\n" + body;
                send(fd, resp.data(), resp.size(), 0);
            }
            close(fd);
            mode++;
        }
    });
    t.token = "tok";
    console::Reply r = console::call(t, "GET", "/v1/ping", "", 1);
    CHECK_EQ(r.cause, "connected to " + where + " and sent the request, but no answer came in 1 s");
    CHECK(!r.ok() && r.message().find("isn't answering: connected to") != std::string::npos);
    while (mode == 0) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r = console::call(t, "GET", "/v1/ping", "", 2);
    CHECK_EQ(r.cause, "connected to " + where + " and sent the request, but it closed the connection without answering");
    while (mode == 1) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r = console::call(t, "GET", "/v1/ping", "", 2);
    CHECK(r.ok() && r.json["version"].str() == "9");
    th.join();
    close(ls);
    // Nothing listening.
    r = console::call(t, "GET", "/v1/ping", "", 2);
    CHECK_EQ(r.cause, "connecting to " + where + " failed: Connection refused");
}

// A WebSocket client for the live controller's tests: the answer's head,
// then masked text frames out and whole frames in.
struct WsClient {
    int fd = -1;
    std::string head, buf;
    bool dial(int port, const std::string& path, const std::string& key = "dGhlIHNhbXBsZSBub25jZQ==") {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, (sockaddr*)&a, sizeof a) != 0) return false;
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n\r\n";
        send(fd, req.data(), req.size(), 0);
        char tmp[4096];
        while (buf.find("\r\n\r\n") == std::string::npos) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 3000) <= 0) return false;
            ssize_t n = recv(fd, tmp, sizeof tmp, 0);
            if (n <= 0) break;
            buf.append(tmp, (size_t)n);
        }
        size_t h = buf.find("\r\n\r\n");
        if (h == std::string::npos) { head = buf; return false; }
        head = buf.substr(0, h);
        buf.erase(0, h + 4);
        return head.compare(0, 12, "HTTP/1.1 101") == 0;
    }
    void text(const std::string& s) {
        std::string f(1, (char)0x81);
        f += (char)(0x80 | s.size());   // short messages only
        const char mask[4] = {0x11, 0x22, 0x33, 0x44};
        f.append(mask, 4);
        for (size_t i = 0; i < s.size(); i++) f += (char)(s[i] ^ mask[i & 3]);
        send(fd, f.data(), f.size(), 0);
    }
    // The next frame: its opcode and payload; op -1 after timeout_ms.
    // What the live controller says of the virtual controller ({"controller":
    // ...}) goes to pad_said instead.
    std::string pad_said;
    std::string next(int& op, int timeout_ms = 3000) {
        for (;;) {
            std::string m = next_frame(op, timeout_ms);
            if (op != 1 || m.compare(0, 14, "{\"controller\":") != 0) return m;
            pad_said = m;
        }
    }
    std::string next_frame(int& op, int timeout_ms) {
        char tmp[65536];
        for (;;) {
            if (buf.size() >= 2) {
                uint64_t n = (unsigned char)buf[1] & 0x7f;
                size_t at = 2;
                if (n == 126 && buf.size() >= 4) { n = ((unsigned char)buf[2] << 8) | (unsigned char)buf[3]; at = 4; }
                else if (n == 127 && buf.size() >= 10) { n = 0; for (int i = 0; i < 8; i++) n = (n << 8) | (unsigned char)buf[2 + i]; at = 10; }
                if (n < 126 || at > 2) {
                    if (buf.size() >= at + n) {
                        op = buf[0] & 0x0f;
                        std::string payload = buf.substr(at, (size_t)n);
                        buf.erase(0, at + (size_t)n);
                        return payload;
                    }
                }
            }
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, timeout_ms) <= 0) { op = -1; return ""; }
            ssize_t n = recv(fd, tmp, sizeof tmp, 0);
            if (n <= 0) { op = -1; return ""; }
            buf.append(tmp, (size_t)n);
        }
    }
    void hang_up() { if (fd >= 0) close(fd); fd = -1; }
    ~WsClient() { hang_up(); }
};

// The live controller: a WebSocket to the sysmodule, held buttons until
// they are let go, and the app's tunnel to it; pictures on demand.
TEST(console_live) {
    using namespace ocnxd;
    CHECK_EQ(ocnxd::ws_accept("dGhlIHNhbXBsZSBub25jZQ=="), std::string("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));   // RFC 6455's example
    vfs::mkdirs("/oclive/data");
    FakeBackend be;
    ocnxd::Server srv(be, vfs::real("/oclive/data"), vfs::real("/oclive"));
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123";
    cfg.port = 0;
    std::string err;
    CHECK(srv.listen(cfg, err));
    int port = srv.port();
    std::thread th([&] { srv.serve(); });
    auto has_event = [&](const std::string& what) {
        for (int i = 0; i < 200; i++) {
            for (const auto& ev : be.events())
                if (ev.what == what) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    {
        WsClient no;
        CHECK(!no.dial(port, "/v1/live") && no.head.find("401") != std::string::npos);
    }
    {
        WsClient ws;
        CHECK(ws.dial(port, "/v1/live?token=" + cfg.token));
        CHECK(ws.head.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);
        int op = 0;
        CHECK(ws.next(op) == "{\"ok\":true}" && op == 1);
        ws.text("{\"pad\":[1,0,32767,0,0]}");
        CHECK(has_event("pad A 0 32767 0 0"));
        ws.text("{\"pad\":[3,0,0,-40000,0]}");
        CHECK(has_event("pad A+B 0 0 -32767 0"));
        ws.text("{\"touch\":[100,2000]}");
        CHECK(has_event("touch 100,719"));
        ws.text("{\"touch\":null}");
        CHECK(has_event("touch -"));
        ws.text("{\"keys\":[2,4,5]}");
        CHECK(has_event("keys 2 4,5"));
        ws.text("not json");
        CHECK(ws.next(op).find("a message is a small JSON object") != std::string::npos);
        CHECK(ws.pad_said == "{\"controller\":true,\"by\":\"the browser\"}");
        be.clear_events();
        ws.hang_up();   // gone without closing: nothing stays down
        CHECK(has_event("pad - 0 0 0 0") && has_event("keys 0"));
        // The page closed: the controller is unplugged 3 s later.
        CHECK(be.pad_attached());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        be.sleep_ms(3500);
        CHECK(has_event("detach") && !be.pad_attached());
    }
    {
        // Unplugged from the page, and by itself a minute after the last press.
        WsClient ws;
        CHECK(ws.dial(port, "/v1/live?token=" + cfg.token));
        int op = 0;
        ws.next(op);
        ws.text("{\"touch\":[1,1]}");
        ws.text("{\"touch\":null}");
        CHECK(has_event("touch 1,1") && has_event("touch -") && !be.pad_attached());   // a touch doesn't need it
        be.clear_events();
        ws.text("{\"pad\":[2,0,0,0,0]}");
        CHECK(has_event("pad B 0 0 0 0"));
        ws.text("{\"unplug\":true}");
        CHECK(has_event("detach"));
        ws.next(op, 400);
        CHECK(ws.pad_said == "{\"controller\":false}");
        ws.text("{\"pad\":[2,0,0,0,0]}");
        ws.text("{\"pad\":[0,0,0,0,0]}");
        for (int i = 0; i < 100 && !be.pad_attached(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        be.sleep_ms(58000);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(be.pad_attached());
        be.clear_events();
        be.sleep_ms(3000);
        CHECK(has_event("detach"));
    }
    {
        // Held, then silence (a connection that dropped without a word).
        WsClient ws;
        CHECK(ws.dial(port, "/v1/live?token=" + cfg.token));
        int op = 0;
        ws.next(op);
        ws.text("{\"pad\":[16,0,0,0,0]}");
        CHECK(has_event("pad LSTICK 0 0 0 0"));
        be.clear_events();
        std::string m = ws.next(op, 5000);
        CHECK(m.find("released") != std::string::npos && has_event("pad - 0 0 0 0"));
        // A second browser takes the controller; the first is told.
        WsClient two;
        CHECK(two.dial(port, "/v1/live?token=" + cfg.token));
        std::string close_msg;
        for (int i = 0; i < 5 && op != 8; i++) close_msg = ws.next(op);
        CHECK(op == 8 && close_msg.size() > 2 && (unsigned char)close_msg[0] == 0x0f && (unsigned char)close_msg[1] == 0xa0);
        CHECK(close_msg.find("another browser took the live controller") != std::string::npos);
    }
    {
        // No live video any more: the route is gone, and pictures come one
        // at a time (GET /v1/screen.jpg), as many as an agent takes.
        WsClient v;
        CHECK(!v.dial(port, "/v1/live/video?fps=30&token=" + cfg.token));
        std::string shot(ocnxd::PictureBuffer::kSize, '\0');
        size_t shot_n = 0;
        CHECK(be.screen_jpeg(&shot[0], shot.size(), shot_n, false, err));
        shot.resize(shot_n);
        int st = 0, good = 0;
        for (int i = 0; i < 20; i++) good += http_call(port, "GET", "/v1/screen.jpg", "", cfg.token, &st) == shot && st == 200;
        CHECK_EQ(good, 20);
        {   // the buffer is one: a second picture waits for the first
            ocnxd::PictureBuffer held(false, 1000);
            CHECK((bool)held && !ocnxd::PictureBuffer(true, 10) && !ocnxd::PictureBuffer(false, 10));
        }
        CHECK(http_call(port, "GET", "/v1/screen.jpg", "", cfg.token, &st) == shot && st == 200);
    }
    {
        // Through the app: /console/v1/live goes through to the sysmodule.
        Engine e;
        e.init("/oclive/data", "/oclive");
        e.config().server_pairing = false;
        Json conf = Json::object();
        conf["token"] = cfg.token;
        conf["port"] = port;
        conf["enabled"] = true;
        vfs::write_file("/oclive/data/console-control.json", conf.dump());
        oc::Server app(e);
        int ap = 0;
        for (int p = 47781; p < 47801 && !ap; p++)
            if (app.start(p, "")) ap = p;
        CHECK(ap != 0);
        WsClient ws;
        CHECK(ws.dial(ap, "/console/v1/live", "x3JJHMbDL1EzLkh9GBhXDw=="));
        CHECK(ws.head.find("Sec-WebSocket-Accept: HSmrc0sMlYUkAGmm5OPpG2HaGWk=") != std::string::npos);
        int op = 0;
        CHECK(ws.next(op) == "{\"ok\":true}");
        be.clear_events();
        ws.text("{\"pad\":[8192,0,0,0,0]}");
        CHECK(has_event("pad UP 0 0 0 0"));
        // A picture through the app, as the Console tab takes them.
        int st = 0;
        std::string pic = http_call(ap, "GET", "/console/v1/screen.jpg", "", "", &st);
        CHECK(st == 200 && pic.size() > 3 && (unsigned char)pic[0] == 0xff && (unsigned char)pic[1] == 0xd8);
        WsClient v;
        CHECK(!v.dial(ap, "/console/v1/live/video"));
        ws.hang_up();
        app.stop();
    }
    srv.stop();
    th.join();
}

// The dot on the console's screen: orange while something controls the
// console, green while something only watches it, off 3 s after, its layer
// let go of after a minute off, and tried again 10 s after it failed.
TEST(ocnxd_dot) {
    using namespace ocnxd;
    // Its picture.
    std::vector<uint16_t> px;
    dot_picture(Dot::controlled, kDotPx, px);
    CHECK_EQ(px.size(), (size_t)kDotPx * kDotPx);
    uint16_t mid = px[(size_t)(kDotPx / 2) * kDotPx + kDotPx / 2];
    CHECK_EQ(mid, (uint16_t)(0xF000 | 0x0F | 0x09 << 4));   // opaque orange: red F, green 9, blue 0
    CHECK_EQ(px[0], (uint16_t)0);                          // the corners are clear
    uint16_t ring = px[(size_t)(kDotPx / 2) * kDotPx + 2];   // left of the disc: the dark ring
    CHECK((ring >> 12) > 0 && (ring >> 12) < 15 && (ring & 0xFFF) == 0);
    dot_picture(Dot::watched, kDotPx, px);
    CHECK_EQ(px[(size_t)(kDotPx / 2) * kDotPx + kDotPx / 2], (uint16_t)(0xF000 | 0x3 | 0xC << 4 | 0x5 << 8));
    dot_picture(Dot::off, kDotPx, px);
    CHECK(std::all_of(px.begin(), px.end(), [](uint16_t v) { return v == 0; }));
    CHECK_EQ(std::string(dot_name(Dot::controlled)), std::string("controlled"));

    vfs::mkdirs("/ocdot/data");
    FakeBackend be;
    be.uptime = 600000;   // the console has been on for a while
    int closes = 0;
    {
        ocnxd::Server srv(be, vfs::real("/ocdot/data"), vfs::real("/ocdot"));
        ocnxd::Config cfg;
        cfg.token = "0123456789abcdef0123";
        cfg.port = 0;
        std::string err;
        CHECK(srv.listen(cfg, err));
        int port = srv.port();
        std::thread th([&] { srv.serve(); });
        auto status = [&] {
            int st = 0;
            return Json::parse_or(http_call(port, "GET", "/v1/status", "", cfg.token, &st));
        };
        auto dot_is = [&](const std::string& want) {
            for (int i = 0; i < 150; i++) {
                if (status()["dot"].str() == want) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            return false;
        };
        auto press = [&] {
            int st = 0;
            http_call(port, "POST", "/v1/input", R"({"keep_ms":2500,"steps":[{"press":"A"}]})", cfg.token, &st);
            return st;
        };
        CHECK(dot_is("off") && be.dot_draws == 0);
        // The agent presses A: orange at once, while its controller is
        // plugged in, and for 10 s at least: it thinks between its presses.
        CHECK_EQ(press(), 200);
        CHECK(dot_is("controlled") && be.dot_shown == (int)Dot::controlled);
        int draws = be.dot_draws;
        be.sleep_ms(8000);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(status()["dot"].str() == "controlled" && be.dot_draws > draws);   // drawn again while it's on
        be.sleep_ms(2500);
        CHECK(dot_is("off") && be.dot_shown == 0 && be.dot_closes == 0);   // cleared, the layer kept
        // A screenshot: green; the agent pressing something: orange over it.
        int st = 0;
        http_call(port, "GET", "/v1/screen.jpg", "", cfg.token, &st);
        CHECK(st == 200 && dot_is("watched") && be.dot_shown == (int)Dot::watched);
        CHECK_EQ(press(), 200);
        CHECK(dot_is("controlled"));
        be.sleep_ms(10500);
        CHECK(dot_is("off"));
        // Off for a minute: its layer goes back.
        be.sleep_ms(61000);
        for (int i = 0; i < 100 && be.dot_closes == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(be.dot_closes.load(), 1);
        // The console only just started (the agent restarted it): the
        // display may lose a layer made that early, so it's made again every
        // 5 s, until one is made once the console has started.
        auto closes_reach = [&](int n) {
            for (int i = 0; i < 100 && be.dot_closes < n; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return be.dot_closes.load();
        };
        be.uptime = 12000;
        CHECK_EQ(press(), 200);
        CHECK(dot_is("controlled") && be.dot_closes == 1);
        be.sleep_ms(5500);
        CHECK_EQ(closes_reach(2), 2);
        CHECK(dot_is("controlled") && be.dot_shown == (int)Dot::controlled);
        be.uptime = 100000;
        CHECK_EQ(press(), 200);
        be.sleep_ms(5500);
        CHECK_EQ(closes_reach(3), 3);
        CHECK_EQ(press(), 200);
        be.sleep_ms(5500);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(be.dot_closes == 3 && status()["dot"].str() == "controlled");   // that one stays
        be.sleep_ms(10500);
        CHECK(dot_is("off"));
        // A browser that only watches the live controller: no dot. Orange
        // from its first press, until its controller is unplugged.
        {
            WsClient ws;
            CHECK(ws.dial(port, "/v1/live?token=" + cfg.token));
            int op = 0;
            ws.next(op);
            ws.text("{\"pad\":[0,0,0,0,0]}");
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            CHECK(status()["dot"].str() == "off" && !be.pad_attached());
            ws.text("{\"pad\":[1,0,0,0,0]}");
            CHECK(dot_is("controlled"));
            ws.text("{\"pad\":[0,0,0,0,0]}");
            be.sleep_ms(10000);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CHECK(status()["dot"].str() == "controlled");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(status()["dot"].str() == "controlled");   // 10 s after it ends
        be.sleep_ms(10500);
        CHECK(dot_is("off"));
        // A picture of the screen: green for a moment.
        {
            int st = 0;
            http_call(port, "GET", "/v1/screen.jpg", "", cfg.token, &st);
            CHECK_EQ(st, 200);
            CHECK(dot_is("watched"));
        }
        be.sleep_ms(3500);
        CHECK(dot_is("off"));
        // It can't show: off, the reason in /v1/status, tried again 10 s later.
        be.set_dot_fail("opening the display failed (2114-0006, 0xc72)");
        closes = be.dot_closes;
        CHECK_EQ(press(), 200);
        Json s;
        for (int i = 0; i < 150 && !s.has("dot_error"); i++) {
            s = status();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(s["dot"].str() == "off" && s["dot_error"].str() == "opening the display failed (2114-0006, 0xc72)");
        CHECK(be.dot_shown == 0 && be.dot_closes > closes);
        be.set_dot_fail("");
        CHECK_EQ(press(), 200);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(status()["dot"].str() == "off");   // not yet
        be.sleep_ms(10500);
        CHECK_EQ(press(), 200);
        CHECK(dot_is("controlled") && !status().has("dot_error"));
        srv.stop();
        th.join();
        closes = be.dot_closes;
    }
    CHECK_EQ(be.dot_closes.load(), closes + 1);   // the server going away lets go of it
    vfs::remove_tree("/ocdot");
}

TEST(console_tool) {
    using namespace ocnxd;
    vfs::mkdirs("/occ/data");
    Engine e;
    e.init("/occ/data", "/occ");
    CHECK(!e.tools().get("console")->offered(e));   // off until it's set up
    console::Target t;
    std::string err;
    CHECK(!console::target(e, t, err) && err.find("opencodenx.json") != std::string::npos);

    // Turning it on (on a PC: the settings and the boot flag, nothing to start).
    CHECK(console::enable(e, false, err));
    Json st = console::state(e);
    CHECK(st["boot"].boolean() && st["enabled"].boolean() && !st["lan"].boolean() && st["token"].str().size() == 32);
    CHECK(vfs::is_file("/atmosphere/contents/420000000000C0DE/flags/boot2.flag"));
    std::string token = st["token"].str();
    CHECK(console::enable(e, true, err));
    CHECK(console::state(e)["token"].str() == token && console::state(e)["lan"].boolean());   // the token stays

    // ocnxd itself, on the port the settings name.
    FakeBackend be;
    ocnxd::Server srv(be, vfs::real("/occ/data"), vfs::real("/occ"));
    ocnxd::Config cfg;
    cfg.token = token;
    cfg.port = 0;
    CHECK(srv.listen(cfg, err));
    std::thread th([&] { srv.serve(); });
    Json conf = Json::object();
    conf["token"] = token;
    conf["port"] = srv.port();
    conf["enabled"] = true;
    vfs::write_file("/occ/data/console-control.json", conf.dump());
    CHECK(console::state(e)["running"].boolean());
    CHECK(e.tools().get("console")->offered(e));

    std::string sid = e.create_session();
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = sid;
    ctx.cwd = "/occ";
    Tool* tool = e.tools().get("console");
    auto run = [&](const std::string& js) { return tool->execute(Json::parse_or(js), ctx); };
    ToolResult r = run(R"({"action":"status"})");
    CHECK(!r.error && r.output.find("Running: Demo Quest 0100000000010000 v1.2.0, build A0A1A2A3A4A5A6A7") != std::string::npos);
    CHECK(r.output.find("(a simulated console)") != std::string::npos);
    r = run(R"({"action":"screen"})");
    CHECK(!r.error && r.images.size() == 1 && r.images[0].mime == "image/jpeg");
    r = run(R"({"action":"press","buttons":["A"],"look":true,"settle":0})");
    CHECK(!r.error && r.images.size() == 1 && r.output.find("Done in 660 ms.") == 0);
    CHECK(be.events().size() > 1 && be.events()[0].what == "pad - 0 0 0 0" && be.events()[1].what == "pad A 0 0 0 0");
    CHECK_EQ(tool->title(Json::parse_or(R"({"action":"press","buttons":["A","ZR"]})")), std::string("console: press A+ZR"));
    // The virtual controller goes with the turn; "controller" keeps it or unplugs it.
    CHECK(be.pad_attached());
    r = run(R"({"action":"status"})");
    CHECK(r.output.find("Virtual controller: plugged in, used by the agent\n") != std::string::npos);
    console::pad_done(e, "ses_other", false);   // never used it
    CHECK(be.pad_attached());
    console::pad_done(e, sid, false);
    CHECK(!be.pad_attached());
    r = run(R"({"action":"status"})");
    CHECK(r.output.find("Virtual controller: unplugged (your next press plugs it in)\n") != std::string::npos);
    r = run(R"({"action":"controller","enabled":true})");
    CHECK(!r.error && r.output.find("stays between your turns") != std::string::npos && be.pad_attached());
    console::pad_done(e, sid, false);
    CHECK(be.pad_attached());
    r = run(R"({"action":"controller","enabled":false})");
    CHECK(!r.error && r.output == "The virtual controller is unplugged." && !be.pad_attached());
    r = run(R"({"action":"controller"})");
    CHECK(be.pad_attached());
    console::pad_done(e, sid, true);   // the user stopped the turn
    CHECK(!be.pad_attached());
    {
        // Stopped in the middle of a long sequence: the tool returns at once.
        std::atomic<bool> stop{false};
        ToolContext c2 = ctx;
        c2.cancel = &stop;
        std::string many = R"({"action":"input","steps":[{"repeat":1000,"steps":[)";
        for (int k = 0; k < 40; k++) many += R"({"repeat":1000,"steps":[{"press":"A","ms":20}]},)";
        many += R"({"wait":1}]}]})";
        std::thread stopper([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            stop = true;
        });
        be.real_per_ms = 10;
        ToolResult r2 = tool->execute(Json::parse_or(many), c2);
        stopper.join();
        be.real_per_ms = 0;
        CHECK(r2.error && r2.output == "Stopped.");
        console::pad_done(e, sid, true);
        CHECK(!be.pad_attached());
    }
    r = run(R"({"action":"press"})");
    CHECK(r.error && r.output == "press needs buttons, like [\"A\"]");
    r = run(R"({"action":"input","steps":[{"press":"NOPE"}]})");
    CHECK(r.error && r.output.find("step 1: unknown button") == 0);
    r = run(R"({"action":"read","address":"[main+0x5000]+0x30","type":"u32"})");
    CHECK(!r.error && r.output == "0x20001230 = 100 (u32, 0x64)");
    r = run(R"({"action":"read","address":"heap+0x1230","size":20})");
    CHECK(!r.error && r.output == "0020001230  64 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n0020001240  00 00 00 00\n");
    r = run(R"({"action":"search","new":true,"type":"u32","value":100,"where":"heap"})");
    CHECK(!r.error && r.output.find("1 u32 matches.\n0x20001230 = 100\n") == 0);
    be.game_tick();
    r = run(R"({"action":"search","cmp":"decreased"})");
    CHECK(!r.error && r.output.find("1 u32 matches.\n0x20001230 = 93\n") == 0);
    r = run(R"({"action":"freeze","address":"heap+0x1230","type":"u32","value":"0x3e7"})");
    CHECK(!r.error && r.output == "Froze 0x20001230 at 999.");
    r = run(R"({"action":"cheat_add","text":"[Inf HP]\n04000000 00001230 000003E7\n"})");
    CHECK(!r.error && r.output == "Added 1 cheats: [1].");
    r = run(R"({"action":"cheats"})");
    CHECK(!r.error && r.output.find("#1 [on]  Inf HP\n") == 0);
    PadState a; a.buttons = BTN_A;
    be.set_player({{0, PadState()}, {50, a}, {150, PadState()}});
    r = run(R"({"action":"record","seconds":0.5,"name":"jump once"})");
    CHECK(!r.error && r.output.find("Saved as \"jumponce\"") != std::string::npos);
    CHECK(vfs::is_file("/occ/data/console/sequences/jumponce.json"));
    r = run(R"({"action":"sequences"})");
    CHECK(!r.error && r.output == "jumponce\n");
    be.clear_events();
    r = run(R"({"action":"play","name":"jumponce"})");
    CHECK(!r.error && be.events().size() >= 3);
    r = run(R"({"action":"apps"})");
    CHECK(!r.error && r.output == "0100000000010000  Demo Quest v1.2.0\n01000000000A0000  Puzzle Garden v2.0.1\n");
    // Pressing buttons asks; reading doesn't; removing a game never offers "always".
    auto needs = tool->permissions(Json::parse_or(R"({"action":"press","buttons":["A"]})"), ctx);
    CHECK(needs.size() == 1 && needs[0].action == "console" && needs[0].resources[0] == "input" && needs[0].always.size() == 1);
    CHECK(tool->permissions(Json::parse_or(R"({"action":"read","address":"heap"})"), ctx).empty());
    needs = tool->permissions(Json::parse_or(R"({"action":"remove","id":"01000000000A0000"})"), ctx);
    CHECK(needs.size() == 1 && needs[0].always.empty());
    CHECK(evaluate(default_rules(), "console", "input") == Effect::Ask);
    needs = tool->permissions(Json::parse_or(R"({"action":"close"})"), ctx);
    CHECK(needs.size() == 1 && needs[0].resources[0] == "apps");
    needs = tool->permissions(Json::parse_or(R"({"action":"close","force":true})"), ctx);
    CHECK(needs.size() == 1 && needs[0].resources[0] == "end the running app" && contains(needs[0].title, "hasn't saved is lost"));
    be.app_stays = true;
    r = run(R"({"action":"close"})");
    CHECK(r.error && contains(r.output, "still open") && contains(r.output, "force: true ends it at once"));
    be.app_stays = false;
    r = run(R"({"action":"close"})");
    CHECK(!r.error && r.output == "Closed 0100000000010000.");
    r = run(R"({"action":"read","address":"heap","type":"u32"})");
    CHECK(r.error && r.output == "no game is running");

    // The other sysmodules, through their own tool.
    {
        Tool* sm = e.tools().get("sysmodules");
        CHECK(sm && sm->offered(e));
        auto go = [&](const std::string& in) { return sm->execute(Json::parse_or(in), ctx); };
        vfs::mkdirs("/occ/atmosphere/contents/420000000000000E");
        vfs::write_file("/occ/atmosphere/contents/420000000000000E/exefs.nsp", "x");
        vfs::write_file("/occ/atmosphere/contents/420000000000000E/toolbox.json", R"({"name":"sys-ftpd","requires_reboot":false})");
        std::atomic<bool> ftpd{false};
        be.is_running = [&](uint64_t id) { return id == 0x420000000000000Eull && ftpd; };
        be.on_start = [&](uint64_t, std::string&) { return ftpd = true; };
        be.on_stop = [&](uint64_t) { ftpd = false; };
        r = go(R"({"action":"enable","id":"420000000000000E"})");
        CHECK(!r.error && r.output == "sys-ftpd is on: it runs now and starts with the console." && ftpd);
        be.procs = {{0x420000000000000Eull, 130, 3355443}};
        r = go(R"({"action":"list","all":true})");
        CHECK(!r.error && contains(r.output, "RAM in use: games 0.0 MB of 3285 MB") && contains(r.output, "420000000000000E  sys-ftpd: on, running, 3.2 MB\n"));
        CHECK(contains(r.output, "All processes, by RAM:\n420000000000000E  3.2 MB"));
        r = go(R"({"action":"disable","id":"420000000000000E"})");
        CHECK(!r.error && contains(r.output, "sys-ftpd is off") && !ftpd);
        r = go(R"({"action":"disable","id":"420000000000C0DE"})");
        CHECK(r.error && contains(r.output, "OpenCodeNX's own"));
        CHECK(sm->permissions(Json::parse_or(R"({"action":"list"})"), ctx).empty());
        needs = sm->permissions(Json::parse_or(R"({"action":"disable","id":"010000000000BD00"})"), ctx);
        CHECK(needs.size() == 1 && needs[0].always.empty() && needs[0].title == "sysmodules: disable MissionControl");
        be.is_running = nullptr;
    }

    // A wrong token, and nothing listening.
    conf["token"] = "ffffffffffffffffffffffffffffffff";
    vfs::write_file("/occ/data/console-control.json", conf.dump());
    r = run(R"({"action":"status"})");
    CHECK(r.error && r.output.find("turned the token down") != std::string::npos);
    srv.stop();
    th.join();
    conf["port"] = 1;
    vfs::write_file("/occ/data/console-control.json", conf.dump());
    r = run(R"({"action":"status"})");
    // It says how far the request got.
    CHECK(r.error && r.output.find("the OpenCodeNX sysmodule isn't answering: connecting to 127.0.0.1:1 failed: Connection refused") == 0);

    CHECK(console::disable(e, err));
    st = console::state(e);
    CHECK(!st["boot"].boolean() && !st["enabled"].boolean());
    CHECK(!e.tools().get("console")->offered(e));
    e.shutdown();
    vfs::remove_tree("/occ");
    vfs::remove_tree("/atmosphere/contents/420000000000C0DE");
}

// Automations with the app closed: a PC's OpenCodeNX, with the console's
// address and token in opencodenx.json, runs an automation whose agent uses
// the console tool on ocnxd (here on the fake backend). The config's
// "permission" lets it press buttons without anyone there to answer.
TEST(automation_drives_remote_console) {
    using namespace ocnxd;
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    const std::string press_call =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"console\","
        "\"arguments\":\"{\\\"action\\\":\\\"press\\\",\\\"buttons\\\":[\\\"A\\\"],\\\"settle\\\":0}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    ScriptedLlm llm;
    llm.replies = {press_call, text_reply("Collected the daily reward.")};
    CHECK(llm.start());

    FakeBackend be;
    vfs::mkdirs("/apc/sd/switch/OpenCodeNX");
    ocnxd::Server cs(be, vfs::real("/apc/sd/switch/OpenCodeNX"), vfs::real("/apc/sd"));
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123456789abcdef";
    cfg.port = 0;
    std::string err;
    CHECK(cs.listen(cfg, err));
    std::thread cth([&] { cs.serve(); });

    vfs::mkdirs("/apc/pc");
    vfs::write_file("/apc/pc/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\","
                        " \"console\": {\"url\": \"127.0.0.1:" + std::to_string(cs.port()) + "\", \"token\": \"" + cfg.token + "\"},"
                        " \"permission\": {\"console\": \"allow\"}}");
    {
        Engine e;
        e.init("/apc/pc", "/apc");
        e.config().auto_approve = false;
        e.config().auto_compact = false;
        console::Target t;
        CHECK(console::target(e, t, err) && !t.local && t.base == "http://127.0.0.1:" + std::to_string(cs.port()));
        CHECK(e.tools().get("console")->offered(e));
        Automations& au = e.automations();
        au.clock_ticks = false;
        Automation a;
        CHECK(au.create(Json::parse_or(R"({"prompt":"Collect the daily reward in the game","schedule":{"kind":"daily","hour":7,"minute":5}})"),
                        a, &err, now_ms()));
        std::string sid;
        CHECK(au.run_now(a.id, &sid, &err, now_ms()));
        std::string all;
        for (int i = 0; i < 500; i++) {
            SessionInfo si;
            all = e.session_copy(sid, si) ? si.to_json().dump() : "";
            if (!e.busy(sid) && contains(all, "Collected the daily reward.")) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!e.busy(sid));
        CHECK(be.events().size() > 1 && be.events()[1].what == "pad A 0 0 0 0");
        CHECK(contains(all, "Collected the daily reward.") && contains(all, "Done in "));
        // Starting a game from a PC goes through the HOME menu.
        ToolContext ctx;
        ctx.engine = &e;
        ctx.session_id = sid;
        ctx.cwd = "/apc";
        ToolResult r = e.tools().get("console")->execute(Json::parse_or(R"({"action":"launch","id":"0100000000010000"})"), ctx);
        CHECK(r.error && contains(r.output, "HOME"));
        // The sysmodule still answers the user picker the game opens.
        CHECK(contains(r.output, "If it asks who is playing, the sysmodule picks Bo."));
        // Only what is installed is started: the system's own programs made
        // the console close OpenCodeNX for nothing.
        r = e.tools().get("console")->execute(Json::parse_or(R"({"action":"launch","id":"0100000000001000"})"), ctx);
        CHECK(r.error && r.output == "0100000000001000 is part of the console's system, not a game or app. Action apps lists what launch starts.");
        r = e.tools().get("console")->execute(Json::parse_or(R"({"action":"launch","id":"01000000000B0000"})"), ctx);
        CHECK(r.error && contains(r.output, "01000000000B0000 isn't installed on the console."));
        r = e.tools().get("console")->execute(Json::parse_or(R"({"action":"users"})"), ctx);
        CHECK(!r.error && contains(r.output, "1  Bo  (played last)"));
        CHECK(au.remove(a.id));
        e.shutdown();
    }
    cs.stop();
    cth.join();
    vfs::remove_tree("/apc");
}

// The in-game overlay against a pretend console (ocnxd on the fake backend)
// and a real OpenCodeNX server whose agent asks a permission: the server
// tells ocnxd where it is, and the overlay finds it there, shows the prompt
// (as a banner while hidden), answers it, toggles a cheat, lets go of a
// frozen value, plays a macro and starts a session from its keyboard.
// OCNX_OVERLAY_PNG=<dir> saves what it draws.
TEST(overlay_app) {
    using namespace ocnxd;
    auto text_reply = [](const std::string& t) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + t + "\"}}]}\n\n"
               "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    };
    const std::string write_reply =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"w1\",\"type\":\"function\",\"function\":{\"name\":\"write\","
        "\"arguments\":\"{\\\"filePath\\\":\\\"/atmosphere/config/oc_ovl_test.ini\\\",\\\"content\\\":\\\"[a]\\\\n\\\"}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    ScriptedLlm llm;
    llm.replies = {write_reply, text_reply("A is done"), text_reply("Q done")};
    CHECK(llm.start());
    vfs::mkdirs("/ovt/data");
    vfs::mkdirs("/ovt/sd/switch/OpenCodeNX/console/sequences");
    vfs::remove_file("/atmosphere/config/oc_ovl_test.ini");
    vfs::write_file("/ovt/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");

    // ocnxd, and its settings where the app and the overlay read them.
    FakeBackend be;
    ocnxd::Server cs(be, vfs::real("/ovt/sd/switch/OpenCodeNX"), vfs::real("/ovt/sd"));
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123456789abcdef";
    cfg.port = 0;
    std::string err;
    CHECK(cs.listen(cfg, err));
    std::thread cth([&] { cs.serve(); });
    Json conf = Json::object();
    conf["token"] = cfg.token;
    conf["port"] = cs.port();
    conf["enabled"] = true;
    vfs::write_file("/ovt/data/console-control.json", conf.dump());
    vfs::write_file("/ovt/sd/switch/OpenCodeNX/console-control.json", conf.dump());
    std::string ob = "http://127.0.0.1:" + std::to_string(cs.port());
    auto ocx = [&](const std::string& path, const std::string& body) {
        return ovl::http("POST", ob + path, body, cfg.token, 5000);
    };

    // The agent's server, which tells ocnxd where it is.
    Engine e;
    e.init("/ovt/data", "/ovt");
    e.config().auto_approve = false;
    e.config().auto_compact = false;
    e.config().server_pairing = true;   // the overlay signs in with its token
    oc::Server srv(e);
    int port = 0;
    for (int p = 47961; p < 47990 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    Json agents;
    for (int i = 0; i < 100; i++) {
        agents = ovl::http("GET", ob + "/v1/agent", "", cfg.token, 2000).json["agents"];
        if (agents.size() == 1) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(agents.size() == 1 && agents[0]["url"].str() == "http://127.0.0.1:" + std::to_string(port) + "/" &&
          agents[0]["token"].str() == srv.overlay_token());
    CHECK(ovl::http("GET", "http://127.0.0.1:" + std::to_string(port) + "/session", "", "", 2000).status == 401);
    CHECK(ovl::http("GET", "http://127.0.0.1:" + std::to_string(port) + "/session", "", srv.overlay_token(), 2000).ok());

    std::string sid = e.create_session("", "Fix the config");
    CHECK(e.set_session_model(sid, "fake/m"));

    // The overlay, with the fonts the console's system font stands in for.
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovt/sd");
    ovl::App app(env, font);
    uint64_t now = 1000;
    const char* png_dir = getenv("OCNX_OVERLAY_PNG");
    auto step = [&](uint64_t keys = 0, const char* shot = nullptr) {
        ovl::Input in;
        in.down = keys;
        app.tick(in, now);
        app.settle();
        app.tick(ovl::Input(), now);
        app.settle();
        now += 1600;
        app.tick(ovl::Input(), now);
        app.settle();
        if (png_dir && shot) {
            ovl::Canvas c(ovl::kWidth, ovl::kHeight);
            app.draw(c);
            std::string png = c.png();
            if (FILE* f = fopen((std::string(png_dir) + "/" + shot + ".png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        }
        return app.describe();
    };
    std::string d = step(0, "agent");
    CHECK(d.find("home agent\n") == 0 && d.find("New session") != std::string::npos && d.find("Fix the config") != std::string::npos);

    // One screen: the agent's sessions (cheats, frozen values, macros and
    // tasks are the app's and the WebUI's). L and R change nothing.
    CHECK_EQ(step(ovl::K_R), d);
    CHECK_EQ(step(ovl::K_L), d);
    CHECK(d.find("Cheats") == std::string::npos && d.find("Macros") == std::string::npos);

    // The agent asks; hidden, the overlay shows it as a banner.
    PromptInput in;
    in.session_id = sid;
    in.text = "set a";
    CHECK(e.prompt(in));
    for (int i = 0; i < 500 && e.pending_permissions(sid).empty(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(e.pending_permissions(sid).size() == 1);
    app.show(false);
    d = step(0, "banner");
    CHECK(d.find("hidden: OpenCodeNX asks: ") == 0);
    {
        ovl::Canvas c(ovl::kWidth, ovl::kHeight);
        app.draw(c);
        CHECK(c.alpha(0, 0) != 0 && c.alpha(0, 600) == 0);   // a banner at the top, the rest clear
    }
    app.show(true);
    d = step();
    CHECK(d.find("> Allow? ") != std::string::npos);
    d = step(ovl::K_A, "prompt");
    CHECK(d.find("session ") == 0 && d.find("ASK edit: ") != std::string::npos);
    step(ovl::K_A);   // once
    e.wait_idle(sid);
    d = step(0, "session");
    CHECK(d.find("assistant: A is done") != std::string::npos && d.find("ASK") == std::string::npos);
    std::string got;
    CHECK(vfs::read_file("/atmosphere/config/oc_ovl_test.ini", got) && got == "[a]\n");

    // A new session from the keyboard: "g" (in the middle, where it starts),
    // then + sends it.
    d = step(ovl::K_B);
    d = step(ovl::K_Y);
    CHECK(d.find("keyboard new: ") == 0);
    d = step(ovl::K_A, "keyboard");
    CHECK(d.find("keyboard new: g\n") == 0);
    d = step(ovl::K_PLUS);
    for (int i = 0; i < 300 && d.find("Q done") == std::string::npos; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        d = step();
    }
    CHECK(d.find("session ") == 0 && d.find("user: g\n") != std::string::npos && d.find("assistant: Q done") != std::string::npos);

    // On the main screen: − hides the overlay (it keeps running), B closes it.
    step(ovl::K_B);   // back from the session
    CHECK(!app.wants_exit());
    step(ovl::K_MINUS);
    CHECK(!app.wants_exit());
    app.show(true);
    step(ovl::K_B);
    CHECK(app.wants_exit());

    // The server says it's gone when it stops.
    srv.stop();
    CHECK(ovl::http("GET", ob + "/v1/agent", "", cfg.token, 2000).json["agents"].size() == 0);
    // The sysmodule's chat agent: its state, and a start the overlay asks
    // for with A (it stays stopped here: no WebUI port is set).
    CHECK_EQ(ovl::http("GET", ob + "/v1/agent", "", cfg.token, 2000).json["chat"].str(), std::string("stopped"));
    CHECK_EQ(ocx("/v1/agent/start", "{}").json["chat"].str(), std::string("stopped"));
    cs.stop();
    cth.join();
    e.shutdown();
    vfs::remove_file("/atmosphere/config/oc_ovl_test.ini");
    vfs::remove_tree("/ovt");
}

// While the overlay's panel is open it takes the controller from the game;
// the agent's input still goes to the game: the sysmodule says so, the
// overlay lets go of the controller (and only shows what happens), and the
// input waits until it has; input meant for the panel waits for it to take
// the controller back. As the panel hides, nothing waits for it.
TEST(overlay_lets_go_for_the_agent) {
    using namespace ocnxd;
    vfs::mkdirs("/ovth/sd/switch/OpenCodeNX");
    FakeBackend be;
    ocnxd::Server cs(be, vfs::real("/ovth/sd/switch/OpenCodeNX"), vfs::real("/ovth/sd"));
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123456789abcdef";
    cfg.port = 0;
    std::string err;
    CHECK(cs.listen(cfg, err));
    std::thread cth([&] { cs.serve(); });
    Json conf = Json::object();
    conf["token"] = cfg.token;
    conf["port"] = cs.port();
    conf["enabled"] = true;
    vfs::write_file("/ovth/sd/switch/OpenCodeNX/console-control.json", conf.dump());
    std::string ob = "http://127.0.0.1:" + std::to_string(cs.port());
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovth/sd");
    ovl::App app(env, font);
    uint64_t now = 1000;
    auto ticks = [&](int n) {
        for (int i = 0; i < n; i++) {
            app.tick(ovl::Input(), now);
            app.settle();
            now += 100;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    // Input sent on a thread; the overlay ticks meanwhile.
    auto press = [&](bool to_overlay, bool& through_seen) {
        std::atomic<bool> done{false};
        ovl::Reply r;
        std::string body = std::string("{\"steps\":[{\"press\":\"A\",\"ms\":10}]") + (to_overlay ? ",\"overlay\":true}" : "}");
        int64_t t0 = now_ms();
        std::thread th([&] {
            r = ovl::http("POST", ob + "/v1/input", body, cfg.token, 5000);
            done = true;
        });
        through_seen = false;
        for (int i = 0; i < 400 && !done; i++) {
            ticks(1);
            through_seen = through_seen || app.through();
        }
        th.join();
        CHECK(r.ok());
        return now_ms() - t0;
    };
    ticks(3);
    CHECK(!app.through());
    // To the game: the overlay lets go first, and the panel says so.
    bool seen = false;
    int64_t took = press(false, seen);
    CHECK(seen && app.through() && took < 1900);
    CHECK(contains(app.describe(), "THROUGH"));
    ovl::Canvas c(ovl::kWidth, ovl::kHeight);
    app.draw(c);
    // Pressed again at once: no waiting.
    took = press(false, seen);
    CHECK(app.through() && took < 1000);
    // 2 s after the last input, the overlay takes the controller back.
    be.sleep_ms(2500);
    for (int i = 0; i < 100 && app.through(); i++) ticks(1);
    CHECK(!app.through() && !contains(app.describe(), "THROUGH"));
    // Meant for the panel: it holds the controller, nothing waits.
    took = press(true, seen);
    CHECK(!seen && took < 1000);
    // For the game, then for the panel: it takes the controller back first.
    press(false, seen);
    CHECK(app.through());
    press(true, seen);
    CHECK(!app.through());
    // Hidden: told at once, and input doesn't wait for it.
    be.sleep_ms(2500);
    ticks(10);
    app.show(false);
    ticks(3);
    int64_t t0 = now_ms();
    ovl::Reply r = ovl::http("POST", ob + "/v1/input", "{\"steps\":[{\"press\":\"A\",\"ms\":10}]}", cfg.token, 5000);
    CHECK(r.ok() && now_ms() - t0 < 1000);
    app.goodbye();
    cs.stop();
    cth.join();
    vfs::remove_tree("/ovth");
}

// The app's report for help: GET /report.zip with the sign-in, or with the
// key in the link the app's QR code holds (15 minutes); report.txt has the
// app's facts and no console control key.
TEST(server_report) {
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    Server srv(e);
    int port = 0;
    for (int p = 48831; p < 48851 && !port; p++)
        if (srv.start(p, "pw")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    std::string head;
    http_call(port, "GET", "/report.zip", "", "", &st);
    CHECK_EQ(st, 401);
    std::string zip = http_call(port, "GET", "/report.zip", "", "pw", &st, &head);
    CHECK(st == 200 && zip.compare(0, 2, "PK") == 0 && head.find("Content-Disposition: attachment; filename=\"opencodenx-report") != std::string::npos);
    std::string link = srv.report_link();
    size_t k = link.find("report.zip?key=");
    CHECK(k != std::string::npos);
    std::string key = link.substr(k + 15);
    http_call(port, "GET", "/report.zip?key=" + key + "0", "", "", &st);
    CHECK_EQ(st, 403);
    zip = http_call(port, "GET", "/report.zip?key=" + key, "", "", &st);
    CHECK(st == 200 && zip.compare(0, 2, "PK") == 0);
    oc::zip::Reader z;
    std::string t;
    CHECK(z.open("/switch/OpenCodeNX/logs/report.zip") && !z.entries().empty() && z.read(z.entries()[0], t));
    CHECK(t.find("Made by: a phone (the app's QR code), OpenCodeNX ") != std::string::npos);
    CHECK(t.find("Console control (the app's view):") != std::string::npos && t.find("\"token\"") == std::string::npos);
    // The app's menu and a phone at once: one after the other, each whole.
    std::string a, b;
    std::thread other([&] { report::make(e, "the app", &a); });
    report::Result r = report::make(e, "a phone", &b);
    other.join();
    auto whole = [](const std::string& z) {
        return z.size() > 22 && z.compare(0, 4, "PK\x03\x04") == 0 && z.compare(z.size() - 22, 4, "PK\x05\x06") == 0;
    };
    CHECK(r.ok && whole(a) && whole(b) && b.size() == r.size);
    srv.stop();
}

// The report for help: OpenCodeNX's logs, the newest Atmosphère crash and
// fatal reports, and report.txt (put first) naming the sysmodules, mods and
// overlays; no config, keys or chats; the last report and half-written
// files left out; a crash report over 2 MB cut. Pictures are stored, the
// rest deflated, and every entry reads back with its CRC.
TEST(report_zip) {
    vfs::remove_tree("/rpt");
    std::string root = vfs::real("/rpt"), data = root + "/switch/OpenCodeNX";
    vfs::mkdirs("/rpt/switch/OpenCodeNX/logs");
    std::string big;
    for (int i = 0; i < 2000; i++) big += "   12.3  model call " + std::to_string(i) + ": 913 KB sent after 0.1 s, first word after 4.2 s\n";
    vfs::write_file("/rpt/switch/OpenCodeNX/logs/agentd.log", big);
    vfs::write_file("/rpt/switch/OpenCodeNX/logs/sysmodule.log", "    0.2  started, version 1.0.0\n");
    vfs::write_file("/rpt/switch/OpenCodeNX/logs/sysmodule.log.1", "older\n");
    vfs::write_file("/rpt/switch/OpenCodeNX/logs/report.zip", "the last report");
    vfs::write_file("/rpt/switch/OpenCodeNX/logs/report.zip.part", "half");
    vfs::write_file("/rpt/switch/OpenCodeNX/config.json", "{\"api_key\":\"sk-SECRET\"}");
    vfs::write_file("/rpt/switch/OpenCodeNX/auth.json", "{\"anthropic\":\"sk-SECRET\"}");
    vfs::write_file("/rpt/switch/OpenCodeNX/sysmodule/stopped.txt", "System memory ran out\n");
    vfs::mkdirs("/rpt/atmosphere/fatal_errors");
    for (int i = 0; i < 7; i++) {
        std::string p = "/rpt/atmosphere/fatal_errors/report_" + std::to_string(1000 + i) + ".bin";
        vfs::write_file(p, std::string("AFE2") + std::string(100, (char)i));
        utimbuf ut{1766000000 + i * 60, 1766000000 + i * 60};
        utime(vfs::real(p).c_str(), &ut);
    }
    std::string jpg = std::string("\xFF\xD8\xFF\xE0", 4) + std::string(3000, '\x55');
    vfs::write_file("/rpt/atmosphere/crash_reports/01766000000_0100abf008968000.jpg", jpg);
    vfs::write_file("/rpt/atmosphere/crash_reports/01766000000_0100abf008968000.log", std::string(3u << 20, 'c'));
    vfs::write_file("/rpt/atmosphere/contents/420000000000C0DE/exefs.nsp", "x");
    vfs::write_file("/rpt/atmosphere/contents/420000000000C0DE/flags/boot2.flag", "");
    vfs::write_file("/rpt/atmosphere/contents/00FF0000636C6BFF/exefs.nsp", "x");
    vfs::write_file("/rpt/atmosphere/contents/00FF0000636C6BFF/toolbox.json", "{\"name\" : \"sys-clk (mine)\", \"tid\": \"00FF0000636C6BFF\"}");
    vfs::mkdirs("/rpt/atmosphere/contents/0100ABF008968000/romfs");
    vfs::mkdirs("/rpt/atmosphere/contents/not-a-program");
    vfs::write_file("/rpt/switch/.overlays/ovlmenu.ovl", "o");
    vfs::write_file("/rpt/switch/.overlays/opencodenx.ovl", "o");

    oc::report::Options o;
    o.data_dir = data;
    o.sd_root = root;
    o.out = data + "/logs/report.zip";
    o.made_by = "the tests";
    o.info = "Memory: plenty";
    o.now = 1766300000;
    o.name_of = [](const std::string& id) { return id == "0100ABF008968000" ? std::string("Portal 2") : std::string(); };
    oc::report::Result r = oc::report::write(o);
    CHECK(r.ok);
    CHECK(!vfs::exists("/rpt/switch/OpenCodeNX/logs/report.zip.part"));
    oc::zip::Reader z;
    std::string err;
    CHECK(z.open("/rpt/switch/OpenCodeNX/logs/report.zip", &err));
    std::map<std::string, const oc::zip::Entry*> by;
    for (const auto& e : z.entries()) by[e.name] = &e;
    CHECK(!z.entries().empty() && z.entries()[0].name == "report.txt");
    CHECK_EQ(z.entries().size(), r.files.size());
    for (const char* n : {"logs/agentd.log", "logs/sysmodule.log", "logs/sysmodule.log.1", "sysmodule/stopped.txt",
                          "atmosphere/crash_reports/01766000000_0100abf008968000.jpg", "atmosphere/crash_reports/01766000000_0100abf008968000.log"})
        CHECK(by.count(n));
    for (const char* n : {"logs/report.zip", "logs/report.zip.part", "config.json", "auth.json"}) CHECK(!by.count(n));
    int fatal = 0;
    for (const auto& kv : by) fatal += kv.first.rfind("atmosphere/fatal_errors/", 0) == 0;
    CHECK_EQ(fatal, 5);
    CHECK(by.count("atmosphere/fatal_errors/report_1006.bin") && by.count("atmosphere/fatal_errors/report_1002.bin") &&
          !by.count("atmosphere/fatal_errors/report_1001.bin"));
    std::string got;
    CHECK(z.read(*by["logs/agentd.log"], got, &err) && got == big);
    CHECK(by["logs/agentd.log"]->method == 8 && by["logs/agentd.log"]->compressed < big.size() / 4);
    CHECK(z.read(*by["atmosphere/crash_reports/01766000000_0100abf008968000.jpg"], got, &err) && got == jpg);
    CHECK_EQ(by["atmosphere/crash_reports/01766000000_0100abf008968000.jpg"]->method, 0);
    CHECK(z.read(*by["atmosphere/crash_reports/01766000000_0100abf008968000.log"], got, &err) && got.size() == (2u << 20));
    std::string t;
    CHECK(z.read(*by["report.txt"], t, &err));
    for (const char* want : {"Made by: the tests", "Memory: plenty", "420000000000C0DE  OpenCodeNX's sysmodule", "sysmodule, starts at boot",
                             "sys-clk (mine)", "0100ABF008968000  Portal 2", "romfs mod", "opencodenx.ovl, ovlmenu.ovl"} ) {
        if (t.find(want) == std::string::npos) printf("  report.txt lacks: %s\n", want);
        CHECK(t.find(want) != std::string::npos);
    }
    CHECK(t.find("fatal_errors: 7 files (the newest 5 are in the zip)") != std::string::npos);
    CHECK(t.find("(its first 2.0 MB)") != std::string::npos);
    CHECK(t.find("not-a-program") == std::string::npos && t.find("sk-SECRET") == std::string::npos);
    CHECK_EQ(oc::report::download_name(0), std::string("opencodenx-report.zip"));
    CHECK(oc::report::download_name(1766300000).rfind("opencodenx-report-2025", 0) == 0);
    // Made again: the last report isn't inside the new one.
    r = oc::report::write(o);
    CHECK(r.ok && std::find(r.files.begin(), r.files.end(), "logs/report.zip") == r.files.end());
    if (const char* keep = getenv("OCNX_REPORT_OUT")) {   // to look at it with other tools
        std::string bytes;
        vfs::read_file("/rpt/switch/OpenCodeNX/logs/report.zip", bytes);
        if (FILE* f = fopen(keep, "wb")) { fwrite(bytes.data(), 1, bytes.size(), f); fclose(f); }
    }
    vfs::remove_tree("/rpt");
}

// The overlay's own small QR encoder (byte mode, level M, versions 1-10)
// makes the same codes as the app's qrcodegen, module for module, with each
// mask; too long a text makes none.
TEST(overlay_qr_matches_qrcodegen) {
    std::vector<std::string> texts = {"a", "http://192.168.1.50:4096", "http://10.0.0.2:4321", "https://opencode.ai/"};
    for (int len : {17, 30, 45, 63, 85, 107, 123, 153, 181, 200, 213}) texts.push_back(std::string((size_t)len, 'x') + "!");
    int same_auto = 0;
    for (const auto& t : texts) {
        std::vector<uint8_t> bytes(t.begin(), t.end());
        std::vector<qrcodegen::QrSegment> segs = {qrcodegen::QrSegment::makeBytes(bytes)};
        for (int m = -1; m < 8; m++) {
            int n = 0;
            std::vector<uint8_t> mine = ovl::qr_modules(t, n, m);
            if (t.size() > 213) { CHECK(n == 0 && mine.empty()); break; }
            qrcodegen::QrCode q = qrcodegen::QrCode::encodeSegments(segs, qrcodegen::QrCode::Ecc::MEDIUM, 1, 10, m, false);
            bool same = n == q.getSize() && mine.size() == (size_t)n * n;
            for (int y = 0; same && y < n; y++)
                for (int x = 0; same && x < n; x++) same = (mine[(size_t)y * n + x] != 0) == q.getModule(x, y);
            if (m < 0) { same_auto += same; continue; }
            if (!same) printf("  QR differs: %zu bytes, mask %d (size %d vs %d)\n", t.size(), m, n, q.getSize());
            CHECK(same);
        }
    }
    printf("  the same mask picked as qrcodegen for %d of %zu texts\n", same_auto, texts.size());
    int n = 0;
    CHECK(ovl::qr_modules(std::string(214, 'x'), n).empty() && n == 0);
    CHECK(ovl::qr_modules("", n).empty() && n == 0);
}

// The WebUI's address at the top right of the overlay, as in the app: a
// tap on it (or ZR on the home screen) shows it as a QR code; B closes it.
// The menus' languages: every text of romfs/lang.tsv, the choice, and the
// overlay in the language OpenCodeNX left it.
TEST(menu_languages) {
    CHECK_EQ(lang::closest("fr-CA"), "fr");
    CHECK_EQ(lang::closest("zh-Hans"), "zh");
    CHECK_EQ(lang::closest("zh-TW"), "zh");
    CHECK_EQ(lang::closest("ja"), "ja");
    CHECK_EQ(lang::closest("it"), "en");
    CHECK_EQ(lang::closest("frr"), "en");
    CHECK_EQ(lang::closest(""), "en");
    CHECK_EQ(lang::choices().size(), (size_t)7);
    CHECK_EQ(lang::table("en", 'a'), "");
    // Every language has the same texts, with the same blanks to fill.
    auto blanks = [](const std::string& t) {
        std::set<char> out;
        for (size_t i = 0; i + 2 < t.size(); i++)
            if (t[i] == '{' && isdigit((unsigned char)t[i + 1]) && t[i + 2] == '}') out.insert(t[i + 1]);
        return out;
    };
    for (char part : {'a', 'o'}) {
        size_t n = 0;
        for (const auto& c : lang::choices()) {
            if (std::string(c.code) == "en") continue;
            std::vector<std::string> lines = split(lang::table(c.code, part), '\n');
            size_t texts = 0;
            for (const auto& l : lines) {
                size_t tab = l.find('\t');
                if (tab == std::string::npos) continue;
                texts++;
                if (blanks(l.substr(0, tab)) != blanks(l.substr(tab + 1))) CHECK_EQ(l, "other blanks");
            }
            CHECK(texts > 100);
            if (!n) n = texts;
            CHECK_EQ(texts, n);
        }
    }
    lang::apply("fr");
    CHECK_EQ(i18n::language(), "fr");
    CHECK_EQ(std::string(T("Settings")), "Paramètres");
    CHECK_EQ(T("{0} of {1}", {"2", "5"}), "2 sur 5");
    CHECK_EQ(std::string(T("a text nobody translated")), "a text nobody translated");
    lang::apply("en");
    CHECK_EQ(std::string(T("Settings")), "Settings");

    // Kept with the other choices, and left on the SD card for the overlay.
    vfs::remove_tree("/mlang");
    vfs::mkdirs("/mlang/sd/switch/OpenCodeNX");
    std::string data = "/mlang/sd/switch/OpenCodeNX";
    {
        Engine e;
        CHECK(e.init(data, "/"));
        CHECK_EQ(e.config().menu_language, "");
        e.config().menu_language = "de";
        CHECK(e.config().save_state());
        console::share_language(e);
    }
    Engine e;
    CHECK(e.init(data, "/"));
    CHECK_EQ(e.config().menu_language, "de");
    std::string file;
    CHECK(vfs::read_file(data + "/console/language.txt", file));
    CHECK(starts_with(file, "de\n") && contains(file, "\nSend\tSenden\n"));

    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    std::string cjk;   // where there's one, for the pictures
    for (const char* f : {"/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc", "/usr/share/fonts/truetype/fonts-japanese-gothic.ttf"})
        if (FILE* h = cjk.empty() ? fopen(f, "rb") : nullptr) {
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof buf, h)) > 0;) cjk.append(buf, n);
            fclose(h);
        }
    if (!cjk.empty()) font.add((const uint8_t*)cjk.data(), cjk.size());
    ovl::Env env;
    env.sd = vfs::real("/mlang/sd");
    env.sync = true;
    env.timeout_ms = 200;
    ovl::App app(env, font);
    uint64_t now = 1000;
    ovl::Canvas c(ovl::kWidth, ovl::kHeight);
    const char* png_dir = getenv("OCNX_OVERLAY_PNG");
    for (const auto& l : lang::choices()) {
        e.config().menu_language = l.code;
        console::share_language(e);
        app.show(false);
        app.show(true);
        CHECK_EQ(i18n::language(), l.code);
        for (int i = 0; i < 3; i++) app.tick(ovl::Input(), now += 100);
        app.draw(c);
        CHECK(contains(app.describe(), T("Find cheats for this game")) || contains(app.describe(), T("New session")));
        if (png_dir) {
            std::string png = c.png();
            if (FILE* f = fopen((std::string(png_dir) + "/lang-" + l.code + ".png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        }
    }
    lang::apply("en");
    vfs::remove_tree("/mlang");
}

// The overlay shows no WebUI address (the app does): it asks the network
// nothing, so a tap at the top right or ZR on its home screen does nothing.
TEST(overlay_no_webui_address) {
    vfs::mkdirs("/ovwa/sd/switch/OpenCodeNX");
    vfs::write_file("/ovwa/sd/switch/OpenCodeNX/console-control.json",
                    "{\"port\": 1, \"token\": \"t\", \"web\": {\"on\": true, \"port\": 4321}}");
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovwa/sd");
    env.sync = true;
    env.timeout_ms = 300;
    ovl::App app(env, font);
    uint64_t now = 1000;
    ovl::Canvas c(ovl::kWidth, ovl::kHeight);
    auto tick = [&](ovl::Input in) {
        app.tick(in, now);
        app.draw(c);
        now += 100;
    };
    tick(ovl::Input());
    std::string before = app.describe();
    CHECK(!contains(before, "WEBUI") && !contains(before, "4321"));
    ovl::Input tap;
    tap.tap = true;
    tap.tx = ovl::kWidth - 30;
    tap.ty = 26;
    tick(tap);
    ovl::Input zr;
    zr.down = ovl::K_ZR;
    tick(zr);
    std::string after = app.describe();
    CHECK(!contains(after, "WEBUI") && !contains(after, "QR") && !contains(after, "toast:") && app.shown());
    vfs::remove_tree("/ovwa");
}

// What OpenCodeNX takes of the console: the sysmodule's memory and share
// of the processor (and the chat agent's memory) in its status, added to
// the overlay's own at the top of the overlay. And on firmware older than
// 23.0.1, the sysmodule ends at once, the overlay only says so, and the app
// installs none of it.
TEST(ocnxd_usage_and_firmware) {
    using namespace ocnxd;
    vfs::mkdirs("/ocuse/sd/switch/OpenCodeNX");
    FakeBackend be;
    be.use_ram = 3u << 20;
    std::atomic<bool> chat{false};
    be.is_running = [&](uint64_t id) { return id == kChatAgent && chat.load(); };
    be.chat_ram = 9u << 20;
    {
        ocnxd::Server srv(be, vfs::real("/ocuse/sd/switch/OpenCodeNX"), vfs::real("/ocuse/sd"));
        ocnxd::Config cfg;
        cfg.token = "0123456789abcdef0123";
        cfg.port = 0;
        std::string err;
        CHECK(srv.listen(cfg, err));
        int port = srv.port();
        std::thread th([&] { srv.serve(); });
        auto status = [&] {
            int st = 0;
            return Json::parse_or(http_call(port, "GET", "/v1/status", "", cfg.token, &st));
        };
        Json u = status()["usage"];
        CHECK_EQ(u["ram"].integer(), (int64_t)(3u << 20));
        CHECK(!u["cpu"].is_number());        // one sample: no share yet
        CHECK(!u["chat_ram"].is_number());   // no chat agent
        // 200 ms of its threads' time in 1 s, on 4 cores: 5 %.
        be.use_cpu = 200;
        be.sleep_ms(1000);
        chat = true;
        u = status()["usage"];
        CHECK(u["cpu"].number() > 0.049 && u["cpu"].number() < 0.051);
        CHECK_EQ(u["chat_ram"].integer(), (int64_t)(9u << 20));

        // The overlay adds its own: 2 MB, and 100 ms of its time a second.
        Json conf = Json::object();
        conf["token"] = cfg.token;
        conf["port"] = port;
        vfs::write_file("/ocuse/sd/switch/OpenCodeNX/console-control.json", conf.dump());
        std::string ttf;
        CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
        ovl::Font font;
        CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
        uint64_t own_cpu = 0, own_clock = 0;
        ovl::Env env;
        env.sd = vfs::real("/ocuse/sd");
        env.sync = true;
        env.timeout_ms = 2000;
        env.usage = [&](uint64_t& ram, uint64_t& cpu, uint64_t& clock) {
            ram = 2u << 20;
            cpu = own_cpu;
            clock = own_clock;
            return true;
        };
        ovl::App app(env, font);
        ovl::Canvas c(ovl::kWidth, ovl::kHeight);
        uint64_t now = 1000;
        auto tick = [&] {
            app.tick(ovl::Input(), now);
            app.draw(c);
            now += 4100;   // past the next status
        };
        tick();
        // 14 MB in all (2 + 3 + 9); the overlay's share needs two samples.
        CHECK(contains(app.describe(), "USAGE 14.0 MB \xC2\xB7 CPU 5.0%\n"));
        own_cpu = 400;
        own_clock = 1000;   // 400 of 1000 on 4 cores: 10 %
        tick();
        own_cpu = 800;
        own_clock = 2000;
        tick();
        CHECK(contains(app.describe(), "USAGE 14.0 MB \xC2\xB7 CPU 15.0%\n"));
        const char* png_dir = getenv("OCNX_OVERLAY_PNG");
        if (png_dir) {
            std::string png = c.png();
            if (FILE* f = fopen((std::string(png_dir) + "/usage.png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        }
        srv.stop();
        th.join();
    }

    // Firmware 22.1.0: the overlay only says it needs 23.0.1, and B closes it.
    {
        std::string ttf;
        CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
        ovl::Font font;
        CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
        ovl::Env env;
        env.sd = vfs::real("/ocuse/sd");
        env.sync = true;
        env.timeout_ms = 300;
        env.firmware_ok = false;
        ovl::App app(env, font);
        ovl::Canvas c(ovl::kWidth, ovl::kHeight);
        app.tick(ovl::Input(), 1000);
        app.draw(c);
        CHECK_EQ(app.describe(), std::string("FIRMWARE console control needs firmware 23.0.1 or later\n"));
        ovl::Input b;
        b.down = ovl::K_B;
        app.tick(b, 1100);
        CHECK(app.wants_exit());
    }
    // The sysmodule ends, says why, and no longer starts with the console.
    {
        FakeBackend old;
        old.firmware = 220100;
        vfs::mkdirs("/ocuse/sd/atmosphere/contents/420000000000C0DE/flags");
        vfs::write_file("/ocuse/sd/atmosphere/contents/420000000000C0DE/flags/boot2.flag", "");
        ocnxd::Server srv(old, vfs::real("/ocuse/sd/switch/OpenCodeNX"), vfs::real("/ocuse/sd"));
        srv.run(vfs::real("/ocuse/sd/switch/OpenCodeNX/console-control.json"));   // returns at once
        std::string why;
        CHECK(vfs::read_file("/ocuse/sd/switch/OpenCodeNX/sysmodule/disabled.txt", why) && contains(why, "firmware 23.0.1"));
        CHECK(!vfs::is_file("/ocuse/sd/atmosphere/contents/420000000000C0DE/flags/boot2.flag"));
    }
    // The chat agent saves on its main loop (saver_tick) instead of a
    // thread of its own: a new chat reaches the SD card that way.
    {
        vfs::mkdirs("/ocuse/agent");
        Engine e;
        e.set_inline_saver(true);
        e.init("/ocuse/agent", "/ocuse");
        std::string sid = e.create_session("", "Saved on the main loop");
        bool saved = false;
        for (int i = 0; i < 40 && !saved; i++) {
            e.saver_tick();
            saved = vfs::is_file("/ocuse/agent/sessions/" + sid + ".json");
            if (!saved) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(saved);
        e.shutdown();
    }
    // The app: Console control says so, and turning it on is refused.
    {
        setenv("OCNX_TEST_FIRMWARE", "22.1.0", 1);
        vfs::mkdirs("/ocuse/data");
        Engine e;
        e.init("/ocuse/data", "/ocuse");
        Json st = console::state(e);
        CHECK(!st["firmware_ok"].boolean(true));
        CHECK(contains(st["problem"].str(), "needs firmware 23.0.1 or later (this console has 22.1.0)"));
        std::string err;
        CHECK(!console::enable(e, false, err) && contains(err, "23.0.1"));
        unsetenv("OCNX_TEST_FIRMWARE");
        CHECK(console::state(e)["firmware_ok"].boolean(false));
        e.shutdown();
    }
    vfs::remove_tree("/ocuse");
}

// An OpenCodeNX that holds its port and answers nothing: the overlay says
// it's paused (started from the album), offers to close it (A twice), and
// the sysmodule ends its process. The chat agent isn't called paused, and
// isn't offered to be closed.
TEST(overlay_paused_agent) {
    using namespace ocnxd;
    vfs::mkdirs("/ovpa/sd/switch/OpenCodeNX");
    std::string root = vfs::real("/ovpa/sd");
    std::string conf = root + "/switch/OpenCodeNX/console-control.json";
    auto free_port = [](int from) {
        for (int p = from; p < from + 40; p++) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bool ok = bind(fd, (sockaddr*)&a, sizeof a) == 0;
            close(fd);
            if (ok) return p;
        }
        return 0;
    };
    int api = free_port(48411), paused_port = free_port(48461);
    const std::string key = "abcdefabcdefabcdef78";
    vfs::write_file("/ovpa/sd/switch/OpenCodeNX/console-control.json",
                    "{\"token\": \"" + key + "\", \"port\": " + std::to_string(api) + "}");
    FakeBackend be;
    ocnxd::Server srv(be, root + "/switch/OpenCodeNX", root);
    std::thread th([&] { srv.run(conf); });
    int st = 0;
    for (int i = 0; i < 100 && st != 200; i++) {
        st = 0;
        http_call(api, "GET", "/v1/status", "", key, &st);
        if (st != 200) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(st, 200);
    int paused = socket(AF_INET, SOCK_STREAM, 0);
    {
        int one = 1;
        setsockopt(paused, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)paused_port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(paused, (sockaddr*)&a, sizeof a) == 0 && listen(paused, 16) == 0);
    }
    auto say = [&](const std::string& kind, int pid) {
        Json b = Json::object();
        b["url"] = "http://127.0.0.1:" + std::to_string(paused_port) + "/";
        b["token"] = "tok";
        b["name"] = "Nintendo Switch";
        b["kind"] = kind;
        b["pid"] = pid;
        if (kind == "app") b["pauses"] = true;
        http_call(api, "POST", "/v1/agent", b.dump(), key, &st);
        CHECK_EQ(st, 200);
    };
    say("app", 4343);

    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = root;
    env.ocnxd = "http://127.0.0.1:" + std::to_string(api);
    env.ocnxd_token = key;
    env.sync = true;
    env.timeout_ms = 400;
    ovl::App app(env, font);
    uint64_t now = 1000;
    auto step = [&](uint64_t keys = 0) {
        ovl::Input in;
        in.down = keys;
        app.tick(in, now);
        now += 1600;
        app.tick(ovl::Input(), now);
        return app.describe();
    };
    std::string d = step();
    d = step();
    CHECK(contains(d, "The sessions didn't load | OpenCodeNX is paused: started from the album, it stops behind the HOME menu"));
    CHECK(contains(d, "Close OpenCodeNX | "));
    // Unanswered, the list is asked again after a while, not at every poll.
    // New session, then Close OpenCodeNX: the error between them isn't one
    // to pick.
    d = step(ovl::K_DOWN);
    CHECK(contains(d, "> Close OpenCodeNX"));
    d = step(ovl::K_A);
    CHECK(contains(d, "toast: A again closes OpenCodeNX"));
    CHECK(be.stopped_pids.empty());
    ovl::Input a;
    a.down = ovl::K_A;
    app.set_timeout_ms(4000);   // the sysmodule checks for 1.5 s that it still doesn't answer
    app.tick(a, now);           // within the 4 s
    app.set_timeout_ms(400);
    d = app.describe();
    CHECK(be.stopped_pids.size() == 1 && be.stopped_pids[0] == 4343);
    CHECK(contains(d, "toast: Closed OpenCodeNX"));
    CHECK(!contains(d, "Close OpenCodeNX |"));
    // The chat agent there instead: not paused, and not closed from here.
    say("chat", 5151);
    now += 20000;
    d = step();
    d = step();
    CHECK(contains(d, "The sessions didn't load | The chat agent "));
    CHECK(!contains(d, "paused") && !contains(d, "Close OpenCodeNX"));
    close(paused);
    srv.stop();
    th.join();
    vfs::remove_tree("/ovpa");
}

// The overlay reads the app's sessions straight from the SD card when no
// agent answers: the list from sessions.index (newest first, no subagents),
// and a session's last messages from <id>.json and its log, read in pieces
// so a long session or a huge tool output fits the overlay's memory.
TEST(overlay_disk) {
    const std::string vdir = "/ovdk/sd/switch/OpenCodeNX/sessions";
    vfs::mkdirs(vdir);
    std::string dir = vfs::real(vdir);
    vfs::write_file(vdir + "/sessions.index",
                    "{\"v\":1,\"sessions\":{"
                    "\"ses_a\":{\"id\":\"ses_a\",\"title\":\"Fix the config\",\"agent\":\"build\",\"created\":1,\"updated\":300,\"messages\":44},"
                    "\"ses_b\":{\"id\":\"ses_b\",\"title\":\"Older one\",\"created\":1,\"updated\":100,\"messages\":2},"
                    "\"ses_sub\":{\"id\":\"ses_sub\",\"title\":\"A subagent\",\"parentID\":\"ses_a\",\"created\":1,\"updated\":500}}}");
    std::string err = "x";
    Json list = ovl::disk_sessions(dir, 15, &err);
    CHECK(err.empty());
    CHECK_EQ(list.size(), (size_t)2);
    CHECK(list[0]["id"].str() == "ses_a" && list[0]["title"].str() == "Fix the config" && list[1]["id"].str() == "ses_b");
    CHECK_EQ(list[0]["time"]["updated"].integer(), (int64_t)300);
    CHECK_EQ(ovl::disk_sessions(dir, 1).size(), (size_t)1);

    // A long session: 40 messages, a huge tool output, a hidden one, an error.
    auto msg = [](int i, const std::string& role, const std::string& text) {
        Json m = Json::object();
        m["id"] = "msg_" + std::string(i < 10 ? "0" : "") + std::to_string(i);
        m["role"] = role;
        m["time"] = Json::object().set("created", (double)i).set("completed", (double)i);
        Json parts = Json::array();
        parts.push_back(Json::object().set("id", "prt_" + std::to_string(i)).set("type", "text").set("text", text));
        m["parts"] = parts;
        return m;
    };
    Json ses = Json::object();
    ses["id"] = "ses_a";
    ses["title"] = "Fix the config";
    ses["logGen"] = (double)1734567890123.0;
    ses["todos"] = Json::array();
    ses["todos"].push_back(Json::object().set("content", "a todo"));
    Json msgs = Json::array();
    for (int i = 0; i < 40; i++) msgs.push_back(msg(i, i % 2 ? "assistant" : "user", "message " + std::to_string(i)));
    {
        Json m = msg(40, "assistant", "I read it");
        Json tool = Json::object();
        tool["type"] = "tool";
        tool["tool"] = "read";
        tool["callID"] = "c1";
        tool["state"] = Json::object().set("status", "completed").set("title", "ini.txt").set("output", std::string(300000, 'z') + " \xE2\x9C\x93 end");
        m["parts"].push_back(tool);
        msgs.push_back(m);
    }
    {
        Json m = msg(41, "user", "OpenCodeNX's own note");
        m["synthetic"] = true;
        msgs.push_back(m);
    }
    {
        Json m = msg(42, "assistant", "half an answer \xC3\xA9\\u00e9 \"quoted\"");
        m["error"] = "The provider stopped answering";
        msgs.push_back(m);
    }
    {
        Json m = msg(43, "assistant", std::string(5000, 'w') + " last words");
        m["time"] = Json::object().set("created", 43.0);
        msgs.push_back(m);
    }
    ses["messages"] = msgs;
    ses["approvals"] = Json::object().set("x", Json::array());
    ses["approvals"]["x"].push_back(Json::object().set("id", "not_a_message"));
    vfs::write_file(vdir + "/ses_a.json", ses.dump());
    std::string title;
    Json b = ovl::disk_brief(dir, "ses_a", 5, &title, &err);
    CHECK(err.empty() && title == "Fix the config");
    CHECK_EQ(b.size(), (size_t)5);
    // msg_41 is hidden, so the last five are 38, 39, 40, 42, 43.
    CHECK(b[0]["id"].str() == "msg_38" && b[0]["role"].str() == "user" && b[0]["text"].str() == "message 38");
    CHECK(b[2]["id"].str() == "msg_40" && b[2]["text"].str() == "I read it");
    CHECK(b[2]["tools"].size() == 1 && b[2]["tools"][0]["title"].str() == "ini.txt" && b[2]["tools"][0]["status"].str() == "completed");
    CHECK(b[3]["text"].str() == "half an answer \xC3\xA9\\u00e9 \"quoted\"" && b[3]["error"].str() == "The provider stopped answering");
    CHECK(b[4]["done"].boolean(true) == false && b[3]["done"].boolean(false));
    // A long text: its end, after "…".
    std::string last = b[4]["text"].str();
    CHECK(last.size() <= 1503 && last.rfind("\xE2\x80\xA6", 0) == 0 && last.find(" last words") == last.size() - 11);

    // The log: a change to a shown message, a new one, a new title; lines
    // from another generation, a change to an old message and a last line
    // cut short are left out.
    auto line = [](const char* gen, const Json& m, bool session = false) {
        return std::string("{\"g\":") + gen + (session ? ",\"s\":" : ",\"m\":") + m.dump() + "}\n";
    };
    std::string log = line("1734567890123", msg(43, "assistant", "the whole answer")) +
                      line("1734567890123", msg(44, "user", "and now?")) +
                      line("1734567890000", msg(45, "assistant", "another generation")) +
                      line("1734567890123", msg(3, "user", "an old one changed")) +
                      line("1734567890123", Json::object().set("id", "ses_a").set("title", "Fix the config file"), true) +
                      "{\"g\":1734567890123,\"m\":{\"id\":\"msg_46\",\"role\":\"user\",\"parts\":[{\"type\":\"text\",\"text\":\"cut sh";
    vfs::write_file(vdir + "/ses_a.log", log);
    b = ovl::disk_brief(dir, "ses_a", 5, &title, &err);
    CHECK(err.empty() && title == "Fix the config file");
    CHECK_EQ(b.size(), (size_t)5);
    CHECK(b[3]["id"].str() == "msg_43" && b[3]["text"].str() == "the whole answer" && b[3]["done"].boolean(false));
    CHECK(b[4]["id"].str() == "msg_44" && b[4]["text"].str() == "and now?");
    std::string all = b.dump();
    CHECK(!contains(all, "another generation") && !contains(all, "an old one changed") && !contains(all, "cut sh") &&
          !contains(all, "not_a_message") && !contains(all, "zzzz"));
    // Without a logGen the log isn't the file's.
    ses["logGen"] = Json();
    vfs::write_file(vdir + "/ses_a.json", ses.dump());
    b = ovl::disk_brief(dir, "ses_a", 5, &title);
    CHECK(title == "Fix the config" && b[4]["id"].str() == "msg_43" && b[4]["text"].str() != "the whole answer");
    // The stamp changes with the files; names that aren't ids aren't read.
    std::string st = ovl::disk_stamp(dir, "ses_a");
    vfs::write_file(vdir + "/ses_a.log", log + "\n");
    CHECK(ovl::disk_stamp(dir, "ses_a") != st);
    CHECK(ovl::disk_brief(dir, "../sessions/ses_a", 5, nullptr, &err).is_null() && !err.empty());
    CHECK(ovl::disk_brief(dir, "ses_none", 5, nullptr, &err).is_null() && !err.empty());
    vfs::remove_file(vdir + "/sessions.index");
    CHECK(ovl::disk_sessions(dir, 15, &err).size() == 0 && !err.empty());
    vfs::write_file(vdir + "/sessions.index", "{\"v\":1,\"sessions\":{\"ses_a\":{\"id\":\"ses_a\",\"title\":\"Fix the config\",\"updated\":300}}}");

    // A session heavy with tools (the user's crashed the overlay): 300 tool
    // calls in one message, each with its input, output and metadata, read
    // within 3 MB more of memory, the last 12 tools kept.
    {
        std::string big = "{\"id\":\"ses_big\",\"title\":\"Heavy\",\"messages\":[";
        std::string meta = "[";
        for (int i = 0; i < 100; i++) meta += std::string(i ? "," : "") + "{\"a\":" + std::to_string(i) + ",\"b\":\"xx\"}";
        meta += "]";
        for (int i = 0; i < 30; i++) {
            big += std::string(i ? "," : "") + "{\"id\":\"msg_" + std::to_string(100 + i) + "\",\"role\":\"" + (i % 2 ? "assistant" : "user") +
                   "\",\"time\":{\"created\":1,\"completed\":2},\"parts\":[{\"type\":\"text\",\"text\":\"step " + std::to_string(i) + "\"}";
            if (i == 11)
                for (int t = 0; t < 300; t++)
                    big += ",{\"type\":\"tool\",\"tool\":\"read\",\"callID\":\"c" + std::to_string(t) + "\",\"state\":{\"status\":\"completed\",\"title\":\"file" +
                           std::to_string(t) + ".txt\",\"input\":{\"filePath\":\"/a\",\"content\":\"" + std::string(2000, 'i') + "\"},\"output\":\"" +
                           std::string(4000, 'o') + "\",\"metadata\":{\"items\":" + meta + "}}}";
            big += "]}";
        }
        big += "]}";
        vfs::write_file(vdir + "/ses_big.json", big);
        fflush(nullptr);
        pid_t pid = fork();
        if (pid == 0) {
            long kb = 0;
            if (FILE* f = fopen("/proc/self/status", "r")) {
                char line[256];
                while (fgets(line, sizeof line, f))
                    if (strncmp(line, "VmData:", 7) == 0) kb = atol(line + 7);
                fclose(f);
            }
            struct rlimit rl;
            rl.rlim_cur = rl.rlim_max = (rlim_t)(kb + 3072) * 1024;
            setrlimit(RLIMIT_DATA, &rl);
            try {
                Json hb = ovl::disk_brief(dir, "ses_big", 30);
                bool ok = hb.size() == 30 && hb[11]["tools"].size() == 12 && hb[11]["tools"][11]["title"].str() == "file299.txt" &&
                          hb[11]["text"].str() == "step 11" && hb[29]["text"].str() == "step 29";
                _exit(ok ? 0 : 2);
            } catch (...) {
                _exit(3);
            }
        }
        int status = 0;
        waitpid(pid, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status)) printf("heavy session: status %d\n", status);
        vfs::remove_file(vdir + "/ses_big.json");
    }

    // The overlay with no agent and the sysmodule not running: the list
    // and the session from the SD card, and a message that waits.
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovdk/sd");
    env.ocnxd = "http://127.0.0.1:9";
    env.ocnxd_token = "abcdefabcdefabcdef78";
    env.sync = true;
    env.timeout_ms = 300;
    ovl::App app(env, font);
    uint64_t now = 1000;
    const char* png_dir = getenv("OCNX_OVERLAY_PNG");
    auto step = [&](uint64_t keys = 0, const char* shot = nullptr) {
        ovl::Input in;
        in.down = keys;
        app.tick(in, now);
        now += 1600;
        app.tick(ovl::Input(), now);
        if (png_dir && shot) {
            ovl::Canvas c(ovl::kWidth, ovl::kHeight);
            app.draw(c);
            std::string png = c.png();
            if (FILE* f = fopen((std::string(png_dir) + "/" + shot + ".png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        }
        return app.describe();
    };
    std::string d = step();
    d = step(0, "disk-list");
    if (!contains(d, "Fix the config | ")) printf("%s", d.c_str());
    CHECK(contains(d, "> New session | "));
    CHECK(contains(d, "Fix the config | "));
    step(ovl::K_DOWN);
    d = step(ovl::K_A, "disk-session");
    CHECK(d.find("session Fix the config\n") == 0);
    CHECK(contains(d, "assistant: the whole answer") || contains(d, "assistant: \xE2\x80\xA6"));
    CHECK(contains(d, "assistant: I read it [ini.txt completed]"));
    vfs::remove_tree("/ovdk");
}

// A small HTTP server: each request to handle(), which can also reset
// the connection (as a process that ends, or a paused one, does).
struct OvlSrv {
    int fd = -1, port = 0;
    std::atomic<bool> quit{false};
    std::thread th;
    std::mutex mu;
    std::function<std::string(const std::string&, const std::string&, const std::string&, bool&)> handle;
    bool start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t al = sizeof a;
        if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || listen(fd, 16) != 0 || getsockname(fd, (sockaddr*)&a, &al) != 0) return false;
        port = ntohs(a.sin_port);
        th = std::thread([this] {
            while (!quit) {
                pollfd p{fd, POLLIN, 0};
                if (poll(&p, 1, 20) <= 0) continue;
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) continue;
                std::string req;
                char buf[4096];
                size_t he = std::string::npos;
                while ((he = req.find("\r\n\r\n")) == std::string::npos) {
                    ssize_t n = recv(c, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, (size_t)n);
                }
                if (he == std::string::npos) { close(c); continue; }
                size_t len = 0, cl = req.find("Content-Length: ");
                if (cl != std::string::npos && cl < he) len = strtoul(req.c_str() + cl + 16, nullptr, 10);
                while (req.size() < he + 4 + len) {
                    ssize_t n = recv(c, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, (size_t)n);
                }
                std::string method = req.substr(0, req.find(' '));
                size_t ps = req.find(' ') + 1;
                std::string path = req.substr(ps, req.find(' ', ps) - ps);
                bool reset = false;
                std::string out;
                {
                    std::lock_guard<std::mutex> g(mu);
                    out = handle(method, path, req.substr(he + 4), reset);
                }
                if (reset) {
                    struct linger l = {1, 0};
                    setsockopt(c, SOL_SOCKET, SO_LINGER, &l, sizeof l);
                } else if (send(c, out.data(), out.size(), 0) < 0) {
                }
                close(c);
            }
        });
        return true;
    }
    ~OvlSrv() {
        quit = true;
        if (th.joinable()) th.join();
        if (fd >= 0) close(fd);
    }
};

// The overlay's chat: a session's messages laid out (cards, tools, a bit
// of Markdown), scrolled with the buttons, the sticks and a finger, and a
// message that doesn't reach the agent kept and sent again once it
// answers, unless it had arrived after all.
TEST(overlay_chat) {
    auto answer = [](int code, const std::string& body) {
        return "HTTP/1.1 " + std::to_string(code) + " X\r\nContent-Length: " + std::to_string(body.size()) +
               "\r\nConnection: close\r\n\r\n" + body;
    };

    // The session: your messages, an answer with tools and Markdown, an
    // error, and enough after them to scroll.
    Json brief = Json::array();
    auto add = [&](const std::string& id, const std::string& role, const std::string& text, Json tools = Json::array(),
                   const char* err = nullptr) {
        Json m = Json::object();
        m["id"] = id;
        m["role"] = role;
        m["text"] = text;
        m["tools"] = tools;
        m["done"] = true;
        if (err) m["error"] = err;
        brief.push_back(m);
    };
    add("m01", "user", "Make the overlay's chat look better, and scroll well.");
    Json tools = Json::array();
    const char* names[] = {"Read overlay/source/ovl_app.cpp", "Read overlay/source/ovl.hpp", "Grep draw_session",
                           "Edit overlay/source/ovl_app.cpp", "Bash make -C overlay", "Edit overlay/source/main.cpp",
                           "Bash ./oc_tests overlay_chat", "Write notes.md"};
    for (int i = 0; i < 8; i++)
        tools.push_back(Json::object().set("title", names[i]).set("status", i == 4 ? "error" : i == 7 ? "running" : "completed"));
    add("m02", "assistant",
        "## The plan\n\nThree things change:\n\n1. Your messages sit in **cards**.\n2. Tools show as rows, the last five.\n"
        "3. Code reads as `code`:\n\n```cpp\nint main() {\n    return 0;\n}\n```\n\n> Scrolling eases, and a finger drags it.\n\n---\n\n"
        "- the d-pad steps, then runs\n- the right stick by how far it's pushed\n  - L and R a page",
        tools);
    add("m03", "user", "And the errors?");
    add("m04", "assistant", "", Json::array(), "The provider answered 429: too many requests. Try again in a minute.");
    for (int i = 5; i < 12; i++)
        add("m" + std::string(i < 10 ? "0" : "") + std::to_string(i), i % 2 ? "user" : "assistant",
            "Message " + std::to_string(i) + ": a paragraph long enough to wrap over a few lines of the panel, so the chat is taller than its room.");

    // The agent: 0 answers; 1 resets everything; 2 takes the prompt, then
    // resets; 3 resets each prompt without taking it (it ends each time).
    std::atomic<int> mode{0};
    std::string kind = "app";
    std::vector<std::string> prompts, closes;
    int attempts = 0;
    OvlSrv agentsrv, ocnxd;
    agentsrv.handle = [&](const std::string& m, const std::string& path, const std::string& body, bool& reset) {
        if (mode == 1) { reset = true; return std::string(); }
        if (m == "GET" && starts_with(path, "/permission")) return answer(200, "[]");
        if (m == "GET" && path == "/question") return answer(200, "[]");
        if (m == "GET" && starts_with(path, "/session?")) return answer(200, "[{\"id\":\"ses_chat\",\"title\":\"Polish the chat\"}]");
        if (m == "GET" && starts_with(path, "/session/ses_chat/brief")) return answer(200, brief.dump());
        if (m == "GET" && path == "/session/ses_chat") return answer(200, "{\"id\":\"ses_chat\",\"title\":\"Polish the chat\",\"busy\":false}");
        if (m == "POST" && path == "/session/ses_chat/prompt_async") {
            Json b;
            Json::parse(body, b);
            if (mode == 3) {
                attempts++;
                reset = true;
                return std::string();
            }
            if (mode == 2) {   // it took it, then ended before answering
                prompts.push_back(b["parts"][0]["text"].str());
                add("m9" + std::to_string(prompts.size()), "user", b["parts"][0]["text"].str());
                reset = true;
                return std::string();
            }
            prompts.push_back(b["parts"][0]["text"].str());
            return answer(204, "");
        }
        return answer(404, "{\"error\":\"no\"}");
    };
    CHECK(agentsrv.start());
    ocnxd.handle = [&](const std::string& m, const std::string& path, const std::string& body, bool&) {
        if (m == "GET" && path == "/v1/agent") {
            Json a = Json::object();
            a["url"] = "http://127.0.0.1:" + std::to_string(agentsrv.port) + "/";
            a["token"] = "tok";
            a["name"] = "Nintendo Switch";
            a["kind"] = kind;
            a["age_s"] = 3;
            a["pid"] = 4343;
            Json list = Json::array();
            list.push_back(a);
            return answer(200, Json::object().set("agents", list).set("chat", kind == "chat" ? "running" : "stopped").dump());
        }
        if (m == "GET" && path == "/v1/status") return answer(200, "{\"build\":\"t\",\"uptime_s\":5}");
        if (m == "POST" && path == "/v1/agent/close") {
            closes.push_back(body);
            return answer(200, "{\"chat\":\"starting\"}");
        }
        return answer(404, "{\"error\":\"no\"}");
    };
    CHECK(ocnxd.start());

    vfs::mkdirs("/ovch/sd/switch/OpenCodeNX");
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovch/sd");
    env.ocnxd = "http://127.0.0.1:" + std::to_string(ocnxd.port);
    env.ocnxd_token = "abcdefabcdefabcdef78";
    env.sync = true;
    env.timeout_ms = 1000;
    ovl::App app(env, font);
    uint64_t now = 1000;
    const char* png_dir = getenv("OCNX_OVERLAY_PNG");
    auto shot = [&](const char* name = nullptr) {
        ovl::Canvas c(ovl::kWidth, ovl::kHeight);
        app.draw(c);
        std::string png = c.png();
        if (png_dir && name)
            if (FILE* f = fopen((std::string(png_dir) + "/" + name + ".png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        return png;
    };
    auto step = [&](uint64_t keys = 0) {
        ovl::Input in;
        in.down = keys;
        app.tick(in, now);
        now += 1600;
        app.tick(ovl::Input(), now);
        return app.describe();
    };
    // Frames as the console runs them, 60 a second.
    auto frames = [&](int n, ovl::Input in = ovl::Input()) {
        for (int i = 0; i < n; i++) {
            app.tick(in, now);
            now += 16;
        }
    };
    auto key = [](uint64_t down, uint64_t held) {
        ovl::Input in;
        in.down = down;
        in.held = held;
        return in;
    };

    step();
    std::string d = step();
    CHECK(contains(d, "Polish the chat | "));
    CHECK(contains(d, "  Model | For new sessions"));   // the agent answers: its model can change
    step(ovl::K_DOWN);
    step(ovl::K_DOWN);
    d = step(ovl::K_A);
    d = step();
    CHECK(d.find("session Polish the chat\n") == 0);
    CHECK(contains(d, "user: Make the overlay's chat look better"));
    std::string newest = shot("chat");

    // The d-pad: a step, then it runs while held; ZR back to the newest.
    frames(1, key(ovl::K_UP, ovl::K_UP));
    frames(30, key(0, ovl::K_UP));
    frames(10);
    std::string up = shot("chat-scrolled");
    CHECK(up != newest);
    frames(1, key(ovl::K_ZR, 0));
    frames(40);
    CHECK(shot() == newest);
    // ZL: the oldest, then a page down with R moves it on.
    frames(1, key(ovl::K_ZL, 0));
    frames(40);
    std::string oldest = shot("chat-oldest");
    CHECK(oldest != newest && oldest != up);
    frames(1, key(ovl::K_R, 0));
    frames(40);
    CHECK(shot() != oldest);
    frames(1, key(ovl::K_ZR, 0));
    frames(40);
    CHECK(shot() == newest);
    // A finger drags it down (towards the older messages) and lets go: it
    // flings on a little, then stops.
    for (int i = 0; i < 12; i++) {
        ovl::Input in;
        in.touching = true;
        in.touch_x = 200;
        in.touch_y = 300 + i * 18;
        frames(1, in);
    }
    frames(1);
    std::string flung = shot();
    frames(20);
    std::string later = shot();
    frames(120);
    CHECK(flung != newest && later != flung && shot() == shot());
    frames(1, key(ovl::K_ZR, 0));
    frames(60);
    CHECK(shot() == newest);
    // The right stick scrolls by how far it's pushed.
    {
        ovl::Input in;
        in.rstick_y = 30000;
        frames(20, in);
        frames(10);
        CHECK(shot() != newest);
        frames(1, key(ovl::K_ZR, 0));
        frames(40);
    }

    // The agent stops answering (OpenCodeNX paused behind the HOME menu,
    // or ended): what you send is kept and shown, and Y closes it.
    mode = 1;
    d = step(ovl::K_A);
    CHECK(d.find("keyboard ask: ") == 0);
    d = step(ovl::K_A);
    CHECK(d.find("keyboard ask: g\n") == 0);
    d = step(ovl::K_PLUS);
    CHECK(d.find("session Polish the chat\n") == 0);
    CHECK(contains(d, "KEPT g ("));
    CHECK(contains(d, "STUCK Y closes OpenCodeNX"));
    shot("chat-kept");
    CHECK(prompts.empty());
    d = step(ovl::K_Y);
    CHECK(contains(d, "toast: Y again closes OpenCodeNX"));
    d = step(ovl::K_Y);
    CHECK(closes.size() == 1 && contains(closes[0], "\"url\""));
    CHECK(contains(d, "toast: Closed OpenCodeNX"));
    // The chat agent answers in its place: the kept message goes, once.
    kind = "chat";
    mode = 0;
    for (int i = 0; i < 4 && prompts.empty(); i++) d = step();
    CHECK(prompts.size() == 1 && prompts[0] == "g");
    d = step();
    CHECK(!contains(d, "KEPT"));
    CHECK(prompts.size() == 1);

    // It took the message and ended before it answered: once the session
    // shows the message, it isn't sent again.
    mode = 2;
    step(ovl::K_A);
    step(ovl::K_A);
    d = step(ovl::K_PLUS);
    CHECK(prompts.size() == 2);
    mode = 0;
    for (int i = 0; i < 4; i++) d = step();
    CHECK(!contains(d, "KEPT"));
    CHECK(prompts.size() == 2);
    CHECK(contains(d, "user: g\n"));

    // An agent that ends each time it gets the message: it's tried three
    // times, then waits for Y.
    mode = 3;
    step(ovl::K_A);
    step(ovl::K_A);
    d = step(ovl::K_PLUS);
    CHECK(contains(d, "KEPT g ("));
    for (int i = 0; i < 10; i++) d = step();
    CHECK_EQ(attempts, 3);
    CHECK(contains(d, "WAITS Y sends it again") && !contains(d, "STUCK"));
    shot("chat-waits");
    mode = 0;
    d = step(ovl::K_Y);
    CHECK(prompts.size() == 3 && prompts[2] == "g");
    CHECK(!contains(d, "KEPT") && !contains(d, "WAITS"));

    vfs::remove_tree("/ovch");
}

// A new session's chat opens with your message at once, whatever the agent
// does: it says what it waits for, and goes when an agent answers. Each new
// session is its own, and the keyboard types as the app's does.
TEST(overlay_new_session) {
    auto answer = [](int code, const std::string& body) {
        return "HTTP/1.1 " + std::to_string(code) + " X\r\nContent-Length: " + std::to_string(body.size()) +
               "\r\nConnection: close\r\n\r\n" + body;
    };
    std::atomic<bool> up{false};       // the chat agent answers
    std::atomic<int> refuse{0};        // it answers prompts with this
    std::string chat = "stopped";
    int starts = 0, created = 0;
    std::map<std::string, Json> briefs;
    std::vector<std::string> prompts;   // "session: text"
    OvlSrv agentsrv, ocnxd;
    agentsrv.handle = [&](const std::string& m, const std::string& path, const std::string& body, bool&) {
        if (m == "GET" && starts_with(path, "/permission")) return answer(200, "[]");
        if (m == "GET" && path == "/question") return answer(200, "[]");
        if (m == "GET" && starts_with(path, "/variant")) return answer(200, "{\"name\":\"Model One\",\"provider\":\"Fake\"}");
        if (m == "GET" && starts_with(path, "/session?")) {
            Json l = Json::array();
            for (const auto& kv : briefs) l.push_back(Json::object().set("id", kv.first).set("title", "Session " + kv.first));
            return answer(200, l.dump());
        }
        if (m == "POST" && path == "/session") {
            std::string id = "ses_" + std::to_string(++created);
            briefs[id] = Json::array();
            return answer(200, "{\"id\":\"" + id + "\"}");
        }
        std::string id = starts_with(path, "/session/") ? path.substr(9, path.find_first_of("/?", 9) - 9) : "";
        if (!briefs.count(id)) return answer(404, "{\"error\":\"no\"}");
        if (m == "GET" && contains(path, "/brief")) return answer(200, briefs[id].dump());
        if (m == "GET") return answer(200, "{\"id\":\"" + id + "\",\"title\":\"Session " + id + "\",\"busy\":false}");
        if (contains(path, "/prompt_async")) {
            if (refuse) return answer(refuse, "{\"error\":\"no provider\"}");
            Json b = Json::parse_or(body);
            prompts.push_back(id + ": " + b["parts"][0]["text"].str());
            briefs[id].push_back(Json::object().set("id", "m" + std::to_string(prompts.size())).set("role", "user")
                                     .set("text", b["parts"][0]["text"].str()).set("tools", Json::array()).set("done", true));
            return answer(204, "");
        }
        return answer(404, "{\"error\":\"no\"}");
    };
    CHECK(agentsrv.start());
    ocnxd.handle = [&](const std::string& m, const std::string& path, const std::string&, bool&) {
        if (m == "GET" && path == "/v1/agent") {
            Json list = Json::array();
            if (up)
                list.push_back(Json::object().set("url", "http://127.0.0.1:" + std::to_string(agentsrv.port) + "/").set("token", "tok")
                                   .set("name", "Nintendo Switch").set("kind", "chat").set("age_s", 3).set("pid", 5));
            return answer(200, Json::object().set("agents", list).set("chat", up ? "running" : chat).dump());
        }
        if (m == "POST" && path == "/v1/agent/start") {
            starts++;
            chat = "starting";
            return answer(200, "{\"chat\":\"starting\"}");
        }
        if (m == "GET" && path == "/v1/status") return answer(200, "{\"build\":\"t\",\"uptime_s\":5}");
        return answer(404, "{\"error\":\"no\"}");
    };
    CHECK(ocnxd.start());

    vfs::mkdirs("/ovns/sd/switch/OpenCodeNX");
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real("/ovns/sd");
    env.ocnxd = "http://127.0.0.1:" + std::to_string(ocnxd.port);
    env.ocnxd_token = "abcdefabcdefabcdef78";
    env.sync = true;
    env.timeout_ms = 1000;
    ovl::App app(env, font);
    uint64_t now = 1000;
    const char* png_dir = getenv("OCNX_OVERLAY_PNG");
    ovl::Canvas canvas(ovl::kWidth, ovl::kHeight);
    auto shot = [&](const char* name = nullptr) {
        app.draw(canvas);
        std::string png = canvas.png();
        if (png_dir && name)
            if (FILE* f = fopen((std::string(png_dir) + "/" + name + ".png").c_str(), "wb")) {
                fwrite(png.data(), 1, png.size(), f);
                fclose(f);
            }
        return png;
    };
    auto frame = [&](const ovl::Input& in, int ms = 16) {
        app.tick(in, now);
        now += (uint64_t)ms;
    };
    auto press = [&](uint64_t down, uint64_t held = 0, int ms = 16) {
        ovl::Input in;
        in.down = down;
        in.held = down | held;
        frame(in, ms);
        return app.describe();
    };
    auto quiet = [&](int ms) {
        for (; ms > 0; ms -= 100) frame(ovl::Input(), 100);
        return app.describe();
    };
    uint32_t serial = 0;
    auto finger = [&](int x, int y, bool fresh) {
        ovl::Input in;
        in.touching = true;
        in.touch_x = x;
        in.touch_y = y;
        in.finger = fresh ? ++serial : serial;
        return in;
    };
    auto type = [&](int x, int y) {   // a quick tap, as main.cpp says it
        frame(finger(x, y, true));
        frame(finger(x, y, false));
        ovl::Input up;
        up.tap = true;
        up.tx = x;
        up.ty = y;
        frame(up);
    };

    std::string d = quiet(300);
    CHECK(contains(d, "STATUS The chat agent starts with your message") && contains(d, "No sessions yet | "));

    // The keyboard opens, and the chat agent starts meanwhile.
    d = press(ovl::K_Y);
    CHECK(starts_with(d, "keyboard new: \n") && contains(d, "SUGGESTS What's on the screen?"));
    CHECK_EQ(starts, 1);
    shot("keyboard-first");
    d = press(ovl::K_ZL);
    CHECK(starts_with(d, "keyboard new: What's on the screen?\n"));
    // B deletes; held, faster, then whole words.
    CHECK(starts_with(press(ovl::K_B), "keyboard new: What's on the screen\n"));
    for (int i = 0; i < 40; i++) press(0, ovl::K_B, 100);
    d = press(0);
    CHECK(starts_with(d, "keyboard new: \n"));

    // A finger: the key it lifts from is typed; the next one can go down
    // before (two thumbs).
    type(116, 486);   // e
    frame(finger(266, 541, true));   // h, then i while h is still down
    ovl::Input two = finger(331, 486, true);
    two.tap = true;
    two.tx = 266;
    two.ty = 541;
    frame(two);
    ovl::Input up_i;
    up_i.tap = true;
    up_i.tx = 331;
    up_i.ty = 486;
    frame(up_i);
    CHECK(starts_with(app.describe(), "keyboard new: ehi\n"));
    // Held, a letter's accents come up, and sliding picks one.
    frame(finger(116, 486, true));
    for (int i = 0; i < 30; i++) frame(finger(116, 486, false));
    d = app.describe();
    CHECK(contains(d, "[e]") && contains(d, "\xC3\xA9"));   // é
    shot("keyboard-accents");
    frame(finger(116 - 42, 486, false));   // the one on its left
    frame(ovl::Input());
    d = app.describe();
    CHECK(starts_with(d, "keyboard new: ehi\xC3\xA9\n") && !contains(d, "[e]"));
    press(ovl::K_B);
    // The controller: X is shift for a letter, A held gives its accents,
    // which left and right pick, L and R move the cursor.
    press(ovl::K_X);
    press(ovl::K_A);
    CHECK(starts_with(press(0), "keyboard new: ehiE\n"));
    press(ovl::K_A);
    for (int i = 0; i < 30; i++) press(0, ovl::K_A);
    CHECK(contains(app.describe(), "[e]"));
    press(ovl::K_RIGHT, ovl::K_A);
    d = press(0);
    CHECK(starts_with(d, "keyboard new: ehiE") && !contains(d, "ehiEe") && d.find('\n') > strlen("keyboard new: ehiE"));
    press(ovl::K_B);
    for (int i = 0; i < 4; i++) press(ovl::K_L), press(0);
    press(ovl::K_Y);   // a space, where the cursor is
    d = press(ovl::K_R);
    CHECK(starts_with(d, "keyboard new:  ehiE\n"));
    // Back and forth, it's still there; + sends it.
    d = press(ovl::K_MINUS);
    CHECK(starts_with(d, "home agent\n"));
    CHECK(starts_with(press(ovl::K_Y), "keyboard new:  ehiE\n"));
    d = press(ovl::K_PLUS);

    // At once: its chat, with the message, and what it waits for.
    CHECK(starts_with(d, "session New session") && contains(d, "SENDING ehiE (Starting the chat agent)"));
    CHECK(prompts.empty());
    shot("draft");
    // Another one meanwhile: each its own session.
    d = press(ovl::K_B);
    CHECK(contains(d, "  ehiE | Starting the chat agent"));
    press(ovl::K_Y);
    press(ovl::K_ZL);
    d = press(ovl::K_PLUS);
    CHECK(starts_with(d, "session New session") && contains(d, "SENDING What's on the screen?") && !contains(d, "ehiE"));
    d = press(ovl::K_B);
    CHECK(contains(d, "ehiE | ") && contains(d, "What's on the screen? | "));
    shot("drafts");
    press(ovl::K_DOWN);
    d = press(ovl::K_A);   // the newest of them
    CHECK(starts_with(d, "session New session") && contains(d, "SENDING What's on the screen?"));

    // The agent answers: both go, once each, and the open one becomes its
    // session.
    up = true;
    d = quiet(3000);
    CHECK_EQ(created, 2);
    CHECK(prompts.size() == 2 && prompts[0] == "ses_1: ehiE" && prompts[1] == "ses_2: What's on the screen?");
    CHECK(starts_with(d, "session Session ses_2") && contains(d, "user: What's on the screen?") && !contains(d, "SENDING"));
    CHECK_EQ(starts, 1);

    // Nothing new: nothing is drawn (the processor is the agent's).
    quiet(4000);
    shot();
    int draws = 0;
    for (int i = 0; i < 300; i++) {
        frame(ovl::Input());
        draws += app.needs_draw();
    }
    CHECK_EQ(draws, 0);
    // An answer: it's drawn.
    {
        std::lock_guard<std::mutex> g(agentsrv.mu);
        briefs["ses_2"].push_back(Json::object().set("id", "a1").set("role", "assistant").set("text", "The HOME menu.")
                                      .set("tools", Json::array()).set("done", true));
    }
    for (int i = 0; i < 200 && !draws; i++) {
        frame(ovl::Input());
        draws += app.needs_draw();
    }
    CHECK(draws == 1 && contains(app.describe(), "assistant: The HOME menu."));
    shot("answered");

    // Turned down: it stays, with why; Y sends it again, X takes it away.
    refuse = 400;
    press(ovl::K_A);
    shot("keyboard-reply");
    press(ovl::K_ZL);
    d = press(ovl::K_PLUS);
    CHECK(contains(d, "KEPT Continue (") && contains(d, "WAITS Y sends it again"));
    shot("refused");
    d = quiet(9000);
    CHECK(prompts.size() == 2 && contains(d, "WAITS"));
    refuse = 0;
    press(ovl::K_Y);
    d = quiet(1500);
    CHECK(prompts.size() == 3 && prompts[2] == "ses_2: Continue" && !contains(d, "KEPT"));
    refuse = 400;
    press(ovl::K_A);
    press(ovl::K_ZL);
    press(ovl::K_PLUS);
    d = press(ovl::K_X);
    CHECK(prompts.size() == 3 && !contains(d, "KEPT") && starts_with(d, "session "));
    vfs::remove_tree("/ovns");
}

// The overlay's HTTP client says how a request failed, stops reading once
// the whole answer is in, and the overlay keeps a log of what failed
// (overlay.log) without its tokens.
TEST(overlay_log) {
    // A server that answers in one of several ways.
    struct Raw {
        int fd = -1, port = 0;
        std::atomic<int> mode{0};   // 0 whole, kept open; 1 nothing; 2 cut short; 3 closes; 4 chunked, kept open; 5 a 500
        std::atomic<bool> quit{false};
        std::mutex mu;
        std::string body = "{\"agents\":[],\"chat\":\"stopped\"}";
        std::vector<int> held;
        std::thread th;
        bool start() {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t al = sizeof a;
            if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || listen(fd, 8) != 0 || getsockname(fd, (sockaddr*)&a, &al) != 0) return false;
            port = ntohs(a.sin_port);
            th = std::thread([this] {
                while (!quit) {
                    pollfd p{fd, POLLIN, 0};
                    if (poll(&p, 1, 50) <= 0) continue;
                    int c = accept(fd, nullptr, nullptr);
                    if (c < 0) continue;
                    std::string req;
                    char buf[4096];
                    while (req.find("\r\n\r\n") == std::string::npos) {
                        ssize_t n = recv(c, buf, sizeof buf, 0);
                        if (n <= 0) break;
                        req.append(buf, (size_t)n);
                    }
                    std::string b;
                    {
                        std::lock_guard<std::mutex> g(mu);
                        b = body;
                    }
                    std::string out;
                    int m = mode;
                    if (m == 0) out = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(b.size()) + "\r\n\r\n" + b;
                    if (m == 2) out = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n0123456789";
                    if (m == 4) out = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\n{\"a\":\r\n2\r\n1}\r\n0\r\n\r\n";
                    if (m == 5) out = "HTTP/1.1 500 Oops\r\nContent-Length: 16\r\n\r\n{\"error\":\"boom\"}";
                    if (!out.empty() && send(c, out.data(), out.size(), 0) < 0) {}
                    if (m == 0 || m == 1 || m == 4) {
                        std::lock_guard<std::mutex> g(mu);
                        held.push_back(c);   // kept open: the client stops by itself
                    } else close(c);
                }
            });
            return true;
        }
        void set_body(const std::string& b) { std::lock_guard<std::mutex> g(mu); body = b; }
        ~Raw() {
            quit = true;
            if (th.joinable()) th.join();
            for (int c : held) close(c);
            if (fd >= 0) close(fd);
        }
    };
    Raw raw;
    CHECK(raw.start());
    std::string base = "http://127.0.0.1:" + std::to_string(raw.port);
    // A port nothing listens on.
    int closed_port = 0;
    {
        int t = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t al = sizeof a;
        bind(t, (sockaddr*)&a, sizeof a);
        getsockname(t, (sockaddr*)&a, &al);
        closed_port = ntohs(a.sin_port);
        close(t);
    }
    std::string nowhere = "http://127.0.0.1:" + std::to_string(closed_port);

    ovl::Reply r = ovl::http("GET", nowhere + "/x", "", "", 2000);
    CHECK(!r.ok() && starts_with(r.error, "nothing answers at 127.0.0.1:") && contains(r.detail, "refused"));
    raw.mode = 0;
    r = ovl::http("GET", base + "/v1/agent", "", "", 3000);
    CHECK(r.ok() && r.json["chat"].str() == "stopped" && r.ms < 1500 && r.bytes == r.body.size());
    raw.mode = 4;
    r = ovl::http("GET", base + "/c", "", "", 3000);
    CHECK(r.ok() && r.body == "{\"a\":1}" && r.json["a"].integer() == 1 && r.ms < 1500);
    raw.mode = 1;
    r = ovl::http("GET", base + "/x", "", "", 300);
    CHECK(!r.ok() && r.error == "no answer in time" && r.detail == "connected and sent the request; nothing came");
    raw.mode = 2;
    r = ovl::http("GET", base + "/x", "", "", 3000);
    CHECK(!r.ok() && r.status == 0 && r.error == "the answer was cut short" && r.detail == "10 of 100 bytes, then it closed");
    raw.mode = 3;
    r = ovl::http("GET", base + "/x", "", "", 3000);
    CHECK(!r.ok() && r.error == "the connection closed without an answer");
    raw.mode = 5;
    r = ovl::http("GET", base + "/x", "", "", 3000);
    CHECK(r.status == 500 && r.error == "boom");

    // The overlay's log.
    vfs::remove_tree("/ovl_log");
    vfs::mkdirs("/ovl_log/sd/switch/OpenCodeNX");
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    const std::string sys_token = "sysmodule-token-0123", agent_token = "agent-token-4567";
    std::string logp = "/ovl_log/sd/switch/OpenCodeNX/logs/overlay.log";
    auto logged = [&] {
        std::string t;
        vfs::read_file(logp, t);
        return t;
    };
    {
        ovl::Env env;
        env.sd = vfs::real("/ovl_log/sd");
        env.ocnxd = base;
        env.ocnxd_token = sys_token;
        env.sync = true;
        ovl::App app(env, font);
        uint64_t now = 1000;
        auto tick = [&] {   // a step long enough for every poll to come again
            app.tick(ovl::Input(), now);
            now += 4100;
        };
        CHECK(contains(logged(), "started, build host; the sysmodule at " + base));
        // The sysmodule closes without answering, three times: logged once.
        raw.mode = 3;
        for (int i = 0; i < 3; i++) tick();
        std::string t = logged();
        CHECK(contains(t, "GET sysmodule /v1/agent: the connection closed without an answer [connected and sent the request; it closed]"));
        CHECK(contains(t, "GET sysmodule /v1/status: the connection closed without an answer"));
        CHECK(contains(t, "the sysmodule isn't answering"));
        size_t lines = std::count(t.begin(), t.end(), '\n');
        tick();
        t = logged();
        CHECK_EQ((size_t)std::count(t.begin(), t.end(), '\n'), lines);   // still failing: nothing new
        // It answers again.
        raw.mode = 0;
        tick();
        t = logged();
        CHECK(contains(t, "GET sysmodule /v1/agent: works again after 4 failures ("));
        CHECK(contains(t, "agents: none (no OpenCodeNX said where it is)"));
        CHECK(contains(t, "the chat without the app: stopped"));
        CHECK(contains(t, "the sysmodule: build ?, up 0 s, on screen: the HOME menu"));
        // An agent that isn't there (the app paused or gone), and an old one left out.
        raw.set_body("{\"agents\":[{\"name\":\"OpenCodeNX\",\"url\":\"" + nowhere + "/\",\"token\":\"" + agent_token +
                     "\",\"age_s\":5},{\"name\":\"PC\",\"url\":\"http://10.0.0.9:4096/\",\"token\":\"x\",\"age_s\":400}],\"chat\":\"off\"}");
        tick();
        t = logged();
        CHECK(contains(t, "agents: OpenCodeNX at " + nowhere + "/, heard 5 s ago; PC at http://10.0.0.9:4096/, left out: last heard 400 s ago"));
        CHECK(contains(t, "the chat without the app: off"));
        CHECK(contains(t, "GET " + nowhere + "/session?limit=15&archived=false: nothing answers at 127.0.0.1:" + std::to_string(closed_port) +
                              " [connecting: refused (nothing listens on that port)]"));
        CHECK(contains(t, "the session list didn't load (it says so): nothing answers at 127.0.0.1:" + std::to_string(closed_port)));
        CHECK(contains(app.describe(), "The sessions didn't load"));
        // The agent's ages change every minute: not a change for the log.
        raw.set_body("{\"agents\":[{\"name\":\"OpenCodeNX\",\"url\":\"" + nowhere + "/\",\"token\":\"" + agent_token +
                     "\",\"age_s\":65},{\"name\":\"PC\",\"url\":\"http://10.0.0.9:4096/\",\"token\":\"x\",\"age_s\":460}],\"chat\":\"off\"}");
        tick();
        CHECK(!contains(logged(), "heard 65 s ago"));
        app.show(false);
        CHECK(contains(logged(), "hidden"));
        // No token goes in the log.
        t = logged();
        CHECK(!contains(t, sys_token) && !contains(t, agent_token));
        // 64 KB at most: then the older part goes to overlay.log.1.
        for (int i = 0; i < 1500; i++) app.log("line " + std::to_string(i) + std::string(40, '.'));
        CHECK(vfs::exists(logp + ".1"));
        CHECK(logged().size() < 64 * 1024);
        app.log("same");
        app.log("same");
        app.log("same");
    }
    std::string t = logged();
    CHECK(contains(t, "  same\n          (2 more times)\n") && contains(t, "closed\n"));
    vfs::remove_tree("/ovl_log");
}

// The overlay picks the model (GET /model/choices: recent, free, each
// connected provider's, a big provider as a row of its own; then PATCH the
// session, or the config for new sessions) and shows the agent's thinking,
// from the agent's /brief and from the SD card alike.
TEST(overlay_models_and_thinking) {
    using namespace ocnxd;
    const std::string root = "/ovmt", data = root + "/data";
    vfs::remove_tree(root);
    vfs::mkdirs(data + "/sessions");
    vfs::mkdirs(root + "/sd/switch/OpenCodeNX");
    vfs::write_file(data + "/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"name\": \"Fake Local\", \"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": "
                    "\"http://127.0.0.1:9/v1\"}, \"models\": {\"m1\": {\"name\": \"Model One\"}, \"m2\": {\"name\": \"Model Two\", "
                    "\"reasoning\": true}}}}, \"model\": \"fake/m1\"}");
    // A session whose answers thought: one done (3 s), one thinking now.
    SessionStore store;
    store.set_dir(data + "/sessions");
    SessionInfo s;
    s.id = "ses_think";
    s.title = "Think";
    s.title_generated = true;
    s.model = "fake/m1";
    s.cwd = root;
    s.log_gen = 3;
    MessageInfo u;
    u.id = "msg_1";
    u.role = "user";
    Part t;
    t.id = "prt_u";
    t.type = "text";
    t.text = "Why is the sky blue?";
    u.parts.push_back(t);
    s.messages.push_back(u);
    MessageInfo a;
    a.id = "msg_2";
    a.role = "assistant";
    a.model = "fake/m1";
    a.created = 1000;
    a.completed = 5000;
    Part r;
    r.id = "prt_r";
    r.type = "reasoning";
    r.text = "Rayleigh scattering.\n\nShorter wavelengths scatter more.";
    r.time_start = 1000;
    r.time_end = 4000;
    a.parts.push_back(r);
    Part at;
    at.id = "prt_t";
    at.type = "text";
    at.text = "Because blue light scatters most.";
    a.parts.push_back(at);
    s.messages.push_back(a);
    MessageInfo u2 = u;
    u2.id = "msg_3";
    u2.parts[0].text = "And sunsets?";
    s.messages.push_back(u2);
    MessageInfo b;
    b.id = "msg_4";
    b.role = "assistant";
    b.model = "fake/m1";
    b.created = now_ms() - 2000;
    Part r2;
    r2.id = "prt_r2";
    r2.type = "reasoning";
    r2.text = "The light goes through more air";
    r2.time_start = now_ms() - 2000;
    b.parts.push_back(r2);
    s.messages.push_back(b);
    CHECK(store.write(s.id, s.to_json(true).dump(), SessionStore::summary(s)));

    // The SD card's reader: the thinking, how long it took, and the one
    // still thinking.
    std::string derr;
    Json db = ovl::disk_brief(vfs::real(data + "/sessions"), "ses_think", 30, nullptr, &derr);
    CHECK(db.size() == 4);
    CHECK(contains(db[1]["thinking"].str(), "Rayleigh") && contains(db[1]["thinking"].str(), "scatter more"));
    CHECK(db[1]["thought_ms"].integer() == 3000 && !db[1].has("thinking_live"));
    CHECK(db[3]["thinking_live"].boolean(false) && contains(db[3]["thinking"].str(), "more air"));
    CHECK(!db[0].has("thinking"));

    // ocnxd, and the agent's server.
    FakeBackend be;
    ocnxd::Server cs(be, vfs::real(root + "/sd/switch/OpenCodeNX"), vfs::real(root + "/sd"));
    ocnxd::Config cfg;
    cfg.token = "0123456789abcdef0123456789abcdef";
    cfg.port = 0;
    std::string err;
    CHECK(cs.listen(cfg, err));
    std::thread cth([&] { cs.serve(); });
    Json conf = Json::object();
    conf["token"] = cfg.token;
    conf["port"] = cs.port();
    conf["enabled"] = true;
    vfs::write_file(data + "/console-control.json", conf.dump());
    vfs::write_file(root + "/sd/switch/OpenCodeNX/console-control.json", conf.dump());
    Engine e;
    e.init(data, root);
    e.config().auto_compact = false;
    e.config().server_pairing = true;
    CHECK(e.config().set_api_key("openrouter", "sk-or-test", &err));
    oc::Server srv(e);
    int port = 0;
    for (int p = 48101; p < 48130 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    std::string base = "http://127.0.0.1:" + std::to_string(port), tok = srv.overlay_token();
    auto get = [&](const std::string& path) { return ovl::http("GET", base + path, "", tok, 5000); };

    // The brief: the thinking, as the SD card's reader has it.
    Json br = get("/session/ses_think/brief?limit=30").json;
    CHECK(br.size() == 4);
    CHECK(contains(br[1]["thinking"].str(), "Rayleigh") && br[1]["thought_ms"].integer() == 3000 && !br[1].has("thinking_live"));
    CHECK(contains(br[3]["thinking"].str(), "more air") && !br[0].has("thinking"));
    // The model's name, for the overlay's header.
    Json v = get("/variant?session=ses_think").json;
    CHECK(v["model"].str() == "fake/m1" && v["name"].str() == "Model One" && v["provider"].str() == "Fake Local");
    // The choices: the free models, the provider set up here (its models
    // in the list), OpenRouter (connected, with too many: a row).
    Json mc = get("/model/choices?session=ses_think").json;
    CHECK(mc["current"].str() == "fake/m1" && mc["name"].str() == "Model One");
    const Json* fake = nullptr;
    const Json* orr = nullptr;
    const Json* freeg = nullptr;
    for (const auto& g : mc["groups"].elements()) {
        if (g["title"].str() == "Fake Local") fake = &g;
        if (g["title"].str() == "OpenRouter") orr = &g;
        if (starts_with(g["title"].str(), "Free \xC2\xB7 ")) freeg = &g;
    }
    CHECK(fake && (*fake)["models"].size() == 2 && (*fake)["models"][0]["ref"].str() == "fake/m1" &&
          (*fake)["models"][1]["name"].str() == "Model Two" && contains((*fake)["models"][1]["detail"].str(), "reasoning"));
    CHECK(orr && (*orr)["id"].str() == "openrouter" && (*orr)["count"].integer() > 12 && !(*orr).has("models"));
    bool all_free = freeg && (*freeg)["models"].size() > 0;
    if (freeg)
        for (const auto& m : (*freeg)["models"].elements()) all_free = all_free && m["free"].boolean(false);
    CHECK(all_free);
    // Favorites come first, and aren't repeated under the recent ones.
    CHECK(mc["groups"][0]["title"].str() != "Favorites");
    e.config().favorite_models = {"fake/m2", "no/such"};
    Json fav = get("/model/choices?session=ses_think").json;
    CHECK(fav["groups"][0]["title"].str() == "Favorites" && fav["groups"][0]["models"].size() == 1 && fav["groups"][0]["models"][0]["ref"].str() == "fake/m2");
    e.config().favorite_models.clear();
    // A provider's models on their own: all of them.
    Json one = get("/model/choices?session=ses_think&provider=openrouter").json;
    bool refs = one["groups"].size() == 1 && orr && (int64_t)one["groups"][0]["models"].size() == (*orr)["count"].integer();
    for (const auto& m : one["groups"][0]["models"].elements()) refs = refs && starts_with(m["ref"].str(), "openrouter/");
    CHECK(refs);
    CHECK(get("/model/choices?session=ses_nope").status == 404);
    CHECK(get("/model/choices?provider=nope").status == 404);

    // The overlay.
    std::string ttf;
    CHECK(zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", ttf));
    ovl::Font font;
    CHECK(font.add((const uint8_t*)ttf.data(), ttf.size()));
    ovl::Env env;
    env.sd = vfs::real(root + "/sd");
    {
        ovl::App app(env, font);
        uint64_t now = 1000;
        const char* png_dir = getenv("OCNX_OVERLAY_PNG");
        auto step = [&](uint64_t keys = 0, const char* shot = nullptr) {
            ovl::Input in;
            in.down = keys;
            app.tick(in, now);
            app.settle();
            app.tick(ovl::Input(), now);
            app.settle();
            now += 1600;
            app.tick(ovl::Input(), now);
            app.settle();
            if (png_dir && shot) {
                ovl::Canvas c(ovl::kWidth, ovl::kHeight);
                app.draw(c);
                std::string png = c.png();
                if (FILE* f = fopen((std::string(png_dir) + "/" + shot + ".png").c_str(), "wb")) {
                    fwrite(png.data(), 1, png.size(), f);
                    fclose(f);
                }
            }
            return app.describe();
        };
        // Down until the line picked starts with `what`.
        auto down_to = [&](const std::string& what) {
            std::string d = app.describe();
            for (int i = 0; i < 80 && !contains(d, "\n> " + what); i++) d = step(ovl::K_DOWN);
            return contains(d, "\n> " + what);
        };
        step();
        std::string d = step(0, "models-home");
        CHECK(contains(d, "  Model: Model One \xC2\xB7 Fake Local | For new sessions"));
        // New sessions' model: the list, then Model Two.
        CHECK(down_to("Model: "));
        d = step(ovl::K_A, "models");
        CHECK(d.find("models Model (new sessions)\n") == 0);
        CHECK(contains(d, "# Fake Local\n") && contains(d, "Model One | ") && contains(d, "[in use]"));
        CHECK(contains(d, "> OpenRouter | ") && contains(d, "# Free \xC2\xB7 "));
        CHECK(contains(d, "\n> Model One | "));   // the one in use is picked to start with
        CHECK(down_to("Model Two"));
        d = step(ovl::K_A);
        CHECK(d.find("home agent\n") == 0 && contains(d, "toast: Model: Model Two (for new sessions)"));
        CHECK_EQ(e.config().model, std::string("fake/m2"));
        d = step();
        CHECK(contains(d, "  Model: Model Two \xC2\xB7 Fake Local | ") || contains(d, "> Model: Model Two \xC2\xB7 Fake Local | "));
        // The session: its model in the header, and its thinking.
        CHECK(down_to("Think | "));
        d = step(ovl::K_A);
        d = step(0, "thinking");
        CHECK(d.find("session Think [Model One \xC2\xB7 Fake Local]\n") == 0);
        CHECK(contains(d, "THOUGHT: Rayleigh scattering.") && contains(d, "more air"));
        // + : the session's model, from OpenRouter's own list; B goes back
        // to the whole list.
        d = step(ovl::K_PLUS);
        CHECK(d.find("models Model (ses_think)\n") == 0);
        CHECK(down_to("> OpenRouter"));
        d = step(ovl::K_A, "models-provider");
        CHECK(d.find("models OpenRouter (ses_think)\n") == 0 && !contains(d, "# "));
        d = step(ovl::K_B);
        CHECK(d.find("models Model (ses_think)\n") == 0 && contains(d, "\n> > OpenRouter"));
        d = step(ovl::K_A);
        CHECK(d.find("models OpenRouter (ses_think)\n") == 0);
        std::string first = d.substr(d.find("\n> ") + 3);
        first = first.substr(0, first.find(" | "));
        d = step(ovl::K_A);
        CHECK(d.find("session Think") == 0 && contains(d, "toast: Model: " + first));
        CHECK(starts_with(e.session_variants("ses_think").model, "openrouter/"));
        d = step();
        CHECK(contains(d.substr(0, d.find('\n')), first + " \xC2\xB7 OpenRouter]"));
        // A provider's whole list fits: no "more".
        CHECK(!contains(d, " more | Pick them"));
    }
    srv.stop();
    cs.stop();
    cth.join();
    e.shutdown();
    vfs::remove_tree(root);
}

// OpenCodeNX Dev Installer (devinstaller/): finding the newest build of main in
// GitHub's artifact list, downloading its zip, unpacking OpenCodeNX.nro from
// it and putting it in the app's place.
namespace {

// An NRO with a NACP whose display version is `version`.
std::string devb_nro(const std::string& version, size_t pad) {
    std::string n(0x1000, '\0');
    memcpy(&n[0x10], "NRO0", 4);
    uint32_t size = 0x1000;
    memcpy(&n[0x18], &size, 4);
    std::string aset(0x38, '\0');
    memcpy(&aset[0], "ASET", 4);
    uint64_t nacp_at = 0x38, nacp_size = 0x4000;
    memcpy(&aset[0x18], &nacp_at, 8);
    memcpy(&aset[0x20], &nacp_size, 8);
    std::string nacp(0x4000, '\0');
    memcpy(&nacp[0x3060], version.data(), std::min<size_t>(version.size(), 0x10));
    n += aset + nacp;
    for (size_t i = 0; i < pad; i++) n += (char)("OpenCodeNX dev installer "[i % 21] ^ (i / 997 % 7));
    return n;
}

void devb_put16(std::string& s, uint16_t v) { s += (char)(v & 0xFF); s += (char)(v >> 8); }
void devb_put32(std::string& s, uint32_t v) { for (int i = 0; i < 4; i++) s += (char)(v >> (8 * i)); }
void devb_put64(std::string& s, uint64_t v) { for (int i = 0; i < 8; i++) s += (char)(v >> (8 * i)); }

struct DevbEntry {
    std::string name, data;
    bool deflate = true, descriptor = true, zip64 = false;
    int crc_off = 0, size_off = 0;   // made wrong on purpose
};

// A zip the way GitHub's artifacts are: deflated, with the CRC and sizes in a
// data descriptor after the data (and, with zip64, in the central record's
// extra field).
std::string devb_zip(const std::vector<DevbEntry>& entries) {
    std::string out, cd;
    for (const DevbEntry& e : entries) {
        std::string packed = e.data;
        if (e.deflate) {
            z_stream z{};
            deflateInit2(&z, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            packed.assign(deflateBound(&z, e.data.size()) + 64, '\0');
            z.next_in = (Bytef*)e.data.data();
            z.avail_in = (uInt)e.data.size();
            z.next_out = (Bytef*)&packed[0];
            z.avail_out = (uInt)packed.size();
            deflate(&z, Z_FINISH);
            packed.resize(z.total_out);
            deflateEnd(&z);
        }
        uint32_t crc = (uint32_t)crc32(0, (const Bytef*)e.data.data(), (uInt)e.data.size()) + e.crc_off;
        uint32_t size = (uint32_t)e.data.size() + e.size_off;
        uint16_t flags = e.descriptor ? 8 : 0, method = e.deflate ? 8 : 0;
        uint32_t at = (uint32_t)out.size();
        devb_put32(out, 0x04034b50);
        devb_put16(out, 20); devb_put16(out, flags); devb_put16(out, method);
        devb_put16(out, 0); devb_put16(out, 0);
        devb_put32(out, e.descriptor ? 0 : crc);
        devb_put32(out, e.descriptor ? 0 : (uint32_t)packed.size());
        devb_put32(out, e.descriptor ? 0 : size);
        devb_put16(out, (uint16_t)e.name.size()); devb_put16(out, 0);
        out += e.name + packed;
        if (e.descriptor) {
            devb_put32(out, 0x08074b50);
            devb_put32(out, crc); devb_put32(out, (uint32_t)packed.size()); devb_put32(out, size);
        }
        std::string extra;
        if (e.zip64) {
            devb_put16(extra, 0x0001); devb_put16(extra, 24);
            devb_put64(extra, size); devb_put64(extra, packed.size()); devb_put64(extra, at);
        }
        devb_put32(cd, 0x02014b50);
        devb_put16(cd, 45); devb_put16(cd, 20); devb_put16(cd, flags); devb_put16(cd, method);
        devb_put16(cd, 0); devb_put16(cd, 0);
        devb_put32(cd, crc);
        devb_put32(cd, e.zip64 ? 0xFFFFFFFF : (uint32_t)packed.size());
        devb_put32(cd, e.zip64 ? 0xFFFFFFFF : size);
        devb_put16(cd, (uint16_t)e.name.size()); devb_put16(cd, (uint16_t)extra.size()); devb_put16(cd, 0);
        devb_put16(cd, 0); devb_put16(cd, 0); devb_put32(cd, 0);
        devb_put32(cd, e.zip64 ? 0xFFFFFFFF : at);
        cd += e.name + extra;
    }
    uint32_t cd_at = (uint32_t)out.size();
    out += cd;
    devb_put32(out, 0x06054b50);
    devb_put16(out, 0); devb_put16(out, 0);
    devb_put16(out, (uint16_t)entries.size()); devb_put16(out, (uint16_t)entries.size());
    devb_put32(out, (uint32_t)cd.size()); devb_put32(out, cd_at);
    devb_put16(out, 0);
    return out;
}

bool devb_write(const std::string& path, const std::string& data) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

std::string devb_read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool devb_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

}  // namespace

TEST(dev_installer_nro) {
    // ---- the newest build of main, from GitHub's artifact list ----
    auto art = [](uint64_t id, const std::string& name, const std::string& made, const std::string& branch,
                  bool expired = false, const std::string& digest = "") {
        Json a = Json::object();
        a["id"] = id;
        a["name"] = name;
        a["size_in_bytes"] = 1000 + id;
        a["expired"] = expired;
        a["created_at"] = made;
        if (!digest.empty()) a["digest"] = digest;
        a["workflow_run"]["id"] = id * 10;
        a["workflow_run"]["head_branch"] = branch;
        a["workflow_run"]["head_sha"] = name.substr(name.size() - 7) + "0000000000000000000000000000000000";
        return a;
    };
    std::string hex64 = "c2df8f0e" + std::string(56, 'a');
    Json list = Json::object();
    list["artifacts"] = Json::array();
    list["artifacts"].push_back(art(1, "OpenCodeNX-dev-1111111", "2026-12-17T10:00:00Z", "main", false, "sha256:" + hex64));
    list["artifacts"].push_back(art(2, "OpenCodeNX-elf-dev-2222222", "2026-12-18T10:00:00Z", "main"));
    list["artifacts"].push_back(art(3, "python-wasi", "2026-12-18T11:00:00Z", "main"));
    list["artifacts"].push_back(art(4, "OpenCodeNX-dev-4444444", "2026-12-18T12:00:00Z", "a-pull-request"));
    list["artifacts"].push_back(art(5, "OpenCodeNX-dev-5555555", "2026-12-18T13:00:00Z", "main", true));
    list["artifacts"].push_back(art(6, "OpenCodeNX-0.2.0", "2026-12-18T14:00:00Z", "0.2.0"));
    list["artifacts"].push_back(art(7, "OpenCodeNX-DevInstaller", "2026-12-18T15:00:00Z", "main"));
    list["artifacts"].push_back(art(8, "OpenCodeNX-dev-88888zz", "2026-12-18T16:00:00Z", "main"));
    list["artifacts"].push_back(art(9, "OpenCodeNX-dev-9e701dc", "2026-12-18T09:00:00Z", "main", false, "sha256:" + hex64));
    devinstaller::Build b;
    std::string err;
    CHECK(devinstaller::newest_build(list, b, err));
    CHECK_EQ(b.artifact, (uint64_t)9);
    CHECK_EQ(b.run, (uint64_t)90);
    CHECK_EQ(b.size, (uint64_t)1009);
    CHECK_EQ(b.name, std::string("OpenCodeNX-dev-9e701dc"));
    CHECK_EQ(b.version, std::string("dev-9e701dc"));
    CHECK_EQ(b.sha256, hex64);
    CHECK(starts_with(b.commit, "9e701dc"));
    list["artifacts"].push_back(art(10, "OpenCodeNX-dev-abcdef0", "2026-12-18T09:30:00Z", "main", false, "md5:00"));
    CHECK(devinstaller::newest_build(list, b, err) && b.artifact == 10 && b.sha256.empty());
    Json none = Json::parse_or("{\"total_count\":0,\"artifacts\":[]}");
    CHECK(!devinstaller::newest_build(none, b, err) && contains(err, "no build of main"));
    CHECK(!devinstaller::newest_build(Json::parse_or("{\"message\":\"Not Found\"}"), b, err));

    // The Dev Installer itself: the newest OpenCodeNX-DevInstaller of main.
    auto self_art = [&](uint64_t id, const std::string& made, const std::string& branch, bool expired, const std::string& sha) {
        Json a = art(id, "OpenCodeNX-DevInstaller", made, branch, expired, "sha256:" + hex64);
        a["workflow_run"]["head_sha"] = sha;
        return a;
    };
    Json selfs = Json::object();
    selfs["artifacts"] = Json::array();
    selfs["artifacts"].push_back(self_art(20, "2026-12-18T10:00:00Z", "main", false, "aaaaaaa" + std::string(33, '0')));
    selfs["artifacts"].push_back(self_art(21, "2026-12-18T12:00:00Z", "a-pull-request", false, "ccccccc" + std::string(33, '0')));
    selfs["artifacts"].push_back(self_art(22, "2026-12-18T13:00:00Z", "main", true, "ddddddd" + std::string(33, '0')));
    selfs["artifacts"].push_back(self_art(23, "2026-12-18T11:00:00Z", "main", false, "bbbbbbb" + std::string(33, '0')));
    selfs["artifacts"].push_back(art(24, "OpenCodeNX-dev-1234567", "2026-12-18T14:00:00Z", "main"));
    devinstaller::Build sb;
    CHECK(devinstaller::newest_self(selfs, sb));
    CHECK(sb.artifact == 23 && sb.version == "dev-bbbbbbb" && sb.name == "OpenCodeNX-DevInstaller" && sb.sha256 == hex64 && sb.size == 1023);
    CHECK(!devinstaller::newest_self(list, sb));   // its one has no commit id
    CHECK(!devinstaller::newest_self(none, sb));

    CHECK_EQ(devinstaller::run_state(Json::parse_or("{\"status\":\"completed\",\"conclusion\":\"success\"}")), std::string("passed"));
    CHECK_EQ(devinstaller::run_state(Json::parse_or("{\"status\":\"completed\",\"conclusion\":\"failure\"}")), std::string("failed"));
    CHECK_EQ(devinstaller::run_state(Json::parse_or("{\"status\":\"in_progress\",\"conclusion\":null}")), std::string("still running"));
    CHECK_EQ(devinstaller::run_state(Json::parse_or("{}")), std::string("unknown"));

    devinstaller::Source src;
    devinstaller::Build b9;
    b9.artifact = 17247236805;
    CHECK_EQ(devinstaller::zip_url(src, b9), std::string("https://nightly.link/miiazertyy/OpenCodeNX/actions/artifacts/17247236805.zip"));
    src.token = "t";
    CHECK_EQ(devinstaller::zip_url(src, b9), std::string("https://api.github.com/repos/miiazertyy/OpenCodeNX/actions/artifacts/17247236805/zip"));

    // ---- unpacking OpenCodeNX.nro from the artifact's zip ----
    vfs::mkdirs("/devb");
    std::string dir = vfs::real("/devb");
    std::string nro = devb_nro("dev-9e701dc", 300000);
    std::string zip = dir + "/a.zip", out = dir + "/OpenCodeNX.nro.devinstaller";
    auto unpack = [&](const std::vector<DevbEntry>& es) {
        devb_write(zip, devb_zip(es));
        err.clear();
        return devinstaller::unpack_nro(zip, out, err);
    };
    DevbEntry e{"OpenCodeNX.nro", nro};
    CHECK(unpack({e}));
    CHECK(devb_read(out) == nro);
    CHECK(devinstaller::is_nro(out));
    CHECK_EQ(devinstaller::nro_version(out), std::string("dev-9e701dc"));
    CHECK(!devb_exists(out + ".part"));
    // Stored, without a descriptor, with zip64 sizes, after another file.
    DevbEntry stored = e, z64 = e, readme{"README.txt", "hello"};
    stored.deflate = false;
    stored.descriptor = false;
    z64.zip64 = true;
    CHECK(unpack({stored}) && devb_read(out) == nro);
    CHECK(unpack({readme, z64}) && devb_read(out) == nro);
    // What goes wrong.
    DevbEntry bad_crc = e, bad_size = e, not_nro{"OpenCodeNX.nro", std::string(70000, 'x')};
    bad_crc.crc_off = 1;
    bad_size.size_off = 5;
    CHECK(!unpack({bad_crc}) && contains(err, "CRC-32"));
    CHECK(!devb_exists(out) || devb_read(out) == nro);
    CHECK(!devb_exists(out + ".part"));
    CHECK(!unpack({bad_size}) && contains(err, "unpacked to"));
    CHECK(!unpack({not_nro}) && contains(err, "no NRO header"));
    CHECK(!devb_exists(out + ".part"));
    CHECK(!unpack({readme}) && err == "the build has no OpenCodeNX.nro in it (it has README.txt)");
    devb_write(zip, nro);
    CHECK(!devinstaller::unpack_nro(zip, out, err) && contains(err, "isn't a zip"));
    std::string cut = devb_zip({e});
    devb_write(zip, cut.substr(0, cut.size() / 2) + cut.substr(cut.size() - 22));
    CHECK(!devinstaller::unpack_nro(zip, out, err));
    CHECK_EQ(devinstaller::nro_version(zip), std::string(""));
    // A real artifact zip from GitHub, when one is given.
    if (const char* real = getenv("OCNX_DEVINSTALLER_ZIP")) {
        CHECK(devinstaller::unpack_nro(real, out, err));
        CHECK(devinstaller::is_nro(out) && starts_with(devinstaller::nro_version(out), "dev-"));
        printf("    %s: OpenCodeNX.nro %s, SHA-256 %s%s\n", real, devinstaller::nro_version(out).c_str(),
               sha256_hex(devb_read(out)).c_str(), err.empty() ? "" : (", " + err).c_str());
    }

    // ---- installing it in the app's place ----
    std::string target = dir + "/OpenCodeNX.nro";
    devb_write(target, "the copy before");
    devb_write(out, nro);
    CHECK(devinstaller::install(out, target, err));
    CHECK(devb_read(target) == nro && !devb_exists(out) && !devb_exists(target + ".old"));
    devb_write(out, "not an nro");
    CHECK(!devinstaller::install(out, target, err) && contains(err, "isn't a Switch app"));
    CHECK(devb_read(target) == nro);
    std::string fresh = dir + "/fresh/OpenCodeNX.nro";
    vfs::mkdirs("/devb/fresh");
    devb_write(out, nro);
    CHECK(devinstaller::install(out, fresh, err) && devb_read(fresh) == nro);

    // ---- GitHub and nightly.link, pretended ----
    http::global_init();
    std::string the_zip = devb_zip({e});
    std::string zip_sha = sha256_hex(the_zip);
    struct Pretend {
        int fd = -1, port = 0;
        std::atomic<bool> quit{false};
        std::mutex mu;
        std::vector<std::string> requests;
        std::function<std::string(const std::string&)> answer;
        std::thread th;
        bool start() {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t al = sizeof a;
            if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || listen(fd, 8) != 0 || getsockname(fd, (sockaddr*)&a, &al) != 0) return false;
            port = ntohs(a.sin_port);
            th = std::thread([this] {
                while (!quit) {
                    pollfd p{fd, POLLIN, 0};
                    if (poll(&p, 1, 50) <= 0) continue;
                    int c = accept(fd, nullptr, nullptr);
                    if (c < 0) continue;
                    std::string req;
                    char buf[4096];
                    while (req.find("\r\n\r\n") == std::string::npos) {
                        ssize_t n = recv(c, buf, sizeof buf, 0);
                        if (n <= 0) break;
                        req.append(buf, (size_t)n);
                    }
                    {
                        std::lock_guard<std::mutex> g(mu);
                        requests.push_back(req);
                    }
                    std::string res = answer(req);
                    for (size_t off = 0; off < res.size();) {
                        ssize_t n = send(c, res.data() + off, res.size() - off, MSG_NOSIGNAL);
                        if (n <= 0) break;
                        off += (size_t)n;
                    }
                    close(c);
                }
            });
            return true;
        }
        std::string last() { std::lock_guard<std::mutex> g(mu); return requests.empty() ? "" : requests.back(); }
        ~Pretend() {
            quit = true;
            if (th.joinable()) th.join();
            if (fd >= 0) close(fd);
        }
    };
    std::atomic<int> mode{0};   // 0 fine; 1 GitHub's rate limit; 2 the zip is gone
    Json listed = Json::object();
    listed["artifacts"] = Json::array();
    listed["artifacts"].push_back(art(77, "OpenCodeNX-dev-9e701dc", "2026-12-18T09:00:00Z", "main", false, "sha256:" + zip_sha));
    listed["artifacts"][0]["size_in_bytes"] = (uint64_t)the_zip.size();
    std::string listed_text = listed.dump();
    // For the fast way: zips served in parts (Range), or whole.
    std::string big_nro = devb_nro("dev-9e701dc", 0);
    for (uint32_t i = 0, x = 1; i < 600000; i++) { x = x * 1103515245u + 12345u; big_nro += (char)(x >> 16); }
    std::string big_zip = devb_zip({DevbEntry{"OpenCodeNX.nro", big_nro}});
    DevbEntry crc_wrong = e;
    crc_wrong.crc_off = 3;
    std::map<std::string, std::string> blobs = {{"/blob/77.zip", the_zip}, {"/blob/big.zip", big_zip},
                                                {"/blob/odd.zip", devb_zip({DevbEntry{"README.txt", "hello"}, e})},
                                                {"/blob/crc.zip", devb_zip({crc_wrong})},
                                                {"/blob/self.zip", devb_zip({DevbEntry{"OpenCodeNX-DevInstaller.nro", devb_nro("dev-bbbbbbb", 90000)}})}};
    std::atomic<bool> ranges{false}, cut_parts{false};
    std::atomic<int> asked{0};
    Pretend gh;
    gh.answer = [&](const std::string& req) -> std::string {
        auto reply = [](const std::string& status, const std::string& body, const std::string& more = "") {
            return "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n" + more + "\r\n" + body;
        };
        std::string line = req.substr(0, req.find("\r\n"));
        if (contains(line, "/repos/") && contains(req, "Authorization: Bearer ghp_bad"))
            return reply("401 Unauthorized", "{\"message\":\"Bad credentials\"}");
        if (contains(line, "/artifacts/77/zip") && contains(req, "Authorization: Bearer github_pat_none"))
            return reply("403 Forbidden", "{\"message\":\"Resource not accessible by personal access token\"}");
        if (mode == 1 && contains(line, "/repos/"))
            return reply("403 Forbidden", "{\"message\":\"API rate limit exceeded for 1.2.3.4.\"}");
        if (mode == 3 && contains(line, "/proxy/"))   // nightly.link down, as on December 25
            return reply("504 Gateway Time-out", "<html><head><title>504 Gateway Time-out</title></head></html>");
        if (contains(line, "GET /repos/miiazertyy/OpenCodeNX/actions/artifacts?"))
            return reply("200 OK", listed_text);
        if (contains(line, "GET /repos/miiazertyy/OpenCodeNX/actions/runs/770 "))
            return reply("200 OK", "{\"status\":\"completed\",\"conclusion\":\"success\"}");
        // GitHub sends the zip on from its storage; nightly.link the same.
        if (contains(line, "GET /repos/miiazertyy/OpenCodeNX/actions/artifacts/77/zip ") ||
            contains(line, "GET /proxy/miiazertyy/OpenCodeNX/actions/artifacts/77.zip "))
            return reply("302 Found", "", "Location: /blob/77.zip\r\n");
        for (const auto& [name, z] : blobs) {
            if (!contains(line, "GET " + name + " ")) continue;
            if (mode == 2) return reply("404 Not Found", "gone");
            size_t rp = req.find("\r\nRange: bytes=");
            if (!ranges || rp == std::string::npos) return reply("200 OK", z);
            char* dash = nullptr;
            uint64_t a = strtoull(req.c_str() + rp + 15, &dash, 10), b = strtoull(dash + 1, nullptr, 10);
            std::string body = z.substr(a, b - a + 1);
            std::string head = "Content-Range: bytes " + std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(z.size()) + "\r\n";
            if (cut_parts && asked++ % 3 == 1)   // half of it, then the connection drops
                return "HTTP/1.1 206 Partial Content\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + head + "\r\n" + body.substr(0, body.size() / 2);
            return reply("206 Partial Content", body, head);
        }
        return reply("404 Not Found", "{\"message\":\"Not Found\"}");
    };
    CHECK(gh.start());
    devinstaller::Source pre;
    pre.api = "http://127.0.0.1:" + std::to_string(gh.port);
    pre.proxy = pre.api + "/proxy";
    Json got;
    CHECK(devinstaller::get_json(pre, "/repos/miiazertyy/OpenCodeNX/actions/artifacts?per_page=100", got, err));
    CHECK(contains(gh.last(), "Accept: application/vnd.github+json") && !contains(gh.last(), "Authorization"));
    CHECK(contains(gh.last(), "User-Agent: OpenCodeNX-DevInstaller/"));
    devinstaller::Build nb;
    CHECK(devinstaller::newest_build(got, nb, err) && nb.artifact == 77 && nb.sha256 == zip_sha);
    Json run;
    CHECK(devinstaller::get_json(pre, "/repos/miiazertyy/OpenCodeNX/actions/runs/770", run, err) && devinstaller::run_state(run) == "passed");
    CHECK(!devinstaller::get_json(pre, "/repos/miiazertyy/OpenCodeNX/nothing", run, err) && err == "GitHub answered 404: Not Found");
    mode = 1;
    CHECK(!devinstaller::get_json(pre, "/repos/miiazertyy/OpenCodeNX/actions/artifacts?per_page=100", got, err));
    CHECK(starts_with(err, "GitHub answered 403: API rate limit exceeded") && contains(err, "within the hour"));
    mode = 0;

    std::string dl = dir + "/dl.zip";
    uint64_t last_done = 0, calls = 0;
    auto progress = [&](uint64_t done, uint64_t) { last_done = done; calls++; return true; };
    CHECK(devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, progress, err));
    CHECK(devb_read(dl) == the_zip && !devb_exists(dl + ".part"));
    CHECK(calls > 0 && last_done == the_zip.size());
    CHECK(contains(gh.last(), "GET /blob/77.zip"));
    CHECK(devinstaller::unpack_nro(dl, out, err) && devb_read(out) == nro);
    // With a token it comes from GitHub's API, signed in.
    pre.token = "ghp_pretend";
    CHECK(devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, progress, err));
    {
        std::lock_guard<std::mutex> g(gh.mu);
        bool signed_in = false;
        for (const auto& r : gh.requests)
            if (contains(r, "/actions/artifacts/77/zip ") && contains(r, "Authorization: Bearer ghp_pretend")) signed_in = true;
        CHECK(signed_in);
    }
    pre.token.clear();
    // A zip that isn't the one GitHub made, the wrong size, gone, stopped.
    std::string other = std::string(64, 'f');
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, other, progress, err) && contains(err, "SHA-256 differs"));
    CHECK(!devb_exists(dl + ".part"));
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size + 10, "", progress, err) && contains(err, "stopped at"));
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size - 10, "", progress, err) && contains(err, "bigger than GitHub said"));
    mode = 2;
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, progress, err));
    CHECK(err == "the download answered 404 (the build may have expired; try again)");
    // ---- a GitHub token ----
    CHECK(starts_with(devinstaller::kTokenUrl, "https://github.com/settings/tokens/new?description=OpenCodeNX"));
    std::string terr;
    std::string good = "ghp_" + std::string(36, 'A');
    CHECK_EQ(devinstaller::clean_token("  \"" + good + "\"\n", terr), good);
    CHECK_EQ(devinstaller::clean_token("Bearer " + good, terr), good);
    CHECK(devinstaller::clean_token("", terr).empty() && terr == "Paste the token first.");
    CHECK(devinstaller::clean_token("ghp_abc", terr).empty() && contains(terr, "too short"));
    CHECK(devinstaller::clean_token("ghp_" + std::string(30, 'a') + "-x", terr).empty() && contains(terr, "letters, digits and _"));
    CHECK(devinstaller::clean_token(std::string(300, 'a'), terr).empty());
    // Checked with GitHub: where the zip is, not the zip.
    size_t before_check = gh.requests.size();
    CHECK(devinstaller::check_token(pre, good, 77, terr));
    {
        std::lock_guard<std::mutex> g(gh.mu);
        CHECK_EQ(gh.requests.size(), before_check + 1);   // the 302, not followed
        CHECK(contains(gh.requests.back(), "/actions/artifacts/77/zip ") && contains(gh.requests.back(), "Bearer " + good));
    }
    CHECK(devinstaller::check_token(pre, good, 0, terr));
    CHECK(!devinstaller::check_token(pre, "ghp_bad" + std::string(33, 'x'), 77, terr));
    CHECK_EQ(terr, std::string("GitHub doesn't take this token (it says \"Bad credentials\"). Copy it again, or make a new one."));
    CHECK(!devinstaller::check_token(pre, "github_pat_none" + std::string(30, 'x'), 77, terr));
    CHECK(starts_with(terr, "GitHub takes the token but doesn't hand over the builds with it") && contains(terr, "classic token"));
    {
        // The page a phone pastes it into.
        devinstaller::TokenPage page;
        std::string perr;
        CHECK(page.start(0, "k3m9p2", perr) && page.running() && page.port() > 0 && page.path() == "/k3m9p2");
        std::vector<std::string> got_tokens;
        std::atomic<bool> stop_page{false};
        std::thread srv([&] {
            while (!stop_page) page.step(20, [&](const std::string& t, std::string& msg) {
                got_tokens.push_back(t);
                if (t != good) { msg = "no"; return false; }
                msg = "Saved.";
                return true;
            });
        });
        std::string base = "http://127.0.0.1:" + std::to_string(page.port());
        auto call = [&](const std::string& method, const std::string& path, const std::string& body = "") {
            http::Request r;
            r.method = method;
            r.url = base + path;
            r.body = body;
            r.timeout_sec = 10;
            if (!body.empty()) r.headers.push_back({"Content-Type", "application/json"});
            return http::perform(r);
        };
        http::Response pr = call("GET", "/k3m9p2");
        CHECK_EQ(pr.status, 200L);
        CHECK(contains(pr.header("Content-Type"), "text/html") && contains(pr.body, "Make a token on GitHub"));
        CHECK(contains(pr.body, std::string("href=\"") + devinstaller::kTokenUrl + "\""));
        CHECK(!contains(pr.body, "TOKEN_URL") && pr.header("Cache-Control") == "no-store");
        CHECK_EQ(call("GET", "/k3m9p2/").status, 200L);
        CHECK_EQ(call("GET", "/").status, 404L);
        CHECK_EQ(call("GET", "/wrong1").status, 404L);
        CHECK_EQ(call("POST", "/wrong1/token", "{\"token\":\"" + good + "\"}").status, 404L);
        http::Response bad = call("POST", "/k3m9p2/token", "{\"token\":\"nope\"}");
        Json bj = Json::parse_or(bad.body);
        CHECK(bad.status == 200 && bj["ok"].boolean(true) == false && bj["message"].str() == "no");
        http::Response odd = call("POST", "/k3m9p2/token", "not json");
        CHECK(Json::parse_or(odd.body)["ok"].boolean(true) == false && contains(Json::parse_or(odd.body)["message"].str(), "send it from the page"));
        http::Response ok = call("POST", "/k3m9p2/token", "{\"token\":\"" + good + "\"}");
        Json oj = Json::parse_or(ok.body);
        CHECK(oj["ok"].boolean(false) && oj["message"].str() == "Saved.");
        stop_page = true;
        srv.join();
        CHECK_EQ(got_tokens.size(), (size_t)2);   // the wrong addresses and the odd body never reach it
        page.stop();
        CHECK(!page.running());
        // The port taken: the next one.
        devinstaller::TokenPage a1, a2;
        CHECK(a1.start(0, "aaaaaa", perr));
        int taken = a1.port();
        CHECK(a2.start(taken, "bbbbbb", perr) && a2.port() > taken && a2.port() < taken + 10);
    }

    // nightly.link down: it says so, and what to do. GitHub with a token still works.
    mode = 3;
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, progress, err));
    CHECK(starts_with(err, "nightly.link answered 504: that free service") && contains(err, "github-token.txt"));
    CHECK(devinstaller::proxy_down(err) && !devb_exists(dl + ".part"));
    CHECK(!devinstaller::proxy_down("the download answered 404 (the build may have expired; try again)"));
    pre.token = "ghp_pretend";
    CHECK(devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, progress, err));
    pre.token.clear();
    {
        // Not there at all: it didn't answer.
        devinstaller::Source gone = pre;
        gone.proxy = "http://127.0.0.1:1/proxy";
        CHECK(!devinstaller::download(gone, devinstaller::zip_url(gone, nb), dl, nb.size, nb.sha256, progress, err));
        CHECK(starts_with(err, "nightly.link didn't answer (") && devinstaller::proxy_down(err));
    }
    mode = 0;
    CHECK(!devinstaller::download(pre, devinstaller::zip_url(pre, nb), dl, nb.size, nb.sha256, [](uint64_t, uint64_t) { return false; }, err) && err == "stopped");
    CHECK(!devb_exists(dl + ".part"));

    // ---- the fast way: in parts over several connections, unpacked as it comes ----
    auto count = [&](size_t from, const std::string& what) {
        std::lock_guard<std::mutex> g(gh.mu);
        int n = 0;
        for (size_t i = from; i < gh.requests.size(); i++) n += contains(gh.requests[i], what);
        return n;
    };
    auto requests = [&] { std::lock_guard<std::mutex> g(gh.mu); return gh.requests.size(); };
    devinstaller::Fetch fo;
    fo.chunk = 65536;
    std::atomic<int> threads{0};
    fo.on_thread = [&](int) { threads++; };
    std::string big_url = pre.api + "/blob/big.zip", big_sha = sha256_hex(big_zip);
    ranges = true;
    size_t r0 = requests();
    last_done = 0;
    CHECK(devinstaller::fetch_nro(pre, big_url, big_zip.size(), big_sha, out, progress, err, fo));
    CHECK(err.empty());
    CHECK(devb_read(out) == big_nro && !devb_exists(out + ".part") && !devb_exists(out + ".zip"));
    CHECK(count(r0, "Range: bytes=") >= 9);
    CHECK_EQ(threads.load(), 4);
    CHECK_EQ(last_done, (uint64_t)big_zip.size());
    // Through nightly.link: asked once, then the rest from where it sent it on.
    fo.chunk = 2048;
    r0 = requests();
    CHECK(devinstaller::fetch_nro(pre, devinstaller::zip_url(pre, nb), nb.size, nb.sha256, out, progress, err, fo) && devb_read(out) == nro);
    CHECK_EQ(count(r0, "GET /proxy/"), 1);
    CHECK(count(r0, "GET /blob/77.zip") >= 2);
    // nightly.link down, the fast way too.
    mode = 3;
    devb_write(out, "the copy before");
    CHECK(!devinstaller::fetch_nro(pre, devinstaller::zip_url(pre, nb), nb.size, nb.sha256, out, progress, err, fo));
    CHECK(starts_with(err, "nightly.link answered 504") && devinstaller::proxy_down(err));
    CHECK(devb_read(out) == "the copy before" && !devb_exists(out + ".part"));
    mode = 0;
    // Parts that break are asked for again from where they stopped.
    fo.chunk = 65536;
    cut_parts = true;
    CHECK(devinstaller::fetch_nro(pre, big_url, big_zip.size(), big_sha, out, progress, err, fo) && devb_read(out) == big_nro);
    cut_parts = false;
    // A server that doesn't take ranges: all of it over one connection.
    ranges = false;
    r0 = requests();
    CHECK(devinstaller::fetch_nro(pre, big_url, big_zip.size(), big_sha, out, progress, err, fo) && devb_read(out) == big_nro);
    CHECK_EQ(count(r0, "GET /blob/big.zip"), 1);
    ranges = true;
    // Another file first: unpacked the usual way. Then what goes wrong, and
    // nothing is left behind.
    std::string odd = blobs["/blob/odd.zip"];
    CHECK(devinstaller::fetch_nro(pre, pre.api + "/blob/odd.zip", odd.size(), sha256_hex(odd), out, progress, err, fo) && devb_read(out) == nro);
    devb_write(out, "the copy before");
    CHECK(!devinstaller::fetch_nro(pre, big_url, big_zip.size(), other, out, progress, err, fo) && contains(err, "SHA-256 differs"));
    CHECK(!devinstaller::fetch_nro(pre, big_url, big_zip.size() + 5, "", out, progress, err, fo) && contains(err, "GitHub said"));
    CHECK(!devinstaller::fetch_nro(pre, pre.api + "/blob/crc.zip", blobs["/blob/crc.zip"].size(), "", out, progress, err, fo) && contains(err, "CRC-32"));
    CHECK(!devinstaller::fetch_nro(pre, pre.api + "/blob/none.zip", 5000, "", out, progress, err, fo));
    CHECK_EQ(err, std::string("the download answered 404 (the build may have expired; try again)"));
    CHECK(!devinstaller::fetch_nro(pre, big_url, big_zip.size(), big_sha, out, [](uint64_t, uint64_t) { return false; }, err, fo) && err == "stopped");
    // The Dev Installer's own zip: its .nro by name.
    std::string self_zip = blobs["/blob/self.zip"], self_out = dir + "/OpenCodeNX-DevInstaller.nro.new";
    CHECK(!devinstaller::fetch_nro(pre, pre.api + "/blob/self.zip", self_zip.size(), "", self_out, progress, err, fo));
    CHECK_EQ(err, std::string("the build has no OpenCodeNX.nro in it (it has OpenCodeNX-DevInstaller.nro)"));
    fo.entry = devinstaller::kSelf;
    CHECK(devinstaller::fetch_nro(pre, pre.api + "/blob/self.zip", self_zip.size(), sha256_hex(self_zip), self_out, progress, err, fo));
    CHECK(devinstaller::nro_version(self_out) == "dev-bbbbbbb" && !devb_exists(self_out + ".part"));
    std::string self_path = dir + "/OpenCodeNX-DevInstaller.nro";
    devb_write(self_path, devb_nro("dev-aaaaaaa", 100));
    CHECK(devinstaller::install(self_out, self_path, err) && devinstaller::nro_version(self_path) == "dev-bbbbbbb");
    fo.entry = devinstaller::kNro;
    ranges = false;
    CHECK(!devinstaller::fetch_nro(pre, big_url, big_zip.size() - 5, "", out, progress, err, fo) && contains(err, "bigger than GitHub said"));
    CHECK(devb_read(out) == "the copy before" && !devb_exists(out + ".part"));
}

// The Dev Installer's screen, in OpenCode's look. OCNX_SCREEN_PNG=<path>
// keeps a picture of it.
TEST(dev_installer_screen) {
    auto font = [](const char* name, std::string& out) {
        std::ifstream f(std::string(OC_SOURCE_DIR) + "/romfs/fonts/" + name, std::ios::binary);
        std::string gz((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return zip::gunzip(gz, out);
    };
    static std::string regular, bold;
    CHECK(font("JetBrainsMono-Regular.ttf.gz", regular) && font("JetBrainsMono-Bold.ttf.gz", bold));
    devinstaller::Fonts fonts;
    CHECK(fonts.regular.add((const uint8_t*)regular.data(), regular.size()) &&
          fonts.bold.add((const uint8_t*)bold.data(), bold.size()));
    img::Surface s(1280, 720);
    auto at = [&](int x, int y) { return img::to_argb(s.pixels()[y * 1280 + x]) & 0xFFFFFF; };
    auto any = [&](uint32_t c) {
        for (int i = 0; i < 1280 * 720; i++)
            if ((img::to_argb(s.pixels()[i]) & 0xFFFFFF) == c) return true;
        return false;
    };
    // The longest run of a colour from x on any row.
    auto run_from = [&](int x, uint32_t c) {
        int best = 0;
        for (int y = 0; y < 720; y++) {
            int n = 0;
            while (x + n < 1280 && at(x + n, y) == c) n++;
            best = std::max(best, n);
        }
        return best;
    };

    devinstaller::View v;
    v.version = "dev-1234567";
    v.status = "Asking GitHub for the newest build of main...";
    v.keys = {{"B", "Leave"}};
    devinstaller::draw(s, fonts, v);
    CHECK(at(5, 5) == 0x0A0A0A);
    CHECK(at((1280 - 49 * 8) / 2 + 41 * 8 + 2, 44 + 10 + 2) == 0xFAB283);   // the "n" of nx
    CHECK(at((1280 - 49 * 8) / 2 + 21 * 8 + 2, 44 + 10 + 2) == 0xEEEEEE);   // the "c" of code
    CHECK(at(5, 700) == 0x141414 && at(5, 664) == 0x3C3C3C);                  // the key bar
    CHECK(!any(0xE06C75) && run_from(180, 0xFAB283) == 0);                    // no error, no panel

    v.build = "dev-bb06336";
    v.checks = "passed";
    v.rows = {{"commit", "bb06336  A tap on a Read, Write or Edit line opens its file on the console"},
              {"made", "2026-12-19 10:42"},
              {"download", "28.7 MB from nightly.link"},
              {"on the SD card", "dev-dd2dde7"}};
    v.task = "OpenCodeNX dev-bb06336";
    v.total = 30000000;
    v.done = 15000000;
    v.rate = 15.2 * 1048576;
    v.status = "Downloading over 4 connections, unpacking as it comes";
    v.notes = {{devinstaller::View::Info, "GitHub gave no SHA-256 for it: the download is checked by its size and CRC-32."},
               {devinstaller::View::Error, "Its checks failed on GitHub. It may not work."}};
    v.keys = {{"A", "Install anyway"}, {"X", "Start the one on the SD card"}, {"B", "Leave"}};
    devinstaller::draw(s, fonts, v);
    CHECK(run_from(180, 0xFAB283) >= 459 && run_from(180, 0xFAB283) <= 461);  // half the bar: 920 / 2
    CHECK(run_from(180 + 461, 0x1E1E1E) >= 455);                              // the rest of its track
    CHECK(any(0x7FD88F) && any(0xE06C75) && any(0x5C9CF5));                   // checks passed, notes
    CHECK(at(181, 200) == 0xFAB283 || at(181, 260) == 0xFAB283);              // the panel's bar
    // A long story keeps the newest notes and stays off the key bar.
    for (int i = 0; i < 40; i++) v.notes.push_back({devinstaller::View::Ok, "note " + std::to_string(i)});
    devinstaller::draw(s, fonts, v);
    CHECK(at(5, 700) == 0x141414 && at(200, 690) != 0x7FD88F);
    if (const char* keep = getenv("OCNX_SCREEN_PNG")) {
        v.notes.resize(2);
        devinstaller::draw(s, fonts, v);
        std::ofstream(keep, std::ios::binary) << img::png_encode(s.image());
    }

    // Asking for a GitHub token: the steps, and the page's QR code on white.
    v.ask.on = true;
    v.ask.url = "http://192.168.1.96:4100/k3m9p2";
    v.ask.mods = ovl::qr_modules(v.ask.url, v.ask.qr);
    CHECK(v.ask.qr >= 21);
    v.status = "Asking for a GitHub token";
    v.keys = {{"A", "Type it"}, {"B", "Not now"}, {"Y", "Don't ask again"}};
    devinstaller::draw(s, fonts, v);
    CHECK(any(0xFFFFFF) && any(0x000000));                                    // the code
    CHECK(!any(0xE06C75) && !any(0x5C9CF5));                                  // no notes, no error yet
    v.ask.result = "GitHub doesn't take this token (it says \"Bad credentials\"). Copy it again, or make a new one.";
    devinstaller::draw(s, fonts, v);
    CHECK(any(0xE06C75));
    if (const char* keep = getenv("OCNX_ASK_PNG")) std::ofstream(keep, std::ios::binary) << img::png_encode(s.image());
    v.ask.result = "GitHub takes it, and it's saved on the console.";
    v.ask.ok = true;
    devinstaller::draw(s, fonts, v);
    CHECK(any(0x7FD88F) && !any(0xE06C75));
    // Without a network address: no code, typing only.
    v.ask = devinstaller::View::Ask();
    v.ask.on = true;
    devinstaller::draw(s, fonts, v);
    CHECK(!any(0xFFFFFF));
    if (const char* keep = getenv("OCNX_ASK2_PNG")) std::ofstream(keep, std::ios::binary) << img::png_encode(s.image());
}

// The icons of homebrew .nro files are JPEGs.
TEST(jpeg_decode) {
    auto pattern = [](int x, int y) {
        return std::array<int, 3>{(x * 10) % 256, (y * 12) % 256, ((x / 8 + y / 8) % 2) ? 128 : 30};
    };
    auto unhex = [](const std::string& h) {
        std::string out;
        for (size_t i = 0; i + 1 < h.size(); i += 2) out += (char)std::stoi(h.substr(i, 2), nullptr, 16);
        return out;
    };
    // Made by Pillow: 24x20, 4:2:0, a restart marker after every MCU.
    std::string j420 = unhex(
        "ffd8ffe000104a46494600010100000100010000ffdb0043000302020302020303030304030304050805050404050a070706080c0a0c0c0b0a0b0b0d"
        "0e12100d0e110e0b0b1016101113141515150c0f171816141812141514ffdb00430103040405040509050509140d0b0d141414141414141414141414"
        "1414141414141414141414141414141414141414141414141414141414141414141414141414ffc00011080014001803012200021101031101ffc400"
        "1f0000010501010101010100000000000000000102030405060708090a0bffc400b5100002010303020403050504040000017d010203000411051221"
        "31410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738393a434445464748494a53545556"
        "5758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6"
        "c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffc4001f0100030101010101010101010000000000000102030405"
        "060708090a0bffc400b51100020102040403040705040400010277000102031104052131061241510761711322328108144291a1b1c109233352f015"
        "6272d10a162434e125f11718191a262728292a35363738393a434445464748494a535455565758595a636465666768696a737475767778797a828384"
        "85868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9ea"
        "f2f3f4f5f6f7f8f9faffdd00040001ffda000c03010002110311003f00f84744f87df77f77fa57af689f0ffeefeebf4af55d13e1ff00ddfddfe95d1e"
        "89f0ff00eefeeff4ae7c7f127faaf7f7bda7b4ff00b76dcbff00815efcde5b1e6f08f177b7e5f7ad63ffd0f0fd13e1f7ddfdd7e9457d6ba27c3ffbbf"
        "bbfd28afce6be1fdff00f79ffc97ff00b63fa972ae35ff00665afe27ffd1e9b44d16d7e5fddd7aee89a2dafcbfbba28afc17229cbfda35fe5ffdb8fe"
        "5de199cfdcd59fffd2fa9b44d16d7e5fddd14515fc0d5a72e7dcfa0caa73fab2d59fffd9");
    img::Image im;
    std::string err;
    CHECK(img::jpeg_decode(j420, im, &err));
    CHECK(im.w == 24 && im.h == 20 && im.px.size() == 480u);
    double sum = 0;
    bool opaque = true;
    for (int y = 0; y < im.h && im.px.size() == 480u; y++)
        for (int x = 0; x < im.w; x++) {
            uint32_t p = im.px[(size_t)y * im.w + x];
            auto want = pattern(x, y);
            for (int k = 0; k < 3; k++) sum += std::abs((int)((p >> (k * 8)) & 255) - want[(size_t)k]);
            opaque = opaque && (p >> 24) == 255;
        }
    double mean = sum / (24 * 20 * 3);
    CHECK(opaque && mean < 9);   // Pillow's own decoding is 4.6 off the pattern
    if (mean >= 9) printf("  mean error %.2f\n", mean);
    // Our own encoder's files (4:4:4) come back.
    img::Image src;
    src.w = 40;
    src.h = 24;
    for (int y = 0; y < src.h; y++)
        for (int x = 0; x < src.w; x++) {
            auto c = pattern(x, y);
            src.px.push_back((uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) | 0xFF000000u);
        }
    img::Image back;
    CHECK(img::jpeg_decode(img::jpeg_encode(src, 95), back, &err) && back.w == 40 && back.h == 24);
    sum = 0;
    for (size_t i = 0; i < back.px.size() && i < src.px.size(); i++)
        for (int k = 0; k < 3; k++) sum += std::abs((int)((back.px[i] >> (k * 8)) & 255) - (int)((src.px[i] >> (k * 8)) & 255));
    CHECK(sum / (40 * 24 * 3) < 4);
    // Not JPEGs, cut short, progressive.
    CHECK(!img::jpeg_decode("not a jpeg", im, &err) && err == "not a JPEG" && im.w == 0);
    CHECK(!img::jpeg_decode(j420.substr(0, 300), im, &err));
    std::string prog = j420;
    size_t sof = prog.find("\xFF\xC0");
    CHECK(sof != std::string::npos);
    if (sof != std::string::npos) prog[sof + 1] = (char)0xC2;
    CHECK(!img::jpeg_decode(prog, im, &err) && err == "progressive JPEG");
    // Smaller, without aliasing: a 4x4 checkerboard averages to grey.
    img::Image cb;
    cb.w = cb.h = 4;
    for (int i = 0; i < 16; i++) cb.px.push_back(((i / 4 + i % 4) % 2) ? 0xFFFFFFFFu : 0xFF000000u);
    img::Image g = img::shrink(cb, 1, 1);
    CHECK(g.w == 1 && (g.px[0] & 255) == 128);
}

TEST(miniapp_runtime) {
    auto read_file_or_empty = [](const std::string& p) {
        std::string s;
        vfs::read_file(p, s);
        return s;
    };
    vfs::mkdirs("/mat/data");
    vfs::remove_tree("/mat/sw");
    vfs::remove_tree("/config/snake");
    const char* png_dir = getenv("OCNX_MINIAPP_PNG");
    auto shot = [&](const miniapp::Runtime& rt, const char* name) {
        if (png_dir) {
            FILE* f = fopen((std::string(png_dir) + "/" + name + ".png").c_str(), "wb");
            std::string png = img::png_encode(rt.screen().image());
            if (f) { fwrite(png.data(), 1, png.size(), f); fclose(f); }
        }
    };
    auto px = [](const miniapp::Runtime& rt, int x, int y) { return img::to_argb(rt.screen().pixels()[(size_t)y * miniapp::kWidth + x]) & 0xFFFFFF; };
    auto fonts = miniapp::make_fonts();
    CHECK(fonts->ui.ok() && fonts->mono.ok());

    // A new app from the template, in Lua: the counter.
    miniapp::Info info;
    std::string err;
    CHECK(miniapp::create("/mat/sw", "Tap Counter", "lua", info, &err));
    CHECK_EQ(info.id, std::string("tap-counter"));
    CHECK(vfs::is_file("/mat/sw/tap-counter/source/main.lua") && info.lang() == "lua");
    CHECK_EQ(info.dir, std::string("/mat/sw/tap-counter/source"));
    CHECK_EQ(info.nro, std::string("/mat/sw/tap-counter/tap-counter.nro"));
    CHECK_EQ(info.storage(), std::string("/config/tap-counter/storage.json"));
    miniapp::Info again;
    CHECK(miniapp::create("/mat/sw", "Tap Counter", "js", again, &err) && again.id == "tap-counter-2" && again.lang() == "js");
    CHECK(miniapp::list("/mat/sw").size() == 2);
    miniapp::Info found;
    CHECK(miniapp::find("/mat/sw", "/", "Tap Counter", found, &err) && found.dir == info.dir);
    CHECK(!miniapp::find("/mat/sw", "/", "nope", found, &err) && err.find("no app called \"nope\"") == 0);
    for (const char* id : {"tap-counter", "tap-counter-2"}) {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", id, i, &err));
        miniapp::Files files;
        CHECK(miniapp::load_files(i.dir, files, &err) && files.size() == 2);
        miniapp::Runtime rt(*fonts);
        CHECK(rt.start(i, files, vfs::join(i.dir, "storage.json"), &err));
        miniapp::Pad pad;
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(rt.ui_text(), std::string("# Tap Counter\nCount: 0\n> [Add one]\n  [Reset]"));
        pad.held = miniapp::B_A;
        rt.frame(pad, 1.0 / 60);   // A on "Add one"
        rt.frame(pad, 1.0 / 60);   // still held: once
        pad.held = 0;
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(rt.ui_text(), std::string("# Tap Counter\nCount: 1\n> [Add one]\n  [Reset]"));
        pad.held = miniapp::B_DOWN;
        rt.frame(pad, 1.0 / 60);
        pad.held = 0;
        rt.frame(pad, 1.0 / 60);
        CHECK(rt.ui_text().find("> [Reset]") != std::string::npos);
        shot(rt, id);
        CHECK(rt.error().empty());
        rt.stop();
        CHECK(Json::parse_or(read_file_or_empty(vfs::join(i.dir, "storage.json")))["count"].integer() == 1);
    }

    // Drawing, input, storage, json, require, images: the same in both languages.
    img::Image dot;
    dot.w = dot.h = 2;
    dot.px = {img::to_pixel(0xFFFF0000), img::to_pixel(0xFF00FF00), img::to_pixel(0xFF0000FF), img::to_pixel(0x00000000)};
    vfs::mkdirs("/mat/sw/paint/source");
    vfs::write_file("/mat/sw/paint/source/dot.png", img::png_encode(dot));
    vfs::write_file("/mat/sw/paint/source/app.json", "{\"name\": \"Paint\", \"main\": \"main.lua\", \"version\": \"0.2\"}");
    vfs::write_file("/mat/sw/paint/source/lib/colors.lua", "return {bg = 0x102030, fg = \"#ff8800\"}\n");
    vfs::write_file("/mat/sw/paint/source/main.lua",
                    "local colors = require('lib.colors')\n"
                    "local x = 100\n"
                    "function init() print('hello', 1 + 1, json.encode({a = {1, 2}})) end\n"
                    "function update(dt) if input.held('right') then x = x + 10 end\n"
                    "  local tx, ty = input.tap() if tx then storage.set('tap', {tx, ty}) end end\n"
                    "function draw()\n"
                    "  gfx.clear(colors.bg)\n"
                    "  gfx.rect(x, 50, 20, 20, colors.fg)\n"
                    "  gfx.circle(200, 400, 30, 0x00ff00)\n"
                    "  gfx.image('dot.png', 700, 100, 20, 20)\n"
                    "  local w, h = gfx.measure('Hi', 24)\n"
                    "  gfx.text(10, 600, 'Hi ' .. w .. 'x' .. h, 24, 0xffffff)\n"
                    "  ui.panel(400, 300, 600)\n"
                    "  local name = ui.input('Name', storage.get('name', ''))\n"
                    "  if name ~= storage.get('name', '') then storage.set('name', name) end\n"
                    "  local mode = ui.choice('Mode', {'easy', 'hard'}, storage.get('mode', 1))\n"
                    "  storage.set('mode', mode)\n"
                    "  ui.slider('Volume', 5, 0, 10, 1)\n"
                    "  ui.toggle('Sound', true)\n"
                    "end\n");
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "paint", i, &err));
        miniapp::Files files;
        CHECK(miniapp::load_files(i.dir, files, &err) && files.count("lib/colors.lua") && files.count("dot.png"));
        miniapp::Runtime rt(*fonts);
        rt.keyboard = [](const std::string& title, const std::string& initial, std::string& out) {
            out = title + ":" + initial + "Ann";
            return true;
        };
        CHECK(rt.start(i, files, "/mat/sw/paint/source/storage.json", &err));
        miniapp::Pad pad;
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(px(rt, 5, 5), 0x102030u);
        CHECK_EQ(px(rt, 105, 55), 0xFF8800u);
        CHECK_EQ(px(rt, 200, 400), 0x00FF00u);
        CHECK_EQ(px(rt, 702, 102), 0xFF0000u);   // the image's top left, scaled
        CHECK_EQ(px(rt, 718, 118), 0x102030u);   // its transparent corner
        pad.held = miniapp::B_RIGHT;
        rt.frame(pad, 1.0 / 60);
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(px(rt, 125, 55), 0xFF8800u);
        pad.held = miniapp::B_A;   // the focused widget: the name
        rt.frame(pad, 1.0 / 60);
        pad.held = 0;
        pad.touching = true;
        pad.tx = 300;
        pad.ty = 300;
        rt.frame(pad, 1.0 / 60);
        pad.touching = false;
        rt.frame(pad, 1.0 / 60);
        std::string ui = rt.ui_text();
        CHECK(ui.find("> Name: \"Name:Ann\"") != std::string::npos);
        CHECK(ui.find("  Mode: easy (1 of 2)") != std::string::npos);
        CHECK(ui.find("  Volume: 5 (0 to 10)") != std::string::npos);
        CHECK(ui.find("  [x] Sound") != std::string::npos);
        pad.held = miniapp::B_DOWN;
        rt.frame(pad, 1.0 / 60);
        pad.held = miniapp::B_DOWN | miniapp::B_RIGHT;
        rt.frame(pad, 1.0 / 60);
        pad.held = 0;
        rt.frame(pad, 1.0 / 60);
        CHECK(rt.ui_text().find("> Mode: hard (2 of 2)") != std::string::npos);
        CHECK_EQ(rt.take_log(), std::string("hello\t2\t{\"a\":[1,2]}\n"));
        shot(rt, "paint");
        CHECK(rt.error().empty());
        rt.stop();
        Json st = Json::parse_or(read_file_or_empty("/mat/sw/paint/source/storage.json"));
        CHECK_EQ(st["name"].str(), std::string("Name:Ann"));
        CHECK(st["mode"].integer() == 2);
        CHECK(st["tap"].dump() == "[300,300]");
    }
    vfs::write_file("/mat/sw/paint/source/app.json", "{\"name\": \"Paint\", \"main\": \"main.js\"}");
    vfs::write_file("/mat/sw/paint/source/lib/colors.js", "module.exports = {bg: 0x102030, fg: '#ff8800'};\n");
    vfs::write_file("/mat/sw/paint/source/main.js",
                    "const colors = require('./lib/colors');\n"
                    "let x = 100;\n"
                    "function init() { console.log('hello', 1 + 1, {a: [1, 2]}); }\n"
                    "function update(dt) { if (input.held('right')) x += 10; }\n"
                    "function draw() {\n"
                    "  gfx.clear(colors.bg);\n"
                    "  gfx.rect(x, 50, 20, 20, colors.fg);\n"
                    "  gfx.image('dot.png', 700, 100, 20, 20);\n"
                    "  const m = gfx.measure('Hi', 24);\n"
                    "  ui.panel(400, 300, 600);\n"
                    "  ui.text('w=' + m.w);\n"
                    "  const mode = ui.choice('Mode', ['easy', 'hard'], storage.get('mode', 0));\n"
                    "  storage.set('mode', mode);\n"
                    "}\n");
    vfs::remove_file("/mat/sw/paint/source/storage.json");
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "/mat/sw/paint/source/main.js", i, &err) && i.lang() == "js");
        miniapp::Files files;
        CHECK(miniapp::load_files(i.dir, files, &err));
        miniapp::Runtime rt(*fonts);
        CHECK(rt.start(i, files, "/mat/sw/paint/source/storage.json", &err));
        miniapp::Pad pad;
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(px(rt, 105, 55), 0xFF8800u);
        CHECK_EQ(px(rt, 702, 102), 0xFF0000u);
        pad.held = miniapp::B_RIGHT;
        rt.frame(pad, 1.0 / 60);
        pad.held = 0;
        rt.frame(pad, 1.0 / 60);
        CHECK_EQ(px(rt, 115, 55), 0xFF8800u);
        CHECK(rt.ui_text().find("> Mode: hard (2 of 2)") != std::string::npos);
        CHECK_EQ(rt.take_log(), std::string("hello 2 {\"a\":[1,2]}\n"));
        CHECK(rt.error().empty());
    }

    // Errors: where they happened, and the screen says so; an endless loop stops.
    vfs::write_file("/mat/sw/paint/source/main.js", "function draw() {\n  gfx.rect(0, 0, 10, 10, 'blue');\n}\n");
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "paint", i, &err));
        miniapp::Files files;
        miniapp::load_files(i.dir, files, &err);
        miniapp::Runtime rt(*fonts);
        CHECK(rt.start(i, files, "", &err));
        rt.frame(miniapp::Pad(), 1.0 / 60);
        CHECK(rt.error().find("TypeError: argument 5: a colour") == 0 && rt.error().find("main.js:2") != std::string::npos);
        shot(rt, "error");
    }
    vfs::write_file("/mat/sw/paint/source/app.json", "{\"name\": \"Paint\", \"main\": \"main.lua\"}");
    vfs::write_file("/mat/sw/paint/source/main.lua", "function update() while true do end end\n");
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "paint", i, &err));
        miniapp::Files files;
        miniapp::load_files(i.dir, files, &err);
        miniapp::Runtime rt(*fonts);
        rt.frame_budget_s = 0.2;
        CHECK(rt.start(i, files, "", &err));
        rt.frame(miniapp::Pad(), 1.0 / 60);
        CHECK(rt.error().find("main.lua:1: the script ran for too long") == 0);
    }
    vfs::write_file("/mat/sw/paint/source/main.lua", "local t = nil\nprint(t.x)\n");
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "paint", i, &err));
        miniapp::Files files;
        miniapp::load_files(i.dir, files, &err);
        miniapp::Runtime rt(*fonts);
        CHECK(!rt.start(i, files, "", &err));
        CHECK(err.find("main.lua:2: attempt to index a nil value (local 't')") == 0);
    }

    // Export: a copy of an .nro with the app's name, icon and files.
    std::string nro(0x100, '\0');
    memcpy(&nro[0x10], "NRO0", 4);
    nro[0x18] = 0x00;
    nro[0x19] = 0x01;   // 0x100 bytes of "code"
    std::string icon = "\xFF\xD8old icon", nacp(0x4000, '\0'), romfs = "ROMFS-BYTES";
    memcpy(&nacp[0], "OpenCodeNX", 10);
    memcpy(&nacp[0x3060], "0.9.0", 5);
    nacp[0x3100] = 7;   // something else of the NACP, kept
    std::string aset = "ASET" + std::string(4, '\0');
    auto le64 = [](std::string& s, uint64_t v) {
        for (int k = 0; k < 8; k++) s += (char)((v >> (k * 8)) & 255);
    };
    le64(aset, 56);
    le64(aset, icon.size());
    le64(aset, 56 + icon.size());
    le64(aset, nacp.size());
    le64(aset, 56 + icon.size() + nacp.size());
    le64(aset, romfs.size());
    nro += aset + icon + nacp + romfs;
    vfs::write_file("/mat/OpenCodeNX.nro", nro);
    {
        miniapp::Info i;
        CHECK(miniapp::find("/mat/sw", "/", "tap-counter", i, &err));
        miniapp::Files files;
        CHECK(miniapp::load_files(i.dir, files, &err));
        CHECK(miniapp::build_nro("/mat/OpenCodeNX.nro", i, files, "/mat/out/tap.nro", &err));
        CHECK(!vfs::exists("/mat/out/tap.nro.part"));
        std::string out = read_file_or_empty("/mat/out/tap.nro");
        CHECK(out.compare(0, 0x100, nro, 0, 0x100) == 0 && out.compare(0x100, 4, "ASET") == 0);
        auto rd64 = [&](size_t at) {
            uint64_t v = 0;
            for (int k = 7; k >= 0; k--) v = (v << 8) | (unsigned char)out[at + k];
            return v;
        };
        uint64_t ioff = rd64(0x108), isz = rd64(0x110), noff = rd64(0x118), roff = rd64(0x128), rsz = rd64(0x130);
        CHECK(out.compare(0x100 + ioff, 2, "\xFF\xD8") == 0 && isz > 1000);
        CHECK(out.compare(0x100 + noff, 12, std::string("Tap Counter\0", 12)) == 0);
        CHECK(out.compare(0x100 + noff + 0x300 * 5, 11, "Tap Counter") == 0);
        CHECK(out.compare(0x100 + noff + 0x200, 11, std::string("OpenCodeNX\0", 11)) == 0);
        CHECK(out.compare(0x100 + noff + 0x3060, 6, std::string("1.0.0\0", 6)) == 0);
        CHECK(out[0x100 + noff + 0x3100] == 7);
        CHECK(out.substr(0x100 + roff, rsz) == romfs);
        miniapp::Info bi;
        miniapp::Files bf;
        CHECK(miniapp::bundled("/mat/out/tap.nro", bi, bf));
        CHECK(bi.name == "Tap Counter" && bi.main == "main.lua" && bi.id == "tap-counter" && bf.size() == files.size());
        CHECK(bf["main.lua"] == files["main.lua"] && Json::parse_or(bf["app.json"])["id"].str() == "tap-counter");
        CHECK(!miniapp::bundled("/mat/OpenCodeNX.nro", bi, bf));
        CHECK(miniapp::carries_app("/mat/out/tap.nro") && !miniapp::carries_app("/mat/OpenCodeNX.nro"));
        // Python rides at the end of OpenCodeNX's .nro: the build leaves it out.
        vfs::write_file("/mat/OpenCodeNX-py.nro", nro + std::string(5000, 'p') + "OCNXPY01");
        CHECK(miniapp::build_nro("/mat/OpenCodeNX-py.nro", i, files, "/mat/out/tap2.nro", &err));
        CHECK_EQ(read_file_or_empty("/mat/out/tap2.nro"), out);
        if (png_dir) {
            std::string ic = out.substr(0x100 + ioff, isz);
            FILE* f = fopen((std::string(png_dir) + "/icon.jpg").c_str(), "wb");
            if (f) { fwrite(ic.data(), 1, ic.size(), f); fclose(f); }
        }
    }

    // The tool.
    Engine e;
    e.init("/mat/data", "/mat");
    ToolContext ctx;
    ctx.engine = &e;
    ctx.session_id = e.create_session();
    ctx.cwd = "/mat";
    set_homebrew_root("/mat/sw");
    Tool* tool = e.tools().get("homebrew");
    CHECK(tool != nullptr && e.tools().get("miniapp") == nullptr);
    auto run = [&](const std::string& js) { return tool->execute(Json::parse_or(js), ctx); };
    ToolResult r = run(R"({"action":"list"})");
    CHECK(r.output.find("Tap Counter v1.0.0 — not built yet: sources in /mat/sw/tap-counter/source (build makes "
                        "/mat/sw/tap-counter/tap-counter.nro)\n") != std::string::npos);
    auto needs = tool->permissions(Json::parse_or(R"({"action":"new","name":"Snake"})"), ctx);
    CHECK(needs.size() == 1 && needs[0].action == "edit" && needs[0].resources[0] == "/mat/sw/snake/source");
    r = run(R"({"action":"new","name":"Snake","lang":"js"})");
    CHECK(!r.error && vfs::is_file("/mat/sw/snake/source/main.js") && r.output.find("/mat/sw/snake/snake.nro") != std::string::npos);
    r = run(R"({"action":"run","app":"snake","frames":10,"input":[{"frame":2,"press":["a"]},{"frame":5,"press":"a"}]})");
    CHECK(!r.error && r.images.size() == 1 && r.images[0].mime == "image/png");
    CHECK(r.output.find("Snake (js) ran 10 frames.") == 0 && r.output.find("Count: 2\n> [Add one]") != std::string::npos);
    CHECK(!vfs::exists("/config/snake/storage.json"));   // a trial run
    r = run(R"({"action":"run","app":"Snake","frames":3,"save":true,"input":[{"frame":1,"tap":[100,170]}]})");
    CHECK(Json::parse_or(read_file_or_empty("/config/snake/storage.json"))["count"].integer() == 1);
    needs = tool->permissions(Json::parse_or(R"({"action":"build","app":"snake"})"), ctx);
    CHECK(needs.size() == 1 && needs[0].action == "edit" && needs[0].resources[0] == "/mat/sw/snake/snake.nro");
    r = run(R"({"action":"build","app":"snake","base":"/mat/OpenCodeNX.nro"})");
    CHECK(!r.error && vfs::is_file("/mat/sw/snake/snake.nro") && r.output.find("Built Snake 1.0.0 as /mat/sw/snake/snake.nro") == 0);
    // Built again after a change: the old .nro is not packed into the new one.
    r = run(R"({"action":"build","app":"/mat/sw/snake/snake.nro","base":"/mat/OpenCodeNX.nro"})");
    miniapp::Info si;
    miniapp::Files sf;
    CHECK(!r.error && miniapp::bundled("/mat/sw/snake/snake.nro", si, sf) && !sf.count("snake.nro") && si.id == "snake");
    r = run(R"({"action":"info","app":"/mat/sw/snake/snake.nro"})");
    CHECK(!r.error && r.output.find("Name: Snake\n") == 0 && r.output.find("Sources: /mat/sw/snake/source (made here)") != std::string::npos);
    CHECK(r.images.size() == 1 && r.images[0].mime == "image/jpeg");
    r = run(R"({"action":"launch","app":"snake"})");
    CHECK(!r.error && r.output.find("/mat/sw/snake/snake.nro") != std::string::npos);
    needs = tool->permissions(Json::parse_or(R"({"action":"delete","app":"snake","delete_folder":true})"), ctx);
    CHECK(needs.size() == 1 && needs[0].action == "uninstall" && needs[0].title == "Delete /mat/sw/snake/");
    r = run(R"({"action":"delete","app":"/mat/sw/snake/snake.nro","delete_folder":true})");
    CHECK(!r.error && !vfs::exists("/mat/sw/snake"));
    r = run(R"({"action":"run","app":"nope"})");
    CHECK(r.error && r.output.find("no app called \"nope\"") != std::string::npos);
    CHECK(tool->description().find("ui.button(label)") != std::string::npos);
    set_homebrew_root("/switch");
}

TEST(server_mcp_routes) {
    http::global_init();
    McpHttpServer web;
    CHECK(web.start());
    std::string base = "http://127.0.0.1:" + std::to_string(web.port);
    vfs::mkdirs("/mcps/data");
    vfs::mkdirs("/mcps/proj");
    vfs::write_file("/mcps/data/opencodenx.json",
                    "{\"theme\": \"x\", \"mcp\": {\"web\": {\"type\": \"remote\", \"url\": \"" + base + "/mcp\", \"headers\": {\"X-Key\": \"k\", \"Ref\": \"{env:HOME}\"}}}}");
    vfs::write_file("/mcps/proj/opencodenx.json", "{\"mcp\": {\"proj\": {\"type\": \"remote\", \"url\": \"" + base + "/old\"}}}");
    Engine e;
    e.init("/mcps/data", "/mcps/proj");
    e.config().server_pairing = false;
    e.mcp().wait_ready(30000);
    Server srv(e);
    int port = 0;
    for (int p = 47870; p < 47890 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;
    Json l = Json::parse_or(http_call(port, "GET", "/mcp", "", "", &st));
    CHECK_EQ(st, 200);
    CHECK_EQ(l["web"]["status"].str(), "connected");
    CHECK_EQ(l["web"]["toolList"].size(), (size_t)2);
    CHECK(l["web"]["editable"].boolean());
    CHECK_EQ(l["web"]["config"]["headers"]["X-Key"].str(), "••••••••");
    CHECK_EQ(l["web"]["config"]["headers"]["Ref"].str(), "{env:HOME}");   // a reference, not a secret
    CHECK_EQ(l["proj"]["status"].str(), "connected");
    CHECK(!l["proj"]["editable"].boolean());
    CHECK_EQ(l["proj"]["source"].str(), "/mcps/proj/opencodenx.json");
    CHECK(!contains(http_call(port, "GET", "/config", "", "", &st), "X-Key"));
    // Saved again with the hidden value: the key stays.
    Json body = Json::object();
    body["name"] = "web";
    body["config"] = l["web"]["config"];
    body["config"]["headers"]["X-New"] = "n";
    Json r = Json::parse_or(http_call(port, "POST", "/mcp", body.dump(), "", &st));
    CHECK_EQ(st, 200);
    CHECK_EQ(r["config"]["headers"]["X-New"].str(), "••••••••");
    Json file;
    CHECK(Config::read_config_file("/mcps/data/opencodenx.json", file));
    CHECK_EQ(file["mcp"]["web"]["headers"]["X-Key"].str(), "k");
    CHECK_EQ(file["mcp"]["web"]["headers"]["X-New"].str(), "n");
    CHECK_EQ(file["theme"].str(), "x");   // the rest of the file is kept
    // A new one, then a wrong one.
    http_call(port, "POST", "/mcp", "{\"name\": \"two\", \"config\": {\"type\": \"remote\", \"url\": \"" + base + "/mcp\"}}", "", &st);
    CHECK_EQ(st, 200);
    e.mcp().wait_ready(30000);
    Json one;
    CHECK(contains(http_call(port, "POST", "/mcp", "{\"name\": \"a b\", \"config\": {}}", "", &st), "letters, digits"));
    CHECK_EQ(st, 400);
    CHECK(contains(http_call(port, "POST", "/mcp", "{\"name\": \"bad\", \"config\": {\"url\": \"ftp://x\"}}", "", &st), "needs an http(s) url"));
    CHECK_EQ(st, 400);
    // Off and on, kept in the file.
    r = Json::parse_or(http_call(port, "PATCH", "/mcp/two", "{\"enabled\": false}", "", &st));
    CHECK_EQ(r["status"].str(), "disabled");
    CHECK(Config::read_config_file("/mcps/data/opencodenx.json", file) && file["mcp"]["two"]["enabled"].boolean(true) == false);
    http_call(port, "PATCH", "/mcp/proj", "{\"enabled\": false}", "", &st);
    CHECK_EQ(st, 409);   // set in the project's file
    http_call(port, "PATCH", "/mcp/nope", "{\"enabled\": false}", "", &st);
    CHECK_EQ(st, 404);
    // Disconnected and connected again, for now only.
    r = Json::parse_or(http_call(port, "POST", "/mcp/proj/disconnect", "", "", &st));
    CHECK_EQ(r["status"].str(), "disconnected");
    http_call(port, "POST", "/mcp/proj/connect", "", "", &st);
    CHECK_EQ(st, 200);
    e.mcp().wait_ready(30000);
    mcp::Status ps;
    CHECK(e.mcp().status("proj", ps) && ps.status == "connected");
    // Removed.
    http_call(port, "DELETE", "/mcp/two", "", "", &st);
    CHECK_EQ(st, 200);
    l = Json::parse_or(http_call(port, "GET", "/mcp", "", "", &st));
    CHECK(!l.has("two") && l.has("web"));
    http_call(port, "DELETE", "/mcp/proj", "", "", &st);
    CHECK_EQ(st, 409);
    srv.stop();
    e.shutdown();
    vfs::remove_tree("/mcps");
}


// ── OpenCode's /api, for OpenCode's phone app ──

// A JSON Schema check with the keywords OpenCode's openapi.json uses, for
// the copy of its shapes in tests/opencode_api (MIT, see the LICENSE there).
struct ApiSchemas {
    Json root;
    bool ok = false;
    std::vector<std::string> errors;
    ApiSchemas() {
#ifdef OC_SOURCE_DIR
        std::ifstream f(std::string(OC_SOURCE_DIR) + "/tests/opencode_api/schemas.json");
        std::stringstream ss;
        ss << f.rdbuf();
        ok = Json::parse(ss.str(), root, nullptr, false);
#endif
    }
    const Json& ref(const std::string& r) {
        static const std::string pre = "#/components/schemas/";
        return root["components"]["schemas"][r.substr(pre.size())];
    }
    bool match(const Json& s, const Json& v, const std::string& at, std::vector<std::string>& why) {
        if (s.is_null()) return true;
        if (s.has("$ref")) return match(ref(s["$ref"].str()), v, at, why);
        if (s.has("not")) {
            std::vector<std::string> w;
            if (match(s["not"], v, at, w)) { why.push_back(at + ": matches a 'not'"); return false; }
        }
        for (const char* k : {"anyOf", "oneOf"}) {
            if (!s.has(k)) continue;
            std::vector<std::string> all;
            bool any = false;
            for (const auto& b : s[k].elements()) {
                std::vector<std::string> w;
                if (match(b, v, at, w)) { any = true; break; }
                all.insert(all.end(), w.begin(), w.end());
            }
            if (!any) {
                why.push_back(at + ": no choice fits (" + (all.empty() ? "" : all[0]) + (all.size() > 1 ? "; " + all.back() : "") + ")");
                return false;
            }
        }
        if (s.has("allOf"))
            for (const auto& b : s["allOf"].elements())
                if (!match(b, v, at, why)) return false;
        if (s.has("enum")) {
            bool in = false;
            for (const auto& x : s["enum"].elements()) in = in || x == v;
            if (!in) { why.push_back(at + ": " + v.dump() + " not in " + s["enum"].dump()); return false; }
        }
        if (s.has("const") && !(s["const"] == v)) { why.push_back(at + ": not " + s["const"].dump()); return false; }
        if (s.has("type")) {
            std::vector<std::string> types;
            if (s["type"].is_array()) for (const auto& t : s["type"].elements()) types.push_back(t.str());
            else types.push_back(s["type"].str());
            bool fit = false;
            for (const auto& t : types)
                fit = fit || (t == "null" && v.is_null()) || (t == "string" && v.is_string()) || (t == "boolean" && v.is_bool()) ||
                      (t == "number" && v.is_number()) || (t == "integer" && v.is_number() && v.number() == (double)(int64_t)v.number()) ||
                      (t == "object" && v.is_object()) || (t == "array" && v.is_array());
            if (!fit) { why.push_back(at + ": " + utf8_truncate(v.dump(), 80) + " is not " + s["type"].dump()); return false; }
        }
        if (v.is_string() && s.has("pattern") && !std::regex_search(v.str(), std::regex(s["pattern"].str()))) {
            why.push_back(at + ": '" + v.str() + "' doesn't match " + s["pattern"].str());
            return false;
        }
        if (v.is_number()) {
            if (s.has("minimum") && v.number() < s["minimum"].number()) { why.push_back(at + ": under the minimum"); return false; }
            if (s.has("maximum") && v.number() > s["maximum"].number()) { why.push_back(at + ": over the maximum"); return false; }
            if (s.has("exclusiveMinimum") && v.number() <= s["exclusiveMinimum"].number()) { why.push_back(at + ": too small"); return false; }
        }
        if (v.is_object()) {
            for (const auto& r : s["required"].elements())
                if (!v.has(r.str())) { why.push_back(at + ": no '" + r.str() + "'"); return false; }
            for (const auto& kv : v.items()) {
                const Json* ps = s["properties"].is_object() ? s["properties"].find(kv.first) : nullptr;
                bool matched = ps != nullptr;
                if (ps && !match(*ps, kv.second, at + "." + kv.first, why)) return false;
                for (const auto& pp : s["patternProperties"].items())
                    if (std::regex_search(kv.first, std::regex(pp.first))) {
                        matched = true;
                        if (!match(pp.second, kv.second, at + "." + kv.first, why)) return false;
                    }
                if (matched) continue;
                const Json& ap = s["additionalProperties"];
                if (ap.is_bool() && !ap.boolean() && (s.has("properties") || s.has("patternProperties"))) {
                    why.push_back(at + ": '" + kv.first + "' isn't allowed");
                    return false;
                }
                if (ap.is_object() && !match(ap, kv.second, at + "." + kv.first, why)) return false;
            }
        }
        if (v.is_array()) {
            size_t pre = s["prefixItems"].size();
            for (size_t i = 0; i < v.size(); i++) {
                const Json& is = i < pre ? s["prefixItems"][i] : s["items"];
                if (is.is_bool() && !is.boolean()) { why.push_back(at + ": too many items"); return false; }
                if (is.is_object() && !match(is, v[i], at + "[" + std::to_string(i) + "]", why)) return false;
            }
            if (s.has("minItems") && (int64_t)v.size() < s["minItems"].integer()) { why.push_back(at + ": too few items"); return false; }
        }
        return true;
    }
    bool route(const std::string& name, const Json& v) {
        if (!root["routes"].has(name)) { errors.push_back(name + ": no such route in the copy"); return false; }
        std::vector<std::string> why;
        if (match(root["routes"][name], v, name, why)) return true;
        errors.push_back(why.empty() ? name : why.back());
        return false;
    }
    bool event(const Json& ev) {
        std::string t = ev["type"].str();
        if (!root["events"].has(t)) { errors.push_back(t + ": not an event OpenCode has"); return false; }
        std::vector<std::string> why;
        if (match(root["events"][t], ev, t, why)) return true;
        errors.push_back(why.empty() ? t : why.back());
        return false;
    }
};

static std::string api_call(int port, const std::string& method, const std::string& path, const std::string& body,
                            const std::string& token, int* status = nullptr) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (sockaddr*)&a, sizeof a) != 0) { close(fd); return ""; }
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Type: application/json\r\n" +
                      (token.empty() ? "" : "Authorization: Basic " + base64_encode("opencode:" + token) + "\r\n") +
                      "Accept: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    send(fd, req.data(), req.size(), 0);
    std::string out;
    char buf[4096];
    for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, (size_t)n);
    close(fd);
    if (status) *status = out.size() > 12 ? atoi(out.c_str() + 9) : 0;
    size_t h = out.find("\r\n\r\n");
    return h == std::string::npos ? out : out.substr(h + 4);
}

// OpenCode's phone app pairs with the console's code and works a session
// through OpenCode's newer API: every answer and every event has OpenCode's
// shape, and the events tell the turn in OpenCode's order.
TEST(api_v2_phone_app) {
    ApiSchemas sc;
    CHECK(sc.ok);
    if (!sc.ok) return;
    ScriptedLlm llm;
    llm.replies = {
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_p1\",\"type\":\"function\",\"function\":{\"name\":\"read\","
        "\"arguments\":\"{\\\"filePath\\\":\\\"/phone/notes.txt\\\"}\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"It says \"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"hello.\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"};
    CHECK(llm.start());
    vfs::remove_tree("/phone");
    vfs::mkdirs("/phone/data/sessions");
    vfs::mkdirs("/phone/sub");
    vfs::write_file("/phone/notes.txt", "hello\n");
    vfs::write_file("/phone/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\"}");
    Engine e;
    e.init("/phone/data", "/");
    e.config().server_pairing = true;
    e.config().auto_approve = true;
    Server srv(e);
    int port = 0;
    for (int p = 47901; p < 47921 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    int st = 0;

    // Pairing: the link, read as OpenCode's app reads one that is pasted:
    // http(s)://host/auth/connect/<letters, digits, - and _>.
    std::string link = srv.pair_url(), code;
    {
        size_t at = link.find("/auth/connect/");
        CHECK(starts_with(link, "http://") && at != std::string::npos && link.find('/', 7) == at);
        if (at != std::string::npos) code = link.substr(at + 14);
        CHECK(!code.empty());
        for (char ch : code) CHECK(isalnum((unsigned char)ch) || ch == '-' || ch == '_');
    }
    // The app's QR code holds what `opencode pair` puts in its own: exactly
    // {"code","urls"}, the same code, and an address with no path.
    {
        std::string text = srv.app_pair_payload();
        Json q;
        CHECK(Json::parse(text, q, nullptr, false));
        CHECK_EQ(q.size(), (size_t)2);
        CHECK_EQ(q["code"].str(), code);
        CHECK_EQ(q["urls"].size(), (size_t)1);
        CHECK_EQ(q["urls"][0].str() + "/auth/connect/" + code, link);
        CHECK(starts_with(text, "{\"code\":\""));
    }
    http_call(port, "GET", "/pair/link", "", "", &st);
    CHECK_EQ(st, 401);   // the WebUI's copy of it needs a signed-in browser
    api_call(port, "GET", "/api/info", "", "", &st);
    CHECK_EQ(st, 401);
    Json tok = Json::parse_or(api_call(port, "GET", "/auth/connect/" + code, "", "", &st));
    CHECK_EQ(st, 200);
    CHECK(sc.route("GET /auth/connect/{code}", tok));
    std::string token = tok["token"].str();
    CHECK(!token.empty());
    api_call(port, "GET", "/auth/connect/" + code, "", "", &st);
    CHECK_EQ(st, 401);   // one use
    // A browser that opens OpenCode's pairing link goes on to the WebUI with the code.
    {
        std::string h2;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (sockaddr*)&a, sizeof a) == 0);
        std::string rq = "GET /auth/connect/AB12-CD34 HTTP/1.1\r\nHost: x\r\nAccept: text/html,*/*\r\nConnection: close\r\n\r\n";
        send(fd, rq.data(), rq.size(), 0);
        char b[2048];
        for (ssize_t n; (n = recv(fd, b, sizeof b, 0)) > 0;) h2.append(b, (size_t)n);
        close(fd);
        CHECK(starts_with(h2, "HTTP/1.1 302") && contains(h2, "Location: /#pair=AB12CD34\r\n"));
    }
    // What the console's link carries besides the code comes back in the
    // WebUI's # (and nothing else gets in).
    {
        std::string h2;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (sockaddr*)&a, sizeof a) == 0);
        std::string rq = "GET /auth/connect/AB12-CD34?connect=anthropic&claude=1%0D%0AX:%20y HTTP/1.1\r\nHost: x\r\nAccept: text/html\r\nConnection: close\r\n\r\n";
        send(fd, rq.data(), rq.size(), 0);
        char b[2048];
        for (ssize_t n; (n = recv(fd, b, sizeof b, 0)) > 0;) h2.append(b, (size_t)n);
        close(fd);
        CHECK(contains(h2, "Location: /#pair=AB12CD34&connect=anthropic&claude=10D0AX20y\r\n"));
        CHECK(!contains(h2, "\r\nX: y"));
    }
    {
        Json l2 = Json::parse_or(api_call(port, "GET", "/pair/link", "", token, &st));
        CHECK_EQ(st, 200);
        CHECK(starts_with(l2["link"].str(), "http://") && contains(l2["link"].str(), "/auth/connect/"));
    }

    auto get = [&](const std::string& path, const std::string& route, int want = 200) {
        Json j = Json::parse_or(api_call(port, "GET", path, "", token, &st));
        CHECK_EQ(st, want);
        if (st == want && !route.empty()) CHECK(sc.route(route, j));
        return j;
    };
    Json info = get("/api/info", "GET /api/info");
    CHECK(starts_with(info["version"].str(), "2.4.5+opencodenx."));
    get("/api/location?location%5Bdirectory%5D=%2Fphone", "GET /api/location");
    get("/api/model", "GET /api/model");
    get("/api/model/default", "GET /api/model/default");
    get("/api/provider", "GET /api/provider");
    Json agents = get("/api/agent", "GET /api/agent");
    CHECK(agents["data"].size() >= 2);
    get("/api/command", "GET /api/command");
    get("/api/skill", "GET /api/skill");
    get("/api/experimental/push", "GET /api/experimental/push");
    get("/api/experimental/voice/models", "GET /api/experimental/voice/models");
    Json fl = get("/api/fs/list?location%5Bdirectory%5D=%2Fphone", "GET /api/fs/list");
    CHECK(contains(fl.dump(), "\"path\":\"sub\",\"type\":\"directory\"") && contains(fl.dump(), "\"notes.txt\""));
    get("/api/fs/list?location%5Bdirectory%5D=%2Fphone&path=..%2F..", "", 400);

    // The live events, as the app reads them.
    std::mutex em;
    std::vector<Json> events;
    std::atomic<bool> stop{false};
    std::thread sse([&] {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, (sockaddr*)&a, sizeof a) != 0) { close(fd); return; }
        std::string req = "GET /api/event?auth_token=" + base64_encode("opencode:" + token) + " HTTP/1.1\r\nHost: x\r\n\r\n";
        send(fd, req.data(), req.size(), 0);
        std::string buf;
        char b[4096];
        while (!stop) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 100) <= 0) continue;
            ssize_t n = recv(fd, b, sizeof b, 0);
            if (n <= 0) break;
            buf.append(b, (size_t)n);
            for (size_t e2; (e2 = buf.find("\n\n")) != std::string::npos;) {
                std::string frame = buf.substr(0, e2);
                buf.erase(0, e2 + 2);
                size_t d = frame.find("data: ");
                if (d == std::string::npos) continue;
                std::lock_guard<std::mutex> g(em);
                events.push_back(Json::parse_or(frame.substr(d + 6)));
            }
        }
        close(fd);
    });
    for (int i = 0; i < 50; i++) {
        {
            std::lock_guard<std::mutex> g(em);
            if (!events.empty()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    Json made = Json::parse_or(api_call(port, "POST", "/api/session",
                                        "{\"title\":\"From the phone\",\"location\":{\"directory\":\"/phone\"}}", token, &st));
    CHECK_EQ(st, 200);
    CHECK(sc.route("POST /api/session", made));
    std::string sid = made["data"]["id"].str();
    CHECK_EQ(made["data"]["location"]["directory"].str(), std::string("/phone"));
    api_call(port, "POST", "/api/session", "{\"location\":{\"directory\":\"/nowhere\"}}", token, &st);
    CHECK_EQ(st, 404);

    Json sent = Json::parse_or(api_call(port, "POST", "/api/session/" + sid + "/prompt",
                                        "{\"id\":\"msg_phone1\",\"text\":\"What does the note say?\"}", token, &st));
    CHECK_EQ(st, 200);
    CHECK(sc.route("POST /api/session/{sessionID}/prompt", sent));
    CHECK_EQ(sent["data"]["id"].str(), std::string("msg_phone1"));
    for (int i = 0; i < 300; i++) {
        bool idle = false;
        {
            std::lock_guard<std::mutex> g(em);
            for (const auto& ev : events) idle = idle || ev["type"].str() == "session.idle";
        }
        if (idle) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    Json msgs = get("/api/session/" + sid + "/message?order=asc", "GET /api/session/{sessionID}/message");
    std::string kinds;
    for (const auto& m : msgs["data"].elements()) kinds += m["type"].str() + " ";
    CHECK_EQ(kinds, std::string("user assistant assistant idle "));
    const Json& d = msgs["data"];
    CHECK_EQ(d[0]["id"].str(), std::string("msg_phone1"));
    CHECK_EQ(d[0]["text"].str(), std::string("What does the note say?"));
    CHECK_EQ(d[1]["content"][0]["type"].str(), std::string("tool"));
    CHECK_EQ(d[1]["content"][0]["state"]["status"].str(), std::string("completed"));
    CHECK(contains(d[1]["content"][0]["state"]["content"][0]["text"].str(), "hello"));
    CHECK_EQ(d[1]["finish"].str(), std::string("tool-calls"));
    CHECK_EQ(d[2]["content"][0]["text"].str(), std::string("It says hello."));
    CHECK_EQ(d[3]["outcome"].str(), std::string("succeeded"));
    // Pages, newest first, and the cursor back.
    Json p1 = get("/api/session/" + sid + "/message?limit=2", "GET /api/session/{sessionID}/message");
    CHECK_EQ(p1["data"].size(), (size_t)2);
    CHECK_EQ(p1["data"][0]["type"].str(), std::string("idle"));
    Json p2 = get("/api/session/" + sid + "/message?cursor=" + p1["cursor"]["next"].str(), "GET /api/session/{sessionID}/message");
    CHECK_EQ(p2["data"].size(), (size_t)2);
    CHECK_EQ(p2["data"][1]["id"].str(), std::string("msg_phone1"));

    get("/api/session?parentID=null", "GET /api/session");
    Json one = get("/api/session/" + sid, "GET /api/session/{sessionID}");
    CHECK_EQ(one["data"]["title"].str(), std::string("From the phone"));
    get("/api/session/active", "GET /api/session/active");
    get("/api/session/" + sid + "/inbox", "GET /api/session/{sessionID}/inbox");
    get("/api/session/" + sid + "/permission", "GET /api/session/{sessionID}/permission");
    get("/api/session/" + sid + "/form", "GET /api/session/{sessionID}/form");
    get("/api/permission/request", "GET /api/permission/request");
    Json projects = get("/api/project", "GET /api/project");
    CHECK(contains(projects.dump(), "\"canonical\":\"/phone\""));
    get("/api/session/ses_nope", "", 404);
    Json fork = Json::parse_or(api_call(port, "POST", "/api/session/" + sid + "/fork", "{}", token, &st));
    CHECK(st == 200 && sc.route("POST /api/session/{sessionID}/fork", fork));
    Json intr = Json::parse_or(api_call(port, "POST", "/api/session/" + sid + "/interrupt", "{}", token, &st));
    CHECK(st == 200 && sc.route("POST /api/session/{sessionID}/interrupt", intr) && !intr["interrupted"].boolean());
    Json pc = Json::parse_or(api_call(port, "POST", "/api/pair", "{}", token, &st));
    CHECK(st == 200 && sc.route("POST /api/pair", pc));
    api_call(port, "PATCH", "/api/session/" + sid, "{\"title\":\"Renamed\"}", token, &st);
    CHECK_EQ(st, 204);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    stop = true;
    sse.join();

    std::string order;
    {
        std::lock_guard<std::mutex> g(em);
        for (const auto& ev : events) {
            CHECK(sc.event(ev));
            std::string t = ev["type"].str();
            if (t == "session.text.delta" && order.size() > 11 && order.compare(order.size() - 11, 11, "text.delta ") == 0) continue;
            if (starts_with(t, "session.")) t = t.substr(8);
            order += t + " ";
        }
    }
    if (!contains(order, "step.ended tool.success ")) printf("    events: %s\n", order.c_str());
    CHECK(contains(order, "server.connected created "));
    CHECK(contains(order, "inbox.enqueued inbox.delivered "));
    CHECK(contains(order, "execution.started"));
    CHECK(contains(order, "step.started tool.input.started tool.input.ended tool.called step.ended tool.success "));
    CHECK(contains(order, "step.started text.started text.delta text.ended step.ended"));
    CHECK(contains(order, "status execution.succeeded idle"));
    CHECK(contains(order, "renamed"));
    for (const auto& err : sc.errors) printf("    schema: %s\n", err.c_str());
    CHECK(sc.errors.empty());
    srv.stop();
}

// What the phone app loads beside the chat: the agent's questions and
// permission requests waiting for an answer ("Requests"), the files a
// session changed, the folder's git changes, files by name, MCP servers.
// Serves a few pages, and counts what is asked for.
struct PageSite {
    int fd = -1, port = 0;
    std::map<std::string, std::string> pages;
    std::mutex mu;
    std::map<std::string, int> asked;
    std::thread th;
    bool start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (int p = 47640; p < 47680 && !port; p++) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)p);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd, (sockaddr*)&a, sizeof a) == 0) port = p;
        }
        if (!port || listen(fd, 8) != 0) return false;
        th = std::thread([this] {
            for (;;) {
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) return;
                std::string req;
                char buf[4096];
                while (req.find("\r\n\r\n") == std::string::npos) {
                    ssize_t n = recv(c, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, (size_t)n);
                }
                size_t a = req.find(' '), b = req.find(' ', a + 1);
                std::string path = b == std::string::npos ? "" : req.substr(a + 1, b - a - 1), body = "no such page", line = "404 Not Found";
                {
                    std::lock_guard<std::mutex> g(mu);
                    asked[path]++;
                    if (auto it = pages.find(path); it != pages.end()) { body = it->second; line = "200 OK"; }
                }
                std::string out = "HTTP/1.1 " + line + "\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                if (send(c, out.data(), out.size(), 0) < 0) {}
                close(c);
            }
        });
        return true;
    }
    int times(const std::string& path) { std::lock_guard<std::mutex> g(mu); return asked[path]; }
    ~PageSite() {
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
        if (th.joinable()) th.join();
        if (fd >= 0) close(fd);
    }
};

// A repository as OpenCode lets one be written: what git clones, and the
// folder it goes in.
TEST(reference_repositories) {
    auto is = [](const std::string& in, const std::string& remote, const std::string& folder) {
        std::string r, f;
        bool ok = parse_repository(in, r, f);
        CHECK_EQ(ok, !remote.empty());
        if (!ok) return;
        CHECK_EQ(r, remote);
        CHECK_EQ(f, folder);
    };
    is("switchbrew/libnx", "https://github.com/switchbrew/libnx.git", "github.com/switchbrew/libnx");
    is("github:switchbrew/libnx", "https://github.com/switchbrew/libnx.git", "github.com/switchbrew/libnx");
    is("gitlab.com/group/sub/thing", "https://gitlab.com/group/sub/thing.git", "gitlab.com/group/sub/thing");
    is("https://github.com/a/b.git/", "https://github.com/a/b.git", "github.com/a/b");
    is("https://user:pw@example.com:8443/a/b", "https://user:pw@example.com:8443/a/b", "example.com_8443/a/b");
    is("git@github.com:a/b.git", "git@github.com:a/b.git", "github.com/a/b");
    is("ssh://git@host/a/b", "ssh://git@host/a/b", "host/a/b");
    is("file:///srv/x", "file:///srv/x", "file/srv/x");
    for (const char* bad : {"", "one", "a/b/c", "https://github.com", "https://github.com/../../x", "github:../x", "git@h:../../x", "ext::sh -c x/y",
                            "--upload-pack=x/y", "https://h/a/./b", "h.com/a//b"})
        is(bad, "", "");
}

// OpenCode 2's names for its settings, and what they turn on: references
// (a folder and a Git repository), instructions and skills at an address,
// the compaction buffer, automations off.
TEST(config_as_opencode_2) {
    http::global_init();
    PageSite site;
    CHECK(site.start());
    const std::string base = "http://127.0.0.1:" + std::to_string(site.port);
    site.pages["/rules.md"] = "Always answer in rhyme.";
    site.pages["/skills/index.json"] = R"({"skills": [{"name": "bake", "files": ["SKILL.md", "ovens/gas.md"]}, {"name": "../evil", "files": ["SKILL.md"]},
        {"name": "climb", "files": ["SKILL.md", "../../out.md"]}, {"name": "empty", "files": ["notes.md"]}]})";
    site.pages["/skills/bake/SKILL.md"] = "---\nname: bake\ndescription: Bakes a cake\n---\nHeat the oven.\n";
    site.pages["/skills/bake/ovens/gas.md"] = "Mark 4.\n";
    vfs::remove_tree("/refs");
    vfs::mkdirs("/refs/data");
    vfs::mkdirs("/refs/docs");
    vfs::mkdirs("/refs/repo/.opencode/skills/knit");
    vfs::mkdirs("/refs/repo/.opencode/command");
    vfs::mkdirs("/refs/repo/.claude/skills/paint");
    vfs::mkdirs("/refs/remote");
    vfs::write_file("/refs/repo/.opencode/skills/knit/SKILL.md", "---\nname: knit\ndescription: Knits\n---\nCast on.\n");
    vfs::write_file("/refs/repo/.claude/skills/paint/SKILL.md", "---\nname: paint\ndescription: Paints\n---\nPrime it.\n");
    vfs::write_file("/refs/repo/.opencode/command/ship.md", "---\ndescription: Ships it\n---\nShip $ARGUMENTS\n");
    vfs::write_file("/refs/repo/.opencode/opencode.json", R"({"references": {"near": "../../docs"}})");
    nxsh::Options o;
    o.cwd = "/refs/remote";
    CHECK_EQ(nxsh::run("git init -q -b main . && echo one > a.txt && git config user.name t && git config user.email t@example.com && git add . && git commit -qm one", o).exit_code, 0);
    vfs::write_file("/refs/data/opencodenx.json",
                    "{\"providers\": {\"mine\": {\"name\": \"Mine\", \"package\": \"@ai-sdk/openai-compatible\", \"settings\": {\"baseURL\": \"" + base +
                        "/v1\"}, \"models\": {\"m\": {\"name\": \"M\", \"limit\": {\"context\": 100000, \"output\": 8000}, \"capabilities\": {\"tools\": true, \"input\": "
                        "[\"text\", \"image\"]}, \"cost\": {\"input\": 1, \"output\": 2, \"cache\": {\"read\": 0.5}}, \"variants\": [{\"id\": \"hard\", \"settings\": "
                        "{\"reasoningEffort\": \"high\"}}]}}}},\n"
                        "\"model\": {\"providerID\": \"mine\", \"model\": \"m\"},\n"
                        "\"agents\": {\"poet\": {\"system\": \"Write poems.\", \"mode\": \"primary\"}, \"plan\": {\"disabled\": true}},\n"
                        "\"commands\": {\"rhyme\": {\"template\": \"Rhyme $ARGUMENTS\", \"subagent\": true}},\n"
                        "\"mcp\": {\"timeout\": {\"execution\": 5000}, \"servers\": {\"off\": {\"type\": \"remote\", \"url\": \"" + base + "/mcp\", \"disabled\": true}}},\n"
                        "\"compaction\": {\"buffer\": \"25%\"}, \"automations\": false,\n"
                        "\"instructions\": [\"" + base + "/rules.md\"], \"skills\": [\"" + base + "/skills/\"],\n"
                        "\"references\": {\"docs\": {\"path\": \"../docs\", \"description\": \"The manual\"}, \"code\": {\"repository\": \"file:///refs/remote\", "
                        "\"branch\": \"main\", \"description\": \"Its source\"}, \"secret\": {\"path\": \"../docs\", \"hidden\": true}, \"bad name\": \"./x\"}}");
    Engine e;
    e.init("/refs/data", "/refs/repo");
    Config& c = e.config();
    for (const auto& x : c.errors) CHECK_EQ(x, std::string());
    CHECK_EQ(c.model, std::string("mine/m"));
    const ProviderInfo* p = c.provider("mine");
    CHECK(p && p->models.size() == 1);
    if (p && p->models.size() == 1) {
        const ModelInfo& m = p->models[0];
        CHECK_EQ(p->base_url, base + "/v1");
        CHECK(m.tools && m.images && m.cost_cache_read == 0.5 && m.context == 100000);
        CHECK(m.variants["hard"]["reasoningEffort"].str() == "high");
    }
    const AgentInfo* poet = e.agents().get("poet");
    CHECK(poet && poet->prompt == "Write poems." && poet->mode == "primary");
    const AgentInfo* plan = e.agents().get("plan");
    CHECK(!plan || plan->disabled);
    bool rhyme = false, ship = false;
    for (const auto& x : e.commands()) {
        rhyme |= x.name == "rhyme" && x.subtask;
        ship |= x.name == "ship" && x.description == "Ships it";
    }
    CHECK(rhyme && ship);
    mcp::Status off;
    CHECK(e.mcp().status("off", off) && off.status == "disabled");
    CHECK(!e.mcp().status("servers", off) && !e.mcp().status("timeout", off));
    CHECK(!c.automations && c.compaction_buffer_share == 25);

    for (int i = 0; i < 400 && e.references_busy(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    CHECK(!e.references_busy());
    Json refs = e.reference_list();
    std::map<std::string, Json> by;
    for (const auto& r : refs.elements()) by[r["name"].str()] = r;
    CHECK_EQ(by.size(), (size_t)4);
    CHECK_EQ(by["docs"]["path"].str(), std::string("/refs/docs"));
    CHECK_EQ(by["near"]["path"].str(), std::string("/refs/docs"));
    CHECK_EQ(by["code"]["status"].str(), std::string("ready"));
    CHECK_EQ(by["code"]["error"].str(), std::string());
    std::string at = by["code"]["path"].str(), text;
    CHECK_EQ(at, std::string("/refs/data/repos/file/refs/remote@main"));
    CHECK(vfs::read_file(at + "/a.txt", text) && text == "one\n");
    CHECK(vfs::read_file("/refs/data/cache/remote.json", text));
    std::set<std::string> skills;
    for (const auto& k : e.skills()) skills.insert(k.name);
    CHECK(skills.count("bake") && skills.count("knit") && skills.count("paint"));
    CHECK(!skills.count("climb") && !skills.count("empty") && !vfs::exists("/refs/data/cache/skills/evil") && !vfs::exists("/refs/data/out.md"));
    std::string sid = e.create_session();
    SessionInfo info;
    info.id = sid;
    std::string sys = e.system_prompt(info, *e.agents().get("build"), p->models[0]);
    CHECK(contains(sys, "<name>docs</name>\n    <path>/refs/docs</path>\n    <description>The manual</description>"));
    CHECK(contains(sys, "<path>" + at + "</path>") && !contains(sys, "<name>secret</name>"));
    CHECK(contains(sys, "Instructions from: " + base + "/rules.md\nAlways answer in rhyme."));

    // Kept for a day: starting again asks for nothing.
    int rules = site.times("/rules.md");
    CHECK_EQ(rules, 1);
    {
        Engine again;
        again.init("/refs/data", "/refs/repo");
        for (int i = 0; i < 400 && again.references_busy(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        CHECK_EQ(site.times("/rules.md"), rules);
        // A day later it asks again, and what the repository has now is there.
        CHECK_EQ(nxsh::run("echo two > a.txt && git commit -qam two", o).exit_code, 0);
        vfs::remove_file("/refs/data/cache/remote.json");
        again.reload();
        for (int i = 0; i < 400 && (again.references_busy() || site.times("/rules.md") == rules); i++) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        CHECK_EQ(site.times("/rules.md"), rules + 1);
        CHECK(vfs::read_file(at + "/a.txt", text) && text == "two\n");
    }

    // The same over the API, in OpenCode's shape.
    ApiSchemas sc;
    e.config().server_pairing = false;
    Server srv(e);
    int port = 0, st = 0;
    for (int q = 47941; q < 47961 && !port; q++)
        if (srv.start(q, "")) port = q;
    CHECK(port != 0);
    if (!port) return;
    Json r = Json::parse_or(api_call(port, "GET", "/api/reference", "", "", &st));
    CHECK_EQ(st, 200);
    CHECK(sc.route("GET /api/reference", r) && r["data"].size() == 4);
    r = Json::parse_or(api_call(port, "GET", "/api/plugin", "", "", &st));
    CHECK(st == 200 && sc.route("GET /api/plugin", r));
    r = Json::parse_or(api_call(port, "GET", "/api/mcp/resource", "", "", &st));
    CHECK(st == 200 && sc.route("GET /api/mcp/resource", r));
    r = Json::parse_or(api_call(port, "GET", "/api/vcs/branch?location%5Bdirectory%5D=%2Frefs%2Fremote", "", "", &st));
    CHECK(st == 200 && sc.route("GET /api/vcs/branch", r) && r["data"].size() == 1 && r["data"][0].str() == "main");
    api_call(port, "POST", "/api/experimental/mcp/off/disconnect", "{}", "", &st);
    CHECK_EQ(st, 204);
    api_call(port, "POST", "/api/experimental/mcp/none/connect", "{}", "", &st);
    CHECK_EQ(st, 404);
    r = Json::parse_or(api_call(port, "POST", "/api/session/" + sid + "/compact", "{}", "", &st));
    CHECK(st == 200 && sc.route("POST /api/session/{sessionID}/compact", r));
    for (const auto& x : sc.errors) CHECK_EQ(x, std::string());
    srv.stop();
}

TEST(api_v2_requests) {
    ApiSchemas sc;
    CHECK(sc.ok);
    if (!sc.ok) return;
    auto call = [](const char* id, const char* tool, const std::string& args) {
        Json f = Json::object().set("name", tool).set("arguments", args);
        Json tc = Json::array(), ch = Json::array();
        tc.push_back(Json::object().set("index", 0).set("id", id).set("type", "function").set("function", f));
        ch.push_back(Json::object().set("delta", Json::object().set("tool_calls", tc)));
        return "data: " + Json::object().set("choices", ch).dump() +
               "\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n";
    };
    ScriptedLlm llm;
    llm.replies = {
        call("call_q", "question", R"({"questions":[{"question":"Which colour?","header":"Colour","options":[{"label":"Red","description":"warm"},{"label":"Blue","description":"cold"}]}]})"),
        call("call_w", "write", R"({"filePath":"/phreq/repo/new.txt","content":"one\ntwo\n"})"),
        "data: {\"choices\":[{\"delta\":{\"content\":\"Done.\"}}]}\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"Blue.\"}}],\"usage\":{\"prompt_tokens\":40,\"completion_tokens\":2}}\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"*Two* lines.\"}}]}\n\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"};
    CHECK(llm.start());
    vfs::remove_tree("/phreq");
    vfs::mkdirs("/phreq/data/sessions");
    vfs::mkdirs("/phreq/repo/src");
    vfs::write_file("/phreq/data/opencodenx.json",
                    "{\"provider\": {\"fake\": {\"npm\": \"@ai-sdk/openai-compatible\", \"options\": {\"baseURL\": \"http://127.0.0.1:" +
                        std::to_string(llm.port) + "/v1\"}, \"models\": {\"m\": {\"tool_call\": true}}}}, \"model\": \"fake/m\", \"permission\": {\"edit\": \"ask\"}}");
    vfs::write_file("/phreq/repo/a.txt", "1\n2\n");
    vfs::write_file("/phreq/repo/src/main.c", "int x;\n");
    nxsh::Options o;
    o.cwd = "/phreq/repo";
    nxsh::Result g = nxsh::run("git init -q -b trunk && git config user.name t && git config user.email t@example.com && git add . && git commit -qm one && echo 3 >> a.txt", o);
    CHECK_EQ(g.exit_code, 0);
    Engine e;
    e.init("/phreq/data", "/");
    e.config().server_pairing = false;
    e.config().auto_approve = false;
    std::vector<std::string> notes;
    std::mutex nm;
    Server srv(e);
    srv.note = [&](const std::string& l) { std::lock_guard<std::mutex> lk(nm); notes.push_back(l); };
    int port = 0, st = 0;
    for (int p = 47941; p < 47961 && !port; p++)
        if (srv.start(p, "")) port = p;
    CHECK(port != 0);
    if (!port) return;
    auto get = [&](const std::string& path, const std::string& route, int want = 200) {
        Json j = Json::parse_or(api_call(port, "GET", path, "", "", &st));
        CHECK_EQ(st, want);
        if (st == want && !route.empty()) CHECK(sc.route(route, j));
        return j;
    };
    const std::string at = "location%5Bdirectory%5D=%2Fphreq%2Frepo";
    CHECK_EQ(get("/api/form?" + at, "GET /api/form")["data"].size(), (size_t)0);
    CHECK_EQ(get("/api/permission/request?" + at, "GET /api/permission/request")["data"].size(), (size_t)0);

    std::string sid = Json::parse_or(api_call(port, "POST", "/api/session", R"({"location":{"directory":"/phreq/repo"}})", "", &st))["data"]["id"].str();
    CHECK(!sid.empty());
    api_call(port, "POST", "/api/session/" + sid + "/prompt", R"({"text":"go"})", "", &st);
    CHECK_EQ(st, 200);
    Json forms;
    for (int i = 0; i < 100 && forms["data"].size() == 0; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        forms = get("/api/form?" + at, "GET /api/form");
    }
    CHECK_EQ(forms["data"].size(), (size_t)1);
    std::string fid = forms["data"][0]["id"].str();
    CHECK_EQ(forms["data"][0]["sessionID"].str(), sid);
    Json one = get("/api/session/" + sid + "/form/" + fid, "GET /api/session/{sessionID}/form/{formID}");
    CHECK_EQ(one["data"]["state"]["status"].str(), std::string("pending"));
    get("/api/session/" + sid + "/form/frm_none", "", 404);
    api_call(port, "POST", "/api/session/" + sid + "/form/" + fid + "/reply", R"({"answer":{"q0":"Blue"}})", "", &st);
    CHECK_EQ(st, 204);

    Json reqs;
    for (int i = 0; i < 100 && reqs["data"].size() == 0; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        reqs = get("/api/permission/request?" + at, "GET /api/permission/request");
    }
    CHECK_EQ(reqs["data"].size(), (size_t)1);
    CHECK_EQ(get("/api/form?" + at, "GET /api/form")["data"].size(), (size_t)0);
    std::string rid = reqs["data"][0]["id"].str();
    CHECK_EQ(get("/api/session/" + sid + "/permission/" + rid, "GET /api/session/{sessionID}/permission/{requestID}")["data"]["id"].str(), rid);
    get("/api/session/" + sid + "/permission/per_none", "", 404);
    api_call(port, "POST", "/api/session/" + sid + "/permission/" + rid + "/reply", R"({"decision":"once"})", "", &st);
    CHECK_EQ(st, 204);
    for (int i = 0; i < 100 && e.busy(sid); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(vfs::exists("/phreq/repo/new.txt"));

    // A side question's answer stays out of the chat (session.generate, and
    // the WebUI's own route), and a session starts again before a message.
    auto call_json = [&](const char* method, const std::string& path, const std::string& body) { return Json::parse_or(api_call(port, method, path, body, "", &st)); };
    SessionInfo then, after;
    e.session_copy(sid, then);
    Json gen = call_json("POST", "/api/session/" + sid + "/generate", R"({"prompt":"Which one?"})");
    CHECK_EQ(st, 200);
    CHECK(gen["data"]["text"].str() == "Blue." && gen["data"]["cost"].is_number() && gen["data"]["tokens"]["cache"]["read"].is_number());
    CHECK_EQ(gen["data"]["tokens"]["output"].integer(), (int64_t)2);
    CHECK_EQ(call_json("POST", "/session/" + sid + "/aside", R"({"prompt":"How long?"})")["text"].str(), std::string("*Two* lines."));
    call_json("POST", "/api/session/" + sid + "/generate", "{}");
    CHECK_EQ(st, 400);
    e.session_copy(sid, after);
    CHECK_EQ(after.messages.size(), then.messages.size());
    std::string fork = call_json("POST", "/session/" + sid + "/fork", "{\"before\":\"" + then.messages[1].id + "\"}")["id"].str();
    CHECK(e.session_copy(fork, after) && after.messages.size() == 1);
    // This year's figures, and the lists kept with the settings.
    e.flush_saves();
    Json year = call_json("GET", "/stats?from=0", "");
    CHECK(year["sessions"].integer() == 1 && year["active_days"].integer() == 1 && year["days"].size() == 1);
    Json marks = call_json("PATCH", "/config", "{\"favorite_models\":[\"fake/m\"],\"pinned_sessions\":[\"" + sid + "\"]}");
    marks = call_json("GET", "/config", "");
    CHECK(marks["favorite_models"].dump() == "[\"fake/m\"]" && marks["pinned_sessions"][0].str() == sid);
    CHECK(!Config::toggle(e.config().favorite_models, "fake/m") && e.config().favorite_models.empty());
    // Archived: out of the lists that ask for it, its time kept in the file,
    // and back once it is written in again.
    int64_t was = 0, now = 0;
    e.with_session(sid, [&](const SessionInfo& x) { was = x.updated; });
    call_json("PATCH", "/api/session/" + sid, "{\"archived\":true}");
    auto listed = [&](const std::string& query) {
        Json got = call_json("GET", "/api/session" + query, "");
        for (const auto& x : got["data"].elements())
            if (x["id"].str() == sid) return x["time"]["archived"].integer() > 0 ? 2 : 1;
        return 0;
    };
    CHECK_EQ(listed(""), 2);
    CHECK_EQ(listed("?archived=true"), 2);
    CHECK_EQ(listed("?archived=false"), 0);
    CHECK(call_json("GET", "/session?archived=false", "").dump().find(sid) == std::string::npos);
    CHECK(call_json("GET", "/session", "").dump().find(sid) != std::string::npos);
    e.flush_saves();
    SessionInfo kept;
    CHECK(e.sessions_store().load(sid, kept) && kept.archived > 0);
    e.with_session(sid, [&](const SessionInfo& x) { now = x.updated; });
    CHECK_EQ(now, was);
    call_json("PATCH", "/session/" + sid, "{\"archived\":false}");
    CHECK_EQ(listed("?archived=false"), 1);
    CHECK(e.archive_session(sid, true));
    PromptInput again;
    again.session_id = sid;
    again.text = "Still there?";
    CHECK(e.prompt(again));
    CHECK_EQ(listed("?archived=false"), 1);
    for (int i = 0; i < 100 && e.busy(sid); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(call_json("POST", "/reload", "").boolean());

    Json diff = get("/api/session/" + sid + "/diff", "GET /api/session/{sessionID}/diff");
    CHECK_EQ(diff["data"].size(), (size_t)1);
    CHECK_EQ(diff["data"][0]["file"].str(), std::string("new.txt"));
    CHECK_EQ(diff["data"][0]["status"].str(), std::string("added"));
    CHECK(contains(diff["data"][0]["patch"].str(), "+two"));
    CHECK(get("/api/session/" + sid + "/context", "GET /api/session/{sessionID}/context")["data"].size() >= 2);

    Json vcs = get("/api/vcs?" + at, "GET /api/vcs");
    CHECK_EQ(vcs["data"]["branch"]["current"].str(), std::string("trunk"));
    Json gs = get("/api/vcs/status?" + at, "GET /api/vcs/status");
    CHECK_EQ(gs["data"].size(), (size_t)2);
    Json gd = get("/api/vcs/diff?mode=working&" + at, "GET /api/vcs/diff");
    CHECK_EQ(gd["data"].size(), (size_t)2);
    for (const auto& f : gd["data"].elements())
        if (f["file"].str() == "a.txt") {
            CHECK_EQ(f["status"].str(), std::string("modified"));
            CHECK(starts_with(f["patch"].str(), "diff --git a/a.txt b/a.txt\n") && contains(f["patch"].str(), "\n+3\n"));
        }
    Json none = get("/api/vcs?location%5Bdirectory%5D=%2Fphreq%2Fdata", "GET /api/vcs");
    CHECK(!none["data"].has("provider"));

    Json found = get("/api/fs/find?query=MAIN&" + at, "GET /api/fs/find");
    CHECK_EQ(found["data"].dump(), std::string("[{\"path\":\"src/main.c\",\"type\":\"file\"}]"));
    CHECK_EQ(get("/api/fs/find?query=src&type=directory&" + at, "GET /api/fs/find")["data"].size(), (size_t)1);
    CHECK_EQ(get("/api/mcp", "GET /api/mcp")["data"].size(), (size_t)0);

    // A route that isn't here is noted, once, without the ids in it.
    get("/api/session/" + sid + "/nothing", "", 404);
    get("/api/session/" + sid + "/nothing", "", 404);
    {
        std::lock_guard<std::mutex> lk(nm);
        int n = 0;
        for (const auto& l : notes) n += contains(l, "a route that isn't here: GET /api/session/ses_…/nothing");
        CHECK_EQ(n, 1);
    }
    for (const auto& err : sc.errors) printf("    schema: %s\n", err.c_str());
    CHECK(sc.errors.empty());
    srv.stop();
    e.shutdown();
    vfs::remove_tree("/phreq");
}

// Questions are OpenCode's forms, permissions its permission requests,
// in the events and back.
TEST(api_v2_forms) {
    ApiSchemas sc;
    CHECK(sc.ok);
    if (!sc.ok) return;
    Engine e;
    e.init("/switch/OpenCodeNX", "/");
    apiv2::Stream st(e);
    std::vector<Json> out;
    Json q = Json::parse_or(R"({"id":"que_1","sessionID":"ses_f","messageID":"msg_1","callID":"c1","questions":[
        {"question":"Which colour?","header":"Colour","options":[{"label":"Red","description":"warm"},{"label":"Blue"}],"multiple":false},
        {"question":"Which days?","header":"Days","options":[{"label":"Mon"},{"label":"Tue"}],"multiple":true}]})");
    st.translate(Event{"question.asked", q}, out);
    st.translate(Event{"question.replied", Json::parse_or(R"({"sessionID":"ses_f","requestID":"que_1","answers":[["Blue"],["Mon","Tue"]]})")}, out);
    st.translate(Event{"permission.asked", Json::parse_or(R"({"id":"per_1","sessionID":"ses_f","messageID":"msg_1","callID":"c2","tool":"bash",
        "permission":"bash","patterns":["rm x"],"always":["rm *"],"title":"rm x","metadata":{},"time":1})")}, out);
    st.translate(Event{"permission.replied", Json::parse_or(R"({"sessionID":"ses_f","requestID":"per_1","reply":"once"})")}, out);
    CHECK_EQ(out.size(), (size_t)4);
    for (const auto& ev : out) CHECK(sc.event(ev));
    CHECK_EQ(out[0]["data"]["form"]["fields"][1]["type"].str(), std::string("multiselect"));
    CHECK_EQ(out[1]["data"]["answer"].dump(), std::string("{\"q0\":\"Blue\",\"q1\":[\"Mon\",\"Tue\"]}"));
    CHECK_EQ(out[2]["data"]["source"]["id"].str(), std::string("c2"));
    Json back = apiv2::answers_of(q["questions"], Json::parse_or(R"({"q0":"Red","q1":["Tue"]})"));
    CHECK_EQ(back.dump(), std::string("[[\"Red\"],[\"Tue\"]]"));
    for (const auto& err : sc.errors) printf("    schema: %s\n", err.c_str());
}
