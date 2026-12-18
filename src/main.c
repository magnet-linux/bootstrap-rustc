#include "ir.h"
#include <errno.h>

bool verbose;

static void usage(void) {
    fatal("usage: brc [-v] [--cfg key[=value]] [--crate name=lib.rs]... [-o output.s] input.rs");
}

static const char *key(const char **arg) {
    const char *s = *arg;
    const char *sep = strchr(s, '=');
    if (!sep || sep == s)
        usage();
    *arg = sep+1;
    return intern(s, sep-s);
}

static Crate *new_crate(void) {
    Crate *c = NEW(Crate);
    c->edition = "2024";
    for (int i = 0; i < crates.cap; i++) {
        Entry e = crates.entries[i];
        if (e.key)
            put(&c->deps, e.key, e.value);
    }
    return c;
}

int main(int argc, char **argv) {
    Crate *c = new_crate();
    const char *input = NULL, *output = NULL;
    bool clients = false;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (eq(arg, "-v")) {
            verbose = true;
        } else if (eq(arg, "--cfg") && i+1 < argc) {
            set_cfg(c, argv[++i]);
        } else if (eq(arg, "--emit-macros")) {
            clients = true;
        } else if (eq(arg, "--edition") && i+1 < argc) {
            const char *ed = argv[++i];
            if (!eq(ed, "2015") && !eq(ed, "2018") && !eq(ed, "2021") && !eq(ed, "2024"))
                fatal("unsupported Rust edition '%s'", ed);
            c->edition = ed;
        } else if (eq(arg, "--env") && i+1 < argc) {
            const char *value = argv[++i];
            const char *name = key(&value);
            put(&c->env, name, (void *)value);
        } else if (eq(arg, "--extern") && i+1 < argc) {
            const char *value = argv[++i];
            const char *alias = key(&value);
            Crate *dep = get(&crates, value);
            if (!dep)
                fatal("unknown crate '%s'", value);
            put(&c->deps, alias, dep);
        } else if (eq(arg, "--plugin") && i+1 < argc) {
            const char *name = argv[++i];
            c->name = strchr(name, '=') ? key(&name) : name;
            import_clients(c, name);
            c = new_crate();
        } else if (eq(arg, "--crate") && i+1 < argc) {
            const char *path = argv[++i];
            c->name = key(&path);
            if (get(&crates, c->name))
                fatal("duplicate crate '%s'", c->name);
            parse_crate(c, path);
            c = new_crate();
        } else if (eq(arg, "-o") && i+1 < argc) {
            output = argv[++i];
        } else if (*arg == '-' || input) {
            usage();
        } else {
            input = arg;
        }
    }
    if ((input != NULL) == clients)
        usage();
    if (input) {
        c->name = "main";
        parse_crate(c, input);
    }
    FILE *tmp = tmpfile();
    if (!tmp)
        fatal("cannot create temporary file: %s", strerror(errno));
    generate(clients ? NULL : c, tmp);
    if (fflush(tmp) || fseek(tmp, 0, SEEK_SET))
        fatal("cannot rewind temporary file");
    FILE *dest = output ? fopen(output, "w") : stdout;
    if (!dest)
        fatal("cannot open %s: %s", output, strerror(errno));
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), tmp)))
        if (fwrite(buf, 1, n, dest) != n)
            fatal("cannot write assembly");
    if (ferror(tmp) || fclose(tmp) || fclose(dest))
        fatal("assembly output failed");
    return 0;
}
