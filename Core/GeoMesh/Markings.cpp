// Geodrive Core - AGPL-3.0 (see LICENSE)
//
// The lines painted on the roads. South Africa: SADC Road Traffic Signs Manual [V1] ch. 7 (dividing lines, no
// overtaking lines from sight distance, yellow edge lines on surfaced shoulders, stop lines). UK: Traffic Signs Manual
// ch. 5 (centre lines and hazard warning lines, double white lines, edge lines, give way lines).

#include "RoadMesh.h"
#include "GeoRoads/RoadDesign.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>

namespace geomesh
{
	using georoads::Vec2;
	using georoads::RoadEdge;
	using georoads::RoadNode;
	using geoground::Vec2f;
	using geoground::Vec3f;

	namespace MarkingsImpl
	{
		/** Lines sit this far above the road surface they follow (cm): the road mesh is 3 cm up, lines 2 cm above it */
		constexpr float Lift = 5.0f;

		/** Eye and object heights for sight distance (cm), [V1] 7.2.5.5 */
		constexpr float EyeHeight = 105.0f;
		constexpr float ObjectHeight = 130.0f;

		/** The sight line may not pass further than this beyond the road's edge on a bend (cm): the shoulder break */
		constexpr float SightMargin = 150.0f;

		/** Line widths (cm) and the gap between a dividing line and a no overtaking line beside it */
		constexpr float LineWidth = 10.0f;
		constexpr float MainLineWidth = 15.0f;
		constexpr float PairOffset = 15.0f;

		/** A yellow edge line marks a surfaced shoulder at least this wide (cm), [V1] 7.2.8 */
		constexpr float SurfacedShoulder = 100.0f;

		/** Lines have a point at every road point and at most this far apart in between (cm) */
		constexpr double PointStep = 500.0;

		/** No overtaking zones closer than this are joined (cm), [V1] 7.2.5.9(c) */
		constexpr double JoinGap = 12000.0;

		/** A range along a chain (cm) */
		struct Range
		{
			double X = 0.0, Y = 0.0;
		};

		/** Barrier sight distance (cm) for a design speed, [V1] Table 7.4 */
		double BarrierSightDistance(float SpeedKmh)
		{
			static const float Speeds[] = { 50.0f, 60.0f, 80.0f, 100.0f, 120.0f };
			static const float Distances[] = { 150.0f, 180.0f, 250.0f, 300.0f, 400.0f };
			if (SpeedKmh <= Speeds[0])
			{
				return Distances[0] * 100.0;
			}
			for (int32_t i = 1; i < 5; ++i)
			{
				if (SpeedKmh <= Speeds[i])
				{
					return geoground::LerpF(Distances[i - 1], Distances[i], (SpeedKmh - Speeds[i - 1]) / (Speeds[i] - Speeds[i - 1])) * 100.0;
				}
			}
			return Distances[4] * 100.0;
		}

		/** UK: the visibility a road needs (cm) by its speed band, TSM ch. 5 Table 3-2: below V a double white line, below
		 *  W a warning line. Not interpolated. */
		double UKVisibility(float SpeedKmh, bool bWarning)
		{
			static const double V[] = { 75.0, 95.0, 120.0, 150.0, 175.0 };
			static const double W[] = { 115.0, 160.0, 195.0, 240.0, 275.0 };
			const float Mph = SpeedKmh / 1.609f;
			const int32_t Band = Mph <= 30.5f ? 0 : Mph <= 40.5f ? 1 : Mph <= 50.5f ? 2 : Mph <= 60.5f ? 3 : 4;
			return (bWarning ? W[Band] : V[Band]) * 100.0;
		}

		struct Context
		{
			const georoads::RoadGraph& Graph;
			bool bUK = false;

			georoads::RoadDesign Design(const RoadEdge& Edge) const { return georoads::DesignFor(Edge, bUK); }

			/** The sight a driver needs before the road may be overtaken on (cm); Warning: the UK warning line's */
			double NeededSight(const RoadEdge& Edge, bool bWarning = false) const
			{
				return bUK ? UKVisibility(Edge.SpeedKmh > 0.0f ? Edge.SpeedKmh : Design(Edge).SpeedKmh, bWarning) : BarrierSightDistance(Design(Edge).SpeedKmh);
			}

			/** Rural roads (80 km/h and up, or national roads) use the 12 m module, others the 9 m one */
			bool IsRural(const RoadEdge& Edge) const
			{
				return Design(Edge).SpeedKmh >= 80.0f || georoads::StartsWith(Edge.Highway, "motorway") || georoads::StartsWith(Edge.Highway, "trunk");
			}
		};

		/** UK: faster than 40 mph, where the 9 m module (3 m centre line marks) is used instead of the 6 m one */
		bool IsFastUK(const RoadEdge& Edge)
		{
			return Edge.SpeedKmh > 65.0f;
		}

		/** Roads that get a dividing line and no overtaking lines: through roads, not residential or service streets */
		bool IsMarkedClass(const std::string& Highway)
		{
			return georoads::StartsWith(Highway, "motorway") || georoads::StartsWith(Highway, "trunk") || georoads::StartsWith(Highway, "primary")
				|| georoads::StartsWith(Highway, "secondary") || georoads::StartsWith(Highway, "tertiary") || Highway == "unclassified";
		}

		/** One road followed through its pieces: the same road (by name, or class when unnamed) carrying on straight */
		struct Chain
		{
			struct Piece
			{
				int32_t Edge = -1;
				bool bForward = true;	// travelled from the edge's first point to its last
				double Start = 0.0, End = 0.0;	// along the chain (cm)
			};
			std::vector<Piece> Pieces;

			/** Points along the chain, their height, distance along it, and the edge of the segment that starts there */
			std::vector<Vec2> Points;
			std::vector<float> Heights;
			std::vector<double> Along;
			std::vector<int32_t> SegmentEdge;

			double Length() const { return !Along.empty() ? Along.back() : 0.0; }

			/** The segment a distance along the chain falls in */
			int32_t SegmentAt(double S) const
			{
				const int32_t Index = static_cast<int32_t>(std::upper_bound(Along.begin(), Along.end(), S) - Along.begin()) - 1;
				return std::clamp(Index, 0, std::max(0, static_cast<int32_t>(Points.size()) - 2));
			}

			/** Position and left normal at a distance along the chain; the normal turns smoothly through corners */
			void Sample(double S, Vec2& OutPoint, Vec2& OutLeft, int32_t& OutEdge) const
			{
				const int32_t i = SegmentAt(S);
				const double Span = std::max(Along[i + 1] - Along[i], 1.0);
				const double T = std::clamp((S - Along[i]) / Span, 0.0, 1.0);
				OutPoint = Points[i] + (Points[i + 1] - Points[i]) * T;
				auto Normal = [&](int32_t k)
				{
					const Vec2 In = k > 0 ? (Points[k] - Points[k - 1]).Normal() : (Points[1] - Points[0]).Normal();
					const Vec2 Out = k + 1 < static_cast<int32_t>(Points.size()) ? (Points[k + 1] - Points[k]).Normal() : In;
					const Vec2 Dir = (In + Out).Normal();
					// north = +X, east = +Y: facing +X, the left is -Y
					return Vec2(Dir.Y, -Dir.X);
				};
				const Vec2 A = Normal(i), B = Normal(i + 1);
				OutLeft = (A + (B - A) * T).Normal();
				OutEdge = SegmentEdge[i];
			}
		};

		/** Joins the road pieces into chains */
		/** The junctions with a recipe for their lines (the owner, 2026-11-22: "different algorithms for ... intersections and
		 *  circles"): a T-junction or crossroads built to its template, and a roundabout's ring */
		bool HasRecipe(const RoadNode& N)
		{
			return N.Place == georoads::PlaceKind::Roundabout
				|| (N.bBuilt && (N.Place == georoads::PlaceKind::TJunction || N.Place == georoads::PlaceKind::Crossroads));
		}

