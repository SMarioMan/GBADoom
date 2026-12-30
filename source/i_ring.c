#include "i_ring.h"
#include "global_data.h"
#include <string.h>

#ifdef GBA
#include <gba_interrupt.h>
#include <gba_input.h>
#include <gba_sio.h>
#include <gba_timers.h>

// GBA Hardware UART (115,200 bps, 8N1, 4-byte FIFO, TX+RX, IRQ, no CTS)
// Identical physical wiring to SMarioMan/mksc (8player) and SMarioMan/mgba (tokenring).
#define RING_UART_DATA     (*(vu8 *)0x0400012A)
#define RING_UART_CONTROL  0x7D83u
#define RING_UART_TX_FULL  0x0010u
#define RING_UART_RX_EMPTY 0x0020u
#define RING_UART_ERR      0x0040u

// Timer 1 safety drain tick: 16384 cycles (~976.6 us, ~1024 Hz).
// Hardware IRQ_SERIAL handles 4-byte RX FIFO fills; Timer 1 only drains 1-3 tail bytes.
#define RING_TM1_RELOAD    (65536u - 16384u)
#define RING_TX_BUF_SIZE   512u
#define RING_TX_BUF_MASK   (RING_TX_BUF_SIZE - 1u)
#define RING_IWRAM_CODE    __attribute__((section(".iwram"), long_call, noinline))
#define RING_IWRAM_DATA    __attribute__((section(".bss")))
#define RING_EWRAM_DATA    __attribute__((section(".ewram")))
#else
#define RING_TX_BUF_SIZE   512u
#define RING_TX_BUF_MASK   (RING_TX_BUF_SIZE - 1u)
#define RING_IWRAM_CODE
#define RING_IWRAM_DATA
#define RING_EWRAM_DATA
#endif

// Wire sync bytes & packet types
#define RING_SYNC_CTRL       0xA5u
#define RING_SYNC_SLOT       0x5Au
#define RING_CTRL_LEN        12u
#define RING_SLOT_BTN_MASK   0x07FFu // Bits 0..10: GBA KEYINPUT + alwaysRun
#define RING_SLOT_NACK_BIT   0x8000u // Bit 15: peer missed an earlier COMMIT
#define RING_SLOT_NACK_SHIFT 12u     // Bits 12..14: missed COMMIT delta (1..7)

enum
{
    RING_PKT_DISCOVER = 1,
    RING_PKT_ANNOUNCE = 2,
    RING_PKT_START    = 3,
    RING_PKT_ABORT    = 4
};

// Hot IRQ state (kept tiny in IWRAM)
typedef struct
{
    volatile uint16_t tx_head;
    volatile uint16_t tx_tail;
    volatile uint16_t rx_pos;
    volatile uint16_t rx_expected;
    volatile uint16_t in_crc;
    volatile uint16_t out_crc;
    volatile uint16_t local_input;
    volatile uint16_t timer_ticks;
    volatile uint16_t round_start_tick;
    volatile uint8_t  rx_kind;       // 0 = idle, 1 = ctrl, 2 = slot
    volatile uint8_t  slot_is_commit;
    volatile uint8_t  slot_seq;
    volatile uint8_t  in_flight;
    volatile uint8_t  commit_in_flight;
    volatile uint8_t  commit_qslot;
    volatile uint8_t  commit_head;
    volatile uint8_t  commit_tail;
    volatile uint8_t  expected_seq;
    volatile uint8_t  tx_seq;
    volatile uint8_t  commit_seq;
    volatile uint8_t  start_ack;
    volatile uint8_t  active;
} ring_hot_t;

static ring_hot_t sHot RING_IWRAM_DATA;

// Larger ring buffers in EWRAM (zero IWRAM pressure); 512B TX buffer allows
// back-to-back COMMIT(seq) + COLLECT(seq+1) pipelining at 64 players (264B total).
// 8-slot commit queue lets peers absorb up to 7 pipelined rounds while rendering!
static volatile uint8_t  sTxBuf[RING_TX_BUF_SIZE] RING_EWRAM_DATA;
static volatile uint8_t  sRxBuf[RING_FRAME_MAX + 4] RING_EWRAM_DATA;
static volatile uint16_t sCommitted[8][RING_MAX_NODES] RING_EWRAM_DATA;
static volatile ring_diag_t sDiag RING_EWRAM_DATA;
static volatile uint16_t sLastDiscoverTick RING_EWRAM_DATA;

// Fast 16-entry nibble CRC-16/CCITT-FALSE (poly 0x1021) in IWRAM .data (32 bytes).
static uint16_t sCrc16Nibble[16] = {
    0x0000u, 0x1021u, 0x2042u, 0x3063u, 0x4084u, 0x50A5u, 0x60C6u, 0x70E7u,
    0x8108u, 0x9129u, 0xA14Au, 0xB16Bu, 0xC18Cu, 0xD1ADu, 0xE1CEu, 0xF1EFu
};

