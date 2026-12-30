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
 *  Movement, collision handling.
 *  Shooting and aiming.
 *
 *-----------------------------------------------------------------------------*/

#include "r_main.h"
#include "p_mobj.h"
#include "p_maputl.h"
#include "p_map.h"
#include "i_ring.h"
#include "p_spec.h"
#include "s_sound.h"
#include "sounds.h"
#include "p_inter.h"
#include "m_random.h"
#include "m_bbox.h"
#include "lprintf.h"

#include "global_data.h"


// Update floorz/ceilingz from the last P_CheckPosition.
static void P_SetThingFloorCeiling(mobj_t* thing)
{
    thing->floorz = _g->tmfloorz;
    thing->ceilingz = _g->tmceilingz;
}

//
// TELEPORT MOVE
//

//
// PIT_StompThing
//


bool PIT_StompThing (mobj_t* thing)
{
    fixed_t blockdist;

    // phares 9/10/98: moved this self-check to start of routine

    // don't clip against self

    if (thing == _g->tmthing)
        return true;

    if (!(thing->flags & MF_SHOOTABLE)) // Can't shoot it? Can't stomp it!
        return true;

    blockdist = P_RADIUS(thing) + P_RADIUS(_g->tmthing);

    if (D_abs(thing->x - _g->tmx) >= blockdist || D_abs(thing->y - _g->tmy) >= blockdist)
        return true; // didn't hit it

    // monsters don't stomp things except on boss level
    if (!_g->telefrag)  // killough 8/9/98: make consistent across all levels
        return false;

    P_DamageMobj (thing, _g->tmthing, _g->tmthing, 10000); // Stomp!

    return true;
}


//
// P_TeleportMove
//

bool P_TeleportMove (mobj_t* thing,fixed_t x,fixed_t y, bool boss)
{
    int     xl;
    int     xh;
    int     yl;
    int     yh;
    int     bx;
    int     by;

    sector_t*  newsec;

    /* killough 8/9/98: make telefragging more consistent, preserve compatibility */
    _g->telefrag = P_MobjIsPlayer(thing) || boss;

    // kill anything occupying the position

    _g->tmthing = thing;

    _g->tmx = x;
    _g->tmy = y;

    _g->tmbbox[BOXTOP] = y + P_RADIUS(_g->tmthing);
    _g->tmbbox[BOXBOTTOM] = y - P_RADIUS(_g->tmthing);
    _g->tmbbox[BOXRIGHT] = x + P_RADIUS(_g->tmthing);
    _g->tmbbox[BOXLEFT] = x - P_RADIUS(_g->tmthing);

    newsec = R_PointInSector (x,y);
    _g->ceilingline = NULL;

    // The base floor/ceiling is from the subsector
    // that contains the point.
    // Any contacted lines the step closer together
    // will adjust them.

    _g->tmfloorz = _g->tmdropoffz = newsec->floorheight;
    _g->tmceilingz = newsec->ceilingheight;

    _g->validcount++;
    _g->numspechit = 0;

    // stomp on any things contacted

    xl = (_g->tmbbox[BOXLEFT] - _g->bmaporgx - MAXRADIUS)>>MAPBLOCKSHIFT;
    xh = (_g->tmbbox[BOXRIGHT] - _g->bmaporgx + MAXRADIUS)>>MAPBLOCKSHIFT;
    yl = (_g->tmbbox[BOXBOTTOM] - _g->bmaporgy - MAXRADIUS)>>MAPBLOCKSHIFT;
    yh = (_g->tmbbox[BOXTOP] - _g->bmaporgy + MAXRADIUS)>>MAPBLOCKSHIFT;

    for (bx=xl ; bx<=xh ; bx++)
        for (by=yl ; by<=yh ; by++)
            if (!P_BlockThingsIterator(bx,by,PIT_StompThing))
                return false;

    // the move is ok,
    // so unlink from the old position & link into the new position

    P_UnsetThingPosition (thing);

    P_SetThingFloorCeiling(thing);

    thing->x = x;
    thing->y = y;

    P_SetThingPositionInSector (thing, newsec);

    //thing->PrevX = x;
    //thing->PrevY = y;
    //thing->PrevZ = thing->floorz;

    return true;
}


//
// MOVEMENT ITERATOR FUNCTIONS
//