		/** Does a road give way where it meets such a junction? At a T-junction or crossroads, the template's word; into a ring,
		 *  every road but the ring. The roads that do not are the road through: one chain across it, its lines carried on */
		bool GivesWayAt(const georoads::RoadGraph& Graph, int32_t EdgeIndex, int32_t Node)
		{
			const RoadEdge& E = Graph.Edges[size_t(EdgeIndex)];
			if (Graph.Nodes[size_t(Node)].Place == georoads::PlaceKind::Roundabout)
			{
				return !E.bRoundabout;
			}
			return E.EndNode == Node ? E.bGivesWayAtEnd : E.bGivesWayAtStart;
		}

		std::vector<Chain> BuildChains(const georoads::RoadGraph& Graph)
		{
			std::vector<uint8_t> Used(Graph.Edges.size(), 0);
			std::vector<Chain> Chains;

			auto Direction = [&](int32_t EdgeIndex, bool bLeavingStart)
			{
				const std::vector<Vec2>& P = Graph.Edges[EdgeIndex].Points;
				return bLeavingStart ? (P[1] - P[0]).Normal() : (P[P.size() - 2] - P.back()).Normal();
			};
			auto SameRoad = [](const RoadEdge& A, const RoadEdge& B)
			{
				return A.Name.empty() && B.Name.empty() ? A.Highway == B.Highway : A.Name == B.Name;
			};

			// from a node, the piece that carries on from the one arriving there along Heading (or none)
			auto Continue = [&](int32_t Node, int32_t FromEdge, const Vec2& Heading) -> std::pair<int32_t, bool>
			{
				const RoadNode& N = Graph.Nodes[Node];
				int32_t Best = -1;
				bool bBestForward = true;
				double BestDot = 0.0;
				for (const int32_t Candidate : N.Edges)
				{
					if (Candidate == FromEdge || Used[Candidate] || Graph.Edges[Candidate].Points.size() < 2)
					{
						continue;
					}
					const bool bForward = Graph.Edges[Candidate].StartNode == Node;
					const double Dot = georoads::Dot(Heading, Direction(Candidate, bForward));
					// (at a junction with a recipe: the roads that do not give way are the road through, one chain across it whatever
					// their names, its lines carried across the junction; on a roundabout, the ring)
					const bool bThrough = HasRecipe(N) && !GivesWayAt(Graph, FromEdge, Node) && !GivesWayAt(Graph, Candidate, Node);
					const bool bOk = N.Edges.size() == 2 ? Dot > 0.5 : bThrough ? Dot > 0.5 : (Dot > 0.82 && SameRoad(Graph.Edges[FromEdge], Graph.Edges[Candidate]));
					if (bOk && Dot > BestDot)
					{
						Best = Candidate;
						bBestForward = bForward;
						BestDot = Dot;
					}
				}
				return { Best, bBestForward };
			};

			for (int32_t Seed = 0; Seed < static_cast<int32_t>(Graph.Edges.size()); ++Seed)
			{
				if (Used[Seed] || Graph.Edges[Seed].Points.size() < 2)
				{
					continue;
				}
				Used[Seed] = 1;
				std::vector<std::pair<int32_t, bool>> Order = { { Seed, true } };

				// onwards from the seed's end, then backwards from its start
				for (const bool bOnwards : { true, false })
				{
					int32_t Edge = Seed;
					bool bForward = bOnwards;
					while (true)
					{
						const RoadEdge& E = Graph.Edges[Edge];
						const int32_t Node = bForward ? E.EndNode : E.StartNode;
						const Vec2 Heading = Direction(Edge, !bForward) * -1.0;
						const std::pair<int32_t, bool> Next = Continue(Node, Edge, Heading);
						if (Next.first == -1)
						{
							break;
						}
						Used[Next.first] = 1;
						Edge = Next.first;
						bForward = Next.second;
						if (bOnwards)
						{
							Order.emplace_back(Edge, bForward);
						}
						else
						{
							Order.insert(Order.begin(), { Edge, !bForward });
						}
					}
				}

				Chain& C = Chains.emplace_back();
				for (const std::pair<int32_t, bool>& Item : Order)
				{
					const RoadEdge& E = Graph.Edges[Item.first];
					Chain::Piece& P = C.Pieces.emplace_back();
					P.Edge = Item.first;
					P.bForward = Item.second;
					P.Start = C.Length();
					for (size_t k = 0; k < E.Points.size(); ++k)
					{
						const size_t i = Item.second ? k : E.Points.size() - 1 - k;
						if (!C.Points.empty() && k == 0)
						{
							C.SegmentEdge.back() = Item.first;
							continue;	// the joining point is already there
						}
						const double Step = !C.Points.empty() ? georoads::Distance(C.Points.back(), E.Points[i]) : 0.0;
						C.Along.push_back(C.Length() + Step);
						C.Points.push_back(E.Points[i]);
						C.Heights.push_back(i < E.Heights.size() ? E.Heights[i] : 0.0f);
						C.SegmentEdge.push_back(Item.first);
					}
					P.End = C.Length();
				}
			}
			return Chains;
		}

		/** How far ahead (cm) a driver at each point can see a car, going the chain's way. Blocked by the road itself over a
		 *  crest, or by a bend taking the sight line off the road and its shoulder. */
		std::vector<double> SightAhead(const Context& Ctx, const std::vector<Vec2>& P, const std::vector<float>& Z, const std::vector<double>& S,
			const std::vector<int32_t>& SegmentEdge, double MaxDistance)
		{
			const int32_t N = static_cast<int32_t>(P.size());
			std::vector<double> Sight(N, 0.0);
			for (int32_t k = 0; k < N; ++k)
			{
				const double EyeZ = Z[k] + EyeHeight;
				double Visible = 0.0;
				int32_t j = k + 1;
				for (; j < N && S[j] - S[k] <= MaxDistance; ++j)
				{
					const double ObjectZ = Z[j] + (Ctx.bUK ? EyeHeight : ObjectHeight);	// UK: object at 1.05 m too
					const Vec2 Chord = P[j] - P[k];
					const double ChordLength = Chord.Size();
					bool bBlocked = false;
					for (int32_t m = k + 1; m < j && !bBlocked; ++m)
					{
						const double T = ChordLength > 1.0 ? std::clamp(georoads::Dot(P[m] - P[k], Chord) / (ChordLength * ChordLength), 0.0, 1.0) : 0.0;
						const double LineHeight = EyeZ + T * (ObjectZ - EyeZ);
						const double Off = georoads::Distance(P[k] + Chord * T, P[m]);
						const float Margin = Ctx.Graph.Edges[SegmentEdge[std::min(m, static_cast<int32_t>(SegmentEdge.size()) - 1)]].HalfWidth + SightMargin;
						bBlocked = Z[m] > LineHeight || Off > Margin;
					}
					if (bBlocked)
					{
						break;
					}
					Visible = S[j] - S[k];
				}
				// the road runs out before anything blocks the view: as far as can be told, it's clear
				Sight[k] = (j >= N) ? MaxDistance : Visible;
			}
			return Sight;
		}