static inline uint16_t ring_crc16_step(uint16_t crc, uint8_t byte)
{
    crc = (uint16_t)((crc << 4) ^ sCrc16Nibble[((crc >> 12) ^ (byte >> 4)) & 0x0Fu]);
    crc = (uint16_t)((crc << 4) ^ sCrc16Nibble[((crc >> 12) ^ (byte & 0x0Fu)) & 0x0Fu]);
    return crc;
}

static inline void ring_tx_push(uint8_t b)
{
    uint16_t next = (sHot.tx_tail + 1u) & RING_TX_BUF_MASK;
    if (next != sHot.tx_head)
    {
        sTxBuf[sHot.tx_tail] = b;
        sHot.tx_tail = next;
    }
}

#ifdef GBA
static void RING_IWRAM_CODE ring_uart_pump_tx(void)
{
    while (sHot.tx_head != sHot.tx_tail && !(REG_SIOCNT & RING_UART_TX_FULL))
    {
        RING_UART_DATA = sTxBuf[sHot.tx_head];
        sHot.tx_head = (sHot.tx_head + 1u) & RING_TX_BUF_MASK;
        sDiag.tx_bytes++;
    }
}
#endif

static void ring_send_ctrl(uint8_t type, uint8_t a0, uint8_t a1, uint8_t a2,
                           uint8_t a3, uint8_t a4, uint8_t a5, uint16_t seq)
{
    uint8_t pkt[RING_CTRL_LEN];
    pkt[0] = RING_SYNC_CTRL;
    pkt[1] = type;
    pkt[2] = a0;
    pkt[3] = a1;
    pkt[4] = a2;
    pkt[5] = a3;
    pkt[6] = a4;
    pkt[7] = a5;
    pkt[8] = (uint8_t)(seq & 0xFFu);
    pkt[9] = (uint8_t)(seq >> 8);
    uint16_t crc = 0xFFFFu;
    for (unsigned i = 0; i < 10; i++)
        crc = ring_crc16_step(crc, pkt[i]);
    pkt[10] = (uint8_t)(crc & 0xFFu);
    pkt[11] = (uint8_t)(crc >> 8);

    for (unsigned i = 0; i < RING_CTRL_LEN; i++)
        ring_tx_push(pkt[i]);
}

static void ring_handle_ctrl_complete(void)
{
    uint16_t rx_crc = (uint16_t)sRxBuf[10] | ((uint16_t)sRxBuf[11] << 8);
    if (rx_crc != sHot.in_crc)
    {
        sDiag.crc_errors++;
        return;
    }

    uint8_t type = sRxBuf[1];
    uint8_t a0   = sRxBuf[2];
    uint8_t a1   = sRxBuf[3];
    uint8_t a2   = sRxBuf[4];
    uint8_t a3   = sRxBuf[5];
    uint8_t a4   = sRxBuf[6];
    uint8_t a5   = sRxBuf[7];
    uint16_t seq = (uint16_t)sRxBuf[8] | ((uint16_t)sRxBuf[9] << 8);

    if (type == RING_PKT_DISCOVER)
    {
        if (sDiag.is_host)
        {
            if (a0 >= 2 && a0 <= RING_MAX_NODES)
            {
                sDiag.count = a0;
                sDiag.id = 0;
                sDiag.state = RING_STATE_READY;
                ring_send_ctrl(RING_PKT_ANNOUNCE, a0, 0, 0, 0, 0, 0, seq);
            }
        }
        else if (sDiag.state == RING_STATE_LOBBY_PEER || sDiag.state == RING_STATE_READY)
        {
            if (a0 >= 1 && a0 < RING_MAX_NODES)
            {
                sDiag.id = a0;
                sHot.expected_seq = 0;
                sHot.commit_head = 0;
                sHot.commit_tail = 0;
                sHot.in_flight = 0;
                ring_send_ctrl(RING_PKT_DISCOVER, (uint8_t)(a0 + 1u), 0, 0, 0, 0, 0, seq);
            }
        }
    }
    else if (type == RING_PKT_ANNOUNCE)
    {
        if (!sDiag.is_host && a0 >= 2 && a0 <= RING_MAX_NODES && sDiag.id < a0)
        {
            sDiag.count = a0;
            sDiag.state = RING_STATE_READY;
            ring_send_ctrl(RING_PKT_ANNOUNCE, a0, 0, 0, 0, 0, 0, seq);
        }
        // Host absorbs ANNOUNCE when it returns around the ring.
    }
    else if (type == RING_PKT_START)
    {
        if (sDiag.is_host)
        {
            // START circled all N peers and returned to Host.
            sHot.start_ack = 1;
        }
        else if (sDiag.count >= 2)
        {
            sDiag.cfg.episode    = a0;
            sDiag.cfg.map        = a1;
            sDiag.cfg.dm_mode    = a2;
            sDiag.cfg.nomonsters = a3;
            sDiag.cfg.fraglimit  = a4;
            sDiag.cfg.ticdup     = a5 ? a5 : 1;
            sDiag.start_received = 1;
            sDiag.state          = RING_STATE_INGAME;
            sHot.expected_seq    = 0;
            sHot.commit_head     = 0;
            sHot.commit_tail     = 0;
            sHot.in_flight       = 0;
            ring_send_ctrl(RING_PKT_START, a0, a1, a2, a3, a4, a5, seq);
        }
    }
    else if (type == RING_PKT_ABORT)
    {
        sDiag.state = RING_STATE_ERROR;
        if (!sDiag.is_host)
            ring_send_ctrl(RING_PKT_ABORT, a0, 0, 0, 0, 0, 0, seq);
    }
}

