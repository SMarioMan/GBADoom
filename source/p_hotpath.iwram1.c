/* 32-bit ARM physics & simulation hotpath (.iwram1 overlay, time-shared with .iwram0 renderer).
 * Compiled with -marm -fno-lto -mlong-calls -finline-functions-called-once.
 * Preserves 100% exact Doom physics and RNG determinism.
 */
#include "code_opt.h"
ARM_CODE_DEFAULT

#include "doomstat.h"
#include "m_bbox.h"
#include "r_main.h"
#include "p_maputl.h"
#include "p_map.h"
#include "p_mobj.h"
#include "p_user.h"
#include "p_spec.h"
#include "p_inter.h"
#include "p_tick.h"
#include "p_pspr.h"
#include "m_random.h"
#include "s_sound.h"
#include "sounds.h"
#include "d_event.h"
#include "g_game.h"
#include "lprintf.h"
#include "global_data.h"

#define MAXBOB  0x100000
#define ANG5    (ANG90/18)
#define INVERSECOLORMAP 32

static inline void P_SetThingFloorCeiling(mobj_t* thing)
{
    thing->floorz = _g->tmfloorz;
    thing->ceilingz = _g->tmceilingz;
}

// --- p_maputl.c hot functions ---
// P_AproxDistance
// Gives an estimation of distance (not exact)
//

fixed_t CONSTFUNC P_AproxDistance(fixed_t dx, fixed_t dy)
{
    dx = D_abs(dx);
    dy = D_abs(dy);

    if (dx < dy)
        return dx+dy-(dx>>1);

    return dx+dy-(dy>>1);
}

//
// P_PointOnLineSide
// Returns 0 or 1
//
// killough 5/3/98: reformatted, cleaned up

int PUREFUNC P_PointOnLineSide(fixed_t x, fixed_t y, const line_t *line)
{
    const fixed_t lx = MAPTOFIXED(line->v1.x);
    const fixed_t ly = MAPTOFIXED(line->v1.y);

    // dx and dy are in map units, so no >>FRACBITS.
    return !line->dx ? x <= lx ? line->dy > 0 : line->dy < 0 :
            !line->dy ? y <= ly ? line->dx < 0 : line->dx > 0 :
            FixedMul(y-ly, line->dx) >=
            FixedMul(line->dy, x-lx);
}

//
// P_BoxOnLineSide
// Considers the line to be infinite
// Returns side 0 or 1, -1 if box crosses the line.
//
// killough 5/3/98: reformatted, cleaned up

int PUREFUNC P_BoxOnLineSide(const fixed_t *tmbox, const line_t *ld)
{
    int p;

    // Branches as LN_SLOPETYPE: vertical, horizontal, positive, negative.
    if (!ld->dx)
    {
        const fixed_t lx = MAPTOFIXED(ld->v1.x);
        return
                (tmbox[BOXLEFT] < lx) == (p = tmbox[BOXRIGHT] < lx) ?
                    p ^ (ld->dy < 0) : -1;
    }

    if (!ld->dy)
    {
        const fixed_t ly = MAPTOFIXED(ld->v1.y);
        return
                (tmbox[BOXBOTTOM] > ly) == (p = tmbox[BOXTOP] > ly) ?
                    p ^ (ld->dx < 0) : -1;
    }

    if ((ld->dx ^ ld->dy) >= 0)
        return
                P_PointOnLineSide(tmbox[BOXRIGHT], tmbox[BOXBOTTOM], ld) ==
                (p = P_PointOnLineSide(tmbox[BOXLEFT], tmbox[BOXTOP], ld)) ? p : -1;

    return
            (P_PointOnLineSide(tmbox[BOXLEFT], tmbox[BOXBOTTOM], ld)) ==
            (p = P_PointOnLineSide(tmbox[BOXRIGHT], tmbox[BOXTOP], ld)) ? p : -1;
}

//
// P_PointOnDivlineSide
// Returns 0 or 1.
//
// killough 5/3/98: reformatted, cleaned up

static int PUREFUNC P_PointOnDivlineSide(fixed_t x, fixed_t y, const divline_t *line)
{
    return
            !line->dx ? x <= line->x ? line->dy > 0 : line->dy < 0 :
                                       !line->dy ? y <= line->y ? line->dx < 0 : line->dx > 0 :
                                                                  (line->dy^line->dx^(x -= line->x)^(y -= line->y)) < 0 ? (line->dy^x) < 0 :
                                                                                                                          FixedMul(y>>8, line->dx>>8) >= FixedMul(line->dy>>8, x>>8);
}

//
// P_MakeDivline
//

static void P_MakeDivline(const line_t *li, divline_t *dl)
{
    dl->x = MAPTOFIXED(li->v1.x);
    dl->y = MAPTOFIXED(li->v1.y);
    dl->dx = MAPTOFIXED(li->dx);
    dl->dy = MAPTOFIXED(li->dy);
}

//
// P_InterceptVector
// Returns the fractional intercept point
// along the first divline.
// This is only called by the addthings
// and addlines traversers.
//

/* cph - this is killough's 4/19/98 version of P_InterceptVector and
 *  P_InterceptVector2 (which were interchangeable). We still use this
 *  in compatibility mode. */
fixed_t PUREFUNC P_InterceptVector2(const divline_t *v2, const divline_t *v1)
{
    fixed_t den;
    return (den = FixedMul(v1->dy>>8, v2->dx) - FixedMul(v1->dx>>8, v2->dy)) ?
                FixedDiv(FixedMul((v1->x - v2->x)>>8, v1->dy) +
                         FixedMul((v2->y - v1->y)>>8, v1->dx), den) : 0;
}

//
// P_LineOpening
// Sets opentop and openbottom to the window
// through a two sided line.
// OPTIMIZE: keep this precalculated
//


void P_LineOpening(const line_t *linedef)
{
    if (linedef->sidenum[1] == NO_INDEX)      // single sided line
    {
        _g->openrange = 0;
        return;
    }

    _g->openfrontsector = LN_FRONTSECTOR(linedef);
    _g->openbacksector = LN_BACKSECTOR(linedef);

    if (_g->openfrontsector->ceilingheight < _g->openbacksector->ceilingheight)
        _g->opentop = _g->openfrontsector->ceilingheight;
    else
        _g->opentop = _g->openbacksector->ceilingheight;

    if (_g->openfrontsector->floorheight > _g->openbacksector->floorheight)
    {
        _g->openbottom = _g->openfrontsector->floorheight;
        _g->lowfloor = _g->openbacksector->floorheight;
    }
    else
    {
        _g->openbottom = _g->openbacksector->floorheight;
        _g->lowfloor = _g->openfrontsector->floorheight;
    }
    _g->openrange = _g->opentop - _g->openbottom;
}

//
// THING POSITION SETTING
//

//
// P_UnsetThingPosition
// Unlinks a thing from block map and sectors.
// On each position change, BLOCKMAP and other
// lookups maintaining lists ot things inside
// these structures need to be updated.
//

void P_UnsetThingPosition (mobj_t *thing)
{
    if (!(thing->flags & MF_NOSECTOR))
    {
        /* invisible things don't need to be in sector list
       * unlink from subsector
       *
       * killough 8/11/98: simpler scheme using pointers-to-pointers for prev
       * pointers, allows head node pointers to be treated like everything else
       */

        mobj_t **sprev = thing->sprev;
        mobj_t  *snext = thing->snext;
        if ((*sprev = snext))  // unlink from sector list
            snext->sprev = sprev;
    }

    if (!(thing->flags & MF_NOBLOCKMAP))
    {
        /* inert things don't need to be in blockmap
       *
       * killough 8/11/98: simpler scheme using pointers-to-pointers for prev
       * pointers, allows head node pointers to be treated like everything else
       *
       * Also more robust, since it doesn't depend on current position for
       * unlinking. Old method required computing head node based on position
       * at time of unlinking, assuming it was the same position as during
       * linking.
       */

        mobj_t *bnext, **bprev = thing->bprev;
        if (bprev && (*bprev = bnext = thing->bnext))  // unlink from block map
            bnext->bprev = bprev;
    }
}

//
// P_SetThingPosition
// Links a thing into both a block and a sector
// based on it's x y.
// Sets thing->sector properly
//
// killough 5/3/98: reformatted, cleaned up

void P_SetThingPosition(mobj_t *thing)
{
    P_SetThingPositionInSector(thing, R_PointInSector(thing->x, thing->y));
}

// As P_SetThingPosition, for a caller that already knows the sector at
// thing->x, thing->y.

void P_SetThingPositionInSector(mobj_t *thing, sector_t *sec)
{                                                      // link into sector
    thing->sector = sec;
    if (!(thing->flags & MF_NOSECTOR))
    {
        // invisible things don't go into the sector links

        // killough 8/11/98: simpler scheme using pointer-to-pointer prev
        // pointers, allows head nodes to be treated like everything else

        mobj_t **link = &sec->thinglist;
        mobj_t *snext = *link;
        if ((thing->snext = snext))
            snext->sprev = &thing->snext;
        thing->sprev = link;
        *link = thing;
    }

    // link into blockmap
    if (!(thing->flags & MF_NOBLOCKMAP))
    {
        // inert things don't need to be in blockmap
        int blockx = (thing->x - _g->bmaporgx)>>MAPBLOCKSHIFT;
        int blocky = (thing->y - _g->bmaporgy)>>MAPBLOCKSHIFT;
        if (blockx>=0 && blockx < _g->bmapwidth && blocky>=0 && blocky < _g->bmapheight)
        {
            // killough 8/11/98: simpler scheme using pointer-to-pointer prev
            // pointers, allows head nodes to be treated like everything else

            mobj_t **link = &_g->blocklinks[blocky*_g->bmapwidth+blockx];
            mobj_t *bnext = *link;
            if ((thing->bnext = bnext))
                bnext->bprev = &thing->bnext;
            thing->bprev = link;
            *link = thing;
        }
        else        // thing is off the map
            thing->bnext = NULL, thing->bprev = NULL;
    }
}

