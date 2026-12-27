/*
 * defWrite.c --
 *
 * This module incorporates the LEF/DEF format for standard-cell place and
 * route.
 *
 *
 * Version 0.1 (June 9, 2004):  DEF output for layouts, to include netlist
 * from the extracted layout.
 *
 */

#ifndef lint
static const char rcsid[] __attribute__ ((unused)) = "$Header: /usr/cvsroot/magic-8.0/lef/defWrite.c,v 1.2 2008/02/10 19:30:21 tim Exp $";
#endif  /* not lint */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>   /* for roundf() and fabsf() functions */
#include <errno.h>
#include <unistd.h>

#include "tcltk/tclmagic.h"
#include "utils/magic.h"
#include "utils/geometry.h"
#include "tiles/tile.h"
#include "utils/hash.h"
#include "database/database.h"
#include "utils/tech.h"
#include "utils/malloc.h"
#include "utils/undo.h"
#include "cif/cif.h"
#include "extract/extractInt.h"	/* for ExtCurStyle definition */
#include "extflat/extflat.h"
#include "lef/lefInt.h"
#include "drc/drc.h"		/* for querying width, spacing rules */

/* C99 compat */
#include "utils/signals.h"
#include "textio/textio.h"

/*----------------------------------------------------------------------*/
/* Structures used by various routines					*/
/*----------------------------------------------------------------------*/

typedef struct {
   float	scale;
   FILE		*f;
   CellDef	*def;

   bool		found;		/* Geometry was found for the net */
   bool		first;		/* No route of the net was written yet */
   int		pass;		/* Which shapes to write (see below) */
   int		plane;		/* Plane being written */
   int		nsplit;		/* Number of split tiles approximated */

   LefMapping	*MagicToLefTbl;
   HashTable	*defViaTable;
   int		outcolumn;	/* Current column of output in file */
   unsigned char specialmode;	/* What nets to write as SPECIALNETS */
} DefData;

typedef struct {
   CellDef	*def;
   int		nlayers;
   const char	**baseNames;
   TileTypeBitMask *blockMasks;
   LinkedRect **blockData;
} DefObsData;

typedef struct {
   CellDef *def;
   float scale;
   int total;
   int plane;
   LefMapping *MagicToLefTbl;
   HashTable *defViaTable;	/* Vias by position */
   HashTable *defViaNames;	/* Vias by name */
} CViaData;

/* Values for "pass" in DefData.  Shapes are written in this order, so that
 * what is part of a wire does not get written again as something else.
 */

#define DEF_PASS_WIRES	0	/* Wires (of the default width in regular nets) */
#define DEF_PASS_WIDE	1	/* Wires of other widths in regular nets */
#define DEF_PASS_REST	2	/* Everything else */

/* Values for the client data of tiles in defRoutePlanes[] */

#define DEF_UNWRITTEN	CLIENTDEFAULT
#define DEF_WRITTEN	1

/* Size of a string holding a plane name and position (see defViaPosition()) */
#define DEF_POSSIZE	100

/* Planes holding the metal and the vias of one net.  The metal includes the
 * area of the vias, so that wires are not divided where there is a via.
 */

static Plane *defRoutePlanes[NP];
static Plane *defViaPlanes[NP];

/* Plane fracturing routine from the resis module (see resis/ResFract.c) */
extern int ResFracture(Plane *plane, Rect *rect, bool ties);

/*----------------------------------------------------------------------*/

/* Forward declarations */
const char *defGetType(TileType ttype, lefLayer **lefptr, bool do_vias);
int defYankViaFunc(Tile *tile, TileType dinfo, ClientData cdata);
int defCountViaFunc(Tile *tile, TileType dinfo, ClientData cdata);

/*----------------------------------------------------------------------*/


/*
 * ----------------------------------------------------------------------------
 *
 * defWriteHeader --
 *
 * This routine generates DEF header output for a cell or cell hierarchy.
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
defWriteHeader(
    CellDef *def,	/* Def for which to generate DEF output */
    FILE *f,		/* Output to this file */
    float oscale,
    int units)		/* Units for UNITS; could be derived from oscale */
{
    PropertyRecord *proprec;
    bool propfound;

    TxPrintf("Diagnostic:  Write DEF header for cell %s\n", def->cd_name);

    /* NOTE:  This routine corresponds to the LEF/DEF Language	*/
    /* Reference version 5.8.  RECT in the routes of regular nets	*/
    /* requires version 5.8.						*/

    fprintf(f, "VERSION 5.8 ;\n");
    fprintf(f, "   NAMESCASESENSITIVE ON ;\n");
    fprintf(f, "   DIVIDERCHAR \"/\" ;\n");

    /* Declare that buses are denoted with parentheses, since magic	*/
    /* uses brackets for arrays and instances.				*/
    fprintf(f, "   BUSBITCHARS \"()\" ;\n");

    /* Design name, taken from the cell def name */
    fprintf(f, "   DESIGN %s ;\n", def->cd_name);

    /* Technology name, taken from the magic tech file.			*/
    /* (which may not be a good idea. . .  may need a tech definition	*/
    /* in the tech file "lef" section to specifically name the LEF/DEF	*/
    /* technology).							*/
    fprintf(f, "   TECHNOLOGY %s ;\n", DBTechName);

    /* The DEF scalefactor (conversion to microns) is always 1000	*/
    /* (nanometers) unless overridden on the command line.		*/

    fprintf(f, "   UNITS DISTANCE MICRONS %d ;\n", units);

    /* For DIEAREA, use the FIXED_BBOX property if present.  Otherwise,	*/
    /* use the extents of geometry (CellDef bounding box)		*/

    proprec = DBPropGet(def, "FIXED_BBOX", &propfound);
    if (propfound)
    {
	Rect bbox;

	/* Die area, taken from the declared FIXED_BBOX.		*/
	if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
			(proprec->prop_len == 4))
	{
	    bbox.r_xbot = proprec->prop_value.prop_integer[0];
	    bbox.r_ybot = proprec->prop_value.prop_integer[1];
	    bbox.r_xtop = proprec->prop_value.prop_integer[2];
	    bbox.r_ytop = proprec->prop_value.prop_integer[3];

	     fprintf(f, "   DIEAREA ( %.10g %.10g ) ( %.10g %.10g ) ;\n",
			(float)bbox.r_xbot * oscale,
			(float)bbox.r_ybot * oscale,
			(float)bbox.r_xtop * oscale,
			(float)bbox.r_ytop * oscale);
	}
	else
	    propfound = FALSE;
    }

    if (!propfound)
    {
	/* Die area, taken from the cell def bounding box.		*/
	fprintf(f, "   DIEAREA ( %.10g %.10g ) ( %.10g %.10g ) ;\n",
		(float)def->cd_bbox.r_xbot * oscale,
		(float)def->cd_bbox.r_ybot * oscale,
		(float)def->cd_bbox.r_xtop * oscale,
		(float)def->cd_bbox.r_ytop * oscale);
    }

    fprintf(f, "\n");
}

/*
 *------------------------------------------------------------
 *
 * defTransPos --
 *
 *	Determine the DEF orientation of a specific magic
 *	transformation matrix.
 *
 * Results:
 *	The position, in DEF string format ("N" for north, etc.)
 *	This is a static string
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

const char *
defTransPos(
    Transform *t)
{
    static const char * const def_orient[] = {
	"N", "S", "E", "W", "FN", "FS", "FE", "FW"
    };

    bool ew;  /* east-or-west identifier */
    bool sw;  /* south-or-west identifier */
    bool flip;
    int pos = 0;

    ew = ((t->t_a == 0) && (t->t_e == 0)) ? TRUE : FALSE;
    if (ew)
    {
       flip = ((t->t_b * t->t_d) > 0) ? TRUE : FALSE;
       sw = (t->t_d > 0) ? TRUE : FALSE;
    }
    else
    {
       flip = ((t->t_a * t->t_e) < 0) ? TRUE : FALSE;
       sw = (t->t_e > 0) ? FALSE : TRUE;
    }

    if (flip) pos += 4;
    if (ew) pos += 2;
    if (sw) pos += 1;

    return def_orient[pos];
}

/*
 *------------------------------------------------------------
 *
 * defCountNets --
 *
 *	First-pass function to count the number of different
 *	nets used.  If "allSpecial" is TRUE, consider all
 *	geometry to be SPECIALNETS.
 *
 * Results:
 *	A NetCount structure holding the regular and special
 *	net totals upon completion.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

NetCount
defCountNets(
    CellDef *rootDef,
    bool allSpecial)
{
    NetCount total;
    int defnodeCount(EFNode *node, int res, EFCapValue cap, NetCount *total);

    total.regular = (allSpecial) ? -1 : 0;
    total.special = 0;
    total.blockages = 0;
    total.has_nets = TRUE;

    TxPrintf("Diagnostic:  Finding all nets in cell %s\n", rootDef->cd_name);
    TxPrintf("(This can take a while!)\n");

    /* Read in the extracted file */
    EFInit();

    /* There are no arguments for extflat, but we need to call the	*/
    /* routine to initialize a few things such as the search path.	*/
    EFArgs(0, NULL, NULL, NULL, NULL);

    EFScale = 0.0;	/* Allows EFScale to be set to the scale value	*/

    if (EFReadFile(rootDef->cd_name, TRUE, FALSE, TRUE, FALSE))
    {
	EFFlatBuild(rootDef->cd_name, EF_FLATNODES | EF_NOFLATSUBCKT);
        EFVisitNodes(defnodeCount, (ClientData)&total);
    }
    else
    {
	TxError("Warning:  Circuit has no .ext file;  no nets written.\n");
	TxError("Run extract on this circuit if you want nets in the output.\n");
	EFDone(NULL);
	total.has_nets = FALSE;
    }

    if (allSpecial) total.regular = 0;
    return total;
}

/* Callback function used by defCountNets */

int
defnodeCount(
    EFNode *node,
    int res,			/* not used */
    EFCapValue cap,		/* not used */
    NetCount *total)
{
    HierName *hierName;
    char *cp, clast;

    /* Ignore the substrate node if it is not connected to any routing */
    if (node->efnode_type == TT_SPACE)
	return 0;

    /* Ignore power and ground lines, which we will treat	*/
    /* as SPECIALNETS types.					*/

    hierName = (HierName *) node->efnode_name->efnn_hier;

    if (!(hierName->hn_parent))  /* Extra processing of top-level nodes */
    {
	char *pwr;
	cp = hierName->hn_name;
	clast = *(cp + strlen(cp) - 1);

	/* Global nodes are marked as "special nets" */
	if (clast == '!')
	    node->efnode_flags |= EF_SPECIAL;

#ifdef MAGIC_WRAPPER
	/* Check if name is defined in array "globals" */
	pwr = (char *)Tcl_GetVar2(magicinterp, "globals", cp, TCL_GLOBAL_ONLY);
	if (pwr)
	{
	    /* Diagnostic */
	    TxPrintf("Node %s is defined in the \"globals\" array\n", cp);
	    node->efnode_flags |= EF_SPECIAL;
	}

	/* Check against Tcl variables $VDD and $GND */
	pwr = (char *)Tcl_GetVar(magicinterp, "VDD", TCL_GLOBAL_ONLY);
	if (pwr && (!strcmp(cp, pwr)))
	{
	    /* Diagnostic */
	    TxPrintf("Node %s matches VDD variable definition!\n", cp);
	    node->efnode_flags |= EF_SPECIAL;
	}

	pwr = (char *)Tcl_GetVar(magicinterp, "GND", TCL_GLOBAL_ONLY);
	if (pwr && (!strcmp(cp, pwr)))
	{
	    /* Diagnostic */
	    TxPrintf("Node %s matches GND variable definition!\n", cp);
	    node->efnode_flags |= EF_SPECIAL;
	}

	/* If a node has not been marked as SPECIAL, does not connect	*/
	/* to a port, and does not have an internally-generated	name,	*/
	/* then mark it as "special".					*/
	if (!(node->efnode_flags & (EF_SPECIAL | EF_PORT)) &&
		(clast != '#'))
	    node->efnode_flags |= EF_SPECIAL;
#endif
    }

    if (total->regular < 0)
    {
	/* "allspecial" options:  all nets written as SPECIALNETS */

	if ((node->efnode_flags & EF_SPECIAL) || (node->efnode_flags & EF_PORT))
	    total->special++;
	else
	    total->blockages++;
    }
    else
    {
	/* We only count nodes having a port connection as "regular" nets */

	if (node->efnode_flags & EF_SPECIAL)
	    total->special++;
	else if (node->efnode_flags & EF_PORT)
	    total->regular++;
	else
	    total->blockages++;
    }

    return 0;	/* Keep going. . . */
}

/*
 * ----------------------------------------------------------------------------
 *
 * defHNsprintf --
 *
 * Create a hierarchical node name for the DEF output file..
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Changes the area pointed to by str
 *
 * ----------------------------------------------------------------------------
 */

