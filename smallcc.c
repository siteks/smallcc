
#include "smallcc.h"
#include "lower.h"
#include "braun.h"
#include "dom.h"
#include "oos.h"
#include "target.h"
#include "opt.h"
#include "legalize.h"
#include "alloc.h"
#include "emit.h"
#include "irsim.h"
#include "verify.h"
#include <dirent.h>
#ifdef __APPLE__
#  include <mach-o/dyld.h>
#endif

// ---------------------------------------------------------------
// Arena allocators
// ---------------------------------------------------------------
#define ARENA_CHUNK_DEFAULT (4 * 1024 * 1024)
Arena arena = { NULL, 0, 0, ARENA_CHUNK_DEFAULT };

void *arena_alloc(size_t size)
{
    // Round up to 8-byte alignment
    size = (size + 7) & ~(size_t)7;
    if (!arena.head || arena.head->used + size > arena.head->size)
    {
        size_t cs = arena.chunk_size ? arena.chunk_size : ARENA_CHUNK_DEFAULT;
        if (size > cs) cs = size;
        ArenaChunk *c = calloc(1, sizeof(ArenaChunk) + cs);
        if (!c) error("out of memory (arena chunk %zu bytes)", cs);
        c->size = cs;
        c->used = 0;
        c->next = arena.head;
        arena.head = c;
        arena.cap += cs;
    }
    void *p = arena.head->data + arena.head->used;
    arena.head->used += size;
    arena.used += size;
    return p;   // pre-zeroed: calloc'd chunks
}

char *arena_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = arena_alloc(n);
    memcpy(p, s, n);
    return p;
}


void error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

void src_error(int line, int col, const char *fmt, ...)
{
    /* Determine the best filename to report: prefer the current token's logical
       filename, then the most recent linemarker filename, then the TU filename. */
    const char *fname;
    if (token_ctx.current && token_ctx.current->filename)
        fname = token_ctx.current->filename;
    else if (token_ctx.logical_filename)
        fname = token_ctx.logical_filename;
    else if (token_ctx.filename)
        fname = token_ctx.filename;
    else
        fname = "?";

    fprintf(stderr, "%s:%d:%d: error: ", fname, line, col);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");

    /* Re-read the original source file to show the actual line + caret.
       (token_ctx.user_input holds preprocessed text; line numbers there
        do not match the original source after #include expansion.) */
    FILE *f = fopen(fname, "r");
    if (f) {
        char buf[1024];
        buf[0] = '\0';
        for (int l = 1; l <= line; l++) {
            if (!fgets(buf, sizeof(buf), f)) { buf[0] = '\0'; break; }
        }
        fclose(f);
        buf[strcspn(buf, "\n")] = '\0';
        fprintf(stderr, "    %s\n    %*s^\n", buf, col - 1, "");
    }

    exit(1);
}


static char *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { error("Cannot open %s\n", path); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *buf = arena_alloc(sz + 1);
    fread(buf, 1, sz, f);
    buf[sz] = '\0';
    fclose(f);
    return buf;
}


static void harvest_globals(void)
{
    for (Symbol *s = type_ctx.symbol_table->symbols; s; s = s->next)
    {
        if (s->ns != NS_IDENT) continue;
        if (s->kind == SYM_STATIC_GLOBAL || s->kind == SYM_STATIC_LOCAL || s->kind == SYM_EXTERN || s->kind == SYM_BUILTIN) continue;
        if (s->kind == SYM_ENUM_CONST) continue;  // enum consts have no cross-TU linkage; re-declared from headers each TU
        insert_extern_sym(s->name, s->type);
    }
}

static void reset_tu(int tu)
{
    current_global_tu = tu;
    reset_parser();
    reset_types_state();
    reset_preprocessor();
}


static void get_compiler_dir(const char *argv0, char *dir, size_t cap)
{
    char buf[4096];
    bool resolved = false;

#ifdef __APPLE__
    uint32_t sz = sizeof(buf);
    if (_NSGetExecutablePath(buf, &sz) == 0) resolved = true;
#endif

#ifdef __linux__
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) { buf[n] = '\0'; resolved = true; }
#endif

    if (!resolved) {
        /* Fallback: realpath on argv[0] — works for explicit paths, not bare names on PATH */
        if (realpath(argv0, buf)) resolved = true;
    }

    if (resolved) {
        char *slash = strrchr(buf, '/');
        if (slash) *slash = '\0';
        strncpy(dir, buf, cap - 1);
        dir[cap - 1] = '\0';
    } else {
        strncpy(dir, ".", cap - 1);
        dir[cap - 1] = '\0';
    }
}

