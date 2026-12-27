#ifndef lint
static char rcsid[] __attribute__ ((unused)) = "$Header: /usr/cvsroot/magic-8.0/resis/ResMain.c,v 1.4 2010/06/24 12:37:56 tim Exp $";
#endif  /* not lint */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#include "utils/magic.h"
#include "utils/geometry.h"
#include "utils/geofast.h"
#include "tiles/tile.h"
#include "utils/hash.h"
#include "database/database.h"
#include "utils/malloc.h"
#include "textio/textio.h"
#include "extract/extract.h"
#include "extract/extractInt.h"
#include "windows/windows.h"
#include "dbwind/dbwind.h"
#include "utils/tech.h"
#include "select/select.h"
#include "textio/txcommands.h"
#include "resis/resis.h"

CellUse 		*ResUse = NULL;		/* Our use and def */
CellDef 		*ResDef = NULL;
TileTypeBitMask 	ResConnectWithTerm[NT];	/* A mask that goes from  */
						/* SD's to devices.	  */
TileTypeBitMask 	ResCopyMask[NT];	/* Indicates which tiles  */
						/* are to be copied.      */
resResistor 		*ResResList = NULL;	/* Resistor list	  */
resNode     		*ResNodeList = NULL;	/* Processed Nodes 	  */
resDevice 		*ResDevList = NULL;	/* Devices		  */
ResContactPoint		*ResContactList = NULL;	/* Contacts		  */
resNode			*ResNodeQueue = NULL;	/* Pending nodes	  */
resNode			*ResNodeAtOrigin = NULL; /* node where R=0	  */
resNode			*resCurrentNode;
int			ResTileCount = 0;	/* Number of tiles rn_status */
extern ExtRegion 	*ResFirst();
extern Tile		*FindStartTile();
TileTypeBitMask		ResTermTypesBitMask;
TileTypeBitMask		ResSubTypesBitMask;

extern HashTable	ResNodeTable;

/*
 *--------------------------------------------------------------------------
 *
 * ResInitializeConn--
 *
 *  Sets up mask by terminal types of devices. This is
 *  exts_deviceSDtypes turned inside out.
 *
 *  Results: none
 *
 * Side Effects: Sets up ResConnectWithTerm.
 *
 *-------------------------------------------------------------------------
 */

void
ResInitializeConn()
{
    TileType dev, ttype;
    char *dev_name;
    int i;
    ExtDevice *devptr;

    for (dev = TT_TECHDEPBASE; dev < TT_MAXTYPES; dev++)
    {
	for (devptr = ExtCurStyle->exts_device[dev]; devptr; devptr = devptr->exts_next)
	{
	    if ((devptr != NULL) && ((dev_name = devptr->exts_deviceName) != NULL)
			&& (strcmp(dev_name, "None")))
	    {
		for (ttype = TT_TECHDEPBASE; ttype < TT_MAXTYPES; ttype++)
		{
		    for (i = 0; ; i++)
		    {
			if (TTMaskIsZero(&(devptr->exts_deviceSDTypes[i])))
			    break;
			if TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), ttype)
			    TTMaskSetType(&ResConnectWithTerm[ttype], dev);
		    }

		    if TTMaskHasType(&(devptr->exts_deviceSubstrateTypes), ttype)
			TTMaskSetType(&ResConnectWithTerm[ttype], dev);
		}
	    }
	}
	TTMaskSetMask(&ResConnectWithTerm[dev], &DBConnectTbl[dev]);
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 *  ResGetReCell --
 *
 * 	This procedure makes sure that ResUse, ResDef
 *	have been properly initialized to refer to a cell definition
 *	named "__RESIS__".
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	A new cell use and/or def are created if necessary.
 *
 * --------------------------------------------------------------------------
 */

void
ResGetReCell()
{
    if (ResUse != NULL) return;
    ResDef = DBCellLookDef("__RESIS__");
    if (ResDef == NULL)
    {
	ResDef = DBCellNewDef("__RESIS__");
	ASSERT (ResDef != (CellDef *) NULL, "ResGetReCell");
	DBCellSetAvail(ResDef);
	ResDef->cd_flags |= CDINTERNAL;
    }
    ResUse = DBCellNewUse(ResDef, (char *) NULL);
    DBSetTrans(ResUse, &GeoIdentityTransform);
    ResUse->cu_expandMask = CU_DESCEND_SPECIAL;
}

/*
 *--------------------------------------------------------------------------
 *
 *  ResDissolveContacts--
 *
 *  results:  none
 *
 *  Side Effects:  All contacts in the design are broken into their
 *    constituent layers.  There should be no contacts in ResDef after
 *    this procedure runs.
 *
 *
 *------------------------------------------------------------------------
 */
void
ResDissolveContacts(contacts)
    ResContactPoint *contacts;
{
    TileType t, conttype;
    Tile *tp;
    TileType residue[NP][NT];
    int pNum;

    bzero((char *)residue, NP * NT * sizeof(TileType));

    for (; contacts != (ResContactPoint *)NULL; contacts = contacts->cp_nextcontact)
    {
        conttype = contacts->cp_type;

#ifdef PARANOID
	if (conttype == TT_SPACE)
	    TxError("Error in Contact Dissolving for %s \n", ResCurrentNode);
#endif

	/* Fill in details of the residue types for each contact type.
	 * This is done only once per contact type.  This could be refined
	 * further by temporarily changing the paint table directly or
	 * creating a separate paint table which erases contact cuts and
	 * replaces them with the residues.
	 */

	if (residue[DBPlane(conttype)][conttype] == TT_SPACE)
	    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
		residue[pNum][conttype] = DBPlaneToResidue(conttype, pNum);

	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	{
	    if (DBTypeOnPlane(conttype, pNum))
	    {
		DBPaintPlane(ResUse->cu_def->cd_planes[pNum], &(contacts->cp_rect), 
			DBStdEraseTbl(conttype, pNum), (PaintUndoInfo *)NULL);
		DBPaintPlane(ResUse->cu_def->cd_planes[pNum], &(contacts->cp_rect), 
			DBStdPaintTbl(residue[pNum][conttype], pNum),
			(PaintUndoInfo *)NULL);
	    }
	}

#ifdef PARANOID
	tp = PlaneGetHint(ResDef->cd_planes[DBPlane(conttype)]);
	GOTOPOINT(tp, &(contacts->cp_rect.r_ll));
	if (TiGetTypeExact(tp) == conttype)
	    TxError("Error in Contact Preprocess Routines\n");
#endif
    }
}

/* Structure used by ResMakeDriverSinkPorts() to pass information to
 * ResAddPortFunc().  Contains a reference to a node, so that the
 * link between the tile and the node can be maintained, and the
 * driver or sink, which has the information about the position and
 * tile type of the connection.
 */

typedef struct driversinkdata {
    ResExtNode	*dsd_node;
    ResConnect  *dsd_connect;
} DriverSinkData;

/* Area searches must straddle a point/line port to visit material on
 * either side of a tile edge, including a diagonal.  Expand only the
 * search box; keep the actual port geometry and breakpoint unchanged.
 */
static void
resPortSearchRect(const Rect *port, Rect *search)
{
    *search = *port;
    if (search->r_xbot == search->r_xtop)
    {
	search->r_xbot--;
	search->r_xtop++;
    }
    if (search->r_ybot == search->r_ytop)
    {
	search->r_ybot--;
	search->r_ytop++;
    }
}

/*
 *---------------------------------------------------------------------------
 *
 *  ResMakeDriverSinkPorts --
 *
 *  Search through the list of node drivers and sinks (connections up
 *  and down in the hierarchy), and make sure this information is
 *  copied to the resInfo record of the tile(s) found at the connection.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Adds information to the resInfo clientData of tiles in def.
 *
 *----------------------------------------------------------------------------
 */

void
ResMakeDriverSinkPorts(def)
    CellDef *def;
{
    Plane	*plane;
    Rect	*rect;
    Rect	search;
    TileTypeBitMask mask;
    HashSearch  hs;
    HashEntry   *entry;
    ResExtNode  *node;
    ResConnect  *rdriver, *rsink;
    DriverSinkData dsd;
    int ResAddPortFunc();	/* Forward Declaration */

    HashStartSearch(&hs);
    while((entry = HashNext(&ResNodeTable, &hs)) != NULL)
    {
	node = (ResExtNode *)HashGetValue(entry);

	for (rdriver = node->drivepoints; rdriver; rdriver = rdriver->rc_next)
	{
	    if (rdriver->rc_type <= 0)
	    {
		TxError("Warning:  Label \"%s\" is unconnected.\n", node->name);
		continue;
	    }

	    rect = &(rdriver->rc_rect);

	    /* If label is on a contact, the contact has been dissolved. */
	    /* Assume that the uppermost residue is the port.  This may	 */
	    /* not necessarily be the case.  Could do a boundary scan on */
	    /* each residue plane to see which side of the contact is	 */
	    /* the internal connection in the def. . .			 */

	    if (DBIsContact(rdriver->rc_type))
	    {
		TileType type;

		DBFullResidueMask(rdriver->rc_type, &mask);
		for (type = DBNumUserLayers - 1; type >= TT_TECHDEPBASE; type--)
		    if (TTMaskHasType(&mask, type))
		    {
			plane = def->cd_planes[DBPlane(type)];
			break;
		    }
	    }
	    else
	    {
		TTMaskSetOnlyType(&mask, rdriver->rc_type);
		plane = def->cd_planes[DBPlane(rdriver->rc_type)];
	    }

	    dsd.dsd_connect = rdriver;
	    dsd.dsd_node = node;
	    resPortSearchRect(rect, &search);
	    (void) DBSrPaintArea((Tile *) NULL, plane, &search, &mask,
			ResAddPortFunc, (ClientData)&dsd);
	}

	/* Process sink points in the same way */

	for (rsink = node->sinkpoints; rsink; rsink = rsink->rc_next)
	{
	    if (rsink->rc_type <= 0)
	    {
		TxError("Warning:  Label \"%s\" is unconnected.\n", node->name);
		continue;
	    }

	    rect = &(rsink->rc_rect);

	    /* If label is on a contact, the contact has been dissolved. */
	    /* Assume that the uppermost residue is the port.  This may	 */
	    /* not necessarily be the case.  Could do a boundary scan on */
	    /* each residue plane to see which side of the contact is	 */
	    /* the internal connection in the def. . .			 */

	    if (DBIsContact(rsink->rc_type))
	    {
		TileType type;

		DBFullResidueMask(rsink->rc_type, &mask);
		for (type = DBNumUserLayers - 1; type >= TT_TECHDEPBASE; type--)
		    if (TTMaskHasType(&mask, type))
		    {
			plane = def->cd_planes[DBPlane(type)];
			break;
		    }
	    }
	    else
	    {
		TTMaskSetOnlyType(&mask, rsink->rc_type);
		plane = def->cd_planes[DBPlane(rsink->rc_type)];
	    }

	    dsd.dsd_connect = rsink;
	    dsd.dsd_node = node;
	    resPortSearchRect(rect, &search);
	    (void) DBSrPaintArea((Tile *) NULL, plane, &search, &mask,
			ResAddPortFunc, (ClientData)&dsd);
	}
    }
}

