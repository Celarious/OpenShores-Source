// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon

uniform float							layer;
uniform float							layerOpacity;
uniform float							ambient;
uniform vec3							sunPos;
uniform vec3							sunColor;
uniform float							sunAtten;
uniform float							sunRadius;
uniform vec3							eyePos;
uniform float							eyeBelow;

in vec3									vertUnit;
in vec3									vertPos;

out vec4								fragColor;

void main()
{
	vec3 unit = normalize(vertUnit);
	vec4 h = hazeAt(unit, layer);
	if(h.a <= .004)
		discard;
	vec3 toEye = eyePos - vertPos;
	float eyeDist = length(toEye);
	float mu = abs(dot(toEye, unit))/eyeDist;
	vec3 lit = vec3(ambient) + labSun(unit, vertPos, sunPos, sunColor, sunAtten, sunRadius, vec3(0.), 0.);
	float a = 1. - exp(-h.a*layerOpacity/max(mu, .2));
	a *= smoothstep(20., 150., eyeDist);

	a *= mix(1., .16, clamp(eyeBelow, 0., 1.));
	fragColor = vec4(clamp(lit, vec3(0.), vec3(1.))*h.rgb, a);
}
