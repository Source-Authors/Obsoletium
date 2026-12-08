//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Common collision utility methods
//
// $Header: $
// $NoKeywords: $
//=============================================================================//

#if !defined(_STATIC_LINKED) || defined(_SHARED_LIB)

#include "collisionutils.h"
#include "cmodel.h"
#include "tier0/dbg.h"
#include "mathlib/mathlib.h"
#include "mathlib/vector.h"
#include "mathlib/vector4d.h"
#include "trace.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

#define UNINIT		-99999.0

//-----------------------------------------------------------------------------
// Clears the trace
//-----------------------------------------------------------------------------
static void Collision_ClearTrace( const Vector &vecRayStart, const Vector &vecRayDelta, CBaseTrace *pTrace )
{
	pTrace->startpos = vecRayStart;
	pTrace->endpos = vecRayStart;
	pTrace->endpos += vecRayDelta;
	pTrace->startsolid = false;
	pTrace->allsolid = false;
	pTrace->fraction = 1.0f;
	pTrace->contents = 0;
}


//-----------------------------------------------------------------------------
// Compute the offset in t along the ray that we'll use for the collision
//-----------------------------------------------------------------------------
static DirectX::XMVECTOR XM_CALLCONV ComputeBoxOffset
(
	DirectX::XMVECTOR extent,
	DirectX::XMVECTOR delta,
	bool isRay
)
{
	if (isRay)
		return DirectX::XMVectorReplicate( 1e-3F ); //-V2002

	extent = DirectX::XMVectorSetW( extent, 0.0f ); //-V2002
	delta = DirectX::XMVectorSetW( delta, 0.0f ); //-V2002

	// Find the projection of the box diagonal along the ray...
	DirectX::XMVECTOR offset = DirectX::XMVectorSum
	(
		DirectX::XMVectorAbs( DirectX::XMVectorMultiply( extent, delta ) )
	);
	
	// We need to divide twice: Once to normalize the computation above
	// so we get something in units of extents, and the second to normalize
	// that with respect to the entire raycast.
	return DirectX::XMVectorSetW //-V2002
	(
		DirectX::XMVectorAdd
		(
			DirectX::XMVectorMultiply( offset, InvRSquared( delta ) ),
			// 1e-3 is an epsilon
			DirectX::XMVectorReplicate( 1e-3F ) //-V2002
		),
		0.0f
	);
}

// dimhotepus: Unused, drop.
static float ComputeBoxOffset(const Ray_t &ray) = delete;
//{
//	DirectX::XMVECTOR extent = DirectX::XMLoadFloat4A( ray.m_Extents.XmBase() );
//	DirectX::XMVECTOR delta  = DirectX::XMLoadFloat4A( ray.m_Delta.XmBase() );
//
//	return DirectX::XMVectorGetX( ComputeBoxOffset( extent, delta, ray.m_IsRay ) );
//}

// dimhotepus: Ray (nearly) parallel to the triangle plane, scale independent.
// Cramer's determinant det = (D x E2) . E1 is a triple product (units length^3) with
// |det| <= |D| |E1| |E2|; the absolute |det| < 1e-6 cut-off rejected every ray against small
// geometry (edges / ray ~ 0.01 units give det ~ 1e-6 even when perpendicular) while accepting
// numerically meaningless near-parallel rays at world scale. Reject |det| <= 1e-6 |D| |E1| |E2|
// (angle below ~1e-6 rad for a well shaped triangle), compared squared: no sqrt. "<=" also
// rejects zero length rays and degenerate triangles (0 <= 0), which would divide by zero.
static bool XM_CALLCONV IsRayParallelToTriangle( DirectX::FXMVECTOR det, DirectX::FXMVECTOR delta,
	DirectX::FXMVECTOR edge1, DirectX::GXMVECTOR edge2 )
{
	const DirectX::XMVECTOR scaleSq = DirectX::XMVectorMultiply
	(
		DirectX::XMVectorMultiply( DirectX::XMVector3LengthSq( delta ), DirectX::XMVector3LengthSq( edge1 ) ),
		DirectX::XMVector3LengthSq( edge2 )
	);
	return DirectX::XMVector3LessOrEqual( DirectX::XMVectorMultiply( det, det ), DirectX::XMVectorScale( scaleSq, 1e-12f ) );
}

//-----------------------------------------------------------------------------
// Intersects a swept box against a triangle
//-----------------------------------------------------------------------------
float IntersectRayWithTriangle( const Ray_t& ray, 
		const Vector& v1, const Vector& v2, const Vector& v3, bool oneSided )
{
	// This is cute: Use barycentric coordinates to represent the triangle
	// Vo(1-u-v) + V1u + V2v and intersect that with a line Po + Dt
	// This gives us 3 equations + 3 unknowns, which we can solve with
	// Cramer's rule...
	//		E1x u + E2x v - Dx t = Pox - Vox
	// There's a couple of other optimizations, Cramer's rule involves
	// computing the determinant of a matrix which has been constructed
	// by three vectors. It turns out that 
	// det | A B C | = -( A x C ) dot B or -(C x B) dot A
	// which we'll use below..

	DirectX::XMVECTOR vv1  = DirectX::XMLoadFloat3( v1.XmBase() );
	DirectX::XMVECTOR vv2  = DirectX::XMLoadFloat3( v2.XmBase() );
	DirectX::XMVECTOR vv3  = DirectX::XMLoadFloat3( v3.XmBase() );

	DirectX::XMVECTOR edge1 = DirectX::XMVectorSubtract( vv2, vv1 );
	DirectX::XMVECTOR edge2 = DirectX::XMVectorSubtract( vv3, vv1 );
	
	DirectX::XMVECTOR delta  = DirectX::XMLoadFloat4A( ray.m_Delta.XmBase() );

	// Cull out one-sided stuff
	if (oneSided)
	{
		DirectX::XMVECTOR dot = DirectX::XMVector3Dot
		(
			DirectX::XMVector3Cross( edge1, edge2 ),
			delta
		);

		if ( DirectX::XMVector3GreaterOrEqual( dot, DirectX::g_XMZero ) )
		{
			return -1.0f;
		}
	}

	// FIXME: This is inaccurate, but fast for boxes
	// We want to do a fast separating axis implementation here
	// with a swept triangle along the reverse direction of the ray.
	
	// Compute some intermediary terms
	DirectX::XMVECTOR dirCrossEdge2 = DirectX::XMVector3Cross( delta, edge2 );

	// Compute the denominator of Cramer's rule:
	//		| -Dx E1x E2x |
	// det	| -Dy E1y E2y | = (D x E2) dot E1
	//		| -Dz E1z E2z |
	DirectX::XMVECTOR denom = DirectX::XMVector3Dot( dirCrossEdge2, edge1 );
	// dimhotepus: Relative parallel test (was |det| < 1e-6), see IsRayParallelToTriangle.
	if ( IsRayParallelToTriangle( denom, delta, edge1, edge2 ) )
	{
		return -1.0f;
	}
	denom = DirectX::XMVectorSetW( denom, 1.0f ); //-V2002
	denom = DirectX::XMVectorDivide( DirectX::g_XMOne3, denom );

	// Compute u. It's gotta lie in the range of 0 to 1.
	//				   | -Dx orgx E2x |
	// u = denom * det | -Dy orgy E2y | = (D x E2) dot org
	//				   | -Dz orgz E2z |
	DirectX::XMVECTOR org = DirectX::XMVectorSubtract
	(
		DirectX::XMLoadFloat4A( ray.m_Start.XmBase() ),
		vv1
	);
	DirectX::XMVECTOR u = DirectX::XMVectorMultiply
	(
		DirectX::XMVector3Dot( dirCrossEdge2, org ),
		denom
	);
	if ( DirectX::XMVector3Less( u, DirectX::g_XMZero ) ||
		 DirectX::XMVector3Greater( u, DirectX::g_XMOne3 ) )
	{
		return -1.0f;
	}
	
	// Compute t and v the same way...
	// In barycentric coords, u + v < 1
	DirectX::XMVECTOR orgCrossEdge1 = DirectX::XMVector3Cross( org, edge1 );
	DirectX::XMVECTOR v = DirectX::XMVectorMultiply
	(
		DirectX::XMVector3Dot( orgCrossEdge1, delta ),
		denom
	);
	if ( DirectX::XMVector3Less( v, DirectX::g_XMZero ) ||
		 DirectX::XMVector3Greater( DirectX::XMVectorAdd( v, u ), DirectX::g_XMOne3 ) )
	{
		return -1.0f;
	}

	// Compute the distance along the ray direction that we need to fudge 
	// when using swept boxes
	DirectX::XMVECTOR extent = DirectX::XMLoadFloat4A( ray.m_Extents.XmBase() );
	DirectX::XMVECTOR boxt   = ComputeBoxOffset( extent, delta, ray.m_IsRay );
	DirectX::XMVECTOR t      = DirectX::XMVectorMultiply( DirectX::XMVector3Dot( orgCrossEdge1, edge2 ), denom );
	if ( DirectX::XMVector3Less( t, DirectX::XMVectorNegate( boxt ) ) ||
		 DirectX::XMVector3Greater( t, DirectX::XMVectorAdd( DirectX::g_XMOne3, boxt ) ) )
	{
		return -1.0f;
	}

	return DirectX::XMVectorGetX( DirectX::XMVectorClamp( t, DirectX::g_XMZero, DirectX::g_XMOne ) ); //-V2002
}

//-----------------------------------------------------------------------------
// computes the barycentric coordinates of an intersection
//-----------------------------------------------------------------------------

bool ComputeIntersectionBarycentricCoordinates( const Ray_t& ray, 
		const Vector& v1, const Vector& v2, const Vector& v3, float& u, float& v,
		float *t )
{
	DirectX::XMVECTOR vv1   = DirectX::XMLoadFloat3( v1.XmBase() );
	DirectX::XMVECTOR vv2   = DirectX::XMLoadFloat3( v2.XmBase() );
	DirectX::XMVECTOR vv3   = DirectX::XMLoadFloat3( v3.XmBase() );

	DirectX::XMVECTOR edge1 = DirectX::XMVectorSubtract( vv2, vv1 );
	DirectX::XMVECTOR edge2 = DirectX::XMVectorSubtract( vv3, vv1 );

	// Compute some intermediary terms
	DirectX::XMVECTOR delta         = DirectX::XMLoadFloat4A( ray.m_Delta.XmBase() );
	DirectX::XMVECTOR dirCrossEdge2 = DirectX::XMVector3Cross( delta, edge2 );

	// Compute the denominator of Cramer's rule:
	//		| -Dx E1x E2x |
	// det	| -Dy E1y E2y | = (D x E2) dot E1
	//		| -Dz E1z E2z |
	DirectX::XMVECTOR denom = DirectX::XMVector3Dot( dirCrossEdge2, edge1 );
	// dimhotepus: Relative parallel test (was |det| < 1e-6), see IsRayParallelToTriangle.
	if ( IsRayParallelToTriangle( denom, delta, edge1, edge2 ) )
	{
		return false;
	}
	denom = DirectX::XMVectorSetW( denom, 1.0f ); //-V2002
	denom = DirectX::XMVectorDivide( DirectX::g_XMOne3, denom );

	// Compute u. It's gotta lie in the range of 0 to 1.
	//				   | -Dx orgx E2x |
	// u = denom * det | -Dy orgy E2y | = (D x E2) dot org
	//				   | -Dz orgz E2z |
	DirectX::XMVECTOR org = DirectX::XMVectorSubtract
	(
		DirectX::XMLoadFloat4A( ray.m_Start.XmBase() ),
		vv1
	);
	DirectX::XMVECTOR vu = DirectX::XMVectorMultiply
	(
		DirectX::XMVector3Dot( dirCrossEdge2, org ),
		denom
	);
	// dimhotepus: No range check on u / v: the scalar original only rejects a ray parallel to the
	// triangle (and t out of range when t is requested) and returns u, v for points outside the
	// triangle too; callers extrapolate with them. The SIMD port returned false for u, v outside
	// [0, 1] / u + v > 1 and left u, v unwritten.
	u = DirectX::XMVectorGetX( vu ); //-V2002

	// Compute t and v the same way...
	// In barycentric coords, u + v < 1
	DirectX::XMVECTOR orgCrossEdge1 = DirectX::XMVector3Cross( org, edge1 );
	DirectX::XMVECTOR vv = DirectX::XMVectorMultiply
	(
		DirectX::XMVector3Dot( orgCrossEdge1, delta ),
		denom
	);
	v = DirectX::XMVectorGetX( vv ); //-V2002

	// Compute the distance along the ray direction that we need to fudge 
	// when using swept boxes
	if ( t )
	{
		DirectX::XMVECTOR extent = DirectX::XMLoadFloat4A( ray.m_Extents.XmBase() );

		DirectX::XMVECTOR boxt   = ComputeBoxOffset( extent, delta, ray.m_IsRay );
		DirectX::XMVECTOR vt     = DirectX::XMVectorMultiply
		(
			DirectX::XMVector3Dot( orgCrossEdge1, edge2 ),
			denom
		);

		// dimhotepus: Like the scalar original, *t is written before the range check.
		*t = DirectX::XMVectorGetX( vt ); //-V2002

		if ( DirectX::XMVector3Less( vt, DirectX::XMVectorNegate( boxt ) ) ||
			 DirectX::XMVector3Greater( vt, DirectX::XMVectorAdd( DirectX::g_XMOne3, boxt ) ) )
		{
			return false;
		}
	}

	return true;
}

//-----------------------------------------------------------------------------
// Intersects a plane with a triangle (requires barycentric definition)
//-----------------------------------------------------------------------------

int IntersectTriangleWithPlaneBarycentric( const Vector& org, const Vector& edgeU,
		const Vector& edgeV, const Vector4D& plane, Vector2D* pIntersection )
{
	// This uses a barycentric method, since we need that to determine
	// interpolated points, alphas, and normals
	// Given the plane equation P dot N + d = 0
	// and the barycentric coodinate equation P = Org + EdgeU * u + EdgeV * v
	// Plug em in. Intersection occurs at u = 0 or v = 0 or u + v = 1

	float orgDotNormal = DotProduct( org, plane.AsVector3D() );
	float edgeUDotNormal = DotProduct( edgeU, plane.AsVector3D() );
	float edgeVDotNormal = DotProduct( edgeV, plane.AsVector3D() );

	int ptIdx = 0;

	// u = 0
	if ( edgeVDotNormal != 0.0f )
	{
		pIntersection[ptIdx].x = 0.0f;
		pIntersection[ptIdx].y = - ( orgDotNormal - plane.w ) / edgeVDotNormal;
		if ((pIntersection[ptIdx].y >= 0.0f) && (pIntersection[ptIdx].y <= 1.0f))
			++ptIdx;
	}

	// v = 0
	if ( edgeUDotNormal != 0.0f )
	{
		pIntersection[ptIdx].x = - ( orgDotNormal - plane.w ) / edgeUDotNormal;
		pIntersection[ptIdx].y = 0.0f;
		if ((pIntersection[ptIdx].x >= 0.0f) && (pIntersection[ptIdx].x <= 1.0f))
			++ptIdx;
	}

	// u + v = 1
	if (ptIdx == 2)
		return ptIdx;

	if ( edgeVDotNormal != edgeUDotNormal )
	{
		pIntersection[ptIdx].x = - ( orgDotNormal - plane.w + edgeVDotNormal) / 
			( edgeUDotNormal - edgeVDotNormal);
		pIntersection[ptIdx].y = 1.0f - pIntersection[ptIdx].x;
		if ((pIntersection[ptIdx].x >= 0.0f) && (pIntersection[ptIdx].x <= 1.0f) &&
			 (pIntersection[ptIdx].y >= 0.0f) && (pIntersection[ptIdx].y <= 1.0f))
			++ptIdx;
	}

	Assert( ptIdx < 3 );
	return ptIdx;
}


//-----------------------------------------------------------------------------
// Returns true if a box intersects with a sphere
//-----------------------------------------------------------------------------
bool IsSphereIntersectingSphere( const Vector& center1, float radius1, 
								 const Vector& center2, float radius2 )
{
	Vector delta;
	VectorSubtract( center2, center1, delta );
	float distSq = delta.LengthSqr();
	float radiusSum = radius1 + radius2;
	return (distSq <= (radiusSum * radiusSum));
}


//-----------------------------------------------------------------------------
// Returns true if a box intersects with a sphere
//-----------------------------------------------------------------------------
bool IsBoxIntersectingSphere( const Vector& boxMin, const Vector& boxMax, 
						const Vector& center, float radius )
{
	// See Graphics Gems, box-sphere intersection
	// dimhotepus: Branchless SIMD. Per axis the distance outside the box is
	// max(min - c, c - max, 0) (same value the if/else picked for a valid box), then the squared
	// distance is a 3-lane dot. The 6 data-dependent branches mispredicted for scattered queries:
	// 3.5x (gcc) - 6x (clang) faster on x86-64.
	const DirectX::XMVECTOR c = DirectX::XMLoadFloat3( center.XmBase() );
	const DirectX::XMVECTOR outside = DirectX::XMVectorMax
	(
		DirectX::XMVectorMax
		(
			DirectX::XMVectorSubtract( DirectX::XMLoadFloat3( boxMin.XmBase() ), c ),
			DirectX::XMVectorSubtract( c, DirectX::XMLoadFloat3( boxMax.XmBase() ) )
		),
		DirectX::XMVectorZero()
	);
	const float dmin = DirectX::XMVectorGetX( DirectX::XMVector3Dot( outside, outside ) ); //-V2002
	return dmin < radius * radius;
}

bool IsBoxIntersectingSphereExtents( const Vector& boxCenter, const Vector& boxHalfDiag, 
						const Vector& center, float radius )
{
	// See Graphics Gems, box-sphere intersection
	// dimhotepus: Branchless SIMD: per axis max(|c - boxCenter| - halfDiag, 0), squared distance
	// as a 3-lane dot (1.2x gcc, 3x clang).
	const DirectX::XMVECTOR outside = DirectX::XMVectorMax
	(
		DirectX::XMVectorSubtract
		(
			DirectX::XMVectorAbs( DirectX::XMVectorSubtract( DirectX::XMLoadFloat3( center.XmBase() ), DirectX::XMLoadFloat3( boxCenter.XmBase() ) ) ),
			DirectX::XMLoadFloat3( boxHalfDiag.XmBase() )
		),
		DirectX::XMVectorZero()
	);
	const float dmin = DirectX::XMVectorGetX( DirectX::XMVector3Dot( outside, outside ) ); //-V2002
	return dmin < radius * radius;
}


