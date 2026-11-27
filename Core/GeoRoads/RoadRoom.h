#pragma once

// The room a road needs, in one place. Every pass that asks "whose space is this?" takes its numbers from here.
// (Clean-up, 2026-11-22: docs/CONSOLIDATION_PLAN.md step 4. These were each file's own constants. Values that already
// agreed are named once below and used; values that disagree are LISTED, not unified: that is the space model's job.)

namespace georoads::room
{
	/** A lorry's height (cm): what must be clear over any road a lorry may use. Buildings over a street, a gallery's roof,
	 *  the least a tunnel's tube may be, the ground kept off a road beside a tunnel's mouth */
	constexpr float Vehicle = 450.0f;

	/** One road passing over another: their surfaces this far apart (cm), a lorry and the deck. The stacks' solve aims for
	 *  it, the roads are parted sideways below it, and a tunnel's roof stands this high where the ground allows */
	constexpr double OverAnother = 500.0;

	/** Two roads whose tarmac overlaps this close in height (cm) are one surface: the skin paves them as one, and the
	 *  parting pass leaves them alone */
	constexpr double OneSurface = 50.0;

	/** A tunnel's roof stays this far under anything over it (cm): its thickness and a little. The shells keep their roof
	 *  under a road over them by it; a building over a tunnel keeps clear of the roof by it */
	constexpr float RoofUnder = 60.0f;

	/** What over a road is the road's own (cm), from its surface up: a lorry over an open road; over a tunnel's road its
	 *  shell's roof (OverAnother at the highest) and the roof itself. Buildings are cut to it; the ground is cut away
	 *  inside a tunnel up to it, and kept 2 m over it */
	constexpr float ClearOver(bool bTunnel)
	{
		return bTunnel ? float(OverAnother) + RoofUnder : Vehicle;
	}

	/** Two roads closer in height than this (cm) are one space even where they are not one surface: no wall or roof fits
	 *  between them (a car's height), so a tunnel shell holds both, with no roof between. Measured 2026-11-22: asking the
	 *  shells to part roads at OneSurface instead stood 18 more pieces of shell in a road's way in Monaco (forks) */
	constexpr double OneSpace = 150.0;

	/** Left between the edges of two roads side by side that are not one surface (cm): a wall's width */
	constexpr double BetweenEdges = 50.0;

	/** The most a road is moved sideways off its map line to make room (cm) */
	constexpr double MostSideways = 600.0;

	/** A deck's thickness (cm): what hangs under a road's surface where it passes over something */
	constexpr float Deck = 50.0f;

	/** The one verdict on two roads at a place (the space model, step 5 of the plan): every pass that has to decide whether
	 *  two roads are in each other's space asks this, and stops deciding for itself. Asked so far: RoadApart, TunnelShell. */
	enum class Space
	{
		Clear,			// side by side with room for a wall between: nothing to do
		OneSurface,		// their tarmac overlaps at one height: paved as one
		OneSpace,		// their tarmac overlaps, too close in height for a wall or roof between: one space, not one surface
		OverAnother,	// their tarmac overlaps, a vehicle and a deck apart: a bridge or a tunnel
		Impossible		// their tarmac overlaps, a wall or roof fits between but no vehicle under the upper one: the layout's fault
		// (OneSpace and Impossible are both "one of them must move" to the parting pass; the shells tell them apart)
	};

	/** The verdict on height alone, for a caller that has already found the two roads' tarmac overlapping. Rise: between
	 *  their surfaces (cm, either sign) */
	inline Space Stacked(double Rise)
	{
		Rise = Rise < 0.0 ? -Rise : Rise;
		return Rise <= OneSurface ? Space::OneSurface : Rise <= OneSpace ? Space::OneSpace
			: Rise >= OverAnother ? Space::OverAnother : Space::Impossible;
	}

	/** MiddlesApart: between the two middle lines there (cm); the half widths of the two; Rise: between their surfaces (cm) */
	inline Space Between(double MiddlesApart, double HalfA, double HalfB, double Rise)
	{
		if (HalfA + HalfB + BetweenEdges - MiddlesApart <= 0.0)
		{
			return Space::Clear;
		}
		return Stacked(Rise);
	}

	// ---- Numbers that DISAGREE today, left in their files (the design input for the space model) ----
	//
	// "Another level" (how far apart in height before two roads are no longer one place):
	//   RoadHeights  FirmLevelsApart 100   their ground differs this much: not tied to one height
		//   RoadMerge    Level           250   another level: not this ramp's road. Measured 2026-11-22 at OneSpace 150:
	//                Monaco 50 -> 51 holes, 9 -> 7 launches, 15 -> 16 headroom (mixed, London the same): kept
	//   RoadApart    OneSurface 50 .. OverAnother 500: everything between is "impossible", moved sideways
	//
	// Room over a road:
	//   Vehicle 450 (above); RoadMerge Room 470 ("a lorry and a little"; at OverAnother 500 Monaco went 50 -> 52 holes,
	//   9 -> 11 launches, 30 m less drivable: kept); OverAnother 500; tunnel roof 500 (least 450);
	//   ClearOver(tunnel) 560 (above, buildings); RoadStacks.h BridgeClearance 650 ("5.2 m and the deck");
	//
	// One name, two meanings: BridgeClearance is 650 in RoadStacks.h (surface to surface) and 300 in Terrain.cpp (the
	// ground kept under a deck).
	//
	// Beside a road:
	//   BetweenEdges 50 (above); RoadCarriageways Gap 30 between twin carriageways; TunnelShell wall 50 outside the tarmac;
	//   Buildings: a tunnel's cut 300 wider than its tarmac; Vegetation: nothing within the edge + 250
	//
	// Overlap that counts as "the same tarmac": RoadHeights ties at 0.8 x the half widths; TunnelShell shares a wall when
	// the shared part is 0.7 x a lane; RoadMerge/RoadApart use the edges + BetweenEdges.
}
