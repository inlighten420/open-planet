// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadMeet.h"
#include "RoadDesign.h"

#include <algorithm>
#include <cmath>

namespace georoads
{
	namespace
	{
		constexpr double MainReach = 6000.0;	// cm of each main arm looked at from the junction
		constexpr double MaxInside = 6000.0;	// cm: a side road still on the main road's tarmac this far out runs beside it (a dual road's other half: not a junction)
		constexpr double MaxApart = 300.0;		// cm apart where it leaves the main road: not one level, left to the layout
		constexpr double MinLanding = 2000.0;	// cm: the shortest landing (RoadDesign LandingLength at town speeds)
		constexpr double MaxLanding = 10000.0;
		constexpr double Lift = 3.0;			// m/s2: the most the landing may lift or drop a car at the road's speed (RoadScan's launch)
		constexpr double LandingRate = 0.03;	// the difference eased out at no more than 3 cm a metre on average
		constexpr double MinRoom = 300.0;		// cm: with less room than this after it leaves the main road, it is left as it was
		constexpr double Step = 100.0;			// cm between the points laid where the heights change
		constexpr double Scan = 25.0;			// cm steps finding where it leaves the main road
		constexpr float Same = 2.0f;			// cm: closer than this everywhere, nothing to do

		/** One road leaving a junction: its line and heights from the junction out */
		struct Arm
		{
			int32_t Edge = -1;
			bool bAtStart = true;
			std::vector<Vec2> P;
			std::vector<float> H;
			Vec2 Dir;
		};

		Arm MakeArm(const RoadGraph& Graph, int32_t EdgeIndex, bool bAtStart, double Reach)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			Arm A;
			A.Edge = EdgeIndex;
			A.bAtStart = bAtStart;
			const int32_t N = static_cast<int32_t>(Edge.Points.size());
			double Run = 0.0;
			for (int32_t k = 0; k < N; ++k)
			{
				const int32_t i = bAtStart ? k : N - 1 - k;
				if (k > 0)
				{
					Run += Distance(A.P.back(), Edge.Points[i]);
				}
				A.P.push_back(Edge.Points[i]);
				A.H.push_back(Edge.Heights[i]);
				if (Run >= Reach)
				{
					break;
				}
			}
			// (its heading 10 m out, or at its end if shorter)
			Vec2 Far = A.P.back();
			double Along = 0.0;
			for (size_t k = 1; k < A.P.size(); ++k)
			{
				Along += Distance(A.P[k - 1], A.P[k]);
				if (Along >= 1000.0)
				{
					Far = A.P[k];
					break;
				}
			}
			A.Dir = (Far - A.P[0]).Normal();
			return A;
		}

		/** The main road's nearest point to Q: how far it is, its height there and its half width there */
		struct Nearest { double Dist = 1.0e30; double Height = 0.0; double Half = 0.0; };

		Nearest NearestOn(const std::vector<Vec2>& P, const std::vector<float>& H, const std::vector<float>& Half, const Vec2& Q)
		{
			Nearest Best;
			for (size_t k = 0; k + 1 < P.size(); ++k)
			{
				const Vec2 D = P[k + 1] - P[k];
				const double L2 = D.SizeSquared();
				const double T = L2 > 1.0e-6 ? std::clamp(Dot(Q - P[k], D) / L2, 0.0, 1.0) : 0.0;
				const double Dist = Distance(Q, P[k] + D * T);
				if (Dist < Best.Dist)
				{
					Best.Dist = Dist;
					Best.Height = H[k] + (H[k + 1] - H[k]) * T;
					Best.Half = Half[k];
				}
			}
			return Best;
		}

		/** A road's line and heights from one end, by distance along it */
		struct Profile
		{
			std::vector<Vec2> P;
			std::vector<float> H;
			std::vector<double> S;

			double Length() const { return S.back(); }

			void At(double Along, Vec2& Where, double& Height) const
			{
				const size_t k = std::min<size_t>(std::upper_bound(S.begin(), S.end(), Along) - S.begin(), S.size() - 1);
				const size_t a = k == 0 ? 0 : k - 1;
				const double Span = S[k] - S[a];
				const double T = Span > 1.0e-6 ? std::clamp((Along - S[a]) / Span, 0.0, 1.0) : 0.0;
				Where = P[a] + (P[k] - P[a]) * T;
				Height = H[a] + (H[k] - H[a]) * T;
			}
		};

		int32_t Arms(const RoadGraph& Graph, int32_t Node)
		{
			int32_t Count = 0;
			for (const int32_t E : Graph.Nodes[Node].Edges)
			{
				Count += (Graph.Edges[E].StartNode == Node) + (Graph.Edges[E].EndNode == Node);
			}
			return Count;
		}

