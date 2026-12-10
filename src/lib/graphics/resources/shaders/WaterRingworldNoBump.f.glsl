//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: WaterRingworldNoBump.f.glsl,v 1.4 2019/05/03 00:40:24 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 140

#ifdef PER_PIXEL_LIGHTING

struct PointLight
{
	bool								enabled;
	float								kL;
	float								kQ;
	vec3								color;
	vec3								position;

	float								cosOuterCone;
	float								cosInnerCone;
	vec3								direction;
};

struct SunLight
{
	bool								enabled;
	float								attenuation;
	vec3								color;
	vec3								position;
	float								radius;
	float								shadowAngle;
	float								shadowCount;
	vec3								shadowXVec;
	vec3								shadowYVec;
};

struct LightSources
{
	float								ambient;
	vec3								eyeLocation;
	PointLight							light[MAX_LIGHTS];
	SunLight							sun0;
	SunLight							sun1;
	SunLight							sun2;
};

#ifdef SHADOWS
#define MAX_SHADOW_BODIES 8
uniform int								shadowBodyLocalCount;
uniform vec4							shadowBodyLocal[MAX_SHADOW_BODIES];

float sunUnshadowed(vec3 P, vec3 sunPosition, float sunRadius)
{
	vec3 toSun = sunPosition - P;
	float distSun = max(length(toSun), 1e-6);
	vec3 L = toSun/distSun;
	float angSun = max(sunRadius/distSun, 1e-6);
	float lit = 1.;
	for(int b=0; b<MAX_SHADOW_BODIES; b++)
	{
		if(b >= shadowBodyLocalCount)
			break;
		vec3 toBody = shadowBodyLocal[b].xyz - P;
		float distBody = max(length(toBody), 1e-6);
		float along = dot(toBody, L);
		if(along <= 0. || distBody >= distSun)
			continue;
		float angBody = asin(clamp(shadowBodyLocal[b].w/distBody, 0., 1.));
		float angBetween = atan(length(cross(toBody, L)), along);
		float covers = min(1., (angBody*angBody)/(angSun*angSun));
		lit *= 1. - covers*(1. - smoothstep(abs(angBody - angSun), angBody + angSun + 1e-6, angBetween));
	}
	return lit;
}

#ifdef SHADOW_MAPS
#define SHADOW_MAP_CASCADES 3
uniform sampler2DArrayShadow			sunShadowMap;
uniform mat4							sunShadowMapMatrixLocal[SHADOW_MAP_CASCADES*2];
uniform vec4							sunShadowMapCascadeLocal[SHADOW_MAP_CASCADES*2];
uniform vec3							sunShadowMapDirLocal;
uniform vec3							sunShadowMapDir2Local;
uniform vec4							sunShadowMapInfoLocal;

float sunShadowMapSample(int k, vec3 P, vec3 N, float slope, out float edge)
{
	vec3 Q = P + N*(sunShadowMapCascadeLocal[k].x*(.5 + 2.*slope));
	vec3 c = (sunShadowMapMatrixLocal[k]*vec4(Q, 1.)).xyz;
	vec3 e = abs(c*2. - 1.);
	edge = max(max(e.x, e.y), e.z);
	if(edge >= 1.)
		return 1.;
	float depth = c.z - sunShadowMapCascadeLocal[k].y;

	float lit = 0.;
	for(int j=-SHADOW_MAP_PCF; j<=SHADOW_MAP_PCF; j++)
		for(int i=-SHADOW_MAP_PCF; i<=SHADOW_MAP_PCF; i++)
			lit += texture(sunShadowMap, vec4(c.xy + vec2(float(i), float(j))*sunShadowMapInfoLocal.y, float(k), depth));
	return lit/float((2*SHADOW_MAP_PCF + 1)*(2*SHADOW_MAP_PCF + 1));
}

float sunShadowMapLit(vec3 P, vec3 N, vec3 sunPosition)
{
	int count = int(sunShadowMapInfoLocal.x + .5);
	if(count < 1)
		return 1.;
	vec3 L = normalize(sunPosition - P);
	int first = 0;
	if(dot(L, sunShadowMapDirLocal) < .999)
	{
		count = int(sunShadowMapInfoLocal.z + .5);
		if(count < 1 || dot(L, sunShadowMapDir2Local) < .999)
			return 1.;
		first = SHADOW_MAP_CASCADES;
	}
	float NdotL = dot(N, L);
	if(NdotL <= 0.)
		return 1.;
	float slope = sqrt(max(0., 1. - NdotL*NdotL));

	for(int k=0; k<SHADOW_MAP_CASCADES; k++)
	{
		if(k >= count)
			break;
		float edge;
		float lit = sunShadowMapSample(first + k, P, N, slope, edge);
		if(edge >= 1.)
			continue;
		float blend = smoothstep(.8, 1., edge);
		if(blend <= 0.)
			return lit;
		float next = 1.;
		if(k + 1 < count)
		{
			float nextEdge;
			next = sunShadowMapSample(first + k + 1, P, N, slope, nextEdge);
		}
		return mix(lit, next, blend);
	}
	return 1.;
}
#endif
#ifdef LIGHT_SHADOW_MAPS
#define LIGHT_SHADOW_SLOTS 4
uniform sampler2DArrayShadow			lightShadowMap;
uniform float							lightShadowOf[MAX_LIGHTS];
uniform mat3							lightShadowRotLocal[LIGHT_SHADOW_SLOTS];
uniform vec4							lightShadowInfo[LIGHT_SHADOW_SLOTS];
uniform vec4							lightShadowParams;