static int compare_str(const void *a, const void *b)
{
    return strcmp(*(const char **)a, *(const char **)b);
}

// Quick scan of a source file's raw text for #include <header> directives.
// For each "<header>" found, if lib_dir/header.c exists it is added to files[].
// Does not run the full preprocessor — just looks for the literal pattern.
// Conservative: a header inside a dead #ifdef branch will still trigger
// lib compilation, which is fine.
static int collect_needed_libs(char **user_files, int user_count,
                                const char *lib_dir,
                                char **files, int max_files)
{
    // Collect unique header stems that have a matching lib/*.c
    char seen[64][64];
    int  seen_count = 0;
    int  lib_count  = 0;

    for (int u = 0; u < user_count; u++)
    {
        FILE *f = fopen(user_files[u], "r");
        if (!f) continue;
        char line[1024];
        while (fgets(line, sizeof(line), f))
        {
            // Look for: #include <name>
            const char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '#') continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "include", 7) != 0) continue;
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '<') continue;
            p++;
            char hdr[64];
            size_t n = 0;
            while (*p && *p != '>' && n + 1 < sizeof(hdr))
                hdr[n++] = *p++;
            hdr[n] = '\0';
            if (!n) continue;

            // Strip extension to get stem (stdio.h -> stdio)
            char stem[64];
            strncpy(stem, hdr, sizeof(stem) - 1);
            stem[sizeof(stem) - 1] = '\0';
            char *dot = strrchr(stem, '.');
            if (dot) *dot = '\0';

            // Check if already queued
            int already = 0;
            for (int i = 0; i < seen_count; i++)
                if (strcmp(seen[i], stem) == 0) { already = 1; break; }
            if (already) continue;

            // Check if lib/stem.c exists
            char path[4096];
            snprintf(path, sizeof(path), "%s/%s.c", lib_dir, stem);
            FILE *lf = fopen(path, "r");
            if (!lf) continue;
            fclose(lf);

            // Record it
            if (seen_count >= 64) continue;
            strncpy(seen[seen_count++], stem, 63);
            if (lib_count < max_files)
            {
                char *p2 = malloc(strlen(path) + 1);
                if (!p2) error("out of memory");
                strcpy(p2, path);
                files[lib_count++] = p2;
            }
        }
        fclose(f);
    }

    // Sort so compilation order is deterministic (alphabetical by stem)
    qsort(files, lib_count, sizeof(char *), compare_str);
    return lib_count;
}

// Force-include every .c file in the target runtime dir (e.g. lib/targets/hw/).
// These are not header-driven — they are always compiled in for the selected
// target. Returns the number of files appended into files[] starting at
// already_have; files[] must have room for at least max_additional entries.
static int collect_runtime_files(const char *runtime_dir,
                                  char **files, int already_have, int max_additional)
{
    DIR *d = opendir(runtime_dir);
    if (!d) return 0;
    int added = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL)
    {
        const char *name = de->d_name;
        size_t n = strlen(name);
        if (n < 3) continue;
        if (strcmp(name + n - 2, ".c") != 0) continue;
        if (added >= max_additional) break;
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", runtime_dir, name);
        char *p = malloc(strlen(path) + 1);
        if (!p) error("out of memory");
        strcpy(p, path);
        files[already_have + added] = p;
        added++;
    }
    closedir(d);
    // Alphabetise the newly-added entries for deterministic order
    qsort(files + already_have, added, sizeof(char *), compare_str);
    return added;
}

// Phase 1 measurement: log per-call fire counts when OPT_STATS is set.
// STAT(tag, counter, call) resets the counter, runs the call, then emits
// one line to stderr — only when OPT_STATS is set AND the count is > 0.
// The tag disambiguates call sites (e.g. "pre" vs "post1" vs "post5").
static int opt_stats = -1;   // OPT_STATS set in the environment (read once)
#define STAT(tag, counter, call) do { \
    if (opt_stats < 0) opt_stats = getenv("OPT_STATS") != NULL; \
    if (opt_stats) { \
        counter = 0; \
        call; \
        if (counter > 0) \
            fprintf(stderr, "[STATS] %s %s " #counter "=%d\n", f->name, tag, counter); \
    } else { \
        call; \
    } \
} while (0)