		double LineLength(const std::vector<Vec2>& P)
		{
			double L = 0.0;
			for (size_t k = 1; k < P.size(); ++k)
			{
				L += Distance(P[k - 1], P[k]);
			}
			return L;
		}

		/** The main road through a junction as one line, with its heights and half width */
		struct MainLine
		{
			std::vector<Vec2> P;
			std::vector<float> H;
			std::vector<float> Half;

			/** Adds a stretch (its first point the last one already in, unless the line is empty) */
			void Add(const std::vector<Vec2>& InP, const std::vector<float>& InH, float InHalf)
			{
				for (size_t k = P.empty() ? 0 : 1; k < InP.size(); ++k)
				{
					P.push_back(InP[k]);
					H.push_back(InH[k]);
					Half.push_back(InHalf);
				}
			}
		};

		struct Stats
		{
			int32_t Met = 0, Gores = 0, Apart = 0, NoRoom = 0, TooSharp = 0, Inside = 0, Groups = 0, Grouped = 0;
			double Worst = 0.0;
		};

		/** One side road landed on the main line from one of its ends: on the main road's tarmac its heights are the main road's;
		 *  past it, the difference eases out over a landing within Room (cm along it from that end) */
		void LandSide(RoadEdge& Side, bool bAtStart, const MainLine& M, double Room, Stats& St)
		{
			const int32_t N = static_cast<int32_t>(Side.Points.size());
			Profile Own;
			for (int32_t k = 0; k < N; ++k)
			{
				const int32_t i = bAtStart ? k : N - 1 - k;
				Own.S.push_back(k == 0 ? 0.0 : Own.S.back() + Distance(Own.P.back(), Side.Points[i]));
				Own.P.push_back(Side.Points[i]);
				Own.H.push_back(Side.Heights[i]);
			}
			// where its tarmac, edge to edge, is clear of the main road's (the gore: a ramp or a slip lane leaving in a narrow V lies
			// on the main road's tarmac long after its middle has left it; let go at its middle, it dived or climbed while the two
			// still overlapped, and the surface between them was a hole, a step or a ceiling)
			double Exit = -1.0;
			for (double Along = 0.0; Along <= std::min(MaxInside, Room); Along += Scan)
			{
				Vec2 Q;
				double Z;
				Own.At(Along, Q, Z);
				const Nearest On = NearestOn(M.P, M.H, M.Half, Q);
				if (On.Dist > On.Half + Side.HalfWidth)
				{
					Exit = Along;
					break;
				}
			}
			if (Exit < 0.0)
			{
				++(Room >= MaxInside ? St.Gores : St.NoRoom);
				return;
			}
			auto Delta = [&](double Along)
			{
				Vec2 Q;
				double Z;
				Own.At(Along, Q, Z);
				return NearestOn(M.P, M.H, M.Half, Q).Height - Z;
			};
			const double D0 = Delta(Exit);
			double Largest = std::abs(D0);
			for (double Along = 0.0; Along < Exit; Along += Step)
			{
				Largest = std::max(Largest, std::abs(Delta(Along)));
			}
			if (Largest < Same)
			{
				return;
			}
			if (std::abs(D0) > MaxApart)
			{
				++St.Apart;
				return;
			}
			// (the slope of the difference where it leaves, carried into the landing so it bends nowhere)
			const double Back = std::min(Exit, 100.0);
			const double M0 = Back > 1.0 ? (D0 - Delta(Exit - Back)) / Back : 0.0;
			// the landing long enough that the curve it adds never lifts or drops a car more than Lift at the road's speed: the
			// cubic bends most at its ends, by (6 D0 / L + 4 M0) / L and (6 D0 / L + 2 M0) / L (per cm, M0 a grade)
			const double Speed = DrivenSpeed(Side);
			const double MostBend = Lift / (Speed * Speed) / 100.0;	// per cm
			double Landing = std::clamp(std::abs(D0) / LandingRate, MinLanding, MaxLanding);
			auto Bends = [&](double L) { return std::max(std::abs(6.0 * D0 / L + 4.0 * M0), std::abs(6.0 * D0 / L + 2.0 * M0)) / L; };
			while (Landing < MaxLanding && Bends(Landing) > MostBend)
			{
				Landing += 100.0;
			}
			Landing = std::min(Landing, Room - Exit);
			if (Landing < MinRoom)
			{
				++St.NoRoom;
				return;
			}
			if (Bends(Landing) > MostBend)
			{
				// (no room to land within the rule: laid anyway up to twice as sharp, a firm landing being better than a step; sharper
				// than that it would throw a car, and the road is left as it was)
				++St.TooSharp;
				if (Bends(Landing) > 2.0 * MostBend)
				{
					return;
				}
			}

			// the new line from the junction to the landing's end, every Step, then the road as it was
			const double End = Exit + Landing;
			std::vector<Vec2> NewP;
			std::vector<float> NewH;
			auto Lay = [&](double Along)
			{
				Vec2 Q;
				double Z;
				Own.At(Along, Q, Z);
				double Height;
				if (Along <= Exit)
				{
					Height = NearestOn(M.P, M.H, M.Half, Q).Height;
				}
				else
				{
					// (a cubic from the difference and its slope at the exit to none, flat, at the landing's end)
					const double T = (Along - Exit) / Landing;
					const double H00 = 2.0 * T * T * T - 3.0 * T * T + 1.0;
					const double H10 = T * T * T - 2.0 * T * T + T;
					Height = Z + H00 * D0 + H10 * Landing * M0;
				}
				NewP.push_back(Q);
				NewH.push_back(static_cast<float>(Height));
			};
			for (double Along = 0.0; Along < Exit; Along += Step)
			{
				Lay(Along);
			}
			Lay(Exit);
			for (double Along = Exit + Step; Along < End; Along += Step)
			{
				Lay(Along);
			}
			Lay(End);
			NewP.front() = Own.P.front();	// (the junction itself stays exactly where it is)
			for (int32_t k = 0; k < N; ++k)
			{
				if (Own.S[k] > End + 1.0)
				{
					NewP.push_back(Own.P[k]);
					NewH.push_back(Own.H[k]);
				}
			}
			if (!bAtStart)
			{
				std::reverse(NewP.begin(), NewP.end());
				std::reverse(NewH.begin(), NewH.end());
			}
			Side.Points = std::move(NewP);
			Side.Heights = std::move(NewH);
			St.Worst = std::max(St.Worst, Largest);
			++St.Met;
		}