void
defHNsprintf(
    char *str,
    const HierName *hierName,
    char divchar)
{
    const char *cp;
    char c;
    char *defHNsprintfPrefix(const HierName *hierName, char *str, char divchar);  /* Forward declaration */

    if (hierName->hn_parent) str = defHNsprintfPrefix(hierName->hn_parent, str,
		divchar);

    /* Make the name conform to valid LEF/DEF syntax.  This means	*/
    /* no pound signs or semicolons (which are illegal characters,	*/
    /* along with space and newline which won't be found in the 	*/
    /* magic name anyway), or dashes, asterisks, or percent signs	*/
    /* (which are interpreted as wildcard characters by LEF/DEF).	*/

    cp = hierName->hn_name;
    while ((c = *cp++))
    {
	switch (c)
	{
	    case '#':		/* Ignore---this is the final character */
				/* in internally-generated node names.	*/
		break;
	    case ';':
	    case '-':
	    case '*':
	    case '%':
		*str++ = '_';
		break;
	    default:
		*str++ = c;
		break;
	}
    }
    *str++ = '\0';
}

char *defHNsprintfPrefix(
    const HierName *hierName,
    char *str,
    char divchar)
{
    const char *cp;

    if (hierName->hn_parent)
	str = defHNsprintfPrefix(hierName->hn_parent, str, divchar);

    cp = hierName->hn_name;
    while ((*str++ = *cp++)) ;
    *(--str) = divchar;
    return ++str;
}


/*
 *------------------------------------------------------------
 *
 * nodeDefName ---
 *
 *	Determine the node name to write to the DEF file
 *	for the given hierachical name structure from
 *	extflat.
 *
 *------------------------------------------------------------
 */

char *
nodeDefName(
    HierName *hname)
{
    EFNodeName *nn;
    HashEntry *he;
    EFNode *node;
    static char nodeName[256];

    he = EFHNLook(hname, (char *) NULL, "nodeName");
    if (he == NULL)
        return "errorNode";
    nn = (EFNodeName *) HashGetValue(he);
    node = nn->efnn_node;

    defHNsprintf(nodeName, node->efnode_name->efnn_hier, '/');
    return nodeName;
}

/*
 *------------------------------------------------------------
 *
 * defCheckForBreak --
 *
 *	Add the number "addlen" to the column value of
 *	the output.  If the DEF file output has reached or
 *	exceeds this value, write a newline character to
 *	the output and reset the column count.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Output to DEF file; resets defdata->outcolumn
 *
 *------------------------------------------------------------
 */

#define MAX_DEF_COLUMNS 70

void
defCheckForBreak(
    int addlen,
    DefData *defdata)
{
    defdata->outcolumn += addlen;
    if (defdata->outcolumn > MAX_DEF_COLUMNS)
    {
	fprintf(defdata->f, "\n      ");
	defdata->outcolumn = 6 + addlen;
    }
}

/*
 *------------------------------------------------------------
 *
 * defWriteRouteWidth ---
 *
 *	Write the width of a SPECIALNET route to the output.
 *
 *------------------------------------------------------------
 */

void
defWriteRouteWidth(
    DefData *defdata,
    int width)
{
    char numstr[32];
    sprintf(numstr, "%.10g", ((float)width * defdata->scale));
    defCheckForBreak(strlen(numstr) + 1, defdata);
    fprintf(defdata->f, "%s ", numstr);
}

/*
 *------------------------------------------------------------
 *
 * defWriteCoord --
 *
 *	Output a coordinate pair in DEF syntax.  We supply the
 *	point to be written AND the previously written point
 *	so we can make use of the "*" notation in the DEF point
 *	format.  If the point to be written is not an extension
 *	of the previous point, "prevpt" should be NULL.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF file.
 *
 *------------------------------------------------------------
 */

void
defWriteCoord(
    DefData *defdata,
    float x,
    float y,
    unsigned char orient)
{
    FILE *f = defdata->f;
    char numstr[32];
    int ctot = 4;

    /* The "12" here is just a fudge factor;  it is not crucial */
    /* to limit the output to exactly MAX_DEF_COLUMNS, and it 	*/
    /* is easier to assume that the output of a coordinate	*/
    /* pair is about 12 characters average rather than try to	*/
    /* predetermine what the actual output length will be.	*/

    if ((defdata->outcolumn + 12) > MAX_DEF_COLUMNS)
    {
	fprintf(f, "\n      ");
	defdata->outcolumn = 6;
    }

    fprintf(f, " ( ");
    if ((orient == GEO_NORTH) || (orient == GEO_SOUTH))
    {
	fprintf(f, "* ");
	ctot += 2;
    }
    else
    {
	sprintf(numstr, "%.10g", x);
	fprintf(f, "%s ", numstr);
	ctot += strlen(numstr) + 1;
    }

    if ((orient == GEO_EAST) || (orient == GEO_WEST))
    {
	fprintf(f, "* ");
	ctot += 2;
    }
    else
    {
	sprintf(numstr, "%.10g", y);
	fprintf(f, "%s ", numstr);
	ctot += strlen(numstr) + 1;
    }

    fprintf(f, ")");
    defdata->outcolumn += ctot;
}

/*
 *------------------------------------------------------------
 *
 * defAllocPlanes --
 *
 *	Create the planes used to hold the geometry of one net,
 *	if they do not exist yet.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Allocates memory.
 *
 *------------------------------------------------------------
 */

static void
defAllocPlanes(void)
{
    int pNum;

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	if (defRoutePlanes[pNum] == (Plane *)NULL)
	    defRoutePlanes[pNum] = DBNewPlane((ClientData)TT_SPACE);
	if (defViaPlanes[pNum] == (Plane *)NULL)
	    defViaPlanes[pNum] = DBNewPlane((ClientData)TT_SPACE);
    }
}

/*
 *------------------------------------------------------------
 *
 * defViaPosition --
 *
 *	Generate the string used to find a via by its position.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Fills in the string "posstr", of size DEF_POSSIZE.
 *
 *------------------------------------------------------------
 */

static void
defViaPosition(
    char *posstr,
    int plane,			/* Home plane of the via type */
    int x, int y)		/* Lower left corner of the via area */
{
    snprintf(posstr, DEF_POSSIZE, "%s_%d_%d", DBPlaneShortName(plane), x, y);
}

/*
 *------------------------------------------------------------
 *
 * defHomeContact --
 *
 *	Find which contact type a contact tile represents on the
 *	given plane.  Stacked contacts have one for each contact
 *	in the stack.
 *
 * Results:
 *	The contact type whose home plane is "plane", or TT_SPACE
 *	if there is none.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

static TileType
defHomeContact(
    TileType ttype,
    int plane)
{
    TileTypeBitMask *rMask;
    TileType rtype;

    if (ttype < DBNumUserLayers)
	return (DBPlane(ttype) == plane) ? ttype : TT_SPACE;

    rMask = DBResidueMask(ttype);
    for (rtype = TT_TECHDEPBASE; rtype < DBNumUserLayers; rtype++)
	if (TTMaskHasType(rMask, rtype))
	    if (DBPlane(rtype) == plane)
		return rtype;

    return TT_SPACE;
}

/*
 *------------------------------------------------------------
 *
 * defYankNetFunc --
 *
 *	Callback function for DBSrConnect() to copy the geometry of
 *	a net.  Routing layers, including the ones that are part of
 *	a contact, go into defRoutePlanes[], and contacts into
 *	defViaPlanes[].  Types with no LEF name are ignored.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Paints into the planes.  Sets defdata->found.
 *
 *------------------------------------------------------------
 */

