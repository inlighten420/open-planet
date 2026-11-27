// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadPlates.h"
#include "RoadDesign.h"
#include "RoadMeet.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <functional>

namespace georoads
{
	namespace
	{
		constexpr double ArmReach = 6000.0;		// cm of each road looked at from the junction
		constexpr double MaxMouth = 2500.0;		// cm: a road still on another's tarmac this far out runs along it (a gore: not this recipe)
		constexpr double MouthMargin = 100.0;	// cm past where its tarmac is clear of the others
		constexpr double MouthScan = 25.0;		// cm steps finding the mouth
		constexpr double FitBeyond = 300.0;		// cm past its mouth that still count for the plate (its slope as it arrives)
		constexpr double MaxAcross = PlateLean;	// the most the plate may lean across the road through it (RoadDesign LandingGrade in town)
		constexpr double MaxTilt = 0.25;		// steeper than this it is no junction plate
		constexpr double MaxOff = 150.0;		// cm: a road this far off the plate inside the area is on another level
		constexpr double MinLanding = 2000.0;	// cm: the shortest landing (RoadDesign LandingLength at town speeds)
		constexpr double MaxLanding = 10000.0;
		constexpr double Lift = 1.0;			// m/s2: the most a landing may lift or drop a car at the road's speed (3 is the drive check's launch; 1 and 3 scored the same)
		constexpr double LandingRate = 0.03;	// the difference eased out at no more than 3 cm a metre on average
		constexpr double Step = 100.0;			// cm between the points laid where the heights change
		constexpr double Ridge = 30.0;			// cm: holds the tilt at none where the roads say nothing about it (all in one line)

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

			/** The way it runs at Along (away from its end) */
			Vec2 Way(double Along) const
			{
				const size_t k = std::clamp<size_t>(std::upper_bound(S.begin(), S.end(), Along) - S.begin(), 1, S.size() - 1);
				return (P[k] - P[k - 1]).Normal();
			}

			/** How far Q is from its line, its first Reach */
			double Distance(const Vec2& Q, double Reach) const
			{
				double Best = 1.0e30;
				for (size_t k = 0; k + 1 < P.size() && S[k] < Reach; ++k)
				{
					const Vec2 D = P[k + 1] - P[k];
					const double L2 = D.SizeSquared();
					const double T = L2 > 1.0e-6 ? std::clamp(Dot(Q - P[k], D) / L2, 0.0, 1.0) : 0.0;
					Best = std::min(Best, georoads::Distance(Q, P[k] + D * T));
				}
				return Best;
			}
		};

		Profile ProfileOf(const RoadEdge& Edge, bool bAtStart)
		{
			Profile Out;
			const int32_t N = static_cast<int32_t>(Edge.Points.size());
			for (int32_t k = 0; k < N; ++k)
			{
				const int32_t i = bAtStart ? k : N - 1 - k;
				Out.S.push_back(k == 0 ? 0.0 : Out.S.back() + Distance(Out.P.back(), Edge.Points[i]));
				Out.P.push_back(Edge.Points[i]);
				Out.H.push_back(Edge.Heights[i]);
			}
			return Out;
		}

		/** One road leaving a junction */
		struct Arm
		{
			int32_t Edge = -1;
			bool bAtStart = true;
			Profile Own;
			Vec2 Dir;
			double Half = 0.0, Weight = 1.0, Mouth = 0.0;
		};

		struct Stats
		{
			int32_t Candidates = 0, Built = 0, Grouped = 0, Locked = 0, Inside = 0, Between = 0;
			int32_t Short = 0, ShortBetween = 0;									// landings shorter than comfortable (laid anyway: a step is worse)
			int32_t Levels = 0, Gores = 0, Apart = 0, Odd = 0;	// junctions left to the older rule
			double Worst = 0.0;
			std::vector<double> Tilts;
		};

		/** A point on a road in the area: where it is (from the plate's origin), its height, how much it counts */
		struct Sample { double X, Y, Z, W; };

