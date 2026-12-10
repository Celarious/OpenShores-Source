// Copyright (c) 2026 OpenShores

#version 150

uniform sampler2D						texCloud;
uniform sampler2D						texDepth;
uniform vec2							sunUV;
uniform float							aspect;
uniform vec3							glareColor;

in vec2									vertUV;

out vec4								fragColor;

#DitherFrag

float seen(vec2 uv)
{
	if(uv.x < 0. || uv.x > 1. || uv.y < 0. || uv.y > 1.)
		return 0.;
	return (1. - clamp(texture(texCloud, uv).a, 0., 1.))*step(.99999, texture(texDepth, uv).r);
}

void main()
{
	float open = (seen(sunUV) + seen(sunUV + vec2(.014, 0.)) + seen(sunUV - vec2(.014, 0.)) + seen(sunUV + vec2(0., .02))
			+ seen(sunUV - vec2(0., .02)))/5.;
	if(open <= .002)
		discard;
	float d = length((vertUV - sunUV)*vec2(aspect, 1.));
	float g = (exp(-d*4.5)*.2 + exp(-d*20.)*.34)*open;
	fragColor = vec4(glareColor*g + ditherNoise(), 1.);
}
