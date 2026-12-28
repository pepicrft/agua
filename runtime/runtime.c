// The Agua runtime. The compiler puts this file in front of the C it generates.
//
// Every value is 64 bits: an integer, or a pointer to a reference-counted object. Values never change once shared, so
// they cannot form cycles and reference counting frees all of them. An object with one owner may be edited in place.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef int64_t I;
typedef struct Type Type;
typedef struct Obj { I rc; Type *ty; } Obj; // rc < 0: a constant, never freed
typedef Obj *P;
typedef struct { I err; I v; } R; // what a function with `fails` returns

typedef struct { const char *name; I n; const char *const *fields; Type *const *types; } Variant;
enum { T_INT, T_BOOL, T_UNIT, T_STR, T_LIST, T_DATA, T_MAP, T_BYTES };
struct Type { int kind; const char *name; Type *elem; I nvars; const Variant *vars; I (*inv)(P); Type *val; };

typedef struct { Obj h; I tag; I f[]; } Data;
typedef struct { Obj h; I len, cap; I v[]; } List;
typedef struct { Obj h; I len, cap; char b[]; } Str;
// Keys and values alternate in `kv`, in insertion order. `slots` maps a hash to an entry's number plus one.
typedef struct { Obj h; I len, cap, *kv, n_slots; int32_t *slots; } Map;

static Type Ty_Int = {T_INT}, Ty_Bool = {T_BOOL}, Ty_Unit = {T_UNIT}, Ty_Str = {T_STR}, Ty_Bytes = {T_BYTES}, Ty_StrList = {T_LIST, .elem = &Ty_Str};

#define D(p) ((Data *)(p))
#define L(p) ((List *)(p))
#define S(p) ((Str *)(p))
#define M(p) ((Map *)(p))
#define OWN __attribute__((cleanup(drop)))
#define UNIQUE(p) ((p)->rc == 1)

// ---- Traps ----

static char trap_msg[8192];
static const char *trap_pos = "";
static jmp_buf *search_jmp; // set while the test runner is trying an input
static I search_steps, search_limit;
static char *stack_base;
#define STACK_MAX (6 << 20) // main threads get 8 MiB on Linux and macOS
enum { CASE_FAILED = 1, CASE_TOO_LONG };

static _Noreturn void trap(const char *msg, const char *pos) {
  if (msg != trap_msg) snprintf(trap_msg, sizeof trap_msg, "%s", msg);
  trap_pos = pos;
  if (search_jmp) longjmp(*search_jmp, CASE_FAILED);
  fflush(stdout);
  fprintf(stderr, "trap: %s\n  at %s\n", trap_msg, pos);
  exit(101);
}

// Runs at every function entry and loop iteration.
static inline void tick(void) {
  char here;
  if (__builtin_expect(stack_base - &here > STACK_MAX, 0)) trap("the stack overflowed", "a function that calls itself too deeply");
#ifdef AGUA_TEST
  if (search_jmp && ++search_steps > search_limit) longjmp(*search_jmp, CASE_TOO_LONG);
#endif
}

#define ARITH(name, op, what)                                                                                          \
  static inline I name(I a, I b, const char *pos) {                                                                    \
    I r;                                                                                                               \
    if (__builtin_expect(op(a, b, &r), 0)) trap("integer overflow in `" what "`", pos);                                \
    return r;                                                                                                          \
  }
ARITH(add, __builtin_add_overflow, "+")
ARITH(sub, __builtin_sub_overflow, "-")
ARITH(mul, __builtin_mul_overflow, "*")
static inline I divi(I a, I b, const char *pos) {
  if (b == 0) trap("division by zero", pos);
  if (b == -1) return sub(0, a, pos);
  return a / b;
}
static inline I modi(I a, I b, const char *pos) {
  if (b == 0) trap("division by zero", pos);
  return b == -1 ? 0 : a % b;
}

// ---- Memory ----

static void *alloc(size_t n) {
  void *p = malloc(n);
  if (!p) { fputs("out of memory\n", stderr); exit(102); }
  return p;
}
static inline bool boxed(const Type *t) { return t->kind >= T_STR; }
static inline P keep(P p) {
  if (p->rc > 0) p->rc++;
  return p;
}

// Freed objects wait in a list linked through `rc`, so dropping a long chain does not recurse.
static P dying;
static void rel(P p);
static void reap(void) {
  static bool busy;
  if (busy) return;
  busy = true;
  while (dying) {
    P p = dying;
    dying = (P)p->rc;
    if (p->ty->kind == T_LIST && boxed(p->ty->elem)) {
      for (I i = 0; i < L(p)->len; i++) rel((P)L(p)->v[i]);
    } else if (p->ty->kind == T_DATA) {
      const Variant *v = &p->ty->vars[D(p)->tag];
      for (I i = 0; i < v->n; i++) if (boxed(v->types[i])) rel((P)D(p)->f[i]);
    } else if (p->ty->kind == T_MAP) {
      for (I i = 0; i < M(p)->len; i++) {
        if (boxed(p->ty->elem)) rel((P)M(p)->kv[2 * i]);
        if (boxed(p->ty->val)) rel((P)M(p)->kv[2 * i + 1]);
      }
      free(M(p)->kv);
      free(M(p)->slots);
    }
    free(p);
  }
  busy = false;
}
// `p` is empty for a field whose last reader took it.
static inline void rel(P p) {
  if (p && p->rc > 0 && --p->rc == 0) {
    p->rc = (I)dying;
    dying = p;
    reap();
  }
}
static inline void drop(P *p) {
  if (*p) { P q = *p; *p = 0; rel(q); }
}
static inline P take(P *p) { P q = *p; *p = 0; return q; }
static inline void put(P *slot, P v) { P old = *slot; *slot = v; if (old) rel(old); }