float lightShadowLit(int l, vec3 P, vec3 N, vec3 lightPosition)
{
	float s = lightShadowOf[l];
	if(s < -.5 || s + .5 >= lightShadowParams.x)
		return 1.;
	int slot = int(s + .5);
	vec4 info = lightShadowInfo[slot];
	vec3 toLight = lightPosition - P;
	float dist = max(length(toLight), 1e-6);
	float NdotL = dot(N, toLight)/dist;
	if(NdotL <= 0.)
		return 1.;
	float slope = sqrt(max(0., 1. - NdotL*NdotL));

	vec3 Q = P + N*(dist*lightShadowParams.y*(1. + 2.*slope));
	vec3 v = lightShadowRotLocal[slot]*(Q - lightPosition);

	vec3 a = abs(v);
	float m;
	float face;
	vec2 across;
	if(a.x >= a.y && a.x >= a.z)
	{
		m = a.x;
		face = v.x > 0. ? 0. : 1.;
		across = v.yz;
	}
	else if(a.y >= a.z)
	{
		m = a.y;
		face = v.y > 0. ? 2. : 3.;
		across = v.xz;
	}
	else
	{
		m = a.z;
		face = v.z > 0. ? 4. : 5.;
		across = v.xy;
	}
	if(info.y > .5 && face != 4.)
		return 1.;
	if(m <= info.z || m >= info.w)
		return 1.;
	vec2 c = across/(m*lightShadowParams.w)*.5 + .5;
	float nearer = max(info.z, m*.985 - .03);
	float depth = ((info.w + info.z) - 2.*info.w*info.z/nearer)/(info.w - info.z)*.5 + .5;

	float lit = 0.;
	for(int j=-SHADOW_MAP_PCF; j<=SHADOW_MAP_PCF; j++)
		for(int i=-SHADOW_MAP_PCF; i<=SHADOW_MAP_PCF; i++)
			lit += texture(lightShadowMap, vec4(c + vec2(float(i), float(j))*lightShadowParams.z, info.x + face, depth));
	return lit/float((2*SHADOW_MAP_PCF + 1)*(2*SHADOW_MAP_PCF + 1));
}
#endif
#endif

void computeSunLight(SunLight sun,
			vec3 eyeP,
			float shininess,
			vec3 P,
			vec3 N,
		out vec3 oDiffuse,
		out vec3 oSpecular)
{
	vec3 toSun = sun.position - P;
	float distSun = length(toSun);
	vec3 L = toSun/distSun;
	float NdotL = dot(N, L);

	float attenuation = 1 / (sun.attenuation * pow(distSun,2));

	float diskang = atan(sun.radius, distSun);
	float sunang = acos(clamp(NdotL, -1., 1.));
	float rd1 = cos(sunang + diskang);
	float rd2 = cos(sunang - diskang);
	NdotL = max(rd1, NdotL);
	NdotL = max(rd2, NdotL);

	vec3 V = normalize(eyeP - P);
	vec3 H = normalize(L + V);

	float lighting = max(0.0, NdotL);
	float specular = (NdotL > 0. && shininess >= 1) ? pow(max(0., dot(N,H)), shininess) : 0.;
	oDiffuse = sun.color * lighting * attenuation;
	oSpecular = sun.color * specular * attenuation;

	if(sun.shadowCount > 0.)
	{
		vec3 Ps = P - sun.position;
		float sunx = dot(Ps, sun.shadowXVec);
		float suny = dot(Ps, sun.shadowYVec);
		float ang = atan(suny, sunx) - sun.shadowAngle;
		float sunlight = sin(ang * sun.shadowCount) * 2.;
		sunlight = clamp(sunlight, 0, 1);
		oDiffuse *= sunlight;
		oSpecular *= sunlight;
	}
#ifdef SHADOWS

	float unshadowed = sunUnshadowed(P, sun.position, sun.radius);
#ifdef SHADOW_MAPS
	float mapLit = sunShadowMapLit(P, N, sun.position);
#else
	float mapLit = 1.;
#endif
#ifdef SHADOWS_DEBUG
	oDiffuse = mix(vec3(.7, 0., .7), oDiffuse, unshadowed);
	oDiffuse = mix(vec3(0., .6, .7), oDiffuse, mapLit);
#else
	oDiffuse *= unshadowed*mapLit;
#endif
	oSpecular *= unshadowed*mapLit;
#endif
}

