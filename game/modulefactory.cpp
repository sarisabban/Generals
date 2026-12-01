#include "compat.h"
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

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FILE: ModuleFactory.cpp ////////////////////////////////////////////////////////////////////////
// Author: Colin Day, September 2001
// Desc:	 TheModuleFactory is where we actually instance modules for objects
//				 and drawbles.  Those modules are things such as an UpdateModule
//			   or DamageModule or DrawModule etc.
//	
//				 TheModuleFactory will contain a list of ModuleTemplates, when we
//				 request a new module, we will look for that template in our
//				 list and create it
//
///////////////////////////////////////////////////////////////////////////////////////////////////

// INCLUDES ///////////////////////////////////////////////////////////////////////////////////////
#include "prerts.h"	// This must go first in EVERY cpp file int the GameEngine

#include "module.h"
#include "modulefactory.h"
#include "namekeygenerator.h"

// behavior includes
#include "autohealbehavior.h"
#include "grantstealthbehavior.h"
#include "neutronblastbehavior.h"
#include "behaviormodule.h"
#include "bridgebehavior.h"
#include "bridgescaffoldbehavior.h"
#include "bridgetowerbehavior.h"
#include "countermeasuresbehavior.h"
#include "dumbprojectilebehavior.h"
#include "instantdeathbehavior.h"
#include "slowdeathbehavior.h"
#include "helicopterslowdeathupdate.h"
#include "neutronmissileslowdeathupdate.h"
#include "cavecontain.h"
#include "opencontain.h"
#include "overchargebehavior.h"
#include "healcontain.h"
#include "garrisoncontain.h"
#include "internethackcontain.h"
#include "railedtransportcontain.h"
#include "riderchangecontain.h"
#include "transportcontain.h"
#include "mobnexuscontain.h"
#include "tunnelcontain.h"
#include "overlordcontain.h"
#include "helixcontain.h"
#include "parachutecontain.h"
#ifdef ALLOW_SURRENDER
#include "powtruckbehavior.h"
#include "prisonbehavior.h"
#include "propagandacenterbehavior.h"
#endif 
#include "propagandatowerbehavior.h"
#include "bunkerbusterbehavior.h"
#include "fireweaponwhendamagedbehavior.h"
#include "fireweaponwhendeadbehavior.h"
#include "generateminefieldbehavior.h"
#include "parkingplacebehavior.h"
#include "flightdeckbehavior.h"
#include "poisonedbehavior.h"
#include "rebuildholebehavior.h"
#include "supplywarehousecripplingbehavior.h"
#include "techbuildingbehavior.h"
#include "minefieldbehavior.h"
#include "battlebusslowdeathbehavior.h"
#include "jetslowdeathbehavior.h"

// die includes
#include "createcratedie.h"
#include "createobjectdie.h"
#include "crushdie.h"
#include "damdie.h"
#include "destroydie.h"
#include "ejectpilotdie.h"
#include "fxlistdie.h"
#include "rebuildholeexposedie.h"
#include "specialpowercompletiondie.h"
#include "upgradedie.h"
#include "keepobjectdie.h"

