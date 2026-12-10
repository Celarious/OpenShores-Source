// Copyright (c) 2026 OpenShores

#include "auvolclouds.h"
#include "augleffects.h"
#include <QDateTime>
#include <QOpenGLContext>
#include <QVector>
#include <math.h>
#include <string.h>

void AuGLSLHoldSource(bool hold);

static const int VOL_STEPS = 72;
static const int VOL_FLAGS = 11;
static const int NOISE_SIZE = 96;

namespace
{
class StateKeeper
{
	AuGLEffects&						m_RE;
	GLint								m_Framebuffer;
	GLint								m_Program;
	GLint								m_VAO;
	GLint								m_Viewport[4];
	GLint								m_ActiveTexture;
	GLint								m_BlendSrc;
	GLint								m_BlendDst;
	GLint								m_DepthFunc;
	GLint								m_FrontFace;
	GLboolean							m_DepthMask;
	GLboolean							m_Blend;
	GLboolean							m_DepthTest;
	GLboolean							m_Cull;

public:
	StateKeeper(AuGLEffects& re) : m_RE(re)
	{
		re.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_Framebuffer);
		re.glGetIntegerv(GL_CURRENT_PROGRAM, &m_Program);
		re.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_VAO);
		re.glGetIntegerv(GL_VIEWPORT, m_Viewport);
		re.glGetIntegerv(GL_ACTIVE_TEXTURE, &m_ActiveTexture);
		re.glGetIntegerv(GL_BLEND_SRC_RGB, &m_BlendSrc);
		re.glGetIntegerv(GL_BLEND_DST_RGB, &m_BlendDst);
		re.glGetIntegerv(GL_DEPTH_FUNC, &m_DepthFunc);
		re.glGetIntegerv(GL_FRONT_FACE, &m_FrontFace);
		re.glGetBooleanv(GL_DEPTH_WRITEMASK, &m_DepthMask);
		m_Blend = re.glIsEnabled(GL_BLEND);
		m_DepthTest = re.glIsEnabled(GL_DEPTH_TEST);
		m_Cull = re.glIsEnabled(GL_CULL_FACE);
	}

	~StateKeeper()
	{
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_Framebuffer);
		m_RE.glUseProgram(m_Program);
		m_RE.glBindVertexArray(m_VAO);
		m_RE.glViewport(m_Viewport[0], m_Viewport[1], m_Viewport[2], m_Viewport[3]);
		m_RE.glBlendFunc(m_BlendSrc, m_BlendDst);
		m_RE.glDepthFunc(m_DepthFunc);
		m_RE.glFrontFace(m_FrontFace);
		m_RE.glDepthMask(m_DepthMask);
		if(m_Blend)
			m_RE.glEnable(GL_BLEND);
		else
			m_RE.glDisable(GL_BLEND);
		if(m_DepthTest)
			m_RE.glEnable(GL_DEPTH_TEST);
		else
			m_RE.glDisable(GL_DEPTH_TEST);
		if(m_Cull)
			m_RE.glEnable(GL_CULL_FACE);
		else
			m_RE.glDisable(GL_CULL_FACE);
		for(int unit=0; unit<16; unit++)
		{
			m_RE.glActiveTexture(GL_TEXTURE0 + unit);
			m_RE.glBindTexture(GL_TEXTURE_2D, 0);
		}
		m_RE.glActiveTexture(GL_TEXTURE0 + 12);
		m_RE.glBindTexture(GL_TEXTURE_3D, 0);
		m_RE.glActiveTexture(m_ActiveTexture);
	}

	inline GLint Framebuffer() const
	{
		return m_Framebuffer;
	}
};

static float NoiseHash(int x, int y, int z, int k)
{
	quint32 h = (quint32)(x*73856093) ^ (quint32)(y*19349663) ^ (quint32)(z*83492791) ^ (quint32)(k*2654435761u);
	h ^= h >> 13;
	h *= 0x5bd1e995u;
	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	return (h & 0xffffff)/16777216.f;
}

static float NoiseWorley(float x, float y, float z, int freq, int seed)
{
	x *= freq;
	y *= freq;
	z *= freq;
	int ix = (int)floorf(x), iy = (int)floorf(y), iz = (int)floorf(z);
	float best = 9.f;
	for(int dz=-1; dz<=1; dz++)
		for(int dy=-1; dy<=1; dy++)
			for(int dx=-1; dx<=1; dx++)
			{
				int cx = ix + dx, cy = iy + dy, cz = iz + dz;
				int wx = (cx%freq + freq)%freq, wy = (cy%freq + freq)%freq, wz = (cz%freq + freq)%freq;
				float px = cx + NoiseHash(wx, wy, wz, seed), py = cy + NoiseHash(wx, wy, wz, seed + 1),
						pz = cz + NoiseHash(wx, wy, wz, seed + 2);
				float d = (px - x)*(px - x) + (py - y)*(py - y) + (pz - z)*(pz - z);
				if(d < best)
					best = d;
			}
	float root = sqrtf(best);
	return 1.f - (root < 1.f ? root : 1.f);
}

static float NoiseValue(float x, float y, float z, int freq, int seed)
{
	x *= freq;
	y *= freq;
	z *= freq;
	int ix = (int)floorf(x), iy = (int)floorf(y), iz = (int)floorf(z);
	float fx = x - ix, fy = y - iy, fz = z - iz;
	fx = fx*fx*(3 - 2*fx);
	fy = fy*fy*(3 - 2*fy);
	fz = fz*fz*(3 - 2*fz);
	float c[2][2][2];
	for(int a=0; a<2; a++)
		for(int b=0; b<2; b++)
			for(int d=0; d<2; d++)
				c[a][b][d] = NoiseHash(((ix + d)%freq + freq)%freq, ((iy + b)%freq + freq)%freq, ((iz + a)%freq + freq)%freq,
						seed);
	float c00 = c[0][0][0] + (c[0][0][1] - c[0][0][0])*fx;
	float c10 = c[0][1][0] + (c[0][1][1] - c[0][1][0])*fx;
	float c01 = c[1][0][0] + (c[1][0][1] - c[1][0][0])*fx;
	float c11 = c[1][1][0] + (c[1][1][1] - c[1][1][0])*fx;
	float a = c00 + (c10 - c00)*fy, b = c01 + (c11 - c01)*fy;
	return a + (b - a)*fz;
}

static int s_VolCaptureFailures = 0;

static bool VolCaptureFailed(const char* what, unsigned code)
{
	s_VolCaptureFailures++;
	if(s_VolCaptureFailures == 1 || s_VolCaptureFailures == 300)
		qWarning("AuVolClouds: depth copy failed (%s 0x%x), %s.", what, code,
				s_VolCaptureFailures >= 300 ? "300 frames in a row: volumetric clouds disabled for this session" : "retrying");
	return s_VolCaptureFailures >= 300;
}
}

AuVolCloudWorld::AuVolCloudWorld()
{
	memset((void*)cells, 0, sizeof(cells));
	texLogWx = 0;
	texWind = 0;
	offSP = 0;
	offVP = 0;
	layerRadius = 1;
	surfRadius = 1;
	liftFeet = 1;
	for(int i=0; i<4; i++)
	{
		profA[i] = 0;
		profB[i] = 0;
	}
	for(int i=0; i<3; i++)
	{
		dustColor[i] = 0;
		cloudColor[i] = 1;
		sunColor[i] = 0;
	}
	cloudScale = 0;
	logRh = 1;
	windLo = 0;
	windHi = 1;
	stormCount = 0;
	memset(stormC, 0, sizeof(stormC));
	memset(stormP, 0, sizeof(stormP));
	flashCount = 0;
	memset(flash, 0, sizeof(flash));
	sunAtten = 1;
	sunRadius = 0;
	for(int i=0; i<3; i++)
	{
		airBeta[i] = 0;
		airTint[i] = 0;
		ringPanelX[i] = 0;
		ringPanelY[i] = 0;
	}
	airGlow = 0;
	airGain = 1;
	airPeak = 1;
	airMie = 0;
	airH = 1;
	airTop = 1;
	airStrength = 0;
	lightCount = 0;
	memset(lightPos, 0, sizeof(lightPos));
	memset(lightCol, 0, sizeof(lightCol));
	memset(lightAir, 0, sizeof(lightAir));
	ambientDay = .5f;
	ambientDark = .015f;
	ambientSun[0] = ambientSun[1] = ambientSun[2] = 0;
	airLift = 0;
	ring = false;
	ringR = 1;
	ringAngle = 1;
	ringBandY = 1;
	ringNoiseLen = 1;
	ringLayerAlt = 0;
	ringLift = 1;
	ringPanelAngle = 0;
	ringPanelCount = 0;
	eyeAlt = 0;
	ringId = 0;
	ringInner = 0;
	ringOuter = 0;
	ringSeed = 0;
	shadowFogDensity = 0;
	for(int i=0; i<4; i++)
		shadowFogUp[i] = 0;
	for(int i=0; i<3; i++)
		shadowFogParams[i] = 0;
}

