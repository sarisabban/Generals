#include "compat.h"
// termdevice.cpp: the game engine's device layer for the terminal. It takes the
// place of the 3D (W3D) device: the factories the engine asks for its display,
// terrain, input, radar, particles, windows and draw modules. Nothing here draws;
// the terminal screens (termui.cpp) read the game state directly.

#include "prerts.h"

#include "gameengine.h"
#include "gamelod.h"
#include "functionlexicon.h"
#include "modulefactory.h"
#include "thingfactory.h"
#include "radar.h"
#include "xfer.h"
#include "drawmodule.h"
#include "terraintypes.h"
#include "mapreaderwriterinfo.h"
#include "globaldata.h"
#include "perftimer.h"
#include "gameclient.h"
#include "display.h"
#include "displaystring.h"
#include "displaystringmanager.h"
#include "drawable.h"
#include "gamefont.h"
#include "gametext.h"
#include "gamewindow.h"
#include "gamewindowmanager.h"
#include "ingameui.h"
#include "keyboard.h"
#include "mouse.h"
#include "particlesys.h"
#include "rayeffect.h"
#include "snow.h"
#include "terrainvisual.h"
#include "videoplayer.h"
#include "view.h"
#include "shadow.h"
#include "maputil.h"
#include "ai.h"
#include "aipathfind.h"
#include "gamelogic.h"
#include "ghostobject.h"
#include "terrainlogic.h"
#include "networkinterface.h"
#include "webbrowser.h"
#include "milesaudiomanager.h"
#include "win32bigfilesystem.h"
#include "win32localfilesystem.h"
#include "worldheightmap.h"
#include "term.h"
#include "termui.h"

// ================================================================================================
// things the engine expects from the 3D device
// ================================================================================================
Int DX8Wrapper_PreserveFPU = 0;
ProjectedShadowManager *TheProjectedShadowManager = NULL;
void ReloadAllTextures(void) {}
void doSkyBoxSet(Bool) {}
void oversizeTheTerrain(Int) {}
Bool testMinimumRequirements(ChipsetType *videoChipType, CpuType *cpuType, Int *cpuFreq, Int *numRAM,
	Real *intBenchIndex, Real *floatBenchIndex, Real *memBenchIndex)
{
	if (videoChipType) *videoChipType = DC_UNKNOWN;
	if (cpuType) *cpuType = XX;
	if (cpuFreq) *cpuFreq = 3000;
	if (numRAM) *numRAM = 0x7FFFFFFF;	// (the engine only checks that there is enough)
	if (intBenchIndex) *intBenchIndex = 10.0f;
	if (floatBenchIndex) *floatBenchIndex = 10.0f;
	if (memBenchIndex) *memBenchIndex = 10.0f;
	return TRUE;
}
WindowMsgHandledType MOTDSystem(GameWindow *, UnsignedInt, WindowMsgData, WindowMsgData) { return MSG_IGNORED; }

// ================================================================================================
// terrain: the map's heights (the logic's terrain) without rendering
// ================================================================================================
#define PATHFIND_CLIFF_SLOPE_LIMIT_F	9.8f

class TermTerrainVisual : public TerrainVisual
{
public:
	TermTerrainVisual() : m_logicHeightMap(NULL), m_maxHeight(0) {}
	virtual ~TermTerrainVisual() { REF_PTR_RELEASE(m_logicHeightMap); }

	virtual void reset(void) { TerrainVisual::reset(); }

	virtual Bool load(AsciiString filename)
	{
		if (TerrainVisual::load(filename) == FALSE)
			return FALSE;
		CachedFileInputStream fileStrm;
		if (!fileStrm.open(filename))
			return FALSE;
		REF_PTR_RELEASE(m_logicHeightMap);
		m_logicHeightMap = NEW WorldHeightMap(&fileStrm);
		Int maxHt = 0;
		for (Int j = 0; j < m_logicHeightMap->getYExtent(); ++j)
			for (Int i = 0; i < m_logicHeightMap->getXExtent(); ++i)
				maxHt = max(maxHt, (Int)m_logicHeightMap->getHeight(i, j));
		m_maxHeight = maxHt * MAP_HEIGHT_SCALE;
		return TRUE;
	}

	virtual WorldHeightMap *getLogicHeightMap(void) { return m_logicHeightMap; }
	virtual WorldHeightMap *getClientHeightMap(void) { return m_logicHeightMap; }
	Real getMaxHeight() const { return m_maxHeight; }

	virtual void getTerrainColorAt(Real x, Real y, RGBColor *pColor)
	{
		pColor->red = pColor->green = pColor->blue = 0.5f;
	}
	virtual TerrainType *getTerrainTile(Real x, Real y)
	{
		if (!m_logicHeightMap) return NULL;
		return TheTerrainTypes->findTerrain(m_logicHeightMap->getTerrainNameAt(x, y));
	}

