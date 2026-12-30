/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2004 by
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
 *      Moving object handling. Spawn functions.
 *
 *-----------------------------------------------------------------------------*/

#include "doomdef.h"
#include "m_random.h"
#include "r_main.h"
#include "p_maputl.h"
#include "p_map.h"
#include "p_tick.h"
#include "sounds.h"
#include "st_stuff.h"
#include "hu_stuff.h"
#include "s_sound.h"
#include "info.h"
#include "g_game.h"
#include "i_ring.h"
#include "lprintf.h"

#include "global_data.h"




//
// P_ExplodeMissile
//

void P_ExplodeMissile (mobj_t* mo)
{
    mo->momx = mo->momy = mo->momz = 0;

    P_SetMobjState (mo, mobjinfo[mo->type].deathstate);

    mo->tics -= P_Random()&3;

    if (mo->tics < 1)
        mo->tics = 1;

    mo->flags &= ~MF_MISSILE;

    if (mobjinfo[mo->type].deathsound)
        S_StartSound (mo, mobjinfo[mo->type].deathsound);
}


//
// P_XYMovement
//
// Attempts to move something if it has momentum.
//

void P_NightmareRespawn(mobj_t* mobj)
{
    fixed_t      x;
    fixed_t      y;
    fixed_t      z;
    sector_t*    sec;
    mobj_t*      mo;

    /* haleyjd: stupid nightmare respawning bug fix
   *
   * 08/09/00: compatibility added, time to ramble :)
   * This fixes the notorious nightmare respawning bug that causes monsters
   * that didn't spawn at level startup to respawn at the point (0,0)
   * regardless of that point's nature. SMMU and Eternity need this for
   * script-spawned things like Halif Swordsmythe, as well.
   *
   * cph - copied from eternity, except comp_respawnfix becomes comp_respawn
   *   and the logic is reversed (i.e. like the rest of comp_ it *disables*
   *   the fix)
   */

    //ZLB: Everything respawns at its death point.
    //The spawnpoint is removed from the mobj.

    x = mobj->x;
    y = mobj->y;

    if(!x && !y)
    {
        return;
    }

    // something is occupying its position?

    if (!P_CheckPosition (mobj, x, y) )
        return; // no respwan

    // spawn a teleport fog at old spot
    // because of removal of the body?

    mo = P_SpawnMobj (mobj->x,
                      mobj->y,
                      mobj->sector->floorheight,
                      MT_TFOG);

    // initiate teleport sound

    S_StartSound (mo, sfx_telept);

    // spawn a teleport fog at the new spot

    sec = R_PointInSector (x,y);

    mo = P_SpawnMobj (x, y, sec->floorheight , MT_TFOG);

    S_StartSound (mo, sfx_telept);

    // spawn the new monster

    //mthing = &mobj->spawnpoint;
    if (mobjinfo[mobj->type].flags & MF_SPAWNCEILING)
        z = ONCEILINGZ;
    else
        z = ONFLOORZ;

    // inherit attributes from deceased one

    mo = P_SpawnMobj (x,y,z, mobj->type);
    mo->angle = mobj->angle;

    mo->reactiontime = 18;

    // remove the old monster,

    P_RemoveMobj (mobj);
}

//
// P_MobjThinkerStill
// P_MobjThinker's tail for a thing in a state that never ends
// (tics == -1). Out of IWRAM, as few things get here.
//

void P_MobjThinkerStill(mobj_t* mobj)
{
    // A corpse that has come to rest has nothing left to do, unless
    // monsters respawn. Stop thinking (it stays in the thinker list,
    // so the order is kept) until P_WakeMobj.
    if ((mobj->flags & MF_CORPSE) && mobj->type != MT_PLAYER && !_g->respawnmonsters &&
            !(mobj->momx | mobj->momy | mobj->momz) && mobj->z == mobj->floorz)
    {
        mobj->thinker.function = NULL;
        return;
    }

    // check for nightmare respawn

    if (! (mobj->flags & MF_COUNTKILL) )
        return;

    if (!_g->respawnmonsters)
        return;

    mobj->movecount++;

    if (mobj->movecount < 12*35)
        return;

    if (_g->leveltime & 31)
        return;

    if (P_Random () > 4)
        return;

    P_NightmareRespawn (mobj);
}