		/** A short road inside one junction (between two of its points), off the main road's way across: wholly on the platform,
		 *  its heights the main road's (its two ends, junction points, keep theirs) */
		void LayInside(RoadEdge& Edge, const MainLine& M, Stats& St)
		{
			std::vector<Vec2> NewP;
			std::vector<float> NewH;
			for (size_t k = 0; k + 1 < Edge.Points.size(); ++k)
			{
				const double L = Distance(Edge.Points[k], Edge.Points[k + 1]);
				const int32_t Steps = std::max(1, static_cast<int32_t>(std::ceil(L / Step)));
				for (int32_t j = 0; j < Steps; ++j)
				{
					NewP.push_back(Edge.Points[k] + (Edge.Points[k + 1] - Edge.Points[k]) * (static_cast<double>(j) / Steps));
				}
			}
			NewP.push_back(Edge.Points.back());
			for (const Vec2& Q : NewP)
			{
				NewH.push_back(static_cast<float>(NearestOn(M.P, M.H, M.Half, Q).Height));
			}
			NewH.front() = Edge.Heights.front();
			NewH.back() = Edge.Heights.back();
			Edge.Points = std::move(NewP);
			Edge.Heights = std::move(NewH);
			++St.Inside;
		}

		int32_t Find(std::vector<int32_t>& Parent, int32_t X)
		{
			while (Parent[X] != X)
			{
				Parent[X] = Parent[Parent[X]];
				X = Parent[X];
			}
			return X;
		}
	}

	void JunctionGroups(const RoadGraph& Graph, std::vector<std::vector<int32_t>>& Groups, std::vector<uint8_t>& InsideEdge, std::vector<uint8_t>& Junction)
	{
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		auto Usable = [&](const RoadEdge& E) { return E.Points.size() >= 2 && E.Points.size() == E.Heights.size(); };

		// the junctions: three roads or more on one level (rings and levels meeting have their own rules)
		Junction.assign(NumNodes, 0);
		for (int32_t Node = 0; Node < NumNodes; ++Node)
		{
			const PlaceKind Place = Graph.Nodes[Node].Place;
			Junction[Node] = Arms(Graph, Node) >= 3 && Place != PlaceKind::Roundabout && Place != PlaceKind::LevelsMeet;
		}
		auto WidestOther = [&](int32_t Node, int32_t Except)
		{
			float W = 0.0f;
			for (const int32_t E : Graph.Nodes[Node].Edges)
			{
				W = E != Except ? std::max(W, Graph.Edges[E].HalfWidth) : W;
			}
			return W;
		};

		// one junction, wherever the map drew it as several points: two junctions joined by a road shorter than the widths of
		// their other roads overlap, so they are one place with one platform
		std::vector<int32_t> Parent(NumNodes);
		for (int32_t Node = 0; Node < NumNodes; ++Node)
		{
			Parent[Node] = Node;
		}
		InsideEdge.assign(NumEdges, 0);
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			const RoadEdge& Edge = Graph.Edges[E];
			const int32_t A = Edge.StartNode, B = Edge.EndNode;
			if (A < 0 || B < 0 || A == B || !Junction[A] || !Junction[B] || !Usable(Edge) || Edge.bTunnel || Edge.bBridge || Edge.bRoundabout)
			{
				continue;
			}
			if (LineLength(Edge.Points) < WidestOther(A, E) + WidestOther(B, E))
			{
				InsideEdge[E] = 1;
				Parent[Find(Parent, A)] = Find(Parent, B);
			}
		}
		Groups.clear();
		std::vector<int32_t> GroupOf(NumNodes, -1);
		for (int32_t Node = 0; Node < NumNodes; ++Node)
		{
			if (!Junction[Node])
			{
				continue;
			}
			const int32_t Root = Find(Parent, Node);
			if (GroupOf[Root] < 0)
			{
				GroupOf[Root] = static_cast<int32_t>(Groups.size());
				Groups.emplace_back();
			}
			Groups[GroupOf[Root]].push_back(Node);
		}
	}

	int32_t MeetMainRoads(RoadGraph& Graph, const LogFn& Log, const std::vector<uint8_t>* Plated)
	{
		Stats St;
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		auto Usable = [&](const RoadEdge& E) { return E.Points.size() >= 2 && E.Points.size() == E.Heights.size(); };
		std::vector<std::vector<int32_t>> Groups;
		std::vector<uint8_t> InsideEdge, Junction;
		JunctionGroups(Graph, Groups, InsideEdge, Junction);

		for (const std::vector<int32_t>& Group : Groups)
		{
			// (a junction built as one plate, RoadPlates.h, is done)
			if (Plated && std::any_of(Group.begin(), Group.end(), [&](int32_t Node) { return Node < static_cast<int32_t>(Plated->size()) && (*Plated)[Node]; }))
			{
				continue;
			}
			St.Groups += 1;
			St.Grouped += Group.size() > 1 ? static_cast<int32_t>(Group.size()) : 0;
			auto InGroup = [&](int32_t Node) { return std::find(Group.begin(), Group.end(), Node) != Group.end(); };

			// every road leaving the place (each end once; the short roads inside it aside)
			std::vector<Arm> Out;
			std::vector<int32_t> OutNode;
			std::vector<int32_t> Inside;
			for (const int32_t Node : Group)
			{
				std::vector<int32_t> Edges = Graph.Nodes[Node].Edges;
				std::sort(Edges.begin(), Edges.end());
				Edges.erase(std::unique(Edges.begin(), Edges.end()), Edges.end());
				for (const int32_t E : Edges)
				{
					const RoadEdge& Edge = Graph.Edges[E];
					if (!Usable(Edge))
					{
						continue;
					}
					if (InsideEdge[E])
					{
						if (Edge.StartNode == Node)
						{
							Inside.push_back(E);
						}
						continue;
					}
					for (const bool bStart : { true, false })
					{
						if ((bStart ? Edge.StartNode : Edge.EndNode) == Node)
						{
							Out.push_back(MakeArm(Graph, E, bStart, MainReach));
							OutNode.push_back(Node);
						}
					}
				}
			}
			if (Out.size() < 3)
			{
				continue;
			}
			// the main road: the most important pair of roads leaving it, then the straightest
			int32_t MainA = -1, MainB = -1;
			double BestScore = -1.0e30;
			for (int32_t a = 0; a < static_cast<int32_t>(Out.size()); ++a)
			{
				for (int32_t b = a + 1; b < static_cast<int32_t>(Out.size()); ++b)
				{
					if (Out[a].Edge == Out[b].Edge)
					{
						continue;
					}
					const double Score = 10.0 * (RoadRank(Graph.Edges[Out[a].Edge].Highway) + RoadRank(Graph.Edges[Out[b].Edge].Highway)) - Dot(Out[a].Dir, Out[b].Dir);
					if (Score > BestScore)
					{
						BestScore = Score;
						MainA = a;
						MainB = b;
					}
				}
			}
			if (MainA < 0)
			{
				continue;
			}
			const RoadEdge& MA = Graph.Edges[Out[MainA].Edge];
			const RoadEdge& MB = Graph.Edges[Out[MainB].Edge];
			// (a tunnel's fork or a bridge's is a junction too: its side roads of the same kind land on it; one kind meeting another
			// is levels meeting, the stacks' job)
			if (MA.bTunnel != MB.bTunnel || MA.bBridge != MB.bBridge)
			{
				continue;
			}
			// (its way across the place: the short roads inside it from where one of its arms leaves to where the other does)
			std::vector<int32_t> Path;
			if (OutNode[MainA] != OutNode[MainB])
			{
				std::vector<int32_t> Via(NumNodes, -2);
				std::vector<int32_t> Queue{ OutNode[MainA] };
				Via[OutNode[MainA]] = -1;
				for (size_t q = 0; q < Queue.size() && Via[OutNode[MainB]] == -2; ++q)
				{
					for (const int32_t E : Inside)
					{
						const RoadEdge& Edge = Graph.Edges[E];
						const int32_t Next = Edge.StartNode == Queue[q] ? Edge.EndNode : Edge.EndNode == Queue[q] ? Edge.StartNode : -1;
						if (Next >= 0 && Via[Next] == -2)
						{
							Via[Next] = E;
							Queue.push_back(Next);
						}
					}
				}
				for (int32_t Node = OutNode[MainB]; Node != OutNode[MainA] && Via[Node] >= 0;)
				{
					Path.push_back(Via[Node]);
					const RoadEdge& Edge = Graph.Edges[Via[Node]];
					Node = Edge.StartNode == Node ? Edge.EndNode : Edge.StartNode;
				}
				std::reverse(Path.begin(), Path.end());
			}
			MainLine M;
			M.Add(std::vector<Vec2>(Out[MainA].P.rbegin(), Out[MainA].P.rend()), std::vector<float>(Out[MainA].H.rbegin(), Out[MainA].H.rend()), MA.HalfWidth);
			int32_t At = OutNode[MainA];
			for (const int32_t E : Path)
			{
				const RoadEdge& Edge = Graph.Edges[E];
				const bool bForward = Edge.StartNode == At;
				M.Add(bForward ? Edge.Points : std::vector<Vec2>(Edge.Points.rbegin(), Edge.Points.rend()),
					bForward ? Edge.Heights : std::vector<float>(Edge.Heights.rbegin(), Edge.Heights.rend()), Edge.HalfWidth);
				At = bForward ? Edge.EndNode : Edge.StartNode;
			}
			M.Add(Out[MainB].P, Out[MainB].H, MB.HalfWidth);
			if (M.P.size() < 2)
			{
				continue;
			}

			// the short roads inside the place, off the main road's way across it: on the platform
			for (const int32_t E : Inside)
			{
				if (std::find(Path.begin(), Path.end(), E) == Path.end() && Graph.Edges[E].Layer == MA.Layer)
				{
					LayInside(Graph.Edges[E], M, St);
				}
			}
			// every other road leaving it lands on it
			for (int32_t s = 0; s < static_cast<int32_t>(Out.size()); ++s)
			{
				if (s == MainA || s == MainB || Out[s].Edge == Out[MainA].Edge || Out[s].Edge == Out[MainB].Edge)
				{
					continue;
				}
				RoadEdge& Side = Graph.Edges[Out[s].Edge];
				if (Side.bTunnel != MA.bTunnel || Side.bBridge != MA.bBridge || Side.bRoundabout || Side.Role == RoadRole::Ring || Side.Layer != MA.Layer)
				{
					continue;
				}
				// (it may change up to its middle when its far end is a junction too, else up to a metre from its end)
				const int32_t FarNode = Out[s].bAtStart ? Side.EndNode : Side.StartNode;
				const double Length = LineLength(Side.Points);
				const double Room = FarNode >= 0 && (Junction[FarNode] || InGroup(FarNode)) ? 0.5 * Length : Length - 100.0;
				LandSide(Side, Out[s].bAtStart, M, Room, St);
			}
		}
		if (Log)
		{
			Log(Format("[Meet] %d junction platforms (%d points drawn as one junction with another); %d side roads land on their main road,"
				" %d short roads inside a junction laid on it (biggest difference %.2f m); left as they were: %d gores, %d over %.0f m apart"
				" (not one level), %d too short; %d landed sharper than comfortable (no room)", St.Groups, St.Grouped, St.Met, St.Inside, St.Worst / 100.0,
				St.Gores, St.Apart, MaxApart / 100.0, St.NoRoom, St.TooSharp));
		}
		return St.Met;
	}
}