int
defYankNetFunc(
    Tile *tile,			/* Tile being visited */
    TileType dinfo,		/* Split tile information */
    int plane,			/* Plane of the tile being visited */
    DefData *defdata)		/* Data passed to this function */
{
    LefMapping *MagicToLefTable = defdata->MagicToLefTbl;
    TileTypeBitMask rMask;
    TileType ttype, ctype, rtype, ptype;
    Rect r;

    if (IsSplit(tile))
	ttype = (dinfo & TT_SIDE) ? SplitRightType(tile) : SplitLeftType(tile);
    else
	ttype = TiGetType(tile);

    if (ttype == TT_SPACE) return 0;
    TiToRect(tile, &r);

    if (DBIsContact(ttype))
    {
	ctype = defHomeContact(ttype, plane);
	if ((ctype != TT_SPACE) && (MagicToLefTable[ctype].lefName != NULL))
	{
	    DBPaintPlane(defViaPlanes[plane], &r, DBStdWriteTbl(ctype),
			(PaintUndoInfo *)NULL);
	    defdata->found = TRUE;
	}
	DBFullResidueMask(ttype, &rMask);
    }
    else
	TTMaskSetOnlyType(&rMask, ttype);

    for (rtype = TT_TECHDEPBASE; rtype < DBNumUserLayers; rtype++)
    {
	lefLayer *lefl;

	if (!TTMaskHasType(&rMask, rtype)) continue;
	if (DBIsContact(rtype) || (DBPlane(rtype) != plane)) continue;

	lefl = MagicToLefTable[rtype].lefInfo;
	if ((lefl == NULL) || (lefl->lefClass != CLASS_ROUTE)) continue;

	if (IsSplit(tile))
	    ptype = (dinfo & TT_SIDE) |
		    (TiGetTypeExact(tile) & (TT_DIAGONAL | TT_DIRECTION)) |
		    ((dinfo & TT_SIDE) ? (rtype << 14) : rtype);
	else
	    ptype = rtype;

	DBNMPaintPlane(defRoutePlanes[plane], ptype, &r, DBStdWriteTbl(rtype),
			(PaintUndoInfo *)NULL);
	defdata->found = TRUE;
    }
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defStartRoute --
 *
 *	Write the start of one route of a net:  ROUTED or NEW, and
 *	the layer name.  Special nets also have the route width.
 *	For regular nets, name the nondefault rule to use if the
 *	width is not the default width.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF file.  May create a nondefault
 *	rule.
 *
 *------------------------------------------------------------
 */

static void
defStartRoute(
    DefData *defdata,
    TileType ttype,		/* Magic type of the route layer */
    int width,			/* Width of the route */
    bool isdefault)		/* If TRUE, width is the default */
{
    FILE *f = defdata->f;
    const char *lefName = defdata->MagicToLefTbl[ttype].lefName;

    if (defdata->first)
    {
	fprintf(f, "\n      + ROUTED ");
	defdata->outcolumn = 15;
	defdata->first = FALSE;
    }
    else
    {
	fprintf(f, "\n      NEW ");
	defdata->outcolumn = 10;
    }
    fprintf(f, "%s ", lefName);
    defdata->outcolumn += strlen(lefName) + 1;

    if (defdata->specialmode != DO_REGULAR)
	defWriteRouteWidth(defdata, width);
    else if (!isdefault)
    {
	char ndname[100];
	LefRules *ruleset;
	HashEntry *he;

	/* Use one rule per layer and width for now (to do:  keep the	*/
	/* same ruleset when possible).					*/

	snprintf(ndname, sizeof(ndname), "%s_width_%d", lefName,
			(int)((float)width * defdata->scale));
	he = HashFind(&LefNonDefaultRules, ndname);
	ruleset = (LefRules *)HashGetValue(he);
	if (ruleset == NULL)
	{
	    ruleset = (LefRules *)mallocMagic(sizeof(LefRules));
	    HashSetValue(he, ruleset);
	    ruleset->name = StrDup((char **)NULL, ndname);
	    ruleset->rule = (lefRule *)mallocMagic(sizeof(lefRule));
	    ruleset->rule->lefInfo = defdata->MagicToLefTbl[ttype].lefInfo;
	    ruleset->rule->width = width;
	    /* Non-default rules wire extension-at-via is not used. */
	    ruleset->rule->extend = 0;
	    /* Spacing is not needed, but set it to the layer default */
	    ruleset->rule->spacing = DRCGetDefaultLayerSpacing(ttype, ttype);
	    /* There will only be one rule in this ruleset */
	    ruleset->rule->next = NULL;
	}
	defCheckForBreak(strlen(ruleset->name) + 11, defdata);
	fprintf(f, "TAPERRULE %s ", ruleset->name);
    }
}

/*
 *------------------------------------------------------------
 *
 * defOnGrid --
 *
 *	Check whether a coordinate can be written to the DEF file,
 *	where all coordinates are integers.
 *
 * Results:
 *	TRUE if the position is an integer in DEF units.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

static bool
defOnGrid(
    DefData *defdata,
    int pos2)			/* Position in units of 1/2 lambda */
{
    float pos = (float)pos2 * defdata->scale / 2;

    return (fabsf(pos - roundf(pos)) < 0.01) ? TRUE : FALSE;
}

/*
 *------------------------------------------------------------
 *
 * defWriteWire --
 *
 *	Write a rectangle as a wire, given by its centerline.  In
 *	regular nets, a wire extends past its endpoints by half its
 *	width.  In special nets it does not.
 *
 * Results:
 *	TRUE if the wire was written, FALSE if the centerline is
 *	not on the DEF grid.
 *
 * Side Effects:
 *	Output written to the DEF file.
 *
 *------------------------------------------------------------
 */

static bool
defWriteWire(
    DefData *defdata,
    TileType ttype,
    Rect *r,
    bool vertical,		/* TRUE if the wire is vertical */
    bool isdefault,		/* TRUE if it has the default width */
    bool force)			/* Write it even if it is off grid */
{
    int width, x1, y1, x2, y2;
    float hscale = defdata->scale / 2;

    /* Centerline, in units of 1/2 lambda */

    x1 = r->r_xbot << 1;
    x2 = r->r_xtop << 1;
    y1 = r->r_ybot << 1;
    y2 = r->r_ytop << 1;
    if (vertical)
    {
	width = r->r_xtop - r->r_xbot;
	x1 = x2 = r->r_xbot + r->r_xtop;
	if (defdata->specialmode == DO_REGULAR)
	{
	    y1 += width;
	    y2 -= width;
	}
    }
    else
    {
	width = r->r_ytop - r->r_ybot;
	y1 = y2 = r->r_ybot + r->r_ytop;
	if (defdata->specialmode == DO_REGULAR)
	{
	    x1 += width;
	    x2 -= width;
	}
    }

    if (!force)
	if (!defOnGrid(defdata, x1) || !defOnGrid(defdata, y1) ||
		!defOnGrid(defdata, x2) || !defOnGrid(defdata, y2))
	    return FALSE;

    defStartRoute(defdata, ttype, width, isdefault);
    defWriteCoord(defdata, x1 * hscale, y1 * hscale, GEO_CENTER);
    defWriteCoord(defdata, x2 * hscale, y2 * hscale,
		(vertical) ? GEO_NORTH : GEO_EAST);
    return TRUE;
}

/*
 *------------------------------------------------------------
 *
 * defWritePatch --
 *
 *	Write a rectangle that is not a wire.  In regular nets, this
 *	is a RECT.  Special nets do not have these, but since a wire
 *	may have any width there, it can be written as a wire.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF file.
 *
 *------------------------------------------------------------
 */

static void
defWritePatch(
    DefData *defdata,
    TileType ttype,
    Rect *r)
{
    char rectstr[100];
    float scale = defdata->scale;
    int w = r->r_xtop - r->r_xbot;
    int h = r->r_ytop - r->r_ybot;

    if (defdata->specialmode == DO_REGULAR)
    {
	defStartRoute(defdata, ttype, 0, TRUE);
	defWriteCoord(defdata, r->r_xbot * scale, r->r_ybot * scale, GEO_CENTER);
	snprintf(rectstr, sizeof(rectstr), " RECT ( 0 0 %.10g %.10g )",
			w * scale, h * scale);
	defCheckForBreak(strlen(rectstr), defdata);
	fprintf(defdata->f, "%s", rectstr);
    }
    else
    {
	/* If the centerline is not on grid, then try the other direction */

	if (!defWriteWire(defdata, ttype, r, (h > w), TRUE, FALSE))
	    if (!defWriteWire(defdata, ttype, r, (h <= w), TRUE, FALSE))
		defWriteWire(defdata, ttype, r, (h > w), TRUE, TRUE);
    }
}

/*
 *------------------------------------------------------------
 *
 * defExtendWire --
 *
 *	Extend a wire at both ends as far as there is material of
 *	the same type over the full width of the wire.  So a wire
 *	continues through via pads and other wires, and ends at the
 *	far side of a wire that it connects to.  For wires of the
 *	same width, this makes the centerlines meet.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Changes the rectangle "r".
 *
 *------------------------------------------------------------
 */

static void
defExtendWire(
    Plane *plane,
    TileType ttype,
    Rect *r,
    bool vertical)
{
    Tile *tp;
    Point pt;
    int end;

    if (vertical)
    {
	/* Up */
	while (TRUE)
	{
	    pt.p_x = r->r_xbot;
	    pt.p_y = r->r_ytop;
	    end = INFINITY;
	    tp = PlaneGetHint(plane);
	    GOTOPOINT(tp, &pt);
	    while (!IsSplit(tp) && (TiGetType(tp) == ttype))
	    {
		end = MIN(end, TOP(tp));
		pt.p_x = RIGHT(tp);
		if (pt.p_x >= r->r_xtop) break;
		GOTOPOINT(tp, &pt);
	    }
	    if (pt.p_x < r->r_xtop) break;
	    r->r_ytop = end;
	}

	/* Down */
	while (TRUE)
	{
	    pt.p_x = r->r_xbot;
	    pt.p_y = r->r_ybot - 1;
	    end = MINFINITY;
	    tp = PlaneGetHint(plane);
	    GOTOPOINT(tp, &pt);
	    while (!IsSplit(tp) && (TiGetType(tp) == ttype))
	    {
		end = MAX(end, BOTTOM(tp));
		pt.p_x = RIGHT(tp);
		if (pt.p_x >= r->r_xtop) break;
		GOTOPOINT(tp, &pt);
	    }
	    if (pt.p_x < r->r_xtop) break;
	    r->r_ybot = end;
	}
    }
    else
    {
	/* Right */
	while (TRUE)
	{
	    pt.p_x = r->r_xtop;
	    pt.p_y = r->r_ybot;
	    end = INFINITY;
	    tp = PlaneGetHint(plane);
	    GOTOPOINT(tp, &pt);
	    while (!IsSplit(tp) && (TiGetType(tp) == ttype))
	    {
		end = MIN(end, RIGHT(tp));
		pt.p_y = TOP(tp);
		if (pt.p_y >= r->r_ytop) break;
		GOTOPOINT(tp, &pt);
	    }
	    if (pt.p_y < r->r_ytop) break;
	    r->r_xtop = end;
	}

	/* Left */
	while (TRUE)
	{
	    pt.p_x = r->r_xbot - 1;
	    pt.p_y = r->r_ybot;
	    end = MINFINITY;
	    tp = PlaneGetHint(plane);
	    GOTOPOINT(tp, &pt);
	    while (!IsSplit(tp) && (TiGetType(tp) == ttype))
	    {
		end = MAX(end, LEFT(tp));
		pt.p_y = TOP(tp);
		if (pt.p_y >= r->r_ytop) break;
		GOTOPOINT(tp, &pt);
	    }
	    if (pt.p_y < r->r_ytop) break;
	    r->r_xbot = end;
	}
    }
}

/*
 *------------------------------------------------------------
 *
 * defMarkFunc --
 *
 *	Callback function to mark the tiles that are inside of a
 *	wire that was written.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Sets the tile's client data.
 *
 *------------------------------------------------------------
 */

static int
defMarkFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData cdata)		/* Area of the wire */
{
    Rect r;

    TiToRect(tile, &r);
    if (!IsSplit(tile) && GEO_SURROUND((Rect *)cdata, &r))
	TiSetClientINT(tile, DEF_WRITTEN);
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defViaCoverFunc --
 *
 *	Callback function to check if the metal that is part of the
 *	definition of a via covers a given area.
 *
 * Results:
 *	1 if it does, 0 if not.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

typedef struct {
    Rect	*area;		/* Area to be covered */
    TileType	type;		/* Type of the area */
    int		plane;		/* Home plane of the vias being searched */
    HashTable	*defViaTable;
} DefCoverData;

static int
defViaCoverFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData cdata)
{
    DefCoverData *dcd = (DefCoverData *)cdata;
    char posstr[DEF_POSSIZE];
    HashEntry *he;
    lefLayer *lefl;
    LinkedRect *lr;
    Rect r, *varea;
    int cx, cy;

    if (!TTMaskHasType(DBResidueMask(TiGetType(tile)), dcd->type)) return 0;

    defViaPosition(posstr, dcd->plane, LEFT(tile), BOTTOM(tile));
    he = HashLookOnly(dcd->defViaTable, posstr);
    if (he == NULL) return 0;
    lefl = (lefLayer *)HashGetValue(he);

    /* The via definition is in units of 1/2 lambda around the center.	*/
    /* Metal not in the list has the same area as the via.		*/

    varea = &lefl->info.via.area;
    for (lr = lefl->info.via.lr; lr != NULL; lr = lr->r_next)
	if (lr->r_type == dcd->type)
	    varea = &lr->r_r;

    cx = LEFT(tile) + RIGHT(tile);
    cy = BOTTOM(tile) + TOP(tile);
    r.r_xbot = (dcd->area->r_xbot << 1) - cx;
    r.r_xtop = (dcd->area->r_xtop << 1) - cx;
    r.r_ybot = (dcd->area->r_ybot << 1) - cy;
    r.r_ytop = (dcd->area->r_ytop << 1) - cy;

    return GEO_SURROUND(varea, &r) ? 1 : 0;
}

/*
 *------------------------------------------------------------
 *
 * defViaCovers --
 *
 *	Check if an area does not need to be written because it is
 *	part of a via of the same net.
 *
 * Results:
 *	TRUE if the area is covered by a via.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

static bool
defViaCovers(
    DefData *defdata,
    TileType ttype,
    Rect *area)
{
    DefCoverData dcd;

    dcd.area = area;
    dcd.type = ttype;
    dcd.defViaTable = defdata->defViaTable;

    for (dcd.plane = PL_TECHDEPBASE; dcd.plane < DBNumPlanes; dcd.plane++)
	if (DBSrPaintArea((Tile *)NULL, defViaPlanes[dcd.plane], area,
			&DBAllButSpaceBits, defViaCoverFunc, (ClientData)&dcd))
	    return TRUE;

    return FALSE;
}

/*
 *------------------------------------------------------------
 *
 * defPadFunc --
 *
 *	Callback function used by defIsPad().  Check if an area ends within
 *	a given distance of a via on all sides.
 *
 * Results:
 *	1 if it does, 0 if not.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

typedef struct {
    Rect	*area;		/* Area to be checked */
    TileType	type;		/* Type of the area */
    int		limit;		/* Maximum distance from the via */
} DefPadData;

int
defPadFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData cdata)
{
    DefPadData *dpd = (DefPadData *)cdata;
    Rect r;

    if (!TTMaskHasType(DBResidueMask(TiGetType(tile)), dpd->type)) return 0;

    TiToRect(tile, &r);
    GEO_EXPAND(&r, dpd->limit, &r);
    return GEO_SURROUND_STRONG(&r, dpd->area) ? 1 : 0;
}

/*
 *------------------------------------------------------------
 *
 * defIsPad --
 *
 *	Check if an area is a pad around a via and not a wire, which is
 *	when it ends less than one default route width from the via on all
 *	sides.
 *
 * Results:
 *	TRUE if the area is a pad.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

static bool
defIsPad(
    TileType ttype,
    Rect *area,
    int defwidth)		/* Default route width */
{
    DefPadData dpd;
    int pNum;

    dpd.area = area;
    dpd.type = ttype;
    dpd.limit = defwidth;

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	if (DBSrPaintArea((Tile *)NULL, defViaPlanes[pNum], area,
			&DBAllButSpaceBits, defPadFunc, (ClientData)&dpd))
	    return TRUE;

    return FALSE;
}

/*
 *------------------------------------------------------------
 *
 * defWriteRouteFunc --
 *
 *	Callback function to write the refractured metal of a net.
 *	This is called for each tile once for each value of
 *	defdata->pass, and writes the tiles that belong to it.
 *
 *	For regular nets, a wire has the default width of the layer
 *	or, if it is at least twice as long as it is wide, a larger
 *	width, using a nondefault rule.  For special nets, a wire is
 *	any shape at least twice as long as it is wide.
 *
 *	DEF nets cannot have non-Manhattan shapes.  A triangle is
 *	approximated by the largest rectangle that fits in it.  This
 *	touches the same neighboring tiles, so the net remains
 *	connected, and cannot make a short.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Output written to the DEF file.  Marks tiles as written.
 *
 *------------------------------------------------------------
 */

