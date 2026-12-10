//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: AtmosphereRingworld.f.glsl,v 1.3 2015/08/01 00:08:17 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

uniform vec4							fogVeil;				// Sky fog veil color (rgb) and intensity (a).
uniform vec4							fogLayerUp;				// Local up unit vector (xyz) and camera altitude MSL (w).
uniform vec4							fogLayerParams;			// Weather fog density (x), top MSL (y), surface intensity (z).

in vec4									vertColor;				// Incoming fragment color interpolated from the vertex color.
in vec3									viewRay;				// Vector from eye to atmosphere shell fragment.
in vec3									upDir;					// Local up direction at atmosphere shell fragment.

out vec4								fragColor;				// Outgoing fragment color.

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
		if(dot(viewRay, viewRay) > 0.0 && dot(upDir, upDir) > 0.0)
			elev = max(dot(normalize(viewRay), normalize(upDir)), 0.0);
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
}
