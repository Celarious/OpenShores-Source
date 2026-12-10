//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: AnimalClothingFog.v.glsl,v 1.3 2019/10/02 14:53:36 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

#ifndef PER_PIXEL_LIGHTING
#SunLight								// Suns, point light sources.
#endif

uniform float							fogDensity;				// Fog density for exponential fog calculation.
uniform vec4							glowAlpha;				// Glow color added to lit color(rgb). Alpha of vertColor(a).
#ifndef PER_PIXEL_LIGHTING
uniform LightSources					light;					// Light sources.
#endif
uniform mat4							mv;						// Model view matrix.
uniform mat4							p;						// Projection matrix.
uniform mat4							bM[MAX_ANIMAL_BONES];	// 4x4 bone matrices

in vec4									positionShine;			// Incoming vertex location (xyz) and shininess (w).
in vec4									normalReflect;			// Incoming vertex normal (xyz) and reflectiveness (w).
in vec4									boneIndex;
in vec4									boneWeight;

in vec3									texCoordClothing;		// Incoming texture coordinate (xy), texture index (z)
in vec3									texCoordDecalBlendIn;	// Decal tex coord (xy), decal blend (z)
in vec4									dyeColorAlpha;			// Dye color modulates color of this vertex (rgb) and (a) is alpha.

out vec3								dyeColor;
out float								fog;
out vec2								texCoord;				// Outgoing texture coordinate (xy)
out vec3								texCoordDecalBlend;		// Decal tex coord (xy), decal blend (w)
flat out int							texClothingIndex;		// Index of clothing texture applied to this fragment.
#ifdef PER_PIXEL_LIGHTING
out vec4								vertLitScale;
out float								vertLitShininess;
out float								vertLitReflectiveness;
out vec3								vertLitP;
out vec3								vertLitN;
#else
out vec4								vertColor;				// Outgoing vertex color.
#endif

uniform vec4							fogLayerUp;				// Local up unit vector (xyz) and camera altitude MSL (w).
uniform vec4							fogLayerParams;			// Weather fog density (x), top MSL (y), surface intensity (z).

float heightFogOpticalDepth(vec3 eyeVec, float baseDensity)
{
	float dist = length(eyeVec);
	float d = dist * baseDensity;
	if(baseDensity > 0.0 && fogLayerParams.x > 0.0 && fogLayerParams.y > 0.0)
	{
		float hTop = fogLayerParams.y;
		float h0 = fogLayerUp.w;
		float h1 = h0 + dot(eyeVec, fogLayerUp.xyz);
		if(min(h0, h1) < hTop)
		{
			float dh = h1 - h0;
			float t0 = 0.0;
			float t1 = 1.0;
			float ha = h0;
			float hb = h1;
			if(h0 > hTop)
			{
				t0 = (hTop - h0) / dh;
				ha = hTop;
			}
			else if(h1 > hTop)
			{
				t1 = (hTop - h0) / dh;
				hb = hTop;
			}
			float ua = 1.0 - clamp(ha / hTop, 0.0, 1.0);
			float ub = 1.0 - clamp(hb / hTop, 0.0, 1.0);
			d += fogLayerParams.x * dist * max(t1 - t0, 0.0) * (0.5 * (ua + ub));
		}
	}
	return d;
}

void main()
{
	// Project this vertex through the applicable bone matrices.
	vec4 netPosition = vec4(0,0,0,0);
	vec3 netNormal = vec3(0,0,0);
	for(int ib=0; ib<4; ib++)
	{
		if(boneWeight[ib] != 0)
		{
			// Bone weight is not zero.
			// We allow for zero weight because most vertices are affected by only one bone.
			// NOTE: The vertex must reference at least one bone.
			// NOTE: The sum of the bone weights at this vertex must add up to 1.
			int index = int(boneIndex[ib]);
			vec4 bonePosition = bM[index] * vec4(positionShine.xyz,1);

			// Assumes no scaling in matrix, just rotation and translation.
			mat3 rotate = mat3(bM[index]);
			vec3 boneNormal = rotate * normalReflect.xyz;

			// net values are weighted according to bone weights. This calculation
			// assumes all boneWeights at this vertex add up to 1.
			netPosition += boneWeight[ib] * bonePosition;
			netNormal += boneWeight[ib] * boneNormal;
		}
	}

	// Normal is likely to need normalizing after bone projections.
	netNormal = normalize(netNormal);

	// Calculate vertex position in eye space.
	gl_Position = mv * netPosition;

	// Calculate lighting using eye space position and normal.
	vec4 eyeN = normalize(mv * vec4(netNormal, 1) - mv * vec4(0,0,0,1));	// Surface normal in eye space.
#ifdef PER_PIXEL_LIGHTING
	vertLitScale = vec4(1, 1, 1, glowAlpha.a * dyeColorAlpha.a);
	vertLitShininess = positionShine.w;
	vertLitReflectiveness = normalReflect.w;
	vertLitP = gl_Position.xyz;
	vertLitN = eyeN.xyz;
#else
	vertColor = vec4(computeLighting(light, positionShine.w, normalReflect.w, gl_Position.xyz, eyeN.xyz),
			glowAlpha.a * dyeColorAlpha.a);
#endif

	// Pass the unmodified dye color to the fragment shader.
	dyeColor = dyeColorAlpha.rgb;

	// Make it glow and clamp the final result.
#ifndef PER_PIXEL_LIGHTING
	vertColor.rgb = min(vertColor.rgb + glowAlpha.rgb, vec3(1.5, 1.5, 1.5));
#endif

	vec3 fogEyePos = gl_Position.xyz;
	gl_Position = p * gl_Position;

	// Pass unmodified texture coordinates and clothing texture index to fragment shader.
	texCoord = texCoordClothing.xy;	
	texCoordDecalBlend = texCoordDecalBlendIn;
	texClothingIndex = int(texCoordClothing.z);

	// Calculate fog density but save the effect for the fragment program.
	// Fog density value is 1 for full fog, 0 for no fog.
	float d = heightFogOpticalDepth(fogEyePos, fogDensity);
	fog = 1.0 - exp(-d * d);
}
