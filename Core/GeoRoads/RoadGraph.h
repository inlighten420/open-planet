// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The drivable road network the way the game builds it from OSM: roads (edges) between junctions and ends (nodes),
// each road a line of points in world space (cm, x east / y north of the area's origin) with its width, class and
// what it is (a bridge, a tunnel...). Plain C++: shared by Unreal, the tools and other engines.

#pragma once

#include <cmath>
#include <cstdint>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace georoads
{
	/** A point or direction on the ground (cm) */
	struct Vec2
	{
		double X = 0.0;
		double Y = 0.0;

		Vec2() = default;
		Vec2(double InX, double InY) : X(InX), Y(InY) {}

		Vec2 operator+(const Vec2& O) const { return { X + O.X, Y + O.Y }; }
		Vec2 operator-(const Vec2& O) const { return { X - O.X, Y - O.Y }; }
		Vec2 operator*(double S) const { return { X * S, Y * S }; }
		double SizeSquared() const { return X * X + Y * Y; }
		double Size() const { return std::sqrt(SizeSquared()); }

		/** This direction a unit long, or zero if it is too short to have one */
		Vec2 Normal() const
		{
			const double S = SizeSquared();
			return S > 1.0e-8 ? *this * (1.0 / std::sqrt(S)) : Vec2();
		}
	};

	inline double Dot(const Vec2& A, const Vec2& B) { return A.X * B.X + A.Y * B.Y; }
	inline double Distance(const Vec2& A, const Vec2& B) { return (B - A).Size(); }

	/** What a road is made of */
	enum class Surface : uint8_t
	{
		Asphalt,
		Paved,		// paving stones, sett, cobblestone
		Loose,		// compacted, gravel, dirt, ground, sand
	};

	/** The templates a road can be built from (RoadPlaces.h): the kind of place it is part of, where its shape clearly fits one */
	enum class RoadTemplate : uint8_t
	{
		None,			// built by the general method
		Roundabout,		// a ring: level all round, a circle where the map drew one
		DualRoad,		// a dual carriageway as one road with a median (RoadCarriageways.h)
	};

	/** What a junction is (RoadPlaces.h TagPlaces), told from the map before anything is built: the tag picks its template */
	enum class PlaceKind : uint8_t
	{
		None,			// not a junction: a road's end, or one road carrying on into the next
		TJunction,		// three roads on one level: one straight through, the other meeting it near square
		Crossroads,		// four roads on one level: one straight through, the others meeting it near square
		Roundabout,		// on a roundabout's ring
		OffRamp,		// a one-way road leaving a more important road in a narrow V
		OnRamp,			// a one-way road joining a more important road in a narrow V
		OnDualRoad,		// a road joining a dual carriageway (one road with a median)
		DualRoadEnd,	// where a dual carriageway's two halves part, or come together
		Fork,			// three or four roads on one level, one straight through, a two-way road meeting it at a slant (or one bigger than it)
		SlipLane,		// three or four roads on one level, one straight through, a one-way road leaving or joining it at a slant (cutting a corner)
		NoRoadThrough,	// three or four roads on one level, none carrying straight on through (a Y, a bend with a road off it)
		LevelsMeet,		// roads on different levels meeting (in a tunnel, on a bridge, another layer)
		Busy,			// five roads or more
	};

	/** What part a road plays (RoadPlaces.h TagPlaces), told from the map before anything is built */
	enum class RoadRole : uint8_t
	{
		Plain,		// a road of its own
		DualRoad,	// part of a dual carriageway: one of its halves as the map draws it (one road with a median once built)
		Ring,		// a roundabout's ring
		Ramp,		// an off-ramp or an on-ramp
		SlipLane,	// a one-way road cutting the corner of a junction
	};

	/** The sharpest bend along a road (RoadPlaces.h TagPlaces), by its radius */
	enum class BendKind : uint8_t
	{
		Straight,	// nowhere tighter than 1000 m
		Gentle,		// 200 to 1000 m
		Bend,		// 50 to 200 m
		Tight,		// 20 to 50 m
		Hairpin,	// under 20 m, or turning back on itself (135 degrees or more within 50 m)
	};

	/** A drivable road between two nodes */
	struct RoadEdge
	{
		int32_t StartNode = -1;
		int32_t EndNode = -1;
		std::vector<Vec2> Points;

		/** Height above sea level of each point (cm), filled by the road height solver */
		std::vector<float> Heights;
		float HalfWidth = 300.0f;	// cm

		/** Lanes (both directions on a two-way road) and the shoulder beyond them each side (cm; left and right going
		 *  from the first point to the last) */
		int32_t Lanes = 2;
		float ShoulderLeft = 0.0f;
		float ShoulderRight = 0.0f;

		/** A strip down the middle no lane uses (cm across): a dual carriageway's median, its two halves built as one road
		 *  (RoadCarriageways.h). The lanes going each way are beside it, the travelled width less it shared between them */
		float Median = 0.0f;

		Surface Kind = Surface::Asphalt;
		int32_t Layer = 0;
		bool bOneway = false;
		bool bBridge = false;

		/** Its ground is measured (LiDAR under most of it): its heights are trusted, the design rules only keep it comfortable */
		bool bMeasured = false;

		/** An open gallery over it (tunnel=avalanche_protector) */
		bool bGallery = false;

		/** Under a roof: a passage through a building (tunnel=building_passage) or covered=yes. The height data over it is the
		 *  roof, never the road */
		bool bCovered = false;

		/** A tunnel through the ground: its heights run straight between its portals */
		bool bTunnel = false;

		/** Part of a roundabout's ring (junction=roundabout): every road joining it levels out before it */
		bool bRoundabout = false;
		/** The template it was built from, if any */
		RoadTemplate Template = RoadTemplate::None;
		/** A side road at a T-junction or crossroads built to its template, at its start or its end: it gives way to the road
		 *  through there and lands on it level (its class's landing, RoadDesign.h) */
		bool bGivesWayAtStart = false;
		bool bGivesWayAtEnd = false;
		/** Its part in the network, and its sharpest bend (its tags) */
		RoadRole Role = RoadRole::Plain;
		BendKind Bend = BendKind::Straight;

		/** The OSM highway class ("trunk", "residential", "motorway_link"...) */
		std::string Highway;

		/** Speed limit from the maxspeed tag (km/h), or 0 when untagged */
		float SpeedKmh = 0.0f;

		/** The headroom the map gives under anything over it (maxheight, cm), or 0 when untagged: a low bridge's road */
		float MaxHeight = 0.0f;

		/** No lorries (hgv=no): the road need only take a van */
		bool bNoLorries = false;

		/** Street name (or road number) */
		std::string Name;

		/** The OSM way this piece is from and its number along it */
		int64_t WayId = 0;
		int32_t WayPart = 0;

		/** The junction plate it is locked onto at its start and at its end (RoadGraph::Plates; -1: none), and its mouth there:
		 *  how far along it from that end the plate reaches (cm). Up to its mouth its heights are the plate's (RoadPlates.h) */
		int32_t PlateAtStart = -1;
		int32_t PlateAtEnd = -1;
		float MouthAtStart = 0.0f;
		float MouthAtEnd = 0.0f;

		/** Where a road carries straight on as a wider or narrower one (no junction), the two ease into each other instead
		 *  of stepping: at this end it's wider (+) or narrower by this much (cm of half width, and of each shoulder),
		 *  fading out over Length (cm) */
		struct Taper
		{
			float HalfWidth = 0.0f;
			float ShoulderLeft = 0.0f;
			float ShoulderRight = 0.0f;
			float Length = 0.0f;
		};
		Taper StartTaper, EndTaper;

		/** Half width and shoulders at a distance S along the road (cm), of a road Length long, with its tapers */
		float HalfWidthAt(double S, double Length) const { return HalfWidth + Tapered(S, Length, StartTaper.HalfWidth, EndTaper.HalfWidth); }
		float ShoulderLeftAt(double S, double Length) const { return ShoulderLeft + Tapered(S, Length, StartTaper.ShoulderLeft, EndTaper.ShoulderLeft); }
		float ShoulderRightAt(double S, double Length) const { return ShoulderRight + Tapered(S, Length, StartTaper.ShoulderRight, EndTaper.ShoulderRight); }

		/** The widest it gets (cm) */
		float MaxHalfWidth() const
		{
			const float Wider = StartTaper.HalfWidth > EndTaper.HalfWidth ? StartTaper.HalfWidth : EndTaper.HalfWidth;
			return HalfWidth + (Wider > 0.0f ? Wider : 0.0f);
		}

	private:

		static float SmoothStep(float A, float B, float X)
		{
			if (X < A)
			{
				return 0.0f;
			}
			if (X >= B)
			{
				return 1.0f;
			}
			const float T = (X - A) / (B - A);
			return T * T * (3.0f - 2.0f * T);
		}

		float Tapered(double S, double Length, float AtStart, float AtEnd) const
		{
			const float FromStart = StartTaper.Length > 0.0f ? 1.0f - SmoothStep(0.0f, StartTaper.Length, static_cast<float>(S)) : 0.0f;
			const float FromEnd = EndTaper.Length > 0.0f ? 1.0f - SmoothStep(0.0f, EndTaper.Length, static_cast<float>(Length - S)) : 0.0f;
			return AtStart * FromStart + AtEnd * FromEnd;
		}
	};

	struct RoadNode
	{
		Vec2 Position;
		int32_t Layer = 0;
		std::vector<int32_t> Edges;

		/** Height above sea level (cm), filled by the road height solver */
		float Height = 0.0f;

		/** What junction it is, and whether it was built to that kind's template (else by the general method) */
		PlaceKind Place = PlaceKind::None;
		bool bBuilt = false;
	};

	/** A junction built as one plate (RoadPlates.h): flat, tilted, the one surface of the whole junction */
	struct RoadPlate
	{
		Vec2 Origin;
		/** Its height at Origin (cm) and its slope east and north (cm per cm) */
		float Height = 0.0f;
		Vec2 Tilt;

		float HeightAt(const Vec2& P) const { return Height + static_cast<float>(Dot(P - Origin, Tilt)); }
	};

	struct RoadGraph
	{
		std::vector<RoadNode> Nodes;
		std::vector<RoadEdge> Edges;
		std::vector<RoadPlate> Plates;
	};

	/** Runs Body(i) for every i in [0, Count), maybe on several threads at once (each i on its own: no order) */
	using ParallelForFn = std::function<void(int32_t Count, const std::function<void(int32_t)>& Body)>;

	/** A ParallelFor for hosts without their own job system: a pool of threads made once and kept (making threads for
	 *  every call costs seconds in the road solver, which calls it thousands of times). One job at a time: a call made
	 *  while it is busy, or from inside a job, runs on the calling thread. */
	void ThreadsParallelFor(int32_t Count, const std::function<void(int32_t)>& Body);

	/** Sets up that pool before its first use: how many threads (0 = one per core) and what each runs first (to lower
	 *  its priority, so a world being built while driving leaves the game its share) */
	void ConfigureThreadsParallelFor(int32_t Threads, std::function<void()> OnWorkerStart);

	/** A line for the host's log */
	using LogFn = std::function<void(const std::string& Line)>;

	/** Somewhere a step keeps its finished work between loads (optional, both or neither): Read gives back what Write was last
	 *  given for this piece of the world, or false. The step itself checks that what it reads was made from the same roads */
	struct WorkStore
	{
		std::function<bool(std::vector<uint8_t>& Out)> Read;
		std::function<void(const std::vector<uint8_t>& Bytes)> Write;
	};

	/** printf into a std::string */
	std::string Format(const char* Pattern, ...);

	/** Starts with / ends with, for road classes ("motorway_link" starts with "motorway") */
	inline bool StartsWith(const std::string& S, const char* Prefix)
	{
		const size_t N = std::char_traits<char>::length(Prefix);
		return S.size() >= N && S.compare(0, N, Prefix) == 0;
	}
	inline bool EndsWith(const std::string& S, const char* Suffix)
	{
		const size_t N = std::char_traits<char>::length(Suffix);
		return S.size() >= N && S.compare(S.size() - N, N, Suffix) == 0;
	}
}
