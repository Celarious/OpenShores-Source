// Copyright (c) 2026 OpenShores

vec3 airUp(vec3 p)
{
	return normalize(vec3(-p.x, 0., ringR - p.z));
}

float airAlt(vec3 p)
{
	return ringAlt(p);
}

float airOD(vec3 p, vec3 L)
{
	vec3 up = normalize(vec3(-p.x, 0., ringR - p.z));
	return airH*exp(-max(ringAlt(p), 0.)/airH)/max(dot(up, L), .08);
}

float lightVis(vec3 p, vec3 L)
{
	vec3 toAxis = vec3(-p.x, 0., ringR - p.z);
	if(dot(toAxis, L) <= 0.)
		return 0.;
	return ringPanel(p);
}
