/*
 * CalmaRead.c --
 *
 * Input of Calma GDS-II stream format.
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
static const char rcsid[] __attribute__ ((unused)) = "$Header: /usr/cvsroot/magic-8.0/calma/CalmaRead.c,v 1.3 2010/06/24 12:37:15 tim Exp $";
#endif  /* not lint */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <netinet/in.h>

/*
 * C99 compat
 * Mind: tcltk/tclmagic.h must be included prior to all the other headers
 */
#include "tcltk/tclmagic.h"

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
#include "commands/commands.h"		/* for CmdGetRootPoint */
#include "utils/main.h"			/* for EditCellUse */
#include "utils/undo.h"

/* C99 compat */
#include "calma/calma.h"

/* Forward declarations */
static void calmaHashStamps(FILETYPE file);

/* Globals for Calma reading */
FILETYPE calmaInputFile = NULL;		/* Read from this stream */
FILE *calmaErrorFile = NULL;		/* Write error output here */
unsigned char CalmaSubcellPolygons = CALMA_POLYGON_NONE;
					/* Read non-Manhattan polygons as-is */
int CalmaPolygonCount;
bool CalmaSubcellPaths = FALSE;		/* Put paths in their own subcells. */
int CalmaPathCount;
bool CalmaFlattenUses = FALSE;		/* If TRUE, small cells in the input
					 * stream are flattened when encountered
					 * as uses.  This improves magic's
					 * performance when handling contacts
					 * saved as subcell arrays.
					 */
char **CalmaFlattenUsesByName = NULL;	/* NULL-terminated list of strings
					 * to do glob-style pattern matching
					 * to determine what cells to flatten
					 * by cellname.
					 */
char **CalmaStripUsesByName = NULL;	/* NULL-terminated list of strings
					 * to do glob-style pattern matching
					 * to determine what cells to remove
					 * from the input by cellname.
					 */
bool CalmaReadOnly = FALSE;		/* Set files to read-only and
					 * retain file position information
					 * so cells can be written verbatim.
					 */
float CalmaMagScale = 1.0;		/* Scale by which to interpret the MAG
					 * record in GDS text records.  The
					 * default is to treat the value as
					 * the text height in microns.  This
					 * value reinterprets the scale.
					 */
bool CalmaNoDRCCheck = FALSE;		/* If TRUE, don't mark cells as needing
					 * a DRC check;  they will be assumed
					 * DRC clean.
					 */
bool CalmaPostOrder = FALSE;		/* If TRUE, forces the GDS parser to
					 * read cells in post-order.  It is
					 * necessary, e.g., when we need to
					 * flatten cells that are contact cuts.
					 * Added by Nishit 8/16/2004
					 */
bool CalmaNoDuplicates = FALSE;		/* If TRUE, then if a cell exists in
					 * memory with the same name as a cell	
					 * in the GDS file, then the cell in
					 * the GDS file is skipped.
					 */
bool CalmaUnique = FALSE;		/* If TRUE, then if a cell exists in
					 * memory with the same name as a cell
					 * in the GDS file, then the cell in
					 * memory is renamed to a unique
					 * identifier with a _N suffix.
					 */
extern bool CalmaDoLibrary;		/* Also used by GDS write */

extern void calmaUnexpected(int wanted, int got);
extern int calmaWriteInitFunc(CellDef *def, ClientData cdata);	/* UNUSED */

/*
 * Scaling.
 * Multiply all coordinates by calmaReadScale1, then divide them
 * by calmaReadScale2 in order to get coordinates in centimicrons.
 */
int calmaReadScale1;
int calmaReadScale2;

int calmaTotalErrors;

/*
 * Lookahead: calmaLApresent is TRUE when calmaLAnbytes and calmaLArtype
 * are set to the record header of a record we just ungot.
 */
bool calmaLApresent;	/* TRUE if lookahead input waiting */
int calmaLAnbytes;	/* # bytes in record (from header)  */
int calmaLArtype;	/* Record type */

/*
 * Hash table for errors, indexed by (layer, datatype).
 * The corresponding entry in this table is created whenever
 * a (layer, datatype) is seen that we don't recognize, so
 * we don't output an error message more than once.
 */
HashTable calmaLayerHash;

/*
 * Hash table to keep track of all defs that have appeared
 * in this file.  Indexed by cell def name.
 */
HashTable calmaDefInitHash;

/* Hash table of cells given string properties (calmaApplyProperties) */
HashTable calmaPropReadHash;

/* Hash table of KLayout context strings by cell (calmaReadContextCell) */
/* (KLayout compatibility code) */
HashTable calmaContextHash;

