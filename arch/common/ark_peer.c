/* ark_peer.c - the carrier of ark_pub.c's record (see ark_peer.h).
 * TEST TARGET (2026-12-14): the verbs only, nothing goes on the wire. */
#include "ark_peer.h"

void ark_peer_init(void) { }

void ark_peer_cmd(const UB *a, UW al, void (*pr)(const char *))
{
    while (al && (*a == ' ' || *a == '\t')) { a++; al--; }
    if (al >= 4 && a[0] == 's' && a[1] == 'e' && a[2] == 'l' && a[3] == 'f') { pr("[ark-peer] self: no ark key\r\n"); return; }
    if (al >= 3 && a[0] == 'a' && a[1] == 's' && a[2] == 'k') { pr("[ark-peer] ask ?: no answer\r\n"); return; }
    if (al >= 4 && a[0] == 'l' && a[1] == 'i' && a[2] == 's' && a[3] == 't') { pr("[ark-peer] pins: 0\r\n"); return; }
    if (al >= 6 && a[0] == 'f') { pr("[ark-peer] no pin\r\n"); return; }
    pr("usage: ark peer self | ask <node> | list | forget <node>\r\n");
}
