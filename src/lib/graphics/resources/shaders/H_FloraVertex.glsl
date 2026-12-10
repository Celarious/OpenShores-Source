uniform float fogDensity;
uniform vec4 glowAlpha;
#ifndef PER_PIXEL_LIGHTING
uniform LightSources light;
#endif
uniform mat4 mv, p, plantM;
uniform vec3 vForce, vForces[10];
uniform int instanceBase;
uniform samplerBuffer instances;

in vec3 normal, position, texCoordMovement;
out vec3 vertTexCoordFog;
flat out float vertFade, vertFar;
#ifdef PER_PIXEL_LIGHTING
out vec4 vertLitScale;
out vec3 vertLitP, vertLitN;
flat out vec3 vertGlow, vertCityLight;
#else
out vec4 vertColor;
#endif

uniform vec4							fogLayerUp;				// Local up unit vector (xyz) and camera altitude MSL (w).
uniform vec4							fogLayerParams;			// Weather fog density (x), top MSL (y), surface intensity (z).

float heightFogOpticalDepth(vec3 eyeVec, float baseDensity)
{
	float dist = length(eyeVec);
	float d = dist * baseDensity;
	if(baseDensity > 0.0 && fogLayerParams.x > 0.0 && fogLayerParams.y > 0.0)
	{
		float hTop = fogLayerParams.y;
		float h0 = fogLayerUp.w;
		float h1 = h0 + dot(eyeVec, fogLayerUp.xyz);
		if(min(h0, h1) < hTop)
		{
			float dh = h1 - h0;
			float t0 = 0.0;
			float t1 = 1.0;
			float ha = h0;
			float hb = h1;
			if(h0 > hTop)
			{
				t0 = (hTop - h0) / dh;
				ha = hTop;
			}
			else if(h1 > hTop)
			{
				t1 = (hTop - h0) / dh;
				hb = hTop;
			}
			float ua = 1.0 - clamp(ha / hTop, 0.0, 1.0);
			float ub = 1.0 - clamp(hb / hTop, 0.0, 1.0);
			d += fogLayerParams.x * dist * max(t1 - t0, 0.0) * (0.5 * (ua + ub));
		}
	}
	return d;
}

void main()
{
	mat4 placement = plantM;
	vec4 color = glowAlpha;
	vec3 force = vForce;
	vec3 cityLight = vec3(0.);
	vertFade = 0.;
	vertFar = 0.;
	if(instanceBase >= 0)
	{
		int at = (instanceBase + gl_InstanceID) * FLORA_INSTANCE_TEXELS;
		placement = mat4(texelFetch(instances, at), texelFetch(instances, at + 1),
				texelFetch(instances, at + 2), texelFetch(instances, at + 3));
		vec4 glowWind = texelFetch(instances, at + 4);
		force = vForces[int(glowWind.w)];
		vec4 cityAlpha = texelFetch(instances, at + 5);
		color = vec4(glowWind.rgb, cityAlpha.a);
		cityLight = cityAlpha.rgb;
		vec4 lod = texelFetch(instances, at + 6);
		vertFade = lod.x;
		vertFar = lod.y;
	}

	mat4 mvplant = mv * placement;
	vec4 eyeP = mvplant * vec4(position, 1);
	eyeP.xyz += force * texCoordMovement.z;
	vec3 eyeN = normalize(mat3(mvplant) * normal);
#ifdef PER_PIXEL_LIGHTING
	vertLitScale = vec4(1, 1, 1, color.a);
	vertLitP = eyeP.xyz;
	vertLitN = eyeN;
	vertGlow = color.rgb;
	vertCityLight = cityLight;
#else
	vertColor = vec4(computeLighting(light, eyeP.xyz, eyeN, cityLight), color.a);
	vertColor.rgb = min(vertColor.rgb + color.rgb, vec3(1.5));
#endif
	gl_Position = p * eyeP;
	vertTexCoordFog.xy = texCoordMovement.xy;
	float d = heightFogOpticalDepth(eyeP.xyz, fogDensity);
	vertTexCoordFog.z = 1.0 - exp(-d * d);
}
