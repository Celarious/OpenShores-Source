// Copyright (c) 2026 OpenShores

#version 150

uniform sampler2D						texCur;
uniform sampler2D						texDist;
uniform int								blurOn;

in vec2									vertUV;

out vec4								fragColor;

uniform ivec2							blurAxis;

void main()
{
	ivec2 c = ivec2(gl_FragCoord.xy);
	vec4 s0 = texelFetch(texCur, c, 0);
	if(blurOn == 0)
	{
		fragColor = s0;
		return;
	}
	ivec2 size = textureSize(texCur, 0);
	if(s0 == vec4(0.))
	{
		bool empty = true;
		if(blurAxis != ivec2(0))
		{
			for(int k=-2; k<=2; k++)
				if(k != 0 && texelFetch(texCur, clamp(c + blurAxis*k, ivec2(0), size - 1), 0) != vec4(0.))
					empty = false;
		}
		else
		{
			for(int y=-2; y<=2; y++)
				for(int x=-2; x<=2; x++)
					if((x != 0 || y != 0) && texelFetch(texCur, clamp(c + ivec2(x, y), ivec2(0), size - 1), 0) != vec4(0.))
						empty = false;
		}
		if(empty)
		{
			fragColor = vec4(0.);
			return;
		}
	}
	float d0 = log(max(texelFetch(texDist, c, 0).g, 1.));
	vec4 sum = s0;
	float weight = 1.;
	if(blurAxis != ivec2(0))
	{
		for(int k=-2; k<=2; k++)
		{
			if(k == 0)
				continue;
			ivec2 p = clamp(c + blurAxis*k, ivec2(0), size - 1);
			vec4 s = texelFetch(texCur, p, 0);
			float dd = log(max(texelFetch(texDist, p, 0).g, 1.)) - d0;
			float da = min(s.a - s0.a, 0.);
			float w = exp(-float(k*k)/3.)*exp(-dd*dd*60.)*exp(-da*da*18.);
			sum += s*w;
			weight += w;
		}
		fragColor = sum/weight;
		return;
	}
	for(int y=-2; y<=2; y++)
		for(int x=-2; x<=2; x++)
		{
			if(x == 0 && y == 0)
				continue;
			ivec2 p = clamp(c + ivec2(x, y), ivec2(0), size - 1);
			vec4 s = texelFetch(texCur, p, 0);
			float dd = log(max(texelFetch(texDist, p, 0).g, 1.)) - d0;
			float da = min(s.a - s0.a, 0.);
			float w = exp(-float(x*x + y*y)/3.)*exp(-dd*dd*60.)*exp(-da*da*18.);
			sum += s*w;
			weight += w;
		}
	fragColor = sum/weight;
}