		/**
		 *  Ranges (cm along the chain) where the sight is short of the barrier sight distance, joined and made long enough.
		 *  Going the chain's way the segment from point i is driven from point i; going the other way, from point i + 1.
		 */
		std::vector<Range> NoOvertakingZones(const Context& Ctx, const Chain& C, const std::vector<double>& Sight, bool bForward, bool bWarning = false)
		{
			const int32_t N = static_cast<int32_t>(C.Points.size());
			// UK: zones are joined across shorter gaps, and at least 60 m long (TSM ch. 5, 3.9)
			const double Join = Ctx.bUK ? 5000.0 : JoinGap;
			std::vector<Range> Zones;
			for (int32_t i = 0; i + 1 < N; ++i)
			{
				const RoadEdge& Edge = Ctx.Graph.Edges[C.SegmentEdge[i]];
				if (Sight[bForward ? i : i + 1] >= Ctx.NeededSight(Edge, bWarning))
				{
					continue;
				}
				if (!Zones.empty() && C.Along[i] - Zones.back().Y <= Join)
				{
					Zones.back().Y = C.Along[i + 1];
				}
				else
				{
					Zones.push_back({ C.Along[i], C.Along[i + 1] });
				}
			}

			// at least 150 m long (60 m on steep mountain roads), stretched evenly both ways, then joined again
			std::vector<Range> Result;
			for (Range Zone : Zones)
			{
				const int32_t i0 = C.SegmentAt(Zone.X), i1 = C.SegmentAt(Zone.Y);
				const double Rise = std::abs(C.Heights[std::min(i1 + 1, N - 1)] - C.Heights[i0]);
				const bool bMountain = Rise / std::max(Zone.Y - Zone.X, 100.0) > 0.06;
				const double MinLength = Ctx.bUK || bMountain ? 6000.0 : 15000.0;
				if (Zone.Y - Zone.X < MinLength)
				{
					const double Grow = 0.5 * (MinLength - (Zone.Y - Zone.X));
					Zone.X = std::max(0.0, Zone.X - Grow);
					Zone.Y = std::min(C.Length(), Zone.Y + Grow);
				}
				if (!Result.empty() && Zone.X - Result.back().Y <= Join)
				{
					Result.back().Y = std::max(Result.back().Y, Zone.Y);
				}
				else
				{
					Result.push_back(Zone);
				}
			}
			return Result;
		}

		/** Sorted by start, overlapping ones merged */
		std::vector<Range> Merge(std::vector<Range> Zones)
		{
			std::stable_sort(Zones.begin(), Zones.end(), [](const Range& A, const Range& B) { return A.X < B.X; });
			std::vector<Range> Merged;
			for (const Range& Zone : Zones)
			{
				if (!Merged.empty() && Zone.X <= Merged.back().Y)
				{
					Merged.back().Y = std::max(Merged.back().Y, Zone.Y);
				}
				else
				{
					Merged.push_back(Zone);
				}
			}
			return Merged;
		}

		/** Paints lines along a chain */
		struct Painter
		{
			const georoads::RoadSurface& Surface;
			const Chain& Along;

			/** Where the road tapers, moves a line from its offset in the road's usual layout to where it is at S */
			std::function<double(double S, double Offset)> Remap;

			/** A line from S0 to S1 at Offset (cm, + = left looking along the chain), Width wide; solid, or Dash on / Gap
			 *  off counted from the chain's start so dashes line up across the road. Except: ranges left out. */
			void Line(MeshData& Out, double S0, double S1, double Offset, float Width, double Dash = 0.0, double Gap = 0.0,
				const std::vector<Range>* Except = nullptr) const
			{
				if (S1 - S0 < 10.0)
				{
					return;
				}
				const Range* Cuts = Except ? Except->data() : nullptr;
				const size_t NumCuts = Except ? Except->size() : 0;
				if (Dash <= 0.0)
				{
					Strip(Out, S0, S1, Offset, Width, Cuts, NumCuts);
					return;
				}
				const double Module = Dash + Gap;
				for (double Start = std::floor(S0 / Module) * Module; Start < S1; Start += Module)
				{
					Strip(Out, std::max(Start, S0), std::min(Start + Dash, S1), Offset, Width, Cuts, NumCuts);
				}
			}

			void Strip(MeshData& Out, double S0, double S1, double Offset, float Width, const Range* Cuts, size_t NumCuts) const
			{
				// cut out the excepted ranges
				for (size_t c = 0; c < NumCuts; ++c)
				{
					const Range& Cut = Cuts[c];
					if (Cut.X <= S0 && Cut.Y >= S1)
					{
						return;
					}
					if (Cut.X > S0 && Cut.X < S1)
					{
						Strip(Out, S0, Cut.X, Offset, Width, nullptr, 0);
						if (Cut.Y < S1)
						{
							Strip(Out, Cut.Y, S1, Offset, Width, Cuts, NumCuts);
						}
						return;
					}
					if (Cut.Y > S0 && Cut.Y < S1)
					{
						S0 = Cut.Y;
					}
				}
				if (S1 - S0 < 10.0)
				{
					return;
				}

				// follow the road: a point at every road point, and every PointStep in between
				std::vector<double> Stops = { S0 };
				for (int32_t i = Along.SegmentAt(S0) + 1; i < static_cast<int32_t>(Along.Points.size()) && Along.Along[i] < S1; ++i)
				{
					for (double S = Stops.back() + PointStep; S < Along.Along[i]; S += PointStep)
					{
						Stops.push_back(S);
					}
					Stops.push_back(Along.Along[i]);
				}
				for (double S = Stops.back() + PointStep; S < S1; S += PointStep)
				{
					Stops.push_back(S);
				}
				Stops.push_back(S1);

				const Vec3f Up(0.0f, 0.0f, 1.0f);
				Vec3f PrevLeft, PrevRight;
				for (size_t i = 0; i < Stops.size(); ++i)
				{
					Vec2 Point, Left;
					int32_t Edge;
					Along.Sample(Stops[i], Point, Left, Edge);
					const double At = Remap ? Remap(Stops[i], Offset) : Offset;
					const Vec2 L = Point + Left * (At + Width * 0.5);
					const Vec2 R = Point + Left * (At - Width * 0.5);
					const Vec3f A(static_cast<float>(L.X), static_cast<float>(L.Y), Surface.Height(L, Edge) + Lift);
					const Vec3f B(static_cast<float>(R.X), static_cast<float>(R.Y), Surface.Height(R, Edge) + Lift);
					if (i > 0)
					{
						Out.AddTriangle(PrevLeft, A, B, Up, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
						Out.AddTriangle(PrevLeft, B, PrevRight, Up, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
					}
					PrevLeft = A;
					PrevRight = B;
				}
			}
		};

		/** Adds one mesh's triangles to another */
		void AppendMesh(MeshData& To, const MeshData& From)
		{
			const int32_t Base = static_cast<int32_t>(To.Positions.size());
			To.Positions.insert(To.Positions.end(), From.Positions.begin(), From.Positions.end());
			To.Normals.insert(To.Normals.end(), From.Normals.begin(), From.Normals.end());
			To.UVs.insert(To.UVs.end(), From.UVs.begin(), From.UVs.end());
			To.Colors.insert(To.Colors.end(), From.Colors.begin(), From.Colors.end());
			To.Tags.insert(To.Tags.end(), From.Tags.begin(), From.Tags.end());
			for (const int32_t Index : From.Indices)
			{
				To.Indices.push_back(Base + Index);
			}
		}

		/** Length of a road piece (cm) */
		double EdgeLength(const RoadEdge& Edge)
		{
			double Length = 0.0;
			for (size_t i = 1; i < Edge.Points.size(); ++i)
			{
				Length += georoads::Distance(Edge.Points[i - 1], Edge.Points[i]);
			}
			return Length;
		}
	}