	virtual void enableWaterGrid(Bool) {}
	virtual void setWaterGridHeightClamps(const WaterHandle *, Real, Real) {}
	virtual void setWaterAttenuationFactors(const WaterHandle *, Real, Real, Real, Real) {}
	virtual void setWaterTransform(const WaterHandle *, Real, Real, Real, Real) {}
	virtual void setWaterTransform(const Matrix3D *) {}
	virtual void getWaterTransform(const WaterHandle *, Matrix3D *transform) { transform->Make_Identity(); }
	virtual void setWaterGridResolution(const WaterHandle *, Real, Real, Real) {}
	virtual void getWaterGridResolution(const WaterHandle *, Real *gx, Real *gy, Real *cs) { *gx = *gy = 0; *cs = 1; }
	virtual void changeWaterHeight(Real, Real, Real) {}
	virtual void addWaterVelocity(Real, Real, Real, Real) {}
	virtual Bool getWaterGridHeight(Real, Real, Real *) { return FALSE; }
	virtual void setTerrainTracksDetail(void) {}
	virtual void setShoreLineDetail(void) {}
	virtual void addFactionBib(Object *, Bool, Real) {}
	virtual void removeFactionBib(Object *) {}
	virtual void addFactionBibDrawable(Drawable *, Bool, Real) {}
	virtual void removeFactionBibDrawable(Drawable *) {}
	virtual void removeAllBibs(void) {}
	virtual void removeBibHighlighting(void) {}
	virtual void removeTreesAndPropsForConstruction(const Coord3D *, const GeometryInfo &, Real) {}
	virtual void addProp(const ThingTemplate *, const Coord3D *, Real) {}
	virtual void replaceSkyboxTextures(const AsciiString *[NumSkyboxTextures], const AsciiString *[NumSkyboxTextures]) {}

	virtual void setRawMapHeight(const ICoord2D *gridPos, Int height)
	{
		if (!m_logicHeightMap) return;
		Int x = gridPos->x + m_logicHeightMap->getBorderSizeInline();
		Int y = gridPos->y + m_logicHeightMap->getBorderSizeInline();
		if (m_logicHeightMap->getHeight(x, y) > height)
			m_logicHeightMap->setRawHeight(x, y, height);
	}
	virtual Int getRawMapHeight(const ICoord2D *gridPos)
	{
		if (!m_logicHeightMap) return 0;
		return m_logicHeightMap->getHeight(gridPos->x + m_logicHeightMap->getBorderSizeInline(),
			gridPos->y + m_logicHeightMap->getBorderSizeInline());
	}

protected:
	// save data: the height map (as the 3D version's version 2)
	virtual void crc(Xfer *xfer) { TerrainVisual::crc(xfer); }
	virtual void xfer(Xfer *xfer)
	{
		XferVersion currentVersion = 2;
		XferVersion version = currentVersion;
		xfer->xferVersion(&version, currentVersion);
		TerrainVisual::xfer(xfer);
		Bool gridEnabled = FALSE;
		xfer->xferBool(&gridEnabled);
		if (version >= 2 && m_logicHeightMap) {
			UnsignedByte *data = m_logicHeightMap->getDataPtr();
			Int len = m_logicHeightMap->getXExtent() * m_logicHeightMap->getYExtent();
			Int xferLen = len;
			xfer->xferInt(&xferLen);
			if (len > xferLen) len = xferLen;
			xfer->xferUser(data, len);
		}
	}
	virtual void loadPostProcess(void) { TerrainVisual::loadPostProcess(); }

	WorldHeightMap *m_logicHeightMap;
	Real m_maxHeight;
};

static WorldHeightMap *logicMap()
{
	return TheTerrainVisual ? TheTerrainVisual->getLogicHeightMap() : NULL;
}

// the heights, line of sight and cliffs, as the 3D terrain object computed them for the logic
static Real clipHeight(WorldHeightMap *map, Int x, Int y)
{
	Int xextent = map->getXExtent() - 1, yextent = map->getYExtent() - 1;
	if (x < 0) x = 0; else if (x > xextent) x = xextent;
	if (y < 0) y = 0; else if (y > yextent) y = yextent;
	return map->getDataPtr()[x + y * map->getXExtent()];
}

