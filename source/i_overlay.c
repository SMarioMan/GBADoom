#include "i_overlay.h"

#ifdef GBA
#include <stdint.h>
#include <string.h>

extern const unsigned char __load_start_iwram0[];
extern const unsigned char __load_stop_iwram0[];
extern const unsigned char __load_start_iwram1[];
extern const unsigned char __load_stop_iwram1[];
extern unsigned char __iwram_overlay_start[];

static int sCurrentOverlay = -1;

void I_LoadIwramOverlay(int overlay_id)
{
    if (overlay_id == sCurrentOverlay)
        return;

    const unsigned char *src;
    unsigned int len;

    if (overlay_id == IWRAM_OVERLAY_RENDER)
    {
        src = __load_start_iwram0;
        len = (unsigned int)(__load_stop_iwram0 - __load_start_iwram0);
    }
    else if (overlay_id == IWRAM_OVERLAY_SIM)
    {
        src = __load_start_iwram1;
        len = (unsigned int)(__load_stop_iwram1 - __load_start_iwram1);
    }
    else
    {
        return;
    }

    if (len > 0)
    {
        // Use CPU memcpy (ldmia/stmia) instead of DMA3 so IRQ_SERIAL and
        // IRQ_VBLANK (all in resident .iwram) can preempt with ~2 us latency.
        memcpy(__iwram_overlay_start, src, len);
    }

    sCurrentOverlay = overlay_id;
}

int I_GetIwramOverlay(void)
{
    return sCurrentOverlay;
}
#else
void I_LoadIwramOverlay(int overlay_id)
{
    (void)overlay_id;
}

int I_GetIwramOverlay(void)
{
    return -1;
}
#endif
