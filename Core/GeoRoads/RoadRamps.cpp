// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadRamps.h"
#include "RoadGeometry.h"
#include "RoadStacks.h"
#include "RoadDesign.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace georoads
{
	namespace
	{
		/** Grid cell for finding the roads near a ramp's new line (cm) */
		constexpr double Cell = 5000.0;

		double Cross(const Vec2& A, const Vec2& B) { return A.X * B.Y - A.Y * B.X; }

		double SmoothStep(double T)
		{
			T = std::clamp(T, 0.0, 1.0);
			return T * T * (3.0 - 2.0 * T);
		}

		double PolyLength(const std::vector<Vec2>& P)
		{
			double L = 0.0;
			for (size_t i = 1; i < P.size(); ++i)
			{
				L += Distance(P[i - 1], P[i]);
			}
			return L;
		}

		/** A road's points running away from one of its nodes */
		std::vector<Vec2> FromNode(const RoadEdge& Edge, int32_t Node)
		{
			std::vector<Vec2> P = Edge.Points;
			if (Edge.StartNode != Node)
			{
				std::reverse(P.begin(), P.end());
			}
			return P;
		}


		/** Every road's segments in a grid, to find what is beside a new line */
		struct SegmentGrid
		{
			std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Cells;


			explicit SegmentGrid(const RoadGraph& Graph)
			{
				for (int32_t Edge = 0; Edge < static_cast<int32_t>(Graph.Edges.size()); ++Edge)
				{
					const std::vector<Vec2>& P = Graph.Edges[Edge].Points;
					for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
					{
						const Vec2 Middle = (P[i] + P[i + 1]) * 0.5;
						Cells[georoads::CellKey(static_cast<int64_t>(std::floor(Middle.X / Cell)), static_cast<int64_t>(std::floor(Middle.Y / Cell)))].emplace_back(Edge, i);
					}
				}
			}

			/** The road of this level (other than those left out) with its lanes within HalfWidth of the point (-1: none) */
			int32_t Blocked(const RoadGraph& Graph, const Vec2& Q, int32_t Rank, float HalfWidth, const std::unordered_set<int32_t>& Ignore) const
			{
				const int64_t CX = static_cast<int64_t>(std::floor(Q.X / Cell)), CY = static_cast<int64_t>(std::floor(Q.Y / Cell));
				for (int64_t X = CX - 1; X <= CX + 1; ++X)
				{
					for (int64_t Y = CY - 1; Y <= CY + 1; ++Y)
					{
						const auto Found = Cells.find(georoads::CellKey(X, Y));
						if (Found == Cells.end())
						{
							continue;
						}
						for (const auto& [Edge, Segment] : Found->second)
						{
							const RoadEdge& Other = Graph.Edges[Edge];
							if (Ignore.count(Edge) || LevelRank(Other) != Rank || Segment + 1 >= static_cast<int32_t>(Other.Points.size()))
							{
								continue;
							}
							const Vec2 A = Other.Points[Segment], AB = Other.Points[Segment + 1] - A;
							const double L2 = AB.SizeSquared();
							const double T = L2 > 1.0 ? std::clamp(Dot(Q - A, AB) / L2, 0.0, 1.0) : 0.0;
							if (Distance(A + AB * T, Q) < Other.MaxHalfWidth() + HalfWidth)
							{
								return Edge;
							}
						}
					}
				}
				return -1;
			}
		};

		/** How much a road matters: in the open over in a tunnel, then the bigger class, then the wider */
		int32_t RampTrust(const RoadEdge& Edge)
		{
			return (Edge.bTunnel ? 0 : 100) + DesignFor(Edge, false).Rank * 4 + static_cast<int32_t>(Edge.MaxHalfWidth() / 100.0f);
		}

		/** A one-way road and the more important road it leaves or arrives at the junction of in a narrow V: an off-ramp or an on-ramp.
		 *  bTagged: only roads tagged as ramps (RoadRole::Ramp, TagPlaces), else any that fits (the tagger) */
		struct RampSite { int32_t Road, Main, Node; bool bAtStart; };

		std::vector<RampSite> FindRampSites(const RoadGraph& Graph, bool bTagged = true)
		{
			constexpr double VCos = 0.82;	// cos 35 degrees: leaving the junction within this of each other
			std::vector<RampSite> Sites;
			const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
			for (int32_t R = 0; R < NumEdges; ++R)
			{
				const RoadEdge& Road = Graph.Edges[R];
				if (Road.Points.size() < 2 || Road.StartNode == Road.EndNode || !Road.bOneway || Road.bRoundabout || (bTagged && Road.Role != RoadRole::Ramp))
				{
					continue;
				}
				for (const bool bAtStart : { true, false })
				{
					const int32_t Node = bAtStart ? Road.StartNode : Road.EndNode;
					if (Node < 0 || Node >= static_cast<int32_t>(Graph.Nodes.size()))
					{
						continue;
					}
					const Vec2 Own = Leaving(Graph, R, Node);
					int32_t Best = -1;
					double BestCos = VCos;
					for (const int32_t M : Graph.Nodes[Node].Edges)
					{
						const RoadEdge& Main = Graph.Edges[M];
						if (M == R || Main.Points.size() < 2 || Main.StartNode == Main.EndNode || Main.bRoundabout || RampTrust(Road) >= RampTrust(Main))
						{
							continue;
						}
						const double C = Dot(Own, Leaving(Graph, M, Node));
						if (C > BestCos)
						{
							BestCos = C;
							Best = M;
						}
					}
					if (Best >= 0)
					{
						Sites.push_back({ R, Best, Node, bAtStart });
					}
				}
			}
			return Sites;
		}
	}

	std::vector<RampJunction> RampJunctions(const RoadGraph& Graph, bool bTagged)
	{
		std::vector<RampJunction> Nodes;
		for (const RampSite& Site : FindRampSites(Graph, bTagged))
		{
			Nodes.push_back({ Site.Node, Site.Road, Site.bAtStart });	// (a one-way road runs from its first point: starting at the junction, it leaves)
		}
		return Nodes;
	}

	namespace
	{
		constexpr double Taper = 4000.0;	// cm over which a ramp on the carriageway's own level opens out from it: while the two are level their lanes
											// can overlap, a ramp's lane is just the carriageway's widening
		constexpr double Parts = 1500.0;	// cm over which a ramp that CHANGES level does: its surface leaves the carriageway's height within a few
											// metres, and lanes lying over each other at different heights tilt the surface across them, so it is its own lane at once

		std::string RampName(const RoadEdge& Edge) { return (Edge.Name.empty() ? std::string("unnamed") : Edge.Name) + " " + Edge.Highway; }

		/** The map tags the ramp on another level than its carriageway (layer, tunnel or bridge) */
		bool TaggedOtherLevel(const RoadEdge& Road, const RoadEdge& Main)
		{
			return Road.Layer != Main.Layer || Road.bTunnel != Main.bTunnel || Road.bBridge != Main.bBridge;
		}

		/** Opens one ramp out from its carriageway over Opens (cm) until its lane edge is a gore's width from the carriageway's, easing back
		 *  to its far junction (lines only: before any height is solved). 1: moved, 0: no need, -1: a road in the way (left as mapped) */
		int32_t OpenOut(RoadGraph& Graph, const SegmentGrid& Grid, const RampSite& Site, double Opens, const LogFn& Log)
		{
			constexpr double Gore = 100.0;		// cm between the two lanes' edges once it is apart
			constexpr double MaxPush = 600.0;
			constexpr double MinPush = 20.0;
			RoadEdge& Road = Graph.Edges[Site.Road];
			const RoadEdge& Main = Graph.Edges[Site.Main];
			const int32_t N = static_cast<int32_t>(Road.Points.size());
			const double Total = PolyLength(Road.Points);
			const double Ease = std::min(Taper, std::max(500.0, 0.2 * Total));	// (its far junction stays: it eases back to it over this)
			struct Spot { int32_t I; double Along, Gap; Vec2 Foot, Direction; };
			std::vector<Spot> Spots;
			double Along = 0.0, SideGap = -1.0, Side = 1.0;
			for (int32_t Step = 0; Step < N; ++Step)
			{
				const int32_t i = Site.bAtStart ? Step : N - 1 - Step;
				if (Step > 0)
				{
					Along += Distance(Road.Points[Site.bAtStart ? i - 1 : i + 1], Road.Points[i]);
				}
				if (Along > Taper)
				{
					break;
				}
				double BestGap = std::numeric_limits<double>::max();
				Vec2 Foot, Direction;
				for (int32_t k = 0; k + 1 < static_cast<int32_t>(Main.Points.size()); ++k)
				{
					const Vec2 BA = Main.Points[k], BB = Main.Points[k + 1] - BA;
					const double L2 = BB.SizeSquared();
					const double T = L2 > 1.0 ? std::clamp(Dot(Road.Points[i] - BA, BB) / L2, 0.0, 1.0) : 0.0;
					const double Gap = Distance(BA + BB * T, Road.Points[i]);
					if (Gap < BestGap)
					{
						BestGap = Gap;
						Foot = BA + BB * T;
						Direction = BB.Normal();
					}
				}
				Spots.push_back({ i, Along, BestGap, Foot, Direction });
				if (BestGap > SideGap)	// (the side it leans to: where it is furthest from the carriageway)
				{
					SideGap = BestGap;
					Side = Cross(Direction, Road.Points[i] - Foot) >= 0.0 ? 1.0 : -1.0;
				}
			}
			std::vector<Vec2> Out = Road.Points;
			double Most = 0.0;
			for (const Spot& S : Spots)
			{
				const double Need = (Road.MaxHalfWidth() + Main.MaxHalfWidth() + Gore) * SmoothStep(S.Along / Opens) * SmoothStep((Total - S.Along) / Ease);
				const double Push = std::min(MaxPush, Need - S.Gap);
				if (Push < MinPush)
				{
					continue;
				}
				const Vec2 Away = Road.Points[S.I] - S.Foot;
				const Vec2 Direction = Away.Size() > 30.0 ? Away.Normal() : Vec2(-S.Direction.Y, S.Direction.X) * Side;
				Out[S.I] = Road.Points[S.I] + Direction * Push;
				Most = std::max(Most, Push);
			}
			if (Most <= 0.0)
			{
				return 0;
			}
			std::unordered_set<int32_t> Ignore = { Site.Road, Site.Main };
			for (const int32_t Node : { Road.StartNode, Road.EndNode })
			{
				Ignore.insert(Graph.Nodes[Node].Edges.begin(), Graph.Nodes[Node].Edges.end());
			}
			int32_t InWay = -1;
			for (const Spot& S : Spots)
			{
				if (InWay < 0 && Distance(Out[S.I], Road.Points[S.I]) > 1.0)
				{
					InWay = Grid.Blocked(Graph, Out[S.I], LevelRank(Road), Road.MaxHalfWidth(), Ignore);
				}
			}
			if (InWay >= 0)
			{
				if (Log)
				{
					Log(Format("[Ramps]   %s (road %d) left as mapped beside %s: %s (road %d) is in the way", RampName(Road).c_str(), Site.Road,
						RampName(Main).c_str(), RampName(Graph.Edges[InWay]).c_str(), InWay));
				}
				return -1;
			}
			if (Log)
			{
				Log(Format("[Ramps]   %s (road %d) opened out from %s over %.0f m, moved up to %.1f m", RampName(Road).c_str(), Site.Road,
					RampName(Main).c_str(), Opens / 100.0, Most / 100.0));
			}
			Road.Points = std::move(Out);
			return 1;
		}

		/** A ramp's heights laid as a slip road's: beside its carriageway (as high as the carriageway is beside it) for as long as it
		 *  can afford (up to 12 m), then evenly to its far end, where that keeps it under 14%. +1 laid climbing away, -1 falling away,
		 *  0 left (no heights, too short or too steep) */
		int32_t LayBesideThenEven(RoadGraph& Graph, const RampSite& Site)
		{
			constexpr double Level = 1200.0;	// cm a ramp that changes level stays beside its carriageway from the junction
			constexpr double Gentle = 0.08;		// the slope it is laid at when it has the room to stay beside it first
			constexpr double MaxGrade = 0.14;
			RoadEdge& Road = Graph.Edges[Site.Road];
			const RoadEdge& Main = Graph.Edges[Site.Main];
			if (Road.Heights.size() != Road.Points.size() || Main.Heights.size() != Main.Points.size())
			{
				return 0;
			}
			auto Beside = [&Main](const Vec2& Q)	// (the carriageway's height at its point nearest Q)
			{
				double BestGap = std::numeric_limits<double>::max(), Height = 0.0;
				for (int32_t k = 0; k + 1 < static_cast<int32_t>(Main.Points.size()); ++k)
				{
					const Vec2 BA = Main.Points[k], BB = Main.Points[k + 1] - BA;
					const double L2 = BB.SizeSquared();
					const double T = L2 > 1.0 ? std::clamp(Dot(Q - BA, BB) / L2, 0.0, 1.0) : 0.0;
					const double Gap = Distance(BA + BB * T, Q);
					if (Gap < BestGap)
					{
						BestGap = Gap;
						Height = Main.Heights[k] + (Main.Heights[k + 1] - Main.Heights[k]) * T;
					}
				}
				return Height;
			};
			const int32_t N = static_cast<int32_t>(Road.Points.size());
			const double Total = PolyLength(Road.Points);
			const double AtFar = Site.bAtStart ? Road.Heights.back() : Road.Heights.front();
			std::vector<double> Along(N, 0.0);
			for (int32_t Step = 1; Step < N; ++Step)
			{
				const int32_t i = Site.bAtStart ? Step : N - 1 - Step;
				Along[Step] = Along[Step - 1] + Distance(Road.Points[Site.bAtStart ? i - 1 : i + 1], Road.Points[i]);
			}
			// the longest stay (up to Level) that leaves the rest gentle; failing that, none, if the rest is under MaxGrade
			const double Rough = Site.bAtStart ? Road.Heights.front() : Road.Heights.back();
			const double Stay = std::clamp(Total - std::abs(AtFar - Rough) / Gentle, 0.0, Level);
			int32_t Last = 0;	// (the last point of the stay)
			while (Last + 1 < N && Along[Last + 1] <= Stay)
			{
				++Last;
			}
			const int32_t LastI = Site.bAtStart ? Last : N - 1 - Last;
			const double From = Last > 0 ? Beside(Road.Points[LastI]) : Rough;
			const double Run = Total - Along[Last];
			const double Rise = AtFar - From;
			if (Run < 500.0 || std::abs(Rise) / Run > MaxGrade)
			{
				return 0;
			}
			for (int32_t Step = 0; Step < N; ++Step)
			{
				const int32_t i = Site.bAtStart ? Step : N - 1 - Step;
				Road.Heights[i] = static_cast<float>(Step == 0 ? Road.Heights[i]
					: Step <= Last ? Beside(Road.Points[i]) : From + Rise * (Along[Step] - Along[Last]) / Run);
			}
			return Rise > 0.0 ? 1 : -1;
		}
	}

	int32_t ShapeRamps(RoadGraph& Graph, const LogFn& Log)
	{
		const SegmentGrid Grid(Graph);
		int32_t Shaped = 0, Refused = 0;
		std::unordered_set<int32_t> Handled;
		for (const RampSite& Site : FindRampSites(Graph))
		{
			if (Handled.count(Site.Road))
			{
				continue;
			}
			const bool bOther = TaggedOtherLevel(Graph.Edges[Site.Road], Graph.Edges[Site.Main]);
			const int32_t Result = OpenOut(Graph, Grid, Site, bOther ? Parts : Taper, Log);
			Refused += Result < 0 ? 1 : 0;
			if (Result > 0)
			{
				Handled.insert(Site.Road);
				++Shaped;
			}
		}
		if (Log && (Shaped > 0 || Refused > 0))
		{
			Log(Format("[Ramps] %d off- and on-ramps opened out into their own lane beside their carriageway, %d left as mapped (a road in the way)", Shaped, Refused));
		}
		return Shaped;
	}

	int32_t LevelRampHeights(RoadGraph& Graph, const LogFn& Log)
	{
		int32_t Up = 0, Down = 0;
		for (const RampSite& Site : FindRampSites(Graph))
		{
			const RoadEdge& Road = Graph.Edges[Site.Road];
			if (Road.bMeasured || !TaggedOtherLevel(Road, Graph.Edges[Site.Main]))
			{
				continue;	// (on measured ground, or on the carriageway's level: the solve lays it with its carriageway)
			}
			const int32_t Laid = LayBesideThenEven(Graph, Site);
			Up += Laid > 0 ? 1 : 0;
			Down += Laid < 0 ? 1 : 0;
		}
		if (Log && Up + Down > 0)
		{
			Log(Format("[Ramps] %d ramps that change level laid beside their carriageway, then evenly (%d climbing away, %d falling away)", Up + Down, Up, Down));
		}
		return Up + Down;
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadRamps() { return __DATE__ " " __TIME__; }
}