static int
defWriteRouteFunc(
    Tile *tile,
    TileType dinfo,
    ClientData cdata)
{
    DefData *defdata = (DefData *)cdata;
    Plane *plane = defRoutePlanes[defdata->plane];
    TileType ttype;
    TileTypeBitMask tMask;
    lefLayer *lefl;
    Rect r;
    int w, h, width, length, defwidth;
    bool vertical, isdefault;

    TiToRect(tile, &r);
    w = r.r_xtop - r.r_xbot;
    h = r.r_ytop - r.r_ybot;

    if (IsSplit(tile))
    {
	if (defdata->pass != DEF_PASS_REST) return 0;

	/* The corner is at the left or right, depending on which side	*/
	/* has the material, and at the top or bottom, depending on	*/
	/* which way the tile is split.					*/

	if (dinfo & TT_SIDE)
	{
	    ttype = SplitRightType(tile);
	    r.r_xbot += w / 2;
	    if (SplitDirection(tile))
		r.r_ybot += h / 2;
	    else
		r.r_ytop -= h / 2;
	}
	else
	{
	    ttype = SplitLeftType(tile);
	    r.r_xtop -= w / 2;
	    if (SplitDirection(tile))
		r.r_ytop -= h / 2;
	    else
		r.r_ybot += h / 2;
	}
	defdata->nsplit++;
	defWritePatch(defdata, ttype, &r);
	return 0;
    }

    if (TiGetClientINT(tile) == DEF_WRITTEN) return 0;

    ttype = TiGetType(tile);
    vertical = (h > w) ? TRUE : FALSE;
    width = (vertical) ? w : h;
    length = (vertical) ? h : w;

    isdefault = TRUE;
    if (defdata->specialmode == DO_REGULAR)
    {
	lefl = defdata->MagicToLefTbl[ttype].lefInfo;
	defwidth = LefGetRouteWidth(lefl);

	isdefault = (width == defwidth) ? TRUE : FALSE;
	if (defdata->pass == DEF_PASS_WIRES)
	{
	    if (!isdefault || (length == width)) return 0;
	}
	else if (defdata->pass == DEF_PASS_WIDE)
	{
	    if ((width <= defwidth) || (length < 2 * width)) return 0;

	    /* A pad around a via does not need a non-default rule */
	    if (defIsPad(ttype, &r, defwidth)) return 0;
	}
    }
    else if (defdata->pass == DEF_PASS_WIRES)
    {
	if (length < 2 * width) return 0;
    }
    else if (defdata->pass == DEF_PASS_WIDE)
	return 0;

    /* This may be metal that is already part of a via */

    if (defViaCovers(defdata, ttype, &r))
    {
	TiSetClientINT(tile, DEF_WRITTEN);
	return 0;
    }

    if (defdata->pass != DEF_PASS_REST)
    {
	defExtendWire(plane, ttype, &r, vertical);
	if (defWriteWire(defdata, ttype, &r, vertical, isdefault, FALSE))
	{
	    TTMaskSetOnlyType(&tMask, ttype);
	    DBSrPaintArea(tile, plane, &r, &tMask, defMarkFunc, (ClientData)&r);
	}
    }
    else
    {
	defWritePatch(defdata, ttype, &r);
	TiSetClientINT(tile, DEF_WRITTEN);
    }
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defWriteViaFunc --
 *
 *	Callback function to write each via of a net.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Output written to the DEF file.
 *
 *------------------------------------------------------------
 */

static int
defWriteViaFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData cdata)
{
    DefData *defdata = (DefData *)cdata;
    TileType ctype = TiGetType(tile), rtype;
    TileTypeBitMask *rMask = DBResidueMask(ctype);
    float hscale = defdata->scale / 2;
    char posstr[DEF_POSSIZE];
    HashEntry *he;
    lefLayer *lefl;

    defViaPosition(posstr, defdata->plane, LEFT(tile), BOTTOM(tile));
    he = HashLookOnly(defdata->defViaTable, posstr);
    if (he == NULL)
    {
	TxError("Cannot find via at %s in table!\n", posstr);
	return 0;
    }

    /* A route must start with a routing layer, not a via.  Use the	*/
    /* first (lowest) routing layer connected to the via.		*/

    for (rtype = TT_TECHDEPBASE; rtype < DBNumUserLayers; rtype++)
	if (TTMaskHasType(rMask, rtype))
	{
	    lefl = defdata->MagicToLefTbl[rtype].lefInfo;
	    if ((lefl != NULL) && (lefl->lefClass == CLASS_ROUTE)) break;
	}
    if (rtype == DBNumUserLayers) return 0;

    defStartRoute(defdata, rtype, 0, TRUE);
    defWriteCoord(defdata, (LEFT(tile) + RIGHT(tile)) * hscale,
		(BOTTOM(tile) + TOP(tile)) * hscale, GEO_CENTER);

    lefl = (lefLayer *)HashGetValue(he);
    defCheckForBreak(strlen(lefl->canonName) + 1, defdata);
    fprintf(defdata->f, " %s", lefl->canonName);
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defWriteNetGeometry --
 *
 *	Write the geometry of one net, which was copied into
 *	defRoutePlanes[] and defViaPlanes[] by defYankNetFunc().
 *	The metal of each plane is divided in the direction with the
 *	least material instead of into magic's horizontal strips, so
 *	that each part of a wire has the full width of the wire.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF file.  Clears the planes.
 *
 *------------------------------------------------------------
 */

static void
defWriteNetGeometry(
    DefData *defdata)
{
    Plane *plane;
    Rect bbox;
    int pNum;

    defdata->first = TRUE;

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	plane = defRoutePlanes[pNum];
	if (!DBBoundPlane(plane, &bbox)) continue;

	ResFracture(plane, &bbox, TRUE);
	DBResetTilePlane(plane, DEF_UNWRITTEN);

	defdata->plane = pNum;
	for (defdata->pass = DEF_PASS_WIRES; defdata->pass <= DEF_PASS_REST;
			defdata->pass++)
	    DBSrPaintArea((Tile *)NULL, plane, &bbox, &DBAllButSpaceBits,
			defWriteRouteFunc, (ClientData)defdata);

	DBClearPaintPlane(plane);
    }

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	plane = defViaPlanes[pNum];
	if (!DBBoundPlane(plane, &bbox)) continue;

	defdata->plane = pNum;
	DBSrPaintArea((Tile *)NULL, plane, &bbox, &DBAllButSpaceBits,
			defWriteViaFunc, (ClientData)defdata);
    }

    /* The vias of all planes are needed by defViaCovers() above */

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
	if (DBBoundPlane(defViaPlanes[pNum], &bbox))
	    DBClearPaintPlane(defViaPlanes[pNum]);
}

/*
 *------------------------------------------------------------
 *
 * defWriteNets --
 *
 *	Output the NETS section of a DEF file.  We make use of
 *	the connectivity search routines used by "getnode" to
 *	determine unique notes and assign a net name to each.
 *	Then, we generate the geometry output for each NET
 *	entry.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF output file.
 *
 *------------------------------------------------------------
 */

void
defWriteNets(
    FILE *f,				/* File to write to */
    CellDef *rootDef,			/* Cell definition to use */
    float oscale,			/* Output scale factor */
    LefMapping *MagicToLefTable,	/* Magic to LEF layer mapping */
    HashTable *defViaTable,		/* Hash table of contact positions */
    unsigned char specialmode)		/* What to write as a SPECIALNET */
{
    DefData defdata;
    int defnodeVisit(EFNode *node, int res, EFCapValue cap, DefData *defdata);

    defdata.f = f;
    defdata.scale = oscale;
    defdata.def = rootDef;
    defdata.MagicToLefTbl = MagicToLefTable;
    defdata.outcolumn = 0;
    defdata.specialmode = specialmode;
    defdata.defViaTable = defViaTable;
    defdata.nsplit = 0;

    defAllocPlanes();
    EFVisitNodes(defnodeVisit, (ClientData)&defdata);

    if (defdata.nsplit > 0)
	TxPrintf("Warning:  %d non-Manhattan tiles were approximated by "
		"rectangles in the %s output.\n", defdata.nsplit,
		(specialmode == DO_REGULAR) ? "NETS" : "SPECIALNETS");
}

int
defnodeVisit(
    EFNode *node,
    int res,
    EFCapValue cap,
    DefData *defdata)
{
    HierName *hierName;
    char *ndn;
    char ndn2[256];
    char locndn[256];
    FILE *f = defdata->f;
    CellDef *def = defdata->def;
    TileTypeBitMask tmask, *rmask;
    TileType magictype;
    LinkedRect *lr;
    EFNodeName *thisnn;

    /* For regular nets, only count those nodes having port	*/
    /* connections.  For special nets, only count those nodes	*/
    /* that were marked with the EF_SPECIAL flag while counting	*/
    /* nets.							*/

    if (defdata->specialmode == DO_REGULAR)
    {
	if (!(node->efnode_flags & EF_PORT))
	    return 0;
	else if (node->efnode_flags & EF_SPECIAL)
	    return 0;
    }
    else if (defdata->specialmode == DO_SPECIAL)
    {
	if (!(node->efnode_flags & EF_SPECIAL))
	    return 0;
    }
    else /* ALL_SPECIAL */
    {
	if (!(node->efnode_flags & EF_PORT) &&
		!(node->efnode_flags & EF_SPECIAL))
	    return 0;
    }

    hierName = (HierName *) node->efnode_name->efnn_hier;
    ndn = nodeDefName(hierName);
    defHNsprintf(ndn2, node->efnode_name->efnn_hier, '/');
    if (strcmp(ndn, ndn2))
    {
	TxError("Node mismatch: %s vs. %s\n", ndn, ndn2);
    }

    /* Avoid attempting to extract an implicit substrate into DEF */
    if (node->efnode_type == TT_SPACE)
	return 0;

    fprintf(f, "   - %s", ndn);
    defdata->outcolumn = 5 + strlen(ndn);

    /* If this net is marked as a PORT, then connect to the associated PIN */
    if (node->efnode_flags & EF_TOP_PORT)
	fprintf(f, " ( PIN %s )", ndn);

    /* Find all the node names that are port connections. 	*/
    /* For now, we will just use anything connecting one level	*/
    /* down in the hierarchy.  This is not definitive, however,	*/
    /* and we should confirm that the connection is an actual	*/
    /* port.							*/

    for (thisnn = node->efnode_name; thisnn != NULL; thisnn = thisnn->efnn_next)
    {
	hierName = thisnn->efnn_hier;
	if (hierName->hn_parent && !hierName->hn_parent->hn_parent)
	{
	    /* This is just another kludgy check for a non-port and	*/
	    /* will eventually be removed.				*/
	    char endc = *(hierName->hn_name + strlen(hierName->hn_name) - 1);
	    if (endc != '#')
	    {
		defHNsprintf(locndn, thisnn->efnn_hier, ' ');
		defCheckForBreak(5 + strlen(locndn), defdata);
		fprintf(f, " ( %s )", locndn);
	    }
	}
    }

    defdata->found = FALSE;

    /* Copy the geometry of all disjoint segments of the node */

    for (lr = node->efnode_disjoint; lr; lr = lr->r_next)
    {
	/* Watch for entries created from the substrate node */
	if ((lr->r_r.r_ll.p_x <= (MINFINITY + 2)) ||
			(lr->r_r.r_ll.p_y <= (MINFINITY + 2)))
	    continue;

	/* Net geometry (this should be an option!)---		*/
	/* Use the DBconnect routines to find all geometry	*/
	/* connected to a specific node.  This is a		*/
	/* redundant search---we've already done this once	*/
	/* when extracting the circuit.  But, because the	*/
	/* DEF file requires a count of nodes up front, we	*/
	/* would have to do it twice anyway.  In this case,	*/
	/* we only do it once here, since the results of	*/
	/* the first pass are picked up from the .ext file.	*/

	magictype = DBTechNameType(EFLayerNames[lr->r_type]);
	ASSERT(magictype >= 0, "magictype<0");

	/* Note that the type of the node might be defined by the type */
	/* in the subcircuit itself, so we need to search for any type */
	/* that might validly connect to it, not just the type itself. */
	/* TTMaskSetOnlyType(&tmask, magictype); */
	TTMaskZero(&tmask);
	TTMaskSetMask(&tmask, &DBConnectTbl[magictype]);

	DBSrConnect(def, &lr->r_r, &tmask, DBConnectTbl, &TiPlaneRect,
			defYankNetFunc, (ClientData)defdata);

	if (!defdata->found)
	{
	    /* No route layer?  It's possible that something connects 	*/
	    /* to the port location but doesn't overlap.  Try painting	*/
	    /* the node type in def and trying again.			*/

	    Rect rport;
	    SearchContext scx;

	    /* Forward declaration */
	    int defPortTileFunc(Tile *tile, TileType dinfo, TreeContext *cx);

	    scx.scx_area = node->efnode_loc;
	    scx.scx_use = def->cd_parents;
	    scx.scx_trans = GeoIdentityTransform;

	    rport = GeoNullRect;
	    DBTreeSrUniqueTiles(&scx, &tmask, 0, defPortTileFunc, (ClientData)&rport);

	    /* Add the residue types to any contact type */
	    if (DBIsContact(magictype))
	    {
		rmask = DBResidueMask(magictype);
		TTMaskSetMask(&tmask, rmask);
		TTMaskSetType(&tmask, magictype);
	    }

	    /* Check if anything was found in the location (e.g., .ext file
	     * could be invalid or outdated).  However, if magictype is not
	     * an electrically active type, then don't issue any warning.
	     */
	    if (GEO_RECTNULL(&rport))
	    {
		if (TTMaskHasType(&ExtCurStyle->exts_activeTypes, magictype))
		    TxError("Nothing of type %s found at node %s location"
				" (floating label?)!\n",
				DBTypeLongNameTbl[magictype], ndn);
	    }
	    else
	    {
		/* Expand the rectangle around the port to overlap any	*/
		/* connecting material.					*/
		rport.r_xbot--;
		rport.r_ybot--;
		rport.r_xtop++;
		rport.r_ytop++;
  		DBSrConnect(def, &rport, &tmask, DBConnectTbl, &TiPlaneRect,
				defYankNetFunc, (ClientData)defdata);
	    }
        }
    }

    if (defdata->found) defWriteNetGeometry(defdata);
    fprintf(f, " ;\n");
    defdata->outcolumn = 0;

    return 0; 	/* Keep going */
}