AuGLSLVolCloud::AuGLSLVolCloud(const QString& vertexName, const QString& fragmentName)
{
	m_VertexName = vertexName;
	m_FragmentName = fragmentName;
	m_Linked = false;
}

void AuGLSLVolCloud::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, m_VertexName, opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, m_FragmentName, opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");
	m_GLf->glBindFragDataLocation(m_Program, 1, "fragDist");

	m_GLf->glLinkProgram(m_Program);
	GLint linked = 0;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
	m_Linked = linked != 0;

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());
}

GLint AuGLSLVolCloud::Location(const char* name)
{
	QHash<QByteArray, GLint>::const_iterator it = m_Locations.constFind(QByteArray::fromRawData(name, (int)strlen(name)));
	if(it != m_Locations.constEnd())
		return *it;
	GLint loc = m_GLf->glGetUniformLocation(m_Program, name);
	m_Locations.insert(QByteArray(name), loc);
	return loc;
}

void AuGLSLVolCloud::Use()
{
	m_GLf->glUseProgram(m_Program);
}

void AuGLSLVolCloud::Set1i(const char* name, int v)
{
	m_GLf->glUniform1i(Location(name), v);
}

void AuGLSLVolCloud::Set1f(const char* name, float v)
{
	m_GLf->glUniform1f(Location(name), v);
}

void AuGLSLVolCloud::Set2f(const char* name, float a, float b)
{
	m_GLf->glUniform2f(Location(name), a, b);
}

void AuGLSLVolCloud::Set3f(const char* name, float a, float b, float c)
{
	m_GLf->glUniform3f(Location(name), a, b, c);
}

void AuGLSLVolCloud::Set3p(const char* name, const AuPoint& p)
{
	m_GLf->glUniform3f(Location(name), (float)p.x, (float)p.y, (float)p.z);
}

void AuGLSLVolCloud::Set4f(const char* name, float a, float b, float c, float d)
{
	m_GLf->glUniform4f(Location(name), a, b, c, d);
}

void AuGLSLVolCloud::SetMatrix(const char* name, const AuMatrix4x4& m)
{
	SetUniformMatrix(m_GLf, Location(name), m);
}

AuPoint AuVolClouds::s_LightEye(0, 0, 0);
bool AuVolClouds::s_LightEyeOn = false;

void AuVolClouds::SetLightEye(const AuPoint& eyeSpace, bool on)
{
	s_LightEye = eyeSpace;
	s_LightEyeOn = on;
}

bool AuVolClouds::LightEyeOn()
{
	return s_LightEyeOn;
}

const AuPoint& AuVolClouds::LightEye()
{
	return s_LightEye;
}

AuPoint AuVolClouds::LightEyeHere() const
{
	return s_LightEyeOn ? s_LightEye : m_RE.EyeLocation();
}

AuVolClouds::AuVolClouds(AuGLEffects& re) : m_RE(re)
{
	m_March = 0;
	m_Blur = 0;
	m_Up = 0;
	m_Haze = 0;
	m_Globe = 0;
	m_Shadow = 0;
	m_RingMarch = 0;
	m_RingShadow = 0;
	m_Glare = 0;
	m_Temporal = 0;
	m_BodyCount = 0;
	m_TexNoise = 0;
	m_TexBlue = 0;
	m_EmptyVAO = 0;
	m_DepthFBO = 0;
	m_TexDepth = 0;
	m_MarchFBO = 0;
	m_BlurFBO = 0;
	m_BlurHFBO = 0;
	m_QuarterFBO = 0;
	m_HistFBO[0] = m_HistFBO[1] = 0;
	m_TexColor = 0;
	m_TexDist = 0;
	m_TexBlur = 0;
	m_TexBlurH = 0;
	m_TexQColor = 0;
	m_TexQDist = 0;
	m_TexHist[0] = m_TexHist[1] = 0;
	m_TexHistDist[0] = m_TexHistDist[1] = 0;
	m_DepthW = 0;
	m_DepthH = 0;
	m_DepthFormat = 0;
	m_LowW = 0;
	m_LowH = 0;
	m_HistW = 0;
	m_HistH = 0;
	m_HistOk = false;
	m_HistIdx = 0;
	m_HistValid = false;
	m_HistMs = 0;
	m_VolFrame = 0;
	m_ViewX = 0;
	m_ViewY = 0;
	m_ViewW = 0;
	m_ViewH = 0;
	m_Failed = false;
	m_Built = false;
	m_TanHalf[0] = m_TanHalf[1] = 1.f;
	m_DepthP[0] = m_DepthP[1] = 0.f;
	m_HistTan[0] = m_HistTan[1] = 1.f;
	m_HistLayer = 0.f;
	m_HistSurf = 0.f;
	m_Overhead = false;
}

AuVolClouds::~AuVolClouds()
{
	const bool glAlive = QOpenGLContext::currentContext() != 0;
	AuGLSLVolCloud* programs[10] = { m_March, m_Blur, m_Up, m_Haze, m_Globe, m_Shadow, m_RingMarch, m_RingShadow,
			m_Glare, m_Temporal };
	for(int i=0; i<10; i++)
		if(programs[i])
		{
			if(glAlive)
				programs[i]->DeleteProgram();
			delete programs[i];
		}
	if(!glAlive)
		return;
	for(QHash<quint32, GLuint>::const_iterator pi = m_RingProfiles.cbegin(); pi != m_RingProfiles.cend(); pi++)
	{
		GLuint tex = pi.value();
		m_RE.glDeleteTextures(1, &tex);
	}
	GLuint textures[6] = { m_TexNoise, m_TexBlue, m_TexDepth, m_TexColor, m_TexDist, m_TexBlur };
	m_RE.glDeleteTextures(6, textures);
	GLuint framebuffers[3] = { m_DepthFBO, m_MarchFBO, m_BlurFBO };
	m_RE.glDeleteFramebuffers(3, framebuffers);
	GLuint stage2Textures[7] = { m_TexBlurH, m_TexQColor, m_TexQDist, m_TexHist[0], m_TexHist[1], m_TexHistDist[0],
			m_TexHistDist[1] };
	m_RE.glDeleteTextures(7, stage2Textures);
	GLuint stage2Framebuffers[4] = { m_BlurHFBO, m_QuarterFBO, m_HistFBO[0], m_HistFBO[1] };
	m_RE.glDeleteFramebuffers(4, stage2Framebuffers);
	if(m_EmptyVAO)
		m_RE.glDeleteVertexArrays(1, &m_EmptyVAO);
}

