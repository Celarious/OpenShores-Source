// Copyright (c) 2026 OpenShores

#version 150

uniform vec4							auroraColor;
uniform float							auroraTime;
uniform vec3							sunDir;

in vec3									vertPos;

out vec4								fragColor;

void main()
{
	vec3 p = normalize(vertPos);
	float lat = degrees(asin(clamp(abs(p.z), 0., 1.)));
	float lon = atan(p.y, p.x);
	float t = auroraTime;
	float wave = sin(lon*3. + t*.07 + sin(lon*5. - t*.05)*1.2) + .5*sin(lon*7.3 - t*.11);
	float center = 66. + wave*2.5;
	float width = (1.3 + .6*sin(lon*4.1 + t*.09))*(lat < center ? .55 : 1.7);
	float band = exp(-pow((lat - center)/width, 2.));
	float activity = smoothstep(-.3, .9, sin(lon*2. + t*.03) + .6*sin(lon*5.7 - t*.05) + .3*sin(lon*13.1 + t*.13));
	float curtain = .55 + .45*sin(lon*37. + t*.5 + wave*4.);
	float rays = .55 + .25*sin(lon*151. - t*1.3) + .2*sin(lon*389. + t*2.1 + wave*7.);
	float night = 1. - smoothstep(-.25, .15, dot(p, normalize(sunDir)));
	vec3 top = auroraColor.brg*.8 + vec3(.15);
	vec3 col = mix(auroraColor.rgb, top, smoothstep(center, center + 3., lat)*.7);
	fragColor = vec4(col, band*curtain*rays*activity*night*auroraColor.a*1.4);
}
