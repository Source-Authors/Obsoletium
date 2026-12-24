//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//
//=============================================================================//
// vis.c

#include "vis.h"
#include "threads.h"
#include <cstdlib>
#include <optional>
#include "pacifier.h"
#include "vmpi.h"
#include "mpivis.h"
#include "tier1/strtools.h"
#include "collisionutils.h"
#include "tier0/icommandline.h"
#include "vmpi_tools_shared.h"
#include "ilaunchabledll.h"
#include "tier0/scoped_breakpad_handler.h"
#include "loadcmdline.h"
#include "byteswap.h"
#include "bspflags.h"

#include "scoped_app_locale.h"

#include "winlite.h"

int			g_numportals;
int			portalclusters;

char		inbase[32];

portal_t	*portals;
leaf_t		*leafs;

int			c_portaltest, c_portalpass, c_portalcheck;

byte		*uncompressedvis;

byte		*vismap, *vismap_p, *vismap_end;	// past visfile
int			originalvismapsize;

int			leafbytes;				// (portalclusters+63)>>3
int			leafarchwords;

int			portalbytes, portalarchwords;

bool		fastvis;
bool		nosort;

int			totalvis;

portal_t	*sorted_portals[MAX_MAP_PORTALS*2];

bool		g_bUseRadius = false;
double		g_VisRadius = 4096.0f * 4096.0f;

bool		g_bLowPriority = false;

//=============================================================================

void PlaneFromWinding (winding_t *w, plane_t *plane)
{
	Vector		v1, v2;

// calc plane
	VectorSubtract (w->points[2], w->points[1], v1);
	VectorSubtract (w->points[0], w->points[1], v2);
	CrossProduct (v2, v1, plane->normal);
	VectorNormalize (plane->normal);
	plane->dist = DotProduct (w->points[0], plane->normal);
}


/*
==================
NewWinding
==================
*/
winding_t *NewWinding (int points)
{
	if (points > MAX_POINTS_ON_WINDING)
		Error ("NewWinding: %i points, max %d", points, MAX_POINTS_ON_WINDING);

	// dimhotepus: Use offsetof instead of hand-written magic
	constexpr size_t pointsOffset = offsetof(winding_t, points);
	const size_t windingSize = pointsOffset + sizeof(Vector) * points;

	winding_t *w = (winding_t *)calloc(1, windingSize);

	return w;
}

void pw(winding_t *w)
{
	for (int i=0 ; i<w->numpoints ; i++)
		Msg ("(%5.1f, %5.1f, %5.1f)\n",w->points[i][0], w->points[i][1],w->points[i][2]);
}

//=============================================================================

/*
=============
SortPortals

Sorts the portals from the least complex, so the later ones can reuse
the earlier information.
=============
*/
static bool PComp (const portal_t *a, const portal_t *b)
{
	return a->nummightsee < b->nummightsee;
}

void BuildTracePortals( int clusterStart )
{
	leaf_t *leaf = &leafs[g_TraceClusterStart];
	g_numportals = leaf->portals.Count();
	for ( int i = 0; i < g_numportals; i++ )
	{
		sorted_portals[i] = leaf->portals[i];
	}
}

void SortPortals (void)
{
	int		i;
	
	for (i=0 ; i<g_numportals*2 ; i++)
		sorted_portals[i] = &portals[i];

	if (nosort)
		return;
	std::sort (sorted_portals, sorted_portals + g_numportals*2, PComp);
}


/*
==============
LeafVectorFromPortalVector
==============
*/
int LeafVectorFromPortalVector (byte *portalbits, byte *leafbits)
{
	int			i;
	portal_t	*p;
	int			c_leafs;


	memset (leafbits, 0, leafbytes);

	for (i=0 ; i<g_numportals*2 ; i++)
	{
		if ( CheckBit( portalbits, i ) )
		{
			p = portals+i;
			SetBit( leafbits, p->leaf );
		}
	}

	c_leafs = CountBits (leafbits, portalclusters);

	return c_leafs;
}


/*
===============
ClusterMerge

Merges the portal visibility for a leaf
===============
*/
void ClusterMerge (int clusternum)
{
	alignas(intp) byte portalvector[MAX_PORTALS/4];      // 4 because portal bytes is * 2
	byte		uncompressed[MAX_MAP_LEAFS/8];
	int			numvis;
	int			pnum;

	// OR together all the portalvis bits

	memset (portalvector, 0, portalbytes);
	leaf_t *leaf = &leafs[clusternum];

	intp i = 0;
	for (auto *p : leaf->portals)
	{
		if (p->status != stat_done)
			Error ("portal not done %zd 0x%p 0x%p\n", i, p, portals);
		for (int j=0 ; j<portalarchwords ; j++)
			((intp *)portalvector)[j] |= ((intp *)p->portalvis)[j];
		pnum = p - portals;
		SetBit( portalvector, pnum );

		++i;
	}

	// convert portal bits to leaf bits
	numvis = LeafVectorFromPortalVector (portalvector, uncompressed);

#if 0
	// func_viscluster makes this happen all the time because it allows a non-convex set of portals
	// My analysis says this is ok, but it does make this check for errors in vis kind of useless
	if ( CheckBit( uncompressed, clusternum ) )
		Warning("WARNING: Cluster portals saw into cluster\n");
#endif

	SetBit( uncompressed, clusternum );
	numvis++;		// count the leaf itself

	// save uncompressed for PHS calculation
	memcpy (uncompressedvis + clusternum*leafbytes, uncompressed, leafbytes);

	qprintf ("cluster %4i: %4i visible\n", clusternum, numvis);
	totalvis += numvis;
}

