// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadApart.h"
#include "RoadRoom.h"
#include "RoadGeometry.h"
#include "RoadDesign.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace georoads
{
	namespace
	{
		constexpr double Sample = 100.0;		// cm between the places a road is looked at, and laid
		constexpr double OneSurface = room::OneSurface;		// cm apart in height or less: one surface (the skin's own limit, RoadSkin MaxGapRise)
		constexpr double Clear = room::OverAnother;			// cm apart or more: one passes over the other (RoadStacks MinClearance)
		constexpr double Wall = room::BetweenEdges;			// cm left between the two roads' edges
		constexpr double MaxShift = room::MostSideways;		// cm: the most a road is moved sideways
		constexpr double Along = 0.85;			// the two run along each other when the cosine between their ways is at least this (32 degrees)
		// The shift comes in and goes out at no more than 1 in 6, from EndStay off a road's own end. Monaco, headroom / too tight /
		// jolts (30 / 81 / 122 without): 1 in 10: 19 / 80 / 119; 1 in 6: 16 / 78 / 116. (Let in over 3 m at the ends and moved as far
		// as allowed where that was not enough, the first version: 17 / 115 / 151)
		constexpr double EaseRate = 1.0 / 6.0;
		constexpr int32_t Rounding = 12;		// passes rounding the shift's corners
		constexpr double MinStretch = 300.0;	// cm: a shorter stretch is a corner touching
		constexpr double EndStay = 300.0;		// cm from a road's own end over which it may not move (its junction stays)
		constexpr double Cell = 2000.0;

		struct Line
		{
			std::vector<Vec2> P;
			std::vector<double> S;
			std::vector<float> H;

			double Length() const { return S.back(); }

			size_t SegmentAt(double At) const
			{
				return std::clamp<size_t>(std::upper_bound(S.begin(), S.end(), At) - S.begin(), 1, S.size() - 1) - 1;
			}
			Vec2 Where(double At) const
			{
				const size_t k = SegmentAt(At);
				const double Span = S[k + 1] - S[k];
				return P[k] + (P[k + 1] - P[k]) * (Span > 1.0e-6 ? std::clamp((At - S[k]) / Span, 0.0, 1.0) : 0.0);
			}
			double Height(double At) const
			{
				const size_t k = SegmentAt(At);
				const double Span = S[k + 1] - S[k];
				return H[k] + (H[k + 1] - H[k]) * (Span > 1.0e-6 ? std::clamp((At - S[k]) / Span, 0.0, 1.0) : 0.0);
			}
			/** The way it runs at At, turning smoothly through its corners (over a metre either side) */
			Vec2 Way(double At) const
			{
				return (Where(std::min(Length(), At + 100.0)) - Where(std::max(0.0, At - 100.0))).Normal();
			}
		};


		/** Which of two roads stays where it is: a road in the open before a tunnel, then the bigger class, then the wider */
		int32_t Standing(const RoadEdge& Edge)
		{
			return (Edge.bTunnel ? 0 : 1000) + RoadRank(Edge.Highway) * 100 + static_cast<int32_t>(std::min(99.0f, Edge.HalfWidth / 10.0f));
		}
	}

	int32_t PartRoads(RoadGraph& Graph, const LogFn& Log)
	{
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		auto Fits = [&](const RoadEdge& E) { return E.Points.size() >= 2 && E.Points.size() == E.Heights.size(); };

		std::vector<Line> Lines(NumEdges);
		struct Segment { int32_t Edge, Index; };
		std::unordered_map<uint64_t, std::vector<Segment>> Grid;
		float Widest = 0.0f;
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			Widest = Fits(Graph.Edges[E]) ? std::max(Widest, Graph.Edges[E].HalfWidth) : Widest;
		}
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			const RoadEdge& Edge = Graph.Edges[E];
			if (!Fits(Edge))
			{
				continue;
			}
			Line& L = Lines[E];
			L.P = Edge.Points;
			L.H = Edge.Heights;
			L.S.assign(L.P.size(), 0.0);
			for (size_t i = 1; i < L.P.size(); ++i)
			{
				L.S[i] = L.S[i - 1] + Distance(L.P[i - 1], L.P[i]);
			}
			const double Pad = Edge.HalfWidth + Widest + Wall;
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(L.P.size()); ++i)
			{
				const Vec2 A = L.P[i], B = L.P[i + 1];
				for (int64_t X = int64_t(std::floor((std::min(A.X, B.X) - Pad) / Cell)); X <= int64_t(std::floor((std::max(A.X, B.X) + Pad) / Cell)); ++X)
				{
					for (int64_t Y = int64_t(std::floor((std::min(A.Y, B.Y) - Pad) / Cell)); Y <= int64_t(std::floor((std::max(A.Y, B.Y) + Pad) / Cell)); ++Y)
					{
						Grid[CellKey(X, Y)].push_back({ E, i });
					}
				}
			}
		}

		int32_t Moved = 0, Crossings = 0, TooFar = 0;
		double Most = 0.0, Metres = 0.0;
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			RoadEdge& Edge = Graph.Edges[E];
			if (!Fits(Edge) || Edge.bRoundabout || Edge.Role == RoadRole::Ring)
			{
				continue;
			}
			const Line& Own = Lines[E];	// (every road is judged against the others as the map has them: none depends on the order)
			const double Length = Own.Length();
			const int32_t N = static_cast<int32_t>(std::ceil(Length / Sample)) + 1;
			if (N < 4 || Length < 2.0 * EndStay + MinStretch)
			{
				continue;
			}
			const int32_t Mine = Standing(Edge);

			// --- how far each place must move sideways (to its left: +) to clear a road it lies along at a height that is
			// neither one surface nor one over the other ---
			std::vector<double> Wanted(N, 0.0);
			bool bAny = false, bCrossed = false, bTooFar = false;
			for (int32_t k = 0; k < N; ++k)
			{
				const double At = std::min(Length, k * Sample);
				const Vec2 Q = Own.Where(At);
				const auto Found = Grid.find(CellKey(int64_t(std::floor(Q.X / Cell)), int64_t(std::floor(Q.Y / Cell))));
				if (Found == Grid.end())
				{
					continue;
				}
				const Vec2 Way = Own.Way(At);
				const Vec2 Left(-Way.Y, Way.X);
				const double Here = Own.Height(At);
				for (const Segment& Seg : Found->second)
				{
					if (Seg.Edge == E)
					{
						continue;
					}
					const RoadEdge& Other = Graph.Edges[Seg.Edge];
					const int32_t Theirs = Standing(Other);
					if (Theirs < Mine || (Theirs == Mine && Seg.Edge > E))
					{
						continue;	// (the other one moves for this one)
					}
					const Line& B = Lines[Seg.Edge];
					const Vec2 A0 = B.P[Seg.Index], AB = B.P[Seg.Index + 1] - A0;
					const double L2 = AB.SizeSquared();
					if (L2 < 1.0e-6)
					{
						continue;
					}
					const double Raw = Dot(Q - A0, AB) / L2;
					if ((Seg.Index == 0 && Raw < 0.0) || (Seg.Index + 2 == static_cast<int32_t>(B.P.size()) && Raw > 1.0))
					{
						continue;	// (past the other road's own end: not beside it)
					}
					const double T = std::clamp(Raw, 0.0, 1.0);
					const Vec2 There = A0 + AB * T;
					const double Apart = Distance(Q, There);
					const double Needed = Edge.HalfWidth + Other.HalfWidth + Wall - Apart;
					const double Rise = std::fabs(B.Height(B.S[Seg.Index] + (B.S[Seg.Index + 1] - B.S[Seg.Index]) * T) - Here);
					const room::Space Verdict = room::Between(Apart, Edge.HalfWidth, Other.HalfWidth, Rise);
					if (Verdict != room::Space::Impossible && Verdict != room::Space::OneSpace)
					{
						continue;
					}
					if (std::fabs(Dot(Way, AB.Normal())) < Along)
					{
						bCrossed = true;	// (the two lines cross at this height: no moving sideways parts them)
						continue;
					}
					// away from the other road: to this one's left if the other is on its right
					const double Side = Dot(There - Q, Left) > 0.0 ? -1.0 : 1.0;
					if (std::fabs(Needed) > std::fabs(Wanted[k]))
					{
						Wanted[k] = Side * Needed;
						bAny = true;
					}
				}
			}
			Crossings += bCrossed ? 1 : 0;
			if (!bAny)
			{
				continue;
			}
			// (a stretch shorter than MinStretch is a corner touching: dropped)
			for (int32_t k = 0; k < N;)
			{
				if (Wanted[k] == 0.0)
				{
					++k;
					continue;
				}
				int32_t To = k;
				while (To < N && Wanted[To] != 0.0)
				{
					++To;
				}
				// (and one that could not be cleared within MaxShift is left whole, for the layout: moved as far as allowed and no
				// further, it had the kink and still the overlap: Boulevard du Larvotto's two halves)
				double Furthest = 0.0;
				for (int32_t j = k; j < To; ++j)
				{
					Furthest = std::max(Furthest, std::fabs(Wanted[j]));
				}
				if ((To - k) * Sample < MinStretch || Furthest > MaxShift)
				{
					bTooFar |= Furthest > MaxShift;
					std::fill(Wanted.begin() + k, Wanted.begin() + To, 0.0);
				}
				k = To;
			}

			// --- the shift at each place: at least what is wanted there, coming in and going out no faster than EaseRate, none at
			// the road's own ends, never more than MaxShift; then rounded ---
			std::vector<double> Shift(N, 0.0);
			for (int32_t k = 0; k < N; ++k)
			{
				if (Wanted[k] == 0.0)
				{
					continue;
				}
				const double Size = std::fabs(Wanted[k]);
				const int32_t Reach = static_cast<int32_t>(std::ceil(Size / EaseRate / Sample));
				for (int32_t j = std::max(0, k - Reach); j <= std::min(N - 1, k + Reach); ++j)
				{
					const double Part = Size - EaseRate * std::abs(j - k) * Sample;
					if (Part > std::fabs(Shift[j]))
					{
						Shift[j] = Wanted[k] > 0.0 ? Part : -Part;
					}
				}
			}
			TooFar += bTooFar ? 1 : 0;
			double Biggest = 0.0;
			for (int32_t k = 0; k < N; ++k)
			{
				const double At = std::min(Length, k * Sample);
				const double FromEnd = std::min(At, Length - At);
				// (none within EndStay of an end, its junction; from there it may only grow at the easing rate. Let in over 3 m, a
				// road moved 6 m sideways within 3 m of its fork: a bend no vehicle turns)
				const double Most = EaseRate * std::max(0.0, FromEnd - EndStay);
				Shift[k] = std::clamp(Shift[k], -Most, Most);
			}
			for (int32_t Pass = 0; Pass < Rounding; ++Pass)
			{
				std::vector<double> Round = Shift;
				for (int32_t k = 1; k + 1 < N; ++k)
				{
					Round[k] = 0.25 * Shift[k - 1] + 0.5 * Shift[k] + 0.25 * Shift[k + 1];
				}
				Shift = std::move(Round);
			}
			Shift[0] = Shift[N - 1] = 0.0;
			for (int32_t k = 0; k < N; ++k)
			{
				Biggest = std::max(Biggest, std::fabs(Shift[k]));
			}
			if (Biggest < 5.0)
			{
				continue;
			}

			// --- laid: its own points and one every Sample where it moves, each moved sideways by the shift there, each with the
			// height it had ---
			int32_t Lo = N, Hi = -1;
			for (int32_t k = 0; k < N; ++k)
			{
				if (std::fabs(Shift[k]) > 0.5)
				{
					Lo = std::min(Lo, k);
					Hi = std::max(Hi, k);
					Metres += Sample / 100.0;
				}
			}
			auto ShiftAt = [&](double At)
			{
				const double X = std::clamp(At / Sample, 0.0, static_cast<double>(N - 1));
				const int32_t k = std::min(N - 2, static_cast<int32_t>(X));
				const double A0 = k * Sample, A1 = std::min(Length, (k + 1) * Sample);
				const double T = A1 - A0 > 1.0e-6 ? std::clamp((At - A0) / (A1 - A0), 0.0, 1.0) : 0.0;
				return Shift[k] + (Shift[k + 1] - Shift[k]) * T;
			};
			std::vector<double> At(Own.S.begin(), Own.S.end());
			const size_t Must = At.size();
			for (int32_t k = std::max(0, Lo - 1); k <= std::min(N - 1, Hi + 1); ++k)
			{
				const double Where = std::min(Length, k * Sample);
				bool bClose = false;
				for (size_t m = 0; m < Must && !bClose; ++m)
				{
					bClose = std::fabs(At[m] - Where) < 25.0;
				}
				if (!bClose)
				{
					At.push_back(Where);
				}
			}
			std::sort(At.begin(), At.end());
			std::vector<Vec2> NewP;
			std::vector<float> NewH;
			double Last = -1.0e9;
			for (const double Where : At)
			{
				if (Where - Last < 1.0)
				{
					continue;
				}
				Last = Where;
				const Vec2 Way = Own.Way(Where);
				NewP.push_back(Own.Where(Where) + Vec2(-Way.Y, Way.X) * ShiftAt(Where));
				NewH.push_back(static_cast<float>(Own.Height(Where)));
			}
			if (NewP.size() < 2)
			{
				continue;
			}
			NewP.front() = Edge.Points.front();
			NewP.back() = Edge.Points.back();
			Edge.Points = std::move(NewP);
			Edge.Heights = std::move(NewH);
			Most = std::max(Most, Biggest);
			++Moved;
		}
		if (Log)
		{
			Log(Format("[Apart] apart sideways until apart in height: %d roads moved off a road they lay along at between %.1f and %.1f m apart in height"
				" (%.2f km of them, the most %.1f m sideways); left for the layout: %d roads that would need over %.0f m, %d that cross another at such a height",
				Moved, OneSurface / 100.0, Clear / 100.0, Metres / 1000.0, Most / 100.0, TooFar, MaxShift / 100.0, Crossings));
		}
		return Moved;
	}
}