	void BuildMarkings(const RoadGraph& Graph, const georoads::RoadSurface& Surface, const std::vector<double>& StartTrim, const std::vector<double>& EndTrim,
		MeshData& White, MeshData& Yellow, const MeshOptions& Options)
	{
		using namespace MarkingsImpl;
		const auto StartTime = std::chrono::steady_clock::now();
		const georoads::ParallelForFn ParallelFor = Options.ParallelFor ? Options.ParallelFor : georoads::ParallelForFn(&georoads::ThreadsParallelFor);
		const Context Ctx{ Graph, Options.bUK };
		const bool bUK = Options.bUK;

		// --- where a road's lines end at a junction (the recipe for T-junctions and crossroads, the owner 2026-11-22: a
		// recipe per kind of junction): at the mouth of the plate it is built onto, the junction's surface as built now, not
		// the old kerb-return trim (2 m off it typically, running onto the plate or short of it). Elsewhere the old trim. A
		// road that lies wholly inside a plate (a short link between two junctions on one plate) is the plate's: no lines ---
		auto InsidePlate = [&Graph](int32_t EdgeIndex)
		{
			const RoadEdge& E = Graph.Edges[size_t(EdgeIndex)];
			return E.PlateAtStart >= 0 && E.PlateAtStart == E.PlateAtEnd && E.MouthAtStart >= 1.0e8f;
		};
		// (a road that gives way at a T-junction or crossroads built to its template: its lines run on to where it meets the
		// tarmac of the roads through, where the give way line belongs, not only to the plate's mouth, which is back where
		// the corners begin: the line stood metres short of the road it gives way to, 2026-11-22)
		std::vector<double> MeetsAt(Graph.Edges.size() * 2, -1.0);
		{
			auto SegmentDistance = [](const Vec2& Q, const Vec2& A, const Vec2& B)
			{
				const Vec2 AB = B - A;
				const double Length2 = AB.SizeSquared();
				const double T = Length2 > 1.0 ? std::clamp(georoads::Dot(Q - A, AB) / Length2, 0.0, 1.0) : 0.0;
				return georoads::Distance(A + AB * T, Q);
			};
			for (int32_t NodeIndex = 0; NodeIndex < static_cast<int32_t>(Graph.Nodes.size()); ++NodeIndex)
			{
				const RoadNode& Node = Graph.Nodes[size_t(NodeIndex)];
				if (!HasRecipe(Node))
				{
					continue;
				}
				for (const int32_t EdgeIndex : Node.Edges)
				{
					const RoadEdge& E = Graph.Edges[size_t(EdgeIndex)];
					const bool bAtEnd = E.EndNode == NodeIndex;
					if (!GivesWayAt(Graph, EdgeIndex, NodeIndex) || E.Points.size() < 2)
					{
						continue;
					}
					std::vector<Vec2> Walk(E.Points);
					if (bAtEnd)
					{
						std::reverse(Walk.begin(), Walk.end());
					}
					// walking out from the node, the first point clear of every other road's tarmac here (and 20 cm)
					double Walked = 0.0, Found = -1.0;
					for (size_t i = 0; i + 1 < Walk.size() && Found < 0.0 && Walked < 4000.0; ++i)
					{
						const double Length = georoads::Distance(Walk[i], Walk[i + 1]);
						for (double T = 0.0; T < Length && Found < 0.0; T += 25.0)
						{
							const Vec2 Q = Walk[i] + (Walk[i + 1] - Walk[i]) * (T / Length);
							bool bOn = false;
							for (const int32_t Other : Node.Edges)
							{
								const RoadEdge& O = Graph.Edges[size_t(Other)];
								for (size_t k = 0; Other != EdgeIndex && !bOn && k + 1 < O.Points.size(); ++k)
								{
									bOn = SegmentDistance(Q, O.Points[k], O.Points[k + 1]) < O.HalfWidth + 20.0;
								}
							}
							Found = bOn ? -1.0 : Walked + T;
						}
						Walked += Length;
					}
					if (Found > 0.0 && Found + 100.0 < EdgeLength(E) * 0.5)
					{
						MeetsAt[size_t(EdgeIndex) * 2 + (bAtEnd ? 1 : 0)] = Found;
					}
				}
			}
		}
		auto EndAt = [&](int32_t EdgeIndex, bool bAtEnd)
		{
			const double Meets = MeetsAt[size_t(EdgeIndex) * 2 + (bAtEnd ? 1 : 0)];
			if (Meets > 0.0)
			{
				return Meets;
			}
			const RoadEdge& E = Graph.Edges[size_t(EdgeIndex)];
			const int32_t Plate = bAtEnd ? E.PlateAtEnd : E.PlateAtStart;
			const float Mouth = bAtEnd ? E.MouthAtEnd : E.MouthAtStart;
			return Plate >= 0 && Mouth < 1.0e8f ? double(Mouth) : bAtEnd ? EndTrim[size_t(EdgeIndex)] : StartTrim[size_t(EdgeIndex)];
		};

		// --- where smaller roads meet bigger ones: a stop line, and a short no overtaking line before it. At a T-junction or
		// crossroads built to its template, on the road the template says gives way, whatever its size (by size alone two
		// streets of one class met with no line at all: 9 in 10 of those missing, 2026-11-22) ---
		struct Stop { int32_t Edge; bool bAtEnd; double At; };
		std::vector<Stop> Stops;
		std::vector<std::vector<Range>> ApproachLines(Graph.Edges.size());	// per edge: ranges along the edge (cm from its first point) of solid centre line
		for (int32_t NodeIndex = 0; NodeIndex < static_cast<int32_t>(Graph.Nodes.size()); ++NodeIndex)
		{
			const RoadNode& Node = Graph.Nodes[NodeIndex];
			if (Node.Edges.size() < 3)
			{
				continue;
			}
			int32_t Top = 0;
			for (const int32_t EdgeIndex : Node.Edges)
			{
				Top = std::max(Top, Ctx.Design(Graph.Edges[EdgeIndex]).Rank);
			}
			const bool bTemplate = HasRecipe(Node);
			for (const int32_t EdgeIndex : Node.Edges)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const bool bAtEnd = Edge.EndNode == NodeIndex;
				// gives way here (the template's word, else smaller than the biggest road here), surfaced, and bringing traffic
				// into the junction
				const bool bGivesWay = bTemplate ? GivesWayAt(Graph, EdgeIndex, NodeIndex) : Ctx.Design(Edge).Rank < Top;
				if (!bGivesWay || InsidePlate(EdgeIndex) || Edge.Kind == georoads::Surface::Loose || Edge.bBridge || (Edge.bOneway && !bAtEnd) || Edge.HalfWidth < 150.0f)
				{
					continue;
				}
				// just short of the junction surface (on a plate: just outside its mouth); the dividing line before it turns
				// solid for the last 12 m (rural) or 9 m (town)
				const double Length = EdgeLength(Edge);
				const int32_t Plate = bAtEnd ? Edge.PlateAtEnd : Edge.PlateAtStart;
				const double Back = EndAt(EdgeIndex, bAtEnd) + (Plate >= 0 ? 40.0 : 150.0);
				if (Back + 100.0 > Length)
				{
					continue;
				}
				const double At = bAtEnd ? Length - Back : Back;
				Stops.push_back({ EdgeIndex, bAtEnd, At });
				if (!Edge.bOneway && IsMarkedClass(Edge.Highway) && Edge.HalfWidth * 2.0f >= 550.0f)
				{
					// SA: the dividing line turns solid for the last 12 m (rural) or 9 m; UK: a warning line of at least 5
					// marks (6 m module) or 7 (9 m module) before the give way line
					const double Run = bUK ? (IsFastUK(Edge) ? 6300.0 : 3000.0) : Ctx.IsRural(Edge) ? 1200.0 : 900.0;
					ApproachLines[EdgeIndex].push_back({ bAtEnd ? std::max(0.0, At - Run) : At, bAtEnd ? At : std::min(Length, At + Run) });
				}
			}
		}