static P mkdata(Type *t, I tag) {
  Data *d = alloc(sizeof *d + t->vars[tag].n * sizeof(I));
  d->h = (Obj){1, t};
  d->tag = tag;
  return (P)d;
}
// `{ ..base }`: the base itself when nothing else can see it, otherwise a copy.
static P edit(P p) {
  if (UNIQUE(p)) return p;
  P q = mkdata(p->ty, 0);
  const Variant *v = p->ty->vars;
  for (I i = 0; i < v->n; i++) {
    D(q)->f[i] = D(p)->f[i];
    if (boxed(v->types[i]) && D(p)->f[i]) keep((P)D(p)->f[i]);
  }
  rel(p);
  return q;
}
// Nothing reads this field again, so it moves out if the object has one owner.
static P take_field(P p, I i) {
  P x = (P)D(p)->f[i];
  if (!UNIQUE(p)) return keep(x);
  D(p)->f[i] = 0;
  return x;
}
static P mklist(Type *t, I len, I cap) {
  List *l = alloc(sizeof *l + cap * sizeof(I));
  *l = (List){{1, t}, len, cap};
  return (P)l;
}
static P mkstr(const char *b, I len) {
  Str *s = alloc(sizeof *s + len + 1);
  *s = (Str){{1, &Ty_Str}, len, len};
  if (len) memcpy(s->b, b, len);
  s->b[len] = 0;
  return (P)s;
}

// ---- Text ----