static int CompressAndCrosscheckClusterVis( int clusternum )
{
	int		optimized = 0;
	byte	compressed[MAX_MAP_LEAFS/8];
//
// compress the bit string
//
	byte *uncompressed = uncompressedvis + clusternum*leafbytes;
	for ( int i = 0; i < portalclusters; i++ )
	{
		if ( i == clusternum )
			continue;

		if ( CheckBit( uncompressed, i ) )
		{
			byte *other = uncompressedvis + i*leafbytes;
			if ( !CheckBit( other, clusternum ) )
			{
				ClearBit( uncompressed, i );
				optimized++;
			}
		}
	}
	intp numbytes = CompressVis( uncompressed, compressed );

	byte *dest = vismap_p;
	vismap_p += numbytes;
	
	if (vismap_p > vismap_end)
		Error ("Vismap expansion overflow");

	dvis->bitofs[clusternum][DVIS_PVS] = dest-vismap;

	memcpy( dest, compressed, numbytes );

	// check vis data
	DecompressVis( vismap + dvis->bitofs[clusternum][DVIS_PVS], compressed );

	return optimized;
}


/*
==================
CalcPortalVis
==================
*/
void CalcPortalVis (void)
{
	int		i;

	// fastvis just uses mightsee for a very loose bound
	if( fastvis )
	{
		for (i=0 ; i<g_numportals*2 ; i++)
		{
			portals[i].portalvis = portals[i].portalflood;
			portals[i].status = stat_done;
		}
		return;
	}

#ifdef MPI
	if (g_bUseMPI) 
	{
		RunMPIPortalFlow();
		return;
	}
#endif

	// dimhotepus: Don't let 'else' bind to 'if ( fastvis )' when MPI is off.
	RunThreadsOnIndividual (g_numportals*2, true, PortalFlow);
}


void CalcVisTrace (void)
{
    RunThreadsOnIndividual (g_numportals*2, true, BasePortalVis);
	BuildTracePortals( g_TraceClusterStart );
	// NOTE: We only schedule the one-way portals out of the start cluster here
	// so don't run g_numportals*2 in this case
	RunThreadsOnIndividual (g_numportals, true, PortalFlow);
}

/*
==================
CalcVis
==================
*/
void CalcVis (void)
{
	int		i;

#ifdef MPI
	if (g_bUseMPI) 
	{
		RunMPIBasePortalVis();
	}
	else 
#endif
	{
	    RunThreadsOnIndividual (g_numportals*2, true, BasePortalVis);
	}

	SortPortals ();

	CalcPortalVis ();

	//
	// assemble the leaf vis lists by oring the portal lists
	//
	for ( i = 0; i < portalclusters; i++ )
	{
		ClusterMerge( i );
	}

	int count = 0;
	// Now crosscheck each leaf's vis and compress
	for ( i = 0; i < portalclusters; i++ )
	{
		count += CompressAndCrosscheckClusterVis( i );
	}

		
	Msg ("Optimized: %d visible clusters (%.2f%%)\n", count, count*100.0/totalvis);
	Msg ("Total clusters visible: %i\n", totalvis);
	Msg ("Average clusters visible: %i\n", totalvis / portalclusters);
}


void SetPortalSphere (portal_t *p)
{
	int		i;
	Vector	total, dist;
	winding_t	*w;
	float	r, bestr;

	w = p->winding;
	VectorCopy (vec3_origin, total);
	for (i=0 ; i<w->numpoints ; i++)
	{
		VectorAdd (total, w->points[i], total);
	}
	
	for (i=0 ; i<3 ; i++)
		total[i] /= w->numpoints;

	bestr = 0;		
	for (i=0 ; i<w->numpoints ; i++)
	{
		VectorSubtract (w->points[i], total, dist);
		r = VectorLength (dist);
		if (r > bestr)
			bestr = r;
	}
	VectorCopy (total, p->origin);
	p->radius = bestr;
}

// dimhotepus: Dispatch vec_t type.
using vector_type_t = std::conditional_t<
	std::is_same_v<float, vec_t>,
	float,
	std::conditional_t<
		std::is_same_v<double, vec_t>,
		double,
		void
	>
>;

static constexpr const char* GetVector3FormatSpecifier() {
	if constexpr (std::is_same_v<float, vector_type_t>)
		return "(%f %f %f ) ";

	if constexpr (std::is_same_v<double, vector_type_t>)
		return "(%lf %lf %lf ) ";

	return "";
};

