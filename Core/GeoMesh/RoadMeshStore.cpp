// Geodrive Core - AGPL-3.0 (see LICENSE)

#include "RoadMeshStore.h"

#include "zstd.h"

#include <cstring>
#include <type_traits>

namespace geomesh
{
	namespace
	{
		constexpr char Magic[8] = { 'G', 'D', 'S', 'K', 'I', 'N', '0', '2' };
		constexpr int32_t NumMeshes = 6;

		/** FNV-1a over whatever is fed in */
		struct Marker
		{
			uint64_t Value = 1469598103934665603ull;

			void Bytes(const void* Data, size_t Size)
			{
				const unsigned char* Byte = static_cast<const unsigned char*>(Data);
				for (size_t k = 0; k < Size; ++k)
				{
					Value = (Value ^ Byte[k]) * 1099511628211ull;
				}
			}

			template <typename T>
			void One(const T& V)
			{
				static_assert(std::is_arithmetic<T>::value || std::is_enum<T>::value, "plain values only: no padding to pick up");
				Bytes(&V, sizeof(T));
			}

			void Text(const std::string& S)
			{
				One(static_cast<uint64_t>(S.size()));
				Bytes(S.data(), S.size());
			}

			void Point(const georoads::Vec2& P)
			{
				One(P.X);
				One(P.Y);
			}
		};

		void Put(std::vector<uint8_t>& Bytes, const void* Data, size_t Size)
		{
			const uint8_t* Byte = static_cast<const uint8_t*>(Data);
			Bytes.insert(Bytes.end(), Byte, Byte + Size);
		}

		template <typename T>
		void PutList(std::vector<uint8_t>& Bytes, const std::vector<T>& List)
		{
			static_assert(std::is_trivially_copyable<T>::value, "kept as it lies in memory");
			const uint64_t Count = List.size();
			Put(Bytes, &Count, 8);
			if (Count > 0)
			{
				Put(Bytes, List.data(), static_cast<size_t>(Count) * sizeof(T));
			}
		}

		/** One mesh, laid out to pack well: see PackRoadMeshes */
		void PutMesh(std::vector<uint8_t>& Bytes, const MeshData& Mesh)
		{
			const size_t Corners = Mesh.Normals.size();
			bool bFlat = Corners > 0 && Corners % 3 == 0;
			for (size_t t = 0; bFlat && t < Corners; t += 3)
			{
				bFlat = std::memcmp(&Mesh.Normals[t], &Mesh.Normals[t + 1], sizeof(Mesh.Normals[0])) == 0
					&& std::memcmp(&Mesh.Normals[t], &Mesh.Normals[t + 2], sizeof(Mesh.Normals[0])) == 0;
			}
			const uint8_t Flat = bFlat ? 1 : 0;
			Put(Bytes, &Flat, 1);
			PutList(Bytes, Mesh.Positions);
			if (bFlat)
			{
				std::vector<geoground::Vec3f> Once(Corners / 3);
				for (size_t t = 0; t < Once.size(); ++t)
				{
					Once[t] = Mesh.Normals[t * 3];
				}
				PutList(Bytes, Once);
			}
			else
			{
				PutList(Bytes, Mesh.Normals);
			}
			PutList(Bytes, Mesh.UVs);
			PutList(Bytes, Mesh.Colors);
			std::vector<int32_t> Steps(Mesh.Indices.size());
			for (size_t k = 0; k < Steps.size(); ++k)
			{
				Steps[k] = Mesh.Indices[k] - static_cast<int32_t>(k);
			}
			PutList(Bytes, Steps);
			PutList(Bytes, Mesh.Tags);
			Put(Bytes, &Mesh.Tag, 4);
		}

		struct Reader
		{
			const std::vector<uint8_t>& Bytes;
			size_t At = 0;
			bool bWhole = true;

			void Get(void* Out, size_t Size)
			{
				bWhole = bWhole && Size <= Bytes.size() - At;
				if (bWhole)
				{
					std::memcpy(Out, Bytes.data() + At, Size);
					At += Size;
				}
			}

			template <typename T>
			void GetList(std::vector<T>& List)
			{
				uint64_t Count = 0;
				Get(&Count, 8);
				bWhole = bWhole && Count <= (Bytes.size() - At) / sizeof(T);
				if (bWhole && Count > 0)
				{
					List.resize(static_cast<size_t>(Count));
					Get(List.data(), static_cast<size_t>(Count) * sizeof(T));
				}
			}