bool AuVolClouds::Ready()
{
	if(m_Failed)
		return false;
	if(m_Built)
		return true;
	m_Built = true;
	GLint saved2D = 0, saved3D = 0;
	m_RE.glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved2D);
	m_RE.glGetIntegerv(GL_TEXTURE_BINDING_3D, &saved3D);
	const AuGLSLProgramOpt opt(m_RE.MaxLights(), &m_RE.GLSL());
	m_March = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloud.f");
	m_Blur = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudBlur.f");
	m_Up = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudUp.f");
	m_Haze = new AuGLSLVolCloud("VolCloudSphere.v", "VolCloudHaze.f");
	m_Globe = new AuGLSLVolCloud("VolCloudGlobe.v", "VolCloudGlobe.f");
	m_Shadow = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudShadow.f");
	m_RingMarch = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudRing.f");
	m_RingShadow = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudRingShadow.f");
	AuGLSLVolCloud* programs[8] = { m_March, m_Blur, m_Up, m_Haze, m_Globe, m_Shadow, m_RingMarch, m_RingShadow };
	GLint current = 0;
	m_RE.glGetIntegerv(GL_CURRENT_PROGRAM, &current);
	AuGLSLHoldSource(true);
	for(int i=0; i<8; i++)
	{
		programs[i]->Build(m_RE, opt);
		if(!programs[i]->Linked())
		{
			qWarning("AuVolClouds: program %d of 8 did not link; volumetric clouds disabled.", i);
			m_Failed = true;
		}
	}
	m_Glare = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudGlare.f");
	m_Glare->Build(m_RE, opt);
	m_Temporal = new AuGLSLVolCloud("VolCloudQuad.v", "VolCloudTemporal.f");
	m_Temporal->Build(m_RE, opt);
	AuGLSLHoldSource(false);
	m_RE.glUseProgram(current);
	if(m_Failed)
		return false;
	m_RE.glGenVertexArrays(1, &m_EmptyVAO);
	CreateCloudNoise();
	CreateBlueNoise();
	m_RE.glBindTexture(GL_TEXTURE_2D, saved2D);
	m_RE.glBindTexture(GL_TEXTURE_3D, saved3D);
	return true;
}

void AuVolClouds::CreateCloudNoise()
{
	int N = NOISE_SIZE;
	QVector<unsigned char> data(N*N*N*4);
	for(int zi=0; zi<N; zi++)
		for(int yi=0; yi<N; yi++)
			for(int xi=0; xi<N; xi++)
			{
				float x = (xi + .5f)/N, y = (yi + .5f)/N, z = (zi + .5f)/N;
				float perlin = NoiseValue(x, y, z, 4, 11)*.5f + NoiseValue(x, y, z, 8, 12)*.3f + NoiseValue(x, y, z, 16,
						13)*.2f;
				float w = NoiseWorley(x, y, z, 4, 21)*.6f + NoiseWorley(x, y, z, 8, 25)*.3f + NoiseWorley(x, y, z, 16,
						29)*.1f;
				float pw = (perlin - (1.f - w))/(w + .001f)*.5f + w*.55f + .1f;
				pw = pw < 0.f ? 0.f : pw > 1.f ? 1.f : pw;
				float g = NoiseWorley(x, y, z, 12, 33)*.7f + NoiseWorley(x, y, z, 24, 37)*.3f;
				float b = NoiseWorley(x, y, z, 24, 41)*.7f + NoiseWorley(x, y, z, 48, 43)*.3f;
				float a = NoiseValue(x, y, z, 12, 51)*.6f + NoiseValue(x, y, z, 24, 52)*.4f;
				unsigned char* d = &data[(zi*N*N + yi*N + xi)*4];
				d[0] = (unsigned char)(pw*255);
				d[1] = (unsigned char)(g*255);
				d[2] = (unsigned char)(b*255);
				d[3] = (unsigned char)(a*255);
			}
	for(int c=0; c<4; c++)
	{
		int lo = 255, hi = 0;
		for(int i=c; i<data.size(); i+=4)
		{
			if(data[i] < lo)
				lo = data[i];
			if(data[i] > hi)
				hi = data[i];
		}
		int range = hi > lo ? hi - lo : 1;
		for(int i=c; i<data.size(); i+=4)
			data[i] = (unsigned char)((data[i] - lo)*255/range);
	}
	m_RE.glGenTextures(1, &m_TexNoise);
	m_RE.glBindTexture(GL_TEXTURE_3D, m_TexNoise);
	m_RE.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	m_RE.glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, N, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
	m_RE.glGenerateMipmap(GL_TEXTURE_3D);
	m_RE.glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	m_RE.glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	m_RE.glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	m_RE.glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	m_RE.glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
}

void AuVolClouds::CreateBlueNoise()
{
	int N = 64;
	QVector<float> energy(N*N);
	QVector<unsigned char> rank(N*N, 0);
	QVector<char> used(N*N, 0);
	float kern[9][9];
	for(int y=-4; y<=4; y++)
		for(int x=-4; x<=4; x++)
			kern[y + 4][x + 4] = expf(-(x*x + y*y)/(2.f*1.9f*1.9f));
	for(int i=0; i<N*N; i++)
		energy[i] = NoiseHash(i%N, i/N, 3, 7)*.001f;
	for(int i=0; i<N*N; i++)
	{
		int best = 0;
		float low = 1000000000.f;
		for(int k=0; k<N*N; k++)
			if(!used[k] && energy[k] < low)
			{
				low = energy[k];
				best = k;
			}
		used[best] = 1;
		rank[best] = (unsigned char)(i*256/(N*N));
		int bx = best%N, by = best/N;
		for(int y=-4; y<=4; y++)
			for(int x=-4; x<=4; x++)
				energy[((by + y + N)%N)*N + (bx + x + N)%N] += kern[y + 4][x + 4];
	}
	m_RE.glGenTextures(1, &m_TexBlue);
	m_RE.glBindTexture(GL_TEXTURE_2D, m_TexBlue);
	m_RE.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	m_RE.glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, N, N, 0, GL_RED, GL_UNSIGNED_BYTE, rank.data());
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

void AuVolClouds::SetView(const AuMatrix4x4& projection, const AuMatrix4x4& model)
{
	m_Eye = model.UnProject(m_RE.EyeLocation());
	m_LightAt = model.UnProject(LightEyeHere());
	m_CamR = AuPoint(model[0], model[4], model[8]);
	m_CamU = AuPoint(model[1], model[5], model[9]);
	m_CamF = AuPoint(-model[2], -model[6], -model[10]);
	m_CamR.Unit();
	m_CamU.Unit();
	m_CamF.Unit();
	m_TanHalf[0] = (float)(1./fabs(projection[0]));
	m_TanHalf[1] = (float)(1./fabs(projection[5]));
	m_DepthP[0] = (float)projection[10];
	m_DepthP[1] = (float)projection[14];
}

bool AuVolClouds::Capture(const AuMatrix4x4& projection, const AuMatrix4x4& model, const int* rect)
{
	if(m_Failed)
		return false;
	SetView(projection, model);
	GLint viewport[4];
	m_RE.glGetIntegerv(GL_VIEWPORT, viewport);
	m_ViewX = viewport[0];
	m_ViewY = viewport[1];
	m_ViewW = viewport[2];
	m_ViewH = viewport[3];
	if(m_ViewW <= 0 || m_ViewH <= 0)
		return false;

	GLint source = 0;
	m_RE.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &source);
	GLint depthBits = 24, stencilBits = 0, type = GL_NONE;
	GLenum attachment = source ? GL_DEPTH_ATTACHMENT : GL_DEPTH;
	m_RE.glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
	m_RE.glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencilBits);
	m_RE.glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
	GLenum format = GL_DEPTH_COMPONENT24;
	if(stencilBits > 0)
		format = depthBits > 24 ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8;
	else if(type == GL_FLOAT)
		format = GL_DEPTH_COMPONENT32F;
	else if(depthBits == 16)
		format = GL_DEPTH_COMPONENT16;
	else if(depthBits > 24)
		format = GL_DEPTH_COMPONENT32;

	if(m_ViewW != m_DepthW || m_ViewH != m_DepthH || format != m_DepthFormat)
	{
		GLint saved = 0;
		m_RE.glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved);
		if(!m_TexDepth)
		{
			m_RE.glGenTextures(1, &m_TexDepth);
			m_RE.glGenFramebuffers(1, &m_DepthFBO);
		}
		m_RE.glBindTexture(GL_TEXTURE_2D, m_TexDepth);
		bool packed = format == GL_DEPTH24_STENCIL8 || format == GL_DEPTH32F_STENCIL8;
		m_RE.glTexImage2D(GL_TEXTURE_2D, 0, format, m_ViewW, m_ViewH, 0, packed ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT,
				format == GL_DEPTH32F_STENCIL8 ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : packed
						? GL_UNSIGNED_INT_24_8 : GL_UNSIGNED_INT, 0);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_DepthFBO);
		m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, packed ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
				m_TexDepth, 0);
		m_RE.glDrawBuffer(GL_NONE);
		m_RE.glReadBuffer(GL_NONE);
		GLenum status = m_RE.glCheckFramebufferStatus(GL_FRAMEBUFFER);
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, source);
		m_RE.glBindTexture(GL_TEXTURE_2D, saved);
		if(status != GL_FRAMEBUFFER_COMPLETE)
		{
			m_DepthW = m_DepthH = 0;
			if(VolCaptureFailed("framebuffer status", (unsigned)status))
				m_Failed = true;
			return false;
		}
		m_DepthW = m_ViewW;
		m_DepthH = m_ViewH;
		m_DepthFormat = format;
	}
	while(m_RE.glGetError() != GL_NO_ERROR)
		;
	m_RE.glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
	m_RE.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_DepthFBO);
	if(rect)
		m_RE.glBlitFramebuffer(rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3], rect[0] - m_ViewX, rect[1] - m_ViewY,
				rect[0] - m_ViewX + rect[2], rect[1] - m_ViewY + rect[3], GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	else
		m_RE.glBlitFramebuffer(m_ViewX, m_ViewY, m_ViewX + m_ViewW, m_ViewY + m_ViewH, 0, 0, m_ViewW, m_ViewH,
				GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	GLenum blitError = m_RE.glGetError();
	bool blitted = blitError == GL_NO_ERROR;
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, source);
	if(!blitted)
	{
		m_DepthW = m_DepthH = 0;
		if(VolCaptureFailed("blit error", (unsigned)blitError))
			m_Failed = true;
	}
	else
		s_VolCaptureFailures = 0;
	return blitted;
}

