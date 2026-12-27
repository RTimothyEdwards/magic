/*
 * lefWrite.c --
 *
 * This module incorporates the LEF/DEF format for standard-cell place and
 * route.
 *
 * Version 0.1 (May 1, 2003):  LEF output for cells, to include pointer to
 * GDS, automatic generation of GDS if not already made, bounding box export,
 * port export, export of irouter "fence", "magnet", and "rotate" layers
 * for defining router hints, and generating areas for obstructions and
 * pin layers.
 *
 */

#ifndef lint
static const char rcsid[] __attribute__ ((unused)) = "$Header$";
#endif  /* not lint */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>   /* for truncf() function */

#include "tcltk/tclmagic.h"
#include "utils/magic.h"
#include "utils/geometry.h"
#include "tiles/tile.h"
#include "utils/hash.h"
#include "database/database.h"
#include "extract/extract.h"
#include "extract/extractInt.h"
#include "utils/tech.h"
#include "utils/utils.h"
#include "utils/malloc.h"
#include "utils/stack.h"
#include "utils/signals.h"
#include "windows/windows.h"
#include "dbwind/dbwind.h"
#include "graphics/graphics.h"
#include "utils/main.h"
#include "utils/undo.h"
#include "drc/drc.h"
#include "cif/cif.h"
#include "cif/CIFint.h"
#include "lef/lefInt.h"
#ifdef CALMA_MODULE
#include "calma/calma.h"	/* for CalmaWriteAngles() */
#endif

/* C99 compat */
#include "textio/textio.h"
#include "select/select.h"


#define FP "%s"
#define POINT FP " " FP
#define IN0 "  "
#define IN1 "    "
#define IN2 "      "
#define IN3 "        "

/* ---------------------------------------------------------------------*/

/* Stack of cell definitions */
Stack *lefDefStack;

/* Keep the database units around for calculations */
int LEFdbUnits = 1000;

/* If TRUE, refracture tiles for output, and merge only non-Manhattan tiles
 * into polygons.
 */
bool LefFracture = TRUE;

/* Plane fracturing routine from the resis module (see resis/ResFract.c) */
extern int ResFracture(Plane *plane, Rect *rect, bool ties);

/*
 * ---------------------------------------------------------------------
 *
 * lefPrint --
 *
 * Print a measurement value to LEF output in appropriate units.  Since
 * the minimum LEF database unit is 1/20 nanometer, the number of digits
 * is adjusted accordingly for the output in units of microns, according
 * to the grid limit (current grid limit in magic is 1 angstrom, so the
 * maximum number of digits behind the decimal is 4).
 *
 * Results:
 *	Returns a pointer to a static character string containing the
 *	formatted value.
 *
 * Side effects:
 *	None.
 *
 * ---------------------------------------------------------------------
 */

const char *
lefPrint(
    char *leffmt,
    float invalue)
{
    float value, r, l;

    r = (invalue < 0.0) ? -0.5 : 0.5;
    l = (float)LEFdbUnits;

    /* Truncate to units or half units to the precision indicated by LEFdbUnits */

    switch (LEFdbUnits)
    {
	case 100:
	    value = (float)(truncf((invalue * l) + r) / l);
	    sprintf(leffmt, "%.2f", value);
	    break;
	case 200:
	case 1000:
	    value = (float)(truncf((invalue * l) + r) / l);
	    sprintf(leffmt, "%.3f", value);
	    break;
	case 2000:
	case 10000:
	    value = (float)(truncf((invalue * l) + r) / l);
	    sprintf(leffmt, "%.4f", value);
	    break;
	case 20000:
	    value = (float)(truncf((invalue * l) + r) / l);
	    sprintf(leffmt, "%.5f", value);
	    break;
	default:
	    value = (float)(truncf((invalue * 100000.) + r) / 100000.);
	    sprintf(leffmt, "%.5f", value);
	    break;
    }
    return leffmt;
}
 
/*
 * ---------------------------------------------------------------------
 *
 * lefFileOpen --
 *
 * Open the .lef file corresponding to a .mag file.
 * If def->cd_file is non-NULL, the .lef file is just def->cd_file with
 * the trailing .mag replaced by .lef.  Otherwise, the .lef file is just
 * def->cd_name followed by .lef.
 *
 * Results:
 *	Return a pointer to an open FILE, or NULL if the .lef
 *	file could not be opened in the specified mode.
 *
 * Side effects:
 *	Opens a file.
 *
 * ----------------------------------------------------------------------------
 */

FILE *
lefFileOpen(
    CellDef *def,	/* Cell whose .lef file is to be written.  Should
			 * be NULL if file is being opened for reading.
			 */
    const char *file,	/* If non-NULL, open 'name'.lef; otherwise,
			 * derive filename from 'def' as described
			 * above.
			 */
    const char *suffix,	/* Either ".lef" for LEF files or ".def" for DEF files */
    const char *mode,	/* Either "r" or "w", the mode in which the LEF/DEF
			 * file is to be opened.
			 */
    char **prealfile)	/* If this is non-NULL, it gets set to point to
			 * a string holding the name of the LEF/DEF file.
			 */
{
    const char *name, *ends, *endp;
    char namebuf[512];
    const char *locsuffix;
    int len;
    FILE *rfile;

    if (file)
	name = file;
    else if (def && def->cd_file)
	name = def->cd_file;
    else if (def)
	name = def->cd_name;
    else
    {
	TxError("LEF file open:  No file name or cell given\n");
	return NULL;
    }

    // Strip off suffix, if there is one

    ends = strrchr(name, '/');
    if (ends == NULL)
	ends = name;
    else
	ends++;

    if ((endp = strrchr(ends, '.')))
    {
	if (strcmp(endp, suffix))
	{
	    /* Try once as-is, with the given extension.  That takes care   */
	    /* of some less-usual extensions like ".tlef".		    */
	    if ((rfile = PaOpen(name, mode, NULL, Path, CellLibPath, prealfile)) != NULL)
		return rfile;

	    len = endp - name;
	    if (len > sizeof namebuf - 1) len = sizeof namebuf - 1;
	    (void) strncpy(namebuf, name, len);
	    namebuf[len] = '\0';
	    name = namebuf;
	    locsuffix = suffix;
	}
	else
	    locsuffix = NULL;
    }
    else
	locsuffix = suffix;

    /* Try once as-is, and if this fails, try stripping any leading	*/
    /* path information in case cell is in a read-only directory (mode	*/
    /* "read" only, and if def is non-NULL).				*/

    if ((rfile = PaOpen(name, mode, locsuffix, Path, CellLibPath, prealfile)) != NULL)
	return rfile;

    if (def)
    {
	if (name == def->cd_name) return NULL;
	name = def->cd_name;
	return (PaOpen(name, mode, suffix, Path, CellLibPath, prealfile));
    }
    else
	return NULL;
}


/*
 * ----------------------------------------------------------------------------
 *
 * lefWriteHeader --
 *
 * This routine generates LEF header output for a cell or cell hierarchy.
 * Although the LEF/DEF spec does not define a "header" per se, this is
 * considered to be all LEF output not including the MACRO calls.  The
 * header, therefore, defines layers, process routing rules, units
 * (lambda), and so forth.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes output to the open file "f".
 *
 * ----------------------------------------------------------------------------
 */

