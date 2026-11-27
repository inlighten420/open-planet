// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadSkin.h"
#include "GeoRoads/RoadRoom.h"
#include "GeoRoads/RoadGeometry.h"

#include "clipper2/clipper.h"
#include "CDT.h"

#include <algorithm>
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
		constexpr double EdgeStep = 100.0;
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
		constexpr double SeamPin = 300.0;	// how many times firmer than a road's own hold a cut is held, at the cut itself
		constexpr double StubOverlap = 25.0;
		/** Just above the height field, as the road meshes (RoadMesh.cpp RoadOffset); skirts hang this far, a bridge's less */
		constexpr float RoadOffset = 3.0f;
		constexpr float SkirtDepth = 150.0f;
		constexpr float DeckSkirt = 30.0f;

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

		/** A road's whole footprint: its line swept to its width, and wider where it tapers out to a wider road it carries on
		 *  into (RoadEdge::HalfWidthAt: the drive check and the road meshes use the tapered width; a band of the plain width left
		 *  the check's edge line off the tarmac, on the skirt below it) */
		Clipper2Lib::Paths64 EdgeBand(const RoadEdge& Edge)
		{
			Clipper2Lib::Paths64 Out = Band(Edge.Points, Edge.HalfWidth);
			if (Edge.StartTaper.Length <= 0.0f && Edge.EndTaper.Length <= 0.0f)
			{
				return Out;
			}
			double Length = 0.0;
			for (size_t k = 1; k < Edge.Points.size(); ++k)
			{
				Length += georoads::Distance(Edge.Points[k - 1], Edge.Points[k]);
			}
			// (where it is wider than its plain width: short pieces every TaperStep, each swept to the wider of its ends)
			constexpr double TaperStep = 100.0;
			double Walked = 0.0;
			for (size_t k = 0; k + 1 < Edge.Points.size(); ++k)
			{
				const Vec2 A = Edge.Points[k], B = Edge.Points[k + 1];
				const double L = georoads::Distance(A, B);
				const int32_t Steps = std::max(1, int32_t(std::ceil(L / TaperStep)));
				for (int32_t j = 0; j < Steps; ++j)
				{
					const double S0 = Walked + L * j / Steps, S1 = Walked + L * (j + 1) / Steps;
					const double Half = std::max(Edge.HalfWidthAt(S0, Length), Edge.HalfWidthAt(S1, Length));
					if (Half > Edge.HalfWidth + 1.0)
					{
						const Vec2 P0 = A + (B - A) * (double(j) / Steps), P1 = A + (B - A) * (double(j + 1) / Steps);
						const Clipper2Lib::Paths64 Piece = Band({ P0, P1 }, Half);
						Out.insert(Out.end(), Piece.begin(), Piece.end());
					}
				}
				Walked += L;
			}
			return Clipper2Lib::Union(Out, Clipper2Lib::FillRule::NonZero);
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
					for (Clipper2Lib::Path64& P : Band(FromEnd(Edge, bStart, Widest + 3.0 * Radius), Edge.HalfWidth))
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
		for (const georoads::RoadNode& Node : Graph.Nodes)
		{
			for (size_t a = 0; a < Node.Edges.size(); ++a)
			{
				for (size_t b = a + 1; b < Node.Edges.size(); ++b)
				{
					if (Kind(Node.Edges[a]) != Kind(Node.Edges[b]))
					{
						continue;
					}
					int32_t RA = Find(Node.Edges[a]), RB = Find(Node.Edges[b]);
					if (RA == RB)
					{
						continue;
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
						continue;
					}
					Parent[size_t(RA)] = RB;
					Members[size_t(RB)].insert(Members[size_t(RB)].end(), Members[size_t(RA)].begin(), Members[size_t(RA)].end());
					Members[size_t(RA)].clear();
				}
			}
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
			int32_t Gaps = 0, Corners = 0, Triangles = 0, Slits = 0, Rounds = 0;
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