bool AuVolClouds::CreateHistTargets(int width, int height)
{
	if(width == m_HistW && height == m_HistH)
		return m_HistOk;
	if(!m_QuarterFBO)
	{
		m_RE.glGenFramebuffers(1, &m_QuarterFBO);
		m_RE.glGenFramebuffers(2, m_HistFBO);
		m_RE.glGenTextures(1, &m_TexQColor);
		m_RE.glGenTextures(1, &m_TexQDist);
		m_RE.glGenTextures(2, m_TexHist);
		m_RE.glGenTextures(2, m_TexHistDist);
	}
	int qw = (width + 1)/2 > 0 ? (width + 1)/2 : 1, qh = (height + 1)/2 > 0 ? (height + 1)/2 : 1;
	struct Target
	{
		GLuint							tex;
		GLenum							format;
		GLenum							base;
		GLenum							filter;
		int								w;
		int								h;
	};
	const Target targets[6] =
	{
		{ m_TexQColor, GL_RGBA16F, GL_RGBA, GL_NEAREST, qw, qh },
		{ m_TexQDist, GL_RG32F, GL_RG, GL_NEAREST, qw, qh },
		{ m_TexHist[0], GL_RGBA16F, GL_RGBA, GL_LINEAR, width, height },
		{ m_TexHist[1], GL_RGBA16F, GL_RGBA, GL_LINEAR, width, height },
		{ m_TexHistDist[0], GL_RG32F, GL_RG, GL_NEAREST, width, height },
		{ m_TexHistDist[1], GL_RG32F, GL_RG, GL_NEAREST, width, height }
	};
	for(int i=0; i<6; i++)
	{
		m_RE.glBindTexture(GL_TEXTURE_2D, targets[i].tex);
		m_RE.glTexImage2D(GL_TEXTURE_2D, 0, targets[i].format, targets[i].w, targets[i].h, 0, targets[i].base, GL_FLOAT, 0);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, targets[i].filter);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, targets[i].filter);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	const GLenum buffers[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_QuarterFBO);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_TexQColor, 0);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m_TexQDist, 0);
	m_RE.glDrawBuffers(2, buffers);
	bool complete = m_RE.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	for(int i=0; i<2; i++)
	{
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_HistFBO[i]);
		m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_TexHist[i], 0);
		m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m_TexHistDist[i], 0);
		m_RE.glDrawBuffers(2, buffers);
		complete = complete && m_RE.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}
	m_HistW = width;
	m_HistH = height;
	m_HistOk = complete;
	m_HistValid = false;
	return complete;
}

void AuVolClouds::CreateLowTargets(int width, int height)
{
	if(width == m_LowW && height == m_LowH)
		return;
	if(!m_MarchFBO)
	{
		m_RE.glGenFramebuffers(1, &m_MarchFBO);
		m_RE.glGenFramebuffers(1, &m_BlurFBO);
		m_RE.glGenTextures(1, &m_TexColor);
		m_RE.glGenTextures(1, &m_TexDist);
		m_RE.glGenTextures(1, &m_TexBlur);
	}
	if(!m_BlurHFBO)
	{
		m_RE.glGenFramebuffers(1, &m_BlurHFBO);
		m_RE.glGenTextures(1, &m_TexBlurH);
	}
	struct Target
	{
		GLuint							tex;
		GLenum							format;
		GLenum							base;
		GLenum							filter;
	};
	const Target targets[4] =
	{
		{ m_TexColor, GL_RGBA16F, GL_RGBA, GL_NEAREST },
		{ m_TexDist, GL_RG32F, GL_RG, GL_NEAREST },
		{ m_TexBlur, GL_RGBA16F, GL_RGBA, GL_LINEAR },
		{ m_TexBlurH, GL_RGBA16F, GL_RGBA, GL_NEAREST }
	};
	for(int i=0; i<4; i++)
	{
		m_RE.glBindTexture(GL_TEXTURE_2D, targets[i].tex);
		m_RE.glTexImage2D(GL_TEXTURE_2D, 0, targets[i].format, width, height, 0, targets[i].base, GL_FLOAT, 0);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, targets[i].filter);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, targets[i].filter);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_MarchFBO);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_TexColor, 0);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m_TexDist, 0);
	const GLenum buffers[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
	m_RE.glDrawBuffers(2, buffers);
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_BlurFBO);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_TexBlur, 0);
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_BlurHFBO);
	m_RE.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_TexBlurH, 0);
	m_LowW = width;
	m_LowH = height;
}

void AuVolClouds::BindTexture(AuGLSLVolCloud& p, const char* name, int unit, GLenum target, GLuint tex)
{
	m_RE.glActiveTexture(GL_TEXTURE0 + unit);
	m_RE.glBindTexture(target, tex);
	p.Set1i(name, unit);
}

void AuVolClouds::SetCommon(AuGLSLVolCloud& p, const AuVolCloudWorld& w)
{
	BindTexture(p, "texWxL", 10, GL_TEXTURE_2D, w.texLogWx);
	BindTexture(p, "texWx2", 11, GL_TEXTURE_2D, w.texWind);
	BindTexture(p, "texCloudNoise", 12, GL_TEXTURE_3D, m_TexNoise);
	p.Set2f("offWx", w.offSP, w.offVP);
	p.Set2f("wxCells", w.cells[0], w.cells[1]);
	p.Set1f("wxRadius", w.layerRadius);
	p.Set1f("wxNoiseAngle", -w.offVP*6.2831853f);
	p.Set4f("wxProfA", w.profA[0], w.profA[1], w.profA[2], w.profA[3]);
	p.Set4f("wxProfB", w.profB[0], w.profB[1], w.profB[2], w.profB[3]);
	p.Set3f("wxDustColor", w.dustColor[0], w.dustColor[1], w.dustColor[2]);
	p.Set1f("wxCloudScale", w.cloudScale);
	p.Set1f("wxLogRh", w.logRh);
	p.Set2f("wxWindRange", w.windLo, w.windHi);
	p.Set1i("labLevel2", 1);
	p.Set1f("wxLodOverride", -1.f);
	p.Set1i("stormCount", w.stormCount);
	m_RE.glUniform4fv(p.Location("stormC[0]"), 8, w.stormC);
	m_RE.glUniform4fv(p.Location("stormP[0]"), 8, w.stormP);
	float stormCos[8];
	for(int i=0; i<8; i++)
		stormCos[i] = cosf(w.stormC[i*4 + 3]);
	m_RE.glUniform1fv(p.Location("stormCos[0]"), 8, stormCos);
}

