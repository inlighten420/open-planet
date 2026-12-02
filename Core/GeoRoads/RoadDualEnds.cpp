// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadDualEnds.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace georoads
{
	namespace
	{
		constexpr double Reach = 4000.0;	// cm: the halves meet again within this of the dual road's end, or it is a real parting

		double LengthOf(const RoadEdge& Edge)
		{
			double Length = 0.0;
			for (size_t i = 0; i + 1 < Edge.Points.size(); ++i)
			{
				Length += Distance(Edge.Points[i], Edge.Points[i + 1]);
			}
			return Length;
		}

		/** One half's way on from the dual road's end: its pieces (through junctions of two roads only) and where it gets to */
		struct Half
		{
			std::vector<int32_t> Edges, Between;
			int32_t To = -1;
			double Length = 0.0;
			bool bGood = false;
		};

		Half Follow(const RoadGraph& Graph, int32_t From, int32_t First)
		{
			Half H;
			int32_t Edge = First, Node = From;
			for (int32_t Guard = 0; Guard < 16; ++Guard)
			{
				const RoadEdge& Road = Graph.Edges[Edge];
				if (!Road.bOneway || Road.bRoundabout || Road.StartNode == Road.EndNode)
				{
					return H;
				}
				H.Edges.push_back(Edge);
				H.Length += LengthOf(Road);
				Node = Road.StartNode == Node ? Road.EndNode : Road.StartNode;
				if (H.Length > Reach)
				{
					return H;
				}
				const RoadNode& Next = Graph.Nodes[Node];
				if (Next.Edges.size() != 2)
				{
					H.To = Node;
					H.bGood = true;
					return H;
				}
				H.Between.push_back(Node);
				Edge = Next.Edges[0] == Edge ? Next.Edges[1] : Next.Edges[0];
			}
			return H;
		}
	}

	int32_t JoinDualEnds(RoadGraph& Graph, const LogFn& Log)
	{
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size()), NumEdges = static_cast<int32_t>(Graph.Edges.size());
		std::vector<uint8_t> DropEdge(NumEdges, 0), DropNode(NumNodes, 0);
		int32_t Joined = 0;
		double Longest = 0.0;
		for (int32_t End = 0; End < NumNodes; ++End)
		{
			const RoadNode& Node = Graph.Nodes[End];
			if (Node.Edges.size() != 3 || DropNode[End])
			{
				continue;
			}
			// the dual road (two-way, with a median) and its two halves (one-way)
			int32_t Dual = -1, Legs[2] = { -1, -1 }, NumLegs = 0;
			bool bPlain = true;
			for (const int32_t Edge : Node.Edges)
			{
				const RoadEdge& Road = Graph.Edges[Edge];
				bPlain = bPlain && !DropEdge[Edge];
				if (!Road.bOneway && Road.Median > 0.0f && Dual < 0)
				{
					Dual = Edge;
				}
				else if (Road.bOneway && NumLegs < 2)
				{
					Legs[NumLegs++] = Edge;
				}
				else
				{
					bPlain = false;
				}
			}
			if (!bPlain || Dual < 0 || NumLegs != 2 || Graph.Edges[Dual].StartNode == Graph.Edges[Dual].EndNode)
			{
				continue;
			}
			const Half A = Follow(Graph, End, Legs[0]), B = Follow(Graph, End, Legs[1]);
			if (!A.bGood || !B.bGood || A.To != B.To || A.To == End || DropNode[A.To])
			{
				continue;
			}
			// where they meet again: the two halves and ONE two-way road carrying on (anything else there is another recipe's)
			const RoadNode& Meet = Graph.Nodes[A.To];
			int32_t On = -1;
			bool bOnly = Meet.Edges.size() == 3;
			for (const int32_t Edge : Meet.Edges)
			{
				if (Edge == A.Edges.back() || Edge == B.Edges.back())
				{
					continue;
				}
				bOnly = bOnly && On < 0 && !Graph.Edges[Edge].bOneway && !Graph.Edges[Edge].bRoundabout && Edge != Dual && !DropEdge[Edge];
				On = Edge;
			}
			if (!bOnly || On < 0 || A.Edges.back() == B.Edges.back())
			{
				continue;
			}
			bool bFree = true;
			for (const Half* H : { &A, &B })
			{
				for (const int32_t Edge : H->Edges)
				{
					bFree = bFree && !DropEdge[Edge];
				}
			}
			if (!bFree)
			{
				continue;
			}

			// the stubs out; the dual road on to the junction, its end there left for the tapers to shape
			RoadEdge& Road = Graph.Edges[Dual];
			const Vec2 At = Graph.Nodes[A.To].Position;
			if (Road.StartNode == End)
			{
				Road.Points.insert(Road.Points.begin(), At);
				Road.StartNode = A.To;
				Road.StartTaper = RoadEdge::Taper();
			}
			else
			{
				Road.Points.push_back(At);
				Road.EndNode = A.To;
				Road.EndTaper = RoadEdge::Taper();
			}
			for (const Half* H : { &A, &B })
			{
				for (const int32_t Edge : H->Edges)
				{
					DropEdge[Edge] = 1;
				}
				for (const int32_t Between : H->Between)
				{
					DropNode[Between] = 1;
				}
			}
			DropNode[End] = 1;
			Graph.Nodes[A.To].Edges = { On, Dual };
			Longest = std::max({ Longest, A.Length, B.Length });
			++Joined;
		}
		if (Joined > 0)
		{
			// the roads and junctions left, renumbered
			std::vector<int32_t> NewNode(NumNodes, -1), NewEdge(NumEdges, -1);
			std::vector<RoadNode> Nodes;
			std::vector<RoadEdge> Edges;
			for (int32_t n = 0; n < NumNodes; ++n)
			{
				if (!DropNode[n])
				{
					NewNode[n] = static_cast<int32_t>(Nodes.size());
					Nodes.push_back(std::move(Graph.Nodes[n]));
				}
			}
			for (int32_t e = 0; e < NumEdges; ++e)
			{
				if (!DropEdge[e])
				{
					NewEdge[e] = static_cast<int32_t>(Edges.size());
					Edges.push_back(std::move(Graph.Edges[e]));
					Edges.back().StartNode = NewNode[Edges.back().StartNode];
					Edges.back().EndNode = NewNode[Edges.back().EndNode];
				}
			}
			for (RoadNode& Node : Nodes)
			{
				std::vector<int32_t> Kept;
				for (const int32_t Edge : Node.Edges)
				{
					if (NewEdge[Edge] >= 0)
					{
						Kept.push_back(NewEdge[Edge]);
					}
				}
				Node.Edges = std::move(Kept);
			}
			Graph.Nodes = std::move(Nodes);
			Graph.Edges = std::move(Edges);
		}
		if (Log)
		{
			Log(Format("[Merge] %d dual carriageways' ends run on to the junction where their halves met again (stubs up to %.0f m long taken out): one road narrowing there, eased by its speed", Joined, Longest / 100.0));
		}
		return Joined;
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadDualEnds() { return __DATE__ " " __TIME__; }
}
