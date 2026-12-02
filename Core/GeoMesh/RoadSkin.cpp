// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadSkin.h"
#include "GeoRoads/RoadRoom.h"
#include "GeoRoads/RoadGeometry.h"

#include "clipper2/clipper.h"
#include "CDT.h"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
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
		/** Curves in the outline (a bend's outside, a rounded corner) are drawn to within this of the true arc (cm). At a quarter
		 *  of a millimetre a 12 m kerb radius took 490 points a circle, and rounding the gaps and corners was most of the build */
		constexpr double ArcTolerance = 1.0;
		/** A road's line for its outline: points that lie within this of the straight line between their neighbours add nothing
		 *  from above (cm). A road laid onto its junctions has a point every metre along straight runs, for its heights */
		constexpr double PlanTolerance = 1.0;

		/** Roads closer than this (cm) are paved between (RoadMesh.cpp MaxGap); paving between roads (a gap, a junction's
		 *  corner) only where it's no steeper than MaxFillSlope across from one road's edge to the other's: else it's a wall */
		constexpr double MaxGap = 300.0;
		constexpr double MaxFillSlope = 0.2;
		/** Roads further apart in height than this where they touch get a slit between them, this wide (cm), sampled every
		 *  SlitStep along each road's edges */
		constexpr float MaxGapRise = float(georoads::room::OneSurface);
		constexpr double SlitHalfWidth = 5.0;
		constexpr double SlitStep = 100.0;
		/** Roads whose footprints overlap at heights further apart than this (cm) are stacked: never one level. Sampled
		 *  every StackStep along each road */
		constexpr float StackRise = 150.0f;
		constexpr double StackStep = 200.0;

		/** The mesh: its outline cut every EdgeStep, a grid every GridStep inside, kept GridMargin off the outline (cm) */
		constexpr double EdgeStep = 200.0;
		constexpr double GridStep = 200.0;
		constexpr double GridMargin = 50.0;

		/** Heights: a road's height fades out of the blend over Reach past its edge; roads within SameHeight of the nearest
		 *  road's height there blend fully, fading out by SameHeightFade (another level close by: a hairpin's other arm) */
		constexpr double Reach = 600.0;
		constexpr float SameHeight = 50.0f;
		constexpr float SameHeightFade = 150.0f;
		/** A junction's plate (GeoRoads/RoadPlates.h) is the surface up to each road's mouth; past it the plate fades out of the
		 *  road's own surface over this (cm) */
		// (5 m, measured 2026-11-21. Monaco's jolts at 1.5 / 3 / 5 / 10 / 15 m: 98 / 103 / 102 / 108 / 115; Cape Town's at 3 / 5 m:
		// 165 / 149, its leaning 52 / 26. Not where the small bumps at junctions come from)
		constexpr double PlateFade = 500.0;
		/** A junction is one piece of tarmac, whatever meets there: a road of another kind (a tunnel or a bridge meeting roads in
		 *  the open) belongs to the junction's sheet from the junction out to where its tarmac is clear of the other roads' and
		 *  StubMargin on, at least StubLeast and at most StubMost; its own sheet starts there. Either side of that cut the sheets
		 *  are held to the road across its whole width for SeamHold (cm) */
		constexpr double StubMargin = 100.0, StubLeast = 300.0, StubMost = 1500.0;
		constexpr double SeamHold = 200.0;
		/** From this far before a cut (cm) a road is held level across its whole width more and more firmly, up to as firmly at
		 *  the cut as along its middle. Free at its edges until SeamHold from the cut, a narrow road leaning 7 cm over to suit
		 *  its junction was brought level in a metre and a half: a 3 cm jolt under each wheel, where its ribbon starts */
		constexpr double SeamLead = 600.0;
		constexpr double SeamPin = 300.0;	// how many times firmer than a road's own hold a cut is held, at the cut itself
		constexpr double StubOverlap = 25.0;
		/** Just above the height field, as the road meshes (RoadMesh.cpp RoadOffset); skirts hang this far, a bridge's less */
		constexpr float RoadOffset = 3.0f;
		constexpr float SkirtDepth = 150.0f;
		constexpr float DeckSkirt = 30.0f;

		/** A plain stretch of road (nothing else near it: no junction, no road alongside, no plate, no taper) is not meshed and
		 *  solved with the rest: it is a ribbon, its two edges at the road's own height, straight from the plan. The sheet round each
		 *  junction ends RibbonMargin past everything that shapes it; a stretch shorter than RibbonLeast stays in the sheet; a
		 *  ribbon's cross-sections are left out where the road is straight and evenly sloped within RibbonPlan / RibbonRise, at
		 *  most RibbonStep apart; a corner in the road's line sharper than RibbonTurn (its cosine) stays in the sheet (cm) */
		constexpr double RibbonMargin = 100.0, RibbonLeast = 1500.0, RibbonSample = 200.0;
		constexpr double RibbonPlan = 1.0, RibbonRise = 0.2, RibbonStep = 2000.0;
		/** A ribbon's heights along it are the road's own, its changes of slope eased over twice RibbonEase (cm), as the sheet's
		 *  solve eases them (the plan has a height every 10 m, straight between: a 7% change of slope at one of them is a 3 cm
		 *  jolt under a wheel), sampled every RibbonFine; not at all at its ends, where it meets the sheet */
		constexpr double RibbonEase = 150.0, RibbonFine = 50.0;
		constexpr double RibbonTurn = 0.94;
		constexpr double RibbonOwnArm = 3000.0;

		/** Segments for finding the roads near a point (cm) */
		constexpr double Cell = 2000.0;

		float ClassWeight(const std::string& Highway)
		{
			if (georoads::StartsWith(Highway, "motorway")) { return 9.0f; }
			if (Highway == "trunk" || Highway == "trunk_link") { return 8.0f; }
			if (Highway == "primary" || Highway == "primary_link") { return 7.0f; }
			if (Highway == "secondary" || Highway == "secondary_link") { return 6.0f; }
			if (Highway == "tertiary" || Highway == "tertiary_link") { return 5.0f; }
			if (Highway == "residential" || Highway == "unclassified") { return 3.0f; }
			return 2.0f;
		}

		Clipper2Lib::Path64 ToPath(const std::vector<Vec2>& Points)
		{
			Clipper2Lib::Path64 Path;
			Path.reserve(Points.size());
			for (const Vec2& P : Points)
			{
				Path.emplace_back(int64_t(std::llround(P.X * Scale)), int64_t(std::llround(P.Y * Scale)));
			}
			return Path;
		}

		Clipper2Lib::Paths64 Disk(const Vec2& Centre, double Radius)
		{
			std::vector<Vec2> Ring;
			constexpr int32_t Sides = 48;
			for (int32_t i = 0; i < Sides; ++i)
			{
				const double A = 2.0 * geoground::Pi * i / Sides;
				Ring.push_back(Centre + Vec2(std::cos(A), std::sin(A)) * Radius);
			}
			return { ToPath(Ring) };
		}

		/** A line as seen from above: without the points that lie on the straight line between the ones kept (within PlanTolerance) */
		std::vector<Vec2> PlanLine(const std::vector<Vec2>& Line)
		{
			if (Line.size() < 3)
			{
				return Line;
			}
			std::vector<Vec2> Out{ Line[0] };
			size_t Kept = 0;
			for (size_t i = 1; i + 1 < Line.size(); ++i)
			{
				// (dropping i: every point left out since the last one kept must stay on the line from it to i + 1)
				const Vec2 A = Line[Kept], AB = Line[i + 1] - Line[Kept];
				const double L = AB.Size();
				bool bStraight = L > 1e-6;
				for (size_t k = Kept + 1; k <= i && bStraight; ++k)
				{
					const Vec2 AP = Line[k] - A;
					const double Along = georoads::Dot(AP, AB) / L;
					bStraight = std::fabs(AP.X * AB.Y - AP.Y * AB.X) / L <= PlanTolerance && Along >= 0.0 && Along <= L;
				}
				if (!bStraight)
				{
					Out.push_back(Line[i]);
					Kept = i;
				}
			}
			Out.push_back(Line.back());
			return Out;
		}

		/** A road's line swept to its width (flat at its ends, round at its bends) */
		Clipper2Lib::Paths64 Band(const std::vector<Vec2>& Line, double HalfWidth)
		{
			Clipper2Lib::ClipperOffset Offset(2.0, ArcTolerance * Scale);
			Offset.AddPath(ToPath(PlanLine(Line)), Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Butt);
			Clipper2Lib::Paths64 Out;
			Offset.Execute(HalfWidth * Scale, Out);
			return Out;
		}

		/** A road's whole footprint: its line swept to its width. Where it tapers (RoadEdge::HalfWidthAt: to a wider or a
		 *  narrower road it carries on into) it is swept in short pieces, each as wide as the road is there, so the tarmac
		 *  narrows with the road as well as widening with it. (Only the widening used to be cut: a road easing down to a
		 *  narrower one kept its full width to its last metre and stepped in there, its edge line left well inside the tarmac.) */
		Clipper2Lib::Paths64 EdgeBand(const RoadEdge& Edge)
		{
			if (Edge.StartTaper.Length <= 0.0f && Edge.EndTaper.Length <= 0.0f)
			{
				return Band(Edge.Points, Edge.HalfWidth);
			}
			std::vector<double> Along(Edge.Points.size(), 0.0);
			for (size_t k = 1; k < Edge.Points.size(); ++k)
			{
				Along[k] = Along[k - 1] + georoads::Distance(Edge.Points[k - 1], Edge.Points[k]);
			}
			const double Length = Along.back();
			// the road's line from From to To along it
			auto Stretch = [&](double From, double To)
			{
				std::vector<Vec2> Line;
				auto At = [&](double S)
				{
					size_t k = 1;
					while (k + 1 < Along.size() && Along[k] < S)
					{
						++k;
					}
					const double Span = Along[k] - Along[k - 1];
					const double W = Span > 1.0e-9 ? std::clamp((S - Along[k - 1]) / Span, 0.0, 1.0) : 0.0;
					return Edge.Points[k - 1] + (Edge.Points[k] - Edge.Points[k - 1]) * W;
				};
				Line.push_back(At(From));
				for (size_t k = 1; k + 1 < Along.size(); ++k)
				{
					if (Along[k] > From + 1.0 && Along[k] < To - 1.0)
					{
						Line.push_back(Edge.Points[k]);
					}
				}
				Line.push_back(At(To));
				return Line;
			};
			const double First = std::clamp(double(Edge.StartTaper.Length), 0.0, Length);
			const double Last = std::clamp(Length - double(Edge.EndTaper.Length), First, Length);
			Clipper2Lib::Paths64 Out;
			if (Last - First > 1.0)
			{
				Out = Band(Stretch(First, Last), Edge.HalfWidth);	// (between its tapers: its plain width)
			}
			// each taper as one shape: the road's two edges walked every metre, as far out as the road is wide there (one outline, a
			// smooth edge; cut into a hundred little bands of stepped widths it took the surface's outline twice as long)
			auto PointAt = [&](double S)
			{
				size_t k = 1;
				while (k + 1 < Along.size() && Along[k] < S)
				{
					++k;
				}
				const double Span = Along[k] - Along[k - 1];
				const double W = Span > 1.0e-9 ? std::clamp((S - Along[k - 1]) / Span, 0.0, 1.0) : 0.0;
				return Edge.Points[k - 1] + (Edge.Points[k] - Edge.Points[k - 1]) * W;
			};
			constexpr double Lap = 20.0;	// (cm onto the plain band, so the two are one surface)
			for (const auto& [From, To] : { std::pair<double, double>(0.0, std::min(First + Lap, Length)), std::pair<double, double>(std::max(Last - Lap, 0.0), Length) })
			{
				if (To - From <= Lap + 1.0)
				{
					continue;
				}
				const int32_t Steps = std::max(1, int32_t(std::ceil((To - From) / 100.0)));
				std::vector<Vec2> Left, Right;
				for (int32_t j = 0; j <= Steps; ++j)
				{
					const double S = From + (To - From) * j / Steps;
					const Vec2 Way = (PointAt(std::min(S + 50.0, Length)) - PointAt(std::max(S - 50.0, 0.0))).Normal();
					const Vec2 Side(-Way.Y, Way.X);
					// (as wide as the road is anywhere within half a step, and 4 cm over: straight from one walked point to the next
					// cuts inside a bend's outer edge by a centimetre or two, and the road's edge line must stay on the tarmac)
					const double Half = std::max({ double(Edge.HalfWidthAt(std::max(S - 50.0, 0.0), Length)), double(Edge.HalfWidthAt(S, Length)),
						double(Edge.HalfWidthAt(std::min(S + 50.0, Length), Length)), 50.0 }) + 4.0;
					const Vec2 P = PointAt(S);
					Left.push_back(P + Side * Half);
					Right.push_back(P - Side * Half);
				}
				Left.insert(Left.end(), Right.rbegin(), Right.rend());
				Out.push_back(ToPath(Left));
			}
			return Clipper2Lib::Union(Out, Clipper2Lib::FillRule::NonZero);
		}

		/** What is left of a taper past a cut Cut cm along it: the road still as wide there as the whole taper made it, easing
		 *  over what is left of its length */
		RoadEdge::Taper TaperBeyond(const RoadEdge::Taper& Whole, double Cut)
		{
			RoadEdge::Taper Left;
			if (Whole.Length <= 0.0f || Cut >= Whole.Length)
			{
				return Left;
			}
			const float X = static_cast<float>(std::max(Cut, 0.0) / Whole.Length);
			const float Keep = 1.0f - X * X * (3.0f - 2.0f * X);	// (as RoadEdge eases it)
			Left.HalfWidth = Whole.HalfWidth * Keep;
			Left.ShoulderLeft = Whole.ShoulderLeft * Keep;
			Left.ShoulderRight = Whole.ShoulderRight * Keep;
			Left.Length = Whole.Length - static_cast<float>(std::max(Cut, 0.0));
			return Left;
		}

		/** A road cut in two Cut cm along its Length: each piece keeps its share of the road's tapers, so the width runs on
		 *  across the cut. (The piece past the cut used to lose the taper: fine while a taper was shorter than the piece at the
		 *  junction, a step in the tarmac once tapers were as long as a real lane drop.) */
		void CarryTapers(const RoadEdge::Taper& WholeStart, const RoadEdge::Taper& WholeEnd, RoadEdge& First, RoadEdge& Second, double Cut, double Length)
		{
			First.StartTaper = WholeStart;
			Second.StartTaper = TaperBeyond(WholeStart, Cut);
			Second.EndTaper = WholeEnd;
			First.EndTaper = TaperBeyond(WholeEnd, Length - Cut);
		}

		Clipper2Lib::Paths64 Grow(const Clipper2Lib::Paths64& Shape, double By)
		{
			return Clipper2Lib::InflatePaths(Shape, By * Scale, Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Polygon, 2.0, ArcTolerance * Scale);
		}

		/** Closing: grown then shrunk, filling corners and gaps narrower than twice By */
		Clipper2Lib::Paths64 Close(const Clipper2Lib::Paths64& Shape, double By)
		{
			return Grow(Grow(Shape, By), -By);
		}

		/** The line of a road from one end to Length along it */
		std::vector<Vec2> FromEnd(const RoadEdge& Edge, bool bStart, double Length)
		{
			std::vector<Vec2> Out;
			const int32_t N = int32_t(Edge.Points.size());
			double Walked = 0.0;
			for (int32_t k = 0; k < N; ++k)
			{
				const Vec2& P = Edge.Points[size_t(bStart ? k : N - 1 - k)];
				if (!Out.empty())
				{
					const double Step = georoads::Distance(Out.back(), P);
					if (Walked + Step >= Length)
					{
						Out.push_back(Out.back() + (P - Out.back()) * ((Length - Walked) / std::max(Step, 1e-6)));
						return Out;
					}
					Walked += Step;
				}
				Out.push_back(P);
			}
			return Out;
		}

		/** The roads of one level, indexed for "which are near this point" */
		struct Field
		{
			const georoads::RoadGraph* Graph = nullptr;
			std::vector<int32_t> Edges;
			struct Segment
			{
				int32_t Edge, Index;
			};
			std::unordered_map<uint64_t, std::vector<Segment>> Grid;
			/** The nodes where a road is cut between two sheets (BuildSkin: a junction is one piece): across such a cut both sheets
			 *  are held to the road's own height over its whole width, so they meet edge to edge */
			const std::vector<uint8_t>* Seams = nullptr;
			/** How far along its road each road's point is (cm) */
			std::unordered_map<int32_t, std::vector<double>> Along;


			void Build(const georoads::RoadGraph& InGraph, const std::vector<int32_t>& InEdges)
			{
				Graph = &InGraph;
				Edges = InEdges;
				for (const int32_t E : Edges)
				{
					const RoadEdge& Edge = Graph->Edges[size_t(E)];
					const double Pad = Edge.HalfWidth + Reach;
					{
						std::vector<double>& S = Along[E];
						S.assign(Edge.Points.size(), 0.0);
						for (size_t i = 1; i < Edge.Points.size(); ++i)
						{
							S[i] = S[i - 1] + georoads::Distance(Edge.Points[i - 1], Edge.Points[i]);
						}
					}
					for (int32_t i = 0; i + 1 < int32_t(Edge.Points.size()); ++i)
					{
						const Vec2 A = Edge.Points[size_t(i)], B = Edge.Points[size_t(i) + 1];
						const int64_t X0 = int64_t(std::floor((std::min(A.X, B.X) - Pad) / Cell)), X1 = int64_t(std::floor((std::max(A.X, B.X) + Pad) / Cell));
						const int64_t Y0 = int64_t(std::floor((std::min(A.Y, B.Y) - Pad) / Cell)), Y1 = int64_t(std::floor((std::max(A.Y, B.Y) + Pad) / Cell));
						for (int64_t X = X0; X <= X1; ++X)
						{
							for (int64_t Y = Y0; Y <= Y1; ++Y)
							{
								Grid[georoads::CellKey(X, Y)].push_back({ E, i });
							}
						}
					}
				}
			}

			/** Each road near P: its distance from P (cm) and its own height at the nearest point of its line */
			struct Near
			{
				int32_t Edge;
				double Distance;
				float Height;
				Vec2 At;	// the nearest point of its line
				int32_t Index;	// the segment that point is on, and how far along it (0 to 1)
				double T;
			};
			void Nearby(const Vec2& P, std::vector<Near>& Out) const
			{
				Out.clear();
				const auto Found = Grid.find(georoads::CellKey(int64_t(std::floor(P.X / Cell)), int64_t(std::floor(P.Y / Cell))));
				if (Found == Grid.end())
				{
					return;
				}
				for (const Segment& S : Found->second)
				{
					const RoadEdge& Edge = Graph->Edges[size_t(S.Edge)];
					const Vec2 A = Edge.Points[size_t(S.Index)], B = Edge.Points[size_t(S.Index) + 1];
					const Vec2 AB = B - A;
					const double L2 = georoads::Dot(AB, AB);
					const double T = L2 > 1e-9 ? std::clamp(georoads::Dot(P - A, AB) / L2, 0.0, 1.0) : 0.0;
					const double D = georoads::Distance(P, A + AB * T);
					const float H = Edge.Heights[size_t(S.Index)] + (Edge.Heights[size_t(S.Index) + 1] - Edge.Heights[size_t(S.Index)]) * float(T);
					auto Same = std::find_if(Out.begin(), Out.end(), [&S](const Near& N) { return N.Edge == S.Edge; });
					if (Same == Out.end())
					{
						Out.push_back({ S.Edge, D, H, A + AB * T, S.Index, T });
					}
					else if (D < Same->Distance)
					{
						Same->Distance = D;
						Same->Height = H;
						Same->At = A + AB * T;
						Same->Index = S.Index;
						Same->T = T;
					}
				}
			}

			/** A road's own other arm near P (a hairpin folds back beside itself): the nearest point of road E's line that is more
			 *  than MinApart along the road from At (cm along it). False when it has none near */
			bool OtherArm(int32_t E, const Vec2& P, double At, double MinApart, Near& Out) const
			{
				const auto Found = Grid.find(georoads::CellKey(int64_t(std::floor(P.X / Cell)), int64_t(std::floor(P.Y / Cell))));
				if (Found == Grid.end())
				{
					return false;
				}
				const RoadEdge& Edge = Graph->Edges[size_t(E)];
				const std::vector<double>& S = Along.find(E)->second;
				bool bFound = false;
				for (const Segment& Seg : Found->second)
				{
					if (Seg.Edge != E)
					{
						continue;
					}
					const Vec2 A = Edge.Points[size_t(Seg.Index)], B = Edge.Points[size_t(Seg.Index) + 1];
					const Vec2 AB = B - A;
					const double L2 = georoads::Dot(AB, AB);
					const double T = L2 > 1e-9 ? std::clamp(georoads::Dot(P - A, AB) / L2, 0.0, 1.0) : 0.0;
					const double Here = S[size_t(Seg.Index)] + (S[size_t(Seg.Index) + 1] - S[size_t(Seg.Index)]) * T;
					if (std::fabs(Here - At) <= MinApart)
					{
						continue;
					}
					const double D = georoads::Distance(P, A + AB * T);
					if (!bFound || D < Out.Distance)
					{
						const float H = Edge.Heights[size_t(Seg.Index)] + (Edge.Heights[size_t(Seg.Index) + 1] - Edge.Heights[size_t(Seg.Index)]) * float(T);
						Out = { E, D, H, A + AB * T, Seg.Index, T };
						bFound = true;
					}
				}
				return bFound;
			}

			/** The one height here (cm), and the road nearest (its owner); false when no road of the level is near */
			bool Height(const Vec2& P, float& OutHeight, int32_t& OutOwner, std::vector<Near>& Scratch, float* OutDesign = nullptr, float* OutHold = nullptr) const
			{
				Nearby(P, Scratch);
				if (Scratch.empty())
				{
					return false;
				}
				const Near* Nearest = &Scratch[0];
				for (const Near& N : Scratch)
				{
					// (nearest to the road's edge, not its middle: where a narrow road meets a wide one, the wide one is "here")
					const double Edge = N.Distance - Graph->Edges[size_t(N.Edge)].HalfWidth;
					const double Best = Nearest->Distance - Graph->Edges[size_t(Nearest->Edge)].HalfWidth;
					if (Edge < Best)
					{
						Nearest = &N;
					}
				}
				const float Level = Nearest->Height;
				double Total = 0.0, Weight = 0.0;
				for (const Near& N : Scratch)
				{
					const RoadEdge& Edge = Graph->Edges[size_t(N.Edge)];
					const double Beyond = std::max(0.0, N.Distance - Edge.HalfWidth) / Reach;
					if (Beyond >= 1.0)
					{
						continue;
					}
					const float Apart = std::fabs(N.Height - Level);
					const double Gate = Apart <= SameHeight ? 1.0 : std::max(0.0, double(SameHeightFade - Apart) / double(SameHeightFade - SameHeight));
					const double W = ClassWeight(Edge.Highway) * (1.0 - Beyond) * (1.0 - Beyond) * (1.0 - Beyond) * Gate;
					Total += W * N.Height;
					Weight += W;
				}
				OutHeight = Weight > 0.0 ? float(Total / Weight) : Level;
				// (for the whole-surface solve: the design height here is the height of the roads this spot lies ON, each held most
				// firmly along its middle and not at all at its edge; off every road (a corner, paving between roads) nothing holds it)
				double DesignTotal = 0.0, DesignWeight = 0.0, Hold = 0.0, AtSeam = 0.0;
				float SeamHeight = 0.0f;
				for (const Near& N : Scratch)
				{
					const RoadEdge& Edge = Graph->Edges[size_t(N.Edge)];
					if (N.Distance >= Edge.HalfWidth)
					{
						continue;
					}
					const float Apart = std::fabs(N.Height - Level);
					const double Gate = Apart <= SameHeight ? 1.0 : std::max(0.0, double(SameHeightFade - Apart) / double(SameHeightFade - SameHeight));
					const double Middle = 1.0 - N.Distance / Edge.HalfWidth;
					const double W = Middle * Middle * Gate;
					DesignTotal += W * ClassWeight(Edge.Highway) * N.Height;
					DesignWeight += W * ClassWeight(Edge.Highway);
					// (held level across its width, let go only over the last quarter to its edge: held by its middle alone, a road
					// alone on a bend going uphill banked over, the smoothest sheet through its middle line being a tilted one)
					double Held = Gate * std::min(1.0, Middle / 0.25);
					if (Seams)
					{
						// (near a cut between two sheets: how near, 1 at the cut to 0 at SeamHold from it)
						const std::vector<double>& S = Along.find(N.Edge)->second;
						const double At = S[size_t(N.Index)] + (S[size_t(N.Index) + 1] - S[size_t(N.Index)]) * N.T;
						const double Near = std::max((*Seams)[size_t(Edge.StartNode)] ? 1.0 - At / SeamHold : 0.0, (*Seams)[size_t(Edge.EndNode)] ? 1.0 - (S.back() - At) / SeamHold : 0.0);
						const double Lead = std::max((*Seams)[size_t(Edge.StartNode)] ? 1.0 - At / SeamLead : 0.0, (*Seams)[size_t(Edge.EndNode)] ? 1.0 - (S.back() - At) / SeamLead : 0.0);
						Held = std::max(Held, Gate * Lead * Lead);
						if (Near > 0.0)
						{
							// (pinned, not merely held: "held" is weighed against smoothness, and with a lower road a few metres
							// off, a roundabout 30 cm down, the junction's sheet was laid 8 to 18 cm under what it was asked at the
							// cut while the road's own sheet, with nothing near, was laid where asked. Pinned at the cut, both sheets
							// meet there and each smooths away from it on its own side)
							Held = Gate * (1.0 + SeamPin * Near);
							if (Near * Gate > AtSeam)
							{
								AtSeam = Near * Gate;
								SeamHeight = N.Height;
							}
						}
					}
					Hold = std::max(Hold, Held);
				}
				float Design = DesignWeight > 0.0 ? float(DesignTotal / DesignWeight) : OutHeight;
				// (at a cut both sheets follow the one road that is cut, across its whole width, and ease back to what the roads round
				// them ask over SeamHold. Held firmly there but each to its own blend of the roads near it, the junction's sheet was
				// still drawn to the road beside it and the road's own sheet was not: a step of 7 to 13 cm under the wheel lines at
				// the cut, most of the jolts at junctions)
				if (AtSeam > 0.0)
				{
					Design += (SeamHeight - Design) * float(AtSeam);
					OutHeight += (SeamHeight - OutHeight) * float(AtSeam);
				}
				OutOwner = Nearest->Edge;
				// a junction's plate is the surface up to the mouth of each road locked onto it, and fades out past it: along the road
				// past its mouth and sideways past its edge, smoothly with the spot, whichever road is nearest (picking by the nearest
				// road made a step wherever that switched from a road on the plate to one off it)
				auto Fade = [](double Past, double Over)
				{
					const double X = std::clamp(Past / Over, 0.0, 1.0);
					return 1.0 - X * X * (3.0 - 2.0 * X);
				};
				// (every plate near has its share; where two reach one spot, a short road with a junction at each end, the surface is
				// their mean by share, and takes the larger share of it. Taking the one with the larger share alone, it switched from
				// one plane to the other part-way along the road, and stepped there)
				double Share = 0.0, Shares = 0.0, OnPlates = 0.0;
				int32_t Seen[4] = { -1, -1, -1, -1 };
				double SeenShare[4] = { 0.0, 0.0, 0.0, 0.0 };
				auto See = [&](int32_t Plate, double Its)
				{
					for (int32_t k = 0; k < 4 && Its > 0.0; ++k)
					{
						if (Seen[k] == Plate || Seen[k] < 0)
						{
							Seen[k] = Plate;
							SeenShare[k] = std::max(SeenShare[k], Its);
							return;
						}
					}
				};
				for (const Near& N : Scratch)
				{
					const RoadEdge& Road = Graph->Edges[size_t(N.Edge)];
					if (Road.PlateAtStart < 0 && Road.PlateAtEnd < 0)
					{
						continue;
					}
					const std::vector<double>& S = Along.find(N.Edge)->second;
					const double At = S[size_t(N.Index)] + (S[size_t(N.Index) + 1] - S[size_t(N.Index)]) * N.T;
					const double Side = Fade(N.Distance - Road.HalfWidth, PlateFade);
					if (Road.PlateAtStart >= 0)
					{
						See(Road.PlateAtStart, Fade(At - Road.MouthAtStart, PlateFade) * Side);
					}
					if (Road.PlateAtEnd >= 0)
					{
						See(Road.PlateAtEnd, Fade(S.back() - At - Road.MouthAtEnd, PlateFade) * Side);
					}
				}
				for (int32_t k = 0; k < 4 && Seen[k] >= 0; ++k)
				{
					const float OnPlate = Graph->Plates[size_t(Seen[k])].HeightAt(P);
					// (only a plate at about this level: never a junction's plane carried onto a road passing over or under it)
					if (std::fabs(OnPlate - OutHeight) < SameHeightFade)
					{
						Share = std::max(Share, SeenShare[k]);
						Shares += SeenShare[k];
						OnPlates += SeenShare[k] * OnPlate;
					}
				}
				if (Shares > 0.0)
				{
					const float OnPlate = float(OnPlates / Shares);
					OutHeight += (OnPlate - OutHeight) * float(Share);
					// (a plate is held across its whole width, not just along the roads' middles)
					Design += (OnPlate - Design) * float(Share);
					Hold = std::max(Hold, Share);
				}
				if (OutDesign)
				{
					*OutDesign = Design;
				}
				if (OutHold)
				{
					*OutHold = float(Hold);
				}
				return true;
			}
		};

		/** One level's outline (step 1) */
		Clipper2Lib::Paths64 Outline(const georoads::RoadGraph& Graph, const std::vector<int32_t>& Edges, const Field& Heights, int32_t& OutGapsPaved, int32_t& OutCorners, int32_t& OutSlits, double* Parts)
		{
			// (Parts: the seconds each part takes: the roads' bands, the gaps, the corners, putting them together, the slits)
			auto Clock = std::chrono::steady_clock::now();
			auto Lap = [&](int32_t Which)
			{
				const auto Now = std::chrono::steady_clock::now();
				Parts[Which] += std::chrono::duration<double>(Now - Clock).count();
				Clock = Now;
			};
			Clipper2Lib::Paths64 Bands;
			for (const int32_t E : Edges)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				for (Clipper2Lib::Path64& P : EdgeBand(Edge))
				{
					Bands.push_back(std::move(P));
				}
			}
			const Clipper2Lib::Paths64 Raw = Clipper2Lib::Union(Bands, Clipper2Lib::FillRule::NonZero);
			Lap(0);

			// paving between roads (a gap, a junction's corner) only where it would be about level across: from each road's
			// edge to the next, no steeper than MaxFillSlope (else it's a wall: a road climbing away beside another)
			std::vector<Field::Near> Scratch;
			auto Level = [&](const Clipper2Lib::Path64& Piece)
			{
				const size_t Step = std::max<size_t>(1, Piece.size() / 24);
				for (size_t k = 0; k < Piece.size(); k += Step)
				{
					const Vec2 P(Piece[k].x / Scale, Piece[k].y / Scale);
					Heights.Nearby(P, Scratch);
					for (size_t a = 0; a < Scratch.size(); ++a)
					{
						const double EdgeA = Scratch[a].Distance - Graph.Edges[size_t(Scratch[a].Edge)].HalfWidth;
						if (EdgeA > MaxGap)
						{
							continue;
						}
						for (size_t b = a + 1; b < Scratch.size(); ++b)
						{
							const double EdgeB = Scratch[b].Distance - Graph.Edges[size_t(Scratch[b].Edge)].HalfWidth;
							if (EdgeB > MaxGap)
							{
								continue;
							}
							const double Run = std::max(100.0, std::max(0.0, EdgeA) + std::max(0.0, EdgeB));
							if (std::fabs(Scratch[a].Height - Scratch[b].Height) > MaxFillSlope * Run)
							{
								return false;
							}
						}
					}
				}
				return true;
			};
			auto KeepLevel = [&](Clipper2Lib::Paths64 Pieces, Clipper2Lib::Paths64& Into)
			{
				int32_t Kept = 0;
				for (Clipper2Lib::Path64& Piece : Pieces)
				{
					if (Clipper2Lib::Area(Piece) > 0.0 && Level(Piece))	// (a hole in a piece goes with it)
					{
						Into.push_back(std::move(Piece));
						++Kept;
					}
				}
				return Kept;
			};

			// gaps narrower than MaxGap
			Clipper2Lib::Paths64 Kept;
			OutGapsPaved += KeepLevel(Clipper2Lib::Difference(Close(Raw, MaxGap * 0.5), Raw, Clipper2Lib::FillRule::NonZero), Kept);

			Lap(1);
			// each junction's corners rounded to its kerb radius, from the roads that meet there alone (so an island between this
			// junction and the next stays an island)
			std::map<int32_t, std::vector<std::pair<int32_t, bool>>> Ends;	// node -> (road, at its start)
			for (const int32_t E : Edges)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				Ends[Edge.StartNode].push_back({ E, true });
				Ends[Edge.EndNode].push_back({ E, false });
			}
			Clipper2Lib::Paths64 Corners;
			for (const auto& [Node, Meeting] : Ends)
			{
				if (Meeting.size() < 2)
				{
					continue;
				}
				double Radius = 0.0, Widest = 0.0;
				for (const auto& [E, bStart] : Meeting)
				{
					Radius = std::max(Radius, KerbRadiusOf(Graph.Edges[size_t(E)].Highway));
					Widest = std::max(Widest, double(Graph.Edges[size_t(E)].HalfWidth));
				}
				if (Radius <= 0.0)
				{
					continue;
				}
				const RoadEdge& First = Graph.Edges[size_t(Meeting[0].first)];
				const Vec2 At = Meeting[0].second ? First.Points.front() : First.Points.back();
				Clipper2Lib::Paths64 Local;
				for (const auto& [E, bStart] : Meeting)
				{
					const RoadEdge& Edge = Graph.Edges[size_t(E)];
					// (each road's end as wide as it is there, its taper with it: at its plain width, a road easing down to a narrower
					// one it carries on into was paved its full width again round the join, a blob wider than the road either side)
					RoadEdge End;
					End.Points = FromEnd(Edge, bStart, Widest + 3.0 * Radius);
					End.HalfWidth = Edge.HalfWidth;
					End.StartTaper = bStart ? Edge.StartTaper : Edge.EndTaper;
					for (Clipper2Lib::Path64& P : EdgeBand(End))
					{
						Local.push_back(std::move(P));
					}
				}
				Local = Clipper2Lib::Union(Local, Clipper2Lib::FillRule::NonZero);
				const Clipper2Lib::Paths64 Rounded = Clipper2Lib::Intersect(Close(Local, Radius), Disk(At, Widest + Radius), Clipper2Lib::FillRule::NonZero);
				Corners.insert(Corners.end(), Rounded.begin(), Rounded.end());
				++OutCorners;
			}

			Lap(2);
			Clipper2Lib::Paths64 All = Raw;
			All.insert(All.end(), Kept.begin(), Kept.end());
			All.insert(All.end(), Corners.begin(), Corners.end());
			Clipper2Lib::Paths64 Shape = Clipper2Lib::Union(All, Clipper2Lib::FillRule::NonZero);

			// where two roads of the level touch, or come within MaxGap, at different heights (a road climbing away beside
			// another): a slit between them, so each keeps its own height and no triangle spans the drop (the skirts hang into
			// it, as the wall that is there)
			Lap(3);
			Clipper2Lib::Paths64 Slits;
			for (const int32_t E : Edges)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				for (const double SideSign : { -1.0, 1.0 })
				{
					std::vector<Vec2> Run;
					auto Finish = [&]()
					{
						if (Run.size() >= 2)
						{
							Clipper2Lib::ClipperOffset Offset(2.0, ArcTolerance * Scale);
							Offset.AddPath(ToPath(Run), Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
							Clipper2Lib::Paths64 Cut;
							Offset.Execute(SlitHalfWidth * Scale, Cut);
							Slits.insert(Slits.end(), Cut.begin(), Cut.end());
						}
						Run.clear();
					};
					for (int32_t i = 0; i + 1 < int32_t(Edge.Points.size()); ++i)
					{
						const Vec2 A = Edge.Points[size_t(i)], B = Edge.Points[size_t(i) + 1];
						const double Length = georoads::Distance(A, B);
						const Vec2 Across = Vec2(-(B - A).Y, (B - A).X).Normal() * SideSign;
						const int32_t Steps = std::max(1, int32_t(std::ceil(Length / SlitStep)));
						for (int32_t k = 0; k < Steps; ++k)
						{
							const double T = double(k) / Steps;
							const Vec2 Centre = A + (B - A) * T;
							const float Own = Edge.Heights[size_t(i)] + (Edge.Heights[size_t(i) + 1] - Edge.Heights[size_t(i)]) * float(T);
							const Vec2 Side = Centre + Across * Edge.HalfWidth;
							Heights.Nearby(Side, Scratch);
							// (two roads locked onto one junction's plate are one surface there, however far apart their middles are in height:
							// on a plate leaning 20% with its hill street a side road's middle stands over 50 cm from the street's, and a slit
							// was cut through the middle of the junction)
							int32_t OnPlate = -1;
							{
								const std::vector<double>& S = Heights.Along.find(E)->second;
								const double At = S[size_t(i)] + Length * T;
								OnPlate = Edge.PlateAtStart >= 0 && At < Edge.MouthAtStart + PlateFade ? Edge.PlateAtStart
									: Edge.PlateAtEnd >= 0 && S.back() - At < Edge.MouthAtEnd + PlateFade ? Edge.PlateAtEnd : -1;
							}
							const Field::Near* Other = nullptr;
							for (const Field::Near& N : Scratch)
							{
								const RoadEdge& O = Graph.Edges[size_t(N.Edge)];
								if (OnPlate >= 0 && (O.PlateAtStart == OnPlate || O.PlateAtEnd == OnPlate))
								{
									continue;
								}
								if (N.Edge != E && N.Distance - O.HalfWidth < MaxGap && std::fabs(N.Height - Own) > MaxGapRise
									&& georoads::Dot(N.At - Centre, Across) > 0.0 && (!Other || N.Distance - O.HalfWidth < Other->Distance - Graph.Edges[size_t(Other->Edge)].HalfWidth))
								{
									Other = &N;
								}
							}
							// (and its own other arm: a hairpin's two arms lie side by side at different heights, two roads as far as
							// the surface goes; without this a sheet was stretched between them, leaning up to 56%)
							Field::Near Arm;
							const double Here = Heights.Along.find(E)->second[size_t(i)] + Length * T;
							if (Heights.OtherArm(E, Side, Here, 2.0 * Edge.HalfWidth + MaxGap, Arm) && Arm.Distance - Edge.HalfWidth < MaxGap
								&& std::fabs(Arm.Height - Own) > MaxGapRise && georoads::Dot(Arm.At - Centre, Across) > 0.0
								&& (!Other || Arm.Distance - Edge.HalfWidth < Other->Distance - Graph.Edges[size_t(Other->Edge)].HalfWidth))
							{
								Other = &Arm;
							}
							if (!Other)
							{
								Finish();
								continue;
							}
							// halfway between this road's edge and the other's
							const RoadEdge& O = Graph.Edges[size_t(Other->Edge)];
							const Vec2 OtherEdge = Other->At + (Side - Other->At).Normal() * O.HalfWidth;
							Run.push_back((Side + OtherEdge) * 0.5);
						}
					}
					Finish();
				}
			}
			Lap(4);
			OutSlits += int32_t(Slits.size());
			if (!Slits.empty())
			{
				Shape = Clipper2Lib::Difference(Shape, Clipper2Lib::Union(Slits, Clipper2Lib::FillRule::NonZero), Clipper2Lib::FillRule::NonZero);
			}
			Clipper2Lib::Paths64 Simple = Clipper2Lib::SimplifyPaths(Shape, 0.5 * Scale);
			Lap(5);
			return Simple;
		}

		/** The outline's points every EdgeStep, its edges, and a grid inside (step 2's input; cm) */
		void Points(const Clipper2Lib::Paths64& Shape, std::vector<CDT::V2d<double>>& OutPoints, std::vector<CDT::Edge>& OutEdges)
		{
			struct Side
			{
				Vec2 A, B;
			};
			std::vector<Side> Sides;
			for (const Clipper2Lib::Path64& Path : Shape)
			{
				if (Path.size() < 3)
				{
					continue;
				}
				const CDT::VertInd First = CDT::VertInd(OutPoints.size());
				for (size_t k = 0; k < Path.size(); ++k)
				{
					const Vec2 A(Path[k].x / Scale, Path[k].y / Scale);
					const Vec2 B(Path[(k + 1) % Path.size()].x / Scale, Path[(k + 1) % Path.size()].y / Scale);
					Sides.push_back({ A, B });
					const int32_t Cuts = std::max(1, int32_t(std::ceil(georoads::Distance(A, B) / EdgeStep)));
					for (int32_t c = 0; c < Cuts; ++c)
					{
						const Vec2 P = A + (B - A) * (double(c) / Cuts);
						OutPoints.push_back({ P.X, P.Y });
					}
				}
				const CDT::VertInd Last = CDT::VertInd(OutPoints.size());
				for (CDT::VertInd v = First; v < Last; ++v)
				{
					OutEdges.emplace_back(v, v + 1 < Last ? v + 1 : First);
				}
			}
			if (Sides.empty())
			{
				return;
			}
			// the grid inside: each row's crossings with the outline (even-odd), points kept GridMargin from them
			double Y0 = 1e30, Y1 = -1e30;
			for (const Side& S : Sides)
			{
				Y0 = std::min({ Y0, S.A.Y, S.B.Y });
				Y1 = std::max({ Y1, S.A.Y, S.B.Y });
			}
			const int64_t Row0 = int64_t(std::ceil(Y0 / GridStep)), Row1 = int64_t(std::floor(Y1 / GridStep));
			std::vector<std::vector<int32_t>> ByRow(size_t(std::max<int64_t>(0, Row1 - Row0 + 1)));
			for (int32_t s = 0; s < int32_t(Sides.size()); ++s)
			{
				const double Lo = std::min(Sides[size_t(s)].A.Y, Sides[size_t(s)].B.Y), Hi = std::max(Sides[size_t(s)].A.Y, Sides[size_t(s)].B.Y);
				for (int64_t R = std::max(Row0, int64_t(std::ceil(Lo / GridStep))); R <= std::min(Row1, int64_t(std::floor(Hi / GridStep))); ++R)
				{
					ByRow[size_t(R - Row0)].push_back(s);
				}
			}
			std::vector<double> Crossings;
			for (int64_t R = Row0; R <= Row1; ++R)
			{
				const double Y = R * GridStep;
				Crossings.clear();
				for (const int32_t s : ByRow[size_t(R - Row0)])
				{
					const Side& S = Sides[size_t(s)];
					if ((S.A.Y <= Y) != (S.B.Y <= Y))
					{
						Crossings.push_back(S.A.X + (Y - S.A.Y) / (S.B.Y - S.A.Y) * (S.B.X - S.A.X));
					}
				}
				std::sort(Crossings.begin(), Crossings.end());
				for (size_t c = 0; c + 1 < Crossings.size(); c += 2)
				{
					for (double X = std::ceil((Crossings[c] + GridMargin) / GridStep) * GridStep; X <= Crossings[c + 1] - GridMargin; X += GridStep)
					{
						OutPoints.push_back({ X, Y });
					}
				}
			}
		}
	}

	namespace
	{
		/**
		 *  The whole-surface solve: every corner of one level's mesh given its height at once. The surface is as smooth as it can be
		 *  everywhere (what is paid for is the kink across each edge between two triangles: the change of slope a wheel crossing it
		 *  feels; a flat tilted surface costs nothing, however steep), held to each road's design height along its middle (Design,
		 *  Hold: 0 to 1) and free at the roads' edges and between roads. Where two roads disagree, the difference is spread smoothly
		 *  over the tarmac between their middles instead of blended over a few metres. Smoothing: the length (cm) below which the
		 *  surface may leave its design to stay smooth. From the blended heights (Corners' Z coming in), by conjugate gradients to a
		 *  fixed accuracy: the same input gives the same surface. Returns the rounds it took.
		 */
		int32_t SolveSurface(const CDT::Triangulation<double>& Mesh, std::vector<Vec3f>& Corners, const std::vector<float>& Design, const std::vector<float>& Hold, double Smoothing)
		{
			const size_t N = Mesh.vertices.size();
			struct Hinge
			{
				uint32_t V[4];
				double A[4];
			};
			std::vector<Hinge> Hinges;
			std::vector<double> Area(N, 0.0);
			std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> Open;	// an edge seen once: its triangle and the corner opposite
			const double Stiff = Smoothing * Smoothing * Smoothing * Smoothing;
			auto Slopes = [&](const CDT::Triangle& T, double G[3][2])
			{
				// (the slope of the flat triangle is the sum of each corner's height times its G; and its doubled, signed area)
				const CDT::V2d<double>& A = Mesh.vertices[T.vertices[0]];
				const CDT::V2d<double>& B = Mesh.vertices[T.vertices[1]];
				const CDT::V2d<double>& C = Mesh.vertices[T.vertices[2]];
				const double Twice = (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);
				const double Inv = std::fabs(Twice) > 1e-9 ? 1.0 / Twice : 0.0;
				G[0][0] = (B.y - C.y) * Inv; G[0][1] = (C.x - B.x) * Inv;
				G[1][0] = (C.y - A.y) * Inv; G[1][1] = (A.x - C.x) * Inv;
				G[2][0] = (A.y - B.y) * Inv; G[2][1] = (B.x - A.x) * Inv;
				return Twice;
			};
			for (uint32_t t = 0; t < uint32_t(Mesh.triangles.size()); ++t)
			{
				const CDT::Triangle& T = Mesh.triangles[t];
				double G[3][2];
				const double TriArea = 0.5 * std::fabs(Slopes(T, G));
				for (int32_t k = 0; k < 3; ++k)
				{
					Area[T.vertices[k]] += TriArea / 3.0;
				}
				for (int32_t k = 0; k < 3; ++k)
				{
					const uint32_t I = T.vertices[(k + 1) % 3], J = T.vertices[(k + 2) % 3];
					const uint64_t Key = (uint64_t(std::min(I, J)) << 32) | std::max(I, J);
					const auto Found = Open.find(Key);
					if (Found == Open.end())
					{
						Open[Key] = { t, uint32_t(k) };
						continue;
					}
					// the edge between this triangle and the one that had it: the kink across it, as a sum over their four corners
					const CDT::Triangle& O = Mesh.triangles[Found->second.first];
					const int32_t OK = int32_t(Found->second.second);
					double GO[3][2];
					const double OtherArea = 0.5 * std::fabs(Slopes(O, GO));
					const double EX = Mesh.vertices[J].x - Mesh.vertices[I].x, EY = Mesh.vertices[J].y - Mesh.vertices[I].y;
					const double Length = std::hypot(EX, EY);
					if (Length < 1e-6 || TriArea + OtherArea < 1.0)
					{
						continue;
					}
					const double NX = -EY / Length, NY = EX / Length;
					Hinge H;
					H.V[0] = I; H.V[1] = J; H.V[2] = T.vertices[k]; H.V[3] = O.vertices[OK];
					H.A[0] = H.A[1] = H.A[2] = H.A[3] = 0.0;
					auto Add = [&](uint32_t Corner, double Value)
					{
						for (int32_t q = 0; q < 4; ++q)
						{
							if (H.V[q] == Corner)
							{
								H.A[q] += Value;
								return;
							}
						}
					};
					// (scaled by the root of its weight, so the energy is the plain square of the sum)
					const double Root = std::sqrt(Stiff * 3.0 * Length * Length / (TriArea + OtherArea));
					for (int32_t q = 0; q < 3; ++q)
					{
						Add(T.vertices[q], Root * (NX * G[q][0] + NY * G[q][1]));
						Add(O.vertices[q], -Root * (NX * GO[q][0] + NY * GO[q][1]));
					}
					Hinges.push_back(H);
					Open.erase(Found);
				}
			}

			// held to its design by Hold, and (barely) to where it started, so a patch nothing holds still has one answer
			constexpr double Barely = 1e-4;
			std::vector<double> Held(N), Diagonal(N), X(N, 0.0), R(N), Z(N), P(N), Q(N), Start(N);
			for (size_t v = 0; v < N; ++v)
			{
				Start[v] = Corners[v].Z - RoadOffset;
				Held[v] = (double(Hold[v]) + Barely) * Area[v];
				Diagonal[v] = Held[v];
			}
			for (const Hinge& H : Hinges)
			{
				for (int32_t q = 0; q < 4; ++q)
				{
					Diagonal[H.V[q]] += H.A[q] * H.A[q];
				}
			}
			auto Apply = [&](const std::vector<double>& In, std::vector<double>& Result)
			{
				for (size_t v = 0; v < N; ++v)
				{
					Result[v] = Held[v] * In[v];
				}
				for (const Hinge& H : Hinges)
				{
					const double Sum = H.A[0] * In[H.V[0]] + H.A[1] * In[H.V[1]] + H.A[2] * In[H.V[2]] + H.A[3] * In[H.V[3]];
					for (int32_t q = 0; q < 4; ++q)
					{
						Result[H.V[q]] += H.A[q] * Sum;
					}
				}
			};
			// (solved as the change from the start: right side = what the design asks, less what the start already costs)
			Apply(Start, Q);
			double First = 0.0;
			for (size_t v = 0; v < N; ++v)
			{
				R[v] = double(Hold[v]) * Area[v] * double(Design[v]) + Barely * Area[v] * Start[v] - Q[v];
				Z[v] = Diagonal[v] > 0.0 ? R[v] / Diagonal[v] : 0.0;
				P[v] = Z[v];
				First += R[v] * Z[v];
			}
			double RZ = First;
			int32_t Rounds = 0;
			// (Cape Town: 600 rounds 27 s and 281 jolts, 150 rounds 8 s and 318 jolts; the blend it starts from has 1740)
			constexpr int32_t MostRounds = 300;
			for (; Rounds < MostRounds && RZ > 1e-8 * First && RZ > 1e-12; ++Rounds)
			{
				Apply(P, Q);
				double PQ = 0.0;
				for (size_t v = 0; v < N; ++v)
				{
					PQ += P[v] * Q[v];
				}
				if (PQ <= 0.0)
				{
					break;
				}
				const double Alpha = RZ / PQ;
				double Next = 0.0;
				for (size_t v = 0; v < N; ++v)
				{
					X[v] += Alpha * P[v];
					R[v] -= Alpha * Q[v];
					Z[v] = Diagonal[v] > 0.0 ? R[v] / Diagonal[v] : 0.0;
					Next += R[v] * Z[v];
				}
				const double Beta = Next / RZ;
				RZ = Next;
				for (size_t v = 0; v < N; ++v)
				{
					P[v] = Z[v] + Beta * P[v];
				}
			}
			for (size_t v = 0; v < N; ++v)
			{
				Corners[v].Z = float(Start[v] + X[v]) + RoadOffset;
			}
			return Rounds;
		}
	}

	void BuildSkin(const RoadGraph& Whole, RoadMeshes& Out, const MeshOptions& Options)
	{
		// --- a junction is one piece of tarmac, whatever meets there (with the new road stack). The sheets are made a level at a
		// time (the roads on the ground, each tunnel, each bridge), and where a tunnel met two roads in the open at one point each
		// level paved the junction its own way: two sheets one over the other, 30 cm apart, a lip under the wheel leaving the tunnel
		// (Bretelle Ostende, the owner's pick). So each road of another kind than its junction's is cut where its tarmac clears the
		// junction: the stub joins the junction's level, the rest keeps its own. Done on a copy of the roads; the triangles' road
		// tags are put back to the whole roads at the end ---
		georoads::RoadGraph Cut = Whole;
		std::vector<int32_t> WholeOf(Cut.Edges.size());
		std::iota(WholeOf.begin(), WholeOf.end(), 0);
		std::vector<uint8_t> Seams(Cut.Nodes.size(), 0);
		int32_t NumStubs = 0;
		auto KindOf = [](const RoadEdge& E) { return E.bBridge ? 1 : E.bTunnel ? 2 : 0; };
		auto SetKind = [](RoadEdge& E, int32_t K) { E.bBridge = K == 1; E.bTunnel = K == 2; };
		auto Fits = [](const RoadEdge& E) { return E.Points.size() >= 2 && E.Heights.size() == E.Points.size() && E.StartNode != E.EndNode; };
		auto Length = [](const std::vector<Vec2>& P)
		{
			double L = 0.0;
			for (size_t k = 1; k < P.size(); ++k)
			{
				L += georoads::Distance(P[k - 1], P[k]);
			}
			return L;
		};
		auto Off = [](const std::vector<Vec2>& Line, const Vec2& Q)
		{
			double Best = 1e30;
			for (size_t k = 0; k + 1 < Line.size(); ++k)
			{
				const Vec2 D = Line[k + 1] - Line[k];
				const double L2 = georoads::Dot(D, D);
				const double T = L2 > 1e-9 ? std::clamp(georoads::Dot(Q - Line[k], D) / L2, 0.0, 1.0) : 0.0;
				Best = std::min(Best, georoads::Distance(Q, Line[k] + D * T));
			}
			return Best;
		};
		const int32_t NumNodes = int32_t(Whole.Nodes.size());
		for (int32_t Node = 0; Node < NumNodes; ++Node)
		{
			struct Arm { int32_t Edge; bool bStart; };
			std::vector<Arm> Arms;
			{
				std::vector<int32_t> Edges = Cut.Nodes[size_t(Node)].Edges;
				std::sort(Edges.begin(), Edges.end());
				Edges.erase(std::unique(Edges.begin(), Edges.end()), Edges.end());
				for (const int32_t E : Edges)
				{
					const RoadEdge& Edge = Cut.Edges[size_t(E)];
					if (Fits(Edge))
					{
						Arms.push_back({ E, Edge.StartNode == Node });
					}
				}
			}
			if (Arms.size() < 2)
			{
				continue;
			}
			// the junction's kind: in the open if any of its roads is, else its widest road's
			int32_t Kind = -1;
			float Widest = -1.0f;
			bool bMixed = false;
			for (const Arm& A : Arms)
			{
				const RoadEdge& Edge = Cut.Edges[size_t(A.Edge)];
				bMixed |= KindOf(Edge) != KindOf(Cut.Edges[size_t(Arms[0].Edge)]);
				if (KindOf(Edge) == 0 ? Kind != 0 : (Kind != 0 && Edge.HalfWidth > Widest))
				{
					Kind = KindOf(Edge);
					Widest = Edge.HalfWidth;
				}
			}
			if (!bMixed)
			{
				continue;
			}
			for (const Arm& A : Arms)
			{
				if (KindOf(Cut.Edges[size_t(A.Edge)]) == Kind)
				{
					continue;
				}
				// how far out its tarmac, edge to edge, is clear of the junction's other roads
				const std::vector<Vec2> Own = FromEnd(Cut.Edges[size_t(A.Edge)], A.bStart, StubMost + 100.0);
				const double Half = Cut.Edges[size_t(A.Edge)].HalfWidth;
				const double Long = Length(Cut.Edges[size_t(A.Edge)].Points);
				double Clear = StubMost;
				double Walked = 0.0;
				for (size_t k = 0; k + 1 < Own.size() && Clear >= StubMost; ++k)
				{
					const Vec2 Along = (Own[k + 1] - Own[k]).Normal(), Side(-Along.Y, Along.X);
					const double Step = georoads::Distance(Own[k], Own[k + 1]);
					for (double T = 0.0; T < Step && Clear >= StubMost; T += 50.0)
					{
						const Vec2 Q = Own[k] + Along * T;
						bool bClear = true;
						for (const Arm& O : Arms)
						{
							if (O.Edge == A.Edge)
							{
								continue;
							}
							const RoadEdge& Other = Cut.Edges[size_t(O.Edge)];
							const std::vector<Vec2> Line = FromEnd(Other, O.bStart, 3000.0);
							for (const Vec2& At : { Q, Q + Side * Half, Q - Side * Half })
							{
								bClear &= Off(Line, At) > Other.HalfWidth;
							}
						}
						if (bClear)
						{
							Clear = Walked + T;
						}
					}
					Walked += Step;
				}
				const double Stub = std::clamp(Clear + StubMargin, StubLeast, StubMost);
				++NumStubs;
				if (Long <= Stub + StubLeast)
				{
					SetKind(Cut.Edges[size_t(A.Edge)], Kind);	// (a short road: all of it is the junction's)
					continue;
				}
				// cut: the stub a road of its own (of the junction's kind), from the junction to a new point on the road
				RoadEdge Rest = Cut.Edges[size_t(A.Edge)];
				const RoadEdge::Taper WholeStart = Rest.StartTaper, WholeEnd = Rest.EndTaper;
				const int32_t N = int32_t(Rest.Points.size());
				std::vector<double> S(size_t(N), 0.0);
				for (int32_t k = 1; k < N; ++k)
				{
					S[size_t(k)] = S[size_t(k) - 1] + georoads::Distance(Rest.Points[size_t(k) - 1], Rest.Points[size_t(k)]);
				}
				const double At = A.bStart ? Stub : S.back() - Stub;
				int32_t k = 0;
				while (k + 2 < N && S[size_t(k) + 1] < At)
				{
					++k;
				}
				const double T = std::clamp((At - S[size_t(k)]) / std::max(1e-6, S[size_t(k) + 1] - S[size_t(k)]), 0.0, 1.0);
				const Vec2 Where = Rest.Points[size_t(k)] + (Rest.Points[size_t(k) + 1] - Rest.Points[size_t(k)]) * T;
				const float Height = Rest.Heights[size_t(k)] + (Rest.Heights[size_t(k) + 1] - Rest.Heights[size_t(k)]) * float(T);
				std::vector<Vec2> FirstP(Rest.Points.begin(), Rest.Points.begin() + k + 1), LastP{ Where };
				std::vector<float> FirstH(Rest.Heights.begin(), Rest.Heights.begin() + k + 1), LastH{ Height };
				FirstP.push_back(Where);
				FirstH.push_back(Height);
				LastP.insert(LastP.end(), Rest.Points.begin() + k + 1, Rest.Points.end());
				LastH.insert(LastH.end(), Rest.Heights.begin() + k + 1, Rest.Heights.end());
				std::vector<Vec2> StubP;
				std::vector<float> StubH;
				// (the stub runs StubOverlap past the cut, under the road's own sheet at the same height: cut square on a bend,
				// the two ends left a wedge of nothing on its outside, a hole at the road's edge)
				{
					const double Past = std::clamp(A.bStart ? At + StubOverlap : At - StubOverlap, 0.0, S.back());
					int32_t j = 0;
					while (j + 2 < N && S[size_t(j) + 1] < Past)
					{
						++j;
					}
					const double U = std::clamp((Past - S[size_t(j)]) / std::max(1e-6, S[size_t(j) + 1] - S[size_t(j)]), 0.0, 1.0);
					const Vec2 Over = Rest.Points[size_t(j)] + (Rest.Points[size_t(j) + 1] - Rest.Points[size_t(j)]) * U;
					const float OverHeight = Rest.Heights[size_t(j)] + (Rest.Heights[size_t(j) + 1] - Rest.Heights[size_t(j)]) * float(U);
					if (A.bStart)
					{
						StubP = FirstP;
						StubH = FirstH;
						StubP.push_back(Over);
						StubH.push_back(OverHeight);
					}
					else
					{
						StubP = { Over };
						StubH = { OverHeight };
						StubP.insert(StubP.end(), LastP.begin(), LastP.end());
						StubH.insert(StubH.end(), LastH.begin(), LastH.end());
					}
				}
				const int32_t NewNode = int32_t(Cut.Nodes.size()), NewEdge = int32_t(Cut.Edges.size());
				RoadEdge Piece = Rest;	// (the stub)
				if (A.bStart)
				{
					Piece.Points = std::move(StubP);
					Piece.Heights = std::move(StubH);
					Piece.EndNode = NewNode;
					Piece.PlateAtEnd = -1;
					Piece.EndTaper = RoadEdge::Taper();
					Rest.Points = std::move(LastP);
					Rest.Heights = std::move(LastH);
					Rest.StartNode = NewNode;
					Rest.PlateAtStart = -1;
					Rest.StartTaper = RoadEdge::Taper();
				}
				else
				{
					Piece.Points = std::move(StubP);
					Piece.Heights = std::move(StubH);
					Piece.StartNode = NewNode;
					Piece.PlateAtStart = -1;
					Piece.StartTaper = RoadEdge::Taper();
					Rest.Points = std::move(FirstP);
					Rest.Heights = std::move(FirstH);
					Rest.EndNode = NewNode;
					Rest.PlateAtEnd = -1;
					Rest.EndTaper = RoadEdge::Taper();
				}
				if (A.bStart)
				{
					CarryTapers(WholeStart, WholeEnd, Piece, Rest, At, S.back());
				}
				else
				{
					CarryTapers(WholeStart, WholeEnd, Rest, Piece, At, S.back());
				}
				SetKind(Piece, Kind);
				georoads::RoadNode Point;
				Point.Position = Where;
				Point.Height = Height;
				Point.Layer = Cut.Nodes[size_t(Node)].Layer;
				Point.Edges = { A.Edge, NewEdge };
				for (int32_t& E : Cut.Nodes[size_t(Node)].Edges)
				{
					E = E == A.Edge ? NewEdge : E;
				}
				Cut.Edges[size_t(A.Edge)] = std::move(Rest);
				Cut.Edges.push_back(std::move(Piece));
				Cut.Nodes.push_back(std::move(Point));
				WholeOf.push_back(WholeOf[size_t(A.Edge)]);
				Seams.push_back(1);
			}
		}
		// --- plain stretches: most of a road's length has nothing near it, and there the sheet is the road's own design from edge
		// to edge. Each such stretch is cut out as a road of its own and made as a ribbon (below, in MakeLevel); what is left is a
		// small sheet round each junction and wherever roads run close, meshed and solved as before, each on its own, side by
		// side. One sheet for a whole city was one piece of work for one processor, ten million triangles of it (Cape Town,
		// 12 km: 86 s a load). GEODRIVE_RIBBONS=0: the one sheet, to measure against ---
		std::vector<uint8_t> Plain(Cut.Edges.size(), 0);
		int32_t NumRibbons = 0;
		double RibbonLength = 0.0, RoadLength = 0.0;
		if (const char* Ribbons = std::getenv("GEODRIVE_RIBBONS"); !Ribbons || std::atoi(Ribbons) != 0)
		{
			const int32_t Before = int32_t(Cut.Edges.size());
			auto KindIndex = [&](int32_t E) { return KindOf(Cut.Edges[size_t(E)]); };
			auto Whole2 = [&](int32_t E) { return Fits(Cut.Edges[size_t(E)]); };
			Field Near[3];
			for (int32_t K = 0; K < 3; ++K)
			{
				std::vector<int32_t> OfKind;
				for (int32_t E = 0; E < Before; ++E)
				{
					if (KindIndex(E) == K && Cut.Edges[size_t(E)].Points.size() >= 2 && Cut.Edges[size_t(E)].Heights.size() == Cut.Edges[size_t(E)].Points.size())
					{
						OfKind.push_back(E);
					}
				}
				Near[K].Build(Cut, OfKind);
			}
			// how far from a junction its sheet reaches along a road: past the corners rounded there, the road's taper and the
			// junction's plate; a loose end has no sheet
			auto Reaches = [&](int32_t E, bool bStart)
			{
				const RoadEdge& Edge = Cut.Edges[size_t(E)];
				const int32_t Node = bStart ? Edge.StartNode : Edge.EndNode;
				double Radius = 0.0, Widest = 0.0;
				int32_t Roads = 0;
				for (const int32_t O : Cut.Nodes[size_t(Node)].Edges)
				{
					Radius = std::max(Radius, KerbRadiusOf(Cut.Edges[size_t(O)].Highway));
					Widest = std::max(Widest, double(Cut.Edges[size_t(O)].HalfWidth));
					++Roads;
				}
				const double Taper = bStart ? Edge.StartTaper.Length : Edge.EndTaper.Length;
				const double Plate = (bStart ? Edge.PlateAtStart : Edge.PlateAtEnd) >= 0 ? double(bStart ? Edge.MouthAtStart : Edge.MouthAtEnd) + PlateFade : 0.0;
				if (Roads < 2 && Taper <= 0.0 && Plate <= 0.0 && !Seams[size_t(Node)])
				{
					return 0.0;
				}
				return std::max({ Widest + Radius, Taper, Plate, StubLeast }) + SeamHold + RibbonMargin;
			};
			std::vector<std::vector<std::pair<double, double>>> Runs(static_cast<size_t>(Before));	// (each road's plain stretches, from and to along it)
			auto FindRuns = [&](int32_t E)
			{
				const RoadEdge& Edge = Cut.Edges[size_t(E)];
				if (!Whole2(E))
				{
					return;
				}
				const Field& Roads = Near[KindIndex(E)];
				const int32_t N = int32_t(Edge.Points.size());
				std::vector<double> S(size_t(N), 0.0);
				for (int32_t k = 1; k < N; ++k)
				{
					S[size_t(k)] = S[size_t(k) - 1] + georoads::Distance(Edge.Points[size_t(k) - 1], Edge.Points[size_t(k)]);
				}
				const double Long = S.back(), From = Reaches(E, true), To = Long - Reaches(E, false);
				if (To - From < RibbonLeast)
				{
					return;
				}
				// (a corner in its line: its outside is drawn round in the sheet, a ribbon would draw it to a point)
				std::vector<double> Corners;
				for (int32_t k = 1; k + 1 < N; ++k)
				{
					const Vec2 A = (Edge.Points[size_t(k)] - Edge.Points[size_t(k) - 1]).Normal(), B = (Edge.Points[size_t(k) + 1] - Edge.Points[size_t(k)]).Normal();
					if (georoads::Dot(A, B) < RibbonTurn)
					{
						Corners.push_back(S[size_t(k)]);
					}
				}
				const double Half = Edge.HalfWidth;
				std::vector<Field::Near> Scratch;
				int32_t k = 0;
				double RunFrom = -1.0, Last = 0.0;
				// (a cut is made where the road's slope is even for RibbonEase twice over either side: there the ribbon's eased
				// heights are the road's own, and it meets the sheet at the same height and the same slope. Cut next to a change
				// of slope, the ribbon's side of it was eased and the sheet's held to the plan: a 3 cm jolt at the join)
				auto Even = [&](double Where, double Step)
				{
					for (int32_t Try = 0; Try < N; ++Try)
					{
						bool bMoved = false;
						for (int32_t v = 1; v + 1 < N && !bMoved; ++v)
						{
							if (std::fabs(S[size_t(v)] - Where) >= 2.0 * RibbonEase)
							{
								continue;
							}
							const double Before = (Edge.Heights[size_t(v)] - Edge.Heights[size_t(v) - 1]) / std::max(1.0, S[size_t(v)] - S[size_t(v) - 1]);
							const double After = (Edge.Heights[size_t(v) + 1] - Edge.Heights[size_t(v)]) / std::max(1.0, S[size_t(v) + 1] - S[size_t(v)]);
							if (std::fabs(After - Before) > 0.002)
							{
								Where = S[size_t(v)] + Step * (2.0 * RibbonEase + 1.0);
								bMoved = true;
							}
						}
						if (!bMoved)
						{
							break;
						}
					}
					return Where;
				};
				auto CloseRun = [&](double End)
				{
					if (RunFrom >= 0.0)
					{
						const double Begin = RunFrom > 1.0 ? Even(RunFrom, 1.0) : RunFrom;
						End = End < Long - 1.0 ? Even(End, -1.0) : End;
						if (End - Begin >= RibbonLeast)
						{
							Runs[size_t(E)].push_back({ Begin, End });
						}
					}
					RunFrom = -1.0;
				};
				const int32_t Samples = std::max(1, int32_t(std::ceil((To - From) / RibbonSample)));
				for (int32_t i = 0; i <= Samples; ++i)
				{
					const double At = From + (To - From) * i / Samples;
					while (k + 2 < N && S[size_t(k) + 1] < At)
					{
						++k;
					}
					const Vec2 A = Edge.Points[size_t(k)], B = Edge.Points[size_t(k) + 1];
					const Vec2 Along = (B - A).Normal(), Side(-Along.Y, Along.X);
					const Vec2 Q = A + (B - A) * std::clamp((At - S[size_t(k)]) / std::max(1e-6, S[size_t(k) + 1] - S[size_t(k)]), 0.0, 1.0);
					bool bClear = true;
					for (const double C : Corners)
					{
						bClear &= std::fabs(C - At) > Half + SeamHold;
					}
					for (const Vec2& P : { Q + Side * Half, Q - Side * Half, Q })
					{
						if (!bClear)
						{
							break;
						}
						Roads.Nearby(P, Scratch);
						for (const Field::Near& Other : Scratch)
						{
							bClear &= Other.Edge == E || Other.Distance > Cut.Edges[size_t(Other.Edge)].HalfWidth + Reach + RibbonMargin;
						}
						Field::Near Arm;
						bClear &= !Roads.OtherArm(E, P, At, RibbonOwnArm, Arm) || Arm.Distance > Half + Reach + RibbonMargin;
					}
					if (bClear)
					{
						RunFrom = RunFrom < 0.0 ? At : RunFrom;
						Last = At;
					}
					else
					{
						// (the sheet takes the road back a little before whatever is near)
						CloseRun(Last - SeamHold);
					}
				}
				CloseRun(Last);
			};
			if (Options.ParallelFor)
			{
				Options.ParallelFor(Before, FindRuns);
			}
			else
			{
				for (int32_t E = 0; E < Before; ++E)
				{
					FindRuns(E);
				}
			}
			// the road from At along it to its end becomes a road of its own; the road keeps its start. Cut inside a piece of its
			// line, never at a point of it, so both ends are square to the same line and meet edge to edge
			auto Split = [&](int32_t E, double At)
			{
				RoadEdge First = Cut.Edges[size_t(E)];
				const int32_t N = int32_t(First.Points.size());
				std::vector<double> S(size_t(N), 0.0);
				for (int32_t k = 1; k < N; ++k)
				{
					S[size_t(k)] = S[size_t(k) - 1] + georoads::Distance(First.Points[size_t(k) - 1], First.Points[size_t(k)]);
				}
				int32_t k = 0;
				while (k + 2 < N && S[size_t(k) + 1] < At)
				{
					++k;
				}
				const double T = std::clamp((At - S[size_t(k)]) / std::max(1e-6, S[size_t(k) + 1] - S[size_t(k)]), 0.05, 0.95);
				const Vec2 Where = First.Points[size_t(k)] + (First.Points[size_t(k) + 1] - First.Points[size_t(k)]) * T;
				const float Height = First.Heights[size_t(k)] + (First.Heights[size_t(k) + 1] - First.Heights[size_t(k)]) * float(T);
				RoadEdge Rest = First;
				Rest.Points.assign(First.Points.begin() + k + 1, First.Points.end());
				Rest.Heights.assign(First.Heights.begin() + k + 1, First.Heights.end());
				Rest.Points.insert(Rest.Points.begin(), Where);
				Rest.Heights.insert(Rest.Heights.begin(), Height);
				First.Points.resize(size_t(k) + 1);
				First.Heights.resize(size_t(k) + 1);
				First.Points.push_back(Where);
				First.Heights.push_back(Height);
				const int32_t NewNode = int32_t(Cut.Nodes.size()), NewEdge = int32_t(Cut.Edges.size());
				for (int32_t& O : Cut.Nodes[size_t(First.EndNode)].Edges)
				{
					O = O == E ? NewEdge : O;
				}
				First.EndNode = NewNode;
				First.PlateAtEnd = -1;
				Rest.StartNode = NewNode;
				Rest.PlateAtStart = -1;
				{
					double FirstLength = 0.0, RestLength = 0.0;
					for (size_t k = 1; k < First.Points.size(); ++k)
					{
						FirstLength += georoads::Distance(First.Points[k - 1], First.Points[k]);
					}
					for (size_t k = 1; k < Rest.Points.size(); ++k)
					{
						RestLength += georoads::Distance(Rest.Points[k - 1], Rest.Points[k]);
					}
					const RoadEdge::Taper WholeStart = Cut.Edges[size_t(E)].StartTaper, WholeEnd = Cut.Edges[size_t(E)].EndTaper;
					CarryTapers(WholeStart, WholeEnd, First, Rest, FirstLength, FirstLength + RestLength);
				}
				georoads::RoadNode Point;
				Point.Position = Where;
				Point.Height = Height;
				Point.Layer = Cut.Nodes[size_t(First.StartNode)].Layer;
				Point.Edges = { E, NewEdge };
				Cut.Edges[size_t(E)] = std::move(First);
				Cut.Edges.push_back(std::move(Rest));
				Cut.Nodes.push_back(std::move(Point));
				WholeOf.push_back(WholeOf[size_t(E)]);
				Seams.push_back(1);
				Plain.push_back(0);
				return NewEdge;
			};
			if (const char* Watch = std::getenv("GEODRIVE_RIBBONWATCH"); Watch && Options.Log)
			{
				for (const char* At = Watch; *At; )
				{
					const int32_t E = std::atoi(At);
					while (*At && *At != ',') { ++At; }
					if (*At == ',') { ++At; }
					if (E < 0 || E >= Before) { continue; }
					const RoadEdge& Edge = Cut.Edges[size_t(E)];
					std::string Text;
					for (const auto& Run : Runs[size_t(E)]) { Text += georoads::Format(" [%.1f to %.1f m]", Run.first / 100.0, Run.second / 100.0); }
					for (const bool bStart : { true, false })
					{
						const int32_t Node = bStart ? Edge.StartNode : Edge.EndNode;
						Text += georoads::Format("; %s node %d at %.0f,%.0f sheet reach %.1f m, roads:", bStart ? "start" : "end", Node, Cut.Nodes[size_t(Node)].Position.X, Cut.Nodes[size_t(Node)].Position.Y, Reaches(E, bStart) / 100.0);
						for (const int32_t O : Cut.Nodes[size_t(Node)].Edges) { Text += georoads::Format(" %d(%s half %.1f kind %d)", O, Cut.Edges[size_t(O)].Highway.c_str(), Cut.Edges[size_t(O)].HalfWidth / 100.0, KindOf(Cut.Edges[size_t(O)])); }
					}
					Options.Log(georoads::Format("[RibbonWatch] road %d %s '%s' kind %d layer %d half %.1f m, %.1f m long, %d points, from %.0f,%.0f to %.0f,%.0f; plain:%s%s", E, Edge.Highway.c_str(), Edge.Name.c_str(), KindOf(Edge), Edge.Layer,
						Edge.HalfWidth / 100.0, Length(Edge.Points) / 100.0, int32_t(Edge.Points.size()), Edge.Points.front().X, Edge.Points.front().Y, Edge.Points.back().X, Edge.Points.back().Y, Runs[size_t(E)].empty() ? " none" : "", Text.c_str()));
				}
			}
			for (int32_t E = 0; E < Before; ++E)
			{
				if (Whole2(E))
				{
					RoadLength += Length(Cut.Edges[size_t(E)].Points);
				}
				if (Runs[size_t(E)].empty())
				{
					continue;
				}
				const double Long = Length(Cut.Edges[size_t(E)].Points);
				// (from the far end back, so the road itself is always the part nearest its start)
				for (size_t r = Runs[size_t(E)].size(); r-- > 0;)
				{
					const double From = Runs[size_t(E)][r].first, To = Runs[size_t(E)][r].second;
					if (To < Long - 1.0)
					{
						Split(E, To);
					}
					const int32_t Tail = To < Long - 1.0 ? int32_t(Cut.Edges.size()) - 1 : -1;
					const int32_t Ribbon = From > 1.0 ? Split(E, From) : E;
					Plain[size_t(Ribbon)] = 1;
					++NumRibbons;
					RibbonLength += To - From;
					// (the sheet either side runs StubOverlap on under the ribbon, at the same height: cut square on a bend, the two
					// ends left a wedge of nothing on its outside, a slit across the road's edge)
					const RoadEdge& Band = Cut.Edges[size_t(Ribbon)];
					for (const bool bAtStart : { true, false })
					{
						const int32_t Sheet = bAtStart ? (Ribbon != E ? E : -1) : Tail;
						if (Sheet < 0)
						{
							continue;
						}
						const std::vector<Vec2> Line = FromEnd(Band, bAtStart, StubOverlap);
						if (Line.size() < 2)
						{
							continue;
						}
						const int32_t Count = int32_t(Band.Points.size());
						// (the height at the end of that line: on the piece of the ribbon it ends on)
						const int32_t Piece = std::min(int32_t(Line.size()) - 2, Count - 2);
						const int32_t A = bAtStart ? Piece : Count - 1 - Piece, B = bAtStart ? Piece + 1 : Count - 2 - Piece;
						const double Step = georoads::Distance(Band.Points[size_t(A)], Band.Points[size_t(B)]);
						const double T = Step > 1e-6 ? georoads::Distance(Band.Points[size_t(A)], Line.back()) / Step : 0.0;
						const float Height = Band.Heights[size_t(A)] + (Band.Heights[size_t(B)] - Band.Heights[size_t(A)]) * float(std::clamp(T, 0.0, 1.0));
						RoadEdge& Under = Cut.Edges[size_t(Sheet)];
						if (bAtStart)
						{
							for (size_t k = 1; k < Line.size(); ++k)
							{
								Under.Points.push_back(Line[k]);
								Under.Heights.push_back(k + 1 < Line.size() ? Band.Heights[k] : Height);
							}
						}
						else
						{
							for (size_t k = 1; k < Line.size(); ++k)
							{
								Under.Points.insert(Under.Points.begin(), Line[k]);
								Under.Heights.insert(Under.Heights.begin(), k + 1 < Line.size() ? Band.Heights[size_t(Count) - 1 - k] : Height);
							}
						}
					}
				}
			}
		}
		const RoadGraph& Graph = Cut;

		// (the whole-surface solve, its smoothing length 1.2 m. Monaco, with
		// the junction plates: 5 m 88.6% drivable, 3 m 89.8%, 2 m 90.6%, 1.2 m 91.0%; the blend 89.2%)
		const double Smoothing = 120.0;
		const auto Start = std::chrono::steady_clock::now();
		const int32_t NumEdges = int32_t(Graph.Edges.size());

		// the levels: roads on the ground joined at their nodes; a bridge's pieces end to end one; a tunnel's one
		std::vector<int32_t> Parent(Graph.Edges.size());
		std::iota(Parent.begin(), Parent.end(), 0);
		auto Find = [&Parent](int32_t i)
		{
			while (Parent[size_t(i)] != i)
			{
				Parent[size_t(i)] = Parent[size_t(Parent[size_t(i)])];
				i = Parent[size_t(i)];
			}
			return i;
		};
		auto Kind = [&Graph](int32_t E) { const RoadEdge& Edge = Graph.Edges[size_t(E)]; return Edge.bBridge ? 1 : Edge.bTunnel ? 2 : 0; };
		auto Usable = [&Graph](int32_t E) { const RoadEdge& Edge = Graph.Edges[size_t(E)]; return Edge.Points.size() >= 2 && Edge.Heights.size() == Edge.Points.size(); };

		// roads lying on top of each other (their footprints overlap) at clearly different heights: tunnels stacked in a
		// rock, a loop ramp over its own road. One skin can't be two heights at one spot, so they never share a level
		std::vector<std::vector<int32_t>> Stacked(Graph.Edges.size());
		int32_t NumStacked = 0;
		// (and roads whose tarmac touches, or nearly, at about one height: one sheet, joined at a node or not. A road that
		// stops in another's tarmac with no junction drawn, two roads side by side: as one sheet for the whole area they were
		// one surface anyway; with a sheet a junction, each was laid on its own, one over the other, a step where they meet)
		std::vector<std::pair<int32_t, int32_t>> Touching;
		for (int32_t K = 0; K < 3; ++K)
		{
			std::vector<int32_t> OfKind;
			for (int32_t E = 0; E < NumEdges; ++E)
			{
				if (Kind(E) == K && Usable(E))
				{
					OfKind.push_back(E);
				}
			}
			Field All;
			All.Build(Graph, OfKind);
			std::vector<Field::Near> Scratch;
			for (const int32_t E : OfKind)
			{
				const RoadEdge& Edge = Graph.Edges[size_t(E)];
				for (int32_t i = 0; i + 1 < int32_t(Edge.Points.size()); ++i)
				{
					const Vec2 A = Edge.Points[size_t(i)], B = Edge.Points[size_t(i) + 1];
					const int32_t Steps = std::max(1, int32_t(std::ceil(georoads::Distance(A, B) / StackStep)));
					for (int32_t k = 0; k <= Steps; ++k)
					{
						const double T = double(k) / Steps;
						const float Own = Edge.Heights[size_t(i)] + (Edge.Heights[size_t(i) + 1] - Edge.Heights[size_t(i)]) * float(T);
						All.Nearby(A + (B - A) * T, Scratch);
						for (const Field::Near& N : Scratch)
						{
							if (N.Edge != E && N.Distance < Edge.HalfWidth + Graph.Edges[size_t(N.Edge)].HalfWidth && std::fabs(N.Height - Own) > StackRise
								&& std::find(Stacked[size_t(E)].begin(), Stacked[size_t(E)].end(), N.Edge) == Stacked[size_t(E)].end())
							{
								Stacked[size_t(E)].push_back(N.Edge);
								Stacked[size_t(N.Edge)].push_back(E);
								++NumStacked;
							}
						}
						if (NumRibbons > 0 && !Plain[size_t(E)])
						{
							const Vec2 Along = (B - A).Normal(), Side(-Along.Y, Along.X);
							for (const Vec2& P : { A + (B - A) * T + Side * double(Edge.HalfWidth), A + (B - A) * T - Side * double(Edge.HalfWidth), A + (B - A) * T })
							{
								All.Nearby(P, Scratch);
								for (const Field::Near& N : Scratch)
								{
									if (N.Edge != E && !Plain[size_t(N.Edge)] && N.Distance < Graph.Edges[size_t(N.Edge)].HalfWidth + Reach && std::fabs(N.Height - Own) <= StackRise
										&& (Touching.empty() || Touching.back() != std::pair<int32_t, int32_t>(E, N.Edge)))
									{
										Touching.push_back({ E, N.Edge });
									}
								}
							}
						}
					}
				}
			}
		}

		// the levels: roads joined at their nodes, of one kind, never two stacked roads in one level
		std::vector<std::vector<int32_t>> Members(Graph.Edges.size());
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			Members[size_t(E)] = { E };
		}
		int32_t NumKeptApart = 0;
		auto Join = [&](int32_t EdgeA, int32_t EdgeB)
		{
			int32_t RA = Find(EdgeA), RB = Find(EdgeB);
			if (RA == RB)
			{
				return;
			}
			if (Members[size_t(RA)].size() > Members[size_t(RB)].size())
			{
				std::swap(RA, RB);
			}
			bool bClash = false;
			for (const int32_t E : Members[size_t(RA)])
			{
				for (const int32_t O : Stacked[size_t(E)])
				{
					bClash |= Find(O) == RB;
				}
			}
			if (bClash)
			{
				++NumKeptApart;
				return;
			}
			Parent[size_t(RA)] = RB;
			Members[size_t(RB)].insert(Members[size_t(RB)].end(), Members[size_t(RA)].begin(), Members[size_t(RA)].end());
			Members[size_t(RA)].clear();
		};
		for (const georoads::RoadNode& Node : Graph.Nodes)
		{
			for (size_t a = 0; a < Node.Edges.size(); ++a)
			{
				for (size_t b = a + 1; b < Node.Edges.size(); ++b)
				{
					if (Kind(Node.Edges[a]) != Kind(Node.Edges[b]) || Plain[size_t(Node.Edges[a])] || Plain[size_t(Node.Edges[b])])
					{
						continue;	// (another kind of road; or a plain stretch, which is a ribbon of its own)
					}
					Join(Node.Edges[a], Node.Edges[b]);
				}
			}
		}
		for (const std::pair<int32_t, int32_t>& Pair : Touching)
		{
			Join(Pair.first, Pair.second);
		}
		std::map<int32_t, std::vector<int32_t>> Levels;
		for (int32_t E = 0; E < NumEdges; ++E)
		{
			const RoadEdge& Edge = Graph.Edges[size_t(E)];
			if (Edge.Points.size() >= 2 && Edge.Heights.size() == Edge.Points.size())
			{
				Levels[Find(E)].push_back(E);
			}
		}
		std::vector<std::vector<int32_t>> LevelList;
		for (auto& Entry : Levels)
		{
			LevelList.push_back(std::move(Entry.second));
		}

		const double LevelsSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
		// each level made on its own (in parallel), then put together
		struct Made
		{
			MeshData Roads[NumSurfaces];
			MeshData Skirts;
			int32_t Gaps = 0, Corners = 0, Triangles = 0, Slits = 0, Rounds = 0, Ribbons = 0;
			double Seconds[4] = {};	// (outline, mesh, heights, solve)
			double Parts[6] = {};
		};
		std::vector<Made> Results(LevelList.size());
		auto MakeLevel = [&](int32_t L)
		{
			const std::vector<int32_t>& Edges = LevelList[size_t(L)];
			Made& R = Results[size_t(L)];
			auto Clock = std::chrono::steady_clock::now();
			auto Lap = [&](int32_t Which)
			{
				const auto Now = std::chrono::steady_clock::now();
				R.Seconds[Which] += std::chrono::duration<double>(Now - Clock).count();
				Clock = Now;
			};
			if (Edges.size() == 1 && Plain[size_t(Edges[0])])
			{
				// a plain stretch: a cross-section wherever its line turns or its slope changes, its two edges at the road's own
				// height there, two triangles between each and the next; a skirt down each side and across each end
				const int32_t E = Edges[0];
				const RoadEdge& Road = Graph.Edges[size_t(E)];
				const int32_t N = int32_t(Road.Points.size());
				std::vector<double> S(size_t(N), 0.0);
				for (int32_t k = 1; k < N; ++k)
				{
					S[size_t(k)] = S[size_t(k) - 1] + georoads::Distance(Road.Points[size_t(k) - 1], Road.Points[size_t(k)]);
				}
				// its line and heights every RibbonFine at most (and at each of its own points), the heights eased: twice the
				// average over RibbonEase either side, less near an end, nothing at it
				const double Long = S.back();
				std::vector<Vec2> Line;
				std::vector<double> At, High;
				for (int32_t k = 0; k + 1 < N; ++k)
				{
					const int32_t Steps = std::max(1, int32_t(std::ceil((S[size_t(k) + 1] - S[size_t(k)]) / RibbonFine)));
					for (int32_t j = 0; j < Steps; ++j)
					{
						const double T = double(j) / Steps;
						Line.push_back(Road.Points[size_t(k)] + (Road.Points[size_t(k) + 1] - Road.Points[size_t(k)]) * T);
						At.push_back(S[size_t(k)] + (S[size_t(k) + 1] - S[size_t(k)]) * T);
						High.push_back(Road.Heights[size_t(k)] + (Road.Heights[size_t(k) + 1] - Road.Heights[size_t(k)]) * T);
					}
				}
				Line.push_back(Road.Points.back());
				At.push_back(Long);
				High.push_back(Road.Heights.back());
				const int32_t Fine = int32_t(Line.size());
				for (int32_t Pass = 0; Pass < 2; ++Pass)
				{
					// (the mean height over a window: the area under the heights, piece by piece, between its two ends)
					std::vector<double> Area(static_cast<size_t>(Fine), 0.0);
					for (int32_t i = 1; i < Fine; ++i)
					{
						Area[size_t(i)] = Area[size_t(i) - 1] + 0.5 * (High[size_t(i)] + High[size_t(i) - 1]) * (At[size_t(i)] - At[size_t(i) - 1]);
					}
					auto AreaTo = [&](double Where)
					{
						const int32_t i = std::clamp(int32_t(std::upper_bound(At.begin(), At.end(), Where) - At.begin()) - 1, 0, Fine - 2);
						const double T = (Where - At[size_t(i)]) / std::max(1e-6, At[size_t(i) + 1] - At[size_t(i)]);
						const double H = High[size_t(i)] + (High[size_t(i) + 1] - High[size_t(i)]) * T;
						return Area[size_t(i)] + 0.5 * (High[size_t(i)] + H) * (Where - At[size_t(i)]);
					};
					std::vector<double> Eased(High);
					for (int32_t i = 1; i + 1 < Fine; ++i)
					{
						const double W = std::min({ RibbonEase, At[size_t(i)], Long - At[size_t(i)] });
						if (W > 1.0)
						{
							Eased[size_t(i)] = (AreaTo(At[size_t(i)] + W) - AreaTo(At[size_t(i)] - W)) / (2.0 * W);
						}
					}
					High = std::move(Eased);
				}
				std::vector<int32_t> Keep{ 0 };
				for (int32_t i = 1; i + 1 < Fine; ++i)
				{
					// (leaving out i: every point left out since the last one kept stays on the line from it to i + 1, from above and in height)
					const int32_t K = Keep.back();
					const Vec2 A = Line[size_t(K)], AB = Line[size_t(i) + 1] - A;
					const double L = AB.Size();
					bool bStraight = L > 1e-6 && At[size_t(i) + 1] - At[size_t(K)] <= RibbonStep;
					for (int32_t k = K + 1; k <= i && bStraight; ++k)
					{
						const Vec2 AP = Line[size_t(k)] - A;
						const double Run = (At[size_t(k)] - At[size_t(K)]) / std::max(1e-6, At[size_t(i) + 1] - At[size_t(K)]);
						const double Straight = High[size_t(K)] + (High[size_t(i) + 1] - High[size_t(K)]) * Run;
						bStraight = std::fabs(AP.X * AB.Y - AP.Y * AB.X) / L <= RibbonPlan && std::fabs(High[size_t(k)] - Straight) <= RibbonRise;
					}
					if (!bStraight)
					{
						Keep.push_back(i);
					}
				}
				Keep.push_back(Fine - 1);
				const int32_t M = int32_t(Keep.size());
				std::vector<Vec3f> Left(static_cast<size_t>(M)), Right(static_cast<size_t>(M));
				for (int32_t m = 0; m < M; ++m)
				{
					const Vec2 P = Line[size_t(Keep[size_t(m)])];
					// (at its two ends square to the road's own line there, as the sheet it meets is cut)
					const Vec2 Onward = m + 1 < M ? (Line[size_t(Keep[size_t(m) + 1])] - P).Normal() : (P - Line[size_t(Fine) - 2]).Normal();
					const Vec2 Back = m == 0 ? (Line[1] - P).Normal() : m + 1 < M ? (P - Line[size_t(Keep[size_t(m) - 1])]).Normal() : Onward;
					const Vec2 Along = m == 0 ? Back : (Back + Onward).Normal();
					// (at a turn the edge is where the two straight edges either side of it meet)
					const double Mitre = 1.0 / std::max(0.5, georoads::Dot(Along, m == 0 ? Back : Onward));
					const Vec2 Side = Vec2(-Along.Y, Along.X) * (double(Road.HalfWidth) * Mitre);
					const float Z = float(High[size_t(Keep[size_t(m)])]) + RoadOffset;
					Left[size_t(m)] = Vec3f(float(P.X + Side.X), float(P.Y + Side.Y), Z);
					Right[size_t(m)] = Vec3f(float(P.X - Side.X), float(P.Y - Side.Y), Z);
				}
				MeshData& Into = R.Roads[std::clamp(int32_t(Road.Kind), 0, NumSurfaces - 1)];
				Into.Tag = E;
				R.Skirts.Tag = E;
				auto UV = [](const Vec3f& P) { return Vec2f{ P.X / 400.0f, P.Y / 400.0f }; };
				auto Face = [&](const Vec3f& A, const Vec3f& B, const Vec3f& C)
				{
					Vec3f Normal = geoground::Cross(B - A, C - A);
					Normal = (Normal.Z < 0.0f ? Normal * -1.0f : Normal).Normal();
					Into.AddTriangle(A, B, C, Normal, UV(A), UV(B), UV(C));
					++R.Triangles;
				};
				const float Depth = Kind(E) == 1 ? DeckSkirt : SkirtDepth;
				auto Skirt = [&](const Vec3f& A, const Vec3f& B)
				{
					// (the road on the left of A to B: the skirt faces right)
					const Vec2 Along(B.X - A.X, B.Y - A.Y);
					if (georoads::Dot(Along, Along) < 1.0)
					{
						return;
					}
					const Vec2 Out2 = Vec2(Along.Y, -Along.X).Normal();
					const Vec3f Outward(float(Out2.X), float(Out2.Y), 0.0f);
					const Vec3f A2(A.X, A.Y, A.Z - Depth), B2(B.X, B.Y, B.Z - Depth);
					R.Skirts.AddTriangle(A, B, B2, Outward, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
					R.Skirts.AddTriangle(A, B2, A2, Outward, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
				};
				for (int32_t m = 0; m + 1 < M; ++m)
				{
					Face(Right[size_t(m)], Right[size_t(m) + 1], Left[size_t(m) + 1]);
					Face(Right[size_t(m)], Left[size_t(m) + 1], Left[size_t(m)]);
					Skirt(Right[size_t(m)], Right[size_t(m) + 1]);
					Skirt(Left[size_t(m) + 1], Left[size_t(m)]);
				}
				Skirt(Left[0], Right[0]);
				Skirt(Right[size_t(M) - 1], Left[size_t(M) - 1]);
				R.Ribbons = 1;
				return;
			}
			Field Heights;
			Heights.Seams = &Seams;
			Heights.Build(Graph, Edges);
			const Clipper2Lib::Paths64 Shape = Outline(Graph, Edges, Heights, R.Gaps, R.Corners, R.Slits, R.Parts);

			Lap(0);
			std::vector<CDT::V2d<double>> Pts;
			std::vector<CDT::Edge> Sides;
			Points(Shape, Pts, Sides);
			if (Pts.size() < 3)
			{
				return;
			}
			CDT::RemoveDuplicatesAndRemapEdges(Pts, Sides);
			CDT::Triangulation<double> Mesh(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::TryResolve, 1.0);
			Mesh.insertVertices(Pts);
			Mesh.insertEdges(Sides);
			Mesh.eraseOuterTrianglesAndHoles();
			Lap(1);

			// step 3: one height per corner, from the level's own roads
			std::vector<Vec3f> Corners(Mesh.vertices.size());
			std::vector<int32_t> Owners(Mesh.vertices.size(), -1);
			std::vector<Field::Near> Scratch;
			std::vector<float> Design(Mesh.vertices.size(), 0.0f), Hold(Mesh.vertices.size(), 0.0f);
			for (size_t v = 0; v < Mesh.vertices.size(); ++v)
			{
				const Vec2 P(Mesh.vertices[v].x, Mesh.vertices[v].y);
				float H = 0.0f;
				int32_t Owner = -1;
				Heights.Height(P, H, Owner, Scratch, &Design[v], &Hold[v]);
				Corners[v] = Vec3f(float(P.X), float(P.Y), H + RoadOffset);
				Owners[v] = Owner;
			}
			Lap(2);
			R.Rounds = SolveSurface(Mesh, Corners, Design, Hold, Smoothing);
			Lap(3);
			// (GEODRIVE_SKINWATCH=<road>: every corner of the mesh on that road, for finding what shapes the surface there)
			if (const char* Watch = std::getenv("GEODRIVE_SKINWATCH"); Watch && Options.Log)
			{
				const int32_t Road = std::atoi(Watch);
				for (size_t v = 0; v < Mesh.vertices.size(); ++v)
				{
					if (Owners[v] < 0 || WholeOf[size_t(Owners[v])] != Road)
					{
						continue;
					}
					const Vec2 P(Mesh.vertices[v].x, Mesh.vertices[v].y);
					Heights.Nearby(P, Scratch);
					std::string Text;
					for (const Field::Near& N : Scratch)
					{
						const RoadEdge& E = Graph.Edges[size_t(N.Edge)];
						const std::vector<double>& S = Heights.Along.find(N.Edge)->second;
						const double At = S[size_t(N.Index)] + (S[size_t(N.Index) + 1] - S[size_t(N.Index)]) * N.T;
						Text += georoads::Format(" [road %d(%d)%s %.0f cm off, %.0f of %.0f cm along, height %.1f, seam %d/%d]", WholeOf[size_t(N.Edge)], N.Edge, N.Distance < E.HalfWidth ? "" : " outside",
							N.Distance, At, S.back(), N.Height, int32_t(Seams[size_t(E.StartNode)]), int32_t(Seams[size_t(E.EndNode)]));
					}
					Options.Log(georoads::Format("[SkinWatch] level of %d roads, corner at %.0f, %.0f: design %.1f held %.2f, laid %.1f:%s", int32_t(Edges.size()), P.X, P.Y, Design[v], Hold[v],
						Corners[v].Z - RoadOffset, Text.c_str()));
				}
			}
			const bool bDeck = Kind(Edges[0]) == 1;
			for (const CDT::Triangle& T : Mesh.triangles)
			{
				const Vec3f& A = Corners[T.vertices[0]];
				const Vec3f& B = Corners[T.vertices[1]];
				const Vec3f& C = Corners[T.vertices[2]];
				// its road: the one nearest its middle
				const Vec2 Mid((A.X + B.X + C.X) / 3.0, (A.Y + B.Y + C.Y) / 3.0);
				float H = 0.0f;
				int32_t Owner = Owners[T.vertices[0]];
				Heights.Height(Mid, H, Owner, Scratch);
				const RoadEdge& Road = Graph.Edges[size_t(std::max(0, Owner))];
				MeshData& Into = R.Roads[std::clamp(int32_t(Road.Kind), 0, NumSurfaces - 1)];
				Into.Tag = Owner;
				Vec3f Normal = geoground::Cross(B - A, C - A);
				Normal = (Normal.Z < 0.0f ? Normal * -1.0f : Normal).Normal();
				auto UV = [](const Vec3f& P) { return Vec2f{ P.X / 400.0f, P.Y / 400.0f }; };
				Into.AddTriangle(A, B, C, Normal, UV(A), UV(B), UV(C));
				++R.Triangles;
			}
			// skirts from the outline (region on the left of each side: outward is to the right)
			for (const CDT::Edge& S : Sides)
			{
				const Vec3f& A = Corners[S.v1()];
				const Vec3f& B = Corners[S.v2()];
				const Vec2 Along(B.X - A.X, B.Y - A.Y);
				if (georoads::Dot(Along, Along) < 1.0)
				{
					continue;
				}
				const Vec2 Out2 = Vec2(Along.Y, -Along.X).Normal();
				const Vec3f Outward(float(Out2.X), float(Out2.Y), 0.0f);
				const float Depth = bDeck ? DeckSkirt : SkirtDepth;
				const Vec3f A2(A.X, A.Y, A.Z - Depth), B2(B.X, B.Y, B.Z - Depth);
				R.Skirts.Tag = Owners[S.v1()];
				R.Skirts.AddTriangle(A, B, B2, Outward, Vec2f{ 0, 0 }, Vec2f{ 1, 0 }, Vec2f{ 1, 1 });
				R.Skirts.AddTriangle(A, B2, A2, Outward, Vec2f{ 0, 0 }, Vec2f{ 1, 1 }, Vec2f{ 0, 1 });
			}
		};
		if (Options.ParallelFor)
		{
			Options.ParallelFor(int32_t(LevelList.size()), MakeLevel);
		}
		else
		{
			for (int32_t L = 0; L < int32_t(LevelList.size()); ++L)
			{
				MakeLevel(L);
			}
		}

		for (MeshData& Mesh : Out.Roads)
		{
			Mesh = MeshData();
		}
		Out.Skirts = MeshData();
		int32_t Gaps = 0, Corners = 0, Triangles = 0, Slits = 0, Rounds = 0;
		double Seconds[4] = {}, Parts[6] = {};
		auto Append = [](MeshData& Into, const MeshData& From)
		{
			const int32_t Base = int32_t(Into.Positions.size());
			Into.Positions.insert(Into.Positions.end(), From.Positions.begin(), From.Positions.end());
			Into.Normals.insert(Into.Normals.end(), From.Normals.begin(), From.Normals.end());
			Into.UVs.insert(Into.UVs.end(), From.UVs.begin(), From.UVs.end());
			Into.Colors.insert(Into.Colors.end(), From.Colors.begin(), From.Colors.end());
			for (const int32_t I : From.Indices)
			{
				Into.Indices.push_back(Base + I);
			}
			Into.Tags.insert(Into.Tags.end(), From.Tags.begin(), From.Tags.end());
		};
		for (const Made& R : Results)
		{
			for (int32_t s = 0; s < NumSurfaces; ++s)
			{
				Append(Out.Roads[s], R.Roads[s]);
			}
			Append(Out.Skirts, R.Skirts);
			Gaps += R.Gaps;
			Corners += R.Corners;
			Triangles += R.Triangles;
			Slits += R.Slits;
			Rounds = std::max(Rounds, R.Rounds);
			for (int32_t k = 0; k < 4; ++k)
			{
				Seconds[k] += R.Seconds[k];
			}
			for (int32_t k = 0; k < 6; ++k)
			{
				Parts[k] += R.Parts[k];
			}
		}
		// (the triangles' road tags back to the whole roads: a stub's are its road's)
		for (int32_t s = 0; s <= NumSurfaces; ++s)
		{
			for (int32_t& Tag : (s < NumSurfaces ? Out.Roads[s] : Out.Skirts).Tags)
			{
				Tag = Tag >= 0 && Tag < int32_t(WholeOf.size()) ? WholeOf[size_t(Tag)] : Tag;
			}
		}
		if (Options.Log)
		{
			int32_t RibbonTriangles = 0;
			for (const Made& R : Results)
			{
				RibbonTriangles += R.Ribbons ? R.Triangles : 0;
			}
			Options.Log(georoads::Format("[Roads] one skin: %d plain stretches made as ribbons (%.1f of %.1f km of road, %d triangles); the sheets round junctions and close roads have the rest",
				NumRibbons, RibbonLength / 100000.0, RoadLength / 100000.0, RibbonTriangles));
			Options.Log(georoads::Format("[Roads] one skin: a junction is one piece: %d roads of another kind than their junction (a tunnel or a bridge meeting the open) joined to its sheet over their first metres", NumStubs));
			Options.Log(georoads::Format("[Roads] one skin, work by step (summed over the levels): outline %.1f s, mesh %.1f s, heights %.1f s, solve %.1f s; levels found in %.1f s",
				Seconds[0], Seconds[1], Seconds[2], Seconds[3], LevelsSeconds));
			Options.Log(georoads::Format("[Roads] one skin, the outline's parts: roads' bands %.1f s, gaps %.1f s, corners %.1f s, together %.1f s, slits %.1f s, cut and tidied %.1f s",
				Parts[0], Parts[1], Parts[2], Parts[3], Parts[4], Parts[5]));
			Options.Log(georoads::Format("[Roads] one skin: %d levels (%d pairs of roads stacked at different heights kept on their own, %d joins at nodes refused for it), %d junctions' corners rounded, %d gaps paved, %d slits where roads touch at different heights, %d triangles, %.2f s%s",
				int32_t(LevelList.size()), NumStacked, NumKeptApart, Corners, Gaps, Slits, Triangles, std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count(),
				georoads::Format("; heights solved over the whole surface (smoothing %.1f m, %d rounds on the biggest level)", Smoothing / 100.0, Rounds).c_str()));
		}
	}
}