//                                                                  // phares
// PIT_CrossLine                                                    //   |
// Checks to see if a PE->LS trajectory line crosses a blocking     //   V
// line. Returns false if it does.
//
// tmbbox holds the bounding box of the trajectory. If that box
// does not touch the bounding box of the line in question,
// then the trajectory is not blocked. If the PE is on one side
// of the line and the LS is on the other side, then the
// trajectory is blocked.
//
// Currently this assumes an infinite line, which is not quite
// correct. A more correct solution would be to check for an
// intersection of the trajectory and the line, but that takes
// longer and probably really isn't worth the effort.
//

static // killough 3/26/98: make static
bool PIT_CrossLine (const line_t* ld)
{
    if (!(ld->flags & ML_TWOSIDED) ||
            (ld->flags & (ML_BLOCKING|ML_BLOCKMONSTERS)))
        if (!(_g->tmbbox[BOXLEFT]   > MAPTOFIXED(ld->bbox[BOXRIGHT])  ||
              _g->tmbbox[BOXRIGHT]  < MAPTOFIXED(ld->bbox[BOXLEFT])   ||
              _g->tmbbox[BOXTOP]    < MAPTOFIXED(ld->bbox[BOXBOTTOM]) ||
              _g->tmbbox[BOXBOTTOM] > MAPTOFIXED(ld->bbox[BOXTOP])))
            if (P_PointOnLineSide(_g->pe_x,_g->pe_y,ld) != P_PointOnLineSide(_g->ls_x,_g->ls_y,ld))
                return(false);  // line blocks trajectory                   //   ^
    return(true); // line doesn't block trajectory                    //   |
}                                                                 // phares


/* killough 8/1/98: used to test intersection between thing and line
 * assuming NO movement occurs -- used to avoid sticky situations.
 */


bool Check_Sides(mobj_t* actor, int x, int y)
{
    int bx,by,xl,xh,yl,yh;

    _g->pe_x = actor->x;
    _g->pe_y = actor->y;
    _g->ls_x = x;
    _g->ls_y = y;

    // Here is the bounding box of the trajectory

    _g->tmbbox[BOXLEFT]   = _g->pe_x < x ? _g->pe_x : x;
    _g->tmbbox[BOXRIGHT]  = _g->pe_x > x ? _g->pe_x : x;
    _g->tmbbox[BOXTOP]    = _g->pe_y > y ? _g->pe_y : y;
    _g->tmbbox[BOXBOTTOM] = _g->pe_y < y ? _g->pe_y : y;

    // Determine which blocks to look in for blocking lines

    xl = (_g->tmbbox[BOXLEFT]   - _g->bmaporgx)>>MAPBLOCKSHIFT;
    xh = (_g->tmbbox[BOXRIGHT]  - _g->bmaporgx)>>MAPBLOCKSHIFT;
    yl = (_g->tmbbox[BOXBOTTOM] - _g->bmaporgy)>>MAPBLOCKSHIFT;
    yh = (_g->tmbbox[BOXTOP]    - _g->bmaporgy)>>MAPBLOCKSHIFT;

    // xl->xh, yl->yh determine the mapblock set to search

    _g->validcount++; // prevents checking same line twice
    for (bx = xl ; bx <= xh ; bx++)
        for (by = yl ; by <= yh ; by++)
            if (!P_BlockLinesIterator(bx,by,PIT_CrossLine))
                return true;                                                //   ^
    return(false);                                                    //   |
}                                                                 // phares

//
// MOVEMENT CLIPPING
//

//
// P_CheckPosition
// This is purely informative, nothing is modified
// (except things picked up).
//
// in:
//  a mobj_t (can be valid or invalid)
//  a position to be checked
//   (doesn't need to be related to the mobj_t->x,y)
//
// during:
//  special things are touched if MF_PICKUP
//  early out on solid lines?
//
// out:
//  newsubsec
//  floorz
//  ceilingz
//  tmdropoffz
//   the lowest point contacted
//   (monsters won't move to a dropoff)
//  speciallines[]
//  numspeciallines
//


bool P_ThingHeightClip (mobj_t* thing)
{
    bool   onfloor;

    onfloor = (thing->z == thing->floorz);

    P_CheckPosition (thing, thing->x, thing->y);

    /* what about stranding a monster partially off an edge?
   * killough 11/98: Answer: see below (upset balance if hanging off ledge)
   */

    P_SetThingFloorCeiling(thing);

    if (onfloor)
    {

        // walking monsters rise and fall with the floor

        thing->z = thing->floorz;
    }
    else
    {

        // don't adjust a floating monster unless forced to

        if (thing->z+thing->height > thing->ceilingz)
            thing->z = thing->ceilingz - thing->height;
    }

    return thing->ceilingz - thing->floorz >= thing->height;
}


