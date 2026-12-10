// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon
#VolCloudAir
#VolCloudGlobeSide

const float SIGMA = 1./42.;

#VolCloudLight

uniform sampler2D						texDepth;
uniform sampler2D						texBlue;
uniform int								volFlags;
uniform vec3							eyePos;
uniform vec3							camF;
uniform vec3							camR;
uniform vec3							camU;
uniform vec2							tanHalf;
uniform vec2							depthP;
uniform float							pixelAngle;
uniform float							layerRadius;
uniform float							liftFeet;
uniform vec2							slab;
uniform int								deckSplit;
uniform int								volSamples;
uniform int								frameIndex;
uniform int								flashCount;
uniform vec4							flashP[8];
uniform float							flashRadius;

in vec2									vertUV;

out vec4								fragColor;
out vec4								fragDist;

uniform ivec4							marchGrid;
uniform vec2							marchSize;
uniform int								marchFast;

bool clearColumn = false;

float remap(float x, float a, float b)
{
	return clamp((x - a)/max(b - a, 1e-4), 0., 1.);
}

float density(vec3 p, bool detail, out float hn, out float storm)
{
	float r = length(p);
	vec3 unit = p/r;
	float h = (r - layerRadius)/liftFeet;
	hn = 0.;
	storm = 0.;
	clearColumn = false;
	if(h < -.04 || h >= mix(.7, 1.05, wxCloudScale)*1.35*(1. + .85*max(wxProfA.x, 0.))*1.0001)
		return 0.;
	float lat, lon, lod, arm;
	float rh = wxRH(unit, lat, lon, lod, arm);
	float cov = (rh - 1.)*arm;
	if(cov <= 0.)
	{
		clearColumn = true;
		return 0.;
	}
	storm = smoothstep(1.3, 1.9, rh)*wxProfA.x;
	float tall = mix(.7, 1.05, wxCloudScale);
	float body = (1. - exp(-cov*5.))*mix(.62, 1., clamp(log(max(rh, 1.))/wxLogRh, 0., 1.));
	float top = tall*(.5 + .85*body)*(1. + storm*.85);
	hn = h/top;
	if(hn >= 1. || h < -.04)
		return 0.;

	float profile = smoothstep(-.04, .03, h)*(1. - smoothstep(.5, 1., hn));
	vec3 np = cloudNoisePos(unit);
	vec4 n0 = cloudNoise(np, 15000.);
	np += (n0.xyz - .5)*1500. + unit*h*liftFeet*1.2;
	vec4 n = cloudNoise(np, 2600.);
	float shape = n.r*.62 + n.g*.26 + n.b*.12;

	float reach = max(body - .12, 0.)*1.14*profile*1.12;
	if(reach <= .01)
		return 0.;
	float d = remap(shape, 1. - reach, 1. - reach*.35);
	if(d <= 0.)
		return 0.;
	if(detail && wxFootFeet < 120.)
	{
		vec4 m = cloudNoise(np + n.gba*21.5, 430.);
		float e = m.r*.5 + m.g*.32 + m.b*.18;
		d = remap(d, (1. - e)*.42*(1. - hn*.3), 1.);
	}
	return d*(.6 + .6*body);
}

float cloudTap(vec3 p)
{
	float hk, sk;
	return density(p, false, hk, sk);
}

