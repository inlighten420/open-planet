// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadStacks.h"
#include "RoadRoom.h"
#include "RoadGeometry.h"
#include "RoadPlaces.h"

#include <algorithm>
#include <iterator>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace georoads
{
	namespace
	{
		// --- the knobs ---

		/** How hard each kind of point holds to where it would be on its own (for a point with 5 m of road), so what
		 *  gives way first is what holds least: a tunnel or a bridge deck, then the road leading in (or a street under a
		 *  deck, or over a tunnel), then a junction in the open. Beyond the next junction out nothing moves at all. */
		constexpr double TunnelWeight = 1.0;
		constexpr double SpanWeight = 1.0;
		constexpr double OpenWeight = 10.0;
		constexpr double JunctionWeight = 100.0;
		/** A road on the ground measured by LiDAR (a junction or the road leading in): what it does is a fact, its cutting
		 *  is in the measurement; the spans fit round it */
		constexpr double MeasuredWeight = 1.0e5;
		constexpr double WeightSpacing = 500.0;	// (cm of road the weights above are for)

		/** The price of leaving a rule short, so every problem has an answer and what is left short is measured, not
		 *  guessed: clearance and the sea at ShortWeight (dearer than a tunnel being steeper than its class, which it may be up to AbsurdGrade), a tunnel's
		 *  own grade and curves at SteepWeight, and the rules a road on the ground already obeys so dear it never happens */
		constexpr double ShortWeight = 1.0e7;

		/** The least one road may stand over another (cm): a truck, a little air and the thinnest deck (the mesh makes a deck
		 *  only as thick as the room allows); BridgeClearance is what a road in the open has, wanted but not worth much */
		constexpr double MinClearance = room::OverAnother;
		/** The least room a real tunnel is believed to have under a measured road (cm): a van and a thin deck. Between this and
		 *  MinClearance, the room the map and the scan give is taken as the real one */
		constexpr double RealLeast = 350.0;

		constexpr double PreferWeight = 1.0e5;
		/** Overlapping surfaces held to one surface. 1e6 was meant with the new road stack (Monaco: 12 ties over 50 cm apart going
		 *  in, 101 coming out at 1e4; 45 at 1e6), but the switch for it was read as the library loaded, before the game had set it:
		 *  the game has always run at 1e4. Found in the clean-up, 2026-11-22, and left as it ran. At 1e6 Monaco: holes 50 -> 43,
		 *  jolts 85 -> 81, launches 9 -> 11, too steep 24 -> 28: to be decided on its own, with Cape Town and London */
		constexpr double TieWeight = 1.0e4;
		constexpr double SteepWeight = 3.0e4;
		constexpr double HardWeight = 1.0e7;
		/** Grade and curve rules left broken by more than this (cm) after a solve are made dearer and it is solved again: by this factor each
		 *  time, up to the cap (under the clearance rules), for this many passes */
		constexpr double EscalateShort = 20.0, EscalateBy = 8.0, EscalateCap = 2.0e6;
		constexpr int32_t EscalatePasses = 3;

		/** The most levels over (or under) the ground a stack is laid in */
		constexpr int32_t MaxLevel = 8;
		constexpr int32_t AllLevels = 1000;

		/** A span (a tunnel, a bridge, a ramp to another level) may climb at least this steeply, whatever its class (a ramp
		 *  between levels in a town is steeper than a road in the open), and never more than AbsurdGrade: a car is thrown
		 *  off anything steeper, so a clearance left short is better than that */
		constexpr double SpanGrade = 0.12;
		constexpr double AbsurdGrade = 0.20;

		/** A tunnel is built gentler than a road in the open: a real one keeps to this (rise over run), whatever its class (6%
		 *  scored best on Monaco: 167 pieces too steep for their class, against 284 at 12% and 180 at 8%; nothing else moved) */
		constexpr double TunnelGrade = 0.10;

		/** A measured road leaves its measurement only the way a structure would hide: the road leading on to a bridge may
		 *  rise (the height data shows the ground under a structure, not the structure); the road leading into a tunnel,
		 *  or a street under a bridge, may sink (the data can't see a road under a cover). Never the other way by more
		 *  than this (cm) */
		constexpr double BeyondMeasured = 20.0;
		constexpr uint8_t Lifts = 1, Sinks = 2;

		/** A tunnel away from its mouths would rather run this far under the ground (cm: its tube and a cover of earth),
		 *  coming up to its mouth over PortalZone */
		constexpr double TunnelCoverDepth = 850.0;
		constexpr double PortalZone = 4000.0;

		/** How far the road leading in to a stack is walked out to the next junction (cm) */
		constexpr double ApproachReach = 20000.0;

		/** A road on the ground is never asked to be gentler than it already is: it is trusted there */
		constexpr double KeepGrade = 1.02;
		constexpr double KeepCurve = 1.05;

		/** The solve (ADMM, see SolveStack) runs until the heights and every rule's copy of them agree within Settled (cm),
		 *  or AdmmCap rounds; the price of disagreeing starts at InitialRho; each round's linear solve by conjugate gradients
		 *  to CgTolerance (relative), at most CgCap iterations */
		constexpr int32_t AdmmCap = 1000;

		/** (The stacks' whole solve stops by StackInput::Budget, s from its start: what isn't settled by then keeps the best it
		 *  had. Re-solving with dearer rules (the escalation) only starts while time is left) */
		constexpr double Settled = 0.1;
		constexpr double InitialRho = 1000.0;
		constexpr double OverRelax = 1.6;
		constexpr int32_t CgCap = 300;
		constexpr double CgTolerance = 1.0e-8;

		/** A clearance short by less than this (cm) is not reported */
		constexpr double ShortTolerance = 10.0;

		double Seconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		int32_t FloorToInt(double X) { return static_cast<int32_t>(std::floor(X)); }
		double Lerp(double A, double B, double T) { return A + T * (B - A); }

		/** Coefficients of the change of slope (curvature, 1/cm) at the middle of three points */
		void BendCoefficients(double LengthAB, double LengthBC, double (&Out)[3])
		{
			const double Span = 0.5 * (LengthAB + LengthBC);
			Out[0] = 1.0 / (LengthAB * Span);
			Out[1] = -(1.0 / LengthAB + 1.0 / LengthBC) / Span;
			Out[2] = 1.0 / (LengthBC * Span);
		}

		/** What a point is, least movable first */
		enum class Kind : uint8_t { Outside, Fixed, Junction, Open, Span, Tunnel };

		double WeightOf(Kind K)
		{
			switch (K)
			{
			case Kind::Junction: return JunctionWeight;
			case Kind::Open: return OpenWeight;
			case Kind::Span: return SpanWeight;
			case Kind::Tunnel: return TunnelWeight;
			default: return 0.0;
			}
		}

		/** One rule: Sum(Coefficient * X[Index]) >= Bound; what it is short costs Weight per cm² */
		struct Row
		{
			int32_t Index[4] = { -1, -1, -1, -1 };
			double Coefficient[4] = { 0.0, 0.0, 0.0, 0.0 };
			int32_t Size = 0;
			double Bound = 0.0;
			double Weight = 0.0;
			uint8_t What = 0;	// (for the trace: 0 grade, 1 curve, 2 clearance, 3 sea, 4 tie)
		};
		const char* const WhatNames[6] = { "grade", "curve", "clearance", "sea", "tie", "ground" };

		struct Stack
		{
			std::vector<int32_t> Edges;
			std::vector<Row> Rows;
			int32_t Points = 0;
			int32_t Rounds = 0;
			int32_t Iterations = 0;
			bool bSettled = false;
			std::string Trace;
		};

		using Entry = std::tuple<int32_t, int32_t, double>;

		/** A symmetric sparse matrix in compressed rows: its pattern built once from (row, column) entries, its values filled
		 *  as often as needed */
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

			/** Where (Row, Column) is kept, or -1 */
			int32_t Slot(int32_t Row, int32_t Column) const
			{
				const int32_t* Begin = Columns.data() + RowStart[Row];
				const int32_t* End = Columns.data() + RowStart[Row + 1];
				const int32_t* Found = std::lower_bound(Begin, End, Column);
				return Found != End && *Found == Column ? static_cast<int32_t>(Found - Columns.data()) : -1;
			}

			double At(int32_t Row, int32_t Column) const
			{
				const int32_t S = Slot(Row, Column);
				return S >= 0 ? Values[S] : 0.0;
			}

			void Multiply(const std::vector<double>& X, std::vector<double>& Y) const
			{
				const int32_t NumRows = static_cast<int32_t>(RowStart.size()) - 1;
				for (int32_t Row = 0; Row < NumRows; ++Row)
				{
					double Sum = 0.0;
					for (int32_t i = RowStart[Row]; i < RowStart[Row + 1]; ++i)
					{
						Sum += Values[i] * X[Columns[i]];
					}
					Y[Row] = Sum;
				}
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

		/**
		 *  A symmetric positive matrix factorised whole (L D L'), so each round's heights are worked out directly: two sweeps
		 *  down and up the factor in place of conjugate gradients' dozens to hundreds of multiplies. The order the points are
		 *  taken in decides how much the factor fills in: the point with the fewest neighbours left is taken next (minimum
		 *  degree), which on a road network (points along roads, roads meeting at junctions) keeps it a few times the matrix.
		 *  Analyse once for a pattern, Factor each time its values change, Solve as often as needed.
		 */
		struct Direct
		{
			int32_t N = 0;
			std::vector<int32_t> Order, Place;	// (the point taken i-th; where each point is taken)
			std::vector<int32_t> ColumnStart, Rows;	// (L by columns, in the order taken: the rows under the diagonal, rising)
			std::vector<int32_t> AcrossStart, AcrossColumn, AcrossSlot;	// (L by rows: each row's columns, and where in Rows/Values)
			std::vector<double> Values, D, Work;

			/** False when the factor would be over MostEntries (the caller keeps its other method) */
			bool Analyse(const Sparse& M, int64_t MostEntries)
			{
				N = static_cast<int32_t>(M.RowStart.size()) - 1;
				std::vector<std::vector<int32_t>> Near(N);
				for (int32_t Row = 0; Row < N; ++Row)
				{
					for (int32_t i = M.RowStart[Row]; i < M.RowStart[Row + 1]; ++i)
					{
						if (M.Columns[i] != Row)
						{
							Near[Row].push_back(M.Columns[i]);	// (rising already: the matrix's columns are sorted)
						}
					}
				}
				using Entry2 = std::pair<int32_t, int32_t>;	// (neighbours left, point)
				std::priority_queue<Entry2, std::vector<Entry2>, std::greater<Entry2>> Queue;
				for (int32_t v = 0; v < N; ++v)
				{
					Queue.push({ static_cast<int32_t>(Near[v].size()), v });
				}
				std::vector<uint8_t> Taken(N, 0);
				std::vector<std::vector<int32_t>> Under(N);	// (by the place taken: the points under it, as points)
				Order.clear();
				Place.assign(N, -1);
				std::vector<int32_t> Merged;
				int64_t Entries = 0;
				while (static_cast<int32_t>(Order.size()) < N)
				{
					const Entry2 Top = Queue.top();
					Queue.pop();
					const int32_t v = Top.second;
					if (Taken[v] || Top.first != static_cast<int32_t>(Near[v].size()))
					{
						continue;	// (an old entry)
					}
					const int32_t Left = N - static_cast<int32_t>(Order.size());
					if (Top.first >= Left - 1 && Left > 1)
					{
						// (every point left touches every other: the rest is one full block, in any order)
						std::vector<int32_t> Rest;
						for (int32_t u = 0; u < N; ++u)
						{
							if (!Taken[u])
							{
								Rest.push_back(u);
							}
						}
						for (size_t a = 0; a < Rest.size(); ++a)
						{
							Place[Rest[a]] = static_cast<int32_t>(Order.size());
							Order.push_back(Rest[a]);
							Under[Place[Rest[a]]].assign(Rest.begin() + a + 1, Rest.end());
							Entries += static_cast<int64_t>(Rest.size() - a - 1);
							Taken[Rest[a]] = 1;
						}
						break;
					}
					Taken[v] = 1;
					Place[v] = static_cast<int32_t>(Order.size());
					Order.push_back(v);
					const std::vector<int32_t> Around = std::move(Near[v]);
					Entries += static_cast<int64_t>(Around.size());
					if (Entries > MostEntries)
					{
						return false;
					}
					// (its neighbours now touch each other)
					for (const int32_t u : Around)
					{
						Merged.clear();
						std::set_union(Near[u].begin(), Near[u].end(), Around.begin(), Around.end(), std::back_inserter(Merged));
						Near[u].clear();
						for (const int32_t w : Merged)
						{
							if (w != u && w != v)
							{
								Near[u].push_back(w);
							}
						}
						Queue.push({ static_cast<int32_t>(Near[u].size()), u });
					}
					Under[Place[v]] = Around;
				}
				if (Entries > MostEntries)
				{
					return false;
				}
				ColumnStart.assign(N + 1, 0);
				Rows.clear();
				Rows.reserve(static_cast<size_t>(Entries));
				for (int32_t j = 0; j < N; ++j)
				{
					std::vector<int32_t>& Column = Under[j];
					for (int32_t& u : Column)
					{
						u = Place[u];
					}
					std::sort(Column.begin(), Column.end());
					Rows.insert(Rows.end(), Column.begin(), Column.end());
					ColumnStart[j + 1] = static_cast<int32_t>(Rows.size());
					std::vector<int32_t>().swap(Column);
				}
				AcrossStart.assign(N + 1, 0);
				for (const int32_t Row : Rows)
				{
					++AcrossStart[Row + 1];
				}
				for (int32_t j = 0; j < N; ++j)
				{
					AcrossStart[j + 1] += AcrossStart[j];
				}
				AcrossColumn.assign(Rows.size(), 0);
				AcrossSlot.assign(Rows.size(), 0);
				std::vector<int32_t> Next(AcrossStart.begin(), AcrossStart.end() - 1);
				for (int32_t j = 0; j < N; ++j)
				{
					for (int32_t t = ColumnStart[j]; t < ColumnStart[j + 1]; ++t)
					{
						const int32_t At = Next[Rows[t]]++;
						AcrossColumn[At] = j;
						AcrossSlot[At] = t;
					}
				}
				Values.assign(Rows.size(), 0.0);
				D.assign(N, 1.0);
				Work.assign(N, 0.0);
				return true;
			}

			void Factor(const Sparse& M)
			{
				std::vector<double>& Y = Work;
				for (int32_t j = 0; j < N; ++j)
				{
					const int32_t Point = Order[j];
					for (int32_t i = M.RowStart[Point]; i < M.RowStart[Point + 1]; ++i)
					{
						const int32_t At = Place[M.Columns[i]];
						if (At >= j)
						{
							Y[At] += M.Values[i];
						}
					}
					for (int32_t a = AcrossStart[j]; a < AcrossStart[j + 1]; ++a)
					{
						const int32_t k = AcrossColumn[a], From = AcrossSlot[a], To = ColumnStart[k + 1];
						const double F = Values[From] * D[k];
						for (int32_t t = From; t < To; ++t)
						{
							Y[Rows[t]] -= F * Values[t];
						}
					}
					D[j] = std::max(Y[j], 1.0e-12);
					Y[j] = 0.0;
					const double Under = 1.0 / D[j];
					for (int32_t t = ColumnStart[j]; t < ColumnStart[j + 1]; ++t)
					{
						Values[t] = Y[Rows[t]] * Under;
						Y[Rows[t]] = 0.0;
					}
				}
			}

			/** Out = the matrix's inverse times In (both in the points' own order) */
			void Solve(const std::vector<double>& In, std::vector<double>& Out)
			{
				std::vector<double>& Y = Work;
				for (int32_t j = 0; j < N; ++j)
				{
					Y[j] = In[Order[j]];
				}
				for (int32_t j = 0; j < N; ++j)
				{
					const double V = Y[j];
					for (int32_t t = ColumnStart[j]; t < ColumnStart[j + 1]; ++t)
					{
						Y[Rows[t]] -= Values[t] * V;
					}
				}
				for (int32_t j = N - 1; j >= 0; --j)
				{
					double V = Y[j] / D[j];
					for (int32_t t = ColumnStart[j]; t < ColumnStart[j + 1]; ++t)
					{
						V -= Values[t] * Y[Rows[t]];
					}
					Y[j] = V;
				}
				for (int32_t j = 0; j < N; ++j)
				{
					Out[Order[j]] = Y[j];
					Y[j] = 0.0;
				}
			}
		};

		/**
		 *  Solves one stack: the heights nearest the targets (in the weights) with every rule's shortfall costing its weight.
		 *  The rules short at the moment are the active set; with that set the problem is one linear system, solved by
		 *  conjugate gradients preconditioned by each road's own band (its grade and curve rules link each point only to
		 *  its two neighbours either side, so a road on its own is solved exactly and the iterations only have to settle how
		 *  the roads connect); then the set is looked at again, round by round, until it stops changing.
		 */
		void SolveStack(Stack& S, std::vector<double>& X, const std::vector<double>& InvW, const std::vector<int32_t>& InnerK, bool bTrace, double Deadline)
		{
			// the stack's points that can move, in the solver's order (a road's inner points consecutive: its band)
			std::vector<int32_t> Global;
			for (const Row& R : S.Rows)
			{
				for (int32_t i = 0; i < R.Size; ++i)
				{
					if (InvW[R.Index[i]] > 0.0)
					{
						Global.push_back(R.Index[i]);
					}
				}
			}
			std::sort(Global.begin(), Global.end());
			Global.erase(std::unique(Global.begin(), Global.end()), Global.end());
			const int32_t N = static_cast<int32_t>(Global.size());
			S.Points = N;
			if (N == 0)
			{
				S.bSettled = true;
				return;
			}
			std::unordered_map<int32_t, int32_t> Local;
			for (int32_t j = 0; j < N; ++j)
			{
				Local[Global[j]] = j;
			}
			// how many of the points before it in the order are its own road's points before it (0, 1 or 2: the band)
			std::vector<int32_t> Band(N, 0);
			for (int32_t j = 0; j < N; ++j)
			{
				const int32_t g = Global[j];
				if (InnerK[g] >= 1 && j >= 1 && Global[j - 1] == g - 1)
				{
					Band[j] = InnerK[g] >= 2 && j >= 2 && Global[j - 2] == g - 2 ? 2 : 1;
				}
			}
			std::vector<double> W(N), T(N), Xl(N);
			for (int32_t j = 0; j < N; ++j)
			{
				W[j] = 1.0 / InvW[Global[j]];
				T[j] = Xl[j] = X[Global[j]];
			}

			// the matrix's pattern: every rule's points against each other, and the diagonal
			const int32_t NumRows = static_cast<int32_t>(S.Rows.size());
			std::vector<int32_t> RowLocal(NumRows * 4, -1);
			std::vector<Entry> Entries;
			for (int32_t j = 0; j < N; ++j)
			{
				Entries.emplace_back(j, j, 0.0);
			}
			for (int32_t k = 0; k < NumRows; ++k)
			{
				const Row& R = S.Rows[k];
				for (int32_t p = 0; p < R.Size; ++p)
				{
					const auto Found = Local.find(R.Index[p]);
					RowLocal[k * 4 + p] = Found != Local.end() ? Found->second : -1;
				}
				for (int32_t p = 0; p < R.Size; ++p)
				{
					for (int32_t q = 0; q < R.Size; ++q)
					{
						if (RowLocal[k * 4 + p] >= 0 && RowLocal[k * 4 + q] >= 0)
						{
							Entries.emplace_back(RowLocal[k * 4 + p], RowLocal[k * 4 + q], 0.0);
						}
					}
				}
			}
			Sparse Matrix;
			Matrix.Build(N, Entries);
			std::vector<int32_t> Slot(NumRows * 16, -1), DiagonalSlot(N);
			for (int32_t j = 0; j < N; ++j)
			{
				DiagonalSlot[j] = Matrix.Slot(j, j);
			}
			for (int32_t k = 0; k < NumRows; ++k)
			{
				for (int32_t p = 0; p < S.Rows[k].Size; ++p)
				{
					for (int32_t q = 0; q < S.Rows[k].Size; ++q)
					{
						if (RowLocal[k * 4 + p] >= 0 && RowLocal[k * 4 + q] >= 0)
						{
							Slot[k * 16 + p * 4 + q] = Matrix.Slot(RowLocal[k * 4 + p], RowLocal[k * 4 + q]);
						}
					}
				}
			}

			// --- ADMM: the heights and a copy of what each rule sees (its "row value") are solved in turn. The heights: the
			// pull to the targets plus every row pulled to its copy (one fixed matrix: the road bands factorised once, the
			// iterations warm-started). The copies: each rule's own one-line problem, its shortfall against the pull to the
			// heights. A running dual pulls the two together until they agree. Points that can't move are constants ---
			std::vector<double> Const(NumRows, 0.0), Zed(NumRows, 0.0), Dual(NumRows, 0.0), Ax(NumRows, 0.0);
			std::vector<double> Rhs(N), D(N), L1(N), L2(N), R(N), Z(N), Dir(N), ADir(N);
			for (int32_t k = 0; k < NumRows; ++k)
			{
				const Row& Rule = S.Rows[k];
				for (int32_t p = 0; p < Rule.Size; ++p)
				{
					if (RowLocal[k * 4 + p] < 0)
					{
						Const[k] += Rule.Coefficient[p] * X[Rule.Index[p]];
					}
				}
			}
			auto ApplyA = [&](std::vector<double>& Out)
			{
				for (int32_t k = 0; k < NumRows; ++k)
				{
					const Row& Rule = S.Rows[k];
					double Sum = Const[k];
					for (int32_t p = 0; p < Rule.Size; ++p)
					{
						if (RowLocal[k * 4 + p] >= 0)
						{
							Sum += Rule.Coefficient[p] * Xl[RowLocal[k * 4 + p]];
						}
					}
					Out[k] = Sum;
				}
			};
			double Rho = InitialRho;
			// (the heights of each round directly, from the whole matrix factorised: it changes only when Rho does. Conjugate
			// gradients, as it was, when the factor would be too big to hold, or GEODRIVE_STACKCG=1 to compare the two)
			Direct Whole;
			const bool bDirect = !std::getenv("GEODRIVE_STACKCG") && Whole.Analyse(Matrix, 40000000);
			if (bTrace)
			{
				S.Trace += bDirect ? Format(" [%d points, factor %.1fx the matrix]", N, static_cast<double>(Whole.Rows.size()) * 2.0 / std::max<size_t>(1, Matrix.Values.size())) : std::string(" [conjugate gradients]");
			}
			auto Assemble = [&]()
			{
				std::fill(Matrix.Values.begin(), Matrix.Values.end(), 0.0);
				for (int32_t j = 0; j < N; ++j)
				{
					Matrix.Values[DiagonalSlot[j]] = W[j];
				}
				for (int32_t k = 0; k < NumRows; ++k)
				{
					const Row& Rule = S.Rows[k];
					for (int32_t p = 0; p < Rule.Size; ++p)
					{
						for (int32_t q = 0; q < Rule.Size; ++q)
						{
							if (RowLocal[k * 4 + p] >= 0 && RowLocal[k * 4 + q] >= 0)
							{
								Matrix.Values[Slot[k * 16 + p * 4 + q]] += Rho * Rule.Coefficient[p] * Rule.Coefficient[q];
							}
						}
					}
				}
				if (bDirect)
				{
					Whole.Factor(Matrix);
					return;
				}
				// the band of each road, factorised
				for (int32_t j = 0; j < N; ++j)
				{
					L1[j] = L2[j] = 0.0;
					if (Band[j] >= 2)
					{
						L2[j] = Matrix.At(j, j - 2) / D[j - 2];
					}
					if (Band[j] >= 1)
					{
						L1[j] = (Matrix.At(j, j - 1) - (Band[j] >= 2 ? L2[j] * L1[j - 1] * D[j - 2] : 0.0)) / D[j - 1];
					}
					D[j] = Matrix.Values[DiagonalSlot[j]] - (Band[j] >= 1 ? L1[j] * L1[j] * D[j - 1] : 0.0) - (Band[j] >= 2 ? L2[j] * L2[j] * D[j - 2] : 0.0);
					D[j] = std::max(D[j], 1.0e-9);
				}
			};
			auto Precondition = [&](const std::vector<double>& In, std::vector<double>& Out)
			{
				for (int32_t j = 0; j < N; ++j)
				{
					Out[j] = In[j] - (Band[j] >= 1 ? L1[j] * Out[j - 1] : 0.0) - (Band[j] >= 2 ? L2[j] * Out[j - 2] : 0.0);
				}
				for (int32_t j = 0; j < N; ++j)
				{
					Out[j] /= D[j];
				}
				for (int32_t j = N - 1; j >= 0; --j)
				{
					Out[j] -= (j + 1 < N && Band[j + 1] >= 1 ? L1[j + 1] * Out[j + 1] : 0.0) + (j + 2 < N && Band[j + 2] >= 2 ? L2[j + 2] * Out[j + 2] : 0.0);
				}
			};
			Assemble();
			ApplyA(Zed);
			double Primal = 0.0, DualChange = 0.0;
			for (S.Rounds = 0; S.Rounds < AdmmCap; ++S.Rounds)
			{
				if (S.Rounds > 0 && Seconds() > Deadline)
				{
					break;	// (out of time: the best so far)
				}
				// the heights: pulled to the targets, and each row to its copy
				for (int32_t j = 0; j < N; ++j)
				{
					Rhs[j] = W[j] * T[j];
				}
				for (int32_t k = 0; k < NumRows; ++k)
				{
					const Row& Rule = S.Rows[k];
					const double V = Rho * (Zed[k] - Dual[k] - Const[k]);
					for (int32_t p = 0; p < Rule.Size; ++p)
					{
						if (RowLocal[k * 4 + p] >= 0)
						{
							Rhs[RowLocal[k * 4 + p]] += Rule.Coefficient[p] * V;
						}
					}
				}
				if (bDirect)
				{
					Whole.Solve(Rhs, Xl);
					++S.Iterations;
				}
				else
				{
					Matrix.Multiply(Xl, ADir);
					for (int32_t j = 0; j < N; ++j)
					{
						R[j] = Rhs[j] - ADir[j];
					}
					Precondition(R, Z);
					Dir = Z;
					double RZ = DotProduct(R, Z);
					const double RhsNorm = std::max(std::sqrt(DotProduct(Rhs, Rhs)), 1.0);
					double Residual = std::sqrt(DotProduct(R, R)) / RhsNorm;
					for (int32_t Iteration = 0; Iteration < CgCap && Residual > CgTolerance; ++Iteration, ++S.Iterations)
					{
						Matrix.Multiply(Dir, ADir);
						const double Alpha = RZ / std::max(DotProduct(Dir, ADir), 1.0e-300);
						for (int32_t j = 0; j < N; ++j)
						{
							Xl[j] += Alpha * Dir[j];
							R[j] -= Alpha * ADir[j];
						}
						Precondition(R, Z);
						const double NewRZ = DotProduct(R, Z);
						const double Beta = NewRZ / std::max(RZ, 1.0e-300);
						RZ = NewRZ;
						for (int32_t j = 0; j < N; ++j)
						{
							Dir[j] = Z[j] + Beta * Dir[j];
						}
						Residual = std::sqrt(DotProduct(R, R)) / RhsNorm;
					}
				}

				// the copies: each rule on its own, short at a price, against the pull to the heights (over-relaxed)
				ApplyA(Ax);
				Primal = DualChange = 0.0;
				for (int32_t k = 0; k < NumRows; ++k)
				{
					const Row& Rule = S.Rows[k];
					const double Hat = OverRelax * Ax[k] + (1.0 - OverRelax) * Zed[k];
					const double V = Hat + Dual[k];
					const double Next = V >= Rule.Bound ? V : (Rule.Weight * Rule.Bound + Rho * V) / (Rule.Weight + Rho);
					DualChange = std::max(DualChange, std::abs(Next - Zed[k]));
					Primal = std::max(Primal, std::abs(Ax[k] - Next));
					Zed[k] = Next;
					Dual[k] += Hat - Next;
				}
				if (bTrace && (S.Rounds % 100 == 0))
				{
					S.Trace += Format(" %d:%.2f/%.2f", S.Rounds, Primal, DualChange);
				}
				if (Primal < Settled && DualChange < Settled)
				{
					++S.Rounds;
					S.bSettled = true;
					break;
				}
				// (the price of disagreeing, balanced now and then: the dual is in its units)
				if ((S.Rounds + 1) % 25 == 0)
				{
					if (Primal > 10.0 * DualChange && Rho < 1.0e6)
					{
						Rho *= 2.0;
						for (double& U : Dual) { U *= 0.5; }
						Assemble();
					}
					else if (DualChange > 10.0 * Primal && Rho > 1.0)
					{
						Rho *= 0.5;
						for (double& U : Dual) { U *= 2.0; }
						Assemble();
					}
				}
			}
			for (int32_t j = 0; j < N; ++j)
			{
				X[Global[j]] = Xl[j];
			}
			if (bTrace)
			{
				// what is still broken: the worst hard rule, and the slack the soft ones took
				double WorstHard = 0.0, SoftSlack = 0.0;
				uint8_t WorstWhat = 0;
				for (const Row& Rule : S.Rows)
				{
					double Residual = Rule.Bound;
					for (int32_t i = 0; i < Rule.Size; ++i)
					{
						Residual -= Rule.Coefficient[i] * X[Rule.Index[i]];
					}
					if (Rule.Weight >= HardWeight)
					{
						if (Residual > WorstHard)
						{
							WorstHard = Residual;
							WorstWhat = Rule.What;
						}
					}
					else
					{
						SoftSlack += std::max(Residual, 0.0);
					}
				}
				S.Trace += Format("; worst hard rule %.1f cm (%s), soft short %.0f cm in all", WorstHard, WhatNames[WorstWhat], SoftSlack);
			}
		}

		using MinHeap = std::priority_queue<std::pair<double, int32_t>, std::vector<std::pair<double, int32_t>>, std::greater<std::pair<double, int32_t>>>;

		/** Union-find over the roads */
		struct Groups
		{
			std::vector<int32_t> Parent;
			explicit Groups(int32_t N) : Parent(N) { for (int32_t i = 0; i < N; ++i) { Parent[i] = i; } }
			int32_t Find(int32_t A) { while (Parent[A] != A) { Parent[A] = Parent[Parent[A]]; A = Parent[A]; } return A; }
			void Join(int32_t A, int32_t B) { A = Find(A); B = Find(B); if (A != B) { Parent[A] = B; } }
		};
	}

	Numbering::Numbering(const RoadGraph& Graph, const std::vector<std::vector<Vec2>>& Points)
	{
		NumNodes = static_cast<int32_t>(Graph.Nodes.size());
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		EdgeBase.resize(NumEdges);
		EdgeStart.resize(NumEdges);
		EdgeEnd.resize(NumEdges);
		EdgePoints.resize(NumEdges);
		Count = NumNodes;
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			EdgeBase[EdgeIndex] = Count;
			EdgeStart[EdgeIndex] = Graph.Edges[EdgeIndex].StartNode;
			EdgeEnd[EdgeIndex] = Graph.Edges[EdgeIndex].EndNode;
			EdgePoints[EdgeIndex] = static_cast<int32_t>(Points[EdgeIndex].size());
			Count += std::max(0, EdgePoints[EdgeIndex] - 2);
		}
	}

	std::vector<LevelPair> FindLevelPairs(const RoadGraph& Graph, const std::function<const std::vector<Vec2>&(int32_t)>& PointsOf)
	{
		std::vector<LevelPair> Pairs;
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		constexpr double Cell = 5000.0;
		// where roads meet: each road's two end nodes and the nodes a short link away from them (a road forking into a tunnel is
		// two or three short roads at one place). Roads that share such a node meet there, and near it one is not over the other
		constexpr double LinkLength = 4000.0, MeetingReach = 4500.0;	// (cm)
		std::vector<std::vector<int32_t>> Meeting(NumEdges);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			for (const int32_t Node : { Graph.Edges[EdgeIndex].StartNode, Graph.Edges[EdgeIndex].EndNode })
			{
				if (Node < 0)
				{
					continue;
				}
				Meeting[EdgeIndex].push_back(Node);
				for (const int32_t Link : Graph.Nodes[Node].Edges)
				{
					const RoadEdge& Linked = Graph.Edges[Link];
					double Length = 0.0;
					const std::vector<Vec2>& LP = PointsOf(Link);
					for (size_t i = 0; i + 1 < LP.size(); ++i)
					{
						Length += Distance(LP[i], LP[i + 1]);
					}
					if (Length < LinkLength)
					{
						Meeting[EdgeIndex].push_back(Linked.StartNode == Node ? Linked.EndNode : Linked.StartNode);
					}
				}
			}
		}
		auto MeetNear = [&](int32_t A, int32_t B, const Vec2& At)
		{
			for (const int32_t Node : Meeting[A])
			{
				if (Node >= 0 && std::find(Meeting[B].begin(), Meeting[B].end(), Node) != Meeting[B].end() && Distance(Graph.Nodes[Node].Position, At) < MeetingReach)
				{
					return true;
				}
			}
			return false;
		};
		std::unordered_map<uint64_t, std::vector<std::pair<int32_t, int32_t>>> Grid;	// cell -> (edge, segment) by the segment's middle
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const std::vector<Vec2>& P = PointsOf(EdgeIndex);
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
			{
				const Vec2 Mid = (P[i] + P[i + 1]) * 0.5;
				Grid[CellKey(FloorToInt(Mid.X / Cell), FloorToInt(Mid.Y / Cell))].emplace_back(EdgeIndex, i);
			}
		}
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const RoadEdge& Own = Graph.Edges[EdgeIndex];
			const std::vector<Vec2>& P = PointsOf(EdgeIndex);
			const int32_t RankOwn = LevelRank(Own);
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
			{
				const Vec2 A = P[i], AB = P[i + 1] - A;
				const double LengthAB = AB.Size();
				if (LengthAB < 50.0)
				{
					continue;
				}
				const Vec2 Mid = A + AB * 0.5;
				const int32_t CX = FloorToInt(Mid.X / Cell), CY = FloorToInt(Mid.Y / Cell);
				for (int32_t GX = CX - 1; GX <= CX + 1; ++GX)
				{
					for (int32_t GY = CY - 1; GY <= CY + 1; ++GY)
					{
						const auto Found = Grid.find(CellKey(GX, GY));
						if (Found == Grid.end())
						{
							continue;
						}
						for (const auto& [Other, k] : Found->second)
						{
							// (each pair of roads once, from the lower-numbered one; never the same road, or one joined to it: they meet)
							if (Other <= EdgeIndex)
							{
								continue;
							}
							const RoadEdge& Them = Graph.Edges[Other];
							if (Own.StartNode == Them.StartNode || Own.StartNode == Them.EndNode || Own.EndNode == Them.StartNode || Own.EndNode == Them.EndNode)
							{
								continue;
							}
							const int32_t RankThem = LevelRank(Them);
							if (RankOwn == RankThem)
							{
								continue;
							}
							const std::vector<Vec2>& Q = PointsOf(Other);
							const Vec2 C = Q[k], CD = Q[k + 1] - C;
							const double LengthCD = CD.Size();
							if (LengthCD < 50.0)
							{
								continue;
							}
							// crossing: through both pieces; alongside: nearly parallel, one's middle within the other's carriageway (lanes that only
							// touch are a ramp or a road beside it, not a road over it)
							double T = -1.0, U = -1.0;
							const double Denominator = AB.X * CD.Y - AB.Y * CD.X;
							if (std::abs(Denominator) >= 1.0)
							{
								T = ((C.X - A.X) * CD.Y - (C.Y - A.Y) * CD.X) / Denominator;
								U = ((C.X - A.X) * AB.Y - (C.Y - A.Y) * AB.X) / Denominator;
							}
							if (T <= 0.0 || T >= 1.0 || U <= 0.0 || U >= 1.0)
							{
								T = U = -1.0;
								if (std::abs(Dot(AB, CD)) / (LengthAB * LengthCD) > 0.9)
								{
									const double On = std::clamp(Dot(Mid - C, CD) / (LengthCD * LengthCD), 0.0, 1.0);
									if (On > 0.0 && On < 1.0 && Distance(C + CD * On, Mid) < std::max(Own.HalfWidth, Them.HalfWidth))
									{
										T = 0.5;
										U = On;
									}
								}
							}
							if (T < 0.0 || MeetNear(EdgeIndex, Other, A + AB * T))
							{
								continue;
							}
							Pairs.push_back(RankOwn > RankThem ? LevelPair{ EdgeIndex, i, Other, k, T, U } : LevelPair{ Other, k, EdgeIndex, i, U, T });
						}
					}
				}
			}
		}

		// a bus has to fit across the whole of the overlap, not only where the middles cross (where roads cross at an angle
		// the one over the other is nearer the other's lanes on either side): each pair of roads found is looked at all
		// along the upper road, as many places as its lanes overlap the lower's
		constexpr double OverlapStep = 300.0;
		std::set<std::pair<int32_t, int32_t>> Stacked;
		for (const LevelPair& Pair : Pairs)
		{
			Stacked.emplace(Pair.UpperEdge, Pair.LowerEdge);
		}
		std::set<std::tuple<int32_t, int32_t, int32_t, int32_t>> Seen;
		for (const LevelPair& Pair : Pairs)
		{
			Seen.emplace(Pair.UpperEdge, Pair.LowerEdge, Pair.UpperSegment, static_cast<int32_t>(Pair.UpperT * 10.0));
		}
		const size_t Found = Pairs.size();
		for (const auto& [UpperIndex, LowerIndex] : Stacked)
		{
			const RoadEdge& Up = Graph.Edges[UpperIndex];
			const RoadEdge& Down = Graph.Edges[LowerIndex];
			const std::vector<Vec2>& P = PointsOf(UpperIndex);
			const std::vector<Vec2>& Q = PointsOf(LowerIndex);
			const double Reach = std::max(Up.HalfWidth, Down.HalfWidth);
			for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
			{
				const Vec2 A = P[i], AB = P[i + 1] - A;
				const double LengthAB = AB.Size();
				if (LengthAB < 50.0)
				{
					continue;
				}
				const int32_t Looks = std::max(1, static_cast<int32_t>(std::ceil(LengthAB / OverlapStep)));
				for (int32_t Look = 0; Look < Looks; ++Look)
				{
					const double T = (Look + 0.5) / Looks;
					const Vec2 At = A + AB * T;
					int32_t BestSegment = -1;
					double BestU = 0.0, Best = Reach;
					for (int32_t k = 0; k + 1 < static_cast<int32_t>(Q.size()); ++k)
					{
						const Vec2 CD = Q[k + 1] - Q[k];
						const double Length2 = CD.SizeSquared();
						if (Length2 < 2500.0)
						{
							continue;
						}
						const double U = std::clamp(Dot(At - Q[k], CD) / Length2, 0.0, 1.0);
						const double Away = Distance(Q[k] + CD * U, At);
						if (Away < Best)
						{
							Best = Away;
							BestSegment = k;
							BestU = U;
						}
					}
					if (BestSegment < 0 || MeetNear(UpperIndex, LowerIndex, At) || !Seen.emplace(UpperIndex, LowerIndex, i, static_cast<int32_t>(T * 10.0)).second)
					{
						continue;
					}
					Pairs.push_back(LevelPair{ UpperIndex, i, LowerIndex, BestSegment, T, BestU });
				}
			}
		}
		(void)Found;
		return Pairs;
	}

	void SolveStacks(const StackInput& In, std::vector<double>& X)
	{
		const double Start = Seconds();
		const RoadGraph& Graph = In.Graph;
		const std::vector<std::vector<Vec2>>& Points = In.Points;
		const Numbering& Unknowns = In.Unknowns;
		const int32_t NumNodes = Unknowns.NumNodes;
		const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
		const int32_t NumUnknowns = Unknowns.Count;
		const ParallelForFn ParallelFor = In.ParallelFor ? In.ParallelFor : ParallelForFn(&ThreadsParallelFor);
		auto Log = [&In](const std::string& Line) { if (In.Log) { In.Log(Line); } };
		auto Count = [&Unknowns](int32_t Edge) { return Unknowns.EdgePoints[Edge]; };
		auto U = [&Unknowns](int32_t Edge, int32_t Point) { return Unknowns.At(Edge, Point); };
		auto Length = [&Points](int32_t Edge, int32_t Segment) { return Distance(Points[Edge][Segment], Points[Edge][Segment + 1]); };
		auto IsOpen = [](const RoadEdge& Edge) { return !Edge.bTunnel && !Edge.bBridge && Edge.Layer == 0; };
		const std::vector<double> X0 = X;

		// --- 1. the level pairs: where the map puts one road over another ---
		const std::vector<LevelPair> Pairs = FindLevelPairs(Graph, [&Points](int32_t Edge) -> const std::vector<Vec2>& { return Points[Edge]; });

		// --- 2. which roads are in a stack: tunnels, bridges, other levels, anything in a pair, anything whose surface is
		// one with theirs; then the roads leading in, walked out to the next junction (which may move) and once more to
		// the junction beyond (which may not) ---
		std::vector<uint8_t> InStack(NumEdges, 0);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			InStack[EdgeIndex] = IsOpen(Graph.Edges[EdgeIndex]) ? 0 : 1;
		}
		for (const LevelPair& Pair : Pairs)
		{
			InStack[Pair.UpperEdge] = InStack[Pair.LowerEdge] = 1;
		}
		for (int32_t Pass = 0; Pass < 4; ++Pass)
		{
			for (const OverlapTie& Tie : In.Ties)
			{
				if (InStack[Tie.PointEdge] || InStack[Tie.OtherEdge])
				{
					InStack[Tie.PointEdge] = InStack[Tie.OtherEdge] = 1;
				}
			}
		}
		std::vector<Kind> KindOf(NumUnknowns, Kind::Outside);
		auto EdgeKind = [&](const RoadEdge& Edge)
		{
			return Edge.bTunnel || Edge.Layer < 0 ? Kind::Tunnel : Edge.bBridge || Edge.Layer > 0 ? Kind::Span : Kind::Open;
		};
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (!InStack[EdgeIndex])
			{
				continue;
			}
			const Kind K = EdgeKind(Graph.Edges[EdgeIndex]);
			for (int32_t i = 1; i + 1 < Count(EdgeIndex); ++i)
			{
				KindOf[U(EdgeIndex, i)] = K;
			}
		}
		// its nodes: a junction with a road in the open holds (it moves only when nothing else can); a node with only
		// tunnels meeting (the interchange under the Rocher) or only decks moves with them; a mouth moves with its tunnel
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			const std::vector<int32_t>& Here = Graph.Nodes[NodeIndex].Edges;
			Kind Most = Kind::Outside;
			bool bOpen = false;
			for (const int32_t EdgeIndex : Here)
			{
				bOpen |= IsOpen(Graph.Edges[EdgeIndex]);
				if (InStack[EdgeIndex])
				{
					Most = std::max(Most, EdgeKind(Graph.Edges[EdgeIndex]));
				}
			}
			if (Most != Kind::Outside)
			{
				KindOf[NodeIndex] = Here.size() >= 3 && bOpen ? Kind::Junction : Most;
			}
		}
		std::vector<int32_t> Movable;	// (the junctions found by the first walk: their roads are walked once more)
		std::vector<uint8_t> Leeway(NumEdges, 0), NodeLeeway(NumNodes, 0);	// (Lifts: leads on to a bridge; Sinks: into a tunnel, or under a bridge)
		auto Walk = [&](int32_t From, int32_t FirstEdge, int32_t Depth, uint8_t Mode)
		{
			int32_t Node = From, Edge = FirstEdge;
			double Reach = 0.0;
			for (int32_t Steps = 0; Steps < 200; ++Steps)
			{
				if (InStack[Edge])
				{
					return;	// (already walked, or another stack's road)
				}
				InStack[Edge] = 2;
				Leeway[Edge] = Mode;
				for (int32_t i = 1; i + 1 < Count(Edge); ++i)
				{
					KindOf[U(Edge, i)] = Kind::Open;
				}
				for (int32_t i = 0; i + 1 < Count(Edge); ++i)
				{
					Reach += Length(Edge, i);
				}
				const RoadEdge& Road = Graph.Edges[Edge];
				Node = Road.StartNode == Node ? Road.EndNode : Road.StartNode;
				if (KindOf[Node] != Kind::Outside)
				{
					return;	// (a node already in a stack: joined there)
				}
				const std::vector<int32_t>& Next = Graph.Nodes[Node].Edges;
				if (Next.size() >= 3)
				{
					KindOf[Node] = Depth == 0 ? Kind::Junction : Kind::Fixed;
					NodeLeeway[Node] = Mode;
					if (Depth == 0)
					{
						Movable.push_back(Node);
					}
					return;
				}
				if (Next.size() < 2)
				{
					KindOf[Node] = Kind::Open;	// (a dead end: free to follow its road)
					return;
				}
				if (Reach >= ApproachReach)
				{
					KindOf[Node] = Kind::Fixed;
					return;
				}
				KindOf[Node] = Kind::Open;
				Edge = Next[0] == Edge ? Next[1] : Next[0];
			}
			KindOf[Node] = Kind::Fixed;
		};
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			if (KindOf[NodeIndex] == Kind::Outside)
			{
				continue;
			}
			const std::vector<int32_t> Here = Graph.Nodes[NodeIndex].Edges;
			uint8_t Mode = 0;
			for (const int32_t EdgeIndex : Here)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				Mode |= Edge.bTunnel || Edge.Layer < 0 ? Sinks : Edge.bBridge || Edge.Layer > 0 ? Lifts : 0;
			}
			NodeLeeway[NodeIndex] = Mode;
			for (const int32_t EdgeIndex : Here)
			{
				Walk(NodeIndex, EdgeIndex, 0, Mode);
			}
		}
		for (size_t m = 0; m < Movable.size(); ++m)
		{
			const int32_t NodeIndex = Movable[m];
			const std::vector<int32_t> Here = Graph.Nodes[NodeIndex].Edges;
			for (const int32_t EdgeIndex : Here)
			{
				Walk(NodeIndex, EdgeIndex, 1, NodeLeeway[NodeIndex]);
			}
		}

		for (const LevelPair& Pair : Pairs)
		{
			if (IsOpen(Graph.Edges[Pair.LowerEdge]))
			{
				Leeway[Pair.LowerEdge] |= Sinks;
			}
			// (a road over a tunnel stays where it is, and the tunnel dives under it: a road only becomes a deck where the map
			// says it's a bridge. Lifting one into a short bridge where a tunnel came close lifted roads on the ground off their
			// measured line: Chemin des Revoires 6 m over Tunnel Albert II, Aldwych 3.7 m over the Kingsway tunnel, Millennium
			// Way 2 m over the Blackwall Tunnel's cutting)
		}

		// --- 3. the stacks: roads joined by a point that moves, by a pair or by a tie; each solved on its own ---
		Groups Group(NumEdges);
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			if (KindOf[NodeIndex] == Kind::Outside || KindOf[NodeIndex] == Kind::Fixed)
			{
				continue;
			}
			int32_t First = -1;
			for (const int32_t EdgeIndex : Graph.Nodes[NodeIndex].Edges)
			{
				if (InStack[EdgeIndex])
				{
					if (First < 0) { First = EdgeIndex; } else { Group.Join(First, EdgeIndex); }
				}
			}
		}
		for (const LevelPair& Pair : Pairs)
		{
			Group.Join(Pair.UpperEdge, Pair.LowerEdge);
		}
		for (const OverlapTie& Tie : In.Ties)
		{
			if (InStack[Tie.PointEdge] && InStack[Tie.OtherEdge])
			{
				Group.Join(Tie.PointEdge, Tie.OtherEdge);
			}
		}
		std::vector<Stack> Stacks;
		std::vector<int32_t> StackOf(NumEdges, -1);
		{
			std::unordered_map<int32_t, int32_t> ByRoot;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (!InStack[EdgeIndex])
				{
					continue;
				}
				const int32_t Root = Group.Find(EdgeIndex);
				auto Found = ByRoot.find(Root);
				if (Found == ByRoot.end())
				{
					Found = ByRoot.emplace(Root, static_cast<int32_t>(Stacks.size())).first;
					Stacks.emplace_back();
				}
				StackOf[EdgeIndex] = Found->second;
				Stacks[Found->second].Edges.push_back(EdgeIndex);
			}
		}
		if (Stacks.empty())
		{
			Log("[Heights] stacks: none");
			return;
		}

		// --- 4. where each point would like to be, and how hard it holds there. A tunnel: no higher than a cover of earth
		// under the ground away from its mouths ---
		std::vector<double> InvW(NumUnknowns, 0.0), Spacing(NumUnknowns, 0.0);
		std::vector<double> GroundOf(NumUnknowns, std::numeric_limits<double>::max());
		std::vector<double> FromMouth(NumUnknowns, std::numeric_limits<double>::max());
		{
			struct TubeLink { int32_t Other; double Length; };
			std::vector<std::vector<TubeLink>> Tube(NumUnknowns);
			MinHeap Heap;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (!InStack[EdgeIndex])
				{
					continue;
				}
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const std::vector<float>& D = In.Data[EdgeIndex];
				for (int32_t i = 0; i + 1 < Count(EdgeIndex); ++i)
				{
					const double L = Length(EdgeIndex, i);
					Spacing[U(EdgeIndex, i)] += 0.5 * L;
					Spacing[U(EdgeIndex, i + 1)] += 0.5 * L;
					if (Edge.bTunnel)
					{
						Tube[U(EdgeIndex, i)].push_back({ U(EdgeIndex, i + 1), L });
						Tube[U(EdgeIndex, i + 1)].push_back({ U(EdgeIndex, i), L });
					}
				}
				if (Edge.bTunnel)
				{
					for (int32_t i = 0; i < Count(EdgeIndex) && i < static_cast<int32_t>(D.size()); ++i)
					{
						GroundOf[U(EdgeIndex, i)] = std::min(GroundOf[U(EdgeIndex, i)], static_cast<double>(D[i]));
					}
					for (const int32_t Node : { Edge.StartNode, Edge.EndNode })
					{
						// (a mouth: a road not in a tunnel meets it there)
						const std::vector<int32_t>& Here = Graph.Nodes[Node].Edges;
						if (std::any_of(Here.begin(), Here.end(), [&](int32_t E) { return !Graph.Edges[E].bTunnel; }) && FromMouth[Node] > 0.0)
						{
							FromMouth[Node] = 0.0;
							Heap.emplace(0.0, Node);
						}
					}
				}
			}
			while (!Heap.empty())
			{
				const std::pair<double, int32_t> Top = Heap.top();
				Heap.pop();
				if (Top.first > FromMouth[Top.second])
				{
					continue;
				}
				for (const TubeLink& Next : Tube[Top.second])
				{
					if (Top.first + Next.Length < FromMouth[Next.Other])
					{
						FromMouth[Next.Other] = Top.first + Next.Length;
						Heap.emplace(FromMouth[Next.Other], Next.Other);
					}
				}
			}
		}
		std::vector<uint8_t> Measured(NumUnknowns, 0), May(NumUnknowns, 0);
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (!InStack[EdgeIndex])
			{
				continue;
			}
			for (int32_t i = 0; i < Count(EdgeIndex); ++i)
			{
				Measured[U(EdgeIndex, i)] |= Graph.Edges[EdgeIndex].bMeasured ? 1 : 0;
				May[U(EdgeIndex, i)] |= Leeway[EdgeIndex];
			}
		}
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			May[NodeIndex] |= NodeLeeway[NodeIndex];
		}
		for (int32_t Point = 0; Point < NumUnknowns; ++Point)
		{
			double Weight = WeightOf(KindOf[Point]);
			if (Weight <= 0.0)
			{
				continue;
			}
			if (Measured[Point] && !May[Point] && (KindOf[Point] == Kind::Junction || KindOf[Point] == Kind::Open))
			{
				Weight = MeasuredWeight;
			}
			InvW[Point] = 1.0 / (Weight * std::max(Spacing[Point], 100.0) / WeightSpacing);
			if (KindOf[Point] == Kind::Tunnel && GroundOf[Point] < 1.0e8)
			{
				const double Cover = TunnelCoverDepth * std::clamp(FromMouth[Point] / PortalZone, 0.0, 1.0);
				X[Point] = std::min(X0[Point], GroundOf[Point] - Cover);
			}
		}

		// --- 5. the levels: a stack is laid level by level, never all at once. The ground first, where it is; then each level
		// of decks over it, with everything under it already laid and held; then the tunnels, down from the ground. Each level is
		// a small problem: Spaghetti Junction's decks, ramps and the roads round them were one of 31 000 points, never solved in
		// time. A road over another is a level over it, a tunnel under one a level under; a road between crossings (a deck's
		// approach, a ramp) is laid with the nearest one ---
		std::vector<int32_t> LevelOf(NumEdges, 0);
		std::vector<uint8_t> Placed(NumEdges, 0);
		auto IsTube = [&](int32_t EdgeIndex) { return Graph.Edges[EdgeIndex].bTunnel || Graph.Edges[EdgeIndex].Layer < 0; };
		for (int32_t Pass = 0; Pass < 2 * MaxLevel; ++Pass)
		{
			bool bChanged = false;
			for (const LevelPair& Pair : Pairs)
			{
				Placed[Pair.UpperEdge] = Placed[Pair.LowerEdge] = 1;
				if (IsTube(Pair.LowerEdge))
				{
					const int32_t Want = std::max(std::min(LevelOf[Pair.UpperEdge], 0) - 1, -MaxLevel);
					bChanged |= Want < LevelOf[Pair.LowerEdge];
					LevelOf[Pair.LowerEdge] = std::min(LevelOf[Pair.LowerEdge], Want);
				}
				else if (!IsTube(Pair.UpperEdge))
				{
					const int32_t Want = std::min(std::max(LevelOf[Pair.LowerEdge], 0) + 1, MaxLevel);
					bChanged |= Want > LevelOf[Pair.UpperEdge];
					LevelOf[Pair.UpperEdge] = std::max(LevelOf[Pair.UpperEdge], Want);
				}
			}
			if (!bChanged)
			{
				break;
			}
		}
		{
			// (the rest from the nearest placed road over or under the ground, junction by junction along the structure; a road in
			// the open leading on to it goes with it, but nothing spreads on from there: the streets beyond stay on the ground)
			std::vector<int32_t> Queue;
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (InStack[EdgeIndex] && Placed[EdgeIndex] && LevelOf[EdgeIndex] != 0)
				{
					Queue.push_back(EdgeIndex);
				}
			}
			std::stable_sort(Queue.begin(), Queue.end(), [&](int32_t A, int32_t B) { return std::abs(LevelOf[A]) > std::abs(LevelOf[B]); });
			for (size_t Head = 0; Head < Queue.size(); ++Head)
			{
				const int32_t EdgeIndex = Queue[Head];
				if (IsOpen(Graph.Edges[EdgeIndex]) && !Placed[EdgeIndex])
				{
					continue;
				}
				for (const int32_t NodeIndex : { Graph.Edges[EdgeIndex].StartNode, Graph.Edges[EdgeIndex].EndNode })
				{
					for (const int32_t Other : Graph.Nodes[NodeIndex].Edges)
					{
						if (InStack[Other] && !Placed[Other] && LevelOf[Other] == 0)
						{
							LevelOf[Other] = LevelOf[EdgeIndex];
							if (!IsOpen(Graph.Edges[Other]))
							{
								Placed[Other] = 1;
								Queue.push_back(Other);
							}
						}
					}
				}
			}
		}
		// (each point with its road; a node with the road through it that is furthest from the ground, so a deck's end moves
		// with the deck and the road leading on to it follows)
		std::vector<int32_t> LevelAt(NumUnknowns, 0);
		std::vector<uint8_t> NodeSet(NumNodes, 0);
		std::vector<int32_t> Levels;
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			if (!InStack[EdgeIndex])
			{
				continue;
			}
			const int32_t Level = LevelOf[EdgeIndex];
			Levels.push_back(Level);
			for (int32_t i = 1; i + 1 < Count(EdgeIndex); ++i)
			{
				LevelAt[U(EdgeIndex, i)] = Level;
			}
			for (const int32_t NodeIndex : { Graph.Edges[EdgeIndex].StartNode, Graph.Edges[EdgeIndex].EndNode })
			{
				if (!NodeSet[NodeIndex] || std::abs(Level) > std::abs(LevelAt[NodeIndex]))
				{
					LevelAt[NodeIndex] = Level;
					NodeSet[NodeIndex] = 1;
				}
			}
		}
		std::sort(Levels.begin(), Levels.end(), [](int32_t A, int32_t B) { return (A < 0) != (B < 0) ? A >= 0 : std::abs(A) < std::abs(B); });
		Levels.erase(std::unique(Levels.begin(), Levels.end()), Levels.end());
		Levels.erase(std::remove(Levels.begin(), Levels.end(), 0), Levels.end());
		if (!Levels.empty())
		{
			Levels.push_back(AllLevels);	// (then all of them together, from where they were laid, so a lower one can make room)
		}

		// each piece's grade rule: a tunnel's, a span's (its class's, never under SpanGrade) or the open road's clipped limit;
		// a span joining a roundabout levels out over its landing before the ring, as the open roads do (RoadHeights)
		std::vector<uint8_t> OnRing(NumNodes, 0);
		for (const RoadEdge& Edge : Graph.Edges)
		{
			if (Edge.bRoundabout)
			{
				OnRing[Edge.StartNode] = OnRing[Edge.EndNode] = 1;
			}
		}
		auto GradeOf = [&](int32_t EdgeIndex, int32_t i)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			const RoadDesign& Rules = In.Design[EdgeIndex];
			const bool bSpan = Edge.bTunnel || Edge.bBridge || Edge.Layer != 0;
			double Grade = Edge.bTunnel ? TunnelGrade : bSpan ? std::max({ static_cast<double>(Rules.MaxGrade), static_cast<double>(Rules.MaxGradeMountain), SpanGrade }) : In.GradeLimit[EdgeIndex][i];
			if (bSpan && Edge.Template == RoadTemplate::Roundabout)
			{
				Grade = std::min(Grade, static_cast<double>(RingGrade));	// (a ring in a tunnel or on a deck: level all round, as one on the ground)
			}
			if (bSpan && !Edge.bRoundabout && (OnRing[Edge.StartNode] || OnRing[Edge.EndNode]))
			{
				double Before = 0.0, Total = 0.0;
				for (int32_t k = 0; k + 1 < Count(EdgeIndex); ++k)
				{
					Before += k < i ? Length(EdgeIndex, k) : 0.0;
					Total += Length(EdgeIndex, k);
				}
				const double After = Total - Before - Length(EdgeIndex, i);
				if ((OnRing[Edge.StartNode] && Before < Rules.LandingLength) || (OnRing[Edge.EndNode] && After < Rules.LandingLength))
				{
					Grade = std::min(Grade, static_cast<double>(Rules.LandingGrade));
				}
			}
			return Grade;
		};

		int32_t RealLow = 0, Turned = 0;
		const bool bTrace = std::getenv("GEODRIVE_STACKLOG") != nullptr;	// (for finding solver problems: each stack's solve, round by round, in the log)
		const double Deadline = Seconds() + In.Budget;
		int32_t NumRoads = 0;
		std::vector<double> Active(NumUnknowns, 0.0);
		std::string LevelLog;
		for (size_t LevelIndex = 0; LevelIndex < Levels.size(); ++LevelIndex)
		{
			const int32_t Level = Levels[LevelIndex];
			int32_t LevelPoints = 0;
			for (int32_t Point = 0; Point < NumUnknowns; ++Point)
			{
				Active[Point] = Level == AllLevels || LevelAt[Point] == Level ? InvW[Point] : 0.0;
				LevelPoints += Active[Point] > 0.0 ? 1 : 0;
			}
			for (Stack& S : Stacks)
			{
				S.Rows.clear();
			}
			NumRoads = 0;

			// --- 6. the rules of each stack (the points of this level move; the rest are where they were laid) ---
			auto AddRow = [&](Stack& S, std::initializer_list<int32_t> Index, std::initializer_list<double> Coefficient, double Bound, double Weight, bool /*bEquality*/, uint8_t What)
			{
				Row R;
				R.What = What;
				double Largest = 0.0;
				bool bMoves = false;
				for (const int32_t I : Index)
				{
					R.Index[R.Size] = I;
					R.Coefficient[R.Size] = Coefficient.begin()[R.Size];
					Largest = std::max(Largest, std::abs(R.Coefficient[R.Size]));
					bMoves |= Active[I] > 0.0;
					++R.Size;
				}
				if (!bMoves || Largest <= 0.0)
				{
					return;	// (nothing it holds can move)
				}
				// (every rule in cm: a curve's coefficients are 1/cm², and left so its weight would mean nothing)
				const double Scale = 1.0 / Largest;
				for (int32_t i = 0; i < R.Size; ++i)
				{
					R.Coefficient[i] *= Scale;
				}
				R.Bound = Bound * Scale;
				R.Weight = Weight;
				S.Rows.push_back(R);
			};
			std::vector<uint8_t> SeaDone(NumUnknowns, 0);
			for (Stack& S : Stacks)
			{
				for (const int32_t EdgeIndex : S.Edges)
				{
					const RoadEdge& Edge = Graph.Edges[EdgeIndex];
					const RoadDesign& Rules = In.Design[EdgeIndex];
					const int32_t N = Count(EdgeIndex);
					// (a span: a tunnel, a bridge or a ramp on another level: its class's grade and curves, at a price, since its
					// heights are nobody's measurement; a road on the ground keeps what it does already)
					const bool bSpan = Edge.bTunnel || Edge.bBridge || Edge.Layer != 0;
					const double Strength = bSpan ? SteepWeight : HardWeight;
					++NumRoads;
					// the grade of every piece, both ways
					for (int32_t i = 0; i + 1 < N; ++i)
					{
						const int32_t A = U(EdgeIndex, i), B = U(EdgeIndex, i + 1);
						const double L = Length(EdgeIndex, i);
						if (L < 1.0)
						{
							continue;
						}
						double Grade = GradeOf(EdgeIndex, i);
						if (!bSpan)
						{
							Grade = std::max(Grade, std::abs(X0[B] - X0[A]) / L * KeepGrade);
						}
						AddRow(S, { A, B }, { -1.0, 1.0 }, -Grade * L, Strength, false, 0);
						AddRow(S, { A, B }, { 1.0, -1.0 }, -Grade * L, Strength, false, 0);
						if (bSpan)
						{
							AddRow(S, { A, B }, { -1.0, 1.0 }, -AbsurdGrade * L, HardWeight, false, 0);
							AddRow(S, { A, B }, { 1.0, -1.0 }, -AbsurdGrade * L, HardWeight, false, 0);
						}
					}
					// its crests and dips no sharper than its class allows (K: m of road per 1% of grade change)
					for (int32_t i = 1; i + 1 < N; ++i)
					{
						const int32_t A = U(EdgeIndex, i - 1), B = U(EdgeIndex, i), C = U(EdgeIndex, i + 1);
						const double LAB = Length(EdgeIndex, i - 1), LBC = Length(EdgeIndex, i);
						if (LAB < 1.0 || LBC < 1.0)
						{
							continue;
						}
						double Coefficient[3];
						BendCoefficients(LAB, LBC, Coefficient);
						const double Now = Coefficient[0] * X0[A] + Coefficient[1] * X0[B] + Coefficient[2] * X0[C];
						double Crest = 1.0e-4 / Rules.CrestK, Sag = 1.0e-4 / Rules.SagK;
						if (!bSpan)
						{
							Crest = std::max(Crest, -Now * KeepCurve);
							Sag = std::max(Sag, Now * KeepCurve);
						}
						AddRow(S, { A, B, C }, { Coefficient[0], Coefficient[1], Coefficient[2] }, -Crest, Strength, false, 1);
						AddRow(S, { A, B, C }, { -Coefficient[0], -Coefficient[1], -Coefficient[2] }, -Sag, Strength, false, 1);
					}
					// above the sea
					for (int32_t i = 0; i < N; ++i)
					{
						const int32_t P = U(EdgeIndex, i);
						if (Active[P] > 0.0 && !SeaDone[P])
						{
							SeaDone[P] = 1;
							AddRow(S, { P }, { 1.0 }, SeaFloor, HardWeight, false, 3);
						}
					}
				}
			}
			// the crests and dips where one road carries on into the next in a line (a bridge's end into the road beyond it): no
			// sharper than the gentler of the two allows, as along each road, or a deck lifted for its clearance ends in a hump
			std::vector<uint8_t> NodeDone(NumNodes, 0);
			for (Stack& S : Stacks)
			{
				for (const int32_t EdgeIndex : S.Edges)
				{
					for (const int32_t NodeIndex : { Graph.Edges[EdgeIndex].StartNode, Graph.Edges[EdgeIndex].EndNode })
					{
						if (NodeDone[NodeIndex])
						{
							continue;
						}
						NodeDone[NodeIndex] = 1;
						struct Arm { int32_t Edge; int32_t Next; double Length; Vec2 Direction; };
						std::vector<Arm> Arms;
						for (const int32_t Other : Graph.Nodes[NodeIndex].Edges)
						{
							const int32_t N = Count(Other);
							if (!InStack[Other] || StackOf[Other] != StackOf[EdgeIndex] || N < 2)
							{
								continue;
							}
							for (const bool bAtStart : { true, false })
							{
								if ((bAtStart ? Graph.Edges[Other].StartNode : Graph.Edges[Other].EndNode) != NodeIndex)
								{
									continue;
								}
								const Vec2 From = bAtStart ? Points[Other][0] : Points[Other].back();
								const Vec2 To = bAtStart ? Points[Other][1] : Points[Other][N - 2];
								Arms.push_back({ Other, U(Other, bAtStart ? 1 : N - 2), Distance(From, To), (To - From).Normal() });
							}
						}
						for (size_t i = 0; i < Arms.size(); ++i)
						{
							for (size_t j = i + 1; j < Arms.size(); ++j)
							{
								const Arm& A = Arms[i];
								const Arm& C = Arms[j];
								if (-Dot(A.Direction, C.Direction) < 0.87 || A.Length < 1.0 || C.Length < 1.0)
								{
									continue;	// (only roads carrying on in a line, within 30 degrees)
								}
								const RoadEdge& EA = Graph.Edges[A.Edge];
								const RoadEdge& EC = Graph.Edges[C.Edge];
								const bool bSpan = EA.bTunnel || EA.bBridge || EA.Layer != 0 || EC.bTunnel || EC.bBridge || EC.Layer != 0;
								double Coefficient[3];
								BendCoefficients(A.Length, C.Length, Coefficient);
								const int32_t B = U(A.Edge, Graph.Edges[A.Edge].StartNode == NodeIndex ? 0 : Count(A.Edge) - 1);
								const double Now = Coefficient[0] * X0[A.Next] + Coefficient[1] * X0[B] + Coefficient[2] * X0[C.Next];
								double Crest = 1.0e-4 / std::min(In.Design[A.Edge].CrestK, In.Design[C.Edge].CrestK);
								double Sag = 1.0e-4 / std::min(In.Design[A.Edge].SagK, In.Design[C.Edge].SagK);
								if (!bSpan)
								{
									Crest = std::max(Crest, -Now * KeepCurve);
									Sag = std::max(Sag, Now * KeepCurve);
								}
								const double Strength = bSpan ? SteepWeight : HardWeight;
								AddRow(S, { A.Next, B, C.Next }, { Coefficient[0], Coefficient[1], Coefficient[2] }, -Crest, Strength, false, 1);
								AddRow(S, { A.Next, B, C.Next }, { -Coefficient[0], -Coefficient[1], -Coefficient[2] }, -Sag, Strength, false, 1);
							}
						}
					}
				}
			}
			// a measured road with leeway one way still never goes the other way
			std::vector<uint8_t> GroundDone(NumUnknowns, 0);
			for (Stack& S : Stacks)
			{
				for (const int32_t EdgeIndex : S.Edges)
				{
					for (int32_t i = 0; i < Count(EdgeIndex); ++i)
					{
						const int32_t P = U(EdgeIndex, i);
						if (!Measured[P] || !May[P] || Active[P] <= 0.0 || GroundDone[P] || (KindOf[P] != Kind::Junction && KindOf[P] != Kind::Open))
						{
							continue;
						}
						GroundDone[P] = 1;
						if (May[P] == Lifts)
						{
							AddRow(S, { P }, { 1.0 }, X0[P] - BeyondMeasured, HardWeight, false, 5);
						}
						else if (May[P] == Sinks)
						{
							AddRow(S, { P }, { -1.0 }, -(X0[P] + BeyondMeasured), HardWeight, false, 5);
						}
					}
				}
			}
			// a truck's height between the two roads of every pair
			for (const LevelPair& Pair : Pairs)
			{
				// (only while the road it moves is laid: the deck over, or the tunnel under; the ground never makes room for a deck)
				if (Level != AllLevels && ((Level > 0 && LevelOf[Pair.UpperEdge] != Level) || (Level < 0 && LevelOf[Pair.LowerEdge] != Level) || Level == 0))
				{
					continue;
				}
				Stack& S = Stacks[StackOf[Pair.UpperEdge]];
				const int32_t UA = U(Pair.UpperEdge, Pair.UpperSegment), UB = U(Pair.UpperEdge, Pair.UpperSegment + 1);
				const int32_t LA = U(Pair.LowerEdge, Pair.LowerSegment), LB = U(Pair.LowerEdge, Pair.LowerSegment + 1);
				// (with the new road stack, a low tunnel that is really low stays as it is. Where the road over a tunnel is measured
				// (the scan), and the tunnel running straight between its two ends would pass under it with RealLeast or more, that is
				// the room the real one has: it is asked for no more, and not coaxed deeper. Held to MinClearance regardless, a 40 m
				// tunnel under a road 4 m over its mouths sagged 3 m and climbed 41% to its mouth: Boulevard du Larvotto, the bump the
				// owner found. Less room than RealLeast is the data's fault, and the rule holds as it was)
				double Least = MinClearance;
				bool bReal = false;
				const RoadEdge& Over = Graph.Edges[Pair.UpperEdge];
				const RoadEdge& Under = Graph.Edges[Pair.LowerEdge];
				// (and which of the two is on top comes from their heights where those are clearly apart. The map's layers are a
				// local hint: Tunnel Albert II is tagged a layer under Tunnel Rainier III and passes 27 m over it; held under it by
				// the tags, it dived 33 m below its own line, 11% down and back up, in a tunnel that runs straight at 5.6%. Where
				// the one the map puts under already stands MinClearance or more OVER the other, the two keep that order)
				const double Now = (1.0 - Pair.UpperT) * X0[UA] + Pair.UpperT * X0[UB] - (1.0 - Pair.LowerT) * X0[LA] - Pair.LowerT * X0[LB];
				if (Now <= -MinClearance)
				{
					AddRow(S, { LA, LB, UA, UB }, { 1.0 - Pair.LowerT, Pair.LowerT, -(1.0 - Pair.UpperT), -Pair.UpperT }, MinClearance, ShortWeight, false, 2);
					++Turned;
					continue;
				}
				if (Under.bTunnel && Over.bMeasured && !Over.bTunnel && !Over.bBridge)
				{
					const std::vector<Vec2>& P = In.Points[Pair.LowerEdge];
					double Length = 0.0, To = 0.0;
					for (int32_t i = 0; i + 1 < static_cast<int32_t>(P.size()); ++i)
					{
						const double Step = Distance(P[i], P[i + 1]);
						To += i < Pair.LowerSegment ? Step : i == Pair.LowerSegment ? Step * Pair.LowerT : 0.0;
						Length += Step;
					}
					const double Straight = X0[U(Pair.LowerEdge, 0)] + (X0[U(Pair.LowerEdge, static_cast<int32_t>(P.size()) - 1)] - X0[U(Pair.LowerEdge, 0)]) * (Length > 1.0 ? To / Length : 0.0);
					const double Room = (1.0 - Pair.UpperT) * X0[UA] + Pair.UpperT * X0[UB] - Straight;
					if (Room >= RealLeast && Room < MinClearance)
					{
						Least = Room;
						bReal = true;
						++RealLow;
					}
				}
				AddRow(S, { UA, UB, LA, LB }, { 1.0 - Pair.UpperT, Pair.UpperT, -(1.0 - Pair.LowerT), -Pair.LowerT }, Least, ShortWeight, false, 2);
				if (!bReal)
				{
					AddRow(S, { UA, UB, LA, LB }, { 1.0 - Pair.UpperT, Pair.UpperT, -(1.0 - Pair.LowerT), -Pair.LowerT }, BridgeClearance, PreferWeight, false, 2);
				}
			}
			// overlapping surfaces one surface: no further apart than they already are (the main solve ties them, but the grade
			// limits after it can part them a little, and held exactly together here they would contradict the grades)
			for (const OverlapTie& Tie : In.Ties)
			{
				if (InStack[Tie.PointEdge] && InStack[Tie.OtherEdge])
				{
					const double Now = X0[Tie.Point] - (1.0 - Tie.T) * X0[Tie.A] - Tie.T * X0[Tie.B];
					const double Apart = std::abs(Now) * KeepGrade + 0.5;
					Stack& S = Stacks[StackOf[Tie.PointEdge]];
					AddRow(S, { Tie.Point, Tie.A, Tie.B }, { 1.0, -(1.0 - Tie.T), -Tie.T }, -Apart, TieWeight, false, 4);
					AddRow(S, { Tie.Point, Tie.A, Tie.B }, { -1.0, 1.0 - Tie.T, Tie.T }, -Apart, TieWeight, false, 4);
				}
			}

			// --- 6b. solve, each stack on its own ---
			std::vector<int32_t> InnerK(NumUnknowns, -1);	// (each inner point's place along its road: the solver's band)
			for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
			{
				if (InStack[EdgeIndex])
				{
					for (int32_t i = 1; i + 1 < Count(EdgeIndex); ++i)
					{
						InnerK[U(EdgeIndex, i)] = i - 1;
					}
				}
			}
			// (each level an even share of the time left)
			const double LevelDeadline = Seconds() + (Deadline - Seconds()) / static_cast<double>(Levels.size() - LevelIndex);
			ParallelFor(static_cast<int32_t>(Stacks.size()), [&](int32_t Index)
			{
				Stack& S = Stacks[Index];
				SolveStack(S, X, Active, InnerK, bTrace, LevelDeadline);
				// a grade or curve rule still broken by more than EscalateShort is dearer next time round (each pass a factor of
				// EscalateBy, never past EscalateCap, so clearance and the sea still win): a road that carries on past what a compromise
				// left it (a ramp squeezed into a short climb by a road over it) makes the points at its ends give way instead
				for (int32_t Pass = 0; Pass < EscalatePasses && Seconds() < LevelDeadline; ++Pass)
				{
					int32_t Dearer = 0;
					for (Row& Rule : S.Rows)
					{
						if (Rule.What > 1 || Rule.Weight >= EscalateCap)
						{
							continue;
						}
						double Residual = Rule.Bound;
						for (int32_t i = 0; i < Rule.Size; ++i)
						{
							Residual -= Rule.Coefficient[i] * X[Rule.Index[i]];
						}
						if (Residual > EscalateShort)
						{
							Rule.Weight = std::min(Rule.Weight * EscalateBy, EscalateCap);
							++Dearer;
						}
					}
					if (Dearer == 0)
					{
						break;
					}
					SolveStack(S, X, Active, InnerK, bTrace, LevelDeadline);
				}
			});
			if (bTrace)
			{
				for (size_t i = 0; i < Stacks.size(); ++i)
				{
					const Stack& S = Stacks[i];
					if (S.Edges.size() >= 20 || !S.bSettled)
					{
						Log(Format("[Stacks] stack %d: %d roads, %d points, %d rules, %d rounds, %d cg iterations%s; primal/dual by round%s", static_cast<int32_t>(i), static_cast<int32_t>(S.Edges.size()),
							S.Points, static_cast<int32_t>(S.Rows.size()), S.Rounds, S.Iterations, S.bSettled ? "" : " (not settled)", S.Trace.c_str()));
					}
				}
			}

			LevelLog += Format("%s%d: %d points", LevelLog.empty() ? "" : ", ", Level, LevelPoints);
		}
		Log("[Heights] stacks laid level by level (level: points that move): " + LevelLog);

		// --- 7. what came of it ---
		int32_t NumRows = 0, NumPoints = 0, MostRounds = 0, Unsettled = 0;
		for (const Stack& S : Stacks)
		{
			NumRows += static_cast<int32_t>(S.Rows.size());
			NumPoints += S.Points;
			MostRounds = std::max(MostRounds, S.Rounds);
			Unsettled += S.bSettled ? 0 : 1;
		}
		struct Short { double By; std::string Text; };
		std::vector<Short> Shorts;
		auto Named = [](const std::string& Name) { return Name.empty() ? std::string("unnamed") : Name; };
		for (const LevelPair& Pair : Pairs)
		{
			const double Upper = Lerp(X[U(Pair.UpperEdge, Pair.UpperSegment)], X[U(Pair.UpperEdge, Pair.UpperSegment + 1)], Pair.UpperT);
			const double Lower = Lerp(X[U(Pair.LowerEdge, Pair.LowerSegment)], X[U(Pair.LowerEdge, Pair.LowerSegment + 1)], Pair.LowerT);
			// (apart either way round: where the heights turned the map's order over, the pair is clear the other way)
			const double By = MinClearance - std::abs(Upper - Lower);
			if (By <= ShortTolerance)
			{
				continue;
			}
			const RoadEdge& Up = Graph.Edges[Pair.UpperEdge];
			const RoadEdge& Down = Graph.Edges[Pair.LowerEdge];
			const Vec2 At = Points[Pair.UpperEdge][Pair.UpperSegment] + (Points[Pair.UpperEdge][Pair.UpperSegment + 1] - Points[Pair.UpperEdge][Pair.UpperSegment]) * Pair.UpperT;
			Shorts.push_back({ By, Format("[Heights]   %s %s (layer %d%s%s) over %s %s (layer %d%s%s): %.1f m clear where %.1f m is needed, at x %.0f y %.0f",
				Named(Up.Name).c_str(), Up.Highway.c_str(), Up.Layer, Up.bBridge ? ", bridge" : "", Up.bTunnel ? ", tunnel" : "",
				Named(Down.Name).c_str(), Down.Highway.c_str(), Down.Layer, Down.bBridge ? ", bridge" : "", Down.bTunnel ? ", tunnel" : "",
				(Upper - Lower) / 100.0, MinClearance / 100.0, At.X, At.Y) });
		}
		std::sort(Shorts.begin(), Shorts.end(), [](const Short& L, const Short& R) { return L.By > R.By; });
		int32_t JunctionsMoved = 0, StillSteep = 0;
		double MostMoved = 0.0;
		std::vector<std::pair<double, int32_t>> Moves;
		for (int32_t NodeIndex = 0; NodeIndex < NumNodes; ++NodeIndex)
		{
			if (KindOf[NodeIndex] == Kind::Junction && std::abs(X[NodeIndex] - X0[NodeIndex]) > 50.0)
			{
				++JunctionsMoved;
				MostMoved = std::max(MostMoved, std::abs(X[NodeIndex] - X0[NodeIndex]));
				Moves.emplace_back(X[NodeIndex] - X0[NodeIndex], NodeIndex);
			}
		}
		if (bTrace)
		{
			std::sort(Moves.begin(), Moves.end(), [](const auto& L, const auto& R) { return std::abs(L.first) > std::abs(R.first); });
			for (size_t i = 0; i < Moves.size() && i < 8; ++i)
			{
				std::string Roads;
				for (const int32_t EdgeIndex : Graph.Nodes[Moves[i].second].Edges)
				{
					const RoadEdge& Edge = Graph.Edges[EdgeIndex];
					Roads += Format("%s%s %s (layer %d%s%s)", Roads.empty() ? "" : ", ", Named(Edge.Name).c_str(), Edge.Highway.c_str(), Edge.Layer, Edge.bBridge ? ", bridge" : "", Edge.bTunnel ? ", tunnel" : "");
				}
				Log(Format("[Stacks] junction %d moved %.1f m at x %.0f y %.0f: %s", Moves[i].second, Moves[i].first / 100.0, Graph.Nodes[Moves[i].second].Position.X, Graph.Nodes[Moves[i].second].Position.Y, Roads.c_str()));
			}
		}
		// what is still too steep in the tunnels (each road against its own rule, as its grade rows had it)
		for (int32_t EdgeIndex = 0; EdgeIndex < NumEdges; ++EdgeIndex)
		{
			const RoadEdge& Edge = Graph.Edges[EdgeIndex];
			if (InStack[EdgeIndex] != 1 || !Edge.bTunnel)
			{
				continue;
			}
			for (int32_t i = 0; i + 1 < Count(EdgeIndex); ++i)
			{
				const double L = Length(EdgeIndex, i);
				StillSteep += L >= 1.0 && std::abs(X[U(EdgeIndex, i + 1)] - X[U(EdgeIndex, i)]) > GradeOf(EdgeIndex, i) * L * 1.02 + 1.0 ? 1 : 0;
			}
		}
		Log(Format("[Heights] stacks: %d stacks (%d points, %d roads, %d level pairs, %d rules), %d rounds at most, %d not settled; %d pairs still short (worst %.1f m), %d tunnel pieces still too steep, %d junctions moved over 0.5 m (most %.1f m), %.2f s",
			static_cast<int32_t>(Stacks.size()), NumPoints, NumRoads, static_cast<int32_t>(Pairs.size()), NumRows, MostRounds, Unsettled,
			static_cast<int32_t>(Shorts.size()), Shorts.empty() ? 0.0 : Shorts[0].By / 100.0, StillSteep, JunctionsMoved, MostMoved / 100.0, Seconds() - Start));
		Log(Format("[Heights] stacks: %d rules where a tunnel keeps the room it really has under a measured road (%.1f to %.1f m), running straight between its ends;"
			" %d where the road the map puts under stands %.0f m or more over the other, and stays there", RealLow, RealLeast / 100.0, MinClearance / 100.0, Turned, MinClearance / 100.0));
		for (size_t i = 0; i < Shorts.size() && i < 10; ++i)
		{
			Log(bTrace ? "[Stacks] short: " + Shorts[i].Text.substr(12) : Shorts[i].Text);
		}
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadStacks() { return __DATE__ " " __TIME__; }
}
