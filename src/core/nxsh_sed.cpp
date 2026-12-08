// nxsh_sed.cpp — GNU sed 4.9 for nxsh.
//
// A port by hand of GNU sed's sources (sed/sed.c, compile.c, execute.c,
// debug.c — Copyright (C) 1989-2022 Free Software Foundation, Inc., GPLv3 or
// later, as is OpenCodeNX): the same options (-n -e -f -E -r -i[SUF] -s -z -u
// -l N --posix --sandbox --debug), every command (s y d D p P n N g G h H x
// b t T : = l q Q a i c r R w W e F z v { }), every address form (N, $,
// /re/I M, \%re%, first~step, addr,+N, addr,~N, 0,/re/), hold space, the
// append queue, the missing-newline rules, and the same error messages and
// exit statuses. The script is read character by character as compile.c
// reads it, so that errors name the same character. Regular expressions are
// nxsh_regex's, which reads them as glibc does.
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

namespace {

struct Quit {
    int code;
};

// glibc's strverscmp, for `v VERSION`.
int strverscmp_like(const std::string& a, const std::string& b) {
    enum { S_N = 0, S_I = 3, S_F = 6, S_Z = 9, CMP = 2, LEN = 3 };
    static const unsigned char next_state[] = {S_N, S_I, S_Z, S_N, S_I, S_I, S_N, S_F, S_F, S_N, S_F, S_Z};
    static const signed char result_type[] = {
        CMP, CMP, CMP, CMP, LEN, CMP, CMP, CMP, CMP,   // S_N
        CMP, -1,  -1,  +1,  LEN, LEN, +1,  LEN, LEN,   // S_I
        CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP,   // S_F
        CMP, +1,  +1,  -1,  CMP, CMP, -1,  CMP, CMP,   // S_Z
    };
    const unsigned char* p1 = (const unsigned char*)a.c_str();
    const unsigned char* p2 = (const unsigned char*)b.c_str();
    auto dig = [](unsigned char ch) { return ch >= '0' && ch <= '9'; };
    unsigned char c1 = *p1++, c2 = *p2++;
    int state = S_N + ((c1 == '0') + dig(c1));
    int diff;
    while ((diff = c1 - c2) == 0) {
        if (c1 == '\0') return diff;
        state = next_state[state];
        c1 = *p1++;
        c2 = *p2++;
        state += (c1 == '0') + dig(c1);
    }
    state = result_type[state * 3 + ((c2 == '0') + dig(c2))];
    switch (state) {
        case CMP: return diff;
        case LEN:
            while (dig(*p1++))
                if (!dig(*p2++)) return 1;
            return dig(*p2) ? -1 : diff;
        default: return state;
    }
}

enum Posix { POSIXLY_EXTENDED, POSIXLY_CORRECT, POSIXLY_BASIC };
enum AddrType { ADDR_IS_NULL, ADDR_IS_REGEX, ADDR_IS_NUM, ADDR_IS_NUM_MOD, ADDR_IS_STEP, ADDR_IS_STEP_MOD, ADDR_IS_LAST };
enum RangeState { RANGE_INACTIVE, RANGE_ACTIVE, RANGE_CLOSED };
enum ReplType { REPL_ASIS = 0, REPL_UPPERCASE = 1, REPL_LOWERCASE = 2, REPL_UPPERCASE_FIRST = 4, REPL_LOWERCASE_FIRST = 8 };
const int REPL_MODIFIERS = REPL_UPPERCASE_FIRST | REPL_LOWERCASE_FIRST;
enum TextType { TEXT_BUFFER, TEXT_REPLACEMENT, TEXT_REGEX };
enum ReFlags { RE_ICASE = 2, RE_NEWLINE = 4 };   // glibc's REG_ICASE and REG_NEWLINE, as sed keeps them
enum OutKind { K_FILE, K_STDOUT, K_STDERR, K_STDIN };
const int kEOF = -1;

const char* const kUsage =
    "Usage: sed [OPTION]... {script-only-if-no-other-script} [input-file]...\n"
    "\n"
    "  -n, --quiet, --silent\n"
    "                 suppress automatic printing of pattern space\n"
    "      --debug\n"
    "                 annotate program execution\n"
    "  -e script, --expression=script\n"
    "                 add the script to the commands to be executed\n"
    "  -f script-file, --file=script-file\n"
    "                 add the contents of script-file to the commands to be executed\n"
    "  --follow-symlinks\n"
    "                 follow symlinks when processing in place\n"
    "  -i[SUFFIX], --in-place[=SUFFIX]\n"
    "                 edit files in place (makes backup if SUFFIX supplied)\n"
    "  -l N, --line-length=N\n"
    "                 specify the desired line-wrap length for the `l' command\n"
    "  --posix\n"
    "                 disable all GNU extensions.\n"
    "  -E, -r, --regexp-extended\n"
    "                 use extended regular expressions in the script\n"
    "                 (for portability use POSIX -E).\n"
    "  -s, --separate\n"
    "                 consider files as separate rather than as a single,\n"
    "                 continuous long stream.\n"
    "      --sandbox\n"
    "                 operate in sandbox mode (disable e/r/w commands).\n"
    "  -u, --unbuffered\n"
    "                 load minimal amounts of data from the input files and flush\n"
    "                 the output buffers more often\n"
    "  -z, --null-data\n"
    "                 separate lines by NUL characters\n"
    "      --help     display this help and exit\n"
    "      --version  output version information and exit\n"
    "\n"
    "If no -e, --expression, -f, or --file option is given, then the first\n"
    "non-option argument is taken as the sed script to interpret.  All\n"
    "remaining arguments are names of input files; if no input files are\n"
    "specified, then the standard input is read.\n"
    "\n"
    "GNU sed home page: <https://www.gnu.org/software/sed/>.\n"
    "General help using GNU software: <https://www.gnu.org/gethelp/>.\n";

const char* const kVersion =
    "sed (GNU sed) 4.9\n"
    "Copyright (C) 2022 Free Software Foundation, Inc.\n"
    "License GPLv3+: GNU GPL version 3 or later <https://gnu.org/licenses/gpl.html>.\n"
    "This is free software: you are free to change and redistribute it.\n"
    "There is NO WARRANTY, to the extent permitted by law.\n"
    "\n"
    "Written by Jay Fenlason, Tom Lord, Ken Pizzini,\n"
    "Paolo Bonzini, Jim Meyering, and Assaf Gordon.\n"
    "\n"
    "This sed program was built without SELinux support.\n"
    "\n"
    "GNU sed home page: <https://www.gnu.org/software/sed/>.\n"
    "General help using GNU software: <https://www.gnu.org/gethelp/>.\n"
    "E-mail bug reports to: <bug-sed@gnu.org>.\n";

// compile.c's messages.
const char* const BAD_BANG = "multiple `!'s";
const char* const BAD_COMMA = "unexpected `,'";
const char* const BAD_STEP = "invalid usage of +N or ~N as first address";
const char* const EXCESS_OPEN_BRACE = "unmatched `{'";
const char* const EXCESS_CLOSE_BRACE = "unexpected `}'";
const char* const EXCESS_JUNK = "extra characters after command";
const char* const EXPECTED_SLASH = "expected \\ after `a', `c' or `i'";
const char* const NO_CLOSE_BRACE_ADDR = "`}' doesn't want any addresses";
const char* const NO_COLON_ADDR = ": doesn't want any addresses";
const char* const NO_SHARP_ADDR = "comments don't accept any addresses";
const char* const NO_COMMAND = "missing command";
const char* const ONE_ADDR = "command only uses one address";
const char* const UNTERM_ADDR_RE = "unterminated address regex";
const char* const UNTERM_S_CMD = "unterminated `s' command";
const char* const UNTERM_Y_CMD = "unterminated `y' command";
const char* const UNKNOWN_S_OPT = "unknown option to `s'";
const char* const EXCESS_P_OPT = "multiple `p' options to `s' command";
const char* const EXCESS_G_OPT = "multiple `g' options to `s' command";
const char* const EXCESS_N_OPT = "multiple number options to `s' command";
const char* const ZERO_N_OPT = "number option to `s' command may not be zero";
const char* const Y_CMD_LEN = "strings for `y' command are different lengths";
const char* const BAD_DELIM = "delimiter character is not a single-byte character";
const char* const ANCIENT_VERSION = "expected newer version of sed";
const char* const INVALID_LINE_0 = "invalid usage of line address 0";
const char* const INCOMPLETE_CMD = "incomplete command";
const char* const COLON_LACKS_LABEL = "\":\" lacks a label";
const char* const RECURSIVE_ESCAPE_C = "recursive escaping after \\c not allowed";
const char* const DISALLOWED_CMD = "e/r/w commands disabled in sandbox mode";
const char* const MISSING_FILENAME = "missing filename in r/R/w/W commands";

struct SedRegex {
    Regex re;
    std::string text;   // after \n, \t… were read (for --debug)
    int flags = 0;
};

struct Addr {
    AddrType type = ADDR_IS_NULL;
    unsigned long number = ~0ul;
    unsigned long step = 0;
    SedRegex* rx = nullptr;   // nullptr with ADDR_IS_REGEX: the last regex used
};

struct Output {
    std::string name;
    bool missing_newline = false;
    OutKind kind = K_FILE;
    bool open = false;       // the file could be opened
    bool is_dir = false;     // R: a directory opens, but reading it fails
    std::string data;        // w: what was written; R: the file's contents
    size_t rpos = 0;         // R: how far it has been read
};

struct Replacement {
    std::string prefix;
    int subst_id = -1;
    int type = REPL_ASIS;
};

struct Subst {
    SedRegex* rx = nullptr;
    std::vector<Replacement> repl;
    int max_id = 0;
    bool global = false;
    int print = 0;   // 1: before e, 2: after
    bool eval = false;
    unsigned long numb = 0;
    Output* outf = nullptr;
};

struct TextBuf {
    bool set = false;   // compile.c leaves text NULL when nothing followed the command
    std::string text;
};

struct Command {
    std::unique_ptr<Addr> a1, a2;
    RangeState range_state = RANGE_INACTIVE;
    bool addr_bang = false;
    char cmd = 0;
    TextBuf txt;               // a i c e
    int int_arg = -1;          // l L q Q
    size_t jump_index = 0;     // { b t T
    std::string fname;         // r
    bool append = true;        // r (false: 0r, before the first line)
    Output* outf = nullptr;    // w W
    Output* inf = nullptr;     // R
    Subst* sub = nullptr;      // s
    unsigned char translate[256];
    std::vector<std::pair<std::string, std::string>> translatemb;
    std::string label_name;    // :
};

struct ErrInfo {
    bool named = false;   // a -f file (else a -e string)
    std::string name;
    unsigned long line = 0;
    unsigned long string_expr_count = 0;
};

struct Label {
    size_t v_index;
    std::string name;
    ErrInfo err;
};

struct Line {
    std::string s;
    bool chomped = true;
};

class Sed {
public:
    explicit Sed(Cmd& c) : c_(c) {}
    int main();

private:
    Cmd& c_;