// logic update includes
#include "aiupdate.h"
#include "animationsteeringupdate.h"
#include "assistedtargetingupdate.h"
#include "baseregenerateupdate.h"
#include "bonefxupdate.h"
#include "chinookaiupdate.h"
#include "defaultproductionexitupdate.h"
#include "deletionupdate.h"
#include "smartbombtargethomingupdate.h"
#include "deliverpayloadaiupdate.h"
#include "dozeraiupdate.h"
#include "dynamicgeometryinfoupdate.h"
#include "dynamicshroudclearingrangeupdate.h"
#include "enemynearupdate.h"
#include "firespreadupdate.h"
#include "firestormdynamicgeometryinfoupdate.h"
#include "fireweaponupdate.h"
#include "flammableupdate.h"
#include "floatupdate.h"
#include "tensileformationupdate.h"
#include "hackinternetaiupdate.h"
#include "deploystyleaiupdate.h"
#include "assaulttransportaiupdate.h"
#include "heightdieupdate.h"
#include "hordeupdate.h"
#include "jetaiupdate.h"
#include "laserupdate.h"
#include "pointdefenselaserupdate.h"
#include "cleanuphazardupdate.h"
#include "autofindhealingupdate.h"
#include "commandbuttonhuntupdate.h"
#include "pilotfindvehicleupdate.h"
#include "demotrapupdate.h"
#include "particleuplinkcannonupdate.h"
#include "spectregunshipupdate.h"
#include "spectregunshipdeploymentupdate.h"
#include "baikonurlaunchpower.h"
#include "battleplanupdate.h"
#include "lifetimeupdate.h"
#include "radiusdecalupdate.h"
#include "autodepositupdate.h"
#include "missileaiupdate.h"
#include "neutronmissileupdate.h"
#include "oclupdate.h"
#include "physicsupdate.h"
#ifdef ALLOW_SURRENDER
#include "powtruckaiupdate.h"
#endif
#include "productionupdate.h"
#include "projectilestreamupdate.h"
#include "proneupdate.h"
#include "queueproductionexitupdate.h"
#include "radarupdate.h"
#include "repairdockupdate.h"
#ifdef ALLOW_SURRENDER
#include "prisondockupdate.h"
#endif
#include "railedtransportdockupdate.h"
#include "railedtransportaiupdate.h"
#include "railroadguideaiupdate.h"
#include "slavedupdate.h"
#include "mobmemberslavedupdate.h"
#include "specialabilityupdate.h"
#include "missilelauncherbuildingupdate.h"
#include "stealthdetectorupdate.h"
#include "stealthupdate.h"
#include "spawnpointproductionexitupdate.h"
#include "spawnbehavior.h"
#include "spyvisionupdate.h"
#include "stickybombupdate.h"
#include "fireoclafterweaponcooldownupdate.h"
#include "hijackerupdate.h"
#include "structurecollapseupdate.h"
#include "structuretoppleupdate.h"
#include "supplycenterdockupdate.h"
#include "supplycenterproductionexitupdate.h"
#include "supplytruckaiupdate.h"
#include "supplywarehousedockupdate.h"
#include "toppleupdate.h"
#include "transportaiupdate.h"
#include "wanderaiupdate.h"
#include "waveguideupdate.h"
#include "weaponbonusupdate.h"
#include "workeraiupdate.h"
#include "powerplantupdate.h"
#include "checkpointupdate.h"
#include "empupdate.h"

// upgrade includes
#include "activeshroudupgrade.h"
#include "armorupgrade.h"
#include "commandsetupgrade.h"
#include "grantscienceupgrade.h"
#include "passengersfireupgrade.h"
#include "locomotorsetupgrade.h"
#include "objectcreationupgrade.h"
#include "radarupgrade.h"
#include "powerplantupgrade.h"
#include "replaceobjectupgrade.h"
#include "modelconditionupgrade.h"
#include "statusbitsupgrade.h"
#include "subobjectsupgrade.h"
#include "stealthupgrade.h"
#include "unpausespecialpowerupgrade.h"
#include "weaponbonusupgrade.h"
#include "weaponsetupgrade.h"
#include "weaponbonusupgrade.h"
#include "costmodifierupgrade.h"
#include "experiencescalarupgrade.h"
#include "maxhealthupgrade.h"

// create includes
#include "lockweaponcreate.h"
#include "supplycentercreate.h"
#include "supplywarehousecreate.h"
#include "grantupgradecreate.h"
#include "preordercreate.h"
#include "specialpowercreate.h"
#include "veterancygaincreate.h"

// damage includes
#include "bonefxdamage.h"
#include "transitiondamagefx.h"

// collide includes
#include "fireweaponcollide.h"
#include "squishcollide.h"

#include "converttocarbombcratecollide.h"
#include "converttohijackedvehiclecratecollide.h"
#include "healcratecollide.h"
#include "moneycratecollide.h"
#include "sabotagecommandcentercratecollide.h"
#include "sabotagefakebuildingcratecollide.h"
#include "sabotageinternetcentercratecollide.h"
#include "sabotagemilitaryfactorycratecollide.h"
#include "sabotagepowerplantcratecollide.h"
#include "sabotagesuperweaponcratecollide.h"
#include "sabotagesupplycentercratecollide.h"
#include "sabotagesupplydropzonecratecollide.h"
#include "salvagecratecollide.h"
#include "shroudcratecollide.h"
#include "unitcratecollide.h"
#include "veterancycratecollide.h"

