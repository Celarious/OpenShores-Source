//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: auglsl.cpp,v 1.183 2022/02/19 18:29:53 daveh Exp $
// Copyright (c) 2022 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#include "auglsl.h"
//
#include "augleffects.h"
#include "auglslerr.h"
#include "auglslconst.h"
#include "auscface.h"
#include "hashpack.h"
#include <QCursor>
#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QCoreApplication>
#include <QThread>
#include <limits>
#include <cmath>

const bool s_DebugGLSL = false;									// Set true to see debug messages generated in this file.

void AuGLVAO::SetBounds(const GLfloat* positions, unsigned int vertices, unsigned int stride)
{
	m_BoundsValid = false;
	if(!positions || !vertices || stride < 3) return;
	AuPoint boundsMin(positions[0], positions[1], positions[2]);
	AuPoint boundsMax(boundsMin);
	for(unsigned int index = 0; index < vertices; ++index)
	{
		const GLfloat* position = positions + index * stride;
		if(!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2])) return;
		boundsMin.x = qMin(boundsMin.x, double(position[0]));
		boundsMin.y = qMin(boundsMin.y, double(position[1]));
		boundsMin.z = qMin(boundsMin.z, double(position[2]));
		boundsMax.x = qMax(boundsMax.x, double(position[0]));
		boundsMax.y = qMax(boundsMax.y, double(position[1]));
		boundsMax.z = qMax(boundsMax.z, double(position[2]));
	}
	m_BoundsMin = boundsMin;
	m_BoundsMax = boundsMax;
	m_BoundsValid = true;
}

bool AuGLVAO::IntersectsFrustum(const AuViewFrustum& frustum, double padding) const
{
	if(!m_BoundsValid || !std::isfinite(padding) || padding < 0) return true;
	const AuPoint allowance(padding, padding, padding);
	return frustum.IntersectsBox(m_BoundsMin - allowance, m_BoundsMax + allowance);
}

bool AuGLVAO::IntersectsFrustum(const AuViewFrustum& frustum, const AuMatrix4x4& model, double padding) const
{
	if(!m_BoundsValid || !std::isfinite(padding) || padding < 0) return true;
	const AuPoint center = model.Project((m_BoundsMin + m_BoundsMax) * .5);
	const AuPoint extent = (m_BoundsMax - m_BoundsMin) * .5;
	const double* matrix = model.GLMatrix();
	const AuPoint transformedExtent(
		std::abs(matrix[0])*extent.x + std::abs(matrix[4])*extent.y + std::abs(matrix[8])*extent.z + padding,
		std::abs(matrix[1])*extent.x + std::abs(matrix[5])*extent.y + std::abs(matrix[9])*extent.z + padding,
		std::abs(matrix[2])*extent.x + std::abs(matrix[6])*extent.y + std::abs(matrix[10])*extent.z + padding);
	return frustum.IntersectsBox(center - transformedExtent, center + transformedExtent);
}

// Compressed source loaded from glsl.har. Only contains data during Initialize.
thread_local QHash<QString, QByteArray>	s_GLSLProgramSrc;

static void ReportSkyBoxShaderError(const QString& title, const QString& message)
{
	// Worker failures are harvested by the owning view. QWidget error dialogs
	// may only be created on the GUI thread; preserve them for ordinary builds.
	if(!QCoreApplication::instance()
		|| QThread::currentThread() != QCoreApplication::instance()->thread())
	{
		qWarning().noquote() << title << message;
		return;
	}
	AuGLSLErr dialog(title, message);
	dialog.exec();
}

static void LoadLegacySurfaceShaders()
{
	// Compile these source files into Qt resources so ordinary client builds
	// update legacy surface modes, city textures and lighting without repacking glsl.har.
	const char* names[] = {
		"ModelTexColor.f.glsl", "ModelTexColor.v.glsl",
		"ModelDepthAlpha.v.glsl", "ModelDepthAlpha.f.glsl", "ScDepthAlpha.f.glsl",
		"Sc.f.glsl", "ScFog.f.glsl", "ScGlobe.f.glsl", "ScGlobeFog.f.glsl", "ScRingworld.f.glsl", "ScRingworldFog.f.glsl",
		"Sc.v.glsl", "ScFog.v.glsl", "ScGlobe.v.glsl", "ScGlobeFog.v.glsl", "ScRingworld.v.glsl", "ScRingworldFog.v.glsl",
		"H_SunLight.glsl", "H_SunLightGlobe.glsl", "H_SunLightRingworld.glsl"
	};
	for(const char* name : names)
	{
		const QString fileName = QString::fromLatin1(name);
		QFile source(QStringLiteral(":/legacy-surface-shaders/") + fileName);
		if(source.open(QIODevice::ReadOnly)) s_GLSLProgramSrc.insert(fileName, qCompress(source.readAll()));
	}
}

static void LoadLegacyTerrainShaders()
{
	// The original terrain shader blends pavement coverage times texture alpha.
	// Keep its 18-entry pavement block separate from the modern seven-entry one.
	QFile pavement(QStringLiteral(":/legacy-surface-shaders/LegacyPavement.glsl"));
	if(!pavement.open(QIODevice::ReadOnly)) return;
	// Because this is a hard read on the shader directly, we need to account for potential CRLF ending
	const QByteArray block = pavement.readAll().replace("\r\n", "\n");
	const char* names[] = {"TerrainLit.f.glsl", "TerrainLitFlora.f.glsl", "RingworldTerrainLitFlora.f.glsl"};
	for(const char* name : names)
	{
		const QString fileName = QString::fromLatin1(name);
		QFile source(QStringLiteral(":/legacy-surface-shaders/") + fileName);
		if(!source.open(QIODevice::ReadOnly)) continue;
		QByteArray shader = source.readAll().replace("\r\n", "\n");
		shader.replace("texPavement[7]", "texPavement[18]");
		const int start = shader.indexOf("\t// Pavement\n");
		const int end = shader.indexOf("\n\t// ", start + 4) + 1;
		if(start < 0 || end <= start) continue;
		shader.replace(start, end - start, block);
		shader.replace("#version 150", "#version 150\nin vec4 vertRoadPaint;");
		s_GLSLProgramSrc.insert(QStringLiteral("Legacy") + fileName, qCompress(shader));
	}
	const char* vertices[] = {"TerrainLit.v.glsl", "TerrainLitFlora.v.glsl", "RingworldTerrainLitFlora.v.glsl"};
	for(const char* name : vertices)
	{
		const QString fileName = QString::fromLatin1(name);
		QFile source(QStringLiteral(":/legacy-surface-shaders/") + fileName);
		if(!source.open(QIODevice::ReadOnly)) continue;
		QByteArray shader = source.readAll().replace("\r\n", "\n");
		shader.replace("#version 150", "#version 150\nin vec4 roadPaint;\nout vec4 vertRoadPaint;");
		shader.replace("void main()\n{", "void main()\n{\n\tvertRoadPaint = roadPaint;");
		s_GLSLProgramSrc.insert(QStringLiteral("Legacy") + fileName, qCompress(shader));
	}
}

void AuGLSLHoldSource(bool hold)
{
	if(hold)
		Hashpack::ReadFiles(":glsl.har", s_GLSLProgramSrc);
	else
		s_GLSLProgramSrc.clear();
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

static void PackLineVertices(const AuPointArray& verts, bool closeBoundary, QVector<GLfloat>& position, int& vertices)
{
	vertices = verts.count();
	if(closeBoundary)
	{
		// Caller wants the boundary closed.
		if(verts.first() != verts.last())
			vertices++;				// An additional vertex is needed to close the boundary.
		else
			closeBoundary = false;	// Boundary is already closed.
	}

	// Copy vertices into gl array buffer.
	// This array buffer corresponds literally to the 'in vec4 position' variable in the vertex shader.
	position.resize(vertices*4);

	unsigned int pidx = 0;
	for(AuPointArray::const_iterator ti = verts.constBegin(); ti != verts.constEnd(); ti++)
	{
		position[pidx++] = (float)(*ti).x;
		position[pidx++] = (float)(*ti).y;
		position[pidx++] = (float)(*ti).z;
		position[pidx++] = (float)1;
	}

	if(closeBoundary)
	{
		position[pidx++] = (float)verts.first().x;
		position[pidx++] = (float)verts.first().y;
		position[pidx++] = (float)verts.first().z;
		position[pidx++] = (float)1;
	}
}

void AuGLVAO::CreateForLines(AuOpenGLFunctions& GLf, const AuPointArray& verts, bool closeBoundary, GLenum usage)
{
	if(verts.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	QVector<GLfloat> position;
	int vertices = 0;
	PackLineVertices(verts, closeBoundary, position, vertices);

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 1);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, position.size()*sizeof(GLfloat), position.constData(), usage);
	if(usage == GL_STATIC_DRAW)
		SetBounds(position.constData(), vertices, 4);
	GLf.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();
}

void AuGLVAO::UpdateForLines(AuOpenGLFunctions& GLf, const AuPointArray& verts, bool closeBoundary, GLenum usage)
{
	if(verts.isEmpty())
		return;

	if(!VAO())
	{
		CreateForLines(GLf, verts, closeBoundary, usage);
		return;
	}

	QVector<GLfloat> position;
	int vertices = 0;
	PackLineVertices(verts, closeBoundary, position, vertices);

	const GLsizeiptr bytes = GLsizeiptr(position.size()) * sizeof(GLfloat);
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	if(GLuint(vertices) == m_Vertices)
		GLf.glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, position.constData());
	else
	{
		GLf.glBufferData(GL_ARRAY_BUFFER, bytes, position.constData(), usage);
		SetVertexCount(GLuint(vertices));
	}
	if(usage == GL_STATIC_DRAW)
		SetBounds(position.constData(), vertices, 4);
	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void AuGLVAO::CreateForSprites(AuOpenGLFunctions& GLf, const QList<AuPointAlpha>& verts, GLenum usage)
{
	if(verts.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of vertices in the vertex array object.
	int vertices = verts.count();

	// Copy vertices into gl array buffer.
	// This array buffer corresponds literally to the 'in vec4 position' variable in the vertex shader.
	GLfloat* position = new GLfloat[vertices*4];

	unsigned int pidx = 0;
	for(QList<AuPointAlpha>::const_iterator ti = verts.constBegin(); ti != verts.constEnd(); ti++)
	{
		position[pidx++] = (float)(*ti).x;
		position[pidx++] = (float)(*ti).y;
		position[pidx++] = (float)(*ti).z;
		position[pidx++] = (float)(*ti).m_Alpha;
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 1);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	GLf.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] position;
}

void AuGLVAO::CreateForSpriteSizeColor(AuOpenGLFunctions& GLf, const QList<AuScPoint>& verts, GLenum usage)
{
	if(verts.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of vertices in the vertex array object.
	int vertices = verts.count();

	// Copy vertices into gl array buffer.
	// This array buffer corresponds literally to the 'in vec4 position' variable in the vertex shader.
	GLfloat* position = new GLfloat[vertices*4];
	GLfloat* color = new GLfloat[vertices*4];

	unsigned int pidx = 0;
	unsigned int cidx = 0;
	for(QList<AuScPoint>::const_iterator ti = verts.constBegin(); ti != verts.constEnd(); ti++)
	{
		position[pidx++] = (float)(*ti).x;
		position[pidx++] = (float)(*ti).y;
		position[pidx++] = (float)(*ti).z;
		position[pidx++] = (*ti).EffectIntensity();		// This is the sprite size.

		// Sprite color comes from the glow component of the point, including alpha.
		color[cidx++] = (float)(*ti).Glow().redF();
		color[cidx++] = (float)(*ti).Glow().greenF();
		color[cidx++] = (float)(*ti).Glow().blueF();
		color[cidx++] = (float)(*ti).Glow().alphaF();
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 2);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	GLf.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for colors and copy data into buffer
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, cidx*sizeof(GLfloat), color, usage);
	GLf.glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] position;
	delete [] color;
}

void AuGLVAO::CreateForSc(AuOpenGLFunctions& GLf, const AuScTriRenderList& tris, GLenum usage, quint8 effect)
{
	if(tris.isEmpty() || VAO()) return;
	AuScVertexData data;
	PrepareForSc(tris, effect, data);
	CreateForSc(GLf, data, usage);
	for(auto& buffer : data.buffers) buffer.clear();
}

void AuGLVAO::PrepareForSc(const AuScTriRenderList& tris, quint8 effect, AuScVertexData& data)
{
	data = AuScVertexData();
	//if(s_DebugGLSL)
		//qDebug() << "AuGLVAO::CreateForSc tris" << tris.count();
	if(tris.isEmpty())
		return;

	// Count triangles that will be used.
	int triCount = 0;
	for(AuScTriRenderList::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
		if(ti.key() == effect)
			triCount++;
	if(!triCount)
		return;	// None of the triangles have the surface effect.

	// Store count of triangles in the vertex array object.
	int vertices = triCount*3;

	// Copy surface triangles into gl array buffers.
	data.buffers[0].resize(vertices*4);
	GLfloat* positionShine = data.buffers[0].data();
	data.buffers[1].resize(vertices*4);
	GLfloat* normalReflect = data.buffers[1].data();
	data.buffers[2].resize(vertices*4);
	GLfloat* texCoordIndex = data.buffers[2].data();
	data.buffers[3].resize(vertices*4);
	GLfloat* texEffectAppl = data.buffers[3].data();
	data.buffers[4].resize(vertices*4);
	GLfloat* paintBuf = data.buffers[4].data();
	data.buffers[5].resize(vertices*4);
	GLfloat* glowBuf = data.buffers[5].data();

	unsigned int pidx = 0;
	unsigned int nidx = 0;
	unsigned int tidx = 0;
	unsigned int eidx = 0;
	unsigned int aidx = 0;
	unsigned int gidx = 0;
	for(AuScTriRenderList::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
	{
		if(ti.key() != effect)
			continue;

		// Get paint color, which could have come from the theme. That substitution was done when the render tris were collected.
		QColor paintColor((*ti).Paint());

		// Vertex 0
		positionShine[pidx++] = (float)(*ti).V0().x;
		positionShine[pidx++] = (float)(*ti).V0().y;
		positionShine[pidx++] = (float)(*ti).V0().z;
		positionShine[pidx++] = (*ti).Shine();

		AuPoint n0((*ti).V0().m_N);	// Normalize normals.
		n0.Unit();
		normalReflect[nidx++] = (float)n0.x;
		normalReflect[nidx++] = (float)n0.y;
		normalReflect[nidx++] = (float)n0.z;
		normalReflect[nidx++] = (*ti).Reflectivity();

		texCoordIndex[tidx++] = (*ti).V0().m_Tx;
		texCoordIndex[tidx++] = (*ti).V0().m_Ty;
		texCoordIndex[tidx++] = (*ti).TextureIndex();
		texCoordIndex[tidx++] = (*ti).Opacity();

		texEffectAppl[eidx++] = (*ti).V0().EffectTx();
		texEffectAppl[eidx++] = (*ti).V0().EffectTy();
		texEffectAppl[eidx++] = (*ti).V0().EffectIntensity();
		texEffectAppl[eidx++] = (*ti).EffectAppl() ? 1 : 0;	// This has become an on/off switch.

		paintBuf[aidx++] = paintColor.redF();
		paintBuf[aidx++] = paintColor.greenF();
		paintBuf[aidx++] = paintColor.blueF();
		paintBuf[aidx++] = paintColor.alphaF();

		//if((*ti).V0().Glow().redF() > 0)
			//qDebug() << "red glow" << (*ti).V0().Glow().redF() << "at" << (*ti).V0().x << (*ti).V0().y << (*ti).V0().z;
		glowBuf[gidx++] = (*ti).V0().Glow().redF();
		glowBuf[gidx++] = (*ti).V0().Glow().greenF();
		glowBuf[gidx++] = (*ti).V0().Glow().blueF();
		glowBuf[gidx++] = (*ti).SelfIllumination();

		// Vertex 1
		positionShine[pidx++] = (float)(*ti).V1().x;
		positionShine[pidx++] = (float)(*ti).V1().y;
		positionShine[pidx++] = (float)(*ti).V1().z;
		positionShine[pidx++] = (*ti).Shine();

		AuPoint n1((*ti).V1().m_N);	// Normalize normals.
		n1.Unit();
		normalReflect[nidx++] = (float)n1.x;
		normalReflect[nidx++] = (float)n1.y;
		normalReflect[nidx++] = (float)n1.z;
		normalReflect[nidx++] = (*ti).Reflectivity();

		texCoordIndex[tidx++] = (*ti).V1().m_Tx;
		texCoordIndex[tidx++] = (*ti).V1().m_Ty;
		texCoordIndex[tidx++] = (*ti).TextureIndex();
		texCoordIndex[tidx++] = (*ti).Opacity();

		texEffectAppl[eidx++] = (*ti).V1().EffectTx();
		texEffectAppl[eidx++] = (*ti).V1().EffectTy();
		texEffectAppl[eidx++] = (*ti).V1().EffectIntensity();
		texEffectAppl[eidx++] = (*ti).EffectAppl() ? 1 : 0;	// This has become an on/off switch.

		paintBuf[aidx++] = paintColor.redF();
		paintBuf[aidx++] = paintColor.greenF();
		paintBuf[aidx++] = paintColor.blueF();
		paintBuf[aidx++] = paintColor.alphaF();

		//if((*ti).V1().Glow().redF() > 0)
			//qDebug() << "red glow" << (*ti).V1().Glow().redF() << "at" << (*ti).V1().x << (*ti).V1().y << (*ti).V1().z;
		glowBuf[gidx++] = (*ti).V1().Glow().redF();
		glowBuf[gidx++] = (*ti).V1().Glow().greenF();
		glowBuf[gidx++] = (*ti).V1().Glow().blueF();
		glowBuf[gidx++] = (*ti).SelfIllumination();

		// Vertex 2
		positionShine[pidx++] = (float)(*ti).V2().x;
		positionShine[pidx++] = (float)(*ti).V2().y;
		positionShine[pidx++] = (float)(*ti).V2().z;
		positionShine[pidx++] = (*ti).Shine();

		AuPoint n2((*ti).V2().m_N);	// Normalize normals.
		n2.Unit();
		normalReflect[nidx++] = (float)n2.x;
		normalReflect[nidx++] = (float)n2.y;
		normalReflect[nidx++] = (float)n2.z;
		normalReflect[nidx++] = (*ti).Reflectivity();

		texCoordIndex[tidx++] = (*ti).V2().m_Tx;
		texCoordIndex[tidx++] = (*ti).V2().m_Ty;
		texCoordIndex[tidx++] = (*ti).TextureIndex();
		texCoordIndex[tidx++] = (*ti).Opacity();

		texEffectAppl[eidx++] = (*ti).V2().EffectTx();
		texEffectAppl[eidx++] = (*ti).V2().EffectTy();
		texEffectAppl[eidx++] = (*ti).V2().EffectIntensity();
		texEffectAppl[eidx++] = (*ti).EffectAppl() ? 1 : 0;	// This has become an on/off switch.

		paintBuf[aidx++] = paintColor.redF();
		paintBuf[aidx++] = paintColor.greenF();
		paintBuf[aidx++] = paintColor.blueF();
		paintBuf[aidx++] = paintColor.alphaF();

		//if((*ti).V2().Glow().redF() > 0)
			//qDebug() << "red glow" << (*ti).V2().Glow().redF() << "at" << (*ti).V2().x << (*ti).V2().y << (*ti).V2().z;
		glowBuf[gidx++] = (*ti).V2().Glow().redF();
		glowBuf[gidx++] = (*ti).V2().Glow().greenF();
		glowBuf[gidx++] = (*ti).V2().Glow().blueF();
		glowBuf[gidx++] = (*ti).SelfIllumination();
	}
}

void AuGLVAO::CreateForSc(AuOpenGLFunctions& GLf, const AuScVertexData& data, GLenum usage)
{
	const int vertices = data.Vertices();
	if(!vertices || VAO()) return;
	m_GLf = &GLf;
	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 6);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[0].size()*sizeof(GLfloat), data.buffers[0].constData(), usage);
	SetBounds(data.buffers[0].constData(), vertices, 4);
	GLf.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for normals and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[1].size()*sizeof(GLfloat), data.buffers[1].constData(), usage);
	GLf.glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for texture coords, shininess and topFace and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(2));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[2].size()*sizeof(GLfloat), data.buffers[2].constData(), usage);
	GLf.glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for effect texture coords and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(3));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[3].size()*sizeof(GLfloat), data.buffers[3].constData(), usage);
	GLf.glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for paint and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(4));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[4].size()*sizeof(GLfloat), data.buffers[4].constData(), usage);
	GLf.glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for glow and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(5));
	GLf.glBufferData(GL_ARRAY_BUFFER, data.buffers[5].size()*sizeof(GLfloat), data.buffers[5].constData(), usage);
	GLf.glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();
}

