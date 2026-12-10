// Copyright (c) 2026 OpenShores

#ifndef AUVOLCLOUDS_H
#define AUVOLCLOUDS_H

#include "auglsl.h"
#include "aumatrix4x4.h"
#include "aupoint.h"
#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QString>

class AuGLEffects;

enum
{
	VOL_BODIES = 32
};

struct AUGL_DLL AuVolCloudWorld
{
	GLuint								texLogWx;
	GLuint								texWind;
	float								offSP;
	float								offVP;
	float								cells[2];
	float								layerRadius;
	float								surfRadius;
	float								liftFeet;
	float								profA[4];
	float								profB[4];
	float								dustColor[3];
	float								cloudColor[3];
	float								cloudScale;
	float								logRh;
	float								windLo;
	float								windHi;
	int									stormCount;
	float								stormC[32];
	float								stormP[32];
	int									flashCount;
	float								flash[32];
	AuPoint								sunPos;
	float								sunColor[3];
	float								sunAtten;
	float								sunRadius;
	float								airBeta[3];
	float								airTint[3];
	float								airGlow;
	float								airGain;
	float								airPeak;
	float								airMie;
	float								airH;
	float								airTop;
	float								airStrength;
	int									lightCount;
	float								lightPos[12];
	float								lightCol[12];
	float								lightAir[4];
	float								ambientDay;
	float								ambientDark;
	float								ambientSun[3];
	float								airLift;
	bool								ring;
	float								ringR;
	float								ringAngle;
	float								ringBandY;
	float								ringNoiseLen;
	float								ringLayerAlt;
	float								ringLift;
	float								ringPanelAngle;
	float								ringPanelCount;
	float								ringPanelX[3];
	float								ringPanelY[3];
	float								eyeAlt;

	quint32								ringId;
	float								ringInner;
	float								ringOuter;
	float								ringSeed;
	float								shadowFogDensity;
	float								shadowFogUp[4];
	float								shadowFogParams[3];

	AuVolCloudWorld();
};

class AUGL_DLL AuGLSLVolCloud : public AuGLSLProgram
{
private:
	QString								m_VertexName;
	QString								m_FragmentName;
	QHash<QByteArray, GLint>			m_Locations;
	bool								m_Linked;

public:
	AuGLSLVolCloud(const QString& vertexName, const QString& fragmentName);

	virtual void Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt);

	virtual QString Name() const
	{
		return m_FragmentName;
	}

	inline bool Linked() const
	{
		return m_Linked;
	}

	GLint Location(const char* name);
	void Use();
	void Set1i(const char* name, int v);
	void Set1f(const char* name, float v);
	void Set2f(const char* name, float a, float b);
	void Set3f(const char* name, float a, float b, float c);
	void Set3p(const char* name, const AuPoint& p);
	void Set4f(const char* name, float a, float b, float c, float d);
	void SetMatrix(const char* name, const AuMatrix4x4& m);
};