/*
 *----------------------------------------------------------------------------
 *
 * ResAddPortFunc --
 *
 *	Add a portList entry to the "resInfo" structure of the tile.  The
 *	portList entry keeps a record of the area of overlap or abutment
 *	of the port, as well as a pointer to the resNode.
 *
 * Results:
 *	Always returns 0;
 *
 * Side effects:
 *	Adds information to a tile's "resInfo" clientData.
 *
 *----------------------------------------------------------------------------
 */

int
ResAddPortFunc(tile, dinfo, dsd)
    Tile *tile;
    TileType dinfo;		/* (unused) */
    DriverSinkData *dsd;	/* Data for driver or sink */
{
    resPort *rp;
    resInfo *pX;
    Rect rect;
    ResConnect *connect;
    ResExtNode *node;

    if (TiGetClient(tile) == CLIENTDEFAULT)
	return 0;

    /* To simplify processing, if a split tile does not have TT_SPACE
     * on either side, then only the left side is processed.
     */
    if (IsSplit(tile))
	if (TiGetLeftType(tile) != TT_SPACE && TiGetRightType(tile) != TT_SPACE)
	    if (dinfo & TT_SIDE)
		return 0;

    node = dsd->dsd_node;
    connect = dsd->dsd_connect;

    TiToRect(tile, &rect);

    pX = (resInfo *)TiGetClient(tile);

    rp = (resPort *) mallocMagic((unsigned)(sizeof(resPort)));
    rp->rp_nextPort = pX->portList;
    rp->rp_bbox = connect->rc_rect;
    rp->rp_loc = connect->rc_rect.r_ll;
    rp->rp_connect = connect;
    rp->rp_nodename = node->name;
    pX->portList = rp;

    return 0;
}

/* Structure used by ResMakeLabelPorts() to pass information to
 * ResAddPortFunc().  Contains a reference to a node, so that the
 * link between the tile and the node can be maintained, and the
 * label, which has the information about the position and tile
 * type of the label.
 */

typedef struct reslabeldata {
    ResExtNode	*rld_node;
    Label	*rld_label;
    ResConnect  *rld_connect;
} ResLabelData;

/*
 *---------------------------------------------------------------------------
 *
 * ResMakeLabelPorts --
 *
 *  Search for labels that are part of a node, and add them to the
 *  portList linked list in the "resInfo" field of their respective tiles
 *  in ResUse.  This ensures (among other things) that pins of a top level
 *  cell will be retained and become the endpoint of a net.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Adds information to the resInfo clientData of tiles in def.
 *
 *----------------------------------------------------------------------------
 */

void
ResMakeLabelPorts(def, resisdata)
    CellDef 	*def;
    ResisData   *resisdata;
{
    Plane	*plane;
    TileTypeBitMask mask;
    HashEntry   *entry;
    ResExtNode  *node;
    ResConnect  *rdriver, *newsink;
    Label	*slab;
    Rect	search;
    ResLabelData rld;
    int ResAddLabelFunc();	/* Forward Declaration */

    for (slab = def->cd_labels; slab != NULL; slab = slab->lab_next)
    {
	/* Avoid any empty-string labels, or it will end up as	*/
	/* missing terminal on a device.			*/
	if (*(slab->lab_text) == '\0') continue;

	/* Only ports are connection points.  Other labels are annotations,
	 * and a net segment under one is named like any other subnode.
	 * Multiple ports with the same name are all valid connection
	 * points to the same node, and are merged during simplification.
	 */
	if (!(slab->lab_flags & PORT_DIR_MASK)) continue;

	entry = HashFind(&ResNodeTable, slab->lab_text);
	node = ResExtInitNode(entry);

	/* If there is an existing drivepoint at this location,	*/
	/* then ignore it.					*/

	for (rdriver = node->drivepoints; rdriver; rdriver = rdriver->rc_next)
	{
	    if (GEO_TOUCH(&slab->lab_rect, &rdriver->rc_rect))
		break;
	}
	if (rdriver != NULL) continue;

	/* Add a new sinkpoint to the node where the label is */
	newsink = (ResConnect *)mallocMagic(sizeof(ResConnect));
	newsink->rc_next = node->sinkpoints;
	node->sinkpoints = newsink;

	/* If the drive point is a label or port (not a device) and this
	 * label covers it, then the label's type is the drive point type.
	 * A label covering a driving device's location is not.
	 */
	if ((resisdata->rg_status & DRIVEONLY) &&
		GEO_ENCLOSE(resisdata->rg_devloc, &slab->lab_rect))
	    resisdata->rg_ttype = slab->lab_type;

        newsink->rc_rect = slab->lab_rect;
        newsink->rc_type = slab->lab_type;

	/* If label is on a contact, the contact has been dissolved.	*/
	/* Assume that the uppermost residue is the port.  This may	*/
	/* not necessarily be the case.  Could do a boundary scan on	*/
	/* each residue plane to see which side of the contact is	*/
	/* the internal connection in the def. . .			*/

	if (DBIsContact(slab->lab_type))
	{
	    TileType type;

	    DBFullResidueMask(slab->lab_type, &mask);
	    for (type = DBNumUserLayers - 1; type >= TT_TECHDEPBASE; type--)
		if (TTMaskHasType(&mask, type))
		{
		    plane = def->cd_planes[DBPlane(type)];
		    break;
		}
	}
	else
	{
		TTMaskSetOnlyType(&mask, slab->lab_type);
		plane = def->cd_planes[DBPlane(slab->lab_type)];
	}

	rld.rld_node = node;
	rld.rld_label = slab;
	rld.rld_connect = newsink;
	resPortSearchRect(&newsink->rc_rect, &search);
	(void) DBSrPaintArea((Tile *) NULL, plane, &search, &mask,
			ResAddLabelFunc, (ClientData)&rld);
    }
}

/*
 *----------------------------------------------------------------------------
 *
 * ResAddLabelFunc --
 *
 *	Add a portList entry to the "resInfo" structure of the tile.  The
 *	portList entry keeps a record of the area of overlap or abutment
 *	of the port, as well as a pointer to the resNode.
 *
 * Results:
 *	Always returns 0;
 *
 * Side effects:
 *	Adds information to a tile's "resInfo" clientData.
 *
 *----------------------------------------------------------------------------
 */

int
ResAddLabelFunc(tile, dinfo, rld)
    Tile *tile;
    TileType dinfo;		/* (unused) */
    ResLabelData *rld;		/* Label and node data */
{
    resPort *rp;
    resInfo *pX;
    Rect rect;
    Label *label;
    ResExtNode *node;
    ResConnect *connect;

    if (TiGetClient(tile) == CLIENTDEFAULT)
	return 0;

    /* To simplify processing, if a split tile does not have TT_SPACE
     * on either side, then only the left side is processed.
     */
    if (IsSplit(tile))
	if (TiGetLeftType(tile) != TT_SPACE && TiGetRightType(tile) != TT_SPACE)
	    if (dinfo & TT_SIDE)
		return 0;

    node = rld->rld_node;
    label = rld->rld_label;
    connect = rld->rld_connect;

    TiToRect(tile, &rect);

    pX = (resInfo *)TiGetClient(tile);

    rp = (resPort *) mallocMagic((unsigned)(sizeof(resPort)));
    rp->rp_nextPort = pX->portList;
    rp->rp_bbox = label->lab_rect;
    rp->rp_loc = label->lab_rect.r_ll;
    rp->rp_connect = connect;
    rp->rp_nodename = node->name;
    pX->portList = rp;

    return 0;
}

/*
 *---------------------------------------------------------------------------
 *
 *  ResFindNewContactTiles --
 *
 * Dissolving contacts eliminated the tiles that contacts->nextcontact
 * pointed to.  This procedure finds the tile now under center and sets
 * that tile's ti_client field to point to the contact.  The old value
 * of clientdata is set to nextTilecontact.
 *
 *  Results:  none
 *
 *  Side Effects:  modifies information in the contact records.
 *
 *----------------------------------------------------------------------------
 */

