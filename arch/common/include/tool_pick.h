/* tool_pick.h — which tool does this sentence ask for? (track D, D1;
 * docs/architecture/30-module/research/generative-desktop.md 4)
 * A fixed table written by a person. The mind does not choose here, and nothing
 * may say it does. */
#ifndef TOOL_PICK_H
#define TOOL_PICK_H

enum { TOOL_NONE = 0, TOOL_CALC, TOOL_NOTE, TOOL_TIMER };

#define TOOL_SEC_MAX 86400

/* text: UTF-8, len bytes, need not end in 0 nor on a whole character.
 * *sec: the timer's seconds 1..TOOL_SEC_MAX, or 0 when the sentence gives no single
 * usable time (none, two different ones, 0, over a day) — the page then asks. */
int tool_pick(const char *text, int len, int *sec);

#endif