//
// BLOCK MAP ITERATORS
// For each line/thing in the given mapblock,
// call the passed PIT_* function.
// If the function returns false,
// exit with false without checking anything else.
//

//
// P_BlockLinesIterator
// The validcount flags are used to avoid checking lines
// that are marked in multiple mapblocks,
// so increment validcount before the first call
// to P_BlockLinesIterator, then make one or more calls
// to it.
//
// killough 5/3/98: reformatted, cleaned up

bool P_BlockLinesIterator(int x, int y, bool func(const line_t*))
{

    if (x<0 || y<0 || x>=_g->bmapwidth || y>=_g->bmapheight)
        return true;

    // GbaWadUtil drops the leading 0 delimiter, so the list starts at
    // the first line and ends at 0xffff.
    const unsigned short* list = _g->blockmaplump + _g->blockmap[y*_g->bmapwidth+x];

    const int vcount = _g->validcount;
    linedata_t *linedata = _g->linedata;
    const line_t *lines = _g->lines;

    for ( ; *list != 0xffff ; list++)
    {
        const int lineno = *list;

        linedata_t *lt = &linedata[lineno];

        if (lt->validcount == vcount)
            continue;       // line has already been checked

        lt->validcount = vcount;

        if (!func(&lines[lineno]))
            return false;
    }

    return true;  // everything was checked
}

//
//
// P_BlockThingsIterator
//
// killough 5/3/98: reformatted, cleaned up

bool P_BlockThingsIterator(int x, int y, bool func(mobj_t*))
{
    mobj_t *mobj;
    if (!(x<0 || y<0 || x>=_g->bmapwidth || y>=_g->bmapheight))
        for (mobj = _g->blocklinks[y*_g->bmapwidth+x]; mobj; mobj = mobj->bnext)
            if (!func(mobj))
                return false;

    return true;
}

//
// INTERCEPT ROUTINES
//

// Check for limit and double size if necessary -- killough
static bool check_intercept(void)
{
    size_t offset = _g->intercept_p - _g->intercepts;

    return (offset < MAXINTERCEPTS);
}


// PIT_AddLineIntercepts.
// Looks for lines in the given block
// that intercept the given trace
// to add to the intercepts list.
//
// A line is crossed if its endpoints
// are on opposite sides of the trace.
//
// killough 5/3/98: reformatted, cleaned up

bool PIT_AddLineIntercepts(const line_t *ld)
{
    int       s1;
    int       s2;
    fixed_t   frac;
    divline_t dl;

    // avoid precision problems with two routines
    if (_g->trace.dx >  FRACUNIT*16 || _g->trace.dy >  FRACUNIT*16 ||
            _g->trace.dx < -FRACUNIT*16 || _g->trace.dy < -FRACUNIT*16)
    {
        s1 = P_PointOnDivlineSide (MAPTOFIXED(ld->v1.x), MAPTOFIXED(ld->v1.y), &_g->trace);
        s2 = P_PointOnDivlineSide (MAPTOFIXED(ld->v2.x), MAPTOFIXED(ld->v2.y), &_g->trace);
    }
    else
    {
        s1 = P_PointOnLineSide (_g->trace.x, _g->trace.y, ld);
        s2 = P_PointOnLineSide (_g->trace.x+_g->trace.dx, _g->trace.y+_g->trace.dy, ld);
    }

    if (s1 == s2)
        return true;        // line isn't crossed

    // hit the line
    P_MakeDivline(ld, &dl);
    frac = P_InterceptVector2(&_g->trace, &dl);

    if (frac < 0)
        return true;        // behind source

    if(!check_intercept())
        return false;

    _g->intercept_p->frac = frac;
    _g->intercept_p->isaline = true;
    _g->intercept_p->d.line = ld;
    _g->intercept_p++;

    return true;  // continue
}

//
// PIT_AddThingIntercepts
//
// killough 5/3/98: reformatted, cleaned up

bool PIT_AddThingIntercepts(mobj_t *thing)
{
    fixed_t   x1, y1;
    fixed_t   x2, y2;
    int       s1, s2;
    divline_t dl;
    fixed_t   frac;

    // check a corner to corner crossection for hit
    if ((_g->trace.dx ^ _g->trace.dy) > 0)
    {
        x1 = thing->x - P_RADIUS(thing);
        y1 = thing->y + P_RADIUS(thing);
        x2 = thing->x + P_RADIUS(thing);
        y2 = thing->y - P_RADIUS(thing);
    }
    else
    {
        x1 = thing->x - P_RADIUS(thing);
        y1 = thing->y - P_RADIUS(thing);
        x2 = thing->x + P_RADIUS(thing);
        y2 = thing->y + P_RADIUS(thing);
    }

    s1 = P_PointOnDivlineSide (x1, y1, &_g->trace);
    s2 = P_PointOnDivlineSide (x2, y2, &_g->trace);

    if (s1 == s2)
        return true;                // line isn't crossed

    dl.x = x1;
    dl.y = y1;
    dl.dx = x2-x1;
    dl.dy = y2-y1;

    frac = P_InterceptVector2(&_g->trace, &dl);

    if (frac < 0)
        return true;                // behind source

    if(!check_intercept())
        return false;

    _g->intercept_p->frac = frac;
    _g->intercept_p->isaline = false;
    _g->intercept_p->d.thing = thing;
    _g->intercept_p++;

    return true;          // keep going
}

//
// P_TraverseIntercepts
// Returns true if the traverser function returns true
// for all lines.
//
// killough 5/3/98: reformatted, cleaned up

bool P_TraverseIntercepts(traverser_t func, fixed_t maxfrac)
{
    intercept_t *in = NULL;
    int count = _g->intercept_p - _g->intercepts;
    while (count--)
    {
        fixed_t dist = INT_MAX;
        intercept_t *scan;
        for (scan = _g->intercepts; scan < _g->intercept_p; scan++)
            if (scan->frac < dist)
                dist = (in=scan)->frac;
        if (dist > maxfrac)
            return true;    // checked everything in range
        if (!func(in))
            return false;           // don't bother going farther
        in->frac = INT_MAX;
    }
    return true;                  // everything was traversed
}

//
// P_PathTraverse
// Traces a line from x1,y1 to x2,y2,
// calling the traverser function for each.
// Returns true if the traverser function returns true
// for all lines.
//
// killough 5/3/98: reformatted, cleaned up