static void RING_IWRAM_CODE ring_host_send_commit(uint8_t seq, uint8_t qslot)
{
    uint16_t n = sDiag.count;
    uint16_t crc = 0xFFFFu;
    uint8_t b0 = RING_SYNC_SLOT;
    uint8_t b1 = (uint8_t)(0x80u | (seq & 0x7Fu));

    ring_tx_push(b0);
    crc = ring_crc16_step(crc, b0);
    ring_tx_push(b1);
    crc = ring_crc16_step(crc, b1);

    for (uint16_t i = 0; i < n; i++)
    {
        uint16_t v = sCommitted[qslot][i];
        uint8_t lo = (uint8_t)(v & 0xFFu);
        uint8_t hi = (uint8_t)(v >> 8);
        ring_tx_push(lo);
        crc = ring_crc16_step(crc, lo);
        ring_tx_push(hi);
        crc = ring_crc16_step(crc, hi);
    }

    ring_tx_push((uint8_t)(crc & 0xFFu));
    ring_tx_push((uint8_t)(crc >> 8));
}

static void RING_IWRAM_CODE ring_rx_byte(uint8_t b)
{
    sDiag.rx_bytes++;

    if (sHot.rx_kind == 0)
    {
        if (b == RING_SYNC_CTRL)
        {
            sHot.rx_kind = 1;
            sHot.rx_pos = 1;
            sHot.rx_expected = RING_CTRL_LEN;
            sRxBuf[0] = b;
            sHot.in_crc = ring_crc16_step(0xFFFFu, b);
            return;
        }
        else if (b == RING_SYNC_SLOT && sDiag.count >= 2 && sDiag.state == RING_STATE_INGAME)
        {
            sHot.rx_kind = 2;
            sHot.rx_pos = 1;
            sHot.rx_expected = (uint16_t)(4u + 2u * sDiag.count);
            sRxBuf[0] = b;
            sHot.in_crc = ring_crc16_step(0xFFFFu, b);
            sHot.out_crc = sHot.in_crc;
            if (!sDiag.is_host)
                ring_tx_push(b);
            return;
        }
        return;
    }

    uint16_t pos = sHot.rx_pos;
    sRxBuf[pos] = b;

    if (sHot.rx_kind == 1)
    {
        // Control frame (12 bytes)
        if (pos < 10)
            sHot.in_crc = ring_crc16_step(sHot.in_crc, b);
        pos++;
        sHot.rx_pos = pos;
        if (pos >= RING_CTRL_LEN)
        {
            sHot.rx_kind = 0;
            ring_handle_ctrl_complete();
        }
        return;
    }

    // Slot frame (4 + 2*N bytes) with byte-level cut-through forwarding!
    uint16_t crc_pos = (uint16_t)(2u + 2u * sDiag.count);
    if (pos == 1)
    {
        sHot.slot_is_commit = (b & 0x80u) ? 1u : 0u;
        sHot.slot_seq = (uint8_t)(b & 0x7Fu);
    }

    if (pos < crc_pos)
        sHot.in_crc = ring_crc16_step(sHot.in_crc, b);

    if (!sDiag.is_host)
    {
        // Peer cut-through forwarding:
        // On COLLECT, substitute our 2-byte slot on the fly and recompute trailing CRC16.
        // On COMMIT, forward all bytes unchanged.
        uint8_t out = b;
        if (!sHot.slot_is_commit)
        {
            uint16_t my_lo = (uint16_t)(2u + 2u * sDiag.id);
            if (pos == my_lo || pos == my_lo + 1u)
            {
                uint16_t my_slot = (uint16_t)(sHot.local_input & RING_SLOT_BTN_MASK);
                uint8_t delta = (uint8_t)((sHot.slot_seq - sHot.expected_seq) & 0x7Fu);
                if (delta >= 1u && delta <= 7u)
                    my_slot |= (uint16_t)(RING_SLOT_NACK_BIT | ((uint16_t)delta << RING_SLOT_NACK_SHIFT));
                out = (pos == my_lo) ? (uint8_t)(my_slot & 0xFFu) : (uint8_t)(my_slot >> 8);
            }
            else if (pos == crc_pos)
                out = (uint8_t)(sHot.out_crc & 0xFFu);
            else if (pos == crc_pos + 1u)
                out = (uint8_t)(sHot.out_crc >> 8);

            if (pos < crc_pos)
                sHot.out_crc = ring_crc16_step(sHot.out_crc, out);
        }
        ring_tx_push(out);
    }

    pos++;
    sHot.rx_pos = pos;

    if (pos >= sHot.rx_expected)
    {
        sHot.rx_kind = 0;
        uint16_t rx_crc = (uint16_t)sRxBuf[crc_pos] | ((uint16_t)sRxBuf[crc_pos + 1u] << 8);
        if (rx_crc != sHot.in_crc)
        {
            sDiag.crc_errors++;
            return;
        }

        if (sDiag.is_host)
        {
            if (!sHot.slot_is_commit)
            {
                // COLLECT returned to Host! Check if any peer NACKed a missed COMMIT.
                if (sHot.in_flight && sHot.slot_seq == (sHot.tx_seq & 0x7Fu))
                {
                    uint8_t qslot = (uint8_t)(sHot.tx_seq & 7u);
                    uint8_t max_nack = 0;
                    for (uint16_t i = 0; i < sDiag.count; i++)
                    {
                        uint16_t v = (uint16_t)sRxBuf[2u + 2u * i] |
                                     ((uint16_t)sRxBuf[3u + 2u * i] << 8);
                        if (v & RING_SLOT_NACK_BIT)
                        {
                            uint8_t d = (uint8_t)((v >> RING_SLOT_NACK_SHIFT) & 7u);
                            if (d > max_nack)
                                max_nack = d;
                        }
                        sCommitted[qslot][i] = (uint16_t)(v & RING_SLOT_BTN_MASK);
                    }
                    sHot.in_flight = 0;
                    sHot.commit_in_flight = 0;
                    if (max_nack > 0 && sDiag.rounds >= max_nack)
                    {
                        // Re-send the oldest missed COMMIT from our 8-slot history;
                        // do NOT advance tx_seq so COLLECT(tx_seq) retries right behind it.
                        uint8_t miss_seq = (uint8_t)((sHot.tx_seq - max_nack) & 0x7Fu);
                        ring_host_send_commit(miss_seq, (uint8_t)(miss_seq & 7u));
                        sDiag.retries++;
                    }
                    else
                    {
                        sHot.commit_qslot = qslot;
                        sHot.commit_seq = sHot.slot_seq;
                        ring_host_send_commit(sHot.slot_seq, qslot);
                        sHot.tx_seq = (uint8_t)((sHot.tx_seq + 1u) & 0x7Fu);
                        sHot.commit_tail++;
                        sDiag.rounds++;
                        sDiag.seq = sHot.slot_seq;
                    }
                }
            }
            // Host absorbs COMMIT when it returns around the ring.
        }
        else
        {
            if (sHot.slot_is_commit && sHot.slot_seq == (sHot.expected_seq & 0x7Fu))
            {
                uint8_t qslot = (uint8_t)(sHot.commit_tail & 7u);
                for (uint16_t i = 0; i < sDiag.count; i++)
                {
                    sCommitted[qslot][i] = (uint16_t)(((uint16_t)sRxBuf[2u + 2u * i] |
                                           ((uint16_t)sRxBuf[3u + 2u * i] << 8)) & RING_SLOT_BTN_MASK);
                }
                sHot.expected_seq = (uint8_t)((sHot.expected_seq + 1u) & 0x7Fu);
                sHot.commit_tail++;
                sDiag.rounds++;
                sDiag.seq = sHot.slot_seq;
            }
        }
    }
}