/*
============
LoadPortals
============
*/
void LoadPortals (char *name)
{
	int			leafnums[2];
	plane_t		plane;

	FILE *f;

	// Open the portal file.
#ifdef MPI
	if ( g_bUseMPI )
	{
		// If we're using MPI, copy off the file to a temporary first. This will download the file
		// from the MPI master, then we get to use nice functions like fscanf on it.
		char tempPath[MAX_PATH], tempFile[MAX_PATH];
		if ( GetTempPath( sizeof( tempPath ), tempPath ) == 0 )
		{
			Error( "LoadPortals: GetTempPath failed.\n" );
		}

		if ( GetTempFileName( tempPath, "vvis_portal_", 0, tempFile ) == 0 )
		{
			Error( "LoadPortals: GetTempFileName failed.\n" );
		}
		
		CUtlVector<char> data;

		{
			// Read all the data from the network file into memory.
			FileHandle_t hFile = g_pFileSystem->Open(name, "r");
			if ( !hFile )
				Error( "LoadPortals( %s ): couldn't get file from master.\n", name );

			RunCodeAtScopeExit(g_pFileSystem->Close(hFile));

			data.SetCount( g_pFileSystem->Size( hFile ) );
			g_pFileSystem->Read( data.Base(), data.Count(), hFile );
		}

		// Dump it into a temp file.
		f = fopen( tempFile, "wt" );
		if (f)
		{
			{
				RunCodeAtScopeExit(fclose( f ));

				fwrite( data.Base(), 1, data.Count(), f );
			}

			// Open the temp file up.
			f = fopen( tempFile, "rSTD" ); // read only, sequential, temporary, delete on close
		}
	}
	else
#endif
	{
		f = fopen( name, "r" );
	}

	if ( !f )
		Error ("LoadPortals: couldn't read %s\n",name);

	RunCodeAtScopeExit(fclose(f));
	
	char magic[80];
	if (fscanf (f,"%79s\n%i\n%i\n",magic, &portalclusters, &g_numportals) != 3)
		Error ("LoadPortals %s: failed to read header", name);
	// dimhotepus: Ensure zero termination.
	magic[std::size(magic) - 1] = '\0';

	if (stricmp(magic,PORTALFILE) != 0)
		Error ("LoadPortals %s: not a portal file", name);

	Msg ("%4i portalclusters\n", portalclusters);
	Msg ("%4i numportals\n", g_numportals);

	if (g_numportals * 2 >= MAX_PORTALS)
	{
		Error("The map overflows the max portal count (%d of max %d)!\n", g_numportals, MAX_PORTALS / 2 );
	}

	// these counts should take advantage of 64 bit systems automatically
	leafbytes = ((portalclusters+63)&~63)>>3;
	// dimhotepus: long -> intp.
	leafarchwords = leafbytes / sizeof(intp);
	AssertMsg(leafbytes % sizeof(intp) == 0,
		"Can't use CPU arch dependent type to copy leafs.");
	
	portalbytes = ((g_numportals*2+63)&~63)>>3;
	// dimhotepus: long -> intp.
	portalarchwords = portalbytes / sizeof(intp);
	AssertMsg(portalbytes % sizeof(intp) == 0,
		"Can't use CPU arch dependent type to copy portals.");

	// each file portal is split into two memory portals
	portals = (portal_t*)calloc(2*g_numportals, sizeof(portal_t));
	leafs = (leaf_t*)calloc(portalclusters, sizeof(leaf_t));

	originalvismapsize = portalclusters*leafbytes;
	uncompressedvis = (byte*)malloc(originalvismapsize);

	vismap = vismap_p = dvisdata;
	dvis->numclusters = portalclusters;
	vismap_p = (byte *)&dvis->bitofs[portalclusters];

	vismap_end = vismap + MAX_MAP_VISIBILITY;

	int i;
	portal_t *p;
	int numpoints;
	for (i=0, p=portals ; i<g_numportals ; i++)
	{
		if (fscanf (f, "%i %i %i ", &numpoints, &leafnums[0], &leafnums[1])
			!= 3)
			Error ("LoadPortals: reading portal %i", i);

		// dimhotepus: Correctly check lower bound.
		if ( numpoints < 3 || numpoints > MAX_POINTS_ON_WINDING )
			Error ("LoadPortals: portal %i has bad point count %i (valid 3..%i)", i, numpoints, MAX_POINTS_ON_WINDING);

		// dimhotepus: Correctly check lower bound.
		if ( leafnums[0] < 0 || leafnums[0] >= portalclusters ||
		     leafnums[1] < 0 || leafnums[1] >= portalclusters )
			Error ("LoadPortals: portal %i has bad leafs %i, %i (valid 0..%i)",
				i, leafnums[0], leafnums[1], portalclusters - 1);
		
		winding_t *w = p->winding = NewWinding (numpoints);
		w->original = true;
		w->numpoints = numpoints;
		
		for (int j=0 ; j<numpoints ; j++)
		{
			vector_type_t v[3] = {};
			constexpr auto format = GetVector3FormatSpecifier();

			// scanf into double, then assign to vec_t
			// so we don't care what size vec_t is
			if (fscanf (f, format, &v[0], &v[1], &v[2]) != 3)
				Error ("LoadPortals: reading portal %i", i);
			for (int k=0 ; k<3 ; k++)
				w->points[j][k] = v[k];
		}
		fscanf (f, "\n");
		
	// calc plane
		PlaneFromWinding (w, &plane);

	// create forward portal
		leaf_t *l = &leafs[leafnums[0]];
		l->portals.AddToTail(p);
		
		p->winding = w;
		VectorSubtract (vec3_origin, plane.normal, p->plane.normal);
		p->plane.dist = -plane.dist;
		p->leaf = leafnums[1];
		SetPortalSphere (p);
		p++;
		
	// create backwards portal
		l = &leafs[leafnums[1]];
		l->portals.AddToTail(p);
		
		p->winding = NewWinding(w->numpoints);
		p->winding->numpoints = w->numpoints;
		for (int j=0 ; j<w->numpoints ; j++)
		{
			VectorCopy (w->points[w->numpoints-1-j], p->winding->points[j]);
		}

		p->plane = plane;
		p->leaf = leafnums[0];
		SetPortalSphere (p);
		p++;

	}
}


