// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon

uniform sampler2D						texDepth;
uniform vec3							eyePos;
uniform vec3							camF;
uniform vec3							camR;
uniform vec3							camU;
uniform vec2							tanHalf;
uniform vec2							depthP;
uniform vec3							sunPos;
uniform sampler2D						texRing;
uniform float							ringInner;
uniform float							ringOuter;
uniform float							cloudRadius;
uniform float							shadowStrength;

in vec2									vertUV;

out vec4								fragColor;

#DitherFrag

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
	float z = texture(texDepth, vertUV).r;
	if(z >= 1.)
		discard;
	vec3 d = camF + camR*(vertUV.x*2. - 1.)*tanHalf.x + camU*(vertUV.y*2. - 1.)*tanHalf.y;
	float eyeZ = depthP.y/(z*2. - 1. + depthP.x);
	vec3 eyeVec = d*eyeZ;
	float fogVis = shadowFogVis(eyeVec);
	if(fogVis <= .005)
		discard;
	vec3 P = eyePos + eyeVec;
	vec3 L = normalize(sunPos - P);
	vec3 up = normalize(P);
	float mu = max(dot(L, up), .15);
	wxFootFeet = max(eyeZ*.003, 180.);
	vec3 hit = normalize(P + L*((cloudRadius - length(P))/mu));
	float s = dot(L, up) > 0. ? cloudShadowAt(hit) : 0.;
	float ringDark = mix(1., ringOpen(P, L), fogVis);
	fragColor = vec4(vec3(1. - s*shadowStrength*fogVis*smoothstep(0., .12, dot(L, up)))*ringDark + ditherNoise()*1.5, 1.);
}
