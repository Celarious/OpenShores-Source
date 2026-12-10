// Copyright (c) 2026 OpenShores

vec3 ditherNoise()
{
	float n = fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(.06711056, .00583715))));
	return vec3((n*2. - 1.)/255.);
}
