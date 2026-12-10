// Copyright (c) 2026 OpenShores

uniform vec4							cloudColor;
uniform float							ambientDay;
uniform float							ambientDark;
uniform float							cloudGain;
uniform vec3							ambientSun;

uniform int								lightTaps;

float cloudTap(vec3 p);

float lightPhase[LIGHT_MAX];
float lightForward[LIGHT_MAX];

void cloudPrepare(vec3 d, vec3 eye)
{
	float g = .72, g2 = g*g, g3 = -.2;
	for(int k=0; k<lightCount; k++)
	{
		float cosT = dot(d, normalize(lightPos[k] - eye));
		float ph = .8*(1. - g2)/(12.566*pow(1. + g2 - 2.*g*cosT, 1.5))
				+ .2*(1. - g3*g3)/(12.566*pow(1. + g3*g3 - 2.*g3*cosT, 1.5));
		lightPhase[k] = mix(1., ph*12.566, .55);
		lightForward[k] = smoothstep(.55, .98, cosT);

		if(lightAir[k] < .5)
		{
			float c = max(cosT, 0.);
			lightPhase[k] = .08 + 5.*pow(c, 28.) + 1.2*pow(c, 6.);
		}
	}
}

vec3 cloudShade(vec3 p, float den, float hn, float storm, float dayVis, float dist)
{
	vec3 lit = vec3(0.);
	for(int k=0; k<lightCount; k++)
	{
		vec3 L = normalize(lightPos[k] - p);
		float vis = lightVis(p, L);
		if(vis <= 0.)
			continue;
		float tauL = 0.;
		const float ls = 38.;
		int n = k == 0 ? (dist > 16000. ? 2 : 5) : 2;
		if(n == 5 && lightTaps == 3)
		{
			tauL = cloudTap(p + L*19.)*38. + cloudTap(p + L*174.)*156. + cloudTap(p + L*543.)*262.;
		}
		else
			for(int j=0; j<n; j++)
			{
				float s = ls*(1. + float(j)*.7);
				tauL += cloudTap(p + L*s*(float(j) + .5))*s;
			}
		tauL *= SIGMA*.8;

		float beer = lightAir[k] < .5 ? exp(-tauL*.7) : max(exp(-tauL), .62*exp(-tauL*.22));
		float powder = 1. - exp(-tauL*2. - den*2.5);

		float fw = lightForward[k];
		float shape = mix(1., powder, .5*(1. - fw)) + fw*exp(-tauL*2.5)*2.;
		lit += lightCol[k]*airWarm(airSunT(airOD(p, L)))*vis*beer*shape*lightPhase[k]*1.25;
	}
	float amb = (ambientDay*dayVis + ambientDark)*mix(.72 - .25*storm, 1.15, clamp(hn, 0., 1.));
	return (vec3(amb) + lit*cloudGain)*cloudColor.rgb;
}