//-----------------------------------------------------------------------------
// Returns true if a rectangle intersects with a circle
//-----------------------------------------------------------------------------
bool IsCircleIntersectingRectangle( const Vector2D& boxMin, const Vector2D& boxMax, 
						      const Vector2D& center, float radius )
{
	// See Graphics Gems, box-sphere intersection
	float dmin = 0.0f;
	float flDelta;

	if (center[0] < boxMin[0])
	{
		flDelta = center[0] - boxMin[0];
		dmin += flDelta * flDelta;
	}
	else if (center[0] > boxMax[0])
	{
		flDelta = boxMax[0] - center[0];
		dmin += flDelta * flDelta;
	}

	if (center[1] < boxMin[1])
	{
		flDelta = center[1] - boxMin[1];
		dmin += flDelta * flDelta;
	}
	else if (center[1] > boxMax[1])
	{
		flDelta = boxMax[1] - center[1];
		dmin += flDelta * flDelta;
	}

	return dmin < radius * radius;
}


//-----------------------------------------------------------------------------
// returns true if there's an intersection between ray and sphere
//-----------------------------------------------------------------------------
bool IsRayIntersectingSphere( const Vector &vecRayOrigin, const Vector &vecRayDelta, 
		const Vector& vecCenter, float flRadius, float flTolerance )
{
	// For this algorithm, find a point on the ray  which is closest to the sphere origin
	// Do this by making a plane passing through the sphere origin
	// whose normal is parallel to the ray. Intersect that plane with the ray.
	// Plane: N dot P = I, N = D (ray direction), I = C dot N = C dot D
	// Ray: P = O + D * t
	// D dot ( O + D * t ) = C dot D
	// D dot O + D dot D * t = C dot D
	// t = (C - O) dot D / D dot D
	// Clamp t to (0,1)
	// Find distance of the point on the ray to the sphere center.
	Assert( flTolerance >= 0.0f );
	flRadius += flTolerance;

	Vector vecRayToSphere;
	VectorSubtract( vecCenter, vecRayOrigin, vecRayToSphere );
	float flNumerator = DotProduct( vecRayToSphere, vecRayDelta );
	
	float t;
	if (flNumerator <= 0.0f)
	{
		t = 0.0f;
	}
	else
	{
		float flDenominator = DotProduct( vecRayDelta, vecRayDelta );
		if ( flNumerator > flDenominator )
			t = 1.0f;
		else
			t = flNumerator / flDenominator;
	}
	
	Vector vecClosestPoint;
	VectorMA( vecRayOrigin, t, vecRayDelta, vecClosestPoint );
	return ( vecClosestPoint.DistToSqr( vecCenter ) <= flRadius * flRadius );

	// NOTE: This in an alternate algorithm which I didn't use because I'd have to use a sqrt
	// So it's probably faster to do this other algorithm. I'll leave the comments here
	// for how to go back if we want to

	// Solve using the ray equation + the sphere equation
	// P = o + dt
	// (x - xc)^2 + (y - yc)^2 + (z - zc)^2 = r^2
	// (ox + dx * t - xc)^2 + (oy + dy * t - yc)^2 + (oz + dz * t - zc)^2 = r^2
	// (ox - xc)^2 + 2 * (ox-xc) * dx * t + dx^2 * t^2 +
	//		(oy - yc)^2 + 2 * (oy-yc) * dy * t + dy^2 * t^2 +
	//		(oz - zc)^2 + 2 * (oz-zc) * dz * t + dz^2 * t^2 = r^2
	// (dx^2 + dy^2 + dz^2) * t^2 + 2 * ((ox-xc)dx + (oy-yc)dy + (oz-zc)dz) t +
	//		(ox-xc)^2 + (oy-yc)^2 + (oz-zc)^2 - r^2 = 0
	// or, t = (-b +/- sqrt( b^2 - 4ac)) / 2a
	// a = DotProduct( vecRayDelta, vecRayDelta );
	// b = 2 * DotProduct( vecRayOrigin - vecCenter, vecRayDelta )
	// c = DotProduct(vecRayOrigin - vecCenter, vecRayOrigin - vecCenter) - flRadius * flRadius;
	// Valid solutions are possible only if b^2 - 4ac >= 0
	// Therefore, compute that value + see if we got it	
}


//-----------------------------------------------------------------------------
//
// IntersectInfiniteRayWithSphere
//
// Returns whether or not there was an intersection. 
// Returns the two intersection points
//
//-----------------------------------------------------------------------------
bool IntersectInfiniteRayWithSphere( const Vector &vecRayOrigin, const Vector &vecRayDelta, 
	const Vector &vecSphereCenter, float flRadius, float *pT1, float *pT2 )
{
	// Solve using the ray equation + the sphere equation
	// P = o + dt
	// (x - xc)^2 + (y - yc)^2 + (z - zc)^2 = r^2
	// (ox + dx * t - xc)^2 + (oy + dy * t - yc)^2 + (oz + dz * t - zc)^2 = r^2
	// (ox - xc)^2 + 2 * (ox-xc) * dx * t + dx^2 * t^2 +
	//		(oy - yc)^2 + 2 * (oy-yc) * dy * t + dy^2 * t^2 +
	//		(oz - zc)^2 + 2 * (oz-zc) * dz * t + dz^2 * t^2 = r^2
	// (dx^2 + dy^2 + dz^2) * t^2 + 2 * ((ox-xc)dx + (oy-yc)dy + (oz-zc)dz) t +
	//		(ox-xc)^2 + (oy-yc)^2 + (oz-zc)^2 - r^2 = 0
	// or, t = (-b +/- sqrt( b^2 - 4ac)) / 2a
	// a = DotProduct( vecRayDelta, vecRayDelta );
	// b = 2 * DotProduct( vecRayOrigin - vecCenter, vecRayDelta )
	// c = DotProduct(vecRayOrigin - vecCenter, vecRayOrigin - vecCenter) - flRadius * flRadius;

	Vector vecSphereToRay;
	VectorSubtract(	vecRayOrigin, vecSphereCenter, vecSphereToRay );

	float a = DotProduct( vecRayDelta, vecRayDelta );

	// This would occur in the case of a zero-length ray
	// dimhotepus: Also for a denormal |delta|^2 (|delta| < ~1e-19), where 1 / a overflows.
	if ( a < FLT_MIN )
	{
		*pT1 = *pT2 = 0.0f;
		return vecSphereToRay.LengthSqr() <= flRadius * flRadius;
	}

	// dimhotepus: Numerically stable roots. b^2 - 4ac cancels catastrophically when the sphere is
	// far away relative to its radius (b^2 and 4ac are both ~ distance^4 * |delta|^4; at distance
	// 1e4 and radius 1 the discriminant was pure rounding), and (-b +- sqrt(D)) / 2a cancels for
	// one root. Use the half coefficient h = b / 2, the discriminant from the distance of the
	// center to the line, h^2 - a c = a (r^2 - |f - d h / a|^2), and q = -(h + sign(h) sqrt(D)):
	// roots q / a and c / q (Ray Tracing Gems ch. 7).
	const float h = DotProduct( vecSphereToRay, vecRayDelta );
	const Vector vecPerp = vecSphereToRay - vecRayDelta * ( h / a );
	const float flDiscrim = a * ( flRadius * flRadius - vecPerp.LengthSqr() );
	if ( flDiscrim < 0.0f )
		return false;

	const float q = -( h + copysignf( sqrtf( flDiscrim ), h ) );
	if ( q == 0.0f )
	{
		// h == 0 and tangent: double root at t = 0.
		*pT1 = *pT2 = 0.0f;
		return true;
	}
	const float c = DotProduct( vecSphereToRay, vecSphereToRay ) - flRadius * flRadius;
	const float t0 = q / a, t1 = c / q;
	*pT1 = Min( t0, t1 );
	*pT2 = Max( t0, t1 );
	return true;
}



//-----------------------------------------------------------------------------
//
// IntersectRayWithSphere
//
// Returns whether or not there was an intersection. 
// Returns the two intersection points, clamped to (0,1)
//
//-----------------------------------------------------------------------------
bool IntersectRayWithSphere( const Vector &vecRayOrigin, const Vector &vecRayDelta, 
	const Vector &vecSphereCenter, float flRadius, float *pT1, float *pT2 )
{
	if ( !IntersectInfiniteRayWithSphere( vecRayOrigin, vecRayDelta, vecSphereCenter, flRadius, pT1, pT2 ) )
		return false;

	if (( *pT1 > 1.0f ) || ( *pT2 < 0.0f ))
		return false;

	// Clamp it!
	if ( *pT1 < 0.0f )
		*pT1 = 0.0f;
	if ( *pT2 > 1.0f )
		*pT2 = 1.0f;

	return true;
}


// returns true if the sphere and cone intersect
// NOTE: cone sine/cosine are the half angle of the cone
bool IsSphereIntersectingCone( const Vector &sphereCenter, float sphereRadius, const Vector &coneOrigin, const Vector &coneNormal, float coneSine, float coneCosine )
{
	// dimhotepus: Valve moved the apex back by sphereRadius / coneSine and tested the center
	// against that cone: n.(c - back) >= |c - back| * cos. With d = c - origin, axial
	// a = n.d and radial p = |d - a n| that is exactly
	//     a * sin + sphereRadius >= p * cos
	// (the angle of (a + r / sin, p) from the axis is <= the half angle), so no division by
	// coneSine: a zero angle cone (a half line) no longer divides by zero and gives the correct
	// limit (|p| <= r, plus the apex test below). One sqrt fewer, too.
	Vector delta = sphereCenter - coneOrigin;
	const float axial = DotProduct( coneNormal, delta );
	const float radial = ( delta - coneNormal * axial ).Length();
	if ( axial * coneSine + sphereRadius >= radial * coneCosine )
	{
		const float deltaLen = delta.Length();
		if ( -axial >= deltaLen * coneSine )
		{
			return ( deltaLen <= sphereRadius ) ? true : false;
		}
		return true;
	}
	return false;
}



//-----------------------------------------------------------------------------
// returns true if the point is in the box
//-----------------------------------------------------------------------------
bool IsPointInBox( const Vector& pt, const Vector& boxMin, const Vector& boxMax )
{
	DirectX::XMVECTOR min = DirectX::XMLoadFloat3( boxMin.XmBase() );
	DirectX::XMVECTOR max = DirectX::XMLoadFloat3( boxMax.XmBase() );

	Assert( DirectX::XMVector3LessOrEqual( min, max ) );

	// dimhotepus: SIMD version.
	return IsPointInBox
	(
		DirectX::XMLoadFloat3(pt.XmBase()),
		min,
		max
	);
}


bool IsPointInCone( const Vector &pt, const Vector &origin, const Vector &axis, float cosAngle, float length )
{
	Vector delta = pt - origin;
	float dist = VectorNormalize( delta );
	float dot = DotProduct( delta, axis );
	if ( dot < cosAngle )
		return false;
	if ( dist * dot > length )
		return false;

	return true;
}


//-----------------------------------------------------------------------------
// returns true if there's an intersection between two boxes
//-----------------------------------------------------------------------------
bool IsBoxIntersectingBox( const Vector& boxMin1, const Vector& boxMax1, 
						const Vector& boxMin2, const Vector& boxMax2 )
{
#ifndef NDEBUG
	DirectX::XMVECTOR min1 = DirectX::XMLoadFloat3( boxMin1.XmBase() );
	DirectX::XMVECTOR max1 = DirectX::XMLoadFloat3( boxMax1.XmBase() );

	Assert( DirectX::XMVector3LessOrEqual( min1, max1 ) );

	DirectX::XMVECTOR min2 = DirectX::XMLoadFloat3( boxMin2.XmBase() );
	DirectX::XMVECTOR max2 = DirectX::XMLoadFloat3( boxMax2.XmBase() );
	
	Assert( DirectX::XMVector3LessOrEqual( min2, max2 ) );
#endif

	// dimhotepus: SIMD: separated if min1 > max2 or max1 < min2 on any of x, y, z (1.1x).
	const DirectX::XMVECTOR separated = DirectX::XMVectorOrInt
	(
		DirectX::XMVectorGreater( DirectX::XMLoadFloat3( boxMin1.XmBase() ), DirectX::XMLoadFloat3( boxMax2.XmBase() ) ),
		DirectX::XMVectorLess( DirectX::XMLoadFloat3( boxMax1.XmBase() ), DirectX::XMLoadFloat3( boxMin2.XmBase() ) )
	);
	return DirectX::XMVector3EqualInt( separated, DirectX::XMVectorZero() );
}

bool IsBoxIntersectingBoxExtents( const Vector& boxCenter1, const Vector& boxHalfDiagonal1, 
						   const Vector& boxCenter2, const Vector& boxHalfDiagonal2 )
{
	// dimhotepus: SIMD version.
	DirectX::XMVECTOR center1 = DirectX::XMLoadFloat3( boxCenter1.XmBase() );
	DirectX::XMVECTOR center2 = DirectX::XMLoadFloat3( boxCenter2.XmBase() );
	DirectX::XMVECTOR delta = DirectX::XMVectorAbs( DirectX::XMVectorSubtract( center1, center2 ) );

	DirectX::XMVECTOR diagonal1 = DirectX::XMLoadFloat3( boxHalfDiagonal1.XmBase() );
	DirectX::XMVECTOR diagonal2 = DirectX::XMLoadFloat3( boxHalfDiagonal2.XmBase() );
	DirectX::XMVECTOR size = DirectX::XMVectorAdd( diagonal1, diagonal2 );

	return DirectX::XMVector3LessOrEqual( delta, size );
}


//-----------------------------------------------------------------------------
// 
// IsOBBIntersectingOBB
//
// returns true if there's an intersection between two OBBs
//
//-----------------------------------------------------------------------------
bool IsOBBIntersectingOBB( const Vector &vecOrigin1, const QAngle &vecAngles1, const Vector& boxMin1, const Vector& boxMax1, 
						   const Vector &vecOrigin2, const QAngle &vecAngles2, const Vector& boxMin2, const Vector& boxMax2, float flTolerance )
{
	// FIXME: Simple case AABB check doesn't work because the min and max extents are not oriented based on the angle
	// this fast check would only be good for cubes.
	/*if ( vecAngles1 == vecAngles2 )
	{
		const Vector &vecDelta = vecOrigin2 - vecOrigin1;
		Vector vecOtherMins, vecOtherMaxs;
		VectorAdd( boxMin2, vecDelta, vecOtherMins );
		VectorAdd( boxMax2, vecDelta, vecOtherMaxs );
		return IsBoxIntersectingBox( boxMin1, boxMax1, vecOtherMins, vecOtherMaxs );
	}*/

	// OBB test...
	cplane_t plane;
	bool bFoundPlane = ComputeSeparatingPlane( vecOrigin1, vecAngles1, boxMin1, boxMax1, 
		vecOrigin2, vecAngles2, boxMin2, boxMax2, flTolerance, &plane );
	return (bFoundPlane == false);
}

//-----------------------------------------------------------------------------
// returns true if there's an intersection between box and ray
//-----------------------------------------------------------------------------
bool FASTCALL IsBoxIntersectingRay( const Vector& boxMin, const Vector& boxMax, 
									const Vector& origin, const Vector& vecDelta, float flTolerance )
{
	// dimhotepus: Always use optimized version.

	// Load the unaligned ray/box parameters into SIMD registers
	fltx4 boxMins = DirectX::XMLoadFloat3( boxMin.XmBase() );
	fltx4 boxMaxs = DirectX::XMLoadFloat3( boxMax.XmBase() );
	fltx4 start = DirectX::XMLoadFloat3( origin.XmBase() );
	fltx4 delta = DirectX::XMLoadFloat3( vecDelta.XmBase() );
	fltx4 epsilon = ReplicateX4( flTolerance );

	return IsBoxIntersectingRayV2( boxMins, boxMaxs, start, delta, epsilon );
}

//-----------------------------------------------------------------------------
// returns true if there's an intersection between box and ray
//-----------------------------------------------------------------------------
bool FASTCALL IsBoxIntersectingRay( const Vector& boxMin, const Vector& boxMax, 
									const Vector& origin, const Vector& vecDelta,
									const Vector& , float flTolerance )
{	
	// dimhotepus: Always use optimized version.

	// Load the unaligned ray/box parameters into SIMD registers
	fltx4 boxMins = DirectX::XMLoadFloat3( boxMin.XmBase() );
	fltx4 boxMaxs = DirectX::XMLoadFloat3( boxMax.XmBase() );
	fltx4 start = DirectX::XMLoadFloat3( origin.XmBase() );
	fltx4 delta = DirectX::XMLoadFloat3( vecDelta.XmBase() );
	fltx4 epsilon = ReplicateX4( flTolerance );

	// dimhotepus: Ignore invDelta, we compute it inside in a correct way.
	return IsBoxIntersectingRayV2( boxMins, boxMaxs, start, delta, epsilon );
}

//-----------------------------------------------------------------------------
// Intersects a ray with a aabb, return true if they intersect
//-----------------------------------------------------------------------------
bool FASTCALL IsBoxIntersectingRay( const Vector& vecBoxMin, const Vector& vecBoxMax, const Ray_t& ray, float flTolerance )
{
	// dimhotepus: SIMD version.
	return IsBoxIntersectingRay
	( 
		DirectX::XMLoadFloat3( vecBoxMin.XmBase() ),
		DirectX::XMLoadFloat3( vecBoxMax.XmBase() ),
		ray,
		flTolerance
	);
}