			void GetMesh(MeshData& Mesh)
			{
				uint8_t Flat = 0;
				Get(&Flat, 1);
				GetList(Mesh.Positions);
				if (Flat)
				{
					std::vector<geoground::Vec3f> Once;
					GetList(Once);
					Mesh.Normals.resize(Once.size() * 3);
					for (size_t t = 0; t < Once.size(); ++t)
					{
						Mesh.Normals[t * 3] = Mesh.Normals[t * 3 + 1] = Mesh.Normals[t * 3 + 2] = Once[t];
					}
				}
				else
				{
					GetList(Mesh.Normals);
				}
				GetList(Mesh.UVs);
				GetList(Mesh.Colors);
				GetList(Mesh.Indices);
				for (size_t k = 0; k < Mesh.Indices.size(); ++k)
				{
					Mesh.Indices[k] += static_cast<int32_t>(k);
				}
				GetList(Mesh.Tags);
				Get(&Mesh.Tag, 4);
			}
		};
	}

	uint64_t RoadMeshMark(const RoadGraph& Graph, const MeshOptions& Options, const std::string& CodeMark)
	{
		Marker M;
		M.Text(CodeMark);
		M.One(Options.bUK);
		M.One(Options.bDriveLeft);
		M.One(Options.bWhiteEdges);
		M.One(Options.bYellowCentre);
		M.One(Options.bSkin);
		M.One(static_cast<uint64_t>(Graph.Nodes.size()));
		for (const georoads::RoadNode& Node : Graph.Nodes)
		{
			M.Point(Node.Position);
			M.One(Node.Layer);
			M.One(static_cast<uint64_t>(Node.Edges.size()));
			for (const int32_t Edge : Node.Edges)
			{
				M.One(Edge);
			}
			M.One(Node.Height);
			M.One(Node.Place);
			M.One(Node.bBuilt);
		}
		M.One(static_cast<uint64_t>(Graph.Edges.size()));
		for (const georoads::RoadEdge& Edge : Graph.Edges)
		{
			M.One(Edge.StartNode);
			M.One(Edge.EndNode);
			M.One(static_cast<uint64_t>(Edge.Points.size()));
			for (const georoads::Vec2& P : Edge.Points)
			{
				M.Point(P);
			}
			M.One(static_cast<uint64_t>(Edge.Heights.size()));
			for (const float Height : Edge.Heights)
			{
				M.One(Height);
			}
			M.One(Edge.HalfWidth);
			M.One(Edge.Lanes);
			M.One(Edge.ShoulderLeft);
			M.One(Edge.ShoulderRight);
			M.One(Edge.Median);
			M.One(Edge.Kind);
			M.One(Edge.Layer);
			M.One(Edge.bOneway);
			M.One(Edge.bBridge);
			M.One(Edge.bMeasured);
			M.One(Edge.bGallery);
			M.One(Edge.bCovered);
			M.One(Edge.bTunnel);
			M.One(Edge.bRoundabout);
			M.One(Edge.Template);
			M.One(Edge.bGivesWayAtStart);
			M.One(Edge.bGivesWayAtEnd);
			M.One(Edge.Role);
			M.One(Edge.Bend);
			M.Text(Edge.Highway);
			M.One(Edge.SpeedKmh);
			M.One(Edge.MaxHeight);
			M.One(Edge.bNoLorries);
			M.Text(Edge.Name);
			M.One(Edge.WayId);
			M.One(Edge.WayPart);
			M.One(Edge.PlateAtStart);
			M.One(Edge.PlateAtEnd);
			M.One(Edge.MouthAtStart);
			M.One(Edge.MouthAtEnd);
			for (const georoads::RoadEdge::Taper* Taper : { &Edge.StartTaper, &Edge.EndTaper })
			{
				M.One(Taper->HalfWidth);
				M.One(Taper->ShoulderLeft);
				M.One(Taper->ShoulderRight);
				M.One(Taper->Length);
			}
		}
		M.One(static_cast<uint64_t>(Graph.Plates.size()));
		for (const georoads::RoadPlate& Plate : Graph.Plates)
		{
			M.Point(Plate.Origin);
			M.One(Plate.Height);
			M.Point(Plate.Tilt);
		}
		return M.Value;
	}