typedef struct { char *b; I len, cap; } Buf;
static void buf_add(Buf *b, const char *s, I n) {
  if (b->len + n + 1 > b->cap) {
    b->cap = (b->len + n + 1) * 2;
    b->b = realloc(b->b, b->cap);
    if (!b->b) { fputs("out of memory\n", stderr); exit(102); }
  }
  memcpy(b->b + b->len, s, n);
  b->len += n;
  b->b[b->len] = 0;
}
static void buf_c(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
static P buf_str(Buf *b) {
  P s = mkstr(b->b, b->len);
  free(b->b);
  return s;
}

static void show(Buf *b, I v, const Type *t) {
  char num[32];
  switch (t->kind) {
  case T_INT: buf_add(b, num, snprintf(num, sizeof num, "%lld", (long long)v)); return;
  case T_BOOL: buf_c(b, v ? "true" : "false"); return;
  case T_UNIT: buf_c(b, "()"); return;
  case T_STR:
    buf_c(b, "\"");
    for (I i = 0; i < S(v)->len; i++) {
      char c = S(v)->b[i];
      if (c == '\n') buf_c(b, "\\n");
      else if (c == '\t') buf_c(b, "\\t");
      else if (c == '\r') buf_c(b, "\\r");
      else { if (c == '"' || c == '\\' || c == '$') buf_c(b, "\\"); buf_add(b, &c, 1); }
    }
    buf_c(b, "\"");
    return;
  case T_LIST:
    buf_c(b, "[");
    for (I i = 0; i < L(v)->len; i++) { if (i) buf_c(b, ", "); show(b, L(v)->v[i], t->elem); }
    buf_c(b, "]");
    return;
  case T_BYTES: buf_add(b, num, snprintf(num, sizeof num, "<%lld bytes>", (long long)S(v)->len)); return;
  case T_MAP:
    buf_c(b, "{");
    for (I i = 0; i < M(v)->len; i++) {
      if (i) buf_c(b, ", ");
      show(b, M(v)->kv[2 * i], t->elem);
      buf_c(b, ": ");
      show(b, M(v)->kv[2 * i + 1], t->val);
    }
    buf_c(b, "}");
    return;
  case T_DATA: {
    const Variant *k = &t->vars[D(v)->tag];
    buf_c(b, k->name);
    if (!k->n && !k->fields) return;
    buf_c(b, k->fields ? " { " : "(");
    for (I i = 0; i < k->n; i++) {
      if (i) buf_c(b, ", ");
      if (k->fields) { buf_c(b, k->fields[i]); buf_c(b, ": "); }
      show(b, D(v)->f[i], k->types[i]);
    }
    buf_c(b, k->fields ? " }" : ")");
  }
  }
}
// Interpolation writes text as it is; nested inside another value it is quoted.
static void interp(Buf *b, I v, const Type *t) {
  if (t->kind == T_STR) buf_add(b, S(v)->b, S(v)->len);
  else show(b, v, t);
}

// ---- Comparison ----

static I find(const Map *m, I key);
static bool same(I a, I b, const Type *t) {
  if (!boxed(t) || a == b) return a == b;
  if (t->kind == T_STR || t->kind == T_BYTES) return S(a)->len == S(b)->len && !memcmp(S(a)->b, S(b)->b, S(a)->len);
  if (t->kind == T_LIST) {
    if (L(a)->len != L(b)->len) return false;
    for (I i = 0; i < L(a)->len; i++) if (!same(L(a)->v[i], L(b)->v[i], t->elem)) return false;
    return true;
  }
  if (t->kind == T_MAP) {
    if (M(a)->len != M(b)->len) return false;
    for (I i = 0; i < M(a)->len; i++) {
      I j = find(M(b), M(a)->kv[2 * i]);
      if (j < 0 || !same(M(a)->kv[2 * i + 1], M(b)->kv[2 * j + 1], t->val)) return false;
    }
    return true;
  }
  if (D(a)->tag != D(b)->tag) return false;
  const Variant *k = &t->vars[D(a)->tag];
  for (I i = 0; i < k->n; i++) if (!same(D(a)->f[i], D(b)->f[i], k->types[i])) return false;
  return true;
}
static I cmp(P a, P b) {
  I n = S(a)->len < S(b)->len ? S(a)->len : S(b)->len;
  int c = memcmp(S(a)->b, S(b)->b, n);
  return c ? c : S(a)->len - S(b)->len;
}
static uint64_t mix(uint64_t h, uint64_t x) { h = (h ^ x) * 0x9E3779B97F4A7C15; return h ^ h >> 29; }
static uint64_t hash(I v, const Type *t) {
  uint64_t h = 7;
  if (t->kind == T_STR || t->kind == T_BYTES) for (I i = 0; i < S(v)->len; i++) h = (h ^ (unsigned char)S(v)->b[i]) * 0x100000001B3;
  else if (t->kind == T_LIST) for (I i = 0; i < L(v)->len; i++) h = mix(h, hash(L(v)->v[i], t->elem));
  else if (t->kind == T_MAP) for (I i = 0; i < M(v)->len; i++) h += hash(M(v)->kv[2 * i], t->elem); // in any order
  else if (t->kind == T_DATA) {
    const Variant *k = &t->vars[D(v)->tag];
    h = mix(h, D(v)->tag);
    for (I i = 0; i < k->n; i++) h = mix(h, hash(D(v)->f[i], k->types[i]));
  } else h = v;
  return mix(h, 1);
}
// The number of the entry with this key, or -1.
static I find(const Map *m, I key) {
  if (!m->len) return -1;
  for (I i = hash(key, m->h.ty->elem) & (m->n_slots - 1);; i = (i + 1) & (m->n_slots - 1)) {
    I n = m->slots[i];
    if (!n) return -1;
    if (same(m->kv[2 * (n - 1)], key, m->h.ty->elem)) return n - 1;
  }
}
static bool is_text(P s, const char *b, I n) { return S(s)->len == n && !memcmp(S(s)->b, b, n); }

// ---- Contracts and assertions ----

static _Noreturn void broken(const char *fn, const char *kind, const char *src, const char *pos) {
  snprintf(trap_msg, sizeof trap_msg, "`%s` broke `%s %s`", fn, kind, src);
  trap(trap_msg, pos);
}
static _Noreturn void bad_call(const char *fn, const char *src, const char *pos) {
  snprintf(trap_msg, sizeof trap_msg, "this call breaks `%s`'s `requires %s`", fn, src);
  trap(trap_msg, pos);
}
static _Noreturn void trap_value(const char *what, I v, const Type *t, const char *pos) {
  Buf b = {0};
  show(&b, v, t);
  snprintf(trap_msg, sizeof trap_msg, "%s %s", what, b.b);
  trap(trap_msg, pos);
}
static _Noreturn void unequal(const char *src, I a, I b, const Type *t, const char *pos) {
  Buf x = {0}, y = {0};
  show(&x, a, t);
  show(&y, b, t);
  snprintf(trap_msg, sizeof trap_msg, "assert %s\n    left:  %s\n    right: %s", src, x.b, y.b);
  trap(trap_msg, pos);
}
static _Noreturn void user_trap(P msg, const char *pos) { trap(S(msg)->b, pos); }

// ---- Built-in functions: each one consumes its arguments ----

static I at(P xs, I i, const char *pos) {
  if (i < 0 || i >= L(xs)->len) {
    snprintf(trap_msg, sizeof trap_msg, "index %lld is outside a list of %lld", (long long)i, (long long)L(xs)->len);
    trap(trap_msg, pos);
  }
  return L(xs)->v[i];
}
static P grow_list(P xs, I extra) {
  I len = L(xs)->len, need = len + extra;
  if (UNIQUE(xs)) {
    if (need <= L(xs)->cap) return xs;
    I cap = need * 2;
    List *l = realloc(xs, sizeof *l + cap * sizeof(I));
    if (!l) { fputs("out of memory\n", stderr); exit(102); }
    l->cap = cap;
    return (P)l;
  }
  P ys = mklist(xs->ty, len, need * 2);
  if (len) memcpy(L(ys)->v, L(xs)->v, len * sizeof(I));
  if (boxed(xs->ty->elem)) for (I i = 0; i < len; i++) keep((P)L(ys)->v[i]);
  rel(xs);
  return ys;
}
static I rt_len(P xs, Type *t) { I n = L(xs)->len; rel(xs); return n; }
static P rt_push(P xs, I x, Type *t) {
  xs = grow_list(xs, 1);
  L(xs)->v[L(xs)->len++] = x;
  return xs;
}
static P rt_set(P xs, I i, I x, Type *t) {
  at(xs, i, "a call to `set`");
  xs = grow_list(xs, 0);
  if (boxed(t->elem)) rel((P)L(xs)->v[i]);
  L(xs)->v[i] = x;
  return xs;
}
static P cat_list(P a, P b) {
  a = grow_list(a, L(b)->len);
  for (I i = 0, n = L(b)->len; i < n; i++) {
    L(a)->v[L(a)->len++] = L(b)->v[i];
    if (boxed(a->ty->elem)) keep((P)L(b)->v[i]);
  }
  rel(b);
  return a;
}
static P cat_str(P a, P b) {
  I n = S(a)->len, m = S(b)->len;
  if (!UNIQUE(a) || n + m > S(a)->cap) {
    I cap = (n + m) * 2;
    Str *s = alloc(sizeof *s + cap + 1);
    *s = (Str){{1, &Ty_Str}, n, cap};
    memcpy(s->b, S(a)->b, n);
    rel(a);
    a = (P)s;
  }
  memcpy(S(a)->b + n, S(b)->b, m);
  S(a)->len = n + m;
  S(a)->b[n + m] = 0;
  rel(b);
  return a;
}
static P rt_chars(P s, Type *t) {
  P out = mklist(t, 0, S(s)->len);
  for (I i = 0; i < S(s)->len;) {
    I n = 1;
    while (i + n < S(s)->len && ((unsigned char)S(s)->b[i + n] & 0xC0) == 0x80) n++;
    L(out)->v[L(out)->len++] = (I)mkstr(S(s)->b + i, n);
    i += n;
  }
  rel(s);
  return out;
}
static P rt_split(P s, P sep, Type *t) {
  if (!S(sep)->len) trap("`split` needs a separator; use `chars` to split every character", "a call to `split`");
  P out = mklist(t, 0, 4);
  char *from = S(s)->b, *end = from + S(s)->len;
  for (char *p = from; p + S(sep)->len <= end;) {
    if (memcmp(p, S(sep)->b, S(sep)->len)) { p++; continue; }
    out = rt_push(out, (I)mkstr(from, p - from), t);
    from = p += S(sep)->len;
  }
  out = rt_push(out, (I)mkstr(from, end - from), t);
  rel(s);
  rel(sep);
  return out;
}
static P rt_join(P xs, P sep, Type *t) {
  Buf b = {0};
  buf_c(&b, "");
  for (I i = 0; i < L(xs)->len; i++) {
    if (i) buf_add(&b, S(sep)->b, S(sep)->len);
    buf_add(&b, S(L(xs)->v[i])->b, S(L(xs)->v[i])->len);
  }
  rel(xs);
  rel(sep);
  return buf_str(&b);
}
static bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static P rt_trim(P s, Type *t) {
  char *a = S(s)->b, *z = a + S(s)->len;
  while (a < z && is_space(*a)) a++;
  while (a < z && is_space(z[-1])) z--;
  P out = mkstr(a, z - a);
  rel(s);
  return out;
}
static P some(Type *option, I v) { P o = mkdata(option, 1); D(o)->f[0] = v; return o; }
static P rt_parse_int(P s, Type *t) {
  char *p = S(s)->b, *end = p + S(s)->len;
  bool neg = p < end && *p == '-', ok = p + neg < end;
  I n = 0;
  for (p += neg; ok && p < end; p++) {
    ok = *p >= '0' && *p <= '9' && !__builtin_mul_overflow(n, 10, &n) && !__builtin_sub_overflow(n, *p - '0', &n);
  }
  if (!neg) ok = ok && !__builtin_sub_overflow(0, n, &n); // built up as a negative, which reaches the smallest integer
  rel(s);
  return ok ? some(t, n) : mkdata(t, 0);
}

static I rt_size(P s, Type *t) { I n = S(s)->len; rel(s); return n; }
static I rt_byte(P s, I i, Type *t) {
  if (i < 0 || i >= S(s)->len) {
    snprintf(trap_msg, sizeof trap_msg, "byte %lld is outside a text of %lld", (long long)i, (long long)S(s)->len);
    trap(trap_msg, "a call to `byte`");
  }
  I b = (unsigned char)S(s)->b[i];
  rel(s);
  return b;
}
static P rt_slice(P s, I from, I to, Type *t) {
  I n = S(s)->len;
  if (from < 0 || to < from || to > n) {
    snprintf(trap_msg, sizeof trap_msg, "bytes %lld to %lld are outside a text of %lld", (long long)from, (long long)to, (long long)n);
    trap(trap_msg, "a call to `slice`");
  }
  if ((from < n && (S(s)->b[from] & 0xC0) == 0x80) || (to < n && (S(s)->b[to] & 0xC0) == 0x80))
    trap("this cuts a character in two", "a call to `slice`");
  P out = mkstr(S(s)->b + from, to - from);
  rel(s);
  return out;
}

static P rt_find_text(P s, P part, I from, Type *t) {
  I n = S(s)->len, m = S(part)->len, at = -1;
  if (from < 0 || from > n) {
    snprintf(trap_msg, sizeof trap_msg, "byte %lld is outside a text of %lld", (long long)from, (long long)n);
    trap(trap_msg, "a call to `find_text`");
  }
  for (I i = from; i + m <= n && at < 0; i++) if (!memcmp(S(s)->b + i, S(part)->b, m)) at = i;
  rel(s);
  rel(part);
  return at < 0 ? mkdata(t, 0) : some(t, at);
}
static P rt_empty_bytes(Type *t) { P b = mkstr("", 0); b->ty = &Ty_Bytes; return b; }
static P bytes_room(P b, I extra) {
  I n = S(b)->len;
  if (UNIQUE(b) && n + extra <= S(b)->cap) return b;
  I cap = (n + extra) * 2;
  Str *s = alloc(sizeof *s + cap + 1);
  *s = (Str){{1, &Ty_Bytes}, n, cap};
  memcpy(s->b, S(b)->b, n);
  rel(b);
  return (P)s;
}
static P rt_push_bytes(P b, I v, I width, Type *t) {
  b = bytes_room(b, width);
  for (I i = 0; i < width; i++) S(b)->b[S(b)->len++] = (char)((uint64_t)v >> 8 * i);
  return b;
}
static P rt_set_bytes(P b, I at, I v, I width, Type *t) {
  if (at < 0 || at + width > S(b)->len) trap("these bytes are outside the buffer", "a call to `set_bytes`");
  b = bytes_room(b, 0);
  for (I i = 0; i < width; i++) S(b)->b[at + i] = (char)((uint64_t)v >> 8 * i);
  return b;
}
static P rt_push_text(P b, P s, Type *t) {
  b = bytes_room(b, S(s)->len);
  memcpy(S(b)->b + S(b)->len, S(s)->b, S(s)->len);
  S(b)->len += S(s)->len;
  rel(s);
  return b;
}
static P rt_push_all(P b, P c, Type *t) { return rt_push_text(b, c, t); }
static I rt_byte_count(P b, Type *t) { return rt_size(b, t); }
static I rt_byte_at(P b, I i, Type *t) { return rt_byte(b, i, t); }
static void in_bytes(P b, I from, I to, const char *where) {
  if (from < 0 || to < from || to > S(b)->len) trap("these bytes are outside the buffer", where);
}
static I rt_number_at(P b, I i, I width, Type *t) {
  in_bytes(b, i, i + width, "a call to `number_at`");
  uint64_t n = 0;
  for (I k = width; k-- > 0;) n = n << 8 | (unsigned char)S(b)->b[i + k];
  rel(b);
  return (I)n;
}
static P rt_copy_text(P b, I from, I to, Type *t) {
  in_bytes(b, from, to, "a call to `copy_text`");
  P s = mkstr(S(b)->b + from, to - from);
  rel(b);
  return s;
}
static P rt_copy_bytes(P b, I from, I to, Type *t) {
  in_bytes(b, from, to, "a call to `copy_bytes`");
  P s = rt_copy_text(b, from, to, t);
  s->ty = &Ty_Bytes;
  return s;
}
static I rt_digest(P b, I seed, Type *t) {
  I n = S(b)->len;
  uint64_t h = (uint64_t)seed * 5545529020109919103u + n;
  for (I i = 0; i < n; i += 8) {
    uint64_t x = 0;
    memcpy(&x, S(b)->b + i, n - i < 8 ? n - i : 8);
    x *= 5545529020109919103u;
    h = (h ^ x ^ x >> 32) * 5970901372927662009u;
    h ^= h >> 29;
  }
  h *= 2207594729465964107u;
  rel(b);
  return (I)(h ^ h >> 32);
}
static I rt_bit_and(I a, I b, Type *t) { return a & b; }
static I rt_bit_or(I a, I b, Type *t) { return a | b; }
static I rt_bit_xor(I a, I b, Type *t) { return a ^ b; }
static I rt_shift_left(I a, I n, Type *t) { return n < 0 || n > 63 ? 0 : (I)((uint64_t)a << n); }
static I rt_shift_right(I a, I n, Type *t) { return n < 0 || n > 63 ? 0 : (I)((uint64_t)a >> n); }

static P mkmap(Type *t, I cap, I n_slots) {
  Map *m = alloc(sizeof *m);
  *m = (Map){{1, t}, 0, cap, alloc(cap * 2 * sizeof(I)), n_slots, calloc(n_slots, sizeof(int32_t))};
  if (!m->slots) { fputs("out of memory\n", stderr); exit(102); }
  return (P)m;
}
static void index_entry(Map *m, I n) {
  I i = hash(m->kv[2 * n], m->h.ty->elem) & (m->n_slots - 1);
  while (m->slots[i]) i = (i + 1) & (m->n_slots - 1);
  m->slots[i] = n + 1;
}
static P rt_map(Type *t) { return mkmap(t, 4, 8); }
static P rt_put(P p, I key, I value, Type *t) {
  Map *m = M(p);
  if (!UNIQUE(p) || m->len == m->cap) { // move, or copy, into a map with room; at most half the slots are used
    I cap = m->len == m->cap ? m->cap * 2 : m->cap;
    Map *big = M(mkmap(p->ty, cap, cap * 2));
    big->len = m->len;
    memcpy(big->kv, m->kv, m->len * 2 * sizeof(I));
    for (I i = 0; i < m->len; i++) {
      index_entry(big, i);
      if (UNIQUE(p)) continue;
      if (boxed(p->ty->elem)) keep((P)big->kv[2 * i]);
      if (boxed(p->ty->val)) keep((P)big->kv[2 * i + 1]);
    }
    if (UNIQUE(p)) m->len = 0;
    rel(p);
    m = big;
  }
  I n = find(m, key);
  if (n >= 0) {
    if (boxed(m->h.ty->val)) rel((P)m->kv[2 * n + 1]);
    if (boxed(m->h.ty->elem)) rel((P)key);
    m->kv[2 * n + 1] = value;
  } else {
    m->kv[2 * m->len] = key;
    m->kv[2 * m->len + 1] = value;
    index_entry(m, m->len++);
  }
  return (P)m;
}
static P rt_lookup(P m, I key, Type *t) {
  I n = find(M(m), key), v = n < 0 ? 0 : M(m)->kv[2 * n + 1];
  P out = n < 0 ? mkdata(t, 0) : some(t, boxed(m->ty->val) ? (I)keep((P)v) : v);
  if (boxed(m->ty->elem)) rel((P)key);
  rel(m);
  return out;
}
static I rt_has(P m, I key, Type *t) {
  bool out = find(M(m), key) >= 0;
  if (boxed(m->ty->elem)) rel((P)key);
  rel(m);
  return out;
}
static P rt_keys(P m, Type *t) {
  P out = mklist(t, 0, M(m)->len);
  for (I i = 0; i < M(m)->len; i++) {
    I k = M(m)->kv[2 * i];
    out = rt_push(out, boxed(t->elem) ? (I)keep((P)k) : k, t);
  }
  rel(m);
  return out;
}

// ---- What the outside world provides to `main` ----

typedef struct Inst { const void *const *ops; struct Inst **slot, *prev; I n; const char *boxed; I *st; } Inst;
static void leave(Inst *i) {
  *i->slot = i->prev;
  for (I k = 0; k < i->n; k++) if (i->boxed[k]) rel((P)i->st[k]);
}

static int host_argc;
static char **host_argv;
static P file_error(Type *t, P path) {
  int e = errno;
  if (e == ENOENT || e == EACCES || e == EPERM) {
    P o = mkdata(t, e == ENOENT ? 0 : 1);
    D(o)->f[0] = (I)path;
    return o;
  }
  Buf b = {0};
  buf_add(&b, S(path)->b, S(path)->len);
  buf_c(&b, ": ");
  buf_c(&b, strerror(e));
  rel(path);
  P o = mkdata(t, 2);
  D(o)->f[0] = (I)buf_str(&b);
  return o;
}
static I host_Console_print(P s, Type *t, Type *e) {
  fwrite(S(s)->b, 1, S(s)->len, stdout);
  putchar('\n');
  rel(s);
  return 0;
}
static I host_Console_print_error(P s, Type *t, Type *e) {
  fflush(stdout);
  fwrite(S(s)->b, 1, S(s)->len, stderr);
  fputc('\n', stderr);
  rel(s);
  return 0;
}
static P host_Console_read_line(Type *t, Type *e) {
  char *line = 0;
  size_t cap = 0;
  fflush(stdout);
  ssize_t n = getline(&line, &cap, stdin);
  P out = n < 0 ? mkdata(t, 0) : some(t, (I)mkstr(line, n && line[n - 1] == '\n' ? n - 1 : n));
  free(line);
  return out;
}
static R host_Files_read(P path, Type *t, Type *e) {
  FILE *f = fopen(S(path)->b, "rb");
  if (!f) return (R){1, (I)file_error(e, path)};
  Buf b = {0};
  buf_c(&b, "");
  char chunk[65536];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f))) buf_add(&b, chunk, n);
  if (ferror(f)) {
    P error = file_error(e, path);
    fclose(f);
    free(b.b);
    return (R){1, (I)error};
  }
  fclose(f);
  rel(path);
  return (R){0, (I)buf_str(&b)};
}
static R host_Files_read_bytes(P path, Type *t, Type *e) {
  R r = host_Files_read(path, t, e);
  if (!r.err) ((P)r.v)->ty = &Ty_Bytes;
  return r;
}
static R host_Files_write(P path, P text, Type *t, Type *e) {
  FILE *f = fopen(S(path)->b, "wb");
  bool ok = f && fwrite(S(text)->b, 1, S(text)->len, f) == (size_t)S(text)->len;
  if (f) ok = !fclose(f) && ok;
  rel(text);
  if (!ok) return (R){1, (I)file_error(e, path)};
  rel(path);
  return (R){0, 0};
}
static R host_Files_write_program(P path, P code, Type *t, Type *e) {
  remove(S(path)->b);
  R r = host_Files_write(keep(path), code, t, e);
  if (!r.err) chmod(S(path)->b, 0755);
  rel(path);
  return r;
}
static R host_Files_replace(P path, P data, Type *t, Type *e) {
  Buf b = {0};
  buf_add(&b, S(path)->b, S(path)->len);
  for (char *c = b.b + 1; *b.b && *c; c++) if (*c == '/') { *c = 0; mkdir(b.b, 0777); *c = '/'; }
  char id[32];
  snprintf(id, sizeof id, ".%lld", (long long)getpid());
  buf_c(&b, id);
  P draft = buf_str(&b);
  R r = host_Files_write(keep(draft), data, t, e);
  int code = errno;
  if (r.err || rename(S(draft)->b, S(path)->b)) {
    if (r.err) rel((P)r.v); else { code = errno; remove(S(draft)->b); }
    errno = code;
    r = (R){1, (I)file_error(e, keep(path))};
  }
  rel(draft);
  rel(path);
  return r;
}
static int by_name(const void *a, const void *b) { return strcmp(S(*(P *)a)->b, S(*(P *)b)->b); }
static R host_Files_list(P path, Type *t, Type *e) {
  DIR *d = opendir(S(path)->b);
  if (!d) return (R){1, (I)file_error(e, path)};
  P out = mklist(t, 0, 8);
  for (struct dirent *f; (f = readdir(d));)
    if (strcmp(f->d_name, ".") && strcmp(f->d_name, "..")) out = rt_push(out, (I)mkstr(f->d_name, strlen(f->d_name)), t);
  closedir(d);
  rel(path);
  qsort(L(out)->v, L(out)->len, sizeof(I), by_name);
  return (R){0, (I)out};
}
static R host_Files_remove(P path, Type *t, Type *e) {
  if (remove(S(path)->b)) return (R){1, (I)file_error(e, path)};
  rel(path);
  return (R){0, 0};
}
static I host_Clock_now_ms(Type *t, Type *e) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (I)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#ifndef MSG_NOSIGNAL // macOS has an option of the socket for it
#define MSG_NOSIGNAL 0
#endif
static R net_error(Type *e, int code) {
  if (code == EAGAIN || code == EINPROGRESS || code == ETIMEDOUT) return (R){1, (I)mkdata(e, 0)};
  P o = mkdata(e, 1);
  D(o)->f[0] = (I)mkstr(strerror(code), strlen(strerror(code)));
  return (R){1, (I)o};
}
// A socket connected to an address, or -1.
static int dial(int kind, P address, I port, I ms) {
  I n = S(address)->len;
  struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
  struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
  if (n == 4) memcpy(&v4.sin_addr, S(address)->b, 4);
  if (n == 16) memcpy(&v6.sin6_addr, S(address)->b, 16);
  rel(address);
  if (n != 4 && n != 16) { errno = EAFNOSUPPORT; return -1; }
  int s = socket(n == 4 ? AF_INET : AF_INET6, kind, 0);
  if (s < 0) return -1;
  fcntl(s, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
  setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
  if (ms < 1) ms = 1;
  struct timeval wait = {ms / 1000, ms % 1000 * 1000};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
  // Small writes leave at once. Otherwise the second of two waits until the other side confirms the first, often 40 ms.
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
  if (!connect(s, n == 4 ? (void *)&v4 : (void *)&v6, n == 4 ? sizeof v4 : sizeof v6)) return s;
  int code = errno;
  close(s);
  errno = code;
  return -1;
}
static bool send_all(int s, P data) {
  for (I at = 0, n = S(data)->len; at < n;) {
    ssize_t done = send(s, S(data)->b + at, n - at, MSG_NOSIGNAL);
    if (done < 0 && errno != EINTR) return false;
    if (done > 0) at += done;
  }
  return true;
}
static R receive_some(int s, Type *e) {
  static char room[65536];
  ssize_t n;
  do n = recv(s, room, sizeof room, 0); while (n < 0 && errno == EINTR);
  if (n < 0) return net_error(e, errno);
  P b = mkstr(room, n);
  b->ty = &Ty_Bytes;
  return (R){0, (I)b};
}
static R host_Net_connect(P address, I port, I ms, Type *t, Type *e) {
  int s = dial(SOCK_STREAM, address, port, ms);
  return s < 0 ? net_error(e, errno) : (R){0, s};
}
static R host_Net_write(I s, P data, Type *t, Type *e) {
  R r = send_all((int)s, data) ? (R){0, 0} : net_error(e, errno);
  rel(data);
  return r;
}
static R host_Net_read(I s, Type *t, Type *e) { return receive_some((int)s, e); }
static I host_Net_close(I s, Type *t, Type *e) { close((int)s); return 0; }
static R host_Net_ask(P address, I port, P question, I ms, Type *t, Type *e) {
  int s = dial(SOCK_DGRAM, address, port, ms);
  R r = s >= 0 && send_all(s, question) ? receive_some(s, e) : net_error(e, errno);
  if (s >= 0) close(s);
  rel(question);
  return r;
}
static P host_Random_bytes(I count, Type *t, Type *e) {
  I n = count < 0 ? 0 : count;
  P b = mkstr("", 0);
  b->ty = &Ty_Bytes;
  b = bytes_room(b, n);
  for (I at = 0; at < n; at += 256)
    if (getentropy(S(b)->b + at, n - at < 256 ? n - at : 256)) { fprintf(stderr, "no random bytes: %s\n", strerror(errno)); exit(102); }
  S(b)->len = n;
  return b;
}
static P host_Process_args(Type *t, Type *e) {
  P out = mklist(t, 0, host_argc);
  for (int i = 1; i < host_argc; i++) out = rt_push(out, (I)mkstr(host_argv[i], strlen(host_argv[i])), t);
  return out;
}
static P host_Process_variable(P name, Type *t, Type *e) {
  const char *v = getenv(S(name)->b);
  rel(name);
  return v ? some(t, (I)mkstr(v, strlen(v))) : mkdata(t, 0);
}

// Runs a program and waits for it. 127 means it could not start; 128 + n means signal n ended it.
static I host_Process_run(P command, Type *t, Type *e) {
  I n = L(command)->len;
  char *argv[n + 1];
  for (I i = 0; i < n; i++) argv[i] = S(L(command)->v[i])->b;
  argv[n] = 0;
  fflush(stdout);
  int status = 127 << 8;
  pid_t pid = n ? fork() : -1;
  if (!pid) {
    execvp(argv[0], argv);
    _exit(127);
  }
  if (pid > 0) while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  rel(command);
  return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}
static P host_Process_platform(Type *t, Type *e) {
#if defined(__APPLE__)
  const char *p = "macos-arm64";
#elif defined(__aarch64__)
  const char *p = "linux-arm64";
#else
  const char *p = "linux-x64";
#endif
  return mkstr(p, strlen(p));
}
static I host_Process_exit(I code, Type *t, Type *e) { exit((int)code); }
// A new, empty directory for scratch files. The caller removes it.
static P host_Process_temp_dir(Type *t, Type *e) {
  const char *base = getenv("TMPDIR");
  char path[4096];
  snprintf(path, sizeof path, "%s/agua-XXXXXX", base && *base ? base : "/tmp");
  if (!mkdtemp(path)) { fprintf(stderr, "cannot create %s: %s\n", path, strerror(errno)); exit(102); }
  return mkstr(path, strlen(path));
}

// ---- Searching for counterexamples ----
//
// An input is built from a tape of numbers. Shrinking edits the tape and rebuilds the input, so one shrinker works for
// every type. Zero always means the simplest choice.
#ifdef AGUA_TEST

typedef struct {
  const char *name, *pos;
  bool contract;
  I n;
  Type *const *types;
  bool (*pre)(I *);
  bool (*run)(I *); // false when the function returned a failure, which leaves `ensures` unchecked
} Case;

#define TAPE_MAX 4096
typedef struct { uint64_t v[TAPE_MAX]; I n, pos; bool replay, bad; } Tape;
static uint64_t rng;
static const I *pool_ints; static I n_pool_ints;
static const P *pool_strs; static I n_pool_strs;

// Values already in the input being built. Reusing them makes lookups hit and duplicates appear.
static I seen_ints[32], seen_strs[32], n_seen_ints, n_seen_strs;

static uint64_t roll(uint64_t bound) {
  rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
  return rng % bound;
}
// The next choice: read from the tape on a replay, otherwise `fresh`, which is written to it.
static uint64_t choice(Tape *t, uint64_t fresh) {
  if (t->pos >= TAPE_MAX) { t->bad = true; return 0; }
  uint64_t v = !t->replay ? fresh : t->pos < t->n ? t->v[t->pos] : 0;
  t->v[t->pos++] = v;
  return v;
}
static uint64_t draw(Tape *t, uint64_t bound) { return choice(t, t->replay ? 0 : roll(bound)) % bound; }

static I pick_int(void) {
  // Mostly small numbers, then ones already used or near the program's own literals, then up to 32 bits.
  uint64_t k = roll(8);
  if (k == 5 && n_seen_ints) return seen_ints[roll(n_seen_ints)];
  if (k == 6 && n_pool_ints) return pool_ints[roll(n_pool_ints)] + (I)roll(3) - 1;
  I max = k == 7 ? 1ll << 32 : k < 3 ? 10 : 100;
  return (I)roll(2 * max + 1) - max;
}

// How deeply values of a type must nest, so generation can stop. 9 stands for "too deep".
static I height(const Type *t, I fuel);
static I var_height(const Variant *v, I fuel) {
  I h = 0;
  for (I i = 0; i < v->n; i++) { I x = height(v->types[i], fuel); if (x > h) h = x; }
  return h;
}
static I height(const Type *t, I fuel) {
  if (t->kind != T_DATA) return 0;
  if (!fuel) return 9;
  I best = 9;
  for (I i = 0; i < t->nvars && best; i++) { I h = var_height(&t->vars[i], fuel - 1); if (h < best) best = h; }
  return best + 1 > 9 ? 9 : best + 1;
}

static I gen(Type *t, Tape *tape, I depth) {
  if (depth > 40) tape->bad = true;
  if (tape->bad) longjmp(*search_jmp, CASE_TOO_LONG);
  switch (t->kind) {
  case T_UNIT: return 0;
  case T_BOOL: return draw(tape, 2);
  case T_INT: {
    // However it was picked, the tape holds the number itself: 0, -1, 1, -2.. as 0, 1, 2, 3.., so it can shrink.
    I n = tape->replay ? 0 : pick_int();
    uint64_t v = choice(tape, n < 0 ? 2 * (uint64_t)-n - 1 : 2 * (uint64_t)n);
    n = v & 1 ? -(I)(v / 2) - 1 : (I)(v / 2);
    if (n_seen_ints < 32) seen_ints[n_seen_ints++] = n;
    return n;
  }
  case T_STR: {
    uint64_t k = draw(tape, 8);
    if (k >= 5 && n_seen_strs) return (I)keep((P)seen_strs[draw(tape, n_seen_strs)]);
    if (k == 4 && n_pool_strs) return (I)keep(pool_strs[draw(tape, n_pool_strs)]);
    static const char *const chars[] = {"a", "b", "c", "A", "0", "1", "9", " ", ",", "-", "\n", "\"", "é", "水"};
    Buf b = {0};
    buf_c(&b, "");
    while (b.len < 24 && draw(tape, 5)) buf_c(&b, chars[draw(tape, sizeof chars / sizeof *chars)]);
    P s = buf_str(&b);
    if (n_seen_strs < 32) seen_strs[n_seen_strs++] = (I)keep(s);
    return (I)s;
  }
  case T_LIST: {
    P xs = mklist(t, 0, 4);
    I max = depth < 3 ? 12 : depth < 6 ? 2 : 0;
    while (L(xs)->len < max && draw(tape, 6)) xs = rt_push(xs, gen(t->elem, tape, depth + 1), t);
    return (I)xs;
  }
  case T_BYTES: {
    P b = rt_empty_bytes(t);
    while (S(b)->len < 24 && draw(tape, 5)) b = rt_push_bytes(b, draw(tape, 256), 1, t);
    return (I)b;
  }
  case T_MAP: {
    P m = rt_map(t);
    I max = depth < 3 ? 8 : depth < 6 ? 2 : 0;
    for (I n = 0; n < max && draw(tape, 6); n++) {
      I k = gen(t->elem, tape, depth + 1);
      m = rt_put(m, k, gen(t->val, tape, depth + 1), t);
    }
    return (I)m;
  }
  }
  // Shallow variants come first, so a zero picks one. Deep in a value, only the shallowest are allowed.
  I order[t->nvars], heights[t->nvars], n = 0;
  for (I h = 0; h <= 9; h++)
    for (I i = 0; i < t->nvars; i++)
      if (var_height(&t->vars[i], 8) == h) { heights[n] = h; order[n++] = i; }
  I allowed = n;
  if (depth >= 5) for (allowed = 1; allowed < n && heights[allowed] == heights[0]; allowed++) {}
  I tag = allowed > 1 ? order[draw(tape, allowed)] : order[0];
  P o = mkdata(t, tag);
  for (I i = 0; i < t->vars[tag].n; i++) D(o)->f[i] = gen(t->vars[tag].types[i], tape, depth + 1);
  if (t->inv && !t->inv(o)) longjmp(*search_jmp, CASE_TOO_LONG);
  return (I)o;
}

enum { PASSED, FAILED, SKIPPED };
static I args[64], n_args; // the current input, owned until the next one
static Type *const *arg_types;

static int try_case(const Case *c, Tape *tape) {
  jmp_buf jmp;
  volatile bool running = false;
  search_jmp = &jmp;
  search_steps = 0;
  dying = 0;
  tape->pos = 0;
  tape->bad = false;
  while (n_seen_strs) rel((P)seen_strs[--n_seen_strs]);
  n_seen_ints = 0;
  while (n_args) if (boxed(arg_types[--n_args])) rel((P)args[n_args]);
  arg_types = c->types;
  int out = PASSED;
  switch (setjmp(jmp)) {
  case 0:
    for (I i = 0; i < c->n; i++) { args[i] = gen(c->types[i], tape, 0); n_args = i + 1; }
    if (c->pre && !c->pre(args)) { out = SKIPPED; break; }
    running = true;
    if (!c->run(args)) out = SKIPPED;
    break;
  case CASE_FAILED: out = running ? FAILED : SKIPPED; break;
  default: out = SKIPPED;
  }
  search_jmp = 0;
  return out;
}

// Keeps `next` if it still fails in the same place.
static bool better(const Case *c, Tape *best, Tape *next, const char *pos) {
  next->replay = true;
  if (try_case(c, next) != FAILED || strcmp(trap_pos, pos)) return false;
  next->n = next->pos;
  *best = *next;
  return true;
}
static void shrink(const Case *c, Tape *best) {
  static Tape next;
  const char *pos = trap_pos;
  best->n = best->pos;
  I budget = 4000;
  for (bool progress = true; progress && budget > 0;) {
    progress = false;
    for (I size = 8; size; size /= 2) // delete runs of choices
      for (I i = best->n - size; i >= 0 && budget-- > 0; i--) {
        if (i + size > best->n) continue;
        next = *best;
        memmove(next.v + i, next.v + i + size, (next.n - i - size) * sizeof *next.v);
        next.n -= size;
        progress |= better(c, best, &next, pos);
      }
    for (I i = 0; i < best->n; i++) { // then make each choice as small as it can be
      uint64_t lo = 0, step = 1;
      while (i < best->n && lo < best->v[i] && budget-- > 0) {
        next = *best;
        next.v[i] = lo;
        if (better(c, best, &next, pos)) { progress = true; break; }
        // Smaller numbers failed to reproduce it; close in on the current one, keeping its parity (its sign).
        uint64_t gap = best->v[i] - lo;
        step = gap / 2;
        lo = gap <= 2 ? lo + 1 : best->v[i] - (step & ~1ull);
      }
    }
    for (I i = 0; i < best->n; i++) // and lower pairs together, for numbers that only fail relative to each other
      for (I j = i + 1; j < best->n && j < i + 16; j++) {
        uint64_t by = best->v[i] < best->v[j] ? best->v[i] : best->v[j];
        for (by &= ~1ull; by && budget-- > 0; by = by / 2 & ~1ull) {
          next = *best;
          next.v[i] -= by;
          next.v[j] -= by;
          if (better(c, best, &next, pos)) { progress = true; break; }
        }
      }
  }
  best->replay = true;
  try_case(c, best); // leaves the arguments and message of the smallest failure
}

static bool run_case(const Case *c, I runs) {
  static Tape tape;
  I passed = 0, tries = 0, limit = c->n ? runs : 1;
  rng = 0x9E3779B97F4A7C15;
  search_limit = c->n ? 2000000 : 2000000000;
  // Give up on a precondition that almost nothing meets, and on a function that keeps running out of steps.
  I total_steps = 0;
  while (passed < limit && tries < limit * 20 && total_steps < 400000000) {
    tape.replay = false;
    int out = try_case(c, &tape);
    total_steps += search_steps;
    tries++;
    if (out == PASSED) passed++;
    if (out != FAILED) continue;
    if (c->n) shrink(c, &tape);
    printf("FAIL  %s\n", c->name);
    if (c->n) {
      Buf b = {0};
      for (I i = 0; i < c->n; i++) { if (i) buf_c(&b, ", "); show(&b, args[i], c->types[i]); }
      printf("  counterexample: %s(%s)\n", c->contract ? c->name : "", b.b);
      free(b.b);
    }
    printf("  %s\n    at %s\n", trap_msg, trap_pos);
    return false;
  }
  if (!passed) {
    printf("FAIL  %s\n  %s\n    at %s\n", c->name,
           c->n ? "none of the inputs tried could be checked: they broke `requires`, returned a failure or ran too long" : "ran too long", c->pos);
    return false;
  }
  if (!c->n) printf("ok    %s\n", c->name);
  else printf("ok    %s: held for %lld inputs%s\n", c->name, (long long)passed, passed < limit ? " (few inputs got that far)" : "");
  return true;
}

static int run_cases(const Case *cases, I n, I runs) {
  if (!n) { puts("nothing to test: write a `test`, or give a function a `requires` or `ensures`"); return 1; }
  I failed = 0;
  for (I i = 0; i < n; i++) failed += !run_case(&cases[i], runs);
  printf("\n%lld passed, %lld failed\n", (long long)(n - failed), (long long)failed);
  return failed ? 1 : 0;
}
#endif

// ---- Generated code ----