// body includes
#include "inactivebody.h"
#include "activebody.h"
#include "highlanderbody.h"
#include "immortalbody.h"
#include "structurebody.h"
#include "hivestructurebody.h"
#include "undeadbody.h"

// contain includes
// (none)

// special power modules
#include "cashhackspecialpower.h"
#include "defectorspecialpower.h"
#ifdef ALLOW_DEMORALIZE
#include "demoralizespecialpower.h"
#endif
#include "oclspecialpower.h"
#include "specialability.h"
#include "spyvisionspecialpower.h"
#include "cashbountypower.h"
#include "cleanupareapower.h"
#include "fireweaponpower.h"

// destroy includes
// (none)

// client update includes
#include "animatedparticlesysboneclientupdate.h"
#include "swayclientupdate.h"
#include "beaconclientupdate.h"

// PUBLIC DATA ////////////////////////////////////////////////////////////////////////////////////
ModuleFactory *TheModuleFactory = NULL;  ///< the module factory singleton

// PUBLIC FUNCTIONS ///////////////////////////////////////////////////////////////////////////////

#ifdef _INTERNAL
// for occasional debugging...
//#pragma optimize("", off)
//#pragma MESSAGE("************************************** WARNING, optimization disabled for debugging purposes")
#endif

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
ModuleFactory::ModuleFactory( void )
{
	m_moduleTemplateMap.clear();
	m_moduleDataList.clear();
	
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
ModuleFactory::~ModuleFactory( void )
{
	m_moduleTemplateMap.clear();

	for (ModuleDataList::iterator i = m_moduleDataList.begin(); i != m_moduleDataList.end(); ++i)
	{
		const ModuleData* data = *i;
		delete data;
	}
	m_moduleDataList.clear();

}

//-------------------------------------------------------------------------------------------------
/** Initialize the module factory.  Any class that needs to be attached
	* to objects or drawables as modules needs to add a template
	* for that class here */
//-------------------------------------------------------------------------------------------------
void ModuleFactory::init( void )
{

	// behavior modules
	addModule( AutoHealBehavior );
	addModule( GrantStealthBehavior );
	addModule( NeutronBlastBehavior );
	addModule( BridgeBehavior );
	addModule( BridgeScaffoldBehavior );
	addModule( BridgeTowerBehavior );
	addModule( CountermeasuresBehavior );
	addModule( DumbProjectileBehavior );
	addModule( PhysicsBehavior );
	addModule( InstantDeathBehavior );
	addModule( SlowDeathBehavior );
	addModule( HelicopterSlowDeathBehavior );
	addModule( NeutronMissileSlowDeathBehavior );
	addModule( CaveContain );
	addModule( OpenContain );
	addModule( OverchargeBehavior );
	addModule( HealContain );
	addModule( GarrisonContain );
	addModule( InternetHackContain );
	addModule( TransportContain );
	addModule( RiderChangeContain );
	addModule( RailedTransportContain );
	addModule( MobNexusContain );
	addModule( TunnelContain );
	addModule( OverlordContain );
	addModule( HelixContain );
	addModule( ParachuteContain );
#ifdef ALLOW_SURRENDER
	addModule( POWTruckBehavior );
	addModule( PrisonBehavior );
	addModule( PropagandaCenterBehavior );
#endif
	addModule( PropagandaTowerBehavior );
	addModule( BunkerBusterBehavior );
	addModule( FireWeaponWhenDamagedBehavior );
	addModule( FireWeaponWhenDeadBehavior );
	addModule( GenerateMinefieldBehavior );
	addModule( ParkingPlaceBehavior );
	addModule( FlightDeckBehavior );
	addModule( PoisonedBehavior );
	addModule( RebuildHoleBehavior );
	addModule( SupplyWarehouseCripplingBehavior );
	addModule( TechBuildingBehavior );
	addModule( MinefieldBehavior );
	addModule( BattleBusSlowDeathBehavior );
	addModule( JetSlowDeathBehavior );
	addModule( RailroadBehavior );
	addModule( SpawnBehavior );

	// die modules
	addModule( DestroyDie );
	addModule( FXListDie );
	addModule( CrushDie );
	addModule( DamDie );
	addModule( CreateCrateDie );
	addModule( CreateObjectDie );
	addModule( EjectPilotDie );
	addModule( SpecialPowerCompletionDie );
	addModule( RebuildHoleExposeDie );
	addModule( UpgradeDie );
	addModule( KeepObjectDie );

	// update modules
	addModule( AssistedTargetingUpdate );
	addModule( AutoFindHealingUpdate );
	addModule( BaseRegenerateUpdate );
	addModule( StealthDetectorUpdate );
	addModule( StealthUpdate );
	addModule( DeletionUpdate );
	addModule( SmartBombTargetHomingUpdate );
	addModule( DynamicShroudClearingRangeUpdate );
	addModule( DeployStyleAIUpdate );
	addModule( AssaultTransportAIUpdate );
	addModule( HordeUpdate );
	addModule( ToppleUpdate );
	addModule( EnemyNearUpdate );
	addModule( LifetimeUpdate );
	addModule( RadiusDecalUpdate );
	addModule( EMPUpdate );
  addModule( LeafletDropBehavior );
	addModule( AutoDepositUpdate );
	addModule( WeaponBonusUpdate );
	addModule( MissileAIUpdate );
	addModule( NeutronMissileUpdate );
	addModule( FireSpreadUpdate );
	addModule( FireWeaponUpdate );
	addModule( FlammableUpdate );
	addModule( FloatUpdate );
	addModule( TensileFormationUpdate );
	addModule( HeightDieUpdate );
	addModule( ChinookAIUpdate );
	addModule( JetAIUpdate );
	addModule( AIUpdateInterface );
	addModule( SupplyTruckAIUpdate );
	addModule( DeliverPayloadAIUpdate );
	addModule( HackInternetAIUpdate );
	addModule( DynamicGeometryInfoUpdate );
	addModule( FirestormDynamicGeometryInfoUpdate );
	addModule( LaserUpdate );
	addModule( PointDefenseLaserUpdate );
	addModule( CleanupHazardUpdate );
	addModule( CommandButtonHuntUpdate );
	addModule( PilotFindVehicleUpdate );
	addModule( DemoTrapUpdate );
	addModule( ParticleUplinkCannonUpdate );
	addModule( SpectreGunshipUpdate );
	addModule( SpectreGunshipDeploymentUpdate );
	addModule( BaikonurLaunchPower );
	addModule( BattlePlanUpdate );
	addModule( ProjectileStreamUpdate );
	addModule( QueueProductionExitUpdate );
	addModule( RepairDockUpdate );
#ifdef ALLOW_SURRENDER
	addModule( PrisonDockUpdate );
#endif
	addModule( RailedTransportDockUpdate );
	addModule( DefaultProductionExitUpdate );
	addModule( SpawnPointProductionExitUpdate );
	addModule( SpyVisionUpdate );
	addModule( SlavedUpdate );
	addModule( MobMemberSlavedUpdate );
	addModule( OCLUpdate );
	addModule( SpecialAbilityUpdate );
	addModule( MissileLauncherBuildingUpdate );
	addModule( SupplyCenterProductionExitUpdate );
	addModule( SupplyCenterDockUpdate );
	addModule( SupplyWarehouseDockUpdate );
	addModule( DozerAIUpdate );
#ifdef ALLOW_SURRENDER
	addModule( POWTruckAIUpdate );
#endif
	addModule( RailedTransportAIUpdate );
	addModule( ProductionUpdate );
	addModule( ProneUpdate );
	addModule( StickyBombUpdate );
	addModule( FireOCLAfterWeaponCooldownUpdate );
	addModule( HijackerUpdate );
	addModule( StructureToppleUpdate );
	addModule( StructureCollapseUpdate );
	addModule( BoneFXUpdate );
	addModule( RadarUpdate );
	addModule( AnimationSteeringUpdate );
	addModule( TransportAIUpdate );
	addModule( WanderAIUpdate );
	addModule( WaveGuideUpdate );
	addModule( WorkerAIUpdate );
	addModule( PowerPlantUpdate );
	addModule( CheckpointUpdate );

	// upgrade modules
	addModule( CostModifierUpgrade );
	addModule( ActiveShroudUpgrade );
	addModule( ArmorUpgrade );
	addModule( CommandSetUpgrade );
	addModule( GrantScienceUpgrade );
	addModule( PassengersFireUpgrade );
	addModule( StatusBitsUpgrade );
	addModule( SubObjectsUpgrade );
	addModule( StealthUpgrade );
	addModule( RadarUpgrade );
	addModule( PowerPlantUpgrade );
	addModule( LocomotorSetUpgrade );
	addModule( ObjectCreationUpgrade );
	addModule( ReplaceObjectUpgrade );
	addModule( ModelConditionUpgrade );
	addModule( UnpauseSpecialPowerUpgrade );
	addModule( WeaponBonusUpgrade );
	addModule( WeaponSetUpgrade );
	addModule( WeaponBonusUpgrade );
	addModule( ExperienceScalarUpgrade );
	addModule( MaxHealthUpgrade );

	// create modules
	addModule( LockWeaponCreate );
	addModule( PreorderCreate );
	addModule( SupplyCenterCreate );
	addModule( SupplyWarehouseCreate );
	addModule( SpecialPowerCreate );
	addModule( GrantUpgradeCreate );
	addModule( VeterancyGainCreate );

	// damage modules
	addModule( BoneFXDamage );
	addModule( TransitionDamageFX );

	// collide modules
	addModule( FireWeaponCollide );
	addModule( SquishCollide );

	addModule( HealCrateCollide );
	addModule( MoneyCrateCollide );
	addModule( ShroudCrateCollide );
	addModule( UnitCrateCollide );
	addModule( VeterancyCrateCollide );
	addModule( ConvertToCarBombCrateCollide );
	addModule( ConvertToHijackedVehicleCrateCollide );
	addModule( SabotageCommandCenterCrateCollide );
	addModule( SabotageFakeBuildingCrateCollide );
	addModule( SabotageInternetCenterCrateCollide );
	addModule( SabotageMilitaryFactoryCrateCollide );
	addModule( SabotagePowerPlantCrateCollide );
	addModule( SabotageSuperweaponCrateCollide );
	addModule( SabotageSupplyCenterCrateCollide );
	addModule( SabotageSupplyDropzoneCrateCollide );
	addModule( SalvageCrateCollide );

	// body modules
	addModule( InactiveBody );
	addModule( ActiveBody );
	addModule( HighlanderBody );
	addModule( ImmortalBody );
	addModule( StructureBody );
	addModule( HiveStructureBody );
	addModule( UndeadBody );

	// contain modules
	// (none)

	// special power modules
	addModule( CashHackSpecialPower );
	addModule( DefectorSpecialPower );
#ifdef ALLOW_DEMORALIZE
	addModule( DemoralizeSpecialPower );
#endif
	addModule( OCLSpecialPower );
	addModule( FireWeaponPower );
	addModule( SpecialAbility );
	addModule( SpyVisionSpecialPower );
	addModule( CashBountyPower );
	addModule( CleanupAreaPower );

	// destroy modules
	// (none)

	// client update modules
	addModule( AnimatedParticleSysBoneClientUpdate );
	addModule( SwayClientUpdate );
	addModule( BeaconClientUpdate );

}  // end init

//-------------------------------------------------------------------------------------------------
Int ModuleFactory::findModuleInterfaceMask(const AsciiString& name, ModuleType type)
{
	if (name.isEmpty())
		return 0;

	const ModuleTemplate* moduleTemplate = findModuleTemplate(name, type);
	if (moduleTemplate)
	{
		return moduleTemplate->m_whichInterfaces;
	}

	return 0;
}

//-------------------------------------------------------------------------------------------------
ModuleData* ModuleFactory::newModuleDataFromINI(INI* ini, const AsciiString& name, ModuleType type,
																								const AsciiString& moduleTag)
{
	if (name.isEmpty())
		return NULL;

	const ModuleTemplate* moduleTemplate = findModuleTemplate(name, type);
	if (moduleTemplate)
	{
		ModuleData* md = (*moduleTemplate->m_createDataProc)(ini);
		md->setModuleTagNameKey( NAMEKEY( moduleTag ) );
		m_moduleDataList.push_back(md);
		return md;
	}

	return NULL;
}

// PRIVATE FUNCTIONS //////////////////////////////////////////////////////////////////////////////

//-------------------------------------------------------------------------------------------------
/*static*/ NameKeyType ModuleFactory::makeDecoratedNameKey(const AsciiString& name, ModuleType type)
{
	char tmp[256];
	tmp[0] = '0' + (int)type;
	strcpy(&tmp[1], name.str());
	return TheNameKeyGenerator->nameToKey(tmp);
}

//-------------------------------------------------------------------------------------------------
const ModuleFactory::ModuleTemplate* ModuleFactory::findModuleTemplate(const AsciiString& name, ModuleType type)
{
	NameKeyType namekey = makeDecoratedNameKey(name, type);

  ModuleTemplateMap::const_iterator it = m_moduleTemplateMap.find(namekey);
  if (it == m_moduleTemplateMap.end()) 
	{
		DEBUG_CRASH(( "Module name '%s' not found\n", name.str() ));
		return NULL;
	}
	else
	{
		return &(*it).second;
	}
}

//-------------------------------------------------------------------------------------------------
/** Allocate a new acton class istance given the name */
//-------------------------------------------------------------------------------------------------
Module *ModuleFactory::newModule( Thing *thing, const AsciiString& name, const ModuleData* moduleData, ModuleType type )
{
	// sanity
	if( name.isEmpty() )
	{
		DEBUG_CRASH(("attempting to create module with empty name\n"));
		return NULL;
	}
	const ModuleTemplate* mt = findModuleTemplate(name, type);
	if (mt)
	{
		Module* mod = (*mt->m_createProc)( thing, moduleData );

#ifdef _DEBUG
		if (type == MODULETYPE_BEHAVIOR)
		{
			BehaviorModule* bm = (BehaviorModule*)mod;

			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_BODY)) != 0) == (bm->getBody() != NULL), 
				("getInterfaceMask bad for MODULE_BODY (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_COLLIDE)) != 0) == (bm->getCollide() != NULL), 
				("getInterfaceMask bad for MODULE_COLLIDE (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_CONTAIN)) != 0) == (bm->getContain() != NULL), 
				("getInterfaceMask bad for MODULE_CONTAIN (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_CREATE)) != 0) == (bm->getCreate() != NULL), 
				("getInterfaceMask bad for MODULE_CREATE (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_DAMAGE)) != 0) == (bm->getDamage() != NULL), 
				("getInterfaceMask bad for MODULE_DAMAGE (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_DESTROY)) != 0) == (bm->getDestroy() != NULL), 
				("getInterfaceMask bad for MODULE_DESTROY (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_DIE)) != 0) == (bm->getDie() != NULL), 
				("getInterfaceMask bad for MODULE_DIE (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_SPECIAL_POWER)) != 0) == (bm->getSpecialPower() != NULL), 
				("getInterfaceMask bad for MODULE_SPECIAL_POWER (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_UPDATE)) != 0) == (bm->getUpdate() != NULL), 
				("getInterfaceMask bad for MODULE_UPDATE (%s)\n",name.str()));
			DEBUG_ASSERTCRASH(
				((mt->m_whichInterfaces & (MODULEINTERFACE_UPGRADE)) != 0) == (bm->getUpgrade() != NULL), 
				("getInterfaceMask bad for MODULE_UPGRADE (%s)\n",name.str()));
		}
#endif

		return mod;
	}

	return NULL;

}  // end newModule

//-------------------------------------------------------------------------------------------------
/** Add a module template to our list of templates */
//-------------------------------------------------------------------------------------------------
void ModuleFactory::addModuleInternal( NewModuleProc proc, NewModuleDataProc dataproc, ModuleType type, const AsciiString& name, Int whichIntf )
{
	NameKeyType namekey = makeDecoratedNameKey(name, type);
	ModuleTemplate& mtm = m_moduleTemplateMap[namekey];	// this creates it if it does not exist already
	mtm.m_createProc = proc;
	mtm.m_createDataProc = dataproc;
	mtm.m_whichInterfaces = whichIntf;
}

//-------------------------------------------------------------------------------------------------
void ModuleFactory::crc( Xfer *xfer )
{
	for (ModuleDataList::iterator mdIt = m_moduleDataList.begin(); mdIt != m_moduleDataList.end(); ++mdIt)
	{
		((ModuleData *)(*mdIt))->crc(xfer);
	}
}

//-------------------------------------------------------------------------------------------------
void ModuleFactory::xfer( Xfer *xfer )
{

	// version
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );

	for (ModuleDataList::iterator mdIt = m_moduleDataList.begin(); mdIt != m_moduleDataList.end(); ++mdIt)
	{
		((ModuleData *)(*mdIt))->xfer(xfer);
	}
}

//-------------------------------------------------------------------------------------------------
void ModuleFactory::loadPostProcess( void )
{
}
