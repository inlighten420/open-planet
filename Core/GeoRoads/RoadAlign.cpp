// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadAlign.h"
#include "RoadDesign.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace georoads
{
	const char* BuildStampRoadAlign();

	namespace
	{
		constexpr double Pi = 3.14159265358979;
		constexpr double Step = 2.0;	// m between the samples a street is laid on
		constexpr double CorridorMin = 1.5;	// m either side of the map's line, at least / at most: the road's half width between (its real
		constexpr double RetryCorridor = 8.0;	// m: the most room a street gets on its second try (a bend its vehicle can't turn in the first)
		constexpr double CorridorMax = 4.0;	// centre line can be anywhere on the carriageway; a road is widened on its tightest bends)
		constexpr double MiddlePull = 1.0e-3;	// how hard the line is pulled to the map's (against how smooth): it leaves it only where its turning has to
		constexpr double JunctionHold = 0.5;	// m a junction may be from where the map has it
		constexpr double MinRadius = 6.0;	// m: the tightest a car turns (its centre line); a street's own limit is its design's (RoadDesign
		// MinRadius) where the map's line is no tighter (its bend tag), never under this
		constexpr double StraightOn = 35.0 * Pi / 180.0;	// a road carries on through a junction when it bends less than this there
		constexpr double Hairpin = 170.0 * Pi / 180.0;	// or more, up to this, when it is the road's only way on there
		constexpr int32_t Rounds = 40;	// sideways steps at most, each at most Move (m): the turning is linear in a small step, so a few dozen
		constexpr double Move = 0.5;	// small ones walk to the answer where one big one breaks down on a hairpin (its offset lines fold)
		constexpr double Thin = 0.03;	// m: the laid line keeps the points it needs to stay this close to its samples
		constexpr double LooseReach = 3.5;	// m: another road's loose end this near a street's map line holds it there (as a junction is held),
		// so a driveway drawn up to a road but not joined to it isn't left short when the road is laid

		double Seconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		double Wrap(double A)
		{
			while (A > Pi)
			{
				A -= 2.0 * Pi;
			}
			while (A < -Pi)
			{
				A += 2.0 * Pi;
			}
			return A;
		}

		/** One end of a piece: the edge, and 0 for its first point or 1 for its last */
		using End = std::pair<int32_t, int32_t>;

		/** A street: its pieces in order, each with whether it runs backwards in it */
		struct Stroke
		{
			std::vector<std::pair<int32_t, bool>> Pieces;
		};

		/** The heading leaving a piece's end over its first `Reach` cm */
		double Away(const RoadEdge& Edge, int32_t Which, double Reach = 1000.0)
		{
			const std::vector<Vec2>& P = Edge.Points;
			const int32_t N = static_cast<int32_t>(P.size());
			auto At = [&](int32_t k) { return Which == 0 ? P[k] : P[N - 1 - k]; };
			double D = 0.0;
			int32_t k = 1;
			for (; k < N; ++k)
			{
				D += Distance(At(k - 1), At(k));
				if (D >= Reach)
				{
					break;
				}
			}
			const Vec2 V = At(std::min(k, N - 1)) - At(0);
			return std::atan2(V.Y, V.X);
		}

		bool Joinable(const RoadEdge& Edge)
		{
			return !Edge.bRoundabout && Edge.StartNode != Edge.EndNode && Edge.Points.size() >= 2;
		}

		/** Pieces joined through junctions where the same road carries on nearly straight (the pair that bends least first); then
		 *  a road's only continuation of itself, however sharply it bends (a hairpin with a side road at its apex is still one street) */
		std::vector<Stroke> Strokes(const RoadGraph& Graph)
		{
			const int32_t NumEdges = static_cast<int32_t>(Graph.Edges.size());
			auto Name = [&](int32_t e) { const RoadEdge& R = Graph.Edges[e]; return R.Name.empty() ? "~" + R.Highway : R.Name; };
			std::map<End, End> Link;
			for (const RoadNode& Node : Graph.Nodes)
			{
				std::vector<End> Ends;
				for (const int32_t e : Node.Edges)
				{
					if (Joinable(Graph.Edges[e]))
					{
						const RoadEdge& R = Graph.Edges[e];
						const RoadNode* Start = &Graph.Nodes[R.StartNode];
						Ends.push_back({ e, Start == &Node ? 0 : 1 });
					}
				}
				struct Pair { double Bend; End X, Y; };
				std::vector<Pair> Cands;
				for (size_t a = 0; a < Ends.size(); ++a)
				{
					for (size_t b = a + 1; b < Ends.size(); ++b)
					{
						if (Ends[a].first == Ends[b].first || Name(Ends[a].first) != Name(Ends[b].first))
						{
							continue;
						}
						const double In = Away(Graph.Edges[Ends[a].first], Ends[a].second) + Pi;	// (towards the node)
						const double Out = Away(Graph.Edges[Ends[b].first], Ends[b].second);
						Cands.push_back({ std::abs(Wrap(Out - In)), Ends[a], Ends[b] });
					}
				}
				std::sort(Cands.begin(), Cands.end(), [](const Pair& A, const Pair& B) { return A.Bend < B.Bend; });
				auto Free = [&](const End& E) { return Link.find(E) == Link.end(); };
				for (const Pair& C : Cands)
				{
					if (C.Bend < StraightOn && Free(C.X) && Free(C.Y))
					{
						Link[C.X] = C.Y;
						Link[C.Y] = C.X;
					}
				}
				for (const Pair& C : Cands)
				{
					if (!Free(C.X) || !Free(C.Y) || C.Bend > Hairpin)
					{
						continue;
					}
					int32_t Ways = 0;
					for (const Pair& O : Cands)
					{
						const bool bTouches = O.X == C.X || O.Y == C.X || O.X == C.Y || O.Y == C.Y;
						Ways += bTouches && Free(O.X) && Free(O.Y) ? 1 : 0;
					}
					if (Ways == 1)
					{
						Link[C.X] = C.Y;
						Link[C.Y] = C.X;
					}
				}
			}
			std::vector<uint8_t> Seen(NumEdges, 0);
			std::vector<Stroke> Out;
			for (int32_t i = 0; i < NumEdges; ++i)
			{
				if (Seen[i] || !Joinable(Graph.Edges[i]))
				{
					continue;
				}
				// (walk back to a start, then forward)
				End Cur(i, 0);
				for (int32_t Guard = 0; Guard < NumEdges; ++Guard)
				{
					const auto L = Link.find(Cur);
					if (L == Link.end() || L->second.first == i)
					{
						break;
					}
					Cur = { L->second.first, 1 - L->second.second };
				}
				Stroke S;
				int32_t Piece = Cur.first, Enter = Cur.second;
				while (true)
				{
					Seen[Piece] = 1;
					S.Pieces.push_back({ Piece, Enter == 1 });
					const auto L = Link.find({ Piece, 1 - Enter });
					if (L == Link.end() || Seen[L->second.first])
					{
						break;
					}
					Piece = L->second.first;
					Enter = L->second.second;
				}
				Out.push_back(std::move(S));
			}
			return Out;
		}

		// --- geometry along a line (m) ---

		std::vector<Vec2> Resample(const std::vector<Vec2>& P, double Spacing)
		{
			std::vector<double> S(P.size(), 0.0);
			for (size_t i = 1; i < P.size(); ++i)
			{
				S[i] = S[i - 1] + Distance(P[i - 1], P[i]);
			}
			const int32_t N = std::max(2, static_cast<int32_t>(std::lround(S.back() / Spacing)) + 1);
			std::vector<Vec2> Out(N);
			size_t Seg = 0;
			for (int32_t k = 0; k < N; ++k)
			{
				const double T = S.back() * k / (N - 1);
				while (Seg + 2 < P.size() && S[Seg + 1] < T)
				{
					++Seg;
				}
				const double Len = S[Seg + 1] - S[Seg];
				const double W = Len > 1.0e-12 ? std::clamp((T - S[Seg]) / Len, 0.0, 1.0) : 0.0;
				Out[k] = P[Seg] + (P[Seg + 1] - P[Seg]) * W;
			}
			return Out;
		}

		/** A Gaussian of Sigma samples along the line, its ends kept (mirrored past them so they don't pull in) */
		std::vector<Vec2> Smooth(const std::vector<Vec2>& P, double Sigma)
		{
			const int32_t N = static_cast<int32_t>(P.size());
			if (N < 5)
			{
				return P;
			}
			const int32_t K = std::min(static_cast<int32_t>(3 * Sigma) + 1, N - 2);
			std::vector<double> W(2 * K + 1);
			double Sum = 0.0;
			for (int32_t t = -K; t <= K; ++t)
			{
				Sum += W[t + K] = std::exp(-0.5 * (t / Sigma) * (t / Sigma));
			}
			auto Padded = [&](int32_t i) { return i < 0 ? P[0] * 2.0 - P[-i] : i >= N ? P[N - 1] * 2.0 - P[2 * N - 2 - i] : P[i]; };
			std::vector<Vec2> Out(N);
			for (int32_t i = 0; i < N; ++i)
			{
				Vec2 A;
				for (int32_t t = -K; t <= K; ++t)
				{
					A = A + Padded(i + t) * (W[t + K] / Sum);
				}
				Out[i] = A;
			}
			Out[0] = P[0];
			Out[N - 1] = P[N - 1];
			return Out;
		}

		std::vector<Vec2> Normals(const std::vector<Vec2>& P)
		{
			const int32_t N = static_cast<int32_t>(P.size());
			std::vector<Vec2> Out(N);
			for (int32_t i = 0; i < N; ++i)
			{
				const Vec2 T = (i == 0 ? P[1] - P[0] : i == N - 1 ? P[N - 1] - P[N - 2] : (P[i + 1] - P[i - 1]) * 0.5).Normal();
				Out[i] = Vec2(-T.Y, T.X);
			}
			return Out;
		}

		/** The signed turning (1/m) at every inner point (left positive), 0 at the ends */
		std::vector<double> Turning(const std::vector<Vec2>& P)
		{
			const int32_t N = static_cast<int32_t>(P.size());
			std::vector<double> K(N, 0.0);
			for (int32_t i = 1; i + 1 < N; ++i)
			{
				const Vec2 A = P[i] - P[i - 1], B = P[i + 1] - P[i];
				const double Turn = Wrap(std::atan2(B.Y, B.X) - std::atan2(A.Y, A.X));
				K[i] = Turn / std::max(0.5 * (A.Size() + B.Size()), 1.0e-9);
			}
			return K;
		}

		/** Where the line crosses the normal through P (signed, along Nrm): the nearest crossing within Reach; else the line's
		 *  nearest point, along Nrm (a line cutting inside a hairpin can pass the map's line without its normal meeting it) */
		double OffsetTo(const std::vector<Vec2>& Line, const Vec2& P, const Vec2& Nrm, double Reach = 15.0)
		{
			double Best = 1.0e30;
			bool bHit = false;
			for (size_t s = 0; s + 1 < Line.size(); ++s)
			{
				const Vec2 E = Line[s + 1] - Line[s];
				const double Den = Nrm.X * E.Y - Nrm.Y * E.X;
				if (std::abs(Den) <= 1.0e-12)
				{
					continue;
				}
				const Vec2 R = Line[s] - P;
				const double T = (R.X * E.Y - R.Y * E.X) / Den;
				const double U = (R.X * Nrm.Y - R.Y * Nrm.X) / Den;
				if (U >= -1.0e-9 && U <= 1.0 + 1.0e-9 && std::abs(T) <= Reach && std::abs(T) < std::abs(Best))
				{
					Best = T;
					bHit = true;
				}
			}
			if (bHit)
			{
				return Best;
			}
			double Near = 1.0e30;
			for (size_t s = 0; s + 1 < Line.size(); ++s)
			{
				const Vec2 E = Line[s + 1] - Line[s];
				const double W = std::clamp(Dot(P - Line[s], E) / std::max(E.SizeSquared(), 1.0e-12), 0.0, 1.0);
				const Vec2 Q = Line[s] + E * W;
				if ((Q - P).SizeSquared() < Near)
				{
					Near = (Q - P).SizeSquared();
					Best = Dot(Q - P, Nrm);
				}
			}
			return Best;
		}

		double DistanceTo(const std::vector<Vec2>& Line, const Vec2& P)
		{
			double Near = 1.0e30;
			for (size_t s = 0; s + 1 < Line.size(); ++s)
			{
				const Vec2 E = Line[s + 1] - Line[s];
				const double W = std::clamp(Dot(P - Line[s], E) / std::max(E.SizeSquared(), 1.0e-12), 0.0, 1.0);
				Near = std::min(Near, (Line[s] + E * W - P).SizeSquared());
			}
			return std::sqrt(Near);
		}

		// --- the fit: a small quadratic problem under bounds ---

		/** A symmetric band matrix (lower half: Lower[i][k] is row i, column i - k) and its Cholesky factor */
		struct Band
		{
			int32_t N = 0, B = 0;
			std::vector<double> A, Inv;
			Band(int32_t InN, int32_t InB) : N(InN), B(InB), A(static_cast<size_t>(InN) * (InB + 1), 0.0) {}
			double& At(int32_t i, int32_t j) { return i >= j ? A[static_cast<size_t>(i) * (B + 1) + (i - j)] : A[static_cast<size_t>(j) * (B + 1) + (j - i)]; }

			void Factor()
			{
				for (int32_t i = 0; i < N; ++i)
				{
					for (int32_t j = std::max(0, i - B); j <= i; ++j)
					{
						double S = At(i, j);
						for (int32_t k = std::max(0, i - B); k < j; ++k)
						{
							S -= At(i, k) * At(j, k);
						}
						At(i, j) = i == j ? std::sqrt(std::max(S, 1.0e-18)) : S / At(j, j);
					}
				}
				Inv.resize(N);
				for (int32_t i = 0; i < N; ++i)
				{
					Inv[i] = 1.0 / At(i, i);
				}
			}

			void Solve(std::vector<double>& X)
			{
				// (the laying's inner loop, straight on the rows as they are stored, row i's entry k its column i - k. Each sample waits
				// on the one before, so what one sample costs is the whole cost: times one over the diagonal, kept from Factor, where
				// it divided: a division is three times a multiplication's wait)
				const double* Under = Inv.data();
				const double* Rows = A.data();
				double* V = X.data();
				const int32_t W = B + 1;
				for (int32_t i = 0; i < N; ++i)
				{
					const double* Row = Rows + static_cast<size_t>(i) * W;
					double S = V[i];
					for (int32_t k = std::min(B, i); k >= 1; --k)
					{
						S -= Row[k] * V[i - k];
					}
					V[i] = S * Under[i];
				}
				for (int32_t i = N - 1; i >= 0; --i)
				{
					double S = V[i];
					const int32_t Last = std::min(B, N - 1 - i);
					for (int32_t k = 1; k <= Last; ++k)
					{
						S -= Rows[static_cast<size_t>(i + k) * W + k] * V[i + k];
					}
					V[i] = S * Under[i];
				}
			}
		};

		/**
		 *  One step of the fit: the sideways move X at every sample within [Lo, Hi] that makes the turning change as little as
		 *  it can, a pull to the map's line (C, along each normal), the turning within Radius (m). The turning after a small move
		 *  is the line's own (Kref) plus a second difference of X, linear in X, so the step is a small quadratic problem with
		 *  bounds, solved by ADMM (OSQP's iteration) on a band matrix: a street costs time in proportion to its length.
		 */
		std::vector<double> Step1(const std::vector<double>& Kref, const std::vector<double>& C, const std::vector<double>& Lo,
			const std::vector<double>& Hi, double H, double Radius)
		{
			const int32_t N = static_cast<int32_t>(Kref.size());
			const double Inv2 = 1.0 / (H * H);
			const double KMax = 1.0 / Radius;
			auto Diag = [&](int32_t i) { return -2.0 * Inv2 + Kref[i] * Kref[i]; };
			// (K: row i of the turning's change for inner i, columns i-1..i+1; D: how the turning changes, rows r at columns r..r+3)
			// (Rho, how hard the bounds pull against the smoothness, sets itself as the step runs: fixed at 1 it was a thousand times the
			// pull to the map's line, so a stretch clear of its bounds crept to its answer: 4 steps in 10 ran all 1500 turns unsettled,
			// 143 of the laying's 146 s. When what is left to settle on one side is over three times the other, Rho moves to even them
			// and the matrix is factored again: cheap, its band is 3)
			constexpr double Sigma = 1.0e-6, Alpha = 1.6, TurnPrice = 500.0;
			double Rho = 1.0;
			std::vector<double> Q(N, 0.0);
			for (int32_t r = 0; r + 3 < N; ++r)
			{
				const double Row[4] = { -Inv2 / H, (Inv2 - Diag(r + 1)) / H, (Diag(r + 2) - Inv2) / H, Inv2 / H };
				const double Dk = (Kref[r + 2] - Kref[r + 1]) / H;
				for (int32_t a = 0; a < 4; ++a)
				{
					Q[r + a] += H * Row[a] * Dk;
				}
			}
			for (int32_t i = 0; i < N; ++i)
			{
				Q[i] -= MiddlePull * C[i];
			}
			auto Build = [&](double ForRho)
			{
				Band B(N, 3);
				for (int32_t r = 0; r + 3 < N; ++r)
				{
					const double Row[4] = { -Inv2 / H, (Inv2 - Diag(r + 1)) / H, (Diag(r + 2) - Inv2) / H, Inv2 / H };
					for (int32_t a = 0; a < 4; ++a)
					{
						for (int32_t b = 0; b <= a; ++b)
						{
							B.At(r + a, r + b) += H * Row[a] * Row[b];
						}
					}
				}
				for (int32_t i = 1; i + 1 < N; ++i)
				{
					const double Row[3] = { Inv2, Diag(i), Inv2 };
					for (int32_t a = 0; a < 3; ++a)
					{
						for (int32_t b = 0; b <= a; ++b)
						{
							B.At(i - 1 + a, i - 1 + b) += ForRho * Row[a] * Row[b];
						}
					}
				}
				for (int32_t i = 0; i < N; ++i)
				{
					B.At(i, i) += MiddlePull + Sigma + ForRho;
				}
				B.Factor();
				return B;
			};
			Band M = Build(Rho);
			int32_t NextTune = 10;
			const int32_t Rows = N + N - 2;
			std::vector<double> L(Rows), U(Rows);
			for (int32_t i = 0; i < N; ++i)
			{
				L[i] = Lo[i];
				U[i] = Hi[i];
			}
			for (int32_t i = 1; i + 1 < N; ++i)
			{
				L[N + i - 1] = -KMax - Kref[i];
				U[N + i - 1] = KMax - Kref[i];
			}
			auto Apply = [&](const std::vector<double>& X, std::vector<double>& Out)
			{
				for (int32_t i = 0; i < N; ++i)
				{
					Out[i] = X[i];
				}
				for (int32_t i = 1; i + 1 < N; ++i)
				{
					Out[N + i - 1] = Inv2 * X[i - 1] + Diag(i) * X[i] + Inv2 * X[i + 1];
				}
			};
			std::vector<double> X(N, 0.0), Z(Rows), Y(Rows, 0.0), Ax(Rows), Rhs(N), Zt(Rows);
			for (int32_t j = 0; j < Rows; ++j)
			{
				Z[j] = std::clamp(0.0, L[j], U[j]);
			}
			for (int32_t It = 0; It < 1500; ++It)
			{
				for (int32_t i = 0; i < N; ++i)
				{
					Rhs[i] = Sigma * X[i] - Q[i] + (Rho * Z[i] - Y[i]);
				}
				for (int32_t i = 1; i + 1 < N; ++i)
				{
					const double V = Rho * Z[N + i - 1] - Y[N + i - 1];
					Rhs[i - 1] += Inv2 * V;
					Rhs[i] += Diag(i) * V;
					Rhs[i + 1] += Inv2 * V;
				}
				M.Solve(Rhs);
				Apply(Rhs, Zt);
				double Prim = 0.0, Dual = 0.0;
				for (int32_t i = 0; i < N; ++i)
				{
					X[i] = Alpha * Rhs[i] + (1.0 - Alpha) * X[i];
				}
				Apply(X, Ax);
				for (int32_t j = 0; j < Rows; ++j)
				{
					const double Zr = Alpha * Zt[j] + (1.0 - Alpha) * Z[j];
					// (the sideways bounds are hard; the turning's limit gives, at a price (TurnPrice a unit short, squared). Hard, a bend
					// the step's half metre could not open had no answer at all: 9 in 10 of the steps that ran all 1500 turns were
					// these, still short at the end by what they were short at turn 300, and the line they left was wherever turn
					// 1500 found it. With a price there is always an answer and the step settles on it)
					const double V = Zr + Y[j] / Rho, Held = std::clamp(V, L[j], U[j]);
					const double Zn = j < N ? Held : V - (V - Held) * (TurnPrice / (TurnPrice + Rho));
					Y[j] += Rho * (Zr - Zn);
					Prim = std::max(Prim, std::abs(Ax[j] - Zn));
					Dual = std::max(Dual, std::abs(Rho * (Zn - Z[j])));
					Z[j] = Zn;
				}
				if (It > 0 && Prim < 1.0e-4 && Dual < 1.0e-4)
				{
					break;
				}
				if (It == NextTune)
				{
					NextTune *= 2;
					const double Ratio = std::sqrt(std::max(Prim, 1.0e-12) / std::max(Dual, 1.0e-12));
					if (Ratio > 3.0 || Ratio < 1.0 / 3.0)
					{
						Rho = std::clamp(Rho * std::clamp(Ratio, 0.1, 10.0), 1.0e-4, 1.0e3);
						M = Build(Rho);
					}
				}
			}
			return X;
		}

		/** A node of the graph on a street: where it is along the map's line (a share of its length), and whether it is held */
		struct Mark
		{
			double Frac = 0.0;
			Vec2 At;
			int32_t Node = -1;
			bool bHeld = false;
		};

		/** The sample of Line nearest each mark, in order (searched near where its share of the length puts it) */
		std::vector<int32_t> Place(const std::vector<Vec2>& Line, const std::vector<Mark>& Marks)
		{
			const int32_t N = static_cast<int32_t>(Line.size());
			std::vector<int32_t> Out;
			int32_t Last = 0;
			for (const Mark& M : Marks)
			{
				const int32_t Guess = static_cast<int32_t>(std::lround(M.Frac * (N - 1)));
				const int32_t A = std::max(Last, Guess - 15), B = std::min(N - 1, Guess + 15);
				int32_t J = std::min(std::max(Last, Guess), N - 1);
				double Near = 1.0e30;
				for (int32_t k = A; k <= B; ++k)
				{
					if ((Line[k] - M.At).SizeSquared() < Near)
					{
						Near = (Line[k] - M.At).SizeSquared();
						J = k;
					}
				}
				J = M.Frac <= 0.0 ? 0 : M.Frac >= 1.0 ? N - 1 : J;
				Out.push_back(J);
				Last = J;
			}
			return Out;
		}

		/** A street laid: its line (m) and where each of its marks is on it */
		struct Laid
		{
			std::vector<Vec2> Line;
			std::vector<int32_t> MarkAt;
			bool bTightBefore = false, bTightAfter = false;
			double Off = 0.0;
		};

		Laid Fit(const std::vector<Vec2>& Sketch, const std::vector<Mark>& Marks, const std::vector<Mark>& Pins, double Corridor, double Radius)
		{
			Laid Out;
			std::vector<Vec2> Line = Resample(Sketch, Step);
			if (Line.size() < 5)
			{
				return Out;
			}
			const double Tight = 1.0 / Radius + 1.0e-3;
			for (const double K : Turning(Line))
			{
				Out.bTightBefore |= std::abs(K) > Tight;
			}
			Line = Smooth(Line, 3.0);
			for (int32_t Round = 0; Round < Rounds; ++Round)
			{
				const int32_t N = static_cast<int32_t>(Line.size());
				const std::vector<Vec2> Nrm = Normals(Line);
				double H = 0.0;
				for (int32_t i = 0; i + 1 < N; ++i)
				{
					H += Distance(Line[i], Line[i + 1]);
				}
				H /= N - 1;
				const std::vector<double> Kref = Turning(Line);
				std::vector<double> C(N), Lo(N), Hi(N);
				for (int32_t i = 0; i < N; ++i)
				{
					C[i] = OffsetTo(Sketch, Line[i], Nrm[i]);	// (the map's line, along each normal)
					Lo[i] = C[i] - Corridor;
					Hi[i] = C[i] + Corridor;
				}
				for (const std::vector<Mark>* Held : { &Pins, &Marks })
				{
					const std::vector<int32_t> At = Place(Line, *Held);
					for (size_t m = 0; m < Held->size(); ++m)
					{
						if ((*Held)[m].bHeld)
						{
							const int32_t J = At[m];
							const double Cj = Dot((*Held)[m].At - Line[J], Nrm[J]);
							Lo[J] = Cj - JunctionHold;
							Hi[J] = Cj + JunctionHold;
						}
					}
				}
				// (this round's step: within the corridor and at most Move)
				for (int32_t i = 0; i < N; ++i)
				{
					Lo[i] = std::max(Lo[i], -Move);
					Hi[i] = std::min(Hi[i], Move);
					if (Lo[i] > Hi[i])
					{
						Lo[i] = Hi[i] = std::clamp(0.5 * (Lo[i] + Hi[i]), -Move, Move);
					}
				}
				const std::vector<double> X = Step1(Kref, C, Lo, Hi, H, Radius);
				double Most = 0.0;
				for (int32_t i = 0; i < N; ++i)
				{
					Line[i] = Line[i] + Nrm[i] * X[i];
					Most = std::max(Most, std::abs(X[i]));
				}
				Line = Resample(Line, Step);
				if (Most < 0.005)
				{
					break;
				}
			}
			for (const double K : Turning(Line))
			{
				Out.bTightAfter |= std::abs(K) > Tight;
			}
			for (const Vec2& P : Line)
			{
				Out.Off = std::max(Out.Off, DistanceTo(Sketch, P));
			}
			Out.MarkAt = Place(Line, Marks);
			Out.Line = std::move(Line);
			return Out;
		}

		/** The points of a line it needs to stay within Thin of it (Douglas-Peucker), its ends kept */
		void Keep(const std::vector<Vec2>& P, int32_t A, int32_t B, std::vector<uint8_t>& Kept)
		{
			if (B - A < 2)
			{
				return;
			}
			const Vec2 E = P[B] - P[A];
			int32_t Far = -1;
			double Most = Thin;
			for (int32_t k = A + 1; k < B; ++k)
			{
				const double W = std::clamp(Dot(P[k] - P[A], E) / std::max(E.SizeSquared(), 1.0e-12), 0.0, 1.0);
				const double D = (P[A] + E * W - P[k]).Size();
				if (D > Most)
				{
					Most = D;
					Far = k;
				}
			}
			if (Far >= 0)
			{
				Kept[Far] = 1;
				Keep(P, A, Far, Kept);
				Keep(P, Far, B, Kept);
			}
		}
	}

	void AlignRoads(RoadGraph& Graph, const ParallelForFn& ParallelFor, const LogFn& Log, const WorkStore& Store)
	{
		const double Start = Seconds();
		const std::vector<Stroke> Streets = Strokes(Graph);
		const int32_t Count = static_cast<int32_t>(Streets.size());

		// each street's map line (m), and the graph's nodes on it
		std::vector<std::vector<Vec2>> Sketches(Count);
		std::vector<std::vector<Mark>> Marks(Count);
		std::vector<double> Corridors(Count), Radii(Count);
		for (int32_t s = 0; s < Count; ++s)
		{
			std::vector<Vec2>& Sketch = Sketches[s];
			std::vector<int32_t> NodeAt;	// (the sketch index of each node between pieces, and its node)
			std::vector<int32_t> Nodes;
			double Half = 1.0e30, Design = 1.0e30, Turns = MinRadius;
			BendKind Sharpest = BendKind::Straight;
			bool bUnder = false;
			for (const auto& [EdgeIndex, bBack] : Streets[s].Pieces)
			{
				const RoadEdge& Edge = Graph.Edges[EdgeIndex];
				Half = std::min(Half, static_cast<double>(Edge.HalfWidth) / 100.0);
				Design = std::min(Design, static_cast<double>(DesignFor(Edge, false).MinRadius));
				// (with the new road stack: the tightest it may turn is the turning circle of the biggest vehicle it must take,
				// RoadDesign TurningRadius, and a little over it, the line being laid as points. A car's 6 m, as it was, built bends
				// the drive check then failed by a metre: 375 of London's 466 too-tight bends were 5 to 7 m on streets a van uses)
				Turns = std::max(Turns, TurningRadius(Edge) / 100.0 * 1.1);
				Sharpest = std::max(Sharpest, Edge.Bend);
				bUnder |= Edge.bTunnel || Edge.Layer < 0;
				const int32_t N = static_cast<int32_t>(Edge.Points.size());
				if (Sketch.empty())
				{
					NodeAt.push_back(0);
					Nodes.push_back(bBack ? Edge.EndNode : Edge.StartNode);
				}
				for (int32_t k = Sketch.empty() ? 0 : 1; k < N; ++k)
				{
					const Vec2& P = Edge.Points[bBack ? N - 1 - k : k];
					Sketch.push_back(P * 0.01);
				}
				NodeAt.push_back(static_cast<int32_t>(Sketch.size()) - 1);
				Nodes.push_back(bBack ? Edge.StartNode : Edge.EndNode);
			}
			std::vector<double> Along(Sketch.size(), 0.0);
			for (size_t k = 1; k < Sketch.size(); ++k)
			{
				Along[k] = Along[k - 1] + Distance(Sketch[k - 1], Sketch[k]);
			}
			for (size_t m = 0; m < Nodes.size(); ++m)
			{
				Mark M;
				M.Frac = Along.back() > 0.0 ? Along[NodeAt[m]] / Along.back() : 0.0;
				M.At = Sketch[NodeAt[m]];
				M.Node = Nodes[m];
				M.bHeld = m == 0 || m + 1 == Nodes.size() || Graph.Nodes[Nodes[m]].Edges.size() >= 3 || Graph.Nodes[Nodes[m]].Place != PlaceKind::None;
				Marks[s].push_back(M);
			}
			// (a tunnel was drawn from memory, not traced from a photo: the wider corridor; its turning no tighter than its design allows
			// unless the map's own line is: a hairpin or a tight corner keeps a car's own limit)
			Corridors[s] = bUnder ? CorridorMax : std::clamp(Half, CorridorMin, CorridorMax);
			const double MapAllows = Sharpest >= BendKind::Tight ? Turns : Sharpest == BendKind::Bend ? 50.0 : Sharpest == BendKind::Gentle ? 200.0 : 1000.0;
			Radii[s] = std::max(Turns, std::min(Design, MapAllows));
		}

		// the loose ends near each street's map line (not its own): where on the line each is nearest, in order along it
		std::vector<std::vector<Mark>> Pins(Count);
		{
			constexpr double Cell = 50.0;	// m
			std::map<std::pair<int32_t, int32_t>, std::vector<int32_t>> Loose;
			for (int32_t n = 0; n < static_cast<int32_t>(Graph.Nodes.size()); ++n)
			{
				if (Graph.Nodes[n].Edges.size() == 1)
				{
					const Vec2 P = Graph.Nodes[n].Position * 0.01;
					Loose[{ static_cast<int32_t>(std::floor(P.X / Cell)), static_cast<int32_t>(std::floor(P.Y / Cell)) }].push_back(n);
				}
			}
			for (int32_t s = 0; s < Count; ++s)
			{
				const std::vector<Vec2>& Sketch = Sketches[s];
				std::vector<double> Along(Sketch.size(), 0.0);
				for (size_t k = 1; k < Sketch.size(); ++k)
				{
					Along[k] = Along[k - 1] + Distance(Sketch[k - 1], Sketch[k]);
				}
				std::vector<int32_t> Near;
				for (const Vec2& P : Sketch)
				{
					const int32_t Cx = static_cast<int32_t>(std::floor(P.X / Cell)), Cy = static_cast<int32_t>(std::floor(P.Y / Cell));
					for (int32_t dx = -1; dx <= 1; ++dx)
					{
						for (int32_t dy = -1; dy <= 1; ++dy)
						{
							const auto Found = Loose.find({ Cx + dx, Cy + dy });
							if (Found != Loose.end())
							{
								Near.insert(Near.end(), Found->second.begin(), Found->second.end());
							}
						}
					}
				}
				std::sort(Near.begin(), Near.end());
				Near.erase(std::unique(Near.begin(), Near.end()), Near.end());
				for (const int32_t n : Near)
				{
					if (n == Marks[s].front().Node || n == Marks[s].back().Node)
					{
						continue;
					}
					const Vec2 P = Graph.Nodes[n].Position * 0.01;
					double Best = LooseReach, Frac = 0.0;
					Vec2 At;
					for (size_t k = 0; k + 1 < Sketch.size(); ++k)
					{
						const Vec2 E = Sketch[k + 1] - Sketch[k];
						const double W = std::clamp(Dot(P - Sketch[k], E) / std::max(E.SizeSquared(), 1.0e-12), 0.0, 1.0);
						const Vec2 Q = Sketch[k] + E * W;
						if (Distance(Q, P) < Best)
						{
							Best = Distance(Q, P);
							At = Q;
							Frac = Along.back() > 0.0 ? (Along[k] + W * E.Size()) / Along.back() : 0.0;
						}
					}
					if (Best < LooseReach && Frac > 0.0 && Frac < 1.0)
					{
						Mark M;
						M.Frac = Frac;
						M.At = At;
						M.bHeld = true;
						Pins[s].push_back(M);
					}
				}
				std::sort(Pins[s].begin(), Pins[s].end(), [](const Mark& A, const Mark& B) { return A.Frac < B.Frac; });
			}
		}

		int32_t Pinned = 0;
		for (const std::vector<Mark>& P : Pins)
		{
			Pinned += static_cast<int32_t>(P.size());
		}

		// the laid lines from the last load, when the same streets went in: every street's map line, its limits and what holds it,
		// and the build of this file, as one number kept with them. Kept as they are written into the graph (each piece's points,
		// each moved node), whole doubles, so a load from the store is the same road to the last bit
		uint64_t Mark64 = 1469598103934665603ull;	// (FNV-1a)
		auto Take = [&Mark64](const void* Data, size_t Size)
		{
			const unsigned char* Byte = static_cast<const unsigned char*>(Data);
			for (size_t k = 0; k < Size; ++k)
			{
				Mark64 = (Mark64 ^ Byte[k]) * 1099511628211ull;
			}
		};
		auto TakeMarks = [&Take](const std::vector<Mark>& List)
		{
			for (const Mark& M : List)
			{
				const double Values[3] = { M.Frac, M.At.X, M.At.Y };
				const int32_t Whole[2] = { M.Node, M.bHeld ? 1 : 0 };
				Take(Values, sizeof(Values));
				Take(Whole, sizeof(Whole));
			}
		};
		if (Store.Read && Store.Write)
		{
			const char* Build = BuildStampRoadAlign();
			Take(Build, std::strlen(Build));
			for (int32_t s = 0; s < Count; ++s)
			{
				const int32_t Sizes[4] = { static_cast<int32_t>(Sketches[s].size()), static_cast<int32_t>(Marks[s].size()), static_cast<int32_t>(Pins[s].size()), static_cast<int32_t>(Streets[s].Pieces.size()) };
				const double Limits[2] = { Corridors[s], Radii[s] };
				Take(Sizes, sizeof(Sizes));
				Take(Limits, sizeof(Limits));
				for (const Vec2& P : Sketches[s])
				{
					const double At[2] = { P.X, P.Y };
					Take(At, sizeof(At));
				}
				TakeMarks(Marks[s]);
				TakeMarks(Pins[s]);
				for (const auto& [EdgeIndex, bBack] : Streets[s].Pieces)
				{
					const int32_t Piece[2] = { EdgeIndex, bBack ? 1 : 0 };
					Take(Piece, sizeof(Piece));
				}
			}
			std::vector<uint8_t> Bytes;
			if (Store.Read(Bytes) && Bytes.size() >= 16 && std::memcmp(Bytes.data(), "GDLAID01", 8) == 0 && std::memcmp(Bytes.data() + 8, &Mark64, 8) == 0)
			{
				size_t At = 16;
				bool bWhole = true;
				auto Get = [&](void* Out, size_t Size)
				{
					bWhole &= At + Size <= Bytes.size();
					if (bWhole)
					{
						std::memcpy(Out, Bytes.data() + At, Size);
						At += Size;
					}
				};
				// (read whole before anything is written into the graph: a file cut short changes nothing)
				std::vector<std::pair<int32_t, Vec2>> Moved;
				std::vector<std::pair<int32_t, std::vector<Vec2>>> Read;
				int32_t Fitted = 0, NumMoved = 0, NumLaid = 0;
				Get(&Fitted, 4);
				Get(&NumMoved, 4);
				Get(&NumLaid, 4);
				bWhole &= NumMoved >= 0 && NumLaid >= 0 && static_cast<size_t>(NumMoved) <= Graph.Nodes.size() * 4 && static_cast<size_t>(NumLaid) <= Graph.Edges.size();
				for (int32_t k = 0; bWhole && k < NumMoved; ++k)
				{
					int32_t Node = 0;
					double P[2] = { 0.0, 0.0 };
					Get(&Node, 4);
					Get(P, 16);
					bWhole &= Node >= 0 && Node < static_cast<int32_t>(Graph.Nodes.size());
					Moved.push_back({ Node, Vec2(P[0], P[1]) });
				}
				for (int32_t k = 0; bWhole && k < NumLaid; ++k)
				{
					int32_t Edge = 0, Points = 0;
					Get(&Edge, 4);
					Get(&Points, 4);
					bWhole &= Edge >= 0 && Edge < static_cast<int32_t>(Graph.Edges.size()) && Points >= 2 && At + static_cast<size_t>(std::max(Points, 0)) * 16 <= Bytes.size();
					std::vector<Vec2> Line;
					for (int32_t i = 0; bWhole && i < Points; ++i)
					{
						double P[2] = { 0.0, 0.0 };
						Get(P, 16);
						Line.push_back(Vec2(P[0], P[1]));
					}
					Read.push_back({ Edge, std::move(Line) });
				}
				if (bWhole && At == Bytes.size())
				{
					for (const auto& [Node, P] : Moved)
					{
						Graph.Nodes[Node].Position = P;
					}
					for (auto& [Edge, Line] : Read)
					{
						Graph.Edges[Edge].Points = std::move(Line);
					}
					if (Log)
					{
						Log(Format("[Roads] alignments: %d of %d streets, laid as designed lines on an earlier load, read back from the store (%d pieces, %.1f MB, %.2f s)",
							Fitted, Count, NumLaid, Bytes.size() / 1048576.0, Seconds() - Start));
					}
					return;
				}
			}
		}

		std::vector<Laid> Lines(Count);
		const ParallelForFn Run = ParallelFor ? ParallelFor : ParallelForFn(&ThreadsParallelFor);
		// (the checker's first loop, with the new road stack: a street laid with a bend still tighter than its vehicle turns is
		// laid again with twice the room either side of the map's line, up to RetryCorridor; the second line is kept only if it
		// has no such bend. Checked and asked again here, in the module that made it, not mended after)
		std::vector<uint8_t> Retried(Count, 0);
		Run(Count, [&](int32_t s)
		{
			Lines[s] = Fit(Sketches[s], Marks[s], Pins[s], Corridors[s], Radii[s]);
			if (Lines[s].bTightAfter && !Lines[s].Line.empty())
			{
				Laid Again = Fit(Sketches[s], Marks[s], Pins[s], std::min(2.0 * Corridors[s], RetryCorridor), Radii[s]);
				if (!Again.Line.empty() && !Again.bTightAfter)
				{
					Lines[s] = std::move(Again);
					Retried[s] = 1;
				}
			}
		});

		// each piece takes its stretch of its street's line, its ends on its nodes; a node between two pieces of one street (not a
		// junction) moves onto the line
		int32_t Fitted = 0, Pieces = 0, TightBefore = 0, TightAfter = 0;
		std::vector<double> Offs;
		std::vector<int32_t> MovedNodes, LaidEdges;	// (for the store)
		for (int32_t s = 0; s < Count; ++s)
		{
			const Laid& L = Lines[s];
			if (L.Line.empty())
			{
				continue;
			}
			++Fitted;
			TightBefore += L.bTightBefore ? 1 : 0;
			TightAfter += L.bTightAfter ? 1 : 0;
			Offs.push_back(L.Off);
			for (size_t m = 0; m < Marks[s].size(); ++m)
			{
				if (!Marks[s][m].bHeld)
				{
					Graph.Nodes[Marks[s][m].Node].Position = L.Line[L.MarkAt[m]] * 100.0;
					MovedNodes.push_back(Marks[s][m].Node);
				}
			}
			for (size_t p = 0; p < Streets[s].Pieces.size(); ++p)
			{
				const auto [EdgeIndex, bBack] = Streets[s].Pieces[p];
				RoadEdge& Edge = Graph.Edges[EdgeIndex];
				const int32_t A = L.MarkAt[p], B = std::max(L.MarkAt[p + 1], A);
				std::vector<Vec2> Span(L.Line.begin() + A, L.Line.begin() + B + 1);
				if (Span.size() < 2)
				{
					Span.push_back(Span.back());
				}
				std::vector<uint8_t> Kept(Span.size(), 0);
				Kept.front() = Kept.back() = 1;
				Keep(Span, 0, static_cast<int32_t>(Span.size()) - 1, Kept);
				std::vector<Vec2> Points;
				for (size_t k = 0; k < Span.size(); ++k)
				{
					if (Kept[k])
					{
						Points.push_back(Span[k] * 100.0);
					}
				}
				if (bBack)
				{
					std::reverse(Points.begin(), Points.end());
				}
				Points.front() = Graph.Nodes[Edge.StartNode].Position;
				Points.back() = Graph.Nodes[Edge.EndNode].Position;
				Edge.Points = std::move(Points);
				LaidEdges.push_back(EdgeIndex);
				++Pieces;
			}
		}
		if (Store.Read && Store.Write)
		{
			// (as the graph has them now, every street written in)
			std::vector<uint8_t> Bytes;
			auto Put = [&Bytes](const void* Data, size_t Size)
			{
				const uint8_t* Byte = static_cast<const uint8_t*>(Data);
				Bytes.insert(Bytes.end(), Byte, Byte + Size);
			};
			const int32_t Counts[3] = { Fitted, static_cast<int32_t>(MovedNodes.size()), static_cast<int32_t>(LaidEdges.size()) };
			Put("GDLAID01", 8);
			Put(&Mark64, 8);
			Put(Counts, sizeof(Counts));
			for (const int32_t Node : MovedNodes)
			{
				const double P[2] = { Graph.Nodes[Node].Position.X, Graph.Nodes[Node].Position.Y };
				Put(&Node, 4);
				Put(P, 16);
			}
			for (const int32_t EdgeIndex : LaidEdges)
			{
				const std::vector<Vec2>& Points = Graph.Edges[EdgeIndex].Points;
				const int32_t Size = static_cast<int32_t>(Points.size());
				Put(&EdgeIndex, 4);
				Put(&Size, 4);
				for (const Vec2& Point : Points)
				{
					const double P[2] = { Point.X, Point.Y };
					Put(P, 16);
				}
			}
			Store.Write(Bytes);
		}
		if (Log)
		{
			std::sort(Offs.begin(), Offs.end());
			Log(Format("[Roads] alignments: %d of %d streets laid as designed lines (%d pieces); a bend tighter than its own limit (its design's, %.0f m at least): %d streets on the map, %d laid; furthest from the map's line: median %.2f m, worst %.2f m; %d held where another road's loose end touches them; %d streets laid again with more room and cured (%.2f s)",
				Fitted, Count, Pieces, MinRadius, TightBefore, TightAfter, Offs.empty() ? 0.0 : Offs[Offs.size() / 2], Offs.empty() ? 0.0 : Offs.back(), Pinned, static_cast<int32_t>(std::count(Retried.begin(), Retried.end(), 1)), Seconds() - Start));
		}
	}
}

namespace georoads
{
	/** When this file was built (RoadsBuildStamp) */
	const char* BuildStampRoadAlign() { return __DATE__ " " __TIME__; }
}