//Thinker function for stuff that doesn't need to do anything
//interesting.
//Just cycles through the states. Allows sprite animation to work.
void P_MobjBrainlessThinker(mobj_t* mobj, void*)
{
    // cycle through states,
    // calling action functions at transitions

    if (mobj->tics != -1)
    {
        mobj->tics--;

        // you can cycle through multiple states in a tic

        if (!mobj->tics)
            P_SetMobjState (mobj, mobj->state->nextstate);
    }
}



//Corpses at rest stop thinking (P_MobjThinker), and brainless things
//never move. Call this after changing a corpse's state, or giving a
//thing momentum, from outside P_MobjThinker (a DeHackEd patch can put
//A_SkullAttack on a brainless type).
void P_WakeMobj(mobj_t* mobj)
{
    if (((mobj->flags & MF_CORPSE) && !mobj->thinker.function) ||
            mobj->thinker.function == (think_t)P_MobjBrainlessThinker)
        mobj->thinker.function = (think_t)P_MobjThinker;
}

static think_t P_ThinkerFunctionForType(mobjtype_t type, mobj_t* mobj)
{
    const mobjinfo_t* info = &mobjinfo[type];

    //Full thinking ability: monsters, projectiles and the other types the
    //code spawns (below MT_MISC0), and anything a DeHackEd patch lets move,
    //be pushed (thrust needs MF_SHOOTABLE), respawn or fall from the ceiling.
    if(type < MT_MISC0 || info->speed ||
            (info->flags & (MF_SHOOTABLE|MF_COUNTKILL|MF_MISSILE|MF_FLOAT|MF_SKULLFLY)) ||
            (info->flags & (MF_SPAWNCEILING|MF_NOGRAVITY)) == MF_SPAWNCEILING)
        return (think_t)P_MobjThinker;

    //Just state cycles.
    if(mobj->tics != -1)
        return (think_t)P_MobjBrainlessThinker;

    //No thinking at all.
    return NULL;
}

//
// Draw time animation (MF_DRAWANIM)
//
// A map thing whose brainless thinking is only a pure animation loop
// (back to its spawn state; every state lasts > 0 tics, has no action and
// the same sprite) needs no thinker: R_ProjectSprite asks P_AnimatedState
// for its frame. state stays the spawn state (the sprite is all the game
// reads), movecount is the loop length in tics and tics is the phase:
// how far into the loop it was at leveltime 0.
//

static void P_StartDrawAnim(mobj_t* mobj)
{
    //Map things only: they spawn at leveltime 0, so the phase is exact.
    if (mobj->thinker.function != (think_t)P_MobjBrainlessThinker)
        return;

    const state_t* s0 = mobj->state;
    const state_t* st = s0;
    int len = 0;
    int n = 0;

    do
    {
        if (st->tics <= 0 || st->action || st->sprite != s0->sprite || ++n > 32)
            return;

        len += st->tics;
        st = &states[st->nextstate];
    } while (st != s0);

    if (len > SHRT_MAX)
        return;

    //tics counts down from its (random) start, so this many tics of
    //the spawn state have already gone.
    mobj->tics = s0->tics - mobj->tics;
    mobj->movecount = len;
    mobj->flags |= MF_DRAWANIM;

    mobj->thinker.function = NULL;
    P_UnlinkThinker(&mobj->thinker);
}

//Back to a thinker, when something sets the thing's state (damage, crushing).
static void P_StopDrawAnim(mobj_t* mobj)
{
    mobj->flags &= ~MF_DRAWANIM;
    mobj->movecount = 0;

    if (mobj->thinker.function != NULL)
        return; //Already removed.

    mobj->thinker.function = P_ThinkerFunctionForType(mobj->type, mobj);

    if (mobj->thinker.function)
        P_AddThinker(&mobj->thinker);
}

