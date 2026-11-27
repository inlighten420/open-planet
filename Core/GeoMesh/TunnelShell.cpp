// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "TunnelShell.h"
#include "GeoRoads/RoadRoom.h"
#include "GeoRoads/RoadGeometry.h"
#include "RoadSpace.h"

#include "clipper2/clipper.h"
#include "CDT.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <limits>
#include <numeric>
#include <unordered_map>

namespace geomesh
{
	using georoads::RoadEdge;
	using georoads::Vec2;
	using geoground::Vec2f;
	using geoground::Vec3f;

	namespace
	{
		/** Outlines are worked in whole millimetres (world units are cm) */
		constexpr double Scale = 10.0;

		/** The roof: this far over the road under a hill, down to just under the ground where that is nearer, never lower
		 *  than MinTube (a lorry). The walls stand TubeMargin outside the road's edge and start FloorBelow under it. */
		// (a thin skin round the road, the owner, 2026-11-22: "it doesn't extend above or below ... gives us room to spare for the
		// complex pieces such as Monaco with overlapping tunnels". 6.5 m high, 0.8 m down before)
		constexpr float TubeHeight = float(georoads::room::OverAnother), MinTube = georoads::room::Vehicle, UnderGround = 30.0f, FloorBelow = 30.0f;
		constexpr double TubeMargin = georoads::room::BetweenEdges;

		/** A road's heights are read every StationStep along it; the outline is cut into wall pieces WallStep long at most */
		constexpr double StationStep = 400.0, WallStep = 200.0;

		/** Inside corners of the outline tighter than this are filled (a junction's corners, as its paving is), and what
		 *  stands inside it smaller than SmallHole (cm2) is not kept as a pillar */
		constexpr double Closing = 200.0, SmallHole = 40000.0;

		/** A road coming through a wall is at the floor's height: within these of it (cm) */
		constexpr float OpenBelow = 150.0f, OpenAbove = 250.0f;
		constexpr double OpenReach = 4000.0;

		/** A roof stays RoofUnder below any road over it, and never under RoofLeast over its own; the floor sheet lies FloorSheet
		 *  under the road's middle (a road leans: its low side is under its middle). Whether two roads are one shell, share a
		 *  wall or lie one over the other is room::Between's verdict (the space model), not a number of the shells' own */
		constexpr float RoofUnder = georoads::room::RoofUnder, RoofLeast = 250.0f, FloorSheet = 25.0f;

		/** A lamp every LampStep along each road (cm): a fitting this long and wide, this thick under the roof; its light
		 *  hangs LampDrop under the roof */
		constexpr double LampStep = 1200.0, LampLength = 120.0, LampWidth = 24.0;
		constexpr float LampThick = 8.0f, LampDrop = 40.0f;

		using georoads::CellKey;
		using georoads::CellFloor;

		/** A piece of a road's middle line with what the shell needs at each end */
		struct Piece
		{
			Vec2 A, B;
			float FloorA = 0.0f, FloorB = 0.0f, RoofA = 0.0f, RoofB = 0.0f;
			double Half = 0.0;
			int32_t Edge = -1;
		};

		using PieceGrid = georoads::PieceGrid<Piece>;

		Clipper2Lib::Path64 ToPath(const std::vector<Vec2>& Points)
		{
			Clipper2Lib::Path64 Path;
			Path.reserve(Points.size());
			for (const Vec2& P : Points)
			{
				Path.emplace_back(static_cast<int64_t>(std::llround(P.X * Scale)), static_cast<int64_t>(std::llround(P.Y * Scale)));
			}
			return Path;
		}

		Clipper2Lib::Paths64 Grow(const Clipper2Lib::Paths64& Shape, double By)
		{
			return Clipper2Lib::InflatePaths(Shape, By * Scale, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon, 2.0, 2.0 * Scale);
		}
	}

