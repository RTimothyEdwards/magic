/*
 * CalmaReadcell.c --
 *
 * Input of Calma GDS-II stream format.
 * Processing for cells.
 *
 *     *********************************************************************
 *     * Copyright (C) 1985, 1990 Regents of the University of California. *
 *     * Permission to use, copy, modify, and distribute this              *
 *     * software and its documentation for any purpose and without        *
 *     * fee is hereby granted, provided that the above copyright          *
 *     * notice appear in all copies.  The University of California        *
 *     * makes no representations about the suitability of this            *
 *     * software for any purpose.  It is provided "as is" without         *
 *     * express or implied warranty.  Export of this software outside     *
 *     * of the United States of America may require an export license.    *
 *     *********************************************************************
 */

#ifndef lint
static const char rcsid[] __attribute__ ((unused)) = "$Header: /usr/cvsroot/magic-8.0/calma/CalmaRdcl.c,v 1.5 2010/06/25 13:59:24 tim Exp $";
#endif  /* not lint */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/types.h>
#include <netinet/in.h>

#include "utils/magic.h"
#include "utils/geometry.h"
#include "tiles/tile.h"
#include "utils/utils.h"
#include "utils/hash.h"
#include "database/database.h"
#include "database/databaseInt.h"
#include "utils/malloc.h"
#include "utils/tech.h"
#include "cif/cif.h"
#include "cif/CIFint.h"
#include "cif/CIFread.h"
#include "utils/signals.h"
#include "windows/windows.h"
#include "dbwind/dbwind.h"
#include "utils/styles.h"
#include "textio/textio.h"
#include "calma/calmaInt.h"
#include "calma/calma.h"

/* C99 compat */
#include "drc/drc.h"

int calmaNonManhattan;
int CalmaFlattenLimit = 10;
int NameConvertErrors = 0;
bool CalmaRewound = FALSE;
bool CalmaRecordPaths = FALSE;
TileTypeBitMask *CalmaMaskHints = NULL;

extern HashTable calmaDefInitHash;
extern int CalmaPolygonCount;

/*
 * GDS magnification:  A magic cell use cannot be scaled, so a magnified
 * instance is read as an instance of a copy of the cell, read from the
 * GDS file with the input scale factors multiplied by the magnification.
 * calmaMagNum / calmaMagDen is the total magnification of the structure
 * currently being read (more than 1/1 inside a magnified copy, where
 * the subcells must be magnified, too), and calmaMagName is the name to
 * give to the next structure read (the magnified copy).
 */

static int calmaMagNum = 1;
static int calmaMagDen = 1;
static char *calmaMagName = NULL;

/* Largest denominator used to represent a magnification as a fraction */
#define CALMA_MAG_MAXDEN 10000

/* forward declarations */
int calmaElementSref(char *filename);
bool calmaParseElement(char *filename, int *pnsrefs, int *pnpaths);
void calmaUniqueCell(char *sname);
CellDef *calmaMagnifiedCell(char *filename, char *sname, double dmag);

/* Structure used when flattening the GDS hierarchy on read-in */

typedef struct {
    Plane *plane;
    Transform *trans;
} GDSCopyRec;

/* Added by NP 8/11/04 */

/*
 * ----------------------------------------------------------------------------
 *
 * calmaSetPosition --
 *
 *  This routine sets the file pointer calmaInputFile to the start
 *  of the CellDefinition "sname". It starts the search from the
 *  current position and looks forward to find the Cell Definition
 *  named "sname".
 *
 * Results:
 *	Current position of file pointer before it jumps to the
 *	definition of cell "sname" (if it exists, otherwise, returns
 *	end-of-file).
 *
 * Side Effects:
 *	The file position is set to the definition of cell "sname". If
 *	"sname" does not exist in the GDS stream file, the pointer is
 *	set to the end of the file.
 *
 * ----------------------------------------------------------------------------
 */

OFFTYPE
calmaSetPosition(
    char *sname)
{
    OFFTYPE originalPos = 0, currentPos = 0;
    int nbytes, rtype;
    char *strname = NULL;
    int strRecSize = 0;
    bool found = FALSE;

    originalPos = FTELL(calmaInputFile);

    while (FEOF(calmaInputFile) == 0)
    {
        do
        {
             READRH(nbytes, rtype);      /* Read header	*/
             if (nbytes <= 0) break;

             /* Skip no of bytes in record header until
              * we reach to next structure record.
              */
             FSEEK(calmaInputFile, nbytes - CALMAHEADERLENGTH, SEEK_CUR);
        } while (rtype != CALMA_BGNSTR);
        if (nbytes <= 0) break;

        calmaReadStringRecord(CALMA_STRNAME, &strname);
        if ((strcmp(sname, strname)) == 0)
        {
             /* If name if structure matches with given name,
              * we got that Cell Defination. Set position of
              * file to start of that structure.
              */
             strRecSize = strlen(strname);
             if (strRecSize & 01) strRecSize++;
             FSEEK(calmaInputFile, -(nbytes + strRecSize + CALMAHEADERLENGTH),
				SEEK_CUR);
	     freeMagic(strname);
	     return originalPos;
        }
	freeMagic(strname);
    }

    /* Ran out of file.  It's possible that we were seeking ahead to a
     * definition that called something that was defined between it and
     * our previous position, so we will rewind the file and try again.
     * If that doesn't work, then the cell is not defined in the file.
     */

    if (originalPos != 0)
    {
	REWIND(calmaInputFile);
	CalmaRewound = TRUE;
	calmaSetPosition(sname);
	if (!CalmaPostOrder)
	    CalmaReadError("Rewinding input.  Cells may have been instanced before "
		    "they were defined.  Consider using \"gds ordering on\".\n");
	return originalPos;
    }

    /* Avoid generating an error message in the case that the cell is not in
     * the GDS file but is in memory.  Assume that such a case is intentional,
     * meaning the GDS library is an addendum and the proper library it
     * depends on was read first as intended.
     */
    if (DBCellLookDef(sname) == NULL)
        CalmaReadError("Cell \"%s\" is used but not defined in this file.\n",
		sname);

    return originalPos;
}

/* Added by NP 8/11/04 */

/*
 * ----------------------------------------------------------------------------
 *
 * calmaNextCell --
 *
 *   This routine sets the file pointer to next Cell Definition
 *   in the GDS stream. It goes only in the forward direction
 *   from the current position of the file pointer.
 *
 * Results:
 *	None.
 *
 * Side Effects:
 *	File pointer set to start of next Cell definition.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaNextCell(void)
{
    int nbytes, rtype;

    if (FEOF(calmaInputFile) == 0)
    {
        do
        {
             READRH(nbytes, rtype);      /* Read header */
             if (nbytes <= 0)
             {
                /* We have reached the end of the file unexpectedly.
		 * try to set the file pointer somewhere sane, but
		 * it will likely dump an error later on.
		 */
                FSEEK(calmaInputFile, -(CALMAHEADERLENGTH), SEEK_END);
                return;
             }

             /* Skip no. of bytes in record header to reach the next
	      * structure record.
              */
             FSEEK(calmaInputFile, nbytes - CALMAHEADERLENGTH, SEEK_CUR);
        } while((rtype != CALMA_BGNSTR) && (rtype != CALMA_ENDLIB));

	FSEEK(calmaInputFile, -nbytes, SEEK_CUR);
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaExact --
 *
 * When dictated to flatten small cells (e.g., vias which have been placed
 * into their own cells to make use of GDS arrays), instead of calling
 * CIFPaintCurrent(), we just transfer the planes of cifCurReadPlanes to
 * the current cell, and swap the planes from the current cell into the
 * pointer array for cifCurReadPlanes, so we don't have to free and
 * reallocate any memory for the operation.  Flag the cell as being a
 * CIF cell, so that it can be destroyed after read-in and flattening.
 *
 * Results:
 *	Pointer to the plane structure created to hold the GDS data.
 *
 * Side Effects:
 *	Swaps the planes of cifReadCellDef with cifCurReadPlanes.
 *
 * ----------------------------------------------------------------------------
 */

