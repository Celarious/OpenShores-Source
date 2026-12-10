//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: ModelTexColor.f.glsl,v 1.5 2016/08/05 19:57:35 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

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
};

struct LightSources
{
	vec3								ambient;
	vec3								ambientUp;
	PointLight							light[MAX_LIGHTS];
	SunLight							sun0;
	SunLight							sun1;
	SunLight							sun2;
};

#ifdef SHADOWS
#define MAX_SHADOW_BODIES 8
uniform int								shadowBodyCount;
uniform vec4							shadowBody[MAX_SHADOW_BODIES];

float sunUnshadowed(vec3 P, vec3 sunPosition, float sunRadius)
{
	vec3 toSun = sunPosition - P;
	float distSun = max(length(toSun), 1e-6);
	vec3 L = toSun/distSun;
	float angSun = max(sunRadius/distSun, 1e-6);
	float lit = 1.;
	for(int b=0; b<MAX_SHADOW_BODIES; b++)
	{
		if(b >= shadowBodyCount)
			break;
		vec3 toBody = shadowBody[b].xyz - P;
		float distBody = max(length(toBody), 1e-6);
		float along = dot(toBody, L);
		if(along <= 0. || distBody >= distSun)
			continue;
		float angBody = asin(clamp(shadowBody[b].w/distBody, 0., 1.));
		float angBetween = atan(length(cross(toBody, L)), along);
		float covers = min(1., (angBody*angBody)/(angSun*angSun));
		lit *= 1. - covers*(1. - smoothstep(abs(angBody - angSun), angBody + angSun + 1e-6, angBetween));
	}
	return lit;
}

#ifdef SHADOW_MAPS
#define SHADOW_MAP_CASCADES 3
uniform sampler2DArrayShadow			sunShadowMap;
uniform mat4							sunShadowMapMatrix[SHADOW_MAP_CASCADES*2];
uniform vec4							sunShadowMapCascade[SHADOW_MAP_CASCADES*2];
uniform vec3							sunShadowMapDir;
uniform vec3							sunShadowMapDir2;
uniform vec4							sunShadowMapInfo;

float sunShadowMapSample(int k, vec3 P, vec3 N, float slope, out float edge)
{
	vec3 Q = P + N*(sunShadowMapCascade[k].x*(.5 + 2.*slope));
	vec3 c = (sunShadowMapMatrix[k]*vec4(Q, 1.)).xyz;
	vec3 e = abs(c*2. - 1.);
	edge = max(max(e.x, e.y), e.z);
	if(edge >= 1.)
		return 1.;
	float depth = c.z - sunShadowMapCascade[k].y;

	float lit = 0.;
	for(int j=-SHADOW_MAP_PCF; j<=SHADOW_MAP_PCF; j++)
		for(int i=-SHADOW_MAP_PCF; i<=SHADOW_MAP_PCF; i++)
			lit += texture(sunShadowMap, vec4(c.xy + vec2(float(i), float(j))*sunShadowMapInfo.y, float(k), depth));
	return lit/float((2*SHADOW_MAP_PCF + 1)*(2*SHADOW_MAP_PCF + 1));
}