void
ResFindNewContactTiles(contacts)
    ResContactPoint *contacts;
{
    int pNum;
    Tile *tile;
    TileTypeBitMask mask;
    TileType lastType = TT_SPACE;

    for (; contacts != (ResContactPoint *) NULL; contacts = contacts->cp_nextcontact)
    {
	/* Avoid re-running the following code for the same contact type */
	if (contacts->cp_type != lastType)
	{
	    lastType = contacts->cp_type;
	    DBFullResidueMask(contacts->cp_type, &mask);

	    /* Watch for types that connect to the substrate plane or well;	*/
	    /* e.g., psubstratepdiff connects to nwell but not through a	*/
	    /* contact.								*/

	    if (ExtCurStyle->exts_globSubstratePlane != -1)
	    {
		TileTypeBitMask cMask;
		TTMaskAndMask3(&cMask, &DBConnectTbl[contacts->cp_type],
			&DBPlaneTypes[ExtCurStyle->exts_globSubstratePlane]);

		if (!TTMaskIsZero(&cMask))
		    TTMaskSetMask(&mask, &cMask);
	    }
	}
	
     	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	{
	    if (!DBTypeOnPlane(contacts->cp_type, pNum) &&
			(pNum != ExtCurStyle->exts_globSubstratePlane))
		continue;

	    tile = PlaneGetHint(ResDef->cd_planes[pNum]);
	    GOTOPOINT(tile, &(contacts->cp_center));
	    PlaneSetHint(ResDef->cd_planes[pNum], tile);
#ifdef PARANOID
	    if (tile == (Tile *) NULL)
	    {
		TxError("Error: setting contact tile to null\n");
	    }
#endif

	    if ((IsSplit(tile) && TTMaskHasType(&mask, TiGetRightType(tile)))
			|| TTMaskHasType(&mask, TiGetLeftType(tile)))
	    {
		resInfo *ri = (resInfo *)TiGetClientPTR(tile);
		cElement *ce;

		ce = (cElement *) mallocMagic((unsigned) (sizeof(cElement)));
		contacts->cp_tile[contacts->cp_currentcontact] = tile;
		ce->ce_thisc = contacts;
		ce->ce_nextc = ri->contactList;
		(contacts->cp_currentcontact) += 1;
		ri->contactList = ce;
	    }
	    else if (!IsSplit(tile))
	    {
		TileType ttype = TiGetTypeExact(tile);
		if (DBIsContact(ttype))
		{
		    /* Handle the exceptional case in which a contact
		     * type is its own residue.  This can be used for
		     * devices whose terminals are always a contact
		     * and for which a non-contact type cannot be drawn.
		     */
		    if (TTMaskIntersect(DBResidueMask(ttype), &mask))
		    {
			resInfo *ri = (resInfo *)TiGetClientPTR(tile);
			cElement *ce;

			ce = (cElement *) mallocMagic((unsigned) (sizeof(cElement)));
			contacts->cp_tile[contacts->cp_currentcontact] = tile;
			ce->ce_thisc = contacts;
			ce->ce_nextc = ri->contactList;
			(contacts->cp_currentcontact) += 1;
			ri->contactList = ce;
		    }
		}
	    }
	}
#ifdef PARANOID
	if (contacts->cp_currentcontact >= LAYERS_PER_CONTACT)
	{
	    TxError("Error: Not enough space allocated for contact nodes\n");
	}
#endif
    }
}

/*
 *--------------------------------------------------------------------------
 *
 * resProcessQueue --
 *
 * Process nodes in ResNodeQueue, calling ResEachTile on the tiles that
 * belong to each node.  When all the tiles corresponding to a node have
 * been processed, the node is moved to ResNodeList.
 *
 *  Results:  None.
 *
 *  Side Effects: Cleans extraneous linked lists from nodes.
 *
 *--------------------------------------------------------------------------
 */

void
resProcessQueue(
    HashTable	*devNodeTable)
{
    int 	tilenum, merged;
    resNode	*resptr2;
    jElement	*workingj;
    cElement	*workingc;

    while (ResNodeQueue != NULL)
    {
	/*
	 * "merged" keeps track of whether another node gets merged into
	 * the current one.  If it does, then the node must be processed
	 * because additional junctions or contacts were added
	 */

	resptr2 = ResNodeQueue;
	merged = FALSE;

	/* Process all junctions associated with node */

	for (workingj = resptr2->rn_je; workingj != NULL; workingj = workingj->je_nextj)
	{
	    ResJunction	*rj = workingj->je_thisj;
	    if (rj->rj_status == FALSE)
	    {
		for (tilenum = 0; tilenum < TILES_PER_JUNCTION; tilenum++)
		{
	      	    Tile *tile = rj->rj_Tile[tilenum];
		    resInfo *ri = (resInfo *)TiGetClientPTR(tile);

		    if ((ri->ri_status & RES_TILE_DONE) == 0)
		    {
			resCurrentNode = resptr2;
			merged |= ResEachTile(tile, devNodeTable);
		    }
		}
		rj->rj_status = TRUE;
	    }
	}

	/* Next, Process all contacts. */

	for (workingc = resptr2->rn_ce; workingc != NULL; workingc = workingc->ce_nextc)
	{
	    ResContactPoint *cp = workingc->ce_thisc;

	    if (cp->cp_status == FALSE)
	    {
		int newstatus = TRUE;
		for (tilenum = 0; tilenum < cp->cp_currentcontact; tilenum++)
		{
	      	    Tile *tile = cp->cp_tile[tilenum];
		    resInfo *ri = (resInfo *) TiGetClientPTR(tile);

		    if ((ri->ri_status & RES_TILE_DONE) == 0)
		    {
			if (cp->cp_cnode[tilenum] == resptr2)
			{
			    resCurrentNode = resptr2;
			    merged |= ResEachTile(tile, devNodeTable);
			}
			else
			{
			    newstatus = FALSE;
			}
		    }
		}
		cp->cp_status = newstatus;
	    }
	}

	/*
	 * If nothing new has been added via a merge, then the node is
	 * finished. It is removed from the pending queue, added to the
	 * done list, cleaned up, and passed to ResDoneWithNode
	 */

	if (merged == FALSE)
	{
	    ResRemoveFromQueue(resptr2, &ResNodeQueue);
	    resptr2->rn_more = ResNodeList;
	    resptr2->rn_less = NULL;
	    resptr2->rn_status &= ~RES_PENDING;
	    resptr2->rn_status |= RES_FINISHED | RES_MARKED;
	    if (ResNodeList != NULL)
	    {
		ResNodeList->rn_less = resptr2;
	    }
	    /* With a net in parts, each part has a node with zero	*/
	    /* resistance;  the origin is the one in the first part.	*/
	    if ((resptr2->rn_noderes == 0) && (ResNodeAtOrigin == NULL))
		ResNodeAtOrigin = resptr2;
	    ResNodeList = resptr2;
	    ResCleanNode(resptr2, FALSE, &ResNodeList, &ResNodeQueue);
	    ResDoneWithNode(resptr2);
	}
    }
}

/*
 *--------------------------------------------------------------------------
 *
 * resProcessParts --
 *
 * A net may be made of parts that are not connected together but have
 * the same name (see ResReadNode()).  After the part containing the
 * starting point has been processed, process each part that was not
 * reached, starting from the location given in its "node" record.
 * Each part gets a starting node of zero resistance.  If no node in
 * the part carries the name of the net (as a port does), then the
 * starting node is given the name of the net, so that the part is
 * joined to the rest of the net by name, as it is without R-C
 * extraction.
 *
 *  Results:  None.
 *
 *  Side Effects: Adds nodes and resistors to ResNodeList and ResResList.
 *
 *--------------------------------------------------------------------------
 */

void
resProcessParts(
    ResExtNode	*node,
    HashTable	*devNodeTable)
{
    ResNodePart	first, *part;
    resNode	*oldList, *rn, *startNode;
    Tile	*tile;
    TileType	ttype, dinfo;
    resInfo	*ri;
    int		pNum;
    bool	named;

    if (node->parts == NULL) return;

    /* The part at the node's own location may not contain the start
     * point, so treat it like the other parts.
     */
    first.rnp_loc = node->location;
    first.rnp_type = node->type;
    first.rnp_next = node->parts;

    for (part = &first; part != NULL; part = part->rnp_next)
    {
	/* The substrate is handled separately (and a bad type was	*/
	/* already reported when reading the .ext file).		*/
	if (part->rnp_type <= TT_SPACE) continue;

	/* Find a tile of the part at its location.  A contact type has
	 * been dissolved into its residues, so check all of its planes.
	 */
	tile = NULL;
	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	{
	    Plane *plane;

	    if (!PlaneMaskHasPlane(DBTypePlaneMaskTbl[part->rnp_type], pNum))
		continue;
	    plane = ResUse->cu_def->cd_planes[pNum];
	    tile = PlaneGetHint(plane);
	    GOTOPOINT(tile, &part->rnp_loc);
	    PlaneSetHint(plane, tile);
	    ttype = DBTypeAtPoint(tile, &part->rnp_loc, &dinfo);
	    if ((ttype != TT_SPACE) && (TiGetClient(tile) != CLIENTDEFAULT))
		break;
	    tile = NULL;
	}
	if (tile == NULL)
	{
	    TxError("Node %s:  Did not find the net layout at (%d %d).\n",
			node->name, part->rnp_loc.p_x, part->rnp_loc.p_y);
	    continue;
	}

	/* Part was already reached (it is connected after all) */
	ri = (resInfo *)TiGetClientPTR(tile);
	if (ri->ri_status & RES_TILE_DONE) continue;

	oldList = ResNodeList;
	resCurrentNode = NULL;
	ResStartTile(tile, part->rnp_loc.p_x, part->rnp_loc.p_y);
	(void) ResEachTile(tile, devNodeTable);
	resProcessQueue(devNodeTable);

	/* Find the starting node of this part, and check for a node with
	 * the net name.  Nodes of this part were added to the front of
	 * ResNodeList.
	 */
	startNode = NULL;
	named = FALSE;
	for (rn = ResNodeList; (rn != NULL) && (rn != oldList); rn = rn->rn_more)
	{
	    if ((rn->rn_noderes == 0) && (startNode == NULL))
		startNode = rn;
	    if ((rn->rn_name != NULL) && !strcmp(rn->rn_name, node->name))
		named = TRUE;
	}
	if (!named && (startNode != NULL) && (startNode->rn_name == NULL))
	    startNode->rn_name = node->name;
    }
}

