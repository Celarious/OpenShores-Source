// Copyright (c) 2026 OpenShores

#define PI_LAB 3.14159265358979

uniform sampler2D						texWxL;
uniform sampler2D						texWx2;
uniform sampler3D						texCloudNoise;
uniform vec2							offWx;
uniform vec2							wxCells;
uniform float							wxRadius;
uniform float							wxNoiseAngle;
uniform vec4							wxProfA;
uniform vec4							wxProfB;
uniform vec3							wxDustColor;
uniform float							wxCloudScale;
uniform float							wxLogRh;
uniform vec2							wxWindRange;
uniform int								labLevel2;
uniform float							wxLodOverride;

#define STORM_MAX 8
uniform int								stormCount;
uniform vec4							stormC[STORM_MAX];
uniform vec4							stormP[STORM_MAX];
uniform float							stormCos[STORM_MAX];

float wxFootFeet = -1.;

float wxNoiseLift = 0.;

vec4 cloudNoise(vec3 q, float period)
{
	if(wxFootFeet < 0.)
		return texture(texCloudNoise, q/period);
	return textureLod(texCloudNoise, q/period, log2(max(wxFootFeet/(period/96.), 1.)));
}

float wxLod(vec3 p, float lat)
{
	float fw = wxFootFeet >= 0. ? wxFootFeet/wxRadius : length(fwidth(p));
	float cells = fw/(2.*PI_LAB)*wxCells.x;
	float pole = 1./max(cos(lat), .02);
	return log2(max(max(cells, 1e-3), pole*.5));
}

vec3 wxStorm(vec3 p, out float arm)
{
	arm = 1.;
	vec3 q = p;
	if(labLevel2 == 0)
		return q;
	for(int i=0; i<stormCount; i++)
	{
		vec3 c = stormC[i].xyz;
		float d = dot(c, p);
		float r = stormC[i].w;
		if(d < stormCos[i] || stormP[i].x <= .01)
			continue;
		float a = acos(clamp(d, -1., 1.));
		float u = a/r;
		float ramp = (1. - u)*(1. - u);
		float ang = stormP[i].y*stormP[i].x*ramp*2.4;
		float ca = cos(ang), sa = sin(ang);
		q = q*ca + cross(c, q)*sa + c*dot(c, q)*(1. - ca);

		vec3 e = cross(vec3(0., 0., 1.), c);
		e = dot(e, e) > 0. ? normalize(e) : vec3(1., 0., 0.);
		vec3 n = cross(c, e);
		float th = atan(dot(p, n), dot(p, e));
		float spiral = .5 + .5*cos(2.*(th - stormP[i].y*2.1*log(u + .04)) + stormP[i].z*6.2832);
		float eye = smoothstep(.035, .10, u);
		float mask = smoothstep(.0, .25, u)*(1. - smoothstep(.55, 1., u));
		arm *= mix(1., mix(.08, 1., spiral)*eye, stormP[i].x*max(mask, 1. - eye));
	}
	return q;
}

float wxRH(vec3 unit, out float lat, out float lon, out float lod, out float arm)
{
	vec3 q = wxStorm(unit, arm);
	lat = asin(clamp(q.z, -1., 1.));
	lon = atan(q.y, q.x);
	lod = wxLodOverride >= 0. ? wxLodOverride : wxLod(unit, lat);
	float v = (lat + PI_LAB/2.)/PI_LAB;
	float u = lon/(2.*PI_LAB);
	float lsp = textureLod(texWxL, vec2(u - offWx.x, v), lod).r;
	float lvp = textureLod(texWxL, vec2(u - offWx.y, v), lod).g;
	return exp(lvp - lsp);
}

vec3 cloudNoisePos(vec3 unit)
{
	float ca = cos(wxNoiseAngle), sa = sin(wxNoiseAngle);
	return vec3(unit.x*ca - unit.y*sa, unit.x*sa + unit.y*ca, unit.z)*wxRadius;
}

struct Column
{
	float								top;
	float								base;
	float								rh;
	float								storm;
	float								edge;
	float								billow;
};