void AuGLVAO::CreateForBody(AuOpenGLFunctions& GLf, const QList<AuTriBody>& tris, GLenum usage)
{
	//qDebug() << "AuGLVAO::CreateForBody tris" << tris.count();
	if(tris.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of triangles in the vertex array object.
	int vertices = tris.count()*3;

	// Copy surface triangles into gl array buffers.
	// These array buffers correspond literally to the three 'in vec3' variables 'normal', 'position' and 'texCoordShine' in
	// the vertex shader. You can cram up to 4 floats in each array by using vec4's as the in variables.
	GLfloat* position = new GLfloat[vertices*3];
	GLfloat* normal = new GLfloat[vertices*3];
	GLfloat* texCoordShineTopface = new GLfloat[vertices*4];
	GLfloat* boneIndex = new GLfloat[vertices*4];
	GLfloat* boneWeight = new GLfloat[vertices*4];

	unsigned int pidx = 0;
	unsigned int nidx = 0;
	unsigned int tidx = 0;
	unsigned int bi = 0;
	unsigned int bw = 0;
	for(QList<AuTriBody>::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
	{
		// Vertex 0
		position[pidx++] = (float)(*ti).m_V0.x;
		position[pidx++] = (float)(*ti).m_V0.y;
		position[pidx++] = (float)(*ti).m_V0.z;

		normal[nidx++] = (float)(*ti).m_V0.m_N.x;
		normal[nidx++] = (float)(*ti).m_V0.m_N.y;
		normal[nidx++] = (float)(*ti).m_V0.m_N.z;

		texCoordShineTopface[tidx++] = (*ti).m_V0.m_Tx;
		texCoordShineTopface[tidx++] = (*ti).m_V0.m_Ty;
		texCoordShineTopface[tidx++] = (*ti).m_V0.m_Shine;
		texCoordShineTopface[tidx++] = (*ti).m_V0.m_TopFace ? 1.f : 0.f;

		boneIndex[bi++] = (float)(*ti).m_V0.m_BoneIndex[0];
		boneIndex[bi++] = (float)(*ti).m_V0.m_BoneIndex[1];
		boneIndex[bi++] = (float)(*ti).m_V0.m_BoneIndex[2];
		boneIndex[bi++] = (float)(*ti).m_V0.m_BoneIndex[3];

		boneWeight[bw++] = (*ti).m_V0.m_BoneWeight[0];
		boneWeight[bw++] = (*ti).m_V0.m_BoneWeight[1];
		boneWeight[bw++] = (*ti).m_V0.m_BoneWeight[2];
		boneWeight[bw++] = (*ti).m_V0.m_BoneWeight[3];

		// Vertex 1
		position[pidx++] = (float)(*ti).m_V1.x;
		position[pidx++] = (float)(*ti).m_V1.y;
		position[pidx++] = (float)(*ti).m_V1.z;

		normal[nidx++] = (float)(*ti).m_V1.m_N.x;
		normal[nidx++] = (float)(*ti).m_V1.m_N.y;
		normal[nidx++] = (float)(*ti).m_V1.m_N.z;

		texCoordShineTopface[tidx++] = (*ti).m_V1.m_Tx;
		texCoordShineTopface[tidx++] = (*ti).m_V1.m_Ty;
		texCoordShineTopface[tidx++] = (*ti).m_V1.m_Shine;
		texCoordShineTopface[tidx++] = (*ti).m_V1.m_TopFace ? 1.f : 0.f;

		boneIndex[bi++] = (float)(*ti).m_V1.m_BoneIndex[0];
		boneIndex[bi++] = (float)(*ti).m_V1.m_BoneIndex[1];
		boneIndex[bi++] = (float)(*ti).m_V1.m_BoneIndex[2];
		boneIndex[bi++] = (float)(*ti).m_V1.m_BoneIndex[3];

		boneWeight[bw++] = (*ti).m_V1.m_BoneWeight[0];
		boneWeight[bw++] = (*ti).m_V1.m_BoneWeight[1];
		boneWeight[bw++] = (*ti).m_V1.m_BoneWeight[2];
		boneWeight[bw++] = (*ti).m_V1.m_BoneWeight[3];

		// Vertex 2
		position[pidx++] = (float)(*ti).m_V2.x;
		position[pidx++] = (float)(*ti).m_V2.y;
		position[pidx++] = (float)(*ti).m_V2.z;

		normal[nidx++] = (float)(*ti).m_V2.m_N.x;
		normal[nidx++] = (float)(*ti).m_V2.m_N.y;
		normal[nidx++] = (float)(*ti).m_V2.m_N.z;

		texCoordShineTopface[tidx++] = (*ti).m_V2.m_Tx;
		texCoordShineTopface[tidx++] = (*ti).m_V2.m_Ty;
		texCoordShineTopface[tidx++] = (*ti).m_V2.m_Shine;
		texCoordShineTopface[tidx++] = (*ti).m_V2.m_TopFace ? 1.f : 0.f;

		boneIndex[bi++] = (float)(*ti).m_V2.m_BoneIndex[0];
		boneIndex[bi++] = (float)(*ti).m_V2.m_BoneIndex[1];
		boneIndex[bi++] = (float)(*ti).m_V2.m_BoneIndex[2];
		boneIndex[bi++] = (float)(*ti).m_V2.m_BoneIndex[3];

		boneWeight[bw++] = (*ti).m_V2.m_BoneWeight[0];
		boneWeight[bw++] = (*ti).m_V2.m_BoneWeight[1];
		boneWeight[bw++] = (*ti).m_V2.m_BoneWeight[2];
		boneWeight[bw++] = (*ti).m_V2.m_BoneWeight[3];
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 5);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	SetBounds(position, vertices, pidx / vertices);
	// Skinned bounds rely on convex combinations of valid bone transforms.
	for(int vertex = 0; vertex < vertices && m_BoundsValid; ++vertex)
	{
		double totalWeight = 0;
		for(int influence = 0; influence < 4; ++influence)
		{
			const int offset = vertex * 4 + influence;
			const double weight = boneWeight[offset];
			const double index = boneIndex[offset];
			if(!std::isfinite(weight) || weight < 0 || !std::isfinite(index)
				|| (weight > 0 && (index < 0 || index >= MAX_BONES || index != std::floor(index))))
				m_BoundsValid = false;
			totalWeight += weight;
		}
		if(std::abs(totalWeight - 1) > 1.e-5) m_BoundsValid = false;
	}
	GLf.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for normals and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, nidx*sizeof(GLfloat), normal, usage);
	GLf.glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for texture coords, shininess and topFace and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(2));
	GLf.glBufferData(GL_ARRAY_BUFFER, tidx*sizeof(GLfloat), texCoordShineTopface, usage);
	GLf.glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for bone indexes and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(3));
	GLf.glBufferData(GL_ARRAY_BUFFER, bi*sizeof(GLfloat), boneIndex, usage);
	GLf.glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for bone weights and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(4));
	GLf.glBufferData(GL_ARRAY_BUFFER, bw*sizeof(GLfloat), boneWeight, usage);
	GLf.glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] position;
	delete [] normal;
	delete [] texCoordShineTopface;
	delete [] boneIndex;
	delete [] boneWeight;
}

void AuGLVAO::CreateForModelTexFog(AuOpenGLFunctions& GLf, const QList<AuTriTexNS>& tris, GLenum usage)
{
	if(tris.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of triangles in the vertex array object.
	int vertices = tris.count()*3;

	// Copy surface triangles into gl array buffers.
	// These array buffers correspond literally to the three 'in vec3' variables 'normal', 'position' and 'texCoordShine' in
	// the vertex shader. You can cram up to 4 floats in each array by using vec4's as the in variables.
	GLfloat* normal = new GLfloat[vertices*3];
	GLfloat* position = new GLfloat[vertices*3];
	GLfloat* texCoordShine = new GLfloat[vertices*3];

	unsigned int nidx = 0;
	unsigned int pidx = 0;
	unsigned int tidx = 0;
	for(QList<AuTriTexNS>::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
	{
		// Vertex 0
		normal[nidx++] = (float)(*ti).m_V0.m_N.x;
		normal[nidx++] = (float)(*ti).m_V0.m_N.y;
		normal[nidx++] = (float)(*ti).m_V0.m_N.z;

		position[pidx++] = (float)(*ti).m_V0.x;
		position[pidx++] = (float)(*ti).m_V0.y;
		position[pidx++] = (float)(*ti).m_V0.z;

		texCoordShine[tidx++] = (float)(*ti).m_V0.m_Tx;
		texCoordShine[tidx++] = (float)(*ti).m_V0.m_Ty;
		texCoordShine[tidx++] = (float)(*ti).m_V0.m_Shine;
		//texCoordShine[tidx++] = (float)(*ti).m_Texture;

		// Vertex 1
		normal[nidx++] = (float)(*ti).m_V1.m_N.x;
		normal[nidx++] = (float)(*ti).m_V1.m_N.y;
		normal[nidx++] = (float)(*ti).m_V1.m_N.z;

		position[pidx++] = (float)(*ti).m_V1.x;
		position[pidx++] = (float)(*ti).m_V1.y;
		position[pidx++] = (float)(*ti).m_V1.z;

		texCoordShine[tidx++] = (float)(*ti).m_V1.m_Tx;
		texCoordShine[tidx++] = (float)(*ti).m_V1.m_Ty;
		texCoordShine[tidx++] = (float)(*ti).m_V1.m_Shine;
		//texCoordShine[tidx++] = (float)(*ti).m_Texture;

		// Vertex 2
		normal[nidx++] = (float)(*ti).m_V2.m_N.x;
		normal[nidx++] = (float)(*ti).m_V2.m_N.y;
		normal[nidx++] = (float)(*ti).m_V2.m_N.z;

		position[pidx++] = (float)(*ti).m_V2.x;
		position[pidx++] = (float)(*ti).m_V2.y;
		position[pidx++] = (float)(*ti).m_V2.z;

		texCoordShine[tidx++] = (float)(*ti).m_V2.m_Tx;
		texCoordShine[tidx++] = (float)(*ti).m_V2.m_Ty;
		texCoordShine[tidx++] = (float)(*ti).m_V2.m_Shine;
		//texCoordShine[tidx++] = (float)(*ti).m_Texture;
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 3);

	SelectGL();

	// bind buffer for normals and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, nidx*sizeof(GLfloat), normal, usage);
	GLf.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	SetBounds(position, vertices, pidx / vertices);
	GLf.glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for texture coords and shininess and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(2));
	GLf.glBufferData(GL_ARRAY_BUFFER, tidx*sizeof(GLfloat), texCoordShine, usage);
	GLf.glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] normal;
	delete [] position;
	delete [] texCoordShine;
}

void AuGLVAO::CreateForModelTexFog(AuOpenGLFunctions& GLf, const AuModelTexFogVertexData& data, GLenum usage)
{
	const int floats = data.normal.size();
	if(VAO() || !floats || floats % 9 || data.position.size() != floats || data.texCoordShine.size() != floats)
		return;
	const quint64 vertices = quint64(floats) / 3;
	const quint64 bytes = quint64(floats) * sizeof(GLfloat);
	if(vertices > quint64(std::numeric_limits<GLsizei>::max())
		|| vertices > quint64(std::numeric_limits<GLuint>::max())
		|| bytes > quint64(std::numeric_limits<GLsizeiptr>::max()))
		return;

	CreateGL(GLf, GLuint(vertices), 3);
	SetBounds(data.position.constData(), GLuint(vertices), 3);
	SelectGL();
	const GLfloat* attributes[] = {data.normal.constData(), data.position.constData(), data.texCoordShine.constData()};
	for(GLuint buffer = 0; buffer < 3; ++buffer)
	{
		GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(buffer));
		GLf.glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(bytes), attributes[buffer], usage);
		GLf.glVertexAttribPointer(buffer, 3, GL_FLOAT, GL_FALSE, 0, 0);
	}
	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);
	DeselectGL();
}