/* Callback function for DBTreeSrUniqueTiles.  When no routed areas	*/
/* were found, we assume that there was no routing material overlapping	*/
/* the port.  So, we need to find the area of a tile defining the port	*/
/* so we can look for attaching material.				*/

int
defPortTileFunc(
    Tile *tile,
    TileType dinfo,	/* (unused) */
    TreeContext *cx)
{
    SearchContext *scx = cx->tc_scx;
    Rect *rport = (Rect *)cx->tc_filter->tf_arg;
    Rect r;

    TiToRect(tile, &r);
    GeoTransRect(&scx->scx_trans, &r, rport);

    /* Diagnostic */
    /*
    TxPrintf("Port tile at (%d %d) to (%d %d)\n",
		rport->r_xbot, rport->r_ybot,
		rport->r_xtop, rport->r_ytop);
    */

    return 1;	/* No need to check further */
}

/*
 *------------------------------------------------------------
 *
 * defCountVias --
 *
 *	First-pass function to count the number of different
 *	vias used, and retain this information for the netlist
 *	output.
 *
 * Results:
 *	The total number of via definitions to be written.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

int
defCountVias(
    CellDef *rootDef,
    LefMapping *MagicToLefTable,
    HashTable *defViaTable,	/* Filled with the via at each position */
    HashTable *defViaNames,	/* Filled with each different via */
    float oscale)
{
    TileTypeBitMask contactMask;
    TileType ttype;
    int pNum;
    CViaData cviadata;

    cviadata.scale = oscale;
    cviadata.total = 0;
    cviadata.MagicToLefTbl = MagicToLefTable;
    cviadata.defViaTable = defViaTable;
    cviadata.defViaNames = defViaNames;
    cviadata.def = rootDef;

    defAllocPlanes();

    TTMaskZero(&contactMask);
    for (ttype = TT_TECHDEPBASE; ttype < DBNumTypes; ttype++)
	if (DBIsContact(ttype))
	    TTMaskSetType(&contactMask, ttype);

    for (pNum = PL_TECHDEPBASE; pNum < DBNumPlanes; pNum++)
    {
	/* Copy all contacts to a plane of their own, with stacked	*/
	/* contacts replaced by the contact type that belongs to this	*/
	/* plane.  Then there is one tile for each contact area.	*/

	cviadata.plane = pNum;
	DBSrPaintArea((Tile *)NULL, rootDef->cd_planes[pNum],
			&TiPlaneRect, &contactMask,
			defYankViaFunc, (ClientData)&cviadata);

	DBSrPaintArea((Tile *)NULL, defViaPlanes[pNum],
			&TiPlaneRect, &DBAllButSpaceBits,
			defCountViaFunc, (ClientData)&cviadata);

	DBClearPaintPlane(defViaPlanes[pNum]);
    }
    return cviadata.total;
}

/*
 *------------------------------------------------------------
 *
 * defYankViaFunc --
 *
 *	Callback function used by defCountVias() to copy contacts
 *	into defViaPlanes[].
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Paints into the plane.
 *
 *------------------------------------------------------------
 */

int
defYankViaFunc(
    Tile *tile,
    TileType dinfo,		/* Split tile information */
    ClientData cdata)
{
    CViaData *cviadata = (CViaData *)cdata;
    TileType ttype, ctype;
    Rect r;

    if (IsSplit(tile))
	ttype = (dinfo & TT_SIDE) ? SplitRightType(tile) : SplitLeftType(tile);
    else
	ttype = TiGetType(tile);

    ctype = defHomeContact(ttype, cviadata->plane);
    if (ctype == TT_SPACE) return 0;

    /* Do not output undefined LEF layers */
    if (cviadata->MagicToLefTbl[ctype].lefName == NULL) return 0;

    TiToRect(tile, &r);
    DBPaintPlane(defViaPlanes[cviadata->plane], &r, DBStdWriteTbl(ctype),
		(PaintUndoInfo *)NULL);
    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defCheckFunc --
 *
 *	Simple callback function used by defHasMetal().
 *
 * Results:
 *	Always returns 1 to stop the search.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

int
defCheckFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData clientdata)	/* (unused) */
{
    return 1;
}

/*
 *------------------------------------------------------------
 *
 * defHasMetal --
 *
 *	Check if the area around a contact is completely covered by
 *	material that connects to the given type.
 *
 * Results:
 *	TRUE if the area is covered.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

static bool
defHasMetal(
    CellDef *def,
    TileType ttype,
    Rect *area,			/* Contact area */
    int xdist, int ydist)	/* Distances around the area */
{
    Rect r;

    r.r_xbot = area->r_xbot - xdist;
    r.r_xtop = area->r_xtop + xdist;
    r.r_ybot = area->r_ybot - ydist;
    r.r_ytop = area->r_ytop + ydist;

    return (DBSrPaintArea((Tile *)NULL, def->cd_planes[DBPlane(ttype)], &r,
		&DBNotConnectTbl[ttype], defCheckFunc, (ClientData)NULL) == 0)
		? TRUE : FALSE;
}

/*
 *------------------------------------------------------------
 *
 * defCountViaFunc --
 *
 *	Callback function used by defCountVias() for each contact
 *	area.  Vias of the same type and size, and with the same
 *	metal around them, use the same definition.
 *
 *	The definition includes the metal that the design rules
 *	require around the contact, but only if the layout has it.
 *	It may not, for example, where the metal is part of a
 *	standard cell's pin.
 *
 * Results:
 *	Always returns 0 to keep the search going.
 *
 * Side Effects:
 *	Adds entries to the hash tables.
 *
 *------------------------------------------------------------
 */

int
defCountViaFunc(
    Tile *tile,
    TileType dinfo,		/* (unused) */
    ClientData cdata)
{
    CViaData *cviadata = (CViaData *)cdata;
    TileType ctype = TiGetType(tile), rtype;
    TileTypeBitMask *rmask = DBResidueMask(ctype);
    const char *lname = cviadata->MagicToLefTbl[ctype].lefName;
    char vname[256], posstr[DEF_POSSIZE], orient[3];
    Rect r, rorig;
    int w, h, offx, offy, n, i;
    int sdist, ddist;
    struct {
	TileType type;
	int xdist, ydist;
    } metal[2];
    float oscale = cviadata->scale;
    lefLayer *lefl;
    LinkedRect *newlr;
    HashEntry *he;

    TiToRect(tile, &r);

    /* All values for the via rect are in 1/2 lambda to account */
    /* for a centerpoint not on the internal grid.		*/

    rorig = r;
    r.r_xbot <<= 1;
    r.r_xtop <<= 1;
    r.r_ybot <<= 1;
    r.r_ytop <<= 1;

    w = r.r_xtop - r.r_xbot;
    h = r.r_ytop - r.r_ybot;
    offx = (w >> 1);
    offy = (h >> 1);

    /* Center the via area on the origin */
    r.r_xbot = -offx;
    r.r_ybot = -offy;
    r.r_xtop = -offx + w;
    r.r_ytop = -offy + h;

    /* Find the metal around the contact on the (at most two) layers	*/
    /* that it connects.  If the design rules require more metal in one	*/
    /* direction, then determine the orientation.  Add a suffix to the	*/
    /* via name for each layer:  "h" or "v" for metal that is wider in	*/
    /* that direction, "x" for the same distance all around, or "n" for	*/
    /* none.  There is no suffix if both are the same all around.	*/

    n = 0;
    for (rtype = TT_TECHDEPBASE; (rtype < DBNumUserLayers) && (n < 2); rtype++)
	if (TTMaskHasType(rmask, rtype))
	{
	    metal[n].type = rtype;
	    metal[n].xdist = metal[n].ydist = 0;
	    orient[n] = 'x';

	    sdist = DRCGetDefaultLayerSurround(ctype, rtype);
	    ddist = DRCGetDirectionalLayerSurround(ctype, rtype);
	    if (sdist < 0) sdist = 0;
	    if (ddist < 0) ddist = 0;

	    if ((ddist > 0) && defHasMetal(cviadata->def, rtype, &rorig,
			sdist + ddist, sdist))
	    {
		orient[n] = 'h';
		metal[n].xdist = sdist + ddist;
		metal[n].ydist = sdist;
	    }
	    else if ((ddist > 0) && defHasMetal(cviadata->def, rtype, &rorig,
			sdist, sdist + ddist))
	    {
		orient[n] = 'v';
		metal[n].xdist = sdist;
		metal[n].ydist = sdist + ddist;
	    }
	    else if (sdist > 0)
	    {
		if (defHasMetal(cviadata->def, rtype, &rorig, sdist, sdist))
		    metal[n].xdist = metal[n].ydist = sdist;
		else
		    orient[n] = 'n';
	    }
	    n++;
	}
    orient[n] = '\0';

    if (strspn(orient, "x") == n) orient[0] = '\0';

    snprintf(vname, sizeof(vname), "%s_%.10g_%.10g%s%s", lname,
			((float)offx * oscale), ((float)offy * oscale),
			(orient[0] == '\0') ? "" : "_", orient);

    he = HashFind(cviadata->defViaNames, vname);
    lefl = (lefLayer *)HashGetValue(he);
    if (lefl == NULL)
    {
	cviadata->total++;	/* Increment the count of uses */
	lefl = (lefLayer *)mallocMagic(sizeof(lefLayer));
	lefl->type = ctype;
	lefl->obsType = -1;
	lefl->lefClass = CLASS_VIA;
	lefl->info.via.area = r;
	lefl->info.via.cell = (CellDef *)NULL;
	lefl->info.via.lr = (LinkedRect *)NULL;
	lefl->info.via.obsType = -1;
	lefl->refCnt = 1;
	HashSetValue(he, lefl);
	lefl->canonName = (const char *)he->h_key.h_name;

	for (i = 0; i < n; i++)
	{
	    if ((metal[i].xdist == 0) && (metal[i].ydist == 0)) continue;

	    newlr = (LinkedRect *)mallocMagic(sizeof(LinkedRect));
	    newlr->r_next = lefl->info.via.lr;
	    lefl->info.via.lr = newlr;
	    newlr->r_type = metal[i].type;
	    newlr->r_r.r_xbot = r.r_xbot - 2 * metal[i].xdist;
	    newlr->r_r.r_xtop = r.r_xtop + 2 * metal[i].xdist;
	    newlr->r_r.r_ybot = r.r_ybot - 2 * metal[i].ydist;
	    newlr->r_r.r_ytop = r.r_ytop + 2 * metal[i].ydist;
	}
    }
    /* Record this tile position in the contact hash table */
    defViaPosition(posstr, cviadata->plane, rorig.r_xbot, rorig.r_ybot);
    he = HashFind(cviadata->defViaTable, posstr);
    HashSetValue(he, lefl);

    /* TxPrintf("Via name \"%s\" hashed as \"%s\"\n", lefl->canonName, posstr); */

    return 0;	/* Keep the search going */
}

/*
 *------------------------------------------------------------
 *
 * defGetType --
 *
 *	Retrieve the LEF/DEF name of a magic layer from the
 *	LefInfo hash table.
 *
 * Results:
 *	The "official" LEF/DEF layer name of the magic type.
 *
 * Side Effects:
 *	If "lefptr" is non-NULL, it is filled with a pointer
 *	to the appropriate lefLayer entry, or NULL if there
 *	is no corresponding entry.
 *------------------------------------------------------------
 */