bool P_PathTraverse(fixed_t x1, fixed_t y1, fixed_t x2, fixed_t y2,
                    int flags, bool trav(intercept_t *))
{
    fixed_t xt1, yt1;
    fixed_t xt2, yt2;
    fixed_t xstep, ystep;
    fixed_t partial, xpartial;
    fixed_t xintercept, yintercept;
    int     mapx, mapy;
    int     mapxstep, mapystep;
    int     count;

    _g->validcount++;
    _g->intercept_p = _g->intercepts;

    if (!((x1-_g->bmaporgx)&(MAPBLOCKSIZE-1)))
        x1 += FRACUNIT;     // don't side exactly on a line

    if (!((y1-_g->bmaporgy)&(MAPBLOCKSIZE-1)))
        y1 += FRACUNIT;     // don't side exactly on a line

    _g->trace.x = x1;
    _g->trace.y = y1;
    _g->trace.dx = x2 - x1;
    _g->trace.dy = y2 - y1;

    x1 -= _g->bmaporgx;
    y1 -= _g->bmaporgy;
    xt1 = x1>>MAPBLOCKSHIFT;
    yt1 = y1>>MAPBLOCKSHIFT;

    x2 -= _g->bmaporgx;
    y2 -= _g->bmaporgy;
    xt2 = x2>>MAPBLOCKSHIFT;
    yt2 = y2>>MAPBLOCKSHIFT;

    if (xt2 > xt1)
    {
        mapxstep = 1;
        partial = FRACUNIT - ((x1>>MAPBTOFRAC)&(FRACUNIT-1));
        ystep = FixedDiv (y2-y1,D_abs(x2-x1));
    }
    else
        if (xt2 < xt1)
        {
            mapxstep = -1;
            partial = (x1>>MAPBTOFRAC)&(FRACUNIT-1);
            ystep = FixedDiv (y2-y1,D_abs(x2-x1));
        }
        else
        {
            mapxstep = 0;
            partial = FRACUNIT;
            ystep = 256*FRACUNIT;
        }

    yintercept = (y1>>MAPBTOFRAC) + FixedMul(partial, ystep);
    xpartial = partial;

    if (yt2 > yt1)
    {
        mapystep = 1;
        partial = FRACUNIT - ((y1>>MAPBTOFRAC)&(FRACUNIT-1));
        xstep = FixedDiv (x2-x1,D_abs(y2-y1));
    }
    else
        if (yt2 < yt1)
        {
            mapystep = -1;
            partial = (y1>>MAPBTOFRAC)&(FRACUNIT-1);
            xstep = FixedDiv (x2-x1,D_abs(y2-y1));
        }
        else
        {
            mapystep = 0;
            partial = FRACUNIT;
            xstep = 256*FRACUNIT;
        }

    xintercept = (x1>>MAPBTOFRAC) + FixedMul (partial, xstep);

    // Rather than walking the whole trace before traversing (a hitscan is
    // 2048 units long however close the wall that stops it), traverse
    // whatever can't be preceded by anything still unwalked each time the
    // walk enters a new block column (row, if the trace is nearer vertical).
    // Lines in unwalked blocks cross the trace beyond that column's edge.
    // Things are linked by their centre, so they can be crossed up to their
    // radius before it, and a little more covers rounding.
    // walked is the distance along the major axis to the edge, less that
    // margin, in blocks; blockfrac converts blocks to trace fractions.
    bool xmajor = D_abs(x2 - x1) >= D_abs(y2 - y1);
    fixed_t major = D_abs(xmajor ? x2 - x1 : y2 - y1);
    fixed_t walked = (xmajor ? xpartial : partial) -
            ((_g->maxthingradius + 16*FRACUNIT) >> MAPBTOFRAC);
    fixed_t blockfrac = 0;

    if (major > MAPBLOCKSIZE) // shorter traces gain nothing
        blockfrac = FixedDiv(FRACUNIT, major >> MAPBTOFRAC);

    // Step through map blocks.
    // Count is present to prevent a round off error
    // from skipping the break.

    mapx = xt1;
    mapy = yt1;

    const fixed_t tx_min = (_g->trace.dx >= 0) ? _g->trace.x : (_g->trace.x + _g->trace.dx);
    const fixed_t tx_max = (_g->trace.dx >= 0) ? (_g->trace.x + _g->trace.dx) : _g->trace.x;
    const fixed_t ty_min = (_g->trace.dy >= 0) ? _g->trace.y : (_g->trace.y + _g->trace.dy);
    const fixed_t ty_max = (_g->trace.dy >= 0) ? (_g->trace.y + _g->trace.dy) : _g->trace.y;
    const int bmapwidth = _g->bmapwidth;
    const int bmapheight = _g->bmapheight;
    const int vcount = _g->validcount;
    linedata_t *linedata = _g->linedata;
    const line_t *lines = _g->lines;
    const unsigned short *blockmaplump = _g->blockmaplump;
    const unsigned short *blockmap = _g->blockmap;

    for (count = 0; count < 64; count++)
    {
        if (flags & PT_ADDLINES)
        {
            if (mapx >= 0 && mapy >= 0 && mapx < bmapwidth && mapy < bmapheight)
            {
                const unsigned short *list = blockmaplump + blockmap[mapy * bmapwidth + mapx];
                for (; *list != 0xffff; list++)
                {
                    const int lineno = *list;
                    linedata_t *lt = &linedata[lineno];
                    if (lt->validcount == vcount)
                        continue;
                    lt->validcount = vcount;
                    const line_t *ld = &lines[lineno];
                    if (MAPTOFIXED(ld->bbox[BOXRIGHT]) < tx_min ||
                        MAPTOFIXED(ld->bbox[BOXLEFT]) > tx_max ||
                        MAPTOFIXED(ld->bbox[BOXTOP]) < ty_min ||
                        MAPTOFIXED(ld->bbox[BOXBOTTOM]) > ty_max)
                        continue;
                    if (!PIT_AddLineIntercepts(ld))
                        return false; // early out
                }
            }
        }

        if (flags & PT_ADDTHINGS)
        {
            if (mapx >= 0 && mapy >= 0 && mapx < bmapwidth && mapy < bmapheight)
            {
                for (mobj_t *mobj = _g->blocklinks[mapy * bmapwidth + mapx]; mobj; mobj = mobj->bnext)
                {
                    fixed_t rad = P_RADIUS(mobj);
                    if (mobj->x + rad < tx_min || mobj->x - rad > tx_max ||
                        mobj->y + rad < ty_min || mobj->y - rad > ty_max)
                        continue;
                    if (!PIT_AddThingIntercepts(mobj))
                        return false; // early out
                }
            }
        }

        if (mapx == xt2 && mapy == yt2)
            break;

        bool newmajor = false;

        if ((yintercept >> FRACBITS) == mapy)
        {
            yintercept += ystep;
            mapx += mapxstep;
            newmajor = xmajor;
        }
        else
            if ((xintercept >> FRACBITS) == mapx)
            {
                xintercept += xstep;
                mapy += mapystep;
                newmajor = !xmajor;
            }

        if (newmajor && blockfrac)
        {
            if (walked > 0 && !P_TraverseIntercepts(trav, FixedMul(walked, blockfrac)))
                return false;

            walked += FRACUNIT;
        }
    }

    // go through the sorted list
    return P_TraverseIntercepts(trav, FRACUNIT);
}

// --- p_map.c hot functions ---
static int untouched(const line_t *ld)
{
    fixed_t x, y, tmbbox[4];
    return
            (tmbbox[BOXRIGHT] = (x=_g->tmthing->x)+P_RADIUS(_g->tmthing)) <= MAPTOFIXED(ld->bbox[BOXLEFT]) ||
            (tmbbox[BOXLEFT] = x-P_RADIUS(_g->tmthing)) >= MAPTOFIXED(ld->bbox[BOXRIGHT]) ||
            (tmbbox[BOXTOP] = (y=_g->tmthing->y)+P_RADIUS(_g->tmthing)) <= MAPTOFIXED(ld->bbox[BOXBOTTOM]) ||
            (tmbbox[BOXBOTTOM] = y-P_RADIUS(_g->tmthing)) >= MAPTOFIXED(ld->bbox[BOXTOP]) ||
            P_BoxOnLineSide(tmbbox, ld) != -1;
}

//
// PIT_CheckLine
// Adjusts tmfloorz and tmceilingz as lines are contacted
//

static // killough 3/26/98: make static
bool PIT_CheckLine (const line_t* ld)
{
    const fixed_t* tmbbox = _g->tmbbox;
    const short* ldbbox = ld->bbox;

    if (tmbbox[BOXLEFT] >= MAPTOFIXED(ldbbox[BOXRIGHT]))
        return true;

    if (tmbbox[BOXRIGHT] <= MAPTOFIXED(ldbbox[BOXLEFT]))
        return true;

    if (tmbbox[BOXBOTTOM] >= MAPTOFIXED(ldbbox[BOXTOP]))
        return true;

    if (tmbbox[BOXTOP] <= MAPTOFIXED(ldbbox[BOXBOTTOM]))
        return true;

    if (P_BoxOnLineSide(tmbbox, ld) != -1)
        return true; // didn't hit it

    // A line has been hit

    // The moving thing's destination position will cross the given line.
    // If this should not be allowed, return false.
    // If the line is special, keep track of it
    // to process later if the move is proven ok.
    // NOTE: specials are NOT sorted by order,
    // so two special lines that are only 8 pixels apart
    // could be crossed in either order.

    // killough 7/24/98: allow player to move out of 1s wall, to prevent sticking
    if (ld->sidenum[1] == NO_INDEX) // one sided line
    {
        _g->blockline = ld;
        return _g->tmunstuck && !untouched(ld) &&
                FixedMul(_g->tmx-_g->tmthing->x,MAPTOFIXED(ld->dy)) > FixedMul(_g->tmy-_g->tmthing->y,MAPTOFIXED(ld->dx));
    }

    // killough 8/10/98: allow bouncing objects to pass through as missiles
    if (!(_g->tmthing->flags & (MF_MISSILE)))
    {
        if (ld->flags & ML_BLOCKING)           // explicitly blocking everything
            return _g->tmunstuck && !untouched(ld);  // killough 8/1/98: allow escape

        if (!P_MobjIsPlayer(_g->tmthing) && ld->flags & ML_BLOCKMONSTERS)
            return false; // block monsters only
    }

    // set openrange, opentop, openbottom
    // these define a 'window' from one sector to another across this line

    P_LineOpening (ld);

    // adjust floor & ceiling heights

    if (_g->opentop < _g->tmceilingz)
    {
        _g->tmceilingz = _g->opentop;
        _g->ceilingline = ld;
        _g->blockline = ld;
    }

    if (_g->openbottom > _g->tmfloorz)
    {
        _g->tmfloorz = _g->openbottom;
        _g->floorline = ld;          // killough 8/1/98: remember floor linedef
        _g->blockline = ld;
    }

    if (_g->lowfloor < _g->tmdropoffz)
        _g->tmdropoffz = _g->lowfloor;

    // if contacted a special line, add it to the list

    if (LN_SPECIAL(ld))
    {
        // 1/11/98 killough: remove limit on lines hit, by array doubling
        if (_g->numspechit < 4)
        {
            _g->spechit[_g->numspechit++] = ld;
        }
    }

    return true;
}

//
// PIT_CheckThing
//