Column cloudColumn(vec3 unit, float detail, float hReject)
{
	Column c;
	float lat, lon, lod, arm;
	c.rh = wxRH(unit, lat, lon, lod, arm);
	c.top = 0.;
	c.base = 0.;
	c.storm = 0.;
	c.edge = .1;
	c.billow = .5;
	float cov = (c.rh - 1.)*arm;
	if(cov <= 0.)
		return c;
	float tall = mix(.7, 1.05, wxCloudScale);
	c.storm = smoothstep(1.3, 1.9, c.rh)*wxProfA.x;
	if(hReject > tall*1.3*(1. + c.storm*.75))
		return c;
	vec3 np = cloudNoisePos(unit);
	vec4 n0 = cloudNoise(np, 15000.);
	np += (n0.xyz - .5)*1500. + unit*wxNoiseLift;
	vec4 n = cloudNoise(np, 2600.);
	float billow = n.r*.56 + n.g*.24 + n.b*.10 + n0.a*.16 - .06;
	float fpFeet = wxFootFeet >= 0. ? wxFootFeet : length(fwidth(np));
	detail *= 1. - smoothstep(25., 90., fpFeet);
	if(detail > .02)
	{
		vec4 m = cloudNoise(np + n.gba*21.5, 430.);
		billow += (m.r - .5)*.22*detail + (m.g - .5)*.10*detail;
	}

	float body = (1. - exp(-cov*5.))*mix(.62, 1., clamp(log(max(c.rh, 1.))/wxLogRh, 0., 1.));
	float eroded = body*1.28 - (1. - billow)*(1.05 - body*.72);
	c.billow = billow;
	float fw = max(fpFeet/500., .012);
	c.edge = clamp(fw*2.2, .05, .4);
	if(eroded <= 0.)
		return c;
	c.top = sqrt(eroded)*tall*(.72 + billow*.5)*(1. + c.storm*.75);
	c.base = (1. - billow)*.035*min(eroded*3., 1.);
	return c;
}

vec3 labSun(vec3 unit, vec3 P, vec3 sunPos, vec3 sunColor, float atten, float sunRadius, vec3 sunsetColor, float sunsetF)
{
	vec3 toSun = sunPos - P;
	float distSun = length(toSun);
	vec3 L = toSun/distSun;
	float NdotL = dot(unit, L);
	float attenuation = 1./(atten*distSun*distSun);
	float diskang = atan(sunRadius, distSun);
	float sunang = acos(clamp(NdotL, -1., 1.));
	NdotL = max(max(cos(sunang + diskang), cos(sunang - diskang)), NdotL);
	float sunset = 1. - min(abs(NdotL*4.), 1.);
	return (sunColor*max(0., NdotL) + sunsetColor*sunset*sunsetF)*attenuation;
}

float cloudShadowAt(vec3 unit)
{
	Column c = cloudColumn(unit, 0., -9.);
	return 1. - exp(-max(c.top - c.base, 0.)*5.);
}

uniform float							shadowFogDensity;
uniform vec4							shadowFogUp;
uniform vec3							shadowFogParams;

float shadowFogVis(vec3 eyeVec)
{
	if(shadowFogDensity <= 0.)
		return 1.;
	float dist = length(eyeVec);
	float d = dist*shadowFogDensity;
	if(shadowFogParams.x > 0. && shadowFogParams.y > 0.)
	{
		float hTop = shadowFogParams.y;
		float h0 = shadowFogUp.w;
		float h1 = h0 + dot(eyeVec, shadowFogUp.xyz);
		if(min(h0, h1) < hTop)
		{
			float dh = h1 - h0;
			float t0 = 0., t1 = 1.;
			float ha = h0, hb = h1;
			if(h0 > hTop)
			{
				t0 = (hTop - h0)/dh;
				ha = hTop;
			}
			else if(h1 > hTop)
			{
				t1 = (hTop - h0)/dh;
				hb = hTop;
			}
			float ua = 1. - clamp(ha/hTop, 0., 1.);
			float ub = 1. - clamp(hb/hTop, 0., 1.);
			d += shadowFogParams.x*dist*max(t1 - t0, 0.)*(.5*(ua + ub));
		}
	}
	return exp(-d*d);
}

#define WXC_Clear 0
#define WXC_Rain 1
#define WXC_Snow 2
#define WXC_Storm 3
#define WXC_Hail 4
#define WXC_Blizzard 5
#define WXC_Fog 6
#define WXC_Dust 7
#define WXC_Ash 8
#define WXC_IceHaze 9

float wxSmooth(float e0, float e1, float x)
{
	float t = clamp((x - e0)/(e1 - e0), 0., 1.);
	return t*t*(3. - 2.*t);
}