/*
 *--------------------------------------------------------------------------
 *
 * ResProcessTiles --
 *
 * Starting from the origin, calls ResEachTile with processed tiles
 * belonging to nodes in ResNodeQueue (see resProcessQueue()).  Then
 * process any parts of the net not connected to the origin (see
 * resProcessParts()).
 *
 *  Results:  Return 1 if any error occurred, 0 otherwise.
 *
 *  Side Effects: Cleans extraneous linked lists from nodes.
 *
 *--------------------------------------------------------------------------
 */

int
ResProcessTiles(resisdata, origin, devNodeTable, node)
    ResisData	*resisdata;
    Point	*origin;
    HashTable	*devNodeTable;
    ResExtNode	*node;
{
    Tile 	*startTile;

    if (ResOptionsFlags & ResOpt_Signal)
    {
        startTile = FindStartTile(resisdata, origin);
        if (startTile == NULL)
	    return 1;
	resCurrentNode = NULL;
	ResStartTile(startTile, origin->p_x, origin->p_y);
	(void) ResEachTile(startTile, devNodeTable);
    }
#ifdef PARANOID
    else
    {
    	TxError("Unknown analysis type in ResProcessTiles\n");
    }
#endif

    resProcessQueue(devNodeTable);
    resProcessParts(node, devNodeTable);
    return(0);
}

/*
 *-------------------------------------------------------------------------
 *
 * ResCalcPerimOverlap ---
 *
 *  Given a device tile, compute simple perimeter and overlap of the device
 *  by the net under consideration.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	The ResDevTile structure is updated with the overlap and perimeter
 *	values.
 *
 *-------------------------------------------------------------------------
 */

void
ResCalcPerimOverlap(tile, dev)
    Tile	*tile;
    ResDevTile	*dev;
{
    Tile	    *tp;
    int		    t1;
    int		    overlap;
    TileTypeBitMask *omask;

    dev->perim = (TOP(tile) - BOTTOM(tile) - LEFT(tile) + RIGHT(tile)) << 1;
    overlap = 0;

    t1 = TiGetType(tile);
    omask = &(ExtCurStyle->exts_nodeConn[t1]);

    /* left */
    for (tp = BL(tile); BOTTOM(tp) < TOP(tile); tp = RT(tp))
    {
	if TTMaskHasType(omask, TiGetRightType(tp))
	    overlap += MIN(TOP(tile), TOP(tp)) - MAX(BOTTOM(tile), BOTTOM(tp));
    }

    /* right */
    for (tp = TR(tile); TOP(tp) > BOTTOM(tile); tp = LB(tp))
    {
	if TTMaskHasType(omask, TiGetLeftType(tp))
	    overlap += MIN(TOP(tile), TOP(tp)) - MAX(BOTTOM(tile), BOTTOM(tp));
    }

    /* top */
    for (tp = RT(tile); RIGHT(tp) > LEFT(tile); tp = BL(tp))
    {
	if TTMaskHasType(omask, TiGetBottomType(tp))
	    overlap += MIN(RIGHT(tile), RIGHT(tp)) - MAX(LEFT(tile), LEFT(tp));
    }

    /* bottom */
    for (tp = LB(tile); LEFT(tp) < RIGHT(tile); tp = TR(tp))
    {
	if TTMaskHasType(omask, TiGetTopType(tp))
	      overlap += MIN(RIGHT(tile), RIGHT(tp)) - MAX(LEFT(tile), LEFT(tp));
    }
    dev->overlap += overlap;
}
/*
 *-------------------------------------------------------------------------
 *
 * resMakeDevFunc --
 *
 *  Callback function from ResExtractNet.  For each device in a node's
 *  device list pulled from the .ext file, find the tile(s) corresponding
 *  to the device in the source tree, and fill out the complete device
 *  record (namely the full device area).
 *
 * Result:
 *	Return 1 to stop the search because the device has been found.
 *
 *-------------------------------------------------------------------------
 */

int
resMakeDevFunc(tile, dinfo, cx)
    Tile	*tile;
    TileType	dinfo;
    TreeContext *cx;
{
    ResDevTile	*thisDev = (ResDevTile *)cx->tc_filter->tf_arg;
    Rect	devArea;
    TileType	ttype;
 
    TiToRect(tile, &devArea);
    GeoTransRect(&cx->tc_scx->scx_trans, &devArea, &thisDev->area);

    /* 
     * NOTE:  The .ext file may record devices on a split tile when the lower
     * left corner is not the device.  Because the location is only one unit
     * square, the area of the device will not be searched.  Check for this
     * case and handle accordingly.
     */
    if (IsSplit(tile))
    {
	TileType lefttype, righttype;
	bool devleft, devright;

	lefttype = TiGetLeftType(tile);
	devleft = TTMaskHasType(&ExtCurStyle->exts_deviceMask, lefttype);
	if (!devleft)
	{
	    righttype = TiGetRightType(tile);
	    devright = TTMaskHasType(&ExtCurStyle->exts_deviceMask, righttype);
	    if (devright)
	    {
		int hheight, hwidth;

		/* Find the tile half width and half height.  If the width
		 * or height is not an even integer, round up.
		 */ 
		hheight = (TOP(tile) - BOTTOM(tile));
		hwidth = (RIGHT(tile) - LEFT(tile));
		if (hheight & 1) hheight++;
		if (hwidth & 1) hwidth++;
		hheight >>= 1;
		hwidth >>= 1;

		/* Use the type of the tile's right side */
		ttype = SplitRightType(tile);

		/* Move the device area into the actual device location */
		thisDev->area.r_ll.p_x += hwidth;
		if (TiGetTypeExact(tile) & TT_DIRECTION)
		    thisDev->area.r_ll.p_y += hheight;
		else
		    thisDev->area.r_ur.p_y -= hheight;
	    }
	    else
		ttype = ((dinfo & TT_SIDE)) ? righttype : lefttype;
	}
	else
	    ttype = ((dinfo & TT_SIDE)) ? righttype : lefttype;
    }
    else
	ttype = TiGetType(tile);

    /* If more than one tile type extracts to the same device, then */
    /* the device type may be different from what was recorded when */
    /* the .ext file was read.  Restricted to the plane of the	    */
    /* original type to avoid conflict with completely different    */
    /* devices (like transistors vs. MiM caps).			    */

    if (ttype != thisDev->type)
    {
	if (DBPlane(ttype) != DBPlane(thisDev->type))
	    return 0;	/* Completely different device? */

	thisDev->type = ttype;
    }

    return 1;
}

/*
 *-------------------------------------------------------------------------
 *
 * resExpandDevFunc --
 *
 *	Do a boundary search on the first tile found in the search context
 *	path belonging to a device, including all tiles that belong to the
 *	device.  For each compatible tile found, paint the device tile
 *	type into ResUse and calculate the overlap.
 *
 * Returns:
 *	1 to stop the search (only the first tile of a device needs to be
 *	found).
 *
 * Side effects:
 *	Paints into ResUse and recalculates values of thisDev.
 *-------------------------------------------------------------------------
 */

#define DEV_PROCESSED 1

#define IGNORE_LEFT	1
#define IGNORE_RIGHT	2
#define IGNORE_TOP	4
#define IGNORE_BOTTOM	8