void AuGLVAO::CreateForModel(AuOpenGLFunctions& GLf, const QList<AuTriTexNS>& tris, GLenum usage)
{
	if(tris.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of triangles in the vertex array object.
	int vertices = tris.count()*3;

	// Copy surface triangles into gl array buffers.
	// These array buffers correspond literally to the 'in vec4 normalShine' and 'in vec3 position' variables in
	// the vertex shader. You can cram up to 4 floats in each array by using vec4's as the in variables.
	GLfloat* normalShine = new GLfloat[vertices*4];
	GLfloat* position = new GLfloat[vertices*3];

	unsigned int nidx = 0;
	unsigned int pidx = 0;
	for(QList<AuTriTexNS>::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
	{
		// Vertex 0
		normalShine[nidx++] = (float)(*ti).m_V0.m_N.x;
		normalShine[nidx++] = (float)(*ti).m_V0.m_N.y;
		normalShine[nidx++] = (float)(*ti).m_V0.m_N.z;
		normalShine[nidx++] = (float)(*ti).m_V0.m_Shine;

		position[pidx++] = (float)(*ti).m_V0.x;
		position[pidx++] = (float)(*ti).m_V0.y;
		position[pidx++] = (float)(*ti).m_V0.z;

		// Vertex 1
		normalShine[nidx++] = (float)(*ti).m_V1.m_N.x;
		normalShine[nidx++] = (float)(*ti).m_V1.m_N.y;
		normalShine[nidx++] = (float)(*ti).m_V1.m_N.z;
		normalShine[nidx++] = (float)(*ti).m_V1.m_Shine;

		position[pidx++] = (float)(*ti).m_V1.x;
		position[pidx++] = (float)(*ti).m_V1.y;
		position[pidx++] = (float)(*ti).m_V1.z;

		// Vertex 2
		normalShine[nidx++] = (float)(*ti).m_V2.m_N.x;
		normalShine[nidx++] = (float)(*ti).m_V2.m_N.y;
		normalShine[nidx++] = (float)(*ti).m_V2.m_N.z;
		normalShine[nidx++] = (float)(*ti).m_V2.m_Shine;

		position[pidx++] = (float)(*ti).m_V2.x;
		position[pidx++] = (float)(*ti).m_V2.y;
		position[pidx++] = (float)(*ti).m_V2.z;
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 2);

	SelectGL();

	// bind buffer for normals and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, nidx*sizeof(GLfloat), normalShine, usage);
	GLf.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	SetBounds(position, vertices, pidx / vertices);
	GLf.glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] normalShine;
	delete [] position;
}

void AuGLVAO::CreateForTexture(AuOpenGLFunctions& GLf, const QList<AuTriTex>& tris, GLenum usage)
{
	if(tris.isEmpty())
		return;

	if(VAO())
		return;

	m_GLf = &GLf;

	// Store count of triangles in the vertex array object.
	int vertices = tris.count()*3;

	// Copy surface triangles into gl array buffers.
	// These array buffers correspond literally to the 'in vec2 texCoord' and 'in vec3 position' variables in
	// the vertex shader. You can cram up to 4 floats in each array by using vec4's as the in variables.
	GLfloat* texCoord = new GLfloat[vertices*2];
	GLfloat* position = new GLfloat[vertices*3];

	unsigned int tidx = 0;
	unsigned int pidx = 0;
	for(QList<AuTriTex>::const_iterator ti = tris.constBegin(); ti != tris.constEnd(); ti++)
	{
		// Vertex 0
		texCoord[tidx++] = (float)(*ti).m_V0.m_Tx;
		texCoord[tidx++] = (float)(*ti).m_V0.m_Ty;

		position[pidx++] = (float)(*ti).m_V0.x;
		position[pidx++] = (float)(*ti).m_V0.y;
		position[pidx++] = (float)(*ti).m_V0.z;

		// Vertex 1
		texCoord[tidx++] = (float)(*ti).m_V1.m_Tx;
		texCoord[tidx++] = (float)(*ti).m_V1.m_Ty;

		position[pidx++] = (float)(*ti).m_V1.x;
		position[pidx++] = (float)(*ti).m_V1.y;
		position[pidx++] = (float)(*ti).m_V1.z;

		// Vertex 2
		texCoord[tidx++] = (float)(*ti).m_V2.m_Tx;
		texCoord[tidx++] = (float)(*ti).m_V2.m_Ty;

		position[pidx++] = (float)(*ti).m_V2.x;
		position[pidx++] = (float)(*ti).m_V2.y;
		position[pidx++] = (float)(*ti).m_V2.z;
	}

	// Generate vertex array object with a buffer for each array.
	CreateGL(GLf, vertices, 2);

	SelectGL();

	// bind buffer for positions and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(1));
	GLf.glBufferData(GL_ARRAY_BUFFER, pidx*sizeof(GLfloat), position, usage);
	SetBounds(position, vertices, pidx / vertices);
	GLf.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	// bind buffer for tex coords and copy data into buffer.
	GLf.glBindBuffer(GL_ARRAY_BUFFER, Buffer(0));
	GLf.glBufferData(GL_ARRAY_BUFFER, tidx*sizeof(GLfloat), texCoord, usage);
	GLf.glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, 0);		// Describe the data in the buffer.

	GLf.glBindBuffer(GL_ARRAY_BUFFER, 0);

	DeselectGL();

	// OpenGL has the data now. I can discard my local buffers.
	delete [] texCoord;
	delete [] position;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuScVAO::Create(AuOpenGLFunctions& GLf, const AuScTriRenderList& tris, GLenum usage)
{
	if(tris.isEmpty())
		return;
	if(!m_VAOs.empty())
		return;
	for(quint8 effect=EFF_None; effect < EFF_Count; effect++)
	{
		AuGLVAO vao;
		vao.CreateForSc(GLf, tris, usage, effect);
		if(vao.VAO())
			m_VAOs.insert(effect, vao);
	}
}

void AuScVAO::Prepare(const AuScTriRenderList& tris, AuScVertexDataMap& data)
{
	data.clear();
	for(quint8 effect = EFF_None; effect < EFF_Count; ++effect)
	{
		AuScVertexData packed;
		AuGLVAO::PrepareForSc(tris, effect, packed);
		if(packed.Vertices()) data.insert(effect, packed);
	}
}

void AuScVAO::Create(AuOpenGLFunctions& GLf, const AuScVertexDataMap& data, GLenum usage)
{
	if(!m_VAOs.empty()) return;
	for(auto i = data.cbegin(); i != data.cend(); ++i)
	{
		AuGLVAO vao;
		vao.CreateForSc(GLf, i.value(), usage);
		if(vao.VAO()) m_VAOs.insert(i.key(), vao);
	}
}

void AuScVAO::DeleteGL()
{
	for(QHash<quint8, AuGLVAO>::iterator vi = m_VAOs.begin(); vi != m_VAOs.end(); vi++)
		(*vi).DeleteGL();
	m_VAOs.clear();
}

void AuScVAO::DrawSc(const AuGLSLScBase& shader, const GLuint effectTex[EFF_Count], int hullEffAppl)
{
	for(QHash<quint8, AuGLVAO>::iterator vi = m_VAOs.begin(); vi != m_VAOs.end(); vi++)
	{
		// When the effect is none, no effect texture is needed by the shader.
		if(effectTex[vi.key()])
		{
			if(vi.key() == EFF_Hull)
				shader.SetEffectTexture(effectTex[vi.key()], hullEffAppl);	// Hull effect varies between lit/glow.
			else
				shader.SetEffectTexture(effectTex[vi.key()], 2);			// All other surface effects glow.
		}
		if(!shader.IsVAOVisible(*vi)) continue;
		(*vi).SelectGL();
		(*vi).DrawGL();
		(*vi).DeselectGL();
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScBase::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	m_FrustumCulling = re.FrustumCulling();
	m_CullProjection = projection;
	m_CullFrustumDirty = true;
	AuGLSLProgram::Select();
}

AuGLSL::AuGLSL()
{
	m_GLf = 0;
	m_MaxLights = 0;
	m_VariantSerial = 0;
	m_ShadowBodyCount = 0;
	m_ShadowBodySerial = 1;
	m_FogLayerUpEye = AuPoint(0, 1, 0);
	m_FogLayerCamAlt = 0.f;
	m_FogLayerDensity = 0.f;
	m_FogLayerTop = 0.f;
	m_FogLayerIntensity = 0.f;
	m_FogLayerSerial = 1;
	m_SunShadowFramebuffer = 0;
	m_SunShadowTexture = 0;
	m_SunShadowSize = 0;
	m_SunShadowFailed = false;
	m_SunShadowMapOn = false;
	m_SunShadowMapSerial = 1;
	m_SunShadowCascades.m_Count = 0;
	m_SunShadowCascades2.m_Count = 0;
	m_SunShadowLayers = 0;
	m_LightShadowFramebuffer = 0;
	m_LightShadowTexture = 0;
	m_LightShadowSize = 0;
	m_LightShadowLayers = 0;
	m_LightShadowFailed = false;
	m_LightShadowMaps.m_Count = 0;
	m_LightShadowMaps.m_Size = 0;
	m_LightShadowSerial = 1;
	CreatePrograms();
}

void AuGLSL::CreatePrograms()
{
	m_LegacyTerrainReady = false;
	m_Animal = new AuGLSLAnimal;
	m_AnimalFog = new AuGLSLAnimalFog;
	m_AnimalGlobe = new AuGLSLAnimalGlobe;
	m_AnimalGlobeFog = new AuGLSLAnimalGlobeFog;
	m_AnimalRingworld = new AuGLSLAnimalRingworld;
	m_AnimalRingworldFog = new AuGLSLAnimalRingworldFog;
	m_AnimalClothing = new AuGLSLAnimalClothing;
	m_AnimalClothingFog = new AuGLSLAnimalClothingFog;
	m_AnimalClothingGlobe = new AuGLSLAnimalClothingGlobe;
	m_AnimalClothingGlobeFog = new AuGLSLAnimalClothingGlobeFog;
	m_AnimalClothingRingworld = new AuGLSLAnimalClothingRingworld;
	m_AnimalClothingRingworldFog = new AuGLSLAnimalClothingRingworldFog;
	m_AnimalHair = new AuGLSLAnimalHair;
	m_AnimalHairFog = new AuGLSLAnimalHairFog;
	m_AnimalHairGlobe = new AuGLSLAnimalHairGlobe;
	m_AnimalHairGlobeFog = new AuGLSLAnimalHairGlobeFog;
	m_AnimalHairRingworld = new AuGLSLAnimalHairRingworld;
	m_AnimalHairRingworldFog = new AuGLSLAnimalHairRingworldFog;
	m_AquaticFlora = new AuGLSLAquaticFlora;
	m_AquaticFloraRingworld = new AuGLSLAquaticFloraRingworld;
	m_Atmosphere = new AuGLSLAtmosphere;
	m_Aurora = new AuGLSLAurora;
	m_AtmosphereRingworld = new AuGLSLAtmosphereRingworld;
	m_BlackHole = new AuGLSLBlackHole;
	m_BlackHoleSphere = new AuGLSLBlackHoleSphere;
	m_Body = new AuGLSLBody;
	m_BodyFog = new AuGLSLBodyFog;
	m_BodyFogGlobe = new AuGLSLBodyFogGlobe;
	m_BodyGlobe = new AuGLSLBodyGlobe;
	m_BodyFogRingworld = new AuGLSLBodyFogRingworld;
	m_BodyRingworld = new AuGLSLBodyRingworld;
	m_Cloud = new AuGLSLCloud;
	m_CloudRingworld = new AuGLSLCloudRingworld;
	m_Color = new AuGLSLColor;
	m_FarGlobe = new AuGLSLFarGlobe;
	m_FarGlobeLit = new AuGLSLFarGlobeLit;
	m_FarGlobeLitClouds = new AuGLSLFarGlobeLitClouds;
	m_FarGlobeLitLava = new AuGLSLFarGlobeLitLava;
	m_FarGlobeLitLavaClouds = new AuGLSLFarGlobeLitLavaClouds;
	m_FarRingworldLit = new AuGLSLFarRingworldLit;
	m_FarRingworldLitClouds = new AuGLSLFarRingworldLitClouds;
	m_FarStar = new AuGLSLFarStar;
	m_Flag = new AuGLSLFlag;
	m_Flora = new AuGLSLFlora;
	m_FloraRingworld = new AuGLSLFloraRingworld;
	m_GalaxyCloud = new AuGLSLGalaxyCloud;
	m_GalaxyStar = new AuGLSLGalaxyStar;
	m_GasGiant = new AuGLSLGasGiant;
	m_GasGiantLayer = new AuGLSLGasGiantLayer;
	m_Globe = new AuGLSLGlobe;
	m_GlobeFlora = new AuGLSLGlobeFlora;
	m_GlobeLit = new AuGLSLGlobeLit;
	m_GlobeLitFlora = new AuGLSLGlobeLitFlora;
	m_Lava = new AuGLSLLava;
	m_LavaNoBump = new AuGLSLLavaNoBump;
	m_Line = new AuGLSLLine;
	m_LineFog = new AuGLSLLineFog;
	m_Model = new AuGLSLModel;
	m_ModelTex = new AuGLSLModelTex;
	m_ModelTexColor = new AuGLSLModelTexColor;
	m_ModelTexFog = new AuGLSLModelTexFog;
	m_ModelTexFogGlobe = new AuGLSLModelTexFogGlobe;
	m_ModelTexFogRingworld = new AuGLSLModelTexFogRingworld;
	m_NearGlobe = new AuGLSLNearGlobe;
	m_NearGlobeFog = new AuGLSLNearGlobeFog;
	m_NearGlobeLava = new AuGLSLNearGlobeLava;
	m_NearGlobeLavaFog = new AuGLSLNearGlobeLavaFog;
	m_NearRingworld = new AuGLSLNearRingworld;
	m_NearRingworldFog = new AuGLSLNearRingworldFog;
	m_NearRingworldGlow = new AuGLSLNearRingworldGlow;
	m_NearRingworldGlowFog = new AuGLSLNearRingworldGlowFog;
	m_NearStar = new AuGLSLNearStar;
	m_Nebula = new AuGLSLNebula;
	m_PhotonSphere = new AuGLSLPhotonSphere;
	m_Rain = new AuGLSLRain;
	m_RainRingworld = new AuGLSLRainRingworld;
	m_RingworldFlag = new AuGLSLRingworldFlag;
	m_RingworldFlora = new AuGLSLRingworldFlora;
	m_RingworldHull = new AuGLSLRingworldHull;
	m_RingworldHullFog = new AuGLSLRingworldHullFog;
	m_RingworldLitFlora = new AuGLSLRingworldLitFlora;
	m_RingworldStatue = new AuGLSLRingworldStatue;
	m_RingworldTerrainLitFlora = new AuGLSLRingworldTerrainLitFlora;
	m_LegacyRingworldTerrainLitFlora = new AuGLSLRingworldTerrainLitFlora(true);
	m_RingworldTerrainStatue = new AuGLSLRingworldTerrainStatue;
	m_Rock = new AuGLSLRock;
	m_RockRingworld = new AuGLSLRockRingworld;
	m_Sc = new AuGLSLSc;
	m_ScFog = new AuGLSLScFog;
	m_ScGlobe = new AuGLSLScGlobe;
	m_ScGlobeFog = new AuGLSLScGlobeFog;
	m_ScRingworld = new AuGLSLScRingworld;
	m_ScRingworldFog = new AuGLSLScRingworldFog;
	m_ScDepth = new AuGLSLScDepth;
	m_AnimalDepth = new AuGLSLAnimalDepth;
	m_BodyDepth = new AuGLSLBodyDepth;
	m_ModelDepth = new AuGLSLModelDepth;
	m_ModelDepthAlpha = new AuGLSLModelDepth(true);
	m_GlobeDepth = new AuGLSLGlobeDepth;
	m_FloraDepth = new AuGLSLFloraDepth;
	m_ScDepthAlpha = new AuGLSLScDepthAlpha;
	m_ShadowSquare = new AuGLSLShadowSquare;
	m_Shield = new AuGLSLShield;
	m_ShieldHits = new AuGLSLShieldHits;
	m_SkyBox = new AuGLSLSkyBox;
	m_Snow = new AuGLSLSnow;
	m_SnowRingworld = new AuGLSLSnowRingworld;
	m_Splat = new AuGLSLSplat;
	m_SpriteActualSize = new AuGLSLSpriteActualSize;
	m_SpriteSize = new AuGLSLSpriteSize;
	m_SpriteSizeColor = new AuGLSLSpriteSizeColor;
	m_TerrainLit = new AuGLSLTerrainLit;
	m_LegacyTerrainLit = new AuGLSLTerrainLit(true);
	m_TerrainLitFlora = new AuGLSLTerrainLitFlora;
	m_LegacyTerrainLitFlora = new AuGLSLTerrainLitFlora(true);
	m_TexBar = new AuGLSLTexBar;
	m_TexOffset = new AuGLSLTexOffset;
	m_Texture = new AuGLSLTexture;
	m_WarpTunnel = new AuGLSLWarpTunnel;
	m_Water = new AuGLSLWater;
	m_WaterNoBump = new AuGLSLWaterNoBump;
	m_WaterNoBumpNoHole = new AuGLSLWaterNoBumpNoHole;
	m_WaterNoHole = new AuGLSLWaterNoHole;
	m_WaterRingworld = new AuGLSLWaterRingworld;
	m_WaterRingworldNoBump = new AuGLSLWaterRingworldNoBump;
	m_WaterRingworldNoBumpNoHole = new AuGLSLWaterRingworldNoBumpNoHole;
	m_WaterRingworldNoHole = new AuGLSLWaterRingworldNoHole;
}

AuGLSL::~AuGLSL()
{
	DestroyPrograms(false);
}

void AuGLSL::DestroyPrograms(bool deleteGLPrograms)
{
	if(deleteGLPrograms)
	{
		if(m_SnowflakeVAO.VAO()) m_SnowflakeVAO.DeleteGL();
		if(m_RainVAO.VAO()) m_RainVAO.DeleteGL();
		if(m_InstanceTexture) m_GLf->glDeleteTextures(1, &m_InstanceTexture);
		if(m_InstanceBuffer) m_GLf->glDeleteBuffers(1, &m_InstanceBuffer);
		m_InstanceTexture = 0;
		m_InstanceBuffer = 0;

		m_Animal->DeleteProgram();
		m_AnimalFog->DeleteProgram();
		m_AnimalGlobe->DeleteProgram();
		m_AnimalGlobeFog->DeleteProgram();
		m_AnimalRingworld->DeleteProgram();
		m_AnimalRingworldFog->DeleteProgram();
		m_AnimalClothing->DeleteProgram();
		m_AnimalClothingFog->DeleteProgram();
		m_AnimalClothingGlobe->DeleteProgram();
		m_AnimalClothingGlobeFog->DeleteProgram();
		m_AnimalClothingRingworld->DeleteProgram();
		m_AnimalClothingRingworldFog->DeleteProgram();
		m_AnimalHair->DeleteProgram();
		m_AnimalHairFog->DeleteProgram();
		m_AnimalHairGlobe->DeleteProgram();
		m_AnimalHairGlobeFog->DeleteProgram();
		m_AnimalHairRingworld->DeleteProgram();
		m_AnimalHairRingworldFog->DeleteProgram();
		m_AquaticFlora->DeleteProgram();
		m_AquaticFloraRingworld->DeleteProgram();
		m_Atmosphere->DeleteProgram();
		m_Aurora->DeleteProgram();
		m_AtmosphereRingworld->DeleteProgram();
		m_BlackHole->DeleteProgram();
		m_BlackHoleSphere->DeleteProgram();
		m_Body->DeleteProgram();
		m_BodyFog->DeleteProgram();
		m_BodyFogGlobe->DeleteProgram();
		m_BodyGlobe->DeleteProgram();
		m_BodyFogRingworld->DeleteProgram();
		m_BodyRingworld->DeleteProgram();
		m_Cloud->DeleteProgram();
		m_CloudRingworld->DeleteProgram();
		m_Color->DeleteProgram();
		m_FarGlobe->DeleteProgram();
		m_FarGlobeLit->DeleteProgram();
		m_FarGlobeLitClouds->DeleteProgram();
		m_FarGlobeLitLava->DeleteProgram();
		m_FarGlobeLitLavaClouds->DeleteProgram();
		m_FarRingworldLit->DeleteProgram();
		m_FarRingworldLitClouds->DeleteProgram();
		m_FarStar->DeleteProgram();
		m_Flag->DeleteProgram();
		m_Flora->DeleteProgram();
		m_FloraRingworld->DeleteProgram();
		m_GalaxyCloud->DeleteProgram();
		m_GalaxyStar->DeleteProgram();
		m_GasGiant->DeleteProgram();
		m_GasGiantLayer->DeleteProgram();
		m_Globe->DeleteProgram();
		m_GlobeFlora->DeleteProgram();
		m_GlobeLit->DeleteProgram();
		m_GlobeLitFlora->DeleteProgram();
		m_Lava->DeleteProgram();
		m_LavaNoBump->DeleteProgram();
		m_Line->DeleteProgram();
		m_LineFog->DeleteProgram();
		m_Model->DeleteProgram();
		m_ModelTex->DeleteProgram();
		m_ModelTexColor->DeleteProgram();
		m_ModelTexFog->DeleteProgram();
		m_ModelTexFogGlobe->DeleteProgram();
		m_ModelTexFogRingworld->DeleteProgram();
		m_NearGlobe->DeleteProgram();
		m_NearGlobeFog->DeleteProgram();
		m_NearGlobeLava->DeleteProgram();
		m_NearGlobeLavaFog->DeleteProgram();
		m_NearRingworld->DeleteProgram();
		m_NearRingworldFog->DeleteProgram();
		m_NearRingworldGlow->DeleteProgram();
		m_NearRingworldGlowFog->DeleteProgram();
		m_NearStar->DeleteProgram();
		m_Nebula->DeleteProgram();
		m_PhotonSphere->DeleteProgram();
		m_Rain->DeleteProgram();
		m_RainRingworld->DeleteProgram();
		m_RingworldFlag->DeleteProgram();
		m_RingworldFlora->DeleteProgram();
		m_RingworldHull->DeleteProgram();
		m_RingworldHullFog->DeleteProgram();
		m_RingworldLitFlora->DeleteProgram();
		m_RingworldStatue->DeleteProgram();
		m_RingworldTerrainLitFlora->DeleteProgram();
		m_RingworldTerrainStatue->DeleteProgram();
		m_Rock->DeleteProgram();
		m_RockRingworld->DeleteProgram();
		m_Sc->DeleteProgram();
		m_ScFog->DeleteProgram();
		m_ScGlobe->DeleteProgram();
		m_ScGlobeFog->DeleteProgram();
		m_ScRingworld->DeleteProgram();
		m_ScRingworldFog->DeleteProgram();
		m_ScDepth->DeleteProgram();
		m_AnimalDepth->DeleteProgram();
		m_BodyDepth->DeleteProgram();
		m_ModelDepth->DeleteProgram();
		m_ModelDepthAlpha->DeleteProgram();
		m_GlobeDepth->DeleteProgram();
		m_FloraDepth->DeleteProgram();
		m_ScDepthAlpha->DeleteProgram();
		m_ShadowSquare->DeleteProgram();
		m_Shield->DeleteProgram();
		m_ShieldHits->DeleteProgram();
		m_SkyBox->DeleteProgram();
		m_Snow->DeleteProgram();
		m_SnowRingworld->DeleteProgram();
		m_Splat->DeleteProgram();
		m_SpriteActualSize->DeleteProgram();
		m_SpriteSize->DeleteProgram();
		m_SpriteSizeColor->DeleteProgram();
		m_TerrainLit->DeleteProgram();
		m_TerrainLitFlora->DeleteProgram();
		m_LegacyTerrainLit->DeleteProgram();
		m_LegacyTerrainLitFlora->DeleteProgram();
		m_LegacyRingworldTerrainLitFlora->DeleteProgram();
		m_TexBar->DeleteProgram();
		m_TexOffset->DeleteProgram();
		m_Texture->DeleteProgram();
		m_WarpTunnel->DeleteProgram();
		m_Water->DeleteProgram();
		m_WaterNoBump->DeleteProgram();
		m_WaterNoBumpNoHole->DeleteProgram();
		m_WaterNoHole->DeleteProgram();
		m_WaterRingworld->DeleteProgram();
		m_WaterRingworldNoBump->DeleteProgram();
		m_WaterRingworldNoBumpNoHole->DeleteProgram();
		m_WaterRingworldNoHole->DeleteProgram();
	}

	delete m_Animal;
	delete m_AnimalFog;
	delete m_AnimalGlobe;
	delete m_AnimalGlobeFog;
	delete m_AnimalRingworld;
	delete m_AnimalRingworldFog;
	delete m_AnimalClothing;
	delete m_AnimalClothingFog;
	delete m_AnimalClothingGlobe;
	delete m_AnimalClothingGlobeFog;
	delete m_AnimalClothingRingworld;
	delete m_AnimalClothingRingworldFog;
	delete m_AnimalHair;
	delete m_AnimalHairFog;
	delete m_AnimalHairGlobe;
	delete m_AnimalHairGlobeFog;
	delete m_AnimalHairRingworld;
	delete m_AnimalHairRingworldFog;
	delete m_AquaticFlora;
	delete m_AquaticFloraRingworld;
	delete m_Atmosphere;
	delete m_Aurora;
	delete m_AtmosphereRingworld;
	delete m_BlackHole;
	delete m_BlackHoleSphere;
	delete m_Body;
	delete m_BodyFog;
	delete m_BodyFogGlobe;
	delete m_BodyGlobe;
	delete m_BodyFogRingworld;
	delete m_BodyRingworld;
	delete m_Cloud;
	delete m_CloudRingworld;
	delete m_Color;
	delete m_FarGlobe;
	delete m_FarGlobeLit;
	delete m_FarGlobeLitClouds;
	delete m_FarGlobeLitLava;
	delete m_FarGlobeLitLavaClouds;
	delete m_FarRingworldLit;
	delete m_FarRingworldLitClouds;
	delete m_FarStar;
	delete m_Flag;
	delete m_Flora;
	delete m_FloraRingworld;
	delete m_GalaxyCloud;
	delete m_GalaxyStar;
	delete m_GasGiant;
	delete m_GasGiantLayer;
	delete m_Globe;
	delete m_GlobeFlora;
	delete m_GlobeLit;
	delete m_GlobeLitFlora;
	delete m_Lava;
	delete m_LavaNoBump;
	delete m_Line;
	delete m_LineFog;
	delete m_Model;
	delete m_ModelTex;
	delete m_ModelTexColor;
	delete m_ModelTexFog;
	delete m_ModelTexFogGlobe;
	delete m_ModelTexFogRingworld;
	delete m_NearGlobe;
	delete m_NearGlobeFog;
	delete m_NearGlobeLava;
	delete m_NearGlobeLavaFog;
	delete m_NearRingworld;
	delete m_NearRingworldFog;
	delete m_NearRingworldGlow;
	delete m_NearRingworldGlowFog;
	delete m_NearStar;
	delete m_Nebula;
	delete m_PhotonSphere;
	delete m_Rain;
	delete m_RainRingworld;
	delete m_RingworldFlag;
	delete m_RingworldFlora;
	delete m_RingworldHull;
	delete m_RingworldHullFog;
	delete m_RingworldLitFlora;
	delete m_RingworldStatue;
	delete m_RingworldTerrainLitFlora;
	delete m_LegacyRingworldTerrainLitFlora;
	delete m_RingworldTerrainStatue;
	delete m_Rock;
	delete m_RockRingworld;
	delete m_Sc;
	delete m_ScFog;
	delete m_ScGlobe;
	delete m_ScGlobeFog;
	delete m_ScRingworld;
	delete m_ScRingworldFog;
	delete m_ScDepth;
	delete m_AnimalDepth;
	delete m_BodyDepth;
	delete m_ModelDepth;
	delete m_ModelDepthAlpha;
	delete m_GlobeDepth;
	delete m_FloraDepth;
	delete m_ScDepthAlpha;
	delete m_ShadowSquare;
	delete m_Shield;
	delete m_ShieldHits;
	delete m_SkyBox;
	delete m_Snow;
	delete m_SnowRingworld;
	delete m_Splat;
	delete m_SpriteActualSize;
	delete m_SpriteSize;
	delete m_SpriteSizeColor;
	delete m_TerrainLit;
	delete m_LegacyTerrainLit;
	delete m_TerrainLitFlora;
	delete m_LegacyTerrainLitFlora;
	delete m_TexBar;
	delete m_TexOffset;
	delete m_Texture;
	delete m_WarpTunnel;
	delete m_Water;
	delete m_WaterNoBump;
	delete m_WaterNoBumpNoHole;
	delete m_WaterNoHole;
	delete m_WaterRingworld;
	delete m_WaterRingworldNoBump;
	delete m_WaterRingworldNoBumpNoHole;
	delete m_WaterRingworldNoHole;
}

bool AuGLSL::InitializeSkyBox(AuOpenGLFunctions& GLf)
{
	m_GLf = &GLf;
	m_MaxLights = 1;
	Hashpack::ReadFiles(":glsl.har", s_GLSLProgramSrc);
	const AuGLSLProgramOpt opt(1);
	m_FarStar->Build(GLf, opt);
	m_GalaxyStar->Build(GLf, opt);
	m_GalaxyCloud->Build(GLf, opt);
	m_Nebula->Build(GLf, opt);
	s_GLSLProgramSrc.clear();
	DeselectProgram();
	return m_FarStar->IsLinked() && m_GalaxyStar->IsLinked()
		&& m_GalaxyCloud->IsLinked() && m_Nebula->IsLinked();
}

void AuGLSL::DeleteSkyBox()
{
	DeselectProgram();
	m_FarStar->DeleteGL();
	m_GalaxyStar->DeleteGL();
	m_GalaxyCloud->DeleteGL();
	m_Nebula->DeleteGL();
}

void AuGLSL::InitializeStarMap(AuOpenGLFunctions& GLf, unsigned int maxLights)
{
	m_GLf = &GLf;
	m_MaxLights = maxLights;
	Hashpack::ReadFiles(":glsl.har", s_GLSLProgramSrc);
	const AuGLSLProgramOpt opt(maxLights);
	m_Line->Build(GLf, opt);
	m_SpriteSize->Build(GLf, opt);
	m_SpriteSizeColor->Build(GLf, opt);
	// RenderText and RenderSprite both use TextureShader indirectly.
	m_Texture->Build(GLf, opt);
	DeselectProgram();
	s_GLSLProgramSrc.clear();
}

void AuGLSL::DeleteStarMap()
{
	DeselectProgram();
	m_Line->DeleteGL();
	m_SpriteSize->DeleteGL();
	m_SpriteSizeColor->DeleteGL();
	m_Texture->DeleteGL();
}

void AuGLSL::SetShadowBodies(int count, const float* centersAndRadii)
{
	if(count < 0 || !centersAndRadii)
		count = 0;
	if(count > MAX_SHADOW_BODIES)
		count = MAX_SHADOW_BODIES;
	if(count == 0 && m_ShadowBodyCount == 0)
		return;
	for(int i=0; i<4*count; i++)
		m_ShadowBodies[i] = centersAndRadii[i];
	m_ShadowBodyCount = count;
	m_ShadowBodySerial++;
}

void AuGLSL::SetFogLayer(const AuPoint& upEye, float camAlt, float weatherFogDensity, float fogTop, float weatherFogIntensity)
{
	m_FogLayerUpEye = upEye;
	m_FogLayerCamAlt = camAlt;
	m_FogLayerDensity = weatherFogDensity * d_FogDensityFactor;
	m_FogLayerTop = fogTop;
	m_FogLayerIntensity = weatherFogIntensity;
	m_FogLayerSerial++;
}

void AuGLSL::ClearFogLayer()
{
	if(m_FogLayerDensity == 0.f && m_FogLayerIntensity == 0.f && m_FogLayerTop == 0.f)
		return;
	m_FogLayerDensity = 0.f;
	m_FogLayerTop = 0.f;
	m_FogLayerIntensity = 0.f;
	m_FogLayerSerial++;
}

bool AuGLSL::BeginSunShadowMap(int size, int suns)
{
	if(!m_GLf || size < 16)
		return false;
	int layers = SUN_SHADOW_CASCADES*qBound(1, suns, SUN_SHADOW_SUNS);
	if(m_SunShadowSize != size || m_SunShadowLayers != layers)
	{
		AuSunShadowMapDelete(m_GLf, m_SunShadowFramebuffer, m_SunShadowTexture);
		m_SunShadowSize = size;
		m_SunShadowLayers = layers;
		m_SunShadowFailed = !AuSunShadowMapCreate(m_GLf, size, m_SunShadowFramebuffer, m_SunShadowTexture, layers);
		if(m_SunShadowFailed)
			qWarning() << "error: AuGLSL::BeginSunShadowMap Unable to make a depth framebuffer of size" << size;
	}
	if(m_SunShadowFailed || !m_SunShadowFramebuffer)
		return false;
	AuSunShadowMapBegin(m_GLf, m_SunShadowFramebuffer, m_SunShadowSize, m_SunShadowSaved);
	return true;
}

void AuGLSL::SunShadowMapLayer(int layer)
{
	AuSunShadowMapLayer(m_GLf, m_SunShadowTexture, layer);
}

void AuGLSL::EndSunShadowMap(const AuSunShadowCascades& cascades, const AuSunShadowCascades& cascades2)
{
	AuSunShadowMapEnd(m_GLf, m_SunShadowSaved, m_SunShadowTexture);
	m_SunShadowCascades = cascades;
	m_SunShadowCascades2 = cascades2;
	if(m_SunShadowLayers < SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS)
		m_SunShadowCascades2.m_Count = 0;
	m_SunShadowMapOn = cascades.m_Count > 0;
	m_SunShadowMapSerial++;
}

void AuGLSL::ClearSunShadowMap()
{
	if(!m_SunShadowMapOn)
		return;
	m_SunShadowMapOn = false;
	m_SunShadowMapSerial++;
}

bool AuGLSL::BeginLightShadowMaps(int size, int lamps)
{
	if(!m_GLf || size < 16 || lamps < 1)
		return false;
	int layers = LIGHT_SHADOW_FACES*qMin(lamps, LIGHT_SHADOW_SLOTS);
	if(m_LightShadowSize != size || m_LightShadowLayers != layers)
	{
		AuSunShadowMapDelete(m_GLf, m_LightShadowFramebuffer, m_LightShadowTexture);
		m_LightShadowSize = size;
		m_LightShadowLayers = layers;
		m_LightShadowFailed = !AuSunShadowMapCreate(m_GLf, size, m_LightShadowFramebuffer, m_LightShadowTexture, layers);
		if(m_LightShadowFailed)
			qWarning() << "error: AuGLSL::BeginLightShadowMaps Unable to make a depth framebuffer of size" << size;
	}
	if(m_LightShadowFailed || !m_LightShadowFramebuffer)
		return false;
	AuSunShadowMapBegin(m_GLf, m_LightShadowFramebuffer, m_LightShadowSize, m_LightShadowSaved);

	m_GLf->glDisable(GL_DEPTH_CLAMP);
	return true;
}

void AuGLSL::LightShadowMapLayer(int layer)
{
	AuSunShadowMapLayer(m_GLf, m_LightShadowTexture, layer);
}

void AuGLSL::EndLightShadowMaps(const AuLightShadowMaps& maps)
{
	AuSunShadowMapEnd(m_GLf, m_LightShadowSaved, m_LightShadowTexture, LIGHT_SHADOW_MAP_UNIT);
	m_LightShadowMaps = maps;
	m_LightShadowSerial++;
}

void AuGLSL::ClearLightShadowMaps()
{
	if(m_LightShadowMaps.m_Count < 1)
		return;
	m_LightShadowMaps.m_Count = 0;
	m_LightShadowSerial++;
}

bool AuGLSL::RebuildIfStale()
{
	if(!m_GLf || m_VariantSerial == AuGLSLShader::VariantSerial())
		return false;

	QGuiApplication::setOverrideCursor(QCursor(Qt::WaitCursor));

	AuOpenGLFunctions* glf = m_GLf;
	glf->glUseProgram(0);
	DestroyPrograms(true);
	CreatePrograms();
	Initialize(*glf, m_MaxLights);

	QGuiApplication::restoreOverrideCursor();
	return true;
}

void AuGLSL::Initialize(AuOpenGLFunctions& GLf, unsigned int maxLights)
{
	m_GLf = &GLf;
	m_MaxLights = maxLights;
	m_VariantSerial = AuGLSLShader::VariantSerial();

	// Load program source from our compressed hash archive. This is not due to the size of the source code, which is not large. 
	// The source code is compressed so it is not easily visible in the final executable to the idly curious.
	Hashpack::ReadFiles(":glsl.har", s_GLSLProgramSrc);
	LoadLegacySurfaceShaders();
	const QDir instanceShaders(QStringLiteral(":/instance-shaders"));
	for(const QString& name : instanceShaders.entryList(QDir::Files))
	{
		QFile source(instanceShaders.filePath(name));
		if(source.open(QIODevice::ReadOnly)) s_GLSLProgramSrc.insert(name, qCompress(source.readAll()));
	}
	if(s_DebugGLSL)
		qDebug() << "GLSL shader source loaded from hash archive" << s_GLSLProgramSrc.size() << "files";
	if(s_GLSLProgramSrc.empty())
		return;

	GLint bufferTexels = 0;
	GLf.glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &bufferTexels);
	m_MaxPlantInstances = bufferTexels / AuGLPlantInstance::Texels;

	GLint textureUnits = 0;
	GLf.glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &textureUnits);
	AuGLSLShader::SetShadowMapsSupported(textureUnits > SUN_SHADOW_MAP_UNIT);
	if(s_DebugGLSL || textureUnits <= SUN_SHADOW_MAP_UNIT)
		qDebug() << "GLSL fragment texture units" << textureUnits << "sun shadow map needs" << SUN_SHADOW_MAP_UNIT + 1;

	AuGLSLProgramOpt opt(maxLights, this);
	m_Animal->Build(GLf, opt);
	m_AnimalFog->Build(GLf, opt);
	m_AnimalGlobe->Build(GLf, opt);
	m_AnimalGlobeFog->Build(GLf, opt);
	m_AnimalRingworld->Build(GLf, opt);
	m_AnimalRingworldFog->Build(GLf, opt);
	m_AnimalClothing->Build(GLf, opt);
	m_AnimalClothingFog->Build(GLf, opt);
	m_AnimalClothingGlobe->Build(GLf, opt);
	m_AnimalClothingGlobeFog->Build(GLf, opt);
	m_AnimalClothingRingworld->Build(GLf, opt);
	m_AnimalClothingRingworldFog->Build(GLf, opt);
	m_AnimalHair->Build(GLf, opt);
	m_AnimalHairFog->Build(GLf, opt);
	m_AnimalHairGlobe->Build(GLf, opt);
	m_AnimalHairGlobeFog->Build(GLf, opt);
	m_AnimalHairRingworld->Build(GLf, opt);
	m_AnimalHairRingworldFog->Build(GLf, opt);
	m_AquaticFlora->Build(GLf, opt);
	m_AquaticFloraRingworld->Build(GLf, opt);
	m_Atmosphere->Build(GLf, opt);
	m_Aurora->Build(GLf, opt);
	m_AtmosphereRingworld->Build(GLf, opt);
	m_BlackHole->Build(GLf, opt);
	m_BlackHoleSphere->Build(GLf, opt);
	m_Body->Build(GLf, opt);
	m_BodyFog->Build(GLf, opt);
	m_BodyFogGlobe->Build(GLf, opt);
	m_BodyGlobe->Build(GLf, opt);
	m_BodyFogRingworld->Build(GLf, opt);
	m_BodyRingworld->Build(GLf, opt);
	m_Cloud->Build(GLf, opt);
	m_CloudRingworld->Build(GLf, opt);
	m_Color->Build(GLf, opt);
	m_FarGlobe->Build(GLf, opt);
	m_FarGlobeLit->Build(GLf, opt);
	m_FarGlobeLitClouds->Build(GLf, opt);
	m_FarGlobeLitLava->Build(GLf, opt);
	m_FarGlobeLitLavaClouds->Build(GLf, opt);
	m_FarRingworldLit->Build(GLf, opt);
	m_FarRingworldLitClouds->Build(GLf, opt);
	m_FarStar->Build(GLf, opt);
	m_Flag->Build(GLf, opt);
	m_Flora->Build(GLf, opt);
	m_FloraRingworld->Build(GLf, opt);
	m_GalaxyCloud->Build(GLf, opt);
	m_GalaxyStar->Build(GLf, opt);
	m_GasGiant->Build(GLf, opt);
	m_GasGiantLayer->Build(GLf, opt);
	m_Globe->Build(GLf, opt);
	m_GlobeFlora->Build(GLf, opt);
	m_GlobeLit->Build(GLf, opt);
	m_GlobeLitFlora->Build(GLf, opt);
	m_Lava->Build(GLf, opt);
	m_LavaNoBump->Build(GLf, opt);
	m_Line->Build(GLf, opt);
	m_LineFog->Build(GLf, opt);
	m_Model->Build(GLf, opt);
	m_ModelTex->Build(GLf, opt);
	m_ModelTexColor->Build(GLf, opt);
	m_ModelTexFog->Build(GLf, opt);
	m_ModelTexFogGlobe->Build(GLf, opt);
	m_ModelTexFogRingworld->Build(GLf, opt);
	m_NearGlobe->Build(GLf, opt);
	m_NearGlobeFog->Build(GLf, opt);
	m_NearGlobeLava->Build(GLf, opt);
	m_NearGlobeLavaFog->Build(GLf, opt);
	m_NearRingworld->Build(GLf, opt);
	m_NearRingworldFog->Build(GLf, opt);
	m_NearRingworldGlow->Build(GLf, opt);
	m_NearRingworldGlowFog->Build(GLf, opt);
	m_NearStar->Build(GLf, opt);
	m_Nebula->Build(GLf, opt);
	m_PhotonSphere->Build(GLf, opt);
	m_Rain->Build(GLf, opt);
	m_RainRingworld->Build(GLf, opt);
	m_RingworldFlag->Build(GLf, opt);
	m_RingworldFlora->Build(GLf, opt);
	m_RingworldHull->Build(GLf, opt);
	m_RingworldHullFog->Build(GLf, opt);
	m_RingworldLitFlora->Build(GLf, opt);
	m_RingworldStatue->Build(GLf, opt);
	m_RingworldTerrainLitFlora->Build(GLf, opt);
	m_RingworldTerrainStatue->Build(GLf, opt);
	m_Rock->Build(GLf, opt);
	m_RockRingworld->Build(GLf, opt);
	m_Sc->Build(GLf, opt);
	m_ScFog->Build(GLf, opt);
	m_ScGlobe->Build(GLf, opt);
	m_ScGlobeFog->Build(GLf, opt);
	m_ScRingworld->Build(GLf, opt);
	m_ScRingworldFog->Build(GLf, opt);
	m_ScDepth->Build(GLf, opt);
	m_AnimalDepth->Build(GLf, opt);
	m_BodyDepth->Build(GLf, opt);
	m_ModelDepth->Build(GLf, opt);
	m_ModelDepthAlpha->Build(GLf, opt);
	m_GlobeDepth->Build(GLf, opt);
	m_FloraDepth->Build(GLf, opt);
	m_ScDepthAlpha->Build(GLf, opt);
	m_ShadowSquare->Build(GLf, opt);
	m_Shield->Build(GLf, opt);
	m_ShieldHits->Build(GLf, opt);
	m_SkyBox->Build(GLf, opt);
	m_Snow->Build(GLf, opt);
	m_SnowRingworld->Build(GLf, opt);
	m_Splat->Build(GLf, opt);
	m_SpriteActualSize->Build(GLf, opt);
	m_SpriteSize->Build(GLf, opt);
	m_SpriteSizeColor->Build(GLf, opt);
	m_TerrainLit->Build(GLf, opt);
	m_TerrainLitFlora->Build(GLf, opt);
	m_TexBar->Build(GLf, opt);
	m_TexOffset->Build(GLf, opt);
	m_Texture->Build(GLf, opt);
	m_WarpTunnel->Build(GLf, opt);
	m_Water->Build(GLf, opt);
	m_WaterNoBump->Build(GLf, opt);
	m_WaterNoBumpNoHole->Build(GLf, opt);
	m_WaterNoHole->Build(GLf, opt);
	m_WaterRingworld->Build(GLf, opt);
	m_WaterRingworldNoBump->Build(GLf, opt);
	m_WaterRingworldNoBumpNoHole->Build(GLf, opt);
	m_WaterRingworldNoHole->Build(GLf, opt);

	// Deselect shaders from the GL context to restore default OpenGL behavior.
	DeselectProgram();

	// The .glsl program source code hash table is no longer needed.
	s_GLSLProgramSrc.clear();
}