		// --- the census of junctions for the lines, a readout only (the owner, 2026-11-22: "multiple algorithms for laying out
		// the lines ... intersections and circles are going to be a bit more tricky"). Per kind of junction (Node.Place): how
		// many, how many roads come into them, and against the plate each is built on: where the lines stop now (the old
		// trim) beside where the plate's mouth is; and whether the stop line goes on the road the junction's template says
		// gives way. Changes nothing. ---
		if (Options.Log)
		{
			constexpr int32_t NumKinds = 13;
			const char* Names[NumKinds] = { "none (a road's end or carrying on)", "T-junction", "crossroads", "roundabout", "off-ramp",
				"on-ramp", "onto a dual road", "dual road's end", "fork", "slip lane", "no road through", "levels meet", "busy (5+)" };
			struct Count
			{
				int32_t Nodes = 0, Built = 0, Ends = 0, OnPlate = 0, IntoPlate = 0, Short = 0, Wild = 0, StopAgree = 0, StopRankOnly = 0, StopGivesWayOnly = 0;
				int32_t MissSameSize = 0, MissShort = 0, MissNarrow = 0, MissOther = 0;
				std::vector<double> Off;
			};
			Count Counts[NumKinds];
			std::vector<uint8_t> StopAt(Graph.Edges.size() * 2, 0);
			for (const Stop& S : Stops)
			{
				StopAt[size_t(S.Edge) * 2 + (S.bAtEnd ? 1 : 0)] = 1;
			}
			for (int32_t NodeIndex = 0; NodeIndex < static_cast<int32_t>(Graph.Nodes.size()); ++NodeIndex)
			{
				const RoadNode& Node = Graph.Nodes[NodeIndex];
				const int32_t K = std::min(int32_t(Node.Place), NumKinds - 1);
				if (Node.Place == georoads::PlaceKind::None && Node.Edges.size() < 3)
				{
					continue;
				}
				Count& C = Counts[K];
				++C.Nodes;
				C.Built += Node.bBuilt ? 1 : 0;
				for (const int32_t EdgeIndex : Node.Edges)
				{
					const RoadEdge& Edge = Graph.Edges[EdgeIndex];
					if (Edge.Kind == georoads::Surface::Loose || Edge.Highway == "raceway")
					{
						continue;
					}
					const bool bAtEnd = Edge.EndNode == NodeIndex;
					++C.Ends;
					const int32_t Plate = bAtEnd ? Edge.PlateAtEnd : Edge.PlateAtStart;
					if (Plate >= 0)
					{
						++C.OnPlate;
						const double Mouth = bAtEnd ? Edge.MouthAtEnd : Edge.MouthAtStart;
						const double Trim = Node.Edges.size() == 2 ? 0.0 : EndAt(EdgeIndex, bAtEnd);
						C.IntoPlate += Trim < Mouth - 50.0 ? 1 : 0;
						C.Short += Trim > Mouth + 200.0 ? 1 : 0;
						C.Wild += std::abs(Trim - Mouth) > 5000.0 ? 1 : 0;	// (over 50 m apart: one of the two is no measure)
						C.Off.push_back(std::abs(Trim - Mouth));
					}
					const bool bStop = StopAt[size_t(EdgeIndex) * 2 + (bAtEnd ? 1 : 0)] != 0;
					const bool bGives = HasRecipe(Node) ? GivesWayAt(Graph, EdgeIndex, NodeIndex) && !(Edge.bOneway && !bAtEnd)
						: (bAtEnd ? Edge.bGivesWayAtEnd : Edge.bGivesWayAtStart);
					C.StopAgree += bStop && bGives ? 1 : 0;
					C.StopRankOnly += bStop && !bGives ? 1 : 0;
					C.StopGivesWayOnly += !bStop && bGives ? 1 : 0;
					if (!bStop && bGives)
					{
						int32_t Top = 0;
						for (const int32_t Other : Node.Edges)
						{
							Top = std::max(Top, Ctx.Design(Graph.Edges[Other]).Rank);
						}
						const double Back = EndAt(EdgeIndex, bAtEnd) + 40.0;
						(InsidePlate(EdgeIndex) ? C.MissOther : Ctx.Design(Edge).Rank >= Top && !Node.bBuilt ? C.MissSameSize : Edge.HalfWidth < 150.0f ? C.MissNarrow
							: Back + 100.0 > EdgeLength(Edge) ? C.MissShort : C.MissOther) += 1;
					}
				}
			}
			double Ring = 0.0, Ramps = 0.0;
			for (const RoadEdge& Edge : Graph.Edges)
			{
				Ring += Edge.bRoundabout ? EdgeLength(Edge) / 100.0 : 0.0;
				Ramps += Edge.Role == georoads::RoadRole::Ramp || Edge.Role == georoads::RoadRole::SlipLane ? EdgeLength(Edge) / 100.0 : 0.0;
			}
			for (int32_t K = 0; K < NumKinds; ++K)
			{
				Count& C = Counts[K];
				if (C.Nodes == 0)
				{
					continue;
				}
				std::sort(C.Off.begin(), C.Off.end());
				const double Median = C.Off.empty() ? 0.0 : C.Off[C.Off.size() / 2];
				Options.Log(georoads::Format("[MarkingJoins] %s: %d junctions (%d built to their template), %d roads in; %d on a plate: lines "
					"run into the plate at %d, stop over 2 m short of it at %d, %.1f m off its mouth typically (over 50 m off at %d); stop line where the "
					"recipe says give way %d, by size only %d, missing %d (as big as the road through %d, too short %d, too narrow %d, other %d)",
					Names[K], C.Nodes, C.Built, C.Ends, C.OnPlate, C.IntoPlate, C.Short, Median / 100.0, C.Wild,
					C.StopAgree, C.StopRankOnly, C.StopGivesWayOnly, C.MissSameSize, C.MissShort, C.MissNarrow, C.MissOther));
			}
			int32_t Meets = 0, Givers = 0;
			double MeetsPast = 0.0;
			for (int32_t E = 0; E < static_cast<int32_t>(Graph.Edges.size()); ++E)
			{
				for (int32_t End = 0; End < 2; ++End)
				{
					const RoadEdge& Edge = Graph.Edges[size_t(E)];
					const int32_t Node = End ? Edge.EndNode : Edge.StartNode;
					if (Node < 0 || !HasRecipe(Graph.Nodes[size_t(Node)]) || Graph.Nodes[size_t(Node)].Edges.size() < 3 || !GivesWayAt(Graph, E, Node))
					{
						continue;
					}
					++Givers;
					const double M = MeetsAt[size_t(E) * 2 + size_t(End)];
					if (M > 0.0)
					{
						++Meets;
						const int32_t Plate = End ? Edge.PlateAtEnd : Edge.PlateAtStart;
						MeetsPast += Plate >= 0 ? double(End ? Edge.MouthAtEnd : Edge.MouthAtStart) - M : 0.0;
					}
				}
			}
			Options.Log(georoads::Format("[MarkingJoins] roads giving way at a template's junction: %d, their lines run on to the road through at %d "
				"(on average %.1f m past the plate's mouth)", Givers, Meets, Meets > 0 ? MeetsPast / Meets / 100.0 : 0.0));
			Options.Log(georoads::Format("[MarkingJoins] roundabout rings %.0f m, ramps and slip lanes %.0f m; drawn today as plain roads", Ring, Ramps));
		}

