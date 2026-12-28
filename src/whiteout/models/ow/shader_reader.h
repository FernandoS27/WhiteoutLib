// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <optional>

#include <whiteout/models/ow/shader.h>

#include "bytes.h"

namespace whiteout::models::ow::detail {

bool readShaderGroup(const Bytes& in, ShaderGroup& group);
/// @p shader is the program's own file, or empty.
bool readShaderReflection(const Bytes& in, const Bytes& shader, ShaderReflection& out);
bool readShaderCode(const Bytes& in, ShaderCode& out);
/// Nothing without a list of inputs.
std::optional<ShaderSignature> shaderSignature(const Bytes& file);
/// By a program's list of inputs.
std::optional<ShaderInputs> shaderInputs(const Bytes& file);

} // namespace whiteout::models::ow::detail
