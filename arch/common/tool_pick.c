/* tool_pick.c — a sentence that asks for a calculator, a note or a timer
 * (track D, D1; docs/architecture/30-module/research/generative-desktop.md 4).
 *
 * A fixed table, no mind. It would rather miss a request than open a tool nobody
 * asked for: the tool's name must be followed by a request, with nothing but small
 * words between, and the request must end the sentence. So 「電卓を開いて計算した」 (a
 * story), 「電卓って何？」 (a question), 「開かないで」 and 「妹が電卓を貸してくれない」 (about
 * somebody) give nothing. A timer also opens on a bare time: 「3分のタイマー」,
 * "3 minute timer".
 *
 * Plain C, no libc and no kernel calls; the test is tests/host/tool_pick_test.c. */
#include "tool_pick.h"

#define NB 512          /* the normalised sentence; a longer one is not a request */
#define NT 48           /* words of an English sentence                           */

typedef struct { const char *s; int kind; } WORD;

static int alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

/* the length of w if s has it at i, else 0. s ends in 0. */
static int at(const char *s, int i, const char *w)
{
    int n = 0;
    while (w[n]) {
        if (s[i + n] != w[n]) return 0;
        n++;
    }
    return n;
}

/* like at(), but an ASCII word must stand alone ("open" is not in "openai") */
static int word_at(const char *s, int i, const char *w)
{
    int n = at(s, i, w);
    if (n == 0) return 0;
#ifndef TOOL_NC_WORD_EDGE    /* falsifier: a word inside a word counts -> P-no red */
    if (alnum(w[0]) && i > 0 && alnum(s[i - 1])) return 0;
    if (alnum(w[n - 1]) && alnum(s[i + n])) return 0;
#endif
    return n;
}

static int any_at(const char *s, int i, const char *const *tab)
{
    for (int k = 0; tab[k]; k++) {
        int n = word_at(s, i, tab[k]);
        if (n) return n;
    }
    return 0;
}

/* lower case, full-width ASCII and the ideographic space to ASCII, a curly
 * apostrophe to '. Every rule keeps or shrinks the length. */
static int normalise(const char *t, int len, char *o)
{
    int n = 0;
    for (int i = 0; i < len; ) {
        unsigned char c = (unsigned char)t[i];
        if (n >= NB - 1) return -1;
        if (c == 0xEF && i + 2 < len) {
            unsigned char d = (unsigned char)t[i + 1], e = (unsigned char)t[i + 2];
            int v = -1;
            if (d == 0xBC && e >= 0x81 && e <= 0xBF) v = 0x21 + (e - 0x81);
            if (d == 0xBD && e >= 0x80 && e <= 0x9E) v = 0x60 + (e - 0x80);
            if (v >= 0) {
                o[n++] = (char)((v >= 'A' && v <= 'Z') ? v + 32 : v);
                i += 3;
                continue;
            }
        }
        if (c == 0xE3 && i + 2 < len && (unsigned char)t[i + 1] == 0x80 &&
            (unsigned char)t[i + 2] == 0x80) { o[n++] = ' '; i += 3; continue; }
        if (c == 0xE2 && i + 2 < len && (unsigned char)t[i + 1] == 0x80 &&
            (unsigned char)t[i + 2] == 0x99) { o[n++] = '\''; i += 3; continue; }
        if (c == 0) return -1;
        if (c == '\t' || c == '\r') c = ' ';
        o[n++] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
        i++;
    }
    o[n] = 0;
    return n;
}

/* ---- times ------------------------------------------------------------- */

/* a number at i in hundredths ("1.5" = 150, 「十五」 = 1500); the bytes used, or 0.
 * A number too large to matter stays at the cap. */