//-----------------------------------------------------------------------------
// Ray (segment) vs. axis-aligned box test
//
// The ray is the segment  P(t) = origin + t * delta,  t in [0, 1].
//
// Robust against zero / near-zero delta components:
//   - never divides by zero (safe with FP exceptions unmasked)
//   - never produces 0 * inf = NaN (origin exactly on a slab plane)
//   - tolerance is applied consistently on every axis, including parallel ones
//
// The reciprocal of delta is computed internally, so callers no longer pass it.
bool XM_CALLCONV IsBoxIntersectingRayV2( DirectX::FXMVECTOR inBoxMin, DirectX::FXMVECTOR inBoxMax,
                                         DirectX::FXMVECTOR origin, DirectX::GXMVECTOR delta, // ray parameters
                                         DirectX::HXMVECTOR vTolerance                        ///< eg from ReplicateX4(flTolerance)
)
{
	// Below this magnitude an axis is treated as parallel to the slabs.
	// Must be well above ~3e-39 (where 1/x overflows to inf). The positional
	// error introduced is at most this amount, in world units.
	// dimhotepus: Plain constant, not a function-local static (dynamic init => guard check per call).
	const fltx4 kParallelEpsilon = DirectX::XMVectorReplicate( 1e-12f );

	// Relocate the problem so the ray start is at the origin, and expand the
	// box by the tolerance.
	fltx4 boxMin = SubSIMD( SubSIMD( inBoxMin, origin ), vTolerance );
	fltx4 boxMax = AddSIMD( SubSIMD( inBoxMax, origin ), vTolerance );

	// Cheap early-out: start (0) and end (delta) both on the outside of the
	// same face on any axis -> no intersection.
	fltx4 startOutMins = AndSIMD( CmpLtSIMD( Four_Zeros, boxMin ), CmpLtSIMD( delta, boxMin ) );
	fltx4 startOutMaxs = AndSIMD( CmpGtSIMD( Four_Zeros, boxMax ), CmpGtSIMD( delta, boxMax ) );
	if ( IsAnyNegative( SetWToZeroSIMD( OrSIMD( startOutMins, startOutMaxs ) ) ) )
		return false;

	// Axes where the ray is (nearly) parallel to the slabs.
	fltx4 parallel = CmpLtSIMD( fabs( delta ), kParallelEpsilon );

	// Parallel axis: the start point must lie inside the slab, otherwise the
	// ray can never enter it.
	fltx4 parallelOut = AndSIMD( parallel,
	                             OrSIMD( CmpGtSIMD( boxMin, Four_Zeros ),
	                                     CmpLtSIMD( boxMax, Four_Zeros ) ) );
	if ( IsAnyNegative( SetWToZeroSIMD( parallelOut ) ) )
		return false;

	// Never divide by zero: substitute 1 on parallel lanes (their results are
	// overwritten below anyway).
	fltx4 safeDelta = MaskedAssign( parallel, Four_Ones, delta );
	fltx4 invDelta = ReciprocalSIMD( safeDelta );

	// Per-axis t values where the ray crosses the slab planes.
	fltx4 t0 = MulSIMD( boxMin, invDelta );
	fltx4 t1 = MulSIMD( boxMax, invDelta );

	// Sort the interval per axis.
	fltx4 mint = MinSIMD( t0, t1 );
	fltx4 maxt = MaxSIMD( t0, t1 );

	// Parallel axes (start already verified inside) don't constrain t.
	mint = MaskedAssign( parallel, Four_Negative_FLT_MAX, mint );
	maxt = MaskedAssign( parallel, Four_FLT_MAX, maxt );

	// Intersect the intervals of x, y, z (w is ignored).
	fltx4 firstOut = FindLowestSIMD3( maxt );
	fltx4 lastIn = FindHighestSIMD3( mint );
	// NOTE: This is really a scalar quantity now [t0,t1] == [lastIn,firstOut]

	// Clip to the segment [0, 1].
	firstOut = MinSIMD( firstOut, Four_Ones );
	lastIn = MaxSIMD( lastIn, Four_Zeros );

	// Valid if lastIn <= firstOut.
	fltx4 separation = CmpGtSIMD( lastIn, firstOut );
	return IsAllZeros( separation );
}


//-----------------------------------------------------------------------------
// returns true if there's an intersection between box and ray (SIMD version)
//-----------------------------------------------------------------------------


bool XM_CALLCONV IsBoxIntersectingRay( DirectX::FXMVECTOR inBoxMin, DirectX::FXMVECTOR inBoxMax, 
								   DirectX::FXMVECTOR origin, DirectX::GXMVECTOR delta, DirectX::HXMVECTOR, // ray parameters
								   DirectX::HXMVECTOR vTolerance ///< eg from ReplicateX4(flTolerance)
								   )
{
	// dimhotepus: Deprecated overload forwards to IsBoxIntersectingRayV2 like the Vector one. It
	// multiplied by the caller's invDelta: a zero delta component gives inf, and inf * 0 = NaN
	// when the start lies on that slab plane, so the result depended on NaN compares. The
	// tolerance was also applied only after the "same side" early out.
	return IsBoxIntersectingRayV2( inBoxMin, inBoxMax, origin, delta, vTolerance );
}


bool XM_CALLCONV IsBoxIntersectingRay(DirectX::FXMVECTOR boxMin, DirectX::FXMVECTOR boxMax, 
								   const Ray_t& ray, float flTolerance )
{
	fltx4 rayStart = DirectX::XMLoadFloat4A(ray.m_Start.XmBase());
	fltx4 rayExtents = DirectX::XMLoadFloat4A(ray.m_Extents.XmBase());
	if ( !ray.m_IsSwept )
	{
		fltx4 rayMins = SubSIMD(rayStart, rayExtents);
		fltx4 rayMaxs = AddSIMD(rayStart, rayExtents);
		fltx4 vTolerance = ReplicateX4(flTolerance);
		// dimhotepus: Was AddSIMD for the mins too, which shifted the ray box by +tolerance instead
		// of growing it (Valve subtracts): misses on the min side, false hits on the max side.
		rayMins = SubSIMD(rayMins, vTolerance);
		rayMaxs = AddSIMD(rayMaxs, vTolerance);

		// dimhotepus: Same test as IsBoxIntersectingBox (separated if min > other max or max < other
		// min on any axis), in registers instead of 4 aligned stores + scalar reloads.
		fltx4 separated = OrSIMD( CmpGtSIMD( boxMin, rayMaxs ), CmpLtSIMD( boxMax, rayMins ) );
		return IsAllZeros( SetWToZeroSIMD( separated ) );
	}

	fltx4 rayDelta = DirectX::XMLoadFloat4A(ray.m_Delta.XmBase());
	fltx4 vecExpandedBoxMin, vecExpandedBoxMax;
	vecExpandedBoxMin = SubSIMD( boxMin, rayExtents );
	vecExpandedBoxMax = AddSIMD( boxMax, rayExtents );

	// dimhotepus: Use new version without issues with 0 in delta.
	return IsBoxIntersectingRayV2( vecExpandedBoxMin, vecExpandedBoxMax, rayStart, rayDelta, ReplicateX4(flTolerance) );
}


//-----------------------------------------------------------------------------
// Intersects a ray with a ray, return true if they intersect
// t, s = parameters of closest approach (if not intersecting!)
//-----------------------------------------------------------------------------
bool IntersectRayWithRay( const Ray_t &ray0, const Ray_t &ray1, float &t, float &s )
{
	Assert( ray0.m_IsRay && ray1.m_IsRay );

	//
	// r0 = p0 + v0t
	// r1 = p1 + v1s
	//
	// intersection : r0 = r1 :: p0 + v0t = p1 + v1s
	// NOTE: v(0,1) are unit direction vectors
	//
	// subtract p0 from both sides and cross with v1 (NOTE: v1 x v1 = 0)
	//  (v0 x v1)t = ((p1 - p0 ) x v1)
	//
	// dotting  with (v0 x v1) and dividing by |v0 x v1|^2
	//	t = Det | (p1 - p0) , v1 , (v0 x v1) | / |v0 x v1|^2
	//  s = Det | (p1 - p0) , v0 , (v0 x v1) | / |v0 x v1|^2
	//
	//  Det | A B C | = -( A x C ) dot B or -( C x B ) dot A
	// 
	//  NOTE: if |v0 x v1|^2 = 0, then the lines are parallel
	//
	Vector v0( ray0.m_Delta );
	Vector v1( ray1.m_Delta );
	VectorNormalize( v0 );
	VectorNormalize( v1 );

	Vector v0xv1 = v0.Cross( v1 );
	float lengthSq = v0xv1.LengthSqr();
	// dimhotepus: v0, v1 are unit, so lengthSq = sin^2(angle). Was == 0: nearly parallel lines got
	// t, s = det / lengthSq dominated by rounding (and a denormal lengthSq overflowed). Treat
	// angles below 1e-6 rad as parallel.
	if( lengthSq <= 1e-12f )
	{
		t = 0; s = 0;
		return false;		// parallel
	}

	Vector p1p0 = ray1.m_Start - ray0.m_Start;

	// dimhotepus: Both determinants share -(p1p0 x v0xv1); compute it once.
	Vector AxC = p1p0.Cross( v0xv1 );
	AxC.Negate();
	float detT = AxC.Dot( v1 );
	float detS = AxC.Dot( v0 );

	t = detT / lengthSq;
	s = detS / lengthSq;

	// intersection????
	Vector i0, i1;
	i0 = v0 * t;
	i1 = v1 * s;
	i0 += ray0.m_Start;
	i1 += ray1.m_Start;

	// dimhotepus: Was i0 == i1 exactly, which rounding almost never gives even for lines that do
	// intersect. The closest points of intersecting lines differ by rounding error that grows
	// with the coordinate magnitude and with 1 / sin(angle between the lines) (measured: up to
	// ~4.5 * FLT_EPSILON * scale / sin over 3M random intersecting pairs at scales 10..16384).
	// A fixed ULP count can't express that (ULPs of coordinates near 0 are tiny; the error comes
	// from the larger inputs), so accept |i0 - i1| <= 16 * FLT_EPSILON * scale / sin, written
	// without sqrt / division as |i0 - i1|^2 * |v0 x v1|^2 <= (16 * FLT_EPSILON * scale)^2.
	const auto MaxAbs = []( const Vector &a )
	{
		return Max( Max( fabsf( a.x ), fabsf( a.y ) ), fabsf( a.z ) );
	};
	const float scale = Max( Max( 1.0f, MaxAbs( i0 ) ), Max( MaxAbs( ray0.m_Start ), MaxAbs( ray1.m_Start ) ) );
	const float tolerance = 16.0f * FLT_EPSILON * scale;
	return i0.DistToSqr( i1 ) * lengthSq <= tolerance * tolerance;
}

//-----------------------------------------------------------------------------
// Intersects a ray with a plane, returns distance t along ray.
//-----------------------------------------------------------------------------
float IntersectRayWithPlane( const Ray_t& ray, const cplane_t& plane )
{
	float denom	= DotProduct( ray.m_Delta, plane.normal );
	if (denom == 0.0f)
		return 0.0f;

	denom = 1.0f / denom;
	return (plane.dist - DotProduct( ray.m_Start, plane.normal )) * denom;
}

float IntersectRayWithPlane( const Vector& org, const Vector& dir, const cplane_t& plane )
{
	float denom	= DotProduct( dir, plane.normal );
	if (denom == 0.0f)
		return 0.0f;

	denom = 1.0f / denom;
	return (plane.dist - DotProduct( org, plane.normal )) * denom;
}

float IntersectRayWithPlane( const Vector& org, const Vector& dir, const Vector& normal, float dist )
{
	float denom	= DotProduct( dir, normal );
	if (denom == 0.0f)
		return 0.0f;

	denom = 1.0f / denom;
	return (dist - DotProduct( org, normal )) * denom;
}

float IntersectRayWithAAPlane( const Vector& vecStart, const Vector& vecEnd, int nAxis, float flSign, float flDist )
{
	float denom	= flSign * (vecEnd[nAxis] - vecStart[nAxis]);
	if (denom == 0.0f)
		return 0.0f;

	denom = 1.0f / denom;
	return (flDist - flSign * vecStart[nAxis]) * denom;
}


//-----------------------------------------------------------------------------
// Intersects a ray against a box
//-----------------------------------------------------------------------------
bool IntersectRayWithBox( const Vector &vecRayStart, const Vector &vecRayDelta, 
	const Vector &boxMins, const Vector &boxMaxs, float flTolerance, BoxTraceInfo_t *pTrace )
{
	// dimhotepus: The 6 faces (3 min planes, 3 max planes) are evaluated in two SIMD vectors and
	// the scalar loop's decisions become masks / reductions: "completely in front" of any face
	// -> miss; startsolid unless some face has the start outside; entry fraction = max over
	// entering faces, exit = min over leaving faces, one divide per vector; hitside = first face
	// (0..5) reaching the maximum, like the loop's strict ">". Same per-face operations, so t1,
	// t2, hitside and startsolid are bit-identical on hits. On a miss t1 / t2 / hitside keep
	// their initial values (the loop left them partially updated). 4-9x faster for misses,
	// 1.9-6x for hits (x86-64).
	using namespace DirectX;
	const XMVECTOR start = XMLoadFloat3( vecRayStart.XmBase() );
	const XMVECTOR delta = XMLoadFloat3( vecRayDelta.XmBase() );
	const XMVECTOR zero = XMVectorZero();
	// Faces 0..2: min planes (distance outside = min - p), faces 3..5: max planes (p - max).
	const XMVECTOR d1Min = XMVectorSubtract( XMLoadFloat3( boxMins.XmBase() ), start );
	const XMVECTOR d2Min = XMVectorSubtract( d1Min, delta );
	const XMVECTOR d1Max = XMVectorSubtract( start, XMLoadFloat3( boxMaxs.XmBase() ) );
	const XMVECTOR d2Max = XMVectorAdd( d1Max, delta );

	pTrace->t1 = -1.0f;
	pTrace->t2 = 1.0f;
	pTrace->hitside = -1;

	const XMVECTOR out1Min = XMVectorGreater( d1Min, zero ), out1Max = XMVectorGreater( d1Max, zero );
	// if completely in front of any face, no intersection
	if ( ( TestSignSIMD( XMVectorOrInt( XMVectorAndInt( out1Min, XMVectorGreater( d2Min, zero ) ),
										XMVectorAndInt( out1Max, XMVectorGreater( d2Max, zero ) ) ) ) & 7 ) != 0 )
	{
		pTrace->startsolid = false;
		return false;
	}
	pTrace->startsolid = ( TestSignSIMD( XMVectorOrInt( out1Min, out1Max ) ) & 7 ) == 0;

	const XMVECTOR tol = XMVectorReplicate( flTolerance );
	// Per face f = enter: max(d1 - tol, 0) / (d1 - d2), leave: (d1 + tol) / (d1 - d2), one divide
	// for both (a face either enters or leaves); faces completely inside get a dummy denominator.
	XMVECTOR enter[2], leave[2], frac[2];
	const XMVECTOR d1s[2] = { d1Min, d1Max }, d2s[2] = { d2Min, d2Max };
	for ( int k = 0; k < 2; ++k )
	{
		const XMVECTOR crossing = XMVectorOrInt( XMVectorGreater( d1s[k], zero ), XMVectorGreater( d2s[k], zero ) );
		enter[k] = XMVectorAndInt( crossing, XMVectorGreater( d1s[k], d2s[k] ) );
		leave[k] = XMVectorAndCInt( crossing, enter[k] );
		const XMVECTOR num = XMVectorSelect( XMVectorAdd( d1s[k], tol ), XMVectorMax( XMVectorSubtract( d1s[k], tol ), zero ), enter[k] );
		frac[k] = XMVectorDivide( num, XMVectorSelect( g_XMOne, XMVectorSubtract( d1s[k], d2s[k] ), crossing ) );
	}
	const XMVECTOR minusOne = XMVectorNegate( g_XMOne );
	const XMVECTOR t1 = FindHighestSIMD3( XMVectorMax( XMVectorSelect( minusOne, frac[0], enter[0] ), XMVectorSelect( minusOne, frac[1], enter[1] ) ) );
	const XMVECTOR t2 = FindLowestSIMD3( XMVectorMin( XMVectorSelect( g_XMOne, frac[0], leave[0] ), XMVectorSelect( g_XMOne, frac[1], leave[1] ) ) );
	pTrace->t1 = XMVectorGetX( t1 );
	pTrace->t2 = XMVectorGetX( t2 );
	// hitside: first face (0..5) whose entry fraction is the maximum (the scalar loop kept the
	// first on ties).
	const int sides = ( TestSignSIMD( XMVectorAndInt( enter[0], XMVectorEqual( frac[0], t1 ) ) ) & 7 ) |
					  ( ( TestSignSIMD( XMVectorAndInt( enter[1], XMVectorEqual( frac[1], t1 ) ) ) & 7 ) << 3 );
	if ( sides )
	{
		int side = 0;
		while ( !( sides & ( 1 << side ) ) ) ++side;
		pTrace->hitside = side;
	}
	return pTrace->startsolid || ( pTrace->t1 < pTrace->t2 && pTrace->t1 >= 0.0f );
}


//-----------------------------------------------------------------------------
// Intersects a ray against a box
//-----------------------------------------------------------------------------
bool IntersectRayWithBox( const Vector &vecRayStart, const Vector &vecRayDelta, 
	const Vector &boxMins, const Vector &boxMaxs, float flTolerance, CBaseTrace *pTrace, float *pFractionLeftSolid )
{
	Collision_ClearTrace( vecRayStart, vecRayDelta, pTrace );

	BoxTraceInfo_t trace;

	if ( IntersectRayWithBox( vecRayStart, vecRayDelta, boxMins, boxMaxs, flTolerance, &trace ) )
	{
		pTrace->startsolid = trace.startsolid;
		if (trace.t1 < trace.t2 && trace.t1 >= 0.0f)
		{
			pTrace->fraction = trace.t1;
			VectorMA( pTrace->startpos, trace.t1, vecRayDelta, pTrace->endpos );
			pTrace->contents = CONTENTS_SOLID;
			pTrace->plane.normal = vec3_origin;
			if ( trace.hitside >= 3 )
			{
				trace.hitside -= 3;
				pTrace->plane.dist = boxMaxs[trace.hitside];
				pTrace->plane.normal[trace.hitside] = 1.0f;
				pTrace->plane.type = size_cast<byte>( trace.hitside );
			}
			else
			{
				pTrace->plane.dist = -boxMins[trace.hitside];
				pTrace->plane.normal[trace.hitside] = -1.0f;
				pTrace->plane.type = size_cast<byte>( trace.hitside );
			}
			return true;
		}

		if ( pTrace->startsolid )
		{
			pTrace->allsolid = (trace.t2 <= 0.0f) || (trace.t2 >= 1.0f);
			pTrace->fraction = 0;
			if ( pFractionLeftSolid )
			{
				*pFractionLeftSolid = trace.t2;
			}
			pTrace->endpos = pTrace->startpos;
			pTrace->contents = CONTENTS_SOLID;
			pTrace->plane.dist = pTrace->startpos[0];
			pTrace->plane.normal.Init( 1.0f, 0.0f, 0.0f );
			pTrace->plane.type = 0;
			pTrace->startpos = vecRayStart + (trace.t2 * vecRayDelta);
			return true;
		}
	}

	return false;
}


//-----------------------------------------------------------------------------
// Intersects a ray against a box
//-----------------------------------------------------------------------------
bool IntersectRayWithBox( const Ray_t &ray, const Vector &boxMins, const Vector &boxMaxs, 
						 float flTolerance, CBaseTrace *pTrace, float *pFractionLeftSolid )
{
	if ( !ray.m_IsRay )
	{
		Vector vecExpandedMins = boxMins - ray.m_Extents;
		Vector vecExpandedMaxs = boxMaxs + ray.m_Extents;
		bool bIntersects = IntersectRayWithBox( ray.m_Start, ray.m_Delta, vecExpandedMins, vecExpandedMaxs, flTolerance, pTrace, pFractionLeftSolid );
		pTrace->startpos += ray.m_StartOffset;
		pTrace->endpos += ray.m_StartOffset;
		return bIntersects;
	}
	return IntersectRayWithBox( ray.m_Start, ray.m_Delta, boxMins, boxMaxs, flTolerance, pTrace, pFractionLeftSolid );
}