static Real heightMapHeight(Real x, Real y, Coord3D *normal)
{
	WorldHeightMap *logicHeightMap = logicMap();
	if (!logicHeightMap) {
		if (normal) { normal->x = 0.0f; normal->y = 0.0f; normal->z = 1.0f; }
		return 0;
	}
	float height;
	const Real MAP_XY_FACTOR_INV = 1.0f / MAP_XY_FACTOR;
	float xdiv = x * MAP_XY_FACTOR_INV;
	float ydiv = y * MAP_XY_FACTOR_INV;
	float ixf = FAST_REAL_FLOOR(xdiv);
	float iyf = FAST_REAL_FLOOR(ydiv);
	float fx = xdiv - ixf;
	float fy = ydiv - iyf;
	Int ix = fast_float2long_round(ixf) + logicHeightMap->getBorderSizeInline();
	Int iy = fast_float2long_round(iyf) + logicHeightMap->getBorderSizeInline();
	Int xExtent = logicHeightMap->getXExtent();
	if (ix > (xExtent - 3) || iy > (logicHeightMap->getYExtent() - 3) || iy < 1 || ix < 1) {
		if (normal) { normal->x = 0.0f; normal->y = 0.0f; normal->z = 1.0f; }
		return clipHeight(logicHeightMap, ix, iy) * MAP_HEIGHT_SCALE;
	}
	const UnsignedByte *data = logicHeightMap->getDataPtr();
	int idx = ix + iy * xExtent;
	float p0 = data[idx];
	float p2 = data[idx + xExtent + 1];
	if (fy > fx) {
		float p3 = data[idx + xExtent];
		height = (p3 + (1.0f - fy) * (p0 - p3) + fx * (p2 - p3)) * MAP_HEIGHT_SCALE;
	} else {
		float p1 = data[idx + 1];
		height = (p1 + fy * (p2 - p1) + (1.0f - fx) * (p0 - p1)) * MAP_HEIGHT_SCALE;
	}
	if (normal) {
		int idx4 = ix + (iy - 1) * xExtent;
		int idx0 = ix + iy * xExtent;
		int idx3 = ix + iy * xExtent + xExtent;
		int idx9 = ix + (iy + 2) * xExtent;
		UnsignedByte d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11;
		d0 = data[idx0]; d1 = data[idx0 + 1]; d2 = data[idx3 + 1]; d3 = data[idx3];
		d4 = data[idx4]; d5 = data[idx4 + 1]; d6 = data[idx0 + 2]; d7 = data[idx3 + 2];
		d8 = data[idx9 + 1]; d9 = data[idx9]; d10 = data[idx3 - 1]; d11 = data[idx0 - 1];
		(void)d10;
		Real deltaZ_X0 = d1 - d11;
		Real deltaZ_X1 = d6 - d0;
		Real deltaZ_X2 = d7 - d3;
		Real deltaZ_X3 = d6 - d0;
		Real deltaZ_Y0 = d3 - d4;
		Real deltaZ_Y1 = d2 - d5;
		Real deltaZ_Y2 = d8 - d1;
		Real deltaZ_Y3 = d9 - d0;
		(void)deltaZ_Y2;
		Real deltaZ_X_Left = deltaZ_X0 * (1.0f - fx) + fx * deltaZ_X3;
		Real deltaZ_X_Right = deltaZ_X1 * (1.0f - fx) + fx * deltaZ_X2;
		Real deltaZ_X = deltaZ_X_Left * (1.0 - fy) + fy * deltaZ_X_Right;
		Real deltaZ_Y_Left = deltaZ_Y0 * (1.0f - fx) + fx * deltaZ_Y3;
		Real deltaZ_Y_Right = deltaZ_Y1 * (1.0f - fx) + fx * deltaZ_Y2;
		Real deltaZ_Y = deltaZ_Y_Left * (1.0 - fy) + fy * deltaZ_Y_Right;
		Vector3 l2r, n2f, normalAtTexel;
		l2r.Set(2 * MAP_XY_FACTOR / MAP_HEIGHT_SCALE, 0, deltaZ_X);
		n2f.Set(0, 2 * MAP_XY_FACTOR / MAP_HEIGHT_SCALE, deltaZ_Y);
		Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
		normal->x = normalAtTexel.X;
		normal->y = normalAtTexel.Y;
		normal->z = normalAtTexel.Z;
	}
	return height;
}

class TermTerrainLogic : public TerrainLogic
{
public:
	TermTerrainLogic() : m_mapMinZ(0), m_mapMaxZ(1) { m_mapDX = m_mapDY = 0; }

	virtual void init(void) { TerrainLogic::init(); m_mapDX = m_mapDY = 0; m_mapMinZ = 0; m_mapMaxZ = 1; }
	virtual void reset(void)
	{
		TerrainLogic::reset();
		m_mapDX = m_mapDY = 0; m_mapMinZ = 0; m_mapMaxZ = 1;
		WorldHeightMap::freeListOfMapObjects();
	}

	virtual Bool loadMap(AsciiString filename, Bool query)
	{
		if (!TheMapCache)
			return FALSE;
		CachedFileInputStream fileStrm;
		if (!fileStrm.open(filename))
			return FALSE;
		WorldHeightMap *terrainHeightMap = NEW WorldHeightMap(&fileStrm, true);
		m_mapDX = terrainHeightMap->getXExtent();
		m_mapDY = terrainHeightMap->getYExtent();
		m_boundaries = terrainHeightMap->getAllBoundaries();
		m_activeBoundary = 0;
		Int minHt = terrainHeightMap->getMaxHeightValue(), maxHt = 0;
		for (Int j = 0; j < m_mapDY; j++)
			for (Int i = 0; i < m_mapDX; i++) {
				Short cur = terrainHeightMap->getHeight(i, j);
				if (cur < minHt) minHt = cur;
				if (maxHt < cur) maxHt = cur;
			}
		m_mapMinZ = minHt * MAP_HEIGHT_SCALE;
		m_mapMaxZ = maxHt * MAP_HEIGHT_SCALE;
		REF_PTR_RELEASE(terrainHeightMap);
		if (TerrainLogic::loadMap(filename, query) == false)
			return FALSE;
		if (TheWritableGlobalData->setTimeOfDay(TheGlobalData->m_timeOfDay))
			TheGameClient->setTimeOfDay(TheGlobalData->m_timeOfDay);
		return TRUE;
	}