void main()
{
	vec2 uv = vertUV;
	ivec2 pix = ivec2(gl_FragCoord.xy);
	if(marchGrid.z > 1)
	{
		pix = pix*marchGrid.z + marchGrid.xy;
		uv = (vec2(pix) + .5)/marchSize;
	}
	vec3 d = normalize(camF + camR*(uv.x*2. - 1.)*tanHalf.x + camU*(uv.y*2. - 1.)*tanHalf.y);
	float sceneDist = 1e7;
	float z = texture(texDepth, uv).r;
	if(z < 1.)
	{
		sceneDist = depthP.y/(z*2. - 1. + depthP.x)/dot(d, camF);
	}
	fragColor = vec4(0.);
	fragDist = vec4(1e7, sceneDist, 0., 0.);

	float rB = layerRadius + slab.x*liftFeet, rT = layerRadius + slab.y*liftFeet;
	float eyeR = length(eyePos);
	float b = dot(eyePos, d), cc = dot(eyePos, eyePos);
	float discT = b*b - (cc - rT*rT);
	if(discT <= 0.)
		return;
	float sT = sqrt(discT);
	float t0 = 0., t1 = -b + sT;
	if(eyeR > rT)
	{
		t0 = -b - sT;
		if(t0 < 0.)
			return;
	}
	float discB = b*b - (cc - rB*rB);
	float t2 = 0., t3 = 0.;
	if(eyeR < rB)
		t0 = -b + sqrt(max(discB, 0.));
	else if(discB > 0. && -b - sqrt(discB) > 0.)
	{
		if(deckSplit != 0)
		{
			t2 = -b + sqrt(discB);
			t3 = t1;
		}
		t1 = -b - sqrt(discB);
	}
	if((volFlags & 1) == 0)
	{
		t0 = 0.;
		t1 = max(t1, 30000.);
		t3 = 0.;
	}
	if((volFlags & 2) != 0)
	{
		float stopDist = sceneDist;
		if(eyeR > rT)
		{
			float discS = b*b - (cc - airGround*airGround);
			if(discS > 0. && -b - sqrt(discS) > 0.)
				stopDist = min(stopDist, -b - sqrt(discS));
		}
		t1 = min(t1, stopDist);
		t3 = min(t3, stopDist);
	}
	if(t1 <= t0)
		return;

	float blue = texelFetch(texBlue, pix & 63, 0).r;
	blue = fract(blue + float(frameIndex & 63)*.61803399);

	cloudPrepare(d, eyePos);

	bool byDistance = (volFlags & 8) != 0;
	int samples = byDistance ? int(float(volSamples)*clamp(1.1 - t0/30000., .35, 1.)) : volSamples;
	if(eyeR > rT)
		samples = max(samples, 32);
	float span = (t1 - t0) + max(t3 - t2, 0.);
	float distStep = eyeR > rT ? 0. : t0*.012;
	float coarse = byDistance ? max(max(span/float(samples)*1.5, eyeR > rT ? 40. : 70.), distStep) : span/float(samples)*1.5;
	float stepLen = coarse;
	float t = t0 + stepLen*blue;
	float T = 1.;
	vec3 sum = vec3(0.);
	float distSum = 0., distW = 0.;
	bool inCloud = false;
	int empty = 0;
	float lastStep = stepLen;
	float segStart = t0;
	for(int i=0; i<samples && (t < t1 || t3 > t2); i++)
	{
		if(t >= t1)
		{
			t = t2 + coarse*blue;
			t1 = t3;
			segStart = t2;
			t2 = t3 = 0.;
			inCloud = false;
			empty = 0;
			stepLen = coarse;
			lastStep = stepLen;
			if(t >= t1)
				break;
		}
		vec3 p = eyePos + d*t;
		float hn, storm;
		wxFootFeet = max(pixelAngle*t, 8.);
		float den = density(p, inCloud, hn, storm);
		if(den <= .001)
		{
			if(inCloud && ++empty > 3)
			{
				inCloud = false;
				stepLen = coarse;
			}
			lastStep = stepLen;
			t += stepLen;
			continue;
		}
		empty = 0;
		if(!inCloud)
		{
			inCloud = true;
			t = max(t - (lastStep > stepLen ? lastStep*.85 : stepLen*.7), segStart);
			stepLen = max(coarse*.33, 22.);
			continue;
		}
		float r = length(p);
		vec3 unit = p/r;
		wxFootFeet = max(wxFootFeet, 90.);
		float dayVis = smoothstep(-.1, .25, dot(unit, normalize(ambientSun - p)));
		vec3 col = cloudShade(p, den, hn, storm, dayVis, t);
		for(int k=0; k<flashCount; k++)
		{
			float fd = 1. - dot(unit, flashP[k].xyz);
			col += vec3(.75, .8, 1.)*exp(-fd/flashRadius)*flashP[k].w*.9;
		}
		float ds = min(stepLen, t1 - t);
		float alpha = 1. - exp(-den*SIGMA*ds);
		sum += col*alpha*T;
		distSum += t*alpha*T;
		distW += alpha*T;
		T *= 1. - alpha;
		if(T < .02)
			break;
		t += stepLen;
		if(marchFast != 0)
			stepLen = max(coarse*.33, 22.)*(1. + (1. - T)*.8);
	}
	if(distW > 0.)
		fragDist.r = distSum/distW;

	if(distW > 0. && airStrength > 0.)
	{
		float od = 0.;
		vec3 air = airSpan(eyePos, d, 0., fragDist.r, 3, .5, od);
		vec3 Tv = mix(vec3(1.), airViewT(od), .6);
		sum = mix(sum, sum*Tv + airTone(air)*(1. - T)*.45, airStrength);
	}
	fragColor = vec4(sum, 1. - T);
}