//-----------------------------------------------------------------------------
// Intersects a ray against an OBB, returns t1 and t2
//-----------------------------------------------------------------------------
bool IntersectRayWithOBB( const Vector &vecRayStart, const Vector &vecRayDelta, 
	const matrix3x4_t &matOBBToWorld, const Vector &vecOBBMins, const Vector &vecOBBMaxs, 
	float flTolerance, BoxTraceInfo_t *pTrace )
{
	// FIXME: Two transforms is pretty expensive. Should we optimize this?
	Vector start, delta;
	VectorITransform( vecRayStart, matOBBToWorld, start );
	VectorIRotate( vecRayDelta, matOBBToWorld, delta );

	return IntersectRayWithBox( start, delta, vecOBBMins, vecOBBMaxs, flTolerance, pTrace ); 
}



//-----------------------------------------------------------------------------
// Intersects a ray against an OBB
//-----------------------------------------------------------------------------
bool IntersectRayWithOBB( const Vector &vecRayStart, const Vector &vecRayDelta, 
	const matrix3x4_t &matOBBToWorld, const Vector &vecOBBMins, const Vector &vecOBBMaxs, 
	float flTolerance, CBaseTrace *pTrace )
{
	Collision_ClearTrace( vecRayStart, vecRayDelta, pTrace );

	// dimhotepus: Tolerance supported (was "FIXME: Make it work with tolerance" + assert, while
	// release builds silently passed it on): IntersectRayWithBox moves entry / exit by the
	// tolerance per face, so its hits lie within the box grown by max(tolerance, 0); grow the
	// separating axis pre-check by that, so it never rejects what the box trace would hit.
	// OPTIMIZE: Store this in the box instead of computing it here
	// compute center in local space
	Vector vecBoxExtents = (vecOBBMins + vecOBBMaxs) * 0.5; 
	Vector vecBoxCenter;

	// transform to world space
	VectorTransform( vecBoxExtents, matOBBToWorld, vecBoxCenter );

	// calc extents from local center
	vecBoxExtents = vecOBBMaxs - vecBoxExtents;
	if ( flTolerance > 0.0f )
	{
		vecBoxExtents += Vector( flTolerance, flTolerance, flTolerance );
	}

	// OPTIMIZE: This is optimized for world space.  If the transform is fast enough, it may make more
	// sense to just xform and call UTIL_ClipToBox() instead.  MEASURE THIS.

	// save the extents of the ray along 
	// dimhotepus: The segment is [start, start + delta]: center start + delta / 2, half length
	// delta / 2. Valve used center start + delta with half length delta, i.e. the segment
	// [start, start + 2 delta], then traced 2 * delta and doubled the fraction, so boxes beyond
	// the end of the ray were hit with fraction in (1, 2].
	const Vector vecHalfDelta = vecRayDelta * 0.5f;
	Vector extent, uextent;
	Vector segmentCenter = vecRayStart + vecHalfDelta - vecBoxCenter;

	extent.Init();

	// check box axes for separation
	for ( int j = 0; j < 3; j++ )
	{
		// extent = half delta in box space.
		extent[j] = vecHalfDelta.x * matOBBToWorld[0][j] + vecHalfDelta.y * matOBBToWorld[1][j] + vecHalfDelta.z * matOBBToWorld[2][j];
		uextent[j] = fabsf(extent[j]);
		float coord = segmentCenter.x * matOBBToWorld[0][j] + segmentCenter.y * matOBBToWorld[1][j] +	segmentCenter.z * matOBBToWorld[2][j];
		coord = fabsf(coord);

		if ( coord > (vecBoxExtents[j] + uextent[j]) )
			return false;
	}

	// now check cross axes for separation
	float tmp, cextent;
	Vector cross = vecHalfDelta.Cross( segmentCenter );
	cextent = cross.x * matOBBToWorld[0][0] + cross.y * matOBBToWorld[1][0] + cross.z * matOBBToWorld[2][0];
	cextent = fabsf(cextent);
	tmp = vecBoxExtents[1]*uextent[2] + vecBoxExtents[2]*uextent[1];
	if ( cextent > tmp )
		return false;

	cextent = cross.x * matOBBToWorld[0][1] + cross.y * matOBBToWorld[1][1] + cross.z * matOBBToWorld[2][1];
	cextent = fabsf(cextent);
	tmp = vecBoxExtents[0]*uextent[2] + vecBoxExtents[2]*uextent[0];
	if ( cextent > tmp )
		return false;

	cextent = cross.x * matOBBToWorld[0][2] + cross.y * matOBBToWorld[1][2] + cross.z * matOBBToWorld[2][2];
	cextent = fabsf(cextent);
	tmp = vecBoxExtents[0]*uextent[1] + vecBoxExtents[1]*uextent[0];
	if ( cextent > tmp )
		return false;

	// !!! We hit this box !!! compute intersection point and return
	// Compute ray start in bone space
	Vector start;
	VectorITransform( vecRayStart, matOBBToWorld, start );

	// extent is half of ray.m_Delta in bone space, recompute delta in bone space
	extent *= 2.0f;

	// delta was prescaled by the current t, so no need to see if this intersection
	// is closer
	// dimhotepus: Dropped an unused trace_t local (constructed + cleared on every hit).
	if ( !IntersectRayWithBox( start, extent, vecOBBMins, vecOBBMaxs, flTolerance, pTrace ) )
		return false;

	// Fix up the start/end pos and fraction
	Vector vecTemp;
	VectorTransform( pTrace->endpos, matOBBToWorld, vecTemp );
	pTrace->endpos = vecTemp;

	pTrace->startpos = vecRayStart;
	// dimhotepus: No "fraction *= 2": the box trace used the real delta now.

	// Fix up the plane information
	float flSign = pTrace->plane.normal[ pTrace->plane.type ];
	pTrace->plane.normal[0] = flSign * matOBBToWorld[0][pTrace->plane.type];
	pTrace->plane.normal[1] = flSign * matOBBToWorld[1][pTrace->plane.type];
	pTrace->plane.normal[2] = flSign * matOBBToWorld[2][pTrace->plane.type];
	pTrace->plane.dist = DotProduct( pTrace->endpos, pTrace->plane.normal );
	pTrace->plane.type = 3;

	return true;
}


//-----------------------------------------------------------------------------
// Intersects a ray against an OBB
//-----------------------------------------------------------------------------
bool IntersectRayWithOBB( const Vector &vecRayOrigin, const Vector &vecRayDelta, 
	const Vector &vecBoxOrigin, const QAngle &angBoxRotation,
	const Vector &vecOBBMins, const Vector &vecOBBMaxs, float flTolerance, CBaseTrace *pTrace )
{
	if (angBoxRotation == vec3_angle)
	{
		Vector vecAbsMins, vecAbsMaxs;
		VectorAdd( vecBoxOrigin, vecOBBMins, vecAbsMins );
		VectorAdd( vecBoxOrigin, vecOBBMaxs, vecAbsMaxs );
		return IntersectRayWithBox( vecRayOrigin, vecRayDelta, vecAbsMins, vecAbsMaxs, flTolerance, pTrace ); 
	}

	matrix3x4_t obbToWorld;
	AngleMatrix( angBoxRotation, vecBoxOrigin, obbToWorld );
	return IntersectRayWithOBB( vecRayOrigin, vecRayDelta, obbToWorld, vecOBBMins, vecOBBMaxs, flTolerance, pTrace );
}


//-----------------------------------------------------------------------------
// Box support map
//-----------------------------------------------------------------------------
inline void ComputeSupportMap( const Vector &vecDirection, const Vector &vecBoxMins, 
				const Vector &vecBoxMaxs, float pDist[2] )
{
	int nIndex = (vecDirection.x > 0.0f);
	pDist[nIndex] = vecBoxMaxs.x * vecDirection.x;
	pDist[1 - nIndex] = vecBoxMins.x * vecDirection.x;

	nIndex = (vecDirection.y > 0.0f);
	pDist[nIndex] += vecBoxMaxs.y * vecDirection.y;
	pDist[1 - nIndex] += vecBoxMins.y * vecDirection.y;

	nIndex = (vecDirection.z > 0.0f);
	pDist[nIndex] += vecBoxMaxs.z * vecDirection.z;
	pDist[1 - nIndex] += vecBoxMins.z * vecDirection.z;
}

inline void ComputeSupportMap( const Vector &vecDirection, int i1, int i2, 
	const Vector &vecBoxMins, const Vector &vecBoxMaxs, float pDist[2] )
{
	int nIndex = (vecDirection[i1] > 0.0f);
	pDist[nIndex] = vecBoxMaxs[i1] * vecDirection[i1];
	pDist[1 - nIndex] = vecBoxMins[i1] * vecDirection[i1];

	nIndex = (vecDirection[i2] > 0.0f);
	pDist[nIndex] += vecBoxMaxs[i2] * vecDirection[i2];
	pDist[1 - nIndex] += vecBoxMins[i2] * vecDirection[i2];
}

//-----------------------------------------------------------------------------
// Intersects a ray against an OBB
//-----------------------------------------------------------------------------
static int s_ExtIndices[3][2] = 
{
	{ 2, 1 },
	{ 0, 2 },
	{ 0, 1 },
};

static int s_MatIndices[3][2] = 
{
	{ 1, 2 },
	{ 2, 0 },
	{ 1, 0 },
};

bool IntersectRayWithOBB( const Ray_t &ray, const matrix3x4_t &matOBBToWorld,
	const Vector &vecOBBMins, const Vector &vecOBBMaxs, float flTolerance, CBaseTrace *pTrace )
{
	if ( ray.m_IsRay )
	{
		return IntersectRayWithOBB( ray.m_Start, ray.m_Delta, matOBBToWorld, 
			vecOBBMins, vecOBBMaxs, flTolerance, pTrace );
	}

	Collision_ClearTrace( ray.m_Start + ray.m_StartOffset, ray.m_Delta, pTrace );

	// Compute a bounding sphere around the bloated OBB
	Vector vecBoxExtents, vecOBBCenter;
	VectorAdd( vecOBBMins, vecOBBMaxs, vecBoxExtents );
	vecBoxExtents *= 0.5f;
	// dimhotepus: Map local to world.
	VectorTransform( vecBoxExtents, matOBBToWorld, vecOBBCenter );

	Vector vecOBBHalfDiagonal;
	VectorSubtract( vecOBBMaxs, vecOBBMins, vecOBBHalfDiagonal );
	vecOBBHalfDiagonal *= 0.5f;

	float flRadius = vecOBBHalfDiagonal.Length() + ray.m_Extents.Length();
	if ( !IsRayIntersectingSphere( ray.m_Start, ray.m_Delta, vecOBBCenter, flRadius, flTolerance ) )
		return false;

	// Ok, we passed the trivial reject, so lets do the dirty deed.
	// Basically we're going to do the GJK thing explicitly. We'll shrink the ray down
	// to a point, and bloat the OBB by the ray's extents. This will generate facet
	// planes which are perpendicular to all of the separating axes typically seen in
	// a standard seperating axis implementation.

	// We're going to create a number of planes through various vertices in the OBB
	// which represent all of the separating planes. Then we're going to bloat the planes
	// by the ray extents.
	
	// We're going to do all work in OBB-space because it's easier to do the
	// support-map in this case

	// First, transform the ray into the space of the OBB
	Vector vecLocalRayOrigin, vecLocalRayDirection;
	VectorITransform( ray.m_Start, matOBBToWorld, vecLocalRayOrigin );
	VectorIRotate( ray.m_Delta, matOBBToWorld, vecLocalRayDirection );

	// Next compute all separating planes
	Vector pPlaneNormal[15];
	float ppPlaneDist[15][2];

	int i;
	for ( i = 0; i < 3; ++i )
	{
		// Each plane needs to be bloated an amount = to the abs dot product of 
		// the ray extents with the plane normal
		// For the OBB planes, do it in world space; 
		// and use the direction of the OBB (the ith column of matOBBToWorld) in world space vs extents
		pPlaneNormal[i] = Vector(0, 0, 0);
		pPlaneNormal[i][i] = 1.0f;

		float flExtentDotNormal = 
			FloatMakePositive( matOBBToWorld[0][i] * ray.m_Extents.x ) +
			FloatMakePositive( matOBBToWorld[1][i] * ray.m_Extents.y ) +
			FloatMakePositive( matOBBToWorld[2][i] * ray.m_Extents.z );

		ppPlaneDist[i][0] = vecOBBMins[i] - flExtentDotNormal; 
		ppPlaneDist[i][1] = vecOBBMaxs[i] + flExtentDotNormal;

		// For the ray-extents planes, they are bloated by the extents
		// Use the support map to determine which
		VectorCopy( matOBBToWorld[i], pPlaneNormal[i+3].Base() ); 
		ComputeSupportMap( pPlaneNormal[i+3], vecOBBMins, vecOBBMaxs, ppPlaneDist[i+3] );
		ppPlaneDist[i+3][0] -= ray.m_Extents[i];
		ppPlaneDist[i+3][1] += ray.m_Extents[i];

		// Now the edge cases... (take the cross product of x,y,z axis w/ ray extent axes
		// given by the rows of the obb to world matrix. 
		// Compute the ray extent bloat in world space because it's easier...

		// These are necessary to compute the world-space versions of
		// the edges so we can compute the extent dot products
		float flRayExtent0 = ray.m_Extents[s_ExtIndices[i][0]];
		float flRayExtent1 = ray.m_Extents[s_ExtIndices[i][1]];
		const float *pMatRow0 = matOBBToWorld[s_MatIndices[i][0]];
		const float *pMatRow1 = matOBBToWorld[s_MatIndices[i][1]];

		// x axis of the OBB + world ith axis
		pPlaneNormal[i+6].Init( 0.0f, -matOBBToWorld[i][2], matOBBToWorld[i][1] );
		ComputeSupportMap( pPlaneNormal[i+6], 1, 2, vecOBBMins, vecOBBMaxs, ppPlaneDist[i+6] );
		flExtentDotNormal = 
			FloatMakePositive( pMatRow0[0] ) * flRayExtent0 +
			FloatMakePositive( pMatRow1[0] ) * flRayExtent1;
		ppPlaneDist[i+6][0] -= flExtentDotNormal;
		ppPlaneDist[i+6][1] += flExtentDotNormal;
		
		// y axis of the OBB + world ith axis
		pPlaneNormal[i+9].Init( matOBBToWorld[i][2], 0.0f, -matOBBToWorld[i][0] );
		ComputeSupportMap( pPlaneNormal[i+9], 0, 2, vecOBBMins, vecOBBMaxs, ppPlaneDist[i+9] );
		flExtentDotNormal = 
			FloatMakePositive( pMatRow0[1] ) * flRayExtent0 +
			FloatMakePositive( pMatRow1[1] ) * flRayExtent1;
		ppPlaneDist[i+9][0] -= flExtentDotNormal;
		ppPlaneDist[i+9][1] += flExtentDotNormal;

		// z axis of the OBB + world ith axis
		pPlaneNormal[i+12].Init( -matOBBToWorld[i][1], matOBBToWorld[i][0], 0.0f );
		ComputeSupportMap( pPlaneNormal[i+12], 0, 1, vecOBBMins, vecOBBMaxs, ppPlaneDist[i+12] );
		flExtentDotNormal = 
			FloatMakePositive( pMatRow0[2] ) * flRayExtent0 +
			FloatMakePositive( pMatRow1[2] ) * flRayExtent1;
		ppPlaneDist[i+12][0] -= flExtentDotNormal;
		ppPlaneDist[i+12][1] += flExtentDotNormal;
	}

	// dimhotepus: The 15 plane pairs are tested 4 at a time in SIMD (structure of arrays): dots with
	// the ray start / end, the 30 face distances, and the scalar loop's decisions as masks:
	// "completely in front" of any face -> miss, startsolid unless some face has the start
	// outside, entry fraction max / exit fraction min, and hitplane / hitside as the first face
	// (plane order, near side first) reaching the maximum, like the scalar loop's strict ">".
	// Same operations per face as before (1 / (d1 - d2), then multiply), so results are identical. 1.3-2x faster
	// overall (x86-64), the plane setup above stays scalar.
	Vector vecLocalRayEnd;
	VectorAdd( vecLocalRayOrigin, vecLocalRayDirection, vecLocalRayEnd );

	alignas(16) float nx[16], ny[16], nz[16], dist0[16], dist1[16];
	for ( i = 0; i < 15; ++i )
	{
		nx[i] = pPlaneNormal[i].x;
		ny[i] = pPlaneNormal[i].y;
		nz[i] = pPlaneNormal[i].z;
		dist0[i] = ppPlaneDist[i][0];
		dist1[i] = ppPlaneDist[i][1];
	}
	nx[15] = ny[15] = nz[15] = dist0[15] = dist1[15] = 0.0f;	// padding lane, masked out below

	const fltx4 sx = ReplicateX4( vecLocalRayOrigin.x ), sy = ReplicateX4( vecLocalRayOrigin.y ), sz = ReplicateX4( vecLocalRayOrigin.z );
	const fltx4 ex = ReplicateX4( vecLocalRayEnd.x ), ey = ReplicateX4( vecLocalRayEnd.y ), ez = ReplicateX4( vecLocalRayEnd.z );
	const fltx4 tol = ReplicateX4( flTolerance );
	const fltx4 minusOne = NegSIMD( Four_Ones );

	fltx4 frontAny = Four_Zeros, startOutAny = Four_Zeros;
	fltx4 enterMax = minusOne, leaveMin = Four_Ones;
	fltx4 frac[4][2], enters[4][2];
	for ( int b4 = 0; b4 < 4; ++b4 )
	{
		const fltx4 vnx = LoadAlignedSIMD( nx + 4 * b4 ), vny = LoadAlignedSIMD( ny + 4 * b4 ), vnz = LoadAlignedSIMD( nz + 4 * b4 );
		// Same association as DotProduct: (x * x + y * y) + z * z.
		const fltx4 startDot = AddSIMD( AddSIMD( MulSIMD( vnx, sx ), MulSIMD( vny, sy ) ), MulSIMD( vnz, sz ) );
		const fltx4 endDot = AddSIMD( AddSIMD( MulSIMD( vnx, ex ), MulSIMD( vny, ey ) ), MulSIMD( vnz, ez ) );
		const fltx4 dist[2] = { LoadAlignedSIMD( dist0 + 4 * b4 ), LoadAlignedSIMD( dist1 + 4 * b4 ) };
		for ( int j = 0; j < 2; ++j )
		{
			// NOTE: Negative here is because the plane normal + dist
			// are defined in negative terms for the far plane (plane dist index 0)
			const fltx4 d1 = j == 0 ? NegSIMD( SubSIMD( startDot, dist[0] ) ) : SubSIMD( startDot, dist[1] );
			const fltx4 d2 = j == 0 ? NegSIMD( SubSIMD( endDot, dist[0] ) ) : SubSIMD( endDot, dist[1] );
			fltx4 out1 = CmpGtSIMD( d1, Four_Zeros ), out2 = CmpGtSIMD( d2, Four_Zeros );
			if ( b4 == 3 )
			{
				// lane 3 is the padding plane
				out1 = SetWToZeroSIMD( out1 );
				out2 = SetWToZeroSIMD( out2 );
			}
			frontAny = OrSIMD( frontAny, AndSIMD( out1, out2 ) );
			startOutAny = OrSIMD( startOutAny, out1 );
			const fltx4 crossing = OrSIMD( out1, out2 );
			const fltx4 entering = AndSIMD( crossing, CmpGtSIMD( d1, d2 ) );
			const fltx4 leaving = AndNotSIMD( entering, crossing );
			const fltx4 rcp = DivSIMD( Four_Ones, MaskedAssign( crossing, SubSIMD( d1, d2 ), Four_Ones ) );
			const fltx4 num = MaskedAssign( entering, MaxSIMD( SubSIMD( d1, tol ), Four_Zeros ), AddSIMD( d1, tol ) );
			const fltx4 f = MulSIMD( num, rcp );
			enterMax = MaxSIMD( enterMax, MaskedAssign( entering, f, minusOne ) );
			leaveMin = MinSIMD( leaveMin, MaskedAssign( leaving, f, Four_Ones ) );
			frac[b4][j] = f;
			enters[b4][j] = entering;
		}
	}

	// if completely in front near plane or behind far plane no intersection
	if ( !IsAllZeros( frontAny ) )
	{
		pTrace->startsolid = false;
		return false;
	}
	pTrace->startsolid = IsAllZeros( startOutAny );

	float enterfrac = -1.0f, leavefrac = 1.0f;
	{
		alignas(16) float em[4], lm[4];
		StoreAlignedSIMD( em, enterMax );
		StoreAlignedSIMD( lm, leaveMin );
		enterfrac = Max( Max( em[0], em[1] ), Max( em[2], em[3] ) );
		leavefrac = Min( Min( lm[0], lm[1] ), Min( lm[2], lm[3] ) );
	}

	int hitplane = -1;
	int hitside = -1;
	if ( enterfrac > -1.0f )
	{
		const fltx4 target = ReplicateX4( enterfrac );
		for ( int b4 = 0; b4 < 4 && hitplane < 0; ++b4 )
		{
			const int m0 = TestSignSIMD( AndSIMD( enters[b4][0], CmpEqSIMD( frac[b4][0], target ) ) );
			const int m1 = TestSignSIMD( AndSIMD( enters[b4][1], CmpEqSIMD( frac[b4][1], target ) ) );
			for ( int lane = 0; lane < 4; ++lane )
			{
				if ( m0 & ( 1 << lane ) ) { hitplane = 4 * b4 + lane; hitside = 0; break; }
				if ( m1 & ( 1 << lane ) ) { hitplane = 4 * b4 + lane; hitside = 1; break; }
			}
		}
	}

	if (enterfrac < leavefrac && enterfrac >= 0.0f)
	{
		pTrace->fraction = enterfrac;
		VectorMA( pTrace->startpos, enterfrac, ray.m_Delta, pTrace->endpos );
		pTrace->contents = CONTENTS_SOLID;

		// Need to transform the plane into world space...
		cplane_t temp;
		temp.normal = pPlaneNormal[hitplane];
		temp.dist = ppPlaneDist[hitplane][hitside];
		if (hitside == 0)
		{
			temp.normal *= -1.0f;
			temp.dist *= -1.0f;
		}
		temp.type = 3;

		// dimhotepus: Do not inverse as not needed.
		MatrixTransformPlane( matOBBToWorld, temp, pTrace->plane );
		return true;
	}

	if ( pTrace->startsolid )
	{
		pTrace->allsolid = (leavefrac <= 0.0f) || (leavefrac >= 1.0f);
		pTrace->fraction = 0;
		pTrace->endpos = pTrace->startpos;
		pTrace->contents = CONTENTS_SOLID;
		pTrace->plane.dist = pTrace->startpos[0];
		pTrace->plane.normal.Init( 1.0f, 0.0f, 0.0f );
		pTrace->plane.type = 0;
		return true;
	}

	return false;
}


