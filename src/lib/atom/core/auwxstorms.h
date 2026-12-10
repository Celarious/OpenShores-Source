// Copyright (c) 2026 OpenShores

#ifndef AUWXSTORMS_H
#define AUWXSTORMS_H

#include "auweather.h"
#include <QMutex>
#include <qopengl.h>
#include <vector>

class AuGLEffects;
struct AuVolCloudWorld;

class AuWxStorms
{
public:
	enum
	{
		MaxCells = 8,
		SlotsPerDay = 100,
		GridW = 180,
		GridH = 90,
	};

	struct Cell
	{
		float							lon;
		float							lat;
		float							radius;
		float							strength;
		float							swirl;
		float							intensity;
		int								kind;
	};

private:
	std::vector<Cell>					m_Slot[3];
	qint64								m_SlotIndex[3];
	std::vector<float>					m_Work;
	std::vector<int>					m_WorkKind;
	qint64								m_WorkSlot;
	int									m_WorkRow;
	std::vector<Cell>					m_Cells;
	mutable QMutex						m_CellsLock;
	float								m_Arrival;
	float								m_Phase;

	void Finish(std::vector<Cell>& out);

public:
	AuWxStorms(quint32 worldId);

	static qint64 SteadyMSecs(qint64 coordinatedMSecs);

	qint64 WantedSlot(double slotPos);

	inline int WorkRow() const
	{
		return m_WorkRow;
	}

	void BeginWork(qint64 slot);

	inline bool Working() const
	{
		return m_WorkSlot >= 0;
	}

	inline qint64 WorkSlot() const
	{
		return m_WorkSlot;
	}

	inline void StoreCell(int x, int condition, float intensity)
	{
		const int stormy = condition == AuWxProfile::WXC_Storm || condition == AuWxProfile::WXC_Hail
				|| condition == AuWxProfile::WXC_Blizzard;
		m_Work[m_WorkRow*GridW + x] = stormy ? (intensity > .05f ? intensity : .05f) : 0.f;
		m_WorkKind[m_WorkRow*GridW + x] = condition;
	}

	void RowDone();

	void Blend(double slotPos);

	inline const std::vector<Cell>& Cells() const
	{
		return m_Cells;
	}

	inline float Phase() const
	{
		return m_Phase;
	}

	void Clear();

	bool Warp(float& lon, float& lat, float& arm) const;
};

bool AuVolCloudBuildWxTextures(AuGLEffects& re, const DaWorld& world, const AuWeather& wx, quint32 seed,
		GLuint& texWx, GLuint& texWind, float& logRh, float& windLo, float& windHi);
void AuVolCloudStepStorms(AuWxStorms& storms, const DaWorld& world, const AuWeather& wx, const AuWxProfile& profile,
		double wxUDays, double wxSPDay, double wxVPDay, bool reverseDir);
void AuVolCloudFillStorms(AuVolCloudWorld& w, const AuWxStorms& storms, quint32 seedId);

#endif // AUWXSTORMS_H