static bool PIT_CheckThing(mobj_t *thing) // killough 3/26/98: make static
{
    // killough 11/98: add touchy things
    if (!(thing->flags & (MF_SOLID|MF_SPECIAL|MF_SHOOTABLE)))
        return true;

    mobj_t* tmthing = _g->tmthing;

    const fixed_t blockdist = P_RADIUS(thing) + P_RADIUS(tmthing);

    if (D_abs(thing->x - _g->tmx) >= blockdist || D_abs(thing->y - _g->tmy) >= blockdist)
        return true; // didn't hit it

    // killough 11/98:
    //
    // This test has less information content (it's almost always false), so it
    // should not be moved up to first, as it adds more overhead than it removes.

    // don't clip against self

    if (thing == tmthing)
        return true;

    // check for skulls slamming into things

    if (tmthing->flags & MF_SKULLFLY)
    {
        // A flying skull is smacking something.
        // Determine damage amount, and the skull comes to a dead stop.

        int damage = ((P_Random()%8)+1)*mobjinfo[tmthing->type].damage;

        P_DamageMobj (thing, tmthing, tmthing, damage);

        tmthing->flags &= ~MF_SKULLFLY;
        tmthing->momx = tmthing->momy = tmthing->momz = 0;

        P_SetMobjState (tmthing, mobjinfo[tmthing->type].spawnstate);

        return false;   // stop moving
    }

    // missiles can hit other things
    // killough 8/10/98: bouncing non-solid things can hit other things too

    if (tmthing->flags & MF_MISSILE)
    {
        // see if it went over / under

        if (tmthing->z > thing->z + thing->height)
            return true;    // overhead

        if (tmthing->z+tmthing->height < thing->z)
            return true;    // underneath

        if (tmthing->target && (tmthing->target->type == thing->type ||
                                (tmthing->target->type == MT_KNIGHT && thing->type == MT_BRUISER)||
                                (tmthing->target->type == MT_BRUISER && thing->type == MT_KNIGHT)))
        {

            if (thing == tmthing->target)
                return true;                // Don't hit same species as originator.
            else
                if (thing->type != MT_PLAYER) // Explode, but do no damage.
                    return false;         // Let players missile other players.
        }

        // killough 8/10/98: if moving thing is not a missile, no damage
        // is inflicted, and momentum is reduced if object hit is solid.

        if (!(tmthing->flags & MF_MISSILE))
        {
            if (!(thing->flags & MF_SOLID))
            {
                return true;
            }
            else
            {
                tmthing->momx = -tmthing->momx;
                tmthing->momy = -tmthing->momy;

                if (!(tmthing->flags & MF_NOGRAVITY))
                {
                    tmthing->momx >>= 2;
                    tmthing->momy >>= 2;
                }
                return false;
            }
        }

        if (!(thing->flags & MF_SHOOTABLE))
            return !(thing->flags & MF_SOLID); // didn't do any damage

        // damage / explode

        int damage = ((P_Random()%8)+1)*mobjinfo[tmthing->type].damage;
        P_DamageMobj (thing, tmthing, tmthing->target, damage);

        // don't traverse any more
        return false;
    }

    // check for special pickup

    if (thing->flags & MF_SPECIAL)
    {
        unsigned int solid = thing->flags & MF_SOLID;
        if (tmthing->flags & MF_PICKUP)
            P_TouchSpecialThing(thing, tmthing); // can remove thing
        return !solid;
    }

    // killough 3/16/98: Allow non-solid moving objects to move through solid
    // ones, by allowing the moving thing (tmthing) to move if it's non-solid,
    // despite another solid thing being in the way.
    // killough 4/11/98: Treat no-clipping things as not blocking
    // ...but not in demo_compatibility mode

    return !(thing->flags & MF_SOLID) || ((thing->flags & MF_NOCLIP || !(tmthing->flags & MF_SOLID)));
}

// This routine checks for Lost Souls trying to be spawned      // phares
// across 1-sided lines, impassible lines, or "monsters can't   //   |
// cross" lines. Draw an imaginary line between the PE          //   V
// and the new Lost Soul spawn spot. If that line crosses
// a 'blocking' line, then disallow the spawn. Only search
// lines in the blocks of the blockmap where the bounding box
// of the trajectory line resides. Then check bounding box
// of the trajectory vs. the bounding box of each blocking
// line to see if the trajectory and the blocking line cross.
// Then check the PE and LS to see if they're on different
// sides of the blocking line. If so, return true, otherwise
// false.
bool P_CheckPosition (mobj_t* thing,fixed_t x,fixed_t y)
{
    int     xl;
    int     xh;
    int     yl;
    int     yh;
    int     bx;
    int     by;
    sector_t*  newsec;

    _g->tmthing = thing;

    _g->tmx = x;
    _g->tmy = y;

    const fixed_t tmrad = P_RADIUS(thing);
    _g->tmbbox[BOXTOP] = y + tmrad;
    _g->tmbbox[BOXBOTTOM] = y - tmrad;
    _g->tmbbox[BOXRIGHT] = x + tmrad;
    _g->tmbbox[BOXLEFT] = x - tmrad;

    _g->floorline = _g->blockline = _g->ceilingline = NULL; // killough 8/1/98

    // Whether object can get out of a sticky situation:
    _g->tmunstuck = P_MobjIsPlayer(thing) &&          /* only players */
            P_MobjIsPlayer(thing)->mo == thing; /* not under old demos */

    _g->validcount++;
    _g->numspechit = 0;

    // Exact sector-unchanged optimization: if (thing->x, thing->y) lies strictly
    // inside tmbbox and NO linedef intersects tmbbox, the segment cannot cross any
    // sector boundary, so newsec == thing->sector without walking the BSP tree.
    bool sector_resolved;
    if (thing->sector != NULL && !(thing->flags & MF_NOCLIP) &&
        D_abs(x - thing->x) < tmrad && D_abs(y - thing->y) < tmrad)
    {
        newsec = thing->sector;
        sector_resolved = false;
    }
    else
    {
        newsec = R_PointInSector(x, y);
        sector_resolved = true;
    }

    _g->tmsector = newsec;
    _g->tmfloorz = _g->tmdropoffz = newsec->floorheight;
    _g->tmceilingz = newsec->ceilingheight;

    if ( thing->flags & MF_NOCLIP )
        return true;

    // Check lines first.
    // A player/monster is more likely to be blocked by a line than a thing.
    // Inline blockmap walk + AABB rejection avoids indirect calls for >85% of lines.

    const fixed_t *tmbbox = _g->tmbbox;
    const int bmapwidth = _g->bmapwidth;
    const int bmapheight = _g->bmapheight;
    const int vcount = _g->validcount;
    linedata_t *linedata = _g->linedata;
    const line_t *lines = _g->lines;
    const unsigned short *blockmaplump = _g->blockmaplump;
    const unsigned short *blockmap = _g->blockmap;

    xl = (tmbbox[BOXLEFT] - _g->bmaporgx)>>MAPBLOCKSHIFT;
    xh = (tmbbox[BOXRIGHT] - _g->bmaporgx)>>MAPBLOCKSHIFT;
    yl = (tmbbox[BOXBOTTOM] - _g->bmaporgy)>>MAPBLOCKSHIFT;
    yh = (tmbbox[BOXTOP] - _g->bmaporgy)>>MAPBLOCKSHIFT;

    if (xl < 0) xl = 0;
    if (yl < 0) yl = 0;
    if (xh >= bmapwidth) xh = bmapwidth - 1;
    if (yh >= bmapheight) yh = bmapheight - 1;

    for (bx=xl ; bx<=xh ; bx++)
    {
        for (by=yl ; by<=yh ; by++)
        {
            const unsigned short *list = blockmaplump + blockmap[by * bmapwidth + bx];
            for (; *list != 0xffff; list++)
            {
                const int lineno = *list;
                linedata_t *lt = &linedata[lineno];
                if (lt->validcount == vcount)
                    continue;
                lt->validcount = vcount;
                const line_t *ld = &lines[lineno];
                if (tmbbox[BOXLEFT] >= MAPTOFIXED(ld->bbox[BOXRIGHT]) ||
                    tmbbox[BOXRIGHT] <= MAPTOFIXED(ld->bbox[BOXLEFT]) ||
                    tmbbox[BOXBOTTOM] >= MAPTOFIXED(ld->bbox[BOXTOP]) ||
                    tmbbox[BOXTOP] <= MAPTOFIXED(ld->bbox[BOXBOTTOM]))
                    continue;
                if (P_BoxOnLineSide(tmbbox, ld) != -1)
                    continue;
                if (!sector_resolved)
                {
                    // Resolve exact destination sector before first contacted line adjusts floor/ceiling
                    newsec = R_PointInSector(x, y);
                    sector_resolved = true;
                    if (newsec != _g->tmsector)
                    {
                        _g->tmsector = newsec;
                        _g->tmfloorz = _g->tmdropoffz = newsec->floorheight;
                        _g->tmceilingz = newsec->ceilingheight;
                    }
                }
                if (!PIT_CheckLine(ld))
                    return false; // doesn't fit
            }
        }
    }

    // The bounding box is extended by MAXRADIUS
    // because mobj_ts are grouped into mapblocks
    // based on their origin point, and can overlap
    // into adjacent blocks by up to MAXRADIUS units.

    xl = (tmbbox[BOXLEFT] - _g->bmaporgx - MAXRADIUS)>>MAPBLOCKSHIFT;
    xh = (tmbbox[BOXRIGHT] - _g->bmaporgx + MAXRADIUS)>>MAPBLOCKSHIFT;
    yl = (tmbbox[BOXBOTTOM] - _g->bmaporgy - MAXRADIUS)>>MAPBLOCKSHIFT;
    yh = (tmbbox[BOXTOP] - _g->bmaporgy + MAXRADIUS)>>MAPBLOCKSHIFT;

    if (xl < 0) xl = 0;
    if (yl < 0) yl = 0;
    if (xh >= bmapwidth) xh = bmapwidth - 1;
    if (yh >= bmapheight) yh = bmapheight - 1;

    mobj_t *const tmthing = _g->tmthing;
    mobj_t **blocklinks = _g->blocklinks;

    for (bx=xl ; bx<=xh ; bx++)
    {
        for (by=yl ; by<=yh ; by++)
        {
            for (mobj_t *mobj = blocklinks[by * bmapwidth + bx]; mobj; mobj = mobj->bnext)
            {
                if (mobj == tmthing)
                    continue;
                if (!(mobj->flags & (MF_SOLID | MF_SPECIAL | MF_SHOOTABLE)))
                    continue;
                const fixed_t blockdist = P_RADIUS(mobj) + tmrad;
                if (D_abs(mobj->x - x) >= blockdist || D_abs(mobj->y - y) >= blockdist)
                    continue;
                if (!PIT_CheckThing(mobj))
                    return false;
            }
        }
    }

    return true;
}


