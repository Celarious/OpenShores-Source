// Copyright (c) 2026 OpenShores

#version 150

uniform mat4							pmv;
uniform float							cloudLayerRadius;

in vec3									position;

out vec3								vertUnit;
out vec3								vertPos;

void main()
{
	vertUnit = position;
	vertPos = position*cloudLayerRadius;
	gl_Position = pmv*vec4(vertPos, 1.);
}