static int number_at(const char *s, int i, long *v100)
{
    static const char *const kan[] = { "〇","一","二","三","四","五","六","七","八","九", 0 };
    const long cap = 1000000L;           /* over a day in any unit; x100 fits a 32-bit long (Windows) */
    int j = i;
    long v = 0;
    if (i > 0 && ((s[i - 1] >= '0' && s[i - 1] <= '9') || s[i - 1] == '.')) return 0;
    if (s[j] >= '0' && s[j] <= '9') {
        while (s[j] >= '0' && s[j] <= '9') { if (v < cap) v = v * 10 + (s[j] - '0'); j++; }
        v *= 100;
        if (s[j] == '.' && s[j + 1] >= '0' && s[j + 1] <= '9') {
            j++;
            for (int f = 10; s[j] >= '0' && s[j] <= '9'; j++, f /= 10) v += f * (s[j] - '0');
        }
        *v100 = v;
        return j - i;
    }
    long unit = 0;                       /* the digit waiting for 十 or 百 */
    for (int seen = 0; ; ) {
        int n = 0;
        if ((n = at(s, j, "百")) != 0)      { v += (unit ? unit : 1) * 100; unit = 0; }
        else if ((n = at(s, j, "十")) != 0) { v += (unit ? unit : 1) * 10;  unit = 0; }
        else for (int k = 0; kan[k]; k++)
            if ((n = at(s, j, kan[k])) != 0) { unit = unit * 10 + k; break; }
        if (n == 0) { if (!seen) return 0; break; }
        if (v > 100000 || unit > 100000) return 0;
        seen = 1;
        j += n;
    }
    *v100 = (v + unit) * 100;
    return j - i;
}

/* one time at i ("3分半", "1時間30分", "90 second"): the bytes used, or 0.
 * *sec is the seconds, or 0 when it is out of 1..TOOL_SEC_MAX or not whole. */
static int time_at(const char *s, int i, int *sec)
{
    static const struct { const char *w; int u; } U[] = {
        { "時間", 3600 }, { "分間", 60 }, { "分", 60 }, { "秒間", 1 }, { "秒", 1 },
        { "hours", 3600 }, { "hour", 3600 }, { "hrs", 3600 }, { "hr", 3600 }, { "h", 3600 },
        { "minutes", 60 }, { "minute", 60 }, { "mins", 60 }, { "min", 60 }, { "m", 60 },
        { "seconds", 1 }, { "second", 1 }, { "secs", 1 }, { "sec", 1 }, { "s", 1 }, { 0, 0 }
    };
    long long sum = 0;                   /* hundredths of a second */
    int j = i;
    for (;;) {
        long v;
        int k = j, n;
        while (j > i && s[k] == ' ') k++;
        n = number_at(s, k, &v);
        if (n == 0) break;
        k += n;
        while (s[k] == ' ' || s[k] == '-') k++;
        int u = 0;
        for (int q = 0; U[q].w; q++) {
            n = at(s, k, U[q].w);
            if (n && !(alnum(U[q].w[0]) && alnum(s[k + n]))) { u = U[q].u; k += n; break; }
        }
        if (u == 0) break;
        sum += (long long)v * u;
        n = at(s, k, "半");
        if (n) { sum += (long long)u * 50; k += n; }
        j = k;
    }
    if (j == i) return 0;
    *sec = (sum >= 100 && sum <= (long long)TOOL_SEC_MAX * 100 && sum % 100 == 0)
           ? (int)(sum / 100) : 0;
    return j - i;
}

/* the only time in the whole sentence; 0 if there is none or more than one */
static int only_time(const char *s, int n)
{
    int got = 0, sec = 0;
    for (int i = 0; i < n; ) {
        int v, k = time_at(s, i, &v);
        if (k) { got++; sec = v; i += k; }
        else i++;
    }
    return got == 1 ? sec : 0;
}

/* ---- a Japanese request: the tool, small words, a request, the end ------- */

static const WORD tools[] = {
    { "電卓", TOOL_CALC }, { "でんたく", TOOL_CALC }, { "計算機", TOOL_CALC },
    { "calculator", TOOL_CALC }, { "calc", TOOL_CALC },
    { "メモ", TOOL_NOTE }, { "notepad", TOOL_NOTE }, { "memo", TOOL_NOTE }, { "note", TOOL_NOTE },
    { "タイマー", TOOL_TIMER }, { "timer", TOOL_TIMER }, { 0, 0 }
};