int
resExpandDevFunc(tile, dinfo, cx)
    Tile	*tile;
    TileType	dinfo;		/* Split tile information (unused) */
    TreeContext *cx;
{
    ResDevTile	    *thisDev = (ResDevTile *)cx->tc_filter->tf_arg;
    static Stack    *devExtentsStack = NULL;
    static Stack    *devResetStack = NULL;
    TileTypeBitMask *rMask;
    Tile *tp, *tp2;
    TileType	ttype;
    int pNum;
    Rect area;

    pNum = DBPlane(thisDev->type);
    if (devExtentsStack == NULL)
	devExtentsStack = StackNew(8);
    if (devResetStack == NULL)
	devResetStack = StackNew(8);

    TiSetClientINT(tile, DEV_PROCESSED);
    STACKPUSH((ClientData)tile, devExtentsStack);

    while (!StackEmpty(devExtentsStack))
    {
	int sides = 0;
	TileType dinfo = (TileType)0;

	tp = (Tile *) STACKPOP(devExtentsStack);
	STACKPUSH((ClientData)tp, devResetStack);
	TiToRect(tp, &area);

	if (IsSplit(tp))
	{
	    TileType leftType;
	    bool isDevType;

	    dinfo = TiGetTypeExact(tp);

	    /* For split tiles, determine which side is the device.
	     * Since some devices (e.g., diodes, MiM caps) may have contact
	     * types that are part of the device, make sure to compare the
	     * residue mask of the type, not the type itself.
	     */

	    leftType = TiGetLeftType(tp);
	    if (DBIsContact(leftType))
		isDevType = (TTMaskHasType(DBResidueMask(leftType), thisDev->type)) ?
			TRUE : FALSE;
	    else
		isDevType = (leftType == thisDev->type) ? TRUE : FALSE;

	    if (!isDevType)
	    {
		dinfo |= TT_SIDE;	/* Look at tile right side */
		sides |= IGNORE_LEFT;
		if (SplitDirection(tp))
		    sides |= IGNORE_BOTTOM;
		else
		    sides |= IGNORE_TOP;
	    }
	    else	/* Look at tile left side */
	    {
		sides |= IGNORE_RIGHT;
		if (SplitDirection(tp))
		    sides |= IGNORE_TOP;
		else
		    sides |= IGNORE_BOTTOM;
	    }
	}

	/* Paint type thisDev->type into ResUse over area of tile "tp" */
	DBNMPaintPlane(ResUse->cu_def->cd_planes[pNum], dinfo,
		&area, DBStdPaintTbl(thisDev->type, pNum), (PaintUndoInfo *)NULL);

	/* Add terminal perimeter overlap to the device for this tile */
	ResCalcPerimOverlap(tp, thisDev);

	/* Search boundary of the device tile for more tiles belonging  */
	/* to the device.  If contacts are found, replace them with the */
	/* device type.							*/

	/* top */
	if (!(sides & IGNORE_TOP))
	    for (tp2 = RT(tp); RIGHT(tp2) > LEFT(tp); tp2 = BL(tp2))
	    {
		if (TiGetClientINT(tp2) == DEV_PROCESSED) continue;
		ttype = TiGetBottomType(tp2);
		if ((ttype == thisDev->type) || (DBIsContact(ttype)
			&& TTMaskHasType(DBResidueMask(ttype), thisDev->type)))
		{
		    TiSetClientINT(tp2, DEV_PROCESSED);
		    STACKPUSH((ClientData)tp2, devExtentsStack);
		}
	    }

	/* bottom */
	if (!(sides & IGNORE_BOTTOM))
	    for (tp2 = LB(tp); LEFT(tp2) < RIGHT(tp); tp2 = TR(tp2))
	    {
		if (TiGetClientINT(tp2) == DEV_PROCESSED) continue;
		ttype = TiGetTopType(tp2);
		if ((ttype == thisDev->type) || (DBIsContact(ttype)
			&& TTMaskHasType(DBResidueMask(ttype), thisDev->type)))
		{
		    TiSetClientINT(tp2, DEV_PROCESSED);
		    STACKPUSH((ClientData)tp2, devExtentsStack);
		}
	    }

	/* right */
	if (!(sides & IGNORE_RIGHT))
	    for (tp2 = TR(tp); TOP(tp2) > BOTTOM(tp); tp2 = LB(tp2))
	    {
		if (TiGetClientINT(tp2) == DEV_PROCESSED) continue;
		ttype = TiGetLeftType(tp2);
		if ((ttype == thisDev->type) || (DBIsContact(ttype)
			&& TTMaskHasType(DBResidueMask(ttype), thisDev->type)))
		{
		    TiSetClientINT(tp2, DEV_PROCESSED);
		    STACKPUSH((ClientData)tp2, devExtentsStack);
		}
	    }

	/* left */
	if (!(sides & IGNORE_LEFT))
	    for (tp2 = BL(tp); BOTTOM(tp2) < TOP(tp); tp2 = RT(tp2))
	    {
		if (TiGetClientINT(tp2) == DEV_PROCESSED) continue;
		ttype = TiGetRightType(tp2);
		if ((ttype == thisDev->type) || (DBIsContact(ttype)
			&& TTMaskHasType(DBResidueMask(ttype), thisDev->type)))
		{
		    TiSetClientINT(tp2, DEV_PROCESSED);
		    STACKPUSH((ClientData)tp2, devExtentsStack);
		}
	    }
    }

    /* Reset the device tile client records */
    while (!StackEmpty(devResetStack))
    {
	tp = (Tile *) STACKPOP(devResetStack);
	TiSetClient(tp, CLIENTDEFAULT);
    }

    /* Return 1 to stop the search;  we only need to run this from  */
    /* the first device tile.					    */

    return 1;
}

/*
 *-------------------------------------------------------------------------
 *
 * ResShaveContacts ---
 *
 *	Remove the top layer off of every contact in the design, leaving
 *	only the bottom layer.  This also resolves issues with stacked
 *	contacts by leaving clean contact areas where stacked types
 *	overlap.  Contacts are removed from the plane above the search
 *	plane, so the removal does not corrupt the current plane search.
 *
 * Results:
 *	Return 0 to keep the search going.
 *
 *-------------------------------------------------------------------------
 */

int
ResShaveContacts(tile, dinfo, def)
    Tile *tile;
    TileType dinfo;	/* (unused, see comment below) */
    CellDef *def;
{
    TileType ttype;
    TileTypeBitMask *rmask;
    Rect area;
    Plane *plane;
    int pNum;
    int pMask;

    /* To simplify processing, if a split tile does not have TT_SPACE
     * on either side, then only the left side is processed.
     */
    if (IsSplit(tile))
    {
	if (TiGetLeftType(tile) != TT_SPACE && TiGetRightType(tile) != TT_SPACE)
	    if (dinfo & TT_SIDE)
		return 0;

	ttype = (dinfo & TT_SIDE) ? TiGetRightType(tile) : TiGetLeftType(tile);
    }
    else
	ttype = TiGetTypeExact(tile);

    if (DBIsContact(ttype))
    {
	/* Remove the contact type from the plane above */
	TiToRect(tile, &area);
	pMask = DBTypePlaneMaskTbl[ttype];
	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	    if (PlaneMaskHasPlane(pMask, pNum))
		break;

	for (++pNum; pNum < DBNumPlanes; pNum++)
	    if (PlaneMaskHasPlane(pMask, pNum))
	    {
		plane = def->cd_planes[pNum];
		DBPaintPlane(plane, &area, DBStdEraseTbl(ttype, pNum),
			(PaintUndoInfo *)NULL);
	    }
    }

    return 0;
}

/*
 *-------------------------------------------------------------------------
 *
 * ResExtractNet-- extracts the resistance net at the specified
 *	rn_loc. If the resulting net is greater than the tolerance,
 *	simplify and return the resulting network.
 *
 * Results:  0 iff it worked.
 *
 * Side effects: Produces a resistance network for the node.
 *
 *-------------------------------------------------------------------------
 */