void computePointLight(PointLight light,
			vec3 eyeP,
			float shininess,
			vec3 P,
			vec3 N,
		out vec3 oDiffuse,
		out vec3 oSpecular)
{
	vec3 toLight = light.position - P;
	float distLight = length(toLight);
	vec3 L = toLight/distLight;
	float NdotL = dot(N, L);

	float attenuation = (1 / (light.kL*distLight + light.kQ*pow(distLight,2)));

	vec3 V = normalize(eyeP - P);
	vec3 H = normalize(L + V);

	float lighting = max(0.0, NdotL);
	float specular = (NdotL > 0. && shininess >= 1) ? pow(max(0., dot(N,H)), shininess) : 0.;
	oDiffuse = light.color * lighting * attenuation;
	oSpecular = light.color * specular * attenuation;
}

vec3 computeLighting(LightSources light,
			float shininess,
			vec3 P,
			vec3 N)
{
	vec3 diffuseLight = vec3(0,0,0);
	vec3 diffuseSum = vec3(0,0,0);
	vec3 specularLight = vec3(0,0,0);
	vec3 specularSum = vec3(0,0,0);

	{
		if(light.sun0.enabled)
		{
			computeSunLight(light.sun0, light.eyeLocation, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
		if(light.sun1.enabled)
		{
			computeSunLight(light.sun1, light.eyeLocation, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
		if(light.sun2.enabled)
		{
			computeSunLight(light.sun2, light.eyeLocation, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
	}

	for(int l=0; l<MAX_LIGHTS; l++)
	{
		if(light.light[l].enabled)
		{
			computePointLight(light.light[l], light.eyeLocation, shininess, P, N, diffuseLight, specularLight);

			if(light.light[l].cosOuterCone > -1 || light.light[l].cosInnerCone > -1)
			{
				vec3 Vs = normalize(P - light.light[l].position);
				float cosDirection = dot(Vs, light.light[l].direction);
				float spotEffect = smoothstep(light.light[l].cosOuterCone, light.light[l].cosInnerCone, cosDirection);
				diffuseLight *= spotEffect;
				specularLight *= spotEffect;
			}

#ifdef LIGHT_SHADOW_MAPS
			{
				float lightLit = lightShadowLit(l, P, N, light.light[l].position);
				diffuseLight *= lightLit;
				specularLight *= lightLit;
			}
#endif
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
	}

	vec3 color = vec3(light.ambient,light.ambient,light.ambient) + diffuseSum + specularSum;

	return clamp(color, vec3(0,0,0), vec3(1,1,1));
}

uniform LightSources					light;
#endif

uniform vec3							clipCenter;				// Clip center in ringworld section space.
uniform float							clipDist;				// Clip distance. Fragments within this distance are discarded.
uniform vec3							fogColor;				// Fog color
uniform float							fogDensity;				// Fog density for exponential fog calculation.
uniform float							opacity;				// Opacity of water
uniform sampler2D						tex;					// Texture.

#ifdef PER_PIXEL_LIGHTING
in vec4									vertLitScale;
in vec3									vertLitP;
in vec3									vertLitN;
#else
in vec4									vertColor;				// Incoming fragment color interpolated from the vertex color.
#endif
in vec3									vertTexCoordFog;		// Incoming texture coordinate (xy) and fog density (z).
in vec4									vertTexCoord2;			// Incoming texture coordinate.
in vec3									vertPos;				// Vertex position in ringworld section space.

out vec4								fragColor;				// Outgoing fragment color.

in vec3									vertFogEyePos;			// Incoming eye-space position for radial per-fragment fog.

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
	// Blend out pixels that are over the center area.
	float clipAlpha;
	if(clipDist > 0)
	{
		float l = length(vertPos - clipCenter);
		if(l < clipDist)
		{
			l /= clipDist;	// 0 at center, 1 at radius
			l = 1 - l;		// 1 at center, 0 at radius
			l *= 2;
			if(l >= 1)
				discard;
			clipAlpha = cos(l * 3.14159/2);
		}
		else
			clipAlpha = 1;
	}
	else
		clipAlpha = 1;

#ifdef PER_PIXEL_LIGHTING
	vec4 vertColor = vec4(computeLighting(light, 150., vertLitP, normalize(vertLitN)), 1) * vertLitScale;
#endif
	fragColor = vec4((texture(tex, vertTexCoordFog.xy).rgb +
				texture(tex, vertTexCoord2.xy).rgb +
				texture(tex, vertTexCoord2.zw).rgb) / 6, opacity) * vertColor;

	// Calculate fog effect on fragment color that increases alpha with fog density.
	// Fog density value is 1 for full fog, 0 for no fog.
	float fogDist = heightFogOpticalDepth(vertFogEyePos, fogDensity);
	float fogFactor = 1.0 - exp(-fogDist * fogDist);
	fragColor = mix(fragColor, vec4(fogColor, 1.0), fogFactor);
	fragColor.a *= clipAlpha;
}
