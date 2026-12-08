//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//=====================================================================================//

#include <halton.h>

HaltonSequenceGenerator_t::HaltonSequenceGenerator_t(int b)
{
	base=b;
	fbase=(float) b;
	seed=1;

}

float HaltonSequenceGenerator_t::GetElement(int elem)
{
	// dimhotepus: Use requested element. It was ignored (seed used instead), so GetElement( n ) returned
	// the current element and NextValue() ( GetElement( seed++ ) ) skipped element 1.
	int tmpseed=elem;
	float ret=0.0;
	float base_inv=1.0f/fbase;
	while(tmpseed)
	{
		int dig=tmpseed % base;
		ret+=((float) dig)*base_inv;
		base_inv/=fbase;
		tmpseed/=base;
	}
	return ret;
}