class AUGL_DLL AuVolClouds
{
private:
	AuGLEffects&						m_RE;
	AuGLSLVolCloud*						m_March;
	AuGLSLVolCloud*						m_Blur;
	AuGLSLVolCloud*						m_Up;
	AuGLSLVolCloud*						m_Haze;
	AuGLSLVolCloud*						m_Globe;
	AuGLSLVolCloud*						m_Shadow;
	AuGLSLVolCloud*						m_RingMarch;
	AuGLSLVolCloud*						m_RingShadow;
	AuGLSLVolCloud*						m_Glare;
	AuGLSLVolCloud*						m_Temporal;
	QHash<quint32, GLuint>				m_RingProfiles;
	int									m_BodyCount;
	AuPoint								m_BodyEye[VOL_BODIES];
	double								m_BodyRadius[VOL_BODIES];
	quint32								m_BodyId[VOL_BODIES];
	GLuint								m_TexNoise;
	GLuint								m_TexBlue;
	GLuint								m_EmptyVAO;
	GLuint								m_DepthFBO;
	GLuint								m_TexDepth;
	GLuint								m_MarchFBO;
	GLuint								m_BlurFBO;
	GLuint								m_BlurHFBO;
	GLuint								m_QuarterFBO;
	GLuint								m_HistFBO[2];
	GLuint								m_TexColor;
	GLuint								m_TexDist;
	GLuint								m_TexBlur;
	GLuint								m_TexBlurH;
	GLuint								m_TexQColor;
	GLuint								m_TexQDist;
	GLuint								m_TexHist[2];
	GLuint								m_TexHistDist[2];
	int									m_DepthW;
	int									m_DepthH;
	GLenum								m_DepthFormat;
	int									m_LowW;
	int									m_LowH;
	int									m_HistW;
	int									m_HistH;
	bool								m_HistOk;
	int									m_HistIdx;
	bool								m_HistValid;
	qint64								m_HistMs;
	quint32								m_VolFrame;
	int									m_ViewX;
	int									m_ViewY;
	int									m_ViewW;
	int									m_ViewH;
	bool								m_Failed;
	bool								m_Built;
	AuPoint								m_Eye;
	AuPoint								m_CamF;
	AuPoint								m_CamR;
	AuPoint								m_CamU;
	float								m_TanHalf[2];
	float								m_DepthP[2];
	AuPoint								m_HistEye;
	AuPoint								m_HistF;
	AuPoint								m_HistR;
	AuPoint								m_HistU;
	float								m_HistTan[2];
	float								m_HistLayer;
	float								m_HistSurf;
	static AuPoint						s_LightEye;
	static bool							s_LightEyeOn;
	AuPoint								m_LightAt;
	bool								m_Overhead;

	AuPoint LightEyeHere() const;
	bool CreateHistTargets(int width, int height);
	void CreateBlueNoise();
	void CreateCloudNoise();
	void CreateLowTargets(int width, int height);
	void SetCommon(AuGLSLVolCloud& p, const AuVolCloudWorld& w);
	void SetCamera(AuGLSLVolCloud& p);
	void SetAir(AuGLSLVolCloud& p, const AuVolCloudWorld& w);
	void SetRing(AuGLSLVolCloud& p, const AuVolCloudWorld& w);
	void Composite(int lowW, int lowH, float fade, GLint framebuffer, GLuint color, GLuint dist);
	void BindTexture(AuGLSLVolCloud& p, const char* name, int unit, GLenum target, GLuint tex);
	void DrawGlare(const AuVolCloudWorld& w);
	void SetRingShadow(AuGLSLVolCloud& p, const AuVolCloudWorld& w);
	void SetShadowFog(AuGLSLVolCloud& p, const AuVolCloudWorld& w);
	GLuint RingProfile(quint32 id, float seed);

public:
	AuVolClouds(AuGLEffects& re);
	~AuVolClouds();

	bool Ready();

	static void SetLightEye(const AuPoint& eyeSpace, bool on);
	static bool LightEyeOn();
	static const AuPoint& LightEye();

	inline void SetOverhead(bool on)
	{
		m_Overhead = on;
	}

	bool Capture(const AuMatrix4x4& projection, const AuMatrix4x4& model, const int* rect = 0);
	void SetView(const AuMatrix4x4& projection, const AuMatrix4x4& model);

	void ClearBodies();
	void AddBody(const AuPoint& eyeCenter, double radius, quint32 id);
	void FillAir(AuVolCloudWorld& w, const QColor& air, float density, float fog, double eyeAlt, float top, bool scatter);
	void FillLights(AuVolCloudWorld& w, const AuMatrix4x4& model, quint32 selfId, double surfRadius, float starLight);
	void FillShadowFog(AuVolCloudWorld& w, const AuMatrix4x4& model, float baseFogDensity);

	void DrawRingShadow(const AuVolCloudWorld& w, float strength);
	void DrawRingVolume(const AuVolCloudWorld& w, float fade, int scalePercent);
	void DrawShadow(const AuVolCloudWorld& w, float strength);
	void DrawHaze(const AuVolCloudWorld& w, AuGLVAO& sphere, const AuMatrix4x4& pmv, float ambient);
	void DrawVolume(const AuVolCloudWorld& w, float ambient, int scalePercent);
	void DrawGlobe(const AuVolCloudWorld& w, AuGLVAO& sphere, const AuMatrix4x4& pmv, GLuint planetTexture, float atmR,
			float atmG, float atmB, float atmA, float ambient, bool lava, float fade, bool overlay);
};

#endif // AUVOLCLOUDS_H