		/** The plane nearest the samples, z = Height + Tilt . (x, y), held so that it leans no more across each of the given ways
		 *  (every road meeting the junction) than that way's most. A small ridge holds the tilt at none where the roads say
		 *  nothing about it */
		struct Way { Vec2 Dir; double Most; };
		bool FitPlane(const std::vector<Sample>& Samples, const std::vector<Way>& Ways, double& Height, Vec2& Tilt)
		{
			double W = 0.0, Sx = 0.0, Sy = 0.0, Sz = 0.0;
			for (const Sample& S : Samples)
			{
				W += S.W;
				Sx += S.W * S.X;
				Sy += S.W * S.Y;
				Sz += S.W * S.Z;
			}
			if (W <= 0.0)
			{
				return false;
			}
			// (about the weighted middle: the height and the tilt apart)
			const double Mx = Sx / W, My = Sy / W, Mz = Sz / W;
			double Axx = W * Ridge * Ridge, Axy = 0.0, Ayy = W * Ridge * Ridge, Bx = 0.0, By = 0.0;
			for (const Sample& S : Samples)
			{
				const double X = S.X - Mx, Y = S.Y - My, Z = S.Z - Mz;
				Axx += S.W * X * X;
				Axy += S.W * X * Y;
				Ayy += S.W * Y * Y;
				Bx += S.W * X * Z;
				By += S.W * Y * Z;
			}
			const double Det = Axx * Ayy - Axy * Axy;
			if (std::fabs(Det) < 1.0e-12)
			{
				return false;
			}
			Tilt = Vec2((Bx * Ayy - By * Axy) / Det, (Axx * By - Axy * Bx) / Det);
			// (the lean across each road held within the limit, round and round until all hold)
			for (int32_t Round = 0; Round < 20; ++Round)
			{
				bool bHeld = true;
				for (const Way& W : Ways)
				{
					const Vec2 Across(-W.Dir.Y, W.Dir.X);
					const double Lean = Dot(Tilt, Across);
					if (std::fabs(Lean) > W.Most + 1.0e-6)
					{
						Tilt = Tilt - Across * (Lean - (Lean > 0.0 ? W.Most : -W.Most));
						bHeld = false;
					}
				}
				if (bHeld)
				{
					break;
				}
			}
			Height = Mz - Tilt.X * Mx - Tilt.Y * My;
			return true;
		}

		/** Hermite cubic from (D0, slope M0) to (D1, slope M1) over Length, at T (0 to 1) */
		double Hermite(double T, double D0, double M0, double D1, double M1, double Length)
		{
			const double T2 = T * T, T3 = T2 * T;
			return (2.0 * T3 - 3.0 * T2 + 1.0) * D0 + (T3 - 2.0 * T2 + T) * Length * M0 + (-2.0 * T3 + 3.0 * T2) * D1 + (T3 - T2) * Length * M1;
		}

		/** Where a road meets a plate at one of its ends */
		struct Lock
		{
			int32_t Plate = -1;
			double Mouth = 0.0;
		};