/*
================
CalcPAS

Calculate the PAS (Potentially Audible Set)
by ORing together all the PVS visible from a leaf
================
*/
void CalcPAS (void)
{
	alignas(intp) byte	uncompressed[MAX_MAP_LEAFS/8];
	byte	compressed[MAX_MAP_LEAFS/8];
	
	intp *dest, *src;

	Msg ("Building PAS...\n");

	int count = 0;
	for (int i=0 ; i<portalclusters ; i++)
	{
		byte *scan = uncompressedvis + i*leafbytes;

		// dimhotepus: Add size check to catch usage issues.
		Assert(leafbytes <= ssize(uncompressed));
		memcpy (uncompressed, scan, leafbytes);

		// dimhotepus: Add size check to catch usage issues.
		Assert(leafarchwords * static_cast<intp>(sizeof(intp)) <= ssize(uncompressed));
		for (int j=0 ; j<leafbytes ; j++)
		{
			int bitbyte = scan[j];
			if (!bitbyte)
				continue;

			for (int k=0 ; k<8 ; k++)
			{
				if (! (bitbyte & (1<<k)) )
					continue;

				// OR this pvs row into the phs
				int index = ((j<<3)+k);
				if (index >= portalclusters)
					Error ("Bad bit %d (>= %d) in PVS", index, portalclusters);	// pad bits should be 0

				src = (intp *)(uncompressedvis + index*leafbytes);
				dest = (intp *)uncompressed;

				for (int l=0 ; l<leafarchwords ; l++)
					((intp *)uncompressed)[l] |= src[l];
			}
		}
		for (int j=0 ; j<portalclusters ; j++)
		{
			if ( CheckBit( uncompressed, j ) )
			{
				count++;
			}
		}

	//
	// compress the bit string
	//
		intp j = CompressVis (uncompressed, compressed);

		dest = (intp *)vismap_p;
		vismap_p += j;
		
		if (vismap_p > vismap_end)
			Error ("Vismap expansion overflow");

		dvis->bitofs[i][DVIS_PAS] = (byte *)dest-vismap;

		memcpy (dest, compressed, j);
	}

	Msg ("Average clusters audible: %i\n", count/portalclusters);
}



static void GetBoundsForFace( int faceID, Vector &faceMin, Vector &faceMax )
{
	ClearBounds( faceMin, faceMax );
	dface_t *pFace = &dfaces[faceID];
	int i;
	for( i = pFace->firstedge; i < pFace->firstedge + pFace->numedges; i++ )
	{
		int edgeID = dsurfedges[i];
		if( edgeID < 0 )
		{
			edgeID = -edgeID;
		}
		dedge_t *pEdge = &dedges[edgeID];
		dvertex_t *pVert0 = &dvertexes[pEdge->v[0]];
		dvertex_t *pVert1 = &dvertexes[pEdge->v[1]];
		AddPointToBounds( pVert0->point, faceMin, faceMax );	
		AddPointToBounds( pVert1->point, faceMin, faceMax );	
	}
}

// FIXME: should stick this in mathlib
static float GetMinDistanceBetweenBoundingBoxes( const Vector &min1, const Vector &max1, 
												 const Vector &min2, const Vector &max2 )
{
	if( IsBoxIntersectingBox( min1, max1, min2, max2 ) )
	{
		return 0.0f;
	}

	Vector axisDist;
	int i;
	for( i = 0; i < 3; i++ )
	{
		if( min1[i] <= max2[i] && max1[i] >= min2[i] )
		{
			// the intersection in this dimension.
			axisDist[i] = 0.0f;
		}
		else
		{
			float dist1, dist2;
			dist1 = min1[i] - max2[i];
			dist2 = min2[i] - max1[i];
			axisDist[i] = dist1 > dist2 ? dist1 : dist2;
			Assert( axisDist[i] > 0.0f );
		}
	}

	float mag = axisDist.Length();
	Assert( mag > 0.0f );
	return mag;
}