	virtual void getExtent(Region3D *extent) const
	{
		extent->lo.x = 0.0f;
		extent->lo.y = 0.0f;
		if (m_boundaries.size() > 0) {
			extent->hi.x = m_boundaries[m_activeBoundary].x * MAP_XY_FACTOR;
			extent->hi.y = m_boundaries[m_activeBoundary].y * MAP_XY_FACTOR;
		} else {
			extent->hi.x = 0.0f;
			extent->hi.y = 0.0f;
		}
		extent->lo.z = m_mapMinZ;
		extent->hi.z = m_mapMaxZ;
	}
	virtual void getMaximumPathfindExtent(Region3D *extent) const
	{
		extent->lo.x = extent->lo.y = 0.0f;
		extent->hi.x = extent->hi.y = 0.0f;
		for (size_t i = 0; i < m_boundaries.size(); i++) {
			if (extent->hi.x < m_boundaries[i].x * MAP_XY_FACTOR) extent->hi.x = m_boundaries[i].x * MAP_XY_FACTOR;
			if (extent->hi.y < m_boundaries[i].y * MAP_XY_FACTOR) extent->hi.y = m_boundaries[i].y * MAP_XY_FACTOR;
		}
		extent->lo.z = m_mapMinZ;
		extent->hi.z = m_mapMaxZ;
	}
	virtual void getExtentIncludingBorder(Region3D *extent) const
	{
		WorldHeightMap *map = logicMap();
		Real border = map ? map->getBorderSizeInline() * MAP_XY_FACTOR : 0;
		extent->lo.x = -border;
		extent->lo.y = -border;
		extent->hi.x = (m_mapDX * MAP_XY_FACTOR) - border;
		extent->hi.y = (m_mapDY * MAP_XY_FACTOR) - border;
	}

	virtual Bool isClearLineOfSight(const Coord3D &pos, const Coord3D &posOther) const
	{
		WorldHeightMap *logicHeightMap = logicMap();
		if (!logicHeightMap) return false;
		const Real MAP_XY_FACTOR_INV = 1.0f / MAP_XY_FACTOR;
		Int borderSize = logicHeightMap->getBorderSizeInline();
		Int start_x = REAL_TO_INT_FLOOR(pos.x * MAP_XY_FACTOR_INV) + borderSize;
		Int start_y = REAL_TO_INT_FLOOR(pos.y * MAP_XY_FACTOR_INV) + borderSize;
		Int end_x = REAL_TO_INT_FLOOR(posOther.x * MAP_XY_FACTOR_INV) + borderSize;
		Int end_y = REAL_TO_INT_FLOOR(posOther.y * MAP_XY_FACTOR_INV) + borderSize;
		Int delta_x = abs(end_x - start_x);
		Int delta_y = abs(end_y - start_y);
		Int x = start_x, y = start_y;
		Int xinc1, xinc2, yinc1, yinc2;
		if (end_x >= start_x) { xinc1 = 1; xinc2 = 1; } else { xinc1 = -1; xinc2 = -1; }
		if (end_y >= start_y) { yinc1 = 1; yinc2 = 1; } else { yinc1 = -1; yinc2 = -1; }
		Int den, num, numadd, numpixels;
		if (delta_x >= delta_y) {
			xinc1 = 0; yinc2 = 0; den = delta_x; num = delta_x / 2; numadd = delta_y; numpixels = delta_x;
		} else {
			xinc2 = 0; yinc1 = 0; den = delta_y; num = delta_y / 2; numadd = delta_x; numpixels = delta_y;
		}
		Real nsInv = 1.0f / numpixels;
		Real z = pos.z;
		Real dz = posOther.z - z;
		Real zinc = dz * nsInv;
		Bool result = true;
		const UnsignedByte *data = logicHeightMap->getDataPtr();
		Int xExtent = logicHeightMap->getXExtent();
		Int yExtent = logicHeightMap->getYExtent();
		const Real maxHeight = static_cast<TermTerrainVisual *>(TheTerrainVisual)->getMaxHeight();
		for (Int curpixel = 0; curpixel < numpixels; curpixel++) {
			if (x < 0 || y < 0 || x >= xExtent - 1 || y >= yExtent - 1)
				break;
			Int idx = x + y * xExtent;
			float height = data[idx];
			height = __max(height, data[idx + 1]);
			height = __max(height, data[idx + xExtent]);
			height = __max(height, data[idx + xExtent + 1]);
			height *= MAP_HEIGHT_SCALE;
			const Real LOS_FUDGE = 0.5f;
			if (height > z + LOS_FUDGE) { result = false; break; }
			if (z >= maxHeight && zinc > 0.0f) break;
			z += zinc;
			num += numadd;
			if (num >= den) { num -= den; x += xinc1; y += yinc1; }
			x += xinc2;
			y += yinc2;
		}
		return result;
	}

	virtual Real getGroundHeight(Real x, Real y, Coord3D *normal = NULL) const
	{
		return heightMapHeight(x, y, normal);
	}

