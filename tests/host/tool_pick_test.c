/* tool_pick_test.c — the sentence table of arch/common/tool_pick.c (track D, D1;
 * research/generative-desktop.md 4). Plain C, no kernel. Run by tests/web/run_tool_dom.sh.
 *   P-yes  a sentence that asks for a tool gives that tool
 *   P-sec  ... and the timer's seconds (0 = no single time was said: the page asks)
 *   P-no   a question, a negation, a story, or a look-alike word gives no tool
 * Written before tool_pick.c. Exit 0 only if all three pass. */
#include <stdio.h>
#include <string.h>
#include "tool_pick.h"

static const struct { const char *s; int kind; int sec; } YES[] = {
    { "電卓開いて", TOOL_CALC, 0 },
    { "電卓を開いてください", TOOL_CALC, 0 },
    { "電卓出して！", TOOL_CALC, 0 },
    { "電卓がほしい", TOOL_CALC, 0 },
    { "電卓ほしいな", TOOL_CALC, 0 },
    { "電卓開いてくれる？", TOOL_CALC, 0 },
    { "ちょっと電卓を出してもらえますか？", TOOL_CALC, 0 },
    { "計算機を使いたいんだけど", TOOL_CALC, 0 },
    { "電卓を開いて。ありがとう", TOOL_CALC, 0 },
    { "電卓　開いて", TOOL_CALC, 0 },
    { "電卓 open", TOOL_CALC, 0 },
    { "calculator出して", TOOL_CALC, 0 },
    { "open the calculator", TOOL_CALC, 0 },
    { "Open calculator, please", TOOL_CALC, 0 },
    { "can you open a calculator?", TOOL_CALC, 0 },
    { "I need a calculator", TOOL_CALC, 0 },
    { "ｏｐｅｎ　ｃａｌｃｕｌａｔｏｒ", TOOL_CALC, 0 },
    { "電卓を開いて下さいませんか", TOOL_CALC, 0 },
    { "電卓を開け", TOOL_CALC, 0 },
    { "will you open the calculator", TOOL_CALC, 0 },
    { "メモ開いて", TOOL_NOTE, 0 },
    { "メモ帳を出して", TOOL_NOTE, 0 },
    { "メモを取りたい", TOOL_NOTE, 0 },
    { "open a note", TOOL_NOTE, 0 },
    { "タイマー開いて", TOOL_TIMER, 0 },
    { "3分のタイマー", TOOL_TIMER, 180 },
    { "３分のタイマー", TOOL_TIMER, 180 },
    { "三分のタイマー", TOOL_TIMER, 180 },
    { "十五分のタイマーをかけて", TOOL_TIMER, 900 },
    { "3分タイマー", TOOL_TIMER, 180 },
    { "タイマー3分", TOOL_TIMER, 180 },
    { "タイマーを10分でセットして", TOOL_TIMER, 600 },
    { "1時間30分のタイマー", TOOL_TIMER, 5400 },
    { "90秒のタイマーを開いて", TOOL_TIMER, 90 },
    { "3分半のタイマー", TOOL_TIMER, 210 },
    { "1.5分のタイマー", TOOL_TIMER, 90 },
    { "20分タイマーよろしく", TOOL_TIMER, 1200 },
    { "3 minute timer", TOOL_TIMER, 180 },
    { "set a timer for 10 minutes", TOOL_TIMER, 600 },
    { "start a 90 second timer", TOOL_TIMER, 90 },
    { "24時間のタイマー", TOOL_TIMER, 86400 },
    { "25時間のタイマー開いて", TOOL_TIMER, 0 },        /* over a day: ask    */
    { "0分のタイマー開いて", TOOL_TIMER, 0 },
    { "3分か5分のタイマー開いて", TOOL_TIMER, 0 },      /* two times: ask     */
    { "3時のタイマー開いて", TOOL_TIMER, 0 },           /* a clock time       */
    { "99999999999999999999分のタイマー開いて", TOOL_TIMER, 0 },
    /* 「…くれない」「…くれる」 with no ? : asked of the star when the tool comes first */
    { "電卓開いてくれない", TOOL_CALC, 0 },
    { "ちょっと電卓貸してくれる", TOOL_CALC, 0 },
    { "ねえ、メモ出してくれない", TOOL_NOTE, 0 },
    { "暗算は苦手。電卓を出してくれない", TOOL_CALC, 0 },
    { "3分のタイマーかけてくれる", TOOL_TIMER, 180 },
    { "すみませんが電卓を貸してもらえますか", TOOL_CALC, 0 },   /* か asks, wherever the tool is */
    { "そこの電卓を貸してくれる？", TOOL_CALC, 0 },
    { "計算したいから電卓がほしい", TOOL_CALC, 0 },
};

