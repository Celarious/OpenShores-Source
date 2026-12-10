// Copyright (c) 2026 OpenShores

uniform float							airGround;

vec3 airUp(vec3 p)
{
	return normalize(p);
}

float airAlt(vec3 p)
{
	return length(p) - airGround;
}

float airOD(vec3 p, vec3 L)
{
	float r = length(p);
	float X = airGround/airH, h = (r - airGround)/airH;
	h = max(h, 0.);
	float cosZ = dot(p, L)/r;
	float c = sqrt(X + h);
	if(cosZ >= 0.)
		return airH*exp(-h)*c/(c*cosZ + 1.);
	float x0 = sqrt(max(1. - cosZ*cosZ, 0.))*(X + h);
	float c0 = sqrt(x0);
	return airH*(2.*c0*exp(min(X - x0, 40.)) - c/(1. - c*cosZ)*exp(-h));
}

float lightVis(vec3 p, vec3 L)
{
	float r = length(p);
	float cosZ = dot(p, L)/r;
	float rim = -sqrt(max(1. - airGround*airGround/(r*r), 0.));
	return smoothstep(rim - .05, rim + .03, cosZ);
}