//-----------------------------------------------------------------------------
// Intersects a ray against an OBB
//-----------------------------------------------------------------------------
bool IntersectRayWithOBB( const Ray_t &ray, const Vector &vecBoxOrigin, const QAngle &angBoxRotation,
	const Vector &vecOBBMins, const Vector &vecOBBMaxs, float flTolerance, CBaseTrace *pTrace )
{
	if ( angBoxRotation == vec3_angle )
	{
		Vector vecWorldMins, vecWorldMaxs;
		VectorAdd( vecBoxOrigin, vecOBBMins, vecWorldMins );
		VectorAdd( vecBoxOrigin, vecOBBMaxs, vecWorldMaxs );
		return IntersectRayWithBox( ray, vecWorldMins, vecWorldMaxs, flTolerance, pTrace );
	}

	if ( ray.m_IsRay )
	{
		return IntersectRayWithOBB( ray.m_Start, ray.m_Delta, vecBoxOrigin, angBoxRotation, vecOBBMins, vecOBBMaxs, flTolerance, pTrace );
	}

	matrix3x4_t matOBBToWorld;
	AngleMatrix( angBoxRotation, vecBoxOrigin, matOBBToWorld );
	return IntersectRayWithOBB( ray, matOBBToWorld, vecOBBMins, vecOBBMaxs, flTolerance, pTrace );
}

	
//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------
void GetNonMajorAxes( const Vector &vNormal, Vector2D &axes )
{
	axes[0] = 0;
	axes[1] = 1;

	if( FloatMakePositive( vNormal.x ) > FloatMakePositive( vNormal.y ) )
	{
		if( FloatMakePositive( vNormal.x ) > FloatMakePositive( vNormal.z ) )
		{
			axes[0] = 1;
			axes[1] = 2;
		}
	}
	else
	{
		if( FloatMakePositive( vNormal.y ) > FloatMakePositive( vNormal.z ) )
		{
			axes[0] = 0;
			axes[1] = 2;
		}
	}
}


//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
QuadBarycentricRetval_t QuadWithParallelEdges( const Vector &vecOrigin, 
	const Vector &vecU, float lengthU, const Vector &vecV, float lengthV,
	const Vector &pt, Vector2D &vecUV )
{
	// dimhotepus: Degenerate quad (zero length edge): t / 0 gave inf or NaN uv, and NaN passes the
	// "outside" checks below, so the point was reported inside.
	if ( !( lengthU > 0.0f ) || !( lengthV > 0.0f ) )
	{
		vecUV[0] = vecUV[1] = static_cast<float>( UNINIT );
		return BARY_QUADRATIC_FALSE;
	}

	Ray_t rayAxis = {};
	Ray_t rayPt = {};

	//
	// handle the u axis
	//
	rayAxis.m_Start = vecOrigin;
	rayAxis.m_Delta = vecU;
	rayAxis.m_IsRay = true;

	rayPt.m_Start = pt;
	rayPt.m_Delta = vecV * -( lengthV * 10.0f );
	rayPt.m_IsRay = true;

	float s, t;
	IntersectRayWithRay( rayAxis, rayPt, t, s );
	vecUV[0] = t / lengthU;

	//
	// handle the v axis
	//
	rayAxis.m_Delta = vecV;

	rayPt.m_Delta = vecU * -( lengthU * 10.0f );

	IntersectRayWithRay( rayAxis, rayPt, t, s );
	vecUV[1] = t / lengthV;

	// inside of the quad??
	if( ( vecUV[0] < 0.0f ) || ( vecUV[0] > 1.0f ) || 
		( vecUV[1] < 0.0f ) || ( vecUV[1] > 1.0f ) )
		return BARY_QUADRATIC_FALSE;

	return BARY_QUADRATIC_TRUE;
}


//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
void ResolveQuadratic( double tPlus, double tMinus, 
					   const Vector axisU0, const Vector axisU1,
					   const Vector axisV0, [[maybe_unused]] const Vector axisV1,
					   const Vector axisOrigin, const Vector pt,
					   int projU, double &s, double &t )
{
	// calculate the sPlus, sMinus pair(s)
	double sDenomPlus = ( axisU0[projU] * ( 1 - tPlus ) ) + ( axisU1[projU] * tPlus );
	double sDenomMinus = ( axisU0[projU] * ( 1 - tMinus ) ) + ( axisU1[projU] * tMinus );

	double sPlus = UNINIT, sMinus = UNINIT;
	// dimhotepus: Was fabs( sDenom ) >= 1e-5 (absolute, in world units): relative to the projected
	// U edge lengths it interpolates now, so small quads aren't rejected and large ones don't
	// divide by rounding noise. ">" also rejects 0 when both edges project to 0.
	const double sDenomEpsilon = 1e-6 * Max( fabs( axisU0[projU] ), fabs( axisU1[projU] ) );
	if( fabs( sDenomPlus ) > sDenomEpsilon )
	{
		sPlus = ( pt[projU] - axisOrigin[projU] - ( axisV0[projU] * tPlus ) ) / sDenomPlus; 
	}

	if( fabs( sDenomMinus ) > sDenomEpsilon )
	{
		sMinus = ( pt[projU] - axisOrigin[projU] - ( axisV0[projU] * tMinus ) ) / sDenomMinus; 
	}
	
	if( ( tPlus >= 0.0 ) && ( tPlus <= 1.0 ) && ( sPlus >= 0.0 ) && ( sPlus <= 1.0 ) )
	{
		s = sPlus;
		t = tPlus;
		return;
	}

	if( ( tMinus >= 0.0 ) && ( tMinus <= 1.0 ) && ( sMinus >= 0.0 ) && ( sMinus <= 1.0 ) )
	{
		s = sMinus;
		t = tMinus;
		return;
	}

	double s0, t0, s1, t1;

	s0 = sPlus;
	t0 = tPlus;
	if( s0 >= 1.0 ) { s0 -= 1.0; }
	if( t0 >= 1.0 ) { t0 -= 1.0; }

	s1 = sMinus;
	t1 = tMinus;
	if( s1 >= 1.0 ) { s1 -= 1.0; }
	if( t1 >= 1.0 ) { t1 -= 1.0; }

	s0 = fabs( s0 );
	t0 = fabs( t0 );
	s1 = fabs( s1 );
	t1 = fabs( t1 );

	double max0, max1;
	max0 = s0;
	if( t0 > max0 ) { max0 = t0; }
	max1 = s1;
	if( t1 > max1 ) { max1 = t1; }

	if( max0 > max1 )
	{
		s = sMinus;
		t = tMinus;
	}
	else
	{
		s = sPlus;
		t = tPlus;
	}
}


//-----------------------------------------------------------------------------
//
//-----------------------------------------------------------------------------

QuadBarycentricRetval_t PointInQuadToBarycentric( const Vector &v1, const Vector &v2, 
	const Vector &v3, const Vector &v4, const Vector &point, Vector2D &uv )
{
#define PIQ_TEXTURE_EPSILON		0.001
#define PIQ_DOT_EPSILON			0.99f

	//
	// Think of a quad with points v1, v2, v3, v4 and u, v line segments
	// u0 = v2 - v1
	// u1 = v3 - v4
	// v0 = v4 - v1
	// v1 = v3 - v2
	//
	Vector axisU[2], axisV[2];
	Vector axisUNorm[2], axisVNorm[2];
	axisU[0] = axisUNorm[0] = v2 - v1;
	axisU[1] = axisUNorm[1] = v3 - v4;
	axisV[0] = axisVNorm[0] = v4 - v1;
	axisV[1] = axisVNorm[1] = v3 - v2;

	float lengthU[2], lengthV[2];
	lengthU[0] = VectorNormalize( axisUNorm[0] );
	lengthU[1] = VectorNormalize( axisUNorm[1] );
	lengthV[0] = VectorNormalize( axisVNorm[0] );
	lengthV[1] = VectorNormalize( axisVNorm[1] );

	//
	// check for an early out - parallel opposite edges!
	// NOTE: quad property if 1 set of opposite edges is parallel and equal
	//       in length, then the other set of edges is as well
	//
	if( axisUNorm[0].Dot( axisUNorm[1] ) > PIQ_DOT_EPSILON )
	{
		// dimhotepus: Relative (was < 0.1 world units): 1e-3 of the edge length, ~0.1 for the
		// ~100 unit quads the absolute value was tuned for.
		if( FloatMakePositive( lengthU[0] - lengthU[1] ) < 1e-3f * Max( lengthU[0], lengthU[1] ) )
		{
			return QuadWithParallelEdges( v1, axisUNorm[0], lengthU[0], axisVNorm[0], lengthV[0], point, uv );
		}
	}

	//
	// since we are solving for s in our equations below we need to ensure that
	// the v axes are non-parallel
	//
	bool bFlipped = false;
	if( axisVNorm[0].Dot( axisVNorm[1] ) > PIQ_DOT_EPSILON )
	{
		Vector tmp[2];
		tmp[0] = axisV[0];
		tmp[1] = axisV[1];
		axisV[0] = axisU[0];
		axisV[1] = axisU[1];
		axisU[0] = tmp[0];
		axisU[1] = tmp[1];
		bFlipped = true;
	}

	//
	// get the "projection" axes
	//
	Vector2D projAxes;
	Vector vNormal = axisU[0].Cross( axisV[0] );
	GetNonMajorAxes( vNormal, projAxes );

	//
	// NOTE: axisU[0][projAxes[0]] < axisU[0][projAxes[1]], 
	//       this is done to decrease error when dividing later
	//
	if( FloatMakePositive( axisU[0][projAxes[0]] ) < FloatMakePositive( axisU[0][projAxes[1]] ) )
	{
		// dimhotepus: Correct, int here as we use it for indexed :(
		int tmp = static_cast<int>(projAxes[0]);
		projAxes[0] = static_cast<int>(projAxes[1]);
		projAxes[1] = tmp;
	}

	// Here's how we got these equations:
	//
	// Given the points and u,v line segments above...
	//
	// Then:
	//
	// (1.0) PT = P0 + U0 * s + V * t
	//
	// where
	//
	// (1.1) V = V0 + s * (V1 - V0)
	// (1.2) U = U0 + t * (U1 - U0)
	// 
	// Therefore (from 1.1 + 1.0):
	// PT - P0 = U0 * s + (V0 + s * (V1-V0)) * t
	// Group s's:
	// PT - P0 - t * V0 = s * (U0 + t * (V1-V0))
	// Two equations and two unknowns in x and y get you the following quadratic:
	//
	// solve the quadratic
	//
	double s = 0.0, t = 0.0;
	double A, negB, C;

	A = ( axisU[0][projAxes[1]] * axisV[0][projAxes[0]] ) - 
		( axisU[0][projAxes[0]] * axisV[0][projAxes[1]] ) - 
		( axisU[1][projAxes[1]] * axisV[0][projAxes[0]] ) + 
		( axisU[1][projAxes[0]] * axisV[0][projAxes[1]] );
	C = ( v1[projAxes[1]] * axisU[0][projAxes[0]] ) - 
		( point[projAxes[1]] * axisU[0][projAxes[0]] ) - 
		( v1[projAxes[0]] * axisU[0][projAxes[1]] ) + 
		( point[projAxes[0]] * axisU[0][projAxes[1]] );
	negB = C - 
		  ( v1[projAxes[1]] * axisU[1][projAxes[0]] ) + 
		  ( point[projAxes[1]] * axisU[1][projAxes[0]] ) + 
		  ( v1[projAxes[0]] * axisU[1][projAxes[1]] ) - 
		  ( point[projAxes[0]] * axisU[1][projAxes[1]] ) + 
		  ( axisU[0][projAxes[1]] * axisV[0][projAxes[0]] ) - 
		  ( axisU[0][projAxes[0]] * axisV[0][projAxes[1]] );

	// dimhotepus: A has units length^2 (it is (U0 - U1) x V0 projected), so the absolute
	// |A| < 0.1 sent small quads (edges < ~0.3 units) to the approximate averaged-parallelogram
	// path and let near-degenerate large ones through. Relative to the edge lengths now; with the
	// stable root formula below a small A is solved accurately by the quadratic path anyway.
	const double scaleA = ( double( axisU[0].Length() ) + axisU[1].Length() ) * axisV[0].Length();
	if( FloatMakePositive( float( A ) ) <= 1e-6 * scaleA )
	{
		// shouldn't be here -- this should have been take care of in the "early out"
//		Assert( 0 );

		Vector vecUAvg, vecVAvg;
		vecUAvg = ( axisUNorm[0] + axisUNorm[1] ) * 0.5f;
		vecVAvg = ( axisVNorm[0] + axisVNorm[1] ) * 0.5f;
		
		float fLengthUAvg = ( lengthU[0] + lengthU[1] ) * 0.5f;
		float fLengthVAvg = ( lengthV[0] + lengthV[1] ) * 0.5f;

		return QuadWithParallelEdges( v1, vecUAvg, fLengthUAvg, vecVAvg, fLengthVAvg, point, uv );

#if 0
		// legacy code -- kept here for completeness!

		// not a quadratic -- solve linearly
		t = C / negB;

		// See (1.2) above
		float ui = axisU[0][projAxes[0]] + t * ( axisU[1][projAxes[0]] - axisU[0][projAxes[0]] );
		if( FloatMakePositive( ui ) >= 1e-5 )
		{
			// See (1.0) above
			s = ( point[projAxes[0]] - v1[projAxes[0]] - axisV[0][projAxes[0]] * t ) / ui;
		}
#endif
	}
	else
	{
		// (-b +/- sqrt( b^2 - 4ac )) / 2a
		double discriminant = (negB*negB) - (4.0f * A * C);
		if( discriminant < 0.0f )
		{
			uv[0] = -99999.0f;
			uv[1] = -99999.0f;
			return BARY_QUADRATIC_NEGATIVE_DISCRIMINANT;
		}

		// dimhotepus: Stable roots of A x^2 - negB x + C = 0: (negB +- quad) / 2A cancels for the
		// root near C / negB when |A| is small. q = (negB + sign(negB) quad) / 2 gives q / A and
		// C / q; QPlus / QMinus keep their meaning (+quad / -quad root).
		double quad = sqrt( discriminant );
		double QPlus, QMinus;
		const double q = 0.5 * ( negB + copysign( quad, negB ) );
		if ( q == 0.0 )
		{
			QPlus = QMinus = 0.0;	// negB == 0 and discriminant == 0: double root 0
		}
		else if ( negB >= 0.0 )
		{
			QPlus = q / A;
			QMinus = C / q;
		}
		else
		{
			QPlus = C / q;
			QMinus = q / A;
		}

		ResolveQuadratic( QPlus, QMinus, axisU[0], axisU[1], axisV[0], axisV[1], v1, point, projAxes[0], s, t );
	}

	if( !bFlipped )
	{
		uv[0] = ( float )s;
		uv[1] = ( float )t;
	}
	else
	{
		uv[0] = ( float )t;
		uv[1] = ( float )s;
	}

	// inside of the quad??
	if( ( uv[0] < 0.0f ) || ( uv[0] > 1.0f ) || ( uv[1] < 0.0f ) || ( uv[1] > 1.0f ) )
		return BARY_QUADRATIC_FALSE;
	
	return BARY_QUADRATIC_TRUE;

#undef PIQ_TEXTURE_EPSILON
// dimhotepus: Was left defined.
#undef PIQ_DOT_EPSILON
}


