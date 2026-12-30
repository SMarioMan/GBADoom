/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2000 by
 *  Jess Haas, Nicolas Kalkhof, Colin Phipps, Florian Schulze
 *  Copyright 2005, 2006 by
 *  Florian Schulze, Colin Phipps, Neil Stevens, Andrey Budko
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License
 *  as published by the Free Software Foundation; either version 2
 *  of the License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA
 *  02111-1307, USA.
 *
 * DESCRIPTION:
 *    Network client. Passes information to/from server, staying
 *    synchronised.
 *    Contains the main wait loop, waiting for network input or
 *    time before doing the next tic.
 *    Rewritten for LxDoom, but based around bits of the old code.
 *
 *-----------------------------------------------------------------------------
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <sys/types.h>
#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif
#ifdef HAVE_SYS_WAIT_H
#include <sys/wait.h>
#endif

#include "d_net.h"

#include "d_main.h"
#include "g_game.h"
#include "m_menu.h"

#include "protocol.h"
#include "i_network.h"
#include "i_ring.h"
#include "i_system.h"
#include "i_video.h"

#include "global_data.h"


void D_InitNetGame (void)
{
    memset(_g->playeringame, 0, sizeof(_g->playeringame));
    _g->playeringame[0] = true;
    _g->consoleplayer = 0;
    _g->displayplayer = 0;
    _g->numplayers = 1;
}

void D_BuildNewTiccmds(void)
{
    int newtics = I_GetTime() - _g->lastmadetic;
    _g->lastmadetic += newtics;

    while (newtics--)
    {
        I_StartTic();
        if (_g->maketic - _g->gametic > 3)
            break;

        _g->maketic++;
    }
}

void TryRunTics (void)
{
    int runtics;
    int entertime = I_GetTime();

    if (_g->netgame)
    {
        // Deterministic lockstep ring-link exchange decoupled from render FPS:
        // - Host paces simulation to 35 Hz (1..5 rounds per render frame) so rendering
        //   never drags simulation below 35 Hz while still keeping >= 6-15 FPS video.
        // - Peers always run 1 round and immediately drain any additional committed rounds
        //   already queued in sCommitted[8] by Host during D_Display().
        int dup = _g->ring_ticdup ? _g->ring_ticdup : 1;
        int n = _g->numplayers;
        if (n < 1) n = 1;
        if (n > MAXPLAYERS) n = MAXPLAYERS;

        bool is_host = I_RingIsHost();
        int max_rounds = (dup >= 2) ? 5 : 6;
        int rounds_run = 0;

        if (is_host)
        {
            int elapsed = I_GetTime() - _g->lastmadetic;
            if (elapsed < 0 || elapsed > 35)
            {
                _g->lastmadetic = I_GetTime();
            }
            else if (elapsed < dup)
            {
                // Ahead of 35 Hz: wait until next tic boundary before advancing.
                while (I_GetTime() - _g->lastmadetic < dup)
                {
                    // Allow UART/audio IRQs to run
                }
            }
        }

        while (rounds_run < max_rounds)
        {
            if (rounds_run > 0)
            {
                if (is_host)
                {
                    if (I_GetTime() - _g->lastmadetic < dup)
                        break;
                    if (I_GetTime() - entertime >= 8)
                        break;
                }
                else
                {
                    // Peer drains any rounds Host already committed while we rendered
                    if (I_RingPendingCommits() == 0)
                        break;
                }
            }

            I_StartTic();

            uint16_t local_btn = I_RingSampleLocalButtons();
            uint16_t ring_btns[MAXPLAYERS];

            uint32_t t0 = I_RingProfNow();
            if (!I_RingExchange(local_btn, ring_btns, n))
            {
                I_RingStop();
                _g->netgame = 0;
                CONSOLEPLAYER.message = "RING LINK LOST";
                return;
            }
            I_RingProfAddExchange(I_RingProfNow() - t0);

            rounds_run++;
            _g->lastmadetic += dup;

            // Always pipeline the next UART lap immediately while G_Ticker() (or D_Display()) runs!
            if (is_host)
                I_RingBeginRound(local_btn);

            uint32_t t1 = I_RingProfNow();
            for (int t = 0; t < dup; t++)
            {
                uint32_t ts0 = I_RingProfNow();
                for (int i = 0; i < n; i++)
                {
                    if (_g->playeringame[i])
                        G_BuildTiccmdFromButtons(i, ring_btns[i], &_g->netcmds[i]);
                }

                if (_g->advancedemo)
                    D_DoAdvanceDemo ();

                M_Ticker ();
                G_Ticker ();
                _g->gametic++;
                if (_g->gamestate == GS_LEVEL && _g->leveltime > 5)
                    I_RingPerfRecordTic(I_RingProfNow() - ts0, (uint32_t)I_GetTime());
            }
            I_RingProfAddSim(I_RingProfNow() - t1);
        }

        // Overlap next UART ring round with D_Display() rendering!
        I_RingBeginRound(I_RingSampleLocalButtons());
        _g->maketic = _g->gametic;
        return;
    }

    // Wait for tics to run
    while (1)
    {

        D_BuildNewTiccmds();

        runtics = (_g->maketic) - _g->gametic;
        if (runtics <= 0)
        {
            if (I_GetTime() - entertime > 10)
            {
                M_Ticker();
                return;
            }
        }
        else
            break;
    }

    while (runtics-- > 0)
    {

        if (_g->advancedemo)
            D_DoAdvanceDemo ();

        M_Ticker ();
        G_Ticker ();
        _g->gametic++;
    }
}