static float CalcDistanceFromLeafToWater( int leafNum )
{
	byte	uncompressed[MAX_MAP_LEAFS/8];

	int j, k;

	// If we know that this one doesn't see a water surface then don't bother doing anything.
	if( ((dleafs[leafNum].contents & CONTENTS_TESTFOGVOLUME) == 0) && ( dleafs[leafNum].leafWaterDataID == -1 ) )
		return 65535; // FIXME: make a define for this.
	
	// First get the vis data..
	int cluster = dleafs[leafNum].cluster;
	if (cluster < 0)
		return 65535; // FIXME: make a define for this.
	
	DecompressVis( &dvisdata[dvis->bitofs[cluster][DVIS_PVS]], uncompressed );
	
	float minDist = 65535.0f; // FIXME: make a define for this.
	
	Vector leafMin, leafMax;
	
	leafMin[0] = ( float )dleafs[leafNum].mins[0];
	leafMin[1] = ( float )dleafs[leafNum].mins[1];
	leafMin[2] = ( float )dleafs[leafNum].mins[2];
	leafMax[0] = ( float )dleafs[leafNum].maxs[0];
	leafMax[1] = ( float )dleafs[leafNum].maxs[1];
	leafMax[2] = ( float )dleafs[leafNum].maxs[2];

/*
	CUtlVector<listplane_t> temp;
	
	// build a convex solid out of the planes so that we can get at the triangles.
	for( j = dleafs[i].firstleafbrush; j < dleafs[i].firstleafbrush + dleafs[i].numleafbrushes; j++ )
	{
		dbrush_t *pBrush = &dbrushes[j];
		for( k = pBrush->firstside; k < pBrush->firstside + pBrush->numsides; k++ )
		{
			dbrushside_t *pside = dbrushsides + k;
			dplane_t *pplane = dplanes + pside->planenum;
			AddListPlane( &temp, pplane->normal[0], pplane->normal[1], pplane->normal[2], pplane->dist );
		}
		CPhysConvex *pConvex = physcollision->ConvexFromPlanes( (float *)temp.Base(), temp.Count(), VPHYSICS_MERGE );
		ConvertConvexToCollide(  &pConvex, 
			temp.RemoveAll();
	}
*/

	// Iterate over all potentially visible clusters from this leaf
	for (j = 0; j < dvis->numclusters; ++j)
	{
		// Don't need to bother if this is the same as the current cluster
		if (j == cluster)
			continue;
		
		// If the cluster isn't in our current pvs, then get out of here.
		if ( !CheckBit( uncompressed, j ) )
			continue;
		
		// Found a visible cluster, now iterate over all leaves
		// inside that cluster
		for (k = 0; k < g_ClusterLeaves[j].leafCount; ++k)
		{
			int nClusterLeaf = g_ClusterLeaves[j].leafs[k];
			
			// Don't bother testing the ones that don't see a water boundary.
			if( ((dleafs[nClusterLeaf].contents & CONTENTS_TESTFOGVOLUME) == 0) && ( dleafs[nClusterLeaf].leafWaterDataID == -1 ) )
				continue;	

			// Find the minimum distance between each surface on the boundary of the leaf 
			// that we have the pvs for and each water surface in the leaf that we are testing.
			int nFirstFaceID = dleafs[nClusterLeaf].firstleafface;
			for( int leafFaceID = 0; leafFaceID < dleafs[nClusterLeaf].numleaffaces; ++leafFaceID )
			{
				int faceID = dleaffaces[nFirstFaceID + leafFaceID];
				dface_t *pFace = &dfaces[faceID];
				if( pFace->texinfo == -1 )
					continue;

				texinfo_t *pTexInfo = &texinfo[pFace->texinfo];
				if( pTexInfo->flags & SURF_WARP )
				{
					// Woo hoo!!!  We found a water face.
					// compare the bounding box of the face with the bounding
					// box of the leaf that we are looking from and see
					// what the closest distance is.
					// FIXME: this could be a face/face distance between the water
					// face and the bounding volume of the leaf.
					
					// Get the bounding box of the face
					Vector faceMin, faceMax;
					GetBoundsForFace( faceID, faceMin, faceMax );
					float dist = GetMinDistanceBetweenBoundingBoxes( leafMin, leafMax, faceMin, faceMax );
					if( dist < minDist )
					{
						minDist = dist;
					}
				}
			}
		}
	}
	return minDist;
}

static void CalcDistanceFromLeavesToWater( void )
{
	int i;
	for( i = 0; i < numleafs; i++ )
	{
		g_LeafMinDistToWater[i] = ( unsigned short )CalcDistanceFromLeafToWater( i );
	}
}

//-----------------------------------------------------------------------------
// Using the PVS, compute the visible fog volumes from each leaf
//-----------------------------------------------------------------------------
static void CalcVisibleFogVolumes()
{
	byte	uncompressed[MAX_MAP_LEAFS/8];

	int i, j, k;

	// Clear the contents flags for water testing
	for (i = 0; i < numleafs; ++i)
	{
		dleafs[i].contents &= ~CONTENTS_TESTFOGVOLUME;
		g_LeafMinDistToWater[i] = 65535;
	}

	for (i = 0; i < numleafs; ++i)
	{
		// If we've already discovered that this leaf needs testing,
		// no need to go through the work again...
		if (dleafs[i].contents & CONTENTS_TESTFOGVOLUME)
		{
			Assert((dleafs[i].contents & (CONTENTS_SLIME | CONTENTS_WATER)) == 0);
			continue;
		}

		// Don't bother checking fog volumes from solid leaves
		if (dleafs[i].contents & CONTENTS_SOLID)
			continue;

		// Look only for leaves which are visible from leaves that have fluid in them.
		if ( dleafs[i].leafWaterDataID == -1 )
			continue;

		// Don't bother about looking from CONTENTS_SLIME; we're not going to treat that as interesting.
		// because slime is opaque
		if ( dleafs[i].contents & CONTENTS_SLIME )
			continue;

		// First get the vis data..
		int cluster = dleafs[i].cluster;
		if (cluster < 0)
			continue;

		DecompressVis( &dvisdata[dvis->bitofs[cluster][DVIS_PVS]], uncompressed );

		// Iterate over all potentially visible clusters from this leaf
		for (j = 0; j < dvis->numclusters; ++j)
		{
			// Don't need to bother if this is the same as the current cluster
			if (j == cluster)
				continue;

			if ( !CheckBit( uncompressed, j ) )
				continue;

			// Found a visible cluster, now iterate over all leaves
			// inside that cluster
			for (k = 0; k < g_ClusterLeaves[j].leafCount; ++k)
			{
				int nClusterLeaf = g_ClusterLeaves[j].leafs[k];

				// Don't bother checking fog volumes from solid leaves
				if ( dleafs[nClusterLeaf].contents & CONTENTS_SOLID )
					continue;

				// Don't bother checking from any leaf that's got fluid in it
				if ( dleafs[nClusterLeaf].leafWaterDataID != -1 )
					continue;

				// Here, we've found a case where a non-liquid leaf is visible from a liquid leaf
				// So, in this case, we have to do the expensive test during rendering.
				dleafs[nClusterLeaf].contents |= CONTENTS_TESTFOGVOLUME;
			}
		}
	}
}