//
// SLIDE MOVE
// Allows the player to slide along any angled walls.
//



//
// P_HitSlideLine
// Adjusts the xmove / ymove
// so that the next move will slide along the wall.
// If the floor is icy, then you can bounce off a wall.             // phares
//

// USE LINES
//


bool PTR_UseTraverse (intercept_t* in)
{
    int side;



    if (!LN_SPECIAL(in->d.line))
    {
        P_LineOpening (in->d.line);
        if (_g->openrange <= 0)
        {
            S_StartSound (_g->usething, sfx_noway);

            // can't use through a wall
            return false;
        }

        // not a special line, but keep checking

        return true;
    }

    side = 0;
    if (P_PointOnLineSide (_g->usething->x, _g->usething->y, in->d.line) == 1)
        side = 1;

    //  return false;   // don't use back side

    P_UseSpecialLine (_g->usething, in->d.line, side);

    //WAS can't use for than one special line in a row
    //jff 3/21/98 NOW multiple use allowed with enabling line flag

    return ((in->d.line->flags&ML_PASSUSE))?
                true : false;
}

// Returns false if a "oof" sound should be made because of a blocking
// linedef. Makes 2s middles which are impassable, as well as 2s uppers
// and lowers which block the player, cause the sound effect when the
// player tries to activate them. Specials are excluded, although it is
// assumed that all special linedefs within reach have been considered
// and rejected already (see P_UseLines).
//
// by Lee Killough
//

bool PTR_NoWayTraverse(intercept_t* in)
{
    const line_t *ld = in->d.line;
    // This linedef
    return LN_SPECIAL(ld) || !(                 // Ignore specials
                                                ld->flags & ML_BLOCKING || (            // Always blocking
                                                                                        P_LineOpening(ld),                      // Find openings
                                                                                        _g->openrange <= 0 ||                       // No opening
                                                                                        _g->openbottom > _g->usething->z+24*FRACUNIT || // Too high it blocks
                                                                                        _g->opentop < _g->usething->z+_g->usething->height  // Too low it blocks
                                                                                        )
                                                );
}

//
// P_UseLines
// Looks for special lines in front of the player to activate.
//
void P_UseLines (player_t*  player)
{
    int     angle;
    fixed_t x1;
    fixed_t y1;
    fixed_t x2;
    fixed_t y2;

    _g->usething = player->mo;

    angle = player->mo->angle >> ANGLETOFINESHIFT;

    x1 = player->mo->x;
    y1 = player->mo->y;
    x2 = x1 + (USERANGE>>FRACBITS)*finecosine[angle];
    y2 = y1 + (USERANGE>>FRACBITS)*finesine[angle];

    // old code:
    //
    // P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_UseTraverse );
    //
    // This added test makes the "oof" sound work on 2s lines -- killough:

    if (P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_UseTraverse ))
        if (!P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_NoWayTraverse ))
            S_StartSound (_g->usething, sfx_noway);
}


//
// RADIUS ATTACK
//




//
// PIT_RadiusAttack
// "bombsource" is the creature
// that caused the explosion at "bombspot".
//

bool PIT_RadiusAttack (mobj_t* thing)
{
    fixed_t dx;
    fixed_t dy;
    fixed_t dist;

    /* killough 8/20/98: allow bouncers to take damage
   * (missile bouncers are already excluded with MF_NOBLOCKMAP)
   */

    if (!(thing->flags & MF_SHOOTABLE))
        return true;

    // Boss spider and cyborg
    // take no damage from concussion.

    // killough 8/10/98: allow grenades to hurt anyone, unless
    // fired by Cyberdemons, in which case it won't hurt Cybers.

    if (thing->type == MT_CYBORG || thing->type == MT_SPIDER)
        return true;

    dx = D_abs(thing->x - _g->bombspot->x);
    dy = D_abs(thing->y - _g->bombspot->y);

    dist = dx>dy ? dx : dy;
    dist = (dist - P_RADIUS(thing)) >> FRACBITS;

    if (dist < 0)
        dist = 0;

    if (dist >= _g->bombdamage)
        return true;  // out of range

    if ( P_CheckSight (thing, _g->bombspot) )
    {
        // must be in direct path
        P_DamageMobj (thing, _g->bombspot, _g->bombsource, _g->bombdamage - dist);
    }

    return true;
}


