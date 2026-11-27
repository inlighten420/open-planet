// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadCarriageways.h"
#include "RoadGeometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

namespace georoads
{
	namespace
	{
		constexpr double Step = 200.0;			// cm: the rungs across from one half to the other, this far apart
		constexpr double MaxGap = 600.0;		// cm between the two halves' inner edges: a painted or kerbed median, or a barrier
		constexpr double TubeGap = 200.0;		// cm, underground: closer than this is one tube with a wall down it (two bores have rock between)
		constexpr double MinCore = 4000.0;		// cm: the shortest stretch built as one road (shorter is left as two)
		constexpr double Ease = 800.0;			// cm: the Y where it splits back into two: each half's own line until this near
		constexpr double ClusterReach = 1500.0;	// cm: junctions on either half this close along the road become one
		constexpr double NodeSnap = 300.0;		// cm: a split this near a junction is made at the junction
		constexpr double Opposite = -0.85;		// the two halves go opposite ways (a cosine)
		constexpr double Across = 0.5;			// a rung leans along the road at most this much (a cosine): not past the twin's end
		constexpr double Carries = 0.766;		// cos 40 degrees: a one-way carries straight on into the next piece
		constexpr double Cell = 2500.0;
		constexpr int32_t SmoothReach = 3;		// samples either side averaged into the middle line
		constexpr double MinLegHalf = 160.0;	// cm: the narrowest a half gets, on a Y's leg or left as two (a narrow lane)
		constexpr double LevelApproach = 6000.0;	// cm: a half going into a tunnel or onto a bridge alone parts in height from its twin
		// this far before (6 m of clearance at 10%): Boulevard du Larvotto at Sainte-Devote, one half diving under, the other climbing

		int64_t CellOf(double V) { return static_cast<int64_t>(std::floor(V / Cell)); }

		/** A half of a dual carriageway may be any one-way through road (not a ramp, a roundabout or a service road; a tunnel
		 *  too, but only with its twin closer than two tubes could be: TubeGap) */
		bool MayBeHalf(const RoadEdge& Edge)
		{
			const std::string& H = Edge.Highway;
			const bool bThrough = H == "motorway" || H == "trunk" || H == "primary" || H == "secondary" || H == "tertiary" || H == "unclassified" || H == "residential";
			return bThrough && Edge.bOneway && !Edge.bRoundabout && Edge.Points.size() >= 2 && Edge.StartNode != Edge.EndNode;
		}

		/** The same road: the same class and level, both on a bridge or neither, in a tunnel or neither, and the same name where both have one (the
		 *  map often names only one half) */
		bool SameRoad(const RoadEdge& A, const RoadEdge& B)
		{
			return A.Highway == B.Highway && A.Layer == B.Layer && A.bBridge == B.bBridge && A.bTunnel == B.bTunnel && (A.Name.empty() || B.Name.empty() || A.Name == B.Name);
		}

		bool SegmentsCross(const Vec2& A, const Vec2& B, const Vec2& C, const Vec2& D)
		{
			auto Side = [](const Vec2& P, const Vec2& Q, const Vec2& R) { return (Q.X - P.X) * (R.Y - P.Y) - (Q.Y - P.Y) * (R.X - P.X); };
			const double D1 = Side(C, D, A), D2 = Side(C, D, B), D3 = Side(A, B, C), D4 = Side(A, B, D);
			return ((D1 > 0.0) != (D2 > 0.0)) && ((D3 > 0.0) != (D4 > 0.0));
		}

		/** A one-way road followed through its junctions: the map splits it at every side street */
		struct Chain
		{
			std::vector<int32_t> Edges;		// in driving order
			std::vector<int32_t> Nodes;		// before, between and after them (Edges + 1)
			std::vector<double> EdgeFrom;	// where each starts along the chain (Edges + 1: the last is its length)
			std::vector<Vec2> Points;
			std::vector<double> S;			// each point's distance along it (cm)
			std::vector<int32_t> PointEdge;	// which of its Edges the segment from each point is on

			double Length() const { return S.back(); }

			size_t SegmentAt(double At) const
			{
				const size_t i = static_cast<size_t>(std::upper_bound(S.begin(), S.end(), At) - S.begin());
				return std::clamp<size_t>(i, 1, S.size() - 1) - 1;
			}
			Vec2 At(double At) const
			{
				At = std::clamp(At, 0.0, Length());
				const size_t i = SegmentAt(At);
				const double Piece = S[i + 1] - S[i];
				return Piece > 1.0e-6 ? Points[i] + (Points[i + 1] - Points[i]) * ((At - S[i]) / Piece) : Points[i];
			}
			Vec2 Direction(double At) const { return (this->At(At + 100.0) - this->At(At - 100.0)).Normal(); }
			int32_t EdgeAt(double At) const { return Edges[static_cast<size_t>(PointEdge[SegmentAt(std::clamp(At, 0.0, Length()))])]; }

			/** The line from A to B along it */
			std::vector<Vec2> Between(double A, double B) const
			{
				std::vector<Vec2> Out{ At(A) };
				for (size_t i = 0; i < Points.size(); ++i)
				{
					if (S[i] > A + 1.0 && S[i] < B - 1.0)
					{
						Out.push_back(Points[i]);
					}
				}
				Out.push_back(At(B));
				return Out;
			}
		};

		/** Straight across from one half to the other at one point */
		struct Rung
		{
			int32_t Twin = -1;		// the other half's chain
			double TwinS = 0.0;		// where along it
			Vec2 Own, Other;		// the two middle lines
			double Gap = 0.0;		// between their inner edges (cm; under 0 where the map's lines are closer than their widths)
		};

		/** A stretch along a chain (cm) */
		struct Interval { double From, To; };

		/** A stretch of two chains side by side, A's samples I0..I1 */
		struct Pairing
		{
			int32_t A = -1, B = -1;
			int32_t I0 = 0, I1 = 0;
			bool bStartClosed = false, bEndClosed = false;	// both halves end there (no Y: the one road ends at their junction)
			int32_t Z0 = 0, Z1 = 0;	// the samples built as one road (the rest is the Y)
		};