//-----------------------------------------------------------------------------
// Compute the bounding box, excluding 3D skybox + skybox, add it to keyvalues
//-----------------------------------------------------------------------------
float DetermineVisRadius( )
{
	float flRadius = -1;

	// Check the max vis range to determine the vis radius
	for (int i = 0; i < num_entities; ++i)
	{
		const char* pEntity = ValueForKey(&entities[i], "classname");
		if (V_strieq(pEntity, "env_fog_controller"))
		{
			flRadius = FloatForKey (&entities[i], "farz");
			if (flRadius == 0.0f)
				flRadius = -1.0f;
			break;
		}
	}

	return flRadius;
}

void MarkLeavesAsRadial()
{
	for ( int i = 0; i < numleafs; i++ )
	{
		dleafs[i].flags |= LEAF_FLAGS_RADIAL;
	}
}


int ParseCommandLine( int argc, char **argv )
{
	int i;
	for (i=1 ; i<argc ; i++)
	{
		if (V_strieq(argv[i],"-threads"))
		{
			if ( ++i < argc )
			{
				numthreads = atoi (argv[i]);
				if ( numthreads <= 0 )
				{
					Error("Expected positive value after '-threads'.\n" );
					return -1;
				}

				Msg( "--threads: %d\n", numthreads );
			}
			else
			{
				Error("Expected a value after '-threads'.\n" );
				return -1;
			}
		}
		else if (V_strieq(argv[i], "-fast"))
		{
			Msg ("--fast-vis: true\n");
			fastvis = true;
		}
		else if (V_strieq(argv[i], "-v") || V_strieq(argv[i], "-verbose"))
		{
			Msg ("--verbose: true\n");
			verbose = true;
		}
		else if( V_strieq( argv[i], "-radius_override" ) )
		{
			// dimhotepus: Check value is present.
			if ( i + 1 >= argc )
			{
				Error( "Expected a value after '-radius_override'.\n" );
				return -1;
			}

			g_bUseRadius = true;
			// dimhotepus: atof -> V_atof
			g_VisRadius = V_atof( argv[i+1] );
			i++;
			Msg( "--radius-override: %4.2f\n", g_VisRadius );
			g_VisRadius = g_VisRadius * g_VisRadius;   // so distance check can be squared
		}
		else if( V_strieq( argv[i], "-trace" ) )
		{
			// dimhotepus: Check both values are present.
			if ( i + 2 >= argc )
			{
				Error( "Expected <start cluster> <end cluster> after '-trace'.\n" );
				return -1;
			}

			g_TraceClusterStart = atoi( argv[i+1] );
			i++;
			g_TraceClusterStop = atoi( argv[i+1] );
			i++;
			Msg( "--trace: Tracing vis from cluster %d to %d\n", g_TraceClusterStart, g_TraceClusterStop );
		}
		else if (V_strieq (argv[i],"-nosort"))
		{
			Msg ("--no-sort: true\n");
			nosort = true;
		}
		else if (V_strieq (argv[i],"-tmpin"))
		{
			Msg ("--tmpin: Read from /tmp\n");
			V_strcpy_safe (inbase, "/tmp");
		}
		else if( V_strieq( argv[i], "-low" ) )
		{
			Msg( "--low: Run worker threads with low priority\n" );
			g_bLowPriority = true;
		}
		// dimhotepus: Full minidumps are not supported anymore, but accept the
		// option so existing compile configs (Hammer, CompilePal) keep working.
		else if ( V_strieq( argv[i], "-FullMinidumps" ) )
		{
			Warning( "-FullMinidumps is not supported anymore, ignored.\n" );
		}
		else if ( V_strieq( argv[i], CMDLINEOPTION_NOVCONFIG ) )
		{
			Msg( "--no-vconfig: true\n" );
		}
		else if ( V_strieq( argv[i], "-vproject" ) || V_strieq( argv[i], "-game" ) )
		{
			++i;
		}
		else if ( V_strieq( argv[i], "-allowdebug" ) || V_strieq( argv[i], "-steam" ) )
		{
			Msg( "--allow-debug or --steam: true\n" );
			// nothing to do here, but don't bail on this option
		}
		// NOTE: the -mpi checks must come last here because they allow the previous argument 
		// to be -mpi as well. If it game before something else like -game, then if the previous
		// argument was -mpi and the current argument was something valid like -game, it would skip it.
#ifdef MPI
		else if ( !Q_strncasecmp( argv[i], "-mpi", 4 ) || !Q_strncasecmp( argv[i-1], "-mpi", 4 ) )
		{
			if ( stricmp( argv[i], "-mpi" ) == 0 )
				g_bUseMPI = true;

			Msg("--mpi: %s MPI", g_bUseMPI ? "Enable" : "Disable" );
		
			// Any other args that start with -mpi are ok too.
			if ( i == argc - 1 )
				break;
		}
#endif
		else if (argv[i][0] == '-')
		{
			Warning("Unknown option \"%s\".\n\n", argv[i]);
			i = 100000;	// force it to print the usage
			break;
		}
		else
			break;
	}
	return i;
}