    // ── Options ──
    bool no_default_output = false, separate_files = false, sandbox = false, debug = false;
    bool extended = false, utf8 = false;
    int posixicity = POSIXLY_EXTENDED;
    char buffer_delimiter = '\n';
    long lcmd_out_line_len = 70;
    bool in_place = false;
    std::string in_place_extension;
    bool stdin_used = false;   // -f - read it

    // ── The program ──
    std::vector<Command> prog;
    std::deque<SedRegex> regexes;
    std::deque<Subst> substs;
    std::deque<Output> files;
    std::vector<Output*> file_read, file_write;
    Output special_stdin = special("/dev/stdin", K_STDIN), special_stdout = special("/dev/stdout", K_STDOUT),
        special_stderr = special("/dev/stderr", K_STDERR);
    static Output special(const char* name, OutKind kind) {
        Output o;
        o.name = name;
        o.kind = kind;
        return o;
    }
    std::vector<Label> blocks, labels, jumps;

    // ── Reading the script ──
    const std::string* prog_text = nullptr;
    size_t prog_cur = 0;
    bool prog_is_string = false;
    ErrInfo cur_input;
    unsigned long string_expr_count = 0;
    bool first_script = true;
    bool has_pending = false;
    std::string pending_text;
    size_t old_text_idx = 0;
    TextBuf* old_text_local = nullptr;

    // ── Running ──
    Line line, hold, s_accum;
    bool replaced = false;
    Output output_file;
    std::string inplace_data;
    struct Append {
        bool has_text = false;
        std::string text;
        std::string fname;
        bool has_fname = false;
    };
    std::vector<Append> append_queue;
    const SedRegex* regex_last = nullptr;
    std::vector<long> regs;
    // Input.
    std::vector<std::string> file_list;
    size_t next_file = 0;
    bool reset_at_next_file = true;
    int bad_count = 0;
    bool in_open = false;       // a file is open (GNU's fp != NULL)
    std::string in_name;        // its name as given ("-" for stdin)
    std::string in_data;
    size_t in_pos = 0;
    unsigned long line_number = 0;
    int debug_level = 0;

    // ── Small helpers ──
    void err(const std::string& s) { live_err(c_, s); }
    [[noreturn]] void bad_prog(const std::string& why) {
        std::string msg;
        if (cur_input.named)
            msg = "sed: file " + cur_input.name + " line " + std::to_string(cur_input.line) + ": " + why + "\n";
        else
            msg = "sed: -e expression #" + std::to_string(cur_input.string_expr_count) + ", char " +
                  std::to_string(prog_is_string ? prog_cur : 0) + ": " + why + "\n";
        err(msg);
        throw Quit{1};
    }
    [[noreturn]] void panic(const std::string& msg) {
        err("sed: " + msg + "\n");
        throw Quit{4};
    }
    [[noreturn]] void usage(int status) {
        if (status) {
            err(kUsage);
        } else {
            c_.out += kUsage;
            c_.out += "E-mail bug reports to: <bug-sed@gnu.org>.\n";
        }
        throw Quit{status};
    }
    std::string env(const char* name) const { return c_.sh->get(name); }

    // ── compile.c ──
    int inchar();
    void savchar(int ch);
    int in_nonblank();
    void read_end_of_cmd();
    unsigned long in_integer(int ch);
    std::string read_filename();
    Output* get_openfile(std::vector<Output*>& list, bool write, bool fail);
    bool snarf_char_class(std::string& b, int& ch);
    bool match_slash(int slash, bool regex, std::string& b);
    int mark_subst_opts(Subst& cmd);
    std::string read_label();
    void setup_replacement(Subst& sub, std::string text);
    void read_text(TextBuf* buf, int leadin_ch);
    bool compile_address(Addr& addr, int ch);
    void compile_program();
    size_t normalize_text(std::string& buf, TextType buftype);
    void compile_string(const std::string& str);
    void compile_file(const std::string& name);
    void check_final_program();
    SedRegex* compile_regex(std::string b, int flags, int needed_sub);
    void check_brackets(const std::string& re);

    // ── execute.c ──
    void write_to(Output* o, const char* s, size_t n);
    void output_missing_newline(Output* o);
    void output_line(const char* text, size_t len, bool nl, Output* o);
    void dump_append_queue();
    void print_file(const std::string& name, Output* o);
    bool read_file_line();
    void open_next_file(const std::string& name);
    void closedown();
    void reset_addresses();
    bool read_pattern_space(bool append);
    bool last_file_with_data_p();
    bool test_eof();
    bool match_regex(const SedRegex* rx, const std::string& buf, size_t start, bool want_regs);
    bool match_an_address_p(Addr* a);
    bool match_address_p(Command& cmd);
    void do_list(long line_len);
    void str_append_modified(std::string& to, const char* s, size_t n, int type);
    void append_replacement(std::string& buf, const Subst& sub);
    void do_subst(const Subst& sub);
    void translate_mb(const Command& cmd);
    int execute_program();
    int process_files();
    std::string run_command(const std::string& cmd);
    bool read_whole(const std::string& name, std::string& data, std::string& why, bool& is_dir);