#ifdef GBA
static void RING_IWRAM_CODE ring_drain_uart(void)
{
    uint16_t cnt = REG_SIOCNT;
    if (cnt & RING_UART_ERR)
    {
        sDiag.uart_errors++;
        REG_SIOCNT = RING_UART_CONTROL;
    }

    int limit = 16;
    while (!(REG_SIOCNT & RING_UART_RX_EMPTY) && limit-- > 0)
    {
        uint8_t b = RING_UART_DATA;
        ring_rx_byte(b);
    }

    ring_uart_pump_tx();
}

static void RING_IWRAM_CODE I_RingSerialIRQ(void)
{
    if (!sHot.active)
        return;
#ifdef RING_PERF
    sDiag.prof_serial_irqs++;
#endif
    ring_drain_uart();
}

static void RING_IWRAM_CODE I_RingTimer1IRQ(void)
{
    if (!sHot.active)
        return;
    sHot.timer_ticks++;
#ifdef RING_PERF
    sDiag.prof_timer_irqs++;
#endif
    uint16_t cnt = REG_SIOCNT;
    if (!(cnt & RING_UART_RX_EMPTY) || (cnt & RING_UART_ERR) || (sHot.tx_head != sHot.tx_tail))
        ring_drain_uart();
}

#ifdef RING_PERF
uint32_t I_RingProfNow(void)
{
    uint16_t hi1 = REG_TM3CNT_L;
    uint16_t lo  = REG_TM2CNT_L;
    uint16_t hi2 = REG_TM3CNT_L;
    if (hi2 != hi1)
        lo = REG_TM2CNT_L;
    return (uint32_t)hi2 * 1872u + (uint32_t)(uint16_t)(lo - (65535u - 1872u));
}
#endif
#else
#ifdef RING_PERF
uint32_t I_RingProfNow(void) { return 0; }
#endif
#endif