const state_t* P_AnimatedState(const mobj_t* mobj)
{
    int pos = (_g->leveltime + mobj->tics) % mobj->movecount;
    const state_t* st = mobj->state;

    while (pos >= st->tics)
    {
        pos -= st->tics;
        st = &states[st->nextstate];
    }

    return st;
}

//
// P_SpawnMobj
//

static mobj_t* P_NewMobj()
{
    mobj_t* mobj = NULL;

    for(int i = _g->thingPoolSize-1; i >= 0; i--)
    {
        if(_g->thingPool[i].type == MT_NOTHING)
        {
            mobj = &_g->thingPool[i];
            memset (mobj, 0, sizeof (*mobj));

            mobj->flags = MF_POOLED;
            return mobj;
        }
    }

    if(mobj == NULL)
    {
        mobj = Z_Malloc (sizeof(*mobj), PU_LEVEL, NULL);
        memset (mobj, 0, sizeof (*mobj));
    }

    return mobj;
}

mobj_t* P_SpawnMobj(fixed_t x,fixed_t y,fixed_t z,mobjtype_t type)
{
    const state_t*    st;
    const mobjinfo_t* info;

    mobj_t*     mobj = P_NewMobj();

    info = &mobjinfo[type];
    mobj->type = type;
    mobj->x = x;
    mobj->y = y;
    mobj->radius = info->radius >> FRACBITS;
    mobj->height = info->height;                                      // phares
    mobj->flags  |= info->flags & ~MF_DRAWANIM;

    mobj->health = info->spawnhealth;

    if (_g->gameskill != sk_nightmare)
        mobj->reactiontime = info->reactiontime;

    // do not set the state with P_SetMobjState,
    // because action routines can not be called yet

    st = &states[info->spawnstate];

    mobj->state  = st;
    mobj->tics   = st->tics;

    // set subsector and/or block links

    P_SetThingPosition (mobj);

    mobj->floorz   = mobj->sector->floorheight;
    mobj->ceilingz = mobj->sector->ceilingheight;

    mobj->z = z == ONFLOORZ ? mobj->floorz : z == ONCEILINGZ ?
                                  mobj->ceilingz - mobj->height : z;

    mobj->thinker.function = P_ThinkerFunctionForType(type, mobj);

    mobj->target = mobj->tracer = NULL;

    // Things that never think stay out of the thinker list, so
    // P_RunThinkers doesn't step over them every tic. P_RemoveThing
    // links them in when they are removed.
    if (mobj->thinker.function)
        P_AddThinker (&mobj->thinker);
    return mobj;
}

//
// P_RemoveMobj
//

void P_RemoveMobj (mobj_t* mobj)
{
    if (_g->deathmatch == 2 &&
        (mobj->flags & MF_SPECIAL) &&
        !(mobj->flags & MF_DROPPED) &&
        mobj->type != MT_INV &&
        mobj->type != MT_INS)
    {
        int next = (_g->iquehead + 1) & (ITEMQUESIZE - 1);
        if (next != _g->iquetail)
        {
            mapthing_t *mt = &_g->itemrespawnque[_g->iquehead];
            mt->x = (short)(mobj->x >> FRACBITS);
            mt->y = (short)(mobj->y >> FRACBITS);
            mt->angle = (short)((mobj->angle / ANG45) * 45);
            mt->type = (short)mobjinfo[mobj->type].doomednum;
            mt->options = 1;
            _g->itemrespawntime[_g->iquehead] = _g->leveltime;
            _g->iquehead = next;
        }
    }

    P_UnsetThingPosition (mobj);

    // stop any playing sound

    S_StopSound (mobj);

    // killough 11/98:
    //
    // Remove any references to other mobjs.
    //
    // Older demos might depend on the fields being left alone, however,
    // if multiple thinkers reference each other indirectly before the
    // end of the current tic.
    // CPhipps - only leave dead references in old demos; I hope lxdoom_1 level
    // demos are rare and don't rely on this. I hope.

    if (!_g->demoplayback)
    {
        P_SetTarget(&mobj->target,    NULL);
        P_SetTarget(&mobj->tracer,    NULL);
    }
    // free block

    P_RemoveThing (mobj);
}

