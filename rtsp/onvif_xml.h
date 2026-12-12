/* A bounded tree for the element/attribute subset used by SOAP. Spans point
 * into one request. No DTD, entity expansion, external resources or allocation. */
#include <ctype.h>

struct span { const char *p; size_t n; };
struct attribute { struct span name, value; };
struct element {
    struct span name, value;
    int parent, first, attrs;
};
struct document {
    struct element nodes[96];
    struct attribute attrs[160];
    int count, used;
};

static int same(struct span a, struct span b)
{
    return a.n == b.n && (!a.n || !memcmp(a.p, b.p, a.n));
}

static int equals(struct span a, const char *s)
{
    return same(a, (struct span){s, strlen(s)});
}

static int copy_text(struct span s, char *out, size_t cap)
{
    if (!s.n || s.n >= cap) return 0;
    memcpy(out, s.p, s.n);
    out[s.n] = 0;
    return 1;
}

static const char *spaces(const char *p)
{
    while (isspace((unsigned char)*p)) ++p;
    return p;
}

static struct span name_at(const char **at)
{
    const char *p = *at;
    while (*p && (isalnum((unsigned char)*p) || strchr("_:-.", *p))) ++p;
    struct span s = {*at, (size_t)(p - *at)};
    *at = p;
    return s;
}

static int parse_xml(struct document *d, const char *p)
{
    int parent = 0;
    d->count = d->used = 0;
    p = spaces(p);
    if (!strncmp(p, "<?xml ", 6)) {
        p = strstr(p, "?>");
        if (!p) return 0;
        p = spaces(p + 2);
    }
    while (*p) {
        if (*p != '<') {
            const char *end = strchr(p, '<');
            if (!parent || !end || d->nodes[parent].value.n) return 0;
            const char *trim = end;
            while (trim > p && isspace((unsigned char)trim[-1])) --trim;
            d->nodes[parent].value = (struct span){p, (size_t)(trim - p)};
            p = end;
        } else if (p[1] == '/') {
            p += 2;
            if (!parent || !same(name_at(&p), d->nodes[parent].name)) return 0;
            parent = d->nodes[parent].parent;
            p = spaces(p);
            if (*p++ != '>') return 0;
        } else {
            if ((!parent && d->count) || d->count >= 95) return 0;
            ++p;
            int id = ++d->count;
            struct element *e = &d->nodes[id];
            *e = (struct element){.name = name_at(&p), .parent = parent, .first = d->used};
            if (!e->name.n) return 0;
            for (;;) {
                p = spaces(p);
                if (*p == '/' || *p == '>') break;
                if (d->used == 160) return 0;
                struct attribute *a = &d->attrs[d->used++];
                a->name = name_at(&p);
                if (!a->name.n) return 0;
                for (int j = e->first; j < d->used - 1; ++j)
                    if (same(d->attrs[j].name, a->name)) return 0;
                ++e->attrs;
                p = spaces(p);
                if (*p++ != '=') return 0;
                p = spaces(p);
                char quote = *p++;
                if (quote != '"' && quote != '\'') return 0;
                const char *end = strchr(p, quote);
                if (!end || memchr(p, '<', end - p)) return 0;
                a->value = (struct span){p, (size_t)(end - p)};
                p = end + 1;
            }
            if (*p == '/') ++p;
            else parent = id;
            if (*p++ != '>') return 0;
        }
        p = spaces(p);
    }
    return d->count && !parent;
}

static struct span attr(const struct document *d, int id, const char *name)
{
    const struct element *e = &d->nodes[id];
    for (int i = e->first; i < e->first + e->attrs; ++i)
        if (equals(d->attrs[i].name, name)) return d->attrs[i].value;
    return (struct span){0};
}

static int named(const struct document *d, int id, const char *ns, const char *local)
{
    if (!id) return 0;
    struct span n = d->nodes[id].name;
    const char *colon = memchr(n.p, ':', n.n);
    char decl[64] = "xmlns";
    if (colon) {
        size_t len = colon - n.p;
        if (!len || len + 7 > sizeof decl) return 0;
        decl[5] = ':';
        memcpy(decl + 6, n.p, len);
        n.n -= len + 1;
        n.p = colon + 1;
    }
    if (!equals(n, local)) return 0;
    for (; id; id = d->nodes[id].parent) {
        struct span v = attr(d, id, decl);
        if (v.p) return equals(v, ns);
    }
    return 0;
}

static int child(const struct document *d, int parent, const char *ns, const char *local)
{
    if (!parent) return 0;
    int found = 0;
    for (int i = parent + 1; i <= d->count; ++i)
        if (d->nodes[i].parent == parent && named(d, i, ns, local)) {
            if (found) return 0;
            found = i;
        }
    return found;
}
