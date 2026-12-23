#pragma once


#include <cmath>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <print>
#include <format>
#include <memory>
#include <string>
#include <thread>

#include "unsuck.hpp"

#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>


#include "Splats.h"
#include "hybrid_scene/GeometryIO.h"

using namespace std;

namespace fs = std::filesystem;


struct GSPlyLoader{

	static shared_ptr<Splats> load(const fs::path& path, bool synchronous = false){

		auto header = hybrid_scene::gaussianPlyLayout(path);
		std::ifstream input(path, std::ios::binary);
		if (!input.seekg(header.dataOffset)) throw std::runtime_error("Could not open the Gaussian PLY payload.");

		// header.vertexCount = min(header.vertexCount, 40'000'000);

		println("numSplats:         {}", header.vertexCount);
		println("bytes per splat:   {}", header.stride);
		println("shDegree:          {}", header.shDegree);
		println("numSHCoefficients: {}", header.shCount);

		// deactivate SHs
		// header.shCount = 0;
		// header.shDegree = 0;

		int64_t numSHBytes = header.shCount * sizeof(float);

		shared_ptr<Splats> splats = make_shared<Splats>();

		auto filename = path.filename().u8string();
		splats->name.assign(filename.begin(), filename.end());

		splats->numSplatsLoaded   = 0;
		splats->numSplats         = header.vertexCount;
		splats->bytesPerSplat     = header.stride;
		splats->headerSize        = header.dataOffset;
		splats->numSHCoefficients = header.shCount;
		splats->shDegree          = header.shDegree;

		splats->position = make_shared<Buffer>(header.vertexCount * sizeof(vec3));
		splats->scale    = make_shared<Buffer>(header.vertexCount * sizeof(vec3));
		splats->rotation = make_shared<Buffer>(header.vertexCount * sizeof(vec4));
		splats->color    = make_shared<Buffer>(header.vertexCount *  8llu);
		splats->SHs      = make_shared<Buffer>(header.vertexCount *  numSHBytes);

		
		auto t = jthread([header, input = std::move(input), splats, numSHBytes]() mutable {

			double t_start = now();

			int64_t batchSize = 100'000;
			Buffer buffer(batchSize * header.stride);

			for(int64_t i = 0; i < header.vertexCount; i++){

				bool dbgSplat = i > 33'000'000 && i < 33'000'010;

				if(i % batchSize == 0){
					uint64_t remainingBytes = (header.vertexCount - i) * header.stride;
					uint64_t batchByteSize = std::min(remainingBytes, uint64_t(batchSize * header.stride));
					if (!input.read(buffer.data_char, batchByteSize)) {
						println(stderr, "Gaussian PLY read failed at record {} in {}", i, splats->name);
						splats->readFailed.store(true);
						return;
					}
				}

				uint64_t srcOffset = (i % batchSize) * header.stride;

				{ // POSITION
					auto pos = glm::vec4(
						buffer.get<float>(srcOffset + header.position + 0llu),
						buffer.get<float>(srcOffset + header.position + 4llu),
						buffer.get<float>(srcOffset + header.position + 8llu),
						1.0
					);

					splats->min.x = min(splats->min.x, pos.x);
					splats->min.y = min(splats->min.y, pos.y);
					splats->min.z = min(splats->min.z, pos.z);
					splats->max.x = max(splats->max.x, pos.x);
					splats->max.y = max(splats->max.y, pos.y);
					splats->max.z = max(splats->max.z, pos.z);
					
					splats->position->set(pos.x, 12llu * i + 0llu);
					splats->position->set(pos.y, 12llu * i + 4llu);
					splats->position->set(pos.z, 12llu * i + 8llu);

					if(dbgSplat){
						println("{}, {}, {}", pos.x, pos.y, pos.z);
					}
				}

				{ // SCALE
					float sx = buffer.get<float>(srcOffset + header.scale + 0llu);
					float sy = buffer.get<float>(srcOffset + header.scale + 4llu);
					float sz = buffer.get<float>(srcOffset + header.scale + 8llu);

					sx = exp(sx);
					sy = exp(sy);
					sz = exp(sz);

					splats->scale->set(sx, 12 * i + 0llu);
					splats->scale->set(sy, 12 * i + 4llu);
					splats->scale->set(sz, 12 * i + 8llu);
				}

				{ // ROTATION
					float w = buffer.get<float>(srcOffset + header.rotation +  0llu);
					float x = buffer.get<float>(srcOffset + header.rotation +  4llu);
					float y = buffer.get<float>(srcOffset + header.rotation +  8llu);
					float z = buffer.get<float>(srcOffset + header.rotation + 12llu);

					float length = sqrt(x * x + y * y + z * z + w * w);

					auto q = glm::quat(
						w / length, 
						x / length, 
						y / length,
						z / length 
					);

					splats->rotation->set(q.w, 16 * i +  0llu);
					splats->rotation->set(q.x, 16 * i +  4llu);
					splats->rotation->set(q.y, 16 * i +  8llu);
					splats->rotation->set(q.z, 16 * i + 12llu);
				}

				{ // COLOR
					float r = buffer.get<float>(srcOffset + header.dc + 0llu);
					float g = buffer.get<float>(srcOffset + header.dc + 4llu);
					float b = buffer.get<float>(srcOffset + header.dc + 8llu);

					float CO = 0.28209479177387814; // spherical harmonics coefficient
					r = clamp(0.5 + CO * r, 0.0, 1.0);
					g = clamp(0.5 + CO * g, 0.0, 1.0);
					b = clamp(0.5 + CO * b, 0.0, 1.0);

					splats->color->set<uint16_t>(clamp(65536.0f * r, 0.0f, 65535.0f), 8llu * i + 0llu);
					splats->color->set<uint16_t>(clamp(65536.0f * g, 0.0f, 65535.0f), 8llu * i + 2llu);
					splats->color->set<uint16_t>(clamp(65536.0f * b, 0.0f, 65535.0f), 8llu * i + 4llu);
				}

				if(splats->SHs){
					// SHs are stored per splat but in [rrr..][ggg..][bbb..] fashion. 
					// We need to rearange to [rgb][rgb]...

					for(int j = 0; j < header.shCount / 3; j++){

						int64_t numVec3s = header.shCount / 3;

						float a = buffer.get<float>(srcOffset + header.sh + 4 * (0 * numVec3s + j));
						float b = buffer.get<float>(srcOffset + header.sh + 4 * (1 * numVec3s + j));
						float c = buffer.get<float>(srcOffset + header.sh + 4 * (2 * numVec3s + j));

						splats->SHs->set<float>(a, numSHBytes * i + 12 * j + 0);
						splats->SHs->set<float>(b, numSHBytes * i + 12 * j + 4);
						splats->SHs->set<float>(c, numSHBytes * i + 12 * j + 8);
					}

				}

				float opacity = buffer.get<float>(srcOffset + header.opacity);
				opacity = (1.0 / (1.0 + std::exp(-opacity)));
				// splats->color->set<float>(opacity, 16 * i + 12);
				// splats->color->set<uint8_t>(255.0f * opacity, 4 * i + 3);
				splats->color->set<uint16_t>(clamp(65536.0f * opacity, 0.0f, 65535.0f), 8llu * i + 6llu);

				if ((i + 1) % batchSize == 0 || i + 1 == header.vertexCount)
					splats->numSplatsLoaded.store(i + 1, std::memory_order_release);
			}

			double t_end = now();
			double seconds = t_end - t_start;

			println("loaded {:L} splats in {:.3f} seconds.", header.vertexCount, seconds);
		});

		if (synchronous) {
			t.join();
			if (splats->readFailed.load()) throw std::runtime_error("Failed to read the complete Gaussian PLY.");
		} else t.detach();

		return splats;
	}


};
