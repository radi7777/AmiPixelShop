/*
 * ARexx-Port "AMIPIXELSHOP" (weitere Programme: AMIPIXELSHOP.1, .2 ...).
 *
 * Die Befehle selbst stehen in main.c (rexx_command): hier nur Port, Nachrichten
 * und Ergebnis-Strings.
 */
#include <exec/types.h>
#include <exec/ports.h>
#include <rexx/storage.h>
#include <rexx/rxslib.h>
#include <rexx/errors.h>
#include <proto/exec.h>
#include <proto/rexxsyslib.h>
#include <stdio.h>
#include <string.h>
#include "apx.h"

struct RxsLib *RexxSysBase;
static struct MsgPort *rx_port;
static char rx_name[24];

BOOL arexx_init(void)
{
    LONG i;
    if (!(RexxSysBase = (struct RxsLib *)OpenLibrary("rexxsyslib.library", 36)))
        return FALSE;
    if (!(rx_port = CreateMsgPort())) {
        CloseLibrary((struct Library *)RexxSysBase);
        RexxSysBase = NULL;
        return FALSE;
    }
    Forbid();
    for (i = 0; i < 100; i++) {
        if (i)
            sprintf(rx_name, "AMIPIXELSHOP.%ld", (long)i);
        else
            strcpy(rx_name, "AMIPIXELSHOP");
        if (!FindPort(rx_name))
            break;
    }
    rx_port->mp_Node.ln_Name = rx_name;
    rx_port->mp_Node.ln_Pri = 0;
    AddPort(rx_port);
    Permit();
    return TRUE;
}

const char *arexx_name(void)
{
    return rx_port ? rx_name : "";
}

ULONG arexx_sigmask(void)
{
    return rx_port ? 1UL << rx_port->mp_SigBit : 0;
}

void arexx_poll(void)
{
    struct RexxMsg *rm;
    if (!rx_port)
        return;
    while ((rm = (struct RexxMsg *)GetMsg(rx_port))) {
        char result[256];
        LONG rc;
        result[0] = 0;
        if (!IsRexxMsg(rm) || (rm->rm_Action & RXCODEMASK) != RXCOMM) {
            rm->rm_Result1 = RC_FATAL;
            rm->rm_Result2 = 0;
            ReplyMsg((struct Message *)rm);
            continue;
        }
        rc = rexx_command((const char *)rm->rm_Args[0], result, sizeof(result));
        rm->rm_Result1 = rc;
        rm->rm_Result2 = 0;
        if (rc == 0 && (rm->rm_Action & RXFF_RESULT) && result[0])
            rm->rm_Result2 = (LONG)CreateArgstring(result, strlen(result));
        ReplyMsg((struct Message *)rm);
        rexx_run_deferred();
    }
}

/* waehrend eines Dialogs: Befehle sofort mit RC 5 (beschaeftigt) beantworten,
 * damit aufrufende Skripte nicht haengen */
void arexx_busy_poll(void)
{
    struct RexxMsg *rm;
    if (!rx_port)
        return;
    while ((rm = (struct RexxMsg *)GetMsg(rx_port))) {
        rm->rm_Result1 = IsRexxMsg(rm) ? 5 : RC_FATAL;
        rm->rm_Result2 = 0;
        ReplyMsg((struct Message *)rm);
    }
}

void arexx_cleanup(void)
{
    struct Message *m;
    if (rx_port) {
        Forbid();
        RemPort(rx_port);
        while ((m = GetMsg(rx_port))) {
            ((struct RexxMsg *)m)->rm_Result1 = RC_FATAL;
            ((struct RexxMsg *)m)->rm_Result2 = 0;
            ReplyMsg(m);
        }
        Permit();
        DeleteMsgPort(rx_port);
        rx_port = NULL;
    }
    if (RexxSysBase) {
        CloseLibrary((struct Library *)RexxSysBase);
        RexxSysBase = NULL;
    }
}