void AuGLSL::EnsureLegacyTerrainShaders()
{
	if(m_LegacyTerrainReady) return;
	// Compile only when a legacy world needs them. Modern contexts retain their
	// existing sampler requirements and shader programs.
	Hashpack::ReadFiles(":glsl.har", s_GLSLProgramSrc);
	LoadLegacySurfaceShaders();
	LoadLegacyTerrainShaders();
	const AuGLSLProgramOpt opt(m_MaxLights, this);
	m_LegacyTerrainLit->Build(*m_GLf, opt);
	m_LegacyTerrainLitFlora->Build(*m_GLf, opt);
	m_LegacyRingworldTerrainLitFlora->Build(*m_GLf, opt);
	m_LegacyTerrainReady = true;
	s_GLSLProgramSrc.clear();
	DeselectProgram();
}

void AuGLSL::InvalidateLights()
{
	m_Animal->InvalidateLights();
	m_AnimalFog->InvalidateLights();
	m_AnimalGlobe->InvalidateLights();
	m_AnimalGlobeFog->InvalidateLights();
	m_AnimalRingworld->InvalidateLights();
	m_AnimalRingworldFog->InvalidateLights();
	m_AnimalClothing->InvalidateLights();
	m_AnimalClothingFog->InvalidateLights();
	m_AnimalClothingGlobe->InvalidateLights();
	m_AnimalClothingGlobeFog->InvalidateLights();
	m_AnimalClothingRingworld->InvalidateLights();
	m_AnimalClothingRingworldFog->InvalidateLights();
	m_AnimalHair->InvalidateLights();
	m_AnimalHairFog->InvalidateLights();
	m_AnimalHairGlobe->InvalidateLights();
	m_AnimalHairGlobeFog->InvalidateLights();
	m_AnimalHairRingworld->InvalidateLights();
	m_AnimalHairRingworldFog->InvalidateLights();
	m_AquaticFlora->InvalidateLights();
	m_AquaticFloraRingworld->InvalidateLights();
	//m_Atmosphere->InvalidateLights();
	//m_AtmosphereRingworld->InvalidateLights();
	//m_BlackHole->InvalidateLights();
	//m_BlackHoleSphere->InvalidateLights();
	m_Body->InvalidateLights();
	m_BodyFog->InvalidateLights();
	m_BodyFogGlobe->InvalidateLights();
	m_BodyGlobe->InvalidateLights();
	m_BodyFogRingworld->InvalidateLights();
	m_BodyRingworld->InvalidateLights();
	//m_Cloud->InvalidateLights();
	//m_CloudRingworld->InvalidateLights();
	//m_Color->InvalidateLights();
	//m_FarGlobe->InvalidateLights();
	//m_FarGlobeLit->InvalidateLights();
	//m_FarGlobeLitClouds->InvalidateLights();
	//m_FarGlobeLitLava->InvalidateLights();
	//m_FarGlobeLitLavaClouds->InvalidateLights();
	//m_FarRingworldLit->InvalidateLights();
	//m_FarRingworldLitClouds->InvalidateLights();
	//m_FarStar->InvalidateLights();
	m_Flag->InvalidateLights();
	m_Flora->InvalidateLights();
	m_FloraRingworld->InvalidateLights();
	//m_GalaxyCloud->InvalidateLights();
	//m_GalaxyStar->InvalidateLights();
	//m_GasGiant->InvalidateLights();
	//m_GasGiantLayer->InvalidateLights();
	//m_Globe->InvalidateLights();
	//m_GlobeFlora->InvalidateLights();
	//m_GlobeLit->InvalidateLights();
	//m_GlobeLitFlora->InvalidateLights();
	//m_Lava->InvalidateLights();
	//m_LavaNoBump->InvalidateLights();
	//m_Line->InvalidateLights();
	//m_LineFog->InvalidateLights();
	m_Model->InvalidateLights();
	m_ModelTex->InvalidateLights();
	m_ModelTexColor->InvalidateLights();
	m_ModelTexFog->InvalidateLights();
	m_ModelTexFogGlobe->InvalidateLights();
	m_ModelTexFogRingworld->InvalidateLights();
	//m_NearGlobe->InvalidateLights();
	//m_NearGlobeFog->InvalidateLights();
	//m_NearGlobeLava->InvalidateLights();
	//m_NearGlobeLavaFog->InvalidateLights();
	//m_NearRingworld->InvalidateLights();
	//m_NearRingworldFog->InvalidateLights();
	//m_NearRingworldGlow->InvalidateLights();
	//m_NearRingworldGlowFog->InvalidateLights();
	//m_NearStar->InvalidateLights();
	//m_Nebula->InvalidateLights();
	//m_PhotonSphere->InvalidateLights();
	//m_Rain->InvalidateLights();
	//m_RainRingworld->InvalidateLights();
	m_RingworldFlag->InvalidateLights();
	//m_RingworldFlora->InvalidateLights();
	//m_RingworldHull->InvalidateLights();
	//m_RingworldHullFog->InvalidateLights();
	//m_RingworldLitFlora->InvalidateLights();
	//m_RingworldStatue->InvalidateLights();
	//m_RingworldTerrainLitFlora->InvalidateLights();
	//m_RingworldTerrainStatue->InvalidateLights();
	m_Rock->InvalidateLights();
	m_RockRingworld->InvalidateLights();
	m_Sc->InvalidateLights();
	m_ScFog->InvalidateLights();
	m_ScGlobe->InvalidateLights();
	m_ScGlobeFog->InvalidateLights();
	m_ScRingworld->InvalidateLights();
	m_ScRingworldFog->InvalidateLights();
	//m_ShadowSquare->InvalidateLights();
	//m_Shield->InvalidateLights();
	//m_ShieldHits->InvalidateLights();
	//m_SkyBox->InvalidateLights();
	//m_Snow->InvalidateLights();
	//m_SnowRingworld->InvalidateLights();
	//m_Splat->InvalidateLights();
	//m_SpriteActualSize->InvalidateLights();
	//m_SpriteSize->InvalidateLights();
	//m_SpriteSizeColor->InvalidateLights();
	//m_TerrainLit->InvalidateLights();
	//m_TerrainLitFlora->InvalidateLights();
	//m_TexBar->InvalidateLights();
	//m_TexOffset->InvalidateLights();
	//m_Texture->InvalidateLights();
	//m_WarpTunnel->InvalidateLights();
	//m_Water->InvalidateLights();
	//m_WaterNoBump->InvalidateLights();
	//m_WaterNoBumpNoHole->InvalidateLights();
	//m_WaterNoHole->InvalidateLights();
	//m_WaterRingworld->InvalidateLights();
	//m_WaterRingworldNoBump->InvalidateLights();
	//m_WaterRingworldNoBumpNoHole->InvalidateLights();
	//m_WaterRingworldNoHole->InvalidateLights();
}

