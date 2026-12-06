#include "davehicle.h"
#include "auatomrenderinfo.h"
#include "aueffect.h"
#include "auglobal.h"
#include "aulegacyscgeometry.h"
#include "aulegacyshipequipment.h"
#include "auquad.h"
#include "ausound.h"
#include "daperson.h"
#include "dicontrolinput.h"
#include <algorithm>

using namespace AuLegacyShip::Rendering;

namespace
{
struct NavalShipDoor
{
	enum Type { Hull, Interior };
	Type type;
	double x, y, floor;

	double Height() const { return type == Hull ? 7. : 8.; }
	Material ClosedMaterial() const { return type == Hull ? Material::HullDoor : Material::CrewDoor; }

	AuQuad Panel() const
	{
		const AuPoint bottom(x, y, floor), width(0, 5, 0), up(0, 0, Height());
		return AuQuad(bottom, bottom + up, bottom + width + up, bottom + width);
	}

	bool WithinReach(const AuPoint& location) const
	{
		const AuPoint closest(x, qBound(y, location.y, y + 5), qBound(floor, location.z, floor + Height()));
		return closest.Distance2(location) <= DoorInteractionDistance * DoorInteractionDistance;
	}
};

// Ship-local feet. Hull doors sit at the exterior jambs, the crew door midway through the partition.
const NavalShipDoor navalDoors[] = {
	{NavalShipDoor::Hull,    -34., 89.7969, 22.9049},
	{NavalShipDoor::Hull,     34., 89.7969, 22.9049},
	{NavalShipDoor::Interior, 3.9, 32.5125,  7.6994}
};
constexpr int navalDoorCount = sizeof(navalDoors) / sizeof(navalDoors[0]);
static_assert(navalDoorCount <= 8, "Naval door states occupy one byte");
constexpr int firstNavalDoorPanel = 6; // Generic vehicle control panels occupy 0 through 5.
}

bool DaVehicle::IsNavalDoorPanel(qint16 panelId) const
{
	return m_cid == CID_NavalShip && g_Au.IsLegacyGeneration()
		&& panelId >= firstNavalDoorPanel && panelId < firstNavalDoorPanel + navalDoorCount;
}

void DaVehicle::SampleControlPanelInput(qint16 panelId, const AuPoint&, DiControlInputArray& controls, bool continuous)
{
	if(!continuous && IsNavalDoorPanel(panelId))
		controls.append(DiControlInput(panelId, CI_OperateNavalDoor));
}

bool DaVehicle::EnumNavalDoorPanels(const AuPoint& location, const AuMatrix4x4& model, AuQuadArray& panels,
		QVector<qint16>& ids) const
{
	const int previous = ids.size();
	for(int i = 0; i < navalDoorCount; ++i)
	{
		if(!navalDoors[i].WithinReach(location)) continue;
		AuQuad panel = navalDoors[i].Panel();
		panel.Transform(model);
		panels.append(panel);
		ids.append(firstNavalDoorPanel + i);
	}
	return ids.size() != previous;
}

void DaVehicle::OperateNavalDoor(qint16 panelId, const DaPerson& person)
{
	if(!IsNavalDoorPanel(panelId) || person.Parent() != Parent() || !EmpireId() || person.EmpireId() != EmpireId()) return;
	const int index = panelId - firstNavalDoorPanel;
	const NavalShipDoor& door = navalDoors[index];
	if(!door.WithinReach(Transform().UnProject(person.Location()))) return;
	bool opening;
	{
		QWriteLocker lock(&m_VehicleLock);
		m_NavalOpenDoors ^= 1 << index;
		opening = (m_NavalOpenDoors & (1 << index)) != 0;
	}
	const SOUND_EFFECT sound = door.type == NavalShipDoor::Hull
		? (opening ? SOUND_DoorExtOpen : SOUND_DoorExtClose)
		: (opening ? SOUND_DoorIntOpen : SOUND_DoorIntClose);
	const AuQuad panel = door.Panel();
	AuEffect effect((panel.vll + panel.vur) * .5, AuPoint(), AuPoint(), sound);
	AddEffect(effect);
}

