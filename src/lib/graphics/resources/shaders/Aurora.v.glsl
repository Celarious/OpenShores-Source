// Copyright (c) 2026 OpenShores

#version 150

uniform mat4							pmv;
uniform float							atmRadius;

in vec3									position;

out vec3								vertPos;

void main()
{
	vertPos = position;
	gl_Position = pmv * vec4(position * atmRadius, 1);
}