/* Common stuff to ignore */
const int calmaElementIgnore[] = { CALMA_ELFLAGS, CALMA_PLEX, -1 };

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaReadFile --
 *
 * Read an entire GDS-II stream format library from the open FILE 'file'.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	May modify the contents of cifReadCellDef by painting or adding
 *	new uses or labels.  May also create new CellDefs.
 *
 * ----------------------------------------------------------------------------
 */

void
CalmaReadFile(
    FILETYPE file,		/* File from which to read Calma */
    char *filename)		/* The real name of the file read */
{
    int k, version;
    char *libname = NULL, *libnameptr = NULL;
    char **ctxnames = NULL;	/* PCell variants read from KLayout context */
    int ctxcount = 0;
    MagWindow *mw;
    static const int hdrSkip[] = { CALMA_FORMAT, CALMA_MASK, CALMA_ENDMASKS,
					 CALMA_REFLIBS, CALMA_FONTS, CALMA_ATTRTABLE,
					 CALMA_STYPTABLE, CALMA_GENERATIONS, -1 };
    static const int skipBeforeLib[] = { CALMA_LIBDIRSIZE, CALMA_SRFNAME,
					       CALMA_LIBSECUR, -1 };

    if (EditCellUse == (CellUse *)NULL)
    {
	TxError("Cannot read GDS:  There is no edit cell.\n");
	return;
    }

    /* We will use full cell names as keys in this hash table */
    CIFReadCellInit(0);

    if (CIFWarningLevel == CIF_WARN_REDIRECT)
    {
	if (CIFErrorFilename == NULL)
	    calmaErrorFile = NULL;
	else
	    calmaErrorFile = PaOpen(CIFErrorFilename, "w", (char *)NULL, ".",
			(char *)NULL, (char **)NULL);
    }

    if (cifCurReadStyle == NULL)
    {
	TxError("Don't know how to read GDS-II:\n");
	TxError("Nothing in \"cifinput\" section of tech file.\n");
	return;
    }
    TxPrintf("Warning: Calma reading is not undoable!  I hope that's OK.\n");
    UndoDisable();

    calmaTotalErrors = 0;
    CalmaPolygonCount = 0;
    CalmaPathCount = 0;

    /* Reset cd_client pointers (using init function from CalmaWrite.c) */
    /* This is in case a cell already in memory is being referenced;	*/
    /* it is probably better to avoid those kinds of naming collisions	*/
    /* though. . . 							*/
    (void) DBCellSrDefs(0, calmaWriteInitFunc, (ClientData) NULL);

    HashInit(&calmaDefInitHash, 32, 0);
    HashInit(&calmaPropReadHash, 32, HT_WORDKEYS);
    HashInit(&calmaContextHash, 32, HT_STRINGKEYS);
    calmaLApresent = FALSE;
    calmaInputFile = file;

    /* Read the GDS-II header */
    if (!calmaReadI2Record(CALMA_HEADER, &version)) goto done;
    if (version < 600)
	TxPrintf("Library written using GDS-II Release %d.0\n", version);
    else
	TxPrintf("Library written using GDS-II Release %d.%d\n",
	    version / 100, version % 100);
    if (!calmaSkipExact(CALMA_BGNLIB)) goto done;
    calmaSkipSet(skipBeforeLib);
    if (!calmaReadStringRecord(CALMA_LIBNAME, &libname)) goto done;

    /* Use CalmaDoLibrary similarly for input as for output;  if set to	*/
    /* TRUE, the library name is considered meaningless and discarded;	*/
    /* the GDS file contents are read into memory but no view is loaded	*/

    if (CalmaDoLibrary)
	libnameptr = NULL;
    else
        libnameptr = libname;

    if ((libnameptr != NULL) && (libname[0] != '\0'))
    {
	bool modified = FALSE;
	char *sptr;

	/* Avoid generating a magic name with spaces in it. . .	*/
	/* (added by Mike Godfrey, 7/17/05)			*/

	for (k = 0; k < strlen(libname); k++)
	    if (libname[k] == ' ')
	    {
		libname[k] = '_';
		modified = TRUE;
	    }

	/* Avoid generating a magic name with slashes in it. . . */
	/* (added by Tim, 8/26/2022)				 */

	if ((sptr = strrchr(libname, '/')) != NULL)
	{
	    libnameptr = sptr + 1;
	    modified = TRUE;
	}

	if (modified)
	    TxPrintf("Library name modified to make legal cell name syntax.\n");
	TxPrintf("Library name: %s\n", libnameptr);
    }

    /* Skip the reflibs, fonts, etc. cruft */
    calmaSkipSet(hdrSkip);

    /* Set the scale factors */
    if (!calmaParseUnits()) goto done;

    /* Main body of GDS-II input */
    while (calmaParseStructure(filename))
	if (SigInterruptPending)
	    goto done;
    (void) calmaSkipExact(CALMA_ENDLIB);

done:

    /* Added by Nishit, Sept. 2004---Load cell read from GDS    */
    /* stream file to the magic layout window.  If this fails   */
    /* then we do the original action and don't do a load into  */
    /* the window.  Note that this follows the Magic GDS output	*/
    /* convention of giving the library the name of the		*/
    /* top-level cell, so magic-produced GDS can be read back	*/
    /* with the expected cell appearing in the layout window.	*/

    if (libnameptr != NULL)
    {
	mw = CmdGetRootPoint((Point *)NULL, (Rect *)NULL);
	if (mw == NULL)
	    windCheckOnlyWindow(&mw, DBWclientID);
	if (mw != NULL)
	{
	    if (calmaLookCell(libnameptr) != (CellDef *)NULL)
		DBWloadWindow(mw, libnameptr, 0);
	}
	freeMagic(libname);
    }

    /* Apply library and PCell information saved by KLayout to the	*/
    /* cells it names.  This must be done before the cell table is	*/
    /* removed by CIFReadCellCleanup().					*/
    calmaApplyContext(&ctxnames, &ctxcount);

    CIFReadCellCleanup(FILE_CALMA);

    /* Cells read in read-only mode get a timestamp computed from	*/
    /* the GDS contents, unless "gds datestamp" specified a value.	*/

    if (CalmaReadOnly && !SigInterruptPending &&
		((CalmaDateStamp == NULL) || (*CalmaDateStamp == (time_t)0)))
	calmaHashStamps(file);

    HashKill(&calmaDefInitHash);
    HashKill(&calmaPropReadHash);
    HashKill(&calmaContextHash);
    UndoEnable();

    /* Let the PDK process the KLayout PCell variants */
    calmaImportContext(ctxnames, ctxcount);

    if (calmaErrorFile != NULL)
    {
	fclose(calmaErrorFile);
	calmaErrorFile = NULL;
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaImportContext --
 *
 *	For each PCell variant given the properties of a generated cell
 *	from KLayout context information by calmaApplyContext(), call the
 *	Tcl procedure "magic::gencell_import" (defined by the toolkit) with
 *	the cell name, if the procedure exists.  It calls the PDK's
 *	procedure ${library}::${gencell}_import, if any, with the cell as
 *	the edit cell (e.g., to add the port labels that KLayout does not
 *	write).  Cells that no longer exist (e.g., flattened on input) are
 *	skipped.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Whatever the Tcl procedures do.  Frees the list of names.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaImportContext(
    char **names,
    int count)
{
    int i;
#ifdef MAGIC_WRAPPER
    Tcl_CmdInfo cmdinfo;
    Tcl_Obj *objv[2];
    bool hasproc;

    hasproc = (count > 0) && Tcl_GetCommandInfo(magicinterp,
		"magic::gencell_import", &cmdinfo);
#endif

    for (i = 0; i < count; i++)
    {
#ifdef MAGIC_WRAPPER
	if (hasproc && (DBCellLookDef(names[i]) != NULL))
	{
	    objv[0] = Tcl_NewStringObj("magic::gencell_import", -1);
	    objv[1] = Tcl_NewStringObj(names[i], -1);
	    Tcl_IncrRefCount(objv[0]);
	    Tcl_IncrRefCount(objv[1]);
	    if (Tcl_EvalObjv(magicinterp, 2, objv, TCL_EVAL_GLOBAL) != TCL_OK)
		TxError("Error importing cell %s: %s\n", names[i],
			Tcl_GetStringResult(magicinterp));
	    Tcl_DecrRefCount(objv[0]);
	    Tcl_DecrRefCount(objv[1]);
	    Tcl_ResetResult(magicinterp);
	}
#endif
	freeMagic(names[i]);
    }
    if (names != NULL) freeMagic((char *)names);
}

/*
 * ----------------------------------------------------------------------------
 *
 * Content-based timestamps for read-only (vendor) cells.
 *
 * The GDS output for a read-only cell is copied verbatim from the GDS file
 * named by its GDS_FILE property, so the cell's timestamp is a hash of the
 * GDS structure data, regardless of the cell's view in magic (e.g., a full
 * view read from GDS or an abstract view read from LEF).  Changes to the
 * magic view do not change the timestamp, and regenerating a library from
 * the same GDS data produces the same timestamps.  Magic only checks
 * timestamps for equality, so these values can coexist with timestamps
 * from time().
 *
 * The hash covers the records of the structure from GDS_START (the record
 * following STRNAME) through ENDSTR, and therefore does not include the
 * BGNSTR record with the creation and modification dates.  It also covers
 * the hash values of all structures in the same file that the structure
 * references, recursively.
 * ----------------------------------------------------------------------------
 */

typedef struct _calmaStructHash
{
    unsigned long long csh_hash;  /* Hash of the structure's records	*/
    int		csh_stamp;	/* Final timestamp, including subcells	*/
    int		csh_state;	/* 0 = not done, 1 = in progress, 2 = done */
    int		csh_nchild;	/* Number of subcell names in csh_children */
    int		csh_maxchild;	/* Allocated size of csh_children	*/
    char	**csh_children;	/* Names of structures referenced (SNAME) */
} CalmaStructHash;

typedef struct _calmaStampTable
{
    HashTable	cst_byName;	/* CalmaStructHash records by name	*/
    HashTable	cst_byStart;	/* CalmaStructHash records by GDS_START */
} CalmaStampTable;

/* Tables of GDS files already hashed by CalmaVendorStamp(), by filename */
static HashTable calmaStampCache;
static bool calmaStampCacheInit = FALSE;

#define CALMA_FNV_OFFSET	14695981039346656037ULL
#define CALMA_FNV_PRIME		1099511628211ULL

/*
 * ----------------------------------------------------------------------------
 *
 * calmaFNVHash --
 *
 * Add a block of bytes to a 64-bit FNV-1a hash.
 *
 * Results:
 *	The updated hash value.
 *
 * Side effects:
 *	None.
 *
 * ----------------------------------------------------------------------------
 */

static unsigned long long
calmaFNVHash(
    unsigned long long hash,
    const unsigned char *bytes,
    int nbytes)
{
    int i;

    for (i = 0; i < nbytes; i++)
    {
	hash ^= (unsigned long long)bytes[i];
	hash *= CALMA_FNV_PRIME;
    }
    return hash;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaStampTableRead --
 *
 * Read through a GDS file from the beginning and record the hash of
 * the records of each structure and the names of the structures it
 * references.
 *
 * Results:
 *	A newly allocated CalmaStampTable.
 *
 * Side effects:
 *	Rewinds and reads the file.
 *
 * ----------------------------------------------------------------------------
 */

static CalmaStampTable *
calmaStampTableRead(
    FILETYPE file)	/* GDS file to read */
{
    CalmaStampTable *cst;
    CalmaStructHash *csh = NULL;
    HashEntry *he;
    unsigned char header[CALMAHEADERLENGTH];
    char *data;
    int nbytes, rtype, i;
    bool needName = FALSE;
    OFFTYPE offset = 0;

    cst = (CalmaStampTable *)mallocMagic(sizeof(CalmaStampTable));
    HashInit(&cst->cst_byName, 64, HT_STRINGKEYS);
    HashInit(&cst->cst_byStart, 64, HT_WORDKEYS);
    data = (char *)mallocMagic(65536);

    REWIND(file);
    while (magicFREAD(header, 1, CALMAHEADERLENGTH, file) == CALMAHEADERLENGTH)
    {
	nbytes = (header[0] << 8) | header[1];
	rtype = header[2];
	if (nbytes < CALMAHEADERLENGTH) break;
	offset += nbytes;
	nbytes -= CALMAHEADERLENGTH;
	if ((nbytes > 0) && (magicFREAD(data, 1, nbytes, file) != nbytes))
	    break;
	data[nbytes] = '\0';

	if (rtype == CALMA_ENDLIB) break;
	if (rtype == CALMA_BGNSTR)
	{
	    csh = NULL;
	    needName = TRUE;
	    continue;
	}
	if (needName)
	{
	    needName = FALSE;
	    if (rtype != CALMA_STRNAME) continue;

	    csh = (CalmaStructHash *)mallocMagic(sizeof(CalmaStructHash));
	    csh->csh_hash = CALMA_FNV_OFFSET;
	    csh->csh_stamp = 0;
	    csh->csh_state = 0;
	    csh->csh_nchild = 0;
	    csh->csh_maxchild = 0;
	    csh->csh_children = NULL;

	    /* The structure data starts after the STRNAME record */
	    he = HashFind(&cst->cst_byStart, (char *)(spointertype)offset);
	    HashSetValue(he, csh);

	    /* If a structure name is repeated, subcell references	*/
	    /* resolve to the first one.				*/
	    he = HashFind(&cst->cst_byName, data);
	    if (HashGetValue(he) == NULL) HashSetValue(he, csh);
	    continue;
	}
	if (csh == NULL) continue;

	csh->csh_hash = calmaFNVHash(csh->csh_hash, header, CALMAHEADERLENGTH);
	csh->csh_hash = calmaFNVHash(csh->csh_hash, (unsigned char *)data, nbytes);

	if (rtype == CALMA_SNAME)
	{
	    /* Record each subcell name, skipping immediate repeats */
	    if ((csh->csh_nchild > 0) &&
			!strcmp(csh->csh_children[csh->csh_nchild - 1], data))
		continue;
	    if (csh->csh_nchild == csh->csh_maxchild)
	    {
		char **newlist;

		csh->csh_maxchild = (csh->csh_maxchild == 0) ? 8 :
			csh->csh_maxchild * 2;
		newlist = (char **)mallocMagic(csh->csh_maxchild * sizeof(char *));
		for (i = 0; i < csh->csh_nchild; i++)
		    newlist[i] = csh->csh_children[i];
		if (csh->csh_children != NULL) freeMagic(csh->csh_children);
		csh->csh_children = newlist;
	    }
	    csh->csh_children[csh->csh_nchild++] = StrDup((char **)NULL, data);
	}
	else if (rtype == CALMA_ENDSTR)
	    csh = NULL;
    }
    freeMagic(data);
    return cst;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaStampTableFree --
 *
 * Free a table created by calmaStampTableRead().
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Frees memory.
 *
 * ----------------------------------------------------------------------------
 */

static void
calmaStampTableFree(
    CalmaStampTable *cst)
{
    HashSearch hs;
    HashEntry *he;
    CalmaStructHash *csh;
    int i;

    /* Every record is in cst_byStart;  cst_byName may omit some */
    HashStartSearch(&hs);
    while ((he = HashNext(&cst->cst_byStart, &hs)) != NULL)
    {
	csh = (CalmaStructHash *)HashGetValue(he);
	if (csh == NULL) continue;
	for (i = 0; i < csh->csh_nchild; i++)
	    freeMagic(csh->csh_children[i]);
	if (csh->csh_children != NULL) freeMagic(csh->csh_children);
	freeMagic(csh);
    }
    HashKill(&cst->cst_byName);
    HashKill(&cst->cst_byStart);
    freeMagic(cst);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaStructStamp --
 *
 * Compute the content-based timestamp of a GDS structure from the hash
 * of its records and the timestamps of the structures it references in
 * the same file, recursively.  References to structures that are not
 * in the file contribute only their names, which are part of the
 * structure's records.
 *
 * Results:
 *	A positive, nonzero timestamp value.
 *
 * Side effects:
 *	Records the computed timestamp in the structure's record.
 *
 * ----------------------------------------------------------------------------
 */

static int
calmaStructStamp(
    CalmaStampTable *cst,	/* Table of the GDS file's structures */
    CalmaStructHash *csh)	/* Structure to compute the stamp of */
{
    HashEntry *he;
    CalmaStructHash *child;
    unsigned long long hash;
    unsigned char bytes[4];
    int i, stamp;

    if (csh->csh_state == 2) return csh->csh_stamp;

    hash = csh->csh_hash;

    /* A reference loop (which is not legal GDS) is not followed */
    if (csh->csh_state == 0)
    {
	csh->csh_state = 1;
	for (i = 0; i < csh->csh_nchild; i++)
	{
	    he = HashLookOnly(&cst->cst_byName, csh->csh_children[i]);
	    if (he == NULL) continue;
	    child = (CalmaStructHash *)HashGetValue(he);
	    if (child == NULL) continue;
	    stamp = calmaStructStamp(cst, child);
	    bytes[0] = (stamp >> 24) & 0xff;
	    bytes[1] = (stamp >> 16) & 0xff;
	    bytes[2] = (stamp >> 8) & 0xff;
	    bytes[3] = stamp & 0xff;
	    hash = calmaFNVHash(hash, bytes, 4);
	}
    }

    /* Fold to a positive 31-bit value;  zero is not a valid timestamp */
    hash ^= (hash >> 31) ^ (hash >> 62);
    csh->csh_stamp = (int)(hash & 0x7fffffff);
    if (csh->csh_stamp == 0) csh->csh_stamp = 1;
    csh->csh_state = 2;
    return csh->csh_stamp;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaStampLookup --
 *
 * Find the content-based timestamp of the read-only cell 'def' in the
 * table of its GDS file, using the cell's GDS_START property.
 *
 * Results:
 *	The timestamp, or zero if the cell has no GDS_START and GDS_END
 *	properties or no structure in the file starts at GDS_START.
 *
 * Side effects:
 *	None.
 *
 * ----------------------------------------------------------------------------
 */

static int
calmaStampLookup(
    CalmaStampTable *cst,
    CellDef *def)
{
    HashEntry *he;
    CalmaStructHash *csh;
    OFFTYPE start;
    bool found;

    /* A cell with GDS_START but no GDS_END is dumped from the whole	*/
    /* file and has no single structure to hash.			*/
    DBPropGetDouble(def, "GDS_END", &found);
    if (!found) return 0;
    start = (OFFTYPE)DBPropGetDouble(def, "GDS_START", &found);
    if (!found) return 0;

    he = HashLookOnly(&cst->cst_byStart, (char *)(spointertype)start);
    if (he == NULL) return 0;
    csh = (CalmaStructHash *)HashGetValue(he);
    if (csh == NULL) return 0;
    return calmaStructStamp(cst, csh);
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaHashStamps --
 *
 * Assign content-based timestamps to the read-only cells created from
 * the GDS file that was just read.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Sets cd_timestamp of the read-only (CDVENDORGDS) cells read from
 *	the file and clears their CDGETNEWSTAMP flags.  Rewinds and reads
 *	the file again.
 *
 * ----------------------------------------------------------------------------
 */

static void
calmaHashStamps(
    FILETYPE file)	/* GDS file that was just read */
{
    CalmaStampTable *cst;
    HashSearch hs;
    HashEntry *he;
    CellDef *def;
    int stamp;

    cst = calmaStampTableRead(file);

    HashStartSearch(&hs);
    while ((he = HashNext(&calmaDefInitHash, &hs)) != NULL)
    {
	def = (CellDef *)HashGetValue(he);
	if (def == NULL) continue;
	if (!(def->cd_flags & CDVENDORGDS)) continue;
	if (def->cd_flags & CDFIXEDSTAMP) continue;

	stamp = calmaStampLookup(cst, def);
	if (stamp == 0) continue;
	def->cd_timestamp = stamp;
	def->cd_flags &= ~CDGETNEWSTAMP;
    }
    calmaStampTableFree(cst);
}

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaVendorStamp --
 *
 * Compute the content-based timestamp of a read-only cell from the GDS
 * file named by its GDS_FILE property.  Each GDS file is read once and
 * kept until CalmaVendorStampFlush() is called.
 *
 * Results:
 *	The timestamp, or zero if the cell is not a read-only cell with
 *	GDS_FILE, GDS_START, and GDS_END properties, or its GDS file cannot
 *	be found, or the file has no structure at GDS_START.
 *
 * Side effects:
 *	May open and read the GDS file.
 *
 * ----------------------------------------------------------------------------
 */

int
CalmaVendorStamp(
    CellDef *def)
{
    CalmaStampTable *cst;
    HashEntry *he;
    FILETYPE fi;
    char *filename, *retfilename;
    bool found;

    filename = DBPropGetString(def, "GDS_FILE", &found);
    if (!found || (filename == NULL) || (*filename == '\0')) return 0;

    fi = CalmaOpenVendorGDS(def, filename, &retfilename);
    if (fi == NULL) return 0;

    if (!calmaStampCacheInit)
    {
	HashInit(&calmaStampCache, 8, HT_STRINGKEYS);
	calmaStampCacheInit = TRUE;
    }
    he = HashFind(&calmaStampCache, retfilename);
    cst = (CalmaStampTable *)HashGetValue(he);
    if (cst == NULL)
    {
	cst = calmaStampTableRead(fi);
	HashSetValue(he, cst);
    }
    FCLOSE(fi);

    return calmaStampLookup(cst, def);
}

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaVendorStampFlush --
 *
 * Free the GDS file tables kept by CalmaVendorStamp().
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
CalmaVendorStampFlush(void)
{
    HashSearch hs;
    HashEntry *he;

    if (!calmaStampCacheInit) return;

    HashStartSearch(&hs);
    while ((he = HashNext(&calmaStampCache, &hs)) != NULL)
	if (HashGetValue(he) != NULL)
	    calmaStampTableFree((CalmaStampTable *)HashGetValue(he));
    HashKill(&calmaStampCache);
    calmaStampCacheInit = FALSE;
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaParseUnits --
 *
 * Process the CALMA_UNITS record that sets the relationship between
 * user units (stored in the stream file) and centimicrons.
 *
 * Results:
 *	TRUE if successful, FALSE if we encountered an error and
 *	the caller should abort.
 *
 * Side effects:
 *	Consumes input.
 *	Sets calmaReadScale1 to the number of centimicrons per user
 *	unit, and calmaReadScale2 to 1, unless calmaReadScale1 would be
 *	less than 1, in which case we set calmaReadScale1 to 1 and
 *	calmaReadScale2 to 1/calmaReadScale1.
 *
 * NOTE:
 *	We don't care about user units, only database units.  The
 *	GDS-II stream specifies the number of meters per database
 *	unit, which we use to compute the number of centimicrons
 *	per database unit.  Since database units are floating point,
 *	there is a possibility of roundoff unless the number of
 *	centimicrons per user unit is an integer value.
 *
 * ----------------------------------------------------------------------------
 */

bool
calmaParseUnits(void)
{
    int nbytes, rtype = 0;
    double metersPerDBUnit;
    double userUnitsPerDBUnit;
    double cuPerDBUnit;
    bool compatible;

    READRH(nbytes, rtype);
#ifdef	lint
    nbytes = nbytes;
#endif	/* lint */

    if (rtype != CALMA_UNITS)
    {
	calmaUnexpected(CALMA_UNITS, rtype);
	return (FALSE);
    }

    /* Skip user units per database unit */
    if (!calmaReadR8(&userUnitsPerDBUnit)) return (FALSE);

    /* Read meters per database unit */
    if (!calmaReadR8(&metersPerDBUnit)) return (FALSE);

    /* Important!  When CalmaReadOnly is TRUE, then this file will have its
     * contents output verbatim.  But if the database units don't match,
     * then it will get output at the wrong scale.  Setting a magnification
     * factor on the instance when generating output might (?) work.  For
     * now, prohibiting a GDS read in read-only mode when the database units
     * don't match.  This forces the user either to reconsider the read-only
     * status or to rewrite the GDS at a compatible scalefactor.
     */
    compatible = TRUE;
    if (CalmaReadOnly == TRUE)
    {
	if (CIFCurStyle->cs_flags & CWF_ANGSTROMS)
	{
	    if ((int)(0.5 + metersPerDBUnit * 1e12) != 100)
	    {
		CalmaReadError("Incompatible scale factor of %g, must be 1e-10.\n",
				metersPerDBUnit);
		TxError("Cannot read this file in read-only mode.\n");
		return FALSE;
	    }
	}
	else
	{
	    if ((int)(0.5 + metersPerDBUnit * 1e11) != 100)
	    {
		CalmaReadError("Incompatible scale factor of %g, must be 1e-9.\n",
				metersPerDBUnit);
		TxError("Cannot read this file in read-only mode.\n");
		return FALSE;
	    }
	}
    }

#ifdef	notdef
    TxPrintf("1 database unit equals %e user units\n", userUnitsPerDBUnit);
    TxPrintf("1 database unit equals %e meters\n", metersPerDBUnit);
    TxPrintf("1 user unit equals %e database units\n", 1.0/userUnitsPerDBUnit);
    TxPrintf("1 meter equals %e database units\n", 1.0/metersPerDBUnit);
#endif	/* notdef */

    /* Meters per database unit (1.0e8 corresponds to traditional centimicrons) */
    cuPerDBUnit = metersPerDBUnit * 1.0e8 * cifCurReadStyle->crs_multiplier;

    /*
     * Multiply database units by calmaReadScale1, then divide
     * by calmaReadScale2 to get CIF units.  The current scheme
     * relies entirely on calmaReadScale1 being an integer.
     */
    if (cuPerDBUnit >= 1.0)
    {
	calmaReadScale1 = (int)(cuPerDBUnit + 0.5);
	calmaReadScale2 = 1;
    }
    else
    {
	cuPerDBUnit = 1.0 / cuPerDBUnit;
	calmaReadScale1 = 1;
	calmaReadScale2 = (int)(cuPerDBUnit + 0.5);
    }
#ifdef	notdef
    TxPrintf("All units to be scaled by %d/%d\n", calmaReadScale1, calmaReadScale2);
#endif	/* notdef */

    return (TRUE);
}

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaReadError --
 *
 * This procedure is called to print out error messages during
 * Calma file reading.
 *
 * Results:
 *      None.
 *
 * Side effects:
 *      An error message is printed.
 *
 * Note:
 *      You can add more arguments if 10 turns out not to be enough.
 *
 * ----------------------------------------------------------------------------
 */

void
CalmaReadError(const char *format, ...)
{
    va_list args;
    OFFTYPE filepos;

    calmaTotalErrors++;
    if (CIFWarningLevel == CIF_WARN_NONE) return;

    if ((calmaTotalErrors < 100) || (CIFWarningLevel != CIF_WARN_LIMIT))
    {
	filepos = FTELL(calmaInputFile);

        if (CIFWarningLevel == CIF_WARN_REDIRECT)
        {
            if (calmaErrorFile != NULL)
            {
                fprintf(calmaErrorFile, "Error while reading cell \"%s\" ",
                                cifReadCellDef->cd_name);
		fprintf(calmaErrorFile, "(byte position %"DLONG_PREFIX"d): ",
				(dlong)filepos);
		va_start(args, format);
		Vfprintf(calmaErrorFile, format, args);
		va_end(args);
            }
        }
        else
        {
            TxError("Error while reading cell \"%s\" ", cifReadCellDef->cd_name);
	    TxError("(byte position %"DLONG_PREFIX"d): ", (dlong)filepos);
	    va_start(args, format);	    
	    TxErrorV(format, args);
	    va_end(args);	    
        }
    }
    else if ((calmaTotalErrors == 100) && (CIFWarningLevel == CIF_WARN_LIMIT))
    {
        TxError("Error limit set:  Remaining errors will not be reported.\n");
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaUnexpected --
 *
 * Complain about a record where we expected one kind but got another.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Prints an error message.
 *
 * ----------------------------------------------------------------------------
 */

void
calmaUnexpected(
    int wanted,	/* Type of record we wanted */
    int got)	/* Type of record we got */
{
    CalmaReadError("Unexpected record type in input: \n");

    if (CIFWarningLevel == CIF_WARN_NONE) return;
    if (calmaTotalErrors < 100 || (CIFWarningLevel != CIF_WARN_LIMIT))
    {
	if (CIFWarningLevel == CIF_WARN_REDIRECT)
	{
	    if (calmaErrorFile != NULL)
	    {
	        fprintf(calmaErrorFile,"    Expected %s record ",
			calmaRecordName(wanted));
		fprintf(calmaErrorFile, "but got %s.\n", calmaRecordName(got));
	    }
	}
	    else
	    {
	        TxError("    Expected %s record ", calmaRecordName(wanted));
	        TxError("but got %s.\n", calmaRecordName(got));
	    }
    }
}

/*
 * ----------------------------------------------------------------------------
 *
 * calmaRecordName --
 *
 * Return a pointer to the printable name of a CALMA record type.
 *
 * Results:
 *	See above.
 *
 * Side effects:
 *	May overwrite the string we returned on the previous call.
 *
 * ----------------------------------------------------------------------------
 */

const char *
calmaRecordName(
    int rtype)
{
    static char numeric[10];
    static const char * const calmaRecordNames[] =
    {
	"HEADER",	"BGNLIB",	"LIBNAME",	"UNITS",
	"ENDLIB",	"BGNSTR",	"STRNAME",	"ENDSTR",
	"BOUNDARY",	"PATH",		"SREF",		"AREF",
	"TEXT",		"LAYER",	"DATATYPE",	"WIDTH",
	"XY",		"ENDEL",	"SNAME",	"COLROW",
	"TEXTNODE",	"NODE",		"TEXTTYPE",	"PRESENTATION",
	"SPACING",	"STRING",	"STRANS",	"MAG",
	"ANGLE",	"UINTEGER",	"USTRING",	"REFLIBS",
	"FONTS",	"PATHTYPE",	"GENERATIONS",	"ATTRTABLE",
	"STYPTABLE",	"STRTYPE",	"ELFLAGS",	"ELKEY",
	"LINKTYPE",	"LINKKEYS",	"NODETYPE",	"PROPATTR",
	"PROPVALUE",	"BOX",		"BOXTYPE",	"PLEX",
	"BGNEXTN",	"ENDEXTN",	"TAPENUM",	"TAPECODE",
	"STRCLASS",	"RESERVED",	"FORMAT",	"MASK",
	"ENDMASKS"
    };

    if (rtype < 0 || rtype >= CALMA_NUMRECORDTYPES)
    {
	(void) sprintf(numeric, "%d", rtype);
	return (numeric);
    }

    return (calmaRecordNames[rtype]);
}

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaStripMatch --
 *
 *	Check a GDS structure name against the list of glob patterns set
 *	by "gds stripglob".
 *
 * Results:
 *	TRUE if the name matches any pattern, meaning that the structure
 *	definition is to be removed from the input;  FALSE otherwise.
 *
 * Side effects:
 *	None.
 *
 * ----------------------------------------------------------------------------
 */

bool
CalmaStripMatch(
    const char *name)
{
    int i;

    if (CalmaStripUsesByName == (char **)NULL) return FALSE;
    for (i = 0; CalmaStripUsesByName[i] != NULL; i++)
	if (Match(CalmaStripUsesByName[i], name))
	    return TRUE;
    return FALSE;
}

/*
 * ----------------------------------------------------------------------------
 *
 * CalmaTechInit --
 *
 * Prepare for a technology file.
 *
 * Results:
 *	None.
 *
 * Side effects:
 *	Error checking.
 *
 * ----------------------------------------------------------------------------
 */

void
CalmaTechInit(void)
{
    ASSERT(sizeof(FourByteInt)==4, "definition in calmaInt.h");
    ASSERT(sizeof(TwoByteInt)==2, "definition in calmaInt.h");

    /* Initialize CalmaFlattenByName to have one entry for	*/
    /* "*_CDNS_*" to match the name style used by many foundry	*/
    /* cells and which corresponds to pcells that often split	*/
    /* layers between cells in ways that magic can't cope with;	*/
    /* and whose original parameterized functions cannot be	*/
    /* recovered by magic anyway.  When necessary, this default	*/
    /* can be overridden by the	"gds flatglob none" command	*/
    /* option.							*/

    if (CalmaFlattenUsesByName == (char **)NULL)
    {
	CalmaFlattenUsesByName = (char **)mallocMagic(2 * sizeof(char *));
	*CalmaFlattenUsesByName = StrDup((char **)NULL, "*_CDNS_*");
	*(CalmaFlattenUsesByName + 1) = NULL;
    }
}