//
// P_RadiusAttack
// Source is the creature that caused the explosion at spot.
//
void P_RadiusAttack(mobj_t* spot,mobj_t* source,int damage)
{
    int x;
    int y;

    int xl;
    int xh;
    int yl;
    int yh;

    fixed_t dist;

    I_RingPerfExplosion();
    dist = (damage+MAXRADIUS)<<FRACBITS;
    yh = (spot->y + dist - _g->bmaporgy)>>MAPBLOCKSHIFT;
    yl = (spot->y - dist - _g->bmaporgy)>>MAPBLOCKSHIFT;
    xh = (spot->x + dist - _g->bmaporgx)>>MAPBLOCKSHIFT;
    xl = (spot->x - dist - _g->bmaporgx)>>MAPBLOCKSHIFT;
    _g->bombspot = spot;
    _g->bombsource = source;
    _g->bombdamage = damage;

    for (y=yl ; y<=yh ; y++)
        for (x=xl ; x<=xh ; x++)
            P_BlockThingsIterator (x, y, PIT_RadiusAttack );
}



//
// SECTOR HEIGHT CHANGING
// After modifying a sectors floor or ceiling height,
// call this routine to adjust the positions
// of all things that touch the sector.
//
// If anything doesn't fit anymore, true will be returned.
// If crunch is true, they will take damage
//  as they are being crushed.
// If Crunch is false, you should set the sector height back
//  the way it was and call P_ChangeSector again
//  to undo the changes.
//



//
// PIT_ChangeSector
//

bool PIT_ChangeSector (mobj_t* thing)
{
    mobj_t* mo;

    if (P_ThingHeightClip (thing))
        return true; // keep checking

    // crunch bodies to giblets

    if (thing->health <= 0)
    {
        P_SetMobjState (thing, S_GIBS);
        P_WakeMobj (thing); // in case a patch makes S_GIBS animate

        thing->flags &= ~MF_SOLID;
        thing->height = 0;
        thing->radius = 0;
        return true; // keep checking
    }

    // crunch dropped items

    if (thing->flags & MF_DROPPED)
    {
        P_RemoveMobj (thing);

        // keep checking
        return true;
    }

    if (! (thing->flags & MF_SHOOTABLE) )
    {
        // assume it is bloody gibs or something
        return true;
    }

    _g->nofit = true;

    if (_g->crushchange && !(_g->leveltime&3)) {
        int t;
        P_DamageMobj(thing,NULL,NULL,10);

        // spray blood in a random direction
        mo = P_SpawnMobj (thing->x,
                          thing->y,
                          thing->z + thing->height/2, MT_BLOOD);

        /* killough 8/10/98: remove dependence on order of evaluation */
        t = P_Random();
        mo->momx = (t - P_Random ())<<12;
        t = P_Random();
        mo->momy = (t - P_Random ())<<12;
    }

    // keep checking (crush other things)
    return true;
}

//
// P_CheckSector
// Clip every thing in the blockmap blocks the sector covers
// (vanilla P_ChangeSector). MAXRADIUS pads the box so things
// centred just outside the sector are still checked.
//

bool P_CheckSector(sector_t* sector,bool crunch)
{
    fixed_t bbox[4];

    P_SectorBBox(sector, bbox);

    const int xl = (bbox[BOXLEFT]   - _g->bmaporgx - MAXRADIUS) >> MAPBLOCKSHIFT;
    const int xh = (bbox[BOXRIGHT]  - _g->bmaporgx + MAXRADIUS) >> MAPBLOCKSHIFT;
    const int yl = (bbox[BOXBOTTOM] - _g->bmaporgy - MAXRADIUS) >> MAPBLOCKSHIFT;
    const int yh = (bbox[BOXTOP]    - _g->bmaporgy + MAXRADIUS) >> MAPBLOCKSHIFT;

    _g->nofit = false;
    _g->crushchange = crunch;

    for (int x = xl; x <= xh; x++)
        for (int y = yl; y <= yh; y++)
            P_BlockThingsIterator(x, y, PIT_ChangeSector);

    return _g->nofit;
}

/* cphipps 2004/08/30 - 
 * Must clear tmthing at tic end, as it might contain a pointer to a removed thinker, or the level might have ended/been ended and we clear the objects it was pointing too. Hopefully we don't need to carry this between tics for sync. */
void P_MapStart(void)
{
#ifdef RANGECHECK
    if (_g->tmthing) I_Error("P_MapStart: tmthing set!");
#endif
}

void P_MapEnd(void)
{
    _g->tmthing = NULL;
}