void AuGLSL::InvalidateSuns()
{
	m_Animal->InvalidateSuns();
	m_AnimalFog->InvalidateSuns();
	m_AnimalGlobe->InvalidateSuns();
	m_AnimalGlobeFog->InvalidateSuns();
	m_AnimalRingworld->InvalidateSuns();
	m_AnimalRingworldFog->InvalidateSuns();
	m_AnimalClothing->InvalidateSuns();
	m_AnimalClothingFog->InvalidateSuns();
	m_AnimalClothingGlobe->InvalidateSuns();
	m_AnimalClothingGlobeFog->InvalidateSuns();
	m_AnimalClothingRingworld->InvalidateSuns();
	m_AnimalClothingRingworldFog->InvalidateSuns();
	m_AnimalHair->InvalidateSuns();
	m_AnimalHairFog->InvalidateSuns();
	m_AnimalHairGlobe->InvalidateSuns();
	m_AnimalHairGlobeFog->InvalidateSuns();
	m_AnimalHairRingworld->InvalidateSuns();
	m_AnimalHairRingworldFog->InvalidateSuns();
	m_AquaticFlora->InvalidateSuns();
	m_AquaticFloraRingworld->InvalidateSuns();
	//m_Atmosphere->InvalidateSuns();
	//m_AtmosphereRingworld->InvalidateSuns();
	//m_BlackHole->InvalidateSuns();
	//m_BlackHoleSphere->InvalidateSuns();
	m_Body->InvalidateSuns();
	m_BodyFog->InvalidateSuns();
	m_BodyFogGlobe->InvalidateSuns();
	m_BodyGlobe->InvalidateSuns();
	m_BodyFogRingworld->InvalidateSuns();
	m_BodyRingworld->InvalidateSuns();
	//m_Cloud->InvalidateSuns();
	//m_CloudRingworld->InvalidateSuns();
	//m_Color->InvalidateSuns();
	//m_FarGlobe->InvalidateSuns();
	//m_FarGlobeLit->InvalidateSuns();
	//m_FarGlobeLitClouds->InvalidateSuns();
	//m_FarGlobeLitLava->InvalidateSuns();
	//m_FarGlobeLitLavaClouds->InvalidateSuns();
	//m_FarRingworldLit->InvalidateSuns();
	//m_FarRingworldLitClouds->InvalidateSuns();
	//m_FarStar->InvalidateSuns();
	m_Flag->InvalidateSuns();
	m_Flora->InvalidateSuns();
	m_FloraRingworld->InvalidateSuns();
	//m_GalaxyCloud->InvalidateSuns();
	//m_GalaxyStar->InvalidateSuns();
	//m_GasGiant->InvalidateSuns();
	//m_GasGiantLayer->InvalidateSuns();
	//m_Globe->InvalidateSuns();
	//m_GlobeFlora->InvalidateSuns();
	//m_GlobeLit->InvalidateSuns();
	//m_GlobeLitFlora->InvalidateSuns();
	//m_Lava->InvalidateSuns();
	//m_LavaNoBump->InvalidateSuns();
	//m_Line->InvalidateSuns();
	//m_LineFog->InvalidateSuns();
	m_Model->InvalidateSuns();
	m_ModelTex->InvalidateSuns();
	m_ModelTexColor->InvalidateSuns();
	m_ModelTexFog->InvalidateSuns();
	m_ModelTexFogGlobe->InvalidateSuns();
	m_ModelTexFogRingworld->InvalidateSuns();
	//m_NearGlobe->InvalidateSuns();
	//m_NearGlobeFog->InvalidateSuns();
	//m_NearGlobeLava->InvalidateSuns();
	//m_NearGlobeLavaFog->InvalidateSuns();
	//m_NearRingworld->InvalidateSuns();
	//m_NearRingworldFog->InvalidateSuns();
	//m_NearRingworldGlow->InvalidateSuns();
	//m_NearRingworldGlowFog->InvalidateSuns();
	//m_NearStar->InvalidateSuns();
	//m_Nebula->InvalidateSuns();
	//m_PhotonSphere->InvalidateSuns();
	//m_Rain->InvalidateSuns();
	//m_RainRingworld->InvalidateSuns();
	m_RingworldFlag->InvalidateSuns();
	//m_RingworldFlora->InvalidateSuns();
	//m_RingworldHull->InvalidateSuns();
	//m_RingworldHullFog->InvalidateSuns();
	//m_RingworldLitFlora->InvalidateSuns();
	//m_RingworldStatue->InvalidateSuns();
	//m_RingworldTerrainLitFlora->InvalidateSuns();
	//m_RingworldTerrainStatue->InvalidateSuns();
	m_Rock->InvalidateSuns();
	m_RockRingworld->InvalidateSuns();
	m_Sc->InvalidateSuns();
	m_ScFog->InvalidateSuns();
	m_ScGlobe->InvalidateSuns();
	m_ScGlobeFog->InvalidateSuns();
	m_ScRingworld->InvalidateSuns();
	m_ScRingworldFog->InvalidateSuns();
	//m_ShadowSquare->InvalidateSuns();
	//m_Shield->InvalidateSuns();
	//m_ShieldHits->InvalidateSuns();
	//m_SkyBox->InvalidateSuns();
	//m_Snow->InvalidateSuns();
	//m_SnowRingworld->InvalidateSuns();
	//m_Splat->InvalidateSuns();
	//m_SpriteActualSize->InvalidateSuns();
	//m_SpriteSize->InvalidateSuns();
	//m_SpriteSizeColor->InvalidateSuns();
	//m_TerrainLit->InvalidateSuns();
	//m_TerrainLitFlora->InvalidateSuns();
	//m_TexBar->InvalidateSuns();
	//m_TexOffset->InvalidateSuns();
	//m_Texture->InvalidateSuns();
	//m_WarpTunnel->InvalidateSuns();
	//m_Water->InvalidateSuns();
	//m_WaterNoBump->InvalidateSuns();
	//m_WaterNoBumpNoHole->InvalidateSuns();
	//m_WaterNoHole->InvalidateSuns();
	//m_WaterRingworld->InvalidateSuns();
	//m_WaterRingworldNoBump->InvalidateSuns();
	//m_WaterRingworldNoBumpNoHole->InvalidateSuns();
	//m_WaterRingworldNoHole->InvalidateSuns();
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

bool AuRenderCounters::s_On = false;
quint64 AuRenderCounters::s_DrawCalls = 0;
quint64 AuRenderCounters::s_Vertices = 0;

bool AuGLSLShader::s_PerPixelLighting = false;
float AuGLSLShader::s_PerPixelSkinGloss = .4f;
float AuGLSLShader::s_PerPixelClothGloss = .1f;
float AuGLSLShader::s_PerPixelHairGloss = .5f;
bool AuGLSLShader::s_Shadows = false;
bool AuGLSLShader::s_ShadowsDebug = false;
bool AuGLSLShader::s_ShadowMaps = true;
bool AuGLSLShader::s_ShadowMapsSupported = true;
int AuGLSLShader::s_ShadowMapSoftness = 1;
int AuGLSLShader::s_ShadowMapSize = 2048;
double AuGLSLShader::s_ShadowMapRadius = 500 * 3.28083989501312;
double AuGLSLShader::s_ShadowMapBias = 1;
unsigned int AuGLSLShader::s_ShadowCasters = (1u << SSF_Count) - 1;
bool AuGLSLShader::s_ShadowSecondSun = false;
int AuGLSLShader::s_ShadowLights = 0;
double AuGLSLShader::s_ShadowCasterLimit[SSF_Count] = { 5000 * 3.28083989501312, 5000 * 3.28083989501312,
		100 * 3.28083989501312, 150 * 3.28083989501312 };

static float ValidGloss(float gloss)
{
	if(!(gloss >= 0.f))
		return 0.f;
	return gloss > 1.f ? 1.f : gloss;
}
unsigned int AuGLSLShader::s_VariantSerial = 1;

void AuGLSLShader::SetPerPixelLighting(bool on)
{
	if(s_PerPixelLighting != on)
		s_VariantSerial++;
	s_PerPixelLighting = on;
}

void AuGLSLShader::SetPerPixelSkinGloss(float gloss)
{
	if(!(gloss >= 0.f))
		gloss = 0.f;
	if(gloss > 1.f)
		gloss = 1.f;
	if(s_PerPixelSkinGloss != gloss)
		s_VariantSerial++;
	s_PerPixelSkinGloss = gloss;
}

void AuGLSLShader::SetPerPixelClothGloss(float gloss)
{
	gloss = ValidGloss(gloss);
	if(s_PerPixelClothGloss != gloss)
		s_VariantSerial++;
	s_PerPixelClothGloss = gloss;
}

void AuGLSLShader::SetPerPixelHairGloss(float gloss)
{
	gloss = ValidGloss(gloss);
	if(s_PerPixelHairGloss != gloss)
		s_VariantSerial++;
	s_PerPixelHairGloss = gloss;
}

void AuGLSLShader::SetShadows(bool on)
{
	if(s_Shadows != on)
		s_VariantSerial++;
	s_Shadows = on;
}

void AuGLSLShader::SetShadowsDebug(bool on)
{
	if(s_ShadowsDebug != on)
		s_VariantSerial++;
	s_ShadowsDebug = on;
}

void AuGLSLShader::SetShadowMaps(bool on)
{
	if(s_ShadowMaps != on)
		s_VariantSerial++;
	s_ShadowMaps = on;
}

bool AuGLSLShader::ShadowMaps()
{
	return s_PerPixelLighting && s_Shadows && s_ShadowMaps && s_ShadowMapsSupported;
}

void AuGLSLShader::SetShadowMapsSupported(bool supported)
{
	s_ShadowMapsSupported = supported;
}

void AuGLSLShader::SetShadowMapSoftness(int texels)
{
	texels = texels < 0 ? 0 : (texels > 2 ? 2 : texels);
	if(s_ShadowMapSoftness != texels)
		s_VariantSerial++;
	s_ShadowMapSoftness = texels;
}

void AuGLSLShader::SetShadowMapSize(int texels)
{
	s_ShadowMapSize = texels < 512 ? 512 : (texels > 8192 ? 8192 : texels);
}

int AuGLSLShader::ShadowMapSize()
{
	return s_ShadowMapSize;
}

void AuGLSLShader::SetShadowMapRadiusMeters(double meters)
{
	if(!(meters >= 20))
		meters = 20;
	if(meters > 5000)
		meters = 5000;
	s_ShadowMapRadius = meters * 3.28083989501312;
}

double AuGLSLShader::ShadowMapRadiusFeet()
{
	return s_ShadowMapRadius;
}

void AuGLSLShader::SetShadowMapBias(double bias)
{
	if(!(bias >= 0))
		bias = 0;
	s_ShadowMapBias = bias > 10 ? 10 : bias;
}

double AuGLSLShader::ShadowMapBias()
{
	return s_ShadowMapBias;
}

void AuGLSLShader::SetShadowCasters(unsigned int families)
{
	s_ShadowCasters = families & ((1u << SSF_Count) - 1);
}

unsigned int AuGLSLShader::ShadowCasters()
{
	return s_ShadowCasters;
}

void AuGLSLShader::SetShadowSecondSun(bool on)
{
	s_ShadowSecondSun = on;
}

bool AuGLSLShader::ShadowSecondSun()
{
	return s_ShadowSecondSun;
}

void AuGLSLShader::SetShadowLights(int count)
{
	count = count < 0 ? 0 : (count > LIGHT_SHADOW_SLOTS ? LIGHT_SHADOW_SLOTS : count);
	if((s_ShadowLights > 0) != (count > 0))
		s_VariantSerial++;
	s_ShadowLights = count;
}

int AuGLSLShader::ShadowLights()
{
	return s_ShadowLights;
}

void AuGLSLShader::SetShadowCasterLimitMeters(int family, double meters)
{
	if(family < 0 || family >= SSF_Count)
		return;
	if(!(meters >= 5))
		meters = 5;
	if(meters > 5000)
		meters = 5000;
	s_ShadowCasterLimit[family] = meters * 3.28083989501312;
}

double AuGLSLShader::ShadowCasterLimitFeet(int family)
{
	return (family < 0 || family >= SSF_Count) ? 0 : s_ShadowCasterLimit[family];
}

bool AuGLSLShader::Shadows()
{
	return s_Shadows;
}

float AuGLSLShader::PerPixelSkinGloss()
{
	return s_PerPixelSkinGloss;
}

unsigned int AuGLSLShader::VariantSerial()
{
	return s_VariantSerial;
}

bool AuGLSLShader::PerPixelLighting()
{
	return s_PerPixelLighting;
}

AuGLSLShader::AuGLSLShader(AuOpenGLFunctions& GLf, GLenum shaderType, const QString& shaderName, unsigned int maxLights,
		const QByteArray& extraDefines)
{
	if(s_DebugGLSL)
		qDebug() << " AuGLSLShader::AuGLSLShader" << shaderName;
	Q_ASSERT(shaderType != GL_VERTEX_SHADER || maxLights != 0);	// Vertex shader requires a non-zero maxLights.

	// Locate the source code in the hash table loaded from the glsl.har file.
	QHash<QString, QByteArray>::const_iterator psi = s_GLSLProgramSrc.find(QString("%1.glsl").arg(shaderName));
	if(psi == s_GLSLProgramSrc.end() || (*psi).isEmpty())
	{
		// Abort if a program source fails to load.
		QString title = QObject::tr("%1 Load Error").arg(shaderType == GL_VERTEX_SHADER ? "Vertex Shader" : "Fragment Shader");
		ReportSkyBoxShaderError(title,
				QObject::tr("<html>Failed to load shader %1.<br>"
					"This is a critical error. The program must abort.</html>").arg(shaderName));
		//exit(-1);
		m_Shader = 0;
		return;
	}

	// Create an OpenGL shader object.
	m_Shader = GLf.glCreateShader(shaderType);
	if(!m_Shader)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Creation Error"),
			QObject::tr("Unable to create shader %1.").arg(shaderName));
		return;
	}

	// Read the source code from the hash table of compressed source code.
	QByteArray src = AuUncompress(*psi, __FILE__, __LINE__,shaderName);

	// Change the version in the shader source to match our current OpenGL version.
	// All shader source is marked as '#version 150'.
	if(GLMajorVersion == 3 && GLMinorVersion == 0)
		src.replace(QByteArray("#version 150"), QByteArray("#version 130"));
	else if(GLMajorVersion == 3 && GLMinorVersion == 1)
		src.replace(QByteArray("#version 150"), QByteArray("#version 140"));
	//else if(GLMajorVersion == 3 && GLMinorVersion == 2)
		//src.replace(QByteArray("#version 150"), QByteArray("#version 150"));
	else if(GLMajorVersion == 3 && GLMinorVersion == 3)
		src.replace(QByteArray("#version 150"), QByteArray("#version 330"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 0)
		src.replace(QByteArray("#version 150"), QByteArray("#version 400"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 1)
		src.replace(QByteArray("#version 150"), QByteArray("#version 410"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 2)
		src.replace(QByteArray("#version 150"), QByteArray("#version 420"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 3)
		src.replace(QByteArray("#version 150"), QByteArray("#version 430"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 4)
		src.replace(QByteArray("#version 150"), QByteArray("#version 440"));
	else if(GLMajorVersion == 4 && GLMinorVersion == 5)
		src.replace(QByteArray("#version 150"), QByteArray("#version 450"));

	src.replace(QByteArray("TERRAIN_PAVE_EDGE_RANGE"), QByteArray::number(TERRAIN_PAVE_EDGE_RANGE));
	src.replace(QByteArray("TERRAIN_PAVE_HARD_MAX"), QByteArray::number(TERRAIN_PAVE_HARD_MAX));

	if(s_PerPixelLighting)
	{
		int versionAt = src.indexOf("#version");
		int lineEnd = versionAt < 0 ? -1 : src.indexOf('\n', versionAt);
		if(lineEnd >= 0)
		{
			QByteArray defines("#define PER_PIXEL_LIGHTING 1\n");
			defines += "#define PER_PIXEL_SKIN_GLOSS " + QByteArray::number((double)s_PerPixelSkinGloss, 'f', 4) + "\n";
			defines += "#define PER_PIXEL_CLOTH_GLOSS " + QByteArray::number((double)s_PerPixelClothGloss, 'f', 4) + "\n";
			defines += "#define PER_PIXEL_HAIR_GLOSS " + QByteArray::number((double)s_PerPixelHairGloss, 'f', 4) + "\n";
			if(s_Shadows)
				defines += "#define SHADOWS 1\n";
			if(s_Shadows && s_ShadowsDebug)
				defines += "#define SHADOWS_DEBUG 1\n";
			if(s_Shadows && s_ShadowMaps && s_ShadowMapsSupported)
			{
				defines += "#define SHADOW_MAPS 1\n";
				defines += "#define SHADOW_MAP_PCF " + QByteArray::number(s_ShadowMapSoftness) + "\n";
				if(s_ShadowLights > 0)
					defines += "#define LIGHT_SHADOW_MAPS 1\n";
			}
			src.insert(lineEnd + 1, defines);
		}
	}

	if(!extraDefines.isEmpty())
	{
		int versionAt = src.indexOf("#version");
		int lineEnd = versionAt < 0 ? -1 : src.indexOf('\n', versionAt);
		if(lineEnd >= 0)
			src.insert(lineEnd + 1, extraDefines);
	}

	// Resolve our special includes.
	static const char* const volIncludes[7][2] =
	{
		{ "#VolCloudRingSide", "H_VolCloudRingAir.glsl" },
		{ "#VolCloudRing", "H_VolCloudRing.glsl" },
		{ "#VolCloudAir", "H_VolCloudAir.glsl" },
		{ "#VolCloudGlobeSide", "H_VolCloudGlobeAir.glsl" },
		{ "#VolCloudLight", "H_VolCloudLight.glsl" },
		{ "#DitherFrag", "H_Dither.glsl" },
		{ "#VolCloudCommon", "H_VolCloud.glsl" }
	};
	for(int v=0; v<7; v++)
		if(src.contains(volIncludes[v][0]))
		{
			QHash<QString, QByteArray>::const_iterator vci = s_GLSLProgramSrc.find(QString::fromLatin1(volIncludes[v][1]));
			if(vci != s_GLSLProgramSrc.end() && !(*vci).isEmpty())
				src.replace(QByteArray(volIncludes[v][0]), AuUncompress(*vci, __FILE__, __LINE__, shaderName));
		}
	if(src.contains("#FloraVertex"))
		src.replace("#FloraVertex", qUncompress(s_GLSLProgramSrc.value(QStringLiteral("H_FloraVertex.glsl"))));
	src.replace("FLORA_INSTANCE_TEXELS", QByteArray::number(AuGLPlantInstance::Texels));
	if(src.contains("#SunLightGlobe"))
	{
		QHash<QString, QByteArray>::const_iterator lsi = s_GLSLProgramSrc.find(QString("H_SunLightGlobe.glsl"));
		if(lsi == s_GLSLProgramSrc.end() || (*lsi).isEmpty())
		{
			// Abort if we fail to load the light code.
			QString title = QObject::tr("%1 Load Error").arg(shaderType == GL_VERTEX_SHADER ? "Vertex Shader" : "Fragment Shader");
			ReportSkyBoxShaderError(title,
					QObject::tr("<html>Failed to include H_SunLightGlobe.glsl in shader %1.<br>"
						"This is a critical error. The program must abort.</html>").arg(shaderName));
			GLf.glDeleteShader(m_Shader);
			//exit(-1);
			m_Shader = 0;
			return;
		}
		QByteArray light = AuUncompress(*lsi, __FILE__, __LINE__,shaderName);
		src.replace(QByteArray("#SunLightGlobe"), light);
	}
	else if(src.contains("#SunLightRingworld"))
	{
		QHash<QString, QByteArray>::const_iterator lsi = s_GLSLProgramSrc.find(QString("H_SunLightRingworld.glsl"));
		if(lsi == s_GLSLProgramSrc.end() || (*lsi).isEmpty())
		{
			// Abort if we fail to load the light code.
			QString title = QObject::tr("%1 Load Error").arg(shaderType == GL_VERTEX_SHADER ? "Vertex Shader" : "Fragment Shader");
			ReportSkyBoxShaderError(title,
					QObject::tr("<html>Failed to include LightRingworld.glsl in shader %1.<br>"
						"This is a critical error. The program must abort.</html>").arg(shaderName));
			GLf.glDeleteShader(m_Shader);
			//exit(-1);
			m_Shader = 0;
			return;
		}
		QByteArray light = AuUncompress(*lsi, __FILE__, __LINE__,shaderName);
		src.replace(QByteArray("#SunLightRingworld"), light);
	}
	else if(src.contains("#SunLight"))
	{
		QHash<QString, QByteArray>::const_iterator lsi = s_GLSLProgramSrc.find(QString("H_SunLight.glsl"));
		if(lsi == s_GLSLProgramSrc.end() || (*lsi).isEmpty())
		{
			// Abort if we fail to load the light code.
			QString title = QObject::tr("%1 Load Error").arg(shaderType == GL_VERTEX_SHADER ? "Vertex Shader" : "Fragment Shader");
			ReportSkyBoxShaderError(title,
					QObject::tr("<html>Failed to include H_SunLight.glsl in shader %1.<br>"
						"This is a critical error. The program must abort.</html>").arg(shaderName));
			GLf.glDeleteShader(m_Shader);
			//exit(-1);
			m_Shader = 0;
			return;
		}
		QByteArray light = AuUncompress(*lsi, __FILE__, __LINE__,shaderName);
		src.replace(QByteArray("#SunLight"), light);
	}

	QString maxl = QString("%1").arg(maxLights);
	src.replace(QByteArray("MAX_LIGHTS"), maxl.toUtf8());

	QString maxab = QString("%1").arg(MAX_ANIMAL_BONES);
	src.replace(QByteArray("MAX_ANIMAL_BONES"), maxab.toUtf8());

	// Load the source code into the shader object.
	const char* srcData = src.constData();
	GLf.glShaderSource(m_Shader, 1, &srcData, NULL);

	// Compile the shader source code.
	GLf.glCompileShader(m_Shader);
	GLint compiled;
	GLf.glGetShaderiv(m_Shader, GL_COMPILE_STATUS, &compiled);
#if !defined(QT_NO_DEBUG)
	DumpInfoLog(GLf);
#endif
	if(!compiled)
	{
		// Abort if a program fails to compile.
		QString title = QObject::tr("%1 Compile Error").arg(shaderType == GL_VERTEX_SHADER ? "Vertex Shader" : "Fragment Shader");
		ReportSkyBoxShaderError(title,
				QObject::tr("<html>Failed to compile shader %1.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%2</html>").arg(shaderName).arg(GetInfoLog(GLf)));
		GLf.glDeleteShader(m_Shader);
		m_Shader = 0;
		//exit(-1);
	}
}

QString AuGLSLShader::GetInfoLog(AuOpenGLFunctions& GLf)
{
	QString info;
	GLint infologLen = 0;
	GLf.glGetShaderiv(m_Shader, GL_INFO_LOG_LENGTH, &infologLen);
	if(infologLen > 2)
	{
		GLchar* infoLog = new GLchar[infologLen];
		if(!infoLog)
		{
			qWarning() << "error: AuGLSLShader::GetInfoLog Unable to allocate info log buffer" << infologLen << "chars";
		}
		else
		{
			int charsWritten = 0;
			GLf.glGetShaderInfoLog(m_Shader, infologLen, &charsWritten, infoLog);
			info = QString(infoLog);
			info.replace("\n", "<br>");
			delete [] infoLog;
		}
	}
	return info;
}

void AuGLSLShader::DumpInfoLog(AuOpenGLFunctions& GLf)
{
	if(!s_DebugGLSL)
		return;

	GLint infologLen = 0;
	GLf.glGetShaderiv(m_Shader, GL_INFO_LOG_LENGTH, &infologLen);
	if(infologLen > 2)
	{
		GLchar* infoLog = new GLchar[infologLen];
		if(!infoLog)
		{
			qWarning() << "error: AuGLSLShader::DumpInfoLog Unable to allocate info log buffer" << infologLen << "chars";
		}
		else
		{
			int charsWritten = 0;
			GLf.glGetShaderInfoLog(m_Shader, infologLen, &charsWritten, infoLog);
			qDebug() << "Shader Info Log, Length " << infologLen << '\n' << infoLog;
			delete [] infoLog;
		}
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

AuGLSLProgram::AuGLSLProgram()
{
	m_Program = 0;
	m_GLf = 0;
	m_Owner = 0;
	m_shadowBodyCount = -1;
	m_shadowBody = -1;
	m_ShadowBodiesLooked = false;
	m_ShadowBodySerial = 0;
	m_shadowBodyLocalCount = -1;
	m_shadowBodyLocal = -1;
	m_ShadowBodiesLocalLooked = false;
	m_ShadowBodiesLocalSent = -1;
	m_sunShadowMap = -1;
	m_sunShadowMapMatrix = -1;
	m_sunShadowMapCascade = -1;
	m_sunShadowMapCascadeLocal = -1;
	m_sunShadowMapDir = -1;
	m_sunShadowMapDir2 = -1;
	m_sunShadowMapDir2Local = -1;
	m_lightShadowMap = -1;
	m_lightShadowOf = -1;
	m_lightShadowRot = -1;
	m_lightShadowRotLocal = -1;
	m_lightShadowInfo = -1;
	m_lightShadowParams = -1;
	m_LightShadowLooked = false;
	m_LightShadowSerial = 0;
	m_sunShadowMapInfo = -1;
	m_sunShadowMapMatrixLocal = -1;
	m_sunShadowMapDirLocal = -1;
	m_sunShadowMapInfoLocal = -1;
	m_SunShadowMapLooked = false;
	m_SunShadowMapSerial = 0;
	m_SunShadowMapLocalOn = -1;
	m_fogLayerUp = -1;
	m_fogLayerParams = -1;
	m_fogLayerEye = -1;
	m_FogLayerLooked = false;
	m_FogLayerSerial = 0;
}

AuGLSLProgram::~AuGLSLProgram()
{
}

void AuGLSLProgram::Select()
{
	m_GLf->glUseProgram(m_Program);	// Select this shader program.
	SendShadowBodies();
	SendSunShadowMap();
	SendLightShadowMaps();
	SendFogLayer();
}

void AuGLSLProgram::SendFogLayer()
{
	if(!m_Owner)
		return;
	if(!m_FogLayerLooked)
	{
		m_fogLayerUp = m_GLf->glGetUniformLocation(m_Program, "fogLayerUp");
		m_fogLayerParams = m_GLf->glGetUniformLocation(m_Program, "fogLayerParams");
		m_fogLayerEye = m_GLf->glGetUniformLocation(m_Program, "fogLayerEye");
		m_FogLayerLooked = true;
	}
	if(m_fogLayerUp < 0 && m_fogLayerParams < 0 && m_fogLayerEye < 0)
		return;
	if(m_FogLayerSerial == m_Owner->FogLayerSerial())
		return;
	m_FogLayerSerial = m_Owner->FogLayerSerial();
	if(m_fogLayerUp >= 0)
	{
		const AuPoint& up = m_Owner->FogLayerUpEye();
		m_GLf->glUniform4f(m_fogLayerUp, (GLfloat)up.x, (GLfloat)up.y, (GLfloat)up.z, m_Owner->FogLayerCamAlt());
	}
	if(m_fogLayerParams >= 0)
		m_GLf->glUniform4f(m_fogLayerParams, m_Owner->FogLayerDensity(), m_Owner->FogLayerTop(), m_Owner->FogLayerIntensity(), 0.f);
}

void AuGLSLProgram::SetFogLayerLocal(const AuMatrix4x4& model)
{
	if(!m_Owner)
		return;
	if(!m_FogLayerLooked)
	{
		m_fogLayerUp = m_GLf->glGetUniformLocation(m_Program, "fogLayerUp");
		m_fogLayerParams = m_GLf->glGetUniformLocation(m_Program, "fogLayerParams");
		m_fogLayerEye = m_GLf->glGetUniformLocation(m_Program, "fogLayerEye");
		m_FogLayerLooked = true;
	}
	if(m_fogLayerUp < 0 && m_fogLayerParams < 0 && m_fogLayerEye < 0)
		return;
	m_FogLayerSerial = 0;
	if(m_fogLayerUp >= 0)
	{
		AuPoint upLocal = model.UnProjectVector(m_Owner->FogLayerUpEye());
		upLocal.Unit();
		m_GLf->glUniform4f(m_fogLayerUp, (GLfloat)upLocal.x, (GLfloat)upLocal.y, (GLfloat)upLocal.z, m_Owner->FogLayerCamAlt());
	}
	if(m_fogLayerParams >= 0)
		m_GLf->glUniform4f(m_fogLayerParams, m_Owner->FogLayerDensity(), m_Owner->FogLayerTop(), m_Owner->FogLayerIntensity(), 0.f);
	if(m_fogLayerEye >= 0)
	{
		AuPoint eyeLocal = model.UnProject(0, 0, 0);
		m_GLf->glUniform3f(m_fogLayerEye, (GLfloat)eyeLocal.x, (GLfloat)eyeLocal.y, (GLfloat)eyeLocal.z);
	}
}

void AuGLSLProgram::SendSunShadowMap()
{
	if(!m_SunShadowMapLooked)
	{
		m_sunShadowMap = m_GLf->glGetUniformLocation(m_Program, "sunShadowMap");
		m_sunShadowMapMatrix = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapMatrix");
		m_sunShadowMapCascade = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapCascade");
		m_sunShadowMapCascadeLocal = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapCascadeLocal");
		m_sunShadowMapDir = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapDir");
		m_sunShadowMapDir2 = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapDir2");
		m_sunShadowMapDir2Local = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapDir2Local");
		m_sunShadowMapInfo = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapInfo");
		m_sunShadowMapMatrixLocal = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapMatrixLocal");
		m_sunShadowMapDirLocal = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapDirLocal");
		m_sunShadowMapInfoLocal = m_GLf->glGetUniformLocation(m_Program, "sunShadowMapInfoLocal");
		if(m_sunShadowMap >= 0)
			m_GLf->glUniform1i(m_sunShadowMap, SUN_SHADOW_MAP_UNIT);
		m_SunShadowMapLooked = true;
	}
	if(!m_Owner || m_sunShadowMapInfo < 0 || m_SunShadowMapSerial == m_Owner->SunShadowMapSerial())
		return;
	m_SunShadowMapSerial = m_Owner->SunShadowMapSerial();

	if(!m_Owner->SunShadowMapOn())
	{
		m_GLf->glUniform4f(m_sunShadowMapInfo, 0, 0, 0, 0);
		return;
	}
	const AuSunShadowCascades& cascades = m_Owner->SunShadowMapCascades();
	const AuSunShadowCascades& cascades2 = m_Owner->SunShadowMapCascades2();
	const int all = SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS;
	GLfloat mf[16*SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS];
	GLfloat cf[4*SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS];
	for(int i=0; i<16*all; i++)
		mf[i] = 0;
	for(int i=0; i<4*all; i++)
		cf[i] = 0;
	for(int sun=0; sun<SUN_SHADOW_SUNS; sun++)
	{
		const AuSunShadowCascades& of = sun ? cascades2 : cascades;
		for(int k=0; k<of.m_Count; k++)
		{
			const AuSunShadowFit& fit = of.m_Fit[k];
			int at = sun*SUN_SHADOW_CASCADES + k;
			for(int i=0; i<16; i++)
				mf[16*at + i] = (GLfloat)fit.m_EyeToTex[i];
			cf[4*at] = (GLfloat)fit.m_TexelWorld;
			cf[4*at + 1] = (GLfloat)fit.m_DepthBias;
		}
	}
	const AuSunShadowFit& fit0 = cascades.m_Fit[0];
	m_GLf->glUniformMatrix4fv(m_sunShadowMapMatrix, all, GL_FALSE, mf);
	m_GLf->glUniform4fv(m_sunShadowMapCascade, all, cf);
	m_GLf->glUniform3f(m_sunShadowMapDir, (GLfloat)fit0.m_Dir[0], (GLfloat)fit0.m_Dir[1], (GLfloat)fit0.m_Dir[2]);
	if(m_sunShadowMapDir2 >= 0)
	{
		if(cascades2.m_Count > 0)
		{
			const AuSunShadowFit& fit2 = cascades2.m_Fit[0];
			m_GLf->glUniform3f(m_sunShadowMapDir2, (GLfloat)fit2.m_Dir[0], (GLfloat)fit2.m_Dir[1], (GLfloat)fit2.m_Dir[2]);
		}
		else
			m_GLf->glUniform3f(m_sunShadowMapDir2, 0, 0, 0);
	}
	m_GLf->glUniform4f(m_sunShadowMapInfo, (GLfloat)cascades.m_Count, (GLfloat)fit0.m_TexelUV, (GLfloat)cascades2.m_Count, 0);
}

void AuGLSLProgram::SendSunShadowMapLocal(const AuMatrix4x4& model)
{
	if(!m_Owner || !m_SunShadowMapLooked || m_sunShadowMapInfoLocal < 0)
		return;
	if(!m_Owner->SunShadowMapOn())
	{
		if(m_SunShadowMapLocalOn != 0)
			m_GLf->glUniform4f(m_sunShadowMapInfoLocal, 0, 0, 0, 0);
		m_SunShadowMapLocalOn = 0;
		return;
	}
	const AuSunShadowCascades& cascades = m_Owner->SunShadowMapCascades();
	const AuSunShadowCascades& cascades2 = m_Owner->SunShadowMapCascades2();
	const int all = SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS;
	double localToTex[16], dirs[SUN_SHADOW_SUNS][3] = { { 0, 0, 1 }, { 0, 0, 0 } }, scale = 1;
	GLfloat mf[16*SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS];
	GLfloat cf[4*SUN_SHADOW_CASCADES*SUN_SHADOW_SUNS];
	for(int i=0; i<16*all; i++)
		mf[i] = 0;
	for(int i=0; i<4*all; i++)
		cf[i] = 0;
	for(int sun=0; sun<SUN_SHADOW_SUNS; sun++)
	{
		const AuSunShadowCascades& of = sun ? cascades2 : cascades;
		for(int k=0; k<of.m_Count; k++)
		{
			const AuSunShadowFit& fit = of.m_Fit[k];
			int at = sun*SUN_SHADOW_CASCADES + k;
			AuSunShadowFitLocal(fit, model.GLMatrix(), localToTex, dirs[sun], scale);
			for(int i=0; i<16; i++)
				mf[16*at + i] = (GLfloat)localToTex[i];
			cf[4*at] = (GLfloat)(fit.m_TexelWorld/scale);
			cf[4*at + 1] = (GLfloat)fit.m_DepthBias;
		}
	}
	m_GLf->glUniformMatrix4fv(m_sunShadowMapMatrixLocal, all, GL_FALSE, mf);
	m_GLf->glUniform4fv(m_sunShadowMapCascadeLocal, all, cf);
	m_GLf->glUniform3f(m_sunShadowMapDirLocal, (GLfloat)dirs[0][0], (GLfloat)dirs[0][1], (GLfloat)dirs[0][2]);
	if(m_sunShadowMapDir2Local >= 0)
		m_GLf->glUniform3f(m_sunShadowMapDir2Local, (GLfloat)dirs[1][0], (GLfloat)dirs[1][1], (GLfloat)dirs[1][2]);
	m_GLf->glUniform4f(m_sunShadowMapInfoLocal, (GLfloat)cascades.m_Count, (GLfloat)cascades.m_Fit[0].m_TexelUV,
			(GLfloat)cascades2.m_Count, 0);
	m_SunShadowMapLocalOn = 1;
}

void AuGLSLProgram::SendLightShadowMaps()
{
	if(!m_LightShadowLooked)
	{
		m_lightShadowMap = m_GLf->glGetUniformLocation(m_Program, "lightShadowMap");
		m_lightShadowOf = m_GLf->glGetUniformLocation(m_Program, "lightShadowOf");
		m_lightShadowRot = m_GLf->glGetUniformLocation(m_Program, "lightShadowRot");
		m_lightShadowRotLocal = m_GLf->glGetUniformLocation(m_Program, "lightShadowRotLocal");
		m_lightShadowInfo = m_GLf->glGetUniformLocation(m_Program, "lightShadowInfo");
		m_lightShadowParams = m_GLf->glGetUniformLocation(m_Program, "lightShadowParams");
		if(m_lightShadowMap >= 0)
			m_GLf->glUniform1i(m_lightShadowMap, LIGHT_SHADOW_MAP_UNIT);
		m_LightShadowLooked = true;
	}
	if(!m_Owner || m_lightShadowParams < 0 || m_LightShadowSerial == m_Owner->LightShadowSerial())
		return;
	m_LightShadowSerial = m_Owner->LightShadowSerial();

	const AuLightShadowMaps& maps = m_Owner->LightShadowMaps();
	if(maps.m_Count < 1 || maps.m_Size < 1)
	{
		m_GLf->glUniform4f(m_lightShadowParams, 0, 0, 0, 0);
		return;
	}
	GLfloat of[MAX_POINT_LIGHTS];
	int lights = qMin((int)m_Owner->MaxLights(), MAX_POINT_LIGHTS);
	for(int l=0; l<lights; l++)
		of[l] = -1;
	GLfloat info[4*LIGHT_SHADOW_SLOTS];
	GLfloat rot[9*LIGHT_SHADOW_SLOTS];
	for(int s=0; s<maps.m_Count; s++)
	{
		const AuLightShadowSlot& slot = maps.m_Slot[s];
		if(slot.m_Light >= 0 && slot.m_Light < lights)
			of[slot.m_Light] = (GLfloat)s;
		info[4*s] = (GLfloat)(LIGHT_SHADOW_FACES*s);
		info[4*s + 1] = slot.m_ForwardOnly ? 1.f : 0.f;
		info[4*s + 2] = (GLfloat)slot.m_Near;
		info[4*s + 3] = (GLfloat)slot.m_Far;
		for(int row=0; row<3; row++)
			for(int col=0; col<3; col++)
				rot[9*s + col*3 + row] = (GLfloat)slot.m_Rot[row*3 + col];
	}
	if(m_lightShadowOf >= 0 && lights > 0)
		m_GLf->glUniform1fv(m_lightShadowOf, lights, of);
	if(m_lightShadowInfo >= 0)
		m_GLf->glUniform4fv(m_lightShadowInfo, maps.m_Count, info);
	if(m_lightShadowRot >= 0)
		m_GLf->glUniformMatrix3fv(m_lightShadowRot, maps.m_Count, GL_FALSE, rot);
	m_GLf->glUniform4f(m_lightShadowParams, (GLfloat)maps.m_Count, (GLfloat)(2*LIGHT_SHADOW_FACE_TAN/maps.m_Size),
			1.f/maps.m_Size, (GLfloat)LIGHT_SHADOW_FACE_TAN);
}

void AuGLSLProgram::SendLightShadowMapsLocal(const AuMatrix4x4& model)
{
	if(!m_Owner || !m_LightShadowLooked || m_lightShadowRotLocal < 0)
		return;
	const AuLightShadowMaps& maps = m_Owner->LightShadowMaps();
	if(maps.m_Count < 1)
		return;
	const double* g = model.GLMatrix();
	GLfloat rot[9*LIGHT_SHADOW_SLOTS];
	for(int s=0; s<maps.m_Count; s++)
	{
		const AuLightShadowSlot& slot = maps.m_Slot[s];
		for(int row=0; row<3; row++)
			for(int col=0; col<3; col++)
				rot[9*s + col*3 + row] = (GLfloat)(slot.m_Rot[row*3]*g[col*4] + slot.m_Rot[row*3 + 1]*g[col*4 + 1] +
						slot.m_Rot[row*3 + 2]*g[col*4 + 2]);
	}
	m_GLf->glUniformMatrix3fv(m_lightShadowRotLocal, maps.m_Count, GL_FALSE, rot);
}

void AuGLSLProgram::SendShadowBodies()
{
	if(!m_Owner || m_ShadowBodySerial == m_Owner->ShadowBodySerial())
		return;
	m_ShadowBodySerial = m_Owner->ShadowBodySerial();

	if(!m_ShadowBodiesLooked)
	{
		m_shadowBodyCount = m_GLf->glGetUniformLocation(m_Program, "shadowBodyCount");
		m_shadowBody = m_GLf->glGetUniformLocation(m_Program, "shadowBody");
		m_ShadowBodiesLooked = true;
	}
	if(m_shadowBodyCount < 0)
		return;

	int count = m_shadowBody < 0 ? 0 : m_Owner->ShadowBodyCount();
	m_GLf->glUniform1i(m_shadowBodyCount, count);
	if(count > 0)
		m_GLf->glUniform4fv(m_shadowBody, count, m_Owner->ShadowBodies());
}

void AuGLSLProgram::SetShadowBodiesLocal(const AuMatrix4x4& model)
{
	if(!m_Owner)
		return;
	SendSunShadowMapLocal(model);
	SendLightShadowMapsLocal(model);
	if(!m_ShadowBodiesLocalLooked)
	{
		m_shadowBodyLocalCount = m_GLf->glGetUniformLocation(m_Program, "shadowBodyLocalCount");
		m_shadowBodyLocal = m_GLf->glGetUniformLocation(m_Program, "shadowBodyLocal");
		m_ShadowBodiesLocalLooked = true;
	}
	if(m_shadowBodyLocalCount < 0 || m_shadowBodyLocal < 0)
		return;

	const float* eye = m_Owner->ShadowBodies();
	GLfloat local[4*MAX_SHADOW_BODIES];
	int count = 0;
	for(int b=0; b<m_Owner->ShadowBodyCount(); b++)
	{
		AuPoint center = model.UnProject(eye[4*b], eye[4*b+1], eye[4*b+2]);
		double radius = eye[4*b+3];
		if(center.Length() < radius*.5)
			continue;
		local[4*count] = (GLfloat)center.x;
		local[4*count+1] = (GLfloat)center.y;
		local[4*count+2] = (GLfloat)center.z;
		local[4*count+3] = (GLfloat)radius;
		count++;
	}
	if(count == 0 && m_ShadowBodiesLocalSent == 0)
		return;
	m_GLf->glUniform1i(m_shadowBodyLocalCount, count);
	if(count > 0)
		m_GLf->glUniform4fv(m_shadowBodyLocal, count, local);
	m_ShadowBodiesLocalSent = count;
}

void AuGLSLProgram::DeleteProgram()
{
	if(m_Program && m_GLf)
		m_GLf->glDeleteProgram(m_Program);
	m_Program = 0;
}

bool AuGLSLProgram::IsLinked() const
{
	GLint linked = GL_FALSE;
	if(m_GLf && m_Program) m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
	return linked == GL_TRUE;
}

void AuGLSLProgram::DeleteGL()
{
	if(m_GLf && m_Program) m_GLf->glDeleteProgram(m_Program);
	m_Program = 0;
}

void AuGLSLProgram::Deselect()
{
	m_GLf->glUseProgram(0);
	OutputGLError("AuGLSLProgram::Deselect");
}

GLint AuGLSLProgram::GetAttribLoc(const QString& attrib) const
{
	GLint loc = m_GLf->glGetAttribLocation(m_Program, attrib.toLocal8Bit());
#if !defined(QT_NO_DEBUG)
	if(loc == -1)
		qWarning() << "error: AuGLSLProgram::GetAttribLoc No such attrib" << attrib;
#endif
	return loc;
}

GLint AuGLSLProgram::GetUniformLoc(const QString& uniform) const
{
	GLint loc = m_GLf->glGetUniformLocation(m_Program, uniform.toLocal8Bit());
#if !defined(QT_NO_DEBUG)
	if(loc == -1)
		qWarning() << "error: AuGLSLProgram::GetUniformLoc No such uniform" << uniform;
#endif
	return loc;
}

QString AuGLSLProgram::GetProgramInfoLog() const
{
	QString info;
	GLint infologLen = 0;
	m_GLf->glGetProgramiv(m_Program, GL_INFO_LOG_LENGTH, &infologLen);
	if(infologLen > 2)
	{
		GLchar* infoLog = new GLchar[infologLen];
		if(!infoLog)
		{
			qWarning() << "error: AuGLSLProgram::GetProgramInfoLog Unable to allocate info log buffer" << infologLen << "chars";
		}
		else
		{
			int charsWritten = 0;
			m_GLf->glGetProgramInfoLog(m_Program, infologLen, &charsWritten, infoLog);
			info = QString(infoLog);
			info.replace("\n", "<br>");
			delete [] infoLog;
		}
	}
	return info;
}

void AuGLSLProgram::DumpProgramInfoLog() const
{
	if(!s_DebugGLSL)
		return;

	GLint infologLen = 0;
	m_GLf->glGetProgramiv(m_Program, GL_INFO_LOG_LENGTH, &infologLen);
	if(infologLen > 2)
	{
		GLchar* infoLog = new GLchar[infologLen];
		if(!infoLog)
		{
			qWarning() << "error: AuGLSLProgram::DumpProgramInfoLog Unable to allocate info log buffer" << infologLen << "chars";
		}
		else
		{
			int charsWritten = 0;
			m_GLf->glGetProgramInfoLog(m_Program, infologLen, &charsWritten, infoLog);
			qDebug() << "Program Info Log, Length" << infologLen << '\n' << infoLog;
			delete [] infoLog;
		}
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLColor::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLColor::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Color.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Color.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "color");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Color"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLLine::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLLine::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Line.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Line.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Line"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLLineFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLLineFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "LineFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "LineFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("LineFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogParm = GetUniformLoc("fogParm");
	m_pmv = GetUniformLoc("pmv");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearStar::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearStar::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearStar.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearStar.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearStar"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_opacity = GetUniformLoc("opacity");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarStar::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarStar::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();
	if(!m_Program)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Creation Error"),
			QObject::tr("Unable to create a skybox shader program."));
		return;
	}

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarStar.v", opt.MaxLights());
	if(!vs.Id()) { DeleteGL(); return; }
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarStar.f", opt.MaxLights());
	if(!fs.Id())
	{
		m_GLf->glDetachShader(m_Program, vs.Id());
		m_GLf->glDeleteShader(vs.Id());
		DeleteGL();
		return;
	}
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarStar"));
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	if(!linked) { DeleteGL(); return; }

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_size = GetUniformLoc("size");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGalaxyStar::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGalaxyStar::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();
	if(!m_Program)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Creation Error"),
			QObject::tr("Unable to create a skybox shader program."));
		return;
	}

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GalaxyStar.v", opt.MaxLights());
	if(!vs.Id()) { DeleteGL(); return; }
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "GalaxyStar.f", opt.MaxLights());
	if(!fs.Id())
	{
		m_GLf->glDetachShader(m_Program, vs.Id());
		m_GLf->glDeleteShader(vs.Id());
		DeleteGL();
		return;
	}
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GalaxyStar"));
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	if(!linked) { DeleteGL(); return; }

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_intenDist = GetUniformLoc("intenDist");
	m_intenRanges = GetUniformLoc("intenRanges");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_size = GetUniformLoc("size");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGalaxyCloud::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGalaxyCloud::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();
	if(!m_Program)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Creation Error"),
			QObject::tr("Unable to create a skybox shader program."));
		return;
	}

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GalaxyCloud.v", opt.MaxLights());
	if(!vs.Id()) { DeleteGL(); return; }
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "GalaxyCloud.f", opt.MaxLights());
	if(!fs.Id())
	{
		m_GLf->glDetachShader(m_Program, vs.Id());
		m_GLf->glDeleteShader(vs.Id());
		DeleteGL();
		return;
	}
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GalaxyCloud"));
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	if(!linked) { DeleteGL(); return; }

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNebula::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNebula::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();
	if(!m_Program)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Creation Error"),
			QObject::tr("Unable to create a skybox shader program."));
		return;
	}

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Nebula.v", opt.MaxLights());
	if(!vs.Id()) { DeleteGL(); return; }
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Nebula.f", opt.MaxLights());
	if(!fs.Id())
	{
		m_GLf->glDetachShader(m_Program, vs.Id());
		m_GLf->glDeleteShader(vs.Id());
		DeleteGL();
		return;
	}
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 2, "color");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		ReportSkyBoxShaderError(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Nebula"));
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	if(!linked) { DeleteGL(); return; }

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSkyBox::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSkyBox::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "SkyBox.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "SkyBox.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("SkyBox"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
}

void AuGLSLSkyBox::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearGlobe.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearGlobeFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearGlobeFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearGlobeFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearGlobeFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearGlobeFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearRingworldFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearRingworldFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearRingworldFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearRingworldFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearRingworldFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearGlobeLava::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearGlobeLava::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearGlobeLava.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearGlobeLava.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearGlobeLava"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearGlobeLavaFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearGlobeLavaFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearGlobeLavaFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearGlobeLavaFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearGlobeLavaFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearRingworldGlow::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearRingworldGlow::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearRingworldGlow.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearRingworldGlow.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearRingworldGlow"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLNearRingworldGlowFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLNearRingworldGlowFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "NearRingworldGlowFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "NearRingworldGlowFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("NearRingworldGlowFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Globe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("Globe.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoordAlt");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Globe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	//m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	//m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGlobeFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGlobeFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GlobeFlora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("GlobeFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoordAltVeg");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GlobeFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldFlora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("RingworldFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoordAltVeg");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGlobeLit::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGlobeLit::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GlobeLit.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("GlobeLit.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAlt");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GlobeLit"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_clipCos = GetUniformLoc("clipCos");
	m_clipUp = GetUniformLoc("clipUp");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGlobeLitFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGlobeLitFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GlobeLitFlora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("GlobeLitFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAltVeg");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GlobeLitFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_clipCos = GetUniformLoc("clipCos");
	m_clipUp = GetUniformLoc("clipUp");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldLitFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldLitFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldLitFlora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("RingworldLitFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAltVeg");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldLitFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_clipCenter = GetUniformLoc("clipCenter");
	m_clipDist = GetUniformLoc("clipDist");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLTerrainLit::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLTerrainLit::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, QString(m_PavementCount == 18 ? "LegacyTerrainLit.v" : "TerrainLit.v"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString(m_PavementCount == 18 ? "LegacyTerrainLit.f" : "TerrainLit.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAltVeg");
	m_GLf->glBindAttribLocation(m_Program, 3, "paveCity");
	if(m_PavementCount == 18) m_GLf->glBindAttribLocation(m_Program, 4, "roadPaint");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("TerrainLit"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");

	for(int pave=0; pave<m_PavementCount; pave++)
		m_texPavement[pave] = GetUniformLoc(QString("texPavement[%1]").arg(pave));

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");
	m_cityAmbient = GetUniformLoc("light.cityAmbient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLTerrainLit::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldLookup);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldNoise);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSnow);
	texUnit++;

	for(int ter=0; ter<5; ter++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTerrain[ter]);
		texUnit++;
	}

	for(int pave=0; pave<m_PavementCount; pave++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE0 + PavementTextureUnit(8 + pave));
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldPavement[pave]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLTerrainLitFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLTerrainLitFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, QString(m_PavementCount == 18 ? "LegacyTerrainLitFlora.v" : "TerrainLitFlora.v"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString(m_PavementCount == 18 ? "LegacyTerrainLitFlora.f" : "TerrainLitFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAltVeg");
	m_GLf->glBindAttribLocation(m_Program, 3, "paveCity");
	if(m_PavementCount == 18) m_GLf->glBindAttribLocation(m_Program, 4, "roadPaint");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("TerrainLitFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int pave=0; pave<m_PavementCount; pave++)
		m_texPavement[pave] = GetUniformLoc(QString("texPavement[%1]").arg(pave));

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");
	m_cityAmbient = GetUniformLoc("light.cityAmbient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLTerrainLitFlora::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldLookup);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldNoise);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSnow);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldGrass);
	texUnit++;

	for(int ter=0; ter<5; ter++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTerrain[ter]);
		texUnit++;
	}

	for(int pave=0; pave<m_PavementCount; pave++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE0 + PavementTextureUnit(9 + pave));
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldPavement[pave]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldTerrainLitFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldTerrainLitFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, QString(m_PavementCount == 18 ? "LegacyRingworldTerrainLitFlora.v" : "RingworldTerrainLitFlora.v"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString(m_PavementCount == 18 ? "LegacyRingworldTerrainLitFlora.f" : "RingworldTerrainLitFlora.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAltVeg");
	m_GLf->glBindAttribLocation(m_Program, 3, "paveCity");
	if(m_PavementCount == 18) m_GLf->glBindAttribLocation(m_Program, 4, "roadPaint");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldTerrainLitFlora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_altNoiseFactor = GetUniformLoc("altNoiseFactor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texLookup = GetUniformLoc("texLookup");
	m_texNoise = GetUniformLoc("texNoise");
	m_texSnow = GetUniformLoc("texSnow");
	m_texGrass = GetUniformLoc("texGrass");

	for(int pave=0; pave<m_PavementCount; pave++)
		m_texPavement[pave] = GetUniformLoc(QString("texPavement[%1]").arg(pave));

	for(int ter=0; ter<5; ter++)
		m_texTerrain[ter] = GetUniformLoc(QString("texTerrain[%1]").arg(ter));

	m_ambient = GetUniformLoc("light.ambient");
	m_cityAmbient = GetUniformLoc("light.cityAmbient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLRingworldTerrainLitFlora::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldLookup);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldNoise);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSnow);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldGrass);
	texUnit++;

	for(int ter=0; ter<5; ter++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTerrain[ter]);
		texUnit++;
	}

	for(int pave=0; pave<m_PavementCount; pave++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE0 + PavementTextureUnit(9 + pave));
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldPavement[pave]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWater::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWater::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Water.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Water.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 2, "tangent");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Water"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_clipCos = GetUniformLoc("clipCos");
	m_clipUp = GetUniformLoc("clipUp");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texBump = GetUniformLoc("texBump");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWater::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 3, "tangent");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_clipCenter = GetUniformLoc("clipCenter");
	m_clipDist = GetUniformLoc("clipDist");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texBump = GetUniformLoc("texBump");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterRingworld::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterNoBump::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterNoBump::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterNoBump.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterNoBump.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterNoBump"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_clipCos = GetUniformLoc("clipCos");
	m_clipUp = GetUniformLoc("clipUp");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterNoBump::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterRingworldNoBump::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterRingworldNoBump::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterRingworldNoBump.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterRingworldNoBump.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterRingworldNoBump"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_clipCenter = GetUniformLoc("clipCenter");
	m_clipDist = GetUniformLoc("clipDist");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterRingworldNoBump::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterNoHole::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterNoHole::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterNoHole.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterNoHole.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 2, "tangent");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterNoHole"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texBump = GetUniformLoc("texBump");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterNoHole::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterRingworldNoHole::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterRingworldNoHole::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterRingworldNoHole.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterRingworldNoHole.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 3, "tangent");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterRingworldNoHole"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texBump = GetUniformLoc("texBump");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterRingworldNoHole::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterNoBumpNoHole::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterNoBumpNoHole::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterNoBumpNoHole.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterNoBumpNoHole.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterNoBumpNoHole"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterNoBumpNoHole::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLWaterRingworldNoBumpNoHole::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWaterRingworldNoBumpNoHole::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WaterRingworldNoBumpNoHole.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WaterRingworldNoBumpNoHole.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WaterRingworldNoBumpNoHole"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_opacity = GetUniformLoc("opacity");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLWaterRingworldNoBumpNoHole::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLLava::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLLava::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Lava.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Lava.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");
	m_GLf->glBindAttribLocation(m_Program, 2, "tangent");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Lava"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texBump = GetUniformLoc("texBump");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLLava::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAtmosphere::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	for(const QString& name : {QStringLiteral("Atmosphere.v.glsl"), QStringLiteral("Atmosphere.f.glsl")})
	{
		QFile source(QStringLiteral(":/shaders/") + name);
		if(source.open(QIODevice::ReadOnly)) s_GLSLProgramSrc.insert(name, qCompress(source.readAll()));
	}

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAtmosphere::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Atmosphere.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Atmosphere.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Atmosphere"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmAlpha = GetUniformLoc("atmAlpha");
	m_atmColor = GetUniformLoc("atmColor");
	m_atmRadius = GetUniformLoc("atmRadius");
	m_fogVeil = GetUniformLoc("fogVeil");
	m_pmv = GetUniformLoc("pmv");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAurora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLAurora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Aurora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Aurora.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Aurora"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_atmRadius = GetUniformLoc("atmRadius");
	m_auroraColor = GetUniformLoc("auroraColor");
	m_auroraTime = GetUniformLoc("auroraTime");
	m_pmv = GetUniformLoc("pmv");
	m_sunDir = GetUniformLoc("sunDir");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAtmosphereRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAtmosphereRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AtmosphereRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AtmosphereRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AtmosphereRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmAlpha = GetUniformLoc("atmAlpha");
	m_atmAltMSL = GetUniformLoc("atmAltMSL");
	m_atmColor = GetUniformLoc("atmColor");
	m_fogEye = GetUniformLoc("fogEye");
	m_fogVeil = GetUniformLoc("fogVeil");
	m_pmv = GetUniformLoc("pmv");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLCloud::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLCloud::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Cloud.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Cloud.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Cloud"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_cloudColor = GetUniformLoc("cloudColor");
	m_cloudLayerRadius = GetUniformLoc("cloudLayerRadius");
	m_cloudLiftMax = GetUniformLoc("cloudLiftMax");
	m_cloudSunset = GetUniformLoc("cloudSunset");
	m_maxWx = GetUniformLoc("maxWx");
	m_minWx = GetUniformLoc("minWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texWx = GetUniformLoc("texWx");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunSunsetColor[sun] = GetUniformLoc(QString("light.sun%1.sunsetColor").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLCloudRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLCloudRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "CloudRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "CloudRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("CloudRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_cloudColor = GetUniformLoc("cloudColor");
	m_cloudLayerRadius = GetUniformLoc("cloudLayerRadius");
	m_cloudLiftMax = GetUniformLoc("cloudLiftMax");
	//m_cloudSunset = GetUniformLoc("cloudSunset");
	m_maxWx = GetUniformLoc("maxWx");
	m_minWx = GetUniformLoc("minWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texWx = GetUniformLoc("texWx");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarGlobe.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_atmosphereRadius = GetUniformLoc("atmosphereRadius");
	m_lowMaxWx = GetUniformLoc("lowMaxWx");
	m_lowMinWx = GetUniformLoc("lowMinWx");
	m_lowTexWx = GetUniformLoc("lowTexWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarGlobeLit::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarGlobeLit::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarGlobeLit.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarGlobeLit.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarGlobeLit"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_atmosphereRadius = GetUniformLoc("atmosphereRadius");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarGlobeLitClouds::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarGlobeLitClouds::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarGlobeLit.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarGlobeLitClouds.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarGlobeLitClouds"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_atmosphereRadius = GetUniformLoc("atmosphereRadius");
	m_lowMaxWx = GetUniformLoc("lowMaxWx");
	m_lowMinWx = GetUniformLoc("lowMinWx");
	m_lowTexWx = GetUniformLoc("lowTexWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarGlobeLitLava::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarGlobeLitLava::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarGlobeLitLava.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarGlobeLitLava.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarGlobeLitLava"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_atmosphereRadius = GetUniformLoc("atmosphereRadius");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarGlobeLitLavaClouds::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarGlobeLitLavaClouds::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarGlobeLitLava.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarGlobeLitLavaClouds.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarGlobeLitLavaClouds"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_atmosphereRadius = GetUniformLoc("atmosphereRadius");
	m_lowMaxWx = GetUniformLoc("lowMaxWx");
	m_lowMinWx = GetUniformLoc("lowMinWx");
	m_lowTexWx = GetUniformLoc("lowTexWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarRingworldLit::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarRingworldLit::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarRingworldLit.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarRingworldLit.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarRingworldLit"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFarRingworldLitClouds::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFarRingworldLitClouds::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FarRingworldLit.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FarRingworldLitClouds.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FarRingworldLitClouds"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmosphereColor = GetUniformLoc("atmosphereColor");
	m_lowMaxWx = GetUniformLoc("lowMaxWx");
	m_lowMinWx = GetUniformLoc("lowMinWx");
	m_lowTexWx = GetUniformLoc("lowTexWx");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_texPlanet = GetUniformLoc("texPlanet");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLPlantProgram::InitPlantInstances()
{
	m_InstanceBase = GetUniformLoc("instanceBase");
	m_Forces = GetUniformLoc("vForces[0]");
	m_GLf->glUniform1i(GetUniformLoc("tex"), 0);
	m_GLf->glUniform1i(GetUniformLoc("instances"), AuGLSL::InstanceUnit);
	SetInstanceBase(-1);
}

void AuGLSLPlantProgram::SetForceVectors(const AuPoint* forces) const
{
	GLfloat values[30];
	for(int i=0; i<10; ++i)
	{
		values[i*3] = forces[i].x;
		values[i*3+1] = forces[i].y;
		values[i*3+2] = forces[i].z;
	}
	m_GLf->glUniform3fv(m_Forces, 10, values);
}

void AuGLSL::UploadPlantInstances(const AuGLPlantInstance* data, int count)
{
	Q_ASSERT(count > 0 && count <= m_MaxPlantInstances);
	UploadInstanceData(data, GLsizeiptr(count) * sizeof(*data));
}

void AuGLSL::UploadInstanceData(const void* data, GLsizeiptr bytes)
{
	const bool create = !m_InstanceBuffer;
	if(create)
	{
		m_GLf->glGenBuffers(1, &m_InstanceBuffer);
		m_GLf->glGenTextures(1, &m_InstanceTexture);
	}
	m_GLf->glBindBuffer(GL_TEXTURE_BUFFER, m_InstanceBuffer);
	m_GLf->glBufferData(GL_TEXTURE_BUFFER, bytes, data, GL_STREAM_DRAW);
	m_GLf->glBindBuffer(GL_TEXTURE_BUFFER, 0);
	m_GLf->glActiveTexture(GL_TEXTURE0 + InstanceUnit);
	m_GLf->glBindTexture(GL_TEXTURE_BUFFER, m_InstanceTexture);
	if(create)
		m_GLf->glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, m_InstanceBuffer);
	m_GLf->glActiveTexture(GL_TEXTURE0);
}

void AuGLSLFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Flora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Flora.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordMovement");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Flora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_plantM = GetUniformLoc("plantM");
	m_vForce = GetUniformLoc("vForce");
	InitPlantInstances();

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLFlora::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFloraRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFloraRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FloraRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "FloraRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordMovement");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FloraRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_plantM = GetUniformLoc("plantM");
	m_vForce = GetUniformLoc("vForce");
	InitPlantInstances();

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLFloraRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAquaticFlora::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAquaticFlora::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AquaticFlora.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AquaticFlora.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordMovement");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Flora"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_plantM = GetUniformLoc("plantM");
	m_vForce = GetUniformLoc("vForce");
	InitPlantInstances();

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAquaticFlora::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAquaticFloraRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAquaticFloraRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AquaticFloraRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AquaticFloraRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordMovement");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FloraRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_plantM = GetUniformLoc("plantM");
	m_vForce = GetUniformLoc("vForce");
	InitPlantInstances();

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAquaticFloraRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRockProgram::InitRockInstances()
{
	m_InstanceBase = GetUniformLoc("instanceBase");
	m_GLf->glUniform1i(GetUniformLoc("instances"), AuGLSL::InstanceUnit);
	SetInstanceBase(-1);
}

void AuGLSLRock::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRock::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Rock.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Rock.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Rock"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_rockM = GetUniformLoc("rockM");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
	InitRockInstances();
}

void AuGLSLRock::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRockRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRockRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RockRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RockRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RockRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_rockM = GetUniformLoc("rockM");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
	InitRockInstances();
}

void AuGLSLRockRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSpriteActualSize::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSpriteActualSize::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "SpriteActualSize.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "SpriteActualSize.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("SpriteActualSize"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSpriteSize::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSpriteSize::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "SpriteSize.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "SpriteSize.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("SpriteSize"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
	m_size = GetUniformLoc("size");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSpriteSizeColor::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSpriteSizeColor::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "SpriteSizeColor.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "SpriteSizeColor.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "color");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("SpriteSizeColor"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLFlag::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLFlag::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Flag.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Flag.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordWave");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Flag"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texFlag = GetUniformLoc("texFlag");
	m_wind = GetUniformLoc("wind");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLFlag::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldFlag::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldFlag::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldFlag.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RingworldFlag.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordWave");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldFlag"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texFlag = GetUniformLoc("texFlag");
	m_wind = GetUniformLoc("wind");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLRingworldFlag::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLShadowSquare::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLShadowSquare::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ShadowSquare.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ShadowSquare.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ShadowSquare"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldHull::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldHull::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldHull.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RingworldHull.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldHull"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldHullFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldHullFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldHullFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RingworldHullFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldHullFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_fogEye = GetUniformLoc("fogEye");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldStatue::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldStatue::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldStatue.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RingworldStatue.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldStatue"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRingworldTerrainStatue::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRingworldTerrainStatue::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RingworldTerrainStatue.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RingworldTerrainStatue.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RingworldTerrainStatue"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRain::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRain::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Rain.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Rain.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Rain"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_pmv = GetUniformLoc("pmv");

	m_ambient = GetUniformLoc("light.ambient");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLRainRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLRainRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "RainRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "RainRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("RainRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_pmv = GetUniformLoc("pmv");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

// The texture buffer holds one RGBA32F texel per visible snowflake.
static_assert(sizeof(QVector4D) == 4 * sizeof(GLfloat), "Weather position layout");

void AuGLSL::DrawSnowflakes(const QVector<QVector4D>& positions)
{
	if(positions.isEmpty()) return;
	if(!m_SnowflakeVAO.VAO())
	{
		static const GLfloat corners[] = { -.5f,-.5f, -.5f,.5f, .5f,.5f, .5f,.5f, .5f,-.5f, -.5f,-.5f };
		static const GLfloat uv[] = { 0,0, 0,1, 1,1, 1,1, 1,0, 0,0 };
		m_SnowflakeVAO.CreateGL(*m_GLf, 6, 2);
		m_SnowflakeVAO.SelectGL();
		m_GLf->glBindBuffer(GL_ARRAY_BUFFER, m_SnowflakeVAO.Buffer(0));
		m_GLf->glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
		m_GLf->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
		m_GLf->glBindBuffer(GL_ARRAY_BUFFER, m_SnowflakeVAO.Buffer(1));
		m_GLf->glBufferData(GL_ARRAY_BUFFER, sizeof(uv), uv, GL_STATIC_DRAW);
		m_GLf->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, 0);
		m_GLf->glBindBuffer(GL_ARRAY_BUFFER, 0);
	}
	else m_SnowflakeVAO.SelectGL();

	// Weather is capped at 25,000 particles, within GL 3.2's 65,536 texel minimum.
	UploadInstanceData(positions.constData(), GLsizeiptr(positions.size()) * sizeof(QVector4D));
	m_SnowflakeVAO.DrawGLInstanced(positions.size());
	m_SnowflakeVAO.DeselectGL();
}

void AuGLSL::DrawRainStreaks(const QVector<QVector4D>& endpoints)
{
	if(endpoints.isEmpty()) return;
	const bool create = !m_RainVAO.VAO();
	if(create) m_RainVAO.CreateGL(*m_GLf, endpoints.size(), 1);
	m_RainVAO.SelectGL();
	m_GLf->glBindBuffer(GL_ARRAY_BUFFER, m_RainVAO.Buffer(0));
	if(create) m_GLf->glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);
	m_GLf->glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(endpoints.size()) * sizeof(QVector4D), endpoints.constData(), GL_STREAM_DRAW);
	m_GLf->glBindBuffer(GL_ARRAY_BUFFER, 0);
	m_RainVAO.SetVertexCount(endpoints.size());
	m_RainVAO.DrawGL(GL_LINES);
	m_RainVAO.DeselectGL();
}

void AuGLSLSnow::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSnow::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Snow.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Snow.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Snow"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_GLf->glUniform1i(GetUniformLoc("flakePositions"), AuGLSL::InstanceUnit);
	m_p = GetUniformLoc("p");
	m_size = GetUniformLoc("size");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLSnow::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSnowRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSnowRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "SnowRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "SnowRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("SnowRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_GLf->glUniform1i(GetUniformLoc("flakePositions"), AuGLSL::InstanceUnit);
	m_p = GetUniformLoc("p");
	m_size = GetUniformLoc("size");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLSnowRingworld::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBlackHole::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBlackHole::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BlackHole.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "BlackHole.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BlackHole"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_rotSky = GetUniformLoc("rotSky");
	m_tex = GetUniformLoc("tex");
	m_texSky = GetUniformLoc("texSky");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBlackHoleSphere::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBlackHoleSphere::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BlackHoleSphere.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "BlackHoleSphere.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BlackHoleSphere"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLPhotonSphere::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLPhotonSphere::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "PhotonSphere.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "PhotonSphere.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("PhotonSphere"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModelTexColor::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelTexColor::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ModelTexColor.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ModelTexColor.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelTexColor"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glow = GetUniformLoc("glow");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texPaletteHigh = GetUniformLoc("texPaletteHigh");
	m_texPaletteLow = GetUniformLoc("texPaletteLow");
	m_directTexture = GetUniformLoc("directTexture");
	m_directTextureGlobe = GetUniformLoc("directTextureGlobe");
	m_directBuildingWindow = GetUniformLoc("directBuildingWindow");
	m_distantBuildingLight = GetUniformLoc("distantBuildingLight");
	m_distantBuildingWindows = GetUniformLoc("distantBuildingWindows");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModelTexColor::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	SetFog(0, 0, 0, 0);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModelTexFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelTexFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ModelTexFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ModelTexFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelTexFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModelTexFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModelTexFogGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelTexFogGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ModelTexFogGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ModelTexFogGlobe.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelTexFogGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModelTexFogGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModelTexFogRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelTexFogRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ModelTexFogRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ModelTexFogRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelTexFogRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModelTexFogRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModelTex::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelTex::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ModelTex.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ModelTex.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelTex"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModelTex::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLModel::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLModel::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Model.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Model.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normalShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Model"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_glow = GetUniformLoc("glow");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLModel::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLTexture::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLTexture::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Texture.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Texture.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Texture"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
}

void AuGLSLTexture::Select()
{
	AuGLSLProgram::Select();

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLTexBar::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLTexBar::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "TexBar.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "TexBar.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("TexBar"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_colorLeft = GetUniformLoc("colorLeft");
	m_colorRight = GetUniformLoc("colorRight");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");
	m_threshold = GetUniformLoc("threshold");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLTexOffset::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLTexOffset::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "TexOffset.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "TexOffset.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("TexOffset"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_discardAlpha = GetUniformLoc("discardAlpha");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
void AuGLSLWarpTunnel::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLWarpTunnel::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "WarpTunnel.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "WarpTunnel.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("WarpTunnel"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
	m_rotationAngle = GetUniformLoc("rotationAngle");
	m_texSky = GetUniformLoc("texSky");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLShield::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLShield::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Shield.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Shield.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Shield"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_btr = GetUniformLoc("btr");
	m_btrScram = GetUniformLoc("btrScram");
	m_color = GetUniformLoc("color");
	m_fbl = GetUniformLoc("fbl");
	m_fblScram = GetUniformLoc("fblScram");
	m_pmv = GetUniformLoc("pmv");
	m_scale = GetUniformLoc("scale");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");
	m_texScram = GetUniformLoc("texScram");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLShieldHits::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLShieldHits::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ShieldHits.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "ShieldHits.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ShieldHits"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_btr = GetUniformLoc("btr");
	m_btrScram = GetUniformLoc("btrScram");
	m_color = GetUniformLoc("color");
	m_fbl = GetUniformLoc("fbl");
	m_fblScram = GetUniformLoc("fblScram");
	for(int h=0; h<MAX_SHIELD_HIT_EFFECTS; h++)
	{
		m_hitDur[h] = GetUniformLoc(QString("hitDur[%1]").arg(h));
		m_hitPos[h] = GetUniformLoc(QString("hitPos[%1]").arg(h));
	}
	m_pmv = GetUniformLoc("pmv");
	m_scale = GetUniformLoc("scale");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");
	m_texScram = GetUniformLoc("texScram");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGasGiant::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGasGiant::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GasGiant.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "GasGiant.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GasGiant"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmColor = GetUniformLoc("atmColor");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLGasGiantLayer::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLGasGiantLayer::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GasGiantLayer.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "GasGiantLayer.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "normal");
	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GasGiantLayer"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_atmColor = GetUniformLoc("atmColor");
	m_atmRadius = GetUniformLoc("atmRadius");
	m_offWx = GetUniformLoc("offWx");
	m_pmv = GetUniformLoc("pmv");
	m_tex = GetUniformLoc("tex");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLSplat::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSplat::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Splat.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Splat.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Splat"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_color = GetUniformLoc("color");
	m_pmv = GetUniformLoc("pmv");
	m_splatScale = GetUniformLoc("splatScale");
	m_tex = GetUniformLoc("tex");
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimal::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimal::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Animal.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("Animal.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Animal"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimal::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Fog
	float fogR, fogG, fogB, fogDensity;
	re.CurrentFog(fogR, fogG, fogB, fogDensity);
	SetFog(fogDensity, fogR, fogG, fogB);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalGlobe.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalGlobeFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalGlobeFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalGlobeFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalGlobeFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalGlobeFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalGlobeFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Fog
	float fogR, fogG, fogB, fogDensity;
	re.CurrentFog(fogR, fogG, fogB, fogDensity);
	SetFog(fogDensity, fogR, fogG, fogB);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalRingworld.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalRingworldFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalRingworldFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalRingworldFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalRingworldFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordTopBottomIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDetailBlendIn");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalRingworldFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_bottomSkinColor = GetUniformLoc("bottomSkinColor");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texSkinTop = GetUniformLoc("texSkinTop");
	m_texSkinBottom = GetUniformLoc("texSkinBottom");
	m_texSkinDetail = GetUniformLoc("texSkinDetail");
	m_topSkinColor = GetUniformLoc("topSkinColor");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalRingworldFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Fog
	float fogR, fogG, fogB, fogDensity;
	re.CurrentFog(fogR, fogG, fogB, fogDensity);
	SetFog(fogDensity, fogR, fogG, fogB);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinBottom);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinDetail);
	texUnit++;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldSkinTop);
	texUnit++;
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothing::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothing::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothing.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothing.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothing"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothing::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothingFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothingFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothingFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothingFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothingFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothingFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothingGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothingGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothingGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothingGlobe.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothingGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothingGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothingGlobeFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothingGlobeFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothingGlobeFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothingGlobeFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothingGlobeFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothingGlobeFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothingRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothingRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothingRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothingRingworld.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothingRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothingRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalClothingRingworldFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalClothingRingworldFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalClothingRingworldFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("AnimalClothingRingworldFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordClothing");
	m_GLf->glBindAttribLocation(m_Program, 5, "texCoordDecalBlendIn");
	m_GLf->glBindAttribLocation(m_Program, 6, "dyeColorAlpha");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalClothingRingworldFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothingDecal = GetUniformLoc("texClothingDecal");
	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_clothColor[c] = GetUniformLoc(QString("clothColor[%1]").arg(c));
		m_texClothing[c] = GetUniformLoc(QString("texClothing[%1]").arg(c));
	}

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalClothingRingworldFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	GLuint texUnit = GL_TEXTURE0;

	m_GLf->glActiveTexture(texUnit);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothingDecal);
	texUnit++;

	for(int c=0; c<MAX_CLOTHING_TEXTURES; c++)
	{
		m_GLf->glActiveTexture(texUnit);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldClothing[c]);
		texUnit++;
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHair::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHair::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHair.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHair.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHair"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHair::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHairFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHairFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHairFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHairFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHairFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHairFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHairGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHairGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHairGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHairGlobe.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHairGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHairGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHairGlobeFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHairGlobeFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHairGlobeFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHairGlobeFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHairGlobeFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHairGlobeFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHairRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHairRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHairRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHairRingworld.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHairRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHairRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLAnimalHairRingworldFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalHairRingworldFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalHairRingworldFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "AnimalHairRingworldFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");
	m_GLf->glBindAttribLocation(m_Program, 4, "texCoordIn");
	m_GLf->glBindAttribLocation(m_Program, 5, "hairColor");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalHairRingworldFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texHair = GetUniformLoc("texHair");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLAnimalHairRingworldFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Ambient light
	float r,g,b,a;
	re.CurrentAmbientLight(r, g, b, a);
	SetAmbientLight(r, g, b);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldHair);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBody::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBody::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Body.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "Body.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Body"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBody::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBodyFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "BodyFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBodyFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBodyGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, AuGLSLShader::PerPixelLighting() ? "BodyGlobe.f" : "Body.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBodyGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBodyFogGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyFogGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyFogGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, AuGLSLShader::PerPixelLighting() ? "BodyFogGlobe.f" : "BodyFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyFogGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBodyFogGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBodyRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, AuGLSLShader::PerPixelLighting() ? "BodyRingworld.f" : "Body.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBodyRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLBodyFogRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyFogRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyFogRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, AuGLSLShader::PerPixelLighting() ? "BodyFogRingworld.f" : "BodyFog.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "normal");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShineTopface");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyFogRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowAlpha = GetUniformLoc("glowAlpha");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texClothes = GetUniformLoc("texClothes");
	m_texClothesOffsetWear = GetUniformLoc("texClothesOffsetWear");
	m_texSkin = GetUniformLoc("texSkin");
	m_texSkinOffset = GetUniformLoc("texSkinOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLBodyFogRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLProgram::Select();
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec.x, sun.m_XVec.y, sun.m_XVec.z, sun.m_YVec.x, sun.m_YVec.y, sun.m_YVec.z);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	m_GLf->glActiveTexture(GL_TEXTURE1);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture1);

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|










}

void AuGLSLAnimalDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLAnimalDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "AnimalDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScDepth.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 2, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneWeight");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("AnimalDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	for(int bm=0; bm<MAX_ANIMAL_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
}

void AuGLSLBodyDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLBodyDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "BodyDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScDepth.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 3, "boneIndex");
	m_GLf->glBindAttribLocation(m_Program, 4, "boneWeight");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("BodyDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	for(int bm=0; bm<MAX_BONES; bm++)
		m_bM[bm] = GetUniformLoc(QString("bM[%1]").arg(bm));
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
}

void AuGLSLModelDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLModelDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, m_Textured ? "ModelDepthAlpha.v" : "ModelDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, m_Textured ? "ModelDepthAlpha.f" : "ScDepth.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 1, "position");
	if(m_Textured) m_GLf->glBindAttribLocation(m_Program, 2, "texCoordShine");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ModelDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	if(m_Textured)
	{
		m_tex = GetUniformLoc("tex");
		m_alphaCutoff = GetUniformLoc("alphaCutoff");
		m_GLf->glUniform1i(m_tex, 0);
	}
}

void AuGLSLGlobeDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLGlobeDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "GlobeDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("GlobeDepth.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "position");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("GlobeDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_clipCos = GetUniformLoc("clipCos");
	m_clipUp = GetUniformLoc("clipUp");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
}

void AuGLSLScDepthAlpha::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLScDepthAlpha::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScDepthAlpha.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScDepthAlpha.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScDepthAlpha"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_mvA = GetUniformLoc("mv");
	m_pA = GetUniformLoc("p");
	m_discardAlpha = GetUniformLoc("discardAlpha");
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
		m_GLf->glUniform1i(m_texSurface[t], 1 + t);
	}
}

void AuGLSLFloraDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLFloraDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "FloraDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("FloraDepth.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordMovement");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("FloraDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_plantM = GetUniformLoc("plantM");
	m_vForce = GetUniformLoc("vForce");
	InitPlantInstances();
}

void AuGLSLScDepth::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	if(s_DebugGLSL)
		qDebug() << "AuGLSLScDepth::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScDepth.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScDepth.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");

	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScDepth"));
		mb.exec();
	}

	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	m_GLf->glUseProgram(m_Program);

	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
}

void AuGLSLSc::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLSc::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "Sc.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("Sc.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("Sc"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLSc::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLScFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLScFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScGlobe::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLScGlobe::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScGlobe.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScGlobe.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScGlobe"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLScGlobe::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScGlobeFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLScGlobeFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScGlobeFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScGlobeFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScGlobeFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");
	m_globeP = GetUniformLoc("light.globeP");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLScGlobeFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScRingworld::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLScRingworld::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScRingworld.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScRingworld.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScRingworld"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLScRingworld::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec, sun.m_YVec);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLScRingworldFog::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLScBase::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLScRingworldFog::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "ScRingworldFog.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, QString("ScRingworldFog.f"), opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "positionShine");
	m_GLf->glBindAttribLocation(m_Program, 1, "normalReflect");
	m_GLf->glBindAttribLocation(m_Program, 2, "texCoordIndex");
	m_GLf->glBindAttribLocation(m_Program, 3, "texEffectAppl");
	m_GLf->glBindAttribLocation(m_Program, 4, "paint");
	m_GLf->glBindAttribLocation(m_Program, 5, "glow");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("ScRingworldFog"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_effectApply = GetUniformLoc("effectApply");
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_glowDiscard = GetUniformLoc("glowDiscard");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_texEffect = GetUniformLoc("texEffect");
	for(int t=0; t<SCTEXI_Count; t++)
		m_texSurface[t] = GetUniformLoc(QString("texSurface[%1]").arg(t));
	m_vertAlpha = GetUniformLoc("vertAlpha");

	m_ambient = GetUniformLoc("light.ambient");
	m_ambientUp = GetUniformLoc("light.ambientUp");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
		m_sunShadowAngle[sun] = GetUniformLoc(QString("light.sun%1.shadowAngle").arg(sun));
		m_sunShadowCount[sun] = GetUniformLoc(QString("light.sun%1.shadowCount").arg(sun));
		m_sunShadowXVec[sun] = GetUniformLoc(QString("light.sun%1.shadowXVec").arg(sun));
		m_sunShadowYVec[sun] = GetUniformLoc(QString("light.sun%1.shadowYVec").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLScRingworldFog::Select(const AuMatrix4x4& projection, const AuGLEffects& re)
{
	AuGLSLScBase::Select(projection, re);
	SetProjection(projection);
	if(!m_SunsValid)
	{
		// Suns 
		for(int sunIndex=0; sunIndex<MAX_SUNS; sunIndex++)
		{
			const AuGLSun& sun = re.Sun(sunIndex);
			SetSun(sunIndex, sun.m_Enabled, sun.m_Attenuation, sun.m_ColorR, sun.m_ColorG, sun.m_ColorB,
					sun.m_LocX, sun.m_LocY, sun.m_LocZ, sun.m_DiskRadius, 0, sun.m_ShadowCount,
					sun.m_XVec, sun.m_YVec);
		}
		m_SunsValid = true;
	}

	if(!m_LightsValid)
	{
		// Point lights
		for(unsigned int lightIndex=0; lightIndex<re.MaxLights(); lightIndex++)
		{
			const AuGLLight& light = re.Light(lightIndex);
			SetLight(lightIndex, light.m_bEnabled, light.m_kL, light.m_kQ, light.m_ColorR, light.m_ColorG, light.m_ColorB,
					light.m_Position.x, light.m_Position.y, light.m_Position.z, light.m_cosOuter, light.m_cosInner,
					light.m_Direction.x, light.m_Direction.y, light.m_Direction.z);
		}
		m_LightsValid = true;
	}

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
	for(int t=0; t<SCTEXI_Count; t++)
	{
		m_GLf->glActiveTexture(GL_TEXTURE1 + t);
		m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture[t]);
	}
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

void AuGLSLLavaNoBump::Build(AuOpenGLFunctions& GLf, const AuGLSLProgramOpt& opt)
{
	AuGLSLProgram::Build(GLf, opt);

	// Create a shader program.
	if(s_DebugGLSL)
		qDebug() << "AuGLSLLavaNoBump::Build";
	Q_ASSERT(!m_Program);
	m_Program = m_GLf->glCreateProgram();

	// Load and compile source code for individual shaders that comprise the shader program.
	AuGLSLShader vs(*m_GLf, GL_VERTEX_SHADER, "LavaNoBump.v", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, vs.Id());

	AuGLSLShader fs(*m_GLf, GL_FRAGMENT_SHADER, "LavaNoBump.f", opt.MaxLights());
	m_GLf->glAttachShader(m_Program, fs.Id());

	// Bind user defined 'in' variables to vertex attribute indices.
	m_GLf->glBindAttribLocation(m_Program, 0, "position");
	m_GLf->glBindAttribLocation(m_Program, 1, "texCoord");

	// Bind user defined 'out' variable to data buffer.
	m_GLf->glBindFragDataLocation(m_Program, 0, "fragColor");

	// Link the shader program.
	m_GLf->glLinkProgram(m_Program);
	GLint linked;
	m_GLf->glGetProgramiv(m_Program, GL_LINK_STATUS, &linked);
#if !defined(QT_NO_DEBUG)
	DumpProgramInfoLog();
#endif
	if(!linked)
	{
		AuGLSLErr mb(QObject::tr("Shader Linking Error"),
				QObject::tr("<html>Failed to link <b>%2</b> shader.<br>"
					"This is a critical error. "
					"The program must abort.<br><br>%1</html>")
				.arg(GetProgramInfoLog())
				.arg("LavaNoBump"));
		mb.exec();
		//exit(-1);
	}

	// Clean up.
	m_GLf->glDetachShader(m_Program, vs.Id());
	m_GLf->glDeleteShader(vs.Id());

	m_GLf->glDetachShader(m_Program, fs.Id());
	m_GLf->glDeleteShader(fs.Id());

	// Install program object as part of current GL state so we can query locations of uniform variables.
	m_GLf->glUseProgram(m_Program);

	// Locate uniform variables. Their locations will not change unless/until the program is relinked.
	m_fogColor = GetUniformLoc("fogColor");
	m_fogDensity = GetUniformLoc("fogDensity");
	m_mv = GetUniformLoc("mv");
	m_p = GetUniformLoc("p");
	m_tex = GetUniformLoc("tex");
	m_texOffset = GetUniformLoc("texOffset");

	m_ambient = GetUniformLoc("light.ambient");
	m_eyeLocation = GetUniformLoc("light.eyeLocation");

	for(int sun=0; sun<MAX_SUNS; sun++)
	{
		m_sunEnabled[sun] = GetUniformLoc(QString("light.sun%1.enabled").arg(sun));
		m_sunAttenuation[sun] = GetUniformLoc(QString("light.sun%1.attenuation").arg(sun));
		m_sunColor[sun] = GetUniformLoc(QString("light.sun%1.color").arg(sun));
		m_sunPosition[sun] = GetUniformLoc(QString("light.sun%1.position").arg(sun));
		m_sunRadius[sun] = GetUniformLoc(QString("light.sun%1.radius").arg(sun));
	}

	for(unsigned int light=0; light<opt.MaxLights(); light++)
	{
		m_lightEnabled[light] = GetUniformLoc(QString("light.light[%1].enabled").arg(light));
		m_lightKL[light] = GetUniformLoc(QString("light.light[%1].kL").arg(light));
		m_lightKQ[light] = GetUniformLoc(QString("light.light[%1].kQ").arg(light));
		m_lightColor[light] = GetUniformLoc(QString("light.light[%1].color").arg(light));
		m_lightPosition[light] = GetUniformLoc(QString("light.light[%1].position").arg(light));
		m_lightCosOuterCone[light] = GetUniformLoc(QString("light.light[%1].cosOuterCone").arg(light));
		m_lightCosInnerCone[light] = GetUniformLoc(QString("light.light[%1].cosInnerCone").arg(light));
		m_lightDirection[light] = GetUniformLoc(QString("light.light[%1].direction").arg(light));
	}
}

void AuGLSLLavaNoBump::Select(const AuMatrix4x4& projection)
{
	AuGLSLProgram::Select();
	SetProjection(projection);

	// Remember previous texture bindings.
	m_GLf->glActiveTexture(GL_TEXTURE0);
	m_GLf->glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_OldTexture0);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