    // ── debug.c ──
    void debug_char(std::string& o, char ch);
    void debug_regex(std::string& o, const SedRegex* rx);
    void debug_flags(std::string& o, const SedRegex* rx, bool addr);
    void debug_addr(std::string& o, const Addr* a);
    void debug_command(const Command& sc);
    void debug_program();
    void debug_line(const Line& ln, bool is_hold);
};

// ─── Reading the script (compile.c) ──────────────────────────────────────────

int Sed::inchar() {
    int ch = kEOF;
    if (prog_text && prog_cur < prog_text->size()) ch = (unsigned char)(*prog_text)[prog_cur++];
    if (ch == '\n') ++cur_input.line;
    return ch;
}

void Sed::savchar(int ch) {
    if (ch == kEOF) return;
    if (ch == '\n' && cur_input.line > 0) --cur_input.line;
    if (prog_cur > 0) prog_cur--;
}

int Sed::in_nonblank() {
    int ch;
    do ch = inchar();
    while (ch == ' ' || ch == '\t');
    return ch;
}

void Sed::read_end_of_cmd() {
    int ch = in_nonblank();
    if (ch == '}' || ch == '#') savchar(ch);
    else if (ch != kEOF && ch != '\n' && ch != ';') bad_prog(EXCESS_JUNK);
}

unsigned long Sed::in_integer(int ch) {
    unsigned long num = 0;
    while (ch >= '0' && ch <= '9') {
        num = num * 10 + (unsigned long)(ch - '0');
        ch = inchar();
    }
    savchar(ch);
    return num;
}

std::string Sed::read_filename() {
    if (sandbox) bad_prog(DISALLOWED_CMD);
    std::string b;
    int ch = in_nonblank();
    while (ch != kEOF && ch != '\n') {
        b += (char)ch;
        ch = inchar();
    }
    return b;
}

bool Sed::read_whole(const std::string& name, std::string& data, std::string& why, bool& is_dir) {
    is_dir = false;
    if (name == "/dev/stdin") {
        data = stdin_used ? std::string() : *c_.in;
        return true;
    }
    if (name == "/dev/null") {
        data.clear();
        return true;
    }
    std::string p = c_.path(name);
    vfs::Stat st = vfs::stat(p);
    if (!st.exists) {
        why = "No such file or directory";
        return false;
    }
    if (st.is_dir) {
        is_dir = true;
        why = "Is a directory";
        return false;
    }
    if (!vfs::read_file(p, data, (size_t)-1, &why)) return false;
    return true;
}

Output* Sed::get_openfile(std::vector<Output*>& list, bool write, bool fail) {
    std::string name = read_filename();
    if (name.empty()) bad_prog(MISSING_FILENAME);
    Output* p = nullptr;
    for (Output* o : list)
        if (o->name == name) p = o;
    if (posixicity == POSIXLY_EXTENDED) {
        if (name == "/dev/stdin") return &special_stdin;
        if (name == "/dev/stdout") return &special_stdout;
        if (name == "/dev/stderr") return &special_stderr;
    }
    if (!p) {
        files.push_back(Output());
        p = &files.back();
        p->name = name;
        if (write) {
            // fopen(name, "w") at once: the file is emptied (made) even if nothing is written.
            if (name == "/dev/null") {
                p->open = true;
            } else {
                std::string vp = c_.path(name), e;
                // fopen makes no folders.
                std::string parent = vp.substr(0, vp.find_last_of('/'));
                if (!parent.empty() && !vfs::is_dir(parent)) {
                    if (fail) panic("couldn't open file " + name + ": No such file or directory");
                    list.push_back(p);
                    return p;
                }
                c_.before_write(vp);
                p->open = vfs::write_file(vp, "", false, &e);
                if (!p->open && fail) panic("couldn't open file " + name + ": " + e);
            }
        } else {
            std::string why;
            p->open = read_whole(name, p->data, why, p->is_dir);
        }
        list.push_back(p);
    }
    return p;
}

// Copies a bracket expression into b (compile.c's snarf_char_class); ch gets
// the character it stopped at.
bool Sed::snarf_char_class(std::string& b, int& ch) {
    int state = 0, delim = 0;
    ch = inchar();
    if (ch == '^') {
        b += (char)ch;
        ch = inchar();
    }
    if (ch == ']') {
        b += (char)ch;
        ch = inchar();
    }
    for (;; b += (char)ch, ch = inchar()) {
        switch (ch) {
            case kEOF:
            case '\n': return false;
            case '.':
            case ':':
            case '=':
                if (state == 1) {
                    delim = ch;
                    state = 2;
                } else if (state == 2 && ch == delim) {
                    state = 3;
                } else {
                    break;
                }
                continue;
            case '[':
                if (state == 0) state = 1;
                continue;
            case ']':
                if (state == 0 || state == 1) return true;
                if (state == 3) state = 0;
                break;
            default: break;
        }
        state &= ~1;
    }
}

bool Sed::match_slash(int slash, bool regex, std::string& b) {
    if (utf8 && slash >= 0xC2 && slash <= 0xF4) bad_prog(BAD_DELIM);
    b.clear();
    int ch;
    while ((ch = inchar()) != kEOF && ch != '\n') {
        if (ch == slash) return true;
        if (ch == '\\') {
            ch = inchar();
            if (ch == kEOF) break;
            if (ch != '\n' && (ch != slash || (!regex && ch == '&'))) b += '\\';
        } else if (ch == '[' && regex) {
            b += (char)ch;
            if (!snarf_char_class(b, ch)) break;
        }
        b += (char)ch;
    }
    if (ch == '\n') savchar(ch);   // for the right line number in the message
    return false;
}

int Sed::mark_subst_opts(Subst& cmd) {
    int flags = 0;
    for (;;) {
        int ch = in_nonblank();
        switch (ch) {
            case 'i':
            case 'I':
                if (posixicity == POSIXLY_BASIC) bad_prog(UNKNOWN_S_OPT);
                flags |= RE_ICASE;
                break;
            case 'm':
            case 'M':
                if (posixicity == POSIXLY_BASIC) bad_prog(UNKNOWN_S_OPT);
                flags |= RE_NEWLINE;
                break;
            case 'e':
                if (posixicity == POSIXLY_BASIC) bad_prog(UNKNOWN_S_OPT);
                cmd.eval = true;
                break;
            case 'p':
                if (cmd.print) bad_prog(EXCESS_P_OPT);
                cmd.print |= (1 << (cmd.eval ? 1 : 0));
                break;
            case 'g':
                if (cmd.global) bad_prog(EXCESS_G_OPT);
                cmd.global = true;
                break;
            case 'w':
                cmd.outf = get_openfile(file_write, true, true);
                return flags;
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                if (cmd.numb) bad_prog(EXCESS_N_OPT);
                cmd.numb = in_integer(ch);
                if (!cmd.numb) bad_prog(ZERO_N_OPT);
                break;
            case '}':
            case '#':
                savchar(ch);
                return flags;
            case kEOF:
            case '\n':
            case ';': return flags;
            case '\r':
                if (inchar() == '\n') return flags;
                bad_prog(UNKNOWN_S_OPT);
            default: bad_prog(UNKNOWN_S_OPT);
        }
    }
}

std::string Sed::read_label() {
    std::string b;
    int ch = in_nonblank();
    while (ch != kEOF && ch != '\n' && ch != ' ' && ch != '\t' && ch != ';' && ch != '}' && ch != '#') {
        b += (char)ch;
        ch = inchar();
    }
    savchar(ch);
    return b;
}

void Sed::setup_replacement(Subst& sub, std::string text) {
    sub.max_id = 0;
    size_t length = normalize_text(text, TEXT_REPLACEMENT);
    text.resize(length);
    int repl_type = REPL_ASIS, save_type = REPL_ASIS;
    std::vector<Replacement>& out = sub.repl;
    out.clear();
    size_t base = 0;
    for (size_t p = 0; p < text.size(); ++p) {
        if (text[p] == '\\') {
            // Some literal text may come before the backslash.
            Replacement r;
            r.prefix = text.substr(base, p - base);
            r.type = repl_type;
            out.push_back(r);
            Replacement& tail = out.back();
            repl_type = save_type;
            ++p;
            if (p == text.size()) {
                tail.prefix += '\\';
            } else if (posixicity == POSIXLY_BASIC && !(text[p] >= '0' && text[p] <= '9')) {
                tail.prefix += text[p];
            } else {
                switch (text[p]) {
                    case '0': case '1': case '2': case '3': case '4':
                    case '5': case '6': case '7': case '8': case '9':
                        tail.subst_id = text[p] - '0';
                        if (sub.max_id < tail.subst_id) sub.max_id = tail.subst_id;
                        break;
                    case 'L':
                        repl_type = REPL_LOWERCASE;
                        save_type = REPL_LOWERCASE;
                        break;
                    case 'U':
                        repl_type = REPL_UPPERCASE;
                        save_type = REPL_UPPERCASE;
                        break;
                    case 'E':
                        repl_type = REPL_ASIS;
                        save_type = REPL_ASIS;
                        break;
                    case 'l':
                        save_type = repl_type;
                        repl_type |= REPL_LOWERCASE_FIRST;
                        break;
                    case 'u':
                        save_type = repl_type;
                        repl_type |= REPL_UPPERCASE_FIRST;
                        break;
                    default: tail.prefix += text[p];
                }
            }
            base = p + 1;
        } else if (text[p] == '&') {
            Replacement r;
            r.prefix = text.substr(base, p - base);
            r.type = repl_type;
            r.subst_id = 0;
            out.push_back(r);
            repl_type = save_type;
            base = p + 1;
        }
    }
    if (base < text.size()) {
        Replacement r;
        r.prefix = text.substr(base);
        r.type = repl_type;
        out.push_back(r);
    }
}

void Sed::read_text(TextBuf* buf, int leadin_ch) {
    if (buf) {
        pending_text.clear();
        has_pending = true;
        buf->set = false;
        buf->text.clear();
        old_text_local = buf;
        old_text_idx = prog.size();
    }
    if (leadin_ch == kEOF) return;
    if (leadin_ch != '\n') pending_text += (char)leadin_ch;
    int ch = inchar();
    while (ch != kEOF && ch != '\n') {
        if (ch == '\\') {
            ch = inchar();
            if (ch != kEOF) pending_text += '\\';
        }
        if (ch == kEOF) {
            pending_text += '\n';
            return;   // goes on in the next -e
        }
        pending_text += (char)ch;
        ch = inchar();
    }
    pending_text += '\n';
    TextBuf* dst = buf ? buf : old_text_local ? old_text_local : &prog[old_text_idx].txt;
    std::string t = pending_text;
    t.resize(normalize_text(t, TEXT_BUFFER));
    dst->text = t;
    dst->set = true;
    pending_text.clear();
    has_pending = false;
}

bool Sed::compile_address(Addr& addr, int ch) {
    addr.type = ADDR_IS_NULL;
    addr.step = 0;
    addr.number = ~0ul;
    addr.rx = nullptr;
    if (ch == '/' || ch == '\\') {
        int flags = 0;
        addr.type = ADDR_IS_REGEX;
        if (ch == '\\') ch = inchar();
        std::string b;
        if (!match_slash(ch, true, b)) bad_prog(UNTERM_ADDR_RE);
        for (;;) {
            ch = in_nonblank();
            if (posixicity != POSIXLY_BASIC && ch == 'I') {
                flags |= RE_ICASE;
            } else if (posixicity != POSIXLY_BASIC && ch == 'M') {
                flags |= RE_NEWLINE;
            } else {
                savchar(ch);
                addr.rx = compile_regex(b, flags, 0);
                return true;
            }
        }
    } else if (ch >= '0' && ch <= '9') {
        addr.number = in_integer(ch);
        addr.type = ADDR_IS_NUM;
        ch = in_nonblank();
        if (ch != '~' || posixicity == POSIXLY_BASIC) {
            savchar(ch);
        } else {
            unsigned long step = in_integer(in_nonblank());
            if (step > 0) {
                addr.step = step;
                addr.type = ADDR_IS_NUM_MOD;
            }
        }
    } else if ((ch == '+' || ch == '~') && posixicity != POSIXLY_BASIC) {
        addr.step = in_integer(in_nonblank());
        if (addr.step == 0)
            ;   // ADDR_IS_NULL: the range ends on the next line
        else if (ch == '+') addr.type = ADDR_IS_STEP;
        else addr.type = ADDR_IS_STEP_MOD;
    } else if (ch == '$') {
        addr.type = ADDR_IS_LAST;
    } else {
        return false;
    }
    return true;
}

void Sed::compile_program() {
    if (has_pending) read_text(nullptr, '\n');
    for (;;) {
        int ch;
        while ((ch = inchar()) == ';' || (ch != kEOF && isspace(ch)))
            ;
        if (ch == kEOF) break;
        Command cmd;
        Addr a;
        if (compile_address(a, ch)) {
            if (a.type == ADDR_IS_STEP || a.type == ADDR_IS_STEP_MOD) bad_prog(BAD_STEP);
            cmd.a1 = std::make_unique<Addr>(a);
            ch = in_nonblank();
            if (ch == ',') {
                if (!compile_address(a, in_nonblank())) bad_prog(BAD_COMMA);
                cmd.a2 = std::make_unique<Addr>(a);
                ch = in_nonblank();
            }
            if ((cmd.a1->type == ADDR_IS_NUM && cmd.a1->number == 0) &&
                ((!cmd.a2 && ch != 'r') || (cmd.a2 && cmd.a2->type != ADDR_IS_REGEX) || posixicity == POSIXLY_BASIC))
                bad_prog(INVALID_LINE_0);
        }
        if (ch == '!') {
            cmd.addr_bang = true;
            ch = in_nonblank();
            if (ch == '!') bad_prog(BAD_BANG);
        }
        // No GNU commands with --posix, and some take one address only.
        if (posixicity == POSIXLY_BASIC) {
            switch (ch) {
                case 'e': case 'F': case 'v': case 'z': case 'L': case 'Q': case 'T': case 'R': case 'W':
                    bad_prog(std::string("unknown command: `") + (char)ch + "'");
                case 'a': case 'i': case 'l': case '=': case 'r':
                    if (cmd.a2) bad_prog(ONE_ADDR);
                    break;
                default: break;
            }
        }
        cmd.cmd = (char)ch;
        switch (ch) {
            case '#': {
                if (cmd.a1) bad_prog(NO_SHARP_ADDR);
                ch = inchar();
                if (ch == 'n' && first_script && cur_input.line < 2 && prog_cur == 2) no_default_output = true;
                while (ch != kEOF && ch != '\n') ch = inchar();
                continue;
            }
            case 'v': {
                std::string version = read_label();
                const std::string cmp = version.empty() ? "4.0" : version;
                if (strverscmp_like(cmp, "4.9") > 0) bad_prog(ANCIENT_VERSION);
                posixicity = POSIXLY_EXTENDED;
                continue;
            }
            case '{':
                blocks.push_back(Label{prog.size(), std::string(), cur_input});
                cmd.addr_bang = !cmd.addr_bang;
                break;
            case '}':
                if (blocks.empty()) bad_prog(EXCESS_CLOSE_BRACE);
                if (cmd.a1) bad_prog(NO_CLOSE_BRACE_ADDR);
                read_end_of_cmd();
                prog[blocks.back().v_index].jump_index = prog.size();
                blocks.pop_back();
                break;
            case 'e':
                if (sandbox) bad_prog(DISALLOWED_CMD);
                ch = in_nonblank();
                if (ch == kEOF || ch == '\n') {
                    cmd.txt.set = false;
                    cmd.txt.text.clear();
                    break;
                }
                goto read_text_to_slash;
            case 'a':
            case 'i':
            case 'c':
                ch = in_nonblank();
            read_text_to_slash:
                if (ch == kEOF) bad_prog(EXPECTED_SLASH);
                if (ch == '\\') {
                    ch = inchar();
                } else {
                    if (posixicity == POSIXLY_BASIC) bad_prog(EXPECTED_SLASH);
                    savchar(ch);
                    ch = '\n';
                }
                read_text(&cmd.txt, ch);
                break;
            case ':': {
                if (cmd.a1) bad_prog(NO_COLON_ADDR);
                std::string label = read_label();
                if (label.empty()) bad_prog(COLON_LACKS_LABEL);
                labels.push_back(Label{prog.size(), label, ErrInfo()});
                cmd.label_name = label;
                break;
            }
            case 'T':
            case 'b':
            case 't': jumps.push_back(Label{prog.size(), read_label(), ErrInfo()}); break;
            case 'Q':
            case 'q':
                if (cmd.a2) bad_prog(ONE_ADDR);
                [[fallthrough]];
            case 'L':
            case 'l':
                ch = in_nonblank();
                if (ch >= '0' && ch <= '9' && posixicity != POSIXLY_BASIC) {
                    cmd.int_arg = (int)in_integer(ch);
                } else {
                    cmd.int_arg = -1;
                    savchar(ch);
                }
                read_end_of_cmd();
                break;
            case '=': case 'd': case 'D': case 'F': case 'g': case 'G': case 'h': case 'H':
            case 'n': case 'N': case 'p': case 'P': case 'z': case 'x':
                read_end_of_cmd();
                break;
            case 'r': {
                std::string b = read_filename();
                if (b.empty()) bad_prog(MISSING_FILENAME);
                cmd.fname = b;
                // 0rFILE: the file comes before the first line.
                if (cmd.a1 && cmd.a1->type == ADDR_IS_NUM && cmd.a1->number == 0 && !cmd.a2) {
                    cmd.a1->number = 1;
                    cmd.append = false;
                } else {
                    cmd.append = true;
                }
                break;
            }
            case 'R': cmd.inf = get_openfile(file_read, false, false); break;
            case 'W':
            case 'w': cmd.outf = get_openfile(file_write, true, true); break;
            case 's': {
                int slash = inchar();
                std::string b, b2;
                if (!match_slash(slash, true, b)) bad_prog(UNTERM_S_CMD);
                if (!match_slash(slash, false, b2)) bad_prog(UNTERM_S_CMD);
                substs.push_back(Subst());
                Subst& sub = substs.back();
                cmd.sub = &sub;
                setup_replacement(sub, b2);
                int flags = mark_subst_opts(sub);
                sub.rx = compile_regex(b, flags, sub.max_id + 1);
                if (sub.eval && sandbox) bad_prog(DISALLOWED_CMD);
                break;
            }
            case 'y': {
                int slash = inchar();
                std::string b, b2;
                if (!match_slash(slash, false, b)) bad_prog(UNTERM_Y_CMD);
                size_t len = normalize_text(b, TEXT_BUFFER);
                b.resize(len);
                if (!match_slash(slash, false, b2)) bad_prog(UNTERM_Y_CMD);
                size_t dest_len = normalize_text(b2, TEXT_BUFFER);
                b2.resize(dest_len);
                if (utf8) {
                    auto chars = [](const std::string& s) {
                        std::vector<std::string> v;
                        for (size_t i = 0; i < s.size();) {
                            uint32_t cp;
                            int l = utf8_decode((const unsigned char*)s.data() + i, s.size() - i, cp);
                            if (l <= 0) l = 1;
                            v.push_back(s.substr(i, (size_t)l));
                            i += (size_t)l;
                        }
                        return v;
                    };
                    auto src = chars(b), dst = chars(b2);
                    for (size_t i = 0; i < src.size(); i++) {
                        if (i >= dst.size()) bad_prog(Y_CMD_LEN);
                        cmd.translatemb.push_back({src[i], dst[i]});
                    }
                    if (src.size() != dst.size()) bad_prog(Y_CMD_LEN);
                } else {
                    if (len != dest_len) bad_prog(Y_CMD_LEN);
                    for (int k = 0; k < 256; k++) cmd.translate[k] = (unsigned char)k;
                    for (size_t k = 0; k < len; k++) cmd.translate[(unsigned char)b[k]] = (unsigned char)b2[k];
                }
                read_end_of_cmd();
                break;
            }
            case kEOF: bad_prog(NO_COMMAND);
            default: bad_prog(std::string("unknown command: `") + (char)ch + "'");
        }
        prog.push_back(std::move(cmd));
        if (old_text_local == &cmd.txt) old_text_local = nullptr;   // it lives in prog now
    }
    if (posixicity == POSIXLY_BASIC && has_pending) bad_prog(INCOMPLETE_CMD);
}

size_t Sed::normalize_text(std::string& buf, TextType buftype) {
    // \a \f \n \r \t \v, \dNNN \oNNN \xHH, \cX; other escapes pass on (but
    // lose their backslash in a/i/c and y text).
    size_t p = 0, q = 0, bufend = buf.size();
    int bracket_state = 0;
    auto convert = [&](int base) {
        // compile.c's convert_number: p is at the d/o/x.
        int n = 0, max = 1;
        size_t s = p + 1;
        size_t k = s;
        for (; k < bufend && max <= 255; ++k, max *= base) {
            int d = -1;
            char ch = buf[k];
            if (ch >= '0' && ch <= '9') d = ch - '0';
            else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
            if (d < 0 || base <= d) break;
            n = n * base + d;
        }
        char result = k == s ? buf[p] : (char)n;
        p = k;
        if (buftype == TEXT_REPLACEMENT && (result == '&' || result == '\\')) buf[q++] = '\\';
        buf[q++] = result;
    };
    while (p < bufend) {
        unsigned char b = (unsigned char)buf[p];
        if (utf8 && b >= 0x80) {
            uint32_t cp;
            int l = utf8_decode((const unsigned char*)buf.data() + p, bufend - p, cp);
            if (l <= 0) l = 1;
            for (int k = 0; k < l; k++) buf[q++] = buf[p++];
            continue;
        }
        if (buf[p] == '\\' && p + 1 < bufend && bracket_state == 0) {
            switch (buf[++p]) {
                case 'a': buf[q++] = '\a'; p++; continue;
                case 'f': buf[q++] = '\f'; p++; continue;
                case '\n':
                case 'n': buf[q++] = '\n'; p++; continue;
                case 'r': buf[q++] = '\r'; p++; continue;
                case 't': buf[q++] = '\t'; p++; continue;
                case 'v': buf[q++] = '\v'; p++; continue;
                case 'd': convert(10); continue;
                case 'x': convert(16); continue;
                case 'o': convert(8); continue;
                case 'c':
                    if (++p < bufend) {
                        buf[q++] = (char)(toupper((unsigned char)buf[p]) ^ 0x40);
                        if (buf[p] == '\\') {
                            p++;
                            if (p >= bufend || buf[p] != '\\') bad_prog(RECURSIVE_ESCAPE_C);
                        }
                        p++;
                        continue;
                    }
                    if (buftype != TEXT_BUFFER) buf[q++] = '\\';
                    continue;
                default:
                    if (buftype != TEXT_BUFFER) buf[q++] = '\\';
                    break;
            }
        } else if (buftype == TEXT_REGEX && posixicity != POSIXLY_EXTENDED) {
            switch (buf[p]) {
                case '[':
                    if (!bracket_state) bracket_state = -1;
                    break;
                case ':':
                case '.':
                case '=':
                    if (bracket_state == -1 && p > 0 && buf[p - 1] == '[') bracket_state = buf[p];
                    break;
                case ']':
                    if (bracket_state == 0)
                        ;
                    else if (bracket_state == -1) bracket_state = 0;
                    else if (p >= 2 && buf[p - 2] != bracket_state && buf[p - 1] == bracket_state) bracket_state = -1;
                    break;
                default: break;
            }
        }
        buf[q++] = buf[p++];
    }
    return q;
}

void Sed::compile_string(const std::string& str) {
    prog_text = &str;
    prog_cur = 0;
    prog_is_string = true;
    cur_input.line = 0;
    cur_input.named = false;
    cur_input.name.clear();
    cur_input.string_expr_count = ++string_expr_count;
    compile_program();
    prog_text = nullptr;
    prog_cur = 0;
    prog_is_string = false;
    first_script = false;
}

void Sed::compile_file(const std::string& name) {
    std::string data;
    if (name == "-") {
        data = stdin_used ? std::string() : *c_.in;
        stdin_used = true;
    } else {
        std::string why;
        bool is_dir;
        // A directory opens, and reads as nothing: an empty script.
        if (!read_whole(name, data, why, is_dir) && !is_dir) panic("couldn't open file " + name + ": " + why);
    }
    prog_text = &data;
    prog_cur = 0;
    prog_is_string = false;
    cur_input.line = 1;
    cur_input.named = true;
    cur_input.name = name;
    cur_input.string_expr_count = 0;
    compile_program();
    prog_text = nullptr;
    prog_cur = 0;
    first_script = false;
}

void Sed::check_final_program() {
    if (!blocks.empty()) {
        cur_input = blocks.back().err;
        bad_prog(EXCESS_OPEN_BRACE);
    }
    // A last a, i or c with its text unfinished.
    if (has_pending) {
        TextBuf* dst = old_text_local ? old_text_local : &prog[old_text_idx].txt;
        if (!pending_text.empty()) {
            dst->text = pending_text;
            dst->set = true;
        }
        pending_text.clear();
        has_pending = false;
    }
    for (size_t k = jumps.size(); k-- > 0;) {
        const Label& go = jumps[k];
        const Label* lbl = nullptr;
        for (size_t j = labels.size(); j-- > 0;)
            if (labels[j].name == go.name) {
                lbl = &labels[j];
                break;
            }
        if (lbl) {
            prog[go.v_index].jump_index = lbl->v_index;
        } else {
            if (!go.name.empty()) panic("can't find label for jump to `" + go.name + "'");
            prog[go.v_index].jump_index = prog.size();
        }
    }
    jumps.clear();
    labels.clear();
}

// gnulib's dfa refuses "[:alpha:]" written without the outer brackets.
void Sed::check_brackets(const std::string& re) {
    size_t i = 0, n = re.size();
    while (i < n) {
        if (re[i] == '\\') {
            i += 2;
            continue;
        }
        if (re[i] != '[') {
            i++;
            continue;
        }
        i++;
        auto fetch = [&]() -> int { return i < n ? (unsigned char)re[i++] : ']'; };
        int c = fetch();
        if (c == '^') c = fetch();
        int state = (c == ':') ? 1 : 0;
        int c1;
        do {
            c1 = -1;
            state &= ~2;
            if (c == '[') {
                c1 = fetch();
                if (c1 == ':' || c1 == '.' || c1 == '=') {
                    for (;;) {
                        c = fetch();
                        if (i >= n || (c == c1 && re[i] == ']')) break;
                    }
                    c = fetch();
                    state |= 8;
                    c1 = fetch();
                    continue;
                }
            }
            if (c1 == -1) c1 = fetch();
            if (c1 == '-') {
                int c2 = fetch();
                if (c2 == '[' && i < n && re[i] == '.') c2 = ']';
                if (c2 == ']') {
                    i--;
                } else {
                    state |= 8;
                    c1 = fetch();
                    continue;
                }
            }
            state |= (c == ':') ? 2 : 4;
        } while ((c = c1) != ']' && i <= n && !(i >= n && c1 == ']'));
        if (state == 7 && posixicity != POSIXLY_CORRECT) panic("character class syntax is [[:space:]], not [:space:]");
    }
}

SedRegex* Sed::compile_regex(std::string b, int flags, int needed_sub) {
    // An empty regex is the last one used.
    if (b.empty()) {
        if (flags > 0) bad_prog("cannot specify modifiers on empty regexp");
        return nullptr;
    }
    b.resize(normalize_text(b, TEXT_REGEX));
    regexes.push_back(SedRegex());
    SedRegex& r = regexes.back();
    r.text = b;
    r.flags = flags;
    int f = (extended ? Regex::kExtended : 0) | ((flags & RE_ICASE) ? Regex::kIcase : 0) |
            ((flags & RE_NEWLINE) ? Regex::kNewline : 0) | (utf8 ? Regex::kUtf8 : 0);
    if (posixicity == POSIXLY_BASIC) f |= Regex::kNoGnuOps | Regex::kParenOrd;
    if (posixicity == POSIXLY_CORRECT) f |= Regex::kParenOrd;
    std::string e;
    if (!r.re.compile(b, f, e)) bad_prog(e);
    if (needed_sub && r.re.groups() < (size_t)(needed_sub - 1) && posixicity == POSIXLY_EXTENDED)
        bad_prog("invalid reference \\" + std::to_string(needed_sub - 1) + " on `s' command's RHS");
    check_brackets(b);
    return &r;
}

// ─── Running (execute.c) ─────────────────────────────────────────────────────

void Sed::write_to(Output* o, const char* s, size_t n) {
    if (!n) return;
    if (o == &output_file && in_place) inplace_data.append(s, n);
    else if (o->kind == K_STDOUT) c_.out.append(s, n);
    else if (o->kind == K_STDERR) err(std::string(s, n));
    else if (o->kind == K_FILE) o->data.append(s, n);
}

void Sed::output_missing_newline(Output* o) {
    if (o->missing_newline) {
        write_to(o, &buffer_delimiter, 1);
        o->missing_newline = false;
    }
}

void Sed::output_line(const char* text, size_t len, bool nl, Output* o) {
    if (!text) return;
    output_missing_newline(o);
    write_to(o, text, len);
    if (nl) write_to(o, &buffer_delimiter, 1);
    else o->missing_newline = true;
}

void Sed::print_file(const std::string& name, Output* o) {
    // A file that is missing or can't be read counts as empty (POSIX).
    std::string data, why;
    bool is_dir;
    if (read_whole(name, data, why, is_dir)) write_to(o, data.data(), data.size());
    else if (is_dir) panic("read error on " + name + ": Is a directory");
}

void Sed::dump_append_queue() {
    output_missing_newline(&output_file);
    for (const Append& p : append_queue) {
        if (p.has_text) write_to(&output_file, p.text.data(), p.text.size());
        if (p.has_fname) print_file(p.fname, &output_file);
    }
    append_queue.clear();
}

bool Sed::read_file_line() {
    if (!in_open || in_pos >= in_data.size()) return false;
    size_t e = in_data.find(buffer_delimiter, in_pos);
    if (e == std::string::npos) {
        line.s.append(in_data, in_pos, std::string::npos);
        line.chomped = false;
        in_pos = in_data.size();
    } else {
        line.s.append(in_data, in_pos, e - in_pos);
        in_pos = e + 1;
    }
    return true;
}

void Sed::open_next_file(const std::string& name) {
    in_name = name;
    in_data.clear();
    in_pos = 0;
    in_open = false;
    if (name == "-" && !in_place) {
        in_data = stdin_used ? std::string() : *c_.in;
        stdin_used = true;
        in_open = true;
    } else {
        std::string why;
        bool is_dir;
        if (!read_whole(name, in_data, why, is_dir)) {
            if (is_dir) {
                if (in_place) panic("couldn't edit " + name + ": not a regular file");
                panic("read error on " + name + ": Is a directory");
            }
            err("sed: can't read " + name + ": " + why + "\n");
            ++bad_count;
            return;
        }
        in_open = true;
    }
    if (in_place) {
        inplace_data.clear();
        output_file.missing_newline = false;
    }
}

void Sed::closedown() {
    if (!in_open) return;
    in_open = false;
    if (in_place) {
        std::string target = c_.path(in_name);
        if (in_place_extension != "*") {
            // The backup's name: each * in the suffix is the file's name.
            std::string backup;
            for (char ch : in_place_extension) {
                if (ch == '*') backup += in_name;
                else backup += ch;
            }
            std::string bp = c_.path(backup), e;
            c_.before_write(bp);
            if (!vfs::rename(target, bp, &e)) panic("cannot rename " + in_name + ": " + e);
        }
        c_.write_file(target, inplace_data, false);
        inplace_data.clear();
    }
}

void Sed::reset_addresses() {
    for (Command& cmd : prog)
        cmd.range_state = (cmd.a1 && cmd.a1->type == ADDR_IS_NUM && cmd.a1->number == 0) ? RANGE_ACTIVE : RANGE_INACTIVE;
}

bool Sed::read_pattern_space(bool append) {
    if (!append_queue.empty()) dump_append_queue();
    replaced = false;
    if (!append) line.s.clear();
    line.chomped = true;
    while (!read_file_line()) {
        closedown();
        if (next_file >= file_list.size()) return false;
        if (reset_at_next_file) {
            line_number = 0;
            hold.s.clear();
            reset_addresses();
            for (Output* o : file_read) o->rpos = 0;
            special_stdin.rpos = 0;
            if (in_place) output_file.missing_newline = false;
            reset_at_next_file = separate_files;
        }
        open_next_file(file_list[next_file++]);
    }
    ++line_number;
    return true;
}

bool Sed::last_file_with_data_p() {
    for (;;) {
        closedown();
        if (next_file >= file_list.size()) return true;
        open_next_file(file_list[next_file++]);
        if (in_open && in_pos < in_data.size()) return false;
    }
}

bool Sed::test_eof() {
    if (!in_open || in_pos >= in_data.size()) return separate_files || last_file_with_data_p();
    return false;
}

bool Sed::match_regex(const SedRegex* rx, const std::string& buf, size_t start, bool want_regs) {
    if (!rx) {
        rx = regex_last;
        if (!rx) bad_prog("no previous regular expression");
    } else {
        regex_last = rx;
    }
    // In -z mode, M's ^ and $ see the NUL that ends each record.
    char eol = buffer_delimiter == '\n' ? '\n' : buffer_delimiter;
    return rx->re.search(buf.data(), buf.size(), start, want_regs ? &regs : nullptr, eol);
}

bool Sed::match_an_address_p(Addr* a) {
    switch (a->type) {
        case ADDR_IS_NULL: return true;
        case ADDR_IS_REGEX: return match_regex(a->rx, line.s, 0, false);
        case ADDR_IS_NUM_MOD: return line_number >= a->number && ((line_number - a->number) % a->step) == 0;
        case ADDR_IS_STEP:
        case ADDR_IS_STEP_MOD: return a->number <= line_number;   // a2 only, set when a1 matched
        case ADDR_IS_LAST: return test_eof();
        case ADDR_IS_NUM: return a->number == line_number;   // a1 only
    }
    return false;
}

bool Sed::match_address_p(Command& cmd) {
    if (!cmd.a1) return true;
    if (cmd.range_state != RANGE_ACTIVE) {
        if (!cmd.a2) return match_an_address_p(cmd.a1.get());
        // Starts a range? A line number is an absolute state, not tested like a regex.
        if (cmd.a1->type == ADDR_IS_NUM) {
            if (cmd.range_state == RANGE_CLOSED || line_number < cmd.a1->number) return false;
        } else {
            if (!match_an_address_p(cmd.a1.get())) return false;
        }
        cmd.range_state = RANGE_ACTIVE;
        switch (cmd.a2->type) {
            case ADDR_IS_REGEX: return true;   // at least two lines
            case ADDR_IS_NUM:
                if (line_number >= cmd.a2->number) cmd.range_state = RANGE_CLOSED;
                return line_number <= cmd.a2->number || match_an_address_p(cmd.a1.get());
            case ADDR_IS_STEP:
                cmd.a2->number = line_number + cmd.a2->step;
                return true;
            case ADDR_IS_STEP_MOD:
                cmd.a2->number = line_number + cmd.a2->step - (line_number % cmd.a2->step);
                return true;
            default: break;
        }
    }
    // The range is active: does it end here?
    if (cmd.a2->type == ADDR_IS_NUM) {
        // Past that line (jumped over with b or t): no match, and never again.
        if (line_number >= cmd.a2->number) cmd.range_state = RANGE_CLOSED;
        return line_number <= cmd.a2->number;
    }
    if (match_an_address_p(cmd.a2.get())) cmd.range_state = RANGE_CLOSED;
    return true;
}

void Sed::do_list(long line_len) {
    output_missing_newline(&output_file);
    std::string out;
    long width = 0;
    for (unsigned char p : line.s) {
        char obuf[8];
        size_t olen = 0;
        if (p < 0x80 && isprint(p)) {
            obuf[olen++] = (char)p;
            if (p == '\\') obuf[olen++] = '\\';
        } else {
            obuf[olen++] = '\\';
            switch (p) {
                case '\a': obuf[olen++] = 'a'; break;
                case '\b': obuf[olen++] = 'b'; break;
                case '\f': obuf[olen++] = 'f'; break;
                case '\n': obuf[olen++] = 'n'; break;
                case '\r': obuf[olen++] = 'r'; break;
                case '\t': obuf[olen++] = 't'; break;
                case '\v': obuf[olen++] = 'v'; break;
                default:
                    snprintf(obuf + olen, sizeof obuf - olen, "%03o", p);
                    olen += 3;
                    break;
            }
        }
        if (width + (long)olen >= line_len && line_len > 0) {
            out += '\\';
            out += buffer_delimiter;
            width = 0;
        }
        out.append(obuf, olen);
        width += (long)olen;
    }
    out += '$';
    out += buffer_delimiter;
    write_to(&output_file, out.data(), out.size());
}

// Appends with \U \L \u \l applied. In the C locale a byte from 0x80 up has
// no wide character, and GNU sed writes it as 0xFF; we do the same.
void Sed::str_append_modified(std::string& to, const char* s, size_t n, int type) {
    if (type == REPL_ASIS) {
        to.append(s, n);
        return;
    }
    const unsigned char* u = (const unsigned char*)s;
    size_t i = 0;
    while (i < n) {
        uint32_t wc;
        int l;
        bool none = false;
        if (utf8) {
            l = utf8_decode(u + i, n - i, wc);
            if (l <= 0) {
                // Invalid: copied as it is, and the "first" modifiers are done.
                type &= ~REPL_MODIFIERS;
                if (type == REPL_ASIS) {
                    to.append(s + i, n - i);
                    return;
                }
                to += s[i];
                i++;
                continue;
            }
        } else {
            l = 1;
            wc = u[i];
            none = wc >= 0x80;
        }
        i += (size_t)l;
        auto put = [&](uint32_t c) {
            if (none) to += (char)0xFF;
            else if (utf8) utf8_append(to, c);
            else to += (char)c;
        };
        if (type & REPL_MODIFIERS) {
            wc = (type & REPL_UPPERCASE_FIRST) ? uni_upper(wc) : uni_lower(wc);
            type &= ~REPL_MODIFIERS;
            if (type == REPL_ASIS) {
                put(wc);
                to.append(s + i, n - i);
                return;
            }
        } else if (type & REPL_UPPERCASE) {
            wc = uni_upper(wc);
        } else {
            wc = uni_lower(wc);
        }
        if (!utf8 && !none && wc >= 0x80) wc = u[i - 1];
        put(wc);
    }
}

void Sed::append_replacement(std::string& buf, const Subst& sub) {
    int repl_mod = 0;
    for (const Replacement& p : sub.repl) {
        int i = p.subst_id;
        // A \u or \l given earlier and not yet used applies here, unless this part has its own.
        int curr_type = (p.type & REPL_MODIFIERS) ? p.type : (p.type | repl_mod);
        repl_mod = 0;
        if (!p.prefix.empty()) {
            str_append_modified(buf, p.prefix.data(), p.prefix.size(), curr_type);
            curr_type &= ~REPL_MODIFIERS;
        }
        if (0 <= i && (size_t)(2 * i + 1) < regs.size()) {
            long st = regs[2 * i], en = regs[2 * i + 1];
            if (st == en && (p.type & REPL_MODIFIERS)) {
                // Kept for later: in s/()([a-z])/\u\1\2/ the \u applies to \2.
                repl_mod = curr_type & REPL_MODIFIERS;
            } else if (st != en && st >= 0) {
                str_append_modified(buf, line.s.data() + st, (size_t)(en - st), curr_type);
            }
        }
    }
}

void Sed::do_subst(const Subst& sub) {
    size_t start = 0, last_end = 0;
    unsigned long count = 0;
    bool again = true;
    s_accum.s.clear();
    if (!match_regex(sub.rx, line.s, start, true)) return;
    if (debug) {
        std::string o;
        if (!regs.empty() && regs[0] != -1) o += "MATCHED REGEX REGISTERS\n";
        for (size_t i = 0; 2 * i + 1 < regs.size(); ++i) {
            if (regs[2 * i] == -1) break;
            o += "  regex[" + std::to_string(i) + "] = " + std::to_string(regs[2 * i]) + "-" + std::to_string(regs[2 * i + 1]) + " '";
            o += line.s.substr((size_t)regs[2 * i], (size_t)(regs[2 * i + 1] - regs[2 * i]));
            o += "'\n";
        }
        c_.out += o;
    }
    bool skip_loop = false;
    if (sub.repl.empty() && sub.numb <= 1) {
        if (regs[0] == 0 && !sub.global) {
            replaced = true;
            line.s.erase(0, (size_t)regs[1]);
            skip_loop = true;
        } else if ((size_t)regs[1] == line.s.size()) {
            replaced = true;
            line.s.resize((size_t)regs[0]);
            skip_loop = true;
        }
    }
    if (!skip_loop) {
        do {
            size_t offset = (size_t)regs[0];
            size_t matched = (size_t)(regs[1] - regs[0]);
            if (start < offset) {
                s_accum.s.append(line.s, start, offset - start);
                start = offset;
            }
            // The Nth match yet? And not an empty match right after the last one
            // (baaac with s/a*/x/g gives xbxcx).
            if ((matched > 0 || count == 0 || offset > last_end) && ++count >= sub.numb) {
                replaced = true;
                append_replacement(s_accum.s, sub);
                again = sub.global;
            } else {
                // Not replaced: copy it; an empty one moves one character on.
                if (matched == 0) {
                    if (start < line.s.size()) matched = 1;
                    else break;
                }
                s_accum.s.append(line.s, offset, matched);
            }
            start = offset + matched;
            last_end = (size_t)regs[1];
        } while (again && start <= line.s.size() && match_regex(sub.rx, line.s, start, true));
        if (start < line.s.size()) s_accum.s.append(line.s, start, std::string::npos);
        s_accum.chomped = line.chomped;
        std::swap(line.s, s_accum.s);
        std::swap(line.chomped, s_accum.chomped);
        if (count < sub.numb) return;
    }
    if (sub.print & 1) output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
    if (sub.eval) {
        std::string cmd = line.s.substr(0, line.s.find('\0'));
        std::string res = run_command(cmd);
        line.s = res;
        if (!line.s.empty() && line.s.back() == buffer_delimiter) line.s.pop_back();
    }
    if (sub.print & 2) output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
    if (sub.outf) output_line(line.s.data(), line.s.size(), line.chomped, sub.outf);
}

void Sed::translate_mb(const Command& cmd) {
    std::string out;
    const std::string& s = line.s;
    for (size_t idx = 0; idx < s.size();) {
        uint32_t cp;
        int l = utf8_decode((const unsigned char*)s.data() + idx, s.size() - idx, cp);
        if (l <= 0) l = 1;
        bool done = false;
        for (const auto& pr : cmd.translatemb) {
            if (pr.first.size() == (size_t)l && s.compare(idx, (size_t)l, pr.first) == 0) {
                out += pr.second;
                done = true;
                break;
            }
        }
        if (!done) out.append(s, idx, (size_t)l);
        idx += (size_t)l;
    }
    line.s = out;
}

std::string Sed::run_command(const std::string& cmd) {
    static const std::string kNoInput;
    std::string out;
    c_.sh->run_script(cmd, {"sh"}, &kNoInput, false, out, true);
    return out;
}

int Sed::execute_program() {
    size_t cur = 0;
    while (cur < prog.size()) {
        Command& cmd = prog[cur];
        if (debug) {
            c_.out += "COMMAND: ";
            debug_command(cmd);
        }
        if (match_address_p(cmd) != cmd.addr_bang) {
            switch (cmd.cmd) {
                case 'a': {
                    Append a;
                    a.has_text = cmd.txt.set;
                    a.text = cmd.txt.text;
                    append_queue.push_back(a);
                    break;
                }
                case '{':
                case 'b':
                    cur = cmd.jump_index;
                    continue;
                case '}':
                case '#':
                case ':': break;
                case 'c':
                    if (cmd.range_state != RANGE_ACTIVE && cmd.txt.set)
                        output_line(cmd.txt.text.data(), cmd.txt.text.size() - 1, true, &output_file);
                    // A new cycle, as POSIX implies.
                    [[fallthrough]];
                case 'd':
                    if (debug) c_.out += "END-OF-CYCLE:\n";
                    return -1;
                case 'D': {
                    size_t p = line.s.find(buffer_delimiter);
                    if (p == std::string::npos) {
                        if (debug) c_.out += "END-OF-CYCLE:\n";
                        return -1;
                    }
                    line.s.erase(0, p + 1);
                    cur = 0;   // the next cycle, without reading a line
                    if (debug) debug_line(line, false);
                    continue;
                }
                case 'e': {
                    if (!cmd.txt.set) {
                        std::string res = run_command(line.s.substr(0, line.s.find('\0')));
                        if (!res.empty() && res.back() == buffer_delimiter) res.pop_back();
                        line.s = res;
                    } else {
                        std::string text = cmd.txt.text.substr(0, cmd.txt.text.size() - 1);
                        output_missing_newline(&output_file);
                        std::string res = run_command(text.substr(0, text.find('\0')));
                        write_to(&output_file, res.data(), res.size());
                    }
                    break;
                }
                case 'g':
                    line.s = hold.s;
                    line.chomped = hold.chomped;
                    if (debug) debug_line(hold, true);
                    break;
                case 'G':
                    line.s += buffer_delimiter;
                    line.s += hold.s;
                    line.chomped = hold.chomped;
                    if (debug) debug_line(line, false);
                    break;
                case 'h':
                    hold.s = line.s;
                    hold.chomped = line.chomped;
                    if (debug) debug_line(hold, true);
                    break;
                case 'H':
                    hold.s += buffer_delimiter;
                    hold.s += line.s;
                    hold.chomped = line.chomped;
                    if (debug) debug_line(hold, true);
                    break;
                case 'i':
                    if (cmd.txt.set) output_line(cmd.txt.text.data(), cmd.txt.text.size() - 1, true, &output_file);
                    break;
                case 'l': do_list(cmd.int_arg == -1 ? lcmd_out_line_len : cmd.int_arg); break;
                case 'n':
                    if (!no_default_output) output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
                    if (test_eof() || !read_pattern_space(false)) {
                        if (debug) c_.out += "END-OF-CYCLE:\n";
                        return -1;
                    }
                    if (debug) debug_line(line, false);
                    break;
                case 'N':
                    line.s += buffer_delimiter;
                    if (test_eof() || !read_pattern_space(true)) {
                        if (debug) c_.out += "END-OF-CYCLE:\n";
                        line.s.pop_back();
                        if (posixicity == POSIXLY_EXTENDED && !no_default_output)
                            output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
                        return -1;
                    }
                    if (debug) debug_line(line, false);
                    break;
                case 'p': output_line(line.s.data(), line.s.size(), line.chomped, &output_file); break;
                case 'P': {
                    size_t p = line.s.find(buffer_delimiter);
                    output_line(line.s.data(), p == std::string::npos ? line.s.size() : p,
                                p == std::string::npos ? line.chomped : true, &output_file);
                    break;
                }
                case 'q':
                    if (!no_default_output) output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
                    dump_append_queue();
                    [[fallthrough]];
                case 'Q': return cmd.int_arg == -1 ? 0 : cmd.int_arg;
                case 'r':
                    if (cmd.append) {
                        Append a;
                        a.has_fname = true;
                        a.fname = cmd.fname;
                        append_queue.push_back(a);
                    } else {
                        print_file(cmd.fname, &output_file);
                    }
                    break;
                case 'R': {
                    Output* f = cmd.inf;
                    std::string* data = f == &special_stdin ? nullptr : &f->data;
                    std::string sdata;
                    if (!data) {
                        sdata = stdin_used ? std::string() : *c_.in;
                        data = &sdata;
                    }
                    if (f->is_dir) panic("read error on " + f->name + ": Is a directory");
                    bool open = f == &special_stdin || f->open;
                    if (open && f->rpos < data->size()) {
                        size_t e = data->find(buffer_delimiter, f->rpos);
                        size_t end = e == std::string::npos ? data->size() : e + 1;
                        Append a;
                        a.has_text = true;
                        a.text = data->substr(f->rpos, end - f->rpos);
                        f->rpos = end;
                        append_queue.push_back(a);
                    }
                    break;
                }
                case 's':
                    do_subst(*cmd.sub);
                    if (debug) debug_line(line, false);
                    break;
                case 't':
                    if (replaced) {
                        replaced = false;
                        cur = cmd.jump_index;
                        continue;
                    }
                    break;
                case 'T':
                    if (!replaced) {
                        cur = cmd.jump_index;
                        continue;
                    }
                    replaced = false;
                    break;
                case 'w':
                    if (cmd.outf->open || cmd.outf->kind != K_FILE)
                        output_line(line.s.data(), line.s.size(), line.chomped, cmd.outf);
                    break;
                case 'W':
                    if (cmd.outf->open || cmd.outf->kind != K_FILE) {
                        size_t p = line.s.find(buffer_delimiter);
                        output_line(line.s.data(), p == std::string::npos ? line.s.size() : p,
                                    p == std::string::npos ? line.chomped : true, cmd.outf);
                    }
                    break;
                case 'x':
                    std::swap(line.s, hold.s);
                    std::swap(line.chomped, hold.chomped);
                    if (debug) {
                        debug_line(line, false);
                        debug_line(hold, true);
                    }
                    break;
                case 'y':
                    if (utf8) {
                        translate_mb(cmd);
                    } else {
                        for (char& ch : line.s) ch = (char)cmd.translate[(unsigned char)ch];
                    }
                    if (debug) debug_line(line, false);
                    break;
                case 'z':
                    line.s.clear();
                    if (debug) debug_line(line, false);
                    break;
                case '=': {
                    output_missing_newline(&output_file);
                    std::string s = std::to_string(line_number);
                    s += buffer_delimiter;
                    write_to(&output_file, s.data(), s.size());
                    break;
                }
                case 'F': {
                    output_missing_newline(&output_file);
                    std::string s = in_name;
                    s += buffer_delimiter;
                    write_to(&output_file, s.data(), s.size());
                    break;
                }
                default: panic(std::string("INTERNAL ERROR: Bad cmd ") + cmd.cmd);
            }
        }
        ++cur;
        if (!c_.alive()) throw Quit{130};
    }
    if (debug) c_.out += "END-OF-CYCLE:\n";
    if (!no_default_output) output_line(line.s.data(), line.s.size(), line.chomped, &output_file);
    return -1;
}

int Sed::process_files() {
    reset_at_next_file = true;
    bad_count = 0;
    line_number = 0;
    in_open = false;
    int status = 0;
    while (read_pattern_space(false)) {
        if (debug) {
            c_.out += "INPUT:   '" + std::string(in_name == "-" ? "STDIN" : in_name) + "' line " + std::to_string(line_number) + "\n";
            debug_line(line, false);
        }
        status = execute_program();
        if (status == -1) status = 0;
        else break;
    }
    closedown();
    if (bad_count) status = 2;
    return status;
}

// ─── --debug (debug.c) ───────────────────────────────────────────────────────

void Sed::debug_char(std::string& o, char ch) {
    unsigned char c = (unsigned char)ch;
    if (isprint(c) && c != '\\') {
        o += ch;
        return;
    }
    o += '\\';
    switch (c) {
        case '\a': o += 'a'; break;
        case '\f': o += 'f'; break;
        case '\r': o += 'r'; break;
        case '\t': o += 't'; break;
        case '\v': o += 'v'; break;
        case '\n': o += 'n'; break;
        case '\\': o += '\\'; break;
        default: {
            char b[8];
            snprintf(b, sizeof b, "o%03o", (unsigned)(int)ch);
            o += b;
        }
    }
}

void Sed::debug_regex(std::string& o, const SedRegex* rx) {
    if (!rx) {
        o += "//";
        return;
    }
    o += '/';
    for (char ch : rx->text) {
        if (ch == '/') o += "\\/";
        else debug_char(o, ch);
    }
    o += '/';
}

void Sed::debug_flags(std::string& o, const SedRegex* rx, bool addr) {
    if (!rx) return;
    if (rx->flags & RE_ICASE) o += addr ? 'I' : 'i';
    if (rx->flags & RE_NEWLINE) o += addr ? 'M' : 'm';
}

void Sed::debug_addr(std::string& o, const Addr* a) {
    if (!a) return;
    switch (a->type) {
        case ADDR_IS_NULL: o += "[ADDR-NULL]"; break;
        case ADDR_IS_REGEX:
            debug_regex(o, a->rx);
            debug_flags(o, a->rx, true);
            break;
        case ADDR_IS_NUM: o += std::to_string(a->number); break;
        case ADDR_IS_NUM_MOD: o += std::to_string(a->number) + "~" + std::to_string(a->step); break;
        case ADDR_IS_STEP: o += "+" + std::to_string(a->step); break;
        case ADDR_IS_STEP_MOD: o += "~" + std::to_string(a->step); break;
        case ADDR_IS_LAST: o += '$'; break;
    }
}

void Sed::debug_command(const Command& sc) {
    std::string o;
    if (sc.cmd == '}') --debug_level;
    for (int j = 0; j < debug_level; ++j) o += "  ";
    debug_addr(o, sc.a1.get());
    if (sc.a2) o += ',';
    debug_addr(o, sc.a2.get());
    bool bang = sc.addr_bang;
    if (sc.cmd == '{') bang = !bang;   // { is kept as a jump taken when the address does not match
    if (bang) o += '!';
    if (sc.a1 || sc.a2) o += ' ';
    o += sc.cmd;
    switch (sc.cmd) {
        case ':': o += sc.label_name; break;
        case 'a':
        case 'c':
        case 'i':
            o += '\\';
            if (sc.txt.set) o += sc.txt.text;
            break;
        case 'b':
        case 't':
        case 'T':
            if (sc.jump_index < prog.size() && prog[sc.jump_index].cmd == ':') o += " " + prog[sc.jump_index].label_name;
            break;
        case 'e':
            o += ' ';
            o += sc.txt.text;
            break;
        case 'L':
        case 'l':
        case 'q':
        case 'Q':
            if (sc.int_arg != -1) o += " " + std::to_string(sc.int_arg);
            break;
        case 'r': o += " " + sc.fname; break;
        case 'R': o += " " + sc.inf->name; break;
        case 's': {
            const Subst& s = *sc.sub;
            debug_regex(o, s.rx);
            int last = REPL_ASIS;
            for (const Replacement& p : s.repl) {
                if (p.type != last) {
                    o += '\\';
                    if (p.type == 0) o += 'E';
                    else if (p.type == REPL_UPPERCASE) o += 'U';
                    else if (p.type == REPL_LOWERCASE) o += 'L';
                    else if ((p.type & REPL_MODIFIERS) == REPL_UPPERCASE_FIRST) o += 'u';
                    else if ((p.type & REPL_MODIFIERS) == REPL_LOWERCASE_FIRST) o += 'l';
                    last = p.type;
                }
                o += p.prefix;
                if (p.subst_id != -1) {
                    if (p.subst_id == 0) o += '&';
                    else o += "\\" + std::to_string(p.subst_id);
                }
            }
            o += '/';
            debug_flags(o, s.rx, false);
            if (s.global) o += 'g';
            if (s.eval) o += 'e';
            if (s.print) o += 'p';
            if (s.numb) o += std::to_string(s.numb);
            if (s.outf) o += "w" + s.outf->name;
            break;
        }
        case 'W':
        case 'w': o += sc.outf->name; break;
        case 'y': {
            o += '/';
            if (utf8) {
                for (const auto& pr : sc.translatemb) o += pr.first;
                o += '/';
                for (const auto& pr : sc.translatemb) o += pr.second;
            } else {
                for (int i = 0; i < 256; ++i)
                    if (sc.translate[i] != (unsigned char)i) o += (char)i;
                o += '/';
                for (int i = 0; i < 256; ++i)
                    if (sc.translate[i] != (unsigned char)i) o += (char)sc.translate[i];
            }
            o += '/';
            break;
        }
        default: break;
    }
    o += '\n';
    if (sc.cmd == '{') ++debug_level;
    c_.out += o;
}

void Sed::debug_program() {
    debug_level = 1;
    c_.out += "SED PROGRAM:\n";
    for (const Command& sc : prog) debug_command(sc);
    debug_level = 0;
}

void Sed::debug_line(const Line& ln, bool is_hold) {
    std::string o = is_hold ? "HOLD:    " : "PATTERN: ";
    for (char ch : ln.s) debug_char(o, ch);
    o += '\n';
    c_.out += o;
}

// ─── Options (sed.c) ─────────────────────────────────────────────────────────

struct LongOpt {
    const char* name;
    int has_arg;   // 0 no, 1 required, 2 optional
    int val;
};
enum { SANDBOX_OPTION = 256, DEBUG_OPTION };
const LongOpt kLongs[] = {
    {"binary", 0, 'b'},          {"regexp-extended", 0, 'r'}, {"debug", 0, DEBUG_OPTION},
    {"expression", 1, 'e'},      {"file", 1, 'f'},            {"in-place", 2, 'i'},
    {"line-length", 1, 'l'},     {"null-data", 0, 'z'},       {"zero-terminated", 0, 'z'},
    {"quiet", 0, 'n'},           {"posix", 0, 'p'},           {"silent", 0, 'n'},
    {"sandbox", 0, SANDBOX_OPTION}, {"separate", 0, 's'},     {"unbuffered", 0, 'u'},
    {"version", 0, 'v'},         {"help", 0, 'h'},            {"follow-symlinks", 0, 'F'},
};

int Sed::main() {
    const auto& args = c_.args;
    utf8 = locale_is_utf8(env("LC_ALL"), env("LC_CTYPE"), env("LANG"));
    if (!env("POSIXLY_CORRECT").empty() || c_.sh->vars.count("POSIXLY_CORRECT")) posixicity = POSIXLY_CORRECT;
    std::string cols = env("COLS");
    if (!cols.empty()) {
        long t = atol(cols.c_str());
        if (t > 1) lcmd_out_line_len = t - 1;
    }
    bool have_program = false;
    std::vector<std::string> operands;
    const char* shortopts = "bsnrzuEe:f:l:i::V:";
    bool stop_at_operand = posixicity == POSIXLY_CORRECT;
    size_t i = 1;
    auto handle = [&](int opt, const std::string& optarg, bool has_optarg) {
        switch (opt) {
            case 'n': no_default_output = true; break;
            case 'e':
                compile_string(optarg);
                have_program = true;
                break;
            case 'f':
                compile_file(optarg);
                have_program = true;
                break;
            case 'z': buffer_delimiter = 0; break;
            case 'F': break;   // the console has no symbolic links to follow
            case 'i':
                separate_files = true;
                in_place = true;
                if (!has_optarg) in_place_extension = "*";
                else if (optarg.find('*') != std::string::npos) in_place_extension = optarg;
                else in_place_extension = "*" + optarg;
                break;
            case 'l': lcmd_out_line_len = atol(optarg.c_str()); break;
            case 'p': posixicity = POSIXLY_BASIC; break;
            case 'b': break;
            case 'E':
            case 'r': extended = true; break;
            case 's': separate_files = true; break;
            case SANDBOX_OPTION: sandbox = true; break;
            case DEBUG_OPTION: debug = true; break;
            case 'u': break;
            case 'v':
                c_.out += kVersion;
                throw Quit{0};
            case 'h': usage(0);
            default: usage(1);
        }
    };
    for (; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "--") {
            for (i++; i < args.size(); i++) operands.push_back(args[i]);
            break;
        }
        if (a.size() < 2 || a[0] != '-') {
            if (stop_at_operand) {
                for (; i < args.size(); i++) operands.push_back(args[i]);
                break;
            }
            operands.push_back(a);
            continue;
        }
        if (a[1] == '-') {
            std::string name = a.substr(2), val;
            bool has_val = false;
            size_t eq = name.find('=');
            if (eq != std::string::npos) {
                val = name.substr(eq + 1);
                name = name.substr(0, eq);
                has_val = true;
            }
            const LongOpt* hit = nullptr;
            std::vector<const LongOpt*> cands;
            for (const auto& l : kLongs) {
                if (name == l.name) {
                    hit = &l;
                    cands.clear();
                    break;
                }
                if (std::string(l.name).compare(0, name.size(), name) == 0) cands.push_back(&l);
            }
            if (!hit && !cands.empty()) {
                bool same = true;
                for (auto* l : cands)
                    if (l->has_arg != cands[0]->has_arg || l->val != cands[0]->val) same = false;
                if (same) hit = cands[0];
                else {
                    std::string m = "sed: option '" + a + "' is ambiguous; possibilities:";
                    for (auto* l : cands) m += std::string(" '--") + l->name + "'";
                    err(m + "\n");
                    usage(1);
                }
            }
            if (!hit) {
                err("sed: unrecognized option '" + a + "'\n");
                usage(1);
            }
            if (hit->has_arg == 0 && has_val) {
                err(std::string("sed: option '--") + hit->name + "' doesn't allow an argument\n");
                usage(1);
            }
            if (hit->has_arg == 1 && !has_val) {
                if (i + 1 >= args.size()) {
                    err(std::string("sed: option '--") + hit->name + "' requires an argument\n");
                    usage(1);
                }
                val = args[++i];
                has_val = true;
            }
            handle(hit->val, val, has_val);
            continue;
        }
        for (size_t pos = 1; pos < a.size(); pos++) {
            char ch = a[pos];
            const char* at = strchr(shortopts, ch);
            if (ch == ':' || !at) {
                err(std::string("sed: invalid option -- '") + ch + "'\n");
                usage(1);
            }
            if (at[1] == ':') {
                bool optional = at[2] == ':';
                std::string optarg;
                bool has = false;
                if (pos + 1 < a.size()) {
                    optarg = a.substr(pos + 1);
                    has = true;
                } else if (!optional) {
                    if (i + 1 >= args.size()) {
                        err(std::string("sed: option requires an argument -- '") + ch + "'\n");
                        usage(1);
                    }
                    optarg = args[++i];
                    has = true;
                }
                handle(ch, optarg, has);
                break;
            }
            handle(ch, std::string(), false);
        }
    }
    size_t op = 0;
    if (!have_program) {
        if (op < operands.size()) compile_string(operands[op++]);
        else usage(1);
    }
    check_final_program();
    if (debug) debug_program();
    for (; op < operands.size(); op++) file_list.push_back(operands[op]);
    if (file_list.empty()) {
        if (in_place) panic("no input files");
        file_list.push_back("-");
    }
    output_file.kind = K_STDOUT;
    int status;
    try {
        status = process_files();
    } catch (const Quit&) {
        // w files keep what was written before the error.
        for (Output* o : file_write)
            if (o->open && o->name != "/dev/null" && !o->data.empty()) c_.write_file(c_.path(o->name), o->data, false);
        throw;
    }
    for (Output* o : file_write)
        if (o->open && o->name != "/dev/null" && !o->data.empty()) c_.write_file(c_.path(o->name), o->data, false);
    return status;
}

}  // namespace

int c_sed(Cmd& c) {
    Sed sed(c);
    try {
        return sed.main();
    } catch (const Quit& q) {
        return q.code;
    }
}

}  // namespace oc::nxsh
