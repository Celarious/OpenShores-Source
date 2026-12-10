// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon

uniform vec4							atmosphereColor;
uniform sampler2D						texPlanet;
uniform vec4							cloudColor;
uniform float							ambient;
uniform vec3							sunPos;
uniform sampler2D						texRing;
uniform float							ringInner;
uniform float							ringOuter;
uniform vec3							sunColor;
uniform vec3							sunsetColor;
uniform float							sunAtten;
uniform float							sunRadius;
uniform vec3							eyePos;
uniform float							surfRadius;
uniform int								labLava;
uniform float							farFade;
uniform int								farOverlay;
uniform sampler2D						texDepth;
uniform vec2							depthP;
uniform float							atmFar;
uniform int								flashCount;
uniform vec4							flashP[8];
uniform float							flashRadius;

in vec3									vertUnit;
in vec2									vertTexCoord;

out vec4								fragColor;

float ringOpen(vec3 P, vec3 L)
{
	if(ringOuter <= 0. || abs(L.z) < 1e-4)
		return 1.;
	float along = -P.z/L.z;
	if(along <= 0.)
		return 1.;
	float x = (length((P + L*along).xy) - ringInner)/(ringOuter - ringInner);
	if(x <= 0. || x >= 1.)
		return 1.;
	return 1. - texture(texRing, vec2(x, .5)).a*.82;
}

void main()
{
	vec3 unit = normalize(vertUnit);
	vec3 P = unit*surfRadius;
	vec3 L = normalize(sunPos - P);
	vec3 toEye = eyePos - P;
	float mu = max(dot(normalize(toEye), unit), .08);

	vec3 lit = vec3(ambient) + labSun(unit, P, sunPos, sunColor, sunAtten, sunRadius, vec3(0.), 0.);
	lit = clamp(lit, vec3(0.), vec3(1.))*mix(1., ringOpen(P, L), .9);

	vec4 tex = texture(texPlanet, vertTexCoord + vec2(.5, 0.));
	float shadow = 0.;
	{
		float up = max(dot(L, unit), .15);
		vec3 q = normalize(unit + (L - unit*dot(L, unit))*(.06/up));
		shadow = cloudShadowAt(q)*.7;
	}
	vec3 surf = tex.rgb*mix(lit, vec3(ambient), shadow);
	if(labLava != 0)
		surf += tex.rgb*(1. - tex.a);
	vec3 atm = atmosphereColor.rgb*lit;
	vec3 col = mix(surf, atm, atmosphereColor.a*atmFar);

	if(labLevel2 != 0)
	{
		for(int i=0; i<2; i++)
		{
			vec4 h = hazeAt(unit, float(i));
			float a = 1. - exp(-h.a*1.1/mu);
			col = mix(col, lit*h.rgb, a);
		}
	}

	Column c = cloudColumn(unit, .7, -9.);
	float thick = max(c.top - c.base, 0.);
	if(thick > 0.)
	{
		float e = max(c.edge, .14);
		float a = smoothstep(0., e, thick);
		float op = a*(1. - exp(-thick*2.8/mu - .6));
		vec3 tang = L - unit*dot(L, unit);
		Column s = cloudColumn(normalize(unit + tang*.022), 0., -9.);
		float occl = 1. - .5*smoothstep(0., .5, s.top - c.top*.8);
		float rel = .82 + .3*min(thick, 1.);
		vec3 sunlit = labSun(unit, P, sunPos, sunColor, sunAtten, sunRadius, sunsetColor, .35);
		vec3 cl = clamp(vec3(ambient) + sunlit*rel*occl, vec3(0.), vec3(1.15))*cloudColor.rgb;
		for(int i=0; i<flashCount; i++)
		{
			float d = 1. - dot(unit, flashP[i].xyz);
			cl += vec3(.75, .8, 1.)*exp(-d/flashRadius)*flashP[i].w*.6;
		}
		col = mix(col, cl, op);
	}
	{
		float airy = min(atmosphereColor.a*6., 1.);
		float facing = dot(normalize(toEye), unit);
		float rim = pow(1. - max(facing, 0.), 3.5);
		float sunUp = dot(L, unit);
		float dusk = exp(-sunUp*sunUp/.017);
		col += atmosphereColor.rgb*rim*smoothstep(-.12, .25, sunUp)*.55*airy;
		col += vec3(1., .42, .16)*dusk*(.16 + rim*.34)*airy;
	}
	if(farOverlay != 0)
	{
		float sceneZ = depthP.y/(texelFetch(texDepth, ivec2(gl_FragCoord.xy), 0).r*2. - 1. + depthP.x);
		float myZ = depthP.y/(gl_FragCoord.z*2. - 1. + depthP.x);
		if(sceneZ < myZ - 2500. - myZ*myZ*2.4e-7/abs(depthP.y))
			discard;
	}
	fragColor = vec4(col, farFade);
}