static int tool_at(const char *s, int i, int *kind)
{
    for (int k = 0; tools[k].s; k++) {
        int n = word_at(s, i, tools[k].s);
        if (n) { *kind = tools[k].kind; return n; }
    }
    return 0;
}

/* may stand between the tool and the request */
static const char *const ja_gap[] = {
    " ", "、", "を", "が", "も", "で", "に", "の", "帳", "アプリ", "画面", "ちょっと",
    "一つ", "ひとつ", "1つ", "新しい", "今すぐ", "すぐ", "早く", "もう一度", "また", 0
};
/* "do it" */
static const char *const ja_do[] = {
    "開いて", "ひらいて", "開けて", "あけて", "出して", "だして", "作って", "つくって",
    "起動して", "立ち上げて", "見せて", "みせて", "セットして", "かけて", "始めて", "はじめて",
    "スタートして", "用意して", "貸して", "使わせて", "お願い", "おねがい", "ください", "下さい",
    "ちょうだい", "頂戴", "つけて", "よろしく", "openして", "open", "開け", "起動", 0
};
/* "I want": with a ? it asks the other side, so it is no request */
static const char *const ja_want[] = {
    "ほしい", "欲しい", "使いたい", "つかいたい", "開きたい", "ひらきたい", "出したい",
    "取りたい", "とりたい", "書きたい", "かきたい", 0
};
/* polite endings; longer ones first */
static const char *const ja_tail[] = {
    "くれませんか", "くれません", "くれますか", "くれます", "くれないか", "くれない", "くれる", "くれ",
    "もらえませんか", "もらえません", "もらえますか", "もらえます", "もらえない", "もらえる",
    "いただけますか", "ください", "下さい", "ちょうだい", "頂戴", "お願いします", "お願い",
    "おねがいします", "おねがい", "します", "んだけど", "んですが", "んです", "んだ", "です",
    "ませんか", "けど", "よ", "ね", "な", "か", 0
};

/* 「…くれない」「…くれる」: a request to whoever is there, or a word about somebody
 * (「妹が電卓を貸してくれない」). With か or ? it asks; without, only a sentence that
 * begins with the tool does. */
static const char *const ja_give[] = {
    "くれません", "くれます", "くれない", "くれる",
    "もらえません", "もらえます", "もらえない", "もらえる", 0
};
/* may stand before the tool at the head of such a request */
static const char *const ja_head[] = {
    " ", "、", ",", "の", "ねえ", "ねぇ", "あの", "すみません", "お願い", "じゃあ", "ちょっと",
    "一つ", "ひとつ", "1つ", "新しい", "今すぐ", "すぐ", "早く", "もう一度", "また", 0
};

/* the sentence that holds the tool at t begins with it, small words apart */
static int leads(const char *s, int t)
{
    int i = 0, n, v;
    for (int k = 0; k < t; k++) {
        if (s[k] == '!' || s[k] == '?' || s[k] == '\n' || (s[k] == '.' && !alnum(s[k + 1]))) i = k + 1;
        else if (at(s, k, "。") || at(s, k, "…")) i = k + 3;
    }
    while (i < t) {
        n = time_at(s, i, &v);
        if (n == 0) n = any_at(s, i, ja_head);
        if (n == 0) return 0;
        i += n;
    }
    return 1;
}

/* the sentence is over at i ('?' only if ask) */
static int over(const char *s, int i, int ask)
{
    if (s[i] == 0 || s[i] == '\n' || s[i] == '!' || s[i] == '.' || s[i] == ' ') {
        while (s[i] == ' ' || s[i] == '!') i++;
        return !(s[i] == '?' && !ask);
    }
    if (at(s, i, "。") || at(s, i, "…")) return 1;
    return s[i] == '?' && ask;
}