void AuVolClouds::SetCamera(AuGLSLVolCloud& p)
{
	p.Set3p("eyePos", m_Eye);
	p.Set3p("camF", m_CamF);
	p.Set3p("camR", m_CamR);
	p.Set3p("camU", m_CamU);
	p.Set2f("tanHalf", m_TanHalf[0], m_TanHalf[1]);
	p.Set2f("depthP", m_DepthP[0], m_DepthP[1]);
}

void AuVolClouds::SetRingShadow(AuGLSLVolCloud& p, const AuVolCloudWorld& w)
{
	p.Set1f("ringInner", w.ringInner);
	p.Set1f("ringOuter", w.ringId ? w.ringOuter : 0.f);
	BindTexture(p, "texRing", 3, GL_TEXTURE_2D, w.ringId ? RingProfile(w.ringId, w.ringSeed) : m_TexBlue);
}

void AuVolClouds::SetShadowFog(AuGLSLVolCloud& p, const AuVolCloudWorld& w)
{
	p.Set1f("shadowFogDensity", w.shadowFogDensity);
	p.Set4f("shadowFogUp", w.shadowFogUp[0], w.shadowFogUp[1], w.shadowFogUp[2], w.shadowFogUp[3]);
	p.Set3f("shadowFogParams", w.shadowFogParams[0], w.shadowFogParams[1], w.shadowFogParams[2]);
}

void AuVolClouds::FillShadowFog(AuVolCloudWorld& w, const AuMatrix4x4& model, float baseFogDensity)
{
	w.shadowFogDensity = baseFogDensity > 0.f ? baseFogDensity : 0.f;
	w.shadowFogParams[0] = 0.f;
	w.shadowFogParams[1] = 0.f;
	w.shadowFogParams[2] = 0.f;
	w.shadowFogUp[0] = w.shadowFogUp[1] = w.shadowFogUp[2] = w.shadowFogUp[3] = 0.f;
	const AuGLSL& glsl = m_RE.GLSL();
	if(glsl.FogLayerDensity() > 0.f && glsl.FogLayerTop() > 0.f)
	{
		AuPoint upLocal = model.UnProjectVector(glsl.FogLayerUpEye());
		upLocal.Unit();
		w.shadowFogUp[0] = (float)upLocal.x;
		w.shadowFogUp[1] = (float)upLocal.y;
		w.shadowFogUp[2] = (float)upLocal.z;
		w.shadowFogUp[3] = glsl.FogLayerCamAlt();
		w.shadowFogParams[0] = glsl.FogLayerDensity();
		w.shadowFogParams[1] = glsl.FogLayerTop();
		w.shadowFogParams[2] = glsl.FogLayerIntensity();
	}
}

GLuint AuVolClouds::RingProfile(quint32 id, float seed)
{
	QHash<quint32, GLuint>::const_iterator found = m_RingProfiles.constFind(id);
	if(found != m_RingProfiles.cend())
		return *found;
	int size = 4096;
	QVector<unsigned char> pixels(size*4);
	struct Line
	{
		static float Hash(float q)
		{
			float s = sinf(q*127.1f + 311.7f)*43758.5453f;
			return s - floorf(s);
		}
		static float Noise(float q)
		{
			float i = floorf(q);
			float f = q - i;
			f = f*f*(3.f - 2.f*f);
			return Hash(i)*(1.f - f) + Hash(i + 1.f)*f;
		}
		static float Layers(float q, int count)
		{
			float sum = 0.f, weight = .5f, total = 0.f;
			for(int i=0; i<count; i++)
			{
				sum += Noise(q + i*17.3f)*weight;
				total += weight;
				weight *= .62f;
				q *= 2.17f;
			}
			return sum/total;
		}
	};
	float regionEdge[12], regionLevel[12];
	float place = 0.f;
	for(int i=0; i<12; i++)
	{
		place += .03f + .16f*Line::Hash(seed*91.f + i*7.7f);
		regionEdge[i] = place;
		regionLevel[i] = .38f + .62f*Line::Hash(seed*53.f + i*3.3f);
	}
	const float thin[4] = { .13f + seed*.1f, .36f + seed*.08f, .71f + seed*.09f, .9f - seed*.06f };
	float gapA = .22f + fmodf(seed*7.31f, 1.f)*.2f, gapB = .58f + fmodf(seed*13.7f, 1.f)*.25f;
	for(int i=0; i<size; i++)
	{
		float x = (float)i/(size - 1);
		float level = regionLevel[0];
		for(int r=1; r<12; r++)
		{
			float t = MAX(MIN(1.f, (x*place - regionEdge[r - 1])/.012f + .5f), 0.f);
			level += (regionLevel[r] - level)*t*t*(3.f - 2.f*t);
		}
		float bands = Line::Layers(x*34.f + seed*61.f, 6);
		float fine = Line::Layers(x*310.f + seed*29.f, 5);
		float v = level*(.62f + .62f*bands)*(.74f + .52f*fine);
		float g1 = (x - gapA)/.009f, g2 = (x - gapB)/.0045f;
		v *= 1.f - .98f*expf(-g1*g1);
		v *= 1.f - .95f*expf(-g2*g2);
		for(int g=0; g<4; g++)
		{
			float d = (x - thin[g])/.0016f;
			v *= 1.f - .8f*expf(-d*d);
		}
		float edge = MIN(x, 1.f - x);
		v *= MAX(MIN(1.f, edge/.025f), 0.f);
		float tone = .44f + .17f*Line::Layers(x*9.f + seed*17.f, 4);
		float warm = (Line::Layers(x*5.f + seed*43.f, 3) - .5f)*.16f;
		pixels[i*4] = (unsigned char)(MAX(MIN(1.f, tone + warm), 0.f)*255.f);
		pixels[i*4 + 1] = (unsigned char)(MAX(MIN(1.f, tone), 0.f)*255.f);
		pixels[i*4 + 2] = (unsigned char)(MAX(MIN(1.f, tone - warm), 0.f)*255.f);
		pixels[i*4 + 3] = (unsigned char)(MAX(MIN(1.f, v), 0.f)*255.f);
	}
	GLint saved = 0;
	m_RE.glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved);
	GLuint tex = 0;
	m_RE.glGenTextures(1, &tex);
	m_RE.glBindTexture(GL_TEXTURE_2D, tex);
	m_RE.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	m_RE.glGenerateMipmap(GL_TEXTURE_2D);
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	m_RE.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	m_RE.glBindTexture(GL_TEXTURE_2D, saved);
	m_RingProfiles.insert(id, tex);
	return tex;
}

