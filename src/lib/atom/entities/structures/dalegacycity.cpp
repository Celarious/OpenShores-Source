#include "dalegacycity.h"
#include "auatomrenderinfo.h"
#include "auether.h"
#include "auglmodel.h"
#include "auglmodelmaker.h"
#include "aucityreport.h"
#include "aubox.h"
#include "ausphere.h"
#include "auglobal.h"
#include "aucommstdchannel.h"
#include "aucombat.h"
#include "aueffect.h"
#include "auordnance.h"
#include "augllight.h"
#include "aulegacybd.h"
#include "auscparts.h"
#include "aulegacybiodome.h"
#include "aulegacybuildinggeometry.h"
#include "aulegacycitycatalogue.h"
#include "aulegacycityenclosure.h"
#include "aulegacycityprotocol.h"
#include "aulegacycityinventory.h"
#include "aulegacyconstructionmaterials.h"
#include "aulegacycitizenconstruction.h"
#include "aulegacycityproduction.h"
#include "aulegacycitypopulation.h"
#include "aulegacycityinfrastructure.h"
#include "aulegacycitylifecycle.h"
#include "aueventlog.h"
#include "aufireparticles.h"
#include "ausmokeparticles.h"
#include "aulegacyfinancetransfer.h"
#include "audice.h"
#include "augear.h"
#include "auitem.h"
#include "auterraininfo.h"
#include "auzoneresource.h"
#include "deprocesscomponent.h"
#include "aulegacyshipequipment.h"
#include "aulegacysccollision.h"
#include "aulegacyshipdetails.h"
#include "aunoise.h"
#include "autriangle.h"
#include "daanimal.h"
#include "dabd.h"
#include "dacreature.h"
#include "dacapsule.h"
#include "daatomlist.h"
#include "daperson.h"
#include "danpc.h"
#include "davessel.h"
#include "damissile.h"
#include "dateleporter.h"
#include "dadesigner.h"
#include "dgdata.h"
#include "daworldll.h"
#include "dasector.h"
#include "daworldringsection.h"
#include "daworldsphere.h"
#include "dpconsoleempty.h"
#include "dpconsoleengineer.h"
#include "dpconsolehelm.h"
#include "dpconsolenav.h"
#include "dpconsolepower.h"
#include "dpconsolesensor.h"
#include "dpconsoleshield.h"
#include "dpconsolesurgery.h"
#include "dpconsoletransporter.h"
#include "dpconsoleweapon.h"
#include <QDataStream>
#include <QDateTime>
#include <QCryptographicHash>
#include <QFile>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QPainter>
#include <QRunnable>
#include <QThreadPool>
#include <QThread>
#include <QSqlError>
#include <QSqlQuery>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace
{
constexpr qint64 TurretAimInterpolationMs = 200;
constexpr float LegacyBuildingFireRadiusFeet = 8.f;

// DpBuilding::FireProbability/FireTest (0xf0710/0xf08e0) and
// DaCity::DamageBuilding (0x287de0). Damage is net of armor and shields.
bool DamageLegacyBuilding(AuLegacyCity::Development& building, const AuCombatWeapon& weapon,
	AuCombatResult& result)
{
	const quint16 total = building.HitsTotal();
	const quint64 damage = quint64(result.m_Damage1) + result.m_Damage2;
	if(!total || building.damage >= total || !damage) return false;
	building.damage = quint16(qMin(quint64(total), quint64(building.damage) + (damage + 24) / 25));
	if(building.damage >= total)
	{
		building.onFire = false;
		result.m_IsDestroyed = true;
		return true;
	}
	const auto ignite = [&](WEAPONEFFECT effect, quint32 hits) {
		if(!hits || building.onFire) return;
		int chance = 0;
		if(effect == WE_Electric || effect == WE_Heat)
		{
			int base = 0, increase = 0;
			switch(building.materialId)
			{
			case 86: base = 16; increase = 84; break;
			case 48: base = 8; increase = 72; break;
			case 76: base = 4; increase = 76; break;
			case 51: base = 2; increase = 68; break;
			case 146: base = 1; increase = 59; break;
			case 145: increase = 50; break;
			}
			chance = base + building.damage * increase / total;
		}
		chance += int(qMin(quint32(1000), hits / 20));
		if(building.industryId == 1 || (building.industryId >= 10 && building.industryId <= 12)
			|| building.industryId == 128) chance /= 10;
		if(chance && g_Au.Dice().Roll(1, 100) <= chance) building.onFire = true;
	};
	ignite(weapon.m_w1.m_Effect, result.m_Damage1);
	ignite(weapon.m_w2.m_Effect, result.m_Damage2);
	return true;
}

void LogBuildingDestruction(AuLegacyCity::State& state, const AuLegacyCity::Development& building, qint64 now)
{
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	const auto* industry = catalogue ? catalogue->Industry(AuLegacyCity::IndustryId(building.industryId)) : nullptr;
	AuLegacyCity::AppendCityEvent(state, AuEventLogEntry::BuildingDestroyed,
		(industry ? industry->name : QString::number(building.industryId))
			+ QStringLiteral("|") + building.location.ToString(), now);
}

// Unwrap each footprint before drawing it. The viewport clips the duplicate
// at the opposite map edge, keeping cities crossing 180 E/W continuous.
void AppendCitySurfaceQuad(AuPointArray& vertices, AuPoint a, AuPoint b, AuPoint c, AuPoint d)
{
	AuPoint corners[] = {a, b, c, d};
	double minimumX = a.x, maximumX = a.x;
	for(AuPoint& corner : corners)
	{
		while(corner.x - a.x > 1) corner.x -= 2;
		while(corner.x - a.x < -1) corner.x += 2;
		minimumX = std::min(minimumX, corner.x);
		maximumX = std::max(maximumX, corner.x);
	}
	const int indices[] = {0, 1, 2, 2, 3, 0};
	for(int copy = -1; copy <= 1; ++copy)
	{
		if(maximumX + copy * 2 < -1 || minimumX + copy * 2 > 1) continue;
		for(int index : indices) vertices.append(corners[index] + AuPoint(copy * 2, 0, 0));
	}
}

bool TransporterPadsActive(const DaAtom& source, const AuMatrix4x4& padFrame, const AuPointArray& pads)
{
	DaAtomList teleporters;
	source.FindTeleportersRecursive(teleporters);
	for(const DaAtom* atom : teleporters)
	{
		const DaTeleporter* teleporter = dynamic_cast<const DaTeleporter*>(atom);
		if(!teleporter || teleporter->IsDead()) continue;
		AuMatrix4x4 transform;
		if(!teleporter->GetTransformRelativeToParent(transform, &source)) continue;
		bool active = false;
		const AuPointArray& locations = teleporter->LockTeleporterLocs();
		for(const AuPoint& pad : pads)
		{
			const AuPoint center = transform.UnProject(padFrame.Project(pad + AuPoint(0, 0, AuLegacyBd::DeckHeight / 2)));
			// Use the existing person teleporter aperture, for both origin and destination beams.
			const auto overlaps = [&center](const AuPoint& location) {
				const AuPoint offset = center - location;
				return fabs(offset.z) <= 3.9 && offset.Length2_2D() <= 1.3 * 1.3;
			};
			if(locations.isEmpty()) active = overlaps(AuPoint());
			else for(const AuPoint& location : locations) if(overlaps(location)) { active = true; break; }
			if(active) break;
		}
		teleporter->UnlockTeleporterLocs();
		if(active) return true;
	}
	return false;
}

// Extra width on each side of roads when checking placement against buildings (feet).
// 8 matches the road's paving border; increase for more clearance, or use 0
// to restore the original placement spacing. Shared by server and client preview.
const double RoadBuildingPlacementClearanceFeet = 5.0;

// Keep CPU preparation from occupying every core used by movement/networking.
// Graphics retain their existing pool; collision jobs never wait for graphics.
QThreadPool& CityCollisionPool()
{
	struct Pool : QThreadPool
	{
		Pool() { setMaxThreadCount(qBound(1, QThread::idealThreadCount() - 2, 2)); }
	};
	static Pool pool;
	return pool;
}

// Slab test over the complete segment, including segments with both endpoints
// outside the box. Expanding the box by body offsets gives a swept-body test.
bool SweepCityBounds(const AuPoint& from, const AuPoint& to, const AuPoint& minimum,
	const AuPoint& maximum, double& fraction, AuPoint& normal)
{
	double entry = 0, exit = 1;
	normal = AuPoint();
	for(int axis = 0; axis < 3; ++axis)
	{
		const double start = axis == 0 ? from.x : axis == 1 ? from.y : from.z;
		const double end = axis == 0 ? to.x : axis == 1 ? to.y : to.z;
		const double low = axis == 0 ? minimum.x : axis == 1 ? minimum.y : minimum.z;
		const double high = axis == 0 ? maximum.x : axis == 1 ? maximum.y : maximum.z;
		const double motion = end - start;
		if(std::abs(motion) < 1e-12) { if(start < low || start > high) return false; continue; }
		double first = (low - start) / motion, last = (high - start) / motion;
		const double sign = motion > 0 ? -1 : 1;
		if(first > last) std::swap(first, last);
		if(first >= entry)
		{
			entry = first; normal = AuPoint();
			if(axis == 0) normal.x = sign; else if(axis == 1) normal.y = sign; else normal.z = sign;
		}
		exit = std::min(exit, last);
		if(entry > exit) return false;
	}
	fraction = entry;
	return true;
}

AuPoint Point(const QVector3D& p) { return AuPoint(p.x(), p.y(), p.z()); }

const AuLegacyCityCatalogue* ReadyCityCatalogue()
{
	const AuLegacyCityCatalogue* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!g_Au.IsLegacyGeneration() || !catalogue || !AuLegacyItemTechnologyActive()) return nullptr;
	// Deserializing AuItem requires the complete, active legacy descriptors.
	for(const quint16 commodity : catalogue->RuntimeCommodityIds())
		if(!g_Au.HasLegacyCommodity(COMMODITYID(commodity))) return nullptr;
	return catalogue;
}

quint32 StationElectricity(const QByteArray& bytes, bool* metadataReady = nullptr)
{
	if(metadataReady) *metadataReady = false;
	const AuLegacyCityCatalogue* catalogue = ReadyCityCatalogue();
	if(!catalogue) return 0;
	if(metadataReady) *metadataReady = true;
	AuItemHash inventory; QString error;
	if(!AuLegacyCity::ReadCityInventory(bytes, *catalogue, inventory, error)) return 0;
	return inventory.RawCount(COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(3))));
}

QVector<AuLegacyScGeometry::HatchLadder> BuildingLadders(const AuLegacyBd::Design& design,
	const AuLegacyCity::Development& development)
{
	QVector<AuLegacyScGeometry::HatchLadder> ladders;
	for(const auto& detail : design.details)
		if(!detail.hiddenRaw && AuLegacyShip::Rendering::IsHatchDetail(detail.detailType)
			&& detail.deck >= development.minimumDeck && detail.deck <= development.maximumDeck + 1)
		{
			const QPointF point = AuLegacyShip::DecodePoint(detail.packedXY);
			const double angle = AuLegacyShip::DetailRotationStep(detail.detailType) * PI / 4;
			ladders.append({AuPoint(point.x(), point.y(), detail.deck * AuLegacyBd::DeckHeight),
				AuPoint(std::cos(angle), std::sin(angle), 0)});
		}
	return ladders;
}

struct LegacyBuildingStation
{
	quint16 id = 0, room = 0;
	int detailType = 0, deck = 0;
	AuPoint floor;
	AuStation station;
};

const AuLegacyShip::Room* BuildingRoom(const AuLegacyBd::Design& design,
	const AuLegacyCity::Development& development, const AuPoint& local)
{
	if(!development.constructed || development.demolished) return nullptr;
	for(const auto& room : design.rooms)
		if(room.roomType && room.roomType != 9 && room.roomType < 22
			&& room.deck >= development.minimumDeck && room.deck <= development.maximumDeck
			&& local.z >= room.deck * AuLegacyBd::DeckHeight && local.z < (room.deck + 1) * AuLegacyBd::DeckHeight
			&& AuLegacyShip::RoomBoundary(room).containsPoint(QPointF(local.x, local.y), Qt::OddEvenFill)) return &room;
	return nullptr;
}

const AuLegacyShip::Room* BasementRoom(const AuLegacyBd::Design& design,
	const AuLegacyCity::Development& development, const AuPoint& local)
{
	return local.z < 0 ? BuildingRoom(design, development, local) : nullptr;
}

QVector<LegacyBuildingStation> BuildingStations(const AuLegacyBd::Design& design,
	const AuLegacyCity::Development& development)
{
	QVector<LegacyBuildingStation> result;
	for(int index = 0; index < design.details.size() && index < 65535; ++index)
	{
		const AuLegacyShip::Detail& detail = design.details.at(index);
		if(detail.deck < development.minimumDeck || detail.deck > development.maximumDeck + (detail.detailType == 22 ? 1 : 0)) continue;
		AuStation::TYPE type = AuStation::TYPE_Count;
		AuStation::OCCUPANT_POSITION position = AuStation::Occupant_Sit;
		switch(detail.detailType)
		{
		case 1: type = AuStation::Console_Navigation; break;
		case 4: type = AuStation::Console_Medic; break;
		case 6: type = AuStation::Console_Engine; break;
		case 7: type = AuStation::Console_FireControl; break;
		case 11: type = AuStation::Console_Patient; position = AuStation::Occupant_Stand; break;
		case 12: type = AuStation::Console_Helm; break;
		case 13: type = AuStation::Console_Power; break;
		case 15: type = AuStation::Console_Sensor; break;
		case 17: type = AuStation::Console_Shield; break;
		case 19: type = AuStation::Console_Transporter; break;
		case 21: type = AuStation::Turret_0; break;
		case 22: type = AuStation::Turret_Top; break;
		case 33: type = AuStation::Turret_Bottom; break;
		case 73: type = AuStation::Console_Command; break;
		default:
			if(detail.detailType == 2 || (detail.detailType >= 25 && detail.detailType <= 31))
			{ type = AuStation::TYPE(int(AuStation::Berth_1_0) + (detail.detailType == 2 ? 0 : detail.detailType - 24)); position = AuStation::Occupant_Prone; }
			else if(detail.detailType >= 65 && detail.detailType <= 72)
			{ type = AuStation::TYPE(int(AuStation::Berth_2_0) + detail.detailType - 65); position = AuStation::Occupant_Prone; }
			else if(detail.detailType >= 34 && detail.detailType <= 40)
				type = AuStation::TYPE(int(AuStation::Turret_45) + detail.detailType - 34);
			break;
		}
		if(type == AuStation::TYPE_Count) continue;
		LegacyBuildingStation item;
		item.id = quint16(index + 1); item.room = detail.roomId;
		item.detailType = detail.detailType; item.deck = detail.deck;
		const QPointF point = AuLegacyShip::DecodePoint(detail.packedXY);
		item.floor = AuPoint(point.x(), point.y(), detail.deck * AuLegacyBd::DeckHeight);
		AuMatrix4x4 transform; transform.Translate(item.floor);
		if(type >= AuStation::Berth_1_0 && type <= AuStation::Berth_2_315)
		{
			const int step = type >= AuStation::Berth_2_0 ? type - AuStation::Berth_2_0 : type - AuStation::Berth_1_0;
			transform.RotateZ(step * PI / 4 + PI / 2);
			transform.Translate(0, -1.5, 2);
		}
		else if(type <= AuStation::Console_Transporter && type != AuStation::Console_Patient)
			transform.Translate(0, 0, AuStation::SeatHeight());
		item.station = AuStation(type, transform, position, 0);
		result.append(item);
	}
	return result;
}

DpStation* BuildingConsole(AuStation::TYPE type, quint16 which)
{
	switch(type)
	{
	case AuStation::Console_Command: return new DpConsoleEmpty;
	case AuStation::Console_Navigation: return new DpConsoleNav;
	case AuStation::Console_Medic: return new DpConsoleSurgery(which);
	case AuStation::Console_Engine: return new DpConsoleEngineer(which);
	case AuStation::Console_FireControl: return new DpConsoleWeapon(which);
	case AuStation::Console_Helm: return new DpConsoleHelm;
	case AuStation::Console_Power: return new DpConsolePower;
	case AuStation::Console_Sensor: return new DpConsoleSensor;
	case AuStation::Console_Shield: return new DpConsoleShield;
	case AuStation::Console_Transporter: return new DpConsoleTransporter(which);
	default: return nullptr;
	}
}

AuStation WorldBuildingStation(const LegacyBuildingStation& source, const AuMatrix4x4& placement,
	const DaCreature& who)
{
	AuStation station = source.station;
	if(station.Type() < AuStation::Berth_1_0 || station.Type() > AuStation::Berth_2_315)
		station.OffsetOpM(who.ConsolePoseOffset(station.Type(), station.OccPos(), who.CGHeightStanding(),
			who.TorsoThickness(), station.SeatIndex()));
	return AuStation(station.Type(), placement * station.OpM(), station.OccPos(), station.SeatIndex());
}

bool ExteriorLightsOn(const DaWorldLL& world, const AuLegacyCity::Development& development,
	const AuMatrix4x4& placement)
{
	// DpBuilding::IsDark 0x5a1a10; DpGlobeRoad::IsDark 0x653810
	// switches the whole road on when either endpoint is dark.
	if(development.industryId != 2) return DaAtom::IsDark(world.QuerySunlight(placement.Translation()));
	const double halfLength = development.roadLengthMeters * FeetPerMeter() / 2;
	AuGlobeLLF start, end;
	if(!world.LLOfLoc(end, placement.Project(AuPoint(0, halfLength, 0)))
		|| !world.LLOfLoc(start, placement.Project(AuPoint(0, -halfLength, 0)))) return false;
	return DaAtom::IsDark(world.QuerySunlight(world.LocOfLL(end, development.roadEndAltitudeMSL)))
		|| DaAtom::IsDark(world.QuerySunlight(world.LocOfLL(start, development.roadStartAltitudeMSL)));
}

void BuildingInteriorAmbient(bool powered, float& red, float& green, float& blue)
{
	const QColor& color = AuGLLight::ColorFluorescentTubeDaylight();
	red = powered ? AuGLLight::AmbientLitBuilding() * color.redF() : AuGLLight::AmbientDarkness();
	green = powered ? AuGLLight::AmbientLitBuilding() * color.greenF() : AuGLLight::AmbientDarkness();
	blue = powered ? AuGLLight::AmbientLitBuilding() * color.blueF() : AuGLLight::AmbientDarkness();
}

int BuildingWindowEffect(quint8 industry)
{
	// DpDevelopment::IsCandleLit 0xf33b0; other industries use electric-only windows.
	switch(industry)
	{
	case 20: case 21: case 22: case 30: case 32: case 102: case 105: case 114: case 120: return 1;
	default: return 2;
	}
}

QColor ExteriorLightColor(bool runway, bool powered)
{
	// DaCity::RenderPostTerrain 0x2b2c20 keeps dim amber lights without
	// electricity. Powered streets are sodium; runway slabs are mercury.
	if(powered) return runway ? QColor(216, 247, 255) : QColor(255, 209, 178);
	QColor color;
	if(runway) color.setRgbF(.5f, .38627452f, .28039217f);
	else color.setRgbF(.5f, .2882353f, .08039216f);
	return color;
}

template<class Shader>
void RenderFlag(Shader& shader, const AuMatrix4x4& model, const AuPoint& ambientUp,
	GLuint texture, float force, float period, const AuGLVAO& vao)
{
	shader.SetAmbientLightUp(ambientUp.x, ambientUp.y, ambientUp.z);
	shader.SetModelView(model);
	shader.SetFlagTexture(texture);
	shader.SetWind(force, period);
	vao.SelectGL(); vao.DrawGL(); vao.DeselectGL();
}

void CreateFlagVAO(AuGLVAO& vao, AuGLEffects& re, float aspectRatio)
{
	// DaCity::CreateFlagVAO, AuAtom13 0x281950: six strips on each
	// face, with the original wave displacement and normal-rotation samples.
	const float x[] = {0, 1.3333334f, 2.6666667f, 4, 5.3333335f, 6.6666665f, 8};
	const float u[] = {0, .16666667f, .33333334f, .5f, .6666667f, .8333333f, 1};
	const float wave[] = {0, .7071f, 1, .7071f, 0, -.7071f, -1};
	const float rotation[] = {1.5707964f, .7853982f, 0, -.7853982f, -1.5707964f, -.7853982f, 0};
	float positions[72 * 3], normals[72 * 3], texCoordWave[72 * 4];
	int count = 0;
	const auto vertex = [&](int column, bool top, float normalY) {
		positions[count * 3] = x[column];
		positions[count * 3 + 1] = 0;
		positions[count * 3 + 2] = top ? 0 : -8 * aspectRatio;
		normals[count * 3] = 0;
		normals[count * 3 + 1] = normalY;
		normals[count * 3 + 2] = 0;
		texCoordWave[count * 4] = u[column];
		texCoordWave[count * 4 + 1] = top ? 1 : 0;
		texCoordWave[count * 4 + 2] = wave[column];
		texCoordWave[count * 4 + 3] = rotation[column];
		++count;
	};
	for(int column = 0; column < 6; ++column)
	{
		vertex(column, false, -1); vertex(column, true, -1); vertex(column + 1, false, -1);
		vertex(column + 1, false, -1); vertex(column, true, -1); vertex(column + 1, true, -1);
	}
	for(int column = 6; column > 0; --column)
	{
		vertex(column, false, 1); vertex(column, true, 1); vertex(column - 1, true, 1);
		vertex(column - 1, true, 1); vertex(column - 1, false, 1); vertex(column, false, 1);
	}
	vao.CreateGL(re, count, 3);
	vao.SelectGL();
	const auto buffer = [&](GLuint attribute, int components, const float* data, size_t bytes) {
		re.glBindBuffer(GL_ARRAY_BUFFER, vao.Buffer(attribute));
		re.glBufferData(GL_ARRAY_BUFFER, bytes, data, GL_STATIC_DRAW);
		re.glVertexAttribPointer(attribute, components, GL_FLOAT, GL_FALSE, 0, nullptr);
	};
	buffer(0, 3, positions, sizeof(positions));
	buffer(1, 3, normals, sizeof(normals));
	buffer(2, 4, texCoordWave, sizeof(texCoordWave));
	re.glBindBuffer(GL_ARRAY_BUFFER, 0);
	vao.DeselectGL();
}

// DpGlobeRoad::Contains, AuAtom13 0x652cf0. Building placement adds a
// configurable width clearance; other callers retain the original footprint.
bool RoadContains(const DaWorldLL& world, const AuLegacyCity::Development& road,
	const AuGlobeLLF& start, const AuGlobeLLF& end, const AuGlobeLLF& point, double margin,
	double widthClearance = 0)
{
	float fraction;
	const auto closest = point.CoordOnSegment(start, end, &fraction, world.LLShape());
	const float startAltitude = float(road.roadStartAltitudeMSL), endAltitude = float(road.roadEndAltitudeMSL);
	const float altitude = fraction <= 0 ? startAltitude : fraction >= 1 ? endAltitude
		: (endAltitude - startAltitude) * fraction + startAltitude;
	const AuPoint endpoint = world.LocOfLL(fraction <= 0 ? start : fraction >= 1 ? end : closest, altitude);
	const AuPoint query = world.LocOfLL(point, altitude);
	const float halfWidth = float(road.roadWidthMeters * FeetPerMeter() / 2 + widthClearance);
	if(fraction >= 0 && fraction <= 1)
	{
		const float width = float(halfWidth + margin);
		return float(query.Distance2(endpoint)) <= width * width;
	}
	if(margin <= 0) return false;
	const AuPoint first = world.LocOfLL(start, startAltitude), last = world.LocOfLL(end, endAltitude);
	const double beyond = (fraction < 0 ? -double(fraction) : double(fraction) - 1) * first.Distance(last);
	if(beyond > margin) return false;
	AuPoint direction = last - first;
	if(direction.IsZero()) direction.x = 1; else direction.Unit();
	AuPoint side = direction.Cross(-world.GravityDir(endpoint)); side.Unit();
	const AuPoint delta = query - endpoint;
	const double lateral = delta.x * side.x + delta.y * side.y + delta.z * side.z;
	if(std::abs(lateral) <= halfWidth + margin) return true;
	const AuPoint edge = endpoint + side * (lateral > 0 ? halfWidth : -halfWidth);
	return query.Distance2(edge) <= double(float(margin * margin));
}

bool BuildingSitesOverlap(const AuMatrix4x4& placement, double radius,
	const AuMatrix4x4& otherPlacement, double otherRadius)
{
	const AuPoint siteX = placement.ProjectVector(AuPoint(1, 0, 0));
	const AuPoint siteY = placement.ProjectVector(AuPoint(0, 1, 0));
	const AuPoint otherX = otherPlacement.ProjectVector(AuPoint(1, 0, 0));
	const AuPoint otherY = otherPlacement.ProjectVector(AuPoint(0, 1, 0));
	// Project both footprints onto the same ground plane. Selecting either
	// site's tangent plane makes the result depend on placement order when
	// the sites have different elevations or surface normals.
	AuPoint up = placement.ProjectVector(AuPoint(0, 0, 1))
		+ otherPlacement.ProjectVector(AuPoint(0, 0, 1));
	if(up.IsZero()) return false; // Opposite ground normals cannot share a site.
	up.Unit();
	const AuPoint delta = placement.Translation() - otherPlacement.Translation();
	const AuPoint edges[] = {siteX, siteY, otherX, otherY};
	for(const auto& edge : edges)
	{
		// Projecting tilted rectangles can produce parallelograms. Their
		// separating axes are perpendicular to the projected edges.
		AuPoint axis = up.Cross(edge); axis.Unit();
		const double siteExtent = radius * (std::abs(axis.Dot(siteX)) + std::abs(axis.Dot(siteY)));
		const double otherExtent = otherRadius * (std::abs(axis.Dot(otherX)) + std::abs(axis.Dot(otherY)));
		if(std::abs(axis.Dot(delta)) >= siteExtent + otherExtent - .05) return false;
	}
	return true;
}

bool BuildingTouchesRoad(const DaWorldLL& world, const AuLegacyCity::Development& building,
	const AuMatrix4x4& placement, double radius, const AuLegacyCity::Development& road,
	const AuMatrix4x4& roadPlacement)
{
	AuGlobeLLF start, end;
	const double halfLength = road.roadLengthMeters * FeetPerMeter() / 2;
	if(!world.LLOfLoc(start, roadPlacement.Project(AuPoint(0, -halfLength, 0)))
		|| !world.LLOfLoc(end, roadPlacement.Project(AuPoint(0, halfLength, 0)))) return false;
	// DaCity::DevelopmentContaining 0x28c050: an expanded center query,
	// then 32 square-boundary samples with no expansion (0x28c354-0x28c3ad).
	if(RoadContains(world, road, start, end, building.location, radius, RoadBuildingPlacementClearanceFeet)) return true;
	for(int i = 0; i < 32; ++i)
	{
		const float angle = float(i) * 6.2831855f * .03125f;
		const float x = std::cos(angle), y = std::sin(angle), scale = qMax(std::abs(x), std::abs(y));
		AuGlobeLLF ll;
		if(world.LLOfLoc(ll, placement.Project(AuPoint(radius * (x / scale), radius * (y / scale), 0)))
			&& RoadContains(world, road, start, end, ll, 0, RoadBuildingPlacementClearanceFeet)) return true;
	}
	return false;
}

bool RoadTouchesBuilding(const DaWorldLL& world, const AuLegacyCity::Development& road,
	const AuMatrix4x4& placement, const AuLegacyCity::Development& building,
	const AuMatrix4x4& buildingPlacement, double radius)
{
	// LockTestBuildLocation 0x5264d0 checks center and both edges
	// every fifteen feet, including the final endpoint, against DpBuilding::Contains.
	// Keep those samples and also check the widened road edges for placement clearance.
	const double halfLength = road.roadLengthMeters * FeetPerMeter() / 2;
	const double halfWidth = road.roadWidthMeters * FeetPerMeter() / 2;
	const double offsets[] = {0, -halfWidth, halfWidth,
		-halfWidth - RoadBuildingPlacementClearanceFeet, halfWidth + RoadBuildingPlacementClearanceFeet};
	AuGlobeLLF startLL, endLL;
	world.LLOfLoc(startLL, placement.Project(AuPoint(0, -halfLength, 0)));
	world.LLOfLoc(endLL, placement.Project(AuPoint(0, halfLength, 0)));
	const AuPoint start = world.LocOfLL(startLL, road.roadStartAltitudeMSL);
	const AuPoint end = world.LocOfLL(endLL, road.roadEndAltitudeMSL), direction = end - start;
	const double length = direction.Length(); if(length <= 0) return false;
	const auto inverse = buildingPlacement.Inverse();
	for(double along = 0;; along = qMin(length, along + 15))
	{
		AuPoint center = start + direction * (along / length);
		world.ElevateLocMSL(center, road.roadStartAltitudeMSL
			+ (road.roadEndAltitudeMSL - road.roadStartAltitudeMSL) * along / length);
		AuPoint side = direction.Cross(-world.GravityDir(center)); side.Unit();
		for(double offset : offsets)
		{
			AuGlobeLLF ll; if(!world.LLOfLoc(ll, center + side * offset)) continue;
			const AuPoint local = inverse.Project(world.LocOfLL(ll, building.altitudeMSL));
			if(qMax(float(std::abs(local.x)), float(std::abs(local.y))) <= radius) return true;
		}
		if(along >= length) return false;
	}
}

double TerrainLevelRadius(quint8 industry, const AuLegacyCityCatalogue& catalogue, quint8 constructionProcess = 0)
{
	// DpDevelopment::TerrainLevelRadius, AuAtom13 0xfe610. Default BuildRadius
	// uses the construction recipe's meter byte (AuData13 0x2c4e0).
	const double fixed = AuLegacyBd::FixedTerrainLevelRadius(industry);
	if(fixed) return fixed;
	if(constructionProcess)
	{
		const auto* process = catalogue.ConstructionProcess(AuLegacyCity::ConstructionProcessId(constructionProcess));
		return process && process->industry.value == industry ? double(float(process->buildRadius * FeetPerMeter())) : -1;
	}
	int meters = -1;
	for(const auto& process : catalogue.ConstructionProcesses())
		if(process.industry.value == industry)
		{
			if(meters >= 0 && meters != process.buildRadius) return -1;
			meters = process.buildRadius;
		}
	return meters < 0 ? -1 : double(float(meters * FeetPerMeter()));
}

bool SameTerrainSite(const AuLegacyCity::Development& p, const AuLegacyCity::Development& q)
{
	return p.industryId == q.industryId && p.constructionProcessId == q.constructionProcessId && p.materialId == q.materialId && p.location == q.location
		// Built room footprints also control the visual rock distribution.
		&& p.designId == q.designId && p.minimumDeck == q.minimumDeck && p.maximumDeck == q.maximumDeck
		&& p.completedLevels == q.completedLevels
		&& p.altitudeMSL == q.altitudeMSL && p.facingRadians == q.facingRadians
		&& p.constructed == q.constructed && p.demolished == q.demolished && p.roadSlab == q.roadSlab
		&& p.IsDestroyed() == q.IsDestroyed()
		&& p.components.isEmpty() == q.components.isEmpty()
		&& p.roadLengthMeters == q.roadLengthMeters && p.roadWidthMeters == q.roadWidthMeters
		&& p.roadStartAltitudeMSL == q.roadStartAltitudeMSL && p.roadEndAltitudeMSL == q.roadEndAltitudeMSL
		&& p.biodomeRadiusMeters == q.biodomeRadiusMeters;
}

bool SameTerrainSites(const QVector<AuLegacyCity::Development>& a, const QVector<AuLegacyCity::Development>& b)
{
	if(a.size() != b.size()) return false;
	for(int i = 0; i < a.size(); ++i)
	{
		if(a[i].id != b[i].id || !SameTerrainSite(a[i], b[i])) return false;
	}
	return true;
}

bool SameBuildingGeometry(const AuLegacyCity::Development& a, const AuLegacyCity::Development& b)
{
	return a.id == b.id && a.designId == b.designId && a.minimumDeck == b.minimumDeck
		&& a.maximumDeck == b.maximumDeck && a.completedLevels == b.completedLevels && SameTerrainSite(a, b);
}

bool SameGeometry(const QVector<AuLegacyCity::Development>& a, const QVector<AuLegacyCity::Development>& b)
{
	if(!SameTerrainSites(a,b)) return false;
	for(int i=0;i<a.size();++i)
		if(a[i].id!=b[i].id || a[i].designId!=b[i].designId || a[i].constructionProcessId!=b[i].constructionProcessId
			|| a[i].minimumDeck!=b[i].minimumDeck || a[i].maximumDeck!=b[i].maximumDeck
			|| a[i].completedLevels!=b[i].completedLevels) return false;
	return true;
}

const AuLegacyBd::Paths::PathableCell* PathCell(const AuLegacyBd::Paths::Graph& graph, const AuPoint& location)
{
	const double spacing = AuLegacyShip::CoordinateSpacing;
	if(!std::isfinite(location.x) || !std::isfinite(location.y) || !std::isfinite(location.z)
		|| std::abs(location.x) > 127*spacing || std::abs(location.y) > 127*spacing) return nullptr;
	const double level = std::floor((location.z + .05) / AuLegacyBd::DeckHeight);
	if(level < -127 || level > 127) return nullptr;
	const int deck = int(level);
	const quint32 key = (quint32(quint16(qint16(deck))) << 16)
		| (quint32(int(std::round(location.x / spacing)) + 128) << 8)
		| quint32(int(std::round(location.y / spacing)) + 128);
	const auto found = graph.PathableCells().constFind(key);
	return found == graph.PathableCells().cend() ? nullptr : &found.value();
}

bool ReadEnvelope(QDataStream& stream, QByteArray& bytes)
{
	quint32 size = 0;
	stream >> size;
	if(stream.status() != QDataStream::Ok || size > AuLegacyCity::MaximumStateBytes
		|| !stream.device() || size > quint64(stream.device()->bytesAvailable()))
	{ stream.setStatus(QDataStream::ReadCorruptData); return false; }
	bytes.resize(int(size));
	if(stream.readRawData(bytes.data(), int(size)) != int(size))
	{ stream.setStatus(QDataStream::ReadPastEnd); return false; }
	return true;
}

void WriteEnvelope(QDataStream& stream, const QByteArray& bytes)
{
	stream << quint32(bytes.size());
	if(!bytes.isEmpty()) stream.writeRawData(bytes.constData(), bytes.size());
}

bool ValidateDesigns(const AuLegacyCity::State& state, QString& error)
{
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!catalogue) { error = QStringLiteral("Legacy catalogue has not been initialized."); return false; }
	for(const auto& dev : state.developments)
	{
		if(dev.constructionProcessId)
		{
			const auto* process = catalogue->ConstructionProcess(AuLegacyCity::ConstructionProcessId(dev.constructionProcessId));
			if(!process || process->industry.value != dev.industryId)
			{ error = QStringLiteral("A legacy construction process disagrees with its industry."); return false; }
			if(dev.completedLevels>32 || dev.targetLevels<dev.completedLevels)
			{ error=QStringLiteral("Legacy construction level counts disagree."); return false; }
		}
		for(const auto& component : dev.components)
			if(!catalogue->Commodity(AuLegacyCity::CommodityId(component.commodityId)))
			{ error = QStringLiteral("A legacy construction component is absent from the original catalogue."); return false; }
		if(!dev.designId && (dev.industryId == 1 || dev.industryId == 2 || dev.industryId == 10
			|| dev.industryId == 114 || dev.industryId == 129))
		{
			if((AuLegacyBd::Geometry::MaterialAtlas(dev.materialId).isEmpty() && !(dev.industryId==2 && dev.materialId==23))
				|| (dev.industryId==129 && !AuLegacyCityCatalogue::BiodomeSegmentCount(dev.biodomeRadiusMeters*FeetPerMeter())))
			{ error=QStringLiteral("A procedural legacy development has an invalid material or size."); return false; }
			continue;
		}
		const auto design = dev.Blueprint();
		if(!design || design->header.industryId != dev.industryId
			|| AuLegacyBd::Geometry::MaterialAtlas(dev.materialId).isEmpty())
		{ error = QStringLiteral("Legacy development %1 has an incompatible design, industry or material.").arg(dev.id); return false; }
	}
	AuItemHash inventory;
	AuLegacyCity::ProductionState production;
	AuLegacyCity::AccountingState accounting;
	if(!AuLegacyCity::ReadCityInventory(state.inventory, *catalogue, inventory, error)
		|| !AuLegacyCity::DecodeProductionState(*catalogue, state.manufacturing, production, error)
		|| !AuLegacyCity::DecodeAccounting(state.accounting, accounting, error)) return false;
	for(const auto& process : production.processes)
	{
		const auto development = std::find_if(state.developments.cbegin(), state.developments.cend(), [&process](const AuLegacyCity::Development& value) {
			return value.id == process.developmentId;
		});
		const auto* recipe = catalogue->ManufacturingProcess(AuLegacyCity::ManufacturingProcessId(process.processId));
		if(development == state.developments.cend() || development->demolished || !recipe
			|| recipe->industry.value != development->industryId
			|| process.slot >= AuLegacyCity::ManufacturingSlots(development->industryId, development->completedLevels))
		{ error = QStringLiteral("A legacy manufacturing process disagrees with its development."); return false; }
	}
	return true;
}

const AuLegacyCity::ConstructionProcessRecord* ConstructionRecipe(quint8 industry, quint8 process = 0)
{
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!catalogue) return nullptr;
	if(process)
	{
		const auto* recipe = catalogue->ConstructionProcess(AuLegacyCity::ConstructionProcessId(process));
		return recipe && recipe->industry.value == industry ? recipe : nullptr;
	}
	return catalogue->ConstructionProcessForIndustry(AuLegacyCity::IndustryId(industry));
}

int MaximumDesignDeck(quint8 industry, quint16 material)
{
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	return catalogue ? catalogue->BuildingDesignMaximumDeck(AuLegacyCity::IndustryId(industry),AuLegacyCity::CommodityId(material)) : 0;
}

void ConstructedDecks(AuLegacyCity::Development& dev)
{
	// DpBuilding::ConstructedDecks, 0x59cb20. Level counts have different
	// geometry meanings for mines, wells and fixed-shape industrial buildings.
	dev.minimumDeck = qint8(AuLegacyBd::MinimumDesignDeck(dev.industryId));
	dev.maximumDeck = qint8(MaximumDesignDeck(dev.industryId, dev.materialId));
	const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId);
	if(recipe && recipe->stackLimit == 32) dev.minimumDeck = qint8(-2 * int(dev.completedLevels));
	else if(dev.industryId == 51 && dev.completedLevels <= 1) dev.minimumDeck = 0;
	else if(recipe && recipe->stackLimit > 0 && recipe->stackLimit < 32)
		dev.maximumDeck = qint8(qMin(int(dev.maximumDeck), qMax(0, int(dev.completedLevels) - 1)));
	dev.constructed = dev.completedLevels > 0 && !dev.demolished;
}

void InitializeConstruction(AuLegacyCity::Development& dev, quint32 labor, quint8 environment)
{
	dev.components.clear(); dev.laborRemaining = qMin(labor, quint32(65535));
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!catalogue) return;
	const quint32 pavement = dev.industryId == 2 ? catalogue->RoadPavementQuantity(dev.roadLengthMeters*FeetPerMeter(),dev.roadWidthMeters*FeetPerMeter()) : 0;
	const quint32 multiplier=dev.industryId==129 ? quint32(catalogue->BiodomeSegmentCount(dev.biodomeRadiusMeters*FeetPerMeter())) : 1;
	for(const auto& source : catalogue->ConstructionRequirements(AuLegacyCity::ConstructionProcessId(dev.constructionProcessId),
		AuLegacyCity::CommodityId(dev.materialId),environment,pavement,multiplier))
	{
		AuLegacyCity::ConstructionComponent component;
		component.commodityId = source.commodity.value; component.effect = source.effect; component.quantity = source.quantity;
		dev.components.append(component);
	}
}

quint32 SitePreparationLabor(const DaWorldLL& world, const AuLegacyCity::Development& dev)
{
	const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId);
	if(!recipe) return 1;
	if(dev.industryId==129) return quint32(AuLegacyCityCatalogue::BiodomeSegmentCount(dev.biodomeRadiusMeters*FeetPerMeter()))*10;
	AuMatrix4x4 placement;
	world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL), dev.facingRadians, nullptr, AuPoint(), placement);
	if(dev.industryId == 2)
	{
		// LockAddRoad 0x5253d0: sample at fifteen-foot intervals. Landscapers
		// use area; roads use the cut/fill volume against the endpoint grade.
		const double length = dev.roadLengthMeters*FeetPerMeter(), width = dev.roadWidthMeters*FeetPerMeter();
		double deviation = 0; int samples = 0;
		for(double along=0;;along=qMin(length,along+15))
		{
			AuGlobeLL sample;
			if(world.LLOfLoc(sample,placement.Project(AuPoint(0,along-length/2,0))))
			{
				const double grade = dev.roadStartAltitudeMSL+(dev.roadEndAltitudeMSL-dev.roadStartAltitudeMSL)*along/length;
				deviation += std::abs(grade-world.TerrainAltitudeMSL(sample)); ++samples;
			}
			if(along>=length) break;
		}
		return AuLegacyCityCatalogue::RoadPreparationLabor(AuLegacyCity::ConstructionProcessId(dev.constructionProcessId),
			length,width,deviation/qMax(1,samples));
	}
	unsigned int rocks = 0, shrubs = 0, trees = 0; float water = 0;
	const double radius = recipe->buildRadius * FeetPerMeter();
	world.ResourceDistributionAt(placement, placement.Translation(), AuPoint(radius, radius, 0), rocks, shrubs, trees, water, 10);
	return AuLegacyCityCatalogue::BuiltIn()->SitePreparationLabor(AuLegacyCity::ConstructionProcessId(dev.constructionProcessId),
		dev.completedLevels,rocks,shrubs,trees);
}

int ResourceLevelLimit(const DaWorldLL& world, const AuLegacyCity::Development& dev)
{
	const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId);
	if(!recipe) return 0;
	if(recipe->stackLimit < 32) return qMin(32, int(recipe->stackLimit) + 1);
	AuMatrix4x4 placement;
	world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL), dev.facingRadians, nullptr, AuPoint(), placement);
	unsigned int rocks = 0, shrubs = 0, trees = 0; float water = 0;
	const double radius = recipe->buildRadius * FeetPerMeter();
	world.ResourceDistributionAt(placement, placement.Translation(), AuPoint(radius, radius, 0), rocks, shrubs, trees, water, 4);
	return AuLegacyCityCatalogue::BuiltIn()->ConstructionResourceLevelLimit(AuLegacyCity::ConstructionProcessId(dev.constructionProcessId),rocks,shrubs,trees);
}

bool ConstructionAuthority(const DaLegacyCity& city, const DaPerson& person, bool owner, QString& error)
{
	if(!g_Au.IsLegacyGeneration() || !city.Parent() || person.FindParentPlanetInEnv() != city.Parent())
	{ error = QStringLiteral("Move onto this Legacy city's world first."); return false; }
	if(owner && city.EmpireId() != person.EmpireId() && !person.HasArchitectPower() && !person.HasProgrammerPower())
	{ error = QStringLiteral("Only the city's empire may change its construction projects."); return false; }
	return true;
}

bool ConstructionPlanAllowed(const AuLegacyCity::State& state, QString& error)
{
	// DaCity::IsOccupied (AuAtom13 0xf47a0) compares allegiance with control,
	// independently of the remaining loyal population or the builder's powers.
	if(state.allegianceEmpire == state.controllingEmpire) return true;
	error = QStringLiteral("Buildings and roads cannot be planned or demolished while the city is occupied.");
	return false;
}

int ConstructionThreat(DaWorldLL& world, const AuId& cityId, const AuLegacyCity::Development& dev, quint32 empire)
{
	// CheckWildAnimalOrEnemyCreature, AuAtom13 0x50edc0. These industries
	// limit the occupied part of the site; the others use the whole site.
	double distanceLimit=0;
	switch(dev.industryId)
	{
	case 20: distanceLimit=26.24672; break;
	case 30: case 32: distanceLimit=42.650917; break;
	case 31: case 50: case 51: distanceLimit=32.8084; break;
	case 66: case 67: distanceLimit=49.2126; break;
	case 113: distanceLimit=65.6168; break;
	case 114: distanceLimit=9.84252; break;
	default: break;
	}
	const AuPoint center=world.LocOfLL(dev.location,dev.altitudeMSL);
	DaAtomList atoms; world.ListSubatoms(atoms);
	for(auto* atom : atoms)
	{
		auto* creature=dynamic_cast<DaCreature*>(atom);
		if(!creature || (!creature->IsNormal() && !creature->IsTraveling()) || creature->CurrentHitPoints()<=0
			|| creature->IsUnderGround() || !creature->IsOnGround()) continue;
		const auto* environment=creature->LockEnvironmentQuery();
		const bool sameSite=environment->LegacyCityId()==cityId && environment->LegacyDevelopmentId()==dev.id;
		creature->UnlockEnvironmentQuery();
		if(!sameSite || (distanceLimit && creature->Location().Distance2(center)>distanceLimit*distanceLimit)) continue;
		if(dynamic_cast<DaAnimal*>(creature) && !creature->EmpireId()) return 1;
		const auto* person=dynamic_cast<DaPerson*>(creature);
		if(person && person->IsInvisibleOffLine()) continue;
		if(PoliticalStance(creature->EmpireId(),empire)==POL_Enemy) return 2;
	}
	return 0;
}

bool ComponentsComplete(const AuLegacyCity::Development& dev)
{
	for(const auto& component : dev.components)
		if((component.effect == CE_Required || component.effect == CE_RequiredQ)
			&& component.applied < qMax(quint32(1), component.quantity)) return false;
	return true;
}
}

struct DaLegacyCity::Runtime
{
	struct Site
	{
		AuLegacyCity::Development state;
		AuMatrix4x4 placement, inverse;
		AuGlobeLLF roadStart, roadEnd;
		float radius = 0;
		float halfWidth = 0, halfLength = 0;
	};
	struct SiteNode
	{
		AuPoint minimum, maximum;
		int first = 0, count = 0, left = -1, right = -1;
	};
	struct DrawBatch
	{
		quint32 development = 0;
		quint32 turretId = 0;
		AuGLVAO vao;
		GLuint texture = 0;
		bool twoSided = false;
		bool interior = false;
		bool exteriorGlass = false; // A ground-level cap can draw in the interior pass.
		bool depthOnly = false;
		bool castsShadow = true;
		quint8 windowEffect = 0;
		bool sealedBasement = false;
		quint8 exteriorLens = 0; // 1: street light, 2: runway light.
		QVector4D tint = QVector4D(1,1,1,1);
		float selfIllumination = 0;
	};
	struct PreparedDraw
	{
		DrawBatch draw;
		AuModelTexFogVertexData vertices;
		QString textureKey;
		QImage texture;
		bool buildingAtlas = false;
	};
	struct RenderData
	{
		QVector<PreparedDraw> draws;
		AuModelTexFogVertexData distantVertices;
		QVector4D distantColor;
	};
	struct DistantDraw
	{
		AuGLVAO vao;
		QVector4D color;
	};
	struct Building
	{
		AuLegacyCity::Development state;
		QByteArray enclosureKey;
		AuLegacyBd::Geometry::Mesh mesh;
		QSharedPointer<AuLegacyScGeometry::CollisionWorld> collision;
		QSharedPointer<AuLegacyScGeometry::CollisionWorld> sight;
		AuLegacyBd::Paths::Graph paths;
		QVector<LegacyBuildingStation> stations;
		QSharedPointer<const RenderData> render;
		double viewRadius = 0;
	};
	struct Job
	{
		std::atomic<bool> cancelled{false}, finished{false};
		quint64 revision = 0;
		AuId worldId;
		bool prepareRender = true;
		QVector<AuLegacyCity::Development> developments;
		QVector<AuLegacyCity::Development> domes;
		int enclosure = 0;
		QVector<Site> sites;
		QVector<Building> previous, result;
		bool succeeded = false;
	};
	struct BuildTask : QRunnable
	{
		explicit BuildTask(const QSharedPointer<Job>& value) : job(value) {}
		void run() override;
		QSharedPointer<Job> job;
	};
	struct RetireTask : QRunnable
	{
		QSharedPointer<Job> job;
		QVector<Building> buildings;
		void run() override { job.reset(); buildings.clear(); }
	};
	struct CollisionProxy
	{
		AuLegacyCity::Development state;
		AuMatrix4x4 placement;
		AuPoint minimum, maximum; // Conservative world-space bounds, no triangles.
	};
	struct Upload
	{
		QSharedPointer<const RenderData> source;
		QVector<DrawBatch> draws;
		int next = 0;
	};
	struct MinePostJob
	{
		std::atomic<bool> cancelled{false}, finished{false};
		AuId worldId;
		quint64 geometryRevision = 0, terrainRevision = 0;
		QVector<AuLegacyCity::Development> mines;
		QVector<AuMatrix4x4> result;
		bool succeeded = false;
	};
	struct MinePostTask : QRunnable
	{
		explicit MinePostTask(const QSharedPointer<MinePostJob>& value) : job(value) {}
		void run() override;
		QSharedPointer<MinePostJob> job;
	};
	struct FlagDraw
	{
		AuGLVAO vao;
		GLuint texture = 0;
		quint32 empire = 0;
		double radius = 16;
	};
	QMutex lock;
	QHash<quint64, QSharedPointer<DpStation>> consoles;
	QHash<AuId, QPair<quint32, quint16>> waitingOperators;
	// Building-local station IDs are not weapon-bay IDs. Keep both identities.
	QHash<quint64, qint64> weaponLastFired;
	QHash<quint64, AuOrdnance> towerOrdnance;
	struct Shield
	{
		quint32 development = 0;
		COMMODITYID module = CID_Invalid;
		quint8 technology = 0;
		AuPoint center;
		float charge = 0, maximum = 0;
		bool enabled = true;
		qint64 lastOperated = 0;
	};
	QMutex defenseLock;
	QVector<Shield> shields;
	struct TurretAim
	{
		float yaw = 0, pitch = 0;
		quint32 shot = 0;
	};
	QHash<quint64, TurretAim> turretAims;
	struct TurretAnimation
	{
		TurretAim target;
		AuPoint start;
		qint64 changed = 0;
		AuPoint Sample(qint64 now) const
		{
			const double t = qBound(0., double(now - changed) / TurretAimInterpolationMs, 1.);
			const double yawDelta = std::atan2(std::sin(target.yaw - start.x), std::cos(target.yaw - start.x));
			return AuPoint(start.x + yawDelta * t, start.y + (target.pitch - start.y) * t, 0);
		}
	};
	QHash<quint64, TurretAnimation> turretAnimations; // Client presentation only.
	bool asynchronous = false;
	bool asyncBuildAllowed = false;
	int enclosure = -1;
	QVector<AuLegacyCity::Development> geometryDomes;
	quint64 requestedRevision = 0, builtRevision = 0;
	quint64 builtRenderRevision = 0;
	QSharedPointer<Job> job;
	quint64 revision = 0, drawRevision = 0;
	quint64 sourceRevision = 0;
	quint64 overlayRevision = 0;
	bool surfacePowerKnown = false, surfacePowered = false;
	quint32 geometryEmpire = 0;
	QVector<AuLegacyCity::Development> geometryState;
	QVector<Building> buildings;
	QHash<quint32, int> buildingIndex;
	QVector<DrawBatch> drawBatches;
	QHash<quint32, DistantDraw> distantDraws;
	QHash<quint32, QSharedPointer<const RenderData>> drawnModels;
	QHash<quint32, Upload> uploads;
	QVector<FlagDraw> flagDraws;
	AuGLVAO navBeaconVAO;
	AuPoint navBeaconBottom, navBeaconTop;
	QVector<AuMatrix4x4> minePosts;
	QSharedPointer<MinePostJob> minePostJob;
	quint64 minePostRevision = 0, minePostTerrainRevision = 0;
	quint64 siteRevision = 0, terrainRevision = 0, terrainDrawRevision = 0;
	quint64 surfaceRevision = 0;
	AuLegacyCityProtocol::SurfaceCity surfaceSnapshot;
	const DaWorldLL* siteWorld = nullptr;
	QVector<AuLegacyCity::Development> siteState;
	QVector<Site> sites, renderedSites;
	QVector<int> siteOrder;
	QVector<SiteNode> siteNodes;
	double minimumSiteAltitude = 0, maximumSiteAltitude = 0;
	quint64 collisionBoundsRevision = 0;
	const DaWorldLL* collisionBoundsWorld = nullptr;
	QVector<AuLegacyCity::Development> collisionBoundsState;
	QVector<CollisionProxy> collisionProxies;
	QHash<quint32, int> collisionProxyIndex;
	AuPoint collisionMinimum, collisionMaximum;
	AuFireParticles* fire = nullptr;
	mutable QMutex cropLock;
	QByteArray cropManufacturing;
	CropSelections crops, renderedCrops;
	AuSmokeParticles* smoke = nullptr;
	~Runtime()
	{
		delete fire;
		delete smoke;
		if(job) job->cancelled.store(true, std::memory_order_release);
		if(minePostJob) minePostJob->cancelled.store(true, std::memory_order_release);
		if(job || !buildings.isEmpty())
		{
			auto* retire = new RetireTask;
			retire->job.swap(job); retire->buildings.swap(buildings);
			CityCollisionPool().start(retire, -1);
		}
	}

	void EnsureCollisionBounds(const DaLegacyCity& city, const DaWorldLL& world)
	{
		QReadLocker stateLock(&city.m_CityLock);
		if(collisionBoundsWorld == &world && collisionBoundsRevision == city.m_CityRevision) return;
		collisionBoundsRevision = city.m_CityRevision;
		if(collisionBoundsWorld == &world && SameGeometry(collisionBoundsState, city.m_City.developments)) return;
		collisionBoundsWorld = &world; collisionBoundsState = city.m_City.developments;
		collisionProxies.clear(); collisionProxyIndex.clear();
		for(const auto& dev : collisionBoundsState)
		{
			if(dev.demolished || dev.IsDestroyed()) continue;
			CollisionProxy proxy; proxy.state = dev;
			world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL),
				dev.facingRadians, nullptr, AuPoint(), proxy.placement);
			const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId);
			double width = recipe ? recipe->buildRadius * FeetPerMeter() : 0;
			double length = width;
			double bottom = (dev.minimumDeck - 1) * AuLegacyBd::DeckHeight;
			double top = (dev.maximumDeck + 2) * AuLegacyBd::DeckHeight;
			if(!dev.constructed) bottom = std::min(bottom, 0.0);
			if(dev.industryId == 1 || dev.industryId == 10) top = std::max(top, 32.0);
			if(dev.industryId == 2)
			{
				width = dev.roadWidthMeters * FeetPerMeter() / 2 + 8;
				length = dev.roadLengthMeters * FeetPerMeter() / 2;
				bottom = std::min(dev.roadStartAltitudeMSL, dev.roadEndAltitudeMSL) - dev.altitudeMSL - 32;
				top = std::max(dev.roadStartAltitudeMSL, dev.roadEndAltitudeMSL) - dev.altitudeMSL + 32;
			}
			else if(dev.industryId == 129)
			{
				width = length = dev.biodomeRadiusMeters * FeetPerMeter() + AuLegacyBd::Biodome::RingHalfWidth;
				top = AuLegacyBd::Biodome::RoofHeight(dev.biodomeRadiusMeters * FeetPerMeter(), 0);
			}
			// Authored rooms can extend beyond the industry's nominal site. Read
			// their boundaries, not rasterized floors, resource meshes or BVHs.
			if(const auto design = dev.Blueprint())
			{
				for(const auto& room : design->rooms)
				{
					if(!dev.constructed ? room.deck != 0 : (room.deck < dev.minimumDeck || room.deck > dev.maximumDeck + 1)) continue;
					const QRectF bounds = AuLegacyShip::RoomBoundary(room).boundingRect();
					width = std::max(width, std::max(std::abs(bounds.left()), std::abs(bounds.right())));
					length = std::max(length, std::max(std::abs(bounds.top()), std::abs(bounds.bottom())));
					top = std::max(top, room.deck * AuLegacyBd::DeckHeight
						+ std::hypot(bounds.width(), bounds.height()) / 6);
				}
				for(const auto& detail : design->details)
				{
					if(detail.deck < dev.minimumDeck || detail.deck > dev.maximumDeck + 1) continue;
					const auto point = AuLegacyShip::DecodePoint(detail.packedXY);
					// The cold proxy deliberately includes space around equipment;
					// it is replaced by the shared triangle solver after publication.
					width = std::max(width, std::abs(point.x()) + 64);
					length = std::max(length, std::abs(point.y()) + 64);
					top = std::max(top, detail.deck * AuLegacyBd::DeckHeight + 64);
					bottom = std::min(bottom, detail.deck * AuLegacyBd::DeckHeight - 64);
				}
			}
			const double padding = AuLegacyShip::CoordinateSpacing;
			// Include curved road/dome projections below their tangent plane.
			if(dev.industryId == 2 || dev.industryId == 129) bottom -= 2 * (width + length);
			AuBox box(AuPoint(-width-padding, -length-padding, bottom-padding),
				AuPoint(width+padding, length+padding, top+padding));
			box.Transform(proxy.placement); box.GetMinMax(proxy.minimum, proxy.maximum);
			collisionMinimum = collisionProxies.isEmpty() ? proxy.minimum : collisionMinimum.Min(proxy.minimum);
			collisionMaximum = collisionProxies.isEmpty() ? proxy.maximum : collisionMaximum.Max(proxy.maximum);
			collisionProxyIndex.insert(dev.id, collisionProxies.size());
			collisionProxies.append(proxy);
		}
	}

	bool CollisionInRange(const DaLegacyCity& city, const DaWorldLL& world,
		const AuPoint& from, const AuPoint& to, double reach)
	{
		EnsureCollisionBounds(city, world);
		if(collisionProxies.isEmpty()) return false;
		const AuPoint margin(reach, reach, reach);
		double fraction; AuPoint normal;
		if(!SweepCityBounds(from, to, collisionMinimum-margin, collisionMaximum+margin, fraction, normal)) return false;
		for(const auto& proxy : collisionProxies)
			if(SweepCityBounds(from, to, proxy.minimum-margin, proxy.maximum+margin, fraction, normal)) return true;
		return false;
	}

	const Building* CurrentBuilding(const CollisionProxy& proxy) const
	{
		const auto found = buildingIndex.constFind(proxy.state.id);
		if(found == buildingIndex.cend()) return nullptr;
		const auto& building = buildings.at(found.value());
		return SameBuildingGeometry(building.state, proxy.state) ? &building : nullptr;
	}

	bool CurrentCollision(const Building& building) const
	{
		const auto found = collisionProxyIndex.constFind(building.state.id);
		return found != collisionProxyIndex.cend()
			&& SameBuildingGeometry(building.state, collisionProxies.at(found.value()).state);
	}

	bool ColdCollision(const AuPoint& from, const AuPoint& to, const AuBox& body,
		AuPoint& hit, AuPoint& normal)
	{
		AuPoint bodyMinimum, bodyMaximum; body.GetMinMax(bodyMinimum, bodyMaximum);
		double closest = 2; bool blocked = false;
		for(const auto& proxy : collisionProxies)
		{
			if(CurrentBuilding(proxy)) continue;
			double fraction; AuPoint candidateNormal;
			if(!SweepCityBounds(from, to, proxy.minimum-bodyMaximum, proxy.maximum-bodyMinimum,
				fraction, candidateNormal) || candidateNormal.IsZero() || fraction >= closest) continue;
			// Preserve an actor spawned inside a cold envelope: do not push it
			// out or stop all movement while its actual room is being prepared.
			closest = fraction; normal = candidateNormal; blocked = true;
		}
		if(blocked)
		{
			const double skin = (to-from).Length() > 1e-12 ? .01 / (to-from).Length() : 0;
			hit = from + (to-from) * std::max(0.0, closest-skin);
		}
		return blocked;
	}
	double AdjustTerrain(const DaWorldLL& world, double altitudeMSL, const AuGlobeLL& ll,
		int& levelSites, bool& hideRocks, int& hideGrass, bool& hideShrubs,
		bool& hideTrees, WORLDTEX_TYPE& pavementType, const CropSelections* crops = nullptr,
		COMMODITYID* farmShrub = nullptr, COMMODITYID* orchardTree = nullptr) const;
	bool PavementEdgeDistance(const DaWorldLL& world, const AuGlobeLL& ll, float& dist) const;

	// The old world's development lookup excluded distant sites before
	// InBuildingSite. A tangent-plane projection alone also hits antipodes.
	static bool SiteInRange(const Site& site, const AuPoint& worldLocation)
	{
		const double range = 2 * (site.radius + 32.8084);
		return worldLocation.Distance2(site.placement.Translation()) <= range * range;
	}

	int BuildSiteNode(int first, int count)
	{
		SiteNode node; node.first = first; node.count = count;
		for(int i = first; i < first + count; ++i)
		{
			const Site& site = sites.at(siteOrder.at(i));
			// Enclose SiteInRange's sphere, with rounding room for large ring
			// coordinates. The original exact range test still follows lookup.
			const double range = 2 * (site.radius + 32.8084) + 1;
			const AuPoint reach(range, range, range), center = site.placement.Translation();
			node.minimum = i == first ? center - reach : node.minimum.Min(center - reach);
			node.maximum = i == first ? center + reach : node.maximum.Max(center + reach);
		}
		const int id = siteNodes.size(); siteNodes.append(node);
		if(count <= 8) return id;
		const AuPoint span = node.maximum - node.minimum;
		const int axis = span.x >= span.y && span.x >= span.z ? 0 : span.y >= span.z ? 1 : 2;
		const int middle = first + count / 2;
		std::nth_element(siteOrder.begin() + first, siteOrder.begin() + middle, siteOrder.begin() + first + count,
			[this, axis](int a, int b) {
				const AuPoint ca = sites.at(a).placement.Translation(), cb = sites.at(b).placement.Translation();
				return axis == 0 ? ca.x < cb.x : axis == 1 ? ca.y < cb.y : ca.z < cb.z;
			});
		const int left = BuildSiteNode(first, middle - first);
		const int right = BuildSiteNode(middle, first + count - middle);
		siteNodes[id].left = left; siteNodes[id].right = right; siteNodes[id].count = 0;
		return id;
	}

	void BuildSiteIndex()
	{
		siteOrder.resize(sites.size()); siteNodes.clear();
		for(int i = 0; i < sites.size(); ++i)
		{
			siteOrder[i] = i;
			const double altitude = sites.at(i).state.altitudeMSL;
			minimumSiteAltitude = i ? std::min(minimumSiteAltitude, altitude) : altitude;
			maximumSiteAltitude = i ? std::max(maximumSiteAltitude, altitude) : altitude;
		}
		if(!sites.isEmpty()) BuildSiteNode(0, sites.size());
	}

	void FindSiteNode(int id, const AuPoint& minimum, const AuPoint& maximum, QVector<int>& candidates) const
	{
		const SiteNode& node = siteNodes[id];
		if(node.maximum.x < minimum.x || node.minimum.x > maximum.x
			|| node.maximum.y < minimum.y || node.minimum.y > maximum.y
			|| node.maximum.z < minimum.z || node.minimum.z > maximum.z) return;
		if(node.count)
		{
			for(int i = node.first; i < node.first + node.count; ++i) candidates.append(siteOrder[i]);
			return;
		}
		FindSiteNode(node.left, minimum, maximum, candidates);
		FindSiteNode(node.right, minimum, maximum, candidates);
	}

	QVector<int> NearbySites(const DaWorldLL& world, const AuGlobeLL& ll) const
	{
		QVector<int> candidates;
		if(siteNodes.isEmpty())
		{
			// A copied site snapshot can be sampled before its index is built.
			for(int i = 0; i < sites.size(); ++i) candidates.append(i);
			return candidates;
		}
		// At fixed longitude/latitude, globe and ring projections vary linearly
		// with altitude. Enclose the whole segment so sites at differing heights
		// cannot be rejected using a sea-level or incoming-terrain sample.
		const AuPoint first = world.LocOfLL(ll, minimumSiteAltitude);
		const AuPoint last = world.LocOfLL(ll, maximumSiteAltitude);
		FindSiteNode(0, first.Min(last), first.Max(last), candidates);
		// Altitude blending and pavement ownership depend on authored site order.
		std::sort(candidates.begin(), candidates.end());
		return candidates;
	}

	// DpGlobeRoad::AdjustAltMSL, 0x652140. Returns the squared distance from 'll'
	// to the closest point of a road site's segment, clamped to the end points,
	// at the road 'grade' there. 'fraction' is unclamped along the segment.
	static float RoadDistance2(const Site& site, const DaWorldLL& world, const AuGlobeLL& ll, float& fraction, float& grade)
	{
		const auto& dev = site.state;
		const AuGlobeLLF closest = ll.ToLLF().CoordOnSegment(site.roadStart, site.roadEnd, &fraction, world.LLShape());
		grade = float(dev.roadStartAltitudeMSL + (dev.roadEndAltitudeMSL - dev.roadStartAltitudeMSL)
			* qBound(0.f, fraction, 1.f));
		const AuGlobeLLF segmentLL = fraction <= 0 ? site.roadStart : fraction >= 1 ? site.roadEnd : closest;
		return float(world.LocOfLL(ll, grade).Distance2(world.LocOfLL(segmentLL, grade)));
	}

	// Original pavement index a road site paints, or WORLDTEX_Count for none.
	static WORLDTEX_TYPE RoadPavementType(const AuLegacyCity::Development& dev)
	{
		if(!dev.constructed) return WORLDTEX_TYPE(0);
		if(dev.constructionProcessId == 2) return WORLDTEX_TYPE(6);
		if(dev.constructionProcessId == 3) return WORLDTEX_TYPE(4);
		if(dev.constructionProcessId == 4) return WORLDTEX_TYPE(3);
		if(dev.constructionProcessId == 7) return WORLDTEX_TYPE(2);
		return WORLDTEX_Count;
	}

	void EnsureSites(const DaLegacyCity& city, const DaWorldLL& world)
	{
		QReadLocker stateLock(&city.m_CityLock);
		EnsureSites(city.m_City.developments, city.m_CityRevision, world);
	}

	void EnsureSites(const QVector<AuLegacyCity::Development>& developments, quint64 currentRevision, const DaWorldLL& world)
	{
		if(siteWorld == &world && siteRevision == currentRevision) return;
		siteRevision = currentRevision;
		if(siteWorld == &world && SameTerrainSites(siteState, developments)) return;
		siteWorld = &world;
		siteState = developments;
		sites.clear();
		if(const auto* catalogue = AuLegacyCityCatalogue::BuiltIn())
			for(const auto& dev : siteState)
			{
				if(dev.industryId==129) continue; // DpBldBiodome::AdjustAltMSL is a no-op.
				const double radius = TerrainLevelRadius(dev.industryId, *catalogue, dev.constructionProcessId);
				if(radius < 0) continue;
				Site site; site.state = dev;
				site.radius = float(radius) + 2.828427f; // InBuildingSite 0x5a0c90.
				site.halfWidth = dev.industryId == 2 ? dev.roadWidthMeters * FeetPerMeter()/2+8 : site.radius;
				site.halfLength = dev.industryId == 2 ? dev.roadLengthMeters * FeetPerMeter()/2 : site.radius;
				site.radius = qMax(site.halfWidth,site.halfLength);
				if(dev.industryId == 30 || dev.industryId == 32)
					if(const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId))
						site.radius = qMax(site.radius, float(recipe->buildRadius * FeetPerMeter()));
				world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL),
					dev.facingRadians, nullptr, AuPoint(), site.placement);
				site.inverse = site.placement.Inverse();
				if(dev.industryId == 2)
				{
					world.LLOfLoc(site.roadStart, site.placement.Project(AuPoint(0, -site.halfLength, 0)));
					world.LLOfLoc(site.roadEnd, site.placement.Project(AuPoint(0, site.halfLength, 0)));
				}
				sites.append(site);
			}
		BuildSiteIndex();
		++terrainRevision;
	}

	void Ensure(const DaLegacyCity& city, bool collisionDemand = false)
	{
		const auto* world=dynamic_cast<const DaWorldLL*>(city.Parent());
		const bool prepareRender = asynchronous && !collisionDemand;
		// Dome completion/removal in another city must invalidate this city's
		// frames too. Snapshot worlds/cities before taking the city state lock.
		const auto domes = asynchronous && world ? AuLegacyCity::CompletedBiodomes(*world) : QVector<AuLegacyCity::Development>();
		const int pressure = asynchronous && world ? AuLegacyCity::EnclosureNeeded(*world, city.Location()) : 0;
		const bool enclosureChanged = enclosure != pressure || !SameTerrainSites(geometryDomes, domes);
		QVector<AuLegacyCity::Development> developments;
		{
			QReadLocker stateLock(&city.m_CityLock);
			// Terrain and geometry must describe the same state even if a network
			// update arrives while this snapshot is being taken.
			if(world) EnsureSites(city.m_City.developments, city.m_CityRevision, *world);
			if(!enclosureChanged && sourceRevision == city.m_CityRevision && ((builtRevision == requestedRevision
				&& (!prepareRender || builtRenderRevision == requestedRevision))
				|| (job && !job->finished.load(std::memory_order_acquire)))) return;
			developments = city.m_City.developments;
			if(enclosureChanged || sourceRevision != city.m_CityRevision)
			{
				sourceRevision = city.m_CityRevision;
				if(enclosureChanged || !requestedRevision || geometryEmpire != city.m_City.controllingEmpire
					|| !SameGeometry(geometryState, developments))
				{
					geometryState = developments; geometryEmpire = city.m_City.controllingEmpire;
					geometryDomes = domes; enclosure = pressure;
					++requestedRevision;
					if(job) job->cancelled.store(true, std::memory_order_release);
				}
			}
		}
		// Movement, environment and path validation poll immutable worker output,
		// independently of graphics. Retain immediate authority service/spawn
		// semantics for callers which are not collision queries.
		if(asynchronous || collisionDemand || job)
		{
			// Poll only. A job owns its snapshots and outlives a departing city;
			// neither render nor environment/collision queries wait for it.
			if(job && job->finished.load(std::memory_order_acquire))
			{
				if(job->revision == requestedRevision && job->succeeded
					&& !job->cancelled.load(std::memory_order_acquire))
				{
					buildings.swap(job->result); builtRevision = requestedRevision; ++revision;
					buildingIndex.clear();
					for(int i = 0; i < buildings.size(); ++i) buildingIndex.insert(buildings.at(i).state.id, i);
					builtRenderRevision = job->prepareRender ? requestedRevision : 0;
				}
				// Reclaim obsolete meshes/BVHs on a worker too. Transfer the last
				// runtime reference before scheduling, so cleanup cannot race ahead
				// and leave the render thread doing the final deletion.
				auto* retire = new RetireTask;
				retire->job.swap(job);
				CityCollisionPool().start(retire, -1);
			}
			if((!prepareRender || asyncBuildAllowed) && !job
				&& (builtRevision != requestedRevision || (prepareRender && builtRenderRevision != requestedRevision)))
			{
				job.reset(new Job);
				job->prepareRender = prepareRender;
				job->revision = requestedRevision; job->developments = developments;
				job->domes = domes; job->enclosure = pressure;
				job->previous = buildings; job->sites = sites;
				if(world) job->worldId = world->Id();
				if(prepareRender) QThreadPool::globalInstance()->start(new BuildTask(job), 0);
				else CityCollisionPool().start(new BuildTask(job), 0);
			}
		}
		else if(builtRevision != requestedRevision)
		{
			const auto previous = buildings;
			Build(developments, world, previous, nullptr, false, pressure, domes);
			buildingIndex.clear();
			for(int i = 0; i < buildings.size(); ++i) buildingIndex.insert(buildings.at(i).state.id, i);
			builtRevision = requestedRevision; ++revision;
		}
		QHash<quint32, const AuLegacyCity::Development*> latest;
		for(const auto& dev : developments) latest.insert(dev.id, &dev);
		for(auto& building : buildings)
		{
			const auto found = latest.constFind(building.state.id);
			if(found != latest.cend() && SameBuildingGeometry(building.state, **found)) building.state = **found;
		}
	}

	static void PackRenderVertices(AuModelTexFogVertexData& packed, const QVector<AuLegacyShip::Rendering::Vertex>& vertices,
		int first, int end, const QVector2D& inset, float shininess)
	{
		packed.normal.reserve((end - first) * 3);
		packed.position.reserve((end - first) * 3);
		packed.texCoordShine.reserve((end - first) * 3);
		for(int i = first; i + 2 < end; i += 3)
			// CPU collision uses CCW. The original renderer submits CW.
			for(int corner : {0, 2, 1})
			{
				const auto& vertex = vertices.at(i + corner);
				for(int axis = 0; axis < 3; ++axis)
				{
					packed.normal.append(vertex.normal[axis]);
					packed.position.append(vertex.position[axis]);
				}
				packed.texCoordShine.append(inset.x() + vertex.uv.x() * (1 - 2 * inset.x()));
				packed.texCoordShine.append(inset.y() + vertex.uv.y() * (1 - 2 * inset.y()));
				packed.texCoordShine.append(shininess);
			}
	}

	static QSharedPointer<const RenderData> PrepareRender(const Building& building,
		QHash<quint16, QImage>& atlases, QHash<QString, QImage>& textures)
	{
		QSharedPointer<RenderData> result(new RenderData);
		const quint16 material = building.state.materialId;
		const quint16 atlasMaterial = building.state.industryId == 2 && material == 23 ? 76 : material;
		for(const auto& batch : building.mesh.batches)
		{
			if(batch.collisionOnly || batch.empireFlag) continue;
			PreparedDraw prepared;
			prepared.draw.development = building.state.id;
			prepared.draw.turretId = batch.turretId;
			prepared.draw.twoSided = batch.twoSided; prepared.draw.interior = batch.interior;
			prepared.draw.exteriorGlass = batch.exteriorGlass;
			prepared.draw.depthOnly = batch.depthOnly;
			prepared.draw.castsShadow = batch.castsShadow;
			prepared.draw.windowEffect = batch.textureSlot == 39 ? 3
				: batch.exteriorGlass ? BuildingWindowEffect(building.state.industryId) : 0;
			prepared.draw.sealedBasement = batch.sealedBasement;
			prepared.draw.exteriorLens = batch.textureSlot == 37 ? 1 : batch.textureSlot == 38 ? 2 : 0;
			prepared.draw.tint = batch.tint; prepared.draw.selfIllumination = batch.selfIllumination;
			prepared.buildingAtlas = batch.textureFile.isEmpty() && batch.textureSlot >= 0;
			prepared.textureKey = QStringLiteral("legacy-city/%1/%2/%3").arg(material).arg(batch.textureSlot).arg(batch.textureFile);
			if(!textures.contains(prepared.textureKey))
			{
				QImage texture;
				if(!batch.textureFile.isEmpty()) texture.load(batch.textureFile);
				else if(batch.textureSlot < 0)
				{ texture = QImage(1, 1, QImage::Format_ARGB32); texture.fill(Qt::white); }
				else
				{
					if(!atlases.contains(atlasMaterial)) atlases.insert(atlasMaterial, QImage(AuLegacyBd::Geometry::MaterialAtlas(atlasMaterial)));
					texture = AuLegacyBd::Geometry::MaterialTile(atlases.value(atlasMaterial), batch.textureSlot);
				}
				textures.insert(prepared.textureKey, texture);
			}
			prepared.texture = textures.value(prepared.textureKey);
			const QVector2D inset = prepared.buildingAtlas ? AuLegacyBd::Geometry::TextureInset(batch.textureSlot) : QVector2D();
			// Bound each GL upload, including exceptionally large authored rooms.
			const int chunkVertices = 12288;
			for(int first = 0; first + 2 < batch.vertices.size(); first += chunkVertices)
			{
				PreparedDraw chunk = prepared;
				const int end = qMin(first + chunkVertices, batch.vertices.size());
				PackRenderVertices(chunk.vertices, batch.vertices, first, end, inset, batch.shininess);
				result->draws.append(std::move(chunk));
			}
		}
		const auto distant = AuLegacyBd::Geometry::BuildDistantExterior(building.mesh);
		if(!distant.isEmpty())
		{
			PackRenderVertices(result->distantVertices, distant, 0, distant.size(), QVector2D(), 0);
			QColor color(155, 145, 133);
			const auto tile = AuLegacyBd::Geometry::TextureTile(13);
			const auto atlas = atlases.constFind(atlasMaterial);
			if(atlas != atlases.cend() && atlas->rect().contains(tile))
			{
				int red = 0, green = 0, blue = 0;
				for(int y : {1, 3, 5, 7}) for(int x : {1, 3, 5, 7})
				{
					const QRgb texel = atlas->pixel(tile.x() + x * tile.width() / 8, tile.y() + y * tile.height() / 8);
					red += qRed(texel); green += qGreen(texel); blue += qBlue(texel);
				}
				color = QColor(red / 16, green / 16, blue / 16);
			}
			result->distantColor = QVector4D(color.redF(), color.greenF(), color.blueF(), 1);
		}
		return result;
	}

	void AppendEnclosure(Building& building, const QVector<AuLegacyCity::Development>& developments,
		const DaWorldLL& world, int pressure, const QVector<AuLegacyCity::Development>& domes)
	{
		using namespace AuLegacyBd::Geometry;
		const auto eligible = [&](const AuLegacyCity::Development& site) {
			if(!site.constructed || site.demolished || site.IsDestroyed()) return false;
			return site.industryId == 2 ? site.constructionProcessId == 7 && site.components.isEmpty()
				: pressure && site.industryId != 129 && !AuLegacyCity::InsideBiodome(world, site.location, domes);
		};
		const auto& dev = building.state;
		if(!eligible(dev)) return;
		const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
		if(!catalogue) return;
		AuMatrix4x4 placement;
		world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL), dev.facingRadians,
			nullptr, AuPoint(), placement);
		const auto footprint = [&](const AuLegacyCity::Development& site) {
			EnclosureSite result; result.owner = site.id;
			const auto* recipe = catalogue->ConstructionProcess(AuLegacyCity::ConstructionProcessId(site.constructionProcessId));
			if(!recipe) return result;
			const double margin = site.industryId == 2 ? 16.4041994750656 : 1.64041994750656;
			const double x = (site.industryId == 2 ? site.roadWidthMeters * .5 : recipe->buildRadius) * FeetPerMeter() + margin;
			const double y = (site.industryId == 2 ? site.roadLengthMeters * .5 : recipe->buildRadius) * FeetPerMeter() + margin;
			AuMatrix4x4 sitePlacement;
			world.BuildingConstructionTransform(world.LocOfLL(site.location, site.altitudeMSL), site.facingRadians,
				nullptr, AuPoint(), sitePlacement);
			const auto toLocal = placement.Inverse() * sitePlacement;
			for(const auto& point : {AuPoint(-x, -y, 0), AuPoint(-x, y, 0), AuPoint(x, y, 0), AuPoint(x, -y, 0)})
			{
				const auto local = toLocal.Project(point); result.boundary.append(QPointF(local.x, local.y));
			}
			return result;
		};
		EnclosureOptions options; options.site = footprint(dev);
		options.road = dev.industryId == 2; options.undersea = pressure == 2;
		options.roofHeight = qMax(48, (MaximumDesignDeck(dev.industryId, dev.materialId) + 3) * 8);
		const auto reach = [catalogue](const AuLegacyCity::Development& site) {
			if(site.industryId == 2) return std::hypot(site.roadWidthMeters * .5 + 5, site.roadLengthMeters * .5 + 5) * FeetPerMeter();
			const auto* recipe = catalogue->ConstructionProcess(AuLegacyCity::ConstructionProcessId(site.constructionProcessId));
			return recipe ? std::sqrt(2.0) * (recipe->buildRadius + .5) * FeetPerMeter() : 0.0;
		};
		for(const auto& other : developments)
		{
			if(other.id == dev.id || !eligible(other)) continue;
			// Avoid projecting the opposite side of a curved world into this site.
			const double range = 2 * (reach(dev) + reach(other));
			if(world.LocOfLL(dev.location, dev.altitudeMSL).Distance2(world.LocOfLL(other.location, other.altitudeMSL)) > range * range) continue;
			options.neighbors.append(footprint(other));
		}
		const auto grade = [&dev](const QPointF& xy) {
			return dev.industryId == 2 ? dev.roadStartAltitudeMSL - dev.altitudeMSL
				+ (dev.roadEndAltitudeMSL - dev.roadStartAltitudeMSL)
				* qBound(0.0, xy.y() / ((dev.roadLengthMeters + 10) * FeetPerMeter()) + .5, 1.0) : 0.0;
		};
		options.project = [&world, &dev, placement, grade](const QPointF& xy, double height) {
			AuGlobeLL ll;
			if(!world.LLOfLoc(ll, placement.Project(AuPoint(xy.x(), xy.y(), 0)))) return QVector3D();
			const auto p = placement.UnProject(world.LocOfLL(ll, dev.altitudeMSL + grade(xy) + height));
			return QVector3D(float(p.x), float(p.y), float(p.z));
		};
		options.altitude = [&dev, grade](const QPointF& xy) { return dev.altitudeMSL + grade(xy); };
		options.terrain = [this, &world, &dev, placement, grade](const QPointF& xy) {
			AuGlobeLL ll;
			if(!world.LLOfLoc(ll, placement.Project(AuPoint(xy.x(), xy.y(), 0)))) return 0.0;
			WORLDTEX_TYPE pavement = WORLDTEX_Count; AuTime newest;
			double altitude = world.VirginTerrainAltitudeMSL(ll, pavement, newest);
			int leveled = 0, grass = 0; bool rocks = false, shrubs = false, trees = false;
			if(pavement == WORLDTEX_Count) altitude = AdjustTerrain(world, altitude, ll, leveled, rocks, grass, shrubs, trees, pavement);
			return altitude - dev.altitudeMSL - grade(xy);
		};
		auto frame = BuildEnclosure(options);
		if(frame.batches.isEmpty()) return;
		const bool empty = building.mesh.batches.isEmpty();
		for(int axis = 0; axis < 3; ++axis)
		{
			building.mesh.minimum[axis] = empty ? frame.minimum[axis] : qMin(building.mesh.minimum[axis], frame.minimum[axis]);
			building.mesh.maximum[axis] = empty ? frame.maximum[axis] : qMax(building.mesh.maximum[axis], frame.maximum[axis]);
		}
		building.mesh.batches += frame.batches; building.mesh.warnings += frame.warnings;
	}

	void Build(const QVector<AuLegacyCity::Development>& developments, const DaWorldLL* world,
		const QVector<Building>& previous, const std::atomic<bool>* cancelled, bool prepareRender,
		int pressure, const QVector<AuLegacyCity::Development>& domes)
	{
		QHash<quint32, const Building*> old;
		QVector<AuLegacyCity::Development> oldStates;
		for(const auto& building : previous) { old.insert(building.state.id, &building); oldStates.append(building.state); }
		const bool reuseTerrainGeometry = SameTerrainSites(oldStates, developments);
		const bool hasEnclosures = prepareRender && (pressure || std::any_of(developments.cbegin(), developments.cend(),
			[](const AuLegacyCity::Development& dev) { return dev.industryId == 2 && dev.constructionProcessId == 7; }));
		QByteArray enclosureKey; QDataStream enclosureStream(&enclosureKey, QIODevice::WriteOnly);
		enclosureStream.setVersion(QDataStream::Qt_4_1); enclosureStream << qint32(pressure);
		for(const auto& dome : domes) enclosureStream << dome.location << dome.altitudeMSL << dome.biodomeRadiusMeters;
		QHash<quint16, QImage> atlases;
		QHash<QString, QImage> textures;
		buildings.clear();
		for(const auto& dev : developments)
		{
			if(cancelled && cancelled->load(std::memory_order_acquire)) return;
			const auto found = old.constFind(dev.id);
			if(found != old.cend() && SameBuildingGeometry((*found)->state, dev)
				&& (*found)->enclosureKey == enclosureKey && (!hasEnclosures || reuseTerrainGeometry)
				&& ((dev.industryId != 129 && dev.industryId != 2) || reuseTerrainGeometry)
				&& (!prepareRender || (*found)->render || !hasEnclosures))
			{
				Building building = **found; building.state = dev;
				if(prepareRender && !building.render) building.render = PrepareRender(building, atlases, textures);
				buildings.append(std::move(building)); continue;
			}
			const auto design = dev.Blueprint();
			if(!design && dev.designId) continue; // Loader rejects unknown authored designs.
			Building building;
			building.state = dev;
			building.enclosureKey = enclosureKey;
			if(design && dev.constructed && !dev.demolished && !dev.IsDestroyed()) building.stations = BuildingStations(*design, dev);
			AuLegacyBd::Geometry::Options options;
			options.minimumDeck = dev.minimumDeck; options.maximumDeck = dev.maximumDeck;
			options.materialCommodity = dev.materialId; options.constructed = dev.constructed;
			AuLegacyBd::Geometry::RoadFixtureHeight roadFixtureHeight;
			if(world && dev.industryId==2)
			{
				AuMatrix4x4 placement;
				world->BuildingConstructionTransform(world->LocOfLL(dev.location,dev.altitudeMSL),dev.facingRadians,nullptr,AuPoint(),placement);
				roadFixtureHeight=[this,world,placement,dev](const QVector3D& p) {
					using AuLegacyBd::Geometry::RoadFixtureGround;
					AuGlobeLL ll; if(!world->LLOfLoc(ll,placement.Project(Point(p)))) return RoadFixtureGround(p.z(),p.z());
					WORLDTEX_TYPE pavement=WORLDTEX_Count; AuTime newest;
					double altitude=world->VirginTerrainAltitudeMSL(ll,pavement,newest);
					int leveled=0,grass=0; bool rocks=false,shrubs=false,trees=false;
					// Use this job's site snapshot; querying the live city through
					// TerrainAltitudeMSL would recursively acquire the runtime lock.
					if(pavement==WORLDTEX_Count) altitude=AdjustTerrain(*world,altitude,ll,leveled,rocks,grass,shrubs,trees,pavement);
					// Bury the support ten feet below the sampled surface to cover
					// terrain interpolation at site edges; keep lamps at surface height.
					return RoadFixtureGround(altitude-dev.altitudeMSL, altitude-dev.altitudeMSL-10);
				};
			}
			building.mesh = dev.IsDestroyed() ? AuLegacyBd::Geometry::Mesh() : design ? AuLegacyBd::Geometry::Build(*design, options)
				: AuLegacyBd::Geometry::BuildProcedural(dev,roadFixtureHeight);
			if(world && dev.industryId==129)
			{
				AuMatrix4x4 placement;
				world->BuildingConstructionTransform(world->LocOfLL(dev.location,dev.altitudeMSL),dev.facingRadians,nullptr,AuPoint(),placement);
				const auto project=[world,placement,dev](const QVector3D& p,double height) {
					AuGlobeLL ll;
					if(!world->LLOfLoc(ll,placement.Project(Point(p)))) return QVector3D(p.x(),p.y(),float(height));
					const AuPoint result=placement.UnProject(world->LocOfLL(ll,dev.altitudeMSL+height));
					return QVector3D(float(result.x),float(result.y),float(result.z));
				};
				const auto terrain=[this,world,placement,dev](const QVector3D& p) {
					AuGlobeLL ll; if(!world->LLOfLoc(ll,placement.Project(Point(p)))) return 0.0;
					WORLDTEX_TYPE pavement=WORLDTEX_Count; AuTime newest;
					double altitude=world->VirginTerrainAltitudeMSL(ll,pavement,newest);
					int leveled=0,grass=0; bool rocks=false,shrubs=false,trees=false;
					if(pavement==WORLDTEX_Count) altitude=AdjustTerrain(*world,altitude,ll,leveled,rocks,grass,shrubs,trees,pavement);
					return altitude-dev.altitudeMSL;
				};
				building.mesh=AuLegacyBd::Biodome::Build(dev,project,terrain);
			}
			if(world && dev.industryId==2)
			{
				AuMatrix4x4 placement;
				world->BuildingConstructionTransform(world->LocOfLL(dev.location,dev.altitudeMSL),dev.facingRadians,nullptr,AuPoint(),placement);
				bool first=true;
				for(auto& batch : building.mesh.batches) for(auto& vertex : batch.vertices)
				{
					AuGlobeLL ll;
					if(world->LLOfLoc(ll,placement.Project(Point(vertex.position))))
					{
						const AuPoint corrected=placement.UnProject(world->LocOfLL(ll,dev.altitudeMSL+vertex.position.z()));
						vertex.position=QVector3D(float(corrected.x),float(corrected.y),float(corrected.z));
					}
					if(first) { building.mesh.minimum=building.mesh.maximum=vertex.position; first=false; }
					else for(int axis=0;axis<3;++axis)
					{ building.mesh.minimum[axis]=qMin(building.mesh.minimum[axis],vertex.position[axis]); building.mesh.maximum[axis]=qMax(building.mesh.maximum[axis],vertex.position[axis]); }
				}
				for(auto& light : building.mesh.exteriorLights)
				{
					AuGlobeLL ll;
					if(world->LLOfLoc(ll, placement.Project(Point(light.position))))
					{
						const AuPoint corrected = placement.UnProject(world->LocOfLL(ll, dev.altitudeMSL + light.position.z()));
						light.position = QVector3D(float(corrected.x), float(corrected.y), float(corrected.z));
					}
				}
			}
			// ConstructedDecks 0x59cb20 returns false for a destroyed site;
			// RenderExterior 0x5b2110 consequently emits no triangles in 2016.
			if(dev.demolished || dev.IsDestroyed()) building.mesh = AuLegacyBd::Geometry::Mesh();
			if(dev.industryId == 2)
			{
				building.mesh.minimum.setX(qMin(building.mesh.minimum.x(),float(-dev.roadWidthMeters*FeetPerMeter()/2)));
				building.mesh.minimum.setY(qMin(building.mesh.minimum.y(),float(-dev.roadLengthMeters*FeetPerMeter()/2)));
				building.mesh.maximum.setX(qMax(building.mesh.maximum.x(),float(dev.roadWidthMeters*FeetPerMeter()/2)));
				building.mesh.maximum.setY(qMax(building.mesh.maximum.y(),float(dev.roadLengthMeters*FeetPerMeter()/2)));
			}
			if(design && dev.constructed && !dev.IsDestroyed())
				if(const auto* catalogue = AuLegacyCityCatalogue::BuiltIn())
				{
					AuLegacyBd::Paths::Options pathOptions;
					pathOptions.minimumDeck = dev.minimumDeck; pathOptions.maximumDeck = dev.maximumDeck;
					pathOptions.siteRadius = TerrainLevelRadius(dev.industryId, *catalogue) + AuLegacyShip::CoordinateSpacing;
					QString error;
					if(!building.paths.Build(*design, pathOptions, error)) building.mesh.warnings.append(error);
				}
			if(prepareRender && world && !dev.IsDestroyed()) AppendEnclosure(building, developments, *world, pressure, domes);
			// DpBuilding::SiteRadius 0xfd830 uses the construction radius, including a 10 m margin.
			// Also cover custom geometry that extends past the nominal site.
			const auto* recipe = ConstructionRecipe(dev.industryId, dev.constructionProcessId);
			const double siteRadius = (recipe ? recipe->buildRadius * FeetPerMeter() / .7071 : 0.) + 10 * FeetPerMeter();
			const QVector3D minimum = building.mesh.minimum, maximum = building.mesh.maximum;
			const AuPoint extent(qMax(std::abs(minimum.x()), std::abs(maximum.x())),
				qMax(std::abs(minimum.y()), std::abs(maximum.y())), qMax(std::abs(minimum.z()), std::abs(maximum.z())));
			building.viewRadius = qMax(siteRadius, extent.Length());
			AuLegacyShip::Rendering::Mesh collisionMesh;
			for(const auto& batch : building.mesh.batches)
			{
				// Original building doorways and hatches are always open. Their
				// textured frame quads must never become solid collision panels.
				if(batch.doorId || batch.empireFlag || batch.depthOnly || batch.noCollision) continue;
				// Match legacy spacecraft: collide with the smooth walking
				// supports, leaving individual rendered risers/treads visual only.
				if(batch.stairs && !batch.collisionOnly) continue;
				AuLegacyShip::Rendering::Batch imported;
				imported.vertices = batch.vertices;
				imported.equipment = batch.equipment;
				imported.material = batch.stairs ? AuLegacyShip::Rendering::Material::StairTread
					: AuLegacyShip::Rendering::Material::HullWall;
				collisionMesh.batches.append(imported);
			}
			building.collision.reset(new AuLegacyScGeometry::CollisionWorld(collisionMesh));
			AuLegacyShip::Rendering::Mesh sightMesh;
			for(const auto& batch : building.mesh.batches)
			{
				// Sight uses visible triangles; walking ramps are movement proxies.
				if(batch.collisionOnly || batch.doorId || batch.empireFlag || batch.depthOnly || batch.enclosure) continue;
				AuLegacyShip::Rendering::Batch imported;
				imported.vertices = batch.vertices;
				imported.equipment = false;
				imported.material = AuLegacyShip::Rendering::Material::HullWall;
				sightMesh.batches.append(imported);
			}
			building.sight.reset(new AuLegacyScGeometry::CollisionWorld(sightMesh));
			if(prepareRender) building.render = PrepareRender(building, atlases, textures);
			buildings.append(std::move(building));
		}
	}

	void DeleteDraw(AuAtomRenderInfo& ari, const AuId& id)
	{
		if(ari.re) for(const auto& console : consoles) console->DeleteDeviceObjects(*ari.re);
		consoles.clear();
		for(auto& batch : drawBatches) if(batch.vao.VAO()) batch.vao.DeleteGL();
		for(auto& distant : distantDraws) if(distant.vao.VAO()) distant.vao.DeleteGL();
		distantDraws.clear();
		for(auto& upload : uploads) for(auto& batch : upload.draws) if(batch.vao.VAO()) batch.vao.DeleteGL();
		for(auto& flag : flagDraws) if(flag.vao.VAO()) flag.vao.DeleteGL();
		flagDraws.clear();
		if(navBeaconVAO.VAO()) navBeaconVAO.DeleteGL();
		drawBatches.clear(); drawnModels.clear(); uploads.clear(); drawRevision = 0;
		if(ari.re) ari.re->DeleteTextures(id.GetID());
	}

	void UploadDraw(AuAtomRenderInfo& ari, const AuId& id)
	{
		if(drawRevision == revision && uploads.isEmpty()) return;
		QHash<quint32, QSharedPointer<const RenderData>> wanted;
		for(const auto& building : buildings) wanted.insert(building.state.id, building.render);
		// Retain the old VAOs while a replacement uploads. Discard only removed
		// developments and obsolete partial uploads; textures are shared by key.
		for(auto it = uploads.begin(); it != uploads.end(); )
			if(!wanted.contains(it.key()) || wanted.value(it.key()) != it->source)
			{
				for(auto& batch : it->draws) if(batch.vao.VAO()) batch.vao.DeleteGL();
				it = uploads.erase(it);
			}
			else ++it;
		for(int i = drawBatches.size() - 1; i >= 0; --i)
			if(!wanted.contains(drawBatches[i].development))
			{
				if(drawBatches[i].vao.VAO()) drawBatches[i].vao.DeleteGL();
				drawBatches.removeAt(i);
			}
		for(auto it = drawnModels.begin(); it != drawnModels.end(); )
			if(!wanted.contains(it.key())) it = drawnModels.erase(it); else ++it;
		for(auto it = distantDraws.begin(); it != distantDraws.end(); )
			if(!wanted.contains(it.key()))
			{
				it->vao.DeleteGL();
				it = distantDraws.erase(it);
			}
			else ++it;

		QElapsedTimer& budget = ari.mm.LegacyUploadBudget();
		for(const auto& building : buildings)
		{
			const auto source = building.render;
			if(!source || drawnModels.value(building.state.id) == source) continue;
			if(!budget.isValid()) budget.start();
			if(budget.nsecsElapsed() >= 4000000) return;
			auto& upload = uploads[building.state.id];
			upload.source = source;
			while(upload.next < source->draws.size())
			{
				if(budget.nsecsElapsed() >= 4000000) return;
				const auto& prepared = source->draws[upload.next];
				DrawBatch draw = prepared.draw;
				draw.texture = ari.re->UseTexture(id.GetID(), prepared.textureKey);
				if(!draw.texture)
				{
					// Keep atlas texels crisp, with mipmaps for distant facade details.
					draw.texture = ari.re->CreateTextureFromBitmap(id.GetID(), prepared.textureKey,
						prepared.texture, prepared.buildingAtlas ? GL_NEAREST : GL_LINEAR,
						prepared.buildingAtlas ? GL_NEAREST : GL_LINEAR_MIPMAP_LINEAR, true);
					if(prepared.buildingAtlas) ari.re->SetTextureAnisotropy(draw.texture);
					if(budget.nsecsElapsed() >= 4000000) return;
				}
				draw.vao.CreateForModelTexFog(*ari.re, prepared.vertices, GL_STATIC_DRAW);
				upload.draws.append(draw); ++upload.next;
			}
			const quint32 development = building.state.id;
			if(!source->distantVertices.position.isEmpty() && budget.nsecsElapsed() >= 4000000) return;
			const auto previousDistant = distantDraws.find(development);
			if(previousDistant != distantDraws.end())
			{
				previousDistant->vao.DeleteGL();
				distantDraws.erase(previousDistant);
			}
			DistantDraw distant;
			distant.vao.CreateForModelTexFog(*ari.re, source->distantVertices, GL_STATIC_DRAW);
			if(distant.vao.VAO())
			{
				distant.color = source->distantColor;
				distantDraws.insert(development, distant);
			}
			for(int i = drawBatches.size() - 1; i >= 0; --i)
				if(drawBatches[i].development == building.state.id)
				{
					if(drawBatches[i].vao.VAO()) drawBatches[i].vao.DeleteGL();
					drawBatches.removeAt(i);
				}
			drawBatches += upload.draws;
			drawnModels.insert(building.state.id, source);
			uploads.remove(building.state.id);
			// Terrain masks follow visible interiors, as in the original VAO.
			std::stable_sort(drawBatches.begin(), drawBatches.end(),
				[](const DrawBatch& a, const DrawBatch& b) { return a.depthOnly < b.depthOnly; });
		}
		drawRevision = revision;
	}
};

void DaLegacyCity::Runtime::BuildTask::run()
{
	// Roads, biodomes and enclosure frames need world projection/terrain.
	// Clone it on the worker under the existing ether lifetime guard. No task
	// retains a live city, runtime or world pointer after that brief snapshot.
	bool needsWorld = job->enclosure != 0;
	for(const auto& dev : job->developments) needsWorld |= dev.industryId == 2 || dev.industryId == 129;
	AuEther ether("Legacy city geometry worker");
	DaWorldLL* world = nullptr;
	if(needsWorld && !job->cancelled.load(std::memory_order_acquire))
	{
		const AuEther& live = g_Au.LockEtheriumDelete();
		if(const auto* source = dynamic_cast<const DaWorldLL*>(live.FindNormalAtom(job->worldId)))
		{
			if(const auto* designer = source->FindParentDesignerInEnv()) ether.AddAtom(designer->Clone());
			world = static_cast<DaWorldLL*>(source->Clone());
			ether.AddAtom(world);
		}
		g_Au.UnlockEtheriumDelete();
	}
	if((!needsWorld || world) && !job->cancelled.load(std::memory_order_acquire))
	{
		Runtime result;
		result.sites = job->sites;
		result.BuildSiteIndex();
		result.Build(job->developments, world, job->previous, &job->cancelled, job->prepareRender, job->enclosure, job->domes);
		job->result.swap(result.buildings);
		job->succeeded = !job->cancelled.load(std::memory_order_acquire);
	}
	job->finished.store(true, std::memory_order_release);
}

void DaLegacyCity::Runtime::MinePostTask::run()
{
	// Terrain includes every city's site adjustments. Keep those sites in the
	// private world snapshot, just as the terrain/flora workers do.
	AuEther ether("Legacy mine post worker");
	DaWorldLL* world = nullptr;
	if(!job->cancelled.load(std::memory_order_acquire))
	{
		const AuEther& live = g_Au.LockEtheriumDelete();
		if(const auto* source = dynamic_cast<const DaWorldLL*>(live.FindNormalAtom(job->worldId)))
		{
			const auto* designer = source->FindParentDesignerInEnv();
			if(designer) ether.AddAtom(designer->Clone());
			world = static_cast<DaWorldLL*>(source->Clone());
			ether.AddAtom(world);
			if(designer) world->ChangePos(AuAtomPos(designer->Id(), AuPoint(), AuPoint()));
			DaAtomList children;
			source->ListNormalSubatoms(children);
			bool buildings = false;
			for(const DaAtom* child : children)
			{
				if(job->cancelled.load(std::memory_order_acquire)) break;
				const bool modernBuilding = dynamic_cast<const DaBd*>(child) != nullptr;
				if(modernBuilding || dynamic_cast<const DaLegacyCity*>(child)) ether.AddAtom(child->Clone());
				buildings |= modernBuilding;
			}
			if(buildings) world->BdAdded();
		}
		g_Au.UnlockEtheriumDelete();
	}
	if(world)
	{
		for(const auto& mine : job->mines)
		{
			if(job->cancelled.load(std::memory_order_acquire)) break;
			const auto* recipe = ConstructionRecipe(mine.industryId, mine.constructionProcessId);
			if(!recipe) continue;
			const double radius = float(recipe->buildRadius * FeetPerMeter());
			AuMatrix4x4 placement;
			world->BuildingConstructionTransform(world->LocOfLL(mine.location, mine.altitudeMSL),
				mine.facingRadians, nullptr, AuPoint(), placement);
			// DpBldMine::RenderGreebles 0x591620: site corners follow terrain
			// height and local globe up, independently of the authored floors.
			for(const QPoint& corner : {QPoint(-1, -1), QPoint(-1, 1), QPoint(1, 1), QPoint(1, -1)})
			{
				if(job->cancelled.load(std::memory_order_acquire)) break;
				AuGlobeLL ll;
				if(!world->LLOfLoc(ll, placement.Project(AuPoint(radius * corner.x(), radius * corner.y(), 0)))) continue;
				const AuPoint location = world->LocOfLL(ll, world->TerrainAltitudeMSL(ll));
				AuMatrix4x4 post;
				post.Translate(location);
				post *= AuPoint(0, 0, 1).GetAlignmentTransform(-world->GravityDir(location));
				job->result.append(post);
			}
		}
		job->succeeded = !job->cancelled.load(std::memory_order_acquire);
	}
	job->finished.store(true, std::memory_order_release);
}

// Model cities prepare collision independently of scene/render readiness.
DaLegacyCity::DaLegacyCity() : m_Runtime(new Runtime) {}
DaLegacyCity::~DaLegacyCity() = default;
DaLegacyCity::DaLegacyCity(const DaLegacyCity& city) : DaAtom(city), m_Runtime(new Runtime)
{
	{ QReadLocker lock(&city.m_CityLock); m_City = city.m_City; }
	CopyDefenseState(city);
	// Scene replicas also prepare draw data. Root/solo authority needs only
	// collision/path snapshots and does not depend on graphics readiness.
	m_Runtime->asynchronous = g_Au.IsSceneClient() || (g_Au.IsSceneApp() && city.Ether());
}
DaAtom* DaLegacyCity::Clone() const { return new DaLegacyCity(*this); }
void DaLegacyCity::RefreshDevelopmentDecks(AuLegacyCity::Development& development) { ConstructedDecks(development); }
AuLegacyCity::State DaLegacyCity::Snapshot() const { QReadLocker lock(&m_CityLock); return m_City; }
QByteArray DaLegacyCity::TerrainCacheKey() const
{
	const auto crops = Crops();
	QByteArray data;
	QDataStream out(&data, QIODevice::WriteOnly); out.setVersion(QDataStream::Qt_4_1);
	{
		QReadLocker lock(&m_CityLock);
		out << quint32(m_City.developments.size());
		// Match SameTerrainSite, retaining development order because blends
		// and pavement ownership depend on the order sites are sampled.
		for(const auto& dev : m_City.developments)
		{
			out << dev.id << dev.industryId << dev.constructionProcessId << dev.materialId << dev.location
				<< dev.designId << dev.minimumDeck << dev.maximumDeck << dev.completedLevels
				<< dev.altitudeMSL << dev.facingRadians << dev.constructed << dev.demolished << dev.roadSlab << dev.IsDestroyed()
				<< dev.components.isEmpty() << dev.roadLengthMeters << dev.roadWidthMeters
				<< dev.roadStartAltitudeMSL << dev.roadEndAltitudeMSL << dev.biodomeRadiusMeters;
			if(dev.industryId == 30 || dev.industryId == 32) out << crops.value(dev.id).first << crops.value(dev.id).second;
		}
	}
	return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}
bool DaLegacyCity::HasCompletedBuilding() const
{
	QReadLocker lock(&m_CityLock);
	for(const auto& development : m_City.developments)
		if(development.designId && development.completedLevels && !development.demolished)
			return true;
	return false;
}
bool DaLegacyCity::WriteReportHistory(const AuCityReportHistory& history, QByteArray& bytes, QString& error)
{
	error.clear();
	if(history.IsEmpty() || history.Count() > 240)
	{ error = QStringLiteral("Invalid legacy city report history count."); return false; }
	for(int first = qMax(0, history.Count() - 3); first < history.Count(); ++first)
	{
		QByteArray raw;
		QDataStream writer(&raw, QIODevice::WriteOnly); writer.setVersion(QDataStream::Qt_4_1);
		writer << quint16(history.Count() - first);
		for(int index = first; index < history.Count(); ++index) writer << history.At(index);
		if(writer.status() != QDataStream::Ok)
		{ error = QStringLiteral("Could not encode legacy city report history."); return false; }
		if(raw.size() > 128 * 1024 * 1024) continue;
		// Keep the usual three reports. A large inventory/chat log can exceed
		// the bounded wrapper even compressed; evict oldest reports first so
		// their accumulated size does not indefinitely block the next cycle.
		const QByteArray stored = raw.size() <= AuLegacyCity::MaximumStateBytes / 2
			? raw : QByteArray("LCRH", 4) + qCompress(raw);
		if(stored.size() > AuLegacyCity::MaximumStateBytes / 2) continue;
		bytes = stored;
		return true;
	}
	error = QStringLiteral("The newest legacy city report exceeds its storage envelope.");
	return false;
}

bool DaLegacyCity::ReadReportHistory(const QByteArray& bytes, AuCityReportHistory& result)
{
	// Reports contain AuItem inventories as well. Reuse the same complete
	// metadata readiness boundary before invoking their shared stream reader.
	if(!ReadyCityCatalogue()) return false;
	// The shared history assignment appends, so clear it using its existing
	// zero-count reader before publishing or returning an empty result.
	const QByteArray emptyHistory(2, char(0));
	QDataStream reset(emptyHistory); reset.setVersion(QDataStream::Qt_4_1); reset >> result;
	if(bytes.size() < 2 || bytes.size() > AuLegacyCity::MaximumStateBytes / 2) return false;
	QByteArray raw = bytes;
	if(bytes.startsWith("LCRH"))
	{
		if(bytes.size() < 8) return false;
		QDataStream sizeReader(bytes.mid(4, 4));
		quint32 expanded = 0; sizeReader >> expanded;
		if(!expanded || expanded > 128 * 1024 * 1024) return false;
		raw = qUncompress(bytes.mid(4));
		if(quint32(raw.size()) != expanded) return false;
	}
	QDataStream countReader(raw); countReader.setVersion(QDataStream::Qt_4_1);
	quint16 count = 0; countReader >> count;
	if(countReader.status() != QDataStream::Ok || !count || count > 240) return false;
	QDataStream reader(raw); reader.setVersion(QDataStream::Qt_4_1);
	AuCityReportHistory candidate; reader >> candidate;
	// Accept older, longer histories; the shared reader retains only the last
	// three reports, which the next cycle writes back to storage.
	if(reader.status() != QDataStream::Ok || !reader.atEnd() || candidate.IsEmpty() || candidate.Count() > count) return false;
	result = candidate;
	return true;
}
bool DaLegacyCity::ReportHistory(AuCityReportHistory& result) const
{ return ReadReportHistory(Snapshot().reportHistory, result); }
QString DaLegacyCity::Name() const { QReadLocker lock(&m_CityLock); return m_City.name; }
quint32 DaLegacyCity::EmpireId() const { QReadLocker lock(&m_CityLock); return m_City.controllingEmpire; }
quint32 DaLegacyCity::Population() const { QReadLocker lock(&m_CityLock); return quint32(m_City.population); }

int DaLegacyCity::CanSpawnHere(quint32 empireId) const
{
	if(!g_Au.IsLegacyGeneration() || !IsNormal()) return 2;
	const quint32 cityEmpire = EmpireId();
	if(cityEmpire == empireId) return 0;
	const auto stance = PoliticalStance(cityEmpire, empireId);
	return stance == POL_Friend || stance == POL_Empire || stance == POL_Vassal ? 0 : 1;
}

AuPoint DaLegacyCity::SpawnLocation(const AuGlobeLLF* home) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world) return AuPoint();
	AuPoint origin = Location();
	bool atHome = false;
	if(home)
	{
		QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
		for(const auto& building : m_Runtime->buildings)
		{
			const auto& dev = building.state;
			if(dev.demolished || dev.IsDestroyed() || !dev.completedLevels || dev.location.Longitude() != home->Longitude()
				|| dev.location.Latitude() != home->Latitude()) continue;
			atHome = true;
			AuMatrix4x4 placement;
			world->BuildingConstructionTransform(world->LocOfLL(dev.location, dev.altitudeMSL),
				dev.facingRadians, nullptr, AuPoint(), placement);
			origin = placement.Translation();
			const auto design = dev.Blueprint();
			if(!design) break;
			// DpBuilding::SpawnLocation 0x5f0e10: prefer connected sleeping
			// rooms. Otherwise use another connected interior room.
			QVector<quint16> rooms;
			bool sleeping = false;
			for(const auto& room : design->rooms)
			{
				if(room.deck < dev.minimumDeck || room.deck > dev.maximumDeck) continue;
				const bool preferred = room.roomType == 1 || room.roomType == 4 || room.roomType == 7 || room.roomType == 19;
				if(!preferred && (sleeping || !(room.roomType == 2 || room.roomType == 3 || room.roomType == 5
					|| room.roomType == 6 || room.roomType == 8 || room.roomType == 10 || room.roomType == 11
					|| room.roomType == 14 || (room.roomType >= 16 && room.roomType <= 21)))) continue;
				bool connected = false;
				for(const auto& cell : building.paths.PathableCells())
					if((cell.doorIndex >= 0 || cell.holeIndex >= 0 || cell.railingIndex >= 0)
						&& (cell.room1 == room.roomId || cell.room2 == room.roomId)) { connected = true; break; }
				if(!connected) continue;
				if(preferred && !sleeping) { sleeping = true; rooms.clear(); }
				rooms.append(room.roomId);
			}
			for(int attempt = 0; !rooms.isEmpty() && attempt < 100; ++attempt)
			{
				const quint16 room = rooms.takeAt(g_Au.Dice().Roll(1, rooms.size(), -1));
				QVector<quint32> floors;
				// AuPath::RandomFloorLocation 0xf8bf0 excludes unsupported
				// openings and stair cells, preserving both opening room sides.
				for(auto cell = building.paths.PathableCells().cbegin(); cell != building.paths.PathableCells().cend(); ++cell)
				{
					const bool opening = cell->doorIndex >= 0 || cell->holeIndex >= 0 || cell->railingIndex >= 0;
					if(cell->room1 != room && !(opening && cell->room2 == room)) continue;
					if((!(cell->flags & 8) && (cell->flags & 32)) || (!cell->room2 && (cell->flags & 8))
						|| (cell->flags & 0xff00)) continue;
					floors.append(cell.key());
				}
				if(floors.isEmpty()) continue;
				const quint32 cell = floors.at(g_Au.Dice().Roll(1, floors.size(), -1));
				return placement.Project(AuPoint((int((cell >> 8) & 255) - 128) * AuLegacyShip::CoordinateSpacing,
					(int(cell & 255) - 128) * AuLegacyShip::CoordinateSpacing, qint16(cell >> 16) * AuLegacyBd::DeckHeight + 4));
			}
			break;
		}
	}
	// DaWorldLL::CityRandomSpawnLoc 0x510370 and CitySpawnLoc 0x5104d0.
	// Original vtable slots 0x738/0x730 use GetSurfaceLocation, including
	// the water surface; the home fallback additionally starts four feet up.
	const int dx = g_Au.Dice().Roll(1, 50), dy = g_Au.Dice().Roll(1, 50), dz = g_Au.Dice().Roll(1, 50);
	AuGlobeLLF location;
	if(!world->LLOfLoc(location, origin + AuPoint(dx, dy, dz)))
		world->LLOfLoc(location, origin);
	return atHome ? world->GetSurfaceLocation(location, 4) : world->GetSurfaceLocation(location);
}

bool DaLegacyCity::IsInScene(const DaPerson* sceneAtom, const AuPoint& cameraEnvironmentLocation) const
{
	Q_UNUSED(cameraEnvironmentLocation);
	return sceneAtom && sceneAtom->IsNearPlanet()
		&& FindParentWorldNotSatelliteInEnv() == sceneAtom->FindParentWorldNotSatelliteInEnv();
}

double DaLegacyCity::AdjustSiteTerrain(const DaWorldLL& world, double altitudeMSL, const AuGlobeLL& ll,
	int& levelSites, bool& hideRocks, int& hideGrass, bool& hideShrubs,
	bool& hideTrees, WORLDTEX_TYPE& pavementType, COMMODITYID* farmShrub, COMMODITYID* orchardTree) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead()) return altitudeMSL;
	const auto crops = farmShrub || orchardTree ? Crops() : CropSelections();
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureSites(*this, world);
	return m_Runtime->AdjustTerrain(world,altitudeMSL,ll,levelSites,hideRocks,hideGrass,hideShrubs,hideTrees,pavementType,
		&crops, farmShrub, orchardTree);
}

bool DaLegacyCity::SitePavementEdgeDistance(const DaWorldLL& world, const AuGlobeLL& ll, float& dist) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead()) return false;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureSites(*this, world);
	return m_Runtime->PavementEdgeDistance(world,ll,dist);
}

bool DaLegacyCity::BlocksWildAnimalSpawn(const DaWorldLL& world, const AuGlobeLL& ll) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead()) return false;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureSites(*this, world);
	const double margin = 10 * FeetPerMeter();
	const auto candidates = m_Runtime->NearbySites(world, ll);
	for(const int index : candidates)
	{
		const Runtime::Site& site = m_Runtime->sites[index];
		if(site.state.demolished || site.state.IsLandscaper()) continue;
		const AuPoint location = world.LocOfLL(ll, site.state.altitudeMSL);
		if(!Runtime::SiteInRange(site, location)) continue;
		if(site.state.industryId == 2)
		{
			float fraction, grade;
			const double distance2 = Runtime::RoadDistance2(site, world, ll, fraction, grade);
			const double width = site.halfWidth + margin;
			if(distance2 <= width * width) return true;
		}
		else
		{
			const AuPoint local = site.inverse.Project(location);
			if(std::abs(local.x) <= site.halfWidth + margin
				&& std::abs(local.y) <= site.halfLength + margin) return true;
		}
	}
	return false;
}

void DaLegacyCity::AddRoadPaint(const DaWorldLL& world, QList<AuGlobeTriAltVegNPave>& triangles) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead()) return;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureSites(*this, world);
	QVector<const Runtime::Site*> roads;
	for(const auto& site : m_Runtime->sites)
	{
		const auto& dev = site.state;
		if(dev.industryId == 2 && !dev.demolished && dev.constructed && dev.components.isEmpty()
			&& (dev.constructionProcessId == 3 || dev.constructionProcessId == 4)) roads.append(&site);
	}
	if(roads.isEmpty()) return;
	for(auto& triangle : triangles)
	{
		const AuPoint positions[] = {triangle.m_Vert0.m_Loc, triangle.m_Vert1.m_Loc, triangle.m_Vert2.m_Loc};
		const AuPoint center = (positions[0] + positions[1] + positions[2]) / 3;
		const double altitude = world.AltitudeMSL(center);
		double radius = 0;
		AuGlobeLL locations[3]; bool valid = true;
		for(int corner = 0; corner < 3; ++corner)
		{
			valid &= world.LLOfLoc(locations[corner], positions[corner]);
			radius = qMax(radius, center.Distance(positions[corner]));
		}
		if(!valid) continue;
		for(const auto* site : roads)
		{
			const auto& dev = site->state;
			const double reach = 2 * (site->radius + 32.8084) + radius + std::abs(altitude - dev.altitudeMSL);
			if(center.Distance2(site->placement.Translation()) > reach * reach) continue;
			AuPoint local[3];
			for(int corner = 0; corner < 3; ++corner)
				local[corner] = site->inverse.Project(world.LocOfLL(locations[corner], dev.altitudeMSL));
			const AuPoint minimum = local[0].Min(local[1]).Min(local[2]);
			const AuPoint maximum = local[0].Max(local[1]).Max(local[2]);
			if(maximum.x < -site->halfWidth || minimum.x > site->halfWidth
				|| maximum.y < -site->halfLength || minimum.y > site->halfLength) continue;
			// Keep a single coordinate frame across all three corners. Near a
			// junction, the nearest centreline or slab border supplies the paint.
			const AuPoint middle = (local[0] + local[1] + local[2]) / 3;
			const double pastEnd = qMax(0.0, std::abs(middle.y) - site->halfLength);
			double distance = middle.x * middle.x + pastEnd * pastEnd;
			if(dev.roadSlab)
			{
				// Match the shader's ten-foot inset from the paved footprint,
				// including the road sampler's eight-foot lateral margin.
				const double border = qMax(std::abs(middle.x) - (site->halfWidth - 10.0),
					std::abs(middle.y) - (site->halfLength - 10.0));
				distance = border * border;
			}
			if(distance >= triangle.m_RoadPaintDistance) continue;
			triangle.m_RoadPaintDistance = distance;
			const float width = dev.constructionProcessId == 3 ? -site->halfWidth : site->halfWidth;
			const float length = (dev.roadSlab ? -2 : 2) * site->halfLength;
			for(int corner = 0; corner < 3; ++corner)
				triangle.m_RoadPaint[corner] = QVector4D(float(local[corner].x),
					float(local[corner].y + site->halfLength), length, width);
		}
	}
}

void DaLegacyCity::RemoveInteriorRocks(const DaWorldLL& world, QMap<AuResKey, AuGlobeRock>& rocks) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead() || rocks.isEmpty()) return;
	const auto developments = Snapshot().developments;
	for(const auto& dev : developments)
	{
		if(dev.demolished || !dev.constructed || !dev.completedLevels) continue;
		const auto design = dev.Blueprint();
		if(!design) continue;
		QRectF footprint;
		for(const auto& room : design->rooms)
		{
			if(room.deck < dev.minimumDeck || room.deck > dev.maximumDeck
				|| room.roomType == 9 || room.roomType >= 22) continue;
			footprint = footprint.united(AuLegacyShip::RoomBoundary(room).boundingRect());
		}
		if(footprint.isEmpty()) continue;
		// Clear a padded rectangle at every height, including underground shafts.
		// Ten feet covers rock protrusions and the room raster's boundary margin.
		footprint.adjust(-10, -10, 10, 10);
		AuMatrix4x4 placement;
		world.BuildingConstructionTransform(world.LocOfLL(dev.location, dev.altitudeMSL),
			dev.facingRadians, nullptr, AuPoint(), placement);
		const auto inverse = placement.Inverse();
		for(auto rock = rocks.begin(); rock != rocks.end();)
		{
			const AuPoint point = inverse.Project(rock->Location());
			if(footprint.contains(QPointF(point.x, point.y))) rock = rocks.erase(rock); else ++rock;
		}
	}
}

bool DaLegacyCity::Runtime::PavementEdgeDistance(const DaWorldLL& world, const AuGlobeLL& ll, float& dist) const
{
	// Mirrors the pavement rules of AdjustTerrain. Overlapping sites are a union,
	// so the nearest edge wins.
	bool found = false;
	const auto candidates = NearbySites(world, ll);
	for(const int index : candidates)
	{
		const Site& site = sites[index];
		const auto& dev = site.state;
		const AuPoint worldLocation = world.LocOfLL(ll, dev.altitudeMSL);
		if(!SiteInRange(site, worldLocation)) continue;
		float siteDist;
		if(dev.industryId == 2)
		{
			if(RoadPavementType(dev) == WORLDTEX_Count) continue;
			float fraction, grade;
			const float distance2 = RoadDistance2(site, world, ll, fraction, grade);
			// Pavement stops square at the end points.
			siteDist = DaWorldLL::PavementStripEdgeDistance(distance2, fraction, 2 * site.halfLength, site.halfWidth);
		}
		else
		{
			if(AuLegacyBd::Geometry::SiteTextureSlot(dev.materialId, dev.constructed && dev.components.isEmpty()) < 0) continue;
			const AuPoint p = site.inverse.Project(worldLocation);
			siteDist = std::max(float(std::abs(p.x))-site.halfWidth, float(std::abs(p.y))-site.halfLength);
		}
		if(!found || siteDist < dist) dist = siteDist;
		found = true;
	}
	return found;
}

double DaLegacyCity::Runtime::AdjustTerrain(const DaWorldLL& world, double altitudeMSL, const AuGlobeLL& ll,
	int& levelSites, bool& hideRocks, int& hideGrass, bool& hideShrubs,
	bool& hideTrees, WORLDTEX_TYPE& pavementType, const CropSelections* crops,
	COMMODITYID* farmShrub, COMMODITYID* orchardTree) const
{
	auto candidates = NearbySites(world, ll);
	// DaCity::AdjustAltMSLForDevelopmentsBuildingsLocked (0x26f030/0x26f2c0)
	// samples all roads before buildings, then skips buildings if an ordinary
	// road owns this point. Preserve authored order within each group.
	std::stable_partition(candidates.begin(), candidates.end(), [this](int index) {
		return sites[index].state.industryId == 2;
	});
	bool roadControlsTerrain = false;
	for(const int index : candidates)
	{
		const Site& site = sites[index];
		// The original projects at the site's altitude, not the incoming terrain
		// altitude. This keeps its square boundary stable on slopes and globes.
		const auto& dev = site.state;
		if(dev.industryId != 2 && roadControlsTerrain) break;
		if(dev.demolished) continue;
		const AuPoint worldLocation = world.LocOfLL(ll, dev.altitudeMSL);
		if(!SiteInRange(site, worldLocation)) continue;
		if(dev.industryId == 2)
		{
			// Use the original LL segment query, including endpoint blend caps
			// and the eight-foot side margin.
			float fraction, grade;
			const float distance2 = RoadDistance2(site, world, ll, fraction, grade);
			const float width = site.halfWidth;
			const bool landscaping = dev.constructionProcessId == 74 || dev.constructionProcessId == 80 || dev.constructionProcessId == 81;
			const bool endpoint = fraction <= 0 || fraction >= 1;
			if(endpoint || distance2 > width * width)
			{
				if(levelSites || landscaping) continue;
				const float blendRadius = width + 32.8084f;
				if(distance2 >= blendRadius * blendRadius) continue;
				const float blend = endpoint ? std::sqrt(distance2) / blendRadius
					: (std::sqrt(distance2) - width) / 32.8084f;
				altitudeMSL = AuNoiseF::Cosine_Interpolate(grade, float(altitudeMSL), blend);
				continue;
			}
			if(landscaping)
			{
				if(dev.constructionProcessId == 80) hideGrass = 1;
				else if(!hideGrass) hideGrass = 2;
				if(dev.constructionProcessId != 74) hideShrubs = hideTrees = true;
			}
			else
			{
				altitudeMSL = levelSites ? (altitudeMSL * levelSites + grade) / (levelSites + 1) : grade;
				++levelSites;
				if(dev.constructionProcessId != 5)
				{
					roadControlsTerrain = true;
					hideGrass = 1;
					hideRocks = hideShrubs = hideTrees = true;
				}
			}
			const WORLDTEX_TYPE roadPavement = RoadPavementType(dev);
			if(roadPavement != WORLDTEX_Count) pavementType = roadPavement;
			continue;
		}
		const AuPoint p = site.inverse.Project(worldLocation);
		if(dev.industryId == 30 && std::abs(p.x) < site.radius && std::abs(p.y) < site.radius) hideShrubs = hideTrees = true;
		// DpBldSite::AdjustAltMSL 0x593590: the field follows natural terrain
		// outside the small farmhouse pad and its ten-metre blend margin.
		if((dev.industryId == 30 || dev.industryId == 32)
			&& qMax(std::abs(p.x), std::abs(p.y)) > qMax(site.halfWidth, site.halfLength) + 32.8084)
		{
			if(std::abs(p.x) >= site.radius || std::abs(p.y) >= site.radius || pavementType != WORLDTEX_Count) continue;
			hideRocks = true; hideShrubs = true; hideTrees = true;
			hideGrass = 2; // Cultivated grass remains available for non-shrub products.
			if(farmShrub) *farmShrub = CID_Invalid;
			if(orchardTree) *orchardTree = CID_Invalid;
			if(std::abs(p.x) < 15 && p.y > 0)
			{ hideGrass = 1; pavementType = WORLDTEX_TYPE(6); continue; }
			pavementType = WORLDTEX_TYPE(dev.industryId == 30 ? 12 : 11);
			const bool underSea = world.Hydrographics() && dev.altitudeMSL <= -32;
			if(dev.IsDestroyed() || !dev.completedLevels || (altitudeMSL <= 0 && !underSea))
			{ hideGrass = 1; continue; }
			const auto selection = crops ? crops->value(dev.id) : QPair<quint16, quint16>();
			const quint16 commodity = p.x > 0 ? selection.first : selection.second;
			const bool farm = dev.industryId == 30;
			bool cultivated = false;
			if(farm)
				switch(commodity) { case 15: case 30: case 35: case 38: case 39: case 42: case 43: case 58: case 74: case 81: case 130: cultivated = true; }
			else
				switch(commodity) { case 30: case 35: case 42: case 58: case 74: case 86: cultivated = true; }
			if(cultivated && std::sin(p.x / (farm ? 24.0 : 36.0) * 2 * PI) > 0)
			{
				const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
				const auto runtime = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(commodity)));
				if(farm && farmShrub) { *farmShrub = runtime; hideShrubs = false; }
				if(!farm && orchardTree) { *orchardTree = runtime; hideTrees = false; }
				hideGrass = 1;
			}
			continue;
		}
		// DpBuilding::AdjustAltMSL 0x597380/0x5976a0 keeps submerged parts
		// of coastal wharves/shipyards, water treatment and hydroelectric sites
		// ten, two and three meters below sea level, respectively.
		// IsUnderSea 0x5a2bb0 exempts buildings placed on the sea bottom.
		const bool underSea = world.Hydrographics() && dev.altitudeMSL <= -32;
		double siteAltitude = dev.altitudeMSL;
		if(altitudeMSL < 0 && !underSea)
			switch(dev.industryId)
			{
			case 34: // Wharf.
			case 85: // Shipyard.
				siteAltitude = double(-32.8084f); break;
			case 89: // Water treatment plant.
				siteAltitude = double(-6.56168f); break;
			case 62: // Hydroelectric power plant.
				siteAltitude = double(-9.84252f); break;
			default: break;
			}
		const float margin = std::max(float(std::abs(p.x))-site.halfWidth, float(std::abs(p.y))-site.halfLength);
		if(margin >= 32.8084f) continue;
		if(margin > 0)
		{
			// DpBuilding::AdjustAltMSL 0x597380: a level site takes priority
			// over all neighboring blend margins, including other cities.
			if(!levelSites)
				altitudeMSL = AuNoiseF::Cosine_Interpolate(float(altitudeMSL), float(siteAltitude),
					1.f - margin / 32.8084f);
			continue;
		}
		altitudeMSL = siteAltitude;
		++levelSites;
		hideGrass = 1;
		// DoesHideRocks/Shrubs/Trees 0x5a00d0/0x5a0180/0x5a0260.
		// Military bases and guard towers override all three with true (0x169600).
		const int industry = dev.industryId;
		if(industry == 11 || industry == 12 || industry == 128)
			hideRocks = hideShrubs = hideTrees = true;
		else
		{
			if(industry != 50 && industry != 51 && industry != 113 && industry != 114) hideRocks = true;
			if(industry != 20 && industry != 31 && industry != 51 && industry != 66
				&& industry != 67 && industry != 113 && industry != 114) hideShrubs = true;
			if(industry != 20 && industry != 30 && industry != 31 && industry != 32
				&& industry != 113 && industry != 114) hideTrees = true;
		}
		const int slot = AuLegacyBd::Geometry::SiteTextureSlot(dev.materialId, dev.constructed && dev.components.isEmpty());
		if(slot >= 0) pavementType = WORLDTEX_TYPE(slot);
	}
	return altitudeMSL;
}

void DaLegacyCity::UpdateSiteTerrain(AuAtomRenderInfo& ari, bool removed)
{
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	if(!world) return;
	const auto crops = Crops();
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureSites(*this, *world);
	const bool cropsChanged = crops != m_Runtime->renderedCrops;
	removed = removed || IsDead();
	{
		QReadLocker stateLock(&m_CityLock);
		const bool powered = m_City.capacitor > 0 || world->AtomType() == ATOM_WorldRingSection;
		if(!m_Runtime->surfacePowerKnown || m_Runtime->surfacePowered != powered)
		{
			m_Runtime->surfacePowerKnown = true;
			m_Runtime->surfacePowered = powered;
			world->InvalidateNearGlobeTexture();
		}
		if(removed || m_Runtime->overlayRevision != m_CityRevision)
		{
			m_Runtime->overlayRevision = m_CityRevision;
			// Construction can change levels without changing site terrain.
			// Refresh building and road sprites, including while standing still.
			world->InvalidateCityOverlaySprites();
		}
	}
	if(!removed && !cropsChanged && m_Runtime->terrainDrawRevision == m_Runtime->terrainRevision) return;
	// Invalidate old sites as well, so moved/removed developments restore their
	// natural terrain and flora. Release the city lock before terrain work.
	QVector<Runtime::Site> dirty;
	QHash<quint32, const Runtime::Site*> previous, current;
	for(const auto& site : m_Runtime->renderedSites) previous.insert(site.state.id, &site);
	if(!removed) for(const auto& site : m_Runtime->sites) current.insert(site.state.id, &site);
	if(cropsChanged)
		for(const auto& site : m_Runtime->sites)
			if((site.state.industryId == 30 || site.state.industryId == 32)
				&& crops.value(site.state.id) != m_Runtime->renderedCrops.value(site.state.id)) dirty.append(site);
	for(auto it = previous.cbegin(); it != previous.cend(); ++it)
	{
		const auto found = current.constFind(it.key());
		if(found == current.cend() || !SameTerrainSite((*it)->state, (*found)->state)) dirty.append(**it);
	}
	for(auto it = current.cbegin(); it != current.cend(); ++it)
	{
		const auto found = previous.constFind(it.key());
		if(found == previous.cend()) dirty.append(**it);
		else if(!SameTerrainSite((*it)->state, (*found)->state))
		{
			// One unchanged footprint covers both old and new surface states.
			if((*it)->state.location != (*found)->state.location || (*it)->state.altitudeMSL != (*found)->state.altitudeMSL
				|| (*it)->state.facingRadians != (*found)->state.facingRadians || (*it)->radius != (*found)->radius)
				dirty.append(**it);
		}
	}
	m_Runtime->renderedSites = removed ? QVector<Runtime::Site>() : m_Runtime->sites;
	m_Runtime->terrainDrawRevision = removed ? 0 : m_Runtime->terrainRevision;
	m_Runtime->renderedCrops = removed ? CropSelections() : crops;
	lock.unlock();
	// A worker started before construction/extension must not publish its old
	// room mask after BuildingChanged requests a fresh distribution.
	if(!dirty.isEmpty()) ari.mm.DeleteRockModel(world->Id());
	QVector<AuTerrainFootprint> footprints;
	footprints.reserve(dirty.size());
	for(const auto& site : dirty)
		footprints.append(AuTerrainFootprint(site.placement, (site.radius + 32.8084) * std::sqrt(2.0)));
	if(!footprints.isEmpty()) world->LegacyCityTerrainChanged(footprints, ari.mm);
}

bool DaLegacyCity::SetState(const AuLegacyCity::State& state, QString& error)
{
	if(!g_Au.IsLegacyGeneration()) { error = QStringLiteral("Legacy cities require a Legacy universe."); return false; }
	QByteArray checked;
	if(!AuLegacyCity::EncodeState(state, checked, error) || !ValidateDesigns(state, error)) return false;
	{
		QWriteLocker lock(&m_CityLock);
		const qint64 lastVisit = m_City.lastVisit;
		m_City = state; m_City.lastVisit = qMax(m_City.lastVisit, lastVisit); ++m_CityRevision;
	}
	SetModified();
	return true;
}

bool DaLegacyCity::ConstructionSitesOverlap(const DaWorldLL& world,
	const AuLegacyCity::Development& site, const AuMatrix4x4& placement,
	const AuLegacyCity::Development& existing, const AuMatrix4x4& otherPlacement)
{
	const auto* recipe = ConstructionRecipe(site.industryId, site.constructionProcessId);
	const auto* otherRecipe = ConstructionRecipe(existing.industryId, existing.constructionProcessId);
	if(!recipe || !otherRecipe) return false;
	const double radius = site.industryId == 129 ? site.biodomeRadiusMeters * FeetPerMeter() : recipe->buildRadius * FeetPerMeter();
	const double otherRadius = existing.industryId == 129 ? existing.biodomeRadiusMeters * FeetPerMeter() : otherRecipe->buildRadius * FeetPerMeter();
	if(site.industryId != 2 && site.industryId != 129 && existing.industryId == 2)
		return BuildingTouchesRoad(world, site, placement, radius, existing, otherPlacement);
	if(site.industryId == 2 && existing.industryId != 2 && existing.industryId != 129)
		return RoadTouchesBuilding(world, site, placement, existing, otherPlacement, otherRadius);
	if(site.industryId != 2 && site.industryId != 129 && existing.industryId != 2 && existing.industryId != 129)
		return BuildingSitesOverlap(placement, radius, otherPlacement, otherRadius);
	const AuPoint point = otherPlacement.UnProject(placement.Translation());
	const double ownX = site.industryId == 2 ? site.roadWidthMeters * FeetPerMeter() / 2 : radius;
	const double ownY = site.industryId == 2 ? site.roadLengthMeters * FeetPerMeter() / 2 : radius;
	const double otherX = existing.industryId == 2 ? existing.roadWidthMeters * FeetPerMeter() / 2 : otherRadius;
	const double otherY = existing.industryId == 2 ? existing.roadLengthMeters * FeetPerMeter() / 2 : otherRadius;
	const double angle = site.facingRadians - existing.facingRadians;
	const double cosine = std::cos(angle), sine = std::sin(angle);
	const double rx = ownX * std::abs(cosine) + ownY * std::abs(sine);
	const double ry = ownX * std::abs(sine) + ownY * std::abs(cosine);
	// Retain the existing rectangle test for road/dome combinations.
	return std::abs(point.x) < otherX + rx - .05
		&& std::abs(point.y) < otherY + ry - .05
		&& std::abs(point.x * cosine + point.y * sine) < ownX + otherX * std::abs(cosine) + otherY * std::abs(sine) - .05
		&& std::abs(-point.x * sine + point.y * cosine) < ownY + otherX * std::abs(sine) + otherY * std::abs(cosine) - .05;
}

int DaLegacyCity::ConstructionLevelLimit(quint8 industry, quint16 material)
{
	const auto* recipe = ConstructionRecipe(industry);
	if(!recipe) return 0;
	return AuLegacyCityCatalogue::BuiltIn()->ConstructionLevelLimit(recipe->id,AuLegacyCity::CommodityId(material));
}

bool DaLegacyCity::RoadCrossesSeaSurface(const DaWorldLL& world, double startAltitudeMSL, double endAltitudeMSL)
{
	// LockTestBuildLocation 0x5264d0 rejects strict opposite signs before
	// LockAddRoad applies its shallow-water fill. Level roads already use
	// the first endpoint's altitude at both ends; dry worlds have no sea.
	return world.Hydrographics() && ((startAltitudeMSL < 0 && endAltitudeMSL > 0)
		|| (startAltitudeMSL > 0 && endAltitudeMSL < 0));
}

int DaLegacyCity::PrepareRoadPlacement(const DaWorldLL& world, AuLegacyCity::Development& road, QString& message, quint32 builder)
{
	message.clear();
	const auto fail = [&message](int status, const QString& reason) -> int { message = reason; return status; };
	const auto* recipe = ConstructionRecipe(road.industryId, road.constructionProcessId);
	if(road.industryId != 2 || !recipe || !std::isfinite(road.roadWidthMeters) || road.roadWidthMeters < 1)
		return fail(4, QObject::tr("Invalid road construction process or width."));
	if(!std::isfinite(road.roadLengthMeters) || road.roadLengthMeters < AuLegacyCityProtocol::MinimumRoadLengthMeters)
		return fail(1, QObject::tr("Location Too Small"));
	if(road.roadLengthMeters > AuLegacyCityProtocol::MaximumRoadLengthMeters)
		return fail(30, QObject::tr("Too Big"));
	road.materialId = recipe->id.value == 3 ? 23 : 76;
	if(!AuLegacyCityCatalogue::BuiltIn()->ConstructionLevelLimit(recipe->id,
		AuLegacyCity::CommodityId(road.materialId), world.OrbitZone() != OZONE_Inferno))
		return fail(2, QObject::tr("Location Too Hot"));
	const double halfWidth = road.roadWidthMeters * FeetPerMeter() / 2;
	double middleAltitude = world.SurfaceAltitudeMSL(road.location);
	if(world.Hydrographics() && middleAltitude > -32 && middleAltitude < 1) middleAltitude = 1;
	AuMatrix4x4 placement;
	world.BuildingConstructionTransform(world.LocOfLL(road.location, middleAltitude), road.facingRadians, nullptr, AuPoint(), placement);
	AuGlobeLLF start, end;
	const double halfLength = road.roadLengthMeters * FeetPerMeter() / 2;
	if(!world.LLOfLoc(start, placement.Project(AuPoint(0, -halfLength, 0)))
		|| !world.LLOfLoc(end, placement.Project(AuPoint(0, halfLength, 0))))
		return fail(3, QObject::tr("Location Not In Terrain Or Too Far Away"));
	if(builder && (ZoneConstructionBlocked(world, start, builder) || ZoneConstructionBlocked(world, end, builder)))
		return fail(19, QObject::tr("Blocked by Foreign City in Resource Zone"));
	road.roadStartAltitudeMSL = world.SurfaceAltitudeMSL(start);
	road.roadEndAltitudeMSL = road.roadSlab ? road.roadStartAltitudeMSL : world.SurfaceAltitudeMSL(end);
	if(world.IsForbiddenZone(road.location, middleAltitude, halfWidth)
		|| world.IsForbiddenZone(end, road.roadEndAltitudeMSL, halfWidth))
		return fail(29, QObject::tr("Location In Forbidden Zone"));
	if(middleAltitude > world.AtmosphereHeightMSL() || road.roadEndAltitudeMSL > world.AtmosphereHeightMSL())
		return fail(3, QObject::tr("Location Not In Terrain Or Too Far Away"));
	if(RoadCrossesSeaSurface(world, road.roadStartAltitudeMSL, road.roadEndAltitudeMSL))
		return fail(34, QObject::tr("Intersects sea surface."));
	if(world.Hydrographics())
	{
		if(road.roadStartAltitudeMSL > -32 && road.roadStartAltitudeMSL < 1) road.roadStartAltitudeMSL = 1;
		if(road.roadEndAltitudeMSL > -32 && road.roadEndAltitudeMSL < 1) road.roadEndAltitudeMSL = 1;
	}
	// DpGlobeRoad::CenterAlt 0x17d660 averages the endpoint grades.
	road.altitudeMSL = (road.roadStartAltitudeMSL + road.roadEndAltitudeMSL) / 2;
	// LockTestBuildLocation 0x5264d0 checks the destination's actual depth,
	// even when slab grading raises the chosen endpoint above that terrain.
	AuTerrainInfo terrain; world.QueryTerrain(terrain, end);
	const double terrainAltitude = world.SurfaceAltitudeMSL(end);
	const bool seaBottom = terrain.IsWater() && terrainAltitude < 0;
	if(seaBottom && -terrainAltitude < (MaximumDesignDeck(2, road.materialId) + 4) * AuLegacyBd::DeckHeight)
		return fail(33, QObject::tr("Water Too Shallow at Location"));
	if(recipe->terrain == 2 && !seaBottom)
	{
		// DdPlanGlobeRoad::TestBuildLocation 0x140329070 overrides the
		// recipe radius with half the selected road/slab width.
		AuMatrix4x4 endpointPlacement;
		world.BuildingConstructionTransform(world.LocOfLL(end, road.roadEndAltitudeMSL), road.facingRadians, nullptr, AuPoint(), endpointPlacement);
		unsigned int rocks = 0, shrubs = 0, trees = 0; float water = 0;
		world.ResourceDistributionAt(endpointPlacement, endpointPlacement.Translation(),
			AuPoint(halfWidth, halfWidth, 0), rocks, shrubs, trees, water, 0);
		if(terrain.IsWater() || water > .1f) return fail(6, QObject::tr("Location Under Water"));
	}
	return 0;
}

bool DaLegacyCity::ZoneConstructionBlocked(const DaWorldLL& world, const AuGlobeLLF& location, quint32 builder)
{
	if(!g_Au.IsLegacyGeneration()) return false;
	const int zone = world.ResourceZone(location.Longitude());
	DaAtomList cities; world.ListNormalSubatoms(cities);
	for(const auto* atom : cities)
		if(const auto* city = dynamic_cast<const DaLegacyCity*>(atom))
		{
			if(city->IsDead()) continue;
			const auto state = city->Snapshot();
			for(const auto& dev : state.developments)
				if(!dev.demolished && dev.industryId == 1 && world.ResourceZone(dev.location.Longitude()) == zone)
				{
					if(state.allegianceEmpire != state.controllingEmpire) return true;
					const DgData& gd = g_Au.LockDataForRead();
					const bool permitted = gd.EmpireZoneBuildPermit(state.controllingEmpire, builder);
					g_Au.UnlockData();
					if(!permitted) return true;
					break;
				}
		}
	return false;
}

bool DaLegacyCity::BeginConstruction(DaPerson& person, quint8 industry, quint8 process, quint32 designId,
	quint16 material, const AuGlobeLLF& location, double heading, quint8 levels, QString& error,
	double roadLength, double roadWidth, bool roadSlab, double biodomeRadius,
	quint16 manufacturingRecipe, bool manufactureCitizen)
{
	if(!ConstructionAuthority(*this, person, true, error)) return false;
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	const auto* recipe = ConstructionRecipe(industry, process);
	const auto* manufacturing = AuLegacyCityCatalogue::BuiltIn()->ManufacturingProcess(AuLegacyCity::ManufacturingProcessId(manufacturingRecipe));
	if(manufacturingRecipe && (!manufacturing || manufacturing->industry.value != industry))
	{ error = QStringLiteral("The selected manufacturing recipe belongs to a different industry."); return false; }
	// Road pavement comes from its process, independently of the building
	// material retained in the construction window.
	if(industry==2 && recipe) material=recipe->id.value==3 ? 23 : 76;
	if(!world || !recipe || !levels || levels > AuLegacyCityCatalogue::BuiltIn()->ConstructionLevelLimit(recipe->id,AuLegacyCity::CommodityId(material),world->OrbitZone()!=OZONE_Inferno)
		|| !std::isfinite(heading) || !std::isfinite(location.Latitude()) || !std::isfinite(location.Longitude())
		|| std::abs(location.Latitude()) > PIf/2 || std::abs(location.Longitude()) > PIf
		|| !std::isfinite(roadLength) || !std::isfinite(roadWidth)
		|| roadLength < 1 || roadLength > 1000 || roadWidth < 1 || roadWidth > 100
		|| !std::isfinite(biodomeRadius) || biodomeRadius<1 || biodomeRadius>1000)
	{ error = QStringLiteral("Invalid original construction recipe, material, location or level count."); return false; }
	if(ZoneConstructionBlocked(*world, location, person.EmpireId()))
	{ error = QObject::tr("Blocked by Foreign City in Resource Zone"); return false; }
	AuLegacyCity::Development dev;
	if(industry != 1 && industry != 2 && industry != 10 && industry != 114 && industry != 129)
	{
		if(!designId) designId = AuLegacyBd::Catalog::BuiltIn().DefaultForIndustry(industry);
		if(designId > 74)
		{
			QList<quint32> permitted;
			if(!AvailableBuildingDesigns(person, permitted, error, industry)) return false;
			if(!permitted.contains(designId)) { error = tr("Carry the blueprint or publish it in your empire first."); return false; }
			dev.authoredDesign = AuLegacyBd::ReadConstructionDesign(g_Au.LegacyBuildingSource(designId, error), designId, error);
			if(!dev.authoredDesign) return false;
			if(levels > dev.authoredDesign->constructionLevels)
			{ error = tr("The requested level exceeds the blueprint's limit of %1.").arg(dev.authoredDesign->constructionLevels); return false; }
		}
		dev.designId = designId;
		const auto design = dev.Blueprint();
		if(!design || design->header.industryId != industry)
		{ error = industry == 35 ? QStringLiteral("The original Dairy blueprint has not been recovered.")
			: QStringLiteral("Select a building blueprint for this industry."); return false; }
	}
	else designId = 0;
	dev.designId = designId; dev.industryId = industry; dev.materialId = material;
	dev.location = location; dev.facingRadians = heading; dev.constructionProcessId = recipe->id.value;
	const double naturalAltitude=world->SurfaceAltitudeMSL(location);
	dev.altitudeMSL = naturalAltitude; dev.completedLevels = 0; dev.targetLevels = levels;
	if(world->Hydrographics() && dev.altitudeMSL>-32 && dev.altitudeMSL<1) dev.altitudeMSL=1;
	dev.roadLengthMeters = float(roadLength); dev.roadWidthMeters = float(roadWidth);
	dev.roadSlab = roadSlab;
	dev.biodomeRadiusMeters=float(biodomeRadius);
	if(industry==129 && !AuLegacyCityCatalogue::BiodomeSegmentCount(dev.biodomeRadiusMeters*FeetPerMeter()))
	{ error=QStringLiteral("The biodome circumference must contain 6 to 100 original fifty-meter segments."); return false; }
	const double radius = industry==2 ? roadWidth*FeetPerMeter()/2
		: industry==129 ? biodomeRadius*FeetPerMeter() : recipe->buildRadius * FeetPerMeter();
	if(industry == 2)
	{
		if(PrepareRoadPlacement(*world, dev, error, person.EmpireId())) return false;
	}
	else if(world->IsForbiddenZone(location,dev.altitudeMSL,radius) || dev.altitudeMSL>world->AtmosphereHeightMSL())
	{ error=QStringLiteral("This site is outside the world's permitted construction terrain."); return false; }
	if(industry==62 && naturalAltitude>=0 && (std::abs(location.Latitude())>world->PolarLatitude() || world->OrbitZone()==OZONE_Frigid))
	{ error=QStringLiteral("Hydroelectric power plants require unfrozen water outside the polar region."); return false; }
	AuMatrix4x4 placement;
	world->BuildingConstructionTransform(world->LocOfLL(location, dev.altitudeMSL), heading, nullptr, AuPoint(), placement);
	// Original terrain categories from LockTestBuildLocation 0x5264d0.
	const int category = recipe->terrain;
	if(industry != 2)
	{
		AuTerrainInfo terrain; world->QueryTerrain(terrain, location);
		unsigned int rocks = 0, shrubs = 0, trees = 0; float water = 0;
		world->ResourceDistributionAt(placement, placement.Translation(), AuPoint(radius,radius,0), rocks,shrubs,trees,water,4);
		bool terrainOk = true;
		const bool seaBottom = terrain.IsWater() && dev.altitudeMSL <= -32;
		if(seaBottom && -dev.altitudeMSL<(MaximumDesignDeck(industry,material)+4)*AuLegacyBd::DeckHeight)
		{ error=QStringLiteral("The water is too shallow for this original building's required underwater clearance."); return false; }
		if(category == 1 || category == 2 || category == 3) terrainOk = seaBottom || (!terrain.IsWater() && water <= .1f);
		else if(category == 4) terrainOk = terrain.m_byWater && water >= .3f;
		else if(category == 5) terrainOk = terrain.m_byWater && water >= .4f;
		else if(category == 7) terrainOk = (seaBottom || (!terrain.IsWater() && water <= .25f)) && trees > 0;
		else if(category == 8) terrainOk = (seaBottom || (!terrain.IsWater() && water <= .25f)) && rocks > 0;
		else if(category == 9) terrainOk = terrain.m_byWater && water >= .9f;
		else if(category == 10) terrainOk = terrain.m_byWater && water >= 1.f;
		else if(category == 11 || category == 13 || category == 14) terrainOk = seaBottom || !terrain.IsWater();
		if(!terrainOk || levels > ResourceLevelLimit(*world, dev))
		{ error = QStringLiteral("This terrain or its natural resources cannot support the selected construction and levels."); return false; }
	}
	const AuPoint center = placement.Translation();
	// LockTestBuildLocation 0x5264d0 permits actors, vehicles and spacecraft
	// within a new construction site; only development overlaps are tested here.
	DaAtomList peers; world->ListNormalSubatoms(peers);
	bool adjacent = industry == 1 || category == 15 || category == 16;
	int baseFlagsInZone=0;
	const int resourceZone=world->ResourceZone(location.Longitude());
	for(auto* peer : peers)
	{
		if(auto* city = dynamic_cast<DaLegacyCity*>(peer))
		{
			const auto otherCity=city->Snapshot();
			if(industry==10 && world->ResourceZone(city->Transform().Translation())==resourceZone)
				for(const auto& existing : otherCity.developments) if(existing.industryId==10)
					baseFlagsInZone+=qMax(existing.completedLevels,existing.targetLevels);
			for(const auto& existing : otherCity.developments)
			{
				if(existing.demolished) continue;
				const bool landscapingRoad = existing.IsLandscaper();
				if(landscapingRoad && industry != 129) continue; // Original FIND_SkipLandscapers.
				const auto* otherRecipe = ConstructionRecipe(existing.industryId, existing.constructionProcessId);
				if(!otherRecipe) continue;
				AuMatrix4x4 otherPlacement;
				world->BuildingConstructionTransform(world->LocOfLL(existing.location,existing.altitudeMSL),existing.facingRadians,nullptr,AuPoint(),otherPlacement);
				const AuPoint p = otherPlacement.UnProject(center);
				const double ownX = industry == 2 ? roadWidth * FeetPerMeter()/2 : radius;
				const double ownY = industry == 2 ? roadLength * FeetPerMeter()/2 : radius;
				const double otherX = existing.industryId == 2 ? existing.roadWidthMeters*FeetPerMeter()/2
					: existing.industryId==129 ? existing.biodomeRadiusMeters*FeetPerMeter() : otherRecipe->buildRadius*FeetPerMeter();
				const double otherY = existing.industryId == 2 ? existing.roadLengthMeters*FeetPerMeter()/2 : otherX;
				const double angle = heading - existing.facingRadians;
				const double cosine=std::cos(angle),sine=std::sin(angle);
				const double rx = ownX*std::abs(cosine) + ownY*std::abs(sine);
				const double ry = ownX*std::abs(sine) + ownY*std::abs(cosine);
				const bool overlapping = ConstructionSitesOverlap(*world, dev, placement, existing, otherPlacement);
				const bool inMargin = std::abs(p.x) <= otherX+rx+32.8084 && std::abs(p.y) <= otherY+ry+32.8084;
				bool domeCompatible=false;
				if(industry==129 || existing.industryId==129)
				{
					const bool constructingDome=industry==129;
					const double domeRadius=constructingDome ? radius : otherX;
					const double rectangleX=constructingDome ? otherX : ownX;
					const double rectangleY=constructingDome ? otherY : ownY;
					const AuMatrix4x4 toDome=constructingDome ? placement.Inverse()*otherPlacement : otherPlacement.Inverse()*placement;
					double outerRadius=0;
					for(int x : {-1,1}) for(int y : {-1,1})
					{
						const AuPoint corner=toDome.Project(AuPoint(x*rectangleX,y*rectangleY,0));
						outerRadius=qMax(outerRadius,std::hypot(corner.x,corner.y));
					}
					const AuPoint domeInRectangle=toDome.UnProject(AuPoint());
					double innerRadius=std::hypot(qMax(0.0,std::abs(domeInRectangle.x)-rectangleX),qMax(0.0,std::abs(domeInRectangle.y)-rectangleY));
					if(industry==129 && existing.industryId==129)
					{
						const double centerDistance=std::hypot(domeInRectangle.x,domeInRectangle.y);
						outerRadius=centerDistance+otherX; innerRadius=qMax(0.0,centerDistance-otherX);
					}
					const bool completelyInside=outerRadius<=domeRadius-AuLegacyBd::Biodome::ContainmentMargin;
					const bool completelyOutside=innerRadius>=domeRadius+AuLegacyBd::Biodome::ContainmentMargin;
					if(!completelyInside && !completelyOutside)
					{ error=QStringLiteral("A biodome's outer wall would intersect an existing development."); return false; }
					if(!constructingDome && industry==111 && completelyInside)
					{ error=QStringLiteral("Airport terminals cannot be enclosed by an existing biodome."); return false; }
					domeCompatible=true;
				}
				if((overlapping && city->EmpireId()!=EmpireId()) || (industry == 1 && inMargin))
				{ error = QStringLiteral("The founding site or road intrudes on another city development."); return false; }
				if(overlapping && !domeCompatible && !(industry == 2 && (existing.industryId == 2 || existing.industryId == 1)))
				{ error = QStringLiteral("The construction site overlaps an existing development."); return false; }
				if(city==this && inMargin)
				{
					const bool town=existing.industryId==1;
					// New roads use the original unfinished-road-inclusive lookup
					// (FINDDEV 0x10); buildings still require a finished road (0x1a).
					const bool road=existing.industryId==2 && (industry==2 || existing.constructed) && !landscapingRoad;
					// LockTestForAdjacentFinishedRoad 0x527fe0 explicitly tries
					// the town square before a finished non-landscaping road.
					if(category==3) adjacent=adjacent || (road && existing.roadSlab);
					else if(category==13) adjacent=adjacent || town || road || existing.industryId==industry;
					else if(category==14 || category==9 || category==10) adjacent=adjacent || !landscapingRoad;
					else adjacent=adjacent || town || road;
				}
			}
		}
	}
	if(industry==10)
	{
		// MaxBaseFlagsInResourceZone 0x4b74f0 uses the original population
		// ceiling, not the later modern-world population formula.
		const auto* sphere=dynamic_cast<const DaWorldSphere*>(world);
		const int populationMaximum=sphere ? sphere->Radius100km()*100 : 1000;
		const auto* flagIndustry=AuLegacyCityCatalogue::BuiltIn()->Industry(AuLegacyCity::IndustryId(10));
		const int troops=flagIndustry ? std::abs(int(flagIndustry->employees)) : 0;
		if(!troops || baseFlagsInZone>=(troops-1+populationMaximum/30)/troops+2)
		{ error=QStringLiteral("This resource zone has reached its original military flag limit."); return false; }
	}
	if(!adjacent)
	{
		error = industry == 2 ? QStringLiteral("Build beside a town square or road.")
			: QStringLiteral("Build beside a completed city development or road.");
		return false;
	}
	dev.selectedManufacturingRecipe = manufacturingRecipe;
	dev.manufacturingCitizenEnabled = manufactureCitizen;
	ConstructedDecks(dev);
	InitializeConstruction(dev, SitePreparationLabor(*world,dev), AuLegacyCity::ConstructionEnvironment(*world,dev));
	QWriteLocker lock(&m_CityLock);
	if(!ConstructionPlanAllowed(m_City, error)) return false;
	if(m_City.developments.size() >= AuLegacyCity::MaximumDevelopments)
	{ error = QStringLiteral("The city has reached its development limit."); return false; }
	int flagSites=industry==1 || industry==10 ? 1 : 0;
	for(const auto& existing : m_City.developments)
	{
		if(existing.industryId==1 || existing.industryId==10) ++flagSites;
		dev.id = qMax(dev.id,existing.id);
		if(industry == 1 && existing.industryId == 1)
		{ error = QStringLiteral("This city already has a town square."); return false; }
	}
	if(flagSites>4096) { error=QStringLiteral("The city has reached its flag limit."); return false; }
	if(dev.id == std::numeric_limits<quint32>::max()) { error = QStringLiteral("The city has exhausted development identities."); return false; }
	++dev.id;
	AuLegacyCity::State candidate=m_City;
	if(industry == 1)
	{
		if(!person.EmpireId()) { error = QStringLiteral("Join an empire before founding a city."); return false; }
		candidate.citizenSpecies = person.Species().Key();
		// Validate the entire publishable city before consuming the flag.
		dev.completedLevels = dev.targetLevels = 1; dev.laborRemaining=0; dev.components.clear(); ConstructedDecks(dev);
		AuLegacyCity::Flag cityFlag; cityFlag.empire=person.EmpireId(); cityFlag.location=dev.location;
		cityFlag.level=30; cityFlag.capturedAt=QDateTime::currentMSecsSinceEpoch(); candidate.flags.append(cityFlag);
	}
	candidate.developments.append(dev);
	QByteArray checked;
	if(!AuLegacyCity::EncodeState(candidate,checked,error) || !ValidateDesigns(candidate,error)) return false;
	if(industry == 1)
	{
		AuGear* gear = person.LockGearForWrite(); AuItemHash items; gear->CombineItemsForSale(items);
		const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
		const auto flagId = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(1)));
		QScopedPointer<AuItem> flag;
		for(const auto& entry : items) if(entry.second->CommodityId()==flagId && entry.second->Count())
		{ flag.reset(entry.second->Clone()); flag->SetCount(1); break; }
		if(!flag) { person.UnlockGear(); error=QStringLiteral("An empire flag in your inventory is required to found a city."); return false; }
		gear->RemoveItems(*flag); person.UnlockGear();
	}
	candidate.lastVisit = qMax(candidate.lastVisit, m_City.lastVisit);
	m_City=std::move(candidate); ++m_CityRevision;
	lock.unlock(); SetModified();
	if(industry==1) { person.LockGearForWrite(); person.UpdateGearWeight(); person.UnlockGear(); }
	return true;
}

bool DaLegacyCity::ExtendConstruction(DaPerson& person, quint32 id, quint8 levels, QString& error,
	quint16 manufacturingRecipe, bool manufactureCitizen)
{
	if(!ConstructionAuthority(*this,person,true,error)) return false;
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	auto state = Snapshot();
	for(auto& dev : state.developments) if(dev.id == id)
	{
		const auto* recipe=ConstructionRecipe(dev.industryId,dev.constructionProcessId);
		const auto* manufacturing = AuLegacyCityCatalogue::BuiltIn()->ManufacturingProcess(AuLegacyCity::ManufacturingProcessId(manufacturingRecipe));
		if(manufacturingRecipe && (!manufacturing || manufacturing->industry.value != dev.industryId))
		{ error = QStringLiteral("The selected manufacturing recipe belongs to a different industry."); return false; }
		if(!world || !levels || dev.demolished || !dev.components.isEmpty() || !dev.constructed
			|| !recipe || int(dev.completedLevels)+levels > AuLegacyCityCatalogue::BuiltIn()->ConstructionLevelLimit(recipe->id,
				AuLegacyCity::CommodityId(dev.materialId),world->OrbitZone()!=OZONE_Inferno)
			|| int(dev.completedLevels)+levels > ResourceLevelLimit(*world,dev))
		{ error = QStringLiteral("Finish current work first; extensions must fit the original material and resource limits."); return false; }
		if(dev.authoredDesign && int(dev.completedLevels) + levels > dev.authoredDesign->constructionLevels)
		{ error = tr("The requested level exceeds the blueprint's limit of %1.").arg(dev.authoredDesign->constructionLevels); return false; }
		const quint8 expectedProcess=dev.constructionProcessId;
		dev.constructionProcessId=recipe->id.value;
		dev.targetLevels = quint8(dev.completedLevels+levels);
		dev.selectedManufacturingRecipe = manufacturingRecipe;
		dev.manufacturingCitizenEnabled = manufactureCitizen;
		InitializeConstruction(dev,SitePreparationLabor(*world,dev),AuLegacyCity::ConstructionEnvironment(*world,dev));
		return ReplaceFinishedDevelopment(dev,expectedProcess,dev.completedLevels,error);
	}
	error = QStringLiteral("The development no longer exists."); return false;
}

bool DaLegacyCity::ReplaceFinishedDevelopment(const AuLegacyCity::Development& replacement,
	quint8 expectedProcess, quint8 expectedLevels, QString& error)
{
	QWriteLocker lock(&m_CityLock);
	if(!ConstructionPlanAllowed(m_City, error)) return false;
	auto candidate=m_City;
	for(auto& current : candidate.developments) if(current.id==replacement.id)
	{
		if(!current.components.isEmpty() || !current.constructed || current.constructionProcessId!=expectedProcess
			|| current.completedLevels!=expectedLevels || current.designId!=replacement.designId
			|| current.industryId!=replacement.industryId || (current.industryId!=2 && current.materialId!=replacement.materialId))
		{ error=QStringLiteral("This development changed while the request was being prepared. Refresh its construction status."); return false; }
		const bool citizenWorker=current.citizenWorker;
		current=replacement; current.citizenWorker=citizenWorker;
		QByteArray checked;
		if(!AuLegacyCity::EncodeState(candidate,checked,error) || !ValidateDesigns(candidate,error)) return false;
		candidate.lastVisit = qMax(candidate.lastVisit, m_City.lastVisit);
		m_City=std::move(candidate); ++m_CityRevision;
		lock.unlock(); SetModified(); return true;
	}
	error=QStringLiteral("The development no longer exists."); return false;
}

bool DaLegacyCity::SetConstructionHalted(DaPerson& person, quint32 id, bool halted, QString& error)
{
	if(!ConstructionAuthority(*this,person,true,error)) return false;
	QWriteLocker lock(&m_CityLock);
	for(auto& dev : m_City.developments) if(dev.id == id && !dev.components.isEmpty())
	{ dev.halted = halted; ++m_CityRevision; lock.unlock(); SetModified(); return true; }
	error = QStringLiteral("There is no construction to halt or resume."); return false;
}

bool DaLegacyCity::EmployConstructionWorker(DaPerson& person, quint32 id, bool enabled, QString& error)
{
	if(!ConstructionAuthority(*this,person,true,error)) return false;
	QWriteLocker lock(&m_CityLock);
	for(auto& dev : m_City.developments) if(dev.id == id)
	{ dev.citizenWorker = enabled; ++m_CityRevision; lock.unlock(); SetModified(); return true; }
	error = QStringLiteral("The development no longer exists."); return false;
}

bool DaLegacyCity::DemolishDevelopment(DaPerson& person, quint32 id, bool clear, QString& error)
{
	Q_UNUSED(clear);
	if(!ConstructionAuthority(*this,person,true,error)) return false;
	QWriteLocker lock(&m_CityLock);
	if(!ConstructionPlanAllowed(m_City, error)) return false;
	auto state = m_City;
	for(int i=0;i<state.developments.size();++i) if(state.developments[i].id == id)
	{
		auto& dev = state.developments[i];
		const AuLegacyCity::Development removed = dev;
		if(dev.industryId == 1 && state.developments.size() != 1)
		{ error = QStringLiteral("Remove all other buildings and roads before the town square."); return false; }
		if(dev.industryId == 1 || dev.industryId == 10)
			for(int j=state.flags.size()-1;j>=0;--j) if(state.flags[j].location==dev.location) state.flags.removeAt(j);
		// DeleteConstruction 0x514bf0 deletes the development, with no synthetic
		// rubble phase and no refund of materials already applied.
		state.developments.removeAt(i);
		AuLegacyCity::ProductionState production;
		const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
		if(!catalogue || !AuLegacyCity::DecodeProductionState(*catalogue, state.manufacturing, production, error)) return false;
		// DeleteBuilding 0x28add0 calls ClearManufacturingProcesses, which
		// destroys their applied materials without the recipe-change refund.
		production.processes.erase(std::remove_if(production.processes.begin(), production.processes.end(), [id](const AuLegacyCity::ProductionProcess& process) {
			return process.developmentId == id;
		}), production.processes.end());
		if(!AuLegacyCity::EncodeProductionState(*catalogue, production, state.manufacturing, error)) return false;
		state.lastEmployment = 0;
		QByteArray checked;
		if(!AuLegacyCity::EncodeState(state,checked,error)) return false;
		state.lastVisit = qMax(state.lastVisit, m_City.lastVisit);
		m_City=std::move(state); ++m_CityRevision;
		lock.unlock(); SetModified();
		PublishDevelopmentRemoval(removed);
		return true;
	}
	error = QStringLiteral("The development no longer exists."); return false;
}

void DaLegacyCity::PublishDevelopmentRemoval(const AuLegacyCity::Development& removed)
{
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	if(!world) return;
	const auto current = Snapshot();
	const auto surviving = std::find_if(current.developments.cbegin(), current.developments.cend(),
		[&removed](const AuLegacyCity::Development& development) { return development.id == removed.id && !development.demolished; });
	const bool siteSurvives = surviving != current.developments.cend();
	// Stations live in the world's frame. Demolition and decay share the same
	// occupant/hangar cleanup, after their city-state transaction commits.
	const auto* recipe = ConstructionRecipe(removed.industryId, removed.constructionProcessId);
	if(recipe)
	{
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(removed.location, removed.altitudeMSL),
			removed.facingRadians, nullptr, AuPoint(), placement);
		const double radius = recipe->buildRadius * FeetPerMeter() + 2.828427;
		DaAtomList occupants; world->ListSubatoms(occupants);
		for(auto* atom : occupants)
		{
			if(!siteSurvives && removed.industryId == 126)
				if(DaVessel* ship = dynamic_cast<DaVessel*>(atom))
					if(ship->IsDormant() && ship->IsMoored())
					{
						const AuPoint stored = placement.UnProject(ship->Location());
						if(ship->Location().Distance2(placement.Translation()) < 4 * radius * radius
							&& std::abs(stored.x) <= radius && std::abs(stored.y) <= radius) ship->Kill();
					}
			auto* occupant = dynamic_cast<DaCreature*>(atom);
			if(!occupant || occupant->Parent() != world || !occupant->IsLockedPose()) continue;
			const AuPoint local = placement.UnProject(occupant->Location());
			if(std::abs(local.x) <= radius && std::abs(local.y) <= radius
				&& local.z >= (removed.minimumDeck - 1) * AuLegacyBd::DeckHeight
				&& local.z < (removed.maximumDeck + 2) * AuLegacyBd::DeckHeight)
			{
				// A decayed level can leave the rest of the authored building
				// intact. Retain a station attachment if it still exists there.
				AuStation retained;
				if(!siteSurvives || !Station(*occupant, retained)) occupant->ExitConsole();
			}
		}
	}
	world->InvalidateEnvironmentRecursive();
}

bool DaLegacyCity::FetchConstructionMaterials(DaPerson& person, quint32 id, QString& error)
{ return OperateConstruction(&person,id,true,false,error); }
bool DaLegacyCity::ContributeConstructionLabor(DaPerson& person, quint32 id, QString& error, bool* accepted)
{ return OperateConstruction(&person,id,true,true,error,accepted); }

bool DaLegacyCity::ChangeRoadConstruction(DaPerson& person, quint32 id, quint8 process, QString& error)
{
	if(!ConstructionAuthority(*this,person,true,error)) return false;
	if(process!=2 && process!=3 && process!=4 && process!=5 && process!=7)
	{ error=QStringLiteral("Existing roads may be changed to dirt, asphalt, concrete, pressurized pavement or grading."); return false; }
	auto* world=dynamic_cast<DaWorldLL*>(Parent()); if(!world) return false;
	if(process==3 && world->OrbitZone()==OZONE_Inferno)
	{ error=QStringLiteral("Asphalt roads cannot be constructed in an Inferno orbit zone."); return false; }
	auto state=Snapshot();
	for(auto& dev : state.developments) if(dev.id==id)
	{
		// DpGlobeRoad::ChangeConstruction 0x652b20 leaves unfinished projects
		// intact and does not allow the grade-only development to be repaved.
		if(dev.industryId!=2 || !dev.components.isEmpty() || !dev.constructed)
		{ error=QStringLiteral("Finish this road's current construction before changing its pavement."); return false; }
		if(dev.constructionProcessId==5)
		{ error=QStringLiteral("A graded area cannot be repaved; build a road on its prepared terrain."); return false; }
		if(dev.constructionProcessId==process)
		{ error=QStringLiteral("This road already uses that construction process."); return false; }
		const quint8 expectedProcess=dev.constructionProcessId, expectedLevels=dev.completedLevels;
		dev.constructionProcessId=process; dev.materialId=process==3 ? 23 : 76;
		dev.completedLevels=0; dev.targetLevels=1; dev.constructed=false; dev.halted=false;
		const quint32 pavement=AuLegacyCityCatalogue::RoadPavementQuantity(dev.roadLengthMeters*FeetPerMeter(),dev.roadWidthMeters*FeetPerMeter());
		InitializeConstruction(dev,qMin(quint32(65535),(pavement+1)/2+4),AuLegacyCity::ConstructionEnvironment(*world,dev));
		return ReplaceFinishedDevelopment(dev,expectedProcess,expectedLevels,error);
	}
	error=QStringLiteral("The road no longer exists."); return false;
}

AuLegacyCity::CitizenConstructionFacts DaLegacyCity::GatherCitizenConstructionFacts(
	const AuLegacyCity::State& state, const AuLegacyCity::Development& development, qint64 now, bool materialsOnly) const
{
	AuLegacyCity::CitizenConstructionFacts facts;
	facts.developmentId = development.id;
	facts.completedLevels = development.completedLevels;
	facts.processId = development.constructionProcessId;
	facts.now = now;
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	if(!world || development.demolished || development.IsDestroyed() || development.components.isEmpty() || development.halted
		|| (!materialsOnly && !development.citizenWorker))
	{ facts.blocked = true; return facts; }
	facts.blocked = !materialsOnly && ConstructionThreat(*world, Id(), development, state.controllingEmpire) != 0;
	facts.ringworld = OnRingworld();
	facts.environment = AuLegacyCity::ConstructionEnvironment(*world, development);
	AuGlobeLL cityLL;
	if(world->LLOfLoc(cityLL, Location()))
		world->QueryNaturalResources(facts.natural, world->ResourceZone(cityLL.Longitude()));
	// DpDevelopment::OperatedByCitizens 0x651540 fetches only after current
	// site/material labor is exhausted. Ground items precede natural/stock.
	if(materialsOnly || (!development.laborRemaining && !facts.blocked))
		facts.groundItems = AuLegacyConstructionMaterials::ItemsAtSite(*world, Id(), development);
	quint32 possibleLabor = 4;
	for(const auto& component : development.components)
		if(component.effect == CE_DecreasesTime) possibleLabor += component.commodityId == 3 ? 1 : 5;
	if(!materialsOnly && development.completedLevels + 1 < development.targetLevels && development.laborRemaining <= possibleLabor)
	{
		auto next = development;
		++next.completedLevels;
		facts.nextPreparation = SitePreparationLabor(*world, next);
	}
	return facts;
}

bool DaLegacyCity::ApplyCitizenConstruction(AuLegacyCity::State& state, AuLegacyCity::Development& development,
	AuItemHash& inventory, AuLegacyCity::ProductionState& production,
	const AuLegacyCity::CitizenConstructionFacts& facts, bool& physicalChanged,
	AuLegacyConstructionMaterials::Batch& materials, bool performLabor) const
{
	physicalChanged = false;
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!catalogue || (performLabor && (facts.blocked || !development.citizenWorker)) || development.id != facts.developmentId
		|| development.completedLevels != facts.completedLevels || development.constructionProcessId != facts.processId
		|| development.demolished || development.halted || development.components.isEmpty()) return false;
	// A completed military base adds a flag. Reject work before consuming
	// world materials when the bounded state cannot accept that completion.
	if(performLabor && development.industryId == 10 && state.flags.size() >= 4096) return false;
	AuLegacyCity::ProductionProcess components;
	components.buildingTechnology = 0;
	components.laborNeeded = development.laborRemaining;
	for(const auto& source : development.components)
	{
		AuLegacyCity::ProductionComponent component;
		component.commodityId = source.commodityId;
		component.effect = source.effect;
		component.quality = source.quality;
		component.required = source.quantity;
		component.applied = source.applied;
		components.components.append(component);
	}
	bool changed = false;
	if(!performLabor || !components.laborNeeded)
	{
		changed = materials.Fetch(facts.groundItems, *catalogue, components);
		changed |= AuLegacyCity::FetchConstructionMaterials(*catalogue, components, inventory, production,
			facts.natural, facts.ringworld);
	}
	components.laborNeeded = qMin(65535U, components.laborNeeded);
	if(performLabor && components.laborNeeded)
	{
		const auto electricity = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(3)));
		const bool hasPower = facts.ringworld || inventory.RawCount(electricity);
		bool missingTool = false;
		for(const auto& component : components.components)
			if(component.effect == CE_Required && !component.required && !component.applied)
				if(component.commodityId == 3 ? !hasPower
					: !AuLegacyCity::HasProductionTool(*catalogue, component.commodityId, production, inventory)) missingTool = true;
		if(!missingTool)
		{
			quint32 labor = 4;
			for(auto& component : components.components)
			{
				if(component.effect == CE_DecreasesTime)
				{
					const bool tool = component.commodityId == 3 ? hasPower
						: AuLegacyCity::UseProductionTool(*catalogue, component.commodityId, production, inventory);
					component.applied = tool ? 1 : 0;
					if(tool) labor += component.commodityId == 3 ? 1 : 5;
				}
				else if(component.effect == CE_Required && !component.required && !component.applied)
					component.applied = component.commodityId == 3 ? quint32(hasPower)
						: quint32(AuLegacyCity::UseProductionTool(*catalogue, component.commodityId, production, inventory));
			}
			components.laborNeeded -= qMin(components.laborNeeded, labor);
			changed = true;
		}
	}
	const auto laborBefore = development.laborRemaining;
	development.laborRemaining = qMin(65535U, components.laborNeeded);
	for(int index = 0; index < development.components.size(); ++index)
	{
		auto& destination = development.components[index];
		const auto& source = components.components[index];
		changed |= destination.quality != source.quality || destination.applied != source.applied;
		destination.quality = source.quality;
		destination.applied = source.applied;
	}
	if(performLabor && !development.laborRemaining && ComponentsComplete(development))
	{
		++development.completedLevels;
		ConstructedDecks(development);
		if(development.completedLevels < development.targetLevels)
			InitializeConstruction(development, facts.nextPreparation, facts.environment);
		else development.components.clear();
		if(development.industryId == 10)
		{
			AuLegacyCity::Flag flag;
			flag.empire = state.controllingEmpire;
			flag.location = development.location;
			flag.level = 30;
			flag.capturedAt = facts.now;
			state.flags.append(flag);
		}
		state.lastEmployment = 0;
		changed = physicalChanged = true;
	}
	return changed || laborBefore != development.laborRemaining;
}

bool DaLegacyCity::OperateConstruction(DaPerson* person, quint32 id, bool fetch, bool labor, QString& error, bool* accepted)
{
	AuLegacyFinanceTransfer transfer(person);
	if(accepted) *accepted=false;
	if(person && !ConstructionAuthority(*this,*person,false,error)) return false;
	auto* world = dynamic_cast<DaWorldLL*>(Parent()); if(!world) return false;
	const auto before = Snapshot();
	auto original = std::find_if(before.developments.cbegin(),before.developments.cend(),[id](const AuLegacyCity::Development& dev){return dev.id==id;});
	if(original == before.developments.cend()) { error = QStringLiteral("The development no longer exists."); return false; }
	if(person)
	{
		AuMatrix4x4 actor;
		if(!person->GetTransformRelativeToParent(actor,world)) return false;
		AuMatrix4x4 site;
		world->BuildingConstructionTransform(world->LocOfLL(original->location,original->altitudeMSL),original->facingRadians,nullptr,AuPoint(),site);
		AuGlobeLL actorLL;
		if(!world->LLOfLoc(actorLL,actor.Translation())) return false;
		const AuPoint local=site.UnProject(world->LocOfLL(actorLL,original->altitudeMSL));
		const double actorAltitude=world->AltitudeMSL(actor.Translation());
		const auto* recipe=ConstructionRecipe(original->industryId,original->constructionProcessId);
		const double halfWidth=original->industryId==2 ? original->roadWidthMeters*FeetPerMeter()/2
			: original->industryId==129 ? original->biodomeRadiusMeters*FeetPerMeter()+AuLegacyBd::Biodome::ContainmentMargin
			: recipe ? recipe->buildRadius*FeetPerMeter()+2.828427 : 0;
		const double halfLength=original->industryId==2 ? original->roadLengthMeters*FeetPerMeter()/2 : halfWidth;
		const double baseAltitude=original->industryId==2 ? original->roadStartAltitudeMSL+(original->roadEndAltitudeMSL-original->roadStartAltitudeMSL)
			*qBound(0.0,(local.y+halfLength)/(2*halfLength),1.0) : original->altitudeMSL;
		double height=actorAltitude-baseAltitude;
		// Farm fields extend beyond the small leveled building site. Labor
		// there follows the actual terrain, rather than the farmhouse plane.
		if(original->industryId==30 && qMax(std::abs(local.x),std::abs(local.y))
			> TerrainLevelRadius(original->industryId,*AuLegacyCityCatalogue::BuiltIn(),original->constructionProcessId)+2.828427)
			height=actorAltitude-world->TerrainAltitudeMSL(actorLL);
		if(std::abs(local.x)>halfWidth || std::abs(local.y)>halfLength || (original->industryId==129 && std::hypot(local.x,local.y)>halfWidth)
			|| height<(original->minimumDeck-1)*AuLegacyBd::DeckHeight
			|| height>(original->industryId==129 ? AuLegacyBd::Biodome::RoofHeight(original->biodomeRadiusMeters*FeetPerMeter(),std::hypot(local.x,local.y))
				: (original->maximumDeck+2)*AuLegacyBd::DeckHeight))
		{ error.clear(); return false; } // Leaving the site stops continuous work silently.
	}
	const int threat=ConstructionThreat(*world,Id(),*original,person ? person->EmpireId() : EmpireId());
	if(threat)
	{ error=threat==1 ? QStringLiteral("STOP! Wild Animal Present") : QStringLiteral("STOP! Enemy Unit Present"); return false; }
	quint32 nextPreparation=1, possibleLabor=4;
	for(const auto& component : original->components)
		if(component.effect==CE_DecreasesTime) possibleLabor+=component.commodityId==3 ? 1 : AuItem::GetLaborBoost();
	if(original->completedLevels+1<original->targetLevels && original->laborRemaining<=possibleLabor)
	{
		// CompleteConstruction 0x510830 repeats the original preparation
		// calculation before ContinueConstruction starts each queued level.
		// Only sample when this effort could finish the current level.
		auto next=*original; ++next.completedLevels; nextPreparation=SitePreparationLabor(*world,next);
	}
	AuGlobeLL cityLL;
	if(!world->LLOfLoc(cityLL,Location())) return false;
	AuZoneResource natural; world->QueryNaturalResources(natural,world->ResourceZone(cityLL.Longitude()));
	const quint8 environment = AuLegacyCity::ConstructionEnvironment(*world,*original);
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn(); if(!catalogue) return false;
	const bool ringworld = OnRingworld();
	quint16 completionRecipe = 0;
	if(labor && AuLegacyCity::ManufacturingSlots(original->industryId, original->completedLevels + 1)
		> AuLegacyCity::ManufacturingSlots(original->industryId, original->completedLevels))
	{
		AuMatrix4x4 placement;
		const auto center = world->LocOfLL(original->location, original->altitudeMSL);
		world->BuildingConstructionTransform(center, original->facingRadians, nullptr, AuPoint(), placement);
		const auto* construction = ConstructionRecipe(original->industryId, original->constructionProcessId);
		const double radius = construction ? construction->buildRadius * FeetPerMeter() : 0;
		completionRecipe = AuLegacyCity::DefaultProductionRecipe(*catalogue, original->industryId, [&](quint16 historical) {
			return world->TestRockResource(placement, center, AuPoint(radius, radius, radius),
				COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(historical))));
		});
	}
	const auto groundItems=fetch ? AuLegacyConstructionMaterials::ItemsAtSite(*world,Id(),*original) : QVector<DaItem*>();
	QHash<quint16,AuGearPos> ready;
	if(person && labor)
		for(const auto& component : original->components)
			if(component.commodityId != 3 && (component.effect == CE_DecreasesTime
				|| (component.effect == CE_Required && !component.quantity)))
				ready.insert(component.commodityId,person->FindReadyItem(
					COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(component.commodityId)))));
	AuLegacyConstructionMaterials::Batch materials;
	QVector<AuGearPos> wornGear;
	double salary=0,salaryReward=0;
	bool contributed=false;
	QWriteLocker lock(&m_CityLock);
	AuLegacyCity::State state=m_City;
	auto found = std::find_if(state.developments.begin(),state.developments.end(),[id](const AuLegacyCity::Development& dev){return dev.id==id;});
	if(found == state.developments.end() || found->components.isEmpty() || found->demolished)
	{ return false; }
	if(found->halted) { return false; }
	// Completing a military base appends its flag. Reject before touching
	// loose world cargo when that append would exceed the state codec bound.
	if(labor && found->industryId == 10 && state.flags.size() >= 4096)
	{ error = QStringLiteral("This city has reached its flag capacity; this military base cannot be completed."); return false; }
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	AuItemHash inventory;
	AuLegacyCity::ProductionState production;
	AuLegacyCity::AccountingState accounting;
	if(!AuLegacyCity::ReadCityInventory(state.inventory,*catalogue,inventory,error)
		|| !AuLegacyCity::DecodeProductionState(*catalogue,state.manufacturing,production,error)
		|| !AuLegacyCity::DecodeAccounting(state.accounting,accounting,error)) return false;
	if(found->completedLevels!=original->completedLevels || found->constructionProcessId!=original->constructionProcessId
		|| (found->completedLevels+1<found->targetLevels && found->laborRemaining<=possibleLabor && original->laborRemaining>possibleLabor))
	{ return false; }
	if(accepted) *accepted=true;
	// Keep the one-second cadence independently of clock-second boundaries.
	// Allow a quarter second of arrival jitter, but advance the nominal effort
	// time by a full second so repeated early packets cannot speed up work.
	const qint64 previousLabor = person && labor ? m_ConstructionLaborTimes.value(person->Id().GetID(), 0) : 0;
	if(person && labor && now + 250 < previousLabor + 1000)
	{ error.clear(); return false; }
	auto& dev = *found; bool changed = false, physicalChanged = false;
	AuLegacyCity::ProductionProcess components;
	components.laborNeeded=dev.laborRemaining;
	for(const auto& source : dev.components)
	{
		AuLegacyCity::ProductionComponent component;
		component.commodityId=source.commodityId; component.effect=source.effect;
		component.quality=source.quality; component.required=source.quantity; component.applied=source.applied;
		components.components.append(component);
	}
	if(fetch)
	{
		// ManufactureFetch(...,99) -> 0x516200: loose items/direct contents,
		// then city-zone natural resources, ringworld power, vehicles and stock.
		// Carried cargo is not a source; personal equipment supplies labor tools.
		materials.Fetch(groundItems,*catalogue,components);
		AuLegacyCity::FetchConstructionMaterials(*catalogue,components,inventory,production,natural,ringworld);
	}
	components.laborNeeded=qMin(65535U,components.laborNeeded);
	if(labor && components.laborNeeded)
	{
		bool missingTool = false; int boost = 0;
		const bool hasPower=ringworld || inventory.RawCount(COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(3))));
		// Verify every unsatisfied required modifier before wearing any tool.
		// DpDevelopment::ApplyConstructionLabor, AuAtom13 0x64b390.
		for(const auto& component : components.components)
		{
			if(component.effect != CE_Required || component.required || component.applied) continue;
			const bool available = component.commodityId == 3 ? hasPower : ready.value(component.commodityId).IsValid()
				|| AuLegacyCity::HasProductionTool(*catalogue,component.commodityId,production,inventory);
			if(!available) missingTool = true;
		}
		if(!missingTool)
		for(auto& component : components.components)
		{
			if((component.effect != CE_Required || component.required) && component.effect != CE_DecreasesTime) continue;
			if(component.effect == CE_Required && component.applied) continue;
			bool tool=false;
			if(component.commodityId == 3) tool=hasPower;
			else if(ready.value(component.commodityId).IsValid())
			{ tool=true; wornGear.append(ready.value(component.commodityId)); }
			else tool=AuLegacyCity::UseProductionTool(*catalogue,component.commodityId,production,inventory);
			component.applied=tool ? 1 : 0;
			if(component.effect == CE_DecreasesTime && component.applied)
				boost+=component.commodityId == 3 ? 1 : AuItem::GetLaborBoost();
		}
		if(!missingTool)
		{
			components.laborNeeded-=qMin(components.laborNeeded,quint32(4+boost));
			contributed=true;
			if(person)
			{
				dev.lastPlayerLabor=now;
				// DaWorldLL::ApplyConstructionLabor 0x50df40 pays one crono
				// per successful effort, from public works or the citizen bank.
				const bool governmentWorks=dev.industryId == 2 || (dev.industryId >= 10 && dev.industryId <= 12)
					|| dev.industryId == 123 || dev.industryId == 128;
				const float balance=float(governmentWorks ? accounting.accounts.government : accounting.accounts.citizens);
				const float gross=qMin(1.0f,balance);
				salaryReward=double(1.0f-gross);
				if(governmentWorks) accounting.accounts.Debit(AuLegacyCity::GovernmentExpense::Works,double(gross));
				else accounting.accounts.Debit(AuLegacyCity::CitizenExpense::Salary,double(gross));
				const float tax=(accounting.taxes.income/100.0f)*gross;
				accounting.accounts.Credit(AuLegacyCity::GovernmentIncome::IncomeTax,double(tax),accounting.taxes.hasCapital);
				salary=double(gross-tax);
			}
		}
	}
	dev.laborRemaining=qMin(65535U,components.laborNeeded);
	for(int index=0;index<dev.components.size();++index)
	{
		dev.components[index].quality=components.components[index].quality;
		dev.components[index].applied=components.components[index].applied;
	}
	if(labor && !dev.laborRemaining && ComponentsComplete(dev))
	{
		const auto priorProcessCount = AuLegacyCity::ManufacturingSlots(dev.industryId, dev.completedLevels);
		++dev.completedLevels; ConstructedDecks(dev); changed = physicalChanged = true;
		if(dev.completedLevels < dev.targetLevels) InitializeConstruction(dev,nextPreparation,environment);
		else dev.components.clear();
		// CompleteConstruction 0x510830 creates newly available process slots
		// immediately, including the first mine/well's site-specific default.
		for(quint16 slot = priorProcessCount; slot < AuLegacyCity::ManufacturingSlots(dev.industryId, dev.completedLevels); ++slot)
		{
			if(std::any_of(production.processes.cbegin(), production.processes.cend(), [&dev, slot](const AuLegacyCity::ProductionProcess& item) {
				return item.developmentId == dev.id && item.slot == slot; })) continue;
			quint16 recipeId = completionRecipe;
			const auto first = std::find_if(production.processes.cbegin(), production.processes.cend(), [&dev](const AuLegacyCity::ProductionProcess& item) {
				return item.developmentId == dev.id && item.slot == 0; });
			if(dev.selectedManufacturingRecipe) recipeId = dev.selectedManufacturingRecipe;
			else if(first != production.processes.cend()) recipeId = first->processId;
			const auto* recipe = catalogue->ManufacturingProcess(AuLegacyCity::ManufacturingProcessId(recipeId));
			if(!recipe) continue;
			AuLegacyCity::ProductionProcess process;
			process.developmentId = dev.id; process.slot = slot; process.enabled = dev.manufacturingCitizenEnabled;
			if(AuLegacyCity::InitializeProductionProcess(*catalogue, process, recipeId,
				AuLegacyCity::TechnologyOfProduct(dev.industryId, dev.technology, recipe->commodity.value, state.developments)))
				production.processes.append(process);
		}
		if(dev.industryId == 10)
		{
			AuLegacyCity::Flag flag; flag.empire=state.controllingEmpire; flag.location=dev.location;
			flag.level=30; flag.capturedAt=now; state.flags.append(flag);
		}
		state.lastEmployment=0;
	}
	QByteArray checked;
	if(!AuLegacyCity::WriteCityInventory(inventory,state.inventory,error)
		|| !AuLegacyCity::EncodeProductionState(*catalogue,production,state.manufacturing,error)
		|| !AuLegacyCity::EncodeAccounting(accounting,state.accounting,error)
		|| !AuLegacyCity::EncodeState(state,checked,error)) return false;
	QByteArray previous;
	if(!AuLegacyCity::EncodeState(m_City,previous,error)) return false;
	changed=previous!=checked;
	if(!materials.Commit(error)) return false;
	if(changed)
	{
		m_City=state; ++m_CityRevision;
		if(person && contributed)
		{
			m_ConstructionLaborTimes.insert(person->Id().GetID(), qMax(now, previousLabor + 1000));
			if(m_ConstructionLaborTimes.size()>4096)
				for(auto it=m_ConstructionLaborTimes.begin();it!=m_ConstructionLaborTimes.end();)
					if(now-it.value()>60000) it=m_ConstructionLaborTimes.erase(it); else ++it;
		}
	}
	lock.unlock();
	materials.Finalize();
	if(person)
	{
		for(const auto& position : wornGear) person->UseGearItem(position,IPS_Item);
		if(salaryReward>0) person->Reward(salaryReward,REW_Salary);
		if(salary>0) person->CreditAccount(salary);
	}
	if(changed) SetModified();
	if(physicalChanged) world->InvalidateEnvironmentRecursive();
	return changed;
}

bool DaLegacyCity::TestRoadConnection(const DaLegacyCity& other) const
{
	if(this == &other) return true;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || other.Parent() != world) return false;
	const auto mine = Snapshot(), theirs = other.Snapshot();
	const auto eligible = [](const AuLegacyCity::Development& road) {
		// FINDDEV 0x1a excludes unfinished roads and landscaping, but includes
		// both road strips and slabs (DpRoad::TestFindFilter 0x655fe0).
		return road.industryId == 2 && !road.demolished && road.components.isEmpty()
			&& road.constructionProcessId != 5 && road.constructionProcessId != 74
			&& road.constructionProcessId != 80 && road.constructionProcessId != 81;
	};
	const auto ends = [world](const AuLegacyCity::Development& road, AuGlobeLLF& first, AuGlobeLLF& last) {
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(road.location, road.altitudeMSL), road.facingRadians, nullptr, AuPoint(), placement);
		const double halfLength = road.roadLengthMeters * FeetPerMeter() / 2;
		return world->LLOfLoc(first, placement.Project(AuPoint(0, -halfLength, 0)))
			&& world->LLOfLoc(last, placement.Project(AuPoint(0, halfLength, 0)));
	};
	for(const auto& road : mine.developments)
	{
		if(!eligible(road)) continue;
		AuGlobeLLF first, last;
		if(!ends(road, first, last)) continue;
		for(const auto& target : theirs.developments)
		{
			if(!eligible(target)) continue;
			AuGlobeLLF targetFirst, targetLast;
			if(ends(target, targetFirst, targetLast)
				&& (RoadContains(*world, target, targetFirst, targetLast, first, 0)
					|| RoadContains(*world, target, targetFirst, targetLast, last, 0))) return true;
		}
	}
	return false;
}

void DaLegacyCity::Tock(const AuTime& last, const AuTime& now, const AuScripts& scripts, DtTockTransactions& transactions)
{
	if(!g_Au.IsLegacyGeneration() || !g_Au.IsSceneWorker()) return;
	DaAtom::Tock(last,now,scripts,transactions);
	if(IsDead()) return;
	TockPolitics(now.MSecsSinceEpoch());
	if(IsDead() || !last.IsNewPeriod(now,1000,Id().GetID())) return;
	bool monitorTrade = false;
	{
		QWriteLocker lock(&m_CityLock);
		if(!m_TradeMonitored || last.IsNewPeriod(now, 15 * d_MSecPerMin, Id().GetID()))
		{ m_TradeMonitored = true; monitorTrade = true; }
	}
	if(monitorTrade)
	{
		g_Au.MonitorChannel(AuCommStdChannel::TradeChannelName(), Id());
		g_Au.MonitorChannel(AuCommStdChannel::HailChannelName(), Id());
	}
	// DaAtom::Tock advances the atom clock even when the one-second economy
	// gate skips this call. Retain the last actual economy time so minute
	// boundaries still reach the six-minute broker/service import schedule.
	const AuTime previousEconomy = m_LastEconomyTock.IsNull() ? last : m_LastEconomyTock;
	m_LastEconomyTock = now;
	TockBuildings(now.MSecsSinceEpoch());
	TockLifecycle(previousEconomy.MSecsSinceEpoch(), now.MSecsSinceEpoch());
	if(IsDead()) return;
	if(!previousEconomy.IsNull()
		&& (previousEconomy.MSecsSinceEpoch() + Id().GetID()) / d_MSecPerHr
			!= (now.MSecsSinceEpoch() + Id().GetID()) / d_MSecPerHr)
		PostCityBountyJob();
	TockEconomy(previousEconomy.MSecsSinceEpoch(), now.MSecsSinceEpoch());
	if(!previousEconomy.IsNull()
		&& previousEconomy.MSecsSinceEpoch() / d_MSecPerMin != now.MSecsSinceEpoch() / d_MSecPerMin)
		TockSensors();
	TockStationOperators();
	TockGarrison();
	TockDefenses();
	if(last.IsNewPeriod(now, 5000, Id().GetID())) TockHospitalPatients();
}

void DaLegacyCity::SetName(const QString& name)
{
	if(!g_Au.IsLegacyGeneration()) return;
	QWriteLocker lock(&m_CityLock);
	if(m_City.name == name) return;
	auto candidate = m_City;
	candidate.name = name;
	QByteArray checked; QString error;
	if(!AuLegacyCity::EncodeState(candidate, checked, error)) { qWarning() << error; return; }
	// A rename changes only the name. Publishing an earlier full snapshot here
	// would overwrite concurrent bank, levy, import or population transactions.
	m_City.name = name;
	++m_CityRevision;
	lock.unlock(); SetModified();
}

bool DaLegacyCity::ApplyPayload(const QByteArray& bytes, QString& error)
{
	AuLegacyCity::State state;
	if(!g_Au.IsLegacyGeneration()) return false;
	const auto previous = Snapshot();
	if(!AuLegacyCity::DecodeState(bytes, state, error, &previous) || !ValidateDesigns(state, error)) return false;
	QWriteLocker lock(&m_CityLock);
	state.lastVisit = qMax(state.lastVisit, m_City.lastVisit);
	m_City = state; ++m_CityRevision;
	return true;
}

bool DaLegacyCity::ValidateStateData(const QByteArray& bytes, QString& error)
{
	AuLegacyCity::State state;
	return AuLegacyCity::DecodeState(bytes, state, error) && ValidateDesigns(state, error);
}

void DaLegacyCity::operator>>(QDataStream& out) const
{
	DaAtom::operator>>(out);
	QByteArray bytes; QString error;
	if(!AuLegacyCity::EncodeState(Snapshot(), bytes, error)) out.setStatus(QDataStream::WriteFailed);
	WriteEnvelope(out, bytes);
	WriteDefenseState(out);
}
void DaLegacyCity::operator<<(QDataStream& in)
{
	DaAtom::operator<<(in);
	QByteArray bytes; QString error;
	if(!ReadEnvelope(in, bytes) || !ApplyPayload(bytes, error)) in.setStatus(QDataStream::ReadCorruptData);
	if(in.status() == QDataStream::Ok && !ReadDefenseState(in)) in.setStatus(QDataStream::ReadCorruptData);
}
void DaLegacyCity::TxUpdate(QDataStream& out, const AuTime& lastUpdate,
	const AuElapsedTimer& lastTx, const DaPerson& sceneAtom)
{
	DaAtom::TxUpdate(out, lastUpdate, lastTx, sceneAtom);
	auto state = Snapshot();
	state.capacitor = float(StationElectricity(state.inventory));
	// Public physical state is replicated. Accounts, inventory and report history
	// remain on the authority; later report requests must authorize their reader.
	state.inventory.clear(); state.manufacturing.clear(); state.accounting.clear(); state.reportHistory.clear();
	state.pendingEvents.clear();
	QByteArray bytes; QString error;
	if(!AuLegacyCity::EncodeState(state, bytes, error)) out.setStatus(QDataStream::WriteFailed);
	WriteEnvelope(out, bytes);
	WriteDefenseState(out);
}
void DaLegacyCity::RxUpdate(QDataStream& in, bool firstUpdate)
{
	Q_UNUSED(firstUpdate);
	QByteArray bytes; QString error;
	if(!ReadEnvelope(in, bytes) || !ApplyPayload(bytes, error)) in.setStatus(QDataStream::ReadCorruptData);
	if(in.status() == QDataStream::Ok && !ReadDefenseState(in)) in.setStatus(QDataStream::ReadCorruptData);
}
bool DaLegacyCity::Refresh(DaAtom* counterpart, AuAtomRenderInfo* ari)
{
	auto* city = dynamic_cast<DaLegacyCity*>(counterpart);
	if(!city) return false;
	DaAtom::Refresh(counterpart, ari);
	CopyDefenseState(*city);
	auto state = city->Snapshot();
	{ QWriteLocker lock(&m_CityLock); state.lastVisit = qMax(state.lastVisit, m_City.lastVisit); m_City = state; ++m_CityRevision; }
	if(ari)
	{
		{
			QMutexLocker lock(&m_Runtime->lock);
			if(!m_Runtime->asynchronous)
			{
				m_Runtime->asynchronous = true;
				m_Runtime->builtRevision = 0; // Synchronous results have no prepared graphics.
			}
		}
		UpdateSiteTerrain(*ari);
	}
	return false;
}

void DaLegacyCity::Insert(QSqlDatabase& db) const { Store(db, true); }
void DaLegacyCity::Update(QSqlDatabase& db) const { Store(db, false); }
void DaLegacyCity::Store(QSqlDatabase& db, bool insert) const
{
	if(IsDead() || !g_Au.IsLegacyGeneration()) return;
	const auto state = Snapshot(); QByteArray bytes; QString error;
	if(!AuLegacyCity::EncodeState(state, bytes, error)) { qWarning() << error; return; }
	const AuAtomPos pos(Pos()); const auto loc = pos.Translation(), rot = pos.Rotation();
	QSqlQuery query(db);
	query.prepare(insert
		? QStringLiteral("INSERT INTO a_LegacyCity(id,idp,locX,locY,locZ,rotX,rotY,rotZ,timeCreate,timeModified,timeTock,timeDeath,name,controllingEmpire,allegianceEmpire,population,satisfaction,stateVersion,stateData,reportHistory) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)")
		: QStringLiteral("UPDATE a_LegacyCity SET idp=?,locX=?,locY=?,locZ=?,rotX=?,rotY=?,rotZ=?,timeModified=?,timeTock=?,timeDeath=?,name=?,controllingEmpire=?,allegianceEmpire=?,population=?,satisfaction=?,stateVersion=?,stateData=?,reportHistory=? WHERE id=?"));
	if(insert) query.addBindValue(Id().GetID());
	query.addBindValue(pos.ParentId().GetID());
	for(double v : {loc.x, loc.y, loc.z, rot.x, rot.y, rot.z}) query.addBindValue(FuzzyClamp(v));
	if(insert) query.addBindValue(CreatedTime().UTC());
	query.addBindValue(ModifyTime().UTC()); query.addBindValue(TockTime().UTC()); query.addBindValue(DeathTime().UTC());
	query.addBindValue(state.name); query.addBindValue(state.controllingEmpire); query.addBindValue(state.allegianceEmpire);
	query.addBindValue(state.population); query.addBindValue(state.satisfaction); query.addBindValue(AuLegacyCity::StateVersion);
	query.addBindValue(bytes);
	// A null QByteArray binds as SQL NULL, but reportHistory requires a non-null bytea.
	query.addBindValue(state.reportHistory.isNull() ? QByteArray("") : state.reportHistory);
	if(!insert) query.addBindValue(Id().GetID());
	if(!query.exec()) qWarning() << "Legacy city persistence failed:" << Id() << query.lastError().text();
	else if(!insert && !query.numRowsAffected()) Insert(db);
}

bool DaLegacyCity::LoadSubatoms(AuEther& ether, QSqlDatabase& db, const AuId& world, QString* error)
{
	if(!g_Au.IsLegacyGeneration()) { if(error) *error = QStringLiteral("Legacy city loader called for a Modern universe."); return false; }
	QSqlQuery query(db);
	query.prepare(QStringLiteral("SELECT id,locX,locY,locZ,rotX,rotY,rotZ,timeCreate,timeModified,timeTock,timeDeath,stateVersion,stateData,name,controllingEmpire,allegianceEmpire,population,satisfaction,reportHistory FROM a_LegacyCity WHERE idp=?"));
	query.addBindValue(world.GetID());
	if(!query.exec()) { if(error) *error = query.lastError().text(); return false; }
	QVector<QSharedPointer<DaLegacyCity>> pending;
	while(query.next())
	{
		QSharedPointer<DaLegacyCity> city(new DaLegacyCity);
		QString failure;
		if(!AuLegacyCity::SupportedStateVersion(query.value(11).toUInt())
			|| !city->ApplyPayload(query.value(12).toByteArray(), failure))
		{ if(error) *error = QStringLiteral("Invalid saved legacy city %1: %2").arg(query.value(0).toString(), failure); return false; }
		const auto state = city->Snapshot();
		if(state.name != query.value(13).toString() || state.controllingEmpire != query.value(14).toUInt()
			|| state.allegianceEmpire != query.value(15).toUInt() || state.population != query.value(16).toInt()
			|| state.satisfaction != query.value(17).toInt() || state.reportHistory != query.value(18).toByteArray())
		{ if(error) *error = QStringLiteral("Legacy city indexed summary disagrees with its state envelope."); return false; }
		city->SetId(AuId(query.value(0).toUInt()));
		city->SetPosAndOrient(AuAtomPos(world, query.value(1).toDouble(), query.value(2).toDouble(), query.value(3).toDouble(),
			query.value(4).toDouble(), query.value(5).toDouble(), query.value(6).toDouble()));
		city->SetCreatedTime(query.value(7).toDateTime().toUTC()); city->SetModifyTime(query.value(8).toDateTime().toUTC());
		city->SetTockTime(query.value(9).toDateTime().toUTC()); city->SetDeathTime(query.value(10).toDateTime().toUTC());
		// The original loader used the parent world's creation time when no
		// visit had ever been recorded, and clamped future saved visits to now.
		const qint64 now = AuTime::CurrentMSecsSinceEpoch();
		{
			QWriteLocker lock(&city->m_CityLock);
			// DaCity's constructor 0x26b710 initializes these caches, and
			// LoadSubatoms 0x29c8b0 restores neither them nor the vehicle list.
			// ApplyPayload/Refresh deliberately retain them during live transfers.
			AuLegacyCity::ProductionState production;
			AuLegacyCity::AccountingState accounting;
			if(!AuLegacyCity::DecodeProductionState(*AuLegacyCityCatalogue::BuiltIn(), city->m_City.manufacturing, production, failure)
				|| !AuLegacyCity::DecodeAccounting(city->m_City.accounting, accounting, failure))
			{ if(error) *error = QStringLiteral("Invalid saved legacy city economy: %1").arg(failure); return false; }
			production.vehicles.clear();
			accounting.taxes = AuLegacyCity::TaxRates();
			accounting.powerRequested = 0;
			accounting.tributeSentToday = false;
			accounting.unemployed = std::numeric_limits<quint32>::max();
			accounting.foodPerMeal = 0;
			city->m_City.lastEmployment = 0;
			// Original development streams omit the constructor's employee cache.
			for(auto& development : city->m_City.developments) development.employees = 0;
			// The durable meal timestamp is clamped to the load time, matching
			// the original loader; funded work and ledger activity survive.
			city->m_City.lastPopulationCycle = qMin(city->m_City.lastPopulationCycle, now);
			accounting.lastPopulationCycle = city->m_City.lastPopulationCycle;
			if(!AuLegacyCity::EncodeProductionState(*AuLegacyCityCatalogue::BuiltIn(), production, city->m_City.manufacturing, failure)
				|| !AuLegacyCity::EncodeAccounting(accounting, city->m_City.accounting, failure))
			{ if(error) *error = QStringLiteral("Could not initialize legacy city economy: %1").arg(failure); return false; }
			if(!city->m_City.lastVisit)
			{
				if(const DaAtom* parent = ether.FindAtom(world))
					city->m_City.lastVisit = parent->CreatedTime().MSecsSinceEpoch();
			}
			else if(city->m_City.lastVisit > now) city->m_City.lastVisit = now;
		}
		pending.append(city);
	}
	// Ownership passes to the ether only after every row has validated.
	for(auto& item : pending)
	{
		auto* city = new DaLegacyCity(*item);
		city->ConnectSignals(); ether.AddAtom(city); city->SetNormal();
	}
	return true;
}

bool DaLegacyCity::RoughExtents(AuBox& extents) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world) return false;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->EnsureCollisionBounds(*this, *world);
	AuPoint minimum, maximum; bool any = false;
	const auto worldToCity = Transform().Inverse();
	for(const auto& proxy : m_Runtime->collisionProxies)
	{
		AuBox box(proxy.minimum, proxy.maximum); box.Transform(worldToCity);
		AuPoint a, b; box.GetMinMax(a, b);
		minimum = any ? minimum.Min(a) : a; maximum = any ? maximum.Max(b) : b; any = true;
	}
	if(any) extents.SetFromMinMax(minimum, maximum);
	return any;
}

bool DaLegacyCity::IsPathBlocked(const AuPoint& from, const AuPoint& to) const
{
	AuPoint hit, normal;
	return const_cast<DaLegacyCity*>(this)->IsPathBlocked(from, to, hit, normal, nullptr);
}

bool DaLegacyCity::IsSightTarget(const DaAtom* observer) const
{ return g_Au.IsLegacyGeneration() && observer != this; }

DaAtom* DaLegacyCity::SightTarget(const DaAtom* observer, const AuPoint& eye,
	const AuMatrix4x4& model, DaAtom* best, AuPoint& sighted, unsigned int& part,
	bool& shield, AuPoint* surfaceNormal) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !IsSightTarget(observer)) return best;
	const auto worldToObserver = model * Transform().Inverse();
	const auto observerToWorld = worldToObserver.Inverse();
	{
		QMutexLocker shieldLock(&m_Runtime->defenseLock);
		const double radius = 500 * FeetPerMeter();
		for(const auto& bubble : m_Runtime->shields)
		{
			if(!bubble.enabled || bubble.charge <= 0) continue;
			const AuPoint center = worldToObserver.Project(bubble.center);
			if(eye.Distance2(center) <= radius * radius) continue;
			AuPoint first, second;
			if(AuSphere(center, radius).Intersect(eye, sighted, first, second) <= 0
				|| eye.Distance2(first) >= eye.Distance2(sighted)) continue;
			sighted = first; part = bubble.development; shield = true; best = const_cast<DaLegacyCity*>(this);
			if(surfaceNormal) { *surfaceNormal = first - center; surfaceNormal->Unit(); }
		}
	}
	QMutexLocker lock(&m_Runtime->lock);
	if(!m_Runtime->CollisionInRange(*this, *world, observerToWorld.Project(eye),
		observerToWorld.Project(sighted), 2000 * FeetPerMeter())) return best;
	m_Runtime->Ensure(*this, true);
	for(const auto& building : m_Runtime->buildings)
	{
		if(!m_Runtime->CurrentCollision(building)) continue;
		if(!building.sight || !building.sight->IsValid()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		const auto transform = worldToObserver * placement;
		const auto source = transform.UnProject(eye);
		const auto target = transform.UnProject(sighted);
		const AuBox box(Point(building.mesh.minimum), Point(building.mesh.maximum));
		AuPoint first, second;
		if(!box.IsPointInside(source) && !box.IsPointInside(target)
			&& !box.SegmentIntersection(source, target, first, second)) continue;
		AuPoint hit, faceNormal;
		if(!building.sight->IntersectSightSegment(source, target, hit, surfaceNormal ? &faceNormal : nullptr)) continue;
		const auto location = transform.Project(hit);
		if(location.Distance2(eye) >= sighted.Distance2(eye)) continue;
		sighted = location; part = building.state.id; shield = false; best = const_cast<DaLegacyCity*>(this);
		if(surfaceNormal) *surfaceNormal = transform.ProjectVector(faceNormal);
	}
	return best;
}

bool DaLegacyCity::IsPathBlocked(const AuPoint& from, const AuPoint& to, AuPoint& hit,
	AuPoint& normal, const DaAtom* actor)
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return false;
	// Match DaWorldGlobe::IsPathBlocked 0x4e6580 and the modern world
	// path: city bay projectiles pass through their launching city's buildings.
	const auto* missile = dynamic_cast<const DaMissile*>(actor);
	if(missile && missile->IsArmedBy(Id())) return false;
	AuBox actorBody(AuPoint(-.01,-.01,-.01), AuPoint(.01,.01,.01));
	double bodyReach = 0;
	if(actor)
	{
		if(const auto* creature = dynamic_cast<const DaCreature*>(actor)) creature->LegacyCollisionExtents(actorBody);
		else actor->RoughExtents(actorBody);
		for(const auto& corner : actorBody.m_fCorners) bodyReach = std::max(bodyReach, corner.Length());
	}
	const double reach = bodyReach + 2000 * FeetPerMeter();
	{
		QMutexLocker lock(&m_Runtime->lock);
		if(!m_Runtime->CollisionInRange(*this, *world, from, to, reach)) return false;
	}
	const auto* creature = dynamic_cast<const DaCreature*>(actor);
	// A gravity query can rebuild actor environment and re-enter the city.
	const AuPoint gravityUp = creature ? creature->GravityNormal() : AuPoint();
	const double standingHeight = creature ? creature->GroundHeightAboveCG() : 0;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this, true);
	bool blocked = false; double closest = from.Distance2(to);
	AuBox fallbackBody(actorBody);
	if(actor)
	{
		AuMatrix4x4 actorToWorld;
		if(actor->GetTransformRelativeToParent(actorToWorld, world))
		{
			if(creature) fallbackBody = AuLegacyScGeometry::MovementBodyOffsets(fallbackBody, actorToWorld.ProjectVector(gravityUp));
			else for(auto& corner : fallbackBody.m_fCorners) corner = actorToWorld.ProjectVector(corner);
		}
	}
	if(m_Runtime->ColdCollision(from, to, fallbackBody, hit, normal))
	{ blocked = true; closest = from.Distance2(hit); }
	for(const auto& building : m_Runtime->buildings)
	{
		if(!m_Runtime->CurrentCollision(building)) continue;
		if(!building.collision->IsValid()) continue;
		AuMatrix4x4 transform;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), transform);
		AuBox body(AuPoint(-.01,-.01,-.01), AuPoint(.01,.01,.01));
		if(actor)
		{
			body = actorBody;
			AuMatrix4x4 actorToWorld; actor->GetTransformRelativeToParent(actorToWorld, world);
			const auto actorToBuilding = transform.Inverse() * actorToWorld;
			if(creature) body = AuLegacyScGeometry::MovementBodyOffsets(body, actorToBuilding.ProjectVector(gravityUp));
			else for(auto& corner : body.m_fCorners) corner = actorToBuilding.ProjectVector(corner);
		}
		AuPoint localHit, localNormal;
		if(building.collision->IsBodyPathBlocked(transform.UnProject(from), transform.UnProject(to), body, localHit, localNormal))
		{
			// Native checks also see the short straight chord between updates.
			// Accept the same swept stair-to-floor route used by local movement.
			if(creature && from.Distance2(to) <= 6.561679790026246 * 6.561679790026246)
			{
				AuPoint replayNormal;
				const auto replay = building.collision->ResolveDestination(transform.UnProject(from), transform.UnProject(to),
					body, transform.UnProjectVector(gravityUp), standingHeight, true, replayNormal,
					false, nullptr, false, nullptr, true);
				if(replay.Distance2(transform.UnProject(to)) < 1e-10) continue;
			}
			const auto candidate = transform.Project(localHit);
			if(candidate.Distance2(from) <= closest)
			{ hit = candidate; normal = transform.ProjectVector(localNormal); closest = candidate.Distance2(from); blocked = true; }
		}
	}
	return blocked;
}

bool DaLegacyCity::FilterDestination(DaAtom& actor, const AuPoint& from, AuPoint& to, const AuBox& anatomy) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return false;
	AuMatrix4x4 actorToWorld; if(!actor.GetTransformRelativeToParent(actorToWorld, world)) return false;
	AuBox worldBody(anatomy);
	double bodyReach = 0;
	for(auto& corner : worldBody.m_fCorners)
	{ corner = actorToWorld.ProjectVector(corner); bodyReach = std::max(bodyReach, corner.Length()); }
	{
		QMutexLocker lock(&m_Runtime->lock);
		// Five seconds of directional lookahead starts preparation early; the
		// actual collision tests below still use only the attempted movement.
		const AuPoint ahead = to + actorToWorld.ProjectVector(actor.Vector()) * 5;
		const double reach = bodyReach + 2000 * FeetPerMeter();
		if(!m_Runtime->CollisionInRange(*this, *world, from, to, reach)
			&& !m_Runtime->CollisionInRange(*this, *world, to, ahead, reach)) return false;
	}
	const auto* creature = dynamic_cast<const DaCreature*>(&actor);
	// Match the legacy spacecraft's walking eligibility. A creature in flight,
	// a jump or a ladder transition must retain its requested vertical movement.
	const bool followGround = creature && !creature->IsJumping()
		&& !creature->IsFlying() && !creature->IsLadderPose() && !creature->InLadderWell()
		&& !creature->IsInGravityWell() && creature->IsTouchingGround();
	// DaCreature::CGHeight already subtracts CGOffset.z, so this is the
	// insertion-point-to-ground height expected by the collision resolver.
	const double standingHeight = actor.GroundHeightAboveCG();
	// These environment reads can rebuild the query and re-enter this city's
	// QueryLegacyEnvironment, so resolve them before taking the runtime lock.
	const AuPoint gravityUp = actor.GravityNormal();
	const bool inGravity = actor.IsInGravity();
	const AuMatrix4x4 cityToWorld = Transform();
	QVector<AuLegacyScGeometry::CollisionWorld::MovementContact> responses;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this, true);
	bool changed = false;
	if(creature) worldBody = AuLegacyScGeometry::MovementBodyOffsets(anatomy, actorToWorld.ProjectVector(gravityUp));
	AuPoint coldHit, coldNormal;
	if(m_Runtime->ColdCollision(from, to, worldBody, coldHit, coldNormal))
	{
		to = coldHit; changed = true;
		// This is a preparation guard, not a real impact surface: remove inward
		// velocity without applying invented city impact damage.
		AuPoint localNormal = actorToWorld.UnProjectVector(coldNormal); localNormal.Unit();
		AuPoint velocity = actor.Vector();
		const double inward = velocity.Dot(localNormal);
		if(inward < 0) actor.SetVector(velocity - localNormal * inward);
	}
	for(const auto& building : m_Runtime->buildings)
	{
		if(!m_Runtime->CurrentCollision(building)) continue;
		if(!building.collision->IsValid()) continue;
		AuMatrix4x4 transform;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), transform);
		const auto bodyTransform = transform.Inverse() * actorToWorld;
		const auto up = bodyTransform.ProjectVector(gravityUp);
		AuBox body(anatomy);
		if(creature) body = AuLegacyScGeometry::MovementBodyOffsets(body, up);
		else for(auto& corner : body.m_fCorners) corner = bodyTransform.ProjectVector(corner);
		AuPoint normal;
		QVector<AuLegacyScGeometry::CollisionWorld::MovementContact> contacts;
		const auto result = building.collision->ResolveDestination(transform.UnProject(from), transform.UnProject(to),
			body, up, standingHeight, followGround, normal, false, nullptr, false, &contacts, true);
		const auto destination = transform.Project(result);
		if(destination.Distance2(to) > 1e-16) { changed = true; to = destination; }
		for(const auto& contact : contacts)
			responses.append({cityToWorld.UnProject(transform.Project(contact.location)),
				bodyTransform.UnProjectVector(contact.normal)});
	}
	// Impact damage and environment queries can re-enter the city's runtime.
	// All mesh references must be released before applying contact responses.
	lock.unlock();
	AuPoint localUp = gravityUp; localUp.Unit();
	for(const auto& contact : responses)
	{
		if(!actor.IsNormal()) break;
		AuPoint normal = contact.normal; normal.Unit();
		actor.ApplyLegacyMovementContact(const_cast<DaLegacyCity*>(this), contact.location, normal,
			inGravity && normal.Dot(localUp) >= .55);
	}
	return changed;
}

bool DaLegacyCity::ContainsBasement(const AuPoint& location) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return false;
	QMutexLocker lock(&m_Runtime->lock);
	if(!m_Runtime->CollisionInRange(*this, *world, location, location, 0)) return false;
	for(const auto& proxy : m_Runtime->collisionProxies)
	{
		const AuPoint local = proxy.placement.UnProject(location);
		if(local.z >= 0 || !proxy.state.constructed || proxy.state.demolished) continue;
		const auto design = proxy.state.Blueprint();
		if(design && BasementRoom(*design, proxy.state, local)) return true;
	}
	return false;
}

void DaLegacyCity::QueryLegacyEnvironment(const DaAtom& actor, const AuPoint& location, AuQueryEnvironment& query) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return;
	AuMatrix4x4 actorToWorld; if(!actor.GetTransformRelativeToParent(actorToWorld, world)) return;
	{
		QMutexLocker lock(&m_Runtime->lock);
		const AuPoint ahead = location + actorToWorld.ProjectVector(actor.Vector()) * 5;
		if(!m_Runtime->CollisionInRange(*this, *world, location, ahead, 2000 * FeetPerMeter())) return;
	}
	// EnclosureNeeded 0x28f190 depends on the city's origin and world, without
	// a power gate. Resolve these world properties before taking the mesh lock.
	const int enclosure = AuLegacyCity::EnclosureNeeded(*world, Transform().Translation());
	const bool undersea = enclosure == 2;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this, true);
	bool hasFarm=false;
	for(const auto& proxy : m_Runtime->collisionProxies)
		if(proxy.state.industryId==30)
		{
			const auto* recipe=ConstructionRecipe(proxy.state.industryId,proxy.state.constructionProcessId);
			if(recipe && location.Distance2(world->LocOfLL(proxy.state.location,proxy.state.altitudeMSL))
				< std::pow(2*(recipe->buildRadius*FeetPerMeter()+32.8084),2)) { hasFarm=true; break; }
		}
	double farmGroundAltitude=0;
	if(hasFarm)
	{
		// Terrain sampling re-enters AdjustSiteTerrain on this city. Never
		// hold its runtime mutex while asking for the developed ground height.
		lock.unlock();
		farmGroundAltitude=world->TerrainAltitudeMSL(query.m_GlobeLL);
		lock.relock();
	}
	for(const auto& proxy : m_Runtime->collisionProxies)
	{
		const auto& transform = proxy.placement;
		const auto local = transform.UnProject(location);
		const auto& dev=proxy.state;
		const auto* recipe=ConstructionRecipe(dev.industryId,dev.constructionProcessId);
		const double radius=dev.industryId==129 ? dev.biodomeRadiusMeters*FeetPerMeter() : recipe ? recipe->buildRadius*FeetPerMeter() : 0;
		const double halfWidth=dev.industryId==2 ? dev.roadWidthMeters*FeetPerMeter()/2 : radius;
		const double halfLength=dev.industryId==2 ? dev.roadLengthMeters*FeetPerMeter()/2 : radius;
		const AuPoint surfaceLocal=transform.UnProject(world->LocOfLL(query.m_GlobeLL,dev.altitudeMSL));
		const double gradeAltitude=dev.industryId==2 ? dev.roadStartAltitudeMSL+(dev.roadEndAltitudeMSL-dev.roadStartAltitudeMSL)
			*qBound(0.0,(surfaceLocal.y+halfLength)/(2*halfLength),1.0) : dev.altitudeMSL;
		const bool curvedSite=dev.industryId==2 || dev.industryId==129;
		const bool farmField=dev.industryId==30 && qMax(std::abs(surfaceLocal.x),std::abs(surfaceLocal.y))
			> TerrainLevelRadius(dev.industryId,*AuLegacyCityCatalogue::BuiltIn(),dev.constructionProcessId)+2.828427;
		const AuPoint& siteLocal=curvedSite || farmField ? surfaceLocal : local;
		const double siteHeight=farmField ? world->AltitudeMSL(location)-farmGroundAltitude
			: curvedSite ? query.m_fAltitudeMSL-gradeAltitude : local.z;
		const bool close=location.Distance2(transform.Translation())<std::pow(2*(qMax(halfWidth,halfLength)+32.8084),2);
		if(close && !dev.demolished && !query.IsInsideLegacyBuilding() && (dev.industryId!=129 || query.m_LegacyDevelopmentId==0)
			&& std::abs(siteLocal.x)<=halfWidth+2.828427 && std::abs(siteLocal.y)<=halfLength+2.828427
			&& (dev.industryId!=129 || std::hypot(siteLocal.x,siteLocal.y)<=radius+AuLegacyBd::Biodome::ContainmentMargin)
			&& siteHeight>=(dev.minimumDeck-1)*AuLegacyBd::DeckHeight
			&& siteHeight<(dev.industryId==129 ? AuLegacyBd::Biodome::RoofHeight(radius,std::hypot(siteLocal.x,siteLocal.y))
				: (dev.maximumDeck+2)*AuLegacyBd::DeckHeight))
		{
			query.m_Environment|=EB_LegacyCity;
			if(dev.industryId==2) query.m_Environment|=EB_Road;
			query.m_LegacyCityId=Id(); query.m_LegacyDevelopmentId=dev.id; query.m_CityEmpire=EmpireId();
			query.m_InIndustryLL=dev.location;
			if(const auto* catalogue=AuLegacyCityCatalogue::BuiltIn())
				query.m_InIndustry=INDUSTRYID(catalogue->RuntimeIndustryId(AuLegacyCity::IndustryId(dev.industryId)));
		}
		// InsideEnclosure 0x29b6a0: completed pressurized roads use a five-
		// meter margin; completed ordinary building sites use half a meter.
		// Biodomes own their separate curved roof volume and are excluded.
		const double pressureMargin=dev.industryId==2 ? 16.4041994750656 : 1.64041994750656;
		const bool pressureSite=dev.constructed && !dev.demolished && dev.industryId!=129
			&& (dev.industryId!=2 || dev.constructionProcessId==7);
		const bool withinPressureHeight=query.m_fAltitudeMSL-gradeAltitude<=48;
		const bool cityPressure=enclosure && pressureSite && withinPressureHeight && std::abs(surfaceLocal.x)<=halfWidth+pressureMargin
			&& std::abs(surfaceLocal.y)<=halfLength+pressureMargin;
		const bool domePressure=dev.industryId==129 && dev.constructed && !dev.demolished
			&& std::hypot(surfaceLocal.x,surfaceLocal.y)<radius-AuLegacyBd::Biodome::ContainmentMargin
			&& query.m_fAltitudeMSL-dev.altitudeMSL<AuLegacyBd::Biodome::RoofHeight(radius,std::hypot(surfaceLocal.x,surfaceLocal.y));
		if(close && (cityPressure || domePressure))
		{
			query.m_EnclosureId=Id(); query.m_AtmType=ATMTYPE_Standard; query.m_fAirDensity=.5f;
			query.m_Environment|=EB_Breathable;
			if(enclosure==2 || (domePressure && undersea)) query.m_Environment&=~(EB_OnWater|EB_InWater|EB_MouthUnderwater);
		}
		// Room membership comes from authored volumes, not a successful floor
		// ray or the asynchronous collision mesh. Keep it valid while airborne
		// or seated, including queries cached before the mesh is ready.
		const auto design = dev.constructed && !dev.demolished
			? dev.Blueprint() : QSharedPointer<const AuLegacyBd::Design>();
		const auto* interiorRoom = design ? BuildingRoom(*design, dev, local) : nullptr;
		if(interiorRoom)
		{
			query.m_Environment |= EB_LegacyCity;
			if(interiorRoom->roomType == 11) query.m_Environment |= EB_GravityWell;
			query.m_LegacyCityId = Id(); query.m_LegacyDevelopmentId = dev.id;
			query.m_LegacyRoomType = interiorRoom->roomType; query.m_CityEmpire = EmpireId();
			query.m_InIndustryLL = dev.location;
			if(const auto* catalogue = AuLegacyCityCatalogue::BuiltIn())
				query.m_InIndustry = static_cast<INDUSTRYID>(catalogue->RuntimeIndustryId(AuLegacyCity::IndustryId{dev.industryId}));
		}
		const Runtime::Building* prepared = m_Runtime->CurrentBuilding(proxy);
		if(!prepared || !prepared->collision->IsValid())
		{
			// The authored basement is valid before its collision worker finishes.
			// Do not let terrain-only fall distance eject a restored occupant or
			// newly seated operator. Detailed floors resume when the mesh is ready.
			if(interiorRoom && local.z < 0)
			{
				query.m_FallDist = 0;
				query.m_OnGround = OG_HardFloor;
				query.m_Environment |= EB_LegacyCity | EB_LegacyCityFloor;
			}
			continue;
		}
		const auto& building = *prepared;
		AuMatrix4x4 ladder;
		if(actor.IsClimbingLadder() && design && AuLegacyScGeometry::FindLadderToGrab(BuildingLadders(*design, building.state), local,
			AuLegacyBd::DeckHeight, ladder, {})) query.m_Environment |= EB_InLadderWell;
		for(const auto& opening : building.mesh.floorOpenings)
			if(local.z >= opening.deck * AuLegacyBd::DeckHeight - .05
				&& local.z < (opening.deck + 1) * AuLegacyBd::DeckHeight - .05
				&& opening.boundary.containsPoint(QPointF(local.x, local.y), Qt::OddEvenFill))
			{ query.m_Environment |= EB_InLadderWell; break; }
		const auto up = transform.UnProjectVector(-world->GravityDir(location));
		AuPoint floorNormal;
		const double height = building.collision->HeightAboveFloor(local, up, floorNormal);
		// HeightAboveFloor rays from the insertion point, and the creature's
		// ground height already includes its CG offset. No second shift applies.
		// The native floor query subtracts one inch, matching the collision
		// resolver's support clearance and precise IsTouchingGround test.
		const double fall = height - actor.GroundHeightAboveCG() - 1./12.;
		if(!std::isfinite(height) || height >= 100000) continue;
		const AuLegacyBd::Geometry::FloorState* room = nullptr;
		for(const auto& floor : building.mesh.floors)
			if(floor.boundary.containsPoint(QPointF(local.x, local.y), Qt::OddEvenFill)
				&& local.z >= floor.deck * AuLegacyBd::DeckHeight - .25
				&& local.z < (floor.deck + 1) * AuLegacyBd::DeckHeight) { room = &floor; break; }
		if(!room && fall > query.m_FallDist + d_GroundTolerance) continue;
		query.m_FallDist = fall;
		query.m_Environment |= EB_LegacyCityFloor;
		query.m_fCeilingDist = std::min(double(query.m_fCeilingDist), building.collision->HeightOfCeiling(local, up));
		query.m_terNormal = actorToWorld.UnProjectVector(transform.ProjectVector(floorNormal));
		if(fall < d_GroundTolerance) query.m_OnGround = room ? OG_HardFloor : OG_Pavement;
		const auto* cell = PathCell(building.paths, local);
		if(cell && (cell->stairs || (cell->flags & 0xff00))) query.m_Environment |= EB_Stairs;
		// ConnectBelow carries the well into its bottom landing as flag 4.
		if(cell && (cell->flags & 4)) query.m_Environment |= EB_GravityWell;
		if(interiorRoom)
		{
			if(cell && cell->type != 0 && cell->type != 1 && cell->type != 15 && cell->type != 18)
				query.m_Environment |= EB_Pathable;
		}
	}
}

bool DaLegacyCity::CanGrabLadder(const DaCreature& who, AuMatrix4x4& matrix) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!g_Au.IsLegacyGeneration() || !world || who.ParentId() != world->Id()) return false;
	AuBox anatomy;
	if(!who.LegacyCollisionExtents(anatomy)) return false;
	const AuPoint up = who.Transform().ProjectVector(who.GravityNormal());
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this, true);
	double closest = 36; bool found = false;
	for(const auto& building : m_Runtime->buildings)
	{
		if(!m_Runtime->CurrentCollision(building)) continue;
		if(!building.collision->IsValid()) continue;
		const auto design = building.state.Blueprint();
		if(!design) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		const AuPoint local = placement.UnProject(who.Location());
		const AuBox body = AuLegacyScGeometry::MovementBodyOffsets(anatomy, placement.UnProjectVector(up));
		AuMatrix4x4 candidate;
		if(!AuLegacyScGeometry::FindLadderToGrab(BuildingLadders(*design, building.state), local,
			AuLegacyBd::DeckHeight, candidate, [&building, &body](const AuPoint& from, const AuPoint& to) {
				AuPoint hit, normal; return building.collision->IsBodyPathBlocked(from, to, body, hit, normal);
			})) continue;
		const double distance = candidate.Translation().Distance2(local);
		if(distance >= closest) continue;
		closest = distance; matrix = placement * candidate; found = true;
	}
	return found;
}

bool DaLegacyCity::IsLadderAttachmentBlocked(const DaCreature& who, const AuPoint& oldOrigin,
	const AuBox& oldOffsets, const AuPoint& oldEye) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	AuBox newOffsets;
	if(!world || !who.LegacyCollisionExtents(newOffsets)) return true;
	const AuPoint up = who.Transform().ProjectVector(who.GravityNormal());
	const AuPoint newEye = who.Transform().Project(who.CameraOffset());
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this, true);
	for(const auto& building : m_Runtime->buildings)
	{
		if(!m_Runtime->CurrentCollision(building)) continue;
		// Match walking/path checks: an empty mesh is not an obstruction.
		if(!building.collision->IsValid()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		const AuPoint localUp = placement.UnProjectVector(up);
		const AuBox before = AuLegacyScGeometry::MovementBodyOffsets(oldOffsets, localUp);
		const AuBox after = AuLegacyScGeometry::MovementBodyOffsets(newOffsets, localUp);
		AuPoint hit, normal;
		if(building.collision->IsBodyTransitionBlocked(placement.UnProject(oldOrigin), placement.UnProject(who.Location()),
			before, after, hit, normal)) return true;
		const AuBox eye(AuPoint(0, 0, 0), AuPoint(0, 0, 0));
		if(building.collision->IsBodyPathBlocked(placement.UnProject(oldEye), placement.UnProject(newEye), eye, hit, normal)) return true;
	}
	return false;
}

bool DaLegacyCity::BasementAmbientLight(const AuPoint& location, float& red, float& green, float& blue) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!g_Au.IsLegacyGeneration() || !world) return false;
	const bool powered = StationsPowered();
	QMutexLocker lock(&m_Runtime->lock);
	if(!m_Runtime->CollisionInRange(*this, *world, location, location, 0)) return false;
	for(const auto& proxy : m_Runtime->collisionProxies)
	{
		const AuPoint local = proxy.placement.UnProject(location);
		if(local.z >= 0) continue;
		const auto design = proxy.state.Blueprint();
		const auto* room = design ? BasementRoom(*design, proxy.state, local) : nullptr;
		if(!room || AuLegacyBd::Geometry::HasGlassAt(*design, room->deck, QPointF(local.x, local.y))) continue;
		BuildingInteriorAmbient(powered, red, green, blue);
		return true;
	}
	return false;
}

bool DaLegacyCity::StationsPowered() const
{
	if(!g_Au.IsLegacyGeneration()) return false;
	const DaAtom* world = Parent();
	const bool ringworld = world && world->AtomType() == ATOM_WorldRingSection;
	QReadLocker lock(&m_CityLock);
	// Inventory is private server data. The existing public capacitor field
	// carries its current electricity count to the client in TxUpdate.
	if(g_Au.IsSceneApp()) return ringworld || m_City.capacitor > 0;
	bool metadataReady = false;
	const quint32 electricity = StationElectricity(m_City.inventory, &metadataReady);
	return metadataReady && (ringworld || electricity != 0);
}

int DaLegacyCity::ReserveStationPower(int requested, AuItemHash& reserved)
{
	reserved.Clear();
	const AuLegacyCityCatalogue* catalogue = ReadyCityCatalogue();
	if(!catalogue || !g_Au.IsSceneWorker() || requested <= 0) return 0;
	if(Parent() && Parent()->AtomType() == ATOM_WorldRingSection) return requested;
	QWriteLocker lock(&m_CityLock);
	AuItemHash inventory; QString error;
	if(!AuLegacyCity::ReadCityInventory(m_City.inventory, *catalogue, inventory, error)) return 0;
	const COMMODITYID electricity = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(3)));
	int count = 0;
	for(auto item = inventory.find(electricity); item != inventory.end() && item->first == electricity && count < requested;)
	{
		const quint32 take = qMin(item->second->Count(), quint32(requested - count));
		reserved.AddItemCount(*item->second, take);
		item->second->Consume(take); count += int(take);
		if(!item->second->Count()) item = inventory.Erase(item); else ++item;
	}
	if(!count) return 0;
	QByteArray bytes;
	if(!AuLegacyCity::WriteCityInventory(inventory, bytes, error)) { reserved.Clear(); return 0; }
	m_City.inventory = bytes; m_City.capacitor = float(inventory.RawCount(electricity)); ++m_CityRevision;
	lock.unlock(); SetModified();
	return count;
}

void DaLegacyCity::RefundStationPower(AuItemHash& reserved, int used)
{
	if(reserved.empty()) return;
	const AuLegacyCityCatalogue* catalogue = ReadyCityCatalogue();
	if(!catalogue || !g_Au.IsSceneWorker()) return;
	QWriteLocker lock(&m_CityLock);
	AuItemHash inventory; QString error;
	if(!AuLegacyCity::ReadCityInventory(m_City.inventory, *catalogue, inventory, error)) return;
	used = qMax(0, used);
	bool refunded = false;
	for(const auto& item : reserved)
	{
		const quint32 spent = qMin(item.second->Count(), quint32(used));
		used -= int(spent);
		if(spent < item.second->Count())
		{ inventory.AddItemCount(*item.second, item.second->Count() - spent); refunded = true; }
	}
	if(!refunded) { reserved.Clear(); return; }
	QByteArray bytes;
	if(!AuLegacyCity::WriteCityInventory(inventory, bytes, error)) return;
	const COMMODITYID electricity = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(3)));
	m_City.inventory = bytes; m_City.capacitor = float(inventory.RawCount(electricity)); ++m_CityRevision;
	reserved.Clear();
	lock.unlock(); SetModified();
}

bool DaLegacyCity::CanEnterConsole(const DaPerson& who, quint16& stationId, AuStation& station, quint16& which) const
{
	stationId = which = 0;
	const DaWorldLL* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || who.ParentId() != world->Id() || !g_Au.IsLegacyGeneration() || !StationsPowered()) return false;
	DaAtomList occupants; world->ListNormalSubatoms(occupants);
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
	for(const auto& building : m_Runtime->buildings)
	{
		if(!building.state.constructed || building.state.demolished || building.state.IsDestroyed()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		const AuPoint local = placement.UnProject(who.Location());
		for(const auto& item : building.stations)
		{
			const bool ceiling = item.station.Type() == AuStation::Turret_Top;
			if((ceiling && who.CurrentHeadTilt() < PI / 4)
				|| (item.station.Type() == AuStation::Turret_Bottom && who.CurrentHeadTilt() > -PI / 4)) continue;
			if(local.Distance2_2D(item.floor) >= 9
				|| std::floor((local.z - item.floor.z + .05) / AuLegacyBd::DeckHeight) != (ceiling ? -1 : 0)) continue;
			AuStation candidate = WorldBuildingStation(item, placement, who);
			bool occupied = false;
			for(const DaAtom* atom : occupants)
			{
				const DaCreature* creature = dynamic_cast<const DaCreature*>(atom);
				const bool yields = item.station.IsTurret() || (item.station.Type() <= AuStation::Console_Transporter
					&& item.station.Type() != AuStation::Console_Patient);
				if(yields && dynamic_cast<const DaNpc*>(creature) && creature->EmpireId() == who.EmpireId()) continue;
				if(creature && creature != &who && creature->IsLockedPose()
					&& creature->Location().Distance2(candidate.OpM().Translation()) < 1) { occupied = true; break; }
			}
			if(occupied) continue;
			if(item.station.Type() == AuStation::Console_Patient && who.CurrentHitPoints() > 0
				&& (who.WornArmor() != CID_Invalid || who.WornClothing() != CID_Invalid))
			{
				who.Thought(tr("I cannot get into the surgery unit while wearing armor or clothing."));
				return false;
			}
			stationId = which = item.id;
			station = candidate;
			if(item.station.IsTurret())
			{
				const AuPoint forward = placement.UnProjectVector(who.Transform().ProjectVector(0, 1, 0));
				AuMatrix4x4 swivel(placement);
				swivel.Translate(placement.UnProject(candidate.OpM().Translation()));
				swivel.RotateZ(std::atan2(-forward.x, forward.y));
				station = AuStation(candidate.Type(), swivel, candidate.OccPos(), candidate.SeatIndex());
			}
			else if(item.station.Type() <= AuStation::Console_Transporter && item.station.Type() != AuStation::Console_Patient)
			{
				AuMatrix4x4 swivel; swivel.Translate(candidate.OpM().Translation()); swivel.Rotate(who.Rotation());
				station = AuStation(candidate.Type(), swivel, candidate.OccPos(), candidate.SeatIndex());
			}
			return true;
		}
	}
	return false;
}

bool DaLegacyCity::Station(const DaCreature& who, AuStation& station, AuLegacyCity::Development* development,
	AuMatrix4x4* stationPlacement, quint16* roomId) const
{
	const DaWorldLL* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || who.ParentId() != world->Id() || !who.StationId() || !who.IsLockedPose()) return false;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
	for(const auto& building : m_Runtime->buildings)
	{
		if(!building.state.constructed || building.state.demolished || building.state.IsDestroyed()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		for(const auto& item : building.stations)
			if(item.id == who.StationId() && item.station.OpPose() == who.CurrentGeneralPose())
			{
				const AuStation candidate = WorldBuildingStation(item, placement, who);
				if(who.Location().Distance2(candidate.OpM().Translation()) < 4)
				{
					station = candidate;
					if(development) *development = building.state;
					if(stationPlacement) *stationPlacement = placement;
					if(roomId) *roomId = item.room;
					return true;
				}
			}
	}
	return false;
}

namespace
{
bool BuildingTransporterPads(const AuLegacyBd::Design& design, const AuLegacyCity::Development& development,
	quint16 room, int deck, AuPointArray& padsLocal, float& maxRange)
{
	padsLocal.clear();
	for(const auto& detail : design.details)
		if(detail.detailType == 20 && detail.roomId == room && detail.deck == deck && detail.deck >= development.minimumDeck
			&& detail.deck <= development.maximumDeck)
		{
			const QPointF point = AuLegacyShip::DecodePoint(detail.packedXY);
			padsLocal.append(AuPoint(point.x(), point.y(), detail.deck * AuLegacyBd::DeckHeight));
		}
	maxRange = 27690.f * (1.f + .05f * development.technology);
	return !padsLocal.isEmpty();
}
}

bool DaLegacyCity::TransporterPads(const DaCreature& who, AuMatrix4x4& frameWorld,
	AuPointArray& padsLocal, float& maxRange) const
{
	padsLocal.clear(); maxRange = 0;
	AuStation station; AuLegacyCity::Development development; quint16 room = 0;
	if(!Station(who, station, &development, &frameWorld, &room) || !station.IsTransporter()) return false;
	const auto design = development.Blueprint();
	return design && BuildingTransporterPads(*design, development, room,
		design->details.at(int(who.StationId()) - 1).deck, padsLocal, maxRange);
}

int DaLegacyCity::EnergizeStationTransporter(const AuMatrix4x4& frameWorld, const AuPointArray& padsLocal,
	float maxRange, bool isFrom, int padLimit, DaAtom* target, const AuPoint& location, const AuPoint& up,
	quint16 targetWhich, AuPointArray& targetPads, bool ignoreShields, bool targetAtBuilding)
{
	if(!Parent() || padsLocal.isEmpty()) return -1;
	if(!g_Au.IsSceneWorker() || !StationsPowered()) return -4;
	if(TransporterPadsActive(*Parent(), frameWorld, padsLocal)) return -5;
	AuItemHash power;
	const int reserved = ReserveStationPower(qMin(padLimit, padsLocal.size()), power);
	if(!reserved) return -4;
	const int result = DaCapsule::EnergizeTransporterPads(*Parent(), EmpireId(), frameWorld, padsLocal, maxRange,
		float(AuLegacyBd::DeckHeight / 2), isFrom, reserved, target, location, up, targetWhich, targetPads,
		ignoreShields, targetAtBuilding);
	RefundStationPower(power, qMax(0, result));
	return result;
}

int DaLegacyCity::BeamUp(DaPerson& person, int countRequested)
{
	DaWorldLL* world = dynamic_cast<DaWorldLL*>(Parent());
	if(!world || !EmpireId() || person.EmpireId() != EmpireId() || person.IsDead()) return -3;
	AuMatrix4x4 frame; AuPointArray pads; float range = 0;
	double closest = std::numeric_limits<double>::max();
	const AuPoint subjectLocation = person.EnvLocation();
	{
		QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
		for(const auto& building : m_Runtime->buildings)
		{
			const auto& development = building.state;
			if(development.IsDestroyed()) continue;
			if(development.industryId != 111 || !development.constructed || development.demolished) continue;
			const auto design = development.Blueprint();
			if(!design) continue;
			AuMatrix4x4 placement;
			world->BuildingConstructionTransform(world->LocOfLL(development.location, development.altitudeMSL),
				development.facingRadians, nullptr, AuPoint(), placement);
			for(const auto& station : building.stations)
			{
				if(!station.station.IsTransporter()) continue;
				AuPointArray candidate; float candidateRange = 0;
				if(!BuildingTransporterPads(*design, development, station.room,
					design->details.at(int(station.id) - 1).deck, candidate, candidateRange)) continue;
				const double distance = world->EnvTransform().Project(placement.Translation()).Distance2(subjectLocation);
				if(distance > double(candidateRange) * candidateRange || distance >= closest) continue;
				closest = distance; frame = placement; pads = candidate; range = candidateRange;
			}
		}
	}
	if(pads.isEmpty()) return -1;
	if(person.IsAboardVehicle()) return -14;
	DaAtom* target = nullptr; AuPoint location, up; quint16 targetWhich = 0; AuPointArray targetPads;
	const int prepared = DaCapsule::PrepareBeamUpTarget(person, nullptr, 0, target, location, up, targetWhich, targetPads);
	if(prepared < 0) return prepared;
	return EnergizeStationTransporter(frame, pads, range, false, countRequested, target, location, up,
		targetWhich, targetPads, false, person.IsAtBd() || person.IsAtLegacyCityFloor());
}

const DaPerson* DaLegacyCity::DefensePostPlayer(const DefensePost& post) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world) return nullptr;
	DaAtomList occupants; world->ListNormalSubatoms(occupants);
	for(const auto* atom : occupants)
		if(const auto* person = dynamic_cast<const DaPerson*>(atom))
		{
			AuStation occupied; AuLegacyCity::Development development;
			if(person->StationId() == post.stationId && Station(*person, occupied, &development)
				&& development.id == post.development.id) return person;
		}
	return nullptr;
}

bool DaLegacyCity::ManBuildingStation(DaNpc& troop, const AuLegacyCity::Development& development, quint16 stationId) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto design = development.Blueprint();
	if(!world || !design || !stationId || troop.EmpireId() != EmpireId()
		|| development.demolished || development.IsDestroyed()) return false;
	DaAtomList occupants; world->ListNormalSubatoms(occupants);
	for(const auto* atom : occupants)
		if(const auto* creature = dynamic_cast<const DaCreature*>(atom))
		{
			AuStation occupied; AuLegacyCity::Development occupiedDevelopment;
			if(creature != &troop && creature->StationId() == stationId && Station(*creature, occupied, &occupiedDevelopment)
				&& occupiedDevelopment.id == development.id) return false;
		}
	AuMatrix4x4 placement;
	world->BuildingConstructionTransform(world->LocOfLL(development.location, development.altitudeMSL),
		development.facingRadians, nullptr, AuPoint(), placement);
	for(const auto& item : BuildingStations(*design, development))
		if(item.id == stationId)
		{
			const AuStation station = WorldBuildingStation(item, placement, troop);
			AuMatrix4x4 facing(station.OpM());
			if(station.Type() >= AuStation::Turret_0 && station.Type() <= AuStation::Turret_315)
				facing.RotateZ((station.Type() - AuStation::Turret_0) * PI / 4 - PI / 2);
			troop.ForcePosStop(AuAtomPos(world->Id(), facing));
			troop.SitAtConsole(stationId, station.Type(), station.OccPos(), station.SeatIndex(), stationId);
			if(!troop.IsLockedPose()) return false;
			troop.UpdateEnvironment(); troop.SetModified();
			return true;
		}
	return false;
}

void DaLegacyCity::PlayerEnteredStation(const DaPerson& who)
{
	if(!g_Au.IsLegacyGeneration() || !g_Au.IsSceneWorker()) return;
	AuStation station; AuLegacyCity::Development development;
	if(!Station(who, station, &development) || (!station.IsTurret()
		&& (station.Type() > AuStation::Console_Transporter || station.Type() == AuStation::Console_Patient))) return;
	DaAtomList occupants; Parent()->ListNormalSubatoms(occupants);
	for(auto* atom : occupants)
		if(auto* npc = dynamic_cast<DaNpc*>(atom))
		{
			AuStation occupied; AuLegacyCity::Development occupiedDevelopment;
			if(npc->EmpireId() != who.EmpireId() || npc->StationId() != who.StationId()
				|| !Station(*npc, occupied, &occupiedDevelopment) || occupiedDevelopment.id != development.id) continue;
			{
				QMutexLocker lock(&m_Runtime->lock);
				m_Runtime->waitingOperators.insert(npc->Id(), qMakePair(development.id, who.StationId()));
			}
			npc->ExitConsole();
			// A short collision-checked step is sufficient; do not create a route.
			if(!npc->Move(AuPoint(3, 0, 0), 1) && !npc->Move(AuPoint(-3, 0, 0), 1)) npc->Move(AuPoint(0, -3, 0), 1);
			npc->SetOrder(ORDER_Stay, npc->ParentId(), npc->Location());
			npc->AmendOrder(ORDER_Stay, Id(), npc->Location(), who.StationId());
			npc->SetModified();
		}
}

bool DaLegacyCity::WaitingForStation(const AuId& npc) const
{
	QMutexLocker lock(&m_Runtime->lock);
	return m_Runtime->waitingOperators.contains(npc);
}

void DaLegacyCity::TockStationOperators()
{
	QHash<AuId, QPair<quint32, quint16>> waiting;
	{ QMutexLocker lock(&m_Runtime->lock); waiting = m_Runtime->waitingOperators; }
	if(waiting.isEmpty() || !Parent()) return;
	const auto state = Snapshot();
	for(auto entry = waiting.cbegin(); entry != waiting.cend(); ++entry)
	{
		auto* npc = dynamic_cast<DaNpc*>(Parent()->FindSubatomId(entry.key()));
		const auto development = std::find_if(state.developments.cbegin(), state.developments.cend(),
			[&entry](const AuLegacyCity::Development& value) { return value.id == entry->first; });
		const bool cancelled = !npc || npc->IsDead() || npc->CurrentHitPoints() <= 0 || npc->EmpireId() != EmpireId()
			|| npc->Order() != ORDER_Stay || npc->OrderTarget() != Id()
			|| development == state.developments.cend() || development->demolished || !development->constructed
			|| development->IsDestroyed();
		if(cancelled || ManBuildingStation(*npc, *development, entry->second))
		{
			QMutexLocker lock(&m_Runtime->lock);
			m_Runtime->waitingOperators.remove(entry.key());
		}
	}
}

bool DaLegacyCity::TurretMatrices(const DaCreature& gunner, AuMatrix4x4& gunWorld,
	AuMatrix4x4& muzzleWorld, quint64* drawKey) const
{
	AuStation station; AuLegacyCity::Development development; AuMatrix4x4 placement;
	if(!gunner.IsTurretPose() || !Station(gunner, station, &development, &placement) || !station.IsTurret()) return false;
	const AuPoint forward = placement.UnProjectVector(gunner.Transform().ProjectVector(AuPoint(0, 1, 0)));
	float yaw = float(std::atan2(-forward.x, forward.y)), pitch = gunner.CurrentHeadTilt();
	if(dynamic_cast<const DaNpc*>(&gunner))
	{
		QMutexLocker lock(&m_Runtime->defenseLock);
		const auto aim = m_Runtime->turretAims.constFind((quint64(development.id) << 16) | gunner.StationId());
		if(aim != m_Runtime->turretAims.cend()) { yaw = aim->yaw; pitch = aim->pitch; }
	}
	return TurretMatrices(development, gunner.StationId(), yaw, pitch, gunWorld, muzzleWorld, drawKey);
}

bool DaLegacyCity::TurretMatrices(const AuLegacyCity::Development& development, quint16 stationId,
	float yaw, float pitch, AuMatrix4x4& gunWorld, AuMatrix4x4& muzzleWorld, quint64* drawKey) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || development.demolished || !development.completedLevels) return false;
	const auto design = development.Blueprint();
	const int index = int(stationId) - 1;
	if(!design || index < 0 || index >= design->details.size()) return false;
	const auto& detail = design->details[index];
	AuPoint pivot, emitter;
	bool found = false;
	{
		QMutexLocker lock(&m_Runtime->lock);
		for(const auto& building : m_Runtime->buildings)
			if(building.state.id == development.id)
				for(const auto& batch : building.mesh.batches)
					if(batch.turretId == detail.detailId)
					{ pivot = Point(batch.rotationPivot); emitter = Point(batch.turretMuzzle); found = true; break; }
	}
	if(!found) return false;
	// Use the same part and recovered gun/muzzle matrices as Legacy spacecraft.
	AuScTurret turret;
	turret.SetGroupName(QStringLiteral("legacy/turret/detail/%1/type/%2").arg(detail.detailId).arg(detail.detailType));
	turret.SetGunPivot(pivot);
	const double angle = detail.detailType == 22 || detail.detailType == 33 ? PI / 2
		: (detail.detailType == 21 ? 0 : detail.detailType - 33) * PI / 4;
	const AuPoint direction(std::cos(angle), std::sin(angle), 0);
	turret.SetGunEmitVec(direction); turret.SetGunEmitLoc(emitter);
	AuMatrix4x4 placement;
	world->BuildingConstructionTransform(world->LocOfLL(development.location, development.altitudeMSL),
		development.facingRadians, nullptr, AuPoint(), placement);
	AuMatrix4x4 gun, muzzle;
	turret.TurretGunMatrix(yaw, pitch, gun);
	turret.TurretMuzzleMatrix(yaw, pitch, muzzle);
	gunWorld = placement * gun; muzzleWorld = placement * muzzle;
	if(drawKey) *drawKey = (quint64(development.id) << 32) | detail.detailId;
	return true;
}

DaLegacyCity::CropSelections DaLegacyCity::Crops() const
{
	QReadLocker stateLock(&m_CityLock);
	QMutexLocker lock(&m_Runtime->cropLock);
	if(m_City.manufacturing.isEmpty() && !g_Au.IsSceneWorker()) return m_Runtime->crops;
	if(m_Runtime->cropManufacturing == m_City.manufacturing) return m_Runtime->crops;
	// Production decoding also restores its tool inventory, so require the
	// complete, activated Legacy commodity descriptors before touching it.
	const auto* catalogue = ReadyCityCatalogue();
	AuLegacyCity::ProductionState production; QString error;
	if(!catalogue || !AuLegacyCity::DecodeProductionState(*catalogue, m_City.manufacturing, production, error)) return {};
	CropSelections crops;
	for(const auto& process : production.processes)
	{
		const auto* recipe = catalogue->ManufacturingProcess(AuLegacyCity::ManufacturingProcessId(process.processId));
		if(!recipe || (recipe->industry.value != 30 && recipe->industry.value != 32) || process.slot > 1) continue;
		auto& selection = crops[process.developmentId];
		(process.slot ? selection.second : selection.first) = recipe->commodity.value;
	}
	m_Runtime->cropManufacturing = m_City.manufacturing;
	m_Runtime->crops = crops;
	return crops;
}

void DaLegacyCity::CopyDefenseState(const DaLegacyCity& source)
{
	if(&source == this) return;
	const auto crops = source.Crops();
	{ QMutexLocker lock(&m_Runtime->cropLock); m_Runtime->crops = crops; }
	QVector<Runtime::Shield> shields;
	QHash<quint64, Runtime::TurretAim> aims;
	{ QMutexLocker lock(&source.m_Runtime->defenseLock); shields = source.m_Runtime->shields; aims = source.m_Runtime->turretAims; }
	QMutexLocker lock(&m_Runtime->defenseLock); m_Runtime->shields = shields; m_Runtime->turretAims = aims;
}

void DaLegacyCity::WriteDefenseState(QDataStream& out) const
{
	const auto crops = Crops();
	QMutexLocker lock(&m_Runtime->defenseLock);
	out << quint8(4) << quint16(m_Runtime->shields.size());
	for(const auto& shield : m_Runtime->shields)
		out << shield.development << quint16(shield.module) << shield.technology << shield.center << shield.charge << shield.maximum << shield.enabled;
	if(m_Runtime->turretAims.size() > AuLegacyCity::MaximumDevelopments) { out.setStatus(QDataStream::WriteFailed); return; }
	out << quint16(m_Runtime->turretAims.size());
	for(auto aim = m_Runtime->turretAims.cbegin(); aim != m_Runtime->turretAims.cend(); ++aim)
		out << aim.key() << aim->yaw << aim->pitch << aim->shot;
	out << quint16(crops.size());
	for(auto crop = crops.cbegin(); crop != crops.cend(); ++crop)
		out << crop.key() << crop->first << crop->second;
}

bool DaLegacyCity::ReadDefenseState(QDataStream& in)
{
	quint8 version = 0; quint16 count = 0;
	in >> version >> count;
	if((version < 1 || version > 4) || count > AuLegacyCity::MaximumDevelopments) return false;
	QVector<Runtime::Shield> shields;
	QSet<quint32> seen;
	for(int index = 0; index < count; ++index)
	{
		Runtime::Shield shield; quint16 module = 0;
		in >> shield.development >> module >> shield.technology >> shield.center >> shield.charge >> shield.maximum;
		if(version >= 2) in >> shield.enabled;
		if(in.status() != QDataStream::Ok || !shield.development || seen.contains(shield.development)
			|| shield.technology > 31 || !std::isfinite(shield.charge) || !std::isfinite(shield.maximum)
			|| !std::isfinite(shield.center.x) || !std::isfinite(shield.center.y) || !std::isfinite(shield.center.z)
			|| shield.charge < 0 || shield.maximum <= 0 || shield.maximum > 12750 || shield.charge > shield.maximum) return false;
		shield.module = COMMODITYID(module); seen.insert(shield.development); shields.append(shield);
	}
	QHash<quint64, Runtime::TurretAim> aims;
	if(version >= 3)
	{
		in >> count;
		if(count > AuLegacyCity::MaximumDevelopments) return false;
		for(int index = 0; index < count; ++index)
		{
			quint64 key = 0; Runtime::TurretAim aim;
			in >> key >> aim.yaw >> aim.pitch >> aim.shot;
			if(in.status() != QDataStream::Ok || !(key >> 16) || (key >> 16) > std::numeric_limits<quint32>::max()
				|| !quint16(key) || aims.contains(key) || !std::isfinite(aim.yaw) || !std::isfinite(aim.pitch)
				|| std::abs(aim.yaw) > PI + 1e-5 || std::abs(aim.pitch) > PI / 2 + 1e-5) return false;
			aims.insert(key, aim);
		}
	}
	CropSelections crops;
	if(version >= 4)
	{
		in >> count;
		if(count > AuLegacyCity::MaximumDevelopments) return false;
		const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
		for(int index = 0; index < count; ++index)
		{
			quint32 id = 0; quint16 first = 0, second = 0;
			in >> id >> first >> second;
			if(!id || crops.contains(id) || !catalogue
				|| (first && !catalogue->Commodity(AuLegacyCity::CommodityId(first)))
				|| (second && !catalogue->Commodity(AuLegacyCity::CommodityId(second)))) return false;
			crops.insert(id, qMakePair(first, second));
		}
	}
	if(in.status() != QDataStream::Ok) return false;
	{ QMutexLocker lock(&m_Runtime->cropLock); m_Runtime->crops = crops; }
	QMutexLocker lock(&m_Runtime->defenseLock); m_Runtime->shields = shields; m_Runtime->turretAims = aims;
	return true;
}

bool DaLegacyCity::ShieldStation(const DaCreature& who, bool& enabled, float& charge, float& maximum) const
{
	AuStation station; AuLegacyCity::Development development;
	if(!g_Au.IsLegacyGeneration() || !Station(who, station, &development)
		|| station.Type() != AuStation::Console_Shield || development.industryId != 12) return false;
	enabled = true; charge = 0; maximum = development.completedLevels * 50.f;
	QMutexLocker lock(&m_Runtime->defenseLock);
	for(const auto& shield : m_Runtime->shields)
		if(shield.development == development.id)
		{
			enabled = shield.enabled; charge = shield.charge; maximum = shield.maximum;
			break;
		}
	return true;
}

void DaLegacyCity::ToggleStationShield(const DaCreature& who)
{
	if(!g_Au.IsLegacyGeneration() || !g_Au.IsSceneWorker()) return;
	AuStation station; AuLegacyCity::Development development;
	if(!Station(who, station, &development) || station.Type() != AuStation::Console_Shield) return;
	for(const auto& post : DefensePosts())
		if(post.development.id == development.id && post.stationId == who.StationId() && development.industryId == 12)
		{
			QMutexLocker lock(&m_Runtime->defenseLock);
			auto shield = std::find_if(m_Runtime->shields.begin(), m_Runtime->shields.end(), [&development](const Runtime::Shield& value) {
				return value.development == development.id;
			});
			if(shield == m_Runtime->shields.end())
			{
				Runtime::Shield initial;
				initial.development = development.id; initial.module = post.module; initial.technology = development.technology;
				initial.maximum = development.completedLevels * 50.f;
				initial.center = static_cast<const DaWorldLL*>(Parent())->LocOfLL(development.location, development.altitudeMSL);
				initial.enabled = false;
				initial.lastOperated = AuTime::CurrentMSecsSinceEpoch();
				m_Runtime->shields.append(initial);
			}
			else shield->enabled = !shield->enabled;
			lock.unlock();
			SetModified(NOTIFY_Scene);
			return;
		}
}

void DaLegacyCity::TockDefenses()
{
	if(!g_Au.IsLegacyGeneration() || !g_Au.IsSceneWorker() || IsDead()) return;
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	auto* environment = FindEnvironmentAtom();
	if(!world || !environment) return;
	const auto posts = DefensePosts();
	DaAtomList actors; world->ListNormalSubatoms(actors);
	QSet<AuId> assigned;
	QSet<quint64> staffedTurrets;
	bool aimChanged = false;
	QVector<Runtime::Shield> previous, shields;
	{ QMutexLocker lock(&m_Runtime->defenseLock); previous = m_Runtime->shields; }
	const qint64 now = AuTime::CurrentMSecsSinceEpoch();
	const quint32 empire = EmpireId();
	const bool powered = StationsPowered();
	for(const auto& post : posts)
	{
		DaSentient* operatorActor = nullptr;
		for(auto* atom : actors)
		{
			auto* creature = dynamic_cast<DaSentient*>(atom);
			if(!creature || creature->EmpireId() != empire || creature->CurrentHitPoints() <= 0
				|| assigned.contains(creature->Id()) || creature->Location().Distance2(post.station.OpM().Translation()) >= 144) continue;
			const auto* npc = dynamic_cast<const DaNpc*>(creature);
			if(npc && WaitingForStation(npc->Id())) continue;
			if(npc && npc->IsNpcTroop() && npc->GarrisonBd() == Id() && !operatorActor) operatorActor = creature;
			// A player must actually occupy this authored station, not merely walk past it.
			if(dynamic_cast<DaPerson*>(creature) && creature->IsLockedPose() && creature->StationId() == post.stationId)
			{
				AuStation station; AuLegacyCity::Development development;
				if(Station(*creature, station, &development) && development.id == post.development.id) operatorActor = creature;
			}
			if(operatorActor && dynamic_cast<DaPerson*>(operatorActor)) break;
		}
		if(operatorActor) assigned.insert(operatorActor->Id());
		if(post.station.IsTurret() && dynamic_cast<DaNpc*>(operatorActor)) staffedTurrets.insert(post.Key());
		if(post.development.industryId == 12)
		{
			if(std::any_of(shields.cbegin(), shields.cend(), [&post](const Runtime::Shield& shield) {
				return shield.development == post.development.id; })) continue;
			Runtime::Shield shield;
			const auto old = std::find_if(previous.cbegin(), previous.cend(), [&post](const Runtime::Shield& shield) {
				return shield.development == post.development.id; });
			if(old != previous.cend()) shield = *old;
			shield.development = post.development.id; shield.module = post.module;
			shield.technology = post.development.technology;
			shield.maximum = post.development.completedLevels * 50.f;
			shield.center = world->LocOfLL(post.development.location, post.development.altitudeMSL);
			if(operatorActor) shield.lastOperated = now;
			// The NPC operates the switch again when it resumes this station.
			if(dynamic_cast<DaNpc*>(operatorActor)) shield.enabled = true;
			// ShieldCharge 0x2cebb0 keeps an operated shield alive for 100 seconds.
			if(!shield.lastOperated || now - shield.lastOperated > 100000)
			{
				if(!shield.enabled) shields.append(shield);
				continue;
			}
			shield.charge = qMin(shield.charge, shield.maximum);
			if(shield.enabled && powered && shield.charge < shield.maximum)
			{
				AuItemHash reserved;
				shield.charge += ReserveStationPower(int(std::ceil(shield.maximum - shield.charge)), reserved);
				shield.charge = qMin(shield.charge, shield.maximum);
			}
			shields.append(shield);
			continue;
		}
		if(!operatorActor || dynamic_cast<DaPerson*>(operatorActor) || !powered) continue;
		QScopedPointer<AuItem> ammo(DefenseAmmunition(post));
		const float range = post.range;
		const AuPoint emitterSystem = world->EnvTransform().Project(post.emitter);
		const DaAtom* target = nullptr; double distance = range; AuPoint targetLocation;
		if(ammo && operatorActor->Posture() != POSTURE_HoldFire)
		{
			if(post.development.industryId == 128)
			{
				const AuPoint hemisphere = world->EnvTransform().ProjectVector(post.station.OpM().ProjectVector(
					DaCreature::LegacyTurretHemiVector(operatorActor->CurrentGeneralPose())));
				environment->FindClosestShipTurretTargetRecursive(Id(), 2, world->Id(), empire, operatorActor->Posture(),
					emitterSystem, range, hemisphere, target, distance, targetLocation);
			}
			else
				environment->FindClosestShipWeaponTargetRecursive(Id(), 2, world->Id(), empire, operatorActor->Posture(),
					emitterSystem, range, target, distance, targetLocation);
		}
		if(target && target->IsNoncombatant()) target = nullptr;
		if(post.station.IsTurret())
		{
			AuStation station; AuMatrix4x4 placement;
			if(Station(*operatorActor, station, nullptr, &placement))
			{
				// StayIdle already turns the NPC like a ship gunner. Publish that
				// facing too, so the separately animated gun follows idle scanning.
				const AuPoint direction = placement.UnProjectVector(target
					? world->EnvTransform().UnProject(targetLocation) - operatorActor->Location()
					: operatorActor->Transform().ProjectVector(0, 1, 0));
				const float yaw = float(std::atan2(-direction.x, direction.y));
				const AuPoint forward = placement.UnProjectVector(operatorActor->Transform().ProjectVector(0, 1, 0));
				const double currentYaw = std::atan2(-forward.x, forward.y);
				const double turn = std::atan2(std::sin(yaw - currentYaw), std::cos(yaw - currentYaw));
				const double allowedTurn = operatorActor->ConstrainTurretTurn(turn);
				if(target && std::abs(allowedTurn - turn) > 1e-5) continue;
				float pitch = target ? float(std::atan2(direction.z, std::hypot(direction.x, direction.y))) : operatorActor->CurrentHeadTilt();
				if(station.Type() == AuStation::Turret_Top) pitch = qMax(0.f, pitch);
				if(station.Type() == AuStation::Turret_Bottom) pitch = qMin(0.f, pitch);
				{
					QMutexLocker lock(&m_Runtime->defenseLock);
					aimChanged |= !m_Runtime->turretAims.contains(post.Key());
					auto& aim = m_Runtime->turretAims[post.Key()];
					aimChanged |= aim.yaw != yaw || aim.pitch != pitch;
					aim.yaw = yaw; aim.pitch = pitch;
				}
				if(target)
				{
					AuMatrix4x4 facing(placement);
					facing.Translate(placement.UnProject(operatorActor->Location()));
					facing.RotateZ(yaw);
					operatorActor->ForcePosStop(AuAtomPos(world->Id(), facing));
					operatorActor->TiltHeadTo(pitch);
				}
			}
		}
		if(!target) continue;
		// Bay weapons sight as the city; turrets sight as their gunner so
		// creatures remain valid targets and the operator cannot block itself.
		AuPoint emitterWorld = post.emitter;
		if(post.station.IsTurret())
		{
			AuMatrix4x4 gun, turretMuzzle;
			if(TurretMatrices(*operatorActor, gun, turretMuzzle)) emitterWorld = turretMuzzle.Translation();
		}
		const AuPoint muzzle = Transform().UnProject(emitterWorld);
		const AuPoint destination = EnvTransform().UnProject(targetLocation);
		AuPoint hit = destination; unsigned int part = 0; bool hitShield = false;
		const DaAtom* observer = this;
		if(post.station.IsTurret()) observer = operatorActor;
		DaAtom* obstruction = environment->SightTarget(observer, muzzle, EnvTransform().Inverse(), nullptr,
			hit, part, hitShield, nullptr);
		if(obstruction && obstruction != target) continue;
		FireDefenseWeapon(*operatorActor, post, target->Id(), 40);
	}
	bool changed = aimChanged || shields.size() != previous.size();
	if(!changed)
		for(int index = 0; index < shields.size(); ++index)
			if(shields[index].development != previous[index].development || shields[index].charge != previous[index].charge
				|| shields[index].maximum != previous[index].maximum || shields[index].module != previous[index].module
				|| shields[index].enabled != previous[index].enabled) { changed = true; break; }
	{
		QMutexLocker lock(&m_Runtime->defenseLock);
		// Weapon impacts run on Tick; retain any charge spent since our snapshot.
		for(auto& shield : shields)
		{
			const auto old = std::find_if(previous.cbegin(), previous.cend(), [&shield](const Runtime::Shield& item) { return item.development == shield.development; });
			const auto live = std::find_if(m_Runtime->shields.cbegin(), m_Runtime->shields.cend(), [&shield](const Runtime::Shield& item) { return item.development == shield.development; });
			if(live != m_Runtime->shields.cend())
			{
				if(old != previous.cend())
					shield.charge = qMax(0.f, shield.charge - qMax(0.f, old->charge - live->charge));
				if(old == previous.cend() || live->enabled != old->enabled) shield.enabled = live->enabled;
			}
		}
		m_Runtime->shields = shields;
		for(auto aim = m_Runtime->turretAims.begin(); aim != m_Runtime->turretAims.end();)
			if(!staffedTurrets.contains(aim.key())) { aim = m_Runtime->turretAims.erase(aim); changed = true; }
			else ++aim;
	}
	if(changed) SetModified(NOTIFY_Scene);
}

void DaLegacyCity::CombatArmorEffectiveness(WEAPONMODE mode, WEAPONEFFECT effect, bool hitShield,
	const AuPoint& weapon, const AuPoint& hit, float& baseAbsorb, float& baseBlock, float& auxAbsorb, float& auxBlock) const
{
	DaAtom::CombatArmorEffectiveness(mode, effect, hitShield, weapon, hit, baseAbsorb, baseBlock, auxAbsorb, auxBlock);
	if(!g_Au.IsLegacyGeneration() || !AuLegacyItemTechnologyActive()) return;
	const AuPoint location = Transform().Project(hit);
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	AuGlobeLL ll; AuLegacyCity::Development building;
	if(world && catalogue && world->LLOfLoc(ll, location) && DevelopmentAt(ll, building)
		&& building.industryId != 2 && !building.IsDestroyed())
		if(const auto* material = catalogue->Commodity(AuLegacyCity::CommodityId(building.materialId)))
		{
			// DpBuilding::CombatArmorEffectiveness, AuAtom13 0x59bdd0.
			const DbCommodity& armor = material->descriptor;
			baseAbsorb = armor.ArmorModeAbsorb(mode) + armor.ArmorEffectAbsorb(effect);
			baseBlock = (armor.ArmorModeBlock(mode) + armor.ArmorEffectBlock(effect)) * (1.f + .05f * building.technology);
			if(building.industryId == 1 || (building.industryId >= 10 && building.industryId <= 12)
				|| building.industryId == 128) baseBlock *= 10;
		}
	QMutexLocker lock(&m_Runtime->defenseLock);
	const double radius = 500 * FeetPerMeter();
	for(const auto& shield : m_Runtime->shields)
		if(shield.enabled && shield.charge > 0 && location.Distance2(shield.center) <= (radius + 1) * (radius + 1)
			&& g_Au.HasLegacyCommodity(shield.module))
		{
			QScopedPointer<AuItem> module(AuItem::Create(shield.module, 1, EmpireId()));
			if(!module) continue;
			const DbCommodity& descriptor = module->Commodity();
			auxAbsorb += descriptor.ArmorModeAbsorb(mode) + descriptor.ArmorEffectAbsorb(effect);
			// DaCity::CombatArmorEffectiveness 0x27fea0: block scales with
			// current capacitor charge and the installed building's TL.
			auxBlock += (descriptor.ArmorModeBlock(mode) + descriptor.ArmorEffectBlock(effect))
				* shield.charge * (1.f + .05f * shield.technology);
		}
}

void DaLegacyCity::CombatApplyDamage(const AuCombatAttacker& attacker, const AuCombatWeapon& weapon,
	const AuPoint& weaponLocation, const AuPoint& hit, AuCombatResult& result)
{
	DaAtom::CombatApplyDamage(attacker, weapon, weaponLocation, hit, result);
	if(!g_Au.IsLegacyGeneration() || !g_Au.IsSceneWorker()) return;
	const AuPoint location = Transform().Project(hit);
	const double radius = 500 * FeetPerMeter();
	bool changed = false;
	{
		QMutexLocker lock(&m_Runtime->defenseLock);
		for(auto& shield : m_Runtime->shields)
			if(shield.enabled && shield.charge > 0 && location.Distance2(shield.center) <= (radius + 1) * (radius + 1))
			{
				// DaCity::DamageBuilding 0x287de0: only damage blocked by the
				// shield drains charge, at one unit per 10 * (1 + .05 * TL) hits.
				const float absorbed = float(result.m_AuxArmor1) + float(result.m_AuxArmor2);
				const float spent = absorbed / (10.f * (1.f + .05f * shield.technology));
				shield.charge = qMax(0.f, shield.charge - spent); changed = spent > 0;
				break;
			}
	}
	auto* world = dynamic_cast<DaWorldLL*>(Parent());
	AuGlobeLL ll;
	AuLegacyCity::Development selected;
	if(world && world->LLOfLoc(ll, location) && DevelopmentAt(ll, selected)
		&& selected.industryId != 2 && selected.industryId != 129)
	{
		const qint64 now = AuTime::CurrentMSecsSinceEpoch();
		bool destroyed = false;
		{
			QWriteLocker lock(&m_CityLock);
			for(auto& building : m_City.developments)
				if(building.id == selected.id && !building.demolished && !building.IsDestroyed())
				{
					if(!DamageLegacyBuilding(building, weapon, result)) break;
					destroyed = building.IsDestroyed();
					if(destroyed) LogBuildingDestruction(m_City, building, now);
					if(!attacker.m_Id.IsNull())
					{
						if(!m_City.lastAttack || now - m_City.lastAttack >= 60000)
							AuLegacyCity::AppendCityEvent(m_City, AuEventLogEntry::BuildingAttacked, attacker.m_Name, now);
						m_City.lastAttack = now;
					}
					m_City.lastEmployment = 0;
					++m_CityRevision; changed = true;
					break;
				}
		}
		if(destroyed) PublishDevelopmentRemoval(selected);
	}
	if(changed) SetModified(NOTIFY_Scene);
}

void DaLegacyCity::TockBuildings(qint64 now)
{
	QVector<AuLegacyCity::Development> destroyed;
	bool changed = false;
	{
		QWriteLocker lock(&m_CityLock);
		if(std::none_of(m_City.developments.cbegin(), m_City.developments.cend(), [](const AuLegacyCity::Development& building) {
			return !building.demolished && (building.damage || building.onFire);
		})) return;
		int firefighters = 1, population = m_City.population;
		QVector<int> buildings;
		for(int index = 0; index < m_City.developments.size(); ++index)
		{
			const auto& building = m_City.developments[index];
			if(building.demolished || building.industryId == 2) continue;
			buildings.append(index);
			if(building.industryId == 122 && !building.IsDestroyed()) firefighters += building.completedLevels;
		}
		// Original Tock alternates LL traversal every half minute, sharing a
		// limited firefighting/population budget between the burning buildings.
		std::sort(buildings.begin(), buildings.end(), [this](int a, int b) {
			return m_City.developments[a].location < m_City.developments[b].location;
		});
		if(now % 60000 > 30000) std::reverse(buildings.begin(), buildings.end());
		const bool underAttack = m_City.lastAttack && now - m_City.lastAttack <= 771428;
		for(int index : buildings)
		{
			auto& building = m_City.developments[index];
			if(building.onFire)
			{
				const int chance = qMin(4, qMin(firefighters, population));
				if(chance > 0)
				{
					if(g_Au.Dice().Roll(1, 100) <= chance)
					{ building.onFire = false; m_City.lastEmployment = 0; changed = true; }
					firefighters -= chance; population -= chance;
				}
				if(building.onFire)
				{
					AuCombatWeapon fire(WM_Contact);
					AuCombatResult result;
					result.m_Damage1 = g_Au.Dice().Roll(1, 10) * 25;
					if(DamageLegacyBuilding(building, fire, result))
					{
						changed = true;
						if(building.IsDestroyed())
						{
							LogBuildingDestruction(m_City, building, now);
							destroyed.append(building); m_City.lastEmployment = 0;
						}
					}
				}
			}
			// TickDevelopment/RepairDamage 0x2d2ef0/0xfa8d0: one damage
			// unit repaired by employed citizens, never while burning/attacked.
			if(building.damage && !building.onFire && building.employees && !underAttack)
			{
				if(building.IsDestroyed()) m_City.lastEmployment = 0;
				--building.damage; changed = true;
			}
		}
		if(changed) ++m_CityRevision;
	}
	for(const auto& building : destroyed) PublishDevelopmentRemoval(building);
	if(changed) SetModified(NOTIFY_Scene);
}

int DaLegacyCity::TestMissileHit(const AuPoint& location, float proximity) const
{
	Q_UNUSED(proximity);
	if(!g_Au.IsLegacyGeneration()) return 0;
	const double radius = 500 * FeetPerMeter();
	QMutexLocker lock(&m_Runtime->defenseLock);
	for(const auto& shield : m_Runtime->shields)
		if(shield.enabled && shield.charge > 0 && location.Distance2(shield.center) <= radius * radius) return 2;
	return 0;
}

void DaLegacyCity::RenderDefenseShields(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom) const
{
	if(!g_Au.IsLegacyGeneration() || !ari.re || !sceneAtom) return;
	const auto model = matrices.constFind(Id());
	if(model == matrices.cend()) return;
	const AuMatrix4x4 worldModel = model->Matrix() * Transform().Inverse();
	QVector<Runtime::Shield> shields;
	{ QMutexLocker lock(&m_Runtime->defenseLock); shields = m_Runtime->shields; }
	const bool cullingEnabled = ari.re->glIsEnabled(GL_CULL_FACE);
	GLint previousCull = GL_BACK, previousFront = GL_CW;
	ari.re->glGetIntegerv(GL_CULL_FACE_MODE, &previousCull);
	ari.re->glGetIntegerv(GL_FRONT_FACE, &previousFront);
	for(const auto& shield : shields)
	{
		if(!shield.enabled || shield.charge <= 0 || shield.maximum <= 0) continue;
		const float radius = 500 * FeetPerMeter();
		AuMatrix4x4 shieldModel(worldModel); shieldModel.Translate(shield.center);
		float hitPositions[MAX_SHIELD_HIT_EFFECTS * 4] = {}, hitDurations[MAX_SHIELD_HIT_EFFECTS] = {};
		int hits = 0;
		if(EffectsOnClient())
			for(const auto& effect : EffectsOnClient()->m_Effects)
			{
				if(hits >= MAX_SHIELD_HIT_EFFECTS) break;
				const float remaining = effect.VisualDuration() - effect.SecondsOffset();
				if(!effect.IsShieldHit() || remaining <= 0) continue;
				const AuPoint hit = Transform().Project(effect.OriginLoc()) - shield.center;
				if(hit.Length2() > (radius + 1) * (radius + 1)) continue;
				hitPositions[hits * 4] = float(hit.x); hitPositions[hits * 4 + 1] = float(hit.y);
				hitPositions[hits * 4 + 2] = float(hit.z); hitPositions[hits * 4 + 3] = qMin(2000.f, 100.f + effect.Gain() * 50.f);
				hitDurations[hits++] = remaining;
			}
		const float strength = 10 * shield.charge / shield.maximum;
		ari.re->glEnable(GL_BLEND); ari.re->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		ari.re->glDepthMask(GL_FALSE);
		// One visible shell and one animated texture layer avoid eight
		// full-screen blended passes for each 500-metre city shield.
		const bool inside = worldModel.UnProject(ari.re->EyeLocation()).Distance2(shield.center) < radius * radius;
		ari.re->glEnable(GL_CULL_FACE); ari.re->glFrontFace(GL_CW);
		ari.re->glCullFace(inside ? GL_FRONT : GL_BACK);
		ari.re->RenderShieldBubble(projection, shieldModel, radius, radius, radius,
			strength, false, strength, false, strength, false, strength, false, strength, false, strength, false,
			AuTime::CurrentMinCycle(), hits ? 5.f : 20.f, hitPositions, hitDurations, hits != 0, 1);
		ari.re->glDepthMask(GL_TRUE); ari.re->glDisable(GL_BLEND);
	}
	ari.re->glCullFace(previousCull); ari.re->glFrontFace(previousFront);
	if(!cullingEnabled) ari.re->glDisable(GL_CULL_FACE);
}

QVector<DaLegacyCity::DefensePost> DaLegacyCity::DefensePosts() const
{
	QVector<DefensePost> posts;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!g_Au.IsLegacyGeneration() || !world || !catalogue) return posts;
	const auto state = Snapshot();
	for(const auto& development : state.developments)
	{
		if(development.demolished || development.IsDestroyed() || !development.completedLevels
			|| (development.industryId != 11 && development.industryId != 12 && development.industryId != 128)) continue;
		const auto design = development.Blueprint();
		if(!design) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(development.location, development.altitudeMSL),
			development.facingRadians, nullptr, AuPoint(), placement);
		for(const auto& item : BuildingStations(*design, development))
		{
			if(!(development.industryId == 11 && item.station.IsFireControl())
				&& !(development.industryId == 12 && item.station.Type() == AuStation::Console_Shield)
				&& !(development.industryId == 128 && item.station.IsTurret())) continue;
			DefensePost post;
			post.development = development; post.stationId = item.id;
			post.station = AuStation(item.station.Type(), placement * item.station.OpM(), item.station.OccPos(), item.station.SeatIndex());
			post.module = COMMODITYID(catalogue->RuntimeCommodityId(AuLegacyCity::CommodityId(design->header.module)));
			post.emitter = placement.Project(item.floor + AuPoint(0, 0, AuLegacyBd::DeckHeight / 2));
			if(development.industryId == 11)
				for(const auto& detail : design->details)
					if(detail.detailType == 99 && detail.deck >= development.minimumDeck && detail.deck <= development.maximumDeck)
					{
						const QPointF point = AuLegacyShip::DecodePoint(detail.packedXY);
						post.emitter = placement.Project(AuPoint(point.x(), point.y(), detail.deck * AuLegacyBd::DeckHeight + AuLegacyBd::DeckHeight / 2));
						break;
					}
			post.range = development.industryId == 11 ? 85000.f * (1.f + .05f * development.technology) : 0;
			// DaSentient::OperateTurret(city) 0x399460 uses module range,
			// not AuCombatWeapon's ammo-only range (zero for ballistic rounds).
			if(development.industryId == 128)
				post.range = post.module == CID_EnergyWeaponTurretModule
					? float(1000 * FeetPerMeter()) * (1.f + .05f * development.technology)
					: post.module == CID_WeaponLauncherTurretModule ? 85000.f : 2500.f;
			posts.append(post);
		}
	}
	return posts;
}

bool DaLegacyCity::WeaponStation(const DaCreature& who, AuLegacyCity::Development& development,
	COMMODITYID& module, AuPoint& emitterWorld, float& range) const
{
	AuStation station;
	if(!Station(who, station, &development) || !station.IsFireControl()) return false;
	for(const auto& post : DefensePosts())
		if(post.development.id == development.id && post.stationId == who.StationId())
		{
			module = post.module; emitterWorld = post.emitter; range = post.range;
			return development.industryId == 11;
		}
	return false;
}

AuItem* DaLegacyCity::WeaponAmmunition(COMMODITYID module) const
{
	const auto* catalogue = ReadyCityCatalogue();
	if(!catalogue || !g_Au.IsSceneWorker()) return nullptr;
	QReadLocker lock(&m_CityLock);
	AuItemHash inventory; QString error;
	if(!AuLegacyCity::ReadCityInventory(m_City.inventory, *catalogue, inventory, error)) return nullptr;
	for(const COMMODITYID commodity : AuOrdnance::WeaponPreferences())
		if(DbCommodity::IsAmmunitionForWeapon(module, commodity))
		{
			const auto best = inventory.FindBest(commodity);
			if(best != inventory.end() && best->second->Count()) return best->second->Clone();
		}
	// Turrets also accept small arms not listed in the bay preference table.
	const AuItem* best = nullptr;
	for(const auto& entry : inventory)
		if(entry.second->Count() && DbCommodity::IsAmmunitionForWeapon(module, entry.first)
			&& (!best || entry.second->IsBetter(*best))) best = entry.second;
	return best ? best->Clone() : nullptr;
}

AuItem* DaLegacyCity::DefenseAmmunition(const DefensePost& post) const
{
	if(post.development.industryId == 128)
	{
		QMutexLocker lock(&m_Runtime->lock);
		const auto rounds = m_Runtime->towerOrdnance.constFind(post.Key());
		if(rounds != m_Runtime->towerOrdnance.cend() && rounds->RoundsCount() > 0
			&& DbCommodity::IsAmmunitionForWeapon(post.module, rounds->CommodityId())) return rounds->Ammo()->Clone();
	}
	return WeaponAmmunition(post.module);
}

bool DaLegacyCity::FireStationWeapon(DaPerson& gunner, const AuId& targetId, int powerSetting)
{
	AuStation station; AuLegacyCity::Development development;
	if(!Station(gunner, station, &development)) return false;
	for(const auto& post : DefensePosts())
		if(post.development.id == development.id && post.stationId == gunner.StationId()
			&& (station.IsFireControl() || station.IsTurret()))
		{
			AuId target = targetId;
			if(station.IsTurret() && target.IsNull())
			{
				AuMatrix4x4 gun, muzzle;
				QScopedPointer<AuItem> ammo(DefenseAmmunition(post));
				if(!ammo || !TurretMatrices(gunner, gun, muzzle)) return false;
				const AuPoint eye = Transform().UnProject(muzzle.Translation());
				const AuPoint look = eye + Transform().UnProjectVector(muzzle.ProjectVector(0, 0, 1)) * post.range;
				AuPoint hit = look; unsigned int part = 0; bool shield = false;
				const auto* environment = FindEnvironmentAtom();
				if(!environment) return false;
				const DaAtom* sighted = environment->SightTarget(&gunner, eye, EnvTransform().Inverse(), nullptr,
					hit, part, shield, nullptr);
				if(!sighted) return false;
				target = sighted->Id();
			}
			return FireDefenseWeapon(gunner, post, target, powerSetting);
		}
	return false;
}

bool DaLegacyCity::FireDefenseWeapon(DaCreature& gunner, const DefensePost& post, const AuId& targetId, int powerSetting)
{
	if(!g_Au.IsSceneWorker() || !Ether() || !Parent() || !StationsPowered() || gunner.InArenaCannotFireWeapons()) return false;
	const auto& development = post.development;
	const COMMODITYID module = post.module;
	AuPoint emitterWorld = post.emitter;
	const bool tower = development.industryId == 128;
	if(tower && gunner.IsTurretPose())
	{
		AuMatrix4x4 gun, muzzle;
		if(TurretMatrices(gunner, gun, muzzle)) emitterWorld = muzzle.Translation();
	}
	DaAtom* environment = FindEnvironmentAtom();
	DaAtom* target = environment ? environment->FindIdRecursive(targetId) : nullptr;
	if(!target || target == this || target == Parent() || target->IsNoncombatant()) return false;
	QScopedPointer<AuItem> ammo(DefenseAmmunition(post));
	if(!ammo)
	{
		if(auto* person = dynamic_cast<DaPerson*>(&gunner))
			person->Thought(tr("No compatible ammunition is available in the city inventory."));
		return false;
	}
	AuOrdnance towerRounds;
	if(tower)
	{
		{ QMutexLocker lock(&m_Runtime->lock); towerRounds = m_Runtime->towerOrdnance.value(post.Key()); }
		if(towerRounds.RoundsCount() > 0 && !DbCommodity::IsAmmunitionForWeapon(module, towerRounds.CommodityId()))
			towerRounds = AuOrdnance();
		if(towerRounds.RoundsCount() <= 0)
		{
			AuItemHash reserved;
			if(DbCommodity::IsEnergyWeapon(ammo->CommodityId()))
			{
				if(ReserveStationPower(1, reserved) != 1) return false;
			}
			else
			{
				const auto* catalogue = ReadyCityCatalogue();
				if(!catalogue) return false;
				QWriteLocker lock(&m_CityLock); AuItemHash inventory; QString error;
				if(!AuLegacyCity::ReadCityInventory(m_City.inventory, *catalogue, inventory, error)) return false;
				auto stored = inventory.Find(*ammo);
				if(stored == inventory.end() || !stored->second->Count()) return false;
				stored->second->Consume(1);
				if(!stored->second->Count()) inventory.Erase(stored);
				if(!AuLegacyCity::WriteCityInventory(inventory, m_City.inventory, error)) return false;
				++m_CityRevision;
			}
			towerRounds.Load(*ammo, DbCommodity::MaxTurretRounds(ammo->CommodityId()));
			{ QMutexLocker lock(&m_Runtime->lock); m_Runtime->towerOrdnance.insert(post.Key(), towerRounds); }
			SetModified();
			return false; // The shared ordnance reload time must elapse.
		}
		if(!towerRounds.CanFire() || !DbCommodity::IsAmmunitionForWeapon(module, towerRounds.CommodityId())) return false;
		ammo.reset(towerRounds.Ammo()->Clone());
	}
	const float range = post.range;
	const AuPoint muzzleLocation = Transform().UnProject(emitterWorld);
	const AuPoint targetSystem = target->WeaponLockLocation(EnvTransform().Project(muzzleLocation), module);
	const AuPoint destination = EnvTransform().UnProject(targetSystem);
	if(muzzleLocation.Distance2(destination) > double(range) * range) return false;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	{
		QMutexLocker lock(&m_Runtime->lock);
		if(now - m_Runtime->weaponLastFired.value(post.Key()) < (tower ? 1000 : 2000)) return false;
		m_Runtime->weaponLastFired.insert(post.Key(), now);
	}
	struct ShotReservation
	{
		Runtime& runtime; quint64 development; qint64 time; bool committed;
		ShotReservation(Runtime& r, quint64 id, qint64 now) : runtime(r), development(id), time(now), committed(false) {}
		~ShotReservation()
		{
			if(committed) return;
			QMutexLocker lock(&runtime.lock);
			if(runtime.weaponLastFired.value(development) == time) runtime.weaponLastFired.remove(development);
		}
	} shot(*m_Runtime, post.Key(), now);
	const quint32 units = development.completedLevels * 50;
	const quint32 maximum = module == CID_EnergyWeaponBayModule ? AuDef::BayWeaponProjectors(units)
		: module == CID_BallisticWeaponBayModule ? AuDef::BayWeaponCannons(units)
		: module == CID_WeaponDeploymentBayModule ? AuDef::BayWeaponEjectorRacks(units) : AuDef::BayWeaponLaunchers(units);
	int fired = tower ? 1 : qMax(1, int(maximum) * (qBound(0, powerSetting, 40) + 1) / 41);
	if(!DbCommodity::IsEnergyWeapon(ammo->CommodityId())) fired = qMin(fired, int(ammo->Count()));
	AuItemHash reserved;
	if(tower) { /* Charged magazine was reserved at reload. */ }
	else if(DbCommodity::IsEnergyWeapon(ammo->CommodityId())) fired = ReserveStationPower(fired, reserved);
	else
	{
		const auto* catalogue = ReadyCityCatalogue();
		if(!catalogue) return false;
		QWriteLocker lock(&m_CityLock); AuItemHash inventory; QString error;
		if(!AuLegacyCity::ReadCityInventory(m_City.inventory, *catalogue, inventory, error)) return false;
		auto stored = inventory.Find(*ammo);
		if(stored == inventory.end()) return false;
		fired = qMin(fired, int(stored->second->Count()));
		stored->second->Consume(fired);
		if(!stored->second->Count()) inventory.Erase(stored);
		if(!fired || !AuLegacyCity::WriteCityInventory(inventory, m_City.inventory, error)) return false;
		++m_CityRevision;
	}
	if(fired <= 0) return false;
	shot.committed = true;
	if(tower)
	{
		towerRounds.Fired();
		QMutexLocker lock(&m_Runtime->lock); m_Runtime->towerOrdnance.insert(post.Key(), towerRounds);
	}
	if(tower && dynamic_cast<DaNpc*>(&gunner))
	{
		// Replicate the shot marker before AddEffect queues this shot. The
		// client can then apply its exact aim in the same update as the effect.
		QMutexLocker lock(&m_Runtime->defenseLock);
		auto aim = m_Runtime->turretAims.find(post.Key());
		if(aim != m_Runtime->turretAims.end()) ++aim->shot;
	}
	if(DbCommodity::IsEnergyWeapon(ammo->CommodityId()))
	{
		AuCombatWeapon weapon(ammo.data(), fired); weapon.m_Range = range;
		AuPoint hit = destination; unsigned int part = 0; bool shield = false;
		const DaAtom* observer = this;
		if(tower) observer = &gunner;
		DaAtom* hitAtom = environment->SightTarget(observer, muzzleLocation, EnvTransform().Inverse(), nullptr,
			hit, part, shield, nullptr);
		AuEffect effect(muzzleLocation, AuPoint(), AuPoint(), AuOrdnance::SoundFired(ammo->CommodityId()),
			1, 1, AuOrdnance::VisualFired(ammo->CommodityId()));
		effect.SetTargetLoc(hit); effect.SetEnergyBeamEffect(weapon.m_w1.m_Effect); AddEffect(effect);
		if(hitAtom)
		{
			AuCombatAttacker attacker(gunner.Id(), gunner.Name(), gunner.EmpireId()); attacker.m_MuzzleLoc = muzzleLocation;
			AuCombatDefender defender(hitAtom, hit, shield, muzzleLocation.Distance(hit)); AuCombatResult result;
			AttackTarget(attacker, defender, weapon, true, result);
		}
		RefundStationPower(reserved, fired);
	}
	else
	{
		DaMissile* missile = new DaMissile(*ammo, fired, gunner.EmpireId(), targetId, target->EnvTransform().UnProject(targetSystem));
		missile->ConnectSignals(); missile->Create();
		AuMatrix4x4 transform; transform.Translate(emitterWorld);
		transform *= AuPoint(0, 0, 1).GetAlignmentTransform(Parent()->EnvTransform().UnProject(targetSystem) - emitterWorld);
		missile->SetPosAndOrient(AuAtomPos(ParentId(), transform)); Ether()->AddAtom(missile);
		missile->SetInScene(); missile->SetVector(AuPoint(0, 0, missile->MuzzleExitVelocity())); missile->SetInMotion();
		const bool cityCredit = gunner.EmpireId() == EmpireId();
		missile->ArmWeapon(cityCredit ? Id() : gunner.Id(), cityCredit ? Name() : gunner.Name(), gunner.EmpireId());
		missile->SetOwnerIgnored(true);
		g_Au.AtomAdded(missile->Id()); missile->SetNormal(); missile->TickTock();
		const VISUAL_EFFECT visual = AuOrdnance::VisualFired(ammo->CommodityId());
		AuPoint effectRotation;
		if(tower && visual == VISUAL_FireCannon)
			effectRotation = AuPoint(0, 1, 0).GetAlignmentTransform(destination - muzzleLocation).GetRotation();
		AuEffect effect(muzzleLocation, effectRotation, AuPoint(), AuOrdnance::SoundFired(ammo->CommodityId()), 1, 1, visual);
		effect.SetTargetLoc(destination); AddEffect(effect);
	}
	SetModified();
	return true;
}

bool DaLegacyCity::HospitalPatient(const DaCreature& patient, quint32& developmentId,
	AuStation& medic, quint16& medicStationId) const
{
	developmentId = 0; medicStationId = 0;
	const DaWorldLL* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || patient.ParentId() != world->Id() || !patient.IsPatientStationPose()
		|| !patient.StationId()) return false;
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
	for(const auto& building : m_Runtime->buildings)
	{
		if(building.state.industryId != 121 || !building.state.constructed || building.state.demolished || building.state.IsDestroyed()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		for(const auto& item : building.stations)
		{
			if(item.id != patient.StationId() || item.station.Type() != AuStation::Console_Patient
				|| patient.Location().Distance2(WorldBuildingStation(item, placement, patient).OpM().Translation()) >= 4) continue;
			const LegacyBuildingStation* nearest = nullptr;
			double best = std::numeric_limits<double>::max();
			for(const auto& candidate : building.stations)
				if(candidate.station.Type() == AuStation::Console_Medic && candidate.deck == item.deck)
				{
					const double distance = candidate.floor.Distance2(item.floor)
						+ (candidate.room == item.room ? 0 : 1e12);
					if(distance < best) { nearest = &candidate; best = distance; }
				}
			developmentId = building.state.id;
			if(nearest)
			{
				medicStationId = nearest->id;
				medic = AuStation(nearest->station.Type(), placement * nearest->station.OpM(), nearest->station.OccPos(), 0);
			}
			else
			{
				// A custom hospital can have a surgery unit without a separate
				// doctor's console. Its civilian treats the patient at the bedside.
				AuMatrix4x4 bedside; bedside.Translate(item.floor + AuPoint(3, 0, AuStation::SeatHeight()));
				medicStationId = item.id;
				medic = AuStation(AuStation::Console_Medic, placement * bedside, AuStation::Occupant_Sit, 0);
			}
			return true;
		}
	}
	return false;
}

bool DaLegacyCity::Route(quint32 development, const AuPoint& from, const AuPoint& to,
	QVector<AuLegacyBd::Paths::RoutePoint>& points, bool useGroundLevelDoors) const
{
	points.clear();
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return false;
	QMutexLocker lock(&m_Runtime->lock);
	if(!m_Runtime->CollisionInRange(*this, *world, from, to, 2000 * FeetPerMeter())) return false;
	m_Runtime->Ensure(*this, true);
	for(const auto& building : m_Runtime->buildings)
		if(building.state.id == development && m_Runtime->CurrentCollision(building))
		{
			AuMatrix4x4 transform;
			world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
				building.state.facingRadians, nullptr, AuPoint(), transform);
			if(!building.paths.Route(transform.UnProject(from), transform.UnProject(to), points, useGroundLevelDoors)) return false;
			for(auto& point : points) point.location = transform.Project(point.location);
			return true;
		}
	return false;
}

QString DaLegacyCity::TargetDesc(const AuPoint& spottedLocation, quint32 spotterEmpire, AuId& targetId,
	POLITICAL_STANCE& stanceToTarget) const
{
	// DaCity::TargetDesc, AuAtom13 0x2d13d0. Both spotting key variants
	// already use this virtual description through the normal scene target.
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	AuGlobeLL ll; AuLegacyCity::Development development;
	if(!g_Au.IsLegacyGeneration() || !world || !catalogue
		|| !world->LLOfLoc(ll, Transform().Project(spottedLocation)) || !DevelopmentAt(ll, development, true))
		return DaAtom::TargetDesc(spottedLocation, spotterEmpire, targetId, stanceToTarget);
	const auto state = Snapshot();
	quint32 empire = state.controllingEmpire;
	const auto* industry = catalogue->Industry(AuLegacyCity::IndustryId(development.industryId));
	QString description = industry ? industry->name : tr("Building");
	if(development.industryId == 2)
	{
		// Original road descriptions distinguish slabs and landscaping, rather
		// than reporting every road as its selected pavement recipe.
		switch(development.constructionProcessId)
		{
		case 5: description = tr("Graded Area"); break;
		case 74: description = tr("Irrigated Area"); break;
		case 80: description = tr("Defoliated Area"); break;
		case 81: description = tr("Cleared Area"); break;
		default: description = development.roadSlab ? tr("Road Slab") : tr("Road"); break;
		}
	}
	else
	{
		if(development.industryId == 1 || development.industryId == 10)
			for(int index = 0; index < state.flags.size(); ++index)
				if(state.flags[index].location == development.location)
				{
					empire = state.flags[index].empire;
					if(development.industryId == 10)
						description += QStringLiteral(" ") + QChar(ushort('A' + qMax(1, index) - 1));
					break;
				}
		if(development.technology) description += tr(" TL%1").arg(int(development.technology) + 1);
		const quint32 total = quint32(development.HitsTotal()) * 25;
		const quint32 current = total - qMin(total, quint32(development.damage) * 25);
		if(total)
		{
			if(current < total || development.onFire) description += tr(" %L1/%L2hp").arg(current).arg(total);
			else description += tr(" %L1hp").arg(total);
			if(development.onFire) description += tr(" BURNING!");
		}
	}
	QString owner;
	const auto& data = g_Au.LockDataForRead(); data.EmpireName(empire, owner); g_Au.UnlockData();
	if(!owner.isEmpty()) description.prepend(owner + QStringLiteral(" "));
	targetId = Id();
	stanceToTarget = PoliticalStance(spotterEmpire, empire);
	description += tr(" in %1 at %2 %3").arg(state.name, ll.ToString(), world->Name());
	if(const auto* sector = FindParentSector())
		description += tr(", %1 %2, %3").arg(sector->Name(), sector->Description(), GalaxyName(Galaxy()));
	return description;
}

bool DaLegacyCity::DevelopmentAt(const AuGlobeLL& location, AuLegacyCity::Development& result, bool includeLandscapers) const
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	if(!world || !catalogue || !g_Au.IsLegacyGeneration() || IsDead()) return false;
	const auto state = Snapshot();
	// DaCity::DevelopmentContainingBuildingsLocked (2016 0x28d700) gives
	// buildings priority over roads, with biodomes as the final fallback.
	for(int pass = 0; pass < 3; ++pass)
		for(const auto& development : state.developments)
		{
			const int category = development.industryId == 129 ? 2 : development.industryId == 2 ? 1 : 0;
			if(category != pass || development.demolished || (!includeLandscapers && development.IsLandscaper())) continue;
			AuMatrix4x4 placement;
			world->BuildingConstructionTransform(world->LocOfLL(development.location, development.altitudeMSL),
				development.facingRadians, nullptr, AuPoint(), placement);
			bool contains = false;
			if(development.industryId == 2)
			{
				const double halfLength = development.roadLengthMeters * FeetPerMeter() / 2;
				AuGlobeLLF start, end;
				if(world->LLOfLoc(start, placement.Project(AuPoint(0, -halfLength, 0)))
					&& world->LLOfLoc(end, placement.Project(AuPoint(0, halfLength, 0))))
					contains = RoadContains(*world, development, start, end, location.ToLLF(), 0);
			}
			else
			{
				const auto* recipe = ConstructionRecipe(development.industryId, development.constructionProcessId);
				if(!recipe) continue;
				const double radius = (development.industryId == 129 ? development.biodomeRadiusMeters : recipe->buildRadius) * FeetPerMeter();
				const AuPoint point = world->LocOfLL(location, development.altitudeMSL);
				// The original building-map index rejects distant sites before
				// Contains tests the tangent-plane square. Reject the far side too.
				if(point.Distance2(placement.Translation()) > 4 * radius * radius) continue;
				const AuPoint local = placement.UnProject(point);
				contains = development.industryId == 129 ? std::hypot(local.x, local.y) <= radius
					: std::abs(local.x) <= radius && std::abs(local.y) <= radius;
			}
			if(contains) { result = development; return true; }
		}
	return false;
}

void DaLegacyCity::PaintOnSurfaceMap(const DaWorldLL& world, QPainter& painter, unsigned int width, unsigned int height) const
{
	if(!g_Au.IsLegacyGeneration() || IsDead() || !width || !height) return;
	const auto state = Snapshot();
	const auto mapPoint = [width, height](const AuGlobeLLF& location) {
		return QPoint(int((location.Longitude() + PIf) * width / (2 * PIf)),
			int((PIf / 2 - location.Latitude()) * height / PIf));
	};
	// DaCity::PaintOnSurfaceMap (2016 0x2a3a90): roads first, then all
	// building dots, followed by the airport, town square and military dots.
	for(const auto& development : state.developments)
	{
		if(development.demolished || development.industryId != 2) continue;
		const quint8 process = development.constructionProcessId;
		if(process == 5 || process == 74 || process == 80 || process == 81) continue;
		painter.setPen(QPen(development.roadSlab ? QColor(0, 0, 0, 255) : QColor(32, 32, 32, 100),
			development.roadSlab ? 5.f : 0.f));
		AuMatrix4x4 placement;
		world.BuildingConstructionTransform(world.LocOfLL(development.location, development.altitudeMSL),
			development.facingRadians, nullptr, AuPoint(), placement);
		const double halfLength = development.roadLengthMeters * FeetPerMeter() / 2;
		AuGlobeLLF start, end;
		if(!world.LLOfLoc(start, placement.Project(AuPoint(0, -halfLength, 0)))
			|| !world.LLOfLoc(end, placement.Project(AuPoint(0, halfLength, 0)))) continue;
		const QPoint a = mapPoint(start), b = mapPoint(end);
		if(std::abs(end.Longitude() - start.Longitude()) < PIf)
			painter.drawLine(a, b);
		else if(a.x() < b.x())
		{
			const int length = a.x() + int(width) - b.x();
			const float fraction = length > 0 ? float(a.x()) / length : 0;
			const int seamY = int(a.y() + fraction * (b.y() - a.y()));
			painter.drawLine(a, QPoint(0, seamY));
			painter.drawLine(b, QPoint(int(width), seamY));
		}
		else
		{
			const int length = b.x() + int(width) - a.x();
			const float fraction = length > 0 ? float(b.x()) / length : 0;
			const int seamY = int(b.y() + fraction * (b.y() - a.y()));
			painter.drawLine(b, QPoint(0, seamY));
			painter.drawLine(a, QPoint(int(width), seamY));
		}
	}
	painter.setPen(QPen(QColor(255, 255, 32, 100), 0.f));
	for(const auto& development : state.developments)
		if(!development.demolished && development.industryId != 2)
			painter.drawPoint(mapPoint(development.location));
	for(const auto& development : state.developments)
	{
		if(development.demolished) continue;
		QColor color;
		switch(development.industryId)
		{
		case 111: color = QColor(32, 255, 32, 255); break; // Airport terminal.
		case 1: color = QColor(192, 32, 255, 255); break; // Town square.
		case 10: case 11: case 12: case 128: color = QColor(255, 128, 32, 255); break;
		default: continue;
		}
		painter.setPen(QPen(color, 0.f));
		painter.drawPoint(mapPoint(development.location));
	}
}

AuLegacyCityProtocol::SurfaceCity DaLegacyCity::SurfaceSnapshot(float radiansPerFootX, float radiansPerFootY) const
{
	using namespace AuLegacyCityProtocol;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!g_Au.IsLegacyGeneration() || IsDead() || !world
		|| AuLegacyCity::EnclosureNeeded(*world, Transform().Translation()) == 2) return SurfaceCity();
	bool powered;
	{ QReadLocker stateLock(&m_CityLock); powered = m_City.capacitor > 0; }
	powered = powered || world->AtomType() == ATOM_WorldRingSection;
	QMutexLocker lock(&m_Runtime->lock);
	m_Runtime->EnsureSites(*this, *world);
	m_Runtime->surfaceSnapshot.powered = powered;
	if(m_Runtime->surfaceRevision == m_Runtime->terrainRevision) return m_Runtime->surfaceSnapshot;
	m_Runtime->surfaceRevision = m_Runtime->terrainRevision;
	m_Runtime->surfaceSnapshot.quads.clear();
	const auto mapPoint = [](const AuGlobeLLF& location) {
		return AuPoint(location.Longitude() / PIf, location.Latitude() / (PIf / 2.f), 0);
	};
	const auto appendQuad = [&](quint8 kind, const AuPoint& a, const AuPoint& b, const AuPoint& c, const AuPoint& d) {
		SurfaceQuad quad; quad.kind = kind;
		const AuPoint corners[] = {a, b, c, d};
		for(int i = 0; i < 4; ++i) { quad.xy[i * 2] = corners[i].x; quad.xy[i * 2 + 1] = corners[i].y; }
		m_Runtime->surfaceSnapshot.quads.append(quad);
	};
	for(const auto& site : m_Runtime->sites)
	{
		if(m_Runtime->surfaceSnapshot.quads.size() >= MaximumSurfaceQuads) break;
		const auto& dev = site.state;
		if(dev.demolished || dev.IsLandscaper()) continue;
		if(dev.industryId == 2)
		{
			// DaCity::RenderOnSurfaceTexture 0x2b1990 / RenderRoadVerts
			// 0x2b3f40: half-width * 1.25, four dirt/paved road/slab colors.
			AuPoint a = mapPoint(site.roadStart), b = mapPoint(site.roadEnd);
			if(b.x - a.x > 1) b.x -= 2;
			if(b.x - a.x < -1) b.x += 2;
			AuPoint side(-(b.y - a.y), b.x - a.x, 0);
			if(side.Length2_2D() <= 0) continue;
			side.Unit_2D(dev.roadWidthMeters * FeetPerMeter() * .5 * 1.25);
			side.x *= radiansPerFootX; side.y *= radiansPerFootY;
			const bool paved = dev.constructed && dev.constructionProcessId != 1;
			appendQuad((paved ? 2 : 0) + (dev.roadSlab ? 1 : 0),
				a - side, b - side, b + side, a + side);
		}
		else
		{
			// A simple site footprint supplements the recovered road layer;
			// orbital views do not need the full authored building geometry.
			AuPoint corners[4];
			const AuPoint local[] = {AuPoint(-site.halfWidth, -site.halfLength, 0),
				AuPoint(-site.halfWidth, site.halfLength, 0), AuPoint(site.halfWidth, site.halfLength, 0),
				AuPoint(site.halfWidth, -site.halfLength, 0)};
			bool valid = true;
			for(int i = 0; i < 4; ++i)
			{
				AuGlobeLLF location;
				if(!world->LLOfLoc(location, site.placement.Project(local[i]))) { valid = false; break; }
				corners[i] = mapPoint(location);
			}
			if(valid) appendQuad(4, corners[0], corners[1], corners[2], corners[3]);
		}
	}
	return m_Runtime->surfaceSnapshot;
}

void DaLegacyCity::RenderOnSurfaceTexture(AuGLEffects& re, float radiansPerFootX, float radiansPerFootY) const
{
	RenderSurfaceSnapshot(re, SurfaceSnapshot(radiansPerFootX, radiansPerFootY));
}

void DaLegacyCity::RenderSurfaceSnapshot(AuGLEffects& re, const AuLegacyCityProtocol::SurfaceCity& city)
{
	AuPointArray batches[5];
	for(const auto& quad : city.quads)
	{
		AppendCitySurfaceQuad(batches[quad.kind], AuPoint(quad.xy[0], quad.xy[1], 0),
			AuPoint(quad.xy[2], quad.xy[3], 0), AuPoint(quad.xy[4], quad.xy[5], 0), AuPoint(quad.xy[6], quad.xy[7], 0));
	}
	const bool powered = city.powered;
	// Alpha stores inverse glow, as expected by the existing near-globe and
	// ringworld shaders. Sunlit surfaces retain normal solar illumination.
	const QVector4D colors[] = {QVector4D(1, .5764706f, .16078432f, .9f),
		QVector4D(1, .5764706f, .16078432f, .95f),
		powered ? QVector4D(1, .81960785f, .69803923f, .85f) : QVector4D(1, .5764706f, .16078432f, .9f),
		powered ? QVector4D(.84705883f, .96862745f, 1, .9f) : QVector4D(1, .77254903f, .56078434f, .95f),
		QVector4D(.55f, .5f, .4f, powered ? .9f : 1.f)};
	const bool depthEnabled = re.glIsEnabled(GL_DEPTH_TEST), cullEnabled = re.glIsEnabled(GL_CULL_FACE);
	const bool blendEnabled = re.glIsEnabled(GL_BLEND);
	re.glDisable(GL_DEPTH_TEST); re.glDisable(GL_CULL_FACE);
	// Write the glow channel, rather than alpha-blending it into terrain alpha.
	re.glDisable(GL_BLEND);
	for(int i = 0; i < 5; ++i)
	{
		if(batches[i].isEmpty()) continue;
		re.GLSL().LineShader().SetColor(colors[i].x(), colors[i].y(), colors[i].z(), colors[i].w());
		AuGLVAO vao;
		vao.CreateForLines(re, batches[i], false, GL_STREAM_DRAW);
		if(vao.VAO()) { vao.SelectGL(); vao.DrawGL(GL_TRIANGLES); vao.DeselectGL(); vao.DeleteGL(); }
	}
	if(blendEnabled) re.glEnable(GL_BLEND);
	if(cullEnabled) re.glEnable(GL_CULL_FACE);
	if(depthEnabled) re.glEnable(GL_DEPTH_TEST);
}

void DaLegacyCity::DeleteDeviceObjects(AuAtomRenderInfo& ari)
{
	UpdateSiteTerrain(ari, true);
	QMutexLocker lock(&m_Runtime->lock);
	m_Runtime->asyncBuildAllowed = false;
	m_Runtime->DeleteDraw(ari, Id());
	DaAtom::DeleteDeviceObjects(ari);
}

void DaLegacyCity::GetRenderLightsRecursive(const DaPerson& person, const AuMatrix4x4& model,
	QList<AuGLSun>& suns, QList<AuGLLight>& lights) const
{
	DaAtom::GetRenderLightsRecursive(person, model, suns, lights);
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	if(!world || !g_Au.IsLegacyGeneration()) return;
	bool powered;
	{ QReadLocker stateLock(&m_CityLock); powered = m_City.capacitor > 0; }
	powered = powered || world->AtomType() == ATOM_WorldRingSection;
	const AuMatrix4x4 worldModel = model * Transform().Inverse();
	const double maximumDistance = 1000 * FeetPerMeter();
	QMutexLocker lock(&m_Runtime->lock); m_Runtime->Ensure(*this);
	for(const auto& building : m_Runtime->buildings)
	{
		if(building.mesh.exteriorLights.isEmpty()) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		if(!ExteriorLightsOn(*world, building.state, placement)) continue;
		const AuMatrix4x4 lightModel = worldModel * placement;
		for(const auto& light : building.mesh.exteriorLights)
		{
			const AuPoint location = lightModel.Project(Point(light.position));
			if(location.Length2() > maximumDistance * maximumDistance) continue;
			const float radius = float((light.runway ? 2 : 10) * FeetPerMeter());
			// Use the existing nearest-local-light selection, so an entire city's
			// fixtures do not displace the scene person's lamp or vehicle lights.
			lights.append(AuGLLight(Id(), AuGLLight::Item, .005f, 1.f / (radius * radius),
				ExteriorLightColor(light.runway, powered), location));
		}
	}
}

void DaLegacyCity::RenderAirportNavBeacon(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom) const
{
	if(!g_Au.IsLegacyGeneration() || !ari.re || !sceneAtom || IsDead() || !ari.textBrightness
		|| !sceneAtom->CanSeeBridgeIndicators()) return;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto model = matrices.constFind(Id());
	if(!world || model == matrices.cend()) return;
	{
		QReadLocker stateLock(&m_CityLock);
		bool hasAirport = false;
		for(const auto& dev : m_City.developments)
			if(dev.industryId == 111 && !dev.demolished && dev.completedLevels) { hasAirport = true; break; }
		if(!hasAirport) return;
	}
	// DaCity::RenderEnvironmentObject 0x2a8d70: a line from the city
	// origin to atmosphere radius + 2500 feet, with its name at the top.
	const AuMatrix4x4 worldModel = model->Matrix() * Transform().Inverse();
	const AuPoint bottom = Transform().Translation();
	AuPoint top = bottom;
	world->ElevateLoc(top, world->AtmosphereRadius() + 2500);
	QColor color = PoliticalStanceColor(sceneAtom->EmpireId(), EmpireId(), false);
	color.setRgbF(color.redF() * ari.textBrightness, color.greenF() * ari.textBrightness,
		color.blueF() * ari.textBrightness, 1);
	const AuMatrix4x4 clip = projection * worldModel;
	if(!ari.re->FrustumCulling() || AuViewFrustum(clip).IntersectsBox(bottom.Min(top), bottom.Max(top)))
	{
		QMutexLocker lock(&m_Runtime->lock);
		if(!m_Runtime->navBeaconVAO.VAO() || m_Runtime->navBeaconBottom != bottom || m_Runtime->navBeaconTop != top)
		{
			AuPointArray vertices;
			vertices.append(bottom);
			vertices.append(top);
			m_Runtime->navBeaconVAO.UpdateForLines(*ari.re, vertices, false, GL_STATIC_DRAW);
			m_Runtime->navBeaconBottom = bottom;
			m_Runtime->navBeaconTop = top;
		}
		auto& shader = ari.re->GLSL().LineShader();
		shader.Select(); shader.SetProjectionModelView(clip);
		shader.SetColor(color.redF(), color.greenF(), color.blueF(), 1);
		if(m_Runtime->navBeaconVAO.VAO())
		{
			m_Runtime->navBeaconVAO.SelectGL();
			m_Runtime->navBeaconVAO.DrawGL(GL_LINES);
			m_Runtime->navBeaconVAO.DeselectGL();
		}
		shader.Deselect();
	}
	// Reuse the modern airport's projected text path, alignment and blending.
	const bool blendEnabled = ari.re->glIsEnabled(GL_BLEND);
	GLint sourceRGB, destinationRGB, sourceAlpha, destinationAlpha;
	ari.re->glGetIntegerv(GL_BLEND_SRC_RGB, &sourceRGB); ari.re->glGetIntegerv(GL_BLEND_DST_RGB, &destinationRGB);
	ari.re->glGetIntegerv(GL_BLEND_SRC_ALPHA, &sourceAlpha); ari.re->glGetIntegerv(GL_BLEND_DST_ALPHA, &destinationAlpha);
	ari.re->glEnable(GL_BLEND); ari.re->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	ari.RenderText(projection, worldModel, top, Name(), color, Qt::AlignBottom | Qt::AlignHCenter);
	ari.re->glBlendFuncSeparate(sourceRGB, destinationRGB, sourceAlpha, destinationAlpha);
	if(!blendEnabled) ari.re->glDisable(GL_BLEND);
}

void DaLegacyCity::RenderEnvironmentObject(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom, AuRenderLastMap& last,
	RENDERPASS pass, DaAtomList& sc, DaAtomList& scFog, DaAtomList& scGlobe,
	DaAtomList& scGlobeFog, DaAtomList& scRing, DaAtomList& scRingFog)
{
	DaAtom::RenderEnvironmentObject(projection, ari, matrices, sceneAtom, last, pass,
		sc, scFog, scGlobe, scGlobeFog, scRing, scRingFog);
	if(pass == PASS_Near)
	{
		RenderCity(projection, ari, matrices, sceneAtom, false);
		RenderAirportNavBeacon(projection, ari, matrices, sceneAtom);
		RenderBuildingFires(projection, ari, matrices);
		last.Insert(matrices, this);
	}
}

void DaLegacyCity::RenderLast(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom,
	DaAtomList& sc, DaAtomList& scFog, DaAtomList& scGlobe,
	DaAtomList& scGlobeFog, DaAtomList& scRing, DaAtomList& scRingFog)
{
	DaAtom::RenderLast(projection, ari, matrices, sceneAtom, sc, scFog, scGlobe, scGlobeFog, scRing, scRingFog);
	RenderDefenseShields(projection, ari, matrices, sceneAtom);
}

void DaLegacyCity::RenderBuildingFires(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices)
{
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto model = matrices.constFind(Id());
	if(!g_Au.IsLegacyGeneration() || !ari.re || !world || model == matrices.cend()) return;
	const AuMatrix4x4 worldModel = model->Matrix() * Transform().Inverse();
	const auto state = Snapshot();
	for(const auto& building : state.developments)
	{
		if(building.demolished || (!building.onFire && !building.IsSmoldering())) continue;
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.location, building.altitudeMSL),
			building.facingRadians, nullptr, AuPoint(), placement);
		AuMatrix4x4 fireModel = worldModel * placement;
		// Center the flames on the site and keep their radius modest. This
		// user-requested adjustment replaces the original large roof-edge fire.
		const float size = LegacyBuildingFireRadiusFeet;
		const bool destroyed = building.IsDestroyed();
		const double height = destroyed ? 0 : building.maximumDeck < 2 ? .5 : (building.maximumDeck - 1) * AuLegacyBd::DeckHeight;
		fireModel.Translate(0, 0, height);
		if(ari.re->FrustumCulling() && !AuViewFrustum(projection * fireModel).IntersectsSphere(AuPoint(), size * 3)) continue;
		if(building.onFire) AuFireParticles::RenderEffect(m_Runtime->fire, projection, fireModel, *ari.re, size);
		AuMatrix4x4 smokeModel = worldModel * placement;
		smokeModel.Translate(0, 0, height);
		AuSmokeParticles::RenderEffect(m_Runtime->smoke, projection, smokeModel, *ari.re,
			building.IsDestroyed() ? 8.311461f : 12.467192f, AuPoint());
	}
}

void DaLegacyCity::RenderPreTerrain(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom)
{
	RenderCity(projection, ari, matrices, sceneAtom, true);
}

bool DaLegacyCity::GraphicsReady() const
{
	QMutexLocker lock(&m_Runtime->lock);
	QReadLocker stateLock(&m_CityLock);
	return m_Runtime->sourceRevision == m_CityRevision && m_Runtime->requestedRevision
		&& m_Runtime->builtRevision == m_Runtime->requestedRevision
		&& m_Runtime->builtRenderRevision == m_Runtime->requestedRevision && !m_Runtime->job
		&& m_Runtime->drawRevision == m_Runtime->revision && m_Runtime->uploads.isEmpty();
}

unsigned int DaLegacyCity::SunShadowFamilies() const
{
	return 1u << SSF_Structures;
}

unsigned int DaLegacyCity::SunShadowVariants(int family) const
{
	Q_UNUSED(family);
	return 1u << SSV_ModelAlpha;
}

void DaLegacyCity::RenderSunShadowDepth(AuAtomRenderInfo& ari, AuModelMatrixHash& matrices,
	const DaPerson* sceneAtom, AuSunShadowPass& pass)
{
	Q_UNUSED(sceneAtom);
	if(!ari.re || !g_Au.IsLegacyGeneration()) return;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto cityModel = matrices.constFind(Id());
	if(!world || cityModel == matrices.cend()) return;
	const AuMatrix4x4 worldModel = cityModel->Matrix() * Transform().Inverse();
	DaAtomList stationOccupants;
	world->ListNormalSubatoms(stationOccupants);
	QHash<quint64, AuMatrix4x4> turretModels;
	RenderTurretMatrices(stationOccupants, turretModels);

	QMutexLocker lock(&m_Runtime->lock);
	// Reuse uploaded geometry. Shadow passes must not start model jobs or
	// upload meshes while a depth shader is selected.
	QHash<quint32, AuMatrix4x4> buildingModels;
	for(const auto& building : m_Runtime->buildings)
	{
		AuMatrix4x4 placement;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), placement);
		buildingModels.insert(building.state.id, worldModel * placement);
	}
	const auto& shader = ari.re->GLSL().ModelDepthAlphaShader();
	for(const auto& draw : m_Runtime->drawBatches)
	{
		// Entrance masks hide terrain; they are not physical surfaces.
		// Sealed basements have no sunlight and cannot cast sun shadows.
		if(draw.depthOnly || !draw.castsShadow || (draw.sealedBasement && pass.m_Cascade < SUN_SHADOW_CASCADES)
			|| !draw.vao.VAO()) continue;
		const auto found = buildingModels.constFind(draw.development);
		if(found == buildingModels.cend()) continue;
		AuMatrix4x4 model = *found;
		const auto turret = turretModels.constFind((quint64(draw.development) << 32) | draw.turretId);
		if(draw.turretId && turret != turretModels.cend()) model = worldModel * *turret;
		AuPoint minimum, maximum;
		if(draw.vao.GetBounds(minimum, maximum))
		{
			const AuPoint center = model.Project((minimum + maximum) * .5);
			const double radius = minimum.Distance(maximum) * .5;
			if(!pass.Asked(center.x, center.y, center.z, radius)
				|| !pass.Reaches(center.x, center.y, center.z, radius)) continue;
		}
		shader.SetModelView(model);
		// Ordinary openings are cut out. Window effects replace transparent
		// atlas pixels with glass, independent of camera-proximity fading.
		shader.SetTexture(draw.texture, draw.windowEffect ? 0.f : .91f);
		draw.vao.SelectGL(); draw.vao.DrawGL(); draw.vao.DeselectGL();
		pass.Drew();
	}
}

void DaLegacyCity::RenderTurretMatrices(const DaAtomList& stationOccupants, QHash<quint64, AuMatrix4x4>& turretModels)
{
	QSet<quint64> playerTurrets;
	for(const DaAtom* atom : stationOccupants)
		if(const auto* gunner = dynamic_cast<const DaPerson*>(atom))
			if(gunner->IsTurretPose())
			{
				AuMatrix4x4 gun, muzzle; quint64 key = 0;
				if(TurretMatrices(*gunner, gun, muzzle, &key))
				{
					turretModels.insert(key, gun);
					playerTurrets.insert(key);
				}
			}
	QHash<quint64, AuPoint> turretAngles;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	{
		QMutexLocker lock(&m_Runtime->defenseLock);
		for(auto aim = m_Runtime->turretAims.cbegin(); aim != m_Runtime->turretAims.cend(); ++aim)
		{
			auto& animation = m_Runtime->turretAnimations[aim.key()];
			if(!animation.changed || animation.target.shot != aim->shot)
			{
				// A new shot must not wait for presentation interpolation.
				animation.start = AuPoint(aim->yaw, aim->pitch, 0);
				animation.target = *aim; animation.changed = now;
			}
			else if(animation.target.yaw != aim->yaw || animation.target.pitch != aim->pitch)
			{
				animation.start = animation.Sample(now);
				animation.target = *aim; animation.changed = now;
			}
			turretAngles.insert(aim.key(), animation.Sample(now));
		}
		for(auto animation = m_Runtime->turretAnimations.begin(); animation != m_Runtime->turretAnimations.end();)
			if(!m_Runtime->turretAims.contains(animation.key())) animation = m_Runtime->turretAnimations.erase(animation);
			else ++animation;
	}
	const auto developments = Snapshot().developments;
	for(auto angles = turretAngles.cbegin(); angles != turretAngles.cend(); ++angles)
	{
		const quint32 id = quint32(angles.key() >> 16);
		const auto development = std::find_if(developments.cbegin(), developments.cend(),
			[id](const AuLegacyCity::Development& value) { return value.id == id; });
		AuMatrix4x4 gun, muzzle; quint64 key = 0;
		if(development != developments.cend() && TurretMatrices(*development, quint16(angles.key()),
			float(angles->x), float(angles->y), gun, muzzle, &key) && !playerTurrets.contains(key)) turretModels.insert(key, gun);
	}
}

void DaLegacyCity::RenderCity(const AuMatrix4x4& projection, AuAtomRenderInfo& ari,
	AuModelMatrixHash& matrices, const DaPerson* sceneAtom, bool beforeTerrain)
{
	if(!ari.re || !g_Au.IsLegacyGeneration()) return;
	const auto* world = dynamic_cast<const DaWorldLL*>(Parent());
	const auto model = matrices.constFind(Id());
	if(!world || model == matrices.cend()) return;
	DaAtomList stationOccupants;
	world->ListNormalSubatoms(stationOccupants);
	QHash<quint64, AuMatrix4x4> turretModels;
	RenderTurretMatrices(stationOccupants, turretModels);
	UpdateSiteTerrain(ari);
	if(!ari.IsViewTopDown() && world->AtomType() == ATOM_WorldGlobe)
	{
		const AuMatrix4x4 worldModel = model->Matrix() * Transform().Inverse();
		// Outside the atmosphere the globe's surface texture supplies the city.
		// Detailed meshes at that distance shimmer against the planet surface.
		if(worldModel.UnProject(ari.re->EyeLocation()).Length() > world->AtmosphereRadius()) return;
	}
	QVector<AuLegacyCity::Flag> flags;
	bool powered;
	quint32 controllingEmpire;
	{
		QReadLocker stateLock(&m_CityLock);
		flags = m_City.flags;
		powered = m_City.capacitor > 0;
		controllingEmpire = m_City.controllingEmpire;
	}
	powered = powered || world->AtomType() == ATOM_WorldRingSection;
	// DaCity::EnclosureNeeded 0x28f190, also used by CreateDeviceObjects.
	const bool enclosureNeeded = AuLegacyCity::EnclosureNeeded(*world, Transform().Translation()) != 0;
	const bool terrainReady = ari.mm.LegacyTerrainReady(world->Id());
	const bool decorationsReady = ari.mm.LegacyDecorationsReady(world->Id());
	QMutexLocker lock(&m_Runtime->lock);
	m_Runtime->asyncBuildAllowed = terrainReady;
	m_Runtime->Ensure(*this);
	if(m_Runtime->minePostJob)
	{
		const auto pending = m_Runtime->minePostJob;
		if(pending->geometryRevision != m_Runtime->revision || pending->terrainRevision != m_Runtime->terrainRevision)
			pending->cancelled.store(true, std::memory_order_release);
		if(pending->finished.load(std::memory_order_acquire))
		{
			if(pending->succeeded && !pending->cancelled.load(std::memory_order_acquire))
			{
				m_Runtime->minePosts.swap(pending->result);
				m_Runtime->minePostRevision = pending->geometryRevision;
				m_Runtime->minePostTerrainRevision = pending->terrainRevision;
			}
			m_Runtime->minePostJob.reset();
		}
	}
	if(decorationsReady && (m_Runtime->minePostRevision != m_Runtime->revision
		|| m_Runtime->minePostTerrainRevision != m_Runtime->terrainRevision))
	{
		if(!m_Runtime->minePostJob)
		{
			QSharedPointer<Runtime::MinePostJob> pending(new Runtime::MinePostJob);
			pending->worldId = world->Id();
			pending->geometryRevision = m_Runtime->revision;
			pending->terrainRevision = m_Runtime->terrainRevision;
			for(const auto& building : m_Runtime->buildings)
				if(building.state.industryId == 50 && !building.state.demolished) pending->mines.append(building.state);
			if(pending->mines.isEmpty())
			{
				m_Runtime->minePosts.clear();
				m_Runtime->minePostRevision = pending->geometryRevision;
				m_Runtime->minePostTerrainRevision = pending->terrainRevision;
			}
			else
			{
				m_Runtime->minePostJob = pending;
				QThreadPool::globalInstance()->start(new Runtime::MinePostTask(pending), 0);
			}
		}
	}
	if(m_Runtime->minePostJob) ari.mm.DeferLegacySceneWork();
	m_Runtime->UploadDraw(ari, Id());
	auto& shader = ari.re->GLSL().ModelTexColorShader();
	shader.Select(projection, *ari.re);
	float ambientR, ambientG, ambientB, fogDensity, fogR, fogG, fogB;
	bool sunsBlocked;
	world->SceneRenderParameters(sceneAtom, ambientR, ambientG, ambientB, fogDensity,
		fogR, fogG, fogB, ari.IsViewTopDown(), sunsBlocked);
	shader.SetAmbientLight(ambientR, ambientG, ambientB);
	shader.SetFog(fogDensity, fogR, fogG, fogB);
	const AuMatrix4x4 worldModel = model->Matrix() * Transform().Inverse();
	const AuViewFrustum worldFrustum(projection * worldModel);
	struct BuildingView
	{
		const Runtime::Building* building = nullptr;
		AuMatrix4x4 placement, model;
		AuViewFrustum frustum, maskFrustum;
		bool inRange = true, insideVisible = false, dark = false, sealedBasementVisible = false;
		const Runtime::DistantDraw* distant = nullptr;
	};
	QHash<quint32, BuildingView> buildingViews;
	buildingViews.reserve(m_Runtime->buildings.size());
	const auto* catalogue = AuLegacyCityCatalogue::BuiltIn();
	const double viewRange = g_Au.BuildingViewRangeFt();
	const bool useDistant = !beforeTerrain && g_Au.LegacyBuildingLODTest();
	bool hasDistant = false;
	for(const auto& building : m_Runtime->buildings)
	{
		auto& view = buildingViews[building.state.id];
		view.building = &building;
		world->BuildingConstructionTransform(world->LocOfLL(building.state.location, building.state.altitudeMSL),
			building.state.facingRadians, nullptr, AuPoint(), view.placement);
		view.model = worldModel * view.placement;
		const double distanceSquared = view.model.Translation().Length2();
		const double exteriorRange = viewRange + building.viewRadius;
		// Roads have a separate terrain and fixture path in the original city renderer.
		view.inRange = building.state.industryId == 2 || distanceSquared <= exteriorRange * exteriorRange;
		if(!view.inRange)
		{
			const double distantRange = exteriorRange + 800 * FeetPerMeter();
			if(useDistant && distanceSquared <= distantRange * distantRange)
			{
				const auto it = m_Runtime->distantDraws.constFind(building.state.id);
				if(it != m_Runtime->distantDraws.cend() && (!ari.re->FrustumCulling()
					|| it->vao.IntersectsFrustum(AuViewFrustum(projection * view.model))))
				{
					view.distant = &it.value();
					hasDistant = true;
				}
			}
			continue;
		}
		// DistanceInsideVisible 0xeff00 and DaCity::RenderEnvironmentObject
		// select the near shader from camera distance, even outside the building.
		const double radius = catalogue ? qMax(0.0, TerrainLevelRadius(building.state.industryId,
			*catalogue, building.state.constructionProcessId)) : 0;
		const double interiorRange = radius + 50 * FeetPerMeter();
		view.insideVisible = distanceSquared < interiorRange * interiorRange;
		view.dark = ExteriorLightsOn(*world, building.state, view.placement);
		if(ari.re->FrustumCulling())
		{
			const AuMatrix4x4 clip = projection * view.model;
			view.frustum.Set(clip);
			view.maskFrustum.Set(clip, false);
		}
		if(beforeTerrain && view.insideVisible)
			view.sealedBasementVisible = view.model.UnProject(ari.re->EyeLocation()).z < 1.0;
	}
	if(beforeTerrain)
	{
		// Above grade, terrain occludes sealed basements everywhere except through
		// visible depth-only entrance masks.
		for(const auto& draw : m_Runtime->drawBatches)
		{
			if(!draw.depthOnly || !draw.vao.VAO()) continue;
			const auto found = buildingViews.find(draw.development);
			if(found == buildingViews.end() || !found->inRange || !found->insideVisible
				|| found->sealedBasementVisible) continue;
			if(!ari.re->FrustumCulling() || draw.vao.IntersectsFrustum(found->maskFrustum))
				found->sealedBasementVisible = true;
		}
	}
	shader.SetDirectTextureGlobe(worldModel.Translation(),
		world->AtomType() == ATOM_WorldGlobe || world->AtomType() == ATOM_WorldGasGiant);
	if(sunsBlocked)
		for(int sun = 0; sun < MAX_SUNS; ++sun)
		{
			const AuGLSun& light = ari.re->Sun(sun);
			shader.SetSun(sun, false, light.m_Attenuation, light.m_ColorR, light.m_ColorG,
				light.m_ColorB, light.m_LocX, light.m_LocY, light.m_LocZ, light.m_DiskRadius);
		}
	const bool cullingEnabled = ari.re->glIsEnabled(GL_CULL_FACE);
	GLint previousFrontFace = GL_CW;
	ari.re->glGetIntegerv(GL_FRONT_FACE, &previousFrontFace);
	// All uploaded building batches use the original clockwise convention.
	ari.re->glFrontFace(GL_CW);
	GLboolean colorMask[4];
	ari.re->glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
	const bool depthClampEnabled = ari.re->glIsEnabled(GL_DEPTH_CLAMP);
	const bool polygonOffsetEnabled = ari.re->glIsEnabled(GL_POLYGON_OFFSET_FILL);
	GLfloat polygonOffsetFactor = 0, polygonOffsetUnits = 0;
	ari.re->glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &polygonOffsetFactor);
	ari.re->glGetFloatv(GL_POLYGON_OFFSET_UNITS, &polygonOffsetUnits);
	bool fogDisabled = false;
	for(const auto& draw : m_Runtime->drawBatches)
	{
		if(draw.interior != beforeTerrain) continue;
		const auto found = buildingViews.constFind(draw.development);
		if(found == buildingViews.cend() || !found->inRange || !draw.vao.VAO()) continue;
		// Hide basement openings and their terrain masks together. The outward-facing
		// glass cap is still exterior and uses its opaque window effect at a distance.
		if(draw.interior && !found->insideVisible && !draw.exteriorGlass) continue;
		if(draw.sealedBasement && !found->sealedBasementVisible) continue;
		AuMatrix4x4 buildingModel = found->model;
		const auto turret = turretModels.constFind((quint64(draw.development) << 32) | draw.turretId);
		if(draw.turretId && turret != turretModels.cend()) buildingModel = worldModel * *turret;
		// Test each uploaded chunk. Depth-clamped entrance masks must retain
		// geometry crossing the camera's depth planes, so test their sides only.
		if(ari.re->FrustumCulling())
		{
			const AuViewFrustum frustum = draw.turretId ? AuViewFrustum(projection * buildingModel)
				: draw.depthOnly ? found->maskFrustum : found->frustum;
			if(!draw.vao.IntersectsFrustum(frustum)) continue;
		}
		shader.SetModelView(buildingModel); shader.SetTexture(draw.texture);
		shader.SetDirectBuildingWindow(draw.windowEffect, found->insideVisible, found->dark ? (powered ? 1 : 2) : 0);
		float red = ambientR, green = ambientG, blue = ambientB;
		if(draw.sealedBasement) BuildingInteriorAmbient(powered, red, green, blue);
		shader.SetAmbientLight(red, green, blue);
		const bool noFog = draw.sealedBasement;
		if(noFog != fogDisabled)
		{
			fogDisabled = noFog;
			if(fogDisabled) shader.SetFog(0, 0, 0, 0);
			else shader.SetFog(fogDensity, fogR, fogG, fogB);
		}
		for(int sun = 0; sun < MAX_SUNS; ++sun)
		{
			const AuGLSun& light = ari.re->Sun(sun);
			shader.SetSun(sun, light.m_Enabled && !sunsBlocked && !draw.sealedBasement, light.m_Attenuation,
				light.m_ColorR, light.m_ColorG, light.m_ColorB, light.m_LocX, light.m_LocY, light.m_LocZ, light.m_DiskRadius);
		}
		AuPoint ambientUp = buildingModel.ProjectVector(0, 0, 1);
		ambientUp.Unit();
		shader.SetAmbientLightUp(ambientUp.x, ambientUp.y, ambientUp.z);
		shader.SetColor(draw.tint.x(), draw.tint.y(), draw.tint.z(), draw.tint.w());
		if(draw.exteriorLens && found->dark)
		{
			const QColor color = ExteriorLightColor(draw.exteriorLens == 2, powered);
			shader.SetGlow(color.redF(), color.greenF(), color.blueF());
		}
		else shader.SetGlow(draw.selfIllumination, draw.selfIllumination, draw.selfIllumination);
		if(draw.twoSided && cullingEnabled) ari.re->glDisable(GL_CULL_FACE);
		if(draw.depthOnly)
		{
			ari.re->glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
			// Keep the terrain mask when the camera's near plane crosses it
			// before crossing the terrain immediately beneath the entrance.
			if(!depthClampEnabled) ari.re->glEnable(GL_DEPTH_CLAMP);
			ari.re->glEnable(GL_POLYGON_OFFSET_FILL);
			ari.re->glPolygonOffset(-1, -1);
		}
		draw.vao.SelectGL(); draw.vao.DrawGL(); draw.vao.DeselectGL();
		if(draw.depthOnly)
		{
			if(!depthClampEnabled) ari.re->glDisable(GL_DEPTH_CLAMP);
			ari.re->glPolygonOffset(polygonOffsetFactor, polygonOffsetUnits);
			if(!polygonOffsetEnabled) ari.re->glDisable(GL_POLYGON_OFFSET_FILL);
			ari.re->glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
		}
		if(draw.twoSided && cullingEnabled) ari.re->glEnable(GL_CULL_FACE);
	}
	if(hasDistant)
	{
		if(fogDisabled)
		{
			fogDisabled = false;
			shader.SetFog(fogDensity, fogR, fogG, fogB);
		}
		AuPoint distantSun(0, 0, 0);
		const AuPoint cityCenter = worldModel.Project(Transform().Translation());
		const AuPoint up = worldModel.ProjectVector(-world->GravityDir(Transform().Translation()));
		if(!sunsBlocked)
			for(int i = 0; i < MAX_SUNS; ++i)
			{
				const auto& sun = ari.re->Sun(i);
				if(!sun.m_Enabled) continue;
				AuPoint direction = AuPoint(sun.m_LocX, sun.m_LocY, sun.m_LocZ) - cityCenter;
				if(direction.Dot(up) <= 0) continue;
				direction.Unit();
				distantSun += direction * .65;
			}
		const float ambient = qBound(.04f, (ambientR + ambientG + ambientB) / 3.f, 1.f);
		const bool dark = IsDark(world->QuerySunlight(Transform().Translation()));
		const int cityWindowLighting = dark ? (powered ? 1 : 2) : 0;
		int windowLighting = -1;
		shader.SetDistantBuildingLight(distantSun, ambient);
		for(const auto& view : buildingViews)
		{
			if(!view.distant) continue;
			int lighting = cityWindowLighting;
			if(lighting == 2 && BuildingWindowEffect(view.building->state.industryId) != 1) lighting = 0;
			if(lighting != windowLighting)
			{
				shader.SetDistantBuildingWindows(lighting);
				windowLighting = lighting;
			}
			const auto& distant = *view.distant;
			shader.SetModelView(view.model);
			shader.SetColor(distant.color.x(), distant.color.y(), distant.color.z(), 1);
			distant.vao.SelectGL(); distant.vao.DrawGL(); distant.vao.DeselectGL();
		}
		shader.SetDistantBuildingLight(AuPoint(0, 0, 0), 0);
	}
	shader.InvalidateSuns();
	shader.Deselect();
	if(beforeTerrain)
	{
		ari.re->glFrontFace(GLenum(previousFrontFace));
		if(sceneAtom)
		{
			QSet<quint64> activeConsoles;
			for(const auto& view : buildingViews)
				for(const auto& item : view.building->stations)
				{
					const quint64 key = (quint64(view.building->state.id) << 16) | item.id;
					// Keep existing console resources when the camera moves out of range.
					activeConsoles.insert(key);
					if(!view.insideVisible) continue;
					const AuPoint location = view.placement.Project(item.station.OpM().Translation());
					if(ari.re->FrustumCulling() && !worldFrustum.IntersectsSphere(location, 8)) continue;
					bool occupied = false;
					for(const DaAtom* atom : stationOccupants)
					{
						const DaCreature* creature = dynamic_cast<const DaCreature*>(atom);
						if(creature && creature->IsLockedPose() && creature->StationId() == item.id
							&& creature->Location().Distance2(location) < 4) { occupied = true; break; }
					}
					if(occupied) continue; // The seated creature draws its own swivel console.
					QSharedPointer<DpStation> console = m_Runtime->consoles.value(key);
					if(!console)
					{
						console.reset(BuildingConsole(item.station.Type(), item.id));
						if(!console) continue;
						m_Runtime->consoles.insert(key, console);
					}
					console->CreateDeviceObjects(ari, *this, true);
					if(item.station.Type() == AuStation::Console_Command)
						static_cast<DpConsoleEmpty*>(console.data())->DpConsole::CreateDeviceObjects(ari, *this, true);
					AuMatrix4x4 consoleModel = view.model * item.station.OpM();
					consoleModel.Translate(0, 0, -AuStation::SeatHeight());
					console->RenderMini(projection, consoleModel, nullptr, ari);
				}
			for(auto it = m_Runtime->consoles.begin(); it != m_Runtime->consoles.end(); )
				if(!activeConsoles.contains(it.key()))
				{ (*it)->DeleteDeviceObjects(*ari.re); it = m_Runtime->consoles.erase(it); }
				else ++it;
		}
		return;
	}

	struct FlagInstance
	{
		AuLegacyCity::Flag flag;
		AuPoint base;
		bool inRange;
	};
	QVector<FlagInstance> flagInstances;
	for(const auto& flag : flags)
	{
		const auto building = std::find_if(m_Runtime->buildings.cbegin(), m_Runtime->buildings.cend(),
			[&flag](const Runtime::Building& b) { return b.state.location == flag.location; });
		if(building == m_Runtime->buildings.cend() || !building->state.constructed || building->state.demolished) continue;
		const auto view = buildingViews.constFind(building->state.id);
		if(view != buildingViews.cend()) flagInstances.append({flag, view->placement.Translation(), true});
	}
	// Blueprint flagpoles are cosmetic. Only town squares and military flags
	// are capture points in 2016 (DpDevelopment::HasFlagPole 0xf1d10).
	for(const auto& building : m_Runtime->buildings)
	{
		if(!building.state.constructed || building.state.demolished || building.mesh.cosmeticFlagPoles.isEmpty()) continue;
		const auto view = buildingViews.constFind(building.state.id);
		if(view == buildingViews.cend()) continue;
		AuLegacyCity::Flag flag;
		flag.empire = controllingEmpire;
		flag.location = building.state.location;
		flag.level = 30;
		for(const auto& pole : building.mesh.cosmeticFlagPoles)
			flagInstances.append({flag, view->placement.Project(Point(pole)), view->inRange});
	}
	for(int i = flagInstances.size(); i < m_Runtime->flagDraws.size(); ++i)
		if(m_Runtime->flagDraws[i].vao.VAO()) m_Runtime->flagDraws[i].vao.DeleteGL();
	m_Runtime->flagDraws.resize(flagInstances.size());
	const float seconds = AuTime::CurrentMinCycle() * 60.f;
	const auto* ring = dynamic_cast<const DaWorldRingSection*>(world);
	if(!m_Runtime->minePosts.isEmpty())
	{
		AuGLModelInstance* post = ari.LoadModelThreaded(QStringLiteral(":data/mFencePost.3ds"), false, 1);
		if(post && (post->HasGLModel() || post->GLModel(*ari.re)))
		{
			float shadowAngles[MAX_SUNS] = {};
			if(ring) for(int sun = 0; sun < MAX_SUNS; ++sun)
				shadowAngles[sun] = ring->ShadowPanelSunAngle(ari.re->Sun(sun).m_ShadowAngle);
			for(const auto& placement : m_Runtime->minePosts)
			{
				const AuMatrix4x4 postModel = worldModel * placement;
				const double depth = postModel.Translation().z;
				if(depth >= 0 || depth < -g_Au.TreeViewRangeFt()) continue;
				AuPoint ambientUp = postModel.ProjectVector(0, 0, 1); ambientUp.Unit();
				if(ring) post->RenderFogRingworld(projection, postModel, *ari.re, shadowAngles,
					ambientR, ambientG, ambientB, ambientUp, false, fogDensity, fogR, fogG, fogB);
				else post->RenderFogGlobe(projection, postModel, *ari.re, worldModel.Translation(),
					ambientR, ambientG, ambientB, ambientUp, false, fogDensity, fogR, fogG, fogB);
			}
		}
	}
	const auto renderFlags = [&]() {
		for(int i = 0; i < flagInstances.size(); ++i)
		{
			const auto& instance = flagInstances[i];
			if(!instance.inRange) continue;
			const auto& flag = instance.flag;
			auto& draw = m_Runtime->flagDraws[i];
			if(!draw.vao.VAO() || draw.empire != flag.empire)
			{
				if(draw.vao.VAO()) draw.vao.DeleteGL();
				draw.texture = 0;
				QImage image;
				const DgData& gd = g_Au.LockDataForRead();
				const bool empireKnown = gd.EmpireFlag(flag.empire, image);
				g_Au.UnlockData();
				if(!empireKnown) continue; // Retry when the empire record arrives.
				// Pirate and other flagless empires still need visible capture cloth.
				if(image.isNull()) image.load(":data/BogusEmpireFlag.png");
				if(image.isNull()) continue;
				draw.empire = flag.empire;
				draw.texture = ari.re->CreateTextureFromBitmap(Id().GetID(),
					QStringLiteral("Flag:%1").arg(flag.empire), image, GL_LINEAR, GL_LINEAR, false, 1);
				const float aspectRatio = float(image.height()) / image.width();
				CreateFlagVAO(draw.vao, *ari.re, aspectRatio);
				draw.radius = 2 + std::sqrt(64.0 + 64.0 * aspectRatio * aspectRatio);
			}
			if(!draw.texture) continue;
			// DaCity::CreateDeviceObjects 0x2813b0. Use the flag's own
			// weather and level; building heading does not turn the cloth.
			const AuPoint& base = instance.base;
			const AuPoint up = -world->GravityDir(base);
			const AuPoint location = base + up * 3.0 + (up * 27.0) * double(float(flag.level) / 30.f);
			// Cloth can rotate and bend beyond its undeformed vertex bounds.
			// Include the complete flag diagonal for unusually tall emblems.
			if(ari.re->FrustumCulling() && !worldFrustum.IntersectsSphere(location, draw.radius)) continue;
			float direction = 0, force = 1, period = 1;
			if(!enclosureNeeded)
			{
				const QPointF wind = world->WindAt(flag.location);
				direction = float(std::atan2(wind.y(), wind.x()) + double(1.5707964f));
				force = qMin(std::sqrt(float(wind.x() * wind.x() + wind.y() * wind.y())) / 100.f, 1.f);
				period = std::sin(seconds / (5.f - force * 4.75f) * 3.1415927f * 2.f);
			}
			AuMatrix4x4 flagModel = worldModel;
			flagModel.Translate(location);
			flagModel.Rotate(AuPoint::CalculateRotation(up));
			flagModel.RotateZ(direction);
			AuPoint ambientUp = flagModel.ProjectVector(-world->GravityDir(location));
			if(ring)
				RenderFlag(ari.re->GLSL().RingworldFlagShader(), flagModel, ambientUp, draw.texture, force, period, draw.vao);
			else
				RenderFlag(ari.re->GLSL().FlagShader(), flagModel, ambientUp, draw.texture, force, period, draw.vao);
		}
	};
	if(!flagInstances.isEmpty())
	{
		if(ring)
		{
			auto& flagShader = ari.re->GLSL().RingworldFlagShader();
			flagShader.Select(projection, *ari.re);
			flagShader.SetAmbientLight(ambientR, ambientG, ambientB);
			flagShader.SetFog(fogDensity, fogR, fogG, fogB);
			for(int sun = 0; sun < MAX_SUNS; ++sun)
			{
				const AuGLSun& light = ari.re->Sun(sun);
				flagShader.SetSun(sun, light.m_Enabled && !sunsBlocked, light.m_Attenuation,
					light.m_ColorR, light.m_ColorG, light.m_ColorB, light.m_LocX, light.m_LocY, light.m_LocZ,
					light.m_DiskRadius, ring->ShadowPanelSunAngle(light.m_ShadowAngle), light.m_ShadowCount,
					light.m_XVec.x, light.m_XVec.y, light.m_XVec.z, light.m_YVec.x, light.m_YVec.y, light.m_YVec.z);
			}
			renderFlags();
			flagShader.Deselect();
		}
		else
		{
			auto& flagShader = ari.re->GLSL().FlagShader();
			flagShader.Select(projection, *ari.re);
			flagShader.SetAmbientLight(ambientR, ambientG, ambientB);
			flagShader.SetFog(fogDensity, fogR, fogG, fogB);
			const AuPoint globe = worldModel.Translation();
			flagShader.SetGlobeLocation(globe.x, globe.y, globe.z);
			for(int sun = 0; sun < MAX_SUNS; ++sun)
			{
				const AuGLSun& light = ari.re->Sun(sun);
				flagShader.SetSun(sun, light.m_Enabled && !sunsBlocked, light.m_Attenuation,
					light.m_ColorR, light.m_ColorG, light.m_ColorB, light.m_LocX, light.m_LocY, light.m_LocZ, light.m_DiskRadius);
			}
			renderFlags();
			flagShader.Deselect();
		}
	}
	ari.re->glFrontFace(GLenum(previousFrontFace));
}

bool DaLegacyCity::RegisterPublicDesigns(QSqlDatabase& db, QString& error)
{
	if(!g_Au.IsLegacyGeneration()) return true;
	for(quint32 id=1; id<=74; ++id)
	{
		const auto design = AuLegacyBd::Catalog::BuiltIn().Find(id);
		QFile asset(QStringLiteral(":/legacy/cities/designs/B%1").arg(id));
		if(!design || !asset.open(QIODevice::ReadOnly))
		{ error = QStringLiteral("Missing packaged legacy building design %1.").arg(id); return false; }
		const auto bytes = asset.readAll();
		QSqlQuery write(db);
		write.prepare(QStringLiteral("INSERT INTO n_LegacyBdDesign(id,sourceId,contentHash,sourceData,name,industry,publicDefault) VALUES(?,?,?,?,?,?,true) ON CONFLICT(id) DO NOTHING"));
		write.addBindValue(id); write.addBindValue(design->header.designId); write.addBindValue(QString::fromLatin1(design->sourceHash.toHex()));
		write.addBindValue(bytes); write.addBindValue(design->header.name); write.addBindValue(design->header.industryId);
		if(!write.exec()) { error = write.lastError().text(); return false; }
		QSqlQuery read(db);
		read.prepare(QStringLiteral("SELECT sourceId,contentHash,sourceData,name,industry,publicDefault FROM n_LegacyBdDesign WHERE id=?"));
		read.addBindValue(id);
		if(!read.exec() || !read.next() || read.value(0).toUInt() != id
			|| read.value(1).toString().toLatin1() != design->sourceHash.toHex()
			|| QCryptographicHash::hash(read.value(2).toByteArray(), QCryptographicHash::Sha256) != design->sourceHash
			|| read.value(3).toString() != design->header.name || read.value(4).toUInt() != design->header.industryId
			|| !read.value(5).toBool())
		{ error = QStringLiteral("Stored legacy building design %1 conflicts with the packaged original.").arg(id); return false; }
	}
	return true;
}