// All three doors are YZ planes. Stop the leading edge of the body at the first
// closed panel it sweeps across, preserving motion along the face of the door.
void DaVehicle::FilterNavalDoorMovement(const AuPoint& from, AuPoint& to, const AuPoint& bodyMin, const AuPoint& bodyMax) const
{
	const AuPoint delta = to - from;
	if(delta.x == 0) return;
	const quint8 open = NavalOpenDoors();
	double travel = 1.;
	for(int i = 0; i < navalDoorCount; ++i)
	{
		const NavalShipDoor& door = navalDoors[i];
		if((open & (1 << i)) || (door.x - from.x) * delta.x <= 0.) continue;
		const double stopX = door.x - (delta.x > 0 ? bodyMax.x : bodyMin.x);
		const double t = std::max(0., (stopX - from.x) / delta.x);
		if(t >= travel) continue;
		const AuPoint contact = from + delta * t;
		if(contact.y + bodyMax.y <= door.y || contact.y + bodyMin.y >= door.y + 5
			|| contact.z + bodyMax.z <= door.floor || contact.z + bodyMin.z >= door.floor + door.Height()) continue;
		travel = t;
	}
	if(travel < 1.) to.x = from.x + delta.x * travel;
}

void DaVehicle::CreateNavalDoorPanels(AuAtomRenderInfo& ari)
{
	for(const NavalShipDoor& door : navalDoors)
	{
		m_NavalDoorPanels.append(NavalDoorPanel());
		NavalDoorPanel& panel = m_NavalDoorPanels.last();
		for(int frame = int(DoorFrame::Closed); frame <= int(DoorFrame::Open); ++frame)
		{
			AuLegacyScGeometry::TextureBinding binding;
			binding.material = int(DoorMaterialFrame(door.ClosedMaterial(), DoorFrame(frame)));
			binding.cutout = true;
			panel.textures[frame] = ari.re->CreateTextureFromBitmap(STATIC_TEXTURE_ID,
				AuLegacyScGeometry::OriginalTextureKey(binding), AuLegacyScGeometry::OriginalTexture(binding),
				GL_LINEAR, GL_LINEAR, false, 1);
		}
		const AuQuad q = door.Panel();
		QList<AuTriTexNS> triangles;
		for(int side : {-1, 1})
		{
			const AuPoint n(side, 0, 0);
			const AuPointTexNS a(side > 0 ? q.vll : q.vlr, 0, 0, n, 0);
			const AuPointTexNS b(side > 0 ? q.vlr : q.vll, 1, 0, n, 0);
			const AuPointTexNS c(side > 0 ? q.vur : q.vul, 1, 1, n, 0);
			const AuPointTexNS d(side > 0 ? q.vul : q.vur, 0, 1, n, 0);
			triangles << AuTriTexNS(a, b, c) << AuTriTexNS(a, c, d);
		}
		panel.vao.CreateForModelTexFog(*ari.re, triangles, GL_STATIC_DRAW);
	}
}

void DaVehicle::RenderNavalDoorPanels(AuAtomRenderInfo& ari)
{
	auto& shader = ari.re->GLSL().ModelTexFogShader();
	const qint64 tick = AuElapsedTimer::Now().Period(qRound(1000 * DoorAnimationTickSeconds));
	const int steps = int(std::min<qint64>(int(DoorFrame::Open), tick - m_NavalDoorTick));
	const quint8 open = NavalOpenDoors();
	for(int i = 0; i < m_NavalDoorPanels.size(); ++i)
	{
		NavalDoorPanel& panel = m_NavalDoorPanels[i];
		DoorAnimation animation;
		animation.open = (open & (1 << i)) != 0;
		if(panel.frame < 0)
			animation.frame = animation.open ? DoorFrame::Open : DoorFrame::Closed;
		else
		{
			animation.frame = DoorFrame(panel.frame);
			// Show the first movement as soon as collision switches. Finish on the animation tick.
			const int frameSteps = animation.frame == DoorFrame::HalfOpen ? steps : std::max(1, steps);
			for(int step = 0; step < frameSteps; ++step) AdvanceDoorAnimation(animation);
		}
		panel.frame = int(animation.frame);
		if(!panel.vao.VAO()) continue;
		shader.SetTexture(panel.textures[panel.frame]);
		panel.vao.SelectGL();
		panel.vao.DrawGL();
		panel.vao.DeselectGL();
	}
	m_NavalDoorTick = tick;
}