void
lefWriteHeader(
    CellDef *def,	    /* Def for which to generate LEF output */
    FILE *f,		    /* Output to this file */
    bool lefTech,	    /* If TRUE, write layer information */
    HashTable *propTable,   /* Hash table of property definitions */
    HashTable *siteTable)   /* Hash table of sites used */
{
    HashSearch hs;
    HashEntry *he;
    int nprops;

    TxPrintf("Diagnostic:  Write LEF header for cell %s\n", def->cd_name);

    /* NOTE:  This routine corresponds to Envisia LEF/DEF Language	*/
    /* Reference version 5.7 (November 2009).				*/

    fprintf(f, "VERSION 5.7 ;\n");
    fprintf(f, IN0 "NOWIREEXTENSIONATPIN ON ;\n");
    fprintf(f, IN0 "DIVIDERCHAR \"/\" ;\n");
    fprintf(f, IN0 "BUSBITCHARS \"[]\" ;\n");

    /* Database units are normally 1000 (magic outputs GDS in nanometers)   */
    /* but if "gridlimit" is set to something other than 1, then divide it  */
    /* down (due to LEF format limitations, grid limit can only be 1, 5, or */
    /* 10).  If the CWF_ANGSTROMS flag is set, then multiply up by ten.	    */

    LEFdbUnits = 1000;
    if (CIFCurStyle)
    {
	if (CIFCurStyle->cs_flags & CWF_ANGSTROMS) LEFdbUnits *= 10;
	switch (CIFCurStyle->cs_gridLimit)
	{
	    case 1:
	    case 5:
	    case 10:
		LEFdbUnits /= CIFCurStyle->cs_gridLimit;
		break;
	    /* Otherwise leave as-is */
	}
    }

    if (lefTech)
    {
	fprintf(f, "UNITS\n");
	fprintf(f, IN0 "DATABASE MICRONS %d ;\n", LEFdbUnits);
	fprintf(f, "END UNITS\n");
	fprintf(f, "\n");
    }

    HashStartSearch(&hs);
    nprops = 0;
    while ((he = HashNext(propTable, &hs)))
    {
	if (nprops == 0) fprintf(f, "PROPERTYDEFINITIONS\n");
	nprops++;
    
	/* NOTE: Type (e.g., "STRING") may be kept in hash value.   */
	/* This has not been implemented;  only string types are supported */
	fprintf(f, IN0 "MACRO %s STRING ;\n", (const char *)he->h_key.h_name);
    }
    if (nprops > 0) fprintf(f, "END PROPERTYDEFINITIONS\n\n");

    HashStartSearch(&hs);
    while ((he = HashNext(siteTable, &hs)))
    {
	/* Output the SITE as a macro */
	CellDef *siteDef;
	float scale;
	char leffmt[2][10];
	bool propfound;
	char *propvalue;
	Rect boundary;

	siteDef = DBCellLookDef((const char *)he->h_key.h_name);
	if (siteDef)
	{
	    fprintf(f, "SITE %s\n", siteDef->cd_name);

	    propvalue = DBPropGetString(siteDef, "LEFsymmetry", &propfound);
	    if (propfound)
		fprintf(f, IN0 "SYMMETRY %s ;\n", propvalue);
	    else
		/* Usually core cells have symmetry Y only. */
		fprintf(f, IN0 "SYMMETRY Y ;\n");

	    propvalue = DBPropGetString(siteDef, "LEFclass", &propfound);
	    if (propfound)
		fprintf(f, IN0 "CLASS %s ;\n", propvalue);
	    else
		/* Needs a class of some kind.  Use CORE as default if not defined */
		fprintf(f, IN0 "CLASS CORE ;\n");

	    boundary = siteDef->cd_bbox;
	    if (siteDef->cd_flags & CDFIXEDBBOX)
	    {
		PropertyRecord *proprec;

		proprec = DBPropGet(def, "FIXED_BBOX", &propfound);
		if (propfound)
		{
		    if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
				(proprec->prop_len == 4))
		    {
			boundary.r_xbot = proprec->prop_value.prop_integer[0];
			boundary.r_ybot = proprec->prop_value.prop_integer[1];
			boundary.r_xtop = proprec->prop_value.prop_integer[2];
			boundary.r_ytop = proprec->prop_value.prop_integer[3];
		    }
		}
	    }

	    scale = CIFGetOutputScale(1000);	/* conversion to microns */
	    fprintf(f, IN0 "SIZE " FP " BY " FP " ;\n",
		lefPrint(leffmt[0], scale * (float)(boundary.r_xtop - boundary.r_xbot)),
		lefPrint(leffmt[1], scale * (float)(boundary.r_ytop - boundary.r_ybot)));

	    fprintf(f, "END %s\n\n", siteDef->cd_name);
	}
    }

    if (!lefTech) return;

    UndoDisable();

    /* Layers (minimal information) */

    if (LefInfo.ht_table != (HashEntry **)NULL)
    {
	HashSearch hs;
	HashEntry *he;
	lefLayer *lefl;

	float oscale = CIFGetOutputScale(1000);	/* lambda->micron conversion */

	HashStartSearch(&hs);
	while ((he = HashNext(&LefInfo, &hs)))
	{
	    lefl = (lefLayer *)HashGetValue(he);
	    if (!lefl) continue;

	    if (lefl->refCnt > 0)
	    {
		/* Avoid writing more than one entry per defined layer */
	        if (lefl->refCnt > 1) lefl->refCnt = -lefl->refCnt;

		/* Ignore obstruction-only layers */
		if (lefl->type == -1) continue;

		/* Ignore VIA types, report only CUT types here */
		else if ((lefl->lefClass == CLASS_VIA)
			&& lefl->info.via.cell != NULL) continue;

		/* Ignore boundary types */
		else if (lefl->lefClass == CLASS_BOUND) continue;

		fprintf(f, "LAYER %s\n", lefl->canonName);
		if (lefl->lefClass == CLASS_VIA)
		{
		    int cutarea;
		    cutarea = (lefl->info.via.area.r_xtop - lefl->info.via.area.r_xbot);
		    cutarea *= (lefl->info.via.area.r_ytop - lefl->info.via.area.r_ybot);
		    fprintf(f, IN0 "TYPE CUT ;\n");
		    if (cutarea > 0)
			fprintf(f, IN0 "CUT AREA %f ;\n",
					(float)cutarea * oscale * oscale);
		}
		else if (lefl->lefClass == CLASS_ROUTE)
		{
		    fprintf(f, IN0 "TYPE ROUTING ;\n");
		    if (lefl->info.route.pitch > 0)
			fprintf(f, IN0 "PITCH %f ;\n", (float)(lefl->info.route.pitch)
				* oscale);
		    if (lefl->info.route.width > 0)
			fprintf(f, IN0 "WIDTH %f ;\n", (float)(lefl->info.route.width)
				* oscale);
		    if (lefl->info.route.spacing > 0)
			fprintf(f, IN0 "SPACING %f ;\n", (float)(lefl->info.route.spacing)
				* oscale);
		    /* No sense in providing direction info unless we know the width */
		    if (lefl->info.route.width > 0)
			fprintf(f, IN0 "DIRECTION %s ;\n", (lefl->info.route.hdirection)
				?  "HORIZONTAL" : "VERTICAL");
		}
		else if (lefl->lefClass == CLASS_MASTER)
		{
		    fprintf(f, IN0 "TYPE MASTERSLICE ;\n");
		}
		else if (lefl->lefClass == CLASS_OVERLAP)
		{
		    fprintf(f, IN0 "TYPE OVERLAP ;\n");
		}
		fprintf(f, "END %s\n\n", lefl->canonName);
	    }
	}

	/* Return reference counts to normal */
	HashStartSearch(&hs);
	while ((he = HashNext(&LefInfo, &hs)))
	{
	    lefl = (lefLayer *)HashGetValue(he);
	    if (lefl && lefl->refCnt < 0)
		lefl->refCnt = -lefl->refCnt;
	}
    }

    /* Vias (to be completed, presumably) */
    /* Rules (to be completed, presumably) */

    UndoEnable();
}

#define LEF_MODE_PORT		0
#define LEF_MODE_OBSTRUCT	1
#define LEF_MODE_CONTACT	2
#define LEF_MODE_OBS_CONTACT	3

typedef struct
{
    FILE	*file;		/* file to write to */
    TileType	lastType;	/* last type output, so we minimize LAYER
				 * statements.
				 */
    CellDef	*lefFlat;	/* Soure CellDef (flattened cell) */
    CellDef	*lefYank;	/* CellDef to write into */
    LefMapping  *lefMagicMap;	/* Layer inverse mapping table */
    TileTypeBitMask rmask;	/* mask of routing layer types */
    Point	origin;		/* origin of cell */
    float	oscale;		/* units scale conversion factor */
    int		pNum;		/* Plane number for tile marking */
    int		numWrites;	/* Track number of writes to output */
    bool	needHeader;	/* TRUE if PIN record header needs to be written */
    int		lefMode;	/* can be LEF_MODE_PORT when searching
				 * connections into ports, or
				 * LEF_MODE_OBSTRUCT when generating obstruction
				 * geometry.  LEF polyons must be manhattan, so
				 * if we find a split tile, LEF_MODE_PORT ignores
				 * it, and LEF_MODE_OBSTRUCT outputs the whole
				 * tile.  LEF_MODE_CONTACT and LEF_MODE_OBS_CONTACT
				 * are equivalent modes for handling contacts.
				 */
    TileType	polyType;	/* Type of polygons being written */
    Rect	boundary;	/* Cell boundary */
    Plane	*fracPlane;	/* Plane for refracturing tiles */
} lefClient;

/*
 * ----------------------------------------------------------------------------
 *
 * lefEraseGeometry --
 *
 *	Remove geometry that has been output from the lefFlat cell so that it
 *	will be ignored on subsequent output.  This is how pin areas are
 *	separated from obstruction areas in the output:  Each pin network is
 *	selected and output, then its geometry is erased from lefFlat.  The
 *	remaining geometry after all pins have been written are the obstructions.
 * ----------------------------------------------------------------------------
 *
 */

