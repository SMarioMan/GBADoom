#ifndef I_OVERLAY_H
#define I_OVERLAY_H

// IWRAM code overlay IDs (time-shared via gbadoom.ld OVERLAY section).
// Resident .iwram holds all IRQs (UART ring, VBlank audio mixer) and shared math.
enum
{
    IWRAM_OVERLAY_RENDER = 0, // .iwram0: 3D renderer (R_RenderPlayerView, etc.)
    IWRAM_OVERLAY_SIM    = 1  // .iwram1: 64-player ARM physics/simulation hotpath
};

// Load the requested IWRAM overlay if not already resident (1 KB chunked DMA3,
// ~0.9 ms, UART IRQ_SERIAL-safe). No-op on non-GBA builds or if already loaded.
void I_LoadIwramOverlay(int overlay_id);
int I_GetIwramOverlay(void);

#endif // I_OVERLAY_H
