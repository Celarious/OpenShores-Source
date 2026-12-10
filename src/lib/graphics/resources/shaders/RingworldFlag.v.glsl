//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: RingworldFlag.v.glsl,v 1.12 2017/12/12 00:12:20 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

#ifndef PER_PIXEL_LIGHTING
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// Lighting Structures and Functions

// Defines a point light that shines in all direction and spot lights that are
// confined to a direction and cone of dispersion.
struct PointLight
{
	bool								enabled;			// 1 if enabled
	float								kL;					// Linear light attenuation
	float								kQ;					// Quadratic light attenuation
	vec3								color;				// color of light emitted
	vec3								position;			// position of light source

	// Spot light values define a cone of dispersion for the light. If not a spot light, the light is emitted in all directions.
	float								cosOuterCone;		// outer light cone for spot lights, -1 = full, no cone
	float								cosInnerCone;		// inner light cone for spot lights
	vec3								direction;			// direction to point spot light
};

struct SunLight
{
	bool								enabled;        		// 1 if enabled
	float								attenuation;    		// light attenuation
	vec3								color;          		// color of light emitted
	vec3								position;       		// position of light source, center of sun in object space
	float								radius;         		// radius of sun
	float								shadowAngle;			// angle of rotation of shadow panel
	float								shadowCount;			// shadow panels in circle
	vec3								shadowXVec;       		// X vector of sun plane for shadow panel calcs
	vec3								shadowYVec;       		// Y vector of sun plane for shadow panel calcs
};

struct LightSources
{
	vec3								ambient;				// Color/intensity of ambient lighting.
	vec3								ambientUp;				// Up vector in eye space for spherical ambient lighting calc.
	vec3								globeP;					// Globe position in eye space for sun over-the-horizon calc.
	PointLight							light[MAX_LIGHTS];
	SunLight							sun0;
	SunLight							sun1;
	SunLight							sun2;
};

void computeSunLight(SunLight sun,
			vec3 P,
			vec3 N,
			vec3 globeP,				// position of globe
		out vec3 oDiffuse)
{
	// Compute the diffuse lighting from center of sun.
	vec3 toSun = sun.position - P;
	float distSun = length(toSun);
	vec3 L = toSun/distSun;										// Unit vector from P pointing toward the light.
	float NdotL = dot(N, L);

	// Compute attenuation.
	float attenuation = 1 / (sun.attenuation * pow(distSun,2));

	// Account for radius of solar disk.
	float diskang = atan(sun.radius, distSun);
	float sunang = acos(clamp(NdotL, -1., 1.));
	float rd1 = cos(sunang + diskang);
	float rd2 = cos(sunang - diskang);
	NdotL = max(rd1, NdotL);
	NdotL = max(rd2, NdotL);

	// Compute final diffuse lighting result.
	float lighting = max(0.0, NdotL);
	oDiffuse = sun.color * lighting * attenuation;

	// Modulate result by shadow square effect.
	if(sun.shadowCount > 0.)
	{
		vec3 Ps = P - sun.position;								// Position relative to the sun.
		float sunx = dot(Ps, sun.shadowXVec);
		float suny = dot(Ps, sun.shadowYVec);
		float ang = atan(suny, sunx) - sun.shadowAngle;			// Angle between P and shadow square in plane of sun
		float sunlight = sin(ang * sun.shadowCount) * 2.;
		sunlight = clamp(sunlight, 0, 1);						// Prevent negative or excess sunlight.
		oDiffuse *= sunlight;
	}
}

void computePointLight(PointLight light,
			vec3 P,
			vec3 N,
		out vec3 oDiffuse)
{
	// Compute the diffuse lighting from the point light source.
	vec3 toLight = light.position - P;
	float distLight = length(toLight);
	vec3 L = toLight/distLight;									// Unit vector from P pointing toward the light.
	float NdotL = dot(N, L);

	// Compute attenuation.
	float attenuation = (1 / (light.kL*distLight + light.kQ*pow(distLight,2)));

	// Compute final diffuse lighting results.
	float lighting = max(0.0, NdotL);
	oDiffuse = light.color * lighting * attenuation;
}