void AuVolClouds::DrawShadow(const AuVolCloudWorld& w, float strength)
{
	StateKeeper keep(m_RE);
	m_RE.glDisable(GL_DEPTH_TEST);
	m_RE.glDisable(GL_CULL_FACE);
	m_RE.glDepthMask(GL_FALSE);
	m_RE.glEnable(GL_BLEND);
	m_RE.glBlendFunc(GL_DST_COLOR, GL_ZERO);
	AuGLSLVolCloud& p = *m_Shadow;
	p.Use();
	SetCommon(p, w);
	SetCamera(p);
	BindTexture(p, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
	p.Set3p("sunPos", w.sunPos);
	p.Set1f("cloudRadius", w.layerRadius);
	p.Set1f("shadowStrength", strength);
	SetRingShadow(p, w);
	SetShadowFog(p, w);
	m_RE.glBindVertexArray(m_EmptyVAO);
	m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
}

void AuVolClouds::DrawHaze(const AuVolCloudWorld& w, AuGLVAO& sphere, const AuMatrix4x4& pmv, float ambient)
{
	if(w.profA[3] <= 0.f && w.profB[0] <= 0.f && w.profB[1] <= 0.f)
		return;
	StateKeeper keep(m_RE);
	m_RE.glDisable(GL_CULL_FACE);
	m_RE.glDepthMask(GL_FALSE);
	m_RE.glDepthFunc(GL_LEQUAL);
	m_RE.glEnable(GL_BLEND);
	m_RE.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	AuGLSLVolCloud& p = *m_Haze;
	p.Use();
	SetCommon(p, w);
	p.SetMatrix("pmv", pmv);
	p.Set1f("ambient", ambient);
	p.Set3p("sunPos", w.sunPos);
	p.Set3f("sunColor", w.sunColor[0], w.sunColor[1], w.sunColor[2]);
	p.Set1f("sunAtten", w.sunAtten);
	p.Set1f("sunRadius", w.sunRadius);
	p.Set3p("eyePos", m_Eye);
	float low = w.layerRadius - w.surfRadius;
	const float alts[2] = { low*.35f, low*.75f };
	double eyeRadius = m_LightAt.Length();
	bool above = eyeRadius > w.surfRadius + alts[1];
	double band = MAX(100., (double)low*.1);
	for(int i=0; i<2; i++)
	{
		int layer = above ? i : 1 - i;
		if(m_Overhead && w.surfRadius + alts[layer] >= eyeRadius)
			continue;
		p.Set1f("layer", (float)layer);
		p.Set1f("layerOpacity", 1.1f);
		double below = MAX(MIN(1., (w.surfRadius + alts[layer] - eyeRadius)/band*.5 + .5), 0.);
		below = below*below*(3. - 2.*below);
		p.Set1f("eyeBelow", (float)below);
		p.Set1f("cloudLayerRadius", w.surfRadius + alts[layer]);
		sphere.DrawGL();
	}
}

void AuVolClouds::ClearBodies()
{
	m_BodyCount = 0;
}

void AuVolClouds::AddBody(const AuPoint& eyeCenter, double radius, quint32 id)
{
	if(m_BodyCount >= VOL_BODIES)
		return;
	m_BodyEye[m_BodyCount] = eyeCenter;
	m_BodyRadius[m_BodyCount] = radius;
	m_BodyId[m_BodyCount] = id;
	m_BodyCount++;
}

void AuVolClouds::FillAir(AuVolCloudWorld& w, const QColor& air, float density, float fog, double eyeAlt, float top, bool scatter)
{
	double H = top*.6;
	double peak = MAX(MAX(air.blueF(), air.greenF()), air.redF());
	if(peak <= 0.)
		peak = 1.;
	const double n[3] = { air.redF()/peak, air.greenF()/peak, air.blueF()/peak };
	double dens = density/.5;
	double thin = w.ring ? .25 : 1.;
	double tau = .16*dens*thin, sunTau = .47*dens, fogK = (.02 + .06*fog)*thin;
	for(int c=0; c<3; c++)
	{
		w.airBeta[c] = (float)(sunTau*pow(n[c], 4)/H);
		w.airTint[c] = (float)(tau*pow(n[c], 2.5)/H);
	}
	w.airGain = w.ring ? 7.f : 3.4f;
	w.airPeak = w.ring ? .62f : 1.f;
	w.airMie = (float)(fogK*dens/H);
	w.airH = (float)H;
	w.airTop = top;
	w.eyeAlt = (float)eyeAlt;
	float s = 0.f;
	if(scatter)
	{
		s = (float)(1. - (eyeAlt - top*.6)/(top*.4));
		s = s < 0.f ? 0.f : s > 1.f ? 1.f : s;
	}
	w.airStrength = s;
}

void AuVolClouds::FillLights(AuVolCloudWorld& w, const AuMatrix4x4& model, quint32 selfId, double surfRadius, float starLight)
{
	struct Item
	{
		AuPoint							pos;
		float							col[3];
		float							air;
		double							score;
	};
	Item items[MAX_SUNS + VOL_BODIES];
	int count = 0;
	AuPoint eye = model.UnProject(LightEyeHere());
	AuPoint up = eye;
	bool sphere = !w.ring;
	if(sphere)
		up.Unit();
	else
	{
		up = AuPoint(-eye.x, 0., w.ringR - eye.z);
		up.Unit();
	}
	float best[3] = { 0.f, 0.f, 0.f };
	AuPoint bestPos;
	double bestE = 0, bestAbove = 0;
	for(int i=0; i<MAX_SUNS; i++)
	{
		const AuGLSun& sun = m_RE.Sun(i);
		if(!sun.m_Enabled || !(sun.m_Attenuation > 0))
			continue;
		AuPoint pos = model.UnProject(sun.m_LocX, sun.m_LocY, sun.m_LocZ);
		AuPoint to(pos.x - eye.x, pos.y - eye.y, pos.z - eye.z);
		double dist2 = to.x*to.x + to.y*to.y + to.z*to.z;
		if(!(dist2 > 0))
			continue;
		to.Unit();
		double e = 1./(sun.m_Attenuation*dist2);
		Item& it = items[count++];
		it.pos = pos;
		it.col[0] = (float)(sun.m_ColorR*e);
		it.col[1] = (float)(sun.m_ColorG*e);
		it.col[2] = (float)(sun.m_ColorB*e);
		it.air = 1.f;
		double raw = MAX(MAX(it.col[2], it.col[1]), it.col[0]);
		double above = sphere ? (up.x*to.x + up.y*to.y + up.z*to.z + .15)/.3 : 1.;
		above = above < 0. ? 0. : above > 1. ? 1. : above;
		it.score = raw*(.02 + above);
		if(raw > bestE)
		{
			bestE = raw;
			bestPos = pos;
			bestAbove = above;
			for(int c=0; c<3; c++)
				best[c] = it.col[c];
		}
	}
	float bodyLight = 0.f;
	if(bestE > 0)
		for(int i=0; i<m_BodyCount; i++)
		{
			if(m_BodyId[i] == selfId)
				continue;
			AuPoint pos = model.UnProject(m_BodyEye[i].x, m_BodyEye[i].y, m_BodyEye[i].z);
			AuPoint to(pos.x - eye.x, pos.y - eye.y, pos.z - eye.z);
			double dist = to.Length();
			if(dist <= m_BodyRadius[i])
				continue;
			to.Unit();
			AuPoint toSun(bestPos.x - pos.x, bestPos.y - pos.y, bestPos.z - pos.z);
			toSun.Unit();
			double cosPhi = -(to.x*toSun.x + to.y*toSun.y + to.z*toSun.z);
			double phi = acos(cosPhi < -1. ? -1. : cosPhi > 1. ? 1. : cosPhi);
			double lambert = (sin(phi) + (PI - phi)*cos(phi))/PI;
			double ang = m_BodyRadius[i]/dist;
			double e = 2.6*sqrt(.3*ang*ang*(lambert > 0. ? lambert : 0.));
			e = e > 1. ? 1. : e;
			if(e < .004)
				continue;
			double above = sphere ? (up.x*to.x + up.y*to.y + up.z*to.z + .1)/.2 : 1.;
			above = above < 0. ? 0. : above > 1. ? 1. : above;
			bodyLight += (float)(e*above);
			if(above <= 0.)
				continue;
			Item& it = items[count++];
			it.pos = pos;
			float scale = (float)(e/bestE);
			for(int c=0; c<3; c++)
				it.col[c] = best[c]*scale;
			it.air = .3f;
			it.score = e*above;
		}
	w.lightCount = 0;
	while(w.lightCount < 4)
	{
		int top = -1;
		for(int i=0; i<count; i++)
			if(items[i].score > 0. && (top < 0 || items[i].score > items[top].score))
				top = i;
		if(top < 0)
			break;
		int n = w.lightCount++;
		w.lightPos[n*3] = (float)items[top].pos.x;
		w.lightPos[n*3 + 1] = (float)items[top].pos.y;
		w.lightPos[n*3 + 2] = (float)items[top].pos.z;
		for(int c=0; c<3; c++)
			w.lightCol[n*3 + c] = items[top].col[c];
		w.lightAir[n] = items[top].air;
		items[top].score = 0.;
	}
	Q_UNUSED(surfRadius);
	w.airGlow = starLight*.14f;
	w.ambientDay = .5f;
	w.ambientDark = starLight*.07f + bodyLight*.05f;
	w.ambientSun[0] = (float)bestPos.x;
	w.ambientSun[1] = (float)bestPos.y;
	w.ambientSun[2] = (float)bestPos.z;
	w.airLift = w.ring ? 0.f : bodyLight*(1.f - (float)bestAbove);
	if(w.airLift > .025f)
		w.airLift = .025f;
}

void AuVolClouds::SetAir(AuGLSLVolCloud& p, const AuVolCloudWorld& w)
{
	p.Set3f("airBeta", w.airBeta[0], w.airBeta[1], w.airBeta[2]);
	p.Set3f("airTint", w.airTint[0], w.airTint[1], w.airTint[2]);
	p.Set1f("airGain", w.airGain);
	p.Set1f("airPeak", w.airPeak);
	p.Set1f("airMie", w.airMie);
	p.Set1f("airH", w.airH);
	p.Set1f("airStrength", w.airStrength);
	p.Set3f("airGlow", w.airGlow, w.airGlow, w.airGlow);
	p.Set1f("airGround", w.surfRadius);
	p.Set1i("lightCount", w.lightCount);
	m_RE.glUniform3fv(p.Location("lightPos[0]"), 4, w.lightPos);
	m_RE.glUniform3fv(p.Location("lightCol[0]"), 4, w.lightCol);
	m_RE.glUniform1fv(p.Location("lightAir[0]"), 4, w.lightAir);
	p.Set1f("ambientDay", w.ambientDay);
	p.Set1f("ambientDark", w.ambientDark);
	p.Set3f("ambientSun", w.ambientSun[0], w.ambientSun[1], w.ambientSun[2]);
	p.Set1f("airLift", w.airLift);
	p.Set1f("cloudGain", 1.f);
}

void AuVolClouds::SetRing(AuGLSLVolCloud& p, const AuVolCloudWorld& w)
{
	p.Set1f("ringR", w.ringR);
	p.Set1f("ringAngle", w.ringAngle);
	p.Set1f("ringBandY", w.ringBandY);
	p.Set1f("ringNoiseLen", w.ringNoiseLen);
	p.Set1f("ringLayerAlt", w.ringLayerAlt);
	p.Set1f("ringLift", w.ringLift);
	p.Set1f("ringPanelAngle", w.ringPanelAngle);
	p.Set1f("ringPanelCount", w.ringPanelCount);
	p.Set3f("ringPanelX", w.ringPanelX[0], w.ringPanelX[1], w.ringPanelX[2]);
	p.Set3f("ringPanelY", w.ringPanelY[0], w.ringPanelY[1], w.ringPanelY[2]);
	p.Set3p("ringSun", w.sunPos);
	p.Set1f("eyeAlt", w.eyeAlt);
}

void AuVolClouds::Composite(int, int, float fade, GLint framebuffer, GLuint color, GLuint dist)
{
	{
		AuGLSLVolCloud& p = *m_Blur;
		p.Use();
		BindTexture(p, "texDist", 2, GL_TEXTURE_2D, dist);
		p.Set1i("blurOn", 1);
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_BlurHFBO);
		BindTexture(p, "texCur", 0, GL_TEXTURE_2D, color);
		m_RE.glUniform2i(p.Location("blurAxis"), 1, 0);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_BlurFBO);
		BindTexture(p, "texCur", 0, GL_TEXTURE_2D, m_TexBlurH);
		m_RE.glUniform2i(p.Location("blurAxis"), 0, 1);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
	}

	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	m_RE.glViewport(m_ViewX, m_ViewY, m_ViewW, m_ViewH);
	m_RE.glEnable(GL_BLEND);
	m_RE.glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	{
		AuGLSLVolCloud& p = *m_Up;
		p.Use();
		BindTexture(p, "texCloud", 0, GL_TEXTURE_2D, m_TexBlur);
		BindTexture(p, "texDist", 1, GL_TEXTURE_2D, dist);
		BindTexture(p, "texDepth", 2, GL_TEXTURE_2D, m_TexDepth);
		SetCamera(p);
		p.Set1f("fade", fade);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
	}
}

