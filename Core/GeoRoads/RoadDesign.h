// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// How a road of a given class and speed is allowed to be shaped, the way a road engineer would design it: how steep
// it may climb, how gently crests and dips must be rounded, and how a side road levels out before it meets a bigger
// road. Numbers follow the SANRAL Geometric Design Guide and the CSIR Red Book; see docs/ROAD_RESEARCH.md.

#pragma once

#include "RoadGraph.h"

#include <string>

namespace georoads
{
	struct RoadDesign
	{
		float SpeedKmh = 60.0f;

		/** Steepest grade (fraction, 0.06 = 6%) in flat/rolling country, and where the land itself is mountainous */
		float MaxGrade = 0.08f;
		float MaxGradeMountain = 0.10f;

		/** Vertical curve K values (m of road per 1% change of grade): the sharpest crest and dip allowed */
		float CrestK = 11.0f;
		float SagK = 18.0f;

		/** How far (cm) the road may sit above or below the measured ground to obey the rules (embankments and cuttings) */
		float MaxLift = 250.0f;

		/** A side road's approach to a bigger road: this long (cm) at no more than this grade */
		float LandingLength = 2000.0f;
		float LandingGrade = 0.03f;

		/** The tightest bend at its design speed (m): V^2 / 127 (e + f), its banking e and side friction f (AASHTO) */
		float MinRadius = 90.0f;

		/** Bigger roads keep their shape at junctions: motorway/trunk 4, primary/secondary 3, tertiary 2, others 1 */
		int32_t Rank = 1;
	};

	/** The design speed (km/h) from an OSM maxspeed tag ("80", "60 mph", "ZA:urban"), or 0 if it can't be read */
	float ParseMaxSpeed(const std::string& Value);

	/** The usual design speed (km/h) of a road class when it has no maxspeed tag (South African defaults) */
	float DefaultSpeed(const std::string& Highway);

	/** The speed a road is driven at (m/s): its signed limit and 10 km/h over it; where the map has none, its class's typical
	 *  speed. The one yardstick for how sharp a crest or a dip may be: whoever lays a road (a landing off a junction's plate) and
	 *  whoever judges it (the drive check's launches) both ask this. Two yardsticks made Cape Town's landings, laid for 40 km/h,
	 *  launches at the 60 its streets are signed for */
	float DrivenSpeed(const struct RoadEdge& Edge);

	/** The biggest vehicle a road must take is a lorry (else a van): the roads that carry traffic through, motorway to tertiary
	 *  and their links, unless signed hgv=no. Lorries keep to the main roads (the owner's rule, 2026-11-21) */
	bool TakesLorries(const struct RoadEdge& Edge);

	/** The tightest a road may turn, on its middle line (cm): the turning circle of the biggest vehicle it must take (a lorry
	 *  10 m, a van 7 m). One yardstick: whoever lays its bends (RoadAlign) and whoever judges them (the drive check) both ask this */
	float TurningRadius(const struct RoadEdge& Edge);

	/** Motorway/trunk 4, primary/secondary 3, tertiary 2, others 1 */
	int32_t RoadRank(const std::string& Highway);

	/** The rules for one road. bUK: UK roads always know their limit (tag or national limits), so it alone decides */
	RoadDesign DesignFor(const std::string& Highway, float SpeedKmh, bool bMeasured, bool bUK);
	inline RoadDesign DesignFor(const RoadEdge& Edge, bool bUK) { return DesignFor(Edge.Highway, Edge.SpeedKmh, Edge.bMeasured, bUK); }
}