const char *
defGetType(
    TileType ttype,
    lefLayer **lefptr,
    bool do_vias)
{
    HashSearch hs;
    HashEntry *he;
    lefLayer *lefl, *vialefl = (lefLayer *)NULL;
    int contact = DBIsContact(ttype) ? CLASS_VIA : CLASS_ROUTE;

    /* Pick up information from the original LefInfo hash table	*/
    /* entries created during read-in of the tech file.		*/

    if (LefInfo.ht_table != (HashEntry **) NULL)
    {
	HashStartSearch(&hs);
	while ((he = HashNext(&LefInfo, &hs)))
	{
	    lefl = (lefLayer *)HashGetValue(he);
	    if (lefl && (do_vias == FALSE) && (contact == CLASS_VIA) &&
			(lefl->lefClass == CLASS_VIA))
		continue;	/* Skip VIA definitions if do_vias is FALSE */
	    
	    if (lefl && ((contact == lefl->lefClass) ||
			((contact == CLASS_ROUTE) && (lefl->lefClass == CLASS_MASTER))))
		if ((lefl->type == ttype) || (lefl->obsType == ttype))
		{
		    /* Entries for vias read from LEF or DEF files have	*/
		    /* the same type as the cut layer, but the name is	*/
		    /* that of the via.  Look for the layer first.	*/

		    if ((contact == CLASS_VIA) && (lefl->info.via.lr != NULL))
		    {
			vialefl = lefl;
			continue;
		    }
		    if (lefptr) *lefptr = lefl;
		    return lefl->canonName;
		}
	}
    }

    if (vialefl != NULL)
    {
	if (lefptr) *lefptr = vialefl;
	return vialefl->canonName;
    }

    /* If we got here, there is no entry;  return NULL. */
    if (lefptr) *lefptr = (lefLayer *)NULL;
    return NULL;
}

/*
 *------------------------------------------------------------
 *
 * defWriteVias --
 *
 *	Output the VIAS section of a DEF file.  We equate magic
 *	contact areas with DEF "VIAS".  A separate via entry is
 *	generated for each unique geometry.  The exact output
 *	is determined from the CIF output rules.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF output file.
 *
 *------------------------------------------------------------
 */

void
defWriteVias(
    FILE *f,				/* File to write to */
    CellDef *rootDef,			/* Cell definition to use */
    float oscale,			/* Output scale factor */
    LefMapping *lefMagicToLefLayer,
    HashTable *defViaNames)		/* Vias to write */
{
    HashSearch hs;
    HashEntry *he;
    lefLayer *lefl;
    TileTypeBitMask *rMask;
    TileType ttype;
    Rect *r;
    LinkedRect *lr;
    float cscale;

    /* Use the information created by defCountVias() */

    cscale = CIFGetOutputScale(1);

    HashStartSearch(&hs);
    while ((he = HashNext(defViaNames, &hs)))
    {
	int size, sep, border;

	lefl = (lefLayer *)HashGetValue(he);
	if (!lefl) continue;

	fprintf(f, "   - %s", (char *)lefl->canonName);

	/* Generate squares for the area as determined	*/
	/* by the cifoutput section of the tech file	*/

	rMask = DBResidueMask(lefl->type);
	for (ttype = TT_TECHDEPBASE; ttype < DBNumUserLayers; ttype++)
	    if (TTMaskHasType(rMask, ttype) &&
			(lefMagicToLefLayer[ttype].lefName != NULL))
	    {
		r = &lefl->info.via.area;

		/* If an lr entry was made, then it includes	*/
		/* any required surround distance, so use that	*/
		/* rectangle instead of the via area.		*/

		for (lr =lefl->info.via.lr; lr; lr = lr->r_next)
		    if (lr->r_type == ttype)
			r = &lr->r_r;

		fprintf(f, "\n      + RECT %s ( %.10g %.10g ) ( %.10g %.10g )",
			lefMagicToLefLayer[ttype].lefName,
			(float)(r->r_xbot) * oscale / 2,
			(float)(r->r_ybot) * oscale / 2,
			(float)(r->r_xtop) * oscale / 2,
			(float)(r->r_ytop) * oscale / 2);
	    }

	/* Handle the contact cuts.	*/

	if (CIFGetContactSize(lefl->type, &size, &sep, &border))
	{
	    int i, j, nAc, nUp, pitch, left;
	    Rect square, rect = lefl->info.via.area, *r;
	    r = &rect;

	    /* Scale contact dimensions to the output units */
	    size *= oscale;
	    sep *= oscale;
	    border *= oscale;

	    size /= cscale;
	    sep /= cscale;
	    border /= cscale;

	    /* Scale the area to output units */
	    r->r_xbot *= oscale;
	    r->r_ybot *= oscale;
	    r->r_xtop *= oscale;
	    r->r_ytop *= oscale;

	    r->r_xbot /= 2;
	    r->r_ybot /= 2;
	    r->r_xtop /= 2;
	    r->r_ytop /= 2;

	    pitch = size + sep;
	    nAc = (r->r_xtop - r->r_xbot + sep - (2 * border)) / pitch;
	    if (nAc == 0)
	    {
		left = (r->r_xbot + r->r_xtop - size) / 2;
		nAc = 1;
		if (left < r->r_xbot)
		{
		    TxError("Warning: via size is %d but area width is %d!\n",
				size, (r->r_xtop - r->r_xbot));
		}
	    }
	    else
		left = (r->r_xbot + r->r_xtop + sep - (nAc * pitch)) / 2;

	    nUp = (r->r_ytop - r->r_ybot + sep - (2 * border)) / pitch;
	    if (nUp == 0)
	    {
		square.r_ybot = (r->r_ybot + r->r_ytop - size) / 2;
		nUp = 1;
		if (square.r_ybot < r->r_ybot)
		{
		    TxError("Warning: via size is %d but area height is %d!\n",
				size, (r->r_ytop - r->r_ybot));
		}
	    }
	    else
		square.r_ybot = (r->r_ybot + r->r_ytop + sep - (nUp * pitch)) / 2;

	    for (i = 0; i < nUp; i++)
	    {
		square.r_ytop = square.r_ybot + size;
		square.r_xbot = left;
		for (j = 0; j < nAc; j++)
		{
		     square.r_xtop = square.r_xbot + size;

		     fprintf(f, "\n      + RECT %s ( %.10g %.10g ) "
				"( %.10g %.10g )",
				lefMagicToLefLayer[lefl->type].lefName,
				(float)(square.r_xbot),
				(float)(square.r_ybot),
				(float)(square.r_xtop),
				(float)(square.r_ytop));
		     square.r_xbot += pitch;
		}
		square.r_ybot += pitch;
	    }
	}
	else
	    /* If we can't find the CIF/GDS parameters for cut	*/
	    /* generation, then output a single rectangle the	*/
	    /* size of the contact tile.			*/
	{
	    fprintf(f, "\n      + RECT %s ( %.10g %.10g ) ( %.10g %.10g )",
		lefMagicToLefLayer[lefl->type].lefName,
		(float)(lefl->info.via.area.r_xbot) * oscale / 2,
		(float)(lefl->info.via.area.r_ybot) * oscale / 2,
		(float)(lefl->info.via.area.r_xtop) * oscale / 2,
		(float)(lefl->info.via.area.r_ytop) * oscale / 2);
	}
	fprintf(f, " ;\n");
    }
}

/*
 *------------------------------------------------------------
 *
 * defFreeVias --
 *
 *	Free the via definitions made by defCountVias().
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Memory deallocation, including the hash table.
 *
 *------------------------------------------------------------
 */

static void
defFreeVias(
    HashTable *defViaNames)
{
    HashSearch hs;
    HashEntry *he;
    lefLayer *lefl;
    LinkedRect *lr;

    HashStartSearch(&hs);
    while ((he = HashNext(defViaNames, &hs)))
    {
	lefl = (lefLayer *)HashGetValue(he);
	if (!lefl) continue;

	free_magic1_t mm1 = freeMagic1_init();
	for (lr = lefl->info.via.lr; lr != NULL; lr = lr->r_next)
	    freeMagic1(&mm1, lr);
	freeMagic1_end(&mm1);
	freeMagic(lefl);
    }
    HashKill(defViaNames);
}

/*
 *------------------------------------------------------------
 *
 * defCountComponents --
 *
 *	First-pass function to count the number of cell
 *	uses (components) to be written to the DEF output
 *	file.
 *
 * Results:
 *	The total number of uses to be written.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

int
defCountComponents(
    CellDef *rootDef)
{
    pointertype total;
    int defCountCompFunc(CellUse *cellUse, pointertype *total);

    TxPrintf("Diagnostic:  Finding all components of cell %s\n", rootDef->cd_name);

    total = 0;
    DBCellEnum(rootDef, defCountCompFunc, (ClientData)&total);
    return (int)total;
}

/* Callback function used by defCountComponents */

int
defCountCompFunc(
    CellUse *cellUse,
    pointertype *total)
{
    /* Ignore any cellUse that does not have an identifier string. */
    if (cellUse->cu_id == NULL) return 0;

    /* Make sure that arrays are counted correctly */
    int sx = cellUse->cu_xhi - cellUse->cu_xlo + 1;
    int sy = cellUse->cu_yhi - cellUse->cu_ylo + 1;
    // TxPrintf("Diagnostic: cell %s %d %d\n", cellUse->cu_id, sx, sy);
    ASSERT(sx >= 0 && sy >= 0, "Valid array");
    (*total) += (unsigned long)sx * sy;	/* Increment the count of uses */

    return 0;	/* Keep the search going */
}

/*
 *------------------------------------------------------------
 *
 * defCountPins --
 *
 *	First-pass function to count the number of pins
 *	to be written to the DEF output file.
 *
 * Results:
 *	The total number of pins to be written.
 *
 * Side Effects:
 *	None.
 *
 *------------------------------------------------------------
 */

int
defCountPins(
    CellDef *rootDef)
{
    int total;
    Label *lab;

    TxPrintf("Diagnostic:  Finding all pins of cell %s\n", rootDef->cd_name);

    total = 0;
    for (lab = rootDef->cd_labels; lab; lab = lab->lab_next)
	if (lab->lab_flags & PORT_DIR_MASK)
	    total++;

    return total;
}

/*
 *------------------------------------------------------------
 *
 * defWritePins --
 *
 *	Output the PINS section of the DEF file.  This
 *	is a listing of all ports, their placement, and
 *	name.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output to the DEF file.
 *
 *------------------------------------------------------------
 */

void
defWritePins(
    FILE *f,				/* File to write to */
    CellDef *rootDef,			/* Cell definition to use */
    LefMapping *lefMagicToLefLayer,	/* Magic to LEF layer name mapping */
    float oscale)			/* Output scale factor */
{
    Label *lab;
    int lwidth, lheight;
    int dcenterx, dcentery;

    for (lab = rootDef->cd_labels; lab; lab = lab->lab_next)
    {
	if (lab->lab_flags & PORT_DIR_MASK)
	{
	    fprintf(f, "   - %s + NET %s\n", lab->lab_text, lab->lab_text);
	    if (lab->lab_flags & PORT_CLASS_MASK)
	    {
		fprintf(f, "     + DIRECTION ");
		switch (lab->lab_flags & PORT_CLASS_MASK)
		{
		    case PORT_CLASS_INPUT:
			fprintf(f, "INPUT");
			break;
		    case PORT_CLASS_OUTPUT:
			fprintf(f, "OUTPUT");
			break;
		    case PORT_CLASS_TRISTATE:
		    case PORT_CLASS_BIDIRECTIONAL:
			fprintf(f, "INOUT");
			break;
		    case PORT_CLASS_FEEDTHROUGH:
			fprintf(f, "FEEDTHRU");
			break;
		}
		fprintf(f, "\n");
	    }
	    if (lab->lab_flags & PORT_USE_MASK)
	    {
		fprintf(f, "     + USE ");
		switch (lab->lab_flags & PORT_USE_MASK)
		{
		    case PORT_USE_SIGNAL:
			fprintf(f, "SIGNAL");
			break;
		    case PORT_USE_ANALOG:
			fprintf(f, "ANALOG");
			break;
		    case PORT_USE_POWER:
			fprintf(f, "POWER");
			break;
		    case PORT_USE_GROUND:
			fprintf(f, "GROUND");
			break;
		    case PORT_USE_CLOCK:
			fprintf(f, "CLOCK");
			break;
		}
		fprintf(f, "\n");
	    }

	    lwidth = lab->lab_rect.r_xtop - lab->lab_rect.r_xbot;
	    lheight = lab->lab_rect.r_ytop - lab->lab_rect.r_ybot;

	    dcenterx = lab->lab_rect.r_xtop + lab->lab_rect.r_xbot;
	    dcentery = lab->lab_rect.r_ytop + lab->lab_rect.r_ybot;

	    fprintf(f, "     + PORT\n");
    	    if (lefMagicToLefLayer[lab->lab_type].lefName == NULL)
		TxError("No LEF layer corresponding to layer %s of pin \"%s\".\n",
			lab->lab_text,
			DBTypeLongNameTbl[lab->lab_type]);
	    else
		fprintf(f, "        + LAYER %s ( %.10g %.10g ) ( %.10g %.10g )",
    	    	    	lefMagicToLefLayer[lab->lab_type].lefName,
		    	oscale * (float)(-lwidth) / 2.0, oscale * (float)(-lheight) / 2.0,
		    	oscale * (float)lwidth / 2.0, oscale * (float)lheight / 2.0);

	    fprintf(f, "        + PLACED ( %.10g %.10g ) N ;\n",
			oscale * (float)dcenterx / 2.0, oscale * (float)dcentery / 2.0);
	}
    }
}