bool
ResExtractNet(node, resisdata, cellname)
    ResExtNode		*node;
    ResisData		*resisdata;
    char		*cellname;
{
    SearchContext 	scx;
    TileTypeBitMask	FirstTileMask;
    TileTypeBitMask	tMask;
    Point		startpoint;
    static int		first = 1;
    ResDevTile		*DevTiles, *thisDev;
    ResFixPoint		*fix;
    devPtr		*tptr;
    int			pNum;
    int			resMakeDevFunc();
    int			resExpandDevFunc();
    int			result;
    HashTable		DevNodeTable;
    HashSearch		hs;
    HashEntry		*he;
    ResNodePart		*part;

    /* Make sure all global network variables are reset */

    ResResList = NULL;
    ResNodeList = NULL;
    ResDevList = NULL;
    ResNodeQueue = NULL;
    ResContactList = NULL;
    ResNodeAtOrigin = NULL;

    /* Pass back network pointers */

    resisdata->rg_maxres = 0;
    resisdata->rg_tilecount = 0;

    /* Set up internal stuff if this is the first time through */

    if (first)
    {
    	ResInitializeConn();
        first = 0;
        ResGetReCell();
    }

    /* Initialize Cell */

    if (cellname)
    {
	CellDef *def = DBCellLookDef(cellname);
	if (def == (CellDef *)NULL)
	{
	    TxError("Error:  No such cell \"%s\"\n", cellname);
	    return TRUE;
	}
	scx.scx_use = DBCellNewUse(def, (char *)NULL);
	DBSetTrans (scx.scx_use, &GeoIdentityTransform);
	scx.scx_trans = GeoIdentityTransform;
    }
    else
    {
	MagWindow *w = ToolGetBoxWindow(&scx.scx_area, (int *)NULL);
	if (w == (MagWindow *)NULL)
	{
	    TxError("Sorry, the box must appear in one of the windows.\n");
	    return TRUE;
	}
	scx.scx_use = (CellUse *) w->w_surfaceID;
	scx.scx_trans = GeoIdentityTransform;
    }

    DBCellClearDef(ResUse->cu_def);

    /* Copy Paint */

    /* If the node location is INFINITY, then use the first drivepoint */

    if ((node->location.p_x == INFINITY) || (node->location.p_y == INFINITY))
    {
	ResConnect *rdriver = node->drivepoints;
	if (rdriver)
	{
	    scx.scx_area.r_ll.p_x = rdriver->rc_rect.r_xbot - 2;
	    scx.scx_area.r_ll.p_y = rdriver->rc_rect.r_ybot - 2;
	    scx.scx_area.r_ur.p_x = rdriver->rc_rect.r_xtop + 2;
	    scx.scx_area.r_ur.p_y = rdriver->rc_rect.r_ytop + 2;
	    startpoint.p_x = (rdriver->rc_rect.r_xtop + rdriver->rc_rect.r_xbot) / 2;
	    startpoint.p_y = (rdriver->rc_rect.r_ytop + rdriver->rc_rect.r_ybot) / 2;
	}
	else
	    TxError("Internal error:  Node location is set to infinity.\n");
    }
    else
    {
	scx.scx_area.r_ll.p_x = node->location.p_x - 2;
	scx.scx_area.r_ll.p_y = node->location.p_y - 2;
	scx.scx_area.r_ur.p_x = node->location.p_x + 2;
	scx.scx_area.r_ur.p_y = node->location.p_y + 2;
	startpoint = node->location;
    }

    /* Because node->type might come from a label with a sticky type
     * that does not correspond exactly to the layer underneath, include
     * all connecting types.  Only drawn connections are followed:  the
     * resistor network is built outward from the start point, so any
     * material connected only by a label name would never be reached.
     */
    if (node->type != TT_SPACE)
    {
	TTMaskZero(&FirstTileMask);
	TTMaskSetMask(&FirstTileMask, &DBConnectTbl[node->type]);

	DBTreeCopyConnectMode(&scx, &FirstTileMask, 0, ResCopyMask, &TiPlaneRect,
					SEL_DO_LABELS, ResUse, DB_CONN_PHYSICAL);
    }
    else if (node->drivepoints)
    {
	/* Use the first valid drivepoint */
	ResConnect *drivepoint = node->drivepoints;
	while (drivepoint && (drivepoint->rc_type == TT_SPACE))
	    drivepoint = drivepoint->rc_next;
	if (drivepoint)
	{
	    TTMaskZero(&FirstTileMask);
	    TTMaskSetMask(&FirstTileMask, &DBConnectTbl[drivepoint->rc_type]);

	    DBTreeCopyConnectMode(&scx, &FirstTileMask, 0, ResCopyMask, &TiPlaneRect,
					SEL_DO_LABELS, ResUse, DB_CONN_PHYSICAL);
	}
	else
	{
	    TxError("Node %s:  Did not find the net layout at any drivepoint.\n",
			node->name);
	    return TRUE;
	}
    }
    else
    {
	TxError("Node %s:  Did not find the net layout at node location (%d %d).\n",
		node->name, node->location.p_x, node->location.p_y);
	return TRUE;
    }

    /* Copy any other parts of the net that have the same name but are
     * not connected (see ResReadNode()).
     */
    for (part = node->parts; part != NULL; part = part->rnp_next)
    {
	if (part->rnp_type <= TT_SPACE) continue;

	scx.scx_area.r_ll.p_x = part->rnp_loc.p_x - 2;
	scx.scx_area.r_ll.p_y = part->rnp_loc.p_y - 2;
	scx.scx_area.r_ur.p_x = part->rnp_loc.p_x + 2;
	scx.scx_area.r_ur.p_y = part->rnp_loc.p_y + 2;
	TTMaskZero(&FirstTileMask);
	TTMaskSetMask(&FirstTileMask, &DBConnectTbl[part->rnp_type]);
	DBTreeCopyConnectMode(&scx, &FirstTileMask, 0, ResCopyMask, &TiPlaneRect,
				SEL_DO_LABELS, ResUse, DB_CONN_PHYSICAL);
    }

    TTMaskZero(&ResTermTypesBitMask);
    TTMaskZero(&ResSubTypesBitMask);

    /* Add devices to ResUse from list in node */
    DevTiles = NULL;
    for (tptr = node->devices; tptr; tptr = tptr->nextDev)
    {
	int i;
	ExtDevice *devptr;

	thisDev = (ResDevTile *)mallocMagic(sizeof(ResDevTile));
	thisDev->devptr = tptr->thisDev->rs_devptr;
	thisDev->type = tptr->thisDev->rs_ttype;
	thisDev->overlap = 0;
	scx.scx_area.r_ll.p_x = tptr->thisDev->location.p_x;
	scx.scx_area.r_ll.p_y = tptr->thisDev->location.p_y;
	scx.scx_area.r_xtop = scx.scx_area.r_xbot + 1;
	scx.scx_area.r_ytop = scx.scx_area.r_ybot + 1;
	result = DBTreeSrTiles(&scx, &DBAllButSpaceAndDRCBits, 0,
		    resMakeDevFunc, (ClientData)thisDev);
	if (result == 0)
	{
	    TxError("No device of type %s found at location %s, %s\n",
		    DBTypeLongNameTbl[thisDev->type],
		    DBWPrintValue(tptr->thisDev->location.p_x, (MagWindow*)NULL, TRUE),
		    DBWPrintValue(tptr->thisDev->location.p_y, (MagWindow*)NULL, FALSE));
	    freeMagic(thisDev);
	    continue;
	}
	else if (thisDev->type != tptr->thisDev->rs_ttype)
	{
	    /* The type changed.  Note that when reading the .ext file, only
	     * the device name is given.  If the device name maps to multiple
	     * entries, then it may point to the wrong type.  Regardless of
	     * the reason, rewrite the tptr->thisDev and local thisDev records
	     * to match the actual device at the location.
	     */
	    tptr->thisDev->rs_ttype = thisDev->type;
	    for (devptr = ExtCurStyle->exts_device[thisDev->type]; devptr;
				devptr = devptr->exts_next)
	    {
		if (!strcmp(devptr->exts_deviceName,
			tptr->thisDev->rs_devptr->exts_deviceName))
		{
		    tptr->thisDev->rs_devptr = devptr;
		    thisDev->devptr = devptr;
		    break;
		}
	    }
	}
	thisDev->nextDev = DevTiles;
	DevTiles = thisDev;

	/* Because resMakeDevFunc() may adjust the area to contain the
	 * device, copy thisDev->area back into scx.scx_area
	 */
	scx.scx_area = thisDev->area;

	/* Paint the entire device into ResUse */
	TTMaskSetOnlyType(&tMask, thisDev->type);
	DBTreeSrTiles(&scx, &tMask, 0, resExpandDevFunc, (ClientData)thisDev);

	/* If the device has terminal types in a different plane than	*/
	/* the device identifier type, then add the terminal types to	*/
	/* the mask ResTermTypesBitMask.				*/

	devptr = tptr->thisDev->rs_devptr;
	for (i = 0; !TTMaskIsZero(&devptr->exts_deviceSDTypes[i]); i++)
	    TTMaskSetMask(&ResTermTypesBitMask, &devptr->exts_deviceSDTypes[i]);

	/* Add the substrate types to the mask ResSubTypesBitMask	    */
	TTMaskSetMask(&ResSubTypesBitMask, &devptr->exts_deviceSubstrateTypes);

	/* TT_SPACE should be removed from ResSubTypesBitMask */
	TTMaskClearType(&ResSubTypesBitMask, TT_SPACE);
    }
    DBReComputeBbox(ResUse->cu_def);

    /* To avoid issues with overlapping stacked contact types and	*/
    /* double-counting contacts on multiple planes, erase the top	*/
    /* contact layers of all contacts.  ExtFindRegions() will still	*/
    /* find the connectivity above but will only process one tile per	*/
    /* contact.	  This temporarily creates an improper database, but	*/
    /* the contacts are all immediately erased by ResDissolveContacts().*/

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	Plane *plane = ResUse->cu_def->cd_planes[pNum];
	DBSrPaintArea(PlaneGetHint(plane), plane, &(ResUse->cu_def->cd_bbox),
		&DBAllButSpaceAndDRCBits, ResShaveContacts,
		(ClientData)ResUse->cu_def);
    }

    /* Find all contacts in design and note their position */

    /* NOTE:  ExtFindRegions() will call ResFirst or ResEach for BOTH	*/
    /* planes of a contact.  Rather than attempting to limit the	*/
    /* search, ResDoContacts() will just double the resistance per via	*/
    /* so that the final value is correct.				*/

    ResContactList = (ResContactPoint *)ExtFindRegions(ResUse->cu_def,
				     &(ResUse->cu_def->cd_bbox),
				     &DBAllButSpaceAndDRCBits,
				     ResConnectWithTerm, ResFirst, ResEach);
    ExtResetTiles(ResUse->cu_def, CLIENTDEFAULT);

    /*
     * dissolve the contacts and find which tiles now cover the point
     * where the tile used to be.
     */

    ResDissolveContacts(ResContactList);

    /* Fracture the plane to change maximum horizontal stripes to a
     * format better suited to tracking the path of current through
     * the wiring.
     */

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
    	Plane	*plane = ResUse->cu_def->cd_planes[pNum];
	Rect	*rect  = &ResUse->cu_def->cd_bbox;
	ResFracture(plane, rect, FALSE);
    }

    /* Add "resInfo" fields to device tiles. */
    for (thisDev = DevTiles; thisDev; thisDev = thisDev->nextDev)
	ResAddDevPlumbing(thisDev, &ResDevList);

    /* Add "resInfo" fields to any untouched tiles. */
    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	DBSrPaintClient((Tile *)NULL, 
		ResUse->cu_def->cd_planes[pNum],
		&TiPlaneRect, &DBAllButSpaceAndDRCBits,
		(ClientData)CLIENTDEFAULT, ResAddPlumbing,
		(ClientData)NULL);

    /* If this is a top-level cell, then determine where connections
     * are made into the cell from ports.  Otherwise, determine points
     * of entry by looking at how all parent cells connect to this
     * cell.
     */

    ResMakeDriverSinkPorts(ResUse->cu_def);
    ResMakeLabelPorts(ResUse->cu_def, resisdata);

    /* Finish preprocessing. */

    ResFindNewContactTiles(ResContactList);

    HashInit(&DevNodeTable, HT_DEFAULTSIZE, HT_WORDKEYS);
    ResPreProcessDevices(DevTiles, ResDevList, ResUse->cu_def, &DevNodeTable);

    /* do extraction */
    result = ResProcessTiles(resisdata, &startpoint, &DevNodeTable, node);

    /* Free remaining table entries (if any) */
    HashStartSearch(&hs);
    while ((he = HashNext(&DevNodeTable, &hs)) != NULL)
    {
	resDevTerm *resdevList, *resdevNext;

	resdevList = (resDevTerm *)HashGetValue(he);
	if (resdevList)
	{
	    /* Diagnostic */
	    Tile *tp;
	    tp = (Tile *)he->h_key.h_ptr;
	    TxError("Error:  %s tile at (%d %d) not visited!\n",
			(resdevList->rdt_term < 0) ? "Substrate" : "Terminal",
			tp->ti_ll.p_x, tp->ti_ll.p_y);

	    while (resdevList)
	    {
		resdevNext = resdevList->rdt_next;
		freeMagic((char *)resdevList);
		resdevList = resdevNext;
	    }
	}
    }
    HashKill(&DevNodeTable);
    
    if (result != 0) return TRUE;
    return FALSE;
}


/*
 *-------------------------------------------------------------------------
 *
 * ResCleanUpEverything--After each net is extracted by ResExtractNet,
 *	the resulting memory must be freed up, and varius trash swept under
 *	the carpet in preparation for the next extraction.
 *
 * Results: none
 *
 * Side Effects: Frees up memory formerly occupied by network elements.
 *
 *-------------------------------------------------------------------------
 */

