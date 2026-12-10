// Copyright (c) 2026 OpenShores

#define LIGHT_MAX 4
uniform vec3							airBeta;
uniform vec3							airTint;
uniform float							airLift;
uniform sampler2D						texAO;
uniform float							aoStrength;
uniform float							airPeak;
uniform float							airGain;
uniform float							airMie;
uniform float							airH;
uniform float							airStrength;
uniform vec3							airGlow;
uniform int								lightCount;
uniform vec3							lightPos[LIGHT_MAX];
uniform vec3							lightCol[LIGHT_MAX];
uniform float							lightAir[LIGHT_MAX];

float airAlt(vec3 p);
float airOD(vec3 p, vec3 L);
vec3 airUp(vec3 p);
float lightVis(vec3 p, vec3 L);

vec3 airSunT(float od)
{
	return exp(-airBeta*od*od/(3.*airH));
}

vec3 airViewT(float od)
{
	return exp(-(airTint + vec3(airMie))*od);
}

vec3 airWarm(vec3 sunT)
{
	return sunT/max(max(sunT.r, max(sunT.g, sunT.b)), .25);
}

vec3 airSky(float cosT, vec3 col, vec3 sunT, float rho, float cosZ)
{
	float g = .8, g2 = g*g;
	float mie = .12*(1. - g2)/pow(1. + g2 - 2.*g*cosT, 1.5);
	float ray = .75*(1. + cosT*cosT);
	float dim = .2 + .8*smoothstep(-.03, .35, cosZ);
	float low = 1. - smoothstep(0., .4, cosZ);
	float toward = cosT*.5 + .5;
	vec3 warm = airWarm(sunT);
	vec3 tintLight = airTint*airGain;
	return (tintLight*ray*pow(sunT, vec3(.3))*dim + vec3(airMie*mie*3.)*warm
			+ warm*(tintLight.r + tintLight.g + tintLight.b)*.55*low*toward*toward*toward)*col*rho;
}

vec3 airSpan(vec3 eye, vec3 d, float t0, float t1, int steps, float jitter, inout float od)
{
	vec3 sum = vec3(0.);
	float dt = (t1 - t0)/float(steps);
	for(int i=0; i<steps; i++)
	{
		vec3 p = eye + d*(t0 + dt*(float(i) + jitter));
		float rho = exp(-max(airAlt(p), 0.)/airH);
		float dOD = rho*dt;
		vec3 Tv = airViewT(od + dOD*.5);
		vec3 s = vec3(0.);
		int direct = lightCount < 2 ? lightCount : 2;
		for(int k=0; k<direct; k++)
		{
			vec3 L = normalize(lightPos[k] - p);
			float vis = lightVis(p, L);
			if(vis > 0.)
				s += airSky(dot(d, L), lightCol[k]*lightAir[k], airSunT(airOD(p, L)), rho, dot(airUp(p), L))*vis;
		}
		sum += (s + airTint*airGain*airGlow*rho)*Tv*dt;
		od += dOD;
	}
	return sum;
}

vec3 airRest(vec3 eye, vec3 d, float od)
{
	vec3 sum = vec3(0.);
	for(int k=2; k<lightCount; k++)
	{
		vec3 L = normalize(lightPos[k] - eye);
		sum += airSky(dot(d, L), lightCol[k]*lightAir[k], vec3(1.), 1., 1.)*lightVis(eye, L)*od;
	}
	return sum;
}

vec3 airOccluded(vec3 src, vec2 uv)
{
	if(aoStrength <= 0.)
		return src;
	float l = dot(src, vec3(.3, .59, .11));
	return src*mix(1., texture(texAO, uv).r, aoStrength*(1. - .65*smoothstep(.15, .7, l)));
}

vec3 airTone(vec3 s)
{
	float m = max(max(s.r, s.g), max(s.b, 1e-6));
	return s/m*(1. - exp(-m*1.25))*airPeak;
}