/* the tool is s[t..i) */
static int ja_request(const char *s, int t, int i)
{
    for (;;) {                                  /* the small words */
        int v, n = time_at(s, i, &v);
        if (n == 0) n = any_at(s, i, ja_gap);
        if (n == 0) break;
        i += n;
    }
    int want = 0, n = any_at(s, i, ja_do);
    if (n == 0) { n = any_at(s, i, ja_want); want = 1; }
    if (n == 0) return 0;
    i += n;
    if (!want && (n = any_at(s, i, ja_want)) != 0) { want = 1; i += n; }  /* 開いてほしい */
    int told = 0;
    while ((n = any_at(s, i, ja_tail)) != 0) {
        if (want && at(s, i, "か")) return 0;           /* 「ほしいですか」 asks */
        if (any_at(s, i, ja_give) == n) told = 1;       /* 「くれませんか」 is longer: it asks */
        else if (at(s, i, "か")) told = 0;
        i += n;
    }
#ifndef TOOL_NC_STATEMENT   /* falsifier: a word about somebody opens it too -> P-no red */
    if (told) {
        int e = i;
        while (s[e] == ' ' || s[e] == '!') e++;
        if (s[e] != '?' && !leads(s, t)) return 0;
    }
    if (want && t >= 3 && at(s, t - 3, "が")) return 0;    /* 「子どもが電卓をほしい」 */
#else
    (void)told; (void)t; (void)leads;
#endif
    return over(s, i, !want);
}

/* 「3分のタイマー」 / 「タイマー3分」 and nothing else: the time is the request */
static int bare_time(const char *s)
{
    static const char *const link[] = { " ", "の", "間", "で", "を", "、", ":", "for", "a", 0 };
    int i = 0, n, v, kind, t = 0, w = 0;
    while (s[i] == ' ') i++;
    n = any_at(s, i, link);                     /* "a 3 minute timer" */
    if (n && s[i] == 'a') { i += n; while (s[i] == ' ') i++; }
    for (int k = 0; k < 2; k++) {
        if (!t && (n = time_at(s, i, &v)) != 0) { t = 1; i += n; }
        else if (!w && (n = tool_at(s, i, &kind)) != 0 && kind == TOOL_TIMER) { w = 1; i += n; }
        else return 0;
        if (k == 0) while ((n = any_at(s, i, link)) != 0) i += n;
    }
    return over(s, i, 0);
}

/* ---- an English request: a verb, small words, the tool, small words ------ */

static int eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static int in(const char *w, const char *const *tab)
{
    for (int k = 0; tab[k]; k++) if (eq(w, tab[k])) return 1;
    return 0;
}
static int is_num(const char *w)
{
    if (!w[0]) return 0;
    for (; *w; w++) if (!((*w >= '0' && *w <= '9') || *w == '.')) return 0;
    return 1;
}

static const char *const en_do[]   = { "open", "start", "launch", "show", "make", "create",
                                       "set", "run", "bring", "get", "give", 0 };
static const char *const en_want[] = { "need", "want", 0 };
static const char *const en_ask[]  = { "can", "could", "would", "will", "please", 0 };
static const char *const en_pre[]  = { "can", "could", "would", "will", "please", "you", "hey",
                                       "hi", "ok", "okay", "now", "just", "kindly", "i", "i'd",
                                       "like", "want", "need", "to", 0 };
static const char *const en_hi[]   = { "hey", "hi", "ok", "okay", "please", "i", 0 };
static const char *const en_mid[]  = { "a", "an", "the", "my", "me", "us", "up", "new", "another",
                                       "for", "please", "small", "simple", "quick",
                                       "hours", "hour", "hrs", "hr", "h", "minutes", "minute",
                                       "mins", "min", "m", "seconds", "second", "secs", "sec",
                                       "s", "and", 0 };
static const char *const en_post[] = { "app", "up", "now", "please", "thanks", "thank", "you",
                                       "with", "at", "to", 0 };