void AuVolClouds::DrawRingShadow(const AuVolCloudWorld& w, float strength)
{
	StateKeeper keep(m_RE);
	m_RE.glDisable(GL_DEPTH_TEST);
	m_RE.glDisable(GL_CULL_FACE);
	m_RE.glDepthMask(GL_FALSE);
	m_RE.glEnable(GL_BLEND);
	m_RE.glBlendFunc(GL_DST_COLOR, GL_ZERO);
	AuGLSLVolCloud& p = *m_RingShadow;
	p.Use();
	SetCommon(p, w);
	SetRing(p, w);
	SetCamera(p);
	BindTexture(p, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
	p.Set1f("shadowStrength", strength);
	SetShadowFog(p, w);
	m_RE.glBindVertexArray(m_EmptyVAO);
	m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
}

void AuVolClouds::DrawRingVolume(const AuVolCloudWorld& w, float fade, int scalePercent)
{
	StateKeeper keep(m_RE);
	int divisor = (scalePercent >= 100 ? 1 : scalePercent >= 50 ? 2 : 4);
	int lowW = m_ViewW/divisor > 0 ? m_ViewW/divisor : 1, lowH = m_ViewH/divisor > 0 ? m_ViewH/divisor : 1;
	CreateLowTargets(lowW, lowH);
	m_RE.glDisable(GL_DEPTH_TEST);
	m_RE.glDisable(GL_CULL_FACE);
	m_RE.glDisable(GL_BLEND);
	m_RE.glDepthMask(GL_FALSE);
	m_RE.glBindVertexArray(m_EmptyVAO);
	m_RE.glViewport(0, 0, lowW, lowH);
	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_MarchFBO);
	{
		AuGLSLVolCloud& p = *m_RingMarch;
		p.Use();
		SetCommon(p, w);
		SetRing(p, w);
		SetAir(p, w);
		SetCamera(p);
		BindTexture(p, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
		BindTexture(p, "texBlue", 8, GL_TEXTURE_2D, m_TexBlue);
		p.Set1f("pixelAngle", m_TanHalf[1]*2.f/lowH);
		p.Set2f("slab", -.1f, 2.6f);
		p.Set1f("reach", w.ringR*w.ringAngle*1.5f);
		p.Set1i("volSamples", VOL_STEPS);
		p.Set1i("lightTaps", 3);
		p.Set4f("cloudColor", w.cloudColor[0], w.cloudColor[1], w.cloudColor[2], 1.f);
		p.Set1i("flashCount", w.flashCount);
		m_RE.glUniform4fv(p.Location("flashP[0]"), 8, w.flash);
		p.Set1f("flashRadius", .0035f);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
	}
	Composite(lowW, lowH, fade, keep.Framebuffer(), m_TexColor, m_TexDist);
	DrawGlare(w);
}

void AuVolClouds::DrawVolume(const AuVolCloudWorld& w, float, int scalePercent)
{
	StateKeeper keep(m_RE);
	int divisor = (scalePercent >= 100 ? 1 : scalePercent >= 50 ? 2 : 4);
	int lowW = m_ViewW/divisor > 0 ? m_ViewW/divisor : 1, lowH = m_ViewH/divisor > 0 ? m_ViewH/divisor : 1;
	CreateLowTargets(lowW, lowH);
	m_RE.glDisable(GL_DEPTH_TEST);
	m_RE.glDisable(GL_CULL_FACE);
	m_RE.glDisable(GL_BLEND);
	m_RE.glDepthMask(GL_FALSE);
	m_RE.glBindVertexArray(m_EmptyVAO);

	const bool outsideCloudTop = m_Eye.Length() > w.layerRadius + 2.6*w.liftFeet;
	bool temporal = !outsideCloudTop && m_Temporal && m_Temporal->Linked() && CreateHistTargets(lowW, lowH);
	bool reuse = false;
	if(temporal)
	{
		qint64 now = QDateTime::currentMSecsSinceEpoch();
		const AuPoint moved(m_Eye.x - m_HistEye.x, m_Eye.y - m_HistEye.y, m_Eye.z - m_HistEye.z);
		double turn = m_CamF.x*m_HistF.x + m_CamF.y*m_HistF.y + m_CamF.z*m_HistF.z;
		reuse = m_HistValid && now >= m_HistMs && now - m_HistMs < 250 && m_HistLayer == w.layerRadius
				&& m_HistSurf == w.surfRadius &&
				moved.Length() < 5000. && turn > .94 && m_HistTan[0] == m_TanHalf[0] && m_HistTan[1] == m_TanHalf[1];
		m_HistMs = now;
	}
	else
		m_HistValid = false;
	static const int gridOff[4][2] = { { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };
	int stride = reuse ? 2 : 1;
	int offX = reuse ? gridOff[m_VolFrame & 3][0] : 0, offY = reuse ? gridOff[m_VolFrame & 3][1] : 0;
	m_RE.glViewport(0, 0, reuse ? (lowW + 1)/2 : lowW, reuse ? (lowH + 1)/2 : lowH);

	m_RE.glBindFramebuffer(GL_FRAMEBUFFER, reuse ? m_QuarterFBO : m_MarchFBO);
	{
		AuGLSLVolCloud& p = *m_March;
		p.Use();
		SetCommon(p, w);
		SetCamera(p);
		BindTexture(p, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
		BindTexture(p, "texBlue", 8, GL_TEXTURE_2D, m_TexBlue);
		p.Set1i("volFlags", VOL_FLAGS);
		p.Set1i("deckSplit", 1);
		p.Set1f("pixelAngle", m_TanHalf[1]*2.f/lowH);
		p.Set1f("layerRadius", w.layerRadius);
		p.Set1f("liftFeet", w.liftFeet);
		p.Set2f("slab", -.1f, 2.6f);
		p.Set1i("volSamples", VOL_STEPS);
		p.Set1i("frameIndex", temporal ? (int)(m_VolFrame & 0xffff) : 0);
		m_RE.glUniform4i(p.Location("marchGrid"), offX, offY, stride, 0);
		p.Set2f("marchSize", (float)lowW, (float)lowH);
		p.Set1i("marchFast", 1);
		p.Set1i("lightTaps", 3);
		p.Set4f("cloudColor", w.cloudColor[0], w.cloudColor[1], w.cloudColor[2], 1.f);
		SetAir(p, w);
		p.Set1i("flashCount", w.flashCount);
		m_RE.glUniform4fv(p.Location("flashP[0]"), 8, w.flash);
		p.Set1f("flashRadius", .0035f);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
	}

	GLuint color = m_TexColor, dist = m_TexDist;
	m_RE.glViewport(0, 0, lowW, lowH);
	if(temporal)
	{
		int next = 1 - m_HistIdx;
		m_RE.glBindFramebuffer(GL_FRAMEBUFFER, m_HistFBO[next]);
		AuGLSLVolCloud& t = *m_Temporal;
		t.Use();
		BindTexture(t, "texFresh", 0, GL_TEXTURE_2D, reuse ? m_TexQColor : m_TexColor);
		BindTexture(t, "texFreshDist", 1, GL_TEXTURE_2D, reuse ? m_TexQDist : m_TexDist);
		BindTexture(t, "texHist", 2, GL_TEXTURE_2D, m_TexHist[m_HistIdx]);
		BindTexture(t, "texHistDist", 3, GL_TEXTURE_2D, m_TexHistDist[m_HistIdx]);
		BindTexture(t, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
		SetCamera(t);
		m_RE.glUniform4i(t.Location("marchGrid"), offX, offY, stride, 0);
		t.Set2f("marchSize", (float)lowW, (float)lowH);
		t.Set3p("eyeShift", AuPoint(m_Eye.x - m_HistEye.x, m_Eye.y - m_HistEye.y, m_Eye.z - m_HistEye.z));
		t.Set3p("prevF", m_HistF);
		t.Set3p("prevR", m_HistR);
		t.Set3p("prevU", m_HistU);
		t.Set2f("prevTan", m_HistTan[0], m_HistTan[1]);
		t.Set1f("histWeight", reuse ? 1.f : 0.f);
		m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
		m_HistIdx = next;
		m_HistValid = true;
		m_HistEye = m_Eye;
		m_HistF = m_CamF;
		m_HistR = m_CamR;
		m_HistU = m_CamU;
		m_HistTan[0] = m_TanHalf[0];
		m_HistTan[1] = m_TanHalf[1];
		m_HistLayer = w.layerRadius;
		m_HistSurf = w.surfRadius;
		color = m_TexHist[next];
		dist = m_TexHistDist[next];
	}
	m_VolFrame++;

	Composite(lowW, lowH, 1.f, keep.Framebuffer(), color, dist);
	DrawGlare(w);
}

void AuVolClouds::DrawGlare(const AuVolCloudWorld& w)
{
	if(!m_Glare || !m_Glare->Linked())
		return;
	AuPoint toSun(w.sunPos.x - m_Eye.x, w.sunPos.y - m_Eye.y, w.sunPos.z - m_Eye.z);
	toSun.Unit();
	float ahead = (float)(toSun.x*m_CamF.x + toSun.y*m_CamF.y + toSun.z*m_CamF.z);
	if(ahead < .05f)
		return;
	float u = (float)(toSun.x*m_CamR.x + toSun.y*m_CamR.y + toSun.z*m_CamR.z)/ahead/m_TanHalf[0]*.5f + .5f;
	float v = (float)(toSun.x*m_CamU.x + toSun.y*m_CamU.y + toSun.z*m_CamU.z)/ahead/m_TanHalf[1]*.5f + .5f;
	if(u < -.05f || u > 1.05f || v < -.05f || v > 1.05f)
		return;
	AuPoint up = m_Eye;
	if(w.ring)
		up = AuPoint(-m_Eye.x, 0., w.ringR - m_Eye.z);
	up.Unit();
	float elevation = (float)(toSun.x*up.x + toSun.y*up.y + toSun.z*up.z);
	float rise = MAX(MIN(1.f, (elevation + .03f)/.15f), 0.f);
	if(rise <= 0.f)
		return;
	m_RE.glEnable(GL_BLEND);
	m_RE.glBlendFunc(GL_ONE, GL_ONE);
	AuGLSLVolCloud& p = *m_Glare;
	p.Use();
	BindTexture(p, "texCloud", 0, GL_TEXTURE_2D, m_TexBlur);
	BindTexture(p, "texDepth", 2, GL_TEXTURE_2D, m_TexDepth);
	p.Set2f("sunUV", u, v);
	p.Set1f("aspect", m_TanHalf[0]/m_TanHalf[1]);
	p.Set3f("glareColor", w.sunColor[0]*rise, w.sunColor[1]*rise, w.sunColor[2]*rise);
	m_RE.glDrawArrays(GL_TRIANGLES, 0, 3);
}

void AuVolClouds::DrawGlobe(const AuVolCloudWorld& w, AuGLVAO& sphere, const AuMatrix4x4& pmv, GLuint planetTexture, float atmR,
		float atmG, float atmB, float atmA, float ambient, bool lava, float fade, bool overlay)
{
	StateKeeper keep(m_RE);
	AuGLSLVolCloud& p = *m_Globe;
	p.Use();
	SetCommon(p, w);
	p.SetMatrix("pmv", pmv);
	p.Set1f("surfRadius", w.surfRadius);
	p.Set4f("atmosphereColor", atmR, atmG, atmB, atmA);
	BindTexture(p, "texPlanet", 0, GL_TEXTURE_2D, planetTexture);
	p.Set4f("cloudColor", w.cloudColor[0], w.cloudColor[1], w.cloudColor[2], 1.f);
	p.Set1f("ambient", ambient);
	p.Set3p("sunPos", w.sunPos);
	p.Set3f("sunColor", w.sunColor[0], w.sunColor[1], w.sunColor[2]);
	p.Set3f("sunsetColor", 1.f, .55f, .3f);
	p.Set1f("sunAtten", w.sunAtten);
	p.Set1f("sunRadius", w.sunRadius);
	p.Set3p("eyePos", m_Eye);
	p.Set1i("labLava", lava ? 1 : 0);
	SetRingShadow(p, w);
	p.Set1f("atmFar", 1.f);
	p.Set1f("farFade", fade);
	p.Set1i("farOverlay", overlay ? 1 : 0);
	p.Set2f("depthP", m_DepthP[0], m_DepthP[1]);
	if(overlay)
		BindTexture(p, "texDepth", 9, GL_TEXTURE_2D, m_TexDepth);
	p.Set1i("flashCount", w.flashCount);
	m_RE.glUniform4fv(p.Location("flashP[0]"), 8, w.flash);
	p.Set1f("flashRadius", .0035f);
	if(overlay)
	{
		m_RE.glDisable(GL_DEPTH_TEST);
		m_RE.glDepthMask(GL_FALSE);
		m_RE.glEnable(GL_BLEND);
		m_RE.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	sphere.DrawGL();
}