//
// P_RunStateActions
// Calls the action of mobj's current state (number state), then sets
// and runs any 0 tic states after it.
// Returns true if the mobj is still present.
//

static bool P_RunStateActions(mobj_t* mobj, statenum_t state)
{
    const state_t* st = mobj->state;

    while(true)
    {
        if(st->action)
            actions[st->action](mobj, NULL);

        if(mobj->tics)
            return true;

        state = st->nextstate;

        if (state == S_NULL)
        {
            mobj->state = (state_t *) S_NULL;
            P_RemoveMobj (mobj);
            return false;
        }

        st = &states[state];
        mobj->state = st;
        mobj->tics = st->tics;
    }
}

//
// P_SetMobjState
// Returns true if the mobj is still present.
//
// A state set while an action runs has its action queued, not run on top
// of the running one, so actions don't nest on the stack. The outermost
// call runs the queue (P_RunPendingActions). 0 tic states still run
// straight away (their tics can't count down), as does everything when
// the queue is full.
//

bool P_SetMobjState(mobj_t* mobj, statenum_t state)
{
    if (state == S_NULL)
    {
        mobj->state = (state_t *) S_NULL;
        P_RemoveMobj (mobj);
        return false;
    }

    const state_t* st = &states[state];
    mobj->state = st;
    mobj->tics = st->tics;

    if (mobj->flags & MF_DRAWANIM)
        P_StopDrawAnim(mobj);

    if(_g->runningaction)
    {
        if(st->action && st->tics && _g->numpendingactions < MAXPENDINGACTIONS)
        {
            pendingaction_t* pa = &_g->pendingactions[_g->numpendingactions++];

            pa->mobj = mobj;
            pa->state = state;

            return true;
        }

        return P_RunStateActions(mobj, state);
    }

    _g->runningaction = true;

    bool present = P_RunStateActions(mobj, state);

    if(_g->numpendingactions)
        P_RunPendingActions();

    _g->runningaction = false;

    return present;
}

//
// P_RunPendingActions
// Runs the state actions P_SetMobjState queued, in order. Actions those
// set are queued behind them, so this runs until the queue is empty.
//

void P_RunPendingActions(void)
{
    for(unsigned int i = 0; i < _g->numpendingactions; i++)
    {
        mobj_t* mobj = _g->pendingactions[i].mobj;
        statenum_t state = _g->pendingactions[i].state;

        // Removed mobjs stay allocated until the thinker loop reaches them.
        if(mobj->thinker.function == (think_t)P_RemoveThingDelayed)
            continue;

        // Its state changed again before the action ran.
        if(mobj->state != &states[state])
            continue;

        P_RunStateActions(mobj, state);
    }

    _g->numpendingactions = 0;
}


/*
 * P_FindDoomedNum
 *
 * Finds a mobj type with a matching doomednum
 *
 * killough 8/24/98: rewrote to use hashing
 */

static PUREFUNC int P_FindDoomedNum(int type)
{
    // find which type to spawn
    for (unsigned int i=0 ; i< NUMMOBJTYPES ; i++)
    {
        if (type == mobjinfo[i].doomednum)
            return i;
    }

    return NUMMOBJTYPES;
}

//
// P_RespawnSpecials
//

void P_RespawnSpecials (void)
{
    fixed_t x, y, z;
    mobj_t *mo;
    mapthing_t *mthing;
    int i;

    if (_g->deathmatch != 2)
        return;

    if (_g->iquehead == _g->iquetail)
        return;

    // wait at least 30 seconds
    if (_g->leveltime - _g->itemrespawntime[_g->iquetail] < 30 * TICRATE)
        return;

    mthing = &_g->itemrespawnque[_g->iquetail];
    x = mthing->x << FRACBITS;
    y = mthing->y << FRACBITS;

    // spawn a teleport fog at the new spot
    sector_t *sec = R_PointInSector(x, y);
    mo = P_SpawnMobj(x, y, sec->floorheight, MT_IFOG);
    S_StartSound(mo, sfx_itmbk);

    i = P_FindDoomedNum(mthing->type);
    if (i != NUMMOBJTYPES)
    {
        if (mobjinfo[i].flags & MF_SPAWNCEILING)
            z = ONCEILINGZ;
        else
            z = ONFLOORZ;

        mo = P_SpawnMobj(x, y, z, (mobjtype_t)i);
        mo->angle = ANG45 * (mthing->angle / 45);
    }

    _g->iquetail = (_g->iquetail + 1) & (ITEMQUESIZE - 1);
}