		/** One road laid between its plates: inside a mouth, the plate; between two mouths, a smooth curve from one plate to the
		 *  other; from one mouth with no plate at the far end, the difference eased out over a landing, level with the road's own
		 *  heights before its far end. The road's own shape is kept: only the difference from it is laid. Returns false when a
		 *  landing is shorter than a car takes comfortably at the road's speed (laid anyway: a step is worse) */
		bool LayBetween(RoadEdge& Edge, const std::vector<RoadPlate>& Plates, const Lock& A, const Lock& B, bool bInside, double& Largest)
		{
			const Profile Own = ProfileOf(Edge, true);
			const double L = Own.Length();
			if (L < 1.0)
			{
				return true;
			}
			auto Diff = [&](const Lock& K, double S)
			{
				Vec2 Q;
				double Z;
				Own.At(std::clamp(S, 0.0, L), Q, Z);
				return static_cast<double>(Plates[K.Plate].HeightAt(Q)) - Z;
			};
			const double MA = A.Plate >= 0 ? std::min(A.Mouth, L) : 0.0;
			const double MB = B.Plate >= 0 ? std::min(B.Mouth, L) : 0.0;
			bool bComfortable = true;
			double From = 0.0, To = L;	// (outside this the road is as it was)
			std::function<double(double)> D;
			if (bInside)
			{
				D = [&](double S) { return Diff(A, S); };
			}
			else if (A.Plate >= 0 && B.Plate >= 0)
			{
				const double S0 = MA, S1 = L - MB;
				if (S1 - S0 < 1.0)
				{
					// (the two plates' areas meet along it: from one to the other)
					D = [&](double S) { const double T = S / L; return (1.0 - T) * Diff(A, S) + T * Diff(B, S); };
					bComfortable = false;
				}
				else
				{
					const double Back0 = std::min(S0, 100.0), Back1 = std::min(L - S1, 100.0);
					const double D0 = Diff(A, S0), D1 = Diff(B, S1);
					const double M0 = Back0 > 1.0 ? (D0 - Diff(A, S0 - Back0)) / Back0 : 0.0;
					const double M1 = Back1 > 1.0 ? (Diff(B, S1 + Back1) - D1) / Back1 : 0.0;
					// (the curve's sharpest bend, at its ends, against what a car takes comfortably at the road's speed)
					const double H = S1 - S0;
					const double Speed = DrivenSpeed(Edge);
					const double MostBend = Lift / (Speed * Speed) / 100.0;
					const double Bend = std::max(std::fabs(6.0 * (D1 - D0) - (4.0 * M0 + 2.0 * M1) * H), std::fabs(-6.0 * (D1 - D0) + (2.0 * M0 + 4.0 * M1) * H)) / (H * H);
					bComfortable = Bend <= MostBend;
					D = [=, &Diff, &A, &B](double S)
					{
						return S <= S0 ? Diff(A, S) : S >= S1 ? Diff(B, S) : Hermite((S - S0) / (S1 - S0), D0, M0, D1, M1, S1 - S0);
					};
				}
			}
			else
			{
				// (one plate, at one end: worked in distance from that end)
				const bool bAtStart = A.Plate >= 0;
				const Lock& K = bAtStart ? A : B;
				const double M = bAtStart ? MA : MB;
				auto DK = [&Diff, &K, bAtStart, L](double FromEnd) { return Diff(K, bAtStart ? FromEnd : L - FromEnd); };
				const double D0 = DK(M);
				const double Back = std::min(M, 100.0);
				const double M0 = Back > 1.0 ? (D0 - DK(M - Back)) / Back : 0.0;
				// the landing long enough that the curve never lifts or drops a car more than Lift at the road's speed: the cubic bends
				// most at its ends, by (6 D0 / L + 4 M0) / L and (6 D0 / L + 2 M0) / L (per cm); never past the road's far end
				const double Speed = DrivenSpeed(Edge);
				const double MostBend = Lift / (Speed * Speed) / 100.0;
				auto Bends = [&](double Len) { return std::max(std::fabs(6.0 * D0 / Len + 4.0 * M0), std::fabs(6.0 * D0 / Len + 2.0 * M0)) / Len; };
				double Landing = std::clamp(std::fabs(D0) / LandingRate, MinLanding, MaxLanding);
				while (Landing < MaxLanding && Bends(Landing) > MostBend)
				{
					Landing += 100.0;
				}
				Landing = std::max(1.0, std::min(Landing, L - M));
				bComfortable = Bends(Landing) <= MostBend || std::fabs(D0) < 2.0;
				D = [=](double S)
				{
					const double FromEnd = bAtStart ? S : L - S;
					return FromEnd <= M ? DK(FromEnd) : FromEnd >= M + Landing ? 0.0 : Hermite((FromEnd - M) / Landing, D0, M0, 0.0, 0.0, Landing);
				};
				From = bAtStart ? 0.0 : std::max(0.0, L - M - Landing);
				To = bAtStart ? std::min(L, M + Landing) : L;
			}

			// the new line: the road's own points and one every Step where it changes, each its own height plus the difference
			// (never a new point within a quarter of a metre of one that must be there: a piece a few centimetres long tilts the
			// road's end cut and its wheel lines by its rounding alone)
			std::vector<double> At(Own.S.begin(), Own.S.end());
			At.push_back(From);
			At.push_back(To);
			const size_t Must = At.size();
			for (double S = From; S < To; S += Step)
			{
				bool bClose = false;
				for (size_t k = 0; k < Must && !bClose; ++k)
				{
					bClose = std::fabs(At[k] - S) < 25.0;
				}
				if (!bClose)
				{
					At.push_back(S);
				}
			}
			std::sort(At.begin(), At.end());
			std::vector<Vec2> NewP;
			std::vector<float> NewH;
			for (size_t k = 0; k < At.size(); ++k)
			{
				const double S = At[k];
				Vec2 Q;
				double Z;
				Own.At(S, Q, Z);
				if (!NewP.empty() && Distance(NewP.back(), Q) < 1.0 && k + 1 < At.size())
				{
					continue;
				}
				const double Delta = S >= From - 0.5 && S <= To + 0.5 ? D(S) : 0.0;
				Largest = std::max(Largest, std::fabs(Delta));
				if (!NewP.empty() && Distance(NewP.back(), Q) < 1.0)
				{
					NewP.back() = Q;	// (the last point: the road's own end)
					NewH.back() = static_cast<float>(Z + Delta);
					continue;
				}
				NewP.push_back(Q);
				NewH.push_back(static_cast<float>(Z + Delta));
			}
			if (NewP.size() < 2)
			{
				return true;
			}
			NewP.front() = Own.P.front();
			NewP.back() = Own.P.back();
			Edge.Points = std::move(NewP);
			Edge.Heights = std::move(NewH);
			return bComfortable;
		}
	}

	int32_t BuildJunctionPlates(RoadGraph& Graph, std::vector<uint8_t>& OutPlated, const LogFn& Log)
	{
		Stats St;
		const int32_t NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		OutPlated.assign(NumNodes, 0);
		Graph.Plates.clear();
		auto Usable = [&](const RoadEdge& E) { return E.Points.size() >= 2 && E.Points.size() == E.Heights.size(); };
		std::vector<std::vector<int32_t>> Groups;
		std::vector<uint8_t> InsideEdge, Junction;
		JunctionGroups(Graph, Groups, InsideEdge, Junction);
		std::vector<Lock> Locks(Graph.Edges.size() * 2);
		std::vector<int32_t> InsideOf(Graph.Edges.size(), -1);

		// every plate first, from the roads as solved (so no junction depends on which was built before it)
		for (const std::vector<int32_t>& Group : Groups)
		{
			// --- 2. its type picks its recipe: the T-junction and the crossroads. Every other junction on one level as a plate too
			// (the fork, the slip lane, the road joining a dual road, five roads meeting) was tried 2026-11-21
			// and changed nothing: Monaco 429 plates against 275, 94.0% against 94.1%, jolts 113 against 107. Left off ---
			if (!std::all_of(Group.begin(), Group.end(), [&](int32_t Node)
				{
					return Graph.Nodes[Node].Place == PlaceKind::TJunction || Graph.Nodes[Node].Place == PlaceKind::Crossroads;
				}))
			{
				continue;
			}
			++St.Candidates;
			auto InGroup = [&](int32_t Node) { return std::find(Group.begin(), Group.end(), Node) != Group.end(); };

			// --- 1. the whole area: every road leaving the place (each end once), the short roads inside it aside ---
			std::vector<Arm> Arms;
			std::vector<int32_t> Inside;
			bool bUsable = true, bOneLevel = true;
			int32_t Layer = 0;
			bool bLayerSet = false;
			for (const int32_t Node : Group)
			{
				std::vector<int32_t> Edges = Graph.Nodes[Node].Edges;
				std::sort(Edges.begin(), Edges.end());
				Edges.erase(std::unique(Edges.begin(), Edges.end()), Edges.end());
				for (const int32_t E : Edges)
				{
					const RoadEdge& Edge = Graph.Edges[E];
					bUsable &= Usable(Edge);
					bOneLevel &= !Edge.bTunnel && !Edge.bBridge && !Edge.bRoundabout && Edge.Role != RoadRole::Ring && Edge.Role != RoadRole::Ramp
						&& (!bLayerSet || Edge.Layer == Layer);
					Layer = Edge.Layer;
					bLayerSet = true;
					if (!bUsable)
					{
						break;
					}
					if (InsideEdge[E] && InGroup(Edge.StartNode) && InGroup(Edge.EndNode))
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
							Arm A;
							A.Edge = E;
							A.bAtStart = bStart;
							A.Own = ProfileOf(Edge, bStart);
							Vec2 Far;
							double Z;
							A.Own.At(std::min(1000.0, A.Own.Length()), Far, Z);
							A.Dir = (Far - A.Own.P[0]).Normal();
							A.Half = Edge.HalfWidth;
							Arms.push_back(std::move(A));
						}
					}
				}
			}
			if (!bUsable || Arms.size() < 3)
			{
				++St.Odd;
				continue;
			}
			if (!bOneLevel)
			{
				++St.Levels;
				continue;
			}

			// the road through: the most important pair of roads leaving it, then the straightest
			int32_t MainA = -1, MainB = -1;
			double BestScore = -1.0e30;
			for (int32_t a = 0; a < static_cast<int32_t>(Arms.size()); ++a)
			{
				for (int32_t b = a + 1; b < static_cast<int32_t>(Arms.size()); ++b)
				{
					if (Arms[a].Edge == Arms[b].Edge)
					{
						continue;
					}
					const double Score = 10.0 * (RoadRank(Graph.Edges[Arms[a].Edge].Highway) + RoadRank(Graph.Edges[Arms[b].Edge].Highway)) - Dot(Arms[a].Dir, Arms[b].Dir);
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
				++St.Odd;
				continue;
			}
			for (int32_t a = 0; a < static_cast<int32_t>(Arms.size()); ++a)
			{
				// (bigger roads count for more, the road through most)
				Arms[a].Weight = std::pow(4.0, RoadRank(Graph.Edges[Arms[a].Edge].Highway) - 1) * (a == MainA || a == MainB ? 4.0 : 1.0);
			}

			// each road's mouth: where its tarmac, edge to edge, is clear of every other road's
			std::vector<Profile> InsideLines;
			for (const int32_t E : Inside)
			{
				InsideLines.push_back(ProfileOf(Graph.Edges[E], true));
			}
			bool bGore = false;
			for (Arm& A : Arms)
			{
				const double Length = A.Own.Length();
				double Clear = -1.0;
				for (double Along = 0.0; Along <= std::min(MaxMouth, Length); Along += MouthScan)
				{
					Vec2 Q;
					double Z;
					A.Own.At(Along, Q, Z);
					const Vec2 Way = A.Own.Way(Along);
					const Vec2 Across(-Way.Y, Way.X);
					bool bClear = true;
					for (const Vec2& At : { Q, Q + Across * A.Half, Q - Across * A.Half })
					{
						for (const Arm& O : Arms)
						{
							bClear &= O.Edge == A.Edge || O.Own.Distance(At, ArmReach) > O.Half;
						}
						for (size_t k = 0; k < Inside.size(); ++k)
						{
							bClear &= InsideLines[k].Distance(At, ArmReach) > Graph.Edges[Inside[k]].HalfWidth;
						}
					}
					if (bClear)
					{
						Clear = Along;
						break;
					}
				}
				if (Clear < 0.0)
				{
					// (never clear: a short stub wholly inside the area is on the plate; a long road along another is a gore)
					bGore |= Length > MaxMouth;
					A.Mouth = Length;
				}
				else
				{
					A.Mouth = std::min(Clear + MouthMargin, Length);
				}
			}
			if (bGore)
			{
				++St.Gores;
				continue;
			}

			// --- 3. one plate: the plane nearest every road's heights in the area, leaning within the limit across each road ---
			Vec2 Origin;
			for (const int32_t Node : Group)
			{
				Origin = Origin + Graph.Nodes[Node].Position * (1.0 / Group.size());
			}
			std::vector<Sample> Samples;
			auto Add = [&](const Profile& Line, double From, double To, double Weight)
			{
				for (double Along = From; Along <= To; Along += Step)
				{
					Vec2 Q;
					double Z;
					Line.At(Along, Q, Z);
					Samples.push_back({ Q.X - Origin.X, Q.Y - Origin.Y, Z, Weight });
				}
			};
			for (const Arm& A : Arms)
			{
				Add(A.Own, 0.0, A.Mouth, A.Weight);
			}
			for (size_t k = 0; k < Inside.size(); ++k)
			{
				Add(InsideLines[k], 0.0, InsideLines[k].Length(), std::pow(4.0, RoadRank(Graph.Edges[Inside[k]].Highway) - 1));
			}
			const size_t NumInArea = Samples.size();
			for (const Arm& A : Arms)
			{
				// (the stretch just past its mouth too, lightly: the slope it arrives with)
				Add(A.Own, A.Mouth + Step, std::min(A.Mouth + FitBeyond, A.Own.Length()), 0.5 * A.Weight);
			}
			// (held firmly across the road through, not held across a side road: below)
			std::vector<Way> Ways;
			for (int32_t a = 0; a < static_cast<int32_t>(Arms.size()); ++a)
			{
				// (the owner's rule, 2026-11-21: a side road's lean at its mouth is real, as on any hill street. The road through keeps
				// its own slope at every side turning, never eased for one; the side road leans with it over its first metres and
				// twists level past its mouth. Cape Town against easing the street to 8% across each side road: 96.4% -> 97.0%, launches
				// 107 -> 39, too steep 425 -> 368, jolts 180 -> 149; Monaco and London unchanged.)
				Ways.push_back({ Arms[a].Dir, a == MainA || a == MainB ? MaxAcross : 1.0 });
			}
			double Height;
			Vec2 Tilt;
			if (!FitPlane(Samples, Ways, Height, Tilt) || Tilt.Size() > MaxTilt)
			{
				++St.Odd;
				continue;
			}
			double Off = 0.0;
			for (size_t k = 0; k < NumInArea; ++k)
			{
				Off = std::max(Off, std::fabs(Height + Tilt.X * Samples[k].X + Tilt.Y * Samples[k].Y - Samples[k].Z));
			}
			if (Off > MaxOff)
			{
				++St.Apart;
				continue;
			}
			RoadPlate Plate;
			Plate.Origin = Origin;
			Plate.Height = static_cast<float>(Height);
			Plate.Tilt = Tilt;
			const int32_t PlateIndex = static_cast<int32_t>(Graph.Plates.size());
			Graph.Plates.push_back(Plate);
			St.Tilts.push_back(Tilt.Size());
			for (const int32_t E : Inside)
			{
				InsideOf[E] = PlateIndex;
			}
			for (const Arm& A : Arms)
			{
				Lock& K = Locks[static_cast<size_t>(A.Edge) * 2 + (A.bAtStart ? 0 : 1)];
				K.Plate = PlateIndex;
				K.Mouth = A.Mouth;
			}
			for (const int32_t Node : Group)
			{
				OutPlated[Node] = 1;
				Graph.Nodes[Node].Height = Plate.HeightAt(Graph.Nodes[Node].Position);
			}
			++St.Built;
			St.Grouped += Group.size() > 1 ? static_cast<int32_t>(Group.size()) : 0;
		}

		// --- 4. every road locked onto its plates: a smooth curve from mouth to mouth ---
		for (int32_t E = 0; E < static_cast<int32_t>(Graph.Edges.size()); ++E)
		{
			const Lock& A = Locks[static_cast<size_t>(E) * 2];
			const Lock& B = Locks[static_cast<size_t>(E) * 2 + 1];
			RoadEdge& Edge = Graph.Edges[E];
			if (InsideOf[E] >= 0)
			{
				const Lock Whole{ InsideOf[E], 1.0e9 };
				LayBetween(Edge, Graph.Plates, Whole, Whole, true, St.Worst);
				Edge.PlateAtStart = Edge.PlateAtEnd = InsideOf[E];
				Edge.MouthAtStart = Edge.MouthAtEnd = 1.0e9f;
				++St.Inside;
				continue;
			}
			if (A.Plate < 0 && B.Plate < 0)
			{
				continue;
			}
			const bool bOk = LayBetween(Edge, Graph.Plates, A, B, false, St.Worst);
			St.Short += !bOk && !(A.Plate >= 0 && B.Plate >= 0);
			St.ShortBetween += !bOk && A.Plate >= 0 && B.Plate >= 0;
			Edge.PlateAtStart = A.Plate;
			Edge.PlateAtEnd = B.Plate;
			Edge.MouthAtStart = static_cast<float>(A.Mouth);
			Edge.MouthAtEnd = static_cast<float>(B.Mouth);
			St.Locked += (A.Plate >= 0) + (B.Plate >= 0);
			St.Between += A.Plate >= 0 && B.Plate >= 0;
		}

		if (Log)
		{
			std::sort(St.Tilts.begin(), St.Tilts.end());
			const double Median = St.Tilts.empty() ? 0.0 : St.Tilts[St.Tilts.size() / 2];
			const double Most = St.Tilts.empty() ? 0.0 : St.Tilts.back();
			Log(Format("[Plates] %d of %d T-junctions and crossroads built as one plate (%d points drawn as one junction with another; tilt typically %.1f%%, most %.1f%%,"
				" never over %.0f%% across the road through): %d road ends locked onto a plate (%d roads between two plates; biggest move %.2f m), %d short roads inside a junction,"
				" %d landings shorter than comfortable, %d roads between two plates too short to curve comfortably; junctions left to the older rule: %d with a tunnel, bridge or ramp, %d with a road running along another,"
				" %d not one level (over %.1f m off the plate), %d odd", St.Built, St.Candidates, St.Grouped, Median * 100.0, Most * 100.0, MaxAcross * 100.0, St.Locked,
				St.Between, St.Worst / 100.0, St.Inside, St.Short, St.ShortBetween, St.Levels, St.Gores, St.Apart, MaxOff / 100.0, St.Odd));
		}
		return St.Built;
	}
}
