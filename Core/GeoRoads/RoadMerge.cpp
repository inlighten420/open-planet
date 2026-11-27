// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadMerge.h"
#include "RoadRoom.h"
#include "RoadGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <limits>
#include <unordered_map>

namespace georoads
{
	namespace
	{
		constexpr double MainReach = 6000.0;	// cm each way from the join over which the road through is laid again
		constexpr double MaxBack = 15000.0;		// cm: as far back along a ramp as it is laid again
		constexpr double MaxOverlap = 8000.0;	// cm: a ramp not clear of the road by here never is
		constexpr double EdgeGap = room::BetweenEdges;		// cm between the two roads' edges where the ramp counts as clear
		constexpr float Level = 250.0f;			// cm: another road further than this over or under is on another level
		constexpr float Room = 470.0f;			// cm kept under a road passed under, and over one passed over (a lorry and a little)
		constexpr float Agree = 10.0f;			// cm: a ramp within this of the road all along their shared tarmac is left as it is
		constexpr double SlopeSpan = 1000.0;	// cm over which a road's own slope is read where it carries on
		constexpr double Cell = 2000.0;
		// A ramp is pulled onto the road's height only as far back from the join as it can get there no steeper than this
		// (or than it already was): the first cut laid every ramp level over all the shared tarmac, one 6.8 m up at 41%
		constexpr double MaxRampGrade = 0.12;
		// Its own road until it is level (the owner, 2026-11-21: "it's joining the road too soon ... it needs to be like a car
		// width that it can join in on and be level with the road, and then break away into its own road"). The map draws a
		// ramp sliding into the road over its whole last stretch, tarmac on tarmac long before the two are level. Back from
		// where it is level the ramp is moved out sideways to run beside the road, their edges EdgeGap apart, by MaxShift at
		// most; over the level stretch (MergeLeast at least) it swings in to the join. Past where the map's own line is clear
		// the move eases out at 1 in EaseOut.
		constexpr double MaxShift = room::MostSideways, MergeLeast = 1500.0, EaseOut = 6.0;
		constexpr float MainKink = 30.0f;	// cm: the road through is laid again only where the join sits this far off its line


		/** A place along a run of road from a join outwards: where, how far, its height, and the road points that are it (two
		 *  where one road ends and the next begins) */
		struct Station
		{
			Vec2 P;
			double S = 0.0;
			float H = 0.0f;
			std::vector<std::pair<int32_t, int32_t>> Points;	// (edge, index)
			int32_t Node = -1;
			double Half = 0.0;
		};