int wxCondition(float rh, float oat, float wind, out float intensity)
{
	float storm = wxProfA.x, hail = wxProfA.y, blizzard = wxProfA.z, dust = wxProfA.w;
	float ash = wxProfB.x, iceHaze = wxProfB.y, fog = wxProfB.z;
	int special = int(wxProfB.w + .5);
	intensity = 0.;
	if(ash > 0.)
	{
		float a = ash*(special == 4 ? 1. : wxSmooth(.5, 1.1, rh));
		if(a > .15)
		{
			intensity = min(1., a);
			return WXC_Ash;
		}
	}
	if(rh >= 1.)
	{
		float heavy = min(1., rh - 1.);
		if(oat <= 0.)
		{
			if(blizzard > 0. && wind > 15.)
			{
				intensity = min(1., blizzard*(.4 + heavy + wind/60.));
				return WXC_Blizzard;
			}
			intensity = heavy;
			return WXC_Snow;
		}
		if(oat >= 100.)
			return WXC_Clear;
		if(hail > 0. && rh > 1.45)
		{
			intensity = min(1., .3 + hail*wxSmooth(1.45, 1.8, rh));
			return WXC_Hail;
		}
		if(storm > 0. && rh > 1.3)
		{
			intensity = min(1., .2 + storm*wxSmooth(1.3, 1.7, rh));
			return WXC_Storm;
		}
		intensity = heavy;
		return WXC_Rain;
	}
	if(dust > 0. && rh < .8)
	{
		float d = dust*wxSmooth(3., 16., wind)*wxSmooth(.8, .4, rh) + (special == 3 ? .5 : 0.);
		if(d > .12)
		{
			intensity = min(1., d);
			return WXC_Dust;
		}
	}
	if(fog > 0. && rh > .88)
	{
		float f = min(1., fog*wxSmooth(.88, 1., rh));
		if(f > .05)
		{
			intensity = f;
			return WXC_Fog;
		}
	}
	if(special == 2)
	{
		intensity = .5;
		return WXC_Fog;
	}
	if(iceHaze > 0. && oat < -15. && rh > .7)
	{
		intensity = iceHaze*wxSmooth(.7, .95, rh);
		return WXC_IceHaze;
	}
	return WXC_Clear;
}

struct WxHere
{
	int									kind;
	float								intensity;
	float								rh;
	vec2								wind;
};

WxHere wxHere(vec3 unit)
{
	WxHere w;
	float lat, lon, lod, arm;
	float rh = wxRH(unit, lat, lon, lod, arm);
	rh = rh > 1. ? 1. + (rh - 1.)*arm : rh;
	vec4 t = textureLod(texWx2, vec2(lon/(2.*PI_LAB) - offWx.x, (lat + PI_LAB/2.)/PI_LAB), max(lod, 2.));
	float oatFine = textureLod(texWx2, vec2(lon/(2.*PI_LAB) - offWx.x, (lat + PI_LAB/2.)/PI_LAB), lod).a;
	t.a = oatFine;
	w.rh = rh;
	w.wind = t.gb;
	w.kind = wxCondition(rh, t.a, t.r, w.intensity);
	return w;
}

vec4 hazeAt(vec3 unit, float layer)
{
	WxHere w = wxHere(unit);
	float op = 0.;
	vec3 col = vec3(1.);
	float scale = 1.;
	float gale = smoothstep(wxWindRange.x, wxWindRange.y, length(w.wind));
	if(w.kind == WXC_Dust)
	{
		col = mix(wxDustColor, vec3(.82, .68, .46), .35);
		op = w.intensity*mix(.3, 1.6, gale);
	}
	else if(w.kind == WXC_Ash)
	{
		col = vec3(.38, .36, .35);
		op = w.intensity*mix(.35, 1.1, gale);
	}
	else if(w.kind == WXC_IceHaze)
	{
		col = vec3(.86, .92, 1.);
		op = .55*w.intensity;
		scale = 2.;
	}
	if(op <= 0.)
		return vec4(col, 0.);

	vec3 east = normalize(vec3(-unit.y, unit.x, 1e-4));
	vec3 north = cross(unit, east);
	vec2 wv = w.wind/max(length(w.wind), 1.);
	vec3 along = east*wv.x + north*wv.y;
	vec3 np = cloudNoisePos(unit + along*layer*.03);
	vec3 sp = np - along*dot(np, along)*.5;
	vec4 n = texture(texCloudNoise, sp/(3400.*scale));
	vec4 m = texture(texCloudNoise, sp/(900.*scale) + n.rgb*.04);
	float f = n.r*.6 + n.g*.25 + m.r*.25 - .15;
	f = smoothstep(.1, .62 + .2*layer, f + (w.intensity - .5)*.45);
	return vec4(col, op*f);
}