// Run post-OOS optimization passes + legalize + IRC on a Function.
// Does NOT emit; the caller decides what to do with the result.
//
// opt_fold_branches / opt_remove_dead_blocks are NOT re-run here: the pre-OOS
// cleanup already handled them, and OOS only inserts IK_COPY (it doesn't
// create new const-condition branches or unreachable blocks).  Measured 0
// fires corpus-wide (see Phase 1 measurement).  opt_jump_thread internally
// calls opt_remove_dead_blocks when it changes anything, so any jump-threaded
// orphans are still cleaned up.
static void run_post_oos_pipeline(Function *f) {
    // Materialise large constants first so CSE dedupes and LICM hoists them
    // (legalize used to do this last, after both had run).
    if (opt_flags & OPT_LEG_F)          legalize_materialize_consts(f);
    if (opt_flags & OPT_COPY_PROP)      STAT("post3", opt_stat_copy_alias, opt_copy_prop(f));
    verify_function(f, "copy_prop", VERIFY_POST_OOS);
    if (opt_flags & OPT_CSE)            { compute_dominators(f);
                                          STAT("post4", opt_stat_cse_alias, opt_cse(f)); }
    verify_function(f, "cse", VERIFY_POST_OOS);
    if (opt_flags & OPT_LICM)           opt_licm_const(f);
    if (opt_flags & OPT_LICM)           opt_licm(f);
    verify_function(f, "licm", VERIFY_POST_OOS);
    if (opt_flags & OPT_JUMP_THREAD)    opt_jump_thread(f);
    if (opt_flags & OPT_UNROLL)         opt_unroll_loops(f);
    verify_function(f, "jump_thread+unroll", VERIFY_POST_OOS);
    if (opt_flags & OPT_COPY_PROP)      STAT("post5", opt_stat_copy_alias, opt_copy_prop(f));
    compute_dominators(f);
    legalize_function(f);
    verify_function(f, "legalize", VERIFY_POST_OOS);
    if (getenv("DUMP_PRE_IRC")) { fprintf(stderr, "=== PRE-IRC: %s ===\n", f->name); print_function(f, stderr); }
    irc_allocate(f);
    verify_function(f, "irc", VERIFY_POST_IRC);
}

// Write a batch of static objects (a TU's globals, or one function's static
// locals) and the string literals interned along with it, and load both into
// the IR interpreter when one is running. Literals go before a function's
// static locals and after a TU's globals.
static void flush_static_data(StaticObj *objs, int strlits_first,
                              FILE *init_out, FILE *bss_out, IrSim *irsim) {
    if (strlits_first) emit_pending_strlits(init_out);
    emit_static_data(objs, init_out, bss_out);
    if (!strlits_first) emit_pending_strlits(init_out);
    if (irsim) irsim_populate_globals(irsim, objs);
    strlit_mark_emitted();
}

// ---- Functions with their own calling convention ---------------------
//
// A static function whose address is never taken, and which neither calls
// itself nor is called by any function defined before it in this file, has
// every call to it compiled after it (functions are compiled in source
// order). Its callers therefore know exactly which
// registers it writes (alloc.c records them), so it need not save the
// callee-saved ones; they keep live values only in registers it leaves
// alone. irc_set_internal marks it.

typedef struct { const char *label; int index; int addr_taken; int called_early; } IpraFn;

static IpraFn *ipra_find(IpraFn *fs, int n, const char *label) {
    for (int i = 0; i < n; i++) if (!strcmp(fs[i].label, label)) return &fs[i];
    return NULL;
}

// Walk n, recording calls made from the function at `from` (-1: outside any
// function) and non-call uses (address taken) of the file's static functions.
static void ipra_walk(Node *n, int from, IpraFn *fs, int nfs) {
    for (; n; n = n->next) {
        if (n->kind == ND_IDENT && n->symbol && n->symbol->type &&
            istype_function(n->symbol->type) && n->symbol->kind == SYM_STATIC_GLOBAL) {
            IpraFn *t = ipra_find(fs, nfs, sym_label(n->symbol));
            if (t) {
                if (!n->u.ident.is_function) t->addr_taken = 1;
                else if (from < 0 || from <= t->index) t->called_early = 1;   // itself, or an earlier caller
            }
        }
        for (int i = 0; i < 4; i++) ipra_walk(n->ch[i], from, fs, nfs);
        if (n->kind == ND_PROGRAM) return;
    }
}