#ifdef RING_PERF
void I_RingProfAddExchange(uint32_t dt) { sDiag.prof_exchange_ticks += dt; }
void I_RingProfAddSim(uint32_t dt)      { sDiag.prof_sim_ticks += dt; }
void I_RingProfAddRender(uint32_t dt)   { sDiag.prof_render_ticks += dt; sDiag.prof_frames++; }

typedef struct
{
    uint32_t tic_count;
    uint32_t shots_fired;
    uint32_t explosions;
    uint32_t win_count;
    uint32_t win_at_35hz;
    uint32_t win_at_31hz;
    uint32_t max_sim_ticks;
    uint32_t win_start_wall;
    uint32_t win_tics_accum;
    uint16_t tic_sim[512];
    uint8_t  win_hist[128];
} ring_perf_t;

volatile ring_perf_t gRingPerf RING_EWRAM_DATA;

void I_RingPerfShot(void)      { gRingPerf.shots_fired++; }
void I_RingPerfExplosion(void) { gRingPerf.explosions++; }

void I_RingPerfRecordTic(uint32_t sim_dt_ticks, uint32_t wall_tic)
{
    uint32_t idx = gRingPerf.tic_count++;
    if (idx < 512u)
        gRingPerf.tic_sim[idx] = (sim_dt_ticks > 65535u) ? 65535u : (uint16_t)sim_dt_ticks;
    if (sim_dt_ticks > gRingPerf.max_sim_ticks)
        gRingPerf.max_sim_ticks = sim_dt_ticks;

    if (idx == 0)
    {
        gRingPerf.win_start_wall = wall_tic;
        gRingPerf.win_tics_accum = 1;
        return;
    }

    uint32_t elapsed = wall_tic - gRingPerf.win_start_wall;
    if (elapsed >= 10u)
    {
        // Close completed 10-wall-tic (~285.7 ms) window(s)
        uint32_t wins = elapsed / 10u;
        uint32_t tics = gRingPerf.win_tics_accum;
        for (uint32_t w = 0; w < wins; w++)
        {
            uint32_t w_tics = (w == 0) ? tics : 0u;
            uint32_t wi = gRingPerf.win_count++;
            if (wi < 128u)
                gRingPerf.win_hist[wi] = (w_tics > 255u) ? 255u : (uint8_t)w_tics;
            if (w_tics >= 10u)
                gRingPerf.win_at_35hz++;
            if (w_tics >= 9u)
                gRingPerf.win_at_31hz++;
        }
        gRingPerf.win_start_wall += wins * 10u;
        gRingPerf.win_tics_accum = 1;
    }
    else
    {
        gRingPerf.win_tics_accum++;
    }
}
#endif

static uint16_t ring_host_build_collect(uint8_t *pkt, uint8_t seq, uint16_t host_input)
{
    uint16_t n = sDiag.count;
    uint16_t crc = 0xFFFFu;
    uint16_t p = 0;

    pkt[p++] = RING_SYNC_SLOT;
    crc = ring_crc16_step(crc, RING_SYNC_SLOT);
    uint8_t b1 = (uint8_t)(seq & 0x7Fu);
    pkt[p++] = b1;
    crc = ring_crc16_step(crc, b1);

    uint8_t lo = (uint8_t)(host_input & 0xFFu);
    uint8_t hi = (uint8_t)(host_input >> 8);
    pkt[p++] = lo;
    crc = ring_crc16_step(crc, lo);
    pkt[p++] = hi;
    crc = ring_crc16_step(crc, hi);

    for (uint16_t i = 1; i < n; i++)
    {
        pkt[p++] = 0;
        crc = ring_crc16_step(crc, 0);
        pkt[p++] = 0;
        crc = ring_crc16_step(crc, 0);
    }

    pkt[p++] = (uint8_t)(crc & 0xFFu);
    pkt[p++] = (uint8_t)(crc >> 8);
    return p;
}