	virtual Real getLayerHeight(Real x, Real y, PathfindLayerEnum layer, Coord3D *normal = NULL, Bool clip = true) const
	{
		Real height = heightMapHeight(x, y, normal);
		if (layer != LAYER_GROUND) {
			Coord3D loc;
			loc.x = x; loc.y = y; loc.z = height;
			if (layer == LAYER_WALL) {
				if (!clip || TheAI->pathfinder()->isPointOnWall(&loc))
					return TheAI->pathfinder()->getWallHeight();
				return height;
			}
			Bridge *pBridge;
			if ((pBridge = findBridgeLayerAt(&loc, layer, clip)) != 0) {
				Real bridgeHeight = pBridge->getBridgeHeight(&loc, normal);
				if (bridgeHeight > height)
					return bridgeHeight;
			}
		}
		return height;
	}

	virtual Bool isCliffCell(Real x, Real y) const
	{
		WorldHeightMap *logicHeightMap = logicMap();
		if (!logicHeightMap) return false;
		Int iX = x / MAP_XY_FACTOR;
		Int iY = y / MAP_XY_FACTOR;
		iX += logicHeightMap->getBorderSizeInline();
		iY += logicHeightMap->getBorderSizeInline();
		if (iX < 0) iX = 0;
		if (iY < 0) iY = 0;
		if (iX >= (logicHeightMap->getXExtent() - 1)) iX = logicHeightMap->getXExtent() - 2;
		if (iY >= (logicHeightMap->getYExtent() - 1)) iY = logicHeightMap->getYExtent() - 2;
		return logicHeightMap->getCliffState(iX, iY);
	}

protected:
	// save data as the 3D version
	virtual void crc(Xfer *xfer) { TerrainLogic::crc(xfer); }
	virtual void xfer(Xfer *xfer)
	{
		XferVersion currentVersion = 1;
		XferVersion version = currentVersion;
		xfer->xferVersion(&version, currentVersion);
		TerrainLogic::xfer(xfer);
	}
	virtual void loadPostProcess(void) { TerrainLogic::loadPostProcess(); }

	Int m_mapDX, m_mapDY;
	Real m_mapMinZ, m_mapMaxZ;
};

class TermGameLogic : public GameLogic
{
protected:
	virtual TerrainLogic *createTerrainLogic(void) { return NEW TermTerrainLogic; }
	virtual GhostObjectManager *createGhostObjectManager(void) { return NEW GhostObjectManager; }
};

// ================================================================================================
// draw modules: the unit definitions name 3D draw modules ("Draw = W3DModelDraw ..."). They
// are accepted and ignored, so the same unit data works.
// ================================================================================================
class TermDrawModuleData : public ModuleData
{
public:
	// every field is accepted; blocks (ConditionState ... End) are read to their End
	static void parseAnyField(INI *ini, void *instance, void *store, const void *userData)
	{
		const char *field = (const char *)userData;
		if (field && (!stricmp(field, "ConditionState") || !stricmp(field, "DefaultConditionState") ||
				!stricmp(field, "TransitionState")))
			ini->initFromINI(instance, anyFieldTable());
	}
	static const FieldParse *anyFieldTable()
	{
		static const FieldParse table[] = { { NULL, parseAnyField, NULL, 0 } };
		return table;
	}
	static void buildFieldParse(MultiIniFieldParse &p)
	{
		ModuleData::buildFieldParse(p);
		p.add(anyFieldTable());
	}
};

class TermDraw : public DrawModule
{
	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE(TermDraw, "TermDraw")
	MAKE_STANDARD_MODULE_MACRO_WITH_MODULE_DATA(TermDraw, TermDrawModuleData)
public:
	TermDraw(Thing *thing, const ModuleData *moduleData) : DrawModule(thing, moduleData) {}
	virtual void doDrawModule(const Matrix3D *) {}
	virtual void setShadowsEnabled(Bool) {}
	virtual void releaseShadows(void) {}
	virtual void allocateShadows(void) {}
	virtual void setFullyObscuredByShroud(Bool) {}
	virtual void reactToTransformChange(const Matrix3D *, const Coord3D *, Real) {}
	virtual void reactToGeometryChange() {}
};
TermDraw::~TermDraw() {}
void TermDraw::crc(Xfer *xfer) { DrawModule::crc(xfer); }
void TermDraw::xfer(Xfer *xfer)
{
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion(&version, currentVersion);
	DrawModule::xfer(xfer);
}
void TermDraw::loadPostProcess(void) { DrawModule::loadPostProcess(); }

class TermModuleFactory : public ModuleFactory
{
public:
	virtual void init(void)
	{
		ModuleFactory::init();
		static const char *names[] = {
			"W3DDefaultDraw", "W3DDebrisDraw", "W3DModelDraw", "W3DLaserDraw", "W3DOverlordTankDraw",
			"W3DOverlordTruckDraw", "W3DOverlordAircraftDraw", "W3DProjectileStreamDraw", "W3DPoliceCarDraw",
			"W3DRopeDraw", "W3DScienceModelDraw", "W3DSupplyDraw", "W3DDependencyModelDraw", "W3DTankDraw",
			"W3DTruckDraw", "W3DTracerDraw", "W3DTankTruckDraw", "W3DTreeDraw", "W3DPropDraw",
		};
		for (const char *n : names)
			addModuleInternal(TermDraw::friend_newModuleInstance, TermDraw::friend_newModuleData,
				TermDraw::getModuleType(), AsciiString(n), TermDraw::getInterfaceMask());
	}
};