//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
void PointInQuadFromBarycentric( const Vector &v1, const Vector &v2, const Vector &v3, const Vector &v4,
								 const Vector2D &uv, Vector &point )
{
	//
	// Think of a quad with points v1, v2, v3, v4 and u, v line segments
	// find the ray from v0 edge to v1 edge at v
	//
	Vector vPts[2];
	VectorLerp( v1, v4, uv[1], vPts[0] );
	VectorLerp( v2, v3, uv[1], vPts[1] );
	VectorLerp( vPts[0], vPts[1], uv[0], point ); 
}


//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
void TexCoordInQuadFromBarycentric( const Vector2D &v1, const Vector2D &v2, const Vector2D &v3, const Vector2D &v4,
								    const Vector2D &uv, Vector2D &texCoord )
{
	//
	// Think of a quad with points v1, v2, v3, v4 and u, v line segments
	// find the ray from v0 edge to v1 edge at v
	//
	Vector2D vCoords[2];
	Vector2DLerp( v1, v4, uv[1], vCoords[0] );
	Vector2DLerp( v2, v3, uv[1], vCoords[1] );
	Vector2DLerp( vCoords[0], vCoords[1], uv[0], texCoord ); 
}


//-----------------------------------------------------------------------------
// Compute point from barycentric specification
// Edge u goes from v0 to v1, edge v goes from v0 to v2
//-----------------------------------------------------------------------------
void ComputePointFromBarycentric( const Vector& v0, const Vector& v1, const Vector& v2, 
								 float u, float v, Vector& pt )
{
	Vector edgeU, edgeV;
	VectorSubtract( v1, v0, edgeU );
	VectorSubtract( v2, v0, edgeV );
	VectorMA( v0, u, edgeU, pt );
	VectorMA( pt, v, edgeV, pt );
}

void ComputePointFromBarycentric( const Vector2D& v0, const Vector2D& v1, const Vector2D& v2, 
								 float u, float v, Vector2D& pt )
{
	Vector2D edgeU, edgeV;
	Vector2DSubtract( v1, v0, edgeU );
	Vector2DSubtract( v2, v0, edgeV );
	Vector2DMA( v0, u, edgeU, pt );
	Vector2DMA( pt, v, edgeV, pt );
}


//-----------------------------------------------------------------------------
// Compute a matrix that has the correct orientation but which has an origin at
// the center of the bounds
//-----------------------------------------------------------------------------
static void ComputeCenterMatrix( const Vector& origin, const QAngle& angles, 
	const Vector& mins, const Vector& maxs, matrix3x4_t& matrix )
{
	Vector centroid;
	VectorAdd( mins, maxs, centroid );
	centroid *= 0.5f;
	AngleMatrix( angles, matrix );

	Vector worldCentroid;
	VectorRotate( centroid, matrix, worldCentroid );
	worldCentroid += origin;
	MatrixSetColumn( worldCentroid, 3, matrix );
}

static void ComputeCenterIMatrix( const Vector& origin, const QAngle& angles, 
	const Vector& mins, const Vector& maxs, matrix3x4_t& matrix )
{
	Vector centroid;
	VectorAdd( mins, maxs, centroid );
	centroid *= -0.5f;
	AngleIMatrix( angles, matrix );

	// For the translational component here, note that the origin in world space
	// is T = R * C + O, (R = rotation matrix, C = centroid in local space, O = origin in world space)
	// The IMatrix translation = - transpose(R) * T = -C - transpose(R) * 0
	Vector localOrigin;
	VectorRotate( origin, matrix, localOrigin );
	centroid -= localOrigin;
	MatrixSetColumn( centroid, 3, matrix );
}


//-----------------------------------------------------------------------------
// Compute a matrix which is the absolute value of another
//-----------------------------------------------------------------------------
static inline void ComputeAbsMatrix( const matrix3x4_t& in, matrix3x4_t& out )
{
	out[0][0] = std::fabs(in[0][0]);
	out[0][1] = std::fabs(in[0][1]);
	out[0][2] = std::fabs(in[0][2]);
	out[1][0] = std::fabs(in[1][0]);
	out[1][1] = std::fabs(in[1][1]);
	out[1][2] = std::fabs(in[1][2]);
	out[2][0] = std::fabs(in[2][0]);
	out[2][1] = std::fabs(in[2][1]);
	out[2][2] = std::fabs(in[2][2]);
}


