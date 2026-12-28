/* Provider switch order: see provider_switch.h. From the shipped firmware's login tasks
 * (ui/cgm_screens.c) after the 2026-09-08 fix. */
#include "provider_switch.h"

int ps_switch(const ps_ops_t *ops, int next, const void *creds, int provider_count)
{
    // Closing is reversible and frees the outgoing session; signing out is not.
    for (int p = 0; p < provider_count; p++) ops->close_client(ops->ctx, p);

    int err = ops->authenticate(ops->ctx, next, creds);
    if (err != 0) {
        ops->close_client(ops->ctx, next);
        return err;
    }

    ops->save_credentials(ops->ctx, next, creds);
    ops->save_provider(ops->ctx, next);

    // Only now: a switch that fails must leave the working provider alone.
    for (int p = 0; p < provider_count; p++) {
        if (p != next) ops->logout(ops->ctx, p);
    }
    ops->close_client(ops->ctx, next);   // the glucose task opens a fresh connection
    return 0;
}

void ps_signout_all(const ps_ops_t *ops, int provider_count)
{
    for (int p = 0; p < provider_count; p++) ops->close_client(ops->ctx, p);
    for (int p = 0; p < provider_count; p++) ops->logout(ops->ctx, p);
}