		/** The halves of a dual carriageway left as two (too short to build as one road, or parting): the map draws their middle
		 *  lines as far apart as it likes, and given the class's usual width each they can lie over each other (Boulevard du
		 *  Larvotto's were 9.6 m each with their lines 6 m apart). Where a one-way road runs beside another going the other way on
		 *  the same level, both are made to fit the space between their lines: their shoulders first, then their lanes, never
		 *  under a narrow lane each */
		void FitTwins(RoadGraph& Graph)
		{
			constexpr double TwinCell = 2000.0;
						constexpr double Gap = 30.0;	// cm left between the two
			auto CellKey = [](int64_t X, int64_t Y) { return (static_cast<uint64_t>(X & 0xFFFFFFFF) << 32) | static_cast<uint64_t>(Y & 0xFFFFFFFF); };
			std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Grid;
			const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				if (!Edge.bOneway)
				{
					continue;
				}
				for (int32_t i = 0; i + 1 < static_cast<int32_t>(Edge.Points.size()); ++i)
				{
					const Vec2 Middle = (Edge.Points[i] + Edge.Points[i + 1]) * 0.5;
					Grid[CellKey(static_cast<int64_t>(std::floor(Middle.X / TwinCell)), static_cast<int64_t>(std::floor(Middle.Y / TwinCell)))].emplace_back(EdgeIndex, i);
				}
			}
			// the closest each one-way road comes to a twin beside it (its line to the twin's line)
			std::vector<double> Closest(NumEdges, std::numeric_limits<double>::max());
			std::vector<int32_t> Twin(NumEdges, -1);
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				if (!Edge.bOneway)
				{
					continue;
				}
				for (int32_t i = 0; i + 1 < static_cast<int32_t>(Edge.Points.size()); ++i)
				{
					const Vec2 A = Edge.Points[i], AB = Edge.Points[i + 1] - A;
					const double Length = AB.Size();
					if (Length < 100.0)
					{
						continue;
					}
					const Vec2 Middle = A + AB * 0.5;
					const int64_t CX = static_cast<int64_t>(std::floor(Middle.X / TwinCell)), CY = static_cast<int64_t>(std::floor(Middle.Y / TwinCell));
					for (int64_t X = CX - 1; X <= CX + 1; ++X)
					{
						for (int64_t Y = CY - 1; Y <= CY + 1; ++Y)
						{
							const auto Found = Grid.find(CellKey(X, Y));
							if (Found == Grid.end())
							{
								continue;
							}
							for (const auto& [Other, Segment] : Found->second)
							{
								const RoadEdge& Road = Graph.Edges[Other];
								// (not two meeting at a junction: a dual carriageway's halves leaving the end of its one road in a Y)
								if (Other == EdgeIndex || Road.Layer != Edge.Layer || Road.bTunnel != Edge.bTunnel || Road.StartNode == Edge.StartNode || Road.StartNode == Edge.EndNode
									|| Road.EndNode == Edge.StartNode || Road.EndNode == Edge.EndNode)
								{
									continue;
								}
								const Vec2 C = Road.Points[Segment], CD = Road.Points[Segment + 1] - C;
								const double LengthCD = CD.Size();
								// going the other way, side by side (not a junction's corner)
								if (LengthCD < 100.0 || Dot(AB, CD) / (Length * LengthCD) > -0.9)
								{
									continue;
								}
								const double T = Dot(Middle - C, CD) / (LengthCD * LengthCD);
								if (T <= 0.0 || T >= 1.0)
								{
									continue;
								}
								const double Apart = Distance(C + CD * T, Middle);
								if (Apart < Edge.HalfWidth + Road.HalfWidth + std::max(Edge.ShoulderLeft, Edge.ShoulderRight) + std::max(Road.ShoulderLeft, Road.ShoulderRight)
									&& Apart < Closest[EdgeIndex])
								{
									Closest[EdgeIndex] = Apart;
									Twin[EdgeIndex] = Other;
								}
							}
						}
					}
				}
			}
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (Twin[EdgeIndex] < 0)
				{
					continue;
				}
				// this half's share of the space: in proportion to its own width and its twin's
				RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const RoadEdge& Other = Graph.Edges[Twin[EdgeIndex]];
				const double Own = Edge.HalfWidth + std::max(Edge.ShoulderLeft, Edge.ShoulderRight);
				const double Theirs = Other.HalfWidth + std::max(Other.ShoulderLeft, Other.ShoulderRight);
				const double Share = (Closest[EdgeIndex] - Gap) * Own / std::max(1.0, Own + Theirs);
				double Over = Own - Share;
				if (Over <= 0.0)
				{
					continue;
				}
				const double Cut = std::min(Over, Own - Edge.HalfWidth);	// (the shoulders first)
				for (float* Shoulder : { &Edge.ShoulderLeft, &Edge.ShoulderRight })
				{
					*Shoulder = static_cast<float>(std::max(0.0, *Shoulder - Cut));
				}
				Over -= Cut;
				if (Over > 0.0)
				{
					Edge.HalfWidth = static_cast<float>(std::max(MinLegHalf, Edge.HalfWidth - Over));
				}
			}
		}

		/** What FindCarriageways found, for LayCarriageways to build */
		struct Found
		{
			int32_t NumEdges = 0;
			bool bAnyPairs = false;	// (two chains or more: worth a line in the log when none pair)
			std::vector<Chain> Chains;
			std::vector<std::vector<Rung>> Rungs;
			std::vector<double> Spacing;
			std::vector<Pairing> Pairings;
			int32_t TooShort = 0;
		};
	}

	DualRoads FindCarriageways(const RoadGraph& Graph, const OsmData* Land, bool bDriveLeft)
	{
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		DualRoads Out;
		Out.bHalf.assign(NumEdges, 0);
		Out.bOn.assign(Graph.Nodes.size(), 0);
		auto F = std::make_shared<Found>();
		F->NumEdges = NumEdges;
		Out.Found = F;

		// --- 1. the one-way roads, followed through their junctions ---
		auto EndDirection = [&Graph](int32_t EdgeIndex, bool bStart)
		{
			const std::vector<Vec2>& P = Graph.Edges[EdgeIndex].Points;
			return bStart ? (P[1] - P[0]).Normal() : (P.back() - P[P.size() - 2]).Normal();
		};
		std::vector<int32_t> Next(NumEdges, -1), Prev(NumEdges, -1);
		std::vector<double> PrevCos(NumEdges, -2.0);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			if (!MayBeHalf(Edge))
			{
				continue;
			}
			double Best = Carries;
			for (const int32_t Other : Graph.Nodes[Edge.EndNode].Edges)
			{
				const RoadEdge& Road = Graph.Edges[Other];
				// (the name may change on the way: Whitehall carries on as Parliament Street)
				if (Other == EdgeIndex || !MayBeHalf(Road) || Road.StartNode != Edge.EndNode || Road.Highway != Edge.Highway || Road.Layer != Edge.Layer)
				{
					continue;
				}
				const double C = Dot(EndDirection(EdgeIndex, false), EndDirection(Other, true));
				if (C > Best)
				{
					Best = C;
					Next[EdgeIndex] = Other;
				}
			}
			if (Next[EdgeIndex] >= 0 && Best > PrevCos[Next[EdgeIndex]])
			{
				PrevCos[Next[EdgeIndex]] = Best;
				Prev[Next[EdgeIndex]] = EdgeIndex;
			}
		}
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (Next[EdgeIndex] >= 0 && Prev[Next[EdgeIndex]] != EdgeIndex)
			{
				Next[EdgeIndex] = -1;	// (two pieces carry on into one: the straighter keeps it)
			}
		}
		std::vector<Chain> Chains;
		std::vector<uint8_t> Chained(NumEdges, 0);
		auto Follow = [&](int32_t First)
		{
			Chain& C = Chains.emplace_back();
			C.Nodes.push_back(Graph.Edges[First].StartNode);
			C.EdgeFrom.push_back(0.0);
			C.Points.push_back(Graph.Edges[First].Points[0]);
			C.S.push_back(0.0);
			for (int32_t EdgeIndex = First; EdgeIndex >= 0 && !Chained[EdgeIndex]; EdgeIndex = Next[EdgeIndex])
			{
				Chained[EdgeIndex] = 1;
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				for (size_t i = 1; i < Edge.Points.size(); ++i)
				{
					C.PointEdge.push_back(static_cast<int32_t>(C.Edges.size()));
					C.S.push_back(C.S.back() + Distance(C.Points.back(), Edge.Points[i]));
					C.Points.push_back(Edge.Points[i]);
				}
				C.Edges.push_back(EdgeIndex);
				C.Nodes.push_back(Edge.EndNode);
				C.EdgeFrom.push_back(C.S.back());
			}
			C.PointEdge.push_back(static_cast<int32_t>(C.Edges.size()) - 1);	// (the last point's: as the segment before it)
			if (C.Length() < MinCore)
			{
				Chains.pop_back();
			}
		};
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (MayBeHalf(Graph.Edges[EdgeIndex]) && Prev[EdgeIndex] < 0)
			{
				Follow(EdgeIndex);
			}
		}
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (MayBeHalf(Graph.Edges[EdgeIndex]) && !Chained[EdgeIndex])
			{
				Follow(EdgeIndex);	// (a loop: opened where it is first met)
			}
		}
		const int32_t NumChains = static_cast<int32_t>(Chains.size());
		if (NumChains < 2)
		{
			return Out;
		}
		F->bAnyPairs = true;
		auto OtherLevel = [](const RoadEdge& A, const RoadEdge& B) { return A.Layer != B.Layer || A.bTunnel != B.bTunnel || A.bBridge != B.bBridge; };
		std::vector<std::vector<double>> LevelChanges(NumChains);	// where along each chain it goes onto another level
		for (int32_t c = 0; c < NumChains; ++c)
		{
			const Chain& C = Chains[c];
			for (size_t k = 1; k < C.Edges.size(); ++k)
			{
				if (OtherLevel(Graph.Edges[C.Edges[k - 1]], Graph.Edges[C.Edges[k]]))
				{
					LevelChanges[c].push_back(C.EdgeFrom[k]);
				}
			}
			for (const bool bStart : { true, false })
			{
				const int32_t Own = bStart ? C.Edges.front() : C.Edges.back();
				const int32_t Node = bStart ? C.Nodes.front() : C.Nodes.back();
				const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
				if (std::any_of(Here.begin(), Here.end(), [&Graph](int32_t E) { return Graph.Edges[E].bRoundabout; }))
				{
					continue;	// (on a roundabout nothing carries straight on: a road on another level beyond it is another road)
				}
				for (const int32_t Other : Here)
				{
					const RoadEdge& Road = Graph.Edges[Other];
					// (the road it carries on from or into: arriving at its start, leaving its end, nearly straight on, and the same road: a
					// ramp leaving on another level is a third road, the half itself stays where it is)
					const bool bCarries = bStart ? Road.EndNode == Node && Dot(EndDirection(Other, false), EndDirection(Own, true)) > Carries
						: Road.StartNode == Node && Dot(EndDirection(Own, false), EndDirection(Other, true)) > Carries;
					if (Other != Own && Road.Highway == Graph.Edges[Own].Highway && Road.Points.size() >= 2 && Road.StartNode != Road.EndNode && bCarries && OtherLevel(Road, Graph.Edges[Own]))
					{
						LevelChanges[c].push_back(bStart ? 0.0 : C.Length());
						break;
					}
				}
			}
		}
		auto NearLevelChange = [&LevelChanges](int32_t c, double At)
		{
			return std::any_of(LevelChanges[c].begin(), LevelChanges[c].end(), [At](double L) { return std::abs(L - At) < LevelApproach; });
		};

		// --- 2. what could stand between two halves: buildings, and other roads running along the gap ---
		std::unordered_map<uint64_t, std::vector<std::pair<Vec2, Vec2>>> Walls;
		if (Land)
		{
			for (const OsmWay& Way : Land->Ways)
			{
				if (!Way.Tag("building") || Way.Nodes.size() < 3)
				{
					continue;
				}
				for (size_t i = 0; i + 1 < Way.Nodes.size(); ++i)
				{
					const auto A = Land->Nodes.find(Way.Nodes[i]), B = Land->Nodes.find(Way.Nodes[i + 1]);
					if (A == Land->Nodes.end() || B == Land->Nodes.end())
					{
						continue;
					}
					for (int64_t X = CellOf(std::min(A->second.X, B->second.X)); X <= CellOf(std::max(A->second.X, B->second.X)); ++X)
					{
						for (int64_t Y = CellOf(std::min(A->second.Y, B->second.Y)); Y <= CellOf(std::max(A->second.Y, B->second.Y)); ++Y)
						{
							Walls[CellKey(X, Y)].emplace_back(A->second, B->second);
						}
					}
				}
			}
		}
		std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Roads;	// every road's segments: (edge, segment)
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const std::vector<Vec2>& P = Graph.Edges[EdgeIndex].Points;
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
			{
				const Vec2 Middle = (P[i] + P[i + 1]) * 0.5;
				Roads[CellKey(CellOf(Middle.X), CellOf(Middle.Y))].emplace_back(EdgeIndex, i);
			}
		}
		auto Blocked = [&](const Vec2& From, const Vec2& To, int32_t OwnEdge, int32_t TwinEdge, const Vec2& Along)
		{
			const Vec2 Middle = (From + To) * 0.5;
			const double Half = Distance(From, To) * 0.5;
			for (int64_t X = CellOf(Middle.X) - 1; X <= CellOf(Middle.X) + 1; ++X)
			{
				for (int64_t Y = CellOf(Middle.Y) - 1; Y <= CellOf(Middle.Y) + 1; ++Y)
				{
					const auto W = Walls.find(CellKey(X, Y));
					if (W != Walls.end())
					{
						for (const auto& [C, D] : W->second)
						{
							if (SegmentsCross(From, To, C, D))
							{
								return true;
							}
						}
					}
					const auto R = Roads.find(CellKey(X, Y));
					if (R != Roads.end() && Half > 100.0)
					{
						for (const auto& [EdgeIndex, i] : R->second)
						{
							if (EdgeIndex == OwnEdge || EdgeIndex == TwinEdge)
							{
								continue;
							}
							// (a road running along the gap, a tram line's or a service road's; one crossing it is a junction)
							const std::vector<Vec2>& P = Graph.Edges[EdgeIndex].Points;
							const Vec2 CD = P[i + 1] - P[i];
							const double Length2 = CD.SizeSquared();
							if (Length2 < 1.0 || std::abs(Dot(CD.Normal(), Along)) < 0.8)
							{
								continue;
							}
							const double T = std::clamp(Dot(Middle - P[i], CD) / Length2, 0.0, 1.0);
							if (Distance(P[i] + CD * T, Middle) < Half - 50.0)
							{
								return true;
							}
						}
					}
				}
			}
			return false;
		};

		// --- 3. the rungs: from every 2 m of each half, straight across to the other ---
		std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Grid;	// chain segments: (chain, point)
		for (int32_t c = 0; c < NumChains; ++c)
		{
			const Chain& C = Chains[c];
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(C.Points.size()); ++i)
			{
				for (int64_t X = CellOf(std::min(C.Points[i].X, C.Points[i + 1].X)); X <= CellOf(std::max(C.Points[i].X, C.Points[i + 1].X)); ++X)
				{
					for (int64_t Y = CellOf(std::min(C.Points[i].Y, C.Points[i + 1].Y)); Y <= CellOf(std::max(C.Points[i].Y, C.Points[i + 1].Y)); ++Y)
					{
						Grid[CellKey(X, Y)].emplace_back(c, i);
					}
				}
			}
		}
		std::vector<std::vector<Rung>> Rungs(NumChains);
		std::vector<double> Spacing(NumChains);
		for (int32_t a = 0; a < NumChains; ++a)
		{
			const Chain& A = Chains[a];
			const int32_t N = std::max(1, static_cast<int32_t>(std::ceil(A.Length() / Step)));
			Spacing[a] = A.Length() / N;
			Rungs[a].resize(N + 1);			for (int32_t i = 0; i <= N; ++i)
			{
				const double S = Spacing[a] * i;
				const Vec2 P = A.At(S), Along = A.Direction(S);
				const Vec2 Oncoming = bDriveLeft ? Vec2(-Along.Y, Along.X) : Vec2(Along.Y, -Along.X);	// (north +X, east +Y: the driver's right is (-Y, X))
				const int32_t OwnEdge = A.EdgeAt(S);
				const RoadEdge& Own = Graph.Edges[OwnEdge];
				Rung Best;
				double BestApart = std::numeric_limits<double>::max();
				int32_t BestEdge = -1;
				for (int64_t X = CellOf(P.X) - 1; X <= CellOf(P.X) + 1; ++X)
				{
					for (int64_t Y = CellOf(P.Y) - 1; Y <= CellOf(P.Y) + 1; ++Y)
					{
						const auto Found = Grid.find(CellKey(X, Y));
						if (Found == Grid.end())
						{
							continue;
						}
						for (const auto& [b, j] : Found->second)
						{
							if (b == a)
							{
								continue;
							}
							const Chain& B = Chains[b];
							const int32_t TwinEdge = B.Edges[static_cast<size_t>(B.PointEdge[static_cast<size_t>(j)])];
							const RoadEdge& Twin = Graph.Edges[TwinEdge];
							const Vec2 C = B.Points[j], CD = B.Points[j + 1] - C;
							const double Length2 = CD.SizeSquared();
							if (Length2 < 1.0 || Dot(CD.Normal(), Along) > Opposite || !SameRoad(Own, Twin))
							{
								continue;
							}
							const double T = std::clamp(Dot(P - C, CD) / Length2, 0.0, 1.0);
							const Vec2 Foot = C + CD * T;
							const Vec2 Over = Foot - P;
							const double Apart = Over.Size();
							// on the oncoming side, straight across, not the same line, and no further than a median's width
							if (Apart < 100.0 || Apart >= BestApart || Dot(Over, Oncoming) <= 0.0 || std::abs(Dot(Over * (1.0 / Apart), Along)) > Across)
							{
								continue;
							}
							// (lines drawn closer than their widths, even inside each other's, are still the two halves: the map
							// drew Boulevard du Larvotto's 3.5 m apart, each with two lanes)
							const double Gap = Apart - Own.HalfWidth - Twin.HalfWidth;
							if (Gap > (Own.bTunnel ? TubeGap : MaxGap))
							{
								continue;
							}
							BestApart = Apart;
							BestEdge = TwinEdge;
							Best.Twin = b;
							Best.TwinS = B.S[j] + std::sqrt(Length2) * T;
							Best.Own = P;
							Best.Other = Foot;
							Best.Gap = Gap;
						}
					}
				}
				// (one half about to go into a tunnel or onto a bridge without the other: the two are parting in height, not one road;
				// both going in together, as into Tunnel Aureglia, they still are)
				if (Best.Twin >= 0 && NearLevelChange(a, S) != NearLevelChange(Best.Twin, Best.TwinS))
				{
					Best.Twin = -1;
				}
				if (Best.Twin >= 0 && Best.Gap > 0.0)
				{
					const Vec2 Over = (Best.Other - Best.Own).Normal();
					if (Blocked(Best.Own + Over * Own.HalfWidth, Best.Other - Over * Graph.Edges[BestEdge].HalfWidth, OwnEdge, BestEdge, Along))
					{
						Best.Twin = -1;	// (something between them: two roads)
					}
				}
				Rungs[a][i] = Best;
			}
		}

		// --- 4. the stretches side by side, long enough to be one road; each pair once (from the lower chain) ---
		std::vector<std::vector<Interval>> Taken(NumChains);
		auto Free = [&Taken](int32_t c, double From, double To)
		{
			return std::none_of(Taken[c].begin(), Taken[c].end(), [&](const Interval& I) { return From < I.To + NodeSnap && To > I.From - NodeSnap; });
		};
		std::vector<Pairing> Pairings;
		const int32_t EaseSamples = static_cast<int32_t>(std::ceil(Ease / Step));
		int32_t TooShort = 0;
		for (int32_t a = 0; a < NumChains; ++a)
		{
			const std::vector<Rung>& R = Rungs[a];
			const int32_t N = static_cast<int32_t>(R.size()) - 1;
			int32_t i = 0;
			while (i <= N)
			{
				const int32_t b = R[i].Twin;
				if (b <= a)
				{
					++i;
					continue;
				}
				int32_t j = i;
				while (j + 1 <= N && R[j + 1].Twin == b && R[j].TwinS - R[j + 1].TwinS > 0.25 * Spacing[a] && R[j].TwinS - R[j + 1].TwinS < 3.0 * Spacing[a])
				{
					++j;
				}
				Pairing P;
				P.A = a;
				P.B = b;
				P.I0 = i;
				P.I1 = j;
				i = j + 1;
				const double LB = Chains[b].Length();
				// (never closed on a roundabout: its halves meet the ring at two places, and joining them would cut the ring
				// between; they part in a Y and each meets it where the map has it, as at Giratoire Aureglia)
				auto OnRing = [&Graph](int32_t Node)
				{
					const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
					return std::any_of(Here.begin(), Here.end(), [&Graph](int32_t E) { return Graph.Edges[E].bRoundabout; });
				};
				P.bStartClosed = P.I0 == 0 && R[P.I0].TwinS > LB - 1.5 * Step && !OnRing(Chains[a].Nodes.front()) && !OnRing(Chains[b].Nodes.back());
				P.bEndClosed = P.I1 == N && R[P.I1].TwinS < 1.5 * Step && !OnRing(Chains[a].Nodes.back()) && !OnRing(Chains[b].Nodes.front());
				P.Z0 = P.bStartClosed ? P.I0 : P.I0 + EaseSamples;
				P.Z1 = P.bEndClosed ? P.I1 : P.I1 - EaseSamples;
				if ((P.Z1 - P.Z0) * Spacing[a] < MinCore)
				{
					TooShort += (P.I1 - P.I0) * Spacing[a] >= MinCore * 0.5 ? 1 : 0;
					continue;
				}
				const double A0 = P.bStartClosed ? 0.0 : Spacing[a] * P.I0, A1 = P.bEndClosed ? Chains[a].Length() : Spacing[a] * P.I1;
				const double B0 = P.bEndClosed ? 0.0 : R[P.I1].TwinS, B1 = P.bStartClosed ? LB : R[P.I0].TwinS;
				if (!Free(a, A0, A1) || !Free(b, B0, B1))
				{
					continue;
				}
				Taken[a].push_back({ A0, A1 });
				Taken[b].push_back({ B0, B1 });
				Pairings.push_back(P);
			}
		}
		// (what is a half, and which junctions are on the stretches: the tags read these)
		for (const Pairing& P : Pairings)
		{
			for (const int32_t c : { P.A, P.B })
			{
				const Chain& C = Chains[c];
				const double From = c == P.A ? (P.bStartClosed ? 0.0 : Spacing[c] * P.I0) : (P.bEndClosed ? 0.0 : Rungs[P.A][P.I1].TwinS);
				const double To = c == P.A ? (P.bEndClosed ? C.Length() : Spacing[c] * P.I1) : (P.bStartClosed ? C.Length() : Rungs[P.A][P.I0].TwinS);
				for (size_t k = 0; k < C.Edges.size(); ++k)
				{
					if (C.EdgeFrom[k] < To && C.EdgeFrom[k + 1] > From)
					{
						Out.bHalf[C.Edges[k]] = 1;
					}
				}
				for (size_t k = 0; k < C.Nodes.size(); ++k)
				{
					if (C.EdgeFrom[k] >= From - NodeSnap && C.EdgeFrom[k] <= To + NodeSnap)
					{
						Out.bOn[C.Nodes[k]] = 1;
					}
				}
			}
		}
		F->Chains = std::move(Chains);
		F->Rungs = std::move(Rungs);
		F->Spacing = std::move(Spacing);
		F->Pairings = std::move(Pairings);
		F->TooShort = TooShort;
		return Out;
	}

	int32_t LayCarriageways(RoadGraph& Graph, const DualRoads& Dual, bool bDriveLeft, const LogFn& Log)
	{
		const Found* F = static_cast<const Found*>(Dual.Found.get());
		if (!F || F->NumEdges != static_cast<int32_t>(Graph.Edges.size()))
		{
			FitTwins(Graph);	// (nothing found, or the graph changed since: nothing to build from)
			return 0;
		}
		const int32_t NumEdges = F->NumEdges;
		const std::vector<Chain>& Chains = F->Chains;
		const std::vector<std::vector<Rung>>& Rungs = F->Rungs;
		const std::vector<double>& Spacing = F->Spacing;
		const std::vector<Pairing>& Pairings = F->Pairings;
		const int32_t NumChains = static_cast<int32_t>(Chains.size());
		const int32_t TooShort = F->TooShort;
		if (Pairings.empty())
		{
			if (Log && F->bAnyPairs)
			{
				Log(Format("[Roads] no dual carriageways built as one road (%d pairs too short)", TooShort));
			}
			FitTwins(Graph);
			return 0;
		}

		// --- 5. the new roads ---
		std::vector<RoadEdge> Built;
		std::vector<int32_t> NodeMap(Graph.Nodes.size());
		for (size_t n = 0; n < NodeMap.size(); ++n)
		{
			NodeMap[n] = static_cast<int32_t>(n);
		}
		std::set<int32_t> Moved;	// nodes given a new place (the roads ending there follow)
		std::map<int32_t, float> OneRoadNodes;	// the one roads' junctions, and how wide the road is there (cm, half)
		auto AddNode = [&Graph](const Vec2& Where, int32_t Layer)
		{
			RoadNode& Node = Graph.Nodes.emplace_back();
			Node.Position = Where;
			Node.Layer = Layer;
			return static_cast<int32_t>(Graph.Nodes.size()) - 1;
		};
		// a chain split at a distance along it: at its own junction if one is that near, otherwise a new node there
		std::map<std::pair<int32_t, int64_t>, int32_t> SplitNodes;
		auto SplitAt = [&](int32_t c, double& At)
		{
			const Chain& C = Chains[c];
			for (size_t k = 0; k < C.Nodes.size(); ++k)
			{
				if (std::abs(C.EdgeFrom[k] - At) < NodeSnap)
				{
					At = C.EdgeFrom[k];
					return C.Nodes[k];
				}
			}
			const auto Key = std::make_pair(c, static_cast<int64_t>(std::llround(At)));
			const auto Found = SplitNodes.find(Key);
			if (Found != SplitNodes.end())
			{
				return Found->second;
			}
			const int32_t Node = AddNode(C.At(At), Graph.Edges[C.EdgeAt(At)].Layer);
			SplitNodes[Key] = Node;
			return Node;
		};
		auto Copy = [](const RoadEdge& From)
		{
			RoadEdge Edge = From;
			Edge.Points.clear();
			Edge.Heights.clear();
			Edge.StartTaper = {};
			Edge.EndTaper = {};
			return Edge;
		};
		int32_t Part = 1000000;	// (the one roads' pieces: numbered apart from the map's own)
		struct Cut { double At; int32_t Node; };
		std::vector<std::vector<Cut>> Cuts(NumChains);	// each chain's splits, where its kept pieces end
		std::vector<std::vector<Interval>> Gone(NumChains);	// and the stretches rebuilt (one road or Y)
		int32_t Junctions = 0;
		double BuiltLength = 0.0;
		for (const Pairing& P : Pairings)
		{
			const Chain& A = Chains[P.A];
			const Chain& B = Chains[P.B];
			const std::vector<Rung>& R = Rungs[P.A];
			const double DA = Spacing[P.A];
			const int32_t Count = P.I1 - P.I0 + 1;
			auto Index = [&P](int32_t i) { return static_cast<size_t>(i - P.I0); };

			// across the road at each rung: its middle, its half width and its median
			std::vector<Vec2> Middle(Count), Raw(Count);
			std::vector<double> Half(Count), Median(Count);
			for (int32_t i = P.I0; i <= P.I1; ++i)
			{
				const RoadEdge& Own = Graph.Edges[A.EdgeAt(DA * i)];
				const RoadEdge& Twin = Graph.Edges[B.EdgeAt(R[i].TwinS)];
				const Vec2 Over = (R[i].Other - R[i].Own).Normal();
				const Vec2 OuterA = R[i].Own - Over * Own.HalfWidth, OuterB = R[i].Other + Over * Twin.HalfWidth;
				Raw[Index(i)] = (OuterA + OuterB) * 0.5;
				Half[Index(i)] = Distance(OuterA, OuterB) * 0.5;
				// (each half's inner shoulder, by the median, is the median's too: the oncoming side's)
				const float InnerA = bDriveLeft ? Own.ShoulderRight : Own.ShoulderLeft, InnerB = bDriveLeft ? Twin.ShoulderRight : Twin.ShoulderLeft;
				Median[Index(i)] = std::max(0.0, R[i].Gap) + InnerA + InnerB;
			}
			for (int32_t k = 0; k < Count; ++k)
			{
				Vec2 Sum(0.0, 0.0);
				int32_t Used = 0;
				for (int32_t m = std::max(0, k - SmoothReach); m <= std::min(Count - 1, k + SmoothReach); ++m)
				{
					Sum = Sum + Raw[m];
					++Used;
				}
				Middle[k] = Sum * (1.0 / Used);
			}
			Middle.front() = Raw.front();
			Middle.back() = Raw.back();

			// the ends: where both halves end (their junction becomes the one road's), or a Y back into the two lines
			// (an end where another one road already ends, its halves carrying on into these: that road's end, so the two are one
			// road joined, not two ends side by side with their heights solved apart; Tunnel Aureglia into Boulevard du Larvotto)
			auto SharedEnd = [&](int32_t OldA, int32_t OldB)
			{
				for (const int32_t Old : { OldA, OldB })
				{
					if (NodeMap[Old] != Old && OneRoadNodes.count(NodeMap[Old]))
					{
						return NodeMap[Old];
					}
				}
				return -1;
			};
			const int32_t Layer = Graph.Edges[A.EdgeAt(DA * P.Z0)].Layer;
			auto EndAt = [&](int32_t At, int32_t Shared)
			{
				if (Shared < 0)
				{
					return AddNode(Middle[Index(At)], Layer);
				}
				Middle[Index(At)] = Graph.Nodes[Shared].Position;
				return Shared;
			};
			const int32_t StartNode = EndAt(P.Z0, P.bStartClosed ? SharedEnd(A.Nodes.front(), B.Nodes.back()) : -1);
			int32_t EndNode = EndAt(P.Z1, P.bEndClosed ? SharedEnd(A.Nodes.back(), B.Nodes.front()) : -1);
			if (EndNode == StartNode)
			{
				EndNode = AddNode(Middle[Index(P.Z1)], Layer);
			}
			OneRoadNodes[StartNode] = std::max(OneRoadNodes[StartNode], static_cast<float>(Half[Index(P.Z0)]));
			OneRoadNodes[EndNode] = std::max(OneRoadNodes[EndNode], static_cast<float>(Half[Index(P.Z1)]));
			double A0 = DA * P.I0, A1 = DA * P.I1, B0 = R[P.I1].TwinS, B1 = R[P.I0].TwinS;
			int32_t CutA0 = -1, CutA1 = -1, CutB0 = -1, CutB1 = -1;
			if (P.bStartClosed)
			{
				A0 = 0.0;
				B1 = B.Length();
				NodeMap[A.Nodes.front()] = StartNode;
				NodeMap[B.Nodes.back()] = StartNode;
			}
			else
			{
				CutA0 = SplitAt(P.A, A0);
				CutB1 = SplitAt(P.B, B1);
			}
			if (P.bEndClosed)
			{
				A1 = A.Length();
				B0 = 0.0;
				NodeMap[A.Nodes.back()] = EndNode;
				NodeMap[B.Nodes.front()] = EndNode;
			}
			else
			{
				CutA1 = SplitAt(P.A, A1);
				CutB0 = SplitAt(P.B, B0);
			}
			Gone[P.A].push_back({ A0, A1 });
			Gone[P.B].push_back({ B0, B1 });
			if (CutA0 >= 0) { Cuts[P.A].push_back({ A0, CutA0 }); }
			if (CutA1 >= 0) { Cuts[P.A].push_back({ A1, CutA1 }); }
			if (CutB0 >= 0) { Cuts[P.B].push_back({ B0, CutB0 }); }
			if (CutB1 >= 0) { Cuts[P.B].push_back({ B1, CutB1 }); }

			// the junctions on either half within the stretch: on the one road (side streets near each other along it meeting
			// it at one), or kept on their half's Y, moved with it
			struct Stop { int32_t i; int32_t Node; bool bA; };
			std::vector<Stop> Stops;
			for (size_t k = 1; k + 1 < A.Nodes.size(); ++k)
			{
				if (A.EdgeFrom[k] > A0 + 1.0 && A.EdgeFrom[k] < A1 - 1.0)
				{
					Stops.push_back({ std::clamp(static_cast<int32_t>(std::lround(A.EdgeFrom[k] / DA)), P.I0, P.I1), A.Nodes[k], true });
				}
			}
			for (size_t k = 1; k + 1 < B.Nodes.size(); ++k)
			{
				if (B.EdgeFrom[k] > B0 + 1.0 && B.EdgeFrom[k] < B1 - 1.0)
				{
					int32_t Nearest = P.I0;
					for (int32_t i = P.I0; i <= P.I1; ++i)
					{
						if (std::abs(R[i].TwinS - B.EdgeFrom[k]) < std::abs(R[Nearest].TwinS - B.EdgeFrom[k]))
						{
							Nearest = i;
						}
					}
					Stops.push_back({ Nearest, B.Nodes[k], false });
				}
			}
			std::sort(Stops.begin(), Stops.end(), [](const Stop& X, const Stop& Y) { return X.i < Y.i; });
			const int32_t Reach = static_cast<int32_t>(std::ceil(ClusterReach / DA));
			std::vector<std::pair<int32_t, int32_t>> Marks{ { P.Z0, StartNode } };	// (sample, node) along the one road
			std::vector<Stop> LegStops;
			for (size_t s = 0; s < Stops.size();)
			{
				if (Stops[s].i < P.Z0 - Reach / 2 || Stops[s].i > P.Z1 + Reach / 2)
				{
					// (on a Y: inside it, not at its tip; two at one place are one junction)
					Stop Here = Stops[s++];
					Here.i = std::clamp(Here.i, P.I0 + 1, P.I1 - 1);
					const auto Same = std::find_if(LegStops.begin(), LegStops.end(), [&](const Stop& X) { return X.bA == Here.bA && X.i == Here.i; });
					if (Same != LegStops.end())
					{
						NodeMap[Here.Node] = Same->Node;
					}
					else
					{
						LegStops.push_back(Here);
					}
					continue;
				}
				// a group: everything within Reach of its first
				size_t e = s;
				int32_t Sum = 0;
				while (e < Stops.size() && Stops[e].i <= Stops[s].i + Reach && Stops[e].i >= P.Z0 - Reach / 2 && Stops[e].i <= P.Z1 + Reach / 2)
				{
					Sum += Stops[e].i;
					++e;
				}
				const int32_t At = std::clamp(static_cast<int32_t>(std::lround(static_cast<double>(Sum) / static_cast<double>(e - s))), P.Z0, P.Z1);
				int32_t Node;
				if (At - P.Z0 <= Reach / 2)
				{
					Node = StartNode;
				}
				else if (P.Z1 - At <= Reach / 2)
				{
					Node = EndNode;
				}
				else
				{
					Node = AddNode(Middle[Index(At)], Layer);
					OneRoadNodes[Node] = static_cast<float>(Half[Index(At)]);
					Marks.emplace_back(At, Node);
				}
				for (size_t k = s; k < e; ++k)
				{
					NodeMap[Stops[k].Node] = Node;
				}
				++Junctions;
				s = e;
			}
			Marks.emplace_back(P.Z1, EndNode);
			std::sort(Marks.begin(), Marks.end());

			// the one road, junction to junction (and split where a bridge starts or ends)
			std::vector<std::pair<int32_t, int32_t>> Pieces;
			for (size_t m = 0; m + 1 < Marks.size(); ++m)
			{
				int32_t From = Marks[m].first;
				int32_t FromNode = Marks[m].second;
				for (int32_t i = From + 1; i < Marks[m + 1].first; ++i)
				{
					if (Graph.Edges[A.EdgeAt(DA * i)].bBridge != Graph.Edges[A.EdgeAt(DA * (i - 1))].bBridge && i - From > 2 && Marks[m + 1].first - i > 2)
					{
						const int32_t Node = AddNode(Middle[Index(i)], Layer);
						Pieces.emplace_back(From, i);
						Built.push_back({});
						Built.back().StartNode = FromNode;
						Built.back().EndNode = Node;
						From = i;
						FromNode = Node;
					}
				}
				Pieces.emplace_back(From, Marks[m + 1].first);
				Built.push_back({});
				Built.back().StartNode = FromNode;
				Built.back().EndNode = Marks[m + 1].second;
			}
			for (size_t k = 0; k < Pieces.size(); ++k)
			{
				RoadEdge& Edge = Built[Built.size() - Pieces.size() + k];
				const auto [From, To] = Pieces[k];
				const int32_t Mid = (From + To) / 2;
				const RoadEdge& Own = Graph.Edges[A.EdgeAt(DA * Mid)];
				const RoadEdge& Twin = Graph.Edges[B.EdgeAt(R[Mid].TwinS)];
				const int32_t S = Edge.StartNode, E = Edge.EndNode;
				Edge = Copy(Own);
				Edge.StartNode = S;
				Edge.EndNode = E;
				Edge.bOneway = false;
				Edge.Lanes = Own.Lanes + Twin.Lanes;
				Edge.Name = Own.Name.empty() ? Twin.Name : Own.Name;
				Edge.SpeedKmh = std::max(Own.SpeedKmh, Twin.SpeedKmh);
				// (its outer shoulders are each half's outer one: A's on its own side, B's on the far side)
				Edge.ShoulderLeft = bDriveLeft ? Own.ShoulderLeft : Twin.ShoulderRight;
				Edge.ShoulderRight = bDriveLeft ? Twin.ShoulderLeft : Own.ShoulderRight;
				double HalfSum = 0.0, MedianSum = 0.0;
				for (int32_t i = From; i <= To; ++i)
				{
					Edge.Points.push_back(Middle[Index(i)]);
					HalfSum += Half[Index(i)];
					MedianSum += Median[Index(i)];
					BuiltLength += i > From ? Distance(Middle[Index(i - 1)], Middle[Index(i)]) : 0.0;
				}
				Edge.HalfWidth = static_cast<float>(HalfSum / (To - From + 1));
				Edge.Median = static_cast<float>(MedianSum / (To - From + 1));
				// (its ends as wide as the halves are there, so it meets them, at a Y or the next piece, without a step)
				const float Reach = static_cast<float>(std::min(2000.0, 0.5 * DA * (To - From)));
				Edge.StartTaper = { static_cast<float>(Half[Index(From)]) - Edge.HalfWidth, 0.0f, 0.0f, Reach };
				Edge.EndTaper = { static_cast<float>(Half[Index(To)]) - Edge.HalfWidth, 0.0f, 0.0f, Reach };
				Edge.WayPart = Part++;
			}

			// the Y at each open end: each half on its own line (its lanes where the one road's are), turning into the one road's
			// end only for its last Ease, its junctions on the way kept (the half's own piece, split at them)
			auto Leg = [&](const Chain& C, bool bA, int32_t Far, int32_t Near, int32_t FarNode, int32_t NearNode)
			{
				// samples Far (on the half's own line) to Near (the one road's end), in the half's driving order
				std::vector<int32_t> Order;
				const bool bOutward = bA ? Far > Near : Far < Near;	// (driving from the one road out to the Y's tip)
				for (int32_t i = Far; ; i += Near > Far ? 1 : -1)
				{
					Order.push_back(i);
					if (i == Near)
					{
						break;
					}
				}
				if (bOutward)
				{
					std::reverse(Order.begin(), Order.end());
				}
				auto Place = [&](int32_t i) { return bA ? R[i].Own : R[i].Other; };
				const int32_t Turn = std::max(1, static_cast<int32_t>(std::ceil(Ease / DA)));
				RoadEdge Edge = Copy(Graph.Edges[bA ? C.EdgeAt(DA * Far) : C.EdgeAt(R[Far].TwinS)]);
				// (each leg as wide as its side of the one road where they meet, so the two lie side by side, not over each other)
				Edge.HalfWidth = std::min(Edge.HalfWidth, static_cast<float>(std::max(MinLegHalf, 0.5 * (Half[Index(Near)] - 0.5 * Median[Index(Near)]))));
				Edge.StartNode = bOutward ? NearNode : FarNode;
				Edge.Points.push_back(bOutward ? Middle[Index(Near)] : Graph.Nodes[FarNode].Position);
				for (size_t k = 1; k < Order.size(); ++k)
				{
					const int32_t i = Order[k];
					const auto Here = std::find_if(LegStops.begin(), LegStops.end(), [&](const Stop& X) { return X.bA == bA && X.i == i; });
					const bool bLast = k + 1 == Order.size();
					if (bLast)
					{
						Edge.Points.push_back(bOutward ? Graph.Nodes[FarNode].Position : Middle[Index(Near)]);
						Edge.EndNode = bOutward ? FarNode : NearNode;
						Edge.WayPart = Part++;
						Built.push_back(Edge);
					}
					else if (Here != LegStops.end())
					{
						const Vec2 At = Place(i);
						Graph.Nodes[Here->Node].Position = At;
						Moved.insert(Here->Node);
						Edge.Points.push_back(At);
						Edge.EndNode = Here->Node;
						Edge.WayPart = Part++;
						Built.push_back(Edge);
						Edge.Points.assign(1, At);
						Edge.StartNode = Here->Node;
					}
					else if (std::abs(i - Near) >= Turn)
					{
						Edge.Points.push_back(Place(i));
					}
				}
			};
			if (!P.bStartClosed)
			{
				Leg(A, true, P.I0, P.Z0, CutA0, StartNode);
				Leg(B, false, P.I0, P.Z0, CutB1, StartNode);
			}
			if (!P.bEndClosed)
			{
				Leg(A, true, P.I1, P.Z1, CutA1, EndNode);
				Leg(B, false, P.I1, P.Z1, CutB0, EndNode);
			}
		}

		// --- 6. each half's pieces outside its stretches kept as they were, split where the stretches begin and end ---
		std::vector<uint8_t> Replaced(NumEdges, 0);
		for (int32_t c = 0; c < NumChains; ++c)
		{
			if (Gone[c].empty())
			{
				continue;
			}
			const Chain& C = Chains[c];
			for (size_t k = 0; k < C.Edges.size(); ++k)
			{
				const int32_t EdgeIndex = C.Edges[k];
				Replaced[EdgeIndex] = 1;
				// what is left of this piece once the stretches are taken out
				std::vector<Interval> Left{ { C.EdgeFrom[k], C.EdgeFrom[k + 1] } };
				for (const Interval& G : Gone[c])
				{
					std::vector<Interval> Still;
					for (const Interval& L : Left)
					{
						if (G.To <= L.From || G.From >= L.To)
						{
							Still.push_back(L);
							continue;
						}
						if (G.From > L.From) { Still.push_back({ L.From, G.From }); }
						if (G.To < L.To) { Still.push_back({ G.To, L.To }); }
					}
					Left = Still;
				}
				for (const Interval& L : Left)
				{
					if (L.To - L.From < 1.0)
					{
						continue;
					}
					auto NodeAt = [&](double At)
					{
						if (std::abs(At - C.EdgeFrom[k]) < 0.5) { return C.Nodes[k]; }
						if (std::abs(At - C.EdgeFrom[k + 1]) < 0.5) { return C.Nodes[k + 1]; }
						for (const Cut& X : Cuts[c])
						{
							if (std::abs(X.At - At) < 0.5)
							{
								return X.Node;
							}
						}
						return -1;
					};
					RoadEdge Edge = Copy(Graph.Edges[EdgeIndex]);
					Edge.StartNode = NodeAt(L.From);
					Edge.EndNode = NodeAt(L.To);
					Edge.Points = C.Between(L.From, L.To);
					if (Edge.StartNode >= 0 && Edge.EndNode >= 0 && Edge.StartNode != Edge.EndNode)
					{
						Built.push_back(std::move(Edge));
					}
				}
			}
		}

		// --- 7. into the graph: the halves' old pieces out, the new roads in, side streets onto the one road ---
		std::vector<RoadEdge> Edges;
		Edges.reserve(Graph.Edges.size() + Built.size());
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (!Replaced[EdgeIndex])
			{
				Edges.push_back(std::move(Graph.Edges[EdgeIndex]));
			}
		}
		const size_t FirstBuilt = Edges.size();
		for (RoadEdge& Edge : Built)
		{
			Edges.push_back(std::move(Edge));
		}
		for (size_t n = NodeMap.size(); n < Graph.Nodes.size(); ++n)
		{
			NodeMap.push_back(static_cast<int32_t>(n));	// (the new nodes are themselves)
		}
		size_t Kept = 0;
		for (size_t e = 0; e < Edges.size(); ++e)
		{
			RoadEdge& Edge = Edges[e];
			const int32_t S = NodeMap[Edge.StartNode], E = NodeMap[Edge.EndNode];
			const bool bSide = e < FirstBuilt;
			if (bSide && (S != Edge.StartNode || Moved.count(Edge.StartNode)))
			{
				// a side street onto the one road: its end at the junction's new place, its points inside the road dropped
				const Vec2 At = Graph.Nodes[S].Position;
				const auto Wide = OneRoadNodes.find(S);
				while (Wide != OneRoadNodes.end() && Edge.Points.size() > 2 && Distance(Edge.Points[1], At) < Wide->second)
				{
					Edge.Points.erase(Edge.Points.begin() + 1);
				}
				Edge.Points.front() = At;
			}
			if (bSide && (E != Edge.EndNode || Moved.count(Edge.EndNode)))
			{
				const Vec2 At = Graph.Nodes[E].Position;
				const auto Wide = OneRoadNodes.find(E);
				while (Wide != OneRoadNodes.end() && Edge.Points.size() > 2 && Distance(Edge.Points[Edge.Points.size() - 2], At) < Wide->second)
				{
					Edge.Points.erase(Edge.Points.end() - 2);
				}
				Edge.Points.back() = At;
			}
			Edge.StartNode = S;
			Edge.EndNode = E;
			// (a street across the median, now from the one road to itself, and a turn across it between two of its junctions)
			double Length = 0.0;
			for (size_t i = 0; i + 1 < Edge.Points.size(); ++i)
			{
				Length += Distance(Edge.Points[i], Edge.Points[i + 1]);
			}
			const bool bAcross = bSide && OneRoadNodes.count(S) && OneRoadNodes.count(E) && Length < 3.0 * ClusterReach;
			if (S == E || Edge.Points.size() < 2 || bAcross)
			{
				continue;
			}
			Edges[Kept++] = std::move(Edge);
		}
		Edges.resize(Kept);

		// the nodes still used, numbered again, and each one's roads
		std::vector<int32_t> Renumber(Graph.Nodes.size(), -1);
		std::vector<RoadNode> Nodes;
		for (RoadEdge& Edge : Edges)
		{
			for (int32_t* Node : { &Edge.StartNode, &Edge.EndNode })
			{
				if (Renumber[*Node] < 0)
				{
					Renumber[*Node] = static_cast<int32_t>(Nodes.size());
					Nodes.push_back(Graph.Nodes[*Node]);
					Nodes.back().Edges.clear();
				}
				*Node = Renumber[*Node];
			}
		}
		for (int32_t e = 0; e < static_cast<int32_t>(Edges.size()); ++e)
		{
			Nodes[Edges[e].StartNode].Edges.push_back(e);
			Nodes[Edges[e].EndNode].Edges.push_back(e);
		}
		Graph.Nodes = std::move(Nodes);
		Graph.Edges = std::move(Edges);
		if (Log)
		{
			Log(Format("[Roads] %d dual carriageways built as one road with a median (%.1f km; %d junctions on them; %d pairs too short, left as two)",
				static_cast<int32_t>(Pairings.size()), BuiltLength / 100000.0, Junctions, TooShort));
		}
		FitTwins(Graph);	// (the halves left as two)
		return static_cast<int32_t>(Pairings.size());
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadCarriageways() { return __DATE__ " " __TIME__; }
}