vec3 computeLighting(LightSources light,
			vec3 P,
			vec3 N)
{
	// Get a diffuse contribution from each sun that is enabled.
	vec3 diffuseLight = vec3(0,0,0);
	vec3 diffuseSum = vec3(0,0,0);

	// Suns
	{
		if(light.sun0.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun0, P, N, light.globeP, diffuseLight);
			diffuseSum += diffuseLight;
		}
		if(light.sun1.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun1, P, N, light.globeP, diffuseLight);
			diffuseSum += diffuseLight;
		}
		if(light.sun2.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun2, P, N, light.globeP, diffuseLight);
			diffuseSum += diffuseLight;
		}
	}

	// Point lights
	for(int l=0; l<MAX_LIGHTS; l++)
	{
		if(light.light[l].enabled)
		{
			// This other light is enabled.
			// Compute general lighting contribution.
			computePointLight(light.light[l], P, N, diffuseLight);

			// Compute spotlight effect.
			if(light.light[l].cosOuterCone > -1 || light.light[l].cosInnerCone > -1)
			{
				vec3 Vs = normalize(P - light.light[l].position);
				float cosDirection = dot(Vs, light.light[l].direction);
				float spotEffect = smoothstep(light.light[l].cosOuterCone, light.light[l].cosInnerCone, cosDirection);
				diffuseLight *= spotEffect;
			}

			diffuseSum += diffuseLight;
		}
	}

	// Calculate spherical ambient lighting that drops off to zero.
	//vec3 ambient = light.ambient * (dot(N, light.ambientUp) + 1)/2;

	// Calculate spherical ambient lighting that drops off to 20% the ambient light value.
	vec3 ambient = mix(light.ambient * .15, light.ambient, (dot(N, light.ambientUp) + 1.)/2.);

	// Calculate final color of lit vertex.
	vec3 color = ambient + diffuseSum;

	// Clamp color values
	return clamp(color, vec3(0,0,0), vec3(1,1,1));
}
#endif

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

uniform float							fogDensity;				// Fog density for exponential fog calculation.
#ifndef PER_PIXEL_LIGHTING
uniform LightSources					light;					// Light sources.
#endif
uniform mat4							mv;						// Model view matrix.
uniform mat4							p;						// Projection matrix.
uniform vec2							wind;					// Wind force(x) [0..1] and period(y) [0..1]

in vec3									normal;					// Incoming vertex normal(xyz)
in vec3									position;				// Incoming vertex location(xyz)
in vec4									texCoordWave;			// Incoming surface texture coordinate(xy), wave effect(zw)

#ifdef PER_PIXEL_LIGHTING
out vec4								vertLitScale;
out vec3								vertLitP;
out vec3								vertLitN;
#else
out vec4								vertColor;				// Outgoing vertex color.
#endif
out float								vertFog;				// Outgoing fog density
out vec2								vertTexCoord;			// Outgoing texture coordinate(xy)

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
	// Apply the effects of wind before moving the vertex into position.
	vec3 wavePos;
	wavePos.x = position.x*.05 + position.x*.95*wind.x;
	wavePos.y = position.y + (1-wind.x) * texCoordWave.z * wind.y;	// Wavier in light wind.
	wavePos.z = position.z - (1-wind.x) * position.x/2.;		// Drop in light wind.

	// Rotate the surface normal.
	float rotN = texCoordWave.w * wind.y;
	float c = cos(rotN);
	float s = sin(rotN);
	vec3 waveN;
	waveN.x = c*normal.x + -s*normal.y;
	waveN.y = s*normal.x + c*normal.y;
	waveN.z = normal.z;

	gl_Position = mv * vec4(wavePos, 1);

	// Calculate lighting using eye space position and normal.
	vec4 eyeN = normalize(mv * vec4(waveN, 1) - mv * vec4(0,0,0,1));	// Surface normal in eye space.
#ifdef PER_PIXEL_LIGHTING
	vertLitScale = vec4(1, 1, 1, 1);
	vertLitP = gl_Position.xyz;
	vertLitN = eyeN.xyz;
#else
	vertColor = vec4(computeLighting(light, gl_Position.xyz, eyeN.xyz), 1);
#endif

	vec3 fogEyePos = gl_Position.xyz;
	gl_Position = p * gl_Position;

	vertTexCoord = texCoordWave.xy;							// Pass unmodified texture coordinate to the fragment shader.

	// Calculate fog density but save the effect for the fragment program.
	// Fog density value is 1 for full fog, 0 for no fog.
	float d = heightFogOpticalDepth(fogEyePos, fogDensity);
	vertFog = 1.0 - exp(-d * d);
}
