/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
/* be_aas_load.h -- for the files that are in the core once for both bot libraries
 * (be_aas_lib.h): the world, the settings and the functions of the one that runs.
 * To be included after everything else. */

#ifndef BE_AAS_LOAD_H
#define BE_AAS_LOAD_H

#include "be_aas_lib.h"

#define aasworld				( *aasload_world )
#define aassettings				( *aasload_lib->settings )
#define AAS_AREASETTINGS(n)		( (aas_areasettings_t *)( (byte *)aasworld.areasettings + ( n ) * aasload_lib->areasettingssize ) )

#define AAS_Error				aasload_lib->Error
#define AAS_PointAreaNum		aasload_lib->PointAreaNum
#define AAS_AreaPresenceType	aasload_lib->AreaPresenceType
#define AAS_AreaReachability	aasload_lib->AreaReachability
#define AAS_PointInsideFace		aasload_lib->PointInsideFace
#define AAS_TraceAreas			aasload_lib->TraceAreas
#define AAS_TraceClientBBox		aasload_lib->TraceClientBBox
#define AAS_LinkEntityClientBBox	aasload_lib->LinkEntityClientBBox
#define AAS_UnlinkFromAreas		aasload_lib->UnlinkFromAreas
#define AAS_HorizontalVelocityForJump	aasload_lib->HorizontalVelocityForJump
#define AAS_LoadMovement		aasload_lib->LoadMovement
#define AAS_RocketJumpZVelocity	aasload_lib->RocketJumpZVelocity
#define AAS_BFGJumpZVelocity	aasload_lib->BFGJumpZVelocity
#define AAS_DropToFloor			aasload_lib->DropToFloor
#define AAS_BestReachableArea	aasload_lib->BestReachableArea
#define AAS_PermanentLine		aasload_lib->PermanentLine

#define AAS_AreaCrouch(n)		( !( AAS_AREASETTINGS( n )->presencetype & PRESENCE_NORMAL ) )
#define AAS_AreaSwim(n)			( AAS_AREASETTINGS( n )->areaflags & AREA_LIQUID )
#define AAS_AreaGrounded(n)		( AAS_AREASETTINGS( n )->areaflags & AREA_GROUNDED )
#define AAS_AreaLadder(n)		( AAS_AREASETTINGS( n )->areaflags & AREA_LADDER )
#define AAS_AreaJumpPad(n)		( AAS_AREASETTINGS( n )->contents & AREACONTENTS_JUMPPAD )
#define AAS_AreaTeleporter(n)	( AAS_AREASETTINGS( n )->contents & AREACONTENTS_TELEPORTER )
#define AAS_AreaClusterPortal(n)	( AAS_AREASETTINGS( n )->contents & AREACONTENTS_CLUSTERPORTAL )

#endif
