// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadPlaces.h"
#include "RoadAlign.h"
#include "RoadCarriageways.h"
#include "RoadDualEnds.h"
#include "RoadDesign.h"
#include "RoadRamps.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace georoads
{
	namespace
	{
		constexpr double Pi = 3.14159265358979;
		constexpr double OutOfRound = 0.15;	// the drawn ring within this share of its radius of a circle is drawn as one (more: an oval, as mapped)
		constexpr double Splitter = 150.0;	// cm round the ring's outer edge between two neighbouring roads' mouths (a splitter island's)
		constexpr double RingStep = 200.0;	// cm between a circle's points
		constexpr double MaxRadius = 5000.0;	// cm: a normal roundabout is 100 m across at most (UK DMRB CD 116); a bigger ring is a gyratory

		/** A roundabout's ring: its pieces and the nodes on it */
		struct Ring
		{
			std::vector<int32_t> Edges;
			std::set<int32_t> Nodes;
			bool bClosed = false;
		};

		std::vector<Ring> FindRings(const RoadGraph& Graph)
		{
			const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
			std::vector<int32_t> Parent(NumEdges);
			for (int32_t i = 0; i < NumEdges; ++i)
			{
				Parent[i] = i;
			}
			auto Find = [&Parent](int32_t i) { while (Parent[i] != i) { i = Parent[i] = Parent[Parent[i]]; } return i; };
			for (const RoadNode& Node : Graph.Nodes)
			{
				int32_t First = -1;
				for (const int32_t Edge : Node.Edges)
				{
					if (Graph.Edges[Edge].bRoundabout)
					{
						if (First < 0)
						{
							First = Edge;
						}
						else
						{
							Parent[Find(Edge)] = Find(First);
						}
					}
				}
			}
			std::unordered_map<int32_t, size_t> Index;
			std::vector<Ring> Rings;
			for (int32_t Edge = 0; Edge < NumEdges; ++Edge)
			{
				const RoadEdge& Road = Graph.Edges[Edge];
				if (!Road.bRoundabout || Road.StartNode == Road.EndNode || Road.Points.size() < 2)
				{
					continue;
				}
				const auto [It, bNew] = Index.emplace(Find(Edge), Rings.size());
				if (bNew)
				{
					Rings.emplace_back();
				}
				Ring& R = Rings[It->second];
				R.Edges.push_back(Edge);
				R.Nodes.insert(Road.StartNode);
				R.Nodes.insert(Road.EndNode);
			}
			// (closed: every node on it has two of its pieces)
			for (Ring& R : Rings)
			{
				std::unordered_map<int32_t, int32_t> Uses;
				for (const int32_t Edge : R.Edges)
				{
					++Uses[Graph.Edges[Edge].StartNode];
					++Uses[Graph.Edges[Edge].EndNode];
				}
				R.bClosed = R.Edges.size() >= 2 && std::all_of(Uses.begin(), Uses.end(), [](const auto& U) { return U.second == 2; });
			}
			return Rings;
		}

		/** The tunnel template: a road underground is drawn by hand from below ground (nobody could trace it from the air), and its line comes out
		 *  kinked: Monaco's tunnels turned up to 50 degrees in 10 m where the real ones curve smoothly. Each is laid as a road
		 *  is: its points spread evenly (every FairStep), then faired: each moved towards where its neighbours two either
		 *  side would put it on a straight or evenly bending line (the fourth difference to nothing), held lightly to the
		 *  map's line and never further from it than FairReach; beyond each end, the road it carries straight on from there
		 *  stands in for its next points, so it leaves and meets its junctions in line with them. The road editor's "flow"
		 *  (road_editor.gd, L) is the same. Roads in the open (traced from photos), roundabouts and short links stay as mapped */
		void LayTunnels(RoadGraph& Graph, const LogFn& Log)
		{
			constexpr double FairStep = 400.0;		// cm between a faired road's points
			constexpr double MinLength = 2000.0;	// cm: shorter roads (links in junctions) stay as mapped
			constexpr double FairReach = 400.0;		// cm a point may move from the map's line, at most
			constexpr int32_t Rounds = 300;
			constexpr double Fair = 0.04, Hold = 0.005;
			int32_t Faired = 0;
			double Most = 0.0;
			for (int32_t EdgeIndex = 0; EdgeIndex < static_cast<int32_t>(Graph.Edges.size()); ++EdgeIndex)
			{
				RoadEdge& Edge = Graph.Edges[EdgeIndex];
				if (!(Edge.bTunnel || Edge.Layer < 0) || Edge.bRoundabout || Edge.StartNode == Edge.EndNode || Edge.Points.size() < 2)
				{
					continue;
				}
				// (evenly spread)
				double Length = 0.0;
				for (size_t i = 0; i + 1 < Edge.Points.size(); ++i)
				{
					Length += Distance(Edge.Points[i], Edge.Points[i + 1]);
				}
				if (Length < MinLength)
				{
					continue;
				}
				const int32_t N = std::max(4, static_cast<int32_t>(std::lround(Length / FairStep)) + 1);
				std::vector<Vec2> P(N);
				{
					size_t Segment = 0;
					double SegmentStart = 0.0;
					for (int32_t k = 0; k < N; ++k)
					{
						const double Want = Length * k / (N - 1);
						while (Segment + 2 < Edge.Points.size() && SegmentStart + Distance(Edge.Points[Segment], Edge.Points[Segment + 1]) < Want)
						{
							SegmentStart += Distance(Edge.Points[Segment], Edge.Points[Segment + 1]);
							++Segment;
						}
						const double L = Distance(Edge.Points[Segment], Edge.Points[Segment + 1]);
						const double T = L > 1.0e-6 ? std::clamp((Want - SegmentStart) / L, 0.0, 1.0) : 0.0;
						P[k] = Edge.Points[Segment] + (Edge.Points[Segment + 1] - Edge.Points[Segment]) * T;
					}
					P.front() = Edge.Points.front();
					P.back() = Edge.Points.back();
				}
				const std::vector<Vec2> Mapped = P;
				// (beyond each end: where it would be carrying straight on from the road it joins there most in line)
				auto CarryOn = [&](int32_t Node, const Vec2& At, const Vec2& Next)
				{
					const Vec2 Out = (Next - At).Normal();
					const double Step = Distance(At, Next);
					Vec2 Best = At - (Next - At);
					double BestDot = 0.3;
					for (const int32_t Other : Graph.Nodes[Node].Edges)
					{
						const RoadEdge& Road = Graph.Edges[Other];
						if (Other == EdgeIndex || Road.Points.size() < 2)
						{
							continue;
						}
						const Vec2 Beside = Road.StartNode == Node ? Road.Points[1] : Road.Points[Road.Points.size() - 2];
						const Vec2 In = (At - Beside).Normal();
						const double D = Dot(In, Out);
						if (D > BestDot)
						{
							BestDot = D;
							Best = At + In * Step;
						}
					}
					return Best;
				};
				const Vec2 Before = CarryOn(Edge.StartNode, P[0], P[1]);
				const Vec2 After = CarryOn(Edge.EndNode, P[N - 1], P[N - 2]);
				std::vector<Vec2> Q(N);
				for (int32_t Round = 0; Round < Rounds; ++Round)
				{
					Q = P;
					for (int32_t i = 1; i + 1 < N; ++i)
					{
						const Vec2 A = i >= 2 ? P[i - 2] : Before;
						const Vec2 D = i + 2 < N ? P[i + 2] : After;
						const Vec2 Fourth = A - P[i - 1] * 4.0 + P[i] * 6.0 - P[i + 1] * 4.0 + D;
						Vec2 Next = P[i] - Fourth * Fair + (Mapped[i] - P[i]) * Hold;
						const Vec2 Off = Next - Mapped[i];
						if (Off.Size() > FairReach)
						{
							Next = Mapped[i] + Off * (FairReach / Off.Size());
						}
						Q[i] = Next;
					}
					std::swap(P, Q);
				}
				for (int32_t i = 0; i < N; ++i)
				{
					Most = std::max(Most, Distance(P[i], Mapped[i]));
				}
				Edge.Points = std::move(P);
				++Faired;
			}
			if (Log && Faired > 0)
			{
				Log(Format("[Roads] %d roads underground laid to flow (kinks of the hand-drawn map eased into curves, at most %.1f m off it)", Faired, Most / 100.0));
			}
		}

		/** The bend template: a road turns on an arc, never at a point. The map's line is a chain of straight pieces, and where
		 *  it turns at one of its points with long pieces either side (a mapper's few clicks round a bend) the road has a corner
		 *  no car can steer: Avenue de Fontvieille turned 43 degrees at one point. Each such point is laid as an engineer lays a
		 *  bend: an arc meeting both pieces along their own line (a fillet), as wide as fits in the halves of the two (the next
		 *  point's arc has the other halves), never passing more than MaxCut inside the map's point. Points drawn close together
		 *  (a curve traced with care) already are a curve: their arc would cut by under MinCut, and they stay as drawn. Tunnels
		 *  (laid to flow) and roundabouts (circles) have their own templates */
		void LayBends(RoadGraph& Graph, const LogFn& Log)
		{
			constexpr double MinTurn = 0.035;	// rad (2 degrees): straighter than this is straight on
			constexpr double MaxTurn = 2.6;		// rad (150 degrees): a hairpin sharper than this is kept as drawn
			constexpr double MinCut = 10.0;		// cm
			constexpr double MaxCut = 150.0;	// cm
			constexpr double ArcStep = 200.0;	// cm between an arc's points
			int32_t Corners = 0;
			double Most = 0.0;
			for (RoadEdge& Edge : Graph.Edges)
			{
				if (Edge.bTunnel || Edge.bRoundabout || Edge.Points.size() < 3)
				{
					continue;
				}
				const std::vector<Vec2>& P = Edge.Points;
				std::vector<Vec2> Out{ P.front() };
				auto Add = [&Out](const Vec2& Q)
				{
					if (Distance(Out.back(), Q) > 10.0)
					{
						Out.push_back(Q);
					}
				};
				for (size_t i = 1; i + 1 < P.size(); ++i)
				{
					const double LengthIn = Distance(P[i - 1], P[i]), LengthOn = Distance(P[i], P[i + 1]);
					if (LengthIn < 1.0 || LengthOn < 1.0)
					{
						Add(P[i]);
						continue;
					}
					const Vec2 In = (P[i] - P[i - 1]) * (1.0 / LengthIn), On = (P[i + 1] - P[i]) * (1.0 / LengthOn);
					const double Turn = std::acos(std::clamp(Dot(In, On), -1.0, 1.0));
					// (the arc's ends this far back along each piece from the point; it passes Tangent * tan(Turn / 4) inside it)
					const double Tangent = std::min({ 0.5 * LengthIn, 0.5 * LengthOn, MaxCut / std::tan(0.25 * Turn) });
					if (Turn < MinTurn || Turn > MaxTurn || Tangent * std::tan(0.25 * Turn) < MinCut)
					{
						Add(P[i]);
						continue;
					}
					const double Radius = Tangent / std::tan(0.5 * Turn);
					const double Side = In.X * On.Y - In.Y * On.X >= 0.0 ? 1.0 : -1.0;	// (+1 turning left)
					const Vec2 Start = P[i] - In * Tangent;
					const Vec2 Centre = Start + Vec2(-In.Y, In.X) * (Side * Radius);
					const Vec2 From = Start - Centre;
					const int32_t N = std::max(2, static_cast<int32_t>(std::ceil(Turn * Radius / ArcStep)));
					for (int32_t k = 0; k <= N; ++k)
					{
						const double A = Side * Turn * k / N;
						Add(Centre + Vec2(From.X * std::cos(A) - From.Y * std::sin(A), From.X * std::sin(A) + From.Y * std::cos(A)));
					}
					++Corners;
					Most = std::max(Most, Tangent * std::tan(0.25 * Turn));
				}
				Out.push_back(P.back());
				Edge.Points = std::move(Out);
			}
			if (Log && Corners > 0)
			{
				Log(Format("[Roads] bends: %d corners of the map's lines laid as arcs (at most %.1f m inside the map's point)", Corners, Most / 100.0));
			}
		}

		/** A ring sized for its roads: the map's ring, given its lanes, can leave no island in the middle and its roads' mouths
		 *  crowding each other (Giratoire Canton under Monaco: a ring 12 m across with 9.5 m of lanes, six roads joining it). It is
		 *  made as wide as its joins need: round its outer edge, each two neighbouring roads' mouths side by side; never less than
		 *  a real island in the middle. It grows out from its centre, the map stretched round it like a rubber sheet: the ring and
		 *  everything inside grow with it; beyond its outer edge every road and junction (at any level) is pushed out by less and
		 *  less, to nothing Blend further on, so whatever joins it, and the junctions just beyond, stay joined as the map has them.
		 *  Returns its radius after (the same: no need) */
		double GrowRing(RoadGraph& Graph, const Ring& R, const Vec2& Centre, double Radius, float RingHalf, bool bUnder)
		{
			constexpr double MinIsland = 200.0;		// cm, the island's radius at least (UK CD 116: a normal roundabout's island is 4 m across or more)
			// how far its radius may grow (cm, and times the map's): a ring underground was drawn from memory and may move further; one in
			// the open was traced from aerial photos and is mostly right
			constexpr double MaxGrowUnder = 1000.0, MaxScaleUnder = 2.0, MaxGrowOpen = 400.0, MaxScaleOpen = 1.25;
			constexpr double Blend = 3000.0;		// cm beyond its outer edge over which the stretch fades to nothing

			// the roads joining it: where round the ring (each node's mouth: its roads side by side), and how wide
			struct Mouth { double Angle; double Half; std::string Name; };
			std::vector<Mouth> Mouths;
			for (const int32_t Node : R.Nodes)
			{
				double Half = 0.0;
				std::string Name;
				for (const int32_t Edge : Graph.Nodes[Node].Edges)
				{
					const RoadEdge& Road = Graph.Edges[Edge];
					if (!Road.bRoundabout)
					{
						Half += Road.MaxHalfWidth();
						Name = Road.Name;
					}
				}
				if (Half > 0.0)
				{
					const Vec2 D = Graph.Nodes[Node].Position - Centre;
					Mouths.push_back({ std::atan2(D.Y, D.X), Half, Name });
				}
			}
			std::sort(Mouths.begin(), Mouths.end(), [](const Mouth& A, const Mouth& B) { return A.Angle < B.Angle; });
			double Needed = MinIsland + RingHalf;
			for (size_t i = 0; i < Mouths.size() && Mouths.size() >= 2; ++i)
			{
				const Mouth& A = Mouths[i];
				const Mouth& B = Mouths[(i + 1) % Mouths.size()];
				double Gap = B.Angle - A.Angle;
				if (Gap <= 0.0)
				{
					Gap += 2.0 * Pi;
				}
				if (!A.Name.empty() && A.Name == B.Name)
				{
					continue;	// (the two halves of one road, in and out: side by side as the map has them)
				}
				// (round the outer edge: the arc between the two nodes holds half of each mouth)
				Needed = std::max(Needed, (A.Half + B.Half) / std::max(Gap, 0.05) - RingHalf);
			}
			const double NewRadius = std::min({ Needed, Radius + (bUnder ? MaxGrowUnder : MaxGrowOpen), (bUnder ? MaxScaleUnder : MaxScaleOpen) * Radius });
			if (NewRadius < Radius + 50.0)
			{
				return Radius;
			}
			const double Outer = Radius + RingHalf, Push = (NewRadius - Radius) * (Outer / Radius);
			const double Reach = std::max(Blend, 2.5 * Push);	// (wide enough that the stretch never folds back)
			auto Warp = [&](Vec2& P)
			{
				const Vec2 D = P - Centre;
				const double Away = D.Size();
				if (Away < 1.0 || Away > Outer + Reach)
				{
					return;
				}
				const double T = std::clamp((Away - Outer) / Reach, 0.0, 1.0);
				const double NewAway = Away <= Outer ? Away * (Outer + Push) / Outer : Away + Push * (1.0 - T * T * (3.0 - 2.0 * T));
				P = Centre + D * (NewAway / Away);
			};
			for (RoadNode& Node : Graph.Nodes)
			{
				Warp(Node.Position);
			}
			for (RoadEdge& Road : Graph.Edges)
			{
				for (Vec2& P : Road.Points)
				{
					Warp(P);
				}
			}
			return NewRadius;
		}

		double Wrap(double Angle)	// (into -pi..pi)
		{
			while (Angle > Pi) { Angle -= 2.0 * Pi; }
			while (Angle < -Pi) { Angle += 2.0 * Pi; }
			return Angle;
		}

		/** A roundabout built to its template, or why it can't be: "" when it was */
		std::string BuildRoundabout(RoadGraph& Graph, const Ring& R, Vec2& OutCentre, bool& bGrown)
		{
			if (!R.bClosed)
			{
				return "its ring is not closed (cut by the map's edge, or not a ring)";
			}
			// its centre and radius along its middle, weighted by length; its lanes' half width
			Vec2 Centre;
			double Length = 0.0;
			float RingHalf = 0.0f;
			for (const int32_t Edge : R.Edges)
			{
				const std::vector<Vec2>& P = Graph.Edges[Edge].Points;
				for (size_t i = 0; i + 1 < P.size(); ++i)
				{
					const double L = Distance(P[i], P[i + 1]);
					Centre = Centre + (P[i] + P[i + 1]) * (0.5 * L);
					Length += L;
				}
				RingHalf = std::max(RingHalf, Graph.Edges[Edge].MaxHalfWidth());
			}
			if (Length < 1000.0)
			{
				return "its ring is under 10 m round";
			}
			Centre = Centre * (1.0 / Length);
			OutCentre = Centre;
			double Radius = 0.0, Furthest = 0.0;
			for (const int32_t Edge : R.Edges)
			{
				const std::vector<Vec2>& P = Graph.Edges[Edge].Points;
				for (size_t i = 0; i + 1 < P.size(); ++i)
				{
					Radius += Distance(Centre, (P[i] + P[i + 1]) * 0.5) * Distance(P[i], P[i + 1]);
				}
			}
			Radius /= Length;
			if (Radius > MaxRadius)
			{
				return Format("%.0f m across: a one-way system round a block (a gyratory), bigger than any roundabout", 2.0 * Radius / 100.0);
			}
			for (const int32_t Edge : R.Edges)
			{
				for (const Vec2& P : Graph.Edges[Edge].Points)
				{
					Furthest = std::max(Furthest, std::abs(Distance(Centre, P) - Radius));
				}
			}

			// one level: a ring in a tunnel is a tunnel all round (a ring is one place); its roads on the ring's (in the ground or
			// out of it), else it is two places on two levels (Rond-Point Canton: a ring in the open, its roads in tunnels)
			bool bTunnel = false;
			int32_t Layer = 0;
			for (const int32_t Edge : R.Edges)
			{
				if (Graph.Edges[Edge].bTunnel)
				{
					bTunnel = true;
					Layer = Graph.Edges[Edge].Layer;
				}
			}
			if (!bTunnel)
			{
				Layer = Graph.Edges[R.Edges[0]].Layer;
			}
			for (const int32_t Node : R.Nodes)
			{
				for (const int32_t Edge : Graph.Nodes[Node].Edges)
				{
					const RoadEdge& Road = Graph.Edges[Edge];
					if (!Road.bRoundabout && (Road.bTunnel != bTunnel || Road.bBridge))
					{
						return Road.bTunnel ? "its roads come in from tunnels to a ring in the open" : "its roads come in from the open (or a bridge) to a ring in a tunnel";
					}
				}
			}

			// sized for its roads (the ring, and the roads near it, stretched out from its centre)
			const double Grown = GrowRing(Graph, R, Centre, Radius, RingHalf, bTunnel || Layer < 0);
			bGrown = Grown > Radius;
			Furthest *= Grown / Radius;
			Radius = Grown;
			double Mouths = 0.0;
			int32_t NumMouths = 0;
			for (const int32_t Node : R.Nodes)
			{
				double Half = 0.0;
				for (const int32_t Edge : Graph.Nodes[Node].Edges)
				{
					const RoadEdge& Road = Graph.Edges[Edge];
					if (!Road.bRoundabout)
					{
						Half += Road.MaxHalfWidth();
					}
				}
				if (Half > 0.0)
				{
					Mouths += 2.0 * Half + Splitter;
					++NumMouths;
				}
			}
			if (Mouths > 2.0 * Pi * (Radius + RingHalf))
			{
				return Format("too small for its roads (%d mouths need %.0f m round its edge, it has %.0f m)", NumMouths, Mouths / 100.0, 2.0 * Pi * (Radius + RingHalf) / 100.0);
			}

			// built: one level, level all round (RingGrade, in the height solvers), and a circle where the map drew one
			for (const int32_t Edge : R.Edges)
			{
				RoadEdge& Road = Graph.Edges[Edge];
				Road.Template = RoadTemplate::Roundabout;
				Road.bTunnel = bTunnel;
				Road.Layer = Layer;
			}
			if (Furthest > OutOfRound * Radius)
			{
				return "";	// (an oval: kept as drawn)
			}
			for (const int32_t Node : R.Nodes)
			{
				const Vec2 Out = (Graph.Nodes[Node].Position - Centre).Normal();
				Graph.Nodes[Node].Position = Centre + Out * Radius;
				// (the roads joining it follow their end)
				for (const int32_t Edge : Graph.Nodes[Node].Edges)
				{
					RoadEdge& Road = Graph.Edges[Edge];
					if (Road.bRoundabout)
					{
						continue;
					}
					(Road.StartNode == Node ? Road.Points.front() : Road.Points.back()) = Graph.Nodes[Node].Position;
				}
			}
			for (const int32_t Edge : R.Edges)
			{
				RoadEdge& Road = Graph.Edges[Edge];
				// the way round it goes (the sweep of its drawn line), from its start node's angle to its end node's
				double Sweep = 0.0;
				for (size_t i = 0; i + 1 < Road.Points.size(); ++i)
				{
					const Vec2 A = Road.Points[i] - Centre, B = Road.Points[i + 1] - Centre;
					Sweep += Wrap(std::atan2(B.Y, B.X) - std::atan2(A.Y, A.X));
				}
				const Vec2 S = Graph.Nodes[Road.StartNode].Position - Centre, E = Graph.Nodes[Road.EndNode].Position - Centre;
				const double From = std::atan2(S.Y, S.X);
				double Turn = Wrap(std::atan2(E.Y, E.X) - From);
				if (Sweep > 0.0 && Turn <= 0.0) { Turn += 2.0 * Pi; }
				if (Sweep < 0.0 && Turn >= 0.0) { Turn -= 2.0 * Pi; }
				const int32_t N = std::max(1, static_cast<int32_t>(std::ceil(std::abs(Turn) * Radius / RingStep)));
				Road.Points.clear();
				for (int32_t k = 0; k <= N; ++k)
				{
					const double A = From + Turn * k / N;
					Road.Points.push_back(Centre + Vec2(std::cos(A), std::sin(A)) * Radius);
				}
				Road.Points.front() = Graph.Nodes[Road.StartNode].Position;
				Road.Points.back() = Graph.Nodes[Road.EndNode].Position;
			}
			return "";
		}

		/** The way a road leaves a node, over its first Reach (cm) */
		Vec2 Leaving(const RoadGraph& Graph, int32_t EdgeIndex, int32_t Node)
		{
			constexpr double Reach = 1000.0;
			const RoadEdge& Road = Graph.Edges[EdgeIndex];
			const bool bStart = Road.StartNode == Node;
			const int32_t N = static_cast<int32_t>(Road.Points.size());
			const Vec2 From = bStart ? Road.Points.front() : Road.Points.back();
			double Along = 0.0;
			for (int32_t k = 1; k < N; ++k)
			{
				const Vec2& A = Road.Points[bStart ? k - 1 : N - k];
				const Vec2& B = Road.Points[bStart ? k : N - 1 - k];
				Along += Distance(A, B);
				if (Along >= Reach || k == N - 1)
				{
					return (B - From).Normal();
				}
			}
			return Vec2();
		}

		/** The shape of a junction of three or four roads on one level: a T-junction or a crossroads where one road (the most
		 *  important pair of arms carrying on within Through of straight) goes through and every other meets it within Fork of
		 *  square and is no bigger; a slip lane or a fork where one goes through but another meets it at a slant (below); else no
		 *  road through. A and B are the arms of the road through (in the node's roads) */
		PlaceKind ShapeOfJunction(const RoadGraph& Graph, int32_t Node, int32_t& A, int32_t& B)
		{
			constexpr double Through = -0.7;	// cos 135 degrees: the two arms of the road through, at least this far apart
			constexpr double Fork = 0.707;	// cos 45 degrees: a road meeting it further off square than this is a fork
			const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
			const int32_t N = static_cast<int32_t>(Here.size());
			std::vector<Vec2> Out(N);
			for (int32_t k = 0; k < N; ++k)
			{
				if (Graph.Edges[Here[k]].StartNode == Graph.Edges[Here[k]].EndNode || Graph.Edges[Here[k]].Points.size() < 2)
				{
					return PlaceKind::NoRoadThrough;	// (a loop back to itself)
				}
				Out[k] = Leaving(Graph, Here[k], Node);
			}
			A = -1;
			B = -1;
			int32_t BestRank = -1;
			double BestStraight = 0.0;
			for (int32_t i = 0; i < N; ++i)
			{
				for (int32_t j = i + 1; j < N; ++j)
				{
					const double Straight = Dot(Out[i], Out[j]);
					const int32_t Rank = RoadRank(Graph.Edges[Here[i]].Highway) + RoadRank(Graph.Edges[Here[j]].Highway);
					if (Straight <= Through && (Rank > BestRank || (Rank == BestRank && Straight < BestStraight)))
					{
						A = i;
						B = j;
						BestRank = Rank;
						BestStraight = Straight;
					}
				}
			}
			if (A < 0)
			{
				return PlaceKind::NoRoadThrough;
			}
			const Vec2 Along = (Out[B] - Out[A]).Normal();
			const int32_t ThroughRank = std::min(RoadRank(Graph.Edges[Here[A]].Highway), RoadRank(Graph.Edges[Here[B]].Highway));
			// (a side road at a slant that is one-way, and no bigger, is a slip lane cutting the corner; a two-way one, or a bigger road than
			// the one through, a fork: the map's through road may really be its side road)
			bool bSlant = false, bFork = false;
			for (int32_t k = 0; k < N; ++k)
			{
				const RoadEdge& Side = Graph.Edges[Here[k]];
				if (k == A || k == B)
				{
					continue;
				}
				if (RoadRank(Side.Highway) > ThroughRank)
				{
					bFork = true;
				}
				else if (std::abs(Dot(Out[k], Along)) > Fork)
				{
					(Side.bOneway ? bSlant : bFork) = true;
				}
			}
			return bFork ? PlaceKind::Fork : bSlant ? PlaceKind::SlipLane : N == 3 ? PlaceKind::TJunction : PlaceKind::Crossroads;
		}

		/** The roads of a junction of three or four on one level, by its shape: at a T-junction or crossroads each road other than the
		 *  two arms of the road through (A, B) is a side road that gives way to it (and, built to the template, lands on it level: its
		 *  last LandingLength at no more than LandingGrade, RoadDesign.h, in the height solvers); at a slip lane, the one-way road meeting
		 *  the road through at a slant is the slip lane */
		void TagJunctionRoads(RoadGraph& Graph, int32_t Node, PlaceKind Kind, int32_t A, int32_t B)
		{
			constexpr double Fork = 0.707;	// (as ShapeOfJunction)
			const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
			const Vec2 Along = A >= 0 && B >= 0 ? (Leaving(Graph, Here[B], Node) - Leaving(Graph, Here[A], Node)).Normal() : Vec2();
			for (int32_t k = 0; k < static_cast<int32_t>(Here.size()); ++k)
			{
				RoadEdge& Side = Graph.Edges[Here[k]];
				if (k == A || k == B)
				{
					continue;
				}
				if (Kind == PlaceKind::TJunction || Kind == PlaceKind::Crossroads)
				{
					(Side.StartNode == Node ? Side.bGivesWayAtStart : Side.bGivesWayAtEnd) = true;
				}
				else if (Kind == PlaceKind::SlipLane && Side.bOneway && Side.Role == RoadRole::Plain && std::abs(Dot(Leaving(Graph, Here[k], Node), Along)) > Fork)
				{
					Side.Role = RoadRole::SlipLane;
				}
			}
		}

		/** A junction on a dual road built as one road (LayCarriageways): where its own halves (one-way roads of its class) carry on
		 *  from it, it ends in a Y there */
		PlaceKind DualPlace(const RoadGraph& Graph, int32_t Node)
		{
			const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
			for (const int32_t Edge : Here)
			{
				const RoadEdge& Dual = Graph.Edges[Edge];
				if (Dual.Template == RoadTemplate::DualRoad)
				{
					const bool bHalves = std::any_of(Here.begin(), Here.end(), [&](int32_t Other) { return Graph.Edges[Other].bOneway && Graph.Edges[Other].Highway == Dual.Highway; });
					return bHalves ? PlaceKind::DualRoadEnd : PlaceKind::OnDualRoad;
				}
			}
			return PlaceKind::None;
		}

		/** Each road's sharpest bend: how far it turns over every Window along it (its line walked in Step), as a radius; turning
		 *  back on itself (by TurnBack within BackWindow) is a hairpin, whatever its radius. Measured on the map's own line, before it is
		 *  straightened. Roundabouts' rings are their own template */
		void TagBends(RoadGraph& Graph)
		{
			constexpr double Step = 500.0;			// cm
			constexpr int32_t Window = 4;			// steps (20 m: a mapper's one click at a corner is no hairpin)
			constexpr int32_t BackWindow = 10;		// steps (50 m)
			constexpr double TurnBack = 0.75 * Pi;	// rad (135 degrees)
			for (RoadEdge& Edge : Graph.Edges)
			{
				Edge.Bend = BendKind::Straight;
				if (Edge.bRoundabout || Edge.Points.size() < 3)
				{
					continue;
				}
				// (its line every Step, and which way it heads between each two)
				const std::vector<Vec2>& P = Edge.Points;
				std::vector<Vec2> Walked{ P.front() };
				double Along = 0.0, Next = Step;
				for (size_t i = 0; i + 1 < P.size(); ++i)
				{
					const double L = Distance(P[i], P[i + 1]);
					while (L > 1.0e-6 && Along + L >= Next)
					{
						Walked.push_back(P[i] + (P[i + 1] - P[i]) * ((Next - Along) / L));
						Next += Step;
					}
					Along += L;
				}
				std::vector<double> Heading;
				for (size_t i = 0; i + 1 < Walked.size(); ++i)
				{
					Heading.push_back(std::atan2(Walked[i + 1].Y - Walked[i].Y, Walked[i + 1].X - Walked[i].X));
				}
				const int32_t N = static_cast<int32_t>(Heading.size());
				double Tightest = 1.0e12;
				bool bBack = false;
				for (int32_t i = 0; i < N; ++i)
				{
					if (i + Window < N)
					{
						const double Turn = std::abs(Wrap(Heading[i + Window] - Heading[i]));
						if (Turn > 1.0e-4)
						{
							Tightest = std::min(Tightest, Window * Step / Turn);
						}
					}
					double Turned = 0.0;
					for (int32_t j = i; j + 1 < N && j < i + BackWindow; ++j)
					{
						Turned += Wrap(Heading[j + 1] - Heading[j]);
					}
					bBack |= std::abs(Turned) >= TurnBack;
				}
				Edge.Bend = bBack ? BendKind::Hairpin : Tightest < 5000.0 ? BendKind::Tight : Tightest < 20000.0 ? BendKind::Bend
					: Tightest < 100000.0 ? BendKind::Gentle : BendKind::Straight;
			}
		}
	}

	const char* PlaceName(PlaceKind Kind)
	{
		switch (Kind)
		{
		case PlaceKind::TJunction: return "t_junction";
		case PlaceKind::Crossroads: return "crossroads";
		case PlaceKind::Roundabout: return "roundabout";
		case PlaceKind::OffRamp: return "off_ramp";
		case PlaceKind::OnRamp: return "on_ramp";
		case PlaceKind::OnDualRoad: return "on_dual_road";
		case PlaceKind::DualRoadEnd: return "dual_road_end";
		case PlaceKind::Fork: return "fork";
		case PlaceKind::SlipLane: return "slip_lane";
		case PlaceKind::NoRoadThrough: return "no_road_through";
		case PlaceKind::LevelsMeet: return "levels_meet";
		case PlaceKind::Busy: return "busy";
		default: return "none";
		}
	}

	const char* BendName(BendKind Kind)
	{
		switch (Kind)
		{
		case BendKind::Gentle: return "gentle";
		case BendKind::Bend: return "bend";
		case BendKind::Tight: return "tight";
		case BendKind::Hairpin: return "hairpin";
		default: return "straight";
		}
	}

	const char* RoleName(RoadRole Role)
	{
		switch (Role)
		{
		case RoadRole::DualRoad: return "dual_road";
		case RoadRole::Ring: return "ring";
		case RoadRole::Ramp: return "ramp";
		case RoadRole::SlipLane: return "slip_lane";
		default: return "plain";
		}
	}

	void TagPlaces(RoadGraph& Graph, const DualRoads& Dual, const LogFn& Log)
	{
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		for (RoadNode& Node : Graph.Nodes)
		{
			Node.Place = PlaceKind::None;
			Node.bBuilt = false;
		}
		for (int32_t Edge = 0; Edge < static_cast<int32_t>(Graph.Edges.size()); ++Edge)
		{
			RoadEdge& Road = Graph.Edges[Edge];
			Road.Role = Road.bRoundabout ? RoadRole::Ring : Edge < static_cast<int32_t>(Dual.bHalf.size()) && Dual.bHalf[Edge] ? RoadRole::DualRoad : RoadRole::Plain;
			Road.bGivesWayAtStart = Road.bGivesWayAtEnd = false;
		}
		// roundabouts first (a ring is one place, whatever joins it), then the ramps' ends
		for (const Ring& R : FindRings(Graph))
		{
			for (const int32_t Node : R.Nodes)
			{
				Graph.Nodes[Node].Place = PlaceKind::Roundabout;
			}
		}
		for (const RampJunction& Ramp : RampJunctions(Graph))
		{
			Graph.Edges[Ramp.Road].Role = RoadRole::Ramp;
			PlaceKind& Place = Graph.Nodes[Ramp.Node].Place;
			if (Place == PlaceKind::None)
			{
				Place = Ramp.bOff ? PlaceKind::OffRamp : PlaceKind::OnRamp;
			}
		}
		// then every other junction of three roads or more: on a dual road (its halves as the map draws them, FindCarriageways); three
		// or four on one level, by their shape; the rest
		for (int32_t Node = 0; Node < NumNodes; ++Node)
		{
			const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
			PlaceKind& Place = Graph.Nodes[Node].Place;
			if (Place != PlaceKind::None || Here.size() < 3)
			{
				continue;
			}
			bool bDual = Node < static_cast<int32_t>(Dual.bOn.size()) && Dual.bOn[Node];
			bool bOneLevel = true;
			for (const int32_t Edge : Here)
			{
				const RoadEdge& Road = Graph.Edges[Edge];
				bDual |= Road.Role == RoadRole::DualRoad;
				bOneLevel &= Road.Layer == Graph.Edges[Here[0]].Layer && Road.bTunnel == Graph.Edges[Here[0]].bTunnel && Road.bBridge == Graph.Edges[Here[0]].bBridge;
			}
			if (bDual)
			{
				Place = PlaceKind::OnDualRoad;	// (where it ends in a Y is known once it is built: LayRoads)
			}
			else if (Here.size() <= 4 && bOneLevel)
			{
				int32_t A = -1, B = -1;
				Place = ShapeOfJunction(Graph, Node, A, B);
				TagJunctionRoads(Graph, Node, Place, A, B);
			}
			else
			{
				Place = bOneLevel ? PlaceKind::Busy : PlaceKind::LevelsMeet;
			}
		}
		TagBends(Graph);

		if (Log)
		{
			int32_t Places[16] = {}, Bends[8] = {}, Roles[8] = {};
			for (const RoadNode& Node : Graph.Nodes)
			{
				++Places[static_cast<int32_t>(Node.Place)];
			}
			for (const RoadEdge& Edge : Graph.Edges)
			{
				Bends[static_cast<int32_t>(Edge.Bend)] += Edge.bRoundabout ? 0 : 1;
				++Roles[static_cast<int32_t>(Edge.Role)];
			}
			std::string Line;
			for (int32_t k = 1; k <= static_cast<int32_t>(PlaceKind::Busy); ++k)
			{
				Line += Format("%s%s %d", k > 1 ? ", " : "", PlaceName(static_cast<PlaceKind>(k)), Places[k]);
			}
			Log("[Tags] junctions: " + Line);
			Line.clear();
			for (int32_t k = 0; k <= static_cast<int32_t>(RoadRole::SlipLane); ++k)
			{
				Line += Format("%s%s %d", k > 0 ? ", " : "", RoleName(static_cast<RoadRole>(k)), Roles[k]);
			}
			Log("[Tags] roads: " + Line);
			Line.clear();
			for (int32_t k = 0; k <= static_cast<int32_t>(BendKind::Hairpin); ++k)
			{
				Line += Format("%s%s %d", k > 0 ? ", " : "", BendName(static_cast<BendKind>(k)), Bends[k]);
			}
			Log("[Tags] roads by their sharpest bend: " + Line);
		}
	}

	int32_t LayRoads(RoadGraph& Graph, const DualRoads& Dual, bool bDriveLeft, bool bAlign, const ParallelForFn& ParallelFor, const LogFn& Log, const WorkStore& LaidStreets)
	{
		// --- a. dual carriageways as one road (its halves left as two made to fit beside each other); the junctions it makes take
		// their tags from it ---
		LayCarriageways(Graph, Dual, bDriveLeft, Log);
		// (a merge recipe, RoadDualEnds.h: a dual road ending into one two-way road runs to the junction itself, no stubs)
		JoinDualEnds(Graph, Log);
		double DualLength = 0.0;
		for (RoadEdge& Road : Graph.Edges)
		{
			if (Road.Median > 0.0f && !Road.bOneway)
			{
				Road.Template = RoadTemplate::DualRoad;
				for (size_t i = 0; i + 1 < Road.Points.size(); ++i)
				{
					DualLength += Distance(Road.Points[i], Road.Points[i + 1]);
				}
			}
		}
		for (int32_t Node = 0; Node < static_cast<int32_t>(Graph.Nodes.size()); ++Node)
		{
			PlaceKind& Place = Graph.Nodes[Node].Place;
			const PlaceKind OnDual = DualPlace(Graph, Node);
			if (OnDual != PlaceKind::None && Graph.Nodes[Node].Edges.size() >= 3 && Place != PlaceKind::Roundabout && Place != PlaceKind::OffRamp && Place != PlaceKind::OnRamp)
			{
				Place = OnDual;
			}
		}
		// (a ramp's end it merged into the one road's junction is still the ramp's: its road was tagged)
		for (const RampJunction& Ramp : RampJunctions(Graph, true))
		{
			PlaceKind& Place = Graph.Nodes[Ramp.Node].Place;
			if (Place != PlaceKind::Roundabout)
			{
				Place = Ramp.bOff ? PlaceKind::OffRamp : PlaceKind::OnRamp;
			}
		}

		// --- b. roundabouts: round, sized for their roads ---
		int32_t Roundabouts = 0, RoundaboutsBuilt = 0, RoundaboutsGrown = 0;
		std::vector<std::string> Strange;
		for (const Ring& R : FindRings(Graph))
		{
			++Roundabouts;
			Vec2 Centre = Graph.Nodes[*R.Nodes.begin()].Position;
			bool bGrown = false;
			const std::string Why = BuildRoundabout(Graph, R, Centre, bGrown);
			RoundaboutsGrown += bGrown ? 1 : 0;
			if (Why.empty())
			{
				++RoundaboutsBuilt;
				for (const int32_t Node : R.Nodes)
				{
					Graph.Nodes[Node].bBuilt = true;
				}
			}
			else
			{
				Strange.push_back(Format("roundabout at x %.0f y %.0f (%s): %s", Centre.X / 100.0, Centre.Y / 100.0, Graph.Edges[R.Edges[0]].Name.c_str(), Why.c_str()));
			}
		}

		// --- c. the streets straightened: as designed alignments (the new builder), tunnels laid to flow, bends on arcs ---
		if (bAlign)
		{
			AlignRoads(Graph, ParallelFor, Log, LaidStreets);
		}
		LayTunnels(Graph, Log);
		LayBends(Graph, Log);

		// --- d. ramps in their own lane (their profile once the heights are solved: RoadRamps.h) ---
		ShapeRamps(Graph, Log);

		// what was built to a template, by its tag: T-junctions and crossroads (their side roads tagged to land level); forks, slip lanes,
		// no road through, roads meeting on different levels and five roads or more by the general method
		int32_t Junctions = 0, JunctionsBuilt = 0, Forks = 0, NoThrough = 0, OnDual = 0, Ramps = 0, Unusual = 0;
		for (RoadNode& Place : Graph.Nodes)
		{
			switch (Place.Place)
			{
			case PlaceKind::OffRamp:
			case PlaceKind::OnRamp: ++Ramps; Place.bBuilt = true; break;
			case PlaceKind::OnDualRoad:
			case PlaceKind::DualRoadEnd: ++OnDual; Place.bBuilt = true; break;
			case PlaceKind::TJunction:
			case PlaceKind::Crossroads: ++Junctions; ++JunctionsBuilt; Place.bBuilt = true; break;
			case PlaceKind::Fork:
			case PlaceKind::SlipLane: ++Junctions; ++Forks; break;
			case PlaceKind::NoRoadThrough: ++Junctions; ++NoThrough; break;
			case PlaceKind::LevelsMeet:
			case PlaceKind::Busy: ++Unusual; break;
			default: break;
			}
		}
		const int32_t Places = Roundabouts + OnDual + Ramps + Junctions + Unusual;
		const int32_t FromTemplates = RoundaboutsBuilt + OnDual + Ramps + JunctionsBuilt;
		if (Log)
		{
			Log(Format("[Places] %d junctions: %d (%.0f%%) built from a template; by the general method: %d T-junctions and crossroads that don't fit (%d forks, %d with no road through), %d unusual, %d roundabouts that don't fit",
				Places, FromTemplates, Places > 0 ? 100.0 * FromTemplates / Places : 0.0, Junctions - JunctionsBuilt, Forks, NoThrough, Unusual, Roundabouts - RoundaboutsBuilt));
			Log(Format("[Places] templates: %d of %d T-junctions and crossroads; %d of %d roundabouts (%d widened for their roads); %d junctions on dual roads (%.1f km of one road with a median); %d ramp ends",
				JunctionsBuilt, Junctions, RoundaboutsBuilt, Roundabouts, RoundaboutsGrown, OnDual, DualLength / 100000.0, Ramps));
			for (const std::string& Line : Strange)
			{
				Log("[Places] unusual: " + Line);
			}
		}
		return FromTemplates;
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadPlaces() { return __DATE__ " " __TIME__; }
}