		// --- lines along the roads: each chain into its own meshes, joined in chain order (the same every time) ---
		const std::vector<Chain> Chains = BuildChains(Graph);
		struct ChainLines
		{
			MeshData White, Yellow;
			int32_t Zones = 0;
		};
		std::vector<ChainLines> Lines(Chains.size());
		ParallelFor(static_cast<int32_t>(Chains.size()), [&](int32_t ChainIndex)
		{
			const Chain& C = Chains[ChainIndex];
			if (C.Points.size() < 2)
			{
				return;
			}
			bool bAnyMarked = false;
			for (const Chain::Piece& Piece : C.Pieces)
			{
				bAnyMarked |= IsMarkedClass(Graph.Edges[Piece.Edge].Highway) && Graph.Edges[Piece.Edge].Kind != georoads::Surface::Loose;
			}

			MeshData& LocalWhite = Lines[ChainIndex].White;
			MeshData& LocalYellow = Lines[ChainIndex].Yellow;
			Painter Paint{ Surface, C, nullptr };

			// no overtaking zones for each direction (only needed where there's a dividing line)
			std::vector<Range> ZonesForward, ZonesBackward;
			std::vector<Range> WarningZones;	// UK: where the centre line becomes a warning line (sight short of W either way)
			if (bAnyMarked)
			{
				double MaxSight = 0.0;
				for (const Chain::Piece& Piece : C.Pieces)
				{
					MaxSight = std::max(MaxSight, Ctx.NeededSight(Graph.Edges[Piece.Edge], true));
				}
				const std::vector<double> Forward = SightAhead(Ctx, C.Points, C.Heights, C.Along, C.SegmentEdge, MaxSight);

				// the other way: the same chain read backwards
				std::vector<Vec2> P;
				std::vector<float> Z;
				std::vector<double> S;
				std::vector<int32_t> E;
				const int32_t N = static_cast<int32_t>(C.Points.size());
				for (int32_t i = N - 1; i >= 0; --i)
				{
					P.push_back(C.Points[i]);
					Z.push_back(C.Heights[i]);
					S.push_back(C.Length() - C.Along[i]);
					E.push_back(C.SegmentEdge[std::max(i - 1, 0)]);
				}
				const std::vector<double> Reversed = SightAhead(Ctx, P, Z, S, E, MaxSight);
				std::vector<double> Backward(N);
				for (int32_t i = 0; i < N; ++i)
				{
					Backward[i] = Reversed[N - 1 - i];
				}
				ZonesForward = NoOvertakingZones(Ctx, C, Forward, true);
				ZonesBackward = NoOvertakingZones(Ctx, C, Backward, false);
				if (bUK)
				{
					WarningZones = NoOvertakingZones(Ctx, C, Forward, true, true);
					const std::vector<Range> Back = NoOvertakingZones(Ctx, C, Backward, false, true);
					WarningZones.insert(WarningZones.end(), Back.begin(), Back.end());
					WarningZones = Merge(WarningZones);
				}
			}

			for (const Chain::Piece& Piece : C.Pieces)
			{
				const RoadEdge& Edge = Graph.Edges[Piece.Edge];
				if (Edge.Kind == georoads::Surface::Loose || Edge.Highway == "raceway" || InsidePlate(Piece.Edge))
				{
					continue;	// (a race track: no road's lines down it; a link inside a plate: the junction's)
				}
				// the stretch outside the junction surfaces at its ends, along the chain; where the road simply carries on
				// into the next piece (two roads at the node) the lines run straight across
				const int32_t FirstNode = Piece.bForward ? Edge.StartNode : Edge.EndNode, LastNode = Piece.bForward ? Edge.EndNode : Edge.StartNode;
				const bool bCarriesOnFirst = Graph.Nodes[FirstNode].Edges.size() == 2, bCarriesOnLast = Graph.Nodes[LastNode].Edges.size() == 2;
				const double TrimFirst = bCarriesOnFirst ? 0.0 : EndAt(Piece.Edge, !Piece.bForward);
				const double TrimLast = bCarriesOnLast ? 0.0 : EndAt(Piece.Edge, Piece.bForward);
				double S0 = Piece.Start + TrimFirst, S1 = Piece.End - TrimLast;
				// the road through a T-junction or crossroads built to its template (the chain carries on across it): its centre and
				// lane lines run on across; each edge line stops at the mouth only on the side a road joins from, and runs on along
				// the other (S0L/S1L the chain's left edge, S0R/S1R its right)
				double S0L = S0, S1L = S1, S0R = S0, S1R = S1;
				{
					const size_t PieceIndex = size_t(&Piece - C.Pieces.data());
					auto Away = [&](int32_t EdgeIndex, int32_t Node)
					{
						// (the way a road leaves a node, from the node to its point 5 m or more away)
						const RoadEdge& R = Graph.Edges[size_t(EdgeIndex)];
						const Vec2 From = Graph.Nodes[size_t(Node)].Position;
						const bool bFromStart = R.StartNode == Node;
						for (size_t k = 1; k < R.Points.size(); ++k)
						{
							const Vec2& Q = R.Points[bFromStart ? k : R.Points.size() - 1 - k];
							if (georoads::Distance(Q, From) >= 500.0 || k + 1 == R.Points.size())
							{
								return (Q - From).Normal();
							}
						}
						return Vec2(1.0, 0.0);
					};
					for (int32_t End = 0; End < 2; ++End)
					{
						const int32_t Node = End == 0 ? FirstNode : LastNode;
						const RoadNode& N = Graph.Nodes[size_t(Node)];
						const bool bChainOn = End == 0 ? PieceIndex > 0 : PieceIndex + 1 < C.Pieces.size();
						if (!bChainOn || N.Edges.size() < 3 || !HasRecipe(N) || GivesWayAt(Graph, Piece.Edge, Node))
						{
							continue;
						}
						const int32_t Neighbour = C.Pieces[End == 0 ? PieceIndex - 1 : PieceIndex + 1].Edge;
						// the chain's way at the node, and its left
						const Vec2 Heading = End == 0 ? Away(Piece.Edge, Node) : Away(Piece.Edge, Node) * -1.0;
						const Vec2 Left(Heading.Y, -Heading.X);
						bool bJoinLeft = false, bJoinRight = false;
						for (const int32_t Other : N.Edges)
						{
							if (Other == Piece.Edge || Other == Neighbour)
							{
								continue;
							}
							(georoads::Dot(Away(Other, Node), Left) > 0.0 ? bJoinLeft : bJoinRight) = true;
						}
						const double Trim = End == 0 ? TrimFirst : TrimLast;
						if (End == 0)
						{
							S0 = Piece.Start;
							S0L = bJoinLeft ? Piece.Start + Trim : Piece.Start;
							S0R = bJoinRight ? Piece.Start + Trim : Piece.Start;
						}
						else
						{
							S1 = Piece.End;
							S1L = bJoinLeft ? Piece.End - Trim : Piece.End;
							S1R = bJoinRight ? Piece.End - Trim : Piece.End;
						}
					}
				}
				if (S1 - S0 < 100.0)
				{
					continue;
				}
				auto EdgeSpan = [&](bool bChainLeft) { return bChainLeft ? Range{ S0L, S1L } : Range{ S0R, S1R }; };

				const bool bRural = Ctx.IsRural(Edge);
				const float Width = Edge.HalfWidth * 2.0f;
				// shoulders on the chain's left and right
				const float LeftShoulder = Piece.bForward ? Edge.ShoulderLeft : Edge.ShoulderRight;
				const float RightShoulder = Piece.bForward ? Edge.ShoulderRight : Edge.ShoulderLeft;
				const double LeftEdge = Edge.HalfWidth - LeftShoulder, RightEdge = -(Edge.HalfWidth - RightShoulder);
				const float Travelled = Width - LeftShoulder - RightShoulder;

				// near a taper each line keeps its share of the way across between the edge lines
				const double PieceLength = Piece.End - Piece.Start;
				const bool bForward = Piece.bForward;
				const double PieceStart = Piece.Start;
				Paint.Remap = [&Edge, bForward, PieceStart, PieceLength, LeftEdge, RightEdge](double S, double Offset)
				{
					const double Along = bForward ? S - PieceStart : PieceLength - (S - PieceStart);
					const double Half = Edge.HalfWidthAt(Along, PieceLength);
					const double LeftNow = Half - (bForward ? Edge.ShoulderLeftAt(Along, PieceLength) : Edge.ShoulderRightAt(Along, PieceLength));
					const double RightNow = -(Half - (bForward ? Edge.ShoulderRightAt(Along, PieceLength) : Edge.ShoulderLeftAt(Along, PieceLength)));
					const double Across = LeftEdge - RightEdge;
					const double T = Across > 1.0 ? (Offset - RightEdge) / Across : 0.5;
					return RightNow + T * (LeftNow - RightNow);
				};

				// the stretch where the shoulder on the chain's left or right is wide enough for a yellow edge line, as a
				// range along the chain; X > Y when there's none
				auto ShoulderSpan = [&](bool bChainLeft)
				{
					Range Span{ 1.0, 0.0 };
					const Range Edges = EdgeSpan(bChainLeft);
					for (double S = Edges.X; S < Edges.Y + 200.0; S += 200.0)
					{
						const double At = std::min(S, Edges.Y);	// always ending exactly at the edge's end
						const double Along = bForward ? At - PieceStart : PieceLength - (At - PieceStart);
						const bool bEdgeLeft = bChainLeft == bForward;
						const float Shoulder = bEdgeLeft ? Edge.ShoulderLeftAt(Along, PieceLength) : Edge.ShoulderRightAt(Along, PieceLength);
						if (Shoulder >= SurfacedShoulder)
						{
							Span.X = Span.X > Span.Y ? At : Span.X;
							Span.Y = At;
						}
					}
					return Span;
				};

				// the stretches before give way / stop lines on this piece, along the chain
				std::vector<Range> Approaches;
				for (const Range& R : ApproachLines[Piece.Edge])
				{
					Approaches.push_back({ Piece.bForward ? Piece.Start + R.X : Piece.End - R.Y, Piece.bForward ? Piece.Start + R.Y : Piece.End - R.X });
				}

				if (!Edge.bOneway && Edge.Median > 0.0f)
				{
					// a dual carriageway built as one road: each half's lines as a one-way road's, back to back across the median
					// (a solid line along each side of it, white; North America's yellow), the lanes each way beside it
					const double Middle = Edge.Median * 0.5;
					auto& MedianLines = Options.bYellowCentre ? LocalYellow : LocalWhite;
					Paint.Line(MedianLines, S0, S1, Middle + LineWidth, LineWidth);
					Paint.Line(MedianLines, S0, S1, -(Middle + LineWidth), LineWidth);
					const Range LeftSpan = ShoulderSpan(true), RightSpan = ShoulderSpan(false);
					auto& EdgeLines = bUK || Options.bYellowCentre ? LocalWhite : LocalYellow;
					if (LeftSpan.X < LeftSpan.Y)
					{
						Paint.Line(EdgeLines, LeftSpan.X, LeftSpan.Y, LeftEdge - LineWidth, LineWidth);
					}
					if (RightSpan.X < RightSpan.Y)
					{
						Paint.Line(EdgeLines, RightSpan.X, RightSpan.Y, RightEdge + LineWidth, LineWidth);
					}
					const int32_t PerSide = std::max(1, Edge.Lanes / 2);
					for (const double Side : { 1.0, -1.0 })
					{
						const double Lane = ((Side > 0.0 ? LeftEdge : -RightEdge) - Middle) / PerSide;
						for (int32_t l = 1; l < PerSide; ++l)
						{
							Paint.Line(LocalWhite, S0, S1, Side * (Middle + l * Lane), LineWidth, bRural ? 200.0 : 150.0, bRural ? 400.0 : 300.0);
						}
					}
					continue;
				}

				if (bUK)
				{
					// UK (TSM ch. 5, docs/ROAD_RULES_UK.md): every line white; the 6 m module at 40 mph or less, 9 m above
					const bool bFast = IsFastUK(Edge);
					const bool bStreet = Edge.Highway == "residential" || Edge.Highway == "living_street" || Edge.Highway == "service";
					const bool bHardStrip = std::max(LeftShoulder, RightShoulder) >= 50.0f;
					const bool bMotorway = georoads::StartsWith(Edge.Highway, "motorway");
					// edge lines (1012.1): motorways, roads with hard strips, and fast (unlit, unkerbed) roads
					const bool bEdgeLines = bMotorway || bHardStrip || (bFast && !bStreet);
					const float EdgeWidth = bMotorway ? 20.0f : (Edge.SpeedKmh > 105.0f || bHardStrip) ? 15.0f : 10.0f;
					const float LaneWidthUK = Edge.SpeedKmh > 105.0f ? 15.0f : 10.0f;
					const double LaneDash = bFast ? 200.0 : 100.0, LaneGap = bFast ? 700.0 : 500.0;	// 1005.1 / 1005
					if (!Edge.bOneway)
					{
						if (IsMarkedClass(Edge.Highway) && Width >= 550.0f)
						{
							// centre line 1008.1 (3 m mark, 6 m gap) or 1008 (2/4); where the view ahead is short of W, and before a
							// give way line, the hazard warning line 1004.1 (6/3) or 1004 (4/2) instead: the same module, flipped
							std::vector<Range> Warn = WarningZones;
							Warn.insert(Warn.end(), Approaches.begin(), Approaches.end());
							const std::vector<Range> Merged = Merge(Warn);
							const float CentreWidth = Width >= 1000.0f || Edge.Lanes >= 3 ? 15.0f : 10.0f;
							Paint.Line(LocalWhite, S0, S1, 0.0, CentreWidth, bFast ? 300.0 : 200.0, bFast ? 600.0 : 400.0, &Merged);
							for (const Range& Zone : Merged)
							{
								Paint.Line(LocalWhite, std::max(S0, Zone.X), std::min(S1, Zone.Y), 0.0, CentreWidth, bFast ? 600.0 : 400.0, bFast ? 300.0 : 200.0);
							}
							// double white lines (1013.1): a solid line on the side of whoever may not overtake
							for (const Range& Zone : ZonesForward)
							{
								Paint.Line(LocalWhite, std::max(S0, Zone.X), std::min(S1, Zone.Y), PairOffset, LineWidth);
							}
							for (const Range& Zone : ZonesBackward)
							{
								Paint.Line(LocalWhite, std::max(S0, Zone.X), std::min(S1, Zone.Y), -PairOffset, LineWidth);
							}
						}
						if (bEdgeLines)
						{
							Paint.Line(LocalWhite, S0L, S1L, LeftEdge - EdgeWidth, EdgeWidth);
							Paint.Line(LocalWhite, S0R, S1R, RightEdge + EdgeWidth, EdgeWidth);
						}
						const int32_t PerSide = Edge.Lanes / 2;
						const double Lane = Travelled / std::max(Edge.Lanes, 1);
						for (int32_t l = 1; l < PerSide; ++l)
						{
							Paint.Line(LocalWhite, S0, S1, l * Lane, LaneWidthUK, LaneDash, LaneGap);
							Paint.Line(LocalWhite, S0, S1, -l * Lane, LaneWidthUK, LaneDash, LaneGap);
						}
					}
					else
					{
						const double DriverLeft = Piece.bForward ? LeftEdge : RightEdge;
						const double DriverRight = Piece.bForward ? RightEdge : LeftEdge;
						const double Inward = Piece.bForward ? 1.0 : -1.0;
						const bool bDivided = bMotorway || georoads::StartsWith(Edge.Highway, "trunk") || georoads::StartsWith(Edge.Highway, "primary");
						if (bEdgeLines)
						{
							const Range Span = EdgeSpan(Piece.bForward);
							Paint.Line(LocalWhite, Span.X, Span.Y, DriverLeft - Inward * EdgeWidth, EdgeWidth);
						}
						if (bDivided && !georoads::EndsWith(Edge.Highway, "_link"))
						{
							const Range Span = EdgeSpan(!Piece.bForward);
							Paint.Line(LocalWhite, Span.X, Span.Y, DriverRight + Inward * LineWidth, bMotorway ? 20.0f : LineWidth);
						}
						const double Lane = Travelled / std::max(Edge.Lanes, 1);
						for (int32_t l = 1; l < Edge.Lanes; ++l)
						{
							Paint.Line(LocalWhite, S0, S1, DriverLeft - Inward * l * Lane, LaneWidthUK, LaneDash, LaneGap);
						}
					}
					continue;
				}

				if (!Edge.bOneway)
				{
					// two-way: dividing line where wide enough on through roads, no overtaking lines beside it; yellow edge
					// lines where there are shoulders; lane lines between lanes going the same way
					if (IsMarkedClass(Edge.Highway) && Width >= 550.0f)
					{
						const bool bMultiLane = Edge.Lanes >= 4;
						const double Dash = bMultiLane ? (bRural ? 600.0 : 450.0) : (bRural ? 400.0 : 300.0);
						const double Gap = bMultiLane ? Dash : (bRural ? 800.0 : 600.0);
						auto& Centre = Options.bYellowCentre ? LocalYellow : LocalWhite;	// (North America: the centre lines yellow)
						Paint.Line(Centre, S0, S1, 0.0, MainLineWidth, Dash, Gap, &Approaches);
						// (each direction's no-overtaking line on its own side: mirrored where traffic keeps right)
						const double Side = Options.bDriveLeft ? 1.0 : -1.0;
						for (const Range& Zone : ZonesForward)
						{
							Paint.Line(Centre, std::max(S0, Zone.X), std::min(S1, Zone.Y), PairOffset * Side, LineWidth);
						}
						for (const Range& Zone : ZonesBackward)
						{
							Paint.Line(Centre, std::max(S0, Zone.X), std::min(S1, Zone.Y), -PairOffset * Side, LineWidth);
						}
					}
					const Range LeftSpan = ShoulderSpan(true), RightSpan = ShoulderSpan(false);
					auto& EdgeLines = Options.bYellowCentre ? LocalWhite : LocalYellow;	// (North America: the edges white)
					if (LeftSpan.X < LeftSpan.Y)
					{
						Paint.Line(EdgeLines, LeftSpan.X, LeftSpan.Y, LeftEdge - LineWidth, LineWidth);
					}
					if (RightSpan.X < RightSpan.Y)
					{
						Paint.Line(EdgeLines, RightSpan.X, RightSpan.Y, RightEdge + LineWidth, LineWidth);
					}
					const int32_t PerSide = Edge.Lanes / 2;
					if (PerSide >= 2)
					{
						const double Lane = Travelled / Edge.Lanes;
						for (int32_t l = 1; l < PerSide; ++l)
						{
							Paint.Line(LocalWhite, S0, S1, l * Lane, LineWidth, bRural ? 200.0 : 150.0, bRural ? 400.0 : 300.0);
							Paint.Line(LocalWhite, S0, S1, -l * Lane, LineWidth, bRural ? 200.0 : 150.0, bRural ? 400.0 : 300.0);
						}
					}
				}
				else
				{
					// one-way: yellow edge on the outside (the driver's left keeping left), white edge by the median of a divided
					// road, lane lines (keeping right: all mirrored)
					const bool bOutsideLeft = Piece.bForward == Options.bDriveLeft;
					const double DriverLeft = bOutsideLeft ? LeftEdge : RightEdge;
					const double DriverRight = bOutsideLeft ? RightEdge : LeftEdge;
					const double Inward = bOutsideLeft ? 1.0 : -1.0;	// from the outside towards the median, along the chain's left
					const bool bDivided = georoads::StartsWith(Edge.Highway, "motorway") || georoads::StartsWith(Edge.Highway, "trunk") || georoads::StartsWith(Edge.Highway, "primary");
					const Range DriverLeftSpan = Edge.Highway == "motorway" ? EdgeSpan(bOutsideLeft) : ShoulderSpan(bOutsideLeft);
					// (North America: the outside edge, the driver's right, white; the left edge, by the median, yellow on every
					// one-way road)
					if (DriverLeftSpan.X < DriverLeftSpan.Y)
					{
						Paint.Line(Options.bYellowCentre ? LocalWhite : LocalYellow, DriverLeftSpan.X, DriverLeftSpan.Y, DriverLeft - Inward * LineWidth, LineWidth);
					}
					if ((bDivided && !georoads::EndsWith(Edge.Highway, "_link")) || Options.bYellowCentre)
					{
						const Range Span = EdgeSpan(!bOutsideLeft);
						Paint.Line(Options.bYellowCentre ? LocalYellow : LocalWhite, Span.X, Span.Y, DriverRight + Inward * LineWidth, LineWidth);
					}
					if (Edge.Lanes >= 2)
					{
						const double Lane = Travelled / Edge.Lanes;
						for (int32_t l = 1; l < Edge.Lanes; ++l)
						{
							Paint.Line(LocalWhite, S0, S1, DriverLeft - Inward * l * Lane, LineWidth, 200.0, 400.0);
						}
					}
				}
			}
			Lines[ChainIndex].Zones = static_cast<int32_t>(ZonesForward.size() + ZonesBackward.size());
		});
		int32_t NumZones = 0;
		for (const ChainLines& Chain : Lines)
		{
			AppendMesh(White, Chain.White);
			AppendMesh(Options.bWhiteEdges ? White : Yellow, Chain.Yellow);	// (most of the world: its edge lines white)
			NumZones += Chain.Zones;
		}