// ================================================================================================
// client: display, text, windows, view, input (all inert; the terminal screens draw)
// ================================================================================================
class TermDisplayString : public DisplayString
{
	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE(TermDisplayString, "TermDisplayString")
public:
	TermDisplayString() {}
	virtual void setWordWrap(Int) {}
	virtual void setWordWrapCentered(Bool) {}
	virtual void draw(Int, Int, Color, Color) {}
	virtual void draw(Int, Int, Color, Color, Int, Int) {}
	virtual void getSize(Int *width, Int *height)
	{
		if (width) *width = getWidth();
		if (height) *height = 1;
	}
	virtual Int getWidth(Int charPos = -1)
	{
		Int n = getTextLength();
		return (charPos < 0 || charPos > n) ? n : charPos;
	}
	virtual void setUseHotkey(Bool, Color) {}
};
TermDisplayString::~TermDisplayString() {}

class TermDisplayStringManager : public DisplayStringManager
{
public:
	TermDisplayStringManager()
	{
		for (Int i = 0; i < MAX_GROUPS; ++i) m_groupNumeralStrings[i] = NULL;
		m_formationLetterDisplayString = NULL;
	}
	virtual ~TermDisplayStringManager()
	{
		for (Int i = 0; i < MAX_GROUPS; ++i)
			if (m_groupNumeralStrings[i]) freeDisplayString(m_groupNumeralStrings[i]);
		if (m_formationLetterDisplayString) freeDisplayString(m_formationLetterDisplayString);
	}
	virtual void postProcessLoad(void)
	{
		for (Int i = 0; i < MAX_GROUPS; ++i) {
			m_groupNumeralStrings[i] = newDisplayString();
			AsciiString displayNumber;
			displayNumber.format("NUMBER:%d", i);
			m_groupNumeralStrings[i]->setText(TheGameText->fetch(displayNumber));
		}
		m_formationLetterDisplayString = newDisplayString();
		m_formationLetterDisplayString->setText(TheGameText->fetch("LABEL:FORMATION"));
	}
	virtual DisplayString *newDisplayString(void)
	{
		DisplayString *s = newInstance(TermDisplayString);
		link(s);
		return s;
	}
	virtual void freeDisplayString(DisplayString *string)
	{
		if (string == NULL) return;
		unLink(string);
		if (m_currentCheckpoint == string) m_currentCheckpoint = NULL;
		string->deleteInstance();
	}
	virtual DisplayString *getGroupNumeralString(Int numeral)
	{
		if (numeral < 0 || numeral > MAX_GROUPS - 1) numeral = 0;
		return m_groupNumeralStrings[numeral];
	}
	virtual DisplayString *getFormationLetterString(void) { return m_formationLetterDisplayString; }
protected:
	enum { MAX_GROUPS = 10 };
	DisplayString *m_groupNumeralStrings[MAX_GROUPS];
	DisplayString *m_formationLetterDisplayString;
};

class TermFontLibrary : public FontLibrary
{
protected:
	virtual Bool loadFontData(GameFont *font)
	{
		font->height = 1;
		font->fontData = NULL;
		return TRUE;
	}
};

class TermGameWindow : public GameWindow
{
	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE(TermGameWindow, "TermGameWindow")
public:
	TermGameWindow() {}
	virtual void winDrawBorder(void) {}
};
TermGameWindow::~TermGameWindow() {}

static void noDraw(GameWindow *, WinInstanceData *) {}

