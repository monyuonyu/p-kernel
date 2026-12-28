/* organ.h — a public model's layers shared out between nodes (organ.c, hosted) */
#pragma once

/* the shell verb: "" | "serve A B" | "gen N id,id,.." | "stop" */
void organ_cmd(const char *args, void (*emit)(const char *));