void
ResCleanUpEverything()
{

    int		    pNum;
    resResistor	    *oldRes;
    resDevice	    *oldDev;
    ResContactPoint *oldCon;

    /* Check integrity of internal database. Free up lists. */

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
    	(void) DBSrPaintClient((Tile *)NULL, ResUse->cu_def->cd_planes[pNum],
	 		&(ResUse->cu_def->cd_bbox), &DBAllButSpaceAndDRCBits,
			(ClientData)CLIENTDEFAULT, ResRemovePlumbing,
			(ClientData)NULL);
    }

    while (ResNodeList != NULL)
    {
	ResCleanNode(ResNodeList, TRUE, &ResNodeList, &ResNodeQueue);
    }
    while (ResAliasList != NULL)
    {
	resAlias *oldAlias = ResAliasList;
	ResAliasList = oldAlias->ra_next;
	freeMagic((char *)oldAlias);
    }
    while (ResContactList != NULL)
    {
    	 oldCon = ResContactList;
	 ResContactList = oldCon->cp_nextcontact;
	 freeMagic((char *)oldCon);
    }
    while (ResResList != NULL)
    {
    	 oldRes = ResResList;
	 ResResList = ResResList->rr_nextResistor;
	 freeMagic((char *)oldRes);
    }
    while (ResDevList != NULL)
    {
    	 oldDev = ResDevList;
	 ResDevList = ResDevList->rd_nextDev;
	 if ((oldDev->rd_status & RES_DEV_SAVE) == 0)
	 {
	      freeMagic((char *)oldDev->rd_terminals);
	      freeMagic((char *)oldDev);
	 }
    }
    DBCellClearDef(ResUse->cu_def);
}

/*
 *-------------------------------------------------------------------------
 *
 * ResGetTileFunc --
 *
 *	Callback function used by FindStartTile() when searching for
 *	terminal connections of a device that may be on planes other
 *	than the plane of the device identifier type.  Ignore space
 *	tiles.  Otherwise, for any tile found, record the tile in
 *	the client data record and return 1 to stop the search.
 *
 * Results:
 *	Return 0 if tile is a space tile, to keep the search going.
 *	Return 1 otherwise to stop the search immediately because
 *	a valid start tile has been found.
 *
 *-------------------------------------------------------------------------
 */

int
ResGetTileFunc(tile, dinfo, tpptr)
    Tile *tile;
    TileType dinfo;		/* (unused) */
    Tile **tpptr;
{
    /* To simplify processing, if a split tile does not have TT_SPACE
     * on either side, then only the left side is processed.
     */
    TileType ttype;
    if (IsSplit(tile))
    {
	if (TiGetLeftType(tile) != TT_SPACE && TiGetRightType(tile) != TT_SPACE)
	    if (dinfo & TT_SIDE)
		return 0;

	ttype = (dinfo & TT_SIDE) ? TiGetRightType(tile) : TiGetLeftType(tile);
    }
    else
	ttype = TiGetTypeExact(tile);

    if (ttype != TT_SPACE)
    {
	*tpptr = tile;
	return 1;
    }
    return 0;
}

/*
 *-------------------------------------------------------------------------
 *
 * FindStartTile-- To start the extraction, we need to find the first driver.
 *	The .ext file gives us the location of a point in or near (within 1
 *	unit) of the device. FindStartTile looks for the device, then
 *	for an adjoining terminal of the device on the net, and returns
 *	the terminal's tile.
 *
 * Results: returns the terminal tile, if it exists.  Otherwise, return
 *	NULL.
 *
 * Side Effects:
 *	None.
 *
 *-------------------------------------------------------------------------
 */

