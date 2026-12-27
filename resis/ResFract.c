/*
 * ResFract.c
 *
 * routines to convert a maximum horizontal rectangles database
 * into one fractured in the manner of Horowitz's '83 Transactions
 * on CAD paper.
 *
 */

#ifndef lint
static char rcsid[] __attribute__ ((unused)) = "$Header: /usr/cvsroot/magic-8.0/resis/ResFract.c,v 1.1.1.1 2008/02/03 20:43:50 tim Exp $";
#endif  /* not lint */

#include <stdio.h>

#include "utils/magic.h"
#include "utils/geometry.h"
#include "textio/txcommands.h"
#include "tiles/tile.h"
#include "utils/signals.h"
#include "utils/hash.h"
#include "database/database.h"
#include "database/databaseInt.h"
#include "utils/malloc.h"
#include "windows/windows.h"
#include "utils/main.h"

/* C99 compat */
#include "extract/extractInt.h"
#include "resis/resis.h"

extern Tile *ResSplitX();


Tile	*resSrTile;
Tile	*resTopTile;
Plane	*resFracPlane;
static bool resFracTies;	/* See ResFracture() */

/* Forward declarations */

extern void ResCheckConcavity();


/*
 * --------------------------------------------------------------------
 *
 * ResFracture --  Convert a maxiumum horizontal strips cell def into
 *	one where the split at each concave corner is in the direction
 *	with the least material of the same tiletype.  This is done
 *	using TiSplitX and TiJoinY.  Joins are only done on tiles with
 *	the same time; this implies that contacts should first be erased
 *	using ResDissolve contacts.
 *
 *	If "ties" is TRUE, then where the two possible splits at a concave
 *	corner have the same length, the vertical one is used if it ends at
 *	another concave corner and the horizontal one does not (see
 *	resSplitVertical()).  This keeps a vertical wire in one piece where
 *	wires of the same width branch from it.  If FALSE, a tie always
 *	leaves the horizontal split.
 *
 *	We can't use DBSrPaintArea because  the fracturing
 *	routines modify the database.  This is essentially the same routine
 *	except that has to be careful that it doesn't merge away the
 *	current tile in the search.
 *
 *
 * --------------------------------------------------------------------
 */

int
ResFracture(
    Plane *plane,
    Rect *rect,
    bool ties)
{
    Point start;
    Tile  *tpnew;
    TileType	tt;

    resFracPlane = plane;
    resFracTies = ties;

    start.p_x = rect->r_xbot;
    start.p_y = rect->r_ytop - 1;
    resSrTile = PlaneGetHint(plane);
    GOTOPOINT(resSrTile, &start);

    /* Each iteration visits another tile on the LHS of the search area */
    while (TOP(resSrTile) > rect->r_ybot)
    {
	/* Each iteration enumerates another tile */
enumerate:
	PlaneSetHint(plane, resSrTile);
	if (SigInterruptPending)
	    return (1);

	if (!IsSplit(resSrTile) && (tt = TiGetType(resSrTile)) != TT_SPACE)
	{
	    resTopTile = RT(resSrTile);
	    while (RIGHT(resTopTile) > LEFT(resSrTile))
	    {
	     	TileType ntt = TiGetType(resTopTile);

		if (IsSplit(resTopTile) || ntt != tt)
		{
		    resTopTile = BL(resTopTile);
		    continue;
		}
		/* ok, we may have found a concave corner */
		ResCheckConcavity(resSrTile, resTopTile, tt);
		if (resTopTile == NULL) break;
		if (BOTTOM(resTopTile) != TOP(resSrTile))
		{
		    resTopTile = RT(resSrTile);
		}
		else
		{
		    resTopTile = BL(resTopTile);
		}
	    }
	}

	tpnew = TR(resSrTile);
	if (LEFT(tpnew) < rect->r_xtop)
	{
	    while (BOTTOM(tpnew) >= rect->r_ytop) tpnew = LB(tpnew);
	    if (BOTTOM(tpnew) >= BOTTOM(resSrTile) || BOTTOM(resSrTile) <= rect->r_ybot)
	    {
		resSrTile = tpnew;
		goto enumerate;
	    }
	}

	/* Each iteration returns one tile further to the left */
	while (LEFT(resSrTile) > rect->r_xbot)
	{
	    if (BOTTOM(resSrTile) <= rect->r_ybot)
		return (0);
	    tpnew = LB(resSrTile);
	    resSrTile = BL(resSrTile);
	    if (BOTTOM(tpnew) >= BOTTOM(resSrTile) || BOTTOM(resSrTile) <= rect->r_ybot)
	    {
		resSrTile = tpnew;
		goto enumerate;
	    }
	}

	/* At left edge -- walk down to next tile along the left edge */
	for (resSrTile = LB(resSrTile); RIGHT(resSrTile) <= rect->r_xbot;
		    resSrTile = TR(resSrTile))
	    /* Nothing */;
    }
    return (0);
}

