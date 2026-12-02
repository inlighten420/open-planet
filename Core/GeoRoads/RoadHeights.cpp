// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadHeights.h"
#include "RoadGeometry.h"
#include "RoadPlates.h"
#include "RoadDesign.h"
#include "RoadPlaces.h"
#include "RoadStacks.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace georoads
{
	namespace
	{
		/**
		 *  How far (cm) a road class spreads a change of slope. The penalty on bending is this length to the fourth
		 *  power relative to the pull towards the ground, so it acts like a smoothing window a few times this long.
		 *  This is the everyday smoothing; the design rules (steepest grade, roundest crest) are enforced on top.
		 */
		double BendLength(const std::string& Highway)
		{
			if (StartsWith(Highway, "motorway") || StartsWith(Highway, "trunk")) { return 7000.0; }
			if (StartsWith(Highway, "primary") || StartsWith(Highway, "secondary")) { return 5000.0; }
			if (StartsWith(Highway, "tertiary")) { return 4000.0; }
			if (Highway == "residential" || Highway == "unclassified" || Highway == "living_street" || Highway == "road") { return 3000.0; }
			return 2500.0;
		}

		/** A tunnel's smoothness against a road's, in the main solve (it is re-laid evenly between its portals after) */
		constexpr double TunnelBend = 0.01;

		/** At a tunnel's mouth the height data reads the hillside the portal is cut into, not the road: the open road's last
		 *  MouthZone (cm) takes its ground from carrying its own line on from the MouthFit (cm) beyond, never higher than the
		 *  data (Boulevard Louis II's mouth read 12.9 m, the road there is at 7.4 m, as the data 8 m out says) */
		constexpr double MouthZone = 800.0;
		constexpr double MouthFit = 1000.0;

		/** Bigger roads pull a junction's height towards their own */
		double ClassWeight(const std::string& Highway)
		{
			if (StartsWith(Highway, "motorway") || StartsWith(Highway, "trunk")) { return 4.0; }
			if (StartsWith(Highway, "primary") || StartsWith(Highway, "secondary")) { return 3.0; }
			if (StartsWith(Highway, "tertiary")) { return 2.0; }
			return 1.0;
		}

		/** How much a broken rule's term is tightened each round, and the most it can be */
		constexpr double BoostStep = 4.0;
		constexpr double MaxBoost = 256.0;

		/** A grade term starts this many times stronger than the ground pull over the same length */
		constexpr double GradeStartWeight = 10.0;

		/** Small tolerances so rules met to within rounding don't keep tightening */
		constexpr double GradeTolerance = 1.02;
		constexpr double CurveTolerance = 1.1;

		/** The most any road may leave the measured ground to obey its grade (cm): beyond that it follows the land, which
		 *  the player knows better than the rules (Kaaimans goes down the way it does) */
		constexpr double MaxEarthworks = 300.0;

		/** The two halves of a dual carriageway are tied onto one plane across a median up to this wide (cm) */
		constexpr double MedianTie = 600.0;

		/** Two open roads that overlap on measured ground (LiDAR) but whose measured heights there differ by more than this (cm)
		 *  are two levels side by side (a wall between), not one surface: the open ends of Boulevard du Larvotto and Bretelle
		 *  Ostende, 4 m apart in height, tied as one held Larvotto's tunnel mouth 3 m over the road. (Not decks: a deck's data
		 *  is the ground under it) */
		constexpr double LevelsApart = 200.0;
		/** The same for the new road stack's firm ties, whatever the roads' ground is known by: tarmac that is one surface has
		 *  one ground to within decimetres. At 2 m a chain of ties up a stepped hillside, each link under it, drew the lowest
		 *  road up 1.8 m. Monaco at 2 m / 1 m / 0.5 m: 94.3% / 94.4% / 94.2%; Cape Town at 2 m / 1 m: 96.2% / 96.2% */
		constexpr double FirmLevelsApart = 100.0;

		/** Roads on other levels that leave one node are one surface this far out from it, where their lanes overlap (cm) */
		constexpr double ForkReach = 4500.0;

		/** "Land" style: the land's own slope is measured over this far either side (cm), a road is allowed that slope
		 *  times LandTrendMargin (plus 1%) before a bump counts, and it may leave the measured ground by LandEarthworks (cm) */
		constexpr double LandTrendHalfLength = 10000.0;
		constexpr double LandTrendMargin = 1.15;
		constexpr double LandEarthworks = 150.0;

		double Seconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		double SmoothStep(double A, double B, double X)
		{
			if (X < A)
			{
				return 0.0;
			}
			if (X >= B)
			{
				return 1.0;
			}
			const double T = (X - A) / (B - A);
			return T * T * (3.0 - 2.0 * T);
		}

		double Sign(double X) { return X > 0.0 ? 1.0 : X < 0.0 ? -1.0 : 0.0; }
		double Lerp(double A, double B, double T) { return A + T * (B - A); }
		int32_t FloorToInt(double X) { return static_cast<int32_t>(std::floor(X)); }

		/** A grid cell, as one hashable number */

		using Entry = std::tuple<int32_t, int32_t, double>;

		/** A symmetric sparse matrix in compressed rows, built from (row, column, value) entries */
		struct Sparse
		{
			std::vector<int32_t> RowStart;
			std::vector<int32_t> Columns;
			std::vector<double> Values;

			void Build(int32_t NumRows, std::vector<Entry>& Entries)
			{
				std::sort(Entries.begin(), Entries.end(), [](const Entry& A, const Entry& B)
				{
					return std::get<0>(A) != std::get<0>(B) ? std::get<0>(A) < std::get<0>(B) : std::get<1>(A) < std::get<1>(B);
				});
				// entries for the same cell are added together
				RowStart.assign(NumRows + 1, 0);
				Columns.clear();
				Values.clear();
				int32_t PreviousRow = -1, PreviousColumn = -1;
				for (const Entry& E : Entries)
				{
					if (std::get<0>(E) == PreviousRow && std::get<1>(E) == PreviousColumn)
					{
						Values.back() += std::get<2>(E);
						continue;
					}
					Columns.push_back(std::get<1>(E));
					Values.push_back(std::get<2>(E));
					++RowStart[std::get<0>(E) + 1];
					PreviousRow = std::get<0>(E);
					PreviousColumn = std::get<1>(E);
				}
				for (int32_t Row = 0; Row < NumRows; ++Row)
				{
					RowStart[Row + 1] += RowStart[Row];
				}
			}

			void Multiply(const ParallelForFn& ParallelFor, const std::vector<double>& X, std::vector<double>& Y) const
			{
				ParallelFor(static_cast<int32_t>(RowStart.size()) - 1, [&](int32_t Row)
				{
					double Sum = 0.0;
					for (int32_t i = RowStart[Row]; i < RowStart[Row + 1]; ++i)
					{
						Sum += Values[i] * X[Columns[i]];
					}
					Y[Row] = Sum;
				});
			}

			double At(int32_t Row, int32_t Column) const
			{
				for (int32_t i = RowStart[Row]; i < RowStart[Row + 1]; ++i)
				{
					if (Columns[i] == Column)
					{
						return Values[i];
					}
				}
				return 0.0;
			}
		};

		double DotProduct(const std::vector<double>& A, const std::vector<double>& B)
		{
			double Sum = 0.0;
			for (size_t i = 0; i < A.size(); ++i)
			{
				Sum += A[i] * B[i];
			}
			return Sum;
		}

		/** Coefficients of the change of slope (curvature, 1/cm) at the middle of three points */
		void BendCoefficients(double LengthAB, double LengthBC, double (&Out)[3])
		{
			const double Span = 0.5 * (LengthAB + LengthBC);
			Out[0] = 1.0 / (LengthAB * Span);
			Out[1] = -(1.0 / LengthAB + 1.0 / LengthBC) / Span;
			Out[2] = 1.0 / (LengthBC * Span);
		}

		/** One road segment between two unknowns, and the most its two ends may differ in height (cm) */
		struct GradeLink
		{
			int32_t Other = -1;
			double MaxRise = 0.0;
		};

		using MinHeap = std::priority_queue<std::pair<double, int32_t>, std::vector<std::pair<double, int32_t>>, std::greater<std::pair<double, int32_t>>>;

		/**
		 *  The lowest heights that keep every segment within its limit and never go above Heights:
		 *  Out[i] = min over all j of (Heights[j] + the most the road may rise on the way from j to i).
		 *  A shortest-path search over the network, started from every point at once.
		 */
		void LowerEnvelope(const std::vector<double>& Heights, const std::vector<std::vector<GradeLink>>& Links, std::vector<double>& Out)
		{
			Out = Heights;
			std::vector<std::pair<double, int32_t>> Start;
			Start.reserve(Heights.size());
			for (int32_t i = 0; i < static_cast<int32_t>(Heights.size()); ++i)
			{
				Start.emplace_back(Heights[i], i);
			}
			MinHeap Heap(std::greater<std::pair<double, int32_t>>(), std::move(Start));
			while (!Heap.empty())
			{
				const std::pair<double, int32_t> Top = Heap.top();
				Heap.pop();
				if (Top.first > Out[Top.second])
				{
					continue;	// a stale entry: this point was lowered since
				}
				for (const GradeLink& Link : Links[Top.second])
				{
					const double Candidate = Top.first + Link.MaxRise;
					if (Candidate < Out[Link.Other])
					{
						Out[Link.Other] = Candidate;
						Heap.emplace(Candidate, Link.Other);
					}
				}
			}
		}

		/**
		 *  Heights that obey every segment's grade limit exactly: the middle between the lowest and highest heights that
		 *  obey it while staying below and above the given ones. Where the road already obeys, nothing moves; elsewhere
		 *  the top of a rise is cut down and the dip filled by the same amount, the way a road is built with cut and fill.
		 */
		void LimitGrades(std::vector<double>& Heights, const std::vector<std::vector<GradeLink>>& Links)
		{
			std::vector<double> Lower, Negated(Heights.size()), Upper;
			LowerEnvelope(Heights, Links, Lower);
			for (size_t i = 0; i < Heights.size(); ++i)
			{
				Negated[i] = -Heights[i];
			}
			LowerEnvelope(Negated, Links, Upper);
			for (size_t i = 0; i < Heights.size(); ++i)
			{
				Heights[i] = 0.5 * (Lower[i] - Upper[i]);
			}
		}

		/**
		 *  The steepest a road may be where it follows the ground because obeying its design grade would need too much
		 *  earthworks: old passes and town streets really are steeper than today's rules. National roads stay within 10%
		 *  (the N2 down Kaaimans); beyond that they're on a big embankment or a bridge.
		 */
		double RelaxedGradeCap(const RoadDesign& Rules, const std::string& Highway)
		{
			if (Highway == "track") { return 0.35; }
			if (Highway == "raceway") { return 0.20; }	// (a circuit follows its hill: the Nordschleife's steepest is ~17%)
			switch (Rules.Rank)
			{
			case 4:  return std::max(static_cast<double>(Rules.MaxGradeMountain), 0.10);	// old national road passes (Kaaimans)
			case 3:  return 0.12;
			case 2:  return 0.20;
			default: return 0.30;
			}
		}

		/** Roads whose surfaces overlap (a slip road merging, a wide junction, a car park, the two halves of a dual carriageway
		 *  across a median up to MedianTie): they must be at one height where they overlap, or the car meets a ledge where one
		 *  surface rises above the other */
		std::vector<OverlapTie> FindOverlapTies(const RoadGraph& Graph, const std::vector<std::vector<Vec2>>& Points, const std::vector<std::vector<float>>& Data, const Numbering& Unknowns,
			const std::vector<std::vector<double>>& Ground)
		{
			std::vector<OverlapTie> Ties;
			const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
			auto Unknown = [&Unknowns](int32_t EdgeIndex, int32_t Point) { return Unknowns.At(EdgeIndex, Point); };
			auto Count = [&Points](int32_t EdgeIndex) { return static_cast<int32_t>(Points[EdgeIndex].size()); };
			constexpr double Cell = 2000.0;
			std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Grid;	// cell -> (edge, segment start)
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const std::vector<Vec2>& P = Points[EdgeIndex];
				for (int32_t i = 0; i + 1 < Count(EdgeIndex); ++i)
				{
					const Vec2 Mid = (P[i] + P[i + 1]) * 0.5;
					Grid[CellKey(FloorToInt(Mid.X / Cell), FloorToInt(Mid.Y / Cell))].emplace_back(EdgeIndex, i);
				}
			}

			struct Near { int32_t Edge; double Distance; int32_t Segment; double T; };
			std::vector<Near> Nearest;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				for (int32_t i = 0; i < N; ++i)
				{
					const int32_t HomeX = FloorToInt(P[i].X / Cell), HomeY = FloorToInt(P[i].Y / Cell);
					const double Spacing = 0.5 * ((i > 0 ? Distance(P[i - 1], P[i]) : 0.0) + (i + 1 < N ? Distance(P[i], P[i + 1]) : 0.0));

					// the nearest overlapping piece of each other road (in the order they're first met)
					Nearest.clear();
					for (int32_t X = HomeX - 1; X <= HomeX + 1; ++X)
					{
						for (int32_t Y = HomeY - 1; Y <= HomeY + 1; ++Y)
						{
							const auto Found = Grid.find(CellKey(X, Y));
							if (Found == Grid.end())
							{
								continue;
							}
							for (const std::pair<int32_t, int32_t>& Entry : Found->second)
							{
								const RoadEdge& Other = Graph.Edges[Entry.first];
								if (Entry.first == EdgeIndex)
								{
									continue;
								}
								// (the same level, or two roads leaving one node, tunnels of different layers say: where their lanes overlap
								// near it they are one surface, and part further out. Two tunnels leaving one node part so on the same level
								// too: two tubes are two, however close the map draws them (Bretelle Ostende, climbing out beside Boulevard
								// du Larvotto's tube for 70 m, held its mouth up 4 m). Two decks may be one viaduct: they stay tied)
								// (both on structures: a road in the open meets a tunnel at its mouth, and the ground is the one that is measured)
								const auto bOpen = [](const RoadEdge& E) { return !E.bTunnel && !E.bBridge && E.Layer == 0; };
								bool bFork = false, bForked = false;
								for (const int32_t Node : { Edge.StartNode, Edge.EndNode })
								{
									if (!bOpen(Edge) && !bOpen(Other) && Node >= 0 && (Node == Other.StartNode || Node == Other.EndNode))
									{
										if (Distance(Graph.Nodes[Node].Position, P[i]) < ForkReach)
										{
											bFork = true;
										}
										else if (Edge.bTunnel && Other.bTunnel)
										{
											bForked = true;
										}
									}
								}
								if (Other.Layer != Edge.Layer || (Other.bBridge || Other.bTunnel) != (Edge.bBridge || Edge.bTunnel))
								{
									if (!bFork)
									{
										continue;
									}
								}
								const std::vector<Vec2>& Q = Points[Entry.first];
								const Vec2 AB = Q[Entry.second + 1] - Q[Entry.second];
								const double T = AB.SizeSquared() > 1.0 ? std::clamp(Dot(P[i] - Q[Entry.second], AB) / AB.SizeSquared(), 0.0, 1.0) : 0.0;
								const double Gap = Distance(Q[Entry.second] + AB * T, P[i]);

								// the two halves of a dual carriageway (one-way roads side by side going opposite ways)
								// are built on one plane, across a median of up to MedianTie; where they really split onto
								// two levels they're further apart than that
								const Vec2 Own = (P[std::min(i + 1, N - 1)] - P[std::max(i - 1, 0)]).Normal();
								const bool bCarriageways = Edge.bOneway && Other.bOneway && Dot(Own, AB.Normal()) < -0.85;
								const double Reach = bCarriageways ? Edge.HalfWidth + Other.HalfWidth + MedianTie : 0.8 * (Edge.HalfWidth + Other.HalfWidth);
								if (Gap > Reach || (bForked && !bFork && !bCarriageways))
								{
									continue;
								}
								// (two tunnel tubes are two roads, 2026-11-22: a wall between them, each on its own slope, one surface only where
								// they join (bFork). Tied as a dual carriageway's halves, Monaco's Rocher tubes by the pit entry (one 5 m over
								// the other, because Tunnel Rocher Albert Ier leaves the low one and passes under the high one) were pulled
								// onto one plane: a 6 m hump in one, a sag in the other, the road between squeezed under both.
								if (Edge.bTunnel && Other.bTunnel && !bFork)
								{
									continue;
								}
								const std::vector<float>& DP = Data[EdgeIndex];
								const std::vector<float>& DQ = Data[Entry.first];
								// (the new road stack, its ties firm: two roads in the open whose ground differs by over LevelsApart where
								// they would be tied are two levels, measured or not, and by the ground the solve pulls them to (Ground: at
								// a tunnel's mouth the raw data is the hillside over it, not the road). The road out of Boulevard du
								// Larvotto's tunnel, its ground at 19.2 m, was tied to three roads over it with theirs at 24.5: tied weakly
								// it gave way; tied firmly its mouth stood 3 m in the air, and its tunnel sagged 3 m to come back under it)
								if (bOpen(Edge) && bOpen(Other) && Ground[EdgeIndex].size() == P.size() && Ground[Entry.first].size() == Q.size()
									&& std::abs(Ground[EdgeIndex][i] - Lerp(Ground[Entry.first][Entry.second], Ground[Entry.first][Entry.second + 1], T)) > FirmLevelsApart)
								{
									continue;
								}
								if (bOpen(Edge) && bOpen(Other) && Edge.bMeasured && Other.bMeasured && DP.size() == P.size() && DQ.size() == Q.size()
									&& std::abs(DP[i] - Lerp(static_cast<double>(DQ[Entry.second]), static_cast<double>(DQ[Entry.second + 1]), T)) > LevelsApart)
								{
									continue;
								}
								auto Best = std::find_if(Nearest.begin(), Nearest.end(), [&](const Near& Item) { return Item.Edge == Entry.first; });
								if (Best == Nearest.end())
								{
									Nearest.push_back({ Entry.first, Gap, Entry.second, T });
								}
								else if (Gap < Best->Distance)
								{
									*Best = { Entry.first, Gap, Entry.second, T };
								}
							}
						}
					}

					const int32_t U = Unknown(EdgeIndex, i);
					for (const Near& Item : Nearest)
					{
						const int32_t A = Unknown(Item.Edge, Item.Segment);
						const int32_t B = Unknown(Item.Edge, Item.Segment + 1);
						if (A == U || B == U)
						{
							continue;	// the same junction node: already one height
						}
						OverlapTie Tie;
						Tie.Point = U;
						Tie.A = A;
						Tie.B = B;
						Tie.PointEdge = EdgeIndex;
						Tie.OtherEdge = Item.Edge;
						Tie.T = Item.T;
						// firm: overlapping surfaces really are one surface, and here, in the solve, is the only place the roads round
					// them can give way for it (a pass after the heights could only trade holes for launches: RoadOverlaps.h).
					// Cape Town by its strength (holes / jolts / launches / leaning / too steep): 20 (as it was) 220 / 266 / 212 / 53 /
					// 419; 100: 144 / 210 / 195 / 42 / 440; 400: 85 / 175 / 180 / 28 / 488; 2000: 74 / 165 / 191 / 21 / 595
					Tie.Weight = 400.0 * std::max(Spacing, 100.0);
						Ties.push_back(Tie);
					}
				}
			}
			return Ties;
		}
	}

	void SolveHeights(RoadGraph& Graph, const std::vector<std::vector<Vec2>>& Points, const std::vector<std::vector<float>>& Data,
		std::vector<std::vector<float>>& Out, const HeightOptions& Options)
	{
		const double Start = Seconds();
		const ParallelForFn ParallelFor = Options.ParallelFor ? Options.ParallelFor : ParallelForFn(&ThreadsParallelFor);
		auto Log = [&Options](const std::string& Line) { if (Options.Log) { Options.Log(Line); } };

		// --- unknowns: one per node, plus each edge's inner points ---
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		const Numbering Unknowns(Graph, Points);
		const int32_t NumUnknowns = Unknowns.Count;
		auto Unknown = [&Unknowns](int32_t EdgeIndex, int32_t Point) { return Unknowns.At(EdgeIndex, Point); };
		auto Count = [&Points](int32_t EdgeIndex) { return static_cast<int32_t>(Points[EdgeIndex].size()); };
		// --- the design rules of every road, and the grade each of its segments may have ---
		std::vector<RoadDesign> Design(NumEdges);
		std::vector<std::vector<double>> GradeLimit(NumEdges);	// per segment
		{
			// the biggest road at each node: a smaller road arriving there is a side road and levels out before it; and so does
			// every road arriving at a roundabout, whatever its class (a car joins the ring off a level landing, not a slope)
			std::vector<int32_t> NodeRank(NumNodes, 0);
			std::vector<uint8_t> OnRing(NumNodes, 0);
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				Design[EdgeIndex] = DesignFor(Graph.Edges[EdgeIndex], Options.bUK);
				for (const int32_t Node : { Graph.Edges[EdgeIndex].StartNode, Graph.Edges[EdgeIndex].EndNode })
				{
					NodeRank[Node] = std::max(NodeRank[Node], Design[EdgeIndex].Rank);
					OnRing[Node] |= Graph.Edges[EdgeIndex].bRoundabout ? 1 : 0;
				}
			}

			ParallelFor(NumEdges, [&](int32_t EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const RoadDesign& Rules = Design[EdgeIndex];
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const std::vector<float>& D = Data[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				std::vector<double>& Limit = GradeLimit[EdgeIndex];
				Limit.resize(std::max(0, N - 1));

				std::vector<double> Along(1, 0.0);
				for (int32_t i = 1; i < N; ++i)
				{
					Along.push_back(Along.back() + Distance(P[i - 1], P[i]));
				}

				// the land is mountainous where the ground itself climbs faster than a flat-country road may, measured over
				// ~100 m so that noise in the height data doesn't count
				const bool bSideAtStart = Graph.Nodes[Edge.StartNode].Edges.size() >= 3 && (NodeRank[Edge.StartNode] > Rules.Rank || (OnRing[Edge.StartNode] && !Edge.bRoundabout));
				const bool bSideAtEnd = Graph.Nodes[Edge.EndNode].Edges.size() >= 3 && (NodeRank[Edge.EndNode] > Rules.Rank || (OnRing[Edge.EndNode] && !Edge.bRoundabout));
				int32_t Low = 0, High = 0;
				for (int32_t i = 0; i + 1 < N; ++i)
				{
					const double Middle = 0.5 * (Along[i] + Along[i + 1]);
					while (Low + 1 < N && Along[Low + 1] < Middle - 5000.0) { ++Low; }
					while (High + 1 < N && Along[High] < Middle + 5000.0) { ++High; }
					const double Run = Along[High] - Along[Low];
					const double LandGrade = Run > 1000.0 ? std::abs(D[High] - D[Low]) / Run : 0.0;
					double Grade = LandGrade > Rules.MaxGrade ? Rules.MaxGradeMountain : Rules.MaxGrade;

					if ((bSideAtStart && Along[i] < Rules.LandingLength) || (bSideAtEnd && Along.back() - Along[i + 1] < Rules.LandingLength))
					{
						Grade = std::min(Grade, static_cast<double>(Rules.LandingGrade));
					}
					if (Edge.Template == RoadTemplate::Roundabout && !Edge.bMeasured)
					{
						Grade = std::min(Grade, static_cast<double>(RingGrade));	// (a roundabout on its level plateau)
					}
					Limit[i] = Grade;
				}
			});
		}

		// --- the ground each road is pulled to: its data, except at a tunnel's mouth, where an open road's last MouthZone is
		// carried on from its own line beyond (the data there reads the hillside the portal is cut into) ---
		std::vector<std::vector<double>> GroundOf(NumEdges);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			const std::vector<Vec2>& P = Points[EdgeIndex];
			const std::vector<float>& D = Data[EdgeIndex];
			const int32_t N = Count(EdgeIndex);
			std::vector<double> Along(1, 0.0);
			for (int32_t i = 1; i < N; ++i)
			{
				Along.push_back(Along.back() + Distance(P[i - 1], P[i]));
			}
			std::vector<double>& Ground = GroundOf[EdgeIndex];
			Ground.assign(D.begin(), D.end());
			const bool bOpenRoad = !Edge.bBridge && !Edge.bTunnel;
			bool bMouthAt[2] = { false, false };
			for (const int32_t End : { 0, 1 })
			{
				for (const int32_t Other : Graph.Nodes[End == 0 ? Edge.StartNode : Edge.EndNode].Edges)
				{
					bMouthAt[End] |= Graph.Edges[Other].bTunnel;
				}
			}
			for (const int32_t End : { 0, 1 })
			{
				if (!bOpenRoad || !bMouthAt[End] || N < 3 || Along.back() < MouthZone + 200.0)
				{
					continue;
				}
				// (from the mouth: the data's line between MouthZone and MouthZone + MouthFit out, never into a mouth at the
				// other end: a short road between two tunnels reads only its middle)
				const bool bAtStart = End == 0;
				auto FromMouth = [&](int32_t i) { return bAtStart ? Along[i] : Along.back() - Along[i]; };
				auto DataAt = [&](double S)
				{
					for (int32_t i = 0; i + 1 < N; ++i)
					{
						const double S0 = FromMouth(i), S1 = FromMouth(i + 1);
						if ((S - S0) * (S - S1) <= 0.0 && S0 != S1)
						{
							return Lerp(static_cast<double>(D[i]), static_cast<double>(D[i + 1]), (S - S0) / (S1 - S0));
						}
					}
					return static_cast<double>(bAtStart ? D.back() : D[0]);
				};
				double Low = MouthZone, High = MouthZone + MouthFit;
				if (bMouthAt[1 - End])
				{
					High = std::min(High, Along.back() - MouthZone);
					Low = std::min(Low, 0.5 * Along.back());
					High = std::max(High, Low);
				}
				const double Near = DataAt(Low), Far = DataAt(High);
				const double Slope = High - Low >= 100.0 ? (Near - Far) / (High - Low) : 0.0;
				for (int32_t i = 0; i < N; ++i)
				{
					const double S = FromMouth(i);
					if (S < Low)
					{
						Ground[i] = std::min(Ground[i], Near + Slope * (Low - S));
					}
				}
			}
		}

		// --- where spans meet with no open road there (tunnels joining inside the hill, two decks end to end), the data at the
		// node is the hill over it or the valley under it, never the road: its height comes from the portals either side, in
		// proportion along the spans between (Tunnel Sainte-Devote's inner junction read the hilltop, 16 m over the road, and
		// lifted the tunnel, its mouth and Pont Sainte-Devote with it) ---
		auto IsSpan = [&Graph](int32_t EdgeIndex) { return Graph.Edges[EdgeIndex].bBridge || Graph.Edges[EdgeIndex].bTunnel; };
		std::vector<double> SpanEnd(NumNodes, 0.0);
		std::vector<uint8_t> Inside(NumNodes, 0);
		{
			std::vector<double> SpanLength(NumEdges, 0.0);
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				for (int32_t i = 1; i < Count(EdgeIndex); ++i)
				{
					SpanLength[EdgeIndex] += Distance(Points[EdgeIndex][i - 1], Points[EdgeIndex][i]);
				}
			}
			for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
			{
				double Open = 0.0, All = 0.0;
				int32_t NumOpen = 0, NumAll = 0;
				for (const int32_t EdgeIndex : Graph.Nodes[NodeIndex].Edges)
				{
					if (Data[EdgeIndex].empty())
					{
						continue;
					}
					const double End = Graph.Edges[EdgeIndex].StartNode == NodeIndex ? GroundOf[EdgeIndex][0] : GroundOf[EdgeIndex].back();
					All += End;
					++NumAll;
					if (!IsSpan(EdgeIndex))
					{
						Open += End;
						++NumOpen;
					}
				}
				Inside[NodeIndex] = NumAll > 0 && NumOpen == 0 ? 1 : 0;
				SpanEnd[NodeIndex] = NumOpen > 0 ? Open / NumOpen : NumAll > 0 ? All / NumAll : 0.0;
			}
			// (each inner node the average of its neighbours along the spans, nearer ones counting more: on a chain of spans
			// between two portals, a straight line from one to the other)
			for (int32_t Pass = 0; Pass < 200; ++Pass)
			{
				for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
				{
					if (!Inside[NodeIndex])
					{
						continue;
					}
					double Sum = 0.0, Weight = 0.0;
					for (const int32_t EdgeIndex : Graph.Nodes[NodeIndex].Edges)
					{
						const RoadEdge& Edge = Graph.Edges[EdgeIndex];
						const int32_t Other = Edge.StartNode == NodeIndex ? Edge.EndNode : Edge.StartNode;
						if (Other != NodeIndex)
						{
							const double W = 1.0 / std::max(SpanLength[EdgeIndex], 100.0);
							Sum += W * SpanEnd[Other];
							Weight += W;
						}
					}
					SpanEnd[NodeIndex] = Weight > 0.0 ? Sum / Weight : SpanEnd[NodeIndex];
				}
			}
		}

		// --- the pull towards the measured ground (before any tightening) ---
		std::vector<double> BaseWeight(NumUnknowns, 0.0), BaseRhs(NumUnknowns, 0.0), Target, Guess(NumUnknowns, 0.0);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			const std::vector<Vec2>& P = Points[EdgeIndex];
			const std::vector<float>& D = Data[EdgeIndex];
			const int32_t N = Count(EdgeIndex);

			// bridges float over the valley: instead of the ground, a faint pull towards a straight line between their ends
			// (keeps long spans quick to solve without bending them). Their ends are the road leading on, which holds them.
			std::vector<double> Along(1, 0.0);
			for (int32_t i = 1; i < N; ++i)
			{
				Along.push_back(Along.back() + Distance(P[i - 1], P[i]));
			}
			const std::vector<double>& Ground = GroundOf[EdgeIndex];
			for (int32_t i = 0; i < N; ++i)
			{
				const double Before = i > 0 ? Distance(P[i - 1], P[i]) : 0.0;
				const double After = i + 1 < N ? Distance(P[i], P[i + 1]) : 0.0;
				const int32_t U = Unknown(EdgeIndex, i);

				const bool bEnd = i == 0 || i == N - 1;
				// (a bridge or a tunnel: straight between its ends, whatever the valley below or the mountain above)
				const bool bSpan = Edge.bBridge || Edge.bTunnel;
				const double From = SpanEnd[Edge.StartNode], To = SpanEnd[Edge.EndNode];
				const double Height = bSpan ? Lerp(From, To, Along[i] / std::max(Along.back(), 1.0)) : Ground[i];
				const double W = bSpan ? (bEnd ? 0.0 : 0.02 * 0.5 * (Before + After)) : 0.5 * (Before + After) * (bEnd ? ClassWeight(Edge.Highway) : 1.0);
				BaseWeight[U] += W;
				BaseRhs[U] += W * Height;
				Guess[U] = bEnd ? Guess[U] : Height;
			}
		}

		// nodes start at the average of their roads' ends; a node only spans touch starts from the portals either side (above)
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			if (BaseWeight[NodeIndex] > 0.0)
			{
				Guess[NodeIndex] = BaseRhs[NodeIndex] / BaseWeight[NodeIndex];
				continue;
			}
			if (Inside[NodeIndex])
			{
				Guess[NodeIndex] = SpanEnd[NodeIndex];
				continue;
			}
			double Sum = 0.0;
			int32_t Number = 0;
			for (const int32_t EdgeIndex : Graph.Nodes[NodeIndex].Edges)
			{
				Sum += !Data[EdgeIndex].empty() ? (Graph.Edges[EdgeIndex].StartNode == NodeIndex ? Data[EdgeIndex][0] : Data[EdgeIndex].back()) : 0.0;
				++Number;
			}
			Guess[NodeIndex] = Number > 0 ? Sum / Number : 0.0;
		}
		// where the road is meant to be: the measured ground (anything with no ground pull keeps its starting guess)
		Target.resize(NumUnknowns);
		for (int32_t U = 0; U < NumUnknowns; ++U)
		{
			Target[U] = BaseWeight[U] > 0.0 ? BaseRhs[U] / BaseWeight[U] : Guess[U];
		}

		// (the road lab's watched junction: its height, and its roads' 10 m out, after each step)
		int32_t WatchNode = -1;
		for (int32_t NodeIndex = 0; Options.bWatch && NodeIndex < NumNodes; ++NodeIndex)
		{
			if (WatchNode < 0 || Distance(Graph.Nodes[NodeIndex].Position, Options.Watch) < Distance(Graph.Nodes[WatchNode].Position, Options.Watch))
			{
				WatchNode = NodeIndex;
			}
		}
		auto Watched = [&](const char* After, const std::vector<double>& Heights)
		{
			if (WatchNode < 0)
			{
				return;
			}
			std::string Roads;
			for (const int32_t EdgeIndex : Graph.Nodes[WatchNode].Edges)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				const bool bStart = Edge.StartNode == WatchNode;
				int32_t k = 1;
				while (k + 1 < N && Distance(Points[EdgeIndex][bStart ? 0 : N - 1], Points[EdgeIndex][bStart ? k : N - 1 - k]) < 1000.0)
				{
					++k;
				}
				const int32_t U = Unknown(EdgeIndex, bStart ? std::min(k, N - 1) : std::max(N - 1 - k, 0));
				Roads += Format("; %s %s%s: %.2f (ground %.2f)", Edge.Name.empty() ? "unnamed" : Edge.Name.c_str(), Edge.Highway.c_str(),
					(bStart ? Edge.bGivesWayAtStart : Edge.bGivesWayAtEnd) ? " (gives way)" : "", Heights[U] / 100.0, Target[U] / 100.0);
			}
			Log(Format("[Watch] after %s: junction %d %.2f m (ground %.2f)%s", After, WatchNode, Heights[WatchNode] / 100.0, Target[WatchNode] / 100.0, Roads.c_str()));
		};

		// --- roads whose surfaces overlap (a slip road merging, a wide junction, a car park) must be at the same height
		// where they overlap, or the car meets a ledge where one surface rises above the other. These never change. ---
		const std::vector<OverlapTie> Ties = FindOverlapTies(Graph, Points, Data, Unknowns, GroundOf);
		Log(Format("[Heights] %d places where roads overlap tied to one height", static_cast<int32_t>(Ties.size())));
		// (the road lab's watched junction: every tie on a road that meets it, within 40 m of it)
		for (const OverlapTie& Tie : Ties)
		{
			if (WatchNode < 0)
			{
				break;
			}
			for (const bool bPoint : { true, false })
			{
				const int32_t E = bPoint ? Tie.PointEdge : Tie.OtherEdge;
				const RoadEdge& Edge = Graph.Edges[E];
				if (Edge.StartNode != WatchNode && Edge.EndNode != WatchNode)
				{
					continue;
				}
				const RoadEdge& Mine = Graph.Edges[Tie.PointEdge];
				const RoadEdge& Theirs = Graph.Edges[Tie.OtherEdge];
				auto Kind = [](const RoadEdge& R) { return R.bTunnel ? "tunnel" : R.bBridge ? "bridge" : "open"; };
				Log(Format("[Watch] tie: a point of road %d (%s %s, layer %d, %s, ground %.2f) to road %d (%s %s, layer %d, %s, ground %.2f to %.2f)", Tie.PointEdge,
					Mine.Name.empty() ? "unnamed" : Mine.Name.c_str(), Mine.Highway.c_str(), Mine.Layer, Kind(Mine), Target[Tie.Point] / 100.0, Tie.OtherEdge,
					Theirs.Name.empty() ? "unnamed" : Theirs.Name.c_str(), Theirs.Highway.c_str(), Theirs.Layer, Kind(Theirs), Target[Tie.A] / 100.0, Target[Tie.B] / 100.0));
				break;
			}
		}
		std::vector<Entry> FixedEntries;
		for (const OverlapTie& Tie : Ties)
		{
			// strong: overlapping surfaces really are one surface
			const int32_t Index[3] = { Tie.Point, Tie.A, Tie.B };
			const double Coefficient[3] = { 1.0, -(1.0 - Tie.T), -Tie.T };
			for (int32_t Row = 0; Row < 3; ++Row)
			{
				for (int32_t Column = 0; Column < 3; ++Column)
				{
					FixedEntries.emplace_back(Index[Row], Index[Column], Tie.Weight * Coefficient[Row] * Coefficient[Column]);
				}
			}
		}

		// --- bending straight through nodes: where two roads carry on (more or less) in a line, the slope carries on too.
		// Between roads of different size only the smaller one's bending counts, so the main road keeps its own shape. ---
		struct NodeBend { int32_t A, B, C; double LengthAB, LengthBC, Weight; };
		std::vector<NodeBend> NodeBends;
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			const RoadNode& Node = Graph.Nodes[NodeIndex];
			struct Arm { int32_t Neighbour; double Length; Vec2 Direction; double Bend; };
			std::vector<Arm> Arms;
			for (const int32_t EdgeIndex : Node.Edges)
			{
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				if (N < 2)
				{
					continue;
				}
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				for (const bool bAtStart : { true, false })
				{
					if ((bAtStart ? Edge.StartNode : Edge.EndNode) != NodeIndex)
					{
						continue;
					}
					const int32_t Next = bAtStart ? 1 : N - 2;
					const Vec2 From = bAtStart ? P[0] : P.back();
					Arms.push_back({ Unknown(EdgeIndex, Next), Distance(From, P[Next]), (P[Next] - From).Normal(), std::pow(BendLength(Edge.Highway), 4.0) * (Edge.bTunnel ? TunnelBend : 1.0) });
				}
			}
			for (size_t i = 0; i < Arms.size(); ++i)
			{
				for (size_t j = i + 1; j < Arms.size(); ++j)
				{
					// 1 when the arms point in opposite directions (a straight line), fading to 0 for a right angle or less
					const double Straightness = std::clamp(-Dot(Arms[i].Direction, Arms[j].Direction), 0.0, 1.0);
					const double Weight = std::min(Arms[i].Bend, Arms[j].Bend) * Straightness * Straightness;
					if (Weight > 0.0)
					{
						NodeBends.push_back({ Arms[i].Neighbour, NodeIndex, Arms[j].Neighbour, Arms[i].Length, Arms[j].Length, Weight });
					}
				}
			}
		}

		// --- the streets: every road's pieces chained through the junctions where it carries straight on (the pair of arms with
		// the strongest bending through the node, one pair a node). The solve below settles each street exactly as one line, its
		// junctions on it included; what is left to settle by rounds is only how streets meet. Each point is on one street: a
		// junction on the street that carries on through it, or failing that on the first of its roads to reach it ---
		std::vector<std::vector<int32_t>> Streets;
		std::vector<int32_t> CarriesOn(static_cast<size_t>(NumEdges) * 2, -1);	// (a road's end -> the road's end it carries on into; end: road * 2, + 1 for its far end)
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			struct Arm { int32_t End; Vec2 Direction; double Bend; };
			std::vector<Arm> Arms;
			for (const int32_t EdgeIndex : Graph.Nodes[NodeIndex].Edges)
			{
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				if (N < 2 || Edge.StartNode == Edge.EndNode)
				{
					continue;
				}
				for (const bool bAtStart : { true, false })
				{
					if ((bAtStart ? Edge.StartNode : Edge.EndNode) == NodeIndex)
					{
						const Vec2 From = bAtStart ? P[0] : P.back();
						Arms.push_back({ EdgeIndex * 2 + (bAtStart ? 0 : 1), (P[bAtStart ? 1 : N - 2] - From).Normal(), std::pow(BendLength(Edge.Highway), 4.0) * (Edge.bTunnel ? TunnelBend : 1.0) });
					}
				}
			}
			int32_t BestA = -1, BestB = -1;
			double Best = 0.0;
			for (size_t i = 0; i < Arms.size(); ++i)
			{
				for (size_t j = i + 1; j < Arms.size(); ++j)
				{
					const double Straightness = std::clamp(-Dot(Arms[i].Direction, Arms[j].Direction), 0.0, 1.0);
					const double Weight = std::min(Arms[i].Bend, Arms[j].Bend) * Straightness * Straightness;
					if (Weight > Best && Arms[i].End / 2 != Arms[j].End / 2)
					{
						Best = Weight;
						BestA = Arms[i].End;
						BestB = Arms[j].End;
					}
				}
			}
			if (BestA >= 0)
			{
				CarriesOn[BestA] = BestB;
				CarriesOn[BestB] = BestA;
			}
		}
		std::vector<uint8_t> NodeTaken(NumNodes, 0), EdgeTaken(NumEdges, 0);
		auto Walk = [&](int32_t FromEnd)
		{
			std::vector<int32_t> Street;
			for (int32_t End = FromEnd; End >= 0 && !EdgeTaken[End / 2];)
			{
				const int32_t EdgeIndex = End / 2;
				const bool bFromStart = End % 2 == 0;
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				const int32_t Enter = bFromStart ? Edge.StartNode : Edge.EndNode, Leave = bFromStart ? Edge.EndNode : Edge.StartNode;
				if (!NodeTaken[Enter])
				{
					NodeTaken[Enter] = 1;
					Street.push_back(Enter);
				}
				EdgeTaken[EdgeIndex] = 1;
				for (int32_t k = 1; k + 1 < N; ++k)
				{
					Street.push_back(Unknown(EdgeIndex, bFromStart ? k : N - 1 - k));
				}
				if (NodeTaken[Leave])
				{
					break;	// (another street's junction: this one ends before it)
				}
				NodeTaken[Leave] = 1;
				Street.push_back(Leave);
				End = CarriesOn[EdgeIndex * 2 + (bFromStart ? 1 : 0)];
			}
			if (!Street.empty())
			{
				Streets.push_back(std::move(Street));
			}
		};
		// (from every loose end first, then whatever is left: closed loops, and roads cut off at another street's junction)
		for (int32_t End = 0; End < NumEdges * 2; ++End)
		{
			if (Count(End / 2) >= 2 && !EdgeTaken[End / 2] && CarriesOn[End] < 0)
			{
				Walk(End);
			}
		}
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (Count(EdgeIndex) >= 2 && !EdgeTaken[EdgeIndex])
			{
				Walk(EdgeIndex * 2);
			}
		}
		// (what no street reached: a road whose junction another took at both ends still has its inner points; a node alone)
		std::vector<uint8_t> OnStreet(NumUnknowns, 0);
		for (const std::vector<int32_t>& Street : Streets)
		{
			for (const int32_t U : Street)
			{
				OnStreet[U] = 1;
			}
		}
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			std::vector<int32_t> Street;
			for (int32_t k = 1; k + 1 < Count(EdgeIndex); ++k)
			{
				if (!OnStreet[Unknown(EdgeIndex, k)])
				{
					OnStreet[Unknown(EdgeIndex, k)] = 1;
					Street.push_back(Unknown(EdgeIndex, k));
				}
			}
			if (!Street.empty())
			{
				Streets.push_back(std::move(Street));
			}
		}
		for (int32_t U = 0; U < NumUnknowns; ++U)
		{
			if (!OnStreet[U])
			{
				Streets.push_back({ U });
			}
		}
		const int32_t NumStreets = static_cast<int32_t>(Streets.size());

		// --- what the rounds tighten: bending (where a crest or dip is sharper than the rules allow) and grade (where a
		// road is steeper than allowed) ---
		std::vector<double> X = Guess;
		std::vector<std::vector<double>> BendBoost(NumEdges), GradeWeight(NumEdges);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			BendBoost[EdgeIndex].assign(Count(EdgeIndex), 1.0);
			GradeWeight[EdgeIndex].assign(std::max(0, Count(EdgeIndex) - 1), 0.0);
		}

		std::vector<Entry> Entries;
		std::vector<double> Rhs;
		Sparse Matrix;
		std::vector<double> D, L1, L2, R, Z, Dir, ADir;
		int32_t TotalIterations = 0;
		double Residual = 0.0;
		int32_t Round = 0;
		int32_t NumOverGrade = 0, NumSharpCurve = 0, NumHeldToGround = 0;

		// One smooth solve: heights near Goal (pulled with the ground pull's weights times PullScale), bending as little as
		// each road's class allows, overlapping roads at one height, plus whatever the rule rounds have tightened
		auto SolveSystem = [&](const std::vector<double>& Goal, double PullScale)
		{
			// --- assemble ---
			Entries = FixedEntries;
			Rhs.assign(NumUnknowns, 0.0);

			auto AddBend = [&](int32_t A, int32_t B, int32_t C, double LengthAB, double LengthBC, double Weight)
			{
				if (A == B || B == C || A == C || LengthAB < 1.0 || LengthBC < 1.0 || Weight <= 0.0)
				{
					return;
				}
				double Coefficient[3];
				BendCoefficients(LengthAB, LengthBC, Coefficient);
				const int32_t Index[3] = { A, B, C };
				const double W = Weight * 0.5 * (LengthAB + LengthBC);	// integrated over the length it covers
				for (int32_t i = 0; i < 3; ++i)
				{
					for (int32_t j = 0; j < 3; ++j)
					{
						Entries.emplace_back(Index[i], Index[j], W * Coefficient[i] * Coefficient[j]);
					}
				}
			};

			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				// (a tunnel barely bends: it is re-laid evenly between its portals after, and stiff in here, with almost no ground
				// to pull it, it levered the junctions at its portals up: Rond-Point Canton sat 3 m over its measured ground)
				const double Bend = std::pow(BendLength(Edge.Highway), 4.0) * (Edge.bTunnel ? TunnelBend : 1.0);
				for (int32_t i = 1; i + 1 < N; ++i)
				{
					AddBend(Unknown(EdgeIndex, i - 1), Unknown(EdgeIndex, i), Unknown(EdgeIndex, i + 1),
						Distance(P[i - 1], P[i]), Distance(P[i], P[i + 1]), Bend * BendBoost[EdgeIndex][i]);
				}

				// grade: (h[b] - h[a]) pulled to the steepest allowed slope, in the direction it was going
				for (int32_t i = 0; i + 1 < N; ++i)
				{
					const double W = GradeWeight[EdgeIndex][i];
					if (W <= 0.0)
					{
						continue;
					}
					const int32_t A = Unknown(EdgeIndex, i), B = Unknown(EdgeIndex, i + 1);
					const double Length = Distance(P[i], P[i + 1]);
					const double Rise = Sign(X[B] - X[A]) * GradeLimit[EdgeIndex][i] * Length;
					Entries.emplace_back(A, A, W);
					Entries.emplace_back(B, B, W);
					Entries.emplace_back(A, B, -W);
					Entries.emplace_back(B, A, -W);
					Rhs[A] -= W * Rise;
					Rhs[B] += W * Rise;
				}
			}
			for (const NodeBend& Bend : NodeBends)
			{
				AddBend(Bend.A, Bend.B, Bend.C, Bend.LengthAB, Bend.LengthBC, Bend.Weight);
			}
			for (int32_t U = 0; U < NumUnknowns; ++U)
			{
				// anything with no ground pull at all (a bridge on its own) gets a faint one so the system stays solvable
				const double W = (BaseWeight[U] > 0.0 ? BaseWeight[U] : 1.0e-3) * PullScale;
				Rhs[U] += W * Goal[U];
				Entries.emplace_back(U, U, W);
			}

			Matrix.Build(NumUnknowns, Entries);

			// --- conjugate gradients. The preconditioner solves each street's own points exactly, its junctions included (their
			// bending terms link each point only to its two neighbours either side along the street: a banded system, factorised
			// once), so the iterations only have to settle how streets meet and where they overlap. Piece by piece between
			// junctions (as it was), a main road through thirty junctions had to be settled across every one of them by the
			// iterations: 400 were not enough (Cape Town stopped at 16 times its own target, after 38 s) ---
			D.assign(NumUnknowns, 0.0);
			L1.assign(NumUnknowns, 0.0);
			L2.assign(NumUnknowns, 0.0);
			std::atomic<int32_t> PointByPoint{ 0 };
			ParallelFor(NumStreets, [&](int32_t StreetIndex)
			{
				const std::vector<int32_t>& S = Streets[StreetIndex];
				bool bBroken = false;
				for (int32_t k = 0; k < static_cast<int32_t>(S.size()); ++k)
				{
					const int32_t I = S[k];
					if (k >= 2)
					{
						L2[I] = Matrix.At(I, S[k - 2]) / D[S[k - 2]];
					}
					if (k >= 1)
					{
						L1[I] = (Matrix.At(I, S[k - 1]) - (k >= 2 ? L2[I] * L1[S[k - 1]] * D[S[k - 2]] : 0.0)) / D[S[k - 1]];
					}
					D[I] = Matrix.At(I, I) - (k >= 1 ? L1[I] * L1[I] * D[S[k - 1]] : 0.0) - (k >= 2 ? L2[I] * L2[I] * D[S[k - 2]] : 0.0);
					// (a street whose points are tied to more than their two neighbours either side is not the banded system this
					// takes it for: its pivot can come out next to nothing or below, and held up at 1e-9 the numbers after it ran
					// away to not-a-number, which the sums then spread to every height in the area: Cape Town, flying east. Such a
					// street is settled point by point instead, as every street was before; the iterations do the rest)
					if (!(D[I] > 1.0e-6 * Matrix.At(I, I)) || !std::isfinite(D[I]))
					{
						bBroken = true;
						break;
					}
				}
				if (bBroken)
				{
					for (const int32_t I : S)
					{
						L1[I] = 0.0;
						L2[I] = 0.0;
						D[I] = std::max(Matrix.At(I, I), 1.0e-9);
					}
					++PointByPoint;
				}
			});
			if (PointByPoint > 0)
			{
				Log(Format("[Heights]   %d of %d streets settled point by point (not one line: tied to more than their neighbours along it)", PointByPoint.load(), NumStreets));
			}

			auto Precondition = [&](const std::vector<double>& In, std::vector<double>& Result)
			{
				ParallelFor(NumStreets, [&](int32_t StreetIndex)
				{
					const std::vector<int32_t>& S = Streets[StreetIndex];
					const int32_t Size = static_cast<int32_t>(S.size());
					for (int32_t k = 0; k < Size; ++k)
					{
						const int32_t I = S[k];
						Result[I] = In[I] - (k >= 1 ? L1[I] * Result[S[k - 1]] : 0.0) - (k >= 2 ? L2[I] * Result[S[k - 2]] : 0.0);
					}
					for (int32_t k = 0; k < Size; ++k)
					{
						Result[S[k]] /= D[S[k]];
					}
					for (int32_t k = Size - 1; k >= 0; --k)
					{
						const int32_t I = S[k];
						Result[I] -= (k + 1 < Size ? L1[S[k + 1]] * Result[S[k + 1]] : 0.0) + (k + 2 < Size ? L2[S[k + 2]] * Result[S[k + 2]] : 0.0);
					}
				});
			};

			// warm start from the last round's answer
			R.assign(NumUnknowns, 0.0);
			Z.assign(NumUnknowns, 0.0);
			ADir.assign(NumUnknowns, 0.0);
			Matrix.Multiply(ParallelFor, X, ADir);
			for (int32_t i = 0; i < NumUnknowns; ++i)
			{
				R[i] = Rhs[i] - ADir[i];
			}
			Precondition(R, Z);
			Dir = Z;
			double RZ = DotProduct(R, Z);
			const double RhsNorm = std::max(std::sqrt(DotProduct(Rhs, Rhs)), 1.0);
			Residual = std::sqrt(DotProduct(R, R)) / RhsNorm;
			// (the iterations' sweeps over every point in parallel too: in 64 fixed blocks, their sums added in order, so the
			// answer is the same on any machine, whatever its threads)
			constexpr int32_t NumBlocks = 64;
			double Part[NumBlocks], PartB[NumBlocks];
			auto Sweep = [&](auto&& Fn)
			{
				ParallelFor(NumBlocks, [&](int32_t Block)
				{
					Fn(int32_t(int64_t(NumUnknowns) * Block / NumBlocks), int32_t(int64_t(NumUnknowns) * (Block + 1) / NumBlocks), Block);
				});
			};
			auto Total = [](const double (&Parts)[NumBlocks])
			{
				double Sum = 0.0;
				for (const double P : Parts)
				{
					Sum += P;
				}
				return Sum;
			};
			int32_t SolveIterations = 0;
			// (to its aim, not to a count: it stopped at 400 iterations, 16 times short of its aim in Cape Town. Street by street it
			// gets there in about 2500, 5 s)
			const int32_t MostIterations = 4000;
			constexpr double Aim = 1.0e-3;
			for (int32_t Iteration = 0; Iteration < MostIterations && Residual > Aim; ++Iteration, ++TotalIterations)
			{
				Matrix.Multiply(ParallelFor, Dir, ADir);
				Sweep([&](int32_t Lo, int32_t Hi, int32_t Block)
				{
					double Sum = 0.0;
					for (int32_t i = Lo; i < Hi; ++i)
					{
						Sum += Dir[i] * ADir[i];
					}
					Part[Block] = Sum;
				});
				const double Alpha = RZ / std::max(Total(Part), 1.0e-300);
				Sweep([&](int32_t Lo, int32_t Hi, int32_t)
				{
					for (int32_t i = Lo; i < Hi; ++i)
					{
						X[i] += Alpha * Dir[i];
						R[i] -= Alpha * ADir[i];
					}
				});
				Precondition(R, Z);
				Sweep([&](int32_t Lo, int32_t Hi, int32_t Block)
				{
					double SumRZ = 0.0, SumRR = 0.0;
					for (int32_t i = Lo; i < Hi; ++i)
					{
						SumRZ += R[i] * Z[i];
						SumRR += R[i] * R[i];
					}
					Part[Block] = SumRZ;
					PartB[Block] = SumRR;
				});
				const double NewRZ = Total(Part);
				const double Beta = NewRZ / std::max(RZ, 1.0e-300);
				RZ = NewRZ;
				Sweep([&](int32_t Lo, int32_t Hi, int32_t)
				{
					for (int32_t i = Lo; i < Hi; ++i)
					{
						Dir[i] = Z[i] + Beta * Dir[i];
					}
				});
				Residual = std::sqrt(Total(PartB)) / RhsNorm;
				++SolveIterations;
			}
			Log(Format("[Heights]   a solve: %d iterations, residual %.1e (aim %.0e), %d streets", SolveIterations, Residual, Aim, NumStreets));
		};

		for (const int32_t NumRounds = std::max(1, Options.RuleRounds); Round < NumRounds; ++Round)
		{
			SolveSystem(Target, 1.0);

			// --- check the rules and tighten where they're broken. A road may leave the ground only so far (its
			// embankments and cuttings): beyond that the real road really is that steep, so the rules ease off there
			// (never pinning single points, which would make steps) ---
			std::vector<uint8_t> TooFar(NumUnknowns, 0);
			int32_t NewGround = 0;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (Graph.Edges[EdgeIndex].bBridge || Graph.Edges[EdgeIndex].bTunnel)
				{
					continue;
				}
				const int32_t N = Count(EdgeIndex);
				for (int32_t i = 0; i < N; ++i)
				{
					const int32_t U = Unknown(EdgeIndex, i);
					if (BaseWeight[U] <= 0.0 || std::abs(X[U] - Target[U]) <= Design[EdgeIndex].MaxLift)
					{
						continue;
					}
					TooFar[U] = 1;
					for (int32_t j = std::max(0, i - 2); j <= std::min(N - 1, i + 2); ++j)
					{
						if (BendBoost[EdgeIndex][j] > 1.0)
						{
							BendBoost[EdgeIndex][j] = std::max(1.0, BendBoost[EdgeIndex][j] / BoostStep);
							++NewGround;
						}
						if (j < static_cast<int32_t>(GradeWeight[EdgeIndex].size()) && GradeWeight[EdgeIndex][j] > 0.0)
						{
							GradeWeight[EdgeIndex][j] /= BoostStep;
							++NewGround;
						}
					}
				}
			}

			NumOverGrade = 0;
			NumSharpCurve = 0;
			int32_t NewTightened = 0;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (Graph.Edges[EdgeIndex].bBridge || Graph.Edges[EdgeIndex].bTunnel)
				{
					continue;
				}
				const RoadDesign& Rules = Design[EdgeIndex];
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				for (int32_t i = 0; i + 1 < N; ++i)
				{
					const int32_t A = Unknown(EdgeIndex, i), B = Unknown(EdgeIndex, i + 1);
					const double Length = Distance(P[i], P[i + 1]);
					if (Length < 100.0 || std::abs(X[B] - X[A]) / Length <= GradeLimit[EdgeIndex][i] * GradeTolerance)
					{
						continue;
					}
					++NumOverGrade;
					if (!TooFar[A] && !TooFar[B])
					{
						double& W = GradeWeight[EdgeIndex][i];
						W = W <= 0.0 ? GradeStartWeight * Length : std::min(W * BoostStep, MaxBoost * Length);
						++NewTightened;
					}
				}

				// K (m per 1% of grade change) -> the largest change of slope per cm
				const double CrestLimit = 1.0e-4 / Rules.CrestK;
				const double SagLimit = 1.0e-4 / Rules.SagK;
				for (int32_t i = 1; i + 1 < N; ++i)
				{
					const double LengthAB = Distance(P[i - 1], P[i]);
					const double LengthBC = Distance(P[i], P[i + 1]);
					if (LengthAB < 100.0 || LengthBC < 100.0)
					{
						continue;
					}
					double Coefficient[3];
					BendCoefficients(LengthAB, LengthBC, Coefficient);
					const int32_t A = Unknown(EdgeIndex, i - 1), B = Unknown(EdgeIndex, i), C = Unknown(EdgeIndex, i + 1);
					const double Curvature = Coefficient[0] * X[A] + Coefficient[1] * X[B] + Coefficient[2] * X[C];
					const double Limit = Curvature < 0.0 ? CrestLimit : SagLimit;
					if (std::abs(Curvature) <= Limit * CurveTolerance)
					{
						continue;
					}
					++NumSharpCurve;
					if (!TooFar[A] && !TooFar[B] && !TooFar[C])
					{
						// spread over the neighbours too, so the crest is rounded over a length rather than one point
						for (int32_t j = i - 1; j <= i + 1; ++j)
						{
							BendBoost[EdgeIndex][j] = std::min(BendBoost[EdgeIndex][j] * (j == i ? BoostStep : 2.0), MaxBoost);
						}
						++NewTightened;
					}
				}
			}
			NumHeldToGround = static_cast<int32_t>(std::count_if(TooFar.begin(), TooFar.end(), [](uint8_t Value) { return Value != 0; }));

			Log(Format("[Heights] round %d: %d segments too steep, %d crests/dips too sharp, %d points held to the ground (%d tightened)",
				Round + 1, NumOverGrade, NumSharpCurve, NumHeldToGround, NewTightened));
			if (NewTightened == 0 && NewGround == 0)
			{
				++Round;
				break;
			}
		}

		// (how many road pieces 5 m or longer climb over 25% after each step: a step a car is thrown off, to see which step made it)
		auto CountSteep = [&](const char* After)
		{
			int32_t Steep = 0, InTunnels = 0;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				for (int32_t i = 0; i + 1 < Count(EdgeIndex); ++i)
				{
					const double Length = Distance(Points[EdgeIndex][i], Points[EdgeIndex][i + 1]);
					if (Length >= 500.0 && std::abs(X[Unknown(EdgeIndex, i + 1)] - X[Unknown(EdgeIndex, i)]) > 0.25 * Length)
					{
						++Steep;
						InTunnels += Graph.Edges[EdgeIndex].bTunnel ? 1 : 0;
					}
				}
			}
			Log(Format("[Heights] over 25%% after %s: %d pieces (%d in tunnels)", After, Steep, InTunnels));
		};
		// (how many places where roads overlap are not at one height after each step: the tie is in the solve, and each step
		// after it moves one road without the other)
		auto TieGaps = [&](const char* After, const std::vector<double>& Heights)
		{
			int32_t Over15 = 0, Over50 = 0;
			double Worst = 0.0;
			for (const OverlapTie& Tie : Ties)
			{
				const double Gap = std::abs(Heights[Tie.Point] - ((1.0 - Tie.T) * Heights[Tie.A] + Tie.T * Heights[Tie.B]));
				Over15 += Gap > 15.0 ? 1 : 0;
				Over50 += Gap > 50.0 ? 1 : 0;
				Worst = std::max(Worst, Gap);
			}
			Log(Format("[Heights] overlaps apart after %s: %d of %d over 15 cm, %d over 50 cm (worst %.2f m)", After, Over15, static_cast<int32_t>(Ties.size()), Over50, Worst / 100.0));
		};
		TieGaps("the smooth solve", X);
		CountSteep("the smooth solve");
		Watched("the smooth solve", X);

		// --- hard grade limits: the solve above only smooths, so steep stretches of the height data (or forest misread as
		// ground) still come through. The road is clipped to its legal grade; the ground is reshaped to meet it later.
		// But a road may only leave the ground by so much (its earthworks budget): where obeying the rule would need more
		// cut or fill than that, the real road is that steep (an old mountain pass), so there it may follow the ground's own
		// long-run slope. Then the network is smoothed again so the clipped corners become vertical curves, and clipped
		// once more so the smoothing can't push anything back over.
		// In the "land" style the road follows the land, the way the real roads do: the limit is never below the land's own
		// slope over ~200 m, so the real climbs stay and only short bumps from the height data get cut; and it may leave
		// the ground by little. In the "rules" style it's held to the legal grades. ---
		const bool bFollowLand = Options.bFollowLand;
		Log(Format("[Heights] road style: %s", bFollowLand ? "land" : "rules"));
		std::vector<std::vector<double>> Limit = GradeLimit;
		if (Options.bGradeLimit)
		{
			const double LimitStart = Seconds();
			const std::vector<double> Smooth = X;
			const double LandWindow = bFollowLand ? LandTrendHalfLength : 5000.0;

			// the ground's own slope around each segment (from the smooth solve, so noise doesn't count)
			std::vector<std::vector<double>> LandGrade(NumEdges);
			ParallelFor(NumEdges, [&](int32_t EdgeIndex)
			{
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				std::vector<double> Along(1, 0.0);
				for (int32_t i = 1; i < N; ++i)
				{
					Along.push_back(Along.back() + Distance(P[i - 1], P[i]));
				}
				LandGrade[EdgeIndex].assign(std::max(0, N - 1), 0.0);
				int32_t Low = 0, High = 0;
				for (int32_t i = 0; i + 1 < N; ++i)
				{
					const double Middle = 0.5 * (Along[i] + Along[i + 1]);
					while (Low + 1 < N && Along[Low + 1] < Middle - LandWindow) { ++Low; }
					while (High + 1 < N && Along[High] < Middle + LandWindow) { ++High; }
					const double Run = Along[High] - Along[Low];
					LandGrade[EdgeIndex][i] = Run > 100.0 ? std::abs(Smooth[Unknown(EdgeIndex, High)] - Smooth[Unknown(EdgeIndex, Low)]) / Run : 0.0;
				}
			});

			if (bFollowLand)
			{
				// never flatter than the land's own trend: only bumps steeper than it are cut; but a roundabout built to its template
				// stays on its level plateau (unless that takes more earthworks than the budget: then it is relaxed below, as any road)
				for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
				{
					const bool bRing = Graph.Edges[EdgeIndex].Template == RoadTemplate::Roundabout && !Graph.Edges[EdgeIndex].bMeasured;
					for (size_t i = 0; i < Limit[EdgeIndex].size(); ++i)
					{
						Limit[EdgeIndex][i] = bRing ? GradeLimit[EdgeIndex][i] : std::max(static_cast<double>(Design[EdgeIndex].MaxGradeMountain), LandGrade[EdgeIndex][i] * LandTrendMargin + 0.01);
					}
				}
			}
			std::vector<std::vector<GradeLink>> Links;
			auto BuildLinks = [&]()
			{
				Links.assign(NumUnknowns, {});
				for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
				{
					// (not through a tunnel: it is re-laid after, evenly between its portals, and its heights inside the hill
					// pushed the junctions at its portals up, half of a roundabout 2.5 m over the ground at Rond-Point Canton)
					if (Graph.Edges[EdgeIndex].bTunnel)
					{
						continue;
					}
					// (a side road that gives way at a T-junction built to its template takes the junction's height: its own grade
					// shapes it out from the junction, never the junction, so the road through keeps its profile. A driveway whose ground
					// fell 4 m in its first 5 m pulled a Monaco street 1.5 m under the real one)
					const RoadEdge& Edge = Graph.Edges[EdgeIndex];
					const std::vector<Vec2>& P = Points[EdgeIndex];
					for (int32_t i = 0; i + 1 < Count(EdgeIndex); ++i)
					{
						const int32_t A = Unknown(EdgeIndex, i), B = Unknown(EdgeIndex, i + 1);
						const double MaxRise = Limit[EdgeIndex][i] * Distance(P[i], P[i + 1]);
						if (!(Edge.bGivesWayAtEnd && i + 2 == Count(EdgeIndex)))
						{
							Links[A].push_back({ B, MaxRise });
						}
						if (!(Edge.bGivesWayAtStart && i == 0))
						{
							Links[B].push_back({ A, MaxRise });
						}
					}
				}
			};

			// the slope a road may take where it has to follow the ground: in the land style the ground's own slope right
			// there (from the smooth solve), in the rules style its slope over ~100 m
			auto OwnGrade = [&](int32_t EdgeIndex, int32_t Segment)
			{
				if (!bFollowLand)
				{
					return LandGrade[EdgeIndex][Segment];
				}
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const double Length = std::max(Distance(P[Segment], P[Segment + 1]), 1.0);
				return std::abs(Smooth[Unknown(EdgeIndex, Segment + 1)] - Smooth[Unknown(EdgeIndex, Segment)]) / Length;
			};

			// find the limits: clip, and wherever a road ends up further from the ground than its budget, let the stretch
			// around it (60 m either way) be as steep as the ground there, then try again
			int32_t Relaxed = 0, Passes = 0;
			std::vector<double> Clipped;
			for (; Passes < 6; ++Passes)
			{
				BuildLinks();
				Clipped = Smooth;
				LimitGrades(Clipped, Links);
				int32_t NewlyRelaxed = 0;
				for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
				{
					const std::vector<Vec2>& P = Points[EdgeIndex];
					const int32_t N = Count(EdgeIndex);
					const double Budget = bFollowLand ? LandEarthworks : std::clamp(static_cast<double>(Design[EdgeIndex].MaxLift), 150.0, MaxEarthworks);
					const double Cap = bFollowLand ? 0.5 : RelaxedGradeCap(Design[EdgeIndex], Graph.Edges[EdgeIndex].Highway);
					for (int32_t i = 0; i < N; ++i)
					{
						const int32_t U = Unknown(EdgeIndex, i);
						if (std::abs(Clipped[U] - Smooth[U]) <= Budget)
						{
							continue;
						}
						double Reach = 0.0;
						for (int32_t j = i; j > 0 && Reach < 6000.0; --j)
						{
							Reach += Distance(P[j - 1], P[j]);
							const double Steeper = std::max(Limit[EdgeIndex][j - 1], std::min(OwnGrade(EdgeIndex, j - 1) * 1.05, Cap));
							NewlyRelaxed += Steeper > Limit[EdgeIndex][j - 1] ? 1 : 0;
							Limit[EdgeIndex][j - 1] = Steeper;
						}
						Reach = 0.0;
						for (int32_t j = i; j + 1 < N && Reach < 6000.0; ++j)
						{
							Reach += Distance(P[j], P[j + 1]);
							const double Steeper = std::max(Limit[EdgeIndex][j], std::min(OwnGrade(EdgeIndex, j) * 1.05, Cap));
							NewlyRelaxed += Steeper > Limit[EdgeIndex][j] ? 1 : 0;
							Limit[EdgeIndex][j] = Steeper;
						}
					}
				}
				Relaxed += NewlyRelaxed;
				if (NewlyRelaxed == 0)
				{
					break;
				}
			}

			Watched("the grade clip", Clipped);
			// round the clipped corners: solve the whole network again, pulled to the clipped heights like it was to the ground
			// (through junctions too, where the bending carries on along straight-through roads), then the final clip. That smooths
			// the roads twice, which irons the noise out of 30 m satellite heights; but measured ground (LiDAR) has none, and twice
			// shaved its real hills (a Monaco street 0.5 m under the real one): there it is pulled to the ground again instead, less
			// what the clip cut (or plus what it filled)
			std::vector<uint8_t> OnMeasured(NumUnknowns, 0);
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				for (int32_t i = 0; Graph.Edges[EdgeIndex].bMeasured && i < Count(EdgeIndex); ++i)
				{
					OnMeasured[Unknown(EdgeIndex, i)] = 1;
				}
			}
			std::vector<double> Goal(NumUnknowns);
			for (int32_t U = 0; U < NumUnknowns; ++U)
			{
				Goal[U] = OnMeasured[U] ? Target[U] + (Clipped[U] - Smooth[U]) : Clipped[U];
			}
			TieGaps("the grade clip", Clipped);
			SolveSystem(Goal, 1.0);
			TieGaps("the second smooth solve", X);
			BuildLinks();
			LimitGrades(X, Links);
			TieGaps("the final clip", X);

			// the side roads the T-junction template made give way land on the road through: laid from the junction out, from
			// its height (the road through keeps its own, never pulled by them), each step no steeper than the landing allows
			// for its LandingLength and the road's own limit after, until they meet the side road's own heights again. Where that
			// would take more earthworks than the budget, or never meets them before the far end, the side road stays as it was
			int32_t Landed = 0, Unlanded = 0;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				if (!(Edge.bGivesWayAtStart || Edge.bGivesWayAtEnd) || Edge.bMeasured || Edge.bTunnel || Edge.bBridge)
				{
					continue;
				}
				const std::vector<Vec2>& P = Points[EdgeIndex];
				const int32_t N = Count(EdgeIndex);
				const double Budget = bFollowLand ? LandEarthworks : std::clamp(static_cast<double>(Design[EdgeIndex].MaxLift), 150.0, MaxEarthworks);
				for (const bool bAtStart : { true, false })
				{
					if (!(bAtStart ? Edge.bGivesWayAtStart : Edge.bGivesWayAtEnd) || N < 3)
					{
						continue;
					}
					auto At = [&](int32_t k) { return bAtStart ? k : N - 1 - k; };	// (k points out from the junction)
					std::vector<double> New(N);
					New[0] = X[Unknown(EdgeIndex, At(0))];
					double Along = 0.0;
					bool bMet = false, bFits = true;
					int32_t k = 1;
					for (; k < N && bFits && !bMet; ++k)
					{
						const int32_t Segment = bAtStart ? k - 1 : N - 1 - k;	// (between points At(k - 1) and At(k))
						const double Length = Distance(P[At(k - 1)], P[At(k)]);
						const double Grade = Along < Design[EdgeIndex].LandingLength ? std::min(Limit[EdgeIndex][Segment], static_cast<double>(Design[EdgeIndex].LandingGrade)) : Limit[EdgeIndex][Segment];
						Along += Length;
						const double Own = X[Unknown(EdgeIndex, At(k))];
						New[k] = std::clamp(Own, New[k - 1] - Grade * Length, New[k - 1] + Grade * Length);
						bFits = std::abs(New[k] - Own) <= Budget && (k < N - 1 || New[k] == Own);	// (the far junction is not moved)
						bMet = New[k] == Own && Along >= Design[EdgeIndex].LandingLength;
					}
					if (!bFits || (!bMet && k < N))
					{
						++Unlanded;
						continue;
					}
					for (int32_t j = 1; j < k && j < N - 1; ++j)
					{
						X[Unknown(EdgeIndex, At(j))] = New[j];
					}
					++Landed;
				}
			}
			TieGaps("the T-junction landings", X);
			Watched("the second smooth solve, the final clip and the landings", X);
			Log(Format("[Heights] T-junctions: %d side roads land level on the road through, %d left as they were (their landing would take more earthworks than allowed)", Landed, Unlanded));

			// how far the roads now sit from the measured ground: the ground will be cut and filled to meet them
			int32_t Moved1m = 0, Moved3m = 0, Moved10m = 0;
			double Largest = 0.0;
			for (int32_t i = 0; i < NumUnknowns; ++i)
			{
				const double Moved = std::abs(X[i] - Smooth[i]);
				Moved1m += Moved > 100.0 ? 1 : 0;
				Moved3m += Moved > 300.0 ? 1 : 0;
				Moved10m += Moved > 1000.0 ? 1 : 0;
				Largest = std::max(Largest, Moved);
			}
			Log(Format("[Heights] grade limits: %d segments allowed the ground's own slope (earthworks budget, %d passes); %d points moved over 1 m, %d over 3 m, %d over 10 m (most %.1f m), %.2f s",
				Relaxed, Passes + 1, Moved1m, Moved3m, Moved10m, Largest / 100.0, Seconds() - LimitStart));
		}

		CountSteep("the grade limits");

		// --- the stacked roads: tunnels, bridges, other levels, whatever crosses them and the roads leading on to them, solved
		// together by their rules (RoadStacks.cpp). The roads on the ground are where they stay; these fit round them ---
		{
			StackInput Input{ Graph, Points, Data, Design, Limit, Ties, Unknowns, ParallelFor, Options.Log, Options.StackBudget };
			SolveStacks(Input, X);
		}
		TieGaps("the stacks", X);
		CountSteep("the stacks");

		Watched("the stacks", X);

		// --- no road under the sea: the game's sea is one plane at sea level, so a road below it is underwater, in a tunnel
		// too (the tunnels under the Rocher dipped to -3.7 m to clear the ones above them, and the sea filled them). Nothing
		// goes below SeaFloor; a tunnel dip then just bottoms out there ---
		{
			int32_t Raised = 0;
			for (int32_t U = 0; U < NumUnknowns; ++U)
			{
				if (X[U] < SeaFloor && Target[U] > -100.0)
				{
					X[U] = SeaFloor;
					++Raised;
				}
			}
			if (Raised > 0)
			{
				Log(Format("[Heights] %d road points kept above the sea (they were under it)", Raised));
			}
		}

		// --- results ---
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			Graph.Nodes[NodeIndex].Height = static_cast<float>(X[NodeIndex]);
		}
		Out.assign(NumEdges, {});
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			Out[EdgeIndex].resize(Count(EdgeIndex));
			for (int32_t i = 0; i < Count(EdgeIndex); ++i)
			{
				Out[EdgeIndex][i] = static_cast<float>(X[Unknown(EdgeIndex, i)]);
			}
		}

		Log(Format("[Heights] road network solved: %d points, %d rounds, %d iterations, residual %.1e, %.2f s",
			NumUnknowns, Round, TotalIterations, Residual, Seconds() - Start));
	}
}

namespace georoads
{
	const char* BuildStampRoadStacks();
	const char* BuildStampRoadNetwork();
	const char* BuildStampRoadPlaces();
	const char* BuildStampRoadCarriageways();
	const char* BuildStampRoadRamps();
	const char* BuildStampRoadDesign();
	const char* BuildStampTerrain();
	const char* BuildStampRoadAlign();
	const char* BuildStampRoadDualEnds();

	std::string RoadsBuildStamp()
	{
		return std::string(__DATE__ " " __TIME__) + "|" + BuildStampRoadStacks() + "|" + BuildStampRoadNetwork() + "|" + BuildStampRoadPlaces() + "|" + BuildStampRoadCarriageways() + "|" + BuildStampRoadRamps() + "|" + BuildStampRoadDesign() + "|" + BuildStampTerrain() + "|" + BuildStampRoadAlign() + "|" + BuildStampRoadDualEnds();
	}
}