	std::vector<uint8_t> PackRoadMeshes(const RoadMeshes& Meshes, uint64_t Mark, const georoads::ParallelForFn& ParallelFor)
	{
		const MeshData* Sources[NumMeshes] = { &Meshes.Roads[0], &Meshes.Roads[1], &Meshes.Roads[2], &Meshes.Skirts, &Meshes.Markings[0], &Meshes.Markings[1] };
		std::vector<uint8_t> Packed[NumMeshes];
		uint64_t Whole[NumMeshes] = {};
		auto PackOne = [&](int32_t i)
		{
			const MeshData& Mesh = *Sources[i];
			std::vector<uint8_t> Raw;
			Raw.reserve(Mesh.Positions.size() * 12 + Mesh.Normals.size() * 12 + Mesh.UVs.size() * 8 + Mesh.Colors.size() * 16 + Mesh.Indices.size() * 4 + Mesh.Tags.size() * 4 + 64);
			PutMesh(Raw, Mesh);
			Whole[i] = Raw.size();
			Packed[i].resize(ZSTD_compressBound(Raw.size()));
			const size_t Got = ZSTD_compress(Packed[i].data(), Packed[i].size(), Raw.data(), Raw.size(), 1);
			Packed[i].resize(ZSTD_isError(Got) ? 0 : Got);
		};
		if (ParallelFor)
		{
			ParallelFor(NumMeshes, PackOne);
		}
		else
		{
			for (int32_t i = 0; i < NumMeshes; ++i)
			{
				PackOne(i);
			}
		}
		std::vector<uint8_t> Bytes;
		size_t Room = 256 + Meshes.Junctions.size() * 128;
		for (int32_t i = 0; i < NumMeshes; ++i)
		{
			if (Packed[i].empty())
			{
				return Bytes;	// (could not be packed: nothing kept)
			}
			Room += Packed[i].size() + 16;
		}
		Bytes.reserve(Room);
		Put(Bytes, Magic, 8);
		Put(Bytes, &Mark, 8);
		for (int32_t i = 0; i < NumMeshes; ++i)
		{
			const uint64_t Size = Packed[i].size();
			Put(Bytes, &Whole[i], 8);
			Put(Bytes, &Size, 8);
			Put(Bytes, Packed[i].data(), Packed[i].size());
		}
		Put(Bytes, &Meshes.NumJunctions, 4);
		Put(Bytes, &Meshes.NumJunctionAreas, 4);
		const uint64_t Areas = Meshes.Junctions.size();
		Put(Bytes, &Areas, 8);
		for (const JunctionArea& Area : Meshes.Junctions)
		{
			PutList(Bytes, Area.Corners);
			Put(Bytes, &Area.Centre, sizeof(Area.Centre));
			Put(Bytes, &Area.Height, 4);
		}
		Put(Bytes, Magic, 8);	// (the end: a file cut short is never read)
		return Bytes;
	}

	bool UnpackRoadMeshes(const std::vector<uint8_t>& Bytes, uint64_t Mark, RoadMeshes& Out, const georoads::ParallelForFn& ParallelFor)
	{
		if (Bytes.size() < 24 || std::memcmp(Bytes.data(), Magic, 8) != 0 || std::memcmp(Bytes.data() + 8, &Mark, 8) != 0
			|| std::memcmp(Bytes.data() + Bytes.size() - 8, Magic, 8) != 0)
		{
			return false;
		}
		RoadMeshes Read;
		MeshData* Into[NumMeshes] = { &Read.Roads[0], &Read.Roads[1], &Read.Roads[2], &Read.Skirts, &Read.Markings[0], &Read.Markings[1] };
		Reader R{ Bytes, 16 };
		uint64_t Whole[NumMeshes] = {}, Size[NumMeshes] = {};
		size_t From[NumMeshes] = {};
		for (int32_t i = 0; i < NumMeshes; ++i)
		{
			R.Get(&Whole[i], 8);
			R.Get(&Size[i], 8);
			R.bWhole = R.bWhole && Size[i] <= Bytes.size() - R.At && Whole[i] <= (uint64_t(1) << 33);
			if (!R.bWhole)
			{
				return false;
			}
			From[i] = R.At;
			R.At += static_cast<size_t>(Size[i]);
		}
		uint8_t Good[NumMeshes] = {};
		auto UnpackOne = [&](int32_t i)
		{
			std::vector<uint8_t> Raw(static_cast<size_t>(Whole[i]));
			const size_t Got = ZSTD_decompress(Raw.data(), Raw.size(), Bytes.data() + From[i], static_cast<size_t>(Size[i]));
			if (ZSTD_isError(Got) || Got != Raw.size())
			{
				return;
			}
			Reader One{ Raw, 0 };
			One.GetMesh(*Into[i]);
			Good[i] = One.bWhole && One.At == Raw.size() ? 1 : 0;
		};
		if (ParallelFor)
		{
			ParallelFor(NumMeshes, UnpackOne);
		}
		else
		{
			for (int32_t i = 0; i < NumMeshes; ++i)
			{
				UnpackOne(i);
			}
		}
		for (int32_t i = 0; i < NumMeshes; ++i)
		{
			if (!Good[i])
			{
				return false;
			}
		}
		R.Get(&Read.NumJunctions, 4);
		R.Get(&Read.NumJunctionAreas, 4);
		uint64_t Areas = 0;
		R.Get(&Areas, 8);
		R.bWhole = R.bWhole && Areas <= Bytes.size() / 28;
		for (uint64_t k = 0; R.bWhole && k < Areas; ++k)
		{
			JunctionArea Area;
			R.GetList(Area.Corners);
			R.Get(&Area.Centre, sizeof(Area.Centre));
			R.Get(&Area.Height, 4);
			Read.Junctions.push_back(std::move(Area));
		}
		if (!R.bWhole || R.At + 8 != Bytes.size())
		{
			return false;
		}
		Out = std::move(Read);
		return true;
	}
}