static void ring_host_push_frame(const uint8_t *pkt, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++)
        ring_tx_push(pkt[i]);
#ifdef GBA
    ring_uart_pump_tx();
#endif
}

void I_RingInit(void)
{
    memset((void *)&sHot, 0, sizeof(sHot));
    memset((void *)&sDiag, 0, sizeof(sDiag));
#ifdef RING_PERF
    memset((void *)&gRingPerf, 0, sizeof(gRingPerf));
#endif
    sLastDiscoverTick = 0;

#ifdef GBA
    u16 ime = REG_IME;
    REG_IME = 0;

    REG_RCNT = 0;
    REG_SIOCNT = RING_UART_CONTROL;

    // Drain any stale RX FIFO bytes
    for (int i = 0; i < 8 && !(REG_SIOCNT & RING_UART_RX_EMPTY); i++)
        (void)RING_UART_DATA;

    irqSet(IRQ_SERIAL, I_RingSerialIRQ);
    irqEnable(IRQ_SERIAL);

    REG_TM1CNT_H = 0;
    REG_TM1CNT_L = RING_TM1_RELOAD;
    REG_TM1CNT_H = TIMER_START | TIMER_IRQ;
    irqSet(IRQ_TIMER1, I_RingTimer1IRQ);
    irqEnable(IRQ_TIMER1);

    sHot.active = 1;
    REG_IME = ime;
#else
    sHot.active = 1;
#endif
}

void I_RingStop(void)
{
#ifdef GBA
    u16 ime = REG_IME;
    REG_IME = 0;
    sHot.active = 0;
    REG_TM1CNT_H = 0;
    irqDisable(IRQ_TIMER1);
    irqDisable(IRQ_SERIAL);
    REG_SIOCNT = 0;
    REG_IME = ime;
#else
    sHot.active = 0;
#endif
    sDiag.state = RING_STATE_OFF;
}

void I_RingStartLobby(bool as_host)
{
    I_RingInit();
    sDiag.is_host = as_host ? 1u : 0u;
    sDiag.id = 0;
    sDiag.count = 0;
    sDiag.start_received = 0;
    sDiag.state = as_host ? RING_STATE_LOBBY_HOST : RING_STATE_LOBBY_PEER;
    sLastDiscoverTick = 0;
}

void I_RingBecomeHost(void)
{
    if (!sHot.active)
        I_RingInit();
    sDiag.is_host = 1;
    sDiag.id = 0;
    sDiag.count = 0;
    sDiag.state = RING_STATE_LOBBY_HOST;
    sLastDiscoverTick = 0;
}

void I_RingLobbyTick(void)
{
    if (!sHot.active)
        return;

#ifdef GBA
    u16 ime = REG_IME;
    REG_IME = 0;
    ring_drain_uart();
    if (sDiag.is_host && (sDiag.state == RING_STATE_LOBBY_HOST || sDiag.state == RING_STATE_READY))
    {
        // Timer1 = 976.6 us/tick: ~200 ms while searching, ~600 ms when ready.
        uint16_t interval = (sDiag.state == RING_STATE_READY) ? 600u : 200u;
        if ((uint16_t)(sHot.timer_ticks - sLastDiscoverTick) >= interval || sLastDiscoverTick == 0)
        {
            sLastDiscoverTick = sHot.timer_ticks ? sHot.timer_ticks : 1u;
            ring_send_ctrl(RING_PKT_DISCOVER, 1, 0, 0, 0, 0, 0, sLastDiscoverTick);
            ring_uart_pump_tx();
        }
    }
    REG_IME = ime;
#endif
}

bool I_RingHostStartMatch(const ring_session_cfg_t *cfg)
{
    if (!sHot.active || !sDiag.is_host || sDiag.count < 2)
        return false;

#ifdef GBA
    u16 ime = REG_IME;
    REG_IME = 0;
    sDiag.cfg = *cfg;
    sDiag.state = RING_STATE_INGAME;
    sHot.tx_seq = 0;
    sHot.expected_seq = 0;
    sHot.commit_head = 0;
    sHot.commit_tail = 0;
    sHot.in_flight = 0;
    sHot.commit_in_flight = 0;
    sHot.start_ack = 0;
    ring_send_ctrl(RING_PKT_START,
                   cfg->episode, cfg->map, cfg->dm_mode,
                   cfg->nomonsters, cfg->fraglimit, cfg->ticdup ? cfg->ticdup : 1,
                   0);
    ring_uart_pump_tx();
    REG_IME = ime;

    // Wait for START to circle all N peers and return to Host (up to ~410 ms = 420 ticks).
    uint16_t start_t = sHot.timer_ticks;
    while (!sHot.start_ack && (uint16_t)(sHot.timer_ticks - start_t) < 420u)
    {
        // Allow IRQs to pump TX/RX
    }
#else
    sDiag.cfg = *cfg;
    sDiag.state = RING_STATE_INGAME;
#endif
    return true;
}

