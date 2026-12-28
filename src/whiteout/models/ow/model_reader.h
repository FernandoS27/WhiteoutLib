// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The readers of a model file's chunks. Internal header.

#include <span>
#include <string>
#include <vector>

#include <whiteout/models/ow/model.h>
#include <whiteout/models/ow/skeleton.h>

namespace whiteout::models::ow::detail {

class StructuredData;

bool readSkeleton(std::span<const u8> chunk, Skeleton& skeleton, std::string* why);

/// The model's cloths, and the holds of the bones they drive.
bool readCloth(std::span<const u8> chunk, Model& model, std::string* why);
bool readClothSettings(const StructuredData& data, ClothSettings& settings, std::string* why);

/// The material keys and the parts.
bool readModelLists(std::span<const u8> modelChunk, Model& model, std::string* why);

/// A submesh whose external vertices are not to be had is reported in @p issues
/// and left out.
bool readMeshes(std::span<const u8> chunk, const Skeleton& skeleton, const FetchFile& fetch,
                LodMask lods, Model& model, std::vector<std::string>& issues, std::string* why);

void readHardpoints(const StructuredData& data, Model& model);

/// The bodies and joints on bones the skeleton has.
void readRagdoll(const StructuredData& data, Model& model);

} // namespace whiteout::models::ow::detail
