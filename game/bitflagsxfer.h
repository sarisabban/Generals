// PORT: definition of BitFlags<>::xfer(), split out of Common/BitFlagsIO.h.
// It uses the complete Xfer class, so it is included from the end of
// Common/Xfer.h (MSVC6 did not check template bodies until instantiation).
#pragma once
#ifndef __BITFLAGSXFER_H_
#define __BITFLAGSXFER_H_

#include "bitflags.h"
#include "bitflagsio.h"

//-------------------------------------------------------------------------------------------------
/** Xfer method
	* Version Info:
	* 1: Initial version */
//-------------------------------------------------------------------------------------------------
template <size_t NUMBITS>
void BitFlags<NUMBITS>::xfer(Xfer* xfer)
{
	// this deserves a version number
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );

	if( xfer->getXferMode() == XFER_SAVE )
	{
		// save how many entries are to follow
		Int c = count();
		xfer->xferInt( &c );

		// save each of the string data
		for( Int i = 0; i < size(); ++i )
		{
			const char* bitName = getBitNameIfSet(i);

			// ignore if this kindof is not set in our mask data
			if (bitName == NULL)
				continue;

			// this bit is set, write the string value
			AsciiString bitNameA = bitName;
			xfer->xferAsciiString( &bitNameA );

		}  // end for i

	}  // end if, save
	else if( xfer->getXferMode() == XFER_LOAD )
	{
  	// clear the kind of mask data
		clear();

		// read how many entries follow
		Int c;
		xfer->xferInt( &c );

		// read each of the string entries
		AsciiString string;
		for( Int i = 0; i < c; ++i )
		{

			// read ascii string
			xfer->xferAsciiString( &string );

			// set in our mask type data
			Bool valid = setBitByName( string.str() );
			if (!valid)
			{
				DEBUG_CRASH(("invalid bit name %s",string.str()));
				throw XFER_READ_ERROR;
			}

		}  // end for, i

	}  // end else if, load
	else if( xfer->getXferMode() == XFER_CRC )
	{

		// just call the xfer implementation on the data values
		xfer->xferUser( this, sizeof( this ) );

	}  // end else if, crc
	else
	{

		DEBUG_CRASH(( "BitFlagsXfer - Unknown xfer mode '%d'\n", xfer->getXferMode() ));
		throw XFER_MODE_UNKNOWN;

	}  // end else

}  // end xfer

#endif