/*
 *------------------------------------------------------------
 *
 * defWriteBlockages --
 *
 *	Output the BLOCKAGES section of a DEF file.  Write
 *	geometry for any layer that is defined as an
 *	obstruction layer in the technology file "lef"
 *	section.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output written to the DEF output file.
 *
 *------------------------------------------------------------
 */

void
defWriteBlockages(
    FILE *f,				/* File to write to */
    CellDef *rootDef,			/* Cell definition to use */
    float oscale,			/* Output scale factor */
    LefMapping *MagicToLefTable)	/* Magic to LEF layer mapping */
{
    DefObsData defobsdata;
    lefLayer *lefl;
    int i, numblocks, nonempty, pNum;
    LinkedRect *lr;
    HashSearch hs;
    HashEntry *he;
    TileTypeBitMask ExtraObsLayersMask;

    /* Forward declarations */
    int defSimpleBlockageFunc(Tile *tile, TileType dinfo, DefObsData *defobsdata);
    int defblockageVisit(EFNode *node, int res, EFCapValue cap, DefObsData *defobsdata);

    defobsdata.def = rootDef;
    defobsdata.nlayers = 0;

    TTMaskZero(&ExtraObsLayersMask);

    /* Blockages are done by layer.  Create one blockage per route	*/
    /* layer, and ignore vias.						*/

    numblocks = 0;
    if (LefInfo.ht_table != (HashEntry **) NULL)
    {
	HashStartSearch(&hs);
	while ((he = HashNext(&LefInfo, &hs)))
	{
	    lefl = (lefLayer *)HashGetValue(he);
	    if (lefl != NULL)
		if ((lefl->lefClass == CLASS_ROUTE) || (lefl->lefClass == CLASS_VIA))
		    numblocks++;
	}

	defobsdata.nlayers = numblocks;
	defobsdata.blockMasks = (TileTypeBitMask *)mallocMagic(numblocks *
			sizeof(TileTypeBitMask));
	defobsdata.blockData = (LinkedRect **)mallocMagic(numblocks *
			sizeof(LinkedRect *));
	defobsdata.baseNames = (const char **)mallocMagic(numblocks *
			sizeof(char *));

	if (numblocks > 0)
	{
	    numblocks = 0;
	    HashStartSearch(&hs);
	    while ((he = HashNext(&LefInfo, &hs)))
	    {
		lefl = (lefLayer *)HashGetValue(he);
		if ((lefl != NULL) && ((lefl->lefClass == CLASS_ROUTE) ||
				(lefl->lefClass == CLASS_VIA)))
		{
		    const char *llayer;
		    if (lefl->lefClass == CLASS_ROUTE)
			llayer = lefl->canonName;
		    else
			llayer = MagicToLefTable[lefl->type].lefName;

		    defobsdata.baseNames[numblocks] = llayer;
		    TTMaskSetOnlyType(&defobsdata.blockMasks[numblocks], lefl->type);
		    if (lefl->obsType != -1)
		    {
		    	TTMaskSetType(&defobsdata.blockMasks[numblocks], lefl->obsType);
			/* If the obstruction type is not an active electrical
			 * type, then add it to the mask of layers to search
			 * separately from extracted nodes.
			 */
			if (!TTMaskHasType(&ExtCurStyle->exts_activeTypes,
					lefl->obsType))
			    TTMaskSetType(&ExtraObsLayersMask, lefl->obsType);
		    }
		    defobsdata.blockData[numblocks] = NULL;
		    numblocks++;
		}
	    }
	}
    }
    if (numblocks > 0)
	EFVisitNodes(defblockageVisit, (ClientData)&defobsdata);

    /* If obstruction types are marked as non-electrical layers (which
     * normally they are), then they will not be extracted as nodes.
     * Do a separate search on obstruction areas and add them to the
     * list of blockages.  To be considered, the layer must have a
     * corresponding LEF route or via layer type, that LEF record must
     * define an obstruction type, and that obstruction type must not
     * be in the active layer list.
     */

    for (pNum = PL_SELECTBASE; pNum < DBNumPlanes; pNum++)
    {
    	DBSrPaintArea((Tile *)NULL, rootDef->cd_planes[pNum], &TiPlaneRect,
		&ExtraObsLayersMask, defSimpleBlockageFunc,
		(ClientData)&defobsdata);
    }

    /* Quick check for presence of data to write */
 
    nonempty = 0;
    for (i = 0; i < numblocks; i++)
	if (defobsdata.blockData[i] != NULL)
	    nonempty++;

    if (nonempty > 0)
    {
    	fprintf(f, "BLOCKAGES %d ;\n", nonempty);

    	for (i = 0; i < numblocks; i++)
    	{
	    if (defobsdata.blockData[i] == NULL) continue;
	    fprintf(f, "   - LAYER %s", defobsdata.baseNames[i]);
	    free_magic1_t mm1 = freeMagic1_init();
	    for (lr = defobsdata.blockData[i]; lr; lr = lr->r_next)
	    {
	    	fprintf(f, "\n      RECT ( %.10g %.10g ) ( %.10g %.10g )",
				(float)(lr->r_r.r_xbot * oscale),
				(float)(lr->r_r.r_ybot * oscale),
				(float)(lr->r_r.r_xtop * oscale),
				(float)(lr->r_r.r_ytop * oscale));
		freeMagic1(&mm1, lr);
	    }
	    freeMagic1_end(&mm1);
            fprintf(f, " ;\n");
    	}
    	fprintf(f, "END BLOCKAGES\n\n");
    }
    freeMagic(defobsdata.blockData);
    freeMagic(defobsdata.blockMasks);
    freeMagic(defobsdata.baseNames);

}

int
defblockageVisit(
    EFNode *node,
    int res,
    EFCapValue cap,
    DefObsData *defobsdata)
{
    CellDef *def = defobsdata->def;
    TileType magictype;
    TileTypeBitMask tmask;
    int defBlockageGeometryFunc(Tile *tile, TileType dinfo, int plane,
		DefObsData *defobsdata);	/* Forward declaration */

    /* For regular nets, only count those nodes having port	*/
    /* connections.  For special nets, only count those nodes	*/
    /* that were marked with the EF_SPECIAL flag while counting	*/
    /* nets.							*/

    if ((node->efnode_flags & EF_PORT) || (node->efnode_flags & EF_SPECIAL))
	return 0;

    magictype = DBTechNameType(EFLayerNames[node->efnode_type]);
    ASSERT(magictype >= 0, "magictype<0");
    TTMaskZero(&tmask);
    TTMaskSetMask(&tmask, &DBConnectTbl[magictype]);

    /* Avoid attempting to extract an implicit substrate into DEF */
    if (node->efnode_type == TT_SPACE) return 0;

    DBSrConnect(def, &node->efnode_loc, &tmask, DBConnectTbl,
		&TiPlaneRect, defBlockageGeometryFunc,
		(ClientData)defobsdata);

    return 0;
}

/* Callback function for generating a linked list of blockage geometry	*/
/* for a net.								*/

int
defBlockageGeometryFunc(
    Tile *tile,			/* Tile being visited */
    TileType dinfo,		/* Split tile information */
    int plane,			/* Plane of the tile being visited */
    DefObsData *defobsdata)	/* Data passed to this function */
{
    TileType ttype = TiGetTypeExact(tile) | dinfo;
    TileType loctype;
    Rect r;
    LinkedRect *lr;
    int i;

    if (IsSplit(tile))
	loctype = (ttype & TT_SIDE) ? SplitRightType(tile) : SplitLeftType(tile); 
    else
	loctype = ttype;

    if (loctype == TT_SPACE) return 0;

    /* Dissolve stacked contacts */

    if (loctype >= DBNumUserLayers)
    {
	TileTypeBitMask *rMask;
	TileType rtype;

	rMask = DBResidueMask(loctype);
	for (rtype = TT_TECHDEPBASE; rtype < DBNumUserLayers; rtype++)
	    if (TTMaskHasType(rMask, rtype))
		if (DBPlane(rtype) == plane)
		{
		    loctype = rtype;
		    break;
		}
	if (rtype == DBNumUserLayers)
	    return 0;
    }

    for (i = 0; i < defobsdata->nlayers; i++)
	if (TTMaskHasType(&(defobsdata->blockMasks[i]), loctype))
	    break;

    if (i < defobsdata->nlayers)
    {
    	TiToRect(tile, &r);

	lr = (LinkedRect *)mallocMagic(sizeof(LinkedRect));
	lr->r_next = defobsdata->blockData[i];
	lr->r_type = loctype;
	lr->r_r = r;
	defobsdata->blockData[i] = lr;
    }

    return 0;
}

/* Callback function for generating a linked list of blockage geometry	*/
/* pulled from all non-electrical obstruction types.			*/

int
defSimpleBlockageFunc(
    Tile *tile,			/* Tile being visited */
    TileType dinfo,		/* Split tile information */
    DefObsData *defobsdata)	/* Data passed to this function */
{
    TileType ttype = TiGetTypeExact(tile) | dinfo;
    TileType loctype;
    Rect r;
    LinkedRect *lr;
    int i;

    if (IsSplit(tile))
	loctype = (ttype & TT_SIDE) ? SplitRightType(tile) : SplitLeftType(tile); 
    else
	loctype = ttype;

    if (loctype == TT_SPACE) return 0;

    for (i = 0; i < defobsdata->nlayers; i++)
	if (TTMaskHasType(&(defobsdata->blockMasks[i]), loctype))
	    break;

    if (i < defobsdata->nlayers)
    {
    	TiToRect(tile, &r);

	lr = (LinkedRect *)mallocMagic(sizeof(LinkedRect));
	lr->r_next = defobsdata->blockData[i];
	lr->r_type = loctype;
	lr->r_r = r;
	defobsdata->blockData[i] = lr;
    }

    return 0;
}

/*
 *------------------------------------------------------------
 *
 * defWriteComponents --
 *
 *	Output the COMPONENTS section of the DEF file.  This
 *	is a listing of all cell uses, their placement, and
 *	orientation.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	Output to the DEF file.
 *
 *------------------------------------------------------------
 */

void
defWriteComponents(
    FILE *f,				/* File to write to */
    CellDef *rootDef,			/* Cell definition to use */
    float oscale)			/* Output scale factor */
{
    DefData defdata;
    int defComponentFunc(CellUse *cellUse, DefData *defdata);		/* Forward declaration */

    defdata.f = f;
    defdata.scale = oscale;

    DBCellEnum(rootDef, defComponentFunc, (ClientData)&defdata);
}

/* Callback function used by defWriteComponents for array members */

int
arrayDefFunc(
    CellUse *use,		/* CellUse for array element */
    Transform *transform,	/* Transform from use to parent */
    int x,			/* Indices of element */
    int y,
    DefData *defdata)
{
    int sx = use->cu_xhi - use->cu_xlo;
    int sy = use->cu_yhi - use->cu_ylo;
    char idx[32];
    Rect box, rect, *r;

    idx[0] = 0;

    if (sy) sprintf(idx, "%d%s", y, sx ? "," : "");
    if (sx) sprintf(idx + strlen(idx), "%d", x);

    r = &use->cu_def->cd_bbox;

    if (use->cu_def->cd_flags & CDFIXEDBBOX)
    {
	PropertyRecord *proprec;
	bool found;

	proprec = DBPropGet(use->cu_def, "FIXED_BBOX", &found);
	if (found)
	{
	    if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
			(proprec->prop_len == 4))
	    {
		rect.r_xbot = proprec->prop_value.prop_integer[0];
		rect.r_ybot = proprec->prop_value.prop_integer[1];
		rect.r_xtop = proprec->prop_value.prop_integer[2];
		rect.r_ytop = proprec->prop_value.prop_integer[3];
		r = &rect;
	    }
	}
    }

    GeoTransRect(transform, r, &box);

    fprintf(defdata->f, "   - %s[%s] %s\n      + PLACED ( %.10g %.10g ) %s ;\n",
		use->cu_id, idx, use->cu_def->cd_name,
		(float)(box.r_xbot) * defdata->scale,
		(float)(box.r_ybot) * defdata->scale,
		defTransPos(&use->cu_transform));
    return 0;
}

/* Callback function used by defWriteComponents */