static const char *NO[] = {
    "", " ", "こんにちは", "開いて", "3分", "ラーメンは3分", "電卓",
    "電卓って何？", "電卓とは", "電卓の開き方は？",
    "タイマーは3分って長い？", "3分のタイマー？", "タイマーは3分じゃない",
    "電卓を開かないで", "電卓は開かなくていい", "電卓を開いてはいけない",
    "電卓を開いてほしくない", "電卓はほしくない", "電卓がほしかった", "電卓ほしい？",
    "電卓が欲しいですか", "電卓を開いたままにして", "5分のタイマーを止めて", "you can open the calculator",
    "昨日、電卓を開いて計算した", "電卓を開いてと言ったらどうなる？",
    "「電卓開いて」と打つと出る", "なんで電卓を出して",
    "メモリを出して", "メモリーがほしい", "計算機科学の本を出して",
    "電卓 openai", "openai の電卓", "openai calculator",
    "open source calculator", "open source の電卓", "open the timer issue",
    "don't open the calculator", "do not open the calculator",
    "how do i open the calculator?", "did you open the calculator?",
    "i open the calculator every day", "I opened the calculator",
    "what is a calculator?", "do you need a calculator?", "make a note of this",
    "show me notes about cats", "reopen the calculators", "notebook open",
    "\xe9\x9b", "\xff\xfe\xe3\x82", "電卓\xe9\x96",
    /* told about somebody (audit-307 TOOL-STATEMENT) */
    "妹が電卓を貸してくれない", "妹が電卓を貸してくれる", "母はいつもメモを見せてくれる",
    "先生が電卓を使わせてくれない", "だれも電卓を貸してくれない。", "弟はタイマーをかけてくれる",
    "友だちがノートとメモを見せてくれます", "店員さんが電卓を出してくれます",
    "昨日は電卓を貸してもらえない", "暗算は苦手。妹が電卓を貸してくれないんだ",
    "子どもが電卓をほしい", "娘が電卓をほしいんだ",
    /* an ASCII word stands alone, also beside Japanese (audit-307 TOOL-TEST-HOLES 3) */
    "mycalculator出して", "calculators出して", "電卓 reopen", "電卓 opened",
};

int main(void)
{
    int by = 0, bs = 0, bn = 0;
    for (unsigned i = 0; i < sizeof YES / sizeof YES[0]; i++) {
        int sec = -1, k = tool_pick(YES[i].s, (int)strlen(YES[i].s), &sec);
        if (k != YES[i].kind) { by++; printf("[tool-pick] note yes \"%s\" kind %d want %d\n", YES[i].s, k, YES[i].kind); }
        else if (sec != YES[i].sec) { bs++; printf("[tool-pick] note sec \"%s\" %d want %d\n", YES[i].s, sec, YES[i].sec); }
    }
    for (unsigned i = 0; i < sizeof NO / sizeof NO[0]; i++) {
        int sec = -1, k = tool_pick(NO[i], (int)strlen(NO[i]), &sec);
        if (k != TOOL_NONE) { bn++; printf("[tool-pick] note no \"%s\" kind %d\n", NO[i], k); }
    }
    /* every cut of a sentence (the page's text is cut at 255 bytes, maybe inside a
     * character) and a long run: no crash, no read past len (build with ASan) */
    for (unsigned i = 0; i < sizeof YES / sizeof YES[0]; i++) {
        int n = (int)strlen(YES[i].s);
        for (int c = 0; c <= n; c++) {
            char ex[256];
            int sec;
            memcpy(ex + (256 - c), YES[i].s, (size_t)c);
            (void)tool_pick(ex + (256 - c), c, &sec);
        }
    }
    static char big[4096];
    memset(big, '9', sizeof big);
    int sec = 0;
    if (tool_pick(big, (int)sizeof big, &sec) != TOOL_NONE) bn++;
    printf("[tool-pick] P-yes %s\n", by ? "FAIL" : "PASS");
    printf("[tool-pick] P-sec %s\n", bs ? "FAIL" : "PASS");
    printf("[tool-pick] P-no %s\n", bn ? "FAIL" : "PASS");
    return (by || bs || bn) ? 1 : 0;
}