//
// P_TryMove
// Attempt to move to a new position,
// crossing special lines unless MF_TELEPORT is set.
//
bool P_TryMove(mobj_t* thing,fixed_t x,fixed_t y, bool dropoff)
{
    fixed_t oldx;
    fixed_t oldy;

    _g->felldown = _g->floatok = false;               // killough 11/98

    if (!P_CheckPosition (thing, x, y))
        return false;   // solid wall or thing

    if ( !(thing->flags & MF_NOCLIP) )
    {
        // killough 7/26/98: reformatted slightly
        // killough 8/1/98: Possibly allow escape if otherwise stuck

        if (_g->tmceilingz - _g->tmfloorz < thing->height ||     // doesn't fit
                // mobj must lower to fit
                (_g->floatok = true, !(thing->flags & MF_TELEPORT) &&
                 _g->tmceilingz - thing->z < thing->height) ||
                // too big a step up
                (!(thing->flags & MF_TELEPORT) &&
                 _g->tmfloorz - thing->z > 24*FRACUNIT))
            return _g->tmunstuck
                    && !(_g->ceilingline && untouched(_g->ceilingline))
                    && !(  _g->floorline && untouched(  _g->floorline));

        /* killough 3/15/98: Allow certain objects to drop off
       * killough 7/24/98, 8/1/98:
       * Prevent monsters from getting stuck hanging off ledges
       * killough 10/98: Allow dropoffs in controlled circumstances
       * killough 11/98: Improve symmetry of clipping on stairs
       */

        if (!(thing->flags & (MF_DROPOFF|MF_FLOAT)))
        {
            if (!dropoff)
            {
                if (_g->tmfloorz - _g->tmdropoffz > 24*FRACUNIT)
                    return false;
            }
            else
            { /* dropoff allowed -- check for whether it fell more than 24 */
                _g->felldown = !(thing->flags & MF_NOGRAVITY) && thing->z - _g->tmfloorz > 24*FRACUNIT;
            }
        }
    }

    // the move is ok,
    // so unlink from the old position and link into the new position

    P_UnsetThingPosition (thing);

    oldx = thing->x;
    oldy = thing->y;
    P_SetThingFloorCeiling(thing);
    thing->x = x;
    thing->y = y;

    P_SetThingPositionInSector (thing, _g->tmsector);

    // if any special lines were hit, do the effect

    if (! (thing->flags&(MF_TELEPORT|MF_NOCLIP)) )
        while (_g->numspechit--)
            if (LN_SPECIAL(_g->spechit[_g->numspechit]))  // see if the line was crossed
            {
                int oldside;
                if ((oldside = P_PointOnLineSide(oldx, oldy, _g->spechit[_g->numspechit])) !=
                        P_PointOnLineSide(thing->x, thing->y, _g->spechit[_g->numspechit]))
                    P_CrossSpecialLine(_g->spechit[_g->numspechit], oldside, thing);
            }

    return true;
}

//
// P_ThingHeightClip
// Takes a valid thing and adjusts the thing->floorz,
// thing->ceilingz, and possibly thing->z.
// This is called for all nearby monsters
// whenever a sector changes height.
// If the thing doesn't fit,
// the z will be set to the lowest value
// and false will be returned.
//
void P_HitSlideLine (const line_t* ld)
{
    int     side;
    angle_t lineangle;
    angle_t moveangle;
    angle_t deltaangle;
    fixed_t movelen;
    fixed_t newlen;
    //   |
    // Under icy conditions, if the angle of approach to the wall     //   V
    // is more than 45 degrees, then you'll bounce and lose half
    // your momentum. If less than 45 degrees, you'll slide along
    // the wall. 45 is arbitrary and is believable.

    // Check for the special cases of horz or vert walls.

    /* killough 10/98: only bounce if hit hard (prevents wobbling)
   * cph - DEMOSYNC - should only affect players in Boom demos? */

    if (LN_SLOPETYPE(ld) == ST_HORIZONTAL)
    {
        _g->tmymove = 0; // no more movement in the Y direction
        return;
    }

    if (LN_SLOPETYPE(ld) == ST_VERTICAL)
    {                                                          // phares
        _g->tmxmove = 0; // no more movement in the X direction
        return;
    }

    // The wall is angled. Bounce if the angle of approach is         // phares
    // less than 45 degrees.                                          // phares

    side = P_PointOnLineSide (_g->slidemo->x, _g->slidemo->y, ld);

    lineangle = R_PointToAngle2 (0,0, MAPTOFIXED(ld->dx), MAPTOFIXED(ld->dy));
    if (side == 1)
        lineangle += ANG180;

    moveangle = R_PointToAngle2 (0,0, _g->tmxmove, _g->tmymove);

    // killough 3/2/98:
    // The moveangle+=10 breaks v1.9 demo compatibility in
    // some demos, so it needs demo_compatibility switch.

    moveangle += 10; // prevents sudden path reversal due to        // phares
    // rounding error                              //   |
    deltaangle = moveangle-lineangle;                                 //   V
    movelen = P_AproxDistance (_g->tmxmove, _g->tmymove);
    //   |
    // phares
    if (deltaangle > ANG180)
        deltaangle += ANG180;

    //  I_Error ("SlideLine: ang>ANG180");

    lineangle >>= ANGLETOFINESHIFT;
    deltaangle >>= ANGLETOFINESHIFT;
    newlen = FixedMul (movelen, finecosine[deltaangle]);
    _g->tmxmove = FixedMul (newlen, finecosine[lineangle]);
    _g->tmymove = FixedMul (newlen, finesine[lineangle]);
    // phares
}


//
// PTR_SlideTraverse
//

bool PTR_SlideTraverse (intercept_t* in)
{
    const line_t* li;

    if (!in->isaline)
        I_Error ("PTR_SlideTraverse: not a line?");

    li = in->d.line;

    if ( ! (li->flags & ML_TWOSIDED) )
    {
        if (P_PointOnLineSide (_g->slidemo->x, _g->slidemo->y, li))
            return true; // don't hit the back side
        goto isblocking;
    }

    // set openrange, opentop, openbottom.
    // These define a 'window' from one sector to another across a line

    P_LineOpening (li);

    if (_g->openrange < _g->slidemo->height)
        goto isblocking;  // doesn't fit

    if (_g->opentop - _g->slidemo->z < _g->slidemo->height)
        goto isblocking;  // mobj is too high

    if (_g->openbottom - _g->slidemo->z > 24*FRACUNIT )
        goto isblocking;  // too big a step up

    // this line doesn't block movement

    return true;

    // the line does block movement,
    // see if it is closer than best so far

isblocking:

    if (in->frac < _g->bestslidefrac)
    {
        _g->bestslidefrac = in->frac;
        _g->bestslideline = li;
    }

    return false; // stop
}


//
// P_SlideMove
// The momx / momy move is bad, so try to slide
// along a wall.
// Find the first line hit, move flush to it,
// and slide along it
//
// This is a kludgy mess.
//
// killough 11/98: reformatted

void P_SlideMove(mobj_t *mo)
{
    int hitcount = 3;

    _g->slidemo = mo; // the object that's sliding

    do
    {
        fixed_t leadx, leady, trailx, traily;

        if (!--hitcount)
            goto stairstep;   // don't loop forever

        // trace along the three leading corners

        if (mo->momx > 0)
            leadx = mo->x + P_RADIUS(mo), trailx = mo->x - P_RADIUS(mo);
        else
            leadx = mo->x - P_RADIUS(mo), trailx = mo->x + P_RADIUS(mo);

        if (mo->momy > 0)
            leady = mo->y + P_RADIUS(mo), traily = mo->y - P_RADIUS(mo);
        else
            leady = mo->y - P_RADIUS(mo), traily = mo->y + P_RADIUS(mo);

        _g->bestslidefrac = FRACUNIT+1;

        P_PathTraverse(leadx, leady, leadx+mo->momx, leady+mo->momy,
                       PT_ADDLINES, PTR_SlideTraverse);
        P_PathTraverse(trailx, leady, trailx+mo->momx, leady+mo->momy,
                       PT_ADDLINES, PTR_SlideTraverse);
        P_PathTraverse(leadx, traily, leadx+mo->momx, traily+mo->momy,
                       PT_ADDLINES, PTR_SlideTraverse);

        // move up to the wall

        if (_g->bestslidefrac == FRACUNIT+1)
        {
            // the move must have hit the middle, so stairstep

stairstep:

            /* killough 3/15/98: Allow objects to drop off ledges
     *
     * phares 5/4/98: kill momentum if you can't move at all
     * This eliminates player bobbing if pressed against a wall
     * while on ice.
     *
     * killough 10/98: keep buggy code around for old Boom demos
     *
     * cph 2000/09//23: buggy code was only in Boom v2.01
     */

            if (!P_TryMove(mo, mo->x, mo->y + mo->momy, true))
                P_TryMove(mo, mo->x + mo->momx, mo->y, true);


            break;
        }

        // fudge a bit to make sure it doesn't hit

        if ((_g->bestslidefrac -= 0x800) > 0)
        {
            fixed_t newx = FixedMul(mo->momx, _g->bestslidefrac);
            fixed_t newy = FixedMul(mo->momy, _g->bestslidefrac);

            // killough 3/15/98: Allow objects to drop off ledges

            if (!P_TryMove(mo, mo->x+newx, mo->y+newy, true))
                goto stairstep;
        }

        // Now continue along the wall.
        // First calculate remainder.

        _g->bestslidefrac = FRACUNIT-(_g->bestslidefrac+0x800);

        if (_g->bestslidefrac > FRACUNIT)
            _g->bestslidefrac = FRACUNIT;

        if (_g->bestslidefrac <= 0)
            break;

        _g->tmxmove = FixedMul(mo->momx, _g->bestslidefrac);
        _g->tmymove = FixedMul(mo->momy, _g->bestslidefrac);

        P_HitSlideLine(_g->bestslideline); // clip the moves

        mo->momx = _g->tmxmove;
        mo->momy = _g->tmymove;

        /* killough 10/98: affect the bobbing the same way (but not voodoo dolls)
       * cph - DEMOSYNC? */
        if (P_MobjIsPlayer(mo) && P_MobjIsPlayer(mo)->mo == mo)
        {
            if (D_abs(P_MobjIsPlayer(mo)->momx) > D_abs(_g->tmxmove))
                P_MobjIsPlayer(mo)->momx = _g->tmxmove;
            if (D_abs(P_MobjIsPlayer(mo)->momy) > D_abs(_g->tmymove))
                P_MobjIsPlayer(mo)->momy = _g->tmymove;
        }
    }  // killough 3/15/98: Allow objects to drop off ledges:
    while (!P_TryMove(mo, mo->x+_g->tmxmove, mo->y+_g->tmymove, true));
}

