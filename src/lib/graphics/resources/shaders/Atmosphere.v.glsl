//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: Atmosphere.v.glsl,v 1.15 2016/09/09 14:59:15 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// Lighting Structures and Functions

struct SunLight
{
	bool								enabled;        		// 1 if enabled
	float								attenuation;    		// light attenuation
	vec3								color;          		// color of light emitted
	vec3								position;       		// position of light source, center of sun in object space
	float								radius;         		// radius of sun
};

struct LightSources
{
	SunLight							sun0;
	SunLight							sun1;
	SunLight							sun2;
};

void computeSunLight(SunLight sun,
			vec3 P,
			vec3 N,
		out vec4 oDiffuse)
{
	// Compute the diffuse lighting from center of sun.
	vec3 toSun = sun.position - P;
	float distSun = length(toSun);
	vec3 L = toSun/distSun;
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
	oDiffuse = vec4(sun.color,1) * lighting * attenuation;
}

vec4 computeSolarLighting(LightSources light,
			vec3 P,
			vec3 N,
			vec4 materialColor,
			float materialAlpha)
{
	// Get a diffuse contribution from each sun that is enabled.
	vec4 diffuseLight = vec4(0,0,0,0);
	vec4 diffuseSum = vec4(0,0,0,0);

	// Suns
	{
		if(light.sun0.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun0, P, N, diffuseLight);
			diffuseSum += diffuseLight;
		}
		if(light.sun1.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun1, P, N, diffuseLight);
			diffuseSum += diffuseLight;
		}
		if(light.sun2.enabled)
		{
			// This sun light is enabled.
			computeSunLight(light.sun2, P, N, diffuseLight);
			diffuseSum += diffuseLight;
		}
	}

	// Modulate diffuse by material color.
	vec4 color = materialColor * diffuseSum;

	// Calculate final color of lit vertex.
	color.a += materialAlpha;

	// Clamp color values
	return clamp(color, vec4(0,0,0,0), vec4(1,1,1,1));
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

uniform float							atmAlpha;				// Atmosphere minimum alpha factor
uniform vec4							atmColor;				// Atmosphere color.
uniform float							atmRadius;				// Atmosphere radius.
uniform LightSources					light;					// Light sources.
uniform mat4							pmv;					// Projection model view matrix.

in vec3									position;				// Incoming vertex location.

out vec4								vertColor;				// Outgoing vertex color.

uniform vec4 scatterEye; // Camera position in globe space and local air density.
out vec3 viewRay;
flat out mat3 sunDirections;
flat out mat3 scatterColors;

void scatteringSource(SunLight sun, out vec3 direction, out vec3 color)
{
	direction = vec3(0);
	color = vec3(0);
	if(!sun.enabled || scatterEye.w <= 0.0) return;
	vec3 toSun = sun.position - scatterEye.xyz;
	float distanceSquared = max(dot(toSun, toSun), 1.0);
	direction = toSun * inversesqrt(distanceSquared);
	float altitude = dot(normalize(scatterEye.xyz), direction);
	float daylight = smoothstep(-0.035, 0.035, altitude);
	float intensity = 1.0 / max(1.0, sun.attenuation * distanceSquared);
	color = sun.color * (daylight * intensity * clamp(scatterEye.w, 0.0, 1.0));
}

void main()
{
	// Calculate lighting using object space position and normal.
	// The object used with this shader is a globe of unit radius centered at 0,0. That means the incoming vertex locations are
	// also the normals at those vertexes. The atmosphereRadius enables us to calculate the actual size of this globe.
	vec3 posRad = position * atmRadius;
	viewRay = posRad - scatterEye.xyz;
	scatteringSource(light.sun0, sunDirections[0], scatterColors[0]);
	scatteringSource(light.sun1, sunDirections[1], scatterColors[1]);
	scatteringSource(light.sun2, sunDirections[2], scatterColors[2]);
	vertColor = computeSolarLighting(light, posRad, position, atmColor, atmAlpha);

	// Calculate homogeneous vertex position using projection and model view matrices.
	gl_Position = pmv * vec4(posRad, 1);
}