/* one sentence of n words; ask = it ended in '?' */
static int en_sentence(char w[][16], int n, int ask, int *kind)
{
    for (int v = 0; v < n; v++) {
        int want = in(w[v], en_want);
        if (!want && !in(w[v], en_do)) continue;
        int polite = 0, wish = 0, ok = 1;
        for (int k = 0; k < v && ok; k++) {
            ok = in(w[k], want ? en_hi : en_pre);
            if (in(w[k], en_ask)) polite = 1;
            if (k > 0 && eq(w[k - 1], "you") && in(w[k], en_ask) && !eq(w[k], "please")) ok = 0;
                                                /* "you can open" tells, "can you open" asks */
            if (eq(w[k], "want") || eq(w[k], "need") || eq(w[k], "like")) wish = 1;
        }
        if (!ok) continue;
        if (v > 0 && !want) {                   /* "i open", "you (can) open", "to open" */
            const char *p = w[v - 1];
            if (eq(p, "i") || eq(p, "i'd") || (eq(p, "you") && !(v > 1 && in(w[v - 2], en_ask))) || (eq(p, "to") && !wish)) continue;
        }
        if (want && (v == 0 || !eq(w[v - 1], "i"))) continue;
        if (ask && !polite) continue;
        int t = v + 1, one;
        while (t < n && (in(w[t], en_mid) || is_num(w[t]))) t++;
        if (t >= n || (one = 0, tool_at(w[t], 0, &one)) == 0) continue;
        int e = t + 1;
        while (e < n && (in(w[e], en_mid) || in(w[e], en_post) || is_num(w[e]))) e++;
        if (e < n) continue;
        *kind = one;
        return 1;
    }
    return 0;
}

static int en_request(const char *s, int *kind)
{
    char w[NT][16];
    int n = 0;
    for (int i = 0; ; ) {
        int k = 0;
        while (alnum(s[i]) || (s[i] == '\'' && k > 0) ||
               (s[i] == '.' && k > 0 && s[i + 1] >= '0' && s[i + 1] <= '9')) {
            if (n >= NT || k >= 15) return 0;   /* no word of the table is that long */
            w[n][k++] = s[i++];
        }
        if (k) { w[n][k] = 0; n++; continue; }
        char c = s[i];
        if (c == ' ' || c == ',' || c == '-') { i++; continue; }
        if (c == 0 || c == '.' || c == '!' || c == '?' || c == '\n') {
            if (n && en_sentence(w, n, c == '?', kind)) return 1;
            if (c == 0) return 0;
            n = 0;
            i++;
            continue;
        }
        return 0;                               /* not an English sentence */
    }
}

/* ------------------------------------------------------------------------ */

int tool_pick(const char *text, int len, int *sec)
{
    static const char *const why[] = { "なぜ", "なんで", "どうして", 0 };
    char s[NB];
    int kind = TOOL_NONE, hit = 0;
    int n = (len > 0) ? normalise(text, len, s) : -1;

    *sec = 0;
    if (n <= 0) return TOOL_NONE;
    for (int i = 0; i < n; i++) if (any_at(s, i, why)) return TOOL_NONE;

    for (int i = 0; i < n && !hit; i++) {
        int k, m = tool_at(s, i, &k);
        if (m == 0) continue;
        if (ja_request(s, i, i + m)
#ifdef TOOL_NC_NO_ASK       /* falsifier: the tool's name alone is enough -> T4 red */
            || 1
#endif
            ) { kind = k; hit = 1; }
    }
    if (!hit && bare_time(s)) { kind = TOOL_TIMER; hit = 1; }
    if (!hit && en_request(s, &kind)) hit = 1;
    if (!hit) return TOOL_NONE;
    if (kind == TOOL_TIMER) {
        *sec = only_time(s, n);
#ifdef TOOL_NC_SEC_FIXED    /* falsifier: the time in the sentence is not read -> T2 red */
        *sec = 60;
#endif
    }
    return kind;
}