//
// P_LineAttack
//



//
// PTR_AimTraverse
// Sets linetaget and aimslope when a target is aimed at.
//
bool PTR_AimTraverse (intercept_t* in)
{
    const line_t* li;
    mobj_t* th;
    fixed_t slope;
    fixed_t thingtopslope;
    fixed_t thingbottomslope;
    fixed_t dist;

    if (in->isaline)
    {
        li = in->d.line;

        if ( !(li->flags & ML_TWOSIDED) )
            return false;   // stop

        // Crosses a two sided line.
        // A two sided line will restrict
        // the possible target ranges.

        P_LineOpening (li);

        if (_g->openbottom >= _g->opentop)
            return false;   // stop

        dist = FixedMul(_g->attackrange, in->frac);

        if (LN_FRONTSECTOR(li)->floorheight != LN_BACKSECTOR(li)->floorheight)
        {
            slope = FixedDiv (_g->openbottom - _g->shootz , dist);

            if (slope > _g->bottomslope)
                _g->bottomslope = slope;
        }

        if (LN_FRONTSECTOR(li)->ceilingheight != LN_BACKSECTOR(li)->ceilingheight)
        {
            slope = FixedDiv (_g->opentop - _g->shootz , dist);
            if (slope < _g->topslope)
                _g->topslope = slope;
        }

        if (_g->topslope <= _g->bottomslope)
            return false;   // stop

        return true;    // shot continues
    }

    // shoot a thing

    th = in->d.thing;
    if (th == _g->shootthing)
        return true;    // can't shoot self

    if (!(th->flags&MF_SHOOTABLE))
        return true;    // corpse or something

    // check angles to see if the thing can be aimed at

    dist = FixedMul (_g->attackrange, in->frac);
    thingtopslope = FixedDiv (th->z+th->height - _g->shootz , dist);

    if (thingtopslope < _g->bottomslope)
        return true;    // shot over the thing

    thingbottomslope = FixedDiv (th->z - _g->shootz, dist);

    if (thingbottomslope > _g->topslope)
        return true;    // shot under the thing

    // this thing can be hit!

    if (thingtopslope > _g->topslope)
        thingtopslope = _g->topslope;

    if (thingbottomslope < _g->bottomslope)
        thingbottomslope = _g->bottomslope;

    _g->aimslope = (thingtopslope+thingbottomslope)/2;
    _g->linetarget = th;

    return false;   // don't go any farther
}


//
// PTR_ShootTraverse
//
bool PTR_ShootTraverse (intercept_t* in)
{
    fixed_t x;
    fixed_t y;
    fixed_t z;
    fixed_t frac;

    mobj_t* th;

    fixed_t slope;
    fixed_t dist;
    fixed_t thingtopslope;
    fixed_t thingbottomslope;

    if (in->isaline)
    {
        const line_t *li = in->d.line;

        if (LN_SPECIAL(li))
            P_ShootSpecialLine (_g->shootthing, li);

        if (li->flags & ML_TWOSIDED)
        {  // crosses a two sided (really 2s) line
            P_LineOpening (li);
            dist = FixedMul(_g->attackrange, in->frac);

            // killough 11/98: simplify

            if ((LN_FRONTSECTOR(li)->floorheight==LN_BACKSECTOR(li)->floorheight ||
                 (slope = FixedDiv(_g->openbottom - _g->shootz , dist)) <= _g->aimslope) &&
                    (LN_FRONTSECTOR(li)->ceilingheight==LN_BACKSECTOR(li)->ceilingheight ||
                     (slope = FixedDiv (_g->opentop - _g->shootz , dist)) >= _g->aimslope))
                return true;      // shot continues
        }

        // hit line
        // position a bit closer

        frac = in->frac - FixedDiv (4*FRACUNIT,_g->attackrange);
        x = _g->trace.x + FixedMul (_g->trace.dx, frac);
        y = _g->trace.y + FixedMul (_g->trace.dy, frac);
        z = _g->shootz + FixedMul (_g->aimslope, FixedMul(frac, _g->attackrange));

        if (LN_FRONTSECTOR(li)->ceilingpic == _g->skyflatnum)
        {
            // don't shoot the sky!

            if (z > LN_FRONTSECTOR(li)->ceilingheight)
                return false;

            // it's a sky hack wall

            if  (LN_BACKSECTOR(li) && LN_BACKSECTOR(li)->ceilingpic == _g->skyflatnum)
                if (LN_BACKSECTOR(li)->ceilingheight < z)
                    return false;
        }

        // Spawn bullet puffs.

        P_SpawnPuff (x,y,z);

        // don't go any farther

        return false;
    }

    // shoot a thing

    th = in->d.thing;
    if (th == _g->shootthing)
        return true;  // can't shoot self

    if (!(th->flags&MF_SHOOTABLE))
        return true;  // corpse or something

    // check angles to see if the thing can be aimed at

    dist = FixedMul (_g->attackrange, in->frac);
    thingtopslope = FixedDiv (th->z+th->height - _g->shootz , dist);

    if (thingtopslope < _g->aimslope)
        return true;  // shot over the thing

    thingbottomslope = FixedDiv (th->z - _g->shootz, dist);

    if (thingbottomslope > _g->aimslope)
        return true;  // shot under the thing

    // hit thing
    // position a bit closer

    frac = in->frac - FixedDiv (10*FRACUNIT,_g->attackrange);

    x = _g->trace.x + FixedMul (_g->trace.dx, frac);
    y = _g->trace.y + FixedMul (_g->trace.dy, frac);
    z = _g->shootz + FixedMul (_g->aimslope, FixedMul(frac, _g->attackrange));

    // Spawn bullet puffs or blod spots,
    // depending on target type.
    if (in->d.thing->flags & MF_NOBLOOD)
        P_SpawnPuff (x,y,z);
    else
        P_SpawnBlood (x,y,z, _g->la_damage);

    if (_g->la_damage)
        P_DamageMobj (th, _g->shootthing, _g->shootthing, _g->la_damage);

    // don't go any farther
    return false;
}


//
// P_AimLineAttack
//
fixed_t P_AimLineAttack(mobj_t* t1,angle_t angle,fixed_t distance)
{
    fixed_t x2;
    fixed_t y2;

    angle >>= ANGLETOFINESHIFT;
    _g->shootthing = t1;

    x2 = t1->x + (distance>>FRACBITS)*finecosine[angle];
    y2 = t1->y + (distance>>FRACBITS)*finesine[angle];
    _g->shootz = t1->z + (t1->height>>1) + 8*FRACUNIT;

    // can't shoot outside view angles

    _g->topslope = 100*FRACUNIT/160;
    _g->bottomslope = -100*FRACUNIT/160;

    _g->attackrange = distance;
    _g->linetarget = NULL;

    P_PathTraverse(t1->x,t1->y,x2,y2,PT_ADDLINES|PT_ADDTHINGS,PTR_AimTraverse);

    if (_g->linetarget)
        return _g->aimslope;

    return 0;
}


//
// P_LineAttack
// If damage == 0, it is just a test trace
// that will leave linetarget set.
//

void P_LineAttack
(mobj_t* t1,
 angle_t angle,
 fixed_t distance,
 fixed_t slope,
 int     damage)
{
    fixed_t x2;
    fixed_t y2;

    angle >>= ANGLETOFINESHIFT;
    _g->shootthing = t1;
    _g->la_damage = damage;
    x2 = t1->x + (distance>>FRACBITS)*finecosine[angle];
    y2 = t1->y + (distance>>FRACBITS)*finesine[angle];
    _g->shootz = t1->z + (t1->height>>1) + 8*FRACUNIT;
    _g->attackrange = distance;
    _g->aimslope = slope;

    P_PathTraverse(t1->x,t1->y,x2,y2,PT_ADDLINES|PT_ADDTHINGS,PTR_ShootTraverse);
}


//

