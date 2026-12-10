// Copyright (c) 2026 OpenShores

#version 150

out vec2								vertUV;

void main()
{
	vec2 p = vec2((gl_VertexID & 1)*4. - 1., (gl_VertexID & 2)*2. - 1.);
	vertUV = p*.5 + .5;
	gl_Position = vec4(p, 0., 1.);
}
