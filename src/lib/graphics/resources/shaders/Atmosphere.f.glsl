//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: Atmosphere.f.glsl,v 1.3 2015/08/01 00:08:17 daveh Exp $
// Copyright (c) 2026 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#version 150

in vec4									vertColor;				// Incoming fragment color interpolated from the vertex color.

out vec4								fragColor;				// Outgoing fragment color.

uniform vec4 scatterEye;
in vec3 viewRay;
flat in mat3 sunDirections;
flat in mat3 scatterColors;

void main()
{
	fragColor = vertColor;
	if(scatterEye.w > 0.0)
	{
		vec3 alignment = clamp(normalize(viewRay) * sunDirections, -1.0, 1.0);
		// Henyey-Greenstein phase function, scaled to peak at one (g = 0.7).
		vec3 phase = pow(0.09 / (1.49 - 1.4 * alignment), vec3(1.5));
		fragColor.rgb += 0.5 * (scatterColors * phase);
	}
}