Tile *
FindStartTile(resisdata, SourcePoint)
    ResisData		*resisdata;
    Point		*SourcePoint;
{
    Point	workingPoint;
    Tile	*tile, *tp;
    int		pnum, t1, t2, i;
    ExtDevice   *devptr;
    Rect	r;
    bool	complex;
    static Stack *devStack = NULL;

    /* If the drive point is on a contact, check for the contact residues   */
    /* first, then the contact type itself.				    */

    if (DBIsContact(resisdata->rg_ttype))
    {
	TileTypeBitMask *rmask = DBResidueMask(resisdata->rg_ttype);
	TileType savtype = resisdata->rg_ttype;
	TileType rtype;

	for (rtype = TT_TECHDEPBASE; rtype < DBNumUserLayers; rtype++)
	    if (TTMaskHasType(rmask, rtype) && (rtype != savtype))
	    {
		resisdata->rg_ttype = rtype;
		if ((tile = FindStartTile(resisdata, SourcePoint)) != NULL)
		{
		    resisdata->rg_ttype = savtype;
		    return tile;
		}
	    }
	resisdata->rg_ttype = savtype;
    }

    workingPoint.p_x = resisdata->rg_devloc->p_x;
    workingPoint.p_y = resisdata->rg_devloc->p_y;

    pnum = DBPlane(resisdata->rg_ttype);

    /* for drivepoints, we don't have to find a device */
    if (resisdata->rg_status & DRIVEONLY)
    {
	TileType dinfo;

	tile = PlaneGetHint(ResUse->cu_def->cd_planes[pnum]);
	GOTOPOINT(tile, &workingPoint);
	PlaneSetHint(ResUse->cu_def->cd_planes[pnum], tile);
	SourcePoint->p_x = workingPoint.p_x;
	SourcePoint->p_y = workingPoint.p_y;

	if (DBTypeAtPoint(tile, &workingPoint, &dinfo) == resisdata->rg_ttype)
	    return tile;
	else
	{
	    /* On the other hand, drivepoints derived from subcircuit	*/
	    /* boundaries lie on tile boundaries, and GOTOPOINT() will	*/
	    /* pick the tile on the wrong side for TOP and RIGHT	*/
	    /* segment coincidences.					*/

	    if (workingPoint.p_x == LEFT(tile))
	    {
		for (tp = BL(tile); BOTTOM(tp) < TOP(tile); tp = RT(tp))
		    if (TiGetRightType(tp) == resisdata->rg_ttype)
			return(tp);
	    }
	    else if (workingPoint.p_y == BOTTOM(tile))
	    {
		for (tp = LB(tile); LEFT(tp) < RIGHT(tile); tp = TR(tp))
		    if (TiGetTopType(tp) == resisdata->rg_ttype)
			return(tp);
	    }
	}
	TxError("Couldn't find wire at %s %s\n",
		DBWPrintValue(resisdata->rg_devloc->p_x, (MagWindow *)NULL, TRUE),
		DBWPrintValue(resisdata->rg_devloc->p_y, (MagWindow *)NULL, FALSE));
	return NULL;
    }

    tile = PlaneGetHint(ResUse->cu_def->cd_planes[pnum]);
    GOTOPOINT(tile, &workingPoint);
    PlaneSetHint(ResUse->cu_def->cd_planes[pnum], tile);

    if (IsSplit(tile))
    {
        if (TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetLeftType(tile)) != 0)
	    t1 = TiGetLeftType(tile);
        else if (TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetRightType(tile)) != 0)
	    t1 = TiGetRightType(tile);
	else
	{
	    TxError("Couldn't find device at %s %s\n",
			DBWPrintValue(resisdata->rg_devloc->p_x, (MagWindow *)NULL, TRUE),
			DBWPrintValue(resisdata->rg_devloc->p_y, (MagWindow *)NULL, FALSE));
	    return(NULL);
	}
    }
    else if (TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetType(tile)) == 0)
    {
	TxError("Couldn't find device at %s %s\n",
		DBWPrintValue(resisdata->rg_devloc->p_x, (MagWindow *)NULL, TRUE),
		DBWPrintValue(resisdata->rg_devloc->p_y, (MagWindow *)NULL, FALSE));
	return(NULL);
    }
    else
	t1 = TiGetType(tile);

    /* NOTE: There must be a way to pass the device type from a device
     * record's rs_devptr instead of groping around for it.
     */

    for (devptr = ExtCurStyle->exts_device[t1]; devptr; devptr = devptr->exts_next)
    {
	for (i = 0; i < devptr->exts_deviceSDCount; i++)
	{
	    complex = FALSE;	/* Assume device is a single tile */

	    /* left */
	    for (tp = BL(tile); BOTTOM(tp) < TOP(tile); tp = RT(tp))
	    {
		t2 = TiGetRightType(tp);
		if ((t2 != TT_SPACE) &&
			TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
		{
		    SourcePoint->p_x = LEFT(tile);
		    SourcePoint->p_y = (MIN(TOP(tile), TOP(tp)) +
		   			MAX(BOTTOM(tile), BOTTOM(tp))) >> 1;
		    return(tp);
		}
		else
		{
		    const ClientData ticlient = TiGetClient(tp);
		    const resInfo *rinfo = (resInfo *)CD2PTR(ticlient);

		    if (ticlient != CLIENTDEFAULT && rinfo->ri_status & RES_TILE_DEV)
			complex = TRUE;
		}
	    }

	    /* right */
	    for (tp = TR(tile); TOP(tp) > BOTTOM(tile); tp = LB(tp))
	    {
		t2 = TiGetLeftType(tp);
		if ((t2 != TT_SPACE) &&
			TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
		{
		    SourcePoint->p_x = RIGHT(tile);
		    SourcePoint->p_y = (MIN(TOP(tile), TOP(tp))+
		   			MAX(BOTTOM(tile), BOTTOM(tp))) >> 1;
		    return(tp);
		}
		else
		{
		    const ClientData ticlient = TiGetClient(tp);
		    const resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
		    if (ticlient != CLIENTDEFAULT && rinfo->ri_status & RES_TILE_DEV)
			complex = TRUE;
		}
	    }

	    /* top */
	    for (tp = RT(tile); RIGHT(tp) > LEFT(tile); tp = BL(tp))
	    {
		t2 = TiGetBottomType(tp);
		if ((t2 != TT_SPACE) &&
			TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
		{
		    SourcePoint->p_y = TOP(tile);
		    SourcePoint->p_x = (MIN(RIGHT(tile), RIGHT(tp)) +
		   			MAX(LEFT(tile), LEFT(tp))) >> 1;
		    return(tp);
		}
		else
		{
		    const ClientData ticlient = TiGetClient(tp);
		    const resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
		    if (ticlient != CLIENTDEFAULT && rinfo->ri_status & RES_TILE_DEV)
			complex = TRUE;
		}
	    }

	    /* bottom */
	    for (tp = LB(tile); LEFT(tp) < RIGHT(tile); tp = TR(tp))
	    {
		t2 = TiGetTopType(tp);
		if ((t2 != TT_SPACE) &&
			TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
		{
		    SourcePoint->p_y = BOTTOM(tile);
		    SourcePoint->p_x = (MIN(RIGHT(tile), RIGHT(tp)) +
		   			MAX(LEFT(tile), LEFT(tp))) >> 1;
		    return(tp);
		}
		else
		{
		    const ClientData ticlient = TiGetClient(tp);
		    const resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
		    if (ticlient != CLIENTDEFAULT && rinfo->ri_status & RES_TILE_DEV)
			complex = TRUE;
		}
	    }

	    if (complex == TRUE)
	    {
		/* Didn't find a terminal but device has multiple	*/
		/* tiles, so make a secondary search looking at all	*/
		/* tiles of the device.					*/

		if (devStack == NULL) devStack = StackNew(8);

		((resInfo *)TiGetClientPTR(tile))->ri_status |= RES_TILE_PUSHED;
       		STACKPUSH((ClientData)tile, devStack);
		while (!StackEmpty(devStack))
		{
       		    tile = (Tile *)STACKPOP(devStack);

		    /* left */
		    for (tp = BL(tile); BOTTOM(tp) < TOP(tile); tp = RT(tp))
		    {
			t2 = TiGetRightType(tp);
			if ((t2 != TT_SPACE) &&
				TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
			{
			    SourcePoint->p_x = LEFT(tile);
			    SourcePoint->p_y = (MIN(TOP(tile), TOP(tp)) +
		   			MAX(BOTTOM(tile), BOTTOM(tp))) >> 1;
			    while (!StackEmpty(devStack))
			    {
				STACKPOP(devStack);
			    }
			    return(tp);
			}
			else
			{
			    const ClientData ticlient = TiGetClient(tp);
			    if (ticlient != CLIENTDEFAULT)
			    {
				resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
				if (rinfo->ri_status & RES_TILE_DEV)
				{
				    if (!(rinfo->ri_status & RES_TILE_PUSHED))
				    {
				        rinfo->ri_status |= RES_TILE_PUSHED;
				        STACKPUSH((ClientData)tp, devStack);
				    }
				}
			    }
			}
		    }

		    /* right */
		    for (tp = TR(tile); TOP(tp) > BOTTOM(tile); tp = LB(tp))
		    {
			t2 = TiGetLeftType(tp);
			if ((t2 != TT_SPACE) &&
				TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
			{
			    SourcePoint->p_x = RIGHT(tile);
			    SourcePoint->p_y = (MIN(TOP(tile), TOP(tp))+
		   			MAX(BOTTOM(tile), BOTTOM(tp))) >> 1;
			    while (!StackEmpty(devStack))
			    {
				STACKPOP(devStack);
			    }
			    return(tp);
			}
			else
			{
			    const ClientData ticlient = TiGetClient(tp);
			    if (ticlient != CLIENTDEFAULT)
			    {
				resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
				if (rinfo->ri_status & RES_TILE_DEV)
				{
				    if (!(rinfo->ri_status & RES_TILE_PUSHED))
				    {
					rinfo->ri_status |= RES_TILE_PUSHED;
					STACKPUSH((ClientData)tp, devStack);
				    }
				}
			    }
			}
		    }

		    /* top */
		    for (tp = RT(tile); RIGHT(tp) > LEFT(tile); tp = BL(tp))
		    {
			t2 = TiGetBottomType(tp);
			if ((t2 != TT_SPACE) &&
				TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
			{
			    SourcePoint->p_y = TOP(tile);
			    SourcePoint->p_x = (MIN(RIGHT(tile), RIGHT(tp)) +
			   			MAX(LEFT(tile), LEFT(tp))) >> 1;
			    while (!StackEmpty(devStack))
			    {
				STACKPOP(devStack);
			    }
			    return(tp);
			}
			else
			{
			    const ClientData ticlient = TiGetClient(tp);
			    if (ticlient != CLIENTDEFAULT)
			    {
				resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
				if (rinfo->ri_status & RES_TILE_DEV)
				{
				    if (!(rinfo->ri_status & RES_TILE_PUSHED))
				    {
					rinfo->ri_status |= RES_TILE_PUSHED;
					STACKPUSH((ClientData)tp, devStack);
				    }
				}
			    }
			}
		    }

		    /* bottom */
		    for (tp = LB(tile); LEFT(tp) < RIGHT(tile); tp = TR(tp))
		    {
			t2 = TiGetTopType(tp);
			if ((t2 != TT_SPACE) &&
				TTMaskHasType(&(devptr->exts_deviceSDTypes[i]), t2))
			{
			    SourcePoint->p_y = BOTTOM(tile);
			    SourcePoint->p_x = (MIN(RIGHT(tile), RIGHT(tp)) +
		   			MAX(LEFT(tile), LEFT(tp))) >> 1;
			    while (!StackEmpty(devStack))
			    {
				STACKPOP(devStack);
			    }
			    return(tp);
			}
			else
			{
			    const ClientData ticlient = TiGetClient(tp);
			    if (ticlient != CLIENTDEFAULT)
			    {
				resInfo *rinfo = (resInfo *)CD2PTR(ticlient);
				if (rinfo->ri_status & RES_TILE_DEV)
				{
				    if (!(rinfo->ri_status & RES_TILE_PUSHED))
				    {
					rinfo->ri_status |= RES_TILE_PUSHED;
					STACKPUSH((ClientData)tp, devStack);
				    }
				}
			    }
			}
		    }
		}
	    }
	}

	/* Didn't find a terminal (S/D) type tile in the perimeter search.	*/
	/* Check if S/D types are in a different plane from the identifier.	*/

	TiToRect(tile, &r);
	tp = NULL;
	for (i = 0; i < devptr->exts_deviceSDCount; i++)
	{
	    for (pnum = 0; pnum < DBNumPlanes; pnum++)
	    {
		DBSrPaintArea((Tile *)NULL, ResUse->cu_def->cd_planes[pnum],
			&r, &(devptr->exts_deviceSDTypes[i]), ResGetTileFunc, &tp);
		if (tp != NULL) return tp;
	    }
	}

	/* Is it possible that the net is the substrate under the device? */
	for (pnum = 0; pnum < DBNumPlanes; pnum++)
	{
	    DBSrPaintArea((Tile *)NULL, ResUse->cu_def->cd_planes[pnum],
			&r, &(devptr->exts_deviceSubstrateTypes), ResGetTileFunc, &tp);
	    if (tp != NULL) return tp;
	}
    }

    /* If any device type has TT_SPACE as a substrate type, then don't
     * issue an error;  however, not handling the substrate as a
     * resistive network is not a good idea and "extresist" needs to use
     * the method employed by "extract" of drawing a substrate type out
     * to the boundary of each subcell.
     */

    for (devptr = ExtCurStyle->exts_device[t1]; devptr; devptr = devptr->exts_next)
	if (TTMaskHasType(&(devptr->exts_deviceSubstrateTypes), TT_SPACE))
	    break;

    /* Didn't find a terminal (S/D or substrate) type tile anywhere.  Flag an error. */

    if (devptr == NULL)
	TxError("Couldn't find a terminal of the device at %s %s\n",
			DBWPrintValue(resisdata->rg_devloc->p_x, (MagWindow*)NULL, TRUE),
			DBWPrintValue(resisdata->rg_devloc->p_y, (MagWindow*)NULL, FALSE));
    return((Tile *) NULL);
}

/*
 *-------------------------------------------------------------------------
 *
 * ResGetDevice -- Once the net is extracted, we still have to equate
 *	the .ext file devices with the layout devices. ResGetDevice
 *	looks for a device at the given location.  "type" is also
 *	specified to that the right plane will be searched.
 *
 * Results: returns device structure at location DevicePoint, if it
 *	exists.
 *
 * Side Effects: none
 *
 *-------------------------------------------------------------------------
 */

resDevice *
ResGetDevice(pt, type)
    Point	*pt;
    TileType	type;
{
    Point   workingPoint;
    Tile    *tile;
    int	    pnum;

    workingPoint.p_x = (*pt).p_x;
    workingPoint.p_y = (*pt).p_y;

    pnum = DBPlane(type);

    /* Start at hint tile for device plane */

    tile = PlaneGetHint(ResUse->cu_def->cd_planes[pnum]);
    GOTOPOINT(tile, &workingPoint);
    PlaneSetHint(ResUse->cu_def->cd_planes[pnum], tile);

    const ClientData ticlient = TiGetClient(tile);
    if (IsSplit(tile))
    {
        if (TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetLeftType(tile))
              	   || TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetRightType(tile)))
            return (((resInfo *)CD2PTR(ticlient))->deviceList);
    }
    else if (TTMaskHasType(&ExtCurStyle->exts_deviceMask, TiGetType(tile)))
    {
	/* Failure to have a valid client data will result in a "Bad Device"
	 * error and indicates a problem that needs debugging.
	 */
	if (ticlient != CLIENTDEFAULT)
            return (((resInfo *)CD2PTR(ticlient))->deviceList);
    }
    return NULL;
}