bool I_RingIsActive(void)
{
    return sHot.active != 0 && sDiag.state != RING_STATE_OFF;
}

bool I_RingIsHost(void)
{
    return sDiag.is_host != 0;
}

bool I_RingMatchStarted(ring_session_cfg_t *out_cfg)
{
    if (!sDiag.start_received)
        return false;
    if (out_cfg)
        *out_cfg = sDiag.cfg;
    return true;
}

uint8_t I_RingGetId(void)
{
    return sDiag.id;
}

uint8_t I_RingGetCount(void)
{
    return sDiag.count;
}

ring_state_t I_RingGetState(void)
{
    return (ring_state_t)sDiag.state;
}

const ring_diag_t *I_RingGetDiag(void)
{
    return (const ring_diag_t *)&sDiag;
}

uint16_t I_RingSampleLocalButtons(void)
{
#ifdef GBA
    // GBA KEYINPUT (0x04000130) is active-low bits 0..9; invert to active-high.
    uint16_t keys = (uint16_t)((~REG_KEYINPUT) & 0x03FFu);
    if (_g->alwaysRun)
        keys |= (1u << 10);
    return keys;
#else
    uint16_t keys = 0;
    if (_g->gamekeydown[key_use])         keys |= (1u << 0);
    if (_g->gamekeydown[key_fire])        keys |= (1u << 1);
    if (_g->gamekeydown[key_right])       keys |= (1u << 4);
    if (_g->gamekeydown[key_left])        keys |= (1u << 5);
    if (_g->gamekeydown[key_up])          keys |= (1u << 6);
    if (_g->gamekeydown[key_down])        keys |= (1u << 7);
    if (_g->gamekeydown[key_straferight]) keys |= (1u << 8);
    if (_g->gamekeydown[key_strafeleft])  keys |= (1u << 9);
    if (_g->alwaysRun)                    keys |= (1u << 10);
    return keys;
#endif
}

static inline uint16_t ring_tx_free(void)
{
    uint16_t used = (uint16_t)((sHot.tx_tail - sHot.tx_head) & RING_TX_BUF_MASK);
    return (uint16_t)(RING_TX_BUF_MASK - used);
}

uint8_t I_RingPendingCommits(void)
{
    return (uint8_t)(sHot.commit_tail - sHot.commit_head);
}

void I_RingBeginRound(uint16_t local_buttons)
{
    if (!sHot.active || sDiag.state != RING_STATE_INGAME)
        return;

#ifdef GBA
    sHot.local_input = local_buttons;
    uint8_t pending = (uint8_t)(sHot.commit_tail - sHot.commit_head);
    if (sDiag.is_host && !sHot.in_flight && !sHot.commit_in_flight && pending < 4u)
    {
        uint16_t frame_len = (uint16_t)(4u + 2u * sDiag.count);
        if (ring_tx_free() >= frame_len)
        {
            uint8_t seq = sHot.tx_seq;
            uint8_t pkt[RING_FRAME_MAX];
            uint16_t len = ring_host_build_collect(pkt, seq, local_buttons);
            u16 ime = REG_IME;
            REG_IME = 0;
            ring_drain_uart();
            if (!sHot.in_flight && !sHot.commit_in_flight && sHot.tx_seq == seq && ring_tx_free() >= len)
            {
                sHot.in_flight = 1;
                sHot.round_start_tick = sHot.timer_ticks;
                ring_host_push_frame(pkt, len);
            }
            REG_IME = ime;
        }
    }
#else
    (void)local_buttons;
#endif
}

