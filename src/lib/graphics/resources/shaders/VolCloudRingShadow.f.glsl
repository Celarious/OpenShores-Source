// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon
#VolCloudRing

uniform sampler2D						texDepth;
uniform vec3							eyePos;
uniform vec3							camF;
uniform vec3							camR;
uniform vec3							camU;
uniform vec2							tanHalf;
uniform vec2							depthP;
uniform float							shadowStrength;

in vec2									vertUV;

out vec4								fragColor;

#DitherFrag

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
	vec3 L = normalize(ringSun - P);
	wxFootFeet = max(eyeZ*.002, 60.);
	float tau = 0.;
	for(int i=0; i<3; i++)
	{
		float hn, storm;
		float alt = ringLayerAlt + ringLift*(.15 + float(i)*.4) - ringAlt(P);
		tau += ringDensity(P + L*alt, false, hn, storm);
	}
	float s = (1. - exp(-tau*2.2))*(1. - smoothstep(50000., 110000., eyeZ));
	fragColor = vec4(vec3(1. - s*shadowStrength*fogVis) + ditherNoise()*1.5, 1.);
}