//-----------------------------------------------------------------------------
// Compute a separating plane between two boxes (expensive!)
// Returns false if no separating plane exists
//-----------------------------------------------------------------------------
static bool ComputeSeparatingPlane( const matrix3x4_t &worldToBox1, const matrix3x4_t &box2ToWorld, 
	const Vector& box1Size, const Vector& box2Size, float tolerance, cplane_t* pPlane )
{
	// The various separating planes can be either
	// 1) A plane parallel to one of the box face planes
	// 2) A plane parallel to the cross-product of an edge from each box

	// First, compute the basis of second box in the space of the first box
	// NOTE: These basis place the origin at the centroid of each box!
	matrix3x4_t	box2ToBox1;
	ConcatTransforms( worldToBox1, box2ToWorld, box2ToBox1 );

	// We're going to be using the origin of box2 in the space of box1 alot,
	// lets extract it from the matrix....
	Vector box2Origin;
	MatrixGetColumn( box2ToBox1, 3, box2Origin );

	// Next get the absolute values of these entries and store in absbox2ToBox1.
	matrix3x4_t absBox2ToBox1;
	ComputeAbsMatrix( box2ToBox1, absBox2ToBox1 );

	// There are 15 tests to make.  The first 3 involve trying planes parallel
	// to the faces of the first box.

	// NOTE: The algorithm here involves finding the projections of the two boxes
	// onto a particular line. If the projections on the line do not overlap,
	// that means that there's a plane perpendicular to the line which separates 
	// the two boxes; and we've therefore found a separating plane.

	// The way we check for overlay is we find the projections of the two boxes
	// onto the line, and add them up. We compare the sum with the projection
	// of the relative center of box2 onto the same line.

	Vector tmp;
	float boxProjectionSum;
	float originProjection;

	// dimhotepus: All separation tests below compare floats. They compared FloatBits() as unsigned
	// ints (an x87-era trick), which is only right for non-negative values: a negative tolerance
	// made originProjection look huge, so every box pair was reported separated. With SSE the
	// float compare is also cheaper (no float -> int register moves).
	
	// NOTE: For these guys, we're taking advantage of the fact that the ith
	// row of the box2ToBox1 is the direction of the box1 (x,y,z)-axis
	// transformed into the space of box2.

	// First side of box 1
	boxProjectionSum = box1Size.x + MatrixRowDotProduct( absBox2ToBox1, 0, box2Size );
	originProjection = FloatMakePositive( box2Origin.x ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		VectorCopy( worldToBox1[0], pPlane->normal.Base() );
		return true;
	}
	
	// Second side of box 1
	boxProjectionSum = box1Size.y + MatrixRowDotProduct( absBox2ToBox1, 1, box2Size );
	originProjection = FloatMakePositive( box2Origin.y ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		VectorCopy( worldToBox1[1], pPlane->normal.Base() );
		return true;
	}
	
	// Third side of box 1
	boxProjectionSum = box1Size.z + MatrixRowDotProduct( absBox2ToBox1, 2, box2Size );
	originProjection = FloatMakePositive( box2Origin.z ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		VectorCopy( worldToBox1[2], pPlane->normal.Base() );
		return true;
	}
	
	// The next three involve checking splitting planes parallel to the
	// faces of the second box.

	// NOTE: For these guys, we're taking advantage of the fact that the 0th
	// column of the box2ToBox1 is the direction of the box2 x-axis
	// transformed into the space of box1.
	// Here, we're determining the distance of box2's center from box1's center
	// by projecting it onto a line parallel to box2's axis
	
	// First side of box 2
	boxProjectionSum = box2Size.x +	MatrixColumnDotProduct( absBox2ToBox1, 0, box1Size );
	originProjection = FloatMakePositive( MatrixColumnDotProduct( box2ToBox1, 0, box2Origin ) ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		MatrixGetColumn( box2ToWorld, 0, pPlane->normal );	
		return true;
	}
	
	// Second side of box 2
	boxProjectionSum = box2Size.y +	MatrixColumnDotProduct( absBox2ToBox1, 1, box1Size );
	originProjection = FloatMakePositive( MatrixColumnDotProduct( box2ToBox1, 1, box2Origin ) ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		MatrixGetColumn( box2ToWorld, 1, pPlane->normal );	
		return true;
	}
	
	// Third side of box 2
	boxProjectionSum = box2Size.z +	MatrixColumnDotProduct( absBox2ToBox1, 2, box1Size );
	originProjection = FloatMakePositive( MatrixColumnDotProduct( box2ToBox1, 2, box2Origin ) ) + tolerance;
	if ( originProjection > boxProjectionSum )
	{
		MatrixGetColumn( box2ToWorld, 2, pPlane->normal );	
		return true;
	}
	
	// Next check the splitting planes which are orthogonal to the pairs
	// of edges, one from box1 and one from box2.  As only direction matters,
	// there are 9 pairs since each box has 3 distinct edge directions.
	
	// Here, we take advantage of the fact that the edges from box 1 are all
	// axis aligned; therefore the crossproducts are simplified. Let's walk through
	// the example of b1e1 x b2e1:

	// In this example, the line to check is perpendicular to b1e1 + b2e2
	// we can compute this line by taking the cross-product:
	//
	// [  i  j  k ]
	// [  1  0  0 ] = - ez j + ey k = l1
	// [ ex ey ez ]

	// Where ex, ey, ez is the components of box2's x axis in the space of box 1,
	// which is == to the 0th column of of box2toBox1

	// The projection of box1 onto this line = the absolute dot product of the box size
	// against the line, which =
	// AbsDot( box1Size, l1 ) = abs( -ez * box1.y ) + abs( ey * box1.z )

	// To compute the projection of box2 onto this line, we'll do it in the space of box 2
	//
	// [  i  j  k ]
	// [ fx fy fz ] = fz j - fy k = l2
	// [  1  0  0 ]

	// Where fx, fy, fz is the components of box1's x axis in the space of box 2,
	// which is == to the 0th row of of box2toBox1

	// The projection of box2 onto this line = the absolute dot product of the box size
	// against the line, which =
	// AbsDot( box2Size, l2 ) = abs( fz * box2.y ) + abs ( fy * box2.z )

	// The projection of the relative origin position on this line is done in the 
	// space of box 1:
	//
	// originProjection = DotProduct( <-ez j + ey k>, box2Origin ) =
	//		-ez * box2Origin.y + ey * box2Origin.z

	// NOTE: These checks can be bogus if both edges are parallel. The if
	// checks at the beginning of each block are designed to catch that case
	
	// b1e1 x b2e1
	if ( absBox2ToBox1[0][0] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.y * absBox2ToBox1[2][0] + box1Size.z * absBox2ToBox1[1][0] +
			box2Size.y * absBox2ToBox1[0][2] + box2Size.z * absBox2ToBox1[0][1];
		originProjection = FloatMakePositive( -box2Origin.y * box2ToBox1[2][0] + box2Origin.z * box2ToBox1[1][0] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 0, tmp );	
			CrossProduct( worldToBox1.XmBase(), tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e1 x b2e2
	if ( absBox2ToBox1[0][1] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.y * absBox2ToBox1[2][1] + box1Size.z * absBox2ToBox1[1][1] +
			box2Size.x * absBox2ToBox1[0][2] + box2Size.z * absBox2ToBox1[0][0];
		originProjection = FloatMakePositive( -box2Origin.y * box2ToBox1[2][1] + box2Origin.z * box2ToBox1[1][1] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 1, tmp );	
			CrossProduct( worldToBox1.XmBase(), tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e1 x b2e3
	if ( absBox2ToBox1[0][2] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.y * absBox2ToBox1[2][2] + box1Size.z * absBox2ToBox1[1][2] +
			box2Size.x * absBox2ToBox1[0][1] + box2Size.y * absBox2ToBox1[0][0];
		originProjection = FloatMakePositive( -box2Origin.y * box2ToBox1[2][2] + box2Origin.z * box2ToBox1[1][2] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 2, tmp );	
			CrossProduct( worldToBox1.XmBase(), tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e2 x b2e1
	if ( absBox2ToBox1[1][0] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[2][0] + box1Size.z * absBox2ToBox1[0][0] +
			box2Size.y * absBox2ToBox1[1][2] + box2Size.z * absBox2ToBox1[1][1];
		originProjection = FloatMakePositive( box2Origin.x * box2ToBox1[2][0] - box2Origin.z * box2ToBox1[0][0] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 0, tmp );	
			CrossProduct( worldToBox1.XmBase() + 1, tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e2 x b2e2
	if ( absBox2ToBox1[1][1] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[2][1] + box1Size.z * absBox2ToBox1[0][1] +
			box2Size.x * absBox2ToBox1[1][2] + box2Size.z * absBox2ToBox1[1][0];
		originProjection = FloatMakePositive( box2Origin.x * box2ToBox1[2][1] - box2Origin.z * box2ToBox1[0][1] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 1, tmp );	
			CrossProduct( worldToBox1.XmBase() + 1, tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e2 x b2e3
	if ( absBox2ToBox1[1][2] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[2][2] + box1Size.z * absBox2ToBox1[0][2] +
			box2Size.x * absBox2ToBox1[1][1] + box2Size.y * absBox2ToBox1[1][0];
		originProjection = FloatMakePositive( box2Origin.x * box2ToBox1[2][2] - box2Origin.z * box2ToBox1[0][2] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 2, tmp );	
			CrossProduct( worldToBox1.XmBase() + 1, tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e3 x b2e1
	if ( absBox2ToBox1[2][0] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[1][0] + box1Size.y * absBox2ToBox1[0][0] +
			box2Size.y * absBox2ToBox1[2][2] + box2Size.z * absBox2ToBox1[2][1];
		originProjection = FloatMakePositive( -box2Origin.x * box2ToBox1[1][0] + box2Origin.y * box2ToBox1[0][0] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 0, tmp );	
			CrossProduct( worldToBox1.XmBase() + 2, tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e3 x b2e2
	if ( absBox2ToBox1[2][1] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[1][1] + box1Size.y * absBox2ToBox1[0][1] +
			box2Size.x * absBox2ToBox1[2][2] + box2Size.z * absBox2ToBox1[2][0];
		originProjection = FloatMakePositive( -box2Origin.x * box2ToBox1[1][1] + box2Origin.y * box2ToBox1[0][1] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 1, tmp );	
			CrossProduct( worldToBox1.XmBase() + 2, tmp, pPlane->normal ); 
			return true;
		}
	}

	// b1e3 x b2e3
	if ( absBox2ToBox1[2][2] < 1.0f - 1e-3f )
	{
		boxProjectionSum =
			box1Size.x * absBox2ToBox1[1][2] + box1Size.y * absBox2ToBox1[0][2] +
			box2Size.x * absBox2ToBox1[2][1] + box2Size.y * absBox2ToBox1[2][0];
		originProjection = FloatMakePositive( -box2Origin.x * box2ToBox1[1][2] + box2Origin.y * box2ToBox1[0][2] ) + tolerance;
		if ( originProjection > boxProjectionSum )
		{
			MatrixGetColumn( box2ToWorld, 2, tmp );	
			CrossProduct( worldToBox1.XmBase() + 2, tmp, pPlane->normal ); 
			return true;
		}
	}
	return false;
}


//-----------------------------------------------------------------------------
// Compute a separating plane between two boxes (expensive!)
// Returns false if no separating plane exists
//-----------------------------------------------------------------------------
bool ComputeSeparatingPlane( const Vector& org1, const QAngle& angles1, const Vector& min1, const Vector& max1, 
	const Vector& org2, const QAngle& angles2, const Vector& min2, const Vector& max2, 
	float tolerance, cplane_t* pPlane )
{
	matrix3x4_t	worldToBox1, box2ToWorld;
	ComputeCenterIMatrix( org1, angles1, min1, max1, worldToBox1 );
	ComputeCenterMatrix( org2, angles2, min2, max2, box2ToWorld );

	// Then compute the size of the two boxes
	Vector box1Size, box2Size;
	VectorSubtract( max1, min1, box1Size );
	VectorSubtract( max2, min2, box2Size );
	box1Size *= 0.5f;
	box2Size *= 0.5f;

	return ComputeSeparatingPlane( worldToBox1, box2ToWorld, box1Size, box2Size, tolerance, pPlane );
}


//-----------------------------------------------------------------------------
// Swept OBB test
//-----------------------------------------------------------------------------
bool IsRayIntersectingOBB( const Ray_t &ray, const Vector& org, const QAngle& angles, 
						  const Vector& mins, const Vector& maxs )
{
	if ( angles == vec3_angle )
	{
		Vector vecWorldMins, vecWorldMaxs;
		VectorAdd( org, mins, vecWorldMins );
		VectorAdd( org, maxs, vecWorldMaxs );
		return IsBoxIntersectingRay( vecWorldMins, vecWorldMaxs, ray ); 
	}

	if ( ray.m_IsRay )
	{
		matrix3x4_t worldToBox;
		AngleIMatrix( angles, org, worldToBox );

		// dimhotepus: Value-initialize: IsBoxIntersectingRay loads all 4 lanes (XMLoadFloat4A) and the
		// VectorAligned w padding was left uninitialized (garbage / NaN lanes, MSan reports).
		Ray_t rotatedRay{};
		VectorTransform( ray.m_Start, worldToBox, rotatedRay.m_Start );
		VectorRotate( ray.m_Delta, worldToBox, rotatedRay.m_Delta );
		rotatedRay.m_StartOffset = vec3_origin;
		rotatedRay.m_Extents = vec3_origin;
		rotatedRay.m_IsRay = ray.m_IsRay;
		rotatedRay.m_IsSwept = ray.m_IsSwept;

		return IsBoxIntersectingRay( mins, maxs, rotatedRay ); 
	}

	if ( !ray.m_IsSwept )
	{
		cplane_t plane;
		return ComputeSeparatingPlane( ray.m_Start, vec3_angle, -ray.m_Extents, ray.m_Extents,
			org, angles, mins, maxs, 0.0f, &plane ) == false;
	}

	// dimhotepus: Exact separating axis test for the swept box. Valve tested the OBB against the
	// AABB around the whole sweep (exact only on the 3 world axes; looser on the OBB axes and the
	// 9 edge axes) plus 3 of the 6 sweep axes, so it reported hits for boxes the sweep never
	// touched. The swept AABB is a zonotope with generators X, Y, Z, delta; the OBB has b0, b1, b2.
	// All candidate separating axes: faces X, Y, Z, b0..b2, X..Z x delta, and edge pairs
	// (X..Z, delta) x b0..b2 = 21 axes. On axis L the sweep projects to an interval of radius
	// sum |L_i| ext_i + |L.delta| / 2 around L.(start + delta / 2), the OBB to radius
	// sum |L.b_k| h_k around L.center.

	// NOTE: These basis place the origin at the centroid of the box!
	matrix3x4_t box2ToWorld;
	ComputeCenterMatrix( org, angles, mins, maxs, box2ToWorld );

	Vector boxAxis[3], boxCenter;
	MatrixGetColumn( box2ToWorld, 0, boxAxis[0] );
	MatrixGetColumn( box2ToWorld, 1, boxAxis[1] );
	MatrixGetColumn( box2ToWorld, 2, boxAxis[2] );
	MatrixGetColumn( box2ToWorld, 3, boxCenter );

	Vector box2Size;
	VectorSubtract( maxs, mins, box2Size );
	box2Size *= 0.5f;

	const Vector &vecDelta = ray.m_Delta;
	const Vector &vecExtents = ray.m_Extents;
	const Vector vecCenterDelta = boxCenter - ( ray.m_Start + vecDelta * 0.5f );

	const auto IsSeparatingAxis = [&]( const Vector &L )
	{
		const float sweepRadius =
			FloatMakePositive( L.x ) * vecExtents.x + FloatMakePositive( L.y ) * vecExtents.y + FloatMakePositive( L.z ) * vecExtents.z +
			0.5f * FloatMakePositive( DotProduct( L, vecDelta ) );
		const float boxRadius =
			FloatMakePositive( DotProduct( L, boxAxis[0] ) ) * box2Size.x +
			FloatMakePositive( DotProduct( L, boxAxis[1] ) ) * box2Size.y +
			FloatMakePositive( DotProduct( L, boxAxis[2] ) ) * box2Size.z;
		return FloatMakePositive( DotProduct( L, vecCenterDelta ) ) > sweepRadius + boxRadius;
	};
	// Cross product axes of (nearly) parallel directions are skipped: they are ill-conditioned
	// and their separation is already covered by the face axes. Skipping only adds hits.
	const auto IsSeparatingCrossAxis = [&]( const Vector &a, const Vector &b )
	{
		const Vector L = a.Cross( b );
		if ( L.LengthSqr() <= 1e-6f * a.LengthSqr() * b.LengthSqr() )
			return false;
		return IsSeparatingAxis( L );
	};

	const Vector worldAxis[3] = { Vector( 1, 0, 0 ), Vector( 0, 1, 0 ), Vector( 0, 0, 1 ) };
	for ( int i = 0; i < 3; ++i )
	{
		if ( IsSeparatingAxis( worldAxis[i] ) || IsSeparatingAxis( boxAxis[i] ) ||
			 IsSeparatingCrossAxis( worldAxis[i], vecDelta ) || IsSeparatingCrossAxis( boxAxis[i], vecDelta ) )
			return false;
	}
	for ( int i = 0; i < 3; ++i )
	{
		for ( int k = 0; k < 3; ++k )
		{
			if ( IsSeparatingCrossAxis( worldAxis[i], boxAxis[k] ) )
				return false;
		}
	}

	return true;
}

//--------------------------------------------------------------------------
// Purpose:
//
// NOTE:
//	triangle points are given in clockwise order (aabb-triangle test)
//
//    1				edge0 = 1 - 0
//    | \           edge1 = 2 - 1
//    |  \          edge2 = 0 - 2
//    |   \			.
//    |    \		.
//    0-----2		.
//
//--------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// Purpose: find the minima and maxima of the 3 given values
//-----------------------------------------------------------------------------
inline void FindMinMax( float v1, float v2, float v3, float &min, float &max )
{
	min = max = v1;
	if ( v2 < min ) { min = v2; }
	if ( v2 > max ) { max = v2; }
	if ( v3 < min ) { min = v3; }
	if ( v3 > max ) { max = v3; }
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
inline bool AxisTestEdgeCrossX2( float flEdgeZ, float flEdgeY, float flAbsEdgeZ, float flAbsEdgeY,
							     const Vector &p1, const Vector &p3, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialX(1,0,0) x edge ): x = 0.0f, y = edge.z, z = -edge.y
	// Triangle Point Distances: dist(x) = normal.y * pt(x).y + normal.z * pt(x).z
	float flDist1 = flEdgeZ * p1.y - flEdgeY * p1.z;
	float flDist3 = flEdgeZ * p3.y - flEdgeY * p3.z;

	// Extents are symmetric: dist = abs( normal.y ) * extents.y + abs( normal.z ) * extents.z
	float flDistBox = flAbsEdgeZ * vecExtents.y + flAbsEdgeY * vecExtents.z;

	// Either dist1, dist3 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist1 < flDist3 )
	{
		if ( ( flDist1 > ( flDistBox + flTolerance ) ) || ( flDist3 < -( flDistBox + flTolerance ) ) )
			return false;
	}
	else
	{
		if ( ( flDist3 > ( flDistBox + flTolerance ) ) || ( flDist1 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//--------------------------------------------------------------------------
// Purpose:
//--------------------------------------------------------------------------
inline bool AxisTestEdgeCrossX3( float flEdgeZ, float flEdgeY, float flAbsEdgeZ, float flAbsEdgeY,
								 const Vector &p1, const Vector &p2, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialX(1,0,0) x edge ): x = 0.0f, y = edge.z, z = -edge.y 
	// Triangle Point Distances: dist(x) = normal.y * pt(x).y + normal.z * pt(x).z
	float flDist1 = flEdgeZ * p1.y - flEdgeY * p1.z;
	float flDist2 = flEdgeZ * p2.y - flEdgeY * p2.z;

	// Extents are symmetric: dist = abs( normal.y ) * extents.y + abs( normal.z ) * extents.z
	float flDistBox = flAbsEdgeZ * vecExtents.y + flAbsEdgeY * vecExtents.z;

	// Either dist1, dist2 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist1 < flDist2 )
	{
		if ( ( flDist1 > ( flDistBox + flTolerance ) ) || ( flDist2 < -( flDistBox + flTolerance ) ) )
			return false;
	}
	else
	{
		if ( ( flDist2 > ( flDistBox + flTolerance ) ) || ( flDist1 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//--------------------------------------------------------------------------
//--------------------------------------------------------------------------
inline bool AxisTestEdgeCrossY2( float flEdgeZ, float flEdgeX, float flAbsEdgeZ, float flAbsEdgeX,
								 const Vector &p1, const Vector &p3, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialY(0,1,0) x edge ): x = -edge.z, y = 0.0f, z = edge.x
	// Triangle Point Distances: dist(x) = normal.x * pt(x).x + normal.z * pt(x).z
	float flDist1 = -flEdgeZ * p1.x + flEdgeX * p1.z;
	float flDist3 = -flEdgeZ * p3.x + flEdgeX * p3.z;

	// Extents are symmetric: dist = abs( normal.x ) * extents.x + abs( normal.z ) * extents.z
	float flDistBox = flAbsEdgeZ * vecExtents.x + flAbsEdgeX * vecExtents.z;

	// Either dist1, dist3 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist1 < flDist3 )
	{
		if ( ( flDist1 > ( flDistBox + flTolerance ) ) || ( flDist3 < -( flDistBox + flTolerance ) ) )
			return false;
	}
	else
	{
		if ( ( flDist3 > ( flDistBox + flTolerance ) ) || ( flDist1 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//--------------------------------------------------------------------------
//--------------------------------------------------------------------------
inline bool AxisTestEdgeCrossY3( float flEdgeZ, float flEdgeX, float flAbsEdgeZ, float flAbsEdgeX,
								 const Vector &p1, const Vector &p2, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialY(0,1,0) x edge ): x = -edge.z, y = 0.0f, z = edge.x
	// Triangle Point Distances: dist(x) = normal.x * pt(x).x + normal.z * pt(x).z
	float flDist1 = -flEdgeZ * p1.x + flEdgeX * p1.z;
	float flDist2 = -flEdgeZ * p2.x + flEdgeX * p2.z;

	// Extents are symmetric: dist = abs( normal.x ) * extents.x + abs( normal.z ) * extents.z
	float flDistBox = flAbsEdgeZ * vecExtents.x + flAbsEdgeX * vecExtents.z;

	// Either dist1, dist2 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist1 < flDist2 )
	{
		if ( ( flDist1 > ( flDistBox + flTolerance ) ) || ( flDist2 < -( flDistBox + flTolerance ) ) )
			return false;
	}
	else
	{
		if ( ( flDist2 > ( flDistBox + flTolerance ) ) || ( flDist1 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//--------------------------------------------------------------------------
//--------------------------------------------------------------------------
inline bool AxisTestEdgeCrossZ1( float flEdgeY, float flEdgeX, float flAbsEdgeY, float flAbsEdgeX,
								 const Vector &p2, const Vector &p3, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialZ(0,0,1) x edge ): x = edge.y, y = -edge.x, z = 0.0f
	// Triangle Point Distances: dist(x) = normal.x * pt(x).x + normal.y * pt(x).y
	float flDist2 = flEdgeY * p2.x - flEdgeX * p2.y;
	float flDist3 = flEdgeY * p3.x - flEdgeX * p3.y;

	// Extents are symmetric: dist = abs( normal.x ) * extents.x + abs( normal.y ) * extents.y
	float flDistBox = flAbsEdgeY * vecExtents.x + flAbsEdgeX * vecExtents.y; 

	// Either dist2, dist3 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist3 < flDist2 )
	{
		if ( ( flDist3 > ( flDistBox + flTolerance ) ) || ( flDist2 < -( flDistBox + flTolerance ) ) ) 
			return false;
	}
	else
	{
		if ( ( flDist2 > ( flDistBox + flTolerance ) ) || ( flDist3 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//--------------------------------------------------------------------------
//--------------------------------------------------------------------------
inline bool AxisTestEdgeCrossZ2( float flEdgeY, float flEdgeX, float flAbsEdgeY, float flAbsEdgeX,
								 const Vector &p1, const Vector &p3, const Vector &vecExtents,
								 float flTolerance )
{
	// Cross Product( axialZ(0,0,1) x edge ): x = edge.y, y = -edge.x, z = 0.0f
	// Triangle Point Distances: dist(x) = normal.x * pt(x).x + normal.y * pt(x).y
	float flDist1 = flEdgeY * p1.x - flEdgeX * p1.y;
	float flDist3 = flEdgeY * p3.x - flEdgeX * p3.y;

	// Extents are symmetric: dist = abs( normal.x ) * extents.x + abs( normal.y ) * extents.y
	float flDistBox = flAbsEdgeY * vecExtents.x + flAbsEdgeX * vecExtents.y; 

	// Either dist1, dist3 is the closest point to the box, determine which and test of overlap with box(AABB).
	if ( flDist1 < flDist3 )
	{
		if ( ( flDist1 > ( flDistBox + flTolerance ) ) || ( flDist3 < -( flDistBox + flTolerance ) ) ) 
			return false;
	}
	else
	{
		if ( ( flDist3 > ( flDistBox + flTolerance ) ) || ( flDist1 < -( flDistBox + flTolerance ) ) )
			return false;
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Test for an intersection (overlap) between an axial-aligned bounding 
//          box (AABB) and a triangle.
//
// Using the "Separating-Axis Theorem" to test for intersections between
// a triangle and an axial-aligned bounding box (AABB).
// 1. 3 Axis Planes - x, y, z
// 2. 9 Edge Planes Tests - the 3 edges of the triangle crossed with all 3 axial 
//                          planes (x, y, z)
// 3. 1 Face Plane - the triangle plane (cplane_t plane below)
// Output: false = separating axis (no intersection)
//         true = intersection
//-----------------------------------------------------------------------------
bool IsBoxIntersectingTriangle( const Vector &vecBoxCenter, const Vector &vecBoxExtents,
						        const Vector &v1, const Vector &v2, const Vector &v3,
						        const cplane_t &plane, float flTolerance )
{
	// Test the axial planes (x,y,z) against the min, max of the triangle.
	float flMin, flMax;
	Vector p1, p2, p3;

	// x plane
	p1.x = v1.x - vecBoxCenter.x;
	p2.x = v2.x - vecBoxCenter.x;
	p3.x = v3.x - vecBoxCenter.x;
	FindMinMax( p1.x, p2.x, p3.x, flMin, flMax );
	if ( ( flMin > ( vecBoxExtents.x + flTolerance ) ) || ( flMax < -( vecBoxExtents.x + flTolerance ) ) ) 
		return false; 

	// y plane
	p1.y = v1.y - vecBoxCenter.y;
	p2.y = v2.y - vecBoxCenter.y;
	p3.y = v3.y - vecBoxCenter.y;
	FindMinMax( p1.y, p2.y, p3.y, flMin, flMax );
	if ( ( flMin > ( vecBoxExtents.y + flTolerance ) ) || ( flMax < -( vecBoxExtents.y + flTolerance ) ) ) 
		return false; 

	// z plane
	p1.z = v1.z - vecBoxCenter.z;
	p2.z = v2.z - vecBoxCenter.z;
	p3.z = v3.z - vecBoxCenter.z;
	FindMinMax( p1.z, p2.z, p3.z, flMin, flMax );
	if ( ( flMin > ( vecBoxExtents.z + flTolerance ) ) || ( flMax < -( vecBoxExtents.z + flTolerance ) ) ) 
		return false; 

	// Test the 9 edge cases.
	Vector vecEdge, vecAbsEdge;

	// dimhotepus: The edge axes (axis x edge) are not normalized, so their distances are scaled by
	// the axis length; the tolerance was added unscaled, i.e. a 10 unit edge got 1/10 of the
	// tolerance the axial and face tests used. Scale it per axis (only when non-zero, so the
	// common zero tolerance path is unchanged).
	const auto EdgeTolerances = [flTolerance]( const Vector &edge )
	{
		if ( flTolerance == 0.0f )
			return Vector( 0.0f, 0.0f, 0.0f );
		return Vector(
			flTolerance * sqrtf( edge.y * edge.y + edge.z * edge.z ),    // x axis cross edge
			flTolerance * sqrtf( edge.x * edge.x + edge.z * edge.z ),    // y axis cross edge
			flTolerance * sqrtf( edge.x * edge.x + edge.y * edge.y ) );  // z axis cross edge
	};
	Vector vecTol;

	// edge 0 (cross x,y,z)
	vecEdge = p2 - p1;
	vecTol = EdgeTolerances( vecEdge );
	vecAbsEdge.y = FloatMakePositive( vecEdge.y );
	vecAbsEdge.z = FloatMakePositive( vecEdge.z );
	if ( !AxisTestEdgeCrossX2( vecEdge.z, vecEdge.y, vecAbsEdge.z, vecAbsEdge.y, p1, p3, vecBoxExtents, vecTol.x ) )
		return false; 

	vecAbsEdge.x = FloatMakePositive( vecEdge.x );
	if ( !AxisTestEdgeCrossY2( vecEdge.z, vecEdge.x, vecAbsEdge.z, vecAbsEdge.x, p1, p3, vecBoxExtents, vecTol.y ) )
		return false; 

	if ( !AxisTestEdgeCrossZ1( vecEdge.y, vecEdge.x, vecAbsEdge.y, vecAbsEdge.x, p2, p3, vecBoxExtents, vecTol.z ) )
		return false; 

	// edge 1 (cross x,y,z)
	vecEdge = p3 - p2;
	vecTol = EdgeTolerances( vecEdge );
	vecAbsEdge.y = FloatMakePositive( vecEdge.y );
	vecAbsEdge.z = FloatMakePositive( vecEdge.z );
	if ( !AxisTestEdgeCrossX2( vecEdge.z, vecEdge.y, vecAbsEdge.z, vecAbsEdge.y, p1, p2, vecBoxExtents, vecTol.x ) )
		return false; 

	vecAbsEdge.x = FloatMakePositive( vecEdge.x );
	if ( !AxisTestEdgeCrossY2( vecEdge.z, vecEdge.x, vecAbsEdge.z, vecAbsEdge.x, p1, p2, vecBoxExtents, vecTol.y ) )
		return false; 

	if ( !AxisTestEdgeCrossZ2( vecEdge.y, vecEdge.x, vecAbsEdge.y, vecAbsEdge.x, p1, p3, vecBoxExtents, vecTol.z ) )
		return false; 

	// edge 2 (cross x,y,z)
	vecEdge = p1 - p3;
	vecTol = EdgeTolerances( vecEdge );
	vecAbsEdge.y = FloatMakePositive( vecEdge.y );
	vecAbsEdge.z = FloatMakePositive( vecEdge.z );
	if ( !AxisTestEdgeCrossX3( vecEdge.z, vecEdge.y, vecAbsEdge.z, vecAbsEdge.y, p1, p2, vecBoxExtents, vecTol.x ) )
		return false; 

	vecAbsEdge.x = FloatMakePositive( vecEdge.x );
	if ( !AxisTestEdgeCrossY3( vecEdge.z, vecEdge.x, vecAbsEdge.z, vecAbsEdge.x, p1, p2, vecBoxExtents, vecTol.y ) )
		return false; 

	if ( !AxisTestEdgeCrossZ1( vecEdge.y, vecEdge.x, vecAbsEdge.y, vecAbsEdge.x, p2, p3, vecBoxExtents, vecTol.z ) )
		return false; 

	// Test against the triangle face plane.
	Vector vecMin, vecMax;
	VectorSubtract( vecBoxCenter, vecBoxExtents, vecMin );
	VectorAdd( vecBoxCenter, vecBoxExtents, vecMax );
	if ( BoxOnPlaneSide( vecMin, vecMax, &plane ) != 3 ) 
		return false; 

	return true;
}

//-----------------------------------------------------------------------------
// Closest point on triangle v0 v1 v2 to P (Ericson, Real-Time Collision Detection 5.1.5).
// dimhotepus: Was declared in collisionutils.h but compiled out ("#if 0", "untested"), so any
// use failed to link; the e1 (v0-v2) Voronoi test also had d6 >= 0 instead of d6 <= 0, which
// sent points beyond the v0-v2 edge to the interior formula. Degenerate (zero area) triangles
// fall back to the closest of the three edge points instead of dividing by zero.
//-----------------------------------------------------------------------------
Vector CalcClosestPointOnTriangle( const Vector &P, const Vector &v0, const Vector &v1, const Vector &v2 )
{
	const Vector e0 = v1 - v0;
	const Vector e1 = v2 - v0;
	const Vector p0 = P - v0;

	// voronoi region of v0
	const float d1 = DotProduct( e0, p0 );
	const float d2 = DotProduct( e1, p0 );
	if ( d1 <= 0.0f && d2 <= 0.0f )
		return v0;

	// voronoi region of v1
	const Vector p1 = P - v1;
	const float d3 = DotProduct( e0, p1 );
	const float d4 = DotProduct( e1, p1 );
	if ( d3 >= 0.0f && d4 <= d3 )
		return v1;

	// voronoi region of e0 (v0-v1)
	const float ve2 = d1 * d4 - d3 * d2;
	if ( ve2 <= 0.0f && d1 >= 0.0f && d3 <= 0.0f )
	{
		const float v = d1 / ( d1 - d3 );
		return v0 + v * e0;
	}

	// voronoi region of v2
	const Vector p2 = P - v2;
	const float d5 = DotProduct( e0, p2 );
	const float d6 = DotProduct( e1, p2 );
	if ( d6 >= 0.0f && d5 <= d6 )
		return v2;

	// voronoi region of e1 (v0-v2)
	const float ve1 = d5 * d2 - d1 * d6;
	if ( ve1 <= 0.0f && d2 >= 0.0f && d6 <= 0.0f )
	{
		const float w = d2 / ( d2 - d6 );
		return v0 + w * e1;
	}

	// voronoi region of e2 (v1-v2)
	const float ve0 = d3 * d6 - d5 * d4;
	if ( ve0 <= 0.0f && ( d4 - d3 ) >= 0.0f && ( d5 - d6 ) >= 0.0f )
	{
		const float w = ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) );
		return v1 + w * ( v2 - v1 );
	}

	// voronoi region of v0v1v2 triangle
	const float sum = ve0 + ve1 + ve2;
	if ( !( sum > 0.0f ) )
	{
		// Degenerate triangle: closest point on its edges.
		Vector best, candidate;
		CalcClosestPointOnLineSegment( P, v0, v1, best );
		float bestDistSq = P.DistToSqr( best );
		CalcClosestPointOnLineSegment( P, v1, v2, candidate );
		if ( P.DistToSqr( candidate ) < bestDistSq )
		{
			best = candidate;
			bestDistSq = P.DistToSqr( candidate );
		}
		CalcClosestPointOnLineSegment( P, v2, v0, candidate );
		if ( P.DistToSqr( candidate ) < bestDistSq )
		{
			best = candidate;
		}
		return best;
	}
	const float denom = 1.0f / sum;
	const float v = ve1 * denom;
	const float w = ve2 * denom;
	return v0 + e0 * v + e1 * w;
}


bool OBBHasFullyContainedIntersectionWithQuad( const Vector &vOBBExtent1_Scaled, const Vector &vOBBExtent2_Scaled, const Vector &vOBBExtent3_Scaled, const Vector &ptOBBCenter,
											  const Vector &vQuadNormal, float fQuadPlaneDist, const Vector &ptQuadCenter,
											  const Vector &vQuadExtent1_Normalized, float fQuadExtent1Length, 
											  const Vector &vQuadExtent2_Normalized, float fQuadExtent2Length )
{
	Vector ptOBB[8]; //this specific ordering helps us web out from a point to its 3 connecting points with some bit math (most importantly, no if's)
	ptOBB[0] = ptOBBCenter - vOBBExtent1_Scaled - vOBBExtent2_Scaled - vOBBExtent3_Scaled;
	ptOBB[1] = ptOBBCenter - vOBBExtent1_Scaled - vOBBExtent2_Scaled + vOBBExtent3_Scaled;
	ptOBB[2] = ptOBBCenter - vOBBExtent1_Scaled + vOBBExtent2_Scaled + vOBBExtent3_Scaled;
	ptOBB[3] = ptOBBCenter - vOBBExtent1_Scaled + vOBBExtent2_Scaled - vOBBExtent3_Scaled;
	ptOBB[4] = ptOBBCenter + vOBBExtent1_Scaled - vOBBExtent2_Scaled - vOBBExtent3_Scaled;
	ptOBB[5] = ptOBBCenter + vOBBExtent1_Scaled - vOBBExtent2_Scaled + vOBBExtent3_Scaled;
	ptOBB[6] = ptOBBCenter + vOBBExtent1_Scaled + vOBBExtent2_Scaled + vOBBExtent3_Scaled;
	ptOBB[7] = ptOBBCenter + vOBBExtent1_Scaled + vOBBExtent2_Scaled - vOBBExtent3_Scaled;

	float fDists[8];
	for( int i = 0; i < 8; ++i )
		fDists[i] = vQuadNormal.Dot( ptOBB[i] ) - fQuadPlaneDist;

	int iSides[8];
	int iSideMask = 0;
	for( int i = 0; i < 8; ++i )
	{
		if( fDists[i] > 0.0f )
		{
			iSides[i] = 1;
			iSideMask |= 1;
		}
		else
		{
			iSides[i] = 2;
			iSideMask |= 2;
		}
	}

	if( iSideMask != 3 ) //points reside entirely on one side of the quad's plane
		return false;

	Vector ptPlaneIntersections[12]; //only have 12 lines, can only possibly generate 12 split points
	int iPlaneIntersectionsCount = 0;

	for( int i = 0; i < 8; ++i )
	{
		if( iSides[i] == 2 ) //point behind the plane
		{
			int iAxisCrossings[3];
			iAxisCrossings[0] = i ^ 4; //upper 4 vs lower 4 crosses vOBBExtent1 axis
			iAxisCrossings[1] = ((i + 1) & 3) + (i & 4); //cycle to the next element while staying within the upper 4 or lower 4, this will cross either vOBBExtent2 or vOBBExtent3 axis, we don't care which
			iAxisCrossings[2] = ((i - 1) & 3) + (i & 4); //cylce to the previous element while staying within the upper 4 or lower 4, this will cross the axis iAxisCrossings[1] didn't cross

			for( int j = 0; j != 3; ++j )
			{
				if( iSides[iAxisCrossings[j]] == 1 ) //point in front of the plane
				{
					//line between ptOBB[i] and ptOBB[iAxisCrossings[j]] intersects the plane, generate a point at the intersection for further testing
					float fTotalDist = fDists[iAxisCrossings[j]] - fDists[i]; //remember that fDists[i] is a negative value
					ptPlaneIntersections[iPlaneIntersectionsCount] = (ptOBB[iAxisCrossings[j]] * (-fDists[i]/fTotalDist)) + (ptOBB[i] * (fDists[iAxisCrossings[j]]/fTotalDist));

					Assert( fabs( ptPlaneIntersections[iPlaneIntersectionsCount].Dot( vQuadNormal ) - fQuadPlaneDist ) < 0.1f ); //intersection point is on plane

					++iPlaneIntersectionsCount;
				}
			}
		}
	}

	Assert( iPlaneIntersectionsCount != 0 );

	for( int i = 0; i < iPlaneIntersectionsCount; ++i )
	{
		//these points are guaranteed to be on the plane, now just check to see if they're within the quad's extents
		Vector vToPointFromQuadCenter = ptPlaneIntersections[i] - ptQuadCenter;

		float fExt1Dist = vQuadExtent1_Normalized.Dot( vToPointFromQuadCenter );
		if( fabs( fExt1Dist ) > fQuadExtent1Length )
			return false; //point is outside boundaries

		//vToPointFromQuadCenter -= vQuadExtent1_Normalized * fExt1Dist; //to handle diamond shaped quads

		float fExt2Dist = vQuadExtent2_Normalized.Dot( vToPointFromQuadCenter );
		if( fabs( fExt2Dist ) > fQuadExtent2Length )
			return false; //point is outside boundaries
	}

	return true; //there were lines crossing the quad plane, and every line crossing that plane had its intersection with the plane within the quad's boundaries
}

//-----------------------------------------------------------------------------
// Compute if the Ray intersects the quad plane, and whether the entire
// Ray/Quad intersection is contained within the quad itself
//
// False if no intersection exists, or if part of the intersection is
// outside the quad's extents
//-----------------------------------------------------------------------------
bool RayHasFullyContainedIntersectionWithQuad( const Ray_t &ray,
											  const Vector &vQuadNormal, float fQuadPlaneDist, const Vector &ptQuadCenter,
											  const Vector &vQuadExtent1_Normalized, float fQuadExtent1Length, 
											  const Vector &vQuadExtent2_Normalized, float fQuadExtent2Length )
{
	Vector ptPlaneIntersections[(12 + 12 + 8)]; //absolute max possible: 12 lines to connect the start box, 12 more to connect the end box, 8 to connect the boxes to eachother
	
	//8 points to make an AABB, 8 lines to connect each point from it's start to end point along the ray, 8 possible intersections
	int iPlaneIntersectionsCount = 0;

	if( ray.m_IsRay )
	{
		//just 1 line
		if( ray.m_IsSwept )
		{
			Vector ptEndPoints[2];
			ptEndPoints[0] = ray.m_Start;
			ptEndPoints[1] = ptEndPoints[0] + ray.m_Delta;

			float fDists[2];
			for( int i = 0; i < 2; ++i )
				fDists[i] = vQuadNormal.Dot( ptEndPoints[i] ) - fQuadPlaneDist;
			// dimhotepus: A ray lying in the plane (both distances 0) took 1 / (0 - 0): inf * 0 = NaN
			// points, whose extent checks are all false, so it was always reported as contained.
			// The intersection is the segment itself: test both end points.
			if( fDists[0] == 0.0f && fDists[1] == 0.0f )
			{
				ptPlaneIntersections[0] = ptEndPoints[0];
				ptPlaneIntersections[1] = ptEndPoints[1];
				iPlaneIntersectionsCount = 2;
			}
			else
			{
				int i;
				for( i = 0; i < 2; ++i )
				{
					if( fDists[i] <= 0.0f )
					{
						int j = 1-i;
						if( fDists[j] >= 0.0f )
						{
							float fInvTotalDist = 1.0f / (fDists[j] - fDists[i]); //fDists[i] <= 0, ray is swept so no chance that the denom was 0
							ptPlaneIntersections[0] = (ptEndPoints[i] * (fDists[j] * fInvTotalDist)) - (ptEndPoints[j] * (fDists[i] * fInvTotalDist)); //fDists[i] <= 0
							Assert( fabs( ptPlaneIntersections[iPlaneIntersectionsCount].Dot( vQuadNormal ) - fQuadPlaneDist ) < 0.1f ); //intersection point is on plane
							iPlaneIntersectionsCount = 1;
						}
						else
						{
							return false;
						}
						break;
					}
				}

				if( i == 2 )
					return false;
			}
		}
		else //not swept, so this is actually a point on quad question
		{
			// dimhotepus: Relative to the magnitudes involved (was < 1e-6 absolute, below the
			// rounding error of the dot product beyond ~10 units from the origin).
			const float flScale = Max( Max( 1.0f, fabsf( fQuadPlaneDist ) ),
				Max( Max( fabsf( ray.m_Start.x ), fabsf( ray.m_Start.y ) ), fabsf( ray.m_Start.z ) ) );
			if( fabs( vQuadNormal.Dot( ray.m_Start ) - fQuadPlaneDist ) < 1e-6f * flScale )
			{
				ptPlaneIntersections[0] = ray.m_Start;
				iPlaneIntersectionsCount = 1;
			}
			else
			{
				return false;
			}
		}
	}
	else
	{
		Vector ptEndPoints[2][8];
		//this specific ordering helps us web out from a point to its 3 connecting points with some bit math (most importantly, no if's)
		ptEndPoints[0][0] = ray.m_Start; ptEndPoints[0][0].x -= ray.m_Extents.x; ptEndPoints[0][0].y -= ray.m_Extents.y; ptEndPoints[0][0].z -= ray.m_Extents.z;
		ptEndPoints[0][1] = ray.m_Start; ptEndPoints[0][1].x -= ray.m_Extents.x; ptEndPoints[0][1].y -= ray.m_Extents.y; ptEndPoints[0][1].z += ray.m_Extents.z;
		ptEndPoints[0][2] = ray.m_Start; ptEndPoints[0][2].x -= ray.m_Extents.x; ptEndPoints[0][2].y += ray.m_Extents.y; ptEndPoints[0][2].z += ray.m_Extents.z;
		ptEndPoints[0][3] = ray.m_Start; ptEndPoints[0][3].x -= ray.m_Extents.x; ptEndPoints[0][3].y += ray.m_Extents.y; ptEndPoints[0][3].z -= ray.m_Extents.z;
		ptEndPoints[0][4] = ray.m_Start; ptEndPoints[0][4].x += ray.m_Extents.x; ptEndPoints[0][4].y -= ray.m_Extents.y; ptEndPoints[0][4].z -= ray.m_Extents.z;
		ptEndPoints[0][5] = ray.m_Start; ptEndPoints[0][5].x += ray.m_Extents.x; ptEndPoints[0][5].y -= ray.m_Extents.y; ptEndPoints[0][5].z += ray.m_Extents.z;
		ptEndPoints[0][6] = ray.m_Start; ptEndPoints[0][6].x += ray.m_Extents.x; ptEndPoints[0][6].y += ray.m_Extents.y; ptEndPoints[0][6].z += ray.m_Extents.z;
		ptEndPoints[0][7] = ray.m_Start; ptEndPoints[0][7].x += ray.m_Extents.x; ptEndPoints[0][7].y += ray.m_Extents.y; ptEndPoints[0][7].z -= ray.m_Extents.z;

		float fDists[2][8];
		int iSides[2][8];
		int iSideMask[2] = { 0, 0 };
		for( int i = 0; i < 8; ++i )
		{
			fDists[0][i] = vQuadNormal.Dot( ptEndPoints[0][i] ) - fQuadPlaneDist;
			if( fDists[0][i] > 0.0f )
			{
				iSides[0][i] = 1;
				iSideMask[0] |= 1;
			}
			else
			{
				iSides[0][i] = 2;
				iSideMask[0] |= 2;
			}
		}

		if( ray.m_IsSwept )
		{
			for( int i = 0; i < 8; ++i )
				ptEndPoints[1][i] = ptEndPoints[0][i] + ray.m_Delta;

			for( int i = 0; i < 8; ++i )
			{
				fDists[1][i] = vQuadNormal.Dot( ptEndPoints[1][i] ) - fQuadPlaneDist;
				if( fDists[1][i] > 0.0f )
				{
					iSides[1][i] = 1;
					iSideMask[1] |= 1;
				}
				else
				{
					iSides[1][i] = 2;
					iSideMask[1] |= 2;
				}
			}
		}

		if( (iSideMask[0] | iSideMask[1]) != 3 )
		{
			//Assert( (iSideMask[0] | iSideMask[1]) != 2 );
			return false; //all points resides entirely on one side of the quad
		}


		//generate intersections for boxes split by the plane at either end of the ray
		for( int k = 0; k != 2; ++k )
		{
			if( iSideMask[k] == 3 ) //box is split by the plane
			{
				for( int i = 0; i < 8; ++i )
				{
					if( iSides[k][i] == 2 ) //point behind the plane
					{
						int iAxisCrossings[3];
						iAxisCrossings[0] = i ^ 4; //upper 4 vs lower 4 crosses X axis
						iAxisCrossings[1] = ((i + 1) & 3) + (i & 4); //cycle to the next element while staying within the upper 4 or lower 4, this will cross either Y or Z axis, we don't care which
						iAxisCrossings[2] = ((i - 1) & 3) + (i & 4); //cylce to the previous element while staying within the upper 4 or lower 4, this will cross the axis iAxisCrossings[1] didn't cross

						for( int j = 0; j != 3; ++j )
						{
							if( iSides[k][iAxisCrossings[j]] == 1 ) //point in front of the plane
							{
								//line between ptEndPoints[i] and ptEndPoints[iAxisCrossings[j]] intersects the plane, generate a point at the intersection for further testing
								float fInvTotalDist = 1.0f / (fDists[k][iAxisCrossings[j]] - fDists[k][i]); //remember that fDists[k][i] is a negative value
								ptPlaneIntersections[iPlaneIntersectionsCount] = (ptEndPoints[k][iAxisCrossings[j]] * (-fDists[k][i] * fInvTotalDist)) + (ptEndPoints[k][i] * (fDists[k][iAxisCrossings[j]] * fInvTotalDist));

								Assert( fabs( ptPlaneIntersections[iPlaneIntersectionsCount].Dot( vQuadNormal ) - fQuadPlaneDist ) < 0.1f ); //intersection point is on plane

								++iPlaneIntersectionsCount;
							}
						}
					}
				}
			}
		}		

		if( ray.m_IsSwept )
		{
			for( int i = 0; i < 8; ++i )
			{
				if( iSides[0][i] != iSides[1][i] )
				{
					int iPosSide, iNegSide;
					if( iSides[0][i] == 1 )
					{
						iPosSide = 0;
						iNegSide = 1;
					}
					else
					{
						iPosSide = 1;
						iNegSide = 0;
					}

					Assert( (fDists[iPosSide][i] >= 0.0f) && (fDists[iNegSide][i] <= 0.0f) );

					float fInvTotalDist = 1.0f / (fDists[iPosSide][i] - fDists[iNegSide][i]); //remember that fDists[iNegSide][i] is a negative value
					ptPlaneIntersections[iPlaneIntersectionsCount] = (ptEndPoints[iPosSide][i] * (-fDists[iNegSide][i] * fInvTotalDist)) + (ptEndPoints[iNegSide][i] * (fDists[iPosSide][i] * fInvTotalDist));

					Assert( fabs( ptPlaneIntersections[iPlaneIntersectionsCount].Dot( vQuadNormal ) - fQuadPlaneDist ) < 0.1f ); //intersection point is on plane

					++iPlaneIntersectionsCount;
				}
			}
		}
	}

	//down here, we should simply have a collection of plane intersections, now we see if they reside within the quad
	Assert( iPlaneIntersectionsCount != 0 );

	for( int i = 0; i < iPlaneIntersectionsCount; ++i )
	{
		//these points are guaranteed to be on the plane, now just check to see if they're within the quad's extents
		Vector vToPointFromQuadCenter = ptPlaneIntersections[i] - ptQuadCenter;

		float fExt1Dist = vQuadExtent1_Normalized.Dot( vToPointFromQuadCenter );
		if( fabs( fExt1Dist ) > fQuadExtent1Length )
			return false; //point is outside boundaries

		//vToPointFromQuadCenter -= vQuadExtent1_Normalized * fExt1Dist; //to handle diamond shaped quads

		float fExt2Dist = vQuadExtent2_Normalized.Dot( vToPointFromQuadCenter );
		if( fabs( fExt2Dist ) > fQuadExtent2Length )
			return false; //point is outside boundaries
	}

	return true; //there were lines crossing the quad plane, and every line crossing that plane had its intersection with the plane within the quad's boundaries
}

#endif // !_STATIC_LINKED || _SHARED_LIB