int
lefEraseGeometry(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    CellDef *flatDef = lefdata->lefFlat;
    Rect area;
    TileType ttype, otype;

    TiToRect(tile, &area);

    otype = TiGetTypeExact(tile) | dinfo;
    if (IsSplit(tile))
	ttype = (otype & TT_SIDE) ? SplitRightType(tile) :
			SplitLeftType(tile);
    else
	ttype = otype;

    /* Erase the tile area out of lefFlat */
    /* Use DBNMPaintPlane, NOT DBErase().  This erases contacts one	*/
    /* plane at a time, which normally is bad, but since every plane	*/
    /* gets erased eventually during "lef write", this is okay.		*/
    /* DBErase(flatDef, &area, ttype); */
    DBNMPaintPlane(flatDef->cd_planes[lefdata->pNum], otype, &area,
	    DBStdEraseTbl(ttype, lefdata->pNum), NULL);

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * Callback function to find the cell boundary based on the specified
 * boundary layer type.  Typically this will be a single rectangle on
 * its own plane, but for completeness, all geometry in the cell is
 * checked, and the bounding rectangle adjusted to fit that area.
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefGetBound(
    Tile *tile,
    TileType dinfo,	/* (unused) */
    ClientData cdata)
{
    Rect *boundary = (Rect *)cdata;
    Rect area;

    TiToRect(tile, &area);

    if (boundary->r_xtop <= boundary->r_xbot)
	*boundary = area;
    else
	GeoInclude(&area, boundary);
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefHasPaint---
 *
 * Simple callback that returns 1 to stop the search when any tile matching
 * the search mask is found.
 *
 * ----------------------------------------------------------------------------
 */

int
lefHasPaint(
    Tile *tile,
    TileType dinfo,
    ClientData clientData)
{
    return 1;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefAccumulateArea --
 *
 * Function called to accumulate the tile area of tiles
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefAccumulateArea(
    Tile *tile,
    TileType dinfo,	/* (unused) */
    ClientData cdata)
{
    int *area = (int *)cdata;
    int locarea;
    Rect rarea;

    TiToRect(tile, &rarea);

    locarea = (rarea.r_xtop - rarea.r_xbot) * (rarea.r_ytop - rarea.r_ybot);
    if (IsSplit(tile)) locarea /= 2;
    *area += locarea;

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefFindTopmost --
 *
 * Function called to find the topmost layer used by a pin network
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefFindTopmost(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    return 1;	    /* Stop processing on the first tile found */
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefYankGeometry --
 *
 * Function called from lefWriteMacro() that copies geometry from
 * the cell into a yank buffer cell, one pin connection at a time.
 * This cell removes contacts so that the following call to lefWriteGeometry
 * will not be cut up into tiles around contacts.
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefYankGeometry(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    Rect area;
    TileType ttype, otype, ptype;
    LefMapping *lefMagicToLefLayer;
    TileTypeBitMask sMask;
    bool iscut;

    /* Ignore marked tiles */
    if (TiGetClient(tile) != CLIENTDEFAULT) return 0;

    otype = TiGetTypeExact(tile) | dinfo;
    if (IsSplit(tile))
	ttype = (otype & TT_SIDE) ? SplitRightType(tile) :
			SplitLeftType(tile);
    else
	ttype = otype;

    /* Output geometry only for defined routing layers	*/
    /* If we have encountered a contact type, then	*/
    /* decompose into constituent layers and see if any	*/
    /* of them are in the route layer masks.		*/

    if (DBIsContact(ttype))
    {
	DBFullResidueMask(ttype, &sMask);

	/* Use the first routing layer that is represented	*/
	/* in sMask.  If none, then return.			*/

	for (ttype = TT_TECHDEPBASE; ttype < DBNumTypes; ttype++)
	    if (TTMaskHasType(&sMask, ttype))
		if (TTMaskHasType(&lefdata->rmask, ttype))
		    break;

	if (ttype == DBNumTypes) return 0;
	iscut = TRUE;
    }
    else
    {
	if (!TTMaskHasType(&lefdata->rmask, ttype)) return 0;
	iscut = FALSE;
    }

    TiToRect(tile, &area);

    while (ttype < DBNumUserLayers)
    {
	lefMagicToLefLayer = lefdata->lefMagicMap;
	if (lefMagicToLefLayer[ttype].lefName != NULL)
	{
	    if (IsSplit(tile))
		// Set only the side being yanked
		ptype = (otype & (TT_DIAGONAL | TT_SIDE | TT_DIRECTION)) |
			((otype & TT_SIDE) ? (ttype << 14) : ttype);
	    else
		ptype = ttype;

	    /* Paint into yank buffer */
	    DBNMPaintPlane(lefdata->lefYank->cd_planes[lefdata->pNum],
			ptype, &area, DBStdPaintTbl(ttype, lefdata->pNum),
			(PaintUndoInfo *)NULL);
	}

	if (iscut == FALSE) break;

	for (++ttype; ttype < DBNumTypes; ttype++)
	    if (TTMaskHasType(&sMask, ttype))
		if (TTMaskHasType(&lefdata->rmask, ttype))
		    break;
    }
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefYankContacts --
 *
 * Function similar to lefYankGeometry (see above) that handles contacts.
 * Contacts are yanked separately so that the tiles around contact cuts
 * are not broken up into pieces, and the contacts can be handled as cuts.
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefYankContacts(
    Tile *tile,
    TileType dinfo,	/* (unused) */
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    Rect area;
    TileType ttype, stype;
    LefMapping *lefMagicToLefLayer;
    TileTypeBitMask *lrmask;

    /* Ignore marked tiles */
    if (TiGetClient(tile) != CLIENTDEFAULT) return 0;

    /* Ignore split tiles */
    if (IsSplit(tile)) return 0;

    /* Output geometry only for defined contact layers, on their home plane */
    ttype = TiGetType(tile);
    if (!DBIsContact(ttype)) return 0;

    /* If this is a stacked contact, find any residue contact type with	a   */
    /* home plane on lefdata->pNum.					    */

    if (ttype >= DBNumUserLayers)
    {
	lrmask = DBResidueMask(ttype);
	for (stype = TT_TECHDEPBASE; stype < DBNumUserLayers; stype++)
	    if (TTMaskHasType(lrmask, stype))
		if (DBPlane(stype) == lefdata->pNum)
		{
		    ttype = stype;
		    break;
		}
	if (stype == DBNumUserLayers) return 0;	    /* Should not happen */
    }
    else
	if (DBPlane(ttype) != lefdata->pNum) return 0;

    /* Ignore non-Manhattan tiles */
    if (IsSplit(tile)) return 0;

    TiToRect(tile, &area);

    lefMagicToLefLayer = lefdata->lefMagicMap;
    if (lefMagicToLefLayer[ttype].lefInfo != NULL)
    {
	/* Paint into yank buffer */
	DBNMPaintPlane(lefdata->lefYank->cd_planes[lefdata->pNum],
			ttype, &area, DBStdPaintTbl(ttype, lefdata->pNum),
			(PaintUndoInfo *)NULL);
    }
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefWriteShapeHeader --
 *
 *	Write what is needed ahead of a RECT or POLYGON of the given type:  The
 *	PORT or OBS line if this is the first shape, and the LAYER line if the
 *	layer has changed.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes to the output file.  Updates numWrites and lastType.
 *
 * ----------------------------------------------------------------------------
 */

static void
lefWriteShapeHeader(
    lefClient *lefdata,
    TileType ttype)
{
    FILE *f = lefdata->file;
    LefMapping *lefMagicToLefLayer = lefdata->lefMagicMap;

    if (lefdata->numWrites == 0)
    {
	if (lefdata->lefMode == LEF_MODE_PORT || lefdata->lefMode == LEF_MODE_CONTACT)
	    fprintf(f, IN1 "PORT\n");
	else
	    fprintf(f, IN0 "OBS\n");
    }
    lefdata->numWrites++;

    if (ttype != lefdata->lastType)
	if (lefMagicToLefLayer[ttype].lefName != NULL)
	{
	    fprintf(f, IN2 "LAYER %s ;\n",
				lefMagicToLefLayer[ttype].lefName);
	    lefdata->lastType = ttype;
	}
}

#ifdef CALMA_MODULE

/*
 * ----------------------------------------------------------------------------
 *
 * lefWritePolygon --
 *
 *	Function called by CalmaWriteAngles() for each polygon.  The type of
 *	the polygon is in lefdata->polyType.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes to the output file.
 *
 * ----------------------------------------------------------------------------
 */

static void
lefWritePolygon(
    Point *points,
    int npoints,
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    FILE *f = lefdata->file;
    float scale = lefdata->oscale;
    char leffmt[2][16];
    int i;

    lefWriteShapeHeader(lefdata, lefdata->polyType);

    fprintf(f, IN3 "POLYGON");
    for (i = 0; i < npoints; i++)
	fprintf(f, " " POINT,
		lefPrint(leffmt[0], scale * (float)(points[i].p_x
			- lefdata->origin.p_x)),
		lefPrint(leffmt[1], scale * (float)(points[i].p_y
			- lefdata->origin.p_y)));
    fprintf(f, " ;\n");
}

#endif	/* CALMA_MODULE */

/*
 * ----------------------------------------------------------------------------
 *
 * lefWriteGeometry --
 *
 * Function called from lefWritemacro() that outputs a RECT
 * record for each tile called.  Note that LEF does not define
 * nonmanhattan geometry (see above, comments in lefClient typedef).
 *
 * Return 0 to keep the search going.
 * ----------------------------------------------------------------------------
 */

int
lefWriteGeometry(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    FILE *f = lefdata->file;
    float scale = lefdata->oscale;
    char leffmt[6][16];
    TileType ttype, otype = TiGetTypeExact(tile) | dinfo;
    LefMapping *lefMagicToLefLayer = lefdata->lefMagicMap;

    /* Ignore tiles that have already been output */
    if (TiGetClient(tile) != CLIENTDEFAULT)
	return 0;

    /* Mark this tile as visited */
    TiSetClientINT(tile, 1);

    /* Get layer type */
    if (IsSplit(tile))
	ttype = (otype & TT_SIDE) ? SplitRightType(tile) :
			SplitLeftType(tile);
    else
	ttype = otype;

    /* Unmarked non-contact tiles are created by tile splitting when	*/
    /* yanking contacts.  These get marked but are otherwise ignored,	*/
    /* because they are duplicates of areas already output.		*/
    if (!DBIsContact(ttype))
	if (lefdata->lefMode == LEF_MODE_CONTACT ||
		    lefdata->lefMode == LEF_MODE_OBS_CONTACT)
	    return 0;

    /* Only LEF routing layer types will be in the yank buffer */
    if (!TTMaskHasType(&lefdata->rmask, ttype)) return 0;

    if (lefdata->needHeader)
    {
	/* Reset the tile to not visited and return 1 to    */
	/* signal that something is going to be written.    */

	TiSetClient(tile, CLIENTDEFAULT);
	return 1;
    }

    lefWriteShapeHeader(lefdata, ttype);

    if (IsSplit(tile))
	if (otype & TT_SIDE)
	{
	    if (otype & TT_DIRECTION)
		fprintf(f, IN3 "POLYGON " POINT " " POINT " " POINT " ;\n",
			lefPrint(leffmt[0], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[1], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[2], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[3], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[4], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[5], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)));
	    else
		fprintf(f, IN3 "POLYGON " POINT " " POINT " " POINT " ;\n",
			lefPrint(leffmt[0], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[1], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[2], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[3], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[4], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[5], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)));
	}
	else
	{
	    if (otype & TT_DIRECTION)
		fprintf(f, IN3 "POLYGON " POINT " " POINT " " POINT " ;\n",
			lefPrint(leffmt[0], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[1], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[2], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[3], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[4], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[5], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)));
	    else
		fprintf(f, IN3 "POLYGON " POINT " " POINT " " POINT " ;\n",
			lefPrint(leffmt[0], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[1], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[2], scale * (float)(RIGHT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[3], scale * (float)(TOP(tile)
				    - lefdata->origin.p_y)),
			lefPrint(leffmt[4], scale * (float)(LEFT(tile)
				    - lefdata->origin.p_x)),
			lefPrint(leffmt[5], scale * (float)(BOTTOM(tile)
				    - lefdata->origin.p_y)));
	}
    else
	fprintf(f, IN3 "RECT " POINT " " POINT " ;\n",
		lefPrint(leffmt[0], scale * (float)(LEFT(tile) - lefdata->origin.p_x)),
		lefPrint(leffmt[1], scale * (float)(BOTTOM(tile) - lefdata->origin.p_y)),
		lefPrint(leffmt[2], scale * (float)(RIGHT(tile) - lefdata->origin.p_x)),
		lefPrint(leffmt[3], scale * (float)(TOP(tile) - lefdata->origin.p_y)));

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefCopyTile --
 *
 *	Copy one tile, or one side of a split tile, into the plane used for
 *	refracturing.  A tile that spans the full width of the cell is written
 *	to the output instead.  This is normally a power rail, which should
 *	stay in one piece, but would otherwise be cut at each shape that is
 *	connected to it and is wider than the rail.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side effects:
 *	Paints into lefdata->fracPlane, or writes to the output file.
 *
 * ----------------------------------------------------------------------------
 */

static int
lefCopyTile(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    lefClient *lefdata = (lefClient *)cdata;
    TileType ttype, ptype;
    Rect area;

    if (!IsSplit(tile) && (LEFT(tile) <= lefdata->boundary.r_xbot) &&
		(RIGHT(tile) >= lefdata->boundary.r_xtop))
	return lefWriteGeometry(tile, dinfo, cdata);

    if (IsSplit(tile))
    {
	/* Set only the side being copied */
	ttype = (dinfo & TT_SIDE) ? SplitRightType(tile) : SplitLeftType(tile);
	ptype = (dinfo & TT_SIDE) |
		(TiGetTypeExact(tile) & (TT_DIAGONAL | TT_DIRECTION)) |
		((dinfo & TT_SIDE) ? (ttype << 14) : ttype);
    }
    else
	ptype = ttype = TiGetType(tile);

    TiToRect(tile, &area);
    DBNMPaintPlane(lefdata->fracPlane, ptype, &area, DBStdWriteTbl(ttype),
		(PaintUndoInfo *)NULL);
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefWritePlane --
 *
 *	Write the geometry (other than contacts) of a plane of the yank buffer
 *	(lefdata->pNum).  If LefFracture is TRUE, then write it in a form
 *	closer to how the layout would be drawn than magic's maximum
 *	horizontal strips:  The tiles are refractured, and geometry around
 *	split tiles is written as polygons (see calmaFracturePlane()).  This
 *	is done on a copy of the plane, since the yank buffer is used again
 *	for contacts and for finding ports.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes to the output file.  All tiles of the yank buffer's plane are
 *	left unmarked, since a contact painted later may exactly fill one of
 *	them, and would not be written if the tile were marked.
 *
 * ----------------------------------------------------------------------------
 */

static void
lefWritePlane(
    lefClient *lefdata)
{
    static Plane *fracPlane = (Plane *)NULL;
    Plane *yankPlane = lefdata->lefYank->cd_planes[lefdata->pNum];
    Plane *plane = yankPlane;
    Rect bbox;

    if (LefFracture)
    {
	if (fracPlane == (Plane *)NULL)
	    fracPlane = DBNewPlane((ClientData)TT_SPACE);

	lefdata->fracPlane = fracPlane;
	DBSrPaintArea((Tile *)NULL, yankPlane, &TiPlaneRect, &lefdata->rmask,
		lefCopyTile, (ClientData)lefdata);
	plane = fracPlane;
	if (DBBoundPlane(plane, &bbox))
	    ResFracture(plane, &bbox, TRUE);

#ifdef CALMA_MODULE
	{
	    TileType ttype;

	    for (ttype = TT_TECHDEPBASE; ttype < DBNumUserLayers; ttype++)
		if (TTMaskHasType(&lefdata->rmask, ttype) &&
			TTMaskHasType(&DBPlaneTypes[lefdata->pNum], ttype))
		{
		    lefdata->polyType = ttype;
		    CalmaWriteAngles(plane, ttype, lefWritePolygon,
				(ClientData)lefdata);
		}
	}
#endif
    }

    DBSrPaintArea((Tile *)NULL, plane, &TiPlaneRect, &lefdata->rmask,
		lefWriteGeometry, (ClientData)lefdata);

    if (LefFracture) DBClearPaintPlane(fracPlane);
    DBResetTilePlane(yankPlane, CLIENTDEFAULT);
}

/*
 * ----------------------------------------------------------------------------
 *
 * MakeLegalLEFSyntax --
 *
 *	Follow syntactical rules of the LEF spec.  Most notably, Magic
 *	node names often contain the hash mark '#', which is illegal
 *	in LEF output.  Other illegal LEF characters are space, newline,
 *	semicolon, and for literal names: dash, asterisk, and percent.
 *	All of the above will be replaced with underscores if found.
 *
 * Results:
 *	Returns an allocated string containing the modified result, or
 *	else returns the original string pointer.  It is the responsibility
 *	of the calling function to free the result if it is not equal to
 *	the argument.
 *
 * Side effects:
 *	Allocated memory.
 *
 * ----------------------------------------------------------------------------
 */

char *
MakeLegalLEFSyntax(
    char *text)
{
    static const char * const badLEFchars = ";# -*$\n";
    char *cptr;
    const char *bptr;
    char *rstr;

    for (cptr = text; *cptr != '\0'; cptr++)
	for (bptr = badLEFchars; *bptr != '\0'; bptr++)
	    if (*cptr == *bptr) break;

    if (*cptr == '\0' && *bptr == '\0')
	return text;

    rstr = StrDup((char **)NULL, text);

    for (cptr = rstr; *cptr != '\0'; cptr++)
	for (bptr = badLEFchars; *bptr != '\0'; bptr++)
	    if (*cptr == *bptr)
	    {
		*cptr = '_';
		break;
	    }

    return rstr;
}

/* Linked list structure for holding PIN PORT geometry areas */

typedef struct _labelLinkedList {
    Label *lll_label;
    Rect lll_area;
    struct _labelLinkedList *lll_next;
} labelLinkedList;

/*
 * ----------------------------------------------------------------------------
 *
 * LefWritePinHeader --
 *
 *	Write the PIN record for the LEF macro along with any known properties
 *	such as CLASS and USE.  Discover the USE POWER or GROUND if it is not
 *	set as a property and the label name matches the Tcl variables $VDD
 *	or $GND.
 *
 * Returns TRUE if the pin is a power pin, otherwise FALSE.
 *
 * ----------------------------------------------------------------------------
 */

bool
LefWritePinHeader(
    FILE *f,
    Label *lab)
{
    bool ispwrrail = FALSE;

    fprintf(f, IN0 "PIN %s\n", lab->lab_text);
    if (lab->lab_flags & PORT_CLASS_MASK)
    {
	fprintf(f, IN1 "DIRECTION ");
	switch(lab->lab_flags & PORT_CLASS_MASK)
	{
	    case PORT_CLASS_INPUT:
		fprintf(f, "INPUT");
		break;
	    case PORT_CLASS_OUTPUT:
		fprintf(f, "OUTPUT");
		break;
	    case PORT_CLASS_TRISTATE:
		fprintf(f, "OUTPUT TRISTATE");
		break;
	    case PORT_CLASS_BIDIRECTIONAL:
		fprintf(f, "INOUT");
		break;
	    case PORT_CLASS_FEEDTHROUGH:
		fprintf(f, "FEEDTHRU");
		break;
	}
	fprintf(f, " ;\n");
    }
    ispwrrail = FALSE;
    if (lab->lab_flags & PORT_USE_MASK)
    {
	fprintf(f, IN1 "USE ");
	switch(lab->lab_flags & PORT_USE_MASK)
	{
	    case PORT_USE_SIGNAL:
		fprintf(f, "SIGNAL");
		break;
	    case PORT_USE_ANALOG:
		fprintf(f, "ANALOG");
		break;
	    case PORT_USE_POWER:
		fprintf(f, "POWER");
		ispwrrail = TRUE;
		break;
	    case PORT_USE_GROUND:
		fprintf(f, "GROUND");
		ispwrrail = TRUE;
		break;
	    case PORT_USE_CLOCK:
		fprintf(f, "CLOCK");
		break;
	}
	fprintf(f, " ;\n");
    }
#ifdef MAGIC_WRAPPER
    else
    {
	char *pwr;

	/* Determine power rails by matching the $VDD and $GND Tcl variables */

	pwr = (char *)Tcl_GetVar(magicinterp, "VDD", TCL_GLOBAL_ONLY);
	if (pwr && (!strcmp(lab->lab_text, pwr)))
	{
	    ispwrrail = TRUE;
	    fprintf(f, IN1 "USE POWER ;\n");
	}
	pwr = (char *)Tcl_GetVar(magicinterp, "GND", TCL_GLOBAL_ONLY);
	if (pwr && (!strcmp(lab->lab_text, pwr)))
	{
	    ispwrrail = TRUE;
	    fprintf(f, IN1 "USE GROUND ;\n");
	}
    }
#endif
    if (lab->lab_flags & PORT_SHAPE_MASK)
    {
	fprintf(f, IN1 "SHAPE ");
	switch(lab->lab_flags & PORT_SHAPE_MASK)
	{
	    case PORT_SHAPE_ABUT:
		fprintf(f, "ABUTMENT");
		break;
	    case PORT_SHAPE_RING:
		fprintf(f, "RING");
		break;
	    case PORT_SHAPE_THRU:
		fprintf(f, "FEEDTHRU");
		break;
	}
	fprintf(f, " ;\n");
    }
    return ispwrrail;
}

/*
 * ----------------------------------------------------------------------------
 *
 * lefWriteMacro --
 *
 * This routine generates LEF output for a cell in the form of a LEF
 * "MACRO" block.  Includes information on cell dimensions, pins,
 * ports (physical layout associated with pins), and routing obstructions.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes output to the open file "f".
 *
 * ----------------------------------------------------------------------------
 */

void
lefWriteMacro(
    CellDef *def,	/* Def for which to generate LEF output */
    FILE *f,		/* Output to this file */
    float scale,	/* Output distance units conversion factor */
    int setback,	/* If >= 0, hide all detail except pins inside setback */
    int pinonly,	/* If >= 0, only place pins where labels are defined */
    bool toplayer,	/* If TRUE, only output topmost layer of pins */
    bool domaster)	/* If TRUE, write masterslice layers */
{
    bool propfound, ispwrrail;
    char *propvalue, *class = NULL;
    Label *lab, *tlab, *reflab;
    Rect boundary, labr;
    PlaneMask pmask;
    SearchContext scx;
    CellDef *lefFlatDef;
    CellUse lefFlatUse, lefSourceUse;
    TileTypeBitMask lmask, wmask, boundmask, *lrmask, gatetypemask, difftypemask;
    TileType ttype;
    lefClient lc;
    int idx, pNum, pTop, maxport, curport;
    char leffmt[2][10];
    char *LEFtext;
    HashSearch hs;
    HashEntry *he;
    labelLinkedList *lll = NULL;

    extern CellDef *SelectDef;

    UndoDisable();

    TxPrintf("Diagnostic:  Writing LEF output for cell %s\n", def->cd_name);

    lefFlatDef = DBCellLookDef("__lefFlat__");
    if (lefFlatDef == (CellDef *)NULL)
	lefFlatDef = DBCellNewDef("__lefFlat__");
    DBCellSetAvail(lefFlatDef);
    lefFlatDef->cd_flags |= CDINTERNAL;

    lefFlatUse.cu_id = StrDup((char **)NULL, "Flattened cell");
    lefFlatUse.cu_expandMask = CU_DESCEND_SPECIAL;
    lefFlatUse.cu_def = lefFlatDef;
    lefFlatUse.cu_parent = (CellDef *)NULL;
    lefFlatUse.cu_xlo = 0;
    lefFlatUse.cu_ylo = 0;
    lefFlatUse.cu_xhi = 0;
    lefFlatUse.cu_yhi = 0;
    lefFlatUse.cu_xsep = 0;
    lefFlatUse.cu_ysep = 0;
    lefFlatUse.cu_client = (ClientData)CLIENTDEFAULT;
    DBSetTrans(&lefFlatUse, &GeoIdentityTransform);

    lefSourceUse.cu_id = StrDup((char **)NULL, "Source cell");
    lefSourceUse.cu_expandMask = CU_DESCEND_ALL;
    lefSourceUse.cu_def = def;
    lefSourceUse.cu_parent = (CellDef *)NULL;
    lefSourceUse.cu_xlo = 0;
    lefSourceUse.cu_ylo = 0;
    lefSourceUse.cu_xhi = 0;
    lefSourceUse.cu_yhi = 0;
    lefSourceUse.cu_xsep = 0;
    lefSourceUse.cu_ysep = 0;
    lefSourceUse.cu_client = (ClientData)CLIENTDEFAULT;
    DBSetTrans(&lefSourceUse, &GeoIdentityTransform);

    scx.scx_use = &lefSourceUse;
    scx.scx_trans = GeoIdentityTransform;
    scx.scx_area = def->cd_bbox;
    DBCellCopyAllPaint(&scx, &DBAllButSpaceAndDRCBits, CU_DESCEND_ALL, &lefFlatUse);

    /* Reset scx to point to the flattened use */
    scx.scx_use = &lefFlatUse;

    /* Set up client record. */

    lc.file = f;
    lc.oscale = scale;
    // lc.lefMagicMap = defMakeInverseLayerMap(LAYER_MAP_NO_VIAS);
    lc.lefMagicMap = defMakeInverseLayerMap(LAYER_MAP_VIAS);
    lc.lastType = TT_SPACE;
    lc.lefFlat = lefFlatDef;

    TxPrintf("Diagnostic:  Scale value is %f\n", lc.oscale);

    /* Which layers are routing layers are defined in the tech file.	*/

    TTMaskZero(&lc.rmask);
    TTMaskZero(&boundmask);
    TTMaskZero(&lmask);
    TTMaskZero(&wmask);
    pmask = 0;

    /* Any layer which has a port label attached to it should by	*/
    /* necessity be considered a routing layer.	 Usually this will not	*/
    /* add anything to the mask already created.			*/

    for (lab = def->cd_labels; lab != NULL; lab = lab->lab_next)
	if (lab->lab_flags & PORT_DIR_MASK)
	    TTMaskSetType(&lc.rmask, lab->lab_type);

    HashStartSearch(&hs);
    while ((he = HashNext(&LefInfo, &hs)))
    {
	lefLayer *lefl = (lefLayer *)HashGetValue(he);
	if (lefl && (lefl->lefClass == CLASS_ROUTE || lefl->lefClass == CLASS_VIA
		    || (domaster && lefl->lefClass == CLASS_MASTER)))
	{
	    if (lefl->type != -1)
	    {
		TTMaskSetType(&lc.rmask, lefl->type);
		if (DBIsContact(lefl->type))
		{
		    lrmask = DBResidueMask(lefl->type);
		    TTMaskSetMask(&lc.rmask, lrmask);
		}
		if ((lefl->lefClass == CLASS_ROUTE) && (lefl->obsType != -1))
		    TTMaskSetType(&lmask, lefl->type);
		else if (lefl->lefClass == CLASS_MASTER)
		{
		    /* This is something of a hack. . .  Record MASTERSLICE layers
		     * that are not substrate (e.g., "nwell" but not "pwell").  These
		     * will be used to paint obstructions on the plane of the
		     * masterslice layer.  There may be better solutions to this.
		     */
		    if (ExtCurStyle != NULL)
			if (!TTMaskHasType(&ExtCurStyle->exts_globSubstrateTypes, lefl->type))
			    TTMaskSetType(&wmask, lefl->type);
		}
	    }
	    if (lefl->obsType != -1)
		TTMaskSetType(&lc.rmask, lefl->obsType);

	    if (domaster && lefl->lefClass == CLASS_MASTER)
		pmask |= DBTypePlaneMaskTbl[lefl->type];
	}

	if (lefl && (lefl->lefClass == CLASS_BOUND))
	    if (lefl->type != -1)
		TTMaskSetType(&boundmask, lefl->type);
    }

    /* Gate and diff types are determined from the extraction style */
    ExtGetGateTypesMask(&gatetypemask);
    ExtGetDiffTypesMask(&difftypemask);

    /* NOTE:  This routine corresponds to Envisia LEF/DEF Language	*/
    /* Reference version 5.3 (May 31, 2000)				*/

    /* Macro header information (to be completed) */

    fprintf(f, "MACRO %s\n", def->cd_name);

    /* LEF data is stored in the "cd_props" hash table.  If the hash	*/
    /* table is NULL or a specific property undefined, then the LEF	*/
    /* value takes the default.  Generally, LEF properties which have	*/
    /* default values are optional, so in this case we will leave those	*/
    /* entries blank.							*/

    propvalue = DBPropGetString(def, "LEFclass", &propfound);
    if (propfound)
    {
	fprintf(f, IN0 "CLASS %s ;\n", propvalue);
	class = propvalue;
    }
    else
    {
	/* Needs a class of some kind.  Use BLOCK as default if not defined */
	fprintf(f, IN0 "CLASS BLOCK ;\n");
    }

    fprintf(f, IN0 "FOREIGN %s ;\n", def->cd_name);

    /* If a boundary class was declared in the LEF section, then use	*/
    /* that layer type to define the boundary.  Otherwise, the cell	*/
    /* boundary is defined by the magic database.  If the boundary	*/
    /* class is used, and the boundary layer corner is not on the	*/
    /* origin, then shift all geometry by the difference.		*/

    if (!TTMaskIsZero(&boundmask))
    {
	boundary.r_xbot = boundary.r_xtop = 0;
	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	    DBSrPaintArea((Tile *)NULL, lefFlatUse.cu_def->cd_planes[pNum],
			&TiPlaneRect, &boundmask, lefGetBound,
			(ClientData)(&boundary));
    }
    else
	boundary = def->cd_bbox;

    /* If a bounding box has been declared with the FIXED_BBOX property	*/
    /* then it takes precedence over def->cd_bbox.			*/

    if (def->cd_flags & CDFIXEDBBOX)
    {
	PropertyRecord *proprec;
	bool found;

	proprec = DBPropGet(def, "FIXED_BBOX", &found);
	if (found)
	{
	    if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
			(proprec->prop_len == 4))
	    {
		boundary.r_xbot = proprec->prop_value.prop_integer[0];
		boundary.r_ybot = proprec->prop_value.prop_integer[1];
		boundary.r_xtop = proprec->prop_value.prop_integer[2];
		boundary.r_ytop = proprec->prop_value.prop_integer[3];
	    }
	}
    }

    /* Check if (boundry less setback) is degenerate.  If so, then	*/
    /* there is no effect of the "-hide" option.			*/
    if (setback > 0)
    {
	if ((boundary.r_xtop - boundary.r_xbot) < (2 * setback)) setback = -1;
	if ((boundary.r_ytop - boundary.r_ybot) < (2 * setback)) setback = -1;
    }
    lc.boundary = boundary;

    /* Write position and size information */
    /* Note:  Using "0.0 - X" prevents fprintf from generating "negative    */
    /* zeros" in the output.						    */

    fprintf(f, IN0 "ORIGIN " POINT " ;\n",
		lefPrint(leffmt[0], 0.0 - lc.oscale * (float)boundary.r_xbot),
		lefPrint(leffmt[1], 0.0 - lc.oscale * (float)boundary.r_ybot));

    fprintf(f, IN0 "SIZE " FP " BY " FP " ;\n",
		lefPrint(leffmt[0], lc.oscale * (float)(boundary.r_xtop
				- boundary.r_xbot)),
		lefPrint(leffmt[1], lc.oscale * (float)(boundary.r_ytop
				- boundary.r_ybot)));

    lc.origin.p_x = 0;
    lc.origin.p_y = 0;

    propvalue = DBPropGetString(def, "LEFsymmetry", &propfound);
    if (propfound)
	fprintf(f, IN0 "SYMMETRY %s ;\n", propvalue);

    propvalue = DBPropGetString(def, "LEFsite", &propfound);
    if (propfound)
	fprintf(f, IN0 "SITE %s ;\n", propvalue);

    /* Generate cell for yanking obstructions */

    lc.lefYank = DBCellLookDef("__lefYank__");
    if (lc.lefYank == (CellDef *)NULL)
    lc.lefYank = DBCellNewDef("__lefYank__");

    DBCellSetAvail(lc.lefYank);
    lc.lefYank->cd_flags |= CDINTERNAL;

    /* List of pins (ports) (to be refined?) */

    lc.lefMode = LEF_MODE_PORT;
    lc.numWrites = 0;

    /* Determine the maximum port number, then output ports in order */
    maxport = -1;
    curport = 0;
    for (lab = def->cd_labels; lab != NULL; lab = lab->lab_next)
	if (lab->lab_flags & PORT_DIR_MASK)
	{
	    curport++;
	    idx = (int)lab->lab_port;
	    if (idx > maxport)
		maxport = idx;
	}

    if (maxport < 0) lab = def->cd_labels;

    /* Work through pins in port order, if defined, otherwise	*/
    /* in order of the label list.				*/

    for (idx = 0; idx < ((maxport < 0) ? curport : maxport + 1); idx++)
    {
	if (maxport >= 0)
	{
	    for (lab = def->cd_labels; lab != NULL; lab = lab->lab_next)
		if (lab->lab_flags & PORT_DIR_MASK)
		    if (!(lab->lab_flags & PORT_VISITED))
			if (lab->lab_port == idx)
			    break;
	}
	else
	    while (lab && !(lab->lab_flags & PORT_DIR_MASK)) lab = lab->lab_next;

	if (lab == NULL) continue;	/* Happens if indexes are skipped */

	/* Ignore ports which we have already visited (shouldn't happen	*/
	/* unless ports are shorted together).				*/

	if (lab->lab_flags & PORT_VISITED) continue;

	/* Query pin geometry for SHAPE (to be done?) */

	/* Generate port layout geometry using SimSrConnect()		*/
	/* (through the call to SelectNet())				*/
	/*								*/
	/* Selects all electrically-connected material into the		*/
	/* select def.  Output all the layers and geometries of		*/
	/* the select def.						*/
	/*								*/
	/* We use SimSrConnect() and not DBSrConnect() because		*/
	/* SimSrConnect() leaves "marks" (tile->ti_client = 1)		*/
	/* which allows us to later search through all tiles for	*/
	/* anything that is not connected to a port, and generate	*/
	/* an "obstruction" record for it.				*/
	/*								*/
	/* Note: Use DBIsContact() to check if the layer is a VIA.	*/
	/* Presently, I am treating contacts like any other layer.	*/

	lc.needHeader = TRUE;
	reflab = lab;

	while (lab != NULL)
	{
	    int antgatearea, antdiffarea;
	    linkedNetName *lnn;
	    bool ignored;

	    labr = lab->lab_rect;

	    /* Deal with degenerate (line or point) labels	*/
	    /* by growing by 1 in each direction.		*/

	    if (labr.r_xtop - labr.r_xbot == 0)
	    {
		labr.r_xtop++;
		labr.r_xbot--;
	    }
	    if (labr.r_ytop - labr.r_ybot == 0)
	    {
		labr.r_ytop++;
		labr.r_ybot--;
	    }

	    // Avoid errors caused by labels attached to space or
	    // various technology file issues.
	    TTMaskClearType(&lc.rmask, TT_SPACE);

	    scx.scx_area = labr;
	    SelectClear();

	    ignored = FALSE;

	    // Ports that have been flagged as power or ground should not be
	    // checked for antenna diffusion and gate area.

	    if ((lab->lab_flags & PORT_DIR_MASK) != 0)
		if (((lab->lab_flags & PORT_USE_MASK) == PORT_USE_POWER) ||
			((lab->lab_flags & PORT_USE_MASK) == PORT_USE_GROUND))
		    ignored = TRUE;

	    // Check for net names to ignore for antenna checks.
	    if (!ignored)
		for (lnn = lefIgnoreNets; lnn; lnn = lnn->lnn_next)
		    if (!strcmp(lnn->lnn_name, lab->lab_text) ||
				!strcmp(lnn->lnn_name, "*"))
			ignored = TRUE;

	    if (!ignored || (setback != 0))
		SelectNet(&scx, lab->lab_type, 0, NULL, FALSE);

	    // Search for gate and diff types and accumulate antenna
	    // areas.  For gates, check for all gate types tied to
	    // devices with MOSFET types (including "msubcircuit", etc.).
	    // For diffusion, use the types declared in the "tiedown"
	    // statement in the extract section of the techfile.

	    antgatearea = 0;
	    if (!ignored)
		for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
		{
		    DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
			    &TiPlaneRect, &gatetypemask,
			    lefAccumulateArea, (ClientData) &antgatearea);
		    // Stop after first plane with geometry to avoid double-counting
		    // contacts.
		    if (antgatearea > 0) break;
		}

	    antdiffarea = 0;
	    if (!ignored)
		for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
		{
		    DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
			    &TiPlaneRect, &difftypemask,
			    lefAccumulateArea, (ClientData) &antdiffarea);
		    // Stop after first plane with geometry to avoid double-counting
		    // contacts.
		    if (antdiffarea > 0) break;
		}

	    if (setback == 0)
	    {
		Rect carea;
		labelLinkedList *newlll;

		/* SelectClear() requires SelectRootDef be non-NULL, although
		 * this might be an error in SelectClear(), since SelectClear()
		 * clears the selection, not the source.
		 */
		if (SelectRootDef == NULL) SelectRootDef = lefFlatDef;
	    	SelectClear();
		if (pinonly == 0)
		    carea = labr;
		else
		{
		    scx.scx_area = labr;
		    SelectChunk(&scx, lab->lab_type, 0, &carea, FALSE);
		    if (GEO_RECTNULL(&carea))
		    {
			/* In the flattened cell, any connected layer
			 * could be underneath the label.
			 */
			TileType tt;
			for (tt = TT_TECHDEPBASE; tt < DBNumTypes; tt++)
			{
			    if (tt == lab->lab_type) continue;
			    if (DBConnectsTo(tt, lab->lab_type))
			    {
				scx.scx_area = labr;
				SelectChunk(&scx, tt, 0, &carea, FALSE);
				if (!GEO_RECTNULL(&carea))
				    break;
			    }
			}
			if (tt == DBNumTypes)
			    carea = labr;
		    }

		    if ((pinonly > 0) && (!GEO_RECTNULL(&carea)))
		    {
			Rect psetback;
			GEO_EXPAND(&boundary, -pinonly, &psetback);
			SelRemoveArea(&psetback, &DBAllButSpaceAndDRCBits, NULL);
		    }
		}

		/* Note that a sticky label could be placed over multiple   */
		/* tile types, which would cause SelectChunk to fail.  So   */
		/* always paint the label type into the label area in	    */
		/* SelectDef.						    */

		pNum = DBPlane(lab->lab_type);
		if (pNum >= 0)
		    DBPaintPlane(SelectDef->cd_planes[pNum], &carea,
				DBStdPaintTbl(lab->lab_type, pNum),
				(PaintUndoInfo *) NULL);

		/* Remember this area since it's going to get erased */
		newlll = (labelLinkedList *)mallocMagic(sizeof(labelLinkedList));
		newlll->lll_label = lab;
		newlll->lll_area = carea;
		newlll->lll_next = lll;
		lll = newlll;
	    }
	    else if (setback > 0)
	    {
		Rect carea;

		/* For -hide with setback, select the entire net and then   */
		/* remove the part inside the setback area.		    */

		GEO_EXPAND(&boundary, -setback, &carea);
		SelRemoveArea(&carea, &DBAllButSpaceAndDRCBits, NULL);

		/* Apply any additional setback from the "-pinonly" option */
		if (pinonly > setback)
		{
		    Rect psetback;
		    GEO_EXPAND(&boundary, -pinonly, &psetback);
		    SelRemoveArea(&psetback, &DBAllButSpaceAndDRCBits, NULL);
		}

		/* Paint over the label area so that labels do not simply   */
		/* disappear by being inside the setback area.		    */

		pNum = DBPlane(lab->lab_type);
		if (pNum >= 0) // ignore labels in space
		    DBPaintPlane(SelectDef->cd_planes[pNum], &labr,
				DBStdPaintTbl(lab->lab_type, pNum),
				(PaintUndoInfo *) NULL);
	    }
	    else
	    {
		/* Apply any pin setback */
		if (pinonly >= 0)
		{
		    Rect psetback;
		    GEO_EXPAND(&boundary, -pinonly, &psetback);
		    SelRemoveArea(&psetback, &DBAllButSpaceAndDRCBits, NULL);

		    /* Paint over the label area so that labels do not simply   */
		    /* disappear by being inside the setback area.		*/

		    pNum = DBPlane(lab->lab_type);
		    if (pNum >= 0) // ignore labels in space
			DBPaintPlane(SelectDef->cd_planes[pNum], &labr,
				DBStdPaintTbl(lab->lab_type, pNum),
				(PaintUndoInfo *) NULL);
		}
	    }

	    if (toplayer)
	    {
		for (pTop = DBNumPlanes - 1; pTop >= PL_TECHDEPBASE; pTop--)
		{
		    if (DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pTop],
			    &TiPlaneRect, &DBAllButSpaceAndDRCBits,
			    lefFindTopmost, (ClientData)NULL) == 1)
			break;
		}
	    }

	    // For all geometry in the selection, write LEF records,
	    // and mark the corresponding tiles in lefFlatDef as
	    // visited.

	    lc.numWrites = 0;
	    lc.lastType = TT_SPACE;
	    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	    {
		/* Option to output only the topmost layer of a network	*/
		/* as PIN geometry.  All layers below it are considered	*/
		/* obstructions.  Masterslice layers are considered an	*/
		/* exception, as they are often needed for ensuring	*/
		/* connectivity between power supply and wells.		*/

		if (toplayer && (pNum != pTop))
		{
		    if (domaster && (pmask != 0))
		    {
			if (!PlaneMaskHasPlane(pmask, pNum))
			    continue;
		    }
		    else continue;
		}

		lc.pNum = pNum;
		DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
			&TiPlaneRect, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);

		if (lc.needHeader && DBSrPaintArea((Tile *)NULL,
			lc.lefYank->cd_planes[pNum], &TiPlaneRect, &lc.rmask,
	    		lefWriteGeometry, (ClientData) &lc) == 1)
		{
		    /* There is something to write, so write the header	    */
		    /* before running the search again.			    */

		    ispwrrail = LefWritePinHeader(f, lab);
		    if (ispwrrail == FALSE)
		    {
			if (antgatearea > 0)
			    fprintf(f, IN1 "ANTENNAGATEAREA %f ;\n",
				    lc.oscale * lc.oscale * (float)antgatearea);
			if (antdiffarea > 0)
			    fprintf(f, IN1 "ANTENNADIFFAREA %f ;\n",
				    lc.oscale * lc.oscale * (float)antdiffarea);
		    }
		    lc.needHeader = FALSE;
		}

		lefWritePlane(&lc);

		DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
			&TiPlaneRect, &DBAllButSpaceAndDRCBits,
			lefEraseGeometry, (ClientData) &lc);

		/* Second round yank & write, for contacts only */

	        lc.lefMode = LEF_MODE_CONTACT;
		DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
			&TiPlaneRect, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);

		DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
	    		&TiPlaneRect, &lc.rmask,
	    		lefWriteGeometry, (ClientData) &lc);
	        lc.lefMode = LEF_MODE_PORT;
	    }

	    /* Check if any other ports are already contained in this selection.    */
	    /* If so, mark them as visited.  Use lefFindTopmost(), which is just a  */
	    /* routine that stops the search by returning 1 when something is found */

	    for (tlab = lab->lab_next; tlab != (Label *)NULL; tlab = tlab->lab_next)
		if (tlab->lab_flags & PORT_DIR_MASK)
		    if (!(tlab->lab_flags & PORT_VISITED))
			if (tlab->lab_port == idx)
			{
			    TileTypeBitMask lmask, smask;
			    TTMaskSetOnlyType(&lmask, tlab->lab_type);

			    /* If label is a "sticky" label, then contacts with the */
			    /* type as residue must be added to the layer mask.	    */
			    if (tlab->lab_flags & LABEL_STICKY)
			    {
				for (ttype = TT_TECHDEPBASE; ttype < DBNumTypes; ttype++)
				{
				    if (DBIsContact(ttype))
				    {
					DBFullResidueMask(ttype, &smask);
					if (TTMaskHasType(&smask, tlab->lab_type))
					    TTMaskSetType(&lmask, ttype);
				    }
				}
			    }

			    pNum = DBPlane(tlab->lab_type);
			    if (DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
				    &tlab->lab_rect, &lmask,
				    lefFindTopmost, (ClientData)NULL))
				tlab->lab_flags |= PORT_VISITED;

			    /* For the "toplayer" option, ports on lower layers will not be */
			    /* in the yank buffer but will still be in the selection.	    */
			    else if (toplayer)
				if (DBSrPaintArea((Tile *)NULL, SelectDef->cd_planes[pNum],
					    &tlab->lab_rect, &lmask,
					    lefFindTopmost, (ClientData)NULL))
				    tlab->lab_flags |= PORT_VISITED;
			}

	    DBCellClearDef(lc.lefYank);
	    lab->lab_flags |= PORT_VISITED;

	    /* Check if any other unvisited ports belong to this pin */

	    for (; lab != NULL; lab = lab->lab_next)
		if (lab->lab_flags & PORT_DIR_MASK)
		    if (!(lab->lab_flags & PORT_VISITED))
			if (lab->lab_port == idx)
			    break;

	    if (lc.numWrites > 0)
		fprintf(f, IN1 "END\n");	/* end of port geometries */
	    lc.numWrites = 0;
	}

	LEFtext = MakeLegalLEFSyntax(reflab->lab_text);
	if (lc.needHeader == FALSE)
	    fprintf(f, IN0 "END %s\n", reflab->lab_text);	/* end of pin */
	if (LEFtext != reflab->lab_text) freeMagic(LEFtext);

	if (maxport >= 0)
	{
	    /* Sanity check to see if port number is a duplicate.  ONLY */
	    /* flag this if the other index has a different text, as it	*/
	    /* is perfectly legal to have multiple ports with the same	*/
	    /* name and index.						*/

	    for (tlab = reflab->lab_next; tlab != NULL; tlab = tlab->lab_next)
	    {
		if (tlab->lab_flags & PORT_DIR_MASK)
		    if (tlab->lab_port == idx)
			if (strcmp(reflab->lab_text, tlab->lab_text))
			{
			    TxError("Index %d is used for ports \"%s\" and \"%s\"\n",
					idx, reflab->lab_text, tlab->lab_text);
			    idx--;
			}
	    }
	}
	else
	    lab = reflab->lab_next;
    }

    /* Clear all PORT_VISITED bits in labels */
    for (lab = def->cd_labels; lab != NULL; lab = lab->lab_next)
	if (lab->lab_flags & PORT_DIR_MASK)
	    lab->lab_flags &= ~(PORT_VISITED);

    /* List of routing obstructions */

    lc.lefMode = LEF_MODE_OBSTRUCT;
    lc.lastType = TT_SPACE;
    lc.needHeader = FALSE;

    /* Restrict to routing and masterslice planes only */

    if (setback >= 0)
    {
	/* If details of the cell are to be hidden, then first paint	*/
	/* all route layers with an obstruction rectangle the size of	*/
	/* the cell bounding box.  Then recompute the label chunk	*/
	/* regions used above to write the ports, expand each chunk by	*/
	/* the route metal spacing width, and erase that area from the	*/
	/* obstruction.	 For the obstruction boundary, find the extent	*/
	/* of paint on the layer, not the LEF macro boundary, since	*/
	/* paint may extend beyond the boundary, and sometimes the	*/
	/* boundary may extend beyond the paint.  To be done:  make	*/
	/* sure that every pin has a legal path to the outside of the	*/
	/* cell.  Otherwise, this routine can block internal pins.	*/

	Rect layerBound, manualBound;
	labelLinkedList *thislll;
	bool propfound;
	PropertyRecord *proprec;

	/* If there is a property OBS_BBOX, then use the value of the	*/
	/* defined box to set the minimum hidden area.  This will still	*/
	/* get clipped to the setback.					*/

	proprec = DBPropGet(def, "OBS_BBOX", &propfound);
	if (propfound)
	{
	    if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
			(proprec->prop_len == 4))
	    {
		manualBound.r_xbot = proprec->prop_value.prop_integer[0];
		manualBound.r_ybot = proprec->prop_value.prop_integer[1];
		manualBound.r_xtop = proprec->prop_value.prop_integer[2];
		manualBound.r_ytop = proprec->prop_value.prop_integer[3];
	    }
	    else
	    {
		TxError("Improper values for obstruction bounding box "
				"OBS_BBOX property");
	    	manualBound = GeoNullRect;
	    }
	}
	else
	    manualBound = GeoNullRect;

	for (ttype = TT_TECHDEPBASE; ttype < DBNumTypes; ttype++)
	    if (TTMaskHasType(&lmask, ttype) || TTMaskHasType(&wmask, ttype))
	    {
		Rect r;
		layerBound = GeoNullRect;
		for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
		    if (TTMaskHasType(&DBPlaneTypes[pNum], ttype))
		    {
			DBSrPaintArea((Tile *)NULL, lefFlatUse.cu_def->cd_planes[pNum],
				&TiPlaneRect, &DBAllButSpaceAndDRCBits,
				lefGetBound, (ClientData)(&layerBound));

			/* Add any manual boundary if there is any	*/
			/* material at all in the cell on this plane.	*/
			if (!GEO_RECTNULL(&manualBound))
			    if (DBSrPaintArea((Tile *)NULL, def->cd_planes[pNum],
					&TiPlaneRect, &DBAllButSpaceAndDRCBits,
					lefHasPaint, (ClientData)NULL) == 1)
				GeoInclude(&manualBound, &layerBound);
		    }

		/* Clip layerBound to setback boundary */
		GEO_EXPAND(&boundary, -setback, &r);
		GeoClip(&layerBound, &r);

		if (!GEO_RECTNULL(&layerBound))
		    DBPaint(lc.lefYank, &layerBound, ttype);
	    }

	free_magic1_t mm1 = freeMagic1_init();
	for (thislll = lll; thislll; thislll = thislll->lll_next)
	{
	    int mspace;

	    lab = thislll->lll_label;

	    /* Look for wide spacing rules.  If there are no wide spacing   */
	    /* rules, then fall back on the default spacing rule.	    */
	    mspace = DRCGetDefaultWideLayerSpacing(lab->lab_type, (int)1E6);
	    if (mspace == 0)
		mspace = DRCGetDefaultLayerSpacing(lab->lab_type, lab->lab_type);

	    thislll->lll_area.r_xbot -= mspace;
	    thislll->lll_area.r_ybot -= mspace;
	    thislll->lll_area.r_xtop += mspace;
	    thislll->lll_area.r_ytop += mspace;

	    DBErase(lc.lefYank, &thislll->lll_area, lab->lab_type);
	    freeMagic1(&mm1, thislll);
	}
	freeMagic1_end(&mm1);

	if (setback >= 0)
	{
	    /* For -hide with setback, yank everything in the area outside  */
	    /* the setback.						    */

	    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	    {
		Rect r;
		lc.pNum = pNum;

		r = def->cd_bbox;
		r.r_ytop = boundary.r_ybot + setback;
		DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);
		r = def->cd_bbox;
		r.r_ybot = boundary.r_ytop - setback;
		DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);
		r = def->cd_bbox;
		r.r_ybot = boundary.r_ybot + setback;
		r.r_ytop = boundary.r_ytop - setback;
		r.r_xtop = boundary.r_xbot + setback;
		DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);
		r = def->cd_bbox;
		r.r_ybot = boundary.r_ybot + setback;
		r.r_ytop = boundary.r_ytop - setback;
		r.r_xbot = boundary.r_xtop - setback;
		DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);
	    }
	}
    }
    else
    {
	for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	{
	    lc.pNum = pNum;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&TiPlaneRect, &DBAllButSpaceAndDRCBits,
			lefYankGeometry, (ClientData) &lc);
	}
    }

    /* Write all the geometry just generated */

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	lc.pNum = pNum;
	lefWritePlane(&lc);

	/* Additional yank & write for contacts (although ignore contacts for -hide) */
	if (setback < 0)
	{
	    lc.lefMode = LEF_MODE_OBS_CONTACT;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&TiPlaneRect, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);
	    DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
			&TiPlaneRect, &lc.rmask,
			lefWriteGeometry, (ClientData) &lc);
	    lc.lefMode = LEF_MODE_OBSTRUCT;
	}
	else if (setback > 0)
	{
	    Rect r;

	    /* Apply only to area outside setback. */
	    lc.lefMode = LEF_MODE_OBS_CONTACT;

	    r = def->cd_bbox;
	    r.r_ytop = boundary.r_ybot + setback;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);
	    DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
			&r, &lc.rmask, lefWriteGeometry, (ClientData) &lc);

	    r = def->cd_bbox;
	    r.r_ybot = boundary.r_ytop - setback;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);
	    DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
			&r, &lc.rmask, lefWriteGeometry, (ClientData) &lc);
	    
	    r = def->cd_bbox;
	    r.r_ybot = boundary.r_ybot + setback;
	    r.r_ytop = boundary.r_ytop - setback;
	    r.r_xtop = boundary.r_xbot + setback;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);
	    DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
			&r, &lc.rmask, lefWriteGeometry, (ClientData) &lc);

	    r = def->cd_bbox;
	    r.r_ybot = boundary.r_ybot + setback;
	    r.r_ytop = boundary.r_ytop - setback;
	    r.r_xbot = boundary.r_xtop - setback;
	    DBSrPaintArea((Tile *)NULL, lefFlatDef->cd_planes[pNum],
			&r, &DBAllButSpaceAndDRCBits,
			lefYankContacts, (ClientData) &lc);
	    DBSrPaintArea((Tile *)NULL, lc.lefYank->cd_planes[pNum],
			&r, &lc.rmask, lefWriteGeometry, (ClientData) &lc);

	    lc.lefMode = LEF_MODE_OBSTRUCT;
	}
    }

    if (lc.numWrites > 0)
	fprintf(f, IN0 "END\n");	/* end of obstruction geometries */

    /* If there are any properties saved in LEFproperties, write them out */

    propvalue = DBPropGetString(def, "LEFproperties", &propfound);
    if (propfound)
    {
	char *delim;
	char *propfind = propvalue;
	bool endfound = FALSE;

	/* Properties are in space-separated key:value pairs.	*/
	/* The value is in quotes and may contain spaces.	*/
	/* One PROPERTY line is written per key:value pair.	*/

	while (*propfind != '\0')
	{
	    char dsave;

	    delim = propfind;
	    while (*delim != ' ' && *delim != '\0') delim++;
	    if (*delim == '\0') break;
	    while (*delim == ' ' && *delim != '\0') delim++;
	    if (*delim == '\0') break;
	    if (*delim == '\"')
	    {
		delim++;
		while (*delim != '\"' && *delim != '\0') delim++;
		if (*delim == '\0') break;
		delim++;
	    }
	    else
		while (*delim != ' ' && *delim != '\0') delim++;

	    if (*delim == '\0') endfound = TRUE;
	    dsave = *delim;
	    *delim = '\0';
	    fprintf(f, IN0 "PROPERTY %s ;\n", propfind);
	    *delim = dsave;
	    if (endfound) break;
	    while (*delim == ' ' && *delim != '\0') delim++;
	    propfind = delim;
	}
    }

    fprintf(f, "END %s\n", def->cd_name);	/* end of macro */

    SigDisableInterrupts();
    freeMagic(lc.lefMagicMap);
    DBCellClearDef(lc.lefYank);
    DBCellClearDef(lefFlatDef);
    freeMagic(lefSourceUse.cu_id);
    freeMagic(lefFlatUse.cu_id);
    SelectClear();
    SigEnableInterrupts();

    UndoEnable();
}

