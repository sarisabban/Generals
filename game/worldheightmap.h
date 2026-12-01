/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/


// WorldHeightMap.h (terminal build)
// The map's terrain data without any rendering: heights, cliff and flip states,
// texture classes (for terrain types), boundaries, objects. Taken from the W3D
// version (John Ahlquist, April 2001) with the texture/tile code removed.

#pragma once

#ifndef WorldHeightMap_H
#define WorldHeightMap_H

#include "basetype.h"
#include "refcount.h"
#include "vector3.h"
#include "mapobject.h"
#include "stltypedefs.h"

typedef std::vector<ICoord2D> VecICoord2D;

#define K_MIN_HEIGHT  0
#define K_MAX_HEIGHT  255

#define NUM_SOURCE_TILES 1024
#define NUM_BLEND_TILES 16192
#define NUM_CLIFF_INFO 32384
#define FLAG_VAL 0x7ADA0000

#define INVERTED_MASK	0x1
#define FLIPPED_MASK	0x2

typedef struct {
	Int blendNdx;
	UnsignedByte horiz;
	UnsignedByte vert;
	UnsignedByte rightDiagonal;
	UnsignedByte leftDiagonal;
	UnsignedByte inverted;
	UnsignedByte longDiagonal;
	Int customBlendEdgeClass;
} TBlendTileInfo;

typedef struct {
	Int globalTextureClass; 
	Int firstTile;
	Int numTiles;
	Int width;
	Int isBlendEdgeTile;
	AsciiString name;
	ICoord2D positionInTexture;
} TXTextureClass;

#define NUM_TEXTURE_CLASSES 256

class ChunkInputStream;
class DataChunkInput;
struct DataChunkInfo;

class WorldHeightMap : public RefCountClass,
                       public WorldHeightMapInterfaceClass
{
protected:
	Int m_width;				///< Height map width.
	Int m_height;				///< Height map height (y size of array).
	Int m_borderSize;		///< Non-playable border area.
	VecICoord2D m_boundaries;	///< the in-game boundaries
	Int m_dataSize;			///< size of m_data.
	UnsignedByte *m_data;	///< array of z(height) values in the height map.
  UnsignedByte *m_seismicUpdateFlag;
  UnsignedInt   m_seismicUpdateWidth;
  Real         *m_seismicZVelocities;
  UnsignedByte *m_cellFlipState;	///< array of bits to indicate the flip state of each cell.
	Int m_flipStateWidth;			///< with of the array holding cellFlipState
	UnsignedByte *m_cellCliffState;	///< array of bits to indicate the cliff state of each cell.

	Short  *m_tileNdxes;  ///< matches m_Data, indexes into the source tiles.
	Short  *m_blendTileNdxes;
	Short  *m_cliffInfoNdxes;
	Short  *m_extraBlendTileNdxes;
	Int m_numBitmapTiles;
	Int m_numEdgeTiles;
	Int m_numBlendedTiles;
	TBlendTileInfo	m_blendedTiles[NUM_BLEND_TILES];
	Int m_numCliffInfo;

	int m_numTextureClasses;
	TXTextureClass m_textureClasses[NUM_TEXTURE_CLASSES];
	int m_numEdgeTextureClasses;
	TXTextureClass m_edgeTextureClasses[NUM_TEXTURE_CLASSES];

protected:
	Int getTextureClassFromNdx(Int tileNdx);
	void initCliffFlagsFromHeights(void);
	void setCellCliffFlagFromHeights(Int xIndex, Int yIndex);

protected:	 // file reader callbacks.
	static Bool ParseHeightMapDataChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	Bool ParseHeightMapData(DataChunkInput &file, DataChunkInfo *info, void *userData);
	static Bool ParseSizeOnlyInChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	Bool ParseSizeOnly(DataChunkInput &file, DataChunkInfo *info, void *userData);
	static Bool ParseBlendTileDataChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	Bool ParseBlendTileData(DataChunkInput &file, DataChunkInfo *info, void *userData);
	static Bool ParseWorldDictDataChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	static Bool ParseObjectsDataChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	static Bool ParseObjectDataChunk(DataChunkInput &file, DataChunkInfo *info, void *userData);
	Bool ParseObjectData(DataChunkInput &file, DataChunkInfo *info, void *userData, Bool readDict);

public: // constructors/destructors
	WorldHeightMap(ChunkInputStream *pFile, Bool bHMapOnly=false);	// read from file.
	~WorldHeightMap(void);			// destroy.

public:  // Boundary info
	const VecICoord2D& getAllBoundaries(void) const { return m_boundaries; }

public:  // height map info.
	static Int getMinHeightValue(void) {return K_MIN_HEIGHT;}
	static Int getMaxHeightValue(void) {return K_MAX_HEIGHT;}
	UnsignedByte *getDataPtr(void) {return m_data;}
	Int getXExtent(void) {return m_width;}	///<number of vertices in x
	Int getYExtent(void) {return m_height;}	///<number of vertices in y
	virtual Int getBorderSize(void) {return m_borderSize;}
  inline Int getBorderSizeInline(void) const { return m_borderSize; }
	inline UnsignedByte getHeight(Int xIndex, Int yIndex) 
	{ 
		Int ndx = (yIndex*m_width)+xIndex;
		if ((ndx>=0) && (ndx<m_dataSize) && m_data) 
			return(m_data[ndx]); 
		else 
			return(0);
	};
	static void freeListOfMapObjects(void);
	Int getTextureClass(Int xIndex, Int yIndex, Bool baseClass=false);

	Bool getFlipState(Int xIndex, Int yIndex) const;
	void setFlipState(Int xIndex, Int yIndex, Bool value);
	void clearFlipStates(void);
	Bool getCliffState(Int xIndex, Int yIndex) const;
	/// Name of the terrain (texture class) of a grid cell, by grid index (with border)
	AsciiString getTerrainNameAtIndex(Int xIndex, Int yIndex);
	AsciiString getTerrainNameAt(Real x, Real y);

  Bool getSeismicUpdateFlag(Int xIndex, Int yIndex) const;
  void setSeismicUpdateFlag(Int xIndex, Int yIndex, Bool value); 
  void clearSeismicUpdateFlags(void) ;
  virtual Real getSeismicZVelocity(Int xIndex, Int yIndex) const;
  virtual void setSeismicZVelocity(Int xIndex, Int yIndex, Real value); 
  void fillSeismicZVelocities( Real value );
  virtual Real getBilinearSampleSeismicZVelocity( Int x, Int y);

public:  // modify height value
	void setRawHeight(Int xIndex, Int yIndex, UnsignedByte height) { 
		Int ndx = (yIndex*m_width)+xIndex;
		if ((ndx>=0) && (ndx<m_dataSize) && m_data) m_data[ndx]=height;
	};

protected:
	void setCliffState(Int xIndex, Int yIndex, Bool state);
};

#endif
