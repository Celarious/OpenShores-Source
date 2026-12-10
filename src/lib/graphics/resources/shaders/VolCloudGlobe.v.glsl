// Copyright (c) 2026 OpenShores

#version 150

uniform mat4							pmv;
uniform float							surfRadius;

in vec3									position;
in vec2									texCoord;

out vec3								vertUnit;
out vec2								vertTexCoord;

void main()
{
	vertUnit = position;
	vertTexCoord = texCoord;
	gl_Position = pmv*vec4(position*surfRadius, 1.);
}