/*
 *-------------------------------------------------------------------------
 *
 * resEndsConcave -- Check whether a split ending at point (x, y), having
 *	arrived there in direction (dx, dy), ends at a concave corner of
 *	the material of type "tt";  that is, whether exactly one of the two
 *	quadrants beyond the end point has that type.
 *
 * Results: TRUE if the split ends at a concave corner, FALSE if not.
 *
 * Side Effects: none.
 *
 *-------------------------------------------------------------------------
 */

static bool
resEndsConcave(
    Tile *tile,		/* Any tile, to start the point search */
    TileType tt,
    int x, int y,
    int dx, int dy)
{
    Point pt;
    int i, count = 0;

    for (i = 0; i < 2; i++)
    {
	if (dx == 0)
	{
	    pt.p_x = x - i;
	    pt.p_y = (dy > 0) ? y : y - 1;
	}
	else
	{
	    pt.p_x = (dx > 0) ? x : x - 1;
	    pt.p_y = y - i;
	}
	GOTOPOINT(tile, &pt);
	if (!IsSplit(tile) && TiGetType(tile) == tt) count++;
    }
    return (count == 1);
}

/*
 *-------------------------------------------------------------------------
 *
 * resSplitVertical -- Decide whether to split the material vertically at
 *	the concave corner (xpos, ypos).  The horizontal split has length
 *	"xlen" and runs in direction "dx";  the vertical split has length
 *	"ylen" and runs in direction "dy".
 *
 * Results: TRUE if the vertical split should be made.
 *
 * Side Effects: none.
 *
 *-------------------------------------------------------------------------
 */

static bool
resSplitVertical(
    Tile *tile,
    TileType tt,
    int xpos, int ypos,
    int xlen, int ylen,
    int dx, int dy)
{
    if ((xlen != ylen) || !resFracTies) return (xlen > ylen);

    return resEndsConcave(tile, tt, xpos, ypos + dy * ylen, 0, dy) &&
		!resEndsConcave(tile, tt, xpos + dx * xlen, ypos, dx, 0);
}

/*
 *-------------------------------------------------------------------------
 *
 * ResCheckConcavity -- Called when two tiles of the same type are found.
 *	These tiles can form concave edges 4 different ways; check for
 *	each such case.  When one is found, call the resWalk routines to
 *	decide whether any tiles need to be split.
 *
 * Results: none.
 *
 * Side Effects: may change the plane on which it acts.  Can also modify
 *	the global variable resTopTile.
 *
 *-------------------------------------------------------------------------
 */

void
ResCheckConcavity(bot, top, tt)
    Tile	*bot, *top;
    TileType	tt;