		// --- stop lines across the approach lanes, and the solid line before them ---
		for (const Stop& S : Stops)
		{
			const RoadEdge& Edge = Graph.Edges[S.Edge];
			const std::vector<Vec2>& P = Edge.Points;
			const bool bRural = Ctx.IsRural(Edge);
			const double At = S.At;

			// a one-edge chain to paint with
			Chain Single;
			for (size_t i = 0; i < P.size(); ++i)
			{
				Single.Along.push_back(i == 0 ? 0.0 : Single.Along.back() + georoads::Distance(P[i - 1], P[i]));
				Single.Points.push_back(P[i]);
				Single.Heights.push_back(i < Edge.Heights.size() ? Edge.Heights[i] : 0.0f);
				Single.SegmentEdge.push_back(S.Edge);
			}
			const Painter Paint{ Surface, Single, nullptr };
			const float Thickness = bRural ? 50.0f : 30.0f;

			// across the lanes coming in: the left half of a two-way road (seen arriving), the whole of a one-way one
			const double Left = Edge.HalfWidth - Edge.ShoulderLeft, Right = -(Edge.HalfWidth - Edge.ShoulderRight);
			double From = 0.0, To = 0.0;
			if (Edge.bOneway)
			{
				From = Right;
				To = Left;
			}
			else if (S.bAtEnd)
			{
				From = 0.0;
				To = Left;
			}
			else
			{
				From = Right;
				To = 0.0;
			}
			// the stop line runs across the road: painted as side-by-side strips along it, together as wide as the lanes
			// coming in and as thick as the line
			if (bUK)
			{
				// UK give way line (1003A): two broken lines across, each 200 mm, 300 mm apart, 600 mm marks with 300 mm gaps
				const double Back = S.bAtEnd ? -50.0 : 50.0;	// the second line, further from the junction
				for (const double Row : { At, At + Back })
				{
					for (double Offset = From + 10.0; Offset < To - 5.0; Offset += 20.0)
					{
						if (std::fmod(Offset - From, 90.0) < 60.0)
						{
							Paint.Line(White, Row - 10.0, Row + 10.0, Offset, 20.0f);
						}
					}
				}
				continue;
			}
			for (double Offset = From + 10.0; Offset < To - 5.0; Offset += 20.0)
			{
				Paint.Line(White, At - Thickness * 0.5, At + Thickness * 0.5, Offset, 20.0f);
			}

			// the solid line before it, instead of the broken dividing line
			for (const Range& R : ApproachLines[S.Edge])
			{
				Paint.Line(White, R.X, R.Y, 0.0, MainLineWidth);
			}
		}

		if (Options.Log)
		{
			Options.Log(georoads::Format("[Markings] %d roads followed, %d no overtaking zones, %d stop lines; %d white and %d yellow line triangles, %.2f s",
				int32_t(Chains.size()), NumZones, int32_t(Stops.size()), int32_t(White.Indices.size() / 3), int32_t(Yellow.Indices.size() / 3),
				std::chrono::duration<double>(std::chrono::steady_clock::now() - StartTime).count()));
		}
	}
}
