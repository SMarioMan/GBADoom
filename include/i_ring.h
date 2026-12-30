#ifndef I_RING_H
#define I_RING_H

#include <stdint.h>
#include <stdbool.h>
#include "doomdef.h"

// GBA Hardware UART ring-link transport (115,200 bps, 8N1, 4B FIFO, no CTS).
// Clockless point-to-point ring topology: SO[i] -> SI[(i + 1) % N].

#define RING_MAX_NODES   MAXPLAYERS
#define RING_FRAME_MAX   (4 + 2 * RING_MAX_NODES)

typedef enum
{
    RING_STATE_OFF = 0,
    RING_STATE_LOBBY_PEER,
    RING_STATE_LOBBY_HOST,
    RING_STATE_READY,
    RING_STATE_INGAME,
    RING_STATE_ERROR
} ring_state_t;

typedef struct
{
    uint8_t episode;
    uint8_t map;
    uint8_t dm_mode;     // 1 = DM 1.0, 2 = DM 2.0 (Altdeath)
    uint8_t nomonsters;  // 1 = no monsters
    uint8_t fraglimit;   // 0 = none, or 5/10/15/25/50
    uint8_t ticdup;      // 1 = 35 Hz, 2 = 17.5 Hz
} ring_session_cfg_t;

typedef struct
{
    uint32_t rounds;
    uint32_t rx_bytes;
    uint32_t tx_bytes;
    uint32_t crc_errors;
    uint32_t uart_errors;
    uint32_t retries;
    uint8_t  state;
    uint8_t  id;
    uint8_t  count;
    uint8_t  is_host;
    uint8_t  seq;
    uint8_t  start_received;
    ring_session_cfg_t cfg;
#ifdef RING_PERF
    uint32_t prof_exchange_ticks;
    uint32_t prof_sim_ticks;
    uint32_t prof_render_ticks;
    uint32_t prof_frames;
    uint32_t prof_serial_irqs;
    uint32_t prof_timer_irqs;
#endif
} ring_diag_t;

#ifdef RING_PERF
uint32_t I_RingProfNow(void);
void I_RingProfAddExchange(uint32_t dt);
void I_RingProfAddSim(uint32_t dt);
void I_RingProfAddRender(uint32_t dt);
void I_RingPerfRecordTic(uint32_t sim_dt_ticks, uint32_t wall_tic);
void I_RingPerfShot(void);
void I_RingPerfExplosion(void);
#else
static inline uint32_t I_RingProfNow(void) { return 0; }
static inline void I_RingProfAddExchange(uint32_t dt) { (void)dt; }
static inline void I_RingProfAddSim(uint32_t dt) { (void)dt; }
static inline void I_RingProfAddRender(uint32_t dt) { (void)dt; }
static inline void I_RingPerfRecordTic(uint32_t sim_dt_ticks, uint32_t wall_tic) { (void)sim_dt_ticks; (void)wall_tic; }
static inline void I_RingPerfShot(void) {}
static inline void I_RingPerfExplosion(void) {}
#endif

// Lifecycle
void I_RingInit(void);
void I_RingStop(void);
void I_RingStartLobby(bool as_host);
void I_RingBecomeHost(void);
void I_RingLobbyTick(void);
bool I_RingHostStartMatch(const ring_session_cfg_t *cfg);

// Query state
bool I_RingIsActive(void);
bool I_RingIsHost(void);
bool I_RingMatchStarted(ring_session_cfg_t *out_cfg);
uint8_t I_RingGetId(void);
uint8_t I_RingGetCount(void);
ring_state_t I_RingGetState(void);
const ring_diag_t *I_RingGetDiag(void);

// Non-blocking prefetch: starts next round in background so UART overlaps D_Display().
void I_RingBeginRound(uint16_t local_buttons);
uint8_t I_RingPendingCommits(void);

// Lockstep input exchange (16-bit local buttons -> N players' 16-bit buttons)
// Returns true on success, false if aborted/fatal error.
bool I_RingExchange(uint16_t local_buttons, uint16_t *out_buttons, int num_players);

// Read local GBA buttons packed into the 16-bit ring wire format.
uint16_t I_RingSampleLocalButtons(void);

#endif // I_RING_H