/*
 *------------------------------------------------------------
 *
 * lefGetSites ---
 *
 *	Pull SITE instances from multiple cells into a list of
 *	unique entries to be written to the LEF header of an
 *	output LEF file.
 *
 *------------------------------------------------------------
 */
int
lefGetSites(
    ClientData stackItem,
    int i,
    ClientData clientData)
{
    CellDef *def = (CellDef *)stackItem;
    HashTable *lefSiteTbl = (HashTable *)clientData;
    HashEntry *he;
    bool propfound;
    char *propvalue;

    propvalue = DBPropGetString(def, "LEFsite", &propfound);
    if (propfound)
	he = HashFind(lefSiteTbl, propvalue); /* FIXME return value not used from call to function with no side-effects (reevaluate this entire func purpose?) */

    return 0;
}

/*
 *------------------------------------------------------------
 *
 * lefGetProperties ---
 *
 *	Pull property definitions from multiple cells into
 *	a list of unique entries to be written to the
 *	PROPERTYDEFINITIONS block in an output LEF file.
 *
 *------------------------------------------------------------
 */
int
lefGetProperties(
    ClientData stackItem,
    int i,
    ClientData clientData)
{
    CellDef *def = (CellDef *)stackItem;
    HashTable *lefPropTbl = (HashTable *)clientData;
    HashEntry *he;
    bool propfound;
    char *propvalue;

    propvalue = DBPropGetString(def, "LEFproperties", &propfound);
    if (propfound)
    {
	char *key;
	char *psrch;
	char *value;

	psrch = propvalue;
	while (*psrch != '\0')
	{
	    key = psrch;
	    while (*psrch != ' ' && *psrch != '\0') psrch++;
	    if (*psrch == '\0') break;
	    *psrch = '\0';
	    he = HashFind(lefPropTbl, key); /* FIXME return value not used from call to function with no side-effects */

	    /* Potentially to do:  Handle INT and REAL types */
	    /* For now, only STRING properties are handled.  */

	    *psrch = ' ';
	    psrch++;
	    while (*psrch == ' ' && *psrch != '\0') psrch++;
	    value = psrch;
	    if (*psrch == '\0') break;
	    if (*psrch == '\"')
	    {
		psrch++;
		while (*psrch != '\"' && *psrch != '\0') psrch++;
		if (*psrch == '\0') break;
		psrch++;
	    }
	    else
	    {
		psrch++;
		while (*psrch != ' ' && *psrch != '\0') psrch++;
	    }
	    if (*psrch == '\0') break;
	    psrch++;
	}
    }
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * LefWriteAll --
 *
 *	Write LEF-format output for each cell, beginning with
 *	the top-level cell use "rootUse".
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes a .lef file to disk.
 *
 *------------------------------------------------------------
 */

void
LefWriteAll(
    CellUse *rootUse,
    bool writeTopCell,
    bool lefTech,
    int lefHide,
    int lefPinOnly,
    bool lefTopLayer,
    bool lefDoMaster,
    bool recurse)
{
    HashTable propHashTbl, siteHashTbl;
    CellDef *def, *rootdef, *err_def;
    FILE *f;
    char *filename;
    float scale = CIFGetOutputScale(1000);	/* conversion to microns */

    rootdef = rootUse->cu_def;

    /* Make sure the entire subtree is read in */
    err_def = DBCellReadArea(rootUse, &rootdef->cd_bbox, TRUE);
    if (err_def != NULL)
    {
	TxError("Could not read entire subtree of the cell.\n");
	TxError("Failed on cell %s.\n", err_def->cd_name);
	return;
    }

    /* Fix up bounding boxes if they've changed */
    DBFixMismatch();

    /* Mark all defs as being unvisited */
    (void) DBCellSrDefs(0, lefDefInitFunc, (ClientData) 0);

    /* Recursively visit all defs in the tree and push on stack */
    /* If "recurse" is false, then only the children of the root use	*/
    /* are pushed (this is the default behavior).			*/
    lefDefStack = StackNew(100);
    if (writeTopCell)
	lefDefPushFunc(rootUse, (bool *)NULL);
    DBCellEnum(rootUse->cu_def, lefDefPushFunc, (ClientData)&recurse);

    /* Open the file for output */

    f = lefFileOpen(rootdef, (char *)NULL, ".lef", "w", &filename);

    TxPrintf("Generating LEF output %s for hierarchy rooted at cell %s:\n",
		filename, rootdef->cd_name);

    if (f == NULL)
    {
#ifdef MAGIC_WRAPPER
	TxError("Cannot open output file %s (%s).\n", filename,
		strerror(errno));
#else
	TxError("Cannot open output file: ");
	perror(filename);
#endif
	return;
    }

    /* For all cells, collect any properties */
    HashInit(&propHashTbl, 4, HT_STRINGKEYS);
    StackEnum(lefDefStack, lefGetProperties, &propHashTbl);

    /* For all cells, collect any sites */
    HashInit(&siteHashTbl, 4, HT_STRINGKEYS);
    StackEnum(lefDefStack, lefGetSites, &siteHashTbl);

    /* Now generate LEF output for all the cells we just found */

    lefWriteHeader(rootdef, f, lefTech, &propHashTbl, &siteHashTbl);

    HashKill(&propHashTbl);
    HashKill(&siteHashTbl);

    while ((def = (CellDef *) StackPop(lefDefStack)))
    {
	def->cd_client = (ClientData) 0;
	if (!SigInterruptPending)
	    lefWriteMacro(def, f, scale, lefHide, lefPinOnly, lefTopLayer, lefDoMaster);
    }

    /* End the LEF file */
    fprintf(f, "END LIBRARY\n\n");

    fclose(f);
    StackFree(lefDefStack);
}

/*
 * Function to initialize the client data field of all
 * cell defs, in preparation for generating LEF output
 * for a subtree rooted at a particular def.
 */

int
lefDefInitFunc(
    CellDef *def)
{
    def->cd_client = (ClientData) 0;
    return (0);
}

/*
 * Function to push each cell def on lefDefStack
 * if it hasn't already been pushed, and then recurse
 * on all that def's children.
 */

int
lefDefPushFunc(
    CellUse *use,
    bool *recurse)
{
    CellDef *def = use->cu_def;

    if (def->cd_client || (def->cd_flags & CDINTERNAL))
	return (0);

    def->cd_client = (ClientData) 1;
    StackPush((ClientData) def, lefDefStack);
    if (recurse && (*recurse))
	(void) DBCellEnum(def, lefDefPushFunc, (ClientData)recurse);
    return (0);
}

/*
 *------------------------------------------------------------
 *
 * LefWriteCell --
 *
 *	Write LEF-format output for the indicated cell.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes a single .lef file to disk.
 *
 *------------------------------------------------------------
 */

void
LefWriteCell(
    CellDef *def,		/* Cell being written */
    char *outName,		/* Name of output file, or NULL. */
    bool isRoot,		/* Is this the root cell? */
    bool lefTech,		/* Output layer information if TRUE */
    int  lefHide,		/* Hide detail other than pins if >= 0 */
    int  lefPinOnly,		/* Only generate pins on label areas */
    bool lefTopLayer,		/* Use only topmost layer of pin if TRUE */
    bool lefDoMaster)		/* Write masterslice layers if TRUE */
{
    char *filename;
    FILE *f;
    float scale = CIFGetOutputScale(1000);

    f = lefFileOpen(def, outName, ".lef", "w", &filename);

    TxPrintf("Generating LEF output %s for cell %s:\n", filename, def->cd_name);

    if (f == NULL)
    {
#ifdef MAGIC_WRAPPER
	TxError("Cannot open output file %s (%s).\n", filename,
		strerror(errno));
#else
	TxError("Cannot open output file: ");
	perror(filename);
#endif
	return;
    }

    if (isRoot)
    {
	HashTable propHashTbl, siteHashTbl;

	HashInit(&propHashTbl, 4, HT_STRINGKEYS);
	lefGetProperties((ClientData)def, 0, (ClientData)&propHashTbl);
	HashInit(&siteHashTbl, 4, HT_STRINGKEYS);
	lefGetSites((ClientData)def, 0, (ClientData)&siteHashTbl);
	lefWriteHeader(def, f, lefTech, &propHashTbl, &siteHashTbl);
	HashKill(&propHashTbl);
	HashKill(&siteHashTbl);
    }
    lefWriteMacro(def, f, scale, lefHide, lefPinOnly, lefTopLayer, lefDoMaster);

    /* End the LEF file */
    fprintf(f, "END LIBRARY\n\n");

    fclose(f);
}