// --- p_mobj.c hot functions ---
void P_XYMovement (mobj_t* mo)
{
    player_t *player;
    fixed_t xmove, ymove;

    if (!(mo->momx | mo->momy)) // Any momentum?
    {
        if (mo->flags & MF_SKULLFLY)
        {

            // the skull slammed into something

            mo->flags &= ~MF_SKULLFLY;
            mo->momz = 0;

            P_SetMobjState (mo, mobjinfo[mo->type].spawnstate);
        }
        return;
    }

    player = P_MobjIsPlayer(mo);

    if (mo->momx > MAXMOVE)
        mo->momx = MAXMOVE;
    else if (mo->momx < -MAXMOVE)
        mo->momx = -MAXMOVE;

    if (mo->momy > MAXMOVE)
        mo->momy = MAXMOVE;
    else if (mo->momy < -MAXMOVE)
        mo->momy = -MAXMOVE;

    xmove = mo->momx;
    ymove = mo->momy;

    do
    {
        fixed_t ptryx, ptryy;
        // killough 8/9/98: fix bug in original Doom source:
        // Large negative displacements were never considered.
        // This explains the tendency for Mancubus fireballs
        // to pass through walls.
        // CPhipps - compatibility optioned

        if (xmove > MAXMOVE/2 || ymove > MAXMOVE/2 || ((xmove < -MAXMOVE/2 || ymove < -MAXMOVE/2)))
        {
            ptryx = mo->x + xmove/2;
            ptryy = mo->y + ymove/2;
            xmove >>= 1;
            ymove >>= 1;
        }
        else
        {
            ptryx = mo->x + xmove;
            ptryy = mo->y + ymove;
            xmove = ymove = 0;
        }

        // killough 3/15/98: Allow objects to drop off

        if (!P_TryMove (mo, ptryx, ptryy, true))
        {
            // blocked move

            if (player)   // try to slide along it
                P_SlideMove (mo);
            else
            {
                if (mo->flags & MF_MISSILE)
                {
                    // explode a missile

                    if (_g->ceilingline)
                    {
                        const sector_t* ceilingBackSector = LN_BACKSECTOR(_g->ceilingline);

                        if(ceilingBackSector && ceilingBackSector->ceilingpic == _g->skyflatnum)
                        {
                            if (mo->z > ceilingBackSector->ceilingheight)
                            {
                                // Hack to prevent missiles exploding
                                // against the sky.
                                // Does not handle sky floors.

                                P_RemoveMobj (mo);
                                return;
                            }
                        }
                    }

                    P_ExplodeMissile (mo);
                }
                else // whatever else it is, it is now standing still in (x,y)
                {
                    mo->momx = mo->momy = 0;
                }
            }
        }
    } while (xmove || ymove);

    // slow down

    /* no friction for missiles or skulls ever, no friction when airborne */
    if (mo->flags & (MF_MISSILE | MF_SKULLFLY) || mo->z > mo->floorz)
        return;

    /* killough 8/11/98: add bouncers
   * killough 9/15/98: add objects falling off ledges
   * killough 11/98: only include bouncers hanging off ledges
   */
    if ((mo->flags & MF_CORPSE) &&
            (mo->momx > FRACUNIT/4 || mo->momx < -FRACUNIT/4 ||
             mo->momy > FRACUNIT/4 || mo->momy < -FRACUNIT/4) &&
            mo->floorz != mo->sector->floorheight)
        return;  // do not stop sliding if halfway off a step with some momentum

    // killough 11/98:
    // Stop voodoo dolls that have come to rest, despite any
    // moving corresponding player, except in old demos:

    if (mo->momx > -STOPSPEED && mo->momx < STOPSPEED &&
            mo->momy > -STOPSPEED && mo->momy < STOPSPEED &&
            (!player || !(player->cmd.forwardmove | player->cmd.sidemove) ||
             (player->mo != mo)))
    {
        // if in a walking frame, stop moving

        // killough 10/98:
        // Don't affect main player when voodoo dolls stop, except in old demos:

        //    if ( player&&(unsigned)((player->mo->state - states)- S_PLAY_RUN1) < 4)
        //      P_SetMobjState (player->mo, S_PLAY);
        if (player && (unsigned)(player->mo->state - states - S_PLAY_RUN1) < 4
                && (player->mo == mo))
            P_SetMobjState(player->mo, S_PLAY);

        mo->momx = mo->momy = 0;

        /* killough 10/98: kill any bobbing momentum too (except in voodoo dolls)
       * cph - DEMOSYNC - needs compatibility check?
       */
        if (player && player->mo == mo)
            player->momx = player->momy = 0;
    }
    else
    {
        /* phares 3/17/98
       *
       * Friction will have been adjusted by friction thinkers for
       * icy or muddy floors. Otherwise it was never touched and
       * remained set at ORIG_FRICTION
       *
       * killough 8/28/98: removed inefficient thinker algorithm,
       * instead using touching_sectorlist in P_GetFriction() to
       * determine friction (and thus only when it is needed).
       *
       * killough 10/98: changed to work with new bobbing method.
       * Reducing player momentum is no longer needed to reduce
       * bobbing, so ice works much better now.
       *
       * cph - DEMOSYNC - need old code for Boom demos?
       */



        fixed_t friction = ORIG_FRICTION;

        mo->momx = FixedMul(mo->momx, friction);
        mo->momy = FixedMul(mo->momy, friction);

        /* killough 10/98: Always decrease player bobbing by ORIG_FRICTION.
       * This prevents problems with bobbing on ice, where it was not being
       * reduced fast enough, leading to all sorts of kludges being developed.
       */


        if (player && player->mo == mo)     /* Not voodoo dolls */
        {
            player->momx = FixedMul(player->momx, ORIG_FRICTION);
            player->momy = FixedMul(player->momy, ORIG_FRICTION);
        }
    }
}


//
// P_ZMovement
//
// Attempt vertical movement.

void P_ZMovement (mobj_t* mo)
{

    // check for smooth step up

    if (P_MobjIsPlayer(mo) &&
            P_MobjIsPlayer(mo)->mo == mo &&  // killough 5/12/98: exclude voodoo dolls
            mo->z < mo->floorz)
    {
        P_MobjIsPlayer(mo)->viewheight -= mo->floorz-mo->z;
        P_MobjIsPlayer(mo)->deltaviewheight = (VIEWHEIGHT - P_MobjIsPlayer(mo)->viewheight)>>3;
    }

    // adjust altitude

    mo->z += mo->momz;

    if ((mo->flags & MF_FLOAT) && mo->target)

        // float down towards target if too close

        if (!((mo->flags ^ MF_FLOAT) & (MF_FLOAT | MF_SKULLFLY | MF_INFLOAT)) &&
                mo->target)     /* killough 11/98: simplify */
        {
            fixed_t delta;
            if (P_AproxDistance(mo->x - mo->target->x, mo->y - mo->target->y) <
                    D_abs(delta = mo->target->z + (mo->height>>1) - mo->z)*3)
                mo->z += delta < 0 ? -FLOATSPEED : FLOATSPEED;
        }

    // clip movement

    if (mo->z <= mo->floorz)
    {
        // hit the floor

        /* Note (id):
     *  somebody left this after the setting momz to 0,
     *  kinda useless there.
     * cph - This was the a bug in the linuxdoom-1.10 source which
     *  caused it not to sync Doom 2 v1.9 demos. Someone
     *  added the above comment and moved up the following code. So
     *  demos would desync in close lost soul fights.
     * cph - revised 2001/04/15 -
     * This was a bug in the Doom/Doom 2 source; the following code
     *  is meant to make charging lost souls bounce off of floors, but it
     *  was incorrectly placed after momz was set to 0.
     *  However, this bug was fixed in Doom95, Final/Ultimate Doom, and
     *  the v1.10 source release (which is one reason why it failed to sync
     *  some Doom2 v1.9 demos)
     * I've added a comp_soul compatibility option to make this behavior
     *  selectable for PrBoom v2.3+. For older demos, we do this here only
     *  if we're in a compatibility level above Doom 2 v1.9 (in which case we
     *  mimic the bug and do it further down instead)
     */

        if (mo->flags & MF_SKULLFLY)
            mo->momz = -mo->momz; // the skull slammed into something

        if (mo->momz < 0)
        {
            if (P_MobjIsPlayer(mo) && /* killough 5/12/98: exclude voodoo dolls */
                    P_MobjIsPlayer(mo)->mo == mo && mo->momz < -GRAVITY*8)
            {
                // Squat down.
                // Decrease viewheight for a moment
                // after hitting the ground (hard),
                // and utter appropriate sound.

                P_MobjIsPlayer(mo)->deltaviewheight = mo->momz>>3;
                if (mo->health > 0) /* cph - prevent "oof" when dead */
                    S_StartSound (mo, sfx_oof);
            }
            mo->momz = 0;
        }
        mo->z = mo->floorz;

        if ( (mo->flags & MF_MISSILE) && !(mo->flags & MF_NOCLIP) )
        {
            P_ExplodeMissile (mo);
            return;
        }
    }
    else // still above the floor                                     // phares
        if (!(mo->flags & MF_NOGRAVITY))
        {
            if (!mo->momz)
                mo->momz = -GRAVITY;
            mo->momz -= GRAVITY;
        }

    if (mo->z + mo->height > mo->ceilingz)
    {
        /* cph 2001/04/15 -
     * Lost souls were meant to bounce off of ceilings;
     *  new comp_soul compatibility option added
     */
        if (mo->flags & MF_SKULLFLY)
            mo->momz = -mo->momz; // the skull slammed into something

        // hit the ceiling

        if (mo->momz > 0)
            mo->momz = 0;

        mo->z = mo->ceilingz - mo->height;

        if ( (mo->flags & MF_MISSILE) && !(mo->flags & MF_NOCLIP) )
        {
            P_ExplodeMissile (mo);
            return;
        }
    }
}