float sunShadowMapLit(vec3 P, vec3 N, vec3 sunPosition)
{
	int count = int(sunShadowMapInfo.x + .5);
	if(count < 1)
		return 1.;
	vec3 L = normalize(sunPosition - P);
	int first = 0;
	if(dot(L, sunShadowMapDir) < .999)
	{
		count = int(sunShadowMapInfo.z + .5);
		if(count < 1 || dot(L, sunShadowMapDir2) < .999)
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
uniform mat3							lightShadowRot[LIGHT_SHADOW_SLOTS];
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
	vec3 v = lightShadowRot[slot]*(Q - lightPosition);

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

	vec3 V = normalize(-P);
	vec3 H = normalize(L + V);

	float lighting = max(0.0, NdotL);
	float specular = (NdotL > 0. && shininess >= 1) ? pow(max(0., dot(N,H)), shininess) : 0.;
	oDiffuse = sun.color * lighting * attenuation;
	oSpecular = sun.color * specular * attenuation;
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

	vec3 V = normalize(-P);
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
			computeSunLight(light.sun0, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
		if(light.sun1.enabled)
		{
			computeSunLight(light.sun1, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
		if(light.sun2.enabled)
		{
			computeSunLight(light.sun2, shininess, P, N, diffuseLight, specularLight);
			diffuseSum += diffuseLight;
			specularSum += specularLight;
		}
	}

	for(int l=0; l<MAX_LIGHTS; l++)
	{
		if(light.light[l].enabled)
		{
			computePointLight(light.light[l], shininess, P, N, diffuseLight, specularLight);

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

	vec3 ambient = mix(light.ambient * .15, light.ambient, (dot(N, light.ambientUp) + 1.)/2.);

	vec3 color = ambient + diffuseSum + specularSum;

	return clamp(color, vec3(0,0,0), vec3(1,1,1));
}

uniform LightSources					light;
uniform vec3							glow;
#endif

uniform sampler2D						texPaletteHigh;			// Palette of textures for various combinations of materials.
uniform sampler2D						texPaletteLow;			// Palette of textures for various combinations of materials.
uniform vec3							fogColor;				// Fog color.
uniform float							fogDensity;				// Fog density for exponential fog calculation.
uniform bool directTexture;
uniform ivec3 directBuildingWindow; // Original effect, near mode, day/powered-night/unpowered-night.
uniform vec4 distantBuildingLight;
uniform int distantBuildingWindows;
const vec3 electricWindowColor = vec3(244./255., 1., 250./255.);
const vec3 candleWindowColor = vec3(1., 147./255., 41./255.) / 3.;

#ifdef PER_PIXEL_LIGHTING
in vec4									vertLitScale;
in float								vertLitShininess;
in vec3									vertLitP;
in vec3									vertLitN;
#else
in vec4									vertColor;				// Incoming fragment color interpolated from the vertex color.
#endif
in vec2									vertTexCoord;			// Incoming texture coordinate (xy)
in vec3									vertFogEyePos;			// Incoming eye-space position for radial per-fragment fog.
flat in float							texTileIndex;			// Texture tile index in the palette. Must not be interpolated.

out vec4								fragColor;				// Outgoing fragment color.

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

vec3 applyFog(vec3 rgb)
{
	if(fogDensity <= 0.0)
		return rgb;
	float fogDist = heightFogOpticalDepth(vertFogEyePos, fogDensity);
	float fogFactor = 1.0 - exp(-fogDist * fogDist);
	return mix(rgb, fogColor, fogFactor);
}

void main()
{
	if(distantBuildingLight.w > 0.)
	{
#ifdef PER_PIXEL_LIGHTING
		fragColor = vertLitScale;
#else
		fragColor = vertColor;
#endif
		if(distantBuildingWindows != 0 && texTileIndex > .5)
		{
			// Filter the pattern down to a faint tint once individual cells are subpixel.
			vec2 footprint = fwidth(vertTexCoord);
			vec2 softness = clamp(footprint, vec2(.001), vec2(.25));
			vec2 cell = floor(vertTexCoord);
			vec2 edge = abs(fract(vertTexCoord) - vec2(.5, .6));
			vec2 halfSize = vec2(.17, .13);
			vec2 pane = 1. - smoothstep(halfSize - softness, halfSize + softness, edge);
			float occupied = step(mod(cell.x * 3. + cell.y * 7., 11.), 6.);
			float glow = mix(pane.x * pane.y * occupied, .055,
				smoothstep(.2, .6, max(footprint.x, footprint.y)));
			vec3 windowColor = distantBuildingWindows == 1 ? electricWindowColor : candleWindowColor;
			fragColor.rgb = mix(fragColor.rgb, windowColor, glow);
		}
		fragColor.rgb = applyFog(fragColor.rgb);
		return;
	}
#ifdef PER_PIXEL_LIGHTING
	vec4 vertColor = vec4(computeLighting(light, vertLitShininess, vertLitP, normalize(vertLitN)), 1) * vertLitScale;
	vertColor.rgb = min(vertColor.rgb + glow, vec3(1.5, 1.5, 1.5));
#endif
	if(directTexture)
	{
		vec4 surface = texture(texPaletteLow, vertTexCoord);
		fragColor = surface * vertColor;
		// Recovered Buildings*Near vertex rule: ordinary windows become
		// transparent with camera proximity; stained glass keeps its effect.
		int effect = directBuildingWindow.x;
		if(directBuildingWindow.y != 0 && effect < 3)
			effect = 0;
		if(surface.a < .91)
		{
			if(effect == 0)
				discard;
			// Recovered BuildingsLights/BuildingsNight fragment colours.
			// Only window pixels bypass surface lighting, without bloom.
			if(directBuildingWindow.z == 1)
			{
				if(effect == 1) fragColor.rgb = vec3(1., 214./255., 170./255.);
				else if(effect == 2) fragColor.rgb = electricWindowColor;
				else if(effect == 3) fragColor.rgb = surface.rgb;
			}
			else if(directBuildingWindow.z == 2)
			{
				if(effect == 1) fragColor.rgb = candleWindowColor;
				else if(effect == 3) fragColor.rgb = surface.rgb / 3.;
			}
		}
		fragColor.a = 1;
		fragColor.rgb = applyFog(fragColor.rgb);
		return;
	}

	// Palette is 16 rows x 8 columns. Total tiles is 16*8 = 128
	vec2 tile;
	tile.x = floor(texTileIndex/16);							// Column index 0..4
	tile.y = floor(texTileIndex - (tile.x * 16));				// Row index 0..15
	tile /= vec2(8, 16);

	vec4 highColor;
	{
		// Use high resolution textures.
		vec2 tertex = tile + vec2(.5/2048., .5/4096.);			// Add 1/2 pixel to avoid seam.

		// Calculate tile texture coords.
		// Limit to 255 pixels of texture to avoid seam.
		vec2 vertTex = min(fract(vertTexCoord.xy) / vec2(8,16), vec2(255./2048., 255./4096.));

		// Convert incoming texture coordinate to a subtile coordinate in the texPaletteHigh texture.
		vec2 terCoord = tertex + vertTex;
		highColor = texture(texPaletteHigh, terCoord);			// Calculate base palette color.
	}

	vec4 lowColor;
	{
		// Use low resolution textures.
		vec2 tertex = tile + vec2(.5/128., .5/256.);			// Add 1/2 pixel to avoid seam.

		// Calculate tile texture coords for multi sampling.
		// Limit to 15 pixels of texture to avoid seam.
		vec2 vertTex = min(fract(vertTexCoord.xy) / vec2(8,16), vec2(15./128., 15./256.));

		// Convert incoming texture coordinate to a subtile coordinate in the texPaletteLow texture.
		vec2 terCoord = tertex + vertTex;
		lowColor = texture(texPaletteLow, terCoord);
	}

	// Combine the low res texture lookup with the high res texture lookup based on depth in the scene.
	fragColor = mix(highColor, lowColor, smoothstep(.9, 1.01, gl_FragCoord.z));

	// Modulate with vertColor for lighting effect.
	fragColor *= vertColor;

	// Calculate fog effect on fragment color but do not modify the alpha using fog.
	// Fog density value is 1 for full fog, 0 for no fog.
	fragColor.rgb = applyFog(fragColor.rgb);
}