		/** A run from a node out along an edge, on through nodes where only two roads meet, MaxLength at most */
		std::vector<Station> Run(const RoadGraph& Graph, int32_t Node, int32_t EdgeIndex, double MaxLength, std::vector<int32_t>& OutEdges)
		{
			std::vector<Station> Out;
			double S = 0.0;
			while (EdgeIndex >= 0)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(EdgeIndex)];
				const int32_t N = static_cast<int32_t>(Edge.Points.size());
				if (N < 2 || Edge.Heights.size() != Edge.Points.size())
				{
					break;
				}
				OutEdges.push_back(EdgeIndex);
				const bool bForward = Edge.StartNode == Node;
				for (int32_t k = 0; k < N; ++k)
				{
					const int32_t i = bForward ? k : N - 1 - k;
					if (k == 0 && !Out.empty())
					{
						Out.back().Points.push_back({ EdgeIndex, i });	// (the node the last road ended at)
						continue;
					}
					if (!Out.empty())
					{
						S += Distance(Out.back().P, Edge.Points[size_t(i)]);
					}
					Station At;
					At.P = Edge.Points[size_t(i)];
					At.S = S;
					At.H = Edge.Heights[size_t(i)];
					At.Points.push_back({ EdgeIndex, i });
					At.Half = Edge.HalfWidth;
					Out.push_back(At);
					if (S >= MaxLength && k + 1 < N)
					{
						return Out;
					}
				}
				const int32_t Far = bForward ? Edge.EndNode : Edge.StartNode;
				Out.back().Node = Far;
				if (Far < 0 || Far >= int32_t(Graph.Nodes.size()) || Graph.Nodes[size_t(Far)].Edges.size() != 2 || S >= MaxLength)
				{
					break;
				}
				const std::vector<int32_t>& At = Graph.Nodes[size_t(Far)].Edges;
				const int32_t Next = At[0] == EdgeIndex ? At[1] : At[0];
				if (Next == EdgeIndex || std::find(OutEdges.begin(), OutEdges.end(), Next) != OutEdges.end())
				{
					break;
				}
				Node = Far;
				EdgeIndex = Next;
			}
			return Out;
		}

		bool IsRamp(const RoadEdge& Edge)
		{
			return Edge.Role == RoadRole::Ramp || (Edge.Highway.size() > 5 && Edge.Highway.compare(Edge.Highway.size() - 5, 5, "_link") == 0);
		}


		/** A junction of three roads on different levels where two leave in a narrow V (ForkAngle): the arm that is laid as the
		 *  ramp, the one of the V that changes level (its layer not the third road's), else a link, else the narrower, else the
		 *  one that carries on the third road's line less. -1 when it is not such a fork */
		int32_t LevelsFork(const RoadGraph& Graph, int32_t NodeIndex)
		{
			constexpr double ForkAngle = 0.82;	// cos 35 degrees
			const std::vector<int32_t>& Arms = Graph.Nodes[size_t(NodeIndex)].Edges;
			if (Arms.size() != 3)
			{
				return -1;
			}
			Vec2 Dir[3];
			for (int32_t a = 0; a < 3; ++a)
			{
				Dir[a] = Leaving(Graph, Arms[size_t(a)], NodeIndex);
			}
			int32_t VA = -1, VB = -1;
			double Best = ForkAngle;
			for (int32_t a = 0; a < 3; ++a)
			{
				for (int32_t b = a + 1; b < 3; ++b)
				{
					if (Arms[size_t(a)] != Arms[size_t(b)] && Dot(Dir[a], Dir[b]) > Best)
					{
						Best = Dot(Dir[a], Dir[b]);
						VA = a;
						VB = b;
					}
				}
			}
			if (VA < 0)
			{
				return -1;
			}
			const int32_t Stem = 3 - VA - VB;
			const RoadEdge& A = Graph.Edges[size_t(Arms[size_t(VA)])];
			const RoadEdge& B = Graph.Edges[size_t(Arms[size_t(VB)])];
			const RoadEdge& S = Graph.Edges[size_t(Arms[size_t(Stem)])];
			if ((A.Layer != S.Layer) != (B.Layer != S.Layer))
			{
				return A.Layer != S.Layer ? VA : VB;
			}
			if (IsRamp(A) != IsRamp(B))
			{
				return IsRamp(A) ? VA : VB;
			}
			if (std::abs(A.HalfWidth - B.HalfWidth) > 10.0)
			{
				return A.HalfWidth < B.HalfWidth ? VA : VB;
			}
			return Dot(Dir[VA], Dir[Stem]) > Dot(Dir[VB], Dir[Stem]) ? VA : VB;	// (the more opposite the stem carries it on)
		}
	}

	int32_t MergeRamps(RoadGraph& Graph, const LogFn& Log)
	{
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());

		// every road by where it is, as it was solved: the ceilings and floors
		struct Piece
		{
			Vec2 A, B;
			float HA = 0.0f, HB = 0.0f;
			double Half = 0.0;
			int32_t Edge = -1;
		};
		PieceGrid<Piece> Roads;
		Roads.Cell = Cell;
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
				if (i + 1 == Edge.Points.size() || Distance(Edge.Points[From], Edge.Points[i]) >= 400.0)
				{
					const Piece P{ Edge.Points[From], Edge.Points[i], Edge.Heights[From], Edge.Heights[i], Edge.HalfWidth, E };
					Roads.Add(P, P.Half + 1000.0);
					From = i;
				}
			}
		}
		// the room a station has: under every road over it, over every road under it (none of its own join's roads)
		auto Limits = [&](const Station& At, const std::vector<int32_t>& Own, float& OutFloor, float& OutCeiling)
		{
			OutFloor = -std::numeric_limits<float>::max();
			OutCeiling = std::numeric_limits<float>::max();
			const auto Found = Roads.Cells.find(CellKey(CellFloor(At.P.X / Cell), CellFloor(At.P.Y / Cell)));
			if (Found == Roads.Cells.end())
			{
				return;
			}
			for (const int32_t Index : Found->second)
			{
				const Piece& Other = Roads.Pieces[size_t(Index)];
				if (std::find(Own.begin(), Own.end(), Other.Edge) != Own.end())
				{
					continue;
				}
				const Vec2 AB = Other.B - Other.A;
				const double Length2 = AB.SizeSquared();
				const double T = Length2 > 1.0 ? std::clamp(Dot(At.P - Other.A, AB) / Length2, 0.0, 1.0) : 0.0;
				if (Distance(Other.A + AB * T, At.P) > Other.Half + At.Half)
				{
					continue;
				}
				const float Surface = Other.HA + (Other.HB - Other.HA) * float(T);
				if (Surface > At.H + Level)
				{
					OutCeiling = std::min(OutCeiling, Surface - Room);
				}
				else if (Surface < At.H - Level)
				{
					OutFloor = std::max(OutFloor, Surface + Room);
				}
			}
			if (OutFloor > OutCeiling)
			{
				OutFloor = OutCeiling = At.H;	// (no room either way: as it was solved)
			}
		};
		auto Write = [&Graph](const std::vector<Station>& Stations, size_t First, size_t End)
		{
			for (size_t i = First; i < End && i < Stations.size(); ++i)
			{
				for (const auto& Point : Stations[i].Points)
				{
					Graph.Edges[size_t(Point.first)].Heights[size_t(Point.second)] = Stations[i].H;
				}
				if (Stations[i].Node >= 0 && Stations[i].Node < int32_t(Graph.Nodes.size()))
				{
					Graph.Nodes[size_t(Stations[i].Node)].Height = Stations[i].H;
				}
			}
		};

		int32_t Laid = 0, Level0 = 0, NeverClear = 0, NoLength = 0, Odd = 0, MainMoved = 0;
		double MostMain = 0.0, MostRamp = 0.0, Steepest = 0.0, Shared = 0.0, Wanted = 0.0;
		int32_t TooSteep = 0, Shifted = 0, Halved = 0, Forks = 0;
		double MostShift = 0.0;
		for (int32_t NodeIndex = 0; NodeIndex < int32_t(Graph.Nodes.size()); ++NodeIndex)
		{
			RoadNode& Node = Graph.Nodes[size_t(NodeIndex)];
			if (Node.Edges.size() != 3)
			{
				continue;
			}
			// (a fork where the levels part, 2026-11-22: roads of different layers leaving one junction in a narrow V. The map gives
			// them different levels from the junction on, so they were solved apart in height at once while their tarmac still lay
			// on top of itself: Monaco's Rocher tunnels by the pit entry, two 8.5 m tunnels 1-5 m apart and 0.5 m apart in height,
			// one inside the other. A fork is an off-ramp by another name: the branch that changes level is laid as a ramp)
			const int32_t ForkArm = Node.Place == PlaceKind::LevelsMeet ? LevelsFork(Graph, NodeIndex) : -1;
			const bool bFork = ForkArm >= 0;
			if (Node.Place != PlaceKind::OnRamp && Node.Place != PlaceKind::OffRamp && !bFork)
			{
				continue;
			}
			// the ramp: the one arm that is a ramp or a link; failing that, the narrowest
			int32_t RampArm = bFork ? ForkArm : -1, Ramps = bFork ? 1 : 0;
			for (int32_t a = 0; a < 3 && !bFork; ++a)
			{
				if (IsRamp(Graph.Edges[size_t(Node.Edges[size_t(a)])]))
				{
					RampArm = a;
					++Ramps;
				}
			}
			Forks += bFork ? 1 : 0;
			if (Ramps != 1)
			{
				RampArm = 0;
				for (int32_t a = 1; a < 3; ++a)
				{
					if (Graph.Edges[size_t(Node.Edges[size_t(a)])].HalfWidth < Graph.Edges[size_t(Node.Edges[size_t(RampArm)])].HalfWidth)
					{
						RampArm = a;
					}
				}
			}
			const int32_t RampEdge = Node.Edges[size_t(RampArm)];
			const int32_t MainA = Node.Edges[size_t((RampArm + 1) % 3)], MainB = Node.Edges[size_t((RampArm + 2) % 3)];
			if (RampEdge == MainA || RampEdge == MainB || MainA == MainB)
			{
				++Odd;
				continue;
			}
			const char* Watch = std::getenv("GEODRIVE_MERGEWATCH");	// (a node's number: what was tried at it)
			const bool bWatch = Watch && std::atoi(Watch) == NodeIndex;
			std::vector<int32_t> Own;
			std::vector<Station> A = Run(Graph, NodeIndex, MainA, MainReach, Own);
			std::vector<Station> B = Run(Graph, NodeIndex, MainB, MainReach, Own);
			// (a ramp that leaves one road and joins another, its two ends both a ramp's junction: each end has its half of it.
			// Laid from both ends over its whole length, the two fought over it, Monaco's ramp from Tunnel Rocher Nice to the
			// Tunnel Dorsale broken where it had been fine, 2026-11-21)
			double RampReach = MaxBack;
			{
				std::vector<int32_t> Whole;
				const std::vector<Station> All = Run(Graph, NodeIndex, RampEdge, 1.0e9, Whole);
				const int32_t Far = All.empty() ? -1 : All.back().Node;
				if (Far >= 0 && Far < int32_t(Graph.Nodes.size()) && Far != NodeIndex
					&& (Graph.Nodes[size_t(Far)].Place == PlaceKind::OnRamp || Graph.Nodes[size_t(Far)].Place == PlaceKind::OffRamp
						|| LevelsFork(Graph, Far) >= 0))
				{
					RampReach = std::min(MaxBack, All.back().S * 0.5);
					++Halved;
				}
			}
			std::vector<Station> R = Run(Graph, NodeIndex, RampEdge, RampReach, Own);
			if (A.size() < 2 || B.size() < 2 || R.size() < 3)
			{
				++Odd;
				continue;
			}

			// --- 1. the road through, as if the ramp were not there: one curve from A's far end to B's, leaving each at the
			// slope the road has there (where it carries on) or straight at it (where it ends at another junction) ---
			auto SlopeAt = [](const std::vector<Station>& Side, double Chord)
			{
				// (rising away from the join: positive)
				if (Side.back().Node >= 0)
				{
					return Chord;
				}
				size_t k = Side.size() - 1;
				while (k > 0 && Side.back().S - Side[k].S < SlopeSpan)
				{
					--k;
				}
				return double(Side.back().H - Side[k].H) / std::max(1.0, Side.back().S - Side[k].S);
			};
			const double LA = A.back().S, LB = B.back().S, Span = LA + LB;
			const double Chord = double(B.back().H - A.back().H) / std::max(1.0, Span);	// (from A's end to B's)
			const double SlopeA = -SlopeAt(A, -Chord), SlopeB = SlopeAt(B, Chord);		// (both along A -> B)
			auto Through = [&](double X)	// (X from A's far end, 0 to Span)
			{
				const double T = std::clamp(X / std::max(1.0, Span), 0.0, 1.0), T2 = T * T, T3 = T2 * T;
				return (2 * T3 - 3 * T2 + 1) * A.back().H + (T3 - 2 * T2 + T) * Span * SlopeA + (-2 * T3 + 3 * T2) * B.back().H + (T3 - T2) * Span * SlopeB;
			};
			bool bMainMoved = false;
			// (a road on measured ground is where it really is: it stays. And a join that already sits on the road's line is left)
			// (nor at a fork: its "road through" is two roads that meet there as the map has them, and re-laid as one curve it was
			// pulled under a tunnel running beside it, Monaco's Rocher junction 1.9 m down)
			const bool bRelay = !bFork && !Graph.Edges[size_t(MainA)].bMeasured && !Graph.Edges[size_t(MainB)].bMeasured
				&& std::abs(float(Through(LA)) - A[0].H) > MainKink;
			for (int32_t Side = 0; Side < 2 && bRelay; ++Side)
			{
				std::vector<Station>& Stations = Side == 0 ? A : B;
				for (size_t i = 0; i + 1 < Stations.size(); ++i)
				{
					float Low = 0.0f, High = 0.0f;
					Limits(Stations[i], Own, Low, High);
					const float New = std::clamp(float(Through(Side == 0 ? LA - Stations[i].S : LA + Stations[i].S)), Low, High);
					MostMain = std::max(MostMain, double(std::abs(New - Stations[i].H)));
					bMainMoved = bMainMoved || std::abs(New - Stations[i].H) > Agree;
					Stations[i].H = New;
				}
			}
			if (bRelay)
			{
				B[0].H = A[0].H;
				A[0].Node = NodeIndex;
				Write(A, 0, A.size() - 1);
				Write(B, 0, B.size() - 1);
			}
			MainMoved += bMainMoved ? 1 : 0;

			// --- 2. the ramp on the road's tarmac: at the road's height, back to where its edge is clear of the road's ---
			auto OnMainAt = [&](const Vec2& Where, double& OutDistance, Vec2& OutOn)
			{
				float Height = A[0].H;
				OutOn = A[0].P;
				OutDistance = std::numeric_limits<double>::max();
				for (const std::vector<Station>* Side : { &A, &B })
				{
					for (size_t i = 0; i + 1 < Side->size(); ++i)
					{
						const Vec2 AB = (*Side)[i + 1].P - (*Side)[i].P;
						const double Length2 = AB.SizeSquared();
						const double T = Length2 > 1.0 ? std::clamp(Dot(Where - (*Side)[i].P, AB) / Length2, 0.0, 1.0) : 0.0;
						const double D = Distance((*Side)[i].P + AB * T, Where);
						if (D < OutDistance)
						{
							OutDistance = D;
							OutOn = (*Side)[i].P + AB * T;
							Height = (*Side)[i].H + ((*Side)[i + 1].H - (*Side)[i].H) * float(T);
						}
					}
				}
				return Height;
			};
			auto OnMain = [&](const Vec2& Where, double& OutDistance)
			{
				Vec2 On;
				return OnMainAt(Where, OutDistance, On);
			};
			const double MainHalf = std::max(Graph.Edges[size_t(MainA)].HalfWidth, Graph.Edges[size_t(MainB)].HalfWidth);
			size_t ClearAt = 0;
			std::vector<float> Target(R.size(), 0.0f);
			bool bAgrees = true;
			for (size_t i = 0; i < R.size(); ++i)
			{
				double D = 0.0;
				Target[i] = OnMain(R[i].P, D);
				ClearAt = i;
				// (clear of the road's edge; or, as it was solved, on another level there: a ramp that comes up from under the road
				// it joins is not on its tarmac while it is still under it. One was lifted 6.8 m for that)
				// (not at a fork: its branches leave the one junction at one height, so one far under the other there was parted
				// too soon, not come up from under)
				if (D >= MainHalf + R[i].Half + EdgeGap || (!bFork && std::abs(R[i].H - Target[i]) > Level))
				{
					break;
				}
				bAgrees = bAgrees && std::abs(R[i].H - Target[i]) <= Agree;
				if (R[i].S > MaxOverlap || i + 1 == R.size())
				{
					ClearAt = R.size();
				}
			}
			if (ClearAt >= R.size())
			{
				++NeverClear;
				R[0].H = A[0].H;
				Write(R, 0, 1);
				continue;
			}
			if (bAgrees && !bMainMoved)
			{
				++Level0;
				continue;
			}
			if (ClearAt + 2 >= R.size())
			{
				++NoLength;
				R[0].H = A[0].H;
				Write(R, 0, 1);
				continue;
			}

			// --- 3. the rest of the ramp: a string pulled tight from where it is clear of the road to its far end, under its
			// ceilings and over its floors ---
			std::vector<float> Low(R.size()), High(R.size());
			for (size_t i = 0; i < R.size(); ++i)
			{
				Limits(R[i], Own, Low[i], High[i]);
			}
			const size_t Last = R.size() - 1;
			std::vector<float> H(R.size());
			// how steep the ramp was solved, at its steepest over 5 m: it is never asked to be gentler than the limit, nor steeper
			// than it was
			auto SteepestOf = [&R](const std::vector<float>& Heights)
			{
				double Most = 0.0;
				size_t k = 0;
				for (size_t i = 1; i < R.size(); ++i)
				{
					while (k + 1 < i && R[i].S - R[k + 1].S >= 500.0)
					{
						++k;
					}
					if (R[i].S - R[k].S >= 250.0)
					{
						Most = std::max(Most, std::abs(double(Heights[i] - Heights[k])) / (R[i].S - R[k].S));
					}
				}
				return Most;
			};
			std::vector<float> Solved(R.size());
			for (size_t i = 0; i < R.size(); ++i)
			{
				Solved[i] = R[i].H;
			}
			const double Allowed = std::max(MaxRampGrade, SteepestOf(Solved));
			bool bFits = false;
			double LevelTo = 0.0;
			for (size_t From = ClearAt;; --From)
			{
				// (on the road's height from the join back to From; the string from there)
				for (size_t i = 0; i < R.size(); ++i)
				{
					if (i <= From)
					{
						H[i] = Target[i];
					}
					else
					{
						const double T = (R[i].S - R[From].S) / std::max(1.0, R[Last].S - R[From].S);
						H[i] = std::clamp(float(Target[From] + (R[Last].H - Target[From]) * T), Low[i], High[i]);
					}
				}
				H[Last] = R[Last].H;
				for (int32_t Sweep = 0; Sweep < 4000; ++Sweep)
				{
					float Moved = 0.0f;
					for (size_t i = From + 1; i < Last; ++i)
					{
						const double Before = R[i].S - R[i - 1].S, After = R[i + 1].S - R[i].S;
						const float Mean = float((H[i - 1] * After + H[i + 1] * Before) / std::max(1.0, Before + After));
						const float New = std::clamp(Mean, Low[i], High[i]);
						Moved = std::max(Moved, std::abs(New - H[i]));
						H[i] = New;
					}
					if (Moved < 0.02f)
					{
						break;
					}
				}
				if (bWatch && Log)
				{
					std::string Line = Format("[MergeWatch] node %d: on the road's height back to %.0f m (clear at %.0f m, the run %.0f m), steepest %.1f%% (allowed %.1f%%):",
						NodeIndex, R[From].S / 100.0, R[ClearAt].S / 100.0, R[Last].S / 100.0, SteepestOf(H) * 100.0, Allowed * 100.0);
					for (size_t i = 0; i < R.size(); i += std::max<size_t>(1, R.size() / 24))
					{
						Line += Format(" %.0fm:%.1f(was %.1f%s%s)", R[i].S / 100.0, H[i] / 100.0, Solved[i] / 100.0,
							High[i] < 1.0e9f ? Format(" under %.1f", High[i] / 100.0).c_str() : "", Low[i] > -1.0e9f ? Format(" over %.1f", Low[i] / 100.0).c_str() : "");
					}
					Log(Line);
				}
				if (SteepestOf(H) <= Allowed + 0.005)
				{
					bFits = true;
					LevelTo = R[From].S;
					Shared += R[From].S / 100.0;
					Wanted += R[ClearAt].S / 100.0;
					break;
				}
				if (From == 0)
				{
					break;
				}
			}
			if (!bFits)
			{
				++TooSteep;	// (not even from the join itself: as it was solved)
				continue;
			}

			// --- 4. its own road until it is level: moved out beside the road, back from the end of the level stretch ---
			const double Beside = MainHalf + R[0].Half + EdgeGap;
			const double Merge = std::max(MergeLeast, LevelTo);
			std::vector<double> Shift(R.size(), 0.0);
			std::vector<Vec2> Out(R.size());
			// (which side of the road the ramp is on: from where it is clear, the same all the way in)
			Vec2 SideOut(0.0, 0.0);
			size_t LastMoved = 0;
			for (size_t i = R.size(); i-- > 1;)
			{
				double D = 0.0;
				Vec2 On;
				OnMainAt(R[i].P, D, On);
				if (D > 100.0)
				{
					SideOut = (R[i].P - On).Normal();
				}
				Out[i] = SideOut;
				const double T = std::clamp(R[i].S / Merge, 0.0, 1.0);
				const double Wanted = Beside * T * T * (3.0 - 2.0 * T);
				if (i + 1 < R.size() && R[i].S <= R[ClearAt].S + 1.0 && Wanted > D)
				{
					Shift[i] = std::min(MaxShift, Wanted - D);
					LastMoved = std::max(LastMoved, i);
				}
			}
			for (size_t i = LastMoved + 1; i + 1 < R.size() && LastMoved > 0; ++i)
			{
				Shift[i] = std::max(0.0, Shift[i - 1] - (R[i].S - R[i - 1].S) / EaseOut);
				Out[i] = Out[i].SizeSquared() > 0.5 ? Out[i] : Out[i - 1];
			}
			for (int32_t Pass = 0; Pass < 3; ++Pass)
			{
				std::vector<double> Was = Shift;
				for (size_t i = 1; i + 1 < R.size(); ++i)
				{
					Shift[i] = 0.25 * Was[i - 1] + 0.5 * Was[i] + 0.25 * Was[i + 1];
				}
			}
			bool bShifted = false;
			for (size_t i = 1; i + 1 < R.size(); ++i)
			{
				if (Shift[i] > 5.0 && Out[i].SizeSquared() > 0.5)
				{
					R[i].P = R[i].P + Out[i] * Shift[i];
					MostShift = std::max(MostShift, Shift[i]);
					bShifted = true;
					for (const auto& Point : R[i].Points)
					{
						Graph.Edges[size_t(Point.first)].Points[size_t(Point.second)] = R[i].P;
					}
					if (R[i].Node >= 0 && R[i].Node < int32_t(Graph.Nodes.size()))
					{
						Graph.Nodes[size_t(R[i].Node)].Position = R[i].P;
					}
				}
			}
			Shifted += bShifted ? 1 : 0;
			for (size_t i = 0; i < R.size(); ++i)
			{
				MostRamp = std::max(MostRamp, double(std::abs(H[i] - R[i].H)));
				if (i > 0)
				{
					Steepest = std::max(Steepest, std::abs(double(H[i] - H[i - 1])) / std::max(50.0, R[i].S - R[i - 1].S));
				}
				R[i].H = H[i];
			}
			R[0].Node = -1;	// (the join itself: written with the road through)
			Write(R, 0, Last);
			++Laid;
		}
		if (Log && Laid + Level0 + NeverClear + NoLength + Odd + TooSteep > 0)
		{
			Log(Format("[Merge] %d ramps laid onto their road (the road through laid as if no ramp joined it at %d, moved %.2f m at most; a ramp %.2f m at most, its steepest %.0f%%); "
				"level with the road over %.0f m of the %.0f m of tarmac they share; %d already level; left: %d never clear of the road, %d with no length to ease over, "
				"%d too steep whatever is done, %d not a ramp and a road through; %d kept beside the road until level (moved out %.1f m at most); %d ramps with a junction at each end, each laid to its middle; %d of them forks where the levels part",
				Laid, MainMoved, MostMain / 100.0, MostRamp / 100.0, Steepest * 100.0, Shared, Wanted, Level0, NeverClear, NoLength, TooSteep, Odd, Shifted, MostShift / 100.0, Halved, Forks));
		}
		return Laid;
	}
}