//
// P_NightmareRespawn
//


// --- p_user.c hot functions ---
void P_Thrust(player_t* player,angle_t angle,fixed_t move)
{
    angle >>= ANGLETOFINESHIFT;
    player->mo->momx += FixedMul(move,finecosine[angle]);
    player->mo->momy += FixedMul(move,finesine[angle]);
}


/*
 * P_Bob
 * Same as P_Thrust, but only affects bobbing.
 *
 * killough 10/98: We apply thrust separately between the real physical player
 * and the part which affects bobbing. This way, bobbing only comes from player
 * motion, nothing external, avoiding many problems, e.g. bobbing should not
 * occur on conveyors, unless the player walks on one, and bobbing should be
 * reduced at a regular rate, even on ice (where the player coasts).
 */

static void P_Bob(player_t *player, angle_t angle, fixed_t move)
{
    player->momx += FixedMul(move,finecosine[angle >>= ANGLETOFINESHIFT]);
    player->momy += FixedMul(move,finesine[angle]);
}

//
// P_CalcHeight
// Calculate the walking / running height adjustment
//

void P_CalcHeight (player_t* player)
{
  int     angle;
  fixed_t bob;

  // Regular movement bobbing
  // (needs to be calculated for gun swing
  // even if not on ground)
  // OPTIMIZE: tablify angle
  // Note: a LUT allows for effects
  //  like a ramp with low health.


  /* killough 10/98: Make bobbing depend only on player-applied motion.
   *
   * Note: don't reduce bobbing here if on ice: if you reduce bobbing here,
   * it causes bobbing jerkiness when the player moves from ice to non-ice,
   * and vice-versa.
   */
  if (player->momx | player->momy)
  {
    player->bob = (FixedMul(player->momx,player->momx) +
          FixedMul(player->momy,player->momy))>>2;
    if (player->bob > MAXBOB)
      player->bob = MAXBOB;
  }
  else
    player->bob = 0;

  if (!_g->onground || player->cheats & CF_NOMOMENTUM)
    {
    player->viewz = player->mo->z + VIEWHEIGHT;

    if (player->viewz > player->mo->ceilingz-4*FRACUNIT)
      player->viewz = player->mo->ceilingz-4*FRACUNIT;

// The following line was in the Id source and appears      // phares 2/25/98
// to be a bug. player->viewz is checked in a similar
// manner at a different exit below.

//  player->viewz = player->mo->z + player->viewheight;
    return;
    }

  angle = (FINEANGLES/20*_g->leveltime)&FINEMASK;
  bob = FixedMul(player->bob/2,finesine[angle]);

  // move viewheight

  if (player->playerstate == PST_LIVE)
    {
    player->viewheight += player->deltaviewheight;

    if (player->viewheight > VIEWHEIGHT)
      {
      player->viewheight = VIEWHEIGHT;
      player->deltaviewheight = 0;
      }

    if (player->viewheight < VIEWHEIGHT/2)
      {
      player->viewheight = VIEWHEIGHT/2;
      if (player->deltaviewheight <= 0)
        player->deltaviewheight = 1;
      }

    if (player->deltaviewheight)
      {
      player->deltaviewheight += FRACUNIT/4;
      if (!player->deltaviewheight)
        player->deltaviewheight = 1;
      }
    }

  player->viewz = player->mo->z + player->viewheight + bob;

  if (player->viewz > player->mo->ceilingz-4*FRACUNIT)
    player->viewz = player->mo->ceilingz-4*FRACUNIT;
  }


//
// P_MovePlayer
//
// Adds momentum if the player is not in the air
//
// killough 10/98: simplified

static void P_MovePlayer (player_t* player)
{
  ticcmd_t *cmd = &player->cmd;
  mobj_t *mo = player->mo;

  mo->angle += cmd->angleturn << 16;
  _g->onground = mo->z <= mo->floorz;

  // killough 10/98:
  //
  // We must apply thrust to the player and bobbing separately, to avoid
  // anomalies. The thrust applied to bobbing is always the same strength on
  // ice, because the player still "works just as hard" to move, while the
  // thrust applied to the movement varies with 'movefactor'.

  //e6y
  if ((cmd->forwardmove | cmd->sidemove)) // killough 10/98
    {
      if (_g->onground) // killough 8/9/98
      {
        int movefactor = ORIG_FRICTION_FACTOR;

        if (cmd->forwardmove)
        {
          P_Bob(player,mo->angle,cmd->forwardmove*movefactor);
          P_Thrust(player,mo->angle,cmd->forwardmove*movefactor);
        }

        if (cmd->sidemove)
        {
          P_Bob(player,mo->angle-ANG90,cmd->sidemove*movefactor);
          P_Thrust(player,mo->angle-ANG90,cmd->sidemove*movefactor);
        }
      }
      if (mo->state == states+S_PLAY)
        P_SetMobjState(mo,S_PLAY_RUN1);
    }
}

#define ANG5 (ANG90/18)

//
// P_DeathThink
// Fall on your face when dying.
// Decrease POV height to floor height.
//

static void P_DeathThink (player_t* player)
  {
  angle_t angle;
  angle_t delta;

  P_MovePsprites (player);

  // fall to the ground

  if (player->viewheight > 6*FRACUNIT)
    player->viewheight -= FRACUNIT;

  if (player->viewheight < 6*FRACUNIT)
    player->viewheight = 6*FRACUNIT;

  player->deltaviewheight = 0;
  _g->onground = (player->mo->z <= player->mo->floorz);
  P_CalcHeight (player);

  if (player->attacker && player->attacker != player->mo)
    {
    angle = R_PointToAngle2 (player->mo->x,
                             player->mo->y,
                             player->attacker->x,
                             player->attacker->y);

    delta = angle - player->mo->angle;

    if (delta < ANG5 || delta > (unsigned)-ANG5)
      {
      // Looking at killer,
      //  so fade damage flash down.

      player->mo->angle = angle;

      if (player->damagecount)
        player->damagecount--;
      }
    else if (delta < ANG180)
      player->mo->angle += ANG5;
    else
      player->mo->angle -= ANG5;
    }
  else if (player->damagecount)
    player->damagecount--;

  if (player->cmd.buttons & BT_USE)
    player->playerstate = PST_REBORN;

  }


//
// P_PlayerThink
//

void P_PlayerThink (player_t* player)
  {
  ticcmd_t*    cmd;
  weapontype_t newweapon;

  // killough 2/8/98, 3/21/98:
  if (player->cheats & CF_NOCLIP)
    player->mo->flags |= MF_NOCLIP;
  else
    player->mo->flags &= ~MF_NOCLIP;

  // chain saw run forward

  cmd = &player->cmd;
  if (player->mo->flags & MF_JUSTATTACKED)
    {
    cmd->angleturn = 0;
    cmd->forwardmove = 0xc800/512;
    cmd->sidemove = 0;
    player->mo->flags &= ~MF_JUSTATTACKED;
    }

  if (player->playerstate == PST_DEAD)
    {
    P_DeathThink (player);
    return;
    }

  // Move around.
  // Reactiontime is used to prevent movement
  //  for a bit after a teleport.

  if (player->mo->reactiontime)
    player->mo->reactiontime--;
  else
    P_MovePlayer (player);

  P_CalcHeight (player); // Determines view height and bobbing

  // Determine if there's anything about the sector you're in that's
  // going to affect you, like painful floors.

  if (player->mo->sector->special)
    P_PlayerInSpecialSector (player);

  // Check for weapon change.

  if (cmd->buttons & BT_CHANGE)
    {
    // The actual changing of the weapon is done
    //  when the weapon psprite can do it
    //  (read: not in the middle of an attack).

    newweapon = (cmd->buttons & BT_WEAPONMASK)>>BT_WEAPONSHIFT;

    // killough 2/8/98, 3/22/98 -- end of weapon selection changes

    if (player->weaponowned[newweapon] && newweapon != player->readyweapon)

      // Do not go to plasma or BFG in shareware,
      //  even if cheated.

      if ((newweapon != wp_plasma && newweapon != wp_bfg)
          || (_g->gamemode != shareware) )
        player->pendingweapon = newweapon;
    }

  // check for use

  if (cmd->buttons & BT_USE)
    {
    if (!player->usedown)
      {
      P_UseLines (player);
      player->usedown = true;
      }
    }
  else
    player->usedown = false;

  // cycle psprites

  P_MovePsprites (player);

  // Counters, time dependent power ups.

  // Strength counts up to diminish fade.

  if (player->powers[pw_strength])
    player->powers[pw_strength]++;

  // killough 1/98: Make idbeholdx toggle:

  if (player->powers[pw_invulnerability] > 0) // killough
    player->powers[pw_invulnerability]--;

  if (player->powers[pw_invisibility] > 0)    // killough
    if (! --player->powers[pw_invisibility] )
      player->mo->flags &= ~MF_SHADOW;

  if (player->powers[pw_infrared] > 0)        // killough
    player->powers[pw_infrared]--;

  if (player->powers[pw_ironfeet] > 0)        // killough
    player->powers[pw_ironfeet]--;

  if (player->damagecount)
    player->damagecount--;

  if (player->bonuscount)
    player->bonuscount--;

  // Handling colormaps.
  // killough 3/20/98: reformat to terse C syntax

  player->fixedcolormap = player->powers[pw_invulnerability] > 4*32 ||
    player->powers[pw_invulnerability] & 8 ? INVERSECOLORMAP :
    player->powers[pw_infrared] > 4*32 || player->powers[pw_infrared] & 8;
  }