bool I_RingExchange(uint16_t local_buttons, uint16_t *out_buttons, int num_players)
{
    if (!sHot.active || sDiag.state != RING_STATE_INGAME)
        return false;

    if (num_players > RING_MAX_NODES)
        num_players = RING_MAX_NODES;

#ifdef GBA
    if (sDiag.is_host)
    {
        // If no committed round is waiting and no COLLECT/COMMIT is in flight, launch COLLECT now.
        if (sHot.commit_head == sHot.commit_tail && !sHot.in_flight && !sHot.commit_in_flight)
        {
            uint16_t frame_len = (uint16_t)(4u + 2u * sDiag.count);
            while (ring_tx_free() < frame_len)
            {
                // Drain TX FIFO via IRQs
            }
            uint8_t seq = sHot.tx_seq;
            uint8_t pkt[RING_FRAME_MAX];
            uint16_t len = ring_host_build_collect(pkt, seq, local_buttons);
            u16 ime = REG_IME;
            REG_IME = 0;
            ring_drain_uart();
            sHot.local_input = local_buttons;
            if (sHot.commit_head == sHot.commit_tail && !sHot.in_flight && !sHot.commit_in_flight && sHot.tx_seq == seq)
            {
                sHot.in_flight = 1;
                sHot.round_start_tick = sHot.timer_ticks;
                ring_host_push_frame(pkt, len);
            }
            REG_IME = ime;
        }

        // Dynamic retry timeout: ~170 ms at 2P up to ~480 ms at 64P (976.6 us/tick)
        int16_t retry_ticks = (int16_t)(160u + 5u * sDiag.count);
        uint16_t retries = 0;
        while (sHot.commit_head == sHot.commit_tail)
        {
            if (sDiag.state == RING_STATE_ERROR)
                return false;

            // If a peer NACKed a missed COMMIT, ring_rx_byte re-sent COMMIT(miss_seq) and
            // cleared in_flight; immediately pipeline COLLECT(tx_seq) right behind it!
            if (!sHot.in_flight && !sHot.commit_in_flight)
            {
                uint16_t frame_len = (uint16_t)(4u + 2u * sDiag.count);
                if (ring_tx_free() >= frame_len)
                {
                    uint8_t seq = sHot.tx_seq;
                    uint8_t pkt[RING_FRAME_MAX];
                    uint16_t len = ring_host_build_collect(pkt, seq, local_buttons);
                    u16 ime = REG_IME;
                    REG_IME = 0;
                    ring_drain_uart();
                    if (sHot.commit_head == sHot.commit_tail && !sHot.in_flight && !sHot.commit_in_flight && sHot.tx_seq == seq)
                    {
                        sHot.in_flight = 1;
                        sHot.round_start_tick = sHot.timer_ticks;
                        ring_host_push_frame(pkt, len);
                    }
                    REG_IME = ime;
                }
                continue;
            }

            uint16_t start_t = sHot.round_start_tick;
            uint16_t now_t = sHot.timer_ticks;
            if ((int16_t)(now_t - start_t) >= retry_ticks)
            {
                if (++retries > 50u)
                {
                    sDiag.state = RING_STATE_ERROR;
                    return false;
                }
                sDiag.retries++;
                if (sHot.commit_in_flight)
                {
                    // Re-send COMMIT for the exact same seq so any peer that dropped it catches up!
                    u16 ime = REG_IME;
                    REG_IME = 0;
                    ring_drain_uart();
                    sHot.rx_kind = 0;
                    sHot.round_start_tick = sHot.timer_ticks;
                    ring_host_send_commit(sHot.commit_seq, sHot.commit_qslot);
                    ring_uart_pump_tx();
                    REG_IME = ime;
                }
                else
                {
                    uint8_t seq = sHot.tx_seq;
                    uint8_t pkt[RING_FRAME_MAX];
                    uint16_t len = ring_host_build_collect(pkt, seq, local_buttons);
                    u16 ime = REG_IME;
                    REG_IME = 0;
                    ring_drain_uart();
                    sHot.rx_kind = 0;
                    sHot.in_flight = 1;
                    sHot.round_start_tick = sHot.timer_ticks;
                    ring_host_push_frame(pkt, len);
                    REG_IME = ime;
                }
            }
        }

        // Single-producer (IRQ commit_tail) / single-consumer (main commit_head) lock-free dequeue
        uint8_t qslot = (uint8_t)(sHot.commit_head & 7u);
        for (int i = 0; i < num_players; i++)
            out_buttons[i] = sCommitted[qslot][i];
        sHot.commit_head++;
        return true;
    }
    else
    {
        // Peer: publish local_input for cut-through substitution and dequeue next COMMIT
        sHot.local_input = local_buttons;

        uint16_t wait_start = sHot.timer_ticks;
        while (sHot.commit_head == sHot.commit_tail)
        {
            if (sDiag.state == RING_STATE_ERROR)
                return false;
            // ~5 seconds (5120 ticks at 976.6 us/tick)
            if ((uint16_t)(sHot.timer_ticks - wait_start) >= 5120u)
            {
                sDiag.state = RING_STATE_ERROR;
                return false;
            }
        }

        uint8_t qslot = (uint8_t)(sHot.commit_head & 7u);
        for (int i = 0; i < num_players; i++)
            out_buttons[i] = sCommitted[qslot][i];
        sHot.commit_head++;
        return true;
    }
#else
    (void)local_buttons;
    for (int i = 0; i < num_players; i++)
        out_buttons[i] = (i == sDiag.id) ? local_buttons : 0;
    return true;
#endif
}