//
// P_SpawnPlayer
// Called when a player is spawned on the level.
// Most of the player structure stays unchanged
//  between levels.
//

void P_SpawnPlayer (const mapthing_t* mthing)
{
    player_t* p;
    fixed_t   x;
    fixed_t   y;
    fixed_t   z;
    mobj_t*   mobj;
    int       pnum = mthing->type - 1;

    if (pnum < 0 || pnum >= MAXPLAYERS)
        return;

    // not playing?
    if (!_g->playeringame[pnum])
        return;

    p = &_g->players[pnum];
    p->playernum = (unsigned char)pnum;

    if (p->playerstate == PST_REBORN)
        G_PlayerReborn (pnum);

    /* cph 2001/08/14 - use the options field of memorised player starts to
   * indicate whether the start really exists in the level.
   */
    if (!mthing->options)
        I_Error("P_SpawnPlayer: attempt to spawn player at unavailable start point");

    x    = mthing->x << FRACBITS;
    y    = mthing->y << FRACBITS;
    z    = ONFLOORZ;
    mobj = P_SpawnMobj (x,y,z, MT_PLAYER);

    // O(1) player lookup and color index
    mobj->playerid   = (unsigned char)(pnum + 1);
    p->colormap      = pnum & 7;

    mobj->angle      = ANG45 * (mthing->angle/45);
    mobj->health     = p->health;

    p->mo            = mobj;
    p->playerstate   = PST_LIVE;
    p->refire        = 0;
    p->message       = NULL;
    p->damagecount   = 0;
    p->bonuscount    = 0;
    p->extralight    = 0;
    p->fixedcolormap = 0;
    p->viewheight    = VIEWHEIGHT;

    p->momx = p->momy = 0;   // killough 10/98: initialize bobbing to 0.

    // setup gun psprite

    P_SetupPsprites (p);

    // give all cards in death match mode
    if (_g->deathmatch)
    {
        for (int i = 0; i < NUMCARDS; i++)
            p->cards[i] = true;
    }

    if (pnum == _g->displayplayer)
    {
        ST_Start(); // wake up the status bar
        HU_Start(); // wake up the heads up text
    }
}

/*
 * P_IsDoomnumAllowed()
 * Based on code taken from P_LoadThings() in src/p_setup.c  Return TRUE
 * if the thing in question is expected to be available in the gamemode used.
 */

bool P_IsDoomnumAllowed(int doomnum)
{
    // Do not spawn cool, new monsters if !commercial
    if (_g->gamemode != commercial)
        switch(doomnum)
        {
        case 64:  // Archvile
        case 65:  // Former Human Commando
        case 66:  // Revenant
        case 67:  // Mancubus
        case 68:  // Arachnotron
        case 69:  // Hell Knight
        case 71:  // Pain Elemental
        case 84:  // Wolf SS
        case 88:  // Boss Brain
        case 89:  // Boss Shooter
            return false;
        }

    return true;
}

//
// P_SpawnMapThing
// The fields of the mapthing should
// already be in host byte order.
//

