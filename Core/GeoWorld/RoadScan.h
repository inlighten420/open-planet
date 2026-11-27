// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The road scan: drives every road the way the car would feel it, on the surface the wheels touch (the road meshes and
// the ground under them), sampling every 50 cm along each road's centre and both wheel tracks. It finds jolts (a step
// or kink), launches (a crest or dip too sharp for the road's speed), ground poking through the road, holes, stretches
// steeper than the law, dead ends that stop in mid-air and ground beside the road shaped as nature wouldn't (cliffs,
// trenches). The game logs the summary and writes every fault to a CSV, to compare runs or put on a map.

#pragma once

#include "GeoGround/Mesh.h"
#include "GeoGround/Terrain.h"
#include "GeoRoads/RoadGraph.h"

#include <string>
#include <vector>

namespace geoworld
{
	enum class RoadDefect : uint8_t
	{
		Jolt,		// a sudden step or kink within half a metre
		Launch,		// a crest or dip too sharp for the road's speed: the car goes light or flies
		Grass,		// the ground pokes up through the road
		Hole,		// no road surface where the road should be
		Steep,		// steeper than the law allows for this class of road, even in mountains (over 30 m)
		DeadEnd,	// a dead end whose end edge stands above the ground
		OddGround,	// ground beside the road shaped as nature wouldn't: a cliff or a trench
		// (roads only: the road judged on its own, the ground left out)
		Tilt,		// leaning sideways more than a road is built to
		Tight,		// a bend tighter than a truck can turn
		Headroom,	// less room than the tallest vehicle under a road surface overhead (a bridge, a crossing road)
		Count
	};

	struct RoadFault
	{
		RoadDefect Type = RoadDefect::Jolt;
		georoads::Vec2 Position;
		float Height = 0.0f;

		/** Jolt/grass/hole/dead end/odd ground: cm. Launch: vertical acceleration at the road's speed (m/s^2). Steep, tilt: %.
		 *  Tight: the bend's radius (cm). Headroom: how much room is short (cm) */
		float Size = 0.0f;
		int32_t Edge = -1;
		bool bAtJunction = false;	// within a junction area rather than along open road

		/** Steep and tilt: how far past its limit it is (percentage points) */
		float Over = 0.0f;

		/** Jolts: what the wheel was rolling on round it (0 the road's own surface, 1 a junction surface, 2 another road) */
		uint8_t Cause = 0;
		std::string Detail;
	};

	struct RoadScanResult
	{
		/** Worst first within each type; nearby repeats of the same fault are merged */
		std::vector<RoadFault> Faults;
		double ScannedKm = 0.0;
		double Seconds = 0.0;

		/** Roads only (the drivability score): the road judged without the ground, and how much of it (km) has no fault
		 *  within FaultReach of it */
		bool bRoadsOnly = false;
		double DrivableKm = 0.0;

		/** The same by how bad a fault is (FaultGrade): the road with no severe fault near it, and with none moderate or severe */
		double SoundKm = 0.0, FairKm = 0.0;

		/** Stretches steeper than their class's design limit that follow the real hill (no steeper than the land under them):
		 *  counted, not faults. Some streets are just that steep */
		int32_t RealHills = 0;

		/** Roads only, per road: the biggest vehicle that fits it (its tightest bend, its lowest headroom, its width) and the
		 *  one its kind of road should take (RoadVehicle: 0 none, 1 car, 2 van, 3 lorry) */
		std::vector<uint8_t> Fits, Needs;
		int32_t Count(RoadDefect Type) const;
	};

	/** The vehicles a road is judged for, smallest first: a car, a van, a lorry. Its tightest bend on the road's middle and
	 *  its height (cm), and the narrowest road it fits (cm, both ways together) */
	struct RoadVehicle
	{
		const char* Name;
		float Radius, Height, Width;
	};
	inline constexpr RoadVehicle RoadVehicles[3] = {
		{ "car", 500.0f, 200.0f, 230.0f },
		{ "van", 700.0f, 300.0f, 260.0f },
		{ "lorry", 1000.0f, 450.0f, 300.0f },	// (an articulated lorry turns within 12.5 m on its outside)
	};

	/** The vehicle a road should take (1 car, 2 van, 3 lorry): a lorry on the roads that carry traffic through (motorway to
	 *  tertiary, and their links), a van on every street and lane below them and on roads signed hgv=no */
	uint8_t NeededVehicle(const georoads::RoadEdge& Edge);

	/** Scans every road on the road surfaces (the meshes whole, before they're cut into tiles; their triangles tagged by
	 *  road) and the ground builder. Safe on a worker.
	 *  bRoadsOnly: the drivability score. The road on its own, for every vehicle: no ground checks (grass, dead ends, odd
	 *  ground); holes across its whole width; steepness on bridges and in tunnels too; and tilt, bends a truck can't turn
	 *  and headroom under any road surface overhead (4.5 m, or the road's maxheight where the map gives a lower one) */
	void ScanRoads(const georoads::RoadGraph& Graph, const std::vector<const geoground::MeshData*>& RoadSurfaces, const geoground::Terrain& Ground,
		const georoads::ParallelForFn& ParallelFor, bool bUK, RoadScanResult& Out, bool bRoadsOnly = false);

	/** The summary and the worst faults (street names and coordinates), as log lines */
	std::vector<std::string> RoadScanSummary(const georoads::RoadGraph& Graph, const geoground::Terrain& Ground, const RoadScanResult& Scan);

	/** Every fault as CSV: type, size, unit, lat, lon, highway, name, bridge, junction, detail */
	std::string RoadScanCsv(const georoads::RoadGraph& Graph, const geoground::Terrain& Ground, const RoadScanResult& Scan);

	/** How bad a fault is (the owner, 2026-11-21: "how can we tell if these are big problems or small problems?"). A 3 cm
	 *  ripple and a 30 cm step were each one fault, and each cost the same road.
	 *    minor     you would hardly notice: a jolt under 5 cm (a manhole's rim), a sliver missing at the kerb, a limit just passed
	 *    moderate  you feel it and slow for it: a 5 to 15 cm jolt, a wheel's width of road missing, a bend a metre too tight
	 *    severe    it throws the car, stops it or it cannot be driven: a step of 15 cm or more (a kerb), half the lane missing,
	 *              a crest that lifts the wheels, a ceiling a metre too low */
	enum class FaultGrade : uint8_t { Minor, Moderate, Severe };
	FaultGrade GradeOf(const RoadFault& Fault);
	const char* FaultGradeName(FaultGrade Grade);

	/** The road builder's modules, as the checker names them: who made a fault, and so who is asked to do that spot again */
	enum class FaultOwner : uint8_t
	{
		Bends,		// the road's line from above (RoadAlign): a bend the road's vehicle can't turn
		Heights,	// the height solve (RoadHeights): a road steeper than the land under it, a crest or a dip in the open road
		Junctions,	// the junction builder (RoadPlates, RoadMeet): a crest or a lean where a road lands on its junction
		Surface,	// the skin (RoadSkin): a kink within one road's own tarmac
		Levels,		// roads over, under and beside each other (RoadStacks, RoadApart): a step, a hole or a ceiling between two roads
		Count
	};
	const char* FaultOwnerName(FaultOwner Owner);

	/** The module that owns a fault, by its kind and where on its road it is (docs/ROAD_RESTART_AUDIT.md, the checker) */
	FaultOwner OwnerOf(const georoads::RoadGraph& Graph, const RoadFault& Fault);
}
