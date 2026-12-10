//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: Atmosphere.f.glsl,v 1.3 2015/08/01 00:08:17 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

in vec4									vertColor;				// Incoming fragment color interpolated from the vertex color.

out vec4								fragColor;				// Outgoing fragment color.

uniform vec4 scatterEye;
uniform vec4 fogVeil;
uniform vec4 fogLayerUp;
uniform vec4 fogLayerParams;
in vec3 viewRay;
flat in mat3 sunDirections;
flat in mat3 scatterColors;

void main()
{
	if(fogVeil.a > 0.0)
	{
		float hTop = fogLayerParams.y;
		float camAlt = fogLayerUp.w;
		if(hTop <= 0.0 || camAlt >= hTop)
		{
			fragColor = vec4(fogVeil.rgb, 0.0);
			return;
		}
		float elev = 0.0;
		if(dot(scatterEye.xyz, scatterEye.xyz) > 0.0 && dot(viewRay, viewRay) > 0.0)
			elev = max(dot(normalize(viewRay), normalize(scatterEye.xyz)), 0.0);
		float ua = 1.0 - clamp(camAlt / hTop, 0.0, 1.0);
		float distInFog = (hTop - max(camAlt, 0.0)) / max(elev, 0.02);
		float d = fogLayerParams.x * distInFog * (0.5 * ua);
		// Anything stronger than Light Fog (> 0.35) obscures the sky completely from the ground, clearing as you reach fogTop.
		float overcast = smoothstep(0.35, 0.45, fogLayerParams.z) * ua;
		d = max(d, overcast * 3.0);
		fragColor = vec4(fogVeil.rgb, 1.0 - exp(-d * d));
		return;
	}
	fragColor = vertColor;
	if(scatterEye.w > 0.0)
	{
		vec3 alignment = clamp(normalize(viewRay) * sunDirections, -1.0, 1.0);
		// Henyey-Greenstein phase function, scaled to peak at one (g = 0.7).
		vec3 phase = pow(0.09 / (1.49 - 1.4 * alignment), vec3(1.5));
		fragColor.rgb += 0.5 * (scatterColors * phase);
	}
}
