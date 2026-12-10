// Copyright (c) 2026 OpenShores

#version 150

#VolCloudCommon
#VolCloudRing
#VolCloudAir
#VolCloudRingSide

const float SIGMA = 1./42.;

#VolCloudLight

uniform sampler2D						texDepth;
uniform sampler2D						texBlue;
uniform vec3							eyePos;
uniform float							eyeAlt;
uniform vec3							camF;
uniform vec3							camR;
uniform vec3							camU;
uniform vec2							tanHalf;
uniform vec2							depthP;
uniform float							pixelAngle;
uniform vec2							slab;
uniform float							reach;
uniform int								volSamples;
uniform int								flashCount;
uniform vec4							flashP[8];
uniform float							flashRadius;

in vec2									vertUV;

out vec4								fragColor;
out vec4								fragDist;

float cloudTap(vec3 p)
{
	float hk, sk;
	return ringDensity(p, false, hk, sk);
}

bool cylinder(vec3 d, float alt, out float t0, out float t1)
{
	float a = dot(d.xz, d.xz);
	if(a < 1e-8)
		return false;
	float b = eyePos.x*d.x + (eyePos.z - ringR)*d.z;
	float rho = ringR - eyeAlt, r = ringR - alt;
	float c = (alt - eyeAlt)*(rho + r);
	float disc = b*b - a*c;
	if(disc <= 0.)
		return false;
	float s = sqrt(disc);
	float q = -(b + (b >= 0. ? s : -s));
	float r0 = q/a, r1 = c/q;
	t0 = min(r0, r1);
	t1 = max(r0, r1);
	return true;
}

void marchSpan(vec3 d, float t0, float t1, int samples, float blue, inout vec3 sum, inout float T,
		inout float distSum, inout float distW)
{
	float coarse = max(max((t1 - t0)/float(samples)*1.5, 70.), t0*.012);
	float stepLen = coarse;
	float t = t0 + stepLen*mix(.5 + (blue - .5)*.4, .5, smoothstep(30000., 90000., t0));
	bool inCloud = false;
	int empty = 0;
	for(int i=0; i<samples && t < t1; i++)
	{
		vec3 p = eyePos + d*t;
		float hn, storm;
		wxFootFeet = max(pixelAngle*t, 8.);
		float den = ringDensity(p, inCloud, hn, storm);
		if(den <= .001)
		{
			if(inCloud && ++empty > 3)
			{
				inCloud = false;
				stepLen = coarse;
			}
			t += stepLen;
			continue;
		}
		empty = 0;
		if(!inCloud)
		{
			inCloud = true;
			t = max(t - stepLen*.7, t0);
			stepLen = max(coarse*.33, 22.);
			continue;
		}
		wxFootFeet = max(wxFootFeet, 90.);
		vec3 col = cloudShade(p, den, hn, storm, ringPanel(p), t);
		vec3 unit = ringUnit(p);
		for(int k=0; k<flashCount; k++)
		{
			float fd = 1. - dot(unit, flashP[k].xyz);
			col += vec3(.75, .8, 1.)*exp(-fd/flashRadius)*flashP[k].w*.9;
		}
		float alpha = 1. - exp(-den*SIGMA*stepLen);
		alpha *= 1. - smoothstep(reach*.7, reach, t);
		sum += col*alpha*T;
		distSum += t*alpha*T;
		distW += alpha*T;
		T *= 1. - alpha;
		if(T < .02)
			break;
		t += stepLen;
	}
}

void main()
{
	vec3 d = normalize(camF + camR*(vertUV.x*2. - 1.)*tanHalf.x + camU*(vertUV.y*2. - 1.)*tanHalf.y);
	float sceneDist = 1e7;
	float z = texture(texDepth, vertUV).r;
	if(z < 1.)
		sceneDist = depthP.y/(z*2. - 1. + depthP.x)/dot(d, camF);
	if(sceneDist > 150000.)
		sceneDist = 1e7;
	fragColor = vec4(0.);
	fragDist = vec4(1e7, sceneDist, 0., 0.);

	float end = min(reach, sceneDist);
	if(abs(d.y) > 1e-5)
	{
		float wall = ((d.y > 0. ? ringBandY : -ringBandY)*.5 - eyePos.y)/d.y;
		if(wall > 0.)
			end = min(end, wall);
	}

	float altB = ringLayerAlt + slab.x*ringLift, altT = ringLayerAlt + slab.y*ringLift;
	float b0, b1, t0, t1;
	if(!cylinder(d, altB, b0, b1))
		return;
	float a0 = max(b0, 0.), a1 = min(b1, end);
	if(a1 <= a0)
		return;
	float s0[2], s1[2];
	int spans = 0;
	if(cylinder(d, altT, t0, t1) && t1 > a0 && t0 < a1)
	{
		if(t0 > a0)
		{
			s0[spans] = a0;
			s1[spans] = min(t0, a1);
			spans++;
		}
		if(t1 < a1)
		{
			s0[spans] = max(t1, a0);
			s1[spans] = a1;
			spans++;
		}
	}
	else
	{
		s0[0] = a0;
		s1[0] = a1;
		spans = 1;
	}
	if(spans == 0)
		return;

	float blue = texelFetch(texBlue, ivec2(gl_FragCoord.xy) & 63, 0).r;
	cloudPrepare(d, eyePos);

	float T = 1.;
	vec3 sum = vec3(0.);
	float distSum = 0., distW = 0.;
	for(int i=0; i<spans && T >= .02; i++)
		marchSpan(d, s0[i], s1[i], spans == 2 ? volSamples*2/3 : volSamples, blue, sum, T, distSum, distW);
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