void PrintCommandLine( int argc, char **argv )
{
	Warning( "Command line: " );
	for ( int z=0; z < argc; z++ )
	{
		Warning( "\"%s\" ", argv[z] );
	}
	Warning( "\n\n" );
}


void PrintUsage( int argc, char **argv )
{
	PrintCommandLine( argc, argv );

	Warning(	
		"usage  : vvis [options...] bspfile\n"
		"example: vvis -fast c:\\hl2\\hl2\\maps\\test\n"
		"\n"
		"Common options:\n"
		"\n"
		"  -v (or -verbose): Turn on verbose output (also shows more command\n"
		"                    line options).\n"
		"  -fast           : Only do first quick pass on vis calculations.\n"
#ifdef MPI
		"  -mpi            : Use VMPI to distribute computations.\n"
#endif
		"  -low            : Run as an idle-priority process.\n"
		"\n"
		"  -vproject <directory> : Override the VPROJECT environment variable.\n"
		"  -game <directory>     : Same as -vproject.\n"
		"\n"
		"Other options:\n"
		"  -novconfig      : Don't bring up graphical UI on vproject errors.\n"
		"  -radius_override <radius>: Force a vis radius, regardless of whether an\n"
		"                    env_fog_controller specifies one.\n"
#ifdef MPI
		"  -mpi_pw <pw>    : Use a password to choose a specific set of VMPI workers.\n"
#endif
		"  -threads        : Control the number of threads vvis uses (defaults to the #\n"
		"                    of processors on your machine).\n"
		"  -nosort         : Don't sort portals (sorting is an optimization).\n"
		"  -tmpin          : Make portals come from \\tmp\\<mapname>.\n"
		"  -trace <start cluster> <end cluster> : Writes a linefile that traces the vis from one cluster to another for debugging map vis.\n"
		// dimhotepus: Not supported anymore.
		"  -FullMinidumps  : Ignored (kept for compatibility).\n"
		"\n"
#if 1 // Disabled for the initial SDK release with VMPI so we can get feedback from selected users.
		);
#else
		"  -mpi_ListParams : Show a list of VMPI parameters.\n"
		"\n"
		);

	// Show VMPI parameters?
	for ( int i=1; i < argc; i++ )
	{
		if ( V_strieq( argv[i], "-mpi_ListParams" ) )
		{
			Warning( "--mpi-list-params: VMPI-specific options:\n\n" );

			bool bIsSDKMode = VMPI_IsSDKMode();
			for ( int i=k_eVMPICmdLineParam_FirstParam+1; i < k_eVMPICmdLineParam_LastParam; i++ )
			{
				if ( (VMPI_GetParamFlags( (EVMPICmdLineParam)i ) & VMPI_PARAM_SDK_HIDDEN) && bIsSDKMode )
					continue;
					
				Warning( "[%s]\n", VMPI_GetParamString( (EVMPICmdLineParam)i ) );
				Warning( VMPI_GetParamHelpString( (EVMPICmdLineParam)i ) );
				Warning( "\n\n" );
			}
			break;
		}
	}
#endif
}