static void mark_internal_functions(Node *decls) {
    int nfs = 0;
    for (Node *d = decls; d; d = d->next)
        if (d->kind == ND_DECLARATION && d->u.declaration.is_func_defn) nfs++;
    if (!nfs) return;
    IpraFn *fs = calloc(nfs, sizeof *fs);
    int k = 0;
    for (Node *d = decls; d; d = d->next) {
        if (d->kind != ND_DECLARATION || !d->u.declaration.is_func_defn) continue;
        Node *decl = d->ch[1];
        Symbol *sym = decl ? decl->symbol : NULL;
        fs[k].label = sym ? sym_label(sym) : "";
        fs[k].index = k;
        fs[k].addr_taken = !sym || sym->kind != SYM_STATIC_GLOBAL;   // only static functions qualify
        k++;
    }
    k = 0;
    for (Node *d = decls; d; d = d->next) {
        if (d->kind != ND_DECLARATION) continue;
        if (d->u.declaration.is_func_defn) {
            Node *next = d->next; d->next = NULL;      // walk this definition alone
            ipra_walk(d, k++, fs, nfs);
            d->next = next;
        } else {
            Node *next = d->next; d->next = NULL;      // initialisers can take addresses
            ipra_walk(d, -1, fs, nfs);
            d->next = next;
        }
    }
    for (int i = 0; i < nfs; i++)
        if (!fs[i].addr_taken && !fs[i].called_early && fs[i].label[0]) {
            irc_set_internal(fs[i].label);
            if (getenv("IPRA_DEBUG")) fprintf(stderr, "ipra: %s has its own convention\n", fs[i].label);
        }
    free(fs);
}