{
    Tile    *tp;
    int	    xlen, ylen;

    /* corner #1:
     *	  XXXXXXX
     * YYYYYYY
     *        ^--here
     */

    if (RIGHT(top) > RIGHT(bot) && TiGetLeftType(TR(bot)) != tt)
    {
	int xpos = RIGHT(bot);
	int ypos = BOTTOM(top);
	xlen = xpos - resWalkleft(top, tt, xpos, ypos, NULL);
	ylen = resWalkup(top, tt, xpos, ypos, NULL) - ypos;
	if (resSplitVertical(top, tt, xpos, ypos, xlen, ylen, -1, 1))
	{
	    (void) resWalkup(top, tt, xpos, ypos, ResSplitX);
	}
    }
    if (resTopTile == NULL) return;

     /* corner #2:
      *          v--here
      *	  XXXXXXX
      *	      YYYYYYY
      */

    if (RIGHT(top) < RIGHT(bot))
    {
	for (tp = TR(top); BOTTOM(tp) > BOTTOM(top); tp = LB(tp));
	if (TiGetLeftType(tp) != tt)
	{
	    int	xpos = RIGHT(top);
	    int	ypos = BOTTOM(top);
	    xlen = xpos - resWalkleft(top, tt, xpos, ypos, NULL);
	    ylen = ypos - resWalkdown(bot, tt, xpos, ypos, NULL);
	    if (resSplitVertical(top, tt, xpos, ypos, xlen, ylen, -1, -1))
	    {
		(void) resWalkdown(bot, tt, xpos, ypos, ResSplitX);
	    }
	}
    }
    if (resTopTile == NULL) return;

     /* corner #3:
      *	  XXXXXXX
      *	       YYYYYYY
      *       ^--here
      */

    if (LEFT(top) < LEFT(bot))
    {
	for (tp = BL(bot); TOP(tp) < TOP(bot); tp = RT(tp));
	if (TiGetRightType(tp) != tt)
	{
	    int	xpos = LEFT(bot);
	    int	ypos = BOTTOM(top);
	    xlen = resWalkright(top, tt, xpos, ypos, NULL) - xpos;
	    ylen = resWalkup(top, tt, xpos, ypos, NULL) - ypos;
	    if (resSplitVertical(top, tt, xpos, ypos, xlen, ylen, 1, 1))
	    {
		(void) resWalkup(top, tt, xpos, ypos, ResSplitX);
	    }
	}
    }
    if (resTopTile == NULL) return;

     /* corner #4:
      *   v--here
      *	   XXXXXXX
      *	YYYYYYY
      */

    if (LEFT(top) > LEFT(bot) && TiGetRightType(BL(top)) != tt)
    {
	int	xpos = LEFT(top);
	int	ypos = BOTTOM(top);
	xlen = resWalkright(top, tt, xpos, ypos, NULL) - xpos;
	ylen = ypos - resWalkdown(bot, tt, xpos, ypos, NULL);
	if (resSplitVertical(top, tt, xpos, ypos, xlen, ylen, 1, -1))
	{
	    (void) resWalkdown(bot, tt, xpos, ypos, ResSplitX);
	}
    }
}

/*
 *-------------------------------------------------------------------------
 *
 * resWalk{up,down,left,right} -- move in the specified direction looking
 *	for tiles of a given type.
 *
 * Results: returns the coordinate that is the farthest point in the specified
 *	direction that one can walk and still be surrounded by material of
 *	a given type.
 *
 * Side Effects: if func is non-NULL, it is called on each tile intersected
 *	by the path.  (Note that if the path moves along the edge of a tile,
 *	func is not called.)
 *
 *-------------------------------------------------------------------------
 */

int
resWalkup(tile, tt, xpos, ypos, func)
    Tile	*tile;
    TileType	tt;
    int		xpos, ypos;
    Tile *	(*func)();

{
    Point	pt;
    Tile	*tp;

    pt.p_x = xpos;
    while (!IsSplit(tile) && TiGetType(tile) == tt)
    {
	if (xpos == LEFT(tile))
	{
	    /* walk up left edge */
	    for (tp = BL(tile); TOP(tp) <= ypos; tp = RT(tp));
	    for (; BOTTOM(tp) < TOP(tile); tp = RT(tp))
	    {
	       	if (IsSplit(tp) || TiGetType(tp) != tt) return(BOTTOM(tp));
	    }
	}
	else
	{
	    if (func) tile = (*func)(tile,xpos);
	}
        pt.p_y = TOP(tile);
        GOTOPOINT(tile, &pt);
    }
    return(BOTTOM(tile));
}

int
resWalkdown(tile, tt, xpos, ypos, func)
    Tile	*tile;
    TileType	tt;
    int		xpos, ypos;
    Tile *	(*func)();

{
    Point	pt;
    Tile	*tp;
    Tile	*endt;

    pt.p_x = xpos;
    while (!IsSplit(tile) && TiGetType(tile) == tt)
    {
	if (xpos == LEFT(tile))
	{
	    /* walk up left edge */
	    endt = NULL;
	    for (tp = BL(tile); BOTTOM(tp) < TOP(tile); tp = RT(tp))
	    {
	       	if (IsSplit(tp) || TiGetType(tp) != tt)
		{
		    if (BOTTOM(tp) < ypos) endt = tp;
		}
	    }
	    if (endt)
	    {
	       	return TOP(endt);
	    }
	}
	else
	{
	    if (func) tile = (*func)(tile, xpos);
	}
        pt.p_y = BOTTOM(tile) - 1;
        GOTOPOINT(tile, &pt);
    }
    return(TOP(tile));
}

int
resWalkright(tile, tt, xpos, ypos, func)
    Tile	*tile;
    TileType	tt;
    int		xpos, ypos;
    Tile *	(*func)();