void P_SpawnMapThing (const mapthing_t* mthing)
{
    int     i;
    mobj_t* mobj;
    fixed_t x;
    fixed_t y;
    fixed_t z;
    int options = mthing->options; /* cph 2001/07/07 - make writable copy */

    // killough 2/26/98: Ignore type-0 things as NOPs
    // phares 5/14/98: Ignore Player 5-8 starts (for now)

    switch(mthing->type)
    {
    case 0:
    case DEN_PLAYER5:
    case DEN_PLAYER6:
    case DEN_PLAYER7:
    case DEN_PLAYER8:
        return;
    }

    // killough 11/98: clear flags unused by Doom
    //
    // We clear the flags unused in Doom if we see flag mask 256 set, since
    // it is reserved to be 0 under the new scheme. A 1 in this reserved bit
    // indicates it's a Doom wad made by a Doom editor which puts 1's in
    // bits that weren't used in Doom (such as HellMaker wads). So we should
    // then simply ignore all upper bits.

    if (options & MTF_RESERVED)
    {
        lprintf("P_SpawnMapThing: correcting bad flags (%d) (thing type %d)\n",
                options, mthing->type);
        options &= MTF_EASY|MTF_NORMAL|MTF_HARD|MTF_AMBUSH|MTF_NOTSINGLE;
    }

    // Save deathmatch start positions (type == 11)
    if (mthing->type == 11)
    {
        if (_g->num_dm_starts < MAX_DM_STARTS)
        {
            _g->deathmatchstarts[_g->num_dm_starts] = *mthing;
            _g->deathmatchstarts[_g->num_dm_starts].options = 1;
            _g->num_dm_starts++;
        }
        return;
    }

    // check for players specially (types 1..4)
    if (mthing->type >= 1 && mthing->type <= 4)
    {
        int idx = mthing->type - 1;
        _g->playerstarts[idx] = *mthing;
        _g->playerstarts[idx].options = 1;
        if (!_g->deathmatch)
            P_SpawnPlayer (&_g->playerstarts[idx]);
        return;
    }

    // check for apropriate skill level

    /* jff "not single" thing flag */
    if (!_g->netgame && (options & MTF_NOTSINGLE))
        return;

    // killough 11/98: simplify
    if (_g->gameskill == sk_baby || _g->gameskill == sk_easy ?
            !(options & MTF_EASY) :
            _g->gameskill == sk_hard || _g->gameskill == sk_nightmare ?
            !(options & MTF_HARD) : !(options & MTF_NORMAL))
        return;

    // find which type to spawn

    // killough 8/23/98: use table for faster lookup
    i = P_FindDoomedNum(mthing->type);

    // phares 5/16/98:
    // Do not abort because of an unknown thing. Ignore it, but post a
    // warning message for the player.

    if (i == NUMMOBJTYPES)
        return;

    // Suppress monsters when nomonsters is active (default in DM)
    if (_g->nomonsters && (i == MT_SKULL || (mobjinfo[i].flags & MF_COUNTKILL)))
        return;

    x = mthing->x << FRACBITS;
    y = mthing->y << FRACBITS;

    if (mobjinfo[i].flags & MF_SPAWNCEILING)
        z = ONCEILINGZ;
    else
        z = ONFLOORZ;

    mobj = P_SpawnMobj (x,y,z, i);

    if (mobj->tics > 0)
        mobj->tics = 1 + (P_Random () % mobj->tics);

    P_StartDrawAnim(mobj);

    if (mobj->flags & MF_COUNTKILL)
        _g->totalkills++;

    if (mobj->flags & MF_COUNTITEM)
        _g->totalitems++;

    mobj->angle = ANG45 * (mthing->angle/45);
    if (options & MTF_AMBUSH)
        mobj->flags |= MF_AMBUSH;
}


//
// GAME SPAWN FUNCTIONS
//

//
// P_SpawnPuff
//
void P_SpawnPuff(fixed_t x,fixed_t y,fixed_t z)
{
    mobj_t* th;
    // killough 5/5/98: remove dependence on order of evaluation:
    int t = P_Random();
    z += (t - P_Random())<<10;

    th = P_SpawnMobj (x,y,z, MT_PUFF);
    th->momz = FRACUNIT;
    th->tics -= P_Random()&3;

    if (th->tics < 1)
        th->tics = 1;

    // don't make punches spark on the wall

    if (_g->attackrange == MELEERANGE)
        P_SetMobjState (th, S_PUFF3);
}


//
// P_SpawnBlood
//
void P_SpawnBlood(fixed_t x,fixed_t y,fixed_t z,int damage)
{
    mobj_t* th;
    // killough 5/5/98: remove dependence on order of evaluation:
    int t = P_Random();
    z += (t - P_Random())<<10;
    th = P_SpawnMobj(x,y,z, MT_BLOOD);
    th->momz = FRACUNIT*2;
    th->tics -= P_Random()&3;

    if (th->tics < 1)
        th->tics = 1;

    if (damage <= 12 && damage >= 9)
        P_SetMobjState (th,S_BLOOD2);
    else if (damage < 9)
        P_SetMobjState (th,S_BLOOD3);
}