int RunVVis( int argc, char **argv )
{
#ifdef PLATFORM_64BITS
	Msg( "Valve Software - vvis [64 bit] (%s)\n", __DATE__ );
#else
	Msg( "Valve Software - vvis (%s)\n", __DATE__ );
#endif

	char	portalfile[MAX_FILEPATH];
	char		source[MAX_FILEPATH];
	char		mapFile[MAX_FILEPATH];

	verbose = false;

	const ScopedFileSystem scopedFileSystem(argv[argc - 1]);

	// The ExpandPath is just for VMPI. VMPI's file system needs the basedir in front of all filenames,
	// so we prepend qdir here.

	// XXX(johns): Somewhat preserving legacy behavior here to avoid changing tool behavior, there's no specific rhyme
	//             or reason to this. We get just the base name we were passed, discarding any directory or extension
	//             information. We then ExpandPath() it (see VMPI comment above), and tack on .bsp for the file access
	//             parts.
	V_FileBase( argv[ argc - 1 ], mapFile );
	V_strcpy_safe( mapFile, ExpandPath( mapFile ) );
	V_strcat_safe( mapFile, ".bsp" );

	// Source is just the mapfile without an extension at this point...
	V_strcpy_safe( source, mapFile );
	V_StripExtension( source, source );

	// dimhotepus: Reorder to apply command line from file, too.
	// commandline.cfg is keyed by map name (like vbsp's mapbase), not by the
	// ExpandPath'ed `source`.
	char cmdLineMapName[MAX_PATH];
	V_FileBase( argv[ argc - 1 ], cmdLineMapName );
	V_strlower( cmdLineMapName );

	std::optional<ScopedCmdLine> scopedCmdLine;
#ifdef MPI
	if ( !g_bUseMPI || g_bMPIMaster )
#endif
	{
		scopedCmdLine.emplace( argc, argv, cmdLineMapName, "vvis" );
	}

	int i = ParseCommandLine( argc, argv );
	if (i != argc - 1)
	{
		PrintUsage( argc, argv );
		CmdLib_Exit( 1 );
	}

	double start = Plat_FloatTime();

#ifdef MPI
	if (!g_bUseMPI)
#endif
	{
		// Setup the logfile.
		char logFile[MAX_FILEPATH];
		V_sprintf_safe( logFile, "%s.log", source );
		SetSpewFunctionLogFile( logFile );
	}

	// Run in the background?
	if (g_bLowPriority)
	{
		SetLowPriority();
	}

	ThreadSetDefault();

	Msg ("reading %s\n", mapFile);
	LoadBSPFile (mapFile);
	if (numnodes == 0 || numfaces == 0)
		Error ("Empty map");
	ParseEntities ();

	// Check the VMF for a vis radius
	if (!g_bUseRadius)
	{
		float flRadius = DetermineVisRadius( );
		if (flRadius > 0.0f)
		{
			g_bUseRadius = true;
			g_VisRadius = flRadius * flRadius;
		}
	}

	if ( g_bUseRadius )
	{
		MarkLeavesAsRadial();
	}

	if ( inbase[0] == 0 )
	{
		V_strcpy_safe( portalfile, source );
	}
	else
	{
		V_sprintf_safe ( portalfile, "%s%s", inbase, argv[i] );
		Q_StripExtension( portalfile, portalfile );
	}
	V_strcat_safe (portalfile, ".prt");

	Msg ("reading %s\n", portalfile);
	LoadPortals (portalfile);

	// don't write out results when simply doing a trace
	if ( g_TraceClusterStart < 0 )
	{
		CalcVis ();
		CalcPAS ();

		// We need a mapping from cluster to leaves, since the PVS
		// deals with clusters for both CalcVisibleFogVolumes and
		BuildClusterTable();

		CalcVisibleFogVolumes();
		CalcDistanceFromLeavesToWater();

		visdatasize = vismap_p - dvisdata;
		Msg ("visdatasize:%i  compressed from %i\n", visdatasize, originalvismapsize*2);

		Msg ("writing %s\n", mapFile);
		WriteBSPFile (mapFile);
	}
	else
	{
		if ( g_TraceClusterStart >= portalclusters ||
			g_TraceClusterStop < 0 ||
			g_TraceClusterStop >= portalclusters )
		{
			Error("Invalid cluster trace: %d to %d, valid range is 0 to %d\n", g_TraceClusterStart, g_TraceClusterStop, portalclusters-1 );
		}
#ifdef MPI
		if ( g_bUseMPI )
		{
			Warning("Can't compile trace in MPI mode\n");
		}
#endif
		CalcVisTrace ();
		WritePortalTrace(source);
	}

	double end = Plat_FloatTime();

	char str[64];
	GetHourMinuteSecondsString( (int)( end - start ), str, sizeof( str ) );
	Msg( "%s elapsed\n", str );

	ReleasePakFileLumps();
	CmdLib_Cleanup();
	// dimhotepus: Explicitly close spew and free memory.
	SpewDeactivate();
	return 0;
}


int main (int argc, char **argv)
{
	CommandLine()->CreateCmdLine( argc, argv );
	
	InstallSpewFunction();
	RunCodeAtScopeExit(UninstallSpewFunction());

	SpewActivate( "developer", 1 );
	
	// dimhotepus: Apply en_US UTF8 locale for printf/scanf.
	//
	// Printf/sscanf functions expect en_US UTF8 localization.
	//
	// Starting in Windows 10 version 1803 (10.0.17134.0), the Universal C Runtime
	// supports using a UTF-8 code page.
	constexpr char kEnUsUtf8Locale[]{"en_US.UTF-8"};

	const s1::ScopedAppLocale scoped_app_locale{kEnUsUtf8Locale};
	if (!scoped_app_locale.IsSuccess()) {
		Warning("setlocale('%s') failed, current locale is '%s'.\n",
				kEnUsUtf8Locale, s1::ScopedAppLocale::GetCurrentLocale());
	}

	MathLib_Init( 2.2f, 2.2f, 0.0f, 1, false, false, false, false );


#ifdef MPI
	VVIS_SetupMPI( argc, argv );
#endif

	// Install an exception handler.
#ifdef MPI
	if ( g_bUseMPI && !g_bMPIMaster )
	{
		const s1::utils::common::ScopedMinidumpHandler minidump{VMPI_ExceptionFilter};
		return RunVVis( argc, argv );
	}
#endif
	[[maybe_unused]] const auto &scoped_breakpad_handler =
		s1::breakpad::ScopedBreakpadHandler::Instance();

	return RunVVis( argc, argv );
}


// When VVIS is used as a DLL (makes debugging vmpi vvis a lot easier), this is used to
// get it going.
struct CVVisDLL : ILaunchableDLL
{
	int main( int argc, char **argv ) override
	{
		return ::main( argc, argv );
	}
};

EXPOSE_SINGLE_INTERFACE( CVVisDLL, ILaunchableDLL, LAUNCHABLE_DLL_INTERFACE_VERSION );