{
    Point	pt;
    Tile	*tp;

    pt.p_y = ypos;
    while (!IsSplit(tile) && TiGetType(tile) == tt)
    {
	if (ypos == BOTTOM(tile))
	{
	    /* walk along bottom edge */
	    for (tp = LB(tile); LEFT(tp) < xpos; tp = TR(tp));
	    for (; LEFT(tp) < RIGHT(tile); tp = TR(tp))
	    {
	       	 if (IsSplit(tp) || TiGetType(tp) != tt) return(LEFT(tp));
	    }
	}
	else
	{
	    if (func) tile = (*func)(tile, ypos);
	}
        pt.p_x = RIGHT(tile);
        GOTOPOINT(tile, &pt);
    }
    return(LEFT(tile));
}

int
resWalkleft(tile, tt, xpos, ypos, func)
    Tile	*tile;
    TileType	tt;
    int		xpos, ypos;
    Tile *	(*func)();

{
    Point	pt;
    Tile	*tp;
    Tile	*endt;

    pt.p_y = ypos;
    while (!IsSplit(tile) && TiGetType(tile) == tt)
    {
	if (ypos == BOTTOM(tile))
	{
	    /* walk along bottom edge */
	    endt = NULL;
	    for (tp = LB(tile); LEFT(tp) < RIGHT(tile); tp = TR(tp))
	    {
	       	if (IsSplit(tp) || TiGetType(tp) != tt)
		{
		    if (LEFT(tp) < xpos) endt = tp;
		}
	    }
	    if (endt)
	    {
	       	return RIGHT(endt);
	    }
	}
	else
	{
	    if (func) tile = (*func)(tile, ypos);
	}
        pt.p_x = LEFT(tile) - 1;
        GOTOPOINT(tile, &pt);
    }
    return(RIGHT(tile));
}

/*
 *-------------------------------------------------------------------------
 *
 * ResSplitX -- calls TiSplitX, sets the tiletype,
 *		then tries to join tiles that share a common long edge.
 *
 * Results: returns new tile if tile was destroyed by a Join function.
 *
 * Side Effects: modifies the tile plane and the global variables
 *		 resSrTile and resTopTile.
 *
 *-------------------------------------------------------------------------
 */

Tile *
ResSplitX(tile, x)
    Tile    *tile;
    int	    x;

{
    Tile        *delayed = NULL; /* delayed free to extend lifetime */
    TileType	tt;
    Tile	*tp;
    Tile	*tp2;

    if (IsSplit(tile)) return tile;

    tt = TiGetType(tile);
    tp = TiSplitX(tile, x);
    TiSetBody(tp, tt);
    /* check to see if we can combine with the tiles above or below us */
    tp2 = RT(tile);
    if (!IsSplit(tp2) && TiGetType(tp2) == tt && LEFT(tp2) == LEFT(tile) && RIGHT(tp2) == RIGHT(tile))
    {
     	if (tp2 == resSrTile)
	{
	    if (resTopTile == tile) resTopTile = NULL;
	    TiJoinY1(&delayed, tp2, tile, resFracPlane);
	    tile = tp2;
	}
	else
	{
	    if (resTopTile == tp2) resTopTile = NULL;
	    TiJoinY1(&delayed, tile, tp2, resFracPlane);
	}
    }
    tp2 = LB(tile);
    if (!IsSplit(tp2) && TiGetType(tp2) == tt && LEFT(tp2) == LEFT(tile) && RIGHT(tp2) == RIGHT(tile))
    {
     	if (tp2 == resSrTile)
	{
	    if (resTopTile == tile) resTopTile = NULL;
	    TiJoinY1(&delayed, tp2, tile, resFracPlane);
	    tile = tp2;
	}
	else
	{
	    if (resTopTile == tp2) resTopTile = NULL;
	    TiJoinY1(&delayed, tile, tp2, resFracPlane);
	}
    }
    /* do the same checks with the newly created tile */
    tp2 = RT(tp);
    if (!IsSplit(tp2) && TiGetType(tp2) == tt && LEFT(tp2) == LEFT(tp) && RIGHT(tp2) == RIGHT(tp))
    {
	TiJoinY1(&delayed, tp2, tp, resFracPlane);
	tp = tp2;
    }
    tp2 = LB(tp);
    if (!IsSplit(tp2) && TiGetType(tp2) == tt && LEFT(tp2) == LEFT(tp) && RIGHT(tp2) == RIGHT(tp))
    {
	TiJoinY1(&delayed, tp2, tp, resFracPlane);
    }

    TiFreeIf(delayed);
    return tile;
}