int main(int argc, char **argv)
{
    // Parse flags: -o outfile, -stats, -DNAME[=VALUE]
    FILE *out = stdout;
    int file_start = 1;
    const char *tune_args[32]; int n_tune_args = 0;
    bool show_stats = false;
    bool preprocess_only = false;
    FILE *ssa_out = NULL;  // -ssa file: write Braun SSA IR to this file after braun_function
    FILE *oos_out = NULL;  // -oos file: write post-OOS IR to this file
    FILE *irc_out = NULL;  // -irc file: write post-IRC IR to this file
    int run_oos = 0;       // -runoos: interpret post-OOS IR
    int run_irc = 0;       // -runirc: interpret post-IRC IR
    IrSim *irsim = NULL;
    const char *cmdline_defines[256];
    int num_defines = 0;
    const char *target_name = "sim";  // -target {sim|hw}; selects runtime (lib/targets/<t>/) and crt0

    while (file_start < argc && argv[file_start][0] == '-')
    {
        if (strcmp(argv[file_start], "-h") == 0 || strcmp(argv[file_start], "--help") == 0)
        {
            printf(
                "Usage: smallcc [options] <source.c> [source2.c ...]\n"
                "\n"
                "Output:\n"
                "  -o <file>          Write assembly to <file> (default: stdout)\n"
                "  -E                 Preprocess only; write preprocessed source to stdout\n"
                "\n"
                "Preprocessor:\n"
                "  -DNAME[=VALUE]     Define preprocessor macro\n"
                "  -I<dir>            Add directory to #include <...> search path\n"
                "\n"
                "Target:\n"
                "  -arch NAME         Target ISA (default cpu4; see target.c for the list)\n"
                "  -target sim|hw     Select runtime backend (default: sim).\n"
                "                     sim  = putchar via __putchar opcode -> stderr\n"
                "                     hw   = putchar writes to 0xF000 ASCII framebuffer\n"
                "\n"
                "IR dumps:\n"
                "  -ssa <file>        Write Braun SSA IR to <file> after braun_function\n"
                "  -oos <file>        Write post-OOS IR to <file> after out_of_ssa\n"
                "  -irc <file>        Write post-IRC IR to <file> after irc_allocate\n"
                "\n"
                "IR interpretation (prints r0:XXXXXXXX to stdout):\n"
                "  -runoos            Interpret post-OOS IR (skips register allocation)\n"
                "  -runirc            Interpret post-IRC IR (after register allocation)\n"
                "\n"
                "Debug:\n"
                "  -ann               Annotate assembly output with source comments\n"
                "  -g                 Emit '; @src FILE LINE' directives for the assembler's\n"
                "                     PC->source line map (consumed by sim_c -linemap)\n"
                "  -O0                Disable all optional optimization passes\n"
                "  -O1                Safe passes only (fold_br + dead_blocks + copy_prop)\n"
                "  -O / -O2           All passes (default)\n"
                "  -Opass=NAME        Enable single pass (additive)\n"
                "  -Ono-pass=NAME     Disable single pass (subtractive)\n"
                "  -Omask=0xNNNN      Set exact pass bitmask (hex)\n"
                "  -Oparam=NAME=N     Override an optimiser budget (-Oparam=list shows them)\n"
                "\n"
                "Diagnostics:\n"
                "  -stats             Print per-TU arena usage to stderr\n"
                "  -h, --help         Show this help\n"
            );
            return 0;
        }
        else if (strcmp(argv[file_start], "-o") == 0 && file_start + 1 < argc)
        {
            out = fopen(argv[file_start + 1], "w");
            if (!out) { perror(argv[file_start + 1]); return 1; }
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-stats") == 0)
        {
            show_stats = true;
            file_start++;
        }
        else if (strcmp(argv[file_start], "-E") == 0)
        {
            preprocess_only = true;
            file_start++;
        }
        else if (strncmp(argv[file_start], "-D", 2) == 0)
        {
            if (num_defines < 256)
                cmdline_defines[num_defines++] = argv[file_start] + 2;
            else {
                fprintf(stderr, "error: too many -D defines (max 256)\n");
                return 1;
            }
            file_start++;
        }
        else if (strncmp(argv[file_start], "-I", 2) == 0)
        {
            const char *dir = argv[file_start] + 2;
            if (*dir == '\0' && file_start + 1 < argc)
            {
                /* -I dir (space-separated) */
                dir = argv[file_start + 1];
                file_start++;
            }
            add_include_dir(dir);
            file_start++;
        }
        else if (strcmp(argv[file_start], "-arch") == 0 && file_start + 1 < argc)
        {
            const char *arch = argv[file_start + 1];
            const Target *t = target_find(arch);
            if (!t) { fprintf(stderr, "smallcc: unknown arch: %s (have %s)\n", arch, target_names()); return 1; }
            g_target = t;
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-target") == 0 && file_start + 1 < argc)
        {
            const char *t = argv[file_start + 1];
            if (strcmp(t, "sim") != 0 && strcmp(t, "hw") != 0) {
                fprintf(stderr, "smallcc: unknown target: %s (expected sim or hw)\n", t);
                return 1;
            }
            target_name = t;
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-ssa") == 0 && file_start + 1 < argc)
        {
            ssa_out = fopen(argv[file_start + 1], "w");
            if (!ssa_out) { perror(argv[file_start + 1]); return 1; }
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-oos") == 0 && file_start + 1 < argc)
        {
            oos_out = fopen(argv[file_start + 1], "w");
            if (!oos_out) { perror(argv[file_start + 1]); return 1; }
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-irc") == 0 && file_start + 1 < argc)
        {
            irc_out = fopen(argv[file_start + 1], "w");
            if (!irc_out) { perror(argv[file_start + 1]); return 1; }
            file_start += 2;
        }
        else if (strcmp(argv[file_start], "-runoos") == 0)
        {
            run_oos = 1;
            file_start++;
        }
        else if (strcmp(argv[file_start], "-runirc") == 0)
        {
            run_irc = 1;
            file_start++;
        }
        else if (strcmp(argv[file_start], "-ann") == 0)
        {
            flag_annotate = 1;
            file_start++;
        }
        else if (strcmp(argv[file_start], "-g") == 0)
        {
            flag_linemap = 1;
            file_start++;
        }
        else if (strncmp(argv[file_start], "-O", 2) == 0)
        {
            const char *arg = argv[file_start] + 2;
            if (strcmp(arg, "0") == 0)
                opt_flags = OPT_NONE;
            else if (strcmp(arg, "1") == 0)
                opt_flags = OPT_SAFE;
            else if (strcmp(arg, "2") == 0 || strcmp(arg, "") == 0)
                opt_flags = OPT_ALL;
            else if (strncmp(arg, "mask=", 5) == 0)
                opt_flags = (unsigned)strtoul(arg + 5, NULL, 0);
            else if (strncmp(arg, "param=", 6) == 0) {
                // applied once the target is known (below)
                if (n_tune_args < 32) tune_args[n_tune_args++] = arg + 6;
            }
            else if (strncmp(arg, "pass=", 5) == 0 || strncmp(arg, "no-pass=", 8) == 0) {
                int negate = (arg[0] == 'n');
                const char *name = negate ? arg + 8 : arg + 5;
                static const struct { const char *name; unsigned bit; } pass_tbl[] = {
                    {"fold_br",        OPT_FOLD_BR},
                    {"dead_blocks",    OPT_DEAD_BLOCKS},
                    {"copy_prop",      OPT_COPY_PROP},
                    {"cse",            OPT_CSE},
                    {"redundant_bool", OPT_REDUNDANT_BOOL},
                    {"narrow_loads",   OPT_NARROW_LOADS},
                    {"licm",           OPT_LICM},
                    {"jump_thread",    OPT_JUMP_THREAD},
                    {"unroll",         OPT_UNROLL},
                    {"leg_e",          OPT_LEG_E},
                    {"leg_f",          OPT_LEG_F},
                    {"leg_g",          OPT_LEG_G},
                    {"leg_h",          OPT_LEG_H},
                    {"scalar",         OPT_SCALAR},
                    {"loop",           OPT_LOOP},
                    {NULL, 0}
                };
                int found = 0;
                for (int j = 0; pass_tbl[j].name; j++) {
                    if (strcmp(name, pass_tbl[j].name) == 0) {
                        if (negate) opt_flags &= ~pass_tbl[j].bit;
                        else        opt_flags |= pass_tbl[j].bit;
                        found = 1;
                        break;
                    }
                }
                if (!found) {
                    fprintf(stderr, "smallcc: unknown pass name: %s\n", name);
                    return 1;
                }
            }
            else {
                fprintf(stderr, "smallcc: unknown option: %s\n", argv[file_start]);
                return 1;
            }
            file_start++;
        }
        else
        {
            fprintf(stderr, "smallcc: unknown option: %s\n", argv[file_start]);
            return 1;
        }
    }

    if (argc <= file_start)
    {
        fprintf(stderr, "Usage: smallcc [options] <source.c> [source2.c ...]\n"
                        "Run 'smallcc -h' for full option list.\n");
        return 1;
    }

    // Determine compiler binary directory for include/ and lib/ resolution
    char compiler_dir[4096];
    get_compiler_dir(argv[0], compiler_dir, sizeof(compiler_dir));

    // Optimiser budgets: the target's, then -Oparam=NAME=VALUE overrides
    // (-Oparam=list prints them).
    g_tune = g_target->tune;
    for (int i = 0; i < n_tune_args; i++) {
        if (!strcmp(tune_args[i], "list")) { tune_list(); return 0; }
        if (!tune_set(tune_args[i])) {
            fprintf(stderr, "smallcc: unknown -Oparam %s; known:\n", tune_args[i]);
            tune_list();
            return 1;
        }
    }

    // Set system include directory
    char include_dir[4096];
    snprintf(include_dir, sizeof(include_dir), "%s/include", compiler_dir);
    set_include_dir(include_dir);

    // Predefine target macro so source can #ifdef on the target.
    if (num_defines < 256)
    {
        cmdline_defines[num_defines++] =
            (strcmp(target_name, "hw") == 0) ? "__TARGET_HW__=1" : "__TARGET_SIM__=1";
    }

    // Collect lib/*.c files for headers actually #include'd by user files
    char lib_dir[4096];
    snprintf(lib_dir, sizeof(lib_dir), "%s/lib", compiler_dir);
    char *lib_files[64];
    int lib_count = collect_needed_libs(argv + file_start, argc - file_start,
                                        lib_dir, lib_files, 64);

    // Force-include every .c file in the target-specific runtime dir
    // (e.g. lib/targets/sim/_putc.c). These are not header-driven.
    char runtime_dir[4096];
    snprintf(runtime_dir, sizeof(runtime_dir), "%s/lib/targets/%s", compiler_dir, target_name);
    lib_count += collect_runtime_files(runtime_dir, lib_files, lib_count, 64 - lib_count);

    int user_count = argc - file_start;
    int tu_count = lib_count + user_count;

    // Build unified file list: lib files first, then user files
    char **all_files = malloc(tu_count * sizeof(char *));
    if (!all_files) error("out of memory");
    for (int i = 0; i < lib_count; i++)  all_files[i] = lib_files[i];
    for (int i = 0; i < user_count; i++) all_files[lib_count + i] = argv[file_start + i];

    if (run_oos || run_irc) {
        irsim = irsim_new();
        // In sim mode, suppress assembly output
        out = fopen("/dev/null", "w");
        if (!out) { perror("/dev/null"); return 1; }
    }

    if (!preprocess_only) {
        // Preamble: try target-specific crt0 first, fall back to generic,
        // then to built-in default.
        char crt0_path[4096];
        snprintf(crt0_path, sizeof(crt0_path), "%s/lib/targets/%s/crt0_cpu4.s", compiler_dir, target_name);
        FILE *crt0 = fopen(crt0_path, "r");
        if (!crt0) {
            snprintf(crt0_path, sizeof(crt0_path), "%s/lib/crt0_cpu4.s", compiler_dir);
            crt0 = fopen(crt0_path, "r");
        }
        if (crt0) {
            char buf[256];
            while (fgets(buf, sizeof(buf), crt0))
                fputs(buf, out);
            fclose(crt0);
        } else {
            fprintf(out, ".text=0\n");
            fprintf(out, "    immw     r0, 0xF000\n");
            fprintf(out, "    ssp     r0\n");
            fprintf(out, "    jl      main\n");
            fprintf(out, "    halt\n");
        }

        if (show_stats)
            fprintf(stderr, "%-4s  %-10s  %8s  %8s\n", "TU", "file", "arena_before", "arena_used");
    }

    // For CPU4: defer all globals/strlits to after all functions.
    // Two buffers so the emitted layout separates initialized data (RODATA:
    // strlits, initialized globals, initialized static locals) from BSS
    // (zero-init globals/static-locals). The crt0 only zero-fills BSS, so
    // this keeps string literals and other initialized data intact on hw.
    FILE *init_buf = tmpfile();
    FILE *bss_buf  = tmpfile();
    if (!init_buf || !bss_buf) { perror("tmpfile"); return 1; }

    for (int tu = 0; tu < tu_count; tu++)
    {
        size_t arena_before = arena.used;

        token_ctx.filename = all_files[tu];
        char *raw = read_file(all_files[tu]);

        /* Apply -D command-line defines before preprocessing each TU.
           reset_tu() -> reset_preprocessor() clears them, so re-add here. */
        for (int d = 0; d < num_defines; d++)
        {
            const char *def = cmdline_defines[d];
            const char *eq  = strchr(def, '=');
            char name[64];
            if (eq)
            {
                size_t nlen = (size_t)(eq - def);
                if (nlen >= sizeof(name)) nlen = sizeof(name) - 1;
                memcpy(name, def, nlen);
                name[nlen] = '\0';
                pp_define(name, eq + 1);
            }
            else
            {
                strncpy(name, def, sizeof(name) - 1);
                name[sizeof(name) - 1] = '\0';
                pp_define(name, "1");
            }
        }

        char *source = preprocess(raw, all_files[tu]);

        if (preprocess_only) {
            /* Only emit preprocessed output for user files, not auto-included lib TUs */
            if (tu >= lib_count) {
                if (tu > lib_count)
                    fprintf(out, "\n");
                if (user_count > 1)
                    fprintf(out, "# %s\n", all_files[tu]);
                fputs(source, out);
            }
            reset_preprocessor();
            continue;
        }

        reset_tu(tu);
        make_basic_types();

        token_ctx.user_input = source;
        token_ctx.current = tokenise(source);
#ifdef DEBUG_ENABLED
        print_tokens();
#endif
        Node *node = program();
#ifdef DEBUG_ENABLED
        print_tree(node, 0);
        print_symbol_table(type_ctx.symbol_table, 0);
        print_type_table();
#endif
        resolve_symbols(node);
        derive_types(node);
        insert_coercions(node);
        finalize_local_offsets();
#ifdef DEBUG_ENABLED
        print_tree(node, 0);
        print_symbol_table(type_ctx.symbol_table, 0);
        print_type_table();
#endif

        if (flag_annotate)
            set_ann_source(source);

        {
            // Nanopass pipeline: Node* → SSA → IRC → CPU4
            // Phase 1: emit global variables and top-level string literals
            flush_static_data(lower_globals(node), 0, init_buf, bss_buf, irsim);
            // Phase 2: compile each function directly from Node* to SSA
            Node *decls = (node && node->kind == ND_PROGRAM) ? node->ch[0] : node;
            mark_internal_functions(decls);
            for (Node *d = decls; d; d = d->next) {
                if (d->kind != ND_DECLARATION || !d->u.declaration.is_func_defn) continue;
                Function *f = braun_function(d);
                braun_register_inline_candidate(d);
                flush_static_data(braun_take_static_locals(), 1, init_buf, bss_buf, irsim);
                if (f) {
                    if (ssa_out) { fprintf(ssa_out, "=== SSA: %s ===\n", f->name); print_function(f, ssa_out); }
                    split_critical_edges(f);
                    // Braun leaves approximate use counts (trivial-phi removal
                    // redirects uses without recounting); make them exact before
                    // any pass reads them (issue 0010). verify.c holds every
                    // pass to exactness from here on.
                    recount_uses(f);
                    verify_function(f, "braun+split", VERIFY_PRE_OOS);
                    // Pre-OOS cleanup: CFG-structural, no phis/copies needed
                    if (opt_flags & OPT_FOLD_BR)        STAT("pre", opt_stat_fold_br,  opt_fold_branches(f));
                    if (opt_flags & OPT_DEAD_BLOCKS)    STAT("pre", opt_stat_dead_blk, opt_remove_dead_blocks(f));
                    verify_function(f, "pre-cleanup", VERIFY_PRE_OOS);
                    if (g_tune.frame_promote && (opt_flags & OPT_SCALAR)) opt_frame_promote(f);
                    verify_function(f, "frame-promote", VERIFY_PRE_OOS);
                    compute_dominators(f);
                    // Pre-OOS pattern simplification: feed cleaner IR to GVN
                    if (opt_flags & OPT_REDUNDANT_BOOL) opt_redundant_bool(f);
                    if (opt_flags & OPT_NARROW_LOADS)   opt_narrow_loads(f);
                    if (opt_flags & OPT_SCALAR) {
                        STAT("pre",  opt_stat_kb_change, opt_known_bits(f));
                        STAT("pre",  opt_stat_sext,      opt_sext_idiom(f));
                        STAT("pre",  opt_stat_bd_change, opt_bitwise_dist(f));
                        opt_range_check(f);
                    }
                    // Re-run the CFG cleanup: R2K's phi-select fold turns
                    // inlined `pred ? 1 : 0` skeletons into convergent
                    // branches that opt_fold_branches can now remove.
                    // Dominators are recomputed below for the passes that
                    // need them.
                    if (opt_flags & OPT_FOLD_BR)     STAT("pre2", opt_stat_fold_br,  opt_fold_branches(f));
                    if (opt_flags & OPT_DEAD_BLOCKS) STAT("pre2", opt_stat_dead_blk, opt_remove_dead_blocks(f));
                    compute_dominators(f);
                    if (opt_flags & OPT_CSE) STAT("pre-cse", opt_stat_cse_alias, opt_pre_oos_cse(f));
                    if (opt_flags & OPT_CSE) opt_load_cse(f);
                    verify_function(f, "pre-simplify+cse", VERIFY_PRE_OOS);
                    if (opt_flags & OPT_SCALAR) opt_narrow_wrap_range(f);
                    if (opt_flags & OPT_LOOP) {
                        opt_scalar_promote(f);
                        opt_addr_iv(f);
                        opt_lsr(f);
                        opt_downcount(f);
                    }
                    verify_function(f, "loop-opts", VERIFY_PRE_OOS);
                    // Frame and scalar promotion add phis after the first split.
                    if (split_critical_edges(f)) compute_dominators(f);
                    out_of_ssa(f);
                    verify_function(f, "oos", VERIFY_OOS);
                    if (oos_out) { fprintf(oos_out, "=== OOS: %s ===\n", f->name); print_function(f, oos_out); }
                    if (run_oos && irsim) { irsim_add_function(irsim, f); continue; }
                    run_post_oos_pipeline(f);
                    if (irc_out) { fprintf(irc_out, "=== IRC: %s ===\n", f->name); print_function(f, irc_out); }
                    if (getenv("DUMP_IR")) { fprintf(stderr, "=== after irc ===\n"); print_function(f, stderr); }
                    if (run_irc && irsim) { irsim_add_function(irsim, f); continue; }
                    emit_function(f, out);
                }
            }
        }
        harvest_globals();

        if (show_stats)
        {
            size_t tu_used = arena.used - arena_before;
            fprintf(stderr, "%-4d  %-10s  %8zu  %8zu\n",
                    tu, all_files[tu], arena_before, tu_used);
        }
    }

    // Flush deferred globals after all functions.
    //   _globals_start: first byte of all global data (code/data boundary)
    //   _bss_start: first byte of zero-init data
    //   _bss_end:   one-past-last byte of zero-init data
    //   _globals_end: one-past-last byte of all global data
    // crt0 zero-fills [_bss_start, _bss_end).
    if (!run_oos && !run_irc) {
        fprintf(out, "    align\n");
        fprintf(out, "_globals_start:\n");
        emit_const_pool(out);
        char xbuf[4096];
        size_t n;
        rewind(init_buf);
        while ((n = fread(xbuf, 1, sizeof(xbuf), init_buf)) > 0)
            fwrite(xbuf, 1, n, out);
        fprintf(out, "_bss_start:\n");
        rewind(bss_buf);
        while ((n = fread(xbuf, 1, sizeof(xbuf), bss_buf)) > 0)
            fwrite(xbuf, 1, n, out);
        fprintf(out, "_bss_end:\n");
        fprintf(out, "_globals_end:\n");
    }
    fclose(init_buf);
    fclose(bss_buf);

    if (show_stats)
        fprintf(stderr, "arena total: %zu / %zu bytes (%.1f%%)\n",
                arena.used, arena.cap,
                100.0 * (double)arena.used / (double)arena.cap);

    if (irsim) {
        uint32_t result = irsim_call_main(irsim);
        printf("r0:%08x\n", result);
        irsim_free(irsim);
    }

    if (out != stdout) fclose(out);
    if (ssa_out) fclose(ssa_out);
    if (oos_out) fclose(oos_out);
    if (irc_out) fclose(irc_out);
    return 0;
}