// the window layouts name the 3D device's draw functions: they all draw nothing here
static void noLayoutInit(WindowLayout *, void *) {}
static FunctionLexicon::TableEntry gameWinDrawTable[] =
{
	{ NAMEKEY_INVALID, "GameWinDefaultDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGameWinDefaultDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetPushButtonDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetPushButtonImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetCheckBoxDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetCheckBoxImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetRadioButtonDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetRadioButtonImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetTabControlDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetTabControlImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetListBoxDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetListBoxImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetComboBoxDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetComboBoxImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetHorizontalSliderDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetHorizontalSliderImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetVerticalSliderDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetVerticalSliderImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetProgressBarDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetProgressBarImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetStaticTextDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetStaticTextImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetTextEntryDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DGadgetTextEntryImageDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DLeftHUDDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCameoMovieDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DRightHUDDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DPowerDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMainMenuDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMainMenuFourDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMetalBarMenuDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCreditsMenuDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DClockDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMainMenuMapBorder", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMainMenuButtonDropShadowDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DMainMenuRandomTextDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DThinBorderDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DShellMenuSchemeDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarBackgroundDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarTopDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarGenExpDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarHelpPopupDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarGridDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DCommandBarForegroundDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DNoDraw", (void *)noDraw },
	{ NAMEKEY_INVALID, "W3DDrawMapPreview", (void *)noDraw },
	{ NAMEKEY_INVALID, NULL, NULL },
};
static FunctionLexicon::TableEntry layoutInitTable[] =
{
	{ NAMEKEY_INVALID, "W3DMainMenuInit", (void *)noLayoutInit },
	{ NAMEKEY_INVALID, NULL, NULL },
};
class TermFunctionLexicon : public FunctionLexicon
{
public:
	virtual void init(void)
	{
		FunctionLexicon::init();
		loadTable(gameWinDrawTable, TABLE_GAME_WIN_DEVICEDRAW);
		loadTable(layoutInitTable, TABLE_WIN_LAYOUT_DEVICEINIT);
	}
};

class TermGameWindowManager : public GameWindowManager
{
public:
	virtual GameWindow *allocateNewWindow(void) { return newInstance(TermGameWindow); }
	virtual GameWinDrawFunc getPushButtonImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getPushButtonDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getCheckBoxImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getCheckBoxDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getRadioButtonImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getRadioButtonDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getTabControlImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getTabControlDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getListBoxImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getListBoxDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getComboBoxImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getComboBoxDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getHorizontalSliderImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getHorizontalSliderDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getVerticalSliderImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getVerticalSliderDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getProgressBarImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getProgressBarDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getStaticTextImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getStaticTextDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getTextEntryImageDrawFunc(void) { return noDraw; }
	virtual GameWinDrawFunc getTextEntryDrawFunc(void) { return noDraw; }
};

class TermView : public View
{
public:
	TermView() { m_camera.zero(); }
	virtual Drawable *pickDrawable(const ICoord2D *, Bool, PickType) { return NULL; }
	virtual Int iterateDrawablesInRegion(IRegion2D *, Bool (*)(Drawable *, void *), void *) { return 0; }
	virtual void forceRedraw() {}
	virtual const Coord3D &get3DCameraPosition() const { return m_camera; }
	virtual WorldToScreenReturn worldToScreenTriReturn(const Coord3D *w, ICoord2D *s)
	{
		if (s) { s->x = (Int)w->x; s->y = (Int)w->y; }
		return WTS_INSIDE_FRUSTUM;
	}
	virtual void screenToWorld(const ICoord2D *s, Coord3D *w) { w->x = (Real)s->x; w->y = (Real)s->y; w->z = 0; }
	virtual void screenToTerrain(const ICoord2D *s, Coord3D *w) { screenToWorld(s, w); }
	virtual void screenToWorldAtZ(const ICoord2D *s, Coord3D *w, Real z) { screenToWorld(s, w); w->z = z; }
	virtual void drawView(void) {}
	virtual void updateView(void) {}
	virtual void setGuardBandBias(const Coord2D *) {}
private:
	Coord3D m_camera;
};

class TermInGameUI : public InGameUI
{
public:
	virtual void draw(void) {}
protected:
	virtual View *createView(void) { return NEW TermView; }
};

class TermDisplay : public Display
{
public:
	virtual void init(void)
	{
		Display::init();
		setWidth(800);
		setHeight(600);
	}
	virtual void doSmartAssetPurgeAndPreload(const char *) {}
#if defined(_DEBUG) || defined(_INTERNAL)
	virtual void dumpAssetUsage(const char *) {}
	virtual void dumpModelAssets(const char *) {}
#endif
	virtual VideoBuffer *createVideoBuffer(void) { return NULL; }
	virtual void setClipRegion(IRegion2D *) {}
	virtual Bool isClippingEnabled(void) { return FALSE; }
	virtual void enableClipping(Bool) {}
	virtual void draw(void) { TermUI::frame(); }
	virtual void setTimeOfDay(TimeOfDay) {}
	virtual void createLightPulse(const Coord3D *, const RGBColor *, Real, Real, UnsignedInt, UnsignedInt) {}
	virtual void drawLine(Int, Int, Int, Int, Real, UnsignedInt) {}
	virtual void drawLine(Int, Int, Int, Int, Real, UnsignedInt, UnsignedInt) {}
	virtual void drawOpenRect(Int, Int, Int, Int, Real, UnsignedInt) {}
	virtual void drawFillRect(Int, Int, Int, Int, UnsignedInt) {}
	virtual void drawRectClock(Int, Int, Int, Int, Int, UnsignedInt) {}
	virtual void drawRemainingRectClock(Int, Int, Int, Int, Int, UnsignedInt) {}
	virtual void drawImage(const Image *, Int, Int, Int, Int, Color, DrawImageMode) {}
	virtual void drawVideoBuffer(VideoBuffer *, Int, Int, Int, Int) {}
	virtual void playLogoMovie(AsciiString, Int, Int) {}
	virtual void playMovie(AsciiString) {}
	virtual void stopMovie(void) {}
	virtual Bool isMoviePlaying(void) { return FALSE; }
	virtual void setShroudLevel(Int, Int, CellShroudStatus) {}
	virtual void clearShroud() {}
	virtual void setBorderShroudLevel(UnsignedByte) {}
	virtual void preloadModelAssets(AsciiString) {}
	virtual void preloadTextureAssets(AsciiString) {}
	virtual void takeScreenShot(void) {}
	virtual void toggleMovieCapture(void) {}
	virtual void toggleLetterBox(void) {}
	virtual void enableLetterBox(Bool) {}
	virtual Real getAverageFPS(void) { return 30.0f; }
	virtual Int getLastFrameDrawCalls(void) { return 0; }
};

class TermKeyboard : public Keyboard
{
public:
	virtual void init(void) { Keyboard::init(); }
	virtual void reset(void) { Keyboard::reset(); }
	virtual void update(void) { Keyboard::update(); }
	virtual Bool getCapsState(void) { return FALSE; }
protected:
	virtual void getKey(KeyboardIO *key) { key->key = KEY_NONE; key->state = 0; key->status = KeyboardIO::STATUS_UNUSED; }
};

class TermMouse : public Mouse
{
public:
	virtual void initCursorResources(void) {}
	virtual void setCursor(MouseCursor) {}
	virtual void capture(void) {}
	virtual void releaseCapture(void) {}
protected:
	virtual UnsignedByte getMouseEvent(MouseIO *, Bool) { return MOUSE_NONE; }
};

class TermSnowManager : public SnowManager
{
public:
	virtual void update(void) {}
};

class TermGameClient : public GameClient
{
public:
	virtual Drawable *friend_createDrawable(const ThingTemplate *tmplate, DrawableStatus statusBits = DRAWABLE_STATUS_NONE)
	{
		if (tmplate == NULL) return NULL;
		return newInstance(Drawable)(tmplate, statusBits);
	}
	virtual void addScorch(const Coord3D *, Real, Scorches) {}
	virtual void createRayEffectByTemplate(const Coord3D *start, const Coord3D *end, const ThingTemplate *tmpl)
	{
		Drawable *draw = TheThingFactory->newDrawable(tmpl);
		if (draw) {
			Coord3D pos;
			pos.x = (end->x - start->x) * 0.5f + start->x;
			pos.y = (end->y - start->y) * 0.5f + start->y;
			pos.z = (end->z - start->z) * 0.5f + start->z;
			draw->setPosition(&pos);
			TheRayEffects->addRayEffect(draw, start, end);
		}
	}
	virtual void setTimeOfDay(TimeOfDay tod) { GameClient::setTimeOfDay(tod); }
	virtual void setTeamColor(Int, Int, Int) {}
	virtual void adjustLOD(Int) {}
	virtual void notifyTerrainObjectMoved(Object *) {}
protected:
	virtual Keyboard *createKeyboard(void) { return NEW TermKeyboard; }
	virtual Mouse *createMouse(void) { return NEW TermMouse; }
	virtual Display *createGameDisplay(void) { return NEW TermDisplay; }
	virtual InGameUI *createInGameUI(void) { return NEW TermInGameUI; }
	virtual GameWindowManager *createWindowManager(void) { return NEW TermGameWindowManager; }
	virtual FontLibrary *createFontLibrary(void) { return NEW TermFontLibrary; }
	virtual DisplayStringManager *createDisplayStringManager(void) { return NEW TermDisplayStringManager; }
	virtual VideoPlayerInterface *createVideoPlayer(void) { return NEW VideoPlayer; }
	virtual TerrainVisual *createTerrainVisual(void) { return NEW TermTerrainVisual; }
	virtual SnowManager *createSnowManager(void) { return NEW TermSnowManager; }
	virtual void setFrameRate(Real) {}
};

// ================================================================================================
// radar, particles, web browser
// ================================================================================================
class TermRadar : public Radar
{
public:
	virtual void draw(Int, Int, Int, Int) {}
	virtual void clearShroud() {}
	virtual void setShroudLevel(Int, Int, CellShroudStatus) {}
};

class TermParticleSystemManager : public ParticleSystemManager
{
public:
	virtual Int getOnScreenParticleCount(void) { return 0; }
	virtual void doParticles(RenderInfoClass &) {}
	virtual void queueParticleRender() {}
};

class TermWebBrowser : public WebBrowser
{
public:
	virtual Bool createBrowserWindow(char *, GameWindow *) { return FALSE; }
	virtual void closeBrowserWindow(GameWindow *) {}
};

// ================================================================================================
// the engine
// ================================================================================================
class TermGameEngine : public GameEngine
{
public:
	virtual void serviceWindowsOS(void) { TermUI::service(); }
	virtual void update(void)
	{
		GameEngine::update();
		serviceWindowsOS();
	}
protected:
	virtual GameLogic *createGameLogic(void) { return NEW TermGameLogic; }
	virtual GameClient *createGameClient(void) { return NEW TermGameClient; }
	virtual ModuleFactory *createModuleFactory(void) { return NEW TermModuleFactory; }
	virtual ThingFactory *createThingFactory(void) { return NEW ThingFactory; }
	virtual FunctionLexicon *createFunctionLexicon(void) { return NEW TermFunctionLexicon; }
	virtual LocalFileSystem *createLocalFileSystem(void) { return NEW Win32LocalFileSystem; }
	virtual ArchiveFileSystem *createArchiveFileSystem(void) { return NEW Win32BIGFileSystem; }
	virtual NetworkInterface *createNetwork(void) { return NetworkInterface::createNetwork(); }
	virtual Radar *createRadar(void) { return NEW TermRadar; }
	virtual WebBrowser *createWebBrowser(void) { return NEW TermWebBrowser; }
	virtual AudioManager *createAudioManager(void) { return NEW MilesAudioManager; }
	virtual ParticleSystemManager *createParticleSystemManager(void) { return NEW TermParticleSystemManager; }
};

GameEngine *CreateGameEngine(void)
{
	return NEW TermGameEngine;
}
