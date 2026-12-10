// Copyright (c) 2026 OpenShores

uniform float							ringR;
uniform float							ringAngle;
uniform float							ringBandY;
uniform float							ringNoiseLen;
uniform float							ringLayerAlt;
uniform float							ringLift;
uniform float							ringPanelAngle;
uniform float							ringPanelCount;
uniform vec3							ringPanelX;
uniform vec3							ringPanelY;
uniform vec3							ringSun;

float ringAlt(vec3 p)
{
	vec2 v = vec2(p.x, p.z - ringR);
	return ringR - length(v);
}

vec3 ringUnit(vec3 p)
{
	float lon = atan(p.x, ringR - p.z)/ringAngle*2.*PI_LAB;
	float lat = clamp(p.y/(ringBandY*.5), -1., 1.)*PI_LAB*.4985;
	return vec3(cos(lat)*cos(lon), cos(lat)*sin(lon), sin(lat));
}

float ringPanel(vec3 p)
{
	if(ringPanelCount <= 0.)
		return 1.;
	vec3 s = p - ringSun;
	float ang = atan(dot(s, ringPanelY), dot(s, ringPanelX)) - ringPanelAngle;
	return clamp(sin(ang*ringPanelCount)*2., 0., 1.);
}

float ringRemap(float x, float a, float b)
{
	return clamp((x - a)/max(b - a, 1e-4), 0., 1.);
}

float ringDensity(vec3 p, bool detail, out float hn, out float storm)
{
	float h = (ringAlt(p) - ringLayerAlt)/ringLift;
	hn = 0.;
	storm = 0.;
	if(abs(p.y) > ringBandY*.5)
		return 0.;
	vec3 unit = ringUnit(p);
	float lat, lon, lod, arm;
	float rh = wxRH(unit, lat, lon, lod, arm);
	float cov = (rh - 1.)*arm;
	if(cov <= 0.)
		return 0.;
	storm = smoothstep(1.3, 1.9, rh)*wxProfA.x;
	float tall = mix(.7, 1.05, wxCloudScale);
	float body = (1. - exp(-cov*5.))*mix(.62, 1., clamp(log(max(rh, 1.))/wxLogRh, 0., 1.));
	float top = tall*(.5 + .85*body)*(1. + storm*.85);
	hn = h/top;
	if(hn >= 1. || h < -.04)
		return 0.;
	float profile = smoothstep(-.04, .03, h)*(1. - smoothstep(.5, 1., hn));

	float s = atan(p.x, ringR - p.z)/ringAngle*ringNoiseLen - offWx.y*ringNoiseLen;
	vec3 np = vec3(s, p.y, 0.);
	vec4 n0 = cloudNoise(np, 15000.);
	np += vec3(n0.xy - .5, 0.)*1500. + vec3(0., 0., h*ringLift*1.2 + (n0.z - .5)*1500.);
	vec4 n = cloudNoise(np, 2500.);
	float shape = n.r*.62 + n.g*.26 + n.b*.12;
	float reach = max(body - .12, 0.)*1.14*profile*1.12;
	if(reach <= .01)
		return 0.;
	float d = ringRemap(shape, 1. - reach, 1. - reach*.35);
	if(d <= 0.)
		return 0.;
	if(detail && wxFootFeet < 120.)
	{
		vec4 m = cloudNoise(np + n.gba*20.8333, 2500./6.);
		float e = m.r*.5 + m.g*.32 + m.b*.18;
		d = ringRemap(d, (1. - e)*.42*(1. - hn*.3), 1.);
	}
	return d*(.6 + .6*body);
}