	int32_t BuildTunnelShells(const RoadGraph& Graph, const std::function<float(const Vec2&)>& GroundHeight, MeshData& Mesh,
		const std::function<void(const std::string&)>& Log, std::vector<Vec3f>* OutLamps, std::vector<std::pair<size_t, size_t>>* OutLampCorners,
		std::vector<std::pair<size_t, size_t>>* OutFloorCorners, int32_t* OutInTheWay)
	{
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		auto Shelled = [&Graph](int32_t Edge)
		{
			const RoadEdge& E = Graph.Edges[size_t(Edge)];
			return E.bTunnel && E.Points.size() >= 2 && E.Heights.size() == E.Points.size();
		};

		// --- the sets: tunnel roads that join at a node are one shell. Two tunnels that cross at different depths share no
		// node, so each keeps its own shell and its own heights ---
		std::vector<int32_t> Set(static_cast<size_t>(NumEdges), 0);
		std::iota(Set.begin(), Set.end(), 0);
		auto Root = [&Set](int32_t E)
		{
			while (Set[size_t(E)] != E)
			{
				Set[size_t(E)] = Set[size_t(Set[size_t(E)])];
				E = Set[size_t(E)];
			}
			return E;
		};
		// (but not two that lie over or beside each other at different heights, tarmac over tarmac: a ramp that runs 2 m under
		// the road it joins 30 m on. In one shell they had one roof and one floor between them, the roof of the lower through
		// the upper road and across its way out: "an exit that's blocked off by tunnels", the owner, 2026-11-21. Each keeps its
		// own shell, with a wall between them where they differ and none where they are level: the other is then a road
		// coming in, like any other)
		std::vector<std::vector<int32_t>> Members(static_cast<size_t>(NumEdges));
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			if (Shelled(E))
			{
				Members[size_t(E)].push_back(E);
			}
		}
		auto Clash = [&Graph](int32_t EA, int32_t EB)
		{
			for (int32_t Turn = 0; Turn < 2; ++Turn)
			{
				const RoadEdge& A = Graph.Edges[size_t(Turn == 0 ? EA : EB)];
				const RoadEdge& B = Graph.Edges[size_t(Turn == 0 ? EB : EA)];
				double Since = StationStep;
				for (size_t i = 0; i < A.Points.size(); ++i)
				{
					Since += i > 0 ? georoads::Distance(A.Points[i - 1], A.Points[i]) : 0.0;
					if (Since < StationStep && i + 1 < A.Points.size())
					{
						continue;
					}
					Since = 0.0;
					for (size_t k = 0; k + 1 < B.Points.size(); ++k)
					{
						const Vec2 AB = B.Points[k + 1] - B.Points[k];
						const double Length2 = AB.SizeSquared();
						const double T = Length2 > 1.0 ? std::clamp(georoads::Dot(A.Points[i] - B.Points[k], AB) / Length2, 0.0, 1.0) : 0.0;
						// (tarmac overlapping a wall or roof apart in height: two shells; nearer is one space, one shell)
						const georoads::room::Space Verdict = georoads::room::Between(georoads::Distance(B.Points[k] + AB * T, A.Points[i]),
							A.HalfWidth, B.HalfWidth, A.Heights[i] - geoground::LerpF(B.Heights[k], B.Heights[k + 1], float(T)));
						if (Verdict == georoads::room::Space::OverAnother || Verdict == georoads::room::Space::Impossible)
						{
							return true;
						}
					}
				}
			}
			return false;
		};
		for (const georoads::RoadNode& Node : Graph.Nodes)
		{
			for (const int32_t EA : Node.Edges)
			{
				for (const int32_t EB : Node.Edges)
				{
					if (EA < 0 || EB <= EA || EB >= NumEdges || !Shelled(EA) || !Shelled(EB) || Root(EA) == Root(EB))
					{
						continue;
					}
					const int32_t RA = Root(EA), RB = Root(EB);
					bool bClash = false;
					for (const int32_t A : Members[size_t(RA)])
					{
						for (const int32_t B : Members[size_t(RB)])
						{
							bClash = bClash || Clash(A, B);
						}
					}
					if (!bClash)
					{
						Set[size_t(RB)] = RA;
						Members[size_t(RA)].insert(Members[size_t(RA)].end(), Members[size_t(RB)].begin(), Members[size_t(RB)].end());
						Members[size_t(RB)].clear();
					}
				}
			}
		}
		std::unordered_map<int32_t, std::vector<int32_t>> Sets;
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			if (Shelled(E))
			{
				Sets[Root(E)].push_back(E);
			}
		}

		// --- every road by where it is: a roof stays under any that passes over it ---
		PieceGrid Every;
		Every.Cell = 2000.0;
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			const RoadEdge& Edge = Graph.Edges[size_t(E)];
			if (Edge.Points.size() < 2 || Edge.Heights.size() != Edge.Points.size())
			{
				continue;
			}
			size_t From = 0;
			for (size_t i = 1; i < Edge.Points.size(); ++i)
			{
				// (pieces some metres long: its points are a metre apart)
				if (i + 1 == Edge.Points.size() || georoads::Distance(Edge.Points[From], Edge.Points[i]) >= StationStep)
				{
					Piece P;
					P.A = Edge.Points[From];
					P.B = Edge.Points[i];
					P.FloorA = Edge.Heights[From];
					P.FloorB = Edge.Heights[i];
					P.Half = Edge.HalfWidth;
					P.Edge = E;
					Every.Add(P, P.Half + 1500.0);
					From = i;
				}
			}
		}

		// --- the census of tunnel joins, a readout only (the owner, 2026-11-22: a tube should just wrap its road, and where it
		// meets another road "different algorithms for different joins within tunnels"). Every place a tunnel road's tarmac
		// meets another road's, sorted by room::Between's verdict and how the two roads lie, so the recipes can be chosen by
		// how often each kind comes up. Changes nothing. ---
		if (Log)
		{
			enum Kind { ForkOneLevel, ForkLevelsApart, AlongsideOneLevel, AlongsideLevelsApart, CrossingOneLevel, CrossingTooClose,
				UnderOpenRoad, OverOpenRoad, StackedAlongside, TunnelOverTunnel, NumKinds };
			const char* Names[NumKinds] = { "fork or merge, one level", "fork parting, levels apart (0.5-5 m)",
				"alongside, one level", "alongside, levels apart (0.5-5 m: a shared wall)", "crossing at one level",
				"crossing too close (0.5-5 m: impossible)", "under an open road", "over an open road", "tunnel over tunnel, alongside",
				"tunnel over tunnel, crossing" };
			struct Run
			{
				int32_t A = -1, B = -1;
				double Length = 0.0;
				Vec2 At;
			};
			std::vector<Run> Runs[NumKinds];
			constexpr double Step = 200.0, SharedReach = 8000.0;
			for (int32_t E = 0; E < NumEdges; ++E)
			{
				if (!Shelled(E))
				{
					continue;
				}
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				// (per other road: the kind it was at the last station, and the run it is in)
				std::unordered_map<int32_t, std::pair<int32_t, size_t>> Open;
				double Since = Step;
				for (size_t i = 0; i < Edge.Points.size(); ++i)
				{
					Since += i > 0 ? georoads::Distance(Edge.Points[i - 1], Edge.Points[i]) : 0.0;
					if (Since < Step && i + 1 < Edge.Points.size())
					{
						continue;
					}
					Since = 0.0;
					const Vec2 Here = Edge.Points[i];
					const Vec2 Dir = (Edge.Points[std::min(i + 1, Edge.Points.size() - 1)] - Edge.Points[i > 0 ? i - 1 : 0]).Normal();
					std::unordered_map<int32_t, std::pair<double, int32_t>> Seen;	// other road -> (distance, kind)
					const auto Found = Every.Cells.find(CellKey(CellFloor(Here.X / Every.Cell), CellFloor(Here.Y / Every.Cell)));
					if (Found != Every.Cells.end())
					{
						for (const int32_t Index : Found->second)
						{
							const Piece& Other = Every.Pieces[size_t(Index)];
							const RoadEdge& Road = Graph.Edges[size_t(Other.Edge)];
							if (Other.Edge == E || (Shelled(Other.Edge) && Other.Edge < E))
							{
								continue;	// (a pair of tunnel roads is counted once, from the higher number)
							}
							double Distance = 0.0;
							const double T = PieceGrid::Along(Other, Here, Distance);
							const float Rise = Edge.Heights[i] - geoground::LerpF(Other.FloorA, Other.FloorB, float(T));
							const georoads::room::Space Verdict = georoads::room::Between(Distance, Edge.HalfWidth, Other.Half, Rise);
							if (Verdict == georoads::room::Space::Clear)
							{
								continue;
							}
							bool bShared = false;
							for (const int32_t Node : { Edge.StartNode, Edge.EndNode })
							{
								bShared = bShared || (Node >= 0 && (Node == Road.StartNode || Node == Road.EndNode)
									&& georoads::Distance(Graph.Nodes[size_t(Node)].Position, Here) < SharedReach);
							}
							const bool bAlong = std::abs(georoads::Dot(Dir, (Other.B - Other.A).Normal())) > 0.8;
							const bool bLevel = Verdict == georoads::room::Space::OneSurface || Verdict == georoads::room::Space::OneSpace;
							int32_t K;
							if (Verdict == georoads::room::Space::OverAnother)
							{
								K = !Shelled(Other.Edge) ? (Rise < 0.0f ? UnderOpenRoad : OverOpenRoad) : bAlong ? StackedAlongside : TunnelOverTunnel;
							}
							else if (bShared)
							{
								K = bLevel ? ForkOneLevel : ForkLevelsApart;
							}
							else if (bAlong)
							{
								K = bLevel ? AlongsideOneLevel : AlongsideLevelsApart;
							}
							else
							{
								K = bLevel ? CrossingOneLevel : CrossingTooClose;
							}
							const auto Was = Seen.find(Other.Edge);
							if (Was == Seen.end() || Distance < Was->second.first)
							{
								Seen[Other.Edge] = { Distance, K };
							}
						}
					}
					for (auto It = Open.begin(); It != Open.end();)
					{
						const auto Now = Seen.find(It->first);
						It = Now == Seen.end() || Now->second.second != It->second.first ? Open.erase(It) : std::next(It);
					}
					for (const auto& Entry : Seen)
					{
						const int32_t K = Entry.second.second;
						const auto Was = Open.find(Entry.first);
						if (Was == Open.end())
						{
							Runs[K].push_back({ E, Entry.first, 0.0, Here });
							Open[Entry.first] = { K, Runs[K].size() - 1 };
						}
						Runs[K][Open[Entry.first].second].Length += Step;
					}
				}
			}
			// the mouths: where a tunnel road meets open roads at a node
			int32_t PlainMouths = 0, JunctionMouths = 0, InsideJunctions = 0;
			for (const georoads::RoadNode& Node : Graph.Nodes)
			{
				int32_t Tunnels = 0, Open = 0;
				for (const int32_t E : Node.Edges)
				{
					if (E >= 0 && E < NumEdges)
					{
						(Shelled(E) ? Tunnels : Open) += 1;
					}
				}
				PlainMouths += Tunnels >= 1 && Open >= 1 && Tunnels + Open == 2 ? 1 : 0;
				JunctionMouths += Tunnels >= 1 && Open >= 1 && Tunnels + Open > 2 ? 1 : 0;
				InsideJunctions += Tunnels >= 3 && Open == 0 ? 1 : 0;
			}
			Log(georoads::Format("[TunnelJoins] mouths: %d plain (a tunnel road goes on as an open road), %d at a junction; %d junctions inside tunnels",
				PlainMouths, JunctionMouths, InsideJunctions));
			auto NameOf = [&Graph](int32_t E)
			{
				const RoadEdge& R = Graph.Edges[size_t(E)];
				return georoads::Format("%s (%s)", R.Name.empty() ? "unnamed" : R.Name.c_str(), R.Highway.c_str());
			};
			for (int32_t K = 0; K < NumKinds; ++K)
			{
				std::vector<Run>& List = Runs[K];
				double Metres = 0.0;
				for (const Run& R : List)
				{
					Metres += R.Length / 100.0;
				}
				std::sort(List.begin(), List.end(), [](const Run& A, const Run& B) { return A.Length > B.Length; });
				std::string Where;
				for (size_t i = 0; i < List.size() && i < 5; ++i)
				{
					Where += georoads::Format("%s%s with %s x %.0f y %.0f m, %.0f m long", Where.empty() ? "" : "; ", NameOf(List[i].A).c_str(),
						NameOf(List[i].B).c_str(), List[i].At.X / 100.0, List[i].At.Y / 100.0, List[i].Length / 100.0);
				}
				Log(georoads::Format("[TunnelJoins] %s: %d joins, %.0f m%s%s", Names[K], int32_t(List.size()), Metres,
					Where.empty() ? "" : "; the longest: ", Where.c_str()));
			}
		}

		auto P3 = [](const Vec2& XY, float Z) { return Vec3f(float(XY.X), float(XY.Y), Z); };
		// (the shells' own triangles are kept aside until every road has been driven through them: the check at the end)
		struct ShellTriangle
		{
			Vec3f A, B, C, Normal;
			bool bInTheWay = false;
		};
		std::vector<ShellTriangle> Shell;
		auto DoubleTriangle = [&Shell](const Vec3f& A, const Vec3f& B, const Vec3f& C, const Vec3f& Normal)
		{
			Shell.push_back({ A, B, C, Normal });
		};

		int32_t Roads = 0, Shells = 0, Openings = 0, Failed = 0, Lamps = 0;
		double WallLength = 0.0, RoofArea = 0.0;

		// ===== A tube per road (the owner, 2026-11-22: "it's supposed to just encompass a road, and then if it overlaps with
		// another road ... different algorithms for different joins"). docs/CONSOLIDATION_PLAN.md 5b. On by default; the old shells
		// stay behind GEODRIVE_TUBES=0 until the owner's drive confirms the tubes, then they and the switch go.
		// Step 2, the shared space: every tube's outline (its strip between its walls, a round piece at a junction inside a
		// tunnel) is claimed in one map first. Then each tube builds its whole roof and floor, and a wall only where what is
		// just outside its edge is nobody's at its level (rock, or another level): where the edge runs into another tube at
		// its level the wall stops at that exact point, and that tube's wall stops at the same point from its side, so the
		// two meet and nothing is left open. (Tubes that each stopped on their own halfway line left gaps: the ring at the
		// Tunnel Dorsale opened to the sea, 2026-11-22.) The roof's height is one rule for a place and a level, the same
		// whichever tube asks, so two roofs over one place agree. Nothing is built in another road's space: every piece asks
		// before it is made. =====
		// On by default since 2026-11-25 (the owner's reports 09-07 at the Rocher fork: the old merged shells hung a roof and
		// wall into a road that breaks away at another level; the shared space walls the two apart). GEODRIVE_TUBES=0 = old.
		const char* TubesEnv = std::getenv("GEODRIVE_TUBES");
		const bool bTubes = !(TubesEnv && TubesEnv[0] == '0');
		if (bTubes)
		{
			const Vec3f Down(0, 0, -1), Up(0, 0, 1);
			// (two heights are one level when no wall or roof fits between them: room::Stacked's OneSurface or OneSpace)
			auto OneLevel = [](float Rise)
			{
				const georoads::room::Space S = georoads::room::Stacked(Rise);
				return S == georoads::room::Space::OneSurface || S == georoads::room::Space::OneSpace;
			};
			// every road piece near a point, with how far its middle is and its surface there
			// (every road by where it is, a piece per point (a metre or so): the 4 m pieces of the grid above cut across the
			// inside of a tight bend and took the ground beside the road for its tarmac, so a wall there was refused and the
			// corner stood open, round the Tunnel Dorsale's ring, 2026-11-22)
			PieceGrid Fine;
			Fine.Cell = 2000.0;
			for (int32_t E = 0; E < NumEdges; ++E)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				if (Edge.Points.size() < 2 || Edge.Heights.size() != Edge.Points.size())
				{
					continue;
				}
				for (size_t i = 1; i < Edge.Points.size(); ++i)
				{
					Piece P;
					P.A = Edge.Points[i - 1];
					P.B = Edge.Points[i];
					P.FloorA = Edge.Heights[i - 1];
					P.FloorB = Edge.Heights[i];
					P.Half = Edge.HalfWidth;
					P.Edge = E;
					Fine.Add(P, P.Half + 1500.0);
				}
			}
			auto Near = [&](const Vec2& At, const auto& Visit)
			{
				const auto Found = Fine.Cells.find(CellKey(CellFloor(At.X / Fine.Cell), CellFloor(At.Y / Fine.Cell)));
				if (Found == Fine.Cells.end())
				{
					return;
				}
				for (const int32_t Index : Found->second)
				{
					const Piece& Other = Fine.Pieces[size_t(Index)];
					double Distance = 0.0;
					const double T = PieceGrid::Along(Other, At, Distance);
					Visit(Other, Distance, geoground::LerpF(Other.FloorA, Other.FloorB, float(T)));
				}
			};
			// is a point in another road's space: on its tarmac, from its surface to a lorry over it (room::Vehicle)?
			int32_t Hit = -1;	// (the road whose space the last refused point was in, for the readout)
			// (while a roof is built: the level of the road under it. A tunnel road at that level shares the roof, so it is not
			// refused for standing in its space: where a road over it is too low for a lorry under, that is the layout's fault,
			// short of headroom, and a roof refused for it left a hole up into the rock, 2026-11-22)
			float RoofLevel = -1.0e9f;
			float HitOver = 0.0f, HitIn = 0.0f;
			auto InSpace = [&](const Vec3f& P, int32_t Own)
			{
				bool bIn = false;
				Near(Vec2(P.X, P.Y), [&](const Piece& Other, double Distance, float Surface)
				{
					if (!bIn && Other.Edge != Own && Distance < Other.Half - 10.0 && P.Z > Surface + 10.0f
						&& P.Z < Surface + georoads::room::Vehicle - 10.0f && !(RoofLevel > -1.0e8f && Shelled(Other.Edge) && OneLevel(Surface - RoofLevel)))
					{
						bIn = true;
						Hit = Other.Edge;
						HitOver = P.Z - Surface;
						HitIn = float(Other.Half - Distance);
					}
				});
				return bIn;
			};
			// (the pieces not built, by place: which tube, in whose space, how far over that road and in from its edge)
			struct Refusal
			{
				int32_t Own = -1, In = -1, Walls = 0, Roofs = 0, Floors = 0;
				float Over = 0.0f, Inside = 0.0f;
				Vec2 At;
			};
			std::unordered_map<uint64_t, Refusal> Refusals;
			auto NoteRefusal = [&](const Vec3f& P, const Vec3f& Normal, int32_t Own, bool bSpace)
			{
				const int32_t In = bSpace ? Hit : -2;
				const uint64_t Key = (CellKey(CellFloor(P.X / 2000.0), CellFloor(P.Y / 2000.0)) * 1000003ull + uint64_t(Own + 1)) * 1000003ull + uint64_t(In + 2);
				Refusal& R = Refusals[Key];
				if (R.In == -1 && R.Own == -1)
				{
					R.Own = Own;
					R.In = In;
					R.At = Vec2(P.X, P.Y);
					R.Over = bSpace ? HitOver : 0.0f;
					R.Inside = bSpace ? HitIn : 0.0f;
				}
				(Normal.Z > 0.5f ? R.Floors : Normal.Z < -0.5f ? R.Roofs : R.Walls) += 1;
			};
			// a floor never lies over another road (it would be a slab in the air over that road's lanes)
			auto OverRoad = [&](const Vec3f& P, int32_t Own)
			{
				bool bOver = false;
				Near(Vec2(P.X, P.Y), [&](const Piece& Other, double Distance, float Surface)
				{
					bOver = bOver || (Other.Edge != Own && Distance < Other.Half + 30.0 && Surface < P.Z - 3.0f);
				});
				return bOver;
			};
			// a triangle is built only if neither its middle nor its corners (drawn 20% in) are in another road's space
			int32_t Refused = 0, WallsMet = 0, MouthsTrimmed = 0;
			double MouthTrimmed = 0.0;
			auto Put = [&](const Vec3f& A, const Vec3f& B, const Vec3f& C, const Vec3f& Normal, int32_t Own)
			{
				const Vec3f Mid = (A + B + C) * (1.0f / 3.0f);
				for (const Vec3f& P : { Mid, Mid + (A - Mid) * 0.8f, Mid + (B - Mid) * 0.8f, Mid + (C - Mid) * 0.8f })
				{
					const bool bSpace = InSpace(P, Own);
					if (bSpace || (Normal.Z > 0.5f && OverRoad(P, Own)))
					{
						++Refused;
						NoteRefusal(P, Normal, Own, bSpace);
						return false;
					}
				}
				DoubleTriangle(A, B, C, Normal);
				return true;
			};
			// a quad, both its triangles or neither (one of the two left out stood as a spike of hole: "blinds" in a wall)
			auto PutQuad = [&](const Vec3f& A, const Vec3f& B, const Vec3f& C, const Vec3f& D, const Vec3f& Normal, int32_t Own)
			{
				const Vec3f Mid = (A + B + C + D) * 0.25f;
				// (the points the scan asks of each of its two triangles too, so what is built here the scan agrees with)
				const Vec3f M1 = (A + B + C) * (1.0f / 3.0f), M2 = (A + C + D) * (1.0f / 3.0f);
				for (const Vec3f& P : { Mid, Mid + (A - Mid) * 0.8f, Mid + (B - Mid) * 0.8f, Mid + (C - Mid) * 0.8f, Mid + (D - Mid) * 0.8f,
					M1, M1 + (A - M1) * 0.8f, M1 + (B - M1) * 0.8f, M1 + (C - M1) * 0.8f, M2, M2 + (A - M2) * 0.8f, M2 + (C - M2) * 0.8f,
					M2 + (D - M2) * 0.8f })
				{
					const bool bSpace = InSpace(P, Own);
					if (bSpace || (Normal.Z > 0.5f && OverRoad(P, Own)))
					{
						++Refused;
						NoteRefusal(P, Normal, Own, bSpace);
						return false;
					}
				}
				DoubleTriangle(A, B, C, Normal);
				DoubleTriangle(A, C, D, Normal);
				return true;
			};
			// the roof over a point at a level (a road's surface H there): one rule, whichever tube asks. Every tunnel road
			// whose tube covers the point and that is not a level over this one (no more than RoofLeast and the roof's
			// thickness higher, no lower than a level under) shares the roof, so it stands over the highest of them: a lorry
			// or more, the ground allowing. It stays under any road over that; never under RoofLeast
			auto RoofAt = [&](const Vec2& At, float H)
			{
				const float Ground = GroundHeight(At) - UnderGround;
				auto OwnRoof = [&](float S) { return std::max(std::min(S + TubeHeight, Ground), S + MinTube); };
				float Roof = OwnRoof(H), Top = H;
				Near(At, [&](const Piece& Other, double Distance, float Surface)
				{
					if (Shelled(Other.Edge) && Distance < Other.Half + TubeMargin && Surface <= H + RoofLeast + RoofUnder
						&& Surface > H - float(georoads::room::OverAnother))
					{
						Roof = std::max(Roof, OwnRoof(Surface));
						Top = std::max(Top, Surface);
					}
				});
				Near(At, [&](const Piece& Other, double Distance, float Surface)
				{
					if (Distance < Other.Half + TubeMargin && Surface > Top + RoofLeast + RoofUnder)
					{
						Roof = std::min(Roof, Surface - RoofUnder);
					}
				});
				return std::max(Roof, Top + RoofLeast);
			};
			// where a tunnel road simply carries on into one other tunnel road (and nothing else meets there): that road's way out
			// of the node, so both ends are cut on the line between them
			auto CarriesOn = [&](int32_t Node, int32_t Own, Vec2& OutAway)
			{
				if (Node < 0 || Graph.Nodes[size_t(Node)].Edges.size() != 2)
				{
					return false;
				}
				for (const int32_t Next : Graph.Nodes[size_t(Node)].Edges)
				{
					if (Next == Own || Next < 0 || Next >= NumEdges || !Shelled(Next))
					{
						continue;
					}
					const RoadEdge& Road = Graph.Edges[size_t(Next)];
					OutAway = Road.StartNode == Node ? (Road.Points[1] - Road.Points[0]).Normal()
						: (Road.Points[Road.Points.size() - 2] - Road.Points.back()).Normal();
					return true;
				}
				return false;
			};

			// --- 1. the outlines: each tube's stations and wall lines, each junction's round piece ---
			struct Tube
			{
				int32_t Edge = -1;
				std::vector<Vec2> Points, L, R;
				std::vector<float> Heights, RoofL, RoofM, RoofR;
				std::vector<std::vector<float>> Roofs;	// (the roof as built, across from L to R at each station: for the leak scan)
			};
			std::vector<Tube> Tubes;
			for (int32_t E = 0; E < NumEdges; ++E)
			{
				if (!Shelled(E))
				{
					continue;
				}
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				const double Half = Edge.HalfWidth + TubeMargin;
				Tube T;
				T.Edge = E;
				for (size_t i = 0; i + 1 < Edge.Points.size(); ++i)
				{
					const Vec2 A = Edge.Points[i], B = Edge.Points[i + 1];
					const int32_t Steps = std::max(1, static_cast<int32_t>(std::ceil(georoads::Distance(A, B) / StationStep)));
					for (int32_t k = 0; k < Steps; ++k)
					{
						const double S = double(k) / Steps;
						T.Points.push_back(A + (B - A) * S);
						T.Heights.push_back(geoground::LerpF(Edge.Heights[i], Edge.Heights[i + 1], float(S)));
					}
				}
				T.Points.push_back(Edge.Points.back());
				T.Heights.push_back(Edge.Heights.back());
				const size_t N = T.Points.size();
				if (N < 2)
				{
					continue;
				}
				// each station's way across: square to the road, and at a carrying-on end along the line between the two roads
				std::vector<Vec2> Across(N);
				for (size_t i = 0; i < N; ++i)
				{
					const Vec2 Dir = (T.Points[std::min(i + 1, N - 1)] - T.Points[i > 0 ? i - 1 : 0]).Normal();
					Across[i] = Vec2(-Dir.Y, Dir.X);
				}
				Vec2 Away;
				for (int32_t End = 0; End < 2; ++End)
				{
					const size_t i = End == 0 ? 0 : N - 1;
					if (CarriesOn(End == 0 ? Edge.StartNode : Edge.EndNode, E, Away))
					{
						const Vec2 Own = End == 0 ? (T.Points[1] - T.Points[0]).Normal() : (T.Points[N - 1] - T.Points[N - 2]).Normal();
						// (the way through the node: this road's way in and the other's way on)
						const Vec2 Through = (End == 0 ? Own - Away : Own + Away).Normal();
						if (Through.SizeSquared() > 0.5)
						{
							const Vec2 Cut(-Through.Y, Through.X);
							const double Square = georoads::Dot(Cut, Across[i]);
							Across[i] = Cut * (1.0 / std::max(0.5, Square));
						}
					}
				}
				T.L.resize(N);
				T.R.resize(N);
				for (size_t i = 0; i < N; ++i)
				{
					T.L[i] = T.Points[i] + Across[i] * Half;
					T.R[i] = T.Points[i] - Across[i] * Half;
				}
				Tubes.push_back(std::move(T));
			}
			// where two tubes or more meet (a junction inside a tunnel, or one road carrying on into another of another width
			// or at a bend): a round piece over the node, as wide as its widest tube, so the corners between them are held
			// (the step between a 4 m and a 7 m Tunnel Aureglia stood open, 2026-11-22; the fork recipes come later)
			struct Disc
			{
				Vec2 At;
				float H = 0.0f;
				std::vector<Vec2> Ring;
			};
			std::vector<Disc> Discs;
			constexpr int32_t Round = 16;
			for (int32_t NodeIndex = 0; NodeIndex < int32_t(Graph.Nodes.size()); ++NodeIndex)
			{
				const georoads::RoadNode& Node = Graph.Nodes[size_t(NodeIndex)];
				int32_t Count = 0, Any = -1;
				double Widest = 0.0;
				for (const int32_t E : Node.Edges)
				{
					if (E >= 0 && E < NumEdges && Shelled(E))
					{
						++Count;
						Widest = std::max(Widest, double(Graph.Edges[size_t(E)].HalfWidth) + TubeMargin);
						Any = E;
					}
				}
				if (Count < 2)
				{
					continue;
				}
				const RoadEdge& Some = Graph.Edges[size_t(Any)];
				Disc D;
				D.At = Node.Position;
				D.H = Some.StartNode == NodeIndex ? Some.Heights.front() : Some.Heights.back();
				for (int32_t k = 0; k < Round; ++k)
				{
					const double A = 6.283185307179586 * k / Round;
					D.Ring.push_back(Node.Position + Vec2(std::cos(A), std::sin(A)) * Widest);
				}
				Discs.push_back(std::move(D));
			}
			// the map of who claims where: (tube, its quad) or (-1 - junction, 0), by 10 m cell
			constexpr double ClaimCell = 1000.0;
			std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Claims;
			auto Claim = [&](const Vec2* Corners, size_t Count, int32_t Who, int32_t Quad)
			{
				double X0 = Corners[0].X, X1 = X0, Y0 = Corners[0].Y, Y1 = Y0;
				for (size_t c = 1; c < Count; ++c)
				{
					X0 = std::min(X0, Corners[c].X);
					X1 = std::max(X1, Corners[c].X);
					Y0 = std::min(Y0, Corners[c].Y);
					Y1 = std::max(Y1, Corners[c].Y);
				}
				for (int32_t X = CellFloor(X0 / ClaimCell); X <= CellFloor(X1 / ClaimCell); ++X)
				{
					for (int32_t Y = CellFloor(Y0 / ClaimCell); Y <= CellFloor(Y1 / ClaimCell); ++Y)
					{
						Claims[CellKey(X, Y)].push_back({ Who, Quad });
					}
				}
			};
			for (int32_t t = 0; t < int32_t(Tubes.size()); ++t)
			{
				const Tube& T = Tubes[size_t(t)];
				for (size_t i = 0; i + 1 < T.Points.size(); ++i)
				{
					const Vec2 C[4] = { T.L[i], T.L[i + 1], T.R[i + 1], T.R[i] };
					Claim(C, 4, t, int32_t(i));
				}
			}
			for (int32_t d = 0; d < int32_t(Discs.size()); ++d)
			{
				Claim(Discs[size_t(d)].Ring.data(), Discs[size_t(d)].Ring.size(), -1 - d, 0);
			}
			auto Inside = [](const Vec2& Q, const Vec2* C, size_t Count)
			{
				bool bIn = false;
				for (size_t a = 0, b = Count - 1; a < Count; b = a++)
				{
					if ((C[a].Y > Q.Y) != (C[b].Y > Q.Y) && Q.X < (C[b].X - C[a].X) * (Q.Y - C[a].Y) / (C[b].Y - C[a].Y) + C[a].X)
					{
						bIn = !bIn;
					}
				}
				return bIn;
			};
			// is a point inside another tube or junction at this level (a road's surface H)?
			auto Claimed = [&](const Vec2& Q, float H, int32_t OwnTube, int32_t OwnDisc)
			{
				const auto Found = Claims.find(CellKey(CellFloor(Q.X / ClaimCell), CellFloor(Q.Y / ClaimCell)));
				if (Found == Claims.end())
				{
					return false;
				}
				for (const std::pair<int32_t, int32_t>& Who : Found->second)
				{
					if (Who.first >= 0)
					{
						if (Who.first == OwnTube)
						{
							continue;
						}
						const Tube& T = Tubes[size_t(Who.first)];
						const size_t i = size_t(Who.second);
						const Vec2 C[4] = { T.L[i], T.L[i + 1], T.R[i + 1], T.R[i] };
						if (!Inside(Q, C, 4))
						{
							continue;
						}
						const Vec2 AB = T.Points[i + 1] - T.Points[i];
						const double Length2 = AB.SizeSquared();
						const double S = Length2 > 1.0 ? std::clamp(georoads::Dot(Q - T.Points[i], AB) / Length2, 0.0, 1.0) : 0.0;
						if (OneLevel(geoground::LerpF(T.Heights[i], T.Heights[i + 1], float(S)) - H))
						{
							return true;
						}
					}
					else
					{
						const int32_t d = -1 - Who.first;
						const Disc& D = Discs[size_t(d)];
						if (d != OwnDisc && Inside(Q, D.Ring.data(), D.Ring.size()) && OneLevel(D.H - H))
						{
							return true;
						}
					}
				}
				return false;
			};
			// is a point on an open road's tarmac at this level: the road comes in there
			auto OpenAt = [&](const Vec2& Q, float H)
			{
				bool bOpen = false;
				Near(Q, [&](const Piece& Other, double Distance, float Surface)
				{
					bOpen = bOpen || (!Shelled(Other.Edge) && Distance < Other.Half && Surface > H - OpenBelow && Surface < H + OpenAbove);
				});
				return bOpen;
			};
			// how far in from a tube's tarmac edge a point is, by its quad i (negative outside the tarmac), and its surface there
			auto Depth = [&](const Tube& T, size_t i, const Vec2& Q, float& OutH)
			{
				const Vec2 AB = T.Points[i + 1] - T.Points[i];
				const double Length2 = AB.SizeSquared();
				const double S = Length2 > 1.0 ? std::clamp(georoads::Dot(Q - T.Points[i], AB) / Length2, 0.0, 1.0) : 0.0;
				OutH = geoground::LerpF(T.Heights[i], T.Heights[i + 1], float(S));
				return double(Graph.Edges[size_t(T.Edge)].HalfWidth) - georoads::Distance(T.Points[i] + AB * S, Q);
			};
			// two roads side by side a wall apart in height but not a level apart (room::Stacked's Impossible: "alongside,
			// levels apart" in the census) share one wall, on the line halfway between their edges: a point within both
			// tubes is the one's it lies deeper inside. Is a point another such tube's rather than this one's (OwnDepth: how
			// deep it is in this one)? Only in the margin outside a road's tarmac: the line never comes onto it (a road that
			// passes under this one, 4-5 m down, is no road beside it, and pulled its walls in over the lanes, 2026-11-22; and
			// 20 cm short of it, where the edge read off the road's points a metre apart and off its 4 m stations differ).
			// OutLow: the lowest road of those it is in, for the foot of the wall
			auto Taken = [&](const Vec2& Q, float H, int32_t OwnTube, double OwnDepth, float* OutLow)
			{
				bool bTaken = false;
				if (OwnDepth >= -20.0 && !OutLow)
				{
					return false;
				}
				const auto Found = Claims.find(CellKey(CellFloor(Q.X / ClaimCell), CellFloor(Q.Y / ClaimCell)));
				if (Found == Claims.end())
				{
					return false;
				}
				for (const std::pair<int32_t, int32_t>& Who : Found->second)
				{
					if (Who.first < 0 || Who.first == OwnTube)
					{
						continue;
					}
					const Tube& U = Tubes[size_t(Who.first)];
					const size_t i = size_t(Who.second);
					const Vec2 C[4] = { U.L[i], U.L[i + 1], U.R[i + 1], U.R[i] };
					if (!Inside(Q, C, 4))
					{
						continue;
					}
					float HU = 0.0f;
					const double DU = Depth(U, i, Q, HU);
					if (georoads::room::Stacked(HU - H) != georoads::room::Space::Impossible)
					{
						continue;
					}
					if (OutLow)
					{
						*OutLow = std::min(*OutLow, HU);
					}
					bTaken = bTaken || DU > OwnDepth;
				}
				return bTaken;
			};
			// is a point (of a floor at Z) over another tube that is lower, but by less than a level apart (room::Stacked not
			// OverAnother)? That is the lower tube's space, under its roof: a floor there cut through the lower tube's roof
			// where the roof slopes up from under the higher road, a dark wedge in it (Rocher Albert Ier under Cathedrale,
			// the ring under its ramp, 2026-11-22)
			auto OverTube = [&](const Vec2& Q, float Z, float H, int32_t OwnTube)
			{
				const auto Found = Claims.find(CellKey(CellFloor(Q.X / ClaimCell), CellFloor(Q.Y / ClaimCell)));
				if (Found == Claims.end())
				{
					return false;
				}
				for (const std::pair<int32_t, int32_t>& Who : Found->second)
				{
					if (Who.first < 0 || Who.first == OwnTube)
					{
						continue;
					}
					const Tube& U = Tubes[size_t(Who.first)];
					const size_t i = size_t(Who.second);
					const Vec2 C[4] = { U.L[i], U.L[i + 1], U.R[i + 1], U.R[i] };
					float HU = 0.0f;
					if (Inside(Q, C, 4) && (Depth(U, i, Q, HU), HU < Z - 3.0f)
						&& georoads::room::Stacked(HU - H) != georoads::room::Space::OverAnother)
					{
						return true;
					}
				}
				return false;
			};
			// a wall: FootAt(S, W, H, Top) gives where it stands at S (0..1 along it), the road's surface beside it and its top,
			// or false where it has no foot. It is built only where just outside it (Out) is nobody's at its level; where that
			// changes along it, the place is found to a centimetre or so, so two walls meet
			auto Wall = [&](const auto& FootAt, double Length, const Vec2& Out, int32_t OwnTube, int32_t OwnDisc, int32_t Own)
			{
				if (Length < 1.0)
				{
					return;
				}
				auto Needed = [&](double S)
				{
					Vec2 W;
					float H = 0.0f, Top = 0.0f;
					if (!FootAt(S, W, H, Top))
					{
						return false;
					}
					const Vec2 Q = W + Out * 5.0;
					return !Claimed(Q, H, OwnTube, OwnDisc) && !OpenAt(Q, H);
				};
				const int32_t Samples = std::max(1, static_cast<int32_t>(std::ceil(Length / 50.0)));
				std::vector<std::pair<double, double>> Runs;
				bool bWas = Needed(0.0);
				double From = 0.0;
				for (int32_t k = 1; k <= Samples; ++k)
				{
					const double S = double(k) / Samples;
					const bool bNow = Needed(S);
					if (bNow != bWas)
					{
						double Lo = double(k - 1) / Samples, Hi = S;
						for (int32_t Halve = 0; Halve < 6; ++Halve)
						{
							const double Mid = 0.5 * (Lo + Hi);
							(Needed(Mid) == bWas ? Lo : Hi) = Mid;
						}
						const double Cut = 0.5 * (Lo + Hi);
						if (bWas)
						{
							Runs.push_back({ From, Cut });
						}
						From = Cut;
						bWas = bNow;
						++WallsMet;
					}
				}
				if (bWas)
				{
					Runs.push_back({ From, 1.0 });
				}
				const Vec3f Normal(float(Out.X), float(Out.Y), 0.0f);
				for (const std::pair<double, double>& Run : Runs)
				{
					// (in pieces a metre long at most: one that cannot be built leaves no more than that out)
					const int32_t Pieces = std::max(1, static_cast<int32_t>(std::ceil((Run.second - Run.first) * Length / 100.0)));
					for (int32_t p = 0; p < Pieces; ++p)
					{
						const double S0 = Run.first + (Run.second - Run.first) * p / Pieces;
						const double S1 = Run.first + (Run.second - Run.first) * (p + 1) / Pieces;
						Vec2 W0, W1;
						float H0 = 0.0f, H1 = 0.0f, Top0 = 0.0f, Top1 = 0.0f;
						if (!FootAt(S0, W0, H0, Top0) || !FootAt(S1, W1, H1, Top1) || georoads::Distance(W0, W1) < 1.0)
						{
							continue;
						}
						// (where it stops because it meets another tube, on a little past the cut: two walls that meet at an angle
						// each stopped a few centimetres short of the other, a slit at the corner, 2026-11-22)
						const Vec2 Along = (W1 - W0).Normal();
						if (p == 0 && Run.first > 0.0)
						{
							W0 = W0 - Along * 15.0;
						}
						if (p + 1 == Pieces && Run.second < 1.0)
						{
							W1 = W1 + Along * 15.0;
						}
						// (its foot down to the lowest road beside it: a shared wall closes the higher road's side too)
						float Low0 = H0, Low1 = H1;
						if (OwnTube >= 0)
						{
							Taken(W0 + Out * 5.0, H0, OwnTube, -1.0e9, &Low0);
							Taken(W1 + Out * 5.0, H1, OwnTube, -1.0e9, &Low1);
						}
						Vec3f A0 = P3(W0, Low0 - FloorSheet - FloorBelow), B0 = P3(W1, Low1 - FloorSheet - FloorBelow);
						bool bBuilt = PutQuad(A0, B0, P3(W1, Top1), P3(W0, Top0), Normal, Own);
						// (where the road beside is under it, the foot cannot go down through its space: from its own floor)
						if (!bBuilt && (Low0 < H0 || Low1 < H1))
						{
							A0 = P3(W0, H0 - FloorSheet - FloorBelow);
							B0 = P3(W1, H1 - FloorSheet - FloorBelow);
							bBuilt = PutQuad(A0, B0, P3(W1, Top1), P3(W0, Top0), Normal, Own);
						}
						// (and still not: in bands half a metre high, each built if it is clear, so only what stands in a road's
						// space is left out: a wall refused whole for its lowest metre left a slit over the road beside, 2026-11-22)
						if (!bBuilt)
						{
							const int32_t Bands = std::max(1, static_cast<int32_t>(std::ceil(std::max(Top0 - A0.Z, Top1 - B0.Z) / 50.0f)));
							for (int32_t b = 0; b < Bands && Bands > 1; ++b)
							{
								const float F0 = float(b) / Bands, F1 = float(b + 1) / Bands;
								bBuilt = PutQuad(P3(W0, geoground::LerpF(A0.Z, Top0, F0)), P3(W1, geoground::LerpF(B0.Z, Top1, F0)),
									P3(W1, geoground::LerpF(B0.Z, Top1, F1)), P3(W0, geoground::LerpF(A0.Z, Top0, F1)), Normal, Own) || bBuilt;
							}
						}
						if (bBuilt)
						{
							WallLength += georoads::Distance(W0, W1) / 100.0;
						}
					}
				}
				Openings += Runs.empty() ? 1 : 0;
			};

			// --- 2. each tube: its roof and floor over its whole outline, its walls where they are needed, its lamps ---
			for (int32_t t = 0; t < int32_t(Tubes.size()); ++t)
			{
				Tube& T = Tubes[size_t(t)];
				const int32_t E = T.Edge;
				const std::vector<Vec2>& Points = T.Points;
				const std::vector<Vec2>& L = T.L;
				const std::vector<Vec2>& R = T.R;
				const std::vector<float>& Heights = T.Heights;
				const size_t N = Points.size();
				// the roof, read at Across points from L to R at each station: each under any road over it. (At three, the edge
				// held under a road beside and higher, the middle not, and the roof went straight between them, up through
				// that road's tarmac: a dark wedge of its underside in the roof, Rocher Albert Ier under Cathedrale, 2026-11-22)
				constexpr int32_t Across = 8;
				std::vector<std::vector<float>> Roofs(Across + 1, std::vector<float>(N));
				for (int32_t j = 0; j <= Across; ++j)
				{
					for (size_t i = 0; i < N; ++i)
					{
						Roofs[size_t(j)][i] = RoofAt(L[i] + (R[i] - L[i]) * (double(j) / Across), Heights[i]);
					}
				}
				const std::vector<float>& RoofL = Roofs[0];
				const std::vector<float>& RoofM = Roofs[Across / 2];
				const std::vector<float>& RoofR = Roofs[Across];
				// a mouth (the recipe for an end that opens onto open roads): the tube stops on one line across, at the last
				// station where its whole roof is clear of the open roads leaving that mouth, instead of its roof being left out triangle by triangle where the
				// open roads leaving the mouth climb into it (a sawtooth edge with sky between, Bretelle Ostende's mouth by
				// the Larvotto, 2026-11-25). At most MouthTrim back from the end; GEODRIVE_MOUTHTRIM=0 = as before.
				size_t SpanFrom = 0, SpanTo = N > 0 ? N - 1 : 0;
				{
					const char* TrimEnv = std::getenv("GEODRIVE_MOUTHTRIM");
					const bool bTrim = !(TrimEnv && TrimEnv[0] == '0');
					constexpr double MouthTrim = 2000.0;
					std::vector<int32_t> MouthRoads;	// (the open roads leaving the mouth being looked at)
					auto SpanClear = [&](size_t i)
					{
						bool bClear = true;
						RoofLevel = 0.5f * (Heights[i] + Heights[i + 1]);
						for (int32_t j = 0; j < Across && bClear; ++j)
						{
							const double J0 = double(j) / Across, J1 = double(j + 1) / Across;
							const Vec3f A = P3(L[i] + (R[i] - L[i]) * J0, Roofs[size_t(j)][i]), B = P3(L[i] + (R[i] - L[i]) * J1, Roofs[size_t(j + 1)][i]);
							const Vec3f C = P3(L[i + 1] + (R[i + 1] - L[i + 1]) * J1, Roofs[size_t(j + 1)][i + 1]), D = P3(L[i + 1] + (R[i + 1] - L[i + 1]) * J0, Roofs[size_t(j)][i + 1]);
							for (const std::array<Vec3f, 3>& Tri : { std::array<Vec3f, 3>{ A, B, C }, std::array<Vec3f, 3>{ A, C, D } })
							{
								const Vec3f Mid = (Tri[0] + Tri[1] + Tri[2]) * (1.0f / 3.0f);
								for (const Vec3f& P : { Mid, Mid + (Tri[0] - Mid) * 0.8f, Mid + (Tri[1] - Mid) * 0.8f, Mid + (Tri[2] - Mid) * 0.8f })
								{
									bClear = bClear && !(InSpace(P, E) && std::find(MouthRoads.begin(), MouthRoads.end(), Hit) != MouthRoads.end());
								}
							}
						}
						RoofLevel = -1.0e9f;
						return bClear;
					};
					// (a span another tube at its level stands beside is not cut: its walls are that tube's side too, and cut
					// back they left the tube beside open to the ground, Tunnel Aureglia and Fontvieille, 2026-11-25)
					auto SpanShared = [&](size_t i)
					{
						for (const double S : { 0.0, 0.5, 1.0 })
						{
							for (int32_t Side = 0; Side < 2; ++Side)
							{
								const Vec2 A = Side == 0 ? L[i] : R[i], B = Side == 0 ? L[i + 1] : R[i + 1];
								const Vec2 Mid = Points[i] + (Points[i + 1] - Points[i]) * S;
								const Vec2 Edge = A + (B - A) * S;
								const Vec2 Out = Edge + (Edge - Mid).Normal() * 50.0;
								float Hx = 0.0f;
								const double D = Depth(T, i, Out, Hx);
								if (Taken(Out, Hx, t, D, nullptr))
								{
									return true;
								}
							}
						}
						// (and only where the ground beside it is under the tube's top: a span in the hill keeps its walls,
						// they hold the hillside back from the road)
						for (int32_t Side = 0; Side < 2; ++Side)
						{
							const Vec2 Edge = Side == 0 ? (L[i] + L[i + 1]) * 0.5 : (R[i] + R[i + 1]) * 0.5;
							if (GroundHeight(Edge) > 0.5f * (Heights[i] + Heights[i + 1]) + TubeHeight)
							{
								return true;
							}
						}
						return false;
					};
					for (int32_t End = 0; End < 2 && bTrim && N >= 2; ++End)
					{
						const int32_t Node = End == 0 ? Graph.Edges[size_t(E)].StartNode : Graph.Edges[size_t(E)].EndNode;
						MouthRoads.clear();
						if (Node >= 0)
						{
							for (const int32_t O : Graph.Nodes[size_t(Node)].Edges)
							{
								if (O != E && O >= 0 && O < NumEdges && !Shelled(O))
								{
									MouthRoads.push_back(O);
								}
							}
						}
						if (MouthRoads.empty())
						{
							continue;
						}
						double Back = 0.0;
						if (End == 0)
						{
							while (SpanFrom + 1 < SpanTo && Back < MouthTrim && !SpanClear(SpanFrom) && !SpanShared(SpanFrom))
							{
								Back += georoads::Distance(Points[SpanFrom], Points[SpanFrom + 1]);
								++SpanFrom;
							}
						}
						else
						{
							while (SpanTo > SpanFrom + 1 && Back < MouthTrim && !SpanClear(SpanTo - 1) && !SpanShared(SpanTo - 1))
							{
								Back += georoads::Distance(Points[SpanTo - 1], Points[SpanTo]);
								--SpanTo;
							}
						}
						MouthsTrimmed += Back > 0.0 ? 1 : 0;
						MouthTrimmed += Back / 100.0;
					}
				}
				T.Roofs = Roofs;
				T.RoofL = RoofL;
				T.RoofM = RoofM;
				T.RoofR = RoofR;
				for (size_t i = 0; i + 1 < N; ++i)
				{
					if (georoads::Distance(Points[i], Points[i + 1]) < 1.0 || i < SpanFrom || i >= SpanTo)
					{
						continue;
					}
					const float F0 = Heights[i] - FloorSheet, F1 = Heights[i + 1] - FloorSheet;
					// the roof and the floor, in strips from L to R
					for (int32_t j = 0; j < Across; ++j)
					{
						const double J0 = double(j) / Across, J1 = double(j + 1) / Across;
						const std::array<Vec3f, 4> Q = { P3(L[i] + (R[i] - L[i]) * J0, Roofs[size_t(j)][i]), P3(L[i] + (R[i] - L[i]) * J1, Roofs[size_t(j + 1)][i]),
							P3(L[i + 1] + (R[i + 1] - L[i + 1]) * J1, Roofs[size_t(j + 1)][i + 1]), P3(L[i + 1] + (R[i + 1] - L[i + 1]) * J0, Roofs[size_t(j)][i + 1]) };
						RoofLevel = 0.5f * (Heights[i] + Heights[i + 1]);
						Put(Q[0], Q[1], Q[2], Down, E);
						Put(Q[0], Q[2], Q[3], Down, E);
						RoofLevel = -1.0e9f;
						RoofArea += georoads::Distance(Vec2(Q[0].X, Q[0].Y), Vec2(Q[1].X, Q[1].Y)) * georoads::Distance(Points[i], Points[i + 1]) / 1.0e4;
						const Vec3f F[4] = { Vec3f(Q[0].X, Q[0].Y, F0), Vec3f(Q[1].X, Q[1].Y, F0), Vec3f(Q[2].X, Q[2].Y, F1), Vec3f(Q[3].X, Q[3].Y, F1) };
						// (the floor only on this road's side of a wall it shares: over there it hung in the air over the other)
						for (const std::array<int32_t, 3>& Tri : { std::array<int32_t, 3>{ 0, 1, 2 }, std::array<int32_t, 3>{ 0, 2, 3 } })
						{
							const Vec3f Mid = (F[Tri[0]] + F[Tri[1]] + F[Tri[2]]) * (1.0f / 3.0f);
							float Hx = 0.0f;
							const double D = Depth(T, i, Vec2(Mid.X, Mid.Y), Hx);
							if (!Taken(Vec2(Mid.X, Mid.Y), Hx, t, D, nullptr) && !OverTube(Vec2(Mid.X, Mid.Y), Mid.Z, Hx, t))
							{
								Put(F[Tri[0]], F[Tri[1]], F[Tri[2]], Up, E);
							}
						}
					}
					// the walls, each side, outward
					for (int32_t Side = 0; Side < 2; ++Side)
					{
						const Vec2 A = Side == 0 ? L[i] : R[i], B = Side == 0 ? L[i + 1] : R[i + 1];
						const Vec2 Along = (B - A).Normal();
						Vec2 Out(-Along.Y, Along.X);
						if (georoads::Dot(Out, A - Points[i]) < 0.0)
						{
							Out = Out * -1.0;
						}
						const float TopA = Side == 0 ? RoofL[i] : RoofR[i], TopB = Side == 0 ? RoofL[i + 1] : RoofR[i + 1];
						// (on its edge; where its edge is another road's beside it at another height, on the line it shares with
						// that road, found from the middle out)
						auto FootAt = [&](double S, Vec2& W, float& H, float& Top)
						{
							const Vec2 Edge = A + (B - A) * S, Mid = Points[i] + (Points[i + 1] - Points[i]) * S;
							H = geoground::LerpF(Heights[i], Heights[i + 1], float(S));
							float Hx = 0.0f;
							if (!Taken(Edge, H, t, Depth(T, i, Edge, Hx), nullptr))
							{
								W = Edge;
								Top = geoground::LerpF(TopA, TopB, float(S));
								return true;
							}
							if (Taken(Mid, H, t, Depth(T, i, Mid, Hx), nullptr))
							{
								return false;
							}
							Vec2 In = Mid, Over = Edge;
							for (int32_t Halve = 0; Halve < 7; ++Halve)
							{
								const Vec2 M = (In + Over) * 0.5;
								(Taken(M, H, t, Depth(T, i, M, Hx), nullptr) ? Over : In) = M;
							}
							W = In;
							// (a little into the roof, so no slit shows between the two where the roof's strip is bent)
							Top = RoofAt(W, H) + 20.0f;
							return true;
						};
						Wall(FootAt, georoads::Distance(A, B), Out, t, -1, E);
					}
				}
				// a dead end (the recipe for an end where nothing carries on: a road that stops inside the hill): a wall
				// across it, so it does not stand open into the rock (Tunnel Rainier III, 2026-11-22)
				for (int32_t End = 0; End < 2; ++End)
				{
					const int32_t Node = End == 0 ? Graph.Edges[size_t(E)].StartNode : Graph.Edges[size_t(E)].EndNode;
					if (Node < 0 || Graph.Nodes[size_t(Node)].Edges.size() != 1)
					{
						continue;
					}
					const size_t i = End == 0 ? 0 : N - 1;
					const Vec2 Way = End == 0 ? (Points[0] - Points[1]).Normal() : (Points[N - 1] - Points[N - 2]).Normal();
					auto FootAt = [&](double S, Vec2& W, float& H, float& Top)
					{
						W = L[i] + (R[i] - L[i]) * S;
						H = Heights[i];
						Top = S < 0.5 ? geoground::LerpF(RoofL[i], RoofM[i], float(S * 2.0)) : geoground::LerpF(RoofM[i], RoofR[i], float(S * 2.0 - 1.0));
						return true;
					};
					Wall(FootAt, georoads::Distance(L[i], R[i]), Way, t, -1, E);
				}
				// its lamps: evenly along it, under the roof over its middle
				{
					std::vector<double> Walked(N, 0.0);
					for (size_t i = 1; i < N; ++i)
					{
						Walked[i] = Walked[i - 1] + georoads::Distance(Points[i - 1], Points[i]);
					}
					const double Length = Walked.back();
					const int32_t Count = std::max(1, static_cast<int32_t>(std::lround(Length / LampStep)));
					size_t i = 0;
					for (int32_t k = 0; k < Count && Length > 100.0; ++k)
					{
						const double At = Length * (k + 0.5) / Count;
						while (i + 2 < N && Walked[i + 1] < At)
						{
							++i;
						}
						const double Span = Walked[i + 1] - Walked[i];
						if (Span < 1.0)
						{
							continue;
						}
						const float S = float(std::clamp((At - Walked[i]) / Span, 0.0, 1.0));
						const Vec2 Dir = (Points[i + 1] - Points[i]).Normal();
						const Vec2 Side(-Dir.Y, Dir.X);
						const Vec2 Where = Points[i] + (Points[i + 1] - Points[i]) * double(S);
						const float Roof = geoground::LerpF(RoofM[i], RoofM[i + 1], S);
						const Vec2 LL = Dir * (LampLength * 0.5), W = Side * (LampWidth * 0.5);
						const float Low = Roof - LampThick;
						const size_t First = Mesh.Positions.size();
						const Vec2 C[4] = { Where - LL - W, Where + LL - W, Where + LL + W, Where - LL + W };
						Mesh.AddTriangle(P3(C[0], Low), P3(C[1], Low), P3(C[2], Low), Down, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
						Mesh.AddTriangle(P3(C[0], Low), P3(C[2], Low), P3(C[3], Low), Down, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
						if (OutLampCorners)
						{
							OutLampCorners->push_back({ First, Mesh.Positions.size() });
						}
						if (OutLamps)
						{
							OutLamps->push_back(P3(Where, Roof - LampDrop));
						}
						++Lamps;
					}
				}
				++Roads;
				++Shells;
			}
			// --- 3. each junction inside a tunnel: its round roof and floor, its wall where no tube or road carries on ---
			for (int32_t d = 0; d < int32_t(Discs.size()); ++d)
			{
				const Disc& D = Discs[size_t(d)];
				const Vec3f MidRoof = P3(D.At, RoofAt(D.At, D.H)), MidFloor = P3(D.At, D.H - FloorSheet);
				for (int32_t k = 0; k < Round; ++k)
				{
					const Vec2 P0 = D.Ring[size_t(k)], P1 = D.Ring[size_t((k + 1) % Round)];
					const float Roof0 = RoofAt(P0, D.H), Roof1 = RoofAt(P1, D.H);
					RoofLevel = D.H;
					Put(MidRoof, P3(P1, Roof1), P3(P0, Roof0), Down, -1);
					RoofLevel = -1.0e9f;
					Put(MidFloor, P3(P0, D.H - FloorSheet), P3(P1, D.H - FloorSheet), Up, -1);
					const Vec2 Out = ((P0 + P1) * 0.5 - D.At).Normal();
					auto FootAt = [&](double S, Vec2& W, float& H, float& Top)
					{
						W = P0 + (P1 - P0) * S;
						H = D.H;
						Top = geoground::LerpF(Roof0, Roof1, float(S));
						return true;
					};
					Wall(FootAt, georoads::Distance(P0, P1), Out, -1, d, -1);
				}
			}
			// --- the leak scan, a readout (the owner, 2026-11-22: "scan and see"): from inside every tube, sight lines every way;
			// one that gets to a place no tube holds (beside it, over its roof, under its floor) before it meets a piece of
			// shell or a road is a leak, unless that place is over an open road the tube comes out onto (a mouth). Lists the
			// leaks by place; changes nothing. ---
			if (Log)
			{
				// the shell's triangles by 2 m cell
				constexpr double TriCell = 200.0;
				std::unordered_map<uint64_t, std::vector<int32_t>> TriGrid;
				for (int32_t k = 0; k < int32_t(Shell.size()); ++k)
				{
					const ShellTriangle& T = Shell[size_t(k)];
					const double X0 = std::min({ T.A.X, T.B.X, T.C.X }), X1 = std::max({ T.A.X, T.B.X, T.C.X });
					const double Y0 = std::min({ T.A.Y, T.B.Y, T.C.Y }), Y1 = std::max({ T.A.Y, T.B.Y, T.C.Y });
					for (int32_t X = CellFloor(X0 / TriCell); X <= CellFloor(X1 / TriCell); ++X)
					{
						for (int32_t Y = CellFloor(Y0 / TriCell); Y <= CellFloor(Y1 / TriCell); ++Y)
						{
							TriGrid[CellKey(X, Y)].push_back(k);
						}
					}
				}
				// how far along a sight line (from O, unit D) to the first piece of shell, up to Reach
				auto FirstHit = [&](const Vec3f& O, const Vec3f& D, double Reach)
				{
					double Best = Reach;
					std::vector<uint64_t> Seen;
					for (double S = 0.0; S <= Reach + TriCell && S <= Best + TriCell; S += TriCell * 0.5)
					{
						const double X = O.X + D.X * S, Y = O.Y + D.Y * S;
						// (the cells round it too: a line that cuts the corner of a cell between two steps missed what was in it)
						for (int32_t CX = CellFloor(X / TriCell) - 1; CX <= CellFloor(X / TriCell) + 1; ++CX)
						for (int32_t CY = CellFloor(Y / TriCell) - 1; CY <= CellFloor(Y / TriCell) + 1; ++CY)
						{
						const uint64_t Key = CellKey(CX, CY);
						if (std::find(Seen.begin(), Seen.end(), Key) != Seen.end())
						{
							continue;
						}
						Seen.push_back(Key);
						const auto Found = TriGrid.find(Key);
						if (Found == TriGrid.end())
						{
							continue;
						}
						for (const int32_t k : Found->second)
						{
							const ShellTriangle& T = Shell[size_t(k)];
							const Vec3f E1 = T.B - T.A, E2 = T.C - T.A;
							const Vec3f P(D.Y * E2.Z - D.Z * E2.Y, D.Z * E2.X - D.X * E2.Z, D.X * E2.Y - D.Y * E2.X);
							const double Det = double(E1.X) * P.X + double(E1.Y) * P.Y + double(E1.Z) * P.Z;
							if (std::abs(Det) < 1e-6)
							{
								continue;
							}
							const Vec3f TV = O - T.A;
							const double U = (double(TV.X) * P.X + double(TV.Y) * P.Y + double(TV.Z) * P.Z) / Det;
							if (U < 0.0 || U > 1.0)
							{
								continue;
							}
							const Vec3f QV(TV.Y * E1.Z - TV.Z * E1.Y, TV.Z * E1.X - TV.X * E1.Z, TV.X * E1.Y - TV.Y * E1.X);
							const double V = (double(D.X) * QV.X + double(D.Y) * QV.Y + double(D.Z) * QV.Z) / Det;
							if (V < 0.0 || U + V > 1.0)
							{
								continue;
							}
							const double Along = (double(E2.X) * QV.X + double(E2.Y) * QV.Y + double(E2.Z) * QV.Z) / Det;
							if (Along > 1.0 && Along < Best)
							{
								Best = Along;
							}
						}
						}
					}
					return Best;
				};
				// is a point held: inside a tube or a junction piece, between its floor and its roof?
				auto Held = [&](const Vec3f& P)
				{
					const Vec2 Q(P.X, P.Y);
					const auto Found = Claims.find(CellKey(CellFloor(Q.X / ClaimCell), CellFloor(Q.Y / ClaimCell)));
					if (Found == Claims.end())
					{
						return false;
					}
					for (const std::pair<int32_t, int32_t>& Who : Found->second)
					{
						float H = 0.0f, Roof = 0.0f;
						if (Who.first >= 0)
						{
							const Tube& U = Tubes[size_t(Who.first)];
							const size_t i = size_t(Who.second);
							const Vec2 C[4] = { U.L[i], U.L[i + 1], U.R[i + 1], U.R[i] };
							if (!Inside(Q, C, 4) || U.Roofs.empty() || U.Roofs[0].size() != U.Points.size())
							{
								continue;
							}
							// (the roof as built: across from the middle to the side the point is on, along between the stations)
							const double Out = double(Graph.Edges[size_t(U.Edge)].HalfWidth) + TubeMargin - Depth(U, i, Q, H) - TubeMargin;
							const Vec2 AB = U.Points[i + 1] - U.Points[i];
							const double Length2 = AB.SizeSquared();
							const float S = float(Length2 > 1.0 ? std::clamp(georoads::Dot(Q - U.Points[i], AB) / Length2, 0.0, 1.0) : 0.0);
							const bool bLeft = georoads::Dot(Q - (U.Points[i] + AB * double(S)), U.L[i] - U.Points[i]) > 0.0;
							const double Off = std::clamp(Out / (double(Graph.Edges[size_t(U.Edge)].HalfWidth) + TubeMargin), 0.0, 1.0);
							const double J = (bLeft ? 0.5 - 0.5 * Off : 0.5 + 0.5 * Off) * double(U.Roofs.size() - 1);
							const size_t J0 = std::min(size_t(J), U.Roofs.size() - 2);
							const float F = float(J - double(J0));
							Roof = geoground::LerpF(geoground::LerpF(U.Roofs[J0][i], U.Roofs[J0][i + 1], S), geoground::LerpF(U.Roofs[J0 + 1][i], U.Roofs[J0 + 1][i + 1], S), F);
						}
						else
						{
							const Disc& D = Discs[size_t(-1 - Who.first)];
							if (!Inside(Q, D.Ring.data(), D.Ring.size()))
							{
								continue;
							}
							H = D.H;
							Roof = RoofAt(Q, H);
						}
						if (P.Z > H - FloorSheet - FloorBelow - 30.0f && P.Z < Roof + 30.0f)
						{
							return true;
						}
					}
					return false;
				};
				// is a point a road's: under its surface on its tarmac (the sight line meets the road), or over an open road
				// within a lorry and a little (a mouth: the tube comes out onto it)
				auto RoadAt = [&](const Vec3f& P, bool& bMouth)
				{
					bool bUnder = false;
					bMouth = false;
					Near(Vec2(P.X, P.Y), [&](const Piece& Other, double Distance, float Surface)
					{
						bUnder = bUnder || (Distance < Other.Half && P.Z < Surface);
						bMouth = bMouth || (!Shelled(Other.Edge) && Distance < Other.Half + 300.0 && P.Z > Surface - 100.0f
							&& P.Z < Surface + georoads::room::Vehicle + 300.0f);
					});
					return bUnder;
				};
				struct Leak
				{
					int32_t Tube = -1, Count = 0, Over = 0, Beside = 0, Under = 0;
					Vec3f At, From, Way;
				};
				std::unordered_map<uint64_t, Leak> Leaks;
				int32_t Rays = 0, Leaking = 0;
				constexpr double Reach = 4000.0, Step = 50.0;
				for (int32_t t = 0; t < int32_t(Tubes.size()); ++t)
				{
					const Tube& T = Tubes[size_t(t)];
					for (size_t i = 0; i + 1 < T.Points.size(); ++i)
					{
						const Vec2 Mid = (T.Points[i] + T.Points[i + 1]) * 0.5;
						const float H = 0.5f * (T.Heights[i] + T.Heights[i + 1]);
						const Vec3f O = P3(Mid, H + 200.0f);
						for (int32_t a = 0; a < 12; ++a)
						{
							for (const float Rise : { -0.15f, 0.2f, 0.6f })
							{
								const double Angle = 6.283185307179586 * a / 12;
								Vec3f D(float(std::cos(Angle)), float(std::sin(Angle)), Rise);
								D = D * (1.0f / std::sqrt(D.X * D.X + D.Y * D.Y + D.Z * D.Z));
								++Rays;
								const double Hit = FirstHit(O, D, Reach);
								for (double S = Step; S < Hit - 20.0; S += Step)
								{
									const Vec3f P = O + D * float(S);
									bool bMouth = false;
									if (RoadAt(P, bMouth))
									{
										break;
									}
									if (bMouth || Held(P))
									{
										if (bMouth)
										{
											break;
										}
										continue;
									}
									++Leaking;
									const uint64_t Key = CellKey(CellFloor(P.X / 2000.0), CellFloor(P.Y / 2000.0)) * 1000003ull + uint64_t(t);
									Leak& L = Leaks[Key];
									if (L.Tube < 0)
									{
										L.Tube = t;
										L.At = P;
										L.From = O;
										L.Way = D;
									}
									++L.Count;
									// (over its roof, under its floor, or out to the side)
									const float Roof = RoofAt(Vec2(P.X, P.Y), H);
									(P.Z > Roof ? L.Over : P.Z < H - FloorSheet ? L.Under : L.Beside) += 1;
									break;
								}
							}
						}
					}
				}
				std::vector<const Leak*> Sorted;
				for (const auto& Entry : Leaks)
				{
					Sorted.push_back(&Entry.second);
				}
				std::sort(Sorted.begin(), Sorted.end(), [](const Leak* A, const Leak* B)
				{
					return A->Count != B->Count ? A->Count > B->Count : (A->At.X != B->At.X ? A->At.X < B->At.X : A->At.Y < B->At.Y);
				});
				std::string Where;
				for (size_t k = 0; k < Sorted.size() && k < 20; ++k)
				{
					const Leak& L = *Sorted[k];
					const RoadEdge& R = Graph.Edges[size_t(Tubes[size_t(L.Tube)].Edge)];
					Where += georoads::Format("%s%s (%s) out at x %.0f y %.0f m, %.1f m up: %d (%d over the roof, %d beside, %d under the floor; from x %.1f y %.1f %.1f m up, way %.2f %.2f %.2f)",
						Where.empty() ? "" : "; ", R.Name.empty() ? "unnamed" : R.Name.c_str(), R.Highway.c_str(), L.At.X / 100.0, L.At.Y / 100.0,
						L.At.Z / 100.0, L.Count, L.Over, L.Beside, L.Under, L.From.X / 100.0, L.From.Y / 100.0, L.From.Z / 100.0, L.Way.X, L.Way.Y, L.Way.Z);
				}
				Log(georoads::Format("[TunnelLeaks] %d sight lines from inside the tubes, %d get out (%d places)%s%s", Rays, Leaking,
					int32_t(Leaks.size()), Where.empty() ? "" : "; the most: ", Where.c_str()));
			}
			if (Log)
			{
				std::vector<const Refusal*> Sorted;
				for (const auto& Entry : Refusals)
				{
					Sorted.push_back(&Entry.second);
				}
				std::sort(Sorted.begin(), Sorted.end(), [](const Refusal* A, const Refusal* B)
				{
					const int32_t NA = A->Walls + A->Roofs + A->Floors, NB = B->Walls + B->Roofs + B->Floors;
					return NA != NB ? NA > NB : (A->At.X != B->At.X ? A->At.X < B->At.X : A->At.Y < B->At.Y);
				});
				auto NameOf = [&Graph](int32_t E)
				{
					if (E < 0)
					{
						return std::string(E == -2 ? "a road under the floor" : "a junction");
					}
					const RoadEdge& R = Graph.Edges[size_t(E)];
					return georoads::Format("%s (%s%s, %.1f m)", R.Name.empty() ? "unnamed" : R.Name.c_str(), R.Highway.c_str(),
						R.bTunnel ? "" : ", open", R.Heights.empty() ? 0.0f : R.Heights[R.Heights.size() / 2] / 100.0f);
				};
				std::string Where;
				for (size_t k = 0; k < Sorted.size() && k < 15; ++k)
				{
					const Refusal& R = *Sorted[k];
					Where += georoads::Format("%s%s in %s x %.0f y %.0f m: %d wall, %d roof, %d floor, %.1f m over it, %.1f m in from its edge",
						Where.empty() ? "" : "; ", NameOf(R.Own).c_str(), NameOf(R.In).c_str(), R.At.X / 100.0, R.At.Y / 100.0,
						R.Walls, R.Roofs, R.Floors, R.Over / 100.0f, R.Inside / 100.0f);
				}
				Log(georoads::Format("[TunnelTubes] %d tubes, %d junction pieces: %d places a wall meets another tube or a road coming in, %d pieces not built (in a road's space)%s%s",
					int32_t(Tubes.size()), int32_t(Discs.size()), WallsMet, Refused, Where.empty() ? "" : "; the most: ", Where.c_str()));
				Log(georoads::Format("[TunnelMouths] %d mouths ended on one line across, %.0f m of tube left off in all", MouthsTrimmed, MouthTrimmed));
			}
		}
		// (the old shells: one per set of joined tunnel roads, its outline filled. Only with GEODRIVE_TUBES=0)
		const decltype(Sets) NoSets;
		for (const auto& Entry : bTubes ? NoSets : Sets)
		{
			// --- 1. the outline: each road swept to its walls, flat across its ends; a round piece where two or more of them
			// meet, so a bend or a fork between them leaves no notch; all merged ---
			PieceGrid Middle;
			Clipper2Lib::Paths64 Bands;
			std::vector<Vec2> Inner;	// (each road's middle and edges at its stations: the roof and floor follow the road between its walls)
			std::unordered_map<int32_t, std::pair<int32_t, double>> AtNode;	// how many of the set meet at a node, and the widest
			for (const int32_t E : Entry.second)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				const double Half = Edge.HalfWidth + TubeMargin;
				std::vector<Vec2> Points;
				std::vector<float> Heights;
				for (size_t i = 0; i + 1 < Edge.Points.size(); ++i)
				{
					const Vec2 A = Edge.Points[i], B = Edge.Points[i + 1];
					const int32_t Steps = std::max(1, static_cast<int32_t>(std::ceil(georoads::Distance(A, B) / StationStep)));
					for (int32_t s = 0; s < Steps; ++s)
					{
						const double T = double(s) / Steps;
						Points.push_back(A + (B - A) * T);
						Heights.push_back(geoground::LerpF(Edge.Heights[i], Edge.Heights[i + 1], float(T)));
					}
				}
				Points.push_back(Edge.Points.back());
				Heights.push_back(Edge.Heights.back());

				// the roof over each station: under the lowest ground over the road and its two walls
				std::vector<float> Roofs(Points.size());
				for (size_t i = 0; i < Points.size(); ++i)
				{
					const Vec2 Dir = (Points[std::min(i + 1, Points.size() - 1)] - Points[i > 0 ? i - 1 : 0]).Normal();
					const Vec2 Side(-Dir.Y, Dir.X);
					const float Ground = std::min(GroundHeight(Points[i]), std::min(GroundHeight(Points[i] + Side * Half), GroundHeight(Points[i] - Side * Half)));
					Roofs[i] = std::max(std::min(Heights[i] + TubeHeight, Ground - UnderGround), Heights[i] + MinTube);
					const auto Over = Every.Cells.find(CellKey(CellFloor(Points[i].X / Every.Cell), CellFloor(Points[i].Y / Every.Cell)));
					if (Over != Every.Cells.end())
					{
						for (const int32_t Index : Over->second)
						{
							const Piece& Other = Every.Pieces[size_t(Index)];
							double Distance = 0.0;
							const double T = PieceGrid::Along(Other, Points[i], Distance);
							const float Surface = geoground::LerpF(Other.FloorA, Other.FloorB, float(T));
							// (a road really over this one's middle, a level up: not the road a ramp runs beside and a metre or two
							// under before it joins it, which brought the ramp's roof down to 2.5 m at the join)
							if (Other.Edge != E && Distance < Other.Half && Surface > Heights[i] + RoofLeast + RoofUnder)
							{
								Roofs[i] = std::min(Roofs[i], Surface - RoofUnder);
							}
						}
					}
					Roofs[i] = std::max(Roofs[i], Heights[i] + RoofLeast);
				}
				for (size_t i = 0; i + 1 < Points.size(); ++i)
				{
					if (georoads::Distance(Points[i], Points[i + 1]) < 1.0)
					{
						continue;
					}
					Piece P;
					P.A = Points[i];
					P.B = Points[i + 1];
					P.FloorA = Heights[i];
					P.FloorB = Heights[i + 1];
					P.RoofA = Roofs[i];
					P.RoofB = Roofs[i + 1];
					P.Half = Half;
					Middle.Add(P, Half + Closing + 500.0);
				}
				// its lamps: evenly along it, one at least, under the roof over its middle
				{
					std::vector<double> Walked(Points.size(), 0.0);
					for (size_t i = 1; i < Points.size(); ++i)
					{
						Walked[i] = Walked[i - 1] + georoads::Distance(Points[i - 1], Points[i]);
					}
					const double Length = Walked.back();
					const int32_t Count = std::max(1, static_cast<int32_t>(std::lround(Length / LampStep)));
					size_t i = 0;
					for (int32_t k = 0; k < Count && Length > 100.0; ++k)
					{
						const double At = Length * (k + 0.5) / Count;
						while (i + 2 < Points.size() && Walked[i + 1] < At)
						{
							++i;
						}
						const double Span = Walked[i + 1] - Walked[i];
						if (Span < 1.0)
						{
							continue;
						}
						const float T = float(std::clamp((At - Walked[i]) / Span, 0.0, 1.0));
						const Vec2 Dir = (Points[i + 1] - Points[i]).Normal();
						const Vec2 Across(-Dir.Y, Dir.X);
						const Vec2 Where = Points[i] + (Points[i + 1] - Points[i]) * double(T);
						const float Roof = geoground::LerpF(Roofs[i], Roofs[i + 1], T);
						const Vec2 L = Dir * (LampLength * 0.5), W = Across * (LampWidth * 0.5);
						const float Low = Roof - LampThick, High = Roof - 1.0f;
						const size_t First = Mesh.Positions.size();
						const Vec2 C[4] = { Where - L - W, Where + L - W, Where + L + W, Where - L + W };
						Mesh.AddTriangle(P3(C[0], Low), P3(C[1], Low), P3(C[2], Low), Vec3f(0, 0, -1), Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
						Mesh.AddTriangle(P3(C[0], Low), P3(C[2], Low), P3(C[3], Low), Vec3f(0, 0, -1), Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
						for (int32_t s = 0; s < 4; ++s)
						{
							const Vec2 A = C[s], B = C[(s + 1) % 4];
							const Vec2 Out = ((A + B) * 0.5 - Where).Normal();
							const Vec3f Normal(float(Out.X), float(Out.Y), 0.0f);
							Mesh.AddTriangle(P3(A, Low), P3(B, Low), P3(B, High), Normal, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
							Mesh.AddTriangle(P3(A, Low), P3(B, High), P3(A, High), Normal, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
						}
						if (OutLampCorners)
						{
							OutLampCorners->push_back({ First, Mesh.Positions.size() });
						}
						if (OutLamps)
						{
							OutLamps->push_back(P3(Where, Roof - LampDrop));
						}
						++Lamps;
					}
				}
				// (a tube beside another shell's tube, drawn closer than their widths: one wall between them, on the line that shares
				// the space by their widths, 2026-11-22. Each swept to its full width, the wall of each stood in the other's road and
				// was left out by the check: the Rocher tubes by Monaco's pit entry open to the void on one side, a hole in the roof.
				// Not where they cross, nor one right over the other.)
				std::vector<double> OffL(Points.size(), Half), OffR(Points.size(), Half);
				bool bFitted = false;
				for (size_t i = 0; i < Points.size(); ++i)
				{
					const Vec2 Dir = (Points[std::min(i + 1, Points.size() - 1)] - Points[i > 0 ? i - 1 : 0]).Normal();
					const Vec2 Side(-Dir.Y, Dir.X);
					const auto Near = Every.Cells.find(CellKey(CellFloor(Points[i].X / Every.Cell), CellFloor(Points[i].Y / Every.Cell)));
					if (Near == Every.Cells.end())
					{
						continue;
					}
					for (const int32_t Index : Near->second)
					{
						const Piece& Other = Every.Pieces[size_t(Index)];
						if (!Shelled(Other.Edge) || Root(Other.Edge) == Entry.first)
						{
							continue;
						}
						double D = 0.0;
						const double T = PieceGrid::Along(Other, Points[i], D);
						const double OtherHalf = Other.Half + TubeMargin;
						const Vec2 OtherDir = (Other.B - Other.A).Normal();
						if (D >= Half + OtherHalf || std::abs(georoads::Dot(Dir, OtherDir)) < 0.8)
						{
							continue;
						}
						const float Surface = geoground::LerpF(Other.FloorA, Other.FloorB, float(T));
						// (only a tube at another height: one level with this is a road that joins or forks, and comes in through an
						// opening as it always did. Squeezed against those as well, every junction's round piece was left standing in
						// the road as a drum of wall panels: "weird circles", the owner, the same day)
						// (nor one a level up or down: room::Stacked says OverAnother, the lower one's roof fits under the upper road, they are one
						// over the other however the map draws them. A small tunnel 8 m over the Aureglia roundabout squeezed its walls
						// into the ring)
						if (georoads::room::Stacked(Surface - Heights[i]) != georoads::room::Space::Impossible || D < 150.0)
						{
							continue;
						}
						const double Beside = georoads::Dot(Other.A + (Other.B - Other.A) * T - Points[i], Side);
						if (std::abs(Beside) < 0.5 * D)
						{
							continue;	// (ahead or behind, not beside)
						}
						// (and only a wall that stays out of this road's own lanes: a ramp climbing away right beside its road, their
						// tarmac mostly one over the other, has no room for a wall between. Bretelle Ostende beside Boulevard du Larvotto:
						// the shared wall stood in the boulevard)
						// (nor within 80 m of a junction the two share: there one is leaving the other, not running beside it)
						bool bLeaving = false;
						for (const int32_t Node : { Edge.StartNode, Edge.EndNode })
						{
							const RoadEdge& Road = Graph.Edges[size_t(Other.Edge)];
							bLeaving = bLeaving || (Node >= 0 && (Node == Road.StartNode || Node == Road.EndNode)
								&& georoads::Distance(Graph.Nodes[size_t(Node)].Position, Points[i]) < 8000.0);
						}
						if (bLeaving)
						{
							continue;
						}
						const double Shared = D * Half / (Half + OtherHalf);
						if (Shared < 0.7 * Edge.HalfWidth)
						{
							continue;
						}
						double& Off = Beside > 0.0 ? OffL[i] : OffR[i];
						Off = std::min(Off, Shared);
						bFitted = true;
					}
				}
				// (and only alongside for AlongLeast at a stretch: two tubes side by side are so for a long way. A ring's short
				// pieces with a ramp passing 4 m under them, each "alongside" it for a few metres, had their walls pulled into the
				// roundabout: the drum of panels in the Tunnel Dorsale's ring, the owner's reports of 11:02)
				if (bFitted)
				{
					constexpr double AlongLeast = 3000.0;
					bFitted = false;
					for (std::vector<double>* Off : { &OffL, &OffR })
					{
						for (size_t i = 0; i < Points.size();)
						{
							size_t j = i;
							double Run = 0.0;
							while (j < Points.size() && (*Off)[j] < Half)
							{
								Run += j > i ? georoads::Distance(Points[j - 1], Points[j]) : 0.0;
								++j;
							}
							if (j > i && Run < AlongLeast)
							{
								std::fill(Off->begin() + i, Off->begin() + j, Half);
							}
							bFitted = bFitted || (j > i && Run >= AlongLeast);
							i = std::max(j, i + 1);
						}
					}
				}
				for (size_t i = 0; i < Points.size(); ++i)
				{
					const Vec2 Dir = (Points[std::min(i + 1, Points.size() - 1)] - Points[i > 0 ? i - 1 : 0]).Normal();
					const Vec2 Side(-Dir.Y, Dir.X);
					Inner.push_back(Points[i]);
					for (const double To : { std::min(double(Edge.HalfWidth), OffL[i] - 30.0), -std::min(double(Edge.HalfWidth), OffR[i] - 30.0) })
					{
						if (std::abs(To) > 50.0)
						{
							Inner.push_back(Points[i] + Side * To);
						}
					}
				}
				if (bFitted)
				{
					std::vector<Vec2> Round;
					for (size_t i = 0; i < Points.size(); ++i)
					{
						const Vec2 Dir = (Points[std::min(i + 1, Points.size() - 1)] - Points[i > 0 ? i - 1 : 0]).Normal();
						Round.push_back(Points[i] + Vec2(-Dir.Y, Dir.X) * OffL[i]);
					}
					for (size_t i = Points.size(); i-- > 0;)
					{
						const Vec2 Dir = (Points[std::min(i + 1, Points.size() - 1)] - Points[i > 0 ? i - 1 : 0]).Normal();
						Round.push_back(Points[i] - Vec2(-Dir.Y, Dir.X) * OffR[i]);
					}
					Bands.push_back(ToPath(Round));
				}
				else
				{
					const Clipper2Lib::Paths64 Band = Clipper2Lib::InflatePaths({ ToPath(Points) }, Half * Scale, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Butt, 2.0, 2.0 * Scale);
					Bands.insert(Bands.end(), Band.begin(), Band.end());
				}
				for (const int32_t Node : { Edge.StartNode, Edge.EndNode })
				{
					// (the round piece at a node no bigger than the road is there, where it shares its space with a tube beside it:
					// at its full width it stood out of the narrowed tube as a drum of wall in the road)
					const size_t At = Node == Edge.StartNode ? 0 : Points.size() - 1;
					auto& Seen = AtNode[Node];
					++Seen.first;
					Seen.second = std::max(Seen.second, std::min(OffL[At], OffR[At]));
				}
			}
			for (const auto& Seen : AtNode)
			{
				if (Seen.second.first >= 2 && Seen.first >= 0 && Seen.first < int32_t(Graph.Nodes.size()))
				{
					const Vec2 At = Graph.Nodes[size_t(Seen.first)].Position;
					std::vector<Vec2> Round;
					for (int32_t k = 0; k < 24; ++k)
					{
						const double Angle = k * (2.0 * 3.14159265358979323846 / 24.0);
						Round.push_back(At + Vec2(std::cos(Angle), std::sin(Angle)) * Seen.second.second);
					}
					Bands.push_back(ToPath(Round));
				}
			}
			Clipper2Lib::Paths64 Shape = Clipper2Lib::Union(Bands, Clipper2Lib::FillRule::NonZero);
			Shape = Grow(Grow(Shape, Closing), -Closing);
			Shape.erase(std::remove_if(Shape.begin(), Shape.end(), [](const Clipper2Lib::Path64& Path)
			{
				const double Area = Clipper2Lib::Area(Path) / (Scale * Scale);
				return Path.size() < 3 || (Area < 0.0 && Area > -SmallHole);
			}), Shape.end());
			if (Shape.empty() || Middle.Pieces.empty())
			{
				continue;
			}

			// --- the roads that come in: the ones that are not of this shell and join it at a node, for their first OpenReach from
			// it. Only those: a street that runs along the outside of a wall, 2 m higher (Avenue d'Ostende down the side of the
			// Larvotto tunnel), touched the wall at about the floor's height and had a hole cut for it ---
			PieceGrid Others;
			Others.Cell = 2000.0;
			for (const auto& Seen : AtNode)
			{
				if (Seen.first < 0 || Seen.first >= int32_t(Graph.Nodes.size()))
				{
					continue;
				}
				for (const int32_t E : Graph.Nodes[size_t(Seen.first)].Edges)
				{
					if (E < 0 || E >= NumEdges || (Shelled(E) && Root(E) == Entry.first))
					{
						continue;	// (one of this shell's own. A tunnel road of another shell comes in like any other road)
					}
					const RoadEdge& Edge = Graph.Edges[size_t(E)];
					if (Edge.Points.size() < 2 || Edge.Heights.size() != Edge.Points.size())
					{
						continue;
					}
					const bool bFromStart = Edge.StartNode == Seen.first;
					const size_t N = Edge.Points.size();
					double Walked = 0.0;
					for (size_t k = 0; k + 1 < N && Walked < 30000.0; ++k)
					{
						const size_t i = bFromStart ? k : N - 2 - k;
						if (Walked >= OpenReach)
						{
							// (past OpenReach only while it still lies on this shell's own tarmac: two roads level side by side for 70 m
							// after a fork had each other's walls back across the shared tarmac from 40 m on, loose panels standing in
							// the fork, 2026-11-22)
							double T = 0.0, From = 0.0;
							const Piece* Own = Middle.Nearest(Edge.Points[i], T, From);
							if (!Own || From >= Own->Half + Edge.HalfWidth)
							{
								break;
							}
						}
						Piece P;
						P.A = Edge.Points[i];
						P.B = Edge.Points[i + 1];
						P.FloorA = Edge.Heights[i];
						P.FloorB = Edge.Heights[i + 1];
						P.Half = Edge.HalfWidth + TubeMargin;
						Others.Add(P, P.Half);
						Walked += georoads::Distance(P.A, P.B);
					}
				}
			}

			// the floor and roof at a point of the shell: its nearest road's, there
			auto Levels = [&Middle](const Vec2& Where, float& OutFloor, float& OutRoof, double& OutFromMiddle)
			{
				double T = 0.0;
				const Piece* Near = Middle.Nearest(Where, T, OutFromMiddle);
				OutFloor = geoground::LerpF(Near->FloorA, Near->FloorB, float(T));
				OutRoof = geoground::LerpF(Near->RoofA, Near->RoofB, float(T));
			};

			// the roof at a point under every road over it there, not only at the road's stations: between them it ran straight
			// while the road over it curved, and came up through that road ("sections of tunnels clipping through other roads",
			// the owner, 2026-11-21). Every corner of the roof and every wall's top is kept RoofUnder under any road over it that
			// is not this shell's own
			auto UnderRoads = [&](const Vec2& Where, float FloorAt, float RoofAt)
			{
				const auto Over = Every.Cells.find(CellKey(CellFloor(Where.X / Every.Cell), CellFloor(Where.Y / Every.Cell)));
				if (Over == Every.Cells.end())
				{
					return RoofAt;
				}
				for (const int32_t Index : Over->second)
				{
					const Piece& Other = Every.Pieces[size_t(Index)];
					if (Shelled(Other.Edge) && Root(Other.Edge) == Entry.first)
					{
						continue;
					}
					double Distance = 0.0;
					const double T = PieceGrid::Along(Other, Where, Distance);
					const float Surface = geoground::LerpF(Other.FloorA, Other.FloorB, float(T));
					if (Distance < Other.Half + TubeMargin && Surface > FloorAt && (georoads::room::Stacked(Surface - FloorAt) == georoads::room::Space::Impossible
							|| georoads::room::Stacked(Surface - FloorAt) == georoads::room::Space::OverAnother)
						&& Surface - RoofUnder < RoofAt)
					{
						RoofAt = Surface - RoofUnder;
					}
				}
				return RoofAt;
			};

			// the floor sheet at a point: under the lowest of the shell's roads whose tarmac is there (the nearest road's alone
			// came up through a lower road beside it: dark strips across the road where a ramp parts, 2026-11-22)
			auto FloorUnder = [&Middle](const Vec2& Where, float Nearest)
			{
				const auto Found = Middle.Cells.find(CellKey(CellFloor(Where.X / Middle.Cell), CellFloor(Where.Y / Middle.Cell)));
				if (Found != Middle.Cells.end())
				{
					for (const int32_t Index : Found->second)
					{
						const Piece& P = Middle.Pieces[size_t(Index)];
						double Distance = 0.0;
						const double T = PieceGrid::Along(P, Where, Distance);
						if (Distance < P.Half)
						{
							Nearest = std::min(Nearest, geoground::LerpF(P.FloorA, P.FloorB, float(T)));
						}
					}
				}
				return Nearest;
			};

			// --- the outline cut into wall pieces; the same points fill the roof ---
			struct WallPiece
			{
				Vec2 A, B;
			};
			std::vector<WallPiece> Walls;
			std::vector<CDT::V2d<double>> Points;
			std::vector<CDT::Edge> Sides;
			for (const Clipper2Lib::Path64& Path : Shape)
			{
				const CDT::VertInd First = CDT::VertInd(Points.size());
				for (size_t k = 0; k < Path.size(); ++k)
				{
					const Vec2 A(Path[k].x / Scale, Path[k].y / Scale);
					const Vec2 B(Path[(k + 1) % Path.size()].x / Scale, Path[(k + 1) % Path.size()].y / Scale);
					const int32_t Cuts = std::max(1, static_cast<int32_t>(std::ceil(georoads::Distance(A, B) / WallStep)));
					for (int32_t c = 0; c < Cuts; ++c)
					{
						const Vec2 From = A + (B - A) * (double(c) / Cuts), To = A + (B - A) * (double(c + 1) / Cuts);
						Points.push_back({ From.X, From.Y });
						Walls.push_back({ From, To });
					}
				}
				const CDT::VertInd Last = CDT::VertInd(Points.size());
				for (CDT::VertInd v = First; v < Last; ++v)
				{
					Sides.emplace_back(v, v + 1 < Last ? v + 1 : First);
				}
			}
			if (Points.size() < 3)
			{
				continue;
			}

			// --- 2. the roof: the whole shape filled ---
			try
			{
				// (and the roads' own stations inside it: filled from the outline's points alone, a triangle ran from wall to wall
				// and far along, flat, while the road under it sloped or leaned: the floor came up through the tarmac as dark lines)
				const Clipper2Lib::Paths64 Within = Grow(Shape, -20.0);
				for (const Vec2& In : Inner)
				{
					const Clipper2Lib::Point64 At(static_cast<int64_t>(std::llround(In.X * Scale)), static_cast<int64_t>(std::llround(In.Y * Scale)));
					int32_t Winding = 0;
					for (const Clipper2Lib::Path64& Path : Within)
					{
						if (Clipper2Lib::PointInPolygon(At, Path) == Clipper2Lib::PointInPolygonResult::IsInside)
						{
							Winding += Clipper2Lib::Area(Path) > 0.0 ? 1 : -1;
						}
					}
					if (Winding > 0)
					{
						Points.push_back({ In.X, In.Y });
					}
				}
				CDT::RemoveDuplicatesAndRemapEdges(Points, Sides);
				CDT::Triangulation<double> Filled(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::TryResolve, 1.0);
				Filled.insertVertices(Points);
				Filled.insertEdges(Sides);
				Filled.eraseOuterTrianglesAndHoles();
				std::vector<Vec3f> Corners(Filled.vertices.size()), Floors(Filled.vertices.size());
				for (size_t v = 0; v < Filled.vertices.size(); ++v)
				{
					const Vec2 Where(Filled.vertices[v].x, Filled.vertices[v].y);
					float FloorAt = 0.0f, RoofAt = 0.0f;
					double From = 0.0;
					Levels(Where, FloorAt, RoofAt, From);
					Corners[v] = P3(Where, UnderRoads(Where, FloorAt, RoofAt));
					Floors[v] = P3(Where, FloorUnder(Where, FloorAt) - FloorSheet);
				}
				for (const CDT::Triangle& T : Filled.triangles)
				{
					const Vec3f& A = Corners[T.vertices[0]];
					const Vec3f& B = Corners[T.vertices[1]];
					const Vec3f& C = Corners[T.vertices[2]];
					DoubleTriangle(A, B, C, Vec3f(0, 0, -1));
					// (and a floor under the road: where the shell is wider than its roads' tarmac, a fork's gap or a corner, the
					// underside of the world showed between them)
					DoubleTriangle(Floors[T.vertices[0]], Floors[T.vertices[1]], Floors[T.vertices[2]], Vec3f(0, 0, 1));
					RoofArea += 0.5 * std::abs((double(B.X) - A.X) * (double(C.Y) - A.Y) - (double(C.X) - A.X) * (double(B.Y) - A.Y)) / 1.0e4;
				}
			}
			catch (const std::exception&)
			{
				++Failed;	// (an outline the filler could not take: its walls are still built)
			}

			// --- 3. the walls: round the whole outline, floor to roof; open only where another road comes through ---
			bool bWasOpen = false;
			for (const WallPiece& Wall : Walls)
			{
				float FloorA = 0.0f, RoofA = 0.0f, FloorB = 0.0f, RoofB = 0.0f, FloorMid = 0.0f, RoofMid = 0.0f;
				double FromA = 0.0, FromB = 0.0, FromMid = 0.0;
				const Vec2 Mid = (Wall.A + Wall.B) * 0.5;
				Levels(Wall.A, FloorA, RoofA, FromA);
				Levels(Wall.B, FloorB, RoofB, FromB);
				RoofA = UnderRoads(Wall.A, FloorA, RoofA);
				RoofB = UnderRoads(Wall.B, FloorB, RoofB);
				Levels(Mid, FloorMid, RoofMid, FromMid);
				// a road of no tunnel, on the floor here: no wider an opening than the tunnel itself is at this wall
				bool bOpen = false;
				const auto Near = Others.Cells.find(CellKey(CellFloor(Mid.X / Others.Cell), CellFloor(Mid.Y / Others.Cell)));
				if (Near != Others.Cells.end())
				{
					for (const int32_t Index : Near->second)
					{
						const Piece& Other = Others.Pieces[size_t(Index)];
						double Distance = 0.0;
						const double T = PieceGrid::Along(Other, Mid, Distance);
						const float Surface = geoground::LerpF(Other.FloorA, Other.FloorB, float(T));
						if (Distance <= std::min(Other.Half, FromMid + 20.0) && Surface >= FloorMid - OpenBelow && Surface <= FloorMid + OpenAbove)
						{
							bOpen = true;
							break;
						}
					}
				}
				Openings += bOpen && !bWasOpen ? 1 : 0;
				bWasOpen = bOpen;
				if (bOpen)
				{
					continue;
				}
				const Vec2 Along = (Wall.B - Wall.A).Normal();
				const Vec3f Normal(float(-Along.Y), float(Along.X), 0.0f);
				const Vec3f A0 = P3(Wall.A, FloorA - FloorBelow), B0 = P3(Wall.B, FloorB - FloorBelow), B1 = P3(Wall.B, RoofB), A1 = P3(Wall.A, RoofA);
				DoubleTriangle(A0, B0, B1, Normal);
				DoubleTriangle(A0, B1, A1, Normal);
				WallLength += georoads::Distance(Wall.A, Wall.B) / 100.0;
			}
			Roads += static_cast<int32_t>(Entry.second.size());
			++Shells;
		}
		// --- the check: every road driven through the shells (the owner, 2026-11-21: "we have an algorithm to look for bugs
		// in the road, can we also look for overlaps with tunnel?"). A vehicle's space along each road, tunnel or not: its
		// middle and both wheel lines, from just over the tarmac to a vehicle's height. A piece of shell that a road's space
		// passes through is in the way: it is listed, and left out (the road is the boss). What is listed is a rule above
		// that needs mending, not just a piece to drop. ---
		std::vector<Vec3f> Corners;
		Corners.reserve(Shell.size() * 3);
		for (const ShellTriangle& T : Shell)
		{
			Corners.insert(Corners.end(), { T.A, T.B, T.C });
		}
		// (roofs and walls from under the tarmac, a roof coming up through a road; floors only over it: a floor under a road is
		// never in its way, and taken out there it left a hole into nothing beside the lane)
		std::vector<Vec3f> FloorOnly(Corners.size()), RestOnly(Corners.size());
		for (size_t t = 0; t < Shell.size(); ++t)
		{
			const bool bFloor = Shell[t].Normal.Z > 0.5f;
			for (size_t c = 0; c < 3; ++c)
			{
				(bFloor ? FloorOnly : RestOnly)[t * 3 + c] = Corners[t * 3 + c];	// (the other stays a point: never met)
			}
		}
		std::vector<uint8_t> InTheWay, FloorsInTheWay;
		RoadSpaceReport Space = DriveRoadSpace(Graph, RestOnly, InTheWay, -40.0f);
		const RoadSpaceReport Floors = DriveRoadSpace(Graph, FloorOnly, FloorsInTheWay, 3.0f);
		for (size_t t = 0; t < InTheWay.size(); ++t)
		{
			InTheWay[t] = InTheWay[t] | FloorsInTheWay[t];
		}
		Space.Places += Floors.Places;
		Space.Over += Floors.Over;
		// (and a floor never lies over any road, across its whole width, not only its middle and wheel lines: where roads at
		// different heights meet, the floor of the higher one's shell lay over the lower road's edge, dark slabs in the air
		// over the road, "this new black stuff", the owner, 2026-11-21)
		int32_t FloorsOverRoads = 0;
		for (size_t t = 0; t < Shell.size(); ++t)
		{
			ShellTriangle& T = Shell[t];
			if (T.Normal.Z <= 0.5f || InTheWay[t])
			{
				continue;
			}
			const Vec3f Mid = (T.A + T.B + T.C) * (1.0f / 3.0f);
			for (const Vec3f& P : { Mid, T.A, T.B, T.C })
			{
				const Vec2 At(P.X, P.Y);
				const auto Found = Every.Cells.find(CellKey(CellFloor(At.X / Every.Cell), CellFloor(At.Y / Every.Cell)));
				bool bOver = false;
				if (Found != Every.Cells.end())
				{
					for (const int32_t Index : Found->second)
					{
						const Piece& Other = Every.Pieces[size_t(Index)];
						double Distance = 0.0;
						const double Along = PieceGrid::Along(Other, At, Distance);
						if (Distance < Other.Half + 30.0 && geoground::LerpF(Other.FloorA, Other.FloorB, float(Along)) < P.Z - 3.0f)
						{
							bOver = true;
							break;
						}
					}
				}
				if (bOver)
				{
					InTheWay[t] = 1;
					++FloorsOverRoads;
					break;
				}
			}
		}
		Space.Over += FloorsOverRoads;
		if (OutInTheWay)
		{
			*OutInTheWay = Space.Places;
		}
		for (size_t t = 0; t < Shell.size(); ++t)
		{
			Shell[t].bInTheWay = InTheWay[t] != 0;
		}
		// --- the scan, a readout only (the owner, 2026-11-22: "just scan and see how tunnels are forming over roads"). Every
		// piece of shell that is kept, against every road's whole width (not only its middle and wheel lines) from its tarmac
		// to the room over it (room::Vehicle): a piece there is a shell over or across a road. And the pieces the check above
		// left out, by place: each is a hole in a shell. Lists the places; changes nothing. ---
		if (Log && Roads > 0)
		{
			struct Place
			{
				int32_t Edge = -1, Walls = 0, Roofs = 0, Floors = 0;
				Vec2 At;
			};
			std::unordered_map<uint64_t, Place> Kept, Dropped;
			auto Note = [&](std::unordered_map<uint64_t, Place>& Into, int32_t Edge, const Vec2& At, const ShellTriangle& T)
			{
				// (one place a road and 20 m square)
				const uint64_t Key = CellKey(CellFloor(At.X / 2000.0), CellFloor(At.Y / 2000.0)) * 1000003ull + uint64_t(Edge);
				Place& P = Into[Key];
				if (P.Edge < 0)
				{
					P.Edge = Edge;
					P.At = At;
				}
				(T.Normal.Z > 0.5f ? P.Floors : T.Normal.Z < -0.5f ? P.Roofs : P.Walls) += 1;
			};
			for (size_t t = 0; t < Shell.size(); ++t)
			{
				const ShellTriangle& T = Shell[t];
				const Vec3f Mid = (T.A + T.B + T.C) * (1.0f / 3.0f);
				if (T.bInTheWay)
				{
					const auto Found = Every.Cells.find(CellKey(CellFloor(Mid.X / Every.Cell), CellFloor(Mid.Y / Every.Cell)));
					int32_t Nearest = -1;
					double Best = std::numeric_limits<double>::max();
					if (Found != Every.Cells.end())
					{
						for (const int32_t Index : Found->second)
						{
							double Distance = 0.0;
							PieceGrid::Along(Every.Pieces[size_t(Index)], Vec2(Mid.X, Mid.Y), Distance);
							if (Distance < Best)
							{
								Best = Distance;
								Nearest = Every.Pieces[size_t(Index)].Edge;
							}
						}
					}
					Note(Dropped, Nearest, Vec2(Mid.X, Mid.Y), T);
					continue;
				}
				// (the middle and the corners drawn 20% in: a piece that only touches a road's edge is not over it)
				for (const Vec3f& P : { Mid, Mid + (T.A - Mid) * 0.8f, Mid + (T.B - Mid) * 0.8f, Mid + (T.C - Mid) * 0.8f })
				{
					const Vec2 At(P.X, P.Y);
					const auto Found = Every.Cells.find(CellKey(CellFloor(At.X / Every.Cell), CellFloor(At.Y / Every.Cell)));
					if (Found == Every.Cells.end())
					{
						continue;
					}
					int32_t HitEdge = -1;
					for (const int32_t Index : Found->second)
					{
						const Piece& Other = Every.Pieces[size_t(Index)];
						double Distance = 0.0;
						const double Along = PieceGrid::Along(Other, At, Distance);
						const float Surface = geoground::LerpF(Other.FloorA, Other.FloorB, float(Along));
						if (Distance < Other.Half - 10.0 && P.Z > Surface + 10.0f && P.Z < Surface + georoads::room::Vehicle - 10.0f)
						{
							HitEdge = Other.Edge;
							break;
						}
					}
					if (HitEdge >= 0)
					{
						Note(Kept, HitEdge, At, T);
						break;
					}
				}
			}
			auto Tell = [&](const std::unordered_map<uint64_t, Place>& From, const char* What)
			{
				std::vector<const Place*> Sorted;
				int32_t Walls = 0, Roofs = 0, Floors = 0, OverOpen = 0;
				for (const auto& Entry : From)
				{
					Sorted.push_back(&Entry.second);
					Walls += Entry.second.Walls;
					Roofs += Entry.second.Roofs;
					Floors += Entry.second.Floors;
					OverOpen += Entry.second.Edge >= 0 && !Graph.Edges[size_t(Entry.second.Edge)].bTunnel ? 1 : 0;
				}
				std::sort(Sorted.begin(), Sorted.end(), [](const Place* A, const Place* B)
				{
					const int32_t NA = A->Walls + A->Roofs + A->Floors, NB = B->Walls + B->Roofs + B->Floors;
					return NA != NB ? NA > NB : (A->At.X != B->At.X ? A->At.X < B->At.X : A->At.Y < B->At.Y);
				});
				std::string Where;
				for (size_t i = 0; i < Sorted.size() && i < 15; ++i)
				{
					const Place& P = *Sorted[i];
					const RoadEdge* Edge = P.Edge >= 0 ? &Graph.Edges[size_t(P.Edge)] : nullptr;
					Where += georoads::Format("%s%s (%s%s) x %.0f y %.0f m: %d wall, %d roof, %d floor", Where.empty() ? "" : "; ",
						!Edge || Edge->Name.empty() ? "unnamed" : Edge->Name.c_str(), Edge ? Edge->Highway.c_str() : "?",
						Edge && !Edge->bTunnel ? ", open road" : "", P.At.X / 100.0, P.At.Y / 100.0, P.Walls, P.Roofs, P.Floors);
				}
				Log(georoads::Format("[TunnelScan] %s: %d places (%d over or beside an open road), %d pieces of wall, %d of roof, %d of floor%s%s",
					What, int32_t(From.size()), OverOpen, Walls, Roofs, Floors, Where.empty() ? "" : "; the most: ", Where.c_str()));
			};
			Tell(Kept, "shell kept in a road's space (its whole width, up to a lorry)");
			Tell(Dropped, "holes in shells (pieces left out by the check)");
		}
		for (const ShellTriangle& T : Shell)
		{
			if (!T.bInTheWay)
			{
				const size_t First = Mesh.Positions.size();
				Mesh.AddTriangle(T.A, T.B, T.C, T.Normal, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
				Mesh.AddTriangle(T.A, T.C, T.B, -T.Normal, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 1, 0 });
				// (the floor: dark paving, as a gore between two lanes is; white concrete there read as a hole in the road)
				if (OutFloorCorners && T.Normal.Z > 0.5f)
				{
					OutFloorCorners->push_back({ First, Mesh.Positions.size() });
				}
			}
		}
		if (Log && Roads > 0)
		{
			Log(georoads::Format("[Clear] tunnels: %d places where a shell stood in a road's way (%d pieces of wall, %d of roof or floor), left out%s%s",
				Space.Places, Space.Across, Space.Over, Space.Where.empty() ? "" : ": ", Space.Where.c_str()));
		}
		if (Roads > 0 && Log)
		{
			Log(georoads::Format("[Tunnels] %d tunnel roads in %d shells: %.0f m of wall, %.0f m2 of roof, %d openings where a road comes in, %d lamps%s",
				Roads, Shells, WallLength, RoofArea, Openings, Lamps, Failed > 0 ? georoads::Format(" (%d roofs could not be filled)", Failed).c_str() : ""));
		}
		return Roads;
	}
}