int
defComponentFunc(
    CellUse *cellUse,
    DefData *defdata)
{
    FILE *f = defdata->f;
    float oscale = defdata->scale;
    char *nameroot;
    Rect *r, rect, bbrect, defrect;
    int xoff, yoff;

    /* Ignore any cellUse that does not have an identifier string. */
    if (cellUse->cu_id == NULL) return 0;

    if (cellUse->cu_xlo != cellUse->cu_xhi || cellUse->cu_ylo != cellUse->cu_yhi) {
	/* expand the array */
	DBArraySr(cellUse, &cellUse->cu_bbox, arrayDefFunc, defdata);
	return 0;
    }

    /* In case the cd_name contains a path component (it's not supposed to),	*/
    /* remove it.								*/

    nameroot = strrchr(cellUse->cu_def->cd_name, '/');
    if (nameroot != NULL)
	nameroot++;
    else
	nameroot = cellUse->cu_def->cd_name;

    r = &cellUse->cu_def->cd_bbox;

    xoff = yoff = 0;
    if (cellUse->cu_def->cd_flags & CDFIXEDBBOX)
    {
	PropertyRecord *proprec;
	bool found;

	proprec = DBPropGet(cellUse->cu_def, "FIXED_BBOX", &found);
	if (found)
	{
	    if ((proprec->prop_type == PROPERTY_TYPE_DIMENSION) &&
			(proprec->prop_len == 4))
	    {
	 	rect.r_xbot = proprec->prop_value.prop_integer[0];
	 	rect.r_ybot = proprec->prop_value.prop_integer[1];
	 	rect.r_xtop = proprec->prop_value.prop_integer[2];
	 	rect.r_ytop = proprec->prop_value.prop_integer[3];

		r = &rect;
		GeoTransRect(&cellUse->cu_transform, &rect, &bbrect);
		GeoTransRect(&cellUse->cu_transform, &cellUse->cu_def->cd_bbox, &defrect);
		xoff = bbrect.r_xbot - defrect.r_xbot;
		yoff = bbrect.r_ybot - defrect.r_ybot;
	    }
	}
    }

    fprintf(f, "   - %s %s\n      + PLACED ( %.10g %.10g ) %s ;\n",
		cellUse->cu_id, nameroot,
		(float)(cellUse->cu_bbox.r_xbot - r->r_ll.p_x + xoff)
		* oscale,
		(float)(cellUse->cu_bbox.r_ybot - r->r_ll.p_y + yoff)
		* oscale,
		defTransPos(&cellUse->cu_transform));

    return 0;	/* Keep the search going */
}

/*
 *------------------------------------------------------------
 *
 * defMakeInverseLayerMap ---
 *
 *	Generate an array of pointers to lefLayer structures for each
 *	magic type so we can do a quick lookup when searching over tiles.
 *
 * Results:
 *	Pointer to the inverse layer map.
 *
 * Side effects:
 *	Memory is allocated for the map structure array.
 *
 *------------------------------------------------------------
 */

LefMapping *
defMakeInverseLayerMap(
    bool do_vias)
{
    LefMapping *lefMagicToLefLayer;
    lefLayer *lefl;
    TileType i;
    const char *lefname;

    lefMagicToLefLayer = (LefMapping *)mallocMagic(DBNumTypes
		* sizeof(LefMapping));
    memset(lefMagicToLefLayer, 0, sizeof(LefMapping) * TT_TECHDEPBASE);
    for (i = TT_TECHDEPBASE; i < DBNumTypes; i++)
    {
	lefname = defGetType(i, &lefl, do_vias);
	lefMagicToLefLayer[i].lefName = lefname;
	lefMagicToLefLayer[i].lefInfo = lefl;
    }
    return lefMagicToLefLayer;
}

/*
 *------------------------------------------------------------
 *
 * DefWriteAll --
 *
 * Results:
 *
 * Side Effects:
 *
 *------------------------------------------------------------
 */

/* To do:  routine DefWriteAll().					*/

/* DEF does not handle hierarchy.  However, we should assume that we	*/
/* want to write out a DEF file for each cell in the hierarchy.  But,	*/
/* we should stop at any cells defining ports, assuming that they are	*/
/* standard cells and not part of the routing.				*/

/* Maybe there should be a method for specifying that any hierarchy	*/
/* should be flattened when writing to the DEF file output.		*/


/*
 *------------------------------------------------------------
 *
 * DefWriteCell --
 *
 *	Write DEF-format output for the indicated cell.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Writes a single .def file to disk.
 *
 *------------------------------------------------------------
 */

void
DefWriteCell(
    CellDef *def,		/* Cell being written */
    char *outName,		/* Name of output file, or NULL. */
    bool allSpecial,		/* Treat all nets as SPECIALNETS? */
    int units,			/* Force units to this value (default 1000) */
    bool simpleRules)		/* Only list changed layers in non-default rules */
{
    char *filename, *filename1, *filename2;
    char line[2048];
    FILE *f, *f2;		/* Break output file into parts */
    NetCount nets;
    int total, numrules;
    float scale;
    HashTable defViaTable, defViaNames;

    LefMapping *lefMagicToLefLayer;
    HashEntry *he;
    HashSearch hs;

    /* Note that "1" corresponds to "1000" in the header UNITS line,	*/
    /* or units of nanometers.  10 = centimicrons, 1000 = microns.	*/

    scale = CIFGetOutputScale(1000) * units;

    if (!strcmp(def->cd_name, UNNAMED))
    {
	TxError("Please name the cell before generating DEF.\n");
	return;
    }

    f = lefFileOpen(def, outName, ".def", "w", &filename);

    TxPrintf("Generating DEF output %s for cell %s:\n", filename, def->cd_name);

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
    filename1 = StrDup((char **)NULL, filename);

    char *outName_part;
    {   /* use the 'filename' given back from lefFileOpen() */
        outName_part = mallocMagic(strlen(filename)+strlen("_part")+1);
        ASSERT(outName_part, "outName_part");
        strcpy(outName_part, filename);
        char *cp = strrchr(outName_part, '.');
        if (cp)
           *cp = '\0'; /* remove extn */
        strcat(outName_part, "_part");
    }

    defWriteHeader(def, f, scale, units);

    HashInit(&defViaTable, 256, HT_STRINGKEYS);
    HashInit(&defViaNames, 32, HT_STRINGKEYS);

    lefMagicToLefLayer = defMakeInverseLayerMap(LAYER_MAP_VIAS);

    /* Vias---magic contact areas are reported as vias. */
    total = defCountVias(def, lefMagicToLefLayer, &defViaTable,
		&defViaNames, scale);
    fprintf(f, "VIAS %d ;\n", total);
    if (total > 0)
	defWriteVias(f, def, scale, lefMagicToLefLayer, &defViaNames);
    fprintf(f, "END VIAS\n\n");

    /* Components (i.e., cell uses) */
    total = defCountComponents(def);
    fprintf(f, "COMPONENTS %d ;\n", total);
    if (total > 0)
	defWriteComponents(f, def, scale);
    fprintf(f, "END COMPONENTS\n\n");

    /* Pins---assume no pins (for now) */
    total = defCountPins(def);
    fprintf(f, "PINS %d ;\n", total);
    if (total > 0)
	defWritePins(f, def, lefMagicToLefLayer, scale);
    fprintf(f, "END PINS\n\n");

    /* Count the number of nets and "special" nets */
    nets = defCountNets(def, allSpecial);

    /* Not done yet with output, so keep this file open. . . */

    f2 = lefFileOpen(def, outName_part, ".def", "w", &filename);

    if (f2 == NULL)
    {
#ifdef MAGIC_WRAPPER
	TxError("Cannot open output file %s (%s).\n", filename,
		strerror(errno));
#else
	TxError("Cannot open output file: ");
	perror(filename);
#endif
	/* If part 2 cannot be opened, remove part 1 */
	fclose(f);
	unlink(filename1);
	freeMagic(filename1);
	freeMagic(outName_part);
	return;
    }
    filename2 = StrDup((char **)NULL, filename);

    /* "Special" nets---nets matching $GND, $VDD, or $globals(*) 	*/
    if (nets.special > 0)
    {
	fprintf(f2, "SPECIALNETS %d ;\n", nets.special);
	defWriteNets(f2, def, scale, lefMagicToLefLayer, &defViaTable,
		(allSpecial) ?  ALL_SPECIAL : DO_SPECIAL);
	fprintf(f2, "END SPECIALNETS\n\n");
    }

    /* "Regular" nets */
    if (nets.regular > 0)
    {
	fprintf(f2, "NETS %d ;\n", nets.regular);
	defWriteNets(f2, def, scale, lefMagicToLefLayer, &defViaTable, DO_REGULAR);
	fprintf(f2, "END NETS\n\n");
    }
    fclose(f2);

    /* Now that nets have been written, the nondefault rules can be generated */

    /* Nondefault rules */
    numrules = LefNonDefaultRules.ht_nEntries;
    if (numrules > 0)
    {
	LefRules *nrules;
	lefRule *rule;

	fprintf(f, "NONDEFAULTRULES %d ;\n", numrules);
	HashStartSearch(&hs);
	while ((he = HashNext(&LefNonDefaultRules, &hs)))
	{
	    nrules = (LefRules *)HashGetValue(he);
	    fprintf(f, "  - %s", nrules->name);

	    for (rule = nrules->rule; rule; rule = rule->next)
	    {
		fprintf(f, "\n     + LAYER %s WIDTH %.10g",
			rule->lefInfo->canonName, (float)rule->width * scale);
		if (rule->extend > 0)
		    fprintf(f, " WIREEXT %.10g",
				(float)rule->extend * scale / 2.0);
	    }

	    /* The DEF specification says that every non-default rule must
	     * specify a width for every routing layer, so follow the layers
	     * of the rule with all of the others at their default widths.
	     * If a technology LEF file was read, then ignore layers which
	     * are only in the technology file, since other tools do not
	     * know about them.
	     *
	     * With "simpleRules", leave them out:  a layer that is not in
	     * the rule has its default width, which is all that a reader
	     * needs to know.
	     */
	    if (!simpleRules && (LefInfo.ht_table != (HashEntry **)NULL))
	    {
		HashSearch hs2;
		HashEntry *he2;
		lefLayer *lefl2;
		int defwidth;
		bool haslef = FALSE;

		HashStartSearch(&hs2);
		while ((he2 = HashNext(&LefInfo, &hs2)))
		{
		    lefl2 = (lefLayer *)HashGetValue(he2);
		    if ((lefl2 != NULL) && (lefl2->lefClass == CLASS_ROUTE)
				&& lefl2->info.route.fromLef)
			haslef = TRUE;
		}

		HashStartSearch(&hs2);
		while ((he2 = HashNext(&LefInfo, &hs2)))
		{
		    lefl2 = (lefLayer *)HashGetValue(he2);
		    if ((lefl2 != NULL) && (lefl2->lefClass == CLASS_ROUTE))
		    {
			/* Avoid duplicate entries per route layer */
			if (lefl2->refCnt < 0) continue;
			lefl2->refCnt = -lefl2->refCnt;

			/* Ignore obstruction layers */
			if (lefl2->type == -1) continue;

			if (haslef && !lefl2->info.route.fromLef) continue;

			/* Only output rules here for routing layers that
			 * are not represented in the non-default ruleset.
			 */
			for (rule = nrules->rule; rule; rule = rule->next)
			    if (lefl2->type == rule->lefInfo->type)
				break;
			if (rule != NULL) continue;

			defwidth = LefGetRouteWidth(lefl2);
			fprintf(f, "\n     + LAYER %s WIDTH %.10g",
				lefl2->canonName, (float)defwidth * scale);
		    }
		}

		/* Put the reference counts back to the way they were */
		HashStartSearch(&hs2);
		while ((he2 = HashNext(&LefInfo, &hs2)))
		{
		    lefl2 = (lefLayer *)HashGetValue(he2);
		    if ((lefl2 != NULL) && (lefl2->refCnt < 0))
			lefl2->refCnt = -lefl2->refCnt;
		}
	    }
	    fprintf(f, " ;\n");
	}
	fprintf(f, "END NONDEFAULTRULES\n\n");
    }

    /* Append contents of file with NETS and SPECIALNETS sections */

    f2 = lefFileOpen(def, outName_part, ".def", "r", &filename);
    if (f2 == NULL)
    {
	/* This should not happen because the file was just written. . . */
#ifdef MAGIC_WRAPPER
	TxError("Cannot open input file %s (%s).\n", filename,
		strerror(errno));
#else
	TxError("Cannot open input file: ");
	perror(filename);
#endif
	/* If part 2 cannot be opened, remove part 1 */
	fclose(f);
	unlink(filename1);
        freeMagic(filename1);
        freeMagic(filename2);
	freeMagic(outName_part);
	return;
    }
    while (fgets(line, sizeof line, f2) != NULL) fprintf(f, "%s", line);
    fclose(f2);
    freeMagic(outName_part);

    /* Blockages */
    defWriteBlockages(f, def, scale, lefMagicToLefLayer);

    fprintf(f, "END DESIGN\n\n");
    fclose(f);

    /* Remove the temporary file of nets */
    unlink(filename2);

    freeMagic(filename1);
    freeMagic(filename2);

    if (nets.has_nets) {
	EFFlatDone(NULL);
	EFDone(NULL);
    }

    /* To do:  Clean up nondefault rules tables */

    freeMagic((char *)lefMagicToLefLayer);
    HashKill(&defViaTable);
    defFreeVias(&defViaNames);
}

