/*
 *  perm.h — ROADMAP 2-1, the first cut: what this node may do now, on the
 *  eight levels L0 observe .. L7 modify the OS, read from the gates the code
 *  really obeys, and a change of that set kept in the self lineage
 *  (docs/architecture/30-module/perm-stage.md). Hosted only.
 *
 *  This cut READS gates; it refuses nothing and adds no gate. The table of
 *  paths in perm.c is declared by hand (file, line, a symbol on that line;
 *  tools/permcheck checks the symbol is still there): ROADMAP 2-8m is what will
 *  check it against the call graph.
 */
#ifndef PERM_H
#define PERM_H

#include "kernel.h"

#define PERM_LEVELS 8

/* why the allowed set was looked at (the cause stored in the record) */
#define PERM_CAUSE_BOOT    1
#define PERM_CAUSE_STOP    2
#define PERM_CAUSE_LEAVE   3
#define PERM_CAUSE_NET     4
#define PERM_CAUSE_REFLEX  5
#define PERM_CAUSE_LOOK    6

/* usermain tells perm what only it knows */
void perm_set_net(INT up);       /* cmd_net brought the net up      */
void perm_set_web(INT up);       /* the galaxy task was started     */

/* the allowed set now: bit n = Ln allowed */
UB   perm_mask(void);
/* compare with the last record in self/lin and append one if it changed */
void perm_note(UB cause);
/* the console: `perm` (table) | `perm history` */
void perm_cmd(const UB *a, UW n, void (*out)(const char *));

#endif