Plane **
calmaExact(void)
{
    int pNum;
    Plane *newplane;
    Plane **parray;

    /* Forward reference */
    int gdsCopyPaintFunc(Tile *tile, TileType dinfo, GDSCopyRec *gdsCopyRec);

    parray = (Plane **)mallocMagic(MAXCIFRLAYERS * sizeof(Plane *));

    for (pNum = 0; pNum < MAXCIFRLAYERS; pNum++)
    {
	if (cifCurReadPlanes[pNum] != NULL)
	{
	    GDSCopyRec gdsCopyRec;

	    newplane = DBNewPlane((ClientData) TT_SPACE);
	    DBClearPaintPlane(newplane);

	    gdsCopyRec.plane = newplane;
	    gdsCopyRec.trans = NULL;
	    DBSrPaintArea((Tile *)NULL, cifCurReadPlanes[pNum], &TiPlaneRect,
		&DBAllButSpaceBits, gdsCopyPaintFunc, &gdsCopyRec);
	    parray[pNum] = newplane;
	}
	else
	    parray[pNum] = NULL;
    }

    /* Clear out the current paint planes for the next cell */
    for (pNum = 0; pNum < MAXCIFRLAYERS; pNum++)
	DBClearPaintPlane(cifCurReadPlanes[pNum]);

    return parray;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaFlattenPolygonFunc --
 *
 * Polygons have been dropped into subcells by default for
 * efficiency in reading.  If the "subcell polygons" option
 * has not been selected, then flatten these cells into the
 * layout and delete the cells.  This seems inefficient but
 * in fact can be much faster than reading the polygons
 * directly into the cell from GDS.
 *
 * Return value:
 *	Return 0 to keep the search going
 *
 * Side effects:
 *	Polygons are copied from use->cu_def to parent.
 *	use->cu_def is deleted.
 *
 * ----------------------------------------------------------------------------
 */

int
calmaFlattenPolygonFunc(
    CellUse *use,
    CellDef *parent)
{
    int i;
    CellUse dummy;
    SearchContext scx;
    HashEntry *he;

    if (use->cu_def == NULL || use->cu_def->cd_name == NULL) return 0;
    if (strncmp(use->cu_def->cd_name, "polygon", 7)) return 0;

    dummy.cu_transform = GeoIdentityTransform;
    dummy.cu_id = NULL;
    dummy.cu_def = parent;
    scx.scx_use = use;
    scx.scx_area = use->cu_bbox;
    scx.scx_trans = GeoIdentityTransform;
    DBCellCopyAllPaint(&scx, &DBAllButSpaceAndDRCBits, 0, &dummy);
    DBDeleteCellNoModify(use);
    HashRemove(&CifCellTable, use->cu_def->cd_name);
    /* There should only be one use, so it can just be cleared */
    use->cu_def->cd_parents = (CellUse *)NULL;
    DBCellDeleteDef(use->cu_def);

    return 0;	/* Keep the search going */
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaParseStructure --
 *
 * Process a complete GDS-II structure (cell) including its closing
 * CALMA_ENDSTR record.  In the event of a syntax error, we skip
 * ahead to the closing CALMA_ENDSTR, output a warning, and keep going.
 *
 * Results:
 *	TRUE if successful, FALSE if the next item in the input is
 *	not a structure.
 *
 * Side effects:
 *	Reads a new cell.
 *	Consumes input.
 *
 * ----------------------------------------------------------------------------
 */

bool
calmaParseStructure(
    char *filename)		/* Name of the GDS file read */
{
    static const int structs[] = { CALMA_STRCLASS, CALMA_STRTYPE, -1 };
    int nbytes = -1, rtype = 0, nsrefs, osrefs, npaths;
    char *strname = NULL;
    HashEntry *he;
    int timestampval = 0;
    int suffix;
    int mfactor;
    int locPolygonCount;
    OFFTYPE filepos;
    bool was_called = FALSE;
    bool was_initialized;
    bool predefined;
    bool do_flatten;
    bool isMagnified;
    CellDef *def;
    Label *lab;

    locPolygonCount = CalmaPolygonCount;

    /* If this is being read as a magnified copy of the structure,	*/
    /* then the copy gets the name set by calmaMagnifiedCell().	*/
    isMagnified = (calmaMagName != NULL);

    /* Make sure this is a structure; if not, let the caller know we're done */
    PEEKRH(nbytes, rtype);
    if (nbytes <= 0 || rtype != CALMA_BGNSTR)
	return (FALSE);

    /* Read the structure name */
    was_initialized = FALSE;
    predefined = FALSE;
    if (!calmaReadStampRecord(CALMA_BGNSTR, &timestampval)) goto syntaxerror;
    if (!calmaReadStringRecord(CALMA_STRNAME, &strname)) goto syntaxerror;
    if (isMagnified)
    {
	freeMagic(strname);
	strname = StrDup((char **)NULL, calmaMagName);
	calmaMagName = NULL;
    }

    /* Remove the structure if its name matches a "gds stripglob"	*/
    /* pattern.  Uses of the cell are kept, and refer to an empty cell. */

    if (!isMagnified && CalmaStripMatch(strname))
    {
	TxPrintf("Stripping \"%s\".\n", strname);
	freeMagic(strname);
	return calmaSkipTo(CALMA_ENDSTR);
    }

    /* KLayout compatibility level:					*/
    /* KLayout saves library and PCell information in a structure that	*/
    /* is not part of the layout.  Read the information and discard the	*/
    /* structure.							*/

    if (!isMagnified && !strcmp(strname, CALMA_CONTEXT_CELL))
    {
	TxPrintf("Reading KLayout context information.\n");
	freeMagic(strname);
	return calmaReadContextCell();
    }

    TxPrintf("Reading \"%s\".\n", strname);

    /* Used for read-only and annotated LEF views */
    filepos = FTELL(calmaInputFile);

    /* Set up the cell definition */
    he = HashFind(&calmaDefInitHash, strname);
    if ((def = (CellDef *)HashGetValue(he)) != NULL)
    {
	if (def->cd_flags & CDPRELOADED)
	{
	    /* Cell definition was read ahead due to option "flatten"	*/
	    /* or "flatglob".  Do not complain about seeing it again.	*/
	    def->cd_flags &= ~CDPRELOADED;
	    calmaNextCell();
	    return TRUE;
	}

	if (def->cd_flags & CDPROCESSEDGDS)
	{
	    /* If cell definition was marked as processed, then skip	*/
	    /* (NOTE:  This is probably a bad policy in general)	*/
	    /* However, if post-ordering is set, then this cell was	*/
	    /* probably just read earlier, so don't gripe about it.	*/

	    if (!CalmaPostOrder && !CalmaRewound)
	    {
		cifReadCellDef = def;
		CalmaReadError("Cell \"%s\" was already defined in this file.\n",
				strname);
		CalmaReadError("Ignoring duplicate definition\n");
	    }
	    calmaNextCell();
	    return TRUE;
	}
	else
	{
	    char *newname;

	    cifReadCellDef = def;
	    CalmaReadError("Cell \"%s\" was already defined in this file.\n",
				strname);
	    newname = (char *)mallocMagic(strlen(strname) + 20);
	    for (suffix = 1; HashGetValue(he) != NULL; suffix++)
	    {
		(void) sprintf(newname, "%s_%d", strname, suffix);
		he = HashFind(&calmaDefInitHash, newname);
	    }
	    CalmaReadError("Giving this cell a new name: %s\n", newname);
	    freeMagic(strname);
	    strname = mallocMagic(strlen(newname) + 1);
	    strcpy(strname, newname);
	    freeMagic(newname);
	}
    }
    if (CalmaUnique) calmaUniqueCell(strname);	/* Ensure uniqueness */
    cifReadCellDef = calmaFindCell(strname, &was_called, &predefined);
    HashSetValue(he, cifReadCellDef);

    /* A magnified copy is always generated from the GDS file */
    if (isMagnified) predefined = FALSE;

    if (predefined == TRUE)
    {
	bool isAbstract;

	/* If the cell was predefined, the "noduplicates" option was
	 * invoked, and the existing cell is an abstract view, then
	 * annotate the cell with the GDS file pointers to the cell
	 * data, and the GDS filename.
	 */
	DBPropGet(cifReadCellDef, "LEFview", &isAbstract);
	if (!isAbstract)
	{
	    calmaNextCell();
	    return TRUE;
	}
	calmaSkipTo(CALMA_ENDSTR);
    }
    else
    {
	DBCellClearDef(cifReadCellDef);
	DBCellSetAvail(cifReadCellDef);
	cifCurReadPlanes = cifSubcellPlanes;
	cifReadCellDef->cd_flags &= ~CDDEREFERENCE;

	/* Set timestamp from the GDS cell's creation time	*/
	/* timestamp, unless "calma datestamp" was specified	*/
	/* with a value, in which case use that value.		*/

	if (CalmaDateStamp == NULL)
	    cifReadCellDef->cd_timestamp = timestampval;
	else
	{
	    cifReadCellDef->cd_timestamp = *CalmaDateStamp;
	    if (*CalmaDateStamp != (time_t)0)
		cifReadCellDef->cd_flags |= CDFIXEDSTAMP;
	}

	/* For read-only cells, set flag in def.  A magnified copy	*/
	/* is not read-only, as its contents are not those of the GDS	*/
	/* structure.							*/
	if (CalmaReadOnly && !isMagnified)
	    cifReadCellDef->cd_flags |= CDVENDORGDS;

	/* Skip CALMA_STRCLASS or CALMA_STRTYPE */
	calmaSkipSet(structs);

	/* Initialize the hash table for layer errors */
	HashInit(&calmaLayerHash, 32, sizeof (CalmaLayerType) / sizeof (unsigned));
	was_initialized = TRUE;

	/* Body of structure: a sequence of elements */
	osrefs = nsrefs = 0;
	npaths = 0;
	calmaNonManhattan = 0;

	while (calmaParseElement(filename, &nsrefs, &npaths))
    	{
	    if (SigInterruptPending)
	    	goto done;
	    if (nsrefs > osrefs && (nsrefs % 5000) == 0)
	   	TxPrintf("    %d uses\n", nsrefs);
	    osrefs = nsrefs;
	    calmaNonManhattan = 0;
	}
    }

    if ((CalmaReadOnly && !isMagnified) || predefined)
    {
	PropertyRecord *proprec;
	char *cstring;

	/* Substitute variable for PDK path or ~ for home directory	*/
	/* the same way that cell references are handled in .mag files.	*/
	cstring = DBPathSubstitute(filename, cifReadCellDef);

	proprec = (PropertyRecord *)mallocMagic(dlongPropertyRecordSize(1));
	proprec->prop_type = PROPERTY_TYPE_DOUBLE;
	proprec->prop_len = 1;
	proprec->prop_value.prop_double[0] = filepos;
	DBPropPut(cifReadCellDef, "GDS_START", (ClientData)proprec);

	filepos = FTELL(calmaInputFile);

	proprec = (PropertyRecord *)mallocMagic(dlongPropertyRecordSize(1));
	proprec->prop_type = PROPERTY_TYPE_DOUBLE;
	proprec->prop_len = 1;
	proprec->prop_value.prop_double[0] = filepos;
	DBPropPut(cifReadCellDef, "GDS_END", (ClientData)proprec);

	proprec = (PropertyRecord *)mallocMagic(
		strPropertyRecordSize(strlen(cstring)));
	proprec->prop_type = PROPERTY_TYPE_STRING;
	proprec->prop_len = 1;
	strcpy(proprec->prop_value.prop_string, cstring);
	DBPropPut(cifReadCellDef, "GDS_FILE", (ClientData)proprec);
	freeMagic(cstring);

    	if (predefined)
    	{
    	    if (strname != NULL) freeMagic(strname);
	    return TRUE;
        }
    }

    /* Check if the cell name matches the pattern list of cells to flatten */

    do_flatten = FALSE;
    if ((CalmaFlattenUsesByName != NULL) && (!was_called))
    {
	int i = 0;
	char *pattern;

	while (TRUE)
	{
	    pattern = CalmaFlattenUsesByName[i];
	    if (pattern == NULL) break;
	    i++;

	    /* Check pattern against strname */
	    if (Match(pattern, strname))
	    {
		do_flatten = TRUE;
		break;
	    }
	}
    }
    if (CalmaFlattenUses && (!was_called) && (npaths < CalmaFlattenLimit)
                && (nsrefs == 0))
	do_flatten = TRUE;

    /* Done with strname */
    if (strname != NULL) freeMagic(strname);

    /* Make sure the structure ends with an ENDSTR record */
    if (!calmaSkipExact(CALMA_ENDSTR)) goto syntaxerror;

    /*
     * Don't paint now, just keep the CIF planes, and flatten the
     * cell by painting when instanced.  But---if this cell was
     * instanced before it was defined, then it can't be flattened.
     */

    if (do_flatten)
    {
	/* If CDFLATGDS is already set, may need to remove	*/
	/* existing planes and free memory.			*/

	if ((cifReadCellDef->cd_client != (ClientData)0) &&
		(cifReadCellDef->cd_flags & CDFLATGDS))
	{
	    Plane **cifplanes = (Plane **)cifReadCellDef->cd_client;
	    int pNum;

            for (pNum = 0; pNum < MAXCIFRLAYERS; pNum++)
            {
		if (cifplanes[pNum] != NULL)
                {
                    DBFreePaintPlane(cifplanes[pNum]);
                    TiFreePlane(cifplanes[pNum]);
                }
            }
            freeMagic((char *)cifReadCellDef->cd_client);
            cifReadCellDef->cd_client = (ClientData)0;
	}

	TxPrintf("Saving contents of cell %s\n", cifReadCellDef->cd_name);
	cifReadCellDef->cd_client = (ClientData) calmaExact();
	cifReadCellDef->cd_flags |= CDFLATGDS;
	cifReadCellDef->cd_flags &= ~CDFLATTENED;

	/* Remove any labels in this cell */
	DBEraseLabel(cifReadCellDef, &TiPlaneRect, &DBAllTypeBits, NULL);
    }
    else
    {
	/*
	 * Do the geometrical processing and paint this material back into
	 * the appropriate cell of the database.
	 */

	CIFPaintCurrent(FILE_CALMA);
    }

    /* Check for empty string labels that are caused by pin geometry that
     * did not get any corresponding text type, and remove them.
     */
    DBEraseLabelsByContent(cifReadCellDef, NULL, -1, "");

    if ((CalmaSubcellPolygons == CALMA_POLYGON_TEMP) &&
			(locPolygonCount < CalmaPolygonCount))
	DBCellEnum(cifReadCellDef, calmaFlattenPolygonFunc, (ClientData)cifReadCellDef);

    /* Because the "label" statement can only match one GDS layer to one magic
     * layer, then all labels are subject to adjustment to attach them to
     * something meaningful in the layout.  The "no-reconnect-labels" option
     * is not useful and has been deprecated.
     */
    DBAdjustLabelsNew(cifReadCellDef, &TiPlaneRect);
    DBReComputeBbox(cifReadCellDef);

    /* Don't bother to register with DRC if we're going to delete the	*/
    /* cell, or if the cell is read-only, or if "calma drcnocheck true"	*/
    /* has been issued.							*/

    if (!CalmaReadOnly && !CalmaNoDRCCheck)
	DRCCheckThis(cifReadCellDef, TT_CHECKPAINT, &cifReadCellDef->cd_bbox);

    DBWAreaChanged(cifReadCellDef, &cifReadCellDef->cd_bbox,
	DBW_ALLWINDOWS, &DBAllButSpaceBits);

    /* Note:  This sets the CDGETNEWSTAMP flag, but if the timestamp is
     * not zero, then it gets cleared in CIFReadCellCleanup().
     */
    DBCellSetModified(cifReadCellDef, TRUE);

    /*
     * Assign use-identifiers to all the cell uses.
     * These identifiers are generated so as to be
     * unique.
     */
    DBGenerateUniqueIds(cifReadCellDef, FALSE);
    cifReadCellDef->cd_flags |= CDPROCESSEDGDS;

done:
    HashKill(&calmaLayerHash);
    return (TRUE);

    /* Syntax error: skip to CALMA_ENDSTR */
syntaxerror:
    if (was_initialized == TRUE) HashKill(&calmaLayerHash);
    return (calmaSkipTo(CALMA_ENDSTR));
}


/*
 * ----------------------------------------------------------------------------
 *
 * calmaParseElement --
 *
 * Process one element from a GDS-II structure, including its
 * trailing CALMA_ENDEL record.  In the event of a syntax error, we skip
 * ahead to the closing CALMA_ENDEL, output a warning, and keep going.
 *
 * Results:
 *	TRUE if we processed an element, FALSE when we reach something that
 *	is not an element.  In the latter case, we leave the non-element
 *	record unconsumed.
 *
 * Side effects:
 *	Consumes input.
 *	Depends on the kind of element encountered.
 *	If we process a SREF or AREF, increment *pnsrefs.
 *
 * ----------------------------------------------------------------------------
 */

bool
calmaParseElement(
    char *filename,
    int *pnsrefs,
    int *pnpaths)
{
    static const int node[] = { CALMA_ELFLAGS, CALMA_PLEX, CALMA_LAYER,
			  CALMA_NODETYPE, CALMA_XY, -1 };
    int nbytes, rtype, madeinst;

    READRH(nbytes, rtype);
    if (nbytes < 0)
    {
	CalmaReadError("Unexpected EOF.\n");
	return (FALSE);
    }

    switch (rtype)
    {
	case CALMA_AREF:
	case CALMA_SREF:
	    madeinst = calmaElementSref(filename);
	    if (madeinst >= 0)
		(*pnsrefs) += madeinst;
	    break;
	case CALMA_BOUNDARY:
	    calmaElementBoundary();
	    (*pnpaths)++;
	    break;
	case CALMA_BOX:
	    calmaElementBox();
	    (*pnpaths)++;
	    break;
	case CALMA_PATH:
	    calmaElementPath();
	    (*pnpaths)++;
	    break;
	case CALMA_TEXT:
	    calmaElementText();
	    break;
	case CALMA_NODE:
	    CalmaReadError("NODE elements not supported: skipping.\n");
	    calmaSkipSet(node);
	    break;
	default:
	    UNREADRH(nbytes, rtype);
	    return (FALSE);
    }

    return (calmaSkipTo(CALMA_ENDEL));
}

/*
 * ----------------------------------------------------------------------------
 *
 * Callback procedure for enumerating any paint in a cell.  Used to find if
 * a cell needs to be retained after being flattened into the parent cell.
 *
 * Returns 1 always.  Only called if a non-space tile was encountered.
 *
 * ----------------------------------------------------------------------------
 */

int
calmaEnumFunc(
    Tile *tile,
    TileType dinfo,
    int *plane)
{
    return 1;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaMagFraction --
 *
 * Represent a GDS magnification as a fraction num / den, which is exact
 * for any magnification that is a fraction with a small denominator
 * (such as 1.5 = 3 / 2).  Otherwise, the closest continued-fraction
 * approximation with a denominator no larger than CALMA_MAG_MAXDEN is
 * used.
 *
 * Results:
 *	TRUE if the fraction represents the magnification exactly (to
 *	within the precision of a double), FALSE if it is approximate.
 *
 * Side effects:
 *	Sets the values pointed to by 'pnum' and 'pden'.
 *
 * ----------------------------------------------------------------------------
 */

bool
calmaMagFraction(
    double dmag,	/* Magnification (positive) */
    int *pnum,		/* Return numerator here */
    int *pden)		/* Return denominator here */
{
    int a, h0, h1, h2, k0, k1, k2;
    double x;

    /* Continued fraction expansion of dmag */
    h0 = 0;
    h1 = 1;
    k0 = 1;
    k1 = 0;
    x = dmag;
    while (TRUE)
    {
	if (x > (double)INT_MAX) break;
	a = (int)floor(x);
	if ((a > 0) && (h1 > (INT_MAX - h0) / a)) break;
	h2 = a * h1 + h0;
	k2 = a * k1 + k0;
	if (k2 > CALMA_MAG_MAXDEN) break;
	h0 = h1;
	h1 = h2;
	k0 = k1;
	k1 = k2;
	if (fabs((double)h1 / (double)k1 - dmag) <= 1.0e-12 * dmag) break;
	x = 1.0 / (x - (double)a);
    }

    /* Magnifications too small to represent are not expected */
    if (h1 <= 0)
    {
	h1 = 1;
	k1 = CALMA_MAG_MAXDEN;
    }
    *pnum = h1;
    *pden = k1;
    return (fabs((double)h1 / (double)k1 - dmag) <= 1.0e-12 * dmag) ?
		TRUE : FALSE;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaMagnifiedCell --
 *
 * Handle a magnified instance (an SREF or AREF with a MAG record) of
 * the structure 'sname'.  A magic cell use cannot be scaled, so the
 * instance is made a use of a copy of the cell in which all of the
 * geometry is magnified.  The copy is read from the structure in the
 * GDS file with the input scale factors multiplied by the magnification,
 * and is named after the cell and the magnification (e.g., "cell_mag1p5"
 * for "cell" magnified by 1.5).  The subcells of the copy are themselves
 * magnified copies, so nested magnifications multiply.  The original
 * cell is not changed, so instances with different magnifications each
 * get their own copy.
 *
 * Each copy has the property "GDS_MAG_SOURCE" containing the name of the
 * original structure.  When a read-only (vendor GDS) cell is written out,
 * its GDS is copied verbatim, including the magnified instance, so the
 * GDS writer uses that property to write out the original structure in
 * place of the copy.
 *
 * Results:
 *	Pointer to the magnified copy of the cell, or NULL if the instance
 *	should use the original cell (the total magnification is 1, or the
 *	structure could not be found in the GDS file).
 *
 * Side effects:
 *	May read the structure 'sname' from the GDS file into a new cell.
 *	The input file position is restored afterward.
 *
 * ----------------------------------------------------------------------------
 */

CellDef *
calmaMagnifiedCell(
    char *filename,	/* Name of the GDS file read */
    char *sname,	/* Name of the structure instanced */
    double dmag)	/* Magnification of the instance */
{
    int mnum, mden, num, den, gcf;
    int saveNum, saveDen, saveLAnbytes, saveLArtype, crsMultiplier;
    bool saveLApresent;
    char magstr[32], *magname, *cptr;
    OFFTYPE filepos;
    CellDef *def, *saveReadDef;
    HashTable OrigCalmaLayerHash;
    Plane **savePlanes;
    PropertyRecord *proprec;

    if (!calmaMagFraction(dmag, &mnum, &mden))
	CalmaReadError("Magnification %.15g of cell %s approximated as %d/%d\n",
		dmag, sname, mnum, mden);

    /* Total magnification, including that of the cell being read */
    num = calmaMagNum * mnum;
    den = calmaMagDen * mden;
    gcf = FindGCF(num, den);
    num /= gcf;
    den /= gcf;
    if (num == den) return (CellDef *)NULL;

    /* Name of the magnified copy:  "1.5" becomes "1p5" */
    sprintf(magstr, "%.6g", (double)num / (double)den);
    for (cptr = magstr; *cptr; cptr++)
	if (*cptr == '.') *cptr = 'p';
    magname = (char *)mallocMagic(strlen(sname) + strlen(magstr) + 5);
    sprintf(magname, "%s_mag%s", sname, magstr);

    /* Use the magnified copy if it has already been made */
    def = calmaLookCell(magname);
    if (def != NULL)
    {
	freeMagic(magname);
	return def;
    }

    /* Save the file position.  The record header following the	*/
    /* transform has already been read, so save it as well.	*/

    filepos = FTELL(calmaInputFile);
    saveLApresent = calmaLApresent;
    saveLAnbytes = calmaLAnbytes;
    saveLArtype = calmaLArtype;
    calmaLApresent = FALSE;

    /* Find the structure.  It is normally earlier in the file,	*/
    /* so search from the beginning.				*/

    REWIND(calmaInputFile);
    calmaSetPosition(sname);
    if (FEOF(calmaInputFile))
    {
	CalmaReadError("Cannot magnify cell %s, which is not defined"
		" in this file;  placing it without magnification.\n", sname);
	def = (CellDef *)NULL;
    }
    else
    {
	TxPrintf("Cell %s is magnified by %g:  reading magnified copy %s.\n",
		sname, (double)num / (double)den, magname);

	/* Save the state of the cell being read, as is done for	*/
	/* the read-ahead in calmaElementSref().			*/

	crsMultiplier = cifCurReadStyle->crs_multiplier;
	saveReadDef = cifReadCellDef;
	OrigCalmaLayerHash = calmaLayerHash;
	savePlanes = calmaExact();
	saveNum = calmaMagNum;
	saveDen = calmaMagDen;

	/* Read the structure with all coordinates magnified */
	calmaMagNum = num;
	calmaMagDen = den;
	calmaMagName = magname;
	calmaReadScale1 *= mnum;
	calmaReadScale2 *= mden;

	calmaParseStructure(filename);

	/* Restore the scale.  calmaReadScale1 may have been	*/
	/* multiplied by a rescaling factor, but it is still a	*/
	/* multiple of mnum.					*/

	calmaReadScale1 /= mnum;
	calmaReadScale2 /= mden;
	calmaMagNum = saveNum;
	calmaMagDen = saveDen;
	calmaMagName = NULL;

	cifReadCellDef = saveReadDef;
	cifCurReadPlanes = savePlanes;
	calmaLayerHash = OrigCalmaLayerHash;
	if (crsMultiplier != cifCurReadStyle->crs_multiplier)
	{
	    int scalen, scaled;
	    if (crsMultiplier > cifCurReadStyle->crs_multiplier)
	    {
		scalen = crsMultiplier / cifCurReadStyle->crs_multiplier;
		scaled = 1;
	    }
	    else
	    {
		scalen = 1;
		scaled = cifCurReadStyle->crs_multiplier / crsMultiplier;
	    }
	    CIFScalePlanes(scaled, scalen, cifCurReadPlanes);
	}

	def = calmaLookCell(magname);
	if (def != NULL)
	{
	    /* Record the name of the original structure */
	    proprec = (PropertyRecord *)mallocMagic(
			strPropertyRecordSize(strlen(sname)));
	    proprec->prop_type = PROPERTY_TYPE_STRING;
	    proprec->prop_len = 1;
	    strcpy(proprec->prop_value.prop_string, sname);
	    DBPropPut(def, "GDS_MAG_SOURCE", (ClientData)proprec);
	}
    }

    /* Return to the instance being read */
    FSEEK(calmaInputFile, filepos, SEEK_SET);
    calmaLApresent = saveLApresent;
    calmaLAnbytes = saveLAnbytes;
    calmaLArtype = saveLArtype;

    freeMagic(magname);
    return def;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaAddPropString --
 *
 *	Add a string property read from a GDS property record (attribute
 *	CALMA_PROP_STRING, value "name=value") to a list of properties of
 *	the element being read.  If the list already has a property with
 *	the same name, the value is appended to it (a long value is
 *	written as several records;  see calmaOutCellProperties()).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Allocates or reallocates list entries.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaAddPropString(
    CalmaPropRead **listp,
    char *str)
{
    CalmaPropRead *cpr, *last = NULL;
    char *sep, *newvalue;

    sep = strchr(str, '=');
    if ((sep == NULL) || (sep == str))
    {
	CalmaReadError("Malformed string property ignored: %s\n", str);
	return;
    }
    *sep = '\0';

    for (cpr = *listp; cpr != NULL; cpr = cpr->cpr_next)
    {
	if (!strcmp(cpr->cpr_name, str))
	{
	    newvalue = (char *)mallocMagic(strlen(cpr->cpr_value) +
			strlen(sep + 1) + 1);
	    strcpy(newvalue, cpr->cpr_value);
	    strcat(newvalue, sep + 1);
	    freeMagic(cpr->cpr_value);
	    cpr->cpr_value = newvalue;
	    return;
	}
	last = cpr;
    }

    cpr = (CalmaPropRead *)mallocMagic(sizeof(CalmaPropRead));
    cpr->cpr_name = StrDup((char **)NULL, str);
    cpr->cpr_value = StrDup((char **)NULL, sep + 1);
    cpr->cpr_next = NULL;
    if (last == NULL)
	*listp = cpr;
    else
	last->cpr_next = cpr;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaFreePropList --
 *
 *	Free a list of string properties made by calmaAddPropString().
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Frees memory.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaFreePropList(
    CalmaPropRead *list)
{
    CalmaPropRead *cpr;

    free_magic1_t mm1 = freeMagic1_init();
    for (cpr = list; cpr != NULL; cpr = cpr->cpr_next)
    {
	freeMagic(cpr->cpr_name);
	freeMagic(cpr->cpr_value);
	freeMagic1(&mm1, (char *)cpr);
    }
    freeMagic1_end(&mm1);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaApplyProperties --
 *
 *	Set the string properties read from a reference to a cell on the
 *	cell, and free the list.  Properties are taken only from the first
 *	reference to the cell that has any (calmaPropReadHash), since
 *	they belong to the cell and are written only once.  Properties of
 *	cells that are stripped on input, or of a reference that was only
 *	flattened into its parent (def is NULL), are dropped, as are
 *	properties that are never read from GDS (CalmaPropertyExcluded()).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets cell properties.  Frees the list.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaApplyProperties(
    CellDef *def,
    char *sname,		/* Name of the cell in the GDS file */
    CalmaPropRead *list)
{
    CalmaPropRead *cpr;
    PropertyRecord *proprec;
    HashEntry *he;

    if (list == NULL) return;

    if ((def != NULL) && !((sname != NULL) && CalmaStripMatch(sname)))
    {
	he = HashFind(&calmaPropReadHash, (char *)def);
	if (HashGetValue(he) == NULL)
	{
	    HashSetValue(he, (ClientData)1);
	    for (cpr = list; cpr != NULL; cpr = cpr->cpr_next)
	    {
		if (CalmaPropertyExcluded(cpr->cpr_name)) continue;
		proprec = (PropertyRecord *)mallocMagic(
			strPropertyRecordSize(strlen(cpr->cpr_value)));
		proprec->prop_type = PROPERTY_TYPE_STRING;
		proprec->prop_len = 1;
		strcpy(proprec->prop_value.prop_string, cpr->cpr_value);
		DBPropPut(def, cpr->cpr_name, proprec);
	    }
	}
    }
    calmaFreePropList(list);
}

/* Start of KLayout compatibility code */

/* One string read from the KLayout context cell (calmaReadContextCell()) */

typedef struct calmactxstr
{
    struct calmactxstr *ccs_next;
    int ccs_index;		/* Index of the string (PROPATTR value) */
    int ccs_part;		/* Part number of a split string, or -1 */
    char *ccs_string;
} CalmaContextString;

/*
 * ----------------------------------------------------------------------------
 *
 * calmaReadContextCell --
 *
 *	KLayout compatibility:  GDS has limited structures for storing
 *	arbitrary data.  Unfortunately, those structures are tied to
 *	cell uses and not cell defs.  This has led to all sorts of ways
 *	to store and retrieve arbitrary cell data.  KLayout and magic
 *	have different methods.  However, KLayout's method involves a
 *	special cell name, so it's easy enough to detect and provide
 *	a compatibility layer for reading cell property data.
 *
 *	Read the structure named CALMA_CONTEXT_CELL, in which KLayout saves
 *	the library and PCell information of library cells and PCell
 *	variants.  The structure has a reference (at the origin) to each
 *	such cell, with a property for each string of information:  the
 *	property attribute is the index of the string, and the property
 *	value is the string, e.g., "LIB=SG13_dev", "PCELL=cap_cmomi", or
 *	"P(w)='10.0u'".  A string too long for one property value is split
 *	into parts written as "#<index>,<part>:<substring>".  Strings are
 *	saved by cell name in calmaContextHash for calmaApplyContext().
 *	The structure is not made into a cell.
 *
 * Results:
 *	TRUE if the structure was read, FALSE on a read error.
 *
 * Side effects:
 *	Consumes input up to and including the end of the structure.
 *	Adds entries to calmaContextHash.
 *
 * ----------------------------------------------------------------------------
 */

bool
calmaReadContextCell(void)
{
    int nbytes, rtype, attr = 0, index, part, offset;
    char *sname = NULL, *str;
    bool inref = FALSE;
    HashEntry *he;
    CalmaContextString *ccs;

    while (TRUE)
    {
	READRH(nbytes, rtype);
	if (nbytes < 0)
	{
	    CalmaReadError("Unexpected EOF in %s.\n", CALMA_CONTEXT_CELL);
	    if (sname != NULL) freeMagic(sname);
	    return FALSE;
	}
	switch (rtype)
	{
	    case CALMA_ENDSTR:
		if (sname != NULL) freeMagic(sname);
		return TRUE;

	    case CALMA_SREF:
	    case CALMA_AREF:
		inref = TRUE;
		if (sname != NULL) freeMagic(sname);
		sname = NULL;
		(void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH);
		break;

	    case CALMA_ENDEL:
		inref = FALSE;
		(void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH);
		break;

	    case CALMA_SNAME:
		UNREADRH(nbytes, rtype);
		if (!calmaReadStringRecord(CALMA_SNAME, &str))
		{
		    if (sname != NULL) freeMagic(sname);
		    return FALSE;
		}
		if (inref && (sname == NULL))
		    sname = str;
		else
		    freeMagic(str);
		break;

	    case CALMA_PROPATTR:
		READI2(attr);
		(void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH - 2);
		break;

	    case CALMA_PROPVALUE:
		UNREADRH(nbytes, rtype);
		if (!calmaReadStringRecord(CALMA_PROPVALUE, &str))
		{
		    if (sname != NULL) freeMagic(sname);
		    return FALSE;
		}
		if (!inref || (sname == NULL))
		{
		    /* Information for the whole layout (not used) */
		    freeMagic(str);
		    break;
		}

		/* Split strings carry their own index and part number */
		offset = 0;
		if ((str[0] == '#') && (sscanf(str, "#%d,%d:%n", &index, &part,
			    &offset) == 2) && (offset > 0))
		{
		    ccs = (CalmaContextString *)mallocMagic(sizeof(CalmaContextString));
		    ccs->ccs_index = index;
		    ccs->ccs_part = part;
		    ccs->ccs_string = StrDup((char **)NULL, str + offset);
		    freeMagic(str);
		}
		else
		{
		    ccs = (CalmaContextString *)mallocMagic(sizeof(CalmaContextString));
		    ccs->ccs_index = attr;
		    ccs->ccs_part = -1;
		    ccs->ccs_string = str;
		}
		he = HashFind(&calmaContextHash, sname);
		ccs->ccs_next = (CalmaContextString *)HashGetValue(he);
		HashSetValue(he, (ClientData)ccs);
		break;

	    default:
		(void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH);
		break;
	}
    }
}

/* qsort() comparison function for context strings:  sort by index, then by part */

static int
calmaContextCmp(
    const void *a,
    const void *b)
{
    const CalmaContextString *ca = *(CalmaContextString * const *)a;
    const CalmaContextString *cb = *(CalmaContextString * const *)b;

    if (ca->ccs_index != cb->ccs_index)
	return (ca->ccs_index < cb->ccs_index) ? -1 : 1;
    if (ca->ccs_part != cb->ccs_part)
	return (ca->ccs_part < cb->ccs_part) ? -1 : 1;
    return 0;
}

/* A growing string buffer for calmaApplyContext() */

typedef struct
{
    char *cb_str;
    int cb_len;
    int cb_size;
} CalmaBuffer;

static void
calmaBufAppend(
    CalmaBuffer *cb,
    const char *str,
    int len)
{
    char *newstr;

    if (cb->cb_len + len + 1 > cb->cb_size)
    {
	cb->cb_size = 2 * (cb->cb_len + len + 1);
	newstr = (char *)mallocMagic(cb->cb_size);
	if (cb->cb_len > 0) memcpy(newstr, cb->cb_str, cb->cb_len);
	if (cb->cb_str != NULL) freeMagic(cb->cb_str);
	cb->cb_str = newstr;
    }
    memcpy(cb->cb_str + cb->cb_len, str, len);
    cb->cb_len += len;
    cb->cb_str[cb->cb_len] = '\0';
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaBufAppendElement --
 *
 *	Append a string to a buffer as an element of a Tcl list:  separated
 *	from any previous element by a space, and in braces if it is empty
 *	or has characters special to Tcl (or with those characters escaped
 *	by backslashes if it has braces or backslashes).
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Appends to the buffer.
 *
 * ----------------------------------------------------------------------------
 */

static void
calmaBufAppendElement(
    CalmaBuffer *cb,
    const char *str)
{
    const char *special = " \t\n\"[]$;{}\\";
    const char *p;
    bool needquote = (*str == '\0') ? TRUE : FALSE;
    bool hasbrace = FALSE;

    for (p = str; *p; p++)
    {
	if (strchr(special, *p)) needquote = TRUE;
	if ((*p == '{') || (*p == '}') || (*p == '\\')) hasbrace = TRUE;
    }

    if (cb->cb_len > 0) calmaBufAppend(cb, " ", 1);
    if (!needquote)
	calmaBufAppend(cb, str, strlen(str));
    else if (!hasbrace)
    {
	calmaBufAppend(cb, "{", 1);
	calmaBufAppend(cb, str, strlen(str));
	calmaBufAppend(cb, "}", 1);
    }
    else
    {
	for (p = str; *p; p++)
	{
	    if (strchr(special, *p)) calmaBufAppend(cb, "\\", 1);
	    calmaBufAppend(cb, p, 1);
	}
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaContextValue --
 *
 *	Convert a value written by KLayout (tl::Variant::to_parsable_string())
 *	to a plain string:  a quoted string loses its quotes and escapes,
 *	a number loses its type prefix ("#", "#l", "#u", "#lu", "#ll", "##"),
 *	and "nil" becomes an empty string.  Anything else (booleans "true"
 *	and "false", lists, and so on) is copied as is.
 *
 * Results:
 *	An allocated string.
 *
 * Side effects:
 *	Allocates memory.
 *
 * ----------------------------------------------------------------------------
 */

static char *
calmaContextValue(
    const char *value)
{
    char *result, *rp;
    const char *p;
    char quote;

    if ((*value == '\'') || (*value == '"'))
    {
	quote = *value;
	result = (char *)mallocMagic(strlen(value) + 1);
	rp = result;
	for (p = value + 1; *p && (*p != quote); p++)
	{
	    if ((*p == '\\') && (*(p + 1) != '\0'))
	    {
		p++;
		if ((*p >= '0') && (*p <= '7'))
		{
		    int c = 0, n;
		    for (n = 0; (n < 3) && (*p >= '0') && (*p <= '7'); n++, p++)
			c = c * 8 + (*p - '0');
		    p--;
		    *rp++ = (char)c;
		}
		else if (*p == 'n') *rp++ = '\n';
		else if (*p == 't') *rp++ = '\t';
		else *rp++ = *p;
	    }
	    else
		*rp++ = *p;
	}
	*rp = '\0';
	return result;
    }
    if (*value == '#')
    {
	p = value + 1;
	while ((*p == '#') || (*p == 'l') || (*p == 'u')) p++;
	return StrDup((char **)NULL, p);
    }
    if (!strcmp(value, "nil"))
	return StrDup((char **)NULL, "");
    return StrDup((char **)NULL, value);
}

/* Set a string property on a cell (calmaApplyContext()) */

static void
calmaPutContextProp(
    CellDef *def,
    const char *name,
    const char *value)
{
    PropertyRecord *proprec;
    bool found;

    /* Do not replace a property the cell already has */
    DBPropGet(def, (char *)name, &found);
    if (found) return;

    proprec = (PropertyRecord *)mallocMagic(strPropertyRecordSize(strlen(value)));
    proprec->prop_type = PROPERTY_TYPE_STRING;
    proprec->prop_len = 1;
    strcpy(proprec->prop_value.prop_string, value);
    DBPropPut(def, (char *)name, proprec);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaRenamePCell --
 *
 *	Rename a KLayout PCell variant whose cell name is the same as its
 *	PCell (device) name.  KLayout gives the first variant of a PCell
 *	the PCell's own name and the following variants the suffixes "$1",
 *	"$2", etc., so the first variant is given the suffix "$0" (or the
 *	first unused suffix "$n" if that name is taken).  This matches
 *	magic's own generated cells, whose names are the device name plus
 *	a suffix.
 *
 *	In read-only mode ("gds readonly true"), the structures of the
 *	parents of the cell are copied from the GDS file on output and
 *	refer to the cell by its old name, so the parents are made
 *	ordinary (not read-only) cells and are written from magic's
 *	database.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Renames the cell.  May remove properties GDS_FILE, GDS_START, and
 *	GDS_END from its parents.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaRenamePCell(
    CellDef *def)
{
    CellUse *use;
    CellDef *parent;
    char *oldname, *newname;
    int n;
    bool found;

    oldname = StrDup((char **)NULL, def->cd_name);
    newname = (char *)mallocMagic(strlen(oldname) + 16);
    for (n = 0; ; n++)
    {
	sprintf(newname, "%s$%d", oldname, n);
	if (DBCellLookDef(newname) == NULL) break;
    }

    if (DBCellRenameDef(def, newname))
    {
	TxPrintf("Cell \"%s\" has the name of its PCell;  renamed to \"%s\".\n",
		oldname, newname);

	for (use = def->cd_parents; use; use = use->cu_nextuse)
	{
	    parent = use->cu_parent;
	    if (parent == NULL) continue;
	    DBPropGet(parent, "GDS_FILE", &found);
	    if (!found) continue;

	    /* Note that clearing GDS_FILE also clears CDVENDORGDS */
	    DBPropPut(parent, "GDS_FILE", NULL);
	    DBPropGet(parent, "GDS_START", &found);
	    if (found) DBPropPut(parent, "GDS_START", NULL);
	    DBPropGet(parent, "GDS_END", &found);
	    if (found) DBPropPut(parent, "GDS_END", NULL);
	    DBPropGet(parent, "GDS_BEGIN", &found);
	    if (found) DBPropPut(parent, "GDS_BEGIN", NULL);
	}
    }
    freeMagic(newname);
    freeMagic(oldname);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaApplyContext --
 *
 *	Decode the KLayout context strings read by calmaReadContextCell()
 *	and set them as string properties of the cells they belong to,
 *	using the names of the properties of magic's own generated cells:
 *
 *	    library	library name ("LIB=")
 *	    gencell	PCell name ("PCELL=")
 *	    parameters	PCell parameters ("P(name)=value") as a Tcl list
 *			of names and values, with values converted by
 *			calmaContextValue()
 *
 *	A KLayout PCell thus looks like a generated cell of a library
 *	whose name is the KLayout library name.  Other strings (e.g.,
 *	"CELL=" and "META(...)") are ignored.  A cell that already has
 *	property "gencell" (e.g., written by magic into the GDS file) is
 *	left unchanged, and no other property that a cell has is replaced.
 *
 * Notes:
 *	Must be called before CIFReadCellCleanup(), which removes the
 *	table of cells read.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets cell properties.  Frees the strings in calmaContextHash.
 *	Returns in *namesp an allocated list of the names of the cells
 *	given property "gencell", and their number in *countp, for
 *	calmaImportContext().
 *
 * ----------------------------------------------------------------------------
 */

void
calmaApplyContext(
    char ***namesp,
    int *countp)
{
    HashSearch hs;
    HashEntry *he;
    CalmaContextString *ccs, **list;
    CalmaBuffer whole, params;
    CellDef *def;
    char *str, *name, *value, *p;
    char **names = NULL, *pcellname;
    int n, i, j, count = 0, size = 0;

    HashStartSearch(&hs);
    while ((he = HashNext(&calmaContextHash, &hs)) != NULL)
    {
	/* Sort the strings by index, then by part */
	n = 0;
	for (ccs = (CalmaContextString *)HashGetValue(he); ccs; ccs = ccs->ccs_next)
	    n++;
	list = (CalmaContextString **)mallocMagic(n * sizeof(CalmaContextString *));
	n = 0;
	for (ccs = (CalmaContextString *)HashGetValue(he); ccs; ccs = ccs->ccs_next)
	    list[n++] = ccs;
	qsort(list, n, sizeof(CalmaContextString *), calmaContextCmp);

	def = calmaLookCell(he->h_key.h_name);

	/* A cell that is already one of magic's generated cells (from	 */
	/* properties that magic wrote into the GDS file) is left alone. */

	if (def != NULL)
	{
	    bool found;
	    DBPropGet(def, "gencell", &found);
	    if (found) def = NULL;
	}

	params.cb_str = NULL;
	params.cb_len = params.cb_size = 0;
	pcellname = NULL;

	for (i = 0; i < n; i = j)
	{
	    /* Join the parts of a split string */
	    whole.cb_str = NULL;
	    whole.cb_len = whole.cb_size = 0;
	    for (j = i; (j < n) && (list[j]->ccs_index == list[i]->ccs_index); j++)
		calmaBufAppend(&whole, list[j]->ccs_string,
			strlen(list[j]->ccs_string));
	    str = whole.cb_str;
	    if ((def == NULL) || (str == NULL))
	    {
		if (str != NULL) freeMagic(str);
		continue;
	    }

	    if (!strncmp(str, "LIB=", 4))
		calmaPutContextProp(def, "library", str + 4);
	    else if (!strncmp(str, "PCELL=", 6))
	    {
		calmaPutContextProp(def, "gencell", str + 6);
		if (pcellname == NULL)
		    pcellname = StrDup((char **)NULL, str + 6);
	    }
	    else if (!strncmp(str, "P(", 2))
	    {
		/* Parameter name, which may be quoted */
		p = str + 2;
		if ((*p == '\'') || (*p == '"'))
		{
		    char quote = *p++;
		    name = p;
		    while (*p && (*p != quote))
		    {
			if ((*p == '\\') && (*(p + 1) != '\0')) p++;
			p++;
		    }
		}
		else
		{
		    name = p;
		    while (*p && (*p != ')')) p++;
		}
		if (*p == '\0')
		{
		    freeMagic(str);
		    continue;
		}
		*p++ = '\0';
		while (*p && (*p != '=')) p++;
		if (*p == '=') p++;
		value = calmaContextValue(p);
		calmaBufAppendElement(&params, name);
		calmaBufAppendElement(&params, value);
		freeMagic(value);
	    }
	    freeMagic(str);
	}
	if ((def != NULL) && (params.cb_str != NULL))
	    calmaPutContextProp(def, "parameters", params.cb_str);
	if (params.cb_str != NULL) freeMagic(params.cb_str);

	/* KLayout names the first variant of a PCell after the PCell	*/
	/* itself, which would make the netlist subcircuit call itself.	*/
	if ((def != NULL) && (pcellname != NULL)
		&& !strcmp(def->cd_name, pcellname))
	    calmaRenamePCell(def);

	/* Remember the PCell variants for calmaImportContext() */
	if ((def != NULL) && (pcellname != NULL))
	{
	    if (count == size)
	    {
		char **newnames;
		size = (size == 0) ? 8 : size * 2;
		newnames = (char **)mallocMagic(size * sizeof(char *));
		if (count > 0)
		{
		    memcpy(newnames, names, count * sizeof(char *));
		    freeMagic((char *)names);
		}
		names = newnames;
	    }
	    names[count++] = StrDup((char **)NULL, def->cd_name);
	}
	if (pcellname != NULL) freeMagic(pcellname);

	for (i = 0; i < n; i++)
	{
	    freeMagic(list[i]->ccs_string);
	    freeMagic((char *)list[i]);
	}
	freeMagic((char *)list);
	HashSetValue(he, (ClientData)NULL);
    }
    *namesp = names;
    *countp = count;
}

/* End of KLayout compatibility code */

/*
 * ----------------------------------------------------------------------------
 *
 * calmaElementSref --
 *
 * Process a structure reference (either CALMA_SREF or CALMA_AREF).
 *
 * Results:
 *	Returns 1 if an actual child instance was generated, 0 if
 *	only the child geometry was copied up, and -1 if an error
 * 	occurred.
 *
 * Side effects:
 *	Consumes input.
 *	Adds a new cell use to the current def.
 *
 * ----------------------------------------------------------------------------
 */

int
calmaElementSref(
    char *filename)
{
    int nbytes, rtype, cols, rows, nref, n, i, savescale;
    int xlo, ylo, xhi, yhi, xsep, ysep, angle;
    double dmag;
    bool madeinst = FALSE, rotated = FALSE;
    char *sname = NULL;
    bool isArray = FALSE;
    bool dolookahead = FALSE;
    Transform trans, tinv;
    Point refarray[3], refunscaled[3], p;
    CellUse *use;
    CellDef *def;
    char *useid = NULL, *arraystr = NULL;
    int propAttrType;
    CalmaPropRead *proplist = NULL;
    bool placed = FALSE;	/* TRUE if an instance of the cell was placed */

    /* Forward reference */
    int gdsCopyPaintFunc(Tile *tile, TileType dinfo, GDSCopyRec *gdsCopyRec);
    int gdsHasUses(CellUse *use, ClientData clientdata);

    /* Skip CALMA_ELFLAGS, CALMA_PLEX */
    calmaSkipSet(calmaElementIgnore);

    /* Read subcell name */
    if (!calmaReadStringRecord(CALMA_SNAME, &sname))
	return -1;

    /*
     * Create a new cell use with this transform.  If the
     * cell being referenced doesn't exist, create it.
     * Don't give it a use-id; we will do that only after
     * we've placed all cells.
     */

    def = calmaLookCell(sname);

    /*
     * If the "flatten" option is set, then we always have to seek
     * ahead and read the structure in order to determine if it
     * meets the requirement of being flattened or not.  If the
     * "flatglob" option is set, then we need to read ahead and
     * read the cell definition so that it can be flatten.  This
     * requires pattern-matching the cell def.
     */

    dolookahead = (CalmaPostOrder || CalmaFlattenUses) ? TRUE : FALSE;
    if ((!dolookahead) && (CalmaFlattenUsesByName != NULL))
    {
	char *pattern;

	i = 0;
	while (TRUE)
	{
	    pattern = CalmaFlattenUsesByName[i];
	    if (pattern == NULL) break;
	    i++;

	    /* Check pattern against strname */
	    if (Match(pattern, sname))
	    {
		dolookahead = TRUE;
		break;
	    }
	}
    }

    /* A stripped cell has no definition to read ahead */
    if (dolookahead && CalmaStripMatch(sname)) dolookahead = FALSE;

    if (!def && dolookahead)
    {
	/* Force the GDS parser to read the cell definition in
	 * post-order.  If cellname "sname" is not defined before
	 * it is used, then read the cell definition by jumping
	 * to its position in the stream file, reading that
	 * instance, and then returning to the current file
	 * position.  Note that this routine should be optimized
	 * for the likely case where many cells are defined at
	 * the end of the file; otherwise it will slow down the
	 * read process excessively for large GDS files by
	 * constantly moving from beginning to end of the file.
	 *
	 * Added by Nishit 8/16/2004
	 */

	OFFTYPE originalFilePos = calmaSetPosition(sname);
	if (!FEOF(calmaInputFile))
	{
	    HashTable OrigCalmaLayerHash;
	    int crsMultiplier = cifCurReadStyle->crs_multiplier;
	    char *currentSname = cifReadCellDef->cd_name;
	    Plane **savePlanes;

	    OrigCalmaLayerHash = calmaLayerHash;
	    savePlanes = calmaExact();

	    /* Read cell definition "sname". */
	    calmaParseStructure(filename);

	    /* Put things back to the way they were. */
	    FSEEK(calmaInputFile, originalFilePos, SEEK_SET);
	    cifReadCellDef = calmaLookCell(currentSname);
	    def = calmaLookCell(sname);
	    def->cd_flags |= CDPRELOADED;
	    cifCurReadPlanes = savePlanes;
	    calmaLayerHash = OrigCalmaLayerHash;
	    if (crsMultiplier != cifCurReadStyle->crs_multiplier)
	    {
		int scalen, scaled;
		if (crsMultiplier > cifCurReadStyle->crs_multiplier)
		{
		    scalen = crsMultiplier / cifCurReadStyle->crs_multiplier;
		    scaled = 1;
		}
		else
		{
		    scalen = 1;
		    scaled = cifCurReadStyle->crs_multiplier / crsMultiplier;
		}
		CIFScalePlanes(scaled, scalen, cifCurReadPlanes);
	    }
	}
	else
	{
	    /* This is redundant messaging */
	    // TxPrintf("Cell definition %s does not exist!\n", sname);
	    FSEEK(calmaInputFile, originalFilePos, SEEK_SET);
	    def = calmaFindCell(sname, NULL, NULL);
	    /* Cell flags set to "dereferenced" in case there is no	*/
	    /* definition in the GDS file.  If there is a definition	*/
	    /* made after the instance, then the flag will be cleared.	*/
	    def->cd_flags |= CDDEREFERENCE;
	}
    }

    if (!def) def = calmaFindCell(sname, NULL, NULL);

    if (DBIsAncestor(def, cifReadCellDef))
    {
	CalmaReadError("Cell %s is an ancestor of %s",
			def->cd_name, cifReadCellDef->cd_name);
	CalmaReadError(" and can't be used as a subcell.\n");
	CalmaReadError("(Use skipped)\n");
	return -1;
    }

    /* Read subcell transform */
    if (!calmaReadTransform(&trans, &dmag, sname))
    {
	printf("Couldn't read transform.\n");
	return -1;
    }

    /* If the instance is magnified, or this is a subcell of a	*/
    /* magnified cell, then use a magnified copy of the cell.	*/
    /* This must be done before reading the reference points,	*/
    /* because reading the copy may change the input scale.	*/

    if ((dmag != 1.0) || (calmaMagNum != calmaMagDen))
    {
	CellDef *magdef = calmaMagnifiedCell(filename, sname, dmag);

	if (magdef != NULL)
	{
	    if (DBIsAncestor(magdef, cifReadCellDef))
	    {
		CalmaReadError("Cell %s is an ancestor of %s",
			magdef->cd_name, cifReadCellDef->cd_name);
		CalmaReadError(" and can't be used as a subcell.\n");
		CalmaReadError("(Use skipped)\n");
		return -1;
	    }
	    def = magdef;
	}
    }

    /* Get number of columns and rows if array */
    cols = rows = 0;  /* For half-smart compilers that complain otherwise. */
    READRH(nbytes, rtype);
    if (nbytes < 0) return -1;
    if (rtype == CALMA_COLROW)
    {
	isArray = TRUE;
	READI2(cols);
	READI2(rows);
	xlo = 0; xhi = cols - 1;
	ylo = 0; yhi = rows - 1;
	if (FEOF(calmaInputFile)) return -1;
	(void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH - 4);
    }
    else
    {
	UNREADRH(nbytes, rtype);
    }

    /*
     * Read reference points.
     * For subcells, there will be a single reference point.
     * For arrays, there will be three; for their meanings, see below.
     */
    READRH(nbytes, rtype)
    if (nbytes < 0) return -1;
    if (rtype != CALMA_XY)
    {
	calmaUnexpected(CALMA_XY, rtype);
	return -1;
    }

    /* Length of remainder of record */
    nbytes -= CALMAHEADERLENGTH;

    /*
     * Read the reference points for the SREF/AREF.
     * Scale down by cifCurReadStyle->crs_scaleFactor, but complain
     * if they don't scale exactly.
     * Make sure we only read three points.
     */
    nref = nbytes / 8;
    if (nref > 3)
    {
	CalmaReadError("Too many points (%d) in SREF/AREF\n", nref);
	nref = 3;
    }
    else if (nref < 1)
    {
	CalmaReadError("Missing reference points in SREF/AREF (using 0,0)\n");
	refarray[0].p_x = refarray[0].p_y = 0;
	refarray[1].p_x = refarray[1].p_y = 0;
	refarray[2].p_x = refarray[2].p_y = 0;
    }

    /* If the array is given an angle, then the meaning of rows and
     * columns needs to be swapped for the purpose of ignoring
     * X or Y values in the case of a 1-row or 1-column entry.
     */
    angle = GeoTransAngle(&trans, 0);
    if ((angle == 90) || (angle == 270) || (angle == -90) || (angle == -270))
	rotated = TRUE;

    /* If this is a cell reference, then we scale to magic coordinates
     * and place the cell in the magic database.  However, if this is
     * a cell to be flattened a la "gds flatten", then we keep the GDS
     * coordinates, and don't scale to the magic database.
     *
     * NOTE:  Scaling everything in the middle or reading array data
     * and then retroactively adjusting the array data read earlier
     * is problematic, and probably incorrect.
     */

  
    for (n = 0; n < nref; n++)
    {
	savescale = calmaReadScale1;

	/* If there is only one column, then X data in the 2nd or 3rd
	 * entry is irrelevant.  If there is only one row, then Y data
	 * in the 2nd or 3rd entry is irrelevant.  Prevent issues caused
	 * by incorrect/uninitialized data in these positions by ignoring
	 * them as needed.
	 */

	if ((n > 0) && ((!rotated && (rows == 1)) || (rotated && (cols == 1))))
	{
	    calmaReadX(&refarray[n], 1);
	    calmaSkipBytes(4);
	    refarray[n].p_y = refarray[0].p_y;
	}
	else if ((n > 0) && ((!rotated && (cols == 1)) || (rotated && (rows == 1))))
	{
	    calmaSkipBytes(4);
	    calmaReadY(&refarray[n], 1);
	    refarray[n].p_x = refarray[0].p_x;
	}
	else
	    calmaReadPoint(&refarray[n], 1);

	if (savescale != calmaReadScale1)
	{
	    /* Scale changed, so update previous points read */
	    int newscale = calmaReadScale1 / savescale;
	    for (i = 0; i < n; i++)
	    {
		refarray[i].p_x *= newscale;
		refarray[i].p_y *= newscale;
	    }
	}

	if (FEOF(calmaInputFile))
	    return -1;
    }

    for (n = 0; n < nref; n++)
	refunscaled[n] = refarray[n];	// Save for CDFLATGDS cells

    for (n = 0; n < nref; n++)
    {
	savescale = cifCurReadStyle->crs_scaleFactor;

	refarray[n].p_x = CIFScaleCoord(refarray[n].p_x, COORD_EXACT);
	if (savescale != cifCurReadStyle->crs_scaleFactor)
	{
	    for (i = 0; i < n; i++)
	    {
		refarray[i].p_x *= (savescale / cifCurReadStyle->crs_scaleFactor);
		refarray[i].p_y *= (savescale / cifCurReadStyle->crs_scaleFactor);
	    }
	    savescale = cifCurReadStyle->crs_scaleFactor;
	}
	refarray[n].p_y = CIFScaleCoord(refarray[n].p_y, COORD_EXACT);
	if (savescale != cifCurReadStyle->crs_scaleFactor)
	{
	    for (i = 0; i < n; i++)
	    {
		refarray[i].p_x *= (savescale / cifCurReadStyle->crs_scaleFactor);
		refarray[i].p_y *= (savescale / cifCurReadStyle->crs_scaleFactor);
	    }
	    refarray[n].p_x *= (savescale / cifCurReadStyle->crs_scaleFactor);
	}
    }

    /* Skip remainder */
    nbytes -= nref * 8;
    if (nbytes)
	(void) calmaSkipBytes(nbytes);

    /* Added by NP --- parse PROPATTR and PROPVALUE record types */
    /* The PROPATTR types 98, 99, and 100 are defined internally */
    /* to magic and are used to retain information that cannot 	 */
    /* be saved to the GDS file in any other manner.		 */

    while (1)
    {
	READRH(nbytes, rtype);
	if (nbytes < 0)
	{
	    calmaFreePropList(proplist);
	    return -1;
	}
	if (rtype == CALMA_PROPATTR)
	{
	    READI2(propAttrType);
	    if (propAttrType == CALMA_PROP_USENAME ||
		 propAttrType == CALMA_PROP_USENAME_STD)
	    {
		char *s;

		if (!calmaReadStringRecord(CALMA_PROPVALUE, &useid))
		{
		    calmaFreePropList(proplist);
		    return -1;
		}

		/* Magic prohibits comma and slash from use names */
		for (s = useid; *s; s++)
		    if (*s == '/' || *s == ',')
		    {
			if (NameConvertErrors < 100)
			    TxPrintf("\"%c\" character cannot be used in instance name; "
					"converting to underscore\n", *s);
			else if (NameConvertErrors == 100)
			    TxPrintf("More than 100 character changes; not reporting"
					" further errors.\n");
			*s = '_';
			NameConvertErrors++;
		    }
	    }
	    else if (propAttrType == CALMA_PROP_ARRAY_LIMITS)
	    {
		if (!calmaReadStringRecord(CALMA_PROPVALUE, &arraystr))
		{
		    calmaFreePropList(proplist);
		    return -1;
		}
		else if (arraystr)
		{
		    int xl, xh, yl, yh;
		    if (sscanf(arraystr, "%d_%d_%d_%d", &xl, &xh, &yl, &yh)
				!= 4)
			TxError("Malformed \"array\" property ignored: %s",
				arraystr);
		    else
		    {
			xlo = xl;
			ylo = yl;
			xhi = xh;
			yhi = yh;
		    }
		}
	    }
	    else if (propAttrType == CALMA_PROP_STRING)
	    {
		/* String property of the cell (see calmaOutCellProperties()) */
		char *propstr;

		if (!calmaReadStringRecord(CALMA_PROPVALUE, &propstr))
		{
		    calmaFreePropList(proplist);
		    return -1;
		}
		calmaAddPropString(&proplist, propstr);
		freeMagic(propstr);
	    }
	    else
	    {
		/* Some other tool's property:  skip its value, so that	*/
		/* any properties following it are still read.		*/
		READRH(nbytes, rtype);
		if (nbytes < 0)
		{
		    calmaFreePropList(proplist);
		    return -1;
		}
		if (rtype == CALMA_PROPVALUE)
		    (void) calmaSkipBytes(nbytes - CALMAHEADERLENGTH);
		else
		    UNREADRH(nbytes, rtype);
	    }
	}
	else
	{
	    UNREADRH(nbytes, rtype);
	    break;
	}
    }

    /* Transform manipulation.  Run through this twice if necessary.	*/
    /* The second time will use the unscaled transform to compute	*/
    /* the coordinates of saved geometry for a CD_FLATGDS cell.		*/

    for (i = 0; i < 2; i++)
    {
	if (i == 1)
	{
	    for (n = 0; n < nref; n++)
		refarray[n] = refunscaled[n]; 	// Restore for CDFLATGDS cells
	}

	/*
	 * Figure out the inter-element spacing of array elements,
	 * and also the translation part of the transform.
	 * The first reference point for both SREFs and AREFs is the
	 * translation of the use's or array's lower-left.
	 */

	trans.t_c = refarray[0].p_x;
	trans.t_f = refarray[0].p_y;
	GeoInvertTrans(&trans, &tinv);
	if (isArray)
	{
	    /*
	     * The remaining two points for an array are displaced from
	     * the first reference point by:
	     *    - the inter-column spacing times the number of columns,
	     *    - the inter-row spacing times the number of rows.
	     */
	    xsep = ysep = 0;
	    if (cols)
	    {
		GeoTransPoint(&tinv, &refarray[1], &p);
		if (p.p_x % cols)
		{
		    n = (p.p_x + (cols+1)/2) / cols;
		    CalmaReadError("# cols doesn't divide displacement ref pt\n");
		    CalmaReadError("    %d / %d -> %d\n", p.p_x, cols, n);
		    xsep = n;
		}
		else xsep = p.p_x / cols;
	    }
	    if (rows)
	    {
		GeoTransPoint(&tinv, &refarray[2], &p);
		if (p.p_y % rows)
		{
		    n = (p.p_y + (rows+1)/2) / rows;
		    CalmaReadError("# rows doesn't divide displacement ref pt\n");
		    CalmaReadError("    %d / %d -> %d\n", p.p_y, rows, n);
		    ysep = n;
		}
		ysep = p.p_y / rows;
	    }
	}

	/*
	 * Check for cells which have *not* been marked for flattening
	 */

	if (!(def->cd_flags & CDFLATGDS))
	{
	    use = DBCellNewUse(def, (useid) ? useid : (char *) NULL);
	    if (isArray)
		DBMakeArray(use, &GeoIdentityTransform, xlo, ylo, xhi, yhi, xsep, ysep);
	    DBSetTrans(use, &trans);
	    if (DBCellFindDup(use, cifReadCellDef) != NULL)
	    {
		DBCellDeleteUse(use);
		CalmaReadError("Warning: cell \"%s\" placed on top of"
				" itself.  Ignoring the extra one.\n", def->cd_name);
	    }
	    else
		DBPlaceCell(use, cifReadCellDef);
		placed = TRUE;

	    break;	// No need to do 2nd loop
	}

	else if (i == 1)
	{
	    Plane **gdsplanes = (Plane **)def->cd_client;
	    GDSCopyRec gdsCopyRec;
	    int pNum;
	    bool hasUses;

	    // Mark cell as flattened (at least once)
	    def->cd_flags |= CDFLATTENED;

	    for (pNum = 0; pNum < MAXCIFRLAYERS; pNum++)
	    {
		if ((def->cd_client != (ClientData)0) && (gdsplanes[pNum] != NULL))
		{
		    gdsCopyRec.plane = cifCurReadPlanes[pNum];
		    if (isArray)
		    {
			Transform artrans;
			int x, y;

			gdsCopyRec.trans = &artrans;

			for (x = 0; x < cols; x++)
			    for (y = 0; y < rows; y++)
			    {
				GeoTransTranslate((x * xsep), (y * ysep), &trans,
					&artrans);
				DBSrPaintArea((Tile *)NULL, gdsplanes[pNum],
					&TiPlaneRect, &DBAllButSpaceBits,
					gdsCopyPaintFunc, &gdsCopyRec);
			    }
		    }
		    else
		    {
			gdsCopyRec.trans = &trans;
			DBSrPaintArea((Tile *)NULL, gdsplanes[pNum], &TiPlaneRect,
				&DBAllButSpaceBits, gdsCopyPaintFunc, &gdsCopyRec);
		    }
		}
	    }
	}

	/* When not reading with VENDORGDS, if a cell has contents	*/
	/* other than the paint to be flattened, then also generate an	*/
	/* instance of the cell.  Otherwise (with VENDORGDS), always 	*/
	/* generate cell instances.  Note that only paint and cells	*/
	/* are counted, not labels (see below).				*/

	else if (!(def->cd_flags & CDVENDORGDS))
	{
	    int plane;
	    for (plane = PL_TECHDEPBASE; plane < DBNumPlanes; plane++)
		if (DBSrPaintArea((Tile *)NULL, def->cd_planes[plane], &TiPlaneRect,
			&DBAllButSpaceAndDRCBits, calmaEnumFunc, (ClientData)NULL))
		    break;

	    if ((plane < DBNumPlanes) || DBCellEnum(def, gdsHasUses, (ClientData)NULL))
	    {
		use = DBCellNewUse(def, (useid) ? useid : (char *) NULL);
		if (isArray)
		    DBMakeArray(use, &GeoIdentityTransform, xlo, ylo, xhi, yhi, xsep, ysep);
		DBSetTrans(use, &trans);
		if (DBCellFindDup(use, cifReadCellDef) != NULL)
		{
		    DBCellDeleteUse(use);
		    CalmaReadError("Warning: cell \"%s\" placed on top of"
				" itself.  Ignoring the extra one.\n", def->cd_name);
		}
		else
		{
		    DBPlaceCell(use, cifReadCellDef);
		    placed = TRUE;
		    madeinst = TRUE;
		}
	    }
	    else
	    {
		/* (To do:  Copy labels from flattened cells, with hierarchical	*/
		/* names.  Whether to do this or not should be an option.)	*/
		/* TxPrintf("Removing instances of flattened cell %s in %s\n",
			def->cd_name, cifReadCellDef->cd_name); */
		madeinst = TRUE;
	    }
	}
	else
	{
	    use = DBCellNewUse(def, (useid) ? useid : (char *) NULL);
	    if (isArray)
		DBMakeArray(use, &GeoIdentityTransform, xlo, ylo, xhi, yhi, xsep, ysep);
	    DBSetTrans(use, &trans);
	    if (DBCellFindDup(use, cifReadCellDef) != NULL)
	    {
		DBCellDeleteUse(use);
		CalmaReadError("Warning: cell \"%s\" placed on top of"
				" itself.  Ignoring the extra one.\n", def->cd_name);
	    }
	    else
	    {
		DBPlaceCell(use, cifReadCellDef);
		placed = TRUE;
		madeinst = TRUE;
	    }
	}
    }

    /* Apply any string properties to the cell, if it was placed	*/
    /* (not if it was only flattened into the parent).		*/
    calmaApplyProperties((placed) ? def : (CellDef *)NULL, sname, proplist);

    /* Done with allocated variables */
    if (sname != NULL) freeMagic(sname);
    if (useid != NULL) freeMagic(useid);
    if (arraystr != NULL) freeMagic(arraystr);

    return ((def->cd_flags & CDFLATGDS) ? (madeinst ? 1 : 0) : 1);
}


/* Callback function for determining if a cell has at least one subcell */

int
gdsHasUses(
    CellUse *use,
    ClientData clientdata)
{
    return 1;
}

/* Callback function for copying paint from one CIF cell into another */

int
gdsCopyPaintFunc(
    Tile *tile,
    TileType dinfo,
    GDSCopyRec *gdsCopyRec)
{
    int pNum;
    TileType newdinfo;
    Rect sourceRect, targetRect;
    Transform *trans = gdsCopyRec->trans;
    Plane *plane = gdsCopyRec->plane;

    newdinfo = TiGetTypeExact(tile) | dinfo;

    if (trans)
    {
	TiToRect(tile, &sourceRect);
	GeoTransRect(trans, &sourceRect, &targetRect);
	if (IsSplit(tile))
	    newdinfo = DBTransformDiagonal(TiGetTypeExact(tile) | dinfo, trans);
    }
    else
	TiToRect(tile, &targetRect);

    DBNMPaintPlane(plane, newdinfo, &targetRect, CIFPaintTable,
		(PaintUndoInfo *)NULL);

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaUniqueCell --
 *
 *	Attempt to find a cell in the GDS subcell name hash table.
 *	If one exists, rename its definition so that it will not
 *	be overwritten when the cell is redefined.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	None.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaUniqueCell(
    char *sname)
{
    HashEntry *h;
    CellDef *def, *testdef;
    char *newname;
    int snum = 0;

    h = HashLookOnly(&CifCellTable, sname);

    /* Existing entry with zero value indicates that the existing   */
    /* cell came from the same GDS file, so don't change anything.  */
    if ((h != NULL) && HashGetValue(h) == 0) return;

    def = DBCellLookDef(sname);
    if (def == (CellDef *)NULL)
	return;

    /* Cell may have been called but not yet defined---this is okay. */
    else if ((def->cd_flags & CDAVAILABLE) == 0)
        return;

    testdef = def;
    newname = (char *)mallocMagic(10 + strlen(sname));
     
    while (testdef != NULL)
    {
	/* Keep appending suffix indexes until we find one not used */
	sprintf(newname, "%s_%d", sname, ++snum);
	testdef = DBCellLookDef(newname);
    }
    DBCellRenameDef(def, newname);

    h = HashFind(&CifCellTable, (char *)sname);
    HashSetValue(h, 0);

    CalmaReadError("Warning: cell definition \"%s\" reused.\n", sname);
    freeMagic(newname);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaFindCell --
 *
 * This local procedure is used to find a cell in the subcell table,
 * and create a new subcell if there isn't already one there.
 * If a new subcell is created, its CDAVAILABLE is left FALSE.
 *
 * Results:
 *	The return value is a pointer to the definition for the
 *	cell whose name is 'name'.
 *
 * Side effects:
 *	A new CellDef may be created.
 *
 * ----------------------------------------------------------------------------
 */

CellDef *
calmaFindCell(
    const char *name,	/* Name of desired cell */
    bool *was_called,	/* If this cell is in the hash table, then it
			 * was instanced before it was defined.  We
			 * need to know this so as to avoid flattening
			 * the cell if requested.
			 */
    bool *predefined)	/* If this cell was in memory before the GDS
			 * file was read, then this flag gets set.
			 */

{
    HashEntry *h;
    CellDef *def;

    h = HashFind(&CifCellTable, name);
    if (HashGetValue(h) == 0)
    {
	def = DBCellLookDef(name);
	if (def == NULL)
	{
	    def = DBCellNewDef(name);

	    /*
	     * Tricky point:  call DBReComputeBbox here to make SURE
	     * that the cell has a valid bounding box.  Otherwise,
	     * if the cell is used in a parent before being defined
	     * then it will cause a core dump.
	     */
	    DBReComputeBbox(def);
	    if (was_called) *was_called = FALSE;
	}
	else
	{
	    if (CalmaNoDuplicates)
	    {
		TxPrintf("Note:  cell %s already existed before reading GDS.\n",
			name);
		if (predefined) *predefined = TRUE;
	    	TxPrintf("Using pre-existing cell definition\n");
	    }
	    else
	    {
		TxPrintf("Warning:  cell %s already existed before reading GDS!\n",
			name);
	    }
	    if (was_called) *was_called = TRUE;
	}
	HashSetValue(h, def);
    }
    else
    {
	if (was_called)
	{
	    if (*was_called == TRUE)
	    {
		def = DBCellLookDef(name);
		if ((def != NULL) && (def->cd_flags & CDAVAILABLE))
	    	    if (CalmaNoDuplicates)
			if (predefined) *predefined = TRUE;
	    }
	    *was_called = TRUE;
	}
    }
    return (CellDef *) HashGetValue(h);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaLookCell --
 *
 * This procedure is like calmaFindCell above, but it will not
 * create a new subcell if the named cell does not already exist.
 *
 * Results:
 *	The return value is a pointer to the definition for the
 *	cell whose name is 'name', or NULL if cell 'name' does
 *	not exist.
 *
 * Side effects:
 *	None.
 *
 * ----------------------------------------------------------------------------
 */

CellDef *
calmaLookCell(
    char *name)		/* Name of desired cell */
{
    HashEntry *h;

    h = HashLookOnly(&CifCellTable, name);
    if (h == NULL)
	return (CellDef *)NULL;
    else
	return (CellDef *)HashGetValue(h);
}