//
// P_CheckMissileSpawn
// Moves the missile forward a bit
//  and possibly explodes it right there.
//

void P_CheckMissileSpawn (mobj_t* th)
{
    th->tics -= P_Random()&3;
    if (th->tics < 1)
        th->tics = 1;

    // move a little forward so an angle can
    // be computed if it immediately explodes

    th->x += (th->momx>>1);
    th->y += (th->momy>>1);
    th->z += (th->momz>>1);

    // killough 8/12/98: for non-missile objects (e.g. grenades)
    if (!(th->flags & MF_MISSILE))
        return;

    // killough 3/15/98: no dropoff (really = don't care for missiles)

    if (!P_TryMove (th, th->x, th->y, false))
        P_ExplodeMissile (th);
}


//
// P_SpawnMissile
//

mobj_t* P_SpawnMissile(mobj_t* source,mobj_t* dest,mobjtype_t type)
{
    mobj_t* th;
    angle_t an;
    int     dist;

    th = P_SpawnMobj (source->x,source->y,source->z + 4*8*FRACUNIT,type);

    if (mobjinfo[th->type].seesound)
        S_StartSound (th, mobjinfo[th->type].seesound);

    P_SetTarget(&th->target, source);    // where it came from
    an = R_PointToAngle2 (source->x, source->y, dest->x, dest->y);

    // fuzzy player

    if (dest->flags & MF_SHADOW)
    {  // killough 5/5/98: remove dependence on order of evaluation:
        int t = P_Random();
        an += (t - P_Random())<<20;
    }

    th->angle = an;
    an >>= ANGLETOFINESHIFT;
    th->momx = FixedMul (mobjinfo[th->type].speed, finecosine[an]);
    th->momy = FixedMul (mobjinfo[th->type].speed, finesine[an]);

    dist = P_AproxDistance (dest->x - source->x, dest->y - source->y);
    dist = dist / mobjinfo[th->type].speed;

    if (dist < 1)
        dist = 1;

    th->momz = (dest->z - source->z) / dist;
    P_CheckMissileSpawn (th);

    return th;
}


//
// P_SpawnPlayerMissile
// Tries to aim at a nearby monster
//

void P_SpawnPlayerMissile(mobj_t* source,mobjtype_t type)
{
    mobj_t *th;
    fixed_t x, y, z, slope;

    I_RingPerfShot();

    // see which target is to be aimed at

    angle_t an = source->angle;

    slope = P_AimLineAttack(source, an, 16*64*FRACUNIT);
    if (!_g->linetarget)
        slope = P_AimLineAttack(source, an += 1<<26, 16*64*FRACUNIT);
    if (!_g->linetarget)
        slope = P_AimLineAttack(source, an -= 2<<26, 16*64*FRACUNIT);
    if (!_g->linetarget)
        an = source->angle, slope = 0;

    x = source->x;
    y = source->y;
    z = source->z + 4*8*FRACUNIT;

    th = P_SpawnMobj (x,y,z, type);

    if (mobjinfo[th->type].seesound)
        S_StartSound (th, mobjinfo[th->type].seesound);

    P_SetTarget(&th->target, source);
    th->angle = an;
    th->momx = FixedMul(mobjinfo[th->type].speed,finecosine[an>>ANGLETOFINESHIFT]);
    th->momy = FixedMul(mobjinfo[th->type].speed,finesine[an>>ANGLETOFINESHIFT]);
    th->momz = FixedMul(mobjinfo[th->type].speed,slope);

    P_CheckMissileSpawn(th);
}

struct player_s* P_MobjIsPlayer(const mobj_t* mobj)
{
    if (mobj && mobj->playerid && mobj->playerid <= MAXPLAYERS)
    {
        return &_g->players[mobj->playerid - 1];
    }

    return NULL;
}
