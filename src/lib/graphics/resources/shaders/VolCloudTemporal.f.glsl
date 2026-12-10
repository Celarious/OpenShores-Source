// Copyright (c) 2026 OpenShores

#version 150

uniform sampler2D						texFresh;
uniform sampler2D						texFreshDist;
uniform sampler2D						texHist;
uniform sampler2D						texHistDist;
uniform sampler2D						texDepth;
uniform ivec4							marchGrid;
uniform vec2							marchSize;
uniform vec3							camF;
uniform vec3							camR;
uniform vec3							camU;
uniform vec2							tanHalf;
uniform vec2							depthP;
uniform vec3							eyeShift;
uniform vec3							prevF;
uniform vec3							prevR;
uniform vec3							prevU;
uniform vec2							prevTan;
uniform float							histWeight;

in vec2									vertUV;

out vec4								fragColor;
out vec4								fragDist;

ivec2 freshSize;

vec4 freshAt(ivec2 q)
{
	return texelFetch(texFresh, clamp(q, ivec2(0), freshSize - 1), 0);
}

vec2 freshDistAt(ivec2 q)
{
	return texelFetch(texFreshDist, clamp(q, ivec2(0), freshSize - 1), 0).rg;
}

float sceneGap(float s, float sceneDist)
{
	return abs(log(clamp(s, 1., 1e7)) - log(clamp(sceneDist, 1., 1e7)));
}

void main()
{
	freshSize = textureSize(texFresh, 0);
	ivec2 pix = ivec2(gl_FragCoord.xy);
	vec2 uv = (vec2(pix) + .5)/marchSize;
	vec3 d = normalize(camF + camR*(uv.x*2. - 1.)*tanHalf.x + camU*(uv.y*2. - 1.)*tanHalf.y);
	float sceneDist = 1e7;
	float z = texture(texDepth, uv).r;
	if(z < 1.)
		sceneDist = depthP.y/(z*2. - 1. + depthP.x)/dot(d, camF);

	int stride = max(marchGrid.z, 1);
	ivec2 rel = pix - marchGrid.xy;
	ivec2 q = ivec2(floor(vec2(rel)/float(stride)));
	bool fresh = all(equal(q*stride, rel));
	if(stride == 1)
	{
		fragColor = freshAt(q);
		fragDist = vec4(freshDistAt(q).r, sceneDist, 0., 0.);
		return;
	}

	float logScene = log(clamp(sceneDist, 1., 1e7));
	vec4 s9[9];
	float g9[9];
	vec4 lo = vec4(1e9), hi = vec4(-1e9);
	vec4 nearest = vec4(0.);
	float nearestGap = 1e9, nearestCloud = 1e7, cloudDist = 1e7;
	for(int i=0; i<9; i++)
	{
		ivec2 o = q + ivec2(i - (i/3)*3 - 1, i/3 - 1);
		vec4 s = freshAt(o);
		vec2 sd = freshDistAt(o);
		float g = abs(log(clamp(sd.g, 1., 1e7)) - logScene);
		s9[i] = s;
		g9[i] = g;
		if(i == 4)
			cloudDist = sd.r;
		if(g < nearestGap)
		{
			nearestGap = g;
			nearest = s;
			nearestCloud = sd.r;
		}
		if(g <= .08)
		{
			lo = min(lo, s);
			hi = max(hi, s);
		}
	}
	vec4 cur = s9[4];
	fragDist = vec4(cloudDist, sceneDist, 0., 0.);
	bool matched = nearestGap <= .08;
	if(matched && hi == vec4(0.) && cur == vec4(0.))
	{
		fragColor = vec4(0.);
		return;
	}
	if(!matched)
	{
		lo = vec4(-1e9);
		hi = vec4(1e9);
	}
	vec2 qf = vec2(rel)/float(stride);
	ivec2 q0 = ivec2(floor(qf));
	vec2 f = qf - vec2(q0);
	vec4 bw = vec4((1. - f.x)*(1. - f.y), f.x*(1. - f.y), (1. - f.x)*f.y, f.x*f.y);
	bw *= vec4(g9[4] <= .08, g9[5] <= .08, g9[7] <= .08, g9[8] <= .08);
	float bsum = bw.x + bw.y + bw.z + bw.w;
	vec4 spatial = mix(mix(s9[4], s9[5], f.x), mix(s9[7], s9[8], f.x), f.y);
	if(bsum < .999)
	{
		vec4 alone = matched || sceneDist >= nearestCloud ? nearest : vec4(0.);
		spatial = bsum > 1e-4 ? (s9[4]*bw.x + s9[5]*bw.y + s9[7]*bw.z + s9[8]*bw.w)/bsum : alone;
	}

	float w = histWeight;
	float dist = min(min(cloudDist, sceneDist), 2e6);
	vec3 v = d*dist + eyeShift;
	float pz = dot(v, prevF);
	vec2 puv = vec2(.5);
	if(pz <= 1.)
		w = 0.;
	else
	{
		puv = vec2(dot(v, prevR)/(pz*prevTan.x), dot(v, prevU)/(pz*prevTan.y))*.5 + .5;
		if(puv.x < 0. || puv.x > 1. || puv.y < 0. || puv.y > 1.)
			w = 0.;
	}
	if(w > 0.)
	{
		float histScene = texelFetch(texHistDist, clamp(ivec2(puv*marchSize), ivec2(0), ivec2(marchSize) - 1), 0).g;
		bool skyNow = sceneDist >= 1e6, skyThen = histScene >= 1e6;
		if(skyNow != skyThen)
			w = 0.;
		else if(!skyNow && abs(log(max(length(d*sceneDist + eyeShift), 1.)) - log(max(histScene, 1.))) > .08)
			w = 0.;
	}
	vec4 hist = clamp(texture(texHist, puv), lo, hi);
	if(fresh)
		fragColor = mix(cur, hist, w*.5);
	else
		fragColor = w > 0. ? hist : spatial;
}
